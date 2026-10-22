/*==============================================================================
 *  XGUI — 工业级自研 GUI 内核引擎
 *------------------------------------------------------------------------------
 *  文件:   FuzzCommon.cpp
 *  模块:   tests（模糊测试） / common（确定性 PRNG · 语料装载 · 变异原语）
 *  职责:   模糊测试公共设施的实现（PRNG / 语料 / 变异 / 自检 / 哈希 / 转储）
 *  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
 *------------------------------------------------------------------------------
 *  说明:
 *      **语料枚举顺序必须确定**：`std::filesystem::directory_iterator` 的遍历
 *      顺序是**实现定义**的 ⇒ 直接用它会让"跑哪些种子"随文件系统而变 ⇒
 *      确定性承诺当场失效。故这里显式按**文件名升序**排序后再交给驱动层。
 *
 *      **变异要"改得动"也要"改得狠"**：`kDigitShift` 只动十进制数字 ⇒ 文本
 *      结构（字段数、记录数）保持可解析，但数值变了 ⇒ 对"结构化种子"
 *      （布局约束图 / 事件流）而言，这正是最有效的变异；`kBitFlip` 等则
 *      用于"打碎结构"的场景。
 *------------------------------------------------------------------------------
 *  依赖:   FuzzCommon.h
 *  导出:   namespace fuzz 的函数实现
 *  不变量: 无（纯函数 + 显式状态）
 *  线程:   单线程
 *------------------------------------------------------------------------------
 *  变更:
 *      2026-10-22  rev1  初版
 *      2026-10-22  rev2  **判据收紧**（F-2 / F-5 / F-8）：
 *                      · `MarkDetects` 改为核对**位置与内容**：同长度类变异
 *                        逐字节核对「其余字节未变」，`kByteDelete` 核对**删掉的
 *                        正是 `mark.offset` 那一字节**，`kChunkRepeat` 核对**重复
 *                        的内容**（原先只看长度差 ⇒ 删错位置、重复错内容都判 true）。
 *                      · `IsKnownStatus` 的白名单按 `include/XGUI/Core/Status.h`
 *                        **全量重生成**（含 Platform 段 15 码）⇒ 改 Status.h 时须同步。
 *============================================================================*/
#include "FuzzCommon.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace fuzz {
namespace {

/// 变异时使用的"填充字节"（0xF0 不出现在 UTF-8 文本里 ⇒ 插入后必为非法序列，
/// 便于"已应用"自检用唯一模式判定）。
constexpr uint8_t kFillByte = 0xF0u;

/// 找一个十进制数字字符的下标（找不到则返回 SIZE_MAX）。
size_t findDigit(const std::vector<uint8_t>& buf) {
    for (size_t i = 0u; i < buf.size(); ++i) {
        if (buf[i] >= static_cast<uint8_t>('0') && buf[i] <= static_cast<uint8_t>('9')) {
            return i;
        }
    }
    return static_cast<size_t>(-1);
}

}  // namespace

