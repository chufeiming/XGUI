#!/usr/bin/env python3
# =============================================================================
#  XGUI — 门禁：黄金快照比对（像素级回归）
#
#  职责：把"引擎渲染出的 PNG"与"入库的基线 PNG"逐像素比对，输出**差异统计**，
#        并按**场景显式声明**的容差档位判定红/绿。
#
#  三条纪律（16 篇 §2 / 26 篇 Q5）：
#    1. **容差分档固定，不得为了绿而放宽**：三档由场景在清单里显式声明，
#       比对时**不得**临时放宽，也不得"先看差异再挑档"。
#    2. **必须报差异统计**：只报"通过/失败"是不合格的——差异像素数、最大通道差、
#       差异分布（直方图）与样例坐标都是定位问题所必需。
#    3. **基线缺失 = SKIPPED，不是通过**：基线尚未生成时如实报 SKIPPED，
#       绝不静默放行（与 tools/a11y_gate.py 同一纪律：门禁空洞不得当绿灯）。
#
#  PNG 口径（与 examples/Support/ImageIO.* 一致）：
#    · **唯一的 PNG 产出者是引擎自己的 ImageIO.PngEncode**（自研 inflate/deflate，
#      无 zlib 依赖）；本工具**不重新编码**，--record 只做**字节级复制**。
#    · 本工具的读回是 ImageIO 解码子集的**只读镜像**（8 位、非隔行、
#      色彩类型 0/2/3/4/6）；两者的一致性由 tests/Golden/GoldenTest.cpp
#      用引擎写出的 PNG **交叉验证**（不是靠"两边各写各的"蒙混）。
#
#  用法：
#      python3 tools/golden.py --help
#      python3 tools/golden.py --record                  # 生成/更新基线
#      python3 tools/golden.py --check                   # 门禁比对（判红）
#      python3 tools/golden.py --report                  # 只报告，不判红
#      python3 tools/golden.py --generate                # 只产出当前渲染（不比对）
#      python3 tools/golden.py --check --baseline a.png --current b.png \
#                            --tolerance gray-aa        # 单对文件模式
#
#  **门禁自足（关键）**：比对之前必须先有"当前渲染"，否则门禁只是**登记在册的空洞**
#  （"当前渲染缺失 ⇒ ERROR"）。因此清单的**第 5 列声明产出命令**（谁产出当前渲染），
#  --check / --report / --record 会**先跑产出命令**再比对 ⇒ "改代码 → 出图 → 比基线"
#  一条命令走完，不靠"人记得先跑渲染台"这种自觉。
#  产出命令里的占位符：
#      {current}   当前渲染的绝对路径
#      {repo}      仓库根目录
#      {bin_dir}   产出者二进制目录（env XGUI_GOLDEN_BIN_DIR，默认 <repo>/build）
#      {bin:NAME}  产出者二进制 NAME 的绝对路径（在 bin_dir 下找；找不到再看一级子目录）
#  ⚠ **产出命令失败 ⇒ 判红（ERROR），不得静默拿旧产物比对**：比对前先删掉上一轮的
#    当前渲染，产出者不把文件写出来 ⇒ 门禁如实变红。
#  ⚠ 产出命令**只在清单模式**下生效；单对文件模式（--baseline/--current）不产出。
#  ⚠ --no-generate 可关掉产出步骤（**排查负例时必须用它**：否则产出者会把你手工
#    改坏的当前渲染覆盖回去，门禁就永远绿了）。
#  ⚠ **产出者陈旧 ⇒ 报 77（SKIPPED），不是判红**（2026-10-24，W-GATEFIX）：
#    产出者二进制比「像素影响源码」旧 ⇒ 它产出的是**旧代码**的渲染 ⇒ 它**根本
#    测不到**当前代码 ⇒ 报红等于把"判不了"说成"产品缺陷"（失败信息指向错方向）。
#    ⇒ 判据在 tools/gatefresh.py（与 examplesnap_gate.py 共用一份口径）。
#    ⇒ --no-generate 模式**不做**该判定（负例对照流程要能跑）。
#
#  退出码：0 = 通过（或如实 SKIPPED）；1 = 判红；2 = 用法错误；
#          清单为空时返回 77（ctest 的 SKIP 码）⇒ 门禁显示 "Skipped"，**不是通过**；
#          **产出者陈旧**时同样返回 77（"判不了"，不是产品缺陷）。
# =============================================================================
"""XGUI 黄金快照比对器。"""

from __future__ import annotations

import argparse
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import zlib
from dataclasses import dataclass, field

try:
    import gatefresh
except ImportError:  # 按模块导入时 tools/ 不在 sys.path 上 ⇒ 补上再试一次
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import gatefresh

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_MANIFEST = os.path.join(REPO, "tests", "Golden", "manifest.txt")
# 当前渲染的默认落点：可用环境变量 XGUI_GOLDEN_CURRENT_DIR 覆盖
# （不同构建目录 / 不同机器的产物路径不同，清单里也可逐场景覆盖）。
DEFAULT_CURRENT_DIR = os.environ.get(
    "XGUI_GOLDEN_CURRENT_DIR", os.path.join(REPO, "build", "golden"))
