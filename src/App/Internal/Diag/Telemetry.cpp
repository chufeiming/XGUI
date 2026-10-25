/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Telemetry.cpp
 *  模块:   app（L9 应用与扩展） / internal（遥测钩子实现）
 *  职责:   结构化事件的校验、固定容量环形存储与多 sink 派发
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本实现不做任何动态分配**：事件环形缓冲、sink 表、失败环形缓冲**全是
 *      静态存储** ⇒ 遥测路径**不会**把宿主内存池撑大（防洪水的第一道保证是
 *      "不增长"，第二道才是"满了就丢"）。
 *
 *      **键名是受控标识符**：只允许 `[A-Za-z0-9_.-]` ⇒ 事件名/键名**不可能**承载
 *      换行、空白或 `%` 格式符 ⇒ 事件流进日志时**不会**变成注入面。值是 `int64_t`
 *      ⇒ 自由文本**没有出口**。
 *
 *      **拒绝而非截断**：超长的名字/键名、非法字符、超额字段数一律**拒绝**并给出
 *      可判定的错误码 ⇒ 不会产出"看似合法却内容错误"的半写状态（12 篇 §3）。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/Diag/Telemetry.h（私有面）、core/status（公共面）
 *  导出:   XgI_Telemetry_SetEnabled、XgI_Telemetry_IsEnabled、XgI_Telemetry_AddSink、
 *          XgI_Telemetry_RemoveSink、XgI_Telemetry_Emit、
 *          XgI_Telemetry_DroppedCount、XgI_Telemetry_SinkFailureCount、
 *          XgI_Telemetry_CopySinkFailure、XgI_Telemetry_StoredCount、
 *          XgI_Telemetry_CopyStored
 *  不变量: 存储全部静态；sink 数与事件数均有固定上界；上报**不读系统时钟**
 *  线程:   进程级全局态；上报由宿主在单一控制线程上串行发起
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-SAFETY 遥测钩子实现）
 *============================================================================*/
#include "App/Internal/Diag/Telemetry.h"

#include <string.h>

