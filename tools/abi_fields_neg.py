#!/usr/bin/env python3
# =============================================================================
#  XGUI — abi（结构体字段抽取）的判别力自检
#
#  核心命题：**尺子必须能咬**。`tools/abi.py` 是**公共面 ABI 冻结**的执行者；
#  它的结构体字段抽取一旦失能，"公共面冻结"的保障能力就只剩幻觉。
#
#  ⇒ 本脚本用**构造的夹具**（不依赖仓库真实公共头的具体内容）钉死字段抽取的
#    判定语义：
#      ① 每种声明形态一条断言（普通/指针两种写法/const/数组/多维数组/多声明符/
#         函数指针/返回指针的函数指针/位域/嵌套结构体/匿名 union/顶层 union/
#         注释不干扰）⇒ 现行实现必须抽出**正确**的 (字段名, 规范化类型)；
#      ② **阳性对照**：把现行实现**源码手术**回"修前等价形态"，喂**同一**夹具
#         ⇒ 必须错记或丢失 ⇒ 绿→红的差分才是真判别力；
#      ③ **逐字节复核器**：证明手术只切了抽取器那一处（切错地方 ⇒ 差分不可证）；
#      ④ **独立计数判据**（仓库级）：抽出的记录条数 ≥ 成员声明条数
#         ⇒ 旧实现（丢记录）必红；
#      ⑤ **规范化幂等**：normalize(normalize(x)) == normalize(x)。
#
#  ⚠ **不取 git 历史版本**：门禁自检跑在**没有 .git 的副本**里 ⇒ 依赖 git 会
#    让这条阳性对照在副本里退化成"永远跳过" ⇒ 对照失效。
#  ⚠ **夹具建在系统临时目录、用完即删** ⇒ 跑完仓库工作区**零残留**。
#
#  用法：python3 tools/abi_fields_neg.py     # 退出码 0 = 判别力完好
#
#  ── 盒式头 ────────────────────────────────────────────────────────────────
#  文件:   abi_fields_neg.py
#  模块:   tools（门禁与度量） / abi-fields-neg（ABI 字段抽取的判别力自检）
#  职责:   负例验证 —— 证明 `tools/abi.py` 的结构体字段抽取**能判红**
#          （形态全覆盖 ＋ 修前实现必错 ＋ 手术只切一处 ＋ 规范化幂等）
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
#  说明:
#      **尺子必须能咬**：一个从不报红的 ABI 抽取器等于没有抽取器 —— 它只会给人
#      "公共面已冻结"的错觉（而本仓的历史教训恰恰是：静默缺口的表现恰恰是全绿）。
#
#      **修前等价实现由源码手术构造**（不依赖 git 历史）⇒ 门禁自检在**没有
#      .git 的副本**里依然有效；手术只切抽取器一处，并由**逐字节复核器**证明。
#
#  依赖:   标准库；构造夹具（系统临时目录）；只读被测脚本
#  导出:   main（命令行入口，退出码 0 = 判别力完好）
#  不变量: 夹具与仓库真实公共头无关；不得修改仓库任何文件；夹具用完即删
#  线程:   单线程
#  变更:
#      2026-10-24  rev1  初版（组员 W-T5·门禁与度量组）：形态全覆盖 ＋ 修前
#                   等价实现的绿→红阳性对照 ＋ 逐字节手术复核 ＋ 规范化幂等
# =============================================================================
"""abi 结构体字段抽取的判别力自检（构造夹具，不依赖仓库真实公共头）。"""

from __future__ import annotations

import atexit
import importlib.util
import os
import re
import shutil
import sys
import tempfile
import types

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(REPO, "tools")
ABI = os.path.join(TOOLS, "abi.py")
INC = os.path.join(REPO, "include")

#: 夹具源码：覆盖结构体字段抽取的**全部形态**（含两种指针写法与两种注释）。
FIXTURE = r"""
typedef struct XgFixtureInner {
    int32_t innerValue;
} XgFixtureInner;

typedef struct XgFixture {
    int32_t width;                     /* 普通字段 */
    const char* appName;               /* 指针字段：星号贴类型 */
    void* user;                        /* 指针字段：星号贴名字 */
    const char *region;                /* 指针字段：类型 空格 星号 名字 */
    char name[32];                     /* 数组字段 */
    int32_t grid[2][3];                /* 多维数组 */
    int32_t alpha, beta;               /* 多声明符 */
    void (*cb)(int32_t code);          /* 函数指针字段 */
    void* (*alloc)(size_t size);       /* 返回指针的函数指针字段 */
    unsigned flags : 3;                /* 位域 */
    XgFixtureInner inner;              /* 嵌套结构体成员 */
    union {                            /* 匿名 union 成员 */
        int32_t ix;
        float fy;
    };
    // int32_t commentedOut;            /* 行注释不得影响抽取 */
    int32_t afterComment;              /* 块注释 int32_t alsoCommented; 不得影响抽取 */
} XgFixture;

typedef union XgFixtureUnion {
    int32_t iv;
    float fv;
} XgFixtureUnion;
"""

