/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Scope.cpp
 *  模块:   core（L0 底座） / scope（作用域代号与作用域内对象登记）
 *  职责:   作用域栈、代号发放、作用域内对象登记表的实现
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件实现的是公共面**：三个导出（`XgScope_Push` / `XgScope_Pop` /
 *      `XgScope_Register`）的**签名与 `include/XGUI/Core/Scope.h` 逐字一致**
 *      （公共头的 `extern "C"` ⇒ 符号名与公共头对齐，链接期不会对不上）⇒ 本文件里
 *      **不得**再出现同名的层内副本（重复符号 ⇒ 链接期硬错误）。层内私有的四个面
 *      （`XgI_Scope_Current` / `Depth` / `RegisteredCount` / `Reset`）仍留在 Core 私有面。
 *
 *      **登记表随作用域栈一起进出**：每压入一层作用域就开一段登记区，退出时按**逆序**
 *      回调销毁函数、随后回收该段 ⇒ 内层作用域的登记项在内层退出时被清空，外层登记项
 *      原封不动 ⇒ "嵌套作用域只失效内层创建的"这条判据由数据结构本身保证，不靠调用
 *      顺序。**逆序销毁的必要性**：子对象总是**后**创建的 ⇒ 逆序 ⇒ 先销毁子、再销毁父
 *      ⇒ 父的子树拆除不会碰到已被释放的子（否则是释放后使用）；各层的销毁回调必须
 *      **容忍**"对象已经不在了"（已被宿主提前销毁 ⇒ 什么都不做），本引擎因此不检查回调
 *      的成败。
 *
 *      **失败契约**：压入超深 ⇒ `XG_OVERFLOW` 且**栈不变**、**不写出参**（出参保持调用方
 *      原值）；弹出时无作用域 ⇒ `XG_BAD_PARAM`；登记区已满 ⇒ `XG_OVERFLOW`（**未登记**
 *      ⇒ 调用方必须销毁刚建的对象并把错误上抛，不得留下"没被登记的对象"）；**销毁回调
 *      里重入压入/弹出 ⇒ `XG_BUSY`**（作用域栈不被回调破坏）。
 *------------------------------------------------------------------------------
 *  依赖:   core/internal/scope、core/scope（公共面）
 *  导出:   XgScope_Push/Pop/Register（公共面）、XgI_Scope_Current/Depth/
 *          RegisteredCount/Reset（Core 私有面）
 *  不变量: 见 Scope.h 的不变量行
 *  线程:   作用域栈与登记表线程私有；代号计数器原子（跨线程唯一）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 8-A：跨层作用域代号引擎）
 *      2026-10-24  rev2  公共面接线：三个导出改用公共名，签名与公共头逐字一致
 *      2026-10-24  rev3  订正 `extern "C"` 包装的论证措辞（独立验收 W-V-H 的 F1）：
 *                    **承重墙是公共头那份声明**（linkage 传染），本块包装是防御性冗余
 *============================================================================*/
#include "Core/Internal/Scope.h"

#include <atomic>
#include <vector>

namespace {

/// 一条登记项：对象句柄 + 销毁回调 + 回调上下文。
struct ScopeEntry {
    XgHandle        handle;  ///< 对象句柄（销毁时原样回传）
    XgScopeDestroyFn destroy;///< 销毁回调（不得为空）
    void*           user;    ///< 回调上下文
};

/// 一层作用域的登记区（登记表中的一段）。
struct ScopeFrame {
    uint64_t epoch;      ///< 本层的作用域代号
    uint32_t entryBegin; ///< 登记区在登记表中的起始下标
};

/// 线程私有的作用域栈与登记表。
struct ThreadScope {
    std::vector<ScopeFrame> frames;  ///< 作用域栈（最内层在末尾）
    std::vector<ScopeEntry> entries; ///< 登记区（各层的登记区首尾相接）
    bool popping = false;            ///< 正在执行销毁回调（⇒ 禁止重入 Push/Pop）
};

/// 取当前线程的作用域栈与登记表（**线程私有**：作用域不跨线程）。
ThreadScope& threadScope() {
    static thread_local ThreadScope scope;
    return scope;
}

/// 进程全局的代号计数器（原子；0 保留为"无作用域"）。
std::atomic<uint64_t>& epochCounter() {
    static std::atomic<uint64_t> counter{0};
    return counter;
}

/// 发放一个作用域代号（进程内唯一；跳过 0）。
///
/// ⚠ 计数器是 64 位单调递增 ⇒ 撞号需要 2^64 次作用域（实务不可达）；唯一的边界是
///   回绕到 0 ⇒ 此时跳过 0 再取一个（理论上会与历史代号撞号，此处按"不可达"记录）。
XgScopeEpoch mintEpoch() {
    for (;;) {
        const uint64_t raw = epochCounter().fetch_add(1u, std::memory_order_relaxed);
        const uint64_t epoch = raw + 1u;
        if (epoch != XG_SCOPE_NO_EPOCH) {
            return epoch;
        }
    }
}

}  // namespace

