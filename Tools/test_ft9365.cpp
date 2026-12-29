#include "../NativeTouchID/daemon/sensors/ft9365/moc.hpp"
#include <cassert>
#include <algorithm>
#include <cstdio>
using namespace ft9365;
struct Fake {
    std::vector<Bytes> sent;
    std::vector<Bytes> responses{{2,0,2,4,15,9}, {2,0,1,4,5}, {2,0,2,4,0,6},
                                 {2,0,2,4,1,7}, {2,0,3,4,0,0,7}};
    bool bulkWrite(const uint8_t *p, size_t n, unsigned, std::string *) {
        sent.emplace_back(p, p+n);
        return true;
    }
    bool bulkRead(uint8_t *p, size_t cap, size_t &n, unsigned, bool *timeout, std::string *) {
        const auto &r = responses.at(sent.size()-1);
        if (r.empty()) { *timeout = true; return false; }
        n = r.size();
        assert(n <= cap);
        std::copy(r.begin(), r.end(), p);
        return true;
    }
};
int main() {
    Fake f;
    Session<Fake> s{f, {}, {}};
    assert(s.captureOnce([] {return true;}));
    Fake padded;
    for (auto &b : padded.responses) b.push_back(0xff);
    Session<Fake> z{padded, {}, {}};
    assert(z.captureOnce([] {return true;}) && z.reply.size() == 2);
    assert(f.sent == std::vector<Bytes>({{2,0,1,0xa5,0xa4},{2,0,2,0x82,0x78,0xf8},
        {2,0,2,0x80,2,0x80},{2,0,2,0x80,2,0x80},{2,0,1,0xa6,0xa7}}));
    for (size_t i = 0; i < 5; ++i) {
        for (Bytes bad : std::vector<Bytes>{{}, {2,0,1,9,8}, {2,0,1,4,0}, {2,0,0,4}, {2,0,2,4,6}}) {
            Fake usb;
            usb.responses[i] = bad;
            Session<Fake> x{usb, {}, {}};
            assert(!x.captureOnce([] {return true;}));
            assert(!x.begin() && usb.sent.size() == i+1 && x.reply.empty());
        }
    }
    Fake down;
    down.responses[2] = down.responses[3];
    Session<Fake> y{down, {}, {}};
    assert(!y.captureOnce([] {return true;}) && down.sent.size() == 3);
    Fake trial;
    trial.responses.insert(trial.responses.begin()+2, packet(4, Bytes(32, 1)));
    trial.responses.push_back(packet(4, {}));
    Fake disconnect = trial;
    Fake multi = trial;
    multi.responses[5] = packet(4, {0,15});
    for (uint8_t left : {14,13}) {
        multi.responses.insert(multi.responses.end()-1, {packet(4,{1}),packet(4,{0}),
            packet(4,{1}),packet(4,{0,left})});
    }
    Session<Fake> batch{multi, {}, {}};
    assert(batch.captureOnce([] {return true;}, 3) && batch.reply == Bytes({15,14,13}));
    Session<Fake> t{trial, {}, {}};
    assert(t.captureOnce([] {return true;}, true));
    assert(trial.sent.size() == 7 && trial.sent[2] == Bytes({2,0,1,0xa9,0xa8}));
    assert(trial.sent.back() == Bytes({2,0,1,0xa7,0xa6}));
    disconnect.responses[5].clear();
    Session<Fake> d{disconnect, {}, {}};
    assert(!d.captureOnce([] {return true;}, true) && disconnect.sent.size() == 6);
    puts("FT9365 MoC framing and stop-on-failure PASS");
}
