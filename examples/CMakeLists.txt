# =============================================================================
#  XGUI — 示例工程
#
#  设计见 txt/XGUI/26_示例工程设计.md。
#
#  纪律：
#   · examples/ **不是内核的一部分**。支撑层代码只被示例链接，
#     **不进 include/XGUI/**、**不链接进核心库**——核心层的"零第三方运行时
#     依赖"原则（01 篇 §8）因此保持成立。
#   · 示例默认不进 ctest 默认集（黄金快照需要专用环境），
#     而是独立门禁条目。
# =============================================================================

option(XGUI_BUILD_EXAMPLES "构建示例工程" ON)

if(NOT XGUI_BUILD_EXAMPLES)
    return()
endif()

# ── 支撑层（最小自研：文件 IO / 文本存储 / JSON / PNG 编解码） ─────────────
add_library(xgui_support STATIC
    Support/FileIO.cpp
    Support/TextStore.cpp
    Support/Json.cpp
    Support/ImageIO.cpp)
target_link_libraries(xgui_support PUBLIC xgui_flags)
target_include_directories(xgui_support PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Support")

# 支撑层自测
add_executable(xgui_support_tests Support/Main.cpp)
target_link_libraries(xgui_support_tests PRIVATE xgui_support)
add_test(NAME xgui_support_tests COMMAND xgui_support_tests)

# ── 示例 ──────────────────────────────────────────────────────────────────
# 每个示例一个可执行目标；依赖核心库 + 支撑层。
# 示例的"实现"随引擎各层落地逐步填充（见 26 篇 §2 的交替推进纪律）。

# set(XGUI_EXAMPLE_TARGETS
#     gallery      # T0 控件总览
#     drawbench    # T0 绘制压测台
#     layoutlab    # T0 约束图实验台
#     textpad      # T0 最小文本编辑器
#     stress       # T2 压测台
#     ribbon       # T1 功能区
#     wordpad      # T1 文档编辑器
#     sheet        # T1 电子表格
#     ideshell     # T1 IDE 外壳
#     codeview     # T1 代码编辑器
#     ime a11y theme)   # T3 专项
#
# foreach(ex IN LISTS XGUI_EXAMPLE_TARGETS)
#     add_executable(xgui_example_${ex} ${ex}/Main.cpp)
#     target_link_libraries(xgui_example_${ex} PRIVATE xgui_support)
#     if(TARGET xgui_core)
#         target_link_libraries(xgui_example_${ex} PRIVATE xgui_core)
#     endif()
# endforeach()
