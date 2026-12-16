// SPDX-License-Identifier: GPL-3.0-or-later
#include "job_files.h"

#include "geo_math.h"
#include "portable.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <map>
#include <sstream>

namespace cg {

namespace {

std::optional<int> parseInt(std::string_view t) {
    int v = 0;
    const auto r = std::from_chars(t.data(), t.data() + t.size(), v);
    if (t.empty() || r.ec != std::errc() || r.ptr != t.data() + t.size()) {
        return std::nullopt;
    }
    return v;
}

std::string bboxText(const BBox& b) {
    return formatNumber(b.west, 8) + ',' + formatNumber(b.south, 8) + ',' + formatNumber(b.east, 8) + ',' +
           formatNumber(b.north, 8);
}

std::optional<BBox> parseBBox(std::string_view text) {
    double v[4];
    for (int i = 0; i < 4; ++i) {
        const auto comma = text.find(',');
        const std::string_view part = text.substr(0, comma);
        if (part.empty() || (i < 3) != (comma != std::string_view::npos)) {
            return std::nullopt;
        }
        if (!parseDouble(part, v[i])) {
            return std::nullopt;
        }
        text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
    }
    return BBox{v[0], v[1], v[2], v[3]};
}

std::string oneLine(std::string v) {
    std::replace(v.begin(), v.end(), '\n', ' ');
    std::replace(v.begin(), v.end(), '\r', ' ');
    return v;
}

void addIf(std::vector<std::string>& v, const char* flag, const std::string& value) {
    if (!value.empty()) {
        v.emplace_back(flag);
        v.push_back(value);
    }
}

constexpr const char* kStateNames[] = {"running", "complete", "missing", "interrupted", "failed"};

std::string xmlEscape(const std::string& s) {
    std::string out;
    for (const char c : s) {
        switch (c) {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        case '"':
            out += "&quot;";
            break;
        case '\'':
            out += "&apos;";
            break;
        default:
            // Control characters are not allowed in XML 1.0 (tab, CR and LF included here: a name is one
            // line).
            out += static_cast<unsigned char>(c) < 0x20 || c == 0x7f ? ' ' : c;
        }
    }
    return out;
}

} // namespace

std::string formatNumber(double value, int decimals) {
    std::ostringstream os;
    os.imbue(std::locale::classic());
    os << std::fixed << std::setprecision(decimals) << value;
    return os.str();
}

bool parseDouble(std::string_view text, double& out) {
    // The stream accepts a leading space and '+' that from_chars refuses, and has no inf / nan.
    std::string_view body = text.substr(0, 1) == "-" ? text.substr(1) : text;
    std::string low(body);
    for (char& c : low) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (low == "inf" || low == "infinity" || low == "nan" ||
        (low.size() >= 5 && low.compare(0, 4, "nan(") == 0 && low.back() == ')' &&
         std::all_of(low.begin() + 4, low.end() - 1,
                     [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }))) {
        const bool inf = low[0] == 'i';
        out = inf ? HUGE_VAL : std::nan("");
        if (text.size() != body.size()) {
            out = -out;
        }
        return true;
    }
    if (body.empty() || !(std::isdigit(static_cast<unsigned char>(body[0])) || body[0] == '.')) {
        return false;
    }
    // libc++ streams accept hex floats ("0x10", "0X1p3"); from_chars does not.
    if (body.find_first_not_of("0123456789.eE+-") != std::string_view::npos) {
        return false;
    }
    std::istringstream is{std::string(text)};
    is.imbue(std::locale::classic());
    double v = 0;
    is >> std::noskipws >> v;
    if (is.fail() || is.peek() != std::char_traits<char>::eof()) {
        return false;
    }
    // Underflow to zero is out of range for from_chars (and not for the stream): a nonzero mantissa digit.
    if (v == 0 &&
        body.substr(0, body.find_first_of("eE")).find_first_of("123456789") != std::string_view::npos) {
        return false;
    }
    out = v;
    return true;
}

std::string jobIni(const JobSpec& job) {
    // A value is one line: CR and LF become a space so a typed name cannot inject keys.
    const auto kv = [](const char* key, std::string value) {
        for (char& c : value) {
            if (c == '\r' || c == '\n') {
                c = ' ';
            }
        }
        return key + value + '\n';
    };
    std::string t = "[Job]\n";
    if (!job.sourceGuid.empty()) {
        t += kv("Source=", job.sourceGuid);
    }
    if (!job.overlayGuid.empty()) {
        t += kv("Overlay=", job.overlayGuid);
    }
    if (job.areaKind == AreaKind::Route) {
        t += kv("Route=", job.routeGpxPath);
        t += kv("CorridorNm=", formatNumber(job.corridorNm, 1));
    } else {
        t += kv("BBox=", bboxText(job.bbox));
    }
    t += kv("Zooms=", formatZoomList(job.zooms));
    const bool baseless = job.sourceGuid.empty();
    t += kv("Out=", baseless ? job.overlayOutFile : job.outFile);
    if (!baseless && !job.overlayGuid.empty()) {
        t += kv("OverlayOut=", job.overlayOutFile);
    }
    if (!baseless && !job.name.empty()) {
        t += kv("Name=", job.name);
    }
    t += "[Download]\n" + kv("Threads=", std::to_string(job.threads));
    return t;
}

namespace {
// One `--maps D` pair per entry of cliMaps, in order (the CLI lets a later folder win a duplicate GUID).
void addMaps(std::vector<std::string>& a, const Settings& s, Os os) {
    for (const std::string& d : s.cliMaps) {
        a.emplace_back("--maps");
        a.push_back(nativeSeparators(d, os));
    }
}
// ONE element, the '=' form: CLI 2026.10.9 reads only --datadir=DIR.
void addDataDir(std::vector<std::string>& a, const Settings& s, Os os) {
    if (!s.cliDataDir.empty())
        a.push_back("--datadir=" + nativeSeparators(s.cliDataDir, os));
}
} // namespace

std::vector<std::string> versionArguments(const Settings& s, Os os) {
    std::vector<std::string> a{"--version"};
    addDataDir(a, s, os);
    return a;
}

std::vector<std::string> sourcesArguments(const Settings& s, Os os) {
    std::vector<std::string> a{"sources"};
    a.emplace_back("--format=tsv");
    addMaps(a, s, os);
    addIf(a, "--cache", nativeSeparators(s.cacheDir, os));
    addDataDir(a, s, os);
    return a;
}

std::vector<std::string> estimateArguments(const JobSpec& job, const Settings& s, Os os) {
    std::vector<std::string> a{"estimate"};
    a.emplace_back("--format=tsv");
    a.emplace_back("--progress=lines");
    addMaps(a, s, os);
    addIf(a, "--cache", nativeSeparators(s.cacheDir, os));
    addDataDir(a, s, os);
    addIf(a, "--source", job.sourceGuid);
    addIf(a, "--overlay", job.overlayGuid);
    if (job.areaKind == AreaKind::Route) {
        addIf(a, "--route", nativeSeparators(job.routeGpxPath, os));
        a.emplace_back("--corridor-nm");
        a.push_back(formatNumber(job.corridorNm, 1));
    } else {
        a.emplace_back("--bbox");
        a.push_back(bboxText(job.bbox));
    }
    a.emplace_back("--zooms");
    a.push_back(formatZoomList(job.zooms));
    return a;
}

std::vector<std::string> runArguments(const std::string& jobIniPath, RunKind kind, bool overwrite,
                                      const Settings& s, std::string_view replaceOlderThan, Os os) {
    std::vector<std::string> a{kind == RunKind::BuildFromSaved ? "export" : "run", "--job",
                               nativeSeparators(jobIniPath, os)};
    a.emplace_back("--format=tsv");
    a.emplace_back("--progress=lines");
    addMaps(a, s, os);
    addIf(a, "--cache", nativeSeparators(s.cacheDir, os));
    addDataDir(a, s, os);
    addIf(a, "--proxy", s.proxy);
    if (s.slowConnection) {
        a.emplace_back("--threads");
        a.emplace_back("1");
    }
    if (overwrite) {
        a.emplace_back("--overwrite");
    }
    if (kind == RunKind::Update && !replaceOlderThan.empty()) { // the caller always passes a date
        a.emplace_back("--replace");
        a.push_back(std::string("--replace-older-than=") + std::string(replaceOlderThan));
    }
    return a;
}

std::string olderThanDate(int y, int mo, int d, int h, int mi, int s, int monthsBack) {
    int m0 = y * 12 + (mo - 1) - monthsBack;
    const int ny = m0 / 12, nm = m0 % 12 + 1;
    const bool leap = (ny % 4 == 0 && ny % 100 != 0) || ny % 400 == 0;
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const int last = nm == 2 && leap ? 29 : kDays[nm - 1];
    char buf[40];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d", ny, nm, std::min(d, last), h, mi, s);
    return buf;
}

std::vector<std::string> niced(const std::string& program, const std::vector<std::string>& args) {
    std::vector<std::string> a{"nice", "-n", "10", program};
    a.insert(a.end(), args.begin(), args.end());
    return a;
}

std::vector<std::string> cliCommand(const std::string& program, const std::vector<std::string>& args,
                                    bool nice, Os os) {
    if (os == Os::Windows) { // no env, no nice: the runner sets the priority
        std::vector<std::string> a{program};
        a.insert(a.end(), args.begin(), args.end());
        return a;
    }
    std::vector<std::string> a{"env", "LC_ALL=C.UTF-8"};
    if (nice) {
        const std::vector<std::string> n = niced(program, args);
        a.insert(a.end(), n.begin(), n.end());
    } else {
        a.push_back(program);
        a.insert(a.end(), args.begin(), args.end());
    }
    return a;
}

std::string displayCommand(const std::vector<std::string>& argv, Os os) {
    if (os == Os::Windows) {
        return windowsCommandLine(argv);
    }
    std::string out;
    for (const std::string& arg : argv) {
        if (!out.empty()) {
            out += ' ';
        }
        const bool plain = !arg.empty() && std::all_of(arg.begin(), arg.end(), [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) ||
                   std::string_view("_@%+=:,./-").find(c) != std::string_view::npos ||
                   static_cast<unsigned char>(c) >= 0x80;
        });
        if (plain) {
            out += arg;
            continue;
        }
        out += '\'';
        for (const char c : arg) {
            out += c == '\'' ? std::string("'\\''") : std::string(1, c);
        }
        out += '\'';
    }
    return out;
}

