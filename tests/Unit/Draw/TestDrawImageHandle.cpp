/*==============================================================================
 *  XGUI — 工业 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestDrawImageHandle.cpp
 *  模块:   tests（单元测试） / draw（L2 绘制与几何）
 *  职责:   L2 图像句柄生产者（Create/Destroy/AskData）的单元测试
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **每条负例都配"同入口、同形状"的正例作对照**：只断言错误码无法证明"状态
 *      真的变了"——故每条负例先跑一遍同入口的正例（断言 XG_OK），再跑负例（断言
 *      错误码**与正例不同**），并额外断言**出参没有被写坏**、句柄表的活句柄数
 *      没有变化。负例不与正例分离 ⇒ 负例"碰巧"通过（恒返回错误）时会被对照拆穿。
 *
 *      **重复销毁是本组的关键负例**：它检验"句柄悬空是可判定的错误码，而不是
 *      未定义行为"——销毁后的句柄必须**一律**返回 XG_STALE_HANDLE 且**不崩溃**。
 *
 *      **跨线程负例用 std::thread 造**：句柄绑定创建线程，别的线程访问必须返回
 *      XG_WRONG_THREAD，且**不得**改变句柄状态（回主线程复查仍可正常取数）。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（伞头）、draw/internal/geometry（白盒私有头）、
 *          draw/internal/imagestore（白盒私有头）
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程（跨线程负例用 std::thread 造一次越界访问）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L2 图像句柄生产者的单元测试）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include "XGUI/XGUI.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Draw/Image.h"

#include "Draw/Internal/Geometry.h"
#include "Draw/Internal/ImageStore.h"

#include <string.h>

#include <thread>
#include <vector>

namespace {

/// 哨兵句柄（用来证明"失败时出参未被写"）。
const XgImage kSentinelImage = static_cast<XgImage>(0xDEADBEEFEF123456ull);

/// 造一份最小可用的图像数据（像素由 Arena 承载 ⇒ Arena 必须活得比句柄久）。
bool makeImage(XgArena** outArena, XgImageData** outData) {
    XgArena* arena = nullptr;
    /* ⚠ Arena 的**首块下限是 64 KiB**（见 Mem.cpp 的 arenaGrow）⇒ 配额给小了
     * 任何分配都会直接 OOM，故此处给 1 MiB。 */
    if (XgArena_Create(1024u * 1024u, &arena) != XG_OK) {
        return false;
    }
    void* raw = nullptr;
    if (XgArena_Alloc(arena, sizeof(XgImageData), &raw) != XG_OK) {
        XgArena_Destroy(arena);
        return false;
    }
    XgImageData* image = static_cast<XgImageData*>(raw);
    memset(image, 0, sizeof(*image));
    image->arena = arena;
    image->width = 2u;
    image->height = 2u;
    image->stride = 8;
    image->format = XG_TEXFMT_RGBA8;
    image->space = XG_COLORSPACE_SRGB;
    image->sourceFormat = XG_IMAGE_FORMAT_BMP;
    image->hasAlpha = true;

    void* rawPixels = nullptr;
    if (XgArena_Alloc(arena, 16u, &rawPixels) != XG_OK) {
        XgArena_Destroy(arena);
        return false;
    }
    image->pixels = static_cast<uint8_t*>(rawPixels);
    memset(image->pixels, 0, 16u);

    *outArena = arena;
    *outData = image;
    return true;
}

}  // namespace

XG_TEST(DrawImageHandle, CreateAskDestroyRoundTrip) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    /* 正例：造句柄 → 取回同一份数据与版本 1 → 销毁 → 再取回即悬空 */
    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(XgImage_Create(data, &image), XG_OK);
    CHECK(image != XG_HANDLE_NULL);
    CHECK(image != kSentinelImage);

    const XgImageData* got = nullptr;
    uint32_t version = 0u;
    CHECK_EQ(XgImage_AskData(image, &got, &version), XG_OK);
    CHECK(got == data);      /* 拿回的是**同一份**数据（借用，不复制） */
    CHECK_EQ(version, 1u);   /* 版本号恒为 1（内容不可变） */

    CHECK_EQ(XgImage_Destroy(image), XG_OK);

    /* 销毁后：句柄一律失效，且负例不得写坏出参 */
    const XgImageData* afterDestroy = nullptr;
    uint32_t afterVersion = 0u;
    CHECK_EQ(XgImage_AskData(image, &afterDestroy, &afterVersion), XG_STALE_HANDLE);
    CHECK(afterDestroy == nullptr);
    CHECK_EQ(afterVersion, 0u);

    XgArena_Destroy(arena);
}

