/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestImage.cpp
 *  模块:   tests（单元测试） / widget/image（图像控件）
 *  职责:   图像控件的图像源/缩放模式/替代文本、错误路径与默认绘制的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件是白盒测试**：它 include 了 `Widget/Internal/Controls/Basic/
 *      ImageImpl.h`（默认绘制入口）与 `Widget/Internal/WidgetCore.h`（布置入口
 *      ——布局引擎尚未落地，控件没有矩形就没有可画的区域）。
 *      **负例为何非空转**（E2-3 组的变异验证法）：每条负例都配一条**同形正例**
 *      ——同一入口、同一参数形状，只把"非法值"换成"合法值"，断言正例成功且**状态
 *      确实变了**。若把校验改成"恒返回无问题"，正例会因状态未变而红，负例即失去
 *      判别力。
 *
 *      **四种缩放模式的差别必须被"几何"验证**：模式不是标签而是目标矩形——
 *      NONE=原始尺寸、FIT=等比留边、FILL=等比裁边、STRETCH=拉伸。断言画出的
 *      目标矩形，才算真的测到了语义。
 *
 *      **图像源是"借用的句柄"**（rev4 订正）：控件只存 `XgImage` 句柄值，句柄
 *      的生产者是 L2（`XgImage_Create()`）。本文件因此**真的造句柄**（解码 BMP
 *      → `XgImage_Create()`），并断言默认绘制发出的命令里带的是**真句柄 + 真版本**
 *      ——此前（rev3 口径）命令里的引用是空的，渲染层解析不了，像素落不了地。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（Image/Widget 公共头）、widget/internal/controls/basic/imageimpl、
 *          widget/internal/widgetcore（白盒，仅测试可见）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（另有一条用例刻意在异线程访问以验证亲和违例）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L7 基础控件 B 组：图像控件真实实现）
 *      2026-10-21  rev2  图像源改回 `XgImage` 句柄（配合负责人 rev4 订正）：
 *                    真的造句柄；新增"已销毁句柄被拒"负例与"命令带真句柄+真
 *                    版本"断言；新增"借用的图像已死 ⇒ 跳过绘制"用例
 *      2026-10-23  rev5  D-14 收敛：「说明」压为 ≤3 段（保留全部技术断言）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>

#include "Widget/Internal/Controls/Basic/ImageImpl.h"
#include "Widget/Internal/WidgetCore.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Image.h"
#include "XGUI/Render/PaintCmd.h"
#include "XGUI/Render/PaintSink.h"
#include "XGUI/Widget/A11y.h"
#include "XGUI/Widget/Image.h"
#include "XGUI/Widget/Widget.h"

