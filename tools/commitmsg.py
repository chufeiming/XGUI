#!/usr/bin/env python3
# =============================================================================
#  XGUI — 工具：提交信息 trailer ⇄ 该笔 diff 文件集 对账（commitmsg）
#
#  为什么要有这个工具：台账 ㉑ 段登记的缺陷 —— 提交 `43c72f5` 的信息**声称**
#  改了 `src/App/Resource.cpp`，而该笔 diff 里**只有测试文件** ⇒ 库内长期处于
#  「判据立、实现违约」⇒ HEAD 单测实测报红 2 条断言。
#
#  ⇒ 曾尝试的机械化路线「**信息里点名的路径 ⇒ 必须出现在该笔 diff 里**」已被
#    **否决**（假阳性率过高）：`76dcd26` 的 9 个路径是"**尚未修**的待办清单"，
#    `0fd8abc` / `f457fd4` 是"上下文引用"⇒ **"信息里出现某路径" ⇏ "本笔改了
#    某路径"** ⇒ 该口径不能当判据。
#
#  ⇒ 本工具走**另一条路**：引入**机器可读的 trailer**（`Changed-Paths:`）⇒
#    「本笔改了哪些文件」从**散文推断**变成**声明式事实**⇒ 可精确判定。
#
#  判据：
#    V1  trailer 声明的文件集合 **==** 该笔 diff 的文件集合（多一个/少一个都判红）
#    V2  扫描范围内**每一笔**都必须带 `Changed-Paths:` trailer（缺 ⇒ 判红）
#    V3  trailer 里声明的每个路径都必须**真实存在**
#        —— 口径：存在于**该笔提交的树** **或** 其**首个父提交的树**
#        ⇒ **删除操作合法**（本笔删掉的文件：不在该笔树里，却在父提交树里）
#        ⇒ 真正"打错"的路径两棵树里都没有 ⇒ 判红
#    V4  `--self` 必须**自证有牙**：负例（多/少/漏/路径错/格式错）必须判红，
#        干净样本必须判绿 ⇒ 量具自身可被检验（不是"脚本跑过了"就算数）
#
#  diff 口径：`git -c core.quotePath=false diff-tree --no-commit-id --name-only
#  -r -M [--root] <sha>`
#    ★ `core.quotePath=false` **不可省**：否则非 ASCII 路径会被转义成
#      `"txt/XGUI/\346\225..."` ⇒ 与 trailer 里的原始路径比不上 ⇒ **假红**。
#    ★ `--root` 只对**根提交**（无父）生效：不加它，根提交的文件集恒为空。
#    ★ 改名（`-M`）只产出**新路径** ⇒ 与工作树一致 ⇒ V3 天然对得上。
#
#  trailer 语法（**大小写敏感**；必须位于提交信息的**末段**＝ git trailer 块）：
#     Changed-Paths: a.cpp, b.h
#     或多行形式：
#     Changed-Paths:
#       a.cpp
#       b.h
#    · 路径**相对仓库根**；不得含 `..`；不得是绝对路径；`\` 归一为 `/`。
#    · 空声明用 `Changed-Paths:`（空值）或 `Changed-Paths: (none)`。
#    · 正文里出现 `Changed-Paths:` 但**不在末段** ⇒ 视为**没有 trailer**（判红）。
#
#  用法：
#     python3 tools/commitmsg.py --check --since <ref>   # 扫 <ref>..HEAD
#     python3 tools/commitmsg.py --self                  # 判别力自检
#
#  退出码：0 = 无违规；1 = 有违规；2 = 用法错；**77 = 判不了**（没有 .git /
#          git 不可用 / 扫描面为空 ⇒ **不是绿**）
#
#  ── 盒式头 ────────────────────────────────────────────────────────────────
#  文件:   commitmsg.py
#  模块:   tools（门禁与度量） / commitmsg（提交信息 trailer ⇄ diff 文件集对账）
#  职责:   判定提交信息的 `Changed-Paths:` trailer 与该笔 diff 的文件集**是否一致**
#  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
#  说明:
#      **散文不是判据**：「信息里提到某路径」既可能是"本笔改它"，也可能是
#      "待办清单"或"上下文引用"⇒ 靠自然语言推断必然假红 ⇒ 本工具改用
#      **声明式 trailer**：作者**显式声明**本笔改了哪些文件 ⇒ 判据从"猜"变成
#      "比集合"，两个方向（多声明 / 漏声明）都能精确判红；且**缺声明不得无声
#      通过**（扫描范围内每一笔都必须带 trailer，V2）⇒ "忘了写"与"写错了"
#      一样会被抓住。
#
#      **量具必须自证有牙**：`--self` 用**构造的夹具**跑真负例（多声明 / 漏声明 /
#      路径不存在 / 缺 trailer / 绝对路径 / 含 `..` / 大小写不符 / 位置不对），
#      每条都必须**真的判红**，干净样本必须判绿；并**断言 git 调用口径**
#      （含 `core.quotePath=false`）——锚点没命中就报"对照无效"，绝不把
#      "脚本跑过了"当成"扰动生效了"。
#
#      **判不了就说判不了**：没有 .git / git 不可用 / 扫描面为空 ⇒ 退出码
#      **77（SKIPPED）**，不是 0 ⇒ 静默缺口的最常见形态恰恰是全绿；`--repo`
#      给的目录**必须是仓库根**（否则 git 会向上找到外层仓库 ⇒ 静默扫错树）。
#  依赖:   标准库（argparse / json / os / re / shutil / subprocess / tempfile）；
#          只读 git（rev-parse / rev-list / log / diff-tree）；不依赖仓内其它模块
#  导出:   main（命令行入口）；judge（单笔判定）；parse_trailer（trailer 解析）；
#          collect（采集扫描面）；run_self（判别力自检）
#  不变量: 不写仓库任何文件（`--self` 的夹具只落系统临时目录并用完即删）；
#          trailer 声明集合与 diff 文件集必须**双向**比较（多与少都判红）；
#          扫描面为空 ⇒ 77，不是 0；给出的目录不是仓库根 ⇒ 77，不是扫外层仓库；
#          V3 的存在性口径＝**该笔提交的树 ∪ 其首个父提交的树** ⇒ 声明本笔**删掉**
#          的文件合法（V1 与 V3 不得互斥），而两棵树里都没有的路径判红；
#          git 调用失败 ⇒ 判不了 ⇒ **不判红**（量具自身不得制造假红）
#  线程:   单线程（只读 git ＋ 读文件）
#  变更:
#      2026-10-24  rev1  初版（组员 W-COMMITMSG·门禁与度量组）：V1/V2/V3 判据
#                   ＋ `--self` 判别力自检（真负例 ＋ git 口径锚点断言）
#      2026-10-24  rev2  修**扫错仓库**的隐患：原实现只用 `rev-parse --git-dir`
#                   判"有没有 .git" ⇒ 给一个**没有 .git 的子目录**（如 `.probe/`
#                   里的隔离副本）时 git 会**向上**解析到外层仓库 ⇒ 扫的不是用户
#                   以为的那棵树 ⇒ 改为 `rev-parse --show-toplevel` **并核对**
#                   目录就是仓库根，不是 ⇒ 77（判不了，不是静默扫错）
#      2026-10-25  rev3  修 **V1∩V3 互斥**的结构性缺陷（负责人实测定位）：
#                   V1 要求声明 diff 里的每个文件（**含被删的**），V3 却按
#                   **工作树**存在性核对 ⇒ **任何删除操作都无法通过门禁**
#                   （假红，且与 AGENTS.md §3.5 第 7 条「清单必须带上已删除的
#                   文件」直接冲突）⇒ 改为按**该笔提交的树 ∪ 其首个父提交的树**
#                   核对（`git cat-file -e`）⇒ 删除合法、路径打错仍判红；
#                   `--self` 增 B6/B7 两条端到端判别力用例
#                   （声明被删文件 ⇒ 绿；两棵树里都没有 ⇒ 红）
# =============================================================================
"""XGUI 工具：提交信息 `Changed-Paths:` trailer ⇄ 该笔 diff 文件集 对账。"""

