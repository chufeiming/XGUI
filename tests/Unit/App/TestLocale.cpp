/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestLocale.cpp
 *  模块:   tests（单元测试） / app/locale（本地化与区域设置）
 *  职责:   App/Locale.h 17 个导出的正常/错误/原子性/代次号路径断言
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **区域设置是进程级单例**：每个用例必须自己打开、自己关闭 ⇒ 否则后面的
 *      用例会撞上 `XG_ALREADY_EXISTS`（用例之间用 `XgI_App_ResetAll` 兜底）。
 *
 *      **原子切换是本层的核心契约**：切到未知语言必须**完全不改状态**
 *      （代次号不动、当前语言不动）⇒ 负例断言"代次号与语言都没变"。
 *
 *      **负例为何非空转**：每个负例都配同入口同形状的正例，并断言
 *      ① 正例确实改变了状态（语言/方向/代次号），② 负例**没有**改变状态。
 *------------------------------------------------------------------------------
 *  依赖:   framework/assert、framework/runner、app/locale、app/internal/apptypes
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：本地化测试）
 *============================================================================*/
#include <stddef.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "App/Internal/AppStore.h"
#include "App/Internal/AppTypes.h"

#include "XGUI/App/Locale.h"
#include "XGUI/Core/Status.h"

namespace {

/// 复位 L9 进程级状态（用例之间必须隔离）。
void resetLocale() {
    XgI_App_ResetAll();
}

/// 变更回调统计。
uint64_t gCallbackGeneration = 0u;
int32_t gCallbackCalls = 0;

void onLocaleChanged(XgLocale locale, uint64_t generation, void* user) {
    (void)locale;
    gCallbackCalls += 1;
    gCallbackGeneration = generation;
    if (user != nullptr) {
        *static_cast<int32_t*>(user) += 1;
    }
}

/// 造一份合法的区域描述。
XgLocaleDesc makeDesc(const char* language) {
    XgLocaleDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.structSize = static_cast<int32_t>(sizeof(XgLocaleDesc));
    desc.language = language;
    desc.region = nullptr;
    desc.script = nullptr;
    desc.direction = -1;
    desc.reserved = 0;
    return desc;
}

}  // namespace

XG_TEST(AppLocale, OpenAndClose) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    CHECK(locale != XG_HANDLE_NULL);  /* 正例：句柄被真正创建 */
    XgLocaleDesc current;
    memset(&current, 0, sizeof(current));
    CHECK_EQ(XgLocale_AskCurrent(locale, &current), XG_OK);
    CHECK(current.language != nullptr && strcmp(current.language, "en") == 0);
    CHECK_EQ(current.direction, XG_DIRECTION_LTR);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
    /* 关闭后再问 ⇒ 悬空 */
    CHECK_EQ(XgLocale_AskCurrent(locale, &current), XG_STALE_HANDLE);
}

XG_TEST(AppLocale, OpenDuplicateRejected) {
    resetLocale();
    XgLocale first = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &first), XG_OK);
    XgLocale second = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &second), XG_ALREADY_EXISTS);
    CHECK_EQ(second, XG_HANDLE_NULL);  /* 负例：不写输出 */
    /* 正例：首个实例仍然可用 */
    uint64_t generation = 0u;
    CHECK_EQ(XgLocale_AskGeneration(first, &generation), XG_OK);
    CHECK(generation > 0u);
    CHECK_EQ(XgLocale_Close(first), XG_OK);
}