std::string defaultChartName(const std::string& place, const std::string& sourceName) {
    return place + " - " + sourceName;
}

std::string areaPlace(const BBox& box) {
    const double lat = (box.south + box.north) / 2;
    const double lon = (box.west + box.east) / 2;
    return "Area " + formatNumber(std::fabs(lat), 2) + (lat < 0 ? 'S' : 'N') + ' ' +
           formatNumber(std::fabs(lon), 2) + (lon < 0 ? 'W' : 'E');
}

namespace {

// CON, PRN, AUX, NUL, COM1-COM9, LPT1-LPT9 (ASCII case-insensitive); the name part is before the first '.'
// with trailing spaces removed.
bool deviceName(std::string_view stem) {
    std::string s;
    for (const char c : stem) {
        s += (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
    }
    if (s == "CON" || s == "PRN" || s == "AUX" || s == "NUL") {
        return true;
    }
    return s.size() == 4 && (s.starts_with("COM") || s.starts_with("LPT")) && s[3] >= '1' && s[3] <= '9';
}

} // namespace

std::string chartFileName(const std::string& chartName) {
    constexpr std::string_view kReserved = "/\\:*?\"<>|";
    std::string out;
    for (const char c : chartName) {
        if (c == '\'') {
            continue;
        }
        const bool bad =
            kReserved.find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 0x20 || c == 0x7f;
        out += bad ? '_' : c;
    }
    std::string_view stem(out);
    stem = stem.substr(0, stem.find('.'));
    while (stem.ends_with(' ')) {
        stem.remove_suffix(1);
    }
    if (deviceName(stem)) {
        out.insert(out.begin(), '_');
    }
    return out + ".mbtiles";
}

std::string seamarksName(const std::string& chartName) {
    return chartName + " - Seamarks";
}

std::string weatherName(const std::string& chartName) {
    return chartName + " - Weather";
}

std::string choiceLabel(std::string_view name) {
    constexpr std::size_t kMax = 50, kKeep = 47;
    std::size_t points = 0, cut = name.size();
    for (std::size_t i = 0; i < name.size(); ++i) {
        if ((static_cast<unsigned char>(name[i]) & 0xC0) == 0x80) // a continuation byte
            continue;
        if (points == kKeep)
            cut = i;
        ++points;
    }
    return points <= kMax ? std::string(name) : std::string(name.substr(0, cut)) + "...";
}

std::string routeGpx(const std::string& name, const std::vector<LatLon>& points) {
    std::string t =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<gpx version=\"1.1\" creator=\"Chart Grabber\" xmlns=\"http://www.topografix.com/GPX/1/1\">\n"
        "<rte>\n<name>" +
        xmlEscape(name) + "</name>\n";
    for (const LatLon& p : points) {
        t += "<rtept lat=\"" + formatNumber(p.lat, 8) + "\" lon=\"" + formatNumber(p.lon, 8) + "\"/>\n";
    }
    return t + "</rte>\n</gpx>\n";
}

std::optional<std::string> findOnPath(std::string_view name, std::string_view pathEnv, Os os) {
    const char separator = os == Os::Windows ? ';' : ':';
    const std::string file =
        os == Os::Windows && !hasExeSuffix(name) ? std::string(name) + ".exe" : std::string(name);
    while (!pathEnv.empty()) {
        const auto cut = pathEnv.find(separator);
        std::string_view dir = pathEnv.substr(0, cut);
        pathEnv = cut == std::string_view::npos ? std::string_view() : pathEnv.substr(cut + 1);
        if (os == Os::Windows && dir.size() >= 2 && dir.front() == '"' && dir.back() == '"') {
            dir = dir.substr(1, dir.size() - 2);
        }
        if (dir.empty()) {
            continue;
        }
        const std::string candidate = joinPath(dir, file, os);
        if (isProgramFile(candidate, os)) {
            return candidate;
        }
    }
    return std::nullopt;
}

bool pictureChanged(std::string_view prevSnapshot, std::string_view prevModelRun,
                    std::string_view newSnapshot, std::string_view newModelRun) {
    return prevSnapshot.empty() || newSnapshot != prevSnapshot ||
           (!newModelRun.empty() && newModelRun != prevModelRun);
}

std::vector<ChartRecord> weatherBatch(const std::vector<ChartRecord>& charts) {
    std::vector<ChartRecord> out;
    for (const ChartRecord& c : charts)
        if (c.weather && c.state != ChartState::Running)
            out.push_back(c);
    return out;
}

std::string chartIni(const ChartRecord& r) {
    std::string t;
    const auto line = [&t](const std::string& key, const std::string& value) {
        t += key + '=' + oneLine(value) + '\n';
    };
    line("Name", r.name);
    line("SourceGuid", r.sourceGuid);
    line("OverlayGuid", r.overlayGuid);
    line("SourceName", r.sourceName);
    line("BBox", bboxText(r.bbox));
    line("Zooms", formatZoomList(r.zooms));
    line("Created", r.created);
    for (std::size_t i = 0; i < r.files.size(); ++i) {
        line(std::string("File") + std::to_string(i), r.files[i]);
    }
    for (std::size_t i = 0; i < r.stale.size(); ++i) {
        line(std::string("Stale") + std::to_string(i), r.stale[i].path);
        if (r.stale[i].size >= 0) {
            line(std::string("StaleId") + std::to_string(i),
                 std::to_string(r.stale[i].size) + ":" + std::to_string(r.stale[i].mtime));
        }
    }
    line("State", kStateNames[static_cast<int>(r.state)]);
    line("Tiles", std::to_string(r.tiles));
    line("Missing", std::to_string(r.missing));
    line("Bytes", std::to_string(r.bytes));
    line("Done", std::to_string(r.done));
    line("LastError", r.lastError);
    line("UpdateBefore", r.updateBefore);
    line("Weather", r.weather ? "1" : "0");
    line("Snapshot", r.snapshot);
    line("ModelRun", r.modelRun);
    line("Credit", r.credit);
    return t;
}

std::optional<ChartRecord> parseChartIni(std::string_view text, std::string id) {
    ChartRecord r;
    r.id = std::move(id);
    bool haveName = false;
    std::map<int, std::string> files, stale;
    std::map<int, std::pair<std::int64_t, std::int64_t>> staleIds; // size, time
    const auto number = [](std::string_view v, std::int64_t& out) {
        std::from_chars(v.data(), v.data() + v.size(), out);
    };
    while (!text.empty()) {
        const auto nl = text.find('\n');
        std::string_view ln = text.substr(0, nl);
        text = nl == std::string_view::npos ? std::string_view() : text.substr(nl + 1);
        if (!ln.empty() && ln.back() == '\r') {
            ln.remove_suffix(1);
        }
        const auto eq = ln.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }
        const std::string_view key = ln.substr(0, eq);
        const std::string value(ln.substr(eq + 1));
        if (key == "Name") {
            r.name = value;
            haveName = true;
        } else if (key == "SourceGuid") {
            r.sourceGuid = value;
        } else if (key == "OverlayGuid") {
            r.overlayGuid = value;
        } else if (key == "SourceName") {
            r.sourceName = value;
        } else if (key == "BBox") {
            r.bbox = parseBBox(value).value_or(BBox{});
        } else if (key == "Zooms") {
            r.zooms = parseZoomList(value).value_or(std::vector<int>{});
        } else if (key == "Created") {
            r.created = value;
        } else if (key == "State") {
            for (int i = 0; i < 5; ++i) {
                if (value == kStateNames[i]) {
                    r.state = static_cast<ChartState>(i);
                }
            }
        } else if (key == "Tiles") {
            number(value, r.tiles);
        } else if (key == "Missing") {
            number(value, r.missing);
        } else if (key == "Bytes") {
            number(value, r.bytes);
        } else if (key == "Done") {
            // a whole decimal 0..1000, anything else is unknown (0)
            int n = 0;
            const auto res = std::from_chars(value.data(), value.data() + value.size(), n);
            r.done = res.ec == std::errc() && res.ptr == value.data() + value.size() && n >= 0 && n <= 1000
                         ? n
                         : 0;
        } else if (key == "LastError") {
            r.lastError = value;
        } else if (key == "UpdateBefore") {
            r.updateBefore = value;
        } else if (key == "Weather") {
            r.weather = value == "1";
        } else if (key == "Snapshot") {
            r.snapshot = value;
        } else if (key == "ModelRun") {
            r.modelRun = value;
        } else if (key == "Credit") {
            r.credit = value;
        } else if (key.starts_with("File")) {
            if (const auto n = parseInt(key.substr(4))) {
                files[*n] = value;
            }
        } else if (key.starts_with("StaleId")) {
            const auto n = parseInt(key.substr(7));
            const std::size_t colon = value.find(':');
            if (n && colon != std::string::npos) {
                std::int64_t size = 0, mtime = 0;
                const char* end = value.data() + value.size();
                const auto a = std::from_chars(value.data(), value.data() + colon, size);
                const auto b = std::from_chars(value.data() + colon + 1, end, mtime);
                if (a.ec == std::errc() && a.ptr == value.data() + colon && b.ec == std::errc() &&
                    b.ptr == end && size >= 0) {
                    staleIds[*n] = {size, mtime};
                }
            }
        } else if (key.starts_with("Stale")) {
            if (const auto n = parseInt(key.substr(5))) {
                stale[*n] = value;
            }
        }
    }
    if (!haveName) {
        return std::nullopt;
    }
    for (auto& [n, path] : files) {
        r.files.push_back(std::move(path));
    }
    for (auto& [n, path] : stale) {
        StaleFile f{std::move(path), -1, 0};
        if (const auto sid = staleIds.find(n); sid != staleIds.end()) {
            f.size = sid->second.first;
            f.mtime = sid->second.second;
        }
        r.stale.push_back(std::move(f));
    }
    return r;
}

