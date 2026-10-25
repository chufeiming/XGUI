# =============================================================================
#  XGUI — 工业级自研 GUI 内核引擎
#  顶层构建脚本（构建规范见 txt/XGUI/01_工程与代码规范.md §1）
# =============================================================================
cmake_minimum_required(VERSION 3.20)

project(XGUI
    VERSION 0.5.0
    DESCRIPTION "工业级自研 GUI 内核引擎"
    LANGUAGES C CXX)

# ⚠ **构建类型必须定死**（13 篇性能基线入库的前提条件）：
#   CMake 在未指定时把 `CMAKE_BUILD_TYPE` **留空** ⇒ 编译命令里**没有任何优化旗**
#   （连 -O0 都没有）⇒ 同一场景"无优化旗"vs"Release(-O3)"相差 **5–8 倍**
#   （事件洪水实测 2.33 M/s → 9.14 M/s）⇒ **基线之间不可比**，性能门禁会给出
#   毫无意义的回退幅度。⇒ **未显式指定时一律取 Debug**（带 -g -O0）；
#   性能基线必须**显式**用 Release（`tools/build_wsl.sh release` 与
#   `tools/benchgate.py` 的 A/B 构型已如此传参）。
#   ⚠ 这只影响"没传 CMAKE_BUILD_TYPE"的 configure；显式传入的一律优先。
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Debug" CACHE STRING "构建类型（Debug/Release/RelWithDebInfo/MinSizeRel）" FORCE)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 全局选项
# ─────────────────────────────────────────────────────────────────────────────
option(XGUI_BUILD_TESTS   "构建测试目标"                ON)
option(XGUI_BUILD_BENCH   "构建性能基准目标"            ON)
option(XGUI_BUILD_SHARED  "构建动态库（默认静态）"       OFF)
# ⚠ **本选项当前"没有效果"**（2026-10-22 负责人订正）：
#   仓内**没有任何** FetchContent / find_package(GTest) ⇒ 它既不拉取也不启用
#   GoogleTest。00 篇 §170 与 16 篇 §110 早已如实标注「GTest 运行器尚未落地」
#   ⇒ 先前只有**这里**与 README 还在承诺"拉取"，属"头在说谎"的**构建面变体**。
#   ⇒ 保留选项名（既有脚本传 `-DXGUI_WITH_GTEST=OFF` 仍不报错，且为 16 篇 §3
#     的目标形态留槽位），但**默认值改 OFF**、帮助文本如实写明"尚未落地"。
option(XGUI_WITH_GTEST    "GTest 兼容运行器（16 篇 §3：尚未落地；本选项当前无任何效果）" OFF)
option(XGUI_WITH_FREETYPE "启用 FreeType 对照后端（非核心）" OFF)
option(XGUI_ENABLE_ASAN   "启用地址消毒器"              OFF)

set(XGUI_SANITIZE "" CACHE STRING "消毒器类型：address/undefined/thread/fuzz（空=无）")
set_property(CACHE XGUI_SANITIZE PROPERTY STRINGS "" address undefined thread fuzz)

# 头文件与源码根
set(XGUI_INCLUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include")
set(XGUI_SRC_DIR      "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(XGUI_TESTS_DIR    "${CMAKE_CURRENT_SOURCE_DIR}/tests")
set(XGUI_TOOLS_DIR    "${CMAKE_CURRENT_SOURCE_DIR}/tools")

# ─────────────────────────────────────────────────────────────────────────────
# 编译选项
#
# 设计说明（为何这么设）：
#   · -fno-exceptions / -fno-rtti：内核核心禁异常与 RTTI（01 篇 §1）。这不是
#     "风格偏好"，而是让"内核抛异常穿越 ABI"在编译期就不可能发生。
#   · -Werror：零告警是门禁 G1 的底线；告警是"编译器在提醒你这里将来会出事"。
#   · Release 下保留断言（见 Diag.h）：GUI 内核的不变式违例继续运行只会把
#     故障推迟到更难定位的时机。
# ─────────────────────────────────────────────────────────────────────────────
add_library(xgui_flags INTERFACE)

if(MSVC)
    target_compile_options(xgui_flags INTERFACE
        /W4 /WX
        /permissive- /Zc:__cplusplus /Zc:preprocessor
        /utf-8
        /GR-            # 禁 RTTI
        /EHs-c-         # 禁异常
        /bigobj)
    target_compile_definitions(xgui_flags INTERFACE
        _CRT_SECURE_NO_WARNINGS
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE)
else()
    target_compile_options(xgui_flags INTERFACE
        -Wall -Wextra -Wpedantic -Werror
        -Wshadow -Wconversion -Wsign-conversion
        -Wcast-qual -Wdouble-promotion
        -fno-exceptions -fno-rtti
        -fvisibility=hidden -fvisibility-inlines-hidden)
endif()

# 消毒器（旗串必须落在**编译命令**上，挂在文件头会被 if(TARGET) 恒假吃掉——
# 这是 XK 的实战教训：旗串写错位置 → 消毒器静默失效 → CI 是假绿）
if(XGUI_SANITIZE STREQUAL "address")
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address)
elseif(XGUI_SANITIZE STREQUAL "undefined")
    # ⚠ `-fno-sanitize-recover=undefined` = **转硬**（UBSan 专用）。
    #   UBSan 默认是**可恢复**模式：发现 UB 只打印一行 "runtime error:" 然后
    #   **继续跑** ⇒ 进程退出码仍是 0 ⇒ **任何 UBSan 发现都不可能让测试变红**
    #   ⇒ 消毒器形同虚设（全量套件"全绿"跑的是没被判红的二进制）。
    #   加上它之后**遇错即止**（进程非 0 退出）⇒ UBSan 才真的能"判红"。
    #   ⚠ 编译旗与链接旗**都要带**：链接期需要消毒器运行时；
    #     ⚠ 该旗**不是** `-fno-sanitize=`（后者 = 显式关闭消毒器，别混）。
    add_compile_options(-fsanitize=undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
    add_link_options(-fsanitize=undefined -fno-sanitize-recover=undefined)
elseif(XGUI_SANITIZE STREQUAL "thread")
    # ⚠ TSan 需要 **PIE**：gcc 15 默认开，但若换工具链不默认 PIE ⇒ 链接期
    #   直接失败（TSan 运行时要求可重定位的地址空间）。显式钉住，免得换机器
    #   时才发现"TSan 构型编不过"。（实测：本机 gcc 15.2 默认 PIE ⇒ 显式加与
    #   不加行为一致，纯粹是健壮性。）
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer -fPIE)
    add_link_options(-fsanitize=thread -pie)
elseif(XGUI_SANITIZE STREQUAL "fuzz")
    # ★ **本分支不挂全局 `-fsanitize=fuzzer`** —— 旗串的作用域见下方
    #   「libFuzzer 旗串作用域」块。理由：libFuzzer 运行时**自带 `main`**
    #   ⇒ 全局挂 ⇒ 凡是自带 `main` 的目标在**链接期**报
    #   `multiple definition of 'main'` ⇒ **整个构型构建失败**
    #   ⇒ 这条入口此前一直是**构造性坏**的（只交付代码、从未构建成功）。
endif()

# ─────────────────────────────────────────────────────────────────────────────
# libFuzzer 旗串的**作用域**（负责人裁定 2026-10-24）
#
#   ⚠ **根因**：libFuzzer 运行时**自带 `main`** ⇒ 把 `-fsanitize=fuzzer` **全局**
#     挂上 ⇒ 凡是自带 `main` 的目标（本仓的测试 / 示例 / 工具共 14 个）在
#     **链接期**报 `multiple definition of 'main'` ⇒ 整个构型构建失败
#     ⇒ `-DXGUI_SANITIZE=fuzz` 这条入口一直是**构造性坏**的。
#
#   ⇒ **拆成两段**：
#     · **ASan 部分全局挂** —— ASan **不提供 `main`** ⇒ 不与任何自带 `main` 的
#       目标冲突；且**库代码也被插桩** ⇒ ASan 看得见**库内**的越界/泄漏
#       （只插桩靶子的话 ⇒ 靶子里调用库的那段是干净的 ⇒ 漏检）。
#     · **fuzzer 部分只挂 fuzz 靶子** —— 由 `tests/Fuzz/CMakeLists.txt` 用
#       `target_compile_options` / `target_link_options` **精确落位**
#       ⇒ **不污染**其它目标。
#
#   ★ 判定依据（负责人实跑）：在**全局**挂 fuzzer 旗的构型里，14 个自带 `main`
#     的目标全部链接失败；把旗串收窄到 fuzz 靶子后 ⇒ 整棵树构建通过。
# ─────────────────────────────────────────────────────────────────────────────
if(XGUI_SANITIZE STREQUAL "fuzz" OR XGUI_FUZZ_LIBFUZZER)
    add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address)
