/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPluginAbi.cpp
 *  模块:   tests（单元测试） / app/pluginabi（插件 ABI 对账）
 *  职责:   App/PluginAbi.h 2 个导出的四象限对账、元数据矛盾、结构范围、
 *          指令集档位、能力位与失败契约断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **结论与失败分离**：对账的四种结果（相等 / minor 更小 / major 不同 / minor
 *      更大）都是**裁决结论**⇒ `XgPluginAbi_Verify()` 在这四条路径上**恒返回
 *      `XG_OK`**，判定落在 `verdict.rejectReason` ⇒ 断言必须打在结论上，而不是
 *      打在返回值上（否则"永远返回 OK"会把拒绝路径测成"通过"）。
 *
 *      **每条拒绝都有专门原因码**：版本不兼容 / 次版本过大 / 元数据自相矛盾 /
 *      结构过小 / 档位未知 / 档位超限 / 能力位缺失 —— 原因码是契约的一部分
 *      （同一类失败必须是同一个码），因此断言**逐个**比对原因码与可读文本。
 *
 *      **失败不写出参**：参数非法时裁决结构必须保持调用方原样 ⇒ 用**哨兵值**
 *      （`0xA5`）填充后逐字段比对，而不是只断言返回码。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/plugin、app/pluginabi
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 6 议题二：通用插件 ABI 的对账行为测试）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

#include "XGUI/App/Plugin.h"
#include "XGUI/App/PluginAbi.h"
#include "XGUI/Core/Status.h"

namespace {

/// 宿主 ABI 版本（真实版本号；插件报同一个值 ⇒ 允许）。
constexpr uint32_t kHostAbi = static_cast<uint32_t>(XGUI_ABI_VERSION);

/// 造一个 ABI 版本（高 16 位 major / 低 16 位 minor）。
constexpr uint32_t makeAbi(uint32_t major, uint32_t minor) {
    return (major << 16) | minor;
}

/// 造一份插件元数据（`structSize` 可显式给错 ⇒ 覆盖范围判定的两条路径）。
XgPluginAbiInfo makeInfo(uint32_t abiVersion, uint32_t archLevel, uint32_t structSize) {
    XgPluginAbiInfo info = {};
    info.structSize = structSize;
    info.abiVersion = abiVersion;
    info.archLevel = archLevel;
    info.flags = 0u;
    return info;
}

/// 造一份插件描述。
XgPluginDesc makeDesc(uint32_t abiVersion, uint32_t requiredCaps, uint32_t providedCaps) {
    XgPluginDesc desc = {};
    desc.abiVersion = abiVersion;
    desc.name = "TestPluginAbi";
    desc.version = "1.0.0";
    desc.author = nullptr;
    desc.requiredCaps = requiredCaps;
    desc.providedCaps = providedCaps;
    return desc;
}

/// 造一份"尾部新增"的元数据（**测试专用局部结构体**；公共面布局不动）。
/// ⚠ 生产方把结构加长 ⇒ 宿主**只读** `[0, sizeof(XgPluginAbiInfo))`，尾部忽略。
struct ExtendedInfo {
    XgPluginAbiInfo base;  ///< 与公共面逐字节同构的前缀
    uint32_t       tail;   ///< 生产方新增的尾部字段（宿主不得读）
};

}  // namespace

/* ── 版本对账四象限（19 篇 §2.2）────────────────────────────────────────── */

XG_TEST(AppPluginAbi, VersionExactlyEqualAllowed) {
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(host, static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginDesc desc = makeDesc(host, 0u, 0u);
    XgPluginAbiVerdict verdict = {};
    /* 对账结论不是失败 ⇒ 返回值恒为 XG_OK。 */
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_NONE);
    CHECK_EQ(verdict.pluginAbiVersion, host);
    CHECK_EQ(verdict.hostAbiVersion, host);
    CHECK_EQ(verdict.missingCaps, 0u);
}

XG_TEST(AppPluginAbi, VersionMinorOlderAllowed) {
    /* 插件 major 相同、minor 更小 ⇒ 允许（向后兼容：C ABI 只增不改）。 */
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(makeAbi(1u, 4u), static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginDesc desc = makeDesc(makeAbi(1u, 4u), 0u, 0u);
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_NONE);
    CHECK_EQ(verdict.pluginAbiVersion, makeAbi(1u, 4u));
}

