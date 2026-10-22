/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Event.h
 *  模块:   input（L5 输入与事件） / event（事件类型与载荷）
 *  职责:   事件类型枚举（tag 判别值）、事件载荷结构与事件基础操作
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **事件用 tag 联合体而非虚函数基类**：虚函数基类有 vtable 开销、堆分配
 *      与 `dynamic_cast` 生态，使事件类型判别无法被编译器检查覆盖度。
 *      tag 联合体可 switch 全覆盖（lint L009 强制），且派发热路径零间接。
 *
 *      **枚举值即 ABI**：值按"段"编码（核心/指针/键盘/触摸/手势/IME/滚动/
 *      窗口/定时），一经发布即不可改；段内只能追加到段尾，值永不复用。
 *
 *      **载荷里没有指针**：所有变长数据（IME 文本等）走侧表
 *      （`XgEventSidecar`），长度在载荷里、数据在侧表里。理由是
 *      "borrowed 指针活多久"必须由内核统一裁决——处理器无从误用，
 *      而这正是 Qt 事件系统里最难查的一类崩溃。
 *      侧表三条生命周期：① 随事件一起生死；② 派发期间有效、派发后立即
 *      失效（处理器要持有必须复制）；③ 合并时可能共享（引用计数）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/thread
 *  导出:   XgEventType、XgEventFlags、XgPointerPhase、XgKeyPhase、
 *          XgTouchPhase、XgMergePolicy、XgDispatchPhase、XgDispatchResult、
 *          XgPointerEvent、XgKeyEvent、XgTouchPoint、XgTouchEvent、
 *          XgGestureEvent、XgImeEvent、XgScrollEvent、XgWindowEvent、
 *          XgEvent、XgEventPoolStats、XgEvent_Init/AskType/AskSerial/
 *          SetTarget/AskTarget/AskText/AskSidecar、XgEventType_Text/
 *          IsPointer/IsKey/IsTouch/IsIme/IsGesture、XgEventPool_AskStats
 *  不变量: 事件类型值单调按段递增；载荷联合体大小 = XG_EVENT_INLINE_BYTES；
 *          变长数据一律在侧表，载荷内无指针
 *  线程:   immutable（纯类型定义与只读访问，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L5 输入与事件）
 *      2026-10-23  rev2  「说明」4→3 段：合并「载荷里没有指针」与「侧表三条生命周期」（wD14p：D-14 公共头盒式头「说明」段收敛）
 *============================================================================*/
#ifndef XGUI_INPUT_EVENT_H
#define XGUI_INPUT_EVENT_H

#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Core/Thread.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 事件类型（按段编码，只追加不复用） ─────────────────────────────────── */