from __future__ import annotations

import argparse
import atexit
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

# ── 契约常量 ───────────────────────────────────────────────────────────────

RC_OK = 0
RC_RED = 1
RC_USAGE = 2
RC_SKIP = 77

#: trailer 的键名（**大小写敏感**：小写形式不算 trailer ⇒ V2 判红）。
TRAILER_KEY = "Changed-Paths"

#: trailer 行（必须在**行首**，否则正文里的同名字样会被误当成 trailer）。
TRAILER_RE = re.compile(r"^Changed-Paths:(.*)$")

#: 表示"空集合"的分隔写法（`Changed-Paths: (none)`）。
EMPTY_TOKENS = frozenset({"(none)", "(empty)", "-"})

#: 绝对路径（POSIX `/`、UNC `\\`、Windows 盘符 `C:`）。
ABS_PATH_RE = re.compile(r"^(?:/|\\|[A-Za-z]:[\\/])")

#: diff 文件集的复算命令（写进输出，便于他人复核）。
DIFF_CMD = ("git -c core.quotePath=false diff-tree --no-commit-id --name-only -r -M "
            "--root <sha>")

#: 判据编号 → 中文名（输出用）。
CODE_NAME = {"V1": "集合不一致", "V2": "缺/坏 trailer", "V3": "声明的路径非法或不存在"}


# ── trailer 解析 ───────────────────────────────────────────────────────────

def _last_paragraph(message: str) -> list[str]:
    """取提交信息的**末段**（git trailer 块的位置：最后一段连续非空行）。"""
    lines = message.replace("\r\n", "\n").split("\n")
    while lines and not lines[-1].strip():
        lines.pop()
    end = len(lines)
    start = end
    while start > 0 and lines[start - 1].strip():
        start -= 1
    return lines[start:end]


def _norm_path(tok: str) -> str:
    """归一化一个路径项（去空白 / `\\`→`/` / 去前导 `./`）。"""
    t = tok.strip().replace("\\", "/")
    while t.startswith("./"):
        t = t[2:]
    return t