#: 期望的 (聚合体名, 字段名, 规范化类型) —— **按 C 语义独立写出**（不抄实现）。
EXPECTED: list[tuple[str, str, str]] = [
    ("XgFixtureInner", "innerValue", "int32_t"),
    ("XgFixture", "width", "int32_t"),
    ("XgFixture", "appName", "const char*"),
    ("XgFixture", "user", "void*"),
    ("XgFixture", "region", "const char*"),
    ("XgFixture", "name", "char[32]"),
    ("XgFixture", "grid", "int32_t[2][3]"),
    ("XgFixture", "alpha", "int32_t"),
    ("XgFixture", "beta", "int32_t"),
    ("XgFixture", "cb", "void(*)(int32_t code)"),
    ("XgFixture", "alloc", "void*(*)(size_t size)"),
    ("XgFixture", "flags", "unsigned:3"),
    ("XgFixture", "inner", "XgFixtureInner"),
    ("XgFixture", "<anonymous-union-1>", "union"),
    ("union XgFixture.<anonymous-union-1>", "ix", "int32_t"),
    ("union XgFixture.<anonymous-union-1>", "fy", "float"),
    ("XgFixture", "afterComment", "int32_t"),
    ("union XgFixtureUnion", "iv", "int32_t"),
    ("union XgFixtureUnion", "fv", "float"),
]

#: **修前等价实现**（阳性对照的手术体）。
#: ⚠ 它就是修掉之前 `tools/abi.py` 里那段抽取器的**等价形态**：一条正则，
#:   以「名字在前、类型在后」为前提 ⇒ `const char* appName;` 记成字段名
#:   `const`、类型 `char* appName`；`[N]` 不在字符类里 ⇒ 数组字段整条失配。
OLD_EXTRACTOR = r'''# ═════════════════════════════════════════════════════════════════════════════
#  结构体/联合体字段抽取（**修前**等价实现 —— 仅供判别力自检的阳性对照）
# ═════════════════════════════════════════════════════════════════════════════
def extract_structs(text: str, type_names: set[str] | None = None) -> list[str]:
    out = []
    for m in re.finditer(r"typedef\s+struct\s+([A-Za-z0-9_]+)?\s*\{(.*?)\}\s*([A-Za-z0-9_]+)?\s*;",
                         text, flags=re.S):
        name = m.group(3) or m.group(1) or "<anonymous>"
        body = m.group(2)
        body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
        for fm in re.finditer(r"([A-Za-z0-9_]+)\s+([A-Za-z0-9_*\s]+?)\s*;", body):
            ftype = " ".join(fm.group(2).split())
            if ftype in ("struct", "union"):
                continue
            out.append(f"STRUCT\t{name}\t{fm.group(1)}\t{ftype}")
    return out
'''

#: 抽取器块的**源码锚点**（手术刀的两端）。
BEGIN_ANCHOR = "#  结构体/联合体字段抽取（2026-10-24 重写）"
END_ANCHOR = "# ── 函数声明抽取 ──"

#: 修前实现必有的**代码级**特征串（证明手术体确实是"修前形态"）。
#: ⚠ 用**代码**特征串而不是那条正则的字面量：修后源码的注释里**引用**了那条
#:   正则（留作对照说明）⇒ 用字面量判会误报。
OLD_MARKERS = ['ftype = " ".join(fm.group(2).split())',
               'if ftype in ("struct", "union"):']
#: 修后实现必有的特征串（证明手术体确实换掉了新解析器）。
NEW_MARKERS = ["def _parse_specifiers(", "def _find_name_index(",
               "def normalize_type_tokens("]


# ── 被测模块的载入 ────────────────────────────────────────────────────────
def load_module():
    spec = importlib.util.spec_from_file_location("abi_under_test", ABI)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    sys.path.insert(0, TOOLS)
    try:
        spec.loader.exec_module(mod)
    finally:
        try:
            sys.path.remove(TOOLS)
        except ValueError:
            pass
    return mod


