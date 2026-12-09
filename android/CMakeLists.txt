# =============================================================================
#  aino Android 打包工程（NativeActivity，无 Gradle）
#
#  产物：libmain.so（ARM64）
#    - project.json 的 sources     应用源码，其中恰好一处定义 AINO_IMPLEMENTATION
#    - FreeType                     构建时下载（见下），字形光栅化
#
#  FreeType 不入仓库：默认用 FetchContent 在首次配置时下载官方源码包
#  （下载后缓存在 build 目录，之后的离线构建不再联网）。两种替代方式：
#    -DAINO_FREETYPE_URL=<url>  换下载源（默认 Savannah）
#    -DAINO_FREETYPE_DIR=<path> 指向已解压的源码目录，完全离线构建
#
#  由 android/build_apk.py 驱动；一般不手工调用 cmake。
# =============================================================================
cmake_minimum_required(VERSION 3.22)
project(aino_android C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

set(AINO_ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
file(READ "${CMAKE_CURRENT_LIST_DIR}/project.json" AINO_APP_CONFIG)
string(JSON AINO_SOURCE_COUNT LENGTH "${AINO_APP_CONFIG}" sources)
if(AINO_SOURCE_COUNT LESS 1)
    message(FATAL_ERROR "project.json 的 sources 不能为空")
endif()
math(EXPR AINO_SOURCE_LAST "${AINO_SOURCE_COUNT} - 1")
foreach(index RANGE ${AINO_SOURCE_LAST})
    string(JSON source GET "${AINO_APP_CONFIG}" sources ${index})
    list(APPEND AINO_APP_SOURCES "${AINO_ROOT}/${source}")
endforeach()

# ---- 获取 FreeType 源码（2.13.3，FTL 许可）----
set(AINO_FREETYPE_URL "https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.gz"
    CACHE STRING "FreeType 源码包地址")
if(DEFINED AINO_FREETYPE_DIR AND EXISTS "${AINO_FREETYPE_DIR}/include/ft2build.h")
    file(TO_CMAKE_PATH "${AINO_FREETYPE_DIR}" FT_SOURCE_DIR)
    message(STATUS "FreeType: 使用本地源码 ${FT_SOURCE_DIR}")
else()
    include(FetchContent)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    if(POLICY CMP0169)
        # 仅取源码并编译下方的精简模块，不创建上游的完整 FreeType 目标。
        cmake_policy(SET CMP0169 OLD)
    endif()
    FetchContent_Declare(freetype
        URL ${AINO_FREETYPE_URL}
        URL_HASH SHA256=5c3a8e78f7b24c20b25b54ee575d6daa40007a5f4eea2845861c3409b3021747)
    FetchContent_GetProperties(freetype)
    if(NOT freetype_POPULATED)
        FetchContent_Populate(freetype)
    endif()
    set(FT_SOURCE_DIR "${freetype_SOURCE_DIR}")
    message(STATUS "FreeType: 下载自 ${AINO_FREETYPE_URL} → ${FT_SOURCE_DIR}")
endif()

set(JY_CORE
    ${AINO_ROOT}/src/net_common.cpp
    ${AINO_ROOT}/src/proxy.cpp
    ${AINO_ROOT}/src/cloud.cpp
    ${AINO_ROOT}/src/cloud_auth.cpp
    ${AINO_ROOT}/src/kazumi.cpp
)
list(APPEND AINO_APP_SOURCES ${JY_CORE})
list(REMOVE_DUPLICATES AINO_APP_SOURCES)
add_library(main SHARED
    ${AINO_APP_SOURCES}
    # FreeType 最小闭包：base 拼合层 + TT/CFF/SFNT/灰度光栅/PS 名称
    # （CFF 必需：AOSP 的 NotoSansCJK.ttc 是 CFF 轮廓，缺了中文变豆腐）
    ${FT_SOURCE_DIR}/src/base/ftbase.c
    ${FT_SOURCE_DIR}/src/base/ftsystem.c
    ${FT_SOURCE_DIR}/src/base/ftinit.c
    ${FT_SOURCE_DIR}/src/base/ftdebug.c
    ${FT_SOURCE_DIR}/src/base/ftbitmap.c
    ${FT_SOURCE_DIR}/src/base/ftmm.c
    ${FT_SOURCE_DIR}/src/sfnt/sfnt.c
    ${FT_SOURCE_DIR}/src/truetype/truetype.c
    ${FT_SOURCE_DIR}/src/cff/cff.c
    ${FT_SOURCE_DIR}/src/psaux/psaux.c
    ${FT_SOURCE_DIR}/src/pshinter/pshinter.c
    ${FT_SOURCE_DIR}/src/smooth/smooth.c
    ${FT_SOURCE_DIR}/src/psnames/psnames.c
)

target_include_directories(main PRIVATE
    ${AINO_ROOT}
    ${FT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_LIST_DIR}/app    # ftmodule_android.h / ftoptions_android.h
)

target_compile_definitions(main PRIVATE
    # FreeType：注册精简模块集（truetype/cff/sfnt/psnames/pshinter/psaux/smooth），
    # 关掉外部压缩库。CFF 必须保留：AOSP 的 NotoSansCJK.ttc 是 CFF 轮廓
    FT2_BUILD_LIBRARY
    FT_CONFIG_MODULES_H="ftmodule_android.h"
    FT_CONFIG_OPTIONS_H="ftoptions_android.h"
)

# aino 需要：libandroid（ANativeWindow / AFontMatcher / AConfiguration）、liblog
find_library(ANDROID_LIB android)
find_library(LOG_LIB log)
target_link_libraries(main PRIVATE ${ANDROID_LIB} ${LOG_LIB} ${CMAKE_DL_LIBS})

# Release 下去符号减体积
target_link_options(main PRIVATE -Os -s)

# Device-only input regression; excluded from APK builds.
add_executable(jytouchcheck EXCLUDE_FROM_ALL ${AINO_ROOT}/tools/android_touch_check.cpp)
target_include_directories(jytouchcheck PRIVATE ${AINO_ROOT} ${FT_SOURCE_DIR}/include)
target_compile_options(jytouchcheck PRIVATE -ffunction-sections -fdata-sections)
target_link_options(jytouchcheck PRIVATE -Wl,--gc-sections)
target_link_libraries(jytouchcheck PRIVATE ${ANDROID_LIB} ${LOG_LIB} ${CMAKE_DL_LIBS})
