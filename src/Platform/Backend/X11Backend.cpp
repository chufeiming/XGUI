/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   X11Backend.cpp
 *  模块:   platform（L1 平台抽象） / backend（X11 平台后端）
 *  职责:   X11 后端：运行期 dlopen 的 Xlib 调用、真实窗口、服务端侧表面与事件泵
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **链接期不依赖 libX11，没有 X11 开发头也能编译**：核心层是"零第三方运行时
 *      依赖"（00 篇 §2），平台后端若静态链 libX11 就把它变成库的硬依赖 ⇒ 本后端
 *      **只在运行期** `dlopen("libX11.so.6")` + `dlsym` 取函数；没有 X11 头的机器
 *      照样能链接、能跑（后端在注册表里如实报"不可用"并给出原因）。整个 TU 用
 *      `__has_include` 守卫：没有 X11 头 ⇒ 编译成"后端不可用"的空实现
 *      （**不是**编译失败、也不是运行期崩溃）。⚠ X11 头只提供**类型与常量**
 *      （`XEvent` 布局、`XID`、`CW*` 掩码），函数一律经 dlsym 取 ⇒ 头与库版本
 *      不匹配时表现为"缺符号"，而不是编译期/链接期的硬失败。
 *
 *      **X11 表面是服务端侧的 drawable，没有 CPU 可见像素；能力位只报真有的**：
 *      X11 的绘制目标在 X 服务端（Pixmap / 窗口），客户端拿不到可直接解引用的
 *      像素缓冲 ⇒ `surfacePixels` 恒返回 `XG_UNSUPPORTED`，**且不发布**
 *      `XG_PLATFORM_CAP_SURFACE_NATIVE`（能力位与实际行为必须一致，04 篇 §3.1：
 *      少报与虚报同样是错）⇒ drawable ID 走**白盒**出口
 *      （`XgI_X11SurfaceDrawable`），公共面 `XgSurface_AskNativeHandle` 如实报
 *      "当前平台不暴露原生句柄"。发布的位只有真有的：`WINDOW_NATIVE`（X11 有
 *      **真实窗口**）、`WINDOW_MULTI`、`WINDOW_RESIZE`、`SURFACE_OFFSCREEN`（服务端
 *      侧离屏 drawable）；**不**发布的：无 CPU 像素 ⇒ 不发 `SURFACE_NATIVE`；
 *      无原生主题 ⇒ 不发 `THEME_NATIVE`；未实现自定义光标图像 ⇒ 不发
 *      `CURSOR_CUSTOM`；未实现系统剪贴板 ⇒ 不发 `CLIPBOARD_HTML`；无 VSync ⇒
 *      不发 `SURFACE_VSYNC`；X11 无标准缩放/热插拔协议 ⇒ 不发 `SCALE_*`/
 *      `DISPLAY_HOTPLUG`；透明与无边框依赖合成器/窗口管理器 ⇒ 不发
 *      `WINDOW_TRANSPARENT`/`WINDOW_NO_DECOR`。
 *
 *      **平台层只产生原始事件；Xlib 的错误处理器是进程级的**：窗口转发段（尺寸
 *      变化 / 关闭请求）经 `XgI_PlatformPostRawEvent` 投出，**平台层不造
 *      `XgEvent`**（04 篇 §4.2）；关闭请求走 EWMH 的 `WM_DELETE_WINDOW`
 *      （ClientMessage）——这正是 04 篇 §5 第 25 行规定的"平台发关闭请求，由上层
 *      决定销毁"。Xlib 的错误处理器是**进程级**的（20 篇坑位 13）⇒ 本后端在
 *      创建时接管（只计数、不打印噪声，避免污染宿主 stderr），销毁时**还原**为
 *      原处理器；⚠ 将来若引入第二个 X11 使用者，须改为**链式**转发。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/{backend,x11backend,text}、core/mem、core/thread
 *  导出:   XgI_X11Compiled、XgI_X11UnavailableNote、XgI_X11Probe、XgI_X11Ops、
 *          XgI_X11WindowDrawable、XgI_X11SurfaceDrawable
 *  不变量: 能力位只报真有的；失败不写出参；XID 对外一律 uint64_t
 *  线程:   ctx-confined（后端实例属创建它的线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（W-G 组：X11 平台后端落地：dlopen 取用、
 *                      真实窗口、服务端侧表面、原始事件泵、能力位如实）
 *============================================================================*/
#include "Platform/Internal/X11Backend.h"
#include "Platform/Internal/Text.h"

#include <string.h>

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Thread.h"

/* ── 编译期探测：只有存在 X11 开发头才编出真实现 ─────────────────────────── */
#if !defined(XGUI_X11_DISABLE) && defined(__has_include)
#  if __has_include(<X11/Xlib.h>)
#    define XGUI_X11_ENABLED 1
#  endif
#endif

#if defined(XGUI_X11_ENABLED)
#  include <dlfcn.h>
#  include <stdlib.h>
#  include <X11/Xlib.h>
#endif

namespace {

/* ── 原因文本拼装（内核禁动态字符串 ⇒ 定长缓冲） ─────────────────────────── */
void reasonReset(char* buf, int32_t cap) {
    if (buf == nullptr || cap <= 0) {
        return;
    }
    buf[0] = '\0';
}

void reasonAppend(char* buf, int32_t cap, const char* text) {
    if (buf == nullptr || cap <= 0 || text == nullptr) {
        return;
    }
    int32_t len = 0;
    while (len < cap - 1 && buf[len] != '\0') {
        ++len;
    }
    XgI_AppendText(buf, cap, &len, text);
}

#if defined(XGUI_X11_ENABLED)

/* ── Xlib 函数表（全部经 dlsym 取；链接期不依赖 libX11） ─────────────────── */
struct X11Api {
    void*  lib;        ///< dlopen 句柄（进程生命周期内不 dlclose）
    const char* missing;  ///< 缺失的符号名（空 = 全部取到）

    /* 连接与同步 */
    Display* (*XOpenDisplay)(const char*);
    int      (*XCloseDisplay)(Display*);
    int      (*XSync)(Display*, Bool);
    int      (*XFlush)(Display*);
    XErrorHandler (*XSetErrorHandler)(XErrorHandler);

    /* 显示器 */
    int      (*XScreenCount)(Display*);
    int      (*XDisplayWidth)(Display*, int);
    int      (*XDisplayHeight)(Display*, int);
    int      (*XDefaultScreen)(Display*);
    Window   (*XDefaultRootWindow)(Display*);
    int      (*XDefaultDepth)(Display*, int);
    unsigned long (*XBlackPixel)(Display*, int);

