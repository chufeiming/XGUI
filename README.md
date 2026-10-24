# XGUI — 工业级自研 GUI 内核引擎

XGUI 是以 **Qt / GTK4 / Flutter / Servo** 内核机制研究为基座的**工业级自研 GUI 内核引擎**（C++20），
为生产级桌面 / 移动 / 嵌入式上层系统提供**窗口、事件、渲染、文本、布局、控件**六大基座。
当前处于**骨架期**：公共头契约（API-First）先行评审冻结，实现面按工作流批次推进。

## 定位与设计哲学

- **内核只做机制，不解释语义**——业务模型与业务控件语义 100% 上层实现
- **双层 API**：冻结的 C ABI（对外契约，永不破坏）+ 可自由演进的 C++ RAII 封装层
- **枚举代替 RTTI**——事件、对象类、渲染原语一律 tag 联合体 + switch 分发
- **句柄 + 世代号（ABA 防护）**——句柄悬空是**可判定的错误码**，不是 UB
- **线程亲和性即安全边界**——跨线程访问返回 `XG_WRONG_THREAD`，而非数据竞争
- **错误码 API，内核核心禁异常**（`-fno-exceptions` 编译期强制）
- **接口先行**——公共头先评审后实现，ABI 快照冻结
- **核心层零第三方运行时依赖**——字体整形/栅格化/几何全部自研或可选注入

完整设计事实源见 `txt/XGUI/`（00 总纲 → 23 台账），研究依据见 `txt/研究/`。

## 分层架构

```
L9  App 应用与扩展   Application · Loop · PluginHost · Resource · Locale
L8  Shell 窗口外壳   Window · TitleBar · MenuBar · Tray · Notify · Clipboard
L7  Widget 控件样式  Widget · Item · View · Style · Theme · Interaction · A11y
L6  Layout 布局      Measure/Arrange 两阶段 · Constraint 约束图 · Flex/Grid/Scroll
L5  Input 输入事件   Event(tag 联合体) · EventQueue · Dispatcher · Gesture · IME
L4  Render 渲染      SceneGraph · RenderGraph(屏障自动推导) · Damage · PaintCmd · Backend
L3  Text 文本字体    FontDB · Shaping · LineBreak · BiDi · GlyphCache · TextLayout
L2  Draw 绘制几何    Path · Brush · Pen · Color · Image · Transform · Blend
L1  Platform 平台    Platform · Surface · Window · Display · Theme · HiDPI · Clipboard
L0  Core 底座        Status · Handle · Mem · Diag · Thread · Class · Name
```
依赖方向**只允许向下**（depscan 门禁强制）。

## 构建

要求：CMake ≥ 3.20、支持 C++20 的编译器；WSL（Linux 侧）或 MSVC 2022。

```bash
# 本机主路径：WSL（唯一完整的 C++20 工具链；门禁 G7 消毒器亦只能在此跑）
tools/build_wsl.sh test          # 配置 + 编译 + ctest
tools/build_wsl.sh asan          # ASan 构型全量测试
tools/build_wsl.sh build release # Release 构型（性能基线唯一有效构型）

# 原生路径
cmake --preset dev
cmake --build build -j
ctest --preset dev
```

其它预设：`dev`（**-O0 -g**，断言全开；与 `debug` 同构，仅构建目录不同）/ `release`（**-O3 + LTO**）/ `asan` / `ubsan` / `tsan` / `fuzz`。

> **构建类型只有 `Debug`/`Release` 两种有效取值**：早先预设里写的 `"Dev"` **不是
> CMake 内置类型** ⇒ 编译命令里一条优化旗都没有（旧文案"dev（-O1 + 断言）"据此更正）；
> 预设生成器统一为 **Ninja**，与主树 `build/` 的缓存一致（此前 `Unix Makefiles`
> 会让 `cmake --preset dev` 直接报 generator 不匹配）。
> **GTest 兼容运行器尚未落地**（00 篇 §170 / 16 篇 §110）⇒ `XGUI_WITH_GTEST`
> 选项目前**无任何效果**（仓内没有拉取逻辑），不能拿它当离线开关。

## 门禁（本地为准）