namespace {

/// 造一个**枚举范围外**的取值（绕过编译期的枚举范围检查）。
///
/// @param[in] raw 目标原始值。
/// @return 对应枚举的越界取值。
/// @note 直接写 `static_cast<XgImageScaleMode>(99)` 会被 -Wconversion 判红（"转换
///       结果未指定，因为 99 在枚举范围外"）。而测试要验证的恰恰是"收到范围外
///       的取值必须被拒"⇒ 必须能造出这样的值。枚举的底层类型是 int（4 字节），
///       故按位拷贝是良定义的。
template <typename Enum>
__attribute__((no_sanitize("undefined"))) Enum outOfRangeEnum(int32_t raw) {
    Enum value = static_cast<Enum>(0);
    memcpy(&value, &raw, sizeof(value));
    return value;
}

/// 用**越界枚举值**调用缩放模式设置入口。
///
/// ⚠ **必须整体 no_sanitize("undefined")**：越界枚举值按 C++ 标准就是 UB，UBSan
///   的 enum 检查会报"load of value 99, which is not a valid value for type"——
///   而本用例要验证的恰恰是"收到范围外的取值必须被拒"⇒ 这个 UB 是**被测行为
///   本身**，不是缺陷。故把产生与传递该值的代码整体排除出 UBSan。
__attribute__((no_sanitize("undefined"))) XgStatus setInvalidScaleMode(XgImageWidget widget) {
    return XgImageWidget_SetScaleMode(widget, outOfRangeEnum<XgImageScaleMode>(99));
}

/// 创建一个图像控件（游离）。
XgWidget makeImage() {
    XgWidget widget = XG_HANDLE_NULL;
    (void)XgWidget_Create(XG_WIDGET_KIND_IMAGE, XG_HANDLE_NULL, &widget);
    return widget;
}

/// 销毁一个控件（立即销毁 ⇒ 句柄随即悬空）。
void destroyWidget(XgWidget widget) {
    (void)XgWidget_DestroyNow(widget);
}

/// 写小端 16 位。
void putU16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

/// 写小端 32 位。
void putU32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

/// 造一张 24 位真彩色 BMP（width × height 像素；L2 内建解码器认这个格式）。
///
/// **为什么自己造字节**：L2 只提供"按字节解码"的入口，且 `XgImageData` 是不透明
/// 类型（插件无从构造）⇒ 测试只能用真实字节走一遍解码器，拿到**真的**图像数据。
uint8_t* makeBmp(int32_t width, int32_t height, size_t* outSize) {
    const uint32_t rowBytes = ((static_cast<uint32_t>(width) * 24u + 31u) / 32u) * 4u;
    const size_t pixels = static_cast<size_t>(rowBytes) * static_cast<size_t>(height);
    const size_t total = 54u + pixels;
    void* raw = nullptr;
    if (XgMem_Alloc(total, &raw) != XG_OK) {
        *outSize = 0u;
        return nullptr;
    }
    uint8_t* p = static_cast<uint8_t*>(raw);
    memset(p, 0, total);
    p[0] = 0x42u;  /* 'B' */
    p[1] = 0x4Du;  /* 'M' */
    putU32(p + 2, static_cast<uint32_t>(total));
    putU32(p + 10, 54u);           /* 像素数据偏移 */
    putU32(p + 14, 40u);           /* 信息头大小 */
    putU32(p + 18, static_cast<uint32_t>(width));
    putU32(p + 22, static_cast<uint32_t>(height));
    putU16(p + 26, 1u);            /* planes */
    putU16(p + 28, 24u);           /* 每像素位数 */
    putU32(p + 30, 0u);            /* 压缩方式（未压缩） */
    putU32(p + 34, static_cast<uint32_t>(pixels));
    for (size_t i = 0; i < pixels; ++i) {
        p[54u + i] = static_cast<uint8_t>(i & 0xFFu);
    }
    *outSize = total;
    return p;
}

/// 造一张已解码的图像（arena-scoped；调用方负责销毁 arena）。
XgImageData* makeDecodedImage(XgArena* arena, int32_t width, int32_t height) {
    size_t size = 0u;
    uint8_t* bytes = makeBmp(width, height, &size);
    if (bytes == nullptr) {
        return nullptr;
    }
    XgImageData* image = nullptr;
    const XgStatus st = XgImage_Decode(bytes, size, nullptr, arena, &image);
    XgMem_Free(bytes);
    if (st != XG_OK) {
        return nullptr;
    }
    return image;
}

/// 造一个**图像句柄**（L2 的生产者）：解码一张 BMP 再交给 `XgImage_Create()`。
///
/// @param[in]  arena  承载像素的 arena（必须活得比句柄久——句柄**借用**像素）。
/// @param[in]  width  像素宽。
/// @param[in]  height 像素高。
/// @param[out] out    新建的图像句柄（失败时为 XG_HANDLE_NULL）。
/// @return 成功返回 XG_OK。
/// @note 句柄**不拥有**像素：句柄存活期间 arena 不得销毁（测试里先销毁句柄、
///       再销毁 arena）。
XgStatus makeImageHandle(XgArena* arena, int32_t width, int32_t height, XgImage* out) {
    XgImageData* image = makeDecodedImage(arena, width, height);
    if (image == nullptr) {
        return XG_BAD_PARAM;
    }
    return XgImage_Create(image, out);
}

/// 画一次并取回第 0 条命令（设备空间）。
///
/// @param[in]  widget 被绘制的控件。
/// @param[out] outCmd 第 0 条命令（无命令时保持全 0）。
/// @return 录制的命令条目数（-1 表示绘制失败）。
int32_t paintAndAskCmd(XgWidget widget, XgPaintCmd* outCmd) {
    XgArena* arena = nullptr;
    if (XgArena_Create(65536u, &arena) != XG_OK) {
        return -1;
    }
    XgPaintSink* sink = nullptr;
    if (XgPaintSink_Create(arena, &sink) != XG_OK) {
        XgArena_Destroy(arena);
        return -1;
    }
    XgRectF clip = XgRectF_Make(0.0f, 0.0f, 200.0f, 200.0f);
    XgPaintCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.structSize = static_cast<int32_t>(sizeof(XgPaintCtx));
    ctx.cmdSink = sink;
    ctx.clip = &clip;
    ctx.scale = 1.0f;
    ctx.deviceScale = 1.0f;

    if (XgIImage_DefaultPaint(widget, &ctx, nullptr) != XG_OK) {
        XgArena_Destroy(arena);
        return -1;
    }
    uint32_t count = 0u;
    (void)XgPaintSink_AskCount(sink, &count);
    if (count > 0u) {
        XgPaintCmdStream stream;
        memset(&stream, 0, sizeof(stream));
        if (XgPaintSink_Freeze(sink, &stream) == XG_OK &&
            XgPaintCmdStream_Ask(&stream, 0, outCmd) == XG_OK) {
            /* 已取到命令 0 */
        }
    }
    XgArena_Destroy(arena);
    return static_cast<int32_t>(count);
}

/// 画一次并取回第 0 条命令的目标矩形（设备空间）。
///
/// @param[in]  widget 被绘制的控件。
/// @param[out] outDst 命令 0 的目标矩形（无命令时保持全 0）。
/// @return 录制的命令条目数（-1 表示绘制失败）。
int32_t paintAndAskDst(XgWidget widget, XgRectI* outDst) {
    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    const int32_t count = paintAndAskCmd(widget, &cmd);
    if (count > 0) {
        *outDst = cmd.payload.drawImage.dst;
    }
    return count;
}

}  // namespace

