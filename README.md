# NativeTouchID · 星耀 14 FT9365

[下载 FT9365 指纹 1.0.1 ZIP](https://github.com/toamdou/NativeTouchID/releases/download/1.0/Xingyao14-Touch-R39-Offline-1.0.zip) · [安装与回退](Tahoe/README.md) · [星耀整机索引](https://github.com/toamdou/xingyao14-macos-tahoe)

**离线安装** · 完整解压 Release 的 Offline ZIP，双击包内 `Install.command`，授权一次即可。无需联网、开发工具或预装 Python。仓库根目录脚本仅接受同目录的离线 ZIP。

使用 FT9365 2808:1579 和 Lilu。安装驱动、ntidd 和 ntidctl。不存在 sudo_local 且系统支持密码回退时启用 pam_tid，已有配置不覆盖。重启后在系统设置录入。无 Apple 安全隔区保证，不清除芯片槽位。


仅适配 `2808:1579`。使用本分支的 `ntidd`，保留系统密码。芯片录入与匹配不等于 Secure Enclave。系统是否显示指纹提示由应用和系统策略决定。

## 源码

递归获取子模块后，使用 `bash Tools/build-daemon-clang.sh` 构建守护进程与 CLI。内核部分见 `NativeTouchID.xcodeproj`。上游 [NativeTouchID](https://github.com/lzhoang2801/NativeTouchID)。
