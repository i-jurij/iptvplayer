// src/MainFrame_UI.cpp
#include "BorderlessAuiNotebook.h"
#include "ConfigManager.h"
#include "EventIDs.h"
#include "IconManager.h"
#include "LogControl.h"
#include "MainFrame.h"
#include "Playlist.h"
#include "PlaylistManager.h"
#include "Profiler.h"
#include "Utils.h"
#include "VP_SvgIcon.h"
#include "VideoPanel.h"

#include <thread>
#include <wx/artprov.h>
#include <wx/button.h>
#include <wx/dcclient.h>
#include <wx/display.h>
#include <wx/gauge.h>
#include <wx/sizer.h>
#include <wx/statline.h>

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
  return new wxGauge(parent, wxID_ANY, 100, wxDefaultPosition, wxDefaultSize,
                     wxGA_HORIZONTAL | wxGA_SMOOTH);
}

void MainFrame::ToggleHeaderGroup(wxToggleButton *active) {
  wxToggleButton *buttons[] = {m_btnPlaylists, m_btnChannels, m_btnFavorites,
                               m_btnVideo,    m_btnEpg,      m_btnMovies,
                               m_btnSeries};

  for (auto *b : buttons) {
    if (!b)
      continue;
    b->SetValue(b == active);
  }
}

void MainFrame::ToggleHeaderGroup(int sel) {
  if (!m_notebook)
    return;
  if (sel == m_notebook->FindPage(m_playlistPanel))
    ToggleHeaderGroup(m_btnPlaylists);
  else if (sel == m_channelsPageIdx)
    ToggleHeaderGroup(m_btnChannels);
  else if (sel == m_favoritesPageIdx)
    ToggleHeaderGroup(m_btnFavorites);
  else if (sel == m_videoPageIdx)
    ToggleHeaderGroup(m_btnVideo);
  else if (m_epgPageIdx != wxNOT_FOUND && sel == m_epgPageIdx)
    ToggleHeaderGroup(m_btnEpg);
  else if (m_moviesPageIdx != wxNOT_FOUND && sel == m_moviesPageIdx)
    ToggleHeaderGroup(m_btnMovies);
  else if (m_seriesPageIdx != wxNOT_FOUND && sel == m_seriesPageIdx)
    ToggleHeaderGroup(m_btnSeries);
}

void MainFrame::ToggleHeaderGroup(const wxString &name) {
  if (name == "playlists")
    ToggleHeaderGroup(m_btnPlaylists);
  else if (name == "channels")
    ToggleHeaderGroup(m_btnChannels);
  else if (name == "favorites")
    ToggleHeaderGroup(m_btnFavorites);
  else if (name == "video")
    ToggleHeaderGroup(m_btnVideo);
  else if (name == "program")
    ToggleHeaderGroup(m_btnEpg);
}

void MainFrame::HandleVideoPageChanged(int sel) {
  if (!m_videoPanel || m_videoPageIdx == wxNOT_FOUND)
    return;

  if (sel != m_videoPageIdx) {
    m_videoPanel->SetTabActive(false);
    m_videoPanel->SetControlsVisible(true, false);
    SetStatusText("", 0);
    SetStatusText("", 1);
    return;
  }

  wxWindow *page = m_notebook->GetPage(sel);
  if (page == m_videoPanel) {
    m_videoPanel->SetTabActive(true);
    // wxTheApp->CallAfter — тот же хендлер, что у прогрева backend в
    // SetTabActive. Разные хендлеры дают nondeterministic порядок:
    // ProcessPendingEvents дренирует очередь MainFrame до пустоты.
    wxTheApp->CallAfter([this]() { MaybeRestoreLastPlayback(); });
  } else {
    LOG_DEBUG("MainFrame: selection==m_videoPageIdx but "
              "notebook->GetPage(sel) != m_videoPanel; sel=%d page=%p "
              "m_videoPanel=%p",
              sel, (void *)page, (void *)m_videoPanel);
  }

  if (m_epgChannels)
    m_epgChannels->SetActive(false);
  if (m_epgFavorites)
    m_epgFavorites->SetActive(false);

  if (m_videoPanel->IsControlsVisible()) {
    m_videoPanel->SetControlsVisible(true, true);
  } else {
    m_videoPanel->SetControlsVisible(false, false);
  }
}

