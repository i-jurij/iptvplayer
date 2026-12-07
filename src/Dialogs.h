#ifndef DIALOGS_H
#define DIALOGS_H

#include "Playlist.h"

#include <wx/wx.h>
#include <wx/dialog.h>
#include <wx/filepicker.h>
#include <wx/textctrl.h>

#include <memory>

// ============================================================================
// AddPlaylistFileDialog
// ============================================================================
class AddPlaylistFileDialog : public wxDialog
{
public:
    explicit AddPlaylistFileDialog(wxWindow* parent);
    wxString GetFilePath() const { return m_filePath; }
    wxString GetTitle() const { return m_title; }
    wxString GetEpgUrl() const { return m_epgUrl; }
    bool GetAutoUpdate() const { return m_autoUpdate; }

  private:
    void OnOK    (wxCommandEvent&);
    void OnCancel(wxCommandEvent&);  // opens extra file‑open dialog

    wxFilePickerCtrl *m_filePicker;
    wxTextCtrl *m_titleCtrl;
    wxTextCtrl *m_epgUrlCtrl;
    wxCheckBox *m_autoUpdateCheck;
    wxString m_filePath;
    wxString m_title;
    wxString m_epgUrl;
    bool m_autoUpdate = true;

    enum { ID_BtnOk = wxID_HIGHEST + 1, ID_BtnCancel };

};


// ============================================================================
// AddPlaylistUrlDialog
// ============================================================================
class AddPlaylistUrlDialog : public wxDialog {
public:
    explicit AddPlaylistUrlDialog(wxWindow* parent);

    wxString GetUrl() const { return m_url; }
    wxString GetTitle() const { return m_title; }
    wxString GetUserAgent() const { return m_userAgent; }
    wxString GetEpgUrl() const { return m_epgUrl; }
    bool GetAutoUpdate() const { return m_autoUpdate; }

  private:
    void initializeControls();
    void setupLayout();
    void bindEvents();
    wxSizer *createInputField(wxWindow *parent, const wxString &label,
                              wxTextCtrl *ctrl);

    void onOK(wxCommandEvent& event);

    wxTextCtrl *m_urlCtrl;
    wxTextCtrl *m_titleCtrl;
    wxTextCtrl *m_userAgentCtrl;
    wxTextCtrl *m_epgUrlCtrl;
    wxCheckBox *m_autoUpdateCheck;

    wxString m_url;
    wxString m_title;
    wxString m_userAgent;
    wxString m_epgUrl;
    bool m_autoUpdate = true;
};

// ============================================================================
// EditPlaylistDialog
// ============================================================================
class EditPlaylistDialog : public wxDialog {
public:
    EditPlaylistDialog(wxWindow* parent, const wxString& title,
                      const wxString& source, const wxString& userAgent,
                      bool autoUpdate,
                      PlaylistKind kind = PlaylistKind::M3U,
                      const wxString& xtreamUser = wxEmptyString,
                      const wxString& xtreamPass = wxEmptyString);
    static std::unique_ptr<EditPlaylistDialog> CreateWithSuggestedSource(
        wxWindow *parent, const wxString &title, const wxString &oldSource,
        const wxString &newSource, const wxString &userAgent, bool autoUpdate,
        PlaylistKind kind = PlaylistKind::M3U,
        const wxString &xtreamUser = wxEmptyString,
        const wxString &xtreamPass = wxEmptyString);

    wxString GetTitle() const { return m_title; }
    wxString GetSource() const { return m_source; }
    wxString GetUserAgent() const { return m_userAgent; }
    bool GetAutoUpdate() const { return m_autoUpdate; }
    PlaylistKind GetKind() const { return m_kind; }
    wxString GetUsername() const { return m_username; }
    wxString GetPassword() const { return m_password; }

    void SetPlaylistIndex(size_t index) { m_playlistIndex = index; }
    size_t GetPlaylistIndex() const { return m_playlistIndex; }

private:
    void initializeControls();
    void setupLayout();
    void bindEvents();
    wxSizer* createInputField(const wxString& label, wxTextCtrl* ctrl);
    wxSizer* createButtonSection();

    void onOK(wxCommandEvent& event);
    void onExport(wxCommandEvent& event);

    wxTextCtrl* m_titleCtrl;
    wxTextCtrl* m_sourceCtrl;
    wxTextCtrl* m_userAgentCtrl;
    wxCheckBox* m_autoUpdateCheck = nullptr;
    wxStaticText* m_autoUpdateInfo = nullptr;
    wxTextCtrl* m_userCtrl = nullptr;
    wxTextCtrl* m_passCtrl = nullptr;

    wxString m_title;
    wxString m_source;
    wxString m_userAgent;
    bool m_autoUpdate;
    size_t m_playlistIndex;
    PlaylistKind m_kind = PlaylistKind::M3U;
    wxString m_username;
    wxString m_password;
};

bool showRemovePlaylistDialog(wxWindow* parent, const Playlist* playlist, bool& removeSource);

#endif // DIALOGS_H
