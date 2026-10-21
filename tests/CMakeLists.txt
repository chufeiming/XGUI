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
file(GLOB_RECURSE xgui_unit_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Unit/*.cpp")
if(xgui_unit_srcs)
    add_executable(xgui_tests ${xgui_unit_srcs})
    target_link_libraries(xgui_tests PRIVATE xgui_testframework)
    # 白盒测试：允许测试直接引用 Internal 私有头（**仅测试目标**，
    # 公共头与库目标永不可见）。
    target_include_directories(xgui_tests PRIVATE "${XGUI_SRC_DIR}")
    if(TARGET xgui_core)
        target_link_libraries(xgui_tests PRIVATE xgui_core)
    endif()
    # ⚠ Component 是**可选库**（不进 xgui_core）⇒ 测试要**显式链它**，
    # 否则"库根本没被测"这件事没有任何检查会发现（测试会因自己 include 了
    # 实现 .cpp 而全绿，与库产物是否正确无关）。
    if(TARGET xgui_component)
        target_link_libraries(xgui_tests PRIVATE xgui_component)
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

# ── 黄金快照门禁自测（tests/Golden/GoldenTest.cpp） ───────────────────────
#
#  夹具由**引擎自己的 PNG 编码器**产出（examples/Support/ImageIO），比对由
#  tools/golden.py 执行——于是一份夹具同时验证"比对器判定语义"与
#  "PNG 读回与引擎写出的语义一致"。
#
#  ⚠ examples/Support/ImageIO.cpp 在此**只读引用**：黄金快照的 PNG 编解码
#     全仓只有这一份实现，快照门禁不得另写一套（写两套必然漂移）。
#
#  ⚠ 直接编译 Framework/Runner.cpp 而不链接 xgui_testframework：后者带自己的
#     main()，而本目标需要自己的入口（无 Python 解释器时返回 77 = SKIPPED，
#     如实登记为"跳过"，不得当通过）。
find_package(Python3 COMPONENTS Interpreter QUIET)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Golden/GoldenTest.cpp")
    add_executable(xgui_golden_tests
        Golden/GoldenTest.cpp
        Framework/Runner.cpp
        "${CMAKE_SOURCE_DIR}/examples/Support/ImageIO.cpp")
    target_include_directories(xgui_golden_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/examples/Support")
    target_link_libraries(xgui_golden_tests PRIVATE xgui_flags)
    # 路径里的反斜杠会落进 C 字符串字面量变成转义序列 ⇒ 统一转正斜杠。
    file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}" _golden_root)
    if(Python3_EXECUTABLE)
        file(TO_CMAKE_PATH "${Python3_EXECUTABLE}" _golden_python)
    else()
        set(_golden_python "")
    endif()
    target_compile_definitions(xgui_golden_tests PRIVATE
        XGUI_GOLDEN_REPO_ROOT="${_golden_root}"
        XGUI_GOLDEN_PYTHON="${_golden_python}")
    add_test(NAME xgui_golden COMMAND xgui_golden_tests)
    set_tests_properties(xgui_golden PROPERTIES SKIP_RETURN_CODE 77)
endif()