| 门 | 内容 |
|---|---|
| G1 构建 | 全预设零告警零错误（`-Werror`），gcc/clang 双矩阵 |
| G2 测试 | 全部断言通过（**断言总数只增不减**，是进度事实源） |
| G3 lint | 命名/行宽/裸 new-delete/异常/递归/盒式头/空断言/Doxygen 覆盖率/公共头 C 纯净性/位打包移位自洽 |
| G4 结构 | 依赖只向下；目录扇出；盒式头必含；include 守卫 |
| G5 ABI | 公共头 MACRO/ENUM/STRUCT/FUNC 快照冻结，漂移即红 |
| G6 性能 | Release 构型**同会话 A/B 紧邻配对 12 轮**逐套件比对（基线取**基线版本**，不取库内旧录）；**中位比值 < 0.85 且过半轮次超阈**才判红；未测成报 **77（SKIPPED）**，不是绿 |
| G7 内存安全 | 经 WSL 以 ASan 隔离构建 + 跑全量套件，检出报告即失败 |
| 幽灵 API / 死选项 | 公共头有声明而实现缺失 / 形参写了从不读 |
| 无障碍门禁 | 可绘制节点缺 a11y 语义、a11y 树结构不合法 |

## 目录结构

```
include/XGUI/     公共契约头（API-First，ABI 冻结；**纯 C**）+ Cxx/ C++ RAII 封装层
src/              实现层（与 include 镜像）+ Internal/ 私有头
tests/            Framework(自研断言/Runner) · Unit · Golden
                   ⚠ Integration / Fuzz / GTest **尚未落地**（16 篇 §3 目标形态）
tools/            门禁 + 构建助手 + 性能基准
docs/ABI/         ABI 快照    docs/BENCH/  性能基线
txt/XGUI/         设计事实源（00–26 篇，共 27 篇）
txt/研究/         研究资料（Qt / GTK4 / 图形渲染 / 文本输入 四篇）
```

## 当前状态

- **公共头面**（`include/XGUI/`）——**接口先行已全量冻结**（纯 C ABI 面，枚举值即 ABI）
  ⇒ **头的个数以实测为准**（⚠ **本文档不写死**——每批公共面冻结都会漂 ⇒ 写死即自造缺陷）
  ⇒ 复算口径见 `tools/stalenum.py` 的 `measure_public_headers()`（**同一口径只有一处**，
  别处别再抄一份数字）；公共面契约面复算：`python3 tools/abi.py --check`。
- **骨架期桩**（`src/Stubs/`，自动生成；个数以 `tools/gen_stubs.py` 实测为准）：恒返回
  `XG_NOT_IMPLEMENTED`（MILD），**绝不伪成功**；真实实现落地后重跑
  `tools/gen_stubs.py` 即自动摘除
- **ABI 版本**：以公共头 `include/XGUI/XGUI.h` 的版本宏为准（⚠ **本文档不写死**——
  每批公共面冻结 minor 随之升 ⇒ 写死即自造缺陷）
  ⇒ **ABI 快照的条目数以实测为准**（⚠ **本文档不写死**——每批公共面冻结都会漂）
  ⇒ 复算：`python3 tools/abi.py --check`（自报条目数 ＋ 漂移判定 ＋ 当前版本号）；
  基线文件在 `docs/ABI/XGUI_<版本>-abi.txt`（**旧基线文件不留** ⇒ 同一版本名只对应一套 ABI）
- **单元测试 / 契约测试的套件数与断言数**：**以实测为准**（⚠ **本文档不写死**——每次
  新增测试都会漂 ⇒ 写死即自造缺陷）⇒ 复算：跑 `<构建目录>/tests/xgui_unit_tests` 与
  `<构建目录>/tests/xgui_contract_tests`，读其自报的 `suites passed` / `assertions`。
  ★ **断言数只增不减**是进度事实源 ⇒ **引用前必须实跑复核**，不得相信上一轮的抄本。
  （⚠ **数字会漂** ⇒ 引用前**必须实跑复核**；复算命令见本节末尾）
