/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   IntegrationHarness.h
 *  模块:   tests（集成测试） / integration（跨层链路夹具）
 *  职责:   集成测试的共享夹具：控件树、绘制探针、事件探针、像素缓冲
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **集成测试只走公共面**（`include/XGUI/` 下的公共头）：它的价值恰恰在于
 *      "从外部看引擎的行为"，而不是把层内实现换个地方再测一遍。故本夹具的
 *      所有探针都只依赖公共头的 API。
 *
 *      **探针状态一律挂在调用方的栈上**：绘制回调与事件处理器的 `user` 参数
 *      是公共 API 提供的扩展点 ⇒ 用它把探针传进去，而不是用文件级静态变量
 *      （17 篇禁"静态全局可变状态"）。唯一的受控全局是 `arena()`。
 *
 *      **`arena()` 是受控全局**（登记于本文件头）：样式表的解析产物是
 *      **arena-scoped** 的，而样式引擎会一直持有样式表句柄 ⇒ Arena 提前释放
 *      会留下悬空句柄（比泄漏更糟）。故 Arena 与进程同寿、**故意不释放**。
 *      它是函数内静态指针 ⇒ LSan 视其为可达根，不会报泄漏。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头：core/mem、core/handle、core/status、draw/rect、
 *          input/event、render/paintsink、render/paintcmd、render/cpuraster、
 *          widget/widget）
 *  导出:   namespace xguiint（夹具与探针）
 *  不变量: 探针的 `reset()` 后所有计数归零；像素缓冲恒为预乘 RGBA8
 *  线程:   单线程（测试框架单线程；探针非线程安全）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版（16 篇 §2 L4 集成测试层落地）
 *============================================================================*/
#ifndef XGUI_TESTS_INTEGRATION_INTEGRATIONHARNESS_H
#define XGUI_TESTS_INTEGRATION_INTEGRATIONHARNESS_H

#include <cstring>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Input/Event.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/Widget.h"

namespace xguiint {

/// 进程级 Arena（**受控全局**，理由见文件头；故意不释放）。
inline XgArena* arena() {
    static XgArena* instance = nullptr;
    if (instance == nullptr) {
        (void)XgArena_Create(0, &instance);
    }
    return instance;
}

/// 三节点控件树：root(PANEL，游离) → first(PANEL，挂 root) → second(LABEL，挂 first)。
///
/// ⚠ **second 必须已挂载**：样式引擎只在控件挂载时登记它 ⇒ 游离控件的样式
///   编译会返回 `XG_BAD_PARAM`（见 16 篇 §2 的样式链用例）。
struct WidgetTree {
    XgWidget root;
    XgWidget first;
    XgWidget second;
};

/// 造一棵三节点控件树；任一节点创建失败即返回 false。
inline bool buildTree(WidgetTree* tree) {
    if (tree == nullptr) {
        return false;
    }
    tree->root = XG_HANDLE_NULL;
    tree->first = XG_HANDLE_NULL;
    tree->second = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &tree->root) != XG_OK) {
        return false;
    }
    if (XgWidget_Create(XG_WIDGET_KIND_PANEL, tree->root, &tree->first) != XG_OK) {
        return false;
    }
    if (XgWidget_Create(XG_WIDGET_KIND_LABEL, tree->first, &tree->second) != XG_OK) {
        return false;
    }
    return true;
}

/// 扁平控件树：root(PANEL，游离) + 两个**同级**子项 childA(LABEL) / childB(BUTTON)。
///
/// ⚠ 两个子项都**直接挂在 root 上** ⇒ 布局容器与子项是同层关系（Flex 的
///   `SetItem` 登记的就是这种关系）。
struct FlatTree {
    XgWidget root;
    XgWidget childA;
    XgWidget childB;
};

/// 造一棵扁平控件树；任一节点创建失败即返回 false。
inline bool buildFlatTree(FlatTree* tree) {
    if (tree == nullptr) {
        return false;
    }
    tree->root = XG_HANDLE_NULL;
    tree->childA = XG_HANDLE_NULL;
    tree->childB = XG_HANDLE_NULL;
    if (XgWidget_Create(XG_WIDGET_KIND_PANEL, XG_HANDLE_NULL, &tree->root) != XG_OK) {
        return false;
    }
    if (XgWidget_Create(XG_WIDGET_KIND_LABEL, tree->root, &tree->childA) != XG_OK) {
        return false;
    }
    if (XgWidget_Create(XG_WIDGET_KIND_BUTTON, tree->root, &tree->childB) != XG_OK) {
        return false;
    }
    return true;
}

/// 绘制探针：记录绘制回调收到的上下文与访问顺序。
struct PaintProbe {
    int32_t  calls = 0;         ///< 回调被调用的次数
    int32_t  orderCount = 0;    ///< 记录的访问节点数
    int32_t  order[8] = {0};    ///< 访问顺序（句柄槽号；文档序 = 父先于子）
    XgHandle lastHandle = XG_HANDLE_NULL;
    bool     stylePresent = false;  ///< 绘制上下文是否带样式表（有编译产物时为 true）
    float    clipWidth = 0.0f;      ///< 本次裁剪矩形宽
    float    clipHeight = 0.0f;     ///< 本次裁剪矩形高
    float    scale = 0.0f;          ///< 绘制上下文的缩放因子
    float    deviceScale = 0.0f;    ///< 绘制上下文的设备像素缩放
    int32_t  emitPerCall = 0;       ///< >0 时每次回调发一条填充矩形命令
    int32_t  emitOrigin = 0;        ///< 发出命令的 x 起点（每次 +3，便于区分顺序）