def build_prefix_source(src: str) -> str | None:
    """把现行 `tools/abi.py` 的源码**手术**成"修前等价"的版本。

    修法只有一处：把新的**声明符文法解析器**整块换回修前的那条正则 ⇒
    字段名与类型互换、数组字段整条丢失。

    ⚠ 锚点找不到 ⇒ 返回 None（**不许静默放过**：判别力不可证 ⇒ 判红）。
    """
    lines = src.split("\n")
    b = e = None
    for i, ln in enumerate(lines):
        if BEGIN_ANCHOR in ln and b is None:
            b = i
        if END_ANCHOR in ln and e is None:
            e = i
    if b is None or e is None or e <= b:
        return None
    return "\n".join(lines[:b] + OLD_EXTRACTOR.rstrip("\n").split("\n") + lines[e:])


def load_prefix_module():
    """构造并载入"修前等价"的 `abi` 模块（构造不出来 ⇒ 返回 None）。"""
    try:
        with open(ABI, encoding="utf-8") as f:
            src = f.read()
    except OSError:
        return None
    mutated = build_prefix_source(src)
    if mutated is None:
        return None
    mod = types.ModuleType("abi_prefix_under_test")
    mod.__file__ = ABI
    sys.path.insert(0, TOOLS)
    try:
        exec(compile(mutated, ABI, "exec"), mod.__dict__)
    finally:
        try:
            sys.path.remove(TOOLS)
        except ValueError:
            pass
    return mod


# ── 手术的逐字节复核 ──────────────────────────────────────────────────────
def surgery_proof(src: str, mutated: str) -> tuple[bool, str]:
    """证明手术**只切了抽取器那一处**（切错地方 ⇒ 差分不可证）。"""
    lines_s = src.split("\n")
    lines_m = mutated.split("\n")
    b_s = e_s = None
    for i, ln in enumerate(lines_s):
        if BEGIN_ANCHOR in ln and b_s is None:
            b_s = i
        if END_ANCHOR in ln and e_s is None:
            e_s = i
    if b_s is None or e_s is None or e_s <= b_s:
        return False, "锚点定位失败（抽取器块边界找不到）"
    # 手术体在**修后**源码里的位置：按内容找（修后源码里已无 BEGIN_ANCHOR）
    old_lines = OLD_EXTRACTOR.rstrip("\n").split("\n")
    old_block = "\n".join(old_lines)
    idx = mutated.find(old_block)
    if idx < 0:
        return False, "手术体在修后源码里找不到（手术未生效）"
    b_m = mutated[:idx].count("\n")
    e_m = b_m + len(old_lines)
    if e_m > len(lines_m):
        return False, "手术体行号越界"
    # ① 块**之外**必须逐字节相同
    head_s = "\n".join(lines_s[:b_s])
    head_m = "\n".join(lines_m[:b_m])
    tail_s = "\n".join(lines_s[e_s:])
    tail_m = "\n".join(lines_m[e_m:])
    if head_s != head_m:
        return False, "抽取器块**之前**的源码被改动（手术越界）"
    if tail_s != tail_m:
        return False, "抽取器块**之后**的源码被改动（手术越界）"
    # ② 手术体必须逐字等于 OLD_EXTRACTOR
    block_m = "\n".join(lines_m[b_m:e_m])
    if block_m.strip("\n") != OLD_EXTRACTOR.strip("\n"):
        return False, "手术体与 OLD_EXTRACTOR 不逐字相同"
    # ③ 特征串互斥（证明换掉的确实是新解析器）
    block_s = "\n".join(lines_s[b_s:e_s])
    if not all(mk in block_s for mk in NEW_MARKERS):
        return False, "修后抽取器块缺少新解析器特征串"
    if any(mk in block_s for mk in OLD_MARKERS):
        return False, "修后抽取器块里仍留着修前的正则"
    if not all(mk in block_m for mk in OLD_MARKERS):
        return False, "手术体里找不到修前的正则"
    if any(mk in block_m for mk in NEW_MARKERS):
        return False, "手术体里仍留着新解析器"
    # ④ 独立复核：公共前缀/后缀之外的差异必须**落在**抽取器块内
    p = 0
    while p < min(len(src), len(mutated)) and src[p] == mutated[p]:
        p += 1
    s = 0
    while s < min(len(src), len(mutated)) - p and src[-1 - s] == mutated[-1 - s]:
        s += 1
    mid_lo = p
    mid_hi = len(src) - s
    blk_lo = len("\n".join(lines_s[:b_s])) + 1
    blk_hi = len("\n".join(lines_s[:e_s])) + 1
    if mid_lo < blk_lo or mid_hi > blk_hi:
        return False, ("差异区间越出抽取器块（差异=[%d,%d) 块=[%d,%d)）"
                       % (mid_lo, mid_hi, blk_lo, blk_hi))
    return True, ("块外逐字节相同（前 %d 行 ＋ 后 %d 行）；差异区间 [%d,%d) ⊆ 抽取器块 [%d,%d)"
                  % (b_s, len(lines_s) - e_s, mid_lo, mid_hi, blk_lo, blk_hi))


