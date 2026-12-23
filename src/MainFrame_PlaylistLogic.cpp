// src/MainFrame_PlaylistLogic.cpp
#include "Application.h"
#include "ChannelCards.h"
#include "ChannelList.h"
#include "ConfigManager.h"
#include "Dialogs.h"
#include "FavoritesManager.h"
#include "IconManager.h"
#include "LogControl.h"
#include "MainFrame.h"
#include "Playlist.h"
#include "PlaylistManager.h"
#include "Profiler.h"
#include "SettingsDialog.h"
#include "UpdateAllThread.h"
#include "UpdateOneThread.h"
#include "Utils.h"
#include "Utils_FsPath.h"
#include "epg/EPGManager.h"
#include "iptvorg/AddIPTVPlaylistDialog.h"
#include "xtream/XtreamInfo.h"

#include <wx/msgdlg.h>
#include <wx/weakref.h>

#include <ctime>
#include <filesystem>

void MainFrame::RefreshPlaylistView() {
  if (!validatePlaylistManager())
    return;

  // Попытаемся сохранить текущий модельный индекс выделения (если есть)
  int prevSelectedModelIndex = -1;
  if (m_playlistList) {
    long cur =
        m_playlistList->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
    if (cur != -1) {
      prevSelectedModelIndex =
          static_cast<int>(m_playlistList->GetItemData(cur));
    }
  }

  m_playlistList->DeleteAllItems();
  auto *mgr = getPlaylistManager();
  const auto &playlists = mgr->getPlaylists();

  long row = 0;
  for (size_t i = 0; i < playlists.size(); ++i) {
    Playlist *pl = playlists[i].get();
    if (!pl)
      continue;

    wxString title = wxString::FromUTF8(pl->getTitle());
    wxString source =
        SanitizeUrlForLog(wxString::FromUTF8(pl->getSource()));
    wxString channels = wxString::Format("%zu", pl->getChannelCount());

    wxString status;
    wxString expires;
    if (pl->isXtream() && pl->getXtreamMeta().hasUserInfo()) {
      const xtream::UserInfo ui =
          xtream::ParseUserInfo(pl->getXtreamMeta().userInfoJson);
      status = wxString::FromUTF8(xtream::HumanStatus(ui));
      if (ui.isTrial)
        status += " " + _U("(Trial)");
      if (!ui.hasExpDate()) {
        expires = wxString::FromUTF8("\xE2\x88\x9E");
      } else {
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        if (xtream::IsExpiringSoon(ui.expDate, now, 3))
          expires = wxString::FromUTF8("\xE2\x9A\xA0 ");
        expires += wxString::FromUTF8(xtream::FormatExpiryDate(ui.expDate));
      }
    }

    wxString autoUpd;
    if (pl->isXtream()) {
        // Xtream: global catalog auto-update setting.
        auto *cfg = getConfigManager();
        if (cfg && cfg->getSetting("xtream_catalog_autoupdate", "true") == "true")
            autoUpd = wxString::FromUTF8(UiGlyph::kOn);
    } else {
        autoUpd = pl->getAutoUpdate() ? wxString::FromUTF8(UiGlyph::kOn) : wxString();
    }
    wxString lastUpd = formatTimestamp(pl->getLastUpdate());

    long itemIndex =
        m_playlistList->InsertItem(row, wxString::Format("%zu", i + 1));
    m_playlistList->SetItem(itemIndex, 1, title);
    m_playlistList->SetItem(itemIndex, 2, source);
    m_playlistList->SetItem(itemIndex, 3, channels);
    m_playlistList->SetItem(itemIndex, 4, status);
    m_playlistList->SetItem(itemIndex, 5, expires);
    m_playlistList->SetItem(itemIndex, 6, autoUpd);
    m_playlistList->SetItem(itemIndex, 7, lastUpd);
    m_playlistList->SetItemData(itemIndex, static_cast<wxUIntPtr>(i));
    ++row;
  }

  adjustPlaylistColumns();
  updateStatusBar(playlists.size());

  // Попытка восстановить выделение по сохранённому модельному индексу
  bool restored = false;
  if (prevSelectedModelIndex >= 0) {
    for (long r = 0; r < m_playlistList->GetItemCount(); ++r) {
      if (static_cast<int>(m_playlistList->GetItemData(r)) ==
          prevSelectedModelIndex) {
        m_playlistList->SetItemState(r, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
        m_playlistList->EnsureVisible(r);
        m_selectedPlaylistIndex = prevSelectedModelIndex;
        enablePlaylistButtons(true);
        restored = true;
        break;
      }
    }
  }

  if (!restored) {
    m_selectedPlaylistIndex = -1;
    enablePlaylistButtons(false);
    SetStatusText(_U("No playlist selected"), 1);
  }
}

void MainFrame::addPlaylistToView(size_t index, const Playlist *playlist) {
  const wxString indexStr = wxString::Format("%zu", index + 1);
  const long item =
      m_playlistList->InsertItem(static_cast<long>(index), indexStr);

  m_playlistList->SetItem(item, 1, wxString::FromUTF8(playlist->getTitle()));
  m_playlistList->SetItem(
      item, 2,
      SanitizeUrlForLog(wxString::FromUTF8(playlist->getSource())));
  m_playlistList->SetItem(item, 3,
                          wxString::Format("%zu", playlist->getChannelCount()));

  wxString status;
  wxString expires;
  if (playlist->isXtream() && playlist->getXtreamMeta().hasUserInfo()) {
    const xtream::UserInfo ui =
        xtream::ParseUserInfo(playlist->getXtreamMeta().userInfoJson);
    status = wxString::FromUTF8(xtream::HumanStatus(ui));
    if (ui.isTrial)
      status += " " + _U("(Trial)");
    if (!ui.hasExpDate()) {
      expires = wxString::FromUTF8("\xE2\x88\x9E");
    } else {
      const int64_t now = static_cast<int64_t>(std::time(nullptr));
      if (xtream::IsExpiringSoon(ui.expDate, now, 3))
        expires = wxString::FromUTF8("\xE2\x9A\xA0 ");
      expires += wxString::FromUTF8(xtream::FormatExpiryDate(ui.expDate));
    }
  }

  m_playlistList->SetItem(item, 4, status);
  m_playlistList->SetItem(item, 5, expires);
  // Per-playlist autoUpdate for M3U; global catalog autoupdate for Xtream.
  wxString autoUpd;
  if (playlist->isXtream()) {
    auto *cfg = getConfigManager();
    if (cfg && cfg->getSetting("xtream_catalog_autoupdate", "true") == "true")
      autoUpd = wxString::FromUTF8(UiGlyph::kOn);
  } else {
    autoUpd = playlist->getAutoUpdate() ? wxString::FromUTF8(UiGlyph::kOn) : wxString();
  }
  m_playlistList->SetItem(item, 6, autoUpd);
  m_playlistList->SetItem(item, 7, formatTimestamp(playlist->getLastUpdate()));
  m_playlistList->SetItemData(item, static_cast<wxUIntPtr>(index));
}

void MainFrame::updateStatusBar(size_t playlistCount) {
  SetStatusText(wxString::Format(_U("Playlists: %zu"), playlistCount), 1);
  if (m_playlistsInfoLabel) {
    m_playlistsInfoLabel->SetLabel(
        wxString::Format(_U("%zu playlists"), playlistCount));
  }
}

void MainFrame::enablePlaylistButtons(bool enable) {
  m_infoBtn->Enable(enable);
  m_openBtn->Enable(enable);
  m_updateBtn->Enable(enable);
  m_editBtn->Enable(enable);
  m_removeBtn->Enable(enable);
}

void MainFrame::loadPlaylistChannels(const std::vector<Channel> &channels,
                                     const wxString &title,
                                     const std::string &playlistId) {
  m_hasLastSelectedChannel = false;

  if (IsBeingDeleted())
    return;

  if (m_channelSearch) {
    m_channelSearch->ChangeValue("");
    m_channelSearchQuery.clear();
  }
  if (m_favSearch) {
    m_favSearch->ChangeValue("");
    m_favSearchQuery.clear();
  }

  const bool playlistChanged =
      (playlistId != m_currentMoviesSeriesPlaylistId);
  m_currentMoviesSeriesPlaylistId = playlistId;

  if (playlistChanged) {
    if (m_moviesPanelCreated)
      ResetMoviesState();
    if (m_seriesPanel)
      ResetSeriesState();
    m_liveAutoRefreshStarted = false;
    m_liveRefreshing = false;

    // Контекст прошлого плейлиста невалиден для нового: не восстанавливать
    // last_movies_* / last_series_* (они принадлежат старому плейлисту)
    // при первом входе на Movies/Series в этой сессии.
    m_moviesRestorePending = false;
    m_seriesRestorePending = false;
  }

  UpdateMoviesTabVisibility();
  UpdateSeriesTabVisibility();

  m_epgDebounceTimer.Stop();
  m_epgPendingPanel = nullptr;

  if (m_epgChannels)
    m_epgChannels->Clear();

  if (m_channelsInfoLabel) {
    m_channelsInfoLabel->SetLabel(
        wxString::Format(_U("%s \xC2\xB7 %zu channels"), title,
                         channels.size()));
  }

  // 1) Сохраняем оригинальный список каналов.
  // playlistName и playlistId проставляются в Playlist::setChannels —
  // backfill в UI не нужен.
  m_allChannels = channels;

  // Radio-категории по префиксу groupTitle.
  bool hasRadio = false;
  for (const auto &ch : m_allChannels) {
    const wxString gt = wxString::FromUTF8(ch.getGroupTitle()).Lower();
    if (gt.StartsWith("radio") || gt.StartsWith(wxString::FromUTF8("радио"))) {
      hasRadio = true;
      break;
    }
  }
  if (Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex)) {
    if (pl->hasRadio() != hasRadio) {
      pl->setHasRadio(hasRadio);
      if (auto *mgr = getPlaylistManager())
        mgr->savePlaylist(pl);
    }
  }

  // Ensure filter UI exists before we try to populate it
  if (!m_filterPanel) {
    createChannelsFilterPanel();
    if (m_channelViewBook) {
      UpdateFilterPanelVisibility();
    }
  }

  // 2) Заполняем выпадающие списки фильтров (group/country/lang)
  FillFilterChoices(channels);

  // 3) Применяем текущие фильтры и сортировку (обновит list и cards)
  ApplyFiltersAndSort();

  // --- EPG INTEGRATION (SQLite, только плейлист) ---
  Application *app = static_cast<Application *>(wxTheApp);
  if (app) {
    EPGManager *epg = app->GetEPGManager();
    if (epg) {
      auto *mgr = getPlaylistManager();
      std::string playlistId;
      if (mgr && m_loadedPlaylistIndex >= 0) {
        Playlist *pl =
            mgr->getPlaylist(static_cast<size_t>(m_loadedPlaylistIndex));
        if (pl)
          playlistId = pl->getUniqueId();
      }

      if (!playlistId.empty()) {
        epg->SetCurrentPlaylistId(playlistId);
        // Пытаемся загрузить существующий маппинг
        bool loaded = epg->LoadMappingForPlaylist(playlistId, channels);
        m_lastMappingLoadedPlaylistId = playlistId;
        if (!loaded) {
          // Маппинг не загружен – проверим, есть ли EPG-данные
          if (epg->IsLoaded()) {
            auto allEpg = epg->GetAllEpgChannels();
            if (!allEpg.empty()) {
              // Данные есть – запускаем матчинг асинхронно
              LOG_DEBUG("loadPlaylistChannels: mapping not found, but EPG data "
                        "exists, starting MatchChannelsAsync");
              epg->MatchChannelsAsync(channels, playlistId, nullptr);
            } else {
              LOG_DEBUG("loadPlaylistChannels: EPG data loaded but no channels "
                        "in cache, skipping match");
            }
          } else {
            LOG_DEBUG(
                "loadPlaylistChannels: EPG not loaded yet, skipping match");
          }
        } else {
          LOG_DEBUG("loadPlaylistChannels: mapping loaded successfully");
        }
      } else {
        LOG_WARN("loadPlaylistChannels: playlistId is empty");
      }
    }
  }
  // --- END EPG INTEGRATION ---

  // 4) Обновляем видимость панели фильтров и делаем Refresh/автофокус отложенно
  CallAfter([this]() {
    UpdateFilterPanelVisibility();

    if (m_channelCards) {
      m_channelCards->RefreshCards();
    }

    // --- АВТОФОКУС ПОСЛЕ ЗАГРУЗКИ ПЛЕЙЛИСТА ---
    if (m_notebook->GetSelection() == m_channelsPageIdx) {
      if (m_channelViewBook && m_channelViewBook->GetSelection() == 0) {
        // List
        if (m_channelList)
          m_channelList->SetFocusFromKbd();
      } else {
        // Grid
        if (m_channelCards)
          m_channelCards->SetFocusIgnoringChildren();
      }
    }
  });
}

