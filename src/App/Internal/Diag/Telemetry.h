/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Telemetry.h
 *  模块:   app（L9 应用与扩展） / internal（遥测钩子）
 *  职责:   结构化事件上报钩子（受控键值对 ＋ 固定容量 ＋ 有界防洪水）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **默认关闭**（12 篇 §7：遥测默认关闭，开启须用户显式同意）：未显式开启时
 *      上报路径是**空操作**，返回 **MILD**（`XG_UNSUPPORTED`）⇒ 调用方按"跳过该
 *      路径"处理，不会把"未开启"误读成"上报成功"。
 *
 *      **结构化而非格式化**：事件 = 事件名 ＋ **受控**数值字段（键是受限字符集的
 *      标识符，值是 `int64_t`）⇒ **不是**任意格式化字符串 ⇒ 不会变成日志注入面，
 *      也不会把自由文本夹带出内核。时间戳**由调用方注入**，钩子里**不读系统时钟**。
 *
 *      **有界**：事件环形缓冲与 sink 表都是**固定容量**；溢出会丢弃并**计数**
 *      （计数本身可见）；一个 sink 出错**不影响**其余 sink（用错误码表达，不用异常）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status（公共面）
 *  导出:   XgTelemetryField、XgTelemetryEvent、XgTelemetryStoredEvent、
 *          XgTelemetrySinkFn、XgTelemetrySinkFailure、XgI_Telemetry_SetEnabled、
 *          XgI_Telemetry_IsEnabled、XgI_Telemetry_AddSink、
 *          XgI_Telemetry_RemoveSink、XgI_Telemetry_Emit、
 *          XgI_Telemetry_DroppedCount、XgI_Telemetry_SinkFailureCount、
 *          XgI_Telemetry_CopySinkFailure、XgI_Telemetry_StoredCount、
 *          XgI_Telemetry_CopyStored
 *  不变量: sink 数 ≤ `XG_TELEMETRY_MAX_SINKS`；事件环形缓冲 ≤
 *          `XG_TELEMETRY_EVENT_RING_CAPACITY`；**全部存储静态**（不动态增长）；
 *          键名与事件名只允许 `[A-Za-z0-9_.-]`
 *  线程:   进程级全局态；上报调用由宿主在单一控制线程上串行发起
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-SAFETY 遥测钩子）
 *============================================================================*/
#ifndef XGUI_APP_INTERNAL_TELEMETRY_H
#define XGUI_APP_INTERNAL_TELEMETRY_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 单个事件的**最大字段数**（固定容量 ⇒ 事件大小有界）
#define XG_TELEMETRY_MAX_FIELDS 8

/// sink 表的**固定容量**
#define XG_TELEMETRY_MAX_SINKS 4

/// 事件环形缓冲的**固定容量**
#define XG_TELEMETRY_EVENT_RING_CAPACITY 64

/// 事件名/键名的**最大字节数**（含结尾 NUL ⇒ 实际可用长度少 1）
#define XG_TELEMETRY_NAME_BYTES 32
#define XG_TELEMETRY_KEY_BYTES 32

/// sink 失败记录的**环形缓冲**容量
#define XG_TELEMETRY_SINK_FAILURE_CAPACITY 8

/// 一个**受控**数值字段（键是受限标识符，值是数值）
typedef struct XgTelemetryField {
    const char* key;   ///< 受控键名（只允许 `[A-Za-z0-9_.-]`；**静态文本**）
    int64_t     value; ///< 数值字段（**不是**自由文本 ⇒ 不会成为注入面）
} XgTelemetryField;

/// 一次结构化事件（**时间戳由调用方注入**）
typedef struct XgTelemetryEvent {
    const char*      name;        ///< 事件名（受控；只允许 `[A-Za-z0-9_.-]`）
    uint64_t         timestampMs; ///< 时间戳（毫秒；**调用方注入**，钩子不读时钟）
    int32_t          fieldCount;  ///< 字段数（≤ `XG_TELEMETRY_MAX_FIELDS`）
    XgTelemetryField fields[XG_TELEMETRY_MAX_FIELDS]; ///< 字段数组
} XgTelemetryEvent;

/// 存进环形缓冲的事件（**文本内联** ⇒ 悬空指针不可能出现）
typedef struct XgTelemetryStoredEvent {
    char     name[XG_TELEMETRY_NAME_BYTES];         ///< 事件名（NUL 结尾）
    uint64_t timestampMs;                           ///< 注入的时间戳
    int32_t  fieldCount;                            ///< 字段数
    struct {
        char   key[XG_TELEMETRY_KEY_BYTES];         ///< 受控键名（NUL 结尾）
        int64_t value;                              ///< 数值字段
    } fields[XG_TELEMETRY_MAX_FIELDS];              ///< 字段数组
} XgTelemetryStoredEvent;