/// 事件类型（tag 判别值；值一经发布即不可改）[STABLE]
typedef enum XgEventType {
    XG_EVENT_NONE                = 0x0000,  ///< 无效事件（零值哨兵）
    /* 核心通用 0x0001–0x00FF */
    XG_EVENT_OBJECT_DESTROYED    = 0x0001,  ///< 对象被销毁
    XG_EVENT_PROPERTY_CHANGED    = 0x0002,  ///< 属性变更
    XG_EVENT_CHILD_ADDED         = 0x0003,  ///< 子节点加入
    XG_EVENT_CHILD_REMOVED       = 0x0004,  ///< 子节点移除
    XG_EVENT_PARENT_CHANGED      = 0x0005,  ///< 父节点变更
    XG_EVENT_FOCUS_IN            = 0x0006,  ///< 获得焦点
    XG_EVENT_FOCUS_OUT           = 0x0007,  ///< 失去焦点
    XG_EVENT_THEME_CHANGED       = 0x0008,  ///< 主题变更
    XG_EVENT_SCALE_CHANGED       = 0x0009,  ///< 缩放因子变更
    /* 指针 0x0100–0x01FF */
    XG_EVENT_POINTER_ENTER       = 0x0100,  ///< 指针进入目标
    XG_EVENT_POINTER_LEAVE       = 0x0101,  ///< 指针离开目标
    XG_EVENT_POINTER_MOVE        = 0x0102,  ///< 指针移动
    XG_EVENT_POINTER_DOWN        = 0x0103,  ///< 指针按下
    XG_EVENT_POINTER_UP          = 0x0104,  ///< 指针抬起
    XG_EVENT_POINTER_BUTTON      = 0x0105,  ///< 按钮状态变更
    XG_EVENT_POINTER_WHEEL       = 0x0106,  ///< 滚轮
    XG_EVENT_POINTER_CANCEL      = 0x0107,  ///< 平台取消（触控板手势被系统接管）
    /* 键盘 0x0200–0x02FF */
    XG_EVENT_KEY_DOWN            = 0x0200,  ///< 按键按下
    XG_EVENT_KEY_UP              = 0x0201,  ///< 按键抬起
    XG_EVENT_KEY_REPEAT          = 0x0202,  ///< 按键重复
    XG_EVENT_TEXT_INPUT          = 0x0203,  ///< 文本输入（已合成）
    XG_EVENT_DEAD_KEY            = 0x0204,  ///< 死键前缀
    /* 触摸与笔 0x0300–0x03FF */
    XG_EVENT_TOUCH_BEGIN         = 0x0300,  ///< 触摸开始
    XG_EVENT_TOUCH_UPDATE        = 0x0301,  ///< 触摸更新
    XG_EVENT_TOUCH_END           = 0x0302,  ///< 触摸结束
    XG_EVENT_TOUCH_CANCEL        = 0x0303,  ///< 触摸取消
    XG_EVENT_PEN_ENTER           = 0x0310,  ///< 笔进入
    XG_EVENT_PEN_MOVE            = 0x0311,  ///< 笔移动
    XG_EVENT_PEN_LEAVE           = 0x0312,  ///< 笔离开
    XG_EVENT_PEN_PRESSURE        = 0x0313,  ///< 笔压/倾斜变化
    /* 手势 0x0400–0x04FF */
    XG_EVENT_GESTURE_BEGIN       = 0x0400,  ///< 手势开始
    XG_EVENT_GESTURE_UPDATE      = 0x0401,  ///< 手势更新
    XG_EVENT_GESTURE_END         = 0x0402,  ///< 手势结束
    XG_EVENT_GESTURE_CANCEL      = 0x0403,  ///< 手势取消
    /* IME 0x0500–0x05FF */
    XG_EVENT_IME_PREEDIT         = 0x0500,  ///< 预编辑串更新
    XG_EVENT_IME_COMMIT          = 0x0501,  ///< 文本提交
    XG_EVENT_IME_CANDIDATES      = 0x0502,  ///< 候选列表
    XG_EVENT_IME_CONTEXT_CHANGED = 0x0503,  ///< 输入法上下文变更
    /* 滚动 0x0600–0x06FF */
    XG_EVENT_SCROLL              = 0x0600,  ///< 滚动
    XG_EVENT_SCROLL_END          = 0x0601,  ///< 滚动结束（惯性停止）
    /* 窗口转发 0x0700–0x07FF */
    XG_EVENT_WINDOW_RESIZED      = 0x0700,  ///< 窗口尺寸变更
    XG_EVENT_WINDOW_EXPOSED      = 0x0701,  ///< 窗口需要重绘
    XG_EVENT_WINDOW_CLOSE_REQ    = 0x0702,  ///< 关闭请求
    XG_EVENT_WINDOW_ENTER        = 0x0703,  ///< 窗口获得输入
    XG_EVENT_WINDOW_LEAVE        = 0x0704,  ///< 窗口失去输入
    XG_EVENT_WINDOW_LOST         = 0x0705,  ///< 平台销毁了窗口
    /* 定时与异步 0x0800–0x08FF */
    XG_EVENT_TIMER               = 0x0800,  ///< 定时器到期
    XG_EVENT_ASYNC_COMPLETE      = 0x0801,  ///< 异步操作完成
    /* 控件生命周期 0x0900–0x09FF */
    XG_EVENT_WIDGET_DESTROY      = 0x0900,  ///< 控件树销毁通知
    /* 扩展段 0xF000–0xFFFF（插件自定义；载荷不得含指针） */
    XG_EVENT_PLUGIN_BASE         = 0xF000   ///< 插件事件段起点
} XgEventType;

