#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ft9365 {
using Bytes = std::vector<uint8_t>;
inline uint8_t bcc(const Bytes &b, size_t end) {
    uint8_t x = 0;
    for (size_t i = 1; i < end; ++i) x ^= b[i];
    return x;
}
inline Bytes packet(uint8_t cmd, const Bytes &payload) {
    if (payload.size() > 65534) return {};
    const size_t n = payload.size() + 1;
    Bytes b{2, uint8_t(n >> 8), uint8_t(n), cmd};
    b.insert(b.end(), payload.begin(), payload.end());
    b.push_back(bcc(b, b.size()));
    return b;
}

// One session per open. A failed exchange permanently disarms this session.
template<class USB> struct Session {
    USB &usb;
    std::string error;
    Bytes reply;
    bool rejectedMatch = false;
    bool fail(std::string reason) {
        error = reason.empty() ? "USB transfer failed" : reason;
        reply.clear();
        return false;
    }
    bool exchange(uint8_t cmd, const Bytes &payload, size_t want) {
        if (!error.empty()) return false;
        auto tx = packet(cmd, payload);
        if (tx.empty() || want > 65534) return fail("invalid frame size");
        reply.clear();
        std::string reason;
        if (!usb.bulkWrite(tx.data(), tx.size(), 1500, &reason)) return fail(reason);
        // This firmware can append one transport byte after the frame BCC.
        Bytes rx((want + 6 + 63) & ~size_t(63));
        size_t n = 0;
        bool timeout = false;
        if (!usb.bulkRead(rx.data(), rx.size(), n, 3500, &timeout, &reason))
            return fail("cmd=" + std::to_string(cmd) + (timeout ? " USB read timeout" : " " + reason));
        const size_t frame = 4u + rx[1]*256u + rx[2];
        if (frame < 5 || n > rx.size() || rx[0] != 2 || n < frame || n > frame+1 ||
            rx[frame-1] != bcc(rx, frame-1)) return fail("invalid reply framing or BCC cmd=" +
                std::to_string(cmd) + " n=" + std::to_string(n) + " frame=" + std::to_string(frame));
        if (rx[3] != 4) {
            rejectedMatch = cmd==0xaa && rx[3]==9;
            return fail("cmd="+std::to_string(cmd)+" status " + std::to_string(rx[3]));
        }
        if (frame != want+5 && !(cmd==0x30 && frame>5 && frame<=want+5)) return fail("unexpected payload length cmd=" + std::to_string(cmd) +
            " n=" + std::to_string(n) + " payload=" + std::to_string(frame-5));
        reply.assign(rx.begin()+4, rx.begin()+frame-1);
        return true;
    }
    bool begin() {
        if (!exchange(0xa5, {}, 1)) return false;
        if (reply[0] != 15) return fail("unexpected enrollment count");
        return exchange(0x82, {0x78}, 0);
    }
    bool finger() {
        if (!exchange(0x80, {2}, 1)) return false;
        return reply[0] <= 1 || fail("invalid finger state");
    }
    template<class Wait> bool captureOnce(Wait wait, unsigned trial = 0) {
        if (trial > 3) return fail("trial limited to three samples");
        if (!begin()) return false;
        if (trial) {
            if (!exchange(0xa9, {}, 32)) return false;
            // Do not persist, log or reuse the provisional slot identifier.
            for (auto &v : reply) v = 0;
        }
        if (!finger()) return false;
        if (reply[0]) return fail("finger already down");
        Bytes remaining;
        bool lifted = true;
        while (wait()) {
            if (!finger()) return false;
            if (!reply[0]) { lifted = true; continue; }
            if (!lifted) continue;
            lifted = false;
            if (!exchange(0xa6, {}, 2)) return false;
            if (reply[0]) return fail("capture error " + std::to_string(reply[0]));
            if (trial) {
                remaining.push_back(reply[1]);
                if (remaining.size() < trial) continue;
                if (!exchange(0xa7, {}, 0)) return false;
                reply = remaining;
            }
            return true;
        }
        if (trial && !exchange(0xa7, {}, 0)) return false;
        return fail("touch window expired");
    }
};
}
