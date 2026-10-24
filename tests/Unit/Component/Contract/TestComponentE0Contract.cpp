/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   TestComponentE0Contract.cpp
 *  模块:   tests（单元测试） / component（E0 族失败契约钉子）
 *  职责:   Component 层 8 处 E0 失败契约的钉子用例（Create 家族 5 + 数量类 3）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **每处三条判据，缺一条就可能恒真**：① 负例（失败 ⇒ 出参**逐字节**未变）
 *      ② 同形正例（同一入口的成功路径 ⇒ 出参确实被写成真实值 ⇒ 证明不是"永远
 *      不写"）③ 量具自检（把"缺陷会写的值"写进副本 ⇒ 逐字节比对**必须报差异**
 *      ⇒ 证明①的"未变"不是恒真断言）。⚠ **哨兵值必须不等于缺陷会写的值**：
 *      Create 家族缺陷写 `nullptr` ⇒ 哨兵取一个**非空**地址；数量类缺陷写 `0` ⇒
 *      哨兵取 `0x5A5A5A5A`。哨兵若恰好等于缺陷写的值 ⇒ "未变"恒真 ⇒ 判据无牙
 *      （AGENTS §3.3 的"恒真断言＝静默缺口"）。
 *
 *      **E1 档必须仍然成立**：容量不足（`XG_OVERFLOW`）那条路径**仍要写出需求数**
 *      ——那是公共头里明写的档位，本次 E0 清扫不得把它一并抹掉 ⇒ 用例显式钉住。
 *
 *      **失败路径靠注入分配器制造**：Create 家族唯一的失败路径是分配失败 ⇒ 用
 *      `XgMem_SetAllocator` 注入"按次失败"的分配器。注入器**自带静态池**（仓内
 *      lint L004 禁裸 malloc/free，接缝只有 src/Core/Mem.cpp 一处）⇒ 不碰 libc。
 *------------------------------------------------------------------------------
 *  依赖:   xgui（公共头）、tests/framework
 *  导出:   无（测试用例注册）
 *  不变量: 无
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-24  rev1  初版（w_e0_2a：E0 族失败契约清扫的钉子用例）
 *============================================================================*/
#include "Framework/Assert.h"
#include "Framework/Runner.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "Component/CodeEditor/CodeEditor.h"
#include "Component/CommandPalette/CommandPalette.h"
#include "Component/FindReplace/FindReplace.h"
#include "Component/PropertyGrid/PropertyGrid.h"
#include "Component/Ribbon/Ribbon.h"

#include "XGUI/Core/Mem.h"
#include "XGUI/Core/Status.h"

