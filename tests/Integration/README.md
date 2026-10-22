# tests/Integration —— L4 跨层集成测试层

> 本文件是**已知覆盖缺口台账**。它记录"这一层**没有**测到的东西"，
> 以及每个缺口**归属哪一批**。**缺口照实登记，不许用"看起来覆盖了"的假用例顶替。**

## 1. 这一层是什么

集成测试**只走公共面**（`include/XGUI/` 下的公共头）：它的价值恰恰在于"从外部看引擎的
行为"，而不是把层内实现换个地方再测一遍。故本目录的所有夹具与探针都只依赖公共头的 API
（见 `IntegrationHarness.h` 的文件头）。

覆盖的链路（L4 跨层链路）：

| 链路 | 文件 | 跨的层 |
|---|---|---|
| ① 输入 → 派发 → 控件响应 | `TestInputDispatch.cpp` | L5 Input → L7 Widget |
| ② 控件树 → 布局 → 绘制 → 像素 | `TestLayoutRender.cpp` | L7 Widget → L6 Layout → L4 Render |
| ③ 文本 → 双向分析 → 断行 → 行盒 | `TestTextPipeline.cpp` | L3 Text 内部三段 |
| ④ 主题 → 样式编译 → 重绘 | `TestThemeStyle.cpp` | L7 Theme/Style → L4 Render |
| ⑤ DPI 取整策略 + 绘制期缩放口径 | `TestDpiLayout.cpp` | L1 HiDpi → L4 Render |
| ⑥ 销毁与句柄失效 | `TestDestroyHandle.cpp` | L7 Widget 生命周期 |

## 2. 已知覆盖缺口（照实登记）

### G-01｜文本管线只覆盖 3/4 段（归属：下一批次）

- **现状**：本层实调了 `XgText_Validate`（编码校验）、`XgBidi_Analyze`（双向分析）、
  `XgLineBreak_Split` / `XgLineBreak_AskBreakStrength`（断行）三段。
- **未实调**（公共 API 存在，但本层一条都没调）：
  `XgTextLayout_*`（7 个）、`XgShaping_Shape`、`XgFontDb_*`（5 个）、
  `XgGlyph_Rasterize` / `XgGlyphCache_*`（6 个）、`XgTextAtlas_*`（6 个）。
- **为什么现在不补**：字形级链路需要真实字体；本构建无字体时 `XgFontDb_Match` 返回
  `XG_TEXT_NO_FONT`（MILD）⇒ 补了也只能测"能力缺失"，价值低于噪声。
  **归属批次**：下一批次（文本层 L3 的字形级链路）。

### G-02｜「控件变化 → 布局 → 渲染 → 像素」里的「控件变化」从未发生（归属：下一批次）

- **现状**：`TestLayoutRender.cpp` 的 `ContentChangeInvalidatesTheLayout` 直接调
  `XgLayout_Invalidate(layout, childA)` —— **不经控件层**。
- **为什么**：公共面没有"改控件内容 → 触发子树失效"的入口（`XgLabel_SetText` 会调
  `XgWidget_QueueRelayout`，但那条路径**不经过布局层**：布局层与控件层之间没有
  相互调用，见 G-03）⇒ 公共面无法构造"控件变化 ⇒ 布局重算"这条链。
- **归属批次**：下一批次（与 G-03 同批——G-03 不修好，G-02 补了也是假覆盖）。

### G-03｜布局层 → 控件层的几何回写缺失 ⇒「样式 → 绘制」在公共面产不出命令（归属：引擎批次，本层只登记）

- **实测**：布局层算出的矩形只能从 `XgLayout_AskGeometry` 读到；**控件层的
  `XgWidget_AskBounds` 恒为 0×0**（即使已经 `XgLayout_Arrange` + `XgLayout_Solve`）。
- **根因**：控件层的 bounds **只由内部口 `XgWidgetCore_Arrange` 写入**
  （`src/Widget/Widget.cpp:1263`）；`src/Layout/` 下**没有任何对控件层的调用**
  ⇒ 布局层与控件层之间**没有几何桥**。