    /* 窗口 */
    Window   (*XCreateWindow)(Display*, Window, int, int, unsigned int, unsigned int,
                             unsigned int, int, unsigned int, Visual*, unsigned long,
                             XSetWindowAttributes*);
    int      (*XDestroyWindow)(Display*, Window);
    int      (*XMapWindow)(Display*, Window);
    int      (*XUnmapWindow)(Display*, Window);
    int      (*XStoreName)(Display*, Window, const char*);
    Status   (*XFetchName)(Display*, Window, char**);
    int      (*XMoveResizeWindow)(Display*, Window, int, int, unsigned int, unsigned int);
    Status   (*XGetGeometry)(Display*, Drawable, Window*, int*, int*, unsigned int*,
                            unsigned int*, unsigned int*, unsigned int*);
    int      (*XSelectInput)(Display*, Window, long);
    Status   (*XGetWindowAttributes)(Display*, Window, XWindowAttributes*);
    Atom     (*XInternAtom)(Display*, const char*, Bool);
    Status   (*XSetWMProtocols)(Display*, Window, Atom*, int);
    int      (*XFree)(void*);

    /* 事件 */
    int      (*XPending)(Display*);
    int      (*XNextEvent)(Display*, XEvent*);
    int      (*XGetInputFocus)(Display*, Window*, int*);
    int      (*XSendEvent)(Display*, Window, Bool, long, XEvent*);

    /* 表面（服务端侧 drawable） */
    Pixmap   (*XCreatePixmap)(Display*, Drawable, unsigned int, unsigned int, unsigned int);
    int      (*XFreePixmap)(Display*, Pixmap);
};

/* 进程级错误计数（Xlib 的错误处理器是进程级的 ⇒ 计数也只能是进程级） */
uint64_t gX11ErrorCount = 0u;

/* Xlib 错误处理器：只计数、不打印（避免污染宿主 stderr），绝不终止进程 */
int x11ErrorHandler(Display* dpy, XErrorEvent* event) {
    (void)dpy;
    (void)event;
    ++gX11ErrorCount;
    return 0;  /* Xlib 约定：返回 0 = 错误已处理，连接继续可用 */
}

/* 从 dlopen 句柄里取符号（POSIX 允许 dlsym 结果转成函数指针） */
void loadSym(void* lib, const char* name, void* slot) {
    void* sym = dlsym(lib, name);
    if (sym == nullptr) {
        return;
    }
    memcpy(slot, &sym, sizeof(sym));
}

/* 载入全部必需符号（缺失时记下**第一个**缺失者 ⇒ 原因文本可诊断） */
void loadAll(X11Api* api) {
    loadSym(api->lib, "XOpenDisplay", &api->XOpenDisplay);
    loadSym(api->lib, "XCloseDisplay", &api->XCloseDisplay);
    loadSym(api->lib, "XSync", &api->XSync);
    loadSym(api->lib, "XFlush", &api->XFlush);
    loadSym(api->lib, "XSetErrorHandler", &api->XSetErrorHandler);
    loadSym(api->lib, "XScreenCount", &api->XScreenCount);
    loadSym(api->lib, "XDisplayWidth", &api->XDisplayWidth);
    loadSym(api->lib, "XDisplayHeight", &api->XDisplayHeight);
    loadSym(api->lib, "XDefaultScreen", &api->XDefaultScreen);
    loadSym(api->lib, "XDefaultRootWindow", &api->XDefaultRootWindow);
    loadSym(api->lib, "XDefaultDepth", &api->XDefaultDepth);
    loadSym(api->lib, "XBlackPixel", &api->XBlackPixel);
    loadSym(api->lib, "XCreateWindow", &api->XCreateWindow);
    loadSym(api->lib, "XDestroyWindow", &api->XDestroyWindow);
    loadSym(api->lib, "XMapWindow", &api->XMapWindow);
    loadSym(api->lib, "XUnmapWindow", &api->XUnmapWindow);
    loadSym(api->lib, "XStoreName", &api->XStoreName);
    loadSym(api->lib, "XFetchName", &api->XFetchName);
    loadSym(api->lib, "XMoveResizeWindow", &api->XMoveResizeWindow);
    loadSym(api->lib, "XGetGeometry", &api->XGetGeometry);
    loadSym(api->lib, "XSelectInput", &api->XSelectInput);
    loadSym(api->lib, "XGetWindowAttributes", &api->XGetWindowAttributes);
    loadSym(api->lib, "XInternAtom", &api->XInternAtom);
    loadSym(api->lib, "XSetWMProtocols", &api->XSetWMProtocols);
    loadSym(api->lib, "XFree", &api->XFree);
    loadSym(api->lib, "XPending", &api->XPending);
    loadSym(api->lib, "XNextEvent", &api->XNextEvent);
    loadSym(api->lib, "XGetInputFocus", &api->XGetInputFocus);
    loadSym(api->lib, "XSendEvent", &api->XSendEvent);
    loadSym(api->lib, "XCreatePixmap", &api->XCreatePixmap);
    loadSym(api->lib, "XFreePixmap", &api->XFreePixmap);

    /* 逐个检查（任一缺失 ⇒ 该 libX11 版本不满足本后端的最小需求） */
    struct Check {
        const void* fn;
        const char* name;
    } checks[] = {
        { reinterpret_cast<const void*>(api->XOpenDisplay), "XOpenDisplay" },
        { reinterpret_cast<const void*>(api->XCloseDisplay), "XCloseDisplay" },
        { reinterpret_cast<const void*>(api->XSync), "XSync" },
        { reinterpret_cast<const void*>(api->XFlush), "XFlush" },
        { reinterpret_cast<const void*>(api->XSetErrorHandler), "XSetErrorHandler" },
        { reinterpret_cast<const void*>(api->XScreenCount), "XScreenCount" },
        { reinterpret_cast<const void*>(api->XDisplayWidth), "XDisplayWidth" },
        { reinterpret_cast<const void*>(api->XDisplayHeight), "XDisplayHeight" },
        { reinterpret_cast<const void*>(api->XDefaultScreen), "XDefaultScreen" },
        { reinterpret_cast<const void*>(api->XDefaultRootWindow), "XDefaultRootWindow" },
        { reinterpret_cast<const void*>(api->XDefaultDepth), "XDefaultDepth" },
        { reinterpret_cast<const void*>(api->XBlackPixel), "XBlackPixel" },
        { reinterpret_cast<const void*>(api->XCreateWindow), "XCreateWindow" },
        { reinterpret_cast<const void*>(api->XDestroyWindow), "XDestroyWindow" },
        { reinterpret_cast<const void*>(api->XMapWindow), "XMapWindow" },
        { reinterpret_cast<const void*>(api->XUnmapWindow), "XUnmapWindow" },
        { reinterpret_cast<const void*>(api->XStoreName), "XStoreName" },
        { reinterpret_cast<const void*>(api->XFetchName), "XFetchName" },
        { reinterpret_cast<const void*>(api->XMoveResizeWindow), "XMoveResizeWindow" },
        { reinterpret_cast<const void*>(api->XGetGeometry), "XGetGeometry" },
        { reinterpret_cast<const void*>(api->XSelectInput), "XSelectInput" },
        { reinterpret_cast<const void*>(api->XGetWindowAttributes), "XGetWindowAttributes" },
        { reinterpret_cast<const void*>(api->XInternAtom), "XInternAtom" },
        { reinterpret_cast<const void*>(api->XSetWMProtocols), "XSetWMProtocols" },
        { reinterpret_cast<const void*>(api->XFree), "XFree" },
        { reinterpret_cast<const void*>(api->XPending), "XPending" },
        { reinterpret_cast<const void*>(api->XNextEvent), "XNextEvent" },
        { reinterpret_cast<const void*>(api->XGetInputFocus), "XGetInputFocus" },
        { reinterpret_cast<const void*>(api->XSendEvent), "XSendEvent" },
        { reinterpret_cast<const void*>(api->XCreatePixmap), "XCreatePixmap" },
        { reinterpret_cast<const void*>(api->XFreePixmap), "XFreePixmap" },
    };
    for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
        if (checks[i].fn == nullptr) {
            api->missing = checks[i].name;
            return;
        }
    }
}

