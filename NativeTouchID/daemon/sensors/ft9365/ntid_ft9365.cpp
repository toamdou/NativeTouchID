//
// ntid_ft9365.cpp
// NativeTouchID — FT9365 port (Xingyao 14, USB 2808:1579)
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//
// Structure mirrors ntid_elan_usb.cpp (USB Match-on-Host + press matcher);
// the transport/framing layer is the FT9365 secure channel proven against
// the Windows WBDI driver and the real module (see ft9365_proto.h lineage).
// NEVER reset this device: libusb_reset_device took the module off the bus
// on real hardware; recovery requires a reboot. NTIDUSBDevice never resets.

#include "ntid_ft9365.hpp"
#include "moc.hpp"

#include <algorithm>
#include <chrono>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

namespace {

static constexpr uint16_t kFt9365VendorID = 0x2808U;
static constexpr uint8_t kFt9365Interface = 0U;
static constexpr uint8_t kFt9365EpOut = 0x02U;
static constexpr uint8_t kFt9365EpIn = 0x81U;

static constexpr uint16_t kFt9365ProductIDs[] {0x1579U, 0x0579U, 0x0599U};

static constexpr uint8_t kCmdVersion = 0x30U;
static constexpr uint8_t kCmdReadInfo = 0x80U;
static constexpr uint8_t kCmdCustom = 0x82U;
static constexpr uint8_t kCmdWriteInfo = 0x87U;
static constexpr uint8_t kCmdReadSram = 0x8BU;

static constexpr uint8_t kStatusOk = 0x04U;
static constexpr uint8_t kStatusBadBoth = 0x08U; // invalid cmd + master key
static constexpr uint8_t kStatusBadCmd = 0x09U;  // invalid cmd

static constexpr uint8_t kInfoFinger = 0x01U;
static constexpr uint8_t kInfoWidth = 0x03U;
static constexpr uint8_t kInfoHeight = 0x04U;

static constexpr uint32_t kCmdTimeoutMs = 3000U;
static constexpr uint32_t kPollTimeoutMs = 400U;
static constexpr uint32_t kSramTimeoutMs = 8000U;
static constexpr uint32_t kEnrollTargetSamples = 10U;
static constexpr uint32_t kFingerSettleUs = 35000U;
static constexpr size_t kRxCapacity = 16384U;
static constexpr uint16_t kSramImageAddr = 0x3400U;

static bool isFt9365PID(uint16_t pid) {
    for (uint16_t p : kFt9365ProductIDs) {
        if (p == pid)
            return true;
    }
    return false;
}

static uint8_t frameBcc(const uint8_t *p, size_t n) {
    uint8_t x = 0;
    for (size_t i = 0; i < n; i++)
        x ^= p[i];
    return x;
}

// TX: 02 | be16(plen+1) | cmd | payload | BCC(=XOR of len..payload). plen+5 total.
static int encodeFrame(uint8_t cmd, const uint8_t *payload, size_t plen, uint8_t *out, size_t cap) {
    const size_t total = plen + 5U;
    if (!out || total > cap || plen > 0xFFFEU)
        return -1;
    const uint16_t len16 = static_cast<uint16_t>(plen + 1U);
    out[0] = 0x02U;
    out[1] = static_cast<uint8_t>((len16 >> 8U) & 0xFFU);
    out[2] = static_cast<uint8_t>(len16 & 0xFFU);
    out[3] = cmd;
    if (plen > 0 && payload)
        memcpy(out + 4U, payload, plen);
    out[4U + plen] = frameBcc(out + 1U, plen + 3U);
    return static_cast<int>(total);
}

static const char *statusStr(int s) {
    switch (s) {
    case 0x04:
        return "success";
    case 0x05:
        return "args error";
    case 0x06:
        return "timeout";
    case 0x07:
        return "invalid master key";
    case 0x08:
        return "invalid cmd and master key";
    case 0x09:
        return "invalid cmd";
    case 0x10:
        return "esd check failed";
    case 0x11:
        return "interference";
    case 0x12:
        return "no detected finger";
    case 0x13:
        return "low-level transfer error";
    default:
        return "unknown";
    }
}

// Percentile contrast stretch (monotonic; enroll/match share polarity).
static void stretchFrame(std::vector<uint8_t> &px) {
    if (px.size() < 16U)
        return;
    std::vector<uint8_t> sorted = px;
    std::sort(sorted.begin(), sorted.end());
    const uint32_t lo = sorted[px.size() / 100U];
    uint32_t hi = sorted[(px.size() * 99U) / 100U];
    if (hi <= lo)
        return;
    if (hi > 255U)
        hi = 255U;
    const uint32_t range = hi - lo;
    for (uint8_t &v : px) {
        int32_t t = (static_cast<int32_t>(v) - static_cast<int32_t>(lo)) * 255;
        t /= static_cast<int32_t>(range);
        if (t < 0)
            t = 0;
        if (t > 255)
            t = 255;
        v = static_cast<uint8_t>(t);
    }
}

} // namespace

NTIDFt9365Sensor::~NTIDFt9365Sensor() { close(); }

bool NTIDFt9365Sensor::findPresentDevice(uint16_t &productOut, NTIDUSBDeviceInfo *infoOut) {
    auto devices = NTIDUSBDevice::enumerateDevices(kFt9365VendorID, 0);
    for (const auto &dev : devices) {
        if (isFt9365PID(dev.productID)) {
            productOut = dev.productID;
            if (infoOut)
                *infoOut = dev;
            return true;
        }
    }
    return false;
}

const NTIDSensorDescriptor &NTIDFt9365Sensor::staticDescriptor() {
    static const NTIDSensorDescriptor kDesc = []() {
        NTIDSensorDescriptor d {};
        d.id = "ft9365";
        d.displayName = "FocalTech FT9365 Fingerprint Sensor";
        d.vendor = "FocalTech";
        for (uint16_t pid : kFt9365ProductIDs)
            d.usbMatches.push_back({kFt9365VendorID, pid});
        d.capabilities = kNTIDSensorCapMatchOnHost;
        d.enrollSamples = kEnrollTargetSamples;
        return d;
    }();
    return kDesc;
}

const NTIDSensorDescriptor &NTIDFt9365Sensor::descriptor() const { return staticDescriptor(); }

bool NTIDFt9365Sensor::probe(std::string *detailOut) const {
    uint16_t pid = 0;
    NTIDUSBDeviceInfo info {};
    if (!findPresentDevice(pid, &info))
        return false;
    if (detailOut) {
        char buf[160];
        snprintf(buf,
                 sizeof(buf),
                 "usb=%04x:%04x loc=0x%x%s%s",
                 info.vendorID,
                 info.productID,
                 info.locationID,
                 info.productName.empty() ? "" : " ",
                 info.productName.c_str());
        *detailOut = buf;
    }
    return true;
}

void NTIDFt9365Sensor::logMsg(const char *fmt, ...) const {
    if (!initOpts_.verbose && !callbacks_.onLog)
        return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (callbacks_.onLog)
        callbacks_.onLog(std::string("[ft9365] ") + buf);
    else if (initOpts_.verbose)
        fprintf(stderr, "[ft9365] %s\n", buf);
}

// ---------------------------------------------------------------------------
// Framing layer (worker/init thread only)
// ---------------------------------------------------------------------------

