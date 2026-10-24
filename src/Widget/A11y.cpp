/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   A11y.cpp
 *  模块:   widget（L7 控件与样式） / a11y（可访问对象树、角色与树接口）
 *  职责:   可访问影子旁表、角色映射、朗读顺序与可访问树的合法性自检
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **a11y 树是控件树的剪枝投影，但链接由本模块持有**：投影规则决定
 *      "谁在树里"（已注册且非装饰性），而**父子链接是显式存下来的**——
 *      否则 `XgA11y_ValidateTree` 无从检出"成环/断链/重复"，一个恒返回
 *      "无问题"的校验等于没有校验（自绘控件是屏幕阅读器失效的头号原因，
 *      门禁若坏掉，失效就无声无息）。
 *      **链接的来源仍是控件树**：注册时沿控件父链向上找"最近的在树祖先"
 *      作为 a11y 父；控件改挂（`XgWidget_SetParent`）后，查询路径会按需
 *      重挂。这样既不要求控件内核知道 a11y 的存在（兄弟模块各持旁表，
 *      见 `Internal/WidgetCore.h` 的约定），又保证树与控件树同构。
 *
 *      **朗读序由树结构决定，不由注册时刻决定**：兄弟节点的先后按它们在
 *      **控件树里的位置**（相对文档序键）排 ⇒ ①注册逆序不会让朗读序逆序，
 *      ②父控件后注册时兄弟顺序仍可预测（09 篇 §7.1：朗读序与 Tab 序同构）。
 *      链接的**时刻**只决定"谁挂在谁下面"，不决定"谁先念"。
 *      **纯视觉态不映射**（09 篇 §7.3 的末行）：hover/active/pressed/
 *      dragging/drop_target **不**映射到可访问状态——它们不该被 AT 播报，
 *      否则屏幕阅读器会在鼠标移动时朗读按钮状态。收敛到"语义状态"是
 *      跨平台对齐的降本手段。
 *
 *      **装饰性豁免不得绕过角色门禁**：`XgA11y_MarkDecorative` 只让控件
 *      退出**朗读序列**，它不豁免"可见可绘制控件必须有角色"——因此它要求
 *      控件**已经有影子**，否则返回 `XG_A11Y_NOT_REGISTERED`。
 *      **禁递归**：树遍历（导出、校验）一律显式栈（01 篇 L018）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、core/diag、
 *          widget/a11y、widget/widget、widget/internal/interactionstate
 *  导出:   XgA11yRole、XG_A11Y_STATE_*、XgA11yDescribeFn、XgA11yTreeIssue、
 *          XgA11yStats、XgA11y_*、XG_ROLE_*_DEFAULT
 *  不变量: 角色创建后不可变（装饰性节点在进入朗读序列前可改）；
 *          a11y 树每个节点至多一个父、父子链接双向一致、无环、id 唯一；
 *          可见可绘制控件必有影子（门禁 G-a11y-1）
 *  线程:   thread-affine（影子树归属控件所属线程；跨线程访问返回
 *          XG_WRONG_THREAD）；注册表由互斥量保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L7 a11y 真实实现：清偿 A-011 门禁空洞）
 *      2026-10-21  rev2  朗读序改按**控件树文档序**（相对路径子下标）排：
 *                       不再跟随注册时刻 / 哈希迭代序 ⇒ 修 tools/a11y 的
 *                       SIBLING_ORDER_INDEPENDENCE 与 LATE_PARENT_REGISTRATION
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev4  失败契约（W-W3）：失败路径**不写**出参（AGENTS §3.2）——
 *                       `AskName`/`AskValue`/`AskParent`/`AskChildren`/`AskTree`/
 *                       `ValidateTree` 的入口哨兵下沉到成功路径；
 *                       `AskDefaultRole` 的 XG_NOT_FOUND 分支不再先写出参。
 *      2026-10-24  rev5  E0 补漏（W-P0）：`AskRole`/`AskState` 的入口哨兵写
 *                       下沉到 `XG_PROPAGATE` **之后**（写在之前＝写在失败路径上
 *                       ⇒ 句柄无效时出参已被改写）；成功路径语义不变。
 *      2026-10-24  rev6  「导出」字段订正：`XgA11yState` → `XG_A11Y_STATE_*`
 *                       （公共头 A11y.h rev7 已订正为 `XG_A11Y_STATE_*` ⇒ 本 TU
 *                        的层内字段同步；旧名在全仓**代码**里不存在 ⇒ 层内面
 *                        「虚构符号」判据命中；**只改注释，逻辑逐字节未变**）
 *============================================================================*/
#include "Widget/Internal/A11yCore.h"
#include "Widget/Internal/InteractionState.h"

#include <string.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Interaction.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 角色 → 平台映射（09 篇 §7.2 的映射表）。
///
/// **表必须齐全**：缺一项即"平台侧无对应"，注册时以
/// `XG_A11Y_MAPPING_MISSING` 拒绝，并计入 `mappingMissing` 统计。
/// 研究篇 §9 记录 GTK4 在 4.24.0 仍漏了"可排序列头未暴露 AT-SPI action"
/// ——逐控件补齐必然有遗漏，所以映射必须机械校验而不是靠自觉。
struct RoleMapping {
    XgA11yRole role;   ///< 角色
    const char* aria;  ///< ARIA 等价名
    const char* uia;   ///< Windows UIA 名
    const char* atspi; ///< AT-SPI 名
};

