# 聚影

基于 [aino](https://github.com/sudoevolve/aino) 的 C++17 影视聚合客户端，支持 Windows、Linux 和 Android。
当前内置 aino `0.5.6-android.1`，来自上游 `Android` 分支的
[`1c8fd790163a3178228feecd0f2184cc9c653bf8`](https://github.com/sudoevolve/aino/commit/1c8fd790163a3178228feecd0f2184cc9c653bf8)。
保留聚影的渲染诊断、SIMDe 校验开关和 Android 图片路径计数；输入法 Java 桥与该提交同步。
三个平台共用 `src/` 中的业务与界面代码；宽屏使用顶部导航和多列内容，
小于 760 逻辑像素时使用底部导航与三列／四列网格。

支持苹果 CMS v10 接口、公开推荐榜单、Bangumi 新番表、Kazumi 规则与网盘接入。
应用不内置影视内容，播放地址交给本机播放器。

![深色首页](screenshots/home-dark.png)

## 界面

全部截图由当前共享 UI 渲染器生成。窄屏图为 Windows 上的手机布局预览，**不是 Android 真机截图**。
公开推荐元数据与封面来自固定快照，搜索结果、详情剧集和收藏为演示数据。
[全部截图及复现方法](screenshots/README.md)。

| 浅色首页 | 榜单 |
|---|---|
| ![浅色首页](screenshots/home.png) | ![榜单](screenshots/charts.png) |
| 搜索 | 详情与选集 |
| ![搜索](screenshots/search.png) | ![详情与选集](screenshots/detail-play.png) |
| 网盘接入 | 收藏 |
| ![网盘](screenshots/cloud.png) | ![收藏](screenshots/library.png) |
| 设置 | |
| ![设置](screenshots/settings.png) | |

<p>
  <img src="screenshots/mobile-home.png" width="260" alt="窄屏首页预览">
  <img src="screenshots/mobile-charts.png" width="260" alt="窄屏榜单预览">
  <img src="screenshots/mobile-detail.png" width="260" alt="窄屏详情预览">
</p>

另有[窄屏搜索](screenshots/mobile-search.png)、[网盘](screenshots/mobile-cloud.png)和[设置](screenshots/mobile-settings.png)。

## 功能

| 功能 | 当前行为 |
|---|---|
| 首页与频道 | 大图轮播、继续观看、热播／院线／番剧／综艺／纪录片横向片架；频道网格按需加载 |
| 聚合搜索 | 多源并发、片名与年份去重、类型筛选、精确匹配优先 |
| 榜单与动漫 | 公开推荐榜单、豆瓣高分、Bangumi 新番日历；可跨源匹配影片 |
| 详情 | 背景与海报、评分和元数据、简介、影视自动优选和手动选源、分辨率／码率／速度、剧集分组和正倒序 |
| 播放 | 直链或网页中的 m3u8 解析、master 码率选择、分片探活、失败换源，交给外部播放器 |
| 播放处理 | 可选 HLS 贴片广告过滤与播放倍速；实际能力取决于外部播放器 |
| 收藏与历史 | 本地持久化、继续播放、单条删除 |
| 网盘 | WebDAV、本地服务发现与多种网盘接入；扫码或凭据登录的支持范围以界面为准 |
| Kazumi | 动漫优先使用 7sefun／giriGiriLove，找不到或解析失败时自动回退其他片源；另支持自定义 JSON／URL 导入、启停与测试 |
| 片源管理 | 在线 TVBox 目录导入、可用性检测、过滤、启停和自定义添加 |
| 外观与更新 | 浅色／深色、响应式布局、GitHub Release 更新检查 |

## 渲染与性能

aino 在 CPU 上光栅化图片、文字、渐变、阴影和模糊。Android 使用 `NativeActivity`，
直接绘入 `ANativeWindow` 的 RGBA 缓冲后提交给系统；文字使用 `AFontMatcher` + FreeType。
界面空闲时等待事件，输入、动画或后台数据更新时重绘。

封面使用五个后台工作线程下载／解码／缩放，按显示目标像素和圆角缓存，另有压缩数据内存缓存与磁盘缓存。
Android 通过 `BitmapFactory` 解码，Windows 使用 WIC，Linux 使用 libjpeg/libpng。

本次定位到的图片热点是**转场缩放导致大图逐像素重采样，以及整张背景的逐字节交叉混合**。
已批量优化交叉混合，并移除首页背景 2.5% 与页面入场 0.8% 的轻微缩放，保留淡入、位移、视差、模糊和布局。
图片目标分辨率保持不变。

还确认了原先 x86 桌面有 SSE2 而 Android ARM64 缺少对应加速，现已补上 NEON 图片与像素行混合，
并提供默认关闭的真机分段日志。ARM64 原生库与签名 APK 已构建，实际手机帧率仍待设备验证。

共享渲染器的实测数据、原始 CSV 和复现命令见[性能报告](docs/performance.md)。
测量来自 Windows，不代表 Android 真机帧率，也不包含系统上屏开销。

已补充[连接平板后的真机定位](docs/tablet-performance.md)：修复 2.5 倍密度的封面重复采样、
改进 NEON 滚动插值并取消无输入焦点时的整帧复制。Android 前台浏览时保持屏幕常亮。

## 构建

### Windows

需要 Visual Studio 的 C++ 工具链、CMake 和 Windows SDK。

```powershell
cmake -S . -B build
cmake --build build --config Release --target juying
./build/Release/juying.exe
```

使用已配置 MSVC 环境的 Ninja 时：

```powershell
cmake -S . -B build-ninja -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-ninja
./build-ninja/juying.exe
```

渲染回归、页面诊断与截图：

```powershell
cmake --build build --config Release --target jyrendercheck jyuicheck jyversioncheck jydoubancheck jyfeedcheck
./build/Release/jyrendercheck.exe
./build/Release/jyversioncheck.exe
./build/Release/jydoubancheck.exe
./build/Release/jyfeedcheck.exe
python -m pip install Pillow
python tools/capture_ui.py --skip-build
```

`jyrendercheck` 检查 DPI、透明边缘、裁剪、位移、缩放、旋转、动画续帧及交叉混合；
图片结果与标量参考实现逐像素对比，通道误差最多 1/255，交叉混合要求逐字节一致。
`jyuicheck` 使用真实页面与封面缓存执行分项计时和对照实验。

### Linux（X11）

```sh
sudo apt install build-essential cmake ninja-build pkg-config \
    libx11-dev libfreetype-dev libfontconfig1-dev libcurl4-openssl-dev libjpeg-dev libpng-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/juying
```

打包：`bash packaging/linux/make_deb.sh 0.2.5 build/juying dist`，需要 `dpkg-deb`。

### Android（arm64）

需要 Python 3.10+、JDK 17+、SDK Platform 35、Build-Tools、NDK 26+ 和 CMake。

```powershell
$env:JAVA_HOME = "你的 JDK 路径"
$env:ANDROID_HOME = "你的 Android SDK 路径"
python android/build_apk.py --doctor
python android/build_apk.py
```

产物为 `android/build/juying.apk`。首次构建下载并校验 FreeType 2.13.3 源码；
无 Gradle，使用 aapt2、d8 和 apksigner 打包。`--launch` 可安装启动，模拟器可指定 `--abi x86_64`。
[Android 工程说明](android/README.md)。

`.github/workflows/release.yml` 在推送 `v*` 标签时构建 Windows 安装器、Debian 包和 APK 并发布到 Releases；
手动触发只产出构件。Windows 本地打包：

```powershell
python tools/make_installer.py --exe build/Release/juying.exe --out dist
```

## 使用与数据

- 首页顶部频道或手机底部导航进入榜单、搜索、网盘、收藏；在「我的」中可进入设置。
- 点击海报查看详情，选择线路和剧集播放；滚动列表按需加载后续内容。
- 设置中调整主题、广告过滤、倍速、播放器路径、片源和 Kazumi 规则。
- Windows 可用 `$env:JUYING_SIZE="390x844"` 启动窄屏布局预览。
- 桌面自动探测 PotPlayer／VLC／mpv；Android 使用 `ACTION_VIEW` + `video/*`。

Windows 数据位于 `%LOCALAPPDATA%\JuYing`，Linux 位于平台用户数据目录，
Android 位于应用内部目录（`ANativeActivity::internalDataPath`）。配置、收藏、历史、网盘与规则分别持久化。
截图与性能工具使用独立的 `build/ui-data`，不读取个人配置。

默认在线源目录为 `https://tvbox.clbug.com/user.php`，仅导入可识别的接口，过滤不适用的规则和成人源。

## 主要目录

| 路径 | 用途 |
|---|---|
| `aino.hpp` | 跨平台窗口、输入与 CPU 渲染 |
| `src/main.cpp` | 桌面／Android 入口 |
| `src/ui.cpp`、`src/ui.h` | 共享界面与交互状态 |
| `src/app.cpp`、`src/app.h` | 状态、后台任务、封面缓存与持久化 |
| `src/net_*.cpp` | 平台网络、图像解码、外部播放器 |
| `src/api.*`、`src/feed.*`、`src/douban.*` | 采集接口、源目录、推荐与日历 |
| `src/stream.cpp`、`src/proxy.*` | 播放地址解析与 HLS 处理 |
| `src/cloud*`、`src/kazumi.*` | 网盘、授权与番剧规则 |
| `tools/` | 诊断、回归、性能与截图工具 |
| `android/`、`packaging/` | 平台构建与打包 |

## 边界

- 不内嵌视频解码；播放效果和格式支持取决于本机播放器。
- 第三方接口和直链可能失效、限流或返回播放网页，客户端会解析和探活，无法保证所有源可用。
- Android 真机的渲染性能、键盘桥和网盘授权仍需设备验证；本次性能数据来自 Windows。
- Android 暂无剪贴板接入，「复制链接」会退化成提示。

采集接口、封面和片源由第三方提供，本项目不存储或分发视频内容；请遵守所在地要求。
