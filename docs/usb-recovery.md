# USB 相机软件恢复

0.2.5 起，网页“云台控制”区域的“恢复 USB 相机”按钮可关闭并重新启用 USB Host 根端口，让相机走断连、清理、重新枚举流程。ESP32 和 Wi-Fi 不重启，网页仍可读取状态。

恢复先拒绝新运动/设置；正常相机会先尝试关闭跟踪并发送 STOP。超时故障时不再把 STOP 当成成功，而是断开数据端口，由原控制/视频任务处理取消回调和关闭设备。只有旧控制传输回调、视频流和 Host 设备引用都清理完，才启用端口。不会释放仍在使用的传输内存，也不会重放原来的移动。跟踪状态以相机重新读取的值为准，恢复操作不自动恢复之前的跟踪。

清理超时会保留隔离状态；可再次尝试恢复，网页仍可用。返回成功只表示端口恢复流程已完成：没有接相机时显示“等待相机连接”；只有相机报告有效帧才显示视频恢复。整个操作最多约12秒，主机请求建议至少16秒超时。

这不是相机断电重启。当前 Stamp P4 USB-C 配置没有软件控制5V VBUS的开关，Focus 仍通过同一个USB口取电。软件断连可取消主机侧超时状态并重新枚举，但不保证能重启已经卡死的相机内部固件；真正需要掉电的故障仍可能要物理拔插。不要求相机具有第二个供电接口，不改变原先可用的接线。

## HTTP 与 Python

无需登录，`POST /api/camera/recover`，空请求体，必须带 `X-Focus-USB: 1`。浏览器须同源，无 CORS。与 OTA、重启和设备配置共用维护锁，同时只允许一项维护操作；并发请求返回409。失败返回503及实际相机状态；成功返回 `{ "ok": true, "camera": ... }`。只在可信局域网使用。

```sh
curl --fail-with-body -X POST -H 'X-Focus-USB: 1' \
  http://192.168.4.1/api/camera/recover
python3 <skill>/scripts/focus_net.py --host 192.168.4.1 recover-usb --execute
```

`GET /api/status` 的 `camera.usb` 新增 `recovering`、`isolated`、`recovery_state`、`recovery_error`、`recoveries`。恢复阶段为 stopping / disconnecting / reenumerating，完成后为 streaming / control_ready / waiting_for_camera；清理失败为 isolated，端口已启用但未完成相机初始化则为 failed。最后一次阶段只作诊断；相机后续是否在线仍看 connected / control_ready / streaming。

OTA 的首次停流失败时自动进行一次软件恢复，再执行原来的停流和停止确认。仍未确认安全状态就拒绝更新，不绕过检查直接写 Flash。旧固件不含此路径，无法通过调用新接口远程补上；需要先安装本版。

依据：[Espressif USB Host 文档](https://docs.espressif.com/projects/esp-usb/en/latest/esp32p4/usb_host.html)及工程锁定的USB组件1.6.1源码。该SDK没有应用级传输超时自动取消，因而不能在超时后直接释放并重用请求内存。