void MainFrame::createMainPanel() {
  // -------------------------------
  // MAIN PANEL
  // -------------------------------
  m_mainPanel = new wxPanel(this, wxID_ANY);
  m_mainPanel->SetBackgroundStyle(wxBG_STYLE_PAINT);
  m_mainPanel->Bind(wxEVT_ERASE_BACKGROUND, [](wxEraseEvent &) {});
  m_mainPanel->Bind(wxEVT_PAINT, [this](wxPaintEvent &evt) {
    wxPaintDC dc(static_cast<wxWindow *>(evt.GetEventObject()));
    wxColour bg = m_mainPanelBg.IsOk()
                      ? m_mainPanelBg
                      : wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE);
    dc.SetBackground(wxBrush(bg));
    dc.Clear();
  });

  auto *mainSizer = new wxBoxSizer(wxVERTICAL);

  // --- create top global gauge at the very top of client area ---
  m_gaugeTop = makeGauge(m_mainPanel);
  m_gaugeTop->Hide();

  // -------------------------------
  // NOTEBOOK
  // -------------------------------
  m_notebook = new BorderlessAuiNotebook(
      m_mainPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize,
      wxAUI_NB_DEFAULT_STYLE | wxBORDER_NONE);
  m_notebook->SetTabCtrlHeight(0);
  // Hide notebook на всё время построения UI. Show — в CallAfter.
  m_notebook->Hide();
  m_notebook->SetBackgroundStyle(wxBG_STYLE_PAINT);
  m_notebook->Bind(wxEVT_ERASE_BACKGROUND, [](wxEraseEvent &) {});
  m_notebook->Bind(wxEVT_PAINT, [this](wxPaintEvent &evt) {
    wxPaintDC dc(static_cast<wxWindow *>(evt.GetEventObject()));
    wxColour bg = (m_isFullscreen && IsVideoPageActive())
                      ? wxColour(0, 0, 0)
                      : wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE);
    dc.SetBackground(wxBrush(bg));
    dc.Clear();
    // ГЛУШИМ нативную перерисовку страниц notebook,
    // чтобы в линукс не было рамки вокруг auinotebok
    // evt.Skip();
  });

  // -------------------------------
  // HEADER PANEL
  // -------------------------------
  wxPanel *headerPanel = new wxPanel(m_mainPanel, wxID_ANY);
  headerPanel->SetBackgroundStyle(wxBG_STYLE_PAINT);
  headerPanel->Bind(wxEVT_ERASE_BACKGROUND, [](wxEraseEvent &) {});
  headerPanel->Bind(wxEVT_PAINT, [](wxPaintEvent &evt) {
    wxPaintDC dc(static_cast<wxWindow *>(evt.GetEventObject()));
    dc.SetBackground(
        wxBrush(wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE)));
    dc.Clear();
  });

  auto *headerSizer = new wxBoxSizer(wxHORIZONTAL);

  auto makeButton = [&](const wxString &label, const wxString &svgName) {
    wxBitmapBundle icon = LoadSvgIcon(svgName, this);

#ifdef __WXMSW__
    wxToggleButton *btn = new wxToggleButton(
        headerPanel, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxBU_LEFT);
    if (icon.IsOk()) {
      btn->SetBitmap(icon);
      btn->SetToolTip(label);
    } else {
      btn->SetLabel(" " + label);
    }
#else
    wxToggleButton *btn =
        new wxToggleButton(headerPanel, wxID_ANY, " " + label,
                           wxDefaultPosition, wxDefaultSize, wxBU_LEFT);
    if (icon.IsOk())
      btn->SetBitmap(icon, wxLEFT);
#endif

    return btn;
  };

  m_btnPlaylists = makeButton(_U("Playlists"), "playlists");
  m_btnChannels = makeButton(_U("Channels"), "channels");
  m_btnFavorites = makeButton(_U("Favorites (Live)"), "favorites");
  m_btnVideo = makeButton(_U("Video"), "video");
  m_btnEpg = makeButton(_U("Program"), "program");
  m_btnMovies = makeButton(_U("Movies"), "movies");
  m_btnMovies->Hide();
  m_btnSeries = makeButton(_U("Series"), "series");
  m_btnSeries->Hide();
  wxBitmapBundle menuIcon = LoadSvgIcon("menu", this);

