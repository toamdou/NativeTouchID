# FT9365 指纹适配进度与阻塞问题

## 当前实现 · Match-on-Chip

**2026-12-29 15:30 系统设置录入通过，用户确认锁屏解锁成功。** 星耀实机运行 `db0e772`。15:30:17 系统收到 `enrollResult`，随后开始单候选扩展录入。到 15:30:30 为止，6 次独立 `extension hit=1` 均对应系统 `MATCH`。期间 3 次 `AA/9` 未计为成功，后续按指仍有响应。15:30:45 普通匹配也返回 `MATCH`。本轮没有连续三次拒绝，连续 12 次拒绝后恢复的结果来自模拟测试。未登记手指拒识与 sudo 仍待独立验证。以下为排查过程，早期状态按时间顺序记录。

### 系统设置第二阶段 · `90022b7`

重启后已加载 1.0.1。两次系统录入均收到 `enrollResult`，进入第二阶段后只有一次 `MATCH`，随后系统删除未完成的身份。旧版 FT9365 把扩展录入当成单次匹配，第一次回调就释放任务。

新服务保留扩展操作，要求候选集只有本次登记的一个标识。每次必须先看到 id2 无手指，再检测新触摸，独立采样并比对完整标识。仅向系统报告实际命中，不用重复回调填充进度。取消、超时或传输错误结束操作。芯片自行管理模板，当前没有证据表明扩展识别会更新芯片内模板。模拟测试涵盖连续按住、低质量样本、其他手指、空标识、连续成功、取消、非成功状态与断链。

### 边缘阶段后段停滞 · `db0e772`

`9b7c0a7` 的实机日志确认系统请求 `extension=1`，一个候选，`A6` 成功后可能出现 `AA` 状态 9。`268da39` 实测两次有效 MATCH 后连续出现三次 `AA/9`，驱动在 15:27:27 停止，系统到 15:27:59 才取消。此时 UI 仍在等待后续触摸。

`db0e772` 将扩展录入期限交给 BiometricKit，只对通过帧校验的 `AA/9` 结束当前会话、提示调整、关闭 USB，等待 300 ms 后另开会话。重新核对槽表、抬指、新触摸和完整匹配。移除扩展阶段的三次上限和两分钟定时器。其他非成功状态、BCC 错误及断链仍立即停止。未改变普通解锁失败计数。离线用例包括连续 12 次拒绝后成功、新会话前取消、`A6/9`、`AA/8` 和超时。变更仅涉及 `ntidd`，未改 EFI、PAM。

星耀 `2808:1579` 已用 CLT 构建，`--probe-only` 实测 64×80，描述符 `caps=0x2`。原主机抓图实验保留在 Git 历史 `dd0946d`。0579 和 0599 未实测，暂不自动绑定。使用 `bash Tools/build-daemon-clang.sh`，不要用发行包里的旧 `ntidd`。

1. 读取 `AB` 槽表，以 `A9` 开始录入，16 次采样全部通过，剩余次数从 15 递减到 0。`A3` 后完整槽表增加且只增加预期标识。未写 `AF` 共享元数据。
2. 同会话立即验证未匹配新标识，程序停止。重新打开后的独立验证命中两个已用标识之一，均没有 `AF` 元数据，无法确定命中哪一个。连续识别曾再次出现 USB 断链，未把任何旧槽导入账户。
3. 系统驱动仅接受由当前账户候选集提供的带版本 32 字节槽标识，校验设备清单，空值、重复及非候选标识均拒绝。删除只针对明确的本地记录，未实现整机清空。断链、取消和本地保存失败可能留下未绑定槽。系统设置注册、负例、锁屏、sudo 仍需实测，未达到日常认证标准。
4. `Tools/ft9365_roundtrip.cpp` 需本机输入 YES，涉及实际写入芯片。仅在验证与前后清单一致时尝试删除新槽。`Tools/ft9365_verify.cpp` 只验证是否命中设备清单，不做账户认证。未保存指纹图像或公开槽标识。
5. 首次启动服务前，经用户明确授权，独立工具 `Tools/ft9365_cleanup.cpp` 用 `A8` 按完整标识逐个删除。每次删除前后读取清单确认只减少目标，实测 2 → 1 → 0。关闭后重新打开读取仍为 0。此操作会影响 Windows Hello。系统服务不自动清除旧槽。
6. 已完成实机 EFI 备份、OpenCore 配置校验，部署 NativeTouchID 1.0.1 和定制服务 `18b9689`。启动参数为 `--sensor ft9365`。系统 PAM 未改。重启后在系统设置中重新注册，验证已登记手指、未登记手指、删除、锁屏与睡醒后识别，再考虑 sudo。

