// NativeTouchID — FT9365 2808:1579. Never reset, clear stalls or replay writes.
#include "ntid_ft9365.hpp"
#include <chrono>
#include <cstdio>
#include <os/log.h>
#include <unistd.h>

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
    Clock::time_point deadline = Clock::now()+std::chrono::minutes(2);
    bool active() { return current==op && Clock::now()<deadline; }
    bool wait() { usleep(50000); return active(); }
    void down() { if (active() && cb.onFingerDown) cb.onFingerDown(); }
    void up() { if (cb.onFingerUp) cb.onFingerUp(); }
    void feedback(unsigned code) {
        os_log(OS_LOG_DEFAULT,"FT9365 sample feedback=%{public}u",code);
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
bool NTIDFt9365Sensor::runStandaloneTool(const std::string &tool,const std::string &arg,
                                         std::string &out,std::string *err) const {
    if (tool=="probe" || tool=="info" || tool=="version" || tool=="status") return probeHardwareSummary(out,err);
    if (tool!="moc-idle" && !(tool=="moc-trial" && arg=="discard")) return reject(err,"unsupported FT9365 tool");
    NTIDUSBDevice usb;
    if (!connectSensor(usb,err)) return false;
    Link s{usb,{}, {}};
    if (tool=="moc-idle") {
        if (!s.begin() || !s.finger()) return reject(err,s.error);
        out="id2="+std::to_string(s.reply[0]);
    } else {
        auto end=Clock::now()+std::chrono::seconds(15);
        fprintf(stderr,"请用同一手指轻触三次，每次完全抬起。\n");
        if (!s.captureOnce([&]{usleep(50000);return Clock::now()<end;},3)) return reject(err,s.error);
        out="MoC discard OK, remaining:";
        for (auto v:s.reply) out+=" "+std::to_string(v);
    }
    return true;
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
    os_log(OS_LOG_DEFAULT,"FT9365 match start extension=%{public}d candidates=%{public}u",int(extend),unsigned(gallery.size()));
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
        UI ui{job.id,active_,callbacks_};
        Bytes result;
        bool ok=connectSensor(usb,&s.error);
        if (ok && job.mode==Remove) {
            auto key=deviceID(job.gallery.front().data);
            Slots stored;
            ok=inventory(s,stored) && stored.count(key) && s.exchange(0xa8,key,0);
        } else if (ok && job.mode==Enroll) {
            ok=enroll(s,ui,result);
        } else if (ok && job.mode==Extend) {
            // BiometricKit cancels extension explicitly. Do not expire an
            // active sheet just because its user needed more time.
            ui.deadline=Clock::time_point::max();
            const auto &g=job.gallery.front();
            ok=runExtension(s,ui,deviceID(g.data),[&](bool matched) {
                if (!ui.active()) return;
                os_log(OS_LOG_DEFAULT,"FT9365 extension hit=%{public}d",int(matched));
                if (matched) {
                    if (callbacks_.onMatchResult) callbacks_.onMatchResult(job.id,g.uid,g.uuid,nullptr);
                } else if (callbacks_.onNoMatch) callbacks_.onNoMatch(job.id);
            },[&] {
                usb.close();
                os_log(OS_LOG_DEFAULT,"FT9365 extension AA/9: waiting for a new touch");
                for (int i=0;i<6;++i) if (!ui.wait()) return false;
                return connectSensor(usb,&s.error);
            });
        } else if (ok && job.mode==Match) {
            Slots allowed;
            for (auto &g:job.gallery) allowed.insert(deviceID(g.data));
            ok=identify(s,ui,allowed,result);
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
