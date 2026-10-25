/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PresentDecision.cpp
 *  模块:   render（L4 渲染与合成） / present（呈现策略）
 *  职责:   呈现决策纯函数的实现（模式判定与缺省时刻源）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **判定全部来自入参**：本文件不读真实时钟、不查全局、不写任何状态 ⇒ 同
 *      一组入参两次调用必得同一结果（可测"决策是纯函数"）。时刻由调用方经
 *      XgPresentClockFn 注入 ⇒ 白盒测试用假时钟逐帧断言，判据确定。
 *      **模式的范围判定按字节（UB-free）**：C++ [dcl.enum]p8 规定无固定底层类
 *      型的枚举其值集为最小位宽整数类型的值、[expr.static.cast]p10 规定越界值
 *      转该枚举为 UB、[basic.types] 规定读值域外的值即无效值 ⇒ **对越界枚举值
 *      做取值（load）本身就是 UB** ⇒ 旧写法
 *      `mode == XG_PRESENT_VSYNC || …` 在 UBSan（转硬）下会报 "load of value
 *      99, which is not a valid value for type 'XgPresentMode'" ⇒ 进程直接
 *      abort ⇒ **实现侧必须能 UB-free 地拒绝越界值**：只读对象表示的字节取整数
 *      （XgPresent_RawMode）再按整数比（XgPresent_IsKnownMode）。
 *
 *      **模式语义取自公共头枚举注释与 07 篇 §6.5**：VSYNC/FIFO 按刷新间隔对
 *      齐（间隔未到则跳过；FIFO 的跳过含义是"排队至下一槽"而非丢弃）；IMME-
 *      DIATE/MAILBOX 恒呈现（MAILBOX 的掉帧发生在显示端，不在本层）。
 *      **两条追加语义**（W-VSYNC）：① 无内容 ⇒ 跳过（理由"无变化"）且**不动**
 *      对齐锚点（**首帧除外**：无锚点时仍必呈现 ⇒ 首帧把目标清空）；② 无垂直
 *      同步能力 ⇒ VSYNC/FIFO **降级为立即呈现**（绝不阻塞等待，04 篇 §2）⇒
 *      出参 degraded 置真 ⇒ 降级可见。
 *
 *      **失败不写出参**（01 篇 §6）：入参非法时返回 XG_BAD_PARAM 且**不碰**
 *      *out —— 调用方拿不到半写状态。饱和加法防的是 nowNs + intervalNs 溢出
 *      成负数（负数会让"下一次可呈现时刻"语义翻转）。时刻**先归一**再进决策
 *      （负时刻 ⇒ 0）⇒ 时钟源给出负值也不会毒化渲染通路。
 *------------------------------------------------------------------------------
 *  依赖:   render/present（层内）
 *  导出:   XgPresent_Decide、XgPresent_NowNs、XgPresent_RawMode、
 *          XgPresent_IsKnownMode、XgPresent_NormalizeNowNs
 *  不变量: 决策不改入参；IMMEDIATE/MAILBOX 恒呈现；VSYNC/FIFO 间隔未到必跳过；
 *          无内容且已有锚点时恒跳过且不动锚点（首帧除外 ⇒ 必呈现）；无垂直同
 *          步能力时 VSYNC/FIFO 恒呈现且标记降级；越界模式被 UB-free 地拒绝
 *          （实现侧不做枚举 lvalue 的取值）
 *  线程:   thread-safe（无共享状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-L4：呈现决策纯函数，落地 07 篇 §6.5）
 *      2026-10-24  rev2  模式范围判定改按**字节**（UB-free：修 UBSan 门禁由绿
 *                      转红）＋ 缺省时刻源改"进程内相对纪元"（必然非负）＋ 时刻
 *                      归一（负时刻不毒化渲染通路）
 *      2026-10-24  rev3  盒式头「说明」段的 UB 条款标签订正：[basic.lval] →
 *                      [dcl.enum]p8 ＋ [expr.static.cast]p10 ＋ [basic.types]
 *                      （W-V-D 入库条件 C2：只订正标签，技术结论与代码逻辑不动）
 *      2026-10-25  rev4  决策补两条节奏语义：无内容 ⇒ 跳过（理由"无变化"、锚点
 *                      不动）＋ 无垂直同步能力 ⇒ 降级为立即呈现（degraded 标记）
 *                      （W-VSYNC：落地 07 篇 §6.5 的「不排队、不累积」与 04 篇 §2
 *                      的「无垂直同步能力 ⇒ 降级为立即返回」）
 *============================================================================*/
