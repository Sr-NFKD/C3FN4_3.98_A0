# 墨映六色 Android

支持 Android 13 及以上，独立包名 `com.sr.nfkd.yrd0400`，可与原四色 App 共存。开启蓝牙和附近设备权限，扫描并连接 YRD0400-Photo，选择图片，预览后点「上传预览图片」。两轮刷新结束后，App 会核对接收长度和 CRC32。

默认「鎏金」使用原图和 Atkinson 抖动。「质感」先应用原有 LOMO 矩阵，「色阶」直接量化，「水墨」先灰度化。六色版按当前预览上传，不加载 A1 的 R39 配方。算法来源及使用范围见[项目说明](../SOURCES.md)。

在本目录使用 JDK 25、Android SDK 37 和 Gradle wrapper 构建。

```powershell
.\gradlew.bat :app:assembleDebug :app:testDebugUnitTest :app:lintDebug
```

调试包生成在 `app/build/outputs/apk/debug/app-debug.apk`。
