/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Plugin.h
 *  模块:   app（L9 应用与扩展） / plugin（插件宿主与扩展点）
 *  职责:   插件 ABI 契约、扩展点注册、插件描述与能力协商
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **插件 ABI 只依赖冻结的 C 头**：插件不链接 XGUI 运行时，只依赖
 *      `include/XGUI/` 的 C 契约。理由是 Qt 的插件困境——Qt 插件必须与宿主
 *      同一 Qt 版本、同一编译器 ABI，导致生态按大版本碎片化，且第三方
 *      语言插件无从下手。XGUI 把 ABI 冻结在 C 层后，插件与语言绑定共用
 *      同一套扩展点。
 *
 *      **插件导出符号唯一**：唯一**必需**的代码符号是 `xg_plugin_entry_v1`，
 *      其余能力通过它返回的描述与实现表传递；**可选**的只读元数据符号
 *      （`xg_plugin_abi_info_v1`）见 `App/PluginAbi.h`。符号越少 ⇒ 冲突面越小。
 *      扩展点槽位固定、冲突显式报错：同一扩展点同一优先级只允许一个
 *      实现，后来者返回 `XG_ALREADY_EXISTS`——不允许隐式覆盖。
 *      隐式覆盖会让"宿主 A 注册的扩展被插件 B 悄悄顶掉"，症状极难定位。
 *
 *      **能力位分域不重叠**：插件能力位（宿主↔插件）与平台能力位
 *      （内核↔平台后端，04 篇 §3）是两个独立位空间，不得共用同一字。
 *      共用会产生"语义静默串扰"——一个位的含义在两处不同却都能置位。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread
 *  导出:   XgPluginId、XgExtensionPoint、XgPluginDesc、XgPluginEntryFn、
 *          XgHostApi、XgPlugin_RegisterExtension/RegisterCapability/
 *          AskExtension
 *  不变量: 每个扩展点槽位至多一个实现；插件能力位与平台能力位不共用位
 *  线程:   thread-affine（注册表归属宿主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L9 应用与扩展）
 *      2026-10-23  rev2  「说明」4→3 段：合并「插件导出符号唯一」与「扩展点槽位固定、冲突显式报错」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *      2026-10-23  rev3  注释级订正（批次 6 议题二，19 篇 §2.3.2）：「说明」补
 *                      "唯一必需符号 + 可选只读元数据符号见 App/PluginAbi.h"；
 *                      `XgPluginEntryFn` 返回值补 `XG_PLUGIN_REJECT_*` 取值域；
 *                      `providedCaps` 补"bit N（N<6）= 提供扩展点 N"
 *                      （**签名与布局零改动**）
 *============================================================================*/
#ifndef XGUI_APP_PLUGIN_H
#define XGUI_APP_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 插件标识（宿主分配，进程内唯一）
typedef XgHandle XgPluginId;

/// 扩展点（值固定，只追加；平台后端固定为 0）[STABLE]
typedef enum XgExtensionPoint {
    XG_EXTENSION_POINT_PLATFORM      = 0,  ///< 平台后端（04 篇 L1）
    XG_EXTENSION_POINT_TEXT_SHAPING  = 1,  ///< 文本整形后端（06 篇 L3）
    XG_EXTENSION_POINT_IMAGE_DECODER = 2,  ///< 图像解码器（05 篇 L2）
    XG_EXTENSION_POINT_THEME         = 3,  ///< 主题提供者（09 篇 L7）
    XG_EXTENSION_POINT_A11Y_BRIDGE   = 4,  ///< 可访问桥接（09 篇 L7）
    XG_EXTENSION_POINT_LAYOUT_MGR    = 5,  ///< 布局管理器（08 篇 L6）
    XG_EXTENSION_POINT_COUNT         = 6   ///< 扩展点总数（只追加）
} XgExtensionPoint;

