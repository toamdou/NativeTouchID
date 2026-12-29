/*
 * ftprobe.c -- FT9365 probe over libusb with UMDF-style resubmitting reads.
 *
 * Transport rationale: the device halts USB servicing for seconds while
 * processing 0xA6 capture. macOS IOUSBHost synchronous ReadPipeTO then
 * hard-fails (NotResponding) and latches the pipe to NoDevice. The Windows
 * UMDF driver instead retries BulkRead (<=10 attempts, 2 s each) and the
 * reply arrives when the device resumes. libusb's darwin backend aborts and
 * resubmits transfers, which should survive the same halt. This probe
 * tests exactly that, first idle, then (mode=capture) with one finger press.
 *
 * NEVER calls libusb_reset_device (wedges this module off the bus).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <time.h>
#include <libusb.h>

#define VID 0x2808
#define PID 0x1579
#define EP_OUT 0x02
#define EP_IN 0x81
#define RX_CAP 16384

static libusb_device_handle *g_h;
static uint8_t g_rx[RX_CAP];
static int g_status = -1;
static int g_payload_len = 0;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
static double g_t0;
static long long elapsed_ms(void) { return (long long)(now_ms() - g_t0); }

static uint8_t bcc(const uint8_t *p, int n) {
    uint8_t x = 0;
    for (int i = 0; i < n; i++) x ^= p[i];
    return x;
}

static int encode_frame(uint8_t cmd, const uint8_t *pl, int plen, uint8_t *out) {
    uint16_t len16 = (uint16_t)(plen + 1);
    out[0] = 0x02;
    out[1] = (uint8_t)(len16 >> 8);
    out[2] = (uint8_t)(len16 & 0xFF);
    out[3] = cmd;
    if (plen > 0) memcpy(out + 4, pl, plen);
    out[4 + plen] = bcc(out + 1, plen + 3);
    return plen + 5;
}

static void hex16(char *dst, size_t cap) {
    size_t o = 0;
    dst[0] = 0;
    int n = g_payload_len < 16 ? g_payload_len : 16;
    for (int i = 0; i < n; i++) {
        int w = snprintf(dst + o, cap - o, "%02x ", g_rx[4 + i]);
        if (w < 0) break;
        o += (size_t)w;
        if (o >= cap) break;
    }
}

/* UMDF-style reply read: blocking transfer per attempt; timeout or any
 * transfer error -> resubmit the same read (fresh attempt), up to
 * max_attempts. LIBUSB_ERROR_PIPE -> clear_halt then retry (doc SS2.3).
 * Returns status byte >=0, or -1 when attempts exhausted. */
static int read_reply(const char *label, int attempt_timeout_ms, int max_attempts) {
    for (int a = 1; a <= max_attempts; a++) {
        int tr = 0;
        double t = now_ms();
        int rc = libusb_bulk_transfer(g_h, EP_IN, g_rx, RX_CAP, &tr, attempt_timeout_ms);
        double dt = now_ms() - t;
        if (rc == 0 && tr >= 4) {
            if (g_rx[0] != 0x02) {
                printf("[%lldms] %s attempt %d: malformed start=%02x tr=%d\n", elapsed_ms(), label, a, g_rx[0], tr);
                continue;
            }
            int len16 = (g_rx[1] << 8) | g_rx[2];
            if (len16 <= 0 || len16 + 4 > tr) {
                printf("[%lldms] %s attempt %d: bad len16=%d tr=%d\n", elapsed_ms(), label, a, len16, tr);
                continue;
            }
            g_status = g_rx[3];
            g_payload_len = len16 - 1;
            if (g_payload_len > tr - 4) g_payload_len = tr - 4;
            char hx[64];
            hex16(hx, sizeof(hx));
            printf("[%lldms] %s attempt %d -> status=%d payload[%d]=%s (%.0fms)\n",
                   elapsed_ms(), label, a, g_status, g_payload_len, hx, dt);
            return g_status;
        }
        printf("[%lldms] %s attempt %d -> rc=%d (%s) tr=%d (%.0fms)\n",
               elapsed_ms(), label, a, rc, libusb_error_name(rc), tr, dt);
        fflush(stdout);
        if (rc == LIBUSB_ERROR_PIPE) {
            int crc = libusb_clear_halt(g_h, EP_IN);
            printf("[%lldms] %s clear_halt IN -> %d (%s)\n", elapsed_ms(), label, crc, libusb_error_name(crc));
        }
        usleep(50000);
    }
    printf("[%lldms] %s: FAILED after %d attempts\n", elapsed_ms(), label, max_attempts);
    return -1;
}

