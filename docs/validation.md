# 验证记录（更新至2026-12-05）

## 0.2.15 H264抖动缓冲（已OTA、640×360实测）

用户在640×360/标称30fps H264下仍感到时顺时卡。15秒内实测451个访问单元没有断序，源头约30.02fps；采集间隔中位33.22ms、最大68.39ms，而网络送达间隔最大1291.9ms，随后多帧集中到达。35次ICMP探测无丢包，RTT约6.6–78.7ms；这些数据说明有送达突发，不能单凭它断定具体无线故障或CPU瓶颈。

默认“流畅优先”从约2秒缓冲开始，真实欠载时逐步增加，最多3秒；低延迟为约0.25秒。主画面和ONVIF预览工具栏同步选择，仅保存浏览器偏好；不改相机模式、不重开共享视频流。启动和真正欠载时先填充；只向前追赶，避免反复微小跳转。解码器等待但已有足够画面时不暂停；清理缓冲时保留播放位置之后的数据，忽略主动暂停造成的AbortError。片段队列上限128个/8MiB。此策略以额外延迟吸收抖动，不替代网络容量改善。

诊断版0.2.14短测曾有效，但30秒实机测试出现74次waiting、40次seeking：原等待事件处理把解码器等待也视为网络欠载，造成回填与跳转相互触发；未打包分发。0.2.15加入前向可用缓冲检查、避免微小重定位，并加入对应浏览器回归。

真实浏览器基线18.04秒：9次waiting、4次seeking、4个超过250ms的呈现间隔，最大1084ms。最终0.2.15在同一640×360 H264模式连续观察45.10秒：0次waiting、0次seeking、0个超过250ms的呈现间隔，最大84.2ms；视频质量统计增加1354帧、丢弃41帧，呈现回调1292次。是一次实板无头浏览器的观测，不承诺所有网络条件下始终无停顿，也不把回调数当相机真实帧率。

真实WASM/浏览器模拟测试覆盖每秒集中到达10帧而不等待、解码器waiting事件在缓冲充足时不暂停、两区域模式同步而不重连、暂停/恢复、编码切换、IDR断帧恢复、全屏和手机布局。实板额外验证模式同步、刷新后记住选择以及相机模式保持。原控制页、ONVIF客户端、OTA、预览布局回归和13项打包检查通过。六板型0.2.15均完成构建；Rust媒体核心未修改，预编译WASM保持195955字节，JS摘要已更新。

P4/C6已在原相机连接下OTA到0.2.15+stamp_p4_usbc、running/boot=ota_0、boot_checked=true。应用1283888字节，SHA256为496d9a97338f85b315d0fc1b6b7d5a32c4c147fd50dd5fed986c6e2b09b8df3d。更新前的H264 640×360/30fps、跟踪关闭已恢复；USB控制超时0、持续出帧。HTML、JS、WASM逐字节匹配源文件。没有运动云台、改变C6固件或Wi-Fi凭据；4K及其他板卡的流畅度不在本次实测范围。

证据：evidence/h264-jitter-hardware-acceptance.json、h264-640-jitter-browser-before.log、h264-640-jitter-browser-after-0.2.15.log；手机工具栏截图仅使用测试图，不含房间照片。

## 0.2.13 H264断流与播放器恢复（已OTA、720p实测）

用户切换到720p H264后报告疑似反复重启，进一步说明是没有画面。0.2.10期间32次状态读取均成功，帧序号持续增长、USB超时为0，未观察到整机重启。真实HTTP流仅约3.65帧/秒、1.1Mbps，先后跨过52和114个序号；真实浏览器约15秒内创建4次MediaSource、无法正常显示。慢发送超过缓存范围后丢失参考链，Rust每次遇到断帧又清零时间轴、重建播放器，形成反复等待关键帧的现象。

0.2.11增大TCP发送缓冲至32KiB、接收窗口16KiB，HTTP关闭Nagle，Wi-Fi请求WIFI_PS_NONE；RTSP改用顺序缓存与原始采集时间戳，丢帧后等待IDR。0.2.12进一步将RTP数据以16KiB合并发送、每帧刷新，关键帧整体发送期限3秒；HTTP将32字节KF01头和访问单元合为一个chunk。两版只做诊断OTA，吞吐改善不稳定，不能称为修好。

0.2.13修正播放器恢复：同一编码参数下断帧后保留MediaSource和采集时间轴，丢弃不完整参考链，IDR到达后继续；编码参数变化或时钟倒退才重建。跨越时间空洞时将播放位置限制在最新缓冲区间内，避免跳到没有数据的间隙。新增/api/status.system记录启动时长、复位原因与内部/PSRAM剩余内存；没有据此推断CPU占用。

