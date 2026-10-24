/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Image.cpp
 *  模块:   widget（L7 控件与样式） / image（图像控件：图像源、缩放模式与替代文本）
 *  职责:   图像控件的图像源/缩放模式/替代文本值模型、默认绘制与无障碍语义
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **图像源是"借用的句柄"**（rev4 订正）：冻结头收 `XgImage` 句柄 ⇒ 控件
 *      **不取得所有权、不复制像素**，只存一个句柄值；宿主须在控件可见期间保活
 *      该图像句柄。传 `XG_HANDLE_NULL` 表示无图像。
 *      **为什么是句柄而不是像素指针**（负责人 rev4 订正的来龙去脉）：绘制管线的
 *      资源引用是**句柄 + 版本**（`XgPaintRef`：handle + version + kind，重放时
 *      逐个校验世代与版本）⇒ 控件若只持有 `const XgImageData*`，**发不出可被
 *      渲染层解析的 DRAW_IMAGE 命令**，像素永远落不了地。缺的是**生产者**，不是
 *      接口该降级——故本控件改为持有句柄，句柄的生产者由 L2 负责。
 *
 *      **四种缩放模式落在"目标矩形"上**：等比适配（FIT）留边、等比铺满（FILL）
 *      裁边，二者都保持宽高比但裁剪策略相反；拉伸（STRETCH）放弃宽高比会失真；
 *      原始（NONE）不缩放、超出部分由裁剪矩形切掉。⇒ 模式差异是**可机械验证
 *      的几何差异**，不是"一个缩放因子"。
 *
 *      **默认绘制只画一条图像命令**：控件层不排版文字，图像绘制亦然——几何由
 *      模式算出，像素由渲染层落地。
 *      **替代文本与 a11y 名称是同一份事实**：显式 `XgA11y_SetName()` 优先。
 *      本实现用"当前名称是否仍等于本控件上次发布的替代文本"来判定名称槽归属，
 *      宿主显式命名后**不再覆盖**（否则显式名称会被替代文本吃掉）。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/handle、core/mem、draw/image、draw/rect、
 *          render/paintcmd、render/paintsink、widget/a11y、widget/image、
 *          widget/widget、widget/internal/controls/basic/imageimpl
 *  导出:   XgImageWidget_SetImage、XgImageWidget_AskImage、
 *          XgImageWidget_SetScaleMode、XgImageWidget_AskScaleMode、
 *          XgImageWidget_SetAltText、XgImageWidget_AskAltText、
 *          XgIImage_DefaultPaint、XgIImage_ResetRegistry、XgIImage_HitTest
 *  不变量: 图像源至多一个且恒为借用（句柄值，宿主保活）；替代文本恒为 NUL
 *          结尾的 UTF-8；缩放模式恒为 NONE/FIT/FILL/STRETCH 之一；控件**不接收
 *          指针事件**
 *  线程:   thread-affine（控件绑定创建线程，跨线程访问返回 XG_WRONG_THREAD）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：图像控件真实实现）
 *      2026-10-21  rev2  图像源改回 `XgImage` 句柄（配合负责人 rev4 订正）：
 *                    状态字段由像素指针改为句柄值；默认绘制把句柄与版本填进
 *                    `XgPaintCmdDrawImage.ref`（此前留空 ⇒ 渲染层无法解析，
 *                    像素永远落不了地）
 *      2026-10-23  rev3  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *      2026-10-24  rev5  失败契约（W-W3）：失败路径不写出参（§3.2）。
 *============================================================================*/
#include "Widget/Internal/Controls/Basic/ImageImpl.h"

#include <string.h>

#include <cmath>
#include <mutex>
#include <unordered_map>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Draw/Rect.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Image.h"
#include "XGUI/Widget/Widget.h"

