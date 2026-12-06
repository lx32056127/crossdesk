# 网易 UU 对齐实施记录

本记录跟踪 2026-12-02 用户批准的实施方案。源码、自动化测试、平台编译和现场验收分别记录，未验收项目不视为已交付。所有修改保留在工作区，未经授权不提交、不部署。

2026-12-04 优先级按用户最新要求调整为 **Windows 被控/主控与 Android、iOS 移动主控**。共享协议和 Linux 构建用于回归，其他桌面平台的独立功能后移。用户禁止通过 LabMCP 在 Windows 终端执行，本批仅在当前 Linux 工作区开发、构建和测试，不通过其他远程方式绕过该限制。

## 2026-12-04 Android 控制 Windows 的文件管理

- Android 控制栏新增“远程文件管理”和“传输任务”。接通桌面 `file_browser` 协议：主目录、Windows 磁盘列表、父目录/指定路径、分页浏览、新建文件夹、重命名、移入回收站、单文件下载和上传到选定目录。旧端缺少修改/回收站能力时禁用相应入口；回收站失败不永久删除。
- 新增共享 `MobileFileBrowser` 控制端适配。文件系统操作沿用桌面后台工作线程；出站消息与发送队列由 RTC 执行器取出，均绑定连接编号。手机拒绝对端主动浏览、修改和读取本地文件，仅允许已请求下载在会话私有目录内预留接收位置；拒绝路径穿越、驱动器路径和未知目标，限制目录条目、请求及队列数量。
- 上传选择器保留原会话、连接编号和目标目录；异步读文件后再次核对。选择器暂存副本保留实际文件名，并修复 JNI modified UTF-8 导致表情字符路径无法打开的问题。上传准备失败与其他下载失败按独立操作编号区分，防止误删另一操作的暂存文件。
- 文件任务按发送/接收方向和 wire ID 分开显示，采用实际 ACK/接收字节数，界面最多每 100 ms 刷新；支持暂停/继续、1/5/10 MiB/s 限速、取消、逐个保存已完成文件。完成/失败/取消后全部任务进入终态，5 秒后隐藏窗口；关闭仅隐藏，控制栏可重新打开。暂停任务不按完成隐藏。
- 本机验证：Android ARM64 Debug 完整构建和签名检查通过；共享手机/桌面协议测试通过 1100 项分页、中文目录、原子不覆盖、回收站、双向 3 MiB 内容校验、实际中间进度、暂停/继续/限速/取消、越界请求拒绝及旧连接请求作废。Android 状态模型 4 项 JVM 测试通过，覆盖 Windows 路径、同 ID 双方向任务、旧目录回复隔离和终态 5 秒；共享桌面文件变更/流控回归通过。最终 APK/桌面回归归档见本批产物 README。
- 范围仍有限：此批新增入口为 Android；iOS 文件浏览入口尚未接入。Android 暂不提供文件夹整体导出、跨断线持久续传或完成校验清单；收到的文件应在结束会话前保存到系统文件位置，会话私有缓存随会话关闭清理。未安装到手机，未完成手机触控界面、Windows 双机文件传输或 UU 延迟实机验收。

## 2026-12-04 iOS 文件传输对控制队列的影响

- 检查发现原 iOS `sendFileAtURL` 在串行 RTC 执行器中通过循环读完并发送整个文件，期间同一执行器上的键鼠、工具状态及关闭操作无法运行。现改为共享 `file_transfer::Session`，定时器每次最多发一个分块，活动发送使用 5 ms 调度，未 ACK 数据最多 1 MiB。原文件不删除；系统文件选择器授予的访问资源持有到文件流关闭后，在完成、失败或断线时释放。
- 接收改用同一共享引擎，最多四个并行接收任务。接收回调最多排队 64 个有长度上限的分块，RTC 端按会话 generation/epoch 检查再写入；乱序数据未齐时不发布最终文件，不因最后一块先到而提前完成。完成文件继续保存在 `Documents/Received`，同名文件不覆盖，断线清理未完成的暂存目录。
- Linux C++ 测试使用 iOS 相同的“不删除源文件、平铺接收目录”选项，通过 8 MiB 文件、逐次 pump、1 MiB ACK 窗口、越界完成 ACK 拒绝、乱序接收、原文件保留、同名保护和断线清理。新桥接方法抽取后通过 Linux Clang 的 Objective-C++/ARC 语法检查，Foundation 声明为测试占位；该检查不能替代 Apple SDK 类型检查或整包构建。没有 iOS/Windows 实机吞吐、键鼠延迟或 UU 对比数据，不宣称已达到 5–15 ms。

## 2026-12-04 QUIC 接入与构建验证

- 新增 `MINIRTC_ENABLE_QUIC`。完成跨平台构建与桌面实际传输验证后，Windows/Linux/Android 新构建默认启用；Apple/Harmony 暂不默认启用。可靠数据通道接入 picoquic，复用 ICE 路径；双向 TLS 绑定当前 DTLS 已验证证书，禁用 0-RTT，按可靠通道独立 QUIC 流。旧端保留 KCP，协商后不在会话中切换。详情见 `quic-data-transport.md`。
- Linux 固定依赖包构建通过；真实 TLS 内存模拟测试通过丢包/乱序/重复/篡改、双向消息、错误服务端及客户端证书、背压、消息大小和握手超时。同机真实 ICE/DTLS/QUIC 的双向 1 MiB 传输、停发与无 QUIC 声明的兼容路径通过。新增测试显式取消 `NDEBUG`，确保 Release 构建也执行断言；早期未取消该宏的 Xmake 测试日志作废。
- Linux 完整桌面启用与关闭 QUIC 均编译通过；Android ARM64 原生库与启用 QUIC 的 Debug APK 构建通过，签名、16 KiB 对齐及包内依赖声明核验通过。Gradle 增加 `-PenableQuic=true/false`，关闭配置也已回归；许可证根据实际链接的依赖生成。未安装 APK，未完成手机实机 QUIC 会话验收。
- Windows 已修复 picotls 的 CMake 路径遗漏兼容头/时间函数、误构建 Unix CLI 的问题；完整 GUI（MSVC 14.44、CUDA、QUIC）构建通过。QUIC 封装、真实 libnice ICE、公共 MiniRTC API 和带宽统计四组测试均原生编译并运行通过，包含双向 TLS、丢包/乱序/篡改、错误证书/错误签名私钥、四线程连接及 KCP 兼容。未替换或启动用户正在使用的客户端。
- QUIC 实际线路字节已纳入数据带宽，不混入 RTP 包数/丢包率。带宽计算修复 32 位乘法在约 4.3 Mbps 以上溢出的问题，并原子读取/清零计数，避免窗口切换漏计；独立统计测试及公共 API 双向文件测试通过。旧 KCP 突发文件传输期间曾丢失单次不可靠输入，测试改为按该通道语义持续发送；可靠文件和回复仍严格校验数量/内容。
- 尚未证明改善用户现场的端到端延迟，也未完成跨网吞吐和多会话压力验收。
- Windows 修复 NVDEC 测试目标在 Xmake 声明域调用 `assert` 的错误；依赖构建已通过 libnice、SVT-AV1、libdatachannel 等。SVT-AV1 增加固定提交的归档下载，并重新构造 Git tree 核对为 `e460dc759295636461d83e71bcfcb26cde46adb9`，与原固定提交相同。
- QUIC 日志位于 `/tmp/crossdesk-toolchain/quic-research/`：`transport-test-final.log`、`ice-test-final.log`、`transport-sanitized.log`、`peer-traffic-test-final.log`、`io-statistics-test.log`、`android-apk-final.log`、`android-apk-default.log`。源码接入后的最终整包与回归结果后续追加。

