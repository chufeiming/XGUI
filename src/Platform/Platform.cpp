/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Platform.cpp
 *  模块:   platform（L1 平台抽象） / platform（平台总入口与能力协商）
 *  职责:   平台实例的初始化/关闭、后端选择、能力位协商与诊断快照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **失败必须可诊断**：Qt 的平台插件加载失败是静默的（研究篇 §16），
 *      宿主只知道"没窗口"、不知道"为什么"。故初始化失败时，后端名里仍要带上
 *      "选中了什么 + 为什么回退"（04 篇 §2.2），诊断快照同源。
 *      **能力位是"能不能"而不是"怎么做到"**：能力位按域分块（窗口/表面/输入/
 *      主题设备/缩放显示），上层据此在**发问前**就知道这个平台上做不了什么，
 *      而不是运行期撞上 nullptr（04 篇 §3.1）。每个位都对应明确的降级路径。
 *
 *      **进程级单例是公共头的硬契约**（`XgPlatform_Initialize` 声明"进程级
 *      单例，不可重复初始化"），故此处有一处**受控的全局可变状态**——与
 *      Core/Store 的对象表同性质：进程级唯一、加锁只在"改变状态"的操作上，
 *      查询路径只读已发布的事实。
 *      **事件注入口也是受控的全局可变状态**（登记例外，同上）：`gEventSink` 由
 *      L5 注册（L1 → L5 的**反向接线**，因为平台层不得依赖上层）；没有注入口时
 *      平台层**不会**自行构造事件——否则就成了"平台层造事件"，违反 04 篇 §4.2
 *      的边界。**平台关闭即注销注入口**：注入口指向 L5 的对象，平台关闭后那些
 *      对象可能已析构 ⇒ 留着旧注入口 = 重新初始化后向已析构对象投递（悬空回调）。
 *
 *      **能力位查询的 32 位缺口（已由 64 位面补齐）**：`XgPlatform_AskCaps`/
 *      `HasCap` 的参数是 32 位，而域 4（缩放与显示）的位值是 64 位
 *      （0x0000010000000000）—— 32 位公共面表达不了 ⇒ 本实现内部按 64 位保存。
 *      ⇒ 现**纯追加** 64 位查询面 `XgPlatform_AskCaps64`/`XgPlatform_HasCap64`
 *      （既有 32 位导出**签名与语义零改动**）⇒ 域 4 的位在公共面**查得到**了。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/status、core/thread、core/mem
 *  导出:   XgPlatform_Initialize/Shutdown/AskBackendName/AskCaps/HasCap/
 *          AskCaps64/HasCap64/AskDisplayCount/AskDisplay/DumpDiagnostics；
 *          内部：XgI_PlatformSetEventSink/PostRawEvent/PumpEvents
 *  不变量: 初始化成功后 AskCaps 恒非零；后端名恒非空；能力位各域不重叠；
 *          AskCaps64 的低 32 位恒等于 AskCaps 的返回值
 *  线程:   ctx-confined（平台实例属调用 Initialize 的线程；查询为只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：平台总入口）
 *      2026-10-22  rev2  平台关闭即**注销事件注入口**（防悬空回调，P-3）；
 *                      补 `XgI_PlatformHasEventSink`（区分"无人接收"与"被拒绝"）
 *                      ＋ 仅测试用的后端操作表覆盖口子
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev4  E0 失败契约：泵送事件失败时**不写** `handled`（出参写只在成功路径）
 *      2026-10-25  rev5  **补齐能力位的 64 位查询面**：`XgPlatform_AskCaps64` /
 *                      `XgPlatform_HasCap64`（域 4 的位此前在公共面查不到）；
 *                      既有 32 位导出的**行为零改动**
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Platform/Platform.h"