- **后果**：所有 kind 默认绘制器的第一道门都是"bounds 宽高非零"
  （例：`src/Widget/Controls/Basic/Panel.cpp:566-569`）⇒ 公共面下**恒走"未完成布局"
  分支** ⇒ 默认绘制器**一条命令都不产出** ⇒ "样式表 ⇒ 绘制命令"这条腿在公共面
  **不可测**。
- **本层的处置**：`TestThemeStyle.cpp` 的
  `StyleDrivenPanelPaintIsBlockedByMissingGeometryWriteBack` 把这条断链**钉成可执行的
  断言**（布局几何非零 ⇔ 控件 bounds 为 0×0 ⇔ 命令数精确为 0），并把"样式侧是对的"
  那一半单独精确断言（编译产物确实带着 `background-color`）。
  **引擎补上几何桥之后，这条用例会红** —— 那正是它该红的时刻（届时应升级为
  "命令流里出现填充矩形、颜色 == 样式表背景色"的正向断言）。
- **归属批次**：引擎批次（不在测试层可修范围内）。

### G-04｜主题「模式」到不了编译产物（**已由引擎闭合**，2026-10-23，缺口 D-20）

- **原状**：`@background`（内置调色板变量）在编译期能展开，但展开成的是**亮色调色板**
  的值；`XgTheme_SetMode(theme, DARK)` 之后编译产物**逐分量不变**。
  根因：`XgTheme_SetMode` 把过渡进度置 0（`src/Widget/Theme.cpp:562`），而公共面
  **没有推进过渡的口** ⇒ 生效色**滞后一个模式**。
- **闭合方式**（引擎侧，零公共面改动）：`SetMode` 的过渡进度改为 **1.0** ⇒ 无可推进
  的过渡时**模式立即生效**；另修「装表期用旧主题编译」的时间窗（先切 `activeTheme`
  再装表）、补建变量依赖边、失效候选取**层位**优先级。
  ⇒ **负责人独立实测**（公共面探针 `build/logs/probe_d20b.cpp`）：应用层表与主题层表
  **两种路径**下，切 DARK 后编译产物的背景色都从 `1.0` 变成 `0.118` ⇒ **链路通**。
- **本层的处置**：`TestThemeStyle.cpp` 的用例已从"断链登记"**升级**为正向断言
  （`ThemeModeReachesTheCompiledProductAndPalette`，用例名里那句 "Yet" 也去掉了——
  **名字留着就是假陈述**）。
- **顺带修掉一处恒真断言**：原用例"切模式前后逐项比较"那段比较的是**同一块借用
  内存**（`XgStyleTable.entries` 是绑定内的定长数组，重编译后视图自动指向新值）
  ⇒ 恒真 ⇒ 现改为**先拷值快照再比较**。
- **附带发现（同一根因链）**：**先 `SetVariable` 后 `SetStyleSheet`** 时，变量值
  **进不了**编译产物（声明在"主题未激活"时被丢弃，规则级依赖边随之消失）；
  **先 `SetStyleSheet` 后 `SetVariable`** 才通 ⇒ 公共面的正确用法有顺序依赖
  （已由引擎修法一并覆盖：装表时按 `StyleRule::varRefs` 补建依赖边）。

### G-05｜DPI → 布局：公共面无接口（归属：引擎批次；占位用例已删除）

- **实测**：`XgHiDpi_AskScaleFactor` / `AskTransform` / `MapToPhysical` / `MapToLogical`
  都需要"窗口 + **已绑定的设备变换**"，而**引擎里没有任何路径绑定设备变换**
  （全仓只有 `tests/Unit/Platform/TestPlatform.cpp` 调内部口 `XgI_HiDpiBind`）。
  `XgDisplay_AskScaleFactor` 需要 `XgDisplay` 句柄，而公共面**给不出显示器句柄**
  （`XgPlatform_AskDisplay` 只给描述快照；句柄在内部口 `XgI_PlatformDisplayHandle`，
  `src/Platform/Platform.cpp:150` 自注"公共面无此 API：契约缺口"）。
  布局层也没有任何 scale/DPI 入参。
