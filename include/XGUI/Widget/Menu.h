/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Menu.h
 *  模块:   widget（L7 控件与样式） / menu（控件级菜单：菜单项树、勾选态、快捷键与弹出）
 *  职责:   L7 菜单控件的菜单项树、勾选态、快捷键绑定与弹出位置
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L7 菜单与 L8 外壳菜单是两件事，命名必须能区分**：`Shell/Menu.h`（L8）
 *      的 `XgMenu` 是窗口菜单模型——菜单栏、上下文菜单，可交给平台原生
 *      菜单（macOS NSMenu / Windows HMENU）承载；而本头（L7）的菜单是控件级
 *      菜单——活在控件树里、由 XGUI 自己绘制与命中。二者生命周期、呈现
 *      通道、a11y 归属都不同。若沿用 `XgMenu`/`XgMenuItem`/`XgMenu_*` 命名，
 *      两者会在同一个 C ABI 命名空间里撞符号（同名函数 = 链接期重复定义）。
 *      故本头一律用 `XgMenuWidget`（控件）/ `XgMenuEntry`（项）/
 *      `XgMenuWidget_*`（函数）/`XG_MENU_ENTRY_*`（标志位）。
 *
 *      **菜单项树是"有序森林"**：菜单项有父子（子菜单）但没有环；同一父
 *      下的兄弟按插入序排列。菜单项的"标识"由宿主给出（便于命令路由），
 *      宿主标识在单个菜单内唯一。
 *      勾选态是三态：菜单项可以是 未勾选 / 已勾选 / 部分勾选（父项下的
 *      子项部分选中时的"半选"）。压成布尔会丢掉父菜单的半选语义——这是
 *      文件管理器"全选/半选"菜单项必须表达的状态。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（悬停/按下由通用状态机驱动，
 *      勾选态映射到 XG_STATE_CHECKED）、默认绘制（kind 默认实现，可经
 *      XgWidget_SetHooks 覆盖）、a11y 角色（菜单 MENU；菜单项 MENU_ITEM）、
 *      样式属性（经 XgStyle_AskDefault 按 kind 取默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgMenuWidget、XgMenuEntry、XgMenuEntryKind、XgMenuEntryFlags、
 *          XgMenuCheckState、XgMenuEntryOpts、XG_ROLE_MENU_DEFAULT、
 *          XgMenuWidget_*
 *  不变量: 菜单项父子关系无环（深度 <= XG_WIDGET_TREE_DEPTH_MAX）；同一父下
 *          的兄弟按插入序排列；勾选态在未勾选/已勾选/部分勾选三者之一
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *      2026-10-23  rev2  「说明」4→3 段：合并「菜单项树是有序森林」与「勾选态是三态」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_WIDGET_MENU_H
#define XGUI_WIDGET_MENU_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 菜单控件句柄（**控件级菜单**，非 L8 的窗口菜单模型）[STABLE]
///
/// 与 `XgWidget` 同型：菜单**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_MENU, parent, &w)` 创建后直接当作
/// `XgMenuWidget` 使用。不另设一套创建路径。
typedef XgHandle XgMenuWidget;

/// 菜单项句柄 [STABLE]
///
/// 由 `XgMenuWidget_AddEntry()` 签发；`XG_HANDLE_NULL` 表示"根级"（无父项）。
typedef XgHandle XgMenuEntry;

/// 菜单控件的默认可访问角色 [STABLE]
#define XG_ROLE_MENU_DEFAULT XG_A11Y_ROLE_MENU

/// 菜单项种类（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgMenuEntryKind {
    XG_MENU_ENTRY_KIND_ITEM      = 0,  ///< 普通命令项
    XG_MENU_ENTRY_KIND_SEPARATOR = 1,  ///< 分隔项（横线；不可选中）
    XG_MENU_ENTRY_KIND_SUBMENU   = 2   ///< 子菜单项（带下级菜单）
} XgMenuEntryKind;