15项Rust测试通过；真实分发WASM封装后FFmpeg正常解码23帧，注入序号缺失后仅初始化一次并继续解码15帧。最大帧测试WASM峰值30539776字节，小于32MiB。原生RTSP新增保留帧采集时间和断帧等待IDR检查，既有ASan/UBSan、协议边界与JPEG/H264 FFmpeg互操作通过。真实浏览器的生成测试图额外注入1.5秒丢帧，确认恢复后MediaSource地址不变；双区域共享流、暂停/恢复、全屏与手机布局通过。4组WASM/生产ONVIF往返、13项打包检查和六板型构建通过。其他板卡未实测。

目标P4/C6在相机连接时OTA至0.2.13+stamp_p4_usbc、running/boot=ota_0、boot_checked=true；应用1281008字节、SHA256为4e23beb092d20e5a8104a0e1140bcc6d1ddc894598c7525cb1e778bab6804c96。恢复用户原来的H264 1280×720/标称30fps、跟踪关闭。真实浏览器观察约25秒，创建1个MediaSource、解码194帧、视频时间推进至17.36秒，没有媒体错误；首次出画面后未隐藏视频。真实RTSP经FFmpeg连续解码90帧，约8.95秒完成，没有解码错误或重连。之后启动时长173057ms持续增长，USB超时0、相机帧序号4727、streaming=true。没有运动云台，没有修改C6固件或Wi-Fi凭据。

实机仍出现网络停顿和跳帧，未达到稳定30fps；本轮证明恢复出画面及不再反复重建播放器，不宣称高帧率性能问题全部解决。多客户端取流是否影响吞吐仍待用户确认。详见evidence/h264-stability-hardware-acceptance.json、h264-720-browser-after-0.2.13.log、h264-720-real-rtsp-0.2.13.log。房间图像不进入分发包。

## 0.2.10 网页和ONVIF面板实时H264预览（已OTA与真实相机播放验证）

主画面与ONVIF面板增加H264视频、暂停/继续、全屏与断流重连；JPEG预览保留。压缩帧经本机HTTP传输，Rust/WASM封装fMP4，由浏览器MediaSource解码，不在ESP32转码，也不自动改变相机编码。两块视频区域共享一条HTTP流。新增有界PSRAM历史缓存，最多128帧/P4 USB-C 4MiB、默认S3/S31 1MiB；断代、超时、慢连接和队列溢出后从IDR同步。缓存SPS/PPS，使晚加入的HTTP/RTSP客户端也能获得参数集。

实际开发中0.2.8只读最新帧的方案在大IDR发送后遗漏10–16个参考帧，导致浏览器仅获得尺寸、没有可播放缓冲。0.2.9增加顺序缓存，但两次启动均回退至0.2.8，未获取UART故障原因。0.2.10进一步把约8KiB缓存管理结构从内部静态内存移入PSRAM，随后正常启动并通过OTA自检；不把内存占用的推断当作已获取崩溃栈。

80项生产camera.c ASan/UBSan测试、15项Rust测试、真实WASM→fMP4→FFmpeg解码、最大4MiB访问单元内存上界检查通过。最大帧压力测试WASM峰值30539776字节，小于32MiB限制。4组WASM/生产ONVIF往返、原生RTP/RTSP与FFmpeg测试、47项OTA和13项打包检查通过。浏览器使用真实分发WASM，生成测试图验证MSE解码、双区域共享一条连接、全屏、全部暂停释放流、恢复、JPEG/H264切换与手机宽度；原控制页、ONVIF客户端、OTA和诊断页面回归通过。六板型0.2.10均编译成功；这些测试不替代其他板卡实测。

相机保持原USB-C连接，OTA到目标Stamp P4 v1.3/C6 Addon，0.2.10+stamp_p4_usbc、running/boot=ota_1、boot_checked=true。应用1279600字节，SHA256为97845a32eda078f393b95df337463f14fcdd96f3793c0c76460a127d9eb9480f。实际HTML/两份JS/WASM与源文件逐字节相同，WASM195844字节、SHA256为1220d5809eca52f3b5722e0d87b4a0f33af660106f22c80153708cf75dc0a36b。CSP允许同源WASM和blob媒体。

