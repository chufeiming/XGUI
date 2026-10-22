/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Tree.h
 *  模块:   widget（L7 控件与样式） / tree（树视图：层级节点、展开折叠与可见行区间）
 *  职责:   树控件的节点层级、展开折叠、选中态与可见行区间
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **树是"有状态的层级模型"，不是"画缩进线的容器"**（09 篇 §2.1）：没有
 *      节点、没有展开态的树只能画出一张静态缩进图——无法响应点击、无法键盘
 *      导航、无法被屏幕阅读器朗读出层级。本头把"节点—父子—展开—选中"四组
 *      语义固化为类型专属的 API，而不是塞进一个通用属性包。
 *      禁止泛型属性包（本批次硬性要求）：`void*` 属性包（Qt 的 QVariant
 *      路线）把"这个控件有哪些能力"退化成运行期查表——编译器不再能发现
 *      "对列表调用展开"这类误用，错误推迟到运行期且现场早已丢失。本引擎的
 *      接口形状由控件语义决定：树有展开，列表有选中，表格有单元格。
 *
 *      **展开态是节点的属性，不是树的属性**（09 篇 §4.1）：因此展开/折叠的
 *      形参是节点而不是树。同理"可见行区间"是树的派生量（依赖展开
 *      态与滚动位置），而"某行对应哪个节点"是一次查询（行号 → 节点），
 *      二者必须分开表达——混成一个"当前项"接口会让虚拟化列表失去可断言性。
 *
 *      **必备四件套**（14 篇 §7.1）：交互状态机（展开/折叠/选中分别驱动
 *      XG_STATE_EXPANDED / XG_STATE_SELECTED）、默认绘制（kind 默认实现，
 *      可经 XgWidget_SetHooks 覆盖）、a11y 角色（XG_ROLE_TREE_DEFAULT）、
 *      样式属性（经 XgStyle_AskDefault 按 kind 取优先级 0 的默认值）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、widget/a11y、widget/widget（仅允许向下依赖）
 *  导出:   XgTree、XgTreeNode、XgTreeNodeFlags、XgTreeNodeOpts、
 *          XG_ROLE_TREE_DEFAULT、XgTree_*
 *  不变量: 节点父子关系无环（深度 <= XG_WIDGET_TREE_DEPTH_MAX）；节点句柄在
 *          所属树内唯一；折叠节点的子节点不计入可见行区间
 *  线程:   thread-affine（控件与节点绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段三：L7 行为型控件公共头）
 *      2026-10-20  rev2  负责人冻结 E2-4 头；默认 a11y 角色改取 TREE，
 *                       并补 TREE_ITEM 角色宏
 *      2026-10-23  rev3  「说明」4→3 段：合并「树是有状态的层级模型」与「禁止泛型属性包」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_WIDGET_TREE_H
#define XGUI_WIDGET_TREE_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Widget.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 树控件句柄 [STABLE]
///
/// 与 `XgWidget` 同型：树**就是**一个控件，由
/// `XgWidget_Create(XG_WIDGET_KIND_TREE, parent, &w)` 创建后直接当作 `XgTree`
/// 使用。不另设一套创建路径——"控件"与"控件句柄"两个真相是典型的分裂根源。
typedef XgHandle XgTree;

/// 树节点句柄 [STABLE]
///
/// 由 `XgTree_AddNode()` 签发；`XG_HANDLE_NULL` 表示"无节点"（根级插入时
/// 的父节点参数即用它）。节点句柄**只在所属树内有效**，跨树使用返回
/// `XG_BAD_PARAM`。
typedef XgHandle XgTreeNode;

/// 树控件的默认可访问角色 [STABLE]
///
/// 树本身取 TREE，树节点取 TREE_ITEM（两个角色已于 A11y.h rev2 追加）。
#define XG_ROLE_TREE_DEFAULT XG_A11Y_ROLE_TREE

/// 树节点的默认可访问角色 [STABLE]
#define XG_ROLE_TREE_ITEM_DEFAULT XG_A11Y_ROLE_TREE_ITEM

/// 树节点标志位（位掩码；数值即 ABI，只追加不复用）[STABLE]
typedef enum XgTreeNodeFlags {
    XG_TREE_NODE_FLAG_NONE       = 0x0000,  ///< 无标志（零值哨兵）
    XG_TREE_NODE_FLAG_SELECTABLE = 0x0001,  ///< 可被选中（默认）
    XG_TREE_NODE_FLAG_CHECKABLE  = 0x0002,  ///< 可勾选（三态）
    XG_TREE_NODE_FLAG_DRAGGABLE  = 0x0004,  ///< 可被拖拽
    XG_TREE_NODE_FLAG_LEAF       = 0x0008   ///< 叶节点：不可展开（无子节点槽）
} XgTreeNodeFlags;

/// 树节点创建描述（版本化选项结构）[STABLE]
///
/// 以 `structSize` 打头：将来追加字段时，按旧头编译的调用方会被**大声拒绝**
/// （读取侧据 structSize 以 XG_BAD_PARAM 拒收），而不是静默越界读。
typedef struct XgTreeNodeOpts {
    int32_t  structSize;  ///< **必须** = sizeof(XgTreeNodeOpts)（向前兼容守卫）
    const char* label;    ///< 节点文本（UTF-8；NUL 结尾；调用方保证调用期间有效）
    uint32_t flags;       ///< 节点标志位（见 XgTreeNodeFlags）
    int32_t  sortKey;     ///< 同级排序键（升序比较；相等时按插入序稳定排序）
} XgTreeNodeOpts;

