# 浏览器中的 Rust ONVIF 客户端

0.2.7 在 WebUI 下方加入“ONVIF 客户端 · Rust / WASM”折叠面板。展开后点击“连接本机 ONVIF”；不会自动转动相机或改变视频模式，也不新增网页登录。

Rust 编译为 wasm32-unknown-unknown，运行在访问网页的电脑/手机浏览器中。ESP32 托管约192KiB的WASM和配套JS，并继续提供原有ONVIF服务；无需把Rust运行时放到MCU，也没有CDN、外部Web服务或后端通用HTTP代理。

Rust负责SOAP请求生成、命名空间解析、XML转义、SOAP Fault、令牌与参数边界。JS仅处理DOM、浏览器HTTP和WASM内存接口。真正通过POST `/onvif/device_service`、`media_service`、`ptz_service`、`imaging_service`交换SOAP，不以REST控制作为回退；固定协议凭据仍为admin/12345678，仅在同源请求头使用，未写入浏览器存储，也不放入SOAP查看记录。

## 功能与限制

- 读取厂家、型号、固件、序列号与服务地址；读取并选择实际返回的Profile令牌，不假定令牌总叫profile0。
- 读取视频编码、尺寸、协商帧率，以及ONVIF报告的JPEG可用分辨率和帧率范围。横屏/竖屏分开，4K明确标注。
- JPEG模式下可设置视频组合并保存：先Stop，发送SetVideoEncoderConfiguration，等待设备确认新帧和NVS提交，再读取Profile/Encoder/VideoSources核对。ONVIF范围无法完整表达离散帧率组合，最终组合由固件检查；不接受时显示Fault。
- 当前桥接器未完整公布H264可写选项，H264配置在此面板保持只读。可在主界面的“画面与变焦”使用实际UVC模式列表切换。Rust核心可构造受限的H264设置请求，不把这说成已完整公布H264能力。
- 读取RTSP地址和JPEG快照地址。0.2.10增加面板内实时预览、暂停/继续和全屏：JPEG通过快照播放，H264通过本机压缩帧接口播放，不改变相机当前编码。主预览同时支持H264。H264模式的JPEG快照地址仍可能按设备能力返回Fault。
- 读取Imaging参数和PTZ状态。未报告的参数显示“未报告”；UNKNOWN运动状态和缺少位置字段均如实显示，不虚构绝对角度。
- 四向低速短转：每次150ms，随后发送Stop。失败、页面隐藏或失焦同样尝试Stop；桥接端有独立截止时间。Stop按钮在另一个ONVIF请求进行时仍可用。AI跟踪开启、相机控制不可用、OTA或设置期间禁用新运动，不自动关闭跟踪。USB断连时仍不能保证Stop真正到达相机。

目标仅为当前Focus/ESP32桥接器，不扫描UDP、不连接其他摄像头。浏览器和WASM不能绕过同源策略；客户端拒绝重定向，使用固定本机路径，不自动请求GetServices返回的外部XAddr。查看SOAP时仅显示XML与HTTP状态，所有设备文本以textContent呈现。

SOAP响应最大64KiB，XML最多2048节点、32层，禁止DTD/实体声明；运动速度-1到1、时长1–1000ms。SOAP的WASM输入上限96KiB；媒体使用独立二进制接口，单帧上限4MiB+2048字节，WASM内存最大32MiB。模块加载失败会明确报错，不静默切回其他控制通道。

## H264实时预览

ONVIF用于读取和控制，浏览器视频通过同一桥接器的 `GET /preview.h264` 接收原始压缩帧。Rust/WASM把Annex-B封装为fMP4，浏览器通过MediaSource原生解码；ESP32不解码、不缩放、不转码。浏览器不直接连接RTSP TCP，也不需要外部转流服务器。当前仅支持本机桥接器，不是通用摄像头RTSP播放器。

主画面和ONVIF面板共享一条HTTP视频连接，各有暂停与全屏。打开面板并连接后即可观看；页面隐藏、关闭或全部暂停时释放连接，恢复可见后重新同步。浏览器必须支持MediaSource与相机输出的H264档次；不支持时明确提示，用户可手动切到JPEG。不会为了预览自动改变编码、分辨率或帧率。

