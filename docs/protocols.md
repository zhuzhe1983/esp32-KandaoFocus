# ONVIF 与发现协议实现范围

网页与 ONVIF 共用实际相机能力、设置与回读接口。本轮增加受限的视频配置写入、Imaging 20 和标准 UVC 绝对变焦；能力缺失或无法确认生效时返回故障。网页与 REST 的完整控件说明见 [相机设置](camera-settings.md)。

这套固件实现了面向 Kandao Focus USB 桥接的 ONVIF 操作子集，尚未通过 ONVIF 认证，不声明符合 Profile S、T 等完整规范。设备发现、读取配置、获取实时流地址和短时云台控制已经接入固件；实际 USB 画面、机械动作及第三方摄像头客户端连接仍须通过目标板实测。

## 服务与令牌

HTTP 端口为 80，四个 SOAP 服务分别位于：

| 服务 | 路径 | 操作命名空间 |
| --- | --- | --- |
| Device | `/onvif/device_service` | `http://www.onvif.org/ver10/device/wsdl` |
| Media | `/onvif/media_service` | `http://www.onvif.org/ver10/media/wsdl` |
| PTZ | `/onvif/ptz_service` | `http://www.onvif.org/ver20/ptz/wsdl` |
| Imaging | `/onvif/imaging_service` | `http://www.onvif.org/ver20/imaging/wsdl` |

固定引用令牌为 `profile0`、视频源 `video0`、视频源配置 `sourcecfg0`、编码配置 `encoder0`、云台配置 `ptz0`、云台节点 `node0`。读取结果反映 `camera_info()` 中真实的连接状态、当前编码、宽高及帧率。摄像头尚未协商出有效格式时，`GetProfiles` 和 `GetVideoSources` 返回空列表；依赖可用画面的请求返回故障。

## 已实现的 SOAP 操作

