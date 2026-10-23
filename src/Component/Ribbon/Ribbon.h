/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Ribbon.h
 *  模块:   component（可选高级控件库） / ribbon（Office 功能区机制）
 *  职责:   功能区机制：标签页→分组→条目树、命令状态绑定、溢出折叠、宿主控件挂载
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 Component 层的公共头**：它不进 include/XGUI/ 目录（核心冻结面
 *      不得被可选库撑大）。使用者自行把 `src/` 加入 include 路径，然后
 *      `#include "Component/Ribbon/Ribbon.h"`。
 *
 *      **只含机制，不含业务语义**（26 篇 §0.1 的推论 1）：功能区不知道"保存"
 *      "打印"是什么，它只知道"有条目、条目绑了一个命令 id、命令有启用/勾选
 *      状态"。命令 id 的语义由使用者（示例应用或宿主程序）定义。
 *      不自行实现基础控件（推论 2）：本组件不造按钮、不造文本框。它提供
 *      树结构 + 状态绑定 + 折叠计算这三样机制；具体的按钮与标签由宿主用
 *      L7 的既有控件拼装，或由宿主直接消费本组件导出的状态自行绘制。
 *
 *      **所有权三态**：
 *        · `XgRibbon*` 实例：调用方拥有（Create/Destroy 必须配对）；
 *        · 实例内部的 Arena 与条目树：组件自有（随 Destroy 整体释放）；
 *        · 条目/分组/标签的 id 与文案：组件自有（调用时拷贝进实例，
 *          不借用调用方缓冲 ⇒ 调用方可以立即释放自己的字符串）；
 *        · 命令回调的 `user` 指针：借用（组件不接管其生命周期）。
 *      线程亲和：实例绑定创建线程；跨线程访问返回 XG_WRONG_THREAD。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、widget/widget（仅向下依赖；不引用任何 Internal 私有头）
 *  导出:   XgRibbon、XgRibbonItemKind、XgRibbonItemState、XgRibbonCounts、
 *          XgRibbonLayout、XgRibbonCommandFn、XgRibbon_*
 *  不变量: 条目 id 在**同一分组内**唯一；分组 id 在**同一标签页内**唯一；
 *          标签页 id 全局唯一；每个条目至多绑定一个命令 id；
 *          溢出折叠后可见分组数 + 溢出分组数 == 活动标签页的分组数
 *  线程:   thread-affine（实例绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-23  rev2  「说明」段数收敛：5→3 段（合并相邻段，正文逐字未改）（关联工作流任务号 wD14a）
 *============================================================================*/
#ifndef XGUI_COMPONENT_RIBBON_RIBBON_H
#define XGUI_COMPONENT_RIBBON_RIBBON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 功能区标识符最大长度（含结尾 NUL）。
#define XG_RIBBON_ID_MAX 48

/// 功能区文案最大长度（含结尾 NUL）。
#define XG_RIBBON_LABEL_MAX 64

/// 单个条目的默认宽度（宿主未显式设分组宽度时按此值估算分组宽度）。
#define XG_RIBBON_DEFAULT_GROUP_ITEM_WIDTH 32.0f

/// 功能区实例的容量上限（超限返回 XG_OVERFLOW，不静默扩容）。
#define XG_RIBBON_MAX_TABS 8
#define XG_RIBBON_MAX_GROUPS 32
#define XG_RIBBON_MAX_GROUPS_PER_TAB 16
#define XG_RIBBON_MAX_ITEMS 128
#define XG_RIBBON_MAX_ITEMS_PER_GROUP 32

/// 功能区实例（不透明类型；由 Create 创建、由 Destroy 释放）。
typedef struct XgRibbon XgRibbon;

/// 条目种类（枚举值只追加不复用）。
typedef enum XgRibbonItemKind {
    XG_RIBBON_ITEM_BUTTON    = 0,  ///< 命令按钮（点击触发一次命令）
    XG_RIBBON_ITEM_TOGGLE    = 1,  ///< 两态开关（命令带勾选状态）
    XG_RIBBON_ITEM_SEPARATOR = 2   ///< 分隔线（不可触发，无命令绑定）
} XgRibbonItemKind;

/// 条目状态快照（AskItemState 的输出）。
typedef struct XgRibbonItemState {
    XgRibbonItemKind kind;                        ///< 条目种类
    bool             enabled;                     ///< 是否可用
    bool             checked;                     ///< 是否勾选（仅 TOGGLE 有意义）
    bool             visible;                     ///< 是否可见
    char             commandId[XG_RIBBON_ID_MAX]; ///< 绑定的命令 id（无绑定时为空串）
} XgRibbonItemState;

