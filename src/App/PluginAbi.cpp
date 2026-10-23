/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   PluginAbi.cpp
 *  模块:   app（L9 应用与扩展） / plugin（插件 ABI 对账）
 *  职责:   App/PluginAbi.h 全部导出：插件 ABI 版本对账裁决与拒绝原因文本
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **对账结论与失败分离**：版本对账的四种结果（相等 / minor 更小 / major 不同 /
 *      minor 更大）都是**裁决结论**而不是"调用出错"⇒ 对账路径**恒返回 `XG_OK`**，
 *      结论落在裁决结构里（19 篇 §2.3.3 第 3 条）⇒ 诊断与控制流不混。
 *
 *      **范围判定而非精确相等**：跨边界结构体按 `structSize` **范围**判定——生产方
 *      声明的长度更大 ⇒ 尾部是它新增的字段、宿主**不读**；更小 ⇒ 宿主读不到自己
 *      已知的字段 ⇒ 拒收（19 篇 §2.3.1 Q6：跨位宽下精确相等会误拒）。
 *
 *      **扩展点能力位不维护映射表**：`providedCaps` 的 bit N（N < 扩展点总数）就是
 *      扩展点 N ⇒ 实现侧只做一次掩码（`providedCaps & 掩码`），**没有**任何
 *      "枚举 ↔ 枚举"的转换表（19 篇 §2.3.1 Q4：映射表会漂移）。
 *------------------------------------------------------------------------------
 *  依赖:   app/pluginabi、app/plugin、core/status
 *  导出:   XgPluginAbi_Verify、XgPluginAbi_Explain
 *  不变量: 对账路径恒返回 XG_OK；参数非法时裁决结构**不被写**；未知指令集档位一律拒绝；
 *          扩展点能力位 bit N 与扩展点 N 一一对应
 *  线程:   immutable（纯函数，无状态）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-23  rev1  初版（批次 6 议题二：通用插件 ABI 的对账实现——19 篇 §2.3
 *                    裁定落地：唯一格式 + 双符号 + 复用冻结类型）
 *============================================================================*/
#include "XGUI/App/PluginAbi.h"

#include "XGUI/App/Plugin.h"
#include "XGUI/Core/Status.h"

namespace {

/// ABI 版本的主版本（高 16 位）。
constexpr uint32_t abiMajor(uint32_t version) {
    return (version >> 16) & 0xFFFFu;
}

/// ABI 版本的次版本（低 16 位）。
constexpr uint32_t abiMinor(uint32_t version) {
    return version & 0xFFFFu;
}

/// 宿主已知字段的最小字节数：生产方声明的结构比它还小 ⇒ 宿主读不到自己已知的字段
/// ⇒ 拒收（19 篇 §2.3.1 Q6 的"更小 ⇒ 拒收"）。
constexpr uint32_t kAbiInfoMinBytes = static_cast<uint32_t>(sizeof(XgPluginAbiInfo));

/// 扩展点能力位占用的位数（bit 0..5，与 `XgExtensionPoint` 值域一一对应）。
constexpr uint32_t kExtensionCapBits = static_cast<uint32_t>(XG_EXTENSION_POINT_COUNT);

/// 扩展点能力位掩码（**无映射表**：bit N 直接就是扩展点 N）。
constexpr uint32_t kExtensionCapMask = (1u << kExtensionCapBits) - 1u;

/// 未知档位（宿主不接受"宿主自己都说不清支持到哪一档"的对账）。
constexpr uint32_t kArchUnknown = static_cast<uint32_t>(XG_ARCH_UNKNOWN);

/// 档位总数（超出它即为"未知等级" ⇒ 拒绝）。
constexpr uint32_t kArchCount = static_cast<uint32_t>(XG_ARCH_COUNT);

// 拒绝原因（以 uint32_t 承载：枚举的底层类型由实现决定，跨编译器不保证一致）。
constexpr uint32_t kRejectNone = static_cast<uint32_t>(XG_PLUGIN_REJECT_NONE);
constexpr uint32_t kRejectVersionIncompatible =
    static_cast<uint32_t>(XG_PLUGIN_REJECT_VERSION_INCOMPATIBLE);
constexpr uint32_t kRejectVersionTooNew = static_cast<uint32_t>(XG_PLUGIN_REJECT_VERSION_TOO_NEW);
constexpr uint32_t kRejectMetadataConflict = static_cast<uint32_t>(XG_PLUGIN_REJECT_METADATA_CONFLICT);
constexpr uint32_t kRejectStructTooSmall = static_cast<uint32_t>(XG_PLUGIN_REJECT_STRUCT_TOO_SMALL);
constexpr uint32_t kRejectArchUnknown = static_cast<uint32_t>(XG_PLUGIN_REJECT_ARCH_UNKNOWN);
constexpr uint32_t kRejectArchUnsupported = static_cast<uint32_t>(XG_PLUGIN_REJECT_ARCH_UNSUPPORTED);
constexpr uint32_t kRejectCapabilityMissing = static_cast<uint32_t>(XG_PLUGIN_REJECT_CAPABILITY_MISSING);

}  // namespace

