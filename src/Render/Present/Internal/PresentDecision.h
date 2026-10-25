/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PresentDecision.h
 *  模块:   render（L4 渲染与合成） / present（呈现策略）
 *  职责:   呈现决策（纯函数）的层内契约：模式语义、时刻注入点、节奏输入与跳过理由
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **决策是纯函数**：入参＝呈现模式 ＋ 当前时刻 ＋ 上一次呈现时刻 ＋ 刷新
 *      间隔 ＋ **本帧有无内容** ＋ **有无垂直同步能力**，出参＝呈现/跳过 ＋ 跳过
 *      理由 ＋ 下一次允许呈现的最早时刻 ＋ **是否走了降级路径**。**时刻由
 *      调用方注入** ⇒ 单测可注入**层内假时钟**逐帧断言，判据不依赖真实时钟
 *      （依赖真实时钟的判据必然 flaky，且"等待 N 毫秒再断言"是伪绿灯）。
 *      **模式的范围判定必须 UB-free**：C++ [dcl.enum]p8 规定无固定底层类型的枚
 *      举其值集为最小位宽整数类型的值、[expr.static.cast]p10 规定越界值转该枚
 *      举为 UB、[basic.types] 规定读值域外的值即无效值 ⇒ **对越界枚举值做取值
 *      （load）本身就是 UB** ⇒ 判"模式是否
 *      合法"只能**按对象表示的字节**取整数再比（XgPresent_RawMode）⇒ 实现侧
 *      才可能**不触发 UB** 地拒绝越界值（公共面是纯 C ABI，C 侧可传任意整数）。
 *
 *      **四种模式的语义取自公共头枚举注释与 07 篇 §6.5，不自创**：VSYNC 与显示
 *      器刷新对齐（间隔未到则不呈现）；IMMEDIATE 不等 vsync（恒呈现，会撕裂）；
 *      MAILBOX 提交后立即返回、显示端取最新（恒呈现，掉帧发生在显示端而非本
 *      层）；FIFO 像 vsync 但允许排队（间隔判定与 VSYNC 同，差别在"排队而非丢
 *      弃"）。间隔缺省取 60 Hz（07 篇 §6.5「16 ms/帧基线正是 VSync 60 Hz 的预算」）。
 *      **两条追加语义**（W-VSYNC）：① **本帧无内容**（空渲染图）⇒ 不呈现、
 *      **不占刷新槽**（"无变化时的跳帧"）⇒ 跳过理由与"未到间隔"**分列**（否则
 *      两种跳帧在统计里混成一类 ⇒ 排障时分不出来）；② **无垂直同步能力** ⇒
 *      VSYNC/FIFO **降级为立即呈现**（04 篇 §2：降级不得阻塞等待）⇒ 既不节流
 *      也不排队，且降级在出参里**可见**（degraded）⇒ 不是静默的 60 Hz 节流。
 *
 *      **公共面零新增**：呈现模式仍由公共头 Backend.h 的 XgPresentMode 承载，
 *      本头只补"怎么用该模式做决策"的层内契约；它是**私有头**，只在本层可见
 *      （17 篇 §1），公共头与其它层看不到它。**时刻归一**（XgPresent_Normalize
 *      NowNs）也在层内：决策对时刻是严格的（负时刻 ⇒ XG_BAD_PARAM）⇒ 负时刻
 *      若被喂进来会毒化渲染通路 ⇒ 归一在**进入决策之前**做。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、render/backend
 *  导出:   XG_PRESENT_DEFAULT_REFRESH_HZ、XG_PRESENT_DEFAULT_INTERVAL_NS、
 *          XgPresentInput、XgPresentSkipReason、XG_PRESENT_SKIP_*、
 *          XgPresentDecision、XgPresentClockFn、XgPresent_Decide、XgPresent_NowNs、
 *          XgPresent_RawMode、XgPresent_IsKnownMode、XgPresent_NormalizeNowNs
 *  不变量: 决策不修改任何输入、不读真实时钟、不写全局状态；失败不写出参；
 *          IMMEDIATE/MAILBOX 恒呈现；VSYNC/FIFO 在间隔未到时必跳过；
 *          无内容时**恒**不呈现且**不动**对齐锚点（**首帧除外**：没有锚点时仍
 *          必呈现）；无垂直同步能力时 VSYNC/FIFO 恒呈现且标记降级；越界模式被
 *          UB-free 地拒绝（实现侧不做枚举 lvalue 的取值）
 *  线程:   thread-safe（纯函数，无共享状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-L4：呈现决策纯函数，落地 07 篇 §6.5）
 *      2026-10-24  rev2  模式范围判定改按**字节**（UB-free）＋ 时刻归一（缺省时钟
 *                      非负防护）＋ 与后端 setter 共用同一条范围规则
 *      2026-10-24  rev3  两处 UB 条款标签订正：[basic.lval] → [dcl.enum]p8 ＋
 *                      [expr.static.cast]p10 ＋ [basic.types]（盒式头「说明」段
 *                      ＋ XgPresent_RawMode 的 @note；W-V-D 入库条件 C2：
 *                      只订正标签，技术结论与代码逻辑不动）
 *      2026-10-25  rev4  决策输入补两项节奏事实（hasContent/hasVsync）＋ 出参补
 *                      降级标记（degraded）＋ 跳过理由补「无变化」（W-VSYNC：
 *                      落地 07 篇 §6.5 的「到点未到 ⇒ 跳过、不排队、不累积」
 *                      与 04 篇 §2 的「无垂直同步能力 ⇒ 降级为立即返回」）
 *============================================================================*/
