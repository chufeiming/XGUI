/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestInputFailContract.cpp
 *  模块:   tests（单元测试） / input（失败契约）
 *  职责:   L5 输入层「失败不写出参」契约的单元测试（AGENTS §3.2 的硬契约）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **本文件断言的是"失败后出参逐字节未变"**——不是"出参等于某个默认值"。
 *      后者正是缺陷本身的形态（把出参置 0 来冒充"不写出参"）⇒ 用它当判据会让
 *      缺陷自己满足判据。⇒ 判据用**出参的原始字节**与调用前逐字节比对。
 *
 *      **每个用例都是"负例 + 同形正例"**：负例构造一次失败并断言出参逐字节未变；
 *      正例用同一入口、同一参数形状走成功路径并断言**出参确实被写了**。正例是
 *      判据的**鉴别力证明**——没有它，"出参未变"可能是因为函数压根不写（恒真）。
 *      ⇒ 文件里另有一条**量具自检**用例，证明快照比对本身能分辨"写了/没写"。
 *
 *      **覆盖的是"修过的实例"**：XgEvent_AskText / XgEvent_AskSidecar /
 *      XgIme_AskPreedit / XgIme_SynthesizeText 在失败路径上不得留下半写状态。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（input 层全部公共头、core/status）、input/internal/inputcore
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（W-C1：L5 失败契约族的逐字节判据）
 *============================================================================*/
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "../InputFixtures.h"

#include "XGUI/Input/Event.h"
#include "XGUI/Input/IME.h"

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

}  // namespace

/* ── 量具自检：快照比对本身必须能分辨"写了/没写" ─────────────────────────── */

XG_TEST(InputFailContract, SnapshotDetectsWrites) {
    int32_t value = 0x5A5A5A5A;
    const OutSnapshot<int32_t> snap(value);
    CHECK(snap.unchanged(value));            /* 没写 ⇒ 逐字节相同 */
    value = 0x12345678;
    CHECK(snap.changed(value));              /* 写了 ⇒ 逐字节不同 */
    CHECK(!snap.unchanged(value));
}

/* ── L5 事件（Event.cpp） ─────────────────────────────────────────────────── */

XG_TEST(InputFailContract, EventAskTextKeepsOutParamOnNotFound) {
    xgui_input_test::resetInput();

    /* 负例：不携带文本的事件 ⇒ XG_NOT_FOUND ⇒ 出参逐字节未变。 */
    XgEvent timer;
    CHECK_EQ(XgEvent_Init(&timer, XG_EVENT_TIMER, XG_HANDLE_NULL), XG_OK);
    const char* text = reinterpret_cast<const char*>(0x1234);
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> textSnap(text);
    const OutSnapshot<int32_t> lenSnap(len);
    CHECK_NE(XgEvent_AskText(&timer, &text, &len), XG_OK);
    CHECK(textSnap.unchanged(text));
    CHECK(lenSnap.unchanged(len));

    /* 正例：带文本的按键事件 ⇒ 成功 ⇒ 出参确实被写了（鉴别力证明）。 */
    XgEvent key;
    CHECK_EQ(XgEvent_Init(&key, XG_EVENT_KEY_DOWN, XG_HANDLE_NULL), XG_OK);
    key.u.key.text[0] = 'q';
    key.u.key.text[1] = '\0';
    const char* okText = reinterpret_cast<const char*>(0x1234);
    int32_t okLen = 0x5A5A5A5A;
    const OutSnapshot<const char*> okTextSnap(okText);
    const OutSnapshot<int32_t> okLenSnap(okLen);
    CHECK_EQ(XgEvent_AskText(&key, &okText, &okLen), XG_OK);
    CHECK(okTextSnap.changed(okText));
    CHECK(okLenSnap.changed(okLen));
    CHECK_EQ(okLen, 1);
}