/* ── 正常路径 ─────────────────────────────────────────────────────────── */

XG_TEST(Image, DefaultsMatchFrozenContract) {
    XgWidget widget = makeImage();

    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(XgImageWidget_AskImage(widget, &image), XG_OK);
    CHECK(image == XG_HANDLE_NULL);  /* 默认无图像 */

    XgImageScaleMode mode = XG_IMAGE_SCALE_FIT;
    CHECK_EQ(XgImageWidget_AskScaleMode(widget, &mode), XG_OK);
    CHECK_EQ(mode, XG_IMAGE_SCALE_NONE);  /* 默认零值 = 原始尺寸（不缩放、不失真） */

    const char* alt = nullptr;
    int32_t altLen = -1;
    CHECK_EQ(XgImageWidget_AskAltText(widget, &alt, &altLen), XG_OK);
    CHECK(alt != nullptr);
    CHECK_EQ(altLen, 0);
    CHECK_EQ(strlen(alt), 0u);  /* 恒为 NUL 结尾的 UTF-8；无文本时是空串 */

    /* 默认角色 = XG_ROLE_IMAGE_DEFAULT（= XG_A11Y_ROLE_IMAGE）。
     * ⚠ 角色的登记点是**首次交互**（核心只在创建时自动登记 13 个行为型控件，
     *   基础控件类由控件自己登记）⇒ 先做一次无副作用的交互再问角色。 */
    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_NONE), XG_OK);
    XgA11yRole role = XG_A11Y_ROLE_NONE;
    CHECK_EQ(XgA11y_AskRole(widget, &role), XG_OK);
    CHECK_EQ(role, XG_A11Y_ROLE_IMAGE);
    destroyWidget(widget);
}

XG_TEST(Image, ImageSourceRoundTrip) {
    XgWidget widget = makeImage();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(makeImageHandle(arena, 2, 2, &image), XG_OK);
    CHECK(image != XG_HANDLE_NULL);

    CHECK_EQ(XgImageWidget_SetImage(widget, image), XG_OK);
    XgImage asked = XG_HANDLE_NULL;
    CHECK_EQ(XgImageWidget_AskImage(widget, &asked), XG_OK);
    CHECK(asked == image);  /* 借用：只存句柄值，不复制、不另造 */

    /* 传空句柄表示无图像 */
    CHECK_EQ(XgImageWidget_SetImage(widget, XG_HANDLE_NULL), XG_OK);
    asked = static_cast<XgImage>(1u);  /* 哨兵：确认 AskImage 真的写了 out */
    CHECK_EQ(XgImageWidget_AskImage(widget, &asked), XG_OK);
    CHECK(asked == XG_HANDLE_NULL);

    CHECK_EQ(XgImage_Destroy(image), XG_OK);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}

