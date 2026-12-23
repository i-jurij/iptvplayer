# restore last playback — итоговая инструкция

Все FIND сверены с последними присланными версиями. Отступы: 2 пробела (LLVM), **кроме тела `StartTempPlayAsync` — 4**.

**Решения зафиксированы:** режим по умолчанию `ask`; трейлер — source = `getSeriesPage()` + маркер не пишем; `m_currentVodStreamId` в точке фиксации; кросс-табный источник — **исправляем сразу** (шаг 4a); «Забыть» = только `last_playback_source`.

---

## Шаг 1. `VideoPanel.h` — public API + private флаг

**1a. НАЙТИ:**
```cpp
  bool IsRecording() const { return m_isRecording; }
```
**ЗАМЕНИТЬ:**
```cpp
  bool IsRecording() const { return m_isRecording; }

  // --- Restore last playback ---
  bool IsIdle() const { return m_tempState == TempPlayState::Idle; }
  bool IsBackendReady() const {
    return m_playerController && m_playerController->GetBackend() != nullptr;
  }
  // Пауза на первом FileLoaded (режим auto_pause). Pause() здесь не годится:
  // PlayerController::Pause() имеет debounce 200 мс, а PlayChannel только что
  // вызвал Play() — пауза была бы отброшена.
  void RequestPauseOnStart() { m_pauseOnNextPlaying = true; }
  // Играть сохранённый локальный путь. Если он есть в temp-плейлисте —
  // запускаем с его индексом, иначе автопереход пойдёт с начала списка.
  void RestoreLocalFile(const wxString &path);
```

**1b. НАЙТИ:**
```cpp
  bool m_stoppedByUser = false;
```
**ЗАМЕНИТЬ:**
```cpp
  bool m_stoppedByUser = false;
  bool m_pauseOnNextPlaying = false;
```

---

## Шаг 2. `VP_events.cpp`

**2.0 add** #include "ConfigManager.h"

**2a. НАЙТИ:**
```cpp
  case PlayerState::FileLoaded: {
    m_lastFileLoadedTime = std::chrono::steady_clock::now();
    m_fileLoadedThisPlay = true;   // файл реально открыт
    m_wasPlayingBeforeStop = false;
    m_tempState = TempPlayState::FileLoaded;
    break;
  }
```
**ЗАМЕНИТЬ:**
```cpp
  case PlayerState::FileLoaded: {
    m_lastFileLoadedTime = std::chrono::steady_clock::now();
    m_fileLoadedThisPlay = true;   // файл реально открыт
    m_wasPlayingBeforeStop = false;
    m_tempState = TempPlayState::FileLoaded;
    // auto_pause: backend в FILE_LOADED сам ставит pause=no, наш запрос
    // идёт после. SetPropertyString минует debounce PlayerController.
    if (m_pauseOnNextPlaying) {
      m_pauseOnNextPlaying = false;
      if (m_playerController)
        m_playerController->SetPropertyString("pause", "yes");
    }
    break;
  }
```

**2b. НАЙТИ:**
```cpp
    const bool newPlaybackStarted = m_pendingTempPlay || m_isTempPlaylistPlaying;
    const bool liveStreamFailedAtStartup = !m_wasPlayingBeforeStop;
    if (!newPlaybackStarted && liveStreamFailedAtStartup && !m_stoppedByUser) {
      doReturnToSourceTab();
    }
    break;
```
**ЗАМЕНИТЬ:**
```cpp
    const bool newPlaybackStarted = m_pendingTempPlay || m_isTempPlaylistPlaying;
    const bool liveStreamFailedAtStartup = !m_wasPlayingBeforeStop;
    if (!newPlaybackStarted && liveStreamFailedAtStartup && !m_stoppedByUser) {
      doReturnToSourceTab();
    }
    // Ошибка → последнее воспроизведение не восстанавливаем.
    if (ConfigManager *cfg = GetConfig()) {
      cfg->setSetting("last_playback_source", "");
      cfg->saveSettings();
    }
    break;
```