## 固定需求与基线

- 被控端：i9-9900K + RTX 3080 Ti；主控端：用户确认 i9-12900H + 3060 Ti。
- 同城市、同运营商跨网，两者均直连；UU 使用 H.265。用户报告 UU 5–15 ms，CrossDesk 30+ ms，面板和实际滞后均有差异。
- 分辨率、帧率、两端日志和测量口径尚无同条件现场记录；验收硬件以用户确认的配置为准。
- 游戏低延迟、办公高画质分别保存配置；Windows、Android、iOS 推进。
- 粘贴才传文件；双向剪贴板各自可开关；传输中显示实时进度，结束后 5 秒关闭；关闭仅隐藏，取消独立。
- 终端默认管理员，需要已授权管理员令牌；驱动采用成熟方案并允许分步安装；VB-CABLE 未取得再分发许可，不随包分发。

## 实施与验证矩阵

| 项目 | 当前状态 | 后续验收 |
| --- | --- | --- |
| 按需文件剪贴板、实时进度、双向控制 | 桌面协议/UI、Windows lazy IStream、移动文本方向开关已接入；基础桌面、Android 编译及 Windows 原生测试通过；边界修复复测中 | 双机 Explorer 粘贴、取消/隐藏、断线、多目标；移动图片/文件接入 |
| 延迟诊断 | 添加 P50/P95/P99 与采集到接收、接收到呈现分段，真实呈现与估算分离；统计测试和 Linux 编译通过 | 同条件 UU H.265 A/B 与输入到画面测量，不能用 RTT 代替 |
| 游戏/办公模式 | 游戏队列预算、编码前过期丢弃、桌面/Android/iOS 分模式配置已接入；Linux 桌面与 Android 编译、Windows 原生策略测试通过 | 两模式独立配置、桌面/移动 UI、H.265 高帧率与弱网回归 |
| 高级画质与原生呈现 | 已接入协商式 H.265 SDR 4:4:4、DXGI BGRA 采集、NVENC/NVDEC 与 RGB 呈现，Windows 生产硬件测试及完整客户端构建、Linux GL 像素/界面/协议回归通过；HDR Main10 的会话设置、DXGI FP16 采集与原生呈现已接入，Linux/Android 构建及 Linux GPU 色调映射回归通过 | 4:4:4 双机桌面验收、GPU 解码输出优化；HDR 最新 Windows 集成尚未完整编译和双机验收，当前存在 CPU readback/upload；HDR 与另一个连接的 SDR 4:4:4 暂不能共用采集 |
| 游戏外设 | 桌面和 Android 单手柄选择、会话授权、Windows ViGEm Xbox 360 映射、震动回传、500 ms 输入失联释放；Android 增加菜单/失焦中性状态及后台停止；两平台构建与状态/协议测试通过 | iOS 单手柄/震动入口已接入源码并通过 Swift 映射与共享协议测试；Apple 整包编译、实体手柄/游戏/震动双机验收和多手柄待完成；ViGEm 上游已停止维护 |
| 麦克风 | 桌面设备选择、单会话授权、独立 Opus 上行到 VB-CABLE 及 Android 前台录音入口已接入；Linux 完整构建、Linux/Windows 模拟测试、弹框回归与 Android APK 构建通过 | VB-CABLE 真实双机录音验收；Windows 完整 GUI 已编译；iOS 前台采集/独立 Opus 上行已接入源码，Swift PCM 队列与共享协议测试通过；macOS/iOS 整包及实际录音待验 |
| 多屏体验 | Windows 多显示器独立窗口、每连接订阅、补充采集、焦点输入隔离与独立缓存已接入；Linux/Windows 协议测试、完整构建及 Slint 回归通过 | 双机多屏、热插拔/安全桌面现场验收；高级虚拟显示拓扑和独立 Virtual Display Driver 待补齐 |
| 远程终端 | 桌面及 Android 独立窗口、libvterm 彩色/中文显示、ConPTY + PowerShell/CMD、管理员授权、五会话及 resize 已接入；桌面支持 60 秒恢复；Android 构建、Java/原生协议测试及此前桌面验证通过 | Windows 管理员真实启动待 UAC 确认；iOS 五会话/彩色终端源码及 Swift/共享协议测试已接通；Apple 整包、双机验收、自动提权 helper、Android 跨连接及 LAN 稳定身份恢复仍待补齐 |
| 电源管理 | 桌面会话独立授权、Windows lock/restart/shutdown、Android 控制入口、0–24 小时定时与取消、本机 WoL 和固定目标在线代理唤醒已接入；Linux 完整构建、Linux/Windows 模拟执行器测试及 Slint 回归通过 | iOS 电源入口、确认绑定及 Swift/共享协议测试已接通；Apple 整包、WoL 真实网络送达/目标上线、关机重启双机验收仍待完成 |
| 富格式剪贴板 | 桌面 PNG/HTML/RTF/文本多格式同步、版本协商、分块窗口、双向权限与防回传，以及文件夹按需复制已接入；Linux 桌面编译和 Linux/Windows 协议测试、Windows WIC 与 OLE 目录描述测试通过 | Windows 系统剪贴板隔离测试受系统权限限制；双机应用/Explorer 粘贴与 macOS 编译待验；大目录清单分块已接入，仍有资源上限 |
| 文件管理 | 桌面 mkdir/rename/trash、实时进度、暂停/恢复和限速已接入；Android 增加 Windows 远端目录浏览、单文件上传/下载、目录修改、逐文件进度/控制和终态 5 秒隐藏；Android 构建与共享手机/桌面协议、Java 状态测试通过 | iOS 文件浏览入口、移动文件夹整体导出、跨连接持久续传/校验、现场双机验收 |
| 端口映射 | 共享方本机指定 targetHost:port、异步 DNS/连接、回环监听及持久规则保存/载入/编辑/删除已接入；Linux 完整桌面编译、规则/双向传输/撤销/断线测试和 Slint 全套回归通过 | Android 与 iOS 控制入口已接入；iOS Swift 校验和共享 socket 协议测试通过，Apple 整包、手机实机及跨网验收仍待完成 |
| 协助与安全 | 已有可信设备/TOTP；新增敏感工具权限汇总、一键撤销、15/30/60 分钟到期撤权，Linux 完整构建及 Linux/Windows 状态机测试和 Slint 回归通过 | 限时邀请、服务端 view/control 权限、标注、PIN、自定义隐私图；双机权限到期验收 |
| QUIC | picoquic + picotls 已接入可靠数据通道并复用 ICE；双向 TLS 绑定 DTLS 身份，禁用 0-RTT，旧端回退 KCP；Windows/Linux 完整客户端及实际传输测试、Android APK 构建通过；这三个平台新构建默认启用 | 移动实机会话与跨网压力验收；不可靠输入仍为 SRTP，QUIC DATAGRAM 与媒体 A/B 后续推进 |

## 已有验证证据

- Linux 桌面 `gui`、`crossdesk` 编译通过（首轮剪贴板改动；后续改动需重新编译）。
- `clipboard_transfer_test`：metadata 不下载、两个目标仅粘贴端下载、3 MiB 中间进度、内容、重复粘贴缓存、空文件、取消、方向组合、终态 5 秒。
- Windows VS 原生 `windows_clipboard_offer_test` 与 `clipboard_file_offer.cpp` 编译通过；未改系统剪贴板，未替换运行客户端。
- Android Debug APK 编译和签名校验通过；未安装，未配置为交付环境。
- iOS 尚无 Apple 工具链编译或真机验证。