int NTIDFt9365Sensor::command(uint8_t cmd,
                              const uint8_t *payload,
                              size_t plen,
                              uint32_t timeoutMs,
                              std::string *errorOut,
                              int maxAttemptsOverride) {
    uint8_t frame[64] {};
    const int flen = encodeFrame(cmd, payload, plen, frame, sizeof(frame));
    if (flen < 0) {
        if (errorOut)
            *errorOut = "cannot encode FT9365 frame";
        return -1;
    }

    if (rx_.size() != kRxCapacity)
        rx_.assign(kRxCapacity, 0);

    // Transaction retries (mirrors the reference driver: version reads retry
    // up to 4 rounds because the first frames after USB open can be lost).
    // Only transport failures retry; any well-formed status reply (including
    // non-OK) is returned immediately. ReadSram (long timeout) is not retried.
    const int maxAttempts = (maxAttemptsOverride > 0) ? maxAttemptsOverride
                                : ((timeoutMs >= kSramTimeoutMs) ? 1 : 3);
    std::string lastErr;
    for (int attempt = 0; attempt < maxAttempts; attempt++) {
        if (attempt > 0) {
            if (stopWorker_.load() || sleepRequested_.load())
                break;
            usb_.drainInEndpoint(40U, 4U);
            usleep(50000U);
        }

        if (!usb_.bulkWrite(frame, static_cast<size_t>(flen), timeoutMs, &lastErr)) {
            // NOTE: clearStall+rewrite is ONLY for retryable pre-touch
            // commands. During/after a finger capture the device stops
            // servicing USB for a while; a CLEAR_FEATURE then poisoned the
            // pipe to kIOReturnNoDevice until reopen (observed live).
            // Single-attempt calls (polls, post-touch steps) fail fast.
            if (maxAttempts <= 1)
                break;
            usb_.clearStalls();
            if (!usb_.bulkWrite(frame, static_cast<size_t>(flen), timeoutMs, &lastErr))
                continue; // transport failure: next attempt
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        size_t got = 0;
        size_t expected = 0;
        bool transportFail = false;
        while (true) {
            const auto now = std::chrono::steady_clock::now();
            if (got >= 4U && expected != 0U && got >= expected)
                break;
            if (now >= deadline) {
                lastErr = "FT9365 reply timeout";
                transportFail = true;
                break;
            }
            uint32_t sliceMs = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            if (sliceMs == 0)
                sliceMs = 1U;
            if (sliceMs > timeoutMs)
                sliceMs = timeoutMs;

            size_t chunk = 0;
            bool timedOut = false;
            std::string err;
            const bool ok = usb_.bulkRead(rx_.data() + got, rx_.size() - got, chunk, sliceMs, &timedOut, &err);
            if (!ok) {
                if (timedOut && got == 0U)
                    continue; // keep waiting within this attempt's deadline
                lastErr = err.empty() ? std::string("FT9365 reply read failed") : err;
                transportFail = true;
                break;
            }
            if (chunk == 0U)
                continue;
            got += chunk;

            if (got >= 3U && expected == 0U) {
                if (rx_[0] != 0x02U) {
                    logMsg("malformed reply for cmd 0x%02x (start=0x%02x)", cmd, rx_[0]);
                    if (errorOut)
                        *errorOut = "malformed FT9365 reply";
                    return -1;
                }
                const uint16_t len16 = static_cast<uint16_t>((static_cast<uint16_t>(rx_[1]) << 8U) | rx_[2]);
                if (len16 == 0U) {
                    logMsg("malformed reply for cmd 0x%02x (len16=0)", cmd);
                    if (errorOut)
                        *errorOut = "malformed FT9365 reply";
                    return -1;
                }
                expected = static_cast<size_t>(len16) + 4U;
                if (expected > rx_.size()) {
                    if (errorOut)
                        *errorOut = "FT9365 reply too large";
                    return -1;
                }
            }
        }
        if (transportFail)
            continue;

        const uint16_t len16 = static_cast<uint16_t>((static_cast<uint16_t>(rx_[1]) << 8U) | rx_[2]);
        lastStatus_ = rx_[3];
        lastPayloadLen_ = static_cast<size_t>(len16 - 1U);
        if (lastPayloadLen_ > got - 4U)
            lastPayloadLen_ = got - 4U;

        if (got > static_cast<size_t>(len16) + 3U) {
            const uint8_t want = frameBcc(rx_.data() + 1U, static_cast<size_t>(len16) + 2U);
            if (rx_[len16 + 3U] != want)
                logMsg("cmd 0x%02x reply BCC mismatch (ignored)", cmd);
        }
        if (lastStatus_ != kStatusOk)
            logMsg("cmd 0x%02x -> status 0x%02x (%s)", cmd, lastStatus_, statusStr(lastStatus_));
        return lastStatus_;
    }

    if (errorOut)
        *errorOut = lastErr.empty() ? std::string("FT9365 transport failure") : lastErr;
    return -1;
}

int NTIDFt9365Sensor::readInfo(uint8_t id,
                               uint8_t want,
                               std::vector<uint8_t> &out,
                               std::string *errorOut,
                               uint32_t timeoutMs,
                               int maxAttemptsOverride) {
    const uint8_t pl[2] {id, want};
    const int st = command(kCmdReadInfo, pl, sizeof(pl), timeoutMs, errorOut, maxAttemptsOverride);
    out.clear();
    if (st < 0)
        return -1;
    if (st != kStatusOk)
        return st;
    if (rx_.size() < 4U)
        return -1;
    const size_t n = std::min<size_t>(want, lastPayloadLen_);
    out.assign(rx_.begin() + 4, rx_.begin() + 4 + static_cast<long>(n));
    return st;
}

int NTIDFt9365Sensor::writeInfo(uint8_t key, uint8_t value, std::string *errorOut) {
    const uint8_t pl[3] {key, 0x01U, value};
    return command(kCmdWriteInfo, pl, sizeof(pl), kCmdTimeoutMs, errorOut);
}

int NTIDFt9365Sensor::custom(const uint8_t *payload, size_t plen, std::string *errorOut) {
    return command(kCmdCustom, payload, plen, kCmdTimeoutMs, errorOut);
}

bool NTIDFt9365Sensor::wakeSensor(std::string *errorOut) {
    const uint8_t pl[1] {0x70U};
    const int st = custom(pl, sizeof(pl), errorOut);
    return st == kStatusOk;
}

// Capture arming follows the Windows driver's ThreadProc path (and
// libfprint's focaltech_moc identify): perturb with 0x82{0x78} BEFORE
// waiting for a finger. The OnScanImage alternative needs WriteInfo
// mode-6 (0x87{00,01,6C}), which this firmware rejects with status 9
// even on a healthy link (proven by repeated single-frame probes whose
// neighbours all answer 4) — so the ThreadProc path avoids 0x87 entirely.
// NOTE: touch-after-no-perturb was observed to wedge OUT (WritePipeTO
// timeout, IN silent for 25s); perturb-first is the untested-but-
// authoritative ordering that both reference drivers use.
bool NTIDFt9365Sensor::armScanMode(std::string *errorOut) {
    const uint8_t pl[1] {0x78U};
    const int st = custom(pl, sizeof(pl), errorOut);
    if (st != kStatusOk)
        logMsg("perturb 0x82{78} -> status %d (polling anyway)", st);
    return st == kStatusOk;
}

int NTIDFt9365Sensor::pollFingerPresent(std::string *errorOut) {
    // Finger gate is ReadInfo id2 (payload byte == 1), NOT id1: id1 replies
    // A5 5A even with no finger on this firmware (idle probe evidence).
    std::vector<uint8_t> fv;
    const int st = readInfo(0x02U, 1U, fv, errorOut, kPollTimeoutMs, 1);
    if (st < 0 || st != kStatusOk)
        return -1;
    return (!fv.empty() && fv[0] == 0x01U) ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Hardware init / shutdown
// ---------------------------------------------------------------------------

bool NTIDFt9365Sensor::initHardware(std::string *errorOut) {
    uint16_t pid = initOpts_.matchedProductID;
    if (pid == 0) {
        if (!findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 USB fingerprint sensor detected";
            return false;
        }
    } else if (!isFt9365PID(pid)) {
        if (errorOut)
            *errorOut = "unsupported FT9365 USB product ID";
        return false;
    }
    productID_ = pid;

    if (!usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
        return false;

    usb_.clearStalls();
    usb_.drainInEndpoint(40U, 8U);
    usleep(100000U);

    // Mirror ff_sc_st_config_power_mode(0): only send the wake frame when
    // the device does not already report ready (ReadInfo id1 == A5 5A).
    // Sending 0x82{0x70} to a ready device is rejected (status 9), and to a
    // just-slept device its reply can be lost entirely.
    {
        std::vector<uint8_t> ist;
        const int istSt = readInfo(kInfoFinger, 2U, ist, errorOut);
        const bool ready = (istSt == kStatusOk && ist.size() >= 2U && ist[0] == 0xA5U && ist[1] == 0x5AU);
        if (!ready)
            (void)wakeSensor(errorOut);
    }

    // Firmware version: known-good liveness check on healthy hardware.
    const int vst = command(kCmdVersion, nullptr, 0, kCmdTimeoutMs, errorOut);
    if (vst < 0) {
        usb_.close();
        return false;
    }
    if (vst != kStatusOk) {
        if (errorOut)
            *errorOut = "FT9365 version read rejected";
        usb_.close();
        return false;
    }
    fwVersion_.clear();
    for (size_t i = 0; i < lastPayloadLen_ && fwVersion_.size() < 48U; i++) {
        const uint8_t c = rx_[4U + i];
        if (c == 0U)
            break;
        fwVersion_ += (c >= 0x20U && c < 0x7FU) ? static_cast<char>(c) : '.';
    }

    // Geometry from device (ReadInfo id3/id4); driver defaults 80x128 fallback.
    std::vector<uint8_t> v;
    uint32_t w = 0, h = 0;
    if (readInfo(kInfoWidth, 1U, v, errorOut) == kStatusOk && !v.empty())
        w = v[0];
    if (readInfo(kInfoHeight, 1U, v, errorOut) == kStatusOk && !v.empty())
        h = v[0];
    if (w < 16U || w > 512U || h < 16U || h > 512U || static_cast<size_t>(w) * h > kRxCapacity - 8U) {
        logMsg("sensor geometry %ux%u unusable, using defaults 80x128", w, h);
        w = 80U;
        h = 128U;
    }
    width_ = w;
    height_ = h;

    // No chip-init WriteInfo/custom-init here: 0x87 is rejected (status 9)
    // on this firmware and the ThreadProc capture path needs none of it.
    // Arming happens per-capture in waitForFingerDown (0x82{78} perturb).

    char serialBuf[48];
    snprintf(serialBuf, sizeof(serialBuf), "FT9365-%04X-%08X", productID_, usb_.locationID());
    serial_ = serialBuf;

    logMsg("ready pid=0x%04x fw=%s dim=%ux%u", productID_, fwVersion_.c_str(), width_, height_);
    return true;
}

void NTIDFt9365Sensor::shutdownHardware() {
    // No sleep-mode custom command here: leaving the sensor powered (like
    // the Windows driver between IOCTLs) avoids a wake-up handshake on the
    // next open, whose first replies were observed to time out.
    usb_.close();
}

// ---------------------------------------------------------------------------
// Finger wait / capture (worker thread only)
// ---------------------------------------------------------------------------

bool NTIDFt9365Sensor::waitForFingerDown(uint64_t opId, std::string *errorOut) {
    (void)armScanMode(errorOut);

    int consecErr = 0;
    while (!stopWorker_.load() && !sleepRequested_.load() && activeOpId_.load() == opId) {
        std::string err;
        const int r = pollFingerPresent(&err);
        if (r == 1)
            return true;
        if (r == 0) {
            consecErr = 0;
        } else {
            consecErr++;
            // Wedge protection: repeated invalid-cmd/key status means the
            // link is degraded; stop instead of spamming the sensor.
            const bool badStatus = (lastStatus_ == kStatusBadCmd || lastStatus_ == kStatusBadBoth);
            if ((badStatus && consecErr >= 3) || consecErr >= 25) {
                if (errorOut)
                    *errorOut = err.empty() ? std::string("FT9365 finger poll failed") : err;
                return false;
            }
        }
        usleep(20000U);
    }
    return false;
}

void NTIDFt9365Sensor::waitForFingerLift(uint64_t opId) {
    usleep(60000U);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
    int consecErr = 0;
    while (!stopWorker_.load() && !sleepRequested_.load() && std::chrono::steady_clock::now() < deadline) {
        if (opId != 0 && activeOpId_.load() != opId)
            break;
        const int r = pollFingerPresent(nullptr);
        if (r == 0)
            break;
        if (r < 0 && ++consecErr >= 10)
            break;
        usleep(50000U);
    }
}

bool NTIDFt9365Sensor::captureFrame(NTIDGrayFrame &frameOut, bool &weakContactOut, std::string *errorOut) {
    weakContactOut = false;
    const size_t total = static_cast<size_t>(width_) * height_;
    if (total == 0U || total > kRxCapacity - 8U) {
        if (errorOut)
            *errorOut = "invalid FT9365 frame size";
        return false;
    }

    // ThreadProc capture tail: trigger (0x3B{02,00}) -> image state (0xA6,
    // 2-byte state word) -> ReadSram. Single attempts after touch: the
    // sensor services OUT poorly while capturing, so no retry spam here;
    // a transport failure aborts to a close/reopen cycle (workerLoop).
    {
        const uint8_t tr[2] {0x02U, 0x00U};
        const int tst = command(0x3BU, tr, sizeof(tr), kCmdTimeoutMs, errorOut, 1);
        if (tst < 0)
            return false;
        if (tst != kStatusOk) {
            logMsg("capture trigger 0x3B -> status 0x%02x (%s)", tst, statusStr(tst));
            if (errorOut)
                *errorOut = "FT9365 capture trigger refused";
            return false;
        }
    }
    {
        const int ast = command(0xA6U, nullptr, 0, kCmdTimeoutMs, errorOut, 1);
        if (ast < 0)
            return false;
        if (ast != kStatusOk) {
            logMsg("image-state 0xA6 -> status 0x%02x (%s)", ast, statusStr(ast));
            if (errorOut)
                *errorOut = "FT9365 image-state query refused";
            return false;
        }
        logMsg("image-state=%02x %02x",
               lastPayloadLen_ > 0 ? rx_[4] : 0U,
               lastPayloadLen_ > 1 ? rx_[5] : 0U);
    }
    usleep(50000U);

    const uint8_t pl[4] {
        static_cast<uint8_t>((kSramImageAddr >> 8U) & 0xFFU),
        static_cast<uint8_t>(kSramImageAddr & 0xFFU),
        static_cast<uint8_t>((total >> 8U) & 0xFFU),
        static_cast<uint8_t>(total & 0xFFU),
    };
    const int st = command(kCmdReadSram, pl, sizeof(pl), kSramTimeoutMs, errorOut);
    if (st < 0)
        return false;
    if (st != kStatusOk) {
        if (errorOut)
            *errorOut = "FT9365 ReadSram refused";
        return false;
    }
    if (lastPayloadLen_ < total) {
        if (errorOut)
            *errorOut = "FT9365 short image frame";
        return false;
    }

    std::vector<uint8_t> raw(rx_.begin() + 4, rx_.begin() + 4 + static_cast<long>(total));

    uint8_t mn = 255U, mx = 0U;
    for (uint8_t px : raw) {
        mn = std::min(mn, px);
        mx = std::max(mx, px);
    }
    if (static_cast<uint32_t>(mx) - mn < 16U) {
        // Flat frame: finger not really on the sensor.
        weakContactOut = true;
        return true;
    }

    stretchFrame(raw);
    frameOut.width = width_;
    frameOut.height = height_;
    frameOut.pixels = std::move(raw);
    return true;
}

// ---------------------------------------------------------------------------
// Lifecycle / operations (mirror ntid_elan_usb.cpp)
// ---------------------------------------------------------------------------

bool NTIDFt9365Sensor::open(const NTIDSensorInitOptions &options,
                            const NTIDSensorCallbacks &callbacks,
                            std::string *errorOut) {
    if (options.matchedProductID == 0 || isFt9365PID(options.matchedProductID)) {
        if (errorOut) *errorOut = "FT9365 authentication unavailable during MoC validation";
        return false;
    }
    close();
    initOpts_ = options;
    callbacks_ = callbacks;
    press_.reset();
    stopWorker_.store(false);
    sleepRequested_.store(false);
    needsReinit_.store(false);
    activeOpId_.store(0);
    activeMode_.store(OpMode::Idle);

    if (!initHardware(errorOut))
        return false;

    opened_.store(true);
    worker_ = std::thread(&NTIDFt9365Sensor::workerLoop, this);
    return true;
}

void NTIDFt9365Sensor::close() {
    stopWorker_.store(true);
    activeOpId_.store(0);
    activeMode_.store(OpMode::Idle);
    usb_.abortTransfers();
    opCv_.notify_all();
    if (worker_.joinable())
        worker_.join();
    shutdownHardware();
    press_.reset();
    opened_.store(false);
}

bool NTIDFt9365Sensor::isOpen() const { return opened_.load(); }

std::string NTIDFt9365Sensor::serialNumber() const { return serial_; }

std::string NTIDFt9365Sensor::statusSummary() const {
    char buf[192];
    snprintf(buf,
             sizeof(buf),
             "ft9365:%s pid=0x%04x fw=%s dim=%ux%u",
             opened_.load() ? "ready" : "closed",
             productID_,
             fwVersion_.c_str(),
             width_,
             height_);
    return buf;
}

bool NTIDFt9365Sensor::startEnroll(uint64_t opId, uint32_t, const uint8_t[16], std::string *errorOut) {
    if (!opened_.load() || opId == 0) {
        if (errorOut)
            *errorOut = "FT9365 sensor is not open";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(opMutex_);
        pendingGallery_.clear();
        activeMode_.store(OpMode::Enroll);
        activeOpId_.store(opId);
    }
    opCv_.notify_all();
    return true;
}

bool NTIDFt9365Sensor::continueEnroll(uint64_t opId, std::string *errorOut) {
    if (!opened_.load() || opId == 0 || activeOpId_.load() != opId) {
        if (errorOut)
            *errorOut = "no matching enroll operation";
        return false;
    }
    opCv_.notify_all();
    return true;
}

bool NTIDFt9365Sensor::startMatch(uint64_t opId,
                                  const std::vector<NTIDIdentityBlob> &gallery,
                                  bool,
                                  bool allowAdaptiveUpdate,
                                  std::string *errorOut) {
    if (!opened_.load() || opId == 0) {
        if (errorOut)
            *errorOut = "FT9365 sensor is not open";
        return false;
    }
    auto decoded = press_.decodeGallery(gallery);
    {
        std::lock_guard<std::mutex> lock(opMutex_);
        pendingGallery_ = std::move(decoded);
        pendingAllowAdaptive_ = allowAdaptiveUpdate;
        activeMode_.store(OpMode::Match);
        activeOpId_.store(opId);
    }
    opCv_.notify_all();
    return true;
}

bool NTIDFt9365Sensor::startPresenceDetect(uint64_t opId, std::string *errorOut) {
    if (!opened_.load() || opId == 0) {
        if (errorOut)
            *errorOut = "FT9365 sensor is not open";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(opMutex_);
        activeMode_.store(OpMode::Presence);
        activeOpId_.store(opId);
    }
    opCv_.notify_all();
    return true;
}

void NTIDFt9365Sensor::cancelOperation(uint64_t opId) {
    if (opId == 0 || activeOpId_.load() == opId) {
        activeOpId_.store(0);
        activeMode_.store(OpMode::Idle);
        usb_.abortTransfers();
        opCv_.notify_all();
    }
}

void NTIDFt9365Sensor::prepareForSleep() {
    sleepRequested_.store(true);
    usb_.abortTransfers();
    opCv_.notify_all();
}

void NTIDFt9365Sensor::handleWake() {
    sleepRequested_.store(false);
    needsReinit_.store(true);
    opCv_.notify_all();
}

void NTIDFt9365Sensor::workerLoop() {
    uint32_t backoffMs = 250U;
    while (!stopWorker_.load()) {
        if (sleepRequested_.load()) {
            shutdownHardware();
            std::unique_lock<std::mutex> lock(opMutex_);
            opCv_.wait_for(lock, std::chrono::milliseconds(200), [this]() {
                return stopWorker_.load() || !sleepRequested_.load();
            });
            continue;
        }

        if (needsReinit_.load() || !usb_.isOpen()) {
            shutdownHardware();
            std::string err;
            if (initHardware(&err)) {
                needsReinit_.store(false);
                backoffMs = 250U;
            } else {
                logMsg("reinit failed: %s", err.c_str());
                std::unique_lock<std::mutex> lock(opMutex_);
                opCv_.wait_for(lock, std::chrono::milliseconds(backoffMs), [this]() {
                    return stopWorker_.load() || sleepRequested_.load();
                });
                backoffMs = std::min(backoffMs * 2U, 5000U);
                continue;
            }
        }

        uint64_t opId = 0;
        OpMode mode = OpMode::Idle;
        {
            std::unique_lock<std::mutex> lock(opMutex_);
            opCv_.wait_for(lock, std::chrono::milliseconds(200), [this]() {
                return stopWorker_.load() || sleepRequested_.load() || needsReinit_.load() || activeOpId_.load() != 0;
            });
            if (stopWorker_.load() || sleepRequested_.load() || needsReinit_.load())
                continue;
            opId = activeOpId_.load();
            mode = activeMode_.load();
            if (opId == 0 || mode == OpMode::Idle)
                continue;
        }

        std::string err;
        if (!waitForFingerDown(opId, &err)) {
            if (!err.empty() && activeOpId_.load() == opId && !stopWorker_.load() && !sleepRequested_.load()) {
                logMsg("USB wait error: %s", err.c_str());
                needsReinit_.store(true);
            }
            continue;
        }

        if (activeOpId_.load() != opId)
            continue;

        if (callbacks_.onFingerDown)
            callbacks_.onFingerDown();

        if (mode == OpMode::Presence) {
            waitForFingerLift(opId);
            if (callbacks_.onFingerUp)
                callbacks_.onFingerUp();
            continue;
        }

        usleep(kFingerSettleUs);
        if (activeOpId_.load() != opId) {
            if (callbacks_.onFingerUp)
                callbacks_.onFingerUp();
            continue;
        }

        NTIDGrayFrame frame {};
        bool weakContact = false;
        if (!captureFrame(frame, weakContact, &err)) {
            logMsg("capture failed: %s", err.c_str());
            if (callbacks_.onFingerUp)
                callbacks_.onFingerUp();
            needsReinit_.store(true);
            continue;
        }

        if (weakContact) {
            logMsg("weak finger contact, requesting retry");
            if (callbacks_.onCaptureFeedback && activeOpId_.load() == opId)
                callbacks_.onCaptureFeedback(opId, NTIDCaptureFeedback::InsufficientArea);
            waitForFingerLift(opId);
            if (callbacks_.onFingerUp)
                callbacks_.onFingerUp();
            continue;
        }

        if (mode == OpMode::Enroll) {
            press_.handleEnrollFrame(
                opId,
                activeOpId_,
                kEnrollTargetSamples,
                frame,
                callbacks_,
                [this]() {
                    activeOpId_.store(0);
                    activeMode_.store(OpMode::Idle);
                },
                [this](const std::string &m) { logMsg("%s", m.c_str()); });
        } else if (mode == OpMode::Match) {
            press_.handleMatchFrame(
                opId,
                activeOpId_,
                [this, opId](std::vector<NTIDPressGallerySlot> &outGallery, bool &allowAdaptive) {
                    std::lock_guard<std::mutex> lock(opMutex_);
                    if (activeOpId_.load() != opId)
                        return false;
                    outGallery = pendingGallery_;
                    allowAdaptive = pendingAllowAdaptive_;
                    return true;
                },
                frame,
                callbacks_,
                [this](const std::string &m) { logMsg("%s", m.c_str()); });
        }

        waitForFingerLift(opId);
        if (callbacks_.onFingerUp)
            callbacks_.onFingerUp();
    }
}

// ---------------------------------------------------------------------------
// Standalone tools (ntidd --sensor ft9365 --tool probe|capture [path.pgm])
// ---------------------------------------------------------------------------

bool NTIDFt9365Sensor::probeHardwareSummary(std::string &summaryOut, std::string *errorOut) const {
    NTIDFt9365Sensor tmp;
    NTIDSensorInitOptions opts {};
    tmp.initOpts_ = opts;
    if (!tmp.initHardware(errorOut))
        return false;
    char buf[256];
    snprintf(buf,
             sizeof(buf),
             "ft9365 usb=%04x:%04x fw=%s dim=%ux%u loc=0x%x",
             kFt9365VendorID,
             tmp.productID_,
             tmp.fwVersion_.c_str(),
             tmp.width_,
             tmp.height_,
             tmp.usb_.locationID());
    summaryOut = buf;
    tmp.shutdownHardware();
    return true;
}

bool NTIDFt9365Sensor::runStandaloneTool(const std::string &tool,
                                         const std::string &arg,
                                         std::string &outputOut,
                                         std::string *errorOut) const {
    if (tool == "probe" || tool == "status" || tool == "version" || tool == "info")
        return probeHardwareSummary(outputOut, errorOut);

    if (tool == "moc-idle" || (tool == "moc-trial" && arg == "discard")) {
        NTIDUSBDevice usb;
        if (!usb.open(kFt9365VendorID, 0x1579, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut)) return false;
        ft9365::Session<NTIDUSBDevice> session{usb, {}, {}};
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        bool prompted = false;
        bool ok = tool == "moc-idle" ? session.begin() && session.finger() : session.captureOnce([&] {
            if (!prompted) {
                fprintf(stderr, "请用同一手指轻触三次，每次完全抬起。\n");
                prompted = true;
            }
            usleep(50000);
            return std::chrono::steady_clock::now() < end;
        }, 3);
        usb.close();
        if (!ok) {
            if (errorOut) *errorOut = session.error;
            return false;
        }
        outputOut = tool == "moc-idle" ? "id2=" + std::to_string(session.reply[0]) : "MoC discard OK, remaining:";
        if (tool == "moc-trial") for (auto v : session.reply) outputOut += " " + std::to_string(v);
        return true;
    }
    if (errorOut) *errorOut = "legacy FT9365 experiments disabled";
    return false;
#if 0
    if (tool == "idle8b") {
        // No-finger SRAM readability probe: perturb -> 0x8B idle; then
        // trigger 0x3B{02,00} idle -> 0x8B again. Health-checks between.
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        usleep(100000U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string err;
        std::string log;
        auto note = [&](const std::string &s) {
            log += s;
            log += "\n";
            fprintf(stderr, "[idle8b] %s\n", s.c_str());
            fflush(stderr);
        };
        auto attempt8b = [&](const char *label) {
            const size_t total = static_cast<size_t>(64) * 80U;
            const uint8_t pl4[4] {
                static_cast<uint8_t>((kSramImageAddr >> 8U) & 0xFFU),
                static_cast<uint8_t>(kSramImageAddr & 0xFFU),
                static_cast<uint8_t>((total >> 8U) & 0xFFU),
                static_cast<uint8_t>(total & 0xFFU),
            };
            const int st = tmp.command(kCmdReadSram, pl4, sizeof(pl4), kSramTimeoutMs, &err, 1);
            char b[512];
            snprintf(b, sizeof(b), "%s 0x8B -> status=%d payload=%zu err=%s", label, st, tmp.lastPayloadLen_, err.c_str());
            note(b);
            if (st == kStatusOk && tmp.lastPayloadLen_ >= total) {
                uint8_t mn = 255U, mx = 0U;
                uint64_t sum = 0;
                for (size_t i = 0; i < total; i++) {
                    const uint8_t px = tmp.rx_[4U + i];
                    mn = std::min(mn, px);
                    mx = std::max(mx, px);
                    sum += px;
                }
                char b2[256];
                snprintf(b2, sizeof(b2), "%s IMAGE min=%u max=%u mean=%llu", label, mn, mx, static_cast<unsigned long long>(sum / total));
                note(b2);
                if (!arg.empty()) {
                    FILE *f = fopen((arg + label).c_str(), "wb");
                    if (f) {
                        fwrite(tmp.rx_.data() + 4U, 1, total, f);
                        fclose(f);
                    }
                }
            }
            return st;
        };
        auto health = [&]() {
            const int st = tmp.command(kCmdVersion, nullptr, 0, 1500U, &err, 1);
            char b[256];
            snprintf(b, sizeof(b), "health version -> %d", st);
            note(b);
            return st == kStatusOk;
        };

        note("finger OFF for whole run");
        {
            std::vector<uint8_t> v;
            const int st = tmp.readInfo(kInfoFinger, 2U, v, &err, 1500U, 2);
            char b[256];
            snprintf(b, sizeof(b), "prime id1 -> status=%d payload=%02x %02x", st, v.size() > 0 ? v[0] : 0, v.size() > 1 ? v[1] : 0);
            note(b);
        }
        {
            const uint8_t pl[1] {0x78U};
            const int st = tmp.custom(pl, sizeof(pl), &err);
            char b[256];
            snprintf(b, sizeof(b), "perturb 0x82{78} -> status=%d", st);
            note(b);
        }
        attempt8b(".perturbed");
        if (!health()) {
            tmp.usb_.close();
            outputOut = log + "RESULT: link unhealthy after perturbed 8B\n";
            return true;
        }
        {
            const uint8_t pl[2] {0x02U, 0x00U};
            const int st = tmp.command(0x3BU, pl, sizeof(pl), 1500U, &err, 1);
            char b[256];
            snprintf(b, sizeof(b), "trigger 0x3B{02,00} idle -> status=%d payload[%zu]=%02x %02x", st, tmp.lastPayloadLen_, tmp.lastPayloadLen_ > 0 ? tmp.rx_[4] : 0, tmp.lastPayloadLen_ > 1 ? tmp.rx_[5] : 0);
            note(b);
        }
        attempt8b(".triggered");
        const bool ok = health();
        tmp.usb_.close();
        outputOut = log + (ok ? "RESULT: link healthy at end\n" : "RESULT: LINK UNHEALTHY at end\n");
        return true;
    }

    if (tool == "preflight") {
        // No-finger full preflight: every candidate command ONCE (plus a
        // version health-check after each risky step; abort if the link
        // looks wedged). Establishes ground truth before any finger test.
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        usleep(100000U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string err;
        std::string log;
        auto note = [&](const std::string &s) {
            log += s;
            log += "\n";
            fprintf(stderr, "[preflight] %s\n", s.c_str());
            fflush(stderr);
        };
        auto hexPayload = [&]() {
            std::string s;
            char b[8];
            const size_t n = std::min<size_t>(tmp.lastPayloadLen_, 16U);
            for (size_t i = 0; i < n; i++) {
                snprintf(b, sizeof(b), "%02x ", tmp.rx_[4U + i]);
                s += b;
            }
            return s;
        };
        auto report = [&](const char *name, int st) {
            char b[640];
            snprintf(b,
                     sizeof(b),
                     "%s -> status=%d payload[%zu]=%s%s%s",
                     name,
                     st,
                     tmp.lastPayloadLen_,
                     hexPayload().c_str(),
                     st < 0 ? " err=" : "",
                     st < 0 ? err.c_str() : "");
            note(b);
            return st;
        };
        auto health = [&]() {
            const int st = tmp.command(kCmdVersion, nullptr, 0, 1500U, &err, 1);
            char b[256];
            snprintf(b, sizeof(b), "health version -> %d %s", st, st == kStatusOk ? "OK" : "FAIL");
            note(b);
            return st == kStatusOk;
        };

        note("finger must be OFF the sensor for this whole run");
        {
            std::vector<uint8_t> v;
            const int st = tmp.readInfo(kInfoFinger, 2U, v, &err, 1500U, 2);
            char b[256];
            snprintf(b, sizeof(b), "prime id1 -> status=%d payload=%02x %02x (expect a5 5a)", st, v.size() > 0 ? v[0] : 0, v.size() > 1 ? v[1] : 0);
            note(b);
        }
        report("version 0x30", tmp.command(kCmdVersion, nullptr, 0, 1500U, &err, 2));
        {
            std::vector<uint8_t> v;
            const int st = tmp.readInfo(0x02U, 1U, v, &err, 1500U, 1);
            char b[256];
            snprintf(b, sizeof(b), "finger id2 -> status=%d val=%d (expect 0, finger off)", st, v.empty() ? -1 : v[0]);
            note(b);
        }
        std::vector<uint8_t> vg;
        tmp.readInfo(kInfoWidth, 1U, vg, &err, 1500U, 1);
        const uint32_t w = vg.empty() ? 0U : vg[0];
        tmp.readInfo(kInfoHeight, 1U, vg, &err, 1500U, 1);
        const uint32_t h = vg.empty() ? 0U : vg[0];
        {
            std::vector<uint8_t> v5, vc, va;
            tmp.readInfo(0x05U, 2U, v5, &err, 1500U, 1);
            tmp.readInfo(0x16U, 2U, vc, &err, 1500U, 1);
            tmp.readInfo(0x30U, 1U, va, &err, 1500U, 1);
            char b[512];
            snprintf(b,
                     sizeof(b),
                     "geometry=%ux%u extra=%02x %02x chipid=%02x %02x alive=%02x",
                     w,
                     h,
                     v5.size() > 0 ? v5[0] : 0,
                     v5.size() > 1 ? v5[1] : 0,
                     vc.size() > 0 ? vc[0] : 0,
                     vc.size() > 1 ? vc[1] : 0,
                     va.empty() ? 0 : va[0]);
            note(b);
        }
        tmp.width_ = (w >= 16U && w <= 512U) ? w : 80U;
        tmp.height_ = (h >= 16U && h <= 512U) ? h : 128U;
        {
            const uint8_t pl[1] {0x78U};
            report("perturb 0x82{78}", tmp.custom(pl, sizeof(pl), &err));
        }
        {
            std::vector<uint8_t> v;
            const int st = tmp.readInfo(0x02U, 1U, v, &err, 1500U, 1);
            char b[256];
            snprintf(b, sizeof(b), "finger id2 after perturb -> status=%d val=%d", st, v.empty() ? -1 : v[0]);
            note(b);
        }
        report("enroll-times 0xA5 (MoC)", tmp.command(0xA5U, nullptr, 0, 1500U, &err, 1));
        report("image-state 0xA6 idle", tmp.command(0xA6U, nullptr, 0, 1500U, &err, 1));
        {
            const uint8_t pl[1] {0x01U};
            report("sso-state 0x3B{01}", tmp.command(0x3BU, pl, sizeof(pl), 1500U, &err, 1));
        }
        {
            const uint8_t pl[3] {0x01U, 0x01U, 0x00U};
            report("antimistouch 0x37{01,01,00}", tmp.command(0x37U, pl, sizeof(pl), 1500U, &err, 1));
        }
        const int wi1 = report("writeinfo {01,01,01} #1", tmp.writeInfo(0x01U, 0x01U, &err));
        bool linkOk = health();
        if (linkOk && wi1 == kStatusOk) {
            if (report("writeinfo {30,01,BB}", tmp.writeInfo(0x30U, 0xBBU, &err)) == kStatusOk && health()) {
                const int wi6 = report("writeinfo scanmode {00,01,6C}", tmp.writeInfo(0x00U, 0x6CU, &err));
                if (wi6 == kStatusOk && health()) {
                    note("mode6 ACCEPTED on healthy link: OnScanImage path is open; one idle ReadSram:");
                    for (int i = 0; i < 7; i++) {
                        std::vector<uint8_t> v;
                        tmp.readInfo(kInfoFinger, 2U, v, &err, 1500U, 1);
                        usleep(10000U);
                    }
                    const size_t total = static_cast<size_t>(tmp.width_) * tmp.height_;
                    const uint8_t pl4[4] {
                        static_cast<uint8_t>((kSramImageAddr >> 8U) & 0xFFU),
                        static_cast<uint8_t>(kSramImageAddr & 0xFFU),
                        static_cast<uint8_t>((total >> 8U) & 0xFFU),
                        static_cast<uint8_t>(total & 0xFFU),
                    };
                    const int rst = report("readsram 0x8B idle (mode6)", tmp.command(kCmdReadSram, pl4, sizeof(pl4), kSramTimeoutMs, &err, 1));
                    if (rst == kStatusOk && !arg.empty() && tmp.lastPayloadLen_ >= total) {
                        FILE *f = fopen((arg + ".idle_raw").c_str(), "wb");
                        if (f) {
                            fwrite(tmp.rx_.data() + 4U, 1, total, f);
                            fclose(f);
                        }
                    }
                    linkOk = health();
                }
            }
        } else if (linkOk) {
            note("writeinfo still rejected after antimistouch; trying 0xA7 discard precondition once:");
            report("enroll-discard 0xA7", tmp.command(0xA7U, nullptr, 0, 1500U, &err, 1));
            if (health())
                report("writeinfo {01,01,01} #2 after 0xA7", tmp.writeInfo(0x01U, 0x01U, &err));
            linkOk = health();
        }
        tmp.usb_.close();
        outputOut = log + (linkOk ? "RESULT: link healthy at end of preflight\n" : "RESULT: LINK UNHEALTHY at end (see health lines)\n");
        return true;
    }

    if (tool == "cap6") {
        // THE finger test: strict ThreadProc order, single-shot after touch.
        // prime -> version -> geometry -> perturb 0x82{78} -> poll id2
        // -> trigger 0x3B{02,00} -> 0xA6 -> 0x8B -> save raw PGM.
        // After the finger edge every step is exactly ONE OUT frame:
        // no retries, no stall-clears (both were suspected wedge factors).
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        usleep(100000U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string err;
        std::string log;
        auto note = [&](const std::string &s) {
            log += s;
            log += "\n";
            fprintf(stderr, "[cap6] %s\n", s.c_str());
            fflush(stderr);
        };
        auto hexPayload = [&]() {
            std::string s;
            char b[8];
            const size_t n = std::min<size_t>(tmp.lastPayloadLen_, 16U);
            for (size_t i = 0; i < n; i++) {
                snprintf(b, sizeof(b), "%02x ", tmp.rx_[4U + i]);
                s += b;
            }
            return s;
        };
        auto rawOnce = [&](const char *name, uint8_t cmd, const uint8_t *pl, size_t plen, uint32_t timeoutMs) {
            uint8_t frame[64] {};
            const int flen = encodeFrame(cmd, pl, plen, frame, sizeof(frame));
            tmp.lastPayloadLen_ = 0;
            tmp.lastStatus_ = -1;
            if (flen < 0 || !tmp.usb_.bulkWrite(frame, static_cast<size_t>(flen), timeoutMs, &err)) {
                char b[512];
                snprintf(b, sizeof(b), "%s -> TRANSPORT-WRITE-FAIL err=%s", name, err.c_str());
                note(b);
                return -1;
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
            size_t got = 0;
            size_t expected = 0;
            while (true) {
                const auto now = std::chrono::steady_clock::now();
                if (got >= 4U && expected != 0U && got >= expected)
                    break;
                if (now >= deadline) {
                    char b[512];
                    snprintf(b, sizeof(b), "%s -> TRANSPORT-READ-TIMEOUT got=%zu", name, got);
                    note(b);
                    return -1;
                }
                uint32_t sliceMs = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
                if (sliceMs == 0)
                    sliceMs = 1U;
                size_t chunk = 0;
                bool timedOut = false;
                std::string rerr;
                const bool ok = tmp.usb_.bulkRead(tmp.rx_.data() + got, tmp.rx_.size() - got, chunk, sliceMs, &timedOut, &rerr);
                if (!ok) {
                    if (timedOut && got == 0U)
                        continue;
                    char b[512];
                    snprintf(b, sizeof(b), "%s -> TRANSPORT-READ-FAIL err=%s", name, rerr.c_str());
                    note(b);
                    return -1;
                }
                if (chunk == 0U)
                    continue;
                got += chunk;
                if (got >= 3U && expected == 0U) {
                    const uint16_t len16 = static_cast<uint16_t>((static_cast<uint16_t>(tmp.rx_[1]) << 8U) | tmp.rx_[2]);
                    if (tmp.rx_[0] != 0x02U || len16 == 0U || static_cast<size_t>(len16) + 4U > tmp.rx_.size()) {
                        char b[512];
                        snprintf(b, sizeof(b), "%s -> MALFORMED got=%zu start=%02x len16=%u", name, got, tmp.rx_[0], len16);
                        note(b);
                        return -1;
                    }
                    expected = static_cast<size_t>(len16) + 4U;
                }
            }
            const uint16_t len16 = static_cast<uint16_t>((static_cast<uint16_t>(tmp.rx_[1]) << 8U) | tmp.rx_[2]);
            tmp.lastStatus_ = tmp.rx_[3];
            tmp.lastPayloadLen_ = static_cast<size_t>(len16 - 1U);
            if (tmp.lastPayloadLen_ > got - 4U)
                tmp.lastPayloadLen_ = got - 4U;
            char b[640];
            snprintf(b, sizeof(b), "%s -> status=%d payload[%zu]=%s", name, tmp.lastStatus_, tmp.lastPayloadLen_, hexPayload().c_str());
            note(b);
            return tmp.lastStatus_;
        };
        // Tolerant variant for post-trigger reads: one OUT frame, but a hard
        // ReadPipeTO hard error (0xe00002ed NotResponding while the device
        // captures): do NOT clearStall here — observed live that a
        // CLEAR_FEATURE during capture poisoned the pipe to NoDevice.
        // Just re-issue the read until the deadline (device resumes when
        // capture completes).
        auto rawTolerant = [&](const char *name, uint8_t cmd, const uint8_t *pl, size_t plen, uint32_t timeoutMs) {
            uint8_t frame[64] {};
            const int flen = encodeFrame(cmd, pl, plen, frame, sizeof(frame));
            tmp.lastPayloadLen_ = 0;
            tmp.lastStatus_ = -1;
            if (flen < 0 || !tmp.usb_.bulkWrite(frame, static_cast<size_t>(flen), timeoutMs, &err)) {
                char b[512];
                snprintf(b, sizeof(b), "%s -> TRANSPORT-WRITE-FAIL err=%s", name, err.c_str());
                note(b);
                return -1;
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
            size_t got = 0;
            size_t expected = 0;
            int hardErrs = 0;
            while (true) {
                const auto now = std::chrono::steady_clock::now();
                if (got >= 4U && expected != 0U && got >= expected)
                    break;
                if (now >= deadline) {
                    char b[512];
                    snprintf(b, sizeof(b), "%s -> READ-TIMEOUT got=%zu hardErrs=%d", name, got, hardErrs);
                    note(b);
                    return -1;
                }
                uint32_t sliceMs = static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
                if (sliceMs == 0)
                    sliceMs = 1U;
                if (sliceMs > 500U)
                    sliceMs = 500U;
                size_t chunk = 0;
                bool timedOut = false;
                std::string rerr;
                const bool ok = tmp.usb_.bulkRead(tmp.rx_.data() + got, tmp.rx_.size() - got, chunk, sliceMs, &timedOut, &rerr);
                if (!ok) {
                    if (timedOut)
                        continue;
                    char b[512];
                    snprintf(b, sizeof(b), "%s -> read hard error err=%s hardErrs=%d", name, rerr.c_str(), hardErrs);
                    note(b);
                    if (++hardErrs > 30)
                        return -1;
                    usleep(100000U);
                    continue; // re-issue read; never clearStall after touch
                }
                if (chunk == 0U)
                    continue;
                got += chunk;
                if (got >= 3U && expected == 0U) {
                    const uint16_t len16 = static_cast<uint16_t>((static_cast<uint16_t>(tmp.rx_[1]) << 8U) | tmp.rx_[2]);
                    if (tmp.rx_[0] != 0x02U || len16 == 0U || static_cast<size_t>(len16) + 4U > tmp.rx_.size()) {
                        char b[512];
                        snprintf(b, sizeof(b), "%s -> junk stream %zuB first=%s (discarding, keep reading)", name, got, hexPayload().c_str());
                        note(b);
                        got = 0;
                        continue;
                    }
                    expected = static_cast<size_t>(len16) + 4U;
                }
            }
            const uint16_t len16 = static_cast<uint16_t>((static_cast<uint16_t>(tmp.rx_[1]) << 8U) | tmp.rx_[2]);
            tmp.lastStatus_ = tmp.rx_[3];
            tmp.lastPayloadLen_ = static_cast<size_t>(len16 - 1U);
            if (tmp.lastPayloadLen_ > got - 4U)
                tmp.lastPayloadLen_ = got - 4U;
            char b[640];
            snprintf(b, sizeof(b), "%s -> status=%d payload[%zu]=%s hardErrs=%d", name, tmp.lastStatus_, tmp.lastPayloadLen_, hexPayload().c_str(), hardErrs);
            note(b);
            return tmp.lastStatus_;
        };

        auto finish = [&](bool ok, const char *result) {
            tmp.usb_.close();
            outputOut = log + result + "\n";
            if (!ok && errorOut)
                *errorOut = result;
            return ok;
        };

        bool primed = false;
        for (int i = 0; i < 3 && !primed; i++) {
            std::vector<uint8_t> v;
            const int st = tmp.readInfo(kInfoFinger, 2U, v, &err, 1500U, 1);
            char b[256];
            snprintf(b, sizeof(b), "prime id1 try%d -> status=%d payload=%02x %02x", i, st, v.size() > 0 ? v[0] : 0, v.size() > 1 ? v[1] : 0);
            note(b);
            primed = (st == kStatusOk);
            if (!primed) {
                tmp.usb_.drainInEndpoint(40U, 4U);
                usleep(100000U);
            }
        }
        if (!primed)
            return finish(false, "RESULT: link not warm (prime failed x3)");
        if (rawOnce("version 0x30", kCmdVersion, nullptr, 0, 1500U) != kStatusOk)
            return finish(false, "RESULT: version failed");
        std::vector<uint8_t> vg;
        tmp.readInfo(kInfoWidth, 1U, vg, &err, 1500U, 1);
        const uint32_t w = vg.empty() ? 0U : vg[0];
        tmp.readInfo(kInfoHeight, 1U, vg, &err, 1500U, 1);
        const uint32_t h = vg.empty() ? 0U : vg[0];
        {
            char b[256];
            snprintf(b, sizeof(b), "geometry=%ux%u", w, h);
            note(b);
        }
        if (w < 16U || w > 512U || h < 16U || h > 512U || static_cast<size_t>(w) * h > kRxCapacity - 8U)
            return finish(false, "RESULT: geometry unusable, aborting (no guessing)");
        tmp.width_ = w;
        tmp.height_ = h;
        {
            const uint8_t pl[1] {0x78U};
            int st = rawOnce("perturb 0x82{78}", kCmdCustom, pl, sizeof(pl), 1500U);
            if (st < 0) {
                note("perturb transport-failed pre-touch; one drain+retry:");
                tmp.usb_.clearStalls();
                tmp.usb_.drainInEndpoint(40U, 8U);
                usleep(100000U);
                st = rawOnce("perturb retry", kCmdCustom, pl, sizeof(pl), 1500U);
            }
            if (st != kStatusOk)
                return finish(false, "RESULT: perturb refused/failed, aborting before touch");
        }
        note("READY: polling id2 up to 25s — press and HOLD (do not lift yet)");
        bool fingerDown = false;
        {
            const auto t0 = std::chrono::steady_clock::now();
            int last = -1;
            int errs = 0;
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() < 25000) {
                std::vector<uint8_t> fv;
                const int st = tmp.readInfo(0x02U, 1U, fv, &err, 400U, 1);
                if (st == kStatusOk && !fv.empty()) {
                    errs = 0;
                    if (fv[0] != last) {
                        char b[128];
                        snprintf(b, sizeof(b), "id2=%d", fv[0]);
                        note(b);
                        last = fv[0];
                    }
                    if (fv[0] == 0x01U) {
                        fingerDown = true;
                        break;
                    }
                } else if (++errs == 10) {
                    note("10 consecutive poll transport errors");
                }
                usleep(50000U);
            }
        }
        if (!fingerDown)
            return finish(false, "RESULT: finger never seen via id2");
        note("FINGER EDGE; cap12: trigger -> 0xA6 write-only -> silent 6s (finger held) -> read reply same session -> 0x8B (reopen fallback)");
        const auto edgeT0 = std::chrono::steady_clock::now();
        auto elapsedMs = [&]() {
            return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - edgeT0).count());
        };
        {
            const uint8_t pl[2] {0x02U, 0x00U};
            const int tst = rawOnce("trigger 0x3B{02,00}", 0x3BU, pl, sizeof(pl), 3000U);
            char b[256];
            snprintf(b, sizeof(b), "t=+%lldms trigger done status=%d", elapsedMs(), tst);
            note(b);
        }
        {
            uint8_t fr[8] {};
            const int fl = encodeFrame(0xA6U, nullptr, 0, fr, sizeof(fr));
            const bool wok = (fl > 0) && tmp.usb_.bulkWrite(fr, static_cast<size_t>(fl), 3000U, &err);
            char b[512];
            snprintf(b, sizeof(b), "t=+%lldms 0xA6 write-only ok=%d err=%s", elapsedMs(), wok ? 1 : 0, err.c_str());
            note(b);
            if (!wok)
                return finish(false, "RESULT: 0xA6 write failed");
        }
        note("silent wait 6s: no USB traffic; finger must stay DOWN...");
        usleep(6000000U);
        {
            char b[256];
            snprintf(b, sizeof(b), "t=+%lldms wait done; reading image-state (same session)", elapsedMs());
            note(b);
        }
        const size_t total = static_cast<size_t>(w) * h;
        const uint8_t pl4[4] {
            static_cast<uint8_t>((kSramImageAddr >> 8U) & 0xFFU),
            static_cast<uint8_t>(kSramImageAddr & 0xFFU),
            static_cast<uint8_t>((total >> 8U) & 0xFFU),
            static_cast<uint8_t>(total & 0xFFU),
        };
        int rst = -1;
        const int ast = rawOnce("image-state-2 0xA6", 0xA6U, nullptr, 0, 6000U);
        {
            char b[512];
            snprintf(b, sizeof(b), "t=+%lldms image-state-2 status=%d payload[%zu]=%s", elapsedMs(), ast, tmp.lastPayloadLen_, hexPayload().c_str());
            note(b);
        }
        if (ast == kStatusOk) {
            rst = rawTolerant("readsram 0x8B same-session", kCmdReadSram, pl4, sizeof(pl4), kSramTimeoutMs);
        } else {
            note("same-session state read failed; reopen fallback then 0x8B:");
            tmp.usb_.close();
            usleep(300000U);
            if (tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, &err)) {
                tmp.usb_.clearStalls();
                tmp.usb_.drainInEndpoint(40U, 8U);
                usleep(100000U);
                std::vector<uint8_t> v;
                const int stv = tmp.readInfo(kInfoFinger, 2U, v, &err, 1500U, 2);
                char b[512];
                snprintf(b, sizeof(b), "t=+%lldms after-reopen prime id1 status=%d err=%s", elapsedMs(), stv, err.c_str());
                note(b);
                rst = rawTolerant("readsram 0x8B after-reopen", kCmdReadSram, pl4, sizeof(pl4), kSramTimeoutMs);
            } else {
                char b[512];
                snprintf(b, sizeof(b), "t=+%lldms REOPEN FAILED err=%s", elapsedMs(), err.c_str());
                note(b);
            }
        }
        {
            char b[512];
            snprintf(b, sizeof(b), "t=+%lldms after edge: 0x8B done status=%d payload=%zu", elapsedMs(), rst, tmp.lastPayloadLen_);
            note(b);
        }
        if (rst != kStatusOk)
            return finish(false, "RESULT: ReadSram refused/failed");
        if (tmp.lastPayloadLen_ < total) {
            char b[256];
            snprintf(b, sizeof(b), "short image payload=%zu total=%zu", tmp.lastPayloadLen_, total);
            note(b);
            return finish(false, "RESULT: short image");
        }
        uint8_t mn = 255U, mx = 0U;
        uint64_t sum = 0;
        for (size_t i = 0; i < total; i++) {
            const uint8_t px = tmp.rx_[4U + i];
            mn = std::min(mn, px);
            mx = std::max(mx, px);
            sum += px;
        }
        {
            char b[256];
            snprintf(b, sizeof(b), "IMAGE stats min=%u max=%u mean=%llu", mn, mx, static_cast<unsigned long long>(sum / total));
            note(b);
        }
        if (!arg.empty()) {
            FILE *f = fopen(arg.c_str(), "wb");
            if (f) {
                fprintf(f, "P5\n%u %u\n255\n", w, h);
                fwrite(tmp.rx_.data() + 4U, 1, total, f);
                fclose(f);
                note("saved raw PGM to arg path");
            }
        }
        return finish(true, "RESULT: CAPTURE OK");
    }

    if (tool == "watch") {
        // Signal monitor: poll id1 (image status), id2 (finger), 0xA6 (image
        // state) and print transitions. Used to learn finger signalling.
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        usleep(100000U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string err;
        // No perturbation here: pure signal observation (id1/id2 only).
        std::string log;
        int lastId1 = -1, lastId2 = -1, lastA6 = -1;
        const auto t0 = std::chrono::steady_clock::now();
        for (int tick = 0; tick < 300; tick++) {
            std::vector<uint8_t> v1, v2;
            const int s1 = tmp.readInfo(kInfoFinger, 2U, v1, &err);
            const int id1 = (s1 == kStatusOk && v1.size() >= 2U)
                                  ? static_cast<int>((static_cast<unsigned>(v1[0]) << 8U) | v1[1])
                                  : -100 - s1;
            const int s2 = tmp.readInfo(0x02U, 1U, v2, &err);
            const int id2 = (s2 == kStatusOk && !v2.empty()) ? v2[0] : -100 - s2;
            int a6 = lastA6;
            if (tick % 5 == 0) {
                const int sa = tmp.command(0xA6U, nullptr, 0, kCmdTimeoutMs, &err);
                a6 = (sa == kStatusOk && tmp.lastPayloadLen_ >= 2U)
                         ? static_cast<int>((static_cast<unsigned>(tmp.rx_[4]) << 8U) | tmp.rx_[5])
                         : -100 - sa;
            }
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (id1 != lastId1 || id2 != lastId2 || a6 != lastA6 || tick % 10 == 0) {
                char b[192];
                snprintf(b, sizeof(b), "t=%.1f id1=%04x id2=%d a6=%04x", t, id1 & 0xFFFF, id2, a6 & 0xFFFF);
                log += b;
                log += "\n";
                fprintf(stderr, "[watch] %s\n", b);
                fflush(stderr);
            }
            lastId1 = id1;
            lastId2 = id2;
            lastA6 = a6;
            usleep(100000U);
        }
        tmp.usb_.close();
        outputOut = log;
        return true;
    }

    if (tool == "cap5") {
        // After finger edge: send NOTHING, just drain IN for up to 25s to
        // see whether/when the device streams the captured image.
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        usleep(100000U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string err;
        std::string log;
        auto note = [&](const std::string &s) {
            log += s;
            log += "\n";
            fprintf(stderr, "[cap5] %s\n", s.c_str());
            fflush(stderr);
        };
        auto hexPrefix = [&](const uint8_t *p, size_t n) {
            std::string s;
            char b[8];
            for (size_t i = 0; i < n && i < 16U; i++) {
                snprintf(b, sizeof(b), "%02x ", p[i]);
                s += b;
            }
            return s;
        };
        {
            std::vector<uint8_t> ist;
            const int istSt = tmp.readInfo(kInfoFinger, 2U, ist, &err);
            char b[256];
            snprintf(b, sizeof(b), "prime id1 -> status=%d payload=%02x %02x", istSt, ist.size() > 0 ? ist[0] : 0, ist.size() > 1 ? ist[1] : 0);
            note(b);
        }
        report:;
        {
            const int st = tmp.command(kCmdVersion, nullptr, 0, kCmdTimeoutMs, &err);
            char b[256];
            snprintf(b, sizeof(b), "version -> status=%d", st);
            note(b);
        }
        std::vector<uint8_t> vg;
        tmp.readInfo(kInfoWidth, 1U, vg, &err);
        const uint32_t w = vg.empty() ? 80U : vg[0];
        tmp.readInfo(kInfoHeight, 1U, vg, &err);
        const uint32_t h = vg.empty() ? 128U : vg[0];
        tmp.width_ = w;
        tmp.height_ = h;
        note("waiting up to 20s for FRESH finger press...");
        bool fingerDown = false;
        {
            const auto t0 = std::chrono::steady_clock::now();
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() < 20000) {
                std::vector<uint8_t> fv;
                if (tmp.readInfo(0x02U, 1U, fv, &err) == kStatusOk && !fv.empty() && fv[0] == 0x01U) {
                    fingerDown = true;
                    break;
                }
                usleep(50000U);
            }
        }
        if (!fingerDown) {
            tmp.usb_.close();
            outputOut = log + "RESULT: no finger edge\n";
            if (errorOut)
                *errorOut = "finger not detected";
            return false;
        }
        note("edge detected; now ONLY reading IN for up to 25s (no OUT)...");
        std::vector<uint8_t> stream;
        {
            std::vector<uint8_t> buf(16384);
            const auto t0 = std::chrono::steady_clock::now();
            int idleMs = 0;
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() < 25000) {
                size_t got = 0;
                bool timedOut = false;
                std::string rerr;
                const bool ok = tmp.usb_.bulkRead(buf.data(), buf.size(), got, 500U, &timedOut, &rerr);
                const long long el = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
                if (ok && got > 0) {
                    char b[256];
                    snprintf(b, sizeof(b), "t=%lldms chunk +%zu (total %zu) first=%s", el, got, stream.size() + got, hexPrefix(buf.data(), got).c_str());
                    note(b);
                    stream.insert(stream.end(), buf.begin(), buf.begin() + static_cast<long>(got));
                    idleMs = 0;
                } else if (timedOut) {
                    idleMs += 500;
                } else {
                    char b[256];
                    snprintf(b, sizeof(b), "t=%lldms read error: %s", el, rerr.c_str());
                    note(b);
                    break;
                }
            }
        }
        if (!arg.empty() && !stream.empty()) {
            FILE *f = fopen((arg + ".stream").c_str(), "wb");
            if (f) {
                fwrite(stream.data(), 1, stream.size(), f);
                fclose(f);
            }
        }
        {
            char b[256];
            snprintf(b, sizeof(b), "stream total=%zu first=%s", stream.size(), hexPrefix(stream.data(), stream.size()).c_str());
            note(b);
        }
        int ast = tmp.command(0xA6U, nullptr, 0, kCmdTimeoutMs, &err);
        {
            char b[256];
            snprintf(b, sizeof(b), "A6 after stream -> status=%d payload[%zu]=%s err=%s", ast, tmp.lastPayloadLen_, hexPrefix(tmp.rx_.data() + 4U, tmp.lastPayloadLen_).c_str(), err.c_str());
            note(b);
        }
        if (ast < 0) {
            note("A6 failed; reopening USB and retrying once...");
            tmp.usb_.close();
            usleep(200000U);
            if (tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, &err)) {
                tmp.usb_.clearStalls();
                tmp.usb_.drainInEndpoint(40U, 8U);
                usleep(100000U);
                ast = tmp.command(0xA6U, nullptr, 0, kCmdTimeoutMs, &err);
                char b[256];
                snprintf(b, sizeof(b), "A6 after reopen -> status=%d payload[%zu]=%s err=%s", ast, tmp.lastPayloadLen_, hexPrefix(tmp.rx_.data() + 4U, tmp.lastPayloadLen_).c_str(), err.c_str());
                note(b);
            }
        }
        NTIDGrayFrame frame {};
        bool weak = false;
        const bool ok = tmp.captureFrame(frame, weak, &err);
        {
            char b[256];
            snprintf(b, sizeof(b), "readsram ok=%d weak=%d %ux%u err=%s", ok ? 1 : 0, weak ? 1 : 0, frame.width, frame.height, err.c_str());
            note(b);
        }
        if (ok && !weak && !arg.empty()) {
            FILE *f = fopen(arg.c_str(), "wb");
            if (f) {
                fprintf(f, "P5\n%u %u\n255\n", frame.width, frame.height);
                fwrite(frame.pixels.data(), 1, frame.pixels.size(), f);
                fclose(f);
            }
        }
        tmp.usb_.close();
        outputOut = log + (ok ? "RESULT: capture OK\n" : "RESULT: capture failed\n");
        return ok;
    }

    if (tool == "cap4") {
        // No-trigger capture: fresh finger edge -> 0xA6 -> ReadSram.
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        usleep(100000U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string err;
        std::string log;
        auto note = [&](const std::string &s) {
            log += s;
            log += "\n";
            fprintf(stderr, "[cap4] %s\n", s.c_str());
            fflush(stderr);
        };
        auto hexPrefix = [&](const uint8_t *p, size_t n) {
            std::string s;
            char b[8];
            for (size_t i = 0; i < n && i < 16U; i++) {
                snprintf(b, sizeof(b), "%02x ", p[i]);
                s += b;
            }
            return s;
        };
        auto report = [&](const char *name, int st) {
            char b[640];
            snprintf(b,
                     sizeof(b),
                     "%s -> status=%d payload[%zu]=%s%s%s",
                     name,
                     st,
                     tmp.lastPayloadLen_,
                     hexPrefix(tmp.rx_.data() + 4U, tmp.lastPayloadLen_).c_str(),
                     st < 0 ? " err=" : "",
                     st < 0 ? err.c_str() : "");
            note(b);
            return st;
        };
        {
            std::vector<uint8_t> ist;
            const int istSt = tmp.readInfo(kInfoFinger, 2U, ist, &err);
            char b[256];
            snprintf(b, sizeof(b), "prime id1 -> status=%d payload=%02x %02x", istSt, ist.size() > 0 ? ist[0] : 0, ist.size() > 1 ? ist[1] : 0);
            note(b);
        }
        report("version 0x30", tmp.command(kCmdVersion, nullptr, 0, kCmdTimeoutMs, &err));
        std::vector<uint8_t> vg;
        tmp.readInfo(kInfoWidth, 1U, vg, &err);
        const uint32_t w = vg.empty() ? 80U : vg[0];
        tmp.readInfo(kInfoHeight, 1U, vg, &err);
        const uint32_t h = vg.empty() ? 128U : vg[0];
        tmp.width_ = w;
        tmp.height_ = h;
        note("waiting up to 20s for FRESH finger press (lift first, then press)...");
        bool fingerDown = false;
        {
            const auto t0 = std::chrono::steady_clock::now();
            int last = -1;
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() < 20000) {
                std::vector<uint8_t> fv;
                if (tmp.readInfo(0x02U, 1U, fv, &err) == kStatusOk && !fv.empty()) {
                    if (fv[0] != last) {
                        char b[64];
                        snprintf(b, sizeof(b), "id2=%d", fv[0]);
                        note(b);
                        last = fv[0];
                    }
                    if (fv[0] == 0x01U) {
                        fingerDown = true;
                        break;
                    }
                }
                usleep(50000U);
            }
        }
        if (!fingerDown) {
            tmp.usb_.close();
            outputOut = log + "RESULT: no fresh finger edge\n";
            if (errorOut)
                *errorOut = "finger not detected";
            return false;
        }
        note("finger edge detected; NO trigger, going straight to image-state");
        usleep(300000U);
        int ast = tmp.command(0xA6U, nullptr, 0, kCmdTimeoutMs, &err);
        report("image-state 0xA6 (no trigger)", ast);
        if (ast < 0) {
            note("A6 write failed; polling readiness up to 10s...");
            for (int sec = 0; sec < 10 && ast < 0; sec++) {
                ast = tmp.command(0xA6U, nullptr, 0, 400U, &err);
                if (ast >= 0)
                    report("image-state 0xA6 (retry)", ast);
                usleep(500000U);
            }
        }
        NTIDGrayFrame frame {};
        bool weak = false;
        const bool ok = tmp.captureFrame(frame, weak, &err);
        {
            char b[256];
            snprintf(b, sizeof(b), "readsram ok=%d weak=%d %ux%u err=%s", ok ? 1 : 0, weak ? 1 : 0, frame.width, frame.height, err.c_str());
            note(b);
        }
        if (ok && !weak && !arg.empty()) {
            FILE *f = fopen(arg.c_str(), "wb");
            if (f) {
                fprintf(f, "P5\n%u %u\n255\n", frame.width, frame.height);
                fwrite(frame.pixels.data(), 1, frame.pixels.size(), f);
                fclose(f);
            }
        }
        tmp.usb_.close();
        outputOut = log + (ok ? "RESULT: capture OK\n" : "RESULT: capture failed\n");
        return ok;
    }

    if (tool == "cap3") {
        // Finger-gated trigger, then drain whatever the device streams on IN
        // (post-trigger device stops accepting OUT until the image is read),
        // then 0xA6 + ReadSram. Stream bytes are saved next to arg (.stream).
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        usleep(100000U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string err;
        std::string log;
        auto note = [&](const std::string &s) {
            log += s;
            log += "\n";
            fprintf(stderr, "[cap3] %s\n", s.c_str());
            fflush(stderr);
        };
        auto hexPrefix = [&](const uint8_t *p, size_t n) {
            std::string s;
            char b[8];
            for (size_t i = 0; i < n && i < 16U; i++) {
                snprintf(b, sizeof(b), "%02x ", p[i]);
                s += b;
            }
            return s;
        };
        auto report = [&](const char *name, int st) {
            char b[640];
            snprintf(b,
                     sizeof(b),
                     "%s -> status=%d payload[%zu]=%s%s%s",
                     name,
                     st,
                     tmp.lastPayloadLen_,
                     hexPrefix(tmp.rx_.data() + 4U, tmp.lastPayloadLen_).c_str(),
                     st < 0 ? " err=" : "",
                     st < 0 ? err.c_str() : "");
            note(b);
            return st;
        };

        {
            std::vector<uint8_t> ist;
            const int istSt = tmp.readInfo(kInfoFinger, 2U, ist, &err);
            char b[256];
            snprintf(b, sizeof(b), "prime id1 -> status=%d payload=%02x %02x", istSt, ist.size() > 0 ? ist[0] : 0, ist.size() > 1 ? ist[1] : 0);
            note(b);
        }
        report("version 0x30", tmp.command(kCmdVersion, nullptr, 0, kCmdTimeoutMs, &err));
        std::vector<uint8_t> vg;
        tmp.readInfo(kInfoWidth, 1U, vg, &err);
        const uint32_t w = vg.empty() ? 80U : vg[0];
        tmp.readInfo(kInfoHeight, 1U, vg, &err);
        const uint32_t h = vg.empty() ? 128U : vg[0];
        tmp.width_ = w;
        tmp.height_ = h;
        note("waiting up to 20s for finger via id2==1...");
        bool fingerDown = false;
        {
            const auto t0 = std::chrono::steady_clock::now();
            int last = -1;
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() < 20000) {
                std::vector<uint8_t> fv;
                if (tmp.readInfo(0x02U, 1U, fv, &err) == kStatusOk && !fv.empty()) {
                    if (fv[0] != last) {
                        char b[64];
                        snprintf(b, sizeof(b), "id2=%d", fv[0]);
                        note(b);
                        last = fv[0];
                    }
                    if (fv[0] == 0x01U) {
                        fingerDown = true;
                        break;
                    }
                }
                usleep(50000U);
            }
        }
        if (!fingerDown) {
            tmp.usb_.close();
            outputOut = log + "RESULT: finger not detected\n";
            if (errorOut)
                *errorOut = "finger not detected";
            return false;
        }
        note("finger down; trigger 0x3B{02,00}");
        {
            const uint8_t pl[2] {0x02U, 0x00U};
            report("trigger", tmp.command(0x3BU, pl, sizeof(pl), kCmdTimeoutMs, &err));
        }
        // Post-trigger: device stops accepting OUT (NotResponding) while it
        // captures. Poll 0xA6 readiness for up to 30s (user lifts finger
        // after a few seconds), draining any late IN stream once at ~8s.
        std::vector<uint8_t> stream;
        {
            const auto t0 = std::chrono::steady_clock::now();
            bool a6ok = false;
            bool drained = false;
            for (int sec = 0; sec < 15 && !a6ok; sec++) {
                const int st = tmp.command(0xA6U, nullptr, 0, 400U, &err);
                if (st >= 0) {
                    char b[256];
                    snprintf(b, sizeof(b), "A6 ready after ~%ds status=%d payload=%s", sec, st, hexPrefix(tmp.rx_.data() + 4U, tmp.lastPayloadLen_).c_str());
                    note(b);
                    a6ok = true;
                    break;
                }
                if (sec == 8 && !drained) {
                    drained = true;
                    std::vector<uint8_t> buf(16384);
                    for (int i = 0; i < 3; i++) {
                        size_t got = 0;
                        bool timedOut = false;
                        std::string rerr;
                        const bool rok = tmp.usb_.bulkRead(buf.data(), buf.size(), got, 500U, &timedOut, &rerr);
                        if (rok && got > 0) {
                            char b[256];
                            snprintf(b, sizeof(b), "late stream +%zu first=%s", got, hexPrefix(buf.data(), got).c_str());
                            note(b);
                            stream.insert(stream.end(), buf.begin(), buf.begin() + static_cast<long>(got));
                        } else {
                            break;
                        }
                    }
                }
                usleep(500000U);
            }
            char b[256];
            snprintf(b, sizeof(b), "post-trigger poll done a6ok=%d stream=%zu elapsed=%lldms", a6ok ? 1 : 0, stream.size(), static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()));
            note(b);
        }
        if (!arg.empty() && !stream.empty()) {
            FILE *f = fopen((arg + ".stream").c_str(), "wb");
            if (f) {
                fwrite(stream.data(), 1, stream.size(), f);
                fclose(f);
            }
        }
        NTIDGrayFrame frame {};
        bool weak = false;
        const bool ok = tmp.captureFrame(frame, weak, &err);
        {
            char b[256];
            snprintf(b, sizeof(b), "readsram ok=%d weak=%d %ux%u err=%s", ok ? 1 : 0, weak ? 1 : 0, frame.width, frame.height, err.c_str());
            note(b);
        }
        if (ok && !weak && !arg.empty()) {
            FILE *f = fopen(arg.c_str(), "wb");
            if (f) {
                fprintf(f, "P5\n%u %u\n255\n", frame.width, frame.height);
                fwrite(frame.pixels.data(), 1, frame.pixels.size(), f);
                fclose(f);
            }
        }
        tmp.usb_.close();
        outputOut = log + (ok ? "RESULT: capture OK\n" : "RESULT: capture failed\n");
        return ok;
    }

    if (tool == "cap2") {
        // Long-window capture: poll id2 for finger (no perturb first);
        // on finger-down: trigger 0x3B{02,00} -> 0xA6 -> ReadSram.
        // If that fails, perturb 0x82{78} and retry the whole sequence.
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        usleep(100000U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string err;
        std::string log;
        auto note = [&](const std::string &s) {
            log += s;
            log += "\n";
            fprintf(stderr, "[cap2] %s\n", s.c_str());
            fflush(stderr);
        };
        auto hexPayload = [&]() {
            std::string s;
            char b[8];
            const size_t n = std::min<size_t>(tmp.lastPayloadLen_, 16U);
            for (size_t i = 0; i < n; i++) {
                snprintf(b, sizeof(b), "%02x ", tmp.rx_[4U + i]);
                s += b;
            }
            return s;
        };
        auto report = [&](const char *name, int st) {
            char b[640];
            snprintf(b,
                     sizeof(b),
                     "%s -> status=%d payload[%zu]=%s%s%s",
                     name,
                     st,
                     tmp.lastPayloadLen_,
                     hexPayload().c_str(),
                     st < 0 ? " err=" : "",
                     st < 0 ? err.c_str() : "");
            note(b);
            return st;
        };
        auto waitFinger = [&](int seconds) {
            int last = -1;
            const auto t0 = std::chrono::steady_clock::now();
            while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() < seconds * 1000) {
                std::vector<uint8_t> fv;
                const int st = tmp.readInfo(0x02U, 1U, fv, &err);
                if (st == kStatusOk && !fv.empty()) {
                    if (fv[0] != last) {
                        char b[128];
                        snprintf(b, sizeof(b), "id2=%d", fv[0]);
                        note(b);
                        last = fv[0];
                    }
                    if (fv[0] == 0x01U)
                        return true;
                }
                usleep(50000U);
            }
            return false;
        };
        auto tryCapture = [&](const char *label) {
            char b[256];
            {
                const uint8_t pl[2] {0x02U, 0x00U};
                snprintf(b, sizeof(b), "%s trigger", label);
                report(b, tmp.command(0x3BU, pl, sizeof(pl), kCmdTimeoutMs, &err));
            }
            report("image-state 0xA6", tmp.command(0xA6U, nullptr, 0, kCmdTimeoutMs, &err));
            usleep(50000U);
            NTIDGrayFrame frame {};
            bool weak = false;
            const bool ok = tmp.captureFrame(frame, weak, &err);
            snprintf(b, sizeof(b), "%s readsram ok=%d weak=%d %ux%u err=%s", label, ok ? 1 : 0, weak ? 1 : 0, frame.width, frame.height, err.c_str());
            note(b);
            if (ok && !weak && !arg.empty()) {
                FILE *f = fopen(arg.c_str(), "wb");
                if (f) {
                    fprintf(f, "P5\n%u %u\n255\n", frame.width, frame.height);
                    fwrite(frame.pixels.data(), 1, frame.pixels.size(), f);
                    fclose(f);
                }
            }
            return ok;
        };

        report("version 0x30", tmp.command(kCmdVersion, nullptr, 0, kCmdTimeoutMs, &err));
        std::vector<uint8_t> vg;
        tmp.readInfo(kInfoWidth, 1U, vg, &err);
        const uint32_t w = vg.empty() ? 80U : vg[0];
        tmp.readInfo(kInfoHeight, 1U, vg, &err);
        const uint32_t h = vg.empty() ? 128U : vg[0];
        tmp.width_ = w;
        tmp.height_ = h;
        {
            char b[128];
            snprintf(b, sizeof(b), "geometry=%ux%u; waiting up to 20s for finger...", w, h);
            note(b);
        }
        bool ok = false;
        if (waitFinger(20)) {
            note("finger down (id2==1); attempt A (no perturb)");
            ok = tryCapture("A");
        }
        if (!ok) {
            const uint8_t pl[1] {0x78U};
            report("perturb 0x82{78}", tmp.custom(pl, sizeof(pl), &err));
            note("waiting up to 30s for finger after perturb...");
            if (waitFinger(30)) {
                note("finger down; attempt B (after perturb)");
                ok = tryCapture("B");
            }
        }
        tmp.usb_.close();
        outputOut = log + (ok ? "RESULT: capture OK\n" : "RESULT: capture failed\n");
        if (!ok && errorOut && errorOut->empty())
            *errorOut = "capture failed (see log)";
        return ok;
    }

    if (tool == "threadcap") {
        // Windows-driver ThreadProc capture path:
        //   0x82{78} perturb -> finger gate (ReadInfo id2==1)
        //   -> 0x3B{02,00} trigger -> 0xA6 image state -> 0x8B ReadSram.
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        usleep(100000U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string err;
        std::string log;
        auto note = [&](const std::string &s) {
            log += s;
            log += "\n";
            fprintf(stderr, "[threadcap] %s\n", s.c_str());
            fflush(stderr);
        };
        auto hexPayload = [&]() {
            std::string s;
            char b[8];
            const size_t n = std::min<size_t>(tmp.lastPayloadLen_, 16U);
            for (size_t i = 0; i < n; i++) {
                snprintf(b, sizeof(b), "%02x ", tmp.rx_[4U + i]);
                s += b;
            }
            return s;
        };
        auto report = [&](const char *name, int st) {
            char b[640];
            snprintf(b,
                     sizeof(b),
                     "%s -> status=%d payload[%zu]=%s%s%s",
                     name,
                     st,
                     tmp.lastPayloadLen_,
                     hexPayload().c_str(),
                     st < 0 ? " err=" : "",
                     st < 0 ? err.c_str() : "");
            note(b);
            return st;
        };

        report("version 0x30", tmp.command(kCmdVersion, nullptr, 0, kCmdTimeoutMs, &err));
        std::vector<uint8_t> vg;
        tmp.readInfo(kInfoWidth, 1U, vg, &err);
        const uint32_t w = vg.empty() ? 80U : vg[0];
        tmp.readInfo(kInfoHeight, 1U, vg, &err);
        const uint32_t h = vg.empty() ? 128U : vg[0];
        tmp.width_ = w;
        tmp.height_ = h;
        {
            char b[128];
            snprintf(b, sizeof(b), "geometry=%ux%u", w, h);
            note(b);
        }
        {
            const uint8_t pl[1] {0x78U};
            const int st = report("perturb 0x82{78}", tmp.custom(pl, sizeof(pl), &err));
            if (st < 0) {
                tmp.usb_.clearStalls();
                tmp.usb_.drainInEndpoint(40U, 8U);
                usleep(50000U);
            }
        }
        note("waiting for finger via id2==1 (up to 25s)...");
        bool fingerDown = false;
        int lastId2 = -1;
        int transportErrs = 0;
        const auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count() < 25000) {
            std::vector<uint8_t> fv;
            const int st = tmp.readInfo(0x02U, 1U, fv, &err);
            if (st == kStatusOk && !fv.empty()) {
                transportErrs = 0;
                if (fv[0] != lastId2) {
                    char b[128];
                    snprintf(b, sizeof(b), "id2=%d", fv[0]);
                    note(b);
                    lastId2 = fv[0];
                }
                if (fv[0] == 0x01U) {
                    fingerDown = true;
                    break;
                }
            } else {
                if (++transportErrs == 10) {
                    tmp.usb_.clearStalls();
                    tmp.usb_.drainInEndpoint(40U, 8U);
                }
            }
            usleep(50000U);
        }
        if (!fingerDown) {
            tmp.usb_.close();
            outputOut = log + "RESULT: finger never reported via id2\n";
            if (errorOut)
                *errorOut = "finger not detected via id2";
            return false;
        }
        note("finger down; trigger 0x3B{02,00}");
        {
            const uint8_t pl[2] {0x02U, 0x00U};
            report("trigger 0x3B{02,00}", tmp.command(0x3BU, pl, sizeof(pl), kCmdTimeoutMs, &err));
        }
        report("image-state 0xA6", tmp.command(0xA6U, nullptr, 0, kCmdTimeoutMs, &err));
        usleep(50000U);
        NTIDGrayFrame frame {};
        bool weak = false;
        const bool ok = tmp.captureFrame(frame, weak, &err);
        {
            char b[256];
            snprintf(b, sizeof(b), "readsram ok=%d weak=%d %ux%u err=%s", ok ? 1 : 0, weak ? 1 : 0, frame.width, frame.height, err.c_str());
            note(b);
        }
        if (ok && !weak && !arg.empty()) {
            FILE *f = fopen(arg.c_str(), "wb");
            if (f) {
                fprintf(f, "P5\n%u %u\n255\n", frame.width, frame.height);
                fwrite(frame.pixels.data(), 1, frame.pixels.size(), f);
                fclose(f);
            }
        }
        tmp.usb_.close();
        outputOut = log + (ok ? "RESULT: capture OK\n" : "RESULT: ReadSram failed\n");
        return ok;
    }

    if (tool == "probe2") {
        // Single-shot independent probes; record status+payload for each.
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        tmp.rx_.assign(kRxCapacity, 0);
        std::string log;
        std::string err;
        auto hexPayload = [&]() {
            std::string s;
            char b[8];
            const size_t n = std::min<size_t>(tmp.lastPayloadLen_, 16U);
            for (size_t i = 0; i < n; i++) {
                snprintf(b, sizeof(b), "%02x ", tmp.rx_[4U + i]);
                s += b;
            }
            return s;
        };
        auto probe = [&](const char *name, int st) {
            char b[640];
            snprintf(b, sizeof(b), "%s -> status=%d (%s) payload[%zu]=%s%s%s", name, st, st >= 0 ? (::statusStr(st)) : "transport", tmp.lastPayloadLen_, hexPayload().c_str(), st < 0 ? " err=" : "", st < 0 ? err.c_str() : "");
            log += b;
            log += "\n";
            fprintf(stderr, "[probe2] %s\n", b);
            return st;
        };
        {
            const uint8_t pl[1] {0x70U};
            probe("initial wake 0x82{70}", tmp.custom(pl, sizeof(pl), &err));
        }
        probe("version 0x30", tmp.command(kCmdVersion, nullptr, 0, kCmdTimeoutMs, &err));
        {
            const uint8_t pl[1] {0x01U};
            probe("sso-state 0x3B{01}", tmp.command(0x3BU, pl, sizeof(pl), kCmdTimeoutMs, &err));
        }
        probe("image-state 0xA6", tmp.command(0xA6U, nullptr, 0, kCmdTimeoutMs, &err));
        std::vector<uint8_t> v;
        int st = tmp.readInfo(0x02U, 1U, v, &err);
        probe("finger 0x80{02,01}", st);
        bool fingerDown = (st == kStatusOk && !v.empty() && v[0] == 0x01U);
        probe("enroll-times 0xA5 (MoC)", tmp.command(0xA5U, nullptr, 0, kCmdTimeoutMs, &err));
        {
            const uint8_t pl[1] {0x78U};
            probe("perturb 0x82{78}", tmp.custom(pl, sizeof(pl), &err));
        }
        probe("writeinfo-mode {01,01,01} after 82{78}", tmp.writeInfo(0x01U, 0x01U, &err));
        if (!fingerDown) {
            fprintf(stderr, "[probe2] waiting for finger (id2==1) up to 20s — press the sensor now\n");
            for (int i = 0; i < 400 && !fingerDown; i++) {
                std::vector<uint8_t> fv;
                if (tmp.readInfo(0x02U, 1U, fv, &err) == kStatusOk && !fv.empty() && fv[0] == 0x01U)
                    fingerDown = true;
                usleep(50000U);
            }
            fprintf(stderr, "[probe2] fingerDown=%d\n", fingerDown ? 1 : 0);
        }
        if (fingerDown) {
            probe("scanmode {00,01,6C} (finger down)", tmp.writeInfo(0x00U, 0x6CU, &err));
            const uint8_t pl[2] {0x02U, 0x00U};
            probe("trigger 0x3B{02,00}", tmp.command(0x3BU, pl, sizeof(pl), kCmdTimeoutMs, &err));
            probe("image-state2 0xA6", tmp.command(0xA6U, nullptr, 0, kCmdTimeoutMs, &err));
            // geometry for a possible ReadSram attempt
            std::vector<uint8_t> vg;
            tmp.readInfo(kInfoWidth, 1U, vg, &err);
            const uint32_t w = vg.empty() ? 80U : vg[0];
            tmp.readInfo(kInfoHeight, 1U, vg, &err);
            const uint32_t h = vg.empty() ? 128U : vg[0];
            tmp.width_ = w;
            tmp.height_ = h;
            const size_t total = static_cast<size_t>(w) * h;
            const uint8_t pl4[4] {
                static_cast<uint8_t>((kSramImageAddr >> 8U) & 0xFFU),
                static_cast<uint8_t>(kSramImageAddr & 0xFFU),
                static_cast<uint8_t>((total >> 8U) & 0xFFU),
                static_cast<uint8_t>(total & 0xFFU),
            };
            const int rst = tmp.command(kCmdReadSram, pl4, sizeof(pl4), kSramTimeoutMs, &err);
            probe("readsram 0x8B (finger down)", rst);
            if (rst == kStatusOk && !arg.empty()) {
                FILE *f = fopen(arg.c_str(), "wb");
                if (f) {
                    fprintf(f, "P5\n%u %u\n255\n", w, h);
                    if (tmp.lastPayloadLen_ >= total)
                        fwrite(tmp.rx_.data() + 4U, 1, total, f);
                    fclose(f);
                }
            }
        }
        tmp.usb_.close();
        outputOut = log;
        return true;
    }

    if (tool == "first") {
        // HANDOFF cold-start sequence, stop at first non-OK status.
        NTIDFt9365Sensor tmp;
        tmp.initOpts_.verbose = true;
        uint16_t pid = 0;
        if (!NTIDFt9365Sensor::findPresentDevice(pid)) {
            if (errorOut)
                *errorOut = "no FT9365 device";
            return false;
        }
        if (!tmp.usb_.open(kFt9365VendorID, pid, kFt9365Interface, kFt9365EpOut, kFt9365EpIn, errorOut))
            return false;
        tmp.usb_.clearStalls();
        tmp.usb_.drainInEndpoint(40U, 8U);
        tmp.rx_.assign(kRxCapacity, 0);

        std::string log;
        auto step = [&](const char *name, int st) {
            char b[256];
            snprintf(b, sizeof(b), "%s -> status=%d (%s)", name, st, st >= 0 ? (::statusStr(st)) : "transport");
            log += b;
            log += "\n";
            fprintf(stderr, "[first] %s\n", b);
            return st == kStatusOk;
        };
        auto stop = [&]() {
            tmp.usb_.close();
            outputOut = log;
            if (errorOut)
                *errorOut = "sequence stopped (see log)";
            return false;
        };

        // 1) version
        int st = tmp.command(kCmdVersion, nullptr, 0, kCmdTimeoutMs, errorOut);
        if (!step("1 version 0x30", st))
            return stop();
        {
            std::string fw;
            for (size_t i = 0; i < tmp.lastPayloadLen_ && fw.size() < 48U; i++) {
                const uint8_t c = tmp.rx_[4U + i];
                if (c == 0U)
                    break;
                fw += (c >= 0x20U && c < 0x7FU) ? static_cast<char>(c) : '.';
            }
            fprintf(stderr, "[first] fw=%s\n", fw.c_str());
        }
        // 2) image status id1
        std::vector<uint8_t> v;
        st = tmp.readInfo(kInfoFinger, 2U, v, errorOut);
        if (!step("2 image-status 0x80{01,02}", st))
            return stop();
        fprintf(stderr, "[first] id1 payload=%02x %02x\n", v.size() > 0 ? v[0] : 0, v.size() > 1 ? v[1] : 0);
        // 3) alive expect BB
        st = tmp.readInfo(0x30U, 1U, v, errorOut);
        if (!step("3 alive 0x80{30,01}", st))
            return stop();
        fprintf(stderr, "[first] alive=%02x (expect bb)\n", v.size() > 0 ? v[0] : 0);
        // 4) chipid expect 95 A8
        st = tmp.readInfo(0x16U, 2U, v, errorOut);
        if (!step("4 chipid 0x80{16,02}", st))
            return stop();
        fprintf(stderr, "[first] chipid=%02x %02x (expect 95 a8)\n", v.size() > 0 ? v[0] : 0, v.size() > 1 ? v[1] : 0);
        // 5) geometry
        std::vector<uint8_t> vg;
        st = tmp.readInfo(kInfoWidth, 1U, vg, errorOut);
        if (!step("5a width 0x80{03,01}", st))
            return stop();
        const uint32_t w = vg.empty() ? 0U : vg[0];
        st = tmp.readInfo(kInfoHeight, 1U, vg, errorOut);
        if (!step("5b height 0x80{04,01}", st))
            return stop();
        const uint32_t h = vg.empty() ? 0U : vg[0];
        st = tmp.readInfo(0x05U, 2U, vg, errorOut);
        if (!step("5c extra 0x80{05,02}", st))
            return stop();
        fprintf(stderr, "[first] geometry=%ux%u extra=%02x %02x\n", w, h, vg.size() > 0 ? vg[0] : 0, vg.size() > 1 ? vg[1] : 0);
        tmp.width_ = (w >= 16U && w <= 512U) ? w : 80U;
        tmp.height_ = (h >= 16U && h <= 512U) ? h : 128U;
        // 6) WriteInfo mode=1
        st = tmp.writeInfo(0x01U, 0x01U, errorOut);
        if (!step("6 writeinfo {01,01,01}", st))
            return stop();
        // 7) WriteInfo alive=BB
        st = tmp.writeInfo(0x30U, 0xBBU, errorOut);
        if (!step("7 writeinfo {30,01,BB}", st))
            return stop();
        // 8) wake 0x82 {70}
        {
            const uint8_t pl[1] {0x70U};
            st = tmp.custom(pl, sizeof(pl), errorOut);
        }
        if (!step("8 wake 0x82{70}", st))
            return stop();
        // 9) scan mode 6
        st = tmp.writeInfo(0x00U, 0x6CU, errorOut);
        if (!step("9 scanmode {00,01,6C}", st))
            return stop();

        // 10) poll image-ready (id1 == A5 5A), up to ~3 s (finger optional)
        bool ready = false;
        for (int i = 0; i < 150 && !ready; i++) {
            const uint8_t pl[2] {kInfoFinger, 0x02U};
            const int pst = tmp.command(kCmdReadInfo, pl, sizeof(pl), kPollTimeoutMs, errorOut);
            if (pst < 0 || pst != kStatusOk) {
                char b[128];
                snprintf(b, sizeof(b), "10 poll transport/status=%d", pst);
                log += b;
                log += "\n";
                return stop();
            }
            if (tmp.lastPayloadLen_ >= 2U && tmp.rx_[4] == 0xA5U && tmp.rx_[5] == 0x5AU)
                ready = true;
            usleep(20000U);
        }
        {
            char b[128];
            snprintf(b, sizeof(b), "10 image-ready=%d", ready ? 1 : 0);
            log += b;
            log += "\n";
            fprintf(stderr, "[first] %s\n", b);
        }
        if (!ready) {
            tmp.usb_.close();
            outputOut = log + "RESULT: sequence OK through scan-mode; image not ready (no finger?)\n";
            return true;
        }
        // 11) ReadSram one frame
        NTIDGrayFrame frame {};
        bool weak = false;
        const bool ok = tmp.captureFrame(frame, weak, errorOut);
        {
            char b[256];
            snprintf(b,
                     sizeof(b),
                     "11 readsram ok=%d weak=%d %ux%u",
                     ok ? 1 : 0,
                     weak ? 1 : 0,
                     frame.width,
                     frame.height);
            log += b;
            log += "\n";
            fprintf(stderr, "[first] %s\n", b);
        }
        if (ok && !weak && !arg.empty()) {
            FILE *f = fopen(arg.c_str(), "wb");
            if (f) {
                fprintf(f, "P5\n%u %u\n255\n", frame.width, frame.height);
                fwrite(frame.pixels.data(), 1, frame.pixels.size(), f);
                fclose(f);
            }
        }
        tmp.usb_.close();
        outputOut = log + (ok ? "RESULT: capture OK\n" : "RESULT: sequence OK, ReadSram failed (see log)\n");
        return ok;
    }

    if (tool != "capture") {
        if (errorOut)
            *errorOut = "supported FT9365 tools: probe, capture [path.pgm]";
        return false;
    }

    NTIDFt9365Sensor tmp;
    tmp.initOpts_.verbose = true;
    if (!tmp.initHardware(errorOut))
        return false;

    fprintf(stderr, "Place your finger on the FT9365 sensor (%ux%u)...\n", tmp.width_, tmp.height_);
    tmp.activeOpId_.store(1U);
    if (!tmp.waitForFingerDown(1U, errorOut)) {
        tmp.shutdownHardware();
        if (errorOut && errorOut->empty())
            *errorOut = "no finger detected (timed out or cancelled)";
        return false;
    }

    usleep(kFingerSettleUs);
    NTIDGrayFrame frame {};
    bool weakContact = false;
    if (!tmp.captureFrame(frame, weakContact, errorOut)) {
        tmp.shutdownHardware();
        return false;
    }
    tmp.activeOpId_.store(0U);

    if (weakContact) {
        tmp.shutdownHardware();
        if (errorOut)
            *errorOut = "weak finger contact (press flat on sensor)";
        return false;
    }

    if (!arg.empty()) {
        FILE *f = fopen(arg.c_str(), "wb");
        if (!f) {
            tmp.shutdownHardware();
            if (errorOut)
                *errorOut = "cannot write capture file";
            return false;
        }
        fprintf(f, "P5\n%u %u\n255\n", frame.width, frame.height);
        fwrite(frame.pixels.data(), 1, frame.pixels.size(), f);
        fclose(f);
    }

    NTIDPressView view {};
    std::string reason;
    NTIDPressMatcher matcher;
    const bool ok = matcher.extractView(frame, view, &reason);
    char buf[256];
    snprintf(buf,
             sizeof(buf),
             "ft9365 usb=%04x:%04x fw=%s captured %ux%u keypoints=%zu quality=%s%s%s",
             kFt9365VendorID,
             tmp.productID_,
             tmp.fwVersion_.c_str(),
             frame.width,
             frame.height,
             view.keypoints.size(),
             ok ? "accepted" : "rejected",
             reason.empty() ? "" : " reason=",
             reason.c_str());
    outputOut = buf;
    tmp.shutdownHardware();
    return true;
#endif
}