namespace {

/* ── 进程级平台实例 ─────────────────────────────────────────────────────── */
struct PlatformInstance {
    bool                 ready;
    XgThreadId           owner;
    const XgBackendEntry* entry;
    void*                backend;
    uint64_t             caps;
    char                 name[160];
    char                 reason[192];
    char                 appName[64];
    void*                hostContext;
    XgHandle             displayHandle[8];
    int32_t              displayCount;
};

PlatformInstance gPlatform = {};

/* ── 事件注入口（L5 注册；L1 → L5 的唯一通道） ─────────────────────────────
 * 受控的全局可变状态（登记例外，理由见文件头）：进程级唯一的注入口指针。
 * 未注册时平台层**不造事件**——`XgI_PlatformPostRawEvent` 如实报
 * `XG_UNSUPPORTED`（无人接收），绝不静默丢弃成"已处理"。
 * ---------------------------------------------------------------------- */
XgI_RawEventFn gEventSink = nullptr;
void* gEventSinkUser = nullptr;

/* ── 后端操作表覆盖（**仅测试用**的白盒口子） ─────────────────────────────
 * 生产路径恒为 nullptr ⇒ 行为与"没有这个口子"完全一致。
 * 用途：让单元测试复现真实后端的**能力缺口**（例如"后端没有 show 能力"）。
 * 受控的全局可变状态（登记例外，理由同 `gEventSink`）。
 * ---------------------------------------------------------------------- */
const XgBackendOps* gOpsOverride = nullptr;

/* ── 宿主对后端的硬需求 ───────────────────────────────────────────────────
 * 引擎的最低要求是"能拿到一个绘制目标"——没有绘制目标，整条渲染管线无从
 * 验证。离屏表面满足它；窗口后端也应满足（窗口表面同样是绘制目标）。
 * ---------------------------------------------------------------------- */
constexpr uint64_t kRequiredCaps = static_cast<uint64_t>(XG_PLATFORM_CAP_SURFACE_OFFSCREEN);

/* ── 诊断文本拼装的小工具（内核禁动态字符串） ───────────────────────────── */
void appendChar(char* buf, int32_t cap, int32_t* len, char c) {
    if (buf == nullptr || cap <= 0 || len == nullptr) {
        return;
    }
    if (*len >= cap - 1) {
        return;
    }
    buf[*len] = c;
    ++(*len);
    buf[*len] = '\0';
}

void appendUint(char* buf, int32_t cap, int32_t* len, uint64_t value) {
    char digits[24];
    int32_t n = 0;
    if (value == 0u) {
        digits[n] = '0';
        ++n;
    }
    while (value > 0u && n < 24) {
        digits[n] = static_cast<char>('0' + static_cast<int32_t>(value % 10u));
        ++n;
        value /= 10u;
    }
    while (n > 0) {
        --n;
        appendChar(buf, cap, len, digits[n]);
    }
}

void appendHex(char* buf, int32_t cap, int32_t* len, uint64_t value) {
    static const char kHex[] = "0123456789ABCDEF";
    char digits[16];
    int32_t n = 0;
    if (value == 0u) {
        digits[n] = '0';
        ++n;
    }
    while (value > 0u && n < 16) {
        digits[n] = kHex[value & 0xFu];
        ++n;
        value >>= 4;
    }
    XgI_AppendText(buf, cap, len, "0x");
    while (n > 0) {
        --n;
        appendChar(buf, cap, len, digits[n]);
    }
}

/* 失败时也留下"选中了什么 + 为什么"的诊断文本（04 篇 §2.2） */
void setFailureName(const char* reason) {
    gPlatform.ready = false;
    gPlatform.entry = nullptr;
    gPlatform.backend = nullptr;
    gPlatform.caps = 0u;
    XgI_CopyText(gPlatform.name, static_cast<int32_t>(sizeof(gPlatform.name)), "none");
    int32_t len = static_cast<int32_t>(strlen(gPlatform.name));
    XgI_AppendText(gPlatform.name, static_cast<int32_t>(sizeof(gPlatform.name)), &len,
                   " (reason: ");
    XgI_AppendText(gPlatform.name, static_cast<int32_t>(sizeof(gPlatform.name)), &len, reason);
    XgI_AppendText(gPlatform.name, static_cast<int32_t>(sizeof(gPlatform.name)), &len, ")");
    XgI_CopyText(gPlatform.reason, static_cast<int32_t>(sizeof(gPlatform.reason)), reason);
}

/* 把显示器句柄按索引映射出来（公共面无此 API：契约缺口） */
void allocDisplayHandles(void) {
    const XgBackendOps* ops = gPlatform.entry->ops;
    int32_t count = ops->displayCount(gPlatform.backend);
    if (count > static_cast<int32_t>(sizeof(gPlatform.displayHandle) / sizeof(XgHandle))) {
        count = static_cast<int32_t>(sizeof(gPlatform.displayHandle) / sizeof(XgHandle));
    }
    gPlatform.displayCount = count;
    for (int32_t i = 0; i < count; ++i) {
        gPlatform.displayHandle[i] =
            XgHandle_Make(static_cast<uint32_t>(i), static_cast<uint8_t>(1), XG_PARTITION_DISPLAY);
    }
}

/* 能力位判定（**单一判定入口**）：`XgPlatform_HasCap`（32 位）与
 * `XgPlatform_HasCap64`（64 位）**必须**对同一能力位给出同一答案
 * => 二者读**同一份**内部状态 `gPlatform.caps`、走**同一个**判定入口
 * => 两个查询面**不可能分叉**（否则调用方会看到两套事实）。
 * 注意：刻意**不**让 32 位版本转调 64 位版本 —— 那样两条查询面就合成了一条
 * => 契约钉子（低 32 位逐位一致）会**恒真** => 判据失去判红能力。 */
bool capsHave(uint64_t bit) {
    return (gPlatform.caps & bit) != 0u;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 平台实例生命周期
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgPlatform_Initialize(const XgPlatformOptions* opts) {
    if (opts == nullptr) {
        return XG_BAD_PARAM;
    }
    if (opts->structSize != static_cast<int32_t>(sizeof(XgPlatformOptions))) {
        return XG_BAD_PARAM;
    }
    if (gPlatform.ready) {
        return XG_ALREADY_EXISTS;  /* 进程级单例：不可重复初始化 */
    }

    const XgBackendEntry* entry = nullptr;
    char reason[192];
    reason[0] = '\0';
    const XgStatus selectSt = XgI_BackendSelect(opts->platformName, kRequiredCaps, &entry,
                                                 reason, static_cast<int32_t>(sizeof(reason)));
    if (selectSt != XG_OK) {
        /* 失败也留下可诊断信息：宿主据此知道"试了什么、为什么没成" */
        setFailureName(reason);
        return selectSt;
    }

    void* backend = nullptr;
    const XgStatus createSt = entry->ops->create(&backend);
    if (createSt != XG_OK) {
        setFailureName("backend init failed");
        return XG_PLATFORM_BACKEND_FAIL;
    }

    gPlatform.ready = true;
    gPlatform.owner = XgThread_Current();
    gPlatform.entry = entry;
    gPlatform.backend = backend;
    gPlatform.caps = XgI_EntryCaps(entry);  /* 能力位唯一权威 = 后端操作表自述 */
    gPlatform.hostContext = opts->user;
    XgI_CopyText(gPlatform.appName, static_cast<int32_t>(sizeof(gPlatform.appName)),
                 opts->appName != nullptr ? opts->appName : "");
    XgI_CopyText(gPlatform.name, static_cast<int32_t>(sizeof(gPlatform.name)), entry->ops->name);
    if (reason[0] != '\0') {
        int32_t len = static_cast<int32_t>(strlen(gPlatform.name));
        XgI_AppendText(gPlatform.name, static_cast<int32_t>(sizeof(gPlatform.name)), &len,
                       " (reason: ");
        XgI_AppendText(gPlatform.name, static_cast<int32_t>(sizeof(gPlatform.name)), &len, reason);
        XgI_AppendText(gPlatform.name, static_cast<int32_t>(sizeof(gPlatform.name)), &len, ")");
    }
    XgI_CopyText(gPlatform.reason, static_cast<int32_t>(sizeof(gPlatform.reason)), reason);
    allocDisplayHandles();
    return XG_OK;
}

XgStatus XgPlatform_Shutdown(void) {
    /* ⚠ **注入口必须复位**（P-3）：注入口是 L5 注册的**回调**，它指向 L5 的对象。
       平台关闭后 L5 的那些对象可能已经析构 ⇒ 留着旧注入口 = 平台重新初始化后
       仍会向**已析构的对象**投递（悬空回调 ⇒ 崩溃或更糟的静默写坏内存）。
       ⇒ 关闭即注销：注入口与它的用户指针一起清空。 */
    gEventSink = nullptr;
    gEventSinkUser = nullptr;
    gOpsOverride = nullptr;  /* 测试覆盖口子随平台实例一起失效（防悬空） */
    if (!gPlatform.ready) {
        return XG_OK;  /* 未初始化时关闭是幂等空操作 */
    }
    /* 逆序释放：先销毁表面（持有后端资源）与变换绑定，再销毁后端 */
    XgI_SurfaceShutdown();
    XgI_WindowShutdown();
    XgI_HiDpiShutdown();
    if (gPlatform.entry != nullptr && gPlatform.entry->ops->destroy != nullptr) {
        gPlatform.entry->ops->destroy(gPlatform.backend);
    }
    gPlatform.ready = false;
    gPlatform.entry = nullptr;
    gPlatform.backend = nullptr;
    gPlatform.caps = 0u;
    gPlatform.owner = XG_THREAD_INVALID;
    gPlatform.displayCount = 0;
    gPlatform.hostContext = nullptr;
    XgI_CopyText(gPlatform.name, static_cast<int32_t>(sizeof(gPlatform.name)), "none");
    XgI_CopyText(gPlatform.reason, static_cast<int32_t>(sizeof(gPlatform.reason)),
                 "platform not initialized");
    XgI_CopyText(gPlatform.appName, static_cast<int32_t>(sizeof(gPlatform.appName)), "");
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 后端自述与能力位
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgPlatform_AskBackendName(char* buf, int32_t cap, int32_t* len) {
    return XgI_CopyTwoStage(buf, cap, len, gPlatform.name);
}

XgStatus XgPlatform_AskCaps(uint32_t* caps) {
    if (caps == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!gPlatform.ready) {
        return XG_PLATFORM_NO_BACKEND;
    }
    /* 公共头是 32 位出参：域 4（64 位位值）无法交付 —— 本接口**只给低 32 位**
     * （查域 4 必须改用 `XgPlatform_AskCaps64`）。 */
    *caps = static_cast<uint32_t>(gPlatform.caps & 0xFFFFFFFFu);
    return XG_OK;
}

XgStatus XgPlatform_AskCaps64(uint64_t* caps) {
    if (caps == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!gPlatform.ready) {
        return XG_PLATFORM_NO_BACKEND;
    }
    /* **完整 64 位**：域 4（位 32–39，缩放与显示）由此可查。
     * 低 32 位与 `XgPlatform_AskCaps` 的返回值**逐位相等**（同一份内部状态）。 */
    *caps = gPlatform.caps;
    return XG_OK;
}

bool XgPlatform_HasCap(uint32_t cap) {
    if (!gPlatform.ready || cap == 0u) {
        return false;
    }
    return capsHave(static_cast<uint64_t>(cap));
}

bool XgPlatform_HasCap64(uint64_t cap) {
    if (!gPlatform.ready || cap == 0u) {
        return false;
    }
    return capsHave(cap);
}

/* ───────────────────────────────────────────────────────────────────────────
 * 显示器
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgPlatform_AskDisplayCount(int32_t* n) {
    if (n == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!gPlatform.ready) {
        return XG_PLATFORM_NO_DISPLAY;
    }
    *n = gPlatform.displayCount;
    return XG_OK;
}

XgStatus XgPlatform_AskDisplay(int32_t index, XgDisplayDesc* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (out->structSize != static_cast<int32_t>(sizeof(XgDisplayDesc))) {
        return XG_BAD_PARAM;
    }
    if (!gPlatform.ready) {
        return XG_PLATFORM_NO_DISPLAY;
    }
    if (index < 0 || index >= gPlatform.displayCount) {
        return XG_RANGE;
    }
    return gPlatform.entry->ops->displayInfo(gPlatform.backend, index, out);
}

/* ───────────────────────────────────────────────────────────────────────────
 * 诊断快照
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgPlatform_DumpDiagnostics(char* buf, int32_t cap, int32_t* len) {
    /* 诊断文本现在含"窗口列表 + 表面列表" ⇒ 内部缓冲从 1 KiB 放宽到 8 KiB。
       ⚠ 超出 8 KiB 仍会**截断尾部**（内核不动态分配诊断串）；调用方缓冲不足时
       走的是标准两段式（XG_OVERFLOW + 需求长度）⇒ 换大缓冲重问即可。 */
    char text[8192];
    int32_t textLen = 0;
    text[0] = '\0';

    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "backend: ");
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, gPlatform.name);
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\ncaps: ");
    appendHex(text, static_cast<int32_t>(sizeof(text)), &textLen, gPlatform.caps);
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\napp: ");
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, gPlatform.appName);
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\ndisplays: ");
    appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
               static_cast<uint64_t>(gPlatform.displayCount));
    for (int32_t i = 0; i < gPlatform.displayCount; ++i) {
        XgDisplayDesc desc;
        memset(&desc, 0, sizeof(desc));
        desc.structSize = static_cast<int32_t>(sizeof(XgDisplayDesc));
        if (gPlatform.entry->ops->displayInfo(gPlatform.backend, i, &desc) != XG_OK) {
            continue;
        }
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\n  [");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen, static_cast<uint64_t>(i));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "] ");
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, desc.name);
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, " ");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
                   static_cast<uint64_t>(desc.boundsWidth));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "x");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
                   static_cast<uint64_t>(desc.boundsHeight));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, " @");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
                   static_cast<uint64_t>(desc.scaleFactor * 100.0f));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "%");
    }
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\ntheme generation: ");
    appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen, XgI_ThemeGeneration());
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\nwindows: ");
    appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
               static_cast<uint64_t>(XgI_WindowLiveCount()));
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, " (live; lost: ");
    appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
               static_cast<uint64_t>(XgI_WindowCount() - XgI_WindowLiveCount()));
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, ")");
    for (int32_t i = 0; i < XgI_WindowLiveCount(); ++i) {
        XgWindowSnapshot win;
        memset(&win, 0, sizeof(win));
        if (XgI_WindowSnapshot(i, &win) != XG_OK) {
            continue;
        }
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\n  [");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen, static_cast<uint64_t>(i));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "] state=");
        appendHex(text, static_cast<int32_t>(sizeof(text)), &textLen,
                  static_cast<uint64_t>(win.state));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, " flags=");
        appendHex(text, static_cast<int32_t>(sizeof(text)), &textLen,
                  static_cast<uint64_t>(win.flags));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, " ");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
                   static_cast<uint64_t>(win.width));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "x");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
                   static_cast<uint64_t>(win.height));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, " title=\"");
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen,
                       win.title != nullptr ? win.title : "");
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\"");
    }
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\nsurfaces: ");
    appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
               static_cast<uint64_t>(XgI_SurfaceCount()));
    for (int32_t i = 0; i < XgI_SurfaceCount(); ++i) {
        XgSurfaceSnapshot surf;
        memset(&surf, 0, sizeof(surf));
        if (XgI_SurfaceSnapshot(i, &surf) != XG_OK) {
            continue;
        }
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\n  [");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen, static_cast<uint64_t>(i));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "] ");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
                   static_cast<uint64_t>(surf.width));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "x");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
                   static_cast<uint64_t>(surf.height));
        XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, " lost=");
        appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen, surf.lost ? 1u : 0u);
    }
    int32_t deviceCount = 0;
    XgInputDevice_AskCount(&deviceCount);
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\ninput devices: ");
    appendUint(text, static_cast<int32_t>(sizeof(text)), &textLen,
               static_cast<uint64_t>(deviceCount));
    uint32_t formats = 0u;
    XgI_ClipboardFormatsMask(&formats);
    XgI_AppendText(text, static_cast<int32_t>(sizeof(text)), &textLen, "\nclipboard formats: ");
    appendHex(text, static_cast<int32_t>(sizeof(text)), &textLen,
              static_cast<uint64_t>(formats));

    return XgI_CopyTwoStage(buf, cap, len, text);
}