/// 插件描述（由插件提供，宿主只读）[STABLE]
typedef struct XgPluginDesc {
    uint32_t    abiVersion;    ///< 编译时的 XGUI_ABI_VERSION（**必填**）
    const char* name;          ///< 插件名（人类可读，UTF-8）
    const char* version;       ///< 插件版本（UTF-8）
    const char* author;        ///< 作者（UTF-8，可空）
    uint32_t    requiredCaps;  ///< 所需宿主能力位（宿主校验）
    uint32_t    providedCaps;  ///< 提供的扩展点/能力位；**bit N（N<6）= 提供扩展点 N**
                               ///< （bit 6..15 为其它插件能力位；不维护映射表，见
                               ///< `App/PluginAbi.h`）
} XgPluginDesc;

/// 宿主提供的能力表（**只追加字段**；size 打头供插件判定可见范围）[STABLE]
typedef struct XgHostApi {
    uint32_t size;             ///< 本表长度（字节）；插件据此判定可见范围
    uint32_t abiVersion;       ///< 宿主 XGUI_ABI_VERSION
    void* (*alloc)(size_t size);              ///< 分配（失败返回 NULL）
    void  (*release)(void* ptr);               ///< 释放
    void  (*log)(int32_t level, const char* msg); ///< 结构化日志（非格式化）
    int32_t (*queryCap)(uint32_t capId);       ///< 查询宿主能力位
} XgHostApi;

/// 插件入口函数（插件唯一**必需**导出符号的实现）[STABLE]
/// @note 返回值：0 = 成功；非 0 = 拒绝加载（取值域见 `XG_PLUGIN_REJECT_*`，
///       定义在 `App/PluginAbi.h`）——宿主据此给出可诊断的原因。
typedef int32_t (*XgPluginEntryFn)(const XgPluginDesc** desc, void* hostApi);

/**
 * @brief 注册扩展点实现。[STABLE]
 * @param[in] plugin    插件标识。
 * @param[in] point     扩展点。
 * @param[in] impl      实现指针（其结构由扩展点定义）。
 * @param[in] implSize  实现结构大小（宿主据此校验版本匹配）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      plugin 无效或 impl 为空。
 * @retval XG_ALREADY_EXISTS 该扩展点已有同优先级实现（**不覆盖**）。
 * @retval XG_UNSUPPORTED    扩展点号越界。
 * @note 槽位数量固定（`XG_EXTENSION_POINT_COUNT`），不做动态扩容——
 *       动态扩容会让已分发的实现指针失效。
 */
XgStatus XgPlugin_RegisterExtension(XgPluginId plugin, XgExtensionPoint point,
                                    const void* impl, uint32_t implSize);

/**
 * @brief 取扩展点的当前实现。[STABLE]
 * @param[in]  point    扩展点。
 * @param[out] impl     实现指针（**借用视图**；无实现时为 NULL）。
 * @param[out] implSize 实现结构大小（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   impl 为空。
 * @retval XG_UNSUPPORTED 扩展点号越界。
 * @note 返回指针**禁止释放**，且随插件卸载而失效。
 */
XgStatus XgPlugin_AskExtension(XgExtensionPoint point, const void** impl, uint32_t* implSize);

/**
 * @brief 登记插件提供的能力位。[STABLE]
 * @param[in] plugin 插件标识。
 * @param[in] caps   能力位掩码。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM plugin 无效。
 * @note 能力位**必须与平台能力位（04 篇 §3）分属不同位空间**；
 *       宿主在登记时校验，发现与保留位冲突即返回 XG_BAD_PARAM。
 */
XgStatus XgPlugin_RegisterCapability(XgPluginId plugin, uint32_t caps);

/**
 * @brief 取插件的能力位掩码。[STABLE]
 * @param[in]  plugin 插件标识。
 * @param[out] caps   能力位输出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM caps 为空。
 * @retval XG_NOT_FOUND  插件未登记。
 */
XgStatus XgPlugin_AskCapability(XgPluginId plugin, uint32_t* caps);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_PLUGIN_H */
