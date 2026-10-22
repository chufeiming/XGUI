/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Regex.cpp
 *  模块:   component（可选高级控件库） / internal / regex（正则引擎实现）
 *  职责:   正则子集的解析、编译（Thompson NFA）与并行状态集匹配
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **三段式**：解析成 AST（显式帧栈）→ 编译成 Thompson NFA（显式任务栈 + 补
 *      丁链）→ 并行状态集模拟（显式线程栈）。全程无递归 ⇒ 无栈深风险，且满足
 *      lint 的 L018。为什么不用回溯：回溯在病态输入上是指数级的（"炸弹输入"，
 *      12 篇 §3）；NFA 模拟的复杂度是线性于文本长度的。
 *
 *      **左优先语义**：同一起点下先出现的分支优先（`a|ab` 匹配 "ab" 得 "a"）；
 *      多个起点中最靠左的优先。匹配记录按"起点更小 ⇒ 更优；起点相同 ⇒ 线程优
 *      先级更高（列表下标更小）⇒ 更优"裁决。
 *
 *      **不支持的语法按非法模式报错**（不静默降级）：反向引用、环视、{n,m} 计
 *      数重复、Unicode 类别、多行模式。
 *------------------------------------------------------------------------------
 *  依赖:   component/findreplace/regex、core/status
 *  导出:   namespace xgcomp { regexCompile, regexSearch }
 *  不变量: 编译产物的状态数 <= kRegexMaxStates；匹配满足
 *          outStart <= outEnd <= 文本长度
 *  线程:   无状态（纯函数）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（E4 Component 层：B3 批次）
 *      2026-10-23  rev2  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *============================================================================*/
#include "Component/FindReplace/Regex.h"

#include <string.h>

