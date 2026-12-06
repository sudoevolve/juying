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
set(JY_ANIME_CHECK_CORE ${JY_CORE})
list(REMOVE_ITEM JY_ANIME_CHECK_CORE src/ui.cpp)
add_executable(jyanimecheck EXCLUDE_FROM_ALL tools/anime_check.cpp ${JY_ANIME_CHECK_CORE})
target_include_directories(jyanimecheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(jyanimecheck PRIVATE /utf-8 /EHsc /W3)
endif()
if(WIN32)
    target_link_libraries(jyanimecheck PRIVATE user32 ws2_32)
else()
    target_link_libraries(jyanimecheck PRIVATE pthread)
endif()
add_executable(jyqualitycheck EXCLUDE_FROM_ALL tools/quality_check.cpp src/stream.cpp src/net_common.cpp)
target_include_directories(jyqualitycheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(jyqualitycheck PRIVATE /utf-8 /EHsc /W3)
endif()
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
# Actual shared UI capture and profiling, using an isolated data directory.
add_executable(jyuicheck EXCLUDE_FROM_ALL tools/ui_check.cpp ${JY_CORE} src/net_win.cpp)
target_include_directories(jyuicheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(jyuicheck PRIVATE AINO_RENDER_DIAGNOSTICS)
option(JY_DIAGNOSTIC_SCALAR "Disable explicit SIMD in diagnostic targets (not an ARM emulation)" OFF)
if(JY_DIAGNOSTIC_SCALAR)
    target_compile_definitions(jyuicheck PRIVATE AINO_DISABLE_SIMD)
endif()
if(MSVC)
    target_compile_options(jyuicheck PRIVATE /utf-8 /EHsc /W3)
endif()
target_link_libraries(jyuicheck PRIVATE
    user32 gdi32 ole32 oleaut32 windowscodecs winhttp shell32 advapi32 uuid dwmapi ws2_32)

# 手动运行的无窗口渲染回归/基准，避免普通打包重复编译单头实现。
add_executable(jyrendercheck EXCLUDE_FROM_ALL tools/render_check.cpp)
target_include_directories(jyrendercheck PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if(MSVC)
    target_compile_options(jyrendercheck PRIVATE /utf-8 /EHsc /W3)
endif()
target_link_libraries(jyrendercheck PRIVATE
    user32 gdi32 ole32 oleaut32 windowscodecs shell32 advapi32 uuid dwmapi)

# Optional host correctness check of the ARM64 kernels via SIMDe. Not a speed
# measurement and not shipped; the Android build uses the NDK's real arm_neon.h.
set(JY_SIMDE_INCLUDE_DIR "" CACHE PATH "Directory containing simde/arm/neon.h")
if(JY_SIMDE_INCLUDE_DIR)
    add_executable(jyrendercheck_neon EXCLUDE_FROM_ALL tools/render_check.cpp)
    target_include_directories(jyrendercheck_neon PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${JY_SIMDE_INCLUDE_DIR})
    target_compile_definitions(jyrendercheck_neon PRIVATE AINO_TEST_NEON AINO_TEST_RGBA)
    if(MSVC)
        target_compile_options(jyrendercheck_neon PRIVATE /utf-8 /EHsc /W3)
    endif()
    target_link_libraries(jyrendercheck_neon PRIVATE
        user32 gdi32 ole32 oleaut32 windowscodecs shell32 advapi32 uuid dwmapi)
endif()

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
