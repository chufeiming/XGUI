/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestBatch9bSurfaceGeometry.cpp
 *  模块:   tests（单元测试） / platform（L1 平台抽象）/ batch9b（批次 9b 真调用）
 *  职责:   批次 9b 议题三公共面 API（`XgSurface_AskGeometry` / `XgSurface_Resize`）
 *          与几何类型 `XgSurfaceGeometry` 迁入公共面的**真调用**行为断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **契约钉子与行为钉子分工**：公共头的 ABI 契约（符号存在 / 签名逐字一致 /
 *      字段偏移 / 宏值）由 `tests/Unit/TestHeaders.cpp`（**契约组**）钉住；本
 *      文件钉**行为**——"迁入后的公共面**真能用**"且"失败时返回**真实错误码**、
 *      **不写出参**"。**本文件只 include 公共头**（`XGUI/Platform/Surface.h`）
 *      ⇒ 它能跑通，就证明**几何类型与两个导出确实在公共面可达**（若它们仍只在
 *      层内私有面，本文件**编不过**）⇒ 这是"迁入"而非"复制"的机器证据。
 *
 *      **失败必须是真错误码，不是伪成功**：两个导出的内部实现**均已存在**
 *      ⇒ 公共面是**薄转发** ⇒ **不落** `XG_NOT_IMPLEMENTED` 桩 ⇒ 钉子**不能**
 *      写成"调用必失败"（那会与真实实现直接矛盾、且是假判据）；改为钉
 *      「**失败 ⇒ 精确错误码**」＋「**满足前置条件 ⇒ 必成功**」。
 *
 *      **平台实例是进程级的**：它由 `XgPlatform_Initialize` 建立、被
 *      `XgPlatform_Shutdown` 清除 ⇒ 用例之间**必须**自己复位（`resetPlatform`）
 *      ⇒ 否则"有无后端"这一前置会被别的用例改写 ⇒ 断言将不可复现。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（平台公共头）、core/status、core/handle
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（批次 9b 公共面冻结的**真调用**行为测试：
 *                      几何查询 ⇒ 尺寸/步长/格式/像素序/字节数如实报告；
 *                      尺寸变更 ⇒ 重建缓冲 ＋ 明确报告新几何；空出参 ⇒
 *                      `XG_BAD_PARAM`；零尺寸 ⇒ `XG_RANGE`；失败 ⇒ **不写出参**）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"

namespace {

/* 复位平台实例（幂等）：用例之间**不共享**平台状态。 */
void resetPlatform() {
    XgPlatform_Shutdown();
}

/* 以默认选项初始化平台（自动选择后端；无 DISPLAY 时落到离屏后端）。 */
XgStatus startPlatform() {
    XgPlatform_Shutdown();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    opts.platformName = nullptr;
    opts.appName = "xgui-batch9b-surface-geometry-test";
    return XgPlatform_Initialize(&opts);
}

/* 造一份合法的离屏表面描述（64x32 RGBA，可回读）。 */
void makeSurfaceDesc(XgSurfaceDesc* desc) {
    memset(desc, 0, sizeof(*desc));
    desc->structSize = static_cast<int32_t>(sizeof(*desc));
    desc->width = 64u;
    desc->height = 32u;
    desc->format = XG_SURFACE_FORMAT_R8G8B8A8;
    desc->usage = XG_SURFACE_USAGE_RENDER | XG_SURFACE_USAGE_READBACK;
    desc->isWindow = 0u;
}

/* 哨兵缓冲：用于检验"失败路径不写出参"（**逐字节**比对，不是"值没变就算"）。 */
void fillSentinel(XgSurfaceGeometry* geom) {
    memset(geom, 0xA5, sizeof(*geom));
}

bool sameBytes(const XgSurfaceGeometry* a, const XgSurfaceGeometry* b) {
    return memcmp(a, b, sizeof(XgSurfaceGeometry)) == 0;
}

} // namespace

/* ── 几何查询：公共面必须能问出**全部**几何事实 ───────────────────────────── */

