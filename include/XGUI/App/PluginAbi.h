/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PluginAbi.h
 *  模块:   app（L9 应用与扩展） / plugin（插件 ABI 对账）
 *  职责:   插件 ABI 元数据、版本对账裁决与结构化拒绝原因
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **唯一格式 + 双符号**：插件只有**一套**格式——复用已冻结的 `XgPluginDesc` /
 *      `XgHostApi` / `XgPluginEntryFn`（签名一个字不改）；唯一**必需**的代码符号是
 *      `xg_plugin_entry_v1`，可选的**只读数据**符号是 `xg_plugin_abi_info_v1`
 *      （19 篇 §2.3.1 Q1/Q3）⇒ 宿主**不执行任何插件代码**就能完成对账。
 *
 *      **对账结论与失败分离**：版本对账的四种结果（完全相等 / minor 更小 / major 不同 /
 *      minor 更大）都是**裁决结论**而不是"调用出错"⇒ `XgPluginAbi_Verify()` 的对账
 *      路径**恒返回 `XG_OK`**，结论（允许 / 拒绝 + 结构化原因）落在裁决结构里。
 *
 *      **范围判定 + 不维护映射表**：跨边界结构体按 `structSize` **范围**判定（宿主只读
 *      `[0, structSize)`；更大 ⇒ 尾部是生产方新增的、忽略；更小 ⇒ 拒收）⇒ 跨位宽
 *      不误拒（19 篇 §2.3.1 Q6）；扩展点能力位**不维护映射表**（bit N = 扩展点 N，Q4）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、app/plugin（仅用其冻结类型）
 *  导出:   XG_PLUGIN_ENTRY_SYMBOL、XG_PLUGIN_ABI_INFO_SYMBOL、XgArchLevel、
 *          XgPluginReject、XgPluginAbiInfo、XgPluginAbiVerdict、
 *          XgPluginAbi_Verify、XgPluginAbi_Explain
 *  不变量: 对账路径恒返回 XG_OK（结论恒在裁决结构里）；未知指令集档位一律拒绝；
 *          扩展点能力位 bit N 与扩展点 N 一一对应（无映射表）
 *  线程:   immutable（纯函数，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 6 议题二：通用插件 ABI 落地——唯一格式 + 双符号 +
 *                    复用冻结类型；19 篇 §2.3 裁定的公共面落地）
 *============================================================================*/
#ifndef XGUI_APP_PLUGINABI_H
#define XGUI_APP_PLUGINABI_H

#include <stdint.h>

#include "XGUI/App/Plugin.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 插件唯一**必需**的导出代码符号名（宿主按此名取到入口函数 `XgPluginEntryFn`）。
#define XG_PLUGIN_ENTRY_SYMBOL "xg_plugin_entry_v1"

/// 插件可选导出的**只读数据**符号名（内容为 `XgPluginAbiInfo`）。
/// 宿主读它的内存即可完成对账，**不执行任何插件代码**。
#define XG_PLUGIN_ABI_INFO_SYMBOL "xg_plugin_abi_info_v1"

/**
 * @brief CPU 指令集要求档位（**只追加**；未知档位一律拒绝）。[STABLE]
 *
 * @note ⚠ **档位是"要求"不是"指令集名"**：刻度必须**跨指令集族可比**，否则
 *       "AVX 插件（高档）跑到 ARM 宿主"这类跨族比较会误判 ⇒ 刻度按**能力档位**
 *       定义（可移植 / 基线 / 扩展），"指令集 ⇒ 档位"的映射由宿主构建决定
 *       （宿主知道自己支持到哪一档）。
 * @note 插件声明的是**它要求的最低档位**；宿主声明的是**它支持的最高档位**；
 *       插件档位 > 宿主档位 ⇒ 拒绝（`XG_PLUGIN_REJECT_ARCH_UNSUPPORTED`）。
 */
typedef enum XgArchLevel {
    XG_ARCH_UNKNOWN  = 0,  ///< 未知 / 未声明（宿主按"未知 = 拒绝"处理，不猜）
    XG_ARCH_PORTABLE = 1,  ///< 可移植档：纯 C ABI，任何 XGUI 宿主都满足
    XG_ARCH_BASELINE = 2,  ///< 基线档：宿主构建时的默认最低要求
    XG_ARCH_EXTENDED = 3,  ///< 扩展档：宿主显式声明支持时才可用
    XG_ARCH_COUNT    = 4   ///< 档位总数（只追加）
} XgArchLevel;