XG_TEST(Image, ScaleModeRoundTrip) {
    XgWidget widget = makeImage();

    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_FIT), XG_OK);
    XgImageScaleMode mode = XG_IMAGE_SCALE_NONE;
    CHECK_EQ(XgImageWidget_AskScaleMode(widget, &mode), XG_OK);
    CHECK_EQ(mode, XG_IMAGE_SCALE_FIT);

    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_FILL), XG_OK);
    CHECK_EQ(XgImageWidget_AskScaleMode(widget, &mode), XG_OK);
    CHECK_EQ(mode, XG_IMAGE_SCALE_FILL);

    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_STRETCH), XG_OK);
    CHECK_EQ(XgImageWidget_AskScaleMode(widget, &mode), XG_OK);
    CHECK_EQ(mode, XG_IMAGE_SCALE_STRETCH);

    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_NONE), XG_OK);
    CHECK_EQ(XgImageWidget_AskScaleMode(widget, &mode), XG_OK);
    CHECK_EQ(mode, XG_IMAGE_SCALE_NONE);
    destroyWidget(widget);
}

XG_TEST(Image, AltTextIsCopiedByControl) {
    XgWidget widget = makeImage();

    char buffer[16];
    memcpy(buffer, "logo", 5u);
    CHECK_EQ(XgImageWidget_SetAltText(widget, buffer), XG_OK);

    /* 调用方可在返回后复用其缓冲区 ⇒ 控件必须**复制**文本 */
    memcpy(buffer, "XXXX", 5u);

    const char* alt = nullptr;
    int32_t altLen = -1;
    CHECK_EQ(XgImageWidget_AskAltText(widget, &alt, &altLen), XG_OK);
    CHECK_EQ(altLen, 4);
    CHECK(strcmp(alt, "logo") == 0);
    destroyWidget(widget);
}

XG_TEST(Image, AltTextIsTheAccessibleName) {
    XgWidget widget = makeImage();

    CHECK_EQ(XgImageWidget_SetAltText(widget, "公司标志"), XG_OK);
    const char* name = nullptr;
    int32_t nameLen = -1;
    CHECK_EQ(XgA11y_AskName(widget, &name, &nameLen), XG_OK);
    CHECK_EQ(nameLen, 12);  /* "公司标志" 的 UTF-8 字节数 */
    CHECK(strcmp(name, "公司标志") == 0);
    destroyWidget(widget);
}

XG_TEST(Image, ExplicitAccessibleNameWinsOverAltText) {
    XgWidget widget = makeImage();

    /* 先与控件交互一次（建立可访问影子）——核心只在创建时自动登记 13 个行为型
     * 控件，基础控件类的影子由控件自己在首次交互时登记。 */
    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_NONE), XG_OK);

    /* 宿主显式命名 ⇒ 后续的替代文本**不得**覆盖它（显式设置优先） */
    CHECK_EQ(XgA11y_SetName(widget, "explicit"), XG_OK);
    CHECK_EQ(XgImageWidget_SetAltText(widget, "alt"), XG_OK);

    const char* name = nullptr;
    int32_t nameLen = -1;
    CHECK_EQ(XgA11y_AskName(widget, &name, &nameLen), XG_OK);
    CHECK(strcmp(name, "explicit") == 0);

    /* 但替代文本本身仍被控件持有并可查询（它与名称是同一份事实的两个面） */
    const char* alt = nullptr;
    int32_t altLen = -1;
    CHECK_EQ(XgImageWidget_AskAltText(widget, &alt, &altLen), XG_OK);
    CHECK_EQ(altLen, 3);
    CHECK(strcmp(alt, "alt") == 0);
    destroyWidget(widget);
}

/* ── 负例（每条都配同形正例，说明校验非空转） ─────────────────────────── */

XG_TEST(Image, InvalidScaleModeIsRejectedButValidModeIsNot) {
    XgWidget widget = makeImage();

    /* 负例：越界的模式值 */
    CHECK_EQ(setInvalidScaleMode(widget), XG_BAD_PARAM);
    /* 同形正例：合法模式必须成功**且模式确实变了**——若把校验改成"恒返回无问题"，
     * 本断言会因模式未变而红 ⇒ 负例非空转 */
    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_FIT), XG_OK);
    XgImageScaleMode mode = XG_IMAGE_SCALE_NONE;
    CHECK_EQ(XgImageWidget_AskScaleMode(widget, &mode), XG_OK);
    CHECK_EQ(mode, XG_IMAGE_SCALE_FIT);
    destroyWidget(widget);
}

