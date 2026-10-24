/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Theme.cpp
 *  模块:   platform（L1 平台抽象） / theme（平台主题与内置主题）
 *  职责:   内置主题的调色板、字体解析、图标与像素度量查询，以及主题代次
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **内置主题是"能力缺失"时的确定降级**：04 篇 §3.2 的降级表写明
 *      "THEME_NATIVE 缺失 ⇒ 使用内核内置主题（负责方 L1）"。故本文件提供的
 *      **不是**"假平台主题"，而是内核自带的**兜底主题**：它不声称自己是原生
 *      主题（能力位 `XG_PLATFORM_CAP_THEME_NATIVE` 不发布），只保证上层在
 *      任何平台上都拿得到一份**确定**的调色板与度量，不会因平台差异崩掉。
 *
 *      **主题是带代次的不可变快照**：调色板内容变化时代次递增，上层据此做
 *      **增量**刷新而不是全量 polish（04 篇 §9）。快照本身不被原地修改——
 *      调用方拿到的 `XgPalette` 是副本，改它不会影响内核。
 *
 *      **图标在本批次不可用**：内置主题不携带任何图标位图（位图是资产，不是
 *      代码），故图标查询返回 MILD 级的 `XG_UNSUPPORTED`——调用方据此走
 *      "无图标"路径，而不是把一个空图当成真图标画出来。
 *------------------------------------------------------------------------------
 *  依赖:   platform/internal/surfaceimpl、core/status
 *  导出:   XgPlatform_AskTheme、XgPlatformTheme_AskPalette/AskFont/AskIcon/
 *          AskPixelMetric/AskGeneration/Refresh
 *  不变量: 调色板下标即 XgPaletteRole 值；角色数恒为 24；代次单调不减
 *  线程:   ctx-confined（主题属平台线程；查询为只读快照）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（L1 平台抽象真实实现：主题层）
 *      2026-10-24  rev2  XgPlatformTheme_AskIcon 的失败路径**不再写出参**
 *                      （AGENTS §3.2「失败不写出参」/ 01 篇 §6 出参语义表）
 *      2026-10-24  rev3  **新增公共导出** `XgPlatform_AskTheme`：**薄转发**层内
 *                      `XgI_ThemeHandle`（不复制逻辑、不改既有语义）⇒ 主题句柄
 *                      首次有了**公共取得入口**（批次 9a 议题一）。
 *============================================================================*/
#include "Platform/Internal/SurfaceImpl.h"

#include <string.h>

namespace {

/* ── 主题代次（进程级；随 Refresh 递增） ───────────────────────────────── */
uint64_t gThemeGeneration = 1u;

/* ── 内置（浅色）调色板：下标即 XgPaletteRole ──────────────────────────── */
const uint32_t kBuiltinPalette[24] = {
    0x00000000u,  /* NONE */
    0xFFF0F0F0u,  /* WINDOW */
    0xFF000000u,  /* WINDOW_TEXT */
    0xFFFFFFFFu,  /* BASE */
    0xFF000000u,  /* TEXT */
    0xFFE0E0E0u,  /* BUTTON */
    0xFF000000u,  /* BUTTON_TEXT */
    0xFFFF0000u,  /* BRIGHT_TEXT */
    0xFFFFFFFFu,  /* LIGHT */
    0xFFCCCCCCu,  /* MIDLIGHT */
    0xFF808080u,  /* DARK */
    0xFFA0A0A0u,  /* MID */
    0xFF404040u,  /* SHADOW */
    0xFF0078D7u,  /* HIGHLIGHT */
    0xFFFFFFFFu,  /* HIGHLIGHTED_TEXT */
    0xFF0000EEu,  /* LINK */
    0xFF551A8Bu,  /* LINK_VISITED */
    0xFFF5F5F5u,  /* ALTERNATE_BASE */
    0xFFFFFDE7u,  /* TOOLTIP_BASE */
    0xFF000000u,  /* TOOLTIP_TEXT */
    0xFF7F7F7Fu,  /* PLACEHOLDER_TEXT */
    0xFF0078D7u,  /* ACCENT */
    0xFFFFFFFFu,  /* ACCENT_TEXT */
    0xFFD00000u,  /* ERROR_TEXT */
};

/* ── 内置像素度量（逻辑像素） ───────────────────────────────────────────── */
int32_t builtinMetric(uint32_t metric) {
    switch (metric) {
    case XG_PIXEL_METRIC_FRAME_WIDTH:        return 1;
    case XG_PIXEL_METRIC_TITLE_BAR_HEIGHT:   return 30;
    case XG_PIXEL_METRIC_MENU_BAR_HEIGHT:    return 24;
    case XG_PIXEL_METRIC_TOOLBAR_HEIGHT:     return 28;
    case XG_PIXEL_METRIC_STATUS_BAR_HEIGHT:  return 22;
    case XG_PIXEL_METRIC_SCROLLBAR_WIDTH:    return 14;
    case XG_PIXEL_METRIC_SCROLLBAR_EXTENDED: return 16;
    case XG_PIXEL_METRIC_RESIZE_GRIP_SIZE:   return 16;
    case XG_PIXEL_METRIC_ICON_SIZE:          return 16;
    case XG_PIXEL_METRIC_CURSOR_WIDTH:       return 1;
    case XG_PIXEL_METRIC_CURSOR_HEIGHT:      return 16;
    case XG_PIXEL_METRIC_TIP_MARGIN:         return 4;
    default:                                 return -1;
    }
}

/* 主题句柄校验：分区 + 世代号（防误传别的对象句柄） */
XgStatus resolveTheme(XgHandle theme) {
    if (XgHandle_IsNull(theme)) {
        return XG_STALE_HANDLE;
    }
    if (XgHandle_AskPartition(theme) != XG_PARTITION_THEME) {
        return XG_STALE_HANDLE;
    }
    if (XgHandle_AskGen(theme) != static_cast<uint8_t>(1)) {
        return XG_STALE_HANDLE;
    }
    return XG_OK;
}

} // namespace

