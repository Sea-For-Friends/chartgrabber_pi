// SPDX-License-Identifier: GPL-3.0-or-later
// Everything the plugin writes for the CLI or for itself, as exact text: job file, argument vectors, chart
// record, route GPX, program lookup. No wx.
#pragma once

#include "portable.h"
#include "settings.h"
#include "types.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cg {

struct JobSpec {
    std::string sourceGuid, overlayGuid; // overlay empty = none
    AreaKind areaKind = AreaKind::View;
    BBox bbox; // View / Rectangle
    std::string routeGpxPath;
    double corridorNm = 0;               // Route (absolute path)
    std::vector<int> zooms;              // sorted, unique
    std::string outFile, overlayOutFile; // absolute
    std::string name;                    // MBTiles name of the base file; no '\''
    // [Download] Threads of job.ini (set by the caller from Settings::threads, 1 in slow mode).
    int threads = 2;
};

// Fixed notation, '.', whatever the C and C++ locales are (a classic-locale stream: the floating <charconv>
// overloads are missing in Apple libc++ before macOS 13.3 / 26.0).
std::string formatNumber(double value, int decimals);
// Whole text is one number as std::from_chars(double) accepts it (no space, no '+', no hex; "inf", "nan");
// false otherwise, also out of range. Locale-independent. Known difference: macOS libc++ streams reject
// subnormals ("1e-310", ERANGE) that from_chars accepts; irrelevant for coordinates and shares.
bool parseDouble(std::string_view text, double& out);
std::string jobIni(const JobSpec& job); // exact text
// `--format=tsv` always; `--progress=lines` for estimate, run and export.
// The path values (--cache, --maps, --route, --job) are in the form of `os` (native separators on
// Windows); the default is this system.
// the `--version` probe: "--version" and, when Settings::cliDataDir is set, "--datadir=<dir>" (the
// CLI writes nothing outside its data folder).
std::vector<std::string> versionArguments(const Settings& s, Os os = kHostOs);
std::vector<std::string> sourcesArguments(const Settings& s, Os os = kHostOs);
std::vector<std::string> estimateArguments(const JobSpec& job, const Settings& s, Os os = kHostOs);
enum class RunKind { Download, BuildFromSaved, Update };
// Update: the Download argv plus "--replace" and "--replace-older-than=<replaceOlderThan>";
// an empty date gives the Download argv.
std::vector<std::string> runArguments(const std::string& jobIniPath, RunKind kind, bool overwrite,
                                      const Settings& s, std::string_view replaceOlderThan = {},
                                      Os os = kHostOs);
// Local time minus monthsBack calendar months, "YYYY-MM-DDThh:mm:ss"; the day is clamped to the target month.
std::string olderThanDate(int y, int mo, int d, int h, int mi, int s, int monthsBack);
// "nice", "-n", "10", program, args...
std::vector<std::string> niced(const std::string& program, const std::vector<std::string>& args);
// The argv of every child: "env", "LC_ALL=C.UTF-8", then niced(program, args) when `nice`, else
// program, args... (env and nice both exec: the pid stays the CLI's).
// Windows: {program} + args, no env and no nice (the runner sets the priority, 18.4).
std::vector<std::string> cliCommand(const std::string& program, const std::vector<std::string>& args,
                                    bool nice, Os os = kHostOs);
// Posix: shell-quoted, for Details; Windows: windowsCommandLine(argv), the line the CLI got.
std::string displayCommand(const std::vector<std::string>& argv, Os os = kHostOs);
std::string defaultChartName(const std::string& place, const std::string& sourceName); // "<place> - <source>"
std::string areaPlace(const BBox& box); // "Area 50.75N 1.30W" (centre, 2 decimals)
// One rule on every system: '\'' removed; each of / \ : * ? " < > | and every byte < 0x20 or 0x7f
// -> '_'; a Windows device name (CON, NUL, COM1...) gets a '_' in front; ".mbtiles".
std::string chartFileName(const std::string& chartName);
std::string seamarksName(const std::string& chartName); // "<name> - Seamarks"
std::string weatherName(const std::string& chartName);  // "<name> - Weather"
// A source name for a drop-down: at most 50 code points; longer: the first 47 + "..." (UTF-8, cut
// at a code point boundary).
std::string choiceLabel(std::string_view name);
std::string routeGpx(const std::string& name, const std::vector<LatLon>& points); // GPX 1.1, one <rte>
// Posix: ':' separated, access(X_OK). Windows: ';' separated, quotes around an entry removed, ".exe" added to
// the name when missing.
std::optional<std::string> findOnPath(std::string_view name, std::string_view pathEnv, Os os = kHostOs);

enum class ChartState { Running, Complete, Missing, Interrupted, Failed };
// A file the plugin removes later: OpenCPN may still hold it. size -1 = any file (also a name a running job
// is about to write); else the size and the time (seconds since 1970 UTC) the file had when it was left.
struct StaleFile {
    std::string path;
    std::int64_t size = -1, mtime = 0;
    bool operator==(const StaleFile&) const = default;
};