# ── 独立计数判据（仓库级）：抽出的记录条数 ≥ 成员声明条数 ──────────────────
def count_member_decls(text: str) -> int:
    """**独立**数出公共头里结构体/联合体的成员声明条数（顶层 `;` 计一条）。

    ⚠ 与 `tools/abi.py` 的抽取器**完全独立**：这里只数声明条数，不解析字段名
      与类型 ⇒ 旧实现（丢记录）必然少于这个数 ⇒ 该判据对旧实现**有牙**。
    """
    total = 0
    for m in re.finditer(r"\btypedef\s+(?:struct|union)\b", text):
        i = m.end()
        while i < len(text) and text[i].isspace():
            i += 1
        if i < len(text) and (text[i].isalpha() or text[i] == "_"):
            while i < len(text) and (text[i].isalnum() or text[i] == "_"):
                i += 1
            while i < len(text) and text[i].isspace():
                i += 1
        if i >= len(text) or text[i] != "{":
            continue
        depth, j = 0, i
        while j < len(text):
            if text[j] == "{":
                depth += 1
            elif text[j] == "}":
                depth -= 1
                if depth == 0:
                    break
            j += 1
        body = text[i + 1:j]
        d, k = 0, 0
        for ch in body:
            if ch in "([{":
                d += 1
            elif ch in ")]}":
                d -= 1
            elif ch == ";" and d == 0:
                k += 1
        total += k
    return total


def real_public_headers() -> list[str]:
    out = []
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if fn.endswith((".h", ".hpp")):
                rel = os.path.relpath(os.path.join(root, fn), INC).replace("\\", "/")
                if not rel.startswith("XGUI/Cxx/"):
                    out.append(os.path.join(root, fn))
    return sorted(out)


