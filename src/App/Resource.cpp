/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   Resource.cpp
 *  模块:   app（L9 应用与扩展） / resource（资源包与资源查找）
 *  职责:   App/Resource.h 全部导出：资源包的打开/关闭/挂载/卸载与资源查找
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **资源包是不可信输入**：包可能来自网络或用户目录，其内容不得被信任。故解析
 *      受 12 篇 §2 的限额约束（条目数/字节数/路径长度），且限额检查必须在分配
 *      之前——先按声明尺寸分配再检查是无效防护。本层自己做文件 IO：L1 平台层
 *      没有文件 IO 导出（窗口/表面/显示器/主题/剪贴板/光标/输入设备），资源包
 *      是 L9 自己的概念 ⇒ 读文件不依赖 L1。
 *
 *      **包格式（本层定义，文本化以便人工审阅与手工制作）**：
 *      ```
 *      XGUIBUNDLE1\n
 *      <条目数>\n
 *      <资源路径>\n<种类>\n<字节数>\n<字节数个字节的载荷>\n
 *      <资源路径>\n<种类>\n<字节数>\n<字节数个字节的载荷>\n
 *      ...
 *      ```
 *      路径不得含换行；种类是 `XgResourceKind` 的十进制值；载荷是原始字节。
 *      格式非法（魔数不符）⇒ `XG_UNSUPPORTED`；结构损坏 ⇒ `XG_BAD_PARAM`；
 *      超限 ⇒ `XG_OVERFLOW`。
 *
 *      **打开失败用 `XG_APP_IO_OPEN_FAILED`**：公共头的错误码表把"不存在 / 权限
 *      不足 / 格式不符 / 内容损坏"四类打开失败都归到 App 段的
 *      `XG_APP_IO_OPEN_FAILED`（`Core/Status.h` 段内序号 1）。理由：报
 *      `XG_NOT_FOUND` 会让宿主以为"文件不存在"从而错误地创建它 ⇒ "查找失败"
 *      与"打开失败"必须用不同的码；"查找失败"路径（资源不存在）仍用
 *      `XG_NOT_FOUND`。查找顺序为"后挂载优先"：显式路径 → 资源包（后挂载的
 *      优先）→ 内置资源 → 失败（12 篇 §2 / 25 篇 §6.5）。所有权三态：挂载包
 *      的内容是 borrowed（随包卸载失效）；由 `XgResource_ReadBytes` 读出的是
 *      owned（写进调用方的缓冲）。混用这两种是悬垂指针的头号来源。
 *      `XgResource_ReadBytes` 与厂内两段式文本交付同口径（`XgI_CopyTwoStage`，
 *      见 `Platform/Internal/SurfaceImpl.h`）：
 *        · 资源内容恒以 NUL 结尾（与 `XgResource_Find` 的借用视图同形）⇒
 *          需求字节数 = 载荷字节数 + 1；
 *        · 两段式查询（buf=NULL 且 cap=0）写 `len` = 需求字节数（含结尾 NUL），
 *          返回 XG_OK；
 *        · 缓冲不足（cap < 需求字节数）⇒ XG_OVERFLOW，`len` 写需求字节数；
 *        · 成功 ⇒ 拷贝载荷 + NUL，`len` 写实际长度（不含结尾 NUL）。
 *      ⚠ 口径反了会静默越界：若把"需求字节数"报成载荷字节数，调用方按两段式
 *      分配到的缓冲恰好装不下结尾 NUL ⇒ 写 NUL 时越界 1 字节；反之若拷贝时不
 *      补 NUL，调用方按 strcmp 读就会读到缓冲外的垃圾。
 *------------------------------------------------------------------------------
 *  依赖:   app/internal/appstore、app/internal/apptypes、app/resource、
 *          core/handle、core/mem
 *  导出:   XgResource_Open/Close/Mount/Unmount/Find/ReadBytes
 *  不变量: 同一路径至多挂载一次；包内容在卸载前保持有效（borrowed）；
 *          解析限额检查一律在分配之前
 *  线程:   thread-affine（资源表归属宿主线程）
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-21  rev1  初版（L9 应用层真实实现：资源包与资源查找）
 *      2026-10-21  rev2  修 ReadBytes 的两段式口径：内容补 NUL 结尾、查询与
 *                       溢出报"含结尾 NUL 的需求字节数"（与 XgI_CopyTwoStage
 *                       同口径；此前报载荷字节数且不补 NUL ⇒ 调用方按两段式
 *                       分配会差 1 字节，strcmp 读会越界）
 *      2026-10-23  rev3  盒式头「说明」按 01 篇 §3.1 压为 3 段（D-14）
 *      2026-10-24  rev4  E0 失败契约：翻译命中结果先落本地、成功才交出（失败不写出参）
 *      2026-10-24  rev5  条目路径越限改回**限额码** `XG_OVERFLOW`（此前落到
 *                       `goto broken` ⇒ 报"内容损坏"码 `XG_APP_IO_OPEN_FAILED`，
 *                       与公共头 `@retval XG_OVERFLOW` 承诺不符 ⇒ 越限被误报成包坏了）
 *============================================================================*/
