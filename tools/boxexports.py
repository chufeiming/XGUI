#!/usr/bin/env python3
"""审计公共头盒式头「导出」字段：字段里提到的每个 token，是否能被该头的**真实导出符号**命中。

★ 为什么需要它（AGENTS §3.4 盒式头 ／ §3.3 度量纪律）：
  公共头盒式头的「导出」字段是读者获取"该头提供什么"的**唯一入口**。
  若它列了一个**并不存在**的符号 ⇒ 读者会去找一个不存在的 API ⇒ 属"**头在说谎**"族
  （与"正文与实现对不上"同一族，但发生在**元信息**层 ⇒ 更早被读到、更难被察觉）。
  ⇒ 该族此前**无任何常驻门禁覆盖** ⇒ 会再生 ⇒ 本工具负责把它**变成可判定的**。

★ 口径定义（随断言一起给出；缺口径的断言没有校准作用）：
  1. 真实导出符号集合 E ＝ 该头**去掉注释后**正文里出现过的形如 `[A-Z][A-Za-z0-9_]*`
     的标识符（覆盖类型名 / 函数名 / 宏名 / 枚举常量 / typedef 别名 / 句柄别名）。
  2. 盒式头「导出」字段按 顿号/逗号/分号/换行/斜杠 切成 token 列表
     （斜杠用于 `XgFoo_AskX/AskY` 这类简写 ⇒ 切成两个独立 token）。
  2b. token 允许带**说明词**（如 `XG_SUCCEEDED 宏`）⇒ 按空白切分，只取首段参与匹配。
  3. token t 的命中判据：把 t 里的 `*` 当 `.*` 构造正则，在 E 里找
       · **全名匹配**（t == s），或
       · **后缀匹配**（s 的末 len(t) 个字符匹配该正则 ⇒ 吃下 `XgFoo_AskY` 的简写 `AskY`）。
  4. 全部 token 命中 ⇒ 通过；否则逐条列出「查无此符号」⇒ **退出码 1**。

★ 工具自身的自检（--self，**双向**）：
  · 「正确头」必须 **0 失真**（防**误报**：否则量具可能"恒红"而被当成"缺陷多"）；
  · 「含假符号的虚拟头」必须**被抓到**（防**漏报**：否则量具可能"恒绿"）。
  ⇒ 只验其中一个方向都不算量具有效（见 23 篇台账 ⑫ 记的"量具必须自检、且自检须含反例"）。

★ 第二作用域：**层内面**（`src/**`）——**口径与公共面不是同一条规则**
  （负责人裁定 2026-10-24；已回写 01 篇 §3.1）：
  · **公共面**（`include/XGUI/**`）：「导出」字段 ＝ 该头**提供**的符号
    ⇒ 机器可核对的**符号清单** ⇒ **全部 token 都必须能在该头去注释后的正文里命中**。
  · **层内面**（`src/**`）：「导出」字段 ＝ 本 TU **对外暴露**的符号 ＋
    **相关说明（散文式）** ⇒ 常含跨文件符号、中文说明、命名空间限定与通配形态
    ⇒ **只判「虚构符号」**：字段里出现一个**形态像标识符**的名字，而**全仓代码**
    （去注释后）**根本不存在**该标识符 ⇒ 判红。
  ⇒ **为什么层内面不能套公共面的口径**：层内字段允许定义在本 TU 之外
    （跨文件引用**合法**）⇒ 公共面口径会**大量误报**；且层内字段**混有中文散文**
    ⇒ 散文词被当成 token ⇒ **噪声淹没真缺陷** ⇒ ⇒ **不做层内面的全量 token
    存在性清扫**（与"第二方向刻意不自动化"同一原则：高假阳性的判据＝把量具噪声
    当被测物缺陷）。
  ⇒ **默认 scope ＝ 公共面**（`--scope src` 才切层内面）
    ⇒ **公共面行为逐字不变**：`--check` 的输出（公共头数 / token 数 / 失真数 /
    逐条 BAD 行）与本工具落库前**逐字相同**。

★ 层内面「虚构符号」判据的**六条细则**（负责人裁定 2026-10-24）：
  ① **token 过滤**：只取**形态像标识符**的词（`[A-Za-z_][A-Za-z0-9_]*`，
     可带 `::` 与尾随 `*`）⇒ **中文散文词不参与**判定；
  ② **存在域 ＝ 全仓代码**（不是本文件）⇒ 跨文件引用**合法**；
  ③ **存在性匹配 ＝ 子串口径**（`*` 视作 `.*`）⇒ 同时吃下三种合法形态：
     **后缀简写**（`Pop` ⊂ `XgScope_Pop`）、**家族前缀**
     （`XgIButton` ⊂ `XgIButton_Create`）、**通配**（`XgState_*`）；
  ④ **候选符号集必须含小写开头的标识符**（**不能**沿用公共面工具的 `[A-Z]`
     起始限制）⇒ 层内导出大量是小写开头的函数/常量
     （`flexBreakLines` / `anchorEdgeValueValid` / `regexCompile` …）；
  ⑤ **C++ 关键字**（`namespace` 等）⇒ **不参与判定**（语言关键字，不是仓内
     "导出符号"）；
  ⑥ **命名空间限定名**（含 `::`，如 `xgui::text`、`xgui::text::TrueTypeFace`）
     ⇒ **不参与判定**（合法的 C++ 实体；仓内符号正则看不见命名空间本身）。

★ **误报清单（豁免清单）** ＝ `tools/boxexports_exempt.txt`：
  判据命中 **≠** 缺陷（台账纪律：「清单 ≠ 违规，命中数不是缺陷数」）⇒ 经**逐条
  读码裁决**判为合法的条目登记在此 ⇒ 量具每次运行**逐条列名**打印（豁免可见）
  ⇒ 且**缺理由的豁免行本身判红**（豁免清单不是"静默关门的开关"）。

★ 层内面判据的**已知漏报边界**（本工具**自陈**；"未命中" ≠ "字段全对"）：
  L1 **子串口径** ⇒ 「XgFoo」与「XgFooBar」**不可区分** ⇒ 近名符号会互相顶替；
  L2 存在域＝**全仓代码** ⇒ 名字在**别处**存在即算存在
     ⇒ **不校验「这个 TU 是否真的暴露了它」**（本 TU 没定义也算过）；
  L3 只判「列了没有」⇒ **不判「漏列」**（与公共面同：漏列假阳性过高 ⇒ 有意不判）；
  L4 只判"名字在仓里不存在"⇒ **不判同名异义 / 签名不符 / 可见性错标**；
  L5 中文散文**不参与**判定 ⇒ 散文描述了**错误的对象**时，判不出来；
  L6 细则 ⑤ 跳过 C++ 关键字 ⇒ 把关键字当符号写时，判不出来；
  L7 细则 ⑥ 跳过命名空间限定名 ⇒ 限定名写错（名字/命名空间）时，判不出来。

用法：
  python3 tools/boxexports.py --check            审计 include/XGUI/ 下全部公共头（默认 scope）
  python3 tools/boxexports.py --self             量具自检（双向，公共面）
  python3 tools/boxexports.py --check --root DIR 审计指定树（默认：仓库根的 include/XGUI）
  python3 tools/boxexports.py --check --file 路径 只审计指定头
  python3 tools/boxexports.py --check --scope src     层内面：审计 src/ 的「虚构符号」
  python3 tools/boxexports.py --self  --scope src     层内面量具自检（双向）
  python3 tools/boxexports.py --check --scope src --universe all
                                             诊断用：把 txt/ 散文也计入存在域（会削弱判据）
"""
import os
import re
import shutil
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SCAN = os.path.join("include", "XGUI")