## 实施注意

- 保留 MiniRTC 原有 `minirtc.h`、`ice_transport.cpp/.h` 工作区修改和原有 deb 文件。
- 直连 pacer 的 burst interval 是突发债务窗口，不是每帧固定等待，不能据此声称省去 40 ms。
- P50 ≤ UU + 5 ms、P95 ≤ UU + 10 ms 是验收目标，当前没有现场数据证明达到。

- 2026-12-02 追加：文件管理协商 mutation_version=1，旧端按钮禁用；重命名使用操作系统原子不覆盖接口；回收站失败不降级为永久删除。Linux/Windows 协议测试覆盖 Unicode、分页、权限撤销和失败保留；Windows 原生回收站测试仅创建并回收专用临时文件。

- 2026-12-02 电源批次：可靠控制通道承载 CDPW1 协议，绑定授权连接的 session/epoch；本机显式授权前拒绝执行。请求去重、排队超过 5 秒丢弃；定时任务在断线或撤销授权时取消，不允许另一控制端覆盖/取消任务。Windows 拒绝 SYSTEM/Session 0，并恢复临时启用的关机权限；不强制结束应用。系统接受请求不代表关机已完成。
- Windows 服务与用户进程之间补齐电源帧和双向 clipboard_policy 转发，敏感操作仍由用户进程执行。
- Slint 回归已修正基线测试中陈旧的五分页/按钮坐标，并通过全套弹框回归。新增电源确认/权限拒绝/Esc 和文件操作弹框 Esc 测试，修复输入框持有焦点时 Esc 无法关闭弹框的问题。
- 本批最终 Linux 桌面完整构建、clipboard_transfer_test、video_latency_test、video_profiles_test、file_browser_mutation_test、tcp_forward_target_test、power_control_test、crossdesk_wire_test、Android run_native.py 通过。Windows 最终文件浏览协议和电源模拟测试通过；未操作真实电源、未替换运行客户端。

## 2026-12-02 麦克风与手柄追加

- 麦克风：`CDMC1` 控制协议与独立 `microphone_audio` 音频流，48 kHz 单声道 10 ms PCM 复用 Opus。只有明确选择的目标、且被控端打开 VB-CABLE 成功后才发送；不回退本机扬声器。断线、撤销授权、设备失败、录音无 PCM / 接收无音频超时均关闭设备。静音 PCM 不等于设备无数据。Windows 服务校验授权与 epoch 后转给用户进程。
- 麦克风补测：其他已授权控制端不能挤占音频队列；100 ms 以上旧 PCM 被丢弃；播放故障、发送故障、录音无数据与收音超时停止。停止回执不会清除本机故障原因，显式重试会清除旧错误。Linux 与 Windows 模拟测试通过，无真实录音。
- 麦克风批次完整 Slint 回归通过（包含设置开关、工具菜单、麦克风弹框）。先前一次设置开关像素断言失败未再复现，保留原断言和诊断截图入口，不以删除断言绕过。
- 手柄：`CDGP1` 控制协议协商与会话授权；独立不可靠 `gamepad` 流发送全量按键/摇杆/扳机状态，空闲也每 50 ms 保活。运行编号和序列号隔离旧包、重复包与乱序包，超过 100 ms 的排队输入丢弃；调度推进时发现 500 ms 无输入会释放虚拟设备，需显式重新开启。每台一次映射一个手柄，禁止同时作为手柄发送端和接收端，避免自身虚拟手柄回送。
- ViGEmClient 固定到上游 `b66d02d57e32cc8595369c53418b843e958649b4`，静态编译用户态客户端、嵌入 MIT 许可；不分发或自动安装 ViGEmBus 驱动。修复 X360 震动通知线程取消/退出时序，销毁前等待线程退出。Windows 原生 provider 编译与 64 轮模拟通知退出测试通过，不创建虚拟手柄、不操作游戏。
- 主窗口与桌面墙设置中的远程工具均同步当前连接、设备和授权状态。
- 使用方式与限制见 [远程麦克风和手柄](remote-peripherals.md)。整体 UU 对齐仍未完成，表中的其余缺口继续保留。

- 手柄最终回归：Linux 完整桌面构建通过；Linux/Windows 会话测试包含第二个已授权控制端争用、输入队列隔离；整套 Slint 弹框回归通过。Windows 原生 SDL/ViGEm provider 编译、64 轮通知线程退出模拟测试通过。未完成 Windows 完整 GUI 构建、驱动安装或实体手柄验收。

- 麦克风 Windows SDL 原生端点实现也已编译通过；仅编译，没有调用录音设备。

## 2026-12-02 终端与文件传输追加

- 终端实现和限制见 [远程管理员终端](remote-terminal.md)。新增 `CDTR1` 可靠流与 ConPTY/libvterm，管理员令牌检查、连接独立授权、五会话、尺寸同步、60 秒恢复。Linux 完整构建和 Slint 回归、协议模拟测试通过；Windows 原生编译与普通令牌拒绝通过。Windows 管理员运行测试待本机 UAC 确认。
- 文件浏览协议协商 `transfer_control_version=1` 后才启用暂停/恢复及限速。`CDFC1` 状态帧只更新现有传输，不创建文件；序号隔离旧状态，每 5 秒确认暂停会话存活，失联仍按 30 秒超时清理。旧端继续使用原 chunk/ACK 协议。
- 文件限速限制每次调度最多一个 64 KiB 数据块，长时间调度停顿不积累无限发送额度。暂停后已进入传输层的数据仍可能继续到达；恢复沿当前连接继续，尚不支持跨进程或断线持久续传。
- Linux/Windows 测试覆盖 90 秒暂停、恢复内容一致、限速预算、旧状态乱序、取消与断线清理、旧协议兼容；共享 Android/Harmony 文件核心回归通过。新增 Slint 文件控制测试通过。整套 Slint 首次复测在既有自启动像素断言间歇失败，独立与整套重试均通过；保留原断言与诊断截图入口，未删除断言绕过。

## 2026-12-02 端口规则与富格式剪贴板追加

- 端口规则最多保存 32 条配置；载入只填充编辑字段，显式启动才监听/共享。保存不保留连接 epoch 或敏感能力授权。规则解析拒绝越界端口、控制字符和重复项。`uu-tcp-presets-build.log`、`uu-tcp-presets-test.log`、`uu-tcp-presets-popup-test.log` 均通过。
- 富格式剪贴板使用独立可靠 `clipboard_rich` 通道，由 `clipboard_policy.rich_version=1` 协商。文本、HTML 片段、RTF、PNG 在同一修订中保留；旧端继续纯文本。文件仍走粘贴触发的原按需协议。
- 每包 16 KiB，最多 64 KiB 未确认窗口；单次剪贴板上限 16 MiB，文本 128 KiB，HTML/RTF 各 2 MiB，图片最多 16M 像素、单边 16384。10 秒无进展取消，断线/撤权停止，更新会替代旧修订；接收端不得覆盖组装期间的本地新复制或其他已应用更新。
- Windows 原生 CF_HTML UTF-8 字节偏移重建，CF_DIB/CF_DIBV5 截图通过 WIC 转 PNG，粘贴同时提供 PNG 与原生 DIB；Linux SDL 多 MIME，macOS NSPasteboard 多格式与 TIFF 截图转 PNG。HTML/RTF 只写剪贴板，不在 CrossDesk 渲染或执行。
- Linux/Windows 协议测试通过；Windows 原生后端编译及 WIC 像素、行方向、alpha、非法位图测试通过。Windows 私有 window station 创建返回错误 5，隔离系统剪贴板往返测试尚未运行成功；未改写用户当前剪贴板。macOS 尚无 Apple 工具链验证。

