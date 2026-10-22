/*==============================================================================
 *  XGUI — 控件画廊验收器（gallery）
 *------------------------------------------------------------------------------
 *  文件:   Main.cpp
 *  模块:   tools/devtools（引擎配套工具） / gallery（控件自检台）
 *  职责:   排开全部控件 × 交互状态，产出画廊 PNG + 清单，并给出机器可判的断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **它是 L7 控件默认外观的唯一可视回归网**：13 个行为型控件的默认绘制刚
 *      落地，但没有任何工具能一眼看全它们 ⇒ 控件外观只能靠读代码想象。本台把
 *      "控件 × 交互状态"的笛卡尔积排开画成一张大图，并在同一次运行里给出
 *      **机器可判**的断言。
 *
 *      **判据（自检模式，退出码非 0 即失败）**：
 *        · 判据 A：**有默认绘制器且未声明"有意为空"的格子必须非空**（空白 = 失败）。
 *          "有没有默认绘制器"现场问引擎（XgIWidget_DefaultPaint），不硬编码。
 *          ⚠ **"有意为空"是显式豁免**：目录项逐控件声明豁免理由 ⇒ 归因写作
 *          `INTENTIONAL_BLANK`，理由同时进清单与控制台豁免表 ⇒ 豁免可见可审；
 *          豁免**不豁免判据 B**，也不豁免"豁免过期"告警。
 *        · 判据 B：**每个格子的装配 / 状态驱动 / 绘制状态码都必须是 XG_OK**。
 *        · 判据 C：**结构性缺口**（该 kind 没有默认绘制器 ⇒ 必然空白）单列计数
 *          并如实报出，默认不判红（否则本台永远红，失去回归网价值）；
 *          `--strict-gaps` 可把它升级为判红（引擎补齐默认绘制后即可转绿）。
 *        · 空白格子**绝不**被当成"正常"：要么判红（判据 A），要么进缺口清单，
 *          要么带理由进豁免表。
 *
 *      **确定性**：同一输入两次运行 ⇒ PNG 逐位相同（光栅确定；不读时钟；状态
 *      时间戳固定为 0；字模表只读；命令顺序 = 控件树顺序）⇒ 可进黄金快照。
 *
 *      **全程无 DISPLAY**：走离屏表面后端（与 drawbench 同一套路）。
 *
 *  用法:
 *      xgui_gallery [--out=PATH] [--manifest=PATH] [--blank-cell=N] [--strict-gaps]
 *      默认输出 build/gallery/gallery.png（清单 build/gallery/gallery.txt）
 *============================================================================*/
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

/* XGUI 公共契约（纯 C ABI 面） */
extern "C" {
#include "XGUI/Core/Status.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Surface.h"
#include "XGUI/Widget/Widget.h"
}

/* 支撑层：PNG 编码（自研，无第三方依赖）+ 文件写入 */
#include "FileIO.h"
#include "ImageIO.h"

#include "Font.h"
#include "Gallery.h"

