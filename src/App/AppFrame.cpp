/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   AppFrame.cpp
 *  模块:   app（L9 应用与扩展） / frame（应用帧循环）
 *  职责:   L9 应用帧循环：帧图的挂载/失效、arrange→solve→sync→paint 的编排与帧统计
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是「求解 → 回写 → 绘制」的生产调用方**（缺口 D-16 / D-13）：
 *      `XgLayout_Solve()` 此前**只有测试**在调，`XgWidgetCore_Arrange`（控件 bounds
 *      的唯一写入者）在生产路径**零调用** ⇒ 公共面「样式 → 绘制」链结构性不可达。
 *      本文件把四步串成一条**真实生产路径**：arrange（可用空间）→ solve（求几何）
 *      → sync（回写 bounds）→ paint（出像素），并由事件循环的空闲路径驱动。
 *
 *      **只做调用与编排，不复制求解逻辑**：求解器在 L6（`src/Layout/`），本层只
 *      调公共面；**依赖只向下**（L9 → L6/L7）。四步的顺序与"失败即中止"是本层
 *      唯一的编排责任：某步失败 ⇒ 后续步骤**不执行**，并把**该步的原始错误码**
 *      逐位上报（不吞、不改写）——这是"公共头承诺 ⇒ 实现必须兑现"的落地形态。
 *
 *      **帧图是脏驱动的**：内容变化走 `XgI_AppFrame_Invalidate`（同时做
 *      `XgLayout_Invalidate` 的父链失效传播与置脏）；不脏的帧**空转**（计一次
 *      skipped）⇒ 事件空转时不会反复求解。失败时**保持脏** ⇒ 下次空闲会重试。
 *      **"内容脏"与"区域脏"分开**（07 篇 §3.3）：内容脏 ⇒ 重排 + 重绘；只重绘
 *      请求（`XgI_AppFrame_RequestPaint`）⇒ **只跑绘制**（②③ 成对 ⇒ 一并跳过）
 *      ⇒ 一次纯重绘不必重跑整棵布局求解。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/appframe、app/internal/appstore、app/application、
 *          core/handle、core/thread、layout/layout、widget/widget
 *  导出:   XgI_AppFrame_RealOps/Attach/Detach/Invalidate/InvalidateAll/
 *          RequestPaint/Step/AskStats/Hook
 *  不变量: 帧步骤严格按 arrange→solve→sync→paint 顺序；任一步失败即中止且
 *          返回该步原始错误码；帧图的计数器与实际执行次数一致；"只重绘"时
 *          arrange/solve/sync 一律不执行
 *  线程:   thread-affine（帧图归属应用实例的亲和线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（L9 应用帧循环：帧图挂载/失效、四步编排与统计）
 *============================================================================*/
#include "App/Internal/AppFrame.h"

#include <string.h>

#include "App/Internal/AppStore.h"
#include "App/Internal/AppTypes.h"

#include "XGUI/App/Application.h"
#include "XGUI/Core/Thread.h"
#include "XGUI/Layout/Layout.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 生产用的真实四步（与公共头的承诺逐条对应） ──────────────────────────── */

XgStatus realArrange(XgLayout layout, XgWidget container, const XgRectF* rect) {
    return XgLayout_Arrange(layout, container, rect);
}

XgStatus realSolve(XgLayout layout, XgHandle container, int32_t* outUnsatisfied) {
    return XgLayout_Solve(layout, container, outUnsatisfied);
}

XgStatus realSync(XgWidget container, XgLayout layout) {
    /* 批次 4 冻结的几何桥（缺口 D-13/D-16 的那一段）：把 L6 算出的几何写进
     * 控件 bounds。⚠ 该导出是**弱引用**（见 AppFrame.h 的说明）：尚无链接期符号
     * 时地址为 NULL ⇒ 如实返回 `XG_NOT_IMPLEMENTED`（"能力缺失"，MILD 级），
     * **不吞、不改写**；符号存在时自动绑定到真实实现。
     * ⚠ 用 volatile 中转变量承接地址：直接与 nullptr 比较会被编译器判成
     *   "恒非空"（-Waddress ⇒ -Werror 下报错），而弱符号恰恰**可能**为 NULL。 */
    XgStatus (*volatile bridge)(XgWidget, XgLayout) = &XgWidget_SyncLayoutGeometry;
    if (bridge == nullptr) {
        return XG_NOT_IMPLEMENTED;
    }
    return bridge(container, layout);
}

