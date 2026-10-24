/*==============================================================================
 *  XGUI — 无障碍合规检查器（a11y conformance checker）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools（引擎配套工具） / a11y（无障碍合规检查器）
 *  职责:   控件树（活对象）→ 角色/名称/状态/值覆盖率 + 树结构合法性 + 对比度报告
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **它是 L7 的验收器，不是屏幕阅读器**（26 篇 §0 的三层判据：输入 = 引擎
 *      自身状态，输出 = 诊断/度量）。它**不造控件**、**不实现无障碍语义**：
 *      角色/名称/状态/值一律**问引擎**（`XgA11y_*`），对照度按 WCAG 2.2 的
 *      标准公式在本台计算（公式是公开标准，不是引擎机制）。
 *
 *      **判据逐条对照 README 的验收标准**，每条给出 PASS / FAIL / UNVERIFIED
 *      三态：
 *        · PASS       = 判据已评估且满足；
 *        · FAIL       = 判据已评估且**不满足**（= 引擎缺陷，判红）；
 *        · UNVERIFIED = **引擎缺少该判据所需的能力**（不是"通过"，也不是
 *                       "失败"）——如实登记，不许用"跑通了"冒充通过。
 *
 *      **为什么要有 UNVERIFIED**：某条判据所需的**公共导出缺失**时，该判据
 *      **在本台上无法被评估**。把它写成 PASS 就是伪绿 ⇒ 本台登记 UNVERIFIED
 *      并在报告里写明缺什么 API，交负责人裁决（补 API 还是改判据）。
 *
 *      **焦点序判据已从"无法评估"转为"真的评估"**（2026-10-22）：公共冻结面
 *      补齐了焦点环 API（`XgWidget_SetFocus` / `XgWidget_AskFocusOrder`）⇒
 *      `FOCUS_EQ_TAB` 现在**逐项实测**（Tab 序 vs 朗读序 + 焦点环），它
 *      **可能判红**。代价：它依赖的导出若缺失，**不再是 UNVERIFIED，而是判红
 *      并点名缺哪个导出**——"能力缺失"绝不能变成伪绿。
 *
 *      **朗读序断言是"焦点序 == Tab 序"的前提**：a11y 树是控件树的剪枝
 *      投影（09 篇 §7.1）⇒ 若朗读序与控件树前序一致，则焦点序与 Tab 序
 *      一致。`FOCUS_EQ_TAB` 现在**直接实测**这个等式（不再只验前提），
 *      并另行实测"焦点环至多一个焦点 / 旧焦点被撤销"。
 *
 *      **自检含负例**（`--selftest`）：本台必须能"判红"。故意植入缺名 /
 *      乱序注册 / 低对比度三处缺陷，断言对应判据确实 FAIL ⇒ 一个永远绿的
 *      检查器比没有检查器更危险。
 *------------------------------------------------------------------------------
 *  依赖:   XGUI/Core/Status.h、XGUI/Widget/A11y.h、XGUI/Widget/Theme.h、
 *          XGUI/Widget/Style.h、XGUI/Widget/Widget.h（公共头；不新增公共 API）
 *  导出:   （无——工具不导出任何符号）
 *  不变量: 遍历一律显式栈（禁递归）；判据状态只由实测填充，不预设
 *  线程:   ctx-confined（单线程工具；控件绑定创建线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（B2 批次：无障碍合规检查器落地）
 *      2026-10-22  rev2  FOCUS_EQ_TAB 由硬编码 UNVERIFIED 改为**真实动态求值**
 *                  （Tab 序 vs 朗读序逐项比对 + 焦点环"同时至多一个 / 旧焦点撤销"）；
 *                  所需公共导出缺失或不可用 ⇒ **判红并点名缺哪个导出**，不得判 PASS；
 *                  自检负例 3/4 换锚（原锚随引擎缺陷 #3 的修复而恒绿）、负例 5 改述。
 *      2026-10-24  rev3  修 clang 专属诊断 `-Wsign-conversion`（gcc 构型**看不见**
 *                  ⇒ clang 构型编不过）：`nodes.begin() + static_cast<size_t>(got)`
 *                  的偏移量被转成**无符号**，而 `iterator::operator+` 收的是
 *                  **有符号**的 `difference_type` ⇒ 符号性隐式改变。
 *                  **按仓内既有约定修**（`src/Text/Shaping.cpp`、`src/Input/Gesture.cpp`、
 *                  `src/Widget/A11y.cpp`、`tests/Fuzz/Common/FuzzCorpus.cpp` 一致：
 *                  整数下标转**有符号差类型**）⇒ 改用 `static_cast<std::ptrdiff_t>(got)`
 *                  （补 `<cstddef>` 头）。**无范围问题**：`got` 出自
 *                  `XgA11y_AskTree` 的第二段调用，契约保证 `got <= cap == count`，
 *                  且 `count` 是 `int32_t` ⇒ 转 `ptrdiff_t`（64 位）**不截断、不改符号**；
 *                  容量不足时引擎返回 `XG_OVERFLOW` ⇒ 本函数在到达 `assign` 之前
 *                  即已返回，**不写半状态**。**行为零变化**。
 *============================================================================*/
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Style.h"
#include "XGUI/Widget/Theme.h"
#include "XGUI/Widget/Widget.h"

namespace a11ytool {

/* ── 判据状态 ─────────────────────────────────────────────────────────────── */

/// 判据结论（三态；UNVERIFIED ≠ PASS）。
enum class Verdict {
    Pass,       ///< 已评估且满足
    Fail,       ///< 已评估且不满足（引擎缺陷）
    Unverified  ///< 引擎缺该判据所需能力（本台无法评估）
};

/// 判据结论的稳定文本。
const char* VerdictText(Verdict v) {
    switch (v) {
    case Verdict::Pass:       return "PASS";
    case Verdict::Fail:       return "FAIL";
    case Verdict::Unverified: return "UNVERIFIED";
    default:                  return "?";
    }
}

/// 一条判据（id 稳定 ⇒ 报告可被机器差分）。
struct Criterion {
    std::string id;       ///< 判据标识
    const char* desc = "";     ///< 判据说明（对照 README 验收标准）
    Verdict verdict = Verdict::Unverified;
    std::string detail;        ///< 实测细节（**必须带数字**）
};

/// 判据表（本台的全部输出单位）。
struct Report {
    std::vector<Criterion> items;

    /// 追加一条判据。
    void Add(const std::string& id, const char* desc, Verdict v, const std::string& detail) {
        Criterion c;
        c.id = id;
        c.desc = desc;
        c.verdict = v;
        c.detail = detail;
        items.push_back(c);
    }

