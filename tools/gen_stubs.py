#!/usr/bin/env python3
# =============================================================================
#  XGUI — 骨架期桩实现生成器
#
#  纪律来源（18 篇 §2.1 第 3 条）：
#    「骨架期不伪成功：未实现的 API 返回 XG_NOT_IMPLEMENTED（MILD 级），绝不返回 OK」
#    「链接期缺符号 = 未登记实现；运行期返回该码 = 已登记未实现」
#
#  所以"接口先行"冻结了 54 个公共头之后，**每一个**导出函数都必须有实现：
#  否则它就是**幽灵 API**（公共头有声明、src 无实现）——门禁 G-幽灵 判红。
#
#  手写几百个桩既慢又易错 ⇒ 本工具从公共头**机械生成**桩实现：
#    · 已在 src/（非 src/Stubs）实现的函数 → **跳过**（不生成，避免符号冲突）
#    · 其余 → 生成返回 XG_NOT_IMPLEMENTED 的桩
#    · 出参写零值（避免调用方读到未初始化内存——这是"失败也必须干净"的纪律）
#
#  用法：
#      python3 tools/gen_stubs.py            # 生成/更新 src/Stubs/（并删除过期桩文件）
#      python3 tools/gen_stubs.py --check    # 只校验是否与公共头同步（CI 用）
#      python3 tools/gen_stubs.py --selftest # 自检（临时目录里跑，绝不写仓库）
#      python3 tools/gen_stubs.py --stubs-dir DIR   # 指定桩目录（默认 src/Stubs/）
#
#  ⚠ **重新生成会覆盖 src/Stubs/**：真实实现落地后重新跑一次即可自动摘掉对应桩。
#
#  ⚠ **过期桩文件会被删除**（补齐"只写不删"的缺口）：
#     某层剩余桩数归零后，`src/Stubs/<layer>_stubs.cpp` 就是**过期文件**
#     （其中每个函数都已有真实实现）⇒ 正常运行模式**删除**它；
#     `--check` 模式**判红并点名**（"过期 ≠ 同步"，过期文件必须删）。
#     为何必须删：静态归档的**链接顺序**决定谁提供符号 ⇒ 一旦有人把
#     `xgui_stubs` 链进任何可执行文件，桩会**遮蔽真实实现**（链接期
#     **不报重复符号**）⇒ 整个窗口层静默返回 XG_NOT_IMPLEMENTED（假死）——
#     典型的"静默失效"。
#     ⚠ 只有 `<layer>_stubs.cpp` 会被删；该层**仍有**剩余桩的文件走
#       "重写/判红"路径（内容不同步），不是删除路径。
# =============================================================================
"""XGUI 骨架期桩实现生成器。"""

from __future__ import annotations

import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cdecl  # noqa: E402  公共头解析共享库（extern "C" 块的配平扫描）

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
SRC = os.path.join(REPO, "src")
STUBS = os.path.join(SRC, "Stubs")

#: 本工具生成的桩文件名形如 `<layer>_stubs.cpp`（**只有**这种命名会被删）。
STUB_FILE_RE = re.compile(r"^([A-Za-z0-9_]+)_stubs\.cpp$")

# ── 解析 ──────────────────────────────────────────────────────────────────
EXTERN_C = re.compile(r'extern\s+"C"\s*\{')
DECL = re.compile(
    r"^[A-Za-z_][A-Za-z0-9_ \*]*?\b(Xg[A-Za-z0-9_]+)\s*\(([^;{]*?)\)\s*;",
    re.M | re.S)


def extern_c_blocks(text: str) -> list[str]:
    """提取所有 `extern "C" { ... }` 块的**内容**。

    ⚠ **不能用正则的 `\\n\\}` 收尾**：块内第一个结构体/枚举定义的闭合
    花括号就在行首（`} XgAppConfig;`），非贪婪匹配会在那里截断——
    结果是"块里只找得到第一个结构体之前的声明"，几百个函数里只解析出
    几十个。故此处用**花括号配平**扫描。
    """
    blocks: list[str] = []
    for m in EXTERN_C.finditer(text):
        i = m.end() - 1  # 指向 '{'
        depth = 0
        start = i + 1
        while i < len(text):
            if text[i] == "{":
                depth += 1
            elif text[i] == "}":
                depth -= 1
                if depth == 0:
                    blocks.append(text[start:i])
                    break
            i += 1
    return blocks


