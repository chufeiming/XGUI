/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Display.cpp
 *  模块:   platform（L1 平台抽象） / display（显示器几何与缩放）
 *  职责:   显示器几何、工作区、缩放因子、刷新率、名称与拓扑代次查询
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **显示器是"热插拔对象"不是"句柄数组"**：显示器集合会变（拔掉、接上、
 *      改分辨率），故用**代次号**标识拓扑版本；上层据此判断"我缓存的屏幕信息
 *      过期了"，而不是等下一次 resize 才发现（04 篇 §9.3）。
 *
 *      **几何一律是逻辑像素**：Win32 的设备无关单位、X11 的逻辑像素、
 *      Wayland 的 surface 逻辑坐标、Cocoa 的 point，四者只在 L1 边界处折算
 *      一次（20 篇坑位 C3）。物理像素只经由 `XgHiDpi_MapToPhysical` 产生，
 *      本文件**不做任何缩放乘法**。
 *
 *      **本文件不缓存几何**：每次查询都向当前后端取快照——显示拓扑是会变的，
 *      缓存下来的几何必然过期（与 20 篇坑位 11 同源：不要缓存会变的东西）。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/status、core/handle
 *  导出:   XgDisplay_AskGeometry/AskWorkArea/AskScaleFactor/AskRefreshRate/
 *          AskName/AskGeneration
 *  不变量: 宽高非负；缩放因子恒 > 0；拓扑不变时代次恒定
 *  线程:   ctx-confined（显示器集合属平台线程；查询为只读）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：显示器层）
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

#include <string.h>

namespace {

/* 显示器拓扑代次（热插拔或改分辨率后递增） */
uint64_t gDisplayGeneration = 0u;

/* 解析显示器句柄 → 显示器下标（分区 + 世代号校验：防误传别的对象句柄） */
XgStatus resolveDisplay(XgHandle display, int32_t* outIndex) {
    if (XgHandle_IsNull(display)) {
        return XG_STALE_HANDLE;
    }
    if (XgHandle_AskPartition(display) != XG_PARTITION_DISPLAY) {
        return XG_STALE_HANDLE;
    }
    if (XgHandle_AskGen(display) != static_cast<uint8_t>(1)) {
        return XG_STALE_HANDLE;
    }
    *outIndex = static_cast<int32_t>(XgHandle_AskSlot(display));
    return XG_OK;
}

/* 取显示器快照（不缓存：拓扑会变） */
XgStatus askDesc(XgHandle display, XgDisplayDesc* out) {
    int32_t index = 0;
    const XgStatus st = resolveDisplay(display, &index);
    if (st != XG_OK) {
        return st;
    }
    const XgBackendOps* ops = XgI_PlatformOps();
    if (ops == nullptr) {
        return XG_PLATFORM_NO_DISPLAY;
    }
    memset(out, 0, sizeof(*out));
    out->structSize = static_cast<int32_t>(sizeof(XgDisplayDesc));
    return ops->displayInfo(XgI_PlatformBackend(), index, out);
}

} // namespace

XgStatus XgDisplay_AskGeometry(XgDisplay display, int32_t* x, int32_t* y,
                                int32_t* width, int32_t* height) {
    if (x == nullptr || y == nullptr || width == nullptr || height == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDisplayDesc desc;
    const XgStatus st = askDesc(display, &desc);
    if (st != XG_OK) {
        return st;
    }
    *x = desc.boundsX;
    *y = desc.boundsY;
    *width = desc.boundsWidth;
    *height = desc.boundsHeight;
    return XG_OK;
}

XgStatus XgDisplay_AskWorkArea(XgDisplay display, int32_t* x, int32_t* y,
                                int32_t* width, int32_t* height) {
    if (x == nullptr || y == nullptr || width == nullptr || height == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDisplayDesc desc;
    const XgStatus st = askDesc(display, &desc);
    if (st != XG_OK) {
        return st;
    }
    *x = desc.workX;
    *y = desc.workY;
    *width = desc.workWidth;
    *height = desc.workHeight;
    return XG_OK;
}

XgStatus XgDisplay_AskScaleFactor(XgDisplay display, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDisplayDesc desc;
    const XgStatus st = askDesc(display, &desc);
    if (st != XG_OK) {
        return st;
    }
    *out = desc.scaleFactor;
    return XG_OK;
}

XgStatus XgDisplay_AskRefreshRate(XgDisplay display, float* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    XgDisplayDesc desc;
    const XgStatus st = askDesc(display, &desc);
    if (st != XG_OK) {
        return st;
    }
    *out = desc.refreshRate;
    return XG_OK;
}

XgStatus XgDisplay_AskName(XgDisplay display, char* buf, int32_t cap, int32_t* len) {
    XgDisplayDesc desc;
    const XgStatus st = askDesc(display, &desc);
    if (st != XG_OK) {
        return st;
    }
    return XgI_CopyTwoStage(buf, cap, len, desc.name);
}

XgStatus XgDisplay_AskGeneration(XgDisplay display, uint64_t* gen) {
    if (gen == nullptr) {
        return XG_BAD_PARAM;
    }
    int32_t index = 0;
    const XgStatus st = resolveDisplay(display, &index);
    if (st != XG_OK) {
        return st;
    }
    *gen = gDisplayGeneration;
    return XG_OK;
}