- **本层的处置**：占位用例 `LayoutRecomputeAfterScaleChangeKeepsLogicalGeometry`
  **已删除**（它只比较两次 `XgHiDpi_RoundScale` 的局部返回值，布局层从未收到任何
  DPI 输入 ⇒ 恒真）。
- **归属批次**：引擎批次（与 G-03 同批：几何桥与缩放入口是一件事的两面）。

### G-06｜「带 scale 绘制」入口：**已由引擎补齐**（提交 `11823d5`，2026-10-23）

- **现状**：公共面已有 `XgWidget_PaintTreeEx` + `XgPaintTreeOpts`
  （`include/XGUI/Widget/Widget.h`）：`opts->scale` / `opts->deviceScale` 可下发到
  绘制上下文；契约是 `scale <= 0` 视为 1.0、`deviceScale <= 0` 跟随 `scale`、
  `opts->structSize != sizeof(XgPaintTreeOpts)` ⇒ `XG_BAD_PARAM`（版本守卫）。
- **本层的处置**：`TestDpiLayout.cpp` 的
  `PaintPipelineAppliesTheRequestedScaleThroughThePublicEntry` 已从"锁 1.0 常量"
  升级为**带 scale 的正向断言**：请求 2.0 ⇒ 上下文里就是 2.0；`scale <= 0` ⇒ 1.0；
  显式给的 `deviceScale` 不被覆盖；版本守卫拒绝且回调未被调用。
- **相邻缺口仍未闭合**：G-05（DPI → 布局仍无公共接口）—— 缩放能进绘制了，但
  公共面仍拿不到可用的 DPI 查询入口。

### G-07｜CSS `background` 简写 ≠ 默认绘制器读的 `background-color`（**已由引擎闭合**，2026-10-23，缺口 D-22）

- **原状**：CSS 的 `background` 落到 `XG_STYLE_PROP_BACKGROUND`(=2)，而默认绘制器读的是
  `XG_STYLE_PROP_BACKGROUND_COLOR`(=3)（`src/Widget/Controls/Basic/Panel.cpp:144`）
  ⇒ **两个不同的属性 id** ⇒ 写 `background:` 时默认值到不了画刷；写
  `background-color:` 才到。
- **闭合方式**（引擎侧，零公共面改动、零 ABI）：`background` 改为 `background-color`
  的**简写展开**——两条声明**都**写 id2 与 id3 两个槽，值与级联元数据完全相同
  ⇒ 两个槽**恒等**、**不可能**分叉成两个不同的属性 ⇒ 绘制器读 id3 一定拿得到简写的值。
- **对本层断言的影响**：编译产物的**条目数**从 2 变 3（多出来的是**别名槽**，不是
  新属性）⇒ 本文件的"精确属性集"断言同步更新（仍是**精确**断言，不是 "> 0"）。
  并且 D-22 的登记断言（"BACKGROUND_COLOR **查不到**"）已**翻正**为
  "BACKGROUND_COLOR **查得到**且与 BACKGROUND **同值**"。

### G-08｜两处 `>= N` 的弱断言（**已由负责人结清**，2026-10-23）

- 原状：`TestDestroyHandle.cpp` 的 `RequestDestroyDetachesTheNodeImmediately` 里
  `CHECK(childrenBefore >= 2)` / `CHECK(focusBefore >= 2)` 是**下界**断言。
- **为什么不硬写"焦点链长度"常量**：焦点链的成员集由**可获焦策略**决定
  （非绘制项、未禁用、无装饰标记；见 `src/Widget/Widget.cpp` 的 `coreFocusable`）
  ⇒ 把长度写死会因**无关的策略变更**误报成"销毁逻辑坏了"。
