#include "ConfigManager.h"
#include "LogControl.h"
#include "MainFrame.h"
#include "Utils.h"
#include "VP_SvgIcon.h"
#include "VideoPanel.h"

#include <wx/config.h>
#include <wx/dir.h>
#include <wx/event.h>
#include <wx/fileconf.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/notebook.h>
#include <wx/textdlg.h>

#include <wx/spinctrl.h>

#include <cassert>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr size_t kResumeMax = 10;

using ResumeList = std::vector<std::pair<wxString, double>>;

// Единый ключ записи — нормализованный абсолютный путь (стиль IsSafeSubpath).
// Без нормализации один и тот же файл из Open File (C:\V\a.mkv) и из Open
// Folder (C:\V/a.mkv) давал бы разные ключи, и resume не находился бы.
wxString ResumeKey(const wxString &path) {
  wxFileName fn(path);
  fn.Normalize(wxPATH_NORM_DOTS | wxPATH_NORM_TILDE | wxPATH_NORM_CASE |
               wxPATH_NORM_ABSOLUTE);
  wxString key = fn.GetFullPath();
#if defined(_WIN32) || defined(__APPLE__)
  key.MakeLower();
#endif
  return key;
}

// Схема в пути => удалённый ресурс. Параметр isUrl ненадёжен: temp-плейлист
// из m3u всегда передаёт isUrl=false, даже для http-строк.
bool IsRemotePath(const wxString &p) { return p.Find("://") != wxNOT_FOUND; }

ResumeList ReadResumeList(ConfigManager *cfg) {
  ResumeList list;
  int count = 0;
  try {
    count = std::stoi(cfg->getSetting("resume_count", "0"));
  } catch (...) {
  }
  if (count < 0)
    count = 0;
  if (count > static_cast<int>(kResumeMax))
    count = static_cast<int>(kResumeMax);

  for (int i = 0; i < count; ++i) {
    wxString p = wxString::FromUTF8(
        cfg->getSetting("resume_path_" + std::to_string(i), ""));
    if (p.IsEmpty())
      continue;
    double pos = 0.0;
    try {
      // Храним целые миллисекунды: to_string/stod зависят от LC_NUMERIC.
      pos = std::stoll(cfg->getSetting("resume_pos_" + std::to_string(i), "0")) /
            1000.0;
    } catch (...) {
    }
    list.push_back({p, pos});
  }
  return list;
}

void WriteResumeList(ConfigManager *cfg, const ResumeList &list) {
  cfg->setSetting("resume_count", std::to_string(list.size()));
  for (size_t i = 0; i < list.size(); ++i) {
    cfg->setSetting("resume_path_" + std::to_string(i),
                    std::string(list[i].first.ToUTF8().data()));
    cfg->setSetting(
        "resume_pos_" + std::to_string(i),
        std::to_string((long long)std::llround(list[i].second * 1000.0)));
  }
  // Зачистка stale-ключей за пределами списка.
  for (size_t i = list.size(); i < kResumeMax; ++i) {
    cfg->removeSetting("resume_path_" + std::to_string(i));
    cfg->removeSetting("resume_pos_" + std::to_string(i));
  }
  cfg->saveSettings();
}
} // namespace

void VideoPanel::OpenFile() {
  // i18n: описания переводятся, маски и '|' — константы кода.
  const wxString wildcard =
      _U("Video files") + " (*.mp4;*.mkv;*.avi;*.mov;*.flv;*.ts;*.m2ts;*.mts)"
                          "|*.mp4;*.mkv;*.avi;*.mov;*.flv;*.ts;*.m2ts;*.mts|"
      + _U("Playlists") + " (*.m3u;*.m3u8;*.pls;*.xspf)"
                          "|*.m3u;*.m3u8;*.pls;*.xspf|"
      + _U("Audio files") + " (*.mp3;*.flac;*.wav;*.aac;*.m4a;*.ogg)"
                            "|*.mp3;*.flac;*.wav;*.aac;*.m4a;*.ogg|"
      + _U("All files") + " (*.*)|*.*";

  // ======= 1. Получить ConfigManager =======
  Application *app = dynamic_cast<Application *>(wxTheApp);
  ConfigManager *cfg = app ? app->getConfigManager() : nullptr;

  // ======= 2. Загрузить сохранённый каталог =======
  wxString initialDir;
  if (cfg) {
    initialDir = wxString::FromUTF8(cfg->getSetting("last_open_dir", ""));
  }
  // Если каталог не сохранён или не существует — домашний каталог.
  if (initialDir.IsEmpty() || !wxDirExists(initialDir)) {
    initialDir = wxGetHomeDir();
  }

  wxFileDialog dlg(this, _U("Open file"), initialDir, "", wildcard,
                   wxFD_OPEN | wxFD_FILE_MUST_EXIST);

  if (dlg.ShowModal() != wxID_OK)
    return;

  wxString path = dlg.GetPath();
  wxFileName fn(path);

  // ======= 3. Сохранить каталог выбранного файла =======
  if (cfg) {
    cfg->setSetting("last_open_dir", fn.GetPath().ToUTF8().data());
    cfg->saveSettings();
  }

  bool isPlaylist = IsPlaylist(path);
  // === Плейлист-файл (m3u/m3u8; .pls/.xspf IsPlaylist не ловит —
  //     они идут ниже как обычные файлы, mpv разбирает их сам) ===
  if (isPlaylist) {
    wxArrayString list;
    wxArrayString names;
    if (LoadPlaylistFile(path, list, &names) && !list.IsEmpty()) {
      PlayLoadedPlaylist(list, names);
      return;
    }
    // Парсер не справился (пустой/битый/не-UTF8) — фолбек как раньше:
    // играем файл напрямую, mpv сам распознаёт плейлисты.
  }

  // === Обычный файл ===
  ClearTempPlaylist();

  AddToRecent(path);
  m_currentName = NormalizeFileNameForDisk(
    std::string(fn.GetFullName().ToUTF8()), 128, Display);

  m_isTempPlaylistPlaying = false;
  m_tempCurrentIndex = -1;

  m_tempState = TempPlayState::Loading;
  UpdateUiButtons();

  StartTempPlayAsync(path, -1, false, "open_file");
}

