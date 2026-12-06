# 设备名称、时间与重启

设备管理由 `main/device.c` 实现，供网页 REST 和 ONVIF 共用。初始化顺序为 NVS、`network_start()`、`device_init()`，再启动 HTTP 等服务。`network_start()` 会同步建立 TCP/IP、事件循环及 AP/STA 网络接口；等待 C6、启动无线驱动和连接路由器仍在后台进行。

## 主机名

默认主机名为 `focus-` 加设备 MAC 后六位，例如 `focus-abc123`。`device_set_hostname()` 同时设置 AP 和 STA 的实际网络接口，再将设置写入独立的 NVS `focus_device/settings`。`device_get_hostname()` 会核对两个接口的实际读回值，不能仅凭内存中的目标值报告成功。

主机名支持一个由 ASCII 字母、数字和连字符组成的标签，长度为 **1–32 字节**，首尾必须是字母或数字。32 字节上限来自当前 ESP-IDF 的网络接口实现。空串、空格、下划线、句点、中文和超过上限的输入均会被拒绝。保留输入的大小写。

修改主机名不会修改热点 SSID、设备 UUID、Wi-Fi 名称或密码。已经连接路由器的 STA 可能要在下次 DHCP 交互时才向路由器报告新名称；本接口不强制断开连接。当前没有 mDNS 或热点 DNS 主机名解析服务，访问设备仍以实际 IP 为准。

ONVIF 对应 `GetHostname`、`SetHostname`；`FromDHCP` 固定为 `false`。不支持由 DHCP 设置主机名。

## NTP 和 UTC

默认选择 NTP，服务器为 `pool.ntp.org`。模式和服务器会保存到上述设备设置中，与 Wi-Fi 凭据分开存储。支持一个 ASCII DNS 名称或严格的点分十进制 IPv4 地址；DNS 标签最多 63 字节，总长度最多 253 字节，可以带结尾句点。不接受 URL、端口、IPv6、空格或空串；IPv4 不接受前导零、0 网段、多播及保留的高地址段。即使关闭 NTP，也需保留或提交一个有效服务器。

- `device_set_ntp(server)`：保存服务器，保持当前 Manual/NTP 模式，供 ONVIF `SetNTP` 使用。
- `device_configure_ntp(enabled, server)`：一次提交中保存模式和服务器，供网页使用。
- `device_set_time(...)`：选择 NTP 或设置 Manual UTC 时间，供 ONVIF `SetSystemDateAndTime` 使用。

STA 获取 IP 后，设备后台任务启动 SNTP。断网时停止当前客户端，重新获取 IP 后再启动。初始化和配网都不等待 DNS 或服务器响应；服务器不可达不会导致热点启动失败，也不会冒充同步成功。NTP 客户端内存分配或启动失败会通过状态报告，后台任务会重试。NTP 使用普通 SNTP，没有服务器身份验证。

时间只支持 **UTC**，读回时区为 `UTC0`，夏令时为 `false`。设置时接受 `UTC0`、`UTC` 或省略时区；其他时区及开启夏令时会返回不支持。Manual 日期必须完整且有效，范围为 2000–2099 年；会检查闰年、月日和时分秒，不接受闰秒。设置 NTP 模式时不提交 Manual 日期。

模式和服务器会跨重启保存；Manual 设置的墙上时钟不会写入 NVS，设备没有因此获得掉电走时能力。`clock_set` 仅在本次启动观察到成功的手动校时或有效 SNTP 回调后为真，不以“客户端已经启动”代替同步证据。`ntp.synced` 表示当前客户端已收到有效同步，客户端停止或重建后重新等待；`last_sync_unix` 保留本次启动最近一次实际 SNTP 回调的 UTC 时间，尚无回调时为 0。

ONVIF `GetSystemDateAndTime` 返回实际 UTC 与当前选择的模式；`GetNTP` 的 `FromDHCP` 固定为 `false`，仅返回一个手动配置的服务器。不能宣称支持 DHCP NTP、IPv6 NTP、任意时区或 DST。

## 网页状态与接口

根模块接入以下接口，沿用当前网页开放访问策略；ONVIF 保持已有协议认证策略。

| 接口 | 输入或用途 |
| --- | --- |
| `GET /api/device` | 设备实际设置、UTC、NTP 和重启状态 |
| `POST /api/device/hostname` | `{"hostname":"camera-lab"}` |
| `POST /api/device/ntp` | `{"enabled":true,"server":"pool.ntp.org"}` |

`device_status_json()` 的主要字段如下：

```json
{
  "ok": true,
  "hostname": "focus-abc123",
  "hostname_from_dhcp": false,
  "settings_persisted": true,
  "ntp": {
    "enabled": true,
    "from_dhcp": false,
    "server": "pool.ntp.org",
    "running": false,
    "synced": false,
    "last_error": "ESP_OK"
  },
  "time": {
    "mode": "NTP",
    "timezone": "UTC0",
    "daylight_savings": false,
    "clock_set": false,
    "utc_unix": 0,
    "utc": "1970-01-01T00:00:00Z",
    "last_sync_unix": 0
  },
  "reboot": {"pending": false, "last_error": "ESP_OK"}
}
```

示例展示刚启动、尚未连上路由器的状态。`running` 和 `synced` 不能互换，`settings_persisted:false` 也不能显示为已保存。配置写入失败会返回错误并尝试恢复先前的接口、客户端和时钟；恢复失败时，实际读回或状态也不能报告假成功。状态读取会在同一次设置锁中取得名称、服务器和时间模式，避免拼接不同配置版本。

## 安全重启与 OTA 协调

`device_schedule_reboot(500..10000)` 只表示后台任务已经接受请求。任务先调用 `camera_prepare_ota(10000)`，阻止新运动和设置、确认停止并关闭取流，再等待指定毫秒数，最后调用 `esp_restart()`。等待发生在后台，不占用 HTTP 控制任务；ONVIF `SystemReboot` 应回复“已安排重启”。如果相机无法安全静止，取消重启，并在 `reboot.last_error` 中暴露失败。

OTA、设备重启和设备设置提交共用原子维护门。OTA 从准备写入一直持有到失败清理或最终重启，设备管理不能在其间重启；设备设置事务期间也不能启动 OTA。维护门不会清空任何 NVS，不改热点密码，不恢复出厂，不刷写 C6。所有日志仅包含操作结果和错误码。

`network_is_ready()` 只有在收到实际 `WIFI_EVENT_AP_START`、AP 接口已启用且具有非零 IP/掩码后才返回真，不能用 `esp_wifi_start()` 返回成功代替。`device_is_ready()` 检查设备工作任务、已持久保存的设置、AP/STA 主机名实际读回，以及选用 NTP 时客户端是否已完成初始化；它不要求互联网、SNTP 回包或校时成功。两者可供 OTA 启动确认使用。

## 本地验证

在项目已下载 cJSON 组件后运行：

```sh
python3 tools/test_device.py
```

测试编译实际 `main/device.c`，以 NVS、网络接口、SNTP、任务和时钟模拟替代硬件，启用 ASan/UBSan。覆盖名称与服务器边界、实际接口读回、保存失败恢复、跨进程 NVS 读回、UTC/闰年、NTP 运行与同步的区别、初始化失败恢复、OTA 互斥、延迟重启顺序及相机静止失败取消。它不改变电脑系统时间、不访问时间服务器、不操作相机或开发板。无线、ONVIF 客户端和真实重启仍需整机验证。
