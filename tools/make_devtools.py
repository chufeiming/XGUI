#!/usr/bin/env python3
"""XGUI — 建立 tools/ 下 7 个引擎配套工具的目录与说明。

工具的判据（26 篇 §0）：**输入 = 引擎自身状态，输出 = 诊断/度量**。
它们是"检验引擎"的工具，不是"演示软件"，故归 tools/ 而非 examples/。
"""
import io
import os

ROOT = "/mnt/e/MiniMax/XGUI/tools"

TOOLS = {
    "gallery": {
        "title": "控件自检台",
        "en": "Widget Gallery / Self-check",
        "bench": "对标 Qt Widgets Gallery、GTK Demo",
        "input": "控件清单 × 交互状态（hover/active/focus/disabled）+ 主题 + DPI",
        "output": "控件外观矩阵大图（黄金快照）+ 可访问树转储 + 缺语义清单",
        "subsystems": "L0 句柄表 · L2 绘制 · L3 文本度量 · L6 布局 · L7 控件/样式/a11y",
        "accept": [
            "每个控件的每个交互状态都有快照（笛卡尔积自动生成，不手写）",
            "可访问树与可视树**一一对应**：可视但无语义的节点数为 0",
            "主题切换（亮/暗/高对比）与 DPI 变化各有快照变体",
        ],
        "note": "**它检验的是引擎，不是展示引擎。** 它的用户是引擎开发者，"
                "输出是\"哪些控件缺了 a11y 语义 / 哪些状态画错了\"。",
    },
    "layoutlab": {
        "title": "约束图调试器",
        "en": "Constraint Graph Inspector",
        "bench": "对标 Chrome DevTools 的 Flexbox/Grid 调试器",
        "input": "约束图（ConstraintSet，可序列化）",
        "output": "求解结果 + 冲突诊断 + 迭代轨迹 + 未满足的软约束列表",
        "subsystems": "L0 诊断 · L2 几何 · L6 约束图求解",
        "accept": [
            "约束图快照进黄金回归（约束表达是稳定契约）",
            "求解诊断文本进契约测试（环/冲突/软约束未满足各有确定文本）",
            "深度 1000 与 10000 的求解时间进性能基准集",
        ],
        "note": "08 篇的软硬约束、冲突检测、环检测**只有在这里才能被看见**。",
    },
    "drawbench": {
        "title": "绘制一致性台",
        "en": "Drawing Conformance Bench",
        "bench": "对标 Skia 的 gm、Cairo 的 test suite",
        "input": "场景描述（SceneSpec：图元列表 + 参数，JSON 序列化）",
        "output": "像素（黄金快照）+ 帧时间分解（录制/光栅/合成）",
        "subsystems": "L0 内存/诊断 · L1 离屏表面 · L2 路径/画刷/混合/AA · L4 命令流/光栅",
        "accept": [
            "覆盖 L2 的**每个**绘制原语与**每个**混合模式",
            "离屏渲染产出像素，与黄金快照逐像素比对（容差分档）",
            "每场景的帧时间进性能基准集",
        ],
        "note": "**它是 L2/L4 的验收器**——没有它，绘制层的正确性无从判定。"
                "场景描述必须序列化，否则\"同一场景\"无法跨机器复现。",
    },
    "stress": {
        "title": "性能与稳定性压测台",
        "en": "Performance & Stress Bench",
        "bench": "对标 Qt 的 QMLBench、各引擎的 perf 套件",
        "input": "负载（数据规模、事件速率、布局形态）",
        "output": "内存曲线 · 帧时间分布 · 队列指标 · 错误码正确性",
        "subsystems": "L0 内存/线程 · L2 几何 · L4 渲染 · L5 事件 · L6 布局",
        "accept": [
            "10 万行虚拟化列表：滚动 FPS 与内存峰值",
            "200 MB 文档：打开耗时、滚动 P99、搜索耗时",
            "事件洪水 10 万/秒：队列长度、合并率、丢弃率、**不崩溃**",
            "布局对抗（深树/成环/零宽）：耗时与错误码正确性",
            "16 小时长跑：RSS 曲线平坦（泄漏检测）",
        ],
        "note": "**这是 13 篇那些\"目标值\"的唯一产生地**——目标值先写，"
                "实测值由本工具产生并入库为基线。",
    },
    "a11y": {
        "title": "无障碍合规检查器",
        "en": "Accessibility Conformance Checker",
        "bench": "对标 Chrome 的 a11y 审计面板、axe-core",
        "input": "控件树（活对象，非快照）",
        "output": "角色/名称/状态/值覆盖率 + 树结构合法性报告 + 对比度检查",
        "subsystems": "L2 颜色 · L7 控件/a11y 树 · L8 平台桥接",
        "accept": [
            "每个可绘制控件都有 a11y 角色与名称（缺失数 = 0）",
            "可访问树结构合法：父链无断裂、无环、无重复 id",
            "焦点顺序与 Tab 顺序一致",
            "文字与背景对比度达 WCAG 2.2 AA",
        ],
        "note": "**a11y 门禁（tools/a11y_gate.py）的活体执行体**——"
                "门禁查的是\"接口齐不齐\"，本工具查的是\"实际有没有语义\"。",
    },
    "ime": {
        "title": "输入法一致性台",
        "en": "IME Conformance Bench",
        "bench": "对标各平台的 IME 调试器",
        "input": "按键序列（含 IME 状态、修饰键、死键、RTL）",
        "output": "组合串（预编辑）结果 + 提交结果 + 降级路径对照",
        "subsystems": "L3 文本（BiDi/整形）· L5 输入（IME 会话）· L7 文本控件",
        "accept": [
            "中日阿输入的组合串渲染进黄金快照",
            "**预编辑与已提交文本严格分离**（按退格不删已提交内容）",
            "无 IME 时降级路径的合成文本与 IME 路径**逐字一致**",
            "RTL 段的插入符方向与选区方向正确",
        ],
        "note": "IME 是 GUI 内核最难验收的部分——**正确性只在真实输入法下才测得出**，"
                "而真实输入法无法进 CI。故本台用\"按键序列→期望结果\"的黄金对照补位。",
    },
    "theme": {
        "title": "主题与对比度检查器",
        "en": "Theme & Contrast Inspector",
        "bench": "对标 Material/ Fluent 的主题检查工具",
        "input": "主题（亮/暗/高对比）+ 调色板",
        "output": "对比度报告 + 主题变体快照 + **失效完整性**断言",
        "subsystems": "L2 颜色/绘制 · L7 样式/主题 · L6 布局（字号变化触发重排）",
        "accept": [
            "全部文字/背景组合达 WCAG 2.2 AA（高对比达 AAA）",
            "主题切换触发**全链路失效**：样式 → 布局 → 重排 → 重绘 → 缓存",
            "失效完整性断言：无\"漏改\"的控件（切主题后仍用旧色）",
        ],
        "note": "**失效完整性**是主题系统最隐蔽的缺陷：切主题后个别控件仍是旧颜色，"
                "而单看截图发现不了——必须逐控件断言\"用的主题代次 == 当前代次\"。",
    },
}

TPL = """# {title}（{en}）

> **归属**：② 引擎配套工具（`tools/`）——26 篇 §0 的判据：
> **输入 = 引擎自身状态，输出 = 诊断/度量**。
> 它检验引擎，不是展示引擎；它不属于 `examples/`。
>
> {note}

## 对标

{bench}

## 输入

{input}

## 输出

{output}

## 压到的子系统

{subsystems}

## 验收标准

{accept}

---

*设计见 `txt/XGUI/26_示例工程设计.md`；本工具尚未实现（骨架期）。*
"""

os.makedirs(ROOT, exist_ok=True)
for name, spec in TOOLS.items():
    d = os.path.join(ROOT, name)
    os.makedirs(d, exist_ok=True)
    accept = "\n".join("- [ ] " + a for a in spec["accept"])
    fields = dict(spec)
    fields["accept"] = accept
    with io.open(os.path.join(d, "README.md"), "w", encoding="utf-8", newline="\n") as f:
        f.write(TPL.format(**fields))
    print("  ", os.path.join("tools", name, "README.md"))
print("[devtools] %d 个工具目录就绪" % len(TOOLS))
