# XGUI 模糊测试层（tests/Fuzz）

> 规范依据：`txt/XGUI/16_测试规范.md` §3（测试六层）与 §4（模糊测试的靶子）；
> 安全口径：`txt/XGUI/12_安全模型与可信边界.md` §2.2/§2.3（限额必须在分配前检查）、
> §3（拒绝而非截断、失败可定位）。

本层是 **XGUI 的第六层测试**。**五个老靶子只依赖公共头**（`include/XGUI/**`）；
**两个解析器靶子（字体 / PNG）是白盒**——它们直引**层内私有头**
（`src/Text/Internal/FontEngine.h`、`src/Draw/Internal/PngCodec.h`），
因为这两个解析器**在公共面上没有字节级装载入口**（详见 §6）。

---

## 1. 目录结构

```
tests/Fuzz/
├── CMakeLists.txt          # 自包含目标定义（负责人只需折进一行）
├── Common/
│   ├── FuzzCommon.h/.cpp   # 确定性 PRNG · 语料装载 · 变异器 · "已应用"自检
│   ├── FuzzContext.cpp     # 共享引擎夹具（控件 / 字体库 / 排版器 / 事件靶子）
│   └── FuzzCorpus.h/.cpp   # 对抗语料现造器（TTF / PNG 逐字节拼装 + hex 编解码）
├── Targets/
│   ├── FuzzTarget.h        # 靶子统一入口（观测 → 判定 两段式）
│   ├── FuzzStyle.cpp       # 样式表解析器
│   ├── FuzzImage.cpp       # 图像解码器（公共面 BMP 路径）
│   ├── FuzzText.cpp        # 文本整形器
│   ├── FuzzLayout.cpp      # 布局求解器
│   ├── FuzzEvent.cpp       # 事件序列
│   ├── FuzzFont.cpp        # TrueType 解析器（白盒：层内 FontEngine.h）
│   └── FuzzPng.cpp         # PNG 解码器（白盒：层内 PngCodec.h）
├── Driver/
│   └── FuzzMain.cpp        # 确定性驱动器（两种模式 + --target= 过滤 + 语料落盘）
└── Seeds/
    ├── style/*.qss         # 文本种子
    ├── image/*.hex         # 二进制种子（**hex 文本**：本机无 git-lfs）
    ├── font/*.hex          # 字体对抗语料（**由代码现造**落盘）
    ├── png/*.hex           # PNG 对抗语料（**由代码现造**落盘）
    ├── text/*.txt
    ├── layout/*.txt
    └── event/*.txt
```

---

## 2. 两条交付路径

| 路径 | 构型 | 产物 | 状态 |
|---|---|---|---|
| **主路径（确定性驱动）** | `cmake -DCMAKE_BUILD_TYPE=Debug`（可加 `-DXGUI_SANITIZE=address`） | `xgui_fuzz`，注册 ctest 条目 `xgui_fuzz` / `xgui_fuzz_selfcheck` / `xgui_fuzz_font` / `xgui_fuzz_font_selfcheck` / `xgui_fuzz_png` / `xgui_fuzz_png_selfcheck` | ✅ 已实跑 |
| **兼容路径（libFuzzer）** | `-DXGUI_SANITIZE=fuzz`（或 `-DXGUI_FUZZ_LIBFUZZER=ON`） | 每靶子一个 `xgui_fuzz_<target>`，入口 `LLVMFuzzerTestOneInput` | ⚠ **只交付代码：本机无 clang，未经实跑验证** |

兼容路径的实现方式：每个靶子文件里用 `#if defined(XGUI_FUZZ_LIBFUZZER)` 包住
`LLVMFuzzerTestOneInput`；**每个靶子单独一个可执行文件**（libFuzzer 只允许一个
入口函数，混在一起会撞符号）。

---

## 3. 判据的形状：**观测 → 判定**两段式

每个靶子把引擎的输出读成一组**可观测量**（状态码 / 出参 / 资源用量 / 轨迹计数），
再交给一个**纯判定函数**检查不变量。两段拆开的唯一理由是：

> 只有这样判据才能被证伪 —— 负例可以拿一份**伪造的观测**直接喂给判定函数，
> 证明它**会红**。若判定与观测焊在一起，"断言会不会咬"就只能靠"等引擎真的出 bug"
> 来回答 ⇒ 那是不可证伪的。

