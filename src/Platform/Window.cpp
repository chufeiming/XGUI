/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Window.cpp
 *  模块:   platform（L1 平台抽象） / window（顶层窗口）
 *  职责:   窗口句柄表、创建/销毁/显隐、标题与几何、状态位与原生句柄查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **状态位只有一份来源**（04 篇 §4.2）：内核持语义位（LOST/FOCUSED）、平台持
 *      事实位（VISIBLE/MINIMIZED/…），公共面状态一律由 `mergedState` 合并（平台位
 *      优先、内核镜像兜底），`XgWindow_AskState` 与 `XgWindow_AskInfo` 共用它 ⇒ 两
 *      个出口不会给出两个"状态"；内核那份映射位只是镜像，只由平台事实写入、仅在平
 *      台问不到状态时对外。几何/标题/状态位/逻辑父子是内核语义（内核为公共面唯一
 *      权威）；后端只把"映射/解除映射/改几何"落到自己的窗口系统
 *      （Win32/X11/Wayland）并回读"实际结果" ⇒ `AskBounds` 返回平台实际几何（公共
 *      头：与 SetBounds 的请求可能不同）；后端持有平台侧窗口对象（离屏后端 = 离屏
 *      绘制目标 + 平台侧标题 + 平台侧映射状态），内核把"请求"下发给它；后端钩子留位
 *      （原生句柄字段 + 私有 `XgI_WindowMarkLost`）。
 *
 *      **窗口丢失是状态迁移，不是错误**（公共头硬约定）：平台销毁后句柄仍可查
 *      （AskState/AskTitle/AskBounds 照常工作），但改变平台状态的操作
 *      （Show/Hide/SetTitle/SetBounds/Destroy）一律返回 XG_PLATFORM_WINDOW_LOST，
 *      且不可逆（不复刻 Qt 的"复活"路径），丢失时即释放平台侧对象。无窗口后端时
 *      窗口是"虚拟窗口"——唯一后端是离屏后端、不创建真实平台窗口，故 L1 仍能创建
 *      窗口对象（状态机完整可用），但 `XgWindow_AskNativeHandle` 如实返回
 *      XG_UNSUPPORTED（绝不返回伪指针），宿主可据能力位（不发布
 *      `XG_PLATFORM_CAP_WINDOW_NATIVE`）事先知道"这个平台没有真实窗口"。其余 op
 *      走"后端优先、内核兜底"（op 缺席或报 XG_UNSUPPORTED ⇒ 内置实现兜底；其它
 *      错误码 ⇒ 如实上报且内核状态不变，不留半成功窗口），⚠ 例外：Show 不兜底而是
 *      如实拒绝（批次 3 冻结：XG_UNSUPPORTED 是 `XgWindow_Show` 的合法返回码 ⇒ 后端
 *      没有 show 能力时返回 XG_UNSUPPORTED，而非 XG_OK + 不可见）。
 *
 *      **句柄空间由分区闸门保证**（11 篇 §6.4）：窗口表单开分区 6
 *      （`kWindowPartition`）⇒ 跨类误传（把表面句柄当窗口句柄）在解引用第一步即被
 *      拦下 ⇒ XG_STALE_HANDLE，假命中不可能，不需要额外槽位基址；父窗口按真句柄
 *      解析（公共头 rev2 起 `parent` 是 64 位 `XgHandle`，用 32 位存会静默截断 ⇒
 *      父句柄变成别的窗口；分区 + 世代号 + 线程亲和三重校验，`XG_HANDLE_NULL` =
 *      顶层窗口）。标题权威是内核副本（`AskTitle` 读内核副本；两份副本分叉（分配
 *      失败路径）时公共 API 不该给两个标题；后端 `windowAskTitle` 是白盒查询口）。
 *      逻辑父子 ≠ 平台父子（父是模态/关联关系，三平台语义不同，公共头已声明"不
 *      支持平台父子窗口"），父销毁 ⇒ 逻辑子窗口一并销毁（子不可 outlive 父），
 *      销毁用显式工作表（禁递归）。枚举只含"存活"者（LOST 不计入 `AskCount`，
 *      也不在 `AskInfo` 下标空间里）。窗口句柄表是进程级唯一对象表（与 Core 同
 *      性质）：世代号/线程亲和/槽位回收都在这里裁决 ⇒ "静态全局可变状态"规则的
 *      登记例外（17 篇 §编码规范 / 23 篇台账）。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/{surfaceimpl,backend}、core/status、core/handle、core/thread、core/mem
 *  导出:   XgWindow_Create/Destroy/Show/Hide/SetTitle/AskTitle/SetBounds/
 *          AskBounds/AskState/AskNativeHandle/AskCount/AskInfo
 *  不变量: LOST 与 VISIBLE 互斥；宽高非负；子窗口不 outlive 父窗口；
 *          标题字节数 <= 65536；窗口表独占分区 6
 *  线程:   ctx-confined（窗口属创建它的线程；跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L1 平台抽象真实实现：窗口层）
 *      2026-10-21  rev2  对齐负责人冻结：parent 改真句柄、表单开分区 6、枚举提到公共面
 *      2026-10-22  rev3  接入后端 vtable：窗口 op 下发/回收；状态位按"内核持 LOST/FOCUSED、后端持映射位"合并
 *      2026-10-22  rev4  状态位只有一份来源：合并收进 `mergedState`，AskState 与 AskInfo 共用
 *                      （P-5/P-7）；Show 回读平台位再决定可见（P-6）；窗口丢失释放平台侧对象（P-11）
 *      2026-10-23  rev5  Show 在后端没有 show 能力时返回 XG_UNSUPPORTED（批次 3 裁决 2）
 *      2026-10-24  rev6  E0：快照出参写落到合并成功之后
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Platform/Window.h"

