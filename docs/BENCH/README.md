# 性能基线（Performance Baseline）

> **事实源**：`docs/BENCH/current-bench.txt`（`release` 构型实测值）。
> 引用任何性能数字前**必须**先跑一次基准复核——目标值（13 篇 §7）**不是**实测值。
>
> **门禁**：`G6` = `python3 tools/benchgate.py --check`（回退 > 15% 判红），
> 由 `tools/gates.py` 统一编排。

---

## 1. 为什么基线必须入库并机器比对

人眼比不出 8% 的回退（13 篇 §2 纪律 6）。性能声明必须落成
**可复现的基准 + 明确的测试条件 + 多次采样**，否则"XGUI 比 Qt 快"只是宣传语。

---

## 2. 录制基线

```bash
# 1) 在 release 构型下构建（-O1 与 -O3 的耗时差可达数倍，Dev 构型的数据不可作基线）
cmake --preset release && cmake --build build-release

# 2) 录制基线（逐套件写入 docs/BENCH/current-bench.txt）
python3 tools/benchgate.py --record
```

**录制纪律**：

- 必须是 `release` 构型（13 篇纪律 1）。
- 录制机器应**安静**（无并行构建、无编译任务）——离散度超阈的套件会被标为
  "不可信"，那样等于没录。
- 新增套件后需**重录基线**：基线里没有的套件在本轮**不参与判定**，
  并在报告里显式列为"新增，跳过本轮判定"（不是通过）。

---

## 3. 比对与判红（G6）

```bash
python3 tools/benchgate.py --check
```

判定规则（13 篇 §4）：

```
基线：docs/BENCH/current-bench.txt（release 构型）
判定：逐套件比对，**回退 > 15% 即判红**
抗噪：每套件采样 N=7 次取 min；套件自身离散度 > 5% 时该套件本轮**不参与判定**
      （但会在报告里标注为"噪声过大"，不允许静默跳过）
```

> **为何是 15%**：低于此值无法与测量噪声可靠区分；高于此值则允许明显的性能
> 劣化长期存在，累积到用户能感知的程度才被发现。
>
> **为何方差过大要"不参与判定"而不是"放宽阈值"**：放宽阈值等于允许劣化无限
> 累积。正确做法是**先修测量**（缩短用例、加预热、隔离进程），修不好就明确
> 标注该套件不可信——**让噪声可见，比让噪声隐形安全**。

**基线取值 = 多次采样的 min**（不是平均）：GUI 性能关心"流畅帧的下限"
（用户感知的是最坏帧），平均值会被调度噪声污染。

---

## 4. 基准套件清单

### 4.1 已落地（`tools/Bench/Main.cpp`）

| 套件 | 测什么 | 对应 13 篇 §3 |
|---|---|---|
| `core_handle_roundtrip` | 句柄编解码（slot/gen/partition 位拆装） | — （L0 底座） |
| `core_status_lookup` | 错误码分段与文本查表 | — （L0 底座） |
| `core_arena_alloc` | Arena 分配 | — （L0 底座） |
| `core_arena_alloc_reset` | **Arena 帧级临时数据**（alloc ×N → reset）：L2/L4 的承重路径 | `bench_raster_cpu` 的分配侧 |
| `core_mem_alloc_free` | 通用堆分配/释放（注入分配器路径） | — （L0 底座） |
| `core_mem_realloc` | **缓冲增长**（realloc）：L2/L4 的图像/命令/轮廓缓冲 | `bench_paint` 的缓冲侧 |
| `core_diag_emit` | **诊断输出**：引擎配套工具的输入流 | — （工具侧） |
| `core_thread_current` | 线程 id 查询 | — （L0 底座） |

### 4.2 已登记但**尚未落地**（跳过并带原因）

L2 绘制与 L4 渲染目前只有骨架桩（`src/Stubs` 下的桩一律返回
`XG_NOT_IMPLEMENTED`），**测桩没有意义**（桩的耗时是桩的耗时，不是引擎的
耗时）。但套件清单必须**先登记、后实现**：只登记已实现的套件，会让
"这个套件退化了"与"这个套件从没存在过"无法区分——而两者都是回归。

| 套件 | 跳过原因（会出现在基准输出里） |
|---|---|
| `bench_draw_primitive` | L2 绘制原语（画刷/路径/混合/抗锯齿）尚未落地 |
| `bench_paint` | L4 绘制命令录制尚未落地（render 层仅骨架桩） |
| `bench_raster_cpu` | L4 CPU 光栅尚未落地（且无离屏表面可出像素） |

> 跳过行以 `#   SKIP: <套件> — <原因>` 出现在报告里，**原因必填**；
> 门禁比对（`benchgate.py`）只解析数据行，注释行不会被误当成测量值——
> **不产生假数字**。

---

## 5. 基准框架的纪律（`tools/Bench/`）

| 纪律 | 实现 |
|---|---|
| 采样取 **min** | `xgbench::Sample()` 取多次采样的最小值（`Timing::minNs`） |
| **预热必做** | 前 2 轮不计入（冷缓存会把 min 拉高，"基准很慢"的错误结论） |
| **离散度必须被报告** | `(max-min)/min > 5%` ⇒ 该套件标 `trusted=NO`，本轮不参与判定，但**显式可见** |
| **基准代码与产品代码同源** | 套件直接调用 `xgui` 公共 API，不另写"演示实现" |
| **每套件独立进程** | 由 `benchgate.py` 以独立进程运行 `xgui_bench` |
| **退出码恒为 0** | 回归判定由 `benchgate.py` 负责；基准进程自己判红会把本机噪声误当回归 |

新增套件的流程：
1. 在 `tools/Bench/Main.cpp` 里写载荷（必须走真实产品路径）；
2. `xgbench::Register("名字", &bench函数, 迭代数)`；
3. 通知负责人**重录基线**（`python3 tools/benchgate.py --record`）——
   否则新套件在基线缺失期间不参与判定。

---

## 6. 引用数字的纪律

- **实测值以 `docs/BENCH/current-bench.txt` 为唯一事实源**；13 篇 §7 的表是
  **目标值**，不是实测值。
- 引用任何计数值/性能值前**必须先跑一次基准复核**（XK 的 README 里就有
  "引用过期计数"的血泪教训，此处固化为规范）。
- 引用时须写明**测试条件**（分辨率/DPI/控件数/后端/机器/构型）——
  不可比的数字应当拒绝引用，而不是加个"约"字。

---

## 7. 相关文档

- 工具总索引：[`../../tools/devtools/README.md`](../../tools/devtools/README.md)
- 黄金快照门禁：[`../../tools/devtools/golden/README.md`](../../tools/devtools/golden/README.md)
- 设计事实源：`txt/XGUI/13_性能基准与验收.md`（基准六条纪律 + G6 判定规则）、
  `txt/XGUI/16_测试规范.md` §2（L1–L6 测试金字塔）
