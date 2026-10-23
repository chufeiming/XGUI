# 黄金快照门禁（Golden Snapshot Gate）

> **归属**：② 引擎配套工具（`tools/`）——26 篇 §0 的判据：
> **输入 = 引擎自身状态，输出 = 诊断/度量**。
> 它检验引擎，不是展示引擎；它不属于 `examples/`。
>
> **它是引擎护城河的一部分**：护城河不是"今天画得好"，而是"**长期不劣化**"，
> 而"长期不劣化"只能靠**回归网**兑现。16 篇把"黄金快照"列为 L5 测试层，
> 26 篇 §6 把"每个示例在离屏表面上渲染 → PNG → 与基线逐像素比对"列为
> **工程义务**。本门禁就是那条义务的执行器。

---

## 1. 判据

| 项 | 内容 |
|---|---|
| **输入** | 基线 PNG（入库，`tests/Golden/<场景>.png`）× 当前渲染 PNG（离屏表面产出） |
| **输出** | 逐像素**差异统计**（差异像素数 / 最大通道差 / 差异分布直方图 / 差异像素样例）+ 判定（PASS / FAIL / SKIPPED） |
| **判红条件** | 超出**场景显式声明**的容差档位，或尺寸不一致，或 PNG 读回失败 |
| **门禁登记** | `tools/gates.py` 的 `G-快照`（`python3 tools/golden.py --check`） |
| **自测** | `tests/Golden/GoldenTest.cpp`（ctest 条目 `xgui_golden`） |

**不只报"通过/失败"**：只报二值结论的门禁没有诊断价值——差异统计才是定位
问题的依据（差在哪个像素、差多少、分布是零星还是成片）。

---

## 2. 容差分档（固定三档，**不得为了绿而放宽**）

档位由**场景在清单里显式声明**，**不是**比对时临时放宽。
"先看差异再挑档"等于把回归变成"符合新基线"（16 篇 §2）。

| 档位 | 每通道容差 | 色序差异 | 适用场景 | 为什么是这个数 |
|---|---|---|---|---|
| `none` | ±0 | 不允许 | 矩形/文本/图标等**无抗锯齿**的场景 | 无 AA ⇒ 理论上必须逐位相同；任何差异都是缺陷 |
| `gray-aa` | ±1 | 不允许 | **灰度抗锯齿**的边缘像素 | 灰度 AA 的覆盖率量化误差是 1 级灰阶（1/255） |
| `subpixel-aa` | ±2 | **允许**（R/B 互换） | **子像素抗锯齿**（ClearType 类） | 子像素渲染的通道序在不同平台/驱动上会翻转；色度方向的量化误差可达 2 级 |

> **为什么色序差异只在 `subpixel-aa` 档允许**：R/B 互换在无 AA 场景是**真实缺陷**
> （通道写反了），在子像素 AA 场景是**平台差异**。把两者混为一谈，等于用
> "平台差异"掩盖"通道写反"。
>
> **为什么不设更宽的档位**：容差一旦可以临时放宽，基线就失去意义——
> 任何回归都能被"调宽容差"洗白。要放宽，必须**改档位声明并走基线评审**
> （16 篇 §2 的 `snapshot-accept` 标签）。

---

## 3. 用法

```bash
# 首次生成基线（把当前渲染**字节级复制**为基线，不重新编码）
python3 tools/golden.py --record

# 门禁比对（判红返回 1）
python3 tools/golden.py --check

# 只报告差异统计，**不判红**（本地排查用）
python3 tools/golden.py --report

# 单对文件模式（临时比对两张图）
python3 tools/golden.py --check --baseline a.png --current b.png --tolerance gray-aa

# 读回某个像素的 RGBA（排查渲染差异用）
python3 tools/golden.py --dump-pixel 2,1 --current a.png
```

退出码：`0` = 通过（或如实 SKIPPED）、`1` = 判红、`2` = 用法错误。

### 判定语义

| verdict | 含义 | 退出码 |
|---|---|---|
| `PASS` | 差异在档位容差内 | 0 |
| `FAIL` | 有像素超出容差 | 1 |
| `SIZE-MISMATCH` | 基线与当前尺寸不同（报告两个尺寸） | 1 |
| `ERROR` | PNG 读回失败 / 当前渲染缺失 | 1 |
| `SKIPPED` | **判不了**：基线缺失 / 基线是 LFS 指针 / **产出者未构建**（环境未就绪）/ 清单为空 | **77**（清单模式，ctest 的 SKIP 码）；单对文件模式 0，但输出带 `SKIPPED` 字样 |
| `RECORDED` | `--record` 已写入基线 | 0 |

> **SKIPPED 不是通过**：清单模式返回 **77**（ctest 的 SKIP 码）⇒ ctest 显示
> "Skipped" 而**不是** "Passed"——返回 0 就是 **SKIPPED 冒充通过**（本仓明令
> 禁止的假绿）。单对文件模式返回 0，但输出里带 `SKIPPED` 字样。
> **"跑不了" ≠ "判红"**：产出者未构建 / 基线缺失 / 基线是 LFS 指针 ⇒ 报 77
> （环境未就绪）；而"产出者**跑起来了**却失败"（非零退出码 / 产出物缺失 /
> 超时）⇒ 才是判红（那是产品侧的问题）。

