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
 *      **为什么要有 UNVERIFIED**：当前公共冻结面**没有焦点环 API**
 *      （无 `XgWidget_SetFocus` / 无 Tab 序查询）⇒ "焦点顺序 == Tab 顺序"
 *      这条判据**在本台上无法被评估**。把它写成 PASS 就是伪绿 ⇒ 本台登记
 *      UNVERIFIED 并在报告里写明缺什么 API，交负责人裁决（补 API 还是改判据）。
 *
 *      **朗读序断言是"焦点序 == Tab 序"的必要前提**：a11y 树是控件树的剪枝
 *      投影（09 篇 §7.1）⇒ 若朗读序与控件树前序一致，则将来引擎补上焦点环后
 *      两者必然一致。本台实测这条前提（READING_ORDER），并**实测引擎当前的
 *      实际行为**（注册顺序 vs 子控件顺序是否一致）——不一致即引擎缺陷。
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
 *============================================================================*/
#include <cmath>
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
    const char* id = "";       ///< 判据标识
    const char* desc = "";     ///< 判据说明（对照 README 验收标准）
    Verdict verdict = Verdict::Unverified;
    std::string detail;        ///< 实测细节（**必须带数字**）
};

/// 判据表（本台的全部输出单位）。
struct Report {
    std::vector<Criterion> items;

    /// 追加一条判据。
    void Add(const char* id, const char* desc, Verdict v, const std::string& detail) {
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
    out->assign(nodes.begin(), nodes.begin() + static_cast<size_t>(got));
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

/// 判据 8：焦点顺序 == Tab 顺序（**引擎缺焦点环 API ⇒ UNVERIFIED**）。
void CheckFocusOrder(Report* rep) {
    rep->Add("FOCUS_EQ_TAB", "焦点顺序 == Tab 顺序", Verdict::Unverified,
             "公共冻结面无焦点环 API（无 XgWidget_SetFocus / 无 Tab 序查询导出）"
             "⇒ 本台无法评估该判据；已改验其结构性前提 READING_ORDER");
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
    Natural,         ///< 父先注册，子按控件顺序注册（应用的最自然写法）
    ReverseChildren, ///< 父先注册，子**逆序**注册（考察顺序是否与注册耦合）
    ParentLast      ///< 子先注册，父**后**注册（父注册时子无处挂靠）
};

/// 被检树的构造参数（供负例自检复用）。
struct TreeSpec {
    bool skipName = false;   ///< 故意不给某个控件命名
    bool badContrast = false;  ///< 故意用低对比度配色
    RegOrder order = RegOrder::Natural;  ///< 注册次序变体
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

    /* 注册一个子控件（角色 + 名称 + 值）。 */
    auto registerChild = [&](size_t idx) -> XgStatus {
        const Item& item = kItems[idx];
        XgStatus rst = XgA11y_Register(kids[idx], item.role);
        if (rst != XG_OK) {
            return rst;
        }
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
    if (spec.order == RegOrder::ParentLast) {
        /* 子先注册：此时父未注册 ⇒ 子无处挂靠（引擎须在父注册后补挂） */
        for (size_t i = 0; i < count; ++i) {
            st = registerChild(i);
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
        if (spec.order == RegOrder::ReverseChildren) {
            for (size_t i = count; i > 0; --i) {
                st = registerChild(i - 1);
                if (st != XG_OK) {
                    return st;
                }
            }
        } else {
            for (size_t i = 0; i < count; ++i) {
                st = registerChild(i);
                if (st != XG_OK) {
                    return st;
                }
            }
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
    CheckFocusOrder(rep);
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

/// 查判据结论。
Verdict FindVerdict(const Report& rep, const char* id) {
    for (const Criterion& c : rep.items) {
        if (std::strcmp(c.id, id) == 0) {
            return c.verdict;
        }
    }
    return Verdict::Unverified;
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
                                    "READING_ORDER", "CONTRAST_WCAG_AA"};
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

    /* 负例 3：子逆序注册 ⇒ SIBLING_ORDER_INDEPENDENCE 必须 FAIL（顺序与注册耦合） */
    Report probes;
    if (RunOrderProbes(&probes) != XG_OK) {
        std::fprintf(stderr, "[a11y][selftest] 顺序探针构造失败\n");
        return 2;
    }
    ++checks;
    if (FindVerdict(probes, "SIBLING_ORDER_INDEPENDENCE") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[a11y][selftest] 负例3（注册逆序）未被查出\n");
    }

    /* 负例 4：父后注册 ⇒ LATE_PARENT_REGISTRATION 必须 FAIL（兄弟顺序不可预测） */
    ++checks;
    if (FindVerdict(probes, "LATE_PARENT_REGISTRATION") != Verdict::Fail) {
        ++failures;
        std::fprintf(stderr, "[a11y][selftest] 负例4（父后注册）未被查出\n");
    }

    /* 负例 5：UNVERIFIED 不得被误判成 PASS（焦点序判据） */
    ++checks;
    if (FindVerdict(good, "FOCUS_EQ_TAB") != Verdict::Unverified) {
        ++failures;
        std::fprintf(stderr, "[a11y][selftest] 负例5（焦点序判据）未被登记为 UNVERIFIED\n");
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
