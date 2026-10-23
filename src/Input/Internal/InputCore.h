/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   InputCore.h
 *  模块:   input（L5 输入与事件） / internal（层内状态模型与内部契约）
 *  职责:   L5 的进程级输入状态（事件池/侧表/队列/处理器表/设备状态/IME 会话）
 *          与层内共享的内部入口声明
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **L5 不感知控件树，也不感知"我点到你了吗"**：命中测试属 L7（03 篇 §6.1），
 *      本层只负责"把原生输入变成事件、按队列派发"。故本层的事件目标由上层在事
 *      件里给出（`ev->target`），本层据此维护悬停/捕获/焦点等可观测状态，而不
 *      反问任何人"命中了没有"。派发链的构成（冻结面的硬约束）：三阶段派发需要
 *      "目标的祖先链"，而祖先关系（控件树）属 L7——L5 不能依赖 L7 的任何公共
 *      API（depscan 禁止向上依赖），公共冻结面也没有"登记父子关系"的入口。故本
 *      层的派发链由事件自带的事实构成：链根 = `ev->origin`（承载输入的窗口/来
 *      源对象），链尾 = 派发目标。中间祖先不在 L5 的知识范围内——上层若需要完
 *      整的捕获/冒泡链，应按树顺序逐节点调用 `XgEventQueue_DispatchPhase`（公
 *      共头为此专设单阶段入口）。
 *
 *      **静态全局可变状态是工程纪律所禁**：本表属"进程级输入状态"一类例外（与
 *      L6 的布局对象表、L7 的控件表同构），按同一例外登记。用函数内 static 而
 *      非全局变量，是为了保证初始化顺序安全（避免静态初始化顺序 fiasco）。一次
 *      加锁做完整件事：查找/创建条目与读写状态必须在同一次持锁内完成——分两次
 *      取锁时，第二次解引用的是第一次拿到的指针，中间若发生重哈希即悬空。
 *
 *      **所有权三态**：本层返回的裸指针一律 borrowed（仅在当前调用栈内有效）；
 *      队列持有的节点与侧表是 owned（随队列生死）；`XgIme_AskPreedit` 返回的预
 *      编辑串是 borrowed（会话持有，调用方禁止释放）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread、core/mem、
 *          input/event、input/dispatcher、input/keyboard、input/pointer、
 *          input/touch、input/gesture、input/ime（同层与向下）
 *  导出:   namespace xgui::input（内部契约；非公共 ABI）
 *  不变量: 队列长度 <= 限额；活节点数 == 池占用节点数；侧表按 serial 唯一；
 *          每个 IME 上下文至多一个会话；每个手势 id 至多一个识别器
 *  线程:   状态表由互斥保护；派发与状态推进限 UI 线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L5 输入层真实实现）
 *      2026-10-21  rev2  增补退出期清扫入口（teardownInputState）与侧表池归还口
 *                    （flushSidecarPoolLocked）——队列节点/侧表是堆块，进程退出时
 *                    不清扫 ⇒ 消毒器报泄漏
 *      2026-10-23  rev3  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-23  rev4  手势条目补齐识别所需字段（实时触点数/增量基准/失败与放弃
 *                    标记）——供手势语义闭合（缩放旋转刻度、触点数门禁、失败路径）
 *============================================================================*/
#ifndef XGUI_INPUT_INTERNAL_INPUTCORE_H
#define XGUI_INPUT_INTERNAL_INPUTCORE_H

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Input/Dispatcher.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Input/Gesture.h"
#include "XGUI/Input/IME.h"
#include "XGUI/Input/Keyboard.h"
#include "XGUI/Input/Pointer.h"
#include "XGUI/Input/Touch.h"

