# 网页更新固件

本版增加 OTA。此次首次安装仍需通过 USB 写入新分区表、引导程序、应用和全 `FF` 的 `ota_data_initial.bin`。之后可在网页“固件更新”中选择同一板型的 `kandao_bridge.bin`，通过 Wi-Fi 更新应用。网页不设密码；更新保留热点设置和已保存的路由器配置。

只上传应用 `.bin`。不要选择 ZIP、合并烧录文件、bootloader 或 partition-table。每个板型都有独立的版本后缀，例如 `0.2.0+stamp_p4_usbc`；P4 高速排针版和板载 USB-C 版即使芯片相同也不能混用，S3Bat 和通用 S3 同理。P4 v1 与 v3 的芯片版本限制也会检查。

0.2.5 起，USB 控制超时导致首次停流失败时，OTA 会尝试一次[软件 USB 恢复](usb-recovery.md)，随后重新确认停止和停流；不再默认要求拔线。恢复失败时继续拒绝写入。软件恢复不等于相机断电。

更新时先读取文件头核对应用名称、板型、芯片和芯片版本，再停止云台并暂停视频。应用分块写入未运行的 OTA 槽，不把完整文件放进 RAM。收到全部内容后，ESP-IDF 检查 ESP 映像及附加 SHA-256，本固件还检查实际映像长度，防止把附加垃圾、拼接文件或合并烧录文件当作应用。验证成功才选择下次启动槽。网页显示“上传完成”不等于新应用已正常运行；它随后请求重启，重新连接后核对版本、启动分区和 `boot_checked`。

网络中断、超时、文件不符或验证失败会结束本次更新，恢复相机并保留原启动应用。若已验证并进入“等待重启”，相机保持暂停，点击“重启并应用”即可继续。写入期间设备独占维护状态，拒绝另一个更新或 ONVIF 重启。

首次启动新 OTA 应用时，引导程序将它置为待验证状态。只有热点实际启动并具有 IP、网页路由、ONVIF 路由、OTA 路由和设备管理初始化连续三次检查正常，才调用 `esp_ota_mark_app_valid_cancel_rollback()`。相机暂时没接入、路由器未联网或互联网 NTP 暂未同步不会导致回滚。新 OTA 应用在 30 秒内未通过检查时回到上一份可启动应用；待验证期间崩溃或断电后的下一次启动也由引导程序回滚。工厂应用或已经验证过的应用允许较慢的 C6/热点冷启动，后台继续等待就绪。这里检查的是基础服务启动状态，不能证明所有相机设置、NVR 或无线稳定性都已通过实机测试。

OTA 只写应用槽及 OTA 选择信息，不更新引导程序、分区表、NVS 或相机固件，不烧写 eFuse。新布局适用于至少 8 MiB Flash：

| 名称 | 偏移 | 大小 | 用途 |
|---|---:|---:|---|
| nvs | `0x9000` | `0x6000` | 保留原配置位置 |
| phy_init | `0xf000` | `0x1000` | 射频数据 |
| factory | `0x10000` | 2 MiB | 初次 USB 安装应用 |
| otadata | `0x210000` | 8 KiB | 两扇区启动选择信息 |
| ota_0 | `0x220000` | 2 MiB | OTA 应用槽 |
| ota_1 | `0x420000` | 2 MiB | OTA 应用槽 |

## HTTP 接口

`GET /api/ota` 无需登录，返回：

```json
{
  "ok": true,
  "version": "0.2.0+stamp_p4_usbc",
  "profile": "stamp_p4_usbc",
  "running_partition": "factory",
  "boot_partition": "factory",
  "available": true,
  "rollback_enabled": true,
  "boot_pending_verify": false,
  "boot_checked": true,
  "busy": false,
  "state": "idle",
  "received": 0,
  "total": 0,
  "progress": 0,
  "error": "",
  "candidate_version": "",
  "max_image_bytes": 2097152,
  "reboot_required": false
}
```

`state` 为 `idle / preparing / receiving / verifying / ready / failed / rebooting`。`progress` 表示已收到的字节比例；必须等 `state=ready` 才表示文件验证和启动选择都已完成。`candidate_version` 仅在本次成功上传后有值，重启后以运行 `version` 为准。`available` 表示布局、板型和回滚配置允许 OTA；刚开机仍需等 `boot_checked=true`，待验证或忙碌时上传返回 409。

上传请求使用 `POST /api/ota`、`Content-Type: application/octet-stream`、`X-Focus-OTA: 1`，请求体直接为应用文件。需要确定的 Content-Length，最大 2 MiB；不支持 multipart 或 chunked 上传。总上传期限 180 秒，单次 socket 等待也有超时。响应在文件验证完成后返回，上传期间可通过另一个 HTTP 连接轮询状态。

```sh
curl --fail-with-body -H 'Content-Type: application/octet-stream' \
  -H 'X-Focus-OTA: 1' --data-binary @kandao_bridge.bin \
  http://192.168.4.1/api/ota
curl --fail-with-body -X POST -H 'X-Focus-OTA: 1' \
  http://192.168.4.1/api/reboot
```

`POST /api/reboot` 请求体必须为空，成功回复后约 750 ms 重启。网页在上传成功后自动调用它，并保留手动重启按钮以便重试。错误使用 `{ "ok": false, "error": "具体原因", ...状态字段 }`，状态码 400 为文件或参数错误，403 为来源或请求头错误，408 为中断或超时，409 为维护或首次启动验证尚未结束，413 为文件过大，415 为文件类型错误，503 为设备或资源暂不可用。

浏览器请求必须来自同一 Origin，并带自定义请求头；跨站 Fetch 和普通 HTML 表单不能触发更新。没有配置 CORS。该机制防止网页跨站请求，不作为局域网设备身份认证；按用户要求页面和 OTA 无密码，能直接访问设备的局域网客户端可调用上述接口。

## 验证方法与范围

`python3 firmware/tools/test_ota.py` 编译生产 OTA 处理器和工作线程，以原生 Flash/HTTP/任务桩注入失败，运行 ASan/UBSan 检查。覆盖错误板型（包含同芯片的错误板型）、芯片版本、应用名、安全版本、头部与正文中断、过大文件、来源限制、并发更新、共享重启互斥、运行槽保护、相机停止失败、擦写失败、完整性失败、实际长度不符、启动选择失败、资源失败、首次启动检查和回滚条件，并对两万份畸形头部做边界检查。

这些主机测试不会接触实物。ESP-IDF 的实际 Flash、SHA-256、引导程序和掉电回滚仍需在目标板上验证；不得仅凭主机测试宣称已经完成实机 OTA。官方行为依据：[ESP-IDF 6.1 OTA 文档](https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32p4/api-reference/system/ota.html)。