XG_TEST(AppLocale, OpenBadStructSize) {
    resetLocale();
    XgLocaleDesc desc = makeDesc("en");
    desc.structSize = static_cast<int32_t>(sizeof(XgLocaleDesc)) + 4;
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(&desc, &locale), XG_BAD_PARAM);
    CHECK_EQ(locale, XG_HANDLE_NULL);
    /* 同入口同形状的正例：修正后成功 */
    desc.structSize = static_cast<int32_t>(sizeof(XgLocaleDesc));
    CHECK_EQ(XgLocale_Open(&desc, &locale), XG_OK);
    CHECK(locale != XG_HANDLE_NULL);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, OpenUnknownLanguage) {
    resetLocale();
    XgLocaleDesc desc = makeDesc("xx-YY");
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(&desc, &locale), XG_NOT_FOUND);
    CHECK_EQ(locale, XG_HANDLE_NULL);
    /* 同入口同形状的正例：已知语言可以打开 */
    XgLocaleDesc good = makeDesc("zh-Hans-CN");
    CHECK_EQ(XgLocale_Open(&good, &locale), XG_OK);
    XgLocaleDesc current;
    memset(&current, 0, sizeof(current));
    CHECK_EQ(XgLocale_AskCurrent(locale, &current), XG_OK);
    CHECK(current.language != nullptr && strcmp(current.language, "zh-Hans-CN") == 0);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, SetCurrentChangesLanguage) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    uint64_t before = 0u;
    CHECK_EQ(XgLocale_AskGeneration(locale, &before), XG_OK);
    CHECK_EQ(XgLocale_SetCurrent(locale, "zh-Hans-CN"), XG_OK);
    XgLocaleDesc current;
    memset(&current, 0, sizeof(current));
    CHECK_EQ(XgLocale_AskCurrent(locale, &current), XG_OK);
    /* 正例：语言真的换了 */
    CHECK(current.language != nullptr && strcmp(current.language, "zh-Hans-CN") == 0);
    uint64_t after = 0u;
    CHECK_EQ(XgLocale_AskGeneration(locale, &after), XG_OK);
    CHECK(after > before);  /* 代次号单调递增 */
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, SetCurrentUnknownIsAtomic) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    uint64_t before = 0u;
    CHECK_EQ(XgLocale_AskGeneration(locale, &before), XG_OK);
    /* 负例：未知语言 ⇒ 失败 */
    CHECK_EQ(XgLocale_SetCurrent(locale, "xx-YY"), XG_NOT_FOUND);
    uint64_t after = 0u;
    CHECK_EQ(XgLocale_AskGeneration(locale, &after), XG_OK);
    CHECK_EQ(after, before);  /* 代次号没动 ⇒ 状态完全不变 */
    XgLocaleDesc current;
    memset(&current, 0, sizeof(current));
    CHECK_EQ(XgLocale_AskCurrent(locale, &current), XG_OK);
    CHECK(current.language != nullptr && strcmp(current.language, "en") == 0);
    /* 负例：空标签 */
    CHECK_EQ(XgLocale_SetCurrent(locale, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgLocale_SetCurrent(locale, ""), XG_BAD_PARAM);
    /* 正例：合法语言可切换 */
    CHECK_EQ(XgLocale_SetCurrent(locale, "ja"), XG_OK);
    CHECK_EQ(XgLocale_AskGeneration(locale, &after), XG_OK);
    CHECK(after > before);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, DirectionOverride) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    int32_t direction = -1;
    CHECK_EQ(XgLocale_AskDirection(locale, &direction), XG_OK);
    CHECK_EQ(direction, XG_DIRECTION_LTR);  /* 正例：初始按语言推断 */
    uint64_t before = 0u;
    CHECK_EQ(XgLocale_AskGeneration(locale, &before), XG_OK);
    CHECK_EQ(XgLocale_SetDirection(locale, XG_DIRECTION_RTL), XG_OK);
    CHECK_EQ(XgLocale_AskDirection(locale, &direction), XG_OK);
    CHECK_EQ(direction, XG_DIRECTION_RTL);  /* 正例：覆盖生效 */
    uint64_t after = 0u;
    CHECK_EQ(XgLocale_AskGeneration(locale, &after), XG_OK);
    CHECK(after > before);
    /* 负例：非法取值 ⇒ 拒绝且方向不变 */
    CHECK_EQ(XgLocale_SetDirection(locale, 99), XG_BAD_PARAM);
    CHECK_EQ(XgLocale_AskDirection(locale, &direction), XG_OK);
    CHECK_EQ(direction, XG_DIRECTION_RTL);
    /* 清除覆盖 ⇒ 回到按语言推断 */
    CHECK_EQ(XgLocale_ClearDirectionOverride(locale), XG_OK);
    CHECK_EQ(XgLocale_AskDirection(locale, &direction), XG_OK);
    CHECK_EQ(direction, XG_DIRECTION_LTR);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, CalendarAndCaretAndStretch) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    const char* calendar = nullptr;
    CHECK_EQ(XgLocale_AskCalendar(locale, "ar", &calendar), XG_OK);
    CHECK(calendar != nullptr && strcmp(calendar, "islamic-umalqura") == 0);
    int32_t caret = -1;
    CHECK_EQ(XgLocale_AskCaretPolicy(locale, "ar", &caret), XG_OK);
    CHECK_EQ(caret, XG_DIRECTION_RTL);
    int32_t stretch = -1;
    CHECK_EQ(XgLocale_AskTextStretch(locale, "ja", &stretch), XG_OK);
    CHECK_EQ(stretch, XG_STRETCH_EXPAND);
    /* 负例：未知语言 ⇒ XG_NOT_FOUND（不猜、不回落） */
    CHECK_EQ(XgLocale_AskCalendar(locale, "xx-YY", &calendar), XG_NOT_FOUND);
    CHECK_EQ(XgLocale_AskCaretPolicy(locale, "xx-YY", &caret), XG_NOT_FOUND);
    CHECK_EQ(XgLocale_AskTextStretch(locale, "xx-YY", &stretch), XG_NOT_FOUND);
    /* 正例：已知语言可查 */
    CHECK_EQ(XgLocale_AskCalendar(locale, "en", &calendar), XG_OK);
    CHECK(calendar != nullptr && strcmp(calendar, "gregorian") == 0);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, PluralCategories) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    int32_t category = -1;
    CHECK_EQ(XgLocale_AskPluralCategory(locale, "en", 1.0, &category), XG_OK);
    CHECK_EQ(category, XG_PLURAL_ONE);
    CHECK_EQ(XgLocale_AskPluralCategory(locale, "en", 2.0, &category), XG_OK);
    CHECK_EQ(category, XG_PLURAL_OTHER);
    CHECK_EQ(XgLocale_AskPluralCategory(locale, "ru", 2.0, &category), XG_OK);
    CHECK_EQ(category, XG_PLURAL_FEW);
    CHECK_EQ(XgLocale_AskPluralCategory(locale, "ar", 0.0, &category), XG_OK);
    CHECK_EQ(category, XG_PLURAL_ZERO);
    CHECK_EQ(XgLocale_AskPluralCategory(locale, "ar", 3.0, &category), XG_OK);
    CHECK_EQ(category, XG_PLURAL_FEW);
    /* 负例：未知语言 */
    CHECK_EQ(XgLocale_AskPluralCategory(locale, "xx-YY", 1.0, &category), XG_NOT_FOUND);
    /* 正例：已知语言 */
    CHECK_EQ(XgLocale_AskPluralCategory(locale, "zh-Hans", 5.0, &category), XG_OK);
    CHECK_EQ(category, XG_PLURAL_OTHER);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, InputProfileDescribesLanguage) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    XgLocaleDesc profile;
    memset(&profile, 0, sizeof(profile));
    CHECK_EQ(XgLocale_AskInputProfile(locale, "ar", &profile), XG_OK);
    CHECK(profile.language != nullptr && strcmp(profile.language, "ar") == 0);
    CHECK_EQ(profile.direction, XG_DIRECTION_RTL);
    /* 负例：未知语言 / 空出参 */
    CHECK_EQ(XgLocale_AskInputProfile(locale, "xx-YY", &profile), XG_NOT_FOUND);
    CHECK_EQ(XgLocale_AskInputProfile(locale, "en", nullptr), XG_BAD_PARAM);
    /* 正例 */
    CHECK_EQ(XgLocale_AskInputProfile(locale, "en", &profile), XG_OK);
    CHECK_EQ(profile.direction, XG_DIRECTION_LTR);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, FormatNumber) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    char buffer[64];
    int32_t len = 0;
    CHECK_EQ(XgLocale_FormatNumber(locale, 1234.5, nullptr, buffer, 64, &len), XG_OK);
    CHECK_EQ(len, 7);
    CHECK(strcmp(buffer, "1,234.5") == 0);
    /* 两段式：先查需求长度 */
    int32_t needed = 0;
    CHECK_EQ(XgLocale_FormatNumber(locale, 1234.5, nullptr, nullptr, 0, &needed), XG_OK);
    CHECK_EQ(needed, 7);
    /* 负例：缓冲不足 ⇒ XG_OVERFLOW 且写回需求长度 */
    char small[4];
    int32_t smallLen = 0;
    CHECK_EQ(XgLocale_FormatNumber(locale, 1234.5, nullptr, small, 4, &smallLen), XG_OVERFLOW);
    CHECK_EQ(smallLen, 7);
    /* 负例：非法样式 */
    CHECK_EQ(XgLocale_FormatNumber(locale, 1.0, "nope", buffer, 64, &len), XG_BAD_PARAM);
    /* 正例：百分比样式 */
    CHECK_EQ(XgLocale_FormatNumber(locale, 0.25, "percent", buffer, 64, &len), XG_OK);
    CHECK(strcmp(buffer, "25%") == 0);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, FormatNumberUsesRegionSeparators) {
    resetLocale();
    XgLocaleDesc desc = makeDesc("de");
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(&desc, &locale), XG_OK);
    char buffer[64];
    int32_t len = 0;
    CHECK_EQ(XgLocale_FormatNumber(locale, 1234.5, nullptr, buffer, 64, &len), XG_OK);
    /* 德语：小数点用 ','，千位用 '.' */
    CHECK(strcmp(buffer, "1.234,5") == 0);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, FormatDateTime) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    char buffer[64];
    int32_t len = 0;
    CHECK_EQ(XgLocale_FormatDateTime(locale, 2026, 10, 21, 14, 55, 0, nullptr, buffer, 64,
                                      &len),
             XG_OK);
    /* 英文默认：月/日/年 + 12 小时制 */
    CHECK(strcmp(buffer, "10/21/2026 02:55:00 PM") == 0);
    /* 负例：非法分量 */
    CHECK_EQ(XgLocale_FormatDateTime(locale, 2026, 13, 21, 14, 55, 0, nullptr, buffer, 64, &len),
             XG_BAD_PARAM);
    CHECK_EQ(XgLocale_FormatDateTime(locale, 2026, 10, 21, 25, 55, 0, nullptr, buffer, 64, &len),
             XG_BAD_PARAM);
    /* 正例：ISO 风格 */
    CHECK_EQ(XgLocale_FormatDateTime(locale, 2026, 10, 21, 14, 55, 0, "iso", buffer, 64, &len),
             XG_OK);
    CHECK(strcmp(buffer, "2026-10-21 14:55:00") == 0);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, MissingTranslation) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    bool found = false;
    CHECK_EQ(XgLocale_AskMissing(locale, "app.ok", &found), XG_OK);
    CHECK(found);  /* 正例：内置默认集里有 */
    CHECK_EQ(XgLocale_AskMissing(locale, "app.no.such.key", &found), XG_OK);
    CHECK(!found);  /* 负例：确实没有 */
    /* 负例：空键 / 空出参 */
    CHECK_EQ(XgLocale_AskMissing(locale, "", &found), XG_BAD_PARAM);
    CHECK_EQ(XgLocale_AskMissing(locale, "app.ok", nullptr), XG_BAD_PARAM);
    /* 正例：换语言后仍有回退（英文兜底） */
    CHECK_EQ(XgLocale_SetCurrent(locale, "zh-Hans-CN"), XG_OK);
    CHECK_EQ(XgLocale_AskMissing(locale, "app.ok", &found), XG_OK);
    CHECK(found);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}