| 服务 | 操作 | 行为与限制 |
| --- | --- | --- |
| Device | `GetDeviceInformation` | 返回真实固件版本、板型与稳定 MAC 标识；制造者标记为桥接项目，不冒充 Kandao 厂商固件。 |
| Device | `GetCapabilities` | 返回 Device、Media、PTZ、Imaging 或 All；不宣告事件、分析等服务。 |
| Device | `GetServices` | 返回上述四个服务；要求合法 `IncludeCapability` 布尔值。 |
| Device | `GetServiceCapabilities` | 明确声明 UsernameToken 支持及不支持的 TLS、HTTP Digest 等能力。 |
| Device | `GetSystemDateAndTime`、`SetSystemDateAndTime` | 读取真实配置的 NTP/Manual 模式与 UTC。可设置 2000–2099 年的手动 UTC 或启用 NTP；只支持 UTC/UTC0、无夏令时。读取免认证，写入须认证；NTP 模式忽略可选 UTCDateTime。 |
| Device | `GetHostname`、`SetHostname` | 配置静态主机名，最多 32 字符；后端更新 AP/STA 并回读，成功提交 NVS 后返回。无 DHCP 主机名配置。 |
| Device | `GetNTP`、`SetNTP` | 读取或设置一个手动 IPv4/DNS 时间服务器，写入 NVS；不支持 DHCP NTP 或 IPv6。设置服务器不自动更改时间模式。 |
| Device | `SystemReboot` | 后端接受有界的后台重启请求后返回“Reboot scheduled”；任务先停用相机，失败会取消重启。该响应不代表设备已经重启。 |
| Device | `GetScopes` | 返回固定设备名、硬件名、视频编码器及 PTZ scope。 |
| Media | `GetProfiles`、`GetProfile` | 返回当前单路固定配置；包括视频源、编码、云台配置。 |
| Media | `GetVideoSources` | 返回当前真实 UVC 格式；不伪造传感器、音频源或其他输入。 |
| Media | `GetVideoSourceConfigurations`、`GetVideoSourceConfiguration` | 返回完整当前画面范围。 |
| Media | `GetVideoEncoderConfigurations`、`GetVideoEncoderConfiguration` | 编码为运行时的 JPEG 或 H264；不虚构码率、H264 profile 或 GoV。 |
| Media | `GetVideoEncoderConfigurationOptions` | 从实际模式列表返回 JPEG 分辨率集合与整数帧率范围，编码间隔为 1。范围不能表达离散模式的全部组合，写入仍须命中真实的编码/分辨率/帧率组合。缺少 H264 SPS/profile/GoV 元数据，不虚构 H264Options；只有 H264 模式时返回不支持。 |
| Media | `SetVideoEncoderConfiguration` | 选择实际发现的 JPEG/H264 模式，等待属于本次请求的新帧确认及 NVS 偏好提交后才成功；USB 重连时只恢复仍可用的精确模式。ForcePersistence 布尔值必填，视频偏好始终持久化。不支持转码、码率、画质、GOP/profile 或多播修改。 |
| Media | `GetStreamUri` | 仅接受 `RTP-Unicast` 与 `Transport/Protocol=RTSP`，返回 `rtsp://当前接入接口IP:8554/live`，对应 RTP/RTSP/TCP 交织传输。 |
| Media | `GetSnapshotUri` | 仅在 JPEG 画面正在传输时返回 `http://当前接入接口IP/snapshot.jpg`。 |
| Media | `GetServiceCapabilities` | 单路配置、TCP 交织流；无 RTP 多播。快照能力随当前 JPEG/H264 格式变化。 |
| PTZ | `GetConfigurations`、`GetConfiguration` | 返回 `ptz0` 和 `node0`，默认持续运动时间 250ms。 |
| PTZ | `GetConfigurationOptions` | 连续 pan/tilt 速度空间 X、Y 为 -1 到 1，超时 1–1000ms；只有确认可写标准变焦时增加 0–1 绝对变焦空间。 |
| PTZ | `GetNodes`、`GetNode` | 预置位数量 0、不支持 Home；仅按实际能力公布绝对变焦空间。 |
| PTZ | `AbsoluteMove` | 仅接受 Zoom 目标，将 0–1 映射并量化到 UVC 实际最小值、最大值与步长，等待本次 SET 的 GET_CUR 回读确认。包含 PanTilt 或 Speed 时故障，不提供虚拟位置。 |
| PTZ | `ContinuousMove` | 传入归一化速度；Y 正值向上。省略 Timeout 时 250ms，显式值只接受 `PT0.001S`–`PT1S` 的秒格式，最多三位小数；超范围返回故障。零速度发送 Stop。 |
| PTZ | `Stop` | 停止 pan/tilt；`PanTilt=false` 不触发移动命令。显式请求 Zoom 返回不支持。 |
| PTZ | `GetStatus` | 无 pan/tilt 位置，运动状态为 `UNKNOWN`，附当前 UTC。仅在实际变焦能力与回读有效时返回归一化 Zoom 位置。 |
| PTZ | `GetServiceCapabilities` | StatusPosition 仅在有真实 Zoom 回读时为 true；无测得的 pan/tilt 运动状态、EFlip、反转或兼容配置查询。 |
| Imaging | `GetImagingSettings`、`GetOptions` | 仅返回探测成功的亮度、饱和度、对比度、锐度、自动对焦模式、曝光模式/时间、自动白平衡模式。曝光值按 UVC 100µs 换算为 ONVIF µs；曝光模式只映射实际支持的全手动 1/全自动 2。 |
| Imaging | `SetImagingSettings` | 先校验全部字段再写入，等待每项属于本请求的实际回读。自动模式与手动数值按依赖顺序设置。ForcePersistence=true 在任何写入前返回故障；false/省略只作用于本次 USB 会话。 |
| Imaging | `GetServiceCapabilities` | 不宣告防抖等未实现功能。 |

`GetStreamUri` 和 `GetSnapshotUri` 在摄像头未连接、无有效格式或未开始出流时返回故障。流地址不含用户名和密码，客户端须另外提供凭据。所有媒体都是 USB 画面直通，没有 JPEG 到 H264 的转码；JPEG 模式不会宣称 H264 编码能力。编码配置中的 Quality=0 代表唯一的设备控制占位值，不能通过 ONVIF 调整画质。

