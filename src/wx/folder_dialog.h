// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <wx/dirdlg.h>
#include <wx/filedlg.h>
#include <wx/string.h>

#include <functional>

namespace cg {

// The native folder chooser with "create folder". OpenCPN's own folder chooser helper sets
// wxDD_DIR_MUST_EXIST, which hides that button on GTK and macOS. The caller owns the dialog (not shown).
wxDirDialog* newFolderDialog(wxWindow* parent, const wxString& title, const wxString& initDir);

// What every plugin folder picker calls: shows newFolderDialog modally (a native chooser has no modeless
// form), on wxID_OK sets *path to the chosen folder; returns the ShowModal code. Tests replace it.
std::function<int(wxWindow* parent, wxString* path, const wxString& title, const wxString& initDir)>&
folderChooser();

// The file picker, for the same use: shows a native "open" file chooser modally, on wxID_OK sets *path to the
// chosen file; returns the ShowModal code. Unlike OpenCPN's file chooser helper it never hides the parent,
// which on macOS ends the parent's modal state. Tests replace it.
std::function<int(wxWindow* parent, wxString* path, const wxString& title, const wxString& initDir,
                  const wxString& wildcard)>&
fileChooser();

} // namespace cg
