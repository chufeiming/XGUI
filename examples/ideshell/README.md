# ideshell —— IDE 外壳（示例应用）

> 归属：**③ 示例应用**（26 篇 §0）。输入 = 解决方案与诊断数据，输出 = IDE 界面 + 视图模型结果。
> **不是**引擎自检工具（那在 `tools/`）。

## 边界（26 篇 §0.1 的三条硬性推论）

| 项 | 归属 | 说明 |
|---|---|---|
| 树/标签页/分割窗格/表格/状态栏 | ① 引擎本体 L7 | `XgTree` / `XgTabs` / `XgSplitter` / `XgTable` / `XgStatusBar` / `XgWidget` |
| 布局 | ① 引擎本体 L6 | `XgLayoutMgr_Create` + `XgLayout_Arrange` + `XgLayout_Dump` |
| **命令面板机制**（打开/查询/模糊匹配结果/激活/宿主挂载） | ① 可选库 Component | `XgCommandPalette_*`（`src/Component/CommandPalette`）——**用，不复制** |
| **属性窗口机制**（分类/只读/动态值/过滤） | ① 可选库 Component | `XgPropertyGrid_*`（`src/Component/PropertyGrid`）——**用，不复制** |
| 拖放接收目标 | ① 引擎本体 L5 | `XgDropTarget_*` + `XgInteraction_SetDropTarget` |
| **解决方案模型**（项目树/文件表/脏标记/固定）与**错误列表**（可排序视图模型 + 过滤器） | ③ **本示例私有** | `SolutionModel.h` |
| 命令语义（"Build Project 0" 是什么） | ③ **本示例私有** | `SolutionModel.h` + `Main.cpp` |
| 文件读写（产物落盘） | ③ 支撑层 | `examples/Support/FileIO` |

**本示例没有自绘任何控件**：没有 `XgWidget_SetPaintHandler`、没有
`XgWidget_SetHooks`、没有 `XgItem_*`、没有 `XgPaintSink_Emit`。
可执行判据见 `tests/Unit/Examples/TestExampleBoundary.cpp`。

## 入口与产物

```sh
xgui_example_ideshell [--out=<path>]
```

* 离屏可跑：不需要 DISPLAY（平台层回退到离屏后端 `offscreen`）。
* 产物：`<path>` 是**文本快照**（解决方案规模 + 诊断过滤结果 + 命令面板匹配耗时
  + 面板布局转储 + 自检计数）。
* 退出码：0 = 全绿；1 = 有自检失败；2 = 参数错误；3 = 产物落盘失败。

## 验收对应（26 篇 §5.4）

| 验收点 | 落点 | 实测 |
|---|---|---|
| ① 各面板布局黄金快照（可分屏） | `XgLayout_Dump` + 面板计数 | **2** 个分割窗格、**3** 个标签页、错误表 **5** 列、根子节点 **4** 个；产物含布局转储（**字节级文本快照，非像素图**——公共面无 widget→paint 桥，见"已知限制"） |
| ② 树重命名 / 拖放契约 | `Solution::RenameFile` / `MoveFile` | 重命名 `src/main.cpp` ⇒ `src/entry.cpp`（目录保留）；拖放移动**成功 1** 次；**固定（pinned）文件移动被拒 1** 次且文件未变；脏文件 **1** 个、固定文件 **1** 个 |
| ③ 命令面板模糊匹配性能进基准 | `XgCommandPalette_SetQuery` → `XgCommandPalette_AskResult` | 查询 **10** 条结果，首项「**Build Project 0**」，匹配耗时 **≈32 µs**，激活 **1** 次（回读激活计数一致） |

> 26 篇 点名的两个"最有价值模式"都在本示例里：**命令面板**（模糊匹配 + 抢占焦点）
> 与**错误列表**（虚拟化 + 排序 + 筛选）。错误列表实测：诊断 **120** 条、
> 按严重级/文本筛选后 **56** 条、搜索命中 **24** 条；**排序是稳定的**
> （同分保持插入序 ⇒ 快照可回归）；严重级枚举**越小越严重**（Error=0）⇒ 降序时
> 最严重的排在前面。
> 属性窗口实测：属性 **3** 个、过滤后 **1** 个。

## 已知限制（如实记账）

* **不做什么（26 篇 明列）**：真正的编译/调试、语言服务、工具箱、多选、
  关闭确认对话框 —— 均未实现。
* **错误列表未做虚拟化**：Component 层只提供表格控件，**虚拟化视图模型是本示例
  自己实现的**（排序 + 筛选 + 搜索），不是引擎能力。
* **命令面板的模糊匹配由 Component 提供**，本示例只负责喂命令条目与读回结果；
  命令体本身**不执行真实构建**（只计数激活）。
* **像素级黄金快照未产出**：公共面没有 widget→paint 桥 ⇒ 本示例的"布局快照"是
  **布局转储 + 视图模型结果**的文本快照（不是像素图）。**已上报负责人。**
* **`XgPropertyGrid_AskFiltered` 返回码口径不一致**：头注释说"buf 可空 ⇒ 只取数量"，
  实现却按"容量不足"返回 `XG_OVERFLOW`。本示例两种码都接受。**已上报。**
