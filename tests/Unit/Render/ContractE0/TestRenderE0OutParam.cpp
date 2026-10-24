/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestRenderE0OutParam.cpp
 *  模块:   tests（单元测试） / render（L4 渲染与合成）/ E0 失败契约
 *  职责:   L4「失败不写出参（E0 通则）」的契约钉子测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      本文件钉住 **E0 通则**（AGENTS §3.2 / 01 篇 §6）：**普通失败必须不写出参**
 *      —— 失败时出参**逐字节**保持调用方传入的原样。判据是「逐字节未变」，**不是**
 *      「出参等于某个默认值」：后者正是缺陷本身的形态（把出参 memset 成 0 / 置 0
 *      来冒充"不写出参"）⇒ 用它当判据会让**缺陷自己满足判据**（AGENTS §3.3）
 *      ⇒ 判据必须用出参的**原始字节**与调用前逐字节 memcmp 比对。
 *
 *      **覆盖两批共六处**：① 公共面三处（头已冻结，档位以头为准）——
 *        `XgCpuRaster_Rasterize`（失败时曾 `memset(stats, 0, …)`；⚠ 那次写落在
 *        `XG_PROPAGATE` **之前**⇒ 恰好落在失败路径上）、`XgDamage_Merge`（失败时曾写
 *        `*outCount = 0u`；⚠ 公共头只声明 `XG_OVERFLOW` 档写需求数＝E1）、
 *        `XgSceneGraph_ResolveLayers`（失败时曾写 `*count = 0u`；⚠ 同样落在
 *        `XG_PROPAGATE` **之前**）；② 层内三处（`XgSceneGraph_AppendChild` /
 *        `XgBatch_Build` ／ `XgRasterPathBuilder_Init`）—— 独立扫描器 `tools/e0scan.py`
 *        在渲染侧点名的 11 处（`CPURaster` 4 ＋ `SceneGraph` 1 ＋ `Batch` 6）：
 *        前两处失败时**不写**出参（逐字节判定）；`XgRasterPathBuilder_Init` 判为
 *        **init 型出参**（出参是"待初始化的对象"，原值本无意义）⇒ 契约明写
 *        「失败时视为未初始化/不可用，调用方不得使用」（Internal/Rasterizer.h）
 *        ⇒ 该处**只钉失败码**，**不**判定失败后的对象内容。
 *
 *      **每个用例都是"负例 ＋ 同形正例"**：负例断言失败后出参逐字节未变；正例用同一
 *      入口、同一参数形状走成功路径并断言**出参确实被写了**。正例是判据的**鉴别力
 *      证明** —— 没有它，"出参未变"可能只是因为函数压根不写（恒真）。哨兵值刻意
 *      **不等于**缺陷会写的值（否则"未变"恒真 ⇒ 判据无牙）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（render 层公共头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-E0-2B：渲染侧 3 处的 E0 契约钉子 ＋ 逐字节量具自检）
 *      2026-10-24  rev2  补层内三处（AppendChild / PathBuilder_Init / Batch_Build）
 *                       —— 独立扫描器 tools/e0scan.py 在渲染侧点名的 11 处
 *      2026-10-24  rev3  `XgRasterPathBuilder_Init` 改判为 **init 型出参**
 *                       （负责人裁定：契约明写"失败时视为未初始化/不可用"）
 *                       ⇒ 用例从"逐字节未变"改为"只钉失败码"
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Render/Internal/Batch.h"
#include "Render/Internal/Rasterizer.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/Damage.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/SceneGraph.h"

namespace {

/// 出参快照：保存出参的**原始字节**（不复制结构体 ⇒ 逐字节精确）。
template <typename T>
class OutSnapshot {
public:
    explicit OutSnapshot(const T& value) { memcpy(bytes_, &value, sizeof(T)); }
    /// 失败后调用：出参是否与调用前**逐字节相同**。
    bool unchanged(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) == 0;
    }
    /// 成功路径后调用：出参是否与调用前**逐字节不同**（证明"确实被写了"）。
    bool changed(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) != 0;
    }

private:
    unsigned char bytes_[sizeof(T)];
};

/* ── 哨兵值（**必须不是**缺陷实现会写的那个值） ─────────────────────────── */

/// `XgDamage_Merge` / `XgSceneGraph_ResolveLayers` 的缺陷实现会写 0 ⇒ 哨兵取非 0。
const uint32_t kCountSentinel = 0x5A5A5A5Au;

/// 测试目标位图尺寸（像素）。
constexpr int32_t kTargetW = 16;
constexpr int32_t kTargetH = 16;
constexpr int32_t kTargetStride = kTargetW * 4;