**2c. НАЙТИ:**
```cpp
    // 4. Стандартная логика (EOF / автопереход).
    // Досмотрено (< 5 с до конца) — очищаем, иначе сохраняем.
    FlushResumePosition(true);
    m_tempState = TempPlayState::Stopped;
```
**ЗАМЕНИТЬ:**
```cpp
    // 4. Стандартная логика (EOF / автопереход).
    // Досмотрено (< 5 с до конца) — очищаем, иначе сохраняем.
    FlushResumePosition(true);
    // EOF → последнее воспроизведение не восстанавливаем.
    if (ConfigManager *cfg = GetConfig()) {
      cfg->setSetting("last_playback_source", "");
      cfg->saveSettings();
    }
    m_tempState = TempPlayState::Stopped;
```

> `ConfigManager` — полный тип через `VideoPanel.h → Application.h`? Нет: `Application.h` объявляет `class ConfigManager;`.forward. **Добавить в начало `VP_events.cpp`:** после `#include "LogControl.h"` строку `#include "ConfigManager.h"`.

---

## Шаг 3. `VP_actions.cpp`

**3a. НАЙТИ:**
```cpp
void VideoPanel::FlushResumePosition(bool clearIfNearEnd) {
  if (m_currentPlaybackPath.IsEmpty())
    return;

  const double pos = m_lastProgress.timePos;
  const double dur = m_lastProgress.duration;
  if (clearIfNearEnd && dur > 0.0 && pos >= dur - kResumeEndMarginSec)
    ClearResumePosition(m_currentPlaybackPath);
  else
    SaveResumePosition(m_currentPlaybackPath, pos);

  m_currentPlaybackPath.clear();
}
```
**ЗАМЕНИТЬ:**
```cpp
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
```

**3b. НАЙТИ (4 пробела):**
```cpp
    m_lastProgress = ProgressInfo{};
    m_lastResumeSaveMs = 0;
```
**ЗАМЕНИТЬ:**
```cpp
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
```

**3c. Добавить в конец файла** (после `FlushResumePosition`):
```cpp
void VideoPanel::RestoreLocalFile(const wxString &path) {
  if (path.IsEmpty())
    return;
  int idx = -1;
  const wxString key = ResumeKey(path);
  for (size_t i = 0; i < m_tempPlaylist.size(); ++i) {
    if (ResumeKey(m_tempPlaylist[i]) == key) {
      idx = static_cast<int>(i);
      break;
    }
  }
  StartTempPlayAsync(path, idx, false, "restore");
}
```

---

## Шаг 4. `MainFrame.cpp` — `PlayChannel`

**4a. БАГ кросс-табного источника. НАЙТИ:**
```cpp
  // Запускаем воспроизведение
  if (ch.getMediaType() != MediaType::Episode && m_seriesPanel &&
      m_seriesPanel) {
    m_seriesPanel->ClearPlayingState();
  }
```
**ЗАМЕНИТЬ:**
```cpp
  // Live: m_playbackSource выставляется при ВЫДЕЛЕНИИ канала и «липнет».
  // Пример бага: выделили канал в Channels → выделили другой в Favorites →
  // вернулись в Channels → Play во встроенной панели программ. Источник
  // остался m_favoritesPanel, а канал — из Channels. Сверяем с фактически
  // выделенными каналами и исправляем источник в одной точке для всех
  // вызывающих (Channels/Favorites list+cards, EPG-панели).
  if (ch.getMediaType() == MediaType::Live && m_videoPanel) {
    auto sameChannel = [&ch](const Channel &o) {
      return o.getName() == ch.getName() && o.getUrl() == ch.getUrl() &&
             o.getPlaylistName() == ch.getPlaylistName();
    };
    if (m_hasLastSelectedChannel && sameChannel(m_lastSelectedChannel))
      m_videoPanel->m_playbackSource = m_channelsPage;
    else if (m_hasLastSelectedFavorite && sameChannel(m_lastSelectedFavorite))
      m_videoPanel->m_playbackSource = m_favoritesPanel;
  }

  // Запускаем воспроизведение
  if (ch.getMediaType() != MediaType::Episode && m_seriesPanel &&
      m_seriesPanel) {
    m_seriesPanel->ClearPlayingState();
  }
```