# 产出者（producer）二进制目录：可用环境变量 XGUI_GOLDEN_BIN_DIR 覆盖。
DEFAULT_BIN_DIR = os.environ.get("XGUI_GOLDEN_BIN_DIR", os.path.join(REPO, "build"))
# 产出命令的超时（秒）：渲染台不该跑成"卡死"。
GENERATE_TIMEOUT = 600
#: 「像素影响源码」集合 —— 产出者比它旧 ⇒ 它产出的是**旧代码**的渲染 ⇒ 判不了。
#: ⚠ **不得**把门禁脚本自身（tools/golden.py）算进来：否则「改门禁脚本」会让
#:    产出者永远显得陈旧 ⇒ 门禁永远 77 ⇒ 门禁被焊死（那是另一种假绿）。
PIXEL_SOURCE_ROOTS = ("src", "include", "tools/drawbench")

PNG_SIG = b"\x89PNG\r\n\x1a\n"
# 解码限额：与 ImageIO 的 kMaxImagePixels 同量级，防止"声明 1e9×1e9 的 PNG"
# 在校验前就 OOM（12 篇 §2.2 / 13 篇 §5 图像对抗）。
MAX_PIXELS = 64 * 1024 * 1024


# ─────────────────────────────────────────────────────────────────────────────
# 容差分档（固定三档）
# ─────────────────────────────────────────────────────────────────────────────
@dataclass(frozen=True)
class Tolerance:
    """一个容差档位。"""

    name: str
    channel: int              # 每通道绝对容差
    allow_color_swap: bool    # 是否允许 R/B 色序互换（子像素抗锯齿的典型症状）
    desc: str


TOLERANCES: dict[str, Tolerance] = {
    "none": Tolerance(
        "none", 0, False,
        "无抗锯齿：逐通道必须精确相等（矩形/文本/图标等无 AA 的场景）"),
    "gray-aa": Tolerance(
        "gray-aa", 1, False,
        "灰度抗锯齿：每通道 ±1（灰度 AA 的边缘像素允许 1 级灰阶抖动）"),
    "subpixel-aa": Tolerance(
        "subpixel-aa", 2, True,
        "子像素抗锯齿：每通道 ±2，且允许 R/B 色序互换（ClearType 类渲染）"),
}

# 差异直方图的分桶（上界，含）
HIST_BUCKETS = (1, 2, 4, 8, 16, 32, 64, 127, 255)


def bucket_label(lo: int, hi: int) -> str:
    return f"Δ{lo}" if lo == hi else f"Δ{lo}-{hi}"


def hist_bucket(delta: int) -> int:
    for b in HIST_BUCKETS:
        if delta <= b:
            return b
    return 256


# ─────────────────────────────────────────────────────────────────────────────
# PNG 读回（ImageIO 解码子集的只读镜像）
# ─────────────────────────────────────────────────────────────────────────────
class PngError(Exception):
    """PNG 读回失败（结构非法 / 格式不支持 / 超限）。"""


class LfsPointerError(PngError):
    """文件是 **Git LFS 指针**（不是真 PNG）—— 环境问题，**不是数据损坏**。

    真实事故（2026-10-22）：`tests/Golden/drawbench.png` 由 LFS 追踪（`.gitattributes`
    的 `*.png filter=lfs`），而**没装 git-lfs 的机器** checkout 出来的是 **132 字节指针**
    ⇒ 旧实现把它当成"不是 PNG" ⇒ **门禁判红，而失败信息指向了错误的方向**
    （像是渲染坏了，其实是**存储格式 + 环境**问题）。
    ⇒ 现在：**指针 ⇒ 报 77（SKIPPED）**并给出可执行的处置（`git lfs install && git lfs pull`），
    **既不是绿、也不是红** —— 这就是"门禁的失败信息必须指向真实原因"。

    ⚠ **现状订正（2026-10-23，负责人处置）**：仓内 `.gitattributes` 已改为**全仓退出
    Git LFS**（二进制扩展名只保留 `-text`，不挂 filter/diff/merge）⇒ **当前仓的黄金
    基线以裸 PNG 入库**，不会再被检出成指针 ⇒ 上面那段事故的前提**已不成立**。
    ⇒ 但**本段检测逻辑必须保留**：它是**防御性兜底**——别的仓库 / 别的机器 /
    **旧检出**（LFS 时代留下的基线）仍可能是指针 ⇒ 报 77 的语义**不变**。
    ⇒ 它**不是**对现配置的依赖，删掉它等于把"拿到指针基线"这一情形变成判红。
    """


# Git LFS 指针文件的特征前缀（见 git-lfs 规范）
LFS_POINTER_SIG = b"version https://git-lfs.github.com/spec/v1"


@dataclass
class Image:
    """解码后的图像：8 位 RGBA，行优先。"""

    width: int
    height: int
    rgba: bytes

    def pixel(self, x: int, y: int) -> tuple[int, int, int, int]:
        off = (y * self.width + x) * 4
        return (self.rgba[off], self.rgba[off + 1], self.rgba[off + 2], self.rgba[off + 3])


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _unfilter(filt: int, cur: bytearray, prev: bytes, bpp: int) -> None:
    """反转一行 PNG 滤波器（类型 0–4）。"""
    n = len(cur)
    if filt == 0:
        return
    if filt == 1:
        for i in range(bpp, n):
            cur[i] = (cur[i] + cur[i - bpp]) & 0xFF
    elif filt == 2:
        for i in range(n):
            cur[i] = (cur[i] + prev[i]) & 0xFF
    elif filt == 3:
        for i in range(n):
            left = cur[i - bpp] if i >= bpp else 0
            cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
    elif filt == 4:
        for i in range(n):
            left = cur[i - bpp] if i >= bpp else 0
            upleft = prev[i - bpp] if i >= bpp else 0
            cur[i] = (cur[i] + _paeth(left, prev[i], upleft)) & 0xFF
    else:
        raise PngError(f"未知的行过滤器类型 {filt}")


