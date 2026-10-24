/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestAppE0OutParam.cpp
 *  模块:   tests（单元测试） / app（L9 应用层）/ E0 失败契约
 *  职责:   L9「失败不写出参（E0 通则）」的契约钉子测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      本文件钉住 **E0 通则**（AGENTS §3.2 / 01 篇 §6）：**普通失败必须不写出参**
 *      —— 失败时出参**逐字节**保持调用方传入的原样。判据是「逐字节未变」，**不是**
 *      「出参等于某个默认值」：后者正是缺陷本身的形态（把出参置空来冒充"不写出参"）
 *      ⇒ 用它当判据会让**缺陷自己满足判据**（AGENTS §3.3）
 *      ⇒ 判据必须用出参的**原始字节**与调用前逐字节 memcmp 比对。
 *
 *      **覆盖的入口**：`XgI_Resource_FindTranslation`（层内导出）—— 翻译条目查找。
 *      ⚠ 扫描器把这里的 `*text` / `*bytes` 记成"失败路径上的写"，**但逐码复核
 *      证明那是假阳性**：那两行写在 `result = XG_OK` 同一基本块内，失败码取不到
 *      `result`（`result` 在写之前就被置成 XG_OK）。本次仍把"成功才交出"改成
 *      **结构保证**（命中先落本地变量，确认命中后才交出）⇒ 失败路径**结构上**不可能
 *      写出参，不再依赖对控制流的推理。本文件的负例在**基线上就是绿的** ⇒ 这正是
 *      假阳性的证据（判据不是恒真，但也不是新造出来的红）。
 *
 *      **每个用例都是"负例 ＋ 同形正例"**：负例断言失败后出参逐字节未变；正例用同一
 *      入口、同一参数形状走成功路径并断言**出参确实被写了**。正例是判据的**鉴别力
 *      证明** —— 没有它，"出参未变"可能只是因为函数压根不写（恒真）。哨兵值刻意
 *      **不等于**缺陷会写的值（否则"未变"恒真 ⇒ 判据无牙）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（app 层公共头 ＋ app/internal 白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-E0-2B：应用层 1 处的 E0 契约钉子 ＋ 逐字节量具自检）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <string>

#if defined(_WIN32)
#  include <process.h>
#else
#  include <unistd.h>
#endif

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppStore.h"
#include "App/Internal/AppTypes.h"

#include "XGUI/App/Resource.h"
#include "XGUI/Core/Status.h"

namespace {

/// 出参快照：保存出参的**原始字节**（不复制结构体 ⇒ 逐字节精确）。
template <typename T>
class OutSnapshot {
public:
    explicit OutSnapshot(const T& value) { memcpy(bytes_, &value, sizeof(T)); }
    /// 失败后调用：出参是否与调用前**逐字节相同**。
    bool unchanged(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) == 0;
    }
    /// 成功路径后调用：出参是否与调用前**逐字节不同**（证明"确实被写了"）。
    bool changed(const T& value) const {
        unsigned char now[sizeof(T)];
        memcpy(now, &value, sizeof(T));
        return memcmp(bytes_, now, sizeof(T)) != 0;
    }

private:
    unsigned char bytes_[sizeof(T)];
};

/* ── 哨兵值（**必须不是**缺陷实现会写的那个值） ─────────────────────────── */

/// `*bytes` 的哨兵（缺陷实现会写真实字节数，这里取一个不可能的字节数）。
const uint32_t kBytesSentinel = 0x5A5A5A5Au;

/// `*text` 的哨兵（**非空**假指针：缺陷实现会写指向包内的真实指针或空）。
const char kTextSentinelObject = 'x';

/// 本进程 ID（临时包文件名按进程唯一 ⇒ 并发条目互不覆盖）。
long ProcessId() {
#if defined(_WIN32)
    return static_cast<long>(_getpid());
#else
    return static_cast<long>(::getpid());
#endif
}

/// 临时包文件名（**每进程唯一**；落在当前工作目录，用例结束即删）。
const std::string& bundleFileName() {
    static const std::string name =
        std::string("xgui_e0_app_bundle_") + std::to_string(ProcessId()) + ".bin";
    return name;
}

const char* const kBundleFile = bundleFileName().c_str();

/// 造一份包内容（文本化格式，见 src/App/Resource.cpp 的文件头）。
std::string buildBundle(const std::string& entryPath, uint32_t kind, const std::string& payload) {
    std::string out = "XGUIBUNDLE1\n";
    out += "1\n";
    out += entryPath;
    out += "\n";
    out += std::to_string(kind);
    out += "\n";
    out += std::to_string(payload.size());
    out += "\n";
    out += payload;
    out += "\n";
    return out;
}

/// 把内容写成文件。
bool writeFile(const std::string& content) {
    FILE* fp = fopen(kBundleFile, "wb");
    if (fp == nullptr) {
        return false;
    }
    const size_t written = fwrite(content.data(), 1u, content.size(), fp);
    fclose(fp);
    return written == content.size();
}