/// 事件标志位 [STABLE]
typedef enum XgEventFlags {
    XG_EVENT_FLAG_NONE          = 0x00000000,  ///< 无标志
    XG_EVENT_FLAG_SYNTHETIC     = 0x00000001,  ///< 内核合成（非平台原始）
    XG_EVENT_FLAG_MERGED        = 0x00000002,  ///< 本事件由合并产生
    XG_EVENT_FLAG_CAPTURED      = 0x00000004,  ///< 处于指针捕获中
    XG_EVENT_FLAG_IME_ACTIVE    = 0x00000008,  ///< IME 组合进行中
    XG_EVENT_FLAG_PROPAGATE     = 0x00000010,  ///< 允许继续冒泡
    XG_EVENT_FLAG_PLUGIN        = 0x00000020   ///< 来自插件（载荷无指针）
} XgEventFlags;

/// 指针事件阶段 [STABLE]
typedef enum XgPointerPhase {
    XG_POINTER_PHASE_NONE      = 0,  ///< 无阶段
    XG_POINTER_PHASE_HOVER     = 1,  ///< 悬停
    XG_POINTER_PHASE_DOWN      = 2,  ///< 按下
    XG_POINTER_PHASE_MOVE      = 3,  ///< 拖动
    XG_POINTER_PHASE_UP        = 4,  ///< 抬起
    XG_POINTER_PHASE_CANCEL    = 5   ///< 取消
} XgPointerPhase;

/// 键盘事件阶段 [STABLE]
typedef enum XgKeyPhase {
    XG_KEY_PHASE_NONE     = 0,  ///< 无阶段
    XG_KEY_PHASE_DOWN     = 1,  ///< 按下
    XG_KEY_PHASE_UP       = 2,  ///< 抬起
    XG_KEY_PHASE_REPEAT   = 3   ///< 重复
} XgKeyPhase;

/// 触摸点阶段 [STABLE]
typedef enum XgTouchPhase {
    XG_TOUCH_PHASE_NONE    = 0,  ///< 无阶段
    XG_TOUCH_PHASE_BEGIN   = 1,  ///< 落下
    XG_TOUCH_PHASE_UPDATE  = 2,  ///< 移动
    XG_TOUCH_PHASE_END     = 3,  ///< 抬起
    XG_TOUCH_PHASE_CANCEL  = 4   ///< 取消
} XgTouchPhase;

/// 事件合并策略（决定同键事件如何收敛）[STABLE]
typedef enum XgMergePolicy {
    XG_MERGE_NONE      = 0,  ///< 不合并（默认；新事件类型必须显式登记）
    XG_MERGE_REPLACE   = 1,  ///< 替换队列中同键的**最后一条**（旧事件丢弃）
    XG_MERGE_COALESCE  = 2,  ///< 与同键事件**合并字段**（累加/取最新，按类型定义）
    XG_MERGE_UNION     = 3   ///< 区域并集（脏区类）
} XgMergePolicy;

/// 派发阶段 [STABLE]
typedef enum XgDispatchPhase {
    XG_PHASE_CAPTURE = 0,  ///< 捕获阶段（自根至叶）
    XG_PHASE_TARGET  = 1,  ///< 目标阶段
    XG_PHASE_BUBBLE  = 2,  ///< 冒泡阶段（自叶至根）
    XG_PHASE_COUNT   = 3   ///< 阶段数
} XgDispatchPhase;

/// 派发结果 [STABLE]
typedef enum XgDispatchResult {
    XG_DISPATCH_CONTINUE = 0,  ///< 继续本阶段的下一个节点
    XG_DISPATCH_STOP    = 1,  ///< 停止本阶段（已访问过的节点不回滚）
    XG_DISPATCH_ACCEPT  = 2,  ///< 事件被接受：终止**所有**后续阶段
    XG_DISPATCH_REJECT  = 3   ///< 事件被拒绝：终止所有后续阶段，且 accepted = false
} XgDispatchResult;

/* ── 载荷结构（只允许定长标量与定长数组，禁止指针） ────────────────────── */