恢复更新前H264 640×360、标称24fps、跟踪关闭的设置。真实浏览器通过局域网HTTP（非安全上下文）在主画面及ONVIF面板同时连续解码相机图像并完成全屏；暂停两处后恢复，单面板再连续播放12秒，视频时间0.114→12.011秒，累计解码帧7→258，未发生媒体错误。该无头测试存在丢帧，不宣称达到稳定24fps。此后USB控制timeouts=0、streaming=true、序号继续增长；真实RTSP也用FFmpeg解码3帧通过。未移动云台、未以本轮验证4K、未验证其他浏览器/板卡；当前ONVIF服务仍按协议兼容表限定范围。

证据位于研究工程evidence/preview-live-browser-0.2.10.log、preview-live-resume-0.2.10.log与preview-live-assets-0.2.10.json；私密相机诊断帧留在captures目录，不进入skill或ZIP。

## 0.2.7 Rust/WASM ONVIF 客户端（已 OTA 与实机读取验证）

用户明确目标为当前Focus/ESP32桥接器。新增浏览器Rust/WASM SOAP核心与独立客户端面板，设备/服务/Profile/视频/流地址/Imaging/PTZ读取、JPEG配置持久化写入、150ms低速PTZ与Stop。H264可写选项未完整公布时只读，不包含RTSP播放/解码。页面免登录和固定协议凭据保留，未添加通用网络代理。

10项Rust原生测试、4组真实WASM与生产onvif.c往返、真实WASM+模拟SOAP浏览器检查、原网页回归、47项OTA、13项打包检查通过。WASM180045字节；P4 USB-C应用约1.19MiB，小于2MiB OTA槽。构建与源码摘要检查保证Rust/JS/预编译模块同步，Cargo target排除在分发包之外。六板型均完成构建，旧控制页和OTA网页回归通过。

已在相机保持连接时OTA更新目标P4至0.2.7+stamp_p4_usbc，running/boot=ota_1、boot_checked=true，应用SHA256为fc416d6a54f9bd0cbc8f5426d276eedddce9d6e0dfabd4ef72674b37ba878e23。设备返回的HTML、JS、WASM逐字节匹配源码/产物；MIME为application/wasm，页面只增加同源脚本和wasm-unsafe-eval权限。真实浏览器按该CSP加载并执行WASM，完成11次真实SOAP交换：设备、服务、Profiles、Encoder、VideoSources、Options、RTSP地址、PTZ状态、Imaging、Stop，以及H264下GetSnapshotUri的预期Fault。实际RTSP地址为rtsp://192.168.199.142:8554/live，Fault正确显示为不支持，没有伪造快照。

已恢复更新前的H264 640×360/标称24fps，实际streaming=true、序号持续增长，USB控制无超时；没有执行真实ContinuousMove或视频持久化写入。JPEG配置写入/回读和失败后Stop已通过真实WASM+生产C harness/模拟浏览器验证，尚未以新面板实测真实视频写入和机械动作。截图仅包含客户端面板，没有房间照片。所有任务浏览器和HTTP测试服务均已关闭。此前4K真实取流限制仍按0.2.6记录保留，不由本次客户端测试替代。

## 0.2.6 分辨率切换（已OTA，4K实拍待重新接通）

用户确认要区分的是分辨率的横屏/竖屏；上下左右当前均可转动，本轮不修改云台实现、不测试机械极限。0.2.5运行时已读到48个模式，含横屏3840×2160和竖屏2176×3840；用户此前请求4K30超时，补测4K24同样超时并回退1920×1080，USB控制timeouts=0。1080p快照159321字节，FFprobe确认实际像素，图片仅保存在私密captures目录。

修正横竖屏分组和分辨率排序；P4 USB-C帧缓冲512KiB→2MiB、4K首帧等待3→10秒、诊断溢出计数、明确回退提示。77项生产camera.c ASan/UBSan、26项ONVIF、47项OTA、12项打包检查及六板构建通过。新增首帧延迟/期限、溢出和旧回调隔离测试；网页模拟覆盖横竖屏切换、实际模式编号、4K选项及超时回退显示。扩大缓冲与期限是否足够恢复真实4K，仍待实测。

相机保持连接完成0.2.5→0.2.6的OTA，未物理拔线，目标ota_0已通过启动自检；应用SHA256为6c7408f295eb98f5957b136b0a68862339f04539d9045fe5a5dc698ab8d076b8，实际HTML与源码相同、buffer_bytes=2097152。启动首次640×360开流超时，随后调用软件USB恢复成功：相机地址1→2、streaming=true、序号1→16，USB控制无超时。之后状态回到新启动/无相机，用户明确回复“暂时关掉了”，不把手动关闭当成固件崩溃。4K新参数实拍、横竖屏实机切换尚未完成；软件验收和打包继续完成，等待用户恢复相机后再测。