namespace {

constexpr uint32_t kInitialCapacity = 8u;
constexpr uint8_t  kMaxGen = 255u;

/* 标题长度上限（防炸弹输入；公共头未给上限常量，无法新增公共面 ⇒ 内部上限） */
constexpr int32_t kMaxTitleBytes = 65536;

/* 窗口标志位全集（公共头 XG_WINDOW_FLAG_*） */
constexpr uint32_t kAllFlags = XG_WINDOW_FLAG_RESIZABLE | XG_WINDOW_FLAG_NO_DECOR |
                               XG_WINDOW_FLAG_NO_TASKBAR | XG_WINDOW_FLAG_TOOL_WINDOW |
                               XG_WINDOW_FLAG_TRANSPARENT | XG_WINDOW_FLAG_FULLSCREEN |
                               XG_WINDOW_FLAG_KEEP_ON_TOP | XG_WINDOW_FLAG_TRANSIENT |
                               XG_WINDOW_FLAG_MODAL | XG_WINDOW_FLAG_ACCEPT_FOCUS;

/* 表面格式位全集（公共头 XG_SURFACE_FORMAT_*） */
constexpr uint32_t kAllFormats = XG_SURFACE_FORMAT_R8G8B8A8 | XG_SURFACE_FORMAT_B8G8R8A8 |
                                 XG_SURFACE_FORMAT_R16G16B16A16 | XG_SURFACE_FORMAT_SRGB |
                                 XG_SURFACE_FORMAT_DEPTH24 | XG_SURFACE_FORMAT_STENCIL8 |
                                 XG_SURFACE_FORMAT_MSAA4;

/* ── 状态位的分域（**状态位只有一份来源**） ──────────────────────────────────
 * 内核语义位（LOST/FOCUSED）：内核是唯一权威 ⇒ 恒由内核持有。
 * 平台事实位（VISIBLE/MINIMIZED/MAXIMIZED/FULLSCREEN/OBSCURED）：平台是唯一
 * 权威 ⇒ 公共面读到的值取自**平台**；平台问不到时（op 缺席或报 UNSUPPORTED）
 * 才回落到内核那份**镜像**（镜像只由平台事实写入 ⇒ 永不与平台矛盾）。
 * ---------------------------------------------------------------------- */
constexpr uint32_t kKernelStateBits = XG_WINDOW_STATE_LOST | XG_WINDOW_STATE_FOCUSED;
constexpr uint32_t kPlatformStateBits = XG_WINDOW_STATE_VISIBLE | XG_WINDOW_STATE_MINIMIZED |
                                        XG_WINDOW_STATE_MAXIMIZED | XG_WINDOW_STATE_FULLSCREEN |
                                        XG_WINDOW_STATE_OBSCURED;

/* ── 窗口槽位 ───────────────────────────────────────────────────────────── */
struct WindowSlot {
    XgHandle    handle;        ///< 本槽位的句柄（slot+gen+分区）
    uint32_t    flags;         ///< 窗口标志位
    uint32_t    state;         ///< 状态位（XG_WINDOW_STATE_*）
    uint32_t    surfaceFormat; ///< 期望的表面格式位
    int32_t     x;             ///< 左（逻辑像素）
    int32_t     y;             ///< 上（逻辑像素）
    int32_t     width;         ///< 宽（逻辑像素）
    int32_t     height;        ///< 高（逻辑像素）
    XgHandle    parent;        ///< 逻辑父窗口（空 = 顶层）
    XgHandle    firstChild;    ///< 逻辑子窗口链表头
    XgHandle    nextSibling;   ///< 同级链表下一个
    char*       title;         ///< 标题（owned：内核拷贝，调用方不得释放）
    int32_t     titleBytes;    ///< 标题字节数（不含结尾 NUL）
    const void* native;        ///< 平台原生句柄（borrowed；无窗口后端时为空）
    void*       backendObj;    ///< 平台侧窗口对象（owned：后端创建/销毁；可为空）
    uint8_t     gen;           ///< 世代号（防 ABA）
    bool        used;          ///< 槽位是否在用
    bool        doomed;        ///< 是否待销毁（销毁工作表标记）
    XgThreadId  owner;         ///< 归属线程（ctx-confined）
};

/* ── 句柄表 ─────────────────────────────────────────────────────────────── */
struct WindowTable {
    WindowSlot* slots;
    uint32_t    capacity;
    uint32_t    highWater;
};

WindowTable gWindows = {nullptr, 0u, 0u};

/* ── 后端派发（04 篇 §4.2 的 vtable；op 缺席 = 本平台不提供该能力） ────────
 * 统一规则：**后端优先，内核兜底**——后端报 `XG_UNSUPPORTED`（本平台做不到）
 * 或该 op 缺席 ⇒ 交由内核的内置实现；后端报其它错误码 ⇒ 如实上报，内核状态
 * 不变（不留半成功的窗口）。
 * ---------------------------------------------------------------------- */

/* 当前后端的操作表（平台未初始化时为空指针） */
const XgBackendOps* backendOps(void) {
    return XgI_PlatformOps();
}

/* 平台实例指针（平台未初始化时为空指针） */
void* backendInstance(void) {
    return XgI_PlatformBackend();
}

/* 该窗口是否持有平台侧对象（没有 ⇒ 后端 op 无从谈起） */
bool hasBackendObj(const WindowSlot* slot) {
    return slot->backendObj != nullptr;
}

/* 释放平台侧窗口对象（销毁路径用；幂等） */
void destroyBackendWindow(WindowSlot* slot) {
    if (slot == nullptr || slot->backendObj == nullptr) {
        return;
    }
    const XgBackendOps* ops = backendOps();
    if (ops != nullptr && ops->windowDestroy != nullptr) {
        ops->windowDestroy(backendInstance(), slot->backendObj);
    }
    slot->backendObj = nullptr;
}

/* 下发"显示"（平台侧映射） */
XgStatus dispatchShow(WindowSlot* slot, uint32_t flags) {
    const XgBackendOps* ops = backendOps();
    if (ops == nullptr || ops->windowShow == nullptr || !hasBackendObj(slot)) {
        return XG_UNSUPPORTED;
    }
    return ops->windowShow(backendInstance(), slot->backendObj, flags);
}

/* 下发"隐藏"（平台侧解除映射） */
XgStatus dispatchHide(WindowSlot* slot) {
    const XgBackendOps* ops = backendOps();
    if (ops == nullptr || ops->windowHide == nullptr || !hasBackendObj(slot)) {
        return XG_UNSUPPORTED;
    }
    return ops->windowHide(backendInstance(), slot->backendObj);
}

/* 下发"设置标题"（平台侧标题栏文本；离屏后端无标题栏 ⇒ 空操作） */
XgStatus dispatchSetTitle(WindowSlot* slot, const char* utf8) {
    const XgBackendOps* ops = backendOps();
    if (ops == nullptr || ops->windowSetTitle == nullptr || !hasBackendObj(slot)) {
        return XG_UNSUPPORTED;
    }
    return ops->windowSetTitle(backendInstance(), slot->backendObj, utf8);
}

/* 下发"设置几何"（平台侧落到自己的窗口系统） */
XgStatus dispatchSetBounds(WindowSlot* slot, int32_t x, int32_t y, int32_t width, int32_t height) {
    const XgBackendOps* ops = backendOps();
    if (ops == nullptr || ops->windowSetBounds == nullptr || !hasBackendObj(slot)) {
        return XG_UNSUPPORTED;
    }
    return ops->windowSetBounds(backendInstance(), slot->backendObj, x, y, width, height);
}

/* 读平台侧的**实际**几何（公共头：AskBounds 返回平台实际几何） */
XgStatus dispatchAskBounds(const WindowSlot* slot, int32_t* x, int32_t* y, int32_t* width,
                           int32_t* height) {
    const XgBackendOps* ops = backendOps();
    if (ops == nullptr || ops->windowAskBounds == nullptr || !hasBackendObj(slot)) {
        return XG_UNSUPPORTED;
    }
    return ops->windowAskBounds(backendInstance(), slot->backendObj, x, y, width, height);
}

/* 读平台侧的映射状态位 */
XgStatus dispatchAskState(const WindowSlot* slot, uint32_t* state) {
    const XgBackendOps* ops = backendOps();
    if (ops == nullptr || ops->windowAskState == nullptr || !hasBackendObj(slot)) {
        return XG_UNSUPPORTED;
    }
    return ops->windowAskState(backendInstance(), slot->backendObj, state);
}

/* 读平台原生窗口句柄（离屏后端恒报 XG_UNSUPPORTED ⇒ 绝不写伪指针） */
XgStatus dispatchAskNative(const WindowSlot* slot, const void** out) {
    const XgBackendOps* ops = backendOps();
    if (ops == nullptr || ops->windowAskNative == nullptr || !hasBackendObj(slot)) {
        return XG_UNSUPPORTED;
    }
    return ops->windowAskNative(backendInstance(), slot->backendObj, out);
}

/* 扩容（失败时旧表保持有效） */
XgStatus ensureCapacity(uint32_t need) {
    if (need <= gWindows.capacity) {
        return XG_OK;
    }
    uint32_t cap = gWindows.capacity == 0u ? kInitialCapacity : gWindows.capacity;
    while (cap < need) {
        cap *= 2u;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Realloc(gWindows.slots,
                                       sizeof(WindowSlot) * static_cast<size_t>(cap), &mem);
    if (st != XG_OK) {
        return st;
    }
    memset(static_cast<char*>(mem) +
               sizeof(WindowSlot) * static_cast<size_t>(gWindows.capacity),
           0, sizeof(WindowSlot) * static_cast<size_t>(cap - gWindows.capacity));
    gWindows.slots = static_cast<WindowSlot*>(mem);
    gWindows.capacity = cap;
    return XG_OK;
}

/* 按句柄找槽位（分区 + 世代号双重校验：防 ABA 与跨类误传） */
WindowSlot* findSlot(XgHandle handle) {
    if (XgHandle_IsNull(handle)) {
        return nullptr;
    }
    if (XgHandle_AskPartition(handle) != kWindowPartition) {
        return nullptr;  /* 分区闸门：表面/控件等其它表的句柄在此被拦下 */
    }
    const uint32_t index = XgHandle_AskSlot(handle);
    if (index >= gWindows.capacity) {
        return nullptr;
    }
    WindowSlot* slot = &gWindows.slots[index];
    if (!slot->used || slot->gen != XgHandle_AskGen(handle)) {
        return nullptr;
    }
    return slot;
}

/* 解析句柄：存在性 + 世代号 + 线程亲和 */
XgStatus resolve(XgHandle handle, WindowSlot** out) {
    WindowSlot* slot = findSlot(handle);
    if (slot == nullptr) {
        return XG_STALE_HANDLE;
    }
    const XgStatus affinity = XgThread_AssertAffinity(slot->owner);
    if (affinity != XG_OK) {
        return affinity;
    }
    *out = slot;
    return XG_OK;
}

/* 分配槽位（世代号饱和的槽位不再复用：防 ABA 回绕） */
XgStatus allocSlot(WindowSlot** outSlot, XgHandle* outHandle) {
    uint32_t index = gWindows.highWater;
    for (uint32_t i = 0; i < gWindows.highWater; ++i) {
        if (!gWindows.slots[i].used && gWindows.slots[i].gen < kMaxGen) {
            index = i;
            break;
        }
    }
    if (index == gWindows.highWater) {
        const XgStatus st = ensureCapacity(index + 1u);
        if (st != XG_OK) {
            return st;
        }
        gWindows.highWater = index + 1u;
    }
    WindowSlot* slot = &gWindows.slots[index];
    slot->gen = static_cast<uint8_t>(slot->gen + 1u);
    slot->used = true;
    slot->doomed = false;
    slot->owner = XgThread_Current();
    slot->handle = XgHandle_Make(index, slot->gen, kWindowPartition);
    *outSlot = slot;
    *outHandle = slot->handle;
    return XG_OK;
}

/* 释放槽位内容（世代号保留：下次复用时递增 ⇒ 旧句柄必然失配） */
void releaseSlot(WindowSlot* slot) {
    if (slot == nullptr) {
        return;
    }
    if (slot->title != nullptr) {
        XgMem_Free(slot->title);
    }
    slot->title = nullptr;
    slot->titleBytes = 0;
    slot->native = nullptr;
    slot->backendObj = nullptr;
    slot->used = false;
    slot->doomed = false;
    slot->parent = XG_HANDLE_NULL;
    slot->firstChild = XG_HANDLE_NULL;
    slot->nextSibling = XG_HANDLE_NULL;
}

/* 把窗口从父窗口的子链表里摘掉（父窗口仍存活时调用） */
void unlinkFromParent(WindowSlot* slot) {
    if (slot->parent == XG_HANDLE_NULL) {
        slot->nextSibling = XG_HANDLE_NULL;
        return;
    }
    WindowSlot* parent = findSlot(slot->parent);
    if (parent != nullptr) {
        if (XgHandle_Equal(parent->firstChild, slot->handle)) {
            parent->firstChild = slot->nextSibling;
        } else {
            XgHandle cur = parent->firstChild;
            while (cur != XG_HANDLE_NULL) {
                WindowSlot* sib = findSlot(cur);
                if (sib == nullptr) {
                    break;
                }
                if (XgHandle_Equal(sib->nextSibling, slot->handle)) {
                    sib->nextSibling = slot->nextSibling;
                    break;
                }
                cur = sib->nextSibling;
            }
        }
    }
    slot->parent = XG_HANDLE_NULL;
    slot->nextSibling = XG_HANDLE_NULL;
}

/* 标记整棵逻辑子树为"待销毁"（反复扫描至稳定：禁递归） */
void markDoomed(WindowSlot* root) {
    root->doomed = true;
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t i = 0; i < gWindows.highWater; ++i) {
            WindowSlot* s = &gWindows.slots[i];
            if (!s->used || !s->doomed) {
                continue;
            }
            XgHandle child = s->firstChild;
            while (child != XG_HANDLE_NULL) {
                WindowSlot* c = findSlot(child);
                if (c == nullptr) {
                    break;
                }
                if (!c->doomed) {
                    c->doomed = true;
                    changed = true;
                }
                child = c->nextSibling;
            }
        }
    }
}

