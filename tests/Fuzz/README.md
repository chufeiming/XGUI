# XGUI 模糊测试层（tests/Fuzz）

> 规范依据：`txt/XGUI/16_测试规范.md` §3（测试六层）与 §4（模糊测试的靶子）；
> 安全口径：`txt/XGUI/12_安全模型与可信边界.md` §2.2/§2.3（限额必须在分配前检查）、
> §3（拒绝而非截断、失败可定位）。

本层是 **XGUI 的第六层测试**。**五个老靶子只依赖公共头**（`include/XGUI/**`）；
**三个解析器靶子（字体 / PNG / 资源包）是白盒**——前两个直引**层内私有头**
（`src/Text/Internal/FontEngine.h`、`src/Draw/Internal/PngCodec.h`），因为这两个
解析器**在公共面上没有字节级装载入口**（详见 §6）；**资源包靶子走公共面**
（`XgResource_Open` 按路径打开 ⇒ 靶子把载荷落成文件再打开，详见 §4.8）。

⚠ **2026-10-24 起，text 靶子也是白盒**（仅一处）：它直引
`src/Text/Internal/FontStore.h` 的 `fontRegistry().addSource()` ⇒ 用来**注入**
一份覆盖 CJK 的位图字体 ⇒ **"有字体"这一情形可在任何机器上复现**（否则"有字体"
那一半只能靠"宿主机恰好装了 CJK 字体"⇒ 口径无法在 CI 里被验证）。其余判定
（UTF-8 校验、排版、字体覆盖探测）**全部走公共面**。

---

## 1. 目录结构

```
tests/Fuzz/
├── CMakeLists.txt          # 自包含目标定义（负责人只需折进一行）
├── run_fuzz.sh             # **常驻入口**：一条命令跑全部靶子 + 产出可归档读数
├── Common/
│   ├── FuzzCommon.h/.cpp   # 确定性 PRNG · 语料装载 · 变异器 · "已应用"自检
│   ├── FuzzContext.cpp     # 共享引擎夹具（控件 / 字体库 / 排版器 / 事件靶子）
│   └── FuzzCorpus.h/.cpp   # 对抗语料现造器（TTF / PNG / 资源包 + hex 编解码）
├── Targets/
│   ├── FuzzTarget.h        # 靶子统一入口（观测 → 判定 两段式）
│   ├── FuzzStyle.cpp       # 样式表解析器
│   ├── FuzzImage.cpp       # 图像解码器（公共面 BMP 路径）
│   ├── FuzzText.cpp        # 文本整形器
│   ├── FuzzLayout.cpp      # 布局求解器
│   ├── FuzzEvent.cpp       # 事件序列
│   ├── FuzzFont.cpp        # TrueType 解析器（白盒：层内 FontEngine.h）
│   ├── FuzzPng.cpp         # PNG 解码器（白盒：层内 PngCodec.h）
│   └── FuzzBundle.cpp      # 资源包解析器（**公共面** XgResource_Open 全链路）
├── Driver/
│   └── FuzzMain.cpp        # 确定性驱动器（两种模式 + --target= 过滤 + 语料落盘）
└── Seeds/
    ├── style/*.qss         # 文本种子 ＋ **代码现造的对抗语料**
    ├── image/*.hex         # 二进制种子（**hex 文本**：本机无 git-lfs）
                          #   ＋ **代码现造的对抗语料**
    ├── font/*.hex          # 字体对抗语料（**由代码现造**落盘）
    ├── png/*.hex           # PNG 对抗语料（**由代码现造**落盘）
    ├── bundle/*.txt        # 资源包对抗语料（**由代码现造**落盘 · **文本**格式）
    ├── text/*.txt          # 文本种子 ＋ **代码现造的对抗语料**
    ├── layout/*.txt        # 布局种子 ＋ **代码现造的对抗语料**
    └── event/*.txt         # 事件种子 ＋ **代码现造的对抗语料**
```

> ⚠ **哪些语料是"代码现造"的**：文件名以 `style_` / `image_` / `text_` / `layout_` /
> `event_` / `font_` / `png_` / `bundle_` **开头**的样本 ⇒ 全部由
> `Common/FuzzCorpus.cpp` 的 `*Samples()` 逐字节现造 ⇒ 落盘文件可**重生成**、
> 可**逐字节复算**（见 §7bis）；其余文件是**手写**的历史种子。

