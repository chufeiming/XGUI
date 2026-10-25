/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PluginLoader.h
 *  模块:   app（L9 应用与扩展） / internal（插件的运行期加载器）
 *  职责:   从磁盘加载插件动态库：取符号 → ABI 对账 → 能力协商 → 登记 → 可卸载
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **两阶段对账：先读元数据、后执行插件代码**：可选的只读数据符号
 *      `xg_plugin_abi_info_v1` 在**任何插件代码被执行之前**给出 ABI 版本与指令集
 *      档位⇒ 宿主能在**不执行未验证代码**的前提下决定"要不要加载它"（19 篇 §2.2
 *      的第 0 步，也是"崩溃在与加载无关的时刻"那条理由的兑现点）。入口
 *      `xg_plugin_entry_v1` 是**唯一必需**符号；缺失 ⇒ 拒绝（`XG_PLUGIN_REJECT_
 *      SYMBOL_MISSING`）⇒ **可诊断**，不崩溃。
 *
 *      **能力协商在入口之后做**：插件的"所需宿主能力位"只存在于 `XgPluginDesc`
 *      里 ⇒ 只有拿到描述才能校验⇒ 宿主必须先执行入口。⇒ 宿主把能力位掩码交给
 *      插件（扩展表追加段），让插件**自己先查**（`queryCap`），宿主随后**再校验**
 *      ⇒ 不满足 ⇒ 拒绝并**回滚**（已登记的扩展点与能力位全部撤销 ⇒ 不留半写状态）。
 *
 *      **失败路径不留半写状态**：任一阶段失败 ⇒ 撤销该插件已登记的一切 ＋ 关闭
 *      动态库 ＋ 不把它放进"已加载表"⇒ 宿主侧看不到任何残留。
 *------------------------------------------------------------------------------
 *  依赖:   app/plugin、app/pluginabi（冻结类型）、core/status、core/handle
 *  导出:   XG_APP_PLUGIN_PHASE_*、XgI_PluginLoadResult、XgI_PluginLoader_Load、
 *          XgI_PluginLoader_Unload、XgI_PluginLoader_AskLoaded、
 *          XgI_PluginLoader_AskDesc、XgI_PluginLoader_AskLoadedCount
 *  不变量: 对账路径恒返回 XG_OK（结论在裁决结构里）；未通过校验的插件**绝不**进入
 *          已加载表；已加载插件的扩展点归属与能力登记**唯一**
 *  线程:   thread-affine（加载器归属宿主线程；插件注册表在公共面自带互斥）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-PLUGIN 层内插件运行期加载器）
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_PLUGINLOADER_H
#define XGUI_APP_INTERNAL_PLUGINLOADER_H

#include <stdint.h>

#include "XGUI/App/Plugin.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 失败发生的阶段（诊断用；结构化，不解析文本） ──────────────────────────── */
#define XG_APP_PLUGIN_PHASE_NONE     0u  ///< 未失败（成功路径）
#define XG_APP_PLUGIN_PHASE_OPEN     1u  ///< 打开动态库失败（路径不存在 / 不是动态库）
#define XG_APP_PLUGIN_PHASE_SYMBOL   2u  ///< 取符号失败（缺唯一必需符号）
#define XG_APP_PLUGIN_PHASE_ABI      3u  ///< ABI 对账不通过（版本 / 指令集 / 能力位）
#define XG_APP_PLUGIN_PHASE_ENTRY    4u  ///< 插件入口拒绝或未交出描述
#define XG_APP_PLUGIN_PHASE_REGISTER 5u  ///< 登记阶段失败（能力位 / 扩展点归属）

/**
 * @brief 插件加载结果（**裁决 + 诊断**；不是"半写状态"的容器）。[INTERNAL]
 *
 * @note **失败时 `pluginId` 仍会给出**（供调用方核对回滚是否彻底）；但该 id
 *       **未登记**（`XgPlugin_AskCapability` 对它返回 `XG_NOT_FOUND`）。
 * @note `rejectReason` 取值域为 `XgPluginReject`；当失败发生在**对账之前**
 *       （库打不开等）时本字段为 `XG_PLUGIN_REJECT_NONE` ⇒ 此时看 `phase` 与
 *       `status` 判定失败种类（**结论与失败分离**）。
 */