std::string pathKey(const std::string& path) {
    std::string s = nativeSeparators(path, Os::Windows);
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return s;
}

std::string fileNameKey(const std::string& path) {
    const std::string k = pathKey(path);
    const std::size_t sep = k.find_last_of('\\');
    return sep == std::string::npos ? k : k.substr(sep + 1);
}

namespace {
constexpr std::string_view kExt = ".mbtiles";

std::string foldedAscii(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return s;
}

// The last path component ('/' Posix; '/' or '\\' Windows).
std::string lastComponent(const std::string& path, Os os) {
    const std::size_t sep = path.find_last_of(os == Os::Windows ? "/\\" : "/");
    return sep == std::string::npos ? path : path.substr(sep + 1);
}

// `name` without ".mbtiles" (ASCII case-blind); nullopt when it does not end in it.
std::optional<std::string> withoutExt(const std::string& name) {
    if (name.size() < kExt.size() || foldedAscii(name.substr(name.size() - kExt.size())) != kExt) {
        return std::nullopt;
    }
    return name.substr(0, name.size() - kExt.size());
}
} // namespace

std::optional<std::string> alternateFile(const std::string& current, const std::string& homeName,
                                         const std::function<bool(const std::string&)>& taken, Os os) {
    const auto stem = withoutExt(homeName);
    if (!stem) {
        return std::nullopt;
    }
    const std::size_t sep = current.find_last_of(os == Os::Windows ? "/\\" : "/");
    const std::string dir = sep == std::string::npos ? "" : nativeSeparators(current.substr(0, sep + 1), os);
    const std::string self = pathKey(current);
    for (int k = 1; k <= 9; ++k) {
        const std::string path =
            dir + *stem + (k == 1 ? std::string() : " (" + std::to_string(k) + ")") + std::string(kExt);
        if (pathKey(path) != self && !taken(path)) {
            return path;
        }
    }
    return std::nullopt;
}

