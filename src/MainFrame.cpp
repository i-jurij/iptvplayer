#include "MainFrame.h"
#include "Application.h"
#include "ChannelCards.h"
#include "ConfigManager.h"
#include "EventIDs.h"
#include "IconManager.h"
#include "LogControl.h"
#include "MainFrameWinFullscreen.h"
#include "Playlist.h"
#include "PlaylistManager.h"
#include "SettingsDialog.h"
#include "UpdateAllThread.h"
#include "UpdateOneThread.h"
#include "Utils.h"
#include "Utils_Perf.h"
#include "xtream/SeriesPanel.h"

#include <wx/artprov.h>
#include <wx/aui/aui.h>
#include <wx/button.h>
#include <wx/clipbrd.h>
#include <wx/dcclient.h>
#include <wx/display.h>
#include <wx/filedlg.h>
#include <wx/filefn.h>
#include <wx/filename.h>
#include <wx/imaglist.h>
#include <wx/msgdlg.h>
#include <wx/settings.h>
#include <wx/simplebook.h>
#include <wx/sizer.h>
#include <wx/stdpaths.h>
#include <wx/textctrl.h>
#include <wx/utils.h>

#include <ctime>
#include "Profiler.h"

wxDEFINE_EVENT(EVT_UPDATE_ALL_DONE, wxCommandEvent);
wxDEFINE_EVENT(EVT_UPDATE_ONE_DONE, wxCommandEvent);
wxDEFINE_EVENT(EVT_UPDATE_PROGRESS, wxCommandEvent);
wxDEFINE_EVENT(EVT_FAVORITES_MATCH_DONE, wxCommandEvent);

wxString SortModeLabel(SortMode m) {
  switch (m) {
  case SortMode::NameAsc:
    return _U("Name ▲");
  case SortMode::NameDesc:
    return _U("Name ▼");
  case SortMode::GroupAsc:
    return _U("Group ▲");
  case SortMode::GroupDesc:
    return _U("Group ▼");
  case SortMode::CountryAsc:
    return _U("Country ▲");
  case SortMode::CountryDesc:
    return _U("Country ▼");
  case SortMode::LangAsc:
    return _U("Language ▲");
  case SortMode::LangDesc:
    return _U("Language ▼");
  }
  return {};
}