## 2026-12-03 WoL 与文件夹剪贴板追加

- WoL：工具菜单及桌面墙设置提供本机发送/在线代理两种模式，保存 MAC 与广播目标，不保存授权。代理端按连接明确授权固定目标；控制端不能通过请求改写 MAC/广播地址。目标变更递增授权版本，旧请求失效；每连接 3 秒限流、请求去重、5 秒队列过期、10 秒回应超时，断线或撤销即清理授权。
- 原生发送仅允许在线网卡所在子网的广播地址或全局广播地址，通过 UDP 9 发送三次 Magic Packet。界面只报告已发包，不将其视为目标已开机；未实际发送唤醒包。
- WoL Linux/Windows 模拟测试通过。Linux 完整桌面构建、Slint 全套回归通过，包含打开不发送、代理未授权拒绝、显式授权/撤权、待回执时禁用重复发送与 Esc 焦点路径。最终截图修正了按钮文字截断和布局空隙。
- 文件夹剪贴板通过 `clipboard_policy.file_tree_version=1` 协商，旧端保持单文件协议；复制只发布清单，目标文件读取/粘贴才取内容。目录、嵌套文件和空目录保留，重复粘贴使用缓存，未选中的另一目标不下载。
- 清单当前最多 512 项/60 KiB、路径最多 240 个 UTF-8 字节、深度最多 32。拒绝符号链接、非法/越界路径、Windows 保留名称、重复 ID、大小写别名和缺失父目录；接收先暂存文件，完成后在私有缓存内重建目录，使用原子不覆盖操作防止文件系统识别的其他别名覆盖。
- Windows 使用目录 FILEDESCRIPTORW 与懒加载子文件 IStream；Linux FUSE 仅发布根项目，查询层级/大小不下载；macOS 将根目录通过私有暂存目录与不覆盖重命名写入 Finder 目标。macOS 尚未编译验证。
- Linux/Windows `clipboard_transfer_test` 均通过（中文、空目录、同名不同层级、空文件、两目标按需、重复粘贴、恶意清单）；Windows `windows_clipboard_offer_test` 目录属性、相对路径与子文件索引通过；Linux `linux_clipboard_tree_test` 使用模拟挂载验证真实适配器，无 FUSE 挂载或系统剪贴板改写。
- 最终 Linux 构建/回归日志：`uu-wake-folder-verified-build.log`、`uu-folder-verified-test.log`、`uu-folder-native-test.log`、`uu-wake-folder-popup-test.log`，均位于 `/tmp/crossdesk-toolchain/`。Windows 整体构建在独立临时目录推进；MiniRTC 固定提交归档已恢复，Xmake 依赖仓库正在改用源码归档获取，尚无完整 GUI 构建结果。

## 2026-12-03 敏感工具权限与大目录清单追加

- 权限面板按当前授权连接汇总管理员终端、电源、WoL、麦克风、手柄与 TCP 共享，可立即撤销并暂停，也可设置 15/30/60 分钟到期撤权。解除暂停或续期不会自动开启任何能力，仍需在对应工具页逐项授权。
- 到期撤权先于工具后端的命令调度，覆盖刚到期时立即解除暂停/续期的边界；有期限连接断开时立即撤销，终端不能借 60 秒断线恢复延长期限。状态绑定完整连接 epoch，不持久保存，不等于键鼠只读权限或服务端协助邀请。
- Linux 完整桌面构建通过；Linux/Windows 权限状态机测试覆盖到期边界、重复调度、暂停/解除、连接隔离与断线清理。整套 Slint 回归通过，新增打开无动作、显式期限选择/撤权/解除、控制方向按钮禁用和 Esc 测试，小窗口使用滚动内容。
- 大目录在原 `file_tree_version=1` 之上增加 `file_manifest_version=1` 协商；旧端仍接收原 512 项/60 KiB 树清单。双方支持时上限为 16384 项/4 MiB 清单，每块 16 KiB、未确认窗口 64 KiB，10 秒无进展取消；路径长度、深度和不跟随符号链接等原有约束继续有效。
- 清单未完整组装并校验前不发布到原生剪贴板，也不传文件内容。复制更新、撤权、断线和取消会终止旧清单；迟到页不能恢复已取消任务。本地复制修订在开始接收清单时固定，避免分块接收期间的新复制被旧清单覆盖。
- Linux 目录协议测试通过，包含 900 个子目录、64 KiB 确认窗口暂停/恢复、两目标只粘贴端下载、空目录及内容一致、非法长度/偏移/JSON和取消后迟到页。Windows 本批大目录协议测试也已通过。
- WoL Windows 原生发送后端已编译通过；本轮仍未实际发送 Magic Packet。
- Windows 完整构建修复 WebSocket++ 纯头文件依赖的旧 CMake 4 不兼容安装路径，保留 C++20/TLS 补丁及编译检查。整体构建仍在准备依赖，不以原生小测试替代 Windows 完整 GUI 验证。
- 日志：`/tmp/crossdesk-toolchain/uu-access-manifest-build.log`、`uu-tool-access-test.log`、`uu-manifest-test.log`、`uu-access-manifest-popup-full.log`。

## 2026-12-04 接收任务与 NVENC 追加

- 文件浏览窗口同时显示发送和接收任务；接收操作通过本地任务 ID 找到该连接的原始文件 ID，不会操作另一连接的同号文件。只有协商流控且仍在传输的普通任务才启用暂停/恢复和限速；剪贴板、旧端和终态任务不启用流控。接收能力在任务快照时读取，支持传输开始后才完成的能力协商。
- 接收控制回执标记为“传输设置已更新”，不再误报“已加入传输队列”，也不因限速变更刷新目录。状态和实时进度以远端发送器回传为准；发送通知的终态 5 秒关闭和仅隐藏行为保持原规则。
- Linux 完整桌面构建、文件协议测试、收发暂停/恢复/限速控件测试通过；Windows MSVC 原生文件协议回归通过。整套 Slint 回归第一次复现此前自启动页像素断言失败，复测通过；未删除断言，仍保留截图入口，这个间歇问题尚未定位。
- 游戏模式 NVENC 使用 `ceil(bitrate/fps)` 比特的一帧 VBV 和零重排提示，初始化及运行中改码率均更新；其他模式保留驱动默认 VBV 和 preset 原有提示。它是编码器码率预算，不是延迟测量值。
- 最终源码在 Windows NVIDIA GPU 上通过合成 NV12→H.265 测试：1080p、60/144 FPS、办公/游戏模式各 64 帧，15→10 Mbps 运行中重配通过。编码提交到取出码流 P50 为 1.99–2.10 ms、P95 为 2.33–2.59 ms；未显示稳定的编码耗时下降，图样易压缩，不能代表真实游戏或双机端到端延迟。实际 NVENC 编码源文件 `/DUSE_CUDA=1` 原生编译也已通过。
- Windows Xmake 明确指定 MSVC 14.44 后，WebSocket++ 的 C++17/C++20 检查及 Jom 安装通过；依赖获取使用对应归档并核验 recipe SHA-256。完整 Windows GUI 仍在构建中，不以原生测试代替整包验证。
- Linux 日志：`uu-receive-ui-build.log`、`uu-receive-protocol-test.log`、`uu-receive-focused-test.log`、`uu-receive-popup-repeat.log`；Windows 临时目录 `CrossDesk-UU-Build-20261202/native-tests/` 下有 `file-browser-receive-test.log`、`nvenc-synthetic-final-test.log`、`nvenc-production-build.log`。