def split_params(raw: str) -> list[str]:
    """按顶层逗号切分参数表（忽略括号内的逗号，如函数指针参数）。"""
    out: list[str] = []
    depth = 0
    cur = ""
    for ch in raw:
        if ch in "([":
            depth += 1
        elif ch in ")]":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def param_name(p: str) -> str | None:
    """取参数名（跳过无名参数与函数指针参数）。"""
    p = p.strip()
    if not p or p == "void":
        return None
    if "(" in p:  # 函数指针参数：形如 `void (*fn)(int)`
        m = re.search(r"\(\s*\*\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)", p)
        return m.group(1) if m else None
    m = re.search(r"([A-Za-z_][A-Za-z0-9_]*)\s*(\[\s*\d*\s*\])?$", p)
    return m.group(1) if m else None


def param_is_out_ptr(p: str) -> bool:
    """判断是否是出参（非常量指针）。"""
    p = p.strip()
    if "(" in p:
        return False
    if "*" not in p:
        return False
    # 取 * 之前的部分：若含 const 则是入参
    head = p.split("*", 1)[0]
    return "const" not in head


def param_type_name(p: str) -> str:
    """取参数的类型名（不含指针与数组后缀）。"""
    p = p.strip()
    if "(" in p:
        return ""
    base = p.split("*", 1)[0].strip()
    base = re.sub(r"\b(const|struct|unsigned|signed)\b", " ", base).strip()
    parts = base.split()
    return parts[-1] if parts else ""


def scan_typedefs(inc: str | None = None) -> tuple[set[str], set[str]]:
    """扫描公共头，返回 (完整结构体名, 完整枚举名)。

    ⚠ **必须用花括号配平**，不能用正则的 `\\{.*?\\}`：形如
    `typedef struct XgEvent { ... union { ... } u; } XgEvent;` 里，
    非贪婪匹配会在**内层 union 的 `}`** 处停下，捕获到 "u" 而不是 "XgEvent"——
    于是该结构体没被登记 ⇒ 按结构体返回值生成的桩会写出 `return XgEvent{};`
    （字段缺失 ⇒ 编译错），或退化成 `return (XgEvent)0;`（对结构体非法）。
    """
    structs: set[str] = set()
    enums: set[str] = set()
    inc = inc or INC

    for root, _dirs, files in os.walk(inc):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            with open(os.path.join(root, fn), encoding="utf-8") as f:
                text = f.read()
            # 完整结构体 / 枚举：花括号配平
            for kw, bucket in (("struct", structs), ("enum", enums)):
                for m in re.finditer(r"typedef\s+%s\s+[A-Za-z0-9_]*\s*\{" % kw, text):
                    i = m.end() - 1
                    depth = 0
                    while i < len(text):
                        if text[i] == "{":
                            depth += 1
                        elif text[i] == "}":
                            depth -= 1
                            if depth == 0:
                                break
                        i += 1
                    tail = text[i + 1:i + 80]
                    tm = re.match(r"\s*([A-Za-z_][A-Za-z0-9_]*)\s*;", tail)
                    if tm:
                        bucket.add(tm.group(1))
    return structs, enums


def return_default(ret: str) -> tuple[str, bool]:
    """返回 (返回语句, 是否需要 return)。

    ⚠ 判定"枚举 vs 结构体"**必须**查类型表：形如 `XgColor` 的名字既可能是
    枚举也可能是结构体，靠命名猜不得。误判为枚举会生成 `return (XgColor)0;`
    —— 对结构体触发 missing-field-initializers 编译错误。
    """
    ret = ret.strip()
    if ret == "void":
        return "", False
    if ret == "XgStatus":
        return "    return XG_NOT_IMPLEMENTED;", True
    if ret == "bool":
        return "    return false;", True
    if "*" in ret:
        return "    return NULL;", True
    if ret in ENUM_TYPES:
        return f"    return ({ret})0;", True
    if ret in STRUCT_TYPES:
        # 结构体：值初始化（零值），不用聚合初始化以免触发缺字段告警
        return f"    return {ret}{{}};", True
    if re.match(r"^Xg[A-Za-z0-9_]+$", ret):
        # 其余 Xg* 名字：句柄别名（uint64_t）或其它标量别名，0 是合法零值
        return f"    return ({ret})0;", True
    if ret in ("int32_t", "uint32_t", "int64_t", "uint64_t", "float", "double",
               "size_t", "int", "unsigned"):
        return "    return 0;", True
    return "    return 0;", True


