/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzEvent.cpp
 *  模块:   tests（模糊测试） / targets（事件序列靶子）
 *  职责:   事件序列的模糊靶子：种子·变异·不变量判定·合成对照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **种子格式**（`Seeds/event/ 下的 .txt`）：
 *        首行：`<事件数>`
 *        其后每行：`<类型下标> <阶段> <xQ> <yQ> <按键码> <标志>`
 *      类型下标是本文件内的一张**固定表**（不用裸枚举值 ⇒ 种子文本稳定、
 *      变异不会跑出表的范围）。
 *      **不变量（可观测）**：
 *        E1 状态码必须在公共面登记过；
 *        E2 **队列长度不得超过限额**：每投一条就查一次 `AskCount()`；
 *        E3 **队列满 ⇒ 必须被拒**：满队列上的投递要么返回
 *           `XG_INPUT_QUEUE_OVERFLOW`（未入队），要么被**合并**进已有节点
 *           （合并路径在限额检查**之前**，可合并事件在满队列上返回 `XG_OK`
 *           且队列不增长 ⇒ 用 `mergedCount` 区分"合并"与"静默丢弃"）；
 *           **既没被拒也没合并 ⇒ 事件被静默丢弃 ⇒ 报违规**；
 *        E4 合并统计里的 `rejectedCount` 增量必须**等于**本轮被拒次数
 *           （引擎把"限额拒绝"与"节点池耗尽"都计入 `rejectedCount`）；
 *        E5 合并统计里的 `queuePeak` **本轮新增部分**不得超过限额
 *           （⚠ `queuePeak` 是**进程级累计峰值**，只增不减 ⇒ 直接拿它比单用例
 *           限额 ⇒ 一次真超限会让**之后每个用例**都报红）；
 *        E6 `XgEventQueue_Take` 必须**取净**：取出的条数 = 取之前的队列长度，
 *           取完之后队列长度必须为 0；
 *        E7 合并统计里的 `postedCount` 增量必须**等于**本轮投递**尝试次数**
 *           （⚠ `postedCount` 是**尝试数**——引擎在每次 `Post` 的**入口**就
 *           递增，被拒的投递**也算一次**；`XgMergeStats::postedCount` 的注释
 *           与 `tests/Unit/Input/TestDispatcher.cpp` 的断言同口径）；
 *        E8 同步派发必须返回已知状态码（**状态机不卡死**：派发要么完成、
 *           要么明确拒绝，不许无声无息）。
 *
 *      **状态清理**：事件队列是**进程级**状态 ⇒ 每个用例**自己收尾**
 *      （取净队列 + 恢复限额）⇒ 用例之间互不污染 ⇒ 结果可复现。
 *
 *      **靶子专属变异（2026-10-23，W-Y）**：**一半的概率把"事件数行"里的
 *      一个数字 +1**。⚠ **为什么必须有**（实测踩中）：通用变异 `kDigitShift`
 *      打的是**载荷里的第一个数字** ⇒ 而每个种子的**注释里都有数字**（类型
 *      下标表）⇒ 那个变异**永远落在注释上** ⇒ **事件数行永远变不了** ⇒
 *      事件条数不变 ⇒ "投递条数 / 队列是否满 / 被拒或被合并"这些**引擎可观
 *      测量**一个都不变 ⇒ **队列限额、合并、拒绝这些深路径不可达**
 *      （实测：事件靶子 `semantic` 只有 5/96）。定向打到事件数行 ⇒ 事件条数
 *      ±1 ⇒ 深路径被真正走到。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、xgui（公共头）
 *  导出:   EventTarget()
 *  不变量: 见上（E1–E8）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *      2026-10-22  rev2  **判据补全 + 误报消除**（F-3 / F-4 / F-6）：
 *                      · 补 E3：队列已满却**既没被拒也没合并** ⇒ 报
 *                        `EVENT_FILL_NOT_REJECTED`（原先只查「被拒时不得增长」）。
 *                      · 峰值改为与**本轮开始前的峰值**比较（进程级累计峰值只增不减
 *                        ⇒ 一次真超限会让之后每个用例都报红）。
 *                      · 语义指纹移出输入分量（`semanticChanged` 不再退化为「输入变了」）。
 *      2026-10-23  rev3  加**靶子专属变异**（一半定向打到"事件数行"）⇒
 *                      队列限额 / 合并 / 拒绝这些**深路径**从"不可达"变为可达。
 *      2026-10-24  rev4  加**回归语料钉子**（对抗语料 ＋ **具体期望码**）：
 *                      抽出 `eventObserve`（投递＋读回 ⇒ 钉子与常规变异跑
 *                      **同一条路径**）＋ `eventCorpusCheck`（逐条核对**末次投递**
 *                      的返回码 ＋ 落盘一致性）。
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"

#include "Common/FuzzCorpus.h"