/// 单个事件可携带的最大触摸点数（**限额闸门**，防触摸采样洪水）
#define XG_TOUCH_MAX_POINTS 10

/// 指针事件载荷 [STABLE]
typedef struct XgPointerEvent {
    float    positionX;      ///< 相对目标的局部坐标 x（逻辑像素）
    float    positionY;      ///< 相对目标的局部坐标 y（逻辑像素）
    float    screenX;        ///< 屏幕坐标 x（逻辑像素）
    float    screenY;        ///< 屏幕坐标 y（逻辑像素）
    uint32_t button;         ///< 本次涉及的按钮掩码（bit0 左 bit1 右 bit2 中 bit3 后）
    uint32_t buttons;        ///< 按下时的按钮掩码（DOWN 时有效）
    int16_t  wheelDeltaX;    ///< 滚轮横向增量
    int16_t  wheelDeltaY;    ///< 滚轮纵向增量
    uint16_t clickCount;     ///< 连击计数
    uint8_t  deviceId;       ///< 指针设备号
    uint8_t  phase;          ///< XgPointerPhase
    uint8_t  reserved[2];    ///< 填充（保持 8 字节对齐）
} XgPointerEvent;

/// 键盘事件载荷 [STABLE]
typedef struct XgKeyEvent {
    uint32_t key;        ///< 平台无关键码
    uint32_t nativeCode; ///< 平台原生码（仅诊断，不承担语义）
    uint16_t modifiers;  ///< 修饰键掩码（按下时的快照）
    uint8_t  phase;      ///< XgKeyPhase
    uint8_t  isDeadKey;  ///< 死键标记（需与后续键组合）
    uint8_t  deviceId;   ///< 键盘设备号
    uint8_t  reserved;   ///< 填充
    char     text[8];    ///< 产生的 UTF-8（≤7 字节 + NUL）；无文本则为空串
} XgKeyEvent;

/// 触摸点 [STABLE]
typedef struct XgTouchPoint {
    float    positionX;  ///< 位置 x（逻辑像素）
    float    positionY;  ///< 位置 y（逻辑像素）
    float    pressure;   ///< 压力 0..1；无压感恒 1.0
    float    tiltX;      ///< 笔倾斜 X；无倾斜恒 0
    float    tiltY;      ///< 笔倾斜 Y；无倾斜恒 0
    uint32_t id;         ///< 触摸点 id（跨帧稳定）
    uint8_t  isPrimary;  ///< 是否主触点
    uint8_t  phase;      ///< XgTouchPhase
    uint16_t reserved;   ///< 填充
} XgTouchPoint;

/// 触摸事件载荷 [STABLE]
typedef struct XgTouchEvent {
    uint8_t      count;                      ///< 本事件携带的触摸点数
    uint8_t      reserved[3];                ///< 填充
    uint32_t     reserved2;                  ///< 填充
    XgTouchPoint points[XG_TOUCH_MAX_POINTS]; ///< 定长内联，无变长
} XgTouchEvent;

/// 手势事件载荷 [STABLE]
typedef struct XgGestureEvent {
    uint32_t gestureId;  ///< 手势识别器标识
    int32_t  scale;      ///< 缩放因子（放大为正；千分比，1000 = 1.0）
    int32_t  rotation;   ///< 旋转角（度 × 100）
    int32_t  translationX;///< 平移 X（逻辑像素）
    int32_t  translationY;///< 平移 Y（逻辑像素）
    uint8_t  state;      ///< 手势状态（见 XgGestureState）
    uint8_t  reserved[3];///< 填充
} XgGestureEvent;

/// 手势状态 [STABLE]
typedef enum XgGestureState {
    XG_GESTURE_STATE_NONE   = 0,  ///< 未开始
    XG_GESTURE_STATE_BEGIN  = 1,  ///< 已识别，正在进行
    XG_GESTURE_STATE_UPDATE = 2,  ///< 更新中
    XG_GESTURE_STATE_END    = 3,  ///< 正常结束
    XG_GESTURE_STATE_CANCEL = 4   ///< 被取消
} XgGestureState;