/* 该窗口是否还有待销毁的子窗口（决定它能否先被销毁） */
bool hasDoomedChild(const WindowSlot* slot) {
    XgHandle child = slot->firstChild;
    while (child != XG_HANDLE_NULL) {
        const WindowSlot* c = findSlot(child);
        if (c == nullptr) {
            break;
        }
        if (c->doomed) {
            return true;
        }
        child = c->nextSibling;
    }
    return false;
}

/* 销毁一棵逻辑子树（叶子优先：反复扫描，禁递归） */
XgStatus destroyTree(XgHandle root) {
    WindowSlot* rootSlot = findSlot(root);
    if (rootSlot == nullptr) {
        return XG_STALE_HANDLE;
    }
    markDoomed(rootSlot);
    bool progress = true;
    while (progress) {
        progress = false;
        for (uint32_t i = 0; i < gWindows.highWater; ++i) {
            WindowSlot* s = &gWindows.slots[i];
            if (!s->used || !s->doomed) {
                continue;
            }
            if (hasDoomedChild(s)) {
                continue;  /* 子窗口先走 */
            }
            unlinkFromParent(s);
            XgI_HiDpiUnbind(s->handle);
            destroyBackendWindow(s);  /* 释放平台侧窗口对象（后端创建 ⇒ 后端销毁） */
            releaseSlot(s);
            progress = true;
        }
    }
    return XG_OK;
}