namespace xgui {
namespace input {

/* ── 常量 ────────────────────────────────────────────────────────────────── */

/// 优先级桶数（CRITICAL / INPUT / TIMER / DEFERRED，见 03 篇 §11.2）。
constexpr int32_t kBucketCount = 4;
constexpr int32_t kPrioCritical = 0;
constexpr int32_t kPrioInput    = 1;
constexpr int32_t kPrioTimer    = 2;
constexpr int32_t kPrioDeferred = 3;

/// 事件池默认字节容量（1 MiB；可由 `XgEventQueue_SetLimits` 调整）。
constexpr int64_t kDefaultPoolBytes = 1 << 20;

/// 逻辑键空间上界（`XG_KEY_SLASH` = 0x6A，+1 槽）。
constexpr uint32_t kKeySlotCount = 128u;

/// 手势识别器数量上限（防注册洪水）。
constexpr uint32_t kMaxGestureCount = 64u;

/// 同时存活的 IME 会话上限（防句柄洪水）。
constexpr uint32_t kMaxImeSessionCount = 32u;

/// 侧表分配粒度（字节；03 篇 §2.4：按 64 字节向上取整）。
constexpr uint32_t kSidecarGranularity = 64u;

/// 滚轮/滚动增量合并限幅（防恶意构造天文数字，见 03 篇 §4.2）。
constexpr int32_t kDeltaClamp = 4096;

/// 手势缩放合并限幅（千分比；1.0 = 1000）。
constexpr int32_t kScaleClamp = 100000;

/* ── 数据模型 ────────────────────────────────────────────────────────────── */

/// 合并键（开放寻址小表的键；03 篇 §4.3）。
struct XgMergeKey {
    uint32_t a = 0u;      ///< 设备号 / 手势 id / 窗口 / IME 上下文（低 32 位）
    uint32_t b = 0u;      ///< 触点 id / 逻辑键 / 按钮掩码
    uint16_t kind = 0u;   ///< 事件类型（判别值）
    bool     valid = false;

    /// 键相等（判别值与两个分量全等）。
    bool sameAs(const XgMergeKey& other) const {
        return valid && other.valid && kind == other.kind &&
               a == other.a && b == other.b;
    }
};

/// 事件节点（队列元素；定长，池化）。
struct XgEventNode {
    XgEvent     ev{};                       ///< 事件内容（拷贝自调用方的结构）
    XgMergeKey  key{};                      ///< 合并键（invalid = 不参与合并）
    XgEventNode* next = nullptr;            ///< 桶内后继
    XgEventNode* prev = nullptr;            ///< 桶内前驱
    uint32_t    bucket = 0u;                ///< 所属优先级桶
    uint32_t    mergeSlot = 0xFFFFFFFFu;    ///< 合并索引中的槽号（无则 UINT32_MAX）
    XgHandle    target = XG_HANDLE_NULL;    ///< 派发目标
    XgThreadId  owner = 0u;                 ///< 归属线程（排空时按此过滤）
    bool        inQueue = false;            ///< 是否在队列中
};

/// 侧表（变长数据的旁路存储；03 篇 §2.4）。
/// 数据区与结构体**同块分配**（`data` 指向结构体尾部），避免二次分配。
struct XgEventSidecar {
    uint32_t bytes = 0u;     ///< 有效字节数
    uint32_t refs = 1u;      ///< 引用计数
    uint32_t capacity = 0u;  ///< 已分配的数据区字节数（按粒度向上取整）
    uint8_t* data = nullptr; ///< 数据区指针（owned；与本结构同块）
};

/// 合并索引槽（开放寻址；`node == nullptr` 且 `tombstone` 为真表示已删除）。
struct XgMergeSlot {
    XgMergeKey   key{};
    XgEventNode* node = nullptr;
    bool         tombstone = false;
};

/// 事件处理器登记项（每目标至多一条；重复注册覆盖）。
struct HandlerEntry {
    XgEventHandlerFn fn = nullptr;  ///< 处理器函数
    void*            user = nullptr;///< 透传上下文
    XgThreadId       affinity = 0u; ///< 亲和线程（注册线程）
};

/// 指针状态（实时；与事件里的快照互补）。
struct PointerState {
    uint32_t buttons = 0u;                    ///< 当前按下的按钮掩码
    float    x = 0.0f;                        ///< 屏幕坐标 x（逻辑像素）
    float    y = 0.0f;                        ///< 屏幕坐标 y（逻辑像素）
    XgHandle capture = XG_HANDLE_NULL;        ///< 捕获目标（0 = 无捕获）
    XgHandle hovered = XG_HANDLE_NULL;        ///< 悬停对象（0 = 无）
};

/// 键盘状态（每键独立；03 篇 §8.3）。
struct KeyboardState {
    uint8_t keyStates[kKeySlotCount] = {};    ///< 每键状态（XgKeyState）
    int32_t repeatDelayMs = 500;              ///< 首次重复延迟
    int32_t repeatRateHz = 30;                ///< 重复速率
};

/// 触摸状态（触点身份跨帧稳定；限点数闸门）。
struct TouchState {
    XgTouchPoint points[XG_TOUCH_MAX_POINTS] = {};  ///< 当前触点
    int32_t count = 0;                              ///< 活跃触点数
    int32_t maxPoints = XG_TOUCH_MAX_POINTS;        ///< 触点数上限（闸门）
    int64_t dropped = 0;                            ///< 因超限被丢弃的触点累计数
};

/// 手势识别器登记项。
///
/// ⚠ 本结构只服务于手势识别器；字段语义见 `src/Input/Gesture.cpp` 的盒式头「说明」。
///   载荷一律是**增量**语义（与 03 篇 §4.2 的合并策略自洽）：`lastX/lastY` 是
///   上次产出手势事件时的位置（平移增量的基准），`prevDist/prevAngle` 是上一次的
///   两点几何（缩放/旋转增量的基准）。
struct GestureEntry {
    uint32_t                 id = 0u;              ///< 手势 id
    XgGestureRecognizerDesc  desc{};               ///< 识别器描述
    uint8_t                  state = XG_GESTURE_STATE_NONE;  ///< 公开状态
    bool                     pressed = false;      ///< 已按下（跟踪中）
    bool                     active = false;       ///< 已认领（吞掉指针事件）
    bool                     failed = false;       ///< 已判失败（REQUIRES_FAIL 路径）
    bool                     gaveUp = false;       ///< 已因触点数越界放弃本次手势
    float                    downX = 0.0f;         ///< 按下点 x
    float                    downY = 0.0f;         ///< 按下点 y
    uint64_t                 downStamp = 0u;       ///< 按下时刻（微秒）
    uint32_t                 pointers = 0u;        ///< 按下时的触点数
    uint32_t                 curPointers = 0u;     ///< 实时触点数
    float                    lastX = 0.0f;         ///< 上次产出手势事件时的位置 x
    float                    lastY = 0.0f;         ///< 上次产出手势事件时的位置 y
    float                    prevDist = 0.0f;      ///< 上一次的两点间距（缩放基准）
    float                    prevAngle = 0.0f;     ///< 上一次的两点夹角（弧度；旋转基准）
    bool                     hasGeometry = false;  ///< 是否已建立两点几何基准
};

/// IME 会话（每上下文一条；03 篇 §10）。
struct ImeSession {
    XgImeContext ctx = XG_HANDLE_NULL;   ///< 上下文句柄
    XgImeState   state = XG_IME_IDLE;    ///< 会话状态
    uint32_t     caps = 0u;              ///< 能力位
    XgHandle     focus = XG_HANDLE_NULL; ///< 焦点对象（0 = 无焦点）
    std::vector<char> preedit;           ///< 预编辑串（owned；会话持有）
    int32_t      cursorPos = 0;          ///< 预编辑内光标（字节偏移）
    int32_t      selectionLen = 0;       ///< 预编辑内选区（字节）
    bool         destroyed = false;      ///< 已销毁（句柄悬空 ⇒ XG_STALE_HANDLE）
};

/// L5 的进程级输入状态（**进程级单例 + 互斥保护**）。
struct InputState {
    std::mutex mutex;  ///< 表级互斥（进出路径一次加锁，不跨调用持有）