XG_TEST(AppPluginAbi, VersionMajorMismatchRejected) {
    /* 插件 major 不同 ⇒ 拒绝（ABI 主版本不兼容）。 */
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(makeAbi(2u, 5u), static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginDesc desc = makeDesc(makeAbi(2u, 5u), 0u, 0u);
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_VERSION_INCOMPATIBLE);
    /* 拒绝原因码 ⇒ 必须有**专属**的可读文本（"主版本"与"次版本"不得混）。 */
    const char* text = XgPluginAbi_Explain(verdict.rejectReason);
    CHECK(text != nullptr);
    CHECK(strstr(text, "主版本") != nullptr);
}

XG_TEST(AppPluginAbi, VersionMinorNewerRejected) {
    /* 插件 minor 更大 ⇒ 拒绝（插件要用更新的宿主 API；强加载会崩在无关时刻）。 */
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(makeAbi(1u, 6u), static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginDesc desc = makeDesc(makeAbi(1u, 6u), 0u, 0u);
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_VERSION_TOO_NEW);
    const char* text = XgPluginAbi_Explain(verdict.rejectReason);
    CHECK(text != nullptr);
    CHECK(strstr(text, "次版本") != nullptr);
    /* 两类版本拒绝的文本必须不同（否则诊断会给出误导性的同一句话）。 */
    CHECK(strcmp(XgPluginAbi_Explain(XG_PLUGIN_REJECT_VERSION_INCOMPATIBLE),
                 XgPluginAbi_Explain(XG_PLUGIN_REJECT_VERSION_TOO_NEW)) != 0);
}

/* ── 元数据自相矛盾（两处版本必须一致）───────────────────────────────────── */

XG_TEST(AppPluginAbi, MetadataConflictRejected) {
    /* 数据符号里的版本与 `XgPluginDesc.abiVersion` 不一致 ⇒ 拒绝（不"取其一相信"）。 */
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(makeAbi(1u, 5u), static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginDesc desc = makeDesc(makeAbi(1u, 4u), 0u, 0u);
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_METADATA_CONFLICT);
    const char* text = XgPluginAbi_Explain(verdict.rejectReason);
    CHECK(text != nullptr);
    CHECK(strstr(text, "元数据") != nullptr);
    /* 正例对照：两处一致 ⇒ 不报元数据矛盾。 */
    XgPluginDesc sameDesc = makeDesc(makeAbi(1u, 5u), 0u, 0u);
    XgPluginAbiVerdict okVerdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &sameDesc,
                                &okVerdict),
             XG_OK);
    CHECK_EQ(okVerdict.rejectReason, XG_PLUGIN_REJECT_NONE);
}

/* ── structSize 范围判定（Q6）───────────────────────────────────────────── */

XG_TEST(AppPluginAbi, StructSizeLargerIgnoresTail) {
    /* 生产方结构更长 ⇒ 尾部是它新增的字段 ⇒ 宿主忽略尾部并成功。 */
    const uint32_t host = makeAbi(1u, 5u);
    ExtendedInfo ext = {};
    ext.base = makeInfo(host, static_cast<uint32_t>(XG_ARCH_PORTABLE),
                        static_cast<uint32_t>(sizeof(ExtendedInfo)));
    ext.tail = 0xDEADBEEFu;
    XgPluginDesc desc = makeDesc(host, 0u, 0u);
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &ext.base, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_NONE);
    /* 宿主只认识前缀那几个字段 ⇒ 尾部不得渗进结论。 */
    CHECK_EQ(verdict.pluginAbiVersion, host);
    CHECK_EQ(verdict.archLevel, static_cast<uint32_t>(XG_ARCH_PORTABLE));
    CHECK(verdict.pluginAbiVersion != 0xDEADBEEFu);
}

XG_TEST(AppPluginAbi, StructSizeSmallerRejected) {
    /* 生产方结构更短 ⇒ 宿主读不到自己已知的字段 ⇒ 拒收。 */
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(host, static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)) - 4u);
    XgPluginDesc desc = makeDesc(host, 0u, 0u);
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_STRUCT_TOO_SMALL);
    /* 零长度更不行（连 structSize 都不可信）。 */
    XgPluginAbiInfo zero = makeInfo(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u);
    XgPluginAbiVerdict zeroVerdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &zero, &desc,
                                &zeroVerdict),
             XG_OK);
    CHECK_EQ(zeroVerdict.rejectReason, XG_PLUGIN_REJECT_STRUCT_TOO_SMALL);
}

/* ── 指令集档位（Q7：未知等级 = 拒绝）────────────────────────────────────── */