**4b. НАЙТИ:**
```cpp
  m_videoPanel->PlayChannel(ch, ua, startPosition, mediaKey);
```
**ЗАМЕНИТЬ:**
```cpp
  m_videoPanel->PlayChannel(ch, ua, startPosition, mediaKey);

  // Маркер restore — ПОСЛЕ PlayChannel: внутри FlushResumePosition может
  // очистить last_playback_source для досмотренного локального файла.
  // Трейлер (Vod без streamId) не пишем: ClearPlayingState выше обнулил
  // playing-эпизод, и запись "series" стала бы мёртвой. Пусть выживет
  // запись о предыдущем реальном просмотре.
  const bool isTrailer =
      ch.getMediaType() == MediaType::Vod && ch.getStreamId() <= 0;
  if (!isTrailer) {
    if (ConfigManager *cfg = getConfigManager()) {
      std::string src;
      if (m_videoPanel->m_playbackSource == m_channelsPage)
        src = "channels";
      else if (m_videoPanel->m_playbackSource == m_favoritesPanel)
        src = "favorites";
      else if (m_videoPanel->m_playbackSource == m_moviesPage)
        src = "movies";
      else if (m_videoPanel->m_playbackSource == m_seriesPage)
        src = "series";
      cfg->setSetting("last_playback_source", src); // безусловно, включая ""
      if (src == "channels" || src == "favorites") {
        cfg->setSetting("last_playing_channel_name", ch.getName());
        cfg->setSetting("last_playing_channel_playlist", ch.getPlaylistName());
      } else {
        cfg->setSetting("last_playing_channel_name", "");
        cfg->setSetting("last_playing_channel_playlist", "");
      }
      cfg->setSetting("last_playing_video_path", "");
      cfg->saveSettings();
    }
  }
```

---

## Шаг 5. `MainFrame_XtreamUI.cpp` — `OnPlayVod`

**НАЙТИ:**
```cpp
  // любой старт playback помечает VodInfo как устаревший.
  m_playedFromList = true;
  m_playedFromListId = streamId;
```
**ЗАМЕНИТЬ:**
```cpp
  // любой старт playback помечает VodInfo как устаревший.
  m_playedFromList = true;
  m_playedFromListId = streamId;
  // playing id = играющий, а не выделенный: SaveXtreamContext пишет
  // last_playing_vod_id из m_currentVodStreamId, а OnMovieSelected ставит
  // его по клику. Play из контекстного меню минует выделение.
  m_currentVodStreamId = streamId;
```

---

## Шаг 6. `SeriesPanel.cpp` — `OnPlayTrailer`

**НАЙТИ:**
```cpp
  // mediaKey empty — trailer position is not saved.
  m_mainFrame->PlayChannel(ch, 0.0, std::string());
```
**ЗАМЕНИТЬ:**
```cpp
  // Источник — страница Series (как в PlayEpisode), иначе Stop из трейлера
  // не вернёт на вкладку. getSeriesPage(), не m_seriesPanel: doReturnToSourceTab
  // ищет прямой дочерний page notebook.
  if (m_mainFrame->getSeriesPageIdx() != wxNOT_FOUND &&
      m_mainFrame->getVideoPanel()) {
    m_mainFrame->getVideoPanel()->m_playbackSource =
        m_mainFrame->getSeriesPage();
  }
  // mediaKey empty — trailer position is not saved.
  m_mainFrame->PlayChannel(ch, 0.0, std::string());
```

---

## Шаг 7. `SeriesPanel.h` — `OnSeriesPlayEpisode` в public

**УДАЛИТЬ из private:**
```cpp
  void OnSeriesPlayEpisode(int64_t seriesId, int season, int episodeNum,
                           bool fromBeginning);
```
**НАЙТИ в public:**
```cpp
  void GoBackToLevel(Level target);
```
**ЗАМЕНИТЬ:**
```cpp
  void GoBackToLevel(Level target);
  // Используется MainFrame::TryRestoreLastPlayback. Работает синхронно от БД,
  // активация панели не требуется.
  void OnSeriesPlayEpisode(int64_t seriesId, int season, int episodeNum,
                           bool fromBeginning);
```

---

## Шаг 8. `MainFrame.h`

**8a. НАЙТИ:**
```cpp
  void SaveStartupContext();
```
**ЗАМЕНИТЬ:**
```cpp
  void SaveStartupContext();
  void MaybeRestoreLastPlayback();
```