MainFrame::MainFrame(Application *app)
    : wxFrame(nullptr, wxID_ANY, "IPTV Player", wxDefaultPosition,
              wxSize(800, 600)),
      m_application(app), m_mainPanel(nullptr), m_notebook(nullptr),
      m_playlistPanel(nullptr), m_playlistList(nullptr), m_updateBtn(nullptr), m_editBtn(nullptr),
      m_removeBtn(nullptr), m_selectedPlaylistIndex(-1),
      m_loadedPlaylistIndex(-1), m_progressTimer(this, wxNewId()) {
  // Publish this to the shared handle so detached Update threads can safely
  // resolve us (null under mutex after ~MainFrame).
  m_frameHandle = std::make_shared<FrameHandle>();
  m_frameHandle->frame = this;

  const int minW = 800;
  const int minH = 600;

  auto *cfg = getConfigManager();

  std::string mode = "grid";
  if (cfg) {
    mode = cfg->getSetting("channels_view_mode", "grid");
  }
  m_startInGrid = (mode != "list");

  if (cfg && cfg->hasSetting("showLogos")) {
    std::string showLogosStr = cfg->getSetting("showLogos", "false");
    m_showLogos = (showLogosStr == "true");
  } else {
    m_showLogos = (GetAvailableRAM_MB() >= GetLowMemoryThreshold_MB());
    ;
  }

  int savedW = cfg ? cfg->getInt("window_width", -1) : -1;
  int savedH = cfg ? cfg->getInt("window_height", -1) : -1;
  int savedX = cfg ? cfg->getInt("window_x", -1) : -1;
  int savedY = cfg ? cfg->getInt("window_y", -1) : -1;

  wxDisplay display(0u);
  wxRect screenRect = display.GetGeometry();
  int screenW = screenRect.GetWidth();
  int screenH = screenRect.GetHeight();

  if (savedW > 0 && savedH > 0) {
    savedW = std::clamp(savedW, minW, screenW);
    savedH = std::clamp(savedH, minH, screenH);

    if (savedX < 0 || savedX + savedW > screenW) {
      savedX = (screenW - savedW) / 2;
    }
    if (savedY < 0 || savedY + savedH > screenH) {
      savedY = (screenH - savedH) / 2;
    }

    wxSize winSize(savedW, savedH);
    wxPoint winPos(savedX, savedY);
    SetSize(wxRect(winPos, winSize));
  } else {
    int width = std::max(static_cast<int>(screenW * 0.75), minW);
    int height = std::max(static_cast<int>(screenH * 0.75), minH);
    SetSize(wxSize(width, height));
    Centre();
  }

  SetMinSize(wxSize(minW, minH));

  // Потоковые события обновления плейлистов
  Bind(EVT_UPDATE_PROGRESS, &MainFrame::onUpdateProgress, this);
  Bind(EVT_UPDATE_ONE_DONE, &MainFrame::onUpdateOneDone, this);
  Bind(EVT_UPDATE_ALL_DONE, &MainFrame::onUpdateAllDone, this);
  Bind(wxEVT_TIMER, &MainFrame::onProgressTimeout, this,
       m_progressTimer.GetId());

  // Кнопки управления плейлистами
  Bind(wxEVT_BUTTON, &MainFrame::onAddPlaylistFile, this, ID_ADD_PLAYLIST_FILE);
  Bind(wxEVT_BUTTON, &MainFrame::onAddPlaylistUrl, this, ID_ADD_PLAYLIST_URL);
  Bind(wxEVT_BUTTON, &MainFrame::onUpdateAllPlaylists, this,
       ID_UPDATE_ALL_PLAYLISTS);
  Bind(wxEVT_BUTTON, &MainFrame::onOpenPlaylist, this, ID_OPEN_PLAYLIST);
  Bind(wxEVT_BUTTON, &MainFrame::onUpdatePlaylist, this, ID_UPDATE_PLAYLIST);
  Bind(wxEVT_BUTTON, &MainFrame::onEditPlaylist, this, ID_EDIT_PLAYLIST);
  Bind(wxEVT_BUTTON, &MainFrame::onRemovePlaylist, this, ID_REMOVE_PLAYLIST);
  Bind(wxEVT_BUTTON, &MainFrame::onPlaylistInfo, this, ID_PLAYLIST_INFO);

  // Контекстное меню плейлистов
  Bind(wxEVT_MENU, &MainFrame::onOpenPlaylist, this, ID_OPEN_PLAYLIST);
  Bind(wxEVT_MENU, &MainFrame::onUpdatePlaylist, this, ID_UPDATE_PLAYLIST);
  Bind(wxEVT_MENU, &MainFrame::onEditPlaylist, this, ID_EDIT_PLAYLIST);
  Bind(wxEVT_MENU, &MainFrame::onRemovePlaylist, this, ID_REMOVE_PLAYLIST);
  Bind(wxEVT_MENU, &MainFrame::onPlaylistInfo, this, ID_PLAYLIST_INFO);

  // События списка плейлистов
  Bind(wxEVT_LIST_ITEM_SELECTED, &MainFrame::onPlaylistSelected, this,
       wxID_ANY);
  Bind(wxEVT_LIST_ITEM_ACTIVATED, &MainFrame::onPlaylistActivated, this,
       wxID_ANY);
  Bind(wxEVT_LIST_ITEM_RIGHT_CLICK, &MainFrame::onPlaylistRightClick, this,
       wxID_ANY);

  // Результат добавления плейлиста из URL
  Bind(wxEVT_COMMAND_BUTTON_CLICKED, &MainFrame::onAddFromUrlSuccess, this,
       ID_ADD_FROM_URL_SUCCESS);
  Bind(wxEVT_COMMAND_BUTTON_CLICKED, &MainFrame::onAddFromUrlError, this,
       ID_ADD_FROM_URL_ERROR);

  createStatusBar();
  createMainPanel();

  RefreshPlaylistView();

  Centre();

  m_notebook->Bind(
      wxEVT_AUINOTEBOOK_PAGE_CHANGED, [this](wxAuiNotebookEvent &evt) {
        LOG_DEBUG("MainFrame: notebook page changed event: selection=%d, "
                  "m_ignoreNotebookEvents=%d",
                  evt.GetSelection(), (int)m_ignoreNotebookEvents.load());

        if (m_ignoreNotebookEvents.load()) {
          LOG_DEBUG("Notebook change ignored due to guard");
          return;
        }

        // Сброс отложенной загрузки EPG
        m_epgDebounceTimer.Stop();
        m_epgPendingPanel = nullptr;

        // GetOldSelection() — предыдущая страница до переключения (стандарт
        // wxBookCtrlEvent). GetSelection() в момент PAGE_CHANGED у разных
        // wx-версий может отдавать либо старую, либо новую — для prevSel
        // использовать только GetOldSelection(), он однозначен.
        const int prevSel = evt.GetOldSelection();
        const int newSel = evt.GetSelection();
        LOG_DEBUG("MainFrame: notebook page changed: prevSel=%d, newSel=%d",
                  prevSel, newSel);

        // Сохраняем контекст панели, которую ПОКИДАЕМ. Это гарантирует
        // семантику «продолжить там, где остановился» даже если затем
        // пользователь переключится на другую панель и закроет приложение
        // оттуда. SaveXtreamContext — no-op для не-Movies/не-Series страниц.
        // saveSettings() не вызываем: см. вызов в SaveStartupContext
        // (деструктор) — иначе пишем на диск на каждый tab-switch.
        if (prevSel != wxNOT_FOUND && prevSel != newSel)
          SaveXtreamContext(prevSel);

        evt.Skip();
        HandleActivePageChanged(newSel);
      });

  Bind(wxEVT_CHAR_HOOK, &MainFrame::OnGlobalCharHook, this);
  Bind(wxEVT_CLOSE_WINDOW, &MainFrame::OnCloseWindow, this);
  Bind(wxEVT_BUTTON, &MainFrame::onAddIPTVPlaylist, this, ID_ADD_IPTV_PLAYLIST);
  Bind(wxEVT_BUTTON, &MainFrame::onAddXtreamPlaylist, this,
       ID_ADD_XTREAM_PLAYLIST);

  m_epgDebounceTimer.SetOwner(this);
  Bind(wxEVT_TIMER, &MainFrame::OnEpgDebounceTimer, this,
       m_epgDebounceTimer.GetId());

  auto *epg = m_application->GetEPGManager();
  if (epg) {
    m_epgProgressToken = epg->AddOnProgress(
        [this](const EpgProgressInfo &info) {
          EPGManager::SafeCallAfter(
              [this, info]() { OnEpgProgress(info); });
        });
  }

  Bind(EVT_FAVORITES_MATCH_DONE, &MainFrame::OnFavoritesMatchDone, this);

  // подписка на catalog auto-update. Отписываемся в ~MainFrame
  // (перед разрушением GUI) — иначе UAF на висячем this.
  if (auto *mgr = getPlaylistManager()) {
    wxWeakRef<MainFrame> weakThis(this);
    mgr->SetCatalogUpdatedCallback([weakThis](const std::string &uuid,
                                              int mask) {
      auto *self = weakThis.get();
      if (!self || self->IsBeingDeleted())
        return;
      self->OnXtreamCatalogAutoUpdated(uuid, mask);
    });
  }

  // TTL sweep stale icons: однократно на старте. Асинхронно — не блокируем
  // UI файловым обходом. TTL из конфига (icon_ttl_days, default 30; 0 = off).
  // Покрывает: legacy icons/default/, legacy season_<num>.webp, orphan
  // VOD/Series (удалённые из БД), orphans пропущенные DeletePlaylistIcons.
  {
    auto *cfg = getConfigManager();
    int ttlDays = cfg ? cfg->getInt("icon_ttl_days", 30) : 30;
    if (ttlDays > 0) {
      std::thread([ttlDays]() {
        IconManager::SweepStaleIcons(ttlDays);
      }).detach();
    }
  }
}