BOX_FIELD = re.compile(r'^\*\s*(导出|Export)\s*[:：]')
BOX_NEXT = re.compile(r'^\*\s*[一-鿿]{2,8}\s*[:：]')
IDENT = re.compile(r'\b[A-Z][A-Za-z0-9_]*\b')


def strip_comments(text):
    """去掉块注释与行注释 ⇒ 注释里的符号**不算**导出（注释可以提及未导出的东西）。"""
    t = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    return re.sub(r'//[^\n]*', ' ', t)


def box_exports(text):
    """取盒式头「导出」字段的原文（可能跨多行；遇到下一个盒式头字段即止）。"""
    out = []
    collecting = False
    for line in text.split('\n'):
        s = line.strip()
        if BOX_FIELD.match(s):
            collecting = True
            out.append(s)
            continue
        if collecting:
            if s.startswith('*') and BOX_NEXT.match(s):
                break
            out.append(s)
            continue
        if out:
            break
    return '\n'.join(out)


def symbols(text):
    """该头的真实导出符号集合 E。"""
    return set(IDENT.findall(strip_comments(text)))


def tokens(field_text):
    """把「导出」字段切成 token 列表。"""
    body = '\n'.join(l.lstrip('*').strip() for l in field_text.split('\n'))
    body = re.sub(r'^\s*导出\s*[:：]\s*', '', body)
    body = body.replace('（', ' (').replace('）', ')')
    toks = []
    for part in re.split(r'[、,，；;\n]', body):
        part = part.strip()
        if not part:
            continue
        part = re.sub(r'\(.*?\)', '', part).strip()
        if not part:
            continue
        if '/' in part:
            for seg in part.split('/'):
                seg = seg.strip()
                if seg:
                    toks.append(seg.split()[0] if seg.split() else seg)
            continue
        toks.append(part.split()[0] if part.split() else part)
    return toks