    /// 统计各态条数。
    void Count(int32_t* pass, int32_t* fail, int32_t* unverified) const {
        *pass = 0;
        *fail = 0;
        *unverified = 0;
        for (const Criterion& c : items) {
            if (c.verdict == Verdict::Pass) {
                ++(*pass);
            } else if (c.verdict == Verdict::Fail) {
                ++(*fail);
            } else {
                ++(*unverified);
            }
        }
    }
};

/* ── WCAG 2.2 对比度 ──────────────────────────────────────────────────────── */

/// sRGB 线性化（WCAG 2.x 的相对亮度定义）。
double Linearize(double c) {
    if (c <= 0.03928) {
        return c / 12.92;
    }
    return std::pow((c + 0.055) / 1.055, 2.4);
}

/// 相对亮度（WCAG 2.x：0.2126R + 0.7152G + 0.0722B）。
double RelativeLuminance(const XgStyleColor& c) {
    const double r = Linearize(static_cast<double>(c.r));
    const double g = Linearize(static_cast<double>(c.g));
    const double b = Linearize(static_cast<double>(c.b));
    return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

/// 对比度比值（(L1+0.05)/(L2+0.05)；对称 ⇒ 先取大者）。
double ContrastRatio(const XgStyleColor& a, const XgStyleColor& b) {
    const double la = RelativeLuminance(a);
    const double lb = RelativeLuminance(b);
    const double hi = (la > lb) ? la : lb;
    const double lo = (la > lb) ? lb : la;
    return (hi + 0.05) / (lo + 0.05);
}

/// 比值的可打印形式（保留 3 位小数）。
std::string RatioText(double r) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", r);
    return std::string(buf);
}

/* ── 控件树采集（活对象） ─────────────────────────────────────────────────── */

/// 单个控件的实测语义。
struct WidgetInfo {
    XgWidget w = XG_HANDLE_NULL;  ///< 控件句柄
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;  ///< 控件种类
    int32_t depth = 0;            ///< 在控件树中的深度
    bool registered = false;      ///< 已注册可访问影子
    bool decorative = false;      ///< 被标为装饰性
    XgA11yRole role = XG_A11Y_ROLE_NONE;  ///< 角色
    std::string name;             ///< 可访问名（实测）
    std::string value;            ///< 可访问值（实测）
    uint32_t state = 0;           ///< 可访问状态位（实测）
    bool hasState = false;        ///< 状态可读
    bool hasValue = false;        ///< 值可读
};

/// 采集控件树（**显式栈**，禁递归——树深由调用方决定）。
///
/// @param[in]  root 根控件。
/// @param[out] out  采集结果（按前序）。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus CollectTree(XgWidget root, std::vector<WidgetInfo>* out) {
    struct Frame {
        XgWidget w;
        int32_t depth;
    };
    std::vector<Frame> stack;
    stack.push_back(Frame{root, 0});
    while (!stack.empty()) {
        const Frame frame = stack.back();
        stack.pop_back();
        WidgetInfo info;
        info.w = frame.w;
        info.depth = frame.depth;
        if (XgWidget_AskKind(frame.w, &info.kind) != XG_OK) {
            continue;
        }
        XgA11yRole role = XG_A11Y_ROLE_NONE;
        if (XgA11y_AskRole(frame.w, &role) == XG_OK) {
            info.role = role;
            info.registered = (role != XG_A11Y_ROLE_NONE);
        }
        const char* name = nullptr;
        int32_t nameLen = 0;
        if (XgA11y_AskName(frame.w, &name, &nameLen) == XG_OK) {
            info.name.assign(name, static_cast<size_t>(nameLen));
        }
        const char* value = nullptr;
        int32_t valueLen = 0;
        if (XgA11y_AskValue(frame.w, &value, &valueLen) == XG_OK) {
            info.value.assign(value, static_cast<size_t>(valueLen));
            info.hasValue = true;
        }
        uint32_t state = 0;
        if (XgA11y_AskState(frame.w, &state) == XG_OK) {
            info.state = state;
            info.hasState = true;
        }
        out->push_back(info);

        /* 子控件：两段式查询后压栈（⇒ 出栈顺序为逆序 ⇒ 结果需再反转） */
        int32_t childCount = 0;
        if (XgWidget_AskChildren(frame.w, nullptr, 0, &childCount) != XG_OK || childCount <= 0) {
            continue;
        }
        std::vector<XgHandle> children(static_cast<size_t>(childCount), XG_HANDLE_NULL);
        int32_t got = 0;
        if (XgWidget_AskChildren(frame.w, children.data(), childCount, &got) != XG_OK) {
            continue;
        }
        for (int32_t i = got - 1; i >= 0; --i) {
            stack.push_back(Frame{children[static_cast<size_t>(i)], frame.depth + 1});
        }
    }
    return XG_OK;
}

/// 该角色是否"值语义"（滑块/进度/输入框/开关 ⇒ 应暴露可访问值）。
bool RoleCarriesValue(XgA11yRole role) {
    switch (role) {
    case XG_A11Y_ROLE_TEXT_BOX:
    case XG_A11Y_ROLE_SLIDER:
    case XG_A11Y_ROLE_PROGRESS_BAR:
    case XG_A11Y_ROLE_TOGGLE:
    case XG_A11Y_ROLE_RADIO:
        return true;
    default:
        return false;
    }
}

/// 取 a11y 树（前序；朗读序）。
///
/// @param[in]  root 树根。
/// @param[out] out  节点句柄（前序）。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus AskA11yTree(XgWidget root, std::vector<XgHandle>* out) {
    int32_t count = 0;
    XgStatus st = XgA11y_AskTree(root, nullptr, 0, &count);
    if (st != XG_OK) {
        return st;
    }
    if (count <= 0) {
        return XG_OK;
    }
    std::vector<XgHandle> nodes(static_cast<size_t>(count), XG_HANDLE_NULL);
    int32_t got = 0;
    st = XgA11y_AskTree(root, nodes.data(), count, &got);
    if (st != XG_OK) {
        return st;
    }
    out->assign(nodes.begin(), nodes.begin() + static_cast<std::ptrdiff_t>(got));
    return XG_OK;
}

/// 把朗读序渲染成"kind 序列"文本（诊断用）。
///
/// @param[in] widgets 控件清单（用于反查 kind）。
/// @param[in] tree    朗读序句柄序列。
/// @return 形如 "group/label/text_box/button/toggle" 的文本。
std::string KindSequence(const std::vector<WidgetInfo>& widgets, const std::vector<XgHandle>& tree) {
    std::string text;
    for (XgHandle h : tree) {
        if (!text.empty()) {
            text += "/";
        }
        int32_t kind = static_cast<int32_t>(XG_WIDGET_KIND_NONE);
        for (const WidgetInfo& info : widgets) {
            if (info.w == h) {
                kind = static_cast<int32_t>(info.kind);
                break;
            }
        }
        text += "kind";
        text += std::to_string(kind);
    }
    return text;
}

/* ── 判据实现 ─────────────────────────────────────────────────────────────── */

/// 判据 1：每个可绘制控件都有 a11y 角色（缺失数 = 0）。
void CheckRoleCoverage(const std::vector<WidgetInfo>& widgets, Report* rep) {
    int32_t missing = 0;
    int32_t total = 0;
    std::string names;
    for (const WidgetInfo& info : widgets) {
        ++total;
        if (!info.registered) {
            ++missing;
            if (!names.empty()) {
                names += ",";
            }
            names += "kind";
            names += std::to_string(static_cast<int>(info.kind));
        }
    }
    const Verdict v = (missing == 0) ? Verdict::Pass : Verdict::Fail;
    rep->Add("ROLE_COVERAGE", "每个可绘制控件都有 a11y 角色（缺失数 = 0）", v,
             "控件 " + std::to_string(total) + " 个，缺角色 " + std::to_string(missing) +
                 " 个" + (names.empty() ? "" : ("（" + names + "）")));
}

/// 判据 2：每个可绘制控件都有可访问名（缺失数 = 0）。
void CheckNameCoverage(const std::vector<WidgetInfo>& widgets, Report* rep) {
    int32_t missing = 0;
    int32_t total = 0;
    int32_t named = 0;
    for (const WidgetInfo& info : widgets) {
        ++total;
        if (info.name.empty()) {
            ++missing;
        } else {
            ++named;
        }
    }
    const Verdict v = (missing == 0) ? Verdict::Pass : Verdict::Fail;
    rep->Add("NAME_COVERAGE", "每个可绘制控件都有可访问名（缺失数 = 0）", v,
             "控件 " + std::to_string(total) + " 个，有名 " + std::to_string(named) +
                 " 个，缺名 " + std::to_string(missing) + " 个");
}

