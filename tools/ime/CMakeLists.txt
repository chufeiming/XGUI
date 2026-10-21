# =============================================================================
#  XGUI — 输入法一致性台（ime）
#
#  归属：② 引擎配套工具（26 篇 §0）——输入 = 引擎自身状态（按键序列 / IME 会话），
#  输出 = 组合串结果 + 提交结果 + 降级路径逐字对照。
#
#  ⚠ **白盒目标**：本台的"预编辑串注入"与"排空事件队列"两条**公共面能力判据**
#    （PREEDIT_INJECTION_API / EVENT_QUEUE_CONSUMER_API）**只走公共冻结面**
#    （`XgIme_SetPreedit` / `XgEventQueue_Take`，2026-10-22 L5 补齐）⇒ 这两条
#    判据证明的正是"公共面够用"。
#    但本台**驱动**引擎的其它判据仍用层内入口（`imeSetPreedit` / `pumpQueue`，
#    公共面没有"光标/选区"与"就地派发"的口）⇒ 整体仍是白盒目标：
#    例外只对**白盒验收器**成立——公共头与库目标永远不可见。
#
#  ⚠ 接线：本目录需由根 CMakeLists.txt 用 `add_subdirectory(ime)` 引入
#    （根脚本的改动属负责人的路权，见交付报告）。
# =============================================================================

add_executable(xgui_ime_check Main.cpp)
target_link_libraries(xgui_ime_check PRIVATE xgui_flags)

# 白盒：层内私有头（Input/Internal/InputCore.h）。
#
# ⚠ `XGUI_SRC_DIR` 由根脚本定义；本目录被根脚本 `add_subdirectory` 引入时它可见。
#   本地"把根当子目录引入"的验证构建里本目录是根的**兄弟** ⇒ 作用域不可见，
#   故此处补一个等价的兜底（两条路径算出的目录相同）。
if(NOT DEFINED XGUI_SRC_DIR)
    get_filename_component(_xgui_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(XGUI_SRC_DIR "${_xgui_repo_root}/src")
endif()
target_include_directories(xgui_ime_check PRIVATE "${XGUI_SRC_DIR}")

# 只链接**它真正用到的层**（L0 Core + L3 Text + L5 Input + L7 Widget + L9 App）。
foreach(_lvl Core Platform Draw Text Render Input Layout Widget Shell App)
    if(TARGET xgui_${_lvl})
        target_link_libraries(xgui_ime_check PRIVATE xgui_${_lvl})
    endif()
endforeach()

# ctest 条目：**只跑自检**（检查器自身必须能判红 ⇒ 负例非空转）。
if(XGUI_BUILD_TESTS)
    add_test(NAME xgui_ime_check COMMAND xgui_ime_check --selftest)
    set_tests_properties(xgui_ime_check PROPERTIES TIMEOUT 120)
endif()
