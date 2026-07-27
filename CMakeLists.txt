# ============================================================
# TrustMeAlready-Zygisk CMake 构建配置
# 
# 构建要求：
#   - Android NDK r26+ (建议 r27)
#   - CMake 3.22+
#   
# 用法：
#   mkdir build && cd build
#   cmake .. \
#     -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK/build/cmake/android.toolchain.cmake \
#     -DANDROID_ABI=arm64-v8a \
#     -DANDROID_PLATFORM=android-28 \
#     -DCMAKE_BUILD_TYPE=Release
#   cmake --build . -j$(nproc)
# ============================================================

cmake_minimum_required(VERSION 3.22)
project(TrustMeAlreadyZygisk VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 修复 Dobby ARM64 汇编：强制使用外部 GNU assembler
# Clang integrated-as 不支持 @PAGE/@PAGEOFF 重定位
set(CMAKE_ASM_FLAGS "${CMAKE_ASM_FLAGS} -no-integrated-as")

# ============================================================
# Dobby —— 内联 Hook 库
# ============================================================
include(FetchContent)
FetchContent_Declare(
    dobby
    GIT_REPOSITORY  https://github.com/jmpews/Dobby.git
    GIT_TAG         master
    GIT_SHALLOW     TRUE
    GIT_PROGRESS    TRUE
)

# Dobby 需要 POSITION_INDEPENDENT_CODE
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

FetchContent_GetProperties(dobby)
if(NOT dobby_POPULATED)
    FetchContent_Populate(dobby)
    # Dobby 使用自己的 CMakeLists.txt，直接 add_subdirectory
    add_subdirectory(${dobby_SOURCE_DIR} ${dobby_BINARY_DIR})
endif()

# ============================================================
# 主模块 —— libtrustme.so
# ============================================================
add_library(trustme SHARED
    src/main.cpp
)

target_include_directories(trustme PRIVATE
    src
    ${dobby_SOURCE_DIR}/include
)

target_link_libraries(trustme PRIVATE
    dobby
    android
    log
    dl
)

# 编译选项
target_compile_options(trustme PRIVATE
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-unused-variable
    -fno-rtti
    -fno-exceptions
    -fvisibility=hidden
    -O2
)

# 链接选项（隐藏不必要的符号）
target_link_options(trustme PRIVATE
    -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/export.map
    -Wl,--gc-sections
    -Wl,--strip-all
    -Wl,-z,defs
)

# Strip 调试符号
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_custom_command(TARGET trustme POST_BUILD
        COMMAND ${CMAKE_STRIP} --strip-unneeded $<TARGET_FILE:trustme>
        COMMENT "Stripping debug symbols"
    )
endif()

# ============================================================
# 安装配置（用于 Magisk 模块打包）
# ============================================================
# cmake --install build --prefix module/zygisk
install(TARGETS trustme
    LIBRARY DESTINATION .
)
