/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Batch.cpp
 *  模块:   render（L4 渲染与合成） / internal（内部批处理阶段）
 *  职责:   层次 1「命令批」的实现：同状态合并、边界判定与世代校验
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **批处理是命令流与后端之间的一级**：07 篇 §4.4 的提交期流程是
 *      「命令流 ──▶ 批处理（合并同状态命令）──▶ 后端命令缓冲」⇒ 本模块就是
 *      那一级。它把命令流切成 **draw call 序列**：一个 draw call = 一份绘制状态
 *      ＋ N 条几何命令（07 篇 §6.2 层次 1）。
 *
 *      **判据是本模块的状态等价谓词，标志位是它的产物**：`sameDrawState`
 *      ＋ `sameMaterial` ＋ 命令类型三者全同 ⇒ 可合并 ⇒ 本模块把
 *      `XG_PAINT_FLAG_SAME_STATE`（PaintCmd.h:192「与上一条命令状态相同
 *      （批处理可合并）」）**写进**条目作为合并许可；合并判定**从不**读
 *      输入命令的该位（录制方写的该位被抹掉后按本模块的结论重写）⇒
 *      后端不得把该位当作合并判据的来源。
 *
 *      **边界优先于"同状态"**：即使两条命令的状态完全一致，只要中间夹了状态
 *      栈操作、合成层切换、几何类型不同、材质不同或资源世代失效，就**不得**
 *      合并（07 篇 §3.2/§3.4/§6.2/§2.4）⇒ 每处边界都记进批的 `boundary`
 *      字段 ⇒ 边界是**可观测的事实**，而不是藏在代码里的隐含前提。
 *------------------------------------------------------------------------------
 *  依赖:   core/diag、core/mem、core/status、render/paintcmd、render/scenegraph
 *  导出:   XgBatchScratch_Init/Release、XgBatch_Build（内部符号）
 *  不变量: 见 Batch.h 的「不变量」字段
 *  线程:   ctx-confined（scratch 由调用方持有，同一时刻仅一个线程使用）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（层次 1：同状态合并 ＋ 五处不可合并边界）
 *      2026-10-24  rev2  世代失效条目**独居一批**（切断 prev 状态 ＋ 边界记
 *                    GENERATION；其后继批记 GENERATION_SPLIT）＋ 机制自述改实情
 *      2026-10-24  rev3  E0 失败契约：批列表视图**只在成功路径**交出（计数先落局部）
 *============================================================================*/
#include "Render/Internal/Batch.h"

#include <string.h>

#include "XGUI/Core/Diag.h"
#include "XGUI/Draw/Blend.h"

namespace {

/// 状态栈深度上限（与 PaintSink 的状态栈语义一致；CPURaster 原有同名常量）。
constexpr uint32_t kMaxStateDepth = 32u;

/// 合成层栈深度上限（公共面 XG_PAINT_MAX_LAYERS）。
constexpr uint32_t kMaxLayerDepth = XG_PAINT_MAX_LAYERS;

/// 恒等变换（状态栈为空时的生效变换）。
const XgMatrix3 kIdentity = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};

/// 一条绘制命令的**生效绘制状态**（合批判据的全部成分）。
struct DrawState {
    XgMatrix3      transform;    ///< 用户→设备变换
    const XgBrush* brush;        ///< 画刷（指针同一 ⇒ 同一材质）
    const XgPen*   pen;          ///< 画笔
    uint32_t       blend;        ///< 混合模式
    uint32_t       clipId;       ///< 裁剪标识（0 = 无）
    float          opacity;      ///< 全局不透明度
    uint32_t       aaMode;       ///< 抗锯齿档位
    XgRectI        clipRect;     ///< 合成层裁剪
    bool           hasClip;      ///< 是否有合成层裁剪
    bool           hasResource;  ///< 是否携带资源引用
    XgPaintRef     ref;          ///< 资源引用（材质）
};

/// 矩阵是否逐分量相等。
bool sameMatrix(const XgMatrix3& a, const XgMatrix3& b) {
    return a.m00 == b.m00 && a.m01 == b.m01 && a.m02 == b.m02 &&
           a.m10 == b.m10 && a.m11 == b.m11 && a.m12 == b.m12;
}

/// 矩形是否相等。
bool sameRect(const XgRectI& a, const XgRectI& b) {
    return a.origin.x == b.origin.x && a.origin.y == b.origin.y &&
           a.size.width == b.size.width && a.size.height == b.size.height;
}

