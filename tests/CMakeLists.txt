# =============================================================================
#  XGUI 测试目标
#  规范见 txt/XGUI/16_测试规范.md
# =============================================================================

# ── 自研测试框架（断言 + 注册表 + 入口） ──────────────────────────────────
add_library(xgui_testframework STATIC
    Framework/Runner.cpp
    Framework/Main.cpp)
target_link_libraries(xgui_testframework PUBLIC xgui_flags)
target_include_directories(xgui_testframework PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

# ── 单元测试 ─────────────────────────────────────────────────────────────
file(GLOB_RECURSE xgui_unit_srcs "${CMAKE_CURRENT_SOURCE_DIR}/Unit/*.cpp")
if(xgui_unit_srcs)
    add_executable(xgui_tests ${xgui_unit_srcs})
    target_link_libraries(xgui_tests PRIVATE xgui_testframework)
    # 白盒测试：允许测试直接引用 Internal 私有头（**仅测试目标**，
    # 公共头与库目标永不可见）。
    target_include_directories(xgui_tests PRIVATE "${XGUI_SRC_DIR}")
    if(TARGET xgui_core)
        target_link_libraries(xgui_tests PRIVATE xgui_core)
    endif()
    add_test(NAME xgui_unit COMMAND xgui_tests)

    # ── 契约测试（公共头 ABI 断言；枚举即 ABI） ───────────────────────────
    # 与单元测试同二进制运行，但独立 ctest 条目，便于"契约红了"与"行为红了"
    # 在 CI 上分开显示。
    add_test(NAME xgui_contracts COMMAND xgui_tests)
endif()

# ── 集成测试 ─────────────────────────────────────────────────────────────
file(GLOB_RECURSE xgui_integration_srcs "${CMAKE_CURRENT_SOURCE_DIR}/Integration/*.cpp")
if(xgui_integration_srcs)
    add_executable(xgui_integration_tests ${xgui_integration_srcs})
    target_link_libraries(xgui_integration_tests PRIVATE xgui_testframework)
    if(TARGET xgui_core)
        target_link_libraries(xgui_integration_tests PRIVATE xgui_core)
    endif()
    add_test(NAME xgui_integration COMMAND xgui_integration_tests)
endif()