def collect_decls(inc: str | None = None) -> dict[str, list[tuple[str, str, str, str]]]:
    """头相对路径 → [(返回类型, 函数名, 参数表, 头相对路径)]"""
    out: dict[str, list[tuple[str, str, str, str]]] = {}
    inc = inc or INC
    for root, _dirs, files in os.walk(inc):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            path = os.path.join(root, fn)
            rel = os.path.relpath(path, inc).replace("\\", "/")
            if rel.startswith("XGUI/Cxx/"):
                continue  # C++ 封装层是纯头内联，不产生符号
            with open(path, encoding="utf-8") as f:
                text = f.read()
            found: list[tuple[str, str, str, str]] = []
            # 用共享解析库（配平扫描 + 排除函数指针 typedef）
            for ret, name, args in cdecl.decls_in_blocks(text):
                found.append((ret, name, args, rel))
            if found:
                out[rel] = found
    return out


def existing_symbols(src: str | None = None) -> set[str]:
    """src/（除 Stubs）里已实现的符号。"""
    out: set[str] = set()
    src = src or SRC
    for root, dirs, files in os.walk(src):
        dirs[:] = [d for d in dirs if d != "Stubs"]
        for fn in files:
            if not fn.endswith((".cpp", ".c")):
                continue
            with open(os.path.join(root, fn), encoding="utf-8") as f:
                text = f.read()
            out |= set(re.findall(r"\b(Xg[A-Za-z0-9_]+)\s*\([^;{]*\)\s*\{", text))
    return out


def layer_of(rel_header: str) -> str:
    parts = rel_header.split("/")
    return parts[1] if len(parts) >= 3 and parts[0] == "XGUI" else "Core"


def layer_file_name(layer: str) -> str:
    """层 → 桩文件名（`Platform` → `platform_stubs.cpp`）。"""
    return f"{layer.lower()}_stubs.cpp"


def disp(path: str) -> str:
    """给人看的路径：仓库内用相对路径（仓库外用绝对路径）。"""
    rel = os.path.relpath(path, REPO)
    if rel.startswith(".."):
        return path.replace("\\", "/")
    return rel.replace("\\", "/")


def defined_symbols_in(path: str) -> set[str]:
    """桩文件里**定义**的函数名（行首锚定的函数定义）。

    ⚠ **必须行首锚定**：不锚定会被 `if (XgFoo(x)) {` 这类**调用**骗过
    （与 tools/ghostapi.py 的 IMPL_RE 同一判据）。
    """
    with open(path, encoding="utf-8") as f:
        text = cdecl.strip_comments(f.read())
    return set(re.findall(
        r"^[A-Za-z_][A-Za-z0-9_ \t*]*?\b(Xg[A-Za-z0-9_]+)\s*\([^;{}]*\)\s*\{",
        text, re.M | re.S))


def is_stub_file_name(name: str) -> bool:
    """文件名是否是本工具生成的桩文件（`<layer>_stubs.cpp`）。"""
    return bool(STUB_FILE_RE.match(name))