uint64_t Rng::next() {
    state_ += 0x9E3779B97F4A7C15ull;
    uint64_t z = state_;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

uint32_t Rng::below(uint32_t bound) {
    if (bound == 0u) {
        return 0u;
    }
    /* 拒绝采样：把 [0, limit) 之外的取值整段丢弃 ⇒ 无模偏差。
     * 拒绝时**继续取同一个序列** ⇒ 仍然完全确定。 */
    const uint32_t limit = 0xFFFFFFFFu - (0xFFFFFFFFu % bound);
    uint32_t value = 0u;
    do {
        value = static_cast<uint32_t>(next() >> 32);
    } while (value >= limit);
    return value % bound;
}

bool LoadSeeds(const std::string& dir, const char* suffix, std::vector<Seed>* out,
               std::string* err) {
    if (out == nullptr || suffix == nullptr) {
        if (err != nullptr) {
            *err = "参数非法";
        }
        return false;
    }
    out->clear();
    std::error_code ec;
    namespace fs = std::filesystem;
    if (!fs::exists(fs::path(dir), ec) || ec) {
        if (err != nullptr) {
            /* ⚠ **只报目录名（basename）**，不报绝对路径 ⇒ 失败输出跨机器一致
             *   （README「确定性的口径」承诺"输出里不含绝对路径"）。 */
            *err = "语料目录不存在：" + fs::path(dir).filename().string();
        }
        return false;
    }
    std::vector<std::string> names;
    for (const fs::directory_entry& entry : fs::directory_iterator(fs::path(dir), ec)) {
        if (!entry.is_regular_file(ec)) {
            continue;
        }
        const std::string name = entry.path().filename().string();
        if (name.size() >= std::strlen(suffix) &&
            name.compare(name.size() - std::strlen(suffix), std::strlen(suffix), suffix) == 0) {
            names.push_back(name);
        }
    }
    /* 排序 ⇒ 枚举顺序确定（directory_iterator 的顺序是实现定义的）。 */
    std::sort(names.begin(), names.end());
    for (const std::string& name : names) {
        const fs::path path = fs::path(dir) / fs::path(name);
        std::FILE* fp = std::fopen(path.string().c_str(), "rb");
        if (fp == nullptr) {
            if (err != nullptr) {
                *err = "无法打开语料文件：" + name;
            }
            return false;
        }
        Seed seed;
        seed.name = name;
        uint8_t buffer[4096];
        size_t got = 0u;
        while ((got = std::fread(buffer, 1u, sizeof(buffer), fp)) > 0u) {
            seed.bytes.insert(seed.bytes.end(), buffer, buffer + got);
        }
        std::fclose(fp);
        out->push_back(seed);
    }
    return true;
}

bool Mutate(std::vector<uint8_t>* buf, Rng* rng, Mutation* kind, MutationMark* mark) {
    if (buf == nullptr || rng == nullptr || kind == nullptr || mark == nullptr) {
        return false;
    }
    const uint32_t pick = rng->below(static_cast<uint32_t>(Mutation::kKindCount));
    Mutation chosen = static_cast<Mutation>(pick);
    /* `kPayloadFlip` 是**靶子专属**种类（通用变异器不产出它）⇒ 通用路径改用
     * 比特翻转，保证"随机种类"始终落在通用变异器的可实现集合里。 */
    if (chosen == Mutation::kPayloadFlip) {
        chosen = Mutation::kBitFlip;
    }
    if (!MutateWithKind(buf, rng, chosen, mark)) {
        return false;
    }
    *kind = chosen;
    return true;
}

bool MutateWithKind(std::vector<uint8_t>* buf, Rng* rng, Mutation kind, MutationMark* mark) {
    if (buf == nullptr || rng == nullptr || mark == nullptr) {
        return false;
    }
    *mark = MutationMark{};
    if (buf->empty()) {
        return false;
    }
    Mutation chosen = kind;
    const size_t size = buf->size();
    bool applied = false;

    switch (chosen) {
        case Mutation::kBitFlip: {
            const size_t at = static_cast<size_t>(rng->below(static_cast<uint32_t>(size)));
            const uint32_t bit = rng->below(8u);
            const uint8_t before = (*buf)[at];
            const uint8_t after = static_cast<uint8_t>(before ^ (1u << bit));
            (*buf)[at] = after;
            mark->offset = at;
            mark->before = before;
            mark->after = after;
            applied = (before != after);
            break;
        }
        case Mutation::kByteSet: {
            const size_t at = static_cast<size_t>(rng->below(static_cast<uint32_t>(size)));
            const uint8_t before = (*buf)[at];
            uint8_t after = static_cast<uint8_t>(rng->below(256u));
            if (after == before) {
                after = static_cast<uint8_t>(before ^ 0x5Au);
            }
            (*buf)[at] = after;
            mark->offset = at;
            mark->before = before;
            mark->after = after;
            applied = (before != after);
            break;
        }
        case Mutation::kByteInsert: {
            const size_t at = static_cast<size_t>(rng->below(static_cast<uint32_t>(size + 1u)));
            const uint8_t after = kFillByte;
            buf->insert(buf->begin() + static_cast<std::ptrdiff_t>(at), after);
            mark->offset = at;
            mark->before = 0u;
            mark->after = after;
            mark->length = 1u;
            applied = true;
            break;
        }
        case Mutation::kByteDelete: {
            const size_t at = static_cast<size_t>(rng->below(static_cast<uint32_t>(size)));
            const uint8_t before = (*buf)[at];
            buf->erase(buf->begin() + static_cast<std::ptrdiff_t>(at));
            mark->offset = at;
            mark->before = before;
            mark->after = 0u;
            mark->length = 1u;
            applied = true;
            break;
        }
        case Mutation::kChunkRepeat: {
            const size_t at = static_cast<size_t>(rng->below(static_cast<uint32_t>(size)));
            size_t span = static_cast<size_t>(rng->below(8u)) + 1u;
            if (at + span > size) {
                span = size - at;
            }
            mark->offset = at;
            mark->before = (*buf)[at];
            mark->after = (*buf)[at];
            mark->length = span;
            buf->insert(buf->begin() + static_cast<std::ptrdiff_t>(at + span),
                        buf->begin() + static_cast<std::ptrdiff_t>(at),
                        buf->begin() + static_cast<std::ptrdiff_t>(at + span));
            applied = true;
            break;
        }
        case Mutation::kDigitShift: {
            const size_t at = findDigit(*buf);
            if (at == static_cast<size_t>(-1)) {
                /* 没有数字 ⇒ 退化为比特翻转（保证"每种变异都能被试到"）。 */
                chosen = Mutation::kBitFlip;
                const size_t pos = static_cast<size_t>(rng->below(static_cast<uint32_t>(size)));
                const uint32_t bit = rng->below(8u);
                const uint8_t before = (*buf)[pos];
                const uint8_t after = static_cast<uint8_t>(before ^ (1u << bit));
                (*buf)[pos] = after;
                mark->offset = pos;
                mark->before = before;
                mark->after = after;
                applied = (before != after);
                break;
            }
            const uint8_t before = (*buf)[at];
            const uint8_t digit = static_cast<uint8_t>(before - static_cast<uint8_t>('0'));
            const uint8_t after = static_cast<uint8_t>('0' + ((digit + 1u) % 10u));
            (*buf)[at] = after;
            mark->offset = at;
            mark->before = before;
            mark->after = after;
            applied = (before != after);
            break;
        }
        default:
            break;
    }
    mark->kind = chosen;
    mark->applied = applied;
    return applied;
}

bool MutatePayloadFlip(std::vector<uint8_t>* buf, Rng* rng, size_t begin, MutationMark* mark) {
    if (buf == nullptr || rng == nullptr || mark == nullptr) {
        return false;
    }
    *mark = MutationMark{};
    if (begin >= buf->size()) {
        return false;
    }
    const size_t span = buf->size() - begin;
    const size_t at = begin + static_cast<size_t>(rng->below(static_cast<uint32_t>(span)));
    const uint32_t bit = rng->below(8u);
    const uint8_t before = (*buf)[at];
    const uint8_t after = static_cast<uint8_t>(before ^ (1u << bit));
    (*buf)[at] = after;
    mark->kind = Mutation::kPayloadFlip;
    mark->offset = at;
    mark->before = before;
    mark->after = after;
    mark->applied = (before != after);
    return mark->applied;
}

bool MarkDetects(const std::vector<uint8_t>& before, const std::vector<uint8_t>& after,
                 const MutationMark& mark) {
    switch (mark.kind) {
        case Mutation::kBitFlip:
        case Mutation::kByteSet:
        case Mutation::kDigitShift:
        case Mutation::kPayloadFlip: {
            /* 模式：改的是 `mark.offset` **那一处**，且**其余字节逐字节未变**
             * ⇒ 改错位置判不出来（原先只看那一处 ⇒ 同长度下无法分辨"改对了位置"）。 */
            if (!mark.applied || mark.before == mark.after) {
                return false;
            }
            if (before.size() != after.size() || mark.offset >= after.size()) {
                return false;
            }
            if (before[mark.offset] != mark.before || after[mark.offset] != mark.after) {
                return false;
            }
            for (size_t i = 0u; i < before.size(); ++i) {
                if (i != mark.offset && before[i] != after[i]) {
                    return false;
                }
            }
            return true;
        }
        case Mutation::kByteInsert: {
            /* 模式：插入的**那一字节**在 `mark.offset`，且**其余字节逐字节未变**
             * （⇒ 插入点与插入内容都被核对，不只看长度差）。 */
            if (!mark.applied || mark.length != 1u || mark.offset > after.size()) {
                return false;
            }
            if (after.size() != before.size() + 1u) {
                return false;
            }
            if (mark.offset < after.size() && after[mark.offset] != mark.after) {
                return false;
            }
            for (size_t i = mark.offset; i < before.size(); ++i) {
                if (after[i + 1u] != before[i]) {
                    return false;
                }
            }
            return true;
        }
        case Mutation::kChunkRepeat: {
            /* 模式：① 原位置的那一段**原样保留**；② 插入的那一段**逐字节等于**
             * 被重复的那一段（原先只比长度差 ⇒ **重复内容从未被验证**）。 */
            if (!mark.applied || mark.length == 0u) {
                return false;
            }
            if (after.size() != before.size() + mark.length) {
                return false;
            }
            const size_t at = mark.offset;
            if (at + mark.length > before.size() || at + 2u * mark.length > after.size()) {
                return false;
            }
            if (std::memcmp(&after[at], &before[at], mark.length) != 0) {
                return false;
            }
            if (std::memcmp(&after[at + mark.length], &before[at], mark.length) != 0) {
                return false;
            }
            return true;
        }
        case Mutation::kByteDelete: {
            /* 模式：删掉的**正是** `mark.offset` 那一字节（且改前内容一致），
             * 且**其余字节逐字节未变**
             * （原先只判"长度少 1" ⇒ **删错位置也判 true**）。 */
            if (!mark.applied || mark.length != 1u) {
                return false;
            }
            if (after.size() + 1u != before.size() || mark.offset >= before.size()) {
                return false;
            }
            if (before[mark.offset] != mark.before) {
                return false;
            }
            size_t j = 0u;
            for (size_t i = 0u; i < before.size(); ++i) {
                if (i == mark.offset) {
                    continue;
                }
                if (j >= after.size() || after[j] != before[i]) {
                    return false;
                }
                ++j;
            }
            return j == after.size();
        }
        default:
            break;
    }
    return false;
}

uint64_t Hash64(const void* data, size_t size, uint64_t seed) {
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    uint64_t hash = 0xCBF29CE484222325ull ^ seed;
    for (size_t i = 0u; i < size; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= 0x100000001B3ull;
    }
    return hash;
}

bool IsKnownStatus(XgStatus st) {
    /* ⚠ **本白名单由 `include/XGUI/Core/Status.h` 枚举生成**（一次性脚本：
     *   `build/wFx/gen_status.py`，枚举 Status.h 里的全部书写形态——字面量、
     *   段+序号、别名——并与本表做差集）。
     *   ⇒ **改 Status.h 时必须同步改本表**（新增状态码 ⇒ 本表缺一个 ⇒ 引擎一旦
     *   返回它即误报 `*_UNKNOWN_STATUS`）。此前本表**漏了 Platform 段的 15 个码**
     *   ⇒ 引擎返回 Platform 码会被误判成"契约外的码"。
     *   顺序与 Status.h 的声明顺序一致（便于逐条比对）。 */
    switch (st) {
        case XG_OK:
        case XG_BAD_PARAM:
        case XG_OOM:
        case XG_STALE_HANDLE:
        case XG_WRONG_PARTITION:
        case XG_NOT_IMPLEMENTED:
        case XG_OVERFLOW:
        case XG_WRONG_THREAD:
        case XG_IN_USE:
        case XG_UNSUPPORTED:
        case XG_TIMEOUT:
        case XG_CANCELLED:
        case XG_QUEUE_FULL:
        case XG_NOT_FOUND:
        case XG_ALREADY_EXISTS:
        case XG_READONLY:
        case XG_RANGE:
        case XG_BUSY:
        case XG_PLATFORM_NO_DISPLAY:
        case XG_PLATFORM_WINDOW_LOST:
        case XG_PLATFORM_BACKEND_FAIL:
        case XG_PLATFORM_NO_SURFACE:
        case XG_PLATFORM_WINDOW_CREATE_FAIL:
        case XG_PLATFORM_SURFACE_LOST:
        case XG_PLATFORM_SCALE_UNSUPPORTED:
        case XG_PLATFORM_THEME_UNAVAILABLE:
        case XG_PLATFORM_CURSOR_UNAVAILABLE:
        case XG_PLATFORM_CLIPBOARD_UNAVAILABLE:
        case XG_PLATFORM_BACKEND_MISMATCH:
        case XG_PLATFORM_DISPLAY_CHANGED:
        case XG_PLATFORM_NO_BACKEND:
        case XG_PLATFORM_VSYNC_UNAVAILABLE:
        case XG_PLATFORM_INPUT_CONTEXT_FAIL:
        case XG_DRAW_EMPTY_PATH:
        case XG_DRAW_UNSUPPORTED_BLEND:
        case XG_DRAW_IMAGE_DECODE:
        case XG_DRAW_IMAGE_LIMIT:
        case XG_DRAW_DEGENERATE:
        case XG_DRAW_IMAGE_OFFSET:
        case XG_TEXT_NO_FONT:
        case XG_TEXT_ENCODING:
        case XG_TEXT_TOO_LONG:
        case XG_TEXT_LAYOUT_LIMIT:
        case XG_TEXT_GLYPH_MISSING:
        case XG_RENDER_BACKEND_LOST:
        case XG_RENDER_NO_TARGET:
        case XG_RENDER_COMMAND_LIMIT:
        case XG_RENDER_TEXTURE_LIMIT:
        case XG_RENDER_GRAPH_CYCLE:
        case XG_RENDER_NO_BATCH:
        case XG_RENDER_DEVICE_RESET:
        case XG_RENDER_PRESENT_FAIL:
        case XG_INPUT_NO_DEVICE:
        case XG_INPUT_NO_IME:
        case XG_INPUT_IME_REJECTED:
        case XG_INPUT_CLIPBOARD_BUSY:
        case XG_INPUT_QUEUE_OVERFLOW:
        case XG_INPUT_KEY_UNMAPPED:
        case XG_INPUT_PHASE_INVALID:
        case XG_INPUT_IME_UNSUPPORTED:
        case XG_INPUT_GESTURE_REJECTED:
        case XG_INPUT_EVENT_REJECTED:
        case XG_INPUT_TOUCH_LIMIT:
        case XG_LAYOUT_CYCLE:
        case XG_LAYOUT_INFEASIBLE:
        case XG_LAYOUT_DEPTH_LIMIT:
        case XG_WIDGET_REPARENTED:
        case XG_WIDGET_STYLE_INVALID:
        case XG_WIDGET_LAYOUT_CONFLICT:
        case XG_WIDGET_STATE_MUTATED:
        case XG_WIDGET_DEPTH_EXCEEDED:
        case XG_WIDGET_BUSY:
        case XG_WIDGET_KIND_LOCKED:
        case XG_WIDGET_HOOK_CONFLICT:
        case XG_WIDGET_VIEW_RANGE_INVALID:
        case XG_APP_IO_OPEN_FAILED:
        case XG_A11Y_NO_SEMANTIC:
        case XG_A11Y_TREE_BROKEN:
        case XG_A11Y_UNSUPPORTED:
        case XG_A11Y_MAPPING_MISSING:
        case XG_A11Y_NOT_REGISTERED:
        case XG_A11Y_ROLE_LOCKED:
            return true;
        default:
            break;
    }
    return false;
}

void FormatHex(const uint8_t* data, size_t size, size_t maxBytes, char* out, size_t outCap) {
    if (out == nullptr || outCap == 0u) {
        return;
    }
    out[0] = '\0';
    if (data == nullptr) {
        return;
    }
    const size_t limit = (size < maxBytes) ? size : maxBytes;
    size_t written = 0u;
    for (size_t i = 0u; i < limit; ++i) {
        /* 每字节 2 个十六进制字符 + 1 个空格 ⇒ 预留 3 字节 + NUL。 */
        if (written + 3u >= outCap) {
            break;
        }
        std::snprintf(out + written, outCap - written, "%02X", static_cast<unsigned>(data[i]));
        written += 2u;
        out[written] = ' ';
        written += 1u;
        out[written] = '\0';
    }
}

}  // namespace fuzz