    /* 事件池（节点） */
    std::vector<XgEventNode*> poolFree;   ///< 空闲节点
    int64_t poolBytes = 0;                 ///< 池占用字节（节点部分）
    int64_t poolCapacity = kDefaultPoolBytes;  ///< **共享预算**（节点 + 侧表）
    int64_t allocCount = 0;                ///< 累计分配次数
    int64_t freeCount = 0;                 ///< 累计回收次数
    int64_t liveEvents = 0;                ///< 在用节点数

    /* 侧表池与索引（serial → 侧表） */
    std::vector<XgEventSidecar*> sidecarFree;         ///< 空闲侧表
    std::unordered_map<uint64_t, XgEventSidecar*> sidecars;  ///< serial → 侧表
    int64_t sidecarBytes = 0;              ///< 侧表占用字节
    int64_t sidecarLive = 0;               ///< 在用侧表数

    /* 队列（4 桶 + 桶内 FIFO） */
    XgEventNode* bucketHead[kBucketCount] = {};  ///< 桶头
    XgEventNode* bucketTail[kBucketCount] = {};  ///< 桶尾
    int64_t queueCount = 0;                      ///< 当前排队事件数
    int64_t queueLimit = XG_EVENT_QUEUE_LIMIT;   ///< 队列长度上限
    XgMergeStats stats{};                        ///< 合并统计（可观测）
    bool trace = false;                          ///< 派发轨迹开关

    /* 合并索引（开放寻址；O(1) 查同键） */
    std::vector<XgMergeSlot> mergeSlots;

    /* 处理器表（目标 → 处理器） */
    std::unordered_map<XgHandle, HandlerEntry> handlers;