## 2026-12-04 单会话码率上限追加

- 桌面视频设置增加 0–100 Mbps 输入；0 为自动，其他值是视频上限，仍会随网络下降。游戏、办公、平衡模式独立保存。旧配置默认自动；对端不支持现有带宽协商时隐藏该入口。没有宣称支持 UU 的 500 Mbps 档位。
- 复用已存在的预览订阅协议，普通会话也能使用。桌面墙总预算和用户上限取较小值，并归还未用额度；暂停状态不会被恢复。该预算覆盖视频及修复流量，不限制音频和文件。
- Linux 完整构建、配置迁移/非法值/预算合并测试和新增 Slint 控件测试通过；Windows 原生策略测试通过。整套 Slint 回归通过；补齐了此前遗漏的游戏/办公文案资源。
- 日志：`uu-bitrate-final-build.log`、`uu-bitrate-policy-test.log`、`uu-bitrate-full-test.log`；Windows 为 `video-profiles-build.log`。仍需双机现场验证。

## 2026-12-04 移动码率追加

- Android/iOS 画面设置接入已协商的单会话视频码率上限（0 自动，1–100 Mbps）；复用桌面预览订阅协议，保留交互模式、高帧率、静音和游戏/办公/平衡配置。旧端隐藏入口，继续走原视频设置协议。
- 回执按请求 ID 关联当时的完整设置；未知请求和错误协议回执不能确认调整，迟到成功可作为后续失败的回退值，最多保留 64 个近期请求。iOS 旧配置迁移默认自动码率。
- Android 完整 Debug 构建及 APK 签名验证通过；Java 生产状态机的 4 个 JUnit 测试在主机 JVM 通过（仅本地化函数替身，JSON 使用真实实现）；新增原生报文与桌面解析器往返、码率边界、非法回执测试通过。未安装到手机。
- iOS 已补源码和 9 项 Swift 状态/配置测试，但当前没有 Apple Swift 工具链，测试全部明确跳过，未称编译通过。
- 日志：`/tmp/crossdesk-toolchain/uu-mobile-bitrate-final-build.log`、`uu-mobile-bitrate-jvm.log`、`uu-mobile-bitrate-native.log`。

## 2026-12-04 DXGI 采集调度追加

- 静止桌面在帧率限速允许后，使用 1–33 ms 的有限 DXGI 等待；无画面更新的超时不再额外消耗一个采集周期。有待完成 CPU copy 时保留非阻塞获取与双槽重试。
- CPU copy 每次入队即尝试非阻塞读取，减少人为等待第二槽位的一帧滞留；GPU 忙时不阻塞映射。此项尚无真实输入到画面延迟改善数值。
- 当前 DXGI 源码与新增原生测试通过 Windows MSVC 编译。测试明确要求 `--capture-desktop`，创建不抢焦点的临时色块窗口，不保存或发送桌面画面，验证采集/暂停/恢复/帧率切换/停止。
- 修改前后的源码在当前测试机均未收到桌面帧。后续通过 `OpenInputDesktop` 确认输入桌面为 `Default`；不能仅凭同一 Session 2 存在 LogonUI/LockApp 就判定锁屏。临时诊断构建确认 `AcquireNextFrame` 持续返回 `DXGI_ERROR_WAIT_TIMEOUT`，尚未进入转换/编码。屏幕点亮及会话状态仍待核验，不能将此结果记为采集测试通过，也不能归因于本次改动。
- 日志位于 Windows 临时构建目录 `CrossDesk-UU-Build-20261202/native-tests/`：`dxgi-final-build.log`、`dxgi-final-test.log`、`dxgi-baseline-build.log`、`dxgi-baseline-test.log`。

## 2026-12-04 Android 麦克风追加

- Android 复用桌面的 `CDMC1` 授权状态机与独立 `microphone_audio` Opus 流；新增录音权限和控制菜单入口。默认关闭，仅用户手动开启、远端授权且虚拟端点成功打开后发送；不向其他会话广播。
- 使用系统当前录音端点、48 kHz 单声道 S16，10 ms 分块，队列最多 80 ms，超过 100 ms 的块丢弃。后台、画中画、断线、撤权、设备/发送失败或超时停止；返回前台不自动恢复。录音线程与 RTC 调度分离，停止后清空缓存。
- Android Debug APK 构建与签名验证通过；新增 Java 队列/授权状态的 2 项测试和共享原生麦克风协议测试通过。协议测试使用模拟设备；未安装 APK、未录取实际声音，也未完成手机到 VB-CABLE 的双机验收。
- 日志：`/tmp/crossdesk-toolchain/uu-android-microphone-build.log`、`uu-mobile-mic-jvm.log`、`uu-mobile-mic-protocol-test.log`。

## 2026-12-04 NVDEC 即时输出验证追加

- Windows 合成 H.265 测试在启用 CUDA 时增加实际 `NvDecoder` 往返，采用生产路径相同的低延迟解析设置和 `CUVID_PKT_ENDOFPICTURE`。检查每个访问单元提交即输出一帧、NV12 尺寸和采集/接收时间戳对应，释放后复用原生帧。
- RTX 3060 Laptop 上 1080p、60/144 FPS、游戏/办公四组各 64 帧通过，未发现额外一帧解析缓存；15→10 Mbps 重配也通过。NVDEC 耗时 P50 1.40–1.53 ms、P95 1.70–2.18 ms。这是合成编解码测试，不包含网络、桌面采集、显示器呈现或输入，不等于端到端延迟。
- 同时执行依赖构建，不能将本轮 NVENC 耗时与之前合成测试直接作性能比较。日志：Windows 临时目录 `native-tests/nvcodec-roundtrip-build.log`、`nvcodec-roundtrip-test.log`、`nvcodec-roundtrip-test.err`。

## 2026-12-04 Android 电源和端口工具追加

- Android 电源面板复用桌面 `CDPW1`，提供锁定/重启/关机、0–1440 分钟计划及取消。只允许已加密且就绪的当前控制连接；执行前确认设备和延迟，确认绑定连接 epoch，排队超过 5 秒丢弃。后台/PiP/断线关闭未确认弹框，已确认计划按桌面协议在断线/撤权时取消。手机不会执行本机电源操作。
- 电源 Java 状态的 3 项 JVM 测试、共享 C++ 模拟执行器测试、完整 Debug 和 AndroidTest APK 构建通过；没有操作实际电源，没有安装 APK。
- Android TCP 控制入口复用桌面 `CDPF1` 转发，手机仅监听 `127.0.0.1`，目标 IP/域名和服务端口由电脑本机授权共享。支持多个本机端口、活动连接数、停止以及按服务器/远端设备保存和载入最多 32 条规则；保存不持久化连接、权限或活动 socket，载入和重连不自动启动。
- Android 转发复用现有会话后台保活，切到其他 App 可使用已启动的监听；关闭会话释放所有 socket。JNI 处理串行执行，旧 epoch 和超过 5 秒的排队操作拒绝。Android 不提供反向共享本机服务。
- TCP 配置/边界/状态的 3 项 JVM 测试通过，真实回环 socket 的共享目标、双向内容、旧会话隔离、撤权和断线测试通过；完整 Debug 和 AndroidTest APK 构建通过。手机实机使用其他 App 连接和跨网验收仍待完成。
- Android QUIC 默认开启和显式关闭都构建通过。修复切换配置时生成目录残留上次依赖说明的问题；关闭包无 QUIC 原生标识、目录项或遗留许可资产，默认包包含实际链接的五份依赖许可证，APK 签名及 16 KiB ELF/ZIP 对齐通过。
- Windows 全 GUI 构建已覆盖此前麦克风、手柄、WoL、终端等代码；此前记录中的“Windows 完整 GUI 待编译”现已由本次构建结果补齐，不代表这些功能已完成实机验收。产物 SHA256：`5a31d87b672b6cbceab4efeda1f78dc4b561a4ba6de5774cc3b326c918d4f236`。
- 日志：`/tmp/crossdesk-toolchain/uu-android-power-quic-default.log`、`uu-android-quic-disabled-assets.log`、`uu-android-power-jvm.log`、`uu-android-power-protocol-test.log`、`uu-android-tcp-build.log`、`uu-mobile-tcp-jvm.log`、`uu-mobile-tcp-protocol-test.log`。Android 最终整包归档在后续工具批次完成后更新。