XG_TEST(AppPluginAbi, ArchUnknownRejected) {
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginDesc desc = makeDesc(host, 0u, 0u);
    /* 档位为"未知" ⇒ 拒绝（不猜）。 */
    XgPluginAbiInfo unknown = makeInfo(host, static_cast<uint32_t>(XG_ARCH_UNKNOWN),
                                       static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &unknown, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_ARCH_UNKNOWN);
    /* 域外档位同样是"未知" ⇒ 拒绝。 */
    XgPluginAbiInfo outOfRange = makeInfo(host, 999u,
                                          static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginAbiVerdict outVerdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &outOfRange,
                                &desc, &outVerdict),
             XG_OK);
    CHECK_EQ(outVerdict.rejectReason, XG_PLUGIN_REJECT_ARCH_UNKNOWN);
}

XG_TEST(AppPluginAbi, ArchAboveHostRejected) {
    /* 插件要求的档位高于宿主支持的档位 ⇒ 拒绝（做不到 ⇒ 明确拒绝，不伪成功）。 */
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(host, static_cast<uint32_t>(XG_ARCH_EXTENDED),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginDesc desc = makeDesc(host, 0u, 0u);
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_BASELINE), 0u, &info, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_ARCH_UNSUPPORTED);
    const char* text = XgPluginAbi_Explain(verdict.rejectReason);
    CHECK(text != nullptr);
    CHECK(strstr(text, "档位") != nullptr);
    /* 正例对照：宿主档位够高 ⇒ 允许。 */
    XgPluginAbiVerdict okVerdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_EXTENDED), 0u, &info, &desc,
                                &okVerdict),
             XG_OK);
    CHECK_EQ(okVerdict.rejectReason, XG_PLUGIN_REJECT_NONE);
}

/* ── 能力位（宿主缺位 ⇒ 拒绝）───────────────────────────────────────────── */

XG_TEST(AppPluginAbi, CapabilityMissingRejected) {
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(host, static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginDesc desc = makeDesc(host, 0x4u, 0u);
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0x1u, &info, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_CAPABILITY_MISSING);
    CHECK_EQ(verdict.missingCaps, 0x4u);
    CHECK_EQ(verdict.requiredCaps, 0x4u);
    /* 正例对照：宿主提供该位 ⇒ 允许。 */
    XgPluginAbiVerdict okVerdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0x5u, &info, &desc,
                                &okVerdict),
             XG_OK);
    CHECK_EQ(okVerdict.rejectReason, XG_PLUGIN_REJECT_NONE);
    CHECK_EQ(okVerdict.missingCaps, 0u);
}

/* ── 扩展点能力位：bit N = 扩展点 N（Q4，**无映射表**）────────────────────── */

XG_TEST(AppPluginAbi, ExtensionCapBitsMatchExtensionPoints) {
    /* 前提：冻结面的扩展点枚举值（bit N = 扩展点 N 的"无映射表"依据）。 */
    CHECK_EQ(XG_EXTENSION_POINT_PLATFORM, 0);
    CHECK_EQ(XG_EXTENSION_POINT_TEXT_SHAPING, 1);
    CHECK_EQ(XG_EXTENSION_POINT_IMAGE_DECODER, 2);
    CHECK_EQ(XG_EXTENSION_POINT_THEME, 3);
    CHECK_EQ(XG_EXTENSION_POINT_A11Y_BRIDGE, 4);
    CHECK_EQ(XG_EXTENSION_POINT_LAYOUT_MGR, 5);
    CHECK_EQ(XG_EXTENSION_POINT_COUNT, 6);

    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(host, static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    /* 逐个扩展点：声明"提供扩展点 N" ⇒ 结论里的扩展点位恰为 bit N。 */
    for (uint32_t point = 0u; point < static_cast<uint32_t>(XG_EXTENSION_POINT_COUNT); ++point) {
        const XgPluginDesc desc = makeDesc(host, 0u, 1u << point);
        XgPluginAbiVerdict verdict = {};
        CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &desc,
                                    &verdict),
                 XG_OK);
        CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_NONE);
        CHECK_EQ(verdict.providedExtensions, 1u << point);
    }
    /* bit 6..15 是别的插件能力位 ⇒ **不是**扩展点位（不得混进扩展点掩码）。 */
    const XgPluginDesc other = makeDesc(host, 0u, 1u << 6);
    XgPluginAbiVerdict otherVerdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &other,
                                &otherVerdict),
             XG_OK);
    CHECK_EQ(otherVerdict.providedExtensions, 0u);
    /* 多扩展点同时声明 ⇒ 位掩码逐位对应（bit 0 与 bit 5）。 */
    const XgPluginDesc multi = makeDesc(host, 0u, (1u << 0) | (1u << 5));
    XgPluginAbiVerdict multiVerdict = {};
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &multi,
                                &multiVerdict),
             XG_OK);
    CHECK_EQ(multiVerdict.providedExtensions, 0x21u);
}