def hits(tok, syms):
    """token 是否能被该头的真实符号命中（全名匹配 或 后缀匹配）。"""
    pattern = re.compile('^' + re.escape(tok).replace('\\*', '.*') + '$')
    for s in syms:
        if pattern.match(s):
            return True
        if len(s) >= len(tok) and pattern.match(s[-len(tok):]):
            return True
    return False


def audit_file(path):
    """返回该头的失真条目 [(path, token)]。"""
    with open(path, encoding='utf-8') as fh:
        text = fh.read()
    field = box_exports(text)
    if not field:
        return []
    syms = symbols(text)
    return [(path, t) for t in tokens(field) if not hits(t, syms)]


def defined_symbols(text):
    """本头**自己定义**的、可被「导出」字段描述的符号（第二方向判据的候选集）。

    口径（刻意收窄以压假阳性）：
      · `#define NAME`（排除 `XGUI_` 前缀的内部宏）
      · `typedef ... NAME;` 的末名
      · `typedef enum/struct NAME` 的标签名
      · 顶层函数名（行首返回类型 + 名字 + `(`），排除 static
    """
    body = strip_comments(text)
    out = set()
    for m in re.finditer(r'^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)', body, re.M):
        name = m.group(1)
        if not name.startswith('XGUI_'):
            out.add(name)
    for m in re.finditer(r'\btypedef\b[^;()]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*;', body):
        out.add(m.group(1))
    for m in re.finditer(r'\btypedef\s+(?:enum|struct|union)\s+([A-Za-z_][A-Za-z0-9_]*)', body):
        out.add(m.group(1))
    for m in re.finditer(r'^(?!static\b)(?:[A-Za-z_][A-Za-z0-9_ \*]*?)\b([A-Za-z_][A-Za-z0-9_]*)\s*\(', body, re.M):
        name = m.group(1)
        if name in ('if', 'for', 'while', 'switch', 'return', 'sizeof', 'defined'):
            continue
        out.add(name)
    return out


def covered(sym, toks):
    """该符号是否已被「导出」字段的某个 token 覆盖。

    ★ 方向别写反：问的是「**哪个 token 能命中这个符号**」（token 可能是简写后缀
    `Close`，也可能带通配 `XG_DIRECTION_*`）⇒ 判据是
    `exists t in toks: hits(t, {sym})`。
    （写成 `hits(sym, toks)` 会把"符号名比 token 长"误判成漏列 ⇒ 假阳性爆表。）
    """
    return any(hits(t, {sym}) for t in toks)


def missing_in_file(path, text, toks):
    """返回该头「有而没列」的符号 [(path, sym)]。"""
    out = []
    for sym in sorted(defined_symbols(text)):
        if not sym[0].isupper():
            continue
        if covered(sym, toks):
            continue
        out.append((path, sym))
    return out


def self_test():
    """量具自检（双向：既验不误报，也验不漏报）。"""
    good = """/*==============================================================================
 *  导出:   XgFoo、XgFoo_Bar/XgFoo_Baz
 *  线程:   ctx-confined
 *============================================================================*/
#ifndef X
#define X
typedef int XgFoo;
int XgFoo_Bar(void);
int XgFoo_Baz(void);
#endif
"""
    bad = good.replace("XgFoo_Bar/XgFoo_Baz", "XgFoo_Bar/XgFoo_Quux")
    tmpdir = os.environ.get("TMPDIR", "/tmp")
    good_path = os.path.join(tmpdir, "xgui_boxexports_good.h")
    bad_path = os.path.join(tmpdir, "xgui_boxexports_bad.h")
    ok = True
    try:
        with open(good_path, 'w', encoding='utf-8') as fh:
            fh.write(good)
        with open(bad_path, 'w', encoding='utf-8') as fh:
            fh.write(bad)
        r_good = audit_file(good_path)
        r_bad = audit_file(bad_path)
    finally:
        for p in (good_path, bad_path):
            if os.path.exists(p):
                os.remove(p)
    if r_good:
        print("  SELFTEST FAIL: 虚拟的『正确头』被判为失真 -> %s" % (r_good,))
        ok = False
    else:
        print("  SELFTEST ok: 正确头 0 失真（判据不误报）")
    if not any('Quux' in t for _, t in r_bad):
        print("  SELFTEST FAIL: 虚拟的『含假符号头』未被抓到 -> %s" % (r_bad,))
        ok = False
    else:
        print("  SELFTEST ok: 假符号 XgFoo_Quux 被抓到（判据有牙）")
    return ok