/// IME 事件载荷 [STABLE]
typedef struct XgImeEvent {
    uint32_t flags;          ///< XgImeFlags
    int32_t  cursorPos;      ///< 预编辑串内光标位置（UTF-8 字节偏移）
    int32_t  selectionLen;   ///< 预编辑串内选区长度（字节）
    uint32_t textBytes;      ///< 文本字节数（内容在侧表）
    uint32_t composingBytes; ///< 预编辑字节数（内容在侧表）
} XgImeEvent;

/// IME 事件标志 [STABLE]
typedef enum XgImeFlags {
    XG_IME_FLAG_NONE       = 0x00000000,  ///< 无标志
    XG_IME_FLAG_HAS_PREEDIT= 0x00000001,  ///< 携带预编辑串
    XG_IME_FLAG_HAS_TEXT   = 0x00000002,  ///< 携带提交文本
    XG_IME_FLAG_HAS_CANDIDATES = 0x00000004, ///< 携带候选列表
    XG_IME_FLAG_COMMITTING = 0x00000008   ///< 组合即将提交
} XgImeFlags;

/// 滚动事件载荷 [STABLE]
typedef struct XgScrollEvent {
    int32_t deltaX;      ///< 横向滚动量（逻辑像素）
    int32_t deltaY;      ///< 纵向滚动量（逻辑像素）
    uint8_t isInertial;  ///< 是否为惯性滚动
    uint8_t reserved[3]; ///< 填充
} XgScrollEvent;

/// 窗口事件载荷 [STABLE]
typedef struct XgWindowEvent {
    int32_t x;           ///< 位置 X（逻辑像素）
    int32_t y;           ///< 位置 Y（逻辑像素）
    int32_t width;       ///< 宽度（逻辑像素）
    int32_t height;      ///< 高度（逻辑像素）
    uint32_t deviceId;   ///< 关联设备（显示器）号
    uint8_t  reserved[4];///< 填充
} XgWindowEvent;

/* ── 事件本体 ────────────────────────────────────────────────────────────── */

/// 事件内联载荷区字节数（未匹配具体类型时的填充区）
#define XG_EVENT_INLINE_BYTES 64

/// 事件本体 [STABLE]
typedef struct XgEvent {
    XgEventType type;      ///< 判别值（唯一）
    uint32_t    flags;     ///< 阶段/来源/合并标记（XgEventFlags）
    XgHandle    target;    ///< 目标对象（0 = 尚未选定）
    XgHandle    origin;    ///< 原始来源（设备/窗口/定时器）
    XgThreadId  stamp;     ///< 时间戳（微秒，单调时钟域）
    uint64_t    serial;    ///< 全局递增序号（保序/去重/诊断）
    union {                 ///< 载荷（按 type 解释）
        XgPointerEvent pointer;  ///< type 为 POINTER_* 时有效
        XgKeyEvent     key;      ///< type 为 KEY_* 时有效
        XgTouchEvent   touch;    ///< type 为 TOUCH_* / PEN_* 时有效
        XgGestureEvent gesture;  ///< type 为 GESTURE_* 时有效
        XgImeEvent     ime;      ///< type 为 IME_* 时有效
        XgScrollEvent  scroll;   ///< type 为 SCROLL_* 时有效
        XgWindowEvent  window;   ///< type 为 WINDOW_* 时有效
        uint8_t        bytes[XG_EVENT_INLINE_BYTES]; ///< 未匹配类型时的填充区
    } u;                   ///< 载荷联合体
} XgEvent;

/// 事件池统计 [STABLE]
typedef struct XgEventPoolStats {
    int64_t poolBytes;      ///< 池占用字节
    int64_t poolCapacity;   ///< 池容量字节
    int64_t liveEvents;     ///< 在用事件数
    int64_t sidecarBytes;   ///< 侧表占用字节
    int64_t sidecarLive;    ///< 在用侧表数
    int64_t allocCount;     ///< 累计分配次数
    int64_t freeCount;      ///< 累计回收次数
} XgEventPoolStats;

/* ── 基础操作 ────────────────────────────────────────────────────────────── */