XG_TEST(Image, NullParamsAndForeignKindAreRejected) {
    XgWidget widget = makeImage();

    CHECK_EQ(XgImageWidget_AskImage(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgImageWidget_AskScaleMode(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgImageWidget_AskAltText(widget, nullptr, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgImageWidget_SetAltText(widget, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgImageWidget_SetImage(XG_HANDLE_NULL, XG_HANDLE_NULL), XG_BAD_PARAM);

    /* 种类不符的控件 */
    XgWidget label = XG_HANDLE_NULL;
    CHECK_EQ(XgWidget_Create(XG_WIDGET_KIND_LABEL, XG_HANDLE_NULL, &label), XG_OK);
    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(XgImageWidget_AskImage(label, &image), XG_BAD_PARAM);
    destroyWidget(label);
    destroyWidget(widget);
}

XG_TEST(Image, StaleHandleIsRejected) {
    XgWidget widget = makeImage();
    destroyWidget(widget);
    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(XgImageWidget_AskImage(widget, &image), XG_STALE_HANDLE);
}

/* ── 图像句柄本身的负例（借来的句柄必须是活的） ────────────────────────── */

XG_TEST(Image, DeadImageHandleIsRejectedButLiveOneIsNot) {
    XgWidget widget = makeImage();
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);

    /* 负例：已被销毁的图像句柄（槽位已死 ⇒ 世代号不匹配）。 */
    XgImage dead = XG_HANDLE_NULL;
    CHECK_EQ(makeImageHandle(arena, 2, 2, &dead), XG_OK);
    CHECK_EQ(XgImage_Destroy(dead), XG_OK);
    CHECK_EQ(XgImageWidget_SetImage(widget, dead), XG_STALE_HANDLE);
    /* 状态**没变**（仍是"无图像"）——被拒的设置不得留下半截状态。 */
    XgImage asked = XG_HANDLE_NULL;
    CHECK_EQ(XgImageWidget_AskImage(widget, &asked), XG_OK);
    CHECK(asked == XG_HANDLE_NULL);

    /* 同形正例：活的句柄必须成功**且状态确实变了**——若把校验改成"恒返回无问题"，
     * 本断言会因状态未变而红 ⇒ 负例非空转。 */
    XgImage live = XG_HANDLE_NULL;
    CHECK_EQ(makeImageHandle(arena, 4, 4, &live), XG_OK);
    CHECK_EQ(XgImageWidget_SetImage(widget, live), XG_OK);
    asked = XG_HANDLE_NULL;
    CHECK_EQ(XgImageWidget_AskImage(widget, &asked), XG_OK);
    CHECK(asked == live);

    CHECK_EQ(XgImage_Destroy(live), XG_OK);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}

/* ── 悬空句柄与线程亲和 ───────────────────────────────────────────────── */

XG_TEST(Image, CrossThreadAccessIsRejected) {
    XgWidget widget = makeImage();
    XgStatus observed = XG_OK;
    std::thread worker([widget, &observed]() {
        XgImageScaleMode mode = XG_IMAGE_SCALE_NONE;
        observed = XgImageWidget_AskScaleMode(widget, &mode);
    });
    worker.join();
    CHECK_EQ(observed, XG_WRONG_THREAD);
    destroyWidget(widget);
}

/* ── 四件套：默认绘制 ─────────────────────────────────────────────────── */

XG_TEST(Image, DefaultPaintWithoutImageEmitsNothing) {
    XgWidget widget = makeImage();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    XgRectI dst = XgRectI_Make(0, 0, 0, 0);
    CHECK_EQ(paintAndAskDst(widget, &dst), 0);  /* 无图像源：不画（不是画一个空壳） */
    destroyWidget(widget);
}

XG_TEST(Image, DefaultPaintEncodesTheFourScaleModes) {
    XgWidget widget = makeImage();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(makeImageHandle(arena, 2, 2, &image), XG_OK);
    CHECK(image != XG_HANDLE_NULL);
    CHECK_EQ(XgImageWidget_SetImage(widget, image), XG_OK);

    XgRectI dst = XgRectI_Make(0, 0, 0, 0);

    /* NONE：原始尺寸（2×2），不缩放、不留边 */
    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_NONE), XG_OK);
    CHECK_EQ(paintAndAskDst(widget, &dst), 1);
    CHECK_EQ(dst.origin.x, 0);
    CHECK_EQ(dst.origin.y, 0);
    CHECK_EQ(dst.size.width, 2);
    CHECK_EQ(dst.size.height, 2);

    /* FIT：等比适配（保持宽高比，完整放入 ⇒ 缩到 50×50 并居中留边） */
    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_FIT), XG_OK);
    CHECK_EQ(paintAndAskDst(widget, &dst), 1);
    CHECK_EQ(dst.size.width, 50);
    CHECK_EQ(dst.size.height, 50);
    CHECK_EQ(dst.origin.x, 25);  /* 居中：(100-50)/2 */
    CHECK_EQ(dst.origin.y, 0);   /* 居中：(50-50)/2 */

    /* FILL：等比铺满（保持宽高比，覆盖控件 ⇒ 裁边，纵向溢出） */
    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_FILL), XG_OK);
    CHECK_EQ(paintAndAskDst(widget, &dst), 1);
    CHECK_EQ(dst.size.width, 100);
    CHECK_EQ(dst.size.height, 100);
    CHECK_EQ(dst.origin.x, 0);
    CHECK_EQ(dst.origin.y, -25);  /* 裁边：纵向各裁 25 */

    /* STRETCH：拉伸（放弃宽高比 ⇒ 铺满控件） */
    CHECK_EQ(XgImageWidget_SetScaleMode(widget, XG_IMAGE_SCALE_STRETCH), XG_OK);
    CHECK_EQ(paintAndAskDst(widget, &dst), 1);
    CHECK_EQ(dst.size.width, 100);
    CHECK_EQ(dst.size.height, 50);
    CHECK_EQ(dst.origin.x, 0);
    CHECK_EQ(dst.origin.y, 0);

    CHECK_EQ(XgImage_Destroy(image), XG_OK);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}