MainFrame::~MainFrame() {
  // FIRST: null this from the shared handle. Pending CallAfter lambdas
  // (posted by Update threads) will see frame == nullptr and skip — no UAF.
  if (m_frameHandle) {
    std::lock_guard<std::mutex> lk(m_frameHandle->mutex);
    m_frameHandle->frame = nullptr;
  }

  m_onPlaybackEndedListeners.clear();
  FlushPlaybackPosition(true);

  // Cancel any add-from-url worker BEFORE app shuts down. Reduces the window
  // where a worker could call wxTheApp->CallAfter after wxTheApp dies.
  if (m_application) {
    if (auto *mgr = m_application->getPlaylistManager())
      mgr->CancelPendingAddFromUrl();
  }

  // Отписка от прогресса EPG до разрушения GUI. Иначе колбэк с висячим
  // this остаётся в EPGManager и UAF'нет при следующем UpdateProgress
  // (в т.ч. в окне между ~MainFrame и ~EPGManager).
  if (m_application) {
    if (auto *epg = m_application->GetEPGManager()) {
      if (m_epgProgressToken != 0) {
        epg->RemoveOnProgress(m_epgProgressToken);
        m_epgProgressToken = 0;
      }
    }
    if (auto *mgr = m_application->getPlaylistManager()) {
      mgr->SetCatalogUpdatedCallback(nullptr);
    }
  }

  try {
    auto *cfg = getConfigManager();
    if (cfg) {
      wxRect rect = GetRect();
      cfg->setSetting("window_width", std::to_string(rect.GetWidth()));
      cfg->setSetting("window_height", std::to_string(rect.GetHeight()));
      cfg->setSetting("window_x", std::to_string(rect.GetX()));
      cfg->setSetting("window_y", std::to_string(rect.GetY()));
      cfg->setInt("m_lastVolume", m_videoPanel->GetLastVolume());
      cfg->setSetting("showLogos", m_showLogos ? "true" : "false");
      cfg->setSetting("channels_view_mode", m_startInGrid ? "grid" : "list");

      cfg->saveSettings();

      std::vector<wxString> recentWx = m_videoPanel->GetRecentFiles();

      std::vector<std::string> recentRaw;
      recentRaw.reserve(recentWx.size());
      for (auto &s : recentWx)
        recentRaw.push_back(std::string(s.ToUTF8().data()));

      cfg->setRecentFiles(recentRaw);
    }

    // Сохранение контекста старта
    SaveStartupContext();

    IconManager::Shutdown();
    // m_closing уже true — см. начало деструктора.
    // Ожидание завершения всех фоновых задач
    for (auto &fut : m_backgroundTasks) {
      if (fut.valid()) {
        fut.wait();
      }
    }
  } catch (const std::exception &e) {
    std::cerr << "MainFrame dtor std::exception: " << e.what() << std::endl;
  } catch (...) {
    std::cerr << "MainFrame dtor unknown exception" << std::endl;
  }
}

