/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   App.hpp
 *  模块:   cxx（C++ 封装层） / app（L9 应用与扩展）
 *  职责:   应用实例与事件循环的 C++ RAII 封装（namespace xgui）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **C++ 层是纯头文件内的纯内联封装**：不含任何实现细节，编译产物与
 *      直接调用 C API 等价。存在的唯一理由是让上层写起来更顺，而不是提供
 *      额外能力——任何 C++ 层能做而 C 层不能做的事，都是设计缺陷。
 *
 *      **RAII 只覆盖两类资源**：需要"离开作用域即销毁/退出"的对象
 *      （应用实例、事件循环）。其余一律保留显式的 Status 返回，
 *      以免把可诊断的错误吞进异常。
 *
 *      **不做异常**：内核核心禁异常是全仓纪律（01 篇 §1），C++ 封装层
 *      也不例外——在封装层开异常口子，等于给上层一条绕过错误码的路径。
 *------------------------------------------------------------------------------
 *  依赖:   app/application、app/loop、core/status
 *  导出:   namespace xgui { Application, Loop }
 *  不变量: 所有内联实现直接转发 C API，不缓存跨调用可变状态
 *  线程:   与所封装的 C API 同（thread-affine）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#ifndef XGUI_CXX_APP_HPP
#define XGUI_CXX_APP_HPP

#include "XGUI/App/Application.h"
#include "XGUI/App/Loop.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Cxx/Core.hpp"

namespace xgui {

/**
 * @brief 事件循环的 RAII 封装。
 * @note 析构时若循环仍在运行，**不**自动退出——那会掐断正在处理的事件
 *       （Loop.h §XgLoop_Quit 的语义）。调用方应显式 `quit()` 后再析构。
 */
class Loop {
public:
    /// 构造：创建事件循环；失败时保持无效状态。
    Loop() noexcept {
        if (XgLoop_Create(&loop_) != XG_OK) {
            loop_ = nullptr;
        }
    }

    /// 析构：销毁事件循环。
    ~Loop() { XgLoop_Destroy(loop_); }

    Loop(const Loop&) = delete;
    Loop& operator=(const Loop&) = delete;

    /// 移动构造。
    Loop(Loop&& other) noexcept : loop_(other.loop_) { other.loop_ = nullptr; }

    /// 移动赋值（先销毁自身）。
    Loop& operator=(Loop&& other) noexcept {
        if (this != &other) {
            XgLoop_Destroy(loop_);
            loop_ = other.loop_;
            other.loop_ = nullptr;
        }
        return *this;
    }

    /// 是否有效（创建成功）。
    [[nodiscard]] bool valid() const noexcept { return loop_ != nullptr; }

    /// 运行事件循环直到收到退出请求。
    Status run() noexcept { return Status(XgLoop_Run(loop_)); }

    /// 请求退出。
    Status quit() noexcept { return Status(XgLoop_Quit(loop_)); }

    /// 是否已请求退出。
    [[nodiscard]] bool quitRequested() const noexcept { return XgLoop_QuitRequested(loop_); }

    /// 执行一轮（等待 + 派发至多一个事件）。
    Status processOnce(int32_t timeoutMs, XgLoopResult* result = nullptr) noexcept {
        return Status(XgLoop_ProcessOnce(loop_, timeoutMs, result));
    }

    /// 取底层裸指针（供需要 C API 的场景）。
    [[nodiscard]] XgLoop* get() const noexcept { return loop_; }

private:
    XgLoop* loop_;
};

/**
 * @brief 应用实例的 RAII 封装。
 * @note 析构时调用 `XgApplication_Destroy`；若仍有窗口存活会返回
 *       `XG_IN_USE`，此时实例**不**被销毁（避免半销毁状态）。
 */
class Application {
public:
    /// 构造：以默认配置创建应用实例；失败时保持无效状态。
    Application() noexcept {
        if (XgApplication_Create(nullptr, &app_) != XG_OK) {
            app_ = XG_HANDLE_NULL;
        }
    }

    /// 构造：以指定配置创建应用实例。
    explicit Application(const XgAppConfig& config) noexcept {
        if (XgApplication_Create(&config, &app_) != XG_OK) {
            app_ = XG_HANDLE_NULL;
        }
    }

    /// 析构：销毁应用实例。
    ~Application() {
        if (app_ != XG_HANDLE_NULL) {
            (void)XgApplication_Destroy(app_);
        }
    }

    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    /// 是否有效（创建成功）。
    [[nodiscard]] bool valid() const noexcept { return app_ != XG_HANDLE_NULL; }

    /// 取应用实例句柄。
    [[nodiscard]] XgApplication handle() const noexcept { return app_; }

    /// 取事件循环（**借用视图**，不转移所有权）。
    Status askLoop(XgLoop** out) const noexcept {
        return Status(XgApplication_AskLoop(app_, out));
    }

    /// 驱动一轮事件处理。
    Status processEvents() noexcept { return Status(XgApplication_ProcessEvents(app_)); }

private:
    XgApplication app_;
};

} // namespace xgui

#endif /* XGUI_CXX_APP_HPP */
