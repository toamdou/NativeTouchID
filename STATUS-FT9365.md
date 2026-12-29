# 星耀 14 · FT9365

2026-12-29 在 P916F-HPT-R、macOS Tahoe 26.7.6、NativeTouchID 1.0.1 上验证。仅绑定 USB `2808:1579`。传感器在芯片上录入与匹配，系统存储带版本的槽标识。此方案没有 Apple Secure Enclave 的安全保证。

## 实机结果

| 项目 | 结果 |
|---|---|
| 系统设置录入 | 16 次芯片采样完成。边缘阶段 6 次独立命中，3 次未命中后均可继续 |
| 锁屏解锁 | 用户确认成功，系统记录普通匹配成功 |
| 未登记手指 | 一次拒识测试记录 `NO-MATCH`，随后取消验证窗口。不能据此估算误识率 |
| 本地终端 sudo | `sudo -k /usr/bin/id -u` 对应系统 `MATCH`，输出 `0`。仅在 `sudo_local` 启用系统 `pam_tid.so`，保留密码回退 |

实机验证版本为 `db0e772`。后续源码清理移除了临时采集命令、独立实验探针和逐次匹配日志。未在本次清理中替换已验证的系统服务。

## 构建与维护

从 `ft9365-port` 分支递归拉取子模块，使用 macOS Command Line Tools 构建 x86_64 版本。发行包中的原版 `ntidd` 不包含本适配。

```sh
bash Tools/build-daemon-clang.sh
./build-ft9365/ntidd --list-sensors
clang++ -std=c++17 Tools/test_ft9365.cpp -o build-ft9365/test
./build-ft9365/test
```

日常录入和删除使用系统设置。`Tools/ft9365_cleanup.cpp` 仅用于首次配置前的槽位维护，不参与守护进程构建。删除芯片槽位可能影响 Windows Hello。

边缘阶段只接受本次注册的标识。`0xAA` 返回 9 时关闭当前会话，等待 300 ms 后重新核对清单，检测抬指和新触摸。其他非成功状态、帧校验错误或 USB 断链立即停止。禁止 USB reset、触摸后清除 stall 或重放失败写帧。睡醒后的稳定性仍需验证。