HEADER_TMPL = """/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   {layer}_stubs.cpp
 *  模块:   {layer}（{layer_name}） / stubs（骨架期桩实现）
 *  职责:   {layer_name} 层公共头的**骨架期桩实现**（自动生成，勿手改）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件由 `tools/gen_stubs.py` 自动生成，请勿手工编辑。**
 *
 *      存在的理由：接口先行冻结了公共头，而实现按工作流批次推进。在实现落地之前，
 *      每个导出函数都必须**有符号**——否则它就是"幽灵 API"（公共头有声明、src 无
 *      实现，链接期才暴露）。本仓的纪律是：**骨架期的未实现 API 返回
 *      `XG_NOT_IMPLEMENTED`（MILD 级），绝不返回伪成功**——否则并行开发期会出现
 *      "编译过、行为错"的假绿灯。
 *
 *      **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：桩恒失败 ⇒ 出参**保持调用方原值**
 *      （不置零、不置 NULL、不 memset）——"写 0"与"结果为空"不可区分；调用方**判码
 *      在前、读出参在后**（否则就是"失败路径读未初始化内存"）。真实实现落地后
 *      **重新运行生成器**即自动摘掉对应桩。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   本文件实现的全部 {layer_name} 层公共头导出函数
 *  不变量: 状态码型桩恒返回 XG_NOT_IMPLEMENTED（MILD）；其它返回型返回零值/NULL；
 *          桩**不写任何出参**（失败不写出参）
 *  线程:   immutable
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  自动生成（骨架期桩）
 *============================================================================*/
"""

LAYER_NAMES = {
    "Core": "L0 底座", "Platform": "L1 平台抽象", "Draw": "L2 绘制与几何",
    "Text": "L3 文本与字体", "Render": "L4 渲染", "Input": "L5 输入与事件",
    "Layout": "L6 布局", "Widget": "L7 控件与样式", "Shell": "L8 窗口外壳",
    "App": "L9 应用与扩展",
}

# 结构体 / 枚举名集合（用于判定返回值该怎么给：聚合零值 vs 枚举零值）
STRUCT_TYPES: set[str] = set()
ENUM_TYPES: set[str] = set()


