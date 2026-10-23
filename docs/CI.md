# 本地常驻流水线（`tools/ci.sh`）

> **一句话**：一条命令把「多构型 × 静态门禁 × 消毒器 × 模糊测试」全部跑完，
> 逐条记 **rc / 耗时 / 读数**，并产出**机器可读**的摘要（JSON + key=value）。
>
> **事实源**：一次跑的**唯一读数出处**是那份摘要
> （`build/ci-summary-<UTC 时间戳>.json` / `.txt`）。
> **本文只写「口径与用法」，不写会过期的数字**（套件数 / 断言数 / 条目数 / 耗时）
> ——那些数字以摘要文件为准，复算命令见 §8。
>
> **设计事实源**：AGENTS.md §2（构建与测试）、§3.3（测量纪律）、§3.5（并行开发）、
> §6（已登记的门禁空洞）；`txt/XGUI/01_工程与代码规范.md` §2（门禁清单）；
> `txt/XGUI/14_功能覆盖矩阵.md` §10（「消毒器常驻」「模糊测试常驻」两行）。

---

## 1. 为什么需要它

本仓**无远端、无 CI**（AGENTS.md §6 已登记为空洞）⇒ "每次提交必须全绿"这条硬规则
过去只由**散开的两条命令**落实：

| 命令 | 覆盖 | 缺口 |
|---|---|---|
| `python3 tools/gates.py` | 静态门禁编排（含自检） | **不跑**测试套件、**不跑**消毒器构型、**不跑**模糊层 |
| `ctest` | 单元 / 集成 / 黄金 / 门禁条目 | **不跑** Release 构型、**不跑**三档消毒器、**不跑**A/B 性能口径 |

⇒ **没有任何一条命令能跑出完整画面** ⇒ "全绿"这件事**不可复核、不可归档、不可审计**。
⇒ 本脚本把两者合成**一条命令**，并把结论落成**机器可读**的摘要（以后接 CI 时直接消费）。

**它不新增任何判据**：所有绿/红结论都来自**既有的**门禁与**既有的**测试退出码；
本脚本只负责**编排、计时、分类、汇总**（见 §3）。

---

## 2. 一条命令

```bash
# 全量（推荐从 WSL 侧跑：Windows 侧没有可用的 g++/clang++）
wsl -e bash /mnt/e/MiniMax/XGUI/tools/ci.sh

# 只跑其中几步（`iso_export` 是其余步骤的前提，别把它排除在外）
wsl -e bash /mnt/e/MiniMax/XGUI/tools/ci.sh --steps=iso_export,abi_check,coverage_check

# 阳性对照：故意让其中一步失败（见 §7）
wsl -e bash /mnt/e/MiniMax/XGUI/tools/ci.sh --steps=gates_static,abi_check \
     --inject-fail=gates_static

# 保留隔离树（默认跑完即删）
wsl -e bash /mnt/e/MiniMax/XGUI/tools/ci.sh --keep-iso
```

### 2.1 参数

| 参数 | 默认 | 含义 |
|---|---|---|
| `--iso-root=DIR` | `/var/tmp/xgui` | 隔离树的临时根。**必须是本地盘**：`/tmp` 是 16G tmpfs，别的项目常年占满 ⇒ gcc 报 `No space left on device` ⇒ **假失败** |
| `--log-dir=DIR` | `build/logs/w_y2` | 每步的完整日志与清单落点 |
| `--summary-dir=DIR` | `build` | 摘要（JSON / TXT）落点 |
| `--jobs=N` | `8` | 构建并发度（**构型之间恒为串行**：三档消毒器构建很重，并行会把机器打满） |
| `--steps=LIST` | 全量 | 逗号分隔的步骤名；未列出的步骤记为 `NOT_RUN`（**不是**绿、**不是**跳过）。⚠ `iso_export` 是其余步骤的前提：排除它 ⇒ 隔离树不会导出 ⇒ 其余步骤全部因"所需产物缺失"记为阻塞（判不了） |
| `--inject-fail=STEP` | 无 | **阳性对照**：把该步换成"跑一个不存在的门禁脚本" ⇒ 该步必须判红 |
| `--keep-iso` | 关 | 跑完保留隔离树 |

### 2.2 退出码（三态）

| rc | 含义 | 判据 |
|---|---|---|
| `0` | **全绿** | 每步 rc=0，**且零跳过** |
| `1` | **有步骤判红** | 至少一步 rc ∉ {0, 77, 124} |
| `77` | **有步骤判不了** | 无红，但至少一步 rc=77 / 124 / 因所需产物缺失而阻塞 |
| `2` | **用法 / 环境错误** | 缺 `git`/`cmake`/`ninja`/`python3`/`tar`/`ctest` 等 ⇒ **跑不了**，不是判红 |