- **ctest 条目数与门禁项数**（⚠ **这两类数字每次新增门禁/测试都会漂** ⇒ 本文档
  **不写死**，一律以**复算命令的自报**为准，见本节末尾）：
  ctest 条目 = 单测 + 契约 + **集成** + **模糊（语料 + 判据自证两条）** + 支持测试
  + ABI + 头自检 + 画廊 + 6 个示例 + 5 个验收器
  + **门禁类条目** + golden 产出/对比；
  门禁类条目 = `tools/gates.py` 编排的**静态门禁**，**编排与 ctest 门禁类逐条一致**
  （由 `tools/selftest.py` 的回归断言「编排 ⇄ ctest 门禁清单逐条一致」机器盯着，
  并带"自证会咬"：抽掉一项编排登记必须被抓出来）
  —— 编排内含 `xgui_gate_examplesnap`（示例层像素黄金快照门禁；其基线是**纯文本 `.snap`**，
  命中 `* text=auto eol=lf` 而**不走 LFS** ⇒ 无 git-lfs 也能入库与判红）、
  `xgui_gate_selftest`（门禁自检/负例验证）、
  `xgui_gate_buildcover`（构建覆盖面：源文件从不被任何目标编译 ⇒ 判红并点名）与
  `xgui_gate_asan` / `xgui_gate_ubsan` / `xgui_gate_tsan_gate`（消毒器旗串落位核验：
  断言消毒器旗真落到**每一条**编译/链接命令；且三档各自带**判别力自检**——故意越界 /
  故意 UB / 故意数据竞争的探针必须**被抓住且退出码非 0** ⇒「探针在跑」与「探针会咬」
  是两件事；跑不了一律 `77`=SKIPPED，**不得**显示成 Failed）
  —— ⚠ 此前是「编排 20 项 vs ctest 门禁类 22 项」⇒"本地跑 `gates.py`"的覆盖面
  **小于** CI 跑 ctest 的覆盖面 ⇒ 本仓硬规则「新增门禁必须三处同步」曾被破；**已闭合**
- **门禁的实测结论**（`python3 tools/gates.py`）：**全绿**，且**至少 1 项如实 SKIPPED**
  （`G-性能` benchgate —— 默认 Debug 构型下**无产出者** ⇒ 需 Release 构型才产出
  `xgui_bench` ⇒ **不得当绿**；`G-快照` golden 的旧空洞**已清偿**：基线以**裸 PNG** 入库
  ⇒ 门禁**真跑**、判红/判绿/跳过三态齐备）；`tools/selftest.py` 自检**全绿**
  （项数以该脚本自报为准）。
  ⚠ **"全绿"本身没有信息量**：静默缺口（目标没编、断言恒真、文件被排除）的表现
  恰恰就是全绿 ⇒ 逐项判别力由 `tools/selftest.py` 的负例自证盯着。
- **构型实测**：**Debug / Release / ASan / UBSan / TSan 五构型的全量读数以实测为准**
  —— ⚠ **本文档不写死会过期的数字**（套件数 / 断言数 / ctest 条目数 / 构型绿数每次新增
  门禁与测试都会漂 ⇒ **写死即自造缺陷**）⇒ 一律用下面的复算命令取：
  - 构型构建与全量：`tools/build_wsl.sh test`（Debug）、`tools/build_wsl.sh build release`
    （Release）、`tools/build_wsl.sh asan` / `ubsan` / `tsan`（三档消毒器），各自
    `ctest --test-dir <构建目录> --output-on-failure`；
  - 套件数 / 断言数：直接跑 `<构建目录>/tests/xgui_unit_tests` 与
    `<构建目录>/tests/xgui_contract_tests`，读其自报的 `suites passed` / `assertions`；
  - ctest 条目数：`ctest --test-dir <构建目录> -N`；门禁项数：`python3 tools/gates.py` 自报；
  - 消毒器命中数：以各档构建的 ctest 输出与消毒器报告为准（**命中必须是 0**）。
  —— **`xgui_gate_golden` 已不再是空洞**：基线以**裸 PNG** 入库（全仓退出 Git LFS）⇒
  门禁真跑，**判红 / 判绿 / 跳过三态齐备**（改渲染必然判红，须走 `snapshot-accept` 重录）。
  —— **`xgui_gate_benchgate` 仍 `SKIPPED(77)`**，**原因是默认 Debug 构型下无产出者**
  （需 Release 构型产出 `xgui_bench`）⇒ **不得当绿**。
  —— **已定位并结构性消除的非确定性失败**（台账 W2 条目，提交 `6319a5d`）：真因**不是
  ASan**，是**并发下的跨进程临时文件冲突**（`xgui_unit` 与 `xgui_contracts` 曾是**同一
  二进制、同一工作目录** ⇒ `ctest -j` 并行时两实例共用固定名临时包；又因框架断言
  **不中断**用例，`CHECK` 之后仍无条件解引用 ⇒ 放大成 SIGSEGV）⇒ 修法＝临时包
  **按进程唯一** ＋ 空指针护栏（**断言一条未减**），后续又把契约测试拆成**独立二进制 ＋
  独立工作目录** ⇒ **根因从结构上消除**（不只靠"文件名带进程号"那一道补丁）
  ⇒ **产品侧无缺陷**。
