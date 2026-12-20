# Depth Video Player

Meta Quest 3／3S 的開源 2D→3D 影片播放器。影片在頭顯上即時估算深度（MiDaS，GPU 約 27 ms／幀），用每眼各自位移的方式（Meta 風格 DIBR）產生立體感，不需要電腦、不上傳雲端。

An open-source 2D-to-3D video player for Meta Quest 3/3S: on-device depth (MiDaS on the GPU) and per-eye stereo, no PC, no cloud.

## 功能

- **即時 2D→3D**：任何一般影片都能變成立體，深度強度、焦點、平滑度可調。
- **3D／VR 格式**：左右（SBS）、上下（TB）、VR180、360°（單眼／上下／左右），會依檔名（`_180_sbs`、`_360_tb`、`3d_sbs`…）和畫面比例自動判斷。
- **大螢幕懸浮在真實空間**：無邊框、邊緣羽化，可改為曲面，可調整環境（passthrough）亮度。
- **影片庫**：自動列出頭顯裡的所有影片（Movies、Download、DCIM…）。
- **拇指微手勢操作**，也可以用手部射線捏合或控制器。
- **四種語言**：English、日本語、한국어、繁體中文，預設跟隨系統，可在設定中切換。

## 操作

| 拇指微手勢 | 影片庫 | 播放中 |
|---|---|---|
| 左滑／右滑 | 選擇往左／往右 | 倒退／快轉 5 秒 |
| 前推／後拉 | 選擇往上／往下 | 畫面推遠／拉近（VR 影片：視野寬／窄） |
| 點一下 | 播放 | 暫停／播放 |

- 點畫面：顯示／隱藏播放列。雙擊左側三分之一倒退 5 秒、右側快轉 5 秒、中間暫停。
- 畫面下方橫桿：拖動移動畫面；左邊 ⋯ 是選單（曲面、環境亮度、旋轉、調整、回到影片庫），右邊 ✕ 回到影片庫。
- 雙手捏住畫面可以縮放。
- VR180／360：沒有視窗橫桿；暫停時前方會出現拖曳圓點，捏住拖動，或對準後把拇指貼在食指側邊再移動手，都能轉動視角。
- 設定（影片庫右上角齒輪，或 ⋯ 選單）：語言、開源專案與 Ko-fi 的 QR code 與連結。

## 建置

需要 Android Studio（或 Android SDK 36、NDK 28.1、CMake 3.22）。

```bash
./gradlew assembleDebug
adb install -g app/build/outputs/apk/debug/app-debug.apk
```

用 adb 側載時請加 `-g`，否則 Android 14 不會給影片讀取權限，影片庫會是空的。

## 架構

- `app/src/main/cpp/`：OpenXR 繪製迴圈（`xr_app.cpp`）、立體著色器與螢幕（`renderer.cpp`）、深度貼圖與時間平滑（`depth_stage.cpp`）。
- `app/src/main/kotlin/com/depthvideo/`：`Player.kt`（播放狀態與手勢）、`Library.kt`（影片庫）、`NativeVideo.kt`（MediaPlayer 硬體解碼）、`DepthEngine.kt`（LiteRT GPU 推論）、`Panels.kt`（播放列、調整面板、⋯ 選單）。

## 支持

免費使用。喜歡的話可以在 [Ko-fi](https://ko-fi.com/pttangent) 請我喝杯咖啡 ☕

Free to use. If you enjoy it, you can [buy me a coffee on Ko-fi](https://ko-fi.com/pttangent).

## 授權

MIT，見 [LICENSE](LICENSE)。深度模型與其他第三方元件見 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
