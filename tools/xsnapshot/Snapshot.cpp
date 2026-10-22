/*==============================================================================
 *  XGUI — 像素快照台（xsnapshot）/ 渲染桥与快照模型
 *------------------------------------------------------------------------------
 *  文件:   Snapshot.cpp
 *  模块:   tools（引擎配套工具） / xsnapshot（示例层像素黄金快照台） / snapshot
 *  职责:   控件树 → 离屏像素 → 文本快照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **白盒例外**：本台 include 了 `Layout/Internal/LayoutStore.h` 与
 *      `Widget/Internal/WidgetCore.h`——理由与 gallery 相同（"从内部观察引擎
 *      正是验收器的存在意义"；公共头与库目标永远不可见）。depscan 只扫
 *      `include/` 与 `src/`，因此本台的内部头引用**不违反 G4**。
 *
 *      **几何口径**：布局层的矩形是**绝对**的（`placeFlex` 用父矩形原点作
 *      主轴起点 ⇒ 逐层累加后是窗口坐标）；控件层的 bounds 才是"局部盒"。
 *      本台把两者分工用足：布局层给**位置**，控件层给**尺寸与绘制裁剪**。
 *
 *      **确定性**：渲染链路上没有时间、地址、随机数、哈希表迭代序（节点表
 *      按绘制顺序遍历，字典序无关）⇒ 同一输入连跑三次逐字节一致。
 *------------------------------------------------------------------------------
 *  依赖:   Snapshot.h、Sha256.h、XGUI 公共面 + 白盒内部头
 *  导出:   xsnap::RenderTree、xsnap::Serialize、xsnap::KindName
 *  不变量: 同一输入 ⇒ 同一快照文本
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *============================================================================*/
#include "Snapshot.h"

#include "Layout/Internal/LayoutStore.h"
#include "Sha256.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/CPURaster.h"
#include "XGUI/Render/PaintSink.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace xsnap {
namespace {

/// 画布（预乘 alpha 的 RGBA8；初值全透明 ⇒ 未被画到的区域 alpha=0）。
struct Canvas {
    int32_t width = 0;
    int32_t height = 0;
    std::vector<uint8_t> pixels;

    void Init(int32_t w, int32_t h) {
        width = w;
        height = h;
        pixels.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);
    }

