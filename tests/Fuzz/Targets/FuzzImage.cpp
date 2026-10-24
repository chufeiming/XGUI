/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzImage.cpp
 *  模块:   tests（模糊测试） / targets（图像解码器靶子）
 *  职责:   图像解码器的模糊靶子：种子·变异·不变量判定·合成对照
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **种子格式是十六进制文本**（`Seeds/image/ 下的 .hex`）：本机**没有
 *      git-lfs** ⇒ 二进制文件入库会失败 ⇒ 二进制种子一律用 hex 文本存，
 *      载入时再解回字节。
 *
 *      **种子来源**：**真实 BMP**（24 位与 32 位各一）。⚠ **PNG/JPEG 不是
 *      内建解码器**（`src/Draw/Image.cpp` 只内建 BMP：PNG 需 DEFLATE、
 *      JPEG 需霍夫曼+IDCT，二者属插件职责）⇒ 本靶子覆盖的是
 *      ① **BMP 解码全路径**（真实图像字节）与
 *      ② **格式探测路径**（PNG/JPEG 魔数 ⇒ 干净地报 `XG_DRAW_IMAGE_DECODE`，
 *         不分配、不崩溃）。
 *      **变异**：字节级（比特翻转 / 改字节 / 插入 / 删除 / 片段重复）。
 *      其中"**载荷区比特翻转**"是本靶子的关键变异：它只动像素区、不动
 *      BMP 头部 ⇒ 解码**仍然成功** ⇒ 尺寸/stride/像素内容的不变量被真正
 *      走到（而不是每次都停在"头部非法"）。
 *      **不变量（可观测）**：
 *        I1 状态码必须在公共面登记过；
 *        I2 解码成功 ⇒ 必有图像对象；
 *        I3 解码成功 ⇒ 宽高必须**在限额内**（像素总数 ≤ maxPixels、
 *           单边 ≤ maxDimension；12 篇 §2.2 的"分配前闸门"）；
 *        I4 解码成功 ⇒ stride ≥ width×4（行跨度不得小于一行像素）；
 *        I5 解码成功 ⇒ Arena 用量必须增长（真成功 ⇒ 确有分配）；
 *        I6 **限额拒绝**（`XG_DRAW_IMAGE_LIMIT`）⇒ Arena 用量必须**零增长**
 *           （"拒绝发生在分配之前"——这是"不超限"的可观测形式）；
 *        I7 解码成功 ⇒ 像素内容恒为**预乘 alpha**（L2 不变量：alpha=255
 *           时 RGB 不变；alpha=0 时 RGB 必为 0）。
 *           ⚠ "alpha=255 ⇒ RGB 不变"这一半必须拿**源像素**对照
 *           （只看解码结果判不出"RGB 被抹成了黑"）⇒ 本靶子**保留源像素缓冲**
 *           并逐字节比对。
 *
 *      **负例（合成对照）**：伪造"超限额尺寸"与"stride 过小"的观测 ⇒ 判定
 *      必须报红；合法观测 ⇒ 不得报红。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、xgui（公共头）
 *  导出:   ImageTarget()
 *  不变量: 见上（I1–I7）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *      2026-10-22  rev2  I7 补齐另一半：**alpha == 255 ⇒ RGB 与源像素一致**
 *                      （原先只查「alpha==0 ⇒ RGB==0」⇒ 不透明像素被抹成黑不会被抓）。
 *      2026-10-24  rev3  加**回归语料钉子**（对抗语料 ＋ **具体期望码**）：
 *                      `imageDecodeStatus`（与 `imageRun` 共用同一解码口径）＋
 *                      `imageCorpusCheck`（逐条核对期望码 ＋ 落盘一致性；图像
 *                      语料落盘是 hex 文本 ⇒ 按**解码后**的字节比对）。
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "XGUI/Core/Mem.h"
#include "XGUI/Draw/Image.h"

#include "Common/FuzzCorpus.h"

