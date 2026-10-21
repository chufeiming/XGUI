# =============================================================================
#  XGUI — 无障碍合规检查器（a11y）
#
#  归属：② 引擎配套工具（26 篇 §0）——输入 = 引擎自身状态（控件树），
#  输出 = 无障碍合规报告（角色/名称/状态/值覆盖率 + 树结构 + 对比度）。
#
#  它**链接核心库**（要真的问引擎），但**不进核心静态库**（26 篇 §0.1 推论 2：
#  工具不属于示例，也不进核心）。
#
#  ⚠ 接线：本目录需由根 CMakeLists.txt 用 `add_subdirectory(a11y)` 引入
#    （根脚本的改动属负责人的路权，见交付报告）。
# =============================================================================

add_executable(xgui_a11y_check Main.cpp)
target_link_libraries(xgui_a11y_check PRIVATE xgui_flags)

# 只链接**它真正用到的层**（L0 Core + L7 Widget；主题变量走 Widget/Style）。
foreach(_lvl Core Platform Draw Text Render Input Layout Widget)
    if(TARGET xgui_${_lvl})
        target_link_libraries(xgui_a11y_check PRIVATE xgui_${_lvl})
    endif()
endforeach()

# ctest 条目：**只跑自检**（检查器自身必须能判红 ⇒ 负例非空转）。
# ⚠ 合规巡检（默认模式）的结论随引擎状态变化（2026-10-22 起已无 UNVERIFIED
#   判据：FOCUS_EQ_TAB 改为实测，且能力缺失时判红 ⇒ 巡检 rc 0/1 随引擎变），
#   是否把它单列为门禁条目由负责人决定（见交付报告）。
if(XGUI_BUILD_TESTS)
    add_test(NAME xgui_a11y_check COMMAND xgui_a11y_check --selftest)
    set_tests_properties(xgui_a11y_check PROPERTIES TIMEOUT 120)
endif()
