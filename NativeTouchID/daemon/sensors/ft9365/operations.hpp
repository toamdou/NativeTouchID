#pragma once
#include "moc.hpp"
#include <algorithm>
#include <set>
#include <chrono>

namespace ft9365 {
// BiometricKit owns match cancellation. Expiring an idle match locally
// emits a false rejection and strands the bridge without a sensor worker.
inline auto operationDeadline(std::chrono::steady_clock::time_point start, bool matching) {
    return matching ? std::chrono::steady_clock::time_point::max() : start+std::chrono::minutes(2);
}
using Slots = std::set<Bytes>;
inline bool validID(const Bytes &id) {
    return id.size() == 32 && id != Bytes(32, 0) && id != Bytes(32, 255);
}
template<class USB> bool inventory(Session<USB> &s, Slots &slots) {
    slots.clear();
    if (!s.exchange(0xab, {}, 330)) return false;
    for (unsigned i=0; i<10; ++i) {
        if (!s.reply[i]) continue;
        auto first = s.reply.begin()+10+i*32;
        Bytes id(first, first+32);
        if (s.reply[i]!=1 || !validID(id) || !slots.insert(id).second) return s.fail("ambiguous device inventory");
    }
    return true;
}

template<class USB> bool removeOne(Session<USB> &s, Slots expected, const Bytes &id) {
    Slots current;
    if (!validID(id) || !expected.count(id)) return s.fail("unconfirmed slot");
    if (!inventory(s,current) || expected!=current) return s.fail("inventory changed before deletion");
    if (!s.exchange(0xa8,id,0)) return false;
    expected.erase(id);
    if (!inventory(s,current) || expected!=current) return s.fail("deletion not confirmed");
    return true;
}

// UI supplies a bounded, cancellable delay and progress callbacks. Never
// write the shared Windows metadata table or issue a device-wide erase.
template<class USB, class UI> bool enroll(Session<USB> &s, UI &ui, Bytes &created) {
    Slots before, after;
    created.clear();
    if (!inventory(s, before)) return false;
    if (before.size() >= 10) return s.fail("device full");
    if (!s.begin() || !s.finger()) return false;
    if (s.reply[0]) return s.fail("lift finger before enrollment");
    if (!ui.active() || !s.exchange(0xa9, {}, 32)) return false;
    const Bytes id = s.reply;
    if (!validID(id) || before.count(id)) return s.fail("invalid provisional identity");
    unsigned count = 0;
    bool lifted = true;
    while (count < 16 && ui.wait()) {
        if (!s.finger()) return false;
        if (!s.reply[0]) { lifted = true; continue; }
        if (!lifted) continue;
        lifted = false;
        if (!ui.active()) break;
        ui.down();
        const bool ok = s.exchange(0xa6, {}, 2);
        ui.up();
        if (!ok) return false;
        if (s.reply[0]) { ui.feedback(s.reply[0]); continue; }
        if (s.reply[1] != 15-count) return s.fail("unexpected remaining count");
        ui.progress(++count);
    }
    if (count != 16 || !ui.active()) {
        if (!s.exchange(0xa7, {}, 0)) return false;
        return s.fail("enrollment cancelled");
    }
    if (!s.exchange(0xa3, id, 0) || !inventory(s, after)) return false;
    before.insert(id);
    if (after != before) return s.fail("enrollment inventory mismatch");
    created = id;
    return true;
}
// Each extension touch needs its own release, capture and positive device ID.
// Transport/protocol errors end the operation. Never repeat a failed exchange.
template<class Link, class UI, class Report>
bool extendEnrollment(Link &s, UI &ui, const Bytes &target, Report report) {
    if (!validID(target)) return s.fail("invalid extension target");
    Slots stored;
    if (!inventory(s,stored) || !stored.count(target)) return s.fail("missing extension target");
    if (!ui.active() || !s.begin()) return false;
    bool lifted=false;
    while (ui.wait()) {
        if (!s.finger()) return false;
        if (!s.reply[0]) { lifted=true; continue; }
        if (!lifted || !ui.active()) continue;
        lifted=false;
        ui.down();
        bool ok=s.exchange(0xa6,{},2);
        if (ok && ui.active()) {
            if (s.reply[0]) ui.feedback(s.reply[0]);
            else {
                ok=s.exchange(0xaa,{},32);
                if (ok && ui.active()) report(s.reply==target);
            }
        }
        ui.up();
        if (!ok) return false;
        // As in the device's identify flow, release before the next scan.
        if (ui.active() && !s.exchange(0x82,{0x78},0)) return false;
    }
    return true;
}

// An AA/9 refusal never authenticates. Retire the failed session and only
// accept another sample after a new session observes a release and press.
template<class USB, class UI, class Report, class Reopen>
bool runExtension(Session<USB> &initial, UI &ui, const Bytes &target, Report report, Reopen reopen) {
    while (ui.active()) {
        Session<USB> attempt{initial.usb,{}, {}};
        bool ok=extendEnrollment(attempt,ui,target,report);
        if (ok || !ui.active()) return true;
        if (!attempt.rejectedMatch) return initial.fail(attempt.error);
        // The system owns the lifetime of extend-enroll. A rejected touch
        // closes only its own session, never the pending UI operation.
        ui.feedback(1);
        if (!reopen()) return initial.fail("extension session ended");
    }
    return true;
}

template<class USB, class UI> bool identify(Session<USB> &s, UI &ui, const Slots &allowed, Bytes &matched) {
    matched.clear();
    Slots stored;
    // FT MoC has distinct open and identify phases. Only issue the second
    // release after the first completed and the inventory was validated.
    if (allowed.empty() || !ui.active() || !s.begin()) return false;
    if (!ui.active() || !inventory(s, stored)) return false;
    for (const auto &id : allowed) if (!stored.count(id)) return s.fail("missing device identity");
    if (!ui.active() || !s.exchange(0x82,{0x78},0)) return false;
    bool lifted = false;
    while (ui.wait()) {
        if (ui.displayDark()) {
            ui.releaseMatch();
            lifted=false;
            continue;
        }
        if (!ui.active() || !s.finger()) return false;
        if (!s.reply[0]) { ui.releaseMatch(); lifted = true; continue; }
        if (!lifted || !ui.active()) continue;
        // Match the enrollment sequence: capture at the first fresh down edge.
        // Keep the contact open across AA and close it on release or job end.
        ui.down();
        if (!ui.active() || !s.exchange(0xa6, {}, 2) || !ui.active()) return false;
        if (s.reply[0]) {
            ui.sampleIssue(s.reply[0]);
            return s.fail("sample rejected");
        }
        if (!s.exchange(0xaa, {}, 32)) return false;
        if (!ui.active()) return s.fail("operation expired");
        if (!validID(s.reply)) return s.fail("empty identity");
        if (!stored.count(s.reply)) return s.fail("unknown device identity");
        if (!allowed.count(s.reply)) return s.fail("identity outside gallery");
        matched = s.reply;
        return true;
    }
    return false;
}

// One result per touch. Never retry a transport error or a malformed identity.
// The last refusal is reported by the normal worker completion path.
template<class USB, class UI, class Report, class Reopen>
bool matchTouches(Session<USB> &initial, UI &ui, const Slots &allowed, Bytes &matched,
                  Report report, Reopen reopen) {
    matched.clear();
    for (unsigned n=0; n<5 && ui.active(); ++n) {
        Session<USB> attempt{initial.usb,{}, {}};
        if (identify(attempt,ui,allowed,matched)) return ui.active();
        if (!ui.active()) return false;
        if (attempt.rejectedMatch) ui.refusal("chip");
        else if (attempt.error=="identity outside gallery") ui.refusal("gallery");
        if (n==4 || (!attempt.rejectedMatch && attempt.error!="sample rejected" &&
            attempt.error!="identity outside gallery")) return initial.fail(attempt.error);
        if (!reopen()) return ui.active() ? initial.fail("match session ended") : false;
        if (!ui.active()) return false;
        report();
    }
    return false;
}
}