**8b. НАЙТИ:**
```cpp
  bool m_playlistSuggestionShown = false;
```
**ЗАМЕНИТЬ:**
```cpp
  bool m_playlistSuggestionShown = false;
  // Restore last playback (one-shot per session).
  bool m_videoPanelRestoreAttempted = false;
  void TryRestoreLastPlayback(const std::string &src, ConfigManager *cfg,
                              bool pauseAfter);
  wxString BuildRestoreTitle(const std::string &src, ConfigManager *cfg);
  void ClearLastPlayback(ConfigManager *cfg);
```

---

## Шаг 9. `MainFrame.cpp` — реализация (в конец файла)

```cpp
// ============================================================================
// Restore last playback on Video tab entry
// ============================================================================
void MainFrame::ClearLastPlayback(ConfigManager *cfg) {
  if (!cfg)
    return;
  cfg->setSetting("last_playback_source", "");
  cfg->saveSettings();
}

wxString MainFrame::BuildRestoreTitle(const std::string &src,
                                      ConfigManager *cfg) {
  if (!cfg)
    return wxString();

  if (src == "channels" || src == "favorites") {
    const wxString ch =
        wxString::FromUTF8(cfg->getSetting("last_playing_channel_name", ""));
    const wxString pl = wxString::FromUTF8(
        cfg->getSetting("last_playing_channel_playlist", ""));
    if (!pl.IsEmpty())
      return wxString::Format(_U("Channel: %s / %s"), pl, ch);
    return wxString::Format(_U("Channel: %s"), ch);
  }

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  auto *mgr = getPlaylistManager();
  xtream::XtreamDatabase *db =
      (pl && pl->isXtream() && mgr) ? mgr->GetXtreamDb(*pl) : nullptr;

  if (src == "movies") {
    int64_t id = 0;
    try {
      id = std::stoll(cfg->getSetting("last_playing_vod_id", "0"));
    } catch (...) {
    }
    if (id > 0 && db) {
      const auto vod = db->GetVod(id);
      if (!vod.name.empty())
        return wxString::FromUTF8(vod.name);
    }
    return _U("Movie");
  }

  if (src == "series") {
    int64_t id = 0;
    try {
      id = std::stoll(cfg->getSetting("last_playing_series_id", "0"));
    } catch (...) {
    }
    if (id > 0 && db) {
      const auto s = db->GetSeries(id);
      if (!s.name.empty())
        return wxString::FromUTF8(s.name);
    }
    return _U("Series");
  }

  if (src == "video") {
    const wxString path =
        wxString::FromUTF8(cfg->getSetting("last_playing_video_path", ""));
    if (!path.IsEmpty())
      return wxFileName(path).GetFullName();
  }
  return wxString();
}

void MainFrame::TryRestoreLastPlayback(const std::string &src,
                                       ConfigManager *cfg, bool pauseAfter) {
  if (!cfg || !m_videoPanel)
    return;
  bool restored = false;

  if (src == "channels" || src == "favorites") {
    const wxString chName =
        wxString::FromUTF8(cfg->getSetting("last_playing_channel_name", ""));
    const wxString plName = wxString::FromUTF8(
        cfg->getSetting("last_playing_channel_playlist", ""));
    Channel found;
    bool ok = false;
    auto search = [&](const std::vector<Channel> &list) {
      // Точное совпадение (playlist, name), затем fallback по имени.
      for (const auto &c : list) {
        if (wxString::FromUTF8(c.getName()) == chName &&
            wxString::FromUTF8(c.getPlaylistName()) == plName) {
          found = c;
          ok = true;
          return;
        }
      }
      for (const auto &c : list) {
        if (wxString::FromUTF8(c.getName()) == chName) {
          found = c;
          ok = true;
          return;
        }
      }
    };
    if (src == "channels") {
      search(m_allChannels);
      if (ok) {
        m_videoPanel->m_playbackSource = m_channelsPage;
        PlayChannel(found, 0.0);
        restored = true;
      }
    } else if (m_application) {
      search(m_application->getFavoritesManager().list());
      if (ok) {
        m_videoPanel->m_playbackSource = m_favoritesPanel;
        PlayChannel(found, 0.0);
        restored = true;
      }
    }
  } else if (src == "movies") {
    int64_t id = 0;
    try {
      id = std::stoll(cfg->getSetting("last_playing_vod_id", "0"));
    } catch (...) {
    }
    if (id > 0) {
      EnsureMoviesPanel(); // иначе m_moviesPageIdx == wxNOT_FOUND и source пуст
      OnPlayVod(id, /*fromBeginning=*/false);
      restored = true;
    }
  } else if (src == "series") {
    int64_t seriesId = 0;
    try {
      seriesId = std::stoll(cfg->getSetting("last_playing_series_id", "0"));
    } catch (...) {
    }
    const int season = cfg->getInt("last_playing_season", 0);
    const std::string epId = cfg->getSetting("last_playing_episode_id", "");
    if (seriesId > 0 && !epId.empty()) {
      EnsureSeriesPanel();
      Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
      auto *mgr = getPlaylistManager();
      xtream::XtreamDatabase *db =
          (pl && pl->isXtream() && mgr) ? mgr->GetXtreamDb(*pl) : nullptr;
      if (m_seriesPanel && db) {
        int epNum = 0;
        for (const auto &e : db->GetEpisodes(seriesId, season)) {
          if (e.id == epId) {
            epNum = e.episodeNum;
            break;
          }
        }
        if (epNum > 0) {
          m_seriesPanel->OnSeriesPlayEpisode(seriesId, season, epNum, false);
          restored = true;
        }
      }
    }
  } else if (src == "video") {
    const wxString path =
        wxString::FromUTF8(cfg->getSetting("last_playing_video_path", ""));
    if (!path.IsEmpty() && wxFileExists(path)) {
      m_videoPanel->RestoreLocalFile(path);
      restored = true;
    }
  }

  if (!restored) {
    ClearLastPlayback(cfg);
    const wxString msg = _U("Cannot restore last playback: source unavailable.");
    if (m_isFullscreen)
      wxMessageBox(msg, _U("Restore"), wxOK | wxICON_INFORMATION, this);
    else
      SetStatusText(msg, 1);
    return;
  }

  if (pauseAfter)
    m_videoPanel->RequestPauseOnStart();
}

void MainFrame::MaybeRestoreLastPlayback() {
  if (m_videoPanelRestoreAttempted)
    return;
  if (m_closing || IsBeingDeleted())
    return;
  if (!IsVideoPageActive())
    return;
  if (!m_videoPanel || !m_videoPanel->IsIdle())
    return;
  // Backend ещё не создан — флаг НЕ тратим, попробуем при следующем входе.
  if (!m_videoPanel->IsBackendReady())
    return;

  ConfigManager *cfg = getConfigManager();
  if (!cfg) {
    m_videoPanelRestoreAttempted = true;
    return;
  }
  const std::string mode = cfg->getSetting("restore_last_playback_mode", "ask");
  if (mode == "off") {
    m_videoPanelRestoreAttempted = true;
    return;
  }
  const std::string src = cfg->getSetting("last_playback_source", "");
  if (src.empty()) {
    m_videoPanelRestoreAttempted = true;
    return;
  }

  m_videoPanelRestoreAttempted = true; // с этого момента попытка зачтена

  if (mode == "ask") {
    wxMessageDialog dlg(this, BuildRestoreTitle(src, cfg),
                        _U("Continue watching?"),
                        wxYES_NO | wxCANCEL | wxICON_QUESTION);
    dlg.SetYesNoCancelLabels(_U("Yes"), _U("Not now"), _U("Forget"));
    const int r = dlg.ShowModal();
    if (r == wxID_CANCEL) {
      ClearLastPlayback(cfg);
      return;
    }
    if (r != wxID_YES)
      return;
  }

  TryRestoreLastPlayback(src, cfg, mode == "auto_pause");
}
```