def parse_trailer(message: str):
    """解析 `Changed-Paths:` trailer。

    返回 `(declared, errors)`：
      · `declared` —— 声明的路径列表（已归一化）；**`None` 表示没有可解析的
        trailer**（调用方按「缺 trailer」处理，判 V2 红）。
      · `errors`  —— `[(code, detail)]`；`code` ∈ {"V2", "V3"}。
    """
    block = _last_paragraph(message)
    hits = [i for i, ln in enumerate(block) if TRAILER_RE.match(ln)]
    if not hits:
        hint = ""
        if re.search(r"(?i)changed-paths", message):
            hint = ("；提示：信息里出现过大小写/位置不同的 `Changed-Paths` ⇒ "
                    "trailer 必须**大小写敏感**且位于**末段**")
        return None, [("V2", "缺 %s: trailer（末段里没有这一行%s）" % (TRAILER_KEY, hint))]
    if len(hits) > 1:
        return None, [("V2", "%s: trailer 出现 %d 次 ⇒ 声明歧义" % (TRAILER_KEY, len(hits)))]

    idx = hits[0]
    raw = TRAILER_RE.match(block[idx]).group(1).strip()
    tokens: list[str] = []
    if raw:
        tokens.extend(raw.split(","))
    else:
        # 多行形式：`Changed-Paths:` 之后**紧跟**的缩进行，每行（可逗号分隔）一个路径
        j = idx + 1
        while j < len(block):
            ln = block[j]
            if not ln.strip() or not ln[:1].isspace():
                break
            tokens.extend(ln.strip().split(","))
            j += 1

    declared: list[str] = []
    errors: list[tuple[str, str]] = []
    for tok in tokens:
        t = _norm_path(tok)
        if not t:
            errors.append(("V3", "声明里有空的路径项"))
            continue
        if t in EMPTY_TOKENS:
            continue
        if ABS_PATH_RE.match(t):
            errors.append(("V3", "声明的路径是绝对路径（必须相对仓库根）：%s" % t))
            continue
        if ".." in t.split("/"):
            errors.append(("V3", "声明的路径含 `..`（必须相对仓库根）：%s" % t))
            continue
        declared.append(t)
    return declared, errors


# ── 单笔判定 ───────────────────────────────────────────────────────────────

def judge(message: str, diff_paths, exists) -> list[tuple[str, str]]:
    """判定一笔提交 ⇒ findings 列表 `[(code, detail)]`（空列表＝绿）。

    `exists(rel_path)` —— 该路径是否真实存在（由调用方绑定到**该笔提交**的口径：
    存在于**该笔提交的树**或**其首个父提交的树** ⇒ 允许声明"本笔删掉的文件"；
    见 `_tree_exists_factory`）。
    """
    findings: list[tuple[str, str]] = []
    declared, errors = parse_trailer(message)
    if declared is None:
        return errors                       # V2：缺 trailer / 声明歧义
    findings.extend(errors)

    # V3：声明的每个路径都必须真实存在（**该笔提交的树 ∪ 其首个父提交的树**）
    for p in declared:
        if not exists(p):
            findings.append(("V3", "声明的路径不存在（在**该笔提交**与**其首个父提交**"
                                   "的树里都没有）：%s" % p))

    # V1：声明集合 == diff 文件集合（**双向**）
    dset = set(declared)
    fset = set(diff_paths)
    extra = sorted(dset - fset)
    missing = sorted(fset - dset)
    if extra:
        findings.append(("V1", "trailer 多声明 %d 个文件（不在本笔 diff 里）：%s"
                         % (len(extra), ", ".join(extra))))
    if missing:
        findings.append(("V1", "trailer 漏声明 %d 个文件（本笔 diff 里有）：%s"
                         % (len(missing), ", ".join(missing))))
    return findings


# ── git 采集层（只读） ─────────────────────────────────────────────────────

def _git(repo: str, args, timeout: int = 120):
    """跑一条只读 git 命令。返回 `CompletedProcess`（stderr 为文本）。"""
    return subprocess.run(["git", "-C", repo] + list(args), capture_output=True,
                          text=True, errors="replace", timeout=timeout)


def _git_try(repo: str, args, timeout: int = 120):
    """跑一条只读 git 命令；git 不可用 / 超时 / 其它 OS 错误 ⇒ 返回 None。

    ⇒ 调用方一律按「**判不了**」处理（退出码 77），**不得**当成通过或崩掉。
    """
    try:
        return _git(repo, args, timeout)
    except (FileNotFoundError, OSError, subprocess.SubprocessError):
        return None


def _same_dir(a: str, b: str) -> bool:
    """两个路径是否指向同一个目录（大小写 / 软链差异不算不同）。"""
    ra = os.path.normcase(os.path.realpath(a))
    rb = os.path.normcase(os.path.realpath(b))
    if ra == rb:
        return True
    na = os.path.normcase(os.path.normpath(os.path.abspath(a)))
    nb = os.path.normcase(os.path.normpath(os.path.abspath(b)))
    return na == nb