/* ───────────────────────────────────────────────────────────────────────────
 * 原始事件通道（L1 与 L5 的唯一接口；04 篇 §4.2）
 *
 * 平台层**只**投递平台原始事件（`XgRawEvent`），**绝不**自己构造 `XgEvent`——
 * 翻译与入队（`XgEventQueue_Post`）是 L5 的职责。这样"平台差异只在一处"
 * （00 篇 §3 判据 2），且 L1 **不依赖** L5（分层只向下）。
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_PlatformSetEventSink(XgI_RawEventFn sink, void* user) {
    gEventSink = sink;
    gEventSinkUser = user;
    return XG_OK;
}

bool XgI_PlatformHasEventSink(void) {
    return gEventSink != nullptr;
}

XgStatus XgI_PlatformPostRawEvent(const XgRawEvent* raw) {
    if (raw == nullptr) {
        return XG_BAD_PARAM;
    }
    if (gEventSink == nullptr) {
        /* 无人注册注入口 ⇒ 事件无处可去：如实报"能力缺失"，
           **不**静默丢弃成"已处理"（04 篇 §4.2 的诚实性要求）。 */
        return XG_UNSUPPORTED;
    }
    return gEventSink(raw, gEventSinkUser);
}

XgStatus XgI_PlatformPumpEvents(int32_t timeoutMs, int32_t* handled) {
    if (handled == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!gPlatform.ready) {
        return XG_PLATFORM_NO_BACKEND;
    }
    const XgBackendOps* ops = gPlatform.entry->ops;
    if (ops->pumpEvents == nullptr) {
        *handled = 0;  /* 本后端无事件源 ⇒ 0 个（不是错误）；**成功路径**才写出参 */
        return XG_OK;
    }
    return ops->pumpEvents(gPlatform.backend, timeoutMs, handled);
}

