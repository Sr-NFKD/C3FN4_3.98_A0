# YRD0400 固件更新

手机界面只保留传图。电脑用 Python 和 Bleak 通过蓝牙更新 ESP32-C3 的备用应用分区。更新期间保持供电，断开手机，并先完成或取消正在传输的图片。设备沿用原项目的开放式 BLE 连接，未要求配对或固件签名，请在可信环境下使用。

## 已经广播 YRD0400-Photo 的设备

在 ESP-IDF 5.5.4 终端构建标准应用。在支持蓝牙的 Python 环境运行脚本，将示例地址替换为目标板地址。

```powershell
idf.py -B build_yrd0400 -D YRD_BLE_MIGRATION=OFF build
python -m pip install bleak
python tools/yrd_ota.py AA:BB:CC:DD:EE:FF build_yrd0400/YRD0400_Photo.bin
```

固件 1.0.1 及以后支持此流程。最初的六色 USB 版 1.0.0 没有 OTA 功能，需要先用 [USB](README.md#构建与-usb-烧录) 更新。使用发布包时直接选用 `usb/YRD0400_Photo.bin`，跳过构建。

## 首次从 3.98 英寸旧版迁移

仅适用于使用本工程 4 MB 分区表、支持 BLE OTA 且仍广播 `EPD-Calendar` 的原板。单独构建保留旧工程名的迁移镜像，版本号以 `YRD0400-` 开头。迁移后设备广播名变为 `YRD0400-Photo`，以后使用标准版即可。

```powershell
idf.py -B build_yrd_ota -D YRD_BLE_MIGRATION=ON -D "SDKCONFIG=$PWD/build_yrd_ota/sdkconfig" build
python tools/yrd_ota.py AA:BB:CC:DD:EE:FF build_yrd_ota/C3FN4_3.98_A0_BLE.bin --from-398
```

发布包内的迁移镜像为 `ota/YRD0400-1.0.1-from-398.bin`。请保留实际发送的文件，以便核对运行版本。

## 核对结果

传到 100% 后继续等待。脚本会确认设备接受 OTA_END，等待重启，并在相同地址上检查新服务、六色帧大小、启动确认状态及 ELF SHA-256 的前 8 字节。正常升级完成时显示 `VERIFIED` 和 `boot=VALID`。启动确认在蓝牙服务开始广播后执行，不触发刷屏。

发送过程中断需要从头上传。工具默认每次写入最多 244 字节，受协商 MTU 限制。如果频繁掉线，可让板子靠近蓝牙天线并加上 `--write-size 128` 重试。若已发完但未能确认重启，先用发送时的同一个文件只读核对。以下示例核对发布包里的迁移镜像。

```powershell
python tools/yrd_ota.py AA:BB:CC:DD:EE:FF ota/YRD0400-1.0.1-from-398.bin --verify
```

若使用了标准版，替换为对应标准版文件。开启回滚的引导程序在新固件未确认启动就再次重启时会尝试回退。若设备恢复广播旧名，请先排查供电和启动日志。
