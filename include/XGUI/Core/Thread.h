/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Thread.h
 *  模块:   core（L0 底座） / thread（线程标识与亲和性）
 *  职责:   线程标识、当前线程查询与亲和性断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **亲和性是契约，不是建议**：GUI 内核的对象（控件、窗口、字体、绘制器）
 *      在绝大多数场景下**不是线程安全的**——它们内部有可变状态（布局结果、缓存、
 *      焦点链），跨线程读写就是数据竞争。Qt 这一点靠 `QThread::moveToThread` 的
 *      文档约定，违规后果是 UB；XGUI 把它做成**可判定的错误**：
 *      跨线程访问返回 XG_WRONG_THREAD。
 *
 *      **为何不把线程号塞进句柄**：句柄的 64 位预算已满（24+32+8），且"对象存在"
 *      与"当前线程可否访问"是两个正交问题——把后者塞进句柄会让"对象是活的但我在
 *      错的线程"无法表达。线程亲和由对象表单独记录。
 *
 *      **唯一线程安全的是不可变数据**：字体度量表、图像像素、字形轮廓这类只读数据
 *      可跨线程共享，故它们不记录亲和（见 Thread.h 中"immutable"标注）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status
 *  导出:   XgThreadId、XgThread_Current/SetName/Name/IsMain、
 *          XgThread_AssertAffinity
 *  不变量: 线程 id 在进程生命周期内不复用（宿主保证，或由内核单调分配）
 *  线程:   thread-safe（查询为纯读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（W1-O100）
 *============================================================================*/
#ifndef XGUI_CORE_THREAD_H
#define XGUI_CORE_THREAD_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 线程标识（64 位；进程内唯一且不复用）
typedef uint64_t XgThreadId;

/// 无效线程标识
#define XG_THREAD_INVALID ((XgThreadId)0)

/**
 * @brief 取当前线程标识。[STABLE]
 * @return 当前线程的 XgThreadId（永不为 XG_THREAD_INVALID）。
 * @note 首次调用会惰性分配 id（线程局部缓存），无锁。
 * @see XgThread_IsMain()
 */
XgThreadId XgThread_Current(void);

/**
 * @brief 取进程主线程标识。[STABLE]
 * @return 主线程的 XgThreadId。
 * @note 主线程 = 进程入口线程。主线程与 GUI 事件循环通常同线程，但不强制。
 */
XgThreadId XgThread_Main(void);

/**
 * @brief 判断给定线程是否为主线程。[STABLE]
 * @param[in] id 线程标识。
 * @return true 表示主线程。
 */
bool XgThread_IsMain(XgThreadId id);

/**
 * @brief 设置当前线程的可读名（诊断用）。[STABLE]
 * @param[in] name 线程名（UTF-8，调用方保证生命周期直到下次设置）。
 * @return XgStatus 成功返回 XG_OK。
 * @note 名字出现在诊断记录与线程转储中，是排查"哪个线程卡住了"的第一手信息。
 */
XgStatus XgThread_SetName(const char* name);

/**
 * @brief 取线程名。[STABLE]
 * @param[in]  id   线程标识。
 * @param[out] buf  名称缓冲（可空）。
 * @param[in]  cap  缓冲字节数。
 * @param[out] len  实际写入长度（不含结尾 NUL；可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM buf 为空或 cap 为 0。
 * @retval XG_NOT_FOUND 该线程未设置名称。
 * @note 未设置名时返回 XG_NOT_FOUND 而非写入空串——调用方据此区分"无名字"与
 *       "空名字"。
 */
XgStatus XgThread_Name(XgThreadId id, char* buf, int32_t cap, int32_t* len);

/**
 * @brief 断言当前线程满足给定亲和性。[STABLE]
 * @param[in] id 期望的亲和线程标识。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_WRONG_THREAD 当前线程不是 id。
 * @note 供内部对象表在解引用路径前置调用；宿主亦可在关键路径显式断言。
 */
XgStatus XgThread_AssertAffinity(XgThreadId id);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_CORE_THREAD_H */
