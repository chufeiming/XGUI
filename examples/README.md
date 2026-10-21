# examples/ —— 示例应用（③ 层）

> 归属：**③ 示例应用**（26 篇 §0、§2.3）。**判据：输入 = 用户数据，输出 = 业务结果。**
> 与 `tools/`（② 引擎配套工具：检验引擎自身）**不是一回事**。

## 六个示例一览

| 示例 | 对标 | 用户数据 | 业务结果 | 用到的 Component 机制 | 私有业务模型 |
|---|---|---|---|---|---|
| [`textpad/`](textpad/README.md) | 记事本 | 文本文件 | 编辑后的文本 | `FindReplace` | `TextDocument.h`（行存储/编辑日志/撤销栈/IME 组合） |
| [`ribbon/`](ribbon/README.md) | Office 功能区 | 命令绑定 | 功能区界面 | `Ribbon` | `CommandRegistry.h`（命令语义与状态数据源） |
| [`wordpad/`](wordpad/README.md) | Word | 文档文件 | 富文本文档 | `FindReplace` | `RichDoc.h`（段落/run/嵌入对象 + RTF/HTML 导出） |
| [`sheet/`](sheet/README.md) | Excel | 表格数据 | 公式计算结果 | —（公式引擎是业务语义） | `SheetModel.h`（词法/求值/依赖图/增量重算/循环检测） |
| [`ideshell/`](ideshell/README.md) | Visual Studio | 解决方案 | 可导航的工程 | `CommandPalette`、`PropertyGrid` | `SolutionModel.h`（解决方案 + 错误列表视图模型） |
| [`codeview/`](codeview/README.md) | VS 代码编辑器 | 源文件 | 带着色的代码视图 | `CodeEditor` | `CodeLexer.h`（最小 C 风格词法规则集） |

每个示例目录里都有一份 `README.md`，写明**边界表**（哪部分归属引擎、哪部分归
本示例私有）、**验收对应**（26 篇 §5.x 的验收点 → 实测数字）与**已知限制**。

## 三条硬性纪律

1. **示例只组装，不造控件**（26 篇 §0.1）：用到的控件**全部**来自核心 L7 控件库
   或 Component 层。示例里出现"自己实现一个树控件"⇒ 归属判错。
   **可执行判据**见 `tests/Unit/Examples/TestExampleBoundary.cpp`
   （禁调用清单：`XgPaintSink_Emit` / `XgPaintSink_Create` / `XgPaintCmd` /
   `XgWidget_SetPaintHandler` / `XgWidget_SetHooks` / `XgItem_*` /
   引擎内部私有头）。
2. **示例不链接进核心库**：`xgui_core` 是核心的唯一入口，示例只**消费**它；
   `examples/Support/` 是示例的依赖，不是内核的依赖。
3. **业务语义留在示例私有**：公式语言、命令语义、富文本模型、词法规则集都是
   **业务**，不进 Component、不进核心库（26 篇 §2.4 的分界）。

## 构建与运行

```sh
cmake -S . -B build -DXGUI_BUILD_EXAMPLES=ON
cmake --build build
ctest --test-dir build -R xgui_example --output-on-failure
```

每个示例一个可执行目标 `xgui_example_<name>`，并注册为 ctest 条目
`xgui_example_<name>`（离屏可跑，不需要 DISPLAY；平台层回退到 `offscreen` 后端）。

```sh
xgui_example_sheet --out=/tmp/sheet.txt   # 产物 = 文本快照（业务结果 + UI 事实 + 实测延迟）
```

退出码：`0` = 全绿；`1` = 有自检失败；`2` = 参数错误；`3` = 产物落盘失败。

## 目录

```
examples/
├── Support/        支撑层（FileIO / TextStore / Json / ImageIO）——不进核心库
├── textpad/  ribbon/  wordpad/  sheet/  ideshell/  codeview/
└── README.md       本文件（索引）
```

## 已知缺口（如实记账，勿当"已完成"）

* **像素级黄金快照未产出**：公共面**没有 widget→paint 桥**
  （`XgWidgetCore_PaintTree` / `XgWidgetCore_Arrange` 只在
  `src/Widget/Internal/WidgetCore.h` 内）⇒ 示例层拿不到像素。
  本批次改用**布局转储 + 业务结果**的文本快照作为回归资产。
  ⇒ **引擎契约缺口，已上报负责人。**
* **`ribbon` 的微调框（spinbox）无对应条目种类**：Component 的条目种类只有
  `BUTTON / TOGGLE / SEPARATOR` ⇒ 26 篇 §5.1 的"微调框"以按钮条目表达。
  ⇒ **Component 层覆盖缺口，已上报。**
* **Component 返回码口径不一致**：`XgRibbon_AskOverflowGroups` 与
  `XgPropertyGrid_AskFiltered` 在"buf 传空只取数量"时返回 `XG_OVERFLOW` 而非
  `XG_OK`（头注释与实现不一致）⇒ 示例两种码都接受。**已上报。**
