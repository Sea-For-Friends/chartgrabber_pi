// SPDX-License-Identifier: GPL-3.0-or-later
#include "search_fold.h"

#include "portable.h"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <iterator>
#include <system_error>
#include <vector>

namespace cg {

namespace {

// Bytes of the UTF-8 sequence at the start of `s` (not empty) and its code point; 0: not UTF-8 (a stray or
// cut sequence, an overlong form, a surrogate, beyond U+10FFFF).
std::size_t decode(std::string_view s, char32_t& cp) {
    const auto lead = static_cast<unsigned char>(s[0]);
    if (lead < 0x80) {
        cp = lead;
        return 1;
    }
    const std::size_t n = lead >= 0xC2 && lead <= 0xDF   ? 2
                          : lead >= 0xE0 && lead <= 0xEF ? 3
                          : lead >= 0xF0 && lead <= 0xF4 ? 4
                                                         : 0;
    if (n == 0 || s.size() < n)
        return 0;
    cp = lead & (0x7Fu >> n);
    for (std::size_t i = 1; i < n; ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if ((c & 0xC0) != 0x80)
            return 0;
        cp = (cp << 6) | (c & 0x3Fu);
    }
    if ((n == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) ||
        (n == 4 && (cp < 0x10000 || cp > 0x10FFFF)))
        return 0;
    return n;
}

bool isUtf8(std::string_view s) {
    while (!s.empty()) {
        char32_t cp = 0;
        const std::size_t n = decode(s, cp);
        if (n == 0)
            return false;
        s.remove_prefix(n);
    }
    return true;
}

// Latin-1 letters and Latin Extended-A as ranges: each entry covers the code points after the previous one up
// to `last`. nullptr: kept as it is (the multiplication and division signs).
struct LatinRange {
    char32_t last;
    const char* plain;
};
constexpr LatinRange kLatin[] = {
    {0x00C5, "a"},  {0x00C6, "ae"}, {0x00C7, "c"},     {0x00CB, "e"},  {0x00CF, "i"},     {0x00D0, "d"},
    {0x00D1, "n"},  {0x00D6, "o"},  {0x00D7, nullptr}, {0x00D8, "o"},  {0x00DC, "u"},     {0x00DD, "y"},
    {0x00DE, "th"}, {0x00DF, "ss"}, {0x00E5, "a"},     {0x00E6, "ae"}, {0x00E7, "c"},     {0x00EB, "e"},
    {0x00EF, "i"},  {0x00F0, "d"},  {0x00F1, "n"},     {0x00F6, "o"},  {0x00F7, nullptr}, {0x00F8, "o"},
    {0x00FC, "u"},  {0x00FD, "y"},  {0x00FE, "th"},    {0x00FF, "y"},  {0x0105, "a"},     {0x010D, "c"},
    {0x0111, "d"},  {0x011B, "e"},  {0x0123, "g"},     {0x0127, "h"},  {0x0131, "i"},     {0x0133, "ij"},
    {0x0135, "j"},  {0x0138, "k"},  {0x0142, "l"},     {0x014B, "n"},  {0x0151, "o"},     {0x0153, "oe"},
    {0x0159, "r"},  {0x0161, "s"},  {0x0167, "t"},     {0x0173, "u"},  {0x0175, "w"},     {0x0178, "y"},
    {0x017E, "z"},  {0x017F, "s"},
};

bool removed(char32_t c) {
    return c == U'\'' || c == U'`' || c == U'-' || c == 0x00B4 || c == 0x02BC || c == 0x2018 || c == 0x2019 ||
           c == 0x2212 || (c >= 0x2010 && c <= 0x2015) || (c >= 0x0300 && c <= 0x036F);
}

void appendTwoBytes(std::string& out, char32_t c) { // U+0080..U+07FF
    out.push_back(static_cast<char>(0xC0 | (c >> 6)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
}

} // namespace

std::string foldForSearch(std::string_view utf8) {
    std::string out;
    out.reserve(utf8.size());
    while (!utf8.empty()) {
        char32_t c = 0;
        std::size_t n = decode(utf8, c);
        if (n == 0) { // one bad byte, kept
            out.push_back(utf8[0]);
            utf8.remove_prefix(1);
            continue;
        }
        const std::string_view bytes = utf8.substr(0, n);
        utf8.remove_prefix(n);
        if (c >= U'A' && c <= U'Z') {
            out.push_back(static_cast<char>(c - U'A' + U'a'));
        } else if (removed(c)) {
            continue;
        } else if (c >= 0x00C0 && c <= 0x017F) {
            const auto* r = std::lower_bound(std::begin(kLatin), std::end(kLatin), c,
                                             [](const LatinRange& e, char32_t v) { return e.last < v; });
            if (r->plain)
                out += r->plain;
            else
                out += bytes;
        } else if (c >= 0x0218 && c <= 0x021B) {
            out.push_back(c <= 0x0219 ? 's' : 't');
        } else if (c >= 0x0400 && c <= 0x045F) {
            if (c <= 0x040F)
                c += 0x50;
            else if (c <= 0x042F)
                c += 0x20;
            appendTwoBytes(out, c == 0x0451 ? 0x0435 : c);
        } else {
            out += bytes;
        }
    }
    return out;
}

SourceDescriptions readSearchNames(const std::string& utf8Path, std::string& warning) {
    warning.clear();
    try {
        const std::filesystem::path path = fsPath(utf8Path);
        std::error_code ec;
        const std::filesystem::file_type type = std::filesystem::status(path, ec).type();
        if (type == std::filesystem::file_type::not_found)
            return {};
        // Only a plain file is opened: a pipe would block, a folder throws on read.
        if (type != std::filesystem::file_type::regular) {
            warning = "not a readable file";
            return {};
        }
        const std::uintmax_t size = std::filesystem::file_size(path, ec);
        if (!ec && size > kMaxSearchNamesBytes) {
            warning = "too large: not read";
            return {};
        }
        ConfFile f = readConf(utf8Path);
        if (!f.found) {
            warning = "cannot be read";
            return {};
        }
        std::vector<std::string> problems;
        std::erase_if(f.rows, [&](const ConfRow& r) {
            if (std::all_of(r.fields.begin(), r.fields.end(), isUtf8))
                return false;
            std::string p = "line ";
            p += std::to_string(r.line);
            p += ": not UTF-8";
            problems.push_back(std::move(p));
            return true;
        });
        SourceDescriptions out = descriptionsFrom(f, problems);
        if (!problems.empty()) {
            warning = std::to_string(problems.size());
            warning += " problem(s), bad lines skipped; first: ";
            warning += problems.front();
        }
        return out;
    } catch (const std::exception&) { // a read error, or no memory
        warning = "cannot be read";
        return {};
    }
}

} // namespace cg