---

## Шаг 10. `MainFrame_UI.cpp` — хук

**НАЙТИ:**
```cpp
  wxWindow *page = m_notebook->GetPage(sel);
  if (page == m_videoPanel) {
    m_videoPanel->SetTabActive(true);
  } else {
```
**ЗАМЕНИТЬ:**
```cpp
  wxWindow *page = m_notebook->GetPage(sel);
  if (page == m_videoPanel) {
    m_videoPanel->SetTabActive(true);
    CallAfter([this]() { MaybeRestoreLastPlayback(); });
  } else {
```

---

## Шаг 11. `MainFrame_UI.cpp` — Video без плейлистов

**11a. НАЙТИ:**
```cpp
static wxGauge *makeGauge(wxWindow *parent) {
```
**ЗАМЕНИТЬ:**
```cpp
// DetermineActiveTabIndex при !playlistFound всегда возвращает Playlists,
// поэтому вкладку Video выбираем явно — иначе пользователь без плейлистов
// (только Open File) никогда не получит restore.
static void SelectSavedVideoTab(wxAuiNotebook *nb, int videoIdx,
                                ConfigManager *cfg) {
  if (!nb || !cfg || videoIdx == wxNOT_FOUND)
    return;
  if (cfg->getSetting("last_active_tab", "channels") != "video")
    return;
  nb->SetSelection(videoIdx);
}

static wxGauge *makeGauge(wxWindow *parent) {
```

