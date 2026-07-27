cmake_minimum_required(VERSION 3.22)
project(TrustMeAlreadyZygisk VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ============================================================
# 主模块 —— libtrustme.so（零外部依赖）
# ============================================================
add_library(trustme SHARED src/main.cpp)

target_include_directories(trustme PRIVATE src)

target_link_libraries(trustme PRIVATE android log dl)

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

target_link_options(trustme PRIVATE
    -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/export.map
    -Wl,--gc-sections
    -Wl,--strip-all
    -Wl,-z,defs
)

if(CMAKE_BUILD_TYPE STREQUAL "Release")
    add_custom_command(TARGET trustme POST_BUILD
        COMMAND ${CMAKE_STRIP} --strip-unneeded $<TARGET_FILE:trustme>
        COMMENT "Stripping"
    )
endif()

install(TARGETS trustme LIBRARY DESTINATION .)