# ── 主流程 ────────────────────────────────────────────────────────────────
def main() -> int:
    mod = load_module()
    tmp = tempfile.mkdtemp(prefix="xgui_abi_fields_neg_")
    fails: list[str] = []
    total = 0
    # ⚠ **夹具用完即删**：正常路径在收尾处 rmtree；异常路径由 atexit 兜底
    #   ⇒ 跑完（含中途抛异常）临时目录都不留 ⇒ 仓库工作区**零残留**。
    atexit.register(shutil.rmtree, tmp, True)

    def check(name: str, ok: bool, detail: str):
        print("  [%s] %s：%s" % ("OK " if ok else "BAD", name, detail))
        if not ok:
            fails.append(name)

    # 夹具落系统临时目录（**用完即删**；不依赖仓库任何文件）
    fixture_path = os.path.join(tmp, "fixture.h")
    with open(fixture_path, "w", encoding="utf-8") as f:
        f.write(FIXTURE)
    with open(fixture_path, encoding="utf-8") as f:
        fixture_text = f.read()
    clean = mod.strip_comments(fixture_text)
    type_names = mod.collect_type_names([clean])

    got = mod.extract_structs(clean, type_names)
    got_set = set(got)

    print("  夹具：%s（临时目录，用完即删）" % fixture_path)

    # ① 逐形态断言（期望值按 C 语义独立写出）
    for (grp, fname, ftype) in EXPECTED:
        total += 1
        rec = "STRUCT\t%s\t%s\t%s" % (grp, fname, ftype)
        check("形态抽取 %s.%s ⇒ %s" % (grp, fname, ftype), rec in got_set,
              "抽到=%s" % ("命中" if rec in got_set else
                          ("错值" if any(g.endswith("\t" + fname + "\t" + ftype)
                                         for g in got) else "缺失")))

    # ② 夹具上不得多抽（多抽 ⇒ 记录集不可信）
    total += 1
    check("夹具记录集无多余项", len(got) == len(EXPECTED),
          "抽出 %d 条 / 期望 %d 条" % (len(got), len(EXPECTED)))

    # ③ 注释不得影响抽取（注释里的名字不得出现）
    total += 1
    leaked = [g for g in got if "commentedOut" in g or "alsoCommented" in g]
    check("注释内容不进快照", not leaked, "泄漏 %d 条" % len(leaked))

    # ④ 字段名列必须是合法 C 标识符（或文档化的匿名成员形态）⇒ 结构上不可能错记
    total += 1
    idre = re.compile(r"^(?:[A-Za-z_]\w*|<anonymous-(?:struct|union)-\d+>)$")
    bad = []
    for g in got:
        parts = g.split("\t")
        if len(parts) != 4 or not idre.match(parts[2]):
            bad.append(g)
    check("字段名列恒为标识符（错记结构上不可能）", not bad,
          "越界 %d 条%s" % (len(bad), ("：" + bad[0]) if bad else ""))

    # ⑤ 规范化幂等
    total += 1
    nonidem = []
    for g in got:
        t = g.split("\t")[3]
        t2 = mod.normalize_type_tokens(mod.tokenize(t))
        if t2 != t:
            nonidem.append((t, t2))
    check("类型规范化幂等", not nonidem,
          "非幂等 %d 条%s" % (len(nonidem), ("：" + str(nonidem[0])) if nonidem else ""))

    # ⑥ ★ 阳性对照：修前等价实现 ＋ **同一**夹具 ⇒ 必须错记或丢失（绿→红差分）
    total += 1
    pre = load_prefix_module()
    if pre is None:
        check("阳性对照：修前等价实现必错", False,
              "**构造失败**（源码形态变了）⇒ 绿→红差分不可证")
    else:
        pre_got = pre.extract_structs(clean)
        pre_set = set(pre_got)
        missed = [e for e in EXPECTED if ("STRUCT\t%s\t%s\t%s" % e) not in pre_set]
        extra_pre = [g for g in pre_got if g not in got_set]
        check("阳性对照：修前等价实现必错（同一夹具）",
              bool(missed) or bool(extra_pre),
              "修前实现抽到 %d 条：期望 %d 条中命中 %d 条、缺失 %d 条；"
              "另有 %d 条是修后没有的（错记）"
              % (len(pre_got), len(EXPECTED), len(EXPECTED) - len(missed),
                 len(missed), len(extra_pre)))

    # ⑦ ★ 逐字节复核器：手术只切了抽取器那一处
    total += 1
    try:
        with open(ABI, encoding="utf-8") as f:
            src_now = f.read()
    except OSError as exc:
        check("手术只切抽取器一处（逐字节复核）", False, "读不到 %s：%s" % (ABI, exc))
    else:
        mutated = build_prefix_source(src_now)
        if mutated is None:
            check("手术只切抽取器一处（逐字节复核）", False, "手术体构造失败")
        else:
            ok, why = surgery_proof(src_now, mutated)
            check("手术只切抽取器一处（逐字节复核）", ok, why)

    # ⑧ ★ 仓库级独立计数判据：抽出的记录数 ≥ 成员声明条数（旧实现必红）
    total += 1
    headers = real_public_headers()
    if not headers:
        print("  [--] 仓库级计数判据：本副本没有公共头（include/XGUI 不存在）"
              "⇒ 显式跳过（不是失败）")
    else:
        decls = 0
        recs = 0
        pre_recs = 0
        for h in headers:
            with open(h, encoding="utf-8") as f:
                txt = f.read()
            c = mod.strip_comments(txt)
            decls += count_member_decls(c)
            names = mod.collect_type_names([c])
            recs += len(mod.extract_structs(c, names))
            if pre is not None:
                pre_recs += len(pre.extract_structs(c))
        check("仓库级：抽出记录数 ≥ 成员声明条数（独立计数）", recs >= decls,
              "抽出 %d 条 / 成员声明 %d 条；修前实现 %d 条 ⇒ %s"
              % (recs, decls, pre_recs,
                 "修前实现必红" if pre is not None and pre_recs < decls else "（修前也过 ⇒ 判据无牙！）"))

    print("")
    print("  条目 %d 条，失败 %d 条" % (total, len(fails)))
    if fails:
        for name in fails:
            print("    [BAD] %s" % name)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