## 0.2.5 USB 软件恢复（已 OTA，空载端口切换通过）

增加根端口关闭/重新启用、原任务清理、旧回调/帧隔离、网页恢复按钮和 Python recover-usb。OTA 首次停流失败后只重试一次软件恢复，并仍要求第二次停流成功才能写 Flash。没有可控VBUS的板型只恢复数据连接，不称为相机断电。

72项生产camera.c ASan/UBSan测试、47项OTA检查、11项设备管理测试通过。新增覆盖在途回调、清理超时后重试、关闭/启用失败、并发拒绝、空相机以及健康相机先STOP，保留旧传输内存和禁止重放运动。六板型编译通过；网页无头模拟验证单请求、请求头、故障状态允许重试、不把无相机当视频恢复，以及USB超时/H264提示分离。软件检查不能替代带相机的真实恢复验证。

已OTA至目标P4的ota_1，version=0.2.5+stamp_p4_usbc、boot_checked=true，应用SHA256为208cb9eb4a38bc88c8b0a7da6266f73afce124d43f16d7702d746ea14f07dbae，设备HTML与源码一致。真实空载恢复分别通过Python和设备网页按钮各执行一次成功，recoveries=2递增、isolated=false、state=waiting_for_camera；调用期间并行状态请求正常，STA保持连接。缺少请求头和跨站Origin返回403，非空请求体返回400。此时Focus尚未接回，不把空载端口切换说成已恢复相机视频或实际超时故障。

## 0.2.4 兼容恢复（已 OTA，待接回视频验证）

用户指出Focus只有一个USB接口，之前视频工作正常；此前界面“保持相机独立供电”的文字不准确，已改正为沿用原USB连接。该相机通过同一USB的VBUS取电，本次没有实测证据表明供电异常，不以此解释固件回归。

为了先恢复已验证的最小视频/PTZ路径，现默认停用所有新增标准参数自动探测，不再发送已复现卡住的亮度GET_INFO；新预览布局、模式选择、OTA保留。开流与探测顺序保护仍保留，未来实验性启用时继续生效。新增兼容恢复测试确认即使已有视频也不探测参数，STOP仍可执行；共64项相机主机测试通过。0.2.3仅完成构建，未刷入；用户断开相机后，已通过OTA更新到0.2.4+stamp_p4_usbc；running/boot=ota_0、boot_checked=true、parameter_probe_enabled=false，设备返回HTML与当前源码一致，错误提示中不再含“保持相机独立供电”。当前正在等待接回相机验证持续视频，不能把空载启动通过当成视频恢复。

## 0.2.3 参数探测与开流顺序修正（待实板复测）

0.2.2接回Focus后已实际复现：USB描述符已识别，last_video_attempt=MJPEG，随后PU unit3/selector2/GET_INFO(0x86)/1字节的brightness能力查询超时。没有切换到H.264。此前自动参数探测未等待video_initializing结束，会和UVC的EP0 PROBE/COMMIT开流协商并发；现改为等到首个有效视频帧、开流/恢复/设置均空闲后才探测参数。该时序缺口已修，USB故障是否完全消除仍须实板复测，不据此宣称H.264编码故障。

新增三项生产控制循环测试：无首帧时不探测、UVC打开期间不探测、有有效首帧后再探测。现63项ASan/UBSan相机测试通过。

## 0.2.2 USB 超时诊断（定位中）

用户确认接上相机后一直没有画面，没有切换到 H.264。实测0.2.1网页/API正常，camera.connected=false、codec=none、last_error=ESP_ERR_TIMEOUT、视频模式为空，JPEG和RTSP均返回503。因此不能把它描述为整板死机或单纯H.264浏览器预览问题。原来的无JPEG错误无条件带“H.264 requires RTSP”，已修正为根据实际连接/取流/编码分别提示。

0.2.2新增只读camera.usb诊断：已枚举状态、上次EP0的unit/selector/request/length、参数名、在途状态、结果、超时计数和上次尝试的视频编码。发生超时仍隔离设备并保留在途传输内存，不通过诊断改动放宽安全规则。60项生产camera.c主机ASan/UBSan测试及六板构建通过，浏览器模拟检查确认USB超时不会被标成H.264。