XG_TEST(PlatformBatch9b, PublicGeometryReportsSurfaceFacts) {
    /* 前置：有后端（离屏后端恒可用 ⇒ 初始化必成功）。 */
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));
    CHECK(surface != XG_HANDLE_NULL);

    XgSurfaceGeometry geom;
    memset(&geom, 0, sizeof(geom));
    CHECK_EQ(XgSurface_AskGeometry(surface, &geom), static_cast<long long>(XG_OK));

    /* 尺寸（物理像素） */
    CHECK_EQ(geom.width, 64u);
    CHECK_EQ(geom.height, 32u);
    /* 步长与每像素字节数 */
    CHECK_EQ(geom.bytesPerPixel, 4u);
    CHECK_EQ(geom.stride, 64u * 4u);
    /* 格式位与像素序必须**同时**如实报告（不得假设 RGBA） */
    CHECK_EQ(geom.format, static_cast<long long>(XG_SURFACE_FORMAT_R8G8B8A8));
    CHECK_EQ(geom.pixelOrder, static_cast<long long>(XG_PIXEL_ORDER_RGBA));
    /* 缓冲字节数 ＝ 步长 × 高；重建计数初始为 0 */
    CHECK_EQ(geom.byteSize, static_cast<long long>(64u * 4u * 32u));
    CHECK_EQ(geom.rebuildCount, 0u);

    /* ★ "**真能用**"：几何里的格式位与既有公共查询口**一致**
     *   （若公共面另写一份几何真相 ⇒ 这里必红）。 */
    uint32_t format = 0u;
    CHECK_EQ(XgSurface_AskFormat(surface, &format), static_cast<long long>(XG_OK));
    CHECK_EQ(geom.format, static_cast<long long>(format));

    /* 另一像素序：格式位与像素序必须同时变。 */
    desc.format = XG_SURFACE_FORMAT_B8G8R8A8;
    XgHandle bgra = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &bgra), static_cast<long long>(XG_OK));
    XgSurfaceGeometry bgraGeom;
    memset(&bgraGeom, 0, sizeof(bgraGeom));
    CHECK_EQ(XgSurface_AskGeometry(bgra, &bgraGeom), static_cast<long long>(XG_OK));
    CHECK_EQ(bgraGeom.format, static_cast<long long>(XG_SURFACE_FORMAT_B8G8R8A8));
    CHECK_EQ(bgraGeom.pixelOrder, static_cast<long long>(XG_PIXEL_ORDER_BGRA));

    CHECK_EQ(XgSurface_Destroy(bgra), static_cast<long long>(XG_OK));
    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    resetPlatform();
}

/* ── 几何查询的失败路径：真实错误码 ＋ 不写出参 ───────────────────────────── */

XG_TEST(PlatformBatch9b, PublicGeometryRejectsInvalidParameters) {
    /* 前置：有后端（让"空出参"与"空句柄"两类失败可分辨）。 */
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    /* 空出参 ⇒ 参数错误（**真实错误码**，不是伪成功）。 */
    CHECK_EQ(XgSurface_AskGeometry(surface, nullptr), static_cast<long long>(XG_BAD_PARAM));

    /* 空句柄 ⇒ 句柄悬空（与"参数错误"是**不同**的失败原因，不许混用）。 */
    XgSurfaceGeometry geom;
    fillSentinel(&geom);
    CHECK_EQ(XgSurface_AskGeometry(XG_HANDLE_NULL, &geom),
             static_cast<long long>(XG_STALE_HANDLE));

    /* ★ **失败不写出参**（AGENTS §3.2 默认档 E0）：出参**逐字节**未被改写
     *   （缺陷实现"失败时置零"必红）。 */
    XgSurfaceGeometry expect;
    fillSentinel(&expect);
    CHECK(sameBytes(&geom, &expect));

    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    resetPlatform();
}

/* ── 尺寸变更：重建 ＋ 明确报告（公共面首次有了这条通路） ─────────────────── */