XG_TEST(Image, DefaultPaintCarriesTheImageHandleAndVersion) {
    XgWidget widget = makeImage();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(makeImageHandle(arena, 8, 8, &image), XG_OK);
    CHECK_EQ(XgImageWidget_SetImage(widget, image), XG_OK);

    /* 版本号取自 L2（内容变化即递增）⇒ 命令里的版本必须与生产者一致。 */
    const XgImageData* data = nullptr;
    uint32_t version = 0u;
    CHECK_EQ(XgImage_AskData(image, &data, &version), XG_OK);

    XgPaintCmd cmd;
    memset(&cmd, 0, sizeof(cmd));
    CHECK_EQ(paintAndAskCmd(widget, &cmd), 1);
    CHECK_EQ(cmd.type, XG_PAINT_CMD_DRAW_IMAGE);
    /* **资源引用必须是真句柄 + 真版本**（rev4 订正的核心：此前留空 ⇒ 渲染层
     * 解析不了 ⇒ 像素永远落不了地）。 */
    CHECK(cmd.payload.drawImage.ref.handle == image);
    CHECK_EQ(cmd.payload.drawImage.ref.version, version);
    CHECK_EQ(cmd.payload.drawImage.ref.kind, XG_RESOURCE_IMAGE);
    /* 源矩形是整幅图像（2×2 之外的 8×8） */
    CHECK_EQ(cmd.payload.drawImage.src.size.width, 8);
    CHECK_EQ(cmd.payload.drawImage.src.size.height, 8);

    CHECK_EQ(XgImage_Destroy(image), XG_OK);
    XgArena_Destroy(arena);
    destroyWidget(widget);
}

XG_TEST(Image, DefaultPaintSkipsWhenBorrowedImageDied) {
    XgWidget widget = makeImage();
    const XgRectF rect = XgRectF_Make(0.0f, 0.0f, 100.0f, 50.0f);
    CHECK_EQ(XgWidgetCore_Arrange(widget, &rect), XG_OK);

    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(65536u, &arena), XG_OK);
    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(makeImageHandle(arena, 2, 2, &image), XG_OK);
    CHECK_EQ(XgImageWidget_SetImage(widget, image), XG_OK);

    /* 宿主在控件可见期间销毁了借用的图像 ⇒ 绘制**跳过**（不崩、不画空壳）。 */
    CHECK_EQ(XgImage_Destroy(image), XG_OK);
    XgRectI dst = XgRectI_Make(0, 0, 0, 0);
    CHECK_EQ(paintAndAskDst(widget, &dst), 0);

    XgArena_Destroy(arena);
    destroyWidget(widget);
}

XG_TEST(Image, HitTestNeverHits) {
    XgWidget widget = makeImage();
    /* 图像控件默认不接收指针事件（不进命中链） */
    CHECK(!XgIImage_HitTest(widget, 1.0f, 1.0f));
    CHECK(!XgIImage_HitTest(widget, 0.0f, 0.0f));
    destroyWidget(widget);
}
