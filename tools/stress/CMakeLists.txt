# =============================================================================
#  XGUI — 性能与稳定性压测台（stress）
#
#  归属：② 引擎配套工具（26 篇 §0）——输入 = 引擎自身状态（负载），
#  输出 = 内存/帧时间/队列指标（**13 篇目标值的唯一产生地**）。
#
#  ⚠ **白盒目标**：排空事件队列只有层内口（`pumpQueue`）⇒ 与 tests/ 的白盒例外同构。
#
#  ⚠ 接线：本目录需由根 CMakeLists.txt 用 `add_subdirectory(stress)` 引入
#    （根脚本的改动属负责人的路权，见交付报告）。
# =============================================================================

add_executable(xgui_stress_check Main.cpp)
target_link_libraries(xgui_stress_check PRIVATE xgui_flags)

# 白盒：层内私有头（Input/Internal/InputCore.h）。
#
# ⚠ `XGUI_SRC_DIR` 由根脚本定义；本目录被根脚本 `add_subdirectory` 引入时它可见。
#   本地"把根当子目录引入"的验证构建里本目录是根的**兄弟** ⇒ 作用域不可见，
#   故此处补一个等价的兜底（两条路径算出的目录相同）。
if(NOT DEFINED XGUI_SRC_DIR)
    get_filename_component(_xgui_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(XGUI_SRC_DIR "${_xgui_repo_root}/src")
endif()
target_include_directories(xgui_stress_check PRIVATE "${XGUI_SRC_DIR}")

# 只链接**它真正用到的层**（L0 Core + L2 Draw + L4 Render + L5 Input + L6 Layout + L7 Widget）。
foreach(_lvl Core Platform Draw Text Render Input Layout Widget)
    if(TARGET xgui_${_lvl})
        target_link_libraries(xgui_stress_check PRIVATE xgui_${_lvl})
    endif()
endforeach()

# ctest 条目：**只跑自检**（检查器自身必须能判红 ⇒ 负例非空转）。
# ⚠ 自检用**缩比**负载（1000 行 / 2000 事件 / 深度 64 / 1 秒）⇒ ctest 不会跑很久。
if(XGUI_BUILD_TESTS)
    add_test(NAME xgui_stress_check COMMAND xgui_stress_check --selftest)
    set_tests_properties(xgui_stress_check PROPERTIES TIMEOUT 300)
endif()