    uint8_t* At(int32_t x, int32_t y) {
        const size_t index =
            (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
        return &pixels[index];
    }
};

/// 控件树的一个节点（扁平数组；下标即绘制顺序）。
struct Node {
    XgWidget widget = XG_HANDLE_NULL;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    int32_t parent = -1;
    XgRectF rect = {{0.0f, 0.0f}, {0.0f, 0.0f}};  ///< 布局层的绝对矩形
    bool hasRect = false;                          ///< 布局层是否给它排过版
    XgRectF original = {{0.0f, 0.0f}, {0.0f, 0.0f}};  ///< 控件层原 bounds（渲染前）
    std::vector<int32_t> children;
};

/// 取控件的子控件（两段式查询；公开 API）。
std::vector<XgWidget> AskChildren(XgWidget parent) {
    int32_t needed = 0;
    if (XgWidget_AskChildren(parent, nullptr, 0, &needed) != XG_OK || needed <= 0) {
        return {};
    }
    std::vector<XgWidget> kids(static_cast<size_t>(needed), XG_HANDLE_NULL);
    int32_t written = 0;
    if (XgWidget_AskChildren(parent, kids.data(), needed, &written) != XG_OK) {
        return {};
    }
    kids.resize(static_cast<size_t>(written < 0 ? 0 : written));
    return kids;
}

/// 从**布局层**回读控件的绝对矩形（白盒：布局层的句柄表是内部私有的）。
///
/// ⚠ **口径**：`hasArranged` 只给**子项**置位（`arrangeSubtree` 逐子项写
///   `hasArranged = true`），而**容器自身**的矩形是 `XgLayout_Arrange` 直接写
///   `bounds` 的（**不置该标志**）⇒ 根控件若只看该标志会被误判成"没排过版"。
///   ⇒ 判据 = "排过版" **或** "矩形非退化"。
bool AskLayoutRect(XgWidget widget, XgRectF* out) {
    auto& registry = xgui::layout::layoutRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto it = registry.widgets.find(widget);
    if (it == registry.widgets.end()) {
        return false;
    }
    const xgui::layout::WidgetNode& node = it->second;
    const bool degenerate =
        !(node.bounds.size.width > 0.0f && node.bounds.size.height > 0.0f);
    if (!node.hasArranged && degenerate) {
        return false;
    }
    *out = node.bounds;
    return true;
}

/// 把控件的**局部盒**写进控件层（白盒：控件层的 bounds 是内部私有的）。
void SetWidgetBox(XgWidget widget, float x, float y, float width, float height) {
    const XgRectF rect = XgRectF_Make(x, y, width, height);
    (void)XgWidgetCore_Arrange(widget, &rect);
}

/// 收集控件树（**显式栈**；顺序 = 父先子后 = 引擎的绘制顺序）。
void CollectTree(XgWidget root, std::vector<Node>& nodes) {
    struct Frame {
        XgWidget widget;
        int32_t parent;
    };
    std::vector<Frame> stack;
    stack.push_back(Frame{root, -1});
    while (!stack.empty()) {
        const Frame frame = stack.back();
        stack.pop_back();
        Node node;
        node.widget = frame.widget;
        node.parent = frame.parent;
        (void)XgWidget_AskKind(frame.widget, &node.kind);
        node.hasRect = AskLayoutRect(frame.widget, &node.rect);
        (void)XgWidget_AskBounds(frame.widget, &node.original);
        const int32_t index = static_cast<int32_t>(nodes.size());
        nodes.push_back(node);
        if (frame.parent >= 0) {
            nodes[static_cast<size_t>(frame.parent)].children.push_back(index);
        }
        /* 逆序压栈 ⇒ 出栈顺序 = 子链顺序（与引擎的绘制顺序一致）。 */
        const std::vector<XgWidget> kids = AskChildren(frame.widget);
        for (int32_t i = static_cast<int32_t>(kids.size()) - 1; i >= 0; --i) {
            stack.push_back(Frame{kids[static_cast<size_t>(i)], index});
        }
    }
}

/// 把某个节点的**整棵子树**的 bounds 置成给定的盒。
void SetSubtreeBox(const std::vector<Node>& nodes, int32_t index, float x, float y,
                   float width, float height) {
    SetWidgetBox(nodes[static_cast<size_t>(index)].widget, x, y, width, height);
    for (const int32_t child : nodes[static_cast<size_t>(index)].children) {
        SetSubtreeBox(nodes, child, x, y, width, height);
    }
}

/// 把某个节点的**后代**（不含自己）的 bounds 置成空盒 ⇒ 它们不画。
void SetDescendantsEmpty(const std::vector<Node>& nodes, int32_t index) {
    for (const int32_t child : nodes[static_cast<size_t>(index)].children) {
        SetSubtreeBox(nodes, child, 0.0f, 0.0f, 0.0f, 0.0f);
    }
}

/// 把某个节点的**整棵子树**的 bounds 恢复成各自的原值。
void RestoreSubtree(const std::vector<Node>& nodes, int32_t index) {
    const Node& node = nodes[static_cast<size_t>(index)];
    SetWidgetBox(node.widget, node.original.origin.x, node.original.origin.y,
                 node.original.size.width, node.original.size.height);
    for (const int32_t child : node.children) {
        RestoreSubtree(nodes, child);
    }
}

/// 渲染一个控件"自己那一块"（后代已被置成空盒 ⇒ 不画）。
///
/// @param[in]  widget 控件。
/// @param[in]  width  格子宽（设备像素）。
/// @param[in]  height 格子高（设备像素）。
/// @param[out] pixels 格子像素（预乘 alpha 的 RGBA8；入参须已清零）。
/// @param[out] commandCount 录制到的绘制命令数。
XgStatus RenderCell(XgWidget widget, int32_t width, int32_t height,
                     std::vector<uint8_t>* pixels, uint32_t* commandCount) {
    XgArena* arena = nullptr;
    XgStatus st = XgArena_Create(0, &arena);
    if (st != XG_OK) {
        return st;
    }
    XgPaintSink* sink = nullptr;
    st = XgPaintSink_Create(arena, &sink);
    if (st != XG_OK) {
        (void)XgArena_Destroy(arena);
        return st;
    }
    const XgRectI viewport = XgRectI_Make(0, 0, width, height);
    st = XgWidget_PaintTree(widget, sink, &viewport);
    if (st != XG_OK) {
        (void)XgArena_Destroy(arena);
        return st;
    }
    XgPaintCmdStream stream{};
    st = XgPaintSink_Freeze(sink, &stream);
    if (st != XG_OK) {
        (void)XgArena_Destroy(arena);
        return st;
    }
    *commandCount = stream.count;
    XgPixmap target{};
    target.pixels = pixels->data();
    target.width = width;
    target.height = height;
    target.stride = width * 4;
    target.format = XG_TEXFMT_RGBA8;
    XgRasterStats stats{};
    st = XgCpuRaster_Rasterize(&stream, &target, &stats);
    (void)XgArena_Destroy(arena);
    return st;
}

/// 把一格合成到画布（**预乘 source-over**；裁剪 = 祖先交集）。
void Composite(Canvas* canvas, const std::vector<uint8_t>& src, int32_t srcWidth, int32_t srcHeight,
               int32_t dx, int32_t dy, const XgRectI& clip) {
    for (int32_t sy = 0; sy < srcHeight; ++sy) {
        const int32_t cy = dy + sy;
        if (cy < 0 || cy >= canvas->height) {
            continue;
        }
        for (int32_t sx = 0; sx < srcWidth; ++sx) {
            const int32_t cx = dx + sx;
            if (cx < 0 || cx >= canvas->width) {
                continue;
            }
            if (cx < clip.origin.x || cy < clip.origin.y ||
                cx >= clip.origin.x + clip.size.width ||
                cy >= clip.origin.y + clip.size.height) {
                continue;
            }
            const size_t si =
                (static_cast<size_t>(sy) * static_cast<size_t>(srcWidth) + static_cast<size_t>(sx)) * 4u;
            uint8_t* dst = canvas->At(cx, cy);
            const uint32_t sa = src[si + 3];
            if (sa == 0u) {
                continue;
            }
            if (sa == 255u) {
                memcpy(dst, &src[si], 4u);
                continue;
            }
            const uint32_t inv = 255u - sa;
            for (uint32_t c = 0u; c < 3u; ++c) {
                const uint32_t s = src[si + c];
                const uint32_t d = dst[c];
                dst[c] = static_cast<uint8_t>(s + ((d * inv + 127u) / 255u));
            }
            const uint32_t da = dst[3];
            dst[3] = static_cast<uint8_t>(sa + ((da * inv + 127u) / 255u));
        }
    }
}

/// 数非透明像素（alpha > 0）。
int64_t CountContent(const std::vector<uint8_t>& pixels) {
    int64_t count = 0;
    for (size_t i = 3u; i < pixels.size(); i += 4u) {
        if (pixels[i] != 0u) {
            ++count;
        }
    }
    return count;
}

/// 节点的祖先裁剪交集（根 = 画布矩形）。
XgRectI AncestorClip(const std::vector<Node>& nodes, int32_t index, int32_t canvasWidth,
                      int32_t canvasHeight) {
    int32_t x0 = 0;
    int32_t y0 = 0;
    int32_t x1 = canvasWidth;
    int32_t y1 = canvasHeight;
    int32_t cursor = index;
    while (cursor >= 0) {
        const Node& node = nodes[static_cast<size_t>(cursor)];
        if (node.hasRect) {
            const int32_t nx0 = static_cast<int32_t>(std::lround(node.rect.origin.x));
            const int32_t ny0 = static_cast<int32_t>(std::lround(node.rect.origin.y));
            const int32_t nx1 = nx0 + static_cast<int32_t>(std::lround(node.rect.size.width));
            const int32_t ny1 = ny0 + static_cast<int32_t>(std::lround(node.rect.size.height));
            if (nx0 > x0) {
                x0 = nx0;
            }
            if (ny0 > y0) {
                y0 = ny0;
            }
            if (nx1 < x1) {
                x1 = nx1;
            }
            if (ny1 < y1) {
                y1 = ny1;
            }
        }
        cursor = node.parent;
    }
    if (x1 < x0) {
        x1 = x0;
    }
    if (y1 < y0) {
        y1 = y0;
    }
    return XgRectI_Make(x0, y0, x1 - x0, y1 - y0);
}

/// 节点的路径（根到自身的 kind 链；便于人工定位"谁没几何"）。
std::string NodePath(const std::vector<Node>& nodes, int32_t index) {
    std::string path;
    int32_t cursor = index;
    while (cursor >= 0) {
        const Node& node = nodes[static_cast<size_t>(cursor)];
        if (!path.empty()) {
            path.insert(0, ">");
        }
        path.insert(0, KindName(node.kind));
        cursor = node.parent;
    }
    return path;
}

}  // namespace

