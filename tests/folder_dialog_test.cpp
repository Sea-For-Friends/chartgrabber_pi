// SPDX-License-Identifier: GPL-3.0-or-later
#include "folder_dialog.h"
#include "ocpn_fakes.h"

#include <gtest/gtest.h>

#include <wx/filename.h>
#include <wx/modalhook.h>
#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

#include <memory>

namespace {

// A folder with a space, a quote and a non-ASCII name; it exists, as GTK needs for a folder chooser.
wxString testFolder() {
    const wxString dir = wxFileName::GetTempDir() + "/cg folder d'x " + wxString::FromUTF8("Балтика");
    wxFileName::Mkdir(dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL);
    return dir;
}

#ifdef __WXGTK__
// GTK opens the start folder from its event loop, also for a dialog that is not shown; wx reports no path
// before the user accepts one.
wxString openFolder(GtkFileChooser* chooser) {
    for (int i = 0; i < 1000; ++i) {
        while (gtk_events_pending())
            gtk_main_iteration();
        if (char* folder = gtk_file_chooser_get_current_folder(chooser)) {
            const wxString result = wxString::FromUTF8(folder);
            g_free(folder);
            return result;
        }
        g_usleep(2000);
    }
    return {};
}
#endif

TEST(FolderDialog, TheUserCanCreateAFolderInTheChooser) {
    const wxString start = testFolder();
    const std::unique_ptr<wxDirDialog> dialog(cg::newFolderDialog(nullptr, "Pick one", start));
    EXPECT_FALSE(dialog->HasFlag(wxDD_DIR_MUST_EXIST));
    EXPECT_EQ(dialog->GetMessage(), wxString("Pick one"));
#ifdef __WXGTK__
    GtkFileChooser* chooser = GTK_FILE_CHOOSER(dialog->GetHandle());
    EXPECT_TRUE(gtk_file_chooser_get_create_folders(chooser));
    EXPECT_EQ(openFolder(chooser), start);
#else
    EXPECT_EQ(dialog->GetPath(), start);
#endif
}

// Answers a modal dialog without showing it, and keeps what was asked.
class AnswerModal : public wxModalDialogHook {
public:
    explicit AnswerModal(int answer) : answer_(answer) { Register(); }
    wxString message;

private:
    int Enter(wxDialog* dialog) override {
        if (auto* chooser = dynamic_cast<wxDirDialog*>(dialog))
            message = chooser->GetMessage();
        return answer_;
    }
    int answer_;
};

TEST(FolderDialog, TheChooserSetsThePathOnlyOnOk) {
    const wxString start = testFolder();
    wxString path = "untouched";
    {
        AnswerModal hook(wxID_CANCEL);
        EXPECT_EQ(ocpn_fake::nativeFolderChooser(nullptr, &path, "Pick one", start), wxID_CANCEL);
        EXPECT_EQ(hook.message, wxString("Pick one"));
        EXPECT_EQ(path, wxString("untouched"));
    }
    // Which folder an unshown dialog reports differs between systems: only the assignment is checked.
    AnswerModal hook(wxID_OK);
    EXPECT_EQ(ocpn_fake::nativeFolderChooser(nullptr, &path, "Pick one", start), wxID_OK);
    EXPECT_NE(path, wxString("untouched"));
}

} // namespace
