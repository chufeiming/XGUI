/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Runner.h
 *  模块:   tests（测试框架） / runner（用例注册与执行）
 *  职责:   测试用例注册表、执行器与统一入口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断言总数是进度事实源**：每条 CHECK 计数一次，执行器在结尾汇总。
 *      "断言数只增不减"是本仓的硬纪律——它让"测试覆盖在增长"成为可核验的事实，
 *      而不是一句口号。
 *      **用例注册用静态初始化**：全局静态对象在注册表中登记自己。代价是
 *      静态初始化顺序问题——但注册表用函数内静态对象规避了它（首次调用时构造），
 *      故不存在顺序依赖。
 *
 *      **分组（group）= 判红的位置，不是风格**：公共头的 ABI 契约断言（L2）与
 *      功能行为断言（L3）必须**分开显示**——"契约红了"与"行为红了"在 CI 上是
 *      两件事，塞进同一个二进制就分不开（见 tests/CMakeLists.txt 的两个条目）。
 *      ⇒ 每个用例**恰好**属于一个分组，两个分组的并集 = 全部用例。
 *      ⇒ 契约用例用 `XG_CONTRACT_TEST` 登记，行为用例用 `XG_TEST` 登记；
 *        **误置会被执行器判红**（不是静默跳过）——因为本框架"断言失败不中断
 *        用例"（见 Assert.h）⇒ **"某个用例压根没被跑到"没有任何自动检查能兜住**，
 *        漏跑是完全静默的。
 *
 *      **只读枚举接口**：`ListRegistered` 枚举注册表而**不执行任何用例**，
 *      `RunManifest` 逐用例打印断言数——这两条是"拆分前后逐条对账"的量具
 *      （框架本身不会告诉你"有没有用例被漏掉"，只能自己量）。
 *      ⇒ 前提是**每条用例的身份唯一**（"套件.用例名"）⇒ 登记期就有唯一性校验
 *        （同名重复注册 ⇒ 判红并点名），否则清单里会出现两条同名项、无法逐条对账。
 *------------------------------------------------------------------------------
 *  依赖:   无（测试框架自包含）
 *  导出:   namespace xgtest { Register, RunAll, RunManifest, ListRegistered,
 *                        DuplicateCount, TestCase }
 *  不变量: 每个用例至少执行一条断言（由 lint L008 辅助保证）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *      2026-10-22  rev2  加分组（TestGroup）与只读枚举/对账接口——把"契约测试"
 *                       与"行为测试"拆成两个独立二进制（契约红了与行为红了
 *                       分开显示），并让"漏跑"从静默变成判红
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev4  **订正 XG_CONTRACT_TEST 处一处不成立的注释**（XG_TEST 展开
 *                       出的符号是 static ⇒ 跨 TU 重名**链接期不报**；唯一兜底是
 *                       **注册期唯一性校验**）＋ Register() 加注册位置（file/line）
 *                       参数、TestCase 增列注册现场
 *      2026-10-24  rev5  加 **DuplicateCount()**（只读暴露注册期那份重名计数 ⇒
 *                       `--list` 能对"用例重名"判红，且与执行路径**同源同口径**）
 *============================================================================*/
#ifndef XGUI_TESTS_FRAMEWORK_RUNNER_H
#define XGUI_TESTS_FRAMEWORK_RUNNER_H