## 2026-12-04 解码唤醒与媒体统计追加

- 继续前一批已经落地的 H.265 接收优化：解码器释放容量后主动唤醒待解码完整帧，保留 5 ms 轮询作为兜底，处理检查容量与收到通知的并发边界。原有帧间依赖、关键帧恢复和超时规则保持。
- 模拟接收测试覆盖 HEVC 帧准入、唤醒竞态、修复和重复帧隔离；容量释放到交付的合成 P50 为轮询 4.007 ms、通知 0.013 ms。它只衡量该调度环节，不是用户的双机延迟，也不能相加推算 UU 对比结果。
- 修复视频/音频接收带宽在 channel 与 RTP 层重复累计，以及将本地 FEC 恢复字节算作网络接收的问题；统计测试覆盖线上包、重复包、填充与本地恢复，视频 5616 字节、音频 132 字节均与输入一致。Linux 桌面与 Android 构建通过。
- 前一批日志：`/tmp/crossdesk-toolchain/uu-decode-wakeup-final-test.log`、`uu-decode-desktop-build.log`、`uu-android-decode-wakeup-build.log`、`uu-media-statistics-test.log`、`uu-media-statistics-desktop-build.log`。

## 2026-12-04 Android 实体手柄与终端追加

- Android 实体手柄复用 `CDGP1` 和独立不可靠输入通道，显式选择设备后发送完整状态；按键、双摇杆、模拟/数字扳机与帽开关互不覆盖，死区和异常轴值归一化，震动仅作用于所选实体设备。
- 控制菜单和失焦会清零输入，屏蔽之后到达的震动反馈。后台/PiP、停止和会话结束作废已排队的开启请求；恢复前台不能自动开启。未选中/未开启的手柄不走远端键盘方向键兜底。
- 五项 Java 状态测试、共享手柄协议模拟测试、完整 Debug / AndroidTest APK 构建、签名与 16 KiB ZIP 对齐检查通过。未连接实体手柄或安装手机验收。日志：`uu-android-gamepad-boundaries-jvm.log`、`uu-android-gamepad-boundaries-build.log`、`uu-android-gamepad-protocol-test.log`。
- Android 终端复用 `CDTR1`、独立可靠流、桌面 `DesktopTerminal` 和 libvterm，不提供本机进程启动器。支持五个 PowerShell/CMD 会话、中文/颜色/光标显示、尺寸调整、Ctrl+C/方向键、手动发送文本/回车、历史选择复制和结束标签；关闭窗口保留远程终端。
- 终端输入绑定当前标签、窗口生命周期和连接 epoch，超过 5 秒的排队请求拒绝；输入按 UTF-8 字节限制为 8000，拒绝 NUL。后台关闭输入界面，旧输入不恢复。历史最多展示尾部 1 MiB，原生滚动历史仍为 2000 行，不写本地文件。
- Android 新增四项 Java 状态测试与原生适配器到模拟 PTY 的授权/输入/五会话/尺寸/撤权测试通过；完整 Debug / AndroidTest APK 首轮构建通过。API 兼容检查和最终构建结果在下文追加；尚未安装 APK、未执行真实管理员命令。
- 最终验证：9 项 Java 测试通过（手柄 5、终端 4）；包含 Android 桥接场景的完整终端协议回归通过；Linux 完整桌面构建通过。Android Debug / AndroidTest APK 与 `lintDebug` 通过，Lint 为 0 错误、119 警告；修复了原有无障碍服务说明缺翻译导致的唯一错误，未屏蔽检查。
- 最终 APK 签名、16 KiB ZIP / ELF PT_LOAD 对齐、ARM64 JNI 终端/手柄入口及实际 QUIC/libvterm 许可证核验通过。归档：`/home/flase/crossdesk/artifacts/uu-alignment-20261204/`，含 Debug APK、测试 APK、SHA256SUMS 和构建/测试/Lint 日志。Debug APK SHA-256：`7848ed2f2952327aae8dc6a2b92d786ab874363eb4bc78dc3070a7b4d01a88f8`。
- 没有部署、安装 APK、修改正在运行的 Windows 客户端或提交 Git。多屏独立窗口、HDR/10-bit/4:4:4、剩余 iOS 工具、跨连接文件续传及协助邀请等仍按矩阵保留为未完成；不能把本轮工具接入说成全量 UU 对齐或实测延迟达标。

## 2026-12-04 多屏窗口与键盘即时调度追加

- Windows 控制会话可将各个显示器打开为独立窗口，窗口保留自己的显示器、尺寸、帧缓冲和呈现器。主窗口切屏不把独立窗口重新指向其他显示器；连接订阅只向该控制端发送指定屏幕，旧端保持单屏协议。
- 补充 DXGI 采集按连接订阅建立、回收并限额调度，主采集屏切换时清除旧调度状态。安全桌面暂停独立采集并转发可用的安全画面；显示器不存在、订阅未确认或失败时禁止输入，避免点到其他屏幕。
- 键盘 hook 在空队列出现输入时请求 UI 唤醒，合并重复通知；发送前重新同步焦点，所有入口均检查订阅状态，失焦、关闭和切屏清理旧输入。溢出使用完整按键状态恢复。
- Linux 完整构建、键盘并发/顺序/焦点/溢出测试、多屏协议/隔离/资源限额测试通过。Windows 临时目录 `multidisplay-result.txt` 为 PASS，完整客户端及键盘、多屏、wire、终端测试通过；完整构建耗时 208.609 秒。Slint 全套回归复测通过，保留原自启动页间歇问题说明。
- Linux 日志：`/tmp/crossdesk-toolchain/uu-multidisplay-keyboard-build.log`、`uu-multidisplay-final-build.log`、`uu-multidisplay-popup-retry.log`。尚无真实双机多屏、热插拔与输入延迟对照结论。

## 2026-12-04 H.265 SDR 4:4:4 追加