/// 测试目标位图（栈上固定缓冲 ⇒ 测试自身零分配）。
struct TestTarget {
    uint8_t buffer[kTargetH * kTargetStride];
    XgPixmap pixmap;
};

/// 初始化目标位图（全透明清零）。
void initTarget(TestTarget* target) {
    memset(target->buffer, 0, sizeof(target->buffer));
    target->pixmap.pixels = target->buffer;
    target->pixmap.width = kTargetW;
    target->pixmap.height = kTargetH;
    target->pixmap.stride = kTargetStride;
    target->pixmap.format = XG_TEXFMT_RGBA8;
}

/// 构造一条压状态的命令（opacity = 1.0，其余为零）。
XgPaintCmd makePushStateCmd() {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_PUSH_STATE;
    cmd.payload.state.opacity = 1.0f;
    return cmd;
}

/// 构造一条填充矩形的命令（空画刷 = 默认实色）。
XgPaintCmd makeFillRectCmd(int32_t x, int32_t y, int32_t w, int32_t h) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_FILL_RECT;
    cmd.payload.fillRect.rect.origin.x = x;
    cmd.payload.fillRect.rect.origin.y = y;
    cmd.payload.fillRect.rect.size.width = w;
    cmd.payload.fillRect.rect.size.height = h;
    cmd.payload.fillRect.brush = nullptr;
    return cmd;
}

/// 压状态深度上限（层内 `kMaxStateDepth` = 32）：超过它 ⇒ 批处理阶段报
/// `XG_RENDER_COMMAND_LIMIT` ⇒ 这条命令流就是"失败发生在 `XG_PROPAGATE` 之后"的
/// 那条路径的触发器（统计若在失败前被写 ⇒ 调用方拿到半写统计）。
constexpr uint32_t kStateDepthLimit = 32u;

/// 构造一个越界的枚举值（**运行期**转换：常量越界的转换在 C++ 里是未定义的，
/// 编译器会直接判红，故用运行期值绕过——测试要的是"越界被拒绝"）。
int32_t outOfRangeValue() {
    int32_t value = 99;
    return value;
}

/// 注入分配器：**一律失败**（用于制造 `ensureArray` 的 OOM 失败路径）。
void* alwaysFailAlloc(void* ptr, size_t size, void* user) {
    (void)ptr;
    (void)size;
    (void)user;
    return nullptr;  /* 一律分配失败 */
}

/// 用例级守卫：进入时装上"一律失败"的分配器，退出时恢复默认分配器。
///
/// ⚠ **只在失败路径的用例里用**：注入期间内核的任何分配都会失败 ⇒ 用例里
/// 除被测调用外**不得**有别的分配动作。
class FailingAllocScope {
public:
    FailingAllocScope() { XgMem_SetAllocator(&alwaysFailAlloc, nullptr); }
    ~FailingAllocScope() { XgMem_SetAllocator(nullptr, nullptr); }
    FailingAllocScope(const FailingAllocScope&) = delete;
    FailingAllocScope& operator=(const FailingAllocScope&) = delete;
};

}  // namespace

/* ── XgCpuRaster_Rasterize ──────────────────────────────────────────────── */

XG_TEST(RenderE0, RasterizeKeepsStatsWhenBatchBuildFails) {
    TestTarget target;
    initTarget(&target);

    /* 负例：状态栈压过上限 ⇒ 批处理阶段失败 ⇒ `XG_PROPAGATE` 直接返回。 */
    XgPaintCmd cmds[kStateDepthLimit + 8u];
    for (uint32_t i = 0; i < kStateDepthLimit + 8u; ++i) {
        cmds[i] = makePushStateCmd();
    }
    XgPaintCmdStream stream;
    stream.cmds = cmds;
    stream.count = kStateDepthLimit + 8u;

    /* 哨兵：整个统计结构填 0xA5（缺陷实现会 memset 成 0 ⇒ 逐字节必然不同）。 */
    XgRasterStats stats;
    memset(&stats, 0xA5, sizeof(stats));
    const OutSnapshot<XgRasterStats> snap(stats);
    CHECK_EQ(XgCpuRaster_Rasterize(&stream, &target.pixmap, &stats),
             static_cast<long long>(XG_RENDER_COMMAND_LIMIT));
    CHECK(snap.unchanged(stats));  /* 整个结构体逐字节未变 */

    /* 量具自检（就地）：哨兵值与"缺陷会写的 0"必须**不同**，否则"未变"恒真。 */
    XgRasterStats zeroed;
    memset(&zeroed, 0, sizeof(zeroed));
    CHECK(!snap.unchanged(zeroed));  /* 写成 0 ⇒ 判据必须报"变了"（有牙） */
}

