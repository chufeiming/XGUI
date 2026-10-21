# 输入法一致性台（IME Conformance Bench）

> **归属**：② 引擎配套工具（`tools/`）——26 篇 §0 的判据：
> **输入 = 引擎自身状态，输出 = 诊断/度量**。
> 它检验引擎，不是展示引擎；它不属于 `examples/`。
>
> IME 是 GUI 内核最难验收的部分——**正确性只在真实输入法下才测得出**，而真实输入法无法进 CI。故本台用"按键序列→期望结果"的黄金对照补位。

## 对标

对标各平台的 IME 调试器

## 输入

按键序列（含 IME 状态、修饰键、死键、RTL）：7 个用例（基本拉丁 / Shift / 空格 / 死键 / 数字 / 中文组合 / 双路径对照）

## 输出

组合串（预编辑）结果 + 提交结果 + 降级路径对照 + **判据级结论表**

## 压到的子系统

L3 文本（BiDi/整形）· L5 输入（IME 会话）· L7 文本控件 · L9 区域设置（插入符策略）

## 判据（三态：PASS / FAIL / UNVERIFIED）

| 判据 id | 判据 | 对应验收标准 |
|---|---|---|
| `FALLBACK_<用例>` | 降级路径（`XgIme_SynthesizeText`）逐字等于黄金期望 | 降级路径 |
| `IME_<用例>` | IME 路径：预编辑逐字一致 + 提交串逐字送达 + 提交后预编辑已清 | 组合串渲染 / IME 契约 |
| `PREEDIT_COMMIT_SEPARATION` | 组合期间退格/取消不删已提交内容 | **预编辑与已提交文本严格分离** |
| `PATH_PARITY` | 降级路径与 IME 路径**逐字一致** | **降级路径逐字一致** |
| `DEAD_KEY_COMPOSITION` | 死键前缀与字母合成为单个预组合字符 | 降级路径（**当前 FAIL，见下**） |
| `RTL_CARET_DIRECTION` | RTL 段落基方向 + 语言插入符策略正确 | **RTL 插入符/选区方向** |
| `PREEDIT_INJECTION_API` | 公共面提供"设置预编辑串"的导出 | **当前 UNVERIFIED（契约缺口）** |
| `EVENT_QUEUE_CONSUMER_API` | 公共面提供"取事件/排空队列"的导出 | **当前 UNVERIFIED（契约缺口）** |

## 用法

```
xgui_ime_check [--out=<报告文件>] [--selftest]
```

- 默认模式：巡检引擎并给出判据级结论（rc 0 = 全通过；**rc 1 = 有判据不满足（引擎缺陷）**；
  **rc 2 = 有判据无法评估（引擎缺能力）**）。
- `--selftest`：检查器自检（**含负例**：降级路径差一个字符 / 提交串期望不符 /
  两路径不一致 / 契约缺口误判 PASS 四处必须被查出）。

## 引擎缺陷与契约缺口（本台实测，见交付报告）

| 项 | 实测结论 | 引擎根因 |
|---|---|---|
| `DEAD_KEY_COMPOSITION` | **FAIL**：降级路径产出 "´e"（3 字节）而非 "é"（2 字节） | `src/Input/IME.cpp` 的 `synthesize()` 对死键只回前缀，不做合成 |
| `PREEDIT_INJECTION_API` | **UNVERIFIED** | 公共 `IME.h` 无"设置预编辑串"导出 ⇒ 平台 IME 后端无公共注入通道 |
| `EVENT_QUEUE_CONSUMER_API` | **UNVERIFIED** | 公共 `Dispatcher.h` 无"取事件/排空队列"导出 ⇒ 宿主取不到 IME 提交事件 |

---

*设计见 `txt/XGUI/26_示例工程设计.md`；实现于 B2 批次（2026-10-21）。*
