/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   A11y.h
 *  模块:   widget（L7 控件与样式） / a11y（可访问对象树、角色与树接口）
 *  职责:   可访问角色枚举、对象影子注册与可访问树的父子/名称/状态/值接口
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本头是 12 篇 A-011 门禁空洞的清偿对象**：它落地后
 *      `tools/a11y_gate.py` 由 SKIPPED 转为生效——角色映射与树接口
 *      从此被机械校验，而不是靠"文档里写了"来保证。
 *
 *      **角色是对象的固有属性，创建后不可变**（09 篇 §7.1）。研究篇 §9 记录
 *      GTK4 的原文：角色「part of the widget's instance, and cannot be changed
 *      over time」——这样做是为了让 AT-SPI 客户端的树缓存保持有效。本引擎沿用
 *      同一约束，但补一条 GTK4 没有的出路：允许显式"换壳"——角色不可改，
 *      但可以销毁旧控件、创建新控件并迁移属性与状态。
 *
 *      **自绘控件必须声明语义**（09 篇 §7.5）：可见且可绘制的控件若没有
 *      可访问影子，开发构建下断言失败、CI 门禁判红。这不是"文档
 *      建议"——自绘控件是屏幕阅读器失效的头号原因，唯一的有效手段是把它
 *      做成门禁（ADR-7）。
 *      a11y 树是控件树的剪枝投影（09 篇 §7.1）：同构 ⇒ 焦点序与朗读序
 *      天然一致，不需要维护两套顺序。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/class（仅允许向下依赖）
 *  导出:   XgA11yRole、XG_A11Y_STATE_*、XgA11yDescribeFn、XgA11yTreeIssue、
 *          XgA11yStats、XgA11y_*、XG_ROLE_*_DEFAULT
 *  不变量: 角色创建后不可变；a11y 树无环、父链不断裂、id 唯一；
 *          可见可绘制的控件必有可访问影子（开发构建断言）
 *  线程:   thread-affine（可访问对象绑定所属控件的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L6 布局与 L7 控件；
 *      2026-10-21  rev3  补 XG_A11Y_NOT_REGISTERED 的 @retval
 *                       （MarkDecorative / AskTree / ValidateTree 对
 *                       "未注册控件"的处置此前只在实现里，契约未写）
 *                       同时清偿 23 篇台账 A-011「a11y 门禁 SKIPPED」空洞）
 *      2026-10-20  rev2  追加 TREE/TREE_ITEM/TABLE/SPLITTER/TOOLTIP/POPUP
 *                       六个角色（只追加；清偿 E2-4 上报的「角色表缺 5 类控件」
 *                       缺口——此前 Tree/Table/Splitter/Popup 只能退化为 GROUP、
 *                       Tooltip 退化为 ALERT，语义失真）
 *      2026-10-23  rev4  「说明」4→3 段：合并「自绘控件必须声明语义」与「a11y 树是控件树的剪枝投影」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *      2026-10-24  rev5  `ValidateTree` 出参语义补档（E2 诊断载荷档；注释级，不改签名）
 *      2026-10-24  rev6  `AskRole` / `AskState` 的 `@param[out]` 补明失败契约
 *                      （失败不写＝E0 通则；成功且未注册时写哨兵
 *                      XG_A11Y_ROLE_NONE / XG_A11Y_STATE_INVALID；注释级，不改签名）
 *      2026-10-24  rev7  「导出」字段订正：`XgA11yState` → `XG_A11Y_STATE_*`
 *                      （本头无该类型，a11y 状态位以宏族表达）
 *============================================================================*/