每个靶子因此有**三份证据**：

1. **合成对照**（`negativeControl`）：伪造违规观测 ⇒ 判定必须报红；合法观测 ⇒ 判定必须不报红。
2. **引擎级正负例**（`selfCheck`）：在**真实引擎**上造一对同形样本 ——
   一个**必须被拒**、一个**必须被接受** ⇒ 证明判据在真引擎上会咬，且不是"一律报错"。
3. **变异自证**（`proveMutations`）：每种变异的"已应用"模式必须**变异后命中、变异前不命中**，
   且**改错了地方**的样本（删错位置 / 重复错内容）必须**判 false** ⇒ 证明判据咬的是
   **位置与内容**，不是"长度差"。

⚠ **语料模式也做双向变异自证**：每轮变异除"变异后必须命中"外，还对**未变异**的同一份
字节再判一次 ⇒ 必须是 false（命中即**量具坏了**，不是被测行为坏了 ⇒ 必须响亮地红）。

⚠ **"输入变了"与"语义变了"是两件事**：报告里的 `input=` 数的是**输入字节**的变化，
`semantic=` 数的是**引擎观测量**的变化（靶子的语义指纹里**不含**任何输入派生的量）
⇒ 否则 `semantic` 会退化成"变异次数"，证明不了引擎行为变过。
**样本没进引擎（解码失败）⇒ 不参与语义比较**（另有 `decodeFail` 计数）。

---

## 4. 七个靶子：种子 · 变异 · 不变量

### 4.1 样式表解析器（`Targets/FuzzStyle.cpp`）

- **种子**：`Seeds/style/*.qss` —— 合法 QSS（3 个：基础规则集 / 多规则多单位 / 最小集）。
- **变异**：字节级（比特翻转 / 改字节 / 插入 / 删除 / 片段重复）+ **十进制数字 +1**
  （把 `#ff0000` 改成 `#ff0001`、`12px` 改成 `13px` ⇒ 结构不变但**语义变了**）。
- **不变量**：
  - S1 状态码必须在公共面登记过；
  - S2 解析成功 ⇒ 必有非空样式表句柄；
  - S3 解析成功 ⇒ Arena 用量必须增长（不许"空壳成功"）；
  - S4 解析失败 ⇒ 句柄必须为空（**拒绝而非截断**）；
  - S5 解析失败 ⇒ Arena 用量**零增长**（**拒绝发生在分配之前** ⇒"不超限"的可观测形式）；
  - S6 编译产物条目数 ≤ **真正能进属性表的属性数**（`XG_STYLE_PROP_COUNT - 1` = 19；
    `XG_STYLE_PROP_NONE` 是零值哨兵、不是属性 ⇒ 与 `XgStyleTable_Get` 的容量闸门同口径），
    且 prop **严格升序**（无重复属性）。
- **深度限额（不成环 / 深度受限）**：选择器段数 > 64 必须被 `XG_RANGE` 拒绝
  （实测边界：64 段接受、65 段拒绝）。
- **断言方式**：纯判定函数 `styleCheck(观测)`；`selfCheck` 跑 64/65 段与非法语法三对。

### 4.2 图像解码器（`Targets/FuzzImage.cpp`）

- **种子**：`Seeds/image/*.hex` —— **真实 BMP**（2×2 24 位 / 8×8 24 位 / 4×4 32 位）
  + PNG 魔数（走格式探测路径）。**用 hex 文本存二进制**：本机无 git-lfs，
  二进制文件入库会失败。
- **变异**：字节级 + **靶子专属的"载荷区比特翻转"**（只动 BMP 头 54 字节之后的像素区
  ⇒ 头部仍合法 ⇒ 解码**仍然成功** ⇒ 尺寸/stride/像素内容的不变量被真正走到）。
- **不变量**：I1 状态码已登记；I2 成功 ⇒ 有图像对象；I3 成功 ⇒ 宽高在限额内；
  I4 成功 ⇒ `stride ≥ width×4`；I5 成功 ⇒ Arena 用量增长；
  I6 **限额拒绝 ⇒ Arena 零增长**（分配前拒绝）；I7 成功 ⇒ 像素**恒为预乘 alpha**
  （alpha=0 ⇒ RGB 必为 0；**alpha=255 ⇒ RGB 与源像素逐字节一致**——这一半必须拿
  **源像素**对照，只看解码结果判不出"RGB 被抹成了黑"⇒ 本靶子**保留源像素缓冲**）。