/**
 * @brief 插件 ABI 拒绝原因（**结构化**；非 0 即拒绝）。[STABLE]
 *
 * @note 原因码是契约的一部分：同一类拒绝**必须**是同一个码 ⇒ 诊断层据此路由，
 *       调用方据此决策，**不得**用通用错误码糊弄。
 * @note `XG_PLUGIN_REJECT_SYMBOL_MISSING` / `XG_PLUGIN_REJECT_POLICY` 由**宿主装载器**
 *       产出（装载器不在本批次）；本面的 `XgPluginAbi_Verify()` 不产出这两项，
 *       但 `XgPluginAbi_Explain()` 为**每一个**原因都给出可读文本。
 */
typedef enum XgPluginReject {
    XG_PLUGIN_REJECT_NONE                = 0,  ///< 允许（无拒绝理由）
    XG_PLUGIN_REJECT_VERSION_INCOMPATIBLE = 1,  ///< ABI 主版本不同（不兼容）
    XG_PLUGIN_REJECT_VERSION_TOO_NEW      = 2,  ///< 插件的 ABI 次版本更大（插件需要更新的宿主 API）
    XG_PLUGIN_REJECT_METADATA_CONFLICT    = 3,  ///< 元数据自相矛盾（两处 ABI 版本不一致）
    XG_PLUGIN_REJECT_STRUCT_TOO_SMALL     = 4,  ///< 元数据结构长度过小（装不下宿主已知字段）
    XG_PLUGIN_REJECT_ARCH_UNKNOWN         = 5,  ///< CPU 指令集档位未知（不猜）
    XG_PLUGIN_REJECT_ARCH_UNSUPPORTED     = 6,  ///< CPU 指令集档位高于宿主支持的档位
    XG_PLUGIN_REJECT_CAPABILITY_MISSING   = 7,  ///< 宿主缺少插件声明的所需能力位
    XG_PLUGIN_REJECT_SYMBOL_MISSING       = 8,  ///< 缺少唯一必需符号（`xg_plugin_entry_v1`）
    XG_PLUGIN_REJECT_POLICY               = 9,  ///< 宿主策略拒绝（如未开启进程内加载的显式信任）
    XG_PLUGIN_REJECT_COUNT                = 10  ///< 原因总数（只追加）
} XgPluginReject;

/**
 * @brief 插件 ABI 元数据（**只读数据符号**的内容；宿主只读，插件不得修改）。[STABLE]
 *
 * @note `structSize` **打头**且按**范围**判定（不是精确相等）：宿主只读
 *       `[0, structSize)`；生产方声明的长度**更大** ⇒ 尾部是生产方新增的字段、
 *       宿主忽略；**更小** ⇒ 宿主读不到自己已知的字段 ⇒ 拒收
 *       （19 篇 §2.3.1 Q6：跨位宽下精确相等会误拒）。
 */
typedef struct XgPluginAbiInfo {
    uint32_t structSize;  ///< 本结构长度（字节）；宿主按**范围**判定，只读 [0, structSize)
    uint32_t abiVersion;  ///< 插件编译时的 ABI 版本（须与 `XgPluginDesc.abiVersion` 一致）
    uint32_t archLevel;   ///< 插件要求的 CPU 指令集档位（`XgArchLevel`；未知 ⇒ 拒绝）
    uint32_t flags;       ///< 标志位（**保留**，当前恒为 0）
} XgPluginAbiInfo;

/**
 * @brief 插件 ABI 对账裁决（**结论与失败分离**：结论在结构里，函数恒返回 XG_OK）。[STABLE]
 *
 * @note `rejectReason` 取值域为 `XgPluginReject`（0 = 允许）；以 `uint32_t` 承载是
 *       为了**跨编译器的 ABI 稳定**（枚举的底层类型由实现决定）。
 * @note `providedExtensions` 是插件提供的扩展点位：**bit N = 扩展点 N**
 *       （`N < XG_EXTENSION_POINT_COUNT`）——**不维护任何映射表**（19 篇 §2.3.1 Q4）。
 */
typedef struct XgPluginAbiVerdict {
    uint32_t structSize;         ///< 本结构长度（字节）
    uint32_t rejectReason;       ///< 拒绝原因（`XgPluginReject`；0 = 允许）
    uint32_t pluginAbiVersion;   ///< 参与对账的插件 ABI 版本（读不到时为 0）
    uint32_t hostAbiVersion;     ///< 参与对账的宿主 ABI 版本
    uint32_t archLevel;          ///< 插件声明的 CPU 指令集档位（无元数据符号时为 0）
    uint32_t requiredCaps;       ///< 插件声明的所需宿主能力位
    uint32_t missingCaps;        ///< 宿主缺失的能力位（`requiredCaps & ~hostCaps`）
    uint32_t providedExtensions; ///< 插件提供的扩展点位（bit N = 扩展点 N）
} XgPluginAbiVerdict;