#ifndef XGUI_WIDGET_A11Y_H
#define XGUI_WIDGET_A11Y_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Class.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 可访问角色（枚举值即 ABI，只追加不复用；**创建后不可变**）[STABLE]
typedef enum XgA11yRole {
    XG_A11Y_ROLE_NONE          = 0,  ///< 无角色（未设置；未设置的可见控件触发 XG_A11Y_NO_SEMANTIC）
    XG_A11Y_ROLE_WINDOW        = 1,  ///< 窗口/顶层框架
    XG_A11Y_ROLE_GROUP         = 2,  ///< 分组/容器
    XG_A11Y_ROLE_BUTTON        = 3,  ///< 按钮
    XG_A11Y_ROLE_TOGGLE        = 4,  ///< 开关/复选/单选
    XG_A11Y_ROLE_RADIO         = 5,  ///< 单选按钮
    XG_A11Y_ROLE_TEXT_BOX      = 6,  ///< 单行/多行文本输入
    XG_A11Y_ROLE_LABEL         = 7,  ///< 静态文本
    XG_A11Y_ROLE_IMAGE         = 8,  ///< 图像
    XG_A11Y_ROLE_LINK          = 9,  ///< 链接
    XG_A11Y_ROLE_COMBO_BOX     = 10, ///< 组合框
    XG_A11Y_ROLE_LIST          = 11, ///< 列表
    XG_A11Y_ROLE_LIST_ITEM     = 12, ///< 列表项
    XG_A11Y_ROLE_MENU          = 13, ///< 菜单
    XG_A11Y_ROLE_MENU_ITEM     = 14, ///< 菜单项
    XG_A11Y_ROLE_TOOLBAR       = 15, ///< 工具栏
    XG_A11Y_ROLE_SEPARATOR     = 16, ///< 分隔线
    XG_A11Y_ROLE_SLIDER        = 17, ///< 滑块
    XG_A11Y_ROLE_SCROLL_BAR    = 18, ///< 滚动条
    XG_A11Y_ROLE_PROGRESS_BAR  = 19, ///< 进度条
    XG_A11Y_ROLE_STATUS        = 20, ///< 状态文本
    XG_A11Y_ROLE_ALERT         = 21, ///< 警报/提示
    XG_A11Y_ROLE_TAB           = 22, ///< 选项卡
    XG_A11Y_ROLE_TAB_LIST      = 23, ///< 选项卡栏
    XG_A11Y_ROLE_CELL          = 24, ///< 表格单元格
    XG_A11Y_ROLE_ROW           = 25, ///< 表格行
    XG_A11Y_ROLE_HEADER        = 26, ///< 表头
    XG_A11Y_ROLE_UNMAPPED      = 27, ///< 角色未在平台侧映射（⇒ XG_A11Y_MAPPING_MISSING 错误码）
    XG_A11Y_ROLE_IMMUTABLE     = 28, ///< 角色不可变更（只读语义标记）
    XG_A11Y_ROLE_TREE          = 29, ///< 树控件（节点本身取 TREE_ITEM）
    XG_A11Y_ROLE_TREE_ITEM     = 30, ///< 树节点
    XG_A11Y_ROLE_TABLE         = 31, ///< 表格（表头/行/单元格分别取 HEADER/ROW/CELL）
    XG_A11Y_ROLE_SPLITTER      = 32, ///< 分隔条（可拖动的分隔器）
    XG_A11Y_ROLE_TOOLTIP       = 33, ///< 浮动提示
    XG_A11Y_ROLE_POPUP         = 34  ///< 弹出层（菜单宿主/浮层容器）
} XgA11yRole;

/// 可访问状态位（位掩码；只追加不复用）[STABLE]
#define XG_A11Y_STATE_DISABLED    0x00000001u  ///< 禁用
#define XG_A11Y_STATE_FOCUSED     0x00000002u  ///< 持有焦点
#define XG_A11Y_STATE_FOCUS_VISIBLE 0x00000004u ///< 焦点可见
#define XG_A11Y_STATE_CHECKED     0x00000008u  ///< 勾选
#define XG_A11Y_STATE_MIXED       0x00000010u  ///< 三态中的未定
#define XG_A11Y_STATE_EXPANDED    0x00000020u  ///< 展开
#define XG_A11Y_STATE_SELECTED    0x00000040u  ///< 被选中
#define XG_A11Y_STATE_READONLY    0x00000080u  ///< 只读
#define XG_A11Y_STATE_BUSY        0x00000100u  ///< 忙碌
#define XG_A11Y_STATE_INVALID     0x80000000u  ///< 不可用（无障碍对象未注册）

/// 各类对象默认角色（门禁 A1 的机械校验锚点）[STABLE]
#define XG_ROLE_WIDGET_DEFAULT      XG_A11Y_ROLE_GROUP   ///< 通用控件的默认角色
#define XG_ROLE_ITEM_DEFAULT        XG_A11Y_ROLE_NONE    ///< 纯绘制项默认不进无障碍树
#define XG_ROLE_WINDOW_DEFAULT      XG_A11Y_ROLE_WINDOW  ///< 窗口的默认角色
#define XG_ROLE_ACCESSIBLE_DEFAULT  XG_A11Y_ROLE_GROUP   ///< 独立可访问对象的默认角色

/// 可访问树的缺陷描述（供门禁与诊断定位）[STABLE]
typedef struct XgA11yTreeIssue {
    XgHandle node;     ///< 出问题的节点句柄（0 = 未知）
    int32_t  kind;     ///< 缺陷种类（0 = 未知；1 = 父链断裂；2 = 成环；3 = id 重复）
    int32_t  depth;    ///< 遍历深度（用于定位成环位置）
} XgA11yTreeIssue;