#ifdef __WXMSW__
  wxButton *btnMenu = new wxButton(headerPanel, wxID_ANY, "");
  if (menuIcon.IsOk()) {
    btnMenu->SetBitmap(menuIcon);
    btnMenu->SetToolTip(_U("Menu"));
  } else {
    btnMenu->SetLabel(" " + _U("Menu"));
  }
#else
  wxButton *btnMenu =
      new wxButton(headerPanel, wxID_ANY, wxString::FromUTF8(" ") + _U("Menu"));
  if (menuIcon.IsOk())
    btnMenu->SetBitmap(menuIcon, wxLEFT);
#endif

  headerSizer->Add(m_btnChannels, 0, wxALL, FromDIP(6));
  headerSizer->Add(m_btnFavorites, 0, wxALL, FromDIP(6));
  headerSizer->Add(m_btnMovies, 0, wxALL, FromDIP(6));
  headerSizer->Add(m_btnSeries, 0, wxALL, FromDIP(6));
  headerSizer->Add(m_btnVideo, 0, wxALL, FromDIP(6));
  headerSizer->AddStretchSpacer(1);
  headerSizer->Add(m_btnPlaylists, 0, wxALL, FromDIP(6));
  headerSizer->Add(m_btnEpg, 0, wxALL, FromDIP(6));
  headerSizer->Add(btnMenu, 0, wxALL, FromDIP(6));

  headerPanel->SetSizer(headerSizer);

  // -------------------------------
  // PLAYLIST PAGE
  // -------------------------------
  createPlaylistPanel();
  m_notebook->AddPage(m_playlistPanel, "");

  // -------------------------------
  // CHANNELS PAGE
  // -------------------------------
  m_channelsPage = new wxPanel(m_notebook, wxID_ANY);
  m_notebook->AddPage(m_channelsPage, "Channels");
  m_channelsPageIdx = m_notebook->FindPage(m_channelsPage);
  createChannelsView();

  // -------------------------------
  // FAVORITES PAGE
  // -------------------------------
  m_favoritesPanel = new wxPanel(m_notebook, wxID_ANY);
  m_notebook->AddPage(m_favoritesPanel, "Favorites");
  m_favoritesPageIdx = m_notebook->FindPage(m_favoritesPanel);
  createFavoritesUI();

  // -------------------------------
  // VIDEO PAGE
  // -------------------------------
  m_videoPanel = new VideoPanel(m_notebook);
  m_videoPanel->SetUIElementsToHide(headerPanel, m_gaugeTop);
  m_videoPanel->m_onRequestTabSwitch = [this](int index) {
    if (m_ignoreNotebookEvents.load()) return;
    m_ignoreNotebookEvents.store(true);
    m_notebook->SetSelection(index);
    CallAfter([this, index]() {
      HandleActivePageChanged(index);
      m_ignoreNotebookEvents.store(false);
    });
  };

  m_notebook->AddPage(m_videoPanel, "Video");
  m_videoPageIdx = m_notebook->FindPage(m_videoPanel);
  LOG_DEBUG("MainFrame: added Video page; m_videoPageIdx=%d (m_videoPanel=%p)",
            m_videoPageIdx, (void *)m_videoPanel);

  auto *cfg = getConfigManager();
  std::vector<std::string> recentRaw = cfg->getRecentFiles();

  std::vector<wxString> recentWx;
  recentWx.reserve(recentRaw.size());
  for (auto &s : recentRaw)
    recentWx.push_back(wxString::FromUTF8(s));

  m_videoPanel->SetRecentFiles(recentWx);

  m_videoPanel->m_onPlayerState = [this](const wxString &state) {
    if (!GetStatusBar() || !IsVideoPageActive())
      return;

    SetStatusText(state, 0);
  };

  m_videoPanel->SetMediaPosCallback(
      [this](const std::string &mediaKey, double pos, double dur, bool flush) {
        OnPlaybackProgress(mediaKey, pos, dur, flush);
      });
  m_videoPanel->m_onPlaybackEnded = [this]() {
    // Копия: callback может добавить/удалить listener (защита от инвалидации
    // итераторов, если такое случится в будущем).
    auto listeners = m_onPlaybackEndedListeners;
    for (auto &kv : listeners) {
      if (kv.second)
        kv.second();
    }
  };
  m_videoPanel->m_onStreamInfo = [this](const wxString &info) {
    if (!GetStatusBar() || !IsVideoPageActive())
      return;

    SetStatusText(info, 1);
  };

  // -------------------------------
  // EPG SOURCES PANEL (EpgSourceManagerPanel)
  // -------------------------------
  // Создаётся лениво при первом открытии вкладки Program — см.
  // MainFrame::EnsureEpgSourcesPanel. До этого m_epgPageIdx = wxNOT_FOUND.

  // -------------------------------
  // HEADER BUTTONS bindings
  // -------------------------------
  m_btnPlaylists->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &) {
    if (m_videoPanel)
      m_videoPanel->SetTabActive(false);

    ToggleHeaderGroup(m_btnPlaylists);
    m_notebook->SetSelection(m_notebook->FindPage(m_playlistPanel));
    HighlightLoadedPlaylistInList();
  });

  m_btnChannels->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &) {
    if (m_loadedPlaylistIndex < 0) {
      wxMessageBox(_U("Please select a playlist first."), _U("Info"),
                   wxOK | wxICON_INFORMATION, this);
      m_btnChannels->SetValue(false);
      return;
    }

    if (m_playlistUpdated) {
      LogoCache::ClearPlaylist(m_loadedPlaylistName);
      m_playlistUpdated = false;
    }

    if (m_videoPanel)
      m_videoPanel->SetTabActive(false);

    ToggleHeaderGroup(m_btnChannels);
    m_notebook->SetSelection(m_channelsPageIdx);
  });

  m_btnFavorites->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &) {
    if (m_videoPanel)
      m_videoPanel->SetTabActive(false);

    ToggleHeaderGroup(m_btnFavorites);
    m_notebook->SetSelection(m_favoritesPageIdx);
  });

  m_btnVideo->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &) {
    ToggleHeaderGroup(m_btnVideo);
    m_notebook->SetSelection(m_videoPageIdx);
  });

  m_btnEpg->Bind(wxEVT_TOGGLEBUTTON, &MainFrame::OnEpgToggle, this);
  m_btnMovies->Bind(wxEVT_TOGGLEBUTTON, &MainFrame::OnMoviesToggle, this);
  m_btnSeries->Bind(wxEVT_TOGGLEBUTTON, &MainFrame::OnSeriesToggle, this);

  btnMenu->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { ShowMainMenu(); });

  Bind(wxEVT_ICONIZE, [this](wxIconizeEvent &) {
    if (m_videoPanel)
      m_videoPanel->SetTabActive(false);
  });

  Bind(wxEVT_MENU, &MainFrame::onSettings, this, ID_MENU_SETTINGS);
  Bind(wxEVT_MENU, &MainFrame::onAbout, this, ID_MENU_ABOUT);
  Bind(wxEVT_MENU, &MainFrame::onQuit, this, ID_MENU_EXIT);

  // -------------------------------
  // SAVE VIEW MODE ON SWITCH (CHANNELS)
  // -------------------------------
  Bind(
      wxEVT_TOOL,
      [this](wxCommandEvent &evt) {
        bool isGrid = (evt.GetId() == ID_VIEW_GRID);
        m_startInGrid = isGrid;

        if (isGrid) {
          TeardownListResources();
          InitializeGridResources();
          if (m_channelViewBook)
            m_channelViewBook->ChangeSelection(1);
        } else {
          TeardownGridResources();
          InitializeListResources();
          if (m_channelViewBook)
            m_channelViewBook->ChangeSelection(0);
        }

        if (m_viewToolBar) {
          m_viewToolBar->ToggleTool(ID_VIEW_GRID, isGrid);
          m_viewToolBar->ToggleTool(ID_VIEW_LIST, !isGrid);
        }

        CallAfter([this, isGrid]() {
          if (isGrid) {
            if (m_channelCards) {
              m_channelCards->RefreshCards();
              m_channelCards->SetFocusIgnoringChildren();
            }
          } else {
            if (m_channelList) {
              m_channelList->SetFocusFromKbd();
            }
          }
          UpdateFilterPanelVisibility();
        });

        evt.Skip();
      },
      ID_VIEW_LIST, ID_VIEW_GRID);


  // -------------------------------
  // FAVORITES VIEW SWITCH
  // -------------------------------
  Bind(
      wxEVT_TOOL,
      [this](wxCommandEvent &evt) {
        bool isGrid = (evt.GetId() == ID_FAV_VIEW_GRID);
        m_startInGrid = isGrid;

        if (m_favViewBook)
          m_favViewBook->ChangeSelection(isGrid ? 1 : 0);

        if (isGrid) {
          TeardownListResources();
          InitializeGridResources();
        } else {
          TeardownGridResources();
          InitializeListResources();
        }

        if (m_favToolBar) {
          m_favToolBar->ToggleTool(ID_FAV_VIEW_GRID, isGrid);
          m_favToolBar->ToggleTool(ID_FAV_VIEW_LIST, !isGrid);
        }

        CallAfter([this]() { refreshFavorites(); });

        evt.Skip();
      },
      ID_FAV_VIEW_LIST, ID_FAV_VIEW_GRID);

  // -------------------------------
  // FINAL LAYOUT
  // -------------------------------
  m_mainSizerHeaderItem =
      mainSizer->Add(headerPanel, 0, wxEXPAND | wxALL, FromDIP(0));
  m_mainSizerNotebookItem =
      mainSizer->Add(m_notebook, 1, wxEXPAND | wxALL, FromDIP(0));
  m_mainSizerGaugeItem = mainSizer->Add(
      m_gaugeTop, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(6));
  m_mainPanel->SetSizer(mainSizer);

  // Добавляем панель в sizer самого фрейма
  wxBoxSizer *frameSizer = new wxBoxSizer(wxVERTICAL);
  frameSizer->Add(m_mainPanel, 1, wxEXPAND | wxALL, FromDIP(0));

  // Добавляем тонкую горизонтальную линию между контентом и статусбаром
  statusLine = new wxStaticLine(this, wxID_ANY, wxDefaultPosition,
                                wxDefaultSize, wxLI_HORIZONTAL);
  frameSizer->Add(statusLine, 0, wxEXPAND);

  SetSizer(frameSizer);
  Layout(); // Принудительно пересчитать размеры

  ToggleHeaderGroup(m_btnPlaylists);

  CallAfter([this]() {
    m_notebook->ChangeSelection(m_notebook->FindPage(m_playlistPanel));

    ToggleHeaderGroup(m_btnPlaylists);
    RestoreLastOpenedPlaylist();

    // Show after hide in constructor
    m_notebook->Show();

    // После Show() страница отрисовалась — только тогда GetClientSize()
    // вернёт правильный размер для настройки сплита.
    wxTheApp->CallAfter([this]() {
      auto *cfg = getConfigManager();
      bool userAdjusted = false;
      if (cfg) {
        userAdjusted = (cfg->getSetting("movies_split_user_adjusted", "false") == "true");
      }
      if (!userAdjusted && m_moviesSplitter) {
        int totalWidth = m_moviesSplitter->GetClientSize().GetWidth();
        if (totalWidth > 0)
          m_moviesSplitter->SetSashPosition(totalWidth * 2 / 3);
      }
    });

    CheckAndSuggestPlaylist();
  });

  LOG_DEBUG("MainFrame: pages indices: playlist=%d, channels=%d, "
            "favorites=%d, video=%d",
            m_notebook->FindPage(m_playlistPanel), m_channelsPageIdx,
            m_favoritesPageIdx, m_videoPageIdx);

  int videoIdxFound = m_notebook->FindPage(m_videoPanel);
  LOG_DEBUG("MainFrame: m_videoPageIdx=%d videoIdxFound=%d m_videoPanel=%p",
            m_videoPageIdx, videoIdxFound, (void *)m_videoPanel);
}

