//==============================================================================
//  XGUI — 示例支撑层
//------------------------------------------------------------------------------
//  文件:   Main.cpp
//  模块:   examples/support（支撑层） / main（支撑层自测）
//  职责:   支撑层的单元测试（FileIO / TextStore / Json / ImageIO）
//  版权:   Copyright (c) 2026 XGUI Project, Apache-2.0
//------------------------------------------------------------------------------
//  说明:
//      **解码器必须对一个"外部生成的" PNG 校验**，不能只自证（编码→解码
//      自洽证明不了解码器能读别人的文件——而读别人的文件才是它的工作）。
//      故本文件内嵌一段由标准 zlib 生成的 2×2 RGBA PNG 参考字节。
//
//      **PNG 编码用 stored（不压缩）deflate**：编码器与解码器的 deflate
//      路径是**不同**的（编码走 stored 分支，解码走 Huffman 分支），
//      两者都被覆盖。
//------------------------------------------------------------------------------
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "FileIO.h"
#include "ImageIO.h"
#include "Json.h"
#include "TextStore.h"

namespace {

int gFailures = 0;
int gChecks = 0;

void Check(bool cond, const char* expr, const char* file, int line) {
    ++gChecks;
    if (!cond) {
        ++gFailures;
        std::printf("    FAIL %s:%d  %s\n", file, line, expr);
    }
}

#define CHECK(cond) Check((cond), #cond, __FILE__, __LINE__)

/// 临时文件路径（测试后删除）。
std::string TempPath(const char* name) {
    return std::string("xgui_support_test_") + name;
}

/// 由标准 zlib 生成的 2×2 RGBA PNG（红/绿/蓝/半透明黄）。
const uint8_t kRefPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x72, 0xB6, 0x0D, 0x24, 0x00, 0x00, 0x00,
    0x14, 0x49, 0x44, 0x41, 0x54, 0x78, 0xDA, 0x63, 0xF8, 0xCF, 0xC0, 0xF0,
    0x1F, 0x0C, 0x81, 0x34, 0x10, 0x30, 0x34, 0x00, 0x00, 0x47, 0x4B, 0x08,
    0x79, 0xC3, 0x25, 0x87, 0xEB, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E,
    0x44, 0xAE, 0x42, 0x60, 0x82};

/* ── FileIO ─────────────────────────────────────────────────────────────── */

void TestFileIO() {
    const std::string path = TempPath("io.txt");
    const std::string text = "hello\nworld\n";

    CHECK(xgsupport::FileWriteText(path, text) == xgsupport::IoStatus::Ok);
    CHECK(xgsupport::PathExists(path));
    CHECK(xgsupport::FileSize(path) == static_cast<int64_t>(text.size()));

    std::string readBack;
    CHECK(xgsupport::FileReadText(path, readBack) == xgsupport::IoStatus::Ok);
    CHECK(readBack == text);

    // 原子写不留临时文件
    std::vector<std::string> entries;
    CHECK(xgsupport::DirList(".", entries) == xgsupport::IoStatus::Ok);
    bool hasTmp = false;
    for (const std::string& e : entries) {
        if (e.find("xgui_support_test_io.txt.tmp-") == 0) {
            hasTmp = true;
        }
    }
    CHECK(!hasTmp);

    CHECK(xgsupport::FileRemove(path) == xgsupport::IoStatus::Ok);
    CHECK(!xgsupport::PathExists(path));
    CHECK(xgsupport::FileReadText(path, readBack) == xgsupport::IoStatus::NotFound);

    // 路径工具
    CHECK(xgsupport::PathBaseName("a/b/c.txt") == "c.txt");
    CHECK(xgsupport::PathDirName("a/b/c.txt") == "a/b");
    CHECK(xgsupport::PathExtension("a/b/c.txt") == ".txt");
    CHECK(xgsupport::PathExtension("a/b/noext") == "");
    CHECK(xgsupport::PathJoin("a", "b") == std::string("a") + "/" + "b");
}

/* ── TextStore ──────────────────────────────────────────────────────────── */

void TestTextStore() {
    // 换行符规范化：CRLF / CR / LF 混合 → 统一为 LF
    xgsupport::TextStore ts;
    ts.SetText("a\r\nb\rc\nd");
    CHECK(ts.Text() == "a\nb\nc\nd");
    CHECK(ts.LineCount() == 4);
    CHECK(ts.Line(0) == "a");
    CHECK(ts.Line(3) == "d");

    // BOM 剥离
    xgsupport::TextStore tsBom;
    tsBom.SetText(std::string("\xEF\xBB\xBF") + "hello");
    CHECK(tsBom.Text() == "hello");
    CHECK(tsBom.Line(0) == "hello");

    // 行号 ↔ 偏移 双向一致
    xgsupport::TextStore ts2;
    ts2.SetText("line0\nline1\nline2\n");
    for (size_t i = 0; i < ts2.LineCount(); ++i) {
        const size_t off = ts2.OffsetOfLine(i);
        CHECK(ts2.LineOfOffset(off) == i);
    }
    CHECK(ts2.LineOfOffset(ts2.Size()) == 3);

    // 写回保留 CRLF
    const std::string path = TempPath("nl.txt");
    xgsupport::TextStore tsCrlf;
    tsCrlf.SetText("x\ny\n");
    CHECK(tsCrlf.SaveFileAs(path, xgsupport::NewlineStyle::CrLf) == xgsupport::IoStatus::Ok);
    std::string raw;
    CHECK(xgsupport::FileReadText(path, raw) == xgsupport::IoStatus::Ok);
    CHECK(raw == "x\r\ny\r\n");
    xgsupport::FileRemove(path);

    // UTF-8 校验：合法中文通过，非法续字节被定位
    xgsupport::TextStore tsUtf;
    tsUtf.SetText("中文abc");
    size_t bad = 0;
    CHECK(tsUtf.ValidateUtf8(bad));

    xgsupport::TextStore tsBad;
    tsBad.SetText(std::string("ok\xC3", 3));  // 截断的 2 字节序列
    CHECK(!tsBad.ValidateUtf8(bad));
    CHECK(bad == 2);
}