def generate(*, check: bool = False, inc: str | None = None,
             src: str | None = None, stubs: str | None = None) -> int:
    """核心：按公共头重算桩集，并**删除过期桩文件**。

    三条路径：
      · 某层**仍有**剩余桩 ⇒ 重写 `src/Stubs/<layer>_stubs.cpp`
        （内容不同步 ⇒ `--check` 判红；正常运行 ⇒ 覆盖写）。
      · 某层剩余桩**归零** ⇒ 该层的 `<layer>_stubs.cpp` 是**过期文件**
        （其中每个函数都已有真实实现）⇒ 正常运行**删除**它；
        `--check` **判红并点名**（"过期 ≠ 同步"）。
      · 文件名不符合 `<layer>_stubs.cpp` ⇒ **一律不碰**。

    ⚠ 目录参数化（inc/src/stubs）：自检必须在**临时目录**里跑（不许写仓库），
      且要能在**没有仓库**的情况下验证"删除"这条路径。
    """
    inc = inc or INC
    src = src or SRC
    stubs = stubs or STUBS
    global STRUCT_TYPES, ENUM_TYPES

    decls = collect_decls(inc)
    impl = existing_symbols(src)
    STRUCT_TYPES, ENUM_TYPES = scan_typedefs(inc)

    # 按层分组
    by_layer: dict[str, list[tuple[str, str, str, str]]] = {}
    for rel, items in decls.items():
        layer = layer_of(rel)
        for ret, name, params, r in items:
            if name in impl:
                continue  # 已有真实实现
            by_layer.setdefault(layer, []).append((ret, name, params, r))

    # 生成
    written: list[str] = []
    failures: list[str] = []
    removed: list[str] = []
    os.makedirs(stubs, exist_ok=True)
    for layer, items in sorted(by_layer.items()):
        if not items:
            continue
        items.sort(key=lambda t: (t[3], t[1]))
        body = [HEADER_TMPL.format(layer=layer.lower(),
                                   layer_name=LAYER_NAMES.get(layer, layer))]
        # r 已是相对 include/ 的路径（形如 XGUI/App/Application.h），直接用
        includes = sorted({f'#include "{r}"' for *_x, r in items})
        body.append("\n".join(includes) + "\n")
        body.append('#include "XGUI/Core/Status.h"\n')
        body.append('\n#ifdef __cplusplus\nextern "C" {\n#endif\n')
        for ret, name, params, r in items:
            body.append(f"/* {r} */")
            # 长签名折行：单行超过 120 列即改为逐参数换行（lint L003 硬限）
            one_line = f"{ret} {name}({params}) {{"
            ps = split_params(params)
            if len(one_line) <= 118:
                body.append(one_line)
            else:
                body.append(f"{ret} {name}(")
                for idx, p in enumerate(ps):
                    if idx == len(ps) - 1:
                        body.append(f"    {p}) {{")
                    else:
                        body.append(f"    {p},")
            # ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：桩恒失败 ⇒ 出参**保持调用方
            #   原值**。⚠ 旧策略（在失败路径把出参置零 / 置 NULL / memset）**两重有害**：
            #   ① 直接违反 §3.2（"写 0"与"结果为空"不可区分）；
            #   ② **正好掩盖**调用方"失败后读未初始化出参"的缺陷（把未初始化内存洗成 0
            #      ⇒ 缺陷不可见）⇒ 也让"失败后出参未变"这类判据对桩根本无法生效。
            # 出参只在**注释**里点名留痕（便于审计），**不写码**。
            for p in ps:
                if not param_is_out_ptr(p):
                    continue
                pn = param_name(p)
                if pn:
                    tname = param_type_name(p)
                    type_txt = (tname + "*") if tname else "void*"
                    body.append(
                        f"    /* 出参 {type_txt} {pn}：失败时不写（保持调用方原值） */")
            # 消警：未使用的参数显式丢弃（-Werror=unused-parameter）
            for p in ps:
                pn = param_name(p)
                if pn:
                    body.append(f"    (void){pn};")
            stmt, _ = return_default(ret)
            if stmt:
                body.append(stmt)
            body.append("}\n")
        body.append('#ifdef __cplusplus\n} /* extern "C" */\n#endif\n')
        path = os.path.join(stubs, layer_file_name(layer))
        content = "\n".join(body)
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                if f.read() == content:
                    written.append(path)
                    continue
        if check:
            failures.append(f"{disp(path)} 与公共头不同步")
            continue
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(content)
        written.append(path)

    # ── 删除路径：该层剩余桩归零 ⇒ `<layer>_stubs.cpp` 是**过期文件** ────────
    #   过期文件 = 其中每个函数都已有真实实现 ⇒ 桩已成纯重复。
    #   ⚠ 只有 `<layer>_stubs.cpp` 会被删；别的文件名一律不碰。
    #   ⚠ 该层**仍有**剩余桩 ⇒ 走上面的"重写/判红"路径（内容不同步），
    #     **不是**删除路径。
    candidate_layers = set(by_layer) | set(LAYER_NAMES)
    candidate_layers |= {layer_of(rel) for rel in decls}
    for layer in sorted(candidate_layers):
        if by_layer.get(layer):
            continue                      # 该层仍有剩余桩 ⇒ 不是删除路径
        path = os.path.join(stubs, layer_file_name(layer))
        if not os.path.exists(path):
            continue
        if not is_stub_file_name(os.path.basename(path)):
            continue                      # 命名不符 ⇒ 一律不碰
        orphans = sorted(f for f in defined_symbols_in(path) if f not in impl)
        if orphans:
            # 文件里有"仍无真实实现"的函数 ⇒ 不是过期文件（内容不同步），保留
            msg = (f"{disp(path)}：其中 {', '.join(orphans)} 仍无真实实现 "
                   "⇒ 不是过期文件，保留")
            if check:
                failures.append(msg)
            else:
                print(f"[gen_stubs] WARN: {msg}", file=sys.stderr)
            continue
        if check:
            failures.append(
                f"过期桩文件：{disp(path)} —— 其中每个函数都已有真实实现（应删除）")
            continue
        os.remove(path)
        removed.append(disp(path))

    total = sum(len(v) for v in by_layer.values())
    for p in removed:
        print(f"[gen_stubs] 删除过期桩文件：{p}（其中每个函数都已有真实实现）")
    print(f"[gen_stubs] {total} 个骨架期桩，分布在 {len(written)} 个文件")
    for p in written:
        print(f"    {disp(p)}")
    if check and failures:
        for msg in failures:
            print(f"[gen_stubs] FAIL: {msg}", file=sys.stderr)
        return 1
    return 0


