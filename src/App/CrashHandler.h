/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   CrashHandler.h
 *  模块:   app（L9 应用与扩展） / crash（崩溃报告接缝面）
 *  职责:   崩溃报告机制的**层内接缝面**（类型契约 ＋ 宿主入口 ＋ 快照构造）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **崩溃现场只做异步信号安全的事**：处理器路径上**不分配、不加锁、不格式化**
 *      （`printf` / `std::string` 一律不碰）⇒ 现场信息全部来自**预注册**的静态文本
 *      ＋ **运行期登记**的上下文副本；落地靠 `write()` 写**预分配**缓冲。
 *
 *      **回调契约与内核同一条纪律**：崩溃回调由宿主注册，它**必须**同样只做异步
 *      信号安全的事（引擎不替宿主保证）；回调返回的错误码被**吞掉**并记进**预分配
 *      环形缓冲**，一个回调出错不影响其余回调；派发有**重入守卫** ⇒ 回调自己再崩
 *      也不会递归。
 *
 *      本头是**层内接缝面**，**不是**公共 ABI 面（公共面 `include/XGUI/App/` 尚未
 *      导出本能力）⇒ 需要的公共面见本批次报告 §3，由负责人在集成窗口统一落地
 *      （纯追加 ＋ 升 minor ＋ 重拍 ABI 快照 ＋ 契约钉子）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status（公共面）
 *  导出:   XgCrashEvent、XgCrashContext、XgCrashSnapshot、XgCrashCallbackFn、
 *          XgCrashCallbackError、XgCrash_Install、XgCrash_Uninstall、
 *          XgCrash_IsInstalled、XgCrash_AddCallback、XgCrash_RemoveCallback、
 *          XgCrash_SetBuildInfo、XgCrash_SetContext、XgCrash_BuildSnapshot、
 *          XgCrash_ErrorCount、XgCrash_CopyError
 *  不变量: 崩溃处理器路径**不分配、不加锁、不格式化**（只用 `write()` 与预分配缓冲）；
 *          快照里的构建信息指向**宿主预注册**的静态文本（生命周期由宿主保证）；
 *          派发**不递归**（重入守卫），回调错误只进环形缓冲、不外抛；
 *          卸载后原处理器**被还原**（不留"幽灵处理器"）
 *  线程:   安装/卸载/注册/登记由宿主在**单一控制线程**上串行调用（进程级全局态）；
 *          崩溃现场的派发可能发生在**任意线程** ⇒ 快照只读，回调体由宿主保证线程安全
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-SAFETY 崩溃报告层内接缝面）
 *============================================================================*/
#ifndef XGUI_APP_CRASHHANDLER_H
#define XGUI_APP_CRASHHANDLER_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 崩溃回调表的**固定容量**（注册数有界 ⇒ 回调表本身不增长）
#define XG_CRASH_MAX_CALLBACKS 8

/// 被吞掉的回调错误的**环形缓冲**容量（**预分配** ⇒ 崩溃现场不再分配）
#define XG_CRASH_ERROR_RING_CAPACITY 16

/// 一次崩溃事件的**原始事实**（崩溃瞬间采集到的最小现场）
typedef struct XgCrashEvent {
    int32_t  signal;        ///< POSIX 信号号（Windows 侧为异常码）
    int32_t  faultCode;     ///< 平台附加码（POSIX 的 `si_code`；无则 0）
    uint64_t faultAddress;  ///< 故障地址（POSIX 的 `si_addr`；无则 0）
    uint64_t threadId;      ///< 崩溃线程标识（平台原始值，非 `XgThreadId`）
    uint64_t timestampMs;   ///< 崩溃时刻（**毫秒**；由平台侧注入，钩子里不读业务时钟）
} XgCrashEvent;

/// 宿主在**正常运行时**登记的崩溃上下文（**不在崩溃现场采集**）
typedef struct XgCrashContext {
    uint64_t windowId;   ///< "当前窗口"标识（0 ＝ 未登记）
    uint64_t stateId;    ///< "当前状态"标识（0 ＝ 未登记）
    uint32_t threadHint; ///< 线程提示（低 32 位；0 ＝ 未登记）
    uint32_t reserved;   ///< 保留位（必须为 0）
} XgCrashContext;

/// 崩溃现场快照（**已冻结**：崩溃瞬间采集，此后不再变化）
typedef struct XgCrashSnapshot {
    XgCrashEvent  event;           ///< 崩溃事件（原始事实副本）
    XgCrashContext context;         ///< 运行期登记的上下文**副本**（不是指针）
    const char*   moduleName;      ///< 预注册的模块名（静态文本；可为 NULL）
    const char*   version;         ///< 预注册的版本（静态文本；可为 NULL）
    const char*   buildId;         ///< 预注册的构建 id（静态文本；可为 NULL）
    uint64_t      buildTimestampMs;///< 预注册的构建时刻（毫秒；宿主注入）
} XgCrashSnapshot;

/// 崩溃回调（宿主注册）
///
/// ⚠ **契约：回调体只做异步信号安全的事**（不分配、不加锁、不格式化）——它在
///   崩溃处理器内被调用，引擎不替宿主保证这一点。回调**返回错误码**表达失败，
///   引擎会**吞掉**该错误（记入环形缓冲）并继续调用其余回调。
typedef XgStatus (*XgCrashCallbackFn)(const XgCrashSnapshot* snapshot, void* user);