namespace xgcomp {
namespace {

/* ── 容量常量 ─────────────────────────────────────────────────────────── */

/// AST 节点上限。
constexpr int32_t kMaxNodes = 256;

/// 补丁链上限。
constexpr int32_t kMaxPatches = 1024;

/// 解析帧栈深度上限（括号嵌套层数）。
constexpr int32_t kMaxFrames = 32;

/// 编译任务栈上限。
constexpr int32_t kMaxTasks = 1024;

/// 模拟线程栈上限（分支展开深度；模式长度受限 ⇒ 深度有界）。
constexpr int32_t kMaxThreadStack = 256;

/* ── AST ──────────────────────────────────────────────────────────────── */

/// AST 节点类型。
enum class NodeType : uint8_t {
    Empty,  ///< 空（零消耗）
    Char,   ///< 字面字符
    Any,    ///< 任意字符
    Class,  ///< 字符类
    Cat,    ///< 串联
    Alt,    ///< 分支
    Star,   ///< 0 次以上
    Plus,   ///< 1 次以上
    Quest,  ///< 0 或 1 次
    Bol,    ///< 文本开头锚点
    Eol     ///< 文本结尾锚点
};

/// AST 节点。
struct Node {
    NodeType type;     ///< 节点类型
    uint8_t ch;        ///< Char 节点的字符
    uint8_t cls[32];   ///< Class 节点的字符位图
    int32_t a;         ///< 子节点 1
    int32_t b;         ///< 子节点 2
    int32_t next;      ///< 序列链表后继
};

/// AST（定长节点数组）。
struct Ast {
    int32_t count;         ///< 节点数
    Node    nodes[kMaxNodes]; ///< 节点数组
};

/// 解析帧（一个括号层级）。
struct Frame {
    int32_t seqHead;  ///< 当前分支的链表头
    int32_t seqTail;  ///< 当前分支的链表尾
    int32_t altHead;  ///< 已完成分支的链表头
    int32_t altTail;  ///< 已完成分支的链表尾
};

/* ── 补丁链 ───────────────────────────────────────────────────────────── */

/// 补丁项（待回填的目标地址）。
struct PatchItem {
    int32_t pc;    ///< 待回填的指令下标
    int32_t slot;  ///< 0 ⇒ 回填 out；1 ⇒ 回填 out2
    int32_t next;  ///< 链上的下一项
};

/// 构造器状态（AST ⇒ NFA 的构建过程）。
struct Builder {
    RegexProgram* prog;                ///< 编译产物
    PatchItem     patches[kMaxPatches]; ///< 补丁数组
    int32_t       patchCount;           ///< 补丁数
    int32_t       cstart[kMaxNodes];    ///< 节点 ⇒ 起始状态
    int32_t       cpatch[kMaxNodes];    ///< 节点 ⇒ 补丁链头
};

/// 新建补丁项（失败返回 -1）。
int32_t patchNew(Builder* c, int32_t pc, int32_t slot) {
    if (c->patchCount >= kMaxPatches) {
        return -1;
    }
    const int32_t idx = c->patchCount++;
    c->patches[idx].pc = pc;
    c->patches[idx].slot = slot;
    c->patches[idx].next = -1;
    return idx;
}

/// 拼接两条补丁链（返回新的链头）。
int32_t patchConcat(Builder* c, int32_t a, int32_t b) {
    if (a < 0) {
        return b;
    }
    if (b < 0) {
        return a;
    }
    int32_t tail = a;
    while (c->patches[tail].next >= 0) {
        tail = c->patches[tail].next;
    }
    c->patches[tail].next = b;
    return a;
}

/// 把一条补丁链全部回填到目标地址。
void patchResolve(Builder* c, int32_t list, int32_t target) {
    for (int32_t i = list; i >= 0; i = c->patches[i].next) {
        if (c->patches[i].slot == 0) {
            c->prog->inst[c->patches[i].pc].out = target;
        } else {
            c->prog->inst[c->patches[i].pc].out2 = target;
        }
    }
}

/* ── 字符工具 ─────────────────────────────────────────────────────────── */

/// 字符转小写（ASCII）。
uint8_t lowerAscii(uint8_t c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<uint8_t>(c - 'A' + 'a');
    }
    return c;
}

/// 位图置位。
void bitSet(uint8_t* cls, uint8_t c) {
    cls[c >> 3] = static_cast<uint8_t>(cls[c >> 3] | (1u << (c & 7u)));
}

/// 位图取位。
bool bitGet(const uint8_t* cls, uint8_t c) {
    return (cls[c >> 3] & (1u << (c & 7u))) != 0;
}

/// 两个字符是否相等（可选大小写折叠）。
bool charEqual(uint8_t a, uint8_t b, bool fold) {
    if (a == b) {
        return true;
    }
    if (!fold) {
        return false;
    }
    return lowerAscii(a) == lowerAscii(b);
}

/// 预定义字符类（\d \w \s 及其取反）写入位图。
void addPredefinedClass(char kind, uint8_t* cls) {
    for (int32_t i = 0; i < 256; ++i) {
        const uint8_t c = static_cast<uint8_t>(i);
        bool hit = false;
        switch (kind) {
            case 'd': hit = (c >= '0' && c <= '9'); break;
            case 'w': hit = ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
                             || (c >= 'A' && c <= 'Z') || c == '_'); break;
            case 's': hit = (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'
                             || c == '\v'); break;
            default: hit = false; break;
        }
        switch (kind) {
            case 'D': hit = !((c >= '0' && c <= '9')); break;
            case 'W': hit = !(((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
                               || (c >= 'A' && c <= 'Z') || c == '_')); break;
            case 'S': hit = !((c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'
                               || c == '\v')); break;
            default: break;
        }
        if (hit) {
            bitSet(cls, c);
        }
    }
}

/// 转义字符是否是预定义字符类。
bool isPredefinedClass(char e) {
    return e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S';
}

/// 转义字符对应的字面字符（\n \t \r 及其它）。
uint8_t escapeLiteral(char e) {
    switch (e) {
        case 'n': return static_cast<uint8_t>('\n');
        case 't': return static_cast<uint8_t>('\t');
        case 'r': return static_cast<uint8_t>('\r');
        default: return static_cast<uint8_t>(e);
    }
}

/* ── AST 构建 ─────────────────────────────────────────────────────────── */

/// 新建节点（失败返回 -1）。
int32_t newNode(Ast* ast, NodeType type) {
    if (ast->count >= kMaxNodes) {
        return -1;
    }
    const int32_t idx = ast->count++;
    Node& node = ast->nodes[idx];
    memset(&node, 0, sizeof(node));
    node.type = type;
    node.a = -1;
    node.b = -1;
    node.next = -1;
    return idx;
}

/// 往当前分支追加一个节点。
void seqAppend(Ast* ast, Frame* frame, int32_t node) {
    if (frame->seqHead < 0) {
        frame->seqHead = node;
        frame->seqTail = node;
        return;
    }
    ast->nodes[frame->seqTail].next = node;
    frame->seqTail = node;
}

/// 把节点链表折成一个串联节点（返回 -1 表示超出容量）。
int32_t buildCat(Ast* ast, int32_t head) {
    if (head < 0) {
        return newNode(ast, NodeType::Empty);
    }
    int32_t items[kMaxNodes];
    int32_t n = 0;
    for (int32_t i = head; i >= 0 && n < kMaxNodes; i = ast->nodes[i].next) {
        items[n] = i;
        ++n;
    }
    if (n == 1) {
        return items[0];
    }
    int32_t acc = items[n - 1];
    for (int32_t i = n - 2; i >= 0; --i) {
        const int32_t cat = newNode(ast, NodeType::Cat);
        if (cat < 0) {
            return -1;
        }
        ast->nodes[cat].a = items[i];
        ast->nodes[cat].b = acc;
        acc = cat;
    }
    return acc;
}

/// 把分支链表折成一个分支节点。
int32_t buildAlt(Ast* ast, int32_t head) {
    if (head < 0) {
        return newNode(ast, NodeType::Empty);
    }
    int32_t items[kMaxNodes];
    int32_t n = 0;
    for (int32_t i = head; i >= 0 && n < kMaxNodes; i = ast->nodes[i].next) {
        items[n] = i;
        ++n;
    }
    if (n == 1) {
        return items[0];
    }
    int32_t acc = items[n - 1];
    for (int32_t i = n - 2; i >= 0; --i) {
        const int32_t alt = newNode(ast, NodeType::Alt);
        if (alt < 0) {
            return -1;
        }
        ast->nodes[alt].a = items[i];
        ast->nodes[alt].b = acc;
        acc = alt;
    }
    return acc;
}

/// 结束当前分支（遇到 `|`），把它并入分支链表。
int32_t closeBranch(Ast* ast, Frame* frame) {
    const int32_t branch = buildCat(ast, frame->seqHead);
    if (branch < 0) {
        return -1;
    }
    if (frame->altHead < 0) {
        frame->altHead = branch;
        frame->altTail = branch;
    } else {
        ast->nodes[frame->altTail].next = branch;
        frame->altTail = branch;
    }
    frame->seqHead = -1;
    frame->seqTail = -1;
    return branch;
}

/* ── 解析 ─────────────────────────────────────────────────────────────── */

/**
 * @brief 解析模式成 AST。
 * @param[in]  pattern 模式文本。
 * @param[out] ast     AST 输出。
 * @param[out] outRoot 根节点下标输出。
 * @return XgStatus 成功返回 XG_OK；模式非法返回 XG_BAD_PARAM；超限返回
 *         XG_OVERFLOW。
 */
XgStatus parsePattern(const char* pattern, Ast* ast, int32_t* outRoot) {
    memset(ast, 0, sizeof(*ast));
    Frame frames[kMaxFrames];
    for (int32_t i = 0; i < kMaxFrames; ++i) {
        frames[i].seqHead = -1;
        frames[i].seqTail = -1;
        frames[i].altHead = -1;
        frames[i].altTail = -1;
    }
    int32_t depth = 0;
    const char* p = pattern;
    while (*p != '\0') {
        const char c = *p;
        if (c == '(') {
            if (depth + 1 >= kMaxFrames) {
                return XG_OVERFLOW;
            }
            ++depth;
            frames[depth].seqHead = -1;
            frames[depth].seqTail = -1;
            frames[depth].altHead = -1;
            frames[depth].altTail = -1;
            ++p;
            continue;
        }
        if (c == ')') {
            if (depth == 0) {
                return XG_BAD_PARAM;  /* 多余的右括号 */
            }
            Frame& frame = frames[depth];
            int32_t group = -1;
            if (frame.altHead >= 0) {
                if (closeBranch(ast, &frame) < 0) {
                    return XG_OVERFLOW;
                }
                group = buildAlt(ast, frame.altHead);
                frame.altHead = -1;
                frame.altTail = -1;
            } else {
                group = buildCat(ast, frame.seqHead);
                frame.seqHead = -1;
                frame.seqTail = -1;
            }
            if (group < 0) {
                return XG_OVERFLOW;
            }
            --depth;
            seqAppend(ast, &frames[depth], group);
            ++p;
            continue;
        }
        if (c == '|') {
            if (closeBranch(ast, &frames[depth]) < 0) {
                return XG_OVERFLOW;
            }
            ++p;
            continue;
        }
        if (c == '*' || c == '+' || c == '?') {
            Frame& frame = frames[depth];
            if (frame.seqTail < 0) {
                return XG_BAD_PARAM;  /* 量词没有前置原子 */
            }
            int32_t prev = -1;
            for (int32_t i = frame.seqHead; i >= 0; i = ast->nodes[i].next) {
                if (ast->nodes[i].next == frame.seqTail) {
                    prev = i;
                    break;
                }
            }
            NodeType type = NodeType::Star;
            if (c == '+') {
                type = NodeType::Plus;
            } else if (c == '?') {
                type = NodeType::Quest;
            }
            const int32_t atom = frame.seqTail;
            const int32_t quant = newNode(ast, type);
            if (quant < 0) {
                return XG_OVERFLOW;
            }
            ast->nodes[quant].a = atom;
            if (prev < 0) {
                frame.seqHead = quant;
            } else {
                ast->nodes[prev].next = quant;
            }
            frame.seqTail = quant;
            ++p;
            continue;
        }
        if (c == '^' || c == '$') {
            const int32_t node = newNode(ast, (c == '^') ? NodeType::Bol : NodeType::Eol);
            if (node < 0) {
                return XG_OVERFLOW;
            }
            seqAppend(ast, &frames[depth], node);
            ++p;
            continue;
        }
        if (c == '.') {
            const int32_t node = newNode(ast, NodeType::Any);
            if (node < 0) {
                return XG_OVERFLOW;
            }
            seqAppend(ast, &frames[depth], node);
            ++p;
            continue;
        }
        if (c == '[') {
            uint8_t cls[32];
            memset(cls, 0, sizeof(cls));
            ++p;
            bool negate = false;
            if (*p == '^') {
                negate = true;
                ++p;
            }
            bool first = true;
            bool closed = false;
            while (*p != '\0') {
                if (*p == ']' && !first) {
                    ++p;
                    closed = true;
                    break;
                }
                first = false;
                uint8_t lo = 0;
                if (*p == '\\') {
                    ++p;
                    const char e = *p;
                    if (e == '\0') {
                        return XG_BAD_PARAM;
                    }
                    ++p;
                    if (isPredefinedClass(e)) {
                        addPredefinedClass(e, cls);
                        continue;  /* 预定义类整体加入，不可作范围端点 */
                    }
                    lo = escapeLiteral(e);
                } else {
                    lo = static_cast<uint8_t>(*p);
                    ++p;
                }
                if (*p == '-' && p[1] != '\0' && p[1] != ']') {
                    ++p;
                    uint8_t hi = 0;
                    if (*p == '\\') {
                        ++p;
                        const char e = *p;
                        if (e == '\0') {
                            return XG_BAD_PARAM;
                        }
                        ++p;
                        if (isPredefinedClass(e)) {
                            return XG_BAD_PARAM;  /* 范围端点不能是字符类 */
                        }
                        hi = escapeLiteral(e);
                    } else {
                        hi = static_cast<uint8_t>(*p);
                        ++p;
                    }
                    if (hi < lo) {
                        return XG_BAD_PARAM;  /* 非法范围 */
                    }
                    for (int32_t v = static_cast<int32_t>(lo);
                         v <= static_cast<int32_t>(hi); ++v) {
                        bitSet(cls, static_cast<uint8_t>(v));
                    }
                } else {
                    bitSet(cls, lo);
                }
            }
            if (!closed) {
                return XG_BAD_PARAM;  /* 未闭合的字符类 */
            }
            if (negate) {
                for (int32_t i = 0; i < 32; ++i) {
                    cls[i] = static_cast<uint8_t>(~cls[i]);
                }
            }
            const int32_t node = newNode(ast, NodeType::Class);
            if (node < 0) {
                return XG_OVERFLOW;
            }
            memcpy(ast->nodes[node].cls, cls, sizeof(cls));
            seqAppend(ast, &frames[depth], node);
            continue;
        }
        if (c == '\\') {
            ++p;
            const char e = *p;
            if (e == '\0') {
                return XG_BAD_PARAM;  /* 悬空的转义 */
            }
            ++p;
            if (e == 'b' || e == 'B') {
                return XG_BAD_PARAM;  /* 词边界断言不支持（不静默降级） */
            }
            if (isPredefinedClass(e)) {
                uint8_t cls[32];
                memset(cls, 0, sizeof(cls));
                addPredefinedClass(e, cls);
                const int32_t node = newNode(ast, NodeType::Class);
                if (node < 0) {
                    return XG_OVERFLOW;
                }
                memcpy(ast->nodes[node].cls, cls, sizeof(cls));
                seqAppend(ast, &frames[depth], node);
                continue;
            }
            const int32_t node = newNode(ast, NodeType::Char);
            if (node < 0) {
                return XG_OVERFLOW;
            }
            ast->nodes[node].ch = escapeLiteral(e);
            seqAppend(ast, &frames[depth], node);
            continue;
        }
        if (c == '{' || c == '}') {
            return XG_BAD_PARAM;  /* 不支持 {n,m} 计数重复（不静默降级） */
        }
        const int32_t node = newNode(ast, NodeType::Char);
        if (node < 0) {
            return XG_OVERFLOW;
        }
        ast->nodes[node].ch = static_cast<uint8_t>(c);
        seqAppend(ast, &frames[depth], node);
        ++p;
    }
    if (depth != 0) {
        return XG_BAD_PARAM;  /* 未闭合的左括号 */
    }
    Frame& frame = frames[0];
    int32_t root = -1;
    if (frame.altHead >= 0) {
        if (closeBranch(ast, &frame) < 0) {
            return XG_OVERFLOW;
        }
        root = buildAlt(ast, frame.altHead);
    } else {
        root = buildCat(ast, frame.seqHead);
    }
    if (root < 0) {
        return XG_OVERFLOW;
    }
    *outRoot = root;
    return XG_OK;
}

/* ── 编译（AST ⇒ Thompson NFA） ───────────────────────────────────────── */

/// 编译任务（显式栈）。
struct Task {
    int32_t node;  ///< 节点下标
    int32_t phase; ///< 0 = 首次访问；1 = 子节点就绪
};

/// 发射一条指令（失败返回 -1）。
int32_t emitInst(Builder* c, RegexOp op) {
    if (c->prog->count >= kRegexMaxStates) {
        return -1;
    }
    const int32_t pc = c->prog->count++;
    RegexInst& inst = c->prog->inst[pc];
    memset(&inst, 0, sizeof(inst));
    inst.op = op;
    inst.out = -1;
    inst.out2 = -1;
    return pc;
}

/// 编译 AST（显式任务栈）。
XgStatus compileAst(Builder* c, const Ast* ast, int32_t root) {
    Task tasks[kMaxTasks];
    int32_t sp = 0;
    tasks[sp].node = root;
    tasks[sp].phase = 0;
    ++sp;
    while (sp > 0) {
        --sp;
        const Task task = tasks[sp];
        if (task.node < 0 || task.node >= ast->count) {
            return XG_BAD_PARAM;  /* 防御：节点下标越界（不应发生） */
        }
        const Node& node = ast->nodes[task.node];
        if (task.phase == 0) {
            switch (node.type) {
                case NodeType::Char: {
                    const int32_t pc = emitInst(c, RegexOp::Char);
                    if (pc < 0) {
                        return XG_OVERFLOW;
                    }
                    c->prog->inst[pc].ch = node.ch;
                    c->prog->inst[pc].out = pc + 1;
                    c->cstart[task.node] = pc;
                    c->cpatch[task.node] = patchNew(c, pc, 0);
                    break;
                }
                case NodeType::Any: {
                    const int32_t pc = emitInst(c, RegexOp::Any);
                    if (pc < 0) {
                        return XG_OVERFLOW;
                    }
                    c->prog->inst[pc].out = pc + 1;
                    c->cstart[task.node] = pc;
                    c->cpatch[task.node] = patchNew(c, pc, 0);
                    break;
                }
                case NodeType::Class: {
                    const int32_t pc = emitInst(c, RegexOp::Class);
                    if (pc < 0) {
                        return XG_OVERFLOW;
                    }
                    memcpy(c->prog->inst[pc].cls, node.cls, sizeof(node.cls));
                    c->prog->inst[pc].out = pc + 1;
                    c->cstart[task.node] = pc;
                    c->cpatch[task.node] = patchNew(c, pc, 0);
                    break;
                }
                case NodeType::Bol:
                case NodeType::Eol: {
                    const RegexOp op = (node.type == NodeType::Bol) ? RegexOp::Bol : RegexOp::Eol;
                    const int32_t pc = emitInst(c, op);
                    if (pc < 0) {
                        return XG_OVERFLOW;
                    }
                    c->prog->inst[pc].out = pc + 1;
                    c->cstart[task.node] = pc;
                    c->cpatch[task.node] = patchNew(c, pc, 0);
                    break;
                }
                case NodeType::Empty: {
                    const int32_t pc = emitInst(c, RegexOp::Jmp);
                    if (pc < 0) {
                        return XG_OVERFLOW;
                    }
                    c->prog->inst[pc].out = pc + 1;
                    c->cstart[task.node] = pc;
                    c->cpatch[task.node] = patchNew(c, pc, 0);
                    break;
                }
                case NodeType::Cat:
                case NodeType::Alt: {
                    /* 两个子节点都要编译（串联/分支各有两个孩子） */
                    if (sp + 3 >= kMaxTasks) {
                        return XG_OVERFLOW;
                    }
                    tasks[sp].node = task.node;
                    tasks[sp].phase = 1;
                    ++sp;
                    tasks[sp].node = node.b;
                    tasks[sp].phase = 0;
                    ++sp;
                    tasks[sp].node = node.a;
                    tasks[sp].phase = 0;
                    ++sp;
                    break;
                }
                case NodeType::Star:
                case NodeType::Plus:
                case NodeType::Quest: {
                    /* 量词只有一个孩子（**b 未使用** ⇒ 不可压入任务栈） */
                    if (sp + 2 >= kMaxTasks) {
                        return XG_OVERFLOW;
                    }
                    tasks[sp].node = task.node;
                    tasks[sp].phase = 1;
                    ++sp;
                    tasks[sp].node = node.a;
                    tasks[sp].phase = 0;
                    ++sp;
                    break;
                }
            }
            continue;
        }
        switch (node.type) {
            case NodeType::Cat: {
                patchResolve(c, c->cpatch[node.a], c->cstart[node.b]);
                c->cstart[task.node] = c->cstart[node.a];
                c->cpatch[task.node] = c->cpatch[node.b];
                break;
            }
            case NodeType::Alt: {
                const int32_t pc = emitInst(c, RegexOp::Split);
                if (pc < 0) {
                    return XG_OVERFLOW;
                }
                c->prog->inst[pc].out = c->cstart[node.a];
                c->prog->inst[pc].out2 = c->cstart[node.b];
                c->cstart[task.node] = pc;
                c->cpatch[task.node] = patchConcat(c, c->cpatch[node.a], c->cpatch[node.b]);
                break;
            }
            case NodeType::Star: {
                const int32_t pc = emitInst(c, RegexOp::Split);
                if (pc < 0) {
                    return XG_OVERFLOW;
                }
                c->prog->inst[pc].out = c->cstart[node.a];
                patchResolve(c, c->cpatch[node.a], pc);
                c->cstart[task.node] = pc;
                c->cpatch[task.node] = patchNew(c, pc, 1);
                break;
            }
            case NodeType::Plus: {
                const int32_t pc = emitInst(c, RegexOp::Split);
                if (pc < 0) {
                    return XG_OVERFLOW;
                }
                c->prog->inst[pc].out = c->cstart[node.a];
                patchResolve(c, c->cpatch[node.a], pc);
                c->cstart[task.node] = c->cstart[node.a];
                c->cpatch[task.node] = patchNew(c, pc, 1);
                break;
            }
            case NodeType::Quest: {
                const int32_t pc = emitInst(c, RegexOp::Split);
                if (pc < 0) {
                    return XG_OVERFLOW;
                }
                c->prog->inst[pc].out = c->cstart[node.a];
                c->cstart[task.node] = pc;
                c->cpatch[task.node] =
                    patchConcat(c, c->cpatch[node.a], patchNew(c, pc, 1));
                break;
            }
            default:
                break;
        }
    }
    return XG_OK;
}

}  // namespace

