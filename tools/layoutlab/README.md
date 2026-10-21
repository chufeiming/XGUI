# 约束图调试器（Constraint Graph Inspector）

> **归属**：② 引擎配套工具（`tools/`）——26 篇 §0 的判据：
> **输入 = 引擎自身状态，输出 = 诊断/度量**。
> 它检验引擎，不是展示引擎；它不属于 `examples/`。
>
> 08 篇的软硬约束、冲突检测、环检测**只有在这里才能被看见**。

## 对标

对标 Chrome DevTools 的 Flexbox/Grid 调试器

## 输入

约束图（ConstraintSet，可序列化）：本台的用例表以**文本可序列化**的形式描述约束
（`from/axis/fromEdge/to/toEdge/kind/delta/strength/breakable`），再装配进引擎。

## 输出

求解结果 + 冲突诊断 + 迭代轨迹代理（求解耗时 + 未满足数 + 转储）+ 未满足软约束数 + **判据级结论表**

## 压到的子系统

L0 诊断 · L2 几何 · L6 约束图求解

## 判据（三态：PASS / FAIL / UNVERIFIED）

| 判据 id | 判据 | 对应验收标准 |
|---|---|---|
| `LINEAR` | 线性约束链求解成功且几何可回读（子2 = 子1 末边 + 8px） | 求解结果 |
| `SOFT_CONFLICT` | 软约束与硬约束冲突 ⇒ 软约束被放弃且未满足数可读 | **未满足的软约束列表** |
| `CYCLE` | 约束图成环 ⇒ 报 `XG_LAYOUT_CYCLE` | **冲突诊断（环）** |
| `INFEASIBLE` | 硬约束互斥 ⇒ 报 `XG_LAYOUT_INFEASIBLE` | **冲突诊断（冲突）** |
| `CONSTRAINT_ROUNDTRIP` | 约束表往返：Add 的约束能被 Ask 原样读回 | 约束图增删查 |
| `SNAPSHOT_DETERMINISM` | 归一化后的约束图转储逐字节可复现 | **约束图快照进黄金回归** |
| `CYCLE_DIAGNOSTIC` | 成环时诊断文本必须指明环的存在与环上控件 | **冲突诊断文本进契约测试** |
| `ITERATION_TRACE` | 求解器暴露迭代轨迹 | **迭代轨迹**（当前 UNVERIFIED：公共面无逐步轨迹） |
| `SOLVE_TIME_DEPTH_1000/10000` | 深度约束链的求解时间（**实测值进基准集**） | **深度 1000 / 10000 的求解时间进基准** |

## 用法

```
xgui_layoutlab_check [--out=<报告文件>] [--snapshot=<快照文件>] [--selftest]
```

- 默认模式：巡检引擎并给出判据级结论（rc 0 = 全通过；**rc 1 = 有判据不满足（引擎缺陷）**；
  **rc 2 = 有判据无法评估**）。
- `--snapshot=<file>`：写出**归一化**的约束图快照（句柄换成 h0/h1/… ⇒ 逐字节可复现 ⇒ 可进黄金回归）。
- `--selftest`：检查器自检（**含负例**：期望状态不符 / 未满足数不符 / 迭代轨迹误判 PASS）。

## 引擎缺陷（本台实测查出的，见交付报告）

| 判据 | 实测结论 | 引擎根因 |
|---|---|---|
| `CYCLE_DIAGNOSTIC` | **FAIL**：`XG_LAYOUT_CYCLE` 的诊断转储**不含环路径**、也不指明成环 | `src/Layout/Layout.cpp` 的 `XgLayout_Dump` 只列容器/子项/约束 |
| `ITERATION_TRACE` | **UNVERIFIED** | 公共面只有累计统计，无逐步传播轨迹 |
| 求解耗时 | 深度 1000 → 18.1 ms；深度 10000 → 1620 ms（**约 90×，近 O(n²)**） | `solveAndPlace` 对每条约束线性扫描节点表 |

---

*设计见 `txt/XGUI/26_示例工程设计.md`；实现于 B2 批次（2026-10-21）。*