- **⚠ 覆盖口径**：引擎**只内建 BMP 解码器**（PNG 需 DEFLATE、JPEG 需霍夫曼+IDCT，
  二者属插件职责，见 `src/Draw/Image.cpp`）⇒ 本靶子覆盖 ① BMP 解码全路径、
  ② 格式探测路径（PNG/JPEG 魔数 ⇒ 干净地报 `XG_DRAW_IMAGE_DECODE`，不分配）。
  **PNG/JPEG 的真实解码路径本仓无法覆盖**（没有解码器实现可测）。

### 4.3 文本整形器（`Targets/FuzzText.cpp`）

- **种子**：`Seeds/text/*.txt` —— ASCII / 中英混排 + 组合记号 + 表情符号 / 标点。
- **变异**：字节级 + 十进制数字 +1（ASCII 文本里数字多 ⇒ 大量样本仍是合法 UTF-8）。
- **不变量**：
  - T1 状态码已登记；T2 合法 ⇒ 错误偏移为 -1；T3 非法 ⇒ 偏移落在 `[0, length)`；
  - T4 **偏移必须是"首个非法字节"**：本靶子带一份**独立的参照 UTF-8 校验器**
    （不依赖引擎实现）⇒ 引擎报的偏移必须与参照器算出的首个非法位置**逐字节相等**
    （这是"失败可定位"的最强形式）；
  - T5 引擎判合法 ⇒ 参照器也判合法（两侧不得有分歧）；
  - T6 排版成功 ⇒ 行数 ≥ 1、字形/run 计数 ≥ 0；
  - T7 排版成功 ⇒ **行盒 `logicalBegin` 严格递增**且覆盖输入区间；
  - T8 排版成功 ⇒ 归一化后字节数 ≤ 输入字节数。
- **⚠ 环境口径**：本机容器**无系统字体** ⇒ 排版只有**内建字体**可用 ⇒
  非拉丁字符（如 CJK）会得到 `XG_TEXT_NO_FONT`（回退链耗尽）⇒ 这是**合法判定，
  不是缺陷**；行盒类不变量只在排版成功时生效。

### 4.4 布局求解器（`Targets/FuzzLayout.cpp`）

- **种子**：`Seeds/layout/*.txt` —— **定长十进制记录**：
  首行 `<节点数> <边数>`，其后每行一条边
  `<from> <to> <axis> <fromEdge> <toEdge> <kind> <deltaQ> <strengthQ> <flags>`
  （`deltaQ`/`strengthQ` 是定点整数 ×1000）。三个种子：链式树 / 成环图 / 硬软混合。
- **变异**：字节级 + **十进制数字 +1**（数字变了但**文本结构仍可解析**
  ⇒ 绝大多数样本仍能进求解器 ⇒ 求解器被真正走到，而不是每次都停在"解析失败"）。
- **种子解析是容错的**：边行的字段非法取 0、缺行就少几条、首行规模越界夹到合法区间
  ⇒ 变异后的样本仍能进引擎；只有首行不是两个整数才算"解码失败"（计入 `decodeFail`）。
- **不变量**：L1 状态码已登记；L2 成功 ⇒ 未满足数 ≥ 0；
  L3 成功 ⇒ 轨迹 `droppedSoftCount` **等于**出参未满足数（求解器自述与出参口径一致）；
  L4 **传播步数 ≤ 变量数**（⇒ 无无限迭代）；L5 变量数 ≤ 2×(节点数+1)（规模有界）；
  L6 **成环**（`XG_LAYOUT_CYCLE`）⇒ 传播步数必须为 0（成环在**拓扑排序**阶段判定 ⇒
  那时还没进传播）。⚠ **互斥（`XG_LAYOUT_INFEASIBLE`）不设步数判据**：公共契约
  （`include/XGUI/Layout/Layout.h` 的 `XgLayout_AskTrace`「失败路径的口径」）明写
  "求解失败时**已发生的部分保留**——`propagationSteps` = 中断前已完成的步数"⇒
  互斥失败时步数**可以** ≥ 1 ⇒ 对它断言"步数 == 0"既与冻结契约矛盾、又必误报；
  L7 **约束不许被静默丢弃**：引擎**实际接受**的约束数必须等于按公共契约口径
  （`constraintFieldsValid` + 判重）**应当**被接受的条数。