目标P4已在相机断开后OTA至0.2.2并通过启动自检；实际无相机JPEG503已不包含H.264/RTSP误导文字。正在等待接回Focus捕获失败请求，尚未宣称修复USB故障。

## 0.2.1 预览布局与全屏（已 OTA 更新）

本轮只调整网页布局、预览全屏交互与固件版本号；USB、云台、相机设置、网络及 OTA 后端未改。大预览/两侧控制、独立设置滚动、手机顶部固定预览、系统全屏、页面全屏回退、暂停/恢复、退出与焦点恢复通过无头浏览器模拟检查。既有相机控制及 OTA 网页回归通过，截图使用合成 JPEG。六板型均按同一冻结源码构建通过，已通过路由器网络将目标P4 OTA更新至0.2.1+stamp_p4_usbc。运行/启动分区均为ota_0，boot_checked=true、boot_pending_verify=false；设备返回网页SHA256为a65c7acc26a7f7e2679dc93ffd211a93a051bcb2d7a301069ebc8da6972bd4f5，与源码相同。应用SHA256为f859a97873716566caafc380a248aae147f58a23d20936ffa01542133bba71c3。此轮仅网页和版本更新，不替代下节的后端测试。当前仍未连接Focus，实际相机画面和设置尚待接回后确认。


## 0.2.0 OTA 整合版本的实板验证

2026-12-05：本轮新增双 OTA 分区、开放网页上传、同板型镜像校验、异步升级/重启、启动验证和 bootloader 回退；NVS 地址不变。首次升级需要 USB 完整烧录，后续只更新备用应用槽。新增标准 UVC 对焦/曝光/白平衡等控件、ONVIF Media/Imaging 配置及设备管理；实际支持以 protocol 表与 USB 探测为准，不声明完整 ONVIF 或 Profile 认证。

当前生产代码主机测试（含独立复查发现的持久化顺序竞态修复）：相机生命周期 57 项、OTA 45 项（含两万份畸形头）、设备管理 11 项、打包 12 项、烧录保护 6 项、电脑 Python 30 项通过。ONVIF 26 项与真实 Zeep 4 组互操作检查（27 种读取响应、变焦及写入请求）通过，构建缓存板型保护 3 项通过。六板型已按相同源码快照完成最终编译；两套无头网页模拟测试通过，覆盖新增控件、设备设置持久化以及 OTA 错误文件、上传进度、重启、启动自检、版本/分区核验和回退。刷机前独立验收已通过，四个 ZIP、源码镜像和已安装 skill 均逐文件核对一致。未将模拟 I/O 当作实机证据。

已对目标 P4 再次整片备份 16MiB，核对权限0600和 SHA256；备份位于用户私有目录，未收入分发包。MAC e8:f6:0a:e2:5c:af、P4 v1.3、16MB Flash，使用 stamp_p4_usbc。四份镜像（bootloader、分区表、初始化 otadata、factory 应用）均已写入并通过 esptool 哈希校验。应用 SHA256 为 `555db6a4791468c7513e78249d6672216ad1a3b59d88fa275aa4259e8fc0f710`，版本为 `0.2.0+stamp_p4_usbc`。

本轮实板结果：

- 热点 Focus-e25caf 固定密码12345678、免登录网页/REST、真实无线扫描15个AP通过；旧路由器配置保留，STA为192.168.199.142。SOAP设备信息、主机名、NTP读取、Basic/WSSE摘要、重放拒绝、WS-Discovery均通过；无相机的JPEG/RTSP返回503。
- OTA请求保护与实际中断上传通过，中断后旧启动分区保持不变。热点下已完成 factory→ota_0→ota_1；第二轮重启时测试电脑漫游回家中Wi-Fi，热点轮询超时，随后从STA确认ota_1已通过自检。之后在路由器网络重新完整运行两轮ota_1→ota_0→ota_1，脚本整体通过。
- 当前running/boot均为ota_1，boot_checked=true、boot_pending_verify=false，状态idle；实际嵌入网页SHA256为 `4e5ab7e5c0ee3b7860c7d29346c82895ddda1f64a794ec3f985caba4952c178e`，与验收源文件相同。
- 初次刷写前容量读取Unknown时保护机制拒绝写入，官方USB下载重置后重新确认16MB再执行；刷写后的普通USB硬复位仍停留下载模式，使用官方ROM USB重置加watchdog-reset已启动应用。没有烧写eFuse或C6固件。
- 测试机Wi-Fi已恢复原网络。当前相机尚未接回，新增视频切换/变焦/画面参数仍需Focus实机确认；不把模拟测试当作相机实测。实际掉电中断和坏固件启动回退未做故障注入，相关路径已有生产代码主机测试。