/**
 * @brief 初始化事件（清零并置判别值）。[STABLE]
 * @param[out] ev   事件对象（不可空）。
 * @param[in]  type 事件类型。
 * @param[in]  target 目标对象句柄；0 表示尚未选定。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ev 为空，或 type 为 XG_EVENT_NONE。
 * @note 会把载荷联合体整体清零——**不分配任何内存**。
 */
XgStatus XgEvent_Init(XgEvent* ev, XgEventType type, XgHandle target);

/**
 * @brief 取事件判别值。[STABLE]
 * @param[in] ev 事件对象。
 * @return 事件类型；ev 为空时返回 XG_EVENT_NONE。
 */
XgEventType XgEvent_AskType(const XgEvent* ev);

/**
 * @brief 取事件全局序号。[STABLE]
 * @param[in] ev 事件对象。
 * @return 全局递增序号；ev 为空时返回 0。
 * @note 序号用于保序、去重与诊断溯源。
 */
uint64_t XgEvent_AskSerial(const XgEvent* ev);

/**
 * @brief 设定事件目标。[STABLE]
 * @param[out] ev     事件对象。
 * @param[in]  target 目标对象句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ev 为空。
 * @note 派发过程中改目标会破坏命中链，仅供平台层在投递前使用。
 */
XgStatus XgEvent_SetTarget(XgEvent* ev, XgHandle target);

/**
 * @brief 取事件目标。[STABLE]
 * @param[in] ev 事件对象。
 * @return 目标对象句柄；ev 为空时返回 0。
 */
XgHandle XgEvent_AskTarget(const XgEvent* ev);

/**
 * @brief 取事件携带的 UTF-8 文本。[STABLE]
 * @param[in]  ev  事件对象。
 * @param[out] out 文本指针（**借用视图**，仅在当前派发调用栈内有效；失败时不写）。
 * @param[out] len 文本字节数（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ev 或 out 为空。
 * @retval XG_NOT_FOUND  该事件不携带文本。
 * @note 文本在侧表里：**派发结束后指针立即失效**。处理器要持有必须复制。
 */
XgStatus XgEvent_AskText(const XgEvent* ev, const char** out, int32_t* len);

/**
 * @brief 取事件的侧表视图。[STABLE]
 * @param[in]  ev    事件对象。
 * @param[out] data  侧表数据指针（借用视图；失败时不写）。
 * @param[out] bytes 侧表字节数（可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM ev 或 data 为空。
 * @retval XG_NOT_FOUND  该事件无侧表。
 */
XgStatus XgEvent_AskSidecar(const XgEvent* ev, const void** data, int32_t* bytes);

/**
 * @brief 事件类型的稳定文本（诊断用）。[STABLE]
 * @param[in] t 事件类型。
 * @return 静态字符串，调用方禁止释放；未登记类型返回哨兵文本（恒非 NULL）。
 */
const char* XgEventType_Text(XgEventType t);

/**
 * @brief 判定是否为指针事件。[STABLE]
 * @param[in] t 事件类型。
 * @return true 表示属于指针段。
 */
bool XgEventType_IsPointer(XgEventType t);

/**
 * @brief 判定是否为键盘事件。[STABLE]
 * @param[in] t 事件类型。
 * @return true 表示属于键盘段。
 */
bool XgEventType_IsKey(XgEventType t);

/**
 * @brief 判定是否为触摸或笔事件。[STABLE]
 * @param[in] t 事件类型。
 * @return true 表示属于触摸/笔段。
 */
bool XgEventType_IsTouch(XgEventType t);

/**
 * @brief 判定是否为 IME 事件。[STABLE]
 * @param[in] t 事件类型。
 * @return true 表示属于 IME 段。
 */
bool XgEventType_IsIme(XgEventType t);

/**
 * @brief 判定是否为手势事件。[STABLE]
 * @param[in] t 事件类型。
 * @return true 表示属于手势段。
 */
bool XgEventType_IsGesture(XgEventType t);

/**
 * @brief 取事件池统计。[STABLE]
 * @param[out] out 统计输出（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 * @note 计数为进程级累计值，读取不加锁（近似值，允许轻微偏差）。
 */
XgStatus XgEventPool_AskStats(XgEventPoolStats* out);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_INPUT_EVENT_H */
