// SPDX-License-Identifier: GPL-3.0-or-later
// One line of the download queue as the progress strip shows it.
#pragma once

#include <wx/string.h>

#include <cstdint>
#include <optional>
#include <string>

struct QueueRow {
    std::string id;                    // record id
    wxString name;                     // chart name; "<name> + weather" with a follow-up
    wxString source;                   // source name
    std::optional<std::int64_t> bytes; // bytes to download of the press estimate; nullopt = unknown
    bool running = false;              // first row only
    bool removable = true;             // false for a running "Update all weather charts"
};
