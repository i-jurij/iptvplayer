#pragma once

#include "ErrorCode.h"

#include <wx/listctrl.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/wx.h>

class MainFrame;
class ConfigManager;
class EpgSourceManagerPanel;

class SettingsDialog : public wxDialog {
public:
  SettingsDialog(MainFrame *parent, ConfigManager *cfg);

private:
  wxStaticText *MakeNote(wxWindow *parent, const wxString &text);
  std::vector<wxStaticText *> m_notes;

  // Контролы
  wxCheckBox *m_showLogosCheck = nullptr;
  wxCheckBox *m_deleteLogoCacheOnDisableCheck = nullptr;
  wxButton *m_deleteDiskCacheBtn = nullptr;
  wxButton *m_deleteRamCacheBtn = nullptr;
  wxButton *m_reloadMissingLogosBtn = nullptr;
  wxSpinCtrl *m_resumeCompleteSpin = nullptr;
  wxSpinCtrl *m_resumeRewindSpin = nullptr;
  wxCheckBox *m_xtreamCatalogAutoupdateCheck = nullptr;
  wxSpinCtrl *m_xtreamCatalogIntervalSpin = nullptr;
  wxRadioButton *m_catalogModeParallelRadio = nullptr;
  wxRadioButton *m_catalogModeSequentialRadio = nullptr;
  wxRadioButton *m_restoreAutoPlayRadio = nullptr;
  wxRadioButton *m_restoreAutoPauseRadio = nullptr;
  wxRadioButton *m_restoreAskRadio = nullptr;
  wxRadioButton *m_restoreOffRadio = nullptr;
  wxButton *m_clearXtreamCacheBtn = nullptr;
  wxStaticText *m_xtreamCacheSizeLabel = nullptr;

  wxSpinCtrl *m_netTimeoutLiveSpin = nullptr;
  wxSpinCtrl *m_netTimeoutVodSpin = nullptr;
  wxSpinCtrl *m_retryLiveSpin = nullptr;
  wxSpinCtrl *m_retryVodSpin = nullptr;
  wxSpinCtrl *m_eofSlackSpin = nullptr;
  wxSpinCtrl *m_localRetrySpin = nullptr; // playback_retry_max_local
  wxSpinCtrl *m_localStallSpin = nullptr; // playback_stall_timeout_local_sec

  // Ссылки
  ConfigManager *m_config = nullptr;
  MainFrame *m_mainFrame = nullptr;

  // Методы
  void ApplySettings(bool saveConfig);
  void RestoreDefaults();

  // Обработчики
  void OnApply(wxCommandEvent &event);
  void OnOk(wxCommandEvent &event);
  void OnCancel(wxCommandEvent &event);
  void OnRestoreDefaults(wxCommandEvent &event);

  void OnDeleteDiskCacheNow(wxCommandEvent &WXUNUSED(event));
  void OnDeleteRamCacheNow(wxCommandEvent &WXUNUSED(event));
  void OnReloadMissingLogos(wxCommandEvent &event);
  void OnClearXtreamCache(wxCommandEvent &event);
  void UpdateXtreamCacheSizeLabel();

  static ErrorCode ClearAllCachesSync(MainFrame *mf);
};