static int cmd25(const char *label, uint8_t cmd, const uint8_t *pl, int plen,
                 int attempt_timeout_ms, int max_attempts) {
    uint8_t fr[64];
    int fl = encode_frame(cmd, pl, plen, fr);
    int tr = 0;
    double t = now_ms();
    int rc = libusb_bulk_transfer(g_h, EP_OUT, fr, fl, &tr, attempt_timeout_ms);
    double dt = now_ms() - t;
    if (rc != 0 || tr != fl) {
        printf("[%lldms] %s WRITE rc=%d (%s) tr=%d (%.0fms)\n", elapsed_ms(), label, rc, libusb_error_name(rc), tr, dt);
        fflush(stdout);
        return -99;
    }
    return read_reply(label, attempt_timeout_ms, max_attempts);
}

static int read_info(uint8_t id, uint8_t want, uint8_t *out1, int attempt_timeout_ms, int max_attempts) {
    uint8_t pl[2] = {id, want};
    int st = cmd25("readinfo", 0x80, pl, 2, attempt_timeout_ms, max_attempts);
    if (st == 4 && out1 && g_payload_len >= 1) *out1 = g_rx[4];
    return st;
}

static int health(const char *label) {
    int st = cmd25("health-version", 0x30, NULL, 0, 1500, 2);
    printf("[%lldms] %s health -> %d\n", elapsed_ms(), label, st);
    return st == 4;
}

static int open_dev(void) {
    int rc = libusb_init(NULL);
    if (rc != 0) { printf("libusb_init rc=%d\n", rc); return -1; }
    libusb_set_option(NULL, LIBUSB_OPTION_LOG_LEVEL, LIBUSB_LOG_LEVEL_WARNING);
    g_h = libusb_open_device_with_vid_pid(NULL, VID, PID);
    if (!g_h) { printf("open %04x:%04x failed\n", VID, PID); return -1; }
    libusb_set_auto_detach_kernel_driver(g_h, 1);
    rc = libusb_claim_interface(g_h, 0);
    if (rc != 0) {
        printf("claim interface 0 rc=%d (%s) -- NOT resetting device\n", rc, libusb_error_name(rc));
        return -1;
    }
    printf("[%lldms] claimed interface 0\n", elapsed_ms());
    /* Drain any stale IN bytes (short timeout, then proceed). */
    int tr = 0;
    rc = libusb_bulk_transfer(g_h, EP_IN, g_rx, RX_CAP, &tr, 40);
    printf("[%lldms] initial drain rc=%d tr=%d\n", elapsed_ms(), rc, tr);
    usleep(100000);
    return 0;
}

static void close_dev(void) {
    if (!g_h) return;
    libusb_release_interface(g_h, 0);
    libusb_close(g_h);
    g_h = NULL;
    libusb_exit(NULL);
}

static int idle_checks(void) {
    uint8_t v = 0;
    char hx[64];
    int st = read_info(0x01, 2, NULL, 1500, 2);
    printf("[%lldms] prime id1 st=%d payload=%02x %02x\n", elapsed_ms(), st,
           g_payload_len > 0 ? g_rx[4] : 0, g_payload_len > 1 ? g_rx[5] : 0);
    st = cmd25("version", 0x30, NULL, 0, 1500, 2);
    hex16(hx, sizeof(hx));
    printf("[%lldms] version st=%d %.16s\n", elapsed_ms(), st, hx);
    st = read_info(0x02, 1, &v, 1500, 1);
    printf("[%lldms] finger id2 (off) st=%d val=%d\n", elapsed_ms(), st, v);
    st = read_info(0x03, 1, &v, 1500, 1);
    printf("[%lldms] width st=%d val=%d\n", elapsed_ms(), st, v);
    uint8_t w = v;
    st = read_info(0x04, 1, &v, 1500, 1);
    printf("[%lldms] height st=%d val=%d\n", elapsed_ms(), st, v);
    uint8_t h = v;
    printf("[%lldms] geometry=%ux%u\n", elapsed_ms(), w, h);
    { uint8_t pl[1] = {0x78}; st = cmd25("perturb", 0x82, pl, 1, 1500, 2); }
    printf("[%lldms] perturb st=%d\n", elapsed_ms(), st);
    st = read_info(0x02, 1, &v, 1500, 1);
    printf("[%lldms] finger id2 after perturb st=%d val=%d\n", elapsed_ms(), st, v);
    st = cmd25("enroll-times-0xA5", 0xA5, NULL, 0, 1500, 1);
    printf("[%lldms] 0xA5 st=%d\n", elapsed_ms(), st);
    st = cmd25("image-state-0xA6-idle", 0xA6, NULL, 0, 1500, 1);
    printf("[%lldms] 0xA6 idle st=%d\n", elapsed_ms(), st);
    return health("idle-end") ? 0 : 1;
}

