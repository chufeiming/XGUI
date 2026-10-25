/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestTelemetry.cpp
 *  模块:   tests（单元测试） / app（L9） / telemetry（遥测钩子）
 *  职责:   遥测钩子的判据（默认关闭、时间戳注入、有界丢弃、多 sink 隔离、注入面防护）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是遥测状态的唯一使用者** ⇒ "默认关闭"这条判据读的是**未被任何用例
 *      污染过的初始态**（本文件的首个用例先断言它，之后每例都**显式**设定自己
 *      需要的前置态 ⇒ 用例之间零污染、顺序无关）。
 *
 *      **每条判据都配"可判红"的反面**：不是"发出去没发出去"的弱断言，而是
 *      ① 计数**增量**（不是绝对值）② 越界索引回 `XG_RANGE` ③ 非法输入后**一条都
 *      没存进去**（存储条数不变）—— ⇒ 人为破坏实现（去掉校验 / 去掉隔离 /
 *      去掉计数）时，对应判据**必须报红**。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（内部头 App/Internal/Diag/Telemetry.h；白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 每例结束时遥测**回到关闭态**、本例注册的 sink **已注销**
 *  线程:   单线程
 *  变更:
 *      2026-10-25  rev1  初版（批次 9c：W-SAFETY 遥测钩子判据）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include "App/Internal/Diag/Telemetry.h"

#include "XGUI/Core/Status.h"

namespace {

/// 已注册 sink 的**本地台账**（用于逐例清理 ⇒ 不留跨用例污染）
struct RegisteredSink {
    XgTelemetrySinkFn fn;
    void*              user;
};
RegisteredSink g_registered[XG_TELEMETRY_MAX_SINKS];
uint32_t       g_registeredCount = 0;

/// 互不相同的用户上下文（用**取地址**区分 ⇒ 不用 `reinterpret_cast`）
int g_userTokens[XG_TELEMETRY_MAX_SINKS];

/// sink 侧记录
int      g_okCalls = 0;
int      g_failCalls = 0;
int      g_okCalls2 = 0;
uint64_t g_sinkTimestamp = 0u;
int64_t  g_sinkValue = 0;

XgStatus okSink(const XgTelemetryEvent* event, void* user) {
    (void)user;
    g_okCalls += 1;
    if (event != nullptr) {
        g_sinkTimestamp = event->timestampMs;
        if (event->fieldCount > 0) {
            g_sinkValue = event->fields[0].value;
        }
    }
    return XG_OK;
}

XgStatus okSink2(const XgTelemetryEvent* event, void* user) {
    (void)event;
    (void)user;
    g_okCalls2 += 1;
    return XG_OK;
}

XgStatus failingSink(const XgTelemetryEvent* event, void* user) {
    (void)event;
    (void)user;
    g_failCalls += 1;
    return XG_BAD_PARAM;      /* 用错误码表达失败（本仓禁异常） */
}

/// 注册并记账
XgStatus registerSink(XgTelemetrySinkFn fn, void* user) {
    const XgStatus st = XgI_Telemetry_AddSink(fn, user);
    if (st == XG_OK && g_registeredCount < static_cast<uint32_t>(XG_TELEMETRY_MAX_SINKS)) {
        g_registered[g_registeredCount].fn = fn;
        g_registered[g_registeredCount].user = user;
        g_registeredCount += 1u;
    }
    return st;
}

/// 注销本例注册的全部 sink
void clearSinks(void) {
    for (uint32_t i = 0; i < g_registeredCount; ++i) {
        (void)XgI_Telemetry_RemoveSink(g_registered[i].fn, g_registered[i].user);
    }
    g_registeredCount = 0u;
}

/// 复位 sink 侧计数器
void resetSinkCounters(void) {
    g_okCalls = 0;
    g_failCalls = 0;
    g_okCalls2 = 0;
    g_sinkTimestamp = 0u;
    g_sinkValue = 0;
}

/// 造一个最小合法事件
void makeEvent(XgTelemetryEvent* ev, const char* name, uint64_t ts) {
    memset(ev, 0, sizeof(*ev));
    ev->name = name;
    ev->timestampMs = ts;
    ev->fieldCount = 0;
}

/// **安全**的文本比较（两侧任一为空 ⇒ 判不等，**不 deref**）。
///
/// ⚠ 为什么需要它：被比较的文本来自**被测实现**（可能是空）⇒ 直接
///   `strcmp(nullptr, ...)` 会把**测试二进制**带崩 ⇒ 那是"真红但没有信息量"
///   ⇒ 这里**先挡哨兵再比较**。
bool textEquals(const char* actual, const char* expected) {
    if (actual == nullptr || expected == nullptr) {
        return false;
    }
    return strcmp(actual, expected) == 0;
}

}  // namespace