XgStatus realPaint(XgWidget root, void* cmdSink, const XgRectI* viewport) {
    return XgWidget_PaintTree(root, cmdSink, viewport);
}

const XgAppFrameOps kRealOps = {realArrange, realSolve, realSync, realPaint};

/// 把帧图的状态拷进统计快照。
void fillStats(XgAppFrameStats* out, const XgAppFrameGraph& g) {
    out->frames = g.frames;
    out->layoutPasses = g.layoutPasses;
    out->syncPasses = g.syncPasses;
    out->paintPasses = g.paintPasses;
    out->skipped = g.skipped;
    out->errors = g.errors;
    out->lastUnsatisfied = g.lastUnsatisfied;
    out->lastStatus = g.lastStatus;
}

/// 登记一次帧步骤失败（计数器 + 最近状态）。
void recordError(XgAppFrameGraph& g, XgStatus st) {
    g.errors += 1u;
    g.lastStatus = st;
}

/// 解析应用实例并校验线程亲和（**调用方须已持有层内互斥量**）。
XgStatus resolveApp(XgHandle app, XgAppSlot** out) {
    const XgStatus st = XgI_AppStore_Resolve(app, XG_APP_OBJ_APPLICATION, out);
    if (st != XG_OK) {
        return st;
    }
    if ((*out)->affinity != XgThread_Current()) {
        return XG_WRONG_THREAD;
    }
    return XG_OK;
}

}  // namespace

const XgAppFrameOps* XgI_AppFrame_RealOps(void) {
    return &kRealOps;
}