- **⚠ 深度限额的口径**：深度限额是**控件树**属性，由 `XgLayout_Measure` 执行
  （`XgLayout_Solve` 不查树深）⇒ 随机路径（**平坦**约束图）达不到 1000 层
  ⇒ 深度限额改由 `selfCheck` 的**同形正负例**验证
  （1001 层链 ⇒ `XG_LAYOUT_DEPTH_LIMIT`；100 层链 ⇒ `XG_OK`）。

### 4.5 事件序列（`Targets/FuzzEvent.cpp`）

- **种子**：`Seeds/event/*.txt` —— 首行 `<事件数>`，其后每行
  `<类型下标> <阶段> <xQ> <yQ> <按键码> <标志>`。两个种子：指针序列 / 48 条事件洪水。
- **变异**：字节级 + 十进制数字 +1（事件流是纯数字 ⇒ 结构耐变异）。
- **不变量**：E1 状态码已登记；E2 **队列长度不得超过限额**（每投一条查一次）；
  E3 **队列满 ⇒ 必须被拒**（`XG_INPUT_QUEUE_OVERFLOW`）**或被合并**
  （合并路径在限额检查**之前** ⇒ 可合并事件在满队列上返回 `XG_OK` 且队列不增长
  ⇒ 用 `mergedCount` 把"合并"与"**静默丢弃**"分开；既没被拒也没合并 ⇒ 报违规）；
  E4 `rejectedCount` 增量 == 实际被拒次数（引擎把"限额拒绝"与"节点池耗尽"都计入）；
  E5 `queuePeak` 的**本轮新增部分** ≤ 限额（⚠ `queuePeak` 是**进程级累计峰值**、
  只增不减 ⇒ 直接拿它比单用例限额 ⇒ 一次真超限会让**之后每个用例**都报红）；
  E6 `XgEventQueue_Take` 必须**取净**（取出的条数 == 取之前的队列长度，取完为 0）；
  E7 `postedCount` 增量 == 本轮投递**尝试次数**（⚠ `postedCount` 是**尝试数**——
  引擎在 `Post` 入口就递增，**被拒的投递也算一次**）；
  E8 同步派发必须返回已知状态码（**状态机不卡死**）。
- **状态清理**：事件队列是**进程级**状态 ⇒ 每个用例自己收尾（取净 + 恢复限额）
  ⇒ 用例互不污染 ⇒ 结果可复现。

---

## 4bis. 两个解析器靶子（白盒）：2026-10-23 新增

这两个靶子针对本轮新增的**直接解析不可信字节流**的实现：
**L3 TrueType 字体解析器**（`src/Text/FontEngine.cpp`）与
**L2 PNG 解码器**（`src/Draw/Image/PngCodec.cpp`）。

⚠ **为什么是白盒**：两者在**公共面上都没有字节级装载入口**
（`include/XGUI/Text/` 只有只读查询；`include/XGUI/Draw/Image.h` 只有插件式
解码器表）⇒ 唯一可 fuzz 的注入点是**层内入口**。这与 `tests/CMakeLists.txt`
的 `xgui_add_test_executable` 同口径（**单元测试允许白盒，集成测试不允许**）。

### 4.6 字体解析器（`Targets/FuzzFont.cpp`）

- **入口**：`xgui::text::TrueTypeFace::open()`（层内 `Text/Internal/FontEngine.h`）。
- **语料**：`Seeds/font/*.hex` —— **由 `Common/FuzzCorpus.cpp` 逐字节现造**
  （sfnt 头 + 表目录 + head/hhea/maxp/cmap/hmtx/loca/glyf），**不依赖任何外部字体文件**。
  落盘用十六进制文本（本机无 git-lfs）；`xgui_fuzz --dump-corpus=<dir>` 可重新生成。
  样本清单：合法最小 TTF / 截断表目录 / 越界表区间 / 非法 cmap 子表 /
  cmap 格式未知 / loca 与 numGlyphs 不一致 / 复合字形自引用 / 复合深度超限 /
  轮廓点数超限 / sfnt 版本号非法 / 缺必需表 / head 魔数非法 / unitsPerEm 超限。