std::vector<Channel> MainFrame::GetCurrentChannels() const {
  return m_allChannels;
}

std::string MainFrame::GetCurrentPlaylistId() const {
  if (m_loadedPlaylistIndex < 0)
    return "";
  auto *mgr = getPlaylistManager();
  if (!mgr)
    return "";
  auto *pl = mgr->getPlaylist(static_cast<size_t>(m_loadedPlaylistIndex));
  return pl ? pl->getUniqueId() : "";
}

Playlist *MainFrame::GetLoadedPlaylist() const {
  return GetPlaylistByIndex(m_loadedPlaylistIndex);
}

bool MainFrame::IsVideoPageActive() const {
  if (!m_videoPanel || m_videoPageIdx == wxNOT_FOUND)
    return false;
  return m_notebook->GetSelection() == m_videoPageIdx;
}

PlaylistManager *MainFrame::getPlaylistManager() const {
  return m_application ? m_application->getPlaylistManager() : nullptr;
}

std::shared_ptr<PlaylistManager> MainFrame::getPlaylistManagerShared() const {
  return m_application ? m_application->getPlaylistManagerShared() : nullptr;
}

ConfigManager *MainFrame::getConfigManager() const {
  return m_application ? m_application->getConfigManager() : nullptr;
}

ChannelCards *MainFrame::GetChannelCards() { return m_channelCards; }

