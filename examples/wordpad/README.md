# wordpad —— 文档编辑器（示例应用）

> 归属：**③ 示例应用**（26 篇 §0）。输入 = 富文本文档，输出 = 文档界面 + 导出结果。
> **不是**引擎自检工具（那在 `tools/`）。

## 边界（26 篇 §0.1 的三条硬性推论）

| 项 | 归属 | 说明 |
|---|---|---|
| 标签页/工具栏/编辑框/状态栏 | ① 引擎本体 L7 | `XgTabs` / `XgToolbar` / `XgEdit` / `XgStatusBar` / `XgWidget` |
| 布局 | ① 引擎本体 L6 | `XgLayoutMgr_Create` + `XgLayout_Arrange` + `XgLayout_Dump` |
| **查找替换机制** | ① 可选库 Component | `XgFindReplace_*`（`src/Component/FindReplace`）——**用，不复制** |
| **富文本模型**（段落序列 + 字符样式区间 run + 嵌入对象表）与 **RTF/HTML 导出** | ③ **本示例私有** | `RichDoc.h`（26 篇：导出为"最小自研"） |
| **底层编辑核心**（行存储/编辑日志/撤销栈/IME 组合） | ③ **本示例私有**，**与 textpad 共用** | `../textpad/TextDocument.h`（26 篇 §5.2 明写"与纯文本文档共用底层编辑核心"） |
| 文件读写（产物落盘） | ③ 支撑层 | `examples/Support/FileIO` |

**本示例没有自绘任何控件**：没有 `XgWidget_SetPaintHandler`、没有
`XgWidget_SetHooks`、没有 `XgItem_*`、没有 `XgPaintSink_Emit`。
可执行判据见 `tests/Unit/Examples/TestExampleBoundary.cpp`。

## 入口与产物

```sh
xgui_example_wordpad [--out=<path>]
```

* 离屏可跑：不需要 DISPLAY（平台层回退到离屏后端 `offscreen`）。
* 产物：`<path>` 是**文本快照**（模型规模 + 查找替换计数 + 分页结果 + 导出字节数
  + 面板计数 + 自检计数）。
* 退出码：0 = 全绿；1 = 有自检失败；2 = 参数错误；3 = 产物落盘失败。

## 验收对应（26 篇 §5.2）

| 验收点 | 落点 | 实测 |
|---|---|---|
| ① 富文本排版黄金快照（中西混排 + 混排对齐） | `RichDoc` 段落/run + 对齐枚举 + 导出文本 | 段落 **3**、run **3**、嵌入对象 **1**、纯文本 **54** 字符；三种对齐（左/居中/两端）都在 **HTML `text-align:`** 与 **RTF `\ql` / `\qc` / `\qj`** 里可断言；字符数按**字符**不按字节（"Hello 世界" = 8 字符 / 13 字节） |
| ② 查找替换契约 | Component `XgFindReplace_*` | 命中 **1**、替换 **1**（替换后文本回读一致） |
| ③ 分页布局性能进基准 | `RichDoc::Paginate` | 文档 **2** 页（每页 2 段）；**2000 段**文档分页 **50** 页，分页耗时 **≈0–23 µs** |

> **富文本模型**：`RichDoc` = 段落序列 + 字符样式区间（run）+ 嵌入对象表。
> run 契约：越界（start+len 超出段落）与重叠的 run 必须被拒且**不改变已有 run**；
> 挂载不存在的对象必须被拒。
> **共用底层编辑核心**：`wordpad` 直接 include `../textpad/TextDocument.h`
> ⇒ 行存储/编辑日志/撤销栈/IME 组合只有**一份实现**（不复制粘贴一份）。

## 已知限制（如实记账）

* **分页视图只算页数**：没有真实页面布局（页眉页脚/行内分页/页面宽度约束）。
* **图片插入只有对象表**：`AddObject` 记录"类型 + 路径 + 宽高"，**没有解码、
  没有渲染**；嵌入对象不进 RTF/HTML 正文。
* **导出是最小子集**：RTF 只支持段落对齐与基本字符样式；HTML 只支持段落与
  对齐；**不支持**表格、图片、编号、样式继承。
* **像素级黄金快照未产出**：公共面**没有 widget→paint 桥**
  （`XgWidgetCore_PaintTree` 在 `src/Widget/Internal/` 内）⇒ 拿不到像素。
  本示例改用**布局转储 + 导出文本**作为回归资产。
  ⇒ **这是引擎的契约缺口，已上报负责人**（见交付报告）。
* **不做什么（26 篇 明列）**：协作、修订、复杂表格。
