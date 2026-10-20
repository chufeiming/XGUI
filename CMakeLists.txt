# =============================================================================
#  XGUI — 工业级自研 GUI 内核引擎
#  顶层构建脚本（构建规范见 txt/XGUI/01_工程与代码规范.md §1）
# =============================================================================
cmake_minimum_required(VERSION 3.20)

project(XGUI
    VERSION 0.1.0
    DESCRIPTION "工业级自研 GUI 内核引擎"
    LANGUAGES C CXX)

# ─────────────────────────────────────────────────────────────────────────────
# 全局选项
# ─────────────────────────────────────────────────────────────────────────────
option(XGUI_BUILD_TESTS   "构建测试目标"                ON)
option(XGUI_BUILD_BENCH   "构建性能基准目标"            ON)
option(XGUI_BUILD_SHARED  "构建动态库（默认静态）"       OFF)
option(XGUI_WITH_GTEST    "拉取并启用 GoogleTest"        ON)
option(XGUI_WITH_FREETYPE "启用 FreeType 对照后端（非核心）" OFF)
option(XGUI_ENABLE_ASAN   "启用地址消毒器"              OFF)

set(XGUI_SANITIZE "" CACHE STRING "消毒器类型：address/undefined/thread/fuzz（空=无）")
set_property(CACHE XGUI_SANITIZE PROPERTY STRINGS "" address undefined thread fuzz)

