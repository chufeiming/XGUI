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
#
# ⚠ **示例只组装，不造控件**：示例用到的控件**全部**来自核心 L7 控件库
#   （26 篇 §2.1）或 Component 层（26 篇 §2.4）。示例里出现"自己实现一个
#   树控件"⇒ 归属判错。
#
# ⚠ **引擎配套工具不在这里**：gallery / layoutlab / drawbench / stress /
#   a11y / ime / theme 归 `tools/`（26 篇 §0 的判据：输入是引擎自身状态，
#   输出是诊断/度量）。它们的目录与规格在 `tools/<name>/README.md`。
#
# set(XGUI_EXAMPLE_TARGETS
#     textpad      # 记事本
#     ribbon       # Office 功能区（用 Component/Ribbon）
#     wordpad      # Word 文档编辑器
#     sheet        # Excel 电子表格（公式引擎留在本示例私有）
#     ideshell     # Visual Studio IDE 外壳
#     codeview)    # VS 代码编辑器（用 Component/CodeEditor）
#
# foreach(ex IN LISTS XGUI_EXAMPLE_TARGETS)
#     add_executable(xgui_example_${ex} ${ex}/Main.cpp)
#     target_link_libraries(xgui_example_${ex} PRIVATE xgui_support)
#     if(TARGET xgui_core)
#         target_link_libraries(xgui_example_${ex} PRIVATE xgui_core)
#     endif()
# endforeach()