**11b. НАЙТИ:**
```cpp
  std::string title = cfg->getSetting("last_opened_playlist", "");
  if (title.empty()) return;
```
**ЗАМЕНИТЬ:**
```cpp
  std::string title = cfg->getSetting("last_opened_playlist", "");
  if (title.empty()) {
    SelectSavedVideoTab(m_notebook, m_videoPageIdx, cfg);
    return;
  }
```

**11c. НАЙТИ:**
```cpp
  Playlist *pl = mgr->findByTitle(title);
  if (!pl) return;
```
**ЗАМЕНИТЬ:**
```cpp
  Playlist *pl = mgr->findByTitle(title);
  if (!pl) {
    SelectSavedVideoTab(m_notebook, m_videoPageIdx, cfg);
    return;
  }
```

---

## Шаг 12. `SettingsDialog` — настройка

**12a. `SettingsDialog.h`. НАЙТИ:**
```cpp
  wxRadioBox *m_xtreamCatalogModeRadio = nullptr;
```
**ЗАМЕНИТЬ:**
```cpp
  wxRadioBox *m_xtreamCatalogModeRadio = nullptr;
  wxRadioBox *m_restoreLastPlaybackRadio = nullptr;
```

**12b. `SettingsDialog.cpp`. НАЙТИ:**
```cpp
  contentSizer->AddStretchSpacer(1);
```
**ЗАМЕНИТЬ:**
```cpp
  // -------------------------
  // Block: Restore last playback
  // -------------------------
  {
    wxStaticBox *box = new wxStaticBox(
        scrolled, wxID_ANY, _U("Restore last playback"));
    wxStaticBoxSizer *boxSizer = new wxStaticBoxSizer(box, wxVERTICAL);

    wxArrayString choices;
    choices.Add(_U("Play automatically"));
    choices.Add(_U("Load paused"));
    choices.Add(_U("Ask"));
    choices.Add(_U("Do not restore"));

    m_restoreLastPlaybackRadio = new wxRadioBox(
        box, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize,
        choices, 1, wxRA_SPECIFY_ROWS);

    const std::string mode = m_config
        ? m_config->getSetting("restore_last_playback_mode", "ask")
        : "ask";
    int sel = 2;
    if (mode == "auto_play") sel = 0;
    else if (mode == "auto_pause") sel = 1;
    else if (mode == "off") sel = 3;
    m_restoreLastPlaybackRadio->SetSelection(sel);
    boxSizer->Add(m_restoreLastPlaybackRadio, 0, wxEXPAND | wxALL, INNER_PAD);

    wxStaticText *hint = new wxStaticText(
        box, wxID_ANY,
        _U("Applies when the Video tab is opened. Playback resumes from the "
           "saved position. For live channels pausing drifts away from the "
           "live edge."));
    wxFont hf = hint->GetFont();
    hf.SetPointSize(hf.GetPointSize() - 1);
    hint->SetFont(hf);
    hint->SetForegroundColour(*wxLIGHT_GREY);
    boxSizer->Add(hint, 0, wxALL | wxEXPAND, INNER_PAD);

    contentSizer->Add(boxSizer, 0, wxEXPAND | wxALL, PAD);
  }

  contentSizer->AddStretchSpacer(1);
```