def collect(repo: str, since: str):
    """采集扫描面 `<since>..HEAD`。

    返回 `(commits, kind, message)`：
      · `kind` 为 None ⇒ 正常，commits 是提交记录列表；
      · `kind` ∈ {"USAGE", "SKIP", "EMPTY"} ⇒ 分别是用法错 / 判不了 / 扫描面为空。
    """
    if not os.path.isdir(repo):
        return None, "USAGE", "仓库目录不存在：%s" % repo
    p = _git_try(repo, ["rev-parse", "--show-toplevel"])
    if p is None:
        return None, "SKIP", "git 不可用（没装 / 调用失败）⇒ 判不了"
    if p.returncode != 0:
        return None, "SKIP", "目录 %s 下没有 .git ⇒ 判不了" % repo
    top = (p.stdout or "").strip()
    # ★ **必须确认给出的目录就是仓库根**：否则 git 会**向上**找到**外层**仓库
    #   （例：`.probe/` 里的隔离副本没有 .git ⇒ git 会解析到主树）⇒ 扫的
    #   根本不是用户以为的那棵树 ⇒ **静默扫错仓库**（比判红更坏）。
    if not top or not _same_dir(top, repo):
        return None, "SKIP", ("给出的目录不是 git 仓库根（git 解析到的根是 %s）⇒ 判不了"
                              % (top or "?"))

    p = _git_try(repo, ["rev-list", "--reverse", "%s..HEAD" % since])
    if p is None:
        return None, "SKIP", "git rev-list 调用失败 ⇒ 判不了"
    if p.returncode != 0:
        err = (p.stderr or "").strip()
        if re.search(r"bad revision|unknown revision|ambiguous", err, re.I):
            return None, "USAGE", "ref 不存在或不可解析：%s" % since
        return None, "SKIP", "git rev-list 失败 ⇒ 判不了：%s" % err

    shas = [ln.strip() for ln in p.stdout.split("\n") if ln.strip()]
    if not shas:
        return None, "EMPTY", ""

    commits = []
    for sha in shas:
        p = _git_try(repo, ["log", "-1", "--format=%P%x1f%B", sha])
        if p is None:
            return None, "SKIP", "git log 调用失败 ⇒ 判不了"
        if p.returncode != 0:
            return None, "SKIP", "git log 失败（%s）⇒ 判不了" % sha
        parents_s, _, message = p.stdout.partition("\x1f")
        parents = parents_s.split()

        p = _git_try(repo, ["-c", "core.quotePath=false", "diff-tree", "--no-commit-id",
                            "--name-only", "-r", "-M", "--root", sha])
        if p is None:
            return None, "SKIP", "git diff-tree 调用失败 ⇒ 判不了"
        if p.returncode != 0:
            return None, "SKIP", "git diff-tree 失败（%s）⇒ 判不了" % sha
        files = []
        for ln in p.stdout.split("\n"):
            ln = ln.strip()
            if not ln:
                continue
            if len(ln) >= 2 and ln[0] == '"' and ln[-1] == '"':
                ln = ln[1:-1]
            files.append(ln.replace("\\", "/"))

        subject = message.strip().split("\n")[0] if message.strip() else ""
        commits.append({"sha": sha, "parents": parents, "message": message,
                        "files": files, "subject": subject})
    return commits, None, None


def _tree_exists_factory(repo: str, commit: dict):
    """构造「该路径在本笔（或其父提交）里是否存在」的判定函数。

    ★ **为什么不能只看工作树**（2026-10-25，负责人实测）：
      一笔提交若**删除**了某个文件，该路径在提交后的工作树里**不存在**
      ⇒ 旧的"工作树存在性"口径会把**合法声明**判成 V3 红；
      而 V1 又**要求**声明它（它在 diff 列表里）
      ⇒ **两条判据互斥** ⇒ **任何删除操作都无法通过门禁**（结构性假红）。
      ⇒ 口径改为：**该笔提交的树** ∪ **其首个父提交的树**。
      （AGENTS.md §3.5 第 7 条：落地清单必须带上"已删除"的文件。）

    ★ **判不了 ⇒ 不判红**：git 调用失败（非"路径不存在"的退出码）⇒ 宽松放行
      ⇒ 宁可漏报，也**不得**因为量具自身出问题而制造假红。
    """
    cache: dict[str, bool] = {}
    sha = commit.get("sha", "")
    parents = commit.get("parents") or []
    trees = [sha] + (parents[:1] if parents else [])

    def exists(rel: str) -> bool:
        if rel in cache:
            return cache[rel]
        verdict = False
        for tree in trees:
            p = _git_try(repo, ["cat-file", "-e", "%s:%s" % (tree, rel)])
            if p is None:
                verdict = True          # git 不可用 ⇒ 判不了 ⇒ 不判红
                break
            if p.returncode == 0:
                verdict = True          # 该树里有这个路径
                break
            if p.returncode not in (1, 128):
                verdict = True          # 不是"路径不存在"的结论 ⇒ 判不了 ⇒ 不判红
                break
        cache[rel] = verdict
        return verdict

    return exists


# ── 检查模式 ───────────────────────────────────────────────────────────────

