// One-time maintenance before first NativeTouchID enrollment.
#include "../NativeTouchID/daemon/sensors/ft9365/operations.hpp"
#include "../NativeTouchID/daemon/transport/ntid_usb_iokit.hpp"
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>
using namespace ft9365;
using Clock = std::chrono::steady_clock;
struct Touch {
    Clock::time_point end=Clock::now()+std::chrono::seconds(20);
    bool active() { return Clock::now()<end; }
    bool wait() { usleep(50000); return active(); }
    void releaseMatch() {}
    void sampleIssue(unsigned) { puts("采样未通过"); }
    void down() { puts("检测到手指"); }
    void up() { puts("请抬起"); }
};
bool unused() {
    struct stat st{};
    for (auto path:{"/var/db/NativeTouchID","/var/run/ntid.sock"})
        if (lstat(path,&st)==0 || errno!=ENOENT) return false;
    return true;
}
int main(int argc, char **argv) {
    setbuf(stdout,nullptr);
    bool clear = argc==3 && std::string(argv[1])=="--remove-all-before-setup";
    if ((!clear && !isatty(0)) || !unused()) {puts("仅支持首次启用系统服务前运行。"); return 1;}
    if (NTIDUSBDevice::enumerateDevices(0x2808,0x1579).size()!=1) return 1;
    NTIDUSBDevice usb;
    std::string err;
    if (!usb.open(0x2808,0x1579,0,2,0x81,&err)) {puts(err.c_str());return 1;}
    Session<NTIDUSBDevice> s{usb,{}, {}};
    Slots slots;
    if (!inventory(s,slots) || slots.empty()) {puts("未找到可核对的槽位");return 1;}
    printf("当前已占用 %zu 个槽。无法区分 Windows Hello 和测试槽。\n",slots.size());
    if (clear) {
        if (std::string(argv[2])!="DELETE-"+std::to_string(slots.size())) return 2;
        while (!slots.empty()) {
            auto id=*slots.begin();
            if (!unused() || !removeOne(s,slots,id)) {printf("停止 %s\n",s.error.c_str());return 1;}
            slots.erase(id);
            printf("已核对，剩余 %zu 个槽。\n",slots.size());
        }
        return 0;
    }
    Bytes selected;
    for (int i=0;i<2;++i) {
        puts("先移开手指，等 2 秒后用要移除的同一根手指轻触一次。");
        Touch ui;
        Bytes hit;
        if (!identify(s,ui,slots,hit) || (i && selected!=hit)) {puts("两次识别未确认同一槽，已停止。");return 1;}
        ui.up();
        selected=hit;
    }
    puts("两次命中同一标识。删除这根手指可能影响 Windows Hello，无法撤销。\n确认仅删除此槽请输入 DELETE，其他输入取消。");
    char line[32]{};
    if (!fgets(line,sizeof(line),stdin) || std::string(line)!="DELETE\n") return 2;
    if (!unused() || !removeOne(s,slots,selected)) {puts("未确认清理成功，请检查槽表。");return 1;}
    printf("目标已移除，其他标识未变。剩余 %zu 个槽。\n",slots.size()-1);
}
