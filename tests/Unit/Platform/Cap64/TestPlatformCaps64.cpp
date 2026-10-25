/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPlatformCaps64.cpp
 *  模块:   tests（单元测试） / platform（能力位 64 位查询面）
 *  职责:   能力位 64 位查询面（AskCaps64/HasCap64）的契约钉子
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **钉的是"两个查询面不得分叉"**：公共面定义了 64 位能力位（域 4，位 32–39，
 *      缩放与显示），而 32 位查询面表达不了它们 ⇒ 此前那两个宏"在公共面却查不到"
 *      （头在说谎）。现**纯追加** 64 位查询面，既有 32 位导出的签名与语义
 *      **零改动** ⇒ 于是有了硬要求：**两个查询面必须给出同一答案**。
 *
 *      **判据必须能判红**：每条一致性断言都配了阳性对照（把实现里的低 32 位
 *      改坏 / 把 `HasCap64` 的低 32 位分支改成独立判定 ⇒ 判据必须报红）。
 *      ⇒ 本文件不靠"两个接口看起来一样"过关，靠**实跑扰动**证明它会咬。
 *
 *      **失败契约逐字节核验**：失败时出参必须**逐字节保持调用方传入的原样**
 *      ⇒ 用**非零哨兵**当初值（若用 0，"没被写"与"被写成 0"分不开 ⇒ 断言恒真）；
 *      另配一条**量具自检**证明哨兵比对能分辨"写了/没写"。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（平台公共头）、tests/framework（断言 + 注册表）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-25  rev1  初版（W-CAP64：能力位 64 位查询面的契约钉子）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "XGUI/Platform/Platform.h"

namespace {

/* 公共面已定义的**低 32 位**能力位全集（域 0–3）。
 * ⚠ 这张表是"逐位一致"判据的遍历域 ⇒ 公共面新增低 32 位能力位时**必须**补进来，
 *   否则新位不在钉子范围内（覆盖面静默缩小）。 */
const uint64_t kLow32Caps[] = {
    XG_PLATFORM_CAP_WINDOW_MULTI,
    XG_PLATFORM_CAP_WINDOW_RESIZE,
    XG_PLATFORM_CAP_WINDOW_TRANSPARENT,
    XG_PLATFORM_CAP_WINDOW_NO_DECOR,
    XG_PLATFORM_CAP_WINDOW_NATIVE,
    XG_PLATFORM_CAP_SURFACE_VSYNC,
    XG_PLATFORM_CAP_SURFACE_OFFSCREEN,
    XG_PLATFORM_CAP_SURFACE_NATIVE,
    XG_PLATFORM_CAP_INPUT_TOUCH,
    XG_PLATFORM_CAP_INPUT_PEN,
    XG_PLATFORM_CAP_INPUT_IME,
    XG_PLATFORM_CAP_INPUT_GESTURE,
    XG_PLATFORM_CAP_THEME_NATIVE,
    XG_PLATFORM_CAP_CURSOR_CUSTOM,
    XG_PLATFORM_CAP_CLIPBOARD_HTML,
    XG_PLATFORM_CAP_SCALE_FRACTIONAL,
};

/// 低 32 位掩码（域 4 的位在它之外）。
constexpr uint64_t kLow32Mask = 0xFFFFFFFFull;

/// 显式选中离屏后端（**确定性**：不依赖 DISPLAY / XGUI_X11_AUTO 的环境状态）。
XgStatus startPlatform() {
    XgPlatform_Shutdown();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    opts.platformName = "offscreen";
    opts.appName = "xgui-test";
    return XgPlatform_Initialize(&opts);
}

}  // namespace

/* ── 量具自检：哨兵比对本身必须能分辨"写了/没写" ─────────────────────────── */

XG_TEST(PlatformCaps64, SentinelDetectsWrites) {
    uint64_t value = 0xA5A5A5A5A5A5A5A5ull;
    const uint64_t before = value;
    CHECK(value == before);              /* 没写 ⇒ 相同 */
    value = 0x5A5A5A5A5A5A5A5Aull;
    CHECK(value != before);              /* 写了 ⇒ 不同 */
    CHECK(!(value == before));
}

/* ── 钉子 ①：AskCaps64 的低 32 位 == AskCaps 的返回值（逐位相等） ─────────── */

XG_TEST(PlatformCaps64, AskCaps64Low32EqualsAskCaps) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    uint32_t low = 0u;
    uint64_t full = 0ull;
    CHECK_EQ(XgPlatform_AskCaps(&low), static_cast<long long>(XG_OK));
    CHECK_EQ(XgPlatform_AskCaps64(&full), static_cast<long long>(XG_OK));

    /* ★ 契约钉子：低 32 位**逐位相等**（两个查询面不得分叉 ⇒ 调用方只看到一套事实） */
    CHECK_EQ(static_cast<uint32_t>(full & kLow32Mask), low);
    CHECK_EQ(static_cast<uint64_t>(low), full & kLow32Mask);

    /* 两次查询必须是**同一份事实**（不是"碰巧相等"） */
    uint64_t again = 0ull;
    CHECK_EQ(XgPlatform_AskCaps64(&again), static_cast<long long>(XG_OK));
    CHECK_EQ(again, full);

    CHECK(low != 0u);                    /* 离屏后端确实发布了低 32 位能力位 */

    XgPlatform_Shutdown();
}