def run_check(repo: str, since: str) -> int:
    print("=" * 78)
    print("XGUI 门禁：提交信息 trailer ⇄ 该笔 diff 文件集 对账（commitmsg）")
    print("=" * 78)
    print("  仓库根：%s" % repo)
    print("  扫描范围：%s..HEAD" % since)
    print("  diff 口径：%s" % DIFF_CMD)
    print("  V3 口径：路径须存在于**该笔提交的树**或其**首个父提交的树**"
          "（⇒ 声明「本笔删掉的文件」合法 ⇒ V1 与 V3 不互斥）")

    commits, kind, msg = collect(repo, since)
    if kind == "USAGE":
        print("  ✗ 用法错：%s" % msg)
        return RC_USAGE
    if kind == "SKIP":
        print("  ⚠ 判不了（SKIPPED，不是绿）：%s" % msg)
        return RC_SKIP
    if kind == "EMPTY":
        print("  ⚠ 判不了（SKIPPED，不是绿）：扫描面为空（%s..HEAD 之间没有任何提交）"
              % since)
        print("     ⇒ **不得当绿**：换一个有后续提交的 ref 再跑。")
        return RC_SKIP

    red = green = skipped = 0
    per_code = {"V1": 0, "V2": 0, "V3": 0}
    for c in commits:
        if len(c["parents"]) > 1:
            skipped += 1
            print("  [--] %s  %s" % (c["sha"][:7], c["subject"]))
            print("        合并提交（%d 个父）⇒ diff-tree 不产文件集 ⇒ 本笔判不了"
                  % len(c["parents"]))
            continue
        findings = judge(c["message"], c["files"], _tree_exists_factory(repo, c))
        if findings:
            red += 1
            print("  [✗] %s  %s" % (c["sha"][:7], c["subject"]))
            for code, detail in findings:
                per_code[code] = per_code.get(code, 0) + 1
                print("        %s  %s" % (code, detail))
        else:
            green += 1
            print("  [✓] %s  %s" % (c["sha"][:7], c["subject"]))

    judged = red + green
    print("  ── 汇总 ──")
    print("  本轮扫描 %d 笔（判定 %d 笔 / 跳过 %d 笔〔合并提交〕）"
          % (len(commits), judged, skipped))
    print("  判红 %d 笔 / 判绿 %d 笔" % (red, green))
    print("  判红明细（按判据）：V1 %s %d 笔 / V2 %s %d 笔 / V3 %s %d 笔"
          % (CODE_NAME["V1"], per_code["V1"], CODE_NAME["V2"], per_code["V2"],
             CODE_NAME["V3"], per_code["V3"]))
    if red:
        print("  结论：**判红**（%d 笔违反 trailer ⇄ diff 一致性）" % red)
        return RC_RED
    print("  结论：**通过**（扫描面 %d 笔全部一致）" % judged)
    return RC_OK


# ── 判别力自检（--self） ───────────────────────────────────────────────────

#: git 替身（stub）的源码：只读、无副作用 ⇒ 自检**不产生任何 git 写操作**。
STUB_GIT_SRC = r'''#!/usr/bin/env python3
"""commitmsg --self 的 git 替身：按夹具回答 rev-parse/rev-list/log/diff-tree。"""
import json
import os
import sys

argv = sys.argv[1:]
log_path = os.environ.get("XGUI_COMMITMSG_STUB_LOG")
if log_path:
    with open(log_path, "a", encoding="utf-8") as fh:
        fh.write(json.dumps(argv, ensure_ascii=False) + "\n")
fx_path = os.environ.get("XGUI_COMMITMSG_STUB")
if not fx_path:
    sys.stderr.write("stub git: 缺 XGUI_COMMITMSG_STUB\n")
    sys.exit(2)
with open(fx_path, encoding="utf-8") as fh:
    fx = json.load(fh)

i = 0
c_dir = ""
while i < len(argv):
    if argv[i] == "-C":
        c_dir = argv[i + 1]
        i += 2
        continue
    if argv[i] == "-c":
        i += 2
        continue
    break
rest = argv[i:]
sub = rest[0] if rest else ""
commits = fx.get("commits", {})

if sub == "rev-parse":
    if "--show-toplevel" in rest:
        sys.stdout.write(c_dir + "\n")
    else:
        sys.stdout.write(fx.get("gitdir", ".git") + "\n")
    sys.exit(0)
if sub == "rev-list":
    err = fx.get("revlist_error")
    if err:
        sys.stderr.write(err + "\n")
        sys.exit(128)
    out = fx.get("revlist", [])
    if out:
        sys.stdout.write("\n".join(out) + "\n")
    sys.exit(0)
if sub == "log":
    rec = commits.get(rest[-1])
    if rec is None:
        sys.stderr.write("stub git: 未知提交 %s\n" % rest[-1])
        sys.exit(128)
    sys.stdout.write(rec.get("parents", "") + "\x1f" + rec.get("message", ""))
    sys.exit(0)
if sub == "diff-tree":
    rec = commits.get(rest[-1])
    if rec is None:
        sys.stderr.write("stub git: 未知提交 %s\n" % rest[-1])
        sys.exit(128)
    files = rec.get("files", [])
    if files:
        sys.stdout.write("\n".join(files) + "\n")
    sys.exit(0)
if sub == "cat-file":
    # V3 的「树口径」核对：<sha>:<path> 存在 ⇒ rc=0；不存在 ⇒ rc=128。
    spec = rest[-1] if rest else ""
    sha, _, path = spec.partition(":")
    trees = fx.get("trees", {})
    cands = [sha]
    rec = commits.get(sha)
    if rec is not None:
        cands += rec.get("parents", "").split()[:1]
    for cand in cands:
        if path in trees.get(cand, []):
            sys.exit(0)
    sys.stderr.write("stub git: 路径不存在 %s\n" % spec)
    sys.exit(128)
sys.stderr.write("stub git: 不支持的子命令 %s\n" % sub)
sys.exit(128)
'''


def _codes(findings) -> list[str]:
    return [c for c, _ in findings]


def _detail_has(findings, needle: str) -> bool:
    return any(needle in d for _, d in findings)