- **结清方式**（负责人裁定，缺口 D-23）：① 子项数改**精确值** `childrenBefore == 2`
  （harness 的 `FlatTree` 定义就是两个直接子项 ⇒ **不是**猜出来的常量）；
  ② 焦点链改断**成员事实**：`childB` 必须在链里（新增 `focusChainContains` 辅助）
  ⇒ 比下界**更强**（下界对"childB 不可获焦"照样通过），且**不脆**。
- 断言总数**不减**（2 条 → 2 条）。

## 3. 公共面实调覆盖率（统计口径与读数）

**统计口径**（可复算，见本文件末尾的命令）：

- **分母（公共面导出函数总数）**：`include/XGUI/**/*.h` 中**顶层函数声明**（以
  `Xg` 开头的标识符 + `(`）的**去重**计数 = **727**。
  口径说明：只数**函数**（不含类型、枚举、宏、变量）；按符号去重；
  不区分"该函数是否被引擎自己调用"。
- **分子（集成层实调的公共 API 数）**：`tests/Integration/**`（6 个 .cpp + 夹具头）
  中**静态引用**的、且落在上面那个公共面符号集合里的 `Xg*` 符号 = **70**。
  口径说明：按**源码里出现过**计数（含只出现在"能力缺失"分支里、CI 上不会执行到的
  那些，例如 `XgHiDpi_AskScaleFactor` / `XgHiDpi_MapToPhysical` / `XgHiDpi_MapToLogical`）。
- **覆盖率 = 70 / 727 ≈ 9.6%**（按符号个数，不是按代码行，也不是按分支覆盖）。

**读数**：本层只碰了公共面 727 个导出函数里的 70 个（≈9.6%）。**这 9.6% 里还有
一部分是"恒真断言"**（本批次已逐条清掉，见交付报告）；本批次之后，剩余断言均为
**可证伪**断言（每条都有负例证明）。

复算命令（WSL）：

```sh
TREE=<仓库根>/build/wIx/tree          # 隔离树
grep -rhoE '^[A-Za-z_][A-Za-z0-9_ *]*\b(Xg[A-Za-z0-9_]+)\(' "$TREE/include/XGUI/" \
  | grep -oE 'Xg[A-Za-z0-9_]+\(' | tr -d '(' | sort -u | wc -l      # → 727
grep -rhoE '\bXg[A-Za-z0-9_]+\(' "$TREE/tests/Integration/" \
  | tr -d '(' | sort -u \
  | comm -12 - <(grep -rhoE '^[A-Za-z_][A-Za-z0-9_ *]*\b(Xg[A-Za-z0-9_]+)\(' \
                   "$TREE/include/XGUI/" | grep -oE 'Xg[A-Za-z0-9_]+\(' | tr -d '(' | sort -u) \
  | wc -l                                                          # → 70
```

## 4. 已知"测了但不是真的覆盖"的清账

本批次（判据修复）逐条清掉的假覆盖，以及替代它的真断言：

| 原假覆盖 | 处置 | 现在的真断言 |
|---|---|---|
| `probe.scale > 0` + `scale ≈ deviceScale` | 改 | 普通入口 `scale == 1.0f`；带缩放入口"**请求什么就下发什么**"（正向链路，见 G-06） |
| `RoundScale` 之后只断 `out > 0` | 改 | `out == 1.5f`（精确值） |
| 绘制后只断 `stream.count >= 1` | 改 | `stream.count == 1`（逐条钉死） |
| 主题切换前后只断命令数相等（探针自产 ⇒ 恒真） | 改 | 变量改值 ⇒ **编译产物内容**变化（逐分量）+ 命令数精确值 + 探针调用次数精确值 |
| 像素只断 `!= 0` | 改 | 精确 RGBA `0xFF000000` + **alpha 单独**校验 |
| 交互态只断"某一位被置上" | 改 | **精确位集**（`0x40` / `0x48`） |
| 事件序号只断 `> 0` | 改 | 处理器收到的序号 **== 构造时分配的序号** + 序号严格递增 |
| 变量回落只断"两个回落值相等" | 改 | 与**公共头登记**的内置色 `#3584e4`（`include/XGUI/Widget/Theme.h:21-22`）逐分量比对 |
| 「切模式 ⇒ 编译产物」前后**逐项比较两个借用视图**（同一块内存 ⇒ 恒真） | 改 | **先拷值快照**再比较 + 正向断言"切 DARK ⇒ 背景色逐分量变"（G-04 已闭合） |
| 行盒 `baseline == ascent`（本层恒 0 ⇒ 恒真） | 改 | 断行层**不产出**纵向量 ⇒ 四个纵向量**精确为 0** + 横向度量非零 |
| 「DPI 变化 → 布局」占位用例 | **删** | 无（公共面不可构造，见 G-05） |