#ifndef XGUI_RENDER_PRESENT_INTERNAL_PRESENTDECISION_H
#define XGUI_RENDER_PRESENT_INTERNAL_PRESENTDECISION_H

#include <stdbool.h>
#include <stdint.h>

#include "XGUI/Core/Status.h"
#include "XGUI/Render/Backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ── 缺省刷新率与刷新间隔 ──────────────────────────────────────────────────── */

/// 缺省刷新率（Hz）。VSYNC/FIFO 的间隔缺省值。
/// ⚠ 依据：07 篇 §6.5「Vsync 下的帧预算：13 篇 §7 的 16 ms/帧基线正是
///   VSync 60 Hz 的预算」——故缺省按 60 Hz 取，**不另造数**。
#define XG_PRESENT_DEFAULT_REFRESH_HZ 60

/// 缺省刷新间隔（纳秒）＝ 1e9 / 60（≈ 16.67 ms）。
#define XG_PRESENT_DEFAULT_INTERVAL_NS 16666667LL

/* ── 模式的范围判定（UB-free）──────────────────────────────────────────────── */

/**
 * @brief 取出呈现模式的**原始整数值**（**UB-free**：只读对象表示的字节）。
 * @param[in] mode 呈现模式对象的地址（非空）。
 * @return 模式的原始整数值（位模式，与底层类型的字节序一致）。
 * @note ⚠ **为什么不能直接对枚举取值**：C++ [dcl.enum]p8 规定无固定底层类型的
 *       枚举其值集为最小位宽整数类型的值、[expr.static.cast]p10 规定越界值转
 *       该枚举为 UB、[basic.types] 规定读值域外的值即无效值 ⇒ **对越界枚举值做
 *       取值（load）本身就是 UB** ⇒ UBSan 的
 *       enum 检查会报 "load of value N, which is not a valid value for type"，
 *       而 UBSan 构型带 -fno-sanitize-recover=undefined ⇒ **进程直接 abort**。
 *       ⇒ 这里**只读对象表示的字节**（memcpy 不产生"枚举取值"）⇒ 对任意位模式
 *       都安全 ⇒ 调用方才能"不触发 UB"地拒绝越界模式。
 */
uint32_t XgPresent_RawMode(const XgPresentMode* mode);

/**
 * @brief 原始整数值是否是**合法**呈现模式（**按整数比较**）。
 * @param[in] raw 呈现模式的原始整数值（由 XgPresent_RawMode 得到）。
 * @return 合法模式返回 true。
 * @note 显式列举四个模式（不依赖枚举值连续、也不依赖底层类型的取值范围）。
 */
bool XgPresent_IsKnownMode(uint32_t raw);

/**
 * @brief 时刻归一（**纯函数**）：负时刻归一到 0。
 * @param[in] nowNs 原始时刻（纳秒）。
 * @return 归一后的时刻（非负）。
 * @note 决策层对时刻是**严格**的（nowNs < 0 ⇒ XG_BAD_PARAM）⇒ 缺省时钟的纪元
 *       若为负、或注入的时刻源给出负值，都会把渲染通路毒化 ⇒ 归一在**进入决策
 *       之前**做（纯函数 ⇒ 可被白盒测试直接断言）。
 */
int64_t XgPresent_NormalizeNowNs(int64_t nowNs);

/* ── 决策的输入与输出 ──────────────────────────────────────────────────────── */