namespace fuzz {
namespace {

/// 事件类型表（种子里的下标 ⇒ 真实事件类型）。
const XgEventType kEventTypes[] = {
    XG_EVENT_POINTER_MOVE,  XG_EVENT_POINTER_DOWN,  XG_EVENT_POINTER_UP,
    XG_EVENT_KEY_DOWN,      XG_EVENT_KEY_UP,      XG_EVENT_TEXT_INPUT,
    XG_EVENT_SCROLL,        XG_EVENT_WINDOW_RESIZED, XG_EVENT_TOUCH_BEGIN,
};
constexpr int32_t kEventTypeCount = static_cast<int32_t>(sizeof(kEventTypes) / sizeof(kEventTypes[0]));

/// 事件靶子用的队列限额（比默认小 ⇒ 洪水路径必被走到）。
constexpr int64_t kQueueLimit = 32;

/// 单个用例允许的最大事件数。
constexpr int32_t kMaxEvents = 512;

/// 事件靶子的观测（引擎读回的事实）。
struct EventObservation {
    XgStatus postStatus = XG_OK;      ///< 最后一次投递的状态码
    XgStatus dispatchStatus = XG_OK;  ///< 最后一次同步派发的状态码
    int64_t  posted = 0;              ///< 成功投递条数（`Post` 返回 XG_OK）
    int64_t  rejected = 0;            ///< 被引擎计入 rejectedCount 的条数（限额/池耗尽）
    int64_t  attempts = 0;            ///< 投递**尝试**次数（= `postedCount` 口径）
    int64_t  queuePeak = 0;           ///< 队列长度峰值（**进程级累计**，只增不减）
    int64_t  peakBefore = 0;          ///< 本轮开始前的累计峰值（⇒ 算"本轮新增"）
    int64_t  queueCount = 0;          ///< 当前队列长度
    int64_t  limit = 0;               ///< 本轮限额
    int64_t  taken = 0;               ///< 取出的条数
    int64_t  countBeforeTake = 0;     ///< 取之前的队列长度
    int64_t  statsPostedDelta = 0;    ///< 合并统计 postedCount 的增量（= 尝试次数）
    int64_t  statsRejectedDelta = 0;  ///< 合并统计 rejectedCount 的增量
    int64_t  statsMergedDelta = 0;    ///< 合并统计 mergedCount 的增量
    int64_t  fullPostsAccepted = 0;   ///< 满队列上返回 XG_OK 的投递次数
    bool     overLimit = false;       ///< 是否出现过"队列长度 > 限额"
    bool     grewOnReject = false;    ///< 被拒时队列长度是否增长了（不允许）
    bool     unknownStatus = false;   ///< 是否出现过白名单外的状态码
};

/// 填违规记录。
void report(Violation* v, const char* code, const char* note, int64_t detail) {
    if (v == nullptr) {
        return;
    }
    v->hit = true;
    (void)std::snprintf(v->code, sizeof(v->code), "%s", code);
    (void)std::snprintf(v->note, sizeof(v->note), "%s", note);
    v->detail = detail;
}

/// 判定：事件序列的不变量（**纯函数** ⇒ 可被伪造观测证伪）。
bool eventCheck(const EventObservation& o, Violation* v) {
    if (o.unknownStatus) {
        report(v, "EVENT_UNKNOWN_STATUS", "投递或派发返回了未登记的状态码",
               static_cast<int64_t>(o.postStatus));
        return false;
    }
    if (!IsKnownStatus(o.postStatus)) {
        report(v, "EVENT_UNKNOWN_POST_STATUS", "投递返回了未登记的状态码",
               static_cast<int64_t>(o.postStatus));
        return false;
    }
    if (!IsKnownStatus(o.dispatchStatus)) {
        report(v, "EVENT_UNKNOWN_DISPATCH_STATUS", "派发返回了未登记的状态码",
               static_cast<int64_t>(o.dispatchStatus));
        return false;
    }
    if (o.overLimit) {
        report(v, "EVENT_QUEUE_OVER_LIMIT", "队列长度超过了限额（限额未生效）", o.queuePeak);
        return false;
    }
    /* E5：⚠ `queuePeak` 是**进程级累计峰值**（`Dispatcher.cpp` 的 enqueueLocked
     * 只增不减）⇒ 必须与"本轮开始前的峰值"比 ⇒ 只判**本轮新增**的部分。
     * 否则一次真超限会让**之后每个用例**都报红（约 100 条重复误报）。 */
    if (o.queuePeak > o.limit && o.queuePeak > o.peakBefore) {
        report(v, "EVENT_PEAK_OVER_LIMIT", "队列峰值超过了限额", o.queuePeak);
        return false;
    }
    /* E3：满队列上的投递要么被拒（`XG_INPUT_QUEUE_OVERFLOW`），要么被**合并**
     * 进已有节点（合并路径在限额检查之前 ⇒ 可合并事件在满队列上返回 XG_OK
     * 且队列不增长）。**既没被拒也没合并 ⇒ 事件被静默丢弃 ⇒ 报违规。** */
    if (o.fullPostsAccepted > o.statsMergedDelta) {
        report(v, "EVENT_FILL_NOT_REJECTED", "队列已满却既没被拒也没合并（事件被静默丢弃）",
               o.fullPostsAccepted * 1000000ll + o.statsMergedDelta);
        return false;
    }
    if (o.grewOnReject) {
        report(v, "EVENT_QUEUE_GREW_ON_REJECT", "投递被拒却仍入了队（未入队契约被破）",
               o.queueCount);
        return false;
    }
    if (o.statsRejectedDelta != o.rejected) {
        report(v, "EVENT_REJECT_STATS_MISMATCH", "合并统计的被拒计数与实际不符",
               o.statsRejectedDelta * 1000000ll + o.rejected);
        return false;
    }
    /* E7：⚠ `postedCount` 是**投递尝试次数**（引擎在 `Post` 入口就递增 ⇒ 被拒
     * 的投递也算一次）⇒ 口径必须是"尝试次数"，不是"成功次数"。 */
    if (o.statsPostedDelta != o.attempts) {
        report(v, "EVENT_POST_STATS_MISMATCH", "合并统计的投递计数与实际尝试次数不符",
               o.statsPostedDelta * 1000000ll + o.attempts);
        return false;
    }
    if (o.taken != o.countBeforeTake) {
        report(v, "EVENT_TAKE_COUNT_MISMATCH", "取出的条数与取之前的队列长度不符",
               o.taken * 1000000ll + o.countBeforeTake);
        return false;
    }
    if (o.queueCount != 0) {
        report(v, "EVENT_QUEUE_NOT_DRAINED", "取完之后队列仍非空", o.queueCount);
        return false;
    }
    return true;
}

/// 一个事件的描述（从种子文本解析出来）。
struct EventSpec {
    int32_t typeIndex = 0;
    int32_t phase = 0;
    int32_t xQ = 0;
    int32_t yQ = 0;
    int32_t key = 0;
    int32_t flags = 0;
};

/// 解析一个十进制整数（失败返回 false）。
bool parseInt(const char* text, size_t len, int32_t* out) {
    if (text == nullptr || out == nullptr || len == 0u) {
        return false;
    }
    int64_t value = 0;
    size_t i = 0u;
    bool negative = false;
    if (text[0] == '-') {
        negative = true;
        i = 1u;
        if (len == 1u) {
            return false;
        }
    }
    for (; i < len; ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10 + static_cast<int64_t>(c - '0');
        if (value > 1000000000ll) {
            return false;
        }
    }
    *out = static_cast<int32_t>(negative ? -value : value);
    return true;
}

/// 把一行拆成整数字段（**容错**：字段不足补 0、字段非法取 0）。
///
/// @param[in]  line  行文本。
/// @param[out] field 字段数组（长度必须 >= wanted）。
/// @param[in]  wanted 需要的字段数。
/// @return true 表示至少读到 wanted 个字段。
bool splitFields(const std::string& line, int32_t* field, size_t wanted) {
    size_t got = 0u;
    size_t pos = 0u;
    while (got < wanted) {
        const size_t sp = line.find(' ', pos);
        const size_t len = (sp == std::string::npos) ? (line.size() - pos) : (sp - pos);
        int32_t value = 0;
        if (!parseInt(line.c_str() + pos, len, &value)) {
            value = 0;  /* 容错：非法字段取 0 */
        }
        field[got] = value;
        ++got;
        if (sp == std::string::npos) {
            break;
        }
        pos = sp + 1u;
    }
    return got == wanted;
}

/// 把载荷（文本）解析成事件序列。首行非法 ⇒ 失败（⇒ 计入 decodeRejected）；
/// 事件行**容错**（字段非法取 0、缺行就少几条）⇒ 变异后的样本仍能进队列。
bool parseEvents(const uint8_t* payload, size_t size, std::vector<EventSpec>* out) {
    if (payload == nullptr || out == nullptr) {
        return false;
    }
    out->clear();
    std::vector<std::string> lines;
    std::string current;
    bool inComment = false;
    for (size_t i = 0u; i < size; ++i) {
        const char c = static_cast<char>(payload[i]);
        if (inComment) {
            if (c == '\n') {
                inComment = false;
                lines.push_back(current);
                current.clear();
            }
            continue;
        }
        if (c == '\n') {
            lines.push_back(current);
            current.clear();
            continue;
        }
        if (c == '\r') {
            continue;
        }
        if (c == '#') {
            inComment = true;
            continue;
        }
        current.push_back(c);
    }
    if (!current.empty()) {
        lines.push_back(current);
    }
    size_t head = 0u;
    while (head < lines.size() && lines[head].empty()) {
        ++head;
    }
    if (head >= lines.size()) {
        return false;
    }
    int32_t count = 0;
    if (!parseInt(lines[head].c_str(), lines[head].size(), &count)) {
        return false;
    }
    if (count < 0 || count > kMaxEvents) {
        /* 容错：把越界的事件数**夹到合法区间**。 */
        if (count < 0) {
            count = 0;
        }
        if (count > kMaxEvents) {
            count = kMaxEvents;
        }
    }
    ++head;
    for (int32_t e = 0; e < count; ++e) {
        if (head >= lines.size()) {
            break;  /* 容错：缺行就少几条 */
        }
        int32_t field[6] = {0};
        (void)splitFields(lines[head], field, 6u);
        EventSpec spec;
        spec.typeIndex = field[0];
        spec.phase = field[1];
        spec.xQ = field[2];
        spec.yQ = field[3];
        spec.key = field[4];
        spec.flags = field[5];
        out->push_back(spec);
        ++head;
    }
    return true;
}

/// 种子解码：事件载荷就是文件字节本身（文本流）。
bool eventDecodeSeed(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* payload) {
    if (fileBytes == nullptr || payload == nullptr) {
        return false;
    }
    payload->assign(fileBytes, fileBytes + fileSize);
    return true;
}

/// 投递一段事件序列并读回观测（**真实引擎路径**；`eventRun` 与语料钉子共用）。
///
/// @param[in]  ctx     共享夹具。
/// @param[in]  payload 载荷（种子文本）。
/// @param[in]  size    字节数。
/// @param[out] out     观测（成功时填写）。
/// @return 0 = 已投递；1 = 载荷不可解析（样本没进引擎）。
/// @note ⚠ **队列是进程级状态** ⇒ 本函数自己收尾（取净 + 恢复限额）⇒ 用例互不污染。
int eventObserve(FuzzContext* ctx, const uint8_t* payload, size_t size, EventObservation* out) {
    std::vector<EventSpec> specs;
    if (!parseEvents(payload, size, &specs)) {
        return 1;
    }

    /* 本轮用小限额 ⇒ 洪水路径必被走到；用例收尾时恢复默认。 */
    (void)XgEventQueue_SetLimits(kQueueLimit, 0);
    XgMergeStats before;
    memset(&before, 0, sizeof(before));
    (void)XgEventQueue_AskMergeStats(&before);

    EventObservation obs;
    obs.limit = kQueueLimit;
    obs.postStatus = XG_OK;
    obs.dispatchStatus = XG_OK;

    const XgHandle target = ctx->eventTarget;
    for (size_t i = 0u; i < specs.size(); ++i) {
        const EventSpec& spec = specs[i];
        /* 类型下标**夹紧**到表内范围（容错：变异的样本也要能进队列）。 */
        int32_t typeIndex = spec.typeIndex;
        if (typeIndex < 0) {
            typeIndex = 0;
        }
        if (typeIndex >= kEventTypeCount) {
            typeIndex = kEventTypeCount - 1;
        }
        XgEvent ev;
        memset(&ev, 0, sizeof(ev));
        const XgEventType type = kEventTypes[static_cast<size_t>(typeIndex)];
        (void)XgEvent_Init(&ev, type, target);
        const float x = static_cast<float>(spec.xQ) / 1000.0f;
        const float y = static_cast<float>(spec.yQ) / 1000.0f;
        ev.u.pointer.screenX = x;
        ev.u.pointer.screenY = y;
        ev.u.pointer.positionX = x;
        ev.u.pointer.positionY = y;
        ev.u.pointer.phase = static_cast<uint8_t>(spec.phase);
        ev.u.pointer.deviceId = 1u;
        ev.u.key.key = static_cast<uint32_t>(spec.key);
        ev.u.key.phase = static_cast<uint8_t>(spec.phase);
        ev.u.key.deviceId = 1u;
        ev.u.scroll.deltaX = spec.xQ;
        ev.u.scroll.deltaY = spec.yQ;
        ev.u.window.x = spec.xQ;
        ev.u.window.y = spec.yQ;
        ev.u.window.width = 100;
        ev.u.window.height = 50;
        ev.u.touch.count = 1u;
        ev.u.touch.points[0].id = 1u;
        ev.u.touch.points[0].positionX = x;
        ev.u.touch.points[0].positionY = y;
        ev.u.touch.points[0].phase = static_cast<uint8_t>(spec.phase);

        /* 一半用"禁止合并"、一半用默认合并策略 ⇒ 两条路径都被走到。 */
        const XgPostFlags flags = ((i % 2u) == 0u) ? XG_POST_NO_MERGE : XG_POST_DEFAULT;
        const int64_t countBefore = XgEventQueue_AskCount();
        /* 队列已满？⇒ 本次投递**必须**被拒（或被合并）⇒ 静默丢弃要被抓住。 */
        const bool wasFull = (countBefore >= obs.limit);
        const XgStatus postStatus = XgEventQueue_Post(target, &ev, flags);
        obs.attempts += 1;
        obs.postStatus = postStatus;
        if (!IsKnownStatus(postStatus)) {
            obs.unknownStatus = true;
        }
        const int64_t countAfter = XgEventQueue_AskCount();
        if (countAfter > obs.limit) {
            obs.overLimit = true;
        }
        if (postStatus == XG_OK) {
            obs.posted += 1;
            if (wasFull) {
                /* 满队列上返回 XG_OK ⇒ 只可能是"合并进已有节点"（合并路径在限额
                 * 检查之前）⇒ 记下来，与 `mergedCount` 的增量对账。 */
                obs.fullPostsAccepted += 1;
            }
        } else if (postStatus == XG_INPUT_QUEUE_OVERFLOW || postStatus == XG_OOM) {
            /* 引擎把这两类都计入 `rejectedCount` ⇒ 口径必须一致。 */
            obs.rejected += 1;
            if (countAfter > countBefore) {
                obs.grewOnReject = true;
            }
        }
        /* 同步派发（状态机路径）：**用另一个事件对象**（投递后所有权已转移给
         * 队列，契约上调用方不得再访问原事件）。 */
        XgEvent dispatchEvent;
        memset(&dispatchEvent, 0, sizeof(dispatchEvent));
        (void)XgEvent_Init(&dispatchEvent, type, target);
        dispatchEvent.u.pointer.positionX = x;
        dispatchEvent.u.pointer.positionY = y;
        dispatchEvent.u.pointer.phase = static_cast<uint8_t>(spec.phase);
        dispatchEvent.u.key.key = static_cast<uint32_t>(spec.key);
        dispatchEvent.u.key.phase = static_cast<uint8_t>(spec.phase);
        obs.dispatchStatus = XgEventQueue_Dispatch(target, &dispatchEvent);
        if (!IsKnownStatus(obs.dispatchStatus)) {
            obs.unknownStatus = true;
        }
    }

    XgMergeStats after;
    memset(&after, 0, sizeof(after));
    (void)XgEventQueue_AskMergeStats(&after);
    obs.statsPostedDelta = after.postedCount - before.postedCount;
    obs.statsRejectedDelta = after.rejectedCount - before.rejectedCount;
    obs.statsMergedDelta = after.mergedCount - before.mergedCount;
    obs.queuePeak = after.queuePeak;
    obs.peakBefore = before.queuePeak;

    /* 取净队列（两段式：先问长度，再取）。 */
    int32_t countBeforeTake = 0;
    (void)XgEventQueue_Take(nullptr, 0, &countBeforeTake);
    obs.countBeforeTake = countBeforeTake;
    std::vector<XgEvent> buffer(static_cast<size_t>(countBeforeTake > 0 ? countBeforeTake : 0));
    int32_t taken = 0;
    if (countBeforeTake > 0) {
        (void)XgEventQueue_Take(buffer.data(), countBeforeTake, &taken);
    }
    obs.taken = taken;
    obs.queueCount = XgEventQueue_AskCount();
    (void)XgEventQueue_SetLimits(0, 0);  /* 恢复默认限额 */

    *out = obs;
    return 0;
}

/// 执行一个事件样本。
void eventRun(FuzzContext* ctx, const uint8_t* payload, size_t size, CaseStats* st, Violation* v,
              uint64_t* fingerprint) {
    EventObservation obs;
    if (eventObserve(ctx, payload, size, &obs) != 0) {
        st->decodeRejected += 1;
        st->cases += 1;
        if (fingerprint != nullptr) {
            *fingerprint = 0u;
        }
        return;
    }

    /* 语义指纹：**只含引擎观测量**（状态码 + 计数）。
     * ⚠ **不得把"输入派生的量"（如载荷哈希）混进指纹**：那样任何改变解析结果的
     *   变异都会让指纹变 ⇒ `semanticChanged` ≈ 变异次数 ⇒ **证明不了引擎行为
     *   变过**。输入是否变了由驱动层另计 `inputChanged`。 */
    uint64_t fp = Hash64(&obs.postStatus, sizeof(obs.postStatus), 0x4556544Eull);
    fp = Hash64(&obs.dispatchStatus, sizeof(obs.dispatchStatus), fp);
    fp = Hash64(&obs.posted, sizeof(obs.posted), fp);
    fp = Hash64(&obs.rejected, sizeof(obs.rejected), fp);
    fp = Hash64(&obs.taken, sizeof(obs.taken), fp);
    fp = Hash64(&obs.queueCount, sizeof(obs.queueCount), fp);
    if (fingerprint != nullptr) {
        *fingerprint = fp;
    }

    st->cases += 1;
    if (obs.rejected == 0) {
        st->engineOk += 1;
    } else {
        st->engineFail += 1;
    }
    if (!IsKnownStatus(obs.postStatus) || !IsKnownStatus(obs.dispatchStatus)) {
        st->unexpectedStatus += 1;
    }
    if (!eventCheck(obs, v)) {
        st->violations += 1;
        if (v != nullptr) {
            char hex[64];
            FormatHex(payload, size, 16u, hex, sizeof(hex));
            char extra[128];
            (void)std::snprintf(extra, sizeof(extra), " 载荷=%s", hex);
            const size_t used = std::strlen(v->note);
            if (used + std::strlen(extra) + 1u < sizeof(v->note)) {
                (void)std::snprintf(v->note + used, sizeof(v->note) - used, "%s", extra);
            }
        }
    }
}

/// 负例（合成对照）：伪造违规观测证明判定函数**会红**。
bool eventNegativeControl(Violation* v) {
    /* 负例 A：队列长度超限额。 */
    EventObservation badOver;
    badOver.limit = 32;
    badOver.queuePeak = 64;
    badOver.overLimit = true;
    Violation hitOver;
    eventCheck(badOver, &hitOver);
    if (!hitOver.hit) {
        return false;
    }
    /* 负例 B：被拒却仍入了队。 */
    EventObservation badGrow;
    badGrow.limit = 32;
    badGrow.rejected = 1;
    badGrow.grewOnReject = true;
    Violation hitGrow;
    eventCheck(badGrow, &hitGrow);
    if (!hitGrow.hit) {
        return false;
    }
    /* 负例 C：统计与实际不符。 */
    EventObservation badStats;
    badStats.limit = 32;
    badStats.rejected = 3;
    badStats.statsRejectedDelta = 1;
    Violation hitStats;
    eventCheck(badStats, &hitStats);
    if (!hitStats.hit) {
        return false;
    }
    /* 负例 D：取净后队列仍非空。 */
    EventObservation badDrain;
    badDrain.limit = 32;
    badDrain.queueCount = 5;
    Violation hitDrain;
    eventCheck(badDrain, &hitDrain);
    if (!hitDrain.hit) {
        return false;
    }
    /* 负例 E：满队列上既没被拒也没合并（事件被静默丢弃）。 */
    EventObservation badFill;
    badFill.limit = 32;
    badFill.attempts = 33;
    badFill.posted = 33;
    badFill.statsPostedDelta = 33;
    badFill.fullPostsAccepted = 1;
    badFill.statsMergedDelta = 0;
    Violation hitFill;
    eventCheck(badFill, &hitFill);
    if (!hitFill.hit) {
        return false;
    }
    /* 负例 F：本轮新增的队列峰值超过限额（累计峰值口径 ⇒ 必须与本轮前峰值比）。 */
    EventObservation badPeak;
    badPeak.limit = 32;
    badPeak.peakBefore = 0;
    badPeak.queuePeak = 64;
    Violation hitPeak;
    eventCheck(badPeak, &hitPeak);
    if (!hitPeak.hit) {
        return false;
    }
    /* 负例 G：投递计数与尝试次数不符（`postedCount` 是尝试数口径）。 */
    EventObservation badPosted;
    badPosted.limit = 32;
    badPosted.attempts = 12;
    badPosted.posted = 10;
    badPosted.rejected = 2;
    badPosted.statsPostedDelta = 10;
    badPosted.statsRejectedDelta = 2;
    Violation hitPosted;
    eventCheck(badPosted, &hitPosted);
    if (!hitPosted.hit) {
        return false;
    }
    /* 正例：合法观测 ⇒ 判定不得报红。 */
    EventObservation good;
    good.limit = 32;
    good.posted = 10;
    good.rejected = 2;
    good.attempts = 12;
    good.statsPostedDelta = 12;
    good.statsRejectedDelta = 2;
    good.statsMergedDelta = 0;
    good.fullPostsAccepted = 0;
    good.peakBefore = 0;
    good.queuePeak = 0;
    good.countBeforeTake = 4;
    good.taken = 4;
    good.queueCount = 0;
    Violation hitGood;
    eventCheck(good, &hitGood);
    if (hitGood.hit) {
        return false;
    }
    if (v != nullptr) {
        *v = hitOver;
    }
    return true;
}

/// **回归语料钉子**（2026-10-24）：对抗语料的期望判定必须**逐条兑现**。
///
/// @param[in]  ctx      共享夹具。
/// @param[out] note     人类可读的说明（失败时写明哪一条不符）。
/// @param[in]  noteCap  缓冲容量。
/// @return true 表示全部兑现。
/// @note ⚠ 判定是**对具体期望码**的断言（`Sample::expectCodes`）⇒ 不是"非 0
///       就算过"；判的是**末次投递**的返回码：合法序列必须是 `XG_OK`、超出队列
///       限额的洪水必须被拒（`XG_INPUT_QUEUE_OVERFLOW` ⇒ 不许"静默丢弃"）。
bool eventCorpusCheck(FuzzContext* ctx, char* note, size_t noteCap) {
    const std::vector<corpus::Sample> samples = corpus::EventSamples();
    corpus::ExpectReport rep;
    for (size_t i = 0u; i < samples.size(); ++i) {
        const corpus::Sample& s = samples[i];
        EventObservation obs;
        if (eventObserve(ctx, s.bytes.data(), s.bytes.size(), &obs) != 0) {
            (void)std::snprintf(note, noteCap, "corpusParseFailed=%s", s.name.c_str());
            return false;
        }
        (void)corpus::MatchExpect(s, obs.postStatus, s.expectCodes, &rep);
    }
    if (rep.mismatched != 0) {
        (void)std::snprintf(note, noteCap, "corpusMismatch=%s got=%s want=%s",
                            rep.firstBadName.c_str(), corpus::StatusName(rep.firstGot).c_str(),
                            corpus::JoinCodes(rep.firstExpected).c_str());
        return false;
    }
    std::string bad;
    if (!corpus::CheckCorpusOnDisk(samples, "event", ".txt", false, &bad)) {
        (void)std::snprintf(note, noteCap, "corpusOnDisk=%s", bad.c_str());
        return false;
    }
    (void)std::snprintf(note, noteCap, "corpus=%d accept=%d reject=%d mismatch=0 disk=1",
                        static_cast<int>(rep.total), static_cast<int>(rep.accepted),
                        static_cast<int>(rep.rejected));
    return true;
}

/// 引擎级正负例：**真实引擎**上的"必须被拒 / 必须被接受"同形对。
bool eventSelfCheck(FuzzContext* ctx, char* report, size_t reportCap) {
    /* ① 把限额压到 4，连投 8 条 ⇒ 前 4 条入队、后 4 条必须被拒且队列不增长。 */
    (void)XgEventQueue_SetLimits(4, 0);
    int32_t taken = 0;
    (void)XgEventQueue_Take(nullptr, 0, &taken);
    while (taken > 0) {
        std::vector<XgEvent> buffer(static_cast<size_t>(taken));
        (void)XgEventQueue_Take(buffer.data(), taken, &taken);
    }
    XgMergeStats before;
    memset(&before, 0, sizeof(before));
    (void)XgEventQueue_AskMergeStats(&before);

    int64_t accepted = 0;
    int64_t rejected = 0;
    int64_t maxCount = 0;
    for (int32_t i = 0; i < 8; ++i) {
        XgEvent ev;
        memset(&ev, 0, sizeof(ev));
        (void)XgEvent_Init(&ev, XG_EVENT_POINTER_MOVE, ctx->eventTarget);
        ev.u.pointer.positionX = static_cast<float>(i);
        const XgStatus status = XgEventQueue_Post(ctx->eventTarget, &ev, XG_POST_NO_MERGE);
        if (status == XG_OK) {
            accepted += 1;
        } else if (status == XG_INPUT_QUEUE_OVERFLOW) {
            rejected += 1;
        }
        const int64_t count = XgEventQueue_AskCount();
        if (count > maxCount) {
            maxCount = count;
        }
    }
    XgMergeStats after;
    memset(&after, 0, sizeof(after));
    (void)XgEventQueue_AskMergeStats(&after);
    const int64_t rejectedDelta = after.rejectedCount - before.rejectedCount;
    const bool overflowOk = (accepted == 4) && (rejected == 4) && (maxCount == 4) &&
                             (rejectedDelta == 4);
    /* ② 满队列上的**可合并**事件：合并路径在限额检查**之前**
     *    （`Dispatcher.cpp` 的 postLocked：先查合并索引、再查队列限额）⇒
     *    返回 XG_OK、队列不增长、`mergedCount` 递增 ⇒ 这**不是**"静默丢弃"。
     *    ⇒ E3 判据必须能把"合并"与"静默丢弃"分开（否则对可合并事件误报）。 */
    XgMergeStats preMerge;
    memset(&preMerge, 0, sizeof(preMerge));
    (void)XgEventQueue_AskMergeStats(&preMerge);
    const int64_t countBeforeMerge = XgEventQueue_AskCount();
    XgEvent mergeEvent;
    memset(&mergeEvent, 0, sizeof(mergeEvent));
    (void)XgEvent_Init(&mergeEvent, XG_EVENT_POINTER_MOVE, ctx->eventTarget);
    mergeEvent.u.pointer.positionX = 99.0f;
    const XgStatus mergeStatus =
        XgEventQueue_Post(ctx->eventTarget, &mergeEvent, XG_POST_DEFAULT);
    const int64_t countAfterMerge = XgEventQueue_AskCount();
    XgMergeStats postMerge;
    memset(&postMerge, 0, sizeof(postMerge));
    (void)XgEventQueue_AskMergeStats(&postMerge);
    const bool mergeOk = (mergeStatus == XG_OK) && (countAfterMerge == countBeforeMerge) &&
                         (postMerge.mergedCount == preMerge.mergedCount + 1);
    int32_t drained = 0;
    (void)XgEventQueue_Take(nullptr, 0, &drained);
    std::vector<XgEvent> buffer(static_cast<size_t>(drained > 0 ? drained : 0));
    int32_t takenCount = 0;
    if (drained > 0) {
        (void)XgEventQueue_Take(buffer.data(), drained, &takenCount);
    }
    const bool drainOk = (takenCount == drained) && (XgEventQueue_AskCount() == 0);
    (void)XgEventQueue_SetLimits(0, 0);
    if (!overflowOk || !mergeOk || !drainOk) {
        (void)std::snprintf(report, reportCap,
                            "overflowExpect accepted=%lld rejected=%lld max=%lld rejDelta=%lld "
                            "merge=%d drained=%d",
                            (long long)accepted, (long long)rejected, (long long)maxCount,
                            (long long)rejectedDelta, mergeOk ? 1 : 0, static_cast<int>(takenCount));
        return false;
    }
    /* **回归语料钉子**（对抗语料的期望判定必须逐条兑现）。 */
    char note[96];
    note[0] = '\0';
    if (!eventCorpusCheck(ctx, note, sizeof(note))) {
        (void)std::snprintf(report, reportCap, "%s", note);
        return false;
    }
    (void)std::snprintf(report, reportCap,
                        "overflow=Rejected accepted=4 rejected=4 peak=4 mergeOnFull=Merged "
                        "take=Drained %s",
                        note);
    return true;
}

/// 找到"事件数行"在载荷里的字节区间（首行**非空、非注释**的那一行）。
///
/// @param[in]  payload 载荷字节。
/// @param[out] begin   行首（含）。
/// @param[out] end     行尾（不含）。
/// @return true 表示找到了。
/// @note 与 `parseEvents` 的行切分口径一致（`#` 起注释到行尾；`\r` 忽略）。
bool FindCountLine(const std::vector<uint8_t>& payload, size_t* begin, size_t* end) {
    if (begin == nullptr || end == nullptr) {
        return false;
    }
    size_t i = 0u;
    while (i < payload.size()) {
        size_t lineStart = i;
        while (i < payload.size() && payload[i] != static_cast<uint8_t>('\n')) {
            i += 1u;
        }
        size_t lineEnd = i;
        if (i < payload.size()) {
            i += 1u;  /* 跳过 '\n' */
        }
        while (lineEnd > lineStart && payload[lineEnd - 1u] == static_cast<uint8_t>('\r')) {
            lineEnd -= 1u;
        }
        size_t s = lineStart;
        while (s < lineEnd && (payload[s] == static_cast<uint8_t>(' ') ||
                               payload[s] == static_cast<uint8_t>('\t'))) {
            s += 1u;
        }
        if (s < lineEnd && payload[s] != static_cast<uint8_t>('#')) {
            *begin = s;
            *end = lineEnd;
            return true;
        }
    }
    return false;
}

/// 靶子专属变异：**一半的概率把"事件数行"里的一个数字 +1**。
///
/// @note ⚠ **为什么必须靶子专属**（实测踩中）：通用变异 `kDigitShift` 打的是
///       **载荷里的第一个数字**（`FuzzCommon.cpp` 的 `findDigit`）⇒ 而每个
///       事件种子的**注释里都有数字**（类型下标表）⇒ 那个变异**永远落在
///       注释上** ⇒ **事件数行永远变不了** ⇒ 事件条数不变 ⇒ "投递条数 /
///       队列是否满 / 被拒或被合并"这些**引擎观测量**一个都不变 ⇒
///       **队列限额、合并、拒绝这些深路径在通用变异下不可达**
///       （实测：事件靶子的 `semantic` 计数只有个位数 / 96）。
///       ⇒ 定向打到事件数行 ⇒ 事件条数 ±1 ⇒ 深路径被真正走到。
/// @note ⚠ **必须兜底**：驱动层把"变异没生效"当**失败**报 ⇒ 找不到事件数行
///       时必须回落到通用变异（与 `FuzzPng.cpp` 的 `pngMutate` 同口径）。
bool eventMutate(std::vector<uint8_t>* payload, Rng* rng, Mutation* kind, MutationMark* mark) {
    if (payload == nullptr || rng == nullptr || mark == nullptr) {
        return false;
    }
    if (rng->below(2u) == 0u) {
        size_t begin = 0u;
        size_t end = 0u;
        if (FindCountLine(*payload, &begin, &end)) {
            for (size_t i = begin; i < end; ++i) {
                const uint8_t c = (*payload)[i];
                if (c < static_cast<uint8_t>('0') || c > static_cast<uint8_t>('9')) {
                    continue;
                }
                const uint8_t digit = static_cast<uint8_t>(c - static_cast<uint8_t>('0'));
                const uint8_t after = static_cast<uint8_t>('0' + ((digit + 1u) % 10u));
                (*payload)[i] = after;
                mark->kind = Mutation::kDigitShift;
                mark->offset = i;
                mark->before = c;
                mark->after = after;
                mark->length = 0u;
                mark->applied = (c != after);
                if (kind != nullptr) {
                    *kind = mark->kind;
                }
                return mark->applied;
            }
        }
    }
    return Mutate(payload, rng, kind, mark);
}

/// 靶子描述。
const TargetApi kEventApi = {
    "event",                 /* name */
    "event",                 /* seedDir */
    ".txt",                  /* seedSuffix */
    &eventDecodeSeed,        /* decodeSeed */
    &eventRun,               /* run */
    &eventMutate,            /* mutate（**一半定向打到事件数行** ⇒ 深路径可达） */
    &eventNegativeControl,   /* negativeControl */
    &eventSelfCheck,         /* selfCheck */
};

}  // namespace

const TargetApi* EventTarget() {
    return &kEventApi;
}

#if defined(XGUI_FUZZ_LIBFUZZER)
/* libFuzzer 入口（clang + -fsanitize=fuzzer 构建时生效）。
 * ⚠ 本机构无 clang ⇒ 该路径**只交付代码**，未经实跑验证。 */
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    FuzzContext& ctx = LibFuzzerContext();
    CaseStats stats;
    Violation violation;
    uint64_t fingerprint = 0u;
    eventRun(&ctx, data, size, &stats, &violation, &fingerprint);
    if (violation.hit) {
        std::fprintf(stderr, "[XGUI-FUZZ] violation code=%s note=%s\n", violation.code,
                     violation.note);
        std::abort();
    }
    return 0;
}
#endif

}  // namespace fuzz
