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
 *
 *      **契约缺口（已登记）**：公共头 Backend.h **没有后端创建入口**，上层
 *      无法拿到 XgHandle 后端句柄。本文件提供内部入口 XgRenderBackend_Create
 *      （声明在 Render/Internal/Rasterizer.h），待主智能体裁定是否补公共 API。
 *------------------------------------------------------------------------------
 *  依赖:   core/diag、core/handle、core/status、core/thread、draw/rect、
 *          render/backend、render/paintcmd、render/rendergraph
 *  导出:   XgBackend_*、XgRenderBackend_Create/Destroy（内部）
 *  不变量: 能力位只增不减；提交后渲染图不可再修改；设备丢失后不得再提交该帧
 *  线程:   thread-affine（后端与 GPU 资源绑定渲染线程；跨线程访问返回
 *          XG_WRONG_THREAD）；后端表有互斥保护
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L4 渲染层真实实现）
 *      2026-10-23  rev2  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "XGUI/Render/Backend.h"

#include <string.h>

#include <mutex>

#include "Render/Internal/Rasterizer.h"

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
    XgThreadId         affinity;     ///< 亲和线程
    uint8_t            gen;          ///< 世代号
    bool               live;         ///< 槽位是否存活
    bool               lost;         ///< 是否处于设备丢失状态
};

XgBackendSlot gBackends[kMaxBackends];
uint32_t      gBackendFree[kMaxBackends];
uint32_t      gBackendFreeCount = 0u;
std::mutex    gBackendMutex;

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

} // namespace

XgStatus XgRenderBackend_Create(XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = XG_HANDLE_NULL;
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
    *caps = 0u;
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    *caps = slot->caps;
    return XG_OK;
}

XgStatus XgBackend_SubmitFrame(XgHandle backend, XgRenderGraph* graph, const XgRectI* target) {
    if (graph == nullptr || target == nullptr) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    XG_PROPAGATE(XgThread_AssertAffinity(slot->affinity));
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
    return XG_OK;
}

XgStatus XgBackend_SetPresentMode(XgHandle backend, XgPresentMode mode) {
    if (mode > XG_PRESENT_FIFO) {
        return XG_BAD_PARAM;
    }
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    XG_PROPAGATE(XgThread_AssertAffinity(slot->affinity));
    slot->presentMode = mode;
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
    memset(out, 0, sizeof(*out));
    std::lock_guard<std::mutex> lock(backendMutex());
    XgBackendSlot* slot = nullptr;
    XG_PROPAGATE(resolveBackend(backend, &slot));
    XG_PROPAGATE(XgThread_AssertAffinity(slot->affinity));
    /* CPU 后端没有 GPU 时间戳 ⇒ MILD 级"能力缺失"，调用方应据此跳过
     * （**不得**用 CPU 等待阻塞渲染线程来"凑"一个计时）。 */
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