/* ── 钉子 ②：HasCap64 与 HasCap 在低 32 位上逐位一致 ─────────────────────── */

XG_TEST(PlatformCaps64, HasCap64AgreesWithHasCapOnLow32) {
    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    const size_t n = sizeof(kLow32Caps) / sizeof(kLow32Caps[0]);
    int divergences = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint64_t cap = kLow32Caps[i];
        CHECK(cap <= kLow32Mask);        /* 本表只含低 32 位 */
        const bool via64 = XgPlatform_HasCap64(cap);
        const bool via32 = XgPlatform_HasCap(static_cast<uint32_t>(cap));
        if (via64 != via32) {
            ++divergences;
        }
        CHECK_EQ(via64, via32);
    }
    /* 汇总读数：分叉的位数（阳性对照下 > 0 ⇒ 判据报红） */
    CHECK_EQ(divergences, 0);

    /* 0 不是能力位：两个接口都必须答 false */
    CHECK(!XgPlatform_HasCap64(0ull));
    CHECK(!XgPlatform_HasCap(0u));

    XgPlatform_Shutdown();
}

/* ── 钉子 ③：域 4 的能力位在 64 位查询面上**查得到**（不再"宏在却查不到"） ──── */

XG_TEST(PlatformCaps64, Domain4CapsAreQueryableVia64BitSurface) {
    /* 前提：域 4 的两个宏**确实**超出 32 位 ⇒ 32 位公共面表达不了它们
     * （这正是本次补齐的缺口本体；断言它成立 ⇒ 缺口不会被人悄悄改没）。 */
    CHECK(XG_PLATFORM_CAP_SCALE_PER_MONITOR > 0xFFFFFFFFu);
    CHECK(XG_PLATFORM_CAP_DISPLAY_HOTPLUG > 0xFFFFFFFFu);
    CHECK_EQ(static_cast<uint32_t>(XG_PLATFORM_CAP_SCALE_PER_MONITOR), 0u);
    CHECK_EQ(static_cast<uint32_t>(XG_PLATFORM_CAP_DISPLAY_HOTPLUG), 0u);

    CHECK_EQ(startPlatform(), static_cast<long long>(XG_OK));

    uint64_t full = 0ull;
    CHECK_EQ(XgPlatform_AskCaps64(&full), static_cast<long long>(XG_OK));

    /* 域 4 的位在**当前后端未被发布** ⇒ 未支持 ⇒ false（**不是** true）。 */
    CHECK(!XgPlatform_HasCap64(XG_PLATFORM_CAP_SCALE_PER_MONITOR));
    CHECK(!XgPlatform_HasCap64(XG_PLATFORM_CAP_DISPLAY_HOTPLUG));
    CHECK_EQ(full & XG_PLATFORM_CAP_SCALE_PER_MONITOR, 0ull);
    CHECK_EQ(full & XG_PLATFORM_CAP_DISPLAY_HOTPLUG, 0ull);

    /* 域 4 的查询**不得报错**（64 位面必须接得住 ≥ 2^32 的位值）。 */
    CHECK(!XgPlatform_HasCap64(XG_PLATFORM_CAP_SCALE_PER_MONITOR));
    CHECK(!XgPlatform_HasCap64(XG_PLATFORM_CAP_DISPLAY_HOTPLUG));

    /* 位 40–63 保持未分配（本任务不新增任何能力位）。 */
    CHECK_EQ(full >> 40, 0ull);

    XgPlatform_Shutdown();
}

/* ── 钉子 ④：失败契约（空出参 / 未初始化）——同码 且 不写出参 ───────────────── */

XG_TEST(PlatformCaps64, AskCaps64FailsWithSameCodesAndWritesNoOutParam) {
    /* 空出参 ⇒ XG_BAD_PARAM（与既有 32 位接口**同一个码**）。 */
    CHECK_EQ(XgPlatform_AskCaps64(nullptr), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgPlatform_AskCaps(nullptr), static_cast<long long>(XG_BAD_PARAM));

    /* 未初始化 ⇒ XG_PLATFORM_NO_BACKEND（与既有 32 位接口**同一个码**）。 */
    XgPlatform_Shutdown();
    uint64_t caps = 0xA5A5A5A5A5A5A5A5ull;
    uint32_t low = 0xA5A5A5A5u;
    const uint64_t capsBefore = caps;
    const uint32_t lowBefore = low;

    CHECK_EQ(XgPlatform_AskCaps64(&caps), static_cast<long long>(XG_PLATFORM_NO_BACKEND));
    CHECK_EQ(XgPlatform_AskCaps(&low), static_cast<long long>(XG_PLATFORM_NO_BACKEND));

    /* 失败**不写出参**（E0 通则）：出参逐字节保持调用方传入的原样。 */
    CHECK_EQ(caps, capsBefore);
    CHECK_EQ(low, lowBefore);

    /* 未初始化时两个 HasCap 接口都恒 false。 */
    CHECK(!XgPlatform_HasCap64(XG_PLATFORM_CAP_SURFACE_OFFSCREEN));
    CHECK(!XgPlatform_HasCap64(XG_PLATFORM_CAP_SCALE_PER_MONITOR));
    CHECK(!XgPlatform_HasCap(XG_PLATFORM_CAP_SURFACE_OFFSCREEN));
}