绝对 pan/tilt、`RelativeMove`、连续变焦、变焦停止、预置位、Home、创建或删除 Profile、事件和音频操作仍不支持。没有将 UVC 焦距/白平衡色温/色相/防频闪值塞进无对应语义的 Imaging 字段：手动对焦位置、色温、色相、防频闪可使用网页/REST，ONVIF 不宣称这些控制。尤其色温不能直接替代 Cr/Cb 增益，手动焦距也不是 NearLimit/FarLimit。未知或缺失令牌返回 `InvalidArgVal/NoProfile`、`NoConfig`、`NoSource` 或 `NoEntity`。摄像头断开、USB 命令失败、忙、旧连接代次、被后续请求覆盖或回读/持久化失败时返回故障；接口不会自动关闭或恢复 AI 跟踪。

Media 写入只接受 `encoder0`、当前固定名称/UseCount、Quality=0、禁用多播以及等价于 60 秒的 SessionTimeout（包括 Zeep 序列化的 `PT1M`）。RateControl 可省略以沿用当前整数帧率；若提供，只接受实际可用帧率、EncodingInterval=1、BitrateLimit=0。非零码率、GuaranteedFrameRate=true、H264 GOP/profile 字段及其他未实现参数会在切换前返回故障，不能以成功响应掩盖忽略的设置。

所有设置/设备管理写操作共用一个有界异步 HTTP 工作任务；第二个写请求在首个结束前返回故障，读取与 Stop 仍由 HTTP 任务处理。视频等待上限 25 秒，单项控制最多 2 秒，单个 Imaging 请求总预算 8 秒。多个 Imaging 字段在全部校验通过后依次执行；若后续 USB 操作失败，已确认的前项可能保留，应重新读取设置，不声称事务性回滚。能力快照和参数确认使用连接 epoch 与请求序列，不能把另一客户端的更新当作本请求完成。

1 秒上限由桥接端控制；设备私有 TIME 字段不是经过验证的独立停止看门狗。USB 断连或设备无响应时无法保证 Stop 到达，实际安全边界应结合硬件测试确认。

## 认证与时钟

ONVIF / RTSP用户名为 `admin`，固定8位数字密码为 `12345678`。网页、REST控制、JPEG和MJPEG直接访问，无需认证；SOAP保留以下两种认证：

- HTTP Basic，由独立 `protocol_authorize()` 校验；不作用于网页和REST。
- WS-Security 1.0 `UsernameToken`，只接受 `PasswordDigest`：`Base64(SHA1(decoded_nonce + Created + password))`。Nonce 须为 16–64 字节并以 Base64 编码。Created 接受合法 ISO 8601 日期时间 `YYYY-MM-DDTHH:MM:SS[.小数]Z` 或末尾带 `±HH:MM` 的时区格式，包括 Zeep 默认生成的 `+00:00`；时区偏移最多 ±14:00，分钟须为 00–59，偏移为 14 小时时分钟只能为 00，完整时间字符串最多 32 字符。校验时间窗口时换算为 UTC，摘要仍使用收到的原始 Created 文本，不改写时区或小数。不接受 PasswordText、HTTP Digest、签名、加密令牌或 TLS。

同一 Nonce 在内存中的三个 300 秒 Bloom 窗口中记录，保留至少 600 秒，使用固定 6KiB。重放会被拒绝；极少数 Bloom 冲突可能使新 Nonce 被拒绝，客户端可使用新 Nonce 重试。记录不跨设备重启保存，尚未获得可信时间时也不能提供跨重启重放保护。

当系统 UTC 达到 2024-01-01 以后，Created 与设备时间必须相差不超过 300 秒。SNTP 尚未同步时，固件不凭错误的系统时钟拒绝有效客户端，但仍校验摘要并做 Nonce 重放过滤。`GetSystemDateAndTime` 可免认证访问，便于客户端计算时间偏差。设备可能在联网同步后发生时钟跳变，客户端应重新读取时间。错误或缺失的 WSSE 会落到共享 Basic 校验；没有有效 Basic 凭据时返回 HTTP 401。