/// 树规模计数。
typedef struct XgRibbonCounts {
    int32_t tabCount;    ///< 标签页数
    int32_t groupCount;  ///< 分组数（全部标签页合计）
    int32_t itemCount;   ///< 条目数（全部标签页合计）
} XgRibbonCounts;

/// 折叠计算结果（Layout 的输出）。
typedef struct XgRibbonLayout {
    int32_t visibleGroupCount;  ///< 完整可见的分组数
    int32_t overflowGroupCount; ///< 折叠进"溢出"的分组数
    float   contentWidth;       ///< 可见分组占用宽度合计
    float   overflowWidth;      ///< 折叠分组占用宽度合计
} XgRibbonLayout;

/// 命令回调类型（条目被触发时调用）。
/// @param[in] commandId 绑定的命令 id（**借用**，仅在调用期间有效）。
/// @param[in] itemId    被触发的条目 id（**借用**，仅在调用期间有效）。
/// @param[in] user      注册时传入的用户数据（**借用**）。
/// @return XgStatus 成功返回 XG_OK；非零时原样回传给触发者。
typedef XgStatus (*XgRibbonCommandFn)(const char* commandId, const char* itemId, void* user);

/**
 * @brief 创建一个功能区实例。[STABLE]
 * @param[out] out 新建实例（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_OOM       内存不足。
 * @note 实例绑定**调用线程**；此后所有 `XgRibbon_*` 调用必须发生在该线程。
 * @see XgRibbon_Destroy()
 */
XgStatus XgRibbon_Create(XgRibbon** out);

/**
 * @brief 销毁功能区实例（释放内部条目树与 Arena）。[STABLE]
 * @param[in] ribbon 目标实例；NULL 时无操作。
 * @note 幂等：重复销毁安全。销毁后实例指针失效。
 * @see XgRibbon_Create()
 */
void XgRibbon_Destroy(XgRibbon* ribbon);

/**
 * @brief 新增一个标签页。[STABLE]
 * @param[in] ribbon  功能区实例。
 * @param[in] tabId   标签页 id（不可空、不可重复、全局唯一）。
 * @param[in] label   标签页文案（可空 ⇒ 取 tabId）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      ribbon 或 tabId 为空。
 * @retval XG_ALREADY_EXISTS 同名标签页已存在（**条目数不变**）。
 * @retval XG_RANGE          文案超出 XG_RIBBON_LABEL_MAX。
 * @see XgRibbon_AddGroup()
 */
XgStatus XgRibbon_AddTab(XgRibbon* ribbon, const char* tabId, const char* label);

/**
 * @brief 在指定标签页下新增一个分组。[STABLE]
 * @param[in] ribbon   功能区实例。
 * @param[in] tabId    所属标签页 id。
 * @param[in] groupId  分组 id（不可空；在同一标签页内唯一）。
 * @param[in] label    分组文案（可空 ⇒ 取 groupId）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      ribbon / tabId / groupId 为空。
 * @retval XG_NOT_FOUND      标签页不存在（**分组数不变**）。
 * @retval XG_ALREADY_EXISTS 同名分组已存在（**分组数不变**）。
 * @retval XG_RANGE          文案超出 XG_RIBBON_LABEL_MAX。
 * @see XgRibbon_AddItem()
 */
XgStatus XgRibbon_AddGroup(XgRibbon* ribbon, const char* tabId, const char* groupId,
                            const char* label);

/**
 * @brief 在指定分组下新增一个条目。[STABLE]
 * @param[in] ribbon    功能区实例。
 * @param[in] groupId   所属分组 id。
 * @param[in] itemId    条目 id（不可空；在同一分组内唯一）。
 * @param[in] label     条目文案（可空 ⇒ 取 itemId）。
 * @param[in] kind      条目种类。
 * @param[in] commandId 绑定的命令 id（BUTTON / TOGGLE 必填且不可空；
 *                      SEPARATOR 传 NULL 或空串）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      ribbon / groupId / itemId 为空，或种类非法。
 * @retval XG_NOT_FOUND      分组不存在（**条目数不变**）。
 * @retval XG_ALREADY_EXISTS 同名条目已存在（**条目数不变**）。
 * @retval XG_RANGE          文案超出 XG_RIBBON_LABEL_MAX，或命令 id 超长。
 * @see XgRibbon_SetCommandEnabled()
 */