/// 可访问树统计（可观测性）[STABLE]
typedef struct XgA11yStats {
    int64_t registeredCount;  ///< 已注册可访问对象数
    int64_t treeNodeCount;    ///< 当前 a11y 树节点数
    int64_t missingSemantic;  ///< 可见可绘制但缺语义的对象数（**恒应为 0**）
    int64_t mappingMissing;   ///< 角色缺平台映射的计数（**恒应为 0**）
} XgA11yStats;

/**
 * @brief 控件的无障碍描述回调类型（子类化扩展点）。[STABLE]
 * @param[in]  w       被描述的控件句柄。
 * @param[out] outRole 该控件应报告的角色。
 * @param[in]  user    注册钩子时传入的用户数据。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM outRole 为空。
 * @note 回调在**编译角色**时被调用一次，结果被缓存；不在每帧调用。
 * @see XgA11y_AskRole()
 */
typedef XgStatus (*XgA11yDescribeFn)(XgWidget w, XgA11yRole* outRole, void* user);

/**
 * @brief 为控件注册可访问影子（确立其角色）。[STABLE]
 * @param[in] w    控件句柄。
 * @param[in] role 角色（**创建后不可变**）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 role 非法。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_ROLE_LOCKED 角色已确定，不可更改。
 * @note 必须在控件**可见之前**注册——否则开发构建会因缺语义而断言失败。
 * @see XgA11y_AskRole()
 */
XgStatus XgA11y_Register(XgWidget w, XgA11yRole role);

/**
 * @brief 查询控件的可访问角色。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 角色（未注册时为 XG_A11Y_ROLE_NONE）。
 *                  **失败时不写**（E0 通则：失败路径出参逐字节保持调用方原值）；
 *                  成功且对象未在可访问树注册时写出哨兵值 XG_A11Y_ROLE_NONE，
 *                  成功且已注册时写出该节点的实测角色。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @see XgA11y_Register()
 */
XgStatus XgA11y_AskRole(XgWidget w, XgA11yRole* out);

/**
 * @brief 查询对象类的默认可访问角色。[STABLE]
 * @param[in]  cls  对象类。
 * @param[out] out  默认角色。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_NOT_FOUND 该对象类无默认角色。
 * @note 默认角色由各对象类的 XG_ROLE_*_DEFAULT 宏给出。
 * @see XgA11y_Register()
 */
XgStatus XgA11y_AskDefaultRole(XgClass cls, XgA11yRole* out);

/**
 * @brief 设置控件的可访问名称。[STABLE]
 * @param[in] w    控件句柄。
 * @param[in] name 名称（UTF-8；NUL 结尾；调用方保证在调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 name 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_NOT_REGISTERED 控件未注册可访问影子。
 * @note 名称来源优先级：显式设置 > 关联标签 > 唯一子控件文本 > 控件标识。
 * @see XgA11y_AskName()
 */
XgStatus XgA11y_SetName(XgWidget w, const char* name);

/**
 * @brief 查询控件的可访问名称。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 名称（**borrowed**，仅调用内有效）。
 * @param[out] len 名称字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_NOT_REGISTERED 控件未注册可访问影子。
 * @see XgA11y_SetName()
 */
XgStatus XgA11y_AskName(XgWidget w, const char** out, int32_t* len);

/**
 * @brief 设置控件的可访问值。[STABLE]
 * @param[in] w    控件句柄。
 * @param[in] value 值（UTF-8；NUL 结尾；调用方保证在调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 value 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_NOT_REGISTERED 控件未注册可访问影子。
 * @see XgA11y_AskValue()
 */
XgStatus XgA11y_SetValue(XgWidget w, const char* value);

/**
 * @brief 查询控件的可访问值。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 值（**borrowed**，仅调用内有效）。
 * @param[out] len 值字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_NOT_REGISTERED 控件未注册可访问影子。
 * @see XgA11y_SetValue()
 */
XgStatus XgA11y_AskValue(XgWidget w, const char** out, int32_t* len);

/**
 * @brief 查询控件的可访问状态位掩码。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 状态位掩码（未注册时为 XG_A11Y_STATE_INVALID）。
 *                  **失败时不写**（E0 通则：失败路径出参逐字节保持调用方原值）；
 *                  成功且对象未在可访问树注册时写出哨兵值 XG_A11Y_STATE_INVALID，
 *                  成功且已注册时写出由交互状态位映射而来的实测状态掩码。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 状态由交互状态位**映射**而来（09 篇 §7.3）；纯视觉态
 *       （hover/active/pressed/dragging）**不映射**——它们不该被 AT 播报。
 * @see XG_A11Y_STATE_*
 */
XgStatus XgA11y_AskState(XgWidget w, uint32_t* out);

/**
 * @brief 查询控件在可访问树中的父节点。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] out 父节点句柄（根节点为 XG_HANDLE_NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 out 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_NOT_REGISTERED 控件未注册可访问影子。
 * @see XgA11y_AskChildren()
 */