# ── 自检夹具（临时目录专用；绝不入仓库）──────────────────────────────────
SELFTEST_HEADER = """/* 临时自检头（自检专用，不入仓库） */
#ifndef XGUI_PLATFORM_WINDOW_H
#define XGUI_PLATFORM_WINDOW_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum XgStatus { XG_OK = 0 } XgStatus;
XgStatus XgWin_Alpha(int32_t a);
XgStatus XgWin_Beta(int32_t b);
#ifdef __cplusplus
}
#endif
#endif /* XGUI_PLATFORM_WINDOW_H */
"""

SELFTEST_IMPL_BOTH = """/* 临时自检实现：两个函数都落地（自检专用） */
XgStatus XgWin_Alpha(int32_t a) {
    (void)a;
    return (XgStatus)XG_OK;
}

XgStatus XgWin_Beta(int32_t b) {
    (void)b;
    return (XgStatus)XG_OK;
}
"""

SELFTEST_IMPL_ONE = """/* 临时自检实现：只落地一个（自检专用） */
XgStatus XgWin_Alpha(int32_t a) {
    (void)a;
    return (XgStatus)XG_OK;
}
"""

#: 出参政策自检用的合成公共头：**四类出参**各一个（标量指针 / 结构体指针 /
#: char 指针 / 二级指针）⇒ 任何"失败路径写出参"的写法都必须被抓住。
SELFTEST_OUT_HEADER = """/* 临时自检头（出参政策自检专用，不入仓库） */
#ifndef XGUI_PLATFORM_OUTPARAMS_H
#define XGUI_PLATFORM_OUTPARAMS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum XgStatus { XG_OK = 0 } XgStatus;
typedef struct XgSelftestBox { int32_t w; int32_t h; } XgSelftestBox;
XgStatus XgOut_Sample(int32_t* out_i32, XgSelftestBox* out_box,
                      char* out_str, void** out_pp);
#ifdef __cplusplus
}
#endif
#endif /* XGUI_PLATFORM_OUTPARAMS_H */
"""