def decode_png(data: bytes) -> Image:
    """读回 PNG（8 位、非隔行）。"""
    if not data.startswith(PNG_SIG):
        raise PngError("不是 PNG（签名不符）")

    pos = len(PNG_SIG)
    width = height = bit_depth = color_type = interlace = -1
    idat = bytearray()
    palette = b""
    trns = b""
    while pos + 8 <= len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        ctype = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        if len(body) < length:
            raise PngError(f"chunk {ctype!r} 截断")
        pos += 12 + length
        if ctype == b"IHDR":
            if length < 13:
                raise PngError("IHDR 长度非法")
            (width, height, bit_depth, color_type, comp, filt, interlace) = \
                struct.unpack(">IIBBBBB", body[:13])
            if comp != 0 or filt != 0:
                raise PngError("PNG 压缩/过滤方式非法")
        elif ctype == b"PLTE":
            palette = body
        elif ctype == b"tRNS":
            trns = body
        elif ctype == b"IDAT":
            idat += body
        elif ctype == b"IEND":
            break

    if width < 0:
        raise PngError("缺 IHDR")
    if interlace != 0:
        raise PngError("隔行 PNG 不支持（与 ImageIO 同口径）")
    if bit_depth != 8:
        raise PngError(f"仅支持 8 位深度（实际 {bit_depth}）")
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(color_type)
    if channels is None:
        raise PngError(f"不支持的色彩类型 {color_type}")
    if color_type == 3 and len(palette) < 3:
        raise PngError("调色板 PNG 缺 PLTE")
    if width <= 0 or height <= 0:
        raise PngError("尺寸非法")
    if width * height > MAX_PIXELS:
        raise PngError(f"超过像素限额 {MAX_PIXELS}")

    try:
        raw = zlib.decompress(bytes(idat))
    except zlib.error as exc:
        raise PngError(f"IDAT 解压失败：{exc}") from exc

    stride = width * channels
    if len(raw) < (stride + 1) * height:
        raise PngError("扫描线数据不足")

    out = bytearray(width * height * 4)
    prev = bytes(stride)
    for y in range(height):
        base = y * (stride + 1)
        filt = raw[base]
        cur = bytearray(raw[base + 1:base + 1 + stride])
        _unfilter(filt, cur, prev, channels)
        row = y * width * 4
        for x in range(width):
            px = x * channels
            if color_type == 0:
                r = g = b = cur[px]
                a = 255
            elif color_type == 2:
                r, g, b = cur[px], cur[px + 1], cur[px + 2]
                a = 255
            elif color_type == 3:
                idx = cur[px]
                r = palette[idx * 3]
                g = palette[idx * 3 + 1]
                b = palette[idx * 3 + 2]
                a = trns[idx] if idx < len(trns) else 255
            elif color_type == 4:
                r = g = b = cur[px]
                a = cur[px + 1]
            else:  # color_type == 6
                r, g, b, a = cur[px], cur[px + 1], cur[px + 2], cur[px + 3]
            off = row + x * 4
            out[off] = r
            out[off + 1] = g
            out[off + 2] = b
            out[off + 3] = a
        prev = bytes(cur)

    return Image(width, height, bytes(out))


def read_png(path: str) -> Image:
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError as exc:
        raise PngError(f"读文件失败：{exc}") from exc
    if data.startswith(LFS_POINTER_SIG):
        raise LfsPointerError(
            f"{path} 是 Git LFS 指针（{len(data)} 字节），不是真 PNG ⇒ "
            "本机缺 git-lfs 或未拉取内容（或该基线来自仍走 LFS 的旧检出）；"
            "处置：git lfs install && git lfs pull"
        )
    return decode_png(data)


# ─────────────────────────────────────────────────────────────────────────────
# 差异统计
# ─────────────────────────────────────────────────────────────────────────────
@dataclass
class PixelDiff:
    """一个超出容差的像素。"""

    x: int
    y: int
    base: tuple[int, int, int, int]
    cur: tuple[int, int, int, int]
    deltas: tuple[int, int, int, int]


@dataclass
class DiffReport:
    """一次比对的完整结论。"""

    case: str
    tier: str
    verdict: str                     # PASS / FAIL / SIZE-MISMATCH / ERROR / SKIPPED
    message: str = ""
    base_size: tuple[int, int] | None = None
    cur_size: tuple[int, int] | None = None
    total_pixels: int = 0
    diff_pixels: int = 0
    max_delta: int = 0
    swapped_pixels: int = 0
    hist: dict[str, int] = field(default_factory=dict)
    samples: list[PixelDiff] = field(default_factory=list)

    @property
    def failed(self) -> bool:
        return self.verdict in ("FAIL", "SIZE-MISMATCH", "ERROR")


