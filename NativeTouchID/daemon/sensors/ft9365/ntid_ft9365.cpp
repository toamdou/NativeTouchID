// NativeTouchID — FT9365 2808:1579. Never reset, clear stalls or replay writes.
#include "ntid_ft9365.hpp"
#include <chrono>
#include <os/log.h>
#include <unistd.h>
#include <sys/sysctl.h>

namespace {
using namespace ft9365;
using Link = Session<NTIDUSBDevice>;
using Clock = std::chrono::steady_clock;
bool reject(std::string *out, const std::string &why) {
    if (out) *out = why;
    return false;
}
bool connectSensor(NTIDUSBDevice &usb, std::string *err) {
    if (NTIDUSBDevice::enumerateDevices(0x2808,0x1579).size()!=1)
        return reject(err,"expected one FT9365 2808:1579");
    return usb.open(0x2808,0x1579,0,2,0x81,err);
}
// Versioned records prevent old host-side templates from becoming device IDs.
Bytes record(const Bytes &id) {
    Bytes blob{'F','T','9','3',1};
    blob.insert(blob.end(),id.begin(),id.end());
    return blob;
}
Bytes deviceID(const Bytes &blob) {
    if (blob.size()!=37) return {};
    Bytes id(blob.begin()+5,blob.end());
    return validID(id) && record(id)==blob ? id : Bytes{};
}
struct UI {
    uint64_t op;
    std::atomic<uint64_t> &current;
    NTIDSensorCallbacks &cb;
    Clock::time_point deadline;
    bool active() { return current==op && Clock::now()<deadline; }
    bool wait() { usleep(50000); return active(); }
    bool displayDark() const {
        // Optional panel signal on Xingyao. Other hosts keep normal polling.
        uint64_t dark=0;
        size_t size=sizeof(dark);
        return sysctlbyname("debug.phxfb_bl_dark",&dark,&size,nullptr,0)==0 && dark!=0;
    }
    bool contact=false;
    void down() { if (active() && cb.onFingerDown) { contact=true; cb.onFingerDown(); } }
    void releaseMatch() { if (contact) { contact=false; up(); } }
    ~UI() { releaseMatch(); }
    void sampleIssue(unsigned code) {
        os_log(OS_LOG_DEFAULT,"FT9365 capture rejected code=%{public}u",code);
        feedback(code);
    }
    void refusal(const char *kind) {
        os_log(OS_LOG_DEFAULT,"FT9365 refusal=%{public}s",kind);
    }
    void up() { contact=false; if (cb.onFingerUp) cb.onFingerUp(); }
    void feedback(unsigned code) {
        if (active() && cb.onCaptureFeedback) cb.onCaptureFeedback(op,
            code==2 ? NTIDCaptureFeedback::TooShort :
            (code==3 || code==4) ? NTIDCaptureFeedback::InsufficientArea :
            code==6 ? NTIDCaptureFeedback::LiftFinger : NTIDCaptureFeedback::PoorQuality);
    }
    void progress(unsigned n) { if (active() && cb.onEnrollProgress) cb.onEnrollProgress(op,n,16); }
};
}

const NTIDSensorDescriptor &NTIDFt9365Sensor::staticDescriptor() {
    static const NTIDSensorDescriptor desc{"ft9365","FocalTech FT9365","FocalTech",{{0x2808,0x1579}},
        kNTIDSensorCapMatchOnChip,16,{}};
    return desc;
}
bool NTIDFt9365Sensor::probe(std::string *out) const {
    if (NTIDUSBDevice::enumerateDevices(0x2808,0x1579).size()!=1) return false;
    if (out) *out="usb=2808:1579 FT9365 MoC";
    return true;
}
bool NTIDFt9365Sensor::probeHardwareSummary(std::string &out,std::string *err) const {
    NTIDUSBDevice usb;
    if (!connectSensor(usb,err)) return false;
    Link s{usb,{}, {}};
    if (!s.exchange(0x30,{},96)) return reject(err,s.error);
    std::string fw;
    for (auto c:s.reply) { if (!c) break; fw += c>=32 && c<=126 ? char(c) : '.'; }
    out="ft9365 usb=2808:1579 fw="+fw;
    for (uint8_t key:{3,4}) {
        if (!s.exchange(0x80,{key,1},1)) return reject(err,s.error);
        out+=(key==3?" dim=":"x")+std::to_string(s.reply[0]);
    }
    return true;
}
bool NTIDFt9365Sensor::runStandaloneTool(const std::string &tool,const std::string &,
                                         std::string &out,std::string *err) const {
    if (tool=="probe" || tool=="info" || tool=="version" || tool=="status") return probeHardwareSummary(out,err);
    return reject(err,"unsupported FT9365 tool");
}

bool NTIDFt9365Sensor::open(const NTIDSensorInitOptions &opts,const NTIDSensorCallbacks &cb,std::string *err) {
    close();
    if ((opts.matchedProductID && opts.matchedProductID!=0x1579) || !probe(nullptr)) return reject(err,"FT9365 unavailable");
    callbacks_=cb;
    sleeping_=false;
    running_=true;
    thread_=std::thread(&NTIDFt9365Sensor::worker,this);
    return true;
}
void NTIDFt9365Sensor::close() {
    { std::lock_guard<std::mutex> lock(mutex_); running_=false; active_=0; pending_.clear(); }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}
