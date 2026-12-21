// SPDX-License-Identifier: GPL-3.0-or-later
#include "plugin_conf.h"

#include "job_files.h"
#include "portable.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <fstream>
#include <iterator>
#include <utility>

namespace cg {

namespace {

std::string upperAscii(std::string s) {
    for (char& c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string at(const std::string& what, int line) {
    std::string s = "line ";
    s += std::to_string(line);
    s += ": ";
    s += what;
    return s;
}

} // namespace

ConfFile parseConf(std::string_view text) {
    ConfFile f;
    f.found = true;
    if (text.substr(0, 3) == "\xEF\xBB\xBF")
        text.remove_prefix(3);
    bool first = true; // no non-skipped line seen yet: the format line may come
    int line = 0;
    while (!text.empty()) {
        const std::size_t nl = text.find('\n');
        std::string_view l = text.substr(0, nl);
        text.remove_prefix(nl == std::string_view::npos ? text.size() : nl + 1);
        ++line;
        if (!l.empty() && l.back() == '\r')
            l.remove_suffix(1);
        if (l.empty() || l[0] == '#')
            continue;
        ConfRow row;
        row.line = line;
        for (std::size_t p = 0;;) {
            const std::size_t t = l.find('\t', p);
            row.fields.emplace_back(l.substr(p, t == std::string_view::npos ? t : t - p));
            if (t == std::string_view::npos)
                break;
            p = t + 1;
        }
        if (first && row.fields[0] == "format") {
            int n = 0;
            const std::string& v = row.fields.size() > 1 ? row.fields[1] : std::string();
            const auto r = std::from_chars(v.data(), v.data() + v.size(), n);
            f.format = (!v.empty() && r.ec == std::errc() && r.ptr == v.data() + v.size() && n > 0) ? n : -1;
        } else {
            f.rows.push_back(std::move(row));
        }
        first = false;
    }
    return f;
}

ConfFile readConf(const std::string& utf8Path) {
    std::ifstream in(fsPath(utf8Path), std::ios::binary);
    if (!in)
        return {};
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad())
        return {};
    return parseConf(text);
}

std::string confBesideSources(const std::string& bundledSourcesDir, std::string_view name) {
    std::string d = bundledSourcesDir;
    while (!d.empty() && (d.back() == '/' || d.back() == '\\'))
        d.pop_back();
    if (d.empty())
        return {};
    const std::size_t cut = d.find_last_of("/\\");
    std::string out = cut == std::string::npos ? std::string() : d.substr(0, cut + 1);
    out += name;
    return out;
}

bool looksLikeGuid(std::string_view s) {
    if (s.size() != 38 || s.front() != '{' || s.back() != '}')
        return false;
    for (std::size_t i = 1; i + 1 < s.size(); ++i) {
        const bool dash = i == 9 || i == 14 || i == 19 || i == 24;
        if (dash ? s[i] != '-' : !std::isxdigit(static_cast<unsigned char>(s[i])))
            return false;
    }
    return true;
}

bool sameGuid(std::string_view a, std::string_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](char x, char y) {
        return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
    });
}

std::vector<std::string> parseRecentPicks(std::string_view text) {
    std::vector<std::string> out;
    while (out.size() < kRecentPicks) {
        const std::size_t comma = text.find(',');
        const std::string_view part = text.substr(0, comma);
        if (looksLikeGuid(part) &&
            std::none_of(out.begin(), out.end(), [&](const std::string& g) { return sameGuid(g, part); }))
            out.emplace_back(part);
        if (comma == std::string_view::npos)
            break;
        text.remove_prefix(comma + 1);
    }
    return out;
}

std::string formatRecentPicks(const std::vector<std::string>& picks) {
    std::string out;
    for (const std::string& g : picks) {
        if (!out.empty())
            out.push_back(',');
        out += g;
    }
    return out;
}

std::vector<std::string> pushRecentPick(std::vector<std::string> picks, std::string_view guid) {
    picks.erase(
        std::remove_if(picks.begin(), picks.end(), [&](const std::string& g) { return sameGuid(g, guid); }),
        picks.end());
    picks.insert(picks.begin(), std::string(guid));
    if (picks.size() > kRecentPicks)
        picks.resize(kRecentPicks);
    return picks;
}

SourceDescriptions descriptionsFrom(const ConfFile& f, std::vector<std::string>& problems) {
    SourceDescriptions out;
    if (f.format > 1) {
        std::string m = "format ";
        m += std::to_string(f.format);
        m += " is newer than 1: read as format 1";
        problems.push_back(std::move(m));
    } else if (f.format < 0)
        problems.push_back("bad format line: read as format 1");
    for (const ConfRow& r : f.rows) {
        if (!looksLikeGuid(r.fields[0])) {
            problems.push_back(at("not a GUID", r.line));
        } else if (r.fields.size() < 2 || r.fields[1].empty()) {
            problems.push_back(at("no text", r.line));
        } else if (!out.emplace(upperAscii(r.fields[0]), r.fields[1]).second) {
            problems.push_back(at("repeated GUID", r.line));
        }
    }
    return out;
}