/**
 * @brief 在树中插入一个节点。[STABLE]
 * @param[in]  tree   树控件句柄。
 * @param[in]  parent 父节点句柄；XG_HANDLE_NULL 表示插入为根级节点。
 * @param[in]  spec   节点描述（structSize 必须与本头一致）。
 * @param[out] out    新建节点句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree/spec/out 无效，或 spec->structSize 不符。
 * @retval XG_STALE_HANDLE tree 或 parent 悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   parent 不在 tree 中，或 parent 为叶节点。
 * @retval XG_WIDGET_DEPTH_EXCEEDED 插入后层级深度超出上限。
 * @note 插入触发树的子树级失效与重排；**不递归**遍历（深度受限）。
 * @see XgTree_RemoveNode()
 */
XgStatus XgTree_AddNode(XgTree tree, XgTreeNode parent, const XgTreeNodeOpts* spec,
                         XgTreeNode* out);

/**
 * @brief 移除一个节点及其全部子树。[STABLE]
 * @param[in] tree 树控件句柄。
 * @param[in] node 待移除的节点句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree 或 node 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 * @note 子树整体移除（不逐个通知）；移除后该子树所有节点句柄一律失效。
 * @see XgTree_AddNode()
 */
XgStatus XgTree_RemoveNode(XgTree tree, XgTreeNode node);

/**
 * @brief 设置节点文本。[STABLE]
 * @param[in] tree  树控件句柄。
 * @param[in] node  节点句柄。
 * @param[in] label 新文本（UTF-8；NUL 结尾；调用方保证调用期间有效）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree/node 无效或 label 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 * @see XgTree_AskLabel()
 */
XgStatus XgTree_SetLabel(XgTree tree, XgTreeNode node, const char* label);

/**
 * @brief 查询节点文本。[STABLE]
 * @param[in]  tree 树控件句柄。
 * @param[in]  node 节点句柄。
 * @param[out] out  节点文本（**borrowed**，仅调用内有效；调用方禁止释放）。
 * @param[out] len  文本字节数（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree/node/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 * @note 文本为借用视图：节点被移除后指针立即失效。
 * @see XgTree_SetLabel()
 */
XgStatus XgTree_AskLabel(XgTree tree, XgTreeNode node, const char** out, int32_t* len);

/**
 * @brief 展开节点。[STABLE]
 * @param[in] tree 树控件句柄。
 * @param[in] node 节点句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree 或 node 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 * @retval XG_READONLY    node 为叶节点（不可展开）。
 * @note 展开后节点置位 XG_STATE_EXPANDED；可见行区间随之重算。
 * @see XgTree_Collapse()
 */
XgStatus XgTree_Expand(XgTree tree, XgTreeNode node);

/**
 * @brief 折叠节点。[STABLE]
 * @param[in] tree 树控件句柄。
 * @param[in] node 节点句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree 或 node 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 * @note 折叠后节点清位 XG_STATE_EXPANDED；被折叠的子树不计入可见行区间。
 * @see XgTree_Expand()
 */
XgStatus XgTree_Collapse(XgTree tree, XgTreeNode node);

/**
 * @brief 查询节点的展开态。[STABLE]
 * @param[in]  tree 树控件句柄。
 * @param[in]  node 节点句柄。
 * @param[out] out  是否展开（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree/node/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 * @see XgTree_Expand()
 */
XgStatus XgTree_AskExpanded(XgTree tree, XgTreeNode node, bool* out);

/**
 * @brief 设置节点的选中态。[STABLE]
 * @param[in] tree 树控件句柄。
 * @param[in] node 节点句柄。
 * @param[in] on   true 选中，false 取消选中。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree 或 node 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 * @retval XG_READONLY    node 不可选择（未置 XG_TREE_NODE_FLAG_SELECTABLE）。
 * @note 选中态驱动 XG_STATE_SELECTED；单选语义下会先清除同树的其它选中节点。
 * @see XgTree_AskSelected()
 */
XgStatus XgTree_SetSelected(XgTree tree, XgTreeNode node, bool on);

/**
 * @brief 查询节点的选中态。[STABLE]
 * @param[in]  tree 树控件句柄。
 * @param[in]  node 节点句柄。
 * @param[out] out  是否选中（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree/node/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 * @see XgTree_SetSelected()
 */
XgStatus XgTree_AskSelected(XgTree tree, XgTreeNode node, bool* out);

/**
 * @brief 查询可见行区间（展开态与滚动位置共同决定）。[STABLE]
 * @param[in]  tree     树控件句柄。
 * @param[out] outFirst 首行行号（失败时不写）。
 * @param[out] outLast  末行行号（含；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree/outFirst/outLast 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       区间非法（无可见行或首行大于末行）。
 * @note 行号是**可见行**序号（已剔除折叠子树），不是节点句柄。
 * @see XgTree_AskNodeAt()
 */
XgStatus XgTree_AskVisibleRows(XgTree tree, int32_t* outFirst, int32_t* outLast);

/**
 * @brief 由可见行号反查节点句柄。[STABLE]
 * @param[in]  tree       树控件句柄。
 * @param[in]  visibleRow 可见行号（0 .. 可见行数-1）。
 * @param[out] out        对应节点句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_RANGE       行号越界。
 * @note 折叠子树不占用行号——这是"可见行"与"节点序"的根本差别。
 * @see XgTree_AskVisibleRows()
 */
XgStatus XgTree_AskNodeAt(XgTree tree, int32_t visibleRow, XgTreeNode* out);

/**
 * @brief 查询节点的直接子节点数。[STABLE]
 * @param[in]  tree 树控件句柄。
 * @param[in]  node 节点句柄。
 * @param[out] out  直接子节点数（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM   tree/node/out 无效。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @retval XG_NOT_FOUND   node 不在 tree 中。
 * @see XgTree_AddNode()
 */
XgStatus XgTree_AskChildCount(XgTree tree, XgTreeNode node, int32_t* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_WIDGET_TREE_H */
