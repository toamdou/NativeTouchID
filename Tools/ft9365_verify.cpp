// Standalone membership check only. No account lookup or authentication events.
#include "../NativeTouchID/daemon/sensors/ft9365/operations.hpp"
#include "../NativeTouchID/daemon/transport/ntid_usb_iokit.hpp"
#include <chrono>
#include <cstdio>
#include <unistd.h>
using namespace ft9365;
using Clock = std::chrono::steady_clock;
struct Scan {
    Clock::time_point end = Clock::now()+std::chrono::seconds(20);
    bool active() {return Clock::now()<end;}
    bool wait() {usleep(50000);return active();}
    void down() {puts("检测到触摸，请保持接触。");}
    void up() {puts("请抬起。");}
};
int main() {
    setbuf(stdout,nullptr);
    NTIDUSBDevice usb;
    std::string err;
    if (!usb.open(0x2808,0x1579,0,2,0x81,&err)) {puts(err.c_str());return 1;}
    Session<NTIDUSBDevice> s{usb,{}, {}};
    Slots stored;
    if (!inventory(s,stored) || stored.empty()) {puts(s.error.c_str()); return 1;}
    Bytes matched;
    Scan ui;
    puts("请等 2 秒，然后用刚才录入的手指完整覆盖传感器。");
    if (!identify(s,ui,stored,matched)) {
        if (s.reply.empty()) puts(s.error.c_str());
        return 1;
    }
    puts("芯片返回了已登记的完整标识，仅验证设备识别，未关联账户。");
    if (!s.exchange(0xaf,{0},720)) {puts(s.error.c_str());return 1;}
    unsigned tags=0;
    bool tagged=false;
    for (auto &id:stored) for (size_t i=0;i<720;i+=72) {
        if (!std::equal(id.begin(),id.begin()+8,s.reply.begin()+i)) continue;
        ++tags;
        if (id==matched) tagged=true;
    }
    printf("槽位数=%zu 已有元数据条目=%u 本次命中已有元数据=%d\n",stored.size(),tags,tagged);
}