XG_TEST(DrawImageHandle, CreateRejectsNullData) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    /* 对照正例：同入口同形状 ⇒ 成功 */
    XgImage good = XG_HANDLE_NULL;
    CHECK_EQ(XgImage_Create(data, &good), XG_OK);
    const uint32_t liveAfterGood = XgI_DrawStore_Count();

    /* 负例：data 为空 ⇒ XG_BAD_PARAM，且 **out 未被写** */
    XgImage out = kSentinelImage;
    CHECK_EQ(XgImage_Create(nullptr, &out), XG_BAD_PARAM);
    CHECK(out == kSentinelImage);
    CHECK_EQ(XgI_DrawStore_Count(), liveAfterGood);  /* 状态没变 */

    CHECK_EQ(XgImage_Destroy(good), XG_OK);
    XgArena_Destroy(arena);
}

XG_TEST(DrawImageHandle, CreateRejectsNullOut) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    /* 对照正例 */
    XgImage good = XG_HANDLE_NULL;
    CHECK_EQ(XgImage_Create(data, &good), XG_OK);
    const uint32_t liveAfterGood = XgI_DrawStore_Count();

    /* 负例：out 为空 ⇒ XG_BAD_PARAM */
    CHECK_EQ(XgImage_Create(data, nullptr), XG_BAD_PARAM);
    CHECK_EQ(XgI_DrawStore_Count(), liveAfterGood);  /* 状态没变 */

    CHECK_EQ(XgImage_Destroy(good), XG_OK);
    XgArena_Destroy(arena);
}

XG_TEST(DrawImageHandle, DestroyRejectsNullHandle) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    /* 对照正例：同入口同形状 ⇒ 成功 */
    XgImage good = XG_HANDLE_NULL;
    CHECK_EQ(XgImage_Create(data, &good), XG_OK);
    CHECK_EQ(XgImage_Destroy(good), XG_OK);

    /* 负例：空句柄 ⇒ XG_BAD_PARAM（不崩溃） */
    CHECK_EQ(XgImage_Destroy(XG_HANDLE_NULL), XG_BAD_PARAM);

    XgArena_Destroy(arena);
}

XG_TEST(DrawImageHandle, DoubleDestroyReturnsStale) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(XgImage_Create(data, &image), XG_OK);
    const uint32_t liveAfterCreate = XgI_DrawStore_Count();

    /* 对照正例：第一次销毁成功 */
    CHECK_EQ(XgImage_Destroy(image), XG_OK);
    CHECK_EQ(XgI_DrawStore_Count(), liveAfterCreate - 1u);

    /* 负例：重复销毁 ⇒ XG_STALE_HANDLE（**不崩溃**），状态不再变化 */
    CHECK_EQ(XgImage_Destroy(image), XG_STALE_HANDLE);
    CHECK_EQ(XgImage_Destroy(image), XG_STALE_HANDLE);
    CHECK_EQ(XgI_DrawStore_Count(), liveAfterCreate - 1u);

    XgArena_Destroy(arena);
}

XG_TEST(DrawImageHandle, AskDataRejectsNullOutData) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(XgImage_Create(data, &image), XG_OK);

    /* 对照正例：同入口同形状 ⇒ 成功且出参被写 */
    const XgImageData* got = nullptr;
    uint32_t version = 0u;
    CHECK_EQ(XgImage_AskData(image, &got, &version), XG_OK);
    CHECK(got == data);
    CHECK_EQ(version, 1u);

    /* 负例：outData 为空 ⇒ XG_BAD_PARAM（outVersion 也不得被写） */
    uint32_t untouched = 0x5A5A5A5Au;
    CHECK_EQ(XgImage_AskData(image, nullptr, &untouched), XG_BAD_PARAM);
    CHECK_EQ(untouched, 0x5A5A5A5Au);
    CHECK_EQ(XgImage_AskData(image, nullptr, nullptr), XG_BAD_PARAM);

    CHECK_EQ(XgImage_Destroy(image), XG_OK);
    XgArena_Destroy(arena);
}

XG_TEST(DrawImageHandle, CrossThreadAccessReturnsWrongThread) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    XgImage image = XG_HANDLE_NULL;
    CHECK_EQ(XgImage_Create(data, &image), XG_OK);

    XgStatus askStatus = XG_OK;
    XgStatus destroyStatus = XG_OK;
    const XgImageData* foreignData = data;  /* 未被写则保持原值 */
    uint32_t foreignVersion = 0xABCDu;
    std::thread worker([&]() {
        askStatus = XgImage_AskData(image, &foreignData, &foreignVersion);
        destroyStatus = XgImage_Destroy(image);
    });
    worker.join();

    /* 负例：跨线程访问 ⇒ XG_WRONG_THREAD，且出参未被写 */
    CHECK_EQ(askStatus, XG_WRONG_THREAD);
    CHECK_EQ(destroyStatus, XG_WRONG_THREAD);
    CHECK(foreignData == data);
    CHECK_EQ(foreignVersion, 0xABCDu);

    /* 对照正例：主线程（创建线程）访问仍然正常 ⇒ 负例没有破坏句柄 */
    const XgImageData* got = nullptr;
    uint32_t version = 0u;
    CHECK_EQ(XgImage_AskData(image, &got, &version), XG_OK);
    CHECK(got == data);
    CHECK_EQ(version, 1u);

    CHECK_EQ(XgImage_Destroy(image), XG_OK);
    XgArena_Destroy(arena);
}