XgStatus XgA11y_AskParent(XgWidget w, XgHandle* out);

/**
 * @brief 列出控件在可访问树中的子节点。[STABLE]
 * @param[in]  w   控件句柄。
 * @param[out] buf 接收子节点句柄的缓冲区（可空，仅查询数量）。
 * @param[in]  cap 缓冲区容量（元素个数）。
 * @param[out] count 子节点数量。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 count 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_NOT_REGISTERED 控件未注册可访问影子。
 * @retval XG_OVERFLOW    容量不足（**已写入需求数**；buf 内容不可依赖）。
 * @note 两段式查询：buf 传 NULL 且 cap 传 0 可只取数量。
 * @see XgA11y_AskParent()
 */
XgStatus XgA11y_AskChildren(XgWidget w, XgHandle* buf, int32_t cap, int32_t* count);

/**
 * @brief 覆盖控件子节点的朗读顺序。[STABLE]
 * @param[in] w     控件句柄。
 * @param[in] order 子节点句柄数组（按朗读顺序）。
 * @param[in] count 数组长度。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效或 count 为负。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_NOT_REGISTERED 控件未注册可访问影子。
 * @note 未在数组中出现的子节点**按原顺序追加在后面**；数组中的非子节点被忽略。
 * @see XgA11y_AskChildren()
 */
XgStatus XgA11y_SetChildOrder(XgWidget w, const XgHandle* order, int32_t count);

/**
 * @brief 导出可访问树（两段式）。[STABLE]
 * @param[in]  root  树根控件句柄。
 * @param[out] buf   接收节点句柄的缓冲区（可空，仅查询数量）。
 * @param[in]  cap   缓冲区容量（元素个数）。
 * @param[out] count 节点数量。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   root 无效或 count 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_OVERFLOW    容量不足（**已写入需求数**；buf 内容不可依赖）。
 * @retval XG_A11Y_NOT_REGISTERED 根控件未注册到可访问树。
 * @note 导出顺序为**前序遍历**（根 → 子，兄弟按插入序）——即朗读顺序。
 * @see XgA11y_ValidateTree()
 */
XgStatus XgA11y_AskTree(XgWidget root, XgHandle* buf, int32_t cap, int32_t* count);

/**
 * @brief 校验可访问树的结构合法性。[STABLE]
 * @param[in]  root  树根控件句柄。
 * @param[out] issue 首个缺陷的描述（无缺陷时 kind 为 0）。
 * @note **失败路径的出参语义（E2 诊断载荷档）**：`XG_A11Y_TREE_BROKEN` 这一失败码
 *       **本身即载荷载体**（它编码了"树有缺陷"这一事实）⇒ 在该码上**写入**首个缺陷
 *       描述；**其余一切失败码**（`XG_BAD_PARAM` / `XG_STALE_HANDLE` /
 *       `XG_WRONG_THREAD` / `XG_A11Y_NOT_REGISTERED`）⇒ **不写**（保持调用方原值）。
 *       依据：AGENTS §3.2 与 01 篇 §6 的两档例外（E1 容量档 / E2 诊断载荷档）——
 *       调用方由**失败码**区分成败，不存在"半写状态被误读为成功"的风险。
 * @return XgStatus 成功返回 XG_OK（结构合法）。
 * @retval XG_BAD_PARAM   root 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_TREE_BROKEN 树结构非法（父链断裂/成环/id 重复）。
 * @retval XG_A11Y_NOT_REGISTERED 根控件未注册到可访问树。
 * @note 遍历**用显式栈**（禁递归，01 篇 L018）；深度上限
 *       XG_WIDGET_TREE_DEPTH_MAX。
 * @see XgA11y_AskTree()
 */
XgStatus XgA11y_ValidateTree(XgWidget root, XgA11yTreeIssue* issue);

/**
 * @brief 标记控件为装饰性（不进入可访问树）。[STABLE]
 * @param[in] w 控件句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   w 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_A11Y_NOT_REGISTERED 控件未注册到可访问树。
 * @note 豁免**必须留痕**：门禁扫描本接口的调用点生成豁免清单，
 *       清单为空或无编号即判红（01 篇 §2 的 lint-bless 台账同构）。
 * @see XgA11y_Register()
 */
XgStatus XgA11y_MarkDecorative(XgWidget w);

/**
 * @brief 取可访问树统计。[STABLE]
 * @param[out] out 统计快照（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note missingSemantic 与 mappingMissing **恒应为 0**——非零即内核缺陷。
 * @see XgA11yStats
 */
XgStatus XgA11y_AskStats(XgA11yStats* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_A11Y_H */