/// 呈现决策的输入（**全部由调用方注入** ⇒ 决策是纯函数、可被假时钟驱动）。
typedef struct XgPresentInput {
    XgPresentMode mode;           ///< 呈现模式（07 篇 §6.5）
    int64_t       nowNs;          ///< 当前时刻（纳秒；单调不减）
    int64_t       lastPresentNs;  ///< 上一次呈现时刻（纳秒；hasLastPresent 为假时无意义）
    int64_t       intervalNs;     ///< 刷新间隔（纳秒；必须 > 0）
    bool          hasLastPresent; ///< lastPresentNs 是否有效（首帧为假 ⇒ 无对齐锚点）
    bool          hasContent;     ///< 本帧**有无内容**（空渲染图为假 ⇒ 无新东西可显示）
    bool          hasVsync;       ///< 是否**具备垂直同步能力**（假 ⇒ VSYNC/FIFO 降级为立即呈现）
} XgPresentInput;

/// 跳过理由（present 为真时必为 XG_PRESENT_SKIP_NONE）。
typedef enum XgPresentSkipReason {
    XG_PRESENT_SKIP_NONE     = 0,  ///< 不跳过（本次呈现）
    XG_PRESENT_SKIP_INTERVAL = 1,  ///< 未到刷新间隔（VSYNC：本次不呈现）
    XG_PRESENT_SKIP_QUEUED   = 2,  ///< 未到刷新间隔（FIFO：本帧排队至下一槽）
    XG_PRESENT_SKIP_NO_CHANGE = 3  ///< 本帧**无内容**（空渲染图 ⇒ 无新东西可显示，不占刷新槽）
} XgPresentSkipReason;

/// 呈现决策的结果。
typedef struct XgPresentDecision {
    bool                present;       ///< 本次是否呈现
    XgPresentSkipReason reason;        ///< 跳过理由（present 为真时为 NONE）
    int64_t             nextPresentNs; ///< 下一次允许呈现的最早时刻（纳秒）
    bool                degraded;      ///< 本次是否走了**降级路径**（无垂直同步能力 ⇒ 立即呈现）
} XgPresentDecision;

/**
 * @brief 呈现决策（**纯函数**：不改输入、不读真实时钟、不写全局状态）。
 * @param[in]  in  决策输入（模式 ＋ 时刻 ＋ 上次呈现时刻 ＋ 刷新间隔 ＋ 有无内容
 *                  ＋ 有无垂直同步能力）。
 * @param[out] out 决策结果（呈现/跳过 ＋ 跳过理由 ＋ 下一次可呈现时刻 ＋ 降级标记）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM in/out 为空；mode 越界；intervalNs 非正；nowNs 为负；
 *         hasLastPresent 为真而 lastPresentNs 为负或晚于 nowNs（时钟倒流）。
 * @note **失败不写出参**（01 篇 §6）：失败时 *out 保持调用方原值。
 * @note 首帧（hasLastPresent 为假）**必呈现**——没有对齐锚点时丢弃首帧等于
 *       开局黑屏；首帧呈现后即成为对齐锚点。
 * @note **无内容优先于间隔判定**：hasContent 为假**且已有对齐锚点** ⇒ 先判
 *       "无变化" ⇒ 跳过理由是 XG_PRESENT_SKIP_NO_CHANGE（与"未到间隔"分列）
 *       ⇒ 且**不动**对齐锚点（⇒ 不排队、不累积：被跳过的帧不会积压到下一槽）。
 *       ★ **首帧例外**：没有对齐锚点时（hasLastPresent 为假）**仍必呈现**
 *       （沿用"首帧必呈现"的不变量）⇒ 且首帧会把**目标清空**（窗口 resize 后
 *       目标重建 ⇒ 首帧若被跳过 ⇒ 旧像素留在屏幕上）⇒ 首帧无论有无内容都呈现。
 * @note **降级不是错误**：hasVsync 为假且模式为 VSYNC/FIFO ⇒ **恒呈现**（立即
 *       呈现，绝不阻塞等待，04 篇 §2）⇒ 出参 degraded 置真 ⇒ 调用方据此**记诊断**
 *       （07 篇 §6.1：每次降级记 XgDiag）⇒ 降级可见，不是静默节流。
 */
XgStatus XgPresent_Decide(const XgPresentInput* in, XgPresentDecision* out);

/**
 * @brief 呈现时刻源（**层内注入点**）：返回单调不减的纳秒时刻。
 * @param[in] user 调用方上下文（可为空）。
 * @return 纳秒时刻。
 * @note 单测注入假时钟即可把"呈现节奏"判据变成**确定性**判据。
 */
typedef int64_t (*XgPresentClockFn)(void* user);

/**
 * @brief 缺省时刻源（steady_clock，单调）。
 * @return 纳秒时刻。
 */
int64_t XgPresent_NowNs(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_RENDER_PRESENT_INTERNAL_PRESENTDECISION_H */