XgStatus XgRibbon_AddItem(XgRibbon* ribbon, const char* groupId, const char* itemId,
                           const char* label, XgRibbonItemKind kind, const char* commandId);

/**
 * @brief 设置活动标签页。[STABLE]
 * @param[in] ribbon 功能区实例。
 * @param[in] tabId  目标标签页 id。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 或 tabId 为空。
 * @retval XG_NOT_FOUND 标签页不存在（**活动标签页不变**）。
 * @see XgRibbon_AskActiveTab()
 */
XgStatus XgRibbon_SetActiveTab(XgRibbon* ribbon, const char* tabId);

/**
 * @brief 查询活动标签页 id。[STABLE]
 * @param[in]  ribbon 功能区实例。
 * @param[out] buf    接收缓冲（不可空）。
 * @param[in]  cap    缓冲字节数（须 >= XG_RIBBON_ID_MAX）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 或 buf 为空，或 cap 为 0。
 * @retval XG_RANGE     缓冲过小（装不下 XG_RIBBON_ID_MAX 字节）。
 * @retval XG_NOT_FOUND 尚无活动标签页。
 * @see XgRibbon_SetActiveTab()
 */
XgStatus XgRibbon_AskActiveTab(XgRibbon* ribbon, char* buf, size_t cap);

/**
 * @brief 设置某命令的启用状态（作用于所有绑定该命令的条目）。[STABLE]
 * @param[in] ribbon    功能区实例。
 * @param[in] commandId 命令 id。
 * @param[in] enabled   true 为可用。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 或 commandId 为空。
 * @retval XG_NOT_FOUND 无条目绑定该命令（**状态不变**）。
 * @see XgRibbon_AskItemState()
 */
XgStatus XgRibbon_SetCommandEnabled(XgRibbon* ribbon, const char* commandId, bool enabled);

/**
 * @brief 设置某命令的勾选状态（作用于所有绑定该命令的条目）。[STABLE]
 * @param[in] ribbon    功能区实例。
 * @param[in] commandId 命令 id。
 * @param[in] checked   true 为勾选。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 或 commandId 为空。
 * @retval XG_NOT_FOUND 无条目绑定该命令（**状态不变**）。
 * @retval XG_BAD_PARAM 该命令绑定的条目不是 TOGGLE（**状态不变**）。
 * @see XgRibbon_AskItemState()
 */
XgStatus XgRibbon_SetCommandChecked(XgRibbon* ribbon, const char* commandId, bool checked);

/**
 * @brief 查询条目状态。[STABLE]
 * @param[in]  ribbon 功能区实例。
 * @param[in]  itemId 条目 id。
 * @param[out] out    状态快照（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon / itemId / out 为空。
 * @retval XG_NOT_FOUND 条目不存在。
 * @see XgRibbon_SetCommandEnabled()
 */
XgStatus XgRibbon_AskItemState(XgRibbon* ribbon, const char* itemId, XgRibbonItemState* out);

/**
 * @brief 触发条目（调用其绑定命令的回调）。[STABLE]
 * @param[in] ribbon 功能区实例。
 * @param[in] itemId 条目 id。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 或 itemId 为空。
 * @retval XG_NOT_FOUND 条目不存在（**未触发任何命令**）。
 * @retval XG_BUSY       条目当前不可用（禁用态，**未触发任何命令**）。
 * @retval XG_BAD_PARAM 条目是分隔线（**未触发任何命令**）。
 * @retval XG_NOT_IMPLEMENTED 未注册命令回调（**未触发任何命令**）。
 * @note 回调的返回值原样回传；回调可修改组件状态（如置勾选）。
 * @see XgRibbon_SetCommandHandler()
 */
XgStatus XgRibbon_Trigger(XgRibbon* ribbon, const char* itemId);

/**
 * @brief 设置条目的可见性（隐藏的条目不参与绘制与命中）。[STABLE]
 * @param[in] ribbon  功能区实例。
 * @param[in] itemId  条目 id。
 * @param[in] visible true 为可见。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 或 itemId 为空。
 * @retval XG_NOT_FOUND 条目不存在（**状态不变**）。
 * @see XgRibbon_AskItemState()
 */
XgStatus XgRibbon_SetItemVisible(XgRibbon* ribbon, const char* itemId, bool visible);