namespace fuzz {
namespace {

/// BMP 文件头 + 信息头的字节数（14 + 40）：其**之后**才是像素载荷区。
constexpr size_t kBmpHeaderBytes = 54u;

/// 图像靶子的观测（引擎读回的事实）。
struct ImageObservation {
    XgStatus  status = XG_OK;         ///< 引擎返回码
    bool      hasImage = false;       ///< 是否产出图像对象
    size_t    arenaUsedBefore = 0u;    ///< 解码前 Arena 用量
    size_t    arenaUsedAfter = 0u;     ///< 解码后 Arena 用量
    uint32_t  width = 0u;             ///< 解码宽度
    uint32_t  height = 0u;            ///< 解码高度
    int32_t   stride = 0;             ///< 行跨度（字节）
    bool      premultiplyOk = true;   ///< 像素是否满足"alpha==0 ⇒ RGB==0"
    bool      opaqueOk = true;        ///< 不透明像素的 RGB 是否与**源像素**一致
    uint64_t  pixelHash = 0u;         ///< 像素内容指纹
};

/// 源 BMP 的像素参照（**保留源像素缓冲** ⇒ 才能核对"解码不许改源像素的值"）。
///
/// @note 口径**镜像** `src/Draw/Image.cpp` 的 `bmpDecode`（行跨度按位对齐、
///       高度为负 ⇒ 行序自上而下、BGR(A) 排列、24 位时 alpha 恒 255）。
struct BmpSource {
    const uint8_t* pixels = nullptr;  ///< 像素载荷起点（= 文件字节 + offset）
    uint32_t width = 0u;              ///< 宽
    uint32_t height = 0u;             ///< 绝对高度
    uint32_t bits = 0u;               ///< 24 / 32
    bool     topDown = false;         ///< 高度为负 ⇒ 行序自上而下
    uint32_t rowBytes = 0u;           ///< 源行跨度
};

/// 读 32 位小端整数。
uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

/// 读 32 位小端**有符号**整数。
int32_t readS32(const uint8_t* p) {
    const uint32_t v = readU32(p);
    return static_cast<int32_t>(v);
}

/// 读 16 位小端整数。
uint16_t readU16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint32_t>(p[0]) |
                                 (static_cast<uint32_t>(p[1]) << 8));
}

/// 解析源 BMP 的像素参照（**只认内建解码器会接受的形态**）。
///
/// @param[in]  data 文件字节。
/// @param[in]  size 字节数。
/// @param[out] out  参照（失败时不改）。
/// @return true 表示这份输入是一份可逐像素比对的 BMP。
bool parseBmpSource(const uint8_t* data, size_t size, BmpSource* out) {
    if (data == nullptr || out == nullptr || size < 54u) {
        return false;
    }
    if (data[0] != 0x42u || data[1] != 0x4Du) {
        return false;  /* 非 BMP（PNG/JPEG 魔数走格式探测路径，无像素可对照） */
    }
    const uint32_t infoSize = readU32(data + 14);
    if (infoSize < 40u) {
        return false;
    }
    const int32_t width = readS32(data + 18);
    const int32_t height = readS32(data + 22);
    const uint16_t planes = readU16(data + 26);
    const uint16_t bits = readU16(data + 28);
    const uint32_t compression = readU32(data + 30);
    if (planes != 1u || compression != 0u || (bits != 24u && bits != 32u)) {
        return false;  /* 只支持未压缩的真彩色（与内建解码器同口径） */
    }
    if (width <= 0 || height == 0) {
        return false;
    }
    const uint32_t absHeight =
        (height < 0) ? static_cast<uint32_t>(-height) : static_cast<uint32_t>(height);
    const uint32_t rowBytes = ((static_cast<uint32_t>(width) * static_cast<uint32_t>(bits) + 31u) /
                                32u) * 4u;
    const uint32_t offset = readU32(data + 10);
    if (static_cast<uint64_t>(offset) + static_cast<uint64_t>(rowBytes) * absHeight >
        static_cast<uint64_t>(size)) {
        return false;
    }
    out->pixels = data + offset;
    out->width = static_cast<uint32_t>(width);
    out->height = absHeight;
    out->bits = bits;
    out->topDown = (height < 0);
    out->rowBytes = rowBytes;
    return true;
}

/// 填违规记录。
void report(Violation* v, const char* code, const char* note, int64_t detail) {
    if (v == nullptr) {
        return;
    }
    v->hit = true;
    (void)std::snprintf(v->code, sizeof(v->code), "%s", code);
    (void)std::snprintf(v->note, sizeof(v->note), "%s", note);
    v->detail = detail;
}