# ─────────────────────────────────────────────────────────────────────────────
# 层内面（scope = src）：「虚构符号」判据
# ─────────────────────────────────────────────────────────────────────────────
# ★ 口径（负责人裁定 2026-10-24；01 篇 §3.1）的三条细则：
#   ① **token 过滤**：只取**形态像标识符**的词 ⇒ 中文散文词**不参与**判定；
#   ② **存在域 ＝ 全仓代码**（不是本文件）⇒ 跨文件引用**合法**；
#   ③ **存在性匹配 ＝ 子串口径**（`*` 视作 `.*`）⇒ 同时吃下三种合法形态：
#      **后缀简写**（`Pop` ⊂ `XgScope_Pop`）、**家族前缀**
#      （`XgIButton` ⊂ `XgIButton_Create`）、**通配**（`XgState_*`）。
#
# ★ 存在域为何**不含** `txt/`（设计散文）与 `tools/`（工具自身）—— 两条实证理由：
#   · 散文里的名字是"**被描述**的 API"，不是"**存在**的符号" ⇒ 实测：
#     `XgA11yState` 在仓内只出现于（a）公共头的「变更」注释、（b）本 TU 的
#     「导出」字段自身、（c）台账 .md ⇒ 若把散文计入存在域，它会被自己的散文
#     **洗白** ⇒ 判据失牙。
#   · 工具自身（含自检夹具里的**虚构**符号）计入 ⇒ 自检的反例被自己的源码顶掉。
SRC_SCAN_SUBDIR = "src"
EXEMPT_FILE = os.path.join("tools", "boxexports_exempt.txt")
SRC_EXT = (".h", ".hpp", ".hh", ".hxx", ".inc", ".inl", ".ipp",
           ".c", ".cc", ".cpp", ".cxx", ".m", ".mm")
UNIVERSE_SUBDIRS = ("src", "include", "tests", "examples")
UNIVERSE_EXT = SRC_EXT + (".py",)
UNIVERSE_ALL_SUBDIRS = UNIVERSE_SUBDIRS + ("txt", "docs")
UNIVERSE_ALL_EXT = UNIVERSE_EXT + (".md", ".txt")
UNIVERSE_SKIP_DIRS = (".git", "build", "build-release", "build-debug", "build-fuzz",
                      "__pycache__", ".vs", ".vscode", ".idea")
# token 形态：标识符（可带 `::` 命名空间限定），尾随可带 `*`（通配）。
TOKEN_RE = re.compile(
    r"[A-Za-z_][A-Za-z0-9_]*(?:::[A-Za-z_][A-Za-z0-9_]*)*(?:::\*)?\*?[A-Za-z0-9_]*")
# 存在域里的符号形态：标识符（可带 `::` 限定）—— `*` 不是合法符号名的一部分。
UNIVERSE_SYM_RE = re.compile(
    r"[A-Za-z_][A-Za-z0-9_]*(?:::[A-Za-z_][A-Za-z0-9_]*)*")
# 盒式头结束行（`*====…*/` 或 `*----…`）⇒ 层内面取字段时的安全网。
BOX_END_LINE = re.compile(r"^\*[-=*]*\*/?$")

# ── 细则 ⑤：C++ 关键字 ⇒ **不参与判定**（语言关键字，不是仓内"导出符号"）─────
CPP_KEYWORDS = frozenset("""
alignas alignof and and_eq asm auto bitand bitor bool break case catch char
char8_t char16_t char32_t class compl concept const consteval constexpr
constinit const_cast continue co_await co_return co_yield decltype default
delete do double dynamic_cast else enum explicit export extern false float
for friend goto if inline int long mutable namespace new noexcept not not_eq
nullptr operator or or_eq private protected public register reinterpret_cast
requires return short signed sizeof static static_assert static_cast struct
switch template this thread_local throw true try typedef typeid typename
union unsigned using virtual void wchar_t while xor xor_eq
""".split())

# ── 细则 ⑥：命名空间限定名（含 `::`）⇒ **不参与判定** ────────────────────────
#   （合法的 C++ 实体；仓内符号正则看不见命名空间本身 ⇒ 判它＝判不准。）
QUALIFIED = "::"


def strip_comments_keep_lines(text):
    """去注释但**保留换行** ⇒ 行号不变。

    ★ 借 `tools/lint.py` 的教训（2026-10-23 实测）：量具报的行号必须是**真实行号**，
      否则它比没有量具更坏（当时整段删块注释 ⇒ 行号整体偏移 30 行）。
    """
    def _blank(m):
        return re.sub(r'[^\n]', ' ', m.group(0))
    t = re.sub(r'/\*.*?\*/', _blank, text, flags=re.S)
    return re.sub(r'//[^\n]*', lambda m: ' ' * len(m.group(0)), t)


def box_export_lines(text):
    """层内面专用：取盒式头「导出」字段的**逐行**内容 [(行号, 行文本)]。

    ★ 刻意**不复用** `box_exports()`：公共面路径必须**逐字不变**（硬约束：
      `--check` 输出与落库前完全相同）⇒ 层内面另起一份实现，
      避免"复用导致公共面漂移"的可能。
    ★ 另加一条**安全网**：遇到盒式头结束行即止 ⇒ 防止某个文件的盒头缺字段时，
      「导出」字段一路吞到文件末尾 ⇒ 把整份代码的标识符都当成 token。
    """
    out = []
    collecting = False
    for i, line in enumerate(text.split('\n')):
        s = line.strip()
        if BOX_FIELD.match(s):
            collecting = True
            out.append((i + 1, s))
            continue
        if collecting:
            if s.startswith('*') and BOX_NEXT.match(s):
                break
            if BOX_END_LINE.match(s):
                break
            out.append((i + 1, s))
            continue
        if out:
            break
    return out