XG_TEST(RenderE0, RasterizeWritesStatsOnSuccess) {
    TestTarget target;
    initTarget(&target);

    /* 同形正例：一条压状态 + 一条填充矩形 ⇒ 成功路径**确实写出**统计。 */
    XgPaintCmd cmds[2];
    cmds[0] = makePushStateCmd();
    cmds[1] = makeFillRectCmd(2, 2, 8, 8);
    XgPaintCmdStream stream;
    stream.cmds = cmds;
    stream.count = 2u;

    XgRasterStats stats;
    memset(&stats, 0xA5, sizeof(stats));
    const OutSnapshot<XgRasterStats> snap(stats);
    CHECK_EQ(XgCpuRaster_Rasterize(&stream, &target.pixmap, &stats),
             static_cast<long long>(XG_OK));
    CHECK(snap.changed(stats));   /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK(stats.pixelCount > 0);
    CHECK(stats.blendedPixels > 0);
}

/* ── XgDamage_Merge ─────────────────────────────────────────────────────── */

XG_TEST(RenderE0, DamageMergeKeepsOutCountOnBadParam) {
    XgDamageRect out[4];
    memset(out, 0, sizeof(out));

    /* 负例：rects 为空且 count > 0 ⇒ XG_BAD_PARAM ⇒ **不写** `outCount`。 */
    uint32_t outCount = kCountSentinel;
    const OutSnapshot<uint32_t> snap(outCount);
    CHECK_EQ(XgDamage_Merge(nullptr, 1u, XG_DAMAGE_MERGE_STRICT, out, 4u, &outCount),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK(snap.unchanged(outCount));  /* 逐字节未变（缺陷实现会写 0） */
    CHECK_EQ(outCount, static_cast<long long>(kCountSentinel));
}

XG_TEST(RenderE0, DamageMergeWritesOutCountOnSuccess) {
    const XgDamageRect rects[2] = {XgDamage_Make(0, 0, 10, 10), XgDamage_Make(20, 0, 10, 10)};
    XgDamageRect out[4];
    memset(out, 0, sizeof(out));

    /* 同形正例：成功路径**确实写出**真实条数。 */
    uint32_t outCount = kCountSentinel;
    const OutSnapshot<uint32_t> snap(outCount);
    CHECK_EQ(XgDamage_Merge(rects, 2u, XG_DAMAGE_MERGE_STRICT, out, 4u, &outCount),
             static_cast<long long>(XG_OK));
    CHECK(snap.changed(outCount));  /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK_EQ(outCount, 2u);
}

XG_TEST(RenderE0, DamageMergeStillWritesRequiredCountOnOverflow) {
    /* E1 档**不受本次改动影响**：`XG_OVERFLOW` 必须写出需求数（公共头明写）。 */
    const XgDamageRect rects[2] = {XgDamage_Make(0, 0, 10, 10), XgDamage_Make(20, 0, 10, 10)};
    XgDamageRect out[4];
    memset(out, 0, sizeof(out));

    uint32_t outCount = kCountSentinel;
    CHECK_EQ(XgDamage_Merge(rects, 2u, XG_DAMAGE_MERGE_STRICT, out, 1u, &outCount),
             static_cast<long long>(XG_OVERFLOW));
    CHECK_EQ(outCount, 2u);  /* 需求数（E1 档）仍然写出 */
}

/* ── XgSceneGraph_ResolveLayers ─────────────────────────────────────────── */

XG_TEST(RenderE0, ResolveLayersKeepsCountOnBadHandle) {
    XgLayerDesc layers[4];
    memset(layers, 0, sizeof(layers));

    /* 负例：句柄为空 ⇒ 解析失败 ⇒ **不写** `count`（旧实现写在 `XG_PROPAGATE` 之前）。 */
    uint32_t count = kCountSentinel;
    const OutSnapshot<uint32_t> snap(count);
    CHECK_EQ(XgSceneGraph_ResolveLayers(XG_HANDLE_NULL, layers, 4u, &count),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK(snap.unchanged(count));  /* 逐字节未变（缺陷实现会写 0） */
    CHECK_EQ(count, static_cast<long long>(kCountSentinel));
}

XG_TEST(RenderE0, ResolveLayersWritesCountOnSuccess) {
    XgHandle graph = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_Create(&graph), static_cast<long long>(XG_OK));
    XgHandle layerA = XG_HANDLE_NULL;
    XgHandle layerB = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_AppendChild(graph, XG_SCENE_NODE_LAYER, &layerA),
             static_cast<long long>(XG_OK));
    CHECK_EQ(XgSceneGraph_AppendChild(graph, XG_SCENE_NODE_LAYER, &layerB),
             static_cast<long long>(XG_OK));
    const XgDamageRect damageA = XgDamage_Make(0, 0, 10, 10);
    const XgDamageRect damageB = XgDamage_Make(20, 0, 10, 10);
    CHECK_EQ(XgSceneGraph_AddDamage(layerA, &damageA), static_cast<long long>(XG_OK));
    CHECK_EQ(XgSceneGraph_AddDamage(layerB, &damageB), static_cast<long long>(XG_OK));

    XgLayerDesc layers[4];
    memset(layers, 0, sizeof(layers));

    /* 同形正例：成功路径**确实写出**真实层数。 */
    uint32_t count = kCountSentinel;
    const OutSnapshot<uint32_t> snap(count);
    CHECK_EQ(XgSceneGraph_ResolveLayers(graph, layers, 4u, &count),
             static_cast<long long>(XG_OK));
    CHECK(snap.changed(count));  /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK_EQ(count, 1u);         /* 两个连续兄弟层合并为一个离屏目标（07 篇 §3.5） */

    CHECK_EQ(XgSceneGraph_Destroy(graph), static_cast<long long>(XG_OK));
}

