# =============================================================================
#  XGUI — 约束图调试器（layoutlab）
#
#  归属：② 引擎配套工具（26 篇 §0）——输入 = 引擎自身状态（约束图），
#  输出 = 求解结果 + 冲突诊断 + 迭代轨迹 + 未满足软约束列表。
#
#  ⚠ 接线：本目录需由根 CMakeLists.txt 用 `add_subdirectory(layoutlab)` 引入
#    （根脚本的改动属负责人的路权，见交付报告）。
# =============================================================================

add_executable(xgui_layoutlab_check Main.cpp)
target_link_libraries(xgui_layoutlab_check PRIVATE xgui_flags)

# 只链接**它真正用到的层**（L0 Core + L2 Draw（矩形） + L6 Layout + L7 Widget）。
foreach(_lvl Core Platform Draw Text Render Input Layout Widget)
    if(TARGET xgui_${_lvl})
        target_link_libraries(xgui_layoutlab_check PRIVATE xgui_${_lvl})
    endif()
endforeach()

# ctest 条目：**只跑自检**（检查器自身必须能判红 ⇒ 负例非空转）。
if(XGUI_BUILD_TESTS)
    add_test(NAME xgui_layoutlab_check COMMAND xgui_layoutlab_check --selftest)
    set_tests_properties(xgui_layoutlab_check PROPERTIES TIMEOUT 300)
endif()
