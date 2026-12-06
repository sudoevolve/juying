# 创建 Android 应用

在包含 `aino.hpp` 和本目录的位置执行：

```sh
python android/create_project.py ../MyApp --package com.example.myapp --name "我的应用"
cd ../MyApp
python android/build_apk.py --doctor
python android/build_apk.py --launch
```

创建项目不需要 SDK，也不会覆盖已有目录。生成的项目可独立分发：

```text
MyApp/
├── aino.hpp
├── main.cpp
├── android/
│   ├── project.json
│   ├── build_apk.py
│   ├── CMakeLists.txt
│   └── app/
└── README.md
```

编辑 `main.cpp` 即可写界面和业务；名称、应用 ID、版本、APK 文件名和源码列表只需
修改 `android/project.json`。Java 键盘桥不需要改包名。权限和图标分别在
`android/app/AndroidManifest.xml` 与 `android/app/res/` 中配置。

构建需要 Python 3.10+、JDK 17+，以及 SDK Platform 35、Build-Tools、NDK 26+、CMake。
Android Studio 的 SDK Manager 可安装 Android 组件。脚本会查找默认安装位置，
自定义 SDK / JDK 路径分别用 `ANDROID_HOME` / `JAVA_HOME`，特定 NDK 用 `ANDROID_NDK_HOME`。
FreeType 在首次构建时下载，不需要手动编译或安装运行库。

只编译执行 `python android/build_apk.py`，产物在 `android/build/`；`--launch` 需要
连接开启 USB 调试的设备，模拟器可加 `--abi x86_64`。当前使用本机调试签名。
正式发布的 CI 从仓库 Secret `ANDROID_SIGNING_KEYSTORE_BASE64` 恢复固定签名文件，
不再为每次发布临时生成密钥；本机签名文件保存在 `~/.android/debug.keystore`，不得提交到仓库。

网络桥回归：`python tools/check_android_net.py`，使用本地 HTTP 服务检查 Referer、
状态码、重定向、中文编码、超时和并发。加 `--live` 可进一步检查五个豆瓣目录返回片名。

渲染使用 NativeActivity + aino CPU 光栅化，封面由 BitmapFactory 解码。
当前保留模糊、淡入与位移，避免页面及大背景的轻微缩放触发整屏图片重采样。
ARM64 已补上 NEON 图片与整行像素混合，`debug.aino.profile=1` 可在启动时开启真机分段日志。
共享渲染器的实测数据、复现方法与设备验证边界见 [性能报告](../docs/performance.md)。
