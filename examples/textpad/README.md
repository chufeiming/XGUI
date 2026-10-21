# textpad —— 最小文本编辑器（示例应用）

> 归属：**③ 示例应用**（26 篇 §0）。输入 = 用户文本文件，输出 = 编辑后的文本文件。
> **不是**引擎自检工具（那在 `tools/`）。

## 边界（26 篇 §0.1 的三条硬性推论）

| 项 | 归属 | 说明 |
|---|---|---|
| 控件（菜单/工具栏/编辑框/状态栏） | ① 引擎本体 L7 | `XgMenuWidget` / `XgToolbar` / `XgEdit` / `XgStatusBar` / `XgWidget` |
| 布局 | ① 引擎本体 L6 | `XgLayoutMgr_Create` + `XgLayout_Arrange` + `XgLayout_Dump` |
| 查找替换机制 | ① 可选库 Component | `XgFindReplace_*`（`src/Component/FindReplace`）——**用，不复制** |
| 文本模型（行存储/编辑日志/撤销栈/IME 组合） | ③ **本示例私有** | `TextDocument.h` |
| 文件读写/换行符规范化 | ③ 支撑层 | `examples/Support`（`FileIO` / `TextStore`）——**复用，不重造** |

**本示例没有自绘任何控件**：没有 `XgWidget_SetPaintHandler`、没有
`XgWidget_SetHooks`、没有 `XgItem_*`、没有 `XgPaintSink_Emit`。
可执行判据见 `tests/Unit/Examples/TestExampleBoundary.cpp`。

## 入口与产物

```sh
xgui_example_textpad [--out=<path>] [--file=<path>] [--no-perf]
```

* 离屏可跑：不需要 DISPLAY（平台层回退到离屏后端 `offscreen`）。
* 产物：`<path>` 是**文本快照**（业务结果 + UI 事实 + 实测延迟 + 自检计数）。
* 退出码：0 = 全绿；1 = 有自检失败；2 = 参数错误；3 = 产物落盘失败。

## 验收对应（26 篇 §3.3）

| 验收点 | 落点 | 实测 |
|---|---|---|
| ① 编辑操作序列（选区/撤销/重做/换行符规范化） | `RunScenario()` 逐步自检 | 换行符规范化后 4 行 / 37 字节；撤销重做后文本逐字一致 |
| ② IME 组合串 | 预编辑 → 增量更新 → 候选上屏 → 提交 | 组合轨迹 `ni->nihao->你好` |
| ③ 10 MB 文档的滚动/搜索延迟 | `RunPerf()` | 装载 / 全文搜索 / 行定位（模型层滚动口径）实测值见产物 |

## 已知限制（如实记账）

* **编辑是 O(全文) 重建**：本模型的行表在每次编辑后整体重建 ⇒ 大文档下逐字
  输入会退化。真实编辑器应改 rope / piece table。**本示例如实记账，未假装解决。**
* **像素级黄金快照未产出**：公共面**没有 widget→paint 桥**（`XgWidgetCore_PaintTree`
  在 `src/Widget/Internal/` 内，公共面无入口）⇒ 示例层拿不到像素。
  本示例改用**布局转储 + 业务结果**的文本快照作为回归资产。
  ⇒ **这是引擎的契约缺口，已上报负责人**（见交付报告）。