def run_self(repo: str) -> int:
    """判别力自检：**真负例必须判红**，干净样本必须判绿，git 口径锚点必须命中。"""
    print("=" * 78)
    print("XGUI 工具自检：commitmsg 的判别力（--self）")
    print("=" * 78)
    fails: list[str] = []
    total = 0

    def check(name: str, ok: bool, detail: str):
        nonlocal total
        total += 1
        print("  [%s] %s：%s" % ("OK " if ok else "BAD", name, detail))
        if not ok:
            fails.append(name)

    # ── A 组：判据级（纯函数，不依赖 git） ─────────────────────────────────
    def exists(rel: str) -> bool:
        return rel in {"README.md", "src/App/Resource.cpp", "tools/commitmsg.py"}

    base_msg = ("fix(app): 闭合路径越限错误码违约\n"
                "\n"
                "Changed-Paths: README.md\n")
    base_files = ["README.md"]

    # A1 正例：声明 == diff ⇒ 绿
    f = judge(base_msg, base_files, exists)
    check("A1 正例·声明与 diff 一致 ⇒ 判绿", not f,
          "预期红 0 条 / 实际红 %d 条 %s" % (len(f), _codes(f)))

    # A2 负例：多声明一个文件 ⇒ V1
    f = judge(base_msg.replace("README.md\n", "README.md, src/App/Resource.cpp\n"),
              base_files, exists)
    check("A2 负例·trailer 多声明一个文件 ⇒ 判红",
          "V1" in _codes(f) and _detail_has(f, "src/App/Resource.cpp"),
          "预期红(V1) / 实际红 %d 条 %s%s"
          % (len(f), _codes(f), "；点名了多出来的路径" if _detail_has(f, "src/App/Resource.cpp") else "；**未点名**"))

    # A3 负例：漏声明一个文件 ⇒ V1
    f = judge(base_msg, ["README.md", "src/App/Resource.cpp"], exists)
    check("A3 负例·trailer 漏声明一个文件 ⇒ 判红",
          "V1" in _codes(f) and _detail_has(f, "src/App/Resource.cpp"),
          "预期红(V1) / 实际红 %d 条 %s%s"
          % (len(f), _codes(f), "；点名了漏掉的文件" if _detail_has(f, "src/App/Resource.cpp") else "；**未点名**"))

    # A4 负例：声明的路径不存在于仓库 ⇒ V3
    f = judge(base_msg.replace("README.md\n", "README.md, zzz/nope.cpp\n"),
              base_files, exists)
    check("A4 负例·声明的路径不存在 ⇒ 判红",
          "V3" in _codes(f) and _detail_has(f, "zzz/nope.cpp"),
          "预期红(V3) / 实际红 %d 条 %s%s"
          % (len(f), _codes(f), "；点名了不存在的路径" if _detail_has(f, "zzz/nope.cpp") else "；**未点名**"))

    # A5 负例：缺 trailer ⇒ V2
    f = judge("fix(app): 没有 trailer 的信息\n", base_files, exists)
    check("A5 负例·缺 Changed-Paths: trailer ⇒ 判红",
          "V2" in _codes(f),
          "预期红(V2) / 实际红 %d 条 %s" % (len(f), _codes(f)))

    # A6 负例：绝对路径 ⇒ V3
    f = judge(base_msg.replace("README.md\n", "/etc/passwd\n"), base_files, exists)
    check("A6 负例·声明绝对路径 ⇒ 判红",
          "V3" in _codes(f) and _detail_has(f, "绝对路径"),
          "预期红(V3) / 实际红 %d 条 %s" % (len(f), _codes(f)))

    # A7 负例：含 `..` ⇒ V3
    f = judge(base_msg.replace("README.md\n", "../outside.cpp\n"), base_files, exists)
    check("A7 负例·声明含 `..` 的路径 ⇒ 判红",
          "V3" in _codes(f) and _detail_has(f, ".."),
          "预期红(V3) / 实际红 %d 条 %s" % (len(f), _codes(f)))

    # A8 负例：大小写不符 ⇒ 视为缺 trailer ⇒ V2
    f = judge(base_msg.replace("Changed-Paths:", "changed-paths:"), base_files, exists)
    check("A8 负例·trailer 键大小写不符 ⇒ 判红",
          "V2" in _codes(f),
          "预期红(V2) / 实际红 %d 条 %s" % (len(f), _codes(f)))

    # A9 负例：trailer 不在末段 ⇒ 视为缺 trailer ⇒ V2
    f = judge("fix(app): 信息\n\nChanged-Paths: README.md\n\n又一段正文。\n",
              base_files, exists)
    check("A9 负例·trailer 不在末段 ⇒ 判红",
          "V2" in _codes(f),
          "预期红(V2) / 实际红 %d 条 %s" % (len(f), _codes(f)))

    # A10 负例：重复 trailer ⇒ 声明歧义 ⇒ V2
    f = judge(base_msg + "Changed-Paths: README.md\n", base_files, exists)
    check("A10 负例·重复的 Changed-Paths: trailer ⇒ 判红",
          "V2" in _codes(f),
          "预期红(V2) / 实际红 %d 条 %s" % (len(f), _codes(f)))

    # A11 正例：多行形式 ⇒ 解析正确 ⇒ 绿
    f = judge("fix(app): 多行形式\n\nChanged-Paths:\n  README.md\n  src/App/Resource.cpp\n",
              ["README.md", "src/App/Resource.cpp"], exists)
    check("A11 正例·多行 trailer 形式 ⇒ 判绿", not f,
          "预期红 0 条 / 实际红 %d 条 %s" % (len(f), _codes(f)))

    # A12 负例：空声明 + 非空 diff ⇒ V1（漏声明）
    f = judge("fix(app): 空声明\n\nChanged-Paths: (none)\n", base_files, exists)
    check("A12 负例·空声明但 diff 非空 ⇒ 判红",
          "V1" in _codes(f),
          "预期红(V1) / 实际红 %d 条 %s" % (len(f), _codes(f)))

    # ── B 组：CLI 端到端（git 替身 ⇒ **零 git 写操作**） ───────────────────
    tmp = tempfile.mkdtemp(prefix="xgui_commitmsg_self_")
    atexit.register(shutil.rmtree, tmp, True)
    bindir = os.path.join(tmp, "bin")
    fixdir = os.path.join(tmp, "repo")
    os.makedirs(bindir)
    os.makedirs(os.path.join(fixdir, "src", "App"))
    for rel in ("README.md", os.path.join("src", "App", "Resource.cpp")):
        with open(os.path.join(fixdir, rel), "w", encoding="utf-8") as fh:
            fh.write("fixture\n")

    stub = os.path.join(bindir, "git")
    with open(stub, "w", encoding="utf-8") as fh:
        fh.write(STUB_GIT_SRC)
    os.chmod(stub, 0o755)

    fx_path = os.path.join(tmp, "fixture.json")
    log_path = os.path.join(tmp, "calls.log")

    def write_fx(revlist, commits, **extra):
        data = {"gitdir": ".git", "revlist": revlist, "commits": commits}
        # ★ 默认树：把**所有**提交里出现过的文件都算作"存在"（与旧的"工作树
        #   存在性"口径等价）⇒ 既有夹具（B1/B2/B4/B5）的行为**不变**；
        #   只有要制造"不存在 / 本笔被删"时才**显式覆盖**这张表（B6/B7）。
        if "trees" not in extra:
            union = []
            for rec in commits.values():
                for f in rec.get("files", []):
                    if f not in union:
                        union.append(f)
            extra["trees"] = {sha: list(union) for sha in
                              list(commits.keys()) + ["c0"]}
        data.update(extra)
        with open(fx_path, "w", encoding="utf-8") as fh:
            json.dump(data, fh, ensure_ascii=False)

    def run_cli():
        env = dict(os.environ)
        env["PATH"] = bindir + os.pathsep + env.get("PATH", "")
        env["XGUI_COMMITMSG_STUB"] = fx_path
        env["XGUI_COMMITMSG_STUB_LOG"] = log_path
        return subprocess.run([sys.executable, os.path.abspath(__file__), "--check",
                               "--since", "HEAD~1", "--repo", fixdir],
                              capture_output=True, text=True, errors="replace",
                              env=env, timeout=180)

    clean = {"c1": {"parents": "c0",
                    "message": "fix(a): 干净样本\n\nChanged-Paths: README.md\n",
                    "files": ["README.md"]}}
    dirty = {"c1": {"parents": "c0",
                    "message": "fix(a): 多声明\n\nChanged-Paths: README.md, "
                               "src/App/Resource.cpp\n",
                    "files": ["README.md"]}}

    # B1 端到端正例：干净样本 ⇒ rc=0
    write_fx(["c1"], clean)
    if os.path.exists(log_path):
        os.remove(log_path)
    p = run_cli()
    out = (p.stdout or "") + (p.stderr or "")
    check("B1 端到端·干净样本 ⇒ 退出码 0",
          p.returncode == RC_OK and "判红 0 笔" in out,
          "rc=%d（期望 0）%s" % (p.returncode, "" if p.returncode == RC_OK else "；输出：%s" % out[-300:]))

    # B2 端到端负例：多声明 ⇒ rc=1 且**逐条点名**
    write_fx(["c1"], dirty)
    p = run_cli()
    out = (p.stdout or "") + (p.stderr or "")
    check("B2 端到端·多声明 ⇒ 退出码 1 且点名",
          p.returncode == RC_RED and "src/App/Resource.cpp" in out and "c1" in out,
          "rc=%d（期望 1）%s" % (p.returncode, "" if p.returncode == RC_RED else "；输出：%s" % out[-300:]))

    # B3 端到端负例：扫描面为空 ⇒ rc=77（**不是 0**）
    write_fx([], clean)
    p = run_cli()
    out = (p.stdout or "") + (p.stderr or "")
    check("B3 端到端·扫描面为空 ⇒ 退出码 77（不是 0）",
          p.returncode == RC_SKIP and "扫描面为空" in out,
          "rc=%d（期望 77）%s" % (p.returncode, "" if p.returncode == RC_SKIP else "；输出：%s" % out[-300:]))

    # B4 锚点断言：git 调用口径必须含 `-c core.quotePath=false`（否则非 ASCII 路径假红）
    write_fx(["c1"], clean)
    if os.path.exists(log_path):
        os.remove(log_path)
    run_cli()
    calls = []
    if os.path.exists(log_path):
        with open(log_path, encoding="utf-8") as fh:
            calls = [json.loads(ln) for ln in fh if ln.strip()]
    dt = [c for c in calls if "diff-tree" in c]
    anchor_ok = bool(dt) and all(
        "core.quotePath=false" in c and "--no-commit-id" in c and "--name-only" in c
        and "-r" in c and "-M" in c for c in dt)
    check("B4 锚点·git diff-tree 调用口径正确",
          anchor_ok,
          ("命中 %d 次 diff-tree 调用，口径含 core.quotePath=false 等" % len(dt))
          if anchor_ok else
          "**锚点未命中 ⇒ 对照无效**：实际调用 = %s" % (calls or "（无）"))

    # B5 端到端（**真 git**）：本副本有 .git 时跑真实仓库；没有 ⇒ 显式跳过
    if os.path.isdir(os.path.join(repo, ".git")):
        p = subprocess.run([sys.executable, os.path.abspath(__file__), "--check",
                            "--since", "HEAD~1", "--repo", repo],
                           capture_output=True, text=True, errors="replace",
                           timeout=300)
        out = (p.stdout or "") + (p.stderr or "")
        n_rev = subprocess.run(["git", "-C", repo, "rev-list", "--reverse", "HEAD~1..HEAD"],
                               capture_output=True, text=True, errors="replace").stdout
        want = len([ln for ln in n_rev.split("\n") if ln.strip()])
        m = re.search(r"本轮扫描 (\d+) 笔", out)
        got = int(m.group(1)) if m else -1
        check("B5 端到端·真 git 扫描面与 rev-list 一致",
              got == want and p.returncode in (RC_OK, RC_RED),
              "工具报扫描 %d 笔 / git rev-list 报 %d 笔；rc=%d" % (got, want, p.returncode))
    else:
        print("  [--] B5 端到端·真 git：本副本没有 .git ⇒ **显式跳过**（不是失败）")

    # B6 端到端（**删除**）：本笔删掉了 old.txt，trailer 声明它 ⇒ 必须**判绿**
    #   ★ 这条守的是 V1∩V3 的**互斥陷阱**：V1 要求"声明 diff 里的每个文件"
    #     （含**被删的**），V3 要求"声明的路径存在" ⇒ 若 V3 只看**工作树** ⇒
    #     **任何删除操作都无法通过门禁**（结构性假红，且与 AGENTS.md §3.5
    #     第 7 条"清单必须带上已删除的文件"直接冲突）。
    del_commit = {"c1": {"parents": "c0",
                         "message": "fix(a): 删除一个文件\n\nChanged-Paths: "
                                    "README.md, old.txt\n",
                         "files": ["README.md", "old.txt"]}}
    write_fx(["c1"], del_commit,
             trees={"c0": ["README.md", "old.txt"], "c1": ["README.md"]})
    p = run_cli()
    out = (p.stdout or "") + (p.stderr or "")
    check("B6 端到端·声明「本笔删掉的文件」 ⇒ 退出码 0（V3 不得判红）",
          p.returncode == RC_OK and "判红 0 笔" in out,
          "rc=%d（期望 0）%s" % (p.returncode,
                                 "" if p.returncode == RC_OK else "；输出：%s" % out[-300:]))

    # B7 端到端负例：声明的路径在**该笔与其父提交两棵树里都不存在** ⇒ V3 判红
    ghost_commit = {"c1": {"parents": "c0",
                           "message": "fix(a): 声明了不存在的路径\n\nChanged-Paths: "
                                      "README.md, ghost.txt\n",
                           "files": ["README.md", "ghost.txt"]}}
    write_fx(["c1"], ghost_commit,
             trees={"c0": ["README.md"], "c1": ["README.md"]})
    p = run_cli()
    out = (p.stdout or "") + (p.stderr or "")
    check("B7 端到端·声明的路径两棵树里都没有 ⇒ 退出码 1 且点名",
          p.returncode == RC_RED and "ghost.txt" in out and "V3" in out,
          "rc=%d（期望 1）%s" % (p.returncode,
                                 "" if p.returncode == RC_RED else "；输出：%s" % out[-300:]))

    print("  ── 自检汇总 ──")
    print("  用例 %d 个；失败 %d 个" % (total, len(fails)))
    if fails:
        print("  自证结论：**量具没牙**（失败用例：%s）" % ", ".join(fails))
        return RC_RED
    print("  自证结论：**量具有牙**（每个负例都真的判红，干净样本判绿，锚点命中）")
    return RC_OK


