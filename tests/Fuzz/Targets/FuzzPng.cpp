/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzPng.cpp
 *  模块:   tests（模糊测试） / targets（PNG 解码器靶子）
 *  职责:   L2 内置 PNG 解码器的模糊靶子：种子·变异·不变量判定·合成对照·引擎级正负例
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **白盒调用层内入口**：`include/XGUI/Draw/` 下**没有** PNG 的字节级
 *      公共入口（公共面只有插件式解码器表）⇒ 唯一可 fuzz 的注入点是层内
 *      `XgI_DrawPng_Decode()`（本靶子直引 `src/Draw/Internal/PngCodec.h`）。
 *
 *      **限额必须前置**（12 篇 §2.2）：解码器的闸门顺序固定为
 *      「字节数 → 头部声明尺寸 → 像素总数 → 单边长度 → 分配」⇒ 本靶子
 *      **显式传一组自己的限额**（像素 65536 / 单边 1024 / 字节 4 MiB），
 *      于是"声明尺寸超限"这件事可被**观测**成"引擎返回限额码"，而不是
 *      "引擎试图分配 4 EiB 之后才失败"。**可观测形式**：声明超限时靶子
 *      **一个字节都不分配**（只用 1×1 的探针缓冲调用解码器）⇒ 引擎必须返回
 *      `XG_DRAW_IMAGE_LIMIT`；若返回 `XG_OOM`（说明它先分配了）⇒ 判据报红。
 *
 *      **不变量（可观测）**：
 *        P1 状态码必须在公共面登记过；
 *        P2 成功 ⇒ 诊断错误码必须是 OK，且输出尺寸等于文件声明尺寸；
 *        P3 成功 ⇒ 行跨度 ≥ 一行像素，且**分配量**与尺寸一致；
 *        P4 失败 ⇒ 诊断错误码必须是已登记类别，且字节偏移落在文件内；
 *        P5 **声明尺寸超限 ⇒ 必须限额拒绝**（且本靶子零分配）；
 *        P6 **限额拒绝 ⇒ 输出缓冲一个字节都不能被改写**（拒绝发生在
 *           任何写入之前）；
 *        P7 头部解析失败 ⇒ 解码也必须失败（两级口径不得打架）。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、Common/FuzzCorpus.h、层内 PngCodec.h
 *  导出:   PngTarget()
 *  不变量: 见上（P1–P7）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（PNG 解码器靶子 + 尺寸炸弹前置拒绝自证）
 *      2026-10-23  rev2  加**回归语料钉子**（逐样本期望判定）⇒ 语料同时防回归
 *                      （口径与资源包靶子同：解码要么成功、要么失败 ⇒ 两向都钉）。
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "Common/FuzzCorpus.h"
#include "Draw/Internal/PngCodec.h"
#include "XGUI/Draw/Image.h"