- **变异**：字节级 + **靶子专属的"表目录之后比特翻转"**（表目录与 sfnt 头保持合法
  ⇒ 字体通常仍能打开 ⇒ 解析的深水区被真正走到）。
- **不变量**：F1 状态码已登记；F2 成功 ⇒ 错误类别为 NONE（不许"伪成功"）；
  F3 成功 ⇒ 字形数与 unitsPerEm 合法；F4 成功 ⇒ **轮廓表与度量表都还没解析**
  （惰性边界：打开不付重活）；F5 失败 ⇒ 错误类别已登记且**与状态码一一对应**
  （NO_FONT / TOO_LONG / ENCODING / UNSUPPORTED 各归各类）；F6 失败 ⇒
  **必须能定位到字节偏移**（仅"表缺失"允许 -1）；F7 轮廓成功 ⇒ 点数 ≤ 上限、
  轮廓索引落在点数组内；F8 **失败不写出参**；F9 越界字形号 ⇒ 必须 `XG_RANGE`。
- **限额真的生效**（不是"没崩就算过"）：`selfCheck` 里有三对**必须被拒**的样本 ——
  复合字形自引用、9 层复合链、累计 65538 点的复合字形 ⇒ 三者都必须返回
  `XG_TEXT_TOO_LONG` 且错误类别为 `LIMIT_EXCEEDED`（深度闸门 + 点数闸门各一）。
- **语料可复现**：自证模式会逐字节比对「代码里现造的样本」与「落盘的 `.hex`」
  ⇒ 语料与代码漂移会**当场报红**。

### 4.7 PNG 解码器（`Targets/FuzzPng.cpp`）

- **入口**：`XgI_DrawPng_Decode()`（层内 `Draw/Internal/PngCodec.h`）。
- **语料**：`Seeds/png/*.hex` —— **由 `Common/FuzzCorpus.cpp` 逐字节现造**，
  **自带 CRC32 与 zlib stored 块**（**不借被测引擎的编码器** ⇒ 语料是独立判据）。
  样本清单：合法最小 PNG / 声明 1e9×1e9 / 单边 1e9 / CRC 错 / 行滤波索引越界 /
  隔行参数非法 / 缺 IEND / 签名非法 / IDAT 截断 / 只有签名 / zlib 流损坏 /
  调色板索引越界。
- **变异**：字节级 + **靶子专属的"IDAT 数据区比特翻转"**（chunk 结构与 CRC 仍自洽
  ⇒ 压缩流损坏这条路径被真正走到）。
- **限额必须前置**：靶子**显式传一组自己的限额**（像素 65536 / 单边 1024 / 字节 4 MiB），
  于是"声明尺寸超限"可被**观测**成"引擎返回限额码"。**声明超限时靶子一个字节都不分配**
  （只用 1×1 探针缓冲调解码器）⇒ 引擎若先按声明尺寸去分配，就会撞上自己的闸门。
- **不变量**：P1 状态码已登记；P2 成功 ⇒ 诊断为 OK 且尺寸与文件声明一致；
  P3 成功 ⇒ 行跨度 ≥ 一行像素且分配量与尺寸一致；P4 失败 ⇒ 诊断偏移落在文件内；
  P5 **声明尺寸超限 ⇒ 必须限额拒绝**（返回别的码即报红）；P6 **限额拒绝 ⇒
  输出缓冲一个字节都不能被改写**；P7 头部解析失败 ⇒ 解码也必须失败。
- **限额可观测的正面读数**：`selfCheck` 直接断言"声明 1e9×1e9 的 PNG 在**默认限额**下
  返回 `XG_DRAW_IMAGE_LIMIT` 且诊断为 `XG_I_DRAW_PNG_LIMIT`"⇒ 若引擎改成先分配，
  这条会先变成 `XG_OOM` ⇒ 立刻报红。

---

## 5. 确定性的口径