/// 判据 3：每个已注册控件都能读出状态位。
void CheckStateCoverage(const std::vector<WidgetInfo>& widgets, Report* rep) {
    int32_t missing = 0;
    int32_t registered = 0;
    for (const WidgetInfo& info : widgets) {
        if (!info.registered) {
            continue;
        }
        ++registered;
        if (!info.hasState) {
            ++missing;
        }
    }
    const Verdict v = (missing == 0) ? Verdict::Pass : Verdict::Fail;
    rep->Add("STATE_COVERAGE", "每个已注册控件都暴露可访问状态", v,
             "已注册 " + std::to_string(registered) + " 个，状态不可读 " +
                 std::to_string(missing) + " 个");
}

/// 判据 4：值语义控件暴露可访问值。
void CheckValueCoverage(const std::vector<WidgetInfo>& widgets, Report* rep) {
    int32_t expected = 0;
    int32_t missing = 0;
    for (const WidgetInfo& info : widgets) {
        if (!RoleCarriesValue(info.role)) {
            continue;
        }
        ++expected;
        if (info.value.empty()) {
            ++missing;
        }
    }
    const Verdict v = (missing == 0) ? Verdict::Pass : Verdict::Fail;
    rep->Add("VALUE_COVERAGE", "值语义控件（输入框/滑块/进度/开关）暴露可访问值", v,
             "值语义控件 " + std::to_string(expected) + " 个，缺值 " +
                 std::to_string(missing) + " 个");
}

/// 判据 5：可访问树结构合法（父链无断裂、无环、无重复 id）。
void CheckTreeStructure(XgWidget root, Report* rep) {
    XgA11yTreeIssue issue;
    std::memset(&issue, 0, sizeof(issue));
    const XgStatus st = XgA11y_ValidateTree(root, &issue);
    std::string detail = "ValidateTree => " + std::string(XgStatus_Text(st));
    if (st == XG_A11Y_TREE_BROKEN) {
        detail += "（缺陷种类 " + std::to_string(issue.kind) + "，深度 " +
                  std::to_string(issue.depth) + "）";
    }
    const Verdict v = (st == XG_OK) ? Verdict::Pass : Verdict::Fail;
    rep->Add("TREE_STRUCTURE", "可访问树结构合法（父链无断裂/无环/无重复 id）", v, detail);
}