const char* KindName(XgWidgetKind kind) {
    switch (kind) {
        case XG_WIDGET_KIND_NONE: return "none";
        case XG_WIDGET_KIND_PANEL: return "panel";
        case XG_WIDGET_KIND_LABEL: return "label";
        case XG_WIDGET_KIND_BUTTON: return "button";
        case XG_WIDGET_KIND_TOGGLE: return "toggle";
        case XG_WIDGET_KIND_EDIT: return "edit";
        case XG_WIDGET_KIND_TEXT: return "text";
        case XG_WIDGET_KIND_IMAGE: return "image";
        case XG_WIDGET_KIND_SCROLL: return "scroll";
        case XG_WIDGET_KIND_SLIDER: return "slider";
        case XG_WIDGET_KIND_PROGRESS: return "progress";
        case XG_WIDGET_KIND_SEPARATOR: return "separator";
        case XG_WIDGET_KIND_STACK: return "stack";
        case XG_WIDGET_KIND_TABS: return "tabs";
        case XG_WIDGET_KIND_SPLITTER: return "splitter";
        case XG_WIDGET_KIND_COMBO: return "combo";
        case XG_WIDGET_KIND_LIST: return "list";
        case XG_WIDGET_KIND_TREE: return "tree";
        case XG_WIDGET_KIND_TABLE: return "table";
        case XG_WIDGET_KIND_VIEW: return "view";
        case XG_WIDGET_KIND_MENU: return "menu";
        case XG_WIDGET_KIND_TOOLBAR: return "toolbar";
        case XG_WIDGET_KIND_STATUSBAR: return "statusbar";
        case XG_WIDGET_KIND_TOOLTIP: return "tooltip";
        case XG_WIDGET_KIND_POPUP: return "popup";
        default: return "unknown";
    }
}