## 5. 验收方式与读数（可复现）

**验收环境**：隔离树（放在主仓 `build/` 之下，**不碰主仓工作树**；主仓同时有他人在途
改动，不能在主树上构建）。

```sh
git archive HEAD | tar -x -C build/wIx/tree                       # 干净 HEAD 树
git diff -- tests/Integration > build/wIx/p.patch                  # 只取本层改动
cd build/wIx/tree && patch -p1 --forward --batch < ../p.patch      # 必须 patch -p1
cmake -S . -B build/dev -G Ninja -DCMAKE_BUILD_TYPE=Debug -DXGUI_BUILD_TESTS=ON
cmake --build build/dev -j 8
./tests/xgui_integration_tests                                    # 直跑
ctest -R xgui_integration --output-on-failure
```

> ⚠ **必须用 `patch -p1`**：隔离树在主仓 `build/` 之下，`git apply` 会向上找到父仓、
> 对主仓文件判定"已应用" ⇒ **静默跳过、退出码仍 0** ⇒ 补丁根本没进被测树。

> ⚠ **建树与复原都必须按"固定提交"，不能用 `HEAD`**：主仓 HEAD 会被他人推进。
> 本次实测踩中过：负例跑到一半时 HEAD 前进了两个提交，其中一个给
> `src/Widget/Style.cpp` 加了 23 行 ⇒ 若复原按 `HEAD` 取源，**树内文件内容会变**
> ⇒ 二进制 sha 漂移，而读数仍完全一致（40 / 0 / 1241）⇒ 看上去像"复原失败"，
> 实际是**复原的源换了版本**。正确做法：`git archive <固定提交>` 建树；**复原也从
> 同一份 `git archive` 导出的树里取**（取件一律走 archive，不用 `git show` 取件）。

**读数**：`suites passed : 40` / `suites failed : 0` / `assertions : 1259` / 退出码 0；
`ctest -R xgui_integration` 1/1 Passed。（补丁前基线：39 用例 / 955 断言 / 0 失败；
D-22/D-20 落地后条目集 2⇒3（别名槽）、G-04 升级为正向断言 ⇒ 断言数 1252 ⇒ **1259**，
**不减**。）

**判据可证伪性**：本批每一条改写后的断言都有**负例证明**——在隔离树内临时改引擎行为
（绘制上下文缩放写死值、取整档位、变量改写是否触发重编译、默认绘制器的 bounds 门、
默认实色 alpha、交互态位集、事件序号、样式声明丢弃、内置 accent、断行层纵向量、
主题过渡、按钮默认绘制器），对应断言**必须变红**；复原后源码**逐字节**回到 HEAD、
读数回到 40 / 0 / 1259。

> ⚠ **二进制 sha256 只能当"同一构建目录内的相对指纹"，不能当"源码身份"证书**：
> 实测同一份源码在两个不同构建目录下产出的二进制**各段大小完全相同**
> （text 1764106 / data 8720 / bss 12473）但 sha256 不同（build-id 里嵌了构建路径）
> ⇒ 复原正确性的判据是**源码逐字节比对 + 读数一致**，sha 只作辅助指纹。