/* ── 默认关闭 ────────────────────────────────────────────────────────────── */

XG_TEST(Telemetry, IsDisabledByDefaultAndEmitIsRejectedAsMild) {
    clearSinks();
    resetSinkCounters();

    /* ★ 默认**关闭**（12 篇 §7：遥测默认关闭，开启须用户显式同意）。
     *   本文件是遥测的唯一使用者 ⇒ 此刻读到的就是**初始态**。 */
    CHECK(!XgI_Telemetry_IsEnabled());

    const uint32_t storedBefore = XgI_Telemetry_StoredCount();

    XgTelemetryEvent ev;
    makeEvent(&ev, "default.off", 1u);
    /* ★ 关闭时返回 **MILD**（`XG_UNSUPPORTED`）⇒ 调用方按"跳过该路径"处理，
     *   而不是误读成"上报成功"。 */
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_UNSUPPORTED);
    /* 一条都没存、也没派发 */
    CHECK_EQ(XgI_Telemetry_StoredCount(), storedBefore);
    CHECK_EQ(g_okCalls, 0);

    /* 显式开启后才算开启 */
    CHECK_EQ(XgI_Telemetry_SetEnabled(true), XG_OK);
    CHECK(XgI_Telemetry_IsEnabled());
    CHECK_EQ(XgI_Telemetry_SetEnabled(false), XG_OK);
    CHECK(!XgI_Telemetry_IsEnabled());
}

/* ── 时间戳由调用方注入，原样出现在事件里 ──────────────────────────────── */

XG_TEST(Telemetry, InjectedTimestampAppearsVerbatimInSinkAndStoredEvent) {
    clearSinks();
    resetSinkCounters();
    CHECK_EQ(XgI_Telemetry_SetEnabled(true), XG_OK);
    CHECK_EQ(registerSink(&okSink, nullptr), XG_OK);

    XgTelemetryEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.name = "window.open";
    ev.timestampMs = 1700000000123ull;
    ev.fieldCount = 1;
    ev.fields[0].key = "count";
    ev.fields[0].value = 42;

    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_OK);

    /* ★ sink 看到的**就是注入的时间戳**（钩子里**没有**读系统时钟） */
    CHECK_EQ(g_okCalls, 1);
    CHECK_EQ(g_sinkTimestamp, 1700000000123ull);
    CHECK_EQ(g_sinkValue, 42);

    /* 存进环形缓冲的也是同一个时间戳 */
    XgTelemetryStoredEvent stored;
    memset(&stored, 0, sizeof(stored));
    CHECK_EQ(XgI_Telemetry_CopyStored(0, &stored), XG_OK);
    CHECK_EQ(stored.timestampMs, 1700000000123ull);
    CHECK(textEquals(stored.name, "window.open"));
    CHECK_EQ(stored.fieldCount, 1);
    CHECK(textEquals(stored.fields[0].key, "count"));
    CHECK_EQ(stored.fields[0].value, 42);

    clearSinks();
    CHECK_EQ(XgI_Telemetry_SetEnabled(false), XG_OK);
}

/* ── 有界：满了丢弃并计数（计数可见） ──────────────────────────────────── */

