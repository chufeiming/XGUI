# =============================================================================
#  XGUI — 内存看板（memdash）
#
#  归属：② 引擎配套工具（26 篇 §0）——输入 = 引擎自身状态（内存统计），
#  输出 = 机器可解析的采样流（JSON Lines）。
#
#  ⚠ **为什么是独立工程**：仓库根 CMakeLists.txt 的工具接线是**固定清单**
#    （`foreach(_b2tool a11y ime layoutlab theme stress)`）⇒ 新增工具必须改根
#    脚本，而根脚本属负责人的路权（本组员不得改）⇒ 本工具**自带构建入口**：
#    把仓库根当作**子目录**引入，并只用 EXCLUDE_FROM_ALL ⇒ 只构建本工具真正
#    用到的 L0 Core（不把整个引擎与全套测试拖进来）。
#
#  ⚠ **继承根的编译旗**（`-Werror -Wconversion -Wshadow -Wpedantic -fno-exceptions
#    -fno-rtti`）与消毒器旗串 ⇒ 看板自己也被同一套旗编译（否则"看板能判红"
#    这件事本身不可信）。
#
#  用法：
#     cmake -S tools/memdash -B build/memdash -G Ninja -DCMAKE_BUILD_TYPE=Debug
#     cmake --build build/memdash
#     ./build/memdash/xgui_memdash --once
# =============================================================================

cmake_minimum_required(VERSION 3.20)
project(xgui_memdash LANGUAGES C CXX)

get_filename_component(XGUI_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
if(NOT EXISTS "${XGUI_REPO_ROOT}/CMakeLists.txt")
    message(FATAL_ERROR "找不到引擎根目录（XGUI_REPO_ROOT=${XGUI_REPO_ROOT}）")
endif()

# 引擎作为子目录引入（EXCLUDE_FROM_ALL ⇒ 只构建本工具依赖到的目标）。
add_subdirectory("${XGUI_REPO_ROOT}" xgui_engine EXCLUDE_FROM_ALL)

add_executable(xgui_memdash Main.cpp)
target_link_libraries(xgui_memdash PRIVATE xgui_flags xgui_Core)
target_include_directories(xgui_memdash PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

# ── 消毒器旗串：**从引擎子目录作用域读取**，不复制旗串清单 ──────────────────
#
# ⚠ **为什么必须显式搬运**：根 CMakeLists.txt 的消毒器旗串是**目录作用域**的
#   `add_compile_options()` / `add_link_options()` ⇒ 它们只作用于**根自己的目录
#   及其子目录**；本工具的目标定义在**父作用域** ⇒ 旗串**到不了**本工具 ⇒
#   链接期报 `undefined reference to __asan_init`（本次实测踩中）。
#   ⇒ 这里从引擎子目录的作用域**读出**旗串再挂到本目标上：**零复制 ⇒ 零漂移**
#   （根脚本改旗串，本工具自动跟随）。
get_directory_property(_xgui_engine_compile_opts
                       DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/xgui_engine" COMPILE_OPTIONS)
get_directory_property(_xgui_engine_link_opts
                       DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/xgui_engine" LINK_OPTIONS)
if(_xgui_engine_compile_opts)
    target_compile_options(xgui_memdash PRIVATE ${_xgui_engine_compile_opts})
endif()
if(_xgui_engine_link_opts)
    target_link_options(xgui_memdash PRIVATE ${_xgui_engine_link_opts})
endif()