**12c. В `ApplySettings`, НАЙТИ:**
```cpp
    m_config->saveSettings();
    m_mainFrame->SetStatusText(_U("Settings saved."), 0);
```
**ЗАМЕНИТЬ:**
```cpp
    if (m_restoreLastPlaybackRadio) {
      const int sel = m_restoreLastPlaybackRadio->GetSelection();
      std::string mode = "ask";
      if (sel == 0) mode = "auto_play";
      else if (sel == 1) mode = "auto_pause";
      else if (sel == 3) mode = "off";
      m_config->setSetting("restore_last_playback_mode", mode);
      if (mode == "off")
        m_config->setSetting("last_playback_source", "");
    }
    m_config->saveSettings();
    m_mainFrame->SetStatusText(_U("Settings saved."), 0);
```

**12d. В `RestoreDefaults`, НАЙТИ:**
```cpp
  if (m_resumeRewindSpin)
    m_resumeRewindSpin->SetValue(15);
```
**ЗАМЕНИТЬ:**
```cpp
  if (m_resumeRewindSpin)
    m_resumeRewindSpin->SetValue(15);
  if (m_restoreLastPlaybackRadio)
    m_restoreLastPlaybackRadio->SetSelection(2);
```

---

## Шаг 13. `CheckAndSuggestPlaylist` — один раз за установку

Файл с этим методом не приложен (вероятно `MainFrame_PlaylistUI.cpp`) — анкор уникален, применяется по месту.

**НАЙТИ:**
```cpp
  // Показываем вопрос
  wxMessageDialog dlg(
```
**ЗАМЕНИТЬ:**
```cpp
  // Показываем один раз за установку, а не при каждом запуске без
  // плейлистов. Флаг пишем ДО ShowModal: kill во время диалога не должен
  // показать его снова. Заодно снимает наложение модалок на старте.
  if (ConfigManager *cfg = getConfigManager()) {
    if (cfg->hasSetting("playlist_suggestion_shown"))
      return;
    cfg->setSetting("playlist_suggestion_shown", "true");
    cfg->saveSettings();
  }

  // Показываем вопрос
  wxMessageDialog dlg(
```

---

## Риски

- **Порядок записи маркера** — только после `FlushResumePosition` (шаги 3b, 4b). Иначе near-end предыдущего файла затирает новый маркер.
- **`auto_pause`** — только через `SetPropertyString` в `FileLoaded`; `Pause()` съедается debounce 200 мс после `Play()`. Для live пауза уводит от live-edge (написано в helper-тексте).
- **Кросс-табный источник** (4a) — сверка по `name+url+playlistName` с `m_lastSelectedChannel/Favorite`. Если канал одинаков в обоих списках, приоритет у Channels. На старте оба флага false → источник не переопределяется.
- **Трейлер** — маркер не пишется; `ClearPlayingState()` в `PlayChannel` обнуляет playing-эпизод, поэтому запись `"series"` была бы мёртвой.
- **Коллизии имён каналов** — точное `(playlist, name)`, затем имя (первое совпадение).
- **`EnsureSeriesPanel` + синхронный `OnSeriesPlayEpisode`** — метод работает от БД и сам обрабатывает пустой сезон, активация панели не нужна.
- **`IsBackendReady()`** — если backend не готов, флаг не тратится; повтор только при следующем входе на Video (таймера нет). Практически `EnsurePlayerBackend` вызывается синхронно внутри обоих входов, так что отказ маловероятен.
- **`temp_playlist` с `;` в пути** — существующее ограничение, не наше; одиночный файл от него свободен (`last_playing_video_path`).
- **i18n** — все msgid английские, как в остальном коде.

## Тесты