// ⚠ 整个块用 `extern "C"`：这三个导出是**公共 ABI 面**。
//   ⚠ **承重墙是公共头那份 `extern "C"` 声明**：C++ 里先前的 `extern "C"` 声明会把
//   linkage 传染给后续定义 ⇒ 本块即使不包，符号也仍是未修饰的 C 符号（独立验收
//   W-V-H 实测：只去掉本块包装 ⇒ 编译通过、符号未修饰、全套件绿）⇒ 本块的包装是
//   **防御性冗余**，防的是"本文件被单独编译且头被换掉/漏 include"的情形。
//   **不要**因为"实测不承重"就删它 —— 删了就真成装饰，且降低防御。
//   真正被破坏公共面的两种情形：两处同时去掉 ⇒ 符号变修饰名；只去掉公共头的 ⇒ 编译期硬错。
extern "C" {

XgStatus XgScope_Push(XgScopeEpoch* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ThreadScope& scope = threadScope();
    if (scope.popping) {
        /* 销毁回调里重入 ⇒ 拒绝（否则作用域栈会被回调里的 Push/Pop 破坏） */
        return XG_BUSY;
    }
    if (scope.frames.size() >= XG_SCOPE_MAX_DEPTH) {
        return XG_OVERFLOW;  /* 限额前置：栈不变（不压入、不改当前代号） */
    }
    ScopeFrame frame;
    frame.epoch = mintEpoch();
    frame.entryBegin = static_cast<uint32_t>(scope.entries.size());
    scope.frames.push_back(frame);
    *out = frame.epoch;
    return XG_OK;
}

XgStatus XgScope_Pop(void) {
    ThreadScope& scope = threadScope();
    if (scope.popping) {
        /* 销毁回调里重入 ⇒ 拒绝（否则会弹出错误的帧） */
        return XG_BUSY;
    }
    if (scope.frames.empty()) {
        return XG_BAD_PARAM;  /* 没有可弹的作用域（调用方误用） */
    }
    const ScopeFrame frame = scope.frames.back();
    scope.frames.pop_back();

    /* 逆序销毁本层登记的对象（后创建的先销毁 ⇒ 子先于父）。 */
    const size_t end = scope.entries.size();
    scope.popping = true;
    for (size_t i = end; i > static_cast<size_t>(frame.entryBegin); --i) {
        const ScopeEntry& entry = scope.entries[i - 1u];
        if (entry.destroy != nullptr) {
            entry.destroy(entry.handle, entry.user);
        }
    }
    scope.popping = false;
    /* 回收本层登记区（外层登记项原封不动）。 */
    scope.entries.resize(static_cast<size_t>(frame.entryBegin));
    return XG_OK;
}

XgScopeEpoch XgI_Scope_Current(void) {
    ThreadScope& scope = threadScope();
    if (scope.frames.empty()) {
        return XG_SCOPE_NO_EPOCH;
    }
    return scope.frames.back().epoch;
}

uint32_t XgI_Scope_Depth(void) {
    ThreadScope& scope = threadScope();
    return static_cast<uint32_t>(scope.frames.size());
}

XgStatus XgScope_Register(XgHandle h, XgScopeDestroyFn destroy, void* user) {
    if (destroy == nullptr) {
        return XG_BAD_PARAM;
    }
    ThreadScope& scope = threadScope();
    if (scope.popping) {
        /* 销毁回调里新建对象 ⇒ 拒绝（那个作用域正在关闭 ⇒ 登记项会被丢弃 ⇒
         * 宁可响亮失败，也不留下"没被登记的对象"） */
        return XG_BUSY;
    }
    if (scope.frames.empty()) {
        return XG_OK;  /* 无作用域 ⇒ 不登记（对象不受作用域约束） */
    }
    if (scope.entries.size() >= XG_SCOPE_MAX_REGISTRY) {
        return XG_OVERFLOW;  /* 限额前置：未登记（调用方须销毁刚建的对象并上抛） */
    }
    ScopeEntry entry;
    entry.handle = h;
    entry.destroy = destroy;
    entry.user = user;
    scope.entries.push_back(entry);
    return XG_OK;
}

uint32_t XgI_Scope_RegisteredCount(void) {
    ThreadScope& scope = threadScope();
    if (scope.frames.empty()) {
        return 0u;
    }
    const ScopeFrame& frame = scope.frames.back();
    return static_cast<uint32_t>(scope.entries.size()) - frame.entryBegin;
}

void XgI_Scope_Reset(void) {
    ThreadScope& scope = threadScope();
    scope.entries.clear();
    scope.frames.clear();
    scope.popping = false;
}

}  // extern "C"