XG_TEST(Telemetry, OverflowDropsOldestAndDropCountIsVisible) {
    clearSinks();
    resetSinkCounters();
    CHECK_EQ(XgI_Telemetry_SetEnabled(true), XG_OK);

    const uint32_t capacity = static_cast<uint32_t>(XG_TELEMETRY_EVENT_RING_CAPACITY);
    const uint32_t storedBefore = XgI_Telemetry_StoredCount();
    const uint32_t droppedBefore = XgI_Telemetry_DroppedCount();
    const uint32_t extra = 5u;

    const uint32_t total = storedBefore + capacity + extra;
    for (uint32_t i = 0; i < total; ++i) {
        XgTelemetryEvent ev;
        makeEvent(&ev, "flood", 1000u + i);
        CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_OK);
    }

    /* ★ 缓冲**有界**（不会动态增长到无界） */
    CHECK(XgI_Telemetry_StoredCount() <= capacity);
    CHECK_EQ(XgI_Telemetry_StoredCount(), capacity);
    /* ★ 丢弃**计数可见**（增量 ⇒ 不受其它用例的历史影响）。
     *   丢弃数 ＝ "装进去的总数 − 缓冲能装的条数"（缓冲先前已存 `storedBefore` 条）。 */
    const uint32_t expectedDrops = (storedBefore + total > capacity)
                                       ? (storedBefore + total - capacity)
                                       : 0u;
    CHECK_EQ(XgI_Telemetry_DroppedCount(), droppedBefore + expectedDrops);

    /* 最旧的一条被覆盖，最新的一条仍在（index 0 ＝ 最近一条） */
    XgTelemetryStoredEvent newest;
    memset(&newest, 0, sizeof(newest));
    CHECK_EQ(XgI_Telemetry_CopyStored(0, &newest), XG_OK);
    CHECK_EQ(newest.timestampMs, 1000u + total - 1u);

    /* 越界索引 ⇒ 可判定的错误码 ＋ **不写出参** */
    XgTelemetryStoredEvent untouched;
    memset(&untouched, 0, sizeof(untouched));
    untouched.fieldCount = -777;
    CHECK_EQ(XgI_Telemetry_CopyStored(capacity, &untouched), XG_RANGE);
    CHECK_EQ(untouched.fieldCount, -777);

    CHECK_EQ(XgI_Telemetry_SetEnabled(false), XG_OK);
}

/* ── 多 sink 隔离：一个失败不影响其余 ───────────────────────────────────── */

XG_TEST(Telemetry, OneSinkFailureDoesNotAffectOtherSinks) {
    clearSinks();
    resetSinkCounters();
    CHECK_EQ(XgI_Telemetry_SetEnabled(true), XG_OK);

    const uint32_t failuresBefore = XgI_Telemetry_SinkFailureCount();

    CHECK_EQ(registerSink(&failingSink, nullptr), XG_OK);
    CHECK_EQ(registerSink(&okSink, nullptr), XG_OK);
    CHECK_EQ(registerSink(&okSink2, nullptr), XG_OK);

    XgTelemetryEvent ev;
    makeEvent(&ev, "sink.isolation", 77u);
    const XgStatus st = XgI_Telemetry_Emit(&ev);

    /* ★ 三个 sink **都被调用了** ⇒ 一个失败**不影响**其余两个 */
    CHECK_EQ(g_failCalls, 1);
    CHECK_EQ(g_okCalls, 1);
    CHECK_EQ(g_okCalls2, 1);
    /* 返回**第一个**失败码（但其余 sink 仍被调用过） */
    CHECK_EQ(st, XG_BAD_PARAM);
    /* 失败被**吞掉**并**计数**（可见） */
    CHECK_EQ(XgI_Telemetry_SinkFailureCount(), failuresBefore + 1u);

    XgTelemetrySinkFailure failure;
    memset(&failure, 0, sizeof(failure));
    CHECK_EQ(XgI_Telemetry_CopySinkFailure(0, &failure), XG_OK);
    CHECK_EQ(failure.sinkIndex, 0);
    CHECK_EQ(failure.status, XG_BAD_PARAM);

    /* 越界索引 ⇒ 可判定的错误码 */
    XgTelemetrySinkFailure untouched;
    memset(&untouched, 0, sizeof(untouched));
    untouched.sinkIndex = -555;
    CHECK_EQ(XgI_Telemetry_CopySinkFailure(1u, &untouched), XG_RANGE);
    CHECK_EQ(untouched.sinkIndex, -555);

    clearSinks();
    CHECK_EQ(XgI_Telemetry_SetEnabled(false), XG_OK);
}

