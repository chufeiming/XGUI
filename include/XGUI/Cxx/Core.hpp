/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Core.hpp
 *  模块:   cxx（C++ 封装层） / core（L0 底座）
 *  职责:   L0 契约的 C++ RAII 封装（namespace xgui）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **C++ 层是头文件内的纯内联封装**：不含任何实现细节，编译产物与直接调用 C
 *      API 等价。存在的唯一理由是让上层写起来更顺，而不是提供额外能力——
 *      任何 C++ 层能做而 C 层不能做的事，都是设计缺陷。
 *
 *      **ABI 冻结在 C 层，C++ 层可自由演进**：这是 XGUI 与 Qt 最大的结构性分歧。
 *      Qt 的 C++ API 就是 ABI，任何虚函数表变动都是破坏性变更，插件生态因此被
 *      长期锁死在同一 Qt 版本上。XGUI 把冻结面收窄到 C 头之后，C++ 封装层可以
 *      按"每个 minor 大改一次"的速度演进而不影响插件与宿主。
 *
 *      **不做异常、不做所有权魔法**：RAII 只覆盖两类资源——Arena（作用域）与
 *      需要"离开作用域即失效"的借用句柄。其余一律保留显式的 Status 返回，
 *      以免把可诊断的错误吞进异常。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem
 *  导出:   namespace xgui { Status, Handle, Arena, Object }
 *  不变量: 所有内联实现直接转发 C API，不缓存跨调用可变状态
 *  线程:   与所封装的 C API 同（immutable / ctx-confined）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#ifndef XGUI_CXX_CORE_HPP
#define XGUI_CXX_CORE_HPP

#include <cstddef>
#include <utility>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"

namespace xgui {

/**
 * @brief 状态码包装：提供可读的判定与错误文本。
 * @note 保持与 XgStatus 的**布局兼容**（单字段强类型包装），
 *       可用 static_cast<XgStatus> 无损取回。
 */
class Status {
public:
    constexpr Status() noexcept : code_(XG_OK) {}
    constexpr explicit Status(XgStatus code) noexcept : code_(code) {}

    /// 取底层错误码。
    [[nodiscard]] constexpr XgStatus code() const noexcept { return code_; }

    /// 是否成功（含 MILD 级降级）。
    [[nodiscard]] constexpr bool ok() const noexcept { return XG_SUCCEEDED(code_); }

    /// 是否为真正失败（严重级 SERIOUS/FATAL）。
    [[nodiscard]] constexpr bool failed() const noexcept { return !ok(); }

    /// 是否为致命错误（内核状态不可信，须回滚）。
    /// ⚠ **不是 constexpr**：严重级判定走 `XgStatus_Severity` 的查表实现
    ///   （src/Core/Status.cpp），编译期不可求值。曾经的 `constexpr` 声明
    ///   只在**本头被独立编译**时才暴露（公共头自足性门禁抓到）。
    [[nodiscard]] bool fatal() const noexcept {
        return XgStatus_Severity(code_) == XG_SEV_FATAL;
    }

    /// 错误文本（恒非 NULL；成功时返回 "OK"）。
    [[nodiscard]] const char* text() const noexcept { return XgStatus_Text(code_); }

    /// 与底层码比较。
    [[nodiscard]] constexpr bool operator==(XgStatus rhs) const noexcept { return code_ == rhs; }
    [[nodiscard]] constexpr bool operator!=(XgStatus rhs) const noexcept { return code_ != rhs; }

    /// 隐式取回底层码（便于与 C API 混用）。
    [[nodiscard]] constexpr operator XgStatus() const noexcept { return code_; }

private:
    XgStatus code_;
};

/// 成功哨兵（用于 `if (auto st = f(); st.failed())`）。
inline constexpr Status kOk{};

/**
 * @brief 句柄包装：值语义、零开销、可空。
 * @note 仅做类型标注与空值判定；不含任何生命周期管理——
 *       句柄的有效性由内核对象表判定（悬空返回 XG_STALE_HANDLE）。
 */
class Handle {
public:
    constexpr Handle() noexcept : h_(XG_HANDLE_NULL) {}
    constexpr explicit Handle(XgHandle h) noexcept : h_(h) {}

