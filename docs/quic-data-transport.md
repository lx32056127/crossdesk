# QUIC 可靠数据通道

Windows、Linux、Android 新构建默认启用 `MINIRTC_ENABLE_QUIC`；
需要关闭时使用 `xmake f --MINIRTC_ENABLE_QUIC=n`。
尚无工具链验证的 Apple、Harmony 平台暂不默认启用。旧版保存的 Xmake 配置可能继续关闭该选项，可显式设置 `--MINIRTC_ENABLE_QUIC=y`。

双方在 SDP 中唯一声明 `a=x-minirtc-quic-data:1`，且使用 UDP ICE 和 SRTP 时协商 QUIC。缺失、重复或未知版本的声明使用原 KCP 协议；协商结果在当前 ICE 会话内固定，QUIC 认证失败或连接失败会结束会话，不在传输过程中切换协议。旧版客户端无需更新。

QUIC 包以四字节 `CDQ1` 标识复用 libnice 已选定的 ICE 路径，不另开监听端口。媒体和实时不可靠输入继续使用现有 RTP/SRTP。每个可靠发送通道使用独立单向 QUIC 流，流首先包含网络序 32 位 SSRC，后续每条消息包含网络序 32 位长度和内容；只允许接收 SDP 已注册为可靠数据的 SSRC。

连接先完成现有 DTLS 指纹验证，再以相同证书和私钥建立双向 TLS 1.3。QUIC 对端证书必须与已验证的 DTLS 证书完全相同，同时保留 OpenSSL 的证书与 CertificateVerify 签名验证。私钥只在内存传入并清除临时 DER；不使用票据缓存、恢复或 0-RTT。连接就绪通知等待 QUIC 双向认证完成。

单消息最多 1 MiB、最多 128 个流；ICE 待发送队列和 QUIC 应用队列各最多 4 MiB。接收组装总量最多 4 MiB。QUIC 自身使用流控和拥塞控制，传输参数初始连接窗口 4 MiB、流窗口略大于 1 MiB。单次调度最多输出 32 包，每包含前缀最多 1204 字节。使用下一次 QUIC 唤醒时间调度，空闲连接不每毫秒轮询；握手超时 10 秒，空闲超时 30 秒，保活 10 秒。

上游 picoquic 的 TLS 初始化与公共 PRNG 使用全局状态，目前在封装层串行化库调用。各连接仍保留独立状态，发送回调只排队，避免在收包回调里重入 TLS。后续多会话压力验收需要覆盖这一点。

依赖版本与 SHA-256 固定在 MiniRTC 的 `thirdparty/picoquic/xmake.lua`。本地补丁补齐上游已声明但缺少实现的内存 DER 私钥接口，不修改握手算法。

数据带宽包含 QUIC 在线路上实际收发的字节（含握手、确认、重传和封装）；
RTP 包数及丢包率仍只统计 RTP，不将 QUIC 包伪装为 RTP。
带宽计算使用 64 位中间值并原子读取/清零，修复原有约 4.3 Mbps 以上的乘法溢出和统计窗口切换时漏计。

验证入口：

```sh
xmake f --MINIRTC_ENABLE_QUIC=y
xmake build quic_data_transport_test
xmake run quic_data_transport_test
xmake build quic_ice_test
xmake run quic_ice_test --local-address <本机网卡地址>
xmake build quic_peer_test
xmake run quic_peer_test --local-address <本机网卡地址>
xmake build io_statistics_test
xmake run io_statistics_test
```

第一项使用真实 TLS 和内存网络模拟，覆盖双向消息、丢包、乱序、重复、篡改、错误证书、正确证书但错误签名私钥、队列上限、超时以及能力协商。第二项在同机两个真实 ICE/DTLS 端点间传输，覆盖并发双向数据、停发和无 QUIC 声明的旧协议路径。

第三项通过公共 MiniRTC API 测试 trickle 信令、通道登记、接收回调内立即回复、双向文件数据、实际带宽统计、SRTP 不可靠输入与 KCP 回退。文件通道要求消息数量及内容完全相同；不可靠输入按 50 Hz 发送至至少收到一次，不将单个 UDP 包视为可靠消息。第四项覆盖 15–60 Mbps 的带宽计算、统计窗口清零和非 RTP 字节的计数。

上述测试均不采集桌面、录音或修改系统剪贴板，也不能替代跨网性能验收。
Android 完整包默认启用 QUIC；`./gradlew :app:assembleDebug -PenableQuic=false` 可构建 KCP 版本。