std::string homeFileName(const ChartRecord& r, std::size_t i, Os os) {
    const std::string own = lastComponent(r.files[i], os);
    const std::string home = chartFileName(i == 0 ? r.name : seamarksName(r.name));
    const std::string homeStem = foldedAscii(home.substr(0, home.size() - kExt.size()));
    const auto ownStem = withoutExt(own);
    if (!ownStem) {
        return own;
    }
    std::string stem = foldedAscii(*ownStem);
    if (stem != homeStem) {
        const std::size_t n = stem.size();
        const bool numbered = n >= 4 && stem.compare(n - 4, 2, " (") == 0 && stem[n - 2] >= '2' &&
                              stem[n - 2] <= '9' && stem[n - 1] == ')';
        if (!numbered) {
            return own;
        }
        stem.resize(n - 4);
    }
    return stem == homeStem ? home : own;
}

std::optional<std::string> actualChartFile(const std::vector<ChartRecord>& charts, const std::string& folder,
                                           const std::string& fileName,
                                           const std::function<bool(const std::string&)>& exists, Os os) {
    const std::string want = foldedAscii(fileName);
    for (const ChartRecord& r : charts) {
        for (std::size_t i = 0; i < r.files.size(); ++i) {
            if (sameDir(parentDir(r.files[i], os), folder, os) &&
                foldedAscii(homeFileName(r, i, os)) == want && exists(r.files[i])) {
                return r.files[i];
            }
        }
    }
    return std::nullopt;
}