namespace {

bool parseCoverageKind(std::string_view s, CoverageKind& k) {
    static constexpr std::pair<std::string_view, CoverageKind> kKinds[] = {
        {"single", CoverageKind::Single}, {"multi", CoverageKind::Multi},
        {"patchy", CoverageKind::Patchy}, {"coastal-strip", CoverageKind::CoastalStrip},
        {"global", CoverageKind::Global},
    };
    for (const auto& e : kKinds)
        if (e.first == s) {
            k = e.second;
            return true;
        }
    return false;
}

bool parseDegrees(const std::string& v, double& out) {
    return !v.empty() && parseDouble(v, out);
}

} // namespace

SourceBounds boundsFrom(const ConfFile& f, std::vector<std::string>& problems) {
    SourceBounds out;
    if (f.format > 1) {
        std::string m = "format ";
        m += std::to_string(f.format);
        m += " is newer than 1: read as format 1";
        problems.push_back(std::move(m));
    } else if (f.format < 0)
        problems.push_back("bad format line: read as format 1");
    for (const ConfRow& r : f.rows) {
        CoverageKind kind{};
        if (!looksLikeGuid(r.fields[0])) {
            problems.push_back(at("not a GUID", r.line));
            continue;
        }
        if (r.fields.size() < 2 || !parseCoverageKind(r.fields[1], kind)) {
            problems.push_back(at("unknown kind", r.line));
            continue;
        }
        BBox b;
        if (kind != CoverageKind::Global) {
            if (r.fields.size() < 6 || !parseDegrees(r.fields[2], b.west) ||
                !parseDegrees(r.fields[3], b.south) || !parseDegrees(r.fields[4], b.east) ||
                !parseDegrees(r.fields[5], b.north)) {
                problems.push_back(at("no box", r.line));
                continue;
            }
            if (b.west < -180 || b.west > 180 || b.east < -180 || b.east > 180 || b.south < -90 ||
                b.north > 90 || b.south > b.north) {
                problems.push_back(at("box out of range", r.line));
                continue;
            }
        }
        const auto [it, added] = out.try_emplace(upperAscii(r.fields[0]));
        SourceCoverage& c = it->second;
        if (!added && c.kind != kind) {
            problems.push_back(at("kind differs from the first row of the GUID", r.line));
        } else if (!added && (kind == CoverageKind::Single || kind == CoverageKind::Global)) {
            problems.push_back(at("repeated GUID", r.line));
        } else {
            c.kind = kind;
            if (kind != CoverageKind::Global)
                c.boxes.push_back(b);
        }
    }
    return out;
}

FavouriteSources favouriteSourcesFrom(const ConfFile& f, std::vector<FavouriteProblem>& problems) {
    using Kind = FavouriteProblem::Kind;
    FavouriteSources out;
    if (!f.found) {
        problems.push_back({Kind::FileNotFound});
        return out;
    }
    if (f.format == 0) {
        problems.push_back({Kind::NoFormatLine});
    } else if (f.format != 1) {
        problems.push_back({Kind::UnknownFormat});
        return out;
    }
    std::vector<std::string> seenChart, seenWeather; // upper-cased
    const auto addOnce = [](std::vector<std::string>& list, std::vector<std::string>& seen,
                            const std::string& guid) {
        const std::string key = upperAscii(guid);
        if (std::find(seen.begin(), seen.end(), key) != seen.end())
            return false;
        seen.push_back(key);
        list.push_back(guid);
        return true;
    };
    for (const ConfRow& r : f.rows) {
        if (r.fields.size() < 2) {
            problems.push_back({Kind::TooFewFields, r.line});
            continue;
        }
        const std::string& role = r.fields[0];
        if (role != "chart" && role != "weather" && role != "seamarks") {
            problems.push_back({Kind::UnknownRole, r.line});
        } else if (!looksLikeGuid(r.fields[1])) {
            problems.push_back({Kind::NotGuid, r.line});
        } else if (role == "seamarks") {
            if (!out.seamarks.empty())
                problems.push_back({Kind::SecondSeamarks, r.line});
            else
                out.seamarks = r.fields[1];
        } else {
            const bool chart = role == "chart";
            if (!addOnce(chart ? out.chart : out.weather, chart ? seenChart : seenWeather, r.fields[1]))
                problems.push_back({Kind::Repeated, r.line});
        }
    }
    if (f.rows.empty())
        problems.push_back({Kind::NoEntries});
    return out;
}

std::string favouriteSourcesUrl(std::string_view pluginVersion) {
    std::string s = "https://github.com/Sea-For-Friends/chartgrabber_pi/blob/v";
    s += pluginVersion;
    s += "/data/favourite-sources.conf";
    return s;
}

const SourceCoverage* coverageOf(const SourceBounds& bounds, const std::string& guid) {
    const auto it = bounds.find(upperAscii(guid));
    return it == bounds.end() ? nullptr : &it->second;
}

} // namespace cg