/* ── 注入面防护：键名/事件名必须是受控标识符 ────────────────────────────── */

XG_TEST(Telemetry, UnsafeKeyOrNameIsRejectedAndNothingIsStored) {
    clearSinks();
    resetSinkCounters();
    CHECK_EQ(XgI_Telemetry_SetEnabled(true), XG_OK);

    const uint32_t storedBefore = XgI_Telemetry_StoredCount();

    XgTelemetryEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.name = "ok.name";
    ev.fieldCount = 1;
    ev.fields[0].value = 1;

    /* ① 键名带**换行** ⇒ 可注入 ⇒ 拒绝 */
    ev.fields[0].key = "bad\nkey";
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_BAD_PARAM);
    /* ② 键名带**格式符** ⇒ 可注入 ⇒ 拒绝 */
    ev.fields[0].key = "bad%skey";
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_BAD_PARAM);
    /* ③ 键名带**空格** ⇒ 拒绝 */
    ev.fields[0].key = "bad key";
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_BAD_PARAM);
    /* ④ **空**键名 ⇒ 拒绝 */
    ev.fields[0].key = "";
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_BAD_PARAM);
    /* ⑤ **空指针**键名 ⇒ 拒绝 */
    ev.fields[0].key = nullptr;
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_BAD_PARAM);
    /* ⑥ 非法**事件名** ⇒ 拒绝 */
    ev.fields[0].key = "good";
    ev.name = "bad name";
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_BAD_PARAM);
    /* ⑦ 空事件名 ⇒ 拒绝 */
    ev.name = "";
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_BAD_PARAM);
    /* ⑧ 空事件指针 ⇒ 拒绝 */
    CHECK_EQ(XgI_Telemetry_Emit(nullptr), XG_BAD_PARAM);

    /* ★ 一条都没存进去（拒绝而非"半写"） */
    CHECK_EQ(XgI_Telemetry_StoredCount(), storedBefore);

    CHECK_EQ(XgI_Telemetry_SetEnabled(false), XG_OK);
}

/* ── 字段数越界：拒绝而非截断 ───────────────────────────────────────────── */

XG_TEST(Telemetry, FieldCountOverCapacityIsRejectedAndNotStored) {
    clearSinks();
    resetSinkCounters();
    CHECK_EQ(XgI_Telemetry_SetEnabled(true), XG_OK);

    const uint32_t storedBefore = XgI_Telemetry_StoredCount();

    XgTelemetryEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.name = "too.many";
    ev.fieldCount = static_cast<int32_t>(XG_TELEMETRY_MAX_FIELDS) + 1;
    ev.fields[0].key = "a";
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_OVERFLOW);

    /* 负数字段数 ⇒ 参数非法（不是"溢出"） */
    ev.fieldCount = -1;
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_BAD_PARAM);

    CHECK_EQ(XgI_Telemetry_StoredCount(), storedBefore);

    CHECK_EQ(XgI_Telemetry_SetEnabled(false), XG_OK);
}

/* ── 超长名：拒绝而非截断 ───────────────────────────────────────────────── */