# ── 命令行入口 ─────────────────────────────────────────────────────────────

def main(argv=None) -> int:
    ap = argparse.ArgumentParser(
        prog="commitmsg.py",
        description="提交信息 Changed-Paths: trailer ⇄ 该笔 diff 文件集 对账")
    ap.add_argument("--check", action="store_true", help="扫描模式（需要 --since）")
    ap.add_argument("--self", dest="self_mode", action="store_true", help="判别力自检")
    ap.add_argument("--since", help="扫描起点 ref（commit 或 tag）")
    ap.add_argument("--repo", default=None,
                    help="仓库根（默认＝本脚本所在仓库）；给的目录**必须就是仓库根**")
    args = ap.parse_args(argv)

    repo = os.path.abspath(args.repo) if args.repo else \
        os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

    if args.self_mode:
        if args.check:
            print("用法错：--self 与 --check 互斥", file=sys.stderr)
            return RC_USAGE
        return run_self(repo)
    if not args.check:
        print("用法错：必须给 --check --since <ref> 或 --self", file=sys.stderr)
        return RC_USAGE
    if not args.since:
        print("用法错：--check 必须给 --since <ref>（约定生效前的提交没有 trailer，"
              "不应被扫）", file=sys.stderr)
        return RC_USAGE
    return run_check(repo, args.since)


if __name__ == "__main__":
    sys.exit(main())