#include "Render/Present/Internal/PresentDecision.h"

#include <chrono>
#include <cstring>

namespace {

/// 饱和加法：nowNs + intervalNs 在极端值下溢出成负数会让语义翻转，故夹住。
int64_t saturatingAdd(int64_t a, int64_t b) {
    if (a > (INT64_MAX - b)) {
        return INT64_MAX;
    }
    return a + b;
}

/// 呈现模式的底层宽度（**实测** GCC/Clang/MSVC 均为 4 字节）。
/// ⚠ 这条断言是**故意**的：万一某个工具链给了别的宽度 ⇒ **响亮地编译失败**，
///   而不是让下面的字节提取悄悄读错（或越界读）。
static_assert(sizeof(XgPresentMode) == sizeof(uint32_t),
              "呈现模式的底层宽度必须是 4 字节（范围判定按 uint32 的对象表示提取）");

} // namespace

uint32_t XgPresent_RawMode(const XgPresentMode* mode) {
    /* ⚠ 只读**对象表示的字节**：memcpy 不产生"枚举 lvalue 的取值"⇒ 对越界位
     *   模式也安全（直接 `static_cast<uint32_t>(*mode)` 同样是取值 ⇒ 是 UB）。 */
    uint32_t raw = 0;
    std::memcpy(&raw, mode, sizeof(raw));
    return raw;
}

bool XgPresent_IsKnownMode(uint32_t raw) {
    /* 按**整数**比较（不做枚举 lvalue 的取值）⇒ 越界值可被 UB-free 地拒绝。 */
    return raw == static_cast<uint32_t>(XG_PRESENT_VSYNC) ||
           raw == static_cast<uint32_t>(XG_PRESENT_IMMEDIATE) ||
           raw == static_cast<uint32_t>(XG_PRESENT_MAILBOX) ||
           raw == static_cast<uint32_t>(XG_PRESENT_FIFO);
}

int64_t XgPresent_NormalizeNowNs(int64_t nowNs) {
    return (nowNs < 0) ? 0 : nowNs;
}