static int capture_mode(const char *pgm_path) {
    uint8_t v = 0;
    int primed = 0;
    for (int i = 0; i < 3 && !primed; i++) {
        int st = read_info(0x01, 2, NULL, 1500, 1);
        printf("[%lldms] prime try%d st=%d\n", elapsed_ms(), i, st);
        primed = (st == 4);
        if (!primed) usleep(100000);
    }
    if (!primed) { printf("RESULT: prime failed\n"); return 1; }
    if (cmd25("version", 0x30, NULL, 0, 1500, 1) != 4) { printf("RESULT: version failed\n"); return 1; }
    uint8_t w = 0, h = 0;
    read_info(0x03, 1, &w, 1500, 1);
    read_info(0x04, 1, &h, 1500, 1);
    printf("[%lldms] geometry=%ux%u\n", elapsed_ms(), w, h);
    if (w < 16 || h < 16 || (int)w * h > RX_CAP - 8) { printf("RESULT: bad geometry\n"); return 1; }
    { uint8_t pl[1] = {0x78}; if (cmd25("perturb", 0x82, pl, 1, 1500, 2) != 4) { printf("RESULT: perturb failed\n"); return 1; } }
    printf("[%lldms] READY polling id2 (finger: press and HOLD)\n", elapsed_ms());
    int down = 0;
    double t0 = now_ms();
    while (now_ms() - t0 < 25000) {
        int st = read_info(0x02, 1, &v, 400, 1);
        if (st == 4 && v == 1) { down = 1; break; }
        usleep(50000);
    }
    if (!down) { printf("RESULT: finger never seen\n"); return 1; }
    long long edge = elapsed_ms();
    printf("[%lldms] FINGER EDGE (edge at %lldms)\n", elapsed_ms(), edge);
    { uint8_t pl[2] = {0x02, 0x00}; int st = cmd25("trigger", 0x3B, pl, 2, 3000, 1); printf("[%lldms] trigger st=%d\n", elapsed_ms(), st); }
    /* cap15: ONE long pending read + early lift (1s). If completion is
     * lift-triggered, the reply lands before the ~2.8s macOS watchdog. */
    int ast = cmd25("capture-0xA6-longread", 0xA6, NULL, 0, 15000, 1);
    printf("[%lldms] 0xA6 done st=%d payload[%d]=%02x %02x\n", elapsed_ms(), ast, g_payload_len,
           g_payload_len > 0 ? g_rx[4] : 0, g_payload_len > 1 ? g_rx[5] : 0);
    int total = (int)w * h;
    uint8_t pl4[4] = {0x34, 0x00, (uint8_t)(total >> 8), (uint8_t)(total & 0xFF)};
    int rst = cmd25("readsram-0x8B", 0x8B, pl4, 4, 8000, 1);
    printf("[%lldms] 0x8B st=%d payload=%d\n", elapsed_ms(), rst, g_payload_len);
    if (rst != 4 || g_payload_len < total) { printf("RESULT: SRAM failed\n"); return 1; }
    uint8_t mn = 255, mx = 0;
    unsigned long long sum = 0;
    for (int i = 0; i < total; i++) {
        mn = g_rx[4 + i] < mn ? g_rx[4 + i] : mn;
        mx = g_rx[4 + i] > mx ? g_rx[4 + i] : mx;
        sum += g_rx[4 + i];
    }
    printf("[%lldms] IMAGE min=%u max=%u mean=%llu\n", elapsed_ms(), mn, mx, sum / (unsigned)total);
    if (pgm_path) {
        FILE *f = fopen(pgm_path, "wb");
        if (f) {
            fprintf(f, "P5\n%u %u\n255\n", w, h);
            fwrite(g_rx + 4, 1, total, f);
            fclose(f);
            printf("[%lldms] saved %s\n", elapsed_ms(), pgm_path);
        }
    }
    printf("RESULT: CAPTURE OK\n");
    return 0;
}

int main(int argc, char **argv) {
    g_t0 = now_ms();
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (open_dev() != 0) return 2;
    int rc;
    if (argc >= 2 && strcmp(argv[1], "capture") == 0) {
        rc = capture_mode(argc >= 3 ? argv[2] : NULL);
    } else {
        rc = idle_checks();
    }
    close_dev();
    return rc;
}