void MainFrame::EnsureEpgSourcesPanel() {
  if (m_epgSourcesPanelCreated)
    return;

  if (!m_notebook || !m_application) {
    LOG_ERROR("EnsureEpgSourcesPanel: notebook or application is null");
    return;
  }

  EPGManager *epgMgr = m_application->GetEPGManager();
  if (!epgMgr) {
    LOG_ERROR("EnsureEpgSourcesPanel: EPGManager is null");
    return;
  }

  LOG_DEBUG("EnsureEpgSourcesPanel: creating EpgSourceManagerPanel");

  m_epgAdminPanel = new EpgSourceManagerPanel(m_notebook, epgMgr, true);
  m_epgAdminPanel->SetMainFrame(this);
  m_notebook->AddPage(m_epgAdminPanel, "Program");
  m_epgPageIdx = m_notebook->FindPage(m_epgAdminPanel);
  m_epgSourcesPanelCreated = true;

  LOG_DEBUG("EnsureEpgSourcesPanel: page idx=%d", m_epgPageIdx);
}

void MainFrame::createStatusBar() {
  CreateStatusBar(2);
  int widths[] = {-2, -3}; // левое : правое = 2 : 3
  SetStatusWidths(2, widths);
  SetStatusText(_U("Ready"), 0);
  SetStatusText(_U("No playlist loaded"), 1);
}