def build_universe(root, subdirs, exts):
    """构建存在域：全仓**代码**去注释后的标识符集合。

    返回 (符号集合, 参与文件数, {子目录: 文件数})。
    """
    syms = set()
    nfiles = 0
    per_dir = {}
    for sub in subdirs:
        base = os.path.join(root, sub)
        if not os.path.isdir(base):
            continue
        cnt = 0
        for dirpath, dirs, files in os.walk(base):
            dirs[:] = [d for d in dirs if d not in UNIVERSE_SKIP_DIRS]
            for name in sorted(files):
                if not name.endswith(exts):
                    continue
                path = os.path.join(dirpath, name)
                try:
                    with open(path, encoding='utf-8', errors='ignore') as fh:
                        text = fh.read()
                except OSError:
                    continue
                nfiles += 1
                cnt += 1
                syms.update(UNIVERSE_SYM_RE.findall(strip_comments_keep_lines(text)))
        if cnt:
            per_dir[sub] = cnt
    return syms, nfiles, per_dir


def token_exists(tok, universe):
    """token 在存在域里**是否存在**（子串口径；`*` 视作 `.*`）。"""
    pattern = re.compile(re.escape(tok).replace('\\*', '.*'))
    for s in universe:
        if pattern.search(s):
            return True
    return False


def load_exemptions(path):
    """读工具的**误报清单**（豁免清单）⇒ (豁免集合 {(路径, token)}, 无理由的坏行, 明细)。

    ★ 为什么要有它：判据命中 ≠ 缺陷（台账纪律：「清单 ≠ 违规，命中数不是缺陷数」）。
      经**逐条读码裁决**判为合法的条目 ⇒ 登记进来 ⇒ 工具**自报**（每次输出逐条
      列名）⇒ 豁免**不是静默的**：它被写在量具的输出里。
    ★ 每条豁免**必须**写理由（`#` 之后）⇒ **无理由的行本身判红**
      （否则"加一行就把判据静默关掉"⇒ 又是一个静默缺口）。
    ★ 清单**为空是合法状态**。
    ★ 格式（每行一条）：`<相对路径> <token> # 理由`
    """
    exempt = set()
    bad = []
    rows = []
    if not os.path.exists(path):
        return exempt, bad, rows
    with open(path, encoding='utf-8') as fh:
        for lineno, raw in enumerate(fh, 1):
            line = raw.strip()
            if not line or line.startswith('#'):
                continue
            body, sep, reason = line.partition('#')
            reason = reason.strip()
            parts = body.split()
            if len(parts) < 2 or not reason:
                bad.append((lineno, line))
                continue
            exempt.add((parts[0], parts[1]))
            rows.append((lineno, parts[0], parts[1], reason))
    return exempt, bad, rows


def audit_src_tree(root, scan_dir, universe, exempt=None):
    """审计一棵层内文件树 ⇒ (扫描文件数, 带字段文件数, token 统计, 虚构条目列表)。

    token 统计 ＝ (总 token 数, 参与判定的 token 数, 跳过的关键字数,
                   跳过的限定名数, 已豁免数)
    虚构条目 ＝ [(相对路径, 行号, token)]
    """
    exempt = exempt or set()
    files = []
    for dirpath, dirs, names in os.walk(scan_dir):
        dirs[:] = [d for d in dirs if d not in UNIVERSE_SKIP_DIRS]
        for name in sorted(names):
            if name.endswith(SRC_EXT):
                files.append(os.path.join(dirpath, name))
    files.sort()
    n_field = 0
    n_tok = 0
    n_judged = 0
    n_kw = 0
    n_qual = 0
    n_exempt = 0
    bad = []
    for path in files:
        with open(path, encoding='utf-8') as fh:
            text = fh.read()
        lines = box_export_lines(text)
        if not lines:
            continue
        n_field += 1
        for lineno, line in lines:
            body = line.lstrip('*').strip()
            body = re.sub(r'^(导出|Export)\s*[:：]\s*', '', body)
            for m in TOKEN_RE.finditer(body):
                tok = m.group(0)
                n_tok += 1
                # 细则 ⑤：C++ 关键字不参与判定
                if tok in CPP_KEYWORDS:
                    n_kw += 1
                    continue
                # 细则 ⑥：命名空间限定名不参与判定
                if QUALIFIED in tok:
                    n_qual += 1
                    continue
                n_judged += 1
                rel = os.path.relpath(path, root).replace('\\', '/')
                if (rel, tok) in exempt:
                    n_exempt += 1
                    continue
                if not token_exists(tok, universe):
                    bad.append((rel, lineno, tok))
    return (len(files), n_field, (n_tok, n_judged, n_kw, n_qual, n_exempt), bad)


