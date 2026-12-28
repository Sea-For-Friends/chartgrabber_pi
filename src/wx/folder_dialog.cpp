// SPDX-License-Identifier: GPL-3.0-or-later
#include "folder_dialog.h"

#include <memory>

namespace cg {

wxDirDialog* newFolderDialog(wxWindow* parent, const wxString& title, const wxString& initDir) {
    return new wxDirDialog(parent, title, initDir, wxDD_DEFAULT_STYLE);
}

std::function<int(wxWindow*, wxString*, const wxString&, const wxString&)>& folderChooser() {
    static std::function<int(wxWindow*, wxString*, const wxString&, const wxString&)> chooser =
        [](wxWindow* parent, wxString* path, const wxString& title, const wxString& initDir) {
            const std::unique_ptr<wxDirDialog> dialog(newFolderDialog(parent, title, initDir));
            const int rc = dialog->ShowModal();
            if (rc == wxID_OK)
                *path = dialog->GetPath();
            return rc;
        };
    return chooser;
}

std::function<int(wxWindow*, wxString*, const wxString&, const wxString&, const wxString&)>& fileChooser() {
    static std::function<int(wxWindow*, wxString*, const wxString&, const wxString&, const wxString&)>
        chooser = [](wxWindow* parent, wxString* path, const wxString& title, const wxString& initDir,
                     const wxString& wildcard) {
            wxFileDialog dialog(parent, title, initDir, wxEmptyString, wildcard, wxFD_DEFAULT_STYLE);
            const int rc = dialog.ShowModal();
            if (rc == wxID_OK)
                *path = dialog.GetPath();
            return rc;
        };
    return chooser;
}

} // namespace cg