def compare_images(case: str, base: Image, cur: Image, tier: Tolerance,
                   max_samples: int = 10) -> DiffReport:
    """逐像素比对，产出差异统计。"""
    report = DiffReport(case=case, tier=tier.name, verdict="PASS")
    report.base_size = (base.width, base.height)
    report.cur_size = (cur.width, cur.height)

    if (base.width, base.height) != (cur.width, cur.height):
        report.verdict = "SIZE-MISMATCH"
        report.message = (f"尺寸不一致：基线 {base.width}x{base.height} / "
                          f"当前 {cur.width}x{cur.height}")
        return report

    report.total_pixels = base.width * base.height
    hist: dict[int, int] = {}
    for y in range(base.height):
        for x in range(base.width):
            bp = base.pixel(x, y)
            cp = cur.pixel(x, y)
            d = (abs(bp[0] - cp[0]), abs(bp[1] - cp[1]),
                 abs(bp[2] - cp[2]), abs(bp[3] - cp[3]))
            worst = max(d)
            if worst <= tier.channel:
                continue
            if tier.allow_color_swap:
                sp = (cp[2], cp[1], cp[0], cp[3])
                sd = (abs(bp[0] - sp[0]), abs(bp[1] - sp[1]),
                      abs(bp[2] - sp[2]), abs(bp[3] - sp[3]))
                if max(sd) <= tier.channel:
                    report.swapped_pixels += 1
                    continue
            report.diff_pixels += 1
            if worst > report.max_delta:
                report.max_delta = worst
            key = hist_bucket(worst)
            hist[key] = hist.get(key, 0) + 1
            if len(report.samples) < max_samples:
                report.samples.append(PixelDiff(x, y, bp, cp, d))

    report.hist = {}
    prev = 0
    for b in HIST_BUCKETS:
        count = hist.get(b, 0)
        if count:
            report.hist[bucket_label(prev + 1, b)] = count
        prev = b
    if hist.get(256):
        report.hist["Δ256+"] = hist[256]

    if report.diff_pixels:
        report.verdict = "FAIL"
        report.message = (f"{report.diff_pixels} 个像素超出容差"
                          f"（档位 {tier.name}，逐通道容差 {tier.channel}）")
    return report


def format_report(rep: DiffReport) -> str:
    """把比对结论格式化成人类可读的报告（**必须含差异统计**）。"""
    lines: list[str] = []
    lines.append(f"[golden] case={rep.case}  tier={rep.tier}  verdict={rep.verdict}")
    if rep.verdict == "RECORDED":
        lines.append(f"  → {rep.message}")
        return "\n".join(lines)
    if rep.verdict == "SKIPPED":
        lines.append(f"  → 跳过：{rep.message}")
        return "\n".join(lines)
    if rep.base_size and rep.cur_size:
        lines.append(f"  尺寸: 基线 {rep.base_size[0]}x{rep.base_size[1]} / "
                     f"当前 {rep.cur_size[0]}x{rep.cur_size[1]}")
    if rep.verdict in ("SIZE-MISMATCH", "ERROR"):
        lines.append(f"  → 判红：{rep.message}")
        return "\n".join(lines)
    ratio = (rep.diff_pixels / rep.total_pixels * 100.0) if rep.total_pixels else 0.0
    lines.append(f"  像素: 总 {rep.total_pixels}，差异 {rep.diff_pixels} "
                 f"({ratio:.4f}%)，最大通道差 {rep.max_delta}")
    if rep.swapped_pixels:
        lines.append(f"  色序差异（{rep.tier} 档允许 R/B 互换）: {rep.swapped_pixels}")
    if rep.hist:
        dist = "  ".join(f"{k}:{v}" for k, v in rep.hist.items())
        lines.append(f"  差异分布: {dist}")
    if rep.samples:
        lines.append(f"  差异像素样例（前 {len(rep.samples)} 个）:")
        for s in rep.samples:
            lines.append(f"    ({s.x},{s.y}) 基线={s.base} 当前={s.cur} Δ={s.deltas}")
    if rep.verdict == "FAIL":
        lines.append(f"  → 判红：{rep.message}")
    else:
        lines.append("  → 通过")
    return "\n".join(lines)


# ─────────────────────────────────────────────────────────────────────────────
# 场景清单
# ─────────────────────────────────────────────────────────────────────────────
@dataclass
class Case:
    """一个黄金快照场景。"""

    name: str
    tier: str
    baseline: str
    current: str
    command: str = ""      # 产出命令（可选）：谁产出"当前渲染"


def parse_manifest(path: str) -> list[Case]:
    """读场景清单（TSV：name / tier / baseline / current / command）。"""
    cases: list[Case] = []
    base_dir = os.path.dirname(os.path.abspath(path))
    with open(path, encoding="utf-8") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            cols = [c.strip() for c in raw.rstrip("\n").split("\t")]
            if len(cols) < 2:
                raise ValueError(f"{path}:{lineno}: 列数不足（至少 name 与 tier）")
            name = cols[0]
            tier = cols[1]
            if tier not in TOLERANCES:
                raise ValueError(f"{path}:{lineno}: 未知容差档位 '{tier}'"
                                 f"（可选：{', '.join(sorted(TOLERANCES))}）")
            baseline = cols[2] if len(cols) > 2 and cols[2] not in ("", "-") else \
                os.path.join(base_dir, f"{name}.png")
            current = cols[3] if len(cols) > 3 and cols[3] not in ("", "-") else \
                os.path.join(DEFAULT_CURRENT_DIR, f"{name}.png")
            if not os.path.isabs(baseline):
                baseline = os.path.normpath(os.path.join(base_dir, baseline))
            if not os.path.isabs(current):
                current = os.path.normpath(os.path.join(base_dir, current))
            # 第 5 列：产出命令（谁产出"当前渲染"）；空 = 不产出（沿用已有产物）。
            command = cols[4] if len(cols) > 4 else ""
            cases.append(Case(name, tier, baseline, current, command))
    return cases