void VideoPanel::OpenCatalog() {
  Application *app = dynamic_cast<Application *>(wxTheApp);
  ConfigManager *cfg = app ? app->getConfigManager() : nullptr;
  
  wxString initialDir;
  if (cfg) {
    initialDir = wxString::FromUTF8(cfg->getSetting("last_catalog_dir", ""));
  }
  if (initialDir.IsEmpty() || !wxDirExists(initialDir)) {
    initialDir = wxGetHomeDir();
  }

  wxDirDialog dlg(this, _U("Select folder containing video files"),
                  initialDir, wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
  if (dlg.ShowModal() != wxID_OK)
    return;

  wxString folderPath = dlg.GetPath();
  
  if (cfg) {
    cfg->setSetting("last_catalog_dir", folderPath.ToUTF8().data());
    cfg->saveSettings();
  }

  wxArrayString paths;
  paths.Add(folderPath);
  HandleDroppedFiles(paths, 0);
}

void VideoPanel::OpenUrl() {
  ClearTempPlaylist();

  wxTextEntryDialog dlg(this, _U("Enter URL:"), _U("Open URL"));
  if (dlg.ShowModal() != wxID_OK)
    return;

  wxString url = dlg.GetValue().Trim();
  if (url.IsEmpty())
    return;
  // Если схема не указана — считаем https. Проверяем "://", а не ":" —
  // иначе поймаем "localhost:8080" и IPv6-адрес.
  if (url.Find("://") == wxNOT_FOUND)
    url = "https://" + url;

  AddToRecent(url);

  // Проверяем: URL может быть плейлистом
  bool isPlaylist = IsPlaylist(url);
  if (isPlaylist) {
    LoadAndPlayPlaylist(url);
    return;
  }

  m_tempState = TempPlayState::Loading;
  UpdateUiButtons();

  // Используем StartTempPlayAsync с isUrl = true
  StartTempPlayAsync(url, -1, true, "open_url");
}

void VideoPanel::PlayChannel(const Channel &ch, const std::string &userAgent,
                              double startPosition,
                              const std::string &mediaKey) {
  EnsurePlayerBackend();
  ClearTempPlaylist();

  // Сохраняем позицию предыдущего локального файла (если был) и очищаем
  // маркер, чтобы Stop()/Pause() не записали позицию канала в чужой файл.
  FlushResumePosition(true);
  m_resumeAppliedPos = 0.0;
  m_lastResumeSaveMs = 0;

  // Трейлер: Vod без streamId (тот же признак, что в MainFrame::PlayChannel).
  const bool isTrailer =
      ch.getMediaType() == MediaType::Vod && ch.getStreamId() <= 0;

  // Прогресс предыдущего воспроизведения больше не относится к новому
  // запуску — иначе Stop() в окне загрузки запишет чужую позицию под новым
  // mediaKey (pre-existing VOD→VOD / live→VOD баг).
  m_lastProgress = ProgressInfo{};

  // ---- Полный сброс флагов состояния перед новым запуском ----
  // Защита от "залипания" после предыдущей сессии: Stop во время загрузки,
  // упавший элемент temp-playlist, успешное воспроизведение до этого и т.п.
  m_stoppedByUser = false;
  m_wasPlayingBeforeStop = false;
  m_fileLoadedThisPlay = false;
  m_isTempPlaylistPlaying = false;
  m_pendingTempPlay = false;
  m_pendingTempIndex = -1;
  m_tempCurrentIndex = -1;

  if (!mediaKey.empty()) {
    SetCurrentMediaKey(mediaKey);
  } else if (ch.getMediaType() == MediaType::Vod && ch.getStreamId() > 0) {
    SetCurrentMediaKey("vod:" + std::to_string(ch.getStreamId()));
  } else if (ch.getMediaType() == MediaType::Episode && ch.getStreamId() > 0) {
    SetCurrentMediaKey("episode:" + std::to_string(ch.getStreamId()));
  } else {
    SetCurrentMediaKey("");
  }

  // P4: сброс retry-статуса новой сессии (Q1: и старой причины ошибки)
  m_retryAttempt = 0;
  m_retryMax = 0;
  m_errorMessage.clear();

  // Политика retry для live/VOD; канонические ключи playback_*.
  // isLive вычисляется строго после SetCurrentMediaKey-блока — не менять
  // порядок; этап 5 может заменить на явный признак канала.
  {
    const bool isLive = m_currentMediaKey.empty() && !isTrailer;
    ConfigManager *cfg = GetConfig();
    const int liveTo  = cfg ? cfg->getInt("playback_net_timeout_live_sec", 8)  : 8;
    const int vodTo   = cfg ? cfg->getInt("playback_net_timeout_vod_sec", 15) : 15;
    const int liveRet = cfg ? cfg->getInt("playback_retry_max_live", 3) : 3;
    const int vodRet  = cfg ? cfg->getInt("playback_retry_max_vod", 2) : 2;
    const int eofSlack = cfg ? cfg->getInt("playback_eof_slack_sec", 5) : 5;
    m_playerController->SetNetworkTimeout(isLive ? liveTo : vodTo);
    m_playerController->SetRetryPolicy(
        isLive ? RetryPolicy{liveRet, true, 500, 8000, 10,
                             liveTo * 1000 + 2000, eofSlack, liveTo + 12}
               : RetryPolicy{vodRet, false, 500, 8000, 10,
                             vodTo * 1000 + 5000, eofSlack, vodTo + 12});
  }
  // Трейлер — YouTube в нашем плеере, ему yt-dlp НУЖЕН. Прочее из
  // каналов/Xtream — прямой поток, yt-dlp только удваивает время до ошибки.
  m_playerController->SetYtdlEnabled(isTrailer);

  std::string url = ch.getUrl();
  m_currentName = NormalizeFileNameForDisk(ch.getName(), 128, Display);
  m_isLoading = true;
  m_loadAttempts = 0;
  m_tempState = TempPlayState::Loading;
  m_eofFreezeCount = 0;
  m_eofLastPos = -1.0;
  wxFrame *frame = dynamic_cast<wxFrame *>(wxGetTopLevelParent(this));
  if (frame && frame->GetStatusBar()) {
    frame->SetStatusText(wxString::FromUTF8(m_currentName), 1);
  }
  UpdateUiButtons();
  MpvGLCanvas *canvas = dynamic_cast<MpvGLCanvas *>(m_videoArea);
  if (canvas) {
    canvas->SetForceBlack(true);
    canvas->ShowSpinner(true);
    LOG_DEBUG("PlayChannel: ShowSpinner(true) called");
    m_forceBlackActive = true;
    m_forceBlackTimer.Start(100, wxTIMER_CONTINUOUS);
  }
  wxTheApp->CallAfter([this, url, userAgent, startPosition]() {
    if (!userAgent.empty()) {
      m_playerController->SetPropertyString("user-agent", userAgent);
    }
    bool ok = true;
    try {
      m_playerController->PlayUrl(url, startPosition);
    } catch (...) {
      ok = false;
    }
    if (!ok) {
      LOG_ERROR("PlayChannel: PlayUrl failed");
      m_tempState = TempPlayState::Error;
      UpdateUiButtons();
      MpvGLCanvas *canvas = dynamic_cast<MpvGLCanvas *>(m_videoArea);
      if (canvas) {
        canvas->SetForceBlack(false);
        canvas->ShowSpinner(false);
        m_forceBlackActive = false;
        m_forceBlackTimer.Stop();
      }
      return;
    }
    Play();
  });
}

// ============================================================================
// Playback logic
// ============================================================================
void VideoPanel::Play() {
  if (!m_playerController)
    return;

  // Сбрасываем вспомогательные поля, чтобы OnPlayerState корректно обработал
  // переход
  m_lastPlayedFile = wxEmptyString;

  m_playerController->Play();
}

void VideoPanel::Pause() {
  if (!m_playerController)
    return;

  // Сохраняем позицию при паузе. Маркер НЕ сбрасываем — воспроизведение
  // продолжается. Сюда же попадает авто-пауза при уходе с вкладки/сворачивании.
  if (!m_currentPlaybackPath.IsEmpty())
    SaveResumePosition(m_currentPlaybackPath, m_lastProgress.timePos);

  // Запрос к backend; UI обновится через OnPlayerState(Paused)
  m_playerController->Pause();
}

void VideoPanel::Stop() {
  m_stoppedByUser = true;

  // Позиция локального файла: у конца — очищаем, иначе сохраняем.
  FlushResumePosition(true);

  // Guard flush: только timePos > 0. После сброса m_lastProgress при смене
  // носителя здесь нули — такой flush не должен ничего писать. Live-каналы
  // имеют пустой mediaKey и сюда не попадают.
  if (!m_currentMediaKey.empty() && m_mediaPosCallback &&
      m_lastProgress.timePos > 0.0) {
    m_mediaPosCallback(m_currentMediaKey, m_lastProgress.timePos,
                       m_lastProgress.duration, true);
  }

  if (m_playerController)
    m_playerController->Stop();

  m_isLoading = false;
  m_loadAttempts = 0;   // Q2: не трогаем в этапе 1 (см. примечание)
  m_retryAttempt = 0;
  m_retryMax = 0;
  m_errorMessage.clear();  // Q1

  m_pendingTempPlay = false;
  m_pendingTempIndex = -1;
  m_isTempPlaylistPlaying = false;
  m_tempCurrentIndex = -1;
  m_fileLoadedThisPlay = false;
  // сбрасываем имя при остановке
  m_currentName.clear();

  // ---- ОЧИЩАЕМ СТАТУС 1 ----
  wxFrame *frame = dynamic_cast<wxFrame *>(wxGetTopLevelParent(this));
  if (frame && frame->GetStatusBar()) {
    frame->SetStatusText("", 1);
  }

  m_tempState = TempPlayState::Stopped;
  m_currentRequestId = 0;

  m_autoPausedByTabSwitch = false;
  
  UpdateUiButtons();

  m_eofTimer.Stop();

  MainFrame *mf = dynamic_cast<MainFrame *>(wxGetTopLevelParent(this));
  if (mf) {
    mf->InvalidateShowPanelToken();
  }

  MpvGLCanvas *canvas = dynamic_cast<MpvGLCanvas *>(m_videoArea);
  if (canvas) {
    canvas->SetForceBlack(true);
    canvas->ShowSpinner(false);
    m_forceBlackActive = true;
    m_forceBlackTimer.Start(100, wxTIMER_CONTINUOUS);
  }

  // ---- Сброс счётчиков EOF ----
  m_eofFreezeCount = 0;
  m_eofLastPos = -1.0;
}

  // ============================================================================
  // Mute / Unmute logic
  // ============================================================================
  void VideoPanel::ToggleMute() {
    if (m_btnMute->GetValue()) {
      m_playerController->SetMuted(true);
      wxBitmapBundle icon = LoadSvgIcon("mute", this);
      if (icon.IsOk())
        m_btnMute->SetBitmap(icon);
    } else {
      m_playerController->SetMuted(false);
      wxBitmapBundle icon = LoadSvgIcon("unmute", this);
      if (icon.IsOk())
        m_btnMute->SetBitmap(icon);
    }
  }

  // ============================================================================
  // Volume
  // ============================================================================

  void VideoPanel::SetVolume(int vol) {
    m_lastVolume = vol;
    if (m_playerController)
      m_playerController->SetVolume(vol);
  }

  // ============================================================================
  // Fullscreen logic
  // ============================================================================
  void VideoPanel::SetUIElementsToHide(wxPanel *headerPanel, wxGauge *gaugeTop) {
    m_headerPanel = headerPanel;
    m_gaugeTop = gaugeTop;
  }

  void VideoPanel::SetControlsVisible(bool show, bool startTimer) {
    // === Управление видимостью всех элементов UI ===
    auto togglePanel = [show](wxWindow *panel) {
      if (panel) {
        show ? panel->Show() : panel->Hide();
        if (show)
          panel->Raise();
      }
    };

    togglePanel(m_headerPanel);
    togglePanel(m_controlsPanel);
    togglePanel(m_progressPanel);

    // Gauge — условный виджет: его видимостью управляет EPG-логика
    // (OnEpgProgress). При скрытии UI в fullscreen прячем gauge, чтобы
    // он не «протекал» поверх видео. При показе UI — не трогаем:
    // gauge вернётся на следующем EPG-тике, если EPG активен.
    if (!show && m_gaugeTop && m_gaugeTop->IsShown()) {
      m_gaugeTop->Hide();
    }

    if (m_videoPanel && m_splitter) {
      wxColour bg = (m_isFullscreen && !show)
                        ? *wxBLACK
                        : wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE);
      m_videoPanel->SetBackgroundColour(bg);
      m_splitter->SetBackgroundColour(bg);
      m_videoPanel->Refresh();
      m_splitter->Refresh();
    }

    // === Обновление Layout всей иерархии ===
    wxWindow *parent = GetParent();
    while (parent) {
      parent->Layout();
      parent->Refresh();
      parent = parent->GetParent();
    }
    this->Update();

    m_controlsVisible = show;

    // === Управление таймером автоскрытия ===
    if (m_isFullscreen && show && startTimer) {
      m_hideCursorTimer.Start(m_autoHideDelayMs, wxTIMER_ONE_SHOT);
    } else {
      m_hideCursorTimer.Stop();
    }
  }

  void VideoPanel::ToggleFullscreen() {
    m_isFullscreen = !m_isFullscreen;

    MainFrame *mf = dynamic_cast<MainFrame *>(wxGetTopLevelParent(this));
    if (mf) {
      mf->ApplyFullscreen(m_isFullscreen);
    }

    if (m_isFullscreen) {
      // Вход в полноэкранный режим: скрыть UI, скрыть курсор, сменить иконку
      SetControlsVisible(false, false);
      m_videoArea->SetCursor(wxCURSOR_BLANK);
      m_cursorVisible = false;
      wxBitmapBundle icon = LoadSvgIcon("compress", this);
      if (icon.IsOk())
        m_btnFullscreen->SetBitmap(icon);
      else
        m_btnFullscreen->SetLabel(_U("Exit"));
      if (m_videoArea)
        m_videoArea->SetFocus();
      // Таймер не запускается – он запустится при движении мыши
    } else {
      // Выход из полноэкранного режима: показать UI, показать курсор, сменить
      // иконку
      SetControlsVisible(true, false);
      m_videoArea->SetCursor(wxCURSOR_DEFAULT);
      m_cursorVisible = true;
      wxBitmapBundle icon = LoadSvgIcon("expand", this);
      if (icon.IsOk())
        m_btnFullscreen->SetBitmap(icon);
      else
        m_btnFullscreen->SetLabel(_U("Full"));
      Layout();
      // Таймер останавливается (startTimer=false)
    }

    // Обновление фокуса
    if (m_focusManager)
      m_focusManager->EnsureFocus();
  }

  // ============================================================================
  // Helpers
  // ============================================================================

  bool VideoPanel::IsVideoFile(const wxString &path) {
    // Для URL отрезаем query/fragment: ext должен быть до них.
    // Локальные пути не трогаем — '?'/'#' в имени файла легальны на Linux.
    wxString p = path;
    if (p.Find("://") != wxNOT_FOUND) {
      int q = p.find('?');
      if (q != wxNOT_FOUND) p = p.Left(q);
      q = p.find('#');
      if (q != wxNOT_FOUND) p = p.Left(q);
    }
    wxString ext = p.AfterLast('.').Lower();

    static const wxArrayString videoExt = {"mp4", "mkv",  "avi", "mov",
                                           "ts",  "mpeg", "mpg", "webm", "flv", "m2ts", "mts"};

    return videoExt.Index(ext) != wxNOT_FOUND;
  }

  bool VideoPanel::IsPlaylist(const wxString &path) {
    // См. комментарий в IsVideoFile.
    wxString p = path;
    if (p.Find("://") != wxNOT_FOUND) {
      int q = p.find('?');
      if (q != wxNOT_FOUND) p = p.Left(q);
      q = p.find('#');
      if (q != wxNOT_FOUND) p = p.Left(q);
    }
    wxString ext = p.AfterLast('.').Lower();
    return ext == "m3u" || ext == "m3u8";
  }

  bool VideoPanel::IsDvdFolder(const wxString &path) {
    return wxDirExists(path + "/VIDEO_TS");
  }

  void VideoPanel::SetRecentFiles(const std::vector<wxString> &files) {
    m_recentFiles = files;
  }

  std::vector<wxString> VideoPanel::GetRecentFiles() const {
    return m_recentFiles;
  }

  void VideoPanel::AddToRecent(const wxString &path) {
    // LOG_DEBUG("VideoPanel: AddToRecent(%s)", path);

    // Удаляем дубликат
    auto it = std::find(m_recentFiles.begin(), m_recentFiles.end(), path);
    if (it != m_recentFiles.end()) {
      m_recentFiles.erase(it);
    }

    // Добавляем в начало
    m_recentFiles.insert(m_recentFiles.begin(), path);

    // Ограничиваем размер MRU
    const size_t MAX_RECENT = 10;
    if (m_recentFiles.size() > MAX_RECENT) {
      m_recentFiles.resize(MAX_RECENT);
    }
  }

  void VideoPanel::OpenRecent(size_t index) {
    if (index >= m_recentFiles.size())
      return;

    wxString item = m_recentFiles[index];

    bool isUrl = item.StartsWith("http://") || item.StartsWith("https://") ||
                 item.StartsWith("rtsp://");

    bool isPlaylist = IsPlaylist(item);

    // --- Плейлист ---
    if (isPlaylist) {
      LoadAndPlayPlaylist(item);
      return;
    }

    // --- URL ---
    if (isUrl) {
      bool isPlaylistUrl = IsPlaylist(item);
      if (isPlaylistUrl) {
        LoadAndPlayPlaylist(item);
        return;
      }

      // обычный URL
      ClearTempPlaylist();

      m_tempState = TempPlayState::Loading;
      UpdateUiButtons();

      // isUrl = true для URL
      StartTempPlayAsync(item, -1, true, "open_recent_url");

      return;
    }

    // --- Обычный файл ---
    ClearTempPlaylist();

    m_tempState = TempPlayState::Loading;
    UpdateUiButtons();

    StartTempPlayAsync(item, -1, false, "open_recent_file");
  }

  void VideoPanel::PlaySingleAsTempList(const wxString &path, bool isUrl,
                                        const char *source) {
  // Гасит сессию и прячет панель; Save внутри уберёт старый плейлист
  // из конфига до того, как хелпер запишет новый.
  ClearTempPlaylist();

  wxArrayString files;
  files.Add(path);
  AddToTempPlaylist(files);
  SaveTempPlaylistToConfig();

  m_pendingTempPlay = true;
  m_pendingTempIndex = 0;
  m_tempState = TempPlayState::Loading;
  UpdateUiButtons();

  StartTempPlayAsync(path, 0, isUrl, source);
}

  void VideoPanel::LoadAndPlayPlaylist(const wxString &path) {
    wxArrayString list;
    wxArrayString names;
    if (!LoadPlaylistFile(path, list, &names) || list.IsEmpty())
      return;
    PlayLoadedPlaylist(list, names);
  }

  void VideoPanel::PlayLoadedPlaylist(const wxArrayString &list,
                                      const wxArrayString &names) {
    if (list.IsEmpty())
      return; // страховка: контракт «непустой list» не документирован

    ClearTempPlaylist();
    AddToTempPlaylist(list, names);
    if (list.size() > 1)
      ShowTempPlaylist();

    // выделяем первый
    m_tempPlaylistList->SetItemState(0, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
    m_tempPlaylistList->EnsureVisible(0);

    // Помечаем pending запуск из temp playlist и сохраняем индекс 0
    m_pendingTempPlay = true;
    m_pendingTempIndex = 0;
    m_tempState = TempPlayState::Loading;
    UpdateUiButtons();

    StartTempPlayAsync(list[0], 0, false, "load_playlist");
  }

  void
  VideoPanel::StartTempPlayAsync(const wxString &path, int sel, bool isUrl,
                                  const char *source,
                                  bool /*clearPlayNextInProgressOnFinish*/) {
    EnsurePlayerBackend();
    SetCurrentMediaKey("");

    // Сохраняем позицию предыдущего локального файла — безусловно, в том
    // числе когда путь совпадает с новым: иначе повторный выбор играющего
    // файла откатил бы его к устаревшей записи в конфиге.
    FlushResumePosition(true);

    // Для удалённых ресурсов позицию не сохраняем и не восстанавливаем.
    // isUrl ненадёжен: temp-плейлист из m3u всегда передаёт false.
    const bool remote = isUrl || IsRemotePath(path);
    if (remote)
      m_currentPlaybackPath.clear();
    else
      m_currentPlaybackPath = ResumeKey(path);

    // Политика retry для VOD; канонические ключи playback_*.
    // maxRetries читается из конфига — тот же ключ, что и в PlayChannel.
    // Причина предыдущей ошибки сбрасывается при старте новой сессии.
    m_retryAttempt = 0;
    m_retryMax = 0;
    m_errorMessage.clear();
    {
      ConfigManager *cfg = GetConfig();
      const int vodTo = cfg ? cfg->getInt("playback_net_timeout_vod_sec", 15) : 15;
      const int vodRet = cfg ? cfg->getInt("playback_retry_max_vod", 2) : 2;
      const int eofSlack = cfg ? cfg->getInt("playback_eof_slack_sec", 5) : 5;
      m_playerController->SetNetworkTimeout(remote ? vodTo : 0);
      m_playerController->SetRetryPolicy(
          remote ? RetryPolicy{vodRet, false, 500, 8000, 10,
                               vodTo * 1000 + 5000, eofSlack, vodTo + 12}
                 : BuildLocalRetryPolicy());
    }
    // Temp-play: произвольный URL (Open URL/recent/плейлист) — yt-dlp нужен.
    // Каналы ставят false в PlayChannel. Трейлеры — true через PlayChannel
    // (isTrailer). IPTV-URL из recent через temp-play даст задержку ytdl —
    // осознанный компромисс минимальной версии.
    m_playerController->SetYtdlEnabled(true);

    // Прогресс предыдущего воспроизведения больше не относится к новому
    // запуску: иначе Stop/Pause во время загрузки запишут чужую позицию.
    m_lastProgress = ProgressInfo{};
    m_lastResumeSaveMs = 0;

    // Маркер restore. Пишем ПОСЛЕ FlushResumePosition выше: иначе near-end
    // предыдущего файла затёр бы только что записанное значение.
    if (ConfigManager *cfg = GetConfig()) {
      if (remote) {
        cfg->setSetting("last_playback_source", "");
        cfg->setSetting("last_playing_video_path", "");
      } else {
        cfg->setSetting("last_playback_source", "video");
        cfg->setSetting("last_playing_video_path",
                        std::string(ResumeKey(path).ToUTF8().data()));
      }
      cfg->setSetting("last_playing_channel_name", "");
      cfg->setSetting("last_playing_channel_playlist", "");
      cfg->saveSettings();
    }

    // ---- Сброс флагов перед новым запуском (защита от залипания) ----
    m_stoppedByUser = false;
    m_wasPlayingBeforeStop = false;
    m_fileLoadedThisPlay = false;

    // помечаем, что началась загрузка — чтобы UI и логика были синхронизированы
    m_isLoading = true;
    m_loadAttempts = 0;
    m_tempState = TempPlayState::Loading;
    // ---- Сброс счётчиков EOF при старте загрузки ----
    m_eofFreezeCount = 0;
    m_eofLastPos = -1.0;
    // === Формируем запрос временного воспроизведения ===
    TempPlayRequest req;
    req.id = ++m_currentRequestId;
    req.index = sel;
    req.path = path;
    req.isUrl = isUrl;
    m_currentTempRequest = req;
    if (sel >= 0 && sel < (int)m_tempPlaylist.size()) {
      wxString nm = m_tempPlaylist[sel].name;
      if (nm.IsEmpty())
        nm = wxFileName(m_tempPlaylist[sel].path).GetFullName();
      m_currentName = NormalizeFileNameForDisk(
          std::string(nm.ToUTF8()), 128, Display);
    } else if (!isUrl) {
      wxFileName fn(path);
      m_currentName = NormalizeFileNameForDisk(
          std::string(fn.GetFullName().ToUTF8()), 128, Display);
    }
    // === Обновляем состояние state-машины ===
    m_tempState = TempPlayState::Requesting;
    m_pendingTempPlay = true;
    m_pendingTempIndex = sel;
    m_isTempPlaylistPlaying = false;
    m_tempCurrentIndex = -1;
    m_playbackSource = this; // VideoPanel как источник для файлов/URL/recent/dropped
    // Синхронно обновляем статусы при начале загрузки — чтобы не висело
    // старое название из предыдущего воспроизведения
    {
        wxFrame *frame = dynamic_cast<wxFrame *>(wxGetTopLevelParent(this));
        if (frame && frame->GetStatusBar()) {
            frame->SetStatusText(_U("Loading..."), 0);
            if (!m_currentName.empty()) {
                frame->SetStatusText(wxString::FromUTF8(m_currentName), 1);
            }
        }
    }
    MpvGLCanvas *canvas = dynamic_cast<MpvGLCanvas *>(m_videoArea);
    if (canvas) {
      canvas->SetForceBlack(true);
      canvas->ShowSpinner(true);
      LOG_DEBUG("StartTempPlayAsync: ShowSpinner(true) called");
      m_forceBlackActive = true;
      m_forceBlackTimer.Start(100, wxTIMER_CONTINUOUS);
    }
    // === Запуск воспроизведения ===
    // Восстанавливаем позицию только для локальных файлов.
    double resumePos = 0.0;
    if (!remote)
      resumePos = GetResumePosition(path);
    m_resumeAppliedPos = resumePos;
    if (resumePos > 0.0) {
      LOG_DEBUG("StartTempPlayAsync: resume %s from %.2f sec",
                std::string(path.ToUTF8()).c_str(), resumePos);
    }
    bool ok = false;
    if (isUrl)
      ok = m_playerController->PlayUrl(std::string(path.ToUTF8()));
    else
      ok = m_playerController->PlayFile(std::string(path.ToUTF8()), resumePos);
    if (!ok) {
      if (canvas) {
        canvas->SetForceBlack(false);
        canvas->ShowSpinner(false);
        m_forceBlackActive = false;
        m_forceBlackTimer.Stop();
      }
      LOG_ERROR("StartTempPlayAsync: Play failed (source=%s path=%s)", source,
                std::string(path.ToUTF8()).c_str());
      m_pendingTempPlay = false;
      m_pendingTempIndex = -1;
      m_tempState = TempPlayState::Error;
      UpdateUiButtons();
      return;
    }
    // === Обновляем выделение в списке ===
    if (sel >= 0 && m_tempPlaylistList) {
      m_tempPlaylistList->SetItemState(sel, wxLIST_STATE_SELECTED,
                                        wxLIST_STATE_SELECTED);
      this->CallAfter([this, sel]() {
        if (m_tempPlaylistList) {
          m_tempPlaylistList->SetFocus();
          m_tempPlaylistList->EnsureVisible(sel);
        }
      });
    }
    // === UI: Loading ===
    UpdateUiButtons();
  }

#include <map>

  void VideoPanel::CollectVideoFiles(const wxArrayString &paths,
                                     wxArrayString &outFiles, int depth) {
    if (depth > 10) {
      LOG_WARN("CollectVideoFiles: max depth exceeded");
      return;
    }

    // Карта: каталог -> список файлов в этом каталоге
    std::map<wxString, wxArrayString> dirMap;

    // Рекурсивный обход всех путей
    for (const auto &path : paths) {
      if (wxDirExists(path)) {
        wxDir dir(path);
        wxString filename;
        bool cont = dir.GetFirst(&filename);
        while (cont) {
          wxString full = path + "/" + filename;
          if (wxDirExists(full)) {
            // Рекурсивно обходим подкаталог
            wxArrayString subFiles;
            wxArrayString subPath;
            subPath.Add(full);
            CollectVideoFiles(subPath, subFiles, depth + 1);
            // Добавляем собранные файлы из подкаталога в карту по их каталогу
            for (const auto &f : subFiles) {
              wxFileName fn(f);
              wxString dirKey = fn.GetPath();
              dirMap[dirKey].Add(f);
            }
          } else if (IsVideoFile(full)) {
            dirMap[path].Add(full);
          }
          cont = dir.GetNext(&filename);
        }
      } else if (IsVideoFile(path)) {
        // Одиночный файл – помещаем в его каталог
        wxFileName fn(path);
        wxString dirKey = fn.GetPath();
        dirMap[dirKey].Add(path);
      }
    }

    // Сортируем каталоги по имени с учётом чисел
    std::vector<wxString> sortedDirs;
    for (const auto &entry : dirMap) {
      sortedDirs.push_back(entry.first);
    }
    std::sort(sortedDirs.begin(), sortedDirs.end(), CompareNamesWithNumbers);

    // Проходим по отсортированным каталогам
    for (const auto &dir : sortedDirs) {
      wxArrayString filesInDir = dirMap[dir];
      // Сортируем файлы внутри каталога по имени с учётом чисел
      std::sort(filesInDir.begin(), filesInDir.end(),
                [](const wxString &a, const wxString &b) {
                  wxFileName fa(a), fb(b);
                  return CompareNamesWithNumbers(fa.GetFullName(),
                                                 fb.GetFullName());
                });
      // Добавляем в итоговый массив
      for (const auto &f : filesInDir) {
        if (outFiles.size() >= 1000) {
          showInfo(this, _U("File limit exceeded (max 1000)"));
          return;
        }
        outFiles.Add(f);
      }
    }
  }

  void VideoPanel::HandleDroppedFiles(const wxArrayString &files,
                                      int recursionDepth) {
    wxArrayString videoFiles;
    CollectVideoFiles(files, videoFiles, recursionDepth);

    if (videoFiles.IsEmpty())
      return;

    // --- Обработка собранных файлов (без изменений) ---
    if (videoFiles.size() == 1) {
      wxString first = videoFiles[0];
      ClearTempPlaylist();
      wxFileName fn(first);
      m_currentName = NormalizeFileNameForDisk(
          std::string(fn.GetFullName().ToUTF8()), 128, Display);
      if (m_tempPlaylistPanel)
        m_tempPlaylistPanel->Hide();
      m_pendingTempPlay = true;
      m_pendingTempIndex = -1;
      m_tempState = TempPlayState::Loading;
      UpdateUiButtons();
      StartTempPlayAsync(first, -1, false, "dropped");
    } else {
      AddToTempPlaylist(videoFiles);
      ShowTempPlaylist();
      if (!m_tempPlaylist.empty()) {
        m_tempPlaylistList->SetItemState(0, wxLIST_STATE_SELECTED,
                                         wxLIST_STATE_SELECTED);
        wxString first = m_tempPlaylist[0].path;
        m_pendingTempPlay = true;
        m_pendingTempIndex = 0;
        m_tempState = TempPlayState::Loading;
        UpdateUiButtons();
        StartTempPlayAsync(first, 0, false, "dropped");
      }
    }
  }

// ============================================================================
// Resume position (LRU, максимум 10 записей в конфиге)
// ============================================================================
void VideoPanel::SaveResumePosition(const wxString &path, double pos) {
  // isfinite отсекает NaN/±inf; pos < 5 отсекает и отрицательные.
  if (path.IsEmpty() || !std::isfinite(pos) || pos < kResumeMinPosSec)
    return;

  ConfigManager *cfg = GetConfig();
  if (!cfg)
    return;

  const wxString key = ResumeKey(path);
  ResumeList list = ReadResumeList(cfg);

  auto it = std::find_if(list.begin(), list.end(),
                          [&](const auto &item) { return item.first == key; });
  if (it != list.end())
    list.erase(it); // уже есть — поднимаем в начало
  if (list.size() >= kResumeMax)
    list.pop_back(); // лимит: выталкиваем самый старый
  list.insert(list.begin(), {key, pos});

  WriteResumeList(cfg, list);
}

double VideoPanel::GetResumePosition(const wxString &path) {
  if (path.IsEmpty())
    return 0.0;

  ConfigManager *cfg = GetConfig();
  if (!cfg)
    return 0.0;

  const wxString key = ResumeKey(path);
  for (const auto &item : ReadResumeList(cfg)) {
    if (item.first != key)
      continue;
    return (std::isfinite(item.second) && item.second > 0.0) ? item.second : 0.0;
  }
  return 0.0;
}

void VideoPanel::ClearResumePosition(const wxString &path) {
  if (path.IsEmpty())
    return;

  ConfigManager *cfg = GetConfig();
  if (!cfg)
    return;

  const wxString key = ResumeKey(path);
  ResumeList list = ReadResumeList(cfg);
  const size_t before = list.size();
  list.erase(std::remove_if(list.begin(), list.end(),
                            [&](const auto &item) { return item.first == key; }),
             list.end());
  if (list.size() == before)
    return; // записи не было — не пишем конфиг и не трогаем диск

  WriteResumeList(cfg, list);
}

void VideoPanel::FlushResumePosition(bool clearIfNearEnd) {
  if (m_currentPlaybackPath.IsEmpty())
    return;

  const double pos = m_lastProgress.timePos;
  const double dur = m_lastProgress.duration;
  if (clearIfNearEnd && dur > 0.0 && pos >= dur - kResumeEndMarginSec) {
    ClearResumePosition(m_currentPlaybackPath);
    // Досмотрено → restore не предлагаем.
    if (ConfigManager *cfg = GetConfig()) {
      cfg->setSetting("last_playback_source", "");
      cfg->saveSettings();
    }
  } else {
    SaveResumePosition(m_currentPlaybackPath, pos);
  }

  m_currentPlaybackPath.clear();
}

void VideoPanel::RestoreLocalFile(const wxString &path) {
  if (path.IsEmpty())
    return;
  int idx = -1;
  const wxString key = ResumeKey(path);
  for (size_t i = 0; i < m_tempPlaylist.size(); ++i) {
    if (ResumeKey(m_tempPlaylist[i].path) == key) {
      idx = static_cast<int>(i);
      break;
    }
  }
  StartTempPlayAsync(path, idx, false, "restore");
}

RetryPolicy VideoPanel::BuildLocalRetryPolicy() const {
  ConfigManager *cfg = GetConfig();
  const int ret = cfg ? cfg->getInt("playback_retry_max_local", 1) : 1;
  int stall = cfg ? cfg->getInt("playback_stall_timeout_local_sec", -1) : -1;
  if (stall < 0)
    stall = 30;
  RetryPolicy p;
  p.maxRetries = std::max(0, ret);
  p.restartOnEof = false;
  p.baseDelayMs = 500;
  p.maxDelayMs = 8000;
  p.stabilityResetSec = 10;
  p.watchdogMs = std::max(20000, stall * 1000 + 5000);
  p.eofSlackSec = 0;
  p.stallTimeoutSec = std::max(0, stall);
  return p;
}
