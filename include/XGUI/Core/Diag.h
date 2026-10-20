/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Diag.h
 *  模块:   core（L0 底座） / diag（诊断与断言）
 *  职责:   断言宏、错误传播宏与诊断回调注册
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **断言在 Release 下保留**：GUI 内核的不变式违例（句柄表计数不符、布局图
 *      成环、渲染图与逻辑树不一致）不会自己变好，继续运行只会把故障推迟到更难
 *      定位的时机。Release 保留断言的成本是一次分支预测失败，收益是确定性失败。
 *
 *      **断言用错误码而非 abort**：内核不崩溃——崩溃无法携带上下文，而"断言失败
 *      + 错误码 + 诊断回调"可以让宿主决定是终止、记录还是恢复。这与"内核禁异常"
 *      是同一条纪律的两端。
 *
 *      **诊断回调是结构化的**：诊断走 `XgDiagRecord`（等级 + 模块段 + 错误码 +
 *      可选文本），不做 printf 风格格式化——GUI 内核的诊断要能结构化上报到宿主
 *      的遥测管道，带格式化就带上了"格式串注入"面。
 *------------------------------------------------------------------------------
 *  依赖:   core/status
 *  导出:   XgDiagLevel、XgDiagRecord、XgDiagFn、XgDiag_SetHandler、
 *          XG_CHECK、XG_PROPAGATE、XG_UNREACHABLE、XG_ASSERT_*
 *  不变量: 诊断回调只读；回调内不得再调用会触发诊断的接口（防递归）
 *  线程:   thread-safe（回调替换用原子指针；回调体本身由宿主保证线程安全）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#ifndef XGUI_CORE_DIAG_H
#define XGUI_CORE_DIAG_H

#include <stdarg.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 诊断等级 [STABLE]
typedef enum XgDiagLevel {
    XG_DIAG_TRACE  = 0,  ///< 追踪（默认不输出）
    XG_DIAG_DEBUG  = 1,  ///< 调试信息
    XG_DIAG_INFO   = 2,  ///< 一般信息
    XG_DIAG_WARN   = 3,  ///< 警告（可恢复的异常状态）
    XG_DIAG_ERROR  = 4,  ///< 错误（操作失败，已回滚）
    XG_DIAG_FATAL  = 5   ///< 致命（内核状态不可信）
} XgDiagLevel;

/// 结构化诊断记录 [STABLE]
typedef struct XgDiagRecord {
    XgDiagLevel level;      ///< 等级
    int32_t     segment;     ///< 所属模块段（XG_SEG_*）
    XgStatus    status;     ///< 关联错误码（XG_OK 表示无关联错误）
    const char* message;     ///< 静态文本（**调用方保证生命周期**，不得为栈上临时缓冲）
    const char* file;        ///< 源文件路径（静态）
    int32_t     line;        ///< 源文件行号
    uint32_t    threadId;    ///< 发出线程标识（低 32 位）
} XgDiagRecord;

/// 诊断回调类型（宿主注册）[STABLE]
typedef void (*XgDiagFn)(const XgDiagRecord* record, void* user);

/**
 * @brief 注册诊断回调（替换宿主可读的诊断输出）。[STABLE]
 * @param[in] fn   诊断回调；传 NULL 恢复默认（stderr 文本输出）。
 * @param[in] user 透传给 fn 的用户上下文。
 * @return XgStatus 成功返回 XG_OK。
 * @note 进程级全局；可在任意时刻替换（原子指针交换）。
 * @warning 回调体内**不得**调用会触发诊断的 XGUI 接口（会递归）；确需记录时应
 *          自行做重入保护。
 * @see XgDiagFn
 */
XgStatus XgDiag_SetHandler(XgDiagFn fn, void* user);

/**
 * @brief 设置诊断最低输出等级。[STABLE]
 * @param[in] level 低于该等级的诊断不输出（默认 XG_DIAG_WARN）。
 * @return XgStatus 成功返回 XG_OK。
 * @note 只影响默认输出路径；注册了宿主回调时，是否过滤由宿主自行决定。
 */
XgStatus XgDiag_SetLevel(XgDiagLevel level);

/**
 * @brief 发出���条诊断记录。[INTERNAL]
 * @param[in] level   等级。
 * @param[in] status  关联错误码。
 * @param[in] message 静态文本。
 * @param[in] file    源文件路径。
 * @param[in] line    源文件行号。
 * @return 无。
 * @note 供内部宏使用；对外请用 XG_CHECK / XG_PROPAGATE 等宏。
 */
void XgDiag_Emit(XgDiagLevel level, XgStatus status, const char* message,
                 const char* file, int32_t line);

/**
 * @brief 断言失败处理（记录诊断并返回错误码）。[INTERNAL]
 * @param[in] cond    失败时的诊断文本。
 * @param[in] status  返回的错误码。
 * @param[in] file    源文件路径。
 * @param[in] line    源文件行号。
 * @return 恒返回 status（供宏展开使用）。
 * @note 供内部宏使用。
 */
XgStatus XgDiag_Fail(const char* cond, XgStatus status, const char* file, int32_t line);

#ifdef __cplusplus
} /* extern "C" */
#endif

/* ───────────────────────────────────────────────────────────────────────────
 * 断言与传播宏
 * 说明：全部为宏而非函数，以便在 Release 下被完全消除（零开销），
 *       且能携带 __FILE__/__LINE__ 位置。
 * ──────────────────────────────────────────────────────────────────────── */

/// 传播错误码：非 OK 即返回（用于函数尾部的早退）
/// 用法：`XG_PROPAGATE(st);` 等价于 `if (st != XG_OK) { return st; }`
#define XG_PROPAGATE(st)                 \
    do {                                 \
        XgStatus xgSt__ = (st);          \
        if (xgSt__ != XG_OK) {           \
            return xgSt__;               \
        }                                \
    } while (0)

/// 不变式断言：条件不成立时记录诊断并返回 status
/// 用法：`XG_CHECK(n > 0, XG_BAD_PARAM);`
#define XG_CHECK(cond, status)                                   \
    do {                                                         \
        if (!(cond)) {                                           \
            return XgDiag_Fail(#cond, (status), __FILE__, __LINE__); \
        }                                                        \
    } while (0)

/// 不变式断言（无返回值版本，用于 void 函数）
/// 用法：`XG_ASSERT_VOID(n > 0);`
#define XG_ASSERT_VOID(cond)                                     \
    do {                                                         \
        if (!(cond)) {                                           \
            (void)XgDiag_Fail(#cond, XG_BAD_PARAM, __FILE__, __LINE__); \
            return;                                             \
        }                                                        \
    } while (0)

/// 不可达分支：命中即记诊断（用于 switch 全覆盖后的 default）
/// 用法：`default: XG_UNREACHABLE();`
#define XG_UNREACHABLE()                                         \
    do {                                                         \
        (void)XgDiag_Fail("unreachable", XG_BAD_PARAM, __FILE__, __LINE__); \
    } while (0)

/// 静态断言（编译期）：`XG_STATIC_ASSERT(sizeof(T) == 16, "layout");`
#define XG_STATIC_ASSERT(cond, msg) typedef char xgStaticAssert_##__LINE__[(cond) ? 1 : -1]

#endif /* XGUI_CORE_DIAG_H */