---

## 1bis. 常驻入口：`run_fuzz.sh`

> 「模糊测试常驻」这条覆盖矩阵条目（`txt/XGUI/14_功能覆盖矩阵.md` §10 第 232 行）
> 要求的是**可复跑**的常驻能力。本脚本提供**一条命令**：

```bash
bash tests/Fuzz/run_fuzz.sh --build-dir=<构建树>   # 一轮（全部靶子）
bash tests/Fuzz/run_fuzz.sh --rounds=10             # 常驻十轮（每轮换基种子）
bash tests/Fuzz/run_fuzz.sh --iterations=200        # 每轮更多变异
bash tests/Fuzz/run_fuzz.sh --selftest              # 量具自检（判红 / 判绿）
```

⚠ **调用方式**：本仓的 `.sh` 一律以 **100644** 入库（`core.filemode=false`，
实测 `tools/*.sh` 全部如此）⇒ **用 `bash <脚本>` 调用**，不要依赖 `./`（exec 位）。

- **产出可归档的读数**：`build/fuzz-reports/fuzz-<UTC>-round<N>.log`（含本轮
  种子 / 迭代数 / 两段模式的完整输出 / 文件自身的 sha256）＋ `latest.log` 快照。
- **退出码即门禁依据**：0 = 全绿；1 = 判红；2 = 用法或环境错误；130 = 被中断。
- **能判红**：`--selftest` 用**合成违规日志**验证判定器会红、用干净日志验证它
  不会"永远红"，并跑一遍驱动的 `--selfcheck`（证明"判据会红"在真实引擎上成立）。
- ⚠ **本脚本不负责构建**：本仓**禁止**从主树 `cmake -S`（主树处于他人在途的
  半成品态）⇒ 构建请在**隔离副本**里做，再用 `--bin=` / `--build-dir=` 指过来。
- ⚠ **工作目录必须可写**：资源包靶子要把载荷落成文件再按路径打开 ⇒ 脚本把
  `--work-dir=` 默认指向报告目录（报告里**只出现 basename** ⇒ 不破坏"输出可
  逐字节比对"的确定性承诺）。

---

## 2. 两条交付路径

| 路径 | 构型 | 产物 | 状态 |
|---|---|---|---|
| **主路径（确定性驱动）** | `cmake -DCMAKE_BUILD_TYPE=Debug`（可加 `-DXGUI_SANITIZE=address`） | `xgui_fuzz`，注册 ctest 条目 `xgui_fuzz` / `xgui_fuzz_selfcheck` / `xgui_fuzz_font` / `xgui_fuzz_font_selfcheck` / `xgui_fuzz_png` / `xgui_fuzz_png_selfcheck` / `xgui_fuzz_bundle` / `xgui_fuzz_bundle_selfcheck` | ✅ 已实跑（8 条 ctest 全绿） |
| **兼容路径（libFuzzer）** | `-DXGUI_SANITIZE=fuzz`（或 `-DXGUI_FUZZ_LIBFUZZER=ON`） | 每靶子一个 `xgui_fuzz_<target>`，入口 `LLVMFuzzerTestOneInput` | ⚠ **只交付代码：本路径未经实跑**（**原因不是缺 clang** —— 本机有 clang 21.1.8；真正阻断的是 `src/Render` 两处存量 `-Werror=unused-variable` ⇒ 构建过不去） |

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

⚠ **第四份证据：回归语料钉子**（`corpus::Expect`，2026-10-23 新增）。对抗语料里的
每个样本都带一个**期望判定**（`kAccept` = 合法输入**必须被接受** / `kReject` =
畸形输入**必须被拒**）⇒ 语料同时是**回归语料**：将来引擎改了拒绝行为（把畸形
放行），钉子当场报红（实测阳性对照变体 B：`malformedAccepted=bundle_bad_magic`
⇒ 自证模式 rc=1），而不是等"下次 fuzz 恰好抽到它"。

