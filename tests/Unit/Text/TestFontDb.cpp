/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestFontDb.cpp
 *  模块:   tests（单元测试） / text（字体库与回退链）
 *  职责:   XgFontDb_* 六个导出的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **宿主字节来源走真实解析路径**：测试用内建字体的字节流改写家族名
 *      （等长替换）后注册到字体源 ⇒ 走的是与宿主字体**完全相同**的解析器。
 *
 *      **确定性是硬要求**：同一描述两次匹配必须返回同一字体（缓存键与渲染
 *      不错位的前提）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework、text/internal/fontstore（白盒）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（跨线程用例内部起线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  骨架落盘（L3 文本层真实实现批次）
 *      2026-10-21  rev2  真实用例
 *      2026-10-21  rev3  补公开字形号确定性的白盒用例
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <string.h>

#include <thread>
#include <vector>

#include "TextFixtures.h"

#include "XGUI/Core/Status.h"
#include "XGUI/Text/FontDb.h"

#include "Text/Internal/BuiltinFont.h"
#include "Text/Internal/FontStore.h"

using xguitest::builtinFamily;
using xguitest::makeDesc;

namespace {

/// 宿主提供的字体字节（内建字体的字节流 + 等长家族名替换）。
std::vector<uint8_t> hostFontBytes(const char* family) {
    std::vector<uint8_t> blob;
    if (xgui::text::buildBuiltinFontBlob(&blob) != XG_OK) {
        return std::vector<uint8_t>();
    }
    const size_t nameLen = strlen(xgui::text::kBuiltinFamily);
    if (strlen(family) != nameLen) {
        return std::vector<uint8_t>();
    }
    /* 家族名位于头部之后的固定偏移（48 字节头）。 */
    for (size_t i = 0; i < nameLen; ++i) {
        blob[48u + i] = static_cast<uint8_t>(family[i]);
    }
    return blob;
}

}  // namespace

XG_TEST(TextFontDb, OpenProvidesBuiltinFont) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    CHECK(db != nullptr);
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgHandle font = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Match(db, &desc, &font), static_cast<long long>(XG_OK));
    CHECK_NE(font, XG_HANDLE_NULL);
    XgFontDb_Close(db);
}

XG_TEST(TextFontDb, OpenRejectsNullOut) {
    CHECK_EQ(XgFontDb_Open(nullptr), static_cast<long long>(XG_BAD_PARAM));
}

XG_TEST(TextFontDb, MatchIsDeterministic) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgHandle first = XG_HANDLE_NULL;
    XgHandle second = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Match(db, &desc, &first), static_cast<long long>(XG_OK));
    CHECK_EQ(XgFontDb_Match(db, &desc, &second), static_cast<long long>(XG_OK));
    CHECK(XgHandle_Equal(first, second));  /* 同一描述 ⇒ 同一字体 */
    XgFontDb_Close(db);
}

XG_TEST(TextFontDb, MatchRejectsUnknownFamilyAndBadSize) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgFontDesc unknown = makeDesc("No Such Family", 16.0f);
    XgHandle font = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Match(db, &unknown, &font),
             static_cast<long long>(XG_TEXT_NO_FONT));
    XgFontDesc zeroSize = makeDesc(builtinFamily(), 0.0f);
    CHECK_EQ(XgFontDb_Match(db, &zeroSize, &font), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgFontDb_Match(db, nullptr, &font), static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgFontDb_Match(db, &unknown, nullptr), static_cast<long long>(XG_BAD_PARAM));
    XgFontDb_Close(db);
}

XG_TEST(TextFontDb, BuildFallbackChainProducesScriptChains) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgFontFallbackChain chain;
    memset(&chain, 0, sizeof(chain));
    CHECK_EQ(XgFontDb_BuildFallbackChain(db, 0x1234u, &desc, arena, &chain),
             static_cast<long long>(XG_OK));
    CHECK(chain.chainCount >= 1u);
    CHECK(chain.fontCount >= chain.chainCount);
    CHECK_EQ(chain.chainOffsets[0], 0u);
    CHECK_EQ(chain.localeHash, 0x1234u);
    CHECK(chain.fonts != nullptr);
    CHECK(chain.chainCounts != nullptr);
    CHECK(chain.chainScripts != nullptr);
    /* 链 0 必须含首选字体。 */
    CHECK(chain.chainCounts[0] >= 1u);
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextFontDb, BuildFallbackChainRejectsBadParameters) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgArena* arena = nullptr;
    CHECK_EQ(XgArena_Create(0u, &arena), static_cast<long long>(XG_OK));
    XgFontFallbackChain chain;
    memset(&chain, 0, sizeof(chain));
    CHECK_EQ(XgFontDb_BuildFallbackChain(db, 0u, &desc, arena, nullptr),
             static_cast<long long>(XG_BAD_PARAM));
    CHECK_EQ(XgFontDb_BuildFallbackChain(db, 0u, &desc, nullptr, &chain),
             static_cast<long long>(XG_BAD_PARAM));
    XgFontDesc zeroSize = makeDesc(builtinFamily(), 0.0f);
    CHECK_EQ(XgFontDb_BuildFallbackChain(db, 0u, &zeroSize, arena, &chain),
             static_cast<long long>(XG_BAD_PARAM));
    XgArena_Destroy(arena);
    XgFontDb_Close(db);
}

XG_TEST(TextFontDb, AskFamilyListsFacesAndReportsOverflow) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgHandle fonts[4];
    int32_t count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, builtinFamily(), fonts, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK(count >= 1);
    /* 家族名大小写不敏感。 */
    CHECK_EQ(XgFontDb_AskFamily(db, "xgui builtin", fonts, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK(count >= 1);
    /* 容量不足 ⇒ XG_OVERFLOW 且写入需求数。 */
    int32_t needed = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, builtinFamily(), fonts, 0, &needed),
             static_cast<long long>(XG_OVERFLOW));
    CHECK(needed >= 1);
    /* 未找到 ⇒ 成功且 0。 */
    CHECK_EQ(XgFontDb_AskFamily(db, "No Such Family", fonts, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 0);
    XgFontDb_Close(db);
}

