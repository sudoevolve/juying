cmake_minimum_required(VERSION 3.20)
project(juying CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # 静态链接 CRT：目标机不用装 VC 运行库
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(JY_CORE
    src/app.cpp
    src/api.cpp
    src/ui.cpp
    src/feed.cpp
    src/douban.cpp
    src/stream.cpp
    src/net_common.cpp
    src/proxy.cpp
    src/cloud.cpp
    src/cloud_auth.cpp
    src/kazumi.cpp
)

if(WIN32)
    add_executable(juying WIN32 src/main.cpp ${JY_CORE} src/net_win.cpp)
else()
    add_executable(juying src/main.cpp ${JY_CORE} src/net_linux.cpp)
endif()

target_include_directories(juying PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src)

if(MSVC)
    # 图标 + 版本信息（rc.exe 由构建脚本补齐 SDK 路径）
    target_sources(juying PRIVATE res/app.rc)
    target_compile_options(juying PRIVATE /utf-8 /EHsc /W3 /permissive-)
    # WIN32 子系统默认要 WinMain；这里仍用标准 main()，显式指定入口
    target_link_options(juying PRIVATE /ENTRY:mainCRTStartup)
    target_link_libraries(juying PRIVATE
        user32 gdi32 ole32 oleaut32 windowscodecs winhttp shell32 advapi32 uuid dwmapi ws2_32
    )
elseif(WIN32)
    target_sources(juying PRIVATE res/app.rc)
    target_compile_options(juying PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
    target_link_options(juying PRIVATE -static -static-libgcc -static-libstdc++)
    target_link_libraries(juying PRIVATE
        user32 gdi32 ole32 oleaut32 windowscodecs winhttp shell32 advapi32 uuid dwmapi ws2_32)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(X11 REQUIRED x11)
    pkg_check_modules(FREETYPE REQUIRED freetype2)
    pkg_check_modules(CURL REQUIRED libcurl)
    pkg_check_modules(PNG REQUIRED libpng)
    pkg_check_modules(JPEG REQUIRED libjpeg)
    target_compile_options(juying PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
    target_include_directories(juying PRIVATE
        ${X11_INCLUDE_DIRS} ${FREETYPE_INCLUDE_DIRS} ${CURL_INCLUDE_DIRS}
        ${PNG_INCLUDE_DIRS} ${JPEG_INCLUDE_DIRS}
    )
    target_link_directories(juying PRIVATE
        ${X11_LIBRARY_DIRS} ${FREETYPE_LIBRARY_DIRS} ${CURL_LIBRARY_DIRS}
        ${PNG_LIBRARY_DIRS} ${JPEG_LIBRARY_DIRS}
    )
    target_link_libraries(juying PRIVATE
        ${X11_LIBRARIES} ${FREETYPE_LIBRARIES} ${CURL_LIBRARIES}
        ${PNG_LIBRARIES} ${JPEG_LIBRARIES} dl pthread
    )
    install(TARGETS juying RUNTIME DESTINATION bin)
endif()

add_executable(jyversioncheck EXCLUDE_FROM_ALL tools/version_check.cpp)
target_include_directories(jyversioncheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(jyversioncheck PRIVATE /utf-8 /W3)
endif()

add_executable(jyfeedcheck EXCLUDE_FROM_ALL tools/feed_check.cpp src/feed.cpp)
target_include_directories(jyfeedcheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(jyfeedcheck PRIVATE /utf-8 /EHsc /W3)
endif()

add_executable(jydoubancheck EXCLUDE_FROM_ALL tools/douban_check.cpp src/douban.cpp)
target_include_directories(jydoubancheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(jydoubancheck PRIVATE /utf-8 /EHsc /W3)
endif()

if(WIN32)
# 手动运行的无窗口渲染回归/基准，避免普通打包重复编译单头实现。
add_executable(jyrendercheck EXCLUDE_FROM_ALL tools/render_check.cpp)
target_include_directories(jyrendercheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(MSVC)
    target_compile_options(jyrendercheck PRIVATE /utf-8 /EHsc /W3)
endif()
target_link_libraries(jyrendercheck PRIVATE
    user32 gdi32 ole32 oleaut32 windowscodecs shell32 advapi32 uuid dwmapi)

# 开发期诊断台：不走 GUI，直接跑「列表 → 详情 → 直链探活」
add_executable(jyprobe
    tools/diag.cpp
    src/api.cpp
    src/stream.cpp
    src/douban.cpp
    src/net_win.cpp
    src/net_common.cpp
)
target_include_directories(jyprobe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(jyprobe PRIVATE /utf-8 /EHsc /W3)
elseif(WIN32)
    target_link_options(jyprobe PRIVATE -static -static-libgcc -static-libstdc++)
endif()
target_link_libraries(jyprobe PRIVATE user32 gdi32 ole32 oleaut32 windowscodecs winhttp shell32 advapi32 uuid dwmapi)
endif()