XG_TEST(Telemetry, TooLongNameOrKeyIsRejectedNotTruncated) {
    clearSinks();
    resetSinkCounters();
    CHECK_EQ(XgI_Telemetry_SetEnabled(true), XG_OK);

    const uint32_t storedBefore = XgI_Telemetry_StoredCount();

    char longName[XG_TELEMETRY_NAME_BYTES + 8];
    memset(longName, 'a', sizeof(longName) - 1u);
    longName[sizeof(longName) - 1u] = '\0';

    char longKey[XG_TELEMETRY_KEY_BYTES + 8];
    memset(longKey, 'k', sizeof(longKey) - 1u);
    longKey[sizeof(longKey) - 1u] = '\0';

    XgTelemetryEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.name = longName;
    ev.fieldCount = 0;
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_RANGE);

    ev.name = "ok.name";
    ev.fieldCount = 1;
    ev.fields[0].key = longKey;
    CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_RANGE);

    /* ★ 一条都没存进去（**没有**被截断后塞进去） */
    CHECK_EQ(XgI_Telemetry_StoredCount(), storedBefore);

    CHECK_EQ(XgI_Telemetry_SetEnabled(false), XG_OK);
}

/* ── sink 表有界 ────────────────────────────────────────────────────────── */

XG_TEST(Telemetry, SinkTableIsBounded) {
    clearSinks();
    resetSinkCounters();

    for (uint32_t i = 0; i < static_cast<uint32_t>(XG_TELEMETRY_MAX_SINKS); ++i) {
        CHECK_EQ(registerSink(&okSink, &g_userTokens[i]), XG_OK);
    }
    /* 再加一个 ⇒ 溢出（**未注册**） */
    CHECK_EQ(XgI_Telemetry_AddSink(&okSink, &g_userTokens[0]), XG_OVERFLOW);
    /* 注销不存在的 ⇒ `XG_NOT_FOUND` */
    CHECK_EQ(XgI_Telemetry_RemoveSink(&failingSink, nullptr), XG_NOT_FOUND);
    /* 空指针 ⇒ `XG_BAD_PARAM` */
    CHECK_EQ(XgI_Telemetry_AddSink(nullptr, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgI_Telemetry_RemoveSink(nullptr, nullptr), XG_BAD_PARAM);

    clearSinks();
}

/* ── 存下来的事件**自带文本**（不留悬空指针） ───────────────────────────── */

XG_TEST(Telemetry, StoredEventOwnsItsTextAndSurvivesCallerBufferDeath) {
    clearSinks();
    resetSinkCounters();
    CHECK_EQ(XgI_Telemetry_SetEnabled(true), XG_OK);

    {
        char nameBuf[8] = "n1";
        char keyBuf[8] = "k1";
        XgTelemetryEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.name = nameBuf;
        ev.timestampMs = 5u;
        ev.fieldCount = 1;
        ev.fields[0].key = keyBuf;
        ev.fields[0].value = 9;
        CHECK_EQ(XgI_Telemetry_Emit(&ev), XG_OK);
    }
    /* ★ 调用方的栈缓冲已失效 ⇒ 存下来的事件**仍带着完整文本**（它**拷贝**了文本，
     *   而不是存了指针 ⇒ 不存在悬空指针）。 */
    XgTelemetryStoredEvent stored;
    memset(&stored, 0, sizeof(stored));
    CHECK_EQ(XgI_Telemetry_CopyStored(0, &stored), XG_OK);
    CHECK(textEquals(stored.name, "n1"));
    CHECK(textEquals(stored.fields[0].key, "k1"));
    CHECK_EQ(stored.fields[0].value, 9);

    CHECK_EQ(XgI_Telemetry_SetEnabled(false), XG_OK);
}

/* ── 收尾复位守卫（跨文件污染） ──────────────────────────────────────────── */

XG_TEST(Telemetry, StateIsResetAfterTests) {
    /* ★ 本例**刻意不做前置复位**：它要读的正是前面各例收尾后的残留态。 */
    CHECK(!XgI_Telemetry_IsEnabled());
    /* sink 表已清空 ⇒ 还能注册（容量有界 ⇒ 满了就会溢出） */
    CHECK_EQ(XgI_Telemetry_AddSink(&okSink, nullptr), XG_OK);
    CHECK_EQ(XgI_Telemetry_RemoveSink(&okSink, nullptr), XG_OK);
}
