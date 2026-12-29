// NativeTouchID — FT9365 2808:1579, Match-on-Chip
#pragma once
#include "../ntid_sensor.hpp"
#include "../../transport/ntid_usb_iokit.hpp"
#include "operations.hpp"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

class NTIDFt9365Sensor final : public INTIDSensorDriver {
public:
    ~NTIDFt9365Sensor() override { close(); }
    static const NTIDSensorDescriptor &staticDescriptor();
    const NTIDSensorDescriptor &descriptor() const override { return staticDescriptor(); }
    bool probe(std::string *) const override;
    bool probeHardwareSummary(std::string &,std::string *) const override;
    bool runStandaloneTool(const std::string &,const std::string &,std::string &,std::string *) const override;
    bool open(const NTIDSensorInitOptions &,const NTIDSensorCallbacks &,std::string *) override;
    void close() override;
    bool isOpen() const override { return running_; }
    std::string serialNumber() const override { return "FT9365-2808-1579"; }
    std::string statusSummary() const override { return running_ ? "FT9365 MoC open" : "FT9365 closed"; }
    bool startEnroll(uint64_t,uint32_t,const uint8_t[16],std::string *) override;
    bool continueEnroll(uint64_t id,std::string *) override { return id && active_==id; }
    bool startMatch(uint64_t,const std::vector<NTIDIdentityBlob> &,bool,bool,std::string *) override;
    bool startPresenceDetect(uint64_t,std::string *) override;
    void cancelOperation(uint64_t) override;
    void prepareForSleep() override;
    void handleWake() override;
    void onIdentityRemoved(uint32_t,const uint8_t[16],const std::vector<uint8_t> &) override;
private:
    enum Mode { Enroll, Match, Extend, Presence, Remove };
    struct Job { Mode mode; uint64_t id; std::vector<NTIDIdentityBlob> gallery; };
    bool schedule(Job job,std::string *);
    void worker();
    NTIDSensorCallbacks callbacks_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::thread thread_;
    std::atomic<bool> running_{false}, sleeping_{false};
    std::atomic<uint64_t> active_{0};
    std::vector<Job> pending_;
};