⚠ **2026-10-24 扩展：五个老靶子也有钉子，而且钉到"具体期望码"**。样本除
`expect` 外还带 `expectCodes`（**具体期望码集合**）⇒ 判定不是"非 0 就算过"：
`style_bad_unknown_prop` 必须回 `XG_WIDGET_STYLE_INVALID`、`style_bad_depth65`
必须回 `XG_RANGE`（**限额码**，不是语法码）、`image_bad_bomb_pixels` 必须回
`XG_DRAW_IMAGE_LIMIT`、`layout_bad_cycle` 必须回 `XG_LAYOUT_CYCLE`、
`event_bad_overflow` 必须回 `XG_INPUT_QUEUE_OVERFLOW` ⇒ 引擎"改错一个码"
也会当场报红（实测阳性对照：`got=XG_WIDGET_STYLE_INVALID want=XG_RANGE` ⇒ rc=1）。
⚠ `expectCodes` 为空 ⇒ 该样本**没有码级期望** ⇒ 判定函数把它记为**不兑现**
（不许"静默绿"）。

⚠ **为什么"必须被接受"那一向也要钉**：只钉"必须被拒" ⇒ 一个"一律报错"的实现
蒙混过关（每个畸形输入都被拒 ⇒ 钉子全过）⇒ **两向都钉**才是双向判别。

⚠ **语料模式也做双向变异自证**：每轮变异除"变异后必须命中"外，还对**未变异**的同一份
字节再判一次 ⇒ 必须是 false（命中即**量具坏了**，不是被测行为坏了 ⇒ 必须响亮地红）。

⚠ **"输入变了"与"语义变了"是两件事**：报告里的 `input=` 数的是**输入字节**的变化，
`semantic=` 数的是**引擎观测量**的变化（靶子的语义指纹里**不含**任何输入派生的量）
⇒ 否则 `semantic` 会退化成"变异次数"，证明不了引擎行为变过。
**样本没进引擎（解码失败）⇒ 不参与语义比较**（另有 `decodeFail` 计数）。

---

## 4. 八个靶子：种子 · 变异 · 不变量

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
- **对抗语料（2026-10-24，代码现造）**：`Seeds/style/style_*.qss` ——
  合法（基础规则 / 多规则 / 深度 64 段）与畸形（未知属性 / 未知颜色名 /
  `rgb()` 分量越界 / 非法枚举值 / 声明块未闭合 / 无选择器 / 深度 65 段）
  ⇒ 期望码分别是 `XG_OK` 与 `XG_WIDGET_STYLE_INVALID` / `XG_RANGE`
  ⇒ **"深度 64 段接受、65 段拒绝"这条边界对被钉成回归语料**。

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
- **对抗语料（2026-10-24，代码现造）**：`Seeds/image/image_*.hex` —— 合法
  2×2 24 位 BMP 与畸形（魔数错 / 头截断 / 8 位色深 / RLE 压缩 / 宽为零 /
  高为零 / 负宽度 / 像素区截断 / 像素炸弹 / 单边超限 / PNG 魔数）
  ⇒ 期望码分别是 `XG_OK` 与 `XG_DRAW_IMAGE_DECODE` / `XG_DRAW_IMAGE_LIMIT`
  ⇒ **"尺寸炸弹必须给限额码（不是解码失败码）"被钉成回归语料**。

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
- **对抗语料（2026-10-24，代码现造）**：`Seeds/text/text_*.txt` —— 合法
  （ASCII / CJK）与畸形（截断的多字节序列 / 落单续字节 / 非法首字节 / 过长编码 /
  E0 过长 / 代理区码点 / > U+10FFFF / F5 非法首字节）⇒ 畸形样本期望码一律是
  `XG_TEXT_ENCODING`（**且错误偏移必须落在缓冲区内**）。

### 4.3bis **text 靶子的跨机器口径**（期望码集合 ＋ 字体探测，2026-10-24）

> 负责人裁定：**期望码按种子钉，不按机器钉** ⇒ 合法输入的**期望码是集合**，
> "机器上有没有字体"这件事必须**显式化**，不能让断言随机器漂移。

