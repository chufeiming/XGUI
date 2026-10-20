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
#      python3 tools/gen_stubs.py            # 生成/更新 src/Stubs/
#      python3 tools/gen_stubs.py --check    # 只校验是否与公共头同步（CI 用）
#
#  ⚠ **重新生成会覆盖 src/Stubs/**：真实实现落地后重新跑一次即可自动摘掉对应桩。
# =============================================================================
"""XGUI 骨架期桩实现生成器。"""

from __future__ import annotations

import argparse
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
INC = os.path.join(REPO, "include")
SRC = os.path.join(REPO, "src")
STUBS = os.path.join(SRC, "Stubs")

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


def scan_typedefs() -> tuple[set[str], set[str], set[str]]:
    """扫描公共头，返回 (完整结构体名, 完整枚举名, 不透明类型名)。

    ⚠ **必须用花括号配平**，不能用正则的 `\\{.*?\\}`：形如
    `typedef struct XgEvent { ... union { ... } u; } XgEvent;` 里，
    非贪婪匹配会在**内层 union 的 `}`** 处停下，捕获到 "u" 而不是 "XgEvent"——
    于是该结构体没被登记为"结构体出参"，生成的桩会写出 `*out = 0`（对结构体非法）。
    """
    structs: set[str] = set()
    enums: set[str] = set()
    opaque: set[str] = set()

    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            with open(os.path.join(root, fn), encoding="utf-8") as f:
                text = f.read()
            # 不透明类型：`typedef struct XgLoop XgLoop;` / `typedef struct XgLoop;`
            for m in re.finditer(r"typedef\s+struct\s+([A-Za-z_][A-Za-z0-9_]*)\s*"
                                 r"(?:([A-Za-z_][A-Za-z0-9_]*)\s*)?;", text):
                opaque.add(m.group(1))
                if m.group(2):
                    opaque.add(m.group(2))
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
    return structs, enums, opaque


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


def collect_decls() -> dict[str, list[tuple[str, str, str, str]]]:
    """头相对路径 → [(返回类型, 函数名, 参数表, 头相对路径)]"""
    out: dict[str, list[tuple[str, str, str, str]]] = {}
    for root, _dirs, files in os.walk(INC):
        for fn in files:
            if not fn.endswith((".h", ".hpp")):
                continue
            path = os.path.join(root, fn)
            rel = os.path.relpath(path, INC).replace("\\", "/")
            if rel.startswith("XGUI/Cxx/"):
                continue  # C++ 封装层是纯头内联，不产生符号
            with open(path, encoding="utf-8") as f:
                text = f.read()
            text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
            text = re.sub(r"//[^\n]*", "", text)
            found: list[tuple[str, str, str, str]] = []
            for blk in extern_c_blocks(text):
                for dm in DECL.finditer(blk):
                    decl = " ".join(dm.group(0).split())
                    # 过滤**函数指针 typedef**：形如
                    # `typedef XgDispatchResult (*XgEventHandlerFn)(XgEvent*, void*);`
                    # 会被上面的正则误判成一个名为 XgEventHandlerFn 的函数——
                    # 它是**类型定义**，没有符号，不该生成桩。
                    if "typedef" in decl:
                        continue
                    name = dm.group(1)
                    args = " ".join(dm.group(2).split())
                    # 返回类型 = 声明中函数名之前的那一段
                    head = decl[: decl.index(name)]
                    ret = head.strip()
                    ret = re.sub(r"\b(static|inline|extern)\b", "", ret).strip()
                    found.append((ret, name, args, rel))
            if found:
                out[rel] = found
    return out