void MainFrame::ApplyFullscreen(bool fs) {
  m_isFullscreen = fs;

  ShowFullScreen(fs, wxFULLSCREEN_NOMENUBAR | wxFULLSCREEN_NOTOOLBAR |
                         wxFULLSCREEN_NOSTATUSBAR | wxFULLSCREEN_NOBORDER |
                         wxFULLSCREEN_NOCAPTION);

#if defined(__WXMSW__)
  WinFullscreen::ApplyDwmFullscreen(GetHWND(), fs);
#endif

  int border = fs ? 0 : 6;
  if (statusLine) {
    fs ? statusLine->Hide() : statusLine->Show();
  }

  if (m_mainSizerGaugeItem) {
    m_mainSizerGaugeItem->SetBorder(border);
  }
  if (m_mainSizerHeaderItem) {
    m_mainSizerHeaderItem->SetBorder(border);
  }
  if (m_mainSizerNotebookItem) {
    m_mainSizerNotebookItem->SetBorder(0);
  }

  m_mainPanelBg = fs ? wxColour(0, 0, 0) : wxNullColour;
  
  this->Layout();
  this->Refresh();

  // SendSizeEvent() on notebook to propagate size changes
  m_notebook->SendSizeEvent();

  // Synchronization point: single Update() at the end
  this->Update();
}

#if defined(__WXMSW__)
WXLRESULT MainFrame::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam,
                                   WXLPARAM lParam) {
  switch (nMsg) {
  case WM_NCCALCSIZE:
    if (WinFullscreen::HandleNcCalcSize(GetHWND(), wParam, lParam,
                                        m_isFullscreen))
      return 0;
    break;
  case WM_NCACTIVATE:
    if (m_isFullscreen)
      return wxFrame::MSWWindowProc(nMsg, wParam, -1);
    break;
  default:
    break;
  }
  return wxFrame::MSWWindowProc(nMsg, wParam, lParam);
}
#endif

void MainFrame::CleanupFinishedTasks() {
  m_backgroundTasks.erase(
      std::remove_if(m_backgroundTasks.begin(), m_backgroundTasks.end(),
                     [](std::future<void> &f) {
                       return f.valid() &&
                              f.wait_for(std::chrono::seconds(0)) ==
                                  std::future_status::ready;
                     }),
      m_backgroundTasks.end());
}