XgStatus XgI_AppFrame_Attach(XgApplication app, XgWidget root, XgLayout layout, void* cmdSink,
                             const XgRectF* container, const XgRectI* viewport) {
    if (XgHandle_IsNull(root) || XgHandle_IsNull(layout) || cmdSink == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK) {
        XgAppFrameGraph& g = slot->frame;
        memset(&g, 0, sizeof(g));
        g.root = root;
        g.layout = layout;
        g.cmdSink = cmdSink;
        if (container != nullptr) {
            g.container = *container;
        }
        if (viewport != nullptr) {
            g.viewport = *viewport;
            g.hasViewport = true;
        }
        g.attached = true;
        g.dirty = true;  /* 首帧必出 */
        g.lastStatus = XG_OK;
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgI_AppFrame_Detach(XgApplication app) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK) {
        if (!slot->frame.attached) {
            st = XG_NOT_FOUND;
        } else {
            memset(&slot->frame, 0, sizeof(slot->frame));
        }
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgI_AppFrame_Invalidate(XgApplication app, XgWidget widget) {
    if (XgHandle_IsNull(widget)) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK) {
        XgAppFrameGraph& g = slot->frame;
        if (!g.attached) {
            st = XG_NOT_FOUND;
        } else {
            /* 失效传播：沿父链向上标记脏（08 篇 §6.2）。返回码原样上报。 */
            st = XgLayout_Invalidate(g.layout, widget);
            if (st == XG_OK) {
                g.dirty = true;
                g.repaintOnly = false;  /* 内容脏 ⇒ 重排 + 重绘（覆盖"只重绘"） */
            }
        }
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgI_AppFrame_InvalidateAll(XgApplication app) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK) {
        XgAppFrameGraph& g = slot->frame;
        if (!g.attached) {
            st = XG_NOT_FOUND;
        } else {
            /* 根节点自身打脏 ⇒ 整棵子树被标记（父链传播的顶端）。 */
            const XgStatus ist = XgLayout_Invalidate(g.layout, g.root);
            if (ist == XG_OK) {
                g.dirty = true;
                g.repaintOnly = false;  /* 内容脏 ⇒ 重排 + 重绘 */
            }
            st = ist;
        }
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgI_AppFrame_RequestPaint(XgApplication app) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK) {
        if (!slot->frame.attached) {
            st = XG_NOT_FOUND;
        } else {
            slot->frame.dirty = true;
            slot->frame.repaintOnly = true;  /* 区域脏 ⇒ 只重绘（不重排） */
        }
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgI_AppFrame_Step(XgApplication app, const XgAppFrameOps* ops, XgAppFrameStats* out) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    XgAppFrameGraph& g = slot->frame;
    if (!g.attached) {
        XgI_App_Unlock();
        return XG_NOT_FOUND;
    }
    if (ops == nullptr) {
        ops = &kRealOps;
    }

    /* 不脏 ⇒ 空转：四步一步都不执行（计 skipped），返回成功。 */
    if (!g.dirty) {
        g.skipped += 1u;
        if (out != nullptr) {
            fillStats(out, g);
        }
        XgI_App_Unlock();
        return XG_OK;
    }

    /* "区域脏"（只重绘）⇒ 几何没变 ⇒ 不重排：arrange/solve/sync **一律不执行**
     * （②③ 必须成对 ⇒ 一并跳过，07 篇 §3.3）。 */
    const bool doLayout = !g.repaintOnly;

    /* ① 可用空间（可空 ⇒ 宿主已自行分配过）。 */
    if (doLayout && ops->arrange != nullptr) {
        st = ops->arrange(g.layout, g.root, &g.container);
        if (st != XG_OK) {
            recordError(g, st);
            if (out != nullptr) {
                fillStats(out, g);
            }
            XgI_App_Unlock();
            return st;  /* 失败即中止：②③④ 一律不执行 */
        }
    }

    if (doLayout) {
        /* ② 求解几何。 */
        int32_t unsatisfied = 0;
        st = ops->solve(g.layout, g.root, &unsatisfied);
        if (st != XG_OK) {
            recordError(g, st);
            if (out != nullptr) {
                fillStats(out, g);
            }
            XgI_App_Unlock();
            return st;  /* 失败即中止：③④ 不执行 */
        }
        g.layoutPasses += 1u;
        g.lastUnsatisfied = unsatisfied;

        /* ③ 回写几何到控件 bounds（必须与 ② 成对）。 */
        st = ops->sync(g.root, g.layout);
        if (st != XG_OK) {
            recordError(g, st);
            if (out != nullptr) {
                fillStats(out, g);
            }
            XgI_App_Unlock();
            return st;  /* 失败即中止：④ 不执行 */
        }
        g.syncPasses += 1u;
    }

    /* ④ 出像素。 */
    st = ops->paint(g.root, g.cmdSink, g.hasViewport ? &g.viewport : nullptr);
    if (st != XG_OK) {
        recordError(g, st);
        if (out != nullptr) {
            fillStats(out, g);
        }
        XgI_App_Unlock();
        return st;
    }
    g.paintPasses += 1u;

    g.frames += 1u;
    g.dirty = false;  /* 本帧已出 ⇒ 不再脏（失败时保持脏 ⇒ 下次重试） */
    g.repaintOnly = false;
    g.lastStatus = XG_OK;
    if (out != nullptr) {
        fillStats(out, g);
    }
    XgI_App_Unlock();
    return XG_OK;
}

XgStatus XgI_AppFrame_AskStats(XgApplication app, XgAppFrameStats* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    XgStatus st = resolveApp(app, &slot);
    if (st == XG_OK) {
        fillStats(out, slot->frame);
    }
    XgI_App_Unlock();
    return st;
}

XgStatus XgI_AppFrame_Hook(XgHandle user) {
    return XgI_AppFrame_Step(static_cast<XgApplication>(user), nullptr, nullptr);
}