std::optional<std::string> rewriteJobOutputs(std::string_view text, std::string_view out,
                                             std::string_view overlayOut) {
    const auto replace = [](std::string_view t, std::string_view key,
                            std::string_view value) -> std::optional<std::string> {
        for (std::size_t at = 0;;) {
            if (t.substr(at).starts_with(key)) {
                const std::size_t from = at + key.size();
                const std::size_t to = std::min(t.find_first_of("\r\n", from), t.size());
                return std::string(t.substr(0, from)) + oneLine(std::string(value)) +
                       std::string(t.substr(to));
            }
            const std::size_t nl = t.find('\n', at);
            if (nl == std::string_view::npos) {
                return std::nullopt;
            }
            at = nl + 1;
        }
    };
    auto r = replace(text, "Out=", out);
    if (r && !overlayOut.empty()) {
        r = replace(*r, "OverlayOut=", overlayOut);
    }
    return r;
}

StaleSweep removeStale(const std::vector<StaleFile>& stale,
                       const std::function<bool(const std::string&)>& inUse,
                       const std::function<std::optional<StaleFile>(const std::string&)>& stat,
                       const std::function<bool(const std::string&)>& remove) {
    StaleSweep out;
    for (const StaleFile& f : stale) {
        if (inUse(f.path)) {
            continue;
        }
        const auto now = stat(f.path);
        if (!now) {
            out.removed = true;
        } else if (f.size >= 0 && (now->size != f.size || now->mtime != f.mtime)) {
            continue;
        } else if (remove(f.path)) {
            out.removed = true;
        } else {
            out.left.push_back(f);
        }
    }
    return out;
}

