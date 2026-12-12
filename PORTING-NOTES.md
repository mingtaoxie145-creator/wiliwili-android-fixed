# wiliwili-android-fixed

[wiliwili](https://github.com/xfangfang/wiliwili)（第三方 Bilibili 客户端）Android 端的**可运行修复版**。

这个仓库不是从零开始的移植，而是修好了上游 Android 移植「编译得出来但装上就跑不起来 / 跑起来登不上」的几个问题，并把构建流程整理成在 Windows 上也能复现。

> **English summary**: A fixed fork of the Android port of wiliwili, a third-party Bilibili client. Upstream produced an APK that crashed on launch (`dlopen` of `libmpv.so` fails because the NDK's `libc++_shared.so` is too old for the prebuilt libmpv) and only built inside its own Linux CI image. This fork fixes the libc++ mismatch, makes the build work on Windows, and ships a verified universal APK. Licensed GPL-3.0, same as upstream.

---

## 基于什么项目（署名）

本仓库的**全部**代码来自下面这些上游项目，本次仅做了修复性改动（见下一节）。原始版权归各作者所有，遵循 GPL-3.0。

| 层级 | 项目 | 作者 | 许可证 | 说明 |
|---|---|---|---|---|
| 原始应用 | [xfangfang/wiliwili](https://github.com/xfangfang/wiliwili) | [xfangfang](https://github.com/xfangfang) | **GPL-3.0** | Bilibili 客户端主体（C++17 / borealis / mpv） |
| Android 移植（**本仓库基线**） | [Tenwang318/wiliwili-android](https://github.com/Tenwang318/wiliwili-android) | [Tenwang318](https://github.com/Tenwang318) | **GPL-3.0** | SDL2 + NDK 的 Android 后端、Gradle 工程、CI |
| UI 框架 | [xfangfang/borealis](https://github.com/xfangfang/borealis) | xfangfang | Apache-2.0 | 子模块 `library/borealis` |
| 播放核心（预编译） | [jarnedemeulemeester/libmpv-android](https://github.com/jarnedemeulemeester/libmpv-android) | jarnedemeulemeester | GPL-2.0-or-later | `libmpv-release.aar` v1.0.0（mpv 0.41 + FFmpeg） |
| 其他子模块 | cpr / OpenCC / lunasvg / mongoose / pystring / libpdr / QR-Code-generator / MemoryModule | 各自作者 | 见各子模块 LICENSE | 均为上游原始子模块 |
| 本次修复 | 本仓库的提交 | mingtaoxie145-creator | **GPL-3.0** | 见下节 |

**许可证**：本仓库整体沿用 **GPL-3.0**（见 `LICENSE`），与上游一致。分发本仓库或其二进制产物时，必须保留同样的许可与署名。

基础提交：`3c1fadd`（Tenwang318/wiliwili-android `main`，"CI: extract libmpv for armeabi-v7a too"）。

---

## 这个 fork 修了什么

### 1. 启动崩溃：libmpv 与新 libc++ 符号不匹配（**关键修复**）

现象：装上打开即弹 SDL Error 窗口：

```
dlopen failed: cannot locate symbol
"_ZNSt6__ndk127__from_chars_floating_pointIfEENS_19__from_chars_resultIT_EEPKcS5_NS_12chars_formatE"
referenced by ".../lib/arm64/libmpv.so"
```

诊断：

- `android-project/app/libs/<abi>/libmpv.so` 来自 `libmpv-android` v1.0.0，其 `.comment` 段显示由 **clang 21** 的 NDK 编译；
- 本项目锁定 **NDK r26（clang 17）**，其 `libc++_shared.so` 里**没有** `std::__ndk1::__from_chars_floating_point<float/double>`；
- `.ci/prepare_mpv.sh` 明确排除了 AAR 自带的 `libc++_shared.so`（"comes from our own NDK build"），于是运行时就是那个太旧的 libc++。

修复：用新版 NDK 的 `libc++_shared.so` 替换 NDK r26 里的对应文件（其余部分继续用 r26 编译，因为 SDL 2.28 依赖 r27 已移除的 `ALooper_pollAll`）。

脚本：`scripts/patch-libcxx-from-ndk.ps1`

静态验证（三个 ABI 全部通过）：

| 检查 | 结果 |
|---|---|
| 我们所有库引用的 libc++ 符号（`libwiliwili` 149 + `libSDL2` 1 + `libmpv` 4）是否被新 libc++ 提供 | **153/153**，0 缺失 |
| 新 `libc++_shared.so` 依赖的系统符号 vs NDK API-26 存根库 | 三个 ABI 均 **0 缺失** |
| 真机/模拟器运行时 | 模拟器 logcat 显示 `libmpv.so ... ok`，不再崩溃 |

### 2. 没有 pkg-config 的机器无法配置

上游把 libmpv 通过生成的 `mpv.pc` + `pkg_search_module(MPV REQUIRED mpv)` 引入，要求构建机上存在 `pkg-config` 可执行文件（Linux CI 自带，Windows 没有）。

修复：`CMakeLists.txt` 的 Android 分支在 `PLATFORM_ANDROID` 下跳过 PkgConfig，改由 `android-project/app/jni/CMakeLists.txt` 直接预置等价缓存变量（`MPV_VERSION` / `MPV_INCLUDE_DIRS` / `MPV_LIBRARY_DIRS` / `MPV_STATIC_LIBRARIES`）。

### 3. 构建期下载依赖不稳定

cpr 的 curl/mbedtls/zlib 与 libpdr 的 mongoose/tinyxml2 都靠 `FetchContent` 在 configure 阶段联网拉取，在国内网络下经常失败。

修复：新增可选缓存变量 `-DWILIWILI_PREFETCH_DIR=<dir>`，指向事先解包好的目录即可完全离线（目录内需包含 `mbedtls-3.5.2`、`curl-8.4.0`、`zlib-ng-2.0.6`、`mongoose-7.14`、`tinyxml2-10.0.0`）。不传该变量时行为与上游一致。

### 4. Windows 上 `libromfs-generator` 检查失败

borealis 的 `toolchain.cmake` 检查 `EXISTS "<path>/libromfs-generator"`（无扩展名），而 Windows 上产物是 `libromfs-generator.exe`，于是 configure 直接 `FATAL_ERROR`。

修复：`LIBROMFS_PREBUILT_GENERATOR` 指向 `.exe`。

宿主工具的构建方式也换掉了（上游用 bash 脚本）：

```powershell
# 任意 Windows C++ 编译器均可，示例用 llvm-mingw
g++ -std=c++20 -O2 -static -Iinclude source/main.cpp -o libromfs-generator.exe
# 源码位置: library/borealis/library/lib/libromfs/generator
```

### 5. build-tools 版本

`app/build.gradle` 显式指定 `buildToolsVersion "35.0.1"`。上游依赖 CI 镜像里的默认版本（33.0.1），本机只装了 35.x。

### 6. 部分视频没有声音（杜比全景声 / 音轨回退）

现象：某些视频打开后画面正常但完全没声音；在播放设置里改一下「音质」后，有的视频恢复声音，有的依旧没有。

原因（已核实）：仓库使用的预编译 `libmpv.so` 里**没有 AC-4 解码器**——在 so 里能查到 `ac3`、`eac3`、`flac`、`aac`、`opus`，但**查不到 `ac4`**。而 B 站 API 的 `dash.dolby.type == 2` 正是「杜比全景声」（AC-4 编码）：

- 用户音质选到「杜比」且该视频是全景声时，选择器会优先挑这条轨 → mpv 解不出来 → 整段静音，且不会自动换轨；
- 换音质之所以有时"能救回来"，是因为换音质重新拉了一次 playurl 并重新选轨，正好绕开了那条坏轨。

修复（`wiliwili/source/activity/player_base_activity.cpp`）：

- `pickDolby()` 遇到 `dolby_type == 2`（全景声/AC-4）**直接跳过**，回退链落到 E-AC-3（普通杜比）或 AAC；
  普通杜比 `dolby_type == 1` 是 E-AC-3，可以正常解码，保持可用。
- `pickFirstAvailableStandard()` 在常规 AAC 轨（30280/30232/30216）都取不到时，优先挑**非杜比、非无损**的音轨，
  不再无脑取 `dash.audio[0]`。

### 7. 「用着用着就断网」

这是两个独立的 5 秒超时叠加造成的，都不是网络真的断了：

**(a) API 请求总超时只有 5 秒。** `wiliwili/source/utils/config_helper.cpp` 里启动时执行：

```cpp
BILI::setHttpTimeout(getSettingItem(SettingItem::HTTP_TIMEOUT, 5000));   // 默认 5000ms
```

移动网络下 DNS + TLS 握手 + 首字节经常就超过 5 秒，于是每个请求都被判死，界面上就是
`Connection timed out after 5001 milliseconds`（截图为证），表现为"切页没数据、像断网"。
现在 Android 上默认改成 **15 秒总超时 / 8 秒连接超时**（其他平台不变）。

**(b) mpv 的网络流超时只有 5 秒，而且 demuxer 缓存被整个关掉。**
`video_view.cpp` 的 `genExtraUrlParam()` 对所有平台都写 `network-timeout=5`（原本是给 Switch 掌机调的），
`mpv_core.cpp` 里 `INMEMORY_CACHE` 默认 0 又导致 `cache=no`。于是任何一次 5 秒的卡顿都会让 mpv
直接断开流：音频流先断 =「画面在动但没声音」，视频流断开 =「卡住、像断网」。

Android 上改为：

- `network-timeout=30`
- `cache=yes` + `cache-pause=yes` + `demuxer-max-bytes=48MiB`
- `stream-lavf-o=reconnect=1,reconnect_delay_max=5`（让 ffmpeg 的 HTTP 层自动重连）

**(c) 顺带加固 HTTP 层**（`wiliwili/include/api/bilibili/util/http.hpp`）：传输层失败或 5xx 时自动重试
（GET 2 次 / POST 1 次），并开启 TCP keepalive，减少切网/休眠后的整页失败。

### 8. 挖孔屏黑边 / UI 没铺满

现象：横屏进入后左侧（挖孔摄像头那一边）有一条黑边，底部系统栏区域也是黑的，界面没有铺满整屏。

原因有两个，都是 Android 的默认窗口行为：

1. 应用没有声明在**挖孔区域**内绘制，系统会把内容限制在摄像头之外（`layoutInDisplayCutoutMode` 默认为
   `default`，横屏时会让出整条短边）；
2. 窗口默认**为系统栏让位**（`decorFitsSystemWindows = true`），底部导航栏区域因此留黑。

修复：

- `res/values/styles.xml`：主题改为继承 `Theme.NoTitleBar.Fullscreen` 并设置黑色 windowBackground；
- 新增 `res/values-v28/styles.xml`：追加 `android:windowLayoutInDisplayCutoutMode = shortEdges`；
- `AndroidManifest.xml`：应用主题指向 `@style/AppTheme`，并加 `android:resizeableActivity="true"`
  （避免大屏/多窗口下被系统按固定比例加黑边）；
- `WiliwiliActivity.java`：`onCreate` 里前后各调用一次 `applyFullscreenWindow()` ——
  API 28+ 设置 `LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES`，API 30+ 设置
  `setDecorFitsSystemWindows(false)` 并用 `WindowInsetsController` 隐藏系统栏。

---

## 新增功能：精选 / 刷视频（本 fork 特有）

模仿 B 站 PC 客户端「精选」：进入后全屏播放推荐流，用**十字键 / 左右摇杆上下**切换视频，
播完自动下一个。

| 项目 | 说明 |
|---|---|
| 入口 | 左侧栏**第二位**（新图标 `ico-feed.svg` / `ico-feed-activate.svg`） |
| 数据 | `Api::Recommend`，`feed_version = CLIENT_SELECTED`（即客户端「精选」流），自动过滤广告卡片 |
| 播放 | `BilibiliClient::get_video_url(bvid, cid, 80)` → 取最高码率视频流 + 优先 AAC 音轨（跳过 AC-4 全景声） |
| 切换 | `registerTabAction` 绑定 `BUTTON_NAV_UP` / `BUTTON_NAV_DOWN`；borealis 的 `sdl_input.cpp` 已把左/右摇杆方向映射到 `BUTTON_NAV_*`，所以手柄十字键与摇杆都能用 |
| 连播 | 订阅 `MPV_E` 的 `END_OF_FILE` → 自动切下一个；快到头时预取下一页（每页 10 条） |
| 浮层 | 左下角：标题 / UP 主 / 时长 / 播放量 / 弹幕数；右上角：`当前序号 / 总数` |

新增文件：

```
wiliwili/include/fragment/feed_tab.hpp
wiliwili/source/fragment/feed_tab.cpp
resources/xml/fragment/feed_tab.xml
resources/svg/ico-feed.svg
resources/svg/ico-feed-activate.svg
```

改动：`resources/xml/activity/main.xml`（插入第二个 Tab 与图标）、
`wiliwili/source/utils/register_helper.cpp`（注册 `FeedTab` XML 视图）。

---

## 构建（Windows，已实测）

### 环境

| 组件 | 版本 |
|---|---|
| JDK | 17（Gradle 8.1.1 不支持 21+） |
| Android SDK Platform | android-34 |
| Build Tools | 35.0.1 |
| NDK | 26.1.10909125（并打上 libc++ 补丁） |
| CMake | 3.22.1（AGP 要求，随 SDK 安装） |
| Gradle | 8.1.1（wrapper 已固定） |
| 宿主编译器 | 任意能编 C++20 的（脚本用 llvm-mingw） |

### 步骤

```powershell
# 1. 子模块（SDL/glfw 是 borealis 的嵌套子模块）
git submodule update --init --recursive

# 2. libmpv 的 .so 与头文件
bash .ci/prepare_mpv.sh          # Linux/macOS/Git Bash
# Windows 等价做法：解压 libmpv-release.aar 到 android-project/app/libs/<abi>/
#                  （跳过 libc++_shared.so、libplayer.so）
#                  并把 mpv v0.41.0 的 include/mpv 放到 mpv-deps/include/mpv

# 3. 宿主编译 libromfs-generator.exe（见上一节）

# 4. 修 libc++（关键）
.\scripts\patch-libcxx-from-ndk.ps1 `
    -NdkDir "$env:ANDROID_HOME\ndk\26.1.10909125" `
    -NewerNdkZip G:\dl\android-ndk-r30-windows.zip

# 5. 签名用 keystore（与上游 CI 一致，口令为公开的 wiliwili）
keytool -genkeypair -v -keystore android-project/app/wiliwili.jks -storetype JKS `
  -storepass wiliwili -keypass wiliwili -alias wiliwili `
  -keyalg RSA -keysize 2048 -validity 10000 `
  -dname "CN=wiliwili-android, OU=wiliwili, O=wiliwili, L=NA, S=NA, C=CN"

# 6. 构建
$env:JAVA_HOME = "<jdk17>"
cd android-project
gradlew.bat assembleRelease --no-daemon
# 产物: app/build/outputs/apk/release/app-release.apk
```

若网络不稳定，把解包好的依赖目录传给 CMake（在 `app/build.gradle` 的 `externalNativeBuild.cmake.arguments` 里追加）：

```
"-DWILIWILI_PREFETCH_DIR=G:/deps"
```

### 产物验证（本仓库发布的 APK）

| 项目 | 值 |
|---|---|
| 包名 / 版本 | `cn.xfangfang.wiliwili` v1.6.0（versionCode 10600） |
| minSdk / targetSdk | 26 / 34 |
| ABI | arm64-v8a、armeabi-v7a、x86_64（每个 11 个 .so） |
| 16KB 页对齐 | arm64/x86_64 的 LOAD 段 `align=0x4000` |
| 签名 | 自建测试证书 `CN=wiliwili-android` |
| SHA-256 | 见 Release 说明 |

已在 x86_64 模拟器（Android 16 / API 36）实际安装启动，界面渲染正常，`libmpv.so` 加载成功，B 站接口可正常请求。

---

## 已知限制

- **签名**是自建测试证书，不是官方发布签名；换版本需保证同签才能覆盖安装。
- **未做大规模真机测试**：仅在 x86_64 模拟器 + 一台 arm64 真机上验证过启动与登录。
- 上游未实现的问题（例如部分硬件解码路径、投屏）本仓库**未**改动。
- APK 内含 mpv/FFmpeg（GPL），体积约 74 MB；三个 ABI 全含。只想要单 ABI 可改 `abiFilters`。

---

## 许可证

GPL-3.0，见 [`LICENSE`](LICENSE)。本项目是 wiliwili 的衍生作品，必须同样以 GPL-3.0 分发；二次分发请保留上述署名表格。
