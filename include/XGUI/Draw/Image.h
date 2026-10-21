/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Image.h
 *  模块:   draw（L2 绘制与几何） / image（图像解码、缩放与格式）
 *  职责:   图像格式/滤镜/纹理格式枚举、解码限额、解码器插件接口与缩放
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **限额必须在任何按输入值决定的分配之前检查**：12 篇 §2.2 的纪律——若先
 *      按声明尺寸分配缓冲再检查，就已经 OOM 了。典型反例是"声明 1e9×1e9 的
 *      PNG"：文件只有几十 KB，字节限额拦不住，但按声明尺寸分配会直接耗尽内存。
 *      故检查顺序固定为：字节数 → 头部声明尺寸 → 像素总数 → 单边长度 → 分配。
 *
 *      **解码器是可插拔的**：核心层零第三方运行时依赖（01 篇 §1），故 PNG/
 *      JPEG 等解码器走插件注册表，宿主可自带实现；插件 ABI 只依赖 C 头
 *      （ADR-8）。解码失败必须给出**字节偏移**（12 篇 §3），否则无法定位。
 *
 *      **内部一律预乘 alpha**：与 L2 的颜色不变量一致（05 篇 §6.4）。解码器
 *      输出的直通 RGBA 在导入时统一预乘，GPU 上传亦为预乘格式。
 *------------------------------------------------------------------------------
 *  依赖:   core/status、core/mem、core/handle、draw/color、draw/rect（仅允许向下依赖）
 *  导出:   XgImageFormat、XgFilter、XgTextureFormat、XgDecodeLimits、XgImageInfo、
 *          XgImageData、XgImageDecoderVTable、XgImage_*、XG_IMAGE_*
 *  不变量: 解码后像素总数 <= 限额；图像内容恒为预乘 alpha；
 *          图像尺寸 <= XG_IMAGE_DEFAULT_MAX_DIMENSION
 *  线程:   ctx-confined（一个图像同一时刻仅一个线程使用）；
 *          解码完成后不可变的图像可跨线程只读共享
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-20  rev1  初版（接口先行阶段二：L2 绘制与几何）
 *============================================================================*/
#ifndef XGUI_DRAW_IMAGE_H
#define XGUI_DRAW_IMAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"
#include "XGUI/Draw/Color.h"
#include "XGUI/Draw/Rect.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 图像文件格式 [STABLE]
typedef enum XgImageFormat {
    XG_IMAGE_FORMAT_UNKNOWN = 0,  ///< 未知/未探测
    XG_IMAGE_FORMAT_PNG     = 1,  ///< PNG
    XG_IMAGE_FORMAT_JPEG    = 2,  ///< JPEG
    XG_IMAGE_FORMAT_BMP     = 3   ///< BMP
} XgImageFormat;

/// 缩放过滤器 [STABLE]
typedef enum XgFilter {
    XG_FILTER_NEAREST  = 0,  ///< 最近邻
    XG_FILTER_BILINEAR = 1,  ///< 双线性（默认）
    XG_FILTER_MITCHELL = 2,  ///< 双三次（Mitchell-Netravali，b=c=1/3）
    XG_FILTER_LANCZOS3 = 3   ///< Lanczos3
} XgFilter;

/// 纹理/位图格式 [STABLE]
typedef enum XgTextureFormat {
    XG_TEXFMT_RGBA8 = 0,  ///< 预乘 RGBA8（通用图像）
    XG_TEXFMT_BGRA8 = 1,  ///< 预乘 BGRA8（Windows/D3D 首选）
    XG_TEXFMT_RGBX8 = 2,  ///< 不透明 RGBX8（省 alpha 通道）
    XG_TEXFMT_A8    = 3,  ///< 单通道 8 bit（遮罩 / 字形图集）
    XG_TEXFMT_R8    = 4   ///< 单通道 8 bit（查找表 / 数据）
} XgTextureFormat;

/// 解码限额（四类闸门中的字节与时长两栏，12 篇 §2.3）[STABLE]
typedef struct XgDecodeLimits {
    uint64_t maxBytes;      ///< 输入字节上限
    uint64_t maxPixels;     ///< 解码后像素总数上限（**必须**在分配前检查）
    uint32_t maxDimension;  ///< 单边像素上限
    uint32_t maxTimeMs;     ///< 解码耗时上限
} XgDecodeLimits;

/// 图像元信息 [STABLE]
typedef struct XgImageInfo {
    uint32_t     width;      ///< 宽（像素）
    uint32_t     height;     ///< 高（像素）
    XgImageFormat format;    ///< 文件格式
    XgColorSpace space;      ///< 颜色空间标注（未知时为 sRGB 并记警告）
    bool         hasAlpha;   ///< 是否含 alpha 通道
} XgImageInfo;