# 头文件与源码根
set(XGUI_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(XGUI_SRC_DIR      "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(XGUI_TESTS_DIR    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
set(XGUI_TOOLS_DIR    "${CMAKE_CURRENT_SOURCE_DIR}/tools")

# ─────────────────────────────────────────────────────────────────────────────
# 编译选项
#
# 设计说明（为何这么设）：
#   · -fno-exceptions / -fno-rtti：内核核心禁异常与 RTTI（01 篇 §1）。这不是
#     "风格偏好"，而是让"内核抛异常穿越 ABI"在编译期就不可能发生。
#   · -Werror：零告警是门禁 G1 的底线；告警是"编译器在提醒你这里将来会出事"。
#   · Release 下保留断言（见 Diag.h）：GUI 内核的不变式违例继续运行只会把
#     故障推迟到更难定位的时机。
# ─────────────────────────────────────────────────────────────────────────────
add_library(xgui_flags INTERFACE)

if(MSVC)
    target_compile_options(xgui_flags INTERFACE
        /W4 /WX
        /permissive- /Zc:__cplusplus /Zc:preprocessor
        /utf-8
        /GR-            # 禁 RTTI
        /EHs-c-         # 禁异常
        /bigobj)
    target_compile_definitions(xgui_flags INTERFACE
        _CRT_SECURE_NO_WARNINGS
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE)
else()
    target_compile_options(xgui_flags INTERFACE
        -Wall -Wextra -Wpedantic -Werror
        -Wshadow -Wconversion -Wsign-conversion
        -Wcast-qual -Wdouble-promotion
        -fno-exceptions -fno-rtti
        -fvisibility=hidden -fvisibility-inlines-hidden)
endif()

# 消毒器（旗串必须落在**编译命令**上，挂在文件头会被 if(TARGET) 恒假吃掉——
# 这是 XK 的实战教训：旗串写错位置 → 消毒器静默失效 → CI 是假绿）
if(XGUI_SANITIZE STREQUAL "address")
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address)
elseif(XGUI_SANITIZE STREQUAL "undefined")
    add_compile_options(-fsanitize=undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=undefined)
elseif(XGUI_SANITIZE STREQUAL "thread")
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
    add_link_options(-fsanitize=thread)
elseif(XGUI_SANITIZE STREQUAL "fuzz")
    add_compile_options(-fsanitize=address,fuzzer -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,fuzzer)
endif()

# C++20
target_compile_features(xgui_flags INTERFACE cxx_std_20)

# 公共头作为 target 的 PUBLIC include 目录——**跨模块只允许 include 公共头**，
# depscan 门禁（G4）机械校验这一点。
target_include_directories(xgui_flags INTERFACE
    $<BUILD_INTERFACE:${XGUI_INCLUDE_DIR}>
    $<INSTALL_INTERFACE:include>)

# ─────────────────────────────────────────────────────────────────────────────
# 分层库收集
#
# 目录名 → 库名映射（00 篇 §3 的 10 层）：
#   Core Platform Draw Text Render Input Layout Widget Shell App
#
# 每个层一个静态库，依赖方向**只允许向下**（门禁 G4 depscan 强制）。
# 公共头永远留在模块父级（include/XGUI/<Layer>/），子目录只放实现 ⇒ API 零破坏。
# ─────────────────────────────────────────────────────────────────────────────
set(XGUI_LAYERS Core Platform Draw Text Render Input Layout Widget Shell App)

set(XGUI_LAYER_LIBS "")
set(prev_layer "")
foreach(layer IN LISTS XGUI_LAYERS)
    set(layer_dir "${XGUI_SRC_DIR}/${layer}")
    if(NOT EXISTS "${layer_dir}")
        continue()
    endif()

    file(GLOB_RECURSE layer_srcs "${layer_dir}/*.cpp" "${layer_dir}/*.c")
    if(NOT layer_srcs)
        continue()
    endif()

    set(layer_lib "xgui_${layer}")
    add_library(${layer_lib} STATIC ${layer_srcs})
    target_link_libraries(${layer_lib} PUBLIC xgui_flags)
    # 私有 include 根：`src/` 让层内实现可用 "Core/Internal/Store.h" 这类
    # **模块根相对路径**引用 Internal 私有头（公共头永远看不到它们）。
    target_include_directories(${layer_lib} PRIVATE "${XGUI_SRC_DIR}")

    # 依赖只向下：上一层可依赖下一层，反之禁止
    if(prev_layer AND TARGET ${prev_layer})
        target_link_libraries(${layer_lib} PUBLIC ${prev_layer})
    endif()

    list(APPEND XGUI_LAYER_LIBS ${layer_lib})
    set(prev_layer ${layer_lib})
endforeach()

# 汇总库（对外唯一入口）
if(XGUI_LAYER_LIBS)
    add_library(xgui_core INTERFACE)
    target_link_libraries(xgui_core INTERFACE ${XGUI_LAYER_LIBS})

    # 分层库必须一并进入导出集——`xgui_core` 是 INTERFACE 目标，其传递依赖
    # 若不在同一 EXPORT 里，安装期会报 "requires target ... that is not in
    # any export set"（本次实测踩中）。
    install(TARGETS ${XGUI_LAYER_LIBS} xgui_core
            EXPORT XGUITargets
            ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    install(EXPORT XGUITargets
            FILE XGUITargets.cmake
            NAMESPACE XGUI::
            DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/XGUI")
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 安装与导出
# ─────────────────────────────────────────────────────────────────────────────
include(GNUInstallDirs)

install(DIRECTORY "${XGUI_INCLUDE_DIR}/XGUI"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

if(TARGET xgui_core)
    install(TARGETS xgui_flags EXPORT XGUITargets)
    install(EXPORT XGUITargets
            FILE XGUITargets.cmake
            NAMESPACE XGUI::
            DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/XGUI")
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 测试
# ─────────────────────────────────────────────────────────────────────────────
if(XGUI_BUILD_TESTS AND EXISTS "${XGUI_TESTS_DIR}/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 性能基准
# ─────────────────────────────────────────────────────────────────────────────
if(XGUI_BUILD_BENCH AND EXISTS "${XGUI_TOOLS_DIR}/Bench")
    add_executable(xgui_bench
        "${XGUI_TOOLS_DIR}/Bench/Main.cpp"
        "${XGUI_TOOLS_DIR}/Bench/Bench.cpp")
    target_link_libraries(xgui_bench PRIVATE xgui_flags)
    if(TARGET xgui_core)
        target_link_libraries(xgui_bench PRIVATE xgui_core)
    endif()
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 门禁钩子（工具在 tools/，为 Python 脚本；此处只注册 ctest 条目）
# 门禁本体见 01 篇 §2：G1 构建 / G2 测试 / G3 lint / G4 结构 / G5 ABI /
#                    G6 性能 / G7 内存安全 / 幽灵 API / 死选项 / 无障碍
# ─────────────────────────────────────────────────────────────────────────────
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
    # 把静态门禁注册成 ctest 条目——`ctest` 一次跑完全部门禁，
    # 避免"人记得跑门禁"这种依赖自觉的流程。
    set(XGUI_GATE_SCRIPTS lint.py depscan.py plancheck.py ghostapi.py deadopts.py a11y_gate.py)
    foreach(script IN LISTS XGUI_GATE_SCRIPTS)
        if(EXISTS "${XGUI_TOOLS_DIR}/${script}")
            add_test(NAME "xgui_gate_${script}"
                     COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/${script}"
                     WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        endif()
    endforeach()
    if(EXISTS "${XGUI_TOOLS_DIR}/abi.py")
        add_test(NAME xgui_abi_check
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/abi.py" --check
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
endif()