SOAP 1.2 和 SOAP 1.1 请求均可处理。XML 文档最多 8192 字节、96 个元素、128 个属性、20 层嵌套。解析器按命名空间 URI 和局部名称选择操作，拒绝重复 Body、重复参数和属性、未绑定前缀、DOCTYPE/ENTITY，以及不支持的必需 SOAP 头。它是受限的协议解析器，不是通用 XML 处理库。

## WS-Discovery

UDP 3702 加入 IPv4 多播组 `239.255.255.250`，响应 WS-Discovery 2005/04 的 Probe；WS-Addressing 使用 2004/08 命名空间。响应中的 `RelatesTo` 对应请求的 MessageID；端点 UUID 由 主控基础 MAC（ESP_MAC_BASE，P4 无本地 Wi-Fi MAC） 派生并保持稳定，AppSequence InstanceId 通过 NVS 启动计数递增。

发现同时加入已启用 STA 和设置 AP 的组播成员关系，并用 `IP_PKTINFO` 接收接口索引选择 XAddr 和回复源地址。须启用 `CONFIG_LWIP_NETBUF_RECVINFO=y`。无法确定可达本地地址时不回复，避免向 AP 客户端公布仅 STA 可达的地址。SOAP 服务返回的流地址也使用该 HTTP 连接实际接入的本地 IP。

支持空 Probe、`dn:NetworkVideoTransmitter`、`tds:Device` 以及已公布 scope 的分层 URI 前缀匹配；未知类型、scope 或 MatchBy 不匹配。回复上限为每秒 5 个，并添加 0–100ms 随机延迟。未实现 IPv6、Resolve、Hello、Bye、远程 Discovery 或 Profile 认证 scope。

## 协议验证

无需目标板的主机测试：

```sh
python3 tools/test_onvif.py
```

该测试编译生产 `onvif.c`，以主机 I/O 替身检查响应、令牌、真实 SHA-1 摘要校验、重放及时间窗口，并检查 400 组畸形 XML 变异不会发出移动命令。主机用 OpenSSL 提供 SHA-1/Base64；ESP 交叉编译负责验证实际 mbedTLS 集成。

可选客户端互操作测试：

```sh
python3 -m venv /tmp/kandao-onvif-test
/tmp/kandao-onvif-test/bin/pip install onvif-zeep
/tmp/kandao-onvif-test/bin/python tools/test_onvif_wsdl.py
```

它使用 onvif-zeep 自带 WSDL 严格反序列化 Device/Media/PTZ/Imaging 返回值，并用真实客户端对象生成 Media、Imaging、Device、变焦写请求；验证实际 schema 顺序、空写响应及 `PT60S`→`PT1M` 往返。真实 Zeep UsernameToken 测试覆盖 `+00:00` Created、认证成功、篡改拒绝及重放拒绝。主机测试还检查异步写入期间 Stop 可处理、写任务数量限制、任务失败清理、整请求预校验与 32 位无符号曝光值不被 int 截断。测试不等同于实板、网络发现或真实 NVR 客户端验收。

实现时同时查阅了官方 [Device WSDL](https://www.onvif.org/ver10/device/wsdl/devicemgmt.wsdl)、[Media WSDL](https://www.onvif.org/ver10/media/wsdl/media.wsdl)、[PTZ WSDL](https://www.onvif.org/ver20/ptz/wsdl/ptz.wsdl)、[Imaging WSDL](https://www.onvif.org/ver20/imaging/wsdl/imaging.wsdl) 与 [ONVIF 类型定义](https://www.onvif.org/ver10/schema/onvif.xsd)。

## 浏览器本机客户端

0.2.7提供[Rust/WASM ONVIF客户端](onvif-wasm-client.md)，客户端运行在浏览器，不改变此服务端协议子集或认证范围。