void MainFrame::refreshFavorites() {
  PROFILE_SCOPE("MainFrame::refreshFavorites");
  m_hasLastSelectedFavorite = false;

  if (!m_application)
    return;

  auto favChannels = m_application->getFavoritesManager().list();

  if (m_favInfoLabel) {
    m_favInfoLabel->SetLabel(
        wxString::Format(_U("%zu channels"), favChannels.size()));
  }

  FillFavFilterChoices(favChannels);

  if (m_favList) {
    m_favList->loadChannels(favChannels);
  }

  if (m_favCards) {
    CallAfter([this, favChannels]() {
      m_favCards->SetChannels(favChannels);
      m_favCards->RefreshCards();
      m_favCards->Refresh();
    });
  } else {
    LOG_DEBUG("refreshFavorites: m_favCards is null");
  }

  if (m_channelList) {
    m_channelList->Refresh();
  } else {
    LOG_DEBUG("refreshFavorites: m_channelList is null");
  }

  if (m_channelCards) {
    m_channelCards->RefreshCards();
  }

  if (m_favViewBook)
    m_favViewBook->Layout();
}

bool MainFrame::validatePlaylistSelection(bool showMessage) {
  // Контрол может быть ещё не создан
  if (!m_playlistList) {
    if (showMessage)
      showError(this, _U("Playlist list is not available"));
    m_selectedPlaylistIndex = -1;
    enablePlaylistButtons(false);
    return false;
  }

  // Получаем индекс выделенной строки в контроле (строка -> модельный индекс)
  long item =
      m_playlistList->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
  if (item == -1) {
    if (showMessage) {
      wxMessageBox(_U("Please select a playlist first."), _U("Info"),
                   wxOK | wxICON_INFORMATION, this);
    }
    m_selectedPlaylistIndex = -1;
    enablePlaylistButtons(false);
    SetStatusText(_U("No playlist selected"), 1);
    return false;
  }

  // В item хранится модельный индекс в SetItemData
  wxUIntPtr data = m_playlistList->GetItemData(item);
  int modelIndex = static_cast<int>(data);

  // Проверка валидности относительно PlaylistManager
  auto *mgr = getPlaylistManager();
  if (!mgr || modelIndex < 0 ||
      static_cast<size_t>(modelIndex) >= mgr->getPlaylists().size()) {
    if (showMessage)
      showError(this, _U("Selected playlist is not available"));
    m_selectedPlaylistIndex = -1;
    enablePlaylistButtons(false);
    SetStatusText(_U("No playlist selected"), 1);
    return false;
  }

  // Всё ок — синхронизируем внутреннее поле и включаем кнопки
  m_selectedPlaylistIndex = modelIndex;
  enablePlaylistButtons(true);

  // Обновим статусбар с названием (необязательно, но полезно)
  Playlist *pl = mgr->getPlaylist(static_cast<size_t>(modelIndex));
  if (pl) {
    SetStatusText(wxString::Format(_U("Playlist selected: %s"),
                                   wxString::FromUTF8(pl->getTitle())),
                  1);
  }

  return true;
}