| 环节 | 做法 | 落点 |
|---|---|---|
| **登记** | 语料样本带 `fontNeed`（字体需求：`kNone` / `kLatin` / `kCjk`）与 `expectCodes`（期望码**集合**）。CJK 样本登记 `{XG_OK, XG_TEXT_NO_FONT}` —— **两个码都是合法判定** | `Common/FuzzCorpus.cpp` 的 `TextSamples()` |
| **探测** | `probeFontCovers()`：主字体（`XgFontDb_Match`）＋ 回退链（`XgFontDb_BuildFallbackChain`）里逐个查覆盖 ⇒ **与排版管线 `pickFontForRange` 同一条路** ⇒ 探测结果可靠 | `Targets/FuzzText.cpp` |
| **收窄** | 探测＝"无字体" ⇒ 期望集合收窄为 `{XG_TEXT_NO_FONT}`；探测＝"有字体" ⇒ 收窄为 `{XG_OK}` ⇒ **同一份语料在两类机器上都得到确定结果** | `textCorpusCheck()` |
| **读数** | 报告里带 `fontProbe=cjk:present|absent` ⇒ 能看出"当时是哪种情形、命中了集合里的哪个码" | 自证模式输出 |

- ⚠ **注入池里的 TrueType 不算数**：`XgFont_AskCoverage` 只对**字体注册表**里的
  face 成功 ⇒ 排版管线用不上的注入字体**不会**被误判成"有字体" ⇒ 探测是可靠的。
- ⚠ **两向都要能复现**：自证模式在**默认环境**跑一遍语料钉子（读数里的
  `fontProbe=` 就是本机情形），随后**注入**一份覆盖 CJK 的位图字体
  （`corpus::CjkProbeFont()`，XGBF1 格式，代码现造 ⇒ 走宿主字体来源入口）
  ⇒ 重跑同一份语料 ⇒ 读数变为 `cjkScenario=present expect=XG_OK got=XG_OK`
  ⇒ **"有字体"情形在本机可复现**，不依赖宿主机恰好装了什么字体。
  ⚠ 注入是**进程级且不可逆**（字体注册表是全局单例）⇒ 注入**必须**排在默认环境
  的语料钉子**之后**（顺序敏感，已在代码里固定）。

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
- **对抗语料（2026-10-24，代码现造）**：`Seeds/layout/layout_*.txt` —— 合法
  （单约束 / 链式 / 无环图 ⇒ `XG_OK`）与畸形（**约束图成环** ⇒ 必须
  `XG_LAYOUT_CYCLE`）⇒ 与 `selfCheck` 的成环正负例构成同一事实的**两条证据**。
  ⚠ **种子格式承载不了尺寸类约束** ⇒ "互斥（`XG_LAYOUT_INFEASIBLE`）"这条路径
  **不可由语料到达**（实测：同形状样本一律 `XG_OK`）⇒ **不钉它**（钉一个到不了的
  期望＝自造缺陷）。

### 4.5 事件序列（`Targets/FuzzEvent.cpp`）

- **种子**：`Seeds/event/*.txt` —— 首行 `<事件数>`，其后每行
  `<类型下标> <阶段> <xQ> <yQ> <按键码> <标志>`。四个种子：指针序列
  （`pointer.txt`）/ 48 条事件洪水（`flood.txt`）/ 事件数**一位数**的摆动样本
  （`count_swing.txt`）/ 事件数**恰好等于队列限额 32** 的边界样本
  （`limit_edge.txt`）——后两个是 2026-10-23 为**深度**补的（详见 §4.9）。
- **变异**：字节级 + 十进制数字 +1（事件流是纯数字 ⇒ 结构耐变异）
  ＋ **靶子专属变异**：**一半的概率**把"事件数行"里的一个数字 +1
  （通用变异打不到那一位 ⇒ 详见 §4.9）。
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
- **对抗语料（2026-10-24，代码现造）**：`Seeds/event/event_*.txt` —— 合法
  （少量按键事件 ⇒ 末次投递 `XG_OK`；指针移动洪水 ⇒ 走**合并**路径，队列不增长）
  与畸形（按键洪水超出队列限额 ⇒ 末次投递**必须**是 `XG_INPUT_QUEUE_OVERFLOW`
  ⇒ 不许"静默丢弃"）⇒ 三条样本把"接受 / 合并 / 限额拒绝"三条路径都钉住。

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

## 4.8 资源包解析器（`Targets/FuzzBundle.cpp`）：2026-10-23 新增（批次 7-B）