void NTIDFt9365Sensor::prepareForSleep() { sleeping_=true; cancelOperation(0); }
void NTIDFt9365Sensor::handleWake() { sleeping_=false; cv_.notify_all(); }
void NTIDFt9365Sensor::cancelOperation(uint64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!id || active_==id) active_=0;
}
bool NTIDFt9365Sensor::schedule(Job job,std::string *err) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_ || sleeping_ || !job.id) return reject(err,"FT9365 unavailable");
    active_=job.id;
    pending_.push_back(std::move(job));
    cv_.notify_one();
    return true;
}
bool NTIDFt9365Sensor::startEnroll(uint64_t id,uint32_t,const uint8_t[16],std::string *err) {
    return schedule({Enroll,id,{}},err);
}
bool NTIDFt9365Sensor::startPresenceDetect(uint64_t id,std::string *err) {
    return schedule({Presence,id,{}},err);
}
bool NTIDFt9365Sensor::startMatch(uint64_t id,const std::vector<NTIDIdentityBlob> &gallery,bool extend,bool,std::string *err) {
    ft9365::Slots ids;
    for (auto &g:gallery) {
        auto key=deviceID(g.data);
        if (key.empty() || !ids.insert(key).second) return reject(err,"invalid FT9365 gallery");
    }
    if (ids.empty()) return reject(err,"no enrolled FT9365 identity");
    if (extend && ids.size()!=1) return reject(err,"ambiguous extension target");
    return schedule({extend ? Extend : Match,id,gallery},err);
}
void NTIDFt9365Sensor::onIdentityRemoved(uint32_t,const uint8_t[16],const std::vector<uint8_t> &blob) {
    if (deviceID(blob).empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    NTIDIdentityBlob item{};
    item.data=blob;
    pending_.push_back({Remove,0,{item}});
    cv_.notify_one();
}
void NTIDFt9365Sensor::worker() {
    while (running_) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock,[&]{return !running_ || (!sleeping_ && !pending_.empty());});
        if (!running_) break;
        auto job=std::move(pending_.front());
        pending_.erase(pending_.begin());
        lock.unlock();
        if (job.id && active_!=job.id) continue;
        NTIDUSBDevice usb;
        Link s{usb,{}, {}};
        UI ui{job.id,active_,callbacks_,operationDeadline(Clock::now(),job.mode==Match || job.mode==Extend)};
        Bytes result;
        bool ok=connectSensor(usb,&s.error);
        if (ok && job.mode==Remove) {
            auto key=deviceID(job.gallery.front().data);
            Slots stored;
            ok=inventory(s,stored) && stored.count(key) && s.exchange(0xa8,key,0);
        } else if (ok && job.mode==Enroll) {
            ok=enroll(s,ui,result);
        } else if (ok && job.mode==Extend) {
            const auto &g=job.gallery.front();
            ok=runExtension(s,ui,deviceID(g.data),[&](bool matched) {
                if (!ui.active()) return;
                if (matched) {
                    if (callbacks_.onMatchResult) callbacks_.onMatchResult(job.id,g.uid,g.uuid,nullptr);
                } else if (callbacks_.onNoMatch) callbacks_.onNoMatch(job.id);
            },[&] {
                usb.close();
                for (int i=0;i<6;++i) if (!ui.wait()) return false;
                return connectSensor(usb,&s.error);
            });
        } else if (ok && job.mode==Match) {
            Slots allowed;
            for (auto &g:job.gallery) allowed.insert(deviceID(g.data));
            ok=matchTouches(s,ui,allowed,result,[&] {
                if (ui.active() && callbacks_.onNoMatch) callbacks_.onNoMatch(job.id);
            },[&] {
                usb.close();
                for (int i=0;i<6;++i) if (!ui.wait()) return false;
                return connectSensor(usb,&s.error);
            });
        } else if (ok && job.mode==Presence) {
            bool down=false;
            ok=s.begin();
            while (ok && ui.wait()) {
                if (!(ok=s.finger())) break;
                if (!down && s.reply[0]) { ui.down(); down=true; }
                else if (down && !s.reply[0]) break;
            }
            if (down) ui.up();
        }
        usb.close();
        if (!ok && !s.error.empty()) os_log_error(OS_LOG_DEFAULT,"FT9365 mode=%{public}d stopped: %{public}s",int(job.mode),s.error.c_str());
        if (!ok && callbacks_.onLog) callbacks_.onLog("FT9365 stopped: "+s.error);
        if (!job.id) continue;
        auto expected=job.id;
        if (!active_.compare_exchange_strong(expected,0)) continue;
        if (job.mode==Enroll) {
            if (ok && callbacks_.onEnrollCompleted) callbacks_.onEnrollCompleted(job.id,record(result));
            else if (!ok && callbacks_.onEnrollFailed) callbacks_.onEnrollFailed(job.id,s.error);
        } else if (job.mode==Extend) {
            if (callbacks_.onNoMatch) callbacks_.onNoMatch(job.id);
        } else if (job.mode==Match) {
            if (!ok) { if (callbacks_.onNoMatch) callbacks_.onNoMatch(job.id); continue; }
            for (auto &g:job.gallery) if (deviceID(g.data)==result && callbacks_.onMatchResult) {
                callbacks_.onMatchResult(job.id,g.uid,g.uuid,nullptr);
                break;
            }
        }
    }
}
