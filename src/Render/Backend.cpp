/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Backend.cpp
 *  模块:   render（L4 渲染与合成） / backend（后端抽象、能力协商与呈现）
 *  职责:   渲染后端的能力位、呈现模式、设备丢失状态迁移与帧提交
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **设备丢失是状态迁移不是错误**：驱动更新、笔记本切换显卡、远程桌面
 *      会话变化都会导致设备丢失，这是必然事件。故 NotifyDeviceLost 让后端
 *      进入 LOST 状态并标记资源待重建，**命令流仍然有效**（它描述"要画什么"，
 *      与设备无关）；下一帧由 RebuildResources 统一重建（07 篇 §10）。
 *      **重建失败 ⇒ 降级到 CPU 光栅后端**：CPU 后端是保底后端，它没有 GPU
 *      资源可失效，故重建恒成功。GPU 后端接入时，重建失败必须返回
 *      XG_RENDER_BACKEND_LOST，让上层切到 CPU 后端（07 篇 §10.4）。
 *
 *      **能力位只增不减**：降级由诊断事件表达，**不撤销已声明能力**——否则
 *      上层缓存的"该后端支持 X"判断会在某帧突然失效，且无处可查。
 *      **后端表是固定容量的静态数组**：后端数量是"每屏一个"的量级（≤ 64），
 *      用固定数组 ⇒ **零堆分配、零泄漏、无需析构**。
 *      **呈现模式必须有读点**：改前 presentMode 只有写点没有读点 ⇒
 *      SetPresentMode 静默无效（设 IMMEDIATE 与设 VSYNC 行为完全相同）；现由
 *      纯函数 XgPresent_Decide（层内，07 篇 §6.5）判定"本次呈现还是跳过"，
 *      模式因此**真的生效**；时刻由层内时刻源注入 ⇒ 白盒测试可用假时钟逐帧
 *      断言（判据确定，不依赖真实时钟）。**模式的范围判定按字节**（公共面是
 *      纯 C ABI，C 侧可传任意整数；枚举 lvalue 的取值在越界值上本身就是 UB）
 *      ⇒ 越界模式被 UB-free 地拒绝 ⇒ **不会污染槽位**、不会毒化渲染通路。
 *
 *      **节奏由「模式 ＋ 显示器」决定，宿主没有帧率旋钮**：刷新间隔由**呈现
 *      环境**（显示器刷新率）推导（XgPresent_IntervalNsFromEnv），层内配置项
 *      **不再接受**宿主直给的间隔 ⇒ 配不出"限到 N FPS"的限流器（07 篇 §6.5
 *      明禁自造帧率限制器）⇒ 节奏只由呈现模式与显示器客观事实决定。
 *      **无垂直同步能力 ⇒ 如实降级**：决策层把"没有垂直同步"当作**输入**⇒
 *      VSYNC/FIFO 降级为立即呈现（绝不阻塞等待，04 篇 §2）⇒ **不是**静默的
 *      60 Hz 节流；降级**可见**：计数（degradedFrames）＋ 首次降级记诊断
 *      （诊断在**锁外**发 ⇒ 宿主回调再取锁不会自死锁）。
 *      **本帧无内容 ⇒ 跳帧**：空渲染图没有新东西可显示 ⇒ 不占刷新槽，且跳过
 *      理由与"未到间隔"**分列**（两种跳帧在统计里混成一类 ⇒ 排障时分不出）。
 *      **契约缺口（已登记）**：公共头 Backend.h **没有后端创建入口**，上层
 *      无法拿到 XgHandle 后端句柄。本文件提供内部入口 XgRenderBackend_Create
 *      （声明在 Render/Internal/Rasterizer.h），待主智能体裁定是否补公共 API。
 *------------------------------------------------------------------------------
 *  依赖:   core/diag、core/handle、core/status、core/thread、draw/rect、
 *          render/backend、render/paintcmd、render/present（层内）、
 *          render/rendergraph
 *  导出:   XgBackend_*、XgRenderBackend_Create/Destroy（内部）
 *  不变量: 能力位只增不减；提交后渲染图不可再修改；设备丢失后不得再提交该帧；
 *          跳过计数分列且 skippedNoChange ＋ skippedInterval 恒等于 skippedFrames；
 *          降级呈现恒伴随 degradedFrames 递增
 *  线程:   thread-affine（后端与 GPU 资源绑定渲染线程；跨线程访问返回
 *          XG_WRONG_THREAD）；后端表有互斥保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev3  呈现模式接入读点：SubmitFrame 走 XgPresent_Decide
 *                      （07 篇 §6.5）⇒ SetPresentMode 不再静默无效
 *      2026-10-24  rev4  SetPresentMode 的范围判定改按**字节**（补下界 ⇒ 负值
 *                      被拒 ⇒ 渲染通路不再被毒化）＋ 提交前时刻归一（负时刻不
 *                      再毒化渲染通路）
 *      2026-10-24  rev5  E0 补漏（W-P0）：`QueryCaps` 删除入口冗余 `*caps = 0u;`
 *                      （写在 `XG_PROPAGATE` 之前＝写在失败路径上；成功路径恒被
 *                      `*caps = slot->caps;` 覆盖 ⇒ 删除不改变成功语义）
 *      2026-10-24  rev6  E0 补漏第 5 处（W-P0B）：`QueryGpuTiming` 删除入口
 *                      `memset(out, 0, sizeof(*out));`（写在 `XG_PROPAGATE` 之前
 *                      ＝写在失败路径上 ⇒ 解析失败时出参已被清零）；该导出
 *                      **恒失败**（恒返回 `XG_UNSUPPORTED`，非 E1/E2 ⇒ 按 E0 通则）
 *                      ⇒ 整条路径都不写出参（依据：AGENTS §3.2 / 01 篇 §6）
 *      2026-10-24  rev7  E0 补漏第 6 处（W-P0B，验收员 W-V-C1 扫描器发现）：
 *                      `XgRenderBackend_Create` 删除入口 `*out = XG_HANDLE_NULL;`
 *                      （写在失败路径上 ⇒ 槽位耗尽返回 `XG_OVERFLOW` 时出参已被
 *                      清零）；该 `XG_OVERFLOW` **不是**容量语义 ⇒ E1 容量档
 *                      不适用 ⇒ 按 E0 通则：不写出参（依据：AGENTS §3.2 / 01 篇 §6）
 *      2026-10-25  rev8  帧调度接线（W-VSYNC）：呈现环境（垂直同步能力 ＋ 显示器
 *                      刷新率）进槽位 ⇒ 刷新间隔**由环境推导**（宿主不再能直给
 *                      间隔 ⇒ 配不出限流器，07 篇 §6.5）＋ 无垂直同步能力 ⇒
 *                      降级为立即呈现（计数 ＋ 锁外诊断，04 篇 §2）＋ 空渲染图
 *                      ⇒ 跳帧（跳过理由分列）＋ 统计补分类计数与下一可呈现时刻
 *============================================================================*/