namespace {

/* ── 私有常量 ─────────────────────────────────────────────────────────── */

/// 注册表条目数超过此值时清理一次已销毁控件的残留状态。
constexpr size_t kPurgeThreshold = 64u;

/// 默认缩放模式（枚举零值 = 原始尺寸；不缩放、不失真）。
constexpr XgImageScaleMode kDefaultScaleMode = XG_IMAGE_SCALE_NONE;

/* ── 控件状态 ─────────────────────────────────────────────────────────── */

/// 图像控件状态（每个控件一份；由其亲和线程独占访问）。
struct ImageState {
    XgWidget          widget = XG_HANDLE_NULL;              ///< 控件句柄
    XgImage           image = XG_HANDLE_NULL;               ///< 图像句柄（**借用**；不取得所有权）
    XgImageScaleMode  mode = kDefaultScaleMode;             ///< 缩放模式
    char*             alt = nullptr;                        ///< 替代文本副本（XgMem_Alloc；NUL 结尾）
    int32_t           altLen = 0;                           ///< 替代文本字节数（不含结尾 NUL）
};

/// 图像控件状态注册表（进程级；互斥量保护表结构，状态本身由亲和线程独占）。
///
/// **状态按值存放**（不是指针）：`std::unordered_map` 的元素引用在插入/删除
/// 其它元素时**保持有效**，故取出的状态指针在整个调用期间有效。
struct ImageRegistry {
    ~ImageRegistry();  ///< 进程退出时的兜底清扫（文本副本必须显式释放）
    std::mutex mutex;                                   ///< 保护 states
    std::unordered_map<XgHandle, ImageState> states;     ///< 控件句柄 → 状态
};

ImageRegistry& registry() {
    static ImageRegistry reg;
    return reg;
}

/* ── 文本与状态辅助 ───────────────────────────────────────────────────── */

/// 复制一段文本（控件持有副本；调用方可复用其缓冲区）。
XgStatus copyText(const char* src, char** out) {
    if (src == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    const size_t bytes = strlen(src);
    void* raw = nullptr;
    XgStatus st = XgMem_Alloc(bytes + 1u, &raw);
    if (st != XG_OK) {
        return st;
    }
    char* buffer = static_cast<char*>(raw);
    memcpy(buffer, src, bytes + 1u);  /* 含结尾 NUL */
    *out = buffer;
    return XG_OK;
}

/// 释放状态里的文本副本（幂等）。
void releaseText(char** text) {
    if (text == nullptr || *text == nullptr) {
        return;
    }
    XgMem_Free(*text);
    *text = nullptr;
}

/// 校验控件句柄（存在 + 线程亲和 + 种类正确）。
XgStatus checkImage(XgWidget w, XgWidgetKind* kind) {
    if (w == XG_HANDLE_NULL) {
        return XG_BAD_PARAM;
    }
    XgStatus st = XgWidget_AskKind(w, kind);
    if (st == XG_WRONG_PARTITION) {
        return XG_BAD_PARAM;  /* 不是控件句柄（分区不符）⇒ 视作无效句柄 */
    }
    if (st != XG_OK) {
        return st;
    }
    if (*kind != XG_WIDGET_KIND_IMAGE) {
        return XG_BAD_PARAM;
    }
    return XG_OK;
}

/// 查状态（不创建）。
XgStatus lookupImage(XgWidget w, ImageState** out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkImage(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ImageRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    auto it = reg.states.find(w);
    if (it != reg.states.end()) {
        *out = &it->second;
    }
    return XG_OK;
}

/// 清理已销毁控件的残留状态（惰性清理）。
void purgeStaleLocked(ImageRegistry& reg) {
    if (reg.states.size() <= kPurgeThreshold) {
        return;
    }
    for (auto it = reg.states.begin(); it != reg.states.end(); ) {
        XgWidgetState state = XG_WIDGET_STATE_CREATED;
        if (XgWidget_AskState(it->first, &state) == XG_STALE_HANDLE) {
            releaseText(&it->second.alt);
            it = reg.states.erase(it);
        } else {
            ++it;
        }
    }
}

/// 注册控件的可访问影子（幂等；应用已显式指定角色时不覆盖）。
void ensureSemantics(XgWidget w) {
    XgStatus st = XgA11y_Register(w, XG_ROLE_IMAGE_DEFAULT);
    (void)st;  /* 角色被占用（XG_A11Y_ROLE_LOCKED）或平台映射缺失时不覆盖 */
}

/// 取（必要时创建）控件状态。
XgStatus acquireImage(XgWidget w, ImageState** out, bool* created) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    *out = nullptr;
    if (created != nullptr) {
        *created = false;
    }
    XgWidgetKind kind = XG_WIDGET_KIND_NONE;
    XgStatus st = checkImage(w, &kind);
    if (st != XG_OK) {
        return st;
    }
    ImageRegistry& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mutex);
        auto it = reg.states.find(w);
        if (it != reg.states.end()) {
            *out = &it->second;
            return XG_OK;
        }
        purgeStaleLocked(reg);
        ImageState& state = reg.states[w];
        state.widget = w;
        *out = &state;
        if (created != nullptr) {
            *created = true;
        }
    }
    return XG_OK;
}