XG_TEST(InputFailContract, EventAskSidecarKeepsOutParamOnNotFound) {
    xgui_input_test::resetInput();

    /* 负例：无侧表的事件 ⇒ XG_NOT_FOUND ⇒ 出参逐字节未变。 */
    XgEvent plain;
    CHECK_EQ(XgEvent_Init(&plain, XG_EVENT_TIMER, XG_HANDLE_NULL), XG_OK);
    const void* data = reinterpret_cast<const void*>(0x1234);
    int32_t bytes = 0x5A5A5A5A;
    const OutSnapshot<const void*> dataSnap(data);
    const OutSnapshot<int32_t> bytesSnap(bytes);
    CHECK_NE(XgEvent_AskSidecar(&plain, &data, &bytes), XG_OK);
    CHECK(dataSnap.unchanged(data));
    CHECK(bytesSnap.unchanged(bytes));

    /* 正例：带侧表的事件 ⇒ 成功 ⇒ 出参确实被写了（鉴别力证明）。 */
    XgEvent ev;
    CHECK_EQ(XgEvent_Init(&ev, XG_EVENT_IME_COMMIT, XG_HANDLE_NULL), XG_OK);
    ev.u.ime.flags = XG_IME_FLAG_HAS_TEXT;
    ev.u.ime.textBytes = 5u;
    ev.u.ime.composingBytes = 0u;
    CHECK_EQ(xgui::input::attachSidecar(&ev, "hello", 5u), XG_OK);
    const void* okData = reinterpret_cast<const void*>(0x1234);
    int32_t okBytes = 0x5A5A5A5A;
    const OutSnapshot<const void*> okDataSnap(okData);
    const OutSnapshot<int32_t> okBytesSnap(okBytes);
    CHECK_EQ(XgEvent_AskSidecar(&ev, &okData, &okBytes), XG_OK);
    CHECK(okDataSnap.changed(okData));
    CHECK(okBytesSnap.changed(okBytes));
    CHECK_EQ(okBytes, 5);
}

/* ── L5 输入法（IME.cpp） ─────────────────────────────────────────────────── */

XG_TEST(InputFailContract, ImeAskPreeditKeepsOutParamOnNotFound) {
    xgui_input_test::resetInput();
    const XgImeContext ctx = xgui_input_test::makeTarget(72);

    /* 负例：当前无组合 ⇒ XG_NOT_FOUND ⇒ 出参逐字节未变。 */
    const char* text = reinterpret_cast<const char*>(0x1234);
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> textSnap(text);
    const OutSnapshot<int32_t> lenSnap(len);
    CHECK_NE(XgIme_AskPreedit(ctx, &text, &len), XG_OK);
    CHECK(textSnap.unchanged(text));
    CHECK(lenSnap.unchanged(len));

    /* 正例：有预编辑串 ⇒ 成功 ⇒ 出参确实被写了（鉴别力证明）。 */
    CHECK_EQ(xgui::input::imeSetPreedit(ctx, "ni", 2, 2, 0), XG_OK);
    const char* okText = reinterpret_cast<const char*>(0x1234);
    int32_t okLen = 0x5A5A5A5A;
    const OutSnapshot<const char*> okTextSnap(okText);
    const OutSnapshot<int32_t> okLenSnap(okLen);
    CHECK_EQ(XgIme_AskPreedit(ctx, &okText, &okLen), XG_OK);
    CHECK(okTextSnap.changed(okText));
    CHECK(okLenSnap.changed(okLen));
    CHECK_EQ(okLen, 2);
}

XG_TEST(InputFailContract, ImeSynthesizeTextKeepsOutParamOnNotFound) {
    xgui_input_test::resetInput();
    XgKeyEvent key;
    memset(&key, 0, sizeof(key));
    key.phase = XG_KEY_PHASE_DOWN;

    /* 负例：功能键不产生字符 ⇒ XG_NOT_FOUND ⇒ 出参逐字节未变。 */
    key.key = XG_KEY_F1;
    const char* text = reinterpret_cast<const char*>(0x1234);
    int32_t len = 0x5A5A5A5A;
    const OutSnapshot<const char*> textSnap(text);
    const OutSnapshot<int32_t> lenSnap(len);
    CHECK_NE(XgIme_SynthesizeText(&key, &text, &len), XG_OK);
    CHECK(textSnap.unchanged(text));
    CHECK(lenSnap.unchanged(len));

    /* 正例：字母键 ⇒ 成功 ⇒ 出参确实被写了（鉴别力证明）。 */
    key.key = XG_KEY_A;
    const char* okText = reinterpret_cast<const char*>(0x1234);
    int32_t okLen = 0x5A5A5A5A;
    const OutSnapshot<const char*> okTextSnap(okText);
    const OutSnapshot<int32_t> okLenSnap(okLen);
    CHECK_EQ(XgIme_SynthesizeText(&key, &okText, &okLen), XG_OK);
    CHECK(okTextSnap.changed(okText));
    CHECK(okLenSnap.changed(okLen));
    CHECK_EQ(okLen, 1);
}