> ⚠ **77 不是绿**：`77` 是 ctest 的 SKIP 语义（"门禁如实登记自己跑不了"）。
> 本流水线把它归类为**判不了**，单列统计，**不进绿**；整条流水线的退出码因此
> **不会**是 0（除非真的零跳过）——这与 AGENTS.md §3.3「静默缺口的表现恰恰是全绿」
> 同源。

---

## 3. 步骤清单与口径

> 步骤名可用 `--steps=` 选取。**顺序 = 依赖顺序**：先构建，后测试，最后静态门禁。

| 步骤 | 做什么 | 绿/红/判不了由谁判定 |
|---|---|---|
| `iso_export` | `git archive HEAD` 导出**隔离树**；校验无 `.git` | 导出失败 ⇒ 判红；其余步骤随之**阻塞** |
| `debug_build` | 隔离树的 **Debug** 构型：configure + 全量编译 | `cmake` 退出码 |
| `release_build` | 隔离树的 **Release** 构型（`build-release`） | 同上 |
| `asan_build` | 隔离树的 **ASan** 构型（`build/asan`） | 同上 |
| `ubsan_build` | 隔离树的 **UBSan** 构型（`build/ubsan`） | 同上 |
| `tsan_build` | 隔离树的 **TSan** 构型（`build/tsan`） | 同上 |
| `debug_ctest` | Debug 树**全量 ctest**（含所有门禁条目、黄金快照、示例快照、模糊条目） | `ctest` 退出码（条目级 SKIP 由 ctest 的 `SKIP_RETURN_CODE 77` 语义承担） |
| `release_ctest` | Release 树全量 ctest | 同上 |
| `asan_ctest` / `ubsan_ctest` / `tsan_ctest` | 三档消毒器构型的**全量测试套件** | `ctest` 退出码 |
| `asan_scan` / `ubsan_scan` / `tsan_scan` | **扫描消毒器报告**：命中数必须为 0 | 命中 > 0 ⇒ 判红；模式集**照抄** `tools/watch_san.sh`（三档各自一套），**未新增阈值** |
| `fuzz_corpus` | `xgui_fuzz`（语料模式） | `ctest` 退出码 |
| `fuzz_selfcheck` | `xgui_fuzz_selfcheck`（判据自证模式） | 同上 |
| `gates_static` | `python3 tools/gates.py`（静态门禁编排） | 编排退出码（其内部条目级 SKIP 由编排自己打印 `=> SKIPPED`） |
| `gates_selftest` | `python3 tools/selftest.py`（门禁自检：每个门禁都必须**能判红**） | 退出码 |
| `abi_check` | `python3 tools/abi.py --check`（ABI 零漂移） | 退出码 |
| `coverage_check` | `python3 tools/coverage.py --check`（覆盖矩阵自洽） | 退出码 |
| `benchgate` | `python3 tools/benchgate.py --check --bench-binary <Release 产出者>` | 退出码 |

### 3.1 两条必须知道的口径细节

**① 消毒器构型的 ctest 排除静态门禁条目**（`-E '^(xgui_gate_|xgui_abi_check)'`）：
`xgui_gate_ubsan_gate.py` 的 L0 判别力自检会**故意**触发一次 UB，并把探针输出
（`runtime error:` 行）打印到自己的 stdout ⇒ 若把它算进"消毒器报告命中数"，
**每次跑都会得到假阳性**。⇒ 扫描只针对**真实测试可执行文件**的输出，
与 `tools/ubsan_gate.py` 的 L3 层同一口径（它也只扫测试可执行文件）。

**② `benchgate` 显式喂 Release 产出者**：`benchgate.py` 找不到 **release 构型**的
`xgui_bench` 时返回 77（"已登记的门禁空洞"）⇒ 流水线先建 Release 构型，再把
产出者路径显式传进去，避免"Debug 下无产出者"把门禁**打成判不了**。

### 3.2 阻塞（不是判红，也不是通过）

某步**所需产物缺失**时（例如对应的构型没建出来），本步**跑不了** ⇒ 记为 `BLOCKED`
⇒ 判定归类为**判不了**，并带一条 caveat 说明缺哪个产物。

⚠ **闸门看的是"能不能跑"，不是"前置步骤红不红"**：只要产物在，本步就照跑，
让它**自报结论**（例如 `benchgate` 在没有 Release 产出者时会**自己**返回 77）。
⇒ 这样"中途失败也要继续跑完其余可跑的步骤"是字面成立的，
也不会把"能跑但会红"的步骤挡成"判不了"（那会把真缺陷藏起来）。

---