| 维度 | 取值 | 保障方式 |
|---|---|---|
| 随机源 | splitmix64（**写死在 `FuzzCommon.cpp`**，不用 `<random>`） | 同种子恒同序列，与 libstdc++ 版本无关 |
| 基种子 | `0x5846555A5A5A1234`（固定） | `--seed=` 可覆盖（复现用） |
| 每种子迭代数 | **48**（固定） | `--iterations=` 可覆盖 |
| 用例随机种子 | `(靶子名, 种子名, 迭代号, 基种子)` 派生 | **与遍历顺序、其它靶子完全解耦** |
| 语料枚举顺序 | 文件名**升序** | `directory_iterator` 的顺序是实现定义的 ⇒ 必须显式排序 |
| 时钟 / 随机设备 | **不读** | 输出里没有耗时、没有时间戳 ⇒ 输出可逐字节比对 |
| 输出内容 | 只含**相对名**与**计数** | 不含绝对路径 ⇒ 不同机器输出一致（**语料装载失败也只打印目录 basename**） |
| 状态码白名单 | 由 `include/XGUI/Core/Status.h` **枚举生成** | 改 `Status.h` 时**必须同步**白名单（否则引擎返回新码即误报） |

**复现命令**（两次输出必须逐字节一致）：

```bash
./xgui_fuzz > out1.txt && ./xgui_fuzz > out2.txt && sha256sum out1.txt out2.txt
```

---

## 6. 覆盖口径：公共面 vs 层内（白盒）

16 篇 §4 的六个靶子里，**「字体解析器」与「PNG 解码器」在公共面上没有入口**：

- `include/XGUI/Text/Font.h` 只有**只读查询**（`AskDesc` / `AskMetrics` / `AskGlyphId` /
  `AskCoverage` / `AskColorSource` / `AskVariations` / `AskEmbeddingRights` /
  `AskErrorInfo`），**没有**"把一段字节解析成字体"的入口；
- `include/XGUI/Text/FontDb.h` 的 `XgFontDb_Open` **只扫宿主已登记的字体源**；
  字节级注入点 `fontRegistry().addSource` 是**层内私有**（`src/Text/FontDb.cpp` 的
  文件头自己写明：「冻结的 FontDb.h 没有公共注入点，待负责人裁定」）；
- `include/XGUI/Draw/Image.h` 只有**插件式解码器表**（`XgImage_RegisterDecoder`），
  **没有**"把一段字节解成 PNG"的入口。

⇒ 本波（L3 字体引擎 / L2 PNG 编解码落地）这两个解析器有了**层内入口**
（`Text/Internal/FontEngine.h` 的 `TrueTypeFace::open()`、
`Draw/Internal/PngCodec.h` 的 `XgI_DrawPng_Decode()`）⇒ **两个解析器靶子改为
白盒调用层内入口**（`Targets/FuzzFont.cpp` / `Targets/FuzzPng.cpp`）。

⚠ 这**不等于**公共面有了入口：若要让宿主侧也能 fuzz 这两个解析器，仍需负责人在
公共头**纯追加**一个字节级装载入口（按本仓纪律：未实现的 API 返回 `XG_NOT_IMPLEMENTED`）。
⚠ `FuzzImage.cpp`（公共面 BMP 路径）**保持只走公共面** ⇒ 它与两个新靶子是
**互补**而非重复：BMP 走公共解码器表，PNG 走层内实现。

---

## 7. 接线（负责人）

`tests/CMakeLists.txt` 末尾加**一行**即可（该文件的路权在别人手上，本层未改）：

```cmake
add_subdirectory(Fuzz)
```

本目录的 `CMakeLists.txt` 是**自包含**的：自己定义目标、自己注册 ctest 条目
（`xgui_fuzz` / `xgui_fuzz_selfcheck` / `xgui_fuzz_font` / `xgui_fuzz_font_selfcheck` /
`xgui_fuzz_png` / `xgui_fuzz_png_selfcheck`），不依赖 `tests/CMakeLists.txt` 的任何辅助函数。

⚠ **单靶子条目不是"多跑一遍"**：全量条目已把新靶子跑在里面；单靶子条目是为了让
复核者能**只看某一个解析器**的读数。`--target=` 的名字若拼错 ⇒ 驱动层**退出码 2**
（不会"跑 0 个靶子却报 PASS"）。

⚠ **语料落盘是代码生成的**：`xgui_fuzz --dump-corpus=<dir>` 会把
`Common/FuzzCorpus.cpp` 里现造的样本写成 `.hex` 文本 ⇒ 语料与代码**不可能漂移**
（漂移会被自证模式的逐字节比对当场抓住）。