/// 判定：图像解码的不变量（**纯函数** ⇒ 可被伪造观测证伪）。
bool imageCheck(const ImageObservation& o, Violation* v) {
    if (!IsKnownStatus(o.status)) {
        report(v, "IMAGE_UNKNOWN_STATUS", "引擎返回了公共面未登记的状态码",
               static_cast<int64_t>(o.status));
        return false;
    }
    if (o.status != XG_OK) {
        /* I6：限额拒绝必须发生在分配之前。 */
        if (o.status == XG_DRAW_IMAGE_LIMIT && o.arenaUsedAfter != o.arenaUsedBefore) {
            report(v, "IMAGE_ARENA_GROWTH_ON_LIMIT", "限额拒绝仍消耗了 Arena（未在分配前拒绝）",
                   static_cast<int64_t>(o.arenaUsedAfter - o.arenaUsedBefore));
            return false;
        }
        return true;
    }
    if (!o.hasImage) {
        report(v, "IMAGE_NO_IMAGE_ON_OK", "解码成功却没有产出图像对象", 0);
        return false;
    }
    if (o.arenaUsedAfter <= o.arenaUsedBefore) {
        report(v, "IMAGE_NO_ALLOCATION_ON_OK", "解码成功但 Arena 用量零增长（空壳成功）",
               static_cast<int64_t>(o.arenaUsedAfter));
        return false;
    }
    /* I3：尺寸必须在默认限额内。 */
    XgDecodeLimits limits;
    if (XgImage_AskDefaultLimits(&limits) == XG_OK) {
        const uint64_t pixels = static_cast<uint64_t>(o.width) * static_cast<uint64_t>(o.height);
        if (pixels > limits.maxPixels) {
            report(v, "IMAGE_PIXELS_OVER_LIMIT", "解码出的像素总数超过限额",
                   static_cast<int64_t>(pixels));
            return false;
        }
        if (o.width > limits.maxDimension || o.height > limits.maxDimension) {
            report(v, "IMAGE_DIMENSION_OVER_LIMIT", "解码出的单边尺寸超过限额",
                   static_cast<int64_t>(o.width) * 1000000ll + static_cast<int64_t>(o.height));
            return false;
        }
    }
    /* I4：行跨度不得小于一行像素。 */
    const int64_t minStride = static_cast<int64_t>(o.width) * 4ll;
    if (static_cast<int64_t>(o.stride) < minStride) {
        report(v, "IMAGE_STRIDE_TOO_SMALL", "行跨度小于一行像素的字节数",
               static_cast<int64_t>(o.stride));
        return false;
    }
    /* I7：预乘 alpha。 */
    if (!o.premultiplyOk) {
        report(v, "IMAGE_NOT_PREMULTIPLIED", "像素未满足预乘 alpha（alpha=0 时 RGB 非零）", 0);
        return false;
    }
    /* I7 的另一半：**不透明**像素（源 alpha == 255）的 RGB 必须与**源像素**逐字节
     * 一致（预乘在 alpha=255 时是恒等 ⇒ 解码不许改动源值）。 */
    if (!o.opaqueOk) {
        report(v, "IMAGE_OPAQUE_RGB_MISMATCH", "不透明像素的 RGB 与源像素不一致（解码改了源值）", 0);
        return false;
    }
    return true;
}

/// 语料钉子用的**最小观测**：解码返回码（**真实引擎路径**）。
///
/// @param[in] data 输入字节。
/// @param[in] size 字节数。
/// @return 引擎的解码返回码。
/// @note ⚠ 与 `imageRun` **共用同一个 `XgImage_Decode` 调用口径**（含"空输入
///       ⇒ `XG_BAD_PARAM`"的短路）⇒ 语料钉子验的就是真实行为。
XgStatus imageDecodeStatus(const uint8_t* data, size_t size) {
    XgArena* arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        return XG_OOM;
    }
    XgImageData* image = nullptr;
    const XgStatus status = (data == nullptr || size == 0u)
                                ? XG_BAD_PARAM
                                : XgImage_Decode(data, size, nullptr, arena, &image);
    XgArena_Destroy(arena);
    return status;
}