# ─────────────────────────────────────────────────────────────────────────────
# 产出当前渲染（门禁自足）
# ─────────────────────────────────────────────────────────────────────────────
def resolve_producer(name: str) -> str:
    """找产出者二进制：本目录优先，找不到再看一级子目录（备用构建树）。"""
    cands = [name]
    if os.name == "nt" and not os.path.splitext(name)[1]:
        cands.append(name + ".exe")
    for cand in cands:
        direct = os.path.join(DEFAULT_BIN_DIR, cand)
        if os.path.isfile(direct):
            return direct
    if os.path.isdir(DEFAULT_BIN_DIR):
        for entry in sorted(os.listdir(DEFAULT_BIN_DIR)):
            for cand in cands:
                sub = os.path.join(DEFAULT_BIN_DIR, entry, cand)
                if os.path.isfile(sub):
                    return sub
    # 找不到就返回"应该在那儿"的路径，让执行时报出明确的"文件不存在"。
    return os.path.join(DEFAULT_BIN_DIR, cands[0])


def expand_placeholders(text: str, current: str) -> str:
    """展开产出命令里的占位符。"""
    out = text.replace("{current}", current)
    out = out.replace("{repo}", REPO)
    out = out.replace("{bin_dir}", DEFAULT_BIN_DIR)
    out = re.sub(r"\{bin:([A-Za-z0-9_.\-]+)\}",
                 lambda m: resolve_producer(m.group(1)), out)
    return out


def _stale_producer_detail(case: Case) -> str:
    """产出者**陈旧** ⇒ 返回可执行的处置说明；产出者当前（或不存在）⇒ 返回空串。

    ⚠ **产出者不存在时返回空串**（不是"陈旧"）：那是**既有的**另一条语义
      （`FileNotFoundError` ⇒ SKIP/77，见 `generate_current`）⇒ 本函数**不得**
      改写它 ⇒ 否则两条路径的提示会互相覆盖。

    ⚠ **判据在 tools/gatefresh.py**（唯一事实源）⇒ 与 examplesnap_gate.py 同口径。
    """
    for name in re.findall(r"\{bin:([A-Za-z0-9_.\-]+)\}", case.command):
        binary = resolve_producer(name)
        if not os.path.isfile(binary):
            continue                      # 不存在 ⇒ 交给既有语义，不在这里下结论
        fresh, detail = gatefresh.producer_freshness(
            binary, REPO, list(PIXEL_SOURCE_ROOTS), DEFAULT_BIN_DIR)
        if not fresh:
            return detail
    return ""