/* 载入 API 表（dlopen 一次；进程生命周期内不 dlclose） */
X11Api loadApiTable() {
    X11Api api = {};
    api.lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (api.lib != nullptr) {
        loadAll(&api);
    }
    return api;
}

/* 进程级 API 表（**C++11 魔静态** ⇒ 初始化线程安全：多线程同时首次进入也只
   载入一次；不会出现两个线程各 dlopen 一份的竞态） */
const X11Api& apiTable() {
    static const X11Api api = loadApiTable();
    return api;
}

/* ── 平台侧窗口对象（X11 窗口记录） ──────────────────────────────────────── */
struct X11Backend;

struct X11WindowRec {
    Window       xid;       ///< X11 窗口 ID
    XgHandle     handle;    ///< 内核窗口句柄（**不透明令牌**：后端不铸造、不校验）
    X11Backend*  owner;     ///< 归属后端（白盒出口要靠它拿到 Display）
    int32_t      width;     ///< 最近已知的宽（物理像素）
    int32_t      height;    ///< 最近已知的高（物理像素）
    bool         mapped;    ///< 本后端**已请求**映射（平台侧映射意图）
};

/* ── 平台侧表面对象（X11 服务端侧 drawable） ──────────────────────────────── */
struct X11SurfaceRec {
    Pixmap   pixmap;    ///< 服务端侧 drawable
    uint32_t width;
    uint32_t height;
    uint32_t rebuildCount;
    bool     lost;
};

/* ── 原始事件队列容量（有界：溢出丢最旧并计数，与离屏后端同款） ─────────── */
#define X11_RAW_QUEUE_CAP 16u

/* ── 后端实例 ─────────────────────────────────────────────────────────────── */
#define X11_MAX_WINDOWS 32u  ///< 窗口表容量（有界：溢出即拒绝创建）

struct X11Backend {
    Display*       dpy;
    const X11Api*  api;
    Window         root;
    int            screen;
    int            depth;
    Atom           wmDelete;      ///< WM_DELETE_WINDOW（关闭请求的载体）
    Atom           wmProtocols;   ///< WM_PROTOCOLS（关闭请求的 ClientMessage 类型）
    XErrorHandler  prevHandler;   ///< 接管前的进程级错误处理器（销毁时还原）
    X11WindowRec*  windows[X11_MAX_WINDOWS];
    uint32_t       windowCount;
    XgRawEvent     rawQueue[X11_RAW_QUEUE_CAP];  ///< 原始事件队列（环形）
    uint32_t       rawHead;      ///< 队首下标
    uint32_t       rawCount;     ///< 队列长度
    uint32_t       rawDropped;   ///< 因溢出/被拒丢弃的事件数（如实计数）
};

/* 取后端实例 */
X11Backend* backendOf(void* backend) {
    return static_cast<X11Backend*>(backend);
}

/* 按 XID 找窗口记录 */
X11WindowRec* findByXid(X11Backend* backend, Window xid) {
    for (uint32_t i = 0; i < backend->windowCount; ++i) {
        if (backend->windows[i]->xid == xid) {
            return backend->windows[i];
        }
    }
    return nullptr;
}

/* 排入一条原始事件（队列有界：溢出丢最旧并如实计数） */
void enqueueRaw(X11Backend* backend, const XgRawEvent* event) {
    if (backend->rawCount >= X11_RAW_QUEUE_CAP) {
        backend->rawHead = (backend->rawHead + 1u) % X11_RAW_QUEUE_CAP;
        backend->rawCount -= 1u;
        backend->rawDropped += 1u;  /* 如实计数：丢了几条 */
    }
    const uint32_t tail = (backend->rawHead + backend->rawCount) % X11_RAW_QUEUE_CAP;
    backend->rawQueue[tail] = *event;
    backend->rawCount += 1u;
}

/* 取 DISPLAY 环境值（空串 = 未设置） */
const char* displayEnv() {
    const char* value = getenv("DISPLAY");
    return value != nullptr ? value : "";
}

/* ── 后端生命周期 ─────────────────────────────────────────────────────────── */
XgStatus x11Create(void** backendOut) {
    if (backendOut == nullptr) {
        return XG_BAD_PARAM;
    }
    const X11Api& api = apiTable();
    if (api.lib == nullptr) {
        return XG_PLATFORM_NO_DISPLAY;  /* libX11 不可 dlopen */
    }
    if (api.missing != nullptr) {
        return XG_PLATFORM_BACKEND_FAIL;  /* libX11 版本不满足最小需求 */
    }
    Display* dpy = api.XOpenDisplay(nullptr);
    if (dpy == nullptr) {
        return XG_PLATFORM_NO_DISPLAY;  /* 无 X 服务端 */
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(sizeof(X11Backend), &mem);
    if (st != XG_OK) {
        api.XCloseDisplay(dpy);
        return st;
    }
    X11Backend* backend = static_cast<X11Backend*>(mem);
    memset(backend, 0, sizeof(*backend));
    backend->api = &api;
    backend->dpy = dpy;
    backend->screen = api.XDefaultScreen(dpy);
    backend->root = api.XDefaultRootWindow(dpy);
    backend->depth = api.XDefaultDepth(dpy, backend->screen);
    backend->wmDelete = api.XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    backend->wmProtocols = api.XInternAtom(dpy, "WM_PROTOCOLS", False);
    backend->windowCount = 0u;
    backend->prevHandler = api.XSetErrorHandler(&x11ErrorHandler);
    *backendOut = backend;
    return XG_OK;
}

void x11Destroy(void* backend) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr) {
        return;
    }
    /* 窗口：先销毁服务端侧窗口（否则 X 服务端侧资源泄漏） */
    for (uint32_t i = 0; i < instance->windowCount; ++i) {
        instance->api->XDestroyWindow(instance->dpy, instance->windows[i]->xid);
        XgMem_Free(instance->windows[i]);
    }
    instance->windowCount = 0u;
    /* 还原进程级错误处理器（不把接管状态留给后续使用者） */
    instance->api->XSetErrorHandler(instance->prevHandler);
    instance->api->XCloseDisplay(instance->dpy);
    XgMem_Free(instance);
}

/* ── 显示器 ───────────────────────────────────────────────────────────────── */
int32_t x11DisplayCount(void* backend) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr) {
        return 0;
    }
    return instance->api->XScreenCount(instance->dpy);
}