constexpr RoleMapping kRoleMap[] = {
    {XG_A11Y_ROLE_WINDOW,       "window",        "Window",       "frame"},
    {XG_A11Y_ROLE_GROUP,        "group",         "Group",        "panel"},
    {XG_A11Y_ROLE_BUTTON,       "button",        "Button",       "push button"},
    {XG_A11Y_ROLE_TOGGLE,       "checkbox",      "CheckBox",     "check box"},
    {XG_A11Y_ROLE_RADIO,        "radio",         "RadioButton",  "radio button"},
    {XG_A11Y_ROLE_TEXT_BOX,     "textbox",       "Edit",         "entry"},
    {XG_A11Y_ROLE_LABEL,        "label",         "Text",         "label"},
    {XG_A11Y_ROLE_IMAGE,        "img",           "Image",        "image"},
    {XG_A11Y_ROLE_LINK,         "link",          "Hyperlink",    "link"},
    {XG_A11Y_ROLE_COMBO_BOX,    "combobox",      "ComboBox",     "combo box"},
    {XG_A11Y_ROLE_LIST,         "list",          "List",         "list"},
    {XG_A11Y_ROLE_LIST_ITEM,    "listitem",      "ListItem",     "list item"},
    {XG_A11Y_ROLE_MENU,         "menu",          "Menu",         "menu"},
    {XG_A11Y_ROLE_MENU_ITEM,    "menuitem",      "MenuItem",     "menu item"},
    {XG_A11Y_ROLE_TOOLBAR,      "toolbar",       "ToolBar",      "tool bar"},
    {XG_A11Y_ROLE_SEPARATOR,    "separator",     "Separator",    "separator"},
    {XG_A11Y_ROLE_SLIDER,       "slider",        "Slider",       "slider"},
    {XG_A11Y_ROLE_SCROLL_BAR,   "scrollbar",     "ScrollBar",    "scroll bar"},
    {XG_A11Y_ROLE_PROGRESS_BAR, "progressbar",   "ProgressBar",  "progress bar"},
    {XG_A11Y_ROLE_STATUS,       "status",        "Text",         "status bar"},
    {XG_A11Y_ROLE_ALERT,        "alert",         "Text",         "alert"},
    {XG_A11Y_ROLE_TAB,          "tab",           "TabItem",      "page tab"},
    {XG_A11Y_ROLE_TAB_LIST,     "tablist",       "Tab",          "page tab list"},
    {XG_A11Y_ROLE_CELL,         "cell",          "TableCell",    "table cell"},
    {XG_A11Y_ROLE_ROW,          "row",           "DataItem",     "table row"},
    {XG_A11Y_ROLE_HEADER,       "columnheader",  "HeaderItem",   "table column header"},
    /* ── E2 批次追加的 6 个角色（09 篇 §12.1 E2-4 ② 裁定；只追加） ──────────
     * ⚠ **表必须齐全**：缺一项即"平台侧无对应"，注册时以
     *   `XG_A11Y_MAPPING_MISSING` 拒绝 ⇒ 补这 6 行是"树/表格/分割器/浮层
     *   能拿到可访问影子"的前提。
     * ⚠ SPLITTER 的 ARIA 名与 SEPARATOR 同为 "separator"：ARIA 里可聚焦的
     *   分隔条就是 role=separator（配 aria-valuenow），**不是笔误**；
     *   UIA 侧用 "Splitter"、AT-SPI 侧用 "split pane" 以示区分。 */
    {XG_A11Y_ROLE_TREE,         "tree",          "Tree",         "tree"},
    {XG_A11Y_ROLE_TREE_ITEM,    "treeitem",      "TreeItem",     "tree item"},
    {XG_A11Y_ROLE_TABLE,        "table",         "Table",        "table"},
    {XG_A11Y_ROLE_SPLITTER,     "separator",     "Splitter",     "split pane"},
    {XG_A11Y_ROLE_TOOLTIP,      "tooltip",       "ToolTip",      "tooltip"},
    {XG_A11Y_ROLE_POPUP,        "dialog",        "Window",       "dialog"},
};

/// 可访问状态（缺陷种类）。
constexpr int32_t kIssueBrokenChain = 1;  ///< 父链断裂
constexpr int32_t kIssueCycle       = 2;  ///< 成环
constexpr int32_t kIssueDuplicate   = 3;  ///< id 重复

/// 单个控件的可访问影子（旁表项）。
struct A11yNode {
    XgWidget           widget = XG_HANDLE_NULL;  ///< 影子对应的控件句柄
    XgA11yRole        role = XG_A11Y_ROLE_NONE; ///< 角色（创建后不可变）
    std::string       name;                     ///< 显式可访问名
    std::string       value;                    ///< 显式可访问值
    std::vector<XgHandle> order;                ///< 朗读顺序覆盖
    XgHandle          parent = XG_HANDLE_NULL;  ///< a11y 父节点（显式链接）
    std::vector<XgHandle> children;             ///< a11y 子节点（显式链接）
    XgHandle          linkedWidgetParent = XG_HANDLE_NULL; ///< 建链时的控件父
    bool              decorative = false;       ///< 装饰性（不进朗读序列）
    bool              roleLocked = false;       ///< 角色被锁定（IMMUTABLE 标记）
    bool              roleAuto = false;         ///< 角色是**自动派生的默认角色**（可被显式覆盖）
    bool              nameSet = false;          ///< 名称是否显式设置
    bool              valueSet = false;         ///< 值是否显式设置
    bool              visiting = false;         ///< 瞬态：当前路径上
    bool              visited = false;          ///< 瞬态：本次遍历已访问
};

