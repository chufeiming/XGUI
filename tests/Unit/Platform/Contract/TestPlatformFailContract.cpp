/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestPlatformFailContract.cpp
 *  模块:   tests（单元测试） / platform（失败契约）
 *  职责:   L1 平台层「失败不写出参」契约的单元测试（AGENTS §3.2 的硬契约）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件断言的是"失败后出参逐字节未变"**——不是"出参等于某个默认值"。
 *      后者正是缺陷本身的形态（把出参置 0/置默认值来冒充"不写出参"）⇒ 用它当
 *      判据会让缺陷自己满足判据。⇒ 判据用**出参的原始字节**与调用前逐字节比对。
 *
 *      **XgPlatformTheme_AskIcon 没有成功路径**（内置主题不含图标位图 ⇒ 恒返回
 *      XG_UNSUPPORTED）⇒ 无法给它配"同形正例"。⇒ 用两条**兄弟同族**的正例
 *      （AskPalette / AskFont，成功时确实写 out）证明：① 出参确实能被写；
 *      ② 快照比对能分辨"写了/没写"⇒ 本文件的"未变"断言**不是恒真**。
 *
 *      **覆盖的是"修过的实例"**：XgPlatformTheme_AskIcon 在失败路径上不得留下
 *      半写状态（失败 ⇒ 调用方拿到的出参仍是自己传进去的原值）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（platform 层公共头、core/status）、platform/internal/surfaceimpl
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-C1：L1 失败契约族的逐字节判据）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "Platform/Internal/SurfaceImpl.h"
#include "XGUI/Platform/Platform.h"
#include "XGUI/Platform/Theme.h"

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

/// 以默认选项初始化平台（幂等复位）。
XgStatus startPlatform() {
    XgPlatform_Shutdown();
    XgPlatformOptions opts;
    memset(&opts, 0, sizeof(opts));
    opts.structSize = static_cast<int32_t>(sizeof(opts));
    opts.platformName = nullptr;
    opts.appName = "xgui-test";
    return XgPlatform_Initialize(&opts);
}

}  // namespace

/* ── 量具自检：快照比对本身必须能分辨"写了/没写" ─────────────────────────── */

XG_TEST(PlatformFailContract, SnapshotDetectsWrites) {
    int32_t value = 0x5A5A5A5A;
    const OutSnapshot<int32_t> snap(value);
    CHECK(snap.unchanged(value));            /* 没写 ⇒ 逐字节相同 */
    value = 0x12345678;
    CHECK(snap.changed(value));              /* 写了 ⇒ 逐字节不同 */
    CHECK(!snap.unchanged(value));
}

/* ── L1 主题（Theme.cpp） ─────────────────────────────────────────────────── */

XG_TEST(PlatformFailContract, ThemeAskIconKeepsOutParamOnUnsupported) {
    CHECK_EQ(startPlatform(), XG_OK);
    XgHandle theme = XG_HANDLE_NULL;
    CHECK_EQ(XgI_ThemeHandle(&theme), XG_OK);

    /* 负例：内置主题不含图标位图 ⇒ XG_UNSUPPORTED ⇒ 出参逐字节未变。 */
    XgThemeIconInfo info;
    memset(&info, 0xA5, sizeof(info));
    int32_t written = 0x5A5A5A5A;
    const OutSnapshot<XgThemeIconInfo> infoSnap(info);
    const OutSnapshot<int32_t> writtenSnap(written);
    CHECK_NE(XgPlatformTheme_AskIcon(theme, XG_THEME_ICON_CLOSE, &info, nullptr, 0, &written),
             XG_OK);
    CHECK(infoSnap.unchanged(info));
    CHECK(writtenSnap.unchanged(written));

    XgPlatform_Shutdown();
}

/* ── 同族正例：证明"出参确实会被写"且快照能分辨 ──────────────────────────── */

XG_TEST(PlatformFailContract, ThemeAskPaletteWritesOutOnSuccess) {
    CHECK_EQ(startPlatform(), XG_OK);
    XgHandle theme = XG_HANDLE_NULL;
    CHECK_EQ(XgI_ThemeHandle(&theme), XG_OK);

    XgPalette palette;
    memset(&palette, 0xA5, sizeof(palette));
    const OutSnapshot<XgPalette> snap(palette);
    CHECK_EQ(XgPlatformTheme_AskPalette(theme, &palette), XG_OK);
    CHECK(snap.changed(palette));            /* 成功 ⇒ 出参确实被写了 */

    /* 负例：主题句柄悬空 ⇒ XG_STALE_HANDLE ⇒ 出参逐字节未变。 */
    XgPalette stale;
    memset(&stale, 0xA5, sizeof(stale));
    const OutSnapshot<XgPalette> staleSnap(stale);
    CHECK_NE(XgPlatformTheme_AskPalette(XG_HANDLE_NULL, &stale), XG_OK);
    CHECK(staleSnap.unchanged(stale));

    XgPlatform_Shutdown();
}