/* ── Json ───────────────────────────────────────────────────────────────── */

void TestJson() {
    xgsupport::JsonValue v;
    size_t errPos = 0;
    std::string errMsg;
    const std::string src =
        R"({"name":"demo","n":42,"ok":true,"arr":[1,2,3],"sub":{"x":1.5}})";
    CHECK(xgsupport::JsonValue::Parse(src, v, errPos, errMsg));
    CHECK(v.Type() == xgsupport::JsonType::Object);
    CHECK(v.Get("name").AsString() == "demo");
    CHECK(v.Get("n").AsNumber() == 42.0);
    CHECK(v.Get("ok").AsBool());
    CHECK(v.Get("arr").Size() == 3);
    CHECK(v.Get("arr").At(2).AsNumber() == 3.0);
    CHECK(v.Get("sub").Get("x").AsNumber() == 1.5);
    CHECK(!v.Has("missing"));

    // 往返：序列化再解析应得到同样的结构
    const std::string dumped = v.Dump();
    xgsupport::JsonValue v2;
    CHECK(xgsupport::JsonValue::Parse(dumped, v2, errPos, errMsg));
    CHECK(v2.Dump() == dumped);

    // 非法输入必须报**位置**，而不是静默通过
    CHECK(!xgsupport::JsonValue::Parse("{\"a\":}", v, errPos, errMsg));
    CHECK(!errMsg.empty());

    // 深度限额：64 层以上拒绝
    std::string deep;
    for (int i = 0; i < 70; ++i) deep += "[";
    for (int i = 0; i < 70; ++i) deep += "]";
    CHECK(!xgsupport::JsonValue::Parse(deep, v, errPos, errMsg));

    // 转义往返
    xgsupport::JsonValue esc = xgsupport::JsonValue::Object();
    esc.Set("k", xgsupport::JsonValue(std::string("a\"b\\c\nd")));
    const std::string escDump = esc.Dump();
    xgsupport::JsonValue esc2;
    CHECK(xgsupport::JsonValue::Parse(escDump, esc2, errPos, errMsg));
    CHECK(esc2.Get("k").AsString() == "a\"b\\c\nd");
}

/* ── ImageIO ────────────────────────────────────────────────────────────── */

void TestImageIO() {
    // 解码**外部生成的**参考 PNG（标准 zlib 压缩 + 动态 Huffman）
    std::vector<uint8_t> ref(kRefPng, kRefPng + sizeof(kRefPng));
    xgsupport::Image img;
    xgsupport::ImageError err = xgsupport::ImageError::Ok;
    CHECK(xgsupport::PngDecode(ref, img, err));
    CHECK(img.width == 2);
    CHECK(img.height == 2);
    uint8_t r = 0, g = 0, b = 0, a = 0;
    img.Pixel(0, 0, &r, &g, &b, &a);
    CHECK(r == 255 && g == 0 && b == 0 && a == 255);       // 红
    img.Pixel(1, 0, &r, &g, &b, &a);
    CHECK(r == 0 && g == 255 && b == 0 && a == 255);       // 绿
    img.Pixel(0, 1, &r, &g, &b, &a);
    CHECK(r == 0 && g == 0 && b == 255 && a == 255);       // 蓝
    img.Pixel(1, 1, &r, &g, &b, &a);
    CHECK(r == 255 && g == 255 && b == 0 && a == 128);     // 半透明黄

    // 编码 → 解码 往返（编码走 stored 分支，解码走 inflate）
    const int32_t w = 7;
    const int32_t h = 5;
    std::vector<uint8_t> src(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    for (size_t i = 0; i < src.size(); ++i) {
        src[i] = static_cast<uint8_t>((i * 37u + 11u) & 0xFFu);
    }
    std::vector<uint8_t> png;
    CHECK(xgsupport::PngEncode(w, h, src.data(), png));
    xgsupport::Image back;
    CHECK(xgsupport::PngDecode(png, back, err));
    CHECK(back.width == w && back.height == h);
    CHECK(back.rgba == src);

    // 非法签名必须被拒
    std::vector<uint8_t> bad(kRefPng, kRefPng + sizeof(kRefPng));
    bad[1] = 'X';
    CHECK(!xgsupport::PngDecode(bad, img, err));
    CHECK(err == xgsupport::ImageError::BadSignature);
}

} // namespace

int main() {
    std::printf("[support] FileIO\n");
    TestFileIO();
    std::printf("[support] TextStore\n");
    TestTextStore();
    std::printf("[support] Json\n");
    TestJson();
    std::printf("[support] ImageIO\n");
    TestImageIO();

    std::printf("\n==== xgui support tests ====\n");
    std::printf("checks      : %d\n", gChecks);
    std::printf("failures    : %d\n", gFailures);
    return gFailures == 0 ? 0 : 1;
}