bool MainFrame::validatePlaylistManager() const {
  if (!getPlaylistManager()) {
    showError(const_cast<MainFrame *>(this), _U("PlaylistManager not available"));
    return false;
  }
  return true;
}

bool MainFrame::validateApplication() const {
  if (!m_application) {
    showError(const_cast<MainFrame *>(this), _U("Application not available"));
    return false;
  }
  return true;
}

Playlist *MainFrame::GetPlaylistByIndex(int idx) const {
  auto *mgr = getPlaylistManager();
  if (!mgr)
    return nullptr;
  const auto &list = mgr->getPlaylists();
  return (idx >= 0 && static_cast<size_t>(idx) < list.size()) ? list[idx].get()
                                                              : nullptr;
}

void MainFrame::savePlaylistsToConfig() {
  auto *playlistManager = getPlaylistManager();
  auto *configManager = getConfigManager();

  if (playlistManager && configManager) {
    playlistManager->savePlaylists();
    configManager->saveSettings();
  }
}

void MainFrame::handlePlaylistExport(const wxString &exportPath,
                                     int playlistIndex) {
  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  const int idx =
      (playlistIndex >= 0)
          ? playlistIndex
          : (validatePlaylistSelection(false) ? m_selectedPlaylistIndex : -1);
  if (idx < 0) {
    showError(this, _U("No playlist selected for export"));
    return;
  }

  ErrorCode ec =
      mgr->exportPlaylist(static_cast<size_t>(idx), exportPath.ToStdString());
  if (ec != ErrorCode::OK) {
    showError(this,
              wxString::Format(_U("Failed to export playlist:\n%s"),
                               wxString::FromUTF8(mgr->getLastError())));
    return;
  }
  savePlaylistsToConfig();
  RefreshPlaylistView();
  showInfo(this, _U("Playlist exported successfully."));
}

