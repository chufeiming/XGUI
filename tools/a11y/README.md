# 无障碍合规检查器（Accessibility Conformance Checker）

> **归属**：② 引擎配套工具（`tools/`）——26 篇 §0 的判据：
> **输入 = 引擎自身状态，输出 = 诊断/度量**。
> 它检验引擎，不是展示引擎；它不属于 `examples/`。
>
> **a11y 门禁（tools/a11y_gate.py）的活体执行体**——门禁查的是"接口齐不齐"，本工具查的是"实际有没有语义"。

## 对标

对标 Chrome 的 a11y 审计面板、axe-core

## 输入

控件树（活对象，非快照）：面板 + 标签 + 输入框 + 按钮 + 开关（`XgWidget_Create` 真实建树）

## 输出

角色/名称/状态/值覆盖率 + 树结构合法性报告 + 对比度检查 + **判据级结论表**

## 压到的子系统

L2 颜色 · L7 控件/a11y 树 · L8 平台桥接

## 判据（三态：PASS / FAIL / UNVERIFIED）

> **UNVERIFIED ≠ PASS**：公共冻结面缺该判据所需能力时如实登记"无法评估"，
> 不用"跑通了"冒充通过。

| 判据 id | 判据 | 26 篇 §3 / README 验收标准对应 |
|---|---|---|
| `ROLE_COVERAGE` | 每个可绘制控件都有 a11y 角色（缺失数 = 0） | README 验收标准 ① |
| `NAME_COVERAGE` | 每个可绘制控件都有可访问名（缺失数 = 0） | README 验收标准 ① |
| `STATE_COVERAGE` | 每个已注册控件暴露可访问状态 | README 验收标准 ①（状态） |
| `VALUE_COVERAGE` | 值语义控件暴露可访问值 | README 验收标准 ①（值） |
| `TREE_STRUCTURE` | 父链无断裂、无环、无重复 id | README 验收标准 ② |
| `TREE_PROJECTION` | a11y 树节点集合 == 已注册控件集合 | README 验收标准 ②（不多不少） |
| `READING_ORDER` | 朗读序 == 控件树前序的注册节点投影 | README 验收标准 ③的前提 |
| `SIBLING_ORDER_INDEPENDENCE` | 兄弟朗读序与注册顺序无关 | README 验收标准 ③ |
| `LATE_PARENT_REGISTRATION` | 父控件后注册时兄弟朗读序仍等于控件子顺序 | README 验收标准 ③ |
| `FOCUS_EQ_TAB` | 焦点顺序 == Tab 顺序 | README 验收标准 ③（**当前 UNVERIFIED**：无焦点环 API） |
| `CONTRAST_WCAG_AA` | 主题文字/背景组合达 WCAG 2.2 AA（≥ 4.5:1） | README 验收标准 ④ |
| `ENGINE_A11Y_STATS` | 引擎自报 missingSemantic / mappingMissing 恒为 0 | 09 篇 §7.5 |

## 用法

```
xgui_a11y_check [--out=<报告文件>] [--selftest]
```

- 默认模式：巡检引擎并给出判据级结论（rc 0 = 全通过；**rc 1 = 有判据不满足（引擎缺陷）**；
  **rc 2 = 有判据无法评估（引擎缺能力）**）。
- `--selftest`：检查器自检（**含负例**：缺名 / 低对比度 / 注册逆序 / 父后注册
  四处植入缺陷必须被判红 ⇒ 一个永远绿的检查器比没有检查器更危险）。

## 引擎缺陷（本台实测查出的，见交付报告）

| 判据 | 实测结论 | 引擎根因 |
|---|---|---|
| `SIBLING_ORDER_INDEPENDENCE` | **FAIL**：兄弟朗读序**跟随注册顺序**（注册逆序 ⇒ 朗读序逆序） | `src/Widget/A11y.cpp` 的 `linkNode` 按注册时刻追加子节点 |
| `LATE_PARENT_REGISTRATION` | **FAIL**：父后注册时兄弟顺序**不可预测** | `refreshTree()` 用 `std::unordered_map` 迭代补挂 |
| `FOCUS_EQ_TAB` | **UNVERIFIED** | 公共冻结面无焦点环 API |

---

*设计见 `txt/XGUI/26_示例工程设计.md`；实现于 B2 批次（2026-10-21）。*