- **为什么补这个靶子**：`include/XGUI/App/Resource.h` 的盒式头**明写**
  「资源包是不可信输入：资源包可能来自网络或用户目录，其内容**不得**被信任。
  故资源包解析必须受 12 篇 §2 的**限额**约束，且**限额检查必须在分配之前**——
  先按声明尺寸分配再检查是无效防护」。⇒ 这是一份**公共头已经承诺、却曾没有任何
  fuzz 靶子兑现**的安全契约（批次 7-A 交付后 `Targets/` 只有 7 个靶子）。
- **走公共面（不白盒）**：公共面 `XgResource_Open(path, out)` 是**按路径**打开的
  （要碰文件系统）⇒ 靶子把载荷写进**工作目录下的固定文件名**再打开 ⇒ 覆盖的是
  **整条公共链路**：打开 → 挂载 → 查找 → 两段式读回 → 卸载 → 关闭。
  ⚠ 层内的 `parseBundle()` 在**匿名命名空间**里（内部链接、不可链接）⇒ 白盒
  打不通（实测踩中：链接期 `undefined reference`）⇒ 只能走公共面。
- **语料**：`Seeds/bundle/*.txt` —— **由 `Common/FuzzCorpus.cpp` 逐字节现造**
  （`XGUIBUNDLE1` **文本**格式 ⇒ 落盘就是原始文本，**不加注释头**，因为引擎会
  把注释当格式错误）。18 个样本：合法单条目 / 合法多条目 / 合法空包 / 合法零字节
  载荷；魔数不符、条目数非十进制、条目数带符号、条目数十进制溢出、**条目数越限
  （4097）**、**条目数恰好等于上限（4096）**、种类越界、**单条目字节数越限
  （1 MiB+1）**、**单条目字节数恰好等于上限（1 MiB）**、载荷被截断、路径为空、
  路径超长（1025 字节）、载荷后缺换行。
  ⚠ **限额样本刻意不带载荷** ⇒ 引擎必须**在读载荷之前**就拒绝 ⇒ 证明限额闸门
  真的前置（12 篇 §2.2）；**"恰好等于上限"的样本与"越限"的样本构成边界对** ⇒
  证明越限判据不是"一律报错"。
  ⚠ **0 字节种子不在语料里**：空文件**没有任何字节可变异** ⇒ 驱动层会报
  `MUTATION_NOT_APPLIED`（变异必须自证生效 ⇒ 这是**正确**的行为）⇒ 该路径改由
  `selfCheck` **现造空文件**覆盖。
- **不变量**：B1 状态码已登记；B2 **失败 ⇒ 出参句柄不得被写**（失败不写出参）；
  B3 **声明越限 ⇒ 必须返回 `XG_OVERFLOW`**（不是"内容损坏"码）；B4 成功 ⇒ 出参
  句柄非空、挂载/卸载/关闭都成功；B5 成功 ⇒ 挂载后**查得到**第一条目且**种类**
  与声明一致；B6 成功 ⇒ `XgResource_ReadBytes` 的**两段式口径**正确（查询报
  "载荷字节数 + 1"含结尾 NUL、读回长度 == 载荷字节数、内容逐字节一致且以 NUL
  结尾）——⚠ 口径反了会**越界 1 字节**（层内注释明载）；B7 卸载后 ⇒ 查不到。
- **独立差分判据**：靶子自带一份**独立的资源包扫描器**（只读头部与声明字段）⇒
  扫描器说"声明越限"而引擎没给限额码 ⇒ 是引擎坏了（扫描器与引擎是两份实现）。
- ⚠ **实测发现（已登记，非缺陷）**：层内 `parseBundle` 的**总字节上限**
  （`XG_APP_MAX_BUNDLE_BYTES` = 16 MiB）**实际上不可达**——单条目上限是 1 MiB，
  而"载荷是否真的在文件里"的检查**排在总字节累加检查之前** ⇒ 第 0 条条目就会
  先以"内容损坏"收场 ⇒ 总字节闸门只有"文件里真的有 16 MiB 数据"时才可能触发
  ⇒ 它实际等价于文件大小闸门（`readWholeFile` 的 16 MiB 闸门，**本靶子已覆盖**：
  17 MiB 文件 ⇒ 必须返回 `XG_OVERFLOW`，实测 `fileSizeLimit=Overflow`）。
  ⇒ **覆盖口径**：公共面 `XgResource_Open` 的**文件大小上限**在本靶子覆盖内；
  层内那个不可达的总字节闸门**不构成额外风险**，但也**不可被 fuzz 观测**。