/* UTF-8 合法性：拒绝截断、过长编码、代理区与超上限码点 */
bool validUtf8(const char* text, int32_t bytes) {
    int32_t i = 0;
    while (i < bytes) {
        const uint8_t lead = static_cast<uint8_t>(text[i]);
        int32_t extra = 0;
        uint32_t code = 0u;
        if (lead < 0x80u) {
            ++i;
            continue;
        }
        if ((lead & 0xE0u) == 0xC0u) {
            extra = 1;
            code = lead & 0x1Fu;
        } else if ((lead & 0xF0u) == 0xE0u) {
            extra = 2;
            code = lead & 0x0Fu;
        } else if ((lead & 0xF8u) == 0xF0u) {
            extra = 3;
            code = lead & 0x07u;
        } else {
            return false;  /* 连续字节或非法首字节 */
        }
        if (i + extra >= bytes) {
            return false;  /* 截断的多字节序列 */
        }
        for (int32_t k = 1; k <= extra; ++k) {
            const uint8_t cont = static_cast<uint8_t>(text[i + k]);
            if ((cont & 0xC0u) != 0x80u) {
                return false;
            }
            code = (code << 6) | (cont & 0x3Fu);
        }
        if (extra == 1 && code < 0x80u) {
            return false;  /* 过长编码 */
        }
        if (extra == 2 && code < 0x800u) {
            return false;
        }
        if (extra == 3 && code < 0x10000u) {
            return false;
        }
        if (code > 0x10FFFFu) {
            return false;
        }
        if (code >= 0xD800u && code <= 0xDFFFu) {
            return false;  /* UTF-16 代理区 */
        }
        i += extra + 1;
    }
    return true;
}

