# =============================================================================
#  XGUI — 主题与对比度检查器（theme）
#
#  归属：② 引擎配套工具（26 篇 §0）——输入 = 引擎自身状态（主题 + 调色板），
#  输出 = 对比度报告 + 主题变体快照 + 失效完整性断言。
#
#  ⚠ **白盒目标**：失效标记与主题代次只有层内口可查
#    （`XgI_StyleAskDirty` / `XgI_ThemeGeneration`）⇒ 与 tests/ 的白盒例外同构。
#
#  ⚠ 接线：本目录需由根 CMakeLists.txt 用 `add_subdirectory(theme)` 引入
#    （根脚本的改动属负责人的路权，见交付报告）。
# =============================================================================

add_executable(xgui_theme_check Main.cpp)
target_link_libraries(xgui_theme_check PRIVATE xgui_flags)

# 白盒：层内私有头（Widget/Internal/StyleEngine.h）。
#
# ⚠ `XGUI_SRC_DIR` 由根脚本定义；本目录被根脚本 `add_subdirectory` 引入时它可见。
#   本地"把根当子目录引入"的验证构建里本目录是根的**兄弟** ⇒ 作用域不可见，
#   故此处补一个等价的兜底（两条路径算出的目录相同）。
if(NOT DEFINED XGUI_SRC_DIR)
    get_filename_component(_xgui_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(XGUI_SRC_DIR "${_xgui_repo_root}/src")
endif()
target_include_directories(xgui_theme_check PRIVATE "${XGUI_SRC_DIR}")

# 只链接**它真正用到的层**（L0 Core + L2 Draw（颜色） + L7 Widget）。
foreach(_lvl Core Platform Draw Text Render Input Layout Widget)
    if(TARGET xgui_${_lvl})
        target_link_libraries(xgui_theme_check PRIVATE xgui_${_lvl})
    endif()
endforeach()

# ctest 条目：**只跑自检**（检查器自身必须能判红 ⇒ 负例非空转）。
if(XGUI_BUILD_TESTS)
    add_test(NAME xgui_theme_check COMMAND xgui_theme_check --selftest)
    set_tests_properties(xgui_theme_check PROPERTIES TIMEOUT 120)
endif()