XG_TEST(DrawImageHandle, HandleCarriesPartitionAndGeneration) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    XgImage first = XG_HANDLE_NULL;
    CHECK_EQ(XgImage_Create(data, &first), XG_OK);
    CHECK_EQ(XgHandle_AskPartition(first), XG_DRAW_PARTITION);
    CHECK(XgHandle_AskSlot(first) < 4096u);
    CHECK(XgHandle_AskGen(first) >= 1u);
    CHECK_EQ(XgImage_Destroy(first), XG_OK);

    /* 槽位复用 ⇒ 世代号递增 ⇒ 旧句柄与新句柄**不相等**（ABA 防护） */
    XgImage second = XG_HANDLE_NULL;
    CHECK_EQ(XgImage_Create(data, &second), XG_OK);
    CHECK_EQ(XgHandle_AskPartition(second), XG_DRAW_PARTITION);
    CHECK(!XgHandle_Equal(first, second));
    CHECK_NE(XgHandle_AskGen(first), XgHandle_AskGen(second));

    /* 旧句柄在槽位复用后依然悬空 */
    const XgImageData* got = nullptr;
    CHECK_EQ(XgImage_AskData(first, &got, nullptr), XG_STALE_HANDLE);

    CHECK_EQ(XgImage_Destroy(second), XG_OK);
    XgArena_Destroy(arena);
}

XG_TEST(DrawImageHandle, CreateStopsAtHandleTableQuota) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    const uint32_t base = XgI_DrawStore_Count();
    std::vector<XgImage> handles;
    XgStatus st = XG_OK;
    for (uint32_t i = 0u; i < XG_DRAW_MAX_IMAGES + 8u; ++i) {
        XgImage image = XG_HANDLE_NULL;
        st = XgImage_Create(data, &image);
        if (st != XG_OK) {
            break;
        }
        handles.push_back(image);
    }

    /* 配额耗尽 ⇒ 响亮失败（XG_OOM），不是静默丢弃也不是伪成功 */
    CHECK_EQ(st, XG_OOM);
    CHECK_EQ(handles.size(), XG_DRAW_MAX_IMAGES - base);
    CHECK_EQ(XgI_DrawStore_Count(), XG_DRAW_MAX_IMAGES);

    /* 负例没有把出参写坏 */
    XgImage sentinel = kSentinelImage;
    CHECK_EQ(XgImage_Create(data, &sentinel), XG_OOM);
    CHECK(sentinel == kSentinelImage);

    uint32_t destroyed = 0u;
    for (XgImage image : handles) {
        if (XgImage_Destroy(image) == XG_OK) {
            destroyed += 1u;
        }
    }
    CHECK_EQ(destroyed, handles.size());
    CHECK_EQ(XgI_DrawStore_Count(), base);

    XgArena_Destroy(arena);
}

XG_TEST(DrawImageHandle, ShutdownReleasesTable) {
    XgArena* arena = nullptr;
    XgImageData* data = nullptr;
    CHECK(makeImage(&arena, &data));

    const uint32_t countBefore = XgI_DrawStore_Count();

    /* 先清空一次表，拿到"**表不在**"的内存基线（否则前面用例留下的表会污染比较） */
    CHECK_EQ(XgI_DrawStore_Shutdown(), XG_OK);
    CHECK_EQ(XgI_DrawStore_Count(), 0u);
    XgMemStats base;
    CHECK_EQ(XgMem_Stats(&base), XG_OK);
    const int64_t liveBase = base.liveBytes;

    /* 造 3 个句柄 ⇒ 槽位表与空闲栈重新分配 */
    XgImage images[3] = {XG_HANDLE_NULL, XG_HANDLE_NULL, XG_HANDLE_NULL};
    for (int i = 0; i < 3; ++i) {
        CHECK_EQ(XgImage_Create(data, &images[i]), XG_OK);
    }
    CHECK_EQ(XgI_DrawStore_Count(), countBefore + 3u);
    XgMemStats live;
    CHECK_EQ(XgMem_Stats(&live), XG_OK);
    CHECK(live.liveBytes > liveBase);  /* 表确实占用了内存 */

    /* 再清扫 ⇒ 内存回到基线（槽位表与空闲栈已归还分配器） */
    CHECK_EQ(XgI_DrawStore_Shutdown(), XG_OK);
    CHECK_EQ(XgI_DrawStore_Count(), 0u);
    XgMemStats after;
    CHECK_EQ(XgMem_Stats(&after), XG_OK);
    CHECK_EQ(after.liveBytes, liveBase);

    XgArena_Destroy(arena);
}