XG_TEST(PlatformBatch9b, PublicResizeRebuildsBufferAndReportsNewGeometry) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    /* 改尺寸前的像素缓冲（**公共面**通路；公共面不暴露"原生句柄"）。 */
    const void* before = nullptr;
    uint32_t beforeStride = 0u;
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &before, &beforeStride),
             static_cast<long long>(XG_OK));
    CHECK(before != nullptr);

    XgSurfaceGeometry geom;
    memset(&geom, 0, sizeof(geom));
    CHECK_EQ(XgSurface_Resize(surface, 128u, 64u, &geom), static_cast<long long>(XG_OK));

    /* 新几何必须被**明确报告**（这是"重建 ＋ 明确报告"的报告侧）。 */
    CHECK_EQ(geom.width, 128u);
    CHECK_EQ(geom.height, 64u);
    CHECK_EQ(geom.stride, 128u * 4u);
    CHECK_EQ(geom.byteSize, static_cast<long long>(128u * 4u * 64u));
    /* 重建计数递增 ⇒ 调用方据此知道"像素内容已被重置"。 */
    CHECK_EQ(geom.rebuildCount, 1u);

    /* 重建而非静默扩容：缓冲是新的，指针必须变。 */
    const void* after = nullptr;
    uint32_t afterStride = 0u;
    CHECK_EQ(XgSurface_AskPixelBuffer(surface, &after, &afterStride),
             static_cast<long long>(XG_OK));
    CHECK(after != nullptr);
    if (after != nullptr) {
        CHECK(after != before);
    }

    /* ★ 变更后公共面查到的几何必须与报告**一致**（不是两个真相）。 */
    XgSurfaceGeometry reread;
    memset(&reread, 0, sizeof(reread));
    CHECK_EQ(XgSurface_AskGeometry(surface, &reread), static_cast<long long>(XG_OK));
    CHECK_EQ(reread.width, geom.width);
    CHECK_EQ(reread.height, geom.height);
    CHECK_EQ(reread.stride, geom.stride);
    CHECK_EQ(reread.rebuildCount, geom.rebuildCount);
    CHECK_EQ(reread.byteSize, geom.byteSize);

    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    resetPlatform();
}

/* ── 尺寸变更的失败路径：真实错误码 ＋ 不写出参 ───────────────────────────── */

XG_TEST(PlatformBatch9b, PublicResizeRejectsInvalidParameters) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    XgSurfaceDesc desc;
    makeSurfaceDesc(&desc);
    XgHandle surface = XG_HANDLE_NULL;
    CHECK_EQ(XgSurface_Create(&desc, &surface), static_cast<long long>(XG_OK));

    XgSurfaceGeometry geom;
    fillSentinel(&geom);
    XgSurfaceGeometry expect;
    fillSentinel(&expect);

    /* 空出参 ⇒ 参数错误（尺寸变更必须"明确报告"⇒ out 不可空）。 */
    CHECK_EQ(XgSurface_Resize(surface, 64u, 32u, nullptr), static_cast<long long>(XG_BAD_PARAM));

    /* 零尺寸 ⇒ 范围错误（与"参数错误"是**不同**的失败原因）。 */
    CHECK_EQ(XgSurface_Resize(surface, 0u, 32u, &geom), static_cast<long long>(XG_RANGE));
    CHECK_EQ(XgSurface_Resize(surface, 64u, 0u, &geom), static_cast<long long>(XG_RANGE));

    /* 空句柄 ⇒ 句柄悬空。 */
    CHECK_EQ(XgSurface_Resize(XG_HANDLE_NULL, 64u, 32u, &geom),
             static_cast<long long>(XG_STALE_HANDLE));

    /* ★ **失败不写出参**（默认档 E0）：上面三次失败后出参**逐字节**未被改写。 */
    CHECK(sameBytes(&geom, &expect));

    /* 失败**不改状态**：表面仍可查询，且尺寸**未变**（重建计数仍为 0）。 */
    XgSurfaceGeometry after;
    memset(&after, 0, sizeof(after));
    CHECK_EQ(XgSurface_AskGeometry(surface, &after), static_cast<long long>(XG_OK));
    CHECK_EQ(after.width, 64u);
    CHECK_EQ(after.height, 32u);
    CHECK_EQ(after.rebuildCount, 0u);

    CHECK_EQ(XgSurface_Destroy(surface), static_cast<long long>(XG_OK));
    resetPlatform();
}
