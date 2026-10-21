# ribbon —— Office 功能区（示例应用）

> 归属：**③ 示例应用**（26 篇 §0）。输入 = 命令绑定，输出 = 功能区界面 + 状态快照。

## 边界

| 项 | 归属 | 说明 |
|---|---|---|
| 功能区机制（标签页→分组→条目树、命令状态绑定、溢出折叠、宿主挂载） | ① 可选库 Component | `XgRibbon_*`（`src/Component/Ribbon`）——**用，不复制** |
| 控件（面板/状态栏）与布局 | ① 引擎本体 L6/L7 | `XgWidget` / `XgStatusBar` / `XgLayoutMgr_*` |
| **命令语义**（"保存""粘贴""加粗"是什么、默认可用态、状态数据源） | ③ **本示例私有** | `CommandRegistry.h` |
| 文件读写（黄金快照比对） | ③ 支撑层 | `examples/Support/FileIO` |

**本示例没有自绘任何控件**：功能区的绘制回调由 **Component** 安装到宿主面板，
本文件只提供 `XgPanel` 宿主。判据见 `tests/Unit/Examples/TestExampleBoundary.cpp`。

## 入口与产物

```sh
xgui_example_ribbon [--out=<path>] [--golden=<path>] [--record-golden=<path>]
```

* 黄金快照路径**编译期内置**（`XGUI_RIBBON_GOLDEN`）⇒ 无显示环境也能比对。
* `--record-golden` 是**显式重录**（录完须人工复核差异）。
* 产物：宽/窄两种宽度下的折叠布局、16 个条目的状态回读、命令触发计数、
  黄金比对结论（MATCH / DRIFT）、自检计数。

## 验收对应（26 篇 §5.1）

| 验收点 | 落点 | 实测 |
|---|---|---|
| ① 窄/宽两种宽度下的折叠布局黄金快照 | `ComputeFold(1200)` / `ComputeFold(200)` + `golden/ribbon.state` | 宽：可见 4 / 折叠 0（内容宽 540）；窄：可见 1 / 折叠 3（内容宽 120、折叠宽 420，折叠 id = font/paragraph/cells） |
| ② 命令状态变化 ⇒ 视觉与可用性断言 | 状态发布 + `XgRibbon_AskItemState` 回读 + 触发 | 禁用条目触发得 `XG_BUSY` 且**命令体未被调用**；启用后触发**命令体被调用 1 次**（命令 id `view.bold`、条目 id `item.bold` 核对一致）；勾选态回读一致 |

## 已知限制（如实记账）

* **微调框（spinbox）无对应条目种类**：Component 的条目种类只有
  `BUTTON / TOGGLE / SEPARATOR` ⇒ 26 篇 §5.1 提到的"微调框"在本示例中以按钮
  条目表达。**这是 Component 层的覆盖缺口，已上报。**
* **组件头与实现的口径不一致**：`XgRibbon_AskOverflowGroups` 的头注释说
  "buf 可空 ⇒ 只取数量"，实现却按"容量不足"返回 `XG_OVERFLOW`。本示例两种码
  都接受。**已上报。**
* **像素级黄金快照未产出**：公共面没有 widget→paint 桥 ⇒ 本示例的黄金快照是
  **状态 + 折叠布局**的文本快照（不是像素图）。**已上报。**
