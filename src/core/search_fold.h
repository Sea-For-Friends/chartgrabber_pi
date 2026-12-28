// SPDX-License-Identifier: GPL-3.0-or-later
// The search of "More sources...": folding of texts to plain letters and the optional file of old or local
// source names. No wx.
#pragma once

#include "plugin_conf.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace cg {

// The form in which the search compares texts (UTF-8 in and out): lower case, Latin letters without accents,
// no apostrophes, hyphens or combining marks, Cyrillic lower case with "yo" as "ye". Each code point maps
// alone, so the fold of a part is a part of the fold. Other code points and bytes that are not UTF-8 are
// copied unchanged.
std::string foldForSearch(std::string_view utf8);

inline constexpr std::uintmax_t kMaxSearchNamesBytes = 256 * 1024; // a larger file is not read

// source-search-names.conf (rows <GUID><TAB><name>, key of the result: GUID upper-cased). The file is
// optional and never throws: a missing file gives no names and no warning; a bad line is skipped. `warning`
// is empty or ONE line that says what was wrong with the file.
SourceDescriptions readSearchNames(const std::string& utf8Path, std::string& warning);

} // namespace cg