void MainFrame::PlayChannel(const Channel &ch, double startPosition,
                            const std::string &mediaKey) {
  if (!m_videoPanel)
    return;

  // Инкремент токена — предыдущие отложенные showPanel станут неактуальны
  uint64_t token = ++m_showPanelToken;

  // Определяем UA плейлиста (важно для Xtream-источников).
  // Для файлов, drag&drop и т.п. ch.getPlaylistName() пуст — UA
  // останется пустым, mpv использует свой дефолт.
  std::string ua;
  if (auto *mgr = getPlaylistManager()) {
    if (!ch.getPlaylistName().empty()) {
      if (Playlist *pl = mgr->findByTitle(ch.getPlaylistName())) {
        ua = pl->getUserAgent();
        if (!ua.empty()) {
          LOG_DEBUG("MainFrame::PlayChannel: applying playlist UA '%s' "
                    "to channel '%s'",
                    ua.c_str(), ch.getName().c_str());
        }
      }
    }
  }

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

  // Планируем безопасное переключение: выполняем только если токен актуален
  CallAfter([this, token]() {
    // Проверка токена
    if (token != m_showPanelToken.load()) {
      LOG_DEBUG("PlayChannel::CallAfter: token stale, skipping showPanel");
      return;
    }

    // Проверяем состояние плеера
    if (!(m_videoPanel && m_videoPanel->m_playerController)) {
      LOG_DEBUG("PlayChannel::CallAfter: no videoPanel or playerController");
      return;
    }

    // Показываем панель Video и синхронно обновляем UI
    showPanel(m_videoPanel);
    if (m_btnVideo) {
      m_btnVideo->SetValue(true);
      ToggleHeaderGroup(m_btnVideo);
    }

    // Форсируем обновление canvas и сообщаем backend о размере
    auto *area = m_videoPanel->GetVideoArea();
    if (area) {
      area->Show();
      area->Refresh();
      area->Update();
      area->SetFocus();

      int w = 0, h = 0;
      area->GetClientSize(&w, &h);
      if (w > 0 && h > 0 && m_videoPanel->m_playerController) {
        m_videoPanel->m_playerController->ResizeEmbeddedWindow(w, h);
      }
    }
  });
}

void MainFrame::OpenFiles(const wxArrayString &paths) {
  if (!m_videoPanel || paths.IsEmpty())
    return;
  m_notebook->SetSelection(m_videoPageIdx);
  m_videoPanel->HandleDroppedFiles(paths, 0);
}

void MainFrame::SaveStartupContext() {
  auto *cfg = getConfigManager();
  if (!cfg) return;

  // Название плейлиста (плейлисты уже в памяти, это просто строковое сравнение)
  if (m_loadedPlaylistIndex >= 0) {
    Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
    if (pl) {
      cfg->setSetting("last_opened_playlist", pl->getTitle());
    }
  }

  // Активная вкладка
  int sel = m_notebook ? m_notebook->GetSelection() : -1;
  std::string activeTab = "playlist";

  if (sel == m_channelsPageIdx) activeTab = "channels";
  else if (sel == m_favoritesPageIdx) activeTab = "favorites";
  else if (sel == m_videoPageIdx) activeTab = "video";
  else if (m_moviesPageIdx != wxNOT_FOUND && sel == m_moviesPageIdx) activeTab = "movies";
  else if (m_seriesPageIdx != wxNOT_FOUND && sel == m_seriesPageIdx) activeTab = "series";
  else if (m_epgPageIdx != wxNOT_FOUND && sel == m_epgPageIdx) activeTab = "epg";

  cfg->setSetting("last_active_tab", activeTab);

  // View mode (grid/list) — сохраняем один раз при закрытии.
  if (m_notebook) {
    int sel = m_notebook->GetSelection();
    if (sel == m_channelsPageIdx)
      cfg->setSetting("channels_view_mode", m_startInGrid ? "grid" : "list");
    else if (sel == m_favoritesPageIdx)
      cfg->setSetting("favorites_view_mode", m_startInGrid ? "grid" : "list");
  }

  SaveXtreamContext(sel);
  cfg->saveSettings();
}