endif()

# C++20
target_compile_features(xgui_flags INTERFACE cxx_std_20)

# 公共头作为 target 的 PUBLIC include 目录——**跨模块只允许 include 公共头**，
# depscan 门禁（G4）机械校验这一点。
target_include_directories(xgui_flags INTERFACE
    $<BUILD_INTERFACE:${XGUI_INCLUDE_DIR}>
    $<INSTALL_INTERFACE:include>)

# ─────────────────────────────────────────────────────────────────────────────
# 分层库收集
#
# 目录名 → 库名映射（00 篇 §3 的 10 层）：
#   Core Platform Draw Text Render Input Layout Widget Shell App
#
# 每个层一个静态库，依赖方向**只允许向下**（门禁 G4 depscan 强制）。
# 公共头永远留在模块父级（include/XGUI/<Layer>/），子目录只放实现 ⇒ API 零破坏。
# ─────────────────────────────────────────────────────────────────────────────
set(XGUI_LAYERS Core Platform Draw Text Render Input Layout Widget Shell App)

set(XGUI_LAYER_LIBS "")
set(XGUI_CONSUMED_STUB_SRCS "")
set(prev_layer "")
foreach(layer IN LISTS XGUI_LAYERS)
    set(layer_dir "${XGUI_SRC_DIR}/${layer}")
    if(NOT EXISTS "${layer_dir}")
        continue()
    endif()

    file(GLOB_RECURSE layer_srcs CONFIGURE_DEPENDS
         "${layer_dir}/*.cpp" "${layer_dir}/*.c")
    if(NOT layer_srcs)
        continue()
    endif()

    # ── 骨架期桩**并入本层库**（而不是单独的 xgui_stubs 归档）──────────────
    #
    #  2026-10-23 负责人裁定（批次 5 冻结时实测暴露的**链接期缺口**）：
    #  此前 `src/Stubs/<layer>_stubs.cpp` 被编成独立的 `xgui_stubs` 静态归档，
    #  而**那个归档不被任何可执行文件链接** ⇒ 公共头承诺的导出在**链接期**
    #  仍然缺失 ⇒ 任何**真的调用**骨架期 API 的代码都会**链接失败**。
    #  ⇒ 头注释里"每个导出函数都必须**有符号**"的承诺**只做到了源码扫描层**，
    #    没做到**链接层** ⇒ "幽灵 API"在链接期照样咬人。
    #  ⇒ 修法：把 `<layer>_stubs.cpp` **并进该层自己的库** ⇒ 层的公共面在
    #    链接期**一定**有符号（真实现优先，桩兜底）。
    #
    #  ⚠ **为什么这样反而更安全**（旧方案的两个隐患同时消失）：
    #    ① 旧方案下若有人把 `xgui_stubs` 链进可执行文件，**静态归档的成员
    #       只在"该符号仍未定义"时才被拉入** ⇒ 桩会**遮蔽**真实现 ⇒ 整个层
    #       静默返回 XG_NOT_IMPLEMENTED（假死）而**链接期不报重复符号**。
    #       （实测 `tools/xsnapshot/build_local.sh` 正是"有就链"⇒ 该隐患真实存在。）
    #    ② 新方案下桩与真实现**同属一个库** ⇒ 若真实现落地而桩未摘除，
    #       会得到**重复符号的硬错误**（响亮失败）⇒ 而不是静默遮蔽。
    #  ⇒ 真实实现落地后重跑 `python3 tools/gen_stubs.py` 即自动摘除对应桩。
    string(TOLOWER "${layer}" _xgui_layer_lower)
    file(GLOB _xgui_layer_stub_srcs CONFIGURE_DEPENDS
         "${XGUI_SRC_DIR}/Stubs/${_xgui_layer_lower}_stubs.cpp")
    if(_xgui_layer_stub_srcs)
        list(APPEND layer_srcs ${_xgui_layer_stub_srcs})
        list(APPEND XGUI_CONSUMED_STUB_SRCS ${_xgui_layer_stub_srcs})
        message(STATUS "XGUI: ${layer} 层并入骨架期桩 ${_xgui_layer_stub_srcs}")
    endif()

    set(layer_lib "xgui_${layer}")
    add_library(${layer_lib} STATIC ${layer_srcs})
    target_link_libraries(${layer_lib} PUBLIC xgui_flags)
    # 私有 include 根：`src/` 让层内实现可用 "Core/Internal/Store.h" 这类
    # **模块根相对路径**引用 Internal 私有头（公共头永远看不到它们）。
    target_include_directories(${layer_lib} PRIVATE "${XGUI_SRC_DIR}")

    # 依赖只向下：上一层可依赖下一层，反之禁止
    if(prev_layer AND TARGET ${prev_layer})
        target_link_libraries(${layer_lib} PUBLIC ${prev_layer})
    endif()

    list(APPEND XGUI_LAYER_LIBS ${layer_lib})
    set(prev_layer ${layer_lib})
endforeach()

# ⚠ **孤儿桩必须当场报错**（不许静默）：`src/Stubs/` 下若存在**没有对应层**去
#   消费的桩文件（例如 `component_stubs.cpp` —— Component 是**可选库**，不在
#   XGUI_LAYERS 里），它就**不会被任何目标编译** ⇒ 该层的公共面在链接期
#   **仍然缺符号** ⇒ "幽灵 API"从源码扫描层的盲区里溜回来了。
#   ⇒ 配置期就**响亮失败**，而不是等某天链接报错才发现。
file(GLOB XGUI_ALL_STUB_SRCS CONFIGURE_DEPENDS "${XGUI_SRC_DIR}/Stubs/*.cpp")
set(XGUI_ORPHAN_STUB_SRCS "")
foreach(stub IN LISTS XGUI_ALL_STUB_SRCS)
    list(FIND XGUI_CONSUMED_STUB_SRCS "${stub}" _stub_idx)
    if(_stub_idx EQUAL -1)
        list(APPEND XGUI_ORPHAN_STUB_SRCS "${stub}")
    endif()