/// 绘制状态是否相同（07 篇 §6.2 层次 1：transform/brush/pen/blend/clip 全部一致）。
///
/// ⚠ **比设计篇多比了 opacity 与 aaMode**：二者同样影响像素产出 ⇒ 少比会把
///   "看着同状态、实际效果不同"的命令合进一批 ⇒ 宁严勿松（合批只允许"确定
///   同状态"）。
bool sameDrawState(const DrawState& a, const DrawState& b) {
    return sameMatrix(a.transform, b.transform) &&
           a.brush == b.brush && a.pen == b.pen &&
           a.blend == b.blend && a.clipId == b.clipId &&
           a.opacity == b.opacity && a.aaMode == b.aaMode &&
           a.hasClip == b.hasClip &&
           (!a.hasClip || sameRect(a.clipRect, b.clipRect));
}

/// 材质（资源引用）是否相同。
///
/// ⚠ **合批要求材质一致**：同一引用 ⇒ 同一纹理 ⇒ 一次 draw call 可承载；
///   不同引用 ⇒ 纹理不同 ⇒ 那是**层次 2 图集批**的事（07 篇 §6.2），不在本层。
bool sameMaterial(const DrawState& a, const DrawState& b) {
    if (a.hasResource != b.hasResource) {
        return false;
    }
    if (!a.hasResource) {
        return true;
    }
    return a.ref.handle == b.ref.handle && a.ref.version == b.ref.version &&
           a.ref.kind == b.ref.kind;
}

/// 合成层包围盒是否"不限"（**公共面契约**：宽高为 0 表示不限——PaintCmd.h 的
/// `XgPaintLayer.bounds`）。
///
/// ⚠ **"不限"是交集的单位元，不是"空矩形"**：它表示该层**不施加任何裁剪约束**
///   ⇒ 若当成空矩形，层内容的像素会被**全部裁掉** ⇒ 与公共面承诺相反。
/// ⚠ **只在宽高同时为 0 时判为不限**：只有一维为 0 是**退化矩形**（几何上为空）
///   ⇒ 仍按"空裁剪"处理（裁掉一切）。
bool layerBoundsUnlimited(const XgRectI& bounds) {
    return (bounds.size.width == 0 && bounds.size.height == 0);
}

/// 取当前生效的合成层裁剪（无层、或该层"不限"时返回 false ⇒ 不裁剪）。
bool layerClipRect(uint32_t layerDepth, const XgRectI* layerClips, const bool* layerUnlimited,
                   XgRectI* out) {
    if (layerDepth == 0u || out == nullptr) {
        return false;
    }
    if (layerUnlimited[layerDepth - 1u]) {
        return false;
    }
    *out = layerClips[layerDepth - 1u];
    return true;
}

/// 扩容批数组。
XgStatus growBatches(XgBatchScratch* s, uint32_t need) {
    if (s->batchCap >= need) {
        return XG_OK;
    }
    uint32_t newCap = (s->batchCap == 0u) ? 16u : s->batchCap;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Realloc(s->batches, sizeof(XgBatch) * static_cast<size_t>(newCap), &mem));
    s->batches = static_cast<XgBatch*>(mem);
    s->batchCap = newCap;
    return XG_OK;
}

/// 扩容条目数组。
XgStatus growItems(XgBatchScratch* s, uint32_t need) {
    if (s->itemCap >= need) {
        return XG_OK;
    }
    uint32_t newCap = (s->itemCap == 0u) ? 16u : s->itemCap;
    while (newCap < need) {
        newCap *= 2u;
    }
    void* mem = nullptr;
    XG_PROPAGATE(XgMem_Realloc(s->items, sizeof(XgBatchItem) * static_cast<size_t>(newCap), &mem));
    s->items = static_cast<XgBatchItem*>(mem);
    s->itemCap = newCap;
    return XG_OK;
}

} // namespace

XgStatus XgBatchScratch_Init(XgBatchScratch* s) {
    if (s == nullptr) {
        return XG_BAD_PARAM;
    }
    memset(s, 0, sizeof(*s));
    return XG_OK;
}

void XgBatchScratch_Release(XgBatchScratch* s) {
    if (s == nullptr) {
        return;
    }
    XgMem_Free(s->batches);
    XgMem_Free(s->items);
    memset(s, 0, sizeof(*s));
}

