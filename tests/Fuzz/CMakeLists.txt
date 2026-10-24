# =============================================================================
#  XGUI 模糊测试层（tests/Fuzz）
#
#  规范见 txt/XGUI/16_测试规范.md §3/§4（测试六层与模糊测试靶子）。
#
#  ⚠ **本目录自包含**：它自己定义目标、自己注册 ctest 条目 ⇒ 负责人只需在
#    `tests/CMakeLists.txt` 里加一行 `add_subdirectory(Fuzz)` 即可接线。
#
#  ── 两条交付路径 ───────────────────────────────────────────────────────────
#   ① **主路径（确定性驱动）**：gcc 即可构建，**进 ctest**。
#      固定种子 + 固定迭代数 + 有界时间 ⇒ 同一份语料每次跑结果完全一致
#      （可逐字节比对输出）。ASan 构型下跑同一套语料 ⇒ 消毒器不报。
#   ② **兼容路径（clang + libFuzzer）**：`-DXGUI_SANITIZE=fuzz`（根脚本会给
#      全局加上 `-fsanitize=address,fuzzer`）⇒ 每个靶子单独出一个可执行文件，
#      入口是 `LLVMFuzzerTestOneInput`。
#      ⚠ 该路径**未经实跑验证**（**原因不是缺 clang**）：本机构**有 clang
#        21.1.8**，但 HEAD 侧 `src/Render` 残留两处 `-Werror=unused-variable`
#        （全局互斥量在该构型下未被引用）⇒ **构建被挡住** ⇒ 该路径只交付代码。
#        ⇒ 这两句挡箭牌在上述告警被清掉后即失效 ⇒ 别把它当长期结论。
#
#  ── 语料位置 ───────────────────────────────────────────────────────────────
#  语料根目录在**编译期**烧进目标（`XGUI_FUZZ_SEED_ROOT`）⇒ ctest 不依赖
#  工作目录 ⇒ 任何 cwd 下跑结果一致。
# =============================================================================

option(XGUI_FUZZ_LIBFUZZER
       "构建 clang+libFuzzer 入口（需要 clang 与 -fsanitize=fuzzer）" OFF)

# `-DXGUI_SANITIZE=fuzz` 时根脚本已挂上 libFuzzer 运行时 ⇒ 自动切到兼容路径。
if(XGUI_SANITIZE STREQUAL "fuzz")
    set(_xgui_fuzz_libfuzzer ON)
else()
    set(_xgui_fuzz_libfuzzer ${XGUI_FUZZ_LIBFUZZER})
endif()

set(xgui_fuzz_common_srcs
    Common/FuzzCommon.cpp
    Common/FuzzContext.cpp
    Common/FuzzCorpus.cpp)

set(xgui_fuzz_target_srcs
    Targets/FuzzStyle.cpp
    Targets/FuzzImage.cpp
    Targets/FuzzText.cpp
    Targets/FuzzLayout.cpp
    Targets/FuzzEvent.cpp
    Targets/FuzzFont.cpp
    Targets/FuzzPng.cpp
    Targets/FuzzBundle.cpp)

# 语料根目录（**必须用正斜杠**：反斜杠会落进 C 字符串字面量变成转义序列）。
file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/Seeds" _xgui_fuzz_seed_root)