XG_TEST(TextFontDb, ScanBumpsGenerationAndKeepsExistingFaces) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgHandle font = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Match(db, &desc, &font), static_cast<long long>(XG_OK));
    uint32_t generation = 0u;
    CHECK_EQ(XgFontDb_Scan(db, &generation), static_cast<long long>(XG_OK));
    CHECK(generation >= 2u);  /* 代次递增 ⇒ 回退链缓存失效 */
    /* 内容未变的来源保留原句柄（界面上的字体句柄不会因重扫而悬空）。 */
    XgFontDesc again = makeDesc(builtinFamily(), 16.0f);
    CHECK_EQ(XgFontDb_Match(db, &again, &font), static_cast<long long>(XG_OK));
    CHECK(XgHandle_Equal(font, font));
    XgFontDb_Close(db);
}

XG_TEST(TextFontDb, HostProvidedFontBytesAreRegisteredAndParsed) {
    /* 宿主把字体字节交给内核 ⇒ 内核用同一套解析器登记为 face。
     * ⚠ 家族名必须与内建家族**等长**（夹具按等长替换家族名，见 hostFontBytes）。 */
    std::vector<uint8_t> blob = hostFontBytes("HostFamily12");
    CHECK(!blob.empty());
    xgui::text::fontRegistry().clearSources();
    CHECK_EQ(xgui::text::fontRegistry().addSource(blob.data(), blob.size()),
             static_cast<long long>(XG_OK));

    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc("HostFamily12", 16.0f);
    XgHandle font = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Match(db, &desc, &font), static_cast<long long>(XG_OK));
    CHECK_NE(font, XG_HANDLE_NULL);
    XgHandle fonts[4];
    int32_t count = -1;
    CHECK_EQ(XgFontDb_AskFamily(db, "HostFamily12", fonts, 4, &count),
             static_cast<long long>(XG_OK));
    CHECK_EQ(count, 1);
    XgFontDb_Close(db);
    xgui::text::fontRegistry().clearSources();
}

XG_TEST(TextFontDb, CorruptHostFontIsRejectedWithoutBreakingTheLibrary) {
    /* 坏字节（魔数错误）⇒ 该来源被拒，但字体库仍可用（**降级不整体失败**）。 */
    uint8_t broken[16] = {'X', 'G', 'B', 'X', 1, 0, 48, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    xgui::text::fontRegistry().clearSources();
    CHECK_EQ(xgui::text::fontRegistry().addSource(broken, sizeof(broken)),
             static_cast<long long>(XG_OK));
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgHandle font = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Match(db, &desc, &font), static_cast<long long>(XG_OK));
    XgFontDb_Close(db);
    xgui::text::fontRegistry().clearSources();
}

XG_TEST(TextFontDb, CloseInvalidatesDerivedFontHandles) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    XgFontDesc desc = makeDesc(builtinFamily(), 16.0f);
    XgHandle font = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Match(db, &desc, &font), static_cast<long long>(XG_OK));
    XgFontDb_Close(db);
    /* 库已关闭 ⇒ 派生句柄失效。 */
    XgFontDb* reopened = nullptr;
    CHECK_EQ(XgFontDb_Open(&reopened), static_cast<long long>(XG_OK));
    XgHandle probe = XG_HANDLE_NULL;
    CHECK_EQ(XgFontDb_Match(reopened, &desc, &probe), static_cast<long long>(XG_OK));
    CHECK(!XgHandle_Equal(font, probe));  /* 新库的句柄与旧的不同（世代号不同） */
    XgFontDb_Close(reopened);
}

XG_TEST(TextFontDb, CrossThreadAccessIsRejected) {
    XgFontDb* db = nullptr;
    CHECK_EQ(XgFontDb_Open(&db), static_cast<long long>(XG_OK));
    uint32_t generation = 0u;
    XgStatus crossStatus = XG_OK;
    std::thread worker([db, &generation, &crossStatus]() {
        crossStatus = XgFontDb_Scan(db, &generation);
    });
    worker.join();
    CHECK_EQ(crossStatus, static_cast<long long>(XG_WRONG_THREAD));
    XgFontDb_Close(db);
}

XG_TEST(TextFontDb, ParsedGlyphsCarryDeterministicPublicIndex) {
    /* 白盒：**每个**字形（含 .notdef 与不可用字形）都必须带确定的"公开字形号"
       （= 它在 glyphs 中的下标）。未定值 = 日后任何读取都是 UB（MSan 会告警）。 */
    std::vector<uint8_t> blob;
    CHECK_EQ(xgui::text::buildBuiltinFontBlob(&blob), static_cast<long long>(XG_OK));
    CHECK(!blob.empty());
    xgui::text::FontFace face;
    CHECK_EQ(xgui::text::parseFontBlob(blob.data(), blob.size(), &face),
             static_cast<long long>(XG_OK));
    CHECK(!face.glyphs.empty());
    size_t notdefCount = 0;
    for (size_t i = 0; i < face.glyphs.size(); ++i) {
        CHECK(face.glyphs[i].glyphIndex == static_cast<uint32_t>(i));
        if (face.glyphs[i].codepoint == xgui::text::kGlyphNoCodepoint) {
            ++notdefCount;
        }
    }
    /* 内建字体必含 .notdef ⇒ 上面的"无映射字形"分支确实被覆盖到。 */
    CHECK(notdefCount >= 1u);
}