/// 遥测 sink（宿主注册）
///
/// ⚠ **契约**：sink 返回错误码表达失败；引擎会**吞掉**该错误（记入失败环形缓冲）
///   并**继续**调用其余 sink ⇒ 一个 sink 出错不影响其他 sink。
typedef XgStatus (*XgTelemetrySinkFn)(const XgTelemetryEvent* event, void* user);

/// 一个被**吞掉**的 sink 失败
typedef struct XgTelemetrySinkFailure {
    int32_t sinkIndex;  ///< 出错 sink 在 sink 表中的下标
    int32_t status;     ///< sink 返回的错误码（`XgStatus` 的整数值）
} XgTelemetrySinkFailure;

/**
 * @brief 开启/关闭遥测（**默认关闭**）。[INTERNAL]
 * @param[in] enabled true ＝ 开启；false ＝ 关闭。
 * @return XgStatus 成功返回 XG_OK。
 * @note 关闭时上报路径是**空操作**（不记录、不派发），并返回 **MILD**。
 */
XgStatus XgI_Telemetry_SetEnabled(bool enabled);

/**
 * @brief 查询遥测是否已开启。[INTERNAL]
 * @return true 表示已开启。
 */
bool XgI_Telemetry_IsEnabled(void);

/**
 * @brief 注册一个遥测 sink。[INTERNAL]
 * @param[in] fn   sink 函数（不可空）。
 * @param[in] user 透传给 fn 的用户上下文（可为 NULL）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fn 为空。
 * @retval XG_OVERFLOW sink 表已满（**未注册**）。
 */
XgStatus XgI_Telemetry_AddSink(XgTelemetrySinkFn fn, void* user);

/**
 * @brief 注销一个遥测 sink。[INTERNAL]
 * @param[in] fn   sink 函数（不可空）。
 * @param[in] user 与注册时**同一个**的用户上下文。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM fn 为空。
 * @retval XG_NOT_FOUND 没有匹配的注册（**未改动** sink 表）。
 */
XgStatus XgI_Telemetry_RemoveSink(XgTelemetrySinkFn fn, void* user);

/**
 * @brief 上报一次结构化事件（写环形历史 ＋ 派发给全部 sink）。[INTERNAL]
 * @param[in] event 事件（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM event/name/key 为空，或键名含**非法字符**（注入面防护）。
 * @retval XG_RANGE   事件名或键名**超长**（**拒绝而非截断**）。
 * @retval XG_OVERFLOW 字段数超出容量（**未上报**）。
 * @retval XG_UNSUPPORTED 遥测**未开启**（**MILD** 级 ⇒ 调用方跳过该路径）。
 * @note 有 sink 失败时返回**第一个**失败码，但**其余 sink 仍被调用**。
 * @note 环形缓冲满时**丢弃最旧**的一条并**计数**（`XgI_Telemetry_DroppedCount`）。
 */
XgStatus XgI_Telemetry_Emit(const XgTelemetryEvent* event);

/**
 * @brief 取因环形缓冲溢出而**丢弃**的事件数。[INTERNAL]
 * @return 累计丢弃数（0 ＝ 从未溢出）。
 * @note 计数**只增不减**（覆盖旧条目不回退）⇒ "丢弃了多少"始终可见。
 */
uint32_t XgI_Telemetry_DroppedCount(void);

/**
 * @brief 取被**吞掉**的 sink 失败总数。[INTERNAL]
 * @return 累计失败数（0 ＝ 从未失败）。
 */
uint32_t XgI_Telemetry_SinkFailureCount(void);

/**
 * @brief 复制一条被吞掉的 sink 失败。[INTERNAL]
 * @param[in]  index 失败序号（0 ＝ 最近一条）。
 * @param[out] out   失败输出（不可空；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_RANGE   index 超出已记录条数。
 */
XgStatus XgI_Telemetry_CopySinkFailure(uint32_t index, XgTelemetrySinkFailure* out);

/**
 * @brief 取当前存着的历史事件条数。[INTERNAL]
 * @return 条数（≤ `XG_TELEMETRY_EVENT_RING_CAPACITY`）。
 */
uint32_t XgI_Telemetry_StoredCount(void);

/**
 * @brief 复制一条历史事件。[INTERNAL]
 * @param[in]  index 事件序号（0 ＝ 最近一条）。
 * @param[out] out   事件输出（不可空；失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @retval XG_RANGE   index 超出已存条数。
 */
XgStatus XgI_Telemetry_CopyStored(uint32_t index, XgTelemetryStoredEvent* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_APP_INTERNAL_TELEMETRY_H */