/// 取状态并（新建时）注册可访问影子。
XgStatus acquireWithSemantics(XgWidget w, ImageState** out) {
    bool created = false;
    XgStatus st = acquireImage(w, out, &created);
    if (st == XG_OK && created) {
        ensureSemantics(w);
    }
    return st;
}

/* ── 绘制辅助 ─────────────────────────────────────────────────────────── */

/// 逻辑像素矩形 → 设备像素矩形（按缩放折算；边界取整）。
///
/// ⚠ **外扩取整**（floor 左上 / ceil 右下）：取整方向错了会让边缘像素被裁掉
///   （画不出 1px 边框）——与 `XgRectF_ToRectI()` 的取整方向一致。
XgRectI toDeviceRect(const XgRectF& local, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    const float x0 = std::floor(local.origin.x * s);
    const float y0 = std::floor(local.origin.y * s);
    const float x1 = std::ceil((local.origin.x + local.size.width) * s);
    const float y1 = std::ceil((local.origin.y + local.size.height) * s);
    return XgRectI_Make(static_cast<int32_t>(x0), static_cast<int32_t>(y0),
                        static_cast<int32_t>(x1 - x0), static_cast<int32_t>(y1 - y0));
}

/// 按缩放模式算目标矩形（控件局部坐标；左上角为原点）。
///
/// **四种模式的语义差别全在这一个函数里**：
/// · NONE    —— 原始尺寸（不缩放；超出部分由裁剪矩形切掉）；
/// · FIT     —— 等比适配（保持宽高比，完整放入，留边）；
/// · FILL    —— 等比铺满（保持宽高比，覆盖控件，裁边）；
/// · STRETCH —— 拉伸（放弃宽高比，会失真）。
XgRectF destRectFor(XgImageScaleMode mode, const XgSizeF& box,
                    uint32_t imageWidth, uint32_t imageHeight) {
    const float iw = static_cast<float>(imageWidth);
    const float ih = static_cast<float>(imageHeight);
    if (iw <= 0.0f || ih <= 0.0f) {
        return XgRectF_Make(0.0f, 0.0f, 0.0f, 0.0f);
    }
    if (mode == XG_IMAGE_SCALE_NONE) {
        return XgRectF_Make(0.0f, 0.0f, iw, ih);
    }
    if (mode == XG_IMAGE_SCALE_STRETCH) {
        return XgRectF_Make(0.0f, 0.0f, box.width, box.height);
    }
    const float sx = box.width / iw;
    const float sy = box.height / ih;
    /* FIT 取较小者（完整放入）；FILL 取较大者（覆盖并裁边）。 */
    const float scale = (mode == XG_IMAGE_SCALE_FIT)
                            ? ((sx < sy) ? sx : sy)
                            : ((sx > sy) ? sx : sy);
    const float w = iw * scale;
    const float h = ih * scale;
    return XgRectF_Make((box.width - w) * 0.5f, (box.height - h) * 0.5f, w, h);
}

}  // namespace

