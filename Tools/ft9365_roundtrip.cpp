// Interactive sensor test only. Never installs or calls the authentication stack.
#include "../NativeTouchID/daemon/sensors/ft9365/operations.hpp"
#include "../NativeTouchID/daemon/transport/ntid_usb_iokit.hpp"
#include <chrono>
#include <cstdio>
#include <unistd.h>
using namespace ft9365;
using Clock = std::chrono::steady_clock;
struct Console {
    Clock::time_point end = Clock::now() + std::chrono::seconds(100);
    bool active() { return Clock::now()<end; }
    bool wait() { usleep(50000); return active(); }
    void down() {}
    void up() {}
    void feedback(unsigned n) { printf("样本未接受 (%u)，抬起后稍微移动手指。\n", n); }
    void progress(unsigned n) { printf("已接受 %u / 16，请抬起。\n", n); }
};
int main() {
    setbuf(stdout, nullptr);
    puts("FT9365 独立测试。将录入一枚新指纹到芯片，然后验证。成功后只移除本次新建的槽。\n"
         "若中断或断链，新槽可能保留。不要使用已录入的手指。不会改动 macOS 登录设置。\n"
         "手指离开传感器，确认同意请输入 YES 并回车，其他输入取消。");
    char input[16]{};
    if (!fgets(input, sizeof(input), stdin) || std::string(input)!="YES\n") return 2;
    NTIDUSBDevice usb;
    std::string err;
    if (!usb.open(0x2808,0x1579,0,2,0x81,&err)) { puts(err.c_str()); return 1; }
    Session<NTIDUSBDevice> s{usb,{}, {}};
    Slots before, after;
    if (!inventory(s,before)) { puts(s.error.c_str()); return 1; }
    Bytes id, matched;
    Console ui;
    puts("请用同一手指反复轻触，每次完全抬起，略微变换位置。限时 100 秒。");
    if (!enroll(s,ui,id)) { printf("录入停止 %s\n",s.error.c_str()); return 1; }
    if (before.count(id)) return 1;
    usb.close();
    usleep(1000000);
    if (!usb.open(0x2808,0x1579,0,2,0x81,&err)) {puts(err.c_str()); return 1;}
    puts("新槽已确认。抬起手指，等 2 秒，再使用同一手指轻触一次验证。");
    ui.end = Clock::now()+std::chrono::seconds(20);
    if (!identify(s,ui,{id},matched) || matched!=id) {
        printf("验证停止，未删除新槽 %s\n",s.error.c_str()); return 1;
    }
    puts("验证成功，正在核对槽位。");
    auto expected = before;
    expected.insert(id);
    if (!inventory(s,after) || after!=expected || !s.exchange(0xa8,id,0) || !inventory(s,after) || after!=before) {
        printf("未确认恢复原槽位 %s\n",s.error.c_str()); return 1;
    }
    puts("已确认只移除本次新槽，原槽位未变。");
}
