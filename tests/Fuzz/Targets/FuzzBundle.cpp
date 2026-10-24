/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzBundle.cpp
 *  模块:   tests（模糊测试） / targets（资源包靶子）
 *  职责:   L9 资源包的模糊靶子：种子·变异·不变量判定·合成对照·引擎级正负例
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **为什么补这个靶子**：`include/XGUI/App/Resource.h` 的盒式头**明写**
 *      「资源包是不可信输入：资源包可能来自网络或用户目录，其内容**不得**被
 *      信任。故资源包解析必须受 12 篇 §2 的**限额**约束，且**限额检查必须在
 *      分配之前**——先按声明尺寸分配再检查是无效防护」。⇒ 这是一份**公共头
 *      已经承诺、却没有任何 fuzz 靶子兑现**的安全契约（批次 7-B 实测确认：
 *      批次 7-A 交付后 `tests/Fuzz/Targets/` 只有 7 个靶子，无资源包）。
 *
 *      **走公共面（不白盒）**：公共面 `XgResource_Open(path, out)` 是**按路径**
 *      打开的（要碰文件系统）⇒ 靶子把载荷写进**工作目录下的固定文件名**再打开。
 *      ⚠ 层内的 `parseBundle()` 在**匿名命名空间**里（内部链接、不可链接）⇒
 *      白盒打不通（实测踩中：链接期 `undefined reference`）⇒ 只能走公共面。
 *      ⇒ 覆盖面因此**更宽**：打开 → 挂载 → 查找 → 两段式读回 → 卸载 → 关闭
 *      **整条公共链路**都在靶子里。
 *
 *      **不变量（可观测）**：
 *        B1 状态码必须在公共面登记过；
 *        B2 **失败 ⇒ 出参句柄不得被写**（失败不写出参 ⇒ 调用方拿不到半写状态）；
 *        B3 **声明越限 ⇒ 必须返回限额码 `XG_OVERFLOW`**（不是"内容损坏"码）
 *           ——限额样本刻意不带载荷 ⇒ 若引擎改成"先校验载荷再判限额"，判定会
 *           从限额码变成损坏码 ⇒ 报红 ⇒ 这条同时证明**限额检查在读载荷之前**；
 *        B4 成功 ⇒ 出参句柄非空、挂载成功、卸载与关闭都成功；
 *        B5 成功 ⇒ 挂载后**查得到**第一条目，且**种类**与声明一致；
 *        B6 成功 ⇒ `XgResource_ReadBytes` 的**两段式口径**正确（查询报
 *           "载荷字节数 + 1"含结尾 NUL；读回长度 == 载荷字节数；内容逐字节
 *           一致且以 NUL 结尾）——⚠ 口径反了会**越界 1 字节**（层内注释明载）；
 *        B7 卸载后 ⇒ 查不到（卸载语义生效，条目是 borrowed 不是 owned）；
 *        B8 **路径越限 ⇒ 必须被拒**（`XG_APP_MAX_PATH_BYTES` 之上限）——
 *           ⚠ 这是**第四类限额**（前三条是条目数/条目字节/总字节）⇒ 它同样
 *           必须在"读载荷之前"拒绝；**越限却被打开成功** ⇒ 报红。
 *------------------------------------------------------------------------------
 *  依赖:   Targets/FuzzTarget.h、Common/FuzzCorpus.h、xgui（公共头）
 *  导出:   BundleTarget()
 *  不变量: 见上（B1–B8）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（资源包靶子 + 限额前置自证 + 回归语料钉子）
 *      2026-10-24  rev2  **第四类限额（路径长度）接线**：`kMaxPathBytes` 原为
 *                    **死声明**（clang 的 `-Wunused-const-variable` 在 C++ 下
 *                    才报 ⇒ gcc 构型看不见）⇒ 按其余三条限额的同形把它接进
 *                    判定（B8）⇒ 断言数只增不减。
 *============================================================================*/
#include "Targets/FuzzTarget.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "Common/FuzzCorpus.h"
#include "XGUI/App/Resource.h"
#include "XGUI/Core/Status.h"