/// 图像数据（不透明类型）：解码后的像素数据
/// 布局私有（src/Draw/Image.cpp）；由 Arena 承载，**arena-scoped** 所有权
typedef struct XgImageData XgImageData;

/// 解码器探测函数指针类型。
/// 语义：探测输入字节的格式；成功返回 XG_OK 并写出格式
typedef XgStatus (*XgImageDecoderProbe)(const void* data, size_t size, XgImageFormat* outFormat);

/// 解码器头部解析函数指针类型。
/// 语义：解析图像头部（尺寸/格式/颜色空间），不解码像素
typedef XgStatus (*XgImageDecoderHeader)(const void* data, size_t size, XgImageInfo* outInfo);

/// 解码器解码函数指针类型。
/// 语义：解码像素；限额检查**必须**在分配之前完成
typedef XgStatus (*XgImageDecoderDecode)(const void* data, size_t size,
                                         const XgDecodeLimits* limits, XgImageData* outImage);

/// 解码器析构函数指针类型。
/// 语义：释放解码器自身上下文
typedef void (*XgImageDecoderDestroy)(void* self);

/// 图像解码器插件接口（纯 C 函数指针表）[STABLE]
typedef struct XgImageDecoderVTable {
    uint32_t              abiVersion;  ///< 必填：结构体 ABI 版本，供对账
    const char*           name;        ///< 解码器名（诊断用）
    XgImageDecoderProbe   probe;       ///< 格式探测
    XgImageDecoderHeader  decodeHeader;///< 头部解析
    XgImageDecoderDecode  decode;      ///< 像素解码
    XgImageDecoderDestroy destroy;      ///< 析构
} XgImageDecoderVTable;

/// 默认解码限额：输入字节上限（12 篇 §2.3 已定 64 MiB）
#define XG_IMAGE_DEFAULT_MAX_BYTES (64u * 1024u * 1024u)
/// 默认解码限额：像素总数上限（≈ 4096×4096；**分配前**检查）
#define XG_IMAGE_DEFAULT_MAX_PIXELS 16777216u
/// 默认解码限额：单边像素上限
#define XG_IMAGE_DEFAULT_MAX_DIMENSION 16384u
/// 默认解码限额：耗时上限（12 篇 §2.3 已定 500 ms）
#define XG_IMAGE_DEFAULT_MAX_TIME_MS 500u
/// 默认图集边长（像素）
#define XG_IMAGE_ATLAS_DEFAULT_SIZE 2048u

/**
 * @brief 注册图像解码器插件。[STABLE]
 * @param[in] vtable 解码器函数表。
 * @param[in] self   解码器自身上下文（可为空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      vtable 为空或必填成员为 NULL。
 * @retval XG_ALREADY_EXISTS 同名解码器已注册。
 * @note 进程级注册表；注册后**不得卸载**（避免并发使用中的悬空）。
 */
XgStatus XgImage_RegisterDecoder(const XgImageDecoderVTable* vtable, void* self);

/**
 * @brief 查询默认解码限额。[STABLE]
 * @param[out] out 限额（不可空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM out 为空。
 */
XgStatus XgImage_AskDefaultLimits(XgDecodeLimits* out);

/**
 * @brief 按字节解码图像。[STABLE]
 * @param[in]  data   输入字节（borrowed）。
 * @param[in]  size   输入字节数。
 * @param[in]  limits 限额（为空表示用默认值）。
 * @param[in]  arena  作用域分配器（图像像素由它承载；**arena-scoped** 所有权）。
 * @param[out] out    输出图像。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM      data/arena/out 为空或 size 为 0。
 * @retval XG_DRAW_IMAGE_DECODE 解码失败（诊断中含字节偏移）。
 * @retval XG_DRAW_IMAGE_LIMIT  超出限额（**在分配之前**拒绝）。
 * @retval XG_OOM             超出 arena 配额。
 * @note 输出图像一律为**预乘 alpha**。
 */
XgStatus XgImage_Decode(const void* data, size_t size, const XgDecodeLimits* limits,
                         XgArena* arena, XgImageData** out);

/**
 * @brief 缩放图像。[STABLE]
 * @param[in]  arena  作用域分配器（**arena-scoped** 所有权）。
 * @param[in]  src    源图像。
 * @param[in]  dstW   目标宽（像素，> 0）。
 * @param[in]  dstH   目标高（像素，> 0）。
 * @param[in]  filter 过滤器。
 * @param[out] out    输出图像。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM       arena/src/out 为空或目标尺寸非法。
 * @retval XG_DRAW_IMAGE_LIMIT 目标像素数超限。
 * @retval XG_OOM             超出 arena 配额。
 * @note 输出为预乘；高阶过滤器（Mitchell/Lanczos）代价高一个数量级，
 *       默认应为 XG_FILTER_BILINEAR。
 */