- 两端能力协商后提供 4:2:0/4:4:4 选项，按游戏/办公/平衡模式保存；旧端不发送颜色扩展，回执必须确认本次颜色选择。服务端在编码队列准备全部活动视频流的新编码器，失败保留旧设置。
- Windows DXGI 保留 BGRA，支持共享纹理、CPU 光标/旋转回退和 BGRA 缩放，NVENC 使用 HEVC FREXT/chroma=3。暂时来自锁屏/UAC 的 NV12 输入转换后维持可操作性，但不能恢复采集端已经损失的色度。
- NVDEC 的 YUV444 输出转换为持有引用的 BGRA，OpenGL 和 Slint CPU 呈现保留全色彩。当前 4:4:4 解码含 GPU 到 CPU 拷贝及颜色转换，不是全程零拷贝；不能据此承诺相对 UU 的延迟改善。
- Windows 生产类测试使用 640×360 合成图、48 帧，覆盖 DXGI 共享 BGRA、CPU 输入、320×180 GPU 缩放、实时码率、像素细节、时间戳、4:2:0→4:4:4→4:2:0 和跨解码器销毁保留旧帧。均通过。最初的 160×90 测试低于 GPU 查询返回的 144×144 最小编码尺寸，已补最小尺寸检查；未将该失败隐藏成缩放成功。
- Linux 离屏真实 OpenGL 测试验证单像素红蓝条纹、方向、通道顺序以及反复 RGB/NV12 纹理切换；ABI 大小/偏移、帧所有权/缩放、协议、配置、多屏、键盘和整套 Slint 回归通过。修复色彩文案漏入桌面资源清单的问题。
- Windows 完整客户端构建通过，`full-chroma-result.txt=PASS`，构建耗时 259.563 秒，EXE SHA256 为 `ae0a0f266e3ad7fdbfe8c29b63aeb6f45c8495697e5447ffedec2f0722747d83`。Linux 完整客户端、Android Debug 构建和 APK 签名检查通过。源码同步逐文件 SHA256 核验通过；未安装、部署或提交。
- Linux 日志：`uu-full-chroma-gl-test.log`、`uu-full-chroma-regression-build.log`、`uu-full-chroma-regression-test.log`、`uu-full-chroma-android-build.log`，均在 `/tmp/crossdesk-toolchain/`。Windows 日志位于临时构建目录 `full-chroma-build.log`。这些测试未包含用户现场网络和显示器呈现，仍不能宣称达到 UU 的 5–15 ms。

## 2026-12-04 HDR 进行中

- 已新增绝对亮度 PQ/Rec.709↔Rec.2020 转换、scRGB→P010、BT.2390 风格 SDR 回退、引用计数 P010 原生帧和任意比例 16-bit 缩放。P010 保留 10 个有效位，原生帧布局大小及旧字段偏移不变。
- Linux 参考亮度、色域、有限范围、行跨度、10-bit 样本、所有权/缩放、时间戳和单调 SDR 回退测试通过：`uu-hdr-color-test.log`、`uu-hdr-frame-test.log`。
- NVENC Main10/PQ 与 NVDEC P010 已进入生产代码，正在 Windows 合成硬件往返验证。尚未连接 HDR 桌面采集、会话协商和 HDR 原生显示，不在产品界面开放 HDR，也不将这一批基础代码记为完整 HDR 功能。
- Windows 生产 Main10 往返已通过：32 帧覆盖 640×360→320×180、15→10 Mbps、十位样本、时间戳、SDR→HDR→SDR、跨解码器销毁保留帧。SDR 4:4:4 的 48 帧硬件测试同步回归通过，`hdr-video-result.txt=PASS`。此时 Linux 完整客户端构建通过（`uu-hdr-codec-desktop-build.log`）。
- 新增 Windows GPU scRGB→P010 和 P010→scRGB FP16 转换模块；FP16/FP32 合成纹理、逐像素 PQ/色域/色度参考、分辨率切换及保留帧测试通过，`hdr-capture-result.txt=PASS`。输出保留高于 1.0 的 scRGB 高光和广色域数值，未压入 8-bit；当前输入/输出仍有 CPU readback/upload，尚非零拷贝。
- 上述 HDR 转换模块目前由硬件测试调用；正式桌面采集、窗口 HDR 交换链、协商和用户入口仍未接完。没有改变测试机 HDR 系统设置，没有把离屏浮点纹理测试称为 HDR 显示器验收。


## 2026-12-04 HDR 会话接入与本地验证追加

- 用户明确禁止再通过 LabMcp 到 Windows 终端执行。此约束之后只修改当前 Linux 工作区、进行本地构建/测试和交叉编译；没有查询先前启动的 Windows surface runner。其最终结果未知，不能记为通过。也没有提交 Git 或部署客户端。
- 此约束之前 HDR/Slint 合成器已用合成纹理验证 SDR UI 白色、半透明 UI、HDR 高光、上下方向及黑边。后续新增 `D3D11HdrSurface` 在现有 HWND 上建立 FP16/scRGB DirectComposition 层，并接入 Slint 渲染回调；保留原窗口输入，检测显示器 HDR 状态与 SDR white level，失败隐藏合成层并回退。呈现统计只计已提交帧，不等同于显示器扫描输出。
- HDR 独立能力协商、严格布尔字段、回执匹配、游戏/办公/平衡模式保存和界面选择已接通。MiniRTC 新增组合颜色设置接口，旧接口保持；HDR 使用 HEVC Main10 BT.2020/PQ，不能同时选择 SDR 4:4:4。设置失败保留旧编码器，扩展能力和回执不持久化到配置。
- 共享采集新增并发预留与回滚，创建编码器期间不持颜色锁。若另一控制端正在使用不兼容的 HDR/4:4:4 模式，拒绝新切换并保留原模式；断线作废预留，旧连接回执不能覆盖重连状态。当前尚不是多个颜色模式的独立采集，跨连接 HDR 与 4:4:4 同时满质量仍需继续补齐。
- Windows DXGI 接入 `DuplicateOutput1` 的 FP16 采集，GPU 转 P010 时支持旋转屏幕及光标；定期检测系统 HDR 开关变化并重建采集。SDR 屏幕、锁屏/UAC 和后端恢复的 NV12/BGRA 画面按实际 SDR 亮度转换进 PQ 流，不重解释内存、不虚构 HDR 高光。HDR 原生缩放失败时禁止先降为 NV12 再冒充十位源。
- OpenGL 的 HDR→SDR 显示回退改为上传 R16/RG16 后在 GPU 上做 PQ/色域/色调映射，支持十位数据、非紧密行跨度和无新网络帧的 HDR↔SDR 切屏。未支持该格式的 GL 上下文仍保留 CPU 兼容路径。HDR 缩小直接使用硬件双线性采样，避免进入已有八位 Lanczos 中间纹理；尚非完整 GPU 零拷贝编解码链路。
- Linux 完整客户端构建、HDR/SDR 数学与像素参考、4:4:4/HDR 协议和配置、并发颜色冲突/失败回滚/重连隔离、wire、video_profiles、真实离屏 OpenGL 与 Slint 全套回归通过。GL 测试同时断言 HDR 显示/缩放没有调用全分辨率 CPU tone-map；灰阶及彩色参考像素误差不超过两个八位码值，覆盖三种 P010 行跨度和 P010→NV12 格式切换。Android Debug 构建与签名检查通过。
- Linux 的 Windows 交叉编译通过：HDR 视频转换、UI 合成器、DirectComposition surface、HDR 采集转换器、Windows 采集管理器及 Slint presenter。DXGI 采集主文件因现有交叉工具链缺 `wrl/implements.h` 未完成编译；不能把其他对象通过视为完整 Windows 客户端通过。新旋转/光标 shader、实际 HDR 显示器、系统 HDR 开关及双机 Main10 会话仍待硬件验收，未改变任何 Windows 设备的显示设置。
- 日志在 `/tmp/crossdesk-toolchain/`：`uu-hdr-regression-build.log`、`uu-hdr-desktop-final-build.log`、`uu-hdr-popup-regression.log`、`uu-hdr-gl-reference-test.log`、`uu-hdr-session-android-build.log`、`uu-hdr-windows-syntax.log`、`uu-hdr-presenter-windows-syntax.log`。HDR 页面截图为 `uu-hdr-ui.png`。未取得现场 UU 延迟对照数据，不宣称达到 5–15 ms。


