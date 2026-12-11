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