---

## 4. 场景清单（`tests/Golden/manifest.txt`）

制表符分隔的四列：

```
name <TAB> tolerance <TAB> baseline <TAB> current
```

| 列 | 含义 |
|---|---|
| `name` | 场景名（默认文件名 `<name>.png`） |
| `tolerance` | 容差档位（`none` / `gray-aa` / `subpixel-aa`） |
| `baseline` | 基线 PNG 路径（相对清单目录；`-` 或留空 = 默认 `<name>.png`） |
| `current` | 当前渲染 PNG 路径（相对清单目录；`-` 或留空 = 默认 `<构建目录>/golden/<name>.png`，可用环境变量 `XGUI_GOLDEN_CURRENT_DIR` 覆盖构建目录） |

> **清单里登记的场景 = 必须有基线**：登记即承诺，缺基线会报 SKIPPED 提醒。
> 场景清单**已非空**：`drawbench`（`tools/drawbench` 产出，容差档 `none`），
> 其基线 `tests/Golden/drawbench.png` **已入库**⇒ 门禁在**任何能构建本仓的机器**
> 上都能真跑（不再因基线是 LFS 指针而恒暗）。

---

## 5. 基线纪律

- **基线是"当前正确行为"的记录**，不是"期望的样子"。随手更新基线等于把回归
  变成"符合新基线"（16 篇 §2）。
- **基线变更须走 `snapshot-accept` 标签**：审查者必须能看出基线差异是
  **预期改进**还是**意外退化**。
- **基线文件不走 Git LFS**（`.gitattributes` 里黄金基线路径显式取消 LFS 过滤器：
  `-filter -diff -merge -text`）：门禁必须能在**任何能构建本仓的机器**上跑，
  不能依赖"机器上恰好装了 git-lfs"——否则基线被检出成 LFS 指针，门禁恒暗
  （SKIPPED），恒暗与"全绿"一样不携带任何信息。其余二进制资产（字体/模型等）
  **继续走 LFS**。
- 快照属**平台/字体/驱动敏感**资产：换字体、换驱动、换 DPI 标度后，
  必须**重录基线并走评审**，否则门禁会持续判红（那是正确行为，不是误报）。

---

## 6. PNG 口径（全仓只有一份实现）

- **唯一的 PNG 产出者是引擎自己的 `examples/Support/ImageIO.*`**（自研
  inflate/deflate，**无 zlib 依赖**）。`--record` 只做**字节级复制**，不重新编码。
- `tools/golden.py` 的读回是 ImageIO 解码子集（8 位、非隔行、色彩类型
  0/2/3/4/6）的**只读镜像**；两者的一致性由 `tests/Golden/GoldenTest.cpp`
  用**引擎写出的 PNG** 交叉验证（不是靠"两边各写各的"蒙混）。
- 解码限额前置：尺寸超限直接拒绝，防止"声明 1e9×1e9 的 PNG"在校验前 OOM
  （12 篇 §2.2 / 13 篇 §5 图像对抗）。

---

## 7. 自测（`tests/Golden/GoldenTest.cpp`，ctest 条目 `xgui_golden`）

夹具由**引擎自己的 PNG 编码器**产出，比对由 `tools/golden.py` 执行，
于是一份夹具同时验证"比对器判定语义"与"PNG 读回/写出一致"。

| 用例 | 断言 |
|---|---|
| `IdenticalImagesPass` | 同一张图两次编码 → 必须绿 |
| `SinglePixelDeltaPassesGrayAa` | 单像素差 1 → `gray-aa` 档必须绿 |
| `ColorSwapPassesOnlyInSubpixelTier` | R/B 互换 → `subpixel-aa` 档必须绿，**且必须报出色序差异数** |
| `SinglePixelDeltaFailsExactTier` | 单像素差 1 → `none` 档**必须红**（并报差异数与最大通道差） |
| `SizeMismatchFailsAndReportsSize` | 尺寸不同 → **必须红**，且必须报出两个尺寸 |
| `ColorSwapFailsInGrayAaTier` | R/B 互换 → `gray-aa` 档**必须红**（档位不可临时放宽） |
| `RecordCreatesMissingBaseline` | `--record` 必须落盘且**逐字节**等于当前渲染，随后比对必须绿 |
| `MissingBaselineIsSkippedNotGreen` | 基线缺失 → 退出码 0 但输出必须带 `SKIPPED` 与"基线尚未生成" |
| `DumpPixelMatchesEngineEncodedValue` | 读回的像素值必须与引擎编码的**绝对值**一致 |

> **没有 Python 解释器时**该 ctest 条目返回 77 = **SKIPPED**（ctest 显示
> "Skipped"），**不是**通过——门禁纪律同款。

---

## 8. 相关文档

- 工具总索引：[`../README.md`](../README.md)
- 性能基线：[`../../../docs/BENCH/README.md`](../../../docs/BENCH/README.md)
- 设计事实源：`txt/XGUI/16_测试规范.md` §2（L5 黄金快照）、
  `txt/XGUI/26_示例工程设计.md` §6（工程义务接入）