## 2026-12-29 二次核对，以下更正优先于旧记录

Windows DLL 的 `ThreadProc` 在 RVA `e982` 写入小端 16 位值 2，`e989` 发送 `3B 02 00`。随后释放锁并返回状态循环。`e9d6` 的 `A6` 成功路径在 `eb82` 将两字节交给 `1e94` 打包。没有发现固定等待或接着读取 SRAM 的调用。`6048` 的直接调用点在 `55cc`，属于另一条路径。2789 ms 是观测值，重置原因未证实。

[libfprint 的对应实现](https://gitlab.freedesktop.org/libfprint/libfprint/-/blob/master/libfprint/drivers/focaltech_moc/focaltech_moc.c) 明列 2808:1579，识别阶段的 `80` 只有一个参数 `02`，省去 `3B`。`A6` 回传错误和剩余次数，不是像素。仅检验采集状态，不能证明身份匹配。没有采用上游 USB reset。

`--tool moc-idle` 仅读取次数、摄动和单字节 id2。无录入会话直接 `A6` 仍使 HS03 报 hardware connection lost，约 522 ms 后重新枚举，已停用该实验。`--tool moc-trial discard` 以 `A9` 开始临时录入，三次不同触摸的 `A6` 均返回成功，剩余 15、14、13，`A7` 空载荷成功。`AB` 后续显示一个已用槽，缺少测试前计数，不能判断归属。不保存图像。旧抓图工具已停用，不要安装。下文为历史实验记录，旧命令不再适用。

离线测试使用 `clang++ -std=c++17 Tools/test_ft9365.cpp -o build-ft9365/test && build-ft9365/test`，先创建输出目录。

> 记录日期：2026-12-29。目标：给 Xingyao 14（Radeon 780M，macOS 26.7.6）的内置 FocalTech
> FT9365 指纹模块（USB `2808:1579`）做 NativeTouchID 移植，最终在系统设置里完成 Touch ID
> 注册、sudo PAM、锁屏解锁。本文只记录事实与已排除的假设，不含下一步的执行承诺。

## 1. 源代码与资料位置

| 内容 | 位置 |
|---|---|
| NativeTouchID 原仓库克隆（骨架） | `~/Desktop/780mmetal/NativeTouchID-FT9365`，`origin = github.com/lzhoang2801/NativeTouchID`，HEAD `66f27aa`；相对上游的改动只有：注册表 2 行、新目录 `NativeTouchID/daemon/sensors/ft9365/`、`Tools/build-daemon-clang.sh`、`Tools/compat_memset_s.h`、`Tools/ft9365_libusb_probe.c`、本文档 |
| FT9365 驱动（生产代码） | `NativeTouchID/daemon/sensors/ft9365/ntid_ft9365.{cpp,hpp}` |
| 驱动注册 | `NativeTouchID/daemon/sensors/ntid_sensor_registry.cpp`（+2 行） |
| CLT clang 编译脚本 | `Tools/build-daemon-clang.sh` → 产物 `build-ft9365/ntidd`、`build-ft9365/ntidctl` |
| libusb 版独立探针（传输层实验） | `Tools/ft9365_libusb_probe.c`（源码已留底）；libusb 1.0.27 静态库在临时目录 `<tmp>/libusb-build/libusb-1.0.27/libusb/.libs/libusb-1.0.a`（sha256 `ff49b5a3…81b824`，临时目录可能被清理，源码可从 github releases 重新拉取编译：`./configure --disable-shared --enable-static && make -j4`） |
| 线协议逆向文档（权威） | `<legacy-data-disk>/Xingyao-Stable-Set-20261203/04-Fingerprint/docs/ft9365_protocol.md` |
| 交接文档 | `<legacy-data-disk>/Xingyao-Stable-Set-20261203/04-Fingerprint/docs/HANDOFF.md` |
| 旧 hack-touchid 适配后端（参考实现） | `<legacy-data-disk>/Xingyao-Stable-Set-20261203/04-Fingerprint/ht_copy-adapted/ft9365/ft9365_capture.c` + `ft9365_proto.h` |
| Windows 驱动包（DLL 原件，未在本机反编译） | `<legacy-data-disk>/Xingyao-Stable-Set-20261203/04-Fingerprint/FT9365-Windows-driver/drivers/FtWbioDriverUmdf.dll` |
| libfprint MoC 参考实现 | `https://gitlab.freedesktop.org/libfprint/libfprint/-/raw/master/libfprint/drivers/focaltech_moc/focaltech_moc.c`（本地副本在临时目录 `opencode/focaltech_moc.c`，可能已清理） |
| 预编译 kext（安装阶段用，未装） | `https://github.com/lzhoang2801/NativeTouchID/releases/download/1.0.1/NativeTouchID-1.0.1-RELEASE.zip` |
| 开机配置（未改动） | `<EFI-partition>/OC/config.plist`（须经管理员挂载；任何写入需用户明确确认） |

上游其他驱动的写法（已逐一读过，作为对照）：ELAN USB 用精确长度单次读（PreScan 轮询 4 秒、
图像按剩余字节精确读）；ELAN MoC 发命令后用 500ms 切片纯读应答；Goodix533c 用 16K 缓冲流式读。
所有上游驱动只在 init 时 clearStall，从不在抓图期间清。

## 2. 当前进度

已完成：

- 克隆上游并接入 FT9365 驱动骨架（镜像 `ntid_elan_usb` 的 Match-on-Host + press matcher 结构）；
  `ntidd --list-sensors` 能识别 `ft9365 present=1`；`--probe-only` 稳定成功。
- 传输层/帧编解码经真机验证：帧格式 `02 | be16(plen+1) | cmd | payload | BCC(XOR len..payload)`，
  状态 4 为唯一成功码。以下命令在健康设备上均实测回 4：版本 `0x30`、ReadInfo `0x80`（id1/id2/
  id3/id4/id5/chipid/alive）、Custom `0x82{0x78}` 摄动、`0x3B{01}`/`0x3B{02,00}`、`0x37{01,01,00}`、
  `0xA5`（MoC 注册次数，载荷 `0x0f`）、`0xA6`（空闲时，载荷 `00 00`，约 73ms）、`0xA7`。
- 生产驱动逻辑已按两次"手指等待失败"的教训修正：`pollFingerPresent` 改用 id2（手指门控，原实现
  误用 id1，idle 时恒回 A5 5A）；等待前先发 `0x82{0x78}` 摄动（原实现发被拒的 WriteInfo 模式 6）；
  删除 init 中的 WriteInfo 初始化；单次尝试模式下禁止 clearStall 重写。

**未完成（关键）**：真机抓图从未成功。生产驱动 `captureFrame` 当前序列是
触发 `0x3B{02,00}` → 读 `0xA6` → `0x8B`，其中 **`0xA6` 读回这一步在 macOS 上已被证明会杀死
USB 管道**（见 §3），所以驱动现在仍不可安装使用，未写入 EFI、未装 LaunchDaemon、未重启验证。

## 3. 当前阻塞：`0xA6` 捕获处理期间设备停摆，macOS 服务在约 2.8 秒死亡

完整证据链（每项均为本机真机实测，2026-12-29）：

| 环节 | 结果 |
|---|---|
| 摄动 `0x82{78}`（触摸前） | status 4；是触摸后 OUT 不死的必要前置（不摄动触摸则写超时、IN 静默 25 秒） |
| id2 手指沿 | 可靠（0→1）；带指纹的那次轮询事务耗时约 80–110ms（其余约 2ms） |
| 触发 `0x3B{02,00}` | status 4，约 1–2ms 回复 |
| 触发后纯 IN 抽流 | 干净超时、无数据、无错误（设备 USB 存活） |
| 触发+抬起后直接 `0x8B`（不经 `0xA6`） | status 9 立即被拒（捕获未完成） |
| 空闲 `0x8B`（摄动后/触发后） | status 9 |
| `0x87` WriteInfo（各种前置后） | 全系 status 9；`0x37`、`0xA7` 前置后仍 9，健康检查不受影响 ⇒ 此固件人格没有该命令，OnScanImage 路线排除 |
| `0xA6`（触摸后，任何读法） | 写被接受，随后设备停摆：切片读 / 重发读 / 单个 15 秒长读 / 只写不读静默等待，**全部**在约 2.8 秒时以 `device not responding (0xe00002ed)` 结束，之后管道变 `NoDevice (0xe00002c0)`，libusb 侧为 "no connection to an IOService" |
| 死亡时刻 | 两次长读实验均为写后**恰好 2789ms**（手指全程按住、手指 1 秒抬起两种情形相同）⇒ 是设备侧固定时序（处理超时/USB 栈重置），不是宿主读法 |
| 重开恢复 | 关闭重开 USB 后 prime/版本/id2 立即正常（设备本身健康，未掉总线）；但重开后 `0xA6` 状态字回到 `00 00`（与空闲相同）、`0x8B` 及摄动/触发阶梯重试全回 9 ⇒ 捕获会话不跨重开存活 |
| clearStall（触摸后） | 使错误升级（NoDevice），已从所有触摸后路径移除；上游亦只在 init 清 |

已排除的假设：缺摄动、手指沿字段选错、读切片太短、需要重发读、需要等处理完再读、
同步 vs libusb 传输差异（libusb 下同样在 2.8 秒死亡）、抬起时机（1 秒抬/全程按均同点死亡）。

工作假设（未证实）：`0xA6` 在此固件里做同步捕获+处理并停摆 USB 超过 2.8 秒；
Windows UMDF 没有"2.8 秒杀服务"的看门狗，其 BulkRead 重试（≤10×2s）能熬到回复。
macOS 上任何保持同一句柄的读法都熬不过去，而重开又丢会话——两难是当前死结的本质。

未查清的细节：Windows ThreadProc 中触发与读状态之间是否有轮询/等待步骤、触发字节 2 的真实值
（反编译只见到 `[0]=0x02`）、`0xA6` 处理到底等什么（抬起？固定曝光？）、设备为何恰在 2789ms 重置 USB。
这些须离线重读 `FtWbioDriverUmdf.dll` 对应函数（ThreadProc `0x18000e4b0`、`ff_sc_GetImageStateFromDev`
`0x180005668`、触发调用点）才能回答；本机没有现成的反编译产物，需重新反编译。

备选方向（均未验证）：① 按原文补齐 ThreadProc 细节后重试；② MoC 路线移植
（libfprint `focaltech_moc`：`0xA5`/`0xAA`/`0xAF` 等在该固件上回 4，但其捕获同样走 `0xA6`，
大概率撞同一死结，除非其等待方式不同）；③ 寻找能在 macOS 上延长 IOService 存活的方法
（未知的宿主侧手段）。

## 4. 硬性约束（任何后续工作都须遵守）

- **绝不调用 `libusb_reset_device`/USB reset**：该内置模块会掉出总线，只能整机重启恢复。
- 帧必须逐字节正确（BCC 规则见 §2）；非 OK 状态出现即停，不连续对设备刷命令（坏帧计数会把链路退化到 status 9 + 端点 stall）。
- 触摸后不 clearStall、不重发写帧（见 §3）。
- 写 EFI/NVRAM/系统级驱动或需重启的改动前，必须先备份且经用户明确确认。
- Wine 严禁使用；逆向分析 DLL 本身允许。
- 本机只有 CLT clang（无可用 Xcode）、无 Homebrew；SIP 已关、无免密 sudo（管理员操作走 GUI 授权）。

## 5. 常用命令

```bash
cd ~/Desktop/780mmetal/NativeTouchID-FT9365
bash Tools/build-daemon-clang.sh                      # 编译 ntidd/ntidctl
./build-ft9365/ntidd --list-sensors                   # 应见 ft9365 present=1
./build-ft9365/ntidd --sensor ft9365 --probe-only --verbose   # 64x80、fw=FT93xx_APP_FT9001_USB_DEC_SV0.1_4641
./build-ft9365/ntidd --sensor ft9365 --verbose --tool preflight   # 无手指全项预检（须手指离开）
./build-ft9365/ntidd --sensor ft9365 --verbose --tool idle8b <prefix>  # 无手指 SRAM 可读性探测
# libusb 探针（Tools/ft9365_libusb_probe.c，编译链接见 §1 的 libusb 静态库）：
./ftprobe idle                                        # 无手指等价验证
./ftprobe capture <out.pgm>                           # 手指抓图实验（须用户在场配合按住）
```

驱动里还留有一批只读诊断工具（`watch`、`cap2`–`cap5`、`threadcap`、`probe2`、`first`、`capture`），
都集中在 `runStandaloneTool` 内，属实验代码，勿当生产流程引用；其中 `capture`/`cap6` 的后半段序列
已被 §3 的结论部分推翻（不要再按 `0xA6` 同步读的原样跑手指测试）。

设备指纹：`2808:1579`（别名 `0579`/`0599`），位置 `0x60300000`，几何 64×80（注意不是文档默认的 80×128），
固件 `FT93xx_APP_FT9001_USB_DEC_SV0.1_4641I`，alive id `0x30` 实测 `0x65`、chipid `0x16` 实测 `65 93`。