namespace {

/* ── 分配失败注入器（自带静态池；不碰 libc 分配器） ────────────────────────── */

/// 注入器状态。
struct AllocPolicy {
    int failAt;  ///< 从第几次**分配**起失败（1 起）；<= 0 表示"从第一次起一律失败"。
    int calls;   ///< 已发生的分配调用次数。
};

/// 静态池容量（须覆盖 CodeEditor 的 256KB 文本缓冲 ＋ 16KB 行偏移 ＋ 结构体）。
constexpr size_t kPoolBytes = 512u * 1024u;
/// 对齐粒度（内核在每块通用堆内存**前**留 16 字节尺寸前缀 ⇒ 基址须 16 对齐）。
constexpr size_t kPoolAlign = 16u;
/// 池中块的登记表长度（一次用例最多同时持有 3 块）。
constexpr int kMaxPoolBlocks = 8;

/// 池中的一个块。
struct PoolBlock {
    unsigned char* base;
    size_t capacity;
    bool used;
};

alignas(16) unsigned char gPool[kPoolBytes];
size_t gPoolUsed = 0;
PoolBlock gBlocks[kMaxPoolBlocks];
int gBlockCount = 0;

/// 注入的分配器：按次失败；成功时从静态池切块。
///
/// @param[in] ptr  原指针（NULL 表示新分配）。
/// @param[in] size 字节数（0 表示释放）。
/// @param[in] user 注入器状态。
/// @return 分配所得的**基址**；失败返回 nullptr。
/// @note ⚠ **必须返回基址本身，不能返回"基址 + 16"**：内核把**尺寸前缀**写在自己
///   拿到的基址处（用户指针 = 基址 + 16）⇒ 返回"基址 + 16"会把前缀顶到块外，
///   释放时内核算出的基址与本表登记的对不上 ⇒ 块永远释放不掉（假泄漏），
///   且块实际少 16 字节（ASan 越界）。契约见 Mem.h 的 XgAllocFn 注释。
/// @note 释放路径只认**本池**的基址（否则会误伤默认分配器的块）。
void* policyAlloc(void* ptr, size_t size, void* user) {
    AllocPolicy* policy = static_cast<AllocPolicy*>(user);
    if (size == 0) {
        for (int i = 0; i < gBlockCount; ++i) {
            if (gBlocks[i].used && gBlocks[i].base == ptr) {
                gBlocks[i].used = false;
                break;
            }
        }
        return nullptr;
    }
    if (ptr != nullptr) {
        return nullptr;  /* 本注入器只服务"分配失败"场景 ⇒ 不支持重分配 */
    }
    ++policy->calls;
    if (policy->failAt <= 0 || policy->calls >= policy->failAt) {
        return nullptr;  /* 注入失败 */
    }
    const size_t need = ((size + kPoolAlign - 1u) / kPoolAlign) * kPoolAlign;
    for (int i = 0; i < gBlockCount; ++i) {
        if (!gBlocks[i].used && gBlocks[i].capacity >= need) {
            gBlocks[i].used = true;
            return gBlocks[i].base;
        }
    }
    if (gPoolUsed + need > kPoolBytes || gBlockCount >= kMaxPoolBlocks) {
        return nullptr;
    }
    unsigned char* base = gPool + gPoolUsed;
    gPoolUsed += need;
    gBlocks[gBlockCount].base = base;
    gBlocks[gBlockCount].capacity = need;
    gBlocks[gBlockCount].used = true;
    ++gBlockCount;
    return base;
}

/// 用例级守卫：进入时装上"按次失败"的分配器，退出时恢复默认分配器。
class FailingAllocScope {
public:
    /// @param[in] failAt 从第几次分配起失败（1 起）。
    explicit FailingAllocScope(int failAt) : policy_{failAt, 0} {
        gPoolUsed = 0;
        gBlockCount = 0;
        memset(gBlocks, 0, sizeof(gBlocks));
        XgMem_SetAllocator(&policyAlloc, &policy_);
    }
    ~FailingAllocScope() {
        XgMem_SetAllocator(nullptr, nullptr);
    }
    FailingAllocScope(const FailingAllocScope&) = delete;
    FailingAllocScope& operator=(const FailingAllocScope&) = delete;