void MainFrame::SaveXtreamContext(int pageIndex) {
  auto *cfg = getConfigManager();
  if (!cfg) return;

  if (pageIndex == m_moviesPageIdx && m_moviesPanelCreated) {
    cfg->setSetting("last_movies_category_id",
                    std::to_string(m_currentVodCategoryId));
    cfg->setInt("last_movies_list_mode", static_cast<int>(m_moviesListMode));
    cfg->setInt("last_movies_sort_mode", static_cast<int>(m_moviesSortMode));
    cfg->setSetting("last_playing_vod_id", std::to_string(m_currentVodStreamId));
  }
  else if (pageIndex == m_seriesPageIdx && m_seriesPanel) {
    LOG_DEBUG("SaveXtreamContext SERIES: catId=%d mode=%d sort=%d seriesId=%lld season=%d level=%d",
             m_seriesPanel->GetCurrentCategoryId(),
             static_cast<int>(m_seriesPanel->GetListMode()),
             static_cast<int>(m_seriesPanel->GetSortMode()),
             static_cast<long long>(m_seriesPanel->GetCurrentSeriesId()),
             m_seriesPanel->GetCurrentSeasonNumber(),
             static_cast<int>(m_seriesPanel->CurrentLevel()));
    cfg->setSetting("last_series_category_id",
                    std::to_string(m_seriesPanel->GetCurrentCategoryId()));
    cfg->setInt("last_series_list_mode", static_cast<int>(m_seriesPanel->GetListMode()));
    cfg->setInt("last_series_sort_mode", static_cast<int>(m_seriesPanel->GetSortMode()));
    cfg->setSetting("last_series_series_id",
                    std::to_string(m_seriesPanel->GetCurrentSeriesId()));
    cfg->setInt("last_series_season", m_seriesPanel->GetCurrentSeasonNumber());
    cfg->setInt("last_series_level", static_cast<int>(m_seriesPanel->CurrentLevel()));

    // Состояние воспроизведения
    cfg->setSetting("last_playing_episode_id",
                    m_seriesPanel->GetCurrentPlayingEpisodeId());
    cfg->setSetting("last_playing_series_id",
                    std::to_string(m_seriesPanel->GetCurrentPlayingSeriesId()));
    cfg->setInt("last_playing_season",
                m_seriesPanel->GetCurrentPlayingSeason());
  }
}

void MainFrame::HandleActivePageChanged(int sel) {
  if (sel == m_videoPageIdx) HandleVideoPageChanged(sel);
  else if (sel == m_channelsPageIdx) HandleChannelPageChanged(sel);
  else if (sel == m_favoritesPageIdx) HandleFavPageChanged(sel);
  else if (sel == m_notebook->FindPage(m_playlistPanel)) HandlePlaylistPageChanged(sel);
  else if (sel == m_moviesPageIdx) HandleMoviesPageChanged(sel);
  else if (sel == m_seriesPageIdx) HandleSeriesPageChanged(sel);

  if (sel == m_epgPageIdx) {
    SetStatusText("", 0);
    SetStatusText("", 1);
  }
  ToggleHeaderGroup(sel);
}

void MainFrame::FocusCurrentSearch() {
  if (!m_notebook)
    return;

  const int sel = m_notebook->GetSelection();

  if (sel == m_channelsPageIdx && m_channelSearch) {
    m_channelSearch->SetFocus();
    m_channelSearch->SelectAll();
  } else if (sel == m_favoritesPageIdx && m_favSearch) {
    m_favSearch->SetFocus();
    m_favSearch->SelectAll();
  } else if (sel == m_moviesPageIdx && m_moviesSearch) {
    m_moviesSearch->SetFocus();
    m_moviesSearch->SelectAll();
  } else if (m_seriesPageIdx != wxNOT_FOUND && sel == m_seriesPageIdx &&
             m_seriesPanel) {
    m_seriesPanel->FocusSearch();
  }
}

void MainFrame::SetShowLogosFromSettings(bool show) {
  m_showLogos = show;

  ApplyLogosState();
}

void MainFrame::ApplyLogosState() {
  PROFILE_SCOPE("MainFrame::ApplyLogosState");

  ChannelCards *cards = GetChannelCards();
  if (cards)
    cards->IncrementCacheVersion();

  ResetLogoCaches(
      [this, cards]() {
        if (cards)
          cards->ClearAllCaches(true);
        RefreshAllCards();
        RefreshAllLists();
      },
      /*oldPlaylistName=*/{},
      /*clearAllMasters=*/false,
      /*resumeAtEnd=*/m_showLogos);

  SetStatusText(m_showLogos ? _U("Channel logos enabled.")
                            : _U("Channel logos disabled."), 0);
}