def existing_symbols() -> set[str]:
    """src/（除 Stubs）里已实现的符号。"""
    out: set[str] = set()
    for root, dirs, files in os.walk(SRC):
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
 *      存在的理由：接口先行冻结了公共头，而实现按工作流批次推进。在实现
 *      落地之前，每个导出函数都必须**有符号**——否则它就是"幽灵 API"
 *      （公共头有声明、src 无实现，链接期才暴露）。本仓的纪律是：
 *      **骨架期的未实现 API 返回 `XG_NOT_IMPLEMENTED`（MILD 级），绝不返回
 *      伪成功**——否则并行开发期会出现"编译过、行为错"的假绿灯。
 *
 *      **出参写零值**：失败路径也必须把出参写成确定值，避免调用方在错误
 *      处理里打印到未初始化内存（01 篇 §6 的两段式失败契约精神）。
 *
 *      真实实现落地后**重新运行生成器**即可自动摘掉对应桩。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle
 *  导出:   本文件实现的全部 {layer_name} 层公共头导出函数
 *  不变量: 所有桩恒返回 XG_NOT_IMPLEMENTED（MILD）或等价的零值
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

# 结构体 / 枚举 / 不透明类型名集合（用于判定出参该 memset、置零还是转枚举）
STRUCT_TYPES: set[str] = set()
ENUM_TYPES: set[str] = set()
OPAQUE_TYPES: set[str] = set()


def main() -> int:
    ap = argparse.ArgumentParser(description="XGUI 骨架期桩生成器")
    ap.add_argument("--check", action="store_true", help="只校验同步性，不写文件")
    args = ap.parse_args()

    decls = collect_decls()
    impl = existing_symbols()
    global STRUCT_TYPES, ENUM_TYPES, OPAQUE_TYPES
    STRUCT_TYPES, ENUM_TYPES, OPAQUE_TYPES = scan_typedefs()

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
    os.makedirs(STUBS, exist_ok=True)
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
        body.append("\n#include <string.h>\n")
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
            used = set()
            for p in ps:
                pn = param_name(p)
                if not pn:
                    continue
                used.add(pn)
                if param_is_out_ptr(p):
                    tname = param_type_name(p)
                    double_ptr = p.count("*") >= 2
                    if tname in OPAQUE_TYPES:
                        # 不透明类型：只有二级指针可置 NULL；一级指针不可解引用
                        if double_ptr:
                            body.append(f"    if ({pn} != NULL) {{ *{pn} = NULL; }}")
                    elif tname == "void":
                        if double_ptr:
                            body.append(f"    if ({pn} != NULL) {{ *{pn} = NULL; }}")
                        # void* 一级指针不可解引用赋值 ⇒ 跳过
                    elif tname in STRUCT_TYPES:
                        # 结构体出参：整体清零（`*out = 0` 对结构体非法）
                        body.append(f"    if ({pn} != NULL) {{ memset({pn}, 0, sizeof(*{pn})); }}")
                    elif tname in ENUM_TYPES:
                        # 枚举出参：C++ 不允许 int 隐式转枚举
                        body.append(f"    if ({pn} != NULL) {{ *{pn} = static_cast<{tname}>(0); }}")
                    elif "char" in p and double_ptr:
                        body.append(f"    if ({pn} != NULL) {{ *{pn} = NULL; }}")
                    elif "char" in p:
                        body.append(f"    if ({pn} != NULL) {{ {pn}[0] = '\\0'; }}")
                    else:
                        body.append(f"    if ({pn} != NULL) {{ *{pn} = 0; }}")
            # 消警：未使用的参数显式丢弃（-Werror=unused-parameter）
            for p in ps:
                pn = param_name(p)
                if pn and pn not in used:
                    continue
                if pn:
                    body.append(f"    (void){pn};")
            stmt, _ = return_default(ret)
            if stmt:
                body.append(stmt)
            body.append("}\n")
        body.append('#ifdef __cplusplus\n} /* extern "C" */\n#endif\n')
        path = os.path.join(STUBS, f"{layer.lower()}_stubs.cpp")
        content = "\n".join(body)
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                if f.read() == content:
                    written.append(path)
                    continue
        if args.check:
            print(f"[gen_stubs] FAIL: {os.path.relpath(path, REPO)} 与公共头不同步",
                  file=sys.stderr)
            return 1
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(content)
        written.append(path)

    total = sum(len(v) for v in by_layer.values())
    print(f"[gen_stubs] {total} 个骨架期桩，分布在 {len(written)} 个文件")
    for p in written:
        print(f"    {os.path.relpath(p, REPO)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