/// 判据 6：a11y 树 == 已注册控件集合（不多不少）。
void CheckProjection(const std::vector<WidgetInfo>& widgets, XgWidget root, Report* rep) {
    std::vector<XgHandle> tree;
    const XgStatus st = AskA11yTree(root, &tree);
    if (st != XG_OK) {
        rep->Add("TREE_PROJECTION", "a11y 树节点集合 == 已注册控件集合", Verdict::Fail,
                 "AskTree 失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    int32_t inTreeNotRegistered = 0;
    for (XgHandle h : tree) {
        bool found = false;
        for (const WidgetInfo& info : widgets) {
            if (info.w == h) {
                found = info.registered;
                break;
            }
        }
        if (!found) {
            ++inTreeNotRegistered;
        }
    }
    int32_t registeredNotInTree = 0;
    for (const WidgetInfo& info : widgets) {
        if (!info.registered) {
            continue;
        }
        bool found = false;
        for (XgHandle h : tree) {
            if (h == info.w) {
                found = true;
                break;
            }
        }
        if (!found) {
            ++registeredNotInTree;
        }
    }
    const Verdict v = (inTreeNotRegistered == 0 && registeredNotInTree == 0) ? Verdict::Pass
                                                                            : Verdict::Fail;
    rep->Add("TREE_PROJECTION", "a11y 树节点集合 == 已注册控件集合（不多不少）", v,
             "树节点 " + std::to_string(static_cast<int32_t>(tree.size())) + " 个，树上多余 " +
                 std::to_string(inTreeNotRegistered) + " 个，已注册未入树 " +
                 std::to_string(registeredNotInTree) + " 个");
}

/// 判据 7：朗读序 == 控件树前序投影（"焦点序 == Tab 序"的结构性前提）。
void CheckReadingOrder(const std::vector<WidgetInfo>& widgets, XgWidget root, Report* rep) {
    std::vector<XgHandle> tree;
    const XgStatus st = AskA11yTree(root, &tree);
    if (st != XG_OK) {
        rep->Add("READING_ORDER", "朗读序（a11y 前序）== 控件树前序的注册节点投影",
                 Verdict::Fail, "AskTree 失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    std::vector<XgHandle> expected;
    for (const WidgetInfo& info : widgets) {
        if (info.registered) {
            expected.push_back(info.w);
        }
    }
    int32_t firstDiff = -1;
    const size_t n = (expected.size() < tree.size()) ? expected.size() : tree.size();
    for (size_t i = 0; i < n; ++i) {
        if (expected[i] != tree[i]) {
            firstDiff = static_cast<int32_t>(i);
            break;
        }
    }
    if (firstDiff < 0 && expected.size() != tree.size()) {
        firstDiff = static_cast<int32_t>(n);
    }
    const Verdict v = (firstDiff < 0) ? Verdict::Pass : Verdict::Fail;
    std::string detail = "投影序长度 " + std::to_string(expected.size()) + "，实际朗读序长度 " +
                         std::to_string(tree.size());
    if (firstDiff >= 0) {
        detail += "，首个不一致位置 #" + std::to_string(firstDiff);
    }
    detail += "；朗读序(kind)=" + KindSequence(widgets, tree);
    rep->Add("READING_ORDER", "朗读序（a11y 前序）== 控件树前序的注册节点投影", v, detail);
}

/// 判据 8：兄弟朗读序与注册顺序无关（否则朗读序可与 Tab 序分叉）。
void CheckSiblingOrderIndependence(const std::vector<WidgetInfo>& widgets, XgWidget root,
                                   Report* rep) {
    std::vector<XgHandle> tree;
    const XgStatus st = AskA11yTree(root, &tree);
    if (st != XG_OK) {
        rep->Add("SIBLING_ORDER_INDEPENDENCE", "兄弟朗读序与注册顺序无关（注册逆序时仍等于控件子顺序）",
                 Verdict::Fail, "AskTree 失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    std::vector<XgHandle> expected;
    for (const WidgetInfo& info : widgets) {
        if (info.registered) {
            expected.push_back(info.w);
        }
    }
    bool same = (expected.size() == tree.size());
    for (size_t i = 0; same && i < expected.size(); ++i) {
        same = (expected[i] == tree[i]);
    }
    const Verdict v = same ? Verdict::Pass : Verdict::Fail;
    rep->Add("SIBLING_ORDER_INDEPENDENCE",
             "兄弟朗读序与注册顺序无关（注册逆序时仍等于控件子顺序）", v,
             std::string("注册逆序下的朗读序(kind)=") + KindSequence(widgets, tree) +
                 (same ? " ⇒ 与控件子顺序一致" : " ⇒ **跟随注册顺序**（朗读序可与 Tab 序分叉）"));
}

/// 判据 9：父控件后注册时，兄弟朗读序仍等于控件子顺序。
void CheckLateParentRegistration(const std::vector<WidgetInfo>& widgets, XgWidget root, Report* rep) {
    std::vector<XgHandle> tree;
    const XgStatus st = AskA11yTree(root, &tree);
    if (st != XG_OK) {
        rep->Add("LATE_PARENT_REGISTRATION", "父控件后注册时，兄弟朗读序仍等于控件子顺序",
                 Verdict::Fail, "AskTree 失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    std::vector<XgHandle> expected;
    for (const WidgetInfo& info : widgets) {
        if (info.registered) {
            expected.push_back(info.w);
        }
    }
    bool same = (expected.size() == tree.size());
    for (size_t i = 0; same && i < expected.size(); ++i) {
        same = (expected[i] == tree[i]);
    }
    const Verdict v = same ? Verdict::Pass : Verdict::Fail;
    rep->Add("LATE_PARENT_REGISTRATION", "父控件后注册时，兄弟朗读序仍等于控件子顺序", v,
             std::string("朗读序(kind)=") + KindSequence(widgets, tree) +
                 (same ? " ⇒ 与控件子顺序一致" : " ⇒ **顺序不可预测**（兄弟顺序来自无序表迭代）"));
}

/// 焦点环**能力供给**（生产 = 真实公共导出；自检 = 可控桩）。
///
/// ⚠ 这**不是**弱化判据：生产路径（`RealFocusCapability()`）逐个调用**真实导出**，
///   判据结论完全由实测结果决定。桩只在自检里复现"导出缺失 / 不可用"这条分支，
///   用来证明"能力缺失时判据**不得判 PASS**"。
struct FocusCapability {
    /// 取 Tab 序（两段式；对应公共导出 `XgWidget_AskFocusOrder`）。
    XgStatus (*askFocusOrder)(XgWidget root, XgWidget* out, int32_t cap, int32_t* count) = nullptr;
    /// 授予 / 撤销焦点（对应公共导出 `XgWidget_SetFocus`）。
    XgStatus (*setFocus)(XgWidget w, bool focus) = nullptr;
};

/// 生产环境的焦点环能力（**真实公共导出**）。
///
/// @return 指向真实导出的能力供给。
const FocusCapability& RealFocusCapability() {
    static const FocusCapability cap = {&XgWidget_AskFocusOrder, &XgWidget_SetFocus};
    return cap;
}

/// 自检桩：`XgWidget_SetFocus` **存在但不可用**（模拟导出降级 / 桩实现）。
///
/// @param[in] w     控件句柄（未用）。
/// @param[in] focus 是否授予焦点（未用）。
/// @return 恒为 XG_UNSUPPORTED。
XgStatus StubSetFocusUnavailable(XgWidget, bool) {
    return XG_UNSUPPORTED;
}

/// 自检桩：`XgWidget_AskFocusOrder` **可用**（返回的"Tab 序"就是朗读序本身）。
///
/// ⚠ 作用：让负例 5b 场景里**唯一**的故障是 `XgWidget_SetFocus` 不可用 ⇒ 判据
///   细节必须点名的正是 `XgWidget_SetFocus`，不依赖引擎的 AskFocusOrder 是否健康。
///
/// @param[in]  root  被检树根。
/// @param[out] out   控件数组（两段式）。
/// @param[in]  cap   数组容量。
/// @param[out] count 实际个数（可空）。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus StubAskFocusOrderUsable(XgWidget root, XgWidget* out, int32_t cap, int32_t* count) {
    std::vector<XgHandle> nodes;
    const XgStatus st = AskA11yTree(root, &nodes);
    if (st != XG_OK) {
        return st;
    }
    if (count != nullptr) {
        *count = static_cast<int32_t>(nodes.size());
    }
    if (out == nullptr || cap <= 0) {
        return XG_OK;
    }
    const size_t n = (nodes.size() < static_cast<size_t>(cap)) ? nodes.size()
                                                                : static_cast<size_t>(cap);
    for (size_t i = 0; i < n; ++i) {
        out[i] = nodes[i];
    }
    return XG_OK;
}

/// 判据 8：焦点顺序 == Tab 顺序（**公共面已补焦点环 API ⇒ 本判据可评估**）。
///
/// 三个口径**同时**成立才算满足：
///   ① Tab 序（`XgWidget_AskFocusOrder`）与朗读序（a11y 树前序）**逐项相同**；
///   ② 按 Tab 序逐个授予焦点时，**同时最多一个**控件持有焦点；
///   ③ 授予新焦点时，**旧焦点确实被撤销**。
///
/// ⚠ 判据从"无法评估"变成"真的评估"——它现在**可能判红**（引擎若把 Tab 序
///   改成跟随注册时刻、或焦点环允许两个焦点同时存在，本判据即 FAIL）。
///
/// ⚠ **能力缺失 ⇒ 判红，不得判 PASS**：所需公共导出（`XgWidget_AskFocusOrder`
///   / `XgWidget_SetFocus`）缺失或不可用时，本判据**无法被评估**；此时判 PASS
///   就是伪绿 ⇒ 一律 FAIL，并在细节里**点名缺的是哪个导出**。
///
/// @param[in]  root 被检树根。
/// @param[out] rep  判据结果。
/// @param[in]  cap  焦点环能力供给（生产 = 真实导出）。
void CheckFocusOrder(XgWidget root, Report* rep, const FocusCapability& cap) {
    static const char kDesc[] = "焦点顺序 == Tab 顺序";
    if (cap.askFocusOrder == nullptr) {
        rep->Add("FOCUS_EQ_TAB", kDesc, Verdict::Fail,
                 "公共导出 XgWidget_AskFocusOrder 缺失（Tab 序查询不可用）⇒ 不得判 PASS");
        return;
    }
    if (cap.setFocus == nullptr) {
        rep->Add("FOCUS_EQ_TAB", kDesc, Verdict::Fail,
                 "公共导出 XgWidget_SetFocus 缺失（焦点授予不可用）⇒ 不得判 PASS");
        return;
    }

    /* ① Tab 序（公共导出 XgWidget_AskFocusOrder；两段式查询） */
    int32_t need = 0;
    XgStatus st = cap.askFocusOrder(root, nullptr, 0, &need);
    if (st != XG_OK) {
        rep->Add("FOCUS_EQ_TAB", kDesc, Verdict::Fail,
                 std::string("公共导出 XgWidget_AskFocusOrder 不可用（两段式查询失败：") +
                     XgStatus_Text(st) + "）⇒ 不得判 PASS");
        return;
    }
    std::vector<XgWidget> tab;
    if (need > 0) {
        tab.assign(static_cast<size_t>(need), XG_HANDLE_NULL);
        int32_t got = 0;
        st = cap.askFocusOrder(root, tab.data(), need, &got);
        if (st != XG_OK) {
            rep->Add("FOCUS_EQ_TAB", kDesc, Verdict::Fail,
                     std::string("公共导出 XgWidget_AskFocusOrder 不可用（取回 Tab 序失败：") +
                         XgStatus_Text(st) + "）⇒ 不得判 PASS");
            return;
        }
        if (got < 0 || static_cast<size_t>(got) > tab.size()) {
            rep->Add("FOCUS_EQ_TAB", kDesc, Verdict::Fail,
                     "公共导出 XgWidget_AskFocusOrder 返回个数异常（need=" + std::to_string(need) +
                         " got=" + std::to_string(got) + "）⇒ 不得判 PASS");
            return;
        }
        tab.resize(static_cast<size_t>(got));
    }

    /* ② 朗读序（a11y 树前序） */
    std::vector<XgHandle> reading;
    const XgStatus rst = AskA11yTree(root, &reading);
    if (rst != XG_OK) {
        rep->Add("FOCUS_EQ_TAB", kDesc, Verdict::Fail,
                 std::string("公共导出 XgA11y_AskTree 不可用（朗读序取不到：") +
                     XgStatus_Text(rst) + "）⇒ 不得判 PASS");
        return;
    }

    /* ③ 逐项比对：Tab 序 == 朗读序 */
    bool same = (reading.size() == tab.size());
    int32_t firstDiff = -1;
    for (size_t i = 0; same && i < tab.size(); ++i) {
        if (reading[i] != tab[i]) {
            same = false;
            firstDiff = static_cast<int32_t>(i);
        }
    }
    if (!same && firstDiff < 0) {
        firstDiff = static_cast<int32_t>(tab.size() < reading.size() ? tab.size() : reading.size());
    }

    /* ④ 状态可观测性：Tab 序上的控件必须都有可访问影子（否则焦点环无法核实） */
    int32_t unobservable = 0;
    for (size_t k = 0; k < tab.size(); ++k) {
        uint32_t bits = 0u;
        (void)XgA11y_AskState(tab[k], &bits);
        if ((bits & XG_A11Y_STATE_INVALID) != 0u) {
            ++unobservable;
        }
    }

    /* ⑤ 焦点环：按 Tab 序逐个授予焦点 ⇒ 同时至多一个 + 旧焦点被撤销 */
    int32_t grants = 0;
    int32_t transfers = 0;
    int32_t multiFocus = 0;
    XgWidget previous = XG_HANDLE_NULL;
    for (size_t i = 0; i < tab.size(); ++i) {
        const XgStatus fst = cap.setFocus(tab[i], true);
        if (fst != XG_OK) {
            rep->Add("FOCUS_EQ_TAB", kDesc, Verdict::Fail,
                     std::string("公共导出 XgWidget_SetFocus 不可用（授予焦点失败：") +
                         XgStatus_Text(fst) + "）⇒ 不得判 PASS");
            return;
        }
        ++grants;
        if (previous != XG_HANDLE_NULL) {
            uint32_t prevBits = 0u;
            (void)XgA11y_AskState(previous, &prevBits);
            if ((prevBits & XG_A11Y_STATE_FOCUSED) == 0u) {
                ++transfers;
            }
        }
        int32_t holders = 0;
        for (size_t k = 0; k < tab.size(); ++k) {
            uint32_t bits = 0u;
            (void)XgA11y_AskState(tab[k], &bits);
            if ((bits & XG_A11Y_STATE_FOCUSED) != 0u) {
                ++holders;
            }
        }
        if (holders > 1) {
            ++multiFocus;
        }
        previous = tab[i];
    }
    const bool ringOk = (grants == static_cast<int32_t>(tab.size())) && (multiFocus == 0) &&
                        (unobservable == 0) && (tab.empty() || transfers + 1 == grants);

    const Verdict v = (same && ringOk) ? Verdict::Pass : Verdict::Fail;
    std::string detail = "Tab 序 " + std::to_string(tab.size()) + " 项，朗读序 " +
                         std::to_string(reading.size()) + " 项";
    if (!same) {
        detail += "，首个不一致位置 #" + std::to_string(firstDiff);
    }
    detail += "；焦点环：授予 " + std::to_string(grants) + " 次，旧焦点撤销 " +
              std::to_string(transfers) + " 次，同时多焦点 " + std::to_string(multiFocus) +
              " 次，状态不可观测 " + std::to_string(unobservable) + " 个";
    rep->Add("FOCUS_EQ_TAB", kDesc, v, detail);
}

/// 对比度对的定义（前景/背景 + 阈值 + 说明）。
struct ContrastPair {
    const char* id;
    const char* fgVar;
    const char* bgVar;
    double minRatio;  ///< AA 阈值（普通文本 4.5）
    const char* desc;
};

/// 取主题变量的颜色值。
///
/// @param[in]  theme 主题句柄。
/// @param[in]  name  变量名。
/// @param[out] out   颜色。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus AskThemeColor(XgTheme theme, const char* name, XgStyleColor* out) {
    XgStyleValue value;
    std::memset(&value, 0, sizeof(value));
    const XgStatus st = XgTheme_AskVariable(theme, name, &value);
    if (st != XG_OK) {
        return st;
    }
    if (value.type != XG_STYLE_VALUE_COLOR) {
        return XG_BAD_PARAM;
    }
    *out = value.color;
    return XG_OK;
}

/// 建一套主题变量（**经引擎的主题变量机制**：解析 → 存储 → 回读）。
///
/// @param[in]  theme 主题句柄。
/// @param[in]  pairs 变量名/值表（以空 name 结尾）。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus SetThemeColors(XgTheme theme, const char* const* names, const char* const* values,
                         int32_t count) {
    for (int32_t i = 0; i < count; ++i) {
        const XgStatus st = XgTheme_SetVariable(theme, names[i], values[i], XG_UNIT_PX);
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

/// 判据 9：主题的文字/背景组合达 WCAG 2.2 AA。
void CheckContrast(XgTheme theme, Report* rep) {
    static const ContrastPair kPairs[] = {
        {"TEXT_ON_WINDOW", "fg", "bg", 4.5, "窗口文字 / 窗口背景"},
        {"TEXT_ON_BASE", "baseFg", "baseBg", 4.5, "编辑区文字 / 编辑区背景"},
        {"BUTTON_TEXT_ON_BUTTON", "buttonFg", "buttonBg", 4.5, "按钮文字 / 按钮背景"},
        {"LINK_ON_WINDOW", "linkFg", "bg", 4.5, "链接文字 / 窗口背景"},
    };
    int32_t checked = 0;
    int32_t below = 0;
    std::string detail;
    for (const ContrastPair& pair : kPairs) {
        XgStyleColor fg;
        XgStyleColor bg;
        std::memset(&fg, 0, sizeof(fg));
        std::memset(&bg, 0, sizeof(bg));
        const XgStatus fst = AskThemeColor(theme, pair.fgVar, &fg);
        const XgStatus bst = AskThemeColor(theme, pair.bgVar, &bg);
        if (fst != XG_OK || bst != XG_OK) {
            continue;
        }
        ++checked;
        const double ratio = ContrastRatio(fg, bg);
        if (!detail.empty()) {
            detail += "；";
        }
        detail += std::string(pair.id) + "=" + RatioText(ratio) + "（阈值 " +
                  RatioText(pair.minRatio) + "）";
        if (ratio < pair.minRatio) {
            ++below;
        }
    }
    const Verdict v = (checked > 0 && below == 0) ? Verdict::Pass : Verdict::Fail;
    rep->Add("CONTRAST_WCAG_AA", "主题的文字/背景组合达 WCAG 2.2 AA（普通文本 ≥ 4.5:1）", v,
             "检查 " + std::to_string(checked) + " 对，低于阈值 " + std::to_string(below) +
                 " 对：" + detail);
}

/// 判据 10：引擎自报的无障碍统计（missingSemantic / mappingMissing 恒应为 0）。
void CheckEngineStats(Report* rep) {
    XgA11yStats stats;
    std::memset(&stats, 0, sizeof(stats));
    const XgStatus st = XgA11y_AskStats(&stats);
    if (st != XG_OK) {
        rep->Add("ENGINE_A11Y_STATS", "引擎自报 missingSemantic / mappingMissing 恒为 0",
                 Verdict::Fail, "AskStats 失败：" + std::string(XgStatus_Text(st)));
        return;
    }
    const Verdict v = (stats.missingSemantic == 0 && stats.mappingMissing == 0) ? Verdict::Pass
                                                                                 : Verdict::Fail;
    rep->Add("ENGINE_A11Y_STATS", "引擎自报 missingSemantic / mappingMissing 恒为 0", v,
             "已注册 " + std::to_string(stats.registeredCount) + "，树节点 " +
                 std::to_string(stats.treeNodeCount) + "，缺语义 " +
                 std::to_string(stats.missingSemantic) + "，映射缺失 " +
                 std::to_string(stats.mappingMissing));
}

/* ── 被检树（真实控件） ───────────────────────────────────────────────────── */

/// 被检树的**注册次序**变体（不同变体暴露引擎的不同行为）。
enum class RegOrder {
    Natural,           ///< 父先注册，子按控件顺序注册（应用的最自然写法）
    ReverseChildren,   ///< 父先注册，子**逆序**注册（考察顺序是否与注册耦合）
    ParentLast,        ///< 子先注册，父**后**注册（父注册时子无处挂靠）
    ParentLastReverse, ///< 子先注册且**逆序**注册，父**后**注册
};

/// 被检树的构造参数（供负例自检复用）。
struct TreeSpec {
    bool skipName = false;   ///< 故意不给某个控件命名
    bool badContrast = false;  ///< 故意用低对比度配色
    RegOrder order = RegOrder::Natural;  ///< 注册次序变体
    /// 负例注入：把兄弟朗读序**显式覆盖**成"跟随注册顺序"（复现引擎缺陷 #3 的旧形态）。
    ///
    /// ⚠ 引擎缺陷 #3 已由 `221eede` 修复（朗读序改按**文档序**）⇒ "子逆序注册"
    ///   这个**自然触发**已不再产生缺陷形态 ⇒ 旧负例恒 PASS（检查器少一颗牙）。
    ///   这里用公共导出 `XgA11y_SetChildOrder` 把朗读序**覆盖**回注册顺序，
    ///   制造**同一形态**的缺陷 ⇒ 对应判据必须判红。
    bool readingFollowsRegistration = false;
};

/// 造一棵被检控件树（面板 + 标签 + 输入框 + 按钮 + 开关）。
///
/// @param[in]  spec 构造参数（含负例开关与注册次序变体）。
/// @param[out] root  树根。
/// @param[out] theme 主题句柄（同时建好对比度用的主题变量）。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus BuildTree(const TreeSpec& spec, XgWidget* root, XgTheme* theme) {
    XgStatus st = XgTheme_Create(theme);
    if (st != XG_OK) {
        return st;
    }
    static const char* const kNames[] = {"fg", "baseFg", "buttonFg", "linkFg",
                                         "bg", "baseBg", "buttonBg"};
    static const char* const kValuesLight[] = {"#1A1A1A", "#101010", "#000000", "#0044CC",
                                                "#FFFFFF", "#FFFFFF", "#E0E0E0"};
    static const char* const kValuesBad[] = {"#888888", "#888888", "#888888", "#888888",
                                             "#FFFFFF", "#FFFFFF", "#FFFFFF"};
    const char* const* values = spec.badContrast ? kValuesBad : kValuesLight;
    st = SetThemeColors(*theme, kNames, values, 7);
    if (st != XG_OK) {
        return st;
    }

    XgWidget panel = XG_HANDLE_NULL;
    st = XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &panel);
    if (st != XG_OK) {
        return st;
    }
    *root = panel;

    struct Item {
        XgWidgetKind kind;
        XgA11yRole role;
        const char* name;
        const char* value;
    };
    static const Item kItems[] = {
        {XG_WIDGET_KIND_LABEL, XG_A11Y_ROLE_LABEL, "姓名", nullptr},
        {XG_WIDGET_KIND_EDIT, XG_A11Y_ROLE_TEXT_BOX, "姓名输入", "张三"},
        {XG_WIDGET_KIND_BUTTON, XG_A11Y_ROLE_BUTTON, "确定", nullptr},
        {XG_WIDGET_KIND_TOGGLE, XG_A11Y_ROLE_TOGGLE, "记住我", "1"},
    };

    /* 先建控件（⇒ 子控件顺序 = 创建顺序 = Tab 序的天然顺序） */
    std::vector<XgWidget> kids;
    kids.reserve(4);
    for (const Item& item : kItems) {
        XgWidget w = XG_HANDLE_NULL;
        st = XgWidget_Create(item.kind, panel, &w);
        if (st != XG_OK) {
            return st;
        }
        kids.push_back(w);
    }

    /* 子控件的**注册次序**（负例注入用：把朗读序覆盖回这个次序） */
    std::vector<XgHandle> childRegOrder;
    childRegOrder.reserve(4);

    /* 注册一个子控件（角色 + 名称 + 值）。 */
    auto registerChild = [&](size_t idx) -> XgStatus {
        const Item& item = kItems[idx];
        XgStatus rst = XgA11y_Register(kids[idx], item.role);
        if (rst != XG_OK) {
            return rst;
        }
        childRegOrder.push_back(kids[idx]);
        const bool skipName = spec.skipName && (idx == 1);
        if (!skipName) {
            (void)XgA11y_SetName(kids[idx], item.name);
        }
        if (item.value != nullptr) {
            (void)XgA11y_SetValue(kids[idx], item.value);
        }
        return XG_OK;
    };

    /* 注册父控件（GROUP 角色）。 */
    auto registerPanel = [&]() -> XgStatus {
        const XgStatus rst = XgA11y_Register(panel, XG_A11Y_ROLE_GROUP);
        if (rst != XG_OK) {
            return rst;
        }
        (void)XgA11y_SetName(panel, "表单");
        return XG_OK;
    };

    const size_t count = kids.size();
    /* 两个正交开关：父控件是否**后**注册 / 子控件是否**逆序**注册。 */
    const bool parentLast =
        (spec.order == RegOrder::ParentLast || spec.order == RegOrder::ParentLastReverse);
    const bool reverseChildren =
        (spec.order == RegOrder::ReverseChildren || spec.order == RegOrder::ParentLastReverse);
    if (parentLast) {
        /* 子先注册：此时父未注册 ⇒ 子无处挂靠（引擎须在父注册后补挂） */
        for (size_t i = 0; i < count; ++i) {
            st = registerChild(reverseChildren ? (count - 1u - i) : i);
            if (st != XG_OK) {
                return st;
            }
        }
        st = registerPanel();
        if (st != XG_OK) {
            return st;
        }
    } else {
        st = registerPanel();
        if (st != XG_OK) {
            return st;
        }
        for (size_t i = 0; i < count; ++i) {
            st = registerChild(reverseChildren ? (count - 1u - i) : i);
            if (st != XG_OK) {
                return st;
            }
        }
    }

    /* 负例注入：把兄弟朗读序**覆盖**成"跟随注册顺序"（复现引擎缺陷 #3 的旧形态）。
     *
     * ⚠ 必须在父控件注册**之后**做（朗读序覆盖表挂在父的可访问影子上）。
     */
    if (spec.readingFollowsRegistration && !childRegOrder.empty()) {
        st = XgA11y_SetChildOrder(panel, childRegOrder.data(),
                                  static_cast<int32_t>(childRegOrder.size()));
        if (st != XG_OK) {
            return st;
        }
    }
    return XG_OK;
}

/// 跑一遍完整判据集。
///
/// @param[in]  spec 构造参数。
/// @param[out] rep  判据结果。
/// @return XG_OK 成功（判据结论看 rep）；其它为引擎状态码。
XgStatus RunChecks(const TreeSpec& spec, Report* rep) {
    XgWidget root = XG_HANDLE_NULL;
    XgTheme theme = XG_HANDLE_NULL;
    const XgStatus st = BuildTree(spec, &root, &theme);
    if (st != XG_OK) {
        return st;
    }
    std::vector<WidgetInfo> widgets;
    (void)CollectTree(root, &widgets);
    CheckRoleCoverage(widgets, rep);
    CheckNameCoverage(widgets, rep);
    CheckStateCoverage(widgets, rep);
    CheckValueCoverage(widgets, rep);
    CheckTreeStructure(root, rep);
    CheckProjection(widgets, root, rep);
    CheckReadingOrder(widgets, root, rep);
    CheckFocusOrder(root, rep, RealFocusCapability());
    CheckContrast(theme, rep);
    CheckEngineStats(rep);
    return XG_OK;
}

/// 追加"兄弟顺序独立性"与"父后注册"两条判据（各用一棵专用树）。
///
/// @param[out] rep 判据结果。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus RunOrderProbes(Report* rep) {
    /* 探针 1：子逆序注册 */
    XgWidget rootA = XG_HANDLE_NULL;
    XgTheme themeA = XG_HANDLE_NULL;
    XgStatus st = BuildTree(TreeSpec{false, false, RegOrder::ReverseChildren}, &rootA, &themeA);
    if (st != XG_OK) {
        return st;
    }
    std::vector<WidgetInfo> widgetsA;
    (void)CollectTree(rootA, &widgetsA);
    CheckSiblingOrderIndependence(widgetsA, rootA, rep);

    /* 探针 2：父后注册 */
    XgWidget rootB = XG_HANDLE_NULL;
    XgTheme themeB = XG_HANDLE_NULL;
    st = BuildTree(TreeSpec{false, false, RegOrder::ParentLast}, &rootB, &themeB);
    if (st != XG_OK) {
        return st;
    }
    std::vector<WidgetInfo> widgetsB;
    (void)CollectTree(rootB, &widgetsB);
    CheckLateParentRegistration(widgetsB, rootB, rep);
    return XG_OK;
}

/// 负例探针：把朗读序**覆盖**成"跟随注册顺序"（复现引擎缺陷 #3 的旧形态）。
///
/// ⚠ **只在自检里用**（巡检绝不能注入缺陷，否则巡检必然假红）。
/// ⚠ 这是"负例 3/4 换锚"（2026-10-22）：原锚（子逆序注册 / 父后注册的**自然
///   触发**）随引擎缺陷 #3 的修复（`221eede`）而恒 PASS ⇒ 检查器少一颗牙。
///   这里注入**同一形态**的缺陷（朗读序跟随注册顺序）⇒ 对应判据必须判红。
///
/// @param[out] rep 判据结果。
/// @return XG_OK 成功；其它为引擎状态码。
XgStatus RunNegativeProbes(Report* rep) {
    /* 负例 3：子逆序注册 + 朗读序覆盖成注册顺序 ⇒ SIBLING_ORDER_INDEPENDENCE 必须 FAIL */
    XgWidget rootA = XG_HANDLE_NULL;
    XgTheme themeA = XG_HANDLE_NULL;
    XgStatus st =
        BuildTree(TreeSpec{false, false, RegOrder::ReverseChildren, true}, &rootA, &themeA);
    if (st != XG_OK) {
        return st;
    }
    std::vector<WidgetInfo> widgetsA;
    (void)CollectTree(rootA, &widgetsA);
    CheckSiblingOrderIndependence(widgetsA, rootA, rep);

    /* 负例 4：父后注册（子逆序注册）+ 朗读序覆盖成注册顺序 ⇒ LATE_PARENT_REGISTRATION 必须 FAIL */
    XgWidget rootB = XG_HANDLE_NULL;
    XgTheme themeB = XG_HANDLE_NULL;
    st = BuildTree(TreeSpec{false, false, RegOrder::ParentLastReverse, true}, &rootB, &themeB);
    if (st != XG_OK) {
        return st;
    }
    std::vector<WidgetInfo> widgetsB;
    (void)CollectTree(rootB, &widgetsB);
    CheckLateParentRegistration(widgetsB, rootB, rep);
    return XG_OK;
}

/// 查判据结论。
Verdict FindVerdict(const Report& rep, const char* id) {
    for (const Criterion& c : rep.items) {
        if (c.id == id) {
            return c.verdict;
        }
    }
    return Verdict::Unverified;
}

/// 查判据细节是否**点名**了指定文本（用于"必须指出缺的是哪个导出"这类断言）。
///
/// @param[in] rep    判据结果。
/// @param[in] id     判据 id。
/// @param[in] needle 要点名的文本。
/// @return true 细节里含该文本。
bool DetailMentions(const Report& rep, const char* id, const char* needle) {
    for (const Criterion& c : rep.items) {
        if (c.id == id) {
            return c.detail.find(needle) != std::string::npos;
        }
    }
    return false;
}

/* ── 报告输出 ─────────────────────────────────────────────────────────────── */

/// 把判据表写成文本。
std::string FormatReport(const Report& rep) {
    std::string text;
    int32_t pass = 0;
    int32_t fail = 0;
    int32_t unverified = 0;
    rep.Count(&pass, &fail, &unverified);
    for (const Criterion& c : rep.items) {
        text += "[a11y] ";
        text += c.id;
        text += " verdict=";
        text += VerdictText(c.verdict);
        text += " :: ";
        text += c.desc;
        text += " :: ";
        text += c.detail;
        text += "\n";
    }
    text += "[a11y] SUMMARY pass=" + std::to_string(pass) + " fail=" + std::to_string(fail) +
            " unverified=" + std::to_string(unverified) + "\n";
    return text;
}

/// 写文件（工具的落盘口）。
///
/// @param[in] path 文件路径。
/// @param[in] text 内容。
/// @return true 成功。
bool WriteTextFile(const char* path, const std::string& text) {
    std::FILE* fp = std::fopen(path, "wb");
    if (fp == nullptr) {
        return false;
    }
    const size_t written = std::fwrite(text.data(), 1, text.size(), fp);
    std::fclose(fp);
    return written == text.size();
}

/// 自检（负例必须非空转：植入的缺陷必须被查出）。
///
/// @return 0 全部通过；非 0 失败。
int RunSelfTest() {
    int32_t checks = 0;
    int32_t failures = 0;

    /* 正例：自然注册次序 + 完整语义 ⇒ 关键判据必须 PASS */
    Report good;
    if (RunChecks(TreeSpec(), &good) != XG_OK) {
        std::fprintf(stderr, "[a11y][selftest] 正例构造失败\n");
        return 2;
    }
    const char* const kGoodIds[] = {"ROLE_COVERAGE", "NAME_COVERAGE", "STATE_COVERAGE",
                                    "VALUE_COVERAGE", "TREE_STRUCTURE", "TREE_PROJECTION",
                                    "READING_ORDER", "FOCUS_EQ_TAB", "CONTRAST_WCAG_AA"};
    for (const char* id : kGoodIds) {
        ++checks;
        const Verdict v = FindVerdict(good, id);
        if (v != Verdict::Pass) {
            ++failures;
            std::fprintf(stderr, "[a11y][selftest] 正例判据 %s = %s（期望 PASS）\n", id,
                         VerdictText(v));
        }
    }

    /* 负例 1：缺可访问名 ⇒ NAME_COVERAGE 必须 FAIL */
    Report noName;
    (void)RunChecks(TreeSpec{true, false, RegOrder::Natural}, &noName);
    ++checks;
    if (FindVerdict(noName, "NAME_COVERAGE") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[a11y][selftest] 负例1（缺名）未被查出\n");
    }

    /* 负例 2：低对比度 ⇒ CONTRAST_WCAG_AA 必须 FAIL */
    Report lowContrast;
    (void)RunChecks(TreeSpec{false, true, RegOrder::Natural}, &lowContrast);
    ++checks;
    if (FindVerdict(lowContrast, "CONTRAST_WCAG_AA") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[a11y][selftest] 负例2（低对比度）未被查出\n");
    }

    /* 正例（顺序探针）：引擎缺陷 #3 已修 ⇒ **自然触发**（子逆序注册 / 父后注册）
     * 下两条判据必须 PASS（守住"修复不回退"；负例侧靠注入制造缺陷形态）。 */
    Report probes;
    if (RunOrderProbes(&probes) != XG_OK) {
        std::fprintf(stderr, "[a11y][selftest] 顺序探针构造失败\n");
        return 2;
    }
    ++checks;
    if (FindVerdict(probes, "SIBLING_ORDER_INDEPENDENCE") != Verdict::Pass) {
        ++failures;
        std::fprintf(stderr,
                     "[a11y][selftest] 正例（子逆序注册下朗读序仍等于控件子顺序）未 PASS\n");
    }
    ++checks;
    if (FindVerdict(probes, "LATE_PARENT_REGISTRATION") != Verdict::Pass) {
        ++failures;
        std::fprintf(stderr,
                     "[a11y][selftest] 正例（父后注册下朗读序仍等于控件子顺序）未 PASS\n");
    }

    /* 负例 3：朗读序**跟随注册顺序** ⇒ SIBLING_ORDER_INDEPENDENCE 必须 FAIL。
     *
     * ⚠ 换锚（2026-10-22）：原锚是"子逆序注册 ⇒ 必须 FAIL"，那是**引擎缺陷 #3
     *   的自然触发**；该缺陷已由 `221eede` 修复（朗读序改按文档序）⇒ 原锚恒
     *   PASS（自检长期红灯，且检查器少一颗牙）。现锚 = **同一缺陷形态**：
     *   "朗读序跟随注册顺序" ⇒ 用公共导出 `XgA11y_SetChildOrder` 把兄弟朗读序
     *   覆盖回注册顺序来制造该形态 ⇒ 判据必须判红。
     */
    Report negProbes;
    if (RunNegativeProbes(&negProbes) != XG_OK) {
        std::fprintf(stderr, "[a11y][selftest] 负例探针构造失败\n");
        return 2;
    }
    ++checks;
    if (FindVerdict(negProbes, "SIBLING_ORDER_INDEPENDENCE") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[a11y][selftest] 负例3（朗读序跟随注册顺序）未被查出\n");
    }

    /* 负例 4：父后注册（子逆序注册）+ 朗读序跟随注册顺序 ⇒ LATE_PARENT_REGISTRATION
     * 必须 FAIL（换锚同上：锚点从"自然触发"移到"缺陷形态"）。 */
    ++checks;
    if (FindVerdict(negProbes, "LATE_PARENT_REGISTRATION") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr,
                     "[a11y][selftest] 负例4（父后注册且朗读序跟随注册顺序）未被查出\n");
    }

    /* 负例 5：焦点序判据所需的**公共导出缺失 / 不可用** ⇒ **不得判 PASS**。
     *
     * ⚠ 改述（2026-10-22）：原断言是"FOCUS_EQ_TAB 必须保持 UNVERIFIED"，那与
     *   "判据可评估"**互斥**（判据一旦真的求值就不该再是 UNVERIFIED）⇒ 原断言
     *   已过期。改述为其**本来意图**：能力（公共导出）缺失时，检查器**不得**把
     *   它当成通过（伪绿）——必须**判红**并**点名缺的是哪个导出**。
     */
    XgWidget focusRoot = XG_HANDLE_NULL;
    XgTheme focusTheme = XG_HANDLE_NULL;
    if (BuildTree(TreeSpec(), &focusRoot, &focusTheme) != XG_OK) {
        std::fprintf(stderr, "[a11y][selftest] 负例5（导出缺失）构造失败\n");
        return 2;
    }
    ++checks;  /* 5a：XgWidget_AskFocusOrder 导出缺失（桩 = 空指针） */
    {
        const FocusCapability missingAsk = {nullptr, &XgWidget_SetFocus};
        Report degraded;
        CheckFocusOrder(focusRoot, &degraded, missingAsk);
        if (FindVerdict(degraded, "FOCUS_EQ_TAB") == Verdict::Pass ||
            !DetailMentions(degraded, "FOCUS_EQ_TAB", "XgWidget_AskFocusOrder")) {
            ++failures;
            std::fprintf(stderr,
                         "[a11y][selftest] 负例5a（XgWidget_AskFocusOrder 缺失）未判红或未点名\n");
        }
    }
    ++checks;  /* 5b：XgWidget_SetFocus 导出不可用（唯一故障 = SetFocus 不可用） */
    {
        const FocusCapability brokenSet = {&StubAskFocusOrderUsable, &StubSetFocusUnavailable};
        Report degraded;
        CheckFocusOrder(focusRoot, &degraded, brokenSet);
        if (FindVerdict(degraded, "FOCUS_EQ_TAB") == Verdict::Pass ||
            !DetailMentions(degraded, "FOCUS_EQ_TAB", "XgWidget_SetFocus")) {
            ++failures;
            std::fprintf(stderr,
                         "[a11y][selftest] 负例5b（XgWidget_SetFocus 不可用）未判红或未点名\n");
        }
    }

    std::fprintf(stdout, "[a11y][selftest] checks=%d failures=%d\n", checks, failures);
    return (failures == 0) ? 0 : 1;
}

}  // namespace a11ytool

/* ── 入口 ─────────────────────────────────────────────────────────────────── */

int main(int argc, char** argv) {
    const char* outPath = nullptr;
    bool selftest = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--out=", 6) == 0) {
            outPath = argv[i] + 6;
        } else if (std::strcmp(argv[i], "--selftest") == 0) {
            selftest = true;
        } else {
            std::fprintf(stderr, "用法: %s [--out=<报告文件>] [--selftest]\n", argv[0]);
            return 2;
        }
    }
    if (selftest) {
        return a11ytool::RunSelfTest();
    }

    a11ytool::Report rep;
    const XgStatus st = a11ytool::RunChecks(a11ytool::TreeSpec(), &rep);
    if (st != XG_OK) {
        std::fprintf(stderr, "[a11y] 检查执行失败：%s\n", XgStatus_Text(st));
        return 2;
    }
    const XgStatus pst = a11ytool::RunOrderProbes(&rep);
    if (pst != XG_OK) {
        std::fprintf(stderr, "[a11y] 顺序探针失败：%s\n", XgStatus_Text(pst));
        return 2;
    }
    const std::string text = a11ytool::FormatReport(rep);
    std::fputs(text.c_str(), stdout);
    if (outPath != nullptr) {
        if (!a11ytool::WriteTextFile(outPath, text)) {
            std::fprintf(stderr, "[a11y] 报告写盘失败：%s\n", outPath);
            return 2;
        }
    }
    (void)XgWidget_Shutdown();
    int32_t pass = 0;
    int32_t fail = 0;
    int32_t unverified = 0;
    rep.Count(&pass, &fail, &unverified);
    if (fail > 0) {
        return 1;  /* 判据不满足 = 引擎缺陷 */
    }
    if (unverified > 0) {
        return 2;  /* 有判据无法评估（引擎缺能力）⇒ 如实登记，不是通过 */
    }
    return 0;
}