---

## 4.9 种子的**深度覆盖度**：事件靶子的实测教训（2026-10-23）

批次 7-B 实测发现**事件靶子的种子只走到表层**：`semantic`（引擎观测量真正变了的
变异数）只有 **5 / 96**。根因**不是种子不够多**，而是**通用变异打不到关键字段**：

- 通用变异 `kDigitShift` 打的是**载荷里的第一个数字**（`Common/FuzzCommon.cpp` 的
  `findDigit`）⇒ 而每个事件种子的**注释里都有数字**（类型下标表）⇒ 那个变异
  **永远落在注释上** ⇒ **事件数行永远变不了** ⇒ 事件条数不变 ⇒ "投递条数 /
  队列是否满 / 被拒或被合并"这些**引擎观测量**一个都不变 ⇒ **队列限额、合并、
  拒绝这些深路径不可达**。
- 种子侧也有同样的毛病：**事件数 == 事件行数** ⇒ "事件数 +1"也**多不出一条**
  （"缺行就少几条"）。

⇒ 两处同改（`Targets/FuzzEvent.cpp` + `Seeds/event/*.txt`）：

| 改动 | 做法 | 实测 `semantic` |
|---|---|---|
| **靶子专属变异**（新增） | **一半的概率**把"事件数行"里的一个数字 +1（找不到就回落通用变异） | — |
| `Seeds/event/pointer.txt` | 事件数 6，但给 **10 行**事件（多 4 行备用） | 1 → **32** |
| `Seeds/event/count_swing.txt`（新） | 事件数**一位数** 5，给 **13 行**事件 | 新增 → **23** |
| `Seeds/event/limit_edge.txt`（新） | 事件数**恰好等于队列限额 32**，给 **40 行**事件 ⇒ +1 变异把第 33 条投递推到"队列已满"上 | 新增 → **24** |

⇒ 事件靶子整体 `semantic`：**5 → 82**（/192 次变异），违规数仍为 **0**。

⚠ **口径**：本仓的"深度"由 `semantic` 计数衡量（**只由引擎观测量决定**，不含任何
输入派生的量）⇒ 它是"变异有没有真的改变引擎行为"的读数，**不是**"跑了多少样本"
的读数（后者是 `mutations`/`cases`）。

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
| 工作目录 | `--work-dir=`（默认 `.`） | 资源包靶子要**落成文件**再按路径打开 ⇒ 目录必须可写；**报告里只出现 basename** ⇒ 路径不影响确定性 |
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
⚠ **资源包靶子走的是公共面**（`XgResource_Open`）⇒ 它**不需要**层内入口；
  但覆盖的是**公共链路**（打开/挂载/查找/两段式读回/卸载/关闭）⇒ 与上面两个
  **白盒**靶子互补而非重复。

---

## 7. 接线（负责人）

`tests/CMakeLists.txt` 末尾加**一行**即可（该文件的路权在别人手上，本层未改）：

```cmake
add_subdirectory(Fuzz)
```

本目录的 `CMakeLists.txt` 是**自包含**的：自己定义目标、自己注册 ctest 条目
（`xgui_fuzz` / `xgui_fuzz_selfcheck` / `xgui_fuzz_font` / `xgui_fuzz_font_selfcheck` /
`xgui_fuzz_png` / `xgui_fuzz_png_selfcheck` / `xgui_fuzz_bundle` /
`xgui_fuzz_bundle_selfcheck`），不依赖 `tests/CMakeLists.txt` 的任何辅助函数。

⚠ **单靶子条目不是"多跑一遍"**：全量条目已把新靶子跑在里面；单靶子条目是为了让
复核者能**只看某一个解析器**的读数。`--target=` 的名字若拼错 ⇒ 驱动层**退出码 2**
（不会"跑 0 个靶子却报 PASS"）。