## 4. 三态：绿 / 判红 / 判不了

| 判定 | 触发 | 读法 |
|---|---|---|
| **GREEN** | rc = 0 | 这一步**真的**跑了且通过 |
| **RED** | rc ∉ {0, 77, 124} | 这一步跑了且**失败** ⇒ 必须处理 |
| **SKIPPED** | rc = 77 | 这一步**如实报告自己跑不了**（基线未生成、环境未就绪、门禁主动跳过）⇒ **不得视为通过** |
| **SKIPPED** | rc = 124 | 这一步**超时** ⇒ 判不了（不是判红，也不是通过） |
| **SKIPPED** | 前置阻塞 | 前置判红 ⇒ 本步没跑 ⇒ 判不了 |
| **NOT_RUN** | 不在 `--steps` 里 | 本次**没打算跑**它（不算绿，也不算跳过） |

> ⚠ **"全绿"本身没有信息量**：静默缺口（目标没编、断言恒真、文件被排除）的表现
> 恰恰是全绿。本流水线的对策是**三态分离 + 显式 caveat**：门禁**自报**的
> "零判定""没有汇总行""消毒器命中"等，一律进摘要的 `caveats`，即使退出码是 0。

---

## 5. 摘要格式

一次跑产出两份（同名不同扩展名）：

* `build/ci-summary-<UTC 时间戳>.json` —— 给程序读；
* `build/ci-summary-<UTC 时间戳>.txt` —— 给 shell / 简单脚本读，**一行一个 `键=值`**。

### 5.1 JSON 骨架

```jsonc
{
  "schema": "xgui-ci-summary/1",
  "generated_utc": "<UTC 时间戳>",
  "meta": { "head_sha": "<commit>", "iso_dir": "<隔离树路径>", "iso_source": "git archive HEAD", ... },
  "status": "GREEN | GREEN_WITH_SKIPS | RED",
  "exit_code": "<整条流水线的退出码>",
  "totals": { "green": "<数>", "red": "<数>", "skipped": "<数>", "blocked": "<数>", "not_run": "<数>", "total": "<数>" },
  "steps": [
    {
      "name": "asan_scan",
      "status": "RUN",
      "rc": "<该步退出码>",
      "verdict": "GREEN | RED | SKIPPED | NOT_RUN",
      "duration_s": "<秒>",
      "log": "<该步完整日志路径>",
      "readings": { "hits": "<消毒器报告命中数>" },
      "caveats": []
    }
  ]
}
```

### 5.2 key=value 文本骨架

```
schema=xgui-ci-summary/1
status=GREEN
exit_code=<整条流水线的退出码>
totals.green=<数>            # 数字以本次实测为准
step.asan_scan.rc=<该步退出码>
step.asan_scan.verdict=GREEN
step.asan_scan.readings.hits=<消毒器报告命中数>
```

### 5.3 怎么消费（示例）

```bash
# 取整条流水线的退出码（脚本自己也会打印）
python3 - <<'PY'
import json, glob
p = sorted(glob.glob("build/ci-summary-*.json"))[-1]
d = json.load(open(p, encoding="utf-8"))
print(d["status"], d["exit_code"], d["totals"])
for s in d["steps"]:
    if s["verdict"] != "GREEN":
        print(s["name"], s["rc"], s["verdict"], s["caveats"])
PY
```

---

## 6. 隔离纪律（为什么不在主树上构建）

AGENTS.md §3.5：并行期**主树可能处于半成品态**（别人正在改）⇒ 中途的验证一律在
**隔离副本**里做。

| 纪律 | 本流水线的落实 |
|---|---|
| 绝不在主树上 `cmake -S` | 构建源目录恒为隔离树；脚本内 `guard_not_main_tree()` **强制**（越界 ⇒ rc=2） |
| 隔离副本从 `git archive HEAD` 导出 | `iso_export` 步骤；导出后校验**没有 `.git`**（隔离证据写进摘要 `iso_has_git=0`） |
| 隔离构建目录以 `build/` 或 `build-` 前缀 | `guard_build_dir()` 强制；实际用 `build/`、`build/asan`、`build/ubsan`、`build/tsan`、`build-release` |
| 临时根用本地盘 | `/var/tmp/xgui`（`/tmp` 是 16G tmpfs 且常被别的项目占满 ⇒ 假失败） |
| 构型之间**串行** | 三档消毒器构建很重 ⇒ 流水线恒串行，只在**单构型内部**用 `-j` |

> ⚠ **流水线判定的是 `HEAD` 的快照**（`git archive HEAD`），**不是**工作区的在途状态。
> 这正是它要的语义："这次提交是否全绿"。工作区里尚未提交的东西不在判定范围内。