/* ── XgSceneGraph_AppendChild ────────────────────────────────────────────── */

XG_TEST(RenderE0, AppendChildKeepsOutParamOnBadType) {
    XgHandle graph = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_Create(&graph), static_cast<long long>(XG_OK));

    /* 负例：类型越界 ⇒ XG_BAD_PARAM ⇒ **不写** `*child`（哨兵 = **非空**句柄）。 */
    const XgHandle kChildSentinel = XgHandle_Make(4242u, 9u, 9u);
    XgHandle child = kChildSentinel;
    const OutSnapshot<XgHandle> snap(child);
    CHECK_EQ(XgSceneGraph_AppendChild(graph,
                                      static_cast<XgSceneNodeType>(outOfRangeValue()), &child),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK(snap.unchanged(child));  /* 逐字节未变（缺陷实现会写空句柄） */
    CHECK(XgHandle_Equal(child, kChildSentinel));

    CHECK_EQ(XgSceneGraph_Destroy(graph), static_cast<long long>(XG_OK));
}

XG_TEST(RenderE0, AppendChildWritesOutParamOnSuccess) {
    XgHandle graph = XG_HANDLE_NULL;
    CHECK_EQ(XgSceneGraph_Create(&graph), static_cast<long long>(XG_OK));

    /* 同形正例：成功路径**确实写出**子句柄。 */
    const XgHandle kChildSentinel = XgHandle_Make(4242u, 9u, 9u);
    XgHandle child = kChildSentinel;
    const OutSnapshot<XgHandle> snap(child);
    CHECK_EQ(XgSceneGraph_AppendChild(graph, XG_SCENE_NODE_CONTENT, &child),
             static_cast<long long>(XG_OK));
    CHECK(snap.changed(child));  /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK(child != kChildSentinel);

    CHECK_EQ(XgSceneGraph_Destroy(graph), static_cast<long long>(XG_OK));
}

/* ── XgRasterPathBuilder_Init（层内；**init 型出参**；失败靠注入分配器制造） ── */

XG_TEST(RenderE0, PathBuilderInitReportsOomWhenAllocFails) {
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    /* 负例：注入"一律失败"的分配器 ⇒ `ensureArray` 失败 ⇒ XG_OOM。
       ⚠ 该出参是 **init 型出参**（层内头 `Internal/Rasterizer.h` 的契约已明写：
       「失败时该对象视为**未初始化/不可用**，调用方不得使用」）⇒ 失败后对象
       内容**未定义** ⇒ 本用例**只钉失败码**，**不**对失败后的对象内容做判定
       （否则等于把"半写"写成契约）。 */
    XgRasterPathBuilder builder;
    memset(&builder, 0xA5, sizeof(builder));
    {
        FailingAllocScope scope;  /* 注入"一律失败"的分配器 ⇒ ensureArray 失败 */
        CHECK_EQ(XgRasterPathBuilder_Init(&builder, &scratch, 16u),
                 static_cast<long long>(XG_OOM));
    }
    /* 契约钉子：失败后**不得**使用该构建器 ⇒ 这里刻意不读它的任何字段。 */

    XgRasterScratch_Release(&scratch);
}