/// a11y 注册表（进程级；互斥保护）。
struct A11yRegistry {
    std::mutex                                 mutex;
    std::unordered_map<XgHandle, A11yNode>    nodes;
    int64_t                                    mappingMissing = 0;  ///< 映射缺失计数
};

A11yRegistry gA11y;

/// 校验控件句柄（存在 + 线程亲和 + 非绘制项）。
XgStatus checkWidget(XgWidget w) {
    XgWidgetState state = XG_WIDGET_STATE_CREATED;
    return XgWidget_AskState(w, &state);
}

/// 查角色映射（**调用方须已持锁**）。
const RoleMapping* findRoleMapping(XgA11yRole role) {
    for (const RoleMapping& m : kRoleMap) {
        if (m.role == role) {
            return &m;
        }
    }
    return nullptr;
}

/// 控件种类的**默认可访问角色**。
///
/// ⚠ **只覆盖 13 个行为型控件**：基础/容器类（LABEL/BUTTON/PANEL…）**不自动
///   注册**——它们的角色由调用方显式指定；自动注册会改变 a11y 树的内容，
///   属于行为变更，不能顺手做。
/// @return 该种类的默认角色；无默认角色时返回 `XG_A11Y_ROLE_NONE`。
XgA11yRole defaultRoleForKind(XgWidgetKind kind) {
    switch (kind) {
    case XG_WIDGET_KIND_TABS:      return XG_A11Y_ROLE_TAB_LIST;
    case XG_WIDGET_KIND_SPLITTER:  return XG_A11Y_ROLE_SPLITTER;
    case XG_WIDGET_KIND_COMBO:     return XG_A11Y_ROLE_COMBO_BOX;
    case XG_WIDGET_KIND_LIST:      return XG_A11Y_ROLE_LIST;
    case XG_WIDGET_KIND_TREE:      return XG_A11Y_ROLE_TREE;
    case XG_WIDGET_KIND_TABLE:     return XG_A11Y_ROLE_TABLE;
    case XG_WIDGET_KIND_MENU:      return XG_A11Y_ROLE_MENU;
    case XG_WIDGET_KIND_TOOLBAR:   return XG_A11Y_ROLE_TOOLBAR;
    case XG_WIDGET_KIND_STATUSBAR: return XG_A11Y_ROLE_STATUS;
    case XG_WIDGET_KIND_TOOLTIP:   return XG_A11Y_ROLE_TOOLTIP;
    case XG_WIDGET_KIND_POPUP:     return XG_A11Y_ROLE_POPUP;
    case XG_WIDGET_KIND_PROGRESS:  return XG_A11Y_ROLE_PROGRESS_BAR;
    case XG_WIDGET_KIND_SEPARATOR: return XG_A11Y_ROLE_SEPARATOR;
    default:                       return XG_A11Y_ROLE_NONE;
    }
}

/// 查影子节点（**调用方须已持锁**）。
A11yNode* findNode(XgHandle w) {
    auto it = gA11y.nodes.find(w);
    if (it == gA11y.nodes.end()) {
        return nullptr;
    }
    return &it->second;
}

/// 从父节点的子链里摘掉某个子节点（**调用方须已持锁**）。
void detachChild(A11yNode& parent, XgHandle child) {
    for (size_t i = 0; i < parent.children.size(); ++i) {
        if (parent.children[i] == child) {
            parent.children.erase(parent.children.begin() + static_cast<long>(i));
            return;
        }
    }
}

/// 解除节点与其 a11y 父的链接（**调用方须已持锁**）。
void unlinkNode(A11yNode& node) {
    if (node.parent == XG_HANDLE_NULL) {
        return;
    }
    A11yNode* parent = findNode(node.parent);
    if (parent != nullptr) {
        detachChild(*parent, node.widget);
    }
    node.parent = XG_HANDLE_NULL;
}

/// 把节点挂到锚点下（先解除旧链接；锚点为空则变成根）。
///
/// @param[in,out] node   节点。
/// @param[in]     anchor 锚点句柄（XG_HANDLE_NULL = 置为根）。
void linkNode(A11yNode& node, XgHandle anchor) {
    unlinkNode(node);
    if (anchor == XG_HANDLE_NULL) {
        return;
    }
    A11yNode* target = findNode(anchor);
    if (target == nullptr) {
        return;
    }
    target->children.push_back(node.widget);
    node.parent = anchor;
}

/// 沿控件父链向上找"最近的在树祖先"（已注册且非装饰性）。
///
/// @param[in] w 起点控件句柄。
/// @return 祖先句柄；没有则为 XG_HANDLE_NULL。
XgHandle nearestTreeAncestor(XgWidget w) {
    XgHandle cur = XG_HANDLE_NULL;
    if (XgWidget_AskParent(w, &cur) != XG_OK) {
        return XG_HANDLE_NULL;
    }
    int32_t guard = 0;
    while (cur != XG_HANDLE_NULL && guard < XG_WIDGET_TREE_DEPTH_MAX) {
        ++guard;
        A11yNode* node = findNode(cur);
        if (node != nullptr && !node->decorative) {
            return cur;
        }
        XgHandle next = XG_HANDLE_NULL;
        if (XgWidget_AskParent(cur, &next) != XG_OK) {
            break;
        }
        cur = next;
    }
    return XG_HANDLE_NULL;
}

