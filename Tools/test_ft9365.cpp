#include "../NativeTouchID/daemon/sensors/ft9365/operations.hpp"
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
struct UI {
    unsigned n = 0;
    bool displayDark() { return false; }
    bool active() { return true; }
    bool wait() { return true; }
    bool contact=false;
    std::string events;
    void down() { assert(!contact); contact=true; events+="D"; }
    void releaseMatch() { if (contact) up(); }
    void sampleIssue(unsigned code) { assert(code==3); events+="S"; }
    void refusal(const char *kind) { assert(contact); events+=kind; }
    void up() { assert(contact); contact=false; events+="U"; }
    void progress(unsigned i) { assert(i == ++n); }
    void feedback(unsigned) { assert(false); }
};
int main() {
    Fake f;
    Session<Fake> s{f, {}, {}};
    auto frames=[](Session<Fake> &link) {
        return link.begin() && link.finger() && link.finger() && link.exchange(0xa6,{},2);
    };
    assert(frames(s));
    Fake padded;
    for (auto &b : padded.responses) b.push_back(0xff);
    Session<Fake> z{padded, {}, {}};
    assert(frames(z) && z.reply.size() == 2);
    assert(f.sent == std::vector<Bytes>({{2,0,1,0xa5,0xa4},{2,0,2,0x82,0x78,0xf8},
        {2,0,2,0x80,2,0x80},{2,0,2,0x80,2,0x80},{2,0,1,0xa6,0xa7}}));
    for (size_t i = 0; i < 5; ++i) {
        for (Bytes bad : std::vector<Bytes>{{}, {2,0,1,9,8}, {2,0,1,4,0}, {2,0,0,4}, {2,0,2,4,6}}) {
            Fake usb;
            usb.responses[i] = bad;
            Session<Fake> x{usb, {}, {}};
            assert(!frames(x));
            assert(!x.begin() && usb.sent.size() == i+1 && x.reply.empty());
        }
    }
    Bytes table(330), id(32,42), old(32,7), result;
    table[0]=1;
    std::copy(old.begin(),old.end(),table.begin()+10);
    Fake device;
    device.responses={packet(4,table),packet(4,{15}),packet(4,{}),packet(4,{0}),packet(4,id)};
    Fake duplicate=device;
    Fake down=device;
    down.responses[3]=packet(4,{1});
    Session<Fake> held{down,{}, {}};
    UI ui;
    assert(!enroll(held,ui,result) && down.sent.size()==4);
    duplicate.responses.back()=packet(4,old);
    Session<Fake> dup{duplicate,{}, {}};
    assert(!enroll(dup,ui,result) && duplicate.sent.size()==5 && result.empty());
    for (int i=15; i>=0; --i) {
        device.responses.push_back(packet(4,{0}));
        device.responses.push_back(packet(4,{1}));
        device.responses.push_back(packet(4,{0,uint8_t(i)}));
    }
    table[1]=1;
    std::copy(id.begin(),id.end(),table.begin()+42);
    device.responses.push_back(packet(4,{}));
    device.responses.push_back(packet(4,table));
    Session<Fake> op{device,{}, {}};
    assert(enroll(op,ui,result) && result==id && ui.n==16);
    assert(device.sent[device.sent.size()-2]==packet(0xa3,id));
    Fake erase;
    erase.responses={packet(4,table),packet(4,{}),device.responses.front()};
    Session<Fake> cleanup{erase,{}, {}};
    assert(removeOne(cleanup,{id,old},id) && erase.sent[1]==packet(0xa8,id));
    Fake changed;
    changed.responses={device.responses.front()};
    Session<Fake> mismatch{changed,{}, {}};
    assert(!removeOne(mismatch,{old,id},id) && changed.sent.size()==1);
    for (int failed=0;failed<4;++failed) {
        Fake bad;
        bad.responses={packet(4,{15}),packet(4,{}),packet(4,table),packet(4,{})};
        bad.responses[failed]={};
        Session<Fake> link{bad,{}, {}};
        assert(!matchTouches(link,ui,{id},result,[]{assert(false);},[]{assert(false);return false;}));
        assert(result.empty() && bad.sent.size()==size_t(failed+1));
    }
    {
        Fake empty;
        empty.responses={packet(4,{15}),packet(4,{}),packet(4,Bytes(330,0))};
        Session<Fake> link{empty,{}, {}};
        assert(!identify(link,ui,{id},result) && result.empty() && empty.sent.size()==3);
    }
    for (auto candidate : {id,old,Bytes(32,0)}) {
        Fake matcher;
        matcher.responses={packet(4,{15}),packet(4,{}),packet(4,table),packet(4,{}),packet(4,{0}),
                           packet(4,{1}),packet(4,{0,0}),packet(4,candidate)};
        Session<Fake> m{matcher,{}, {}};
        assert(identify(m,ui,{id},result)==(candidate==id));
        assert(matcher.sent[0]==packet(0xa5,{}) && matcher.sent[1]==packet(0x82,{0x78}));
        assert(matcher.sent[2]==packet(0xab,{}) && matcher.sent[3]==packet(0x82,{0x78}));
        ui.releaseMatch();
        assert(result==(candidate==id?id:Bytes{}));
    }
    // Simulate a long lock screen with a held finger at wake, or cancellation
    // in darkness. No contact, USB polling or refusal during the dark interval.
    for (bool cancel : {false,true}) {
        struct LockUI : UI {
            int tick=0;
            bool cancel=false;
            bool active() { return !(cancel && tick==3000) &&
                std::chrono::steady_clock::time_point{}+std::chrono::milliseconds(50*tick)<operationDeadline({},true); }
            bool wait() { ++tick; return active(); }
            bool displayDark() { return tick>1 && tick<=72000; }
        } lock;
        lock.cancel=cancel;
        Fake fake;
        fake.responses={packet(4,{15}),packet(4,{}),packet(4,table),packet(4,{}),packet(4,{0}),
                        packet(4,{1}),packet(4,{0}),packet(4,{1}),packet(4,{0,0}),packet(4,id)};
        Session<Fake> link{fake,{}, {}};
        bool ok=matchTouches(link,lock,{id},result,[]{assert(false);},[]{assert(false);return false;});
        assert(ok==!cancel && result==(cancel?Bytes{}:id));
        assert(fake.sent.size()==(cancel?5:10) && lock.events==(cancel?"":"D"));
        assert(lock.tick==(cancel?3000:72003));
        assert(operationDeadline({},false).time_since_epoch()==std::chrono::minutes(2));
    }
    for (int scenario=0;scenario<5;++scenario) {
        Fake fake; fake.responses.clear(); int misses=0,opens=0;
        for (int j=0;j<5;++j) {
            auto response=scenario==2 ? Bytes{} : (scenario==1 || j==0 ? packet(9,{}) : packet(4,id));
            fake.responses.insert(fake.responses.end(),{packet(4,{15}),packet(4,{}),packet(4,table),packet(4,{}),
                packet(4,{1}),packet(4,{0}),packet(4,{1}),packet(4,{0,0}),response});
        }
        struct RetryUI : UI {bool live=true;bool active(){return live;} bool wait(){return live;}} retry;
        Session<Fake> link{fake,{}, {}};
        bool ok=matchTouches(link,retry,{id},result,[&]{++misses;},[&]{++opens;if(scenario==3)retry.live=false;return scenario!=4;});
        assert(ok==(scenario==0));assert(result==(ok?id:Bytes{}));
        assert(misses==(scenario==0?1:scenario==1?4:0));
        assert(fake.sent.size()==(scenario==0?18:scenario==1?45:9));
        if (scenario==0) assert(retry.events=="DchipUD");
        retry.releaseMatch();
        if (scenario==3) assert(link.error.empty());
        assert(opens==(scenario==1?4:scenario==2?0:1));
    }
    {
        for (int type=0;type<2;++type) {
            Fake device;
            device.responses={packet(4,{15}),packet(4,{}),packet(4,table),packet(4,{}),packet(4,{0}),packet(4,{1}),packet(4,{uint8_t(type?3:0),0})};
            if (!type) device.responses.push_back(packet(4,old));
            device.responses.insert(device.responses.end(),{packet(4,{15}),packet(4,{}),packet(4,table),packet(4,{}),packet(4,{1}),packet(4,{1}),packet(4,{0}),packet(4,{1}),packet(4,{0,0}),packet(4,id)});
            Session<Fake> link{device,{}, {}}; UI retry;
            assert(matchTouches(link,retry,{id},result,[&]{retry.events+="N";},[]{return true;}));
            assert(result==id && retry.events==(type?"DSNUD":"DgalleryNUD"));
            retry.releaseMatch(); assert(!retry.contact);
            assert(std::count(device.sent.begin(),device.sent.end(),packet(0xa6,{}))==2);
        }
    }
    struct EdgeUI {
        int presses=0, releases=0, rejected=0;
        bool cancelled=false;
        bool active() {return !cancelled;}
        bool wait() {return active();}
        void down() {++presses;}
        void up() {++releases;}
        void feedback(unsigned) {++rejected;}
    } edge;
    Fake ext;
    ext.responses={packet(4,table),packet(4,{15}),packet(4,{}),packet(4,{1}),
                   packet(4,{0}),packet(4,{1}),packet(4,{1,0})};
    for (auto candidate : {id,old,Bytes(32,0),id,id}) {
        ext.responses.insert(ext.responses.end(),{packet(4,{}),packet(4,{1}),packet(4,{1}),packet(4,{0}),
            packet(4,{1}),packet(4,{0,0}),packet(4,candidate)});
    }
    Fake broken=ext;
    Session<Fake> edges{ext,{}, {}};
    std::vector<bool> hits;
    assert(extendEnrollment(edges,edge,id,[&](bool hit){
        hits.push_back(hit);
        if (hits.size()==5) edge.cancelled=true;
    }));
    assert(hits==std::vector<bool>({true,false,false,true,true}));
    assert(edge.presses==6 && edge.releases==6 && edge.rejected==1);
    assert(ext.sent.size()==ext.responses.size());
    for (auto failure : std::vector<Bytes>{{},packet(9,{})}) {
        broken.sent.clear();
        broken.responses[13]=failure;
        Session<Fake> stop{broken,{}, {}};
        EdgeUI failed;
        assert(!extendEnrollment(stop,failed,id,[](bool){assert(false);}));
        assert(broken.sent.size()==14 && failed.presses==failed.releases);
    }
    for (int attempts : {1,3,12}) {
        Fake retry;
        retry.responses.clear();
        for (int i=0;i<attempts+1;++i) {
            retry.responses.insert(retry.responses.end(),{packet(4,table),packet(4,{15}),packet(4,{}),
                packet(4,{1}),packet(4,{0}),packet(4,{1}),packet(4,{0,0}),i<attempts?packet(9,{}):packet(4,id)});
        }
        Session<Fake> link{retry,{}, {}};
        EdgeUI sample;
        int reopens=0, accepted=0;
        bool ok=runExtension(link,sample,id,[&](bool hit){assert(hit); ++accepted; sample.cancelled=true;},
            [&]{++reopens;return true;});
        assert(ok && accepted==1 && sample.rejected==attempts);
        assert(reopens==attempts && retry.sent.size()==size_t((reopens+1)*8));
        retry.sent.clear();
        EdgeUI cancelled;
        Session<Fake> cancelledLink{retry,{}, {}};
        assert(!runExtension(cancelledLink,cancelled,id,[](bool){assert(false);},
            [&]{cancelled.cancelled=true;return false;}));
        assert(retry.sent.size()==8);
        for (auto bad : std::vector<Bytes>{{},packet(8,{}),packet(9,{})}) {
            retry.sent.clear();
            size_t where=bad==packet(9,{})?6:7;
            retry.responses[where]=bad;
            Session<Fake> fault{retry,{}, {}};
            EdgeUI failed;
            assert(!runExtension(fault,failed,id,[](bool){assert(false);},[]{assert(false);return false;}));
            assert(retry.sent.size()==where+1);
        }
    }
    puts("FT9365 MoC framing, extension touches, cancellation and stop-on-failure PASS");
}