    /// 取底层句柄。
    [[nodiscard]] constexpr XgHandle value() const noexcept { return h_; }

    /// 是否为空句柄。
    /// ⚠ 直接比较而非调用 `XgHandle_IsNull`：C 函数不是 constexpr，
    ///   在 constexpr 上下文里调用它是非法的。位比较是等价的纯运算。
    [[nodiscard]] constexpr bool isNull() const noexcept { return h_ == XG_HANDLE_NULL; }

    /// 显式转 bool（刻意 explicit：避免 `if (h)` 这类含混写法）。
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return !isNull(); }

    /// 与裸句柄比较。
    [[nodiscard]] constexpr bool operator==(XgHandle rhs) const noexcept { return h_ == rhs; }
    [[nodiscard]] constexpr bool operator!=(XgHandle rhs) const noexcept { return h_ != rhs; }

    /// 隐式取回裸句柄（便于与 C API 混用）。
    [[nodiscard]] constexpr operator XgHandle() const noexcept { return h_; }

private:
    XgHandle h_;
};

/**
 * @brief 作用域分配器 RAII 封装。
 * @note 与 C API 的 Arena 语义一致：**只整体释放，不支持单块回收**。
 *       析构时整体释放；若宿主需要更长寿命，可调用 release() 放弃所有权。
 */
class Arena {
public:
    /// 构造：创建配额为 capacity 的 Arena；失败则保持无效状态。
    explicit Arena(std::size_t capacity = 0) noexcept {
        if (XgArena_Create(capacity, &arena_) != XG_OK) {
            arena_ = nullptr;
        }
    }

    /// 析构：整体释放。
    ~Arena() { XgArena_Destroy(arena_); }

    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;

    /// 移动构造。
    Arena(Arena&& other) noexcept : arena_(other.arena_) { other.arena_ = nullptr; }

    /// 移动赋值（先释放自身）。
    Arena& operator=(Arena&& other) noexcept {
        if (this != &other) {
            XgArena_Destroy(arena_);
            arena_ = other.arena_;
            other.arena_ = nullptr;
        }
        return *this;
    }

    /// 是否有效（创建成功）。
    [[nodiscard]] bool valid() const noexcept { return arena_ != nullptr; }

    /// 分配（8 字节对齐）。
    [[nodiscard]] Status alloc(std::size_t size, void** out) noexcept {
        if (arena_ == nullptr) {
            return Status(XG_OOM);
        }
        return Status(XgArena_Alloc(arena_, size, out));
    }

    /// 重置（已取指针全部失效）。
    void reset() noexcept { XgArena_Reset(arena_); }

    /// 查询用量与峰值。
    void usage(std::size_t* used, std::size_t* peak) const noexcept {
        XgArena_AskUsage(arena_, used, peak);
    }

    /// 放弃所有权（交回裸指针，由调用方自行 XgArena_Destroy）。
    [[nodiscard]] XgArena* release() noexcept {
        XgArena* tmp = arena_;
        arena_ = nullptr;
        return tmp;
    }

    /// 取底层裸指针（供需要 C API 的场景）。
    [[nodiscard]] XgArena* get() const noexcept { return arena_; }

private:
    XgArena* arena_;
};

/**
 * @brief 通用对象句柄的 C++ 别名（语义化命名，便于签名自解释）。
 * @note 与 XgObject 是同一底层类型，编译期零开销。
 */
using Object = Handle;

/// 控件句柄的 C++ 别名。
using Widget = Handle;

/// 窗口句柄的 C++ 别名。
using Window = Handle;

/// 字体句柄的 C++ 别名。
using Font = Handle;

/// 图像句柄的 C++ 别名。
using Image = Handle;

} // namespace xgui

#endif /* XGUI_CXX_CORE_HPP */