def generate_current(case: Case, check_freshness: bool = True) -> tuple[str, str]:
    """产出"当前渲染"。返回 (状态, 说明)。

    状态 ∈ {"OK", "SKIP", "FAIL"}。

    纪律：**先删旧产物再产出**——产出者失败时绝不能拿上一轮的陈旧文件去比对，
    那等于"门禁拿旧答案交卷"。产出者不把文件写出来 ⇒ 失败 ⇒ 门禁判红。

    ⭐ **"跑不了" ≠ "判红"**（2026-10-23 负责人修正）：
    **产出者二进制不存在**（构建树未就绪 / 隔离树的构建目录名与场景清单里
    写死的不一致）⇒ 这是**环境状态**，不是**产品缺陷** ⇒ 报 **SKIP**，
    与"基线缺失""基线是 LFS 指针"同档（**如实跳过，不是通过，也不是判红**）。
    ⇒ 原实现把它判红 ⇒ 后果：**每一个干净构建树上的隔离验证都必红**
    ⇒ 门禁一旦"在正常环境里也常红"，它的红就**不再携带信息**
    （这与"全绿没有信息量"是同一个病的两个方向）。
    ⇒ 而"产出者**跑起来了**却失败"（非零退出码 / 产出物缺失 / 超时）
    **仍然是判红**——那是产品侧的问题。
    """
    if not case.command:
        return ("OK", "场景未声明产出命令（沿用已有当前渲染）")
    # ⭐ **产出者陈旧 ⇒ 判不了 ⇒ SKIP**（2026-10-24，W-GATEFIX）。
    #   真实事故：主树的 `build/xgui_bench_draw` 比修复源码 `tools/drawbench/Main.cpp`
    #   **旧** ⇒ 它产出的是修复**前**的渲染 ⇒ 门禁判红（26400 像素差）⇒ 而两棵
    #   独立新鲜构建树逐字节互证**没有回归** ⇒ 那条红是**假红**（缺陷在量具）。
    #   ⇒ 产出者比源码旧 ⇒ 它**根本测不到**当前代码 ⇒ 判红没有意义 ⇒ 报 77。
    #   ⚠ 判据放在**跑产出命令之前**：陈旧的产出者跑出来的像素一定是旧的 ⇒
    #     让它跑完再比对，只会把"判不了"包装成"像素不符"（失败信息指向错方向）。
    #   ⚠ `--no-generate` 模式**不判**：那个模式专供"手工改坏当前渲染"做负例
    #     对照 ⇒ 一判 77 就把对照流程打死了（见 main() 的调用处）。
    if check_freshness:
        stale_detail = _stale_producer_detail(case)
        if stale_detail:
            return ("SKIP", stale_detail)
    # ⚠ **当前渲染目录必须先存在**：产出者（drawbench 等）写 PNG 时**不会自己建目录**
    #   ⇒ 干净构建树上 `<build>/golden/` 不存在 ⇒ 写文件 AccessDenied ⇒ 产出者失败
    #   ⇒ 门禁判红，而**原因被掩盖成"渲染失败/像素不符"**（实测：干净树必红，
    #   `mkdir` 之后即 PASS、像素差异 0）。
    try:
        cur_dir = os.path.dirname(case.current)
        if cur_dir:
            os.makedirs(cur_dir, exist_ok=True)
    except OSError as exc:
        return ("FAIL", f"当前渲染目录无法创建：{exc}")
    try:
        if os.path.exists(case.current):
            os.remove(case.current)
    except OSError as exc:
        return ("FAIL", f"清理旧当前渲染失败：{exc}")
    cmdline = expand_placeholders(case.command, case.current)
    try:
        argv = shlex.split(cmdline)
    except ValueError as exc:
        return ("FAIL", f"产出命令解析失败：{exc}")
    if not argv:
        return ("FAIL", "产出命令为空")
    try:
        proc = subprocess.run(argv, cwd=REPO, capture_output=True, text=True,
                              errors="replace", timeout=GENERATE_TIMEOUT)
    except FileNotFoundError:
        # ⭐ **环境未就绪，不是产品缺陷** ⇒ SKIP（既不判红、也不当通过）。
        #   典型触发：隔离构建树的构建目录名与场景清单里写死的路径不一致
        #   （清单里的产出者是 `<repo>/build/xgui_bench_draw` 这类**固定路径**）。
        return ("SKIP", f"产出者不存在：{argv[0]}（构建树未就绪？"
                        f"——该产物未构建 ⇒ 本场景**判不了**，如实跳过，不是判红）")
    except subprocess.TimeoutExpired:
        return ("FAIL", f"产出命令超时（>{GENERATE_TIMEOUT}s）：{cmdline}")
    except OSError as exc:
        return ("FAIL", f"产出命令执行失败：{exc}")
    if proc.returncode != 0:
        tail = (proc.stderr or proc.stdout or "").strip().splitlines()[-5:]
        detail = " / ".join(tail)
        return ("FAIL", f"产出命令返回 {proc.returncode}：{cmdline}"
                        + (f"｜{detail}" if detail else ""))
    if not os.path.exists(case.current):
        return ("FAIL", f"产出命令成功但当前渲染仍不存在：{case.current}")
    size = os.path.getsize(case.current)
    return ("OK", f"已产出当前渲染：{case.current}（{size} 字节）")


# ─────────────────────────────────────────────────────────────────────────────
# 三种模式
# ─────────────────────────────────────────────────────────────────────────────
def run_case(case: Case, mode: str, max_samples: int) -> DiffReport:
    """跑一个场景。mode ∈ {record, check, report}。"""
    tier = TOLERANCES[case.tier]

    if mode == "record":
        if not os.path.exists(case.current):
            rep = DiffReport(case=case.name, tier=case.tier, verdict="SKIPPED")
            rep.message = f"当前渲染不存在：{case.current}"
            return rep
        rep = DiffReport(case=case.name, tier=case.tier, verdict="RECORDED")
        if os.path.abspath(case.current) == os.path.abspath(case.baseline):
            # 基线与当前渲染是同一个文件：无需复制（直接复制会抛 SameFileError）。
            rep.message = f"基线已是当前渲染（同一文件，无需复制）：{case.baseline}"
            return rep
        try:
            base_dir = os.path.dirname(case.baseline)
            if base_dir:
                os.makedirs(base_dir, exist_ok=True)
            # **字节级复制**：不重新编码——基线的唯一产出者是引擎自己的 ImageIO。
            shutil.copyfile(case.current, case.baseline)
        except OSError as exc:
            rep.verdict = "ERROR"
            rep.message = f"基线写入失败：{exc}"
            return rep
        rep.message = f"基线已记录：{case.baseline}"
        return rep

    # check / report
    if not os.path.exists(case.baseline):
        rep = DiffReport(case=case.name, tier=case.tier, verdict="SKIPPED")
        rep.message = f"基线尚未生成：{case.baseline}"
        return rep
    if not os.path.exists(case.current):
        rep = DiffReport(case=case.name, tier=case.tier, verdict="ERROR")
        rep.message = f"当前渲染缺失：{case.current}（回归网没有跑起来）"
        return rep
    try:
        base = read_png(case.baseline)
    except LfsPointerError as exc:
        # ⚠ **环境问题，不是数据损坏**：基线以 LFS 指针存在（本机缺 git-lfs，
        #    或该基线来自仍走 LFS 的旧检出 —— 仓内已全仓退出 LFS，见类注释）。
        #    ⇒ 报 **SKIPPED**（既不是绿、也不是红），并给出可执行的处置。
        rep = DiffReport(case=case.name, tier=case.tier, verdict="SKIPPED")
        rep.message = f"基线以 Git LFS 指针存在，本环境无法比对：{exc}"
        return rep
    except PngError as exc:
        rep = DiffReport(case=case.name, tier=case.tier, verdict="ERROR")
        rep.message = f"基线 PNG 读回失败：{exc}"
        return rep
    try:
        cur = read_png(case.current)
    except LfsPointerError as exc:
        rep = DiffReport(case=case.name, tier=case.tier, verdict="SKIPPED")
        rep.message = f"当前渲染以 Git LFS 指针存在，本环境无法比对：{exc}"
        return rep
    except PngError as exc:
        rep = DiffReport(case=case.name, tier=case.tier, verdict="ERROR")
        rep.message = f"当前 PNG 读回失败：{exc}"
        return rep
    return compare_images(case.name, base, cur, tier, max_samples)