- 覆盖进度以 `txt/XGUI/14_功能覆盖矩阵.md` 为唯一事实源
  （能力项总数、覆盖率与分档读数**以 14 篇 §11 的工具生成段为准**，
  复算：`python3 tools/coverage.py --check`；**不得手填、不得在别处抄写**）
- ⚠ **计数口径**：公共头数、套件数、断言数**引用前必须实跑复核**，不得相信上一轮的抄本
  （见 `txt/XGUI/16_测试规范.md §7` 的度量纪律）。
  **复算命令**（数字会漂 ⇒ 以实测为准，不以本文档为准）：
  ```bash
  ./build/tests/xgui_unit_tests        | tail -3   # 行为组套件/断言
  ./build/tests/xgui_contract_tests    | tail -3   # 契约组
  ./build/tests/xgui_integration_tests | tail -3   # 集成组
  ctest --test-dir build -N | tail -3               # ctest 条目数
  python3 tools/gates.py | head -8                  # 门禁编排条数
  python3 tools/abi.py --check                      # ABI 条数
  ```

### 门禁一览

| 门 | 内容 |
|---|---|
| G1 构建 | 全预设零告警零错误（`-Werror`） |
| G2 测试 | 全部断言通过（**断言总数只增不减**） |
| G3 lint | 命名/行宽/裸分配/异常/递归/盒式头/Doxygen/公共头 C 纯净性/位打包移位自洽 |
| G4 结构 | 依赖只向下 · 盒式头字段与形状 · include 守卫 · 目录扇出 |
| G5 ABI | 公共头 MACRO/ENUM/STRUCT/FUNC 快照冻结（**条目数以实测为准** ⇒ `python3 tools/abi.py --check`） |
| G6 性能 | Release 构型**同会话 A/B 紧邻配对 12 轮**逐套件比对；**中位比值 < 0.85 且过半轮次超阈**才判红（恰好各半 ⇒ 跳过并列出）；测量不可信（配对比值 MAD > 20%）**显式标注不参与判定**；未测成报 **77（SKIPPED）**，不是绿 |
| G7 内存安全 | ASan/UBSan/TSan（TSan 仅 Linux）—— **旗串落位核验已进编排**（`tools/asan_gate.py`：断言 ASan 旗真落到**每一条**编译/链接命令，探针只配置不编译，跑不了报 77=SKIPPED，不是绿）；**全量消毒器复测**仍是本地专项：`tools/build_wsl.sh asan`（独立构建目录 + 全量重编，分钟级，不适合进每次提交的 ctest） |
| 幽灵 API | 公共头有声明、src 无实现 |
| 死选项 | 选项字段"写了从不读"（含基线机制） |
| 无障碍 | 角色映射与可访问树接口齐备 |
| **接口一致性** | 设计篇标识符可解析 + **同名不同值冲突**（枚举即 ABI） |
| **导出数一致性** | 设计篇声明的「导出函数数」vs 公共头实际导出数（计数口径与 ABI 快照同源） |
| **签名一致性** | 头声明签名 vs 实现定义签名逐条比对 |
| **错误码表序号** | 设计篇错误码表的段/号连续性 |
| **错误码登记** | 公共头错误码 ⇄ 实现侧登记表**双向**对账 |
| **重复定义** | 公共头内同名符号被定义两次 |
| **跨层同名** | 不同层公共头同名同形标识符冲突 |
| **真实实现** | 真实实现 vs 骨架桩（防"头在承诺、实现是空壳"） |
| **文档索引** | 设计篇索引一致性 + 子章节号归属 |
| **分区** | 句柄分区号唯一性（代码 ⇄ 权威表） |
| **覆盖矩阵** | 14 篇状态列统计与表内计数自洽（`tools/coverage.py`，默认即判红） |
| **黄金快照** | 逐像素比对（容差分档；基线缺失如实报 SKIPPED） |
| **公共头自足性** | 每个头单独编译成一个 TU（缺 include 当场暴露） |

## License

Apache-2.0。核心层零第三方运行时依赖，仓库不含第三方专有二进制，可正常公开。