## 较早版本的联调记录

热点固定WPA2数字密码 `12345678`（8位），不生成动态密码；网页、REST控制、快照及MJPEG无需登录。ONVIF/RTSP保留固定账号 `admin / 12345678`。此策略已刷入当前P4并实测；本轮新增Stamp-S3Bat专用目标，详细说明见 [板型文档](stamp-s3bat.md)。

以下保留 OTA 版本刷入前的历史联调记录：旧 P4 USB-C 固件已确认真实Focus取流、短时低头/STOP和RTSP解码；当时新版网页设置尚未刷入。不声明完整云台行程、90°问题修复或ONVIF认证。

## 构建

统一使用 ESP-IDF6.1 commit `fff9895c82d744c7237be8847347bdd1b07c6643`，对应 GCC15.2 工具链；实际烧录使用 esptool5.6.0。

| 预设 | 芯片/镜像版本范围 | 编译 | 实机状态 |
| --- | --- | --- | --- |
| stamp_p4 | P4 v1.0–v1.99，360MHz，16MB Flash/32MB PSRAM | 通过 | 本机Stamp P4 v1.3 + C6 Addon已烧录并启动 |
| stamp_p4_rev3 | P4 v3.1–v3.99，16MB Flash/32MB PSRAM | 通过 | 未烧录，不能与v1镜像混用 |
| stamp_p4_usbc | P4 v1.0–v1.99，360MHz，板载USB-C全速Host | 通过 | 既有版本取流/低头/STOP/RTSP通过；新设置版待刷入 |
| esp32s3 | 8MB Flash + Octal PSRAM预设 | 通过 | 未接板验证 |
| esp32s31 | 8MB Flash + Octal PSRAM预设 | 通过 | 未接板验证 |
| stamp_s3bat | S015/S015-DIP，8MB Flash/8MB Octal PSRAM，240MHz | 通过 | 实板完整备份、烧录、AP/网页/REST/ONVIF已通过；相机未接入 |

P4两个系列的bootloader/app镜像头版本范围已分别检查。最初连接的P4 v3.2已断开；用户重新接入的实际首测板是v1.3。MAC不一致时工具拒绝写入，之后按新板重新核对身份、容量与安全状态。完整16MiB原Flash已备份到用户的私密备份目录，权限0600、SHA256与恢复命令另存；私密备份不进入工程、skill或ZIP。

## Stamp P4 + C6 实测

- P4 v1.3、16MB Flash、安全启动和Flash加密均关闭；32MB PSRAM在200MHz通过内存测试。
- CPU明确设置360MHz后稳定启动；C6通过SDIO CLK43/CMD44/D0..3=45..48、RESET42成功通信。适配出厂C6的SDIO Streaming模式，无需改刷C6固件。
- 热点 `Focus-e25caf` 与DHCP服务正常。Mac真实连接热点并得到192.168.4.2；测试结束恢复原网络192.168.199.173。
- 网页无登录表单；不带Authorization的REST状态和Wi-Fi扫描均HTTP200，未接相机的免登录快照返回503。
- 实际无线扫描返回附近AP列表（本次13个）；没有记录或分发周边SSID/密码。
- ONVIF SOAP GetCapabilities成功；实际WSSE摘要认证接受+00:00时间格式、无需HTTP Basic，重放同一Nonce返回401；IPv4组播WS-Discovery返回192.168.4.1对应XAddr。P4使用ESP_MAC_BASE派生UUID。
- 当相机未接Host时，快照及认证后的RTSP DESCRIBE正确返回503。
- 热点及ONVIF/RTSP密码在代码中固定为8位数字12345678；旧NVS随机密码不再读取或使用。网页无密码。串口setup显示固定设置，status提供运行状态。
- 用户配置STA后，在192.168.199.175真实读取REST与ONVIF信息成功，STA已连接。此时相机connected/streaming/control_ready全部为false；用户确认相机插板载USB-C，当前固件只启用了独立高速USB控制器，因此端口与固件不匹配。板载USB-C的GPIO24/25与排针40/41的高速专用D+/D−不是同一线路。灯色不作为枚举或取流证据。

研究目录中的实测证据为 `p4-idf-tool-backup.log`、`p4-fixed-access-boot.log`、`p4-fixed-access-smoke.log`；这些日志不进入skill分发。

## Stamp-S3Bat 实测