def report_verdict(rep: DiffReport) -> str:
    """把 verdict 翻成一句话结论。"""
    if rep.verdict == "SKIPPED":
        return f"SKIPPED: {rep.message}"
    if rep.verdict == "RECORDED":
        return f"RECORDED: {rep.message}"
    if rep.verdict == "ERROR":
        return f"FAIL: {rep.message}"
    if rep.verdict == "SIZE-MISMATCH":
        return f"FAIL: {rep.message}"
    if rep.verdict == "FAIL":
        return f"FAIL: {rep.message}"
    return "PASS"


def main() -> int:
    ap = argparse.ArgumentParser(
        prog="golden.py",
        description="XGUI 黄金快照比对器（逐像素 + 固定容差分档）",
        epilog="容差档位：none(±0) / gray-aa(±1) / subpixel-aa(±2 且允许 R/B 色序互换)；"
               "档位由场景清单显式声明，比对时不得放宽。")
    ap.add_argument("--record", action="store_true", help="把当前渲染记为基线（字节级复制）")
    ap.add_argument("--check", action="store_true", help="与基线比对，判红返回非 0")
    ap.add_argument("--report", action="store_true", help="只报告差异统计，不判红")
    ap.add_argument("--generate", action="store_true",
                    help="只产出当前渲染（按清单第 5 列的产出命令），不比对")
    ap.add_argument("--no-generate", action="store_true",
                    help="不跑产出命令，直接比对已有的当前渲染"
                         "（排查负例时必须用它：否则产出者会覆盖掉你手工改坏的产物）")
    ap.add_argument("--manifest", default=DEFAULT_MANIFEST, help="场景清单路径")
    ap.add_argument("--case", default=None, help="只跑清单里的某个场景")
    ap.add_argument("--baseline", default=None, help="单对模式：基线 PNG")
    ap.add_argument("--current", default=None, help="单对模式：当前 PNG")
    ap.add_argument("--tolerance", default=None,
                    choices=sorted(TOLERANCES), help="单对模式：容差档位")
    ap.add_argument("--max-samples", type=int, default=10,
                    help="报告里最多列出多少个差异像素样例（默认 10）")
    ap.add_argument("--dump-pixel", default=None, metavar="X,Y",
                    help="读回 PNG 并打印某个像素的 RGBA（只读排查用）")
    args = ap.parse_args()

    # ── 只读排查：打印像素值 ────────────────────────────────────────────────
    if args.dump_pixel:
        path = args.current or args.baseline
        if not path:
            print("[golden] FAIL: --dump-pixel 需要 --current 或 --baseline 指定文件",
                  file=sys.stderr)
            return 2
        try:
            x, y = (int(v) for v in args.dump_pixel.split(","))
            img = read_png(path)
        except (ValueError, PngError) as exc:
            print(f"[golden] FAIL: {exc}", file=sys.stderr)
            return 1
        if not (0 <= x < img.width and 0 <= y < img.height):
            print(f"[golden] FAIL: 像素 ({x},{y}) 越界（图像 {img.width}x{img.height}）",
                  file=sys.stderr)
            return 1
        r, g, b, a = img.pixel(x, y)
        print(f"{r},{g},{b},{a}")
        return 0

    modes = [m for m, v in (("record", args.record), ("check", args.check),
                            ("report", args.report), ("generate", args.generate)) if v]
    if len(modes) != 1:
        ap.error("必须且只能指定一种模式：--record / --check / --report / --generate")
    mode = modes[0]

    # ── 单对模式 ────────────────────────────────────────────────────────────
    if args.baseline or args.current:
        if not (args.baseline and args.current):
            ap.error("单对模式需要同时给 --baseline 与 --current")
        if mode == "generate":
            ap.error("单对模式没有产出命令：--generate 只能在清单模式下使用")
        tier_name = args.tolerance or "none"
        case = Case("adhoc", tier_name, os.path.abspath(args.baseline),
                    os.path.abspath(args.current))
        rep = run_case(case, mode, args.max_samples)
        print(format_report(rep))
        print(report_verdict(rep))
        if mode == "report":
            return 0
        if rep.verdict == "SKIPPED":
            print("[golden] ⚠ 这是**已登记的门禁空洞**，不得视为通过。")
            return 0
        return 1 if rep.failed else 0

    # ── 清单模式 ────────────────────────────────────────────────────────────
    if not os.path.exists(args.manifest):
        print(f"[golden] SKIPPED: 场景清单不存在：{args.manifest}")
        print("[golden] ⚠ 这是**已登记的门禁空洞**，不得视为通过。")
        return 0
    try:
        cases = parse_manifest(args.manifest)
    except (OSError, ValueError) as exc:
        print(f"[golden] FAIL: 场景清单解析失败：{exc}", file=sys.stderr)
        return 1
    if args.case:
        cases = [c for c in cases if c.name == args.case]
        if not cases:
            print(f"[golden] FAIL: 清单里没有场景 '{args.case}'", file=sys.stderr)
            return 1
    if not cases:
        print(f"[golden] SKIPPED: 场景清单为空：{args.manifest}（基线尚未生成）")
        print("[golden] ⚠ 这是**已登记的门禁空洞**，不得视为通过。")
        # ⚠ **返回 77（ctest 的 SKIP 码），不是 0**：返回 0 会在 ctest 里显示成
        #   "Passed" —— 那就是**SKIPPED 冒充通过**，正是本仓反复禁止的假绿。
        #   77 在 ctest 里显示为 "Skipped"，在 gates.py 里由调用方识别为 SKIPPED。
        return 77

    n_pass = n_fail = n_skip = n_gen_fail = 0
    for case in cases:
        # ── 产出当前渲染（门禁自足）：失败 ⇒ 判红，不进比对 ────────────────
        # 产出命令失败 = 回归网没跑起来 ⇒ ERROR（判红），**不得**拿旧产物充数。
        # ⚠ **例外**：产出者**二进制不存在** ⇒ 环境未就绪 ⇒ SKIP（不判红），
        #   见 generate_current() 的说明（"跑不了 ≠ 判红"）。
        want_gen = (mode == "generate") or (not args.no_generate)
        gen_error = ""
        gen_skip = ""
        gen_msg = ""
        if want_gen:
            # ⚠ `--no-generate` 不做新鲜度判定：那个模式专供"手工改坏当前渲染"
            #   做负例对照 ⇒ 一判 77 就把对照流程打死了。
            gen_status, msg = generate_current(case,
                                               check_freshness=not args.no_generate)
            if gen_status == "OK":
                gen_msg = msg
            elif gen_status == "SKIP":
                gen_skip = msg
            else:
                gen_error = msg

        if mode == "generate":
            if gen_error:
                n_gen_fail += 1
                print(f"[golden] case={case.name}  tier={case.tier}  产出失败：{gen_error}")
            elif gen_skip:
                n_skip += 1
                print(f"[golden] case={case.name}  tier={case.tier}  产出跳过：{gen_skip}")
            else:
                n_pass += 1
                print(f"[golden] case={case.name}  tier={case.tier}  {gen_msg}")
            continue

        if gen_error:
            rep = DiffReport(case=case.name, tier=case.tier, verdict="ERROR")
            rep.message = f"当前渲染产出失败：{gen_error}"
        elif gen_skip:
            # ⚠ **判不了 ≠ 判红**：产出者没构建 ⇒ 环境未就绪 ⇒ 如实跳过。
            #   （与"基线缺失""基线是 LFS 指针"同档：不是绿，也不是红。）
            rep = DiffReport(case=case.name, tier=case.tier, verdict="SKIPPED")
            rep.message = f"当前渲染产出跳过：{gen_skip}"
        else:
            if gen_msg:
                print(f"[golden] {case.name}: {gen_msg}")
            try:
                rep = run_case(case, mode, args.max_samples)
            except OSError as exc:
                # 任何 I/O 意外都必须**变成结论**，而不是抛栈（栈不是诊断，是噪音）。
                rep = DiffReport(case=case.name, tier=case.tier, verdict="ERROR")
                rep.message = f"比对过程失败：{exc}"
        print(format_report(rep))
        verdict_line = report_verdict(rep)
        print(verdict_line)
        if rep.verdict == "SKIPPED":
            n_skip += 1
        elif rep.failed:
            n_fail += 1
        else:
            n_pass += 1

    if mode == "generate":
        print(f"[golden] 汇总: 共 {len(cases)} 例，产出成功 {n_pass}，"
              f"产出失败 {n_gen_fail}，产出跳过 {n_skip}")
        if n_gen_fail:
            print(f"[golden] FAIL: {n_gen_fail} 个场景未能产出当前渲染", file=sys.stderr)
            return 1
        return 0

    print(f"[golden] 汇总: 共 {len(cases)} 例，通过 {n_pass}，判红 {n_fail}，跳过 {n_skip}")
    if n_skip:
        print("[golden] ⚠ SKIPPED 项是**已登记的门禁空洞**，不得视为通过。")
    if mode == "report":
        return 0
    if n_fail:
        print(f"[golden] FAIL: {n_fail} 个场景与基线不符", file=sys.stderr)
        return 1
    if n_skip:
        # ⚠ **返回 77（ctest 的 SKIP 码），不是 0**：返回 0 会让 ctest 显示
        #   "Passed" —— 那就是 **SKIPPED 冒充通过**的假绿（本仓明令禁止）。
        #   ⇒ 与"清单整体为空"时的语义一致（上方同样返回 77）。
        #   ⚠ 这条是组员指出的**下一个假绿口子**：清单非空但**某个场景的基线
        #     缺失**时，原来只打印警告却返回 0 ⇒ ctest 显示 Passed。
        return 77
    return 0


if __name__ == "__main__":
    sys.exit(main())