⚠ **语料落盘是代码生成的**：`xgui_fuzz --dump-corpus=<dir>` 会把
`Common/FuzzCorpus.cpp` 里现造的样本写成 `.hex` 文本（字体 / PNG / 图像）或
原始文本（资源包 / 样式 / 文本 / 布局 / 事件，**不加注释头**——资源包的引擎会把
注释当格式错误）⇒ 语料与代码**不可能漂移**（漂移会被自证模式的逐字节比对当场抓住）。

---

## 7bis. 语料的**重生成**与**复算**（2026-10-24）

### 重生成（代码是唯一事实源）

```bash
# 在**隔离副本**里构建（主树处于他人在途的半成品态 ⇒ 禁止从主树 cmake -S）：
git archive HEAD | tar -x -C /var/tmp/xgui/iso
cmake -S /var/tmp/xgui/iso -B /var/tmp/xgui/iso/build -G Ninja -DCMAKE_BUILD_TYPE=Debug
ninja -C /var/tmp/xgui/iso/build xgui_fuzz

# 把代码现造的语料**落盘**（覆盖 tests/Fuzz/Seeds 下的对应文件）：
/var/tmp/xgui/iso/build/tests/Fuzz/xgui_fuzz --dump-corpus=/var/tmp/xgui/iso/tests/Fuzz/Seeds
```

⚠ **落盘会覆盖同名文件** ⇒ 只应覆盖 `style_*` / `image_*` / `text_*` / `layout_*` /
`event_*` / `font_*` / `png_*` / `bundle_*` 这些**代码现造**的样本；
其余手写种子（`basic.qss` / `ascii.txt` / `chain.txt` / `pointer.txt` …）不受影响。

### 复算（核对"盘上语料 == 代码现造"）

```bash
# ① 自证模式里的"落盘一致性"逐条核对（语料与代码漂移 ⇒ 当场报红）：
/var/tmp/xgui/iso/build/tests/Fuzz/xgui_fuzz --selfcheck
#   输出里每个靶子的 report 含 `disk=1`（一致）或 `corpusOnDisk=<样本名>`（漂移）。

# ② 单靶子复算（只看某一个靶子的读数）：
/var/tmp/xgui/iso/build/tests/Fuzz/xgui_fuzz --selfcheck --target=text

# ③ 语料模式（种子集 ＋ 确定性变异）的逐靶子读数：
/var/tmp/xgui/iso/build/tests/Fuzz/xgui_fuzz --iterations=48
#   每行含 seeds / cases / mutations / semantic / violations / decodeFail。
```

⚠ **本仓纪律：文档里不写死会漂的读数**（样本数 / 套件数 / 断言数）⇒ 上面只给
**复算命令**；实测数字见交稿报告与台账。

---

## 8. 「模糊测试常驻」口径的**查证结论**（2026-10-25，W-GATE）

> 覆盖矩阵 `txt/XGUI/14_功能覆盖矩阵.md` §10 的「模糊测试常驻」一格状态是 **`▲`**
> （图例：`▲` ＝ **部分可用（子项未完成）**）⇒ 这一节回答的是
> 「**它为什么停在 `▲`**」，并如实登记**结构性**阻塞与**清偿人**。

### 8.1 已经**成立**的部分（本轮实测）

| 子项 | 结论 | 复算命令 |
|---|---|---|
| 条目**已注册** | ✅ `tests/Fuzz/CMakeLists.txt` 注册 `xgui_fuzz`（语料模式）与 `xgui_fuzz_selfcheck`（判据自证模式），外加各解析器靶子的**单靶子条目** | `ctest -N -R xgui_fuzz`（在构建树里） |
| 条目**真的在跑** | ✅ 隔离树里 `ctest -R xgui_fuzz` **全部 Passed**（读数见交稿报告） | 同上 ＋ `ctest -R xgui_fuzz --output-on-failure` |
| 条目**能判红**（阳性对照） | ✅ 两条对照都**实测报红**（ctest 记 `Failed`）：<br>① **靶子侧**：把某个靶子的**引擎级期望**改坏（深度 65 期望 `XG_RANGE` 改成 `XG_OK`）⇒ `xgui_fuzz_selfcheck` 报 `enginePairs=FAIL` ⇒ 条目 Failed；<br>② **引擎侧**：把样式表**语法错误路径**的返回码改成 `XG_OK` ⇒ 语料模式打出 `VIOLATION … code=STYLE_NO_SHEET_ON_OK` ⇒ `xgui_fuzz` 条目 Failed | 见 §8.3 |
| 条目**有人盯着** | ✅ `tools/selftest.py` 的守卫 `reg_fuzz_ctest_entries_present`：逐条断言①两个主条目仍在②`tests/CMakeLists.txt` 仍 `add_subdirectory(Fuzz)`，并带**自证会咬**（抽掉条目登记 ⇒ 守卫立刻失败） | `python3 tools/selftest.py`（守卫项「回归/模糊测试常驻/ctest 条目不得被悄悄摘掉」） |