XgStatus XgBatch_Build(const XgPaintCmdStream* stream, XgBatchScratch* scratch,
                       XgBatchResourceCheck check, void* checkUser, XgBatchList* out) {
    if (stream == nullptr || scratch == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (stream->count > XG_PAINT_MAX_COMMANDS) {
        return XG_RENDER_COMMAND_LIMIT;
    }
    scratch->batchCount = 0u;
    scratch->itemCount = 0u;
    /* ⚠ **出参写全部落在成功之后**（E0 通则）：下面的循环可能失败（状态栈越界
       ⇒ XG_RENDER_COMMAND_LIMIT / POP_STATE 失衡 ⇒ XG_RANGE）⇒ 失败时 `*out`
       必须**逐字节**保持调用方传入的原样。⇒ 计数先落**局部**，成功才交出。 */
    uint32_t mergedCount = 0u;
    uint32_t skippedCount = 0u;

    XgPaintState states[kMaxStateDepth];
    uint32_t depth = 0u;
    XgRectI layerClips[kMaxLayerDepth];
    bool layerUnlimited[kMaxLayerDepth];
    uint32_t layerDepth = 0u;

    bool havePrev = false;
    DrawState prev;
    memset(&prev, 0, sizeof(prev));
    XgPaintCmdType prevType = XG_PAINT_CMD_NONE;
    uint32_t pendingBoundary = XG_BATCH_BOUNDARY_NONE;

    for (uint32_t i = 0u; i < stream->count; ++i) {
        const XgPaintCmd* cmd = &stream->cmds[i];
        bool isDraw = true;

        /* ── 状态与层：它们是**边界**，不是绘制命令 ─────────────────────── */
        switch (cmd->type) {
        case XG_PAINT_CMD_PUSH_STATE: {
            if (depth >= kMaxStateDepth) {
                return XG_RENDER_COMMAND_LIMIT;
            }
            states[depth] = cmd->payload.state;
            ++depth;
            if (states[depth - 1u].clipId != 0u) {
                /* 当前状态的裁剪不可解析 ⇒ 受其约束的命令一律跳过（宁可少画，
                 * 不可画到裁剪之外——"裁剪是视觉效果"，画错比不画更糟）。 */
                (void)XgDiag_Emit(XG_DIAG_WARN, XG_UNSUPPORTED,
                                  "raster: clip id cannot be resolved without a clip table",
                                  __FILE__, __LINE__);
            }
            pendingBoundary = XG_BATCH_BOUNDARY_STATE_CMD;
            havePrev = false;
            isDraw = false;
            break;
        }
        case XG_PAINT_CMD_POP_STATE: {
            if (depth == 0u) {
                return XG_RANGE;
            }
            --depth;
            pendingBoundary = XG_BATCH_BOUNDARY_STATE_CMD;
            havePrev = false;
            isDraw = false;
            break;
        }
        case XG_PAINT_CMD_SET_BLEND:
        case XG_PAINT_CMD_SET_CLIP:
        case XG_PAINT_CMD_SET_TRANSFORM: {
            if (depth > 0u) {
                /* 状态增量作用于当前状态；变换已在录制期烘焙进几何，
                 * 故 transform 在光栅期不参与计算（07 篇 §2.3）。 */
                states[depth - 1u] = cmd->payload.state;
                if (cmd->type == XG_PAINT_CMD_SET_CLIP && states[depth - 1u].clipId != 0u) {
                    (void)XgDiag_Emit(XG_DIAG_WARN, XG_UNSUPPORTED,
                                      "raster: clip id cannot be resolved without a clip table",
                                      __FILE__, __LINE__);
                }
            }
            pendingBoundary = XG_BATCH_BOUNDARY_STATE_CMD;
            havePrev = false;
            isDraw = false;
            break;
        }
        case XG_PAINT_CMD_PUSH_LAYER: {
            if (layerDepth < kMaxLayerDepth) {
                const XgRectI bounds = cmd->payload.layer.bounds;
                const bool unlimited = layerBoundsUnlimited(bounds);
                if (layerDepth == 0u) {
                    layerClips[0] = bounds;
                    layerUnlimited[0] = unlimited;
                } else {
                    const bool prevUnlimited = layerUnlimited[layerDepth - 1u];
                    if (unlimited) {
                        /* 本层"不限" ⇒ **继承**外层约束。"不限"是交集的**单位元**
                         * （不施加约束），**不是**"清空裁剪"——若清空，内层不限会
                         * **放开**外层的裁剪（越界像素被画出去）。 */
                        layerClips[layerDepth] = layerClips[layerDepth - 1u];
                        layerUnlimited[layerDepth] = prevUnlimited;
                    } else if (prevUnlimited) {
                        /* 外层"不限" ⇒ 本层是唯一的约束。 */
                        layerClips[layerDepth] = bounds;
                        layerUnlimited[layerDepth] = false;
                    } else {
                        /* 两层都有约束 ⇒ 求交（交集为空 ⇒ 空矩形 ⇒ 裁掉一切）。 */
                        const XgRectI prevLayer = layerClips[layerDepth - 1u];
                        const int32_t x0 = (prevLayer.origin.x > bounds.origin.x)
                                               ? prevLayer.origin.x
                                               : bounds.origin.x;
                        const int32_t y0 = (prevLayer.origin.y > bounds.origin.y)
                                               ? prevLayer.origin.y
                                               : bounds.origin.y;
                        const int32_t px1 = prevLayer.origin.x + prevLayer.size.width;
                        const int32_t py1 = prevLayer.origin.y + prevLayer.size.height;
                        const int32_t bx1 = bounds.origin.x + bounds.size.width;
                        const int32_t by1 = bounds.origin.y + bounds.size.height;
                        const int32_t x1 = (px1 < bx1) ? px1 : bx1;
                        const int32_t y1 = (py1 < by1) ? py1 : by1;
                        layerClips[layerDepth] = XgRectI_Make(x0, y0, (x1 > x0) ? (x1 - x0) : 0,
                                                              (y1 > y0) ? (y1 - y0) : 0);
                        layerUnlimited[layerDepth] = false;
                    }
                }
                ++layerDepth;
            }
            pendingBoundary = XG_BATCH_BOUNDARY_LAYER;
            havePrev = false;
            isDraw = false;
            break;
        }
        case XG_PAINT_CMD_POP_LAYER: {
            if (layerDepth > 0u) {
                --layerDepth;
            }
            pendingBoundary = XG_BATCH_BOUNDARY_LAYER;
            havePrev = false;
            isDraw = false;
            break;
        }
        default:
            break;
        }
        if (!isDraw) {
            continue;
        }

        /* ── 绘制命令：取出生效状态与材质 ────────────────────────────────── */
        DrawState cur;
        memset(&cur, 0, sizeof(cur));
        const XgPaintRef* ref = nullptr;
        switch (cmd->type) {
        case XG_PAINT_CMD_FILL_RECT:
            cur.brush = cmd->payload.fillRect.brush;
            break;
        case XG_PAINT_CMD_FILL_PATH:
            cur.brush = cmd->payload.fillPath.brush;
            break;
        case XG_PAINT_CMD_STROKE_PATH:
            cur.brush = cmd->payload.strokePath.brush;
            cur.pen = cmd->payload.strokePath.pen;
            break;
        case XG_PAINT_CMD_DRAW_IMAGE:
        case XG_PAINT_CMD_DRAW_IMAGE_N:
            cur.brush = cmd->payload.drawImage.brush;
            ref = &cmd->payload.drawImage.ref;
            break;
        case XG_PAINT_CMD_DRAW_GLYPHS:
            ref = &cmd->payload.drawGlyphs.ref;
            break;
        default:
            /* 未知/无绘制语义的命令类型 ⇒ 不进批（也不产生 draw call）。 */
            continue;
        }
        if (ref != nullptr) {
            cur.hasResource = true;
            cur.ref = *ref;
        }
        if (depth > 0u) {
            const XgPaintState* st = &states[depth - 1u];
            cur.transform = st->transform;
            cur.blend = st->blend;
            cur.clipId = st->clipId;
            cur.opacity = st->opacity;
            cur.aaMode = st->aaMode;
        } else {
            cur.transform = kIdentity;
            cur.blend = static_cast<uint32_t>(XG_BLEND_SOURCE_OVER);
            cur.opacity = 1.0f;
        }
        cur.hasClip = layerClipRect(layerDepth, layerClips, layerUnlimited, &cur.clipRect);

        /* ── 世代校验（07 篇 §2.4）：失效的命令被拒绝（跳过），不参与合并 ── */
        bool stale = false;
        if (ref != nullptr && check != nullptr) {
            stale = (check(ref, checkUser) != XG_OK);
        }

        /* ── 边界判定：合并不得跨越任一边界 ─────────────────────────────── */
        uint32_t boundary = XG_BATCH_BOUNDARY_NONE;
        bool mergeable = false;
        if (stale) {
            /* 世代失效优先于其它理由：这条命令**必须被拒绝** ⇒ 它**独居一批**
             * （绝不能与别的命令共批：同批的命令共享它的状态与材质，而一个
             * 后端若按「boundary == GENERATION ⇒ 整批丢弃」处理，会连累同批
             * 的合法命令）。 */
            boundary = XG_BATCH_BOUNDARY_GENERATION;
        } else if (!havePrev) {
            boundary = pendingBoundary;
        } else if (!sameDrawState(prev, cur)) {
            boundary = XG_BATCH_BOUNDARY_STATE;
        } else if (prevType != cmd->type) {
            boundary = XG_BATCH_BOUNDARY_GEOMETRY;
        } else if (!sameMaterial(prev, cur)) {
            boundary = XG_BATCH_BOUNDARY_MATERIAL;
        } else {
            mergeable = true;
        }
        pendingBoundary = XG_BATCH_BOUNDARY_NONE;

        /* ── 落批：合并判定已在上一步完成 ⇒ 此处只把结论**写进**条目标志位 ─ */
        if (mergeable && scratch->batchCount > 0u) {
            ++mergedCount;
        } else {
            XG_PROPAGATE(growBatches(scratch, scratch->batchCount + 1u));
            XgBatch* batch = &scratch->batches[scratch->batchCount];
            memset(batch, 0, sizeof(*batch));
            batch->state.transform = cur.transform;
            batch->state.brush = cur.brush;
            batch->state.pen = cur.pen;
            batch->state.blend = cur.blend;
            batch->state.clipId = cur.clipId;
            batch->state.opacity = cur.opacity;
            batch->state.aaMode = cur.aaMode;
            batch->state.flags = 0u;
            batch->clipRect = cur.clipRect;
            batch->hasClip = cur.hasClip ? static_cast<uint8_t>(1u) : static_cast<uint8_t>(0u);
            batch->boundary = boundary;
            batch->firstItem = scratch->itemCount;
            batch->itemCount = 0u;
            ++scratch->batchCount;
        }

        XG_PROPAGATE(growItems(scratch, scratch->itemCount + 1u));
        XgBatchItem* item = &scratch->items[scratch->itemCount];
        item->cmd = *cmd;
        item->cmd.reserved = 0u;  /* 不变式：记录可逐字节比较（reserved 恒 0） */
        /* ⚠ **保留录制侧写入的其它标志位**（OPAQUE / HAS_CLIP / OPAQUE_CLR），
         *   但 SAME_STATE 位**以本模块为准**：只有批处理阶段拥有完整的状态模型
         *   ⇒ 它是这一位的唯一权威（公共面只定义了语义，没规定谁生产）。 */
        item->cmd.flags = static_cast<uint16_t>(cmd->flags & ~static_cast<uint16_t>(XG_PAINT_FLAG_SAME_STATE));
        if (mergeable) {
            item->cmd.flags = static_cast<uint16_t>(item->cmd.flags |
                                                    static_cast<uint16_t>(XG_PAINT_FLAG_SAME_STATE));
        }
        item->streamIndex = i;
        item->skip = stale ? static_cast<uint8_t>(1u) : static_cast<uint8_t>(0u);
        ++scratch->itemCount;
        /* 条目已归入**最后一批**（新建批时计数从 0 变 1；合并时计数 +1）。 */
        ++scratch->batches[scratch->batchCount - 1u].itemCount;
        if (stale) {
            ++skippedCount;
            /* ★ **世代失效条目独居一批**：切断 prev 状态 ⇒ 下一条命令**不会**
             *   被判为「同状态同类型同材质」而并进本批（否则失效条目不再独居，
             *   而一个按「boundary == GENERATION ⇒ 整批丢弃」处理的后端会**误丢
             *   一条合法命令**——这正是本行存在的理由）。
             *   后继批的边界记 GENERATION_SPLIT ⇒ 它**自身不含**失效条目 ⇒
             *   「整批丢弃」规则只作用于失效批。 */
            havePrev = false;
            pendingBoundary = XG_BATCH_BOUNDARY_GENERATION_SPLIT;
        } else {
            prev = cur;
            prevType = cmd->type;
            havePrev = true;
        }
    }

    out->batches = scratch->batches;
    out->items = scratch->items;
    out->batchCount = scratch->batchCount;
    out->itemCount = scratch->itemCount;
    out->mergedCount = mergedCount;
    out->skippedCount = skippedCount;
    return XG_OK;
}