XgStatus x11DisplayInfo(void* backend, int32_t index, XgDisplayDesc* out) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index < 0 || index >= instance->api->XScreenCount(instance->dpy)) {
        return XG_RANGE;
    }
    memset(out, 0, sizeof(*out));
    out->structSize = static_cast<int32_t>(sizeof(XgDisplayDesc));
    out->id = static_cast<uint32_t>(index) + 1u;
    /* X11 的屏**没有**虚拟桌面坐标（那是 XRandR 的活）⇒ 位置取原点 */
    out->boundsX = 0;
    out->boundsY = 0;
    out->boundsWidth = instance->api->XDisplayWidth(instance->dpy, index);
    out->boundsHeight = instance->api->XDisplayHeight(instance->dpy, index);
    /* 工作区：X11 没有"任务栏占位"的概念 ⇒ 与显示区同域 */
    out->workX = 0;
    out->workY = 0;
    out->workWidth = out->boundsWidth;
    out->workHeight = out->boundsHeight;
    /* 缩放：X11 无标准缩放协议（20 篇 §2.2）⇒ 恒 1.0 */
    out->scaleFactor = 1.0f;
    /* 刷新率：X11 无可靠来源（公共头明说）⇒ 0 = 未知（不是 0 Hz） */
    out->refreshRate = 0.0f;
    out->capabilities = XG_DISPLAY_CAP_MAIN;
    if (index == 0) {
        out->capabilities |= XG_DISPLAY_CAP_PRIMARY;
    }
    out->colorDepth = static_cast<uint32_t>(instance->api->XDefaultDepth(instance->dpy, index));
    char name[32];
    int32_t nameLen = 0;
    XgI_AppendText(name, static_cast<int32_t>(sizeof(name)), &nameLen, "x11-");
    name[nameLen] = '\0';
    char digits[8];
    int32_t n = 0;
    int32_t value = index;
    if (value == 0) {
        digits[n++] = '0';
    }
    while (value > 0 && n < 8) {
        digits[n++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    }
    for (int32_t i = n - 1; i >= 0; --i) {
        name[nameLen] = digits[i];
        ++nameLen;
        name[nameLen] = '\0';
    }
    XgI_CopyText(out->name, static_cast<int32_t>(sizeof(out->name)), name);
    return XG_OK;
}

/* ── 窗口 ─────────────────────────────────────────────────────────────────── */
XgStatus x11WindowCreate(void* backend, XgHandle handle, const XgWindowDesc* desc,
                         void** nativeOut) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || desc == nullptr || nativeOut == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->width < 0 || desc->height < 0) {
        return XG_BAD_PARAM;
    }
    if (instance->windowCount >= X11_MAX_WINDOWS) {
        return XG_PLATFORM_WINDOW_CREATE_FAIL;  /* 窗口表已满（资源不足） */
    }
    XSetWindowAttributes attrs;
    memset(&attrs, 0, sizeof(attrs));
    attrs.background_pixel = instance->api->XBlackPixel(instance->dpy, instance->screen);
    /* ⚠ ClientMessage（WM_DELETE_WINDOW 走它）在 X 协议里**没有事件掩码位**
     *   （X.h 的掩码表里没有 ClientMask）⇒ 它总是投递给**创建该窗口的客户端**
     *   ⇒ 这里订阅哪些掩码与"收不收得到关闭请求"无关（但仍需订阅
     *   StructureNotify 才能收到尺寸变化）。 */
    attrs.event_mask = ExposureMask | StructureNotifyMask | KeyPressMask | KeyReleaseMask |
                       ButtonPressMask | ButtonReleaseMask | PointerMotionMask |
                       FocusChangeMask | PropertyChangeMask;
    const unsigned long valuemask = CWBackPixel | CWEventMask;
    const Window xid = instance->api->XCreateWindow(
        instance->dpy, instance->root, desc->x, desc->y,
        static_cast<unsigned int>(desc->width), static_cast<unsigned int>(desc->height),
        0u, instance->depth, InputOutput, CopyFromParent, valuemask, &attrs);
    if (xid == 0) {
        return XG_PLATFORM_WINDOW_CREATE_FAIL;
    }
    /* 事件订阅（显式再来一次：CWEventMask 已设，双保险） */
    instance->api->XSelectInput(instance->dpy, xid, attrs.event_mask);
    /* 关闭请求：WM_DELETE_WINDOW（04 篇 §5 第 25 行：X11 用 ClientMessage） */
    Atom protocols[1];
    protocols[0] = instance->wmDelete;
    instance->api->XSetWMProtocols(instance->dpy, xid, protocols, 1);
    if (desc->title != nullptr) {
        instance->api->XStoreName(instance->dpy, xid, desc->title);
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(sizeof(X11WindowRec), &mem);
    if (st != XG_OK) {
        instance->api->XDestroyWindow(instance->dpy, xid);
        return st;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(mem);
    /* ⚠ **必须清零**：分配器**不**保证零初始化 ⇒ 未清零的 `mapped` 是垃圾值
       ⇒ "可见位"会随机为真（实测：非消毒器构建因内存模式恰好为零而掩盖，
       ASan 构建当场暴露）。 */
    memset(record, 0, sizeof(*record));
    record->xid = xid;
    record->handle = handle;  /* 不透明令牌：后端不铸造、不校验 */
    record->owner = instance;
    record->width = desc->width;
    record->height = desc->height;
    instance->windows[instance->windowCount] = record;
    instance->windowCount += 1u;
    *nativeOut = record;
    return XG_OK;
}

XgStatus x11WindowDestroy(void* backend, void* native) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_STALE_HANDLE;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    uint32_t index = instance->windowCount;
    for (uint32_t i = 0; i < instance->windowCount; ++i) {
        if (instance->windows[i] == record) {
            index = i;
            break;
        }
    }
    if (index == instance->windowCount) {
        return XG_STALE_HANDLE;  /* 不在本后端的窗口表里 */
    }
    instance->api->XDestroyWindow(instance->dpy, record->xid);
    for (uint32_t i = index + 1u; i < instance->windowCount; ++i) {
        instance->windows[i - 1u] = instance->windows[i];
    }
    instance->windowCount -= 1u;
    XgMem_Free(record);
    return XG_OK;
}

XgStatus x11WindowShow(void* backend, void* native, uint32_t flags) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_STALE_HANDLE;
    }
    if (flags != 0u) {
        return XG_BAD_PARAM;  /* 保留位必须为 0 */
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    instance->api->XMapWindow(instance->dpy, record->xid);
    /* ⚠ **同步一次**（XSync）：内核在 Show 之后会**回读**平台的状态位来写它的
       镜像 ⇒ 不同步的话，回读可能早于服务端处理映射请求 ⇒ "显示成功却读作
       不可见"（同一语义两个出口自相矛盾）。 */
    instance->api->XSync(instance->dpy, False);
    record->mapped = true;
    return XG_OK;
}

XgStatus x11WindowHide(void* backend, void* native) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_STALE_HANDLE;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    instance->api->XUnmapWindow(instance->dpy, record->xid);
    instance->api->XSync(instance->dpy, False);
    record->mapped = false;
    return XG_OK;
}

XgStatus x11WindowSetTitle(void* backend, void* native, const char* utf8) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_STALE_HANDLE;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    if (utf8 == nullptr) {
        utf8 = "";
    }
    instance->api->XStoreName(instance->dpy, record->xid, utf8);
    instance->api->XFlush(instance->dpy);
    return XG_OK;
}

