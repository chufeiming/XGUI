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

# ⚠ **PNG 编解码的唯一实现住在引擎层内 L2**（src/Draw/Image/PngCodec.cpp，属
#   xgui_Draw）⇒ 支撑层的 ImageIO 只是**薄转发器**（对外接口与语义不变）。
#   ⇒ 必须链 xgui_Draw，并给出层内私有头的可见路径（src/ 根）。
#   ⇒ 这样"全仓只有一份 PNG 实现"才是**结构上**成立，而不是靠约定。
target_link_libraries(xgui_support PUBLIC xgui_Draw)
target_include_directories(xgui_support PRIVATE "${XGUI_SRC_DIR}")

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
# ── 示例应用（B4 批次：E5 里程碑） ───────────────────────────────────
#
# 六个示例：textpad / ribbon / wordpad / sheet / ideshell / codeview。
#
# ⚠ **示例只组装，不造控件**（26 篇 §0.1）：示例用到的控件**全部**来自核心 L7
#   控件库（26 篇 §2.1）或 Component 层（26 篇 §2.4）。示例里出现"自己实现一个
#   树控件"⇒ 归属判错。可执行判据见 tests/Unit/Examples/TestExampleBoundary.cpp。
#
# ⚠ **Component 的公共头不进 include/XGUI/**（核心冻结面不得被可选库撑大）
#   ⇒ 使用者自行把 `src/` 加入 include 路径，按 "Component/<Name>/<Name>.h" 引用。
#
# ⚠ **示例不链接进核心库**：xgui_core 是核心的唯一入口，示例只**消费**它。
set(XGUI_EXAMPLE_TARGETS
    textpad      # 最小文本编辑器
    ribbon       # Office 功能区（用 Component/Ribbon）
    wordpad      # 文档编辑器（富文本模型为示例私有）
    sheet        # 电子表格（公式引擎留在本示例私有）
    ideshell     # IDE 外壳（用 Component/CommandPalette + PropertyGrid）
    codeview)    # 代码编辑器（用 Component/CodeEditor）

foreach(ex IN LISTS XGUI_EXAMPLE_TARGETS)
    add_executable(xgui_example_${ex} ${ex}/Main.cpp)
    target_link_libraries(xgui_example_${ex} PRIVATE xgui_support)
    if(TARGET xgui_core)
        target_link_libraries(xgui_example_${ex} PRIVATE xgui_core)
    endif()
    if(TARGET xgui_component)
        target_link_libraries(xgui_example_${ex} PRIVATE xgui_component)
    endif()
    # Component 公共头在 src/ 下（模块根相对路径风格）。
    target_include_directories(xgui_example_${ex} PRIVATE "${XGUI_SRC_DIR}")

    # ribbon：黄金快照路径（**内置进二进制**⇒ 无显示环境也能比对）。
    # 路径里的反斜杠会落进 C 字符串字面量变成转义序列 ⇒ 统一转正斜杠。
    if(ex STREQUAL "ribbon")
        file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/ribbon/golden/ribbon.state"
             _xgui_ribbon_golden)
        target_compile_definitions(xgui_example_${ex} PRIVATE
            XGUI_RIBBON_GOLDEN="${_xgui_ribbon_golden}")
    endif()

    if(XGUI_BUILD_TESTS)
        # 产物落盘目录（示例自己写文件 ⇒ 目录必须在配置期就存在）。
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/examples/${ex}")
        # 离屏可跑：示例不依赖 DISPLAY ⇒ CI 与无显示环境都能跑。
        add_test(NAME xgui_example_${ex}
                 COMMAND xgui_example_${ex}
                         --out=${CMAKE_BINARY_DIR}/examples/${ex}/${ex}.txt)
        set_tests_properties(xgui_example_${ex} PROPERTIES TIMEOUT 300)
    endif()
endforeach()