XgStatus XgPresent_Decide(const XgPresentInput* in, XgPresentDecision* out) {
    if (in == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 模式**只按字节读**：枚举 lvalue 的取值在越界值上本身就是 UB（见文件头）
     * ⇒ 这里既不做枚举比较、也不做枚举取值。 */
    const uint32_t rawMode = XgPresent_RawMode(&in->mode);
    if (!XgPresent_IsKnownMode(rawMode)) {
        return XG_BAD_PARAM;
    }
    if (in->intervalNs <= 0 || in->nowNs < 0) {
        return XG_BAD_PARAM;
    }
    if (in->hasLastPresent &&
        (in->lastPresentNs < 0 || in->lastPresentNs > in->nowNs)) {
        return XG_BAD_PARAM;  /* 时钟倒流：契约违例，不猜"当前时刻" */
    }

    XgPresentDecision dec;
    dec.present = true;
    dec.reason = XG_PRESENT_SKIP_NONE;
    dec.nextPresentNs = in->nowNs;
    dec.degraded = false;

    /* ① **无内容 ⇒ 不呈现**（"无变化时的跳帧"）：没有新东西可显示 ⇒ 不占刷新
     *    槽。⚠ 这一条**先于**间隔判定：跳过理由必须能区分"没东西可画"与"没到
     *    点"⇒ 否则统计里两种跳帧混成一类 ⇒ 排障时分不出来。
     *    ⚠ **首帧例外**（没有对齐锚点时仍必呈现）：沿用既有不变量"首帧必呈
     *    现"（丢弃首帧＝开局黑屏）⇒ 且首帧会把**目标清空**（窗口 resize 后
     *    目标重建 ⇒ 若首帧被跳过 ⇒ 旧像素会留在屏幕上）⇒ 首帧无论有无内容
     *    都呈现 ⇒ 此后才按"无内容 ⇒ 跳过"。
     *    ⚠ **锚点不动**：被跳过的帧**不排队、不累积**（07 篇 §6.5 的 2026-10-24
     *    裁定）⇒ 下一个有内容的帧仍然对齐到上一次**真实**呈现。 */
    if (in->hasLastPresent && !in->hasContent) {
        dec.present = false;
        dec.reason = XG_PRESENT_SKIP_NO_CHANGE;
        dec.nextPresentNs = saturatingAdd(in->lastPresentNs, in->intervalNs);
        *out = dec;
        return XG_OK;
    }

    if (rawMode == static_cast<uint32_t>(XG_PRESENT_VSYNC) ||
        rawMode == static_cast<uint32_t>(XG_PRESENT_FIFO)) {
        if (!in->hasVsync) {
            /* ② **无垂直同步能力 ⇒ 降级为「立即呈现」**（04 篇 §2：降级不是错误，
             *    且**绝不阻塞等待**——阻塞会卡死 UI 线程）⇒ 既不节流也不排队。
             *    ⚠ 若不降级而是照常按间隔跳过 ⇒ 在无 vsync 的平台（离屏 / 部分
             *    X11 / 无 compositor）上**静默把渲染循环限到 60 Hz** ⇒ 表现为
             *    "界面发黏"且无处可查 ⇒ 这正是"如实降级"要防的那件事。
             *    ⚠ 降级在出参里**可见**（degraded）⇒ 调用方据此记诊断。 */
            dec.degraded = true;
            dec.nextPresentNs = in->nowNs;
            *out = dec;
            return XG_OK;
        }
        if (in->hasLastPresent) {
            const int64_t elapsedNs = in->nowNs - in->lastPresentNs;
            if (elapsedNs < in->intervalNs) {
                /* 间隔未到 ⇒ 本次不呈现（FIFO 是排队，VSYNC 是丢弃）。 */
                dec.present = false;
                dec.reason = (rawMode == static_cast<uint32_t>(XG_PRESENT_FIFO))
                                 ? XG_PRESENT_SKIP_QUEUED
                                 : XG_PRESENT_SKIP_INTERVAL;
                dec.nextPresentNs = saturatingAdd(in->lastPresentNs, in->intervalNs);
                *out = dec;
                return XG_OK;
            }
        }
        /* 首帧必呈现（无对齐锚点）；此后每满一个间隔呈现一次。 */
        dec.nextPresentNs = saturatingAdd(in->nowNs, in->intervalNs);
    }
    /* IMMEDIATE / MAILBOX：恒呈现（不等 vsync / 提交后立即返回）。 */

    *out = dec;
    return XG_OK;
}

int64_t XgPresent_NowNs(void) {
    /* 纪元取"进程内首次调用"的时刻 ⇒ 读到的时长**必然非负且单调**：
     * steady_clock 的 time_since_epoch 纪元符号是**实现定义**的（Linux 是开机
     * 时刻，别处可能是负）⇒ 直接拿它当时刻源会把负值喂给决策（决策对时刻是严
     * 格的 ⇒ 负值 ⇒ XG_BAD_PARAM ⇒ 渲染通路停摆）⇒ 改用"进程内相对时长"。 */
    static const std::chrono::steady_clock::time_point epoch =
        std::chrono::steady_clock::now();
    const std::chrono::nanoseconds ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - epoch);
    return XgPresent_NormalizeNowNs(static_cast<int64_t>(ns.count()));
}