/// 菜单项标志位（位掩码；数值即 ABI，只追加不复用）[STABLE]
typedef enum XgMenuEntryFlags {
    XG_MENU_ENTRY_FLAG_NONE        = 0x0000,  ///< 无标志（零值哨兵）
    XG_MENU_ENTRY_FLAG_CHECKABLE   = 0x0001,  ///< 可勾选（显示勾选位）
    XG_MENU_ENTRY_FLAG_RADIO       = 0x0002,  ///< 单选样式（同组内互斥）
    XG_MENU_ENTRY_FLAG_DISABLED    = 0x0004,  ///< 禁用（灰显且不可激活）
    XG_MENU_ENTRY_FLAG_HIDDEN      = 0x0008   ///< 隐藏（不显示但仍在模型中）
} XgMenuEntryFlags;

/// 菜单项勾选态（枚举值即 ABI，只追加不复用）[STABLE]
typedef enum XgMenuCheckState {
    XG_MENU_CHECK_NONE     = 0,  ///< 未勾选
    XG_MENU_CHECK_UNCHECKED = 1,  ///< 明确未勾选（可勾选项的默认态）
    XG_MENU_CHECK_CHECKED   = 2,  ///< 已勾选
    XG_MENU_CHECK_PARTIAL   = 3   ///< 部分勾选（父项下的子项部分选中）
} XgMenuCheckState;

/// 菜单项描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgMenuEntryOpts {
    int32_t   structSize;  ///< **必须** = sizeof(XgMenuEntryOpts)（向前兼容守卫）
    const char* label;     ///< 菜单项文本（UTF-8；NUL 结尾；调用方保证调用期间有效）
    XgMenuEntryKind kind;  ///< 菜单项种类。
    uint32_t  flags;       ///< 菜单项标志位（见 XgMenuEntryFlags）
    uint32_t  keyCode;     ///< 快捷键键码（0 表示无快捷键）
    uint32_t  modifiers;   ///< 快捷键修饰键位掩码
} XgMenuEntryOpts;

/**
 * @brief 追加一个菜单项。[STABLE]
 * @param[in]  menu   菜单控件句柄。
 * @param[in]  parent 父菜单项句柄；XG_HANDLE_NULL 表示追加为根级项。
 * @param[in]  spec   菜单项描述（structSize 必须与本头一致）。
 * @param[out] out    新建菜单项句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu/spec/out 无效，或 spec->structSize 不符。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   parent 不在 menu 中。
 * @retval XG_WIDGET_DEPTH_EXCEEDED 插入后层级深度超出上限。
 * @note 插入为根级时追加到末尾；作为子项时追加到该父项的末尾。
 * @see XgMenuWidget_RemoveEntry()
 */
XgStatus XgMenuWidget_AddEntry(XgMenuWidget menu, XgMenuEntry parent,
                                const XgMenuEntryOpts* spec, XgMenuEntry* out);

/**
 * @brief 移除一个菜单项及其全部子项。[STABLE]
 * @param[in] menu  菜单控件句柄。
 * @param[in] entry 待移除的菜单项句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu 或 entry 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   entry 不在 menu 中。
 * @note 移除后该子树所有菜单项句柄一律失效。
 * @see XgMenuWidget_AddEntry()
 */
XgStatus XgMenuWidget_RemoveEntry(XgMenuWidget menu, XgMenuEntry entry);

/**
 * @brief 设置菜单项文本。[STABLE]
 * @param[in] menu  菜单控件句柄。
 * @param[in] entry 菜单项句柄。
 * @param[in] label 新文本（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu/entry 无效或 label 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   entry 不在 menu 中。
 * @see XgMenuWidget_AskLabel()
 */
XgStatus XgMenuWidget_SetLabel(XgMenuWidget menu, XgMenuEntry entry, const char* label);

/**
 * @brief 查询菜单项文本。[STABLE]
 * @param[in]  menu  菜单控件句柄。
 * @param[in]  entry 菜单项句柄。
 * @param[out] out   菜单项文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len   文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu/entry/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   entry 不在 menu 中。
 * @see XgMenuWidget_SetLabel()
 */
