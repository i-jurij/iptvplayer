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
  wxRadioBox *m_xtreamCatalogModeRadio = nullptr;
  wxRadioBox *m_restoreLastPlaybackRadio = nullptr;
  wxButton *m_clearXtreamCacheBtn = nullptr;
  wxStaticText *m_xtreamCacheSizeLabel = nullptr;

  wxSpinCtrl *m_netTimeoutLiveSpin = nullptr;
  wxSpinCtrl *m_netTimeoutVodSpin = nullptr;
  wxSpinCtrl *m_retryLiveSpin = nullptr;
  wxSpinCtrl *m_retryVodSpin = nullptr;
  wxSpinCtrl *m_eofSlackSpin = nullptr;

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