XgStatus x11WindowAskTitle(void* backend, void* native, char* buf, int32_t cap, int32_t* len) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_STALE_HANDLE;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    char* name = nullptr;
    if (instance->api->XFetchName(instance->dpy, record->xid, &name) == 0 || name == nullptr) {
        /* 服务端侧没有 WM_NAME ⇒ 如实报"没有"，且**不写出参** */
        return XG_NOT_FOUND;
    }
    const XgStatus st = XgI_CopyTwoStage(buf, cap, len, name);
    instance->api->XFree(name);
    return st;
}

XgStatus x11WindowSetBounds(void* backend, void* native, int32_t x, int32_t y,
                            int32_t width, int32_t height) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_BAD_PARAM;
    }
    if (width < 0 || height < 0) {
        return XG_BAD_PARAM;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    instance->api->XMoveResizeWindow(instance->dpy, record->xid, x, y,
                                     static_cast<unsigned int>(width),
                                     static_cast<unsigned int>(height));
    /* ⚠ **同步一次**（XSync）：请求必须先到服务端，否则随后的几何回读拿到的是
       旧值（"改完尺寸还是旧尺寸"）。
       ⚠ **实测（WSLg/Xwayland + weston）**：改完尺寸后，服务端的**实际**几何
       **不会立刻生效**——重父化窗口管理器要走一轮"客户端改尺寸 ⇒ WM 重新布局"
       的往返（实测：立即回读是旧尺寸，约 1 秒后才变成新尺寸）⇒ 因此**不能**
       用"改完立刻回读"来判定尺寸变化（否则永远判成"没变"）。
       ⇒ 尺寸变化事件用**请求值**排入（与离屏后端同款：上层要的是"我改成了
       这么大"）；若窗口管理器随后给出别的实际尺寸，事件泵的 ConfigureNotify
       路径会再报一次**实际**尺寸（与请求值相同则被去重，不会重复报）。 */
    instance->api->XSync(instance->dpy, False);
    if (width != record->width || height != record->height) {
        record->width = width;
        record->height = height;
        XgRawEvent event;
        memset(&event, 0, sizeof(event));
        event.kind = XG_RAW_EVENT_WINDOW_RESIZED;
        event.window = record->handle;
        event.x = x;
        event.y = y;
        event.width = width;
        event.height = height;
        event.timeUs = 0u;  /* X 的事件时钟不是内核的微秒单调时钟域 ⇒ 不编造 */
        enqueueRaw(instance, &event);
    }
    return XG_OK;
}

XgStatus x11WindowAskBounds(void* backend, void* native, int32_t* x, int32_t* y,
                            int32_t* width, int32_t* height) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_BAD_PARAM;
    }
    if (x == nullptr || y == nullptr || width == nullptr || height == nullptr) {
        return XG_BAD_PARAM;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    Window root = 0;
    int rx = 0;
    int ry = 0;
    unsigned int w = 0u;
    unsigned int h = 0u;
    unsigned int border = 0u;
    unsigned int depth = 0u;
    if (instance->api->XGetGeometry(instance->dpy, record->xid, &root, &rx, &ry, &w, &h,
                                   &border, &depth) == 0) {
        return XG_PLATFORM_WINDOW_LOST;  /* 服务端侧窗口已消失 */
    }
    *x = rx;
    *y = ry;
    *width = static_cast<int32_t>(w);
    *height = static_cast<int32_t>(h);
    return XG_OK;
}

XgStatus x11WindowAskState(void* backend, void* native, uint32_t* state) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_BAD_PARAM;
    }
    if (state == nullptr) {
        return XG_BAD_PARAM;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    uint32_t bits = 0u;
    /* 服务端侧窗口已经不在了（XID 失效）⇒ 如实报"窗口已丢失"，不猜状态 */
    XWindowAttributes attrs;
    memset(&attrs, 0, sizeof(attrs));
    if (instance->api->XGetWindowAttributes(instance->dpy, record->xid, &attrs) == 0) {
        return XG_PLATFORM_WINDOW_LOST;
    }
    /* 可见位取**平台侧映射状态**（本后端已请求映射且未被取消），与服务端侧的
       `map_state` 同口径（离屏后端也是平台侧记录）：重父化窗口管理器下，服务端
       的 map_state 有"未映射 → 重父化 → 已映射"的过渡态（实测：映射后立刻读是
       IsUnmapped，1 秒后才是 IsViewable）⇒ 直接读它会让"显示后立刻读作不可见"。
       ⚠ 这**不是**"可见"的最终事实（最终事实由窗口管理器决定），但它是平台侧
       能确定的唯一事实 ⇒ 报它，并对"平台已接受映射"负责。 */
    if (record->mapped) {
        bits |= XG_WINDOW_STATE_VISIBLE;
    }
    /* 焦点：XGetInputFocus 给的是**当前**焦点窗口 */
    Window focus = 0;
    int revert = 0;
    if (instance->api->XGetInputFocus(instance->dpy, &focus, &revert) != 0) {
        (void)revert;
        if (focus == record->xid) {
            bits |= XG_WINDOW_STATE_FOCUSED;
        }
    }
    *state = bits;
    return XG_OK;
}

XgStatus x11WindowAskNative(void* backend, void* native, const void** out) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_STALE_HANDLE;
    }
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    /* X11 有**真实窗口后端** ⇒ 原生句柄就是 XID（借用，不释放） */
    *out = reinterpret_cast<const void*>(static_cast<uintptr_t>(record->xid));
    return XG_OK;
}

/* ── 表面（服务端侧 drawable；没有 CPU 可见像素） ─────────────────────────── */
XgStatus x11SurfaceCreate(void* backend, const XgSurfaceDesc* desc, void** nativeOut,
                          XgSurfaceGeometry* geom) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || desc == nullptr || nativeOut == nullptr || geom == nullptr) {
        return XG_BAD_PARAM;
    }
    if (desc->isWindow != 0u || (desc->usage & XG_SURFACE_USAGE_WINDOW) != 0u) {
        /* 公共面 `XgSurfaceDesc` **没有**"绑定窗口"字段 ⇒ 本后端无法把表面
           绑到窗口上 ⇒ 如实拒绝（与离屏后端同款理由，不做半吊子实现）。 */
        return XG_PLATFORM_WINDOW_CREATE_FAIL;
    }
    if (desc->width == 0u || desc->height == 0u) {
        return XG_RANGE;
    }
    const uint32_t known = XG_SURFACE_FORMAT_R8G8B8A8 | XG_SURFACE_FORMAT_B8G8R8A8 |
                           XG_SURFACE_FORMAT_SRGB;
    if ((desc->format & ~known) != 0u) {
        return XG_UNSUPPORTED;  /* 服务端侧 drawable 只有颜色缓冲 */
    }
    const Pixmap pixmap = instance->api->XCreatePixmap(
        instance->dpy, instance->root, desc->width, desc->height,
        static_cast<unsigned int>(instance->depth));
    if (pixmap == 0) {
        return XG_PLATFORM_NO_SURFACE;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(sizeof(X11SurfaceRec), &mem);
    if (st != XG_OK) {
        instance->api->XFreePixmap(instance->dpy, pixmap);
        return st;
    }
    X11SurfaceRec* surface = static_cast<X11SurfaceRec*>(mem);
    memset(surface, 0, sizeof(*surface));
    surface->pixmap = pixmap;
    surface->width = desc->width;
    surface->height = desc->height;
    surface->rebuildCount = 0u;
    surface->lost = false;

    geom->width = surface->width;
    geom->height = surface->height;
    /* ⚠ 无 CPU 可见缓冲 ⇒ 步长/字节数/每像素字节数**如实报 0**
       （编一个假的步长会让上层按它算偏移 ⇒ 越界读）。 */
    geom->bytesPerPixel = 0u;
    geom->stride = 0u;
    geom->format = (desc->format & XG_SURFACE_FORMAT_SRGB) != 0u
                        ? (XG_SURFACE_FORMAT_R8G8B8A8 | XG_SURFACE_FORMAT_SRGB)
                        : XG_SURFACE_FORMAT_R8G8B8A8;
    geom->pixelOrder = XG_PIXEL_ORDER_RGBA;
    geom->rebuildCount = 0u;
    geom->byteSize = 0u;
    *nativeOut = surface;
    return XG_OK;
}