/// 与控件树对齐：清理已销毁控件的影子，补挂缺失的链接，重挂被改挂的控件。
///
/// **只补挂与重挂，不改写"健康"的链接**：既有链接与控件树的冲突留给
/// `XgA11y_ValidateTree` 报告——自愈会掩盖缺陷，而缺陷正是门禁要抓的东西。
void refreshTree() {
    for (auto it = gA11y.nodes.begin(); it != gA11y.nodes.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            unlinkNode(it->second);
            it = gA11y.nodes.erase(it);
        } else {
            ++it;
        }
    }
    for (auto& kv : gA11y.nodes) {
        A11yNode& node = kv.second;
        if (node.decorative) {
            continue;  /* 装饰性节点不进朗读序列：不得被重新挂回树里 */
        }
        XgHandle actual = XG_HANDLE_NULL;
        if (XgWidget_AskParent(node.widget, &actual) != XG_OK) {
            continue;
        }
        if (actual == node.linkedWidgetParent) {
            if (node.parent == XG_HANDLE_NULL && actual != XG_HANDLE_NULL) {
                const XgHandle anchor = nearestTreeAncestor(node.widget);
                if (anchor != XG_HANDLE_NULL) {
                    linkNode(node, anchor);
                }
            }
            continue;
        }
        node.linkedWidgetParent = actual;
        const XgHandle anchor = nearestTreeAncestor(node.widget);
        linkNode(node, anchor);
    }
}

/// 父控件 → 其子表（缓存：同一父的子表只取一次 ⇒ 兄弟排序不退化成 O(n²)）。
struct ChildTable {
    XgHandle             parent = XG_HANDLE_NULL;
    std::vector<XgHandle> kids;
};