    /// 池中仍存活的块数（失败路径若留下悬挂分配 ⇒ 该数非 0）。
    int liveBlocks() const {
        int live = 0;
        for (int i = 0; i < gBlockCount; ++i) {
            if (gBlocks[i].used) {
                ++live;
            }
        }
        return live;
    }

private:
    AllocPolicy policy_;
};

/* ── 哨兵与逐字节比对 ─────────────────────────────────────────────────────── */

/// 出参哨兵（**非空**：Create 家族缺陷写的是 `nullptr` ⇒ 哨兵若也为空则
/// "未变"恒真 ⇒ 判据无牙）。该存储**绝不会被解引用**，只作地址用。
alignas(8) unsigned char gSentinelStorage[64] = {0};

/// 数量类出参的哨兵值（**非 0**：数量类缺陷写的是 `0`）。
constexpr int32_t kCountSentinel = 0x5A5A5A5A;

/// 造一个"非空、绝不会被解引用"的哨兵指针。
///
/// @tparam T 目标指针类型。
/// @return 哨兵指针。
template <typename T>
T* sentinelPointer() {
    return reinterpret_cast<T*>(gSentinelStorage);
}

/// 判断两个出参**逐字节完全相同**。
///
/// @tparam T 出参类型。
/// @param[in] before 调用前的值。
/// @param[in] after  调用后的值。
/// @return true 表示逐字节相同。
template <typename T>
bool unchanged(const T& before, const T& after) {
    return memcmp(&before, &after, sizeof(T)) == 0;
}

/* ── FindReplace 的最小内存文档 ───────────────────────────────────────────── */

/// 内存文档（宿主角色的最小实现）。
struct MemDoc {
    char text[256];
    size_t length;
};

/// 问文档长度。
XgStatus docLength(void* user, size_t* outLength) {
    MemDoc* doc = static_cast<MemDoc*>(user);
    if (doc == nullptr || outLength == nullptr) {
        return XG_BAD_PARAM;
    }
    *outLength = doc->length;
    return XG_OK;
}

/// 读一段文档。
XgStatus docRead(void* user, size_t offset, size_t count, char* out) {
    MemDoc* doc = static_cast<MemDoc*>(user);
    if (doc == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (offset > doc->length || count > doc->length - offset) {
        return XG_RANGE;
    }
    memcpy(out, doc->text + offset, count);
    return XG_OK;
}

/// 写一段文档（本用例只做等长替换 ⇒ 长度必须相等）。
XgStatus docWrite(void* user, size_t offset, size_t count, const char* text) {
    MemDoc* doc = static_cast<MemDoc*>(user);
    if (doc == nullptr || text == nullptr) {
        return XG_BAD_PARAM;
    }
    if (offset > doc->length || count > doc->length - offset) {
        return XG_RANGE;
    }
    if (strlen(text) != count) {
        return XG_RANGE;  /* 本夹具只支持等长写入 */
    }
    memcpy(doc->text + offset, text, count);
    return XG_OK;
}

/// 造一个内容确定的内存文档。
void initDoc(MemDoc* doc, const char* text) {
    memset(doc, 0, sizeof(*doc));
    const size_t length = strlen(text);
    memcpy(doc->text, text, length);
    doc->length = length;
}

/// 给查找替换实例绑定内存文档。
///
/// @param[in] fr 实例。
/// @param[in] doc 文档。
/// @return 绑定结果。
XgStatus bindDoc(XgFindReplace* fr, MemDoc* doc) {
    XgFindReplaceDocument handle;
    memset(&handle, 0, sizeof(handle));
    handle.structSize = static_cast<int32_t>(sizeof(handle));
    handle.user = doc;
    handle.askLength = &docLength;
    handle.readText = &docRead;
    handle.writeText = &docWrite;
    return XgFindReplace_SetDocument(fr, &handle);
}

/// CodeEditor 的着色回调：整行产出一个 token。
XgStatus tokenizeWhole(void* user, const char* line, int32_t lineLength,
                        XgCodeToken* buf, int32_t cap, int32_t* outCount) {
    (void)user;
    (void)line;
    if (outCount == nullptr) {
        return XG_BAD_PARAM;
    }
    if (cap < 1) {
        *outCount = 1;  /* 容量档：写出需求数 */
        return XG_OVERFLOW;
    }
    if (buf != nullptr) {
        buf[0].start = 0;
        buf[0].length = lineLength;
        buf[0].kind = 7;
    }
    *outCount = 1;
    return XG_OK;
}

}  // namespace

/* ══════════════════════════════════════════════════════════════════════════
 *  ① Create 家族（5 处）：失败路径不得改写出参
 * ══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ComponentE0, RibbonCreateKeepsOutUnchangedOnOOM) {
    /* 同形正例：成功路径确实把实例交出去。 */
    XgRibbon* ok = nullptr;
    CHECK_EQ(XgRibbon_Create(&ok), XG_OK);
    CHECK(ok != nullptr);
    XgRibbon_Destroy(ok);

    /* 负例：分配失败 ⇒ 出参逐字节未变。 */
    XgRibbon* before = sentinelPointer<XgRibbon>();
    XgRibbon* after = before;
    XgStatus st = XG_OK;
    {
        FailingAllocScope scope(1);
        st = XgRibbon_Create(&after);
        CHECK_EQ(scope.liveBlocks(), 0);  /* 失败路径不留悬挂分配 */
    }
    CHECK_EQ(st, XG_OOM);
    CHECK(unchanged(before, after));

    /* 量具自检：模拟缺陷（入口 `*out = nullptr`）⇒ 逐字节比对必须报差异。 */
    XgRibbon* mutated = nullptr;
    CHECK(!unchanged(before, mutated));
}

XG_TEST(ComponentE0, PropertyGridCreateKeepsOutUnchangedOnOOM) {
    /* 同形正例 */
    XgPropertyGrid* ok = nullptr;
    CHECK_EQ(XgPropertyGrid_Create(&ok), XG_OK);
    CHECK(ok != nullptr);
    XgPropertyGrid_Destroy(ok);

    /* 负例 */
    XgPropertyGrid* before = sentinelPointer<XgPropertyGrid>();
    XgPropertyGrid* after = before;
    XgStatus st = XG_OK;
    {
        FailingAllocScope scope(1);
        st = XgPropertyGrid_Create(&after);
        CHECK_EQ(scope.liveBlocks(), 0);
    }
    CHECK_EQ(st, XG_OOM);
    CHECK(unchanged(before, after));

    /* 量具自检 */
    XgPropertyGrid* mutated = nullptr;
    CHECK(!unchanged(before, mutated));
}