XgStatus x11SurfaceDestroy(void* backend, void* native) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_STALE_HANDLE;
    }
    X11SurfaceRec* surface = static_cast<X11SurfaceRec*>(native);
    instance->api->XFreePixmap(instance->dpy, surface->pixmap);
    XgMem_Free(surface);
    return XG_OK;
}

XgStatus x11SurfaceResize(void* backend, void* native, uint32_t width, uint32_t height,
                           XgSurfaceGeometry* geom) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr || geom == nullptr) {
        return XG_BAD_PARAM;
    }
    if (width == 0u || height == 0u) {
        return XG_RANGE;
    }
    X11SurfaceRec* surface = static_cast<X11SurfaceRec*>(native);
    /* 先建新的再建旧的：失败时旧 drawable 保持有效（回滚语义） */
    const Pixmap pixmap = instance->api->XCreatePixmap(
        instance->dpy, instance->root, width, height,
        static_cast<unsigned int>(instance->depth));
    if (pixmap == 0) {
        return XG_PLATFORM_NO_SURFACE;
    }
    instance->api->XFreePixmap(instance->dpy, surface->pixmap);
    surface->pixmap = pixmap;
    surface->width = width;
    surface->height = height;
    surface->rebuildCount += 1u;

    geom->width = surface->width;
    geom->height = surface->height;
    geom->bytesPerPixel = 0u;
    geom->stride = 0u;
    geom->format = XG_SURFACE_FORMAT_R8G8B8A8;
    geom->pixelOrder = XG_PIXEL_ORDER_RGBA;
    geom->rebuildCount = surface->rebuildCount;
    geom->byteSize = 0u;
    return XG_OK;
}

XgStatus x11SurfacePresent(void* backend, void* native, uint32_t flags) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr) {
        return XG_STALE_HANDLE;
    }
    const uint32_t known = XG_SURFACE_PRESENT_VSYNC | XG_SURFACE_PRESENT_DISCARD |
                           XG_SURFACE_PRESENT_RECT;
    if ((flags & ~known) != 0u) {
        return XG_BAD_PARAM;
    }
    if ((flags & XG_SURFACE_PRESENT_RECT) != 0u) {
        /* 公共 API 没有矩形参数（契约缺口）⇒ 无法兑现"只呈现指定区域" */
        return XG_UNSUPPORTED;
    }
    /* X11 无 VSync 能力 ⇒ 降级为**立即返回**（绝不阻塞 UI 线程，04 篇 §8.2）；
       呈现的实质动作是把请求刷给服务端（XFlush）。 */
    instance->api->XFlush(instance->dpy);
    return XG_OK;
}

XgStatus x11SurfaceAskLost(void* backend, void* native, bool* lost) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || native == nullptr || lost == nullptr) {
        return XG_BAD_PARAM;
    }
    const X11SurfaceRec* surface = static_cast<const X11SurfaceRec*>(native);
    *lost = surface->lost;
    return XG_OK;
}

const void* x11SurfaceNative(void* backend, void* native) {
    (void)backend;
    (void)native;
    /* ⚠ **不发布** `XG_PLATFORM_CAP_SURFACE_NATIVE` ⇒ 这里也**不得**交出
       drawable：否则公共面 `XgSurface_AskNativeHandle` 会把 XID 当"原生句柄"
       交出去，而能力位说"本平台不暴露原生句柄" ⇒ 能力位与实际行为分叉
       （04 篇 §3.1：能力位是"能不能"，少报与虚报同样是错）。
       drawable ID 走**白盒**出口 `XgI_X11SurfaceDrawable`（诊断/测试用）。 */
    return nullptr;
}

XgStatus x11SurfacePixels(void* backend, void* native, const void** outPixels,
                          uint32_t* outStride) {
    (void)backend;
    (void)native;
    (void)outStride;
    if (outPixels == nullptr) {
        return XG_BAD_PARAM;
    }
    /* X11 的绘制目标在**服务端** ⇒ 客户端没有 CPU 可见像素 ⇒ 如实说做不到，
       且**不写出参**（绝不交出半写状态）。 */
    return XG_UNSUPPORTED;
}

/* ── 主题：X11 没有原生主题（20 篇 §2.3：读 GTK settings 格式脆弱 ⇒ 不做） ── */
XgStatus x11ThemePalette(void* backend, XgPalette* out) {
    (void)backend;
    (void)out;
    return XG_UNSUPPORTED;  /* 无系统主题 ⇒ 内核内置主题兜底 */
}

XgStatus x11ThemeFont(void* backend, const XgThemeFont* req, XgThemeFont* out) {
    (void)backend;
    (void)req;
    (void)out;
    return XG_UNSUPPORTED;
}

XgStatus x11ThemeIcon(void* backend, uint32_t iconId, XgThemeIconInfo* out) {
    (void)backend;
    (void)iconId;
    (void)out;
    return XG_UNSUPPORTED;
}

XgStatus x11ThemePixelMetric(void* backend, uint32_t metricId, int32_t* out) {
    (void)backend;
    (void)metricId;
    (void)out;
    return XG_UNSUPPORTED;
}

uint64_t x11ThemeGeneration(void* backend) {
    (void)backend;
    return 0u;  /* 无平台主题 ⇒ 无主题代次（不是"第 0 代的主题"） */
}

/* ── 光标：vtable 的 cursorSet **没有窗口参数** ⇒ 无处施加 ⇒ 如实说做不到 ──── */
XgStatus x11CursorCreate(void* backend, const XgCursorDesc* desc, void** nativeOut) {
    (void)backend;
    (void)desc;
    (void)nativeOut;
    return XG_UNSUPPORTED;  /* 自定义光标图像不在本批范围 ⇒ 内核形状表兜底 */
}

XgStatus x11CursorSet(void* backend, void* native) {
    (void)backend;
    (void)native;
    return XG_UNSUPPORTED;
}