/// 取 cur 在 parent 的子表里的下标（-1 = 取不到：不是它的子节点或句柄失效）。
///
/// @param[in,out] cache 子表缓存（按父去重）。
/// @param[in]     parent 父控件句柄。
/// @param[in]     cur    待定位的子控件句柄。
/// @return 子下标；取不到返回 -1。
int32_t childIndexOf(std::vector<ChildTable>* cache, XgHandle parent, XgHandle cur) {
    size_t slot = 0u;
    bool found = false;
    for (size_t i = 0u; i < cache->size(); ++i) {
        if ((*cache)[i].parent == parent) {
            slot = i;
            found = true;
            break;
        }
    }
    if (!found) {
        ChildTable fresh;
        fresh.parent = parent;
        int32_t count = 0;
        if (XgWidget_AskChildren(parent, nullptr, 0, &count) == XG_OK && count > 0) {
            fresh.kids.assign(static_cast<size_t>(count), XG_HANDLE_NULL);
            int32_t got = 0;
            if (XgWidget_AskChildren(parent, fresh.kids.data(), count, &got) == XG_OK && got > 0) {
                fresh.kids.resize(static_cast<size_t>(got));
            } else {
                fresh.kids.clear();
            }
        }
        cache->push_back(std::move(fresh));
        slot = cache->size() - 1u;
    }
    const std::vector<XgHandle>& kids = (*cache)[slot].kids;
    for (size_t i = 0u; i < kids.size(); ++i) {
        if (kids[i] == cur) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

/// 取控件相对 root 的**文档序键**（root → 该控件路径上每一层的子下标序列）。
///
/// **为什么是"路径"而不是"创建序号"**：创建序号与文档序不等价（父先建、子后建
/// 仍可能插到更早建的兄弟之前）⇒ 兄弟顺序必须按**树里的位置**排。
///
/// @param[in]  root  参照控件（a11y 父节点的控件；子节点是它的后代）。
/// @param[in]  w     待取键的控件。
/// @param[in,out] cache 子表缓存。
/// @param[out] key   文档序键。
/// @return true = 取到键（w 是 root 的后代）；false = 取不到（保持原序）。
bool relativeDocKey(XgWidget root, XgHandle w, std::vector<ChildTable>* cache,
                     std::vector<int32_t>* key) {
    key->clear();
    XgHandle cur = w;
    int32_t guard = 0;
    while (guard < XG_WIDGET_TREE_DEPTH_MAX) {
        ++guard;
        if (cur == root) {
            std::reverse(key->begin(), key->end());
            return true;
        }
        XgHandle parent = XG_HANDLE_NULL;
        if (XgWidget_AskParent(cur, &parent) != XG_OK || XgHandle_IsNull(parent)) {
            return false;
        }
        const int32_t index = childIndexOf(cache, parent, cur);
        if (index < 0) {
            return false;
        }
        key->push_back(index);
        cur = parent;
    }
    return false;
}

/// 比较两个文档序键（字典序；一条是另一条的前缀 ⇒ 短者在前 = 祖先在前）。
///
/// @param[in] a 键甲。
/// @param[in] b 键乙。
/// @return a < b 返回负数；相等返回 0；a > b 返回正数。
int32_t compareDocKeys(const std::vector<int32_t>& a, const std::vector<int32_t>& b) {
    const size_t n = (a.size() < b.size()) ? a.size() : b.size();
    for (size_t i = 0u; i < n; ++i) {
        if (a[i] != b[i]) {
            return (a[i] < b[i]) ? -1 : 1;
        }
    }
    if (a.size() == b.size()) {
        return 0;
    }
    return (a.size() < b.size()) ? -1 : 1;
}

/// 朗读顺序：先按覆盖顺序，再按**控件树文档序**追加其余子节点。
///
/// ⚠ **为什么按文档序而不是链接时刻**：朗读序必须与 **Tab 序同构**且**不依赖
///   注册顺序**（09 篇 §7.1）⇒ 兄弟节点的先后由"它们在控件树里的位置"决定。
///   若按链接时刻（= 注册时刻）排，注册逆序 ⇒ 朗读序逆序 ⇒ 朗读序与 Tab 序
///   可分叉（屏幕阅读器与键盘走位不一致）；若按哈希表迭代序排 ⇒ 顺序不可预测。
///   ⇒ 这里按**相对文档序键**（root → 该节点的路径上每一层的子下标）排。
///
/// @param[in] node 节点。
/// @return 排序后的子节点句柄数组。
std::vector<XgHandle> orderedChildren(const A11yNode& node) {
    std::vector<XgHandle> out;
    for (XgHandle handle : node.order) {
        if (std::find(node.children.begin(), node.children.end(), handle) == node.children.end()) {
            continue;  /* 非子节点：忽略 */
        }
        if (std::find(out.begin(), out.end(), handle) == out.end()) {
            out.push_back(handle);
        }
    }
    /* 其余子节点：按控件树文档序排（取不到键的保持原序，排在有键的之后）。 */
    struct Pending {
        XgHandle             handle = XG_HANDLE_NULL;
        std::vector<int32_t> key;
        bool                 keyed = false;
    };
    std::vector<Pending> pending;
    for (XgHandle handle : node.children) {
        if (std::find(out.begin(), out.end(), handle) != out.end()) {
            continue;  /* 已在覆盖顺序里 */
        }
        Pending item;
        item.handle = handle;
        pending.push_back(std::move(item));
    }
    if (pending.size() > 1u) {
        std::vector<ChildTable> cache;
        for (Pending& item : pending) {
            item.keyed = relativeDocKey(node.widget, item.handle, &cache, &item.key);
        }
        std::stable_sort(pending.begin(), pending.end(), [](const Pending& a, const Pending& b) {
            if (a.keyed != b.keyed) {
                return a.keyed;  /* 取到键的排前面 */
            }
            if (!a.keyed) {
                return false;    /* 都没有键 ⇒ 保持原序（稳定排序） */
            }
            return compareDocKeys(a.key, b.key) < 0;
        });
    }
    for (const Pending& item : pending) {
        out.push_back(item.handle);
    }
    return out;
}

/// 前序遍历收集可访问树（显式栈；禁递归）。
///
/// @param[in]  root 树根控件句柄。
/// @param[out] out  节点句柄序列（根在前）。
void collectPreorder(XgWidget root, std::vector<XgHandle>* out) {
    std::vector<XgHandle> stack;
    stack.push_back(root);
    while (!stack.empty()) {
        const XgHandle cur = stack.back();
        stack.pop_back();
        out->push_back(cur);
        A11yNode* node = findNode(cur);
        if (node == nullptr) {
            continue;
        }
        const std::vector<XgHandle> kids = orderedChildren(*node);
        for (size_t i = kids.size(); i > 0; --i) {
            stack.push_back(kids[i - 1]);
        }
    }
}

/// 交互状态位 → 可访问状态位（09 篇 §7.3 的映射表）。
///
/// @param[in] bits 交互状态位掩码。
/// @return 可访问状态位掩码。
uint32_t mapAccessibleState(uint32_t bits) {
    uint32_t out = 0u;
    if ((bits & XG_STATE_DISABLED) != 0u) {
        out |= XG_A11Y_STATE_DISABLED;
    }
    if ((bits & XG_STATE_FOCUSED) != 0u) {
        out |= XG_A11Y_STATE_FOCUSED;
    }
    if ((bits & XG_STATE_FOCUS_VISIBLE) != 0u) {
        out |= XG_A11Y_STATE_FOCUS_VISIBLE;
    }
    if ((bits & XG_STATE_CHECKED) != 0u) {
        out |= XG_A11Y_STATE_CHECKED;
    }
    if ((bits & XG_STATE_INDETERMINATE) != 0u) {
        out |= XG_A11Y_STATE_MIXED;
    }
    if ((bits & XG_STATE_EXPANDED) != 0u) {
        out |= XG_A11Y_STATE_EXPANDED;
    }
    if ((bits & XG_STATE_SELECTED) != 0u) {
        out |= XG_A11Y_STATE_SELECTED;
    }
    if ((bits & XG_STATE_READONLY) != 0u) {
        out |= XG_A11Y_STATE_READONLY;
    }
    if ((bits & XG_STATE_BUSY) != 0u) {
        out |= XG_A11Y_STATE_BUSY;
    }
    return out;
}

}  // namespace

namespace xgui {
namespace widget {

XgStatus A11yDebugSetEdge(XgWidget w, XgHandle parent, bool linkInParentChildren) {
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    A11yNode* node = findNode(w);
    if (node == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }
    node->parent = parent;
    if (linkInParentChildren && parent != XG_HANDLE_NULL) {
        A11yNode* anchor = findNode(parent);
        if (anchor != nullptr) {
            anchor->children.push_back(w);
        }
    }
    return XG_OK;
}

}  // namespace widget
}  // namespace xgui

/* ───────────────────────────────────────────────────────────────────────────
 * A11y.h 的公开导出
 * -------------------------------------------------------------------------- */

XgStatus XgA11y_Register(XgWidget w, XgA11yRole role) {
    XG_PROPAGATE(checkWidget(w));
    if (role == XG_A11Y_ROLE_NONE) {
        return XG_BAD_PARAM;  /* NONE 是"未设置"，不是角色 */
    }
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    if (role == XG_A11Y_ROLE_UNMAPPED) {
        gA11y.mappingMissing++;
        return XG_A11Y_MAPPING_MISSING;
    }
    if (role != XG_A11Y_ROLE_IMMUTABLE && findRoleMapping(role) == nullptr) {
        gA11y.mappingMissing++;
        return XG_A11Y_MAPPING_MISSING;
    }
    auto it = gA11y.nodes.find(w);
    if (it != gA11y.nodes.end()) {
        A11yNode& node = it->second;
        if (node.role == role) {
            return XG_OK;  /* 幂等 */
        }
        if (node.roleAuto) {
            /* **默认角色可被显式角色覆盖**：控件核心在创建时按 kind 自动派生了
             * 默认角色（见 XgIA11y_AutoRegister），而控件自己随后要登记**更精确**
             * 的角色（列表项 ⇒ LIST_ITEM、表格单元格 ⇒ CELL）。
             * ⇒ 自动派生的角色**尚未被"显式确定"**，允许被覆盖一次。
             * ⚠ 覆盖后即视为**显式角色** ⇒ 之后不可再改（角色不可变）。 */
            node.role = role;
            node.roleAuto = false;
            node.roleLocked = (role == XG_A11Y_ROLE_IMMUTABLE);
            return XG_OK;
        }
        if (node.roleLocked || node.role == XG_A11Y_ROLE_IMMUTABLE) {
            return XG_A11Y_ROLE_LOCKED;
        }
        if (!node.decorative) {
            return XG_A11Y_ROLE_LOCKED;  /* 已在朗读序列里 ⇒ 角色不可变 */
        }
        node.role = role;
        node.roleLocked = (role == XG_A11Y_ROLE_IMMUTABLE);
        return XG_OK;
    }
    A11yNode node;
    node.widget = w;
    node.role = role;
    node.roleLocked = (role == XG_A11Y_ROLE_IMMUTABLE);
    XgHandle actual = XG_HANDLE_NULL;
    if (XgWidget_AskParent(w, &actual) == XG_OK) {
        node.linkedWidgetParent = actual;
    }
    gA11y.nodes.emplace(w, std::move(node));
    const XgHandle anchor = nearestTreeAncestor(w);
    if (anchor != XG_HANDLE_NULL) {
        A11yNode* self = findNode(w);
        if (self != nullptr) {
            linkNode(*self, anchor);
        }
    }
    return XG_OK;
}

XgStatus XgA11y_AskRole(XgWidget w, XgA11yRole* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则）：哨兵写必须在
     *   `XG_PROPAGATE` **之后** —— 写在之前就是"写在失败路径上"（句柄无效时
     *   出参已被改写 ⇒ 调用方拿不到半写状态）。
     *   这里是**成功路径**的哨兵：控件未在 a11y 树注册 ⇒ 角色为 NONE。 */
    *out = XG_A11Y_ROLE_NONE;
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    A11yNode* node = findNode(w);
    if (node != nullptr) {
        *out = node->role;
    }
    return XG_OK;
}

XgStatus XgA11y_AskDefaultRole(XgClass cls, XgA11yRole* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* ⚠ **失败不写出参**（AGENTS §3.2）：XG_NOT_FOUND 分支**不得**先写
     *   `XG_A11Y_ROLE_NONE` —— 写了，调用方就分不清"该类无默认角色"与
     *   "默认角色就是 NONE" ⇒ 下面每个**成功**分支各自写出具体角色即可。 */
    switch (cls) {
        case XG_CLASS_WIDGET:
            *out = XG_ROLE_WIDGET_DEFAULT;
            return XG_OK;
        case XG_CLASS_ITEM:
            *out = XG_ROLE_ITEM_DEFAULT;
            return XG_OK;
        case XG_CLASS_WINDOW:
            *out = XG_ROLE_WINDOW_DEFAULT;
            return XG_OK;
        case XG_CLASS_ACCESSIBLE:
            *out = XG_ROLE_ACCESSIBLE_DEFAULT;
            return XG_OK;
        default:
            return XG_NOT_FOUND;
    }
}

XgStatus XgA11y_SetName(XgWidget w, const char* name) {
    if (name == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    A11yNode* node = findNode(w);
    if (node == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }
    node->name.assign(name);
    node->nameSet = true;
    return XG_OK;
}

XgStatus XgA11y_AskName(XgWidget w, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    A11yNode* node = findNode(w);
    if (node == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }
    *out = node->name.c_str();
    if (len != nullptr) {
        *len = static_cast<int32_t>(node->name.size());
    }
    return XG_OK;
}

XgStatus XgA11y_SetValue(XgWidget w, const char* value) {
    if (value == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    A11yNode* node = findNode(w);
    if (node == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }
    node->value.assign(value);
    node->valueSet = true;
    return XG_OK;
}

XgStatus XgA11y_AskValue(XgWidget w, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    const uint32_t bits = xgui::widget::InteractionStateBits(w);
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    A11yNode* node = findNode(w);
    if (node == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }
    if (!node->valueSet) {
        /* 未显式设值时：TOGGLE/RADIO 的值由交互状态推导（09 篇 §7.3） */
        if (node->role == XG_A11Y_ROLE_TOGGLE || node->role == XG_A11Y_ROLE_RADIO) {
            const char* derived = "0";
            if ((bits & XG_STATE_INDETERMINATE) != 0u) {
                derived = "mixed";
            } else if ((bits & XG_STATE_CHECKED) != 0u) {
                derived = "1";
            }
            *out = derived;
            if (len != nullptr) {
                *len = static_cast<int32_t>(strlen(derived));
            }
        } else {
            /* 未设值且角色不推导 ⇒ 成功路径上给出"空串 + 0 长度"哨兵
             * （原入口哨兵承担此语义；失败不写出参 ⇒ 只能挪到成功分支）。 */
            *out = "";
            if (len != nullptr) {
                *len = 0;
            }
        }
        return XG_OK;
    }
    *out = node->value.c_str();
    if (len != nullptr) {
        *len = static_cast<int32_t>(node->value.size());
    }
    return XG_OK;
}

XgStatus XgA11y_AskState(XgWidget w, uint32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则）：哨兵写必须在
     *   `XG_PROPAGATE` **之后** —— 写在之前就是"写在失败路径上"。
     *   这里是**成功路径**的哨兵：控件未在 a11y 树注册 ⇒ 状态为 INVALID。 */
    *out = XG_A11Y_STATE_INVALID;
    const uint32_t bits = xgui::widget::InteractionStateBits(w);
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    A11yNode* node = findNode(w);
    if (node == nullptr) {
        return XG_OK;  /* 未注册 ⇒ INVALID */
    }
    *out = mapAccessibleState(bits);
    return XG_OK;
}

XgStatus XgA11y_AskParent(XgWidget w, XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    if (findNode(w) == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }
    refreshTree();
    A11yNode* node = findNode(w);
    *out = (node != nullptr) ? node->parent : XG_HANDLE_NULL;
    return XG_OK;
}

XgStatus XgA11y_AskChildren(XgWidget w, XgHandle* buf, int32_t cap, int32_t* count) {
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    if (cap < 0) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    if (findNode(w) == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }
    refreshTree();
    A11yNode* node = findNode(w);
    if (node == nullptr) {
        return XG_OK;
    }
    const std::vector<XgHandle> kids = orderedChildren(*node);
    *count = static_cast<int32_t>(kids.size());
    if (buf == nullptr || cap == 0) {
        return XG_OK;  /* 两段式：只取数量 */
    }
    if (cap < *count) {
        return XG_OVERFLOW;  /* 容量不足（已写入需求数） */
    }
    for (int32_t i = 0; i < *count; ++i) {
        buf[i] = kids[static_cast<size_t>(i)];
    }
    return XG_OK;
}

XgStatus XgA11y_SetChildOrder(XgWidget w, const XgHandle* order, int32_t count) {
    if (count < 0) {
        return XG_BAD_PARAM;
    }
    if (count > 0 && order == nullptr) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    A11yNode* node = findNode(w);
    if (node == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }
    node->order.clear();
    for (int32_t i = 0; i < count; ++i) {
        node->order.push_back(order[i]);
    }
    return XG_OK;
}

XgStatus XgA11y_AskTree(XgWidget root, XgHandle* buf, int32_t cap, int32_t* count) {
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    if (cap < 0) {
        return XG_BAD_PARAM;
    }
    XG_PROPAGATE(checkWidget(root));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    if (findNode(root) == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }
    refreshTree();
    std::vector<XgHandle> order;
    collectPreorder(root, &order);
    *count = static_cast<int32_t>(order.size());
    if (buf == nullptr || cap == 0) {
        return XG_OK;
    }
    if (cap < *count) {
        return XG_OVERFLOW;
    }
    for (int32_t i = 0; i < *count; ++i) {
        buf[i] = order[static_cast<size_t>(i)];
    }
    return XG_OK;
}

XgStatus XgA11y_ValidateTree(XgWidget root, XgA11yTreeIssue* issue) {
    XG_PROPAGATE(checkWidget(root));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    if (findNode(root) == nullptr) {
        return XG_A11Y_NOT_REGISTERED;
    }

    /// 遍历帧（显式栈；禁递归）。
    struct Frame {
        XgHandle node;     ///< 当前节点
        size_t   next;     ///< 下一个待访问的子节点下标
        int32_t  depth;    ///< 深度
    };

    XgStatus result = XG_OK;
    XgA11yTreeIssue found;
    found.node = XG_HANDLE_NULL;
    found.kind = 0;
    found.depth = 0;

    std::vector<Frame> stack;
    A11yNode* rootNode = findNode(root);
    rootNode->visiting = true;
    rootNode->visited = true;
    stack.push_back(Frame{root, 0u, 0});

    while (!stack.empty()) {
        const XgHandle cur = stack.back().node;
        const size_t nextIndex = stack.back().next;
        const int32_t depth = stack.back().depth;
        A11yNode* node = findNode(cur);
        std::vector<XgHandle> kids;
        if (node != nullptr) {
            kids = node->children;
        }
        if (nextIndex >= kids.size()) {
            if (node != nullptr) {
                node->visiting = false;
            }
            stack.pop_back();
            continue;
        }
        const XgHandle child = kids[nextIndex];
        stack.back().next = nextIndex + 1u;  /* 先推进游标：下面的 push 会让引用失效 */
        const int32_t childDepth = depth + 1;
        A11yNode* childNode = findNode(child);
        if (childNode == nullptr) {
            found.node = child;
            found.kind = kIssueBrokenChain;
            found.depth = childDepth;
            result = XG_A11Y_TREE_BROKEN;
            break;
        }
        if (childNode->parent != cur) {
            found.node = child;
            found.kind = kIssueBrokenChain;
            found.depth = childDepth;
            result = XG_A11Y_TREE_BROKEN;
            break;
        }
        if (childNode->visiting) {
            found.node = child;
            found.kind = kIssueCycle;
            found.depth = childDepth;
            result = XG_A11Y_TREE_BROKEN;
            break;
        }
        if (childNode->visited) {
            found.node = child;
            found.kind = kIssueDuplicate;
            found.depth = childDepth;
            result = XG_A11Y_TREE_BROKEN;
            break;
        }
        if (childDepth > XG_WIDGET_TREE_DEPTH_MAX) {
            found.node = child;
            found.kind = kIssueBrokenChain;
            found.depth = childDepth;
            result = XG_A11Y_TREE_BROKEN;
            break;
        }
        childNode->visiting = true;
        childNode->visited = true;
        stack.push_back(Frame{child, 0u, childDepth});
    }

    /* 清理瞬态标记（无论是否发现缺陷都要清） */
    for (auto& kv : gA11y.nodes) {
        kv.second.visiting = false;
        kv.second.visited = false;
    }
    if (issue != nullptr) {
        /* 无缺陷时 kind = 0（原入口哨兵的语义，挪到成功路径上产生）；
         * 失败路径（checkWidget / 未注册）**不写** issue。 */
        if (result != XG_OK) {
            *issue = found;
        } else {
            issue->node = XG_HANDLE_NULL;
            issue->kind = 0;
            issue->depth = 0;
        }
    }
    return result;
}

XgStatus XgA11y_MarkDecorative(XgWidget w) {
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    A11yNode* node = findNode(w);
    if (node == nullptr) {
        /* 豁免不得绕过"可见可绘制控件必须有角色"的门禁：
         * 没有影子就没有角色 ⇒ 装饰性标记必须被拒。 */
        return XG_A11Y_NOT_REGISTERED;
    }
    if (node->decorative) {
        return XG_OK;  /* 幂等 */
    }
    const XgHandle anchor = nearestTreeAncestor(w);
    const std::vector<XgHandle> kids = node->children;
    node->decorative = true;
    /* 子节点上提到最近的在树祖先（剪枝投影：装饰性节点被剪掉） */
    for (XgHandle kid : kids) {
        A11yNode* childNode = findNode(kid);
        if (childNode != nullptr) {
            linkNode(*childNode, anchor);
        }
    }
    unlinkNode(*node);
    return XG_OK;
}

XgStatus XgA11y_AskStats(XgA11yStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    memset(out, 0, sizeof(*out));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    out->registeredCount = static_cast<int64_t>(gA11y.nodes.size());
    int64_t treeNodes = 0;
    int64_t missing = 0;
    for (const auto& kv : gA11y.nodes) {
        if (!kv.second.decorative) {
            ++treeNodes;
        }
        if (kv.second.role == XG_A11Y_ROLE_NONE) {
            ++missing;
        }
    }
    out->treeNodeCount = treeNodes;
    out->missingSemantic = missing;
    out->mappingMissing = gA11y.mappingMissing;
    return XG_OK;
}

/* ── 内部导出（不进公共 ABI 面） ────────────────────────────────────────── */

XgStatus XgIA11y_AutoRegister(XgWidget w, XgWidgetKind kind) {
    const XgA11yRole role = defaultRoleForKind(kind);
    if (role == XG_A11Y_ROLE_NONE) {
        /* 该种类无默认角色 ⇒ 不注册（**保持 a11y 树不变**） */
        return XG_OK;
    }
    XG_PROPAGATE(checkWidget(w));
    std::lock_guard<std::mutex> lock(gA11y.mutex);
    if (findRoleMapping(role) == nullptr) {
        gA11y.mappingMissing++;
        return XG_A11Y_MAPPING_MISSING;
    }
    auto it = gA11y.nodes.find(w);
    if (it != gA11y.nodes.end()) {
        /* 已有角色 ⇒ **不覆盖**（显式角色优先于默认角色） */
        return XG_OK;
    }
    A11yNode node;
    node.widget = w;
    node.role = role;
    /* ⚠ 标记为"**自动派生**"：控件随后可显式登记更精确的角色
     *   （列表项 ⇒ LIST_ITEM、表格单元格 ⇒ CELL）——覆盖一次后即视为显式角色。 */
    node.roleAuto = true;
    node.roleLocked = false;
    XgHandle actual = XG_HANDLE_NULL;
    if (XgWidget_AskParent(w, &actual) == XG_OK) {
        node.linkedWidgetParent = actual;
    }
    gA11y.nodes.emplace(w, std::move(node));
    const XgHandle anchor = nearestTreeAncestor(w);
    if (anchor != XG_HANDLE_NULL) {
        A11yNode* self = findNode(w);
        if (self != nullptr) {
            linkNode(*self, anchor);
        }
    }
    return XG_OK;
}

XgA11yRole XgIA11y_DefaultRoleForKind(XgWidgetKind kind) {
    return defaultRoleForKind(kind);
}