XgStatus XgPluginAbi_Verify(uint32_t hostAbiVersion,
                             uint32_t hostArchLevel,
                             uint32_t hostCaps,
                             const XgPluginAbiInfo* info,
                             const XgPluginDesc* desc,
                             XgPluginAbiVerdict* verdict) {
    /* ── 参数闸门：**失败路径不写出参**（裁决结构保持调用方原样）。 ── */
    if (verdict == nullptr) {
        return XG_BAD_PARAM;
    }
    /* 宿主自己都说不清支持到哪一档时，"插件档位 ≤ 宿主档位"就是猜 ⇒ 拒绝。 */
    if (hostArchLevel == kArchUnknown || hostArchLevel >= kArchCount) {
        return XG_BAD_PARAM;
    }
    /* 两个版本来源都没有 ⇒ 无从对账。 */
    if (info == nullptr && desc == nullptr) {
        return XG_BAD_PARAM;
    }

    /* ── 裁决中间态（**唯一写出点**之前全部算好）。 ── */
    uint32_t reason = kRejectNone;
    uint32_t pluginVersion = 0u;
    uint32_t archLevel = kArchUnknown;
    uint32_t requiredCaps = 0u;
    uint32_t providedExtensions = 0u;

    const bool hasInfo = (info != nullptr);
    const bool hasDesc = (desc != nullptr);
    /* 范围判定（Q6）：生产方声明的长度装不下宿主已知字段 ⇒ 拒收，且**不读**它没
     * 声明的字段（尾部不读 ⇒ 不会越界读）。 */
    const bool infoReadable = hasInfo && (info->structSize >= kAbiInfoMinBytes);

    if (hasInfo && !infoReadable) {
        reason = kRejectStructTooSmall;
    }
    if (infoReadable) {
        pluginVersion = info->abiVersion;
        archLevel = info->archLevel;
    }
    if (hasDesc) {
        if (infoReadable && desc->abiVersion != pluginVersion) {
            /* 两处版本不一致 ⇒ 插件自身元数据前后矛盾 ⇒ 拒绝（不"取其一相信"）。 */
            reason = kRejectMetadataConflict;
        } else if (!hasInfo) {
            pluginVersion = desc->abiVersion;
        }
        requiredCaps = desc->requiredCaps;
        /* 扩展点能力位：**bit N = 扩展点 N**（一次掩码，无任何映射表）。 */
        providedExtensions = desc->providedCaps & kExtensionCapMask;
    }

    /* ── 版本对账四象限（19 篇 §2.2）。 ── */
    if (reason == kRejectNone) {
        if (abiMajor(pluginVersion) != abiMajor(hostAbiVersion)) {
            reason = kRejectVersionIncompatible;  /* 主版本不同 ⇒ 不兼容 */
        } else if (abiMinor(pluginVersion) > abiMinor(hostAbiVersion)) {
            reason = kRejectVersionTooNew;  /* 插件要用更新的宿主 API ⇒ 明确拒绝 */
        }
    }

    /* ── 指令集档位（Q7：未知等级 = 拒绝；高于宿主档位 = 拒绝）。 ── */
    if (reason == kRejectNone && infoReadable) {
        if (archLevel == kArchUnknown || archLevel >= kArchCount) {
            reason = kRejectArchUnknown;
        } else if (archLevel > hostArchLevel) {
            reason = kRejectArchUnsupported;
        }
    }

    /* ── 能力位：宿主缺位 ⇒ 拒绝（位说"要"就必须真给，否则插件必然失败）。 ── */
    const uint32_t missingCaps = requiredCaps & ~hostCaps;
    if (reason == kRejectNone && missingCaps != 0u) {
        reason = kRejectCapabilityMissing;
    }

    /* ── 唯一写出点：失败路径在此之前就返回了 ⇒ **失败不写出参**。 ── */
    verdict->structSize = static_cast<uint32_t>(sizeof(XgPluginAbiVerdict));
    verdict->rejectReason = reason;
    verdict->pluginAbiVersion = pluginVersion;
    verdict->hostAbiVersion = hostAbiVersion;
    verdict->archLevel = archLevel;
    verdict->requiredCaps = requiredCaps;
    verdict->missingCaps = missingCaps;
    verdict->providedExtensions = providedExtensions;
    return XG_OK;
}

const char* XgPluginAbi_Explain(uint32_t reason) {
    switch (reason) {
    case kRejectNone:
        return "允许：对账通过（无拒绝理由）";
    case kRejectVersionIncompatible:
        return "拒绝：ABI 主版本不同（不兼容）";
    case kRejectVersionTooNew:
        return "拒绝：插件的 ABI 次版本更大（插件需要更新的宿主 API）";
    case kRejectMetadataConflict:
        return "拒绝：元数据自相矛盾（数据符号与插件描述的 ABI 版本不一致）";
    case kRejectStructTooSmall:
        return "拒绝：元数据结构长度过小（装不下宿主已知字段）";
    case kRejectArchUnknown:
        return "拒绝：CPU 指令集档位未知（不猜）";
    case kRejectArchUnsupported:
        return "拒绝：CPU 指令集档位高于宿主支持的档位";
    case kRejectCapabilityMissing:
        return "拒绝：宿主缺少插件声明的所需能力位";
    case static_cast<uint32_t>(XG_PLUGIN_REJECT_SYMBOL_MISSING):
        return "拒绝：缺少唯一必需符号（xg_plugin_entry_v1）";
    case static_cast<uint32_t>(XG_PLUGIN_REJECT_POLICY):
        return "拒绝：宿主策略拒绝";
    default:
        return "未登记的拒绝原因（XG_PLUGIN_REJECT_* 域外）";
    }
}