/* ───────────────────────────────────────────────────────────────────────────
 * 内部访问（供 L1 其余模块使用）
 * ──────────────────────────────────────────────────────────────────────── */
bool XgI_PlatformReady(void) {
    return gPlatform.ready;
}

const XgBackendOps* XgI_PlatformOps(void) {
    if (gOpsOverride != nullptr) {
        return gOpsOverride;  /* 仅测试用：见 XgI_PlatformSetOpsForTesting */
    }
    return gPlatform.ready ? gPlatform.entry->ops : nullptr;
}

void XgI_PlatformSetOpsForTesting(const XgBackendOps* ops) {
    gOpsOverride = ops;
}

void* XgI_PlatformBackend(void) {
    return gPlatform.backend;
}

XgStatus XgI_PlatformCaps(uint64_t* caps) {
    if (caps == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!gPlatform.ready) {
        return XG_PLATFORM_NO_BACKEND;
    }
    *caps = gPlatform.caps;
    return XG_OK;
}

XgStatus XgI_PlatformDisplayHandle(int32_t index, XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!gPlatform.ready) {
        return XG_PLATFORM_NO_DISPLAY;
    }
    if (index < 0 || index >= gPlatform.displayCount) {
        return XG_RANGE;
    }
    *out = gPlatform.displayHandle[index];
    return XG_OK;
}