void MainFrame::PauseLogoCaches() {
  LogoCache::PauseLoading();
  IconManager::PauseLoading();
  PauseAllLogoLoading();
}

void MainFrame::ResumeLogoCaches() {
  IconManager::ResumeLoading();
  LogoCache::ResumeLoading();
  ResumeAllLogoLoading();
}

void MainFrame::ResetLogoCaches(const std::function<void()> &midAction,
                                 const std::string &oldPlaylistName,
                                 bool clearAllMasters,
                                 bool resumeAtEnd) {
  PauseLogoCaches();

  // 1) Дренаж pending вне s_mutex (колбэки через CallAfter, без дедлока).
  LogoCache::ClearMemory(true);
  LogoCache::ClearPosterMemory();
  // 2) Мастера старого имени (rename). ClearPlaylist — префиксный проход
  //    по master-LRU, колбэков не вызывает (дедлок исключён); pending
  //    уже дренажированы шагом 1; постеры не трогает.
  if (!oldPlaylistName.empty())
    LogoCache::ClearPlaylist(oldPlaylistName);
  // 3) Полная очистка мастеров (кнопка «RAM»): pending уже пусты.
  if (clearAllMasters)
    LogoCache::ClearAll();

  if (midAction)
    midAction();

  // 4) Дочистить очередь IconManager: всё, что просочилось за время паузы.
  IconManager::ClearMemory();

  if (resumeAtEnd)
    ResumeLogoCaches();
}

void MainFrame::RefreshAllCards() {
  if (auto *c = GetChannelCards()) { c->InvalidateAll(); c->RefreshCards(); }
  if (m_favCards) { m_favCards->InvalidateAll(); m_favCards->RefreshCards(); }
  if (m_moviesCards) { m_moviesCards->InvalidateAll(); m_moviesCards->RefreshCards(); }
}

void MainFrame::RefreshAllLists() {
  if (m_channelList) m_channelList->Refresh();
  if (m_favList) m_favList->Refresh();
}

void MainFrame::PauseAllLogoLoading() {
  if (auto *c = GetChannelCards()) c->PauseLogoLoading();
  if (m_channelList) { if (auto *bcl = dynamic_cast<BaseChannelList *>(m_channelList)) bcl->PauseLogoLoading(); }
  if (m_favList) { if (auto *bfl = dynamic_cast<BaseChannelList *>(m_favList)) bfl->PauseLogoLoading(); }
  if (m_moviesCards) m_moviesCards->PauseLogoLoading();
  if (m_seriesPanel) m_seriesPanel->PauseLogoLoading();
}

void MainFrame::ResumeAllLogoLoading() {
  if (auto *c = GetChannelCards()) { c->ResumeLogoLoading(); c->WarmUpTiles(); }
  if (m_channelList) { if (auto *bcl = dynamic_cast<BaseChannelList *>(m_channelList)) bcl->ResumeLogoLoading(); }
  if (m_favList) { if (auto *bfl = dynamic_cast<BaseChannelList *>(m_favList)) bfl->ResumeLogoLoading(); }
  if (m_moviesCards) m_moviesCards->ResumeLogoLoading();
  if (m_seriesPanel) m_seriesPanel->ResumeLogoLoading();
}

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

  LOG_DEBUG(
      "MaybeRestore: attempted=%d closing=%d videoActive=%d idle=%d ready=%d",
      (int)m_videoPanelRestoreAttempted, (int)m_closing,
      (int)IsVideoPageActive(), (int)(m_videoPanel && m_videoPanel->IsIdle()),
      (int)(m_videoPanel && m_videoPanel->IsBackendReady()));

  if (m_closing || IsBeingDeleted())
    return;
  if (!IsVideoPageActive())
    return;
  if (!m_videoPanel || !m_videoPanel->IsIdle())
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
