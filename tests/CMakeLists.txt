# =============================================================================
#  XGUI 测试目标
#  规范见 txt/XGUI/16_测试规范.md
# =============================================================================

# ── 自研测试框架（断言 + 注册表） ──────────────────────────────────────────
#
# ⚠ **入口（Framework/Main.cpp）刻意不在库里**：它带**编译期默认分组**
#   （`-DXGUI_TEST_DEFAULT_GROUP=...`），而静态库的编译产物只有**一份**、不随
#   消费目标而变 ⇒ 入口必须由**每个可执行目标自己编译**（见下面的
#   xgui_add_test_executable）。
add_library(xgui_testframework STATIC
    Framework/Runner.cpp)
target_link_libraries(xgui_testframework PUBLIC xgui_flags)
target_include_directories(xgui_testframework PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

# ── 测试可执行文件的公共配置 ──────────────────────────────────────────────
# 白盒测试：允许测试直接引用 Internal 私有头（**仅测试目标**，
# 公共头与库目标永不可见）。
function(xgui_add_test_executable target)
    add_executable(${target} ${ARGN} Framework/Main.cpp)
    target_link_libraries(${target} PRIVATE xgui_testframework)
    target_include_directories(${target} PRIVATE "${XGUI_SRC_DIR}")
    if(TARGET xgui_core)
        target_link_libraries(${target} PRIVATE xgui_core)
    endif()
    # ⚠ Component 是**可选库**（不进 xgui_core）⇒ 测试要**显式链它**，
    # 否则"库根本没被测"这件事没有任何检查会发现（测试会因自己 include 了
    # 实现 .cpp 而全绿，与库产物是否正确无关）。
    if(TARGET xgui_component)
        target_link_libraries(${target} PRIVATE xgui_component)
    endif()
endfunction()

# ── 契约测试源文件清单（L2 契约测试：公共头 ABI 断言） ─────────────────────
#
# ⚠ **为什么是"显式清单"而不是"换个目录"**：公共头 ABI 契约断言历来写在
#   `tests/Unit/TestHeaders.cpp`（04/09/18 篇都指着这个路径"加值断言"）⇒
#   把它挪走会让那几篇设计资料的指引指向不存在的文件 ⇒ 保留原路径，用清单划组。
#
# ⚠ **新增契约用例的两条规矩**：① 源文件加进本清单；② 用 `XG_CONTRACT_TEST`
#   登记（**不能**用 `XG_TEST`）。两边任一漏了，执行器都会**判红**
#   （"分组误置"检查，见 Framework/Runner.cpp）⇒ 不会静默漏跑。
set(xgui_contract_srcs
    "${CMAKE_CURRENT_SOURCE_DIR}/Unit/TestHeaders.cpp")

# ── 单元测试（行为组） ───────────────────────────────────────────────────
file(GLOB_RECURSE xgui_unit_srcs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Unit/*.cpp")
list(REMOVE_ITEM xgui_unit_srcs ${xgui_contract_srcs})
list(LENGTH xgui_contract_srcs _xgui_n_contract)
list(LENGTH xgui_unit_srcs _xgui_n_unit)
message(STATUS "XGUI 测试分组：契约源 ${_xgui_n_contract} 个 / 行为源 ${_xgui_n_unit} 个")

if(xgui_unit_srcs)
    # ── 行为测试二进制（L3） ─────────────────────────────────────────────
    xgui_add_test_executable(xgui_unit_tests ${xgui_unit_srcs})
    target_compile_definitions(xgui_unit_tests PRIVATE
        XGUI_TEST_DEFAULT_GROUP=XGUI_TEST_GROUP_UNIT)

    # ── 契约测试二进制（L2） ─────────────────────────────────────────────
    xgui_add_test_executable(xgui_contract_tests ${xgui_contract_srcs})
    target_compile_definitions(xgui_contract_tests PRIVATE
        XGUI_TEST_DEFAULT_GROUP=XGUI_TEST_GROUP_CONTRACT)

    # ── 全量合并二进制（**不注册 ctest 条目**） ───────────────────────────
    # 用途有二：
    #   ① tools/integration_check.py 的 I4"无 DISPLAY 环境跑全量"检查调的是
    #      `./build/tests/xgui_tests` ⇒ 保留这个名字就**不必改 tools/**；
    #   ② 拆分对账的"全量基准"：它与两个分组二进制是**同一份源码**，⇒ 逐条可比。
    xgui_add_test_executable(xgui_tests ${xgui_unit_srcs} ${xgui_contract_srcs})
    target_compile_definitions(xgui_tests PRIVATE
        XGUI_TEST_DEFAULT_GROUP=XGUI_TEST_GROUP_ALL)

    # ⚠ **两个条目的工作目录必须不同**：它们各自写"固定名临时文件"
    #   （例：tests/Unit/App/TestResource.cpp 的临时包）⇒ 同一目录并发时
    #   会互相覆盖（实测曾因此非确定性失败，见提交 `6319a5d`）。
    #   ⇒ 现在是**两个独立二进制 + 两个独立工作目录**，根因（"同二进制同目录"）
    #     从结构上消除，不再只依赖"文件名带进程号"那一道补丁。
    # ⚠ **RUN_SERIAL 保留**：它是**第二道保险**（不是根因的修法）——将来若出现
    #   "同一工作目录、两个实例"的场景（手工并发跑两遍等）仍不会互相踩。
    #   两条目已完全独立，去掉它只是一行改动（届时可安全并行）。
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run_unit")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run_contract")

    # ── 行为测试条目（L3） ───────────────────────────────────────────────
    add_test(NAME xgui_unit COMMAND xgui_unit_tests)
    set_tests_properties(xgui_unit PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run_unit"
        RUN_SERIAL TRUE)

    # ── 契约测试条目（L2：公共头 ABI 断言；枚举即 ABI） ───────────────────
    # 独立二进制、独立工作目录 ⇒ 便于"契约红了"与"行为红了"在 CI 上分开显示。
    add_test(NAME xgui_contracts COMMAND xgui_contract_tests)
    set_tests_properties(xgui_contracts PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run_contract"
        RUN_SERIAL TRUE)
endif()

# ── 集成测试（L4：跨层链路） ─────────────────────────────────────────────
#
# ⚠ **集成测试只走公共面**：它与单元测试的根本差别就在这里——单元测试允许
#   白盒（引用 Internal 私有头，见上面的 `xgui_add_test_executable`），而集成
#   测试**必须**只从 `include/XGUI/` 下的公共头装配端到端场景；否则它测的就是
#   "层内实现"，而不是"引擎对外的契约"。
#   ⇒ 这里**不复用** `xgui_add_test_executable`（它加了 `src/` 的 include 根），
#     而是单开一个**不暴露 Internal 私有头**的入口：白盒能力在编译期就被拿走，
#     不靠"约定不引用"。
#
# ⚠ **不链 `xgui_component`**：Component 的公共头在 `src/Component/` 下（不进
#   `include/`）⇒ 集成测试按定义就用不到它；链上只会把"可选用例"混进"端到端
#   场景"，让"库里到底有没有被测到"这件事变得不可判。
file(GLOB_RECURSE xgui_integration_srcs CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/Integration/*.cpp")
if(xgui_integration_srcs)
    list(LENGTH xgui_integration_srcs _xgui_n_integration)
    message(STATUS "XGUI 测试分组：集成源 ${_xgui_n_integration} 个")

    add_executable(xgui_integration_tests ${xgui_integration_srcs} Framework/Main.cpp)
    target_link_libraries(xgui_integration_tests PRIVATE xgui_testframework)
    if(TARGET xgui_core)
        target_link_libraries(xgui_integration_tests PRIVATE xgui_core)
    endif()
    # ⚠ **默认分组取 "unit"（行为组）而不是 "all"**：这样"分组误置"检查在集成
    #   二进制里**是活的**——误登记成契约组的用例会被判红，而不是被"all"静默
    #   跑掉（框架的分组误置检查见 Framework/Runner.cpp）。
    target_compile_definitions(xgui_integration_tests PRIVATE
        XGUI_TEST_DEFAULT_GROUP=XGUI_TEST_GROUP_UNIT)

    # ⚠ **独立工作目录**：与 unit / contract 两条目互不干扰（各自的固定名
    #   临时文件不会互相覆盖）。
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run_integration")

    # ── 集成测试条目（L4：跨层链路） ───────────────────────────────────
    add_test(NAME xgui_integration COMMAND xgui_integration_tests)
    set_tests_properties(xgui_integration PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run_integration"
        RUN_SERIAL TRUE)
endif()

# ── 黄金快照门禁自测（tests/Golden/GoldenTest.cpp） ───────────────────────
#
#  夹具由**引擎自己的 PNG 编码器**产出（examples/Support/ImageIO），比对由
#  tools/golden.py 执行——于是一份夹具同时验证"比对器判定语义"与
#  "PNG 读回与引擎写出的语义一致"。
#
#  ⚠ **PNG 编解码的唯实现住在引擎层内 L2**（src/Draw/Image/PngCodec.cpp，属
#     xgui_Draw ⇒ 在 xgui_core 里）⇒ 本目标**不再自己编译**
#     examples/Support/ImageIO.cpp（那已是薄转发器）⇒ 改为链接 xgui_core 取层内
#     实现。全仓只有一份 PNG 实现是**结构上**成立的，不是靠约定（写两套必然漂移）。
#
#  ⚠ 直接编译 Framework/Runner.cpp 而不链接 xgui_testframework：后者带自己的
#     main()，而本目标需要自己的入口（无 Python 解释器时返回 77 = SKIPPED，
#     如实登记为"跳过"，不得当通过）。
find_package(Python3 COMPONENTS Interpreter QUIET)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Golden/GoldenTest.cpp")
    add_executable(xgui_golden_tests
        Golden/GoldenTest.cpp
        Framework/Runner.cpp)
    target_include_directories(xgui_golden_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/examples/Support")
    # 层内实现（xgui_core）+ 支撑层的 xgsupport 转发面。
    target_link_libraries(xgui_golden_tests PRIVATE xgui_flags xgui_core)
    if(TARGET xgui_support)
        target_link_libraries(xgui_golden_tests PRIVATE xgui_support)
    else()
        # 支撑层未构建（-DXGUI_BUILD_EXAMPLES=OFF）⇒ 直接编译转发器（实现仍在层内）
        target_sources(xgui_golden_tests PRIVATE
                       "${CMAKE_SOURCE_DIR}/examples/Support/ImageIO.cpp")
        target_include_directories(xgui_golden_tests PRIVATE "${XGUI_SRC_DIR}")
    endif()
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

# ── G-构建覆盖门禁（构建覆盖面：源文件"从不被任何目标编译"） ─────────────
#
#  它回答一个其它门禁**回答不了**的问题："这个源文件真的被任何目标编译了吗？"
#  本仓真实发生过同族事故：某架构的源码**从不被任何门禁编译** ⇒ 它的编译/链接
#  回归**永远不会被发现**；而因为其它门禁全绿 ⇒ **看起来一切正常**。
#  ⇒ "全绿"本身没有信息量：静默缺口的表现恰恰就是全绿。
#
#  ⚠ **显式传 `--build-dir=${CMAKE_BINARY_DIR}`**：门禁要读**正在被测的那棵树**
#    的编译命令（而不是仓库里另一棵可能过期的树 ⇒ 过期会被如实标成"疑似过期"，
#    不会伪装成覆盖缺口）。
#  ⚠ 它返回 77 = SKIPPED（读不到构建树 / 没有证据）⇒ 显式声明 SKIP 语义，
#    **不得**显示成 Failed（"读不到"与"门禁坏了"的处置完全不同），也**不得**
#    当成绿。
if(Python3_EXECUTABLE AND EXISTS "${XGUI_TOOLS_DIR}/buildcover.py")
    add_test(NAME xgui_gate_buildcover
             COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/buildcover.py"
                     --build-dir=${CMAKE_BINARY_DIR}
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(xgui_gate_buildcover PROPERTIES SKIP_RETURN_CODE 77)
endif()

# ── 模糊测试层（L5 模糊测试：tests/Fuzz） ──────────────────────────────────
#
# ⚠ **为什么放在最后**：Fuzz 子目录**自包含**（自己定义目标、自己注册 ctest
#   条目），接线只有一行 ⇒ 放在本文件末尾，避免它的内部逻辑与上面的
#   Unit / Integration 分组逻辑交织。
#
# ⚠ **它注册两条条目**（语料模式 + 判据自证模式）⇒ 这是**两条独立证据**：
#   前者证明"没红"，后者证明"判据会红" ⇒ 只跑其中一条都不足以验收。
#
# ⚠ **libFuzzer 路径默认关闭**：`-DXGUI_FUZZ_LIBFUZZER=ON` 或
#   `-DXGUI_SANITIZE=fuzz` 才会切过去（需要 clang）⇒ 本机默认走 gcc 的
#   确定性驱动路径。
add_subdirectory(Fuzz)

# ── 插件加载器的测试夹具（**真动态库**：SHARED 目标，导出冻结面的两个符号） ────
#
#  ⚠ **为什么必须是 SHARED**：加载器测的是"从磁盘加载一个动态库"这条真链路
#    ⇒ 夹具若编成静态库并链进测试二进制，测到的只是"注册表能不能登记"
#    ⇒ **假通过**（这正是本项的核心验收点）。
#  ⚠ **夹具不链 xgui_core**：插件若直接链引擎运行时，会拿到**另一份**注册表
#    ⇒ 插件的登记根本传不回宿主 ⇒ 那种"插件"测不到任何东西。插件侧的调用全部
#    经宿主给的函数指针表（与 19 篇"插件不绑运行时"一致）。
#  ⚠ **一个源文件、六个变体**：变体差异用编译期宏表达 ⇒ 变体之间不会各自漂移。
#  ⚠ **路径用编译期宏注入**：目标在构建树里 ⇒ 用 `$<TARGET_FILE:...>` 把**绝对
#    路径**编进测试二进制 ⇒ 测试用路径加载它（不依赖工作目录）。
set(_xgui_plugin_fixture_src
    "${CMAKE_CURRENT_SOURCE_DIR}/Unit/App/Plugin/TestPluginFixture.cpp")
if(EXISTS "${_xgui_plugin_fixture_src}")
    set(_xgui_plugin_fixtures
        "good:0"         # 正常插件：登记扩展点、申请内存、查能力
        "noentry:1"      # 只导出元数据符号（缺唯一必需符号）
        "badabi:2"       # 元数据声明的 ABI 主版本不同
        "missingcaps:3"  # 声明了宿主给不出的所需能力位
        "conflict:4"     # 与正常插件抢同一个扩展点
        "badarch:5")     # 元数据声明的指令集档位高于宿主
    foreach(_fx IN LISTS _xgui_plugin_fixtures)
        string(REPLACE ":" ";" _fx_parts "${_fx}")
        list(GET _fx_parts 0 _fx_name)
        list(GET _fx_parts 1 _fx_variant)
        set(_fx_target "xgui_test_plugin_fixture_${_fx_name}")
        add_library(${_fx_target} SHARED "${_xgui_plugin_fixture_src}")
        # 只给编译旗（头文件路径 ＋ 警告等级），**不链 xgui_core**（见上面的理由）。
        target_link_libraries(${_fx_target} PRIVATE xgui_flags)
        # 夹具需要层内扩展表的布局（白盒：扩展表是层内契约，公共面尚未追加该段）。
        target_include_directories(${_fx_target} PRIVATE "${XGUI_SRC_DIR}")
        target_compile_definitions(${_fx_target} PRIVATE
            XGUI_TEST_PLUGIN_AS_LIBRARY
            XGUI_TEST_PLUGIN_VARIANT=${_fx_variant})
        # 产物集中到一个目录 ⇒ 便于人工核对"共享库真的被构建出来了"。
        set_target_properties(${_fx_target} PROPERTIES
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugin_fixtures")
    endforeach()

    # 把夹具的**绝对路径**编进测试二进制（测试按路径加载 ⇒ 真动态库链路）。
    # ⚠ 路径值必须**带引号** ⇒ 宏展开后才是字符串字面量（否则测试编译不过）。
    set(_xgui_plugin_path_defs
        "XGUI_TEST_PLUGIN_GOOD_PATH=\"$<TARGET_FILE:xgui_test_plugin_fixture_good>\""
        "XGUI_TEST_PLUGIN_NOENTRY_PATH=\"$<TARGET_FILE:xgui_test_plugin_fixture_noentry>\""
        "XGUI_TEST_PLUGIN_BADABI_PATH=\"$<TARGET_FILE:xgui_test_plugin_fixture_badabi>\""
        "XGUI_TEST_PLUGIN_MISSINGCAPS_PATH=\"$<TARGET_FILE:xgui_test_plugin_fixture_missingcaps>\""
        "XGUI_TEST_PLUGIN_CONFLICT_PATH=\"$<TARGET_FILE:xgui_test_plugin_fixture_conflict>\""
        "XGUI_TEST_PLUGIN_BADARCH_PATH=\"$<TARGET_FILE:xgui_test_plugin_fixture_badarch>\"")
    foreach(_tgt xgui_unit_tests xgui_tests)
        if(TARGET ${_tgt})
            target_compile_definitions(${_tgt} PRIVATE ${_xgui_plugin_path_defs})
            foreach(_fx IN LISTS _xgui_plugin_fixtures)
                string(REPLACE ":" ";" _fx_parts "${_fx}")
                list(GET _fx_parts 0 _fx_name)
                add_dependencies(${_tgt} "xgui_test_plugin_fixture_${_fx_name}")
            endforeach()
        endif()
    endforeach()
endif()
