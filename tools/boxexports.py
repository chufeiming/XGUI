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

用法：
  python3 tools/boxexports.py --check            审计 include/XGUI/ 下全部公共头
  python3 tools/boxexports.py --self             量具自检（双向）
  python3 tools/boxexports.py --check --root DIR 审计指定树（默认：仓库根的 include/XGUI）
  python3 tools/boxexports.py --check --file 路径 只审计指定头
"""
import os
import re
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


def main(argv):
    args = argv[1:]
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