void MainFrame::editPlaylistAtIndex(int index) {
  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;
  Playlist *pl = mgr->getPlaylist(static_cast<size_t>(index));
  if (!pl) {
    showError(this, _U("Playlist not found"));
    return;
  }

  // ⚠️ сохраняем данные до передачи в диалог
  wxString title = wxString::FromUTF8(pl->getTitle());
  wxString source = wxString::FromUTF8(pl->getSource());
  wxString userAgent = wxString::FromUTF8(pl->getUserAgent());
  bool autoUpdate = pl->getAutoUpdate();
  const PlaylistKind kind =
      pl->isXtream() ? PlaylistKind::Xtream : PlaylistKind::M3U;
  wxString user, pass;
  if (pl->isXtream()) {
    user = wxString::FromUTF8(pl->getXtreamMeta().username);
    pass = wxString::FromUTF8(pl->getXtreamMeta().password);
  }

  EditPlaylistDialog dlg(this, title, source, userAgent, autoUpdate, kind, user,
                         pass);
  dlg.SetPlaylistIndex(static_cast<size_t>(index));

  if (dlg.ShowModal() == wxID_OK) {
    updatePlaylistFromDialog(index, dlg);
  }
}

static void RenameIconDir(const std::string &oldTitle,
                           const std::string &newTitle) {
  namespace fs = std::filesystem;
  const std::string oldSafe = NormalizeFileNameForDisk(oldTitle);
  const std::string newSafe = NormalizeFileNameForDisk(newTitle);
  if (oldSafe == newSafe)
    return; // разные заголовки, один дисковый каталог — не трогаем

  const fs::path base = fs::path(IconManager::GetCacheDir()) / "icons";
  const fs::path oldDir = base / ToFsPath(oldSafe);
  const fs::path newDir = base / ToFsPath(newSafe);

  std::error_code ec;
  if (!fs::exists(oldDir, ec) || ec)
    return; // логотипов у ПЛ не было — делать нечего

  if (!fs::exists(newDir, ec) && !ec) {
    fs::rename(oldDir, newDir, ec);
    if (!ec)
      return;
  }

  // Цель существует или rename не прошёл (Windows: файл занят воркером).
  // Кэш расходный — удаляем старый каталог.
  IconManager::DeletePlaylistIcons(oldTitle);
}