/* ───────────────────────────────────────────────────────────────────────────
 * 公共 API
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgPlatform_AskTheme(XgHandle* out) {
    /* **薄转发**：层内 `XgI_ThemeHandle`（本文件下方）已含完整语义
     *   （out 空 ⇒ XG_BAD_PARAM；无后端 ⇒ XG_PLATFORM_NO_BACKEND；否则写出
     *   XG_PARTITION_THEME 分区的主题句柄）⇒ 此处**不复制逻辑**、不改语义。 */
    return XgI_ThemeHandle(out);
}

XgStatus XgPlatformTheme_AskPalette(XgHandle theme, XgPalette* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgStatus st = resolveTheme(theme);
    if (st != XG_OK) {
        return st;
    }
    out->version = 1u;
    out->reserved = 0u;
    for (int32_t i = 0; i < 24; ++i) {
        out->colors[i] = kBuiltinPalette[i];
    }
    return XG_OK;
}

XgStatus XgPlatformTheme_AskFont(XgHandle theme, const XgThemeFont* request, XgThemeFont* out) {
    if (request == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (request->structSize != static_cast<int32_t>(sizeof(XgThemeFont))) {
        return XG_BAD_PARAM;
    }
    const XgStatus st = resolveTheme(theme);
    if (st != XG_OK) {
        return st;
    }
    *out = *request;
    out->structSize = static_cast<int32_t>(sizeof(XgThemeFont));
    /* 内置主题不解析字体文件：只回"家族 + 样式名"（字体解析是 L3 的事） */
    if (out->family[0] == '\0') {
        XgI_CopyText(out->family, static_cast<int32_t>(sizeof(out->family)), "Sans");
    }
    const char* style = "Regular";
    if (request->slant == 1) {
        style = "Italic";
    } else if (request->slant == 2) {
        style = "Oblique";
    } else if (request->weight >= 600) {
        style = "Bold";
    }
    XgI_CopyText(out->styleName, static_cast<int32_t>(sizeof(out->styleName)), style);
    return XG_OK;
}

XgStatus XgPlatformTheme_AskIcon(XgHandle theme, uint32_t iconId, XgThemeIconInfo* info,
                                 void* rgba, int32_t cap, int32_t* written) {
    if (info == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgStatus st = resolveTheme(theme);
    if (st != XG_OK) {
        return st;
    }
    (void)iconId;
    (void)rgba;
    (void)cap;
    (void)written;
    /* ⚠ **失败不写出参**（AGENTS §3.2 / 01 篇 §6）：本实现恒返回 XG_UNSUPPORTED
     *   （内置主题不含图标位图，MILD 级缺失）⇒ 该码不是载荷载体 ⇒ info/written
     *   **保持调用方原值**，不置"中性值"。
     * ✅ 公共面已订正（include/XGUI/Platform/Theme.h rev2，2026-10-24）：两段式协议与
     *   XG_OVERFLOW 标注为**尚未启用**的**设计意图**（文本保留，它是未来实现的契约），
     *   并补 @retval XG_UNSUPPORTED ⇒ 头**不再说谎**；实现侧维持 XG_UNSUPPORTED。 */
    return XG_UNSUPPORTED;
}

XgStatus XgPlatformTheme_AskPixelMetric(XgHandle theme, uint32_t metric, int32_t* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgStatus st = resolveTheme(theme);
    if (st != XG_OK) {
        return st;
    }
    const int32_t value = builtinMetric(metric);
    if (value < 0) {
        return XG_UNSUPPORTED;
    }
    *out = value;
    return XG_OK;
}

XgStatus XgPlatformTheme_AskGeneration(XgHandle theme, uint64_t* gen) {
    if (gen == nullptr) {
        return XG_BAD_PARAM;
    }
    const XgStatus st = resolveTheme(theme);
    if (st != XG_OK) {
        return st;
    }
    *gen = gThemeGeneration;
    return XG_OK;
}

XgStatus XgPlatformTheme_Refresh(XgHandle theme) {
    const XgStatus st = resolveTheme(theme);
    if (st != XG_OK) {
        return st;
    }
    gThemeGeneration += 1u;
    return XG_OK;
}

/* ───────────────────────────────────────────────────────────────────────────
 * 内部访问
 * ──────────────────────────────────────────────────────────────────────── */
XgStatus XgI_ThemeHandle(XgHandle* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (!XgI_PlatformReady()) {
        return XG_PLATFORM_NO_BACKEND;
    }
    *out = XgHandle_Make(0u, static_cast<uint8_t>(1), XG_PARTITION_THEME);
    return XG_OK;
}

uint64_t XgI_ThemeGeneration(void) {
    return gThemeGeneration;
}