/// 执行一个图像样本。
void imageRun(FuzzContext* ctx, const uint8_t* data, size_t size, CaseStats* st, Violation* v,
              uint64_t* fingerprint) {
    (void)ctx;
    ImageObservation obs;
    XgArena* arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        report(v, "IMAGE_ARENA_CREATE_FAILED", "无法创建 Arena", 0);
        st->violations += 1;
        return;
    }
    size_t usedBefore = 0u;
    size_t peakBefore = 0u;
    XgArena_AskUsage(arena, &usedBefore, &peakBefore);

    XgImageData* image = nullptr;
    XgStatus status = XG_OK;
    if (data == nullptr || size == 0u) {
        status = XG_BAD_PARAM;
    } else {
        status = XgImage_Decode(data, size, nullptr, arena, &image);
    }

    size_t usedAfter = 0u;
    size_t peakAfter = 0u;
    XgArena_AskUsage(arena, &usedAfter, &peakAfter);

    obs.status = status;
    obs.hasImage = (image != nullptr);
    obs.arenaUsedBefore = usedBefore;
    obs.arenaUsedAfter = usedAfter;
    obs.width = 0u;
    obs.height = 0u;
    obs.stride = 0;
    obs.premultiplyOk = true;
    obs.opaqueOk = true;
    obs.pixelHash = 0u;

    /* 源像素参照（保留源缓冲 ⇒ 才能核对"解码不许改源值"）。 */
    BmpSource source;
    const bool haveSource = parseBmpSource(data, size, &source);

    if (status == XG_OK && image != nullptr) {
        XgImageInfo info;
        memset(&info, 0, sizeof(info));
        if (XgImage_AskInfo(image, &info) == XG_OK) {
            obs.width = info.width;
            obs.height = info.height;
        }
        const uint8_t* pixels = nullptr;
        int32_t stride = 0;
        XgTextureFormat format = XG_TEXFMT_RGBA8;
        if (XgImage_AskPixels(image, &pixels, &stride, &format) == XG_OK) {
            obs.stride = stride;
            if (pixels != nullptr && stride > 0 && obs.width > 0u && obs.height > 0u) {
                const size_t bytes = static_cast<size_t>(stride) * static_cast<size_t>(obs.height);
                obs.pixelHash = Hash64(pixels, bytes, 0x494D4731ull);
                /* 预乘检查：alpha == 0 ⇒ RGB 必为 0；alpha == 255 ⇒ RGB 不变。
                 * ⚠ "alpha == 255 ⇒ RGB 不变"这一半**必须拿源像素对照**
                 *   （只看解码结果无法判定"RGB 是不是被抹成了黑"）⇒ 下面用
                 *   **源像素**的 alpha 与 RGB 做逐字节对照。 */
                bool premulOk = true;
                bool opaqueOk = true;
                const uint32_t bytesPerPixel = (source.bits == 32u) ? 4u : 3u;
                const bool sourceMatches =
                    haveSource && source.width == obs.width && source.height == obs.height;
                for (uint32_t row = 0u; row < obs.height && premulOk && opaqueOk; ++row) {
                    for (uint32_t col = 0u; col < obs.width; ++col) {
                        const size_t at = static_cast<size_t>(row) * static_cast<size_t>(stride) +
                                          static_cast<size_t>(col) * 4u;
                        const uint8_t a = pixels[at + 3u];
                        if (a == 0u && (pixels[at] != 0u || pixels[at + 1u] != 0u ||
                                        pixels[at + 2u] != 0u)) {
                            premulOk = false;
                            break;
                        }
                        if (!sourceMatches) {
                            continue;
                        }
                        /* 源像素（BGR(A)；24 位时 alpha 恒 255）。 */
                        const uint32_t srcRow =
                            source.topDown ? row : (source.height - 1u - row);
                        const uint8_t* s = source.pixels +
                                           static_cast<size_t>(srcRow) *
                                               static_cast<size_t>(source.rowBytes) +
                                           static_cast<size_t>(col) * bytesPerPixel;
                        const uint8_t srcB = s[0];
                        const uint8_t srcG = s[1];
                        const uint8_t srcR = s[2];
                        const uint8_t srcA = (bytesPerPixel == 4u) ? s[3] : 255u;
                        if (srcA == 255u) {
                            /* 不透明 ⇒ 预乘是恒等 ⇒ 解码值必须逐字节等于源值。 */
                            if (pixels[at] != srcR || pixels[at + 1u] != srcG ||
                                pixels[at + 2u] != srcB || a != 255u) {
                                opaqueOk = false;
                                break;
                            }
                        } else if (srcA == 0u) {
                            /* 全透明 ⇒ RGB 必须为 0（预乘的结果）。 */
                            if (pixels[at] != 0u || pixels[at + 1u] != 0u ||
                                pixels[at + 2u] != 0u || a != 0u) {
                                premulOk = false;
                                break;
                            }
                        }
                    }
                }
                obs.premultiplyOk = premulOk;
                obs.opaqueOk = opaqueOk;
            }
        }
    }
    XgArena_Destroy(arena);

    uint64_t fp = Hash64(&obs.status, sizeof(obs.status), 0x494D4732ull);
    fp = Hash64(&obs.width, sizeof(obs.width), fp);
    fp = Hash64(&obs.height, sizeof(obs.height), fp);
    fp = Hash64(&obs.stride, sizeof(obs.stride), fp);
    fp = Hash64(&obs.pixelHash, sizeof(obs.pixelHash), fp);
    if (fingerprint != nullptr) {
        *fingerprint = fp;
    }

    st->cases += 1;
    if (status == XG_OK) {
        st->engineOk += 1;
    } else {
        st->engineFail += 1;
    }
    if (!IsKnownStatus(status)) {
        st->unexpectedStatus += 1;
    }
    if (!imageCheck(obs, v)) {
        st->violations += 1;
        if (v != nullptr) {
            char hex[64];
            FormatHex(data, size, 16u, hex, sizeof(hex));
            char extra[128];
            (void)std::snprintf(extra, sizeof(extra), " 字节=%s", hex);
            const size_t used = std::strlen(v->note);
            if (used + std::strlen(extra) + 1u < sizeof(v->note)) {
                (void)std::snprintf(v->note + used, sizeof(v->note) - used, "%s", extra);
            }
        }
    }
}