XG_TEST(AppLocale, ChangeCallbackFires) {
    resetLocale();
    XgLocale locale = XG_HANDLE_NULL;
    CHECK_EQ(XgLocale_Open(nullptr, &locale), XG_OK);
    int32_t userCounter = 0;
    gCallbackCalls = 0;
    gCallbackGeneration = 0u;
    CHECK_EQ(XgLocale_RegisterChangeCallback(locale, onLocaleChanged, &userCounter), XG_OK);
    uint64_t before = 0u;
    CHECK_EQ(XgLocale_AskGeneration(locale, &before), XG_OK);
    CHECK_EQ(XgLocale_SetCurrent(locale, "fr"), XG_OK);
    /* 正例：回调真的被调用，且拿到的是变更后的代次号 */
    CHECK_EQ(gCallbackCalls, 1);
    CHECK_EQ(userCounter, 1);
    CHECK(gCallbackGeneration > before);
    /* 负例：注销后再变更 ⇒ 不再回调 */
    CHECK_EQ(XgLocale_RegisterChangeCallback(locale, nullptr, nullptr), XG_OK);
    CHECK_EQ(XgLocale_SetCurrent(locale, "de"), XG_OK);
    CHECK_EQ(gCallbackCalls, 1);
    CHECK_EQ(XgLocale_Close(locale), XG_OK);
}