    /* 设备状态 */
    PointerState  pointer;
    KeyboardState keyboard;
    TouchState    touch;

    /* 手势 */
    std::vector<GestureEntry> gestures;
    uint32_t nextGestureId = 1u;
    uint32_t lastGestureId = 0u;

    /* IME 会话 */
    std::vector<ImeSession> imeSessions;

    /* 全局序号（原子；跨线程唯一） */
    std::atomic<uint64_t> serial{0u};
};

/// 输入状态单例（函数内 static ⇒ 初始化顺序安全）。
inline InputState& inputState() {
    static InputState state;
    return state;
}

/// 单调时钟（微秒；事件时间戳域）。
inline uint64_t nowMicros() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

/// 取下一个全局事件序号（原子自增；跨线程唯一且单调）。
inline uint64_t nextSerial() {
    return inputState().serial.fetch_add(1u, std::memory_order_relaxed) + 1u;
}

/* ── 层内入口（实现见 src/Input 下的各实现文件） ─────────────────────────── */

/**
 * @brief 事件类型 → 合并策略（03 篇 §4.2 的显式策略表）。
 * @param[in] type 事件类型。
 * @return 合并策略；未登记的类型恒为 `XG_MERGE_NONE`（默认保守）。
 */
XgMergePolicy mergePolicyFor(XgEventType type);

/**
 * @brief 计算事件的合并键（03 篇 §4.2）。
 * @param[in] ev 事件。
 * @return 合并键；策略为 NONE 的事件返回 invalid 键。
 */
XgMergeKey mergeKeyFor(const XgEvent& ev);

/**
 * @brief 把 src 的内容并入 dst（按策略；03 篇 §4.3）。
 * @param[out] dst   队列中的既有事件（被合并的目标）。
 * @param[in]  src   新到事件（内容并入 dst 后即丢弃）。
 * @param[in]  policy 合并策略。
 * @note 只处理"可累加/可取最新"的字段；文本类侧表不共享（避免悬垂）。
 */
void applyMerge(XgEvent& dst, const XgEvent& src, XgMergePolicy policy);

/**
 * @brief 为事件挂接侧表（变长数据的旁路存储）。
 * @param[in,out] ev   事件（其 serial 作为侧表索引键）。
 * @param[in]     data 文本字节。
 * @param[in]     bytes 字节数。
 * @return XG_OK 成功；XG_OOM 侧表池耗尽。
 * @note 侧表归事件所有（owned）；派发结束后由派发器回收。
 */
XgStatus attachSidecar(XgEvent* ev, const char* data, uint32_t bytes);

/**
 * @brief 释放事件的侧表（若存在）。
 * @param[in] ev 事件。
 */
void releaseSidecar(const XgEvent* ev);

/**
 * @brief 释放侧表（**调用方须已持锁**）。
 * @param[in] serial 侧表索引键（事件的全局序号）。
 * @note 供"合并时转移侧表所有权"这类已在持锁路径上的调用使用。
 */
void releaseSidecarLocked(uint64_t serial);

/**
 * @brief 把空闲侧表池整体归还分配器（**调用方须已持锁**）。[INTERNAL]
 * @param[in,out] st  输入状态。
 * @param[in]     keep 保留条数上限（0 = 全部归还）。
 * @note 侧表空闲池与节点空闲池同构：超量保留既占住池字节（限额），又会在进程
 *       退出时整批丢失 ⇒ 消毒器报泄漏。侧表被淘汰与队列销毁共用本入口。
 */
void flushSidecarPoolLocked(InputState& st, size_t keep);

/**
 * @brief 清空 L5 的进程级状态：队列节点、节点池与侧表全部归还分配器。[INTERNAL]
 * @note **进程退出时必须清扫**（同 L0 `XgStore_Shutdown`、L7
 *       `XgWidgetCore_Shutdown`）：L5 的节点与侧表都是 `XgMem_Alloc` 出来的堆块，
 *       不清扫 ⇒ 消毒器（ASan/LSan）报泄漏。层内已有退出期守卫自动调用本入口，
 *       本入口供宿主在退出流程中显式调用（公共冻结面暂无对应导出，属契约缺口）。
 * @warning 会清掉排队事件、处理器登记与设备状态（生产路径只应在退出时调用）。
 */
void teardownInputState(void);

/**
 * @brief 三阶段派发核心。
 * @param[in] target  派发目标。
 * @param[in] ev      事件（调用方保留所有权）。
 * @param[in] phase   派发阶段；`XG_PHASE_COUNT` 表示三阶段依次全走。
 * @return XG_OK 成功；XG_BAD_PARAM 目标无效；XG_WRONG_THREAD 跨线程；
 *         XG_INPUT_EVENT_REJECTED 处理器拒绝；XG_INPUT_PHASE_INVALID 深度超限。
 * @note 阶段结果语义：`STOP` 结束**本阶段**（进入下一阶段）；`ACCEPT`/`REJECT`
 *       终止**所有**后续阶段（03 篇 §5.2）。
 */
XgStatus dispatchEvent(XgHandle target, XgEvent* ev, XgDispatchPhase phase);

/**
 * @brief 事件派发后的设备状态推进（指针/键盘/触摸）。
 * @param[in] ev 已派发的事件。
 */
void noteDeviceEvent(const XgEvent& ev);

/**
 * @brief 把手势识别器喂入指针流（03 篇 §9）。
 * @param[in] ev  已派发的指针事件。
 * @return true 表示该指针事件已被认领手势吞掉（不再送达目标）。
 */
bool feedGesture(const XgEvent& ev);

/**
 * @brief 查询目标是否已登记事件处理器（"有效事件目标"的判据）。
 * @param[in] target 目标句柄。
 * @return true 表示目标已登记处理器。
 */
bool isRegisteredTarget(XgHandle target);

/**
 * @brief 注入 IME 预编辑串（**内部扩展点**）。
 * @param[in] ctx          IME 上下文句柄。
 * @param[in] text         预编辑文本（UTF-8）。
 * @param[in] len          字节数；< 0 表示按 NUL 结尾计算。
 * @param[in] cursorPos    光标位置（字节偏移）。
 * @param[in] selectionLen 选区长度（字节）。
 * @return XG_OK 成功；XG_BAD_PARAM 参数非法；XG_STALE_HANDLE 上下文悬空。
 * @note **公共面已有"设置预编辑串"的导出**：`XgIme_SetPreedit`（IME.h）——它是
 *       本入口的**公共封装**（参数形态更严：len 必须显式给出，< 0 非法；空串 =
 *       取消组合），**不另写一份状态机**。本入口继续供层内接线与白盒测试使用
 *       （白盒用例需要光标/选区参数，公共面不暴露）。
 */
XgStatus imeSetPreedit(XgImeContext ctx, const char* text, int32_t len,
                       int32_t cursorPos, int32_t selectionLen);

/**
 * @brief 声明 IME 会话的能力位（**内部扩展点**）。
 * @param[in] ctx  IME 上下文句柄。
 * @param[in] caps 能力位（0 = 无 IME 能力）。
 * @return XG_OK 成功；XG_BAD_PARAM 上下文非法。
 */
XgStatus imeSetCaps(XgImeContext ctx, uint32_t caps);

/**
 * @brief 销毁 IME 会话（**内部扩展点**：使上下文变悬空）。
 * @param[in] ctx IME 上下文句柄。
 * @return XG_OK 成功；XG_NOT_FOUND 无此会话。
 */
XgStatus imeDestroyContext(XgImeContext ctx);

/**
 * @brief 排空本线程的事件队列（**内部扩展点**：L9 事件循环的接线口）。
 * @return 实际派发的事件条数。
 * @note **公共面已有"取事件"的导出**：`XgEventQueue_Take`（Dispatcher.h）——它把
 *       事件**取出**（并移除）交给调用方，**不派发**；本入口则是"取出并**就地
 *       派发**"（按归属线程过滤，只派发本线程的事件）。两个出口共用同一条摘链
 *       路径（`unlinkNodeLocked`）⇒ 队列语义一致。
 */
int64_t pumpQueue(void);

/**
 * @brief 内部投递入口（层内产生的事件入队）。
 * @param[in] target 派发目标（须已登记处理器）。
 * @param[in] ev     事件（成功后内容所有权转移给队列）。
 * @param[in] flags  投递标志。
 * @return XG_OK 成功；XG_BAD_PARAM 目标无效；XG_INPUT_QUEUE_OVERFLOW 队列已满。
 */
XgStatus postEvent(XgHandle target, XgEvent* ev, XgPostFlags flags);

/**
 * @brief 复位 L5 输入状态（**仅供测试**）。[INTERNAL]
 * @note 清空队列、处理器表、设备状态、手势表与 IME 会话，并归还池内存。
 * @warning 仅供测试使用；生产路径调用会清掉宿主的处理器与排队事件。
 */
void resetForTesting(void);

}  // namespace input
}  // namespace xgui

#endif /* XGUI_INPUT_INTERNAL_INPUTCORE_H */