/* ── 失败契约：失败不写出参（哨兵值逐字段比对）───────────────────────────── */

XG_TEST(AppPluginAbi, FailureDoesNotWriteOutParam) {
    const uint32_t host = makeAbi(1u, 5u);
    XgPluginAbiInfo info = makeInfo(host, static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginDesc desc = makeDesc(host, 0u, 0u);
    XgPluginAbiVerdict verdict = {};

    /* 失败路径一：宿主档位不是已知档位 ⇒ 参数错误 ⇒ **裁决结构不被写**。 */
    memset(&verdict, 0xA5, sizeof(verdict));
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_UNKNOWN), 0u, &info, &desc,
                                &verdict),
             XG_BAD_PARAM);
    CHECK_EQ(verdict.structSize, 0xA5A5A5A5u);
    CHECK_EQ(verdict.rejectReason, 0xA5A5A5A5u);
    CHECK_EQ(verdict.pluginAbiVersion, 0xA5A5A5A5u);
    CHECK_EQ(verdict.missingCaps, 0xA5A5A5A5u);

    /* 失败路径二：两个版本来源都为空 ⇒ 无从对账 ⇒ 同样不写。 */
    memset(&verdict, 0xA5, sizeof(verdict));
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, nullptr, nullptr,
                                &verdict),
             XG_BAD_PARAM);
    CHECK_EQ(verdict.rejectReason, 0xA5A5A5A5u);

    /* 失败路径三：裁决指针为空 ⇒ 参数错误（不得崩）。 */
    CHECK_EQ(XgPluginAbi_Verify(host, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &desc,
                                nullptr),
             XG_BAD_PARAM);
}

/* ── 拒绝原因文本：每个原因都有专属可读文本 ──────────────────────────────── */

XG_TEST(AppPluginAbi, ExplainCoversEveryReason) {
    for (uint32_t reason = 0u; reason < static_cast<uint32_t>(XG_PLUGIN_REJECT_COUNT); ++reason) {
        const char* text = XgPluginAbi_Explain(reason);
        CHECK(text != nullptr);
        CHECK(text[0] != '\0');
    }
    /* 域外原因 ⇒ 哨兵文本（**恒非 NULL**，不返回空指针）。 */
    const char* unknown = XgPluginAbi_Explain(static_cast<uint32_t>(XG_PLUGIN_REJECT_COUNT) + 100u);
    CHECK(unknown != nullptr);
    CHECK(unknown[0] != '\0');
    /* 允许与拒绝的文本必须不同。 */
    CHECK(strcmp(XgPluginAbi_Explain(XG_PLUGIN_REJECT_NONE),
                 XgPluginAbi_Explain(XG_PLUGIN_REJECT_POLICY)) != 0);
}

/* ── 真实宿主版本：报同样版本的插件必须被允许 ────────────────────────────── */

XG_TEST(AppPluginAbi, RealHostVersionPluginAllowed) {
    /* 宿主真实 ABI 版本（`XGUI_ABI_VERSION`）与插件一致 ⇒ 允许（不许误拒）。 */
    XgPluginAbiInfo info = makeInfo(kHostAbi, static_cast<uint32_t>(XG_ARCH_PORTABLE),
                                    static_cast<uint32_t>(sizeof(XgPluginAbiInfo)));
    XgPluginDesc desc = makeDesc(kHostAbi, 0u, 0u);
    XgPluginAbiVerdict verdict = {};
    CHECK_EQ(XgPluginAbi_Verify(kHostAbi, static_cast<uint32_t>(XG_ARCH_PORTABLE), 0u, &info, &desc,
                                &verdict),
             XG_OK);
    CHECK_EQ(verdict.rejectReason, XG_PLUGIN_REJECT_NONE);
    CHECK_EQ(verdict.pluginAbiVersion, kHostAbi);
    CHECK_EQ(verdict.hostAbiVersion, kHostAbi);
    /* 裁决结构自带长度（范围判定的载体）。 */
    CHECK_EQ(verdict.structSize, static_cast<uint32_t>(sizeof(XgPluginAbiVerdict)));
}
