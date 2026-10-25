/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPluginFixture.h
 *  模块:   tests（单元测试） / app/plugin（插件加载器的测试夹具）
 *  职责:   插件夹具的共享契约：扩展实现体的形状、变体号与夹具实现宏
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **夹具是"一个真的动态库"**：它被编译成 **SHARED** 库并导出冻结面的两个
 *      符号（唯一必需的 `xg_plugin_entry_v1` ＋ 可选的只读元数据
 *      `xg_plugin_abi_info_v1`）⇒ 测试用**路径**加载它 ⇒ 测的是"从磁盘加载动态
 *      库"这条真链路，而不是"注册表能不能登记"。
 *
 *      **夹具不链接引擎运行时**：它只依赖冻结的 C 头（＋ 层内扩展表的布局）⇒
 *      插件侧的调用**全部经宿主给的函数指针表**⇒ 与 19 篇"插件不绑运行时"的
 *      设计一致（插件若直接链 xgui_core，会拿到**另一份**注册表 ⇒ 登记根本传不回
 *      宿主 ⇒ 那种"插件"测不到任何东西）。
 *------------------------------------------------------------------------------
 *  依赖:   无（只含标准整型；测试与夹具共用）
 *  导出:   XG_TEST_PLUGIN_IMPL_MAGIC、XgTestPluginImpl、XG_TEST_PLUGIN_VARIANT_*、
 *          XGUI_TEST_PLUGIN_EXPORT
 *  不变量: 夹具扩展实现体的首字段恒为魔数（测试据此确认"槽位里的是本插件的实现"）
 *  线程:   单线程（测试进程内顺序执行）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-PLUGIN 插件加载器测试夹具契约）
 *============================================================================*/
#ifndef XGUI_TESTS_UNIT_APP_PLUGIN_TESTPLUGINFIXTURE_H
#define XGUI_TESTS_UNIT_APP_PLUGIN_TESTPLUGINFIXTURE_H

#include <stdint.h>

/// 夹具扩展实现体的魔数（"XTPI"）：测试据此确认槽位里确实是**本插件**的实现。
#define XG_TEST_PLUGIN_IMPL_MAGIC 0x58545049u

/**
 * @brief 夹具的扩展实现体（插件通过宿主 API 登记到扩展点上的那块实现）。
 *
 * @note 字段刻意可观测：宿主能力查询的答案与宿主分配器的可用性都写在里面 ⇒
 *       测试能**从公共面读回**插件与宿主交互的结果（不需要额外的测试专用出口）。
 */
typedef struct XgTestPluginImpl {
    uint32_t magic;     ///< 恒为 `XG_TEST_PLUGIN_IMPL_MAGIC`
    uint32_t variant;   ///< 夹具变体号
    uint32_t capAnswer; ///< 宿主能力查询的返回值（1 = 宿主提供该能力）
    uint32_t allocOk;   ///< 宿主分配器是否可用（1 = 分配成功）
} XgTestPluginImpl;

/* ── 夹具变体（一个变体 = 一个动态库目标；行为差异用编译期宏表达） ─────────── */
#define XG_TEST_PLUGIN_VARIANT_GOOD         0u  ///< 正常插件：登记扩展点、申请内存
#define XG_TEST_PLUGIN_VARIANT_NO_ENTRY     1u  ///< 只导出元数据符号（**缺唯一必需符号**）
#define XG_TEST_PLUGIN_VARIANT_BAD_ABI      2u  ///< 元数据声明的 ABI 主版本不同
#define XG_TEST_PLUGIN_VARIANT_MISSING_CAPS 3u  ///< 声明了宿主给不出的所需能力位
#define XG_TEST_PLUGIN_VARIANT_CONFLICT     4u  ///< 与正常插件抢同一个扩展点
#define XG_TEST_PLUGIN_VARIANT_BAD_ARCH     5u  ///< 元数据声明的指令集档位高于宿主

/// 导出符号的可见性标注（构建带 `-fvisibility=hidden` ⇒ 不标注就导不出去）。
#if defined(__GNUC__) || defined(__clang__)
#  define XGUI_TEST_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#  define XGUI_TEST_PLUGIN_EXPORT
#endif

#endif /* XGUI_TESTS_UNIT_APP_PLUGIN_TESTPLUGINFIXTURE_H */
