# 墨映 · 3.98 英寸六色墨水屏蓝牙传图（YRD0400）

ESP32-C3 / 4 MB，ESP-IDF 5.5.4，英瑞达 YRD0400NZ15-CNG-A0。开机只等待蓝牙，保留屏上的原图。传图成功后才会刷新。手机只提供传图和刷新状态，电脑可通过蓝牙更新固件。固件不运行日历、时钟、Wi-Fi、天气、相册或旧屏的 R39 波形。

## 使用

1. 沿用原板引脚，SCK 接 GPIO4，SDA 接 GPIO3，CS 接 GPIO5，BUSYN 接 GPIO10，D/C 接 GPIO6，RST 接 GPIO7。BS 接低电平。SDA 用于发数据和读温度，GPIO3 到屏幕之间需要双向通路。新屏的排线和升压外围应按厂家规格书第 6、17 页核对。
2. 已刷入六色固件的板子直接连接 `YRD0400-Photo`。旧版蓝牙板可按[蓝牙升级说明](OTA_UPDATE.md)迁移，空板用 USB 烧录。安装 [Android 版](android_app/README.md) 或导入[微信小程序](miniprogram/README.md)。设备一次接受一个连接。
3. 选图、旋转、缩放并确认预览，点击上传。100% 表示图片传完，请保持设备供电，等到提示刷新完成。传输中断后，只要板子没有重启且手机保留着同一张图片，重新连接并发送即可续传。
4. 首次可以发送[六色测试图](tests/yrd0400-check.png)。默认竖屏，预期 TOP 箭头向上，左列为黑黄蓝，右列为白红绿。实物方向、色彩、读温和刷新时间需要在具体硬件上确认。

## 构建与 USB 烧录

在 ESP-IDF 5.5.4 终端进入仓库根目录，执行以下命令。将 COM17 改为实际的设备端口。

```powershell
idf.py -B build_yrd0400 build
idf.py -B build_yrd0400 -p COM17 flash monitor
```

沿用原 4 MB 分区表。完整烧录写入 bootloader、分区表、OTA 选择数据和应用，不写旧版照片和字库分区。USB 初装应用地址为 `0x10000`。从 1.0.1 起，后续升级只需用[电脑工具](tools/yrd_ota.py)通过蓝牙发送 `YRD0400_Photo.bin`。

## 图片和驱动

- 竖屏预览为 552×768。手机顺时针转至控制器的 768×552 顺序，以 4 bpp 打包，先高半字节。黑、白、黄、红、蓝、绿对应 0、1、2、3、5、6。每张 211,968 字节。
- 安卓保留 ReinkRaster 的 redmean 选色、Atkinson 抖动、质感矩阵和水墨等风格。小程序保留蛇形 Floyd–Steinberg。六色调色板增加蓝和绿，中性灰只用黑白，避免灰底出现蓝黄杂点。不同算法的网点分布会不同。
- 接收时将有效的三位色码压入 158,976 字节 RAM。整帧 CRC32 通过后启动屏幕任务，期间拒绝改写图片。上电不自动刷新，重启后不保留 RAM 中的上传进度。
- 按厂家 YRD0400-C 示例设置 `0x27` 扫描和 48–599 行窗口，通过共用 SDA 读取片内温度。按 0–5、6–10、11–20、21–30、31–50 °C 分档，第一轮参数分别为 2、12、22、32、42，第二轮加 5。示例漏了 5 °C，本版归入首档。读数超出 0–50 °C 时中止刷新。
- 两轮各发送 105,984 字节，再分别触发 `17 A5`，观察 BUSYN 拉低并恢复高电平。第二轮完成后发送 `07 A5` 休眠。串口日志包含温度及失败阶段。

## 测试和旧版

```powershell
python tests/run_checks.py --compiler zig.exe
python -m unittest discover -s tests -p test_yrd_ota.py
node --test miniprogram/tests/checks.test.js
```

C 主机测试编译实际 BLE 命令、帧解析、压缩、驱动和 OTA 代码，模拟 GPIO、SPI、温度、BUSYN 和备用分区。Python 测试需要 Bleak，模拟蓝牙收发，不写入设备。详情见 [BLE 协议](BLE_PROTOCOL.md) 和[来源记录](SOURCES.md)。未参与构建的历史组件、旧测试和校色工具仅供旧版参考。

3.98 英寸六色版分支为 `BLE-3.98-6color`。换屏前的 A0/A1 固件、客户端和校色修改存于提交 `8d1e11d`，本地归档标签为 `archive/ble-3.98-before-yrd0400`。可用 `git show 8d1e11d:README.md` 查看旧版说明。