## 2026-12-04 iOS 会话工具与本地验证追加

- 持续遵守不通过 LabMCP 访问 Windows 终端的限制；本批只在当前 Linux 工作区操作，没有提交、部署、启动远端程序或执行真实电源操作。
- iOS 电源面板复用 `CDPW1`，包含锁定/重启/关机、0–1440 分钟计划和取消。确认展示目标设备及延迟，绑定当前连接 epoch；旧连接确认、过期队列操作及后台操作拒绝。取消/断线/撤权继续使用桌面授权协议。
- iOS 端口映射复用 `CDPF1`，仅监听 `127.0.0.1`，最多 32 条规则；远端本机决定目标主机/服务，手机不能替换目标。规则按服务器和远端设备隔离保存，载入只填入表单。后台关闭 socket，返回不自动启动；活动转发采用 5 ms 调度，避免沿用电源的 200 ms 轮询。
- iOS 终端复用 `CDTR1` 和 libvterm，包含 PowerShell/CMD 五会话、颜色/中文/光标、尺寸调整、快捷键、发送文本/回车、历史选择复制和关闭标签。输入受当前连接、窗口、标签、前台及 5 秒队列时限共同约束，UTF-8 上限 8000 字节，拒绝 NUL。关闭窗口保留本次连接的终端，退出连接关闭标签；同一控制对象短暂断线可显式恢复，尚未加入跨重建对象持久恢复。
- 将 Android 终端适配器提取到共享头，保留 Android 兼容入口，复测 Android Debug APK 构建与签名通过。iOS 将电源、TCP、终端、麦克风、手柄公共运行时编入原生归档；新增 libvterm 许可，Xcode 采用 C++20，并从 Xmake 已解析的包导出 JSON 头文件，避免依赖机器私有包含路径。
- iOS 麦克风接入 `CDMC1` 与独立 `microphone_audio` Opus 上行，系统录音权限只在手动开启时请求；远端已授权及提供 VB-CABLE 后才能启动。48 kHz 单声道 S16、10 ms 分块、80 ms 队列，超过 100 ms 的块及旧采集回调丢弃。后台/PiP/断线/撤权/录音中断停止；返回不自动恢复。播放与录音协调同一个 AVAudioSession；移动端不提供虚拟麦克风接收端。
- iOS 实体手柄接入 `CDGP1` 和独立不可靠输入流，明确选择已连接的 GameController 设备，映射按键、双摇杆、扳机与死区。控制栏/终端/系统失焦清零输入；后台/PiP/断线停止，返回需手动启用。震动只交给选中控制器的 CoreHaptics；不支持震动的设备保留输入功能，沿用被控端 500 ms 失联释放。
- 本机临时安装 Swift 6.0.3 Linux 工具链，实际执行五个生产 Swift 工具状态/输入测试和九个视频设置测试，均通过；JSON 头文件导出回归通过。电源模拟执行器、真实回环 TCP、模拟 PTY 终端、模拟麦克风和手柄五组共享 C++ 回归通过。Apple 专用 Swift 文件仅通过语法解析，尚无 Apple SDK 的类型检查、Objective-C++ 编译、整包或真机验收；不能将 Linux Swift 测试称为 iOS 应用编译通过。
- 日志：`/tmp/crossdesk-toolchain/uu-ios-tools-swift-test.log`、`uu-ios-video-swift-test.log`、`uu-ios-headers-test.log`、`uu-ios-ui-parse.log`、`uu-ios-tools-power-native-test.log`、`uu-ios-tools-tcp-native-test.log`、`uu-ios-terminal-native-test.log`、`uu-ios-microphone-native-test.log`、`uu-ios-gamepad-native-test.log` 和 `uu-ios-shared-terminal-android-build.log`。仍没有用户现场 UU H.265 的端到端对照数据。

- 本批收尾：Linux 完整客户端构建通过；包含最新隐私文本的 Android Debug APK 构建与签名复核通过。Xcode 工程确认 12 个工具源码各注册一次，全部 91 个工具文案键和占位符、麦克风权限说明及 libvterm 许可核验通过。日志和 Android 回归包归档于 `/home/flase/crossdesk/artifacts/uu-alignment-20261204/ios-tools/`；APK SHA-256 为 `50ba45b2377e66713c8f18d4c417db690f5ed9a132188fc22e6278f97f1be62c`，未安装。

## 2026-12-06 Android 远控布局与光标

- 以 `网易UU分析/uuyc_4.50.0.apk` 的资源表、布局 XML 和 12 月 5 日采集的 Android 4.49.0 `ScreenActivity` 截图对齐。已解析 251 个布局；工具卡采用 APK 的 `#E6626269`、选中态 `#3A7BFC`，操作区使用 48 dp 模式选择行、8 dp 卡片圆角和 12 dp 分组间距。横屏侧栏、竖屏底栏保持操作、键盘、显示桌面、展示所有窗口的顺序。没有加入商城、会员购买或充值入口。
- 远控内的显示、画质、网络、麦克风、文件、剪贴板、电源、端口转发和终端的弹窗统一为远控深色主题。账号页及设备弹窗保留浅色场景，共用强调色与弹窗样式。软件键盘和快捷键编辑器不再随系统浅色设置突然变白。
- 按键映射入口复用现有 GamePadView 的真实启用、方案切换和编辑功能；新增三档工具栏自动隐藏与麦克风快捷入口偏好，不显示没有实现的购买入口。
- 修复 Android 丢弃 `mouse` 流光标状态的问题：验证连接后只允许光标消息进入专用回调。处理序号回绕、旧包、shape-only 更新、远端显隐与已嵌入视频的光标，避免固定箭头叠在游戏光标上。旧端仍使用语义形状回退。
- 光标协议新增可选位图扩展。Windows 从实际 HCURSOR 采样图像和热点，Linux 从 XFixes 采样。包含直通 alpha、热点和源屏幕尺寸，Android 随视频缩放绘制，输入坐标保持不变。位图只在变化或心跳恢复时附送，位置更新只携带引用。尺寸上限 256×256、编码上限 48 KB，异常/过量数据拒绝，不进入无界分配。
- 位图扩展需要被控端同步升级。旧被控端可直接使用此次 Android 的标准形状和显隐修复；普通 Windows 桌面采样已增加位图，安全桌面继续使用原来的语义状态路径。单色 XOR 反色像素使用白色轮廓近似，不宣称支持任意背景的逐像素反相。
- Android APK、AndroidTest APK、Lint 与 Linux 桌面构建通过。Windows 光标采样代码通过 x86_64 Windows 目标编译，但未完成 Windows 整包及用户实际游戏验收。真实隔离 LAN 会话已观察到文本、手形、自定义彩色光标及远端隐藏状态。

- 本批最终验收：20 项 Android 仪器测试通过，含游戏模式下位图绘制、颜色与热点坐标、隐藏状态、旧包与序号回绕；真实 LAN 验证了按键映射启用时的彩色光标和隐藏切换、工具栏自动隐藏后恢复、退出连接。APK 归档在 `../artifacts/mobile-ui-20261206/`，附截图、校验值和被控端源码补丁。Windows 自定义位图仍需要将补丁编入并安装新版被控端，本轮未发布 Windows 安装程序。