- 原厂USB描述和MicroPython标识均为StampS3Bat，ESP32-S3-PICO-1-N8R8；ROM进一步核对rev0.2、MAC `7c:e8:b1:e5:21:f0`、8MB Flash及嵌入8MB PSRAM，安全启动/加密关闭。
- esptool5.6.0使用 `--before no-reset`，完整备份8MiB原Flash后写入专用bootloader、分区表和app，三者均通过写后哈希验证。原厂备份位于私密目录，0600，SHA256已独立重算相符；恢复命令在旁边JSON，不进入分发包。
- PMIC长按进入下载模式后，RTS复位仍停ROM；写入后短按一次PWR正常启动。USB口随后因Host角色切换从电脑消失，启动成功依据是实际AP/API服务，不能仅凭USB消失判断。
- Mac使用固定密码12345678真实加入 `Focus-e521f0`，获得192.168.4.2。网页HTTP200且无登录控件；无认证REST状态200、ready/ap_up为true；ONVIF固定账号认证200，无认证401；未接相机快照503。
- 测试后Mac已恢复原LAN192.168.199.173。没有读取到运行UART日志，不能把芯片报告8MB PSRAM等同于实测PSRAM内存测试；PMIC实际读取结果亦未从UART获取。真实相机枚举、视频及云台尚未验证。

研究证据为 `stamp-s3bat-flash-identity.log`、`stamp-s3bat-flash-execute.log`、`stamp-s3bat-flash-result.json` 与 `stamp-s3bat-ap-smoke.log`。S3Bat此次实测时刷入的app SHA256为 `475339bcb5b296c8556029cef2e934e4d033fd0237110f0f8882ecdf2b0c6c28`；后续共享代码增加端口状态字段后重编分发，未再次刷写S3Bat。

## Stamp P4 板载USB-C版本实测（12月5日）

- 用户重新接入的P4由USB描述和esptool确认为同一MAC `e8:f6:0a:e2:5c:af`、v1.3、16MB Flash。完整备份当前16MiB Flash（含既有配网配置），私密目录0600、SHA256复算一致；原厂备份也保留。
- `stamp_p4_usbc` 专用镜像使用控制器1、运行时PHY0映射GPIO24/25、UART37/38、640×360。与高速排针版本构建目录分离，版本范围100–199、CPU360MHz已检查。未编程eFuse，未改刷C6。
- bootloader/分区表/app写入均通过哈希验证。实际AP测试成功，固定12345678接入 `Focus-e25caf`、Mac获得192.168.4.2；免登录网页/REST200，运行状态端口为 `p4-usbc-fs-gpio24-25`。
- 原STA配置保留并已连接，路由器本次分配192.168.199.142。实际扫描、SOAP、WSSE时区认证及重放拒绝、WS-Discovery、无相机快照/RTSP503均通过。Mac网络已恢复192.168.199.173。
- 此轮检查时USB-C仍接电脑，相机未接入。端口字段是配置证据，不证明相机枚举或取流；USB-C不再提供电脑调试串口，尚无运行UART/内存测试日志。

研究证据为 `p4-usbc-chip-identity.log`、`p4-usbc-current-backup.log`、`p4-usbc-build.log`、`p4-usbc-flash.log` 和 `p4-usbc-ap-smoke.log`。当时的无相机测试由后续真实相机联调补充如下。

## 真实相机与新增设置（12月5日后续）

- 运行在P4上的既有USB-C镜像（本地镜像SHA `c4bfd0db93490d7e2a79dc68c7877d619aef7864bf9bb121d4ecefb83600099f`）已读到connected/streaming/control_ready均true，tracking=false，MJPEG640×360，描述符帧率24fps。不是把软件mock当实机。
- 用户报告仰角超过90°后不能低头。先发送STOP成功，再只做一次低速向下150ms、随后STOP200；前后图像379个匹配、346个RANSAC内点，中位垂直位移约−14.14px，支持当前短低头发生画面移动。这不是机械角度测量，未再次抬到极限，90°附近现象尚未复现，不声明已修复。
- 真实RTSP TCP通过FFmpeg解码3帧640×360 MJPEG，音频未启用；只证明短时解码，不证明持续稳定、实际完整帧率或NVR兼容。证据 `p4-usbc-real-rtsp.log`。画面文件仅保存在私密用途的captures目录，不进入skill或ZIP。
- 新版“画面与变焦”提供实际模式列表、运行时分辨率/帧率/编码、标准相机变焦及4项画面调整；源代码与六目标构建通过。当前板上仍是前述旧镜像，尚未实测新增设置接口、变焦效果或切换分辨率，需USB重新烧录，不存在OTA部署。
- 新版32项生产camera.c ASan/UBSan检查通过，覆盖能力/范围/回读、STOP入队竞态、首帧与浮点fps、回退成功/失败、旧epoch完成隔离、断线晚帧/晚事件、初始attach隔离。独立审查另用临时调度harness验证关键竞态修复。
- 无头浏览器真实执行新页面，REST为mock，检查真实模式过滤、设置排队/回读、旧固件404降级、SET已改变但GET失败的“未确认”状态、视频尝试恢复、STOP顺序与手机布局。任务浏览器及HTTP服务均已关闭，不能把这些mock当板上新功能通过。