/* 标题校验（UTF-8 合法性 ＋ 长度上限）：与写入分离，便于"先校验、后下发" */
XgStatus validateTitle(const char* utf8) {
    if (utf8 == nullptr) {
        return XG_OK;  /* 置空：合法 */
    }
    const int32_t bytes = static_cast<int32_t>(strlen(utf8));
    if (bytes > kMaxTitleBytes) {
        return XG_RANGE;  /* 超长标题：内核内部上限（防炸弹输入） */
    }
    if (!validUtf8(utf8, bytes)) {
        return XG_BAD_PARAM;  /* 非法 UTF-8 */
    }
    return XG_OK;
}

/* 写入标题（内核拷贝；传空 = 置空） */
XgStatus setTitleText(WindowSlot* slot, const char* utf8) {
    if (utf8 == nullptr) {
        if (slot->title != nullptr) {
            XgMem_Free(slot->title);
            slot->title = nullptr;
        }
        slot->titleBytes = 0;
        return XG_OK;
    }
    const int32_t bytes = static_cast<int32_t>(strlen(utf8));
    if (bytes > kMaxTitleBytes) {
        return XG_RANGE;  /* 超长标题：内核内部上限（防炸弹输入） */
    }
    if (!validUtf8(utf8, bytes)) {
        return XG_BAD_PARAM;  /* 非法 UTF-8 */
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(static_cast<size_t>(bytes) + 1u, &mem);
    if (st != XG_OK) {
        return st;
    }
    char* copy = static_cast<char*>(mem);
    if (bytes > 0) {
        memcpy(copy, utf8, static_cast<size_t>(bytes));
    }
    copy[bytes] = '\0';
    if (slot->title != nullptr) {
        XgMem_Free(slot->title);
    }
    slot->title = copy;
    slot->titleBytes = bytes;
    return XG_OK;
}

/* 窗口是否已丢失（平台已销毁：状态迁移，不可逆） */
bool isLost(const WindowSlot* slot) {
    return (slot->state & XG_WINDOW_STATE_LOST) != 0u;
}

/* 窗口是否"存活"（平台尚未销毁：已丢失者不计入枚举） */
bool isLive(const WindowSlot* slot) {
    return slot->used && !slot->doomed && !isLost(slot);
}

/* ── 合并状态位（**公共面读"状态"的唯一出口**：P-5/P-6/P-7） ────────────────
 * 公共面有两个"状态"出口（`XgWindow_AskState` 与 `XgWindow_AskInfo`），两者
 * 必须给出**同一个**答案 ⇒ 合并只写一份，两个出口都走它。
 *
 * 合并规则（**平台位优先、内核位兜底**）：
 *   · 内核语义位（LOST/FOCUSED）恒由内核持有；
 *   · 平台事实位（VISIBLE/MINIMIZED/…）取**平台**的读数（平台是唯一权威）；
 *   · 平台**问不到**状态（op 缺席或报 `XG_UNSUPPORTED`）⇒ 回落到内核那份
 *     **镜像**（镜像只由平台事实写入 ⇒ 不会与平台矛盾）；
 *   · 平台报**其它**错误码 ⇒ 如实上报（不掩盖，也不退回内核）。
 *
 * ⚠ **不再直吐内核整份 state**：那会让"内核那份 VISIBLE"与"平台的 VISIBLE"
 *   同时对外 ⇒ 同一语义两份来源（少报/虚报与分叉同样是错）。
 * ---------------------------------------------------------------------- */
XgStatus mergedState(const WindowSlot* slot, uint32_t* outState) {
    const uint32_t kernelBits = slot->state & kKernelStateBits;
    if (isLost(slot)) {
        /* 窗口已丢失 ⇒ 映射位无意义（公共头：LOST 与 VISIBLE 互斥）⇒ 只报内核位 */
        *outState = kernelBits;
        return XG_OK;
    }
    uint32_t platformBits = 0u;
    const XgStatus backendSt = dispatchAskState(slot, &platformBits);
    if (backendSt == XG_OK) {
        *outState = kernelBits | (platformBits & kPlatformStateBits);
        return XG_OK;
    }
    if (backendSt != XG_UNSUPPORTED) {
        return backendSt;  /* 平台报错 ⇒ 如实上报 */
    }
    /* 平台问不到状态 ⇒ 内核镜像兜底（**掩码**过：只取映射类位） */
    *outState = kernelBits | (slot->state & kPlatformStateBits);
    return XG_OK;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 公共 API
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgWindow_Create(const XgWindowDesc* desc, XgHandle* out) {
    if (desc == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->structSize != static_cast<int32_t>(sizeof(XgWindowDesc))) {
        return XG_BAD_PARAM;
    }
    if (desc->width < 0 || desc->height < 0) {
        return XG_BAD_PARAM;
    }
    if ((desc->flags & ~kAllFlags) != 0u) {
        return XG_BAD_PARAM;  /* 保留位不得乱填 */
    }
    if ((desc->surfaceFormat & ~kAllFormats) != 0u) {
        return XG_BAD_PARAM;
    }
    if (!XgI_PlatformReady()) {
        return XG_PLATFORM_NO_BACKEND;  /* 窗口是平台对象：平台未初始化 */
    }

    /* 逻辑父窗口：真句柄解析（分区 + 世代号 + 线程亲和三重校验）；
       XG_HANDLE_NULL = 顶层窗口。 */
    WindowSlot* parentSlot = nullptr;
    if (!XgHandle_IsNull(desc->parent)) {
        const XgStatus parentSt = resolve(desc->parent, &parentSlot);
        if (parentSt != XG_OK) {
            return parentSt;  /* XG_STALE_HANDLE / XG_WRONG_THREAD */
        }
        if (isLost(parentSlot)) {
            return XG_PLATFORM_WINDOW_LOST;  /* 父窗口已被平台销毁 */
        }
    }

    WindowSlot* slot = nullptr;
    XgHandle handle = XG_HANDLE_NULL;
    const XgStatus allocSt = allocSlot(&slot, &handle);
    if (allocSt != XG_OK) {
        return allocSt;
    }
    slot->flags = desc->flags;
    slot->state = 0u;  /* 未映射：需显式 Show 才可见 */
    slot->surfaceFormat = desc->surfaceFormat;
    slot->x = desc->x;
    slot->y = desc->y;
    slot->width = desc->width;
    slot->height = desc->height;
    slot->title = nullptr;
    slot->titleBytes = 0;
    slot->native = nullptr;
    slot->backendObj = nullptr;
    slot->parent = XG_HANDLE_NULL;
    slot->firstChild = XG_HANDLE_NULL;
    slot->nextSibling = XG_HANDLE_NULL;

    if (desc->title != nullptr) {
        const XgStatus titleSt = setTitleText(slot, desc->title);
        if (titleSt != XG_OK) {
            releaseSlot(slot);  /* 回滚：不留半初始化窗口 */
            return titleSt;
        }
    }

    /* 平台侧窗口对象（离屏后端 = 离屏绘制目标 + 平台侧标题 + 平台侧几何）。
       后端拒绝 ⇒ 如实上报并回滚（不留"内核有窗口、平台没有"的半成品）。 */
    const XgBackendOps* ops = backendOps();
    if (ops != nullptr && ops->windowCreate != nullptr) {
        void* backendObj = nullptr;
        const XgStatus backendSt =
            ops->windowCreate(backendInstance(), handle, desc, &backendObj);
        if (backendSt != XG_OK) {
            releaseSlot(slot);
            return backendSt;
        }
        slot->backendObj = backendObj;
    }

    if (parentSlot != nullptr) {
        slot->parent = parentSlot->handle;
        slot->nextSibling = parentSlot->firstChild;
        parentSlot->firstChild = handle;
    }
    *out = handle;
    return XG_OK;
}

XgStatus XgWindow_Destroy(XgHandle window) {
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (isLost(slot)) {
        return XG_PLATFORM_WINDOW_LOST;  /* 平台已销毁：不可逆，无需再销毁 */
    }
    return destroyTree(window);
}

XgStatus XgWindow_Show(XgHandle window, uint32_t flags) {
    if (XgHandle_IsNull(window)) {
        return XG_BAD_PARAM;
    }
    if (flags != 0u) {
        return XG_BAD_PARAM;  /* 保留位必须为 0 */
    }
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (isLost(slot)) {
        return XG_PLATFORM_WINDOW_LOST;
    }
    /* 先下发平台侧映射：后端拒绝 ⇒ 内核状态**不变**（状态真的没变） */
    const XgStatus backendSt = dispatchShow(slot, flags);
    if (backendSt == XG_UNSUPPORTED) {
        /* ⚠ **后端没有 show 能力 ⇒ 明确拒绝**（批次 3 裁决 2）：公共头把
           `XG_UNSUPPORTED` 列为 `XgWindow_Show` 的合法返回码，并要求"不谎报
           已显示"⇒ 这里**如实说做不到**（MILD 级：调用方跳过该路径即可）。
           旧实现返回 `XG_OK` 却**不置**可见位 ⇒ 宿主拿到"成功"却读作不可见
           （同一语义两个出口自相矛盾）。
           ⇒ 返回 XG_UNSUPPORTED，且**不置**可见位（可见与否仍由平台说了算）。 */
        return XG_UNSUPPORTED;
    }
    if (backendSt != XG_OK) {
        return backendSt;
    }
    /* show 成功 ⇒ **回读平台位**再决定内核那份镜像怎么写（P-6）：
       平台位优先（镜像不得与平台矛盾）；平台问不到状态时，平台那句
       "XG_OK"本身就是"我已映射"的答复 ⇒ 镜像记为已映射（内核兜底）。 */
    uint32_t platformBits = 0u;
    const XgStatus readbackSt = dispatchAskState(slot, &platformBits);
    if (readbackSt == XG_OK) {
        slot->state = (slot->state & ~kPlatformStateBits) | (platformBits & kPlatformStateBits);
    } else if (readbackSt == XG_UNSUPPORTED) {
        slot->state |= XG_WINDOW_STATE_VISIBLE;   /* 平台已接受映射（兜底镜像） */
        slot->state &= ~XG_WINDOW_STATE_MINIMIZED; /* 映射即还原 */
    } else {
        return readbackSt;  /* 平台报错 ⇒ 如实上报 */
    }
    return XG_OK;
}

XgStatus XgWindow_Hide(XgHandle window) {
    if (XgHandle_IsNull(window)) {
        return XG_BAD_PARAM;
    }
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (isLost(slot)) {
        return XG_PLATFORM_WINDOW_LOST;
    }
    /* 先下发平台侧解除映射：后端拒绝 ⇒ 内核状态**不变** */
    const XgStatus backendSt = dispatchHide(slot);
    if (backendSt != XG_OK && backendSt != XG_UNSUPPORTED) {
        return backendSt;
    }
    if (backendSt == XG_OK) {
        /* 平台已解除映射 ⇒ 内核那份**镜像**同步（P-5：镜像不得与平台矛盾） */
        slot->state &= ~XG_WINDOW_STATE_VISIBLE;
        slot->state &= ~XG_WINDOW_STATE_FOCUSED;  /* 隐藏的窗口不能持有焦点 */
    }
    return XG_OK;
}

XgStatus XgWindow_SetTitle(XgHandle window, const char* utf8) {
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (isLost(slot)) {
        return XG_PLATFORM_WINDOW_LOST;
    }
    /* 先校验（UTF-8 ＋ 长度上限）⇒ 再下发平台侧 ⇒ 最后写内核副本。
       顺序不能颠倒：非法标题绝不能落到平台侧去。 */
    const XgStatus validateSt = validateTitle(utf8);
    if (validateSt != XG_OK) {
        return validateSt;
    }
    const XgStatus backendSt = dispatchSetTitle(slot, utf8);
    if (backendSt != XG_OK && backendSt != XG_UNSUPPORTED) {
        return backendSt;  /* 平台拒绝 ⇒ 内核标题不变 */
    }
    return setTitleText(slot, utf8);
}

XgStatus XgWindow_AskTitle(XgHandle window, char* buf, int32_t cap, int32_t* len) {
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    /* 公共面的标题**权威是内核副本**（后端副本是平台侧记录；两者一旦分叉，
       公共 API 不该给出两个不同的标题）。 */
    const int32_t bytes = slot->titleBytes;
    const int32_t need = bytes + 1;  /* 需求长度含结尾 NUL */
    if (buf == nullptr) {
        if (len != nullptr) {
            *len = need;
        }
        return XG_OK;
    }
    if (cap <= 0) {
        return XG_BAD_PARAM;
    }
    if (cap < need) {
        if (len != nullptr) {
            *len = need;
        }
        return XG_OVERFLOW;
    }
    if (bytes > 0) {
        memcpy(buf, slot->title, static_cast<size_t>(bytes));
    }
    buf[bytes] = '\0';
    if (len != nullptr) {
        *len = bytes;
    }
    return XG_OK;
}

XgStatus XgWindow_SetBounds(XgHandle window, int32_t x, int32_t y, int32_t width, int32_t height) {
    if (width < 0 || height < 0) {
        return XG_BAD_PARAM;
    }
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (isLost(slot)) {
        return XG_PLATFORM_WINDOW_LOST;
    }
    /* 先下发平台侧（平台可能拒绝或调整）⇒ 再写内核副本 */
    const XgStatus backendSt = dispatchSetBounds(slot, x, y, width, height);
    if (backendSt != XG_OK && backendSt != XG_UNSUPPORTED) {
        return backendSt;  /* 平台拒绝 ⇒ 内核几何不变 */
    }
    slot->x = x;
    slot->y = y;
    slot->width = width;
    slot->height = height;
    return XG_OK;
}

XgStatus XgWindow_AskBounds(XgHandle window, int32_t* x, int32_t* y,
                            int32_t* width, int32_t* height) {
    if (x == nullptr || y == nullptr || width == nullptr || height == nullptr) {
        return XG_BAD_PARAM;
    }
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    /* 公共头：AskBounds 返回的是平台**实际**几何 ⇒ 平台侧优先，内核兜底 */
    int32_t bx = 0;
    int32_t by = 0;
    int32_t bw = 0;
    int32_t bh = 0;
    const XgStatus backendSt = dispatchAskBounds(slot, &bx, &by, &bw, &bh);
    if (backendSt == XG_OK) {
        *x = bx;
        *y = by;
        *width = bw;
        *height = bh;
        return XG_OK;
    }
    if (backendSt != XG_UNSUPPORTED) {
        return backendSt;
    }
    *x = slot->x;
    *y = slot->y;
    *width = slot->width;
    *height = slot->height;
    return XG_OK;
}

XgStatus XgWindow_AskState(XgHandle window, uint32_t* state) {
    if (state == nullptr) {
        return XG_BAD_PARAM;
    }
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    /* 状态位**分域持有**：LOST/FOCUSED 是内核语义（内核权威），映射类位
       （VISIBLE/MINIMIZED/…）是平台事实（平台权威）⇒ 合并后才是完整状态。
       ⚠ 合并只写一份（`mergedState`）：`XgWindow_AskState` 与
       `XgWindow_AskInfo` 两个公共出口必须给出**同一个**答案（P-7）。 */
    const XgStatus mergedSt = mergedState(slot, state);
    if (mergedSt != XG_OK) {
        return mergedSt;
    }
    return XG_OK;
}

XgStatus XgWindow_AskNativeHandle(XgHandle window, const void** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (isLost(slot)) {
        return XG_PLATFORM_WINDOW_LOST;
    }
    /* 平台原生句柄由后端给出（离屏后端**没有**真实窗口 ⇒ 恒报 XG_UNSUPPORTED）。
       报"能力缺失"时**绝不写出参**——伪指针会被上层当真实 HWND/XID 解引用。 */
    const XgStatus backendSt = dispatchAskNative(slot, out);
    if (backendSt == XG_OK) {
        slot->native = (out != nullptr) ? *out : nullptr;
        return XG_OK;
    }
    if (backendSt != XG_UNSUPPORTED) {
        return backendSt;
    }
    if (slot->native == nullptr) {
        /* 无窗口后端（离屏）：当前平台不暴露原生窗口句柄 ⇒ 如实报"能力缺失"，
           **绝不返回伪指针**（伪指针会被上层当真实句柄解引用）。 */
        return XG_UNSUPPORTED;
    }
    *out = slot->native;  /* borrowed：随窗口失效，调用方禁止释放 */
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 窗口枚举（公共面 rev2 新增：解 L9 的"仍有窗口存活"判据缺口 G3）
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgWindow_AskCount(int32_t* count) {
    if (count == nullptr) {
        return XG_BAD_PARAM;
    }
    /* "存活" = 平台尚未销毁：已丢失（LOST）的窗口**不计入**（公共头 rev2 约定） */
    *count = XgI_WindowLiveCount();
    return XG_OK;
}

XgStatus XgWindow_AskInfo(int32_t index, XgWindowInfo* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (out->structSize != static_cast<int32_t>(sizeof(XgWindowInfo))) {
        return XG_BAD_PARAM;
    }
    /* 走内部那套遍历（**不另写一份**）：下标空间 = 存活窗口空间 */
    XgWindowSnapshot snap;
    memset(&snap, 0, sizeof(snap));
    const XgStatus st = XgI_WindowSnapshot(index, &snap);
    if (st != XG_OK) {
        return st;  /* XG_RANGE：index 越界（**不**静默返回最后一个，且不写 out） */
    }
    out->handle = static_cast<uint64_t>(snap.handle);  /* 句柄位模式（不透明标识） */
    out->state = snap.state;
    out->flags = snap.flags;
    out->x = snap.x;
    out->y = snap.y;
    out->width = snap.width;
    out->height = snap.height;
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 内部访问（诊断快照 / 后端上报）
 * ──────────────────────────────────────────────────────────────────────── */
int32_t XgI_WindowLiveCount(void) {
    int32_t count = 0;
    for (uint32_t i = 0; i < gWindows.highWater; ++i) {
        if (isLive(&gWindows.slots[i])) {
            ++count;
        }
    }
    return count;
}

int32_t XgI_WindowCount(void) {
    int32_t count = 0;
    for (uint32_t i = 0; i < gWindows.highWater; ++i) {
        if (gWindows.slots[i].used) {
            ++count;
        }
    }
    return count;
}

XgStatus XgI_WindowSnapshot(int32_t index, XgWindowSnapshot* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index < 0) {
        return XG_RANGE;
    }
    int32_t seen = 0;
    for (uint32_t i = 0; i < gWindows.highWater; ++i) {
        const WindowSlot* slot = &gWindows.slots[i];
        if (!isLive(slot)) {
            continue;  /* 只枚举**存活**窗口（与公共面口径一致） */
        }
        if (seen != index) {
            ++seen;
            continue;
        }
        /* ⚠ **状态位也走合并**（P-7）：快照里的 state 与 `XgWindow_AskState`
           必须是**同一个**答案 ⇒ 两者共用 `mergedState`（公共面两个出口都叫
           "状态位"，给出两个答案就是分叉）。 */
        const XgStatus mergedSt = mergedState(slot, &out->state);
        if (mergedSt != XG_OK) {
            return mergedSt;  /* 平台报错 ⇒ 如实上报（与 AskState 同码） */
        }
        /* ⚠ **出参写一律落在成功之后**：合并状态可能失败（平台报错）⇒
           失败时**不得**留下半写快照（E0 通则：失败不写出参）。 */
        out->handle = slot->handle;
        out->flags = slot->flags;
        out->surfaceFormat = slot->surfaceFormat;
        out->x = slot->x;
        out->y = slot->y;
        out->width = slot->width;
        out->height = slot->height;
        out->parent = slot->parent;
        out->title = slot->title;
        out->hasNative = slot->native != nullptr;
        return XG_OK;
    }
    return XG_RANGE;
}

XgStatus XgI_WindowMarkLost(XgHandle window) {
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    if (isLost(slot)) {
        return XG_OK;  /* 幂等：重复上报不改变状态 */
    }
    slot->state |= XG_WINDOW_STATE_LOST;
    slot->state &= ~XG_WINDOW_STATE_VISIBLE;  /* LOST 与 VISIBLE 互斥 */
    slot->state &= ~XG_WINDOW_STATE_FOCUSED;
    slot->native = nullptr;  /* 平台句柄随窗口消失 */
    /* ⚠ **平台侧对象必须在这里释放**（P-11）：丢失的窗口**不再存活**
       （不计入枚举），而 `XgWindow_Destroy` 对已丢失窗口直接返回 ⇒ 平台侧
       对象（含离屏像素缓冲）会一直滞留到平台关闭。⇒ 丢失即释放。
       `destroyBackendWindow` 幂等（置空 backendObj）⇒ 不会双释放。 */
    destroyBackendWindow(slot);
    return XG_OK;
}

XgStatus XgI_WindowBackendObj(XgHandle window, void** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    WindowSlot* slot = nullptr;
    const XgStatus st = resolve(window, &slot);
    if (st != XG_OK) {
        return st;
    }
    *out = slot->backendObj;  /* 平台侧对象（无后端对象时为空） */
    return XG_OK;
}

void XgI_WindowShutdown(void) {
    for (uint32_t i = 0; i < gWindows.highWater; ++i) {
        WindowSlot* slot = &gWindows.slots[i];
        if (!slot->used) {
            continue;
        }
        XgI_HiDpiUnbind(slot->handle);
        destroyBackendWindow(slot);  /* 平台侧窗口对象由后端释放 */
        releaseSlot(slot);
    }
    if (gWindows.slots != nullptr) {
        XgMem_Free(gWindows.slots);
    }
    gWindows.slots = nullptr;
    gWindows.capacity = 0u;
    gWindows.highWater = 0u;
}