extern "C" {

/* ── 冻结的六个公开导出 ───────────────────────────────────────────────── */

XgStatus XgImageWidget_SetImage(XgImageWidget widget, XgImage image) {
    ImageState* state = nullptr;
    XgStatus st = acquireWithSemantics(widget, &state);
    if (st != XG_OK) {
        return st;
    }
    if (XgHandle_IsNull(image)) {
        /* 无图像：清空图像源（合法，不是错误）。 */
        state->image = XG_HANDLE_NULL;
        (void)XgWidget_QueueRepaint(widget);
        return XG_OK;
    }
    /* 借用：只存句柄值，不取得所有权、不复制像素。但**必须确认句柄是活的**——
     * 否则控件会拿着一枚解析不了的句柄去发绘制命令（渲染层解析失败，命令被
     * 跳过）。生产者的错误码原样上抛（悬空 ⇒ XG_STALE_HANDLE、跨线程 ⇒
     * XG_WRONG_THREAD），且**状态不变**（原来的图像源仍在）。 */
    const XgImageData* data = nullptr;
    st = XgImage_AskData(image, &data, nullptr);
    if (st != XG_OK) {
        return st;
    }
    state->image = image;
    (void)XgWidget_QueueRepaint(widget);
    return XG_OK;
}

XgStatus XgImageWidget_AskImage(XgImageWidget widget, XgImage* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ImageState* state = nullptr;
    XgStatus st = lookupImage(widget, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->image : XG_HANDLE_NULL;
    return XG_OK;
}

XgStatus XgImageWidget_SetScaleMode(XgImageWidget widget, XgImageScaleMode mode) {
    if (mode != XG_IMAGE_SCALE_NONE && mode != XG_IMAGE_SCALE_FIT &&
        mode != XG_IMAGE_SCALE_FILL && mode != XG_IMAGE_SCALE_STRETCH) {
        return XG_BAD_PARAM;
    }
    ImageState* state = nullptr;
    XgStatus st = acquireWithSemantics(widget, &state);
    if (st != XG_OK) {
        return st;
    }
    state->mode = mode;
    /* 缩放模式改变测量结果 ⇒ 触发该控件到根的路径上的子树级失效。 */
    (void)XgWidget_QueueRelayout(widget);
    return XG_OK;
}

XgStatus XgImageWidget_AskScaleMode(XgImageWidget widget, XgImageScaleMode* out) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ImageState* state = nullptr;
    XgStatus st = lookupImage(widget, &state);
    if (st != XG_OK) {
        return st;
    }
    *out = (state != nullptr) ? state->mode : kDefaultScaleMode;
    return XG_OK;
}

XgStatus XgImageWidget_SetAltText(XgImageWidget widget, const char* alt) {
    if (alt == nullptr) {
        return XG_BAD_PARAM;
    }
    ImageState* state = nullptr;
    XgStatus st = acquireWithSemantics(widget, &state);
    if (st != XG_OK) {
        return st;
    }
    /* **名称槽归属判定**：当前 a11y 名称若仍等于本控件上次发布的替代文本
     * （或为空），说明槽位归本控件 ⇒ 可覆盖；否则宿主已显式命名 ⇒ 不覆盖
     * （显式设置优先于替代文本）。 */
    bool ownsName = true;
    const char* current = nullptr;
    int32_t currentLen = 0;
    if (XgA11y_AskName(widget, &current, &currentLen) == XG_OK && current != nullptr &&
        current[0] != '\0') {
        const char* mine = (state->alt != nullptr) ? state->alt : "";
        if (strcmp(current, mine) != 0) {
            ownsName = false;
        }
    }
    char* copy = nullptr;
    st = copyText(alt, &copy);
    if (st != XG_OK) {
        return st;
    }
    releaseText(&state->alt);
    state->alt = copy;
    state->altLen = static_cast<int32_t>(strlen(copy));
    if (ownsName) {
        (void)XgA11y_SetName(widget, state->alt);
    }
    return XG_OK;
}

XgStatus XgImageWidget_AskAltText(XgImageWidget widget, const char** out, int32_t* len) {
    if (out == nullptr) {
        return XG_BAD_PARAM;
    }
    ImageState* state = nullptr;
    XgStatus st = lookupImage(widget, &state);
    if (st != XG_OK) {
        return st;
    }
    if (state == nullptr || state->alt == nullptr) {
        /* 无替代文本 ⇒ 空串哨兵（**成功路径**才写；失败不写出参） */
        *out = "";
        if (len != nullptr) {
            *len = 0;
        }
        return XG_OK;
    }
    *out = state->alt;
    if (len != nullptr) {
        *len = state->altLen;
    }
    return XG_OK;
}

/* ── 内部导出（XgI 前缀：不进公共 ABI 面，仅本层与白盒测试可见） ────────── */

XgStatus XgIImage_DefaultPaint(XgWidget w, XgPaintCtx* ctx, void* user) {
    (void)user;
    if (ctx == nullptr) {
        return XG_BAD_PARAM;
    }
    ImageState* state = nullptr;
    XgStatus st = lookupImage(w, &state);
    if (st != XG_OK) {
        return st;
    }
    /* 默认可访问角色：**首次交互**时登记（`acquireWithSemantics`），绘制时再兜底
     * 登记一次（幂等）——宿主若从未配置过本控件，绘制是它唯一被引擎看见的时刻。 */
    ensureSemantics(w);
    if (state == nullptr || XgHandle_IsNull(state->image)) {
        return XG_OK;  /* 无图像源：没有可提交的内容（不是错误，也不是空壳） */
    }
    if (ctx->cmdSink == nullptr) {
        return XG_OK;  /* 无命令接收器：无可提交的内容（不是错误） */
    }
    XgRectF bounds;
    if (XgWidget_AskBounds(w, &bounds) != XG_OK || bounds.size.width <= 0.0f ||
        bounds.size.height <= 0.0f) {
        return XG_OK;  /* 未完成布局：没有可画的矩形 */
    }

    /* 借用的图像句柄：解析出像素数据与**版本号**（版本号供渲染层校验"内容已变、
     * 需重建"）。句柄已失效（宿主销毁了它）⇒ 跳过绘制（不是错误）。 */
    const XgImageData* data = nullptr;
    uint32_t version = 0u;
    st = XgImage_AskData(state->image, &data, &version);
    if (st != XG_OK || data == nullptr) {
        return XG_OK;
    }
    /* 图像的**元信息**决定目标矩形的计算基准（原始像素尺寸）。 */
    XgImageInfo info;
    st = XgImage_AskInfo(data, &info);
    if (st != XG_OK) {
        return XG_OK;  /* 图像不可用：跳过绘制（不是错误） */
    }
    if (info.width == 0u || info.height == 0u) {
        return XG_OK;
    }
    /* 像素视图：确认像素可取且行跨度自洽（stride >= width*4 是 L2 的不变量）。 */
    const uint8_t* pixels = nullptr;
    int32_t stride = 0;
    XgTextureFormat format = XG_TEXFMT_RGBA8;
    st = XgImage_AskPixels(data, &pixels, &stride, &format);
    if (st != XG_OK || pixels == nullptr) {
        return XG_OK;
    }
    if (stride < static_cast<int32_t>(info.width) * 4) {
        return XG_OK;  /* 行跨度不足：像素数据不可信 ⇒ 不画 */
    }

    const XgRectF dest = destRectFor(state->mode, bounds.size, info.width, info.height);
    if (dest.size.width <= 0.0f || dest.size.height <= 0.0f) {
        return XG_OK;
    }

    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.type = XG_PAINT_CMD_DRAW_IMAGE;
    /* **资源引用 = 句柄 + 版本 + 种类**（`XgPaintRef`）：渲染层据此校验世代与
     * 版本 ⇒ 句柄必须是**真的**（rev4 订正前此处留空，命令无法被解析，
     * 像素永远落不了地）。 */
    cmd.payload.drawImage.ref.handle = state->image;
    cmd.payload.drawImage.ref.version = version;
    cmd.payload.drawImage.ref.kind = XG_RESOURCE_IMAGE;
    cmd.payload.drawImage.dst = toDeviceRect(dest, ctx->scale);
    cmd.payload.drawImage.src = XgRectI_Make(0, 0, static_cast<int32_t>(info.width),
                                              static_cast<int32_t>(info.height));
    cmd.payload.drawImage.brush = nullptr;
    return XgPaintSink_Emit(static_cast<XgPaintSink*>(ctx->cmdSink), &cmd);
}

bool XgIImage_HitTest(XgWidget w, float x, float y) {
    (void)w;
    (void)x;
    (void)y;
    /* 图像控件**不接收指针事件**（不进命中链）：鼠标穿透到下层控件。 */
    return false;
}

}  // extern "C"

/* ── 注册表清扫（退出时由 L7 关闭流程调用） ──────────────────────────── */

XgStatus XgIImage_ResetRegistry(void) {
    ImageRegistry& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mutex);
    for (auto& kv : reg.states) {
        releaseText(&kv.second.alt);
    }
    reg.states.clear();
    return XG_OK;
}

/* ── 注册表的兜底清扫（进程退出时） ──────────────────────────────────────
 *
 * ⚠ **不能在这里调用本控件的 ResetRegistry**：那会经 registry() 重新取到
 *   **正在析构**的静态对象 ⇒ 未定义行为。静态析构与清扫必须是同一件事。
 */
ImageRegistry::~ImageRegistry() {
    for (auto& kv : states) {
        releaseText(&kv.second.alt);
    }
    states.clear();
}