/// 负例（合成对照）：伪造违规观测证明判定函数**会红**。
bool imageNegativeControl(Violation* v) {
    /* 负例 A：像素总数超限额。 */
    ImageObservation badPixels;
    badPixels.status = XG_OK;
    badPixels.hasImage = true;
    badPixels.arenaUsedBefore = 0u;
    badPixels.arenaUsedAfter = 1024u;
    badPixels.width = 100000u;
    badPixels.height = 100000u;
    badPixels.stride = 400000;
    Violation hitPixels;
    imageCheck(badPixels, &hitPixels);
    if (!hitPixels.hit) {
        return false;
    }
    /* 负例 B：行跨度过小。 */
    ImageObservation badStride;
    badStride.status = XG_OK;
    badStride.hasImage = true;
    badStride.arenaUsedBefore = 0u;
    badStride.arenaUsedAfter = 1024u;
    badStride.width = 16u;
    badStride.height = 4u;
    badStride.stride = 8;
    Violation hitStride;
    imageCheck(badStride, &hitStride);
    if (!hitStride.hit) {
        return false;
    }
    /* 负例 C：限额拒绝却消耗了 Arena。 */
    ImageObservation badLimit;
    badLimit.status = XG_DRAW_IMAGE_LIMIT;
    badLimit.arenaUsedBefore = 0u;
    badLimit.arenaUsedAfter = 512u;
    Violation hitLimit;
    imageCheck(badLimit, &hitLimit);
    if (!hitLimit.hit) {
        return false;
    }
    /* 负例 D：未预乘。 */
    ImageObservation badPremul;
    badPremul.status = XG_OK;
    badPremul.hasImage = true;
    badPremul.arenaUsedBefore = 0u;
    badPremul.arenaUsedAfter = 1024u;
    badPremul.width = 2u;
    badPremul.height = 2u;
    badPremul.stride = 8;
    badPremul.premultiplyOk = false;
    Violation hitPremul;
    imageCheck(badPremul, &hitPremul);
    if (!hitPremul.hit) {
        return false;
    }
    /* 负例 E：不透明像素的 RGB 与源像素不一致（"alpha==255 ⇒ RGB 不变"那半边）。 */
    ImageObservation badOpaque;
    badOpaque.status = XG_OK;
    badOpaque.hasImage = true;
    badOpaque.arenaUsedBefore = 0u;
    badOpaque.arenaUsedAfter = 1024u;
    badOpaque.width = 2u;
    badOpaque.height = 2u;
    badOpaque.stride = 8;
    badOpaque.opaqueOk = false;
    Violation hitOpaque;
    imageCheck(badOpaque, &hitOpaque);
    if (!hitOpaque.hit) {
        return false;
    }
    /* 正例：合法观测 ⇒ 判定不得报红。 */
    ImageObservation good;
    good.status = XG_OK;
    good.hasImage = true;
    good.arenaUsedBefore = 0u;
    good.arenaUsedAfter = 1024u;
    good.width = 2u;
    good.height = 2u;
    good.stride = 8;
    Violation hitGood;
    imageCheck(good, &hitGood);
    if (hitGood.hit) {
        return false;
    }
    if (v != nullptr) {
        *v = hitPixels;
    }
    return true;
}