void boundStaleAttempts(std::vector<StaleFile>& left, const std::map<std::string, int>& before,
                        std::map<std::string, int>& after, int maxAttempts,
                        std::vector<std::string>& dropped) {
    std::vector<StaleFile> kept;
    for (StaleFile& f : left) {
        int n = 1;
        if (const auto at = before.find(f.path); at != before.end()) {
            n = at->second + 1;
        }
        if (n >= maxAttempts) {
            dropped.push_back(f.path);
            continue;
        }
        after[f.path] = n;
        kept.push_back(std::move(f));
    }
    left = std::move(kept);
}

namespace {
// The integer after `"key"` ws ':' ws; nullopt when the quoted key or its digits are missing.
std::optional<int> intAfterKey(std::string_view text, std::string_view key) {
    // Built by appends: `"\"" + std::string(key)` trips GCC 12.2's -Werror=restrict false positive.
    std::string quoted;
    quoted.reserve(key.size() + 2);
    quoted += '"';
    quoted.append(key);
    quoted += '"';
    const std::size_t at = text.find(quoted);
    if (at == std::string_view::npos)
        return std::nullopt;
    std::size_t i = at + quoted.size();
    const auto skip = [&] {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])))
            ++i;
    };
    skip();
    if (i >= text.size() || text[i] != ':')
        return std::nullopt;
    ++i;
    skip();
    int v = 0;
    const auto r = std::from_chars(text.data() + i, text.data() + text.size(), v);
    if (r.ec != std::errc() || r.ptr == text.data() + i)
        return std::nullopt;
    return v;
}
} // namespace

std::optional<std::pair<int, int>> openCpnVersion(std::string_view m) {
    const auto major = intAfterKey(m, "OpenCPN Version Major"),
               minor = intAfterKey(m, "OpenCPN Version Minor");
    if (!major || !minor)
        return std::nullopt;
    return std::make_pair(*major, *minor);
}

bool chartListRemoveIsSafe(int major, int minor) {
    return major == 5 && minor < 14;
}

std::string chartListPath(const std::string& listedDir, const std::string& file, Os os) {
    std::string dir = listedDir;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\'))
        dir.pop_back();
    const auto at = file.find_last_of(os == Os::Windows ? "/\\" : "/");
    return dir + (os == Os::Windows ? '\\' : '/') + (at == std::string::npos ? file : file.substr(at + 1));
}

} // namespace cg