endforeach()
if(XGUI_ORPHAN_STUB_SRCS)
    message(FATAL_ERROR
        "XGUI: 孤儿骨架桩（没有任何层消费它们 ⇒ 链接期仍缺符号）：\n  "
        "${XGUI_ORPHAN_STUB_SRCS}\n"
        "  修法：给它对应的层（若该层在 XGUI_LAYERS 里）——骨架桩文件必须命名为 "
        "<layer>_stubs.cpp 且 layer 属于 XGUI_LAYERS；否则说明该层没有真实库，"
        "应改用该层自己的实现文件，或让 gen_stubs.py 摘除它。")
endif()

# 汇总库（对外唯一入口）
if(XGUI_LAYER_LIBS)
    add_library(xgui_core INTERFACE)
    target_link_libraries(xgui_core INTERFACE ${XGUI_LAYER_LIBS})

    # 分层库必须一并进入导出集——`xgui_core` 是 INTERFACE 目标，其传递依赖
    # 若不在同一 EXPORT 里，安装期会报 "requires target ... that is not in
    # any export set"（本次实测踩中）。
    install(TARGETS ${XGUI_LAYER_LIBS} xgui_core
            EXPORT XGUITargets
            ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    install(EXPORT XGUITargets
            FILE XGUITargets.cmake
            NAMESPACE XGUI::
            DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/XGUI")
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 安装与导出
# ─────────────────────────────────────────────────────────────────────────────
include(GNUInstallDirs)

install(DIRECTORY "${XGUI_INCLUDE_DIR}/XGUI"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp")

if(TARGET xgui_core)
    install(TARGETS xgui_flags EXPORT XGUITargets)
    install(EXPORT XGUITargets
            FILE XGUITargets.cmake
            NAMESPACE XGUI::
            DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/XGUI")
endif()

# ─────────────────────────────────────────────────────────────────────────────
# Component 层（26 篇 §2.4 / B3 批次 / E4 里程碑）
#
#  **可复用的高级控件**（Ribbon · CommandPalette · PropertyGrid · FindReplace ·
#  CodeEditor）——它们是"**机制**"而不是"业务"，故归引擎的**可选库**，
#  但**不进核心静态库**（可独立编译、独立版本、独立演进）。
#
#  ⚠ 三条边界（26 篇 §0.1 的推论，破坏了就是"归属错位"）：
#  · 只含**机制**：含业务语义的一律进示例应用；
#  · **不自行实现基础控件**：只用 L0–L7 的既有能力；
#  · **不反向依赖**：Component 依赖 L0–L7；L0–L7 **绝不**依赖 Component
#    （否则"可选库"就变成了核心的强制依赖）。
#
#  公共面：Component 的公共头**不进 include/XGUI/**（核心冻结面不得被可选库撑大）
#  ⇒ 它的公共头放在 `src/Component/` 下（与 src 各层一致的"模块根相对路径"风格），
#  由**使用者**自行 include。
# ─────────────────────────────────────────────────────────────────────────────
if(EXISTS "${XGUI_SRC_DIR}/Component")
    file(GLOB_RECURSE component_srcs CONFIGURE_DEPENDS
         "${XGUI_SRC_DIR}/Component/*.cpp"
         "${XGUI_SRC_DIR}/Component/*.c")
    if(component_srcs)
        add_library(xgui_component STATIC ${component_srcs})
        target_link_libraries(xgui_component PUBLIC xgui_flags)
        target_include_directories(xgui_component PRIVATE "${XGUI_SRC_DIR}")
        # 只向下：Component 用到 L0–L7（Widget 是它的直接基础）。
        foreach(_lvl Core Platform Draw Text Render Input Layout Widget)
            if(TARGET xgui_${_lvl})
                target_link_libraries(xgui_component PUBLIC xgui_${_lvl})
            endif()
        endforeach()
        # ⚠ **不进** xgui_core：可选库不得变成核心的强制依赖。
    endif()
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 公共头自足性检查（Header Self-Containment）
#
#  为**每个**公共头生成一个只 include 该头的 .cpp 并单独编译。
#  理由：缺 include 的头在"被别人先 include"时能蒙混过关，只在**自己被
#  第一个 include** 时才暴露——而那个报错点离错误现场很远。
#  工业级 C 库的硬要求：每个头能独立编译。
#
#  这条检查抓到过真实缺陷：Shell/Notify.h 用了 XgApplication 却没 include
#  Application.h；Shell/Tray.h 用了 XgMenu 却没 include Menu.h。
#  （lint 查不出——它不做语义分析；只有编译器能。）
# ─────────────────────────────────────────────────────────────────────────────
file(GLOB_RECURSE XGUI_PUBLIC_HEADERS
     "${XGUI_INCLUDE_DIR}/XGUI/*.h" "${XGUI_INCLUDE_DIR}/XGUI/*.hpp")
if(XGUI_PUBLIC_HEADERS)
    set(XGUI_SELFTEST_SRCS "")
    set(_self_idx 0)
    foreach(hdr IN LISTS XGUI_PUBLIC_HEADERS)
        set(_gen "${CMAKE_CURRENT_BINARY_DIR}/selftest/header_${_self_idx}.cpp")
        file(WRITE "${_gen}"
             "/* 自动生成：公共头自足性检查（每头一个 TU） */\n"
             "#include \"${hdr}\"\n"
             "int xgui_header_selftest_${_self_idx}(void) { return 0; }\n")
        list(APPEND XGUI_SELFTEST_SRCS "${_gen}")
        math(EXPR _self_idx "${_self_idx}+1")
    endforeach()
    add_library(xgui_header_selftest OBJECT ${XGUI_SELFTEST_SRCS})
    target_link_libraries(xgui_header_selftest PRIVATE xgui_flags)
    message(STATUS "XGUI: 公共头自足性检查覆盖 ${_self_idx} 个头")
    # 作为 ctest 条目：编译期失败即门禁失败
    add_test(NAME xgui_header_selftest
             COMMAND ${CMAKE_COMMAND} --build "${CMAKE_BINARY_DIR}"
                     --target xgui_header_selftest --config $<CONFIG>)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 骨架期桩实现（由 tools/gen_stubs.py 自动生成）
#
#  公共头先冻结、实现按批次推进 ⇒ 冻结与实现之间必然有"已声明未实现"的
#  窗口期。按 18 篇纪律，这段窗口期里的函数**必须有符号**且返回
#  XG_NOT_IMPLEMENTED（MILD），否则它们就是"幽灵 API"（门禁 G-幽灵 判红），
#  且"返回 OK"的假实现会制造"编译过、行为错"的假绿灯。
#
#  ⭐ **桩并入各层自己的库**（见上方分层库收集段的说明）⇒ 层的公共面在
#  **链接期**就一定有符号 ⇒ "有符号"这条承诺不再只是源码扫描层的事实。
#  ⇒ 真实实现落地后重新运行 `python3 tools/gen_stubs.py` 即可自动摘掉对应桩。
#
#  ⚠ **不再存在独立的 `xgui_stubs` 归档**：它此前不被任何可执行文件链接
#  （⇒ 骨架期 API 在链接期照样缺符号），而一旦被链接又会让桩**遮蔽**真实现
#  （静默假死，链接期不报重复符号）⇒ 两种形态都有害，故整体取消。
# ─────────────────────────────────────────────────────────────────────────────

# ─────────────────────────────────────────────────────────────────────────────
# 测试
#
# ⚠ **enable_testing() 必须在任何 add_test() 之前调用**：CMake 的
#   enable_testing() 只对其**之后**的目录生效。支撑层的自测注册在
#   examples/ 下（比 tests/ 更早 add_subdirectory），若把 enable_testing()
#   放在 tests/ 段里，支撑层自测就**静默不注册**——ctest 少了它也不知道
#   （本次实测踩中：注册数停在 10，实际应有 11）。
#   ⇒ 提到所有 add_subdirectory 之前。
# ─────────────────────────────────────────────────────────────────────────────
if(XGUI_BUILD_TESTS)
    enable_testing()
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 示例工程（examples/）
#
# 支撑层与示例**不链接进核心库**，核心层保持"零第三方运行时依赖"。
# 详见 txt/XGUI/26_示例工程设计.md。
# ─────────────────────────────────────────────────────────────────────────────
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/CMakeLists.txt")
    add_subdirectory(examples)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 引擎配套工具：绘制一致性台（drawbench）
#
#  它是 **L2/L4 的验收器**：离屏表面 → 场景录制 → PaintCmd 流 → CPU 光栅 →
#  像素缓冲 → PNG。全程无 DISPLAY，故黄金快照能在 CI 上产出。
#
#  只链接**它真正用到的层**（Core/Platform/Draw/Render），不链接 xgui_core 全家桶——
#  一是让"这条链路自己是否成立"可判定，二是避免被其它层的在途改动阻塞。
#
#  ⚠ 必须在 examples/ 之后声明：它要用支撑层的 PNG 编码器
#    （examples/Support/ImageIO.h，自研 inflate，无第三方依赖）。
# ─────────────────────────────────────────────────────────────────────────────
if(EXISTS "${XGUI_TOOLS_DIR}/drawbench/Main.cpp")
    add_executable(xgui_bench_draw "${XGUI_TOOLS_DIR}/drawbench/Main.cpp")
    target_link_libraries(xgui_bench_draw PRIVATE xgui_flags)
    foreach(_lvl Core Platform Draw Render)
        if(TARGET xgui_${_lvl})
            target_link_libraries(xgui_bench_draw PRIVATE xgui_${_lvl})
        endif()
    endforeach()
    if(TARGET xgui_support)
        target_link_libraries(xgui_bench_draw PRIVATE xgui_support)
    else()
        message(FATAL_ERROR "drawbench 需要 xgui_support（examples/Support）")
    endif()
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 控件自检台（Widget Gallery）
#
#  它是**引擎的验收器**（26 篇 §0）：输入 = 引擎自身状态，输出 = 控件外观矩阵
#  大图 + 可访问树转储 + 缺语义清单。判定"该 kind 有没有默认绘制器"必须**从
#  内部**问引擎（`XgIWidget_DefaultPaint`）——硬编码 kind 列表就会在引擎补齐
#  默认绘制器后**继续报缺口**（假红），故必须走内部查询。
#
#  ⚠ 因此它是**白盒目标**：与单元测试同样，私有 include 根 `src/` 让它能引用
#  `Widget/Internal/*`。这是「Internal 私有头只在本层内可见」的**显式例外**：
#  例外只对**白盒验收器**（tests/ 与本工具）成立——从内部观察引擎正是它们的
#  存在意义；**公共头与库目标永远不可见**。
# ─────────────────────────────────────────────────────────────────────────────
if(EXISTS "${XGUI_TOOLS_DIR}/gallery/Main.cpp")
    add_executable(xgui_gallery
        "${XGUI_TOOLS_DIR}/gallery/Main.cpp"
        "${XGUI_TOOLS_DIR}/gallery/Catalog.cpp"
        "${XGUI_TOOLS_DIR}/gallery/Render.cpp"
        "${XGUI_TOOLS_DIR}/gallery/Font.cpp")
    target_link_libraries(xgui_gallery PRIVATE xgui_flags)
    target_include_directories(xgui_gallery PRIVATE "${XGUI_SRC_DIR}")
    foreach(_lvl Core Platform Draw Text Render Input Layout Widget)
        if(TARGET xgui_${_lvl})
            target_link_libraries(xgui_gallery PRIVATE xgui_${_lvl})
        endif()
    endforeach()
    if(TARGET xgui_support)
        target_link_libraries(xgui_gallery PRIVATE xgui_support)
    else()
        message(FATAL_ERROR "xgui_gallery 需要 xgui_support（examples/Support 的 PNG 编码）")
    endif()
    if(XGUI_BUILD_TESTS)
        # 结构性缺口（该 kind 无默认绘制器）默认**不判红**、只单列计数 ⇒
        # 本条目当前是"跑得起来且既有断言全绿"，不是"画面已无空白格"。
        add_test(NAME xgui_gallery
                 COMMAND xgui_gallery
                         --out=${CMAKE_BINARY_DIR}/gallery/gallery.png
                         --manifest=${CMAKE_BINARY_DIR}/gallery/gallery.txt)
    endif()
endif()

# ─────────────────────────────────────────────────────────────────────────────
# B2 批次：引擎配套工具（a11y / ime / layoutlab / theme / stress）
#
#  这些是**验收器**（输入 = 引擎自身状态，输出 = 诊断/度量）⇒ 它们作为根的
#  **子目录**接入，才能继承根的编译旗（`-Werror -Wconversion -Wshadow
#  -Wpedantic -fno-exceptions -fno-rtti`）与消毒器旗串 ⇒ 检查器自己也被
#  同一套旗编译（否则"检查器能判红"这件事本身就不可信）。
#  每个工具自注册一个 ctest 条目（只跑 --selftest）⇒ 保证"检查器自身能判红"。
# ─────────────────────────────────────────────────────────────────────────────
foreach(_b2tool a11y ime layoutlab theme stress)
    if(EXISTS "${XGUI_TOOLS_DIR}/${_b2tool}/CMakeLists.txt")
        add_subdirectory("${XGUI_TOOLS_DIR}/${_b2tool}")
    endif()
endforeach()

# 示例层像素黄金快照台（xsnapshot）：E5 示例的"界面进黄金快照"的产出器。
#  ⚠ 它**把六个示例的 Main.cpp include 进自己的翻译单元**（拍的是示例**自己的**
#    界面，不在台子里重抄装配——重抄必漂移）⇒ 依赖示例源码已存在（源码恒在
#    仓库里，故与本处相对 examples/ 的先后无关；它是源码包含，不是构建期依赖）。
#  ⚠ 本目录已用 RUNTIME_OUTPUT_DIRECTORY 把产物固定到 <构建树>/xsnapshot/
#    ⇒ 下面的门禁条目按这一路径找产出器（门禁本身也认 <树>/tools/xsnapshot/）。
#  （接线 diff 由该组员用符号链接探针树端到端实测过：干净基线 Passed、
#     改基线一个哈希字符 ⇒ Failed；本条目的 SKIP_RETURN_CODE 77 由下方
#  「所有门禁测试统一声明 SKIP 语义」的循环自动带上。）
if(EXISTS "${XGUI_TOOLS_DIR}/xsnapshot/CMakeLists.txt")
    add_subdirectory("${XGUI_TOOLS_DIR}/xsnapshot")
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 单元/集成测试
# ─────────────────────────────────────────────────────────────────────────────
if(XGUI_BUILD_TESTS AND EXISTS "${XGUI_TESTS_DIR}/CMakeLists.txt")
    add_subdirectory(tests)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 性能基准
# ─────────────────────────────────────────────────────────────────────────────
if(XGUI_BUILD_BENCH AND EXISTS "${XGUI_TOOLS_DIR}/Bench")
    add_executable(xgui_bench
        "${XGUI_TOOLS_DIR}/Bench/Main.cpp"
        "${XGUI_TOOLS_DIR}/Bench/Bench.cpp")
    target_link_libraries(xgui_bench PRIVATE xgui_flags)
    if(TARGET xgui_core)
        target_link_libraries(xgui_bench PRIVATE xgui_core)
    endif()
endif()

# ─────────────────────────────────────────────────────────────────────────────
# 门禁钩子（工具在 tools/，为 Python 脚本；此处只注册 ctest 条目）
# 门禁本体见 01 篇 §2：G1 构建 / G2 测试 / G3 lint / G4 结构 / G5 ABI /
#                    G6 性能 / G7 内存安全 / 幽灵 API / 死选项 / 无障碍
# ─────────────────────────────────────────────────────────────────────────────
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
    # 把静态门禁注册成 ctest 条目——`ctest` 一次跑完全部门禁，
    # 避免"人记得跑门禁"这种依赖自觉的流程。
    set(XGUI_GATE_SCRIPTS lint.py depscan.py plancheck.py ghostapi.py deadopts.py
                         a11y_gate.py doc/indexcheck.py
                         # G-1~G-5 与 G-分区（E3 批次新增）：**必须进 ctest 列表**，
                         # 否则它们只被 tools/gates.py 编排 ⇒ 不受 ctest 覆盖
                         # （"门禁在跑"与"门禁每次提交都被跑"是两件事）。
                         sigcheck.py errcodecheck.py dupcheck.py crosscheck.py
                         implcheck.py partcheck.py
                         # G-码登记：公共头错误码 ⇄ 实现侧登记表双向对账（只读脚本，
                         # 抓的是「公共头加了码、实现侧查表没登记」这一类偏差）
                         coderegcheck.py
                         # G-接口 / G-导数：**必须进 ctest 列表**——它们此前**只被**
                         # tools/gates.py 编排 ⇒ CI 只跑 ctest 时这两项门禁**从不被执行**
                         # （"门禁在跑"与"门禁每次提交都被跑"是两件事；E4 收口复核时发现
                         # 该缺口复发 ⇒ 补齐）。
                         ifacecheck.py exportcount.py)
    # G-E0 失败契约门禁：**必须进 ctest 列表**——E0（失败路径不得写出参）是
    # AGENTS §3.2 / 01 篇 §6 的**通则**，此前仓内**没有任何机器检查**盯着它
    # ⇒ 这类缺陷会再生（"没人报警"不等于"没有"）。
    # ⚠ tools/e0scan.py 的**默认行为就是只读扫描**（无参运行 = 扫全仓，不写
    #   仓库任何文件）⇒ 通用循环不传参数也成立 ⇒ 可进 ctest 通用列表。
    list(APPEND XGUI_GATE_SCRIPTS e0scan.py)
    # G-文档结构：**必须进 ctest 列表**——设计篇是本仓的**唯一事实源**，而
    # "表格被多余围栏吞进代码块"这类**渲染层静默损坏**此前**没有任何机器检查**
    # 盯着 ⇒ 实测 09 篇曾因此把 4 张表 ＋ 3 个标题吞进代码块（读者看到的是竖线
    # 文本，不是表格），而全仓无人发现。
    # ⚠ tools/doc/docstruct.py 的**默认行为就是判红**（同 lint/coverage 的约定）
    #   ⇒ 通用循环不传参数也成立 ⇒ 可进 ctest 通用列表。
    # ⚠ 它用 **CommonMark 口径**的围栏状态机（带 info 串的围栏行是块内普通文本，
    #   不改状态）⇒ 不会把代码块里的 EBNF `|` 行误判成表格（朴素开关会）。
    list(APPEND XGUI_GATE_SCRIPTS doc/docstruct.py)
    # G-盒式头「导出」字段：**必须进 ctest 列表**——"头在说谎"那一族（盒式头
    # 「导出」字段列了不存在的符号）此前**没有常驻检查**⇒ 会再生。
    # ⚠ tools/boxexports.py 的**默认行为就是判红**（无参运行 = 公共面口径）⇒
    #   通用循环不传参数也成立 ⇒ 可进 ctest 通用列表。
    list(APPEND XGUI_GATE_SCRIPTS boxexports.py)
    # ⚠ **层内面口径必须显式注册**（通用循环**不传参数** ⇒ 只能跑公共面口径）：
    #   层内盒式头的「导出」字段是**散文式**的 ⇒ 不要求"全名命中"，只判**虚构符号**
    #   （口径见该工具文件头的六条细则）⇒ 这一族"小存量、但会再生"⇒ 工具的价值
    #   在**守住未来** ⇒ 必须**常驻**（否则改一次就漏一次）。
    if(EXISTS "${XGUI_TOOLS_DIR}/boxexports.py")
        add_test(NAME xgui_gate_boxexports_src
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/boxexports.py"
                         --check --scope src
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    # G-覆盖：**必须进 ctest 列表**——14 篇是覆盖进度的**唯一事实源**，它的统计
    # 数字若与表内状态列漂移，排兵/里程碑/对外汇报都建在错事实上。
    # ⚠ coverage.py 的**默认行为就是判红**（同 lint/ghostapi/abi 的约定）⇒ 通用
    #   循环不传参数也成立。若将来把默认改成"只打印"，此处必须改成显式
    #   add_test(... --check)（同 golden.py / abi.py 的处理），否则"进了 ctest
    #   列表"却什么也没查 = 假绿。
    list(APPEND XGUI_GATE_SCRIPTS coverage.py)
    # G7 消毒器门禁：**必须进 ctest 列表**（2026-10-22 补）——此前 G7 只靠
    # 人工跑 `tools/build_wsl.sh asan`，**没有任何机器检查**能发现"消毒器旗
    # 没真落到编译命令"这类静默失效（跑完了、退出码 0，而跑的是没消毒的二进制）。
    #   · tools/asan_gate.py 的**默认行为**就是核验（不传参数也成立）：
    #     ① 源码层核验四种消毒器的编译旗与链接旗齐备且未被条件包住；
    #     ② 探针层用 cmake **只配置不编译**一个临时树，断言 `-fsanitize=address`
    #        真落在**每一条**编译命令与可执行文件链接命令上。
    #   · 它返回 77 = SKIPPED（跑不了，如没有 cmake）⇒ 由下方统一的
    #     SKIP_RETURN_CODE 77 声明显示为 "Skipped"，**不得**显示成 Failed
    #     （"跑不了"与"门禁坏了"的处置完全不同）。
    list(APPEND XGUI_GATE_SCRIPTS asan_gate.py)
    # G-未定义行为（UBSan 侧）：**必须进 ctest 列表**——`asan_gate.py` 只核验
    # "消毒器旗串**落位**"，它自己文件头的注释里写明**不含**"全量套件在消毒器
    #   下无报告"这一半 ⇒ UBSan 这一侧此前是**空的**：
    #   · 根因①：UBSan 默认**可恢复**（发现 UB 只打印一行 "runtime error:" 就
    #     **继续跑** ⇒ 退出码仍是 0 ⇒ **任何 UBSan 发现都不可能让测试变红**）
    #     ⇒ 已在 `XGUI_SANITIZE=undefined` 分支补上 `-fno-sanitize-recover=undefined`
    #     （编译旗与链接旗各一份）⇒ UBSan 才真的能"判红"；
    #   · 根因②：门禁清单里**没有** UBSAN 档 ⇒ 门禁编排不会执行任何 UBSan 检查。
    #   · tools/ubsan_gate.py 的**默认行为**就是核验（不传参数也成立）：
    #     ① L1 源码层：undefined 分支的编译旗与链接旗都含转硬记号、且未被条件包住；
    #     ② L2 探针层：cmake **只配置不编译**一个临时树，断言转硬记号真落在
    #        **每一条**编译命令与可执行文件链接命令上；
    #     ③ L0 判别力自检：用**同一套旗串**编译并运行一个**故意含 UB** 的探针
    #        ⇒ 断言它确实打印 `runtime error:` 且**退出码非 0**（"门禁全绿"本身
    #        没有信息量 ⇒ 门禁必须自带已知答案的自检）。
    #   · 它返回 77 = SKIPPED（跑不了，如没有 cmake / 没有可用编译器）⇒ 由下方
    #     统一的 SKIP_RETURN_CODE 77 声明显示为 "Skipped"，**不得**显示成 Failed
    #     （"跑不了"与"门禁坏了"的处置完全不同），也**不得**当成绿。
    list(APPEND XGUI_GATE_SCRIPTS ubsan_gate.py)
    # G-线程（TSan 侧）：**必须进 ctest 列表**——此前仓内**只有** asan/ubsan 两档
    #   门禁 ⇒ TSan 档**完全没有机器检查** ⇒ "旗串写错/写偏/被关掉"这类静默失效
    #   在 TSan 上不可见（而 14 篇 §10「消毒器常驻（ASan/UBSan/TSan）」是三档的
    #   **并集** ⇒ 缺一档，整格只是"看起来常驻"）。
    #   · 根因能力已在：上方 `XGUI_SANITIZE STREQUAL "thread"` 分支**已**有
    #     `-fsanitize=thread` 的编译旗与链接旗 ⇒ **能力在，门禁缺**。
    #   · tools/tsan_gate.py 的**默认行为**就是核验（不传参数也成立）：
    #     ① L1 源码层：thread 分支的编译旗与链接旗齐备且未被条件包住；
    #     ② L2 探针层：cmake **只配置不编译**一个临时树，断言 `-fsanitize=thread`
    #        真落在**每一条**编译命令与可执行文件链接命令上；
    #     ③ L0 判别力自检：用**同一套旗串**编译并运行一个**故意数据竞争**的探针
    #        ⇒ 断言它确实打印 ThreadSanitizer 竞争报告且**退出码非 0**；
    #     ④ L3 运行层：核验真 TSan 构建树的旗串并扫全量套件的竞争报告。
    #   · 它返回 77 = SKIPPED（跑不了，如没有 cmake / TSan 运行时起不来）⇒ 由下方
    #     统一的 SKIP_RETURN_CODE 77 声明显示为 "Skipped"，**不得**显示成 Failed，
    #     也**不得**当成绿。
    list(APPEND XGUI_GATE_SCRIPTS tsan_gate.py)
    foreach(script IN LISTS XGUI_GATE_SCRIPTS)
        if(EXISTS "${XGUI_TOOLS_DIR}/${script}")
            add_test(NAME "xgui_gate_${script}"
                     COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/${script}"
                     WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        endif()
    endforeach()
    # ── G7 消毒器**全量套件**流程门禁（W-SANWIRE 接线）────────────────────
    #   ★ **必须显式注册 ＋ 显式传 --run**（两条都是硬要求）：
    #     ① **绝不**进上面的 `XGUI_GATE_SCRIPTS` 通用循环 —— 该循环**无参数**
    #        运行 ⇒ 本工具**默认 `--dry-run`**（只打印计划、**rc=0**）
    #        ⇒ ctest 记 "Passed"、`tools/gates.py` 编排记 "GREEN"
    #        ⇒ **假绿**（"跑了一遍 dry-run"被读成"消毒器全量复测通过"）。
    #     ② `--run` **必须出现在命令行里** ⇒ 任何人读这条 ctest 条目就能看出
    #        它跑的是**真跑**（判据："条目上看得见 --run"）⇒ 不依赖读日志。
    #   ★ **三档互斥**（address / undefined / thread，一次只能跑一档）
    #     ⇒ 这里**只注册一档**；换档必须**同时**改下面的档位与
    #       `tools/gates.py` 的编排条目（两侧同档 ⇒ 口径可比）。
    #   ★ **递归护栏是工具自带的**（隔离树里的 ctest 用 `-E` 排除本条目 ＋
    #     环境标记 `XGUI_SAN_SUITE_NESTED`）⇒ **不要**自己再发明一套。
    #     ⇒ 副作用：条目名必须能被工具的 `CTEST_EXCLUDE_RE` 命中 ⇒ 由
    #       `tools/selftest.py` 的守卫 `reg_san_suite_entry_recursion_excluded` 盯着。
    #   ★ "跑不了" ⇒ 工具退 **77** ⇒ 由下方统一的 SKIP_RETURN_CODE 77 声明
    #     显示为 "Skipped"（**不得当绿**）。
    #   · 档位选择与代价实测见 `.probe/w-sanwire/report.md`（负责人裁定项）。
    if(EXISTS "${XGUI_TOOLS_DIR}/sanitizer_suite_gate.py")
        # 消毒器档位（**三档互斥 ⇒ 一次一档**）。
        set(XGUI_SAN_SUITE_TIER "address")
        # 工作根（隔离树 / 构建树 / 日志 / JSON 摘要的落点）。
        # ⚠ **必须在仓库之外**：仓内 ⇒ `tools/selftest.py` 要拷整仓（慢挂载 ⇒
        #   撞硬超时 ⇒ **假红**）⇒ 且 `tools/stalenum.py` 的"最新构建输入"
        #   会被它抢走 ⇒ 判读分叉。
        set(_xgui_san_suite_work_root "$ENV{XGUI_SAN_SUITE_WORK_ROOT}")
        if(NOT _xgui_san_suite_work_root)
            set(_xgui_san_suite_work_root "/var/tmp/xgui_san_suite")
        endif()
        # 外层 ctest 超时：按"最坏实测 × 4"定（与 `xgui_gate_selftest` 同族口径）。
        # ★ **必须大于工具自己的两个内层超时之和** ⇒ 让**工具自己**先退 77
        #   （ctest 记 "Skipped"）而不是撞外层硬超时（ctest 记 "Failed"
        #   ⇒ **假红**：量具自己成了阻塞点，与被测物无关）。
        # ★ 超时**可配**（配置期属性 ⇒ 改它必须**重新 configure**）。
        set(XGUI_SAN_SUITE_TIMEOUT_DEFAULT 3600)
        set(_xgui_san_suite_timeout "$ENV{XGUI_SAN_SUITE_TIMEOUT}")
        if(NOT _xgui_san_suite_timeout MATCHES "^[1-9][0-9]*$")
            set(_xgui_san_suite_timeout ${XGUI_SAN_SUITE_TIMEOUT_DEFAULT})
        endif()
        math(EXPR _xgui_san_suite_build_timeout "${_xgui_san_suite_timeout} / 2")
        math(EXPR _xgui_san_suite_ctest_timeout "${_xgui_san_suite_timeout} / 3")
        add_test(NAME xgui_gate_sanitizer_suite
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/sanitizer_suite_gate.py"
                         --run
                         --sanitizer ${XGUI_SAN_SUITE_TIER}
                         --build-timeout ${_xgui_san_suite_build_timeout}
                         --ctest-timeout ${_xgui_san_suite_ctest_timeout}
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        # ⚠ **工作根用环境变量传**，不用 `--work-dir`：工具的默认行为是**每次
        #   新建**一个工作根（`tempfile.mkdtemp`）⇒ ① 读数永远新鲜（不会有
        #   陈旧产物被当成新代码）② 编排与 ctest **并发跑也不会互相踩**
        #   （各自一个目录）⇒ 代价：每次留约 0.5 GB 在盘上（可定期清理）。
        # ★ **TMPDIR 一并指到工作根**（实测踩中）：本机 `/tmp`（16 GB tmpfs）
        #   被别的在途任务占满 ⇒ 编译器写不出临时汇编文件
        #   （"error writing to /tmp/ccXXXX.s: No space left on device"）
        #   ⇒ 构建失败 ⇒ 门禁退 77 ⇒ **判不了**（不是红，但也没有凭据）。
        #   ⇒ 门禁的**全部**临时文件都落在自己的工作根上 ⇒ 与系统 /tmp 解耦。
        set_tests_properties(xgui_gate_sanitizer_suite PROPERTIES
            TIMEOUT ${_xgui_san_suite_timeout}
            LABELS "sanitizer"
            ENVIRONMENT "XGUI_SAN_SUITE_TMPDIR=${_xgui_san_suite_work_root};TMPDIR=${_xgui_san_suite_work_root}")
    endif()
    # 黄金快照门禁：**必须显式传 --check**。通用门禁列表不传参数，而
    # golden.py 的三种模式（record/check/report）互斥且都需要显式指定——
    # 漏传会走到"既非 record 也非 check"的分支而报错退出。
    # （这条是我把 golden.py 加进通用列表时漏掉的接线，已补。）
    if(EXISTS "${XGUI_TOOLS_DIR}/golden.py")
        add_test(NAME xgui_gate_golden
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/golden.py" --check
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        # ⚠ **必须把构建目录告诉门禁**（2026-10-23 负责人修正）：golden.py 找
        #   产出者（producer）时用的是 `XGUI_GOLDEN_BIN_DIR`，默认 `<repo>/build`
        #   ⇒ 在**隔离构建树**（构建目录名不是 build/）里根本找不到产出者 ⇒
        #   场景被判"产出者不存在" ⇒ **判不了**（如实 SKIP）⇒
        #   **像素级回归网在隔离树里等于没跑**（"全绿"其实什么都没验）。
        #   ⇒ 显式传 CMAKE_BINARY_DIR ⇒ 隔离树里也能真正比对像素。
        set_tests_properties(xgui_gate_golden PROPERTIES
            ENVIRONMENT "XGUI_GOLDEN_BIN_DIR=${CMAKE_BINARY_DIR}")
    endif()
    # 示例层像素黄金快照门禁：必须显式传 --check（三模式互斥）。
    # 产出器路径 = <构建树>/xsnapshot/xgui_examplesnap（由 tools/xsnapshot/CMakeLists.txt
    # 的 RUNTIME_OUTPUT_DIRECTORY 固定）⇒ 无需额外参数。
    if(EXISTS "${XGUI_TOOLS_DIR}/examplesnap_gate.py")
        add_test(NAME xgui_gate_examplesnap
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/examplesnap_gate.py"
                         --check --build-dir=${CMAKE_BINARY_DIR}
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    # 骨架桩同步门禁（G-骨架桩）：**必须显式传 --check**。
    # ⚠ **绝不能**把它加进上面的 `XGUI_GATE_SCRIPTS` 通用循环：该循环**无参数**
    #   运行，而 `tools/gen_stubs.py` 的**默认动作是写文件**（生成/覆盖
    #   src/Stubs/、删除过期桩文件）⇒ 进循环 ⇒ **跑一次 ctest 就改仓库** ⇒ 事故。
    #   与 golden.py / abi.py / benchgate.py 同理：模式互斥的门禁一律**显式注册**。
    # ⚠ `--check` 模式**只读**：桩文件与公共头不同步、或有过期桩文件 ⇒ 判红并点名。
    if(EXISTS "${XGUI_TOOLS_DIR}/gen_stubs.py")
        add_test(NAME xgui_gate_gen_stubs
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/gen_stubs.py" --check
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    # G-提交信息门禁：提交信息的 `Changed-Paths:` trailer ⇄ 该笔 diff 的文件集
    #   （纪律 12「提交信息必须与该笔实际内容逐项对应」的**机械化**）。
    #   ⚠ **必须显式传 --since <tag>**：约定生效点（`commitmsg-baseline`）之前的
    #     提交没有 trailer ⇒ 不该被扫；生效点之后的每一笔都必须带 trailer。
    #   ⚠ **不得**把它加进 `XGUI_GATE_SCRIPTS` 通用循环：那个循环**无参数**运行
    #     ⇒ 本门禁缺 `--since` ⇒ 退成用法错（rc=2）⇒ 恒红。
    #   ⚠ 扫描面为空 ⇒ 工具返回 **77（SKIPPED）** ⇒ ctest 显示 "Skipped"
    #     ⇒ **不得当绿**（由下面的 SKIP_RETURN_CODE 统一声明）。
    if(EXISTS "${XGUI_TOOLS_DIR}/commitmsg.py")
        add_test(NAME xgui_gate_commitmsg
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/commitmsg.py"
                         --check --since commitmsg-baseline
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    # G-清单工具的判别力自检：正例绿 ＋ 每条判据各一个负例必须报红
    #   ⇒ 守住"这个工具不是空壳"。
    #   ⚠ **不得**进通用循环：那个循环无参数运行 ⇒ 本工具要求显式 `--self`。
    if(EXISTS "${XGUI_TOOLS_DIR}/manifest.py")
        add_test(NAME xgui_gate_manifest_selftest
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/manifest.py" --self
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    # ⚠ **SKIP_RETURN_CODE 77**：ctest 默认把 77 当**失败**，必须显式声明才显示
    #   "Skipped"。门禁"跑不了"（如快照基线尚未生成）时返回 77 是**如实登记**，
    #   但若不声明这个属性，ctest 就会显示 Failed —— 于是"未建基线"变成了
    #   "门禁坏了"，两者的处置完全不同。
    set(XGUI_SKIP_RETURN_CODE 77)
    if(EXISTS "${XGUI_TOOLS_DIR}/abi.py")
        add_test(NAME xgui_abi_check
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/abi.py" --check
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    # ── G5b — ABI **纯追加**判据（历史快照 ⇒ 当前公共面的**逐条集合差**）──────
    # ★ **必须显式注册 ＋ 显式传 --check-append-only**（两条都是硬要求）：
    #   ① **绝不**进上面的 `XGUI_GATE_SCRIPTS` 通用循环 —— 该循环**无参数**运行
    #      ⇒ `abi.py` 的默认动作是**打印帮助并退 2**（用法错）⇒ 恒红；
    #      更要紧的是：通用循环跑的是 `--check`，而 `--check` **只**证明
    #      「快照 == 当前公共面」⇒ **证明不了**「历史没被破坏」
    #      （删掉一个既有枚举条目**再重拍快照** ⇒ `--check` 照样 rc=0
    #      ⇒ 既有 ABI 被静默破坏而门禁全绿 —— 23 篇台账登记的缺口形态）。
    #   ② `--check-append-only` **必须出现在命令行里** ⇒ 任何人读这条 ctest
    #      条目就能看出它跑的是**哪一档**判据（不依赖读日志）。
    # ★ 与 `xgui_abi_check` 是**两个正交**的判据：前者问「当前面 == 当前基线」，
    #   后者问「当前面 ⊇ 上一版本历史基线（逐条集合差）」⇒ **两条都绿**才叫
    #   "既有 ABI 一条未动"⇒ **少任何一条都留缺口**。
    # ⚠ "跑不了"（没有历史基线 / 历史基线缺指纹旁证 / 公共面有条件编译）
    #   ⇒ 工具退 **77** ⇒ 由下方统一的 SKIP_RETURN_CODE 77 声明显示为
    #   "Skipped"（**不得当绿**：那是"判不了"，不是"通过"）。
    if(EXISTS "${XGUI_TOOLS_DIR}/abi.py")
        add_test(NAME xgui_abi_append_only
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/abi.py"
                         --check-append-only
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    # 门禁自检（负例验证）：每个门禁都必须**能判红**。
    # 一个坏掉的门禁比没有门禁更危险——它不报红，看起来"全绿"，实际什么都没查。
    #
    # ⚠ **超时按"最坏实测 × 4"定，不按"典型实测"定**（负责人裁定 2026-10-24）：
    #   `selftest.py` 一次要跑**上百个回归子项**、每项都另起子进程 ⇒ 其**运行时长
    #   本质上随机器负载波动**。同一棵树、同一提交的三次实测：
    #   近空闲 **82.30s** ／ load average 23（36 核）**249.39s** ／ 更重负载 **>300s**。
    #   ⇒ 原来的 300s 上限在**忙碌机器上会把"机器忙"变成"产品红"**
    #   ⇒ 与 AGENTS §3.1「**判不了就跳过（77/SKIP），不得当红**」相悖
    #   （负载导致的超时**不是**判据失败，是**环境未就绪**）。
    #   ⇒ 取 **1200s**（＝最坏实测的 4 倍，仍是**有限**超时，不会挂死）。
    #   ★ **这不是放宽判据**：判据本身一字未动（仍须"检查项全过、失败项 0"），
    #   改的只是**量具的外层超时**。
    # ⚠ **超时可配**（2026-10-25，W-SELFTIMEOUT）：环境变量 `XGUI_SELFTEST_TIMEOUT`
    #   （秒）在**配置期**覆盖 ctest 的 TIMEOUT。默认值是**具名常量**
    #   `XGUI_SELFTEST_TIMEOUT_DEFAULT`（出处＝上面那段 2026-10-24 裁定：
    #   "最坏实测 × 4"＝1200s；**仍是有限超时**，不会挂死）。
    #   ⇒ 改它必须**重新 configure**（TIMEOUT 是 ctest 的**测试属性**，配置期固化）。
    set(XGUI_SELFTEST_TIMEOUT_DEFAULT 1200)
    set(_xgui_selftest_timeout "$ENV{XGUI_SELFTEST_TIMEOUT}")
    if(NOT _xgui_selftest_timeout MATCHES "^[0-9]+$")
        set(_xgui_selftest_timeout ${XGUI_SELFTEST_TIMEOUT_DEFAULT})
    endif()
    # ★ **负责人订正（2026-10-25）**：**0 不是"不限时"，是"永久跳过"**。
    #   ctest 的约定里 `TIMEOUT 0` ＝ 不限时 ⇒ 运维很可能顺手填 0 想表达"别超时"
    #   ⇒ 但本仓的预算口径是 `预算 = TIMEOUT × 90%` ⇒ 预算 0 ⇒ 脚本**一进门就
    #   判定"预算耗尽"** ⇒ **永远退 77** ⇒ ctest 永远记 `Skipped`
    #   ⇒ 该门禁**静默地再也跑不起来了**（不是红、不是绿 ⇒ 典型**静默缺口**）。
    #   ⇒ 处置：把 `0`（以及任何非正数）视为**非法** ⇒ 回落到具名默认值，
    #     并在**配置期**打印告警（必须**看得见**，不得静默改写调用方的意图）。
    if(_xgui_selftest_timeout MATCHES "^0+$")
        message(WARNING
            "XGUI_SELFTEST_TIMEOUT=${_xgui_selftest_timeout} 被视为**非法值**"
            "（0 在本仓的口径下会让 xgui_gate_selftest **永远退 77**）"
            " ⇒ 已回落到默认值 ${XGUI_SELFTEST_TIMEOUT_DEFAULT} 秒。"
            " 想要更长的预算请填一个**正整数**。")
        set(_xgui_selftest_timeout ${XGUI_SELFTEST_TIMEOUT_DEFAULT})
    endif()
    # ★ **预算取 TIMEOUT 的 90%**：让脚本**自己**先退 77（ctest 记 **Skipped**）
    #   ⇒ 不会撞 ctest 的硬超时（撞硬超时会被 ctest 记成 **Failed** ⇒ **假红**：
    #   量具自己成了阻塞点，与被测物无关）。
    math(EXPR _xgui_selftest_budget "${_xgui_selftest_timeout} * 9 / 10")
    if(EXISTS "${XGUI_TOOLS_DIR}/selftest.py")
        # 临时根：配置期若已给 `XGUI_SELFTEST_TMPDIR` ⇒ 作为**默认值**传下去
        #   （运行期同名环境变量仍可覆盖它 ⇒ 优先级见 selftest.py 的说明）。
        set(_xgui_selftest_args --budget ${_xgui_selftest_budget})
        if(DEFINED ENV{XGUI_SELFTEST_TMPDIR})
            list(APPEND _xgui_selftest_args --tmpdir "$ENV{XGUI_SELFTEST_TMPDIR}")
        endif()
        add_test(NAME xgui_gate_selftest
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/selftest.py"
                         ${_xgui_selftest_args}
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(xgui_gate_selftest PROPERTIES TIMEOUT ${_xgui_selftest_timeout})
    endif()
    # G6 性能门禁：**必须显式传 --check**（record/check 互斥），且它走**同会话 A/B**
    # 紧邻配对测量（首次需为基线版本建独立 worktree + 独立构建目录，约 1 分钟）⇒
    # 超时给足。它返回 77 表示"不可信、跳过"⇒ 统一 SKIP 语义由下面的循环声明。
    if(EXISTS "${XGUI_TOOLS_DIR}/benchgate.py")
        add_test(NAME xgui_gate_benchgate
                 COMMAND ${Python3_EXECUTABLE} "${XGUI_TOOLS_DIR}/benchgate.py" --check
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(xgui_gate_benchgate PROPERTIES TIMEOUT 600)
    endif()
    # 所有门禁测试统一声明 SKIP 语义
    get_property(_xgui_gate_tests DIRECTORY PROPERTY TESTS)
    foreach(_t IN LISTS _xgui_gate_tests)
        if(_t MATCHES "^xgui_(gate|abi|support)")
            set_tests_properties(${_t} PROPERTIES SKIP_RETURN_CODE ${XGUI_SKIP_RETURN_CODE})
        endif()
    endforeach()
endif()