/// 被**吞掉**的回调错误（**预分配**环形缓冲里的一条）
typedef struct XgCrashCallbackError {
    int32_t callbackIndex;  ///< 出错回调在回调表中的下标
    int32_t status;         ///< 回调返回的错误码（`XgStatus` 的整数值）
} XgCrashCallbackError;

/**
 * @brief 安装崩溃处理器（POSIX：`SIGSEGV`/`SIGBUS`/`SIGFPE`/`SIGILL`/`SIGABRT`；
 *        Windows：`SetUnhandledExceptionFilter` ＋ 向量异常处理）。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM 参数非法（当前实现无参 ⇒ 不发生）。
 * @retval XG_IN_USE   处理器**已安装**（重复安装被拒 ⇒ 不覆盖已有安装）。
 * @retval XG_UNSUPPORTED 当前平台不支持崩溃处理器（**MILD** 级）。
 * @note 原处理器被**保存**，`XgCrash_Uninstall()` 负责还原 ⇒ 不留"幽灵处理器"。
 * @note 安装动作**不做分配**（只用静态状态）⇒ 可以在任意时刻调用。
 */
XgStatus XgCrash_Install(void);

/**
 * @brief 卸载崩溃处理器并**还原**原处理器。[INTERNAL]
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_NOT_FOUND 当前**未安装**（无可还原者）。
 * @note 正常退出路径上必须调用 ⇒ 否则进程里留着"幽灵处理器"。
 */
XgStatus XgCrash_Uninstall(void);

/**
 * @brief 查询崩溃处理器是否处于已安装状态。[INTERNAL]
 * @return true 表示已安装。
 * @note 供宿主/测试**读出**安装结果（"可卸载"必须可核对，不能只写在注释里）。
 */
bool XgCrash_IsInstalled(void);

/**
 * @brief 注册一个崩溃回调。[INTERNAL]
 * @param[in] fn   回调函数（不可空）。
 * @param[in] user 透传给 fn 的用户上下文（可为 NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fn 为空。
 * @retval XG_OVERFLOW 回调表已满（**未注册** ⇒ 调用方须自行降级）。
 * @note 回调表容量固定（`XG_CRASH_MAX_CALLBACKS`）⇒ 注册数有界。
 */
XgStatus XgCrash_AddCallback(XgCrashCallbackFn fn, void* user);

/**
 * @brief 注销一个崩溃回调。[INTERNAL]
 * @param[in] fn   回调函数（不可空）。
 * @param[in] user 与注册时**同一个**的用户上下文。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fn 为空。
 * @retval XG_NOT_FOUND 没有匹配的注册（**未改动**回调表）。
 */
XgStatus XgCrash_RemoveCallback(XgCrashCallbackFn fn, void* user);

/**
 * @brief 预注册构建信息（模块名 / 版本 / 构建 id / 构建时刻）。[INTERNAL]
 * @param[in] moduleName      模块名（静态文本；不可空）。
 * @param[in] version         版本（静态文本；不可空）。
 * @param[in] buildId         构建 id（静态文本；不可空）。
 * @param[in] buildTimestampMs 构建时刻（毫秒；宿主注入，钩子不读业务时钟）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM 任一文本指针为空。
 * @note **只存指针、不拷贝**（崩溃现场不做分配）⇒ 宿主须保证这些文本的**生命周期**
 *       覆盖整个进程期。
 */
XgStatus XgCrash_SetBuildInfo(const char* moduleName, const char* version,
                               const char* buildId, uint64_t buildTimestampMs);

/**
 * @brief 登记崩溃上下文（宿主在**正常运行时**调用）。[INTERNAL]
 * @param[in] context 上下文（不可空；按**值**拷贝，调用后可立即释放）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM context 为空。
 * @note 崩溃现场**只读**这份已登记的副本 ⇒ 现场不做任何采集动作。
 */
XgStatus XgCrash_SetContext(const XgCrashContext* context);

/**
 * @brief 由一次崩溃事件**构造**快照（**纯函数**：无副作用、不分配）。[INTERNAL]
 * @param[in]  event   崩溃事件（不可空）。
 * @param[in]  context 上下文覆盖值；**传 NULL 表示用已登记的上下文**。
 * @param[out] out     快照输出（不可空；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM event 或 out 为空。
 * @note 构建信息取自**已预注册**的值（未预注册 ⇒ 对应指针为 NULL）。
 */
XgStatus XgCrash_BuildSnapshot(const XgCrashEvent* event, const XgCrashContext* context,
                               XgCrashSnapshot* out);

/**
 * @brief 取被吞掉的回调错误**总数**。[INTERNAL]
 * @return 累计吞错次数（0 ＝ 从未出错）。
 * @note 计数是**环形缓冲**的写指针累计，**只增不减**（不因覆盖而回退）。
 */
uint32_t XgCrash_ErrorCount(void);

/**
 * @brief 复制一条被吞掉的回调错误。[INTERNAL]
 * @param[in]  index 错误序号（0 ＝ 最近一条）。
 * @param[out] out   错误输出（不可空；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_RANGE   index 超出已记录的条数。
 */
XgStatus XgCrash_CopyError(uint32_t index, XgCrashCallbackError* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_CRASHHANDLER_H */
