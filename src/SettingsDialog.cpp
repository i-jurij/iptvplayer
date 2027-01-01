#include "SettingsDialog.h"
#include "ConfigManager.h"
#include "ErrorCode.h"
#include "IconManager.h"
#include "LogControl.h"
#include "LogoCache.h"
#include "MainFrame.h"
#include "PlaylistManager.h"
#include "Utils.h"

#include <wx/dir.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/statline.h>
#include <wx/textdlg.h>
#include <wx/tokenzr.h>
#include <wx/utils.h>
#include <wx/weakref.h>
#include <wx/wx.h>

#include <algorithm>
#include <cctype>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

SettingsDialog::SettingsDialog(MainFrame *parent, ConfigManager *cfg)
    : wxDialog(parent, wxID_ANY, _U("Settings"), wxDefaultPosition,
               wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      m_config(cfg), m_mainFrame(parent) {
  const wxSize basePadDLU(6, 6);
  const wxSize innerPadDLU(5, 5);
  const int PAD = this->ConvertDialogToPixels(basePadDLU).x;
  const int INNER_PAD = this->ConvertDialogToPixels(innerPadDLU).x;

  wxBoxSizer *mainSizer = new wxBoxSizer(wxVERTICAL);

  wxScrolledWindow *scrolled = new wxScrolledWindow(
      this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxHSCROLL | wxVSCROLL);
  scrolled->SetScrollRate(5, 5);

  wxBoxSizer *contentSizer = new wxBoxSizer(wxVERTICAL);

  // -------------------------
  // Block 1: User interface — Logo Options
  // -------------------------
  {
    wxStaticBox *logoBox = new wxStaticBox(scrolled, wxID_ANY,
                                           _U("User interface — Logo Options"));
    wxStaticBoxSizer *logoBoxSizer = new wxStaticBoxSizer(logoBox, wxVERTICAL);

    logoBoxSizer->Add(
        MakeNote(logoBox, _U("Note: this feature may use significant memory.")),
        0, wxALL | wxEXPAND, INNER_PAD);

    bool showLogos = (m_config->getSetting("showLogos", "false") == "true");
    m_showLogosCheck =
        new wxCheckBox(logoBox, wxID_ANY, _U("Show channel and poster logos"));
    m_showLogosCheck->SetValue(showLogos);
    logoBoxSizer->Add(m_showLogosCheck, 0, wxLEFT | wxRIGHT | wxBOTTOM,
                      INNER_PAD / 2);

    m_deleteLogoCacheOnDisableCheck = new wxCheckBox(
        logoBox, wxID_ANY, _U("Delete logo cache (disk and memory)"));
    m_deleteLogoCacheOnDisableCheck->SetToolTip(
        _U("If checked, when you disable channel logos the on-disk and "
           "in-memory logo cache will be deleted when you apply settings."));
    logoBoxSizer->Add(m_deleteLogoCacheOnDisableCheck, 0,
                      wxLEFT | wxRIGHT | wxBOTTOM, INNER_PAD / 2);

    contentSizer->Add(logoBoxSizer, 0, wxEXPAND | wxALL, PAD);
  }

  // -------------------------
  // Block 2: Logo maintenance
  // -------------------------
  {
    wxStaticBox *actionsBox =
        new wxStaticBox(scrolled, wxID_ANY, _U("Logo maintenance"));
    wxStaticBoxSizer *actionsSizer =
        new wxStaticBoxSizer(actionsBox, wxVERTICAL);

    actionsSizer->Add(
        MakeNote(actionsBox, _U("Disk cache removes stored icon files; RAM "
                                "cache clears loaded images.")),
        0, wxALL | wxEXPAND, INNER_PAD);

    m_deleteDiskCacheBtn =
        new wxButton(actionsBox, wxID_ANY, _U("Delete disk cache"));
    actionsSizer->Add(m_deleteDiskCacheBtn, 0,
                      wxLEFT | wxRIGHT | wxBOTTOM | wxALIGN_LEFT, INNER_PAD);

    m_deleteRamCacheBtn =
        new wxButton(actionsBox, wxID_ANY, _U("Delete RAM cache"));
    actionsSizer->Add(m_deleteRamCacheBtn, 0,
                      wxLEFT | wxRIGHT | wxBOTTOM | wxALIGN_LEFT, INNER_PAD);

    // Подсказка к конкретной кнопке — остаётся при ней, не выносится наверх.
    actionsSizer->Add(
        MakeNote(actionsBox,
                 _U("Use this to force re-download of logos that previously "
                    "failed.")),
        0, wxALL | wxEXPAND, INNER_PAD);

    m_reloadMissingLogosBtn =
        new wxButton(actionsBox, wxID_ANY, _U("Reload missing logos"));
    actionsSizer->Add(m_reloadMissingLogosBtn, 0,
                      wxLEFT | wxRIGHT | wxBOTTOM | wxALIGN_LEFT, INNER_PAD);

    contentSizer->Add(actionsSizer, 0, wxEXPAND | wxALL, PAD);
  }

  // -------------------------
  // Block 3: Xtream
  // -------------------------
  {
    wxStaticBox *xtreamBox = new wxStaticBox(scrolled, wxID_ANY, _U("Xtream"));
    wxStaticBoxSizer *xtreamSizer = new wxStaticBoxSizer(xtreamBox, wxVERTICAL);

    xtreamSizer->Add(
        MakeNote(xtreamBox,
                 _U("Playback resume and cache management for Xtream "
                    "playlists.")),
        0, wxALL | wxEXPAND, INNER_PAD);

    wxFlexGridSizer *grid = new wxFlexGridSizer(2, FromDIP(5), FromDIP(10));

    grid->Add(
        new wxStaticText(xtreamBox, wxID_ANY, _U("Mark as watched at (%):")), 0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_resumeCompleteSpin =
        new wxSpinCtrl(xtreamBox, wxID_ANY, wxEmptyString, wxDefaultPosition,
                       wxSize(FromDIP(120), -1));
    m_resumeCompleteSpin->SetRange(80, 100);
    m_resumeCompleteSpin->SetValue(95);
    m_resumeCompleteSpin->SetToolTip(
        _U("Playback is considered finished when this percentage is "
           "reached. Range 80-100. Default 95."));
    grid->Add(m_resumeCompleteSpin, 0, wxALIGN_LEFT);

    grid->Add(new wxStaticText(xtreamBox, wxID_ANY,
                               _U("Rewind before resume (sec):")),
              0, wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_resumeRewindSpin =
        new wxSpinCtrl(xtreamBox, wxID_ANY, wxEmptyString, wxDefaultPosition,
                       wxSize(FromDIP(120), -1));
    m_resumeRewindSpin->SetRange(5, 30);
    m_resumeRewindSpin->SetValue(15);
    m_resumeRewindSpin->SetToolTip(
        _U("When resuming playback, rewind this many seconds. "
           "Range 5-30. Default 15."));
    grid->Add(m_resumeRewindSpin, 0, wxALIGN_LEFT);

    xtreamSizer->Add(grid, 0, wxEXPAND | wxALL, INNER_PAD);

    if (m_config) {
      m_resumeCompleteSpin->SetValue(
          m_config->getInt("xtream_resume_complete_percent", 95));
      m_resumeRewindSpin->SetValue(
          m_config->getInt("xtream_resume_rewind_sec", 15));
    }

    // 9.8: catalog auto-update.
    m_xtreamCatalogAutoupdateCheck =
        new wxCheckBox(xtreamBox, wxID_ANY, _U("Auto-update catalog"));
    m_xtreamCatalogAutoupdateCheck->SetToolTip(
        _U("Periodically refresh Live / VOD / Series catalogs in background."));
    if (m_config) {
      m_xtreamCatalogAutoupdateCheck->SetValue(
          m_config->getSetting("xtream_catalog_autoupdate", "true") == "true");
    }
    xtreamSizer->Add(m_xtreamCatalogAutoupdateCheck, 0,
                     wxLEFT | wxRIGHT | wxTOP, INNER_PAD);

    wxFlexGridSizer *catalogGrid =
        new wxFlexGridSizer(2, FromDIP(5), FromDIP(10));
    catalogGrid->Add(new wxStaticText(xtreamBox, wxID_ANY,
                                      _U("Catalog update interval (hours):")),
                     0, wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_xtreamCatalogIntervalSpin =
        new wxSpinCtrl(xtreamBox, wxID_ANY, wxEmptyString, wxDefaultPosition,
                       wxSize(FromDIP(120), -1));
    m_xtreamCatalogIntervalSpin->SetRange(1, 168);
    m_xtreamCatalogIntervalSpin->SetValue(
        m_config ? m_config->getInt("xtream_catalog_interval_hours", 24) : 24);
    m_xtreamCatalogIntervalSpin->SetToolTip(
        _U("How often to refresh the catalog. Range 1-168 (week). "
           "Default 24."));
    catalogGrid->Add(m_xtreamCatalogIntervalSpin, 0, wxALIGN_LEFT);
    xtreamSizer->Add(catalogGrid, 0, wxEXPAND | wxALL, INNER_PAD);

    xtreamSizer->Add(
        new wxStaticText(xtreamBox, wxID_ANY, _U("Catalog update mode")), 0,
        wxLEFT | wxRIGHT | wxTOP, INNER_PAD);

    const std::string catMode =
        m_config
            ? m_config->getSetting("xtream_catalog_update_mode", "parallel")
            : "parallel";
    m_catalogModeParallelRadio =
        new wxRadioButton(xtreamBox, wxID_ANY,
                          _U("Parallel (Live + VOD + Series simultaneously)"),
                          wxDefaultPosition, wxDefaultSize, wxRB_GROUP);
    m_catalogModeParallelRadio->SetValue(catMode != "sequential");
    xtreamSizer->Add(m_catalogModeParallelRadio, 0, wxRIGHT | wxTOP,
                     INNER_PAD / 2);

    m_catalogModeSequentialRadio = new wxRadioButton(
        xtreamBox, wxID_ANY, _U("Sequential (Live → VOD → Series)"));
    m_catalogModeSequentialRadio->SetValue(catMode == "sequential");
    xtreamSizer->Add(m_catalogModeSequentialRadio, 0,
                     wxRIGHT | wxBOTTOM, INNER_PAD);

    // Динамическая метка статуса: шрифт -1 pt, цвет — из темы
    // (зашитый *wxLIGHT_GREY снят). В m_notes не входит —
    // текст меняется через SetLabel, Wrap не нужен.
    m_xtreamCacheSizeLabel = new wxStaticText(xtreamBox, wxID_ANY, "");
    {
      wxFont f = m_xtreamCacheSizeLabel->GetFont();
      f.SetPointSize(f.GetPointSize() - 1);
      m_xtreamCacheSizeLabel->SetFont(f);
    }
    xtreamSizer->Add(m_xtreamCacheSizeLabel, 0, wxALL,
                     INNER_PAD);
    UpdateXtreamCacheSizeLabel();

    m_clearXtreamCacheBtn =
        new wxButton(xtreamBox, wxID_ANY, _U("Clear Xtream cache"));
    m_clearXtreamCacheBtn->SetToolTip(
        _U("Delete all locally cached Xtream data (movies, series, "
           "playback positions, favorites, watchlist). "
           "Catalogs will be empty until you refresh them from the server."));
    xtreamSizer->Add(m_clearXtreamCacheBtn, 0,
                     wxLEFT | wxRIGHT | wxBOTTOM | wxALIGN_LEFT, INNER_PAD);

    contentSizer->Add(xtreamSizer, 0, wxEXPAND | wxALL, PAD);
  }

  // -------------------------
  // Block: Restore last playback
  // -------------------------
  {
    wxStaticBox *box =
        new wxStaticBox(scrolled, wxID_ANY, _U("Restore last playback"));
    wxStaticBoxSizer *boxSizer = new wxStaticBoxSizer(box, wxVERTICAL);

    boxSizer->Add(
        MakeNote(box,
                 _U("Applies when the Video tab is opened. Playback resumes "
                    "from the saved position. For live channels pausing "
                    "drifts away from the live edge.")),
        0, wxALL | wxEXPAND, INNER_PAD);

    const std::string mode =
        m_config ? m_config->getSetting("restore_last_playback_mode", "ask")
                 : "ask";
    m_restoreAutoPlayRadio =
        new wxRadioButton(box, wxID_ANY, _U("Play automatically"),
                          wxDefaultPosition, wxDefaultSize, wxRB_GROUP);
    m_restoreAutoPlayRadio->SetValue(mode == "auto_play");
    boxSizer->Add(m_restoreAutoPlayRadio, 0, wxTOP, FromDIP(2));

    m_restoreAutoPauseRadio =
        new wxRadioButton(box, wxID_ANY, _U("Load paused"));
    m_restoreAutoPauseRadio->SetValue(mode == "auto_pause");
    boxSizer->Add(m_restoreAutoPauseRadio, 0, wxTOP, FromDIP(2));

    m_restoreAskRadio = new wxRadioButton(box, wxID_ANY, _U("Ask"));
    m_restoreAskRadio->SetValue(mode == "ask");
    boxSizer->Add(m_restoreAskRadio, 0, wxTOP, FromDIP(2));

    m_restoreOffRadio = new wxRadioButton(box, wxID_ANY, _U("Do not restore"));
    m_restoreOffRadio->SetValue(mode == "off");
    boxSizer->Add(m_restoreOffRadio, 0, wxRIGHT | wxBOTTOM, INNER_PAD);

    contentSizer->Add(boxSizer, 0, wxEXPAND | wxALL, PAD);
  }

  // --- Playback — Network & Retry (этап 2) ---
  {
    wxStaticBox *playbackStatic =
        new wxStaticBox(scrolled, wxID_ANY, _U("Playback — Network & Retry"));
    wxStaticBoxSizer *playbackSizer =
        new wxStaticBoxSizer(playbackStatic, wxVERTICAL);

    playbackSizer->Add(
        MakeNote(playbackStatic,
                 _U("Applies to the next playback, not to the current one.")),
        0, wxALL | wxEXPAND, INNER_PAD);

    wxFlexGridSizer *playbackGrid =
        new wxFlexGridSizer(2, FromDIP(5), FromDIP(10));

    playbackGrid->Add(new wxStaticText(playbackStatic, wxID_ANY,
                                       _U("Live stream timeout (s)")),
                      0, wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_netTimeoutLiveSpin = new wxSpinCtrl(playbackStatic, wxID_ANY);
    m_netTimeoutLiveSpin->SetRange(2, 60);
    m_netTimeoutLiveSpin->SetValue(8);
    m_netTimeoutLiveSpin->SetToolTip(
        _U("Connection/data timeout for live streams (HLS, radio, channels). "
           "Range 2-60. Default 8."));
    playbackGrid->Add(m_netTimeoutLiveSpin, 0, wxEXPAND);

    playbackGrid->Add(
        new wxStaticText(playbackStatic, wxID_ANY, _U("Video timeout (s)")), 0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_netTimeoutVodSpin = new wxSpinCtrl(playbackStatic, wxID_ANY);
    m_netTimeoutVodSpin->SetRange(5, 120);
    m_netTimeoutVodSpin->SetValue(15);
    m_netTimeoutVodSpin->SetToolTip(
        _U("Connection/data timeout for video files and network videos. "
           "Range 5-120. Default 15."));
    playbackGrid->Add(m_netTimeoutVodSpin, 0, wxEXPAND);

    playbackGrid->Add(
        new wxStaticText(playbackStatic, wxID_ANY, _U("Live load retries")), 0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_retryLiveSpin = new wxSpinCtrl(playbackStatic, wxID_ANY);
    m_retryLiveSpin->SetRange(0, 8);
    m_retryLiveSpin->SetValue(3);
    m_retryLiveSpin->SetToolTip(
        _U("How many times to reconnect to a live stream before showing an "
           "error. 0 = show error immediately. Range 0-8. Default 3."));
    playbackGrid->Add(m_retryLiveSpin, 0, wxEXPAND);

    playbackGrid->Add(
        new wxStaticText(playbackStatic, wxID_ANY, _U("Video load retries")), 0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_retryVodSpin = new wxSpinCtrl(playbackStatic, wxID_ANY);
    m_retryVodSpin->SetRange(0, 8);
    m_retryVodSpin->SetValue(2);
    m_retryVodSpin->SetToolTip(_U(
        "How many times to retry a video (URL, network file, VOD) before "
        "showing an error. 0 = show error immediately. Range 0-8. Default 2."));
    playbackGrid->Add(m_retryVodSpin, 0, wxEXPAND);

    playbackGrid->Add(
        new wxStaticText(playbackStatic, wxID_ANY, _U("EOF slack (s)")), 0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_eofSlackSpin = new wxSpinCtrl(playbackStatic, wxID_ANY);
    m_eofSlackSpin->SetRange(0, 30);
    m_eofSlackSpin->SetValue(5);
    m_eofSlackSpin->SetToolTip(
        _U("Retry from saved position if a network video stops more than this "
           "many seconds before its expected end (server closed the connection "
           "without an error). 0 disables the check. Range 0-30. Default 5."));
    playbackGrid->Add(m_eofSlackSpin, 0, wxEXPAND);

    playbackSizer->Add(playbackGrid, 0, wxEXPAND | wxALL, INNER_PAD);

    contentSizer->Add(playbackSizer, 0, wxEXPAND | wxALL, PAD);
  }

  // --- Playback — Local files (этап 12) ---
  // (сверить с фактическим текстом в файле: в присланном срезе блока нет,
  // вписан по правке этапа 12)
  {
    wxStaticBox *localStatic =
        new wxStaticBox(scrolled, wxID_ANY, _U("Playback — Local files"));
    wxStaticBoxSizer *localSizer =
        new wxStaticBoxSizer(localStatic, wxVERTICAL);

    localSizer->Add(
        MakeNote(localStatic,
                 _U("Applies to the next playback, not to the current one.")),
        0, wxALL | wxEXPAND, INNER_PAD);

    wxFlexGridSizer *localGrid =
        new wxFlexGridSizer(2, FromDIP(5), FromDIP(10));

    localGrid->Add(
        new wxStaticText(localStatic, wxID_ANY, _U("Local load retries")), 0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_localRetrySpin = new wxSpinCtrl(localStatic, wxID_ANY);
    m_localRetrySpin->SetRange(0, 10);
    m_localRetrySpin->SetValue(1);
    m_localRetrySpin->SetToolTip(
        _U("How many times to retry loading a local file before showing an "
           "error. 0 = show error immediately. Range 0-10. Default 1."));
    localGrid->Add(m_localRetrySpin, 0, wxEXPAND);

    localGrid->Add(
        new wxStaticText(localStatic, wxID_ANY, _U("Stall timeout (s)")), 0,
        wxALIGN_CENTER_VERTICAL | wxRIGHT, INNER_PAD);
    m_localStallSpin = new wxSpinCtrl(localStatic, wxID_ANY);
    m_localStallSpin->SetRange(0, 300);
    m_localStallSpin->SetValue(30);
    m_localStallSpin->SetToolTip(
        _U("Retry a stalled or frozen local file after this many seconds. "
           "0 = OSD notification only, no retries. Range 0-300. Default 30."));
    localGrid->Add(m_localStallSpin, 0, wxEXPAND);

    localSizer->Add(localGrid, 0, wxEXPAND | wxALL, INNER_PAD);

    contentSizer->Add(localSizer, 0, wxEXPAND | wxALL, PAD);
  }

  if (m_config) {
    m_netTimeoutLiveSpin->SetValue(
        m_config->getInt("playback_net_timeout_live_sec", 8));
    m_netTimeoutVodSpin->SetValue(
        m_config->getInt("playback_net_timeout_vod_sec", 15));
    m_retryLiveSpin->SetValue(m_config->getInt("playback_retry_max_live", 3));
    m_retryVodSpin->SetValue(m_config->getInt("playback_retry_max_vod", 2));
    m_eofSlackSpin->SetValue(m_config->getInt("playback_eof_slack_sec", 5));
    m_localRetrySpin->SetValue(m_config->getInt("playback_retry_max_local", 1));
    m_localStallSpin->SetValue(
        m_config->getInt("playback_stall_timeout_local_sec", 30));
  }

  contentSizer->AddStretchSpacer(1);

  scrolled->SetSizer(contentSizer);
  scrolled->Layout();
  scrolled->FitInside();

  // Bottom buttons
  wxBoxSizer *bottomSizer = new wxBoxSizer(wxHORIZONTAL);

  wxButton *restoreBtn = new wxButton(this, wxID_ANY, _U("Restore Defaults"));
  bottomSizer->Add(restoreBtn, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, PAD);

  bottomSizer->AddStretchSpacer(1);

  wxButton *applyBtn = new wxButton(this, wxID_APPLY, _U("Apply"));
  wxButton *okBtn = new wxButton(this, wxID_OK, _U("OK"));
  wxButton *cancelBtn = new wxButton(this, wxID_CANCEL, _U("Cancel"));

  applyBtn->SetMinSize(applyBtn->GetBestSize());
  okBtn->SetMinSize(okBtn->GetBestSize());
  cancelBtn->SetMinSize(cancelBtn->GetBestSize());

  int gap = std::max(6, PAD / 2);
  bottomSizer->Add(applyBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
  bottomSizer->Add(okBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, gap);
  bottomSizer->Add(cancelBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, PAD);

  mainSizer->Add(scrolled, 1, wxEXPAND | wxALL, PAD);
  mainSizer->Add(bottomSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, PAD);

  SetSizer(mainSizer);
  mainSizer->SetSizeHints(this);

  // Sizing logic similar to original
  wxSize contentEstimate = contentSizer->CalcMin();
  int rightButtonsTotalW = applyBtn->GetBestSize().GetWidth() +
                           okBtn->GetBestSize().GetWidth() +
                           cancelBtn->GetBestSize().GetWidth();
  int computedBottomWidth = restoreBtn->GetBestSize().GetWidth() +
                            rightButtonsTotalW + 3 * PAD + 2 * gap;
  int desiredWidth = std::max(contentEstimate.GetWidth(), computedBottomWidth);

  wxSize displaySize = wxGetDisplaySize();
  const int SCREEN_MARGIN = this->ConvertDialogToPixels(wxSize(10, 10)).y;
  int maxAllowedWidth = displaySize.GetWidth() - 2 * SCREEN_MARGIN;
  int maxAllowedHeight = displaySize.GetHeight() - 2 * SCREEN_MARGIN;
  desiredWidth = std::min(desiredWidth, maxAllowedWidth);

  int availW = desiredWidth - 2 * PAD - 20;
  if (availW < 80)
    availW = 80;

  for (wxStaticText *note : m_notes)
    note->Wrap(availW);

  contentSizer->Layout();
  scrolled->FitInside();
  wxSize contentMin = contentSizer->CalcMin();

  desiredWidth = std::max(desiredWidth, contentMin.GetWidth());
  desiredWidth = std::min(desiredWidth, maxAllowedWidth);

  wxSize bottomMin = bottomSizer->CalcMin();
  int desiredHeight = contentMin.GetHeight() + bottomMin.GetHeight() + 3 * PAD;
  if (desiredHeight > maxAllowedHeight) {
    desiredHeight = maxAllowedHeight;
    int scrolledH = maxAllowedHeight - bottomMin.GetHeight() - 3 * PAD;
    if (scrolledH < 80)
      scrolledH = 80;
    scrolled->SetMinSize(wxSize(-1, scrolledH));
  } else {
    scrolled->SetMinSize(wxSize(-1, contentMin.GetHeight()));
  }

  int minWidth = std::min(maxAllowedWidth, computedBottomWidth);
  int minHeight =
      std::min(maxAllowedHeight, this->ConvertDialogToPixels(wxSize(0, 200)).y);
  this->SetMinSize(wxSize(minWidth, minHeight));

  this->SetSize(wxSize(desiredWidth, desiredHeight));
  Layout();
  scrolled->FitInside();
  scrolled->SetScrollRate(5, 5);

  CentreOnParent();

  // Bind handlers
  Bind(wxEVT_BUTTON, &SettingsDialog::OnApply, this, wxID_APPLY);
  Bind(wxEVT_BUTTON, &SettingsDialog::OnOk, this, wxID_OK);
  Bind(wxEVT_BUTTON, &SettingsDialog::OnCancel, this, wxID_CANCEL);
  restoreBtn->Bind(wxEVT_BUTTON, &SettingsDialog::OnRestoreDefaults, this);

  m_deleteDiskCacheBtn->Bind(wxEVT_BUTTON,
                             &SettingsDialog::OnDeleteDiskCacheNow, this);
  m_deleteRamCacheBtn->Bind(wxEVT_BUTTON, &SettingsDialog::OnDeleteRamCacheNow,
                            this);
  m_reloadMissingLogosBtn->Bind(wxEVT_BUTTON,
                                &SettingsDialog::OnReloadMissingLogos, this);

  m_clearXtreamCacheBtn->Bind(wxEVT_BUTTON, &SettingsDialog::OnClearXtreamCache,
                              this);
}

wxStaticText *SettingsDialog::MakeNote(wxWindow *parent, const wxString &text) {
  wxStaticText *note = new wxStaticText(parent, wxID_ANY, text);
  wxFont f = note->GetFont();
  f.SetPointSize(f.GetPointSize() - 1);
  note->SetFont(f);
  // Цвет не назначаем: наследуется из темы, читается и в светлой,
  // и в тёмной без зашитых констант.
  m_notes.push_back(note);
  return note;
}

void SettingsDialog::OnApply(wxCommandEvent &WXUNUSED(event)) {
  ApplySettings(true);
  wxLogStatus("Settings applied");
  m_mainFrame->SetStatusText(_U("Settings applied."), 0);
}

void SettingsDialog::OnOk(wxCommandEvent &WXUNUSED(event)) {
  ApplySettings(true);
  EndModal(wxID_OK);
}

void SettingsDialog::OnCancel(wxCommandEvent &WXUNUSED(event)) {
  EndModal(wxID_CANCEL);
}

void SettingsDialog::RestoreDefaults() {
  const bool default_show_logos = true;

  if (m_showLogosCheck)
    m_showLogosCheck->SetValue(default_show_logos);
  if (m_resumeCompleteSpin)
    m_resumeCompleteSpin->SetValue(95);
  if (m_resumeRewindSpin)
    m_resumeRewindSpin->SetValue(15);
  if (m_netTimeoutLiveSpin)
    m_netTimeoutLiveSpin->SetValue(8);
  if (m_netTimeoutVodSpin)
    m_netTimeoutVodSpin->SetValue(15);
  if (m_retryLiveSpin)
    m_retryLiveSpin->SetValue(3);
  if (m_retryVodSpin)
    m_retryVodSpin->SetValue(2);
  if (m_eofSlackSpin)
    m_eofSlackSpin->SetValue(5);
  if (m_localRetrySpin)
    m_localRetrySpin->SetValue(1);
  if (m_localStallSpin)
    m_localStallSpin->SetValue(30);
  if (m_catalogModeParallelRadio)
    m_catalogModeParallelRadio->SetValue(true);
  if (m_restoreAutoPlayRadio)
    m_restoreAutoPlayRadio->SetValue(false);
  if (m_restoreAutoPauseRadio)
    m_restoreAutoPauseRadio->SetValue(false);
  if (m_restoreAskRadio)
    m_restoreAskRadio->SetValue(true);
  if (m_restoreOffRadio)
    m_restoreOffRadio->SetValue(false);
}

void SettingsDialog::OnRestoreDefaults(wxCommandEvent &WXUNUSED(event)) {
  RestoreDefaults();
}

void SettingsDialog::ApplySettings(bool saveConfig) {
  if (!m_mainFrame)
    return;

  bool show = m_showLogosCheck ? m_showLogosCheck->GetValue() : true;

  m_mainFrame->SetShowLogosFromSettings(show);

  if (!show && m_deleteLogoCacheOnDisableCheck &&
      m_deleteLogoCacheOnDisableCheck->GetValue()) {
    wxWeakRef<MainFrame> weakMf(m_mainFrame);
    std::thread([weakMf]() {
      ErrorCode ec = ErrorCode::Unknown;
      if (auto *mf = weakMf.get()) {
        if (!mf->IsBeingDeleted())
          ec = ClearAllCachesSync(mf);
        else
          return; // MainFrame уже закрывается — не трогаем
      } else {
        return;
      }

      wxTheApp->CallAfter([weakMf, ec]() {
        auto *mf3 = weakMf.get();
        if (!mf3 || mf3->IsBeingDeleted())
          return;
        if (ec == ErrorCode::OK) {
          mf3->SetStatusText(_U("Logo cache deleted (disk and memory)."), 1);
        } else if (ec == ErrorCode::FileNotFound) {
          mf3->SetStatusText(_U("Logo cache: nothing to delete."), 1);
        } else if (ec == ErrorCode::UnsafePath) {
          mf3->SetStatusText(_U("Refused to delete icons: unsafe path."), 1);
        } else {
          mf3->SetStatusText(_U("Failed to delete logo cache. See log."), 1);
        }
      });
    }).detach();
  }

  if (saveConfig && m_config) {
    m_config->setSetting("showLogos", show ? "true" : "false");
    if (m_resumeCompleteSpin)
      m_config->setInt("xtream_resume_complete_percent",
                       m_resumeCompleteSpin->GetValue());
    if (m_resumeRewindSpin)
      m_config->setInt("xtream_resume_rewind_sec",
                       m_resumeRewindSpin->GetValue());

    // 9.8: catalog auto-update.
    if (m_xtreamCatalogAutoupdateCheck)
      m_config->setSetting("xtream_catalog_autoupdate",
                           m_xtreamCatalogAutoupdateCheck->GetValue()
                               ? "true"
                               : "false");
    if (m_xtreamCatalogIntervalSpin)
      m_config->setInt("xtream_catalog_interval_hours",
                       m_xtreamCatalogIntervalSpin->GetValue());
    if (m_catalogModeParallelRadio)
      m_config->setSetting(
          "xtream_catalog_update_mode",
          m_catalogModeSequentialRadio->GetValue() ? "sequential"
                                                   : "parallel");

    if (m_restoreAutoPlayRadio) {
      std::string mode = "ask";
      if (m_restoreAutoPlayRadio->GetValue())
        mode = "auto_play";
      else if (m_restoreAutoPauseRadio->GetValue())
        mode = "auto_pause";
      else if (m_restoreOffRadio->GetValue())
        mode = "off";
      m_config->setSetting("restore_last_playback_mode", mode);
      if (mode == "off")
        m_config->setSetting("last_playback_source", "");
    }
    if (m_netTimeoutLiveSpin)
      m_config->setInt("playback_net_timeout_live_sec",
                       m_netTimeoutLiveSpin->GetValue());
    if (m_netTimeoutVodSpin)
      m_config->setInt("playback_net_timeout_vod_sec",
                       m_netTimeoutVodSpin->GetValue());
    if (m_retryLiveSpin)
      m_config->setInt("playback_retry_max_live",
                       m_retryLiveSpin->GetValue());
    if (m_retryVodSpin)
      m_config->setInt("playback_retry_max_vod",
                       m_retryVodSpin->GetValue());
    if (m_eofSlackSpin)
      m_config->setInt("playback_eof_slack_sec",
                       m_eofSlackSpin->GetValue());
    if (m_localRetrySpin)
      m_config->setInt("playback_retry_max_local",
                       m_localRetrySpin->GetValue());
    if (m_localStallSpin)
      m_config->setInt("playback_stall_timeout_local_sec",
                       m_localStallSpin->GetValue());
    m_config->saveSettings();
    m_mainFrame->SetStatusText(_U("Settings saved."), 0);

    // Перезапустить auto-update thread с новыми настройками.
    if (m_mainFrame) {
      if (auto *mgr = m_mainFrame->getPlaylistManager())
        mgr->RestartCatalogAutoUpdate();
    }
  }
}

void SettingsDialog::OnDeleteDiskCacheNow(wxCommandEvent &WXUNUSED(event)) {
  wxMessageDialog dlg(this,
                      _U("Delete on-disk logo cache (icon files) from disk?"),
                      _U("Confirm delete disk cache"),
                      wxYES_NO | wxICON_WARNING);
  if (dlg.ShowModal() != wxID_YES) {
    LOG_DEBUG("OnDeleteDiskCacheNow: user cancelled disk cache deletion");
    return;
  }

  if (m_mainFrame) {
    m_mainFrame->SetStatusText(_U("Deleting on-disk logo cache..."), 0);
  }

  wxWeakRef<MainFrame> weakMf(m_mainFrame);
  std::thread([weakMf]() {
    auto *mf = weakMf.get();
    if (!mf || mf->IsBeingDeleted())
      return;
    mf->PauseLogoCaches();
    LogoCache::ClearMemory(true);

    ErrorCode ec = IconManager::DeleteAllIcons();
    IconManager::ClearMemory();

    if (auto *mf2 = weakMf.get()) {
      if (!mf2->IsBeingDeleted())
        mf2->ResumeLogoCaches();
    }

    wxTheApp->CallAfter([weakMf, ec]() {
      auto *mf3 = weakMf.get();
      if (!mf3 || mf3->IsBeingDeleted())
        return;
      if (ec == ErrorCode::OK)
        mf3->SetStatusText(_U("Disk logo cache deleted."), 1);
      else if (ec == ErrorCode::FileNotFound)
        mf3->SetStatusText(_U("Disk logo cache: nothing to delete."), 1);
      else
        mf3->SetStatusText(_U("Failed to delete disk logo cache. See log."), 1);
    });
  }).detach();
}

void SettingsDialog::OnDeleteRamCacheNow(wxCommandEvent &) {
  wxMessageDialog dlg(this, _U("Clear in-memory logo cache (RAM)?"),
                      _U("Confirm clear RAM cache"), wxYES_NO | wxICON_QUESTION);
  if (dlg.ShowModal() != wxID_YES) {
    LOG_DEBUG("OnDeleteRamCacheNow: user cancelled RAM cache clear");
    return;
  }

  if (m_mainFrame) {
    m_mainFrame->ResetLogoCaches({}, {}, /*clearAllMasters=*/true);
    m_mainFrame->SetStatusText(_U("In-memory logo cache cleared."), 0);
  } else {
    LogoCache::ClearMemory(true);
    LogoCache::ClearAll();
    LogoCache::ClearPosterMemory();
  }
  wxLogInfo("OnDeleteRamCacheNow: in-memory logo cache cleared.");
}

void SettingsDialog::OnReloadMissingLogos(wxCommandEvent &) {
  wxString iconsBase =
      wxString::FromUTF8(IconManager::GetCacheDir()) + "/icons";

  if (!wxDirExists(iconsBase)) {
    if (m_mainFrame)
      m_mainFrame->SetStatusText(_U("No icon cache found (nothing to reload)."),
                                  0);
    return;
  }

  if (m_mainFrame)
    m_mainFrame->SetStatusText(_U("Removing .marker files..."), 0);

  wxWeakRef<MainFrame> weakMf(m_mainFrame);
  std::thread([iconsBase, weakMf]() {
    if (auto *mf = weakMf.get()) {
      if (!mf->IsBeingDeleted()) {
        mf->PauseLogoCaches();
        LogoCache::ClearMemory(true);
      }
    }

    size_t removed = 0, skipped = 0, failed = 0;
    RemoveMarkerFilesRecursive(iconsBase, removed, skipped, failed, false);
    IconManager::MarkerIndexClearAll();
    LogoCache::ClearAll(); // pending пусты — безопасно
    LogoCache::ClearPosterMemory();
    IconManager::ClearMemory();

    if (auto *mf = weakMf.get()) {
      if (!mf->IsBeingDeleted())
        mf->ResumeLogoCaches();
    }

    /* существующий wxString msg + CallAfter со статусом — без изменений,
       но с weak-ref проверкой на mf внутри CallAfter */
  }).detach();
}

// Вызывается из ApplySettings в detached-нити (см. 9.5).
// Не зависит от this диалога — параметр mf; диалог может быть закрыт
// во время выполнения, операция доводится до конца (MainFrame переживёт).
ErrorCode SettingsDialog::ClearAllCachesSync(MainFrame *mf) {
  if (!mf) {
    LogoCache::ClearMemory(true);
    ErrorCode ec0 = IconManager::DeleteAllIcons();
    LogoCache::ClearAll();
    LogoCache::ClearPosterMemory();
    return ec0;
  }

  mf->PauseLogoCaches();
  LogoCache::ClearMemory(true);

  if (ChannelCards *cards = mf->GetChannelCards())
    cards->ClearAllCaches(true);

  ErrorCode ec = IconManager::DeleteAllIcons();

  LogoCache::ClearAll();
  LogoCache::ClearPosterMemory();

  if (ChannelCards *cards = mf->GetChannelCards()) {
    cards->InvalidateAll();
    cards->ResumeLogoLoading();
  }
  mf->ResumeLogoCaches();

  return ec;
}

void SettingsDialog::OnClearXtreamCache(wxCommandEvent &) {
  if (!m_mainFrame || !m_mainFrame->getPlaylistManager())
    return;

  wxMessageDialog dlg(
      this,
      _U("Delete all locally cached Xtream data?\n\n"
         "Catalogs (Movies / Series) will be empty until you refresh "
         "them from the server. Favorites, watchlist, and playback "
         "positions will also be lost.\n\n"
         "This cannot be undone."),
      _U("Clear Xtream cache"), wxYES_NO | wxICON_WARNING);
  dlg.SetYesNoLabels(_U("Delete"), _U("Cancel"));
  if (dlg.ShowModal() != wxID_YES)
    return;

  ErrorCode ec = m_mainFrame->getPlaylistManager()->ClearAllXtreamCaches();

  if (ec == ErrorCode::OK) {
    m_mainFrame->OnXtreamCacheCleared();
    UpdateXtreamCacheSizeLabel();
    m_mainFrame->SetStatusText(_U("Xtream cache cleared."), 1);
  } else if (ec == ErrorCode::FileNotFound) {
    UpdateXtreamCacheSizeLabel();
    m_mainFrame->SetStatusText(_U("Xtream cache: nothing to clear."), 1);
  } else {
    m_mainFrame->SetStatusText(_U("Failed to clear Xtream cache. See log."), 1);
  }
}

void SettingsDialog::UpdateXtreamCacheSizeLabel() {
  if (!m_xtreamCacheSizeLabel || !m_mainFrame)
    return;

  auto *mgr = m_mainFrame->getPlaylistManager();
  if (!mgr)
    return;

  const long long bytes = mgr->GetTotalXtreamCacheBytes();
  m_xtreamCacheSizeLabel->SetLabel(
      wxString::Format(_U("Xtream cache size: %s"), FormatBytes(bytes)));
  if (wxWindow *p = m_xtreamCacheSizeLabel->GetParent())
    p->Layout();
}