/// 种子解码：hex 文本 → 原始字节（本机无 git-lfs ⇒ 二进制种子用 hex 存）。
bool imageDecodeSeed(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* payload) {
    if (fileBytes == nullptr || payload == nullptr) {
        return false;
    }
    payload->clear();
    int32_t high = -1;
    bool inComment = false;
    for (size_t i = 0u; i < fileSize; ++i) {
        const uint8_t c = fileBytes[i];
        if (inComment) {
            if (c == static_cast<uint8_t>('\n')) {
                inComment = false;
            }
            continue;
        }
        if (c == static_cast<uint8_t>('#')) {
            inComment = true;
            continue;
        }
        if (c == static_cast<uint8_t>(' ') || c == static_cast<uint8_t>('\n') ||
            c == static_cast<uint8_t>('\r') || c == static_cast<uint8_t>('\t')) {
            continue;
        }
        int32_t digit = -1;
        if (c >= static_cast<uint8_t>('0') && c <= static_cast<uint8_t>('9')) {
            digit = static_cast<int32_t>(c - static_cast<uint8_t>('0'));
        } else if (c >= static_cast<uint8_t>('a') && c <= static_cast<uint8_t>('f')) {
            digit = static_cast<int32_t>(c - static_cast<uint8_t>('a')) + 10;
        } else if (c >= static_cast<uint8_t>('A') && c <= static_cast<uint8_t>('F')) {
            digit = static_cast<int32_t>(c - static_cast<uint8_t>('A')) + 10;
        } else {
            return false;  /* 非十六进制字符 ⇒ 种子不可用 */
        }
        if (high < 0) {
            high = digit;
        } else {
            payload->push_back(static_cast<uint8_t>((high << 4) | digit));
            high = -1;
        }
    }
    return high < 0;  /* 十六进制数字必须成对 */
}

/// 靶子专属变异：一半概率**只翻转载荷区**（BMP 头 54 字节之后）⇒
/// 头部仍合法 ⇒ 解码**仍然成功** ⇒ 尺寸/stride/像素内容的不变量被真正走到。
bool imageMutate(std::vector<uint8_t>* payload, Rng* rng, Mutation* kind, MutationMark* mark) {
    if (payload == nullptr || rng == nullptr) {
        return false;
    }
    if (rng->below(2u) == 0u) {
        const size_t begin = (payload->size() > kBmpHeaderBytes) ? kBmpHeaderBytes : payload->size();
        if (MutatePayloadFlip(payload, rng, begin, mark)) {
            if (kind != nullptr) {
                *kind = mark->kind;
            }
            return true;
        }
    }
    return Mutate(payload, rng, kind, mark);
}

