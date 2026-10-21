# 性能与稳定性压测台（Performance & Stress Bench）

> **归属**：② 引擎配套工具（`tools/`）——26 篇 §0 的判据：
> **输入 = 引擎自身状态，输出 = 诊断/度量**。
> 它检验引擎，不是展示引擎；它不属于 `examples/`。
>
> **这是 13 篇那些"目标值"的唯一产生地**——目标值先写，实测值由本工具产生并入库为基线。
> ⇒ 本台**只报实测数字**，不引用、不臆造任何目标值。

## 对标

对标 Qt 的 QMLBench、各引擎的 perf 套件

## 输入

负载（数据规模、事件速率、布局形态）：命令行参数 `--rows= --flood= --depth= --duration=`

## 输出

内存曲线（RSS 起/末/峰/谷 + 斜率 KiB/min）· 队列指标（投递/派发/合并/丢弃/峰值）· 错误码正确性 · **判据级结论表**

## 压到的子系统

L0 内存/线程 · L2 几何 · L4 渲染 · L5 事件 · L6 布局 · L7 控件

## 场景与判据（三态：PASS / FAIL / UNVERIFIED）

| 判据 id | 场景 | 对应验收标准 |
|---|---|---|
| `VIRTUAL_LIST_100K` | 10 万行虚拟化列表（物化行数 / 可见窗口 / 回收 / RSS） | **10 万行虚拟化列表：滚动 FPS 与内存峰值** |
| `DOC_200MB` | 200 MB 文档 | **当前 UNVERIFIED**：引擎无文档模型（TextDocument 属示例层 textpad） |
| `BIG_TEXT_ALLOCATION` | 200 MiB 内存块的分配路径（替代指标） | 内存路径可测 |
| `EVENT_FLOOD` | 事件洪水 10 万条（速率 / 合并率 / 丢弃率 / 队列峰值 / 不崩溃） | **事件洪水 10 万/秒** |
| `LAYOUT_DEEP_TREE` | 深树（超 `XG_WIDGET_TREE_DEPTH_MAX` 必须被拒，不静默截断） | **布局对抗（深树）** |
| `LAYOUT_CYCLE` | 约束图成环必须报 `XG_LAYOUT_CYCLE` | **布局对抗（成环）+ 错误码正确性** |
| `LAYOUT_ZERO_SIZE` | 零宽容器不崩溃且错误码正确 | **布局对抗（零宽）** |
| `LONG_RUN_RSS_FLAT` | 长跑 RSS 曲线平坦（泄漏检测） | **16 小时长跑：RSS 曲线平坦** |

## 用法

```
xgui_stress_check [--out=<报告文件>] [--rows=N] [--flood=N] [--depth=N] [--duration=秒] [--selftest]
```

- `--duration=57600` 即 16 小时长跑（**专用机器**上跑，CI 用缩比值）。
- `--selftest`：检查器自检（**含负例**：200 MB 文档必须登记 UNVERIFIED /
  事件洪水必须带实测数字 / 长跑必须带 RSS 斜率）。
  ⚠ 自检**不**要求 `LONG_RUN_RSS_FLAT` 为 PASS——它判的是**引擎**（当前有泄漏），
  把引擎缺陷塞进自检会让自检永远红、反而掩盖缺陷；缺陷由巡检模式 rc=1 如实报出。

> **内存类指标的口径**：分配了不等于占住了——`malloc` 不触碰页面 ⇒ 页不驻留 ⇒ RSS 不涨。
> 本台分配 200 MiB 后**用 volatile 读回首尾字节**把这次触碰钉住
> （否则 -O3 会把"malloc → memset → free"的死写消掉 ⇒ Release 构建下曾报出假值"+0 KiB"，
> 而无优化构建报 +204804 KiB ⇒ **基准数字必须标构建类型**）。

## 引擎缺陷（本台实测查出的，见交付报告）

| 判据 | 实测结论 | 引擎根因 |
|---|---|---|
| `LONG_RUN_RSS_FLAT` | **FAIL**：RSS **线性**增长（≈12.9 MB/min ⇒ 16 小时约 12 GB） | `src/Widget/Style.cpp` 的 `XgI_StyleUnbindWidget` 只把 `StyleBinding` 标 `live=false` 并从 `bindingIndex` 擦除，**从不回收 `std::deque<StyleBinding> eng.bindings` 的条目** ⇒ 每个控件约 1.6 KiB 常驻 |

---

*设计见 `txt/XGUI/26_示例工程设计.md`；实现于 B2 批次（2026-10-21）。*