/**
 * @brief 注册命令回调（覆盖先前注册）。[STABLE]
 * @param[in] ribbon 功能区实例。
 * @param[in] fn     回调（传 NULL 注销）。
 * @param[in] user   用户数据（**借用**，组件不接管其生命周期）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 为空。
 * @see XgRibbon_Trigger()
 */
XgStatus XgRibbon_SetCommandHandler(XgRibbon* ribbon, XgRibbonCommandFn fn, void* user);

/**
 * @brief 查询树规模计数。[STABLE]
 * @param[in]  ribbon 功能区实例。
 * @param[out] out    计数输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 或 out 为空。
 * @see XgRibbon_AddItem()
 */
XgStatus XgRibbon_AskCounts(XgRibbon* ribbon, XgRibbonCounts* out);

/**
 * @brief 设置分组的展示宽度（宿主测得或约定的宽度）。[STABLE]
 * @param[in] ribbon  功能区实例。
 * @param[in] groupId 分组 id。
 * @param[in] width   宽度（逻辑像素；须 > 0）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 或 groupId 为空。
 * @retval XG_NOT_FOUND 分组不存在（**宽度不变**）。
 * @retval XG_RANGE    宽度非正（**宽度不变**）。
 * @note 未显式设宽度的分组按"条目数 × XG_RIBBON_DEFAULT_GROUP_ITEM_WIDTH"估算。
 * @see XgRibbon_Layout()
 */
XgStatus XgRibbon_SetGroupWidth(XgRibbon* ribbon, const char* groupId, float width);

/**
 * @brief 按可用宽度计算溢出折叠（活动标签页的分组按顺序排布）。[STABLE]
 * @param[in]  ribbon         功能区实例。
 * @param[in]  availableWidth 可用宽度（逻辑像素；须 > 0）。
 * @param[out] out            折叠结果（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon / out 为空。
 * @retval XG_RANGE    可用宽度非正。
 * @retval XG_NOT_FOUND 尚无活动标签页。
 * @note 机制规则：分组按声明顺序排布；**第一个放不下的分组及其之后的全部分组**
 *       折叠进"溢出"（与 Office 功能区的尾部折叠一致）。
 * @see XgRibbon_AskOverflowGroups()
 */
XgStatus XgRibbon_Layout(XgRibbon* ribbon, float availableWidth, XgRibbonLayout* out);

/**
 * @brief 列出被折叠进溢出的分组 id（两段式查询）。[STABLE]
 * @param[in]  ribbon 功能区实例。
 * @param[out] buf    接收缓冲（每个 id 占 XG_RIBBON_ID_MAX 字节；可空 ⇒ 只取数量）。
 * @param[in]  cap    缓冲容量（**以 id 个数计**，不是字节数）。
 * @param[out] count  折叠分组数（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 或 count 为空。
 * @retval XG_OVERFLOW  容量不足（已写入需求数；buf 内容不可依赖）。
 * @note 只反映**最近一次 Layout** 的结果；未调用过 Layout 时折叠集合为空。
 * @see XgRibbon_Layout()
 */
XgStatus XgRibbon_AskOverflowGroups(XgRibbon* ribbon, char* buf, int32_t cap, int32_t* count);

/**
 * @brief 把功能区挂到宿主控件上（安装绘制回调）。[STABLE]
 * @param[in] ribbon 功能区实例。
 * @param[in] host   宿主控件句柄（由宿主创建，kind 建议 CUSTOM 或 PANEL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 为空。
 * @retval XG_STALE_HANDLE 宿主句柄悬空。
 * @retval XG_WRONG_THREAD 宿主控件不属于当前线程。
 * @retval XG_BUSY       已挂到别的宿主控件（先 Detach）。
 * @note 绘制**只出几何骨架**（标签条 + 分组块）：文字由宿主经 L3 文本管线叠加，
 *       Component 不自带字体与排版策略。
 * @see XgRibbon_Detach()
 */
XgStatus XgRibbon_Attach(XgRibbon* ribbon, XgWidget host);

/**
 * @brief 解除宿主控件挂载（移除绘制回调）。[STABLE]
 * @param[in] ribbon 功能区实例。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ribbon 为空。
 * @note 幂等：未挂载时无操作。
 * @see XgRibbon_Attach()
 */
XgStatus XgRibbon_Detach(XgRibbon* ribbon);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_COMPONENT_RIBBON_RIBBON_H */