# ─────────────────────────────────────────────────────────────────────────────
# ① 确定性驱动（主路径）
# ─────────────────────────────────────────────────────────────────────────────
if(NOT _xgui_fuzz_libfuzzer)
    add_executable(xgui_fuzz
        Driver/FuzzMain.cpp
        ${xgui_fuzz_common_srcs}
        ${xgui_fuzz_target_srcs})
    target_include_directories(xgui_fuzz PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    # ⚠ **层内私有头的 include 根**（`src/`）：字体与 PNG 两个解析器靶子是
    #   **白盒**——它们直引层内入口（`Text/Internal/FontEngine.h`、
    #   `Draw/Internal/PngCodec.h`）⇒ 公共面**没有**这两个解析器的字节级
    #   装载入口（详见 targets/FuzzTarget.h 的说明）。
    #   ⚠ 这与 `tests/CMakeLists.txt` 的 `xgui_add_test_executable` 同口径
    #   （单元测试允许白盒，集成测试不允许）。
    target_include_directories(xgui_fuzz PRIVATE "${XGUI_SRC_DIR}")
    target_link_libraries(xgui_fuzz PRIVATE xgui_flags)
    if(TARGET xgui_core)
        target_link_libraries(xgui_fuzz PRIVATE xgui_core)
    endif()
    target_compile_definitions(xgui_fuzz PRIVATE
        XGUI_FUZZ_SEED_ROOT="${_xgui_fuzz_seed_root}")

    # 语料模式：跑种子集 + 固定迭代数的确定性变异。
    add_test(NAME xgui_fuzz COMMAND xgui_fuzz)
    set_tests_properties(xgui_fuzz PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)

    # 判据自证模式：合成对照 + 引擎级正负例 + 变异自证。
    # ⚠ **它与语料模式是两条独立证据**：前者证明"判据会红"，后者证明"没红"。
    add_test(NAME xgui_fuzz_selfcheck COMMAND xgui_fuzz --selfcheck)
    set_tests_properties(xgui_fuzz_selfcheck PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)

    # ── 两个解析器靶子的**单靶子条目**（2026-10-23 新增）────────────────────
    #
    # ⚠ **为什么要单靶子条目**：全量条目（xgui_fuzz / xgui_fuzz_selfcheck）
    #   已经把新靶子跑在里面了 ⇒ 单靶子条目**不是**为了"多跑一遍"，而是为了
    #   让复核者能**只看某一个解析器**的读数（cases= / 违规数 / 自证结论），
    #   而不必从全量输出里挑行。
    # ⚠ **过滤器必须命中至少一个靶子**（驱动层校验 ⇒ 拼错名字直接退出码 2）
    #   ⇒ 不会出现"跑 0 个靶子却报 PASS"的静默缺口。
    add_test(NAME xgui_fuzz_font COMMAND xgui_fuzz --target=font)
    set_tests_properties(xgui_fuzz_font PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
    add_test(NAME xgui_fuzz_font_selfcheck COMMAND xgui_fuzz --selfcheck --target=font)
    set_tests_properties(xgui_fuzz_font_selfcheck PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
    add_test(NAME xgui_fuzz_png COMMAND xgui_fuzz --target=png)
    set_tests_properties(xgui_fuzz_png PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
    add_test(NAME xgui_fuzz_png_selfcheck COMMAND xgui_fuzz --selfcheck --target=png)
    set_tests_properties(xgui_fuzz_png_selfcheck PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)

    # ── 资源包解析器的**单靶子条目**（2026-10-23，W-Y）───────────────────────
    #
    # ⚠ 资源包（`XGUIBUNDLE1`）是**公共头已承诺、却曾无人 fuzz 兑现**的
    #   安全契约（`include/XGUI/App/Resource.h`：「资源包是不可信输入……
    #   限额检查必须在分配之前」）⇒ 单开一条目，让复核者能只看它的读数。
    add_test(NAME xgui_fuzz_bundle COMMAND xgui_fuzz --target=bundle)
    set_tests_properties(xgui_fuzz_bundle PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
    add_test(NAME xgui_fuzz_bundle_selfcheck COMMAND xgui_fuzz --selfcheck --target=bundle)
    set_tests_properties(xgui_fuzz_bundle_selfcheck PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# ② libFuzzer 兼容路径（clang + -fsanitize=fuzzer）
#
#  ⚠ **每个靶子一个可执行文件**：libFuzzer 只允许**一个**
#     `LLVMFuzzerTestOneInput` ⇒ 多靶子塞进同一个二进制会撞符号。
#     本机无 clang ⇒ 该路径**未经实跑验证**（只交付代码）。
# ─────────────────────────────────────────────────────────────────────────────
if(_xgui_fuzz_libfuzzer)
    set(_xgui_fuzz_names style image text layout event font png bundle)
    set(_xgui_fuzz_files FuzzStyle FuzzImage FuzzText FuzzLayout FuzzEvent FuzzFont FuzzPng FuzzBundle)
    list(LENGTH _xgui_fuzz_names _xgui_fuzz_count)
    set(_xgui_fuzz_index 0)
    while(_xgui_fuzz_index LESS _xgui_fuzz_count)
        list(GET _xgui_fuzz_names ${_xgui_fuzz_index} _tgt)
        list(GET _xgui_fuzz_files ${_xgui_fuzz_index} _file)
        add_executable(xgui_fuzz_${_tgt}
            ${xgui_fuzz_common_srcs}
            Targets/${_file}.cpp)
        target_include_directories(xgui_fuzz_${_tgt} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        # 层内私有头（白盒靶子；与确定性路径同口径）。
        target_include_directories(xgui_fuzz_${_tgt} PRIVATE "${XGUI_SRC_DIR}")
        target_link_libraries(xgui_fuzz_${_tgt} PRIVATE xgui_flags)
        if(TARGET xgui_core)
            target_link_libraries(xgui_fuzz_${_tgt} PRIVATE xgui_core)
        endif()
        target_compile_definitions(xgui_fuzz_${_tgt} PRIVATE
            XGUI_FUZZ_LIBFUZZER
            XGUI_FUZZ_SEED_ROOT="${_xgui_fuzz_seed_root}")
        # ⚠ 语料目录同时作为 libFuzzer 的初始语料目录：
        #   ./xgui_fuzz_style <Seeds/style> ...
        add_test(NAME xgui_fuzz_${_tgt}_libfuzzer
                 COMMAND xgui_fuzz_${_tgt} -runs=1
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/Seeds/${_tgt}")
        math(EXPR _xgui_fuzz_index "${_xgui_fuzz_index}+1")
    endwhile()
endif()