struct ChartRecord {
    std::string id; // job directory name: yyyyMMdd-HHmmss[-n]
    std::string name, sourceGuid, overlayGuid, sourceName;
    BBox bbox;
    std::vector<int> zooms;
    std::string created;            // ISO local time
    std::vector<std::string> files; // written .mbtiles, absolute
    ChartState state = ChartState::Running;
    std::int64_t tiles = 0, missing = 0, bytes = 0;
    std::string lastError;
    std::string updateBefore; // chart.ini UpdateBefore: --replace-older-than date of an unfinished update
    bool weather = false;     // chart.ini Weather: the chart's source is a weather (snapshot) source
    std::string snapshot;     // chart.ini Snapshot: ISO time of the written file's picture
    std::string modelRun;     // chart.ini ModelRun: the picture's model run; empty = none
    std::string credit;       // chart.ini Credit: the source's credit text
    int done = 0;             // chart.ini Done: how far the job got, permille 0..1000; 0 = unknown
    std::vector<StaleFile>
        stale; // chart.ini Stale0..n: old files of a Windows update, and names a job may write
};
std::string chartIni(const ChartRecord& r); // exact text
std::optional<ChartRecord> parseChartIni(std::string_view text, std::string id);
// Does a weather update's file hold a new picture? Previous = the record when the job started.
// An empty new run (older CLI without the model run) leaves the time alone to decide.
bool pictureChanged(std::string_view prevSnapshot, std::string_view prevModelRun,
                    std::string_view newSnapshot, std::string_view newModelRun);

// The charts "Update all weather charts" runs: weather records not Running, order kept.
std::vector<ChartRecord> weatherBatch(const std::vector<ChartRecord>& charts);

// Two paths are the same file on Windows when their keys are equal: '/' mapped to '\', ASCII letters folded.
std::string pathKey(const std::string& path);
// The key of the last component of `path` (a chart's file name, compared ASCII case-blind).
std::string fileNameKey(const std::string& path);
// The file a Windows update writes instead of `current`: the first of "<home>.mbtiles", "<home> (2).mbtiles"
// ... "<home> (9).mbtiles" in the folder of `current` that is not `current` (byte compare after
// nativeSeparators(.., Os::Windows) of both and ASCII case folding) and for which taken(path) is false.
// `homeName` is a file name with the ".mbtiles" extension (ASCII case-insensitive); the path has the native
// separators of `os`. nullopt when all ten are taken or `homeName` does not end in ".mbtiles".
std::optional<std::string> alternateFile(const std::string& current, const std::string& homeName,
                                         const std::function<bool(const std::string&)>& taken,
                                         Os os = kHostOs);
// The file name ("<home>.mbtiles") that file i of `r` is called when it has its own name: the chart's
// file name (`r.name`, or its seamarks name for i == 1) when the file is named so or so with one " (N)", N
// 2..9 (ASCII case-blind); else the file's own name. Precondition i < r.files.size().
std::string homeFileName(const ChartRecord& r, std::size_t i, Os os = kHostOs);
// The file of a record in `folder` (sameDir) whose home name is `fileName` (ASCII case-blind) and that
// exists(path); nullopt when none.
std::optional<std::string> actualChartFile(const std::vector<ChartRecord>& charts, const std::string& folder,
                                           const std::string& fileName,
                                           const std::function<bool(const std::string&)>& exists,
                                           Os os = kHostOs);
// ---- job.ini ----
// `text` with the value of the line starting "Out=" replaced by `out` and, when `overlayOut` is not empty,
// the value of the line starting "OverlayOut=" replaced by it; every other byte unchanged; CR/LF in a value
// become a space (a job.ini value is one line). nullopt when there is no "Out=" line, or `overlayOut` is not
// empty and there is no "OverlayOut=" line.
std::optional<std::string> rewriteJobOutputs(std::string_view text, std::string_view out,
                                             std::string_view overlayOut);
// What one pass over the stale files leaves.
struct StaleSweep {
    std::vector<StaleFile> left; // still to remove (a removal failed), in order
    bool removed = false;        // a file is gone from the disk now (it was removed, or was missing)
};
// Removes the stale files. A path for which inUse(p) is true (a record's files holds it) just leaves the
// list; so does a file whose size or time differs from the saved one (size >= 0: the sailor's own file
// now); a path for which stat(p) is nullopt (missing) counts as removed. Otherwise remove(p): false keeps
// the entry in `left`.
StaleSweep removeStale(const std::vector<StaleFile>& stale,
                       const std::function<bool(const std::string&)>& inUse,
                       const std::function<std::optional<StaleFile>(const std::string&)>& stat,
                       const std::function<bool(const std::string&)>& remove);

// How many sweeps may fail to remove one stale file before it is given up.
inline constexpr int kStaleMaxAttempts = 6;
// Counts one failed removal for each entry of `left`: its count in `before` plus one is stored in
// `after` (key: the path as given). An entry that reaches `maxAttempts` is erased from `left` and its path
// is appended to `dropped`; the file stays on the disk.
void boundStaleAttempts(std::vector<StaleFile>& left, const std::map<std::string, int>& before,
                        std::map<std::string, int>& after, int maxAttempts,
                        std::vector<std::string>& dropped);

// OpenCPN's "OpenCPN Config" plugin message (5.10.2 pluginmanager.cpp:2084-2113, wxJSONWriter text):
// the integers after "OpenCPN Version Major" and "OpenCPN Version Minor" (key in double quotes, optional
// whitespace, ':', optional whitespace, decimal digits). nullopt when either key or its integer is missing.
std::optional<std::pair<int, int>> openCpnVersion(std::string_view configMessage);
// OpenCPN updates the chart list on the calling thread: major == 5 && minor < 14 (5.14.0 added a worker
// pool).
bool chartListUpdateIsSynchronous(int major, int minor);

// The chart list file in OpenCPN's private data folder: "CHRTLIST.DAT" on Windows, "chartlist.dat" else.
std::string chartListFileName(std::string_view privateDir, Os os = kHostOs);
// Whether a chart list update saved that file, from its state before and after the call: it exists after and
// its size or time differs (nullopt: no file).
bool chartListSaved(const std::optional<StaleFile>& before, const std::optional<StaleFile>& after);

} // namespace cg