# ── 层内面量具自检夹具（**不入构建**；只存在于临时目录）────────────────────────
SELFTEST_SRC_PHANTOM = "XgBoxSrcSelftestPhantom"

SELFTEST_SRC_GOOD = """/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   SelfTestVirtualGood.cpp
 *  模块:   widget（L7 控件与样式） / selftest（层内面量具自检夹具）
 *  职责:   层内面「虚构符号」判据的**正向**夹具（**不参与任何构建**）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      虚拟层内文件：字段里列的符号**全部真实存在**（含**跨文件**符号与
 *      **后缀简写** `Pop`、**通配** `XgA11y_*`）⇒ 审计必须 **0 失真**
 *      ⇒ 这条断言防的是**误报**（否则量具可能"恒红"而被当成"缺陷多"）。
 *------------------------------------------------------------------------------
 *  依赖:   无（夹具不入构建）
 *  导出:   XgA11yRole、XgScope_Push、Pop、XgA11y_*、XgStatus
 *  不变量: 无（夹具不入构建）
 *  线程:   immutable（夹具不入构建）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（层内面量具自检夹具）
 *============================================================================*/
"""

SELFTEST_SRC_BAD = SELFTEST_SRC_GOOD.replace(
    "SelfTestVirtualGood.cpp", "SelfTestVirtualBad.cpp").replace(
    "XgA11yRole、XgScope_Push、Pop、XgA11y_*、XgStatus",
    "XgA11yRole、" + SELFTEST_SRC_PHANTOM)


def self_test_src(root):
    """层内面量具自检（**双向**：既验不误报，也验不漏报）。"""
    universe, _n, _per = build_universe(root, UNIVERSE_SUBDIRS, UNIVERSE_EXT)
    ok = True
    if not universe:
        print("  SELFTEST FAIL: 存在域为空 ⇒ 判据无法工作（根目录不对？）")
        return False
    # ★ 反例的前提：虚构符号**必须**不在存在域里，否则反例自证失效。
    if token_exists(SELFTEST_SRC_PHANTOM, universe):
        print("  SELFTEST FAIL: 反例用的虚构符号 %s 竟已存在于存在域"
              "（夹具失效 ⇒ 换名字）" % SELFTEST_SRC_PHANTOM)
        return False
    tmpdir = os.path.join(root, "build", ".boxexports_selftest")
    try:
        os.makedirs(tmpdir, exist_ok=True)
    except OSError:
        tmpdir = os.path.join(os.environ.get("TMPDIR", "/tmp"), "xgui_boxexports_selftest")
        os.makedirs(tmpdir, exist_ok=True)
    good_dir = os.path.join(tmpdir, "good")
    bad_dir = os.path.join(tmpdir, "bad")
    exempt_path = os.path.join(tmpdir, "exempt.txt")
    try:
        os.makedirs(good_dir, exist_ok=True)
        os.makedirs(bad_dir, exist_ok=True)
        with open(os.path.join(good_dir, "SelfTestVirtualGood.cpp"), 'w',
                  encoding='utf-8') as fh:
            fh.write(SELFTEST_SRC_GOOD)
        with open(os.path.join(bad_dir, "SelfTestVirtualBad.cpp"), 'w',
                  encoding='utf-8') as fh:
            fh.write(SELFTEST_SRC_BAD)
        _nf, _nfd, _st, r_good = audit_src_tree(root, good_dir, universe)
        _nf, _nfd, _st, r_bad = audit_src_tree(root, bad_dir, universe)
        # ── 方向 3：误报清单（豁免）机制必须**真的会豁免**，且**无理由的行判红** ──
        # ★ 键 ＝ (相对 root 的路径, token) ⇒ 必须用**实际相对路径**，
        #   否则临时目录位置一变就匹配不上（自检会假红）。
        rel_bad = os.path.relpath(
            os.path.join(bad_dir, "SelfTestVirtualBad.cpp"), root).replace('\\', '/')
        with open(exempt_path, 'w', encoding='utf-8') as fh:
            fh.write("%s %s # 自检用豁免（理由必填）\n"
                     % (rel_bad, SELFTEST_SRC_PHANTOM))
            fh.write("%s SomeOtherToken\n" % rel_bad)   # 缺理由 ⇒ 坏行
        ex_set, ex_bad, _rows = load_exemptions(exempt_path)
        _nf, _nfd, _st, r_exempt = audit_src_tree(root, bad_dir, universe, exempt=ex_set)
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)
    if r_good:
        print("  SELFTEST FAIL: 虚拟的『正确层内文件』被判为失真 -> %s" % (r_good,))
        ok = False
    else:
        print("  SELFTEST ok: 正确层内文件 0 失真（判据不误报）")
    hit = [b for b in r_bad if b[2] == SELFTEST_SRC_PHANTOM]
    if not hit:
        print("  SELFTEST FAIL: 虚拟的『含虚构符号的层内文件』未被抓到 -> %s" % (r_bad,))
        ok = False
    else:
        print("  SELFTEST ok: 虚构符号 %s 被抓到（判据有牙）：%s:%d"
              % (SELFTEST_SRC_PHANTOM, hit[0][0], hit[0][1]))
    if r_exempt:
        print("  SELFTEST FAIL: 已登记豁免的条目仍被判为失真 -> %s" % (r_exempt,))
        ok = False
    else:
        print("  SELFTEST ok: 误报清单里的条目被正确豁免（豁免机制有牙）")
    if not ex_bad:
        print("  SELFTEST FAIL: 缺理由的豁免行未被判红（豁免清单会变成静默关门的开关）")
        ok = False
    else:
        print("  SELFTEST ok: 缺理由的豁免行被判红（豁免清单不是静默开关）")
    return ok