---

## 7. 阳性对照（怎么证明这条流水线会红）

判据自身必须**能判红**。本流水线内置一个注入点：

```bash
wsl -e bash .../tools/ci.sh --steps=gates_static,abi_check --inject-fail=gates_static
```

被注入的步骤会**故意**去跑一个**不存在的门禁脚本** ⇒ 该步 rc 非 0 ⇒ 摘要里该步
`verdict=RED`，**整条流水线的退出码非 0**——即使后面的步骤全绿。
（若实现写成"一错全错"或"只看最后一步"，这条对照就会当场变红。）

---

## 8. 复算命令

| 想复算什么 | 命令 |
|---|---|
| 重跑整条流水线 | `wsl -e bash /mnt/e/MiniMax/XGUI/tools/ci.sh` |
| 重跑其中一步 | `wsl -e bash .../tools/ci.sh --steps=<步骤名> --keep-iso` |
| 看某步的完整日志 | `tail -n 200 build/logs/w_y2/<时间戳>-<步骤名>.log` |
| 看某步的读数 | `cat build/logs/w_y2/<时间戳>-<步骤名>.readings`（JSON） |
| 重算摘要 | `python3 tools/ci/summarize.py --manifest build/logs/w_y2/manifest-*.tsv --json a.json --text a.txt` |
| 单独重跑某个门禁 | `python3 tools/gates.py` / `python3 tools/abi.py --check` / `python3 tools/coverage.py --check` / `python3 tools/selftest.py` |

> **数字纪律**：套件数 / 断言数 / 门禁条目数 / 耗时**一律以摘要文件为准**，
> 引用前先跑上面的复算命令——**不要把某一次的读数写进文档正文**。

---

## 9. 已登记的空洞与限制（如实登记，不得当绿）

| 项 | 现状 | 说明 |
|---|---|---|
| 仓库无远端、无 CI | **仍为空洞** | 本脚本是**本地流水线**，不是 CI；接 CI 需要先有远端（**不在本脚本职责内**） |
| `XGUI_WITH_GTEST` | **无效开关** | 仓内无拉取逻辑 ⇒ 流水线恒传 `-DXGUI_WITH_GTEST=OFF`（与既有构建脚本同口径） |
| 性能门禁的 A/B 口径 | 隔离树**没有 `.git`** ⇒ `benchgate` 走**降级口径**（与库内基线比） | 需要 A/B 时，在**有 git 历史的检出**里跑 `python3 tools/benchgate.py --check --bench-binary <Release 产出者>`；摘要里 `bench_zero_verdicts=1` ⇒ 该步**未对任何套件作出判定**（caveat 会写明） |
| **Release 构型在 HEAD 上编译不过** | **本次实测判红**（`release_build` rc≠0 ⇒ `release_ctest` 级联判红 ⇒ `benchgate` 判不了） | `-O3` 下 `tests/Fuzz/Common/FuzzCorpus.cpp`（`MakeRawScanlines`）触发 GCC 的 `-Wstringop-overflow=` 诊断，而本仓编译旗带 `-Werror` ⇒ 构型失败 ⇒ **G6 的产出者建不出来**。这是**产品缺陷**（不是流水线的锅）：归属 `tests/**`，修法与派工由负责人裁定。复算：`wsl -e bash tools/build_wsl.sh build release` |
| 磁盘与 tmpfs | `/tmp` 常被别的项目占满 | 临时根固定在 `/var/tmp/xgui`；隔离树跑完即删（`--keep-iso` 可保留） |
| 新增目录 `tools/ci/` | **待登记** | 本批次新增目录（流水线辅助脚本：`readings.py` 读数提取、`summarize.py` 摘要生成）⇒ 按 AGENTS.md 的目录树纪律，需在设计资料登记 |

---

## 10. 目录与文件

| 路径 | 角色 |
|---|---|
| `tools/ci.sh` | 流水线本体（编排 / 计时 / 分类 / 汇总） |
| `tools/ci/readings.py` | 日志 → 读数（**不判定**） |
| `tools/ci/summarize.py` | 步骤清单 → 摘要（JSON + key=value） |
| `build/logs/w_y2/<时间戳>-<步骤名>.log` | 每步的完整输出（**带时间戳 ⇒ 多次跑不互相覆盖**） |
| `build/logs/w_y2/<时间戳>-<步骤名>.readings` | 每步的读数（JSON） |
| `build/logs/w_y2/manifest-<时间戳>.tsv` | 步骤清单（摘要的输入） |
| `build/logs/w_y2/ci-run-<时间戳>.log` | 本次运行的过程日志 |
| `build/ci-summary-<时间戳>.json` / `.txt` | 摘要 |