namespace {

/* ── 布局常量（决定画布尺寸；改这里就会改 PNG 尺寸） ─────────────────────── */
constexpr int32_t kCellW = 140;   ///< 单格宽（像素）
constexpr int32_t kCellH = 84;    ///< 单格高（像素）
constexpr int32_t kGap = 6;       ///< 格间水平间距
constexpr int32_t kRowGap = 8;    ///< 行间垂直间距
constexpr int32_t kLabelH = 16;   ///< 状态下标注带高
constexpr int32_t kNameW = 120;   ///< 控件名列宽
constexpr int32_t kHeaderH = 24;  ///< 表头高
constexpr int32_t kMargin = 8;    ///< 画布外边距
constexpr int32_t kLabelScale = 2;///< 标注缩放（5x7 点阵 × 2 = 10x14）

/* ── 配色（直通 alpha；画布全程不透明） ───────────────────────────────────── */
constexpr uint8_t kCanvasR = 14, kCanvasG = 15, kCanvasB = 20;
constexpr uint8_t kTextR = 205, kTextG = 210, kTextB = 220;
constexpr uint8_t kSubTextR = 150, kSubTextG = 155, kSubTextB = 172;
constexpr uint8_t kBorderR = 70, kBorderG = 74, kBorderB = 88;
constexpr uint8_t kGapR = 122, kGapG = 92, kGapB = 40;      ///< 结构性缺口（琥珀）
constexpr uint8_t kFailR = 224, kFailG = 72, kFailB = 72;     ///< 空白/失败（红）
constexpr uint8_t kErrR = 220, kErrG = 60, kErrB = 200;       ///< API 错误（品红）
constexpr uint8_t kIntentR = 86, kIntentG = 132, kIntentB = 214;  ///< 有意为空（蓝）

/// 命令行选项。
struct Options {
    std::string outPath = "build/gallery/gallery.png";   ///< PNG 输出路径
    std::string manifestPath;                            ///< 清单输出路径（空 ⇒ 跟随 PNG）
    int32_t blankCell = -1;                              ///< 人为置空的格子号（-1 = 不注入）
    bool strictGaps = false;                             ///< 结构性缺口是否判红
    bool staleDemo = false;                              ///< 自检：构造"豁免过期"场景（标签能画了）
};

/// 解析命令行。
Options ParseArgs(int argc, char** argv) {
    Options opt;
    for (int32_t i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strncmp(arg, "--out=", 6) == 0) {
            opt.outPath = arg + 6;
        } else if (std::strncmp(arg, "--manifest=", 11) == 0) {
            opt.manifestPath = arg + 11;
        } else if (std::strncmp(arg, "--blank-cell=", 13) == 0) {
            opt.blankCell = std::atoi(arg + 13);
        } else if (std::strcmp(arg, "--strict-gaps") == 0) {
            opt.strictGaps = true;
        } else if (std::strcmp(arg, "--stale-demo") == 0) {
            opt.staleDemo = true;
        } else {
            std::printf("未知参数: %s（用法见文件头）\n", arg);
            std::exit(2);
        }
    }
    if (opt.manifestPath.empty()) {
        opt.manifestPath = opt.outPath + ".txt";
    }
    return opt;
}

/// 预乘 alpha 的反预乘（PNG 要的是直通 alpha；画布不透明 ⇒ 实际是恒等）。
void UnpremultiplyInPlace(uint8_t* rgba, size_t pixels) {
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t a = rgba[i * 4u + 3u];
        if (a == 0u) {
            rgba[i * 4u + 0u] = 0u;
            rgba[i * 4u + 1u] = 0u;
            rgba[i * 4u + 2u] = 0u;
            continue;
        }
        if (a == 255u) {
            continue;
        }
        for (int32_t c = 0; c < 3; ++c) {
            const size_t idx = i * 4u + static_cast<size_t>(c);
            const int32_t v = (static_cast<int32_t>(rgba[idx]) * 255 + static_cast<int32_t>(a) / 2) /
                              static_cast<int32_t>(a);
            rgba[idx] = static_cast<uint8_t>(v > 255 ? 255 : v);
        }
    }
}

/// 确保输出文件的父目录存在（**用错误码重载**：内核禁异常）。
///
/// @param[in] path 输出文件路径。
/// @return true 表示目录已就绪（或不需要目录）。
bool EnsureParentDir(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    if (slash == std::string::npos) {
        return true;  /* 落在当前目录 */
    }
    const std::string dir = path.substr(0, slash);
    if (dir.empty()) {
        return true;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return !ec || std::filesystem::is_directory(dir);
}

/// 一格是否**判红**（空白或链路报错）。
bool CellFailed(const gallery::CellResult& r) {
    return r.gap == gallery::Gap::Blank || r.buildStatus != XG_OK ||
           r.stateStatus != XG_OK || r.paintStatus != XG_OK;
}

}  // namespace

