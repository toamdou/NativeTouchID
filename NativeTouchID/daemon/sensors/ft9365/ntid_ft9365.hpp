//
// ntid_ft9365.hpp
// NativeTouchID — FT9365 port (Xingyao 14, USB 2808:1579)
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//
// FocalTech FT9365 USB fingerprint sensor driver (Match-on-Host, press
// matcher). Wire protocol reverse-engineered from the Windows WBDI driver
// package 05_Fingerprint_FT9365_3.95.6501.5366 (see the FT9365 port notes in
// the repository root: docs/ft9365_protocol.md lineage / ht_copy-adapted).
//
// HARD RULES learned on real hardware (do not violate):
//  - NEVER reset the device (no libusb_reset_device / USBDeviceReset): this
//    module drops off the USB bus and needs a reboot to re-enumerate.
//  - Frames must be byte-exact (BCC XOR over len+cmd+payload). Bad frames
//    get status 8, continued bad frames degrade the link to status 9 +
//    endpoint stall. On non-OK status: stop, do not spam commands.

#ifndef NTID_FT9365_HPP
#define NTID_FT9365_HPP

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <stdint.h>
#include <string>
#include <thread>
#include <vector>

#include "../../matcher/press/ntid_press_session.hpp"
#include "../../transport/ntid_usb_iokit.hpp"
#include "../ntid_sensor.hpp"

class NTIDFt9365Sensor final : public INTIDSensorDriver {
public:
    NTIDFt9365Sensor() = default;
    ~NTIDFt9365Sensor() override;

    static const NTIDSensorDescriptor &staticDescriptor();
    const NTIDSensorDescriptor &descriptor() const override;

    bool probe(std::string *detailOut = nullptr) const override;
    bool open(const NTIDSensorInitOptions &options,
              const NTIDSensorCallbacks &callbacks,
              std::string *errorOut = nullptr) override;
    void close() override;
    bool isOpen() const override;

    std::string serialNumber() const override;
    std::string statusSummary() const override;

    bool startEnroll(uint64_t opId,
                     uint32_t uid,
                     const uint8_t identityUUID[16],
                     std::string *errorOut = nullptr) override;
    bool continueEnroll(uint64_t opId, std::string *errorOut = nullptr) override;
    bool startMatch(uint64_t opId,
                    const std::vector<NTIDIdentityBlob> &gallery,
                    bool extendEnroll,
                    bool allowAdaptiveUpdate,
                    std::string *errorOut = nullptr) override;
    bool startPresenceDetect(uint64_t opId, std::string *errorOut = nullptr) override;
    void cancelOperation(uint64_t opId) override;

    void prepareForSleep() override;
    void handleWake() override;

    bool probeHardwareSummary(std::string &summaryOut, std::string *errorOut = nullptr) const override;
    bool runStandaloneTool(const std::string &tool,
                           const std::string &arg,
                           std::string &outputOut,
                           std::string *errorOut = nullptr) const override;

private:
    enum class OpMode : uint32_t { Idle = 0, Enroll = 1, Match = 2, Presence = 3 };

    static bool findPresentDevice(uint16_t &productOut, NTIDUSBDeviceInfo *infoOut = nullptr);

    void logMsg(const char *fmt, ...) const;
    bool initHardware(std::string *errorOut);
    void shutdownHardware();

    // --- FT9365 secure-channel framing (single USB thread only) ---
    // command(): encode+write one frame, read one reply frame into rx_.
    // Returns reply status byte (>=0) or -1 on transport/protocol failure.
    // maxAttemptsOverride==0 keeps the default (transport retries; SRAM=1).
    int command(uint8_t cmd,
                const uint8_t *payload,
                size_t plen,
                uint32_t timeoutMs,
                std::string *errorOut = nullptr,
                int maxAttemptsOverride = 0);
    int readInfo(uint8_t id,
                 uint8_t want,
                 std::vector<uint8_t> &out,
                 std::string *errorOut = nullptr,
                 uint32_t timeoutMs = 3000U,
                 int maxAttemptsOverride = 0);
    int writeInfo(uint8_t key, uint8_t value, std::string *errorOut = nullptr);
    int custom(const uint8_t *payload, size_t plen, std::string *errorOut = nullptr);
    bool wakeSensor(std::string *errorOut = nullptr);
    bool armScanMode(std::string *errorOut = nullptr);
    // 1 = finger present (ReadInfo id2 == 1), 0 = replied but no finger,
    // -1 = error. NOTE: id1 (A5 5A) is NOT finger presence — it replies
    // A5 5A even idle on this firmware; id2 is the finger gate.
    int pollFingerPresent(std::string *errorOut = nullptr);
    bool waitForFingerDown(uint64_t opId, std::string *errorOut = nullptr);
    void waitForFingerLift(uint64_t opId);
    bool captureFrame(NTIDGrayFrame &frameOut, bool &weakContactOut, std::string *errorOut = nullptr);

    void workerLoop();

    NTIDUSBDevice usb_;
    NTIDSensorInitOptions initOpts_ {};
    NTIDSensorCallbacks callbacks_ {};

    uint16_t productID_ {0};
    uint32_t width_ {80};
    uint32_t height_ {128};
    std::string fwVersion_;
    std::string serial_;

    // Reply scratch owned by the USB thread (init/worker/standalone temp).
    std::vector<uint8_t> rx_;
    int lastStatus_ {-1};
    size_t lastPayloadLen_ {0};

    NTIDPressSession press_;

    std::atomic<bool> opened_ {false};
    std::atomic<bool> stopWorker_ {false};
    std::atomic<bool> sleepRequested_ {false};
    std::atomic<bool> needsReinit_ {false};
    std::atomic<uint64_t> activeOpId_ {0};
    std::atomic<OpMode> activeMode_ {OpMode::Idle};

    std::mutex opMutex_;
    std::condition_variable opCv_;
    std::vector<NTIDPressGallerySlot> pendingGallery_;
    bool pendingAllowAdaptive_ {true};

    std::thread worker_;
};

#endif