上述新增设置详细限制见 [camera-settings.md](camera-settings.md)，软件证据为 `camera-settings-lifecycle.log`、`camera-settings-ui-test.log` 与 `camera-settings-各预设-build.log`；真实短动作记录为 `p4-down-short-test.json`、`p4-down-short-image-check.json`。

## 较早版本的软件检查（最新结果见顶部）

- 电脑端既有控制/全景及新增网络客户端回归检查；网络客户端覆盖异常/Ctrl-C后STOP、参数边界、空POST停止协议和阻止转发认证的重定向。
- 生产camera.c的ASan/UBSan主机测试已扩展至32项，包含原先断线代际、跟踪/手动互斥、STOP失败、两轴间停止、截止时间、在途传输和帧所有权、超时帧状态，以及新增设置生命周期。
- 16项生产SOAP解析/派发测试，包含400组畸形XML变异；真实onvif-zeep WSDL严格反序列化22种响应，默认UsernameToken的+00:00时间格式认证及重放/篡改检查通过。
- RTP JPEG/H264封包、重组及12000组畸形输入检查；生产RTSP服务通过真实回环socket认证/会话/RTP/RTCP测试。FFmpeg分别解码3帧由测试图编码生成的JPEG/H264，不能视为Focus实机取流。
- Playwright无头手机界面、配网表单、直接打开控制页和慢请求检查通过：移动请求最多一条在途，松键及旧请求完成后均发送STOP，无浏览器持久化密码；测试浏览器和服务器已清理。
- Stamp-S3Bat生产PMIC初始化代码的8项ASan/UBSan测试通过，覆盖正确ID、错误ID、总线/探测/读取失败及资源清理；非S3目标误编译被拒绝。验证只读地址0x00起7字节，不写电源配置。
- USB端口选择的6项生产头文件ASan/UBSan测试通过，验证FS/HS/S3选择、GPIO错误和安装失败回退；错误芯片或USB控制台配置在编译时拒绝。此次12项camera生命周期测试亦通过。
- 烧录工具验证错误MAC/容量、安全状态、失败/不完整备份均阻止写入；P4镜像版本范围不匹配亦拒绝。分发工具有8项测试，核验镜像校验和与SHA256、S3Bat/P4 USB-C专用配置以及独立包中无其他板型镜像。

首次整片读取使用旧esptool5.3.0时在固定区域失败；5.6.0成功。首次v1启动曾沿用400MHz导致时钟断言，随后以360MHz修复；C6包模式不匹配亦已改为Streaming。早期失败日志保留供排障，当前以稳定启动和AP实测结果为准。

## 仍需完成

本轮已通过USB刷入并完成真实OTA验证，需将Focus接回P4 USB-C，继续验证模式切换、变焦/画面参数和失败恢复。完整四向行程、90°报告、USB反复拔插、真实H264视频、持续RTSP、NVR接入和无线吞吐仍待测。通用S3/S31和P4 v3分支目前只有构建证据。S3Bat已完成旧版刷写和AP服务测试，其USB Host相机、UART与实际PMIC/PSRAM日志仍待验证。

控制传输超时可先尝试[软件USB恢复](usb-recovery.md)，失败时可能仍需物理重连；带真实故障相机的恢复仍待实板验证。未实现UDP RTP、音频、预置位、精确角度或认证Profile。完整兼容范围见protocols.md。

本次固定密码/免网页登录验证：手机尺寸页面自动加载状态，无登录控件且请求不发送Authorization；方向键松开后的STOP仍通过。实板连接使用固定12345678成功，无认证REST/扫描可用，SOAP/RTSP仍验证固定协议凭据，WSSE与重放拒绝保持通过。Mac网络已恢复原配置。
