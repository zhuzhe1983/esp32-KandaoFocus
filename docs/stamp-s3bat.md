# Stamp-S3Bat / Stamp-S3Bat DIP

使用原生 ESP-IDF 6.1，与 P4 网络桥共用 WebUI、AP+STA 配网、ONVIF/PTZ 和 RTSP。`stamp_s3bat` 专用于官方 S015 / S015-DIP：ESP32-S3-PICO-1-N8R8，8MB Flash、8MB Octal PSRAM、240MHz；原生2.4GHz Wi-Fi，无需 C6。

## 接线与供电

USB Host 使用 D− GPIO19、D+ GPIO20，与板载USB-C下载口共用PHY。正式程序启动Host后，电脑上的USB串口会消失，这是接口角色切换，单凭这一现象不能判断程序是否正常启动。运行日志使用UART0（TX GPIO43、RX GPIO44、115200），BTB连接器对应8/18脚，GND为14/22脚；接3.3V电平USB转串口，交叉TX/RX并共地。

Focus 通过唯一的USB口取电，Host侧VBUS需提供稳定的5V/1A，并非要求相机另接电源。若板上不能提供所需VBUS，可使用有供电输入的Host转接接口：D+/D−连接相机数据线，GND共地，VBUS由合适的5V电源提供，避免向电脑或板上电源倒灌。若使用USB Hub，必须启用并验证ESP-IDF Hub支持；默认预设未启用，不要将“带供电的直通转接线”和“USB Hub”混用。

板上外接5V输出驱动Focus的供电能力尚未验证；原理图中0.6A标注位于3.3V供电区域，不能作为5V升压上限。USB-C的CC1/CC2为5.1kΩ下拉，原设计为受电口。不能仅靠普通C口转接头或固件配置就假定它能向相机供应足够电流。本预设不自动打开升压，不改电池充电、电源按键或关机策略，`KANDAO_VBUS_GPIO=-1`。

## 编译、备份与烧录

在包含 Xtensa ESP32-S3 工具链的 ESP-IDF6.1 环境中执行：

```sh
python tools/build.py stamp_s3bat
python -m serial.tools.list_ports
python -m esptool --port /dev/cu.usbmodemXXXX --before no-reset read-mac
python tools/flash.py --build build-stamp_s3bat --port /dev/cu.usbmodemXXXX \
  --chip esp32s3 --expected-mac AA:BB:CC:DD:EE:FF --flash-size-mb 8 --before no-reset
# 核对目标后加 --execute，先整片备份再写入。
```

先保持USB接电脑，长按PWR，直到绿色指示灯亮起后松开，进入下载模式，再运行上述命令。串口名称可能变化，重新核对芯片和MAC。`--before no-reset` 保持手动进入的下载状态，避免每个备份分段都触发复位；写入后若仍停在ROM的 `waiting for download`，短按一次PWR正常启动，不要再次长按。烧录工具不清除NVS；若遇到旧分区不兼容，先保留整片备份，再有针对性处理。原固件整片恢复命令保存在私密备份旁的JSON文件中。

独立分发包 `kandao-focus-stamp-s3bat.zip` 包含 `source/` 和 `artifacts/stamp_s3bat/`。解压后可用 `source/tools/flash.py --build artifacts/stamp_s3bat ...`；传入其余相同的端口、MAC、容量参数。保留bootloader、partition_table子目录，不能把bin文件全部平铺到同一目录。

## 启动与功能

启动时经GPIO47 SCL、GPIO48 SDA，在I²C地址0x6e只读M5PM1寄存器0x00–0x06，核对设备ID0x50、型号0x20并记录硬件/软件版本、开机供电来源与电源配置。除设置读取地址外，不写PMIC寄存器；读取失败会告警并继续运行，不尝试修改电源。

连接热点 `Focus-xxxxxx`，固定密码 `12345678`，打开 `http://192.168.4.1/` 即可控制和配网，网页无密码。ONVIF/RTSP为 `admin / 12345678`。视频预设MJPEG 640×360，帧率选择相机真实支持的档位；S3 USB Full Speed吞吐有限，不能沿用P4高速USB或电脑4K采集的性能预期。

是否完成实板启动、相机枚举、视频和云台验证，以 [验证记录](validation.md) 为准。编译成功不能证明相机供电或Host接线正常。

官方依据：[产品与下载步骤](https://docs.m5stack.com/en/core/Stamp-S3Bat)、[电路图](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1222/S015-SCH_Stamp-S3BAT.pdf)、[M5PM1寄存器说明](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1207/M5PM1_Datasheet_EN.pdf)。
