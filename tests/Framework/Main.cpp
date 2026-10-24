/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tests（测试框架） / main（统一入口）
 *  职责:   测试进程入口：执行用例并返回失败数作为退出码
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **退出码即门禁依据**：0 = 全绿，非 0 = 有失败用例（**或注册表有重名**——
 *      `--list` 也一样）。CI 与 ctest 都只看退出码——把"摘要"打到 stdout 是给人看的，
 *      把"结论"编码进退出码是给机器看的。
 *
 *      **默认分组是编译期的**（`-DXGUI_TEST_DEFAULT_GROUP=...`）：可执行文件
 *      本身就是"哪个分组"的载体 ⇒ 裸跑 `xgui_unit_tests` 只跑行为用例，
 *      不会误跑契约用例。运行期可用 `--group=` 覆盖（对账用）。
 *
 *      ⚠ **入口不放在静态库里**：静态库的编译产物只有一份、不随消费目标而变 ⇒
 *        带编译期默认分组的入口必须由**每个可执行目标自己编译**
 *        （见 tests/CMakeLists.txt 的 xgui_add_test_executable）。
 *------------------------------------------------------------------------------
 *  依赖:   tests/framework/runner
 *  导出:   main
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *      2026-10-22  rev2  加 --group= / --list / --manifest 与编译期默认分组
 *      2026-10-24  rev3  **--list 也对"用例重名"判红**（沿用既有失败通道 ⇒ 退出码
 *                       非 0；清单内容照旧全量打印 ⇒ 不减内容）
 *============================================================================*/
#include "Framework/Runner.h"

#include "XGUI/Widget/Widget.h"

#include <cstdio>
#include <cstring>

/* 本二进制**编译期**绑定的默认分组（由 CMake 的 target_compile_definitions 传入）。
 * ⚠ 缺省为 "all"（全量）：合并二进制用它；两个分组二进制各自传自己的分组。 */
#ifndef XGUI_TEST_DEFAULT_GROUP
#define XGUI_TEST_DEFAULT_GROUP XGUI_TEST_GROUP_ALL
#endif

namespace {

void usage(const char* argv0) {
    std::printf(
        "用法: %s [--group=unit|contract|all] [--list] [--manifest]\n"
        "  --group=<g>  只执行指定分组的用例（缺省：本二进制编译期绑定的分组）\n"
        "  --list        **只读**枚举注册表（不执行任何用例）\n"
        "  --manifest   执行并逐用例打印断言数（拆分前后对账用；清单走 **stdout**，\n"
        "                内核诊断日志走 stderr ⇒ 取清单请**只重定向 stdout**）\n",
        argv0);
}

} // namespace

int main(int argc, char** argv) {
    xgtest::TestGroup group = xgtest::TestGroup::All;
    (void)xgtest::ParseGroup(XGUI_TEST_DEFAULT_GROUP, group);
    bool listOnly = false;
    bool manifest = false;

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strncmp(arg, "--group=", 8) == 0) {
            if (!xgtest::ParseGroup(arg + 8, group)) {
                std::printf("[XGUI] 未知分组：%s\n", arg + 8);
                usage(argv[0]);
                return 2;
            }
        } else if (std::strcmp(arg, "--list") == 0) {
            listOnly = true;
        } else if (std::strcmp(arg, "--manifest") == 0) {
            manifest = true;
        } else if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            std::printf("[XGUI] 未知参数：%s\n", arg);
            usage(argv[0]);
            return 2;
        }
    }

    int failed = 0;
    if (listOnly) {
        const int listed = xgtest::ListRegistered(xgtest::GroupName(group));
        std::printf("==== registered cases : %d ====\n", listed);
        /* ★ **--list 也要对"用例重名"判红**（与普通模式同口径）。
         *   理由：注册表里有重名 ⇒ 逐用例清单出现两条同名项 ⇒ **清单失去分辨率**
         *   ⇒ 清单本身就是坏的 ⇒ 只打印不判红 ⇒ "跑 --list 看看有哪些用例"这个
         *   最常用的排查动作**看不出重名** ⇒ 与普通模式（RunAll 把 duplicated 计入
         *   失败数 ⇒ 退出码非 0）**结论不一致**（同一份注册表、同一个缺陷）。
         *   ⇒ 沿用**框架既有的失败通道**：计入失败数 ⇒ 退出码非 0；**不抛异常、
         *     不 abort**（框架自身失败不得让整轮测试崩掉）。
         *   ⚠ 清单内容**照旧全量打印**（上面那行 ListRegistered 未动）⇒ 判红不会
         *     让清单少一条。
         *   ⚠ 重名的**名字 ＋ 两次注册位置**已由注册期那行「用例重名」打印（所有
         *     模式都有）⇒ 这里只**补退出码**与计数行，**不重复打印**。
         *   ⚠ 口径与注册期校验**同源**（同一份计数 ⇒ 同一个"套件.用例名"口径）⇒
         *     同一个缺陷在两个模式下的结论不会打架。 */
        const int duplicated = xgtest::DuplicateCount();
        if (duplicated > 0) {
            std::printf("duplicated    : %d  (用例重名 ⇒ 判红)\n", duplicated);
            failed += duplicated;
        }
    } else if (manifest) {
        failed = xgtest::RunManifest(group);
    } else {
        failed = xgtest::RunAll(group);
    }

    /* 退出前显式调一次引擎的关闭清扫。
     *
     * ⚠ **为什么不能只靠静态析构兜底**：ASan 的**泄漏检查发生在静态析构之前**
     *   ⇒ 各注册表析构里的兜底清扫**来不及执行**，泄漏仍会被报出来。
     *   ⇒ 必须在 `main` 返回**之前**清一次。真实应用由宿主在退出前调用同一入口
     *   （`XgWidget_Shutdown()`，见 Widget.h 的 @note）。 */
    (void)XgWidget_Shutdown();
    return failed == 0 ? 0 : 1;
}