    /// 清空计数与记录（保留 emit* 配置）。
    void reset() {
        calls = 0;
        orderCount = 0;
        lastHandle = XG_HANDLE_NULL;
        stylePresent = false;
        clipWidth = 0.0f;
        clipHeight = 0.0f;
        scale = 0.0f;
        deviceScale = 0.0f;
    }
};

/// 绘制回调：记录上下文，并（可选）发一条填充矩形命令。
inline XgStatus onProbePaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    PaintProbe* probe = static_cast<PaintProbe*>(user);
    if (probe == nullptr) {
        return XG_OK;
    }
    probe->calls += 1;
    probe->lastHandle = w;
    if (probe->orderCount < 8) {
        probe->order[probe->orderCount] = static_cast<int32_t>(XgHandle_AskSlot(w));
    }
    probe->orderCount += 1;
    if (ctx == nullptr) {
        return XG_OK;
    }
    probe->stylePresent = (ctx->style != nullptr);
    probe->scale = ctx->scale;
    probe->deviceScale = ctx->deviceScale;
    if (ctx->clip != nullptr) {
        probe->clipWidth = ctx->clip->size.width;
        probe->clipHeight = ctx->clip->size.height;
    }
    if (probe->emitPerCall > 0 && ctx->cmdSink != nullptr) {
        XgPaintCmd cmd;
        std::memset(&cmd, 0, sizeof(cmd));
        cmd.type = XG_PAINT_CMD_FILL_RECT;
        cmd.payload.fillRect.rect = XgRectI_Make(probe->emitOrigin, 2, 7, 5);
        probe->emitOrigin += 10;   /* 步长 10 > 矩形宽 7 ⇒ 各矩形互不重叠 */
        return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
    }
    return XG_OK;
}

/// 事件探针：记录处理器收到的载荷。
struct EventProbe {
    int32_t    calls = 0;
    XgEventType lastType = XG_EVENT_NONE;
    XgHandle   lastTarget = XG_HANDLE_NULL;
    uint64_t   lastSerial = 0;
    float      lastX = 0.0f;
    float      lastY = 0.0f;
    uint8_t    lastPhase = 0;
    uint32_t   lastButton = 0;

    /// 清空计数与记录。
    void reset() {
        calls = 0;
        lastType = XG_EVENT_NONE;
        lastTarget = XG_HANDLE_NULL;
        lastSerial = 0;
        lastX = 0.0f;
        lastY = 0.0f;
        lastPhase = 0;
        lastButton = 0;
    }
};

/// 事件处理器：记录载荷并接受事件（终止后续阶段）。
inline XgDispatchResult onProbeEvent(XgEvent* ev, void* user) {
    EventProbe* probe = static_cast<EventProbe*>(user);
    if (probe == nullptr || ev == nullptr) {
        return XG_DISPATCH_CONTINUE;
    }
    probe->calls += 1;
    probe->lastType = ev->type;
    probe->lastTarget = ev->target;
    probe->lastSerial = ev->serial;
    probe->lastX = ev->u.pointer.positionX;
    probe->lastY = ev->u.pointer.positionY;
    probe->lastPhase = ev->u.pointer.phase;
    probe->lastButton = ev->u.pointer.button;
    return XG_DISPATCH_ACCEPT;
}

/// 事件处理器：记录载荷但**继续**本阶段（不终止后续阶段）。
inline XgDispatchResult onProbeEventContinue(XgEvent* ev, void* user) {
    EventProbe* probe = static_cast<EventProbe*>(user);
    if (probe == nullptr || ev == nullptr) {
        return XG_DISPATCH_CONTINUE;
    }
    probe->calls += 1;
    probe->lastType = ev->type;
    probe->lastTarget = ev->target;
    probe->lastSerial = ev->serial;
    probe->lastX = ev->u.pointer.positionX;
    probe->lastY = ev->u.pointer.positionY;
    probe->lastPhase = ev->u.pointer.phase;
    probe->lastButton = ev->u.pointer.button;
    return XG_DISPATCH_CONTINUE;
}

/// 像素缓冲（宿主分配，CPU 光栅的目标）。
struct PixelBuffer {
    static constexpr int32_t kWidth = 64;
    static constexpr int32_t kHeight = 48;

    uint8_t pixels[kWidth * kHeight * 4];
    XgPixmap view;

    /// 清零像素并复位视图。
    PixelBuffer() { reset(); }

    /// 清零像素并复位视图。
    void reset() {
        std::memset(pixels, 0, sizeof(pixels));
        std::memset(&view, 0, sizeof(view));
        view.pixels = pixels;
        view.width = kWidth;
        view.height = kHeight;
        view.stride = kWidth * 4;
        view.format = XG_TEXFMT_RGBA8;
    }

    /// 取 (x,y) 处的像素（打包为 0xAARRGGBB）。
    uint32_t at(int32_t x, int32_t y) const {
        const int32_t index = (y * kWidth + x) * 4;
        return (static_cast<uint32_t>(pixels[index + 3]) << 24) |
               (static_cast<uint32_t>(pixels[index + 2]) << 16) |
               (static_cast<uint32_t>(pixels[index + 1]) << 8) |
               static_cast<uint32_t>(pixels[index + 0]);
    }
};

/// 从属性表取某属性；不存在返回 false。
inline bool styleEntry(const XgStyleTable& table, XgStylePropId prop, XgStyleValue* out) {
    return XgStyleTable_Get(&table, prop, out) == XG_OK;
}

} // namespace xguiint

#endif /* XGUI_TESTS_INTEGRATION_INTEGRATIONHARNESS_H */