固件缓存同一USB连接/视频代次的SPS/PPS供晚加入的客户端使用；另以有界PSRAM环形缓存按顺序保存H264访问单元，避免大关键帧发送期间丢失参考帧。缓存最多128帧，P4 USB-C为4MiB，默认S3/S31为1MiB；慢客户端超出历史后从新的IDR恢复，不无限积压。每帧带原始采集时间、序列号和尺寸，WASM检测断帧后等待关键帧，浏览器限制队列与旧缓冲。

0.2.13改进断帧恢复：丢失参考帧后丢弃P帧、等待IDR，在相同编码参数下保留MediaSource和采集时间轴；只有编码参数变化或时钟倒退才重建。浏览器跨越时间空洞时跳到最新缓冲范围内，避免落入没有数据的区间。网络缓慢时仍可能停顿，不承诺每个模式达到标称帧率。

0.2.15增加播放器缓冲选择，主画面和ONVIF面板同步。默认“流畅优先”先预留约2秒缓冲，发生真实欠载时逐步增加，最多3秒，欠载时暂停并重新填充，减少网络成批到达造成的停顿；“低延迟”约0.25秒缓冲，更跟手，但更容易受网络抖动影响。只向前追赶，避免缓冲不足时来回跳转；播放器队列上限128个片段/8MiB。选择仅保存在当前浏览器，不改变相机编码、帧率或USB设置，也不重开共享视频连接。实际端到端延迟还包括相机、USB和网络时间，缓冲目标不是延迟保证。

私有HTTP帧头为32字节大端：`KF01`、负载长度u32、序号u32、标志u32(bit0=IDR)、采集微秒u64、宽u16、高u16、标称fps u16、保留u16。负载为一个Annex-B访问单元。该接口不是ONVIF标准媒体传输；外部ONVIF客户端继续使用GetStreamUri返回的RTSP。

测试图验证可运行 `python3 tools/test_preview_mux.py`：真实WASM封装、FFmpeg解码及最大帧内存上界。启动 `python3 tools/preview_fixture_server.py` 后，用Playwright wrapper运行 `tools/test_preview_ui.js` 验证真实浏览器MSE、双区域共享连接、全屏、暂停/恢复和编码切换。测试图和模拟SOAP不代替实机视频验证，实板记录见[验证范围](validation.md)。

## 构建与复用

Rust源码：`web/onvif-client/`；JS：`web/onvif_client.js`与`web/focus_preview.js`；分发二进制：`web/onvif_client.wasm`。Cargo.lock固定依赖；第三方条款见[依赖声明](onvif-wasm-licenses.md)。

```sh
rustup target add wasm32-unknown-unknown
cargo test --locked --manifest-path web/onvif-client/Cargo.toml
python3 tools/build_onvif_wasm.py
python3 tools/build_onvif_wasm.py --check
```

普通ESP-IDF构建仅检查预编译WASM及源码/JS的SHA256是否匹配，无需安装Rust。修改Rust或JS后须重新生成manifest。Cargo target目录不会进入skill或固件ZIP。JS公开`window.FocusOnvifClient`，可复用`load()`、`soap(op,args)`；所有路径仍限定为本机。

## 验证

```sh
python3 tools/test_onvif_wasm.py
```

它在Node中运行真实分发WASM，将生成的SOAP交给生产onvif.c原生harness，再将真实C回复交回WASM解析。包括设备/服务/Profile/视频/媒体地址/云台/Imaging读取、短转/Stop、视频持久化写入以及Fault。摄像头和USB仍为替身，不产生真实运动。

`tools/test_onvif_client_ui.js`用真实WASM和模拟SOAP测试浏览器HTTP、动态令牌、边界、并发Stop、回读、H264只读、缺失WASM、无REST写回退及手机布局。实板验证范围单独记录在[验证记录](validation.md)，不把模拟SOAP或协议确认当作真实机械动作。

参考：[Rust wasm32目标](https://doc.rust-lang.org/rustc/platform-support/wasm32-unknown-unknown.html)、[浏览器WASM加载与CSP](https://developer.mozilla.org/en-US/docs/WebAssembly/Reference/JavaScript_interface/instantiateStreaming_static)、[浏览器同源与CORS](https://developer.mozilla.org/en-US/docs/Web/HTTP/Guides/CORS)。