/// 删掉临时文件。
void removeFile() {
    std::remove(kBundleFile);
}

/// 复位 L9 进程级状态（用例之间必须隔离）。
void resetApp() {
    XgI_App_ResetAll();
}

/// 挂一份带语言限定的文本包（"locale/en/strings.txt" ⇒ "greeting=hello"）。
bool mountLocaleBundle(XgResourceBundle* bundle) {
    resetApp();
    if (!writeFile(buildBundle("locale/en/strings.txt", XG_RESOURCE_TEXT, "greeting=hello\n"))) {
        return false;
    }
    if (XgResource_Open(kBundleFile, bundle) != XG_OK) {
        return false;
    }
    return XgResource_Mount(*bundle) == XG_OK;
}

}  // namespace

/* ── XgI_Resource_FindTranslation ───────────────────────────────────────── */

XG_TEST(AppE0, FindTranslationKeepsOutParamsWhenKeyMissing) {
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK(mountLocaleBundle(&bundle));

    /* 负例：键不存在 ⇒ XG_NOT_FOUND ⇒ **不写** `*text` / `*bytes`。 */
    const char* text = &kTextSentinelObject;
    uint32_t bytes = kBytesSentinel;
    const OutSnapshot<const char*> snapText(text);
    const OutSnapshot<uint32_t> snapBytes(bytes);
    CHECK_EQ(XgI_Resource_FindTranslation("en", "no-such-key", &text, &bytes),
             static_cast<long long>(XG_NOT_FOUND));
    CHECK(snapText.unchanged(text));   /* 指针逐字节未变 */
    CHECK(snapBytes.unchanged(bytes));  /* 字节数逐字节未变 */
    CHECK(text == &kTextSentinelObject);
    CHECK_EQ(bytes, static_cast<long long>(kBytesSentinel));

    CHECK_EQ(XgResource_Unmount(bundle), static_cast<long long>(XG_OK));
    CHECK_EQ(XgResource_Close(bundle), static_cast<long long>(XG_OK));
    removeFile();
    resetApp();
}

XG_TEST(AppE0, FindTranslationWritesOutParamsOnSuccess) {
    XgResourceBundle bundle = XG_HANDLE_NULL;
    CHECK(mountLocaleBundle(&bundle));

    /* 同形正例：键命中 ⇒ 成功路径**确实写出**文本指针与字节数。 */
    const char* text = &kTextSentinelObject;
    uint32_t bytes = kBytesSentinel;
    const OutSnapshot<const char*> snapText(text);
    const OutSnapshot<uint32_t> snapBytes(bytes);
    CHECK_EQ(XgI_Resource_FindTranslation("en", "greeting", &text, &bytes),
             static_cast<long long>(XG_OK));
    CHECK(snapText.changed(text));   /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK(snapBytes.changed(bytes));  /* 出参被写了 ⇒ 判据不是恒真 */
    CHECK(text != &kTextSentinelObject);
    CHECK(text != nullptr);
    CHECK_EQ(bytes, 5u);  /* "hello" 的字节数 */
    if (text != nullptr) {
        /* ⚠ 命中文本是**包内借用视图**：值后面紧跟的是行尾 '\n'（**不是** NUL）
           ⇒ 只能按 `bytes` 长度比对，不能用 strcmp（那会把行尾读进来）。 */
        CHECK(memcmp(text, "hello", 5u) == 0);
    }

    CHECK_EQ(XgResource_Unmount(bundle), static_cast<long long>(XG_OK));
    CHECK_EQ(XgResource_Close(bundle), static_cast<long long>(XG_OK));
    removeFile();
    resetApp();
}

/* ── 量具自检：逐字节比对本身必须能分辨"写了 / 没写" ────────────────────── */

XG_TEST(AppE0, ByteCompareDetectsChange) {
    /* ★ 没有这一条，"出参未变"可能只是**量具恒真**（比对器坏了也判绿）⇒
     *   这里对**已改**的缓冲区做一次比对，必须报告"变了" ⇒ 量具有鉴别力。 */
    uint32_t scalar = kBytesSentinel;
    const OutSnapshot<uint32_t> snapScalar(scalar);
    CHECK(snapScalar.unchanged(scalar));   /* 没动 ⇒ 报"未变" */
    CHECK(!snapScalar.changed(scalar));    /* 没动 ⇒ 不得报"变了" */
    scalar = 0u;                           /* 改成缺陷实现可能写的那个值 */
    CHECK(!snapScalar.unchanged(scalar));  /* 动了 ⇒ 必须报"变了" */
    CHECK(snapScalar.changed(scalar));

    const char* pointer = &kTextSentinelObject;
    const OutSnapshot<const char*> snapPointer(pointer);
    CHECK(snapPointer.unchanged(pointer));
    pointer = nullptr;                     /* 改成缺陷实现可能写的那个值 */
    CHECK(!snapPointer.unchanged(pointer));
    CHECK(snapPointer.changed(pointer));
}