namespace xgtest {

/// 用例分组。
///
/// ⚠ **All 只作过滤值（--group=all / 合并二进制），不得用于注册**：
///   注册成 All 的用例既不属于契约也不属于行为 ⇒ 它会被两个分组二进制**同时漏掉**。
enum class TestGroup {
    Unit,      ///< L3 行为测试（功能行为 / 坏路径 / 数值与像素）
    Contract,  ///< L2 契约测试（公共头 ABI：枚举值 / 结构布局 / 句柄位 / 错误码）
    All,       ///< 仅作过滤值：全量（不分组）
};

/// 分组名（--group= 的取值）。
#define XGUI_TEST_GROUP_UNIT     "unit"
#define XGUI_TEST_GROUP_CONTRACT "contract"
#define XGUI_TEST_GROUP_ALL      "all"

/// 用例函数类型。
using TestFn = void (*)();

/// 测试用例描述。
struct TestCase {
    TestGroup  group;  ///< 所属分组
    const char* suite;  ///< 套件名
    const char* name;   ///< 用例名
    TestFn      fn;     ///< 用例函数
    const char* file;   ///< 注册处（源文件）——重名点名用
    int         line;   ///< 注册处（行号）——重名点名用
};

/// 注册一个测试用例（由 XG_TEST / XG_CONTRACT_TEST 宏在静态初始化期调用）。
///
/// ⚠ **注册期唯一性校验**：同一"套件.用例名"**重复注册** ⇒ **判红并点名**
///   （打印同名用例名 ＋ 两次注册的 file:line）⇒ 逐用例清单因此始终有分辨率。
///   file/line 是**注册现场**（宏把 __FILE__/__LINE__ 传进来）⇒ 点名能落到具体那一行。
int Register(TestGroup group, const char* suite, const char* name, TestFn fn,
             const char* file, int line);

/// 执行全部已注册用例（**不分组**），返回失败用例数（0 表示全绿）。
/// ⚠ 这是历史语义（合并二进制与自带 main 的目标用它）。
int RunAll();

/// 执行指定分组的用例，返回失败用例数（0 表示全绿）。
///
/// ⚠ **分组误置 ⇒ 判红**：注册表里出现不属于该分组的用例时，本函数**报错并返回
///   非 0**，而不是跳过它。理由："某个用例没被跑到"在本框架里没有任何自动检查
///   能兜住（断言失败不中断 ⇒ 用例照常跑完 ⇒ 漏跑完全静默）。
int RunAll(TestGroup group);

/// 执行并**逐用例**打印断言数（`MANIFEST <分组> <套件>.<用例> <断言数>`）。
/// 只增加输出，**不改动任何断言的判定**；用于"拆分前后逐条对账"。
int RunManifest();

/// 同上，但只执行指定分组。
int RunManifest(TestGroup group);

/// **只读**枚举注册表：打印 `CASE <分组> <套件>.<用例>`，**不执行任何用例**。
/// 返回枚举到的用例数。groupName 为 nullptr 或 "all" 时枚举全部。
int ListRegistered(const char* groupName);

/// 注册表里的**重名条数**（"套件.用例名"重复注册的次数；0 = 无重名）。
///
/// ⚠ **与注册期校验同源同口径**：读的就是 `Register()` 记下的那一份 ⇒ 只读路径
///   （`--list`）与执行路径（`RunAll`）对"重名"的结论**必然一致**（不会出现
///   "一个模式报红、另一个模式不报"）。
/// ⚠ **全局口径**（不随分组过滤）：注册表本身就是坏的 ⇒ 无论枚举哪个分组都
///   必须判红（与 RunAll 的 "duplicated" 计数同口径，见 Runner.cpp）。
int DuplicateCount();

/// 分组名 → 枚举；未知名返回 false（out 不被改写）。
bool ParseGroup(const char* name, TestGroup& out);

/// 枚举 → 分组名。
const char* GroupName(TestGroup group);

} // namespace xgtest

/// 定义并注册一个**行为**测试用例（L3）。
/// 用法：`XG_TEST(Core, StatusOk) { CHECK(...); }`
#define XG_TEST(suite, name)                                                       \
    static void xgtest_##suite##_##name##_body();                                  \
    static const int xgtest_##suite##_##name##_reg =                                \
        xgtest::Register(xgtest::TestGroup::Unit, #suite, #name,                   \
                         &xgtest_##suite##_##name##_body, __FILE__, __LINE__);      \
    static void xgtest_##suite##_##name##_body()

/// 定义并注册一个**契约**测试用例（L2：公共头 ABI 断言）。
///
/// ⚠ **符号名与 XG_TEST 完全一致**（同一前缀）——但这**不会**在链接期抓到重名：
///   两个宏展开出的 `xgtest_<套件>_<用例>_body` / `_reg` 都是 **static**（内部链接）
///   ⇒ **跨翻译单元（跨 TU）的同名用例互不相干**⇒ 既不报重复定义、也不报重复符号
///   ⇒ 重名会**静默**变成"两个同名用例"（逐用例清单随之失去分辨率）。
///   ⚠ 同一 TU 内的重名是**编译期**错误（同名 static 符号重复定义）⇒ 能活到运行期
///   的重名一定是**跨 TU**的。
///   ⇒ 唯一的兜底是**注册期唯一性校验**（见 Register()：同名重复注册 ⇒ 判红并点名）。
#define XG_CONTRACT_TEST(suite, name)                                               \
    static void xgtest_##suite##_##name##_body();                                  \
    static const int xgtest_##suite##_##name##_reg =                                \
        xgtest::Register(xgtest::TestGroup::Contract, #suite, #name,               \
                         &xgtest_##suite##_##name##_body, __FILE__, __LINE__);      \
    static void xgtest_##suite##_##name##_body()

#endif /* XGUI_TESTS_FRAMEWORK_RUNNER_H */