void MainFrame::RestoreLastOpenedPlaylist() {
  auto *cfg = getConfigManager();
  auto *mgr = getPlaylistManager();
  if (!cfg || !mgr) return;

  std::string title = cfg->getSetting("last_opened_playlist", "");
  if (title.empty()) {
    SelectSavedVideoTab(m_notebook, m_videoPageIdx, cfg);
    return;
  }

  // Плейлисты уже в памяти (загружены при старте через loadPlaylists).
  // Просто ищем по названию — это строковое сравнение, без загрузки контента.
  Playlist *pl = mgr->findByTitle(title);
  if (!pl) {
    SelectSavedVideoTab(m_notebook, m_videoPageIdx, cfg);
    return;
  }

  size_t idx = 0;
  const auto &pls = mgr->getPlaylists();
  for (size_t i = 0; i < pls.size(); ++i) {
    if (pls[i].get() == pl) {
      idx = i;
      break;
    }
  }

  m_loadedPlaylistIndex = static_cast<int>(idx);
  m_loadedPlaylistName = title;
  m_selectedPlaylistIndex = static_cast<int>(idx);

  loadPlaylistChannels(pl->getChannels(),
                       wxString::FromUTF8(pl->getTitle()),
                       pl->getUniqueId());

  // Определяем целевую вкладку
  std::string savedTab = cfg->getSetting("last_active_tab", "channels");

  // Обеспечиваем создание Movies/Series страниц, если целевая вкладка
  // указывает на них (иначе m_moviesPageIdx == wxNOT_FOUND и вкладка
  // не будет найдена).
  if (savedTab == "movies" && !m_moviesPanelCreated) {
    EnsureMoviesPanel();
  }
  if (savedTab == "series" && m_seriesPageIdx == wxNOT_FOUND) {
    EnsureSeriesPanel();
  }

  // Восстанавливаем контекст Movies/Series при первом входе в эту сессию
  // для КАЖДОЙ панели независимо, а не только для стартовой вкладки.
  // Семантика «продолжить там, где закрыл» соблюдается даже если сейчас
  // открыт Channels: restore отработает при первом реальном входе на
  // вкладку. Панель, не созданная на старте, при клике создаётся в
  // OnMoviesToggle/OnSeriesToggle → EnsureXPanel, затем флаг отработает.
  //
  // pending выставляем ДО SetSelection: событие AUINOTEBOOK_PAGE_CHANGED
  // в некоторых версиях wx приходит синхронно, и флаг должен быть уже
  // установлен на этот момент.
  m_moviesRestorePending = true;
  m_seriesRestorePending = true;

  int targetTab = FallbackToFirstAvailableTab(
      DetermineActiveTabIndex(savedTab, true));

  m_notebook->SetSelection(targetTab);

  SetStatusText(wxString::Format("Playlist loaded: %s",
                                 wxString::FromUTF8(pl->getTitle())), 1);
}