⚠ **上表的两条阳性对照是在**隔离副本**里做的**（主树不动）⇒ 复算做法见 §8.3。

### 8.2 仍然**不成立**的部分（`▲` 的**结构性**阻塞）

| 未完成子项 | 阻塞是什么 | 谁该清偿 |
|---|---|---|
| ★ **"常驻"本身**（每次提交都自动跑） | **仓内无 CI**（纯本地仓库、无远端）⇒ "提交即自动复跑"这件事**在本仓里无处发生** ⇒ 这是**结构性**阻塞，**不是**组员能补的代码缺口 | **负责人**：需要远端仓库 ＋ CI 配置（本仓已登记在 `AGENTS.md` §6「仓库无 CI」一行） |
| **libFuzzer 兼容路径未经实跑** | `-DXGUI_SANITIZE=fuzz` 路径被 `src/Render` 两处存量 `-Werror=unused-variable` 挡住（**不在本层路权内**）⇒ 该入口只交付代码 | **负责人/渲染层组员**：清掉那两处告警后再实跑该路径 |
| **"常驻"的强度口径未定义** | `run_fuzz.sh` 是**一条命令**（可复跑、可归档读数），**不是**常驻服务（无定时/无守护/无轮次策略）⇒ "常驻"到底指"每次提交跑一遍"还是"持续跑"没有机器口径 | **负责人**：先裁定口径，再谈常驻 |

⇒ **结论**：这一格**应当保持 `▲`**（不虚报成 `●`）。把 `▲` 升成 `●` 的**充分条件**
是「CI 落地 ＋ libFuzzer 路径实跑 ＋ 常驻强度口径落地」三件事，**其中没有一件是
本层能自证的** ⇒ 本层能做的是**把已经成立的那部分钉住**（条目在、跑得动、判得红、
有人盯着）——这正是本节与新增自检守卫做的事。

### 8.3 阳性对照的**复算做法**（隔离副本，主树不动）

```bash
# ① 取一棵隔离树（pristine ＋ 本层的改动）：
git archive HEAD | tar -x -C /var/tmp/xgui/fuzz_pc
#   然后把 tests/Fuzz/Targets/FuzzStyle.cpp 里的
#       (deepStatus == XG_RANGE)   ⇒   (deepStatus == XG_OK)
#   （靶子侧对照）与 src/Widget/Style.cpp 里第一遍解析失败分支的
#       return stt;   ⇒   return XG_OK;
#   （引擎侧对照）分别改一处 ⇒ 重建 ⇒ 跑 ctest ⇒ **条目必须报 Failed**。

# ② 对照读数（两条都必须 Failed ⇒ 否则"能判红"不成立）：
ctest -R xgui_fuzz_selfcheck --output-on-failure   # ⇒ 1/1 Test … ***Failed
ctest -R '^xgui_fuzz$' --output-on-failure          # ⇒ VIOLATION … ⇒ ***Failed

# ③ 撤掉人为破坏后必须回到全绿（证明对照不是"恒红"）：
git -C <repo> show HEAD:src/Widget/Style.cpp > src/Widget/Style.cpp   # 复原
cmake --build <build-dir> --target xgui_fuzz
ctest -R xgui_fuzz                                   # ⇒ 全部 Passed
```

⚠ **不要**在主树上做 §8.3 的破坏（主树处于他人在途的半成品态，且公共面/实现层
不是本层路权）⇒ 破坏只发生在隔离副本里。