/* ── 剪贴板：X11 剪贴板需要"拥有者窗口 + TARGETS 协商 + INCR 分块"（20 篇
 *    §2.5 的坑位 18/19）⇒ 本批不实现，如实说做不到（内核进程内剪贴板仍可用）。 ── */
XgStatus x11ClipboardSet(void* backend, uint32_t fmt, const void* data, int32_t bytes) {
    (void)backend;
    (void)fmt;
    (void)data;
    (void)bytes;
    return XG_UNSUPPORTED;
}

XgStatus x11ClipboardGet(void* backend, uint32_t fmt, void* buf, int32_t cap, int32_t* len) {
    (void)backend;
    (void)fmt;
    (void)buf;
    (void)cap;
    (void)len;
    return XG_UNSUPPORTED;
}

XgStatus x11ClipboardFormats(void* backend, uint32_t* mask) {
    (void)backend;
    (void)mask;
    return XG_UNSUPPORTED;
}

XgStatus x11ClipboardClear(void* backend) {
    (void)backend;
    return XG_UNSUPPORTED;
}

/* ── 原始设备：X 服务器的**核心设备**（键盘 + 指针）恒存在 ───────────────── */
int32_t x11DeviceCount(void* backend) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr) {
        return 0;
    }
    return 2;  /* 核心键盘 + 核心指针（X11 恒有；无 XI2 扩展枚举） */
}

XgStatus x11DeviceInfo(void* backend, int32_t index, XgInputDeviceInfo* out) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (index < 0 || index > 1) {
        return XG_RANGE;  /* 无设备：任何越界下标都越界 */
    }
    memset(out, 0, sizeof(*out));
    out->id = static_cast<uint32_t>(index) + 1u;
    out->isHotPluggable = 0u;
    if (index == 0) {
        out->type = XG_DEV_KEYBOARD;
        out->capabilities = XG_INPUT_DEVICE_CAP_REPEAT;
        XgI_CopyText(out->name, static_cast<int32_t>(sizeof(out->name)), "x11-keyboard");
    } else {
        out->type = XG_DEV_POINTER;
        out->capabilities = XG_INPUT_DEVICE_CAP_WHEEL;
        XgI_CopyText(out->name, static_cast<int32_t>(sizeof(out->name)), "x11-pointer");
    }
    return XG_OK;
}

/* ── 事件泵：X11 原始事件 → L1 原始事件通道（**不造 XgEvent**） ───────────── */
XgStatus x11PumpEvents(void* backend, int32_t timeoutMs, int32_t* handled) {
    X11Backend* instance = backendOf(backend);
    if (instance == nullptr || handled == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 契约：后端**不**自己等待到 timeoutMs 之外（04 篇 §4.3 的 Q7：等待由事件
       循环做）⇒ 只把**已到达**的事件取干净，立即返回。 */
    (void)timeoutMs;
    /* ① 取干服务端侧事件并翻译成原始事件（入队） */
    while (instance->api->XPending(instance->dpy) > 0) {
        XEvent event;
        memset(&event, 0, sizeof(event));
        instance->api->XNextEvent(instance->dpy, &event);
        XgRawEvent raw;
        memset(&raw, 0, sizeof(raw));
        bool hasEvent = false;
        if (event.type == ConfigureNotify) {
            X11WindowRec* record = findByXid(instance, event.xconfigure.window);
            if (record != nullptr) {
                const int32_t width = static_cast<int32_t>(event.xconfigure.width);
                const int32_t height = static_cast<int32_t>(event.xconfigure.height);
                /* 尺寸确实变了才报（同一尺寸的重复通知不是"变化"） */
                if (width != record->width || height != record->height) {
                    record->width = width;
                    record->height = height;
                    raw.kind = XG_RAW_EVENT_WINDOW_RESIZED;
                    raw.window = record->handle;
                    raw.x = event.xconfigure.x;
                    raw.y = event.xconfigure.y;
                    raw.width = width;
                    raw.height = height;
                    hasEvent = true;
                }
            }
        } else if (event.type == ClientMessage) {
            if (event.xclient.data.l[0] == static_cast<long>(instance->wmDelete)) {
                X11WindowRec* record = findByXid(instance, event.xclient.window);
                if (record != nullptr) {
                    raw.kind = XG_RAW_EVENT_WINDOW_CLOSE_REQ;
                    raw.window = record->handle;
                    hasEvent = true;
                }
            }
        }
        if (!hasEvent) {
            continue;
        }
        /* ⚠ 时间戳：X11 的 `XEvent.time` 是**服务端时钟**（毫秒），不是内核的
           微秒单调时钟域 ⇒ 不编造（留 0 = 未知），由 L5 用自己的时钟补。 */
        raw.timeUs = 0u;
        enqueueRaw(instance, &raw);
    }
    /* ② 把队列里的原始事件送给注入口（**平台层不造 `XgEvent`**） */
    int32_t sent = 0;
    while (instance->rawCount > 0u) {
        const XgStatus st = XgI_PlatformPostRawEvent(&instance->rawQueue[instance->rawHead]);
        if (st != XG_OK) {
            if (!XgI_PlatformHasEventSink()) {
                /* **无人注册注入口** ⇒ 事件留在队列里等它注册；**不**假装送达
                   （`handled` 不增，事件也不丢）。 */
                break;
            }
            /* ⚠ **注入口拒绝** ⇒ **丢弃**该事件并计数，然后**继续**送下一条：
               拒绝者若恒拒某事件，把它留在队头会**永久堵住整个队列**。 */
            instance->rawHead = (instance->rawHead + 1u) % X11_RAW_QUEUE_CAP;
            instance->rawCount -= 1u;
            instance->rawDropped += 1u;
            continue;
        }
        instance->rawHead = (instance->rawHead + 1u) % X11_RAW_QUEUE_CAP;
        instance->rawCount -= 1u;
        ++sent;
    }
    *handled = sent;
    return XG_OK;
}

/* ── 操作表（04 篇 §4.2 的形态；op 可空 = 该后端不提供该能力） ───────────── */
const XgBackendOps kX11Ops = {
    "x11",
    /* 能力位：**只报真有的**。有真实窗口 ⇒ WINDOW_NATIVE；能建多个窗口、能程序化
       改尺寸 ⇒ WINDOW_MULTI/WINDOW_RESIZE；有服务端侧离屏 drawable ⇒
       SURFACE_OFFSCREEN。**不**发布 SURFACE_NATIVE（无 CPU 像素、非原生句柄）、
       THEME_NATIVE（X11 无原生主题）、CURSOR_CUSTOM（未实现自定义光标图像）、
       CLIPBOARD_HTML（未实现系统剪贴板）、SURFACE_VSYNC（X11 无 VSync）、
       INPUT_PEN/INPUT_TOUCH（X11 核心设备只有键鼠）、SCALE_*（X11 无标准缩放
       协议）、DISPLAY_HOTPLUG（未接 XRandR）、WINDOW_TRANSPARENT/WINDOW_NO_DECOR
       （依赖合成器/窗口管理器）。 */
    static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_MULTI) |
        static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_RESIZE) |
        static_cast<uint64_t>(XG_PLATFORM_CAP_WINDOW_NATIVE) |
        static_cast<uint64_t>(XG_PLATFORM_CAP_SURFACE_OFFSCREEN),
    x11Create,
    x11Destroy,
    x11DisplayCount,
    x11DisplayInfo,
    /* 窗口（十个） */
    x11WindowCreate,
    x11WindowDestroy,
    x11WindowShow,
    x11WindowHide,
    x11WindowSetTitle,
    x11WindowAskTitle,
    x11WindowSetBounds,
    x11WindowAskBounds,
    x11WindowAskState,
    x11WindowAskNative,
    /* 表面 */
    x11SurfaceCreate,
    x11SurfaceDestroy,
    x11SurfaceResize,
    x11SurfacePresent,
    x11SurfaceAskLost,
    x11SurfaceNative,
    x11SurfacePixels,
    /* 主题（五个） */
    x11ThemePalette,
    x11ThemeFont,
    x11ThemeIcon,
    x11ThemePixelMetric,
    x11ThemeGeneration,
    /* 光标（两个） */
    x11CursorCreate,
    x11CursorSet,
    /* 剪贴板（四个） */
    x11ClipboardSet,
    x11ClipboardGet,
    x11ClipboardFormats,
    x11ClipboardClear,
    /* 原始设备（两个） */
    x11DeviceCount,
    x11DeviceInfo,
    /* 事件源 */
    x11PumpEvents,
};