void MainFrame::updatePlaylistFromDialog(int index,
                                         const EditPlaylistDialog &dlg) {
  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  Playlist *current = mgr->getPlaylist(static_cast<size_t>(index));
  if (!current) {
    showError(this, _U("Playlist not found"));
    return;
  }

  const std::string oldTitle = current->getTitle();

  const std::string newTitle = dlg.GetTitle().ToStdString();
  const std::string newSource = dlg.GetSource().ToStdString();
  const std::string newUserAgent = dlg.GetUserAgent().ToStdString();
  const bool newAutoUpdate = dlg.GetAutoUpdate();

  std::string newUser, newPass;
  bool credsChanged = false;
  if (current->isXtream()) {
    newUser = dlg.GetUsername().ToStdString();
    newPass = dlg.GetPassword().ToStdString();
    credsChanged = (newUser != current->getXtreamMeta().username ||
                    newPass != current->getXtreamMeta().password);
  }

  // No-op: user opened the dialog, changed nothing, pressed OK.
  // Skip save and EPG mapping invalidation.
  if (current->getTitle() == newTitle && current->getSource() == newSource &&
      current->getUserAgent() == newUserAgent &&
      current->getAutoUpdate() == newAutoUpdate && !credsChanged) {
    return;
  }

  // Stage 7.2: warning, если новый source уже используется другим плейлистом.
  const bool ownSource = current->getSource() == newSource;
  if (!ownSource && mgr->isDuplicate("", newSource)) {
    if (wxMessageBox(
            _U("Another playlist already uses this source URL. Continue?"),
            _U("Duplicate Source"), wxYES_NO | wxICON_QUESTION, this) != wxYES)
      return;
  }

  ErrorCode ec = mgr->editPlaylist(static_cast<size_t>(index), newTitle,
                                    newSource, newUserAgent, newAutoUpdate,
                                    newUser, newPass);
  if (ec != ErrorCode::OK) {
    showError(this, wxString::Format(_U("Failed to save playlist:\n%s"),
                                      wxString::FromUTF8(mgr->getLastError())));
    return;
  }

  // Нормализованное имя после editPlaylist (может отличаться от сырого
  // dlg.GetTitle(), если в вводе были символы-заменители).
  const std::string actualNewTitle = current->getTitle();

  savePlaylistsToConfig();

  if (actualNewTitle != oldTitle && !oldTitle.empty()) {
    // Заголовок тек. ПЛ — ДО ReloadPlaylistIfCurrent, иначе тот отсчитается
    // по старому имени и не перезальёт.
    if (static_cast<size_t>(index) ==
        static_cast<size_t>(m_loadedPlaylistIndex))
      m_loadedPlaylistName = actualNewTitle;

    ResetLogoCaches(
        [this, mgr, index, oldTitle, actualNewTitle]() {
          RenameIconDir(oldTitle, actualNewTitle);
          getApplication()->getFavoritesManager().restampPlaylistName(
              oldTitle, actualNewTitle);
          // Синхронный рестамп панелей избранного: до defer-вызова из
          // refreshFavorites пейнт карточек может успеть поставить запрос
          // со старым ключом. Конвейер применяет фильтры/сортировку и
          // обновляет обе панели (m_favCards и m_favList).
          if (m_favCards || m_favList)
            ApplyFavoritesFiltersAndSort();
          if (static_cast<size_t>(index) ==
              static_cast<size_t>(m_loadedPlaylistIndex)) {
            if (Playlist *pl = mgr->getPlaylist(static_cast<size_t>(index)))
              ReloadPlaylistIfCurrent(pl);
          }
        },
        /*oldPlaylistName=*/oldTitle);
  }

  RefreshPlaylistView();

  std::string warning = mgr->getLastError();
  if (!warning.empty()) {
    wxMessageBox(wxString::Format(_U("Playlist saved, but:\n\n%s"),
                                  wxString::FromUTF8(warning)),
                 _U("Warning"), wxOK | wxICON_WARNING, this);
  } else {
    showInfo(this, _U("Playlist saved."));
  }

  if (!ownSource) {
    // Source changed: invalidate EPG mapping.
    Application *app = static_cast<Application *>(wxTheApp);
    Playlist *pl = mgr->getPlaylist(static_cast<size_t>(index));
    if (app && app->GetEPGManager() && pl) {
      app->GetEPGManager()->InvalidatePlaylistMapping(pl->getUniqueId());
      m_lastMappingLoadedPlaylistId.clear();
    }

    // Xtream — editPlaylist уже сбросил last_update_*. Lazy refresh
    // сработает при следующем входе на вкладки (Channels / Movies / Series).
    // Сетевой перезагрузки из edit НЕ делаем — в отличие от M3U (плоский
    // список, быстрый; без перезагрузки source-change бесполезен).
    const bool isXtream = pl && pl->isXtream();
    if (!isXtream) {
      if (m_updateBtn)
        m_updateBtn->Enable(false);
      if (m_updateAllBtn)
        m_updateAllBtn->Enable(false);

      UpdateOneThread *thread =
          new UpdateOneThread(this, getPlaylistManagerShared(),
                              static_cast<size_t>(index));
      if (thread->Create() != wxTHREAD_NO_ERROR ||
          thread->Run() != wxTHREAD_NO_ERROR) {
        delete thread;
        if (m_updateBtn)
          m_updateBtn->Enable(true);
        if (m_updateAllBtn)
          m_updateAllBtn->Enable(true);
        showError(this, _U("Unable to start update thread."));
      } else {
        SetStatusText(_U("Updating channels from new source..."), 0);
      }
    } else {
      SetStatusText(
          _U("Xtream source updated. Catalog will refresh on next tab entry."),
          0);
    }
  }
}

void MainFrame::startAutoUpdateFromSavedPlaylists() {
  if (!validateApplication() || !validatePlaylistManager())
    return;
  if (m_autoUpdateStarted)
    return;
  m_autoUpdateStarted = true;

  auto *mgr = getPlaylistManager();

  const bool includeAll =
      (getConfigManager() != nullptr &&
       getConfigManager()->getSetting("auto_update", "false") == "true");

  auto autoIndices = mgr->getAutoUpdateIndices(includeAll);
  LOG_DEBUG("startAutoUpdateFromSavedPlaylists: includeAll=%d, due=%zu",
            static_cast<int>(includeAll), autoIndices.size());

  if (autoIndices.empty())
    return;

  BeginPlaylistGauge(static_cast<int>(autoIndices.size()));

  if (m_updateBtn)
    m_updateBtn->Enable(false);
  if (m_updateAllBtn)
    m_updateAllBtn->Enable(false);
  if (auto *sizer = GetSizer())
    sizer->Layout();

  // Запускаем UpdateAllThread с конкретным списком индексов
  UpdateAllThread *thread =
      new UpdateAllThread(this, getPlaylistManagerShared(), autoIndices);
  if (thread->Create() != wxTHREAD_NO_ERROR ||
      thread->Run() != wxTHREAD_NO_ERROR) {
    delete thread;
    if (m_gaugeTop)
      m_gaugeTop->Hide();
    if (m_updateBtn)
      m_updateBtn->Enable(true);
    if (m_updateAllBtn)
      m_updateAllBtn->Enable(true);
    if (auto *sizer = GetSizer())
      sizer->Layout();
    showError(this, _U("Unable to start auto-update thread."));
  }
}

