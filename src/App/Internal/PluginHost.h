/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PluginHost.h
 *  模块:   app（L9 应用与扩展） / internal（宿主侧的插件 ABI 接线）
 *  职责:   宿主能力位、宿主 API 表（函数指针表）、插件标识铸造与注册表层内操作
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **宿主 API 是函数指针表，插件不链接运行时**：冻结面 `XgHostApi` 的 alloc /
 *      release / log / queryCap 四个回调**全部绑到宿主自己的实现**⇒ 插件的内存
 *      一律经宿主注入分配器（`XGUI/Core/Mem.h`）⇒ 宿主池无旁路（"分配器可注入"
 *      契约在插件面上的兑现）。log 走宿主诊断通道（`XGUI/Core/Diag.h`），queryCap
 *      查宿主能力位⇒ **能力位说"能"就必须真能**（位与行为一致，19 篇 §2.3.3）。
 *
 *      **扩展表是冻结面"只追加"承诺的兑现**：冻结面明写宿主能力表"**只追加字段**；
 *      size 打头供插件判定可见范围"⇒ 宿主可在本表**尾部追加**字段而不改既有字段
 *      布局。本表前缀 `base` 与公共 `XgHostApi` **逐字同形**，追加段以
 *      `extMagic` 自证（插件先验魔数再用⇒ 不识别的插件不会误读追加段）。
 *      ⚠ 追加段的 `registerExtension` 是**插件登记扩展点的唯一通道**：公共面的
 *      `XgPlugin_RegisterExtension` 需要 `XgPluginId`，而插件**无从得知**自己
 *      的 id（冻结面没有"登记插件并返回 id"的导出）⇒ 没有这条通道，插件根本
 *      无法登记扩展点（已登记为公共面接缝需求，见交付报告 §3）。
 *
 *      **插件标识由宿主铸造，且与同层对象表槽位空间隔离**：公共面没有"创建插件"
 *      导出 ⇒ id 由本层铸造（`XgHandle_Make`；分区取 L9 的 `XG_APP_PARTITION`，
 *      槽位取**高段基址**⇒ 与同层应用实例表的槽位空间不相交 ⇒ 不会"假命中"）。
 *      ⇒ id 是宿主自选的不透明令牌，插件侧只当作"我的令牌"传给宿主回调。
 *------------------------------------------------------------------------------
 *  依赖:   app/plugin（冻结类型）、core/status、core/handle
 *  导出:   XG_APP_HOST_CAP_*、XG_APP_HOST_CAPS_DEFAULT、XG_APP_HOST_API_EXT_MAGIC、
 *          XG_APP_PLUGIN_SLOT_BASE、XgI_PluginHostApi、XgI_PluginHost_*、
 *          XgI_Plugin_AskExtensionOwner、XgI_Plugin_ReleasePlugin
 *  不变量: 宿主 API 的 alloc/release 恒走注入分配器；插件 id 恒非空且槽位落在高段
 *          隔离区；能力位只报真有的；注册表层内操作失败时**不写出参**
 *  线程:   thread-affine（插件注册表归属宿主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-PLUGIN 层内插件宿主接线——能力位、
 *                      宿主 API 表、插件 id 铸造、注册表层内撤销操作）
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_PLUGINHOST_H
#define XGUI_APP_INTERNAL_PLUGINHOST_H

#include <stddef.h>
#include <stdint.h>

#include "XGUI/App/Plugin.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 宿主能力位（插件 `requiredCaps` 参照的位空间） ────────────────────────────
 * ⚠ **与插件能力位（`providedCaps`）是两个位空间**：本组是"宿主能提供什么"，
 *   插件能力位是"插件能提供什么"⇒ 语义不串扰（19 篇 §2.3.3 第 2 条）。
 * ------------------------------------------------------------------------- */
#define XG_APP_HOST_CAP_ALLOC 0x00000001u  ///< 宿主提供注入分配器（alloc/release）
#define XG_APP_HOST_CAP_LOG   0x00000002u  ///< 宿主提供诊断通道（log）
#define XG_APP_HOST_CAP_QUERY 0x00000004u  ///< 宿主提供能力查询（queryCap）

/// 宿主默认提供的能力位（三个服务都在 ⇒ 插件的常规需求可被满足）
#define XG_APP_HOST_CAPS_DEFAULT \
    (XG_APP_HOST_CAP_ALLOC | XG_APP_HOST_CAP_LOG | XG_APP_HOST_CAP_QUERY)

/// 扩展宿主能力表的追加段魔数（插件据此判断宿主是否提供了追加段）
#define XG_APP_HOST_API_EXT_MAGIC 0x58475041u

/// 插件标识的槽位基址（与同层的应用实例表槽位空间隔离，避免"假命中"）
#define XG_APP_PLUGIN_SLOT_BASE 0x00010000u

/**
 * @brief 扩展宿主能力表（**前缀与公共 `XgHostApi` 逐字同形**，尾部追加）。[INTERNAL]
 *
 * @note 宿主传给插件的指针指向本结构的 `base` 字段 ⇒ 插件看到的**前
 *       `sizeof(XgHostApi)` 字节与公共面完全一致**（老插件按 `base.size` 判可见
 *       范围即可安全忽略追加段）。
 * @note `base.size` 填**本结构全长** ⇒ 追加段对"识别的"插件可见。
 */