/// 造一个 BMP 头（24/32 位、未压缩）。
std::vector<uint8_t> makeBmp(uint32_t width, uint32_t height, uint32_t bits, size_t payload) {
    const size_t offset = 14u + 40u;
    std::vector<uint8_t> buf(offset + payload, 0u);
    buf[0] = 0x42u;
    buf[1] = 0x4Du;
    auto put32 = [&buf](size_t at, uint32_t v) {
        buf[at + 0] = static_cast<uint8_t>(v & 0xFFu);
        buf[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        buf[at + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        buf[at + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    };
    auto put16 = [&buf](size_t at, uint16_t v) {
        buf[at + 0] = static_cast<uint8_t>(v & 0xFFu);
        buf[at + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    };
    put32(2, static_cast<uint32_t>(buf.size()));
    put32(10, static_cast<uint32_t>(offset));
    put32(14, 40u);
    put32(18, width);
    put32(22, height);
    put16(26, 1u);
    put16(28, static_cast<uint16_t>(bits));
    put32(30, 0u);
    for (size_t i = offset; i < buf.size(); ++i) {
        buf[i] = static_cast<uint8_t>((i * 13u) & 0xFFu);
    }
    return buf;
}

/// **回归语料钉子**（2026-10-24）：对抗语料的期望判定必须**逐条兑现**。
///
/// @param[out] note     人类可读的说明（失败时写明哪一条不符）。
/// @param[in]  noteCap  缓冲容量。
/// @return true 表示全部兑现。
/// @note ⚠ 判定是**对具体期望码**的断言（`Sample::expectCodes`）⇒ 不是"非 0
///       就算过"；**两向**都有：合法 BMP 必须被接受（`XG_OK`）、畸形 BMP 必须被
///       拒（`XG_DRAW_IMAGE_DECODE` / 尺寸炸弹的 `XG_DRAW_IMAGE_LIMIT`）。
bool imageCorpusCheck(char* note, size_t noteCap) {
    const std::vector<corpus::Sample> samples = corpus::ImageSamples();
    corpus::ExpectReport rep;
    for (size_t i = 0u; i < samples.size(); ++i) {
        const corpus::Sample& s = samples[i];
        const XgStatus status = imageDecodeStatus(s.bytes.data(), s.bytes.size());
        (void)corpus::MatchExpect(s, status, s.expectCodes, &rep);
    }
    if (rep.mismatched != 0) {
        (void)std::snprintf(note, noteCap, "corpusMismatch=%s got=%s want=%s",
                            rep.firstBadName.c_str(), corpus::StatusName(rep.firstGot).c_str(),
                            corpus::JoinCodes(rep.firstExpected).c_str());
        return false;
    }
    std::string bad;
    /* ⚠ 图像语料落盘是**十六进制文本** ⇒ 按解码后的字节比对。 */
    if (!corpus::CheckCorpusOnDisk(samples, "image", ".hex", true, &bad)) {
        (void)std::snprintf(note, noteCap, "corpusOnDisk=%s", bad.c_str());
        return false;
    }
    (void)std::snprintf(note, noteCap, "corpus=%d accept=%d reject=%d mismatch=0 disk=1",
                        static_cast<int>(rep.total), static_cast<int>(rep.accepted),
                        static_cast<int>(rep.rejected));
    return true;
}

/// 引擎级正负例：**真实引擎**上的"必须被拒 / 必须被接受"同形对。
bool imageSelfCheck(FuzzContext* ctx, char* report, size_t reportCap) {
    (void)ctx;
    /* ① 合法 2×2 BMP ⇒ 必须解码成功且尺寸正确。 */
    const std::vector<uint8_t> good = makeBmp(2u, 2u, 24u, 16u);
    XgArena* arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        (void)std::snprintf(report, reportCap, "arenaCreateFailed");
        return false;
    }
    XgImageData* image = nullptr;
    const XgStatus goodStatus = XgImage_Decode(good.data(), good.size(), nullptr, arena, &image);
    uint32_t width = 0u;
    uint32_t height = 0u;
    if (goodStatus == XG_OK && image != nullptr) {
        XgImageInfo info;
        memset(&info, 0, sizeof(info));
        if (XgImage_AskInfo(image, &info) == XG_OK) {
            width = info.width;
            height = info.height;
        }
    }
    XgArena_Destroy(arena);
    if (goodStatus != XG_OK || width != 2u || height != 2u) {
        (void)std::snprintf(report, reportCap, "validBmpExpectOk got=%d %ux%u",
                            static_cast<int>(goodStatus), width, height);
        return false;
    }

    /* ② "炸弹"BMP（声明 1e5×1e5）⇒ 必须限额拒绝，且**分配前**拒绝。 */
    const std::vector<uint8_t> bomb = makeBmp(100000u, 100000u, 24u, 16u);
    arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        (void)std::snprintf(report, reportCap, "arenaCreateFailed");
        return false;
    }
    size_t usedBefore = 0u;
    size_t usedAfter = 0u;
    XgArena_AskUsage(arena, &usedBefore, nullptr);
    image = nullptr;
    const XgStatus bombStatus = XgImage_Decode(bomb.data(), bomb.size(), nullptr, arena, &image);
    XgArena_AskUsage(arena, &usedAfter, nullptr);
    const bool bombRejected = (bombStatus == XG_DRAW_IMAGE_LIMIT) && image == nullptr &&
                              (usedAfter == usedBefore);
    XgArena_Destroy(arena);
    if (!bombRejected) {
        (void)std::snprintf(report, reportCap, "bombExpectLimit got=%d used %zu->%zu",
                            static_cast<int>(bombStatus), usedBefore, usedAfter);
        return false;
    }

    /* ③ PNG 魔数 ⇒ 无 PNG 解码器 ⇒ 必须干净地报解码失败（不分配）。 */
    const uint8_t png[8] = {0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    arena = nullptr;
    if (XgArena_Create(0, &arena) != XG_OK) {
        (void)std::snprintf(report, reportCap, "arenaCreateFailed");
        return false;
    }
    usedBefore = 0u;
    usedAfter = 0u;
    XgArena_AskUsage(arena, &usedBefore, nullptr);
    image = nullptr;
    const XgStatus pngStatus = XgImage_Decode(png, sizeof(png), nullptr, arena, &image);
    XgArena_AskUsage(arena, &usedAfter, nullptr);
    const bool pngRejected = (pngStatus == XG_DRAW_IMAGE_DECODE) && image == nullptr &&
                             (usedAfter == usedBefore);
    XgArena_Destroy(arena);
    if (!pngRejected) {
        (void)std::snprintf(report, reportCap, "pngExpectDecodeError got=%d used %zu->%zu",
                            static_cast<int>(pngStatus), usedBefore, usedAfter);
        return false;
    }

    /* **回归语料钉子**（对抗语料的期望判定必须逐条兑现）。 */
    char note[96];
    note[0] = '\0';
    if (!imageCorpusCheck(note, sizeof(note))) {
        (void)std::snprintf(report, reportCap, "%s", note);
        return false;
    }
    (void)std::snprintf(report, reportCap,
                        "validBmp=Ok bomb=Limit pngMagic=DecodeError arenaUnchangedOnReject=1 %s",
                        note);
    return true;
}

/// 靶子描述。
const TargetApi kImageApi = {
    "image",                 /* name */
    "image",                 /* seedDir */
    ".hex",                  /* seedSuffix */
    &imageDecodeSeed,        /* decodeSeed */
    &imageRun,               /* run */
    &imageMutate,            /* mutate */
    &imageNegativeControl,   /* negativeControl */
    &imageSelfCheck,         /* selfCheck */
};

}  // namespace

const TargetApi* ImageTarget() {
    return &kImageApi;
}

#if defined(XGUI_FUZZ_LIBFUZZER)
/* libFuzzer 入口（clang + -fsanitize=fuzzer 构建时生效）。
 * ⚠ 本机构无 clang ⇒ 该路径**只交付代码**，未经实跑验证。 */
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    FuzzContext& ctx = LibFuzzerContext();
    CaseStats stats;
    Violation violation;
    uint64_t fingerprint = 0u;
    imageRun(&ctx, data, size, &stats, &violation, &fingerprint);
    if (violation.hit) {
        std::fprintf(stderr, "[XGUI-FUZZ] violation code=%s note=%s\n", violation.code,
                     violation.note);
        std::abort();
    }
    return 0;
}
#endif

}  // namespace fuzz