typedef struct XgI_PluginLoadResult {
    uint32_t    structSize;      ///< 本结构长度（字节）
    uint32_t    phase;           ///< 失败发生的阶段（`XG_APP_PLUGIN_PHASE_*`）
    uint32_t    status;          ///< 操作级状态码（`XgStatus` 的数值；0 = 成功）
    uint32_t    rejectReason;    ///< 拒绝原因（`XgPluginReject`；0 = 无 ABI 层理由）
    XgPluginId  pluginId;        ///< 插件标识（宿主分配）
    uint32_t    pluginAbiVersion;///< 参与对账的插件 ABI 版本
    uint32_t    hostAbiVersion;  ///< 参与对账的宿主 ABI 版本
    uint32_t    archLevel;       ///< 插件声明的指令集档位（无元数据符号时为 0）
    uint32_t    requiredCaps;    ///< 插件声明的所需宿主能力位
    uint32_t    missingCaps;     ///< 宿主缺失的能力位（`requiredCaps & ~hostCaps`）
    uint32_t    providedExtensions;///< 插件声明的扩展点位（bit N = 扩展点 N）
    uint32_t    caps;            ///< 已登记的能力位（成功后有效）
    uint32_t    entryResult;     ///< 插件入口的返回值（0 = 成功）
    char        path[512];       ///< 插件路径（定长；内核禁动态字符串）
    char        reason[256];     ///< 可读原因（定长；仅供展示，不得作为控制流依据）
} XgI_PluginLoadResult;

/**
 * @brief 从磁盘加载一个插件（动态库）。[INTERNAL]
 * @param[in]  path 插件动态库的路径（UTF-8）。
 * @param[out] out  加载结果（**init 型出参**：无论成功失败都被**完整写出**——
 *                  成功 ⇒ 加载结果；失败 ⇒ 诊断（阶段、状态码、拒绝原因、文本））。
 *                  ⚠ 失败时该对象**不代表任何可用插件**：其中的 `pluginId` 只是
 *                  **已回滚插件**的令牌（该 id **未登记**），仅供调用方核对回滚是否
 *                  彻底。
 * @return XG_OK 加载成功。
 * @retval XG_BAD_PARAM        path 或 out 为空。
 * @retval XG_APP_IO_OPEN_FAILED 动态库打不开（路径不存在 / 不是动态库 / 依赖缺失）。
 * @retval XG_NOT_FOUND        缺少唯一必需符号（`xg_plugin_entry_v1`）。
 * @retval XG_UNSUPPORTED      对账不通过（ABI 版本 / 指令集档位 / 能力位缺失）。
 * @retval XG_ALREADY_EXISTS   扩展点冲突（该扩展点已有实现 ⇒ **不覆盖**）。
 * @retval XG_QUEUE_FULL       已加载插件数达上限。
 * @note **失败不留半写状态**：失败 ⇒ 已登记的扩展点与能力位全部撤销、动态库关闭、
 *       不进已加载表。
 * @note ⚠ **进程内加载**：插件代码与宿主同进程 ⇒ 插件崩溃会拖垮宿主（19 篇 §3.1
 *       的"隔离为默认"尚未在本层落地；本入口是"显式 opt-in 的进程内"通路）。
 */
XgStatus XgI_PluginLoader_Load(const char* path, XgI_PluginLoadResult* out);

/**
 * @brief 卸载一个已加载的插件（撤销登记 ＋ 关闭动态库）。[INTERNAL]
 * @param[in] plugin 插件标识。
 * @return XG_OK 成功；XG_BAD_PARAM 插件标识为空；XG_NOT_FOUND 该插件未加载。
 * @note 撤销顺序 = **先撤销登记、后关闭动态库** ⇒ 宿主不会持有指向已卸载代码的
 *       指针（否则就是悬垂指针）。
 * @warning 与 19 篇 §2.3.1 Q8"进入 Active 后不得卸载"存在张力：本入口实现了
 *         **完整的撤销路径**（扩展点槽位全部由本层注册表持有且带归属字段）⇒
 *         撤销不留悬垂指针；该张力已登记在交付报告 §6 待负责人裁定。
 */
XgStatus XgI_PluginLoader_Unload(XgPluginId plugin);

/**
 * @brief 查一个已加载插件的信息。[INTERNAL]
 * @param[in]  plugin 插件标识。
 * @param[out] out    插件信息（失败时不写）。
 * @return XG_OK 成功；XG_BAD_PARAM out 为空；XG_NOT_FOUND 该插件未加载。
 */
XgStatus XgI_PluginLoader_AskLoaded(XgPluginId plugin, XgI_PluginLoadResult* out);

/**
 * @brief 取一个已加载插件的描述（**借用视图**：指向插件模块内的只读数据）。[INTERNAL]
 * @param[in]  plugin 插件标识。
 * @param[out] out    描述指针（失败时不写）。
 * @return XG_OK 成功；XG_BAD_PARAM out 为空；XG_NOT_FOUND 该插件未加载。
 * @note ⚠ **随插件卸载而失效**（描述在插件模块的静态存储里 ⇒ 卸载即失效）。
 */
XgStatus XgI_PluginLoader_AskDesc(XgPluginId plugin, const XgPluginDesc** out);

/**
 * @brief 取当前已加载的插件数。[INTERNAL]
 * @return 已加载插件数。
 */
uint32_t XgI_PluginLoader_AskLoadedCount(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_PLUGINLOADER_H */