XG_TEST(RenderE0, PathBuilderInitWritesOutParamOnSuccess) {
    XgRasterScratch scratch;
    CHECK_EQ(XgRasterScratch_Init(&scratch), XG_OK);

    /* 同形正例：成功路径**确实写出**构建器。 */
    XgRasterPathBuilder builder;
    memset(&builder, 0xA5, sizeof(builder));
    const OutSnapshot<XgRasterPathBuilder> snap(builder);
    CHECK_EQ(XgRasterPathBuilder_Init(&builder, &scratch, 16u), XG_OK);
    CHECK(snap.changed(builder));  /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK(builder.scratch == &scratch);
    CHECK_EQ(builder.ptCount, 0u);
    CHECK_EQ(builder.contourCount, 0u);
    CHECK(!builder.hasCurrent);   /* Init 把"当前子路径"清空（初始化语义） */

    XgRasterScratch_Release(&scratch);
}

/* ── XgBatch_Build（层内） ───────────────────────────────────────────────── */

XG_TEST(RenderE0, BatchBuildKeepsOutListOnCommandLimit) {
    XgBatchScratch scratch;
    CHECK_EQ(XgBatchScratch_Init(&scratch), XG_OK);

    /* 负例：状态栈压过上限 ⇒ XG_RENDER_COMMAND_LIMIT ⇒ **不写** `*out`。 */
    XgPaintCmd cmds[kStateDepthLimit + 8u];
    for (uint32_t i = 0; i < kStateDepthLimit + 8u; ++i) {
        cmds[i] = makePushStateCmd();
    }
    XgPaintCmdStream stream;
    stream.cmds = cmds;
    stream.count = kStateDepthLimit + 8u;

    /* 哨兵：整个批列表填 0xA5（缺陷实现会写 out->batches/items/计数 ⇒ 必然不同）。 */
    XgBatchList list;
    memset(&list, 0xA5, sizeof(list));
    const OutSnapshot<XgBatchList> snap(list);
    CHECK_EQ(XgBatch_Build(&stream, &scratch, nullptr, nullptr, &list),
             static_cast<long long>(XG_RENDER_COMMAND_LIMIT));
    CHECK(snap.unchanged(list));  /* 整个结构体逐字节未变 */

    XgBatchScratch_Release(&scratch);
}

XG_TEST(RenderE0, BatchBuildWritesOutListOnSuccess) {
    XgBatchScratch scratch;
    CHECK_EQ(XgBatchScratch_Init(&scratch), XG_OK);

    XgPaintCmd cmds[1];
    cmds[0] = makeFillRectCmd(2, 2, 8, 8);
    XgPaintCmdStream stream;
    stream.cmds = cmds;
    stream.count = 1u;

    /* 同形正例：成功路径**确实写出**批列表。 */
    XgBatchList list;
    memset(&list, 0xA5, sizeof(list));
    const OutSnapshot<XgBatchList> snap(list);
    CHECK_EQ(XgBatch_Build(&stream, &scratch, nullptr, nullptr, &list), XG_OK);
    CHECK(snap.changed(list));  /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK_EQ(list.batchCount, 1u);
    CHECK_EQ(list.itemCount, 1u);
    CHECK_EQ(list.mergedCount, 0u);
    CHECK_EQ(list.skippedCount, 0u);

    XgBatchScratch_Release(&scratch);
}

/* ── 量具自检：逐字节比对本身必须能分辨"写了 / 没写" ────────────────────── */

XG_TEST(RenderE0, ByteCompareDetectsChange) {
    /* ★ 没有这一条，"出参未变"可能只是**量具恒真**（比对器坏了也判绿）⇒
     *   这里对**已改**的缓冲区做一次比对，必须报告"变了" ⇒ 量具有鉴别力。 */
    uint32_t scalar = kCountSentinel;
    const OutSnapshot<uint32_t> snapScalar(scalar);
    CHECK(snapScalar.unchanged(scalar));   /* 没动 ⇒ 报"未变" */
    CHECK(!snapScalar.changed(scalar));    /* 没动 ⇒ 不得报"变了" */
    scalar = 0u;                           /* 改成缺陷实现会写的那个值 */
    CHECK(!snapScalar.unchanged(scalar));  /* 动了 ⇒ 必须报"变了" */
    CHECK(snapScalar.changed(scalar));

    /* 结构体出参同样验证一遍（统计是结构体 ⇒ 量具必须按整块比对）。 */
    XgRasterStats stats;
    memset(&stats, 0xA5, sizeof(stats));
    const OutSnapshot<XgRasterStats> snapStruct(stats);
    CHECK(snapStruct.unchanged(stats));
    memset(&stats, 0x5A, sizeof(stats));  /* 改一个字节 */
    CHECK(!snapStruct.unchanged(stats));
    CHECK(snapStruct.changed(stats));
}