namespace fuzz {
namespace {

/// 语料根目录（构建期注入）。
#ifndef XGUI_FUZZ_SEED_ROOT
#define XGUI_FUZZ_SEED_ROOT "."
#endif

/// 靶子自带的解码限额（像素总数）。
constexpr uint64_t kFuzzMaxPixels = 65536u;

/// 靶子自带的解码限额（单边像素）。
constexpr uint32_t kFuzzMaxDimension = 1024u;

/// 靶子自带的解码限额（输入字节）。
constexpr uint64_t kFuzzMaxBytes = 4u * 1024u * 1024u;

/// 输出缓冲的填充字节（用来验证"拒绝时不写输出"）。
constexpr uint8_t kBufferFill = 0xCDu;

/// PNG 靶子的观测（引擎读回的事实；**不含任何输入派生的量**）。
struct PngObservation {
    XgStatus headerStatus = XG_OK;        ///< DecodeHeader 返回码
    XgI_DrawPngError headerError = XG_I_DRAW_PNG_OK;  ///< 头部诊断错误码
    uint32_t declaredWidth = 0u;           ///< 头部声明的宽
    uint32_t declaredHeight = 0u;          ///< 头部声明的高
    XgStatus decodeStatus = XG_OK;         ///< Decode 返回码
    XgI_DrawPngError decodeError = XG_I_DRAW_PNG_OK;   ///< 解码诊断错误码
    size_t decodeOffset = 0u;              ///< 解码诊断的文件内偏移
    bool   decodeInStream = false;         ///< 诊断是否落在压缩流内
    size_t allocatedBytes = 0u;            ///< **本靶子**的分配字节数
    bool   outputUntouched = true;         ///< 输出缓冲是否未被改写
    bool   limitExpected = false;          ///< 声明尺寸是否超出本靶子的限额
    size_t inputSize = 0u;                 ///< 输入字节数（只用于偏移范围检查）
    uint32_t outWidth = 0u;                ///< 解码输出的宽
    uint32_t outHeight = 0u;               ///< 解码输出的高
    int32_t  stride = 0;                   ///< 解码输出的行跨度
};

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

/// 诊断错误码是否已登记。
bool IsKnownPngError(XgI_DrawPngError e) {
    switch (e) {
        case XG_I_DRAW_PNG_OK:
        case XG_I_DRAW_PNG_BAD_SIGNATURE:
        case XG_I_DRAW_PNG_BAD_CHUNK:
        case XG_I_DRAW_PNG_BAD_HEADER:
        case XG_I_DRAW_PNG_UNSUPPORTED:
        case XG_I_DRAW_PNG_BAD_DATA:
        case XG_I_DRAW_PNG_LIMIT:
        case XG_I_DRAW_PNG_TRUNCATED:
        case XG_I_DRAW_PNG_CRC_MISMATCH:
            return true;
        default:
            break;
    }
    return false;
}

/// 判定：PNG 解码的不变量（**纯函数** ⇒ 可被伪造观测证伪）。
bool pngCheck(const PngObservation& o, Violation* v) {
    if (!IsKnownStatus(o.decodeStatus)) {
        report(v, "PNG_UNKNOWN_STATUS", "引擎返回了公共面未登记的状态码",
               static_cast<int64_t>(o.decodeStatus));
        return false;
    }
    if (!IsKnownPngError(o.decodeError)) {
        report(v, "PNG_UNKNOWN_DIAG", "诊断错误码未登记", static_cast<int64_t>(o.decodeError));
        return false;
    }
    /* P7：头部解析失败 ⇒ 解码也必须失败（两级口径不得打架）。
     * ⚠ **这条必须放在成功/失败分支之外**：它判的是"头部失败"与"解码成功"
     *   这两个**同时**出现 ⇒ 只在失败分支里查是**永远查不到**的。 */
    if (o.headerStatus != XG_OK && o.decodeStatus == XG_OK) {
        report(v, "PNG_HEADER_DECODE_DISAGREE", "头部解析失败却解码成功", 0);
        return false;
    }
    if (o.decodeStatus == XG_OK) {
        /* P2：成功 ⇒ 诊断必须是 OK，且尺寸与文件声明一致。 */
        if (o.decodeError != XG_I_DRAW_PNG_OK) {
            report(v, "PNG_OK_WITH_DIAG", "解码成功却带着错误诊断",
                   static_cast<int64_t>(o.decodeError));
            return false;
        }
        if (o.outWidth != o.declaredWidth || o.outHeight != o.declaredHeight) {
            report(v, "PNG_SIZE_MISMATCH", "解码输出的尺寸与文件声明不一致",
                   static_cast<int64_t>(o.outWidth) * 100000ll +
                       static_cast<int64_t>(o.outHeight));
            return false;
        }
        /* P3：行跨度不得小于一行像素；分配量必须与尺寸一致。 */
        const int64_t minStride = static_cast<int64_t>(o.outWidth) * 4ll;
        if (static_cast<int64_t>(o.stride) < minStride) {
            report(v, "PNG_STRIDE_TOO_SMALL", "行跨度小于一行像素的字节数",
                   static_cast<int64_t>(o.stride));
            return false;
        }
        const size_t expect = static_cast<size_t>(o.outWidth) *
                              static_cast<size_t>(o.outHeight) * 4u;
        if (o.allocatedBytes != expect) {
            report(v, "PNG_ALLOC_MISMATCH", "分配量与声明尺寸不一致",
                   static_cast<int64_t>(o.allocatedBytes));
            return false;
        }
    } else {
        /* P4：失败 ⇒ 诊断偏移必须落在文件内。 */
        if (o.decodeOffset > o.inputSize) {
            report(v, "PNG_BAD_DIAG_OFFSET", "诊断字节偏移落在文件之外",
                   static_cast<int64_t>(o.decodeOffset));
            return false;
        }
        /* P5：声明超限 ⇒ 必须限额拒绝。 */
        if (o.limitExpected) {
            if (o.decodeStatus != XG_DRAW_IMAGE_LIMIT ||
                o.decodeError != XG_I_DRAW_PNG_LIMIT) {
                report(v, "PNG_LIMIT_NOT_ENFORCED",
                       "声明尺寸超限却没有被限额拒绝（限额未前置）",
                       static_cast<int64_t>(o.decodeStatus) * 1000ll +
                           static_cast<int64_t>(o.decodeError));
                return false;
            }
            if (o.allocatedBytes != 0u) {
                report(v, "PNG_ALLOCATED_BEFORE_LIMIT", "限额拒绝前就分配了内存",
                       static_cast<int64_t>(o.allocatedBytes));
                return false;
            }
        }
        /* P6：限额拒绝 ⇒ 输出缓冲不得被改写。 */
        if (o.decodeStatus == XG_DRAW_IMAGE_LIMIT && !o.outputUntouched) {
            report(v, "PNG_LIMIT_WROTE_OUTPUT", "限额拒绝却改写了输出缓冲", 0);
            return false;
        }
    }
    return true;
}

/// 判定：头部解析的不变量（单独一份 ⇒ 头部路径也有判别力）。
bool pngHeaderCheck(const PngObservation& o, Violation* v) {
    if (o.headerStatus == XG_OK) {
        if (o.declaredWidth == 0u || o.declaredHeight == 0u) {
            report(v, "PNG_HEADER_ZERO_SIZE", "头部解析成功却给出零尺寸", 0);
            return false;
        }
        return true;
    }
    if (!IsKnownPngError(o.headerError)) {
        report(v, "PNG_UNKNOWN_DIAG", "头部诊断错误码未登记",
               static_cast<int64_t>(o.headerError));
        return false;
    }
    return true;
}

/// 执行一个 PNG 样本。
void pngRun(FuzzContext* ctx, const uint8_t* data, size_t size, CaseStats* st, Violation* v,
            uint64_t* fingerprint) {
    (void)ctx;
    PngObservation obs;
    obs.inputSize = size;

    XgDecodeLimits limits;
    limits.maxBytes = kFuzzMaxBytes;
    limits.maxPixels = kFuzzMaxPixels;
    limits.maxDimension = kFuzzMaxDimension;
    limits.maxTimeMs = XG_IMAGE_DEFAULT_MAX_TIME_MS;

    /* ① 头部解析（零分配）：拿到**文件声明**的尺寸。 */
    XgImageInfo info;
    std::memset(&info, 0, sizeof(info));
    XgI_DrawPngDiag headerDiag;
    std::memset(&headerDiag, 0, sizeof(headerDiag));
    headerDiag.error = XG_I_DRAW_PNG_OK;
    if (data == nullptr || size == 0u) {
        obs.headerStatus = XG_BAD_PARAM;
        obs.headerError = XG_I_DRAW_PNG_BAD_SIGNATURE;
    } else {
        obs.headerStatus = XgI_DrawPng_DecodeHeader(data, size, &info, &headerDiag);
        obs.headerError = headerDiag.error;
        obs.declaredWidth = info.width;
        obs.declaredHeight = info.height;
    }

    /* ② 声明尺寸是否超出本靶子的限额（⇒ 期望"分配前拒绝"）。 */
    const uint64_t declaredPixels =
        static_cast<uint64_t>(obs.declaredWidth) * static_cast<uint64_t>(obs.declaredHeight);
    const bool overLimit = (declaredPixels > limits.maxPixels) ||
                           (obs.declaredWidth > limits.maxDimension) ||
                           (obs.declaredHeight > limits.maxDimension);
    obs.limitExpected = overLimit;

    /* ③ 解码。 */
    std::vector<uint8_t> buffer;
    uint32_t callWidth = 1u;
    uint32_t callHeight = 1u;
    int32_t callStride = 4;
    if (!overLimit && obs.headerStatus == XG_OK) {
        /* 在限额内 ⇒ 按声明尺寸分配并解码（真正的解码路径）。 */
        buffer.assign(static_cast<size_t>(obs.declaredWidth) *
                          static_cast<size_t>(obs.declaredHeight) * 4u,
                      kBufferFill);
        obs.allocatedBytes = buffer.size();
        callWidth = obs.declaredWidth;
        callHeight = obs.declaredHeight;
        callStride = static_cast<int32_t>(obs.declaredWidth * 4u);
    } else {
        /* 超限额（或头部就坏了）⇒ **一个字节都不分配**，只用 1×1 探针缓冲。
         * ⇒ 引擎若仍去按声明尺寸分配，就会先撞上自己的限额闸门
         *   （这正是要观测的事实）。 */
        buffer.assign(4u, kBufferFill);
    }

    XgI_DrawPngDiag diag;
    std::memset(&diag, 0, sizeof(diag));
    diag.error = XG_I_DRAW_PNG_OK;
    if (data == nullptr || size == 0u) {
        obs.decodeStatus = XG_BAD_PARAM;
        obs.decodeError = XG_I_DRAW_PNG_BAD_SIGNATURE;
    } else {
        obs.decodeStatus = XgI_DrawPng_Decode(data, size, &limits, buffer.data(), callStride,
                                              callWidth, callHeight, &diag);
        obs.decodeError = diag.error;
        obs.decodeOffset = diag.fileOffset;
        obs.decodeInStream = diag.inStream;
    }

    /* ④ 输出缓冲是否被改写（"拒绝发生在任何写入之前"）。 */
    bool untouched = true;
    for (size_t i = 0; i < buffer.size(); ++i) {
        if (buffer[i] != kBufferFill) {
            untouched = false;
            break;
        }
    }
    obs.outputUntouched = untouched;
    if (obs.decodeStatus == XG_OK) {
        obs.outWidth = callWidth;
        obs.outHeight = callHeight;
        obs.stride = callStride;
    }

    uint64_t fp = Hash64(&obs.headerStatus, sizeof(obs.headerStatus), 0x504E4731ull);
    fp = Hash64(&obs.headerError, sizeof(obs.headerError), fp);
    fp = Hash64(&obs.decodeStatus, sizeof(obs.decodeStatus), fp);
    fp = Hash64(&obs.decodeError, sizeof(obs.decodeError), fp);
    fp = Hash64(&obs.declaredWidth, sizeof(obs.declaredWidth), fp);
    fp = Hash64(&obs.declaredHeight, sizeof(obs.declaredHeight), fp);
    if (fingerprint != nullptr) {
        *fingerprint = fp;
    }

    st->cases += 1;
    if (obs.decodeStatus == XG_OK) {
        st->engineOk += 1;
    } else {
        st->engineFail += 1;
    }
    if (!IsKnownStatus(obs.decodeStatus)) {
        st->unexpectedStatus += 1;
    }
    if (!pngCheck(obs, v) || !pngHeaderCheck(obs, v)) {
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
bool pngNegativeControl(Violation* v) {
    PngObservation base;
    base.declaredWidth = 2u;
    base.declaredHeight = 2u;
    base.allocatedBytes = 16u;
    base.outWidth = 2u;
    base.outHeight = 2u;
    base.stride = 8;

    /* 负例 A：限额拒绝却没有限额码（限额未前置）。 */
    PngObservation a = base;
    a.limitExpected = true;
    a.decodeStatus = XG_BAD_PARAM;
    a.decodeError = XG_I_DRAW_PNG_BAD_CHUNK;
    Violation hitA;
    pngCheck(a, &hitA);
    if (!hitA.hit) {
        return false;
    }
    /* 负例 B：限额拒绝前就分配了内存。 */
    PngObservation b = base;
    b.limitExpected = true;
    b.decodeStatus = XG_DRAW_IMAGE_LIMIT;
    b.decodeError = XG_I_DRAW_PNG_LIMIT;
    b.allocatedBytes = 1024u;
    Violation hitB;
    pngCheck(b, &hitB);
    if (!hitB.hit) {
        return false;
    }
    /* 负例 C：限额拒绝却改写了输出。 */
    PngObservation c = base;
    c.limitExpected = true;
    c.decodeStatus = XG_DRAW_IMAGE_LIMIT;
    c.decodeError = XG_I_DRAW_PNG_LIMIT;
    c.allocatedBytes = 0u;
    c.outputUntouched = false;
    Violation hitC;
    pngCheck(c, &hitC);
    if (!hitC.hit) {
        return false;
    }
    /* 负例 D：成功却尺寸不符。 */
    PngObservation d = base;
    d.decodeStatus = XG_OK;
    d.decodeError = XG_I_DRAW_PNG_OK;
    d.outWidth = 4u;
    Violation hitD;
    pngCheck(d, &hitD);
    if (!hitD.hit) {
        return false;
    }
    /* 负例 E：成功却行跨度过小。 */
    PngObservation e = base;
    e.decodeStatus = XG_OK;
    e.decodeError = XG_I_DRAW_PNG_OK;
    e.stride = 4;
    Violation hitE;
    pngCheck(e, &hitE);
    if (!hitE.hit) {
        return false;
    }
    /* 负例 F：诊断偏移落在文件之外。 */
    PngObservation f = base;
    f.decodeStatus = XG_DRAW_IMAGE_DECODE;
    f.decodeError = XG_I_DRAW_PNG_BAD_DATA;
    f.decodeOffset = 4096u;
    f.inputSize = 100u;
    Violation hitF;
    pngCheck(f, &hitF);
    if (!hitF.hit) {
        return false;
    }
    /* 负例 G：头部失败却解码成功。 */
    PngObservation g = base;
    g.headerStatus = XG_DRAW_IMAGE_DECODE;
    g.decodeStatus = XG_OK;
    g.decodeError = XG_I_DRAW_PNG_OK;
    Violation hitG;
    pngCheck(g, &hitG);
    if (!hitG.hit) {
        return false;
    }
    /* 负例 H：头部成功却给出零尺寸。 */
    PngObservation h = base;
    h.headerStatus = XG_OK;
    h.declaredWidth = 0u;
    Violation hitH;
    pngHeaderCheck(h, &hitH);
    if (!hitH.hit) {
        return false;
    }
    /* 正例：合法观测 ⇒ 判定不得报红。
     * ⚠ **看的是违规标志 `hit`，不是判定函数的返回值**（返回值 true = 判定
     *   **通过**；把它当"是否报红"用会把正负例判反）。 */
    PngObservation good = base;
    good.decodeStatus = XG_OK;
    good.decodeError = XG_I_DRAW_PNG_OK;
    good.headerStatus = XG_OK;
    Violation hitGood;
    (void)pngCheck(good, &hitGood);
    (void)pngHeaderCheck(good, &hitGood);
    if (hitGood.hit) {
        return false;
    }
    if (v != nullptr) {
        *v = hitA;
    }
    return true;
}

/// 在语料样本表里按名字取样本。
const corpus::Sample* FindSample(const std::vector<corpus::Sample>& samples, const char* name) {
    for (size_t i = 0; i < samples.size(); ++i) {
        if (samples[i].name == name) {
            return &samples[i];
        }
    }
    return nullptr;
}

/// 读一个语料文件（十六进制文本）。
bool ReadCorpusFile(const std::string& path, std::vector<uint8_t>* out) {
    if (out == nullptr) {
        return false;
    }
    std::FILE* fp = std::fopen(path.c_str(), "rb");
    if (fp == nullptr) {
        return false;
    }
    out->clear();
    uint8_t buffer[512];
    while (true) {
        const size_t got = std::fread(buffer, 1u, sizeof(buffer), fp);
        if (got == 0u) {
            break;
        }
        out->insert(out->end(), buffer, buffer + got);
    }
    (void)std::fclose(fp);
    return true;
}

/// 语料一致性：代码里的样本必须与落盘的 `.hex` **逐字节相同**。
bool checkCorpusOnDisk(const std::vector<corpus::Sample>& samples, const char* dirName,
                       char* report, size_t reportCap) {
    for (size_t i = 0; i < samples.size(); ++i) {
        const std::string path = std::string(XGUI_FUZZ_SEED_ROOT) + "/" + dirName + "/" +
                                 samples[i].name + ".hex";
        std::vector<uint8_t> text;
        if (!ReadCorpusFile(path, &text)) {
            (void)std::snprintf(report, reportCap, "corpusFileMissing=%s", path.c_str());
            return false;
        }
        std::vector<uint8_t> decoded;
        if (!corpus::DecodeHexText(text.data(), text.size(), &decoded)) {
            (void)std::snprintf(report, reportCap, "corpusHexBroken=%s", path.c_str());
            return false;
        }
        if (decoded != samples[i].bytes) {
            (void)std::snprintf(report, reportCap, "corpusBytesDiffer=%s", path.c_str());
            return false;
        }
    }
    return true;
}

/// 引擎级正负例：**真实引擎**上的"必须被拒 / 必须被接受"同形对。
bool pngSelfCheck(FuzzContext* ctx, char* report, size_t reportCap) {
    (void)ctx;
    const std::vector<corpus::Sample> samples = corpus::PngSamples();

    /* ⓪ **回归语料钉子**：每个样本的期望判定都必须兑现。
     *   ⚠ **png 的口径与 bundle 相同**：解码要么成功、要么失败 ⇒
     *     `kAccept` ⇒ 必须解码成功；`kReject` ⇒ **必须解码失败**
     *     （默认限额下：尺寸炸弹 ⇒ 限额码；其余 ⇒ 解码错误码）。
     */
    {
        int32_t accepted = 0;
        int32_t rejected = 0;
        for (size_t i = 0; i < samples.size(); ++i) {
            const corpus::Sample& s = samples[i];
            std::vector<uint8_t> buffer(2u * 2u * 4u, kBufferFill);
            XgI_DrawPngDiag diag;
            std::memset(&diag, 0, sizeof(diag));
            diag.error = XG_I_DRAW_PNG_OK;
            const XgStatus st = XgI_DrawPng_Decode(s.bytes.data(), s.bytes.size(), nullptr,
                                                   buffer.data(), 8, 2u, 2u, &diag);
            if (st == XG_OK) {
                accepted += 1;
                if (s.expect == corpus::Expect::kReject) {
                    (void)std::snprintf(report, reportCap, "malformedAccepted=%s", s.name.c_str());
                    return false;
                }
            } else {
                rejected += 1;
                if (s.expect == corpus::Expect::kAccept) {
                    (void)std::snprintf(report, reportCap, "legalRejected=%s status=%d err=%d",
                                        s.name.c_str(), static_cast<int>(st),
                                        static_cast<int>(diag.error));
                    return false;
                }
            }
        }
        if (accepted < 1 || rejected < 1) {
            (void)std::snprintf(report, reportCap, "corpusExpectSplit accepted=%d rejected=%d",
                                static_cast<int>(accepted), static_cast<int>(rejected));
            return false;
        }
    }

    /* ① 合法最小 PNG ⇒ 必须解码成功（2×2 ⇒ 16 字节输出）。 */
    const corpus::Sample* ok = FindSample(samples, "png_minimal_ok");
    if (ok == nullptr) {
        (void)std::snprintf(report, reportCap, "sampleMissing=png_minimal_ok");
        return false;
    }
    {
        std::vector<uint8_t> buffer(2u * 2u * 4u, kBufferFill);
        XgI_DrawPngDiag diag;
        std::memset(&diag, 0, sizeof(diag));
        const XgStatus st = XgI_DrawPng_Decode(ok->bytes.data(), ok->bytes.size(), nullptr,
                                               buffer.data(), 8, 2u, 2u, &diag);
        if (st != XG_OK || diag.error != XG_I_DRAW_PNG_OK) {
            (void)std::snprintf(report, reportCap, "validPngExpectOk got=%d err=%d",
                                static_cast<int>(st), static_cast<int>(diag.error));
            return false;
        }
    }

    /* ② "声明 1e9×1e9"的 PNG ⇒ **必须限额拒绝**（默认限额下也必须）。
     *    ⚠ 这就是"解码炸弹"的正面读数：返回限额码 ⇒ 引擎没有按声明尺寸
     *      去分配（否则会是 XG_OOM）。 */
    {
        const corpus::Sample* bomb = FindSample(samples, "png_size_bomb_1e9");
        if (bomb == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=png_size_bomb_1e9");
            return false;
        }
        XgImageInfo info;
        std::memset(&info, 0, sizeof(info));
        XgI_DrawPngDiag headerDiag;
        std::memset(&headerDiag, 0, sizeof(headerDiag));
        const XgStatus headerStatus =
            XgI_DrawPng_DecodeHeader(bomb->bytes.data(), bomb->bytes.size(), &info, &headerDiag);
        if (headerStatus != XG_OK || info.width != 1000000000u || info.height != 1000000000u) {
            (void)std::snprintf(report, reportCap, "bombHeader got=%d %ux%u",
                                static_cast<int>(headerStatus), info.width, info.height);
            return false;
        }
        uint8_t probe[4] = {kBufferFill, kBufferFill, kBufferFill, kBufferFill};
        XgI_DrawPngDiag diag;
        std::memset(&diag, 0, sizeof(diag));
        const XgStatus st = XgI_DrawPng_Decode(bomb->bytes.data(), bomb->bytes.size(), nullptr,
                                               probe, 4, 1u, 1u, &diag);
        if (st != XG_DRAW_IMAGE_LIMIT || diag.error != XG_I_DRAW_PNG_LIMIT) {
            (void)std::snprintf(report, reportCap, "bombExpectLimit got=%d err=%d off=%zu",
                                static_cast<int>(st), static_cast<int>(diag.error),
                                diag.fileOffset);
            return false;
        }
        if (probe[0] != kBufferFill) {
            (void)std::snprintf(report, reportCap, "bombWroteOutput=1");
            return false;
        }
    }

    /* ③ CRC 错 ⇒ 必须报 CRC 不符（诊断偏移落在文件内）。 */
    {
        const corpus::Sample* badCrc = FindSample(samples, "png_crc_mismatch");
        if (badCrc == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=png_crc_mismatch");
            return false;
        }
        uint8_t probe[4] = {kBufferFill, kBufferFill, kBufferFill, kBufferFill};
        XgI_DrawPngDiag diag;
        std::memset(&diag, 0, sizeof(diag));
        const XgStatus st = XgI_DrawPng_Decode(badCrc->bytes.data(), badCrc->bytes.size(), nullptr,
                                               probe, 4, 1u, 1u, &diag);
        if (st != XG_DRAW_IMAGE_DECODE || diag.error != XG_I_DRAW_PNG_CRC_MISMATCH) {
            (void)std::snprintf(report, reportCap, "crcExpectMismatch got=%d err=%d",
                                static_cast<int>(st), static_cast<int>(diag.error));
            return false;
        }
        if (diag.fileOffset > badCrc->bytes.size()) {
            (void)std::snprintf(report, reportCap, "crcOffsetOutOfFile=%zu", diag.fileOffset);
            return false;
        }
    }

    /* ④ 签名非法 ⇒ 必须报签名不符。 */
    {
        const corpus::Sample* badSig = FindSample(samples, "png_bad_signature");
        if (badSig == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=png_bad_signature");
            return false;
        }
        uint8_t probe[4] = {kBufferFill, kBufferFill, kBufferFill, kBufferFill};
        XgI_DrawPngDiag diag;
        std::memset(&diag, 0, sizeof(diag));
        const XgStatus st = XgI_DrawPng_Decode(badSig->bytes.data(), badSig->bytes.size(), nullptr,
                                               probe, 4, 1u, 1u, &diag);
        if (st != XG_DRAW_IMAGE_DECODE || diag.error != XG_I_DRAW_PNG_BAD_SIGNATURE) {
            (void)std::snprintf(report, reportCap, "sigExpectBad got=%d err=%d",
                                static_cast<int>(st), static_cast<int>(diag.error));
            return false;
        }
    }

    /* ⑤ 行滤波索引越界 ⇒ 必须解码失败（不得解出坏像素）。 */
    {
        const corpus::Sample* badFilter = FindSample(samples, "png_bad_filter_index");
        if (badFilter == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=png_bad_filter_index");
            return false;
        }
        uint8_t probe[4] = {kBufferFill, kBufferFill, kBufferFill, kBufferFill};
        XgI_DrawPngDiag diag;
        std::memset(&diag, 0, sizeof(diag));
        const XgStatus st = XgI_DrawPng_Decode(badFilter->bytes.data(), badFilter->bytes.size(),
                                               nullptr, probe, 4, 1u, 1u, &diag);
        if (st == XG_OK) {
            (void)std::snprintf(report, reportCap, "badFilterExpectFail got=Ok");
            return false;
        }
    }

    /* ⑥ 隔行参数非法 ⇒ 必须"明确不支持"（XG_UNSUPPORTED），不得当损坏。 */
    {
        const corpus::Sample* badInterlace = FindSample(samples, "png_bad_interlace");
        if (badInterlace == nullptr) {
            (void)std::snprintf(report, reportCap, "sampleMissing=png_bad_interlace");
            return false;
        }
        uint8_t probe[4] = {kBufferFill, kBufferFill, kBufferFill, kBufferFill};
        XgI_DrawPngDiag diag;
        std::memset(&diag, 0, sizeof(diag));
        const XgStatus st = XgI_DrawPng_Decode(badInterlace->bytes.data(),
                                               badInterlace->bytes.size(), nullptr, probe, 4, 1u,
                                               1u, &diag);
        if (st != XG_UNSUPPORTED || diag.error != XG_I_DRAW_PNG_UNSUPPORTED) {
            (void)std::snprintf(report, reportCap, "interlaceExpectUnsupported got=%d err=%d",
                                static_cast<int>(st), static_cast<int>(diag.error));
            return false;
        }
    }

    /* ⑦ 语料与落盘文件必须逐字节一致（语料可复现）。 */
    if (!checkCorpusOnDisk(samples, "png", report, reportCap)) {
        return false;
    }

    (void)std::snprintf(report, reportCap,
                        "valid=Ok sizeBomb=Limit(1e9x1e9) crc=CrcMismatch sig=BadSignature "
                        "filter=DecodeError interlace=Unsupported corpusOnDisk=1");
    return true;
}

/// 种子解码：hex 文本 → 原始字节。
bool pngDecodeSeed(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* payload) {
    return corpus::DecodeHexText(fileBytes, fileSize, payload);
}

/// 靶子专属变异：一半概率只翻转 **IDAT 数据区** ⇒ chunk 结构与 CRC 仍然
/// 自洽（否则会停在 CRC 检查，压根到不了 inflate）⇒ 压缩流损坏这条路径
/// 被真正走到。
bool pngMutate(std::vector<uint8_t>* payload, Rng* rng, Mutation* kind, MutationMark* mark) {
    if (payload == nullptr || rng == nullptr) {
        return false;
    }
    if (rng->below(2u) == 0u) {
        /* 找 "IDAT" 标记 ⇒ 其后 4 字节是数据区起点。 */
        static const char kIdat[4] = {'I', 'D', 'A', 'T'};
        for (size_t i = 0; i + 8u <= payload->size(); ++i) {
            if ((*payload)[i] == static_cast<uint8_t>(kIdat[0]) &&
                (*payload)[i + 1u] == static_cast<uint8_t>(kIdat[1]) &&
                (*payload)[i + 2u] == static_cast<uint8_t>(kIdat[2]) &&
                (*payload)[i + 3u] == static_cast<uint8_t>(kIdat[3])) {
                const size_t begin = i + 8u;
                if (begin < payload->size() && MutatePayloadFlip(payload, rng, begin, mark)) {
                    if (kind != nullptr) {
                        *kind = mark->kind;
                    }
                    return true;
                }
                break;
            }
        }
    }
    return Mutate(payload, rng, kind, mark);
}

/// 靶子描述。
const TargetApi kPngApi = {
    "png",                 /* name */
    "png",                 /* seedDir */
    ".hex",                 /* seedSuffix */
    &pngDecodeSeed,        /* decodeSeed */
    &pngRun,               /* run */
    &pngMutate,            /* mutate */
    &pngNegativeControl,   /* negativeControl */
    &pngSelfCheck,         /* selfCheck */
};

}  // namespace

const TargetApi* PngTarget() {
    return &kPngApi;
}

#if defined(XGUI_FUZZ_LIBFUZZER)
/* libFuzzer 入口（clang + -fsanitize=fuzzer 构建时生效）。
 * ⚠ 本机构无 clang ⇒ 该路径**只交付代码**，未经实跑验证。 */
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    FuzzContext& ctx = LibFuzzerContext();
    CaseStats stats;
    Violation violation;
    uint64_t fingerprint = 0u;
    pngRun(&ctx, data, size, &stats, &violation, &fingerprint);
    if (violation.hit) {
        std::fprintf(stderr, "[XGUI-FUZZ] violation code=%s note=%s\n", violation.code,
                     violation.note);
        std::abort();
    }
    return 0;
}
#endif

}  // namespace fuzz