typedef struct XgI_PluginHostApi {
    XgHostApi base;  ///< 前缀：与公共面 `XgHostApi` 逐字同形
    uint32_t  extMagic;  ///< 追加段魔数（= `XG_APP_HOST_API_EXT_MAGIC`）
    uint32_t  extSize;   ///< 本扩展表长度（字节）
    XgPluginId pluginId; ///< 追加：宿主分配的插件标识
    uint32_t  hostCaps;  ///< 追加：宿主当前能力位掩码
    XgStatus (*registerExtension)(XgPluginId plugin, XgExtensionPoint point,
                                  const void* impl, uint32_t implSize);
} XgI_PluginHostApi;

/**
 * @brief 设置宿主提供的能力位掩码（层内接线位）。[INTERNAL]
 * @param[in] caps 新的能力位掩码（只保留 `XG_APP_HOST_CAP_*` 定义的位）。
 * @note 宿主**只报真有的**能力：调用方据 `requiredCaps` 校验插件需求 ⇒ 谎报会
 *       放行一个跑不动的插件（19 篇 §2.3.3 第 2 条）。
 */
void XgI_PluginHost_SetCaps(uint32_t caps);

/**
 * @brief 取宿主当前提供的能力位掩码。[INTERNAL]
 * @return 能力位掩码。
 */
uint32_t XgI_PluginHost_AskCaps(void);

/**
 * @brief 铸造一个插件标识（宿主分配的不透明令牌）。[INTERNAL]
 * @return 插件标识；**恒非空**（槽位取自高段隔离区，与同层对象表不相交）。
 * @note 公共面没有"创建插件"的导出 ⇒ id 由层内铸造（19 篇 §2.3.1 Q5：只有一张
 *       表、一套世代规则 ⇒ 无 ABA 风险）。
 */
XgPluginId XgI_PluginHost_AllocPluginId(void);

/**
 * @brief 宿主分配器（`XgHostApi.alloc` 的实现；走注入分配器）。[INTERNAL]
 * @param[in] size 请求字节数。
 * @return 分配得到的指针；失败返回 NULL。
 */
void* XgI_PluginHost_Alloc(size_t size);

/**
 * @brief 宿主释放（`XgHostApi.release` 的实现；走注入分配器）。[INTERNAL]
 * @param[in] ptr 待释放指针（NULL 时无操作）。
 */
void XgI_PluginHost_Release(void* ptr);

/**
 * @brief 宿主诊断通道（`XgHostApi.log` 的实现；非格式化）。[INTERNAL]
 * @param[in] level 诊断等级（`XG_DIAG_*`）。
 * @param[in] msg   文本（可空 ⇒ 忽略）。
 */
void XgI_PluginHost_Log(int32_t level, const char* msg);

/**
 * @brief 宿主能力查询（`XgHostApi.queryCap` 的实现）。[INTERNAL]
 * @param[in] capId 能力**位号**（0 起；≥ 32 非法）。
 * @return 1 = 宿主提供该能力；0 = 不提供；-1 = 位号非法。
 */
int32_t XgI_PluginHost_QueryCap(uint32_t capId);

/**
 * @brief 组装扩展宿主能力表（把四个公共回调绑到宿主实现）。[INTERNAL]
 * @param[out] out            扩展表（失败时不写）。
 * @param[in]  hostAbiVersion 宿主 ABI 版本（`XGUI_ABI_VERSION`）。
 * @param[in]  pluginId       分配给该插件的标识。
 * @return XG_OK 成功；XG_BAD_PARAM out 为空。
 */
XgStatus XgI_PluginHost_BuildApi(XgI_PluginHostApi* out, uint32_t hostAbiVersion,
                                  XgPluginId pluginId);

/**
 * @brief 查扩展点的注册者（层内；公共面只有"取实现"没有"取归属"）。[INTERNAL]
 * @param[in]  point 扩展点。
 * @param[out] owner 注册者标识（失败时不写）。
 * @return XG_OK 成功；XG_BAD_PARAM owner 为空；XG_UNSUPPORTED 扩展点号越界；
 *         XG_NOT_FOUND 该扩展点尚无实现。
 */
XgStatus XgI_Plugin_AskExtensionOwner(XgExtensionPoint point, XgPluginId* owner);

/**
 * @brief 撤销一个插件的全部登记（扩展点槽位 ＋ 能力位登记）。[INTERNAL]
 * @param[in] plugin 插件标识。
 * @return XG_OK 成功（含"该插件本就无登记"）；XG_BAD_PARAM 插件标识为空。
 * @note 撤销后 `XgPlugin_AskCapability` 对该 id 返回 `XG_NOT_FOUND`，该插件占用的
 *       扩展点槽位回到"空"⇒ **失败路径不留半写状态**（卸载与加载失败回滚共用它）。
 * @warning 实现见 `src/App/Plugin.cpp`（注册表数据的归属处）。
 */
XgStatus XgI_Plugin_ReleasePlugin(XgPluginId plugin);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_PLUGINHOST_H */