namespace fuzz {
namespace {

/// 语料根目录（构建期注入；可用 `--seeds=` 覆盖）。
#ifndef XGUI_FUZZ_SEED_ROOT
#define XGUI_FUZZ_SEED_ROOT "."
#endif

/// 工作文件名（**固定** ⇒ 报告可逐字节比对；报告里**只出现 basename**）。
constexpr const char* kWorkFileName = "xgui_fuzz_bundle_case.bundle";

/// 资源包魔数（与层内 `XG_APP_BUNDLE_MAGIC` 同形；独立写死 ⇒ 不引层内宏）。
constexpr const char* kBundleMagic = "XGUIBUNDLE1";

/// 条目数上限（与层内 `XG_APP_MAX_BUNDLE_ENTRIES` 同形）。
constexpr uint64_t kMaxEntries = 4096u;

/// 单条目字节数上限（与层内 `XG_APP_MAX_ENTRY_BYTES` 同形）。
constexpr uint64_t kMaxEntryBytes = 1024u * 1024u;

/// 资源包总字节上限（与层内 `XG_APP_MAX_BUNDLE_BYTES` 同形）。
constexpr uint64_t kMaxBundleBytes = 16u * 1024u * 1024u;

/// 资源路径上限（与层内 `XG_APP_MAX_PATH_BYTES` 同形）。
constexpr uint64_t kMaxPathBytes = 1024u;

/// 资源包靶子的观测（引擎读回的事实）。
struct BundleObservation {
    XgStatus openStatus = XG_OK;      ///< `XgResource_Open` 返回码
    bool handleWritten = false;       ///< 出参句柄是否被写过
    XgStatus mountStatus = XG_OK;     ///< `XgResource_Mount` 返回码
    bool mounted = false;             ///< 是否挂载成功
    bool found = false;               ///< 挂载期间 `XgResource_Find` 是否命中
    bool foundAfterUnmount = false;   ///< 卸载**之后**再查是否命中（必须**不**命中）
    uint32_t foundKind = 0u;          ///< 命中条目的种类
    XgStatus queryStatus = XG_OK;     ///< `XgResource_ReadBytes` 两段式查询返回码
    int32_t queryLen = -1;            ///< 两段式查询报的需求字节数
    XgStatus readStatus = XG_OK;      ///< `XgResource_ReadBytes` 读回返回码
    int32_t readLen = -1;             ///< 读回的实际长度（不含结尾 NUL）
    bool readContentOk = false;       ///< 读回内容是否与文件里的载荷逐字节一致
    bool readNulOk = false;           ///< 读回内容是否以 NUL 结尾
    XgStatus unmountStatus = XG_OK;   ///< `XgResource_Unmount` 返回码
    XgStatus closeStatus = XG_OK;     ///< `XgResource_Close` 返回码
    /* ── 判据用的输入派生量（**不进语义指纹**） ── */
    bool countLimitExpected = false;  ///< 声明条目数越限 ⇒ 期望限额码
    bool bytesLimitExpected = false;  ///< 某条目声明字节数越限 ⇒ 期望限额码
    bool fileLimitExpected = false;   ///< 文件本身超总字节上限 ⇒ 期望限额码
    bool pathLimitExpected = false;   ///< 资源路径越限 ⇒ 期望被拒（B8）
    uint64_t declaredCount = 0u;      ///< 声明的条目数
    bool hasFirstEntry = false;       ///< 是否有第一条目可查
    uint32_t firstKind = 0u;          ///< 第一条目的声明种类
    uint64_t firstPayloadBytes = 0u;  ///< 第一条目的载荷字节数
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

/// 资源包文本的**独立扫描器**（只读头部与每条目的声明字段）。
///
/// @note 它与引擎的解析器是**两份独立实现** ⇒ 互为差分判据：扫描器说
///       "声明越限"而引擎没给限额码 ⇒ 是引擎坏了，不是扫描器坏了。
struct BundleEntryView {
    std::string path;            ///< 资源路径
    uint32_t kind = 0u;          ///< 种类
    uint64_t declaredBytes = 0u; ///< 声明的字节数
    size_t payloadOffset = 0u;   ///< 载荷在文件里的起点
};

/// 扫描结果。
struct BundleScan {
    bool magicOk = false;            ///< 魔数是否匹配
    bool countParsed = false;         ///< 条目数是否解析成功
    uint64_t declaredCount = 0u;      ///< 声明的条目数
    bool countLimitExpected = false;  ///< 声明条目数越限
    bool bytesLimitExpected = false;  ///< 某条目声明字节数越限
    bool pathLimitExpected = false;   ///< 资源路径越限（第四类限额）
    std::vector<BundleEntryView> entries;  ///< 扫到的条目
};

/// 读一行（不含换行）；末行没有换行 ⇒ 失败。
bool ReadLine(const uint8_t* data, size_t size, size_t* pos, std::string* out) {
    if (data == nullptr || out == nullptr || pos == nullptr) {
        return false;
    }
    if (*pos >= size) {
        return false;
    }
    const size_t start = *pos;
    while (*pos < size && data[*pos] != '\n') {
        *pos += 1u;
    }
    if (*pos >= size) {
        return false;  /* 末行没有换行 ⇒ 结构损坏 */
    }
    out->assign(reinterpret_cast<const char*>(data + start), *pos - start);
    *pos += 1u;
    return true;
}

/// 解析十进制无符号数（不接受符号、不接受空串、不溢出）。
bool ReadDecimal(const std::string& line, uint64_t* out) {
    if (out == nullptr || line.empty() || line.size() > 20u) {
        return false;
    }
    uint64_t value = 0u;
    for (size_t i = 0u; i < line.size(); ++i) {
        const char c = line[i];
        if (c < '0' || c > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        value = value * 10u + digit;
    }
    *out = value;
    return true;
}

/// 扫描资源包文本。
BundleScan ScanBundle(const uint8_t* data, size_t size) {
    BundleScan s;
    size_t pos = 0u;
    std::string line;
    if (!ReadLine(data, size, &pos, &line)) {
        return s;
    }
    s.magicOk = (line == kBundleMagic);
    if (!s.magicOk) {
        return s;
    }
    if (!ReadLine(data, size, &pos, &line)) {
        return s;
    }
    if (!ReadDecimal(line, &s.declaredCount)) {
        return s;
    }
    s.countParsed = true;
    if (s.declaredCount > kMaxEntries) {
        s.countLimitExpected = true;
        return s;
    }
    for (uint64_t i = 0u; i < s.declaredCount; ++i) {
        BundleEntryView view;
        std::string kindLine;
        std::string bytesLine;
        if (!ReadLine(data, size, &pos, &view.path)) {
            break;
        }
        if (view.path.size() > kMaxPathBytes) {
            /* ⚠ **第四类限额：资源路径越限**（与层内 `XG_APP_MAX_PATH_BYTES`
             *   同形）⇒ 引擎必须在"读载荷之前"就拒绝**整个包** ⇒ 这里直接停
             *   （不再往下走），与条目数/条目字节两条限额同形。 */
            s.pathLimitExpected = true;
            return s;
        }
        if (!ReadLine(data, size, &pos, &kindLine)) {
            break;
        }
        if (!ReadLine(data, size, &pos, &bytesLine)) {
            break;
        }
        uint64_t kind = 0u;
        if (!ReadDecimal(kindLine, &kind) || kind > 0xFFFFFFFFull) {
            break;
        }
        uint64_t bytes = 0u;
        if (!ReadDecimal(bytesLine, &bytes)) {
            break;
        }
        view.kind = static_cast<uint32_t>(kind);
        view.declaredBytes = bytes;
        if (bytes > kMaxEntryBytes) {
            /* ⚠ 限额样本**不带载荷** ⇒ 引擎必须在"读载荷之前"就拒绝 ⇒
             *   这里直接停（不再往下走）。 */
            s.bytesLimitExpected = true;
            return s;
        }
        if (pos + bytes + 1u > size) {
            break;  /* 载荷不在文件里 ⇒ 结构损坏 */
        }
        view.payloadOffset = pos;
        s.entries.push_back(view);
        pos += static_cast<size_t>(bytes);
        if (pos >= size || data[pos] != '\n') {
            break;
        }
        pos += 1u;
    }
    return s;
}

/// 判定：资源包的不变量（**纯函数** ⇒ 可被伪造观测证伪）。
bool bundleCheck(const BundleObservation& o, Violation* v) {
    /* B1：状态码必须已登记。 */
    if (!IsKnownStatus(o.openStatus)) {
        report(v, "BUNDLE_UNKNOWN_STATUS", "引擎返回了公共面未登记的状态码",
               static_cast<int64_t>(o.openStatus));
        return false;
    }
    /* B2：**失败 ⇒ 出参不得被写**（失败不写出参）。 */
    if (o.openStatus != XG_OK) {
        if (o.handleWritten) {
            report(v, "BUNDLE_WROTE_OUT_ON_FAIL", "打开失败却写了出参句柄（半写状态）", 0);
            return false;
        }
        /* B3：声明越限 ⇒ 必须返回**限额码**（不是"内容损坏"码）。
         * ⚠ 这条放在失败分支里判：它判的是"引擎给了**别的**码"这件事。 */
        if (o.countLimitExpected || o.bytesLimitExpected || o.fileLimitExpected) {
            if (o.openStatus != XG_OVERFLOW) {
                report(v, "BUNDLE_LIMIT_NOT_ENFORCED",
                       "声明越限却没有被限额拒绝（限额未前置）",
                       static_cast<int64_t>(o.openStatus));
                return false;
            }
        }
        return true;
    }
    /* B8：**路径越限 ⇒ 必须被拒**（第四类限额：资源路径长度）。
     * ⚠ 走到这里说明打开**成功**了 ⇒ 若载荷里的路径越限（`kMaxPathBytes`
     *   之上），说明这第四类限额**没有前置** ⇒ 报红。
     * ⚠ 判据只要求"越限 ⇒ 绝不能被打开成功"，**不**要求特定错误码：层内目前
     *   对"路径超长"给的是"内容损坏"码（`XG_APP_IO_OPEN_FAILED`），而公共头
     *   `include/XGUI/App/Resource.h` 的 `@retval` 写的是"超出限额 ⇒
     *   `XG_OVERFLOW`" ⇒ **该码不一致属层内缺陷（`src/App`，不在本靶子路权
     *   内）** ⇒ 已登记待裁；此处只钉"越限 ⇒ 不得被接受"这条**可判**的不变量
     *   ⇒ 既不放宽判据，也不越权改层内行为。 */
    if (o.pathLimitExpected) {
        report(v, "BUNDLE_PATH_LIMIT_NOT_ENFORCED",
               "资源路径越限却打开成功（第四类限额未前置）", 0);
        return false;
    }
    /* ── 成功分支 ── */
    if (!o.handleWritten) {
        report(v, "BUNDLE_NO_OUT_ON_OK", "打开成功却没写出参句柄", 0);
        return false;
    }
    /* B4：挂载 / 卸载 / 关闭都必须成功。 */
    if (o.mountStatus != XG_OK || !o.mounted) {
        report(v, "BUNDLE_MOUNT_FAILED", "打开成功却挂载失败",
               static_cast<int64_t>(o.mountStatus));
        return false;
    }
    if (o.unmountStatus != XG_OK) {
        report(v, "BUNDLE_UNMOUNT_FAILED", "卸载失败",
               static_cast<int64_t>(o.unmountStatus));
        return false;
    }
    if (o.closeStatus != XG_OK) {
        report(v, "BUNDLE_CLOSE_FAILED", "关闭失败（仍处于挂载状态？）",
               static_cast<int64_t>(o.closeStatus));
        return false;
    }
    if (!o.hasFirstEntry) {
        return true;  /* 空包：没有可查的条目 ⇒ 查找类判据不适用 */
    }
    /* B5：挂载后查得到，且种类一致。 */
    if (!o.found) {
        report(v, "BUNDLE_NOT_FOUND", "挂载成功后却查不到条目", 0);
        return false;
    }
    if (o.foundKind != o.firstKind) {
        report(v, "BUNDLE_KIND_MISMATCH", "查到的种类与包内声明的种类不符",
               static_cast<int64_t>(o.foundKind) * 1000000ll +
                   static_cast<int64_t>(o.firstKind));
        return false;
    }
    /* B6：两段式读回口径（需求 = 载荷 + 1；实际长度 = 载荷；内容逐字节一致）。 */
    if (o.queryStatus != XG_OK) {
        report(v, "BUNDLE_QUERY_FAILED", "两段式查询失败",
               static_cast<int64_t>(o.queryStatus));
        return false;
    }
    if (static_cast<uint64_t>(o.queryLen) != o.firstPayloadBytes + 1u) {
        report(v, "BUNDLE_QUERY_LEN_WRONG", "两段式查询报的需求字节数不等于载荷字节数 + 1",
               static_cast<int64_t>(o.queryLen) * 1000000ll +
                   static_cast<int64_t>(o.firstPayloadBytes));
        return false;
    }
    if (o.readStatus != XG_OK) {
        report(v, "BUNDLE_READ_FAILED", "读回失败",
               static_cast<int64_t>(o.readStatus));
        return false;
    }
    if (static_cast<uint64_t>(o.readLen) != o.firstPayloadBytes) {
        report(v, "BUNDLE_READ_LEN_WRONG", "读回的实际长度不等于载荷字节数",
               static_cast<int64_t>(o.readLen) * 1000000ll +
                   static_cast<int64_t>(o.firstPayloadBytes));
        return false;
    }
    if (!o.readContentOk) {
        report(v, "BUNDLE_READ_CONTENT_DIFF", "读回的内容与包里的载荷不一致", 0);
        return false;
    }
    if (!o.readNulOk) {
        report(v, "BUNDLE_READ_NO_NUL", "读回的内容没有以 NUL 结尾", 0);
        return false;
    }
    /* B7：卸载之后 ⇒ 查不到（条目是 borrowed，随包卸载失效）。 */
    if (o.foundAfterUnmount) {
        report(v, "BUNDLE_STILL_FOUND_AFTER_UNMOUNT", "卸载之后竟然还能查到条目", 0);
        return false;
    }
    return true;
}

/// 把载荷写进工作目录下的固定文件名。
bool WriteWorkFile(const FuzzContext* ctx, const uint8_t* data, size_t size) {
    if (ctx == nullptr) {
        return false;
    }
    const std::string path = ctx->workDir + "/" + kWorkFileName;
    std::FILE* fp = std::fopen(path.c_str(), "wb");
    if (fp == nullptr) {
        return false;
    }
    bool ok = true;
    if (size > 0u) {
        ok = (std::fwrite(data, 1u, size, fp) == size);
    }
    (void)std::fclose(fp);
    return ok;
}

/// 删掉工作文件。
void RemoveWorkFile(const FuzzContext* ctx) {
    if (ctx == nullptr) {
        return;
    }
    const std::string path = ctx->workDir + "/" + kWorkFileName;
    (void)std::remove(path.c_str());
}

/// 种子解码：资源包载荷就是文件字节本身（`XGUIBUNDLE1` 是**文本**格式）。
bool bundleDecodeSeed(const uint8_t* fileBytes, size_t fileSize, std::vector<uint8_t>* payload) {
    if (payload == nullptr) {
        return false;
    }
    /* ⚠ **空文件是合法的对抗样本**（"连魔数行都读不出来"那条路径）⇒
     *   `fileBytes` 为空时允许是 nullptr（空容器的 `data()` 可能是 nullptr）。 */
    if (fileBytes == nullptr && fileSize > 0u) {
        return false;
    }
    payload->clear();
    if (fileSize > 0u) {
        payload->assign(fileBytes, fileBytes + fileSize);
    }
    return true;
}

/// 执行一个资源包样本（走**公共面**全链路）。
void bundleRun(FuzzContext* ctx, const uint8_t* payload, size_t size, CaseStats* st, Violation* v,
               uint64_t* fingerprint) {
    BundleObservation obs;
    const BundleScan scan = ScanBundle(payload, size);
    obs.countLimitExpected = scan.countLimitExpected;
    obs.bytesLimitExpected = scan.bytesLimitExpected;
    obs.fileLimitExpected = (static_cast<uint64_t>(size) > kMaxBundleBytes);
    obs.pathLimitExpected = scan.pathLimitExpected;
    obs.declaredCount = scan.declaredCount;
    if (!scan.entries.empty()) {
        obs.hasFirstEntry = true;
        obs.firstKind = scan.entries[0].kind;
        obs.firstPayloadBytes = scan.entries[0].declaredBytes;
    }

    /* 工作文件写不出来 ⇒ 报告成违规（**不许静默跳过**：那会让这个靶子
     * 在只读环境里"假绿"）。 */
    if (!WriteWorkFile(ctx, payload, size)) {
        report(v, "BUNDLE_WORKFILE_FAILED", "工作文件写不出来（工作目录不可写？）", 0);
        st->cases += 1;
        st->violations += 1;
        if (fingerprint != nullptr) {
            *fingerprint = 0u;
        }
        return;
    }

    const std::string path = ctx->workDir + "/" + kWorkFileName;

    /* ① 打开：出参**先置成哨兵** ⇒ 失败时必须原封不动（失败不写出参）。 */
    XgResourceBundle bundle = XG_HANDLE_NULL;
    const XgStatus openStatus = XgResource_Open(path.c_str(), &bundle);
    obs.openStatus = openStatus;
    obs.handleWritten = !XgHandle_IsNull(bundle);

    if (openStatus == XG_OK) {
        /* ② 挂载。 */
        obs.mountStatus = XgResource_Mount(bundle);
        obs.mounted = (obs.mountStatus == XG_OK);
        if (obs.mounted && obs.hasFirstEntry) {
            /* ③ 查找（借用视图）。 */
            XgResourceKind kind = XG_RESOURCE_UNKNOWN;
            const void* found = XgResource_Find(scan.entries[0].path.c_str(), &kind);
            obs.found = (found != nullptr);
            obs.foundKind = static_cast<uint32_t>(kind);
            /* ④ 两段式读回。 */
            int32_t need = -1;
            obs.queryStatus = XgResource_ReadBytes(scan.entries[0].path.c_str(), nullptr, 0, &need);
            obs.queryLen = need;
            if (obs.queryStatus == XG_OK && need > 0) {
                std::vector<uint8_t> buffer(static_cast<size_t>(need), 0xCDu);
                int32_t got = -1;
                obs.readStatus =
                    XgResource_ReadBytes(scan.entries[0].path.c_str(), buffer.data(), need, &got);
                obs.readLen = got;
                if (obs.readStatus == XG_OK && got >= 0 &&
                    static_cast<size_t>(got) <= obs.firstPayloadBytes) {
                    const size_t payloadBytes = static_cast<size_t>(got);
                    obs.readNulOk = (buffer[payloadBytes] == 0u);
                    if (scan.entries[0].payloadOffset + payloadBytes <= size) {
                        obs.readContentOk =
                            (std::memcmp(buffer.data(), payload + scan.entries[0].payloadOffset,
                                         payloadBytes) == 0);
                    }
                }
            }
        }
        /* ⑤ 卸载 ⇒ 查不到（条目是 borrowed 不是 owned）。 */
        obs.unmountStatus = XgResource_Unmount(bundle);
        if (obs.unmountStatus == XG_OK && obs.hasFirstEntry) {
            XgResourceKind kind = XG_RESOURCE_UNKNOWN;
            obs.foundAfterUnmount =
                (XgResource_Find(scan.entries[0].path.c_str(), &kind) != nullptr);
        }
        /* ⑥ 关闭。 */
        obs.closeStatus = XgResource_Close(bundle);
    }
    RemoveWorkFile(ctx);

    /* 语义指纹：**只含引擎观测量**（不含"声明条目数/限额期望"这类输入派生的量）。 */
    uint64_t fp = Hash64(&obs.openStatus, sizeof(obs.openStatus), 0x424E4431ull);
    fp = Hash64(&obs.handleWritten, sizeof(obs.handleWritten), fp);
    fp = Hash64(&obs.mountStatus, sizeof(obs.mountStatus), fp);
    fp = Hash64(&obs.mounted, sizeof(obs.mounted), fp);
    fp = Hash64(&obs.found, sizeof(obs.found), fp);
    fp = Hash64(&obs.foundAfterUnmount, sizeof(obs.foundAfterUnmount), fp);
    fp = Hash64(&obs.foundKind, sizeof(obs.foundKind), fp);
    fp = Hash64(&obs.queryStatus, sizeof(obs.queryStatus), fp);
    fp = Hash64(&obs.queryLen, sizeof(obs.queryLen), fp);
    fp = Hash64(&obs.readStatus, sizeof(obs.readStatus), fp);
    fp = Hash64(&obs.readLen, sizeof(obs.readLen), fp);
    fp = Hash64(&obs.readContentOk, sizeof(obs.readContentOk), fp);
    fp = Hash64(&obs.readNulOk, sizeof(obs.readNulOk), fp);
    fp = Hash64(&obs.unmountStatus, sizeof(obs.unmountStatus), fp);
    fp = Hash64(&obs.closeStatus, sizeof(obs.closeStatus), fp);
    if (fingerprint != nullptr) {
        *fingerprint = fp;
    }

    st->cases += 1;
    if (obs.openStatus == XG_OK) {
        st->engineOk += 1;
    } else {
        st->engineFail += 1;
    }
    if (!IsKnownStatus(obs.openStatus)) {
        st->unexpectedStatus += 1;
    }
    if (!bundleCheck(obs, v)) {
        st->violations += 1;
        if (v != nullptr) {
            char hex[64];
            FormatHex(payload, size, 16u, hex, sizeof(hex));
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
bool bundleNegativeControl(Violation* v) {
    BundleObservation base;
    base.openStatus = XG_OK;
    base.handleWritten = true;
    base.mountStatus = XG_OK;
    base.mounted = true;
    base.unmountStatus = XG_OK;
    base.closeStatus = XG_OK;
    base.hasFirstEntry = true;
    base.firstKind = 6u;
    base.firstPayloadBytes = 5u;
    base.queryStatus = XG_OK;
    base.queryLen = 6;
    base.readStatus = XG_OK;
    base.readLen = 5;
    base.readContentOk = true;
    base.readNulOk = true;
    base.found = true;
    base.foundKind = 6u;

    /* 负例 A：声明条目数越限却没给限额码。 */
    BundleObservation a = base;
    a.openStatus = XG_APP_IO_OPEN_FAILED;
    a.handleWritten = false;
    a.countLimitExpected = true;
    Violation hitA;
    bundleCheck(a, &hitA);
    if (!hitA.hit) {
        return false;
    }
    /* 负例 B：声明字节数越限却没给限额码。 */
    BundleObservation b = base;
    b.openStatus = XG_APP_IO_OPEN_FAILED;
    b.handleWritten = false;
    b.bytesLimitExpected = true;
    Violation hitB;
    bundleCheck(b, &hitB);
    if (!hitB.hit) {
        return false;
    }
    /* 负例 C：文件超总字节上限却没给限额码。 */
    BundleObservation c = base;
    c.openStatus = XG_APP_IO_OPEN_FAILED;
    c.handleWritten = false;
    c.fileLimitExpected = true;
    Violation hitC;
    bundleCheck(c, &hitC);
    if (!hitC.hit) {
        return false;
    }
    /* 负例 D：失败却写了出参句柄。 */
    BundleObservation d = base;
    d.openStatus = XG_APP_IO_OPEN_FAILED;
    d.handleWritten = true;
    Violation hitD;
    bundleCheck(d, &hitD);
    if (!hitD.hit) {
        return false;
    }
    /* 负例 E：成功却挂载失败。 */
    BundleObservation e = base;
    e.mountStatus = XG_IN_USE;
    e.mounted = false;
    Violation hitE;
    bundleCheck(e, &hitE);
    if (!hitE.hit) {
        return false;
    }
    /* 负例 F：成功却卸载失败。 */
    BundleObservation f = base;
    f.unmountStatus = XG_NOT_FOUND;
    Violation hitF;
    bundleCheck(f, &hitF);
    if (!hitF.hit) {
        return false;
    }
    /* 负例 G：成功却关闭失败。 */
    BundleObservation g = base;
    g.closeStatus = XG_IN_USE;
    Violation hitG;
    bundleCheck(g, &hitG);
    if (!hitG.hit) {
        return false;
    }
    /* 负例 H：成功却查不到条目。 */
    BundleObservation h = base;
    h.found = false;
    Violation hitH;
    bundleCheck(h, &hitH);
    if (!hitH.hit) {
        return false;
    }
    /* 负例 I：成功却种类不符。 */
    BundleObservation i = base;
    i.foundKind = 1u;
    Violation hitI;
    bundleCheck(i, &hitI);
    if (!hitI.hit) {
        return false;
    }
    /* 负例 J：两段式查询报的需求字节数不对（少算结尾 NUL ⇒ 越界 1 字节）。 */
    BundleObservation j = base;
    j.queryLen = 5;
    Violation hitJ;
    bundleCheck(j, &hitJ);
    if (!hitJ.hit) {
        return false;
    }
    /* 负例 K：读回的实际长度不对。 */
    BundleObservation k = base;
    k.readLen = 4;
    Violation hitK;
    bundleCheck(k, &hitK);
    if (!hitK.hit) {
        return false;
    }
    /* 负例 L：读回内容不一致。 */
    BundleObservation l = base;
    l.readContentOk = false;
    Violation hitL;
    bundleCheck(l, &hitL);
    if (!hitL.hit) {
        return false;
    }
    /* 负例 M：读回内容没有以 NUL 结尾。 */
    BundleObservation m = base;
    m.readNulOk = false;
    Violation hitM;
    bundleCheck(m, &hitM);
    if (!hitM.hit) {
        return false;
    }
    /* 负例 N：成功却没写出参句柄。 */
    BundleObservation n = base;
    n.handleWritten = false;
    Violation hitN;
    bundleCheck(n, &hitN);
    if (!hitN.hit) {
        return false;
    }
    /* 负例 O：卸载之后竟然还能查到条目。 */
    BundleObservation o = base;
    o.foundAfterUnmount = true;
    Violation hitO;
    bundleCheck(o, &hitO);
    if (!hitO.hit) {
        return false;
    }
    /* 正例：合法观测 ⇒ 判定不得报红。
     * ⚠ **看的是违规标志 `hit`，不是判定函数的返回值**（返回值 true = 判定
     *   **通过**；把它当"是否报红"用会把正负例判反）。 */
    BundleObservation good = base;
    Violation hitGood;
    (void)bundleCheck(good, &hitGood);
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

/// 读一个语料文件（**原始字节**；资源包语料是文本，不做 hex 解码）。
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

/// 语料一致性：代码里的样本必须与落盘的语料**逐字节相同**。
bool checkCorpusOnDisk(const std::vector<corpus::Sample>& samples, const char* dirName,
                       char* report, size_t reportCap) {
    for (size_t i = 0; i < samples.size(); ++i) {
        const std::string path =
            std::string(XGUI_FUZZ_SEED_ROOT) + "/" + dirName + "/" + samples[i].name + ".txt";
        std::vector<uint8_t> onDisk;
        if (!ReadCorpusFile(path, &onDisk)) {
            (void)std::snprintf(report, reportCap, "corpusFileMissing=%s", path.c_str());
            return false;
        }
        if (onDisk != samples[i].bytes) {
            (void)std::snprintf(report, reportCap, "corpusBytesDiffer=%s", path.c_str());
            return false;
        }
    }
    return true;
}

/// 引擎级正负例：在**真实引擎**上跑"同形"的一对样本。
bool bundleSelfCheck(FuzzContext* ctx, char* report, size_t reportCap) {
    char note[192];
    note[0] = '\0';

    /* ① 回归语料钉子：**每个样本的期望判定都必须兑现**
     *    （合法输入必须被接受 **且** 畸形输入必须被拒 ⇒ 两向）。 */
    const std::vector<corpus::Sample> samples = corpus::BundleSamples();
    int32_t accepted = 0;
    int32_t rejected = 0;
    for (size_t i = 0; i < samples.size(); ++i) {
        const corpus::Sample& s = samples[i];
        if (!WriteWorkFile(ctx, s.bytes.data(), s.bytes.size())) {
            (void)std::snprintf(report, reportCap, "workFileFailed=%s", s.name.c_str());
            return false;
        }
        const std::string path = ctx->workDir + "/" + kWorkFileName;
        XgResourceBundle bundle = XG_HANDLE_NULL;
        const XgStatus st = XgResource_Open(path.c_str(), &bundle);
        const bool ok = (st == XG_OK);
        if (ok) {
            accepted += 1;
            if (s.expect == corpus::Expect::kReject) {
                (void)std::snprintf(report, reportCap, "malformedAccepted=%s", s.name.c_str());
                RemoveWorkFile(ctx);
                return false;
            }
            (void)XgResource_Mount(bundle);
            (void)XgResource_Unmount(bundle);
            (void)XgResource_Close(bundle);
        } else {
            rejected += 1;
            if (s.expect == corpus::Expect::kAccept) {
                (void)std::snprintf(report, reportCap, "legalRejected=%s status=%d",
                                    s.name.c_str(), static_cast<int>(st));
                RemoveWorkFile(ctx);
                return false;
            }
            /* 失败 ⇒ 出参不得被写。 */
            if (!XgHandle_IsNull(bundle)) {
                (void)std::snprintf(report, reportCap, "outWrittenOnFail=%s", s.name.c_str());
                RemoveWorkFile(ctx);
                return false;
            }
        }
        RemoveWorkFile(ctx);
    }

    /* ② 边界对：条目数**恰好等于**上限 ⇒ 不得给限额码；越限 ⇒ 必须给限额码。 */
    {
        const corpus::Sample* atLimit = FindSample(samples, "bundle_count_at_limit");
        const corpus::Sample* overLimit = FindSample(samples, "bundle_count_over_limit");
        if (atLimit == nullptr || overLimit == nullptr) {
            (void)std::snprintf(report, reportCap, "corpusMissing=countBoundary");
            return false;
        }
        XgStatus s1 = XG_OK;
        XgStatus s2 = XG_OK;
        if (!WriteWorkFile(ctx, atLimit->bytes.data(), atLimit->bytes.size()) ||
            !WriteWorkFile(ctx, overLimit->bytes.data(), overLimit->bytes.size())) {
            (void)std::snprintf(report, reportCap, "workFileFailed=countBoundary");
            return false;
        }
        const std::string path = ctx->workDir + "/" + kWorkFileName;
        XgResourceBundle b1 = XG_HANDLE_NULL;
        XgResourceBundle b2 = XG_HANDLE_NULL;
        if (!WriteWorkFile(ctx, atLimit->bytes.data(), atLimit->bytes.size())) {
            (void)std::snprintf(report, reportCap, "workFileFailed=countBoundaryAt");
            return false;
        }
        s1 = XgResource_Open(path.c_str(), &b1);
        if (!WriteWorkFile(ctx, overLimit->bytes.data(), overLimit->bytes.size())) {
            (void)std::snprintf(report, reportCap, "workFileFailed=countBoundaryOver");
            return false;
        }
        s2 = XgResource_Open(path.c_str(), &b2);
        if (s1 != XG_APP_IO_OPEN_FAILED || s2 != XG_OVERFLOW) {
            (void)std::snprintf(report, reportCap, "countBoundary at=%d over=%d",
                                static_cast<int>(s1), static_cast<int>(s2));
            RemoveWorkFile(ctx);
            return false;
        }
        RemoveWorkFile(ctx);
    }

    /* ③ 边界对：单条目字节数**恰好等于**上限 ⇒ 不得给限额码；越限 ⇒ 必须给。 */
    {
        const corpus::Sample* atLimit = FindSample(samples, "bundle_entry_bytes_at_limit");
        const corpus::Sample* overLimit = FindSample(samples, "bundle_entry_bytes_over_limit");
        if (atLimit == nullptr || overLimit == nullptr) {
            (void)std::snprintf(report, reportCap, "corpusMissing=bytesBoundary");
            return false;
        }
        const std::string path = ctx->workDir + "/" + kWorkFileName;
        XgResourceBundle b1 = XG_HANDLE_NULL;
        XgResourceBundle b2 = XG_HANDLE_NULL;
        if (!WriteWorkFile(ctx, atLimit->bytes.data(), atLimit->bytes.size())) {
            (void)std::snprintf(report, reportCap, "workFileFailed=bytesBoundaryAt");
            return false;
        }
        const XgStatus s1 = XgResource_Open(path.c_str(), &b1);
        if (!WriteWorkFile(ctx, overLimit->bytes.data(), overLimit->bytes.size())) {
            (void)std::snprintf(report, reportCap, "workFileFailed=bytesBoundaryOver");
            return false;
        }
        const XgStatus s2 = XgResource_Open(path.c_str(), &b2);
        if (s1 != XG_APP_IO_OPEN_FAILED || s2 != XG_OVERFLOW) {
            (void)std::snprintf(report, reportCap, "bytesBoundary at=%d over=%d",
                                static_cast<int>(s1), static_cast<int>(s2));
            RemoveWorkFile(ctx);
            return false;
        }
        RemoveWorkFile(ctx);
    }

    /* ④ 文件总字节上限：17 MiB 的文件必须被限额拒绝（**分配之前**）。 */
    {
        std::vector<uint8_t> big(static_cast<size_t>(kMaxBundleBytes) + 1u, 'x');
        const std::string path = ctx->workDir + "/" + kWorkFileName;
        XgResourceBundle b = XG_HANDLE_NULL;
        if (!WriteWorkFile(ctx, big.data(), big.size())) {
            (void)std::snprintf(report, reportCap, "workFileFailed=fileSizeLimit");
            return false;
        }
        const XgStatus st = XgResource_Open(path.c_str(), &b);
        RemoveWorkFile(ctx);
        if (st != XG_OVERFLOW) {
            (void)std::snprintf(report, reportCap, "fileSizeLimit status=%d", static_cast<int>(st));
            return false;
        }
    }

    /* ⑦ **空文件**：0 字节的包必须被拒（"连魔数行都读不出来"）。
     *   ⚠ 它**不在语料里**（0 字节种子无从变异 ⇒ 驱动层会报变异未生效）
     *   ⇒ 这里**现造**一份空文件来覆盖这条路径。 */
    {
        const std::string path = ctx->workDir + "/" + kWorkFileName;
        XgResourceBundle b = XG_HANDLE_NULL;
        if (!WriteWorkFile(ctx, nullptr, 0u)) {
            (void)std::snprintf(report, reportCap, "workFileFailed=emptyFile");
            return false;
        }
        const XgStatus st = XgResource_Open(path.c_str(), &b);
        RemoveWorkFile(ctx);
        if (st != XG_APP_IO_OPEN_FAILED || !XgHandle_IsNull(b)) {
            (void)std::snprintf(report, reportCap, "emptyFile status=%d", static_cast<int>(st));
            return false;
        }
    }

    /* ⑤ 独立扫描器与引擎的**差分**：限额样本必须被扫描器也判成"越限"
     *    （否则差分判据本身坏了 ⇒ B3 就是空的）。 */
    {
        const corpus::Sample* overLimit = FindSample(samples, "bundle_count_over_limit");
        const corpus::Sample* bytesOver = FindSample(samples, "bundle_entry_bytes_over_limit");
        if (overLimit == nullptr || bytesOver == nullptr) {
            (void)std::snprintf(report, reportCap, "corpusMissing=scanDiff");
            return false;
        }
        const BundleScan s1 = ScanBundle(overLimit->bytes.data(), overLimit->bytes.size());
        const BundleScan s2 = ScanBundle(bytesOver->bytes.data(), bytesOver->bytes.size());
        if (!s1.countLimitExpected || !s2.bytesLimitExpected) {
            (void)std::snprintf(report, reportCap, "scannerMissedLimit count=%d bytes=%d",
                                s1.countLimitExpected ? 1 : 0, s2.bytesLimitExpected ? 1 : 0);
            return false;
        }
    }

    /* ⑥ 语料落盘一致性（代码现造 ⇒ 与落盘逐字节相同）。 */
    if (!checkCorpusOnDisk(samples, "bundle", note, sizeof(note))) {
        (void)std::snprintf(report, reportCap, "%s", note);
        return false;
    }

    (void)std::snprintf(report, reportCap,
                        "accepted=%d rejected=%d countBoundary=Ok bytesBoundary=Ok "
                        "fileSizeLimit=Overflow emptyFile=Rejected scanDiff=Ok corpusOnDisk=1",
                        static_cast<int>(accepted), static_cast<int>(rejected));
    return true;
}

/// 靶子专属变异：翻转**最后一条**目的载荷里的一个比特（保头 ⇒ 结构仍合法 ⇒
/// 打开仍成功 ⇒ "读回内容逐字节一致"这条不变量被真正走到）。
///
/// @note ⚠ **必须兜底**：驱动层把"变异没生效"当**失败**报 ⇒ 样本里没有载荷
///       时必须回落到通用变异（与 `FuzzPng.cpp` 的 `pngMutate` 同口径）。
bool bundleMutate(std::vector<uint8_t>* payload, Rng* rng, Mutation* kind, MutationMark* mark) {
    if (payload == nullptr || rng == nullptr || mark == nullptr) {
        return false;
    }
    const BundleScan scan = ScanBundle(payload->data(), payload->size());
    if (!scan.entries.empty()) {
        const BundleEntryView& view = scan.entries.back();
        if (view.declaredBytes > 0u) {
            const size_t begin = view.payloadOffset;
            if (begin < payload->size() && MutatePayloadFlip(payload, rng, begin, mark)) {
                if (kind != nullptr) {
                    *kind = mark->kind;
                }
                return true;
            }
        }
    }
    return Mutate(payload, rng, kind, mark);
}

/// 靶子描述。
const TargetApi kBundleApi = {
    "bundle",               /* name */
    "bundle",               /* seedDir */
    ".txt",                 /* seedSuffix */
    &bundleDecodeSeed,      /* decodeSeed */
    &bundleRun,             /* run */
    &bundleMutate,          /* mutate */
    &bundleNegativeControl, /* negativeControl */
    &bundleSelfCheck,       /* selfCheck */
};

}  // namespace

const TargetApi* BundleTarget() {
    return &kBundleApi;
}

#if defined(XGUI_FUZZ_LIBFUZZER)
/* libFuzzer 入口（clang + -fsanitize=fuzzer 构建时生效）。
 * ⚠ 本机构无 clang ⇒ 该路径**只交付代码**，未经实跑验证。 */
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    FuzzContext& ctx = LibFuzzerContext();
    CaseStats stats;
    Violation violation;
    uint64_t fingerprint = 0u;
    bundleRun(&ctx, data, size, &stats, &violation, &fingerprint);
    if (violation.hit) {
        std::fprintf(stderr, "[XGUI-FUZZ] violation code=%s note=%s\n", violation.code,
                     violation.note);
        std::abort();
    }
    return 0;
}
#endif

}  // namespace fuzz