void MainFrame::HighlightLoadedPlaylistInList() {
  if (!m_playlistList)
    return;

  if (m_loadedPlaylistIndex < 0)
    return;

  long count = m_playlistList->GetItemCount();
  if (m_loadedPlaylistIndex >= count)
    return;

  // выделяем строку
  m_playlistList->SetItemState(m_loadedPlaylistIndex, wxLIST_STATE_SELECTED,
                               wxLIST_STATE_SELECTED);

  m_playlistList->EnsureVisible(m_loadedPlaylistIndex);

  // обновляем статусбар
  SetStatusText(wxString::Format(_U("Playlist selected: %s"),
                                 wxString::FromUTF8(m_loadedPlaylistName)),
                1);
}

void MainFrame::HandlePlaylistPageChanged(int sel) {
  int playlistPage = m_notebook->FindPage(m_playlistPanel);
  if (sel == playlistPage) {
    CallAfter([this]() { HighlightLoadedPlaylistInList(); });
    if (m_epgChannels)
      m_epgChannels->SetActive(false);
    if (m_epgFavorites)
      m_epgFavorites->SetActive(false);
  }
}

void MainFrame::CheckAndSuggestPlaylist() {
  if (m_playlistSuggestionShown)
    return;

  m_playlistSuggestionShown = true;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  // Проверяем, есть ли плейлисты
  if (!mgr->getPlaylists().empty())
    return;

  // Проверяем, не закрывается ли приложение
  if (m_closing || IsBeingDeleted())
    return;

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
      this,
      _U("No playlists found.\n\n"
         "Would you like to add one from the IPTV-Org repository?"),
      _U("Welcome to IPTV Player"), wxYES_NO | wxICON_QUESTION);
  dlg.SetYesNoLabels(_U("Yes, add playlist"), _U("No, I'll add later"));

  if (dlg.ShowModal() != wxID_YES)
    return;

  // Открываем диалог добавления плейлиста
  AddIPTVPlaylistDialog addDlg(this, mgr);
  if (addDlg.ShowModal() == wxID_OK) {
    wxString url = addDlg.GetSelectedUrl();
    wxString title = addDlg.GetSelectedTitle();

    std::string titleStr = title.ToStdString();

    BeginPlaylistLoading("IPTV-Org");

    ErrorCode ec = ErrorCode::OK;
    try {
      ec = mgr->addPlaylistFromUrl(url.ToStdString(), titleStr, "",
                                   addDlg.GetAutoUpdate());
    } catch (const std::exception &e) {
      LOG_ERROR("CheckAndSuggestPlaylist: addPlaylistFromUrl threw: %s",
                e.what());
      ec = ErrorCode::Unknown;
    } catch (...) {
      LOG_ERROR("CheckAndSuggestPlaylist: addPlaylistFromUrl threw unknown");
      ec = ErrorCode::Unknown;
    }

    if (ec != ErrorCode::OK) {
      m_progressTimer.Stop();
      SetStatusText(_U("Failed to start playlist loading."), 0);
      showError(this,
                wxString::Format(_U("Failed to start playlist loading:\n\n%s"),
                                 wxString::FromUTF8(mgr->getLastError())));
    }
  }
}

// --------------------------------------------------------------------------
// Вспомогательные методы
// --------------------------------------------------------------------------

void MainFrame::ResetUIAfterUpdate() {
  if (m_updateBtn)
    m_updateBtn->Enable(true);
  if (m_updateAllBtn)
    m_updateAllBtn->Enable(true);

  EndPlaylistGauge();
  if (GetSizer())
    GetSizer()->Layout();

  // Сохраняем и обновляем список плейлистов
  savePlaylistsToConfig();
  RefreshPlaylistView();
}

void MainFrame::CleanupLogosForPlaylist(Playlist *pl) {
  if (!pl)
    return;

  std::vector<std::string> validNames;
  validNames.reserve(pl->getChannelCount());
  for (const auto &ch : pl->getChannels())
    validNames.push_back(ch.getName());

  // Орфаны + смена расширений удаляются, permanent-маркеры живых каналов
  // снимаются (свежая попытка после обновления)
  IconManager::CleanupUnusedIcons(pl->getTitle(), validNames,
                                  /*clearPermanentForValid=*/true);

  if (pl->getTitle() == m_loadedPlaylistName)
    m_playlistUpdated = true;
}

void MainFrame::CleanupLogosForAllPlaylists() {
  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  for (const auto &plPtr : mgr->getPlaylists())
    CleanupLogosForPlaylist(plPtr.get());
}

wxString MainFrame::GetPlaylistName(Playlist *pl) const {
  if (!pl)
    return "-";
  return wxString::FromUTF8(pl->getTitle());
}

bool MainFrame::ReloadPlaylistIfCurrent(Playlist *pl) {
  if (!pl)
    return false;
  if (pl->getTitle() != m_loadedPlaylistName)
    return false;

  const auto &channels = pl->getChannels();
  const std::string &plName = pl->getTitle();
  const std::string &plId = pl->getUniqueId();

  loadPlaylistChannels(channels, wxString::FromUTF8(plName), plId);
  refreshFavorites();

  LOG_INFO("Playlist '%s' reloaded after update", plName);
  return true;
}