namespace {

/// 一个已注册的 sink
struct TelemetrySinkSlot {
    XgTelemetrySinkFn fn;   ///< sink 函数（不可空）
    void*              user; ///< 透传上下文
};

/// sink 表（**固定容量**）
TelemetrySinkSlot g_sinks[XG_TELEMETRY_MAX_SINKS];
uint32_t          g_sinkCount = 0;

/// 事件环形缓冲（**固定容量**；文本内联 ⇒ 无悬空指针）
XgTelemetryStoredEvent g_ring[XG_TELEMETRY_EVENT_RING_CAPACITY];
uint32_t               g_ringHead = 0;   ///< 下一个写入位
uint32_t               g_ringCount = 0;  ///< 已存条数（≤ 容量）
uint64_t               g_droppedCount = 0;///< 累计丢弃数（**只增不减**）

/// sink 失败环形缓冲（**固定容量**）
XgTelemetrySinkFailure g_failureRing[XG_TELEMETRY_SINK_FAILURE_CAPACITY];
uint32_t               g_failureHead = 0;
uint32_t               g_failureCount = 0;
uint64_t               g_failureTotal = 0;

/// 遥测开关（**默认关闭**：12 篇 §7 "遥测默认关闭"）
bool g_enabled = false;

/// 名称/键名的**合法字符集**（受控标识符 ⇒ 不是自由文本 ⇒ 不是注入面）
bool isSafeToken(const char* s) {
    if (s == nullptr) {
        return false;
    }
    size_t i = 0u;
    for (; s[i] != '\0'; ++i) {
        const char c = s[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                        || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return i > 0u;   /* 空串不算合法名 */
}

/// 校验并**拷贝**一个受控文本（超长 ⇒ 拒绝，不截断）。
XgStatus copyControlledText(const char* src, size_t cap, char* dst) {
    if (src == nullptr) {
        return XG_BAD_PARAM;
    }
    const size_t len = strlen(src);
    if (len == 0u) {
        return XG_BAD_PARAM;
    }
    if (len >= cap) {
        return XG_RANGE;      /* 拒绝而非截断 */
    }
    memcpy(dst, src, len + 1u);
    return XG_OK;
}

/// 记一条被吞掉的 sink 失败
void noteSinkFailure(int32_t sinkIndex, XgStatus status) {
    g_failureRing[g_failureHead].sinkIndex = sinkIndex;
    g_failureRing[g_failureHead].status = static_cast<int32_t>(status);
    g_failureHead = (g_failureHead + 1u)
                    % static_cast<uint32_t>(XG_TELEMETRY_SINK_FAILURE_CAPACITY);
    if (g_failureCount < static_cast<uint32_t>(XG_TELEMETRY_SINK_FAILURE_CAPACITY)) {
        g_failureCount += 1u;
    }
    g_failureTotal += 1u;
}

}  // namespace

/* ── 开关 ────────────────────────────────────────────────────────────────── */

XgStatus XgI_Telemetry_SetEnabled(bool enabled) {
    g_enabled = enabled;
    return XG_OK;
}

bool XgI_Telemetry_IsEnabled(void) {
    return g_enabled;
}

/* ── sink 注册 ──────────────────────────────────────────────────────────── */

XgStatus XgI_Telemetry_AddSink(XgTelemetrySinkFn fn, void* user) {
    if (fn == nullptr) {
        return XG_BAD_PARAM;
    }
    if (g_sinkCount >= static_cast<uint32_t>(XG_TELEMETRY_MAX_SINKS)) {
        return XG_OVERFLOW;   /* 未注册 */
    }
    g_sinks[g_sinkCount].fn = fn;
    g_sinks[g_sinkCount].user = user;
    g_sinkCount += 1u;
    return XG_OK;
}

XgStatus XgI_Telemetry_RemoveSink(XgTelemetrySinkFn fn, void* user) {
    if (fn == nullptr) {
        return XG_BAD_PARAM;
    }
    for (uint32_t i = 0; i < g_sinkCount; ++i) {
        if (g_sinks[i].fn == fn && g_sinks[i].user == user) {
            for (uint32_t j = i; j + 1u < g_sinkCount; ++j) {
                g_sinks[j] = g_sinks[j + 1u];
            }
            g_sinkCount -= 1u;
            g_sinks[g_sinkCount].fn = nullptr;
            g_sinks[g_sinkCount].user = nullptr;
            return XG_OK;
        }
    }
    return XG_NOT_FOUND;      /* 未改动 sink 表 */
}

/* ── 上报 ────────────────────────────────────────────────────────────────── */

XgStatus XgI_Telemetry_Emit(const XgTelemetryEvent* event) {
    if (event == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!g_enabled) {
        return XG_UNSUPPORTED;   /* MILD ⇒ 调用方跳过该路径（默认关闭） */
    }
    if (event->fieldCount < 0) {
        return XG_BAD_PARAM;     /* 负数不是"溢出"，是参数非法 */
    }
    if (event->fieldCount > static_cast<int32_t>(XG_TELEMETRY_MAX_FIELDS)) {
        return XG_OVERFLOW;      /* 字段数越界 ⇒ 未上报 */
    }
    if (!isSafeToken(event->name)) {
        return XG_BAD_PARAM;     /* 非法事件名（含空 / 含注入字符） */
    }

    /* ── ① 写环形历史（文本**内联拷贝** ⇒ 之后无悬空指针） ─────────────────── */
    XgTelemetryStoredEvent stored;
    memset(&stored, 0, sizeof(stored));
    XgStatus st = copyControlledText(event->name, sizeof(stored.name), stored.name);
    if (st != XG_OK) {
        return st;               /* 超长 ⇒ 拒绝（不截断） */
    }
    stored.timestampMs = event->timestampMs;
    stored.fieldCount = event->fieldCount;
    for (int32_t i = 0; i < event->fieldCount; ++i) {
        if (!isSafeToken(event->fields[i].key)) {
            return XG_BAD_PARAM; /* 非法键名 ⇒ 拒绝（注入面防护） */
        }
        st = copyControlledText(event->fields[i].key, sizeof(stored.fields[i].key),
                                stored.fields[i].key);
        if (st != XG_OK) {
            return st;
        }
        stored.fields[i].value = event->fields[i].value;
    }

    g_ring[g_ringHead] = stored;
    g_ringHead = (g_ringHead + 1u) % static_cast<uint32_t>(XG_TELEMETRY_EVENT_RING_CAPACITY);
    if (g_ringCount < static_cast<uint32_t>(XG_TELEMETRY_EVENT_RING_CAPACITY)) {
        g_ringCount += 1u;
    } else {
        g_droppedCount += 1u;    /* 满了 ⇒ 覆盖最旧的一条并**计数** */
    }

    /* ── ② 派发给全部 sink（一个失败**不影响**其余） ───────────────────────── */
    XgStatus firstError = XG_OK;
    for (uint32_t i = 0; i < g_sinkCount; ++i) {
        XgTelemetrySinkFn fn = g_sinks[i].fn;
        void* user = g_sinks[i].user;
        if (fn == nullptr) {
            continue;
        }
        XgStatus sinkStatus = fn(event, user);
        if (sinkStatus != XG_OK) {
            noteSinkFailure(static_cast<int32_t>(i), sinkStatus);
            if (firstError == XG_OK) {
                firstError = sinkStatus;   /* 记第一个失败，但**继续**调用其余 */
            }
        }
    }
    return firstError;
}

/* ── 计数与读取 ──────────────────────────────────────────────────────────── */

uint32_t XgI_Telemetry_DroppedCount(void) {
    return static_cast<uint32_t>(g_droppedCount);
}

uint32_t XgI_Telemetry_SinkFailureCount(void) {
    return static_cast<uint32_t>(g_failureTotal);
}

XgStatus XgI_Telemetry_CopySinkFailure(uint32_t index, XgTelemetrySinkFailure* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index >= g_failureCount) {
        return XG_RANGE;
    }
    /* index 0 ＝ 最近一条 ⇒ 最新的那条在 `head - 1` 处（写入时先落在 `head`、
     *   再把 `head` 前移）⇒ 不能用 `head + count - 1`（那是"最旧的一条"）。 */
    const uint32_t pos = (g_failureHead
                          + static_cast<uint32_t>(XG_TELEMETRY_SINK_FAILURE_CAPACITY)
                          - 1u - index)
                         % static_cast<uint32_t>(XG_TELEMETRY_SINK_FAILURE_CAPACITY);
    *out = g_failureRing[pos];
    return XG_OK;
}

uint32_t XgI_Telemetry_StoredCount(void) {
    return g_ringCount;
}

XgStatus XgI_Telemetry_CopyStored(uint32_t index, XgTelemetryStoredEvent* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index >= g_ringCount) {
        return XG_RANGE;
    }
    /* index 0 ＝ 最近一条 ⇒ 最新的那条在 `head - 1` 处（写入时先落在 `head`、
     *   再把 `head` 前移）⇒ 不能用 `head + count - 1`（那是"最旧的一条"）。 */
    const uint32_t pos = (g_ringHead
                          + static_cast<uint32_t>(XG_TELEMETRY_EVENT_RING_CAPACITY)
                          - 1u - index)
                         % static_cast<uint32_t>(XG_TELEMETRY_EVENT_RING_CAPACITY);
    *out = g_ring[pos];
    return XG_OK;
}