XG_TEST(ComponentE0, CommandPaletteCreateKeepsOutUnchangedOnOOM) {
    /* 同形正例 */
    XgCommandPalette* ok = nullptr;
    CHECK_EQ(XgCommandPalette_Create(&ok), XG_OK);
    CHECK(ok != nullptr);
    XgCommandPalette_Destroy(ok);

    /* 负例 */
    XgCommandPalette* before = sentinelPointer<XgCommandPalette>();
    XgCommandPalette* after = before;
    XgStatus st = XG_OK;
    {
        FailingAllocScope scope(1);
        st = XgCommandPalette_Create(&after);
        CHECK_EQ(scope.liveBlocks(), 0);
    }
    CHECK_EQ(st, XG_OOM);
    CHECK(unchanged(before, after));

    /* 量具自检 */
    XgCommandPalette* mutated = nullptr;
    CHECK(!unchanged(before, mutated));
}

XG_TEST(ComponentE0, FindReplaceCreateKeepsOutUnchangedOnOOM) {
    /* 同形正例 */
    XgFindReplace* ok = nullptr;
    CHECK_EQ(XgFindReplace_Create(&ok), XG_OK);
    CHECK(ok != nullptr);
    XgFindReplace_Destroy(ok);

    /* 负例 ①：第一次分配就失败。 */
    XgFindReplace* before = sentinelPointer<XgFindReplace>();
    XgFindReplace* after = before;
    XgStatus st = XG_OK;
    {
        FailingAllocScope scope(1);
        st = XgFindReplace_Create(&after);
        CHECK_EQ(scope.liveBlocks(), 0);
    }
    CHECK_EQ(st, XG_OOM);
    CHECK(unchanged(before, after));

    /* 负例 ②：**第二次**分配失败（结构体已分配 ⇒ 走回滚路径）⇒ 仍不得写
     *   出参，且不得留下悬挂分配。 */
    after = before;
    {
        FailingAllocScope scope(2);
        st = XgFindReplace_Create(&after);
        CHECK_EQ(scope.liveBlocks(), 0);  /* 已分配的结构体必须被回滚释放 */
    }
    CHECK_EQ(st, XG_OOM);
    CHECK(unchanged(before, after));

    /* 量具自检 */
    XgFindReplace* mutated = nullptr;
    CHECK(!unchanged(before, mutated));
}

XG_TEST(ComponentE0, CodeEditorCreateKeepsOutUnchangedOnOOM) {
    /* 同形正例 */
    XgCodeEditor* ok = nullptr;
    CHECK_EQ(XgCodeEditor_Create(&ok), XG_OK);
    CHECK(ok != nullptr);
    XgCodeEditor_Destroy(ok);

    /* 负例 ①：第一次分配失败。 */
    XgCodeEditor* before = sentinelPointer<XgCodeEditor>();
    XgCodeEditor* after = before;
    XgStatus st = XG_OK;
    {
        FailingAllocScope scope(1);
        st = XgCodeEditor_Create(&after);
        CHECK_EQ(scope.liveBlocks(), 0);
    }
    CHECK_EQ(st, XG_OOM);
    CHECK(unchanged(before, after));

    /* 负例 ②：第二次分配失败（文本缓冲分配失败 ⇒ 回滚结构体）。 */
    after = before;
    {
        FailingAllocScope scope(2);
        st = XgCodeEditor_Create(&after);
        CHECK_EQ(scope.liveBlocks(), 0);
    }
    CHECK_EQ(st, XG_OOM);
    CHECK(unchanged(before, after));

    /* 负例 ③：第三次分配失败（行偏移表分配失败 ⇒ 回滚前两块）。 */
    after = before;
    {
        FailingAllocScope scope(3);
        st = XgCodeEditor_Create(&after);
        CHECK_EQ(scope.liveBlocks(), 0);
    }
    CHECK_EQ(st, XG_OOM);
    CHECK(unchanged(before, after));

    /* 量具自检 */
    XgCodeEditor* mutated = nullptr;
    CHECK(!unchanged(before, mutated));
}

/* ══════════════════════════════════════════════════════════════════════════
 *  ② 数量类出参（3 处）：失败路径不得写 `*count` / `*outCount`
 * ══════════════════════════════════════════════════════════════════════════ */