XgStatus RenderTree(XgWidget root, const std::string& app, Snapshot* out, int32_t faultX,
                     int32_t faultY, int32_t faultWidget) {
    if (root == XG_HANDLE_NULL || out == nullptr) {
        return XG_BAD_PARAM;
    }
    std::vector<Node> nodes;
    CollectTree(root, nodes);
    if (nodes.empty()) {
        return XG_BAD_PARAM;
    }
    const Node& rootNode = nodes[0];
    if (!rootNode.hasRect) {
        return XG_NOT_FOUND;  /* 根没有几何 ⇒ 无从拍起（如实报，不拍空图） */
    }
    const int32_t width = static_cast<int32_t>(std::lround(rootNode.rect.size.width));
    const int32_t height = static_cast<int32_t>(std::lround(rootNode.rect.size.height));
    if (width <= 0 || height <= 0) {
        return XG_RANGE;
    }

    Snapshot snapshot;
    snapshot.app = app;
    snapshot.width = width;
    snapshot.height = height;

    Canvas canvas;
    canvas.Init(width, height);

    for (size_t i = 0; i < nodes.size(); ++i) {
        const Node& node = nodes[i];
        if (!node.hasRect) {
            snapshot.skipped.push_back(NodePath(nodes, static_cast<int32_t>(i)) +
                                       " : 无几何（布局层未给它排版）");
            continue;
        }
        const int32_t cellWidth = static_cast<int32_t>(std::lround(node.rect.size.width));
        const int32_t cellHeight = static_cast<int32_t>(std::lround(node.rect.size.height));
        if (cellWidth <= 0 || cellHeight <= 0) {
            snapshot.skipped.push_back(NodePath(nodes, static_cast<int32_t>(i)) +
                                       " : 矩形退化（宽或高 <= 0）");
            continue;
        }

        /* ① 自己 = 局部盒（0,0,w,h）；后代 = 空盒（⇒ 后代不画）。 */
        SetWidgetBox(node.widget, 0.0f, 0.0f, static_cast<float>(cellWidth),
                     static_cast<float>(cellHeight));
        SetDescendantsEmpty(nodes, static_cast<int32_t>(i));

        /* ② 渲染这一格。 */
        std::vector<uint8_t> cell(static_cast<size_t>(cellWidth) *
                                      static_cast<size_t>(cellHeight) * 4u,
                                  0u);
        uint32_t commandCount = 0u;
        const XgStatus st =
            RenderCell(node.widget, cellWidth, cellHeight, &cell, &commandCount);
        if (st != XG_OK) {
            /* 失败必须**变成结论**：记进 skipped 并继续（不静默产出半张图）。 */
            snapshot.skipped.push_back(NodePath(nodes, static_cast<int32_t>(i)) +
                                       " : 渲染失败（状态码 " +
                                       std::to_string(static_cast<int>(st)) + "）");
            RestoreSubtree(nodes, static_cast<int32_t>(i));
            continue;
        }

        /* ③ 合成到绝对位置（裁剪 = 祖先交集）。 */
        const XgRectI clip = AncestorClip(nodes, static_cast<int32_t>(i), width, height);
        Composite(&canvas, cell, cellWidth, cellHeight,
                  static_cast<int32_t>(std::lround(node.rect.origin.x)),
                  static_cast<int32_t>(std::lround(node.rect.origin.y)), clip);

        WidgetRecord record;
        record.index = static_cast<int32_t>(i);
        record.kind = node.kind;
        record.x = static_cast<int32_t>(std::lround(node.rect.origin.x));
        record.y = static_cast<int32_t>(std::lround(node.rect.origin.y));
        record.width = cellWidth;
        record.height = cellHeight;
        if (faultWidget == static_cast<int32_t>(i) && faultX >= 0 && faultY >= 0 &&
            faultX < cellWidth && faultY < cellHeight) {
            /* ⚠ **负例验证钩子（控件级）**：人为改动**该控件自己那一块**上的一个
             *   像素 ⇒ 该控件的哈希必变 ⇒ 门禁能把差异**定位到具体控件**。 */
            const size_t index =
                (static_cast<size_t>(faultY) * static_cast<size_t>(cellWidth) +
                 static_cast<size_t>(faultX)) * 4u;
            cell[index] = static_cast<uint8_t>(cell[index] + 1u);
        }
        record.contentPixels = CountContent(cell);
        record.commandCount = commandCount;
        Sha256 hash;
        hash.Update(cell.data(), cell.size());
        record.hash = hash.Hex();
        snapshot.widgets.push_back(record);

        /* ④ 恢复控件层的原始 bounds（渲染是只读操作 ⇒ 不留痕迹）。 */
        RestoreSubtree(nodes, static_cast<int32_t>(i));
    }

    /* 画布统计。 */
    if (faultX >= 0 && faultY >= 0 && faultX < width && faultY < height) {
        /* ⚠ **负例验证钩子**：人为改动画布上的一个像素（红通道 +1）⇒ 画布哈希
         *   必然变化 ⇒ 门禁必然判红。**默认不生效**（faultX < 0）。 */
        uint8_t* pixel = canvas.At(faultX, faultY);
        pixel[0] = static_cast<uint8_t>(pixel[0] + 1u);
    }
    snapshot.contentPixels = CountContent(canvas.pixels);
    Sha256 canvasHash;
    canvasHash.Update(canvas.pixels.data(), canvas.pixels.size());
    snapshot.hash = canvasHash.Hex();
    snapshot.blockCols = (width + kBlockSize - 1) / kBlockSize;
    snapshot.blockRows = (height + kBlockSize - 1) / kBlockSize;
    snapshot.blockCounts.assign(static_cast<size_t>(snapshot.blockCols) *
                                    static_cast<size_t>(snapshot.blockRows),
                                0);
    for (int32_t y = 0; y < height; ++y) {
        for (int32_t x = 0; x < width; ++x) {
            const uint8_t* pixel = canvas.At(x, y);
            if (pixel[3] == 0u) {
                continue;
            }
            const int32_t col = x / kBlockSize;
            const int32_t row = y / kBlockSize;
            const size_t index =
                static_cast<size_t>(row) * static_cast<size_t>(snapshot.blockCols) +
                static_cast<size_t>(col);
            if (index < snapshot.blockCounts.size()) {
                ++snapshot.blockCounts[index];
            }
        }
    }

    *out = snapshot;
    return XG_OK;
}