#include "XGUI/Render/Backend.h"

#include <string.h>

#include <mutex>

#include "Render/Internal/Rasterizer.h"
#include "Render/Present/Internal/PresentBackend.h"
#include "Render/Present/Internal/PresentDecision.h"
#include "Render/Present/Internal/PresentEnv.h"

#include "XGUI/Core/Diag.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Thread.h"

namespace {

/// 渲染层对象的分区号（与场景图同段，便于诊断定位）。
constexpr uint32_t kRenderPartition = 1u;

/// 后端槽位总数（固定数组 ⇒ 零堆分配）。
constexpr uint32_t kMaxBackends = 64u;

/// 后端槽位（布局私有）。
struct XgBackendSlot {
    XgBackendCaps      caps;         ///< 能力位
    XgPresentMode      presentMode;  ///< 呈现模式
    XgDeviceLostReason lostReason;  ///< 设备丢失原因
    uint64_t           frameCounter; ///< 已提交帧数
    uint64_t           presentedFrames; ///< 已呈现帧数（呈现决策判定为"呈现"）
    uint64_t           skippedFrames;   ///< 已跳过帧数（呈现决策判定为"跳过"）
    uint64_t           skippedNoChange; ///< 其中：本帧无内容（空渲染图 ⇒ 不占刷新槽）
    uint64_t           skippedInterval; ///< 其中：未到刷新间隔
    uint64_t           degradedFrames;  ///< 因无垂直同步能力而降级呈现的帧数
    int64_t            lastPresentNs;   ///< 上一次呈现时刻（纳秒）
    int64_t            nextPresentNs;   ///< 下一次允许呈现的最早时刻（纳秒）
    int64_t            presentIntervalNs;///< 刷新间隔（纳秒；由呈现环境推导）
    XgPresentEnv       presentEnv;      ///< 呈现环境（垂直同步能力 ＋ 刷新率）
    XgPresentClockFn   presentClock;     ///< 呈现时刻源（空 ⇒ 缺省 steady_clock）
    void*              presentClockUser; ///< 呈现时刻源上下文
    XgThreadId         affinity;     ///< 亲和线程
    uint8_t            gen;          ///< 世代号
    bool               live;         ///< 槽位是否存活
    bool               lost;         ///< 是否处于设备丢失状态
    bool               hasPresented; ///< 是否已有呈现（对齐锚点是否已建立）
    bool               degradedNotified; ///< 降级诊断是否已发出（降级是状态，不是事件）
};

XgBackendSlot gBackends[kMaxBackends];
uint32_t      gBackendFree[kMaxBackends];
uint32_t      gBackendFreeCount = 0u;
std::mutex& backendMutex() {
    static std::mutex m;
    return m;
}

/// CPU 光栅后端的能力位。
/// ✅ 全部 29 种混合模式（CPU 精确合成）；✅ SDF/MSDF 文本（CPU 采样）；
/// ❌ MSAA（软件 AA 代替）、❌ LCD 文本（CPU 需 3 通道图集）、❌ GPU 时间戳、
/// ❌ 资源别名（CPU 无显存）、❌ tile 预算（CPU 无 tile 内存）。
constexpr XgBackendCaps kCpuRasterCaps =
    XG_BACKEND_CAP_BLEND_ALL | XG_BACKEND_CAP_BLEND_SEPARABLE | XG_BACKEND_CAP_NONSEPARABLE |
    XG_BACKEND_CAP_SDF_TEXT;

/// 由句柄解析后端槽位。
XgStatus resolveBackend(XgHandle handle, XgBackendSlot** out) {
    if (handle == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    if (XgHandle_AskPartition(handle) != kRenderPartition) {
        return XG_WRONG_PARTITION;
    }
    const uint32_t slot = XgHandle_AskSlot(handle);
    if (slot >= kMaxBackends) {
        return XG_STALE_HANDLE;
    }
    XgBackendSlot* backend = &gBackends[slot];
    if (!backend->live || backend->gen != XgHandle_AskGen(handle)) {
        return XG_STALE_HANDLE;
    }
    *out = backend;
    return XG_OK;
}

/// 提交一帧的**内部实现**（调用方已持锁）。
///
/// @param[in]     slot       后端槽位。
/// @param[in]     graph      渲染图。
/// @param[in]     target     目标区域（设备空间）。
/// @param[out]    outDegraded 置真表示"本次走了降级路径，调用方须在**锁外**记诊断"。
/// @return XgStatus 成功返回 XG_OK。
///
/// ⚠ **降级诊断必须出锁**：宿主注册的诊断回调可能回调 XGUI 接口（取同一把锁）⇒
///   持锁时发诊断 ⇒ 回调再取锁 ⇒ **自死锁** ⇒ 本函数只**置位**标志，由调用方在
///   锁释放后发诊断。
XgStatus submitFrameImpl(XgBackendSlot* slot, XgRenderGraph* graph, const XgRectI* target,
                          bool* outDegraded) {
    if (slot->lost) {
        /* 设备丢失：不是崩溃，是状态迁移（07 篇 §10.1）。 */
        (void)XgDiag_Emit(XG_DIAG_FATAL, XG_RENDER_BACKEND_LOST,
                          "backend: device lost, frame not submitted", __FILE__, __LINE__);
        return XG_RENDER_BACKEND_LOST;
    }
    if (target->size.width <= 0 || target->size.height <= 0) {
        return XG_RENDER_NO_TARGET;
    }
    /* CPU 光栅后端的"提交"是把已经画进目标位图的那一帧交给呈现通道：
     * 光栅本身由 XgCpuRaster_Rasterize 完成（同一份命令流，GPU 后端则在此
     * 之后编码并提交命令缓冲）。 */
    ++slot->frameCounter;

    /* 本帧**有无内容**：命令总数为 0 ⇒ 这一帧什么也没画 ⇒ 没有新东西可显示 ⇒
     * 不占刷新槽（"无变化时的跳帧"）⇒ 由决策层把跳过理由记成"无变化"（与
     * "未到间隔"分列）。
     * ⚠ **不能用 pass 数**：XgRenderGraph_Build 总会开一个 SCENE pass ⇒ pass
     *   数恒 >= 1 ⇒ 用它判"有无内容"**恒为有内容** ⇒ 判据无牙。 */
    uint32_t cmdCount = 0u;
    XG_PROPAGATE(XgRender_AskGraphCommandCount(graph, &cmdCount));

    /* 呈现决策（07 篇 §6.5）：呈现模式 ＋ 当前时刻 ＋ 上次呈现时刻 ＋ 刷新间隔
     * ＋ 本帧有无内容 ＋ 有无垂直同步能力 ⇒ 呈现/跳过。**这是呈现模式的唯一读
     * 点** ⇒ SetPresentMode 从此真的生效（改前该字段只有写点 ⇒ 设 IMMEDIATE
     * 与设 VSYNC 行为完全相同）。决策是纯函数：时刻由层内时刻源注入（缺省
     * steady_clock；白盒测试注入假时钟 ⇒ 判据确定，不依赖真实时钟）。 */
    XgPresentInput pin;
    pin.mode = slot->presentMode;
    /* 时刻**先归一再进决策**（负时刻 ⇒ 0）：决策层对时刻是严格的（nowNs < 0 ⇒
     * XG_BAD_PARAM）⇒ 缺省时钟或注入的时刻源若给出负值，提交就会一路红到渲染
     * 循环 ⇒ **通路被毒化** ⇒ 归一在进入决策之前做（纯函数、可白盒断言）。 */
    pin.nowNs = XgPresent_NormalizeNowNs(
        (slot->presentClock != nullptr) ? slot->presentClock(slot->presentClockUser)
                                        : XgPresent_NowNs());
    pin.lastPresentNs = slot->lastPresentNs;
    pin.intervalNs = slot->presentIntervalNs;
    pin.hasLastPresent = slot->hasPresented;
    pin.hasContent = (cmdCount > 0u);
    pin.hasVsync = slot->presentEnv.hasVsync;

    XgPresentDecision decision;
    XG_PROPAGATE(XgPresent_Decide(&pin, &decision));
    slot->nextPresentNs = decision.nextPresentNs;
    if (!decision.present) {
        /* 跳过不是错误：本次不呈现（帧已提交，等下一个刷新槽）。 */
        ++slot->skippedFrames;
        if (decision.reason == XG_PRESENT_SKIP_NO_CHANGE) {
            ++slot->skippedNoChange;
        } else {
            ++slot->skippedInterval;
        }
        return XG_OK;
    }
    if (decision.degraded) {
        /* 降级**可见**：计数 ＋ （首次）诊断 ⇒ 不是静默的 60 Hz 节流。 */
        ++slot->degradedFrames;
        if (!slot->degradedNotified) {
            slot->degradedNotified = true;
            *outDegraded = true;
        }
    }
    ++slot->presentedFrames;
    slot->lastPresentNs = pin.nowNs;
    slot->hasPresented = true;
    return XG_OK;
}

} // namespace

XgStatus XgRenderBackend_Create(XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(backendMutex());
    uint32_t slot = 0u;
    if (gBackendFreeCount > 0u) {
        slot = gBackendFree[--gBackendFreeCount];
    } else {
        for (uint32_t i = 0u; i < kMaxBackends; ++i) {
            if (!gBackends[i].live) {
                slot = i;
                break;
            }
        }
        if (slot == 0u && gBackends[0].live) {
            /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则）：本路径的
             *   失败码是 `XG_OVERFLOW`，但它**不是**容量语义（不是"缓冲不足，
             *   要多少"）⇒ **E1 容量档不适用** ⇒ 按 E0 通则：**不写**出参。
             *   入口原有的 `*out = XG_HANDLE_NULL;` 写在失败路径上 ⇒ 槽位耗尽时
             *   调用方的出参已被清零（拿不到"失败前它自己写的值"）⇒ 违反 E0；
             *   且它**纯冗余**——成功路径恒由末尾的 `*out = XgHandle_Make(...)`
             *   覆盖 ⇒ 直接删除（成功语义不变，失败语义由"写"改为"不写"）。 */
            return XG_OVERFLOW;  /* 槽位耗尽 */
        }
    }
    XgBackendSlot* backend = &gBackends[slot];
    const uint8_t oldGen = backend->gen;
    memset(backend, 0, sizeof(*backend));
    backend->gen = (oldGen == 0u) ? 1u : static_cast<uint8_t>(oldGen + 1u);
    backend->live = true;
    backend->lost = false;
    backend->caps = kCpuRasterCaps;
    backend->presentMode = XG_PRESENT_VSYNC;
    /* 呈现环境：默认取**平台事实**（垂直同步能力 ＋ 显示器刷新率）⇒ 节奏由
     * 「模式 ＋ 显示器」共同决定，宿主**没有**"限到 N FPS"的旋钮（07 篇 §6.5
     * 明禁自造帧率限制器）⇒ 刷新间隔由环境**推导**，不直给。 */
    XgPresentEnv env;
    memset(&env, 0, sizeof(env));
    if (XgPresentEnv_QueryPlatform(&env) != XG_OK) {
        /* 平台查询失败（当前只可能是空指针 ⇒ 不可达）⇒ 退回最保守环境：无垂直
         * 同步能力 ＋ 刷新率未知 ⇒ 决策据此降级为立即呈现（**不静默节流**）。 */
        env.hasVsync = false;
        env.refreshHz = 0.0f;
        env.source = XG_PRESENT_ENV_SOURCE_PLATFORM;
    }
    backend->presentEnv = env;
    backend->presentIntervalNs = XgPresent_IntervalNsFromEnv(&backend->presentEnv);
    backend->lostReason = XG_DEVICE_LOST_NONE;
    backend->affinity = XgThread_Current();
    *out = XgHandle_Make(slot, backend->gen, kRenderPartition);
    return XG_OK;
}

XgStatus XgRenderBackend_Destroy(XgHandle backend) {
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    const uint32_t index = static_cast<uint32_t>(slot - gBackends);
    slot->live = false;
    if (gBackendFreeCount < kMaxBackends) {
        gBackendFree[gBackendFreeCount] = index;
        ++gBackendFreeCount;
    }
    return XG_OK;
}

XgStatus XgBackend_QueryCaps(XgHandle backend, XgBackendCaps* caps) {
    if (caps == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则）：入口的
     *   `*caps = 0u;` 写在 `XG_PROPAGATE` **之前** ⇒ 解析失败时出参已被置 0
     *   （调用方拿不到"失败前它自己写的值"）；且它**纯冗余**——成功路径恒由
     *   下一行 `*caps = slot->caps;` 覆盖 ⇒ 直接删除。 */
    *caps = slot->caps;
    return XG_OK;
}

XgStatus XgBackend_SubmitFrame(XgHandle backend, XgRenderGraph* graph, const XgRectI* target) {
    if (graph == nullptr || target == nullptr) {
        return XG_BAD_PARAM;
    }
    bool degraded = false;
    XgStatus status = XG_OK;
    {
        std::lock_guard<std::mutex> lock(backendMutex());
        XgBackendSlot* slot = nullptr;
        status = resolveBackend(backend, &slot);
        if (status == XG_OK) {
            status = XgThread_AssertAffinity(slot->affinity);
        }
        if (status == XG_OK) {
            status = submitFrameImpl(slot, graph, target, &degraded);
        }
    }
    /* ★ 降级诊断在**锁外**发：宿主注册的诊断回调可能回调 XGUI 接口（取同一把
     *   锁）⇒ 持锁时发诊断 ⇒ 回调再取锁 ⇒ **自死锁** ⇒ 提交路径只置位标志，
     *   诊断由这里在锁释放之后发出（07 篇 §6.1：每次降级记 XgDiag）。 */
    if (degraded) {
        (void)XgDiag_Emit(XG_DIAG_WARN, XG_PLATFORM_VSYNC_UNAVAILABLE,
                          "present: no vsync capability; vsync mode degraded to immediate present",
                          __FILE__, __LINE__);
    }
    return status;
}

XgStatus XgBackend_SetPresentMode(XgHandle backend, XgPresentMode mode) {
    /* 范围判定**按字节**做（与呈现决策层同一条规则 ⇒ XgPresent_RawMode +
     * XgPresent_IsKnownMode）：
     *   ⚠ 旧写法 `if (mode > XG_PRESENT_FIFO)` 有两个缺陷：
     *     ① **漏下界** ⇒ 负值被接受（rc=XG_OK）⇒ 槽位被写进一个越界模式 ⇒
     *        此后**每一次** XgBackend_SubmitFrame 都被决策层拒绝（XG_BAD_PARAM）
     *        ⇒ **渲染通路永久毒化**，且调用方无从恢复（除非重设合法模式）；
     *     ② **枚举 lvalue 的取值在越界值上本身就是 UB**（C++ [basic.lval]）⇒
     *        越界值经由公共面（C 侧可传任意整数）进来即 UB。
     *   ⇒ 改成"取字节 → 按整数比"，下界与上界**一起**判掉，且全程 UB-free。 */
    const uint32_t rawMode = XgPresent_RawMode(&mode);
    if (!XgPresent_IsKnownMode(rawMode)) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    XG_PROPAGATE(XgThread_AssertAffinity(slot->affinity));
    slot->presentMode = mode;
    return XG_OK;
}

/* ── 呈现策略的层内入口（PresentBackend.h）──────────────────────────────── */

XgStatus XgRenderPresent_Configure(XgHandle backend, const XgPresentConfig* cfg) {
    if (cfg == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    XG_PROPAGATE(XgThread_AssertAffinity(slot->affinity));
    slot->presentClock = cfg->clock;
    slot->presentClockUser = cfg->clockUser;
    /* 环境变了 ⇒ 刷新间隔**重新推导**（层内不再有"宿主直给间隔"的旋钮 ⇒ 宿主
     * 配不出"限到 N FPS"的限流器，07 篇 §6.5 明禁）。 */
    slot->presentEnv = cfg->env;
    slot->presentIntervalNs = XgPresent_IntervalNsFromEnv(&cfg->env);
    /* 配置变了 ⇒ 旧的对齐锚点与新间隔不自洽 ⇒ 作废（下次提交必呈现）。 */
    slot->hasPresented = false;
    slot->lastPresentNs = 0;
    slot->nextPresentNs = 0;
    /* 降级是**状态**不是事件 ⇒ 环境一变就允许再报一次降级诊断。 */
    slot->degradedNotified = false;
    return XG_OK;
}

XgStatus XgRenderPresent_AskStats(XgHandle backend, XgPresentStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    XG_PROPAGATE(XgThread_AssertAffinity(slot->affinity));
    /* 失败不写出参：上面任何一步失败都在写 *out 之前返回。 */
    out->presentedFrames = slot->presentedFrames;
    out->skippedFrames = slot->skippedFrames;
    out->skippedNoChange = slot->skippedNoChange;
    out->skippedInterval = slot->skippedInterval;
    out->degradedFrames = slot->degradedFrames;
    out->lastPresentNs = slot->lastPresentNs;
    out->nextPresentNs = slot->nextPresentNs;
    out->hasLastPresent = slot->hasPresented;
    return XG_OK;
}

XgStatus XgBackend_RebuildResources(XgHandle backend) {
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    XG_PROPAGATE(XgThread_AssertAffinity(slot->affinity));
    if (!slot->lost) {
        return XG_OK;  /* 未丢失 ⇒ 无待重建资源 */
    }
    /* CPU 光栅后端没有 GPU 资源可失效 ⇒ 重建恒成功。GPU 后端接入时，此处
     * 重建失败必须返回 XG_RENDER_BACKEND_LOST，让上层降级到 CPU 后端。 */
    slot->lost = false;
    slot->lostReason = XG_DEVICE_LOST_NONE;
    return XG_OK;
}

XgStatus XgBackend_QueryGpuTiming(XgHandle backend, XgGpuTiming* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    XG_PROPAGATE(XgThread_AssertAffinity(slot->affinity));
    /* CPU 后端没有 GPU 时间戳 ⇒ MILD 级"能力缺失"，调用方应据此跳过
     * （**不得**用 CPU 等待阻塞渲染线程来"凑"一个计时）。
     *
     * ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6 的 E0 通则）：入口原有的
     *   `memset(out, 0, sizeof(*out));` 写在 `XG_PROPAGATE` **之前** ⇒ 解析失败
     *   （句柄悬空/分区不符/空句柄）时出参已被清零 ⇒ 调用方拿不到"失败前它自己
     *   写的值"⇒ 违反 E0。该 `memset` 还是"假装干净"的写法：它恰好会**掩盖**
     *   调用方"失败后读了未初始化出参"的缺陷 ⇒ 直接删除。
     *   本导出**恒失败**（CPU 光栅后端无 GPU 时间戳 ⇒ 末尾恒返回
     *   `XG_UNSUPPORTED`，且 `XG_UNSUPPORTED` 既非 E1（容量）也非 E2（诊断载荷）
     *   ⇒ 按通则 E0 处理）⇒ **整条路径都不写出参**（成功路径本就不存在，
     *   不凭空造一个）。GPU 后端接入时，成功路径必须由该分支自行写出计时值。 */
    return XG_UNSUPPORTED;
}

XgStatus XgBackend_NotifyDeviceLost(XgHandle backend, XgDeviceLostReason reason) {
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    XG_PROPAGATE(XgThread_AssertAffinity(slot->affinity));
    if (reason > XG_DEVICE_LOST_UNKNOWN) {
        return XG_BAD_PARAM;
    }
    slot->lost = true;
    slot->lostReason = reason;
    /* 设备丢失记 FATAL 诊断：让宿主知道"这帧没画出来"，但内核状态本身没坏
     *（11 篇 §5.2）。 */
    (void)XgDiag_Emit(XG_DIAG_FATAL, XG_RENDER_BACKEND_LOST,
                      "backend: device lost, resources marked for rebuild", __FILE__, __LINE__);
    return XG_OK;
}