namespace {

bool IsPermanentEpgFailure(const std::string &error) {
  return error.find("No channels found in XMLTV") != std::string::npos ||

         error.find("Failed to parse XML") != std::string::npos;
}

} // namespace

void MainFrame::RegisterEpgSourceForPlaylist(const wxString &epgUrl,
                                             const wxString &playlistTitle) {
  if (epgUrl.IsEmpty())
    return;

  if (!m_application)
    return;
  EPGManager *epg = m_application->GetEPGManager();
  if (!epg)
    return;

  const std::string url = epgUrl.ToUTF8().data();

  // Имя источника: title плейлиста, иначе из URL.
  std::string name;
  if (!playlistTitle.IsEmpty()) {
    name = playlistTitle.ToUTF8().data();
  } else {
    wxString path = epgUrl.AfterLast('/').BeforeFirst('?');
    if (path.EndsWith(".xml") || path.EndsWith(".gz") ||
        path.EndsWith(".xml.gz")) {
      path = path.BeforeLast('.');
    }
    name = path.ToStdString();
  }

  // Создать auto-created источник (или no-op, если уже есть).
  epg->RegisterEpgSource(url, name);

  // Запустить загрузку через очередь. Привязка владельца будет сделана
  // позже (SetEpgSourceOwner) в onAddFromUrlSuccess / onAddPlaylistFile.
  wxWeakRef<MainFrame> weakThis(this);
  epg->EnqueueRefreshSource(
      url, name, [weakThis, url](bool success, const std::string &error) {
        auto *self = weakThis.get();
        if (!self)
          return;

        auto *app = self->getApplication();
        if (!app)
          return;
        EPGManager *epg2 = app->GetEPGManager();
        if (!epg2)
          return;

        if (success) {
          auto sources = epg2->GetSources();
          const time_t ts = EpgTime::GetCurrentUtcEpoch();
          bool changed = false;
          for (auto &src : sources) {
            if (src.url == url) {
              src.lastUpdate = ts;
              changed = true;
              break;
            }
          }
          if (changed) {
            epg2->SetSources(sources);
            epg2->SaveSourcesToConfig();
          }
          epg2->ReMatchCurrentPlaylist();
          self->SetStatusText(_U("EPG source updated."), 0);
          self->SetStatusText("", 1);
        } else {
          LOG_WARN("RegisterEpgSourceForPlaylist: EPG refresh failed: %s",
                   error.c_str());

          if (IsPermanentEpgFailure(error)) {

            epg2->RemoveEpgSourceByUrl(url);

            LOG_INFO(
                "RegisterEpgSourceForPlaylist: removed invalid auto-created "
                "EPG source '%s'",
                SanitizeUrlForLog(url).c_str());

            self->SetStatusText(_U("Invalid EPG source removed"), 0);

            self->SetStatusText(wxString::FromUTF8(error), 1);

          } else {

            self->SetStatusText(_U("EPG source update failed"), 0);

            self->SetStatusText(wxString::FromUTF8(error), 1);
          }
        }
      });

  LOG_INFO("RegisterEpgSourceForPlaylist: enqueued '%s' (%s)", name.c_str(),
           SanitizeUrlForLog(url).c_str());
  SetStatusText(_U("EPG source added, updating in background."), 0);
}

