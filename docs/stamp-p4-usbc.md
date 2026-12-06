# Stamp P4 板载 USB-C Host

`stamp_p4_usbc` 是 Stamp P4 v1.x + C6 Addon 的独立预设，可让板载 USB-C 连接 Focus。使用 ESP-IDF6.1、360MHz、16MB Flash/32MB PSRAM，与原来的 `stamp_p4` 高速排针版本并存。此预设不适用于 P4 v3；不要只因板名相似就混刷。

## 接口和供电

P4 板载 USB-C 数据线连接 GPIO24(D−)、25(D+)。固件选择 USB 控制器1（Full Speed），运行时将 OTG 路由到内部PHY0，将USB Serial/JTAG移到GPIO26/27。只写易失软件寄存器，不烧写eFuse。串口日志改用 UART0 GPIO37(TX)/38(RX)，115200、3.3V电平；USB口被Host接管后不再提供电脑调试串口。

该口为12Mbps，默认请求MJPEG640×360，选择相机描述符中真实存在的帧率。与 `stamp_p4` 的独立高速排针40(D+)/41(D−)不同，不能按480Mbps或电脑4K采集性能使用。USB模式不会改变Type-C CC电阻和供电电路；Focus通过同一个USB连接取电，Host侧VBUS需满足设备要求（5V/1A），并非相机另有供电接口。沿用已经验证的接法；如另做供电转接，需要避免电源倒灌。默认不启用USB Hub支持，不要把Hub当作无源转接线使用。

## 编译和烧录

```sh
python tools/build.py stamp_p4_usbc
python tools/flash.py --build build-stamp_p4_usbc --port /dev/cu.usbmodemXXXX \
  --chip esp32p4 --expected-mac AA:BB:CC:DD:EE:FF --flash-size-mb 16
# 核对后加 --execute，工具先备份整片Flash再烧录。
```

该预设先加载 `sdkconfig.stamp_p4`，再加载 `sdkconfig.stamp_p4_usbc`；构建目录必须与高速版本分开，不能沿用其sdkconfig。独立分发包 `kandao-focus-stamp-p4-usbc.zip` 包含 `source/` 及 `artifacts/stamp_p4_usbc/`，解压后可用 `source/tools/flash.py --build artifacts/stamp_p4_usbc ...`。

烧录时用板载USB-C连接电脑。正式程序启动后，此口切换Host，电脑USB串口消失；需要通过真实Wi-Fi/API确认启动，不能仅凭消失判断成功。若下次刷写没有串口，按该板下载步骤以BOOT/复位进入ROM，必要时断电再接，重新核对MAC；固件没有修改eFuse。

## 检查

热点 `Focus-xxxxxx`，固定密码 `12345678`；网页 `http://192.168.4.1/` 免登录，ONVIF/RTSP仍为 `admin / 12345678`。保存过的路由器配置继续保留。`/api/status` 中 `camera.usb_host_port` 应为 `p4-usbc-fs-gpio24-25`；只表示选择的端口，实际相机仍须检查connected/control_ready/streaming与快照。

写好后，把USB-C从电脑改接Focus，保留C6和P4原来的供电连接。不能同时把相机和电脑接在同一个数据口。真实识别、取流及云台测试以 [验证记录](validation.md) 为准。

依据：[乐鑫USB引脚映射说明](https://docs.espressif.com/projects/esp-hardware-design-guidelines/en/latest/esp32p4/schematic-checklist-esp32p4.html)、[Stamp P4原理图](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1218/SCH_Stamp-P4_2026_03_16_17_23_06.pdf)，以及所用IDF6.1的 `usb_dwc_periph.c`、`usb_wrap_ll_phy_select()`。