1. Live из Channels → закрыть → старт → диалог `Channel: <pl> / <name>` → Yes → играет; Stop → возврат на Channels.
2. Live из Favorites → то же, возврат на Favorites.
3. VOD → диалог с названием фильма → Yes → с позиции (rewind 15 с).
4. Episode → Yes → эпизод с позиции; SeriesPanel создан.
5. Локальный файл → Yes → с позиции.
6. **Каталог** → Yes → играет нужный элемент, автопереход идёт к **следующему**, не к первому.
7. URL → диалога нет.
8. `auto_play` — без диалога; `auto_pause` — кадр на позиции, Pause (проверить **и на канале**).
9. `off` — ничего; `last_playback_source` пуст.
10. Закрыть на Channels → старт на Channels, диалога нет → перейти на Video → диалог.
11. Near-end → маркер очищен, диалога нет.
12. «Forget» → следующий старт без диалога; «Not now» → диалог снова.
13. Файл удалён → сообщение (windowed — статусбар, fullscreen — dialog), маркер очищен.
14. Без плейлистов + `last_active_tab=video` → вкладка Video, диалог, файл играет.
15. Ручной Stop → маркер жив, следующий старт предлагает продолжить.
16. **Кросс-таб:** выделить канал в Channels → выделить другой в Favorites → вернуться в Channels → Play во встроенной панели программ → закрыть → restore находит канал **в Channels**.
17. Трейлер после эпизода → закрыть → restore предлагает **эпизод**, не трейлер; Stop из трейлера возвращает на Series.
18. Play фильма из контекстного меню без выделения → restore предлагает **этот** фильм.
19. Дубль имени канала в двух ПЛ → восстановлен из нужного (точное совпадение).
20. «No playlists found» показывается один раз; при втором запуске без ПЛ — не показывается.

## Commit message

```text
feat: restore last playback on Video tab entry; fix sticky playback source

- Config: last_playback_source, last_playing_channel_name,
  last_playing_channel_playlist, last_playing_video_path +
  restore_last_playback_mode (auto_play / auto_pause / ask default / off).
  Serialized m_playbackSource disambiguates the existing per-panel keys.
- Write the marker AFTER FlushResumePosition in StartTempPlayAsync and after
  VideoPanel::PlayChannel in MainFrame::PlayChannel: a near-end flush of the
  previous local file would otherwise wipe the freshly written value.
- Fix sticky m_playbackSource for Live: it is set on channel SELECTION, so
  selecting in Channels then in Favorites and pressing Play in the embedded
  program panel left the wrong source. MainFrame::PlayChannel now reconciles
  it against m_lastSelectedChannel / m_lastSelectedFavorite for all callers.
- Trailer: set source to getSeriesPage() (Stop returns to Series) and skip the
  marker write - ClearPlayingState() zeroes the playing episode, so a "series"
  record would be dead and produce a false restore failure.
- OnPlayVod: set m_currentVodStreamId at the commit point, so
  last_playing_vod_id is the PLAYED movie, not the merely selected one
  (context-menu Play bypasses selection).
- Clear marker on Error, EOF Stopped branch and near-end flush. Manual Stop
  keeps it. "Forget" clears only last_playback_source; resume LRU and
  playback_positions are untouched.
- MaybeRestoreLastPlayback: one-shot per session from HandleVideoPageChanged,
  gated by IsVideoPageActive / IsIdle / IsBackendReady; the attempt flag is not
  burned while the backend is not ready. ask-mode dialog Yes / Not now / Forget.
- Restore via existing entry points: PlayChannel (live/fav), OnPlayVod (movies,
  EnsureMoviesPanel first), SeriesPanel::OnSeriesPlayEpisode (episodeNum looked
  up in GetEpisodes by episode id), VideoPanel::RestoreLocalFile (file).
  Positions come from the existing resume LRU and playback_positions.
- RestoreLocalFile resolves the temp-playlist index by normalized path, so
  folder playback continues to the NEXT item instead of restarting at 0.
- auto_pause: m_pauseOnNextPlaying consumed in FileLoaded via
  SetPropertyString("pause","yes") - PlayerController::Pause() would be dropped
  by the 200 ms debounce right after Play().
- RestoreLastOpenedPlaylist: select the saved Video tab explicitly when no
  playlist is found (DetermineActiveTabIndex always returns Playlists there),
  so Open-File-only users get restore too.
- CheckAndSuggestPlaylist: persisted playlist_suggestion_shown, written before
  ShowModal - shown once per install, no stacked startup modals.
- SettingsDialog: restore_last_playback_mode radio group; switching to off
  clears the marker.
```