/* ── 公开入口 ─────────────────────────────────────────────────────────── */

XgStatus regexCompile(const char* pattern, bool foldCase, RegexProgram* out) {
    if (pattern == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (strlen(pattern) + 1 > static_cast<size_t>(kRegexMaxPattern)) {
        return XG_OVERFLOW;
    }
    memset(out, 0, sizeof(*out));
    out->count = 0;
    out->start = -1;

    Ast ast;
    int32_t root = -1;
    XgStatus st = parsePattern(pattern, &ast, &root);
    if (st != XG_OK) {
        return st;
    }
    if (root < 0 || ast.count <= 0) {
        return XG_BAD_PARAM;
    }
    out->foldCase = foldCase;

    Builder builder;
    memset(&builder, 0, sizeof(builder));
    builder.prog = out;
    for (int32_t i = 0; i < kMaxNodes; ++i) {
        builder.cstart[i] = -1;
        builder.cpatch[i] = -1;
    }
    st = compileAst(&builder, &ast, root);
    if (st != XG_OK) {
        return st;
    }
    const int32_t matchPc = emitInst(&builder, RegexOp::Match);
    if (matchPc < 0) {
        return XG_OVERFLOW;
    }
    patchResolve(&builder, builder.cpatch[root], matchPc);
    out->start = builder.cstart[root];
    if (out->start < 0) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

namespace {

/// 模拟线程（携带起点与分支优先路径）。
struct SimThread {
    int32_t  pc;      ///< 指令下标
    uint32_t start;  ///< 匹配的起点
    uint64_t path;   ///< 分支优先路径（**值越小 ⇒ 优先级越高**）
    uint8_t  depth;  ///< 路径已用位数
};

/// 展开栈条目。
struct SimStackEntry {
    int32_t  pc;     ///< 待展开的指令下标
    uint64_t path;  ///< 分支优先路径
    uint8_t depth;  ///< 路径已用位数
};

/**
 * @brief 把一条 epsilon 链展开成线程（显式栈；**无递归**）。
 * @param[in]  prog     已编译程序。
 * @param[out] list     线程数组。
 * @param[inout] listCount 线程数（追加式）。
 * @param[in]  pc       起始指令下标。
 * @param[in]  pos      当前文本位置（锚点判定用）。
 * @param[in]  textLen  文本长度。
 * @param[in]  start    匹配起点。
 * @param[in]  path     分支优先路径。
 * @param[in]  depth    路径已用位数。
 * @param[inout] stack  展开栈。
 */
void expandThread(const RegexProgram* prog, SimThread* list, int32_t* listCount, int32_t pc,
                  size_t pos, size_t textLen, uint32_t start, uint64_t path, uint8_t depth,
                  SimStackEntry* stack) {
    int32_t sp = 0;
    stack[sp].pc = pc;
    stack[sp].path = path;
    stack[sp].depth = depth;
    ++sp;
    while (sp > 0) {
        --sp;
        const int32_t p = stack[sp].pc;
        const uint64_t curPath = stack[sp].path;
        const uint8_t curDepth = stack[sp].depth;
        if (p < 0 || p >= prog->count) {
            continue;
        }
        const RegexInst& inst = prog->inst[p];
        if (inst.op == RegexOp::Jmp) {
            if (sp < kMaxThreadStack) {
                stack[sp].pc = inst.out;
                stack[sp].path = curPath;
                stack[sp].depth = curDepth;
                ++sp;
            }
        } else if (inst.op == RegexOp::Split) {
            /* out1 是**优先分支**（路径不变）；out2 次之（路径置位 ⇒ 优先级更低）。
             * 先压 out2 ⇒ 后弹出 ⇒ out1 先展开 ⇒ 列表里 out1 在前。 */
            const uint64_t lowPath =
                (curDepth < 64u) ? (curPath | (1ULL << (63u - static_cast<uint32_t>(curDepth))))
                                  : curPath;
            const uint8_t lowDepth =
                (curDepth < 63u) ? static_cast<uint8_t>(curDepth + 1u) : curDepth;
            if (sp + 1 < kMaxThreadStack) {
                stack[sp].pc = inst.out2;
                stack[sp].path = lowPath;
                stack[sp].depth = lowDepth;
                ++sp;
                stack[sp].pc = inst.out;
                stack[sp].path = curPath;
                stack[sp].depth = curDepth;
                ++sp;
            }
        } else if (inst.op == RegexOp::Bol) {
            if (pos == 0 && sp < kMaxThreadStack) {
                stack[sp].pc = inst.out;
                stack[sp].path = curPath;
                stack[sp].depth = curDepth;
                ++sp;
            }
        } else if (inst.op == RegexOp::Eol) {
            if (pos == textLen && sp < kMaxThreadStack) {
                stack[sp].pc = inst.out;
                stack[sp].path = curPath;
                stack[sp].depth = curDepth;
                ++sp;
            }
        } else if (*listCount < kRegexMaxStates) {
            list[*listCount].pc = p;
            list[*listCount].start = start;
            list[*listCount].path = curPath;
            list[*listCount].depth = curDepth;
            ++(*listCount);
        }
    }
}

}  // namespace

bool regexSearch(const RegexProgram* prog, const char* text, size_t textLen, size_t from,
                 size_t* outStart, size_t* outEnd) {
    if (prog == nullptr || text == nullptr || outStart == nullptr || outEnd == nullptr) {
        return false;
    }
    if (prog->count <= 0 || prog->start < 0) {
        return false;
    }
    if (from > textLen) {
        return false;
    }

    SimThread list[kRegexMaxStates];
    SimThread next[kRegexMaxStates];
    SimStackEntry stack[kMaxThreadStack];

    int32_t listCount = 0;
    bool found = false;
    uint32_t bestStart = 0;
    size_t bestEnd = 0;
    uint64_t bestPath = 0;

    size_t pos = 0;
    while (pos <= textLen) {
        if (!found && pos >= from) {
            /* 注入新的起点线程（路径为 0 ⇒ 与其它起点同优先级，靠起点裁决） */
            expandThread(prog, list, &listCount, prog->start, pos, textLen,
                         static_cast<uint32_t>(pos), 0u, 0u, stack);
        }
        if (listCount == 0) {
            break;
        }

        int32_t nextCount = 0;
        for (int32_t i = 0; i < listCount; ++i) {
            const int32_t pc = list[i].pc;
            const uint32_t threadStart = list[i].start;
            const uint64_t threadPath = list[i].path;
            const uint8_t threadDepth = list[i].depth;
            const RegexInst& inst = prog->inst[pc];
            bool consumed = false;
            if (inst.op == RegexOp::Char) {
                if (pos < textLen
                    && charEqual(inst.ch, static_cast<uint8_t>(text[pos]), prog->foldCase)) {
                    consumed = true;
                }
            } else if (inst.op == RegexOp::Any) {
                consumed = (pos < textLen) && (text[pos] != '\n');
            } else if (inst.op == RegexOp::Class) {
                consumed = (pos < textLen)
                           && bitGet(inst.cls, static_cast<uint8_t>(text[pos]));
            } else if (inst.op == RegexOp::Bol) {
                consumed = (pos == 0);
            } else if (inst.op == RegexOp::Eol) {
                consumed = (pos == textLen);
            } else if (inst.op == RegexOp::Match) {
                /* 裁决：起点更小者优；同起点时**路径更小（优先级更高）者优**，
                 * 同路径者**后到者优**（贪婪量词靠这条取到最长匹配）。 */
                if (!found || threadStart < bestStart
                    || (threadStart == bestStart && threadPath <= bestPath)) {
                    found = true;
                    bestStart = threadStart;
                    bestEnd = pos;
                    bestPath = threadPath;
                }
                continue;
            }
            if (!consumed) {
                continue;
            }
            /* 消耗一个字符：把后继线程放进下一轮（位置 +1） */
            expandThread(prog, next, &nextCount, inst.out, pos + 1, textLen, threadStart,
                         threadPath, threadDepth, stack);
        }
        for (int32_t i = 0; i < nextCount; ++i) {
            list[i] = next[i];
        }
        listCount = nextCount;
        ++pos;
    }
    if (!found) {
        return false;
    }
    *outStart = static_cast<size_t>(bestStart);
    *outEnd = bestEnd;
    return true;
}

}  // namespace xgcomp