XG_TEST(ComponentE0, FindAllKeepsCountUnchangedOnNotFound) {
    XgFindReplace* fr = nullptr;
    CHECK_EQ(XgFindReplace_Create(&fr), XG_OK);
    if (fr == nullptr) {
        return;
    }

    /* 负例：未绑定文档 ⇒ XG_NOT_FOUND ⇒ `*count` 逐字节未变。 */
    XgFindReplaceMatch matches[4];
    memset(matches, 0, sizeof(matches));
    int32_t before = kCountSentinel;
    int32_t after = before;
    CHECK_EQ(XgFindReplace_FindAll(fr, matches, 4, &after), XG_NOT_FOUND);
    CHECK(unchanged(before, after));

    /* 量具自检：模拟缺陷（`*count = 0`）⇒ 逐字节比对必须报差异。 */
    int32_t mutated = 0;
    CHECK(!unchanged(before, mutated));

    /* 同形正例：绑定文档并设查询 ⇒ 成功路径把真实条数写进 `*count`。 */
    MemDoc doc;
    initDoc(&doc, "hello world hello");
    CHECK_EQ(bindDoc(fr, &doc), XG_OK);
    CHECK_EQ(XgFindReplace_SetQuery(fr, "hello", "bye"), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgFindReplace_FindAll(fr, matches, 4, &count), XG_OK);
    CHECK_EQ(count, 2);

    /* E1 档仍成立：容量不足 ⇒ XG_OVERFLOW 且**已写入需求数**（不得被 E0 抹掉）。 */
    int32_t need = 0;
    CHECK_EQ(XgFindReplace_FindAll(fr, matches, 1, &need), XG_OVERFLOW);
    CHECK_EQ(need, 2);

    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentE0, ReplaceAllKeepsCountUnchangedOnNotFound) {
    XgFindReplace* fr = nullptr;
    CHECK_EQ(XgFindReplace_Create(&fr), XG_OK);
    if (fr == nullptr) {
        return;
    }

    /* 负例：未绑定文档 ⇒ XG_NOT_FOUND ⇒ `*outCount` 逐字节未变。 */
    int32_t before = kCountSentinel;
    int32_t after = before;
    CHECK_EQ(XgFindReplace_ReplaceAll(fr, "zz", &after), XG_NOT_FOUND);
    CHECK(unchanged(before, after));

    /* 量具自检 */
    int32_t mutated = 0;
    CHECK(!unchanged(before, mutated));

    /* 同形正例：绑定文档 ⇒ 成功路径把真实替换次数写进 `*outCount`。 */
    MemDoc doc;
    initDoc(&doc, "aa bb aa");
    CHECK_EQ(bindDoc(fr, &doc), XG_OK);
    CHECK_EQ(XgFindReplace_SetQuery(fr, "aa", "cc"), XG_OK);
    int32_t replaced = 0;
    CHECK_EQ(XgFindReplace_ReplaceAll(fr, "cc", &replaced), XG_OK);
    CHECK_EQ(replaced, 2);
    CHECK(strcmp(doc.text, "cc bb cc") == 0);

    XgFindReplace_Destroy(fr);
}

XG_TEST(ComponentE0, TokenizeLineKeepsCountUnchangedOnNotImplemented) {
    XgCodeEditor* ed = nullptr;
    CHECK_EQ(XgCodeEditor_Create(&ed), XG_OK);
    if (ed == nullptr) {
        return;
    }
    CHECK_EQ(XgCodeEditor_SetText(ed, "alpha\nbeta"), XG_OK);

    /* 负例：未注册着色回调 ⇒ XG_NOT_IMPLEMENTED ⇒ `*count` 逐字节未变。 */
    XgCodeToken token;
    memset(&token, 0, sizeof(token));
    int32_t before = kCountSentinel;
    int32_t after = before;
    CHECK_EQ(XgCodeEditor_TokenizeLine(ed, 0, &token, 1, &after), XG_NOT_IMPLEMENTED);
    CHECK(unchanged(before, after));

    /* 量具自检：模拟缺陷（`*count = 0`）⇒ 逐字节比对必须报差异。 */
    int32_t mutated = 0;
    CHECK(!unchanged(before, mutated));

    /* 同形正例：注册回调 ⇒ 成功路径把真实 token 数写进 `*count`。 */
    CHECK_EQ(XgCodeEditor_SetTokenizer(ed, &tokenizeWhole, nullptr), XG_OK);
    int32_t count = 0;
    CHECK_EQ(XgCodeEditor_TokenizeLine(ed, 1, &token, 1, &count), XG_OK);
    CHECK_EQ(count, 1);
    CHECK_EQ(token.length, 4);

    XgCodeEditor_Destroy(ed);
}