std::string Serialize(const Snapshot& snapshot) {
    std::string out;
    out.reserve(4096u);
    char line[512];
    std::snprintf(line, sizeof(line), "[app]\nname = %s\ncanvas = %dx%d\n",
                  snapshot.app.c_str(), snapshot.width, snapshot.height);
    out += line;
    std::snprintf(line, sizeof(line), "widgets = %d\nskipped = %d\n",
                  static_cast<int>(snapshot.widgets.size()),
                  static_cast<int>(snapshot.skipped.size()));
    out += line;
    std::snprintf(line, sizeof(line), "content_pixels = %lld\n",
                  static_cast<long long>(snapshot.contentPixels));
    out += line;
    out += "[canvas]\n";
    std::snprintf(line, sizeof(line), "hash = %s\n", snapshot.hash.c_str());
    out += line;
    std::snprintf(line, sizeof(line), "blocks = %dx%d\n", snapshot.blockCols, snapshot.blockRows);
    out += line;
    out += "block_counts =";
    for (size_t i = 0; i < snapshot.blockCounts.size(); ++i) {
        std::snprintf(line, sizeof(line), " %d", snapshot.blockCounts[i]);
        out += line;
    }
    out += "\n";
    for (const WidgetRecord& record : snapshot.widgets) {
        out += "[widget]\n";
        std::snprintf(line, sizeof(line), "index = %d\nkind = %s\nrect = %d,%d,%d,%d\n",
                      record.index, KindName(record.kind), record.x, record.y, record.width,
                      record.height);
        out += line;
        std::snprintf(line, sizeof(line), "content_pixels = %lld\ncommands = %u\n",
                      static_cast<long long>(record.contentPixels), record.commandCount);
        out += line;
        std::snprintf(line, sizeof(line), "hash = %s\n", record.hash.c_str());
        out += line;
    }
    for (const std::string& reason : snapshot.skipped) {
        out += "[skipped]\n";
        out += "reason = " + reason + "\n";
    }
    return out;
}

}  // namespace xsnap
