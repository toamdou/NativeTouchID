# 星耀 14 · FT9365

2026-12-29 在 P916F-HPT-R、macOS Tahoe 26.7.6、NativeTouchID 1.0.1 上验证。仅绑定 USB `2808:1579`。传感器在芯片上录入与匹配，系统存储带版本的槽标识。此方案没有 Apple Secure Enclave 的安全保证。

## 首次安装

[下载单脚本压缩包](https://raw.githubusercontent.com/toamdou/NativeTouchID/ft9365-port/FT9365.zip)，解压后双击 `Install-FT9365.command`，授权后等待成功提示。手动重启并用密码登录，在「系统设置 → 触控 ID 与密码」添加自己的指纹。脚本不会导入或清空芯片上的旧指纹。第三方脚本未经 Apple 公证，系统可能要求在「隐私与安全性」中确认打开。请先核对下载来源和 [SHA-256](FT9365.sha256)。

适用于星耀 14 H 255、Tahoe、OpenCore 1.0.8、已启用 Lilu、Vault 为 Optional 的首次安装。仅检查内置磁盘的 FAT EFI 分区，须有且仅有一个 OpenCore。脚本检查 CPU、系统与 USB 标识，无法单凭这些标识确认机型或实际引导来源。若从外置磁盘引导，请勿运行。多套 OpenCore、已有其他版本服务、自定义 PAM 不兼容或配置校验失败时停止。

安装会备份 EFI 和 PAM 到 `/var/root/FT9365-install`，在 Lilu 后插入 NativeTouchID，部署 `/Library/FT9365` 及系统启动服务，按 Apple 模板启用本地 `sudo` 指纹认证。不会改写主 `sudo` 文件。已有兼容的 `sudo_local` 会保留。重启前服务不会自动加载。

解压目录中运行 `bash Install-FT9365.command --check` 可仅检查内置文件。执行 `bash Install-FT9365.command --undo` 可撤销本脚本的安装，随后手动重启。回退前会比对安装记录，文件有变化时停止。建议始终保留可启动的备用 EFI。回退不会删除指纹数据。

安装器在星耀上使用真实 EFI 备份和隔离的系统目录测试，覆盖安装、重复运行、中断回退、已有兼容 PAM 和撤销。生成的配置与实机配置逐项相同。尚未在另一台全新机器上完成安装与重启验证。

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