#include "App/Internal/AppStore.h"
#include "App/Internal/AppTypes.h"

#include <stdio.h>
#include <string.h>

#include "XGUI/App/Resource.h"
#include "XGUI/Core/Handle.h"
#include "XGUI/Core/Mem.h"

namespace {

/* ── 内置资源（静态字面量：借用视图永久有效） ──────────────────────────── */
struct BuiltinResource {
    const char* path;
    uint32_t    kind;
    const char* data;
    uint32_t    bytes;
};

const char kBuiltinEn[] =
    "app.ok=OK\n"
    "app.cancel=Cancel\n"
    "app.yes=Yes\n"
    "app.no=No\n"
    "app.close=Close\n";
const char kBuiltinZh[] =
    "app.ok=\xE7\xA1\xAE\xE5\xAE\x9A\n"
    "app.cancel=\xE5\x8F\x96\xE6\xB6\x88\n"
    "app.yes=\xE6\x98\xAF\n"
    "app.no=\xE5\x90\xA6\n"
    "app.close=\xE5\x85\xB3\xE9\x97\xAD\n";

const BuiltinResource kBuiltins[] = {
    {"locale/en.txt", XG_RESOURCE_TEXT, kBuiltinEn, static_cast<uint32_t>(sizeof(kBuiltinEn) - 1u)},
    {"locale/zh-Hans.txt", XG_RESOURCE_TEXT, kBuiltinZh, static_cast<uint32_t>(sizeof(kBuiltinZh) - 1u)},
};

constexpr int32_t kBuiltinCount =
    static_cast<int32_t>(sizeof(kBuiltins) / sizeof(kBuiltins[0]));

/* ── 包格式解析器 ───────────────────────────────────────────────────────── */
struct BundleParser {
    const uint8_t* data;
    size_t         size;
    size_t         pos;
};

/// 读一行（不含换行）；返回 false 表示已到末尾或行过长。
bool readLine(BundleParser* p, const char** line, size_t* len) {
    if (p->pos >= p->size) {
        return false;
    }
    const size_t start = p->pos;
    while (p->pos < p->size && p->data[p->pos] != '\n') {
        p->pos += 1u;
    }
    if (p->pos >= p->size) {
        return false;  /* 末行没有换行 ⇒ 结构损坏 */
    }
    *line = reinterpret_cast<const char*>(p->data + start);
    *len = p->pos - start;
    p->pos += 1u;
    return true;
}

/// 解析十进制无符号数（不接受符号、不接受空串、不溢出）。
bool readDecimal(BundleParser* p, uint64_t* out) {
    const char* line = nullptr;
    size_t len = 0u;
    if (!readLine(p, &line, &len) || len == 0u || len > 20u) {
        return false;
    }
    uint64_t value = 0u;
    for (size_t i = 0; i < len; ++i) {
        if (line[i] < '0' || line[i] > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(line[i] - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return false;  /* 溢出 */
        }
        value = value * 10u + digit;
    }
    *out = value;
    return true;
}

/// 复制一段**已知长度**的字节（源**不必**是 NUL 结尾的）。
///
/// ⚠ **为什么不能直接用 `XgI_AppStore_CopyText`**：它按 `strlen` 取长度，而包
///   解析出来的行是**长度已知、但没有 NUL 结尾**的切片 ⇒ `strlen` 会一路读到
///   文件末尾，把后续的种类/长度/载荷全吞进路径里（实测踩中：路径变成
///   "icons/logo.txt\n6\n14\nhello-resource\n" ⇒ 查找永远命中不了）。
XgStatus copyBytes(const char* src, size_t len, uint32_t maxBytes, char** out) {
    if (src == nullptr || out == nullptr) {
        return XG_BAD_PARAM;
    }
    if (len == 0u || len > maxBytes) {
        return XG_RANGE;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(len + 1u, &mem);
    if (st != XG_OK) {
        return st;
    }
    char* buf = static_cast<char*>(mem);
    memcpy(buf, src, len);
    buf[len] = '\0';
    *out = buf;
    return XG_OK;
}

/// 读整个文件（**限额前置**：先问文件大小，超限直接失败，不分配）。
XgStatus readWholeFile(const char* path, uint8_t** out, uint32_t* outBytes) {
    FILE* fp = fopen(path, "rb");
    if (fp == nullptr) {
        return XG_APP_IO_OPEN_FAILED;  /* 打不开（不存在/权限不足） */
    }
    if (fseek(fp, 0L, SEEK_END) != 0) {
        fclose(fp);
        return XG_APP_IO_OPEN_FAILED;
    }
    const long size = ftell(fp);
    if (size < 0L) {
        fclose(fp);
        return XG_APP_IO_OPEN_FAILED;
    }
    if (static_cast<uint64_t>(size) > static_cast<uint64_t>(XG_APP_MAX_BUNDLE_BYTES)) {
        fclose(fp);
        return XG_OVERFLOW;  /* 超限：分配之前就拒绝 */
    }
    if (fseek(fp, 0L, SEEK_SET) != 0) {
        fclose(fp);
        return XG_APP_IO_OPEN_FAILED;
    }
    void* mem = nullptr;
    const XgStatus st = XgMem_Alloc(static_cast<size_t>(size) + 1u, &mem);
    if (st != XG_OK) {
        fclose(fp);
        return st;
    }
    uint8_t* buffer = static_cast<uint8_t*>(mem);
    const size_t got = (size > 0) ? fread(buffer, 1u, static_cast<size_t>(size), fp) : 0u;
    fclose(fp);
    if (got != static_cast<size_t>(size)) {
        XgMem_Free(buffer);
        return XG_APP_IO_OPEN_FAILED;  /* 短读：文件损坏 */
    }
    buffer[got] = 0u;
    *out = buffer;
    *outBytes = static_cast<uint32_t>(got);
    return XG_OK;
}

/// 解析包内容（限额检查在分配之前）。
XgStatus parseBundle(const uint8_t* data, uint32_t size, XgAppBundleEntry** outEntries,
                     uint32_t* outCount) {
    BundleParser parser;
    parser.data = data;
    parser.size = size;
    parser.pos = 0u;

    const char* magic = nullptr;
    size_t magicLen = 0u;
    if (!readLine(&parser, &magic, &magicLen)) {
        return XG_APP_IO_OPEN_FAILED;  /* 内容损坏：连魔数行都读不出来 */
    }
    if (magicLen != strlen(XG_APP_BUNDLE_MAGIC) ||
        memcmp(magic, XG_APP_BUNDLE_MAGIC, magicLen) != 0) {
        return XG_APP_IO_OPEN_FAILED;  /* 不是本层的包格式（格式不符） */
    }
    uint64_t entryCount = 0u;
    if (!readDecimal(&parser, &entryCount)) {
        return XG_APP_IO_OPEN_FAILED;  /* 内容损坏 */
    }
    if (entryCount > XG_APP_MAX_BUNDLE_ENTRIES) {
        return XG_OVERFLOW;
    }

    XgAppBundleEntry* entries = nullptr;
    if (entryCount > 0u) {
        void* mem = nullptr;
        const XgStatus st =
            XgMem_Alloc(static_cast<size_t>(entryCount) * sizeof(XgAppBundleEntry), &mem);
        if (st != XG_OK) {
            return st;
        }
        entries = static_cast<XgAppBundleEntry*>(mem);
        memset(entries, 0, static_cast<size_t>(entryCount) * sizeof(XgAppBundleEntry));
    }

    uint64_t totalBytes = 0u;
    for (uint64_t i = 0; i < entryCount; ++i) {
        const char* pathLine = nullptr;
        size_t pathLen = 0u;
        if (!readLine(&parser, &pathLine, &pathLen)) {

            goto broken;
        }
        if (pathLen == 0u) {
            goto broken;  /* 结构损坏：路径为空行 */
        }
        if (pathLen > XG_APP_MAX_PATH_BYTES) {
            goto overflow;  /* 第四类限额：路径越限（12 篇 §2）⇒ 与其余三条限额同码 */
        }
        uint64_t kind = 0u;
        if (!readDecimal(&parser, &kind)) {

            goto broken;
        }
        if (kind > XG_RESOURCE_RAW) {
            goto broken;
        }
        uint64_t bytes = 0u;
        if (!readDecimal(&parser, &bytes)) {

            goto broken;
        }
        if (bytes > XG_APP_MAX_ENTRY_BYTES) {
            goto overflow;
        }
        totalBytes += bytes;
        if (totalBytes > XG_APP_MAX_BUNDLE_BYTES) {
            goto overflow;
        }
        if (parser.pos + bytes + 1u > parser.size) {

            goto broken;
        }
        char* pathCopy = nullptr;
        const XgStatus cst = copyBytes(pathLine, pathLen, XG_APP_MAX_PATH_BYTES, &pathCopy);
        if (cst != XG_OK) {
            goto broken;
        }
        void* dataMem = nullptr;
        const XgStatus dst =
            XgMem_Alloc(static_cast<size_t>(bytes) + 1u, &dataMem);
        if (dst != XG_OK) {
            XgMem_Free(pathCopy);
            goto broken;
        }
        uint8_t* dataCopy = static_cast<uint8_t*>(dataMem);
        if (bytes > 0u) {
            memcpy(dataCopy, parser.data + parser.pos, static_cast<size_t>(bytes));
        }
        dataCopy[bytes] = 0u;
        parser.pos += static_cast<size_t>(bytes);
        if (parser.pos >= parser.size || parser.data[parser.pos] != '\n') {

            XgMem_Free(pathCopy);
            XgMem_Free(dataCopy);
            goto broken;
        }
        parser.pos += 1u;
        entries[i].path = pathCopy;
        entries[i].kind = static_cast<uint32_t>(kind);
        entries[i].bytes = static_cast<uint32_t>(bytes);
        entries[i].data = dataCopy;
    }

    *outEntries = entries;
    *outCount = static_cast<uint32_t>(entryCount);
    return XG_OK;

broken:
    if (entries != nullptr) {
        for (uint64_t i = 0; i < entryCount; ++i) {
            XgMem_Free(entries[i].path);
            XgMem_Free(entries[i].data);
        }
        XgMem_Free(entries);
    }
    return XG_APP_IO_OPEN_FAILED;  /* 内容损坏（与"不存在/权限不足"同属打开失败） */

overflow:
    if (entries != nullptr) {
        for (uint64_t i = 0; i < entryCount; ++i) {
            XgMem_Free(entries[i].path);
            XgMem_Free(entries[i].data);
        }
        XgMem_Free(entries);
    }
    return XG_OVERFLOW;
}

/// 查内置资源。
const BuiltinResource* findBuiltin(const char* path) {
    for (int32_t i = 0; i < kBuiltinCount; ++i) {
        if (strcmp(kBuiltins[i].path, path) == 0) {
            return &kBuiltins[i];
        }
    }
    return nullptr;
}

/// 统一查找：资源包（后挂载优先）→ 内置资源。
XgStatus lookupResource(const char* path, const uint8_t** data, uint32_t* bytes,
                         uint32_t* kind) {
    if (path == nullptr || data == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    XgStatus st = XgI_AppMount_Lookup(path, data, bytes, kind);
    if (st != XG_OK) {
        const BuiltinResource* builtin = findBuiltin(path);
        if (builtin != nullptr) {
            *data = reinterpret_cast<const uint8_t*>(builtin->data);
            if (bytes != nullptr) {
                *bytes = builtin->bytes;
            }
            if (kind != nullptr) {
                *kind = builtin->kind;
            }
            st = XG_OK;
        }
    }
    XgI_App_Unlock();
    return st;
}

/// 取文本条目的语言限定（路径形如 "locale/<lang>/xxx.txt" ⇒ "<lang>"；否则空）。
const char* textLanguageOf(const char* path) {
    static const char kPrefix[] = "locale/";
    if (path == nullptr) {
        return "";
    }
    if (strncmp(path, kPrefix, strlen(kPrefix)) != 0) {
        return "";
    }
    const char* rest = path + strlen(kPrefix);
    const char* slash = strchr(rest, '/');
    if (slash == nullptr || slash == rest) {
        return "";
    }
    return rest;  /* 调用方只取到 '/' 之前的一段 */
}

}  // namespace

/* ── 公共导出 ───────────────────────────────────────────────────────────── */
XgStatus XgResource_Open(const char* path, XgResourceBundle* out) {
    if (path == nullptr || out == nullptr || path[0] == '\0') {
        return XG_BAD_PARAM;
    }
    if (strlen(path) > XG_APP_MAX_PATH_BYTES) {
        return XG_OVERFLOW;  /* 路径超出限额（12 篇 §2） */
    }
    uint8_t* raw = nullptr;
    uint32_t rawBytes = 0u;
    XgStatus st = readWholeFile(path, &raw, &rawBytes);
    if (st != XG_OK) {
        return st;
    }
    XgAppBundleEntry* entries = nullptr;
    uint32_t count = 0u;
    st = parseBundle(raw, rawBytes, &entries, &count);
    XgMem_Free(raw);
    if (st != XG_OK) {
        return st;
    }

    XgI_App_Lock();
    XgHandle handle = XG_HANDLE_NULL;
    st = XgI_AppStore_Create(XG_APP_OBJ_BUNDLE, &handle);
    if (st != XG_OK) {
        XgI_App_Unlock();
        if (entries != nullptr) {
            for (uint32_t i = 0; i < count; ++i) {
                XgMem_Free(entries[i].path);
                XgMem_Free(entries[i].data);
            }
            XgMem_Free(entries);
        }
        return st;
    }
    XgAppSlot* slot = nullptr;
    st = XgI_AppStore_Resolve(handle, XG_APP_OBJ_BUNDLE, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    st = XgI_AppStore_CopyText(path, XG_APP_MAX_PATH_BYTES, &slot->bundle.path);
    if (st != XG_OK) {
        XgI_AppStore_Destroy(handle);
        XgI_App_Unlock();
        return st;
    }
    slot->bundle.entries = entries;
    slot->bundle.count = count;
    slot->bundle.mounted = false;

    *out = handle;
    XgI_App_Unlock();
    return XG_OK;
}

XgStatus XgResource_Close(XgResourceBundle bundle) {
    XgI_App_Lock();
    XgAppSlot* slot = nullptr;
    const XgStatus st = XgI_AppStore_Resolve(bundle, XG_APP_OBJ_BUNDLE, &slot);
    if (st != XG_OK) {
        XgI_App_Unlock();
        return st;
    }
    if (slot->bundle.mounted) {
        XgI_App_Unlock();
        return XG_IN_USE;  /* 仍处于挂载状态（须先卸载） */
    }
    const XgStatus dst = XgI_AppStore_Destroy(bundle);
    XgI_App_Unlock();
    return dst;
}

XgStatus XgResource_Mount(XgResourceBundle bundle) {
    XgI_App_Lock();
    const XgStatus st = XgI_AppMount_Attach(bundle);
    XgI_App_Unlock();
    return st;
}

XgStatus XgResource_Unmount(XgResourceBundle bundle) {
    XgI_App_Lock();
    const XgStatus st = XgI_AppMount_Detach(bundle);
    XgI_App_Unlock();
    return st;
}

const void* XgResource_Find(const char* path, XgResourceKind* kind) {
    if (path == nullptr) {
        return nullptr;
    }
    const uint8_t* data = nullptr;
    uint32_t bytes = 0u;
    uint32_t foundKind = XG_RESOURCE_UNKNOWN;
    if (lookupResource(path, &data, &bytes, &foundKind) != XG_OK) {
        return nullptr;
    }
    if (kind != nullptr) {
        *kind = static_cast<XgResourceKind>(foundKind);
    }
    return data;  /* borrowed：随包卸载失效 */
}

XgStatus XgResource_ReadBytes(const char* path, void* buf, int32_t cap, int32_t* len) {
    if (path == nullptr) {
        return XG_BAD_PARAM;
    }
    const uint8_t* data = nullptr;
    uint32_t bytes = 0u;
    const XgStatus st = lookupResource(path, &data, &bytes, nullptr);
    if (st != XG_OK) {
        return st;  /* XG_NOT_FOUND：资源不存在 */
    }
    /* **需求字节数含结尾 NUL**（与厂内两段式文本交付 `XgI_CopyTwoStage` 同口径）：
     * 资源内容恒以 NUL 结尾（与 `XgResource_Find` 的借用视图同形）⇒ 需求 = 载荷 + 1。
     * 条目字节上限 1 MiB（XG_APP_MAX_ENTRY_BYTES）⇒ 不会溢出 int32。 */
    const int32_t need = static_cast<int32_t>(bytes) + 1;
    if (buf == nullptr) {
        /* 两段式查询：只有 (buf == NULL 且 cap == 0) 是合法组合（公共头的
         * 两段式约定）；buf 为空但 cap 非 0 ⇒ 组合非法。 */
        if (cap != 0) {
            return XG_BAD_PARAM;
        }
        if (len != nullptr) {
            *len = need;  /* 需求长度（含结尾 NUL） */
        }
        return XG_OK;
    }
    if (cap <= 0) {
        return XG_BAD_PARAM;  /* buf 非空但 cap <= 0 */
    }
    if (cap < need) {
        if (len != nullptr) {
            *len = need;  /* 需求长度（含结尾 NUL） */
        }
        return XG_OVERFLOW;
    }
    if (bytes > 0u) {
        memcpy(buf, data, bytes);
    }
    static_cast<uint8_t*>(buf)[bytes] = 0u;  /* 结尾 NUL（len 不含它） */
    if (len != nullptr) {
        *len = static_cast<int32_t>(bytes);  /* 实际长度（不含结尾 NUL） */
    }
    return XG_OK;
}

/* ── 层内：翻译条目查找 ─────────────────────────────────────────────────── */
XgStatus XgI_Resource_FindTranslation(const char* language, const char* key, const char** text,
                                      uint32_t* bytes) {
    if (language == nullptr || key == nullptr || text == nullptr) {
        return XG_BAD_PARAM;
    }
    XgI_App_Lock();
    const uint32_t mountCount = XgI_AppMount_Count();
    XgStatus result = XG_NOT_FOUND;
    /* ⚠ **命中结果先落本地、成功才交出**（E0 通则）：失败时 `*text` / `*bytes`
       必须**逐字节**保持调用方传入的原样 ⇒ 查找过程中不直接写调用方的出参，
       只在确认命中（`result == XG_OK`）之后一次性交出。 */
    const char* foundText = nullptr;
    uint32_t foundBytes = 0u;
    for (uint32_t m = mountCount; m > 0u && result != XG_OK; --m) {
        XgHandle bundle = XG_HANDLE_NULL;
        if (XgI_AppMount_BundleAt(m - 1u, &bundle) != XG_OK) {
            continue;
        }
        for (uint32_t e = 0; e < 4096u; ++e) {
            const char* path = nullptr;
            const uint8_t* data = nullptr;
            uint32_t size = 0u;
            uint32_t kind = 0u;
            if (XgI_AppMount_EntryAt(bundle, e, &path, &data, &size, &kind) != XG_OK) {
                break;
            }
            if (kind != XG_RESOURCE_TEXT || data == nullptr) {
                continue;
            }
            /* 语言限定：路径形如 "locale/<lang>/xxx.txt" */
            const char* qualifier = textLanguageOf(path);
            if (qualifier[0] != '\0') {
                const size_t qlen = strcspn(qualifier, "/");
                if (language[0] == '\0' || strncmp(qualifier, language, qlen) != 0) {
                    continue;  /* 该条目不属于当前语言 */
                }
            }
            /* 按行扫描 "key=value" */
            size_t pos = 0u;
            while (pos < size) {
                size_t end = pos;
                while (end < size && data[end] != '\n') {
                    end += 1u;
                }
                const size_t lineLen = end - pos;
                const char* line = reinterpret_cast<const char*>(data + pos);
                const char* eq = static_cast<const char*>(memchr(line, '=', lineLen));
                if (eq != nullptr) {
                    const size_t keyLen = static_cast<size_t>(eq - line);
                    if (keyLen == strlen(key) && memcmp(line, key, keyLen) == 0) {
                        const size_t valueLen = lineLen - keyLen - 1u;
                        foundText = eq + 1;
                        foundBytes = static_cast<uint32_t>(valueLen);
                        result = XG_OK;
                        break;
                    }
                }
                pos = end + 1u;
            }
            if (result == XG_OK) {
                break;
            }
        }
    }
    XgI_App_Unlock();
    if (result != XG_OK) {
        return result;  /* 失败路径：**不写**出参（E0 通则） */
    }
    *text = foundText;
    if (bytes != nullptr) {
        *bytes = foundBytes;
    }
    return XG_OK;
}