def run_src_scope(root, args):
    """层内面「虚构符号」审计的主流程。"""
    scan_sub = SRC_SCAN_SUBDIR
    if '--scan' in args:
        i = args.index('--scan') + 1
        if i < len(args):
            scan_sub = args[i]
    scan_dir = os.path.join(root, scan_sub)
    if not os.path.isdir(scan_dir):
        print("=> SKIPPED(77): 扫描根不存在：%s（环境未就绪 ⇒ 不判绿）" % scan_dir)
        return 77
    subdirs = UNIVERSE_SUBDIRS
    exts = UNIVERSE_EXT
    umode = 'code'
    if '--universe' in args:
        i = args.index('--universe') + 1
        if i < len(args):
            umode = args[i]
    if umode == 'all':
        subdirs = UNIVERSE_ALL_SUBDIRS
        exts = UNIVERSE_ALL_EXT
    elif umode != 'code':
        print("未知 --universe 取值：%s（可选：code | all）" % umode)
        return 2
    universe, n_univ, per_dir = build_universe(root, subdirs, exts)
    if not universe:
        print("=> SKIPPED(77): 存在域为空（无法判定 ⇒ 不判绿）")
        return 77

    exempt, ex_bad, ex_rows = load_exemptions(os.path.join(root, EXEMPT_FILE))
    n_files, n_field, stats, bad = audit_src_tree(root, scan_dir, universe, exempt=exempt)
    n_tok, n_judged, n_kw, n_qual, n_exempt = stats

    print("层内面「导出」字段『虚构符号』审计（scope = src）")
    print("扫描根 = %s" % scan_dir)
    print("存在域 = 全仓代码（%s；去注释后）｜参与文件 = %d｜符号数 = %d"
          % (" + ".join(subdirs), n_univ, len(universe)))
    print("存在域逐目录文件数 = %s"
          % ", ".join("%s:%d" % (k, per_dir[k]) for k in sorted(per_dir)))
    print("扫描的层内文件数 = %d" % n_files)
    print("带「导出」字段的层内文件数 = %d" % n_field)
    print("核对 token 总数 = %d" % n_tok)
    print("  ├ 参与判定的 token 数 = %d" % n_judged)
    print("  ├ 跳过：C++ 关键字（细则 ⑤）= %d" % n_kw)
    print("  ├ 跳过：命名空间限定名（细则 ⑥）= %d" % n_qual)
    print("  └ 跳过：误报清单已豁免 = %d" % n_exempt)
    print("虚构符号条目数 = %d" % len(bad))
    for rel, lineno, tok in bad:
        print("  BAD %s:%d  %s" % (rel, lineno, tok))
    if bad:
        print()
        print("=> RED: 层内面「导出」字段存在**全仓代码里根本不存在**的符号"
              "（头在说谎：字段指向了一个不存在的对象）")

    print()
    print("误报清单（%s）：登记 %d 条｜本次生效 %d 条"
          % (EXEMPT_FILE, len(ex_rows), n_exempt))
    for lineno, rel, tok, reason in ex_rows:
        print("  EXEMPT %s:%d  %s %s  # %s" % (EXEMPT_FILE, lineno, rel, tok, reason))
    if ex_bad:
        print("  ★ 豁免行缺理由（判红）：%s" % (ex_bad,))

    print()
    print("本判据的**已知漏报边界**（自陈；「未命中」≠「字段全对」）：")
    print("  L1 子串口径 ⇒ 「XgFoo」与「XgFooBar」不可区分 ⇒ 近名符号互相顶替；")
    print("  L2 存在域＝全仓代码 ⇒ 名字在**别处**存在即算存在"
          "（不校验本 TU 是否真暴露它）；")
    print("  L3 只判「列了没有」⇒ **不判「漏列」**（漏列假阳性过高 ⇒ 有意不判）；")
    print("  L4 只判名字不存在 ⇒ 不判同名异义 / 签名不符 / 可见性错标；")
    print("  L5 中文散文不参与判定 ⇒ 散文描述了错误对象时判不出来；")
    print("  L6 细则 ⑤ 跳过 C++ 关键字 ⇒ 字段把关键字当符号写时判不出来；")
    print("  L7 细则 ⑥ 跳过命名空间限定名 ⇒ 限定名写错（名字/命名空间）时判不出来。")

    # ── 静默缺口防护：扫描面缺失**不得**当绿（AGENTS §3.3）─────────────────────
    if n_field == 0:
        print()
        print("=> RED: 未扫到任何带「导出」字段的层内文件（扫描面缺失？）"
              "⇒ 恒绿而无判定 ⇒ 不判绿")
        return 1

    if ex_bad:
        print()
        print("=> RED: 误报清单里有**缺理由**的豁免行 ⇒ 豁免清单会变成"
              "「静默关门的开关」⇒ 判红")
        return 1

    if bad:
        return 1
    print()
    print("=> GREEN: 层内面「导出」字段无虚构符号")
    return 0


