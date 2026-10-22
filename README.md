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

其它预设：`dev`（-O1 + 断言）/ `debug`（-O0 -g）/ `release`（**-O3 + LTO**）/ `asan` / `ubsan` / `tsan` / `fuzz`。
离线环境可 `-DXGUI_WITH_GTEST=OFF` 关闭 GoogleTest 拉取。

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
tests/            Framework(自研断言/Runner) · Unit · Integration · Golden · Fuzz
tools/            门禁 + 构建助手 + 性能基准
docs/ABI/         ABI 快照    docs/BENCH/  性能基线
txt/XGUI/         设计事实源（00–23 篇）
txt/研究/         研究资料（Qt / GTK4 / 图形渲染 / 文本输入 四篇）
```

## 当前状态

- **公共头 94 个 C 头 + 2 个 C++ 封装头**（`include/XGUI/`）
  ——**接口先行已全量冻结**（纯 C ABI 面，枚举值即 ABI）
- **骨架期桩只剩 10 个**（`src/Stubs/platform_stubs.cpp`，自动生成）：恒返回
  `XG_NOT_IMPLEMENTED`（MILD），**绝不伪成功**；真实实现落地后重跑
  `tools/gen_stubs.py` 即自动摘除
- **ABI 版本 0.5.0**，ABI 快照 **2639 条**
- **单元测试 965 套件 / 62342 断言**
- **ctest 38 项**全绿（单测 + 契约 + 支持测试 + ABI + 头自检 + 画廊 + 6 个示例 + 5 个验收器
  + **20 个门禁条目** + golden 产出/对比）——门禁条目 = `tools/gates.py` 内部的 **19 项**
  **加 1 项示例层像素黄金快照门禁**（`xgui_gate_examplesnap`，E6 新增；其基线是**纯文本
  `.snap`**，命中 `* text=auto eol=lf` 而**不走 LFS** ⇒ 无 git-lfs 也能入库与判红）
- **构型实测**：Debug **37/37** · Release **37/37** · UBSan **36/36**（消毒器命中 0，排除
  benchgate）· ASan 曾 **34/36**
  ⚠ **该非确定性失败已定位并修复**（`6319a5d`）：真因**不是 ASan**，是**并发下的跨进程
  临时文件冲突**——`xgui_unit` 与 `xgui_contracts` 是**同一二进制、同一工作目录** ⇒
  `ctest -j` 并行时两实例共用固定名临时包；又因框架断言**不中断**用例，`CHECK` 之后仍
  无条件解引用 ⇒ 放大成 SIGSEGV。Debug 构型同样 20/20 失败（裸 rc=139），ASan 只是把它
  渲染成可诊断报告。修法＝临时包**按进程唯一** + 空指针护栏，**断言一条未减**
  （`CHECK(` 计数 31→31，隔离树 960 套件/62304 断言逐位相同）⇒ **产品侧无缺陷**。
  ⇒ 负责人独立复核：ASan 构型**并发双跑 20 轮 0/20 失败**（修前实测 20/20 必现）；
  四构型全量复测待机器安静后统一重录
- 覆盖进度以 `txt/XGUI/14_功能覆盖矩阵.md` 为唯一事实源
- ⚠ **计数口径**：公共头数、套件数、断言数**引用前必须实跑复核**，不得相信上一轮的抄本
  （见 `txt/XGUI/16_测试规范.md §7` 的度量纪律）

### 门禁一览

| 门 | 内容 |
|---|---|
| G1 构建 | 全预设零告警零错误（`-Werror`） |
| G2 测试 | 全部断言通过（**断言总数只增不减**） |
| G3 lint | 命名/行宽/裸分配/异常/递归/盒式头/Doxygen/公共头 C 纯净性/位打包移位自洽 |
| G4 结构 | 依赖只向下 · 盒式头字段与形状 · include 守卫 · 目录扇出 |
| G5 ABI | 公共头 MACRO/ENUM/STRUCT/FUNC 快照冻结（2630 条） |
| G6 性能 | Release 构型**同会话 A/B 紧邻配对 12 轮**逐套件比对；**中位比值 < 0.85 且过半轮次超阈**才判红（恰好各半 ⇒ 跳过并列出）；测量不可信（配对比值 MAD > 20%）**显式标注不参与判定**；未测成报 **77（SKIPPED）**，不是绿 |
| G7 内存安全 | ASan/UBSan/TSan（TSan 仅 Linux） |
| 幽灵 API | 公共头有声明、src 无实现 |
| 死选项 | 选项字段"写了从不读"（含基线机制） |
| 无障碍 | 角色映射与可访问树接口齐备 |
| **接口一致性** | 设计篇标识符可解析 + **同名不同值冲突**（枚举即 ABI） |
| **导出数一致性** | 设计篇声明的「导出函数数」vs 公共头实际导出数（计数口径与 ABI 快照同源） |
| **公共头自足性** | 每个头单独编译成一个 TU（缺 include 当场暴露） |

## License

Apache-2.0。核心层零第三方运行时依赖，仓库不含第三方专有二进制，可正常公开。