void MainFrame::RemoveChannelFromPlaylist(const Channel &ch) {
  LOG_DEBUG("RemoveChannelFromPlaylist: START for channel '%s'",
            ch.getName().c_str());

  auto *mgr = getPlaylistManager();
  if (!mgr) {
    LOG_DEBUG("RemoveChannelFromPlaylist: PlaylistManager is null");
    return;
  }

  const std::string &playlistName = ch.getPlaylistName();
  if (playlistName.empty()) {
    LOG_DEBUG("RemoveChannelFromPlaylist: playlistName is empty");
    return;
  }

  Playlist *playlist = mgr->findByTitle(playlistName);
  if (!playlist) {
    LOG_DEBUG("RemoveChannelFromPlaylist: playlist not found");
    return;
  }

  // Диалог подтверждения
  wxMessageDialog dlg(
      this,
      wxString::Format(_U("Remove channel '%s' from playlist '%s' permanently?"),
                       wxString::FromUTF8(ch.getName()),
                       wxString::FromUTF8(playlistName)),
      _U("Remove Channel"), wxYES_NO | wxICON_QUESTION);
  if (dlg.ShowModal() != wxID_YES) {
    LOG_DEBUG("RemoveChannelFromPlaylist: user cancelled");
    return;
  }

  // 1) Удаляем из объекта Playlist (память)
  LOG_DEBUG("RemoveChannelFromPlaylist: removing from Playlist object...");
  if (!playlist->removeChannel(ch)) {
    LOG_DEBUG("RemoveChannelFromPlaylist: playlist->removeChannel failed");
    return;
  }
  LOG_DEBUG("RemoveChannelFromPlaylist: playlist->removeChannel succeeded, new "
            "count=%zu",
            playlist->getChannelCount());

  // 2) Удаляем из m_allChannels (кэш всех каналов текущего плейлиста)
  LOG_DEBUG("RemoveChannelFromPlaylist: removing from m_allChannels...");
  auto it = std::find_if(
      m_allChannels.begin(), m_allChannels.end(), [&](const Channel &c) {
        return c.getName() == ch.getName() && c.getUrl() == ch.getUrl();
      });
  if (it != m_allChannels.end()) {
    m_allChannels.erase(it);
    LOG_DEBUG("RemoveChannelFromPlaylist: m_allChannels erase succeeded, new "
              "size=%zu",
              m_allChannels.size());
  } else {
    LOG_DEBUG("RemoveChannelFromPlaylist: channel not found in m_allChannels");
  }

  // 3) Если удаляемый канал принадлежит текущему загруженному плейлисту –
  //    обновляем представление инкрементально (без полного перестроения)
  if (m_loadedPlaylistName == playlistName) {
    LOG_DEBUG("RemoveChannelFromPlaylist: updating current playlist view");

    // 3a) Удаляем из модели данных списка (это само обновит представление)
    if (m_channelList) {
      ChannelDataModel *model = m_channelList->GetModel();
      if (model) {
        LOG_DEBUG("RemoveChannelFromPlaylist: calling model->RemoveChannel");
        model->RemoveChannel(ch.getName(), ch.getUrl());
        LOG_DEBUG("RemoveChannelFromPlaylist: model->RemoveChannel done");
      }
    }

    if (m_channelsInfoLabel) {
      m_channelsInfoLabel->SetLabel(
          wxString::Format(_U("%s \xC2\xB7 %zu channels"),
                           wxString::FromUTF8(m_loadedPlaylistName),
                           m_allChannels.size()));
    }
    LOG_DEBUG("RemoveChannelFromPlaylist: header updated");

    // 3c) Удаляем карточку (если она есть)
    if (m_channelCards) {
      bool removed =
          m_channelCards->RemoveChannel(ch.getName(), ch.getPlaylistName());
      if (removed) {
        LOG_DEBUG("RemoveChannelFromPlaylist: card removed");
      } else {
        LOG_DEBUG("RemoveChannelFromPlaylist: card not found, fallback to full "
                  "refresh");
        m_channelCards->SetChannels(m_allChannels, m_loadedPlaylistName);
      }
    }
  } else {
    // Если удаляем канал из другого плейлиста, обновляем только список
    // плейлистов
    LOG_DEBUG("RemoveChannelFromPlaylist: playlist is not current, refreshing "
              "playlist view");
    RefreshPlaylistView();
  }

  // 4) Статусбар
  SetStatusText(wxString::Format(_U("Channel '%s' removed from playlist '%s'"),
                                 wxString::FromUTF8(ch.getName()),
                                 wxString::FromUTF8(playlistName)),
                1);

  // 5) Фоновое сохранение и очистка файлов (с вызовом RemoveChannelMapping в
  // фоне)
  std::string chNameBg = ch.getName();
  std::string tvgId = ch.getTvgId();
  std::string iconPath = IconManager::GetIconPath(playlistName, chNameBg);
  std::string svgPath = IconManager::GetSvgPath(playlistName, chNameBg);
  std::string pngPath = iconPath.substr(0, iconPath.size() - 5) + ".png";
  std::string markerPath = iconPath.substr(0, iconPath.size() - 5) + ".marker";
  std::string markerRetryPath =
      iconPath.substr(0, iconPath.size() - 5) + ".marker.retry";
  std::string marker5xxPath =
      iconPath.substr(0, iconPath.size() - 5) + ".marker.5xx";

  CleanupFinishedTasks();
  m_backgroundTasks.push_back(std::async(
      std::launch::async, [mgr, playlistName, chNameBg, tvgId, iconPath,
                           svgPath, pngPath, markerPath, markerRetryPath,
                           marker5xxPath, playlist, ch]() {
        LOG_DEBUG("RemoveChannelFromPlaylist[bg]: start saving and cleanup");

        // Сохраняем плейлист
        if (mgr) {
          Playlist *pl = mgr->findByTitle(playlistName);
          if (pl) {
            mgr->savePlaylist(pl);
            LOG_DEBUG("RemoveChannelFromPlaylist[bg]: playlist saved");
          }
        }

        // Удаляем файлы логотипов
        auto removeFile = [](const std::string &path) {
          if (path.empty())
            return;
          wxString wxPath = wxString::FromUTF8(path);
          if (wxFileExists(wxPath)) {
            wxRemoveFile(wxPath);
            LOG_DEBUG("RemoveChannelFromPlaylist[bg]: removed file %s",
                      path.c_str());
          }
        };
        removeFile(iconPath);
        removeFile(pngPath);
        removeFile(svgPath);
        removeFile(markerPath);
        removeFile(markerRetryPath);
        removeFile(marker5xxPath);

        // Удаляем мастер-логотип из кэша
        LOG_DEBUG(
            "RemoveChannelFromPlaylist[bg]: calling LogoCache::DropMaster");
        LogoCache::DropMaster(playlistName, chNameBg);
        LOG_DEBUG("RemoveChannelFromPlaylist[bg]: LogoCache::DropMaster done");

        // --- Удаление из EPG и избранного (синхронно в фоновом потоке) ---
        Application *app = static_cast<Application *>(wxTheApp);
        if (app) {
          if (app->GetEPGManager()) {
            EPGManager *epg = app->GetEPGManager();
            std::string playlistId = playlist->getUniqueId();
            if (!playlistId.empty()) {
              epg->RemoveChannelMapping(playlistId, ch);
              LOG_DEBUG("RemoveChannelFromPlaylist[bg]: EPG mappings removed");
            }
          }
          app->getFavoritesManager().remove(ch);
          LOG_DEBUG("RemoveChannelFromPlaylist[bg]: removed from favorites");
        }

        LOG_DEBUG("RemoveChannelFromPlaylist[bg]: finished");
      }));

  LOG_DEBUG("RemoveChannelFromPlaylist: END");
}
