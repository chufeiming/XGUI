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
#   ② **兼容路径（clang + libFuzzer）**：`-DXGUI_SANITIZE=fuzz` ⇒ 每个靶子单独出
#      一个可执行文件，入口是 `LLVMFuzzerTestOneInput`。
#      ⚠ **旗串作用域（负责人裁定 2026-10-24，已订正）**：根脚本**只全局挂 ASan**
#      （`-fsanitize=address`，ASan 不提供 `main` ⇒ 不与任何自带 `main` 的目标冲突；
#      且**库代码也被插桩** ⇒ 靶子里调库的那段不是干净的 ⇒ 不漏检）；
#      **fuzzer 旗只挂靶子**（本目录用 `target_compile_options` /
#      `target_link_options` 精确落位 ⇒ 不污染其它目标）。
#      ⚠ **为什么不能全局挂 fuzzer 旗**：libFuzzer 运行时**自带 `main`** ⇒ 全局挂 ⇒
#      凡自带 `main` 的目标在**链接期**报 `multiple definition of 'main'`
#      ⇒ **整个构型构建失败** ⇒ 那条入口此前一直是**构造性坏**的。
#      ⇒ 该路径**已实跑**（8 个 libFuzzer 靶子全部产出并真跑通过）
#      ⇒ 复算口径见 23 篇 A-069 段 ⑳。
#
#  ── 语料位置 ───────────────────────────────────────────────────────────────
#  语料根目录在**编译期**烧进目标（`XGUI_FUZZ_SEED_ROOT`）⇒ ctest 不依赖
#  工作目录 ⇒ 任何 cwd 下跑结果一致。
# =============================================================================

option(XGUI_FUZZ_LIBFUZZER
       "构建 clang+libFuzzer 入口（需要 clang 与 -fsanitize=fuzzer）" OFF)

# `-DXGUI_SANITIZE=fuzz` ⇒ 自动切到兼容路径（★ 根脚本**只全局挂 ASan**；
#   **fuzzer 旗由本目录精确挂到靶子上** ⇒ 不撞其它目标的 `main`）。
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
# ─────────────────────────────────────────────────────────────────────────────
if(_xgui_fuzz_libfuzzer)
    # ⚠ **编译期闸门（说人话）**：libFuzzer 入口只认 clang 的 `-fsanitize=fuzzer`
    #   （gcc 无此旗 ⇒ 既没有 libFuzzer 运行时也没有 `main` ⇒ 链接期只报一句
    #   "undefined reference to main"，使用者看不懂真正的原因）。
    #   ⇒ 在**配置期**就判编译器并把两条入口的用法一并写出来。
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR
            "XGUI: libFuzzer 兼容路径需要 clang（当前 CXX 编译器 = ${CMAKE_CXX_COMPILER_ID}）\n"
            "  两条入口任选其一：\n"
            "    ① cmake -DCMAKE_CXX_COMPILER=clang++ -DXGUI_FUZZ_LIBFUZZER=ON ...\n"
            "    ② cmake -DCMAKE_CXX_COMPILER=clang++ -DXGUI_SANITIZE=fuzz ...\n"
            "  ② 与 ① 的差别只在**谁来挂 fuzzer 旗**：根脚本挂**全局 ASan**"
            "（ASan 不提供 main ⇒ 不与任何自带 main 的目标冲突），"
            "**fuzzer 旗由本目录精确挂到靶子上**（不撞其它目标的 main）"
            "⇒ 两条入口现在都能构建。）")
    endif()

    # ⚠ **每个靶子的运行次数**（-runs=）：可复算的机器读数由它决定 ⇒ 做成缓存
    #   变量（命令行可覆盖），避免把会变的数字写死进本文件或文档。
    set(XGUI_FUZZ_LIBFUZZER_RUNS "256" CACHE STRING
        "libFuzzer 兼容路径每个靶子的运行次数（-runs=）")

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
        # ⚠ **本分支自足挂旗**（入口① `-DXGUI_FUZZ_LIBFUZZER=ON` 的必要条件）：
        #   入口① **不经过**根脚本的 `-DXGUI_SANITIZE=fuzz` 分支 ⇒ 旗串不会自动
        #   出现 ⇒ 靶子链接不到 libFuzzer 运行时（也没有 `main`）⇒ 链接期报
        #   "undefined reference to main"。⇒ 这里**自己**挂上
        #   `-fsanitize=address,fuzzer`（与根脚本同一口径：ASan + libFuzzer）。
        #   ⚠ 与入口② 同时使用时旗串**重复** ⇒ 无害（clang 接受重复旗）。
        target_compile_options(xgui_fuzz_${_tgt} PRIVATE
            -fsanitize=address,fuzzer -fno-omit-frame-pointer)
        target_link_options(xgui_fuzz_${_tgt} PRIVATE -fsanitize=address,fuzzer)

        # ── ctest 条目：可写语料目录落在**构建树**（不是源码树）──────────────
        #  ⚠ **为什么不能把工作目录设成源码的 Seeds 目录**：libFuzzer 会把新发现
        #   的输入与崩溃工件写进**第一个**语料目录 ⇒ 设成源码目录 ⇒ **污染源码树**
        #   （`crash-<hash>` / 新输入落进仓库）⇒ 必须给它一个构建树内的可写目录；
        #   种子目录作为**附加**语料（只读）传入。
        #  ⚠ 入口形态：`xgui_fuzz_<tgt> -runs=N <可写目录> <种子目录>`
        #   （第一个位置参数＝主语料目录＝可写；第二个＝附加语料＝只读种子）。
        set(_xgui_fuzz_work "${CMAKE_CURRENT_BINARY_DIR}/libfuzzer/${_tgt}")
        file(MAKE_DIRECTORY "${_xgui_fuzz_work}")
        add_test(NAME xgui_fuzz_${_tgt}_libfuzzer
                 COMMAND xgui_fuzz_${_tgt}
                         -runs=${XGUI_FUZZ_LIBFUZZER_RUNS}
                         "${_xgui_fuzz_work}"
                         "${CMAKE_CURRENT_SOURCE_DIR}/Seeds/${_tgt}"
                 WORKING_DIRECTORY "${_xgui_fuzz_work}")
        set_tests_properties(xgui_fuzz_${_tgt}_libfuzzer
                             PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
        math(EXPR _xgui_fuzz_index "${_xgui_fuzz_index}+1")
    endwhile()
endif()