/**
 * @brief 插件 ABI 版本与元数据对账（**裁决**，不是"调用失败"）。[STABLE]
 *
 * @param[in]  hostAbiVersion 宿主 ABI 版本（`XGUI_ABI_VERSION`；本头**不依赖**伞头，
 *                            故由调用方传入）。
 * @param[in]  hostArchLevel  宿主支持的 CPU 指令集档位（`XgArchLevel`；**须为已知档位**）。
 * @param[in]  hostCaps       宿主当前提供的能力位掩码。
 * @param[in]  info           插件的可选只读元数据（**可空** ⇒ 插件未导出元数据符号）。
 * @param[in]  desc           插件描述（**可空** ⇒ 尚未调用插件入口，暂无描述）。
 * @param[out] verdict        对账裁决（结论 + 拒绝原因）。
 * @return XgStatus 对账路径**恒返回** `XG_OK`；参数非法时返回 `XG_BAD_PARAM`。
 * @retval XG_BAD_PARAM verdict 为空 / 宿主档位不是已知档位 / 两个版本来源都为空
 *                      （**失败时不写出参**：裁决结构保持调用方原样）。
 * @note **对账结论不是失败**：允许与拒绝都是裁决结果 ⇒ 对账路径恒返回 `XG_OK`，
 *       结论（`verdict->rejectReason`）才决定"能不能加载"。
 * @note **版本对账四象限**（19 篇 §2.2）：完全相等 ⇒ 允许；插件 major 相同且 minor 更小
 *       ⇒ 允许；插件 major 不同 ⇒ 拒绝（`XG_PLUGIN_REJECT_VERSION_INCOMPATIBLE`）；
 *       插件 minor 更大 ⇒ 拒绝（`XG_PLUGIN_REJECT_VERSION_TOO_NEW`）。
 * @note **两处版本必须一致**：元数据符号里的版本与 `XgPluginDesc.abiVersion` 不一致
 *       ⇒ 拒绝（`XG_PLUGIN_REJECT_METADATA_CONFLICT`），**不**"取其一相信"。
 * @note **判定优先级**（先到先得）：结构过小 → 元数据自相矛盾 → 主版本不同 →
 *       次版本更大 → 指令集未知 → 指令集超档 → 能力位缺失。
 * @note **范围判定**：`info->structSize` 小于宿主已知字段的长度 ⇒ 拒绝
 *       （`XG_PLUGIN_REJECT_STRUCT_TOO_SMALL`），且宿主**不读**生产方没声明的字段；
 *       更大 ⇒ 尾部被忽略（宿主只读自己认识的那一段）。
 * @note **能力位缺失**：`desc->requiredCaps` 有宿主不提供的位 ⇒ 拒绝
 *       （`XG_PLUGIN_REJECT_CAPABILITY_MISSING`），缺失位记在 `missingCaps`。
 * @note **指令集档位对账只在元数据符号存在时进行**：符号是**可选**的 ⇒ 缺它
 *       不等于"等级未知"（宿主可另加策略）；符号存在但档位不在已知域内 ⇒ 一律拒绝
 *       （`XG_PLUGIN_REJECT_ARCH_UNKNOWN`，不猜）。
 * @note **"做不到"在本面里的形态**：由于对账结论不是调用失败，"宿主做不到"
 *       （如档位不够）**不**用状态码表达，而是用**拒绝原因**
 *       （`XG_PLUGIN_REJECT_ARCH_UNSUPPORTED`）⇒ **绝不伪成功**：做不到的插件
 *       一律被**拒绝**，不会以"允许"蒙混过关。
 * @warning 宿主档位（`hostArchLevel`）必须真实反映宿主能力 ⇒ 谎报会放行跑不动的插件。
 * @see XgPluginAbi_Explain()
 */
XgStatus XgPluginAbi_Verify(uint32_t hostAbiVersion,
                             uint32_t hostArchLevel,
                             uint32_t hostCaps,
                             const XgPluginAbiInfo* info,
                             const XgPluginDesc* desc,
                             XgPluginAbiVerdict* verdict);

/**
 * @brief 拒绝原因 → 可读文本。[STABLE]
 *
 * @param[in] reason 拒绝原因（`XgPluginReject` 的取值）。
 * @return 静态字符串指针，调用方**禁止释放**；**恒非 NULL**（未知原因返回哨兵文本）。
 * @note 文本仅供展示与日志，**不得**作为控制流依据（不解析字符串判错）。
 * @see XgPluginAbi_Verify()
 */
const char* XgPluginAbi_Explain(uint32_t reason);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_PLUGINABI_H */