void MainFrame::showPanel(wxWindow *child) {
  if (!child || !m_notebook)
    return;

  wxWindow *cur = child;
  while (cur && cur->GetParent() != m_notebook)
    cur = cur->GetParent();

  if (cur) {
    int idx = m_notebook->FindPage(cur);
    if (idx != wxNOT_FOUND) {
      m_notebook->SetSelection(idx);
    }
  }

  Layout();
}

uint64_t MainFrame::InvalidateShowPanelToken() { return ++m_showPanelToken; }

int MainFrame::GetHeaderRowHeight() const {
  if (m_viewToolBar) {
    const int h = m_viewToolBar->GetBestSize().GetHeight();
    if (h > 0)
      return h;
  }
  return FromDIP(28);
}

int MainFrame::DetermineActiveTabIndex(const std::string &tab,
                                       bool playlistFound) const {
  if (!playlistFound) return m_notebook->FindPage(m_playlistPanel);

  if (tab == "channels" && m_channelsPageIdx != wxNOT_FOUND) return m_channelsPageIdx;
  if (tab == "favorites" && m_favoritesPageIdx != wxNOT_FOUND) return m_favoritesPageIdx;
  if (tab == "video" && m_videoPageIdx != wxNOT_FOUND) return m_videoPageIdx;
  if (tab == "movies" && m_moviesPageIdx != wxNOT_FOUND) return m_moviesPageIdx;
  if (tab == "series" && m_seriesPageIdx != wxNOT_FOUND) return m_seriesPageIdx;
  if (tab == "epg" && m_epgPageIdx != wxNOT_FOUND) return m_epgPageIdx;

  return playlistFound ? m_channelsPageIdx : m_notebook->FindPage(m_playlistPanel);
}

int MainFrame::FallbackToFirstAvailableTab(int preferredTab) const {
  if (preferredTab == m_moviesPageIdx) {
    Playlist *pl = GetLoadedPlaylist();
    if (!pl || !pl->isXtream() || !pl->hasVod()) {
      return m_loadedPlaylistIndex >= 0 ? m_channelsPageIdx
                                        : m_notebook->FindPage(m_playlistPanel);
    }
  }
  if (preferredTab == m_seriesPageIdx) {
    Playlist *pl = GetLoadedPlaylist();
    if (!pl || !pl->isXtream() || !pl->hasSeries()) {
      return m_loadedPlaylistIndex >= 0 ? m_channelsPageIdx
                                        : m_notebook->FindPage(m_playlistPanel);
    }
  }
  return preferredTab;
}