def main(argv):
    args = argv[1:]
    # ── scope 分派（默认 ＝ 公共面 ⇒ 公共面行为逐字不变）─────────────────────
    scope = 'public'
    if '--scope' in args:
        i = args.index('--scope') + 1
        if i >= len(args):
            print("--scope 需要取值（public | src）")
            return 2
        scope = args[i]
    if scope not in ('public', 'src'):
        print("未知 scope：%s（可选：public | src）" % scope)
        return 2
    if scope == 'src':
        root = REPO_ROOT
        if '--root' in args:
            j = args.index('--root') + 1
            if j < len(args):
                root = args[j]
        if '--self' in args:
            return 0 if self_test_src(root) else 1
        if '--help' in args or '-h' in args:
            print(__doc__)
            return 0
        return run_src_scope(root, args)
    # ── 公共面路径（**逐字**保持落库前行为）────────────────────────────────
    if '--self' in args:
        return 0 if self_test() else 1
    if '--help' in args or '-h' in args:
        print(__doc__)
        return 0

    targets = []
    if '--file' in args:
        targets.append(args[args.index('--file') + 1])
    else:
        root = args[args.index('--root') + 1] if '--root' in args else REPO_ROOT
        scan_dir = os.path.join(root, DEFAULT_SCAN)
        for dirpath, _dirs, files in os.walk(scan_dir):
            for name in sorted(files):
                if name.endswith('.h'):
                    targets.append(os.path.join(dirpath, name))
        targets.sort()

    n_hdr = 0
    n_tok = 0
    bad = []
    missing = []
    for path in targets:
        with open(path, encoding='utf-8') as fh:
            text = fh.read()
        field = box_exports(text)
        if not field:
            continue
        n_hdr += 1
        toks = tokens(field)
        n_tok += len(toks)
        bad.extend(audit_file(path))
        missing.extend(missing_in_file(path, text, toks))

    print("带「导出」字段的公共头数 = %d" % n_hdr)
    print("核对 token 总数 = %d" % n_tok)
    print("查无此符号的条目数 = %d" % len(bad))
    for path, tok in bad:
        print("  BAD %-52s %s" % (path, tok))
    if bad:
        print("=> RED: 盒式头「导出」字段与该头实际提供的符号对不上（头在说谎）")

    # ── 第二方向：「有而没列」（漏列）—— **刻意不自动化** ───────────────────────
    # ★ 头在说谎有**两个方向**：列了没有（本工具判）／有而没列（**本工具不判**）。
    #   为什么不做：自动判「漏列」的假阳性过高（内部限额宏、include 引入的类型、
    #   未列入「导出」是有意为之的辅助符号……）⇒ 实测假阳性量级远超真阳性
    #   ⇒ 保留一个高假阳性的判据＝**把量具的噪声当成被测物的缺陷**。
    #   ⇒ 处置：第二方向**按人工裁决**做（逐头核对「导出」字段 vs 实际定义），
    #   本工具只承担**第一个方向**（可机械判、无歧义）。
    #   登记：人工裁决已发现并**已补齐**的漏列见仓内台账（23 篇）对应条目。
    print()
    print("第二方向（漏列：有而没列）本工具**不判** ⇒ 须人工逐头核对"
          "（自动判据假阳性过高，保留即噪声）")

    # ── 静默缺口防护：扫描面缺失**不得**当绿（AGENTS §3.3）─────────────────────
    if n_hdr == 0:
        print()
        print("=> RED: 未扫到任何带「导出」字段的公共头（扫描面缺失？）"
              "⇒ 恒绿而无判定 ⇒ 不判绿")
        return 1

    if bad:
        return 1
    print()
    print("=> GREEN: 全部「导出」字段 token 均可在对应头的真实符号中命中")
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