XgStatus XgMenuWidget_AskLabel(XgMenuWidget menu, XgMenuEntry entry,
                                const char** out, int32_t* len);

/**
 * @brief 设置菜单项勾选态。[STABLE]
 * @param[in] menu  菜单控件句柄。
 * @param[in] entry 菜单项句柄。
 * @param[in] state 勾选态。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu/entry 无效或 state 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   entry 不在 menu 中。
 * @retval XG_READONLY    该项未置 XG_MENU_ENTRY_FLAG_CHECKABLE。
 * @note 勾选态驱动 XG_STATE_CHECKED；单选项会清除同组的其它项。
 * @see XgMenuWidget_AskCheckState()
 */
XgStatus XgMenuWidget_SetCheckState(XgMenuWidget menu, XgMenuEntry entry,
                                     XgMenuCheckState state);

/**
 * @brief 查询菜单项勾选态。[STABLE]
 * @param[in]  menu  菜单控件句柄。
 * @param[in]  entry 菜单项句柄。
 * @param[out] out   勾选态（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu/entry/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   entry 不在 menu 中。
 * @see XgMenuWidget_SetCheckState()
 */
XgStatus XgMenuWidget_AskCheckState(XgMenuWidget menu, XgMenuEntry entry,
                                     XgMenuCheckState* out);

/**
 * @brief 设置菜单项快捷键。[STABLE]
 * @param[in] menu      菜单控件句柄。
 * @param[in] entry     菜单项句柄。
 * @param[in] keyCode   快捷键键码（0 表示清除快捷键）。
 * @param[in] modifiers 修饰键位掩码。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu/entry 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   entry 不在 menu 中。
 * @note 快捷键在**窗口内捕获**（与 L8 外壳菜单的"平台级全局快捷键"不同）。
 * @see XgMenuWidget_AskShortcut()
 */
XgStatus XgMenuWidget_SetShortcut(XgMenuWidget menu, XgMenuEntry entry,
                                   uint32_t keyCode, uint32_t modifiers);

/**
 * @brief 查询菜单项快捷键。[STABLE]
 * @param[in]  menu      菜单控件句柄。
 * @param[in]  entry     菜单项句柄。
 * @param[out] outKey    键码（失败时不写；无快捷键时为 0）。
 * @param[out] outMods   修饰键位掩码（失败时不写；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu/entry/outKey 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   entry 不在 menu 中。
 * @see XgMenuWidget_SetShortcut()
 */
XgStatus XgMenuWidget_AskShortcut(XgMenuWidget menu, XgMenuEntry entry,
                                   uint32_t* outKey, uint32_t* outMods);

/**
 * @brief 在指定位置弹出菜单。[STABLE]
 * @param[in] menu  菜单控件句柄。
 * @param[in] owner 宿主控件句柄（弹出层挂在它的坐标系里）。
 * @param[in] x     弹出位置 X（宿主局部坐标；逻辑像素）。
 * @param[in] y     弹出位置 Y（宿主局部坐标；逻辑像素）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu 或 owner 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 弹出层属于本控件子树；菜单项被激活后自动收起。
 * @see XgMenuWidget_Close()
 */
XgStatus XgMenuWidget_PopupAt(XgMenuWidget menu, XgWidget owner, float x, float y);

/**
 * @brief 收起菜单。[STABLE]
 * @param[in] menu 菜单控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 幂等：未弹出时返回 XG_OK。
 * @see XgMenuWidget_PopupAt()
 */
XgStatus XgMenuWidget_Close(XgMenuWidget menu);

/**
 * @brief 查询菜单是否处于弹出态。[STABLE]
 * @param[in]  menu 菜单控件句柄。
 * @param[out] out  是否弹出（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   menu 或 out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgMenuWidget_PopupAt()
 */
XgStatus XgMenuWidget_AskOpen(XgMenuWidget menu, bool* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_MENU_H */