#endif /* XGUI_X11_ENABLED */

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 *  公共出口（编译期有 X11 支持 / 无 X11 支持两套）
 * ═══════════════════════════════════════════════════════════════════════════ */

#if defined(XGUI_X11_ENABLED)

bool XgI_X11Compiled(void) {
    return true;
}

const char* XgI_X11UnavailableNote(void) {
    return "";
}

XgStatus XgI_X11Probe(int32_t mode, char* reason, int32_t reasonCap) {
    reasonReset(reason, reasonCap);
    if (mode == XG_I_X11_PROBE_AUTO) {
        /* 自动选中需要**显式同意**：X11 会话常与 Wayland 会话并存（WSLg 两者
           都有）⇒ "默认用哪个后端"是产品策略，不该由本后端单方面决定；
           且本后端**还没有 CPU 可见像素**，当前渲染管线用不了它。 */
        const char* flag = getenv("XGUI_X11_AUTO");
        if (flag == nullptr || flag[0] == '\0' || flag[0] != '1') {
            reasonAppend(reason, reasonCap,
                         "auto-selection disabled (set XGUI_X11_AUTO=1 to allow)");
            return XG_UNSUPPORTED;
        }
    }
    const char* display = getenv("DISPLAY");
    if (display == nullptr || display[0] == '\0') {
        reasonAppend(reason, reasonCap, "DISPLAY is not set");
        return XG_PLATFORM_NO_DISPLAY;
    }
    const X11Api& api = apiTable();
    if (api.lib == nullptr) {
        const char* err = dlerror();
        reasonAppend(reason, reasonCap, "dlopen(libX11.so.6) failed: ");
        reasonAppend(reason, reasonCap, err != nullptr ? err : "unknown error");
        return XG_PLATFORM_NO_DISPLAY;
    }
    if (api.missing != nullptr) {
        reasonAppend(reason, reasonCap, "libX11.so.6 lacks symbol: ");
        reasonAppend(reason, reasonCap, api.missing);
        return XG_PLATFORM_NO_DISPLAY;
    }
    Display* dpy = api.XOpenDisplay(nullptr);
    if (dpy == nullptr) {
        reasonAppend(reason, reasonCap, "DISPLAY=");
        reasonAppend(reason, reasonCap, displayEnv());
        reasonAppend(reason, reasonCap, ": XOpenDisplay failed (no X server reachable)");
        return XG_PLATFORM_NO_DISPLAY;
    }
    api.XCloseDisplay(dpy);
    return XG_OK;
}

const XgBackendOps* XgI_X11Ops(void) {
    return &kX11Ops;
}

XgStatus XgI_X11WindowDrawable(void* native, uint64_t* outXid) {
    if (native == nullptr || outXid == nullptr) {
        return XG_BAD_PARAM;
    }
    const X11WindowRec* record = static_cast<const X11WindowRec*>(native);
    *outXid = static_cast<uint64_t>(record->xid);
    return XG_OK;
}XgStatus XgI_X11SurfaceDrawable(void* native, uint64_t* outXid) {
    if (native == nullptr || outXid == nullptr) {
        return XG_BAD_PARAM;
    }
    const X11SurfaceRec* surface = static_cast<const X11SurfaceRec*>(native);
    *outXid = static_cast<uint64_t>(surface->pixmap);
    return XG_OK;
}

XgStatus XgI_X11SimulateCloseRequest(void* native) {
    if (native == nullptr) {
        return XG_BAD_PARAM;
    }
    X11WindowRec* record = static_cast<X11WindowRec*>(native);
    X11Backend* instance = record->owner;
    if (instance == nullptr) {
        return XG_STALE_HANDLE;
    }
    /* 构造窗口管理器发来的那类 ClientMessage（WM_PROTOCOLS / WM_DELETE_WINDOW） */
    XEvent event;
    memset(&event, 0, sizeof(event));
    event.xclient.type = ClientMessage;
    event.xclient.window = record->xid;
    event.xclient.message_type = instance->wmProtocols;
    event.xclient.format = 32;
    event.xclient.data.l[0] = static_cast<long>(instance->wmDelete);
    event.xclient.data.l[1] = CurrentTime;
    /* propagate=False + event_mask=0 ⇒ 直接送给创建该窗口的客户端（我们自己） */
    instance->api->XSendEvent(instance->dpy, record->xid, False, 0L, &event);
    /* ⚠ **同步一次**（XSync，不是 XFlush）：事件投递是**异步**的 ⇒ 只 flush 的话，
       事件可能还没进队列，紧接着 pump 就取不到（"模拟的关闭请求收不到"）。 */
    instance->api->XSync(instance->dpy, False);
    return XG_OK;
}

#else /* !XGUI_X11_ENABLED —— 空实现（无 X11 开发头） */

bool XgI_X11Compiled(void) {
    return false;
}

const char* XgI_X11UnavailableNote(void) {
    return "compiled without X11 development headers";
}

XgStatus XgI_X11Probe(int32_t mode, char* reason, int32_t reasonCap) {
    (void)mode;
    reasonReset(reason, reasonCap);
    reasonAppend(reason, reasonCap, "compiled without X11 development headers");
    return XG_UNSUPPORTED;
}

const XgBackendOps* XgI_X11Ops(void) {
    return nullptr;
}

XgStatus XgI_X11WindowDrawable(void* native, uint64_t* outXid) {
    (void)native;
    (void)outXid;
    return XG_UNSUPPORTED;
}

XgStatus XgI_X11SurfaceDrawable(void* native, uint64_t* outXid) {
    (void)native;
    (void)outXid;
    return XG_UNSUPPORTED;
}

XgStatus XgI_X11SimulateCloseRequest(void* native) {
    (void)native;
    return XG_UNSUPPORTED;
}

#endif /* XGUI_X11_ENABLED */
