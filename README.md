# ESP32 Kandao Focus 网络摄像头桥接固件

原生 ESP-IDF 工程，把 **Kandao Focus (`3283:1110`)** USB 电动云台摄像头接到 ESP32 USB Host，无需电脑即可通过热点或局域网路由器提供 **Web 控制台、MJPEG / H.264 实时预览、ONVIF SOAP、WS-Discovery、RTSP、云台控制、AI 跟踪、画面参数调节、USB 软恢复与 OTA 在线升级**。第一块测试板为 **Stamp P4 v1.3 + Stamp-AddOn C6 For P4**。源代码与硬件验证状态分开记录，见 [联调结果](docs/validation.md)。这不是 ONVIF 认证产品。

> **配套手持终端与 AI 控制客户端**：
> - **CardputerZero 原生控镜应用**：[zhuzhe1983/cp0-KandaoFocus](https://github.com/zhuzhe1983/cp0-KandaoFocus)（自动发现本固件并支持 320×170 实时取景、云台控制、抓拍、模式切换与 Wi-Fi 配网）
> - **CardputerZero Rakazo AI 客户端**：[zhuzhe1983/cp0-rakazo](https://github.com/zhuzhe1983/cp0-rakazo)（内置独立 Kandao Focus Skill，可直接让 AI 队友通过本固件控制摄像头）

## Web 控制台界面预览

<p align="center">
  <img src="docs/screenshots/webui-desktop-live.png" width="100%" alt="桌面端主控台：云台控制 + 实时视频预览 + 画面与变焦设置" /><br />
  <b>桌面端三栏主控台</b>：左侧八向云台/速度/AI 跟踪/USB 恢复 · 中央 16:9 实时预览与全屏 · 右侧编码/分辨率/帧率/变焦与画面参数
</p>

<table>
  <tr>
    <td align="center" width="66%">
      <img src="docs/screenshots/webui-desktop-mgmt.png" width="100%" alt="Wi-Fi 配网、设备与固件信息、OTA 更新与 Rust/WASM ONVIF 客户端" /><br />
      <b>Wi-Fi 配网、设备状态、OTA 固件升级与内置 Rust/WASM ONVIF 客户端</b>
    </td>
    <td align="center" width="34%">
      <img src="docs/screenshots/webui-mobile.png" width="100%" alt="移动端自适应单栏触控界面" /><br />
      <b>移动端顶部固定预览 + 触控云台</b>
    </td>
  </tr>
</table>

## 接线与供电

Stamp P4有两种预设：`stamp_p4` 使用独立高速Host，按官方原理图的 STAMP1 编号为40(D+)、41(D−)、42(GND)，板载USB-C保留电脑调试；[stamp_p4_usbc](docs/stamp-p4-usbc.md) 将板载USB-C的GPIO24/25通过软件切为全速Host，不烧写eFuse，日志改走UART37/38。后者限12Mbps，默认640×360，仅针对P4 v1.x。两种版本均需给相机提供稳定的 **5V / 1A**，避免向电脑USB电源倒灌。固件不改变CC或板上供电电路，默认由外部正确供电；若载板有VBUS开关，在 menuconfig 设置 `KANDAO_VBUS_GPIO` 和有效电平。

C6 Addon 插入 Stamp P4 SDIO 接口，不需飞线。固件配置：CLK43、CMD44、D0 45、D1 46、D2 47、D3 48、RESET42。C6 EN 直接接复位信号；ESP-Hosted 的 `SDIO_RESET_ACTIVE_HIGH` 表示正常工作电平为高，内部执行高→低→高复位，不能按标签猜成“高电平复位”。C6 必须运行兼容的 ESP-Hosted 固件；主 P4 固件不擅自覆盖 C6。

S3 预设针对 8MB Flash + Octal PSRAM 模块；USB D− GPIO19 / D+ GPIO20，调试改用 UART，不能让 USB Serial/JTAG 与 Host 争同一 PHY。S31 预设需要带 PSRAM 的板，仍须按具体板卡核对 USB 和 UART 引脚。只有实际通过的构建/硬件结果才记入联调记录。

**Stamp-S3Bat / S3Bat DIP** 使用独立 `stamp_s3bat` 预设（8MB Flash、8MB Octal PSRAM、240MHz、原生2.4GHz Wi-Fi），接线、下载模式及电池供电限制见 [Stamp-S3Bat 说明](docs/stamp-s3bat.md)。它不需要 C6 Addon。

官方依据：[Stamp P4](https://docs.m5stack.com/en/core/Stamp-P4)、[SDIO 引脚](https://docs.m5stack.com/en/arduino/m5stampp4/wifi)、[C6 Addon 原理图](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1220/SCH_C6_Add-on_Stamp-P4_2026_03_16_15_10_59.pdf)。

P4 v1.x 与 v3.x 的硬件、固件互不兼容。`stamp_p4` 预设只支持 v1.0–v1.99；`stamp_p4_rev3` 预设支持 v3.1–v3.99。根据 esptool 实际识别选择，使用不同构建目录；不能只改预设文件后沿用旧 sdkconfig。构建工具会拒绝将另一个板型的缓存构建目录改名复用；迁移旧版配置时也需使用启用 OTA 回滚的新构建目录。

## 编译和烧录

安装并激活 **ESP-IDF 6.1**，S31 需要包含该芯片支持的工具链。依赖版本在 `main/idf_component.yml` 和 `dependencies.lock` 固定；首次编译会从官方组件仓库下载。本机使用的 IDF commit 为 `fff9895c82d744c7237be8847347bdd1b07c6643`。P4 v1.x 明确设置360MHz（v3默认400MHz不可沿用到v1）；C6采用出厂已实测的SDIO Streaming模式。六个预设共用主程序，板型参数位于各自的 sdkconfig 文件。不同目标会更新同一个 managed_components 目录，请顺序编译。

```sh
. /path/to/esp-idf/export.sh
python tools/build.py stamp_p4
# P4 v3.1及以上需另用: python tools/build.py stamp_p4_rev3
# 其他预设：python tools/build.py esp32s3 / esp32s31
# Stamp-S3Bat / DIP：python tools/build.py stamp_s3bat
# Stamp P4 v1.x板载USB-C：python tools/build.py stamp_p4_usbc
```

烧录工具须在已激活的 IDF Python 环境中运行，使用 **esptool ≥5.6.0**；本机旧版5.3.0在P4 v1.3读取固定区域失败，5.6.0通过。工具按1MiB分段备份并分别校验，最后保存整片SHA256。可加 `--backup-only --execute` 单独备份。

先用 `python -m serial.tools.list_ports` 找到目标板，`esptool read-mac` 核对身份。以下工具默认只显示计划；执行时先核对芯片、MAC、实际 Flash 容量，再备份**整个原始 Flash**，随后分区烧录。备份位于用户目录，权限0600，不装入 skill，也不上传。

```sh
python tools/flash.py --build build-stamp_p4 --port /dev/cu.usbmodemXXXX \
  --chip esp32p4 --expected-mac AA:BB:CC:DD:EE:FF --flash-size-mb 16
# 核对后用同一命令加 --execute
```

若复位后调试串口消失，按住 BOOT 再复位／重新接线，进入下载模式后重新枚举串口；不要选择电脑上另一块开发板。刷写不清除 NVS，备份旁的 JSON 包含原厂整片恢复命令。原 Flash 的 NVS 布局不兼容时，启动会报告错误并保留数据，需先备份后针对本工程重新初始化分区。

## 首次使用

热点名为 `Focus-xxxxxx`，WPA2密码固定为 **`12345678`**（8位纯数字），不再生成随机密码。连接热点后打开 `http://192.168.4.1/`，网页直接显示控制与配网，无登录页面、无网页密码。串口115200输入 `setup` 可查看同样的固定设置。扫描并保存路由器 SSID、密码。支持2.4GHz；配置持久化到 NVS。AP 始终保留，STA 连错密码时仍可回到 AP 配置；AP/STA 共用无线电，STA 换信道时热点连接可能短暂重连。

网页提供真实状态、JPEG/H264实时预览、JPEG快照、按住方向键、停止、AI跟踪开关和配网。手动云台前先关闭 AI 跟踪。普通浏览器控制每次最多1秒，持续按住会刷新；断开刷新后由设备任务发送四向 STOP。USB 失效、掉电、固件崩溃时无法保证 STOP 送达，TIME 字段本身不是已验证的硬件停止看门狗。

0.2.1 网页采用大幅预览和周围控制布局，右侧画面设置独立滚动，手机端固定顶部预览；视频右下角可全屏，并保留暂停/恢复与退出按钮。

新版另有 [画面与变焦](docs/camera-settings.md)：从相机能力中选择分辨率/帧率/编码，调整相机变焦、亮度、对比度、饱和度与锐度。未确认可写的控件禁用；切流先停止云台、验证新帧，失败时尝试恢复。页面排队成功不代表USB设置成功，以设备回读为准。对焦、曝光、白平衡、色相与防频闪也按相机实际能力提供；自动模式下禁用相关手动控制。主机名、NTP和重启见 [设备管理](docs/device-management.md)。

网页的“固件更新”可上传同板型的应用 `.bin`，显示上传、校验与重启状态；首次安装 OTA 分区仍需用 USB 烧录完整工程，之后更新只写备用应用分区。不得上传整片备份、合并镜像、bootloader 或分区表。更新保留 Wi-Fi 配置，新程序无法正常启动联网与网页时由 bootloader 回退。操作和恢复方法见 [OTA 说明](docs/ota.md)。

## 客户端接入

- 网页：`http://设备IP/`
- ONVIF Device：`http://设备IP/onvif/device_service`
- Media：`http://设备IP/onvif/media_service`
- PTZ：`http://设备IP/onvif/ptz_service`
- Imaging：`http://设备IP/onvif/imaging_service`
- RTSP：`rtsp://设备IP:8554/live`，选择 **RTP over RTSP TCP**，账号 `admin`，固定密码 `12345678`。
- JPEG：`http://设备IP/snapshot.jpg`；HTTP MJPEG：`/stream.mjpg`。

0.2.13修正H264断帧导致播放器反复重建的问题；RTSP按顺序读取缓存并使用采集时间戳，16KiB合并发送RTP数据。HTTP关闭Nagle，TCP发送缓冲32KiB、接收窗口16KiB，Wi-Fi请求关闭省电以减少视频延迟（持续视频时更耗电）。`/api/status.system`提供启动时长、复位原因及内部/PSRAM剩余内存，可区分整机重启与媒体重连。已有构建目录须在menuconfig更新TCP缓冲值；仅修改sdkconfig.defaults不会覆盖缓存配置。

0.2.15在H264视频工具栏提供“流畅优先／低延迟”，默认预留约2–3秒缓冲吸收网络抖动，可切为约0.25秒；两处预览同步并记住浏览器选择。流畅优先增加显示延迟，不改变相机模式。

视频直接转发相机的压缩帧，不在 ESP 上缩放或重编码。默认 MJPEG 1280×720，S3/S31 为640×360；自动选择相机确实提供的帧率，`KANDAO_FPS` 是期望值，实际以状态为准。原始描述符最慢可用帧率可能为24fps，因此不能把期望10fps写成实际10fps。网页预览刷新频率与相机采集帧率分别控制。

USB传输错误后可先使用网页“恢复USB相机”；恢复失败时再重连相机。超过2秒未收到帧时状态会标记视频不可用。

H264可在menuconfig启用，RTSP使用RFC6184；0.2.10网页主画面和[ONVIF客户端](docs/onvif-wasm-client.md)均可通过内置Rust/WASM封装与浏览器MediaSource播放H264，保留当前相机编码。无需外部转流服务，网页提供暂停、恢复和全屏。默认 MJPEG RTSP 使用 RFC2435，要求标准基线 JPEG、标准 Huffman 表、尺寸不超过2040；暂不提供 UDP RTP、音频、录像、精确云台角度、预置位、云台绝对移动、自动回中或 ESP 端4K全景拼接。4K电脑拍照／全景继续使用原 skill 的 Python 工具。

详细 SOAP 兼容范围、鉴权方式和检查方法见 [协议说明](docs/protocols.md) 与 [健康检查](docs/health-checkpoints.md)。管理接口为局域网明文 HTTP/RTSP，不要直接映射到公网。

## Rust/WASM ONVIF 网页客户端

WebUI下方提供[本机ONVIF客户端](docs/onvif-wasm-client.md)。预编译WASM、Rust源码和锁文件均随工程分发；普通ESP-IDF构建无需Rust。修改核心或JS后运行`python3 tools/build_onvif_wasm.py`，正常构建会核对摘要。