def selftest() -> int:
    """自检：在**临时目录**里构造场景并断言四条路径。

    · 场景 1：某层桩数从 >0 变成 0 ⇒ 重跑 ⇒ 该 `<layer>_stubs.cpp` **被删除**；
    · 场景 2：同一场景在 `--check` 模式 ⇒ **判红**且输出点名；
    · 场景 3：某层**仍有**剩余桩 ⇒ 重跑 ⇒ 文件**被重写**（不是被删），
      内容与生成结果一致；
    · 场景 4：**出参政策** —— 桩**不写任何出参**（AGENTS §3.2 / 01 篇 §6），
      且状态码型桩**恒**返回 `XG_NOT_IMPLEMENTED`（绝不伪成功）。

    ⚠ **不写仓库**：include/src/Stubs 全在 `tempfile.mkdtemp()` 下；
      ⚠ **不需要仓库**：`generate()` 的目录全部参数化 ⇒ 没有仓库也能跑。
    """
    import io
    import shutil
    import tempfile
    from contextlib import redirect_stderr, redirect_stdout

    fails: list[str] = []

    def report(name: str, ok: bool, detail: str = "") -> None:
        print(f"[selftest] {'PASS' if ok else 'FAIL'}: {name}"
              + (f" —— {detail}" if detail else ""))
        if not ok:
            fails.append(name)

    def make_tree(root: str) -> tuple[str, str, str]:
        inc = os.path.join(root, "include")
        src = os.path.join(root, "src")
        stubs = os.path.join(src, "Stubs")
        os.makedirs(os.path.join(inc, "XGUI", "Platform"))
        os.makedirs(os.path.join(src, "Platform"))
        os.makedirs(stubs)
        with open(os.path.join(inc, "XGUI", "Platform", "Window.h"),
                  "w", encoding="utf-8", newline="\n") as f:
            f.write(SELFTEST_HEADER)
        return inc, src, stubs

    def run(inc: str, src: str, stubs: str, check: bool = False):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = generate(check=check, inc=inc, src=src, stubs=stubs)
        return rc, out.getvalue(), err.getvalue()

    def put(path: str, text: str) -> None:
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)

    def read(path: str) -> str:
        if not os.path.exists(path):
            return ""
        with open(path, encoding="utf-8") as f:
            return f.read()

    tmp = tempfile.mkdtemp(prefix="gen_stubs_selftest_")
    try:
        # ── 场景 1：桩数 >0 → 0 ⇒ 重跑 ⇒ 过期桩文件被删除 ──────────────────
        inc, src, stubs = make_tree(os.path.join(tmp, "s1"))
        stub_file = os.path.join(stubs, "platform_stubs.cpp")
        rc, out, err = run(inc, src, stubs)
        report("场景1-A 两个函数都无实现 ⇒ 生成 platform_stubs.cpp",
               rc == 0 and os.path.exists(stub_file), f"rc={rc}")
        put(os.path.join(src, "Platform", "Window.cpp"), SELFTEST_IMPL_BOTH)
        rc, out, err = run(inc, src, stubs)
        report("场景1-B 桩数归零后重跑 ⇒ 过期桩文件**被删除**",
               rc == 0 and not os.path.exists(stub_file),
               f"rc={rc} exists={os.path.exists(stub_file)}")
        print("       生成器输出: " + out.strip().replace("\n", "\n       "))

        # ── 场景 2：同一场景在 --check 模式 ⇒ 判红并点名 ──────────────────
        inc, src, stubs = make_tree(os.path.join(tmp, "s2"))
        stub_file = os.path.join(stubs, "platform_stubs.cpp")
        run(inc, src, stubs)
        put(os.path.join(src, "Platform", "Window.cpp"), SELFTEST_IMPL_BOTH)
        rc, out, err = run(inc, src, stubs, check=True)
        named = "platform_stubs.cpp" in err and "过期桩文件" in err
        report("场景2 --check 模式**判红**且**点名**过期桩文件",
               rc == 1 and named and os.path.exists(stub_file),
               f"rc={rc} named={named} 未被删除={os.path.exists(stub_file)}")
        print("       判红输出: " + err.strip().replace("\n", "\n       "))

        # ── 场景 3：该层仍有剩余桩 ⇒ 文件被重写（不是被删）─────────────────
        inc, src, stubs = make_tree(os.path.join(tmp, "s3"))
        stub_file = os.path.join(stubs, "platform_stubs.cpp")
        run(inc, src, stubs)
        put(os.path.join(src, "Platform", "Window.cpp"), SELFTEST_IMPL_ONE)
        rc, out, err = run(inc, src, stubs)
        content = read(stub_file)
        ok3 = (rc == 0 and os.path.exists(stub_file)
               and "XgWin_Beta" in content and "XgWin_Alpha" not in content)
        report("场景3 该层仍有剩余桩 ⇒ 文件**被重写**（不是被删）", ok3,
               f"rc={rc} exists={os.path.exists(stub_file)} "
               f"含Beta={'XgWin_Beta' in content} "
               f"含Alpha={'XgWin_Alpha' in content}")
        # 内容与生成结果一致：再跑一次内容不变（幂等 ⇒ 与生成结果一致）
        rc2, _out2, _err2 = run(inc, src, stubs)
        report("场景3-B 重写后的内容与生成结果一致（幂等）",
               rc2 == 0 and read(stub_file) == content)
        print("       重写后内容(尾部): "
              + "\n       ".join(content.strip().split("\n")[-6:]))

        # ── 场景 4：出参政策 —— 桩**不写任何出参**（AGENTS §3.2 / 01 篇 §6）──
        #   旧政策（失败路径把出参置零 / 置 NULL / memset）两重有害：
        #     ① 直接违反 §3.2（"写 0"与"结果为空"不可区分）；
        #     ② **正好掩盖**调用方"失败后读未初始化出参"的缺陷
        #        （把未初始化内存洗成 0 ⇒ 缺陷不可见）。
        #   ⇒ 这条政策必须有**机器检查**盯着，否则改回去没人知道。
        inc, src, stubs = make_tree(os.path.join(tmp, "s4"))
        with open(os.path.join(inc, "XGUI", "Platform", "OutParams.h"),
                  "w", encoding="utf-8", newline="\n") as f:
            f.write(SELFTEST_OUT_HEADER)
        rc, out, err = run(inc, src, stubs)
        stub_file = os.path.join(stubs, "platform_stubs.cpp")
        content = read(stub_file)
        # ⚠ **必须先剥注释再判**：生成器本来就在**注释**里点名出参
        #   （"出参 int32_t* out：失败时不写（保持调用方原值）"）⇒ 不剥注释 ⇒
        #   判据对**每一行**生成文本都命中 ⇒ **恒假阳性**（判据失明）。
        clean = cdecl.strip_comments(content)
        report("场景4-A 桩文件已生成（含四类出参）",
               rc == 0 and os.path.exists(stub_file) and "XgOut_Sample" in content,
               f"rc={rc} exists={os.path.exists(stub_file)}")
        # ① 出参写入的**通用形态**：解引用赋值 / memset / 数组元素赋值 / 置 NULL
        write_pats = (
            (r"\*\s*[A-Za-z_]\w*\s*=", "解引用赋值"),
            (r"\bmemset\s*\(", "memset 写内存"),
            (r"[A-Za-z_]\w*\s*\[[^\]]*\]\s*=", "数组元素赋值"),
            (r"=\s*NULL\s*;", "置 NULL"),
        )
        hits: list[str] = []
        for pat, why in write_pats:
            for m in re.finditer(pat, clean):
                ln = clean[:m.start()].count("\n") + 1
                hits.append("%s（行%d：%s）"
                            % (why, ln, clean.splitlines()[ln - 1].strip()))
        # ② 出参名**逐一**未被写（点名级判据 ⇒ 报告能指名道姓）
        for nm in ("out_i32", "out_box", "out_str", "out_pp"):
            for m in re.finditer(r"\b%s\b\s*(?:\[[^\]]*\])?\s*=" % nm, clean):
                ln = clean[:m.start()].count("\n") + 1
                hits.append("出参 %s 被写（行%d）" % (nm, ln))
        report("场景4-B 生成文本（剥注释后）**没有任何出参写入**",
               not hits,
               ("0 处命中" if not hits
                else "命中 %d 处：%s" % (len(hits), "; ".join(hits[:4]))))
        # ③ 状态码型桩**恒** XG_NOT_IMPLEMENTED（骨架期绝不伪成功）
        bodies = re.findall(r"\bXgStatus\s+(Xg\w+)\s*\([^)]*\)\s*\{(.*?)\n\}",
                            clean, re.S)
        not_impl = [n for n, b in bodies if "return XG_NOT_IMPLEMENTED;" not in b]
        report("场景4-C 状态码型桩**恒** return XG_NOT_IMPLEMENTED（无伪成功）",
               bool(bodies) and not not_impl and "XG_OK" not in clean,
               "状态码型桩 %d 个；未恒返回 NOT_IMPLEMENTED：%s；含 XG_OK：%s"
               % (len(bodies), not_impl or "无", "XG_OK" in clean))
        print("       剥注释后的桩正文（尾部）："
              + "\n       ".join(clean.strip().split("\n")[-8:]))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    if fails:
        print(f"[selftest] FAIL: {len(fails)} 个场景未通过：{', '.join(fails)}")
        return 1
    print("[selftest] OK: 4 个场景全过（删除 / 判红点名 / 重写 / 出参政策）")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI 骨架期桩生成器")
    ap.add_argument("--check", action="store_true", help="只校验同步性，不写文件")
    ap.add_argument("--selftest", action="store_true",
                    help="自检：在临时目录里跑 4 个场景（不碰仓库）")
    ap.add_argument("--stubs-dir", default=None,
                    help="桩目录（默认 src/Stubs/；临时目录/自检用途）")
    args = ap.parse_args()

    if args.selftest:
        return selftest()

    stubs = args.stubs_dir or STUBS
    if not os.path.isabs(stubs):
        stubs = os.path.abspath(stubs)
    return generate(check=args.check, stubs=stubs)


if __name__ == "__main__":
    sys.exit(main())