int main(int argc, char** argv) {
    const Options opt = ParseArgs(argc, argv);
    const gallery::ControlSpec* catalog = gallery::Catalog();
    const int32_t rows = gallery::CatalogCount();
    const int32_t cols = gallery::kStateCount;
    const int32_t cellCount = rows * cols;

    std::printf("XGUI 控件画廊验收器（gallery）\n");
    std::printf("输出 PNG: %s\n", opt.outPath.c_str());
    std::printf("清单:     %s\n\n", opt.manifestPath.c_str());

    /* ── 1. 平台初始化（强制离屏后端） ─────────────────────────────────── */
    XgPlatformOptions popts{};
    popts.structSize = static_cast<int32_t>(sizeof(XgPlatformOptions));
    popts.platformName = "offscreen";
    popts.appName = "XGUI gallery";
    popts.user = nullptr;
    XgStatus st = XgPlatform_Initialize(&popts);
    if (st != XG_OK) {
        std::printf("  [FAIL] XgPlatform_Initialize(offscreen) -> %s\n", XgStatus_Text(st));
        return 2;
    }
    char backend[128] = {0};
    int32_t backendLen = 0;
    (void)XgPlatform_AskBackendName(backend, static_cast<int32_t>(sizeof(backend)), &backendLen);
    std::printf("  后端: %s\n", backendLen > 0 ? backend : "<未知>");

    /* ── 宿主样式（表面型控件的真实外观由宿主样式给出） ─────────────────── */
    st = gallery::InstallHostStyles(opt.staleDemo);
    if (st != XG_OK) {
        std::printf("  [FAIL] InstallHostStyles -> %s\n", XgStatus_Text(st));
        (void)XgPlatform_Shutdown();
        return 2;
    }
    if (opt.staleDemo) {
        std::printf("  [自检] --stale-demo：已给标签加背景 ⇒ 其\"有意为空\"豁免变"
                    "**过期** ⇒ 应当报出\"豁免过期\"告警\n");
    }

    /* ── 2. 布局与离屏表面 ─────────────────────────────────────────────── */
    const int32_t canvasW = kMargin + kNameW + cols * (kCellW + kGap) + kMargin;
    const int32_t canvasH = kMargin + kHeaderH + rows * (kCellH + kLabelH + kRowGap) + kMargin;
    std::printf("  布局: 控件 %d 行 × 状态 %d 列 = %d 格；单格 %dx%d；画布 %dx%d\n",
                static_cast<int>(rows), static_cast<int>(cols), static_cast<int>(cellCount),
                static_cast<int>(kCellW), static_cast<int>(kCellH), static_cast<int>(canvasW),
                static_cast<int>(canvasH));

    XgSurfaceDesc desc{};
    desc.structSize = static_cast<int32_t>(sizeof(XgSurfaceDesc));
    desc.width = static_cast<uint32_t>(canvasW);
    desc.height = static_cast<uint32_t>(canvasH);
    desc.format = XG_SURFACE_FORMAT_R8G8B8A8;
    desc.usage = XG_SURFACE_USAGE_RENDER | XG_SURFACE_USAGE_READBACK;
    desc.isWindow = 0;
    XgHandle surface = XG_HANDLE_NULL;
    st = XgSurface_Create(&desc, &surface);
    if (st != XG_OK) {
        std::printf("  [FAIL] XgSurface_Create -> %s\n", XgStatus_Text(st));
        (void)XgPlatform_Shutdown();
        return 2;
    }
    const void* native = nullptr;
    uint32_t stride = 0u;
    st = XgSurface_AskPixelBuffer(surface, &native, &stride);
    if (st != XG_OK || native == nullptr) {
        std::printf("  [FAIL] XgSurface_AskPixelBuffer -> %s\n", XgStatus_Text(st));
        (void)XgSurface_Destroy(surface);
        (void)XgPlatform_Shutdown();
        return 2;
    }
    uint8_t* surfacePixels = static_cast<uint8_t*>(const_cast<void*>(native));

    /* ── 3. 逐格渲染 ───────────────────────────────────────────────────── */
    gallery::Canvas canvas;
    canvas.Init(canvasW, canvasH, kCanvasR, kCanvasG, kCanvasB);

    std::vector<gallery::CellResult> results(static_cast<size_t>(cellCount));
    std::vector<uint8_t> cellPixels;

    int32_t nonEmpty = 0;      ///< 有内容像素的格子数
    int32_t blankCells = 0;    ///< 空白格子数（全部）
    int32_t noPainterCells = 0;///< 无默认绘制器（结构缺口）格子数
    int32_t failedCells = 0;   ///< 判红的格子数
    int32_t apiErrors = 0;     ///< 链路报错的格子数
    int32_t intentionalBlankCells = 0;  ///< 显式豁免（"有意为空"）格子数
    int32_t staleExemptions = 0;        ///< 豁免已过期（声明了豁免却画出了内容）
    int64_t glyphTotal = 0;    ///< 字形命令总数（L3 未落地 ⇒ 应为 0）
    int32_t paintableKinds = 0;///< 有默认绘制器的控件数

    for (int32_t r = 0; r < rows; ++r) {
        const gallery::ControlSpec& spec = catalog[r];
        const bool paintable = gallery::HasDefaultPainter(spec.kind);
        if (paintable) {
            ++paintableKinds;
        }
        for (int32_t c = 0; c < cols; ++c) {
            const gallery::State state = static_cast<gallery::State>(c);
            const int32_t index = r * cols + c;
            gallery::CellResult& res = results[static_cast<size_t>(index)];

            const XgStatus rst = gallery::RenderCell(spec, state, kCellW, kCellH,
                                                      cellPixels, res);
            if (rst != XG_OK && res.paintStatus == XG_OK) {
                res.paintStatus = rst;
            }

            /* 负例注入：人为把某格置空（验证断言真的会判红）。 */
            if (opt.blankCell == index) {
                for (size_t i = 0; i < cellPixels.size(); i += 4u) {
                    cellPixels[i + 0u] = 24u;
                    cellPixels[i + 1u] = 26u;
                    cellPixels[i + 2u] = 34u;
                    cellPixels[i + 3u] = 255u;
                }
                res.contentPixels = 0;
                res.gap = gallery::Gap::Blank;
                std::printf("  [注入] 第 %d 格（%s · %s）被人为置空（自检负例验证）\n",
                            static_cast<int>(index), spec.name, gallery::StateName(state));
            }

            const int32_t cellX = kMargin + kNameW + c * (kCellW + kGap);
            const int32_t cellY = kMargin + kHeaderH + r * (kCellH + kLabelH + kRowGap);
            canvas.Composite(cellX, cellY, kCellW, kCellH, cellPixels.data());

            uint8_t br = kBorderR, bg = kBorderG, bb = kBorderB;
            if (res.buildStatus != XG_OK || res.stateStatus != XG_OK || res.paintStatus != XG_OK) {
                br = kErrR; bg = kErrG; bb = kErrB;
                ++apiErrors;
            } else if (res.gap == gallery::Gap::Blank) {
                br = kFailR; bg = kFailG; bb = kFailB;
            } else if (res.gap == gallery::Gap::IntentionalBlank) {
                br = kIntentR; bg = kIntentG; bb = kIntentB;
                ++intentionalBlankCells;
            } else if (res.gap == gallery::Gap::NoPainter) {
                br = kGapR; bg = kGapG; bb = kGapB;
                ++noPainterCells;
            }
            canvas.StrokeRect(cellX, cellY, kCellW, kCellH, br, bg, bb);

            if (res.contentPixels > 0) {
                ++nonEmpty;
                if (spec.blankReason != nullptr) {
                    ++staleExemptions;  /* 豁免已过期：控件现在能画出内容 */
                }
            } else {
                ++blankCells;
            }
            glyphTotal += res.glyphCommands;
            if (CellFailed(res)) {
                ++failedCells;
            }
        }
    }

    /* ── 4. 标注（表头 + 控件名 + 状态名） ─────────────────────────────── */
    for (int32_t c = 0; c < cols; ++c) {
        const int32_t x = kMargin + kNameW + c * (kCellW + kGap) + 2;
        gallery::DrawText(canvas.rgba.data(), canvas.width, canvas.height, x, kMargin + 4,
                          gallery::StateName(static_cast<gallery::State>(c)),
                          kTextR, kTextG, kTextB, kLabelScale);
    }
    for (int32_t r = 0; r < rows; ++r) {
        const gallery::ControlSpec& spec = catalog[r];
        const int32_t rowY = kMargin + kHeaderH + r * (kCellH + kLabelH + kRowGap);
        gallery::DrawText(canvas.rgba.data(), canvas.width, canvas.height, kMargin,
                          rowY + (kCellH / 2) - 7, spec.name, kTextR, kTextG, kTextB, kLabelScale);
        for (int32_t c = 0; c < cols; ++c) {
            const int32_t x = kMargin + kNameW + c * (kCellW + kGap) + 2;
            gallery::DrawText(canvas.rgba.data(), canvas.width, canvas.height, x,
                              rowY + kCellH + 3,
                              gallery::StateName(static_cast<gallery::State>(c)),
                              kSubTextR, kSubTextG, kSubTextB, kLabelScale);
        }
    }

    /* ── 5. 写回离屏表面并呈现（PNG 取自离屏表面，与 drawbench 同套路） ── */
    std::memcpy(surfacePixels, canvas.rgba.data(), canvas.rgba.size());
    (void)XgSurface_Present(surface, XG_SURFACE_PRESENT_DISCARD);

    std::vector<uint8_t> rgba(canvas.rgba.size());
    std::memcpy(rgba.data(), surfacePixels, rgba.size());
    UnpremultiplyInPlace(rgba.data(), static_cast<size_t>(canvasW) * static_cast<size_t>(canvasH));

    std::vector<uint8_t> png;
    if (!xgsupport::PngEncode(canvasW, canvasH, rgba.data(), png)) {
        std::printf("  [FAIL] PngEncode\n");
        (void)XgSurface_Destroy(surface);
        (void)XgPlatform_Shutdown();
        return 2;
    }
    if (!EnsureParentDir(opt.outPath)) {
        std::printf("  [FAIL] 无法创建输出目录: %s\n", opt.outPath.c_str());
        (void)XgSurface_Destroy(surface);
        (void)XgPlatform_Shutdown();
        return 2;
    }
    const xgsupport::IoStatus ws = xgsupport::FileWriteAll(opt.outPath, png.data(), png.size());
    if (ws != xgsupport::IoStatus::Ok) {
        std::printf("  [FAIL] 写文件 %s -> %s\n", opt.outPath.c_str(),
                    xgsupport::IoStatusText(ws));
        (void)XgSurface_Destroy(surface);
        (void)XgPlatform_Shutdown();
        return 2;
    }
    std::printf("  [ok]   已写出 %s（%zu 字节）\n", opt.outPath.c_str(), png.size());

    /* ── 6. 清单（机器可读：格子索引 / 控件 / 状态 / 实测像素 / 归因） ───── */
    {
        std::string text;
        text += "# XGUI 控件画廊清单（gallery manifest）\n";
        text += "# 列 = 交互状态（DEFAULT/HOVER/PRESS/FOCUS/SELECTED/DISABLED/EXPANDED）\n";
        text += "# 字段: 索引 控件 状态 内容像素数 命令数 字形命令数 状态位 归因 装配/状态/绘制 | 豁免理由\n";
        for (int32_t r = 0; r < rows; ++r) {
            const gallery::ControlSpec& spec = catalog[r];
            for (int32_t c = 0; c < cols; ++c) {
                const int32_t index = r * cols + c;
                const gallery::CellResult& res = results[static_cast<size_t>(index)];
                char line[512];  /* 豁免理由是中文长句 ⇒ 行缓冲留足（snprintf 仍会截断保护） */
                std::snprintf(line, sizeof(line),
                              "%04d %-10s %-9s %8lld %6lld %6lld 0x%08X %-16s %s/%s/%s | %s\n",
                              static_cast<int>(index), spec.name,
                              gallery::StateName(static_cast<gallery::State>(c)),
                              static_cast<long long>(res.contentPixels),
                              static_cast<long long>(res.commandCount),
                              static_cast<long long>(res.glyphCommands),
                              static_cast<unsigned>(res.stateBits),
                              gallery::GapName(res.gap),
                              XgStatus_Text(res.buildStatus), XgStatus_Text(res.stateStatus),
                              XgStatus_Text(res.paintStatus),
                              (res.blankReason != nullptr) ? res.blankReason : "");
                text += line;
            }
        }
        (void)EnsureParentDir(opt.manifestPath);
        const xgsupport::IoStatus ms =
            xgsupport::FileWriteText(opt.manifestPath, text.c_str());
        if (ms != xgsupport::IoStatus::Ok) {
            std::printf("  [FAIL] 写清单 %s -> %s\n", opt.manifestPath.c_str(),
                        xgsupport::IoStatusText(ms));
        } else {
            std::printf("  [ok]   已写出 %s\n", opt.manifestPath.c_str());
        }
    }

    /* ── 7. 逐格报告 ───────────────────────────────────────────────────── */
    std::printf("\n[逐格实测] 索引 控件 · 状态 => 内容像素 / 命令数 / 状态位 / 归因\n");
    for (int32_t r = 0; r < rows; ++r) {
        const gallery::ControlSpec& spec = catalog[r];
        for (int32_t c = 0; c < cols; ++c) {
            const int32_t index = r * cols + c;
            const gallery::CellResult& res = results[static_cast<size_t>(index)];
            std::printf("  %04d %-10s · %-8s => px=%-6lld cmd=%-4lld bits=0x%08X %s%s\n",
                        static_cast<int>(index), spec.name,
                        gallery::StateName(static_cast<gallery::State>(c)),
                        static_cast<long long>(res.contentPixels),
                        static_cast<long long>(res.commandCount),
                        static_cast<unsigned>(res.stateBits),
                        gallery::GapName(res.gap),
                        CellFailed(res) ? "  <== 判红" : "");
        }
    }

    /* ── 8. 汇总与判据 ─────────────────────────────────────────────────── */
    const int32_t strictFail = opt.strictGaps ? noPainterCells : 0;
    std::printf("\n[汇总] 格子 %d（控件 %d × 状态 %d）\n", static_cast<int>(cellCount),
                static_cast<int>(rows), static_cast<int>(cols));
    std::printf("  有默认绘制器的控件: %d / %d\n", static_cast<int>(paintableKinds),
                static_cast<int>(rows));
    std::printf("  有内容像素的格子:   %d\n", static_cast<int>(nonEmpty));
    std::printf("  空白格子:            %d（结构性缺口 %d = 无默认绘制器；显式豁免 %d = 有意为空）\n",
                static_cast<int>(blankCells), static_cast<int>(noPainterCells),
                static_cast<int>(intentionalBlankCells));
    std::printf("  字形命令总数:        %lld（L3 文本层未落地 ⇒ 引擎画不出任何字）\n",
                static_cast<long long>(glyphTotal));
    std::printf("  链路报错格子:        %d\n", static_cast<int>(apiErrors));

    std::printf("\n[判据]\n");
    std::printf("  A 有默认绘制器且未声明有意为空的格子必须非空: %s\n",
                (failedCells - apiErrors) > 0 ? "判红" : "通过");
    std::printf("  B 装配/状态/绘制状态码必须为 XG_OK  : %s\n", apiErrors > 0 ? "判红" : "通过");
    std::printf("  C 结构性缺口单列计数（--strict-gaps 可判红）: %d 格%s\n",
                static_cast<int>(noPainterCells), opt.strictGaps ? "（本次判红）" : "");

    /* 豁免表：显式声明的"有意为空"，逐控件列出理由（豁免必须可见）。 */
    std::printf("\n[豁免表]（显式声明的\"有意为空\"；每条都必须给出理由）\n");
    int32_t exemptKinds = 0;
    for (int32_t r = 0; r < rows; ++r) {
        const gallery::ControlSpec& spec = catalog[r];
        if (spec.blankReason == nullptr) {
            continue;
        }
        ++exemptKinds;
        std::printf("  %-10s : %s\n", spec.name, spec.blankReason);
    }
    if (exemptKinds == 0) {
        std::printf("  （无）\n");
    }
    if (staleExemptions > 0) {
        std::printf("  [告警] %d 格声明了豁免却画出了内容 ⇒ 豁免已过期，请复核豁免表\n",
                    static_cast<int>(staleExemptions));
    }

    std::printf("\n[空白清单]（如实列出，不当正常）\n");
    int32_t listed = 0;
    for (int32_t r = 0; r < rows; ++r) {
        const gallery::ControlSpec& spec = catalog[r];
        for (int32_t c = 0; c < cols; ++c) {
            const int32_t index = r * cols + c;
            const gallery::CellResult& res = results[static_cast<size_t>(index)];
            if (res.contentPixels > 0) {
                continue;
            }
            std::string note;
            if (res.gap == gallery::Gap::IntentionalBlank && res.blankReason != nullptr) {
                note = std::string("  [") + res.blankReason + "]";
            }
            if (listed < 24) {
                std::printf("  %04d %-10s · %-8s => %s%s\n", static_cast<int>(index), spec.name,
                            gallery::StateName(static_cast<gallery::State>(c)),
                            gallery::GapName(res.gap), note.c_str());
            } else if (listed == 24) {
                std::printf("  ...（其余 %d 格见清单文件）\n", blankCells - listed);
            }
            ++listed;
        }
    }

    /* ── 9. 收尾与退出码 ───────────────────────────────────────────────── */
    (void)XgWidget_Shutdown();
    gallery::UninstallHostStyles();  /* 样式引擎已关 ⇒ 此时才可拆本台的样式表 */
    (void)XgSurface_Destroy(surface);
    (void)XgPlatform_Shutdown();

    const int32_t failed = failedCells + strictFail;
    std::printf("\n判红格子: %d（严格模式另计结构性缺口 %d 格）\n",
                static_cast<int>(failedCells), static_cast<int>(strictFail));
    std::printf("结论: %s\n", failed == 0 ? "通过（全部应有内容的格子非空）" : "失败");
    return failed == 0 ? 0 : 1;
}