XgStatus XgImage_Scale(XgArena* arena, const XgImageData* src, uint32_t dstW, uint32_t dstH,
                        XgFilter filter, XgImageData** out);

/**
 * @brief 查询图像元信息。[STABLE]
 * @param[in]  src  图像。
 * @param[out] info 元信息。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM src/info 为空。
 */
XgStatus XgImage_AskInfo(const XgImageData* src, XgImageInfo* info);

/**
 * @brief 取图像的像素数据指针。[STABLE]
 * @param[in]  src    图像。
 * @param[out] data   像素数据（borrowed，随图像失效）。
 * @param[out] stride 行跨度（字节）。
 * @param[out] format 像素格式。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM src/data/stride/format 为空。
 * @note 像素恒为**预乘 alpha**；stride 大于等于 width×4。
 */
XgStatus XgImage_AskPixels(const XgImageData* src, const uint8_t** data,
                            int32_t* stride, XgTextureFormat* format);

/* ───────────────────────────────────────────────────────────────────────────
 * 图像**句柄**（2026-10-21 负责人补齐；这是"生产者缺失"的正解）
 *
 *  背景：绘制管线的图像引用是 **句柄 + 版本**（`XgPaintRef`：handle + version
 *  + kind，重放时逐个校验世代与版本）⇒ 控件若只持有 `const XgImageData*`，
 *  **无法发出可被渲染层解析的 DRAW_IMAGE 命令**（像素永远落不了地）。
 *  而 `XgImage` 句柄此前**全仓无生产者** ⇒ 图像功能是空的。
 *
 *  ⇒ 补上生产者：句柄跨 Arena 存活、可被多处共享、内容变化时版本号递增，
 *  与 `XgPaintRef` 的重放校验模型对齐。
 * ──────────────────────────────────────────────────────────────────────── */

/**
 * @brief 由已解码的图像数据创建图像句柄。[STABLE]
 * @param[in]  data 已解码图像数据（arena-scoped；**调用方须保证其存活**）。
 * @param[out] out  新建的图像句柄（失败时不写）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM data 或 out 为空。
 * @retval XG_OOM      内存不足或超出句柄表配额。
 * @note 句柄**不拥有** data 的像素：data 所在的 Arena 必须活得比句柄久。
 * @note ⚠ **该约束由类型系统保障，不是口头约定**：`XgImageData` 对外部是**不透明类型**
 *       （外部无法构造它）⇒ 外部能传给本函数的 `data` **只可能**来自
 *       `XgImage_Decode()`，而它的产物**恒在调用方给的 Arena 里** ⇒ 只要调用方不
 *       销毁那个 Arena，句柄就始终有效。
 *       ⇒ **反例（层内白盒代码才会踩）**：手工在**栈上**造一个 `XgImageData` 描述符
 *       再传给本函数 ⇒ 句柄会指向**已死内存** ⇒ 这是**调用方违约**，不是本函数的缺陷。
 *       画廊就踩过这个坑（已修：描述符改为与句柄同寿、入 Arena）。
 * @see XgImage_Destroy()
 * @see XgImage_AskData()
 */
XgStatus XgImage_Create(const XgImageData* data, XgImage* out);

/**
 * @brief 销毁图像句柄。[STABLE]
 * @param[in] image 图像句柄。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    image 为空句柄。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 销毁后该句柄**一律**失效；重复销毁返回 XG_STALE_HANDLE（不崩溃）。
 * @see XgImage_Create()
 */
XgStatus XgImage_Destroy(XgImage image);

/**
 * @brief 取图像句柄对应的像素数据与版本号。[STABLE]
 * @param[in]  image     图像句柄。
 * @param[out] outData   像素数据（**borrowed**，仅调用内有效）。
 * @param[out] outVersion 版本号（内容变化即递增；可为空）。
 * @return XgStatus 成功返回 XG_OK。
 * @retval XG_BAD_PARAM    image 或 outData 为空。
 * @retval XG_STALE_HANDLE 句柄悬空（世代号不匹配）。
 * @retval XG_WRONG_THREAD 对象不属于当前线程。
 * @note 版本号供 `XgPaintRef.version` 使用 ⇒ 绘制命令流可检测"内容已变、需重建"。
 * @see XgImage_Create()
 */
XgStatus XgImage_AskData(XgImage image, const XgImageData** outData,
                         uint32_t* outVersion);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* XGUI_DRAW_IMAGE_H */
