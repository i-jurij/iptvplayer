#include "Dialogs.h"
#include "GUIManager.h"
#include "MainFrame.h"
#include "Playlist.h"
#include "Utils.h"

#include <wx/button.h>
#include <wx/filedlg.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/filepicker.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/wx.h>

// ============================================================================
// AddPlaylistFileDialog
// ============================================================================
AddPlaylistFileDialog::AddPlaylistFileDialog(wxWindow *parent)
    : wxDialog(parent, wxID_ANY, _U("Add Playlist from File"),
               wxDefaultPosition, wxDefaultSize,
               wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER) {
  const wxString playlistWildcard =
      _U("Playlist files") +
      " (*.m3u;*.m3u8;*.pls;*.xspf;*.asx;*.json)"
      "|*.m3u;*.m3u8;*.pls;*.xspf;*.asx;*.json|" +
      _U("All files") + " (*.*)|*.*";

  auto *topSizer = new wxBoxSizer(wxVERTICAL);

  auto *reqSizer = AddSectionHeader(this, topSizer, _U("Required"));
  wxWindow *reqBox = reqSizer->GetStaticBox();

  m_filePicker = new wxFilePickerCtrl(
      reqBox, wxID_ANY, wxEmptyString, _U("Select a playlist file"),
      playlistWildcard, wxDefaultPosition, wxDefaultSize,
      wxFLP_OPEN | wxFLP_FILE_MUST_EXIST);
  auto *fileRow = new wxBoxSizer(wxHORIZONTAL);
  fileRow->Add(new wxStaticText(reqBox, wxID_ANY, _U("File:")), 0,
               wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
  fileRow->Add(m_filePicker, 1, wxEXPAND);
  reqSizer->Add(fileRow, 0, wxEXPAND | wxALL, FromDIP(5));

  topSizer->AddSpacer(FromDIP(10));

  auto *optSizer = AddSectionHeader(this, topSizer, _U("Optional"));
  wxWindow *optBox = optSizer->GetStaticBox();

  m_titleCtrl = new wxTextCtrl(optBox, wxID_ANY, "");
  m_titleCtrl->SetHint(_U("Leave empty to use filename"));
  auto *titleRow = new wxBoxSizer(wxHORIZONTAL);
  titleRow->Add(new wxStaticText(optBox, wxID_ANY, _U("Title:")), 0,
                wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
  titleRow->Add(m_titleCtrl, 1, wxEXPAND);
  optSizer->Add(titleRow, 0, wxEXPAND | wxALL, FromDIP(5));

  m_epgUrlCtrl = new wxTextCtrl(optBox, wxID_ANY, "");
  m_epgUrlCtrl->SetHint(_U("Optional"));
  auto *epgRow = new wxBoxSizer(wxHORIZONTAL);
  epgRow->Add(new wxStaticText(optBox, wxID_ANY, _U("EPG URL:")), 0,
              wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
  epgRow->Add(m_epgUrlCtrl, 1, wxEXPAND);
  optSizer->Add(epgRow, 0, wxEXPAND | wxALL, FromDIP(5));

  m_autoUpdateCheck =
      new wxCheckBox(optBox, wxID_ANY, _U("Auto-update on startup"));
  m_autoUpdateCheck->SetValue(true);
  m_autoUpdateCheck->SetToolTip(
      _U("Playlist will be re-downloaded from its source "
         "every time the application starts."));
  optSizer->Add(m_autoUpdateCheck, 0, wxALL, FromDIP(5));

  auto *btnSizer = new wxBoxSizer(wxHORIZONTAL);
  btnSizer->Add(new wxButton(this, ID_BtnCancel, _U("Cancel")), 0);
  btnSizer->Add(new wxButton(this, ID_BtnOk, _U("OK")), 0, wxRIGHT, FromDIP(5));
  topSizer->Add(btnSizer, 0, wxALIGN_RIGHT | wxALL, FromDIP(20));

  SetSizer(topSizer);
  SetClientSize(wxSize(DIALOG_WIDTH, topSizer->GetMinSize().GetHeight()));
  Layout();

  Bind(wxEVT_BUTTON, &AddPlaylistFileDialog::OnOK, this, ID_BtnOk);
  Bind(wxEVT_BUTTON, &AddPlaylistFileDialog::OnCancel, this, ID_BtnCancel);
}

void AddPlaylistFileDialog::OnOK(wxCommandEvent&)
{
    wxString path  = m_filePicker->GetPath().Trim();
    wxString title = m_titleCtrl->GetValue().Trim();

    if (path.IsEmpty())
    {
        wxMessageBox(_U("Please select a playlist file."), _U("Error"),
                     wxOK | wxICON_ERROR, this);
        return;
    }
    if (!wxFileExists(path))
    {
        wxMessageBox(_U("The selected file does not exist."), _U("Error"),
                     wxOK | wxICON_ERROR, this);
        return;
    }

    m_filePath   = path;
    m_title      = title.IsEmpty() ? wxFileName(path).GetName() : title;
    m_epgUrl     = m_epgUrlCtrl->GetValue().Trim();
    m_autoUpdate = m_autoUpdateCheck->GetValue();

    //wxLogMessage("DEBUG: Path received from dialog: '%s'", m_filePath);
    EndModal(wxID_OK);
}

void AddPlaylistFileDialog::OnCancel(wxCommandEvent&)
{
    EndModal(wxID_CANCEL);
}

// ============================================================================
// AddPlaylistUrlDialog
// ============================================================================
AddPlaylistUrlDialog::AddPlaylistUrlDialog(wxWindow* parent)
    : wxDialog(parent, wxID_ANY, _U("Add Playlist from URL"),
               wxDefaultPosition, wxSize(DIALOG_WIDTH, URL_DIALOG_HEIGHT))
{
    initializeControls();
    setupLayout();
    bindEvents();
}

void AddPlaylistUrlDialog::initializeControls() {
  m_urlCtrl = new wxTextCtrl(this, wxID_ANY, "");
  m_urlCtrl->SetHint("http://example.com/playlist.m3u");

  m_titleCtrl = new wxTextCtrl(this, wxID_ANY, "");
  m_titleCtrl->SetHint(_U("Optional"));

  m_userAgentCtrl = new wxTextCtrl(this, wxID_ANY, "");
  m_userAgentCtrl->SetHint(_U("Optional"));

  m_epgUrlCtrl = new wxTextCtrl(this, wxID_ANY, "");
  m_epgUrlCtrl->SetHint(_U("Optional"));

  m_autoUpdateCheck =
      new wxCheckBox(this, wxID_ANY, _U("Auto-update on startup"));
  m_autoUpdateCheck->SetValue(true);
  m_autoUpdateCheck->SetToolTip(
      _U("Playlist will be re-downloaded from its source "
         "every time the application starts."));
}

void AddPlaylistUrlDialog::setupLayout() {
  auto *mainSizer = new wxBoxSizer(wxVERTICAL);

  auto *reqSizer = AddSectionHeader(this, mainSizer, _U("Required"));
  wxWindow *reqBox = reqSizer->GetStaticBox();
  m_urlCtrl->Reparent(reqBox);
  reqSizer->Add(createInputField(reqBox, _U("URL:"), m_urlCtrl), 0,
                wxEXPAND | wxALL, FromDIP(5));

  mainSizer->AddSpacer(FromDIP(10));

  auto *optSizer = AddSectionHeader(this, mainSizer, _U("Optional"));
  wxWindow *optBox = optSizer->GetStaticBox();
  m_titleCtrl->Reparent(optBox);
  m_userAgentCtrl->Reparent(optBox);
  m_epgUrlCtrl->Reparent(optBox);
  m_autoUpdateCheck->Reparent(optBox);

  optSizer->Add(createInputField(optBox, _U("Title:"), m_titleCtrl), 0,
                wxEXPAND | wxALL, FromDIP(5));
  optSizer->Add(createInputField(optBox, _U("User Agent:"), m_userAgentCtrl), 0,
                wxEXPAND | wxALL, FromDIP(5));
  optSizer->Add(createInputField(optBox, _U("EPG URL:"), m_epgUrlCtrl), 0,
                wxEXPAND | wxALL, FromDIP(5));
  optSizer->Add(m_autoUpdateCheck, 0, wxALL, FromDIP(5));

  mainSizer->Add(CreateButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL,
                 FromDIP(10));

  SetSizer(mainSizer);
  SetClientSize(wxSize(DIALOG_WIDTH, mainSizer->GetMinSize().GetHeight()));
  Layout();
}

wxSizer *AddPlaylistUrlDialog::createInputField(wxWindow *parent,
                                                const wxString &label,
                                                wxTextCtrl *ctrl) {
  auto *sizer = new wxBoxSizer(wxHORIZONTAL);
  sizer->Add(new wxStaticText(parent, wxID_ANY, label), 0,
             wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
  sizer->Add(ctrl, 1, wxEXPAND);
  return sizer;
}

void AddPlaylistUrlDialog::bindEvents() {
    Bind(wxEVT_BUTTON, &AddPlaylistUrlDialog::onOK, this, wxID_OK);
}

void AddPlaylistUrlDialog::onOK(wxCommandEvent& event)
{
    // ---- 1. read controls -------------------------------------------------
    m_url        = m_urlCtrl->GetValue().Trim();
    m_title      = m_titleCtrl->GetValue().Trim();   // may be empty
    m_userAgent  = m_userAgentCtrl->GetValue().Trim();
    m_epgUrl     = m_epgUrlCtrl->GetValue().Trim();
    m_autoUpdate = m_autoUpdateCheck->GetValue();

    // ---- 2. validate URL --------------------------------------------------
    if (m_url.IsEmpty())
    {
        showError(this, _U("Please enter a URL"));
        return;                     // keep dialog open
    }

    // Let the default dialog handler continue (closes the dialog, etc.)
    event.Skip();
}

// ============================================================================
// EditPlaylistDialog
// ============================================================================
EditPlaylistDialog::EditPlaylistDialog(wxWindow* parent,
									   const wxString& title,
                                       const wxString& source,
                                       const wxString& userAgent,
                                       bool autoUpdate,
                                       PlaylistKind kind,
                                       const wxString& xtreamUser,
                                       const wxString& xtreamPass)
    : wxDialog(parent, wxID_ANY, _U("Edit Playlist"),
               wxDefaultPosition,
               wxSize(DIALOG_WIDTH, EDIT_DIALOG_HEIGHT))
    , m_title(title)
    , m_source(source)
    , m_userAgent(userAgent)
    , m_autoUpdate(autoUpdate)
    , m_playlistIndex(0)
    , m_kind(kind)
    , m_username(xtreamUser)
    , m_password(xtreamPass)
{
  initializeControls();
  setupLayout();
  bindEvents();
  Layout();
}

std::unique_ptr<EditPlaylistDialog>
EditPlaylistDialog::CreateWithSuggestedSource(
    wxWindow *parent, const wxString &title, const wxString &oldSource,
    const wxString &newSource, const wxString &userAgent, bool autoUpdate,
    PlaylistKind kind, const wxString &xtreamUser,
    const wxString &xtreamPass) {
  auto dlg = std::make_unique<EditPlaylistDialog>(
      parent, title, newSource, userAgent, autoUpdate, kind, xtreamUser,
      xtreamPass);
  dlg->m_sourceCtrl->SetToolTip(
      wxString::Format(_U("Old source: %s"), oldSource));
  return dlg;
}

void EditPlaylistDialog::initializeControls() {
  m_titleCtrl = new wxTextCtrl(this, wxID_ANY, m_title);
  m_sourceCtrl = new wxTextCtrl(this, wxID_ANY, m_source);
  m_userAgentCtrl = new wxTextCtrl(this, wxID_ANY, m_userAgent);

  if (m_kind == PlaylistKind::Xtream) {
    // Xtream: catalog auto-update is controlled globally (Settings → Xtream).
    m_autoUpdateInfo = new wxStaticText(
        this, wxID_ANY,
        _U("Catalog auto-update: Settings → Xtream → Auto-update catalog"));
    m_autoUpdateInfo->SetForegroundColour(*wxLIGHT_GREY);
  } else {
    m_autoUpdateCheck =
        new wxCheckBox(this, wxID_ANY, _U("Auto-update on startup"));
    m_autoUpdateCheck->SetValue(m_autoUpdate);
  }

  if (m_kind == PlaylistKind::Xtream) {
    m_userCtrl = new wxTextCtrl(this, wxID_ANY, m_username);
    m_passCtrl = new wxTextCtrl(this, wxID_ANY, m_password, wxDefaultPosition,
                                wxDefaultSize, wxTE_PASSWORD);
  }
}

void EditPlaylistDialog::setupLayout() {
  auto *mainSizer = new wxBoxSizer(wxVERTICAL);

  mainSizer->Add(createInputField(_U("Title:"), m_titleCtrl), 0,
                 wxEXPAND | wxALL, FromDIP(10));

  const wxString sourceLabel = (m_kind == PlaylistKind::Xtream)
                                   ? _U("Server URL:")
                                   : _U("URL / Path:");
  mainSizer->Add(createInputField(sourceLabel, m_sourceCtrl), 0,
                 wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  if (m_kind == PlaylistKind::Xtream && m_userCtrl && m_passCtrl) {
    mainSizer->Add(createInputField(_U("Username:"), m_userCtrl), 0,
                   wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));
    mainSizer->Add(createInputField(_U("Password:"), m_passCtrl), 0,
                   wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));
  }

  mainSizer->Add(createInputField(_U("User Agent:"), m_userAgentCtrl), 0,
                  wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));
  if (m_autoUpdateCheck)
    mainSizer->Add(m_autoUpdateCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM,
                   FromDIP(10));
  else if (m_autoUpdateInfo)
    mainSizer->Add(m_autoUpdateInfo, 0, wxLEFT | wxRIGHT | wxBOTTOM,
                   FromDIP(10));
  mainSizer->Add(createButtonSection(), 0, wxEXPAND | wxALL, FromDIP(10));

  SetSizer(mainSizer);
  // Fit dialog height to content: M3U shrinks (no user/pass fields),
  // Xtream grows (2 extra fields). Width stays fixed.
  const int minH = mainSizer->GetMinSize().GetHeight();
  SetClientSize(wxSize(DIALOG_WIDTH, minH));
}

wxSizer *EditPlaylistDialog::createInputField(const wxString &label,
                                              wxTextCtrl *ctrl) {
  auto *sizer = new wxBoxSizer(wxHORIZONTAL);
  sizer->Add(new wxStaticText(this, wxID_ANY, label), 0,
             wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
  sizer->Add(ctrl, 1, wxEXPAND);
  return sizer;
}

wxSizer *EditPlaylistDialog::createButtonSection() {
  auto *buttonSizer = new wxBoxSizer(wxHORIZONTAL);

  auto *exportBtn = new wxButton(this, wxID_ANY, _U("Export as M3U"));
  exportBtn->Bind(wxEVT_BUTTON, &EditPlaylistDialog::onExport, this);

  buttonSizer->Add(exportBtn, 0, wxRIGHT, FromDIP(5));
  buttonSizer->AddStretchSpacer();
  buttonSizer->Add(CreateButtonSizer(wxOK | wxCANCEL), 0);

  return buttonSizer;
}

void EditPlaylistDialog::bindEvents() {
    Bind(wxEVT_BUTTON, &EditPlaylistDialog::onOK, this, wxID_OK);
}

void EditPlaylistDialog::onOK(wxCommandEvent& event) {
    m_title = m_titleCtrl->GetValue().Trim();
    m_source = m_sourceCtrl->GetValue().Trim();
    m_userAgent = m_userAgentCtrl->GetValue().Trim();
    if (m_autoUpdateCheck)
        m_autoUpdate = m_autoUpdateCheck->GetValue();
    // For Xtream: m_autoUpdate is not used (catalog autoupdate is global).

    if (m_title.IsEmpty()) {
        showError(this, _U("Please enter a title"));
        return;
    }

    if (m_kind == PlaylistKind::Xtream) {
        m_username = m_userCtrl ? m_userCtrl->GetValue().Trim() : wxString();
        m_password = m_passCtrl ? m_passCtrl->GetValue().Trim() : wxString();
        if (m_source.IsEmpty()) {
            showError(this, _U("Please enter Server URL"));
            return;
        }
        if (m_username.IsEmpty()) {
            showError(this, _U("Please enter Username"));
            return;
        }
        if (m_password.IsEmpty()) {
            showError(this, _U("Please enter Password"));
            return;
        }
    }

    event.Skip();
}

// ---- helper -----------------------------------------------------------
static wxString ensureM3uExtension(const wxString& path)
{
    // wxFileName normalises separators and lets us query the extension.
    wxFileName fn(path);
    if (!fn.HasExt()) {
        // No extension – add the default .m3u
        fn.SetExt("m3u");
    } else if (fn.GetExt().CmpNoCase("m3u") != 0) {
        // User supplied a different extension – keep it (or force .m3u
        // if you prefer uncomment the line below)
        // fn.SetExt("m3u");
    }
    return fn.GetFullPath();
}

// -----------------------------------------------------------------------
void EditPlaylistDialog::onExport(wxCommandEvent& WXUNUSED(event))
{
    // i18n: описание переводится, маска и '|' — константы кода.
    const wxString m3uWildcard =
        _U("M3U files") + " (*.m3u)|*.m3u";

    wxFileDialog dlg(this,
                     _U("Export Playlist"), "", "",
                     m3uWildcard,
                     wxFD_SAVE | wxFD_OVERWRITE_PROMPT);

    if (dlg.ShowModal() != wxID_OK) return;

    wxString rawPath = dlg.GetPath();
    wxString outPath = ensureM3uExtension(rawPath);

    auto* parent = dynamic_cast<MainFrame*>(GetParent());
    if (!parent) { showError(this, _U("Unable to locate parent frame")); return; }

    Playlist* pl = parent->GetPlaylistByIndex(m_playlistIndex);
    if (!pl) { showError(this, _U("Playlist not found")); return; }

    // ✅ Используем геттеры
    wxString m3u = "#EXTM3U\n";
    for (const auto& ch : pl->getChannels())
        m3u << "#EXTINF:0," << wxString::FromUTF8(ch.getName()) << "\n"
            << wxString::FromUTF8(ch.getUrl()) << "\n";

    wxFileName fn(outPath);
    if (!fn.DirExists() &&
        !wxFileName::Mkdir(fn.GetPath(),
                           wxS_DIR_DEFAULT,
                           wxPATH_MKDIR_FULL)) {
        showError(this,
                  wxString::Format(_U("Cannot create folder \"%s\""),
                                   fn.GetPath()));
        return;
    }

    wxFile   tempFile;
    wxString tempPath = outPath + ".tmp";

    if (!tempFile.Create(tempPath, true)) {
        showError(this,
                  wxString::Format(_U("Cannot create file \"%s\""), tempPath));
        return;
    }

    size_t len     = m3u.length();
    size_t written = tempFile.Write(m3u.ToUTF8(), len);
    if (written != len) {
        tempFile.Close();
        wxRemoveFile(tempPath);
        showError(this, _U("Write error while creating the playlist file"));
        return;
    }
    tempFile.Close();

    if (!wxRenameFile(tempPath, outPath, true)) {
        wxRemoveFile(tempPath);
        showError(this,
                  wxString::Format(
                      _U("Failed to rename temporary file to \"%s\""),
                      outPath));
        return;
    }

    wxMessageBox(wxString::Format(
                     _U("Playlist exported successfully to:\n%s"), outPath),
                 _U("Export successful"),
                 wxOK | wxICON_INFORMATION,
                 this);
}

//============================================
// Remove playlist dialog
//============================================

// Обработчик кнопки "Да" для диалога удаления
static void onRemoveDialogYes(wxDialog* dlg, wxCheckBox* removeSourceCheck, bool& removeSource)
{
    removeSource = removeSourceCheck->IsChecked();
    dlg->EndModal(wxID_YES);
}

// Обработчик кнопки "Нет" для диалога удаления
static void onRemoveDialogNo(wxDialog* dlg)
{
    dlg->EndModal(wxID_NO);
}

bool showRemovePlaylistDialog(wxWindow *parent, const Playlist *playlist,
                              bool &removeSource) {
  wxDialog dlg(parent, wxID_ANY, _U("Remove Playlist"), wxDefaultPosition,
               wxDefaultSize);
  wxBoxSizer *mainSizer = new wxBoxSizer(wxVERTICAL);

  wxStaticText *msg = new wxStaticText(
      &dlg, wxID_ANY,
      wxString::Format(_U("Remove playlist \"%s\"?"),
                       wxString::FromUTF8(playlist->getTitle())));
  mainSizer->Add(msg, 0, wxALL | wxEXPAND, dlg.FromDIP(10));

  wxCheckBox *removeSourceCheck =
      new wxCheckBox(&dlg, wxID_ANY, _U("Remove source file"));
  if (playlist->isUrl()) {
    removeSourceCheck->Disable();
  }
  mainSizer->Add(removeSourceCheck, 0, wxALL | wxEXPAND, dlg.FromDIP(10));

  wxStdDialogButtonSizer *btnSizer = new wxStdDialogButtonSizer();
  wxButton *yesBtn = new wxButton(&dlg, wxID_YES, _U("Yes"));
  wxButton *noBtn = new wxButton(&dlg, wxID_NO, _U("No"));

  btnSizer->AddButton(yesBtn);
  btnSizer->AddButton(noBtn);
  btnSizer->Realize();

  mainSizer->AddStretchSpacer(1);
  mainSizer->Add(btnSizer, 0, wxALL | wxEXPAND, dlg.FromDIP(10));

  dlg.SetSizer(mainSizer);

  wxSize clientSz = mainSizer->CalcMin();
  clientSz.IncTo(dlg.FromDIP(wxSize(400, 160)));
  dlg.SetClientSize(clientSz);
  dlg.SetMinSize(dlg.GetSize());
  dlg.CentreOnParent();

  yesBtn->Bind(wxEVT_BUTTON, [&](wxCommandEvent &) {
    onRemoveDialogYes(&dlg, removeSourceCheck, removeSource);
  });
  noBtn->Bind(wxEVT_BUTTON, [&](wxCommandEvent &) { onRemoveDialogNo(&dlg); });

  if (dlg.ShowModal() == wxID_YES) {
    return true;
  }
  return false;
}
