#include "MainFrame.h"

#include "Application.h"
#include "ConfigManager.h"
#include "LogControl.h"
#include "Playlist.h"
#include "PlaylistManager.h"
#include "Utils_Platform.h"
#include "Utils_UI.h"
#include "xtream/XtreamApiClient.h"
#include "xtream/XtreamDatabase.h"
#include "xtream/XtreamInfo.h"

#include <wx/activityindicator.h>
#include <wx/button.h>
#include <wx/choice.h>
#include <wx/clipbrd.h>
#include <wx/menu.h>
#include <wx/sizer.h>
#include <wx/splitter.h>
#include <wx/srchctrl.h>
#include <wx/stattext.h>
#include <wx/tglbtn.h>
#include <wx/weakref.h>

#include <atomic>
#include <algorithm>
#include <thread>
#include <unordered_set>

namespace {

constexpr double kResumeMinPositionSec = 10.0;

std::unordered_set<std::string>
LoadListSet(xtream::XtreamDatabase *db,
            xtream::XtreamDatabase::ListType type) {
  std::unordered_set<std::string> out;
  if (!db)
    return out;
  const auto v = db->GetList(type);
  out.reserve(v.size());
  for (const auto &k : v)
    out.insert(k);
  return out;
}

int64_t ParseVodMediaKey(const std::string &key) {
  if (key.size() <= 4 || key.compare(0, 4, "vod:") != 0)
    return 0;
  try {
    return std::stoll(key.substr(4));
  } catch (...) {
    return 0;
  }
}

// VOD: VodStream::year — std::string (из SAX: "2024"/"2024-05-01"/"").
// PosterItem::releaseYear — int. Пусто/невалид → 0 (не показывать).
int ParseYearToInt(const std::string &s) {
  if (s.empty())
    return 0;
  try {
    const int y = std::stoi(s);
    if (y > 0)
      return y;
  } catch (...) {
  }
  return 0;
}

} // namespace

void MainFrame::EnsureMoviesPanel() {
  if (m_moviesPanelCreated)
    return;
  if (!m_notebook)
    return;

  m_moviesPage = new wxPanel(m_notebook, wxID_ANY);

  auto *mainSizer = new wxBoxSizer(wxVERTICAL);

  // Line 1: заголовок + информация об аккаунте
  auto *titleSizer = new wxBoxSizer(wxHORIZONTAL);

  m_moviesHeader = new wxStaticText(m_moviesPage, wxID_ANY, _U("Movies"));
  {
    wxFont f = m_moviesHeader->GetFont();
    f.SetPointSize(12);
    f.SetWeight(wxFONTWEIGHT_BOLD);
    m_moviesHeader->SetFont(f);
  }
  titleSizer->Add(m_moviesHeader, 0, wxALIGN_CENTER_VERTICAL | wxLEFT,
                  FromDIP(8));

  m_moviesInfoLabel = new wxStaticText(m_moviesPage, wxID_ANY, "");
  {
    wxFont f = m_moviesInfoLabel->GetFont();
    f.SetPointSize(f.GetPointSize() - 1);
    m_moviesInfoLabel->SetFont(f);
  }
  titleSizer->Add(m_moviesInfoLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT,
                  FromDIP(8));
  titleSizer->AddStretchSpacer(1);

  titleSizer->SetMinSize(wxSize(-1, GetHeaderRowHeight()));
  mainSizer->Add(titleSizer, 0, wxEXPAND | wxTOP, FromDIP(8));

  // Line 2: фильтры + поиск + сортировка + refresh
  auto *filterSizer = new wxBoxSizer(wxHORIZONTAL);

  m_moviesCategoryChoice = new wxChoice(m_moviesPage, wxID_ANY);
  m_moviesCategoryChoice->Bind(wxEVT_CHOICE,
                               &MainFrame::OnMoviesCategoryChanged, this);
  filterSizer->Add(m_moviesCategoryChoice, 0,
                   wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(4));

  m_moviesModeAllBtn = new wxToggleButton(m_moviesPage, wxID_ANY, _U("All"));
  m_moviesModeFavBtn =
      new wxToggleButton(m_moviesPage, wxID_ANY,
                         wxString::FromUTF8("\xE2\x98\x85 ") + _U("Favorites"));
  m_moviesModeWatchBtn = new wxToggleButton(
      m_moviesPage, wxID_ANY,
      wxString::FromUTF8("\xF0\x9F\x94\x96 ") + _U("Watchlist"));

  m_moviesModeAllBtn->SetValue(true);
  m_moviesModeAllBtn->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &) {
    SetMoviesListMode(MoviesListMode::All);
  });
  m_moviesModeFavBtn->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &) {
    SetMoviesListMode(MoviesListMode::Favorites);
  });
  m_moviesModeWatchBtn->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &) {
    SetMoviesListMode(MoviesListMode::Watchlist);
  });

  filterSizer->Add(m_moviesModeAllBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(4));
  filterSizer->Add(m_moviesModeFavBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(4));
  filterSizer->Add(m_moviesModeWatchBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(8));

  m_moviesSearch = new wxSearchCtrl(m_moviesPage, wxID_ANY);
  m_moviesSearch->ShowCancelButton(true);
  m_moviesSearch->SetDescriptiveText(_U("Search movies"));
  m_moviesSearch->SetMinSize(wxSize(FromDIP(320), -1));
  m_moviesSearch->Bind(wxEVT_TEXT, &MainFrame::OnMoviesSearchChanged, this);
  filterSizer->Add(m_moviesSearch, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(8));

  m_moviesSearchDebounce.SetOwner(this);
  Bind(wxEVT_TIMER, &MainFrame::OnMoviesSearchDebounce, this,
       m_moviesSearchDebounce.GetId());

  m_moviesInfoDebounce.SetOwner(this);
  Bind(wxEVT_TIMER, &MainFrame::OnMoviesInfoDebounceTick, this,
       m_moviesInfoDebounce.GetId());

  m_moviesSortChoice = new wxChoice(m_moviesPage, wxID_ANY);
  m_moviesSortChoice->Append(_U("Default"));
  m_moviesSortChoice->Append(_U("Name A-Z"));
  m_moviesSortChoice->Append(_U("Name Z-A"));
  m_moviesSortChoice->Append(_U("Rating \xE2\x86\x93"));
  m_moviesSortChoice->SetSelection(0);
  m_moviesSortChoice->Bind(wxEVT_CHOICE, &MainFrame::OnMoviesSortChanged, this);
  filterSizer->Add(m_moviesSortChoice, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(8));

  filterSizer->AddStretchSpacer(1);

  m_moviesActivity = new wxActivityIndicator(m_moviesPage, wxID_ANY);
  m_moviesActivity->Hide();
  filterSizer->Add(m_moviesActivity, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(8));

  m_moviesRefreshBtn =
      new wxButton(m_moviesPage, wxID_ANY, _U("Refresh catalog"));
  m_moviesRefreshBtn->Bind(wxEVT_BUTTON, &MainFrame::OnMoviesRefreshCatalog,
                           this);
  filterSizer->Add(m_moviesRefreshBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(8));

  mainSizer->Add(filterSizer, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(8));

  auto *splitter =
      new wxSplitterWindow(m_moviesPage, wxID_ANY, wxDefaultPosition,
                           wxDefaultSize, wxSP_LIVE_UPDATE | wxSP_3D);
  splitter->SetMinimumPaneSize(FromDIP(200));
  m_moviesSplitter = splitter;

  m_moviesCards = new PosterCards(splitter);

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (pl && pl->isXtream())
    m_moviesCards->SetPlaylistName(pl->getTitle());

  m_moviesCards->SetLoadMoreCallback([this]() { LoadVodPage(false); });

  m_moviesCards->SetSelectCallback([this](const std::string &key, size_t idx) {
    OnMovieSelected(key, idx);
  });
  m_moviesCards->SetActivateCallback(
      [this](const std::string &key, size_t /*idx*/) {
        const int64_t id = ParseVodMediaKey(key);
        if (id > 0)
          OnPlayVod(id, /*fromBeginning=*/false);
      });
  m_moviesCards->SetFavoriteToggleCallback(
      [this](const std::string &mediaKey) {
        const int64_t id = ParseVodMediaKey(mediaKey);
        if (id <= 0)
          return;
        ToggleMovieInList(id, /*favorites=*/true);
        ReloadMoviesView();
      });

  m_moviesCards->SetWatchlistToggleCallback(
      [this](const std::string &mediaKey) {
        const int64_t id = ParseVodMediaKey(mediaKey);
        if (id <= 0)
          return;
        ToggleMovieInList(id, /*favorites=*/false);
        ReloadMoviesView();
      });

  m_moviesCards->SetContextCallback(
      [this](const std::string &mediaKey, const wxPoint &screenPos) {
        OnMoviesShowContextMenu(mediaKey, screenPos);
      });

  m_moviesInfo = new VodInfoMovies(splitter);
  m_moviesInfo->SetPlayCallback(
      [this](int64_t id, bool fromBeginning) {
        OnPlayVod(id, fromBeginning);
      });
  m_moviesInfo->SetPlayTrailerCallback(
      [this](const std::string &url, const std::string &title) {
        OnPlayMovieTrailer(url, title);
      });

  splitter->SplitVertically(m_moviesCards, m_moviesInfo);

  // --- Восстановление позиции сплиттера (по образу Channels/Favorites) ---
  auto *cfg = getConfigManager();
  bool userAdjustedMovies = false;
  if (cfg) {
    std::string val = cfg->getSetting("movies_split_user_adjusted", "false");
    userAdjustedMovies = (val == "true");
  }

  if (cfg && userAdjustedMovies) {
    int savedPos = cfg->getInt("movies_split_pos", -1);
    if (savedPos > 0) {
      splitter->SetSashPosition(savedPos);
    }
  }

  // Автокоррекция при ресайзе (если пользователь не трогал)
  splitter->Bind(wxEVT_SIZE, [splitter, cfg](wxSizeEvent &evt) {
    if (cfg) {
      bool userAdjusted =
          (cfg->getSetting("movies_split_user_adjusted", "false") == "true");
      if (!userAdjusted) {
        int totalWidth = splitter->GetClientSize().GetWidth();
        if (totalWidth > 0)
          splitter->SetSashPosition(totalWidth * 1 / 2);
      }
    }
    evt.Skip();
  });

  // Сохранение позиции при ручном изменении
  splitter->Bind(wxEVT_SPLITTER_SASH_POS_CHANGED, [cfg](wxSplitterEvent &evt) {
    if (cfg) {
      cfg->setInt("movies_split_pos", evt.GetSashPosition());
      cfg->setSetting("movies_split_user_adjusted", "true");
    }
    evt.Skip();
  });

  mainSizer->Add(splitter, 1, wxEXPAND | wxALL, FromDIP(4));

  m_moviesPage->SetSizer(mainSizer);
  m_moviesPage->Layout();

  m_notebook->AddPage(m_moviesPage, "");
  m_moviesPageIdx = m_notebook->FindPage(m_moviesPage);
  m_moviesPanelCreated = true;
}

void MainFrame::PopulateMoviesCategories() {
  if (!m_moviesCategoryChoice)
    return;

  m_moviesCategoryChoice->Clear();
  m_moviesCategoryIds.clear();

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  if (!db)
    return;

  m_moviesCategoryChoice->Append(_U("Recently Added"));
  m_moviesCategoryIds.push_back(kRecentlyAddedCategoryId);

  m_moviesCategoryChoice->Append(_U("All videos"));
  m_moviesCategoryIds.push_back(kAllCategoryId);

  const auto cats = db->GetCategories("vod");
  for (const auto &c : cats) {
    m_moviesCategoryIds.push_back(c.id);
    m_moviesCategoryChoice->Append(wxString::FromUTF8(c.name));
  }

  if (!m_moviesCategoryIds.empty())
    m_moviesCategoryChoice->SetSelection(0);

  UpdateMoviesInfoLabel();
}

void MainFrame::OnMoviesCategoryChanged(wxCommandEvent &) {
  const int sel = m_moviesCategoryChoice->GetSelection();
  if (sel < 0 || sel >= static_cast<int>(m_moviesCategoryIds.size()))
    return;

  m_currentVodCategoryId = m_moviesCategoryIds[sel];
  m_moviesInfo->Clear();
  LoadVodPage(true);
  m_moviesCards->SetScrollY(0);
}

void MainFrame::LoadVodPage(bool reset) {
  if (m_currentVodCategoryId == kRecentlyAddedCategoryId) {
    LoadMoviesRecentlyAdded();
    return;
  }
  if (m_vodLoading)
    return;
  if (m_currentVodCategoryId != kAllCategoryId && m_currentVodCategoryId <= 0)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  if (!db)
    return;

  if (reset) {
    m_lastVodStreamId = 0;
    m_moviesCards->SetItems({});
    m_moviesCards->SetPlaylistName(pl->getTitle());
    m_moviesInfo->Clear();
  }

  m_vodLoading = true;
  if (m_moviesActivity) {
    m_moviesActivity->Show();
    m_moviesActivity->Start();
  }

  constexpr int kPageSize = xtream::XtreamDatabase::kDefaultPageSize;
  std::vector<xtream::XtreamDatabase::VodStream> page;
  if (m_currentVodCategoryId == kAllCategoryId)
    page = db->GetAllVodPage(m_lastVodStreamId, kPageSize);
  else
    page = db->GetVodPage(m_currentVodCategoryId, m_lastVodStreamId, kPageSize);

  if (!page.empty())
    m_lastVodStreamId = page.back().streamId;

  const auto favSet = LoadListSet(
      db, xtream::XtreamDatabase::ListType::Favorites);
  const auto watchSet = LoadListSet(
      db, xtream::XtreamDatabase::ListType::Watchlist);

  std::vector<PosterItem> items;
  items.reserve(page.size());
  for (const auto &v : page) {
    PosterItem item;
    item.mediaKey = "vod:" + std::to_string(v.streamId);
    item.name = v.name;
    item.posterUrl = v.posterUrl;
    item.rating = v.rating;
    item.releaseYear = ParseYearToInt(v.year);
    item.added = v.added;
    item.isFavorite = favSet.count(item.mediaKey) > 0;
    item.isWatchlist = watchSet.count(item.mediaKey) > 0;
    items.push_back(std::move(item));
  }

  if (reset)
    m_moviesCards->SetItems(std::move(items));
  else
    m_moviesCards->AppendItems(items);
  ApplyMoviesSort();

  // Infinite-scroll gate: MUST run AFTER SetItems/AppendItems.
  // SetItems() resets m_lastFetchHadMore to false (new list = new state),
  // so calling SetHasMore before it would be wiped out immediately.
  // AppendItems() does not touch the flag, but placing the call after both
  // keeps the invariant "the flag always reflects the last fetch result"
  // independent of reset/append branch.
  const bool more = (page.size() >= static_cast<size_t>(kPageSize));
  m_moviesCards->SetHasMore(more);

  LOG_DEBUG("MainFrame::LoadVodPage: reset=%d cat=%d page=%zu lastId=%lld "
            "more=%d",
            reset ? 1 : 0, m_currentVodCategoryId, page.size(),
            static_cast<long long>(m_lastVodStreamId), more ? 1 : 0);

  if (reset) {
    m_moviesCards->SetEmptyMessage(m_moviesCards->GetMediaKey(0).empty()
                                       ? _U("Empty category")
                                       : wxString());
  }

  UpdateMoviesInfoLabel();

  // Total count for virtual grid + infinite scroll. DB COUNT(*) is exact
  // and cheap.
  if (db) {
    const int64_t total = (m_currentVodCategoryId == kAllCategoryId)
                              ? db->GetVodCountAll()
                              : db->GetVodCount(m_currentVodCategoryId);
    m_moviesCards->SetTotalCount(static_cast<size_t>(total));
  }

  m_vodLoading = false;
  if (m_moviesActivity) {
    m_moviesActivity->Stop();
    m_moviesActivity->Hide();
  }

  m_moviesPage->Layout();
}

void MainFrame::OnMovieSelected(const std::string &mediaKey, size_t /*index*/) {
  const int64_t streamId = ParseVodMediaKey(mediaKey);
  if (streamId <= 0)
    return;

  m_currentVodStreamId = streamId;

  // Cache hit — рендер из БД. false также при недоступной БД: дебаунс-тик
  // перепроверит guards и снимет pending.
  if (ShowVodInfoFromDb(streamId))
    return;

  // Info not cached: arm the debounce instead of fetching immediately.
  // Repeated clicks just overwrite pending and restart the timer —
  // one fetch for a whole burst of clicks.
  m_pendingVodStreamId = streamId;
  m_moviesInfoDebounce.StartOnce(200);
}

bool MainFrame::ShowVodInfoFromDb(int64_t streamId) {
  if (streamId <= 0)
    return false;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream() || !m_moviesInfo)
    return false;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return false;

  auto db = mgr->GetXtreamDbShared(*pl);
  if (!db)
    return false;

  const auto vod = db->GetVod(streamId);
  const std::string infoJson = db->GetVodInfo(streamId);
  const auto playback =
      db->GetPlaybackPosition("vod:" + std::to_string(streamId));

  m_moviesInfo->SetVod(vod, infoJson, pl->getTitle(), playback);
  return !infoJson.empty();
}

void MainFrame::OnMoviesInfoDebounceTick(wxTimerEvent &) {
  m_moviesInfoDebounce.Stop();

  // Элемент больше не текущий (переход, смена ПЛ, Reset) — pending неактуален.
  if (m_pendingVodStreamId == 0 ||
      m_pendingVodStreamId != m_currentVodStreamId) {
    m_pendingVodStreamId = 0;
    return;
  }
  const int64_t streamId = m_pendingVodStreamId;

  // Перепроверка кеша: infoJson мог заполниться, пока шёл таймер.
  if (ShowVodInfoFromDb(streamId)) {
    m_pendingVodStreamId = 0;
    return;
  }

  // Слот занят: pending остаётся, стартует по завершении текущего fetch'а
  // (флаш — в completion).
  if (m_activeVodFetchId != 0)
    return;

  m_moviesInfo->ShowStatusMessage(_U("Loading…"));
  m_pendingVodStreamId = 0;
  m_activeVodFetchId = streamId;
  StartVodInfoFetch(streamId);
}

void MainFrame::StartVodInfoFetch(int64_t streamId) {
  if (streamId <= 0)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto db = mgr->GetXtreamDbShared(*pl);
  // shared_ptr — survives PlaylistManager destruction (UAF fix).
  auto client = mgr->GetXtreamClientShared();
  if (!db || !client)
    return;

  const std::string plUuid = pl->getUniqueId();
  const Playlist plCopy = *pl;
  wxWeakRef<MainFrame> weakThis(this);

  std::thread([weakThis, db, client, plCopy, streamId, plUuid]() {
    std::atomic<bool> cancel{false};
    std::string info; // out-параметр; UI читает infoJson из БД
    const bool ok = client->FetchVodInfo(plCopy, streamId, *db, info, cancel);

    wxTheApp->CallAfter([weakThis, streamId, ok, plUuid]() {
      auto *self = weakThis.get();
      if (!self || self->IsBeingDeleted())
        return;

      // Снимаем busy ДО guard-проверок: иначе смена ПЛ между стартом
      // и завершением fetch'а оставит слот занятым навсегда.
      self->m_activeVodFetchId = 0;

      Playlist *cur = self->GetPlaylistByIndex(self->m_loadedPlaylistIndex);
      if (!cur || cur->getUniqueId() != plUuid)
        return;
      if (self->m_currentVodStreamId != streamId)
        return;

      if (ok) {
        self->ShowVodInfoFromDb(streamId); // затирает «Loading…»
      } else if (self->m_moviesInfo) {
        self->m_moviesInfo->ShowStatusMessage(
            _U("Failed to load info. Click (or press Space) on the "
               "selected item again to retry."));
      }

      // Флаш отложенного pending: клик во время fetch'а по ДРУГОМУ
      // элементу. Совпадение с только что завершённым streamId не
      // стартуем — результат уже на экране.
      if (self->m_pendingVodStreamId != 0 &&
          self->m_pendingVodStreamId != streamId &&
          self->m_pendingVodStreamId == self->m_currentVodStreamId) {
        const int64_t pending = self->m_pendingVodStreamId;
        self->m_pendingVodStreamId = 0;
        self->m_activeVodFetchId = pending;
        self->StartVodInfoFetch(pending);
      }
    });
  }).detach();
}

void MainFrame::OnPlayVod(int64_t streamId, bool fromBeginning) {
  if (streamId <= 0)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  auto *client = mgr->GetXtreamClient();
  if (!db || !client)
    return;

  const auto vod = db->GetVod(streamId);
  const std::string url = client->BuildVodUrl(*pl, streamId, vod.containerExt);
  if (url.empty())
    return;

  const std::string mediaKey = "vod:" + std::to_string(streamId);
  const auto savedPos = db->GetPlaybackPosition(mediaKey);

  double startPosition = 0.0;
  if (!fromBeginning && savedPos.hasPosition() && !savedPos.finished &&
      savedPos.position >= kResumeMinPositionSec) {
    int rewind = 15;
    if (auto *cfg = getConfigManager())
      rewind = cfg->getInt("xtream_resume_rewind_sec", 15);
    if (rewind < 5)
      rewind = 5;
    if (rewind > 30)
      rewind = 30;

    startPosition = savedPos.position - static_cast<double>(rewind);
    if (startPosition < 0.0)
      startPosition = 0.0;

    LOG_DEBUG("OnPlayVod: resume %s from %.1f (saved %.1f, rewind %d)",
              mediaKey.c_str(), startPosition, savedPos.position, rewind);
  }

  Channel ch;
  ch.setName(vod.name);
  ch.setUrl(url);
  ch.setLogo(vod.posterUrl);
  ch.setPlaylistName(pl->getTitle());
  ch.setMediaType(MediaType::Vod);
  ch.setStreamId(streamId);

  ClearPlaybackPosition();

  // Устанавливаем источник для возврата при остановке
  if (m_videoPanel && m_moviesPageIdx != wxNOT_FOUND) {
    m_videoPanel->m_playbackSource = m_moviesPage;
  }

  // любой старт playback помечает VodInfo как устаревший.
  m_playedFromList = true;
  m_playedFromListId = streamId;
  // playing id = играющий, а не выделенный: SaveXtreamContext пишет
  // last_playing_vod_id из m_currentVodStreamId, а OnMovieSelected ставит
  // его по клику. Play из контекстного меню минует выделение.
  m_currentVodStreamId = streamId;

  PlayChannel(ch, startPosition);
}

void MainFrame::OnPlayMovieTrailer(const std::string &url,
                                   const std::string &title) {
  if (url.empty() || !m_videoPanel)
    return;

  Channel ch;
  ch.setName(title.empty() ? std::string(_U("Trailer").utf8_str().data())
                           : title);
  ch.setUrl(url);
  if (Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex))
    ch.setPlaylistName(pl->getTitle());
  ch.setMediaType(MediaType::Vod);
  ch.setStreamId(0); // признак трейлера — Vod без streamId

  // Источник — страница Movies, иначе Stop из трейлера не вернёт на вкладку.
  if (m_moviesPageIdx != wxNOT_FOUND && m_moviesPage)
    m_videoPanel->m_playbackSource = m_moviesPage;

  // mediaKey пустой — позиция трейлера не сохраняется.
  PlayChannel(ch, 0.0, std::string());
}

void MainFrame::OnMoviesToggle(wxCommandEvent &) {
  if (!m_btnMovies || !m_btnMovies->IsShown())
    return;

  EnsureMoviesPanel();

  if (m_videoPanel)
    m_videoPanel->SetTabActive(false);

  ToggleHeaderGroup(m_btnMovies);

  if (m_moviesPageIdx != wxNOT_FOUND)
    m_notebook->SetSelection(m_moviesPageIdx);
}

void MainFrame::HandleMoviesPageChanged(int sel) {
  if (m_moviesPageIdx == wxNOT_FOUND || sel != m_moviesPageIdx)
    return;
  if (!m_moviesPanelCreated)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream() || !pl->hasVod()) {
    // Сюда попадаем только программно: возврат из видео через
    // m_playbackSource -> SetSelection, либо вход до скрытия кнопки.
    // На Channels НЕ уводим: пользователь только что запускал видео.
    // Radio не трогаем: ToggleHeaderGroup(sel) в конце
    // HandleActivePageChanged выставит кнопку по текущей вкладке.
    // Флаг сбрасываем вручную: ResetMoviesState() его не трогает, а блок
    // playlistChanged не выполнялся, если каталог упал на ТОМ ЖЕ
    // плейлисте. Иначе после возврата каталога сработал бы stale-restore
    // из persisted last_movies_* (данные прошлой сессии).
    m_moviesRestorePending = false;
    ResetMoviesState();
    // Порядок важен: ResetMoviesState() ставит SetEmptyMessage(wxString())
    // — наш текст строго ПОСЛЕ него.
    if (m_moviesCards)
      m_moviesCards->SetEmptyMessage(_U("No movies"));
    return;
  }

  if (m_moviesRestorePending) {
    RestoreMoviesContext();
    m_moviesRestorePending = false;
  }

  if (!m_moviesCards || !m_moviesCards->GetMediaKey(0).empty()) {
    // playback был → VodInfo устарел (resume мог измениться).
    if (m_playedFromList && m_moviesInfo) {
      m_playedFromList = false;
      const int64_t sid = m_playedFromListId;
      m_playedFromListId = 0;
      if (sid > 0) {
        m_currentVodStreamId = sid;
        if (!ShowVodInfoFromDb(sid)) {
          // Cache-miss: армим дебаунс, как в OnMovieSelected.
          m_pendingVodStreamId = sid;
          m_moviesInfoDebounce.StartOnce(200);
        }
      }
    }
    if (m_moviesCards)
      CallAfter([this]() { ConsumeMoviesFocusRestore(); });
    return;
  }

  // one-shot auto-refresh. If the catalog has never been
  // downloaded (no "last_update_vod" meta), kick off a refresh once per
  // playlist session. User can retry manually via "Refresh catalog".
  if (!m_moviesAutoRefreshStarted) {
    auto *mgr = getPlaylistManager();
    if (mgr) {
      auto *db = mgr->GetXtreamDb(*pl);
      if (db && db->GetMeta("last_update_vod").empty()) {
        m_moviesAutoRefreshStarted = true;
        wxCommandEvent dummy;
        OnMoviesRefreshCatalog(dummy);
        return; // callback handles categories + page load
      }
    }
  }

  // Catalog previously downloaded (or auto-refresh already attempted).
  // Show what's in the DB; empty categories show "Empty category" via
  // LoadVodPage.
  PopulateMoviesCategories();
  if (!m_moviesCategoryIds.empty()) {
    const bool keep = std::find(m_moviesCategoryIds.begin(),
                                m_moviesCategoryIds.end(),
                                m_currentVodCategoryId) !=
                      m_moviesCategoryIds.end();
    if (!keep)
      m_currentVodCategoryId = m_moviesCategoryIds[0];
    for (size_t i = 0; i < m_moviesCategoryIds.size(); ++i)
      if (m_moviesCategoryIds[i] == m_currentVodCategoryId) {
        if (m_moviesCategoryChoice)
          m_moviesCategoryChoice->SetSelection(static_cast<int>(i));
        break;
      }
    LoadVodPage(true);
    CallAfter([this]() {
      if (m_moviesCards)
        ConsumeMoviesFocusRestore();
    });
  }
}

void MainFrame::ResetMoviesState() {
  m_moviesFocusRestoreKey.clear();
  ++m_loadMoreGen; // обрываем цепочку (cache clear / смена ПЛ)
  m_moviesAutoRefreshStarted = false;
  if (m_moviesInfo)
    m_moviesInfo->Clear();
  if (m_moviesCards) {
    m_moviesCards->SetItems({});
    m_moviesCards->SetPlaylistName("");
    m_moviesCards->SetEmptyMessage(wxString());
  }
  if (m_moviesCategoryChoice)
    m_moviesCategoryChoice->Clear();

  if (m_moviesSearch) {
    m_moviesSearch->ChangeValue("");
    m_moviesSearch->Enable(true);
  }
  m_moviesSearchDebounce.Stop();
  m_moviesSearchQuery.clear();

  if (m_moviesSortChoice) {
    m_moviesSortChoice->SetSelection(0);
    m_moviesSortChoice->Enable(true);
  }
  m_moviesSortMode = MoviesSortMode::Default;

  if (m_moviesModeAllBtn) {
    m_moviesModeAllBtn->SetValue(true);
    m_moviesModeAllBtn->Enable(true);
    m_moviesModeFavBtn->SetValue(false);
    m_moviesModeFavBtn->Enable(true);
    m_moviesModeWatchBtn->SetValue(false);
    m_moviesModeWatchBtn->Enable(true);
  }
  m_moviesListMode = MoviesListMode::All;

  if (m_moviesActivity) {
    m_moviesActivity->Stop();
    m_moviesActivity->Hide();
  }
  if (m_moviesRefreshBtn)
    m_moviesRefreshBtn->Enable(true);
  if (m_moviesCards)
    m_moviesCards->SetTotalCount(0);

  m_moviesRefreshing = false;
  m_playedFromList = false;
  m_playedFromListId = 0;

  m_moviesCategoryIds.clear();
  m_currentVodCategoryId = 0;
  m_lastVodStreamId = 0;
  m_currentVodStreamId = 0;
  m_vodLoading = false;

  // Debounced info fetch: остановить таймер и очистить pending/slot.
  m_moviesInfoDebounce.Stop();
  m_pendingVodStreamId = 0;
  m_activeVodFetchId = 0;

  if (m_moviesHeader)
    m_moviesHeader->SetLabel(_U("Movies"));
  if (m_moviesInfoLabel)
    m_moviesInfoLabel->SetLabel("");
}

void MainFrame::UpdateMoviesTabVisibility() {
  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  const bool show = pl && pl->isXtream() && pl->hasVod();
  // Видимость синхронизируем ВСЕГДА, в обе стороны: иначе плейлист,
  // получивший VOD во время playback, оставил бы кнопку скрытой, а
  // ленивая коррекция недостижима (скрытой кнопкой не попасть на вкладку).
  if (m_btnMovies) {
    m_btnMovies->Show(show);
    if (wxWindow *parent = m_btnMovies->GetParent())
      parent->Layout();
  }
  if (!show) {
    // Активный playback: вкладку не переключаем, панель не сбрасываем —
    // пользователя нельзя выкидывать с Video. Коррекция — при следующем
    // заходе (HandleMoviesPageChanged) или на любом спокойном вызове.
    // IsIdle() не годится: после первого Stop/Error навсегда false.
    if (m_videoPanel && m_videoPanel->IsPlaybackActive())
      return;
    if (m_btnMovies && m_btnMovies->GetValue()) {
      ToggleHeaderGroup(m_btnChannels);
      if (m_channelsPageIdx != wxNOT_FOUND)
        m_notebook->SetSelection(m_channelsPageIdx);
    }
    if (m_moviesPanelCreated)
      ResetMoviesState();
  }
}

void MainFrame::OnMoviesRefreshCatalog(wxCommandEvent &) {
  if (m_moviesRefreshing)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  const std::string plUuid = pl->getUniqueId();

  m_moviesRefreshing = true;
  if (m_moviesRefreshBtn)
    m_moviesRefreshBtn->Disable();
  if (m_moviesActivity) {
    m_moviesActivity->Show();
    m_moviesActivity->Start();
  }

  // Stage 8.4: placeholder for the empty-cards case (first-time auto-refresh
  // or manual refresh before any data). If cards already present — leave
  // them as-is, no flicker.
  const bool hadCards = m_moviesCards && !m_moviesCards->GetMediaKey(0).empty();
  if (!hadCards && m_moviesCards)
    m_moviesCards->SetEmptyMessage(_U("Loading catalog…"));

  wxWeakRef<MainFrame> weakThis(this);
  const bool started = mgr->RefreshCatalogAsync(
      plUuid, /*mask=*/2,
      [weakThis, plUuid, hadCards](const std::string &uuid, int okMask,
                                   const PlaylistManager::LiveRefreshResult &) {
        auto *s = weakThis.get();
        if (!s || s->IsBeingDeleted())
          return;
        Playlist *cur = s->GetPlaylistByIndex(s->m_loadedPlaylistIndex);
        if (!cur || cur->getUniqueId() != uuid)
          return;

        s->m_moviesRefreshing = false;
        if (s->m_moviesRefreshBtn)
          s->m_moviesRefreshBtn->Enable(true);
        if (s->m_moviesActivity) {
          s->m_moviesActivity->Stop();
          s->m_moviesActivity->Hide();
        }

        if (okMask != 2) {
          s->SetStatusText(_U("Movies: catalog refresh failed."), 0);
          // Stage 8.4: error placeholder only when there were no cards
          // (otherwise user still sees previous data — silent fail).
          if (!hadCards && s->m_moviesCards)
            s->m_moviesCards->SetEmptyMessage(_U(
                "Failed to load catalog. Use \"Refresh catalog\" to retry."));
          return;
        }

        s->SetStatusText(_U("Movies: catalog refreshed."), 0);
        s->PopulateMoviesCategories();
        if (!s->m_moviesCategoryIds.empty()) {
          const bool keep = std::find(s->m_moviesCategoryIds.begin(),
                                      s->m_moviesCategoryIds.end(),
                                      s->m_currentVodCategoryId) !=
                            s->m_moviesCategoryIds.end();
          if (!keep)
            s->m_currentVodCategoryId = s->m_moviesCategoryIds[0];
          for (size_t i = 0; i < s->m_moviesCategoryIds.size(); ++i)
            if (s->m_moviesCategoryIds[i] == s->m_currentVodCategoryId) {
              if (s->m_moviesCategoryChoice)
                s->m_moviesCategoryChoice->SetSelection(static_cast<int>(i));
              break;
            }
          // LoadVodPage(true) стирает info, LoadMoviesRecentlyAdded ещё и
          // обнуляет current — сохраняем и возвращаем показанный фильм.
          const int64_t infoId = s->m_currentVodStreamId;
          s->LoadVodPage(true);
          if (infoId > 0) {
            s->m_currentVodStreamId = infoId;
            if (!s->ShowVodInfoFromDb(infoId)) {
              s->m_pendingVodStreamId = infoId;
              s->m_moviesInfoDebounce.StartOnce(200);
            }
          }
          s->CallAfter([weak = wxWeakRef<MainFrame>(s)]() {
            auto *self = weak.get();
            if (self && !self->IsBeingDeleted())
              self->ConsumeMoviesFocusRestore();
          });
        }
      });

  if (!started) {
    // Слот занят (идёт авто-refresh того же ПЛ) — честный статус, дубля нет.
    m_moviesRefreshing = false;
    if (m_moviesRefreshBtn)
      m_moviesRefreshBtn->Enable(true);
    if (m_moviesActivity) {
      m_moviesActivity->Stop();
      m_moviesActivity->Hide();
    }
    if (!hadCards && m_moviesCards)
      m_moviesCards->SetEmptyMessage(wxString());
    SetStatusText(_U("Movies: catalog update already in progress."), 0);
  }
}

void MainFrame::SetMoviesListMode(MoviesListMode mode) {
  m_moviesListMode = mode;

  if (m_moviesModeAllBtn) {
    m_moviesModeAllBtn->SetValue(mode == MoviesListMode::All);
    m_moviesModeFavBtn->SetValue(mode == MoviesListMode::Favorites);
    m_moviesModeWatchBtn->SetValue(mode == MoviesListMode::Watchlist);
    m_moviesModeAllBtn->Enable(true);
    m_moviesModeFavBtn->Enable(true);
    m_moviesModeWatchBtn->Enable(true);
  }

  if (m_moviesCategoryChoice)
    m_moviesCategoryChoice->Enable(mode == MoviesListMode::All);

  m_moviesInfo->Clear();
  m_currentVodStreamId = 0;

  switch (mode) {
  case MoviesListMode::All:
    m_lastVodStreamId = 0;
    if (!m_moviesCategoryIds.empty() &&
        std::find(m_moviesCategoryIds.begin(), m_moviesCategoryIds.end(),
                  m_currentVodCategoryId) == m_moviesCategoryIds.end()) {
      m_currentVodCategoryId = m_moviesCategoryIds[0];
    }
    LoadVodPage(true);
    break;
  case MoviesListMode::Favorites:
    LoadMoviesFavorites();
    break;
  case MoviesListMode::Watchlist:
    LoadMoviesWatchlist();
    break;
  }
}

void MainFrame::LoadMoviesFavorites() {
  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  if (!db)
    return;

  const auto list =
      db->GetVodByList(xtream::XtreamDatabase::ListType::Favorites, 1000);

  const auto watchSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Watchlist);

  std::vector<PosterItem> items;
  items.reserve(list.size());
  for (const auto &v : list) {
    PosterItem item;
    item.mediaKey = "vod:" + std::to_string(v.streamId);
    item.name = v.name;
    item.posterUrl = v.posterUrl;
    item.rating = v.rating;
    item.releaseYear = ParseYearToInt(v.year);
    item.added = v.added;
    item.isFavorite = true;
    item.isWatchlist = watchSet.count(item.mediaKey) > 0;
    items.push_back(std::move(item));
  }

  m_moviesCards->SetItems(std::move(items));
  m_moviesCards->SetPlaylistName(pl->getTitle());
  ApplyMoviesSort();
  m_moviesCards->SetEmptyMessage(
      m_moviesCards->GetMediaKey(0).empty() ? _U("No favorites") : wxString());

  UpdateMoviesInfoLabel();

  m_moviesCards->SetTotalCount(m_moviesCards->GetChannels().size());

  m_moviesPage->Layout();
}

void MainFrame::LoadMoviesWatchlist() {
  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  if (!db)
    return;

  const auto list =
      db->GetVodByList(xtream::XtreamDatabase::ListType::Watchlist, 1000);

  const auto favSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Favorites);

  std::vector<PosterItem> items;
  items.reserve(list.size());
  for (const auto &v : list) {
    PosterItem item;
    item.mediaKey = "vod:" + std::to_string(v.streamId);
    item.name = v.name;
    item.posterUrl = v.posterUrl;
    item.rating = v.rating;
    item.releaseYear = ParseYearToInt(v.year);
    item.added = v.added;
    item.isFavorite = favSet.count(item.mediaKey) > 0;
    item.isWatchlist = true;
    items.push_back(std::move(item));
  }

  m_moviesCards->SetItems(std::move(items));
  m_moviesCards->SetPlaylistName(pl->getTitle());
  ApplyMoviesSort();
  m_moviesCards->SetEmptyMessage(m_moviesCards->GetMediaKey(0).empty()
                                     ? _U("Watchlist is empty")
                                     : wxString());

  UpdateMoviesInfoLabel();

  m_moviesCards->SetTotalCount(m_moviesCards->GetChannels().size());

  m_moviesPage->Layout();
}

void MainFrame::OnMoviesShowContextMenu(const std::string &mediaKey,
                                        const wxPoint &screenPos) {
  const int64_t streamId = ParseVodMediaKey(mediaKey);
  if (streamId <= 0)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  auto *client = mgr->GetXtreamClient();
  if (!db)
    return;

  const auto playback = db->GetPlaybackPosition(mediaKey);
  const bool hasResume =
      playback.hasPosition() && !playback.finished && playback.position >= 10.0;

  const bool isFav =
      db->IsInList(mediaKey, xtream::XtreamDatabase::ListType::Favorites);
  const bool isWatch =
      db->IsInList(mediaKey, xtream::XtreamDatabase::ListType::Watchlist);

  wxMenu menu;
  int idPlay = wxNewId();
  int idPlayFromBeginning = wxNewId();
  int idFavorite = wxNewId();
  int idWatchlist = wxNewId();
  int idInfo = wxNewId();
  int idCopyUrl = wxNewId();

  if (hasResume)
    menu.Append(idPlay, _U("Resume"));
  else
    menu.Append(idPlay, _U("Play"));

  if (hasResume)
    menu.Append(idPlayFromBeginning, _U("Play from beginning"));
  else
    menu.Append(idPlayFromBeginning, _U("Play from beginning"));

  menu.AppendSeparator();
  menu.Append(idFavorite,
              isFav ? _U("Remove from favorites") : _U("Add to favorites"));
  menu.Append(idWatchlist,
              isWatch ? _U("Remove from watchlist") : _U("Add to watchlist"));
  menu.AppendSeparator();
  menu.Append(idInfo, _U("Movie info"));
  menu.Append(idCopyUrl, _U("Copy URL"));

  menu.Bind(
      wxEVT_MENU,
      [this, streamId](wxCommandEvent &) { OnPlayVod(streamId, false); },
      idPlay);

  menu.Bind(
      wxEVT_MENU,
      [this, streamId](wxCommandEvent &) { OnPlayVod(streamId, true); },
      idPlayFromBeginning);

  menu.Bind(
      wxEVT_MENU,
      [this, streamId](wxCommandEvent &) {
        ToggleMovieInList(streamId, /*favorites=*/true);
        ReloadMoviesView();
      },
      idFavorite);

  menu.Bind(
      wxEVT_MENU,
      [this, streamId](wxCommandEvent &) {
        ToggleMovieInList(streamId, /*favorites=*/false);
        ReloadMoviesView();
      },
      idWatchlist);

  menu.Bind(
      wxEVT_MENU,
      [this, mediaKey](wxCommandEvent &) { OnMovieSelected(mediaKey, 0); },
      idInfo);

  menu.Bind(
      wxEVT_MENU,
      [pl, client, db, streamId](wxCommandEvent &) {
        if (!client)
          return;
        const auto vod = db->GetVod(streamId);
        const std::string url =
            client->BuildVodUrl(*pl, streamId, vod.containerExt);
        if (url.empty())
          return;
        if (wxTheClipboard->Open()) {
          wxTheClipboard->SetData(
              new wxTextDataObject(wxString::FromUTF8(url)));
          wxTheClipboard->Close();
        }
      },
      idCopyUrl);

  PopupMenu(&menu, ScreenToClient(screenPos));
}

void MainFrame::ToggleMovieInList(int64_t streamId, bool favorites) {
  if (streamId <= 0)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  if (!db)
    return;

  const std::string mediaKey = "vod:" + std::to_string(streamId);
  const auto lt = favorites ? xtream::XtreamDatabase::ListType::Favorites
                            : xtream::XtreamDatabase::ListType::Watchlist;

  const bool wasIn = db->IsInList(mediaKey, lt);
  if (wasIn)
    db->RemoveFromList(mediaKey, lt);
  else
    db->AddToList(mediaKey, lt);

  LOG_DEBUG("ToggleMovieInList: %s %s %s", mediaKey.c_str(),
            favorites ? "fav" : "watch", wasIn ? "removed" : "added");
}

void MainFrame::OnMoviesSearchChanged(wxCommandEvent &evt) {
  evt.Skip();
  m_moviesSearchDebounce.Stop();
  m_moviesSearchDebounce.StartOnce(300);
}

void MainFrame::OnMoviesSearchDebounce(wxTimerEvent &) {
  if (!m_moviesSearch)
    return;

  const wxString q = m_moviesSearch->GetValue().Trim();
  const std::string qLower = std::string(q.Lower().utf8_str().data());

  if (qLower == m_moviesSearchQuery)
    return;
  m_moviesSearchQuery = qLower;

  if (qLower.empty()) {
    if (m_moviesCategoryChoice)
      m_moviesCategoryChoice->Enable(m_moviesListMode == MoviesListMode::All);
    if (m_moviesModeAllBtn) {
      m_moviesModeAllBtn->Enable(true);
      m_moviesModeFavBtn->Enable(true);
      m_moviesModeWatchBtn->Enable(true);
    }
    SetMoviesListMode(m_moviesListMode);
  } else {
    ApplyMoviesSearch(qLower);
  }
}

void MainFrame::ApplyMoviesSearch(const std::string &queryLower) {
  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  if (!db)
    return;

  const auto list = db->SearchVod(queryLower, 200);

  const auto favSet = LoadListSet(
      db, xtream::XtreamDatabase::ListType::Favorites);
  const auto watchSet = LoadListSet(
      db, xtream::XtreamDatabase::ListType::Watchlist);

  std::vector<PosterItem> items;
  items.reserve(list.size());
  for (const auto &v : list) {
    PosterItem item;
    item.mediaKey = "vod:" + std::to_string(v.streamId);
    item.name = v.name;
    item.posterUrl = v.posterUrl;
    item.rating = v.rating;
    item.releaseYear = ParseYearToInt(v.year);
    item.added = v.added;
    item.isFavorite = favSet.count(item.mediaKey) > 0;
    item.isWatchlist = watchSet.count(item.mediaKey) > 0;
    items.push_back(std::move(item));
  }

  m_moviesCards->SetItems(std::move(items));
  m_moviesCards->SetPlaylistName(pl->getTitle());
  ApplyMoviesSort();
  m_moviesCards->SetEmptyMessage(
      m_moviesCards->GetMediaKey(0).empty() ? _U("Nothing found") : wxString());

  UpdateMoviesInfoLabel();

  m_moviesCards->SetTotalCount(m_moviesCards->GetChannels().size());

  if (m_moviesCategoryChoice)
    m_moviesCategoryChoice->Disable();
  if (m_moviesModeAllBtn) {
    m_moviesModeAllBtn->Disable();
    m_moviesModeFavBtn->Disable();
    m_moviesModeWatchBtn->Disable();
  }

  m_moviesInfo->Clear();
  m_currentVodStreamId = 0;

  m_moviesPage->Layout();
}

void MainFrame::LoadMoviesRecentlyAdded() {
  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  if (!db)
    return;

  const auto list = db->GetRecentlyAddedVod(100);

  const auto favSet = LoadListSet(
      db, xtream::XtreamDatabase::ListType::Favorites);
  const auto watchSet = LoadListSet(
      db, xtream::XtreamDatabase::ListType::Watchlist);

  std::vector<PosterItem> items;
  items.reserve(list.size());
  for (const auto &v : list) {
    PosterItem item;
    item.mediaKey = "vod:" + std::to_string(v.streamId);
    item.name = v.name;
    item.posterUrl = v.posterUrl;
    item.rating = v.rating;
    item.releaseYear = ParseYearToInt(v.year);
    item.added = v.added;
    item.isFavorite = favSet.count(item.mediaKey) > 0;
    item.isWatchlist = watchSet.count(item.mediaKey) > 0;
    items.push_back(std::move(item));
  }

  m_moviesCards->SetItems(std::move(items));
  m_moviesCards->SetPlaylistName(pl->getTitle());
  ApplyMoviesSort();
  m_moviesCards->SetEmptyMessage(
      m_moviesCards->GetMediaKey(0).empty() ? _U("No movies") : wxString());

  UpdateMoviesInfoLabel();

  // Flat list (no pagination): total = items.size().
  m_moviesCards->SetTotalCount(m_moviesCards->GetChannels().size());

  m_moviesInfo->Clear();
  m_currentVodStreamId = 0;
  m_lastVodStreamId = 0;

  m_moviesPage->Layout();
}

void MainFrame::ApplyMoviesSort() {
  if (!m_moviesCards)
    return;

  PosterCards::SortComparator cmp;
  switch (m_moviesSortMode) {
  case MoviesSortMode::Default:
    return;
  case MoviesSortMode::NameAsc:
    cmp = [](const PosterItem &a, const PosterItem &b) {
      return wxString::FromUTF8(a.name).CmpNoCase(wxString::FromUTF8(b.name)) <
             0;
    };
    break;
  case MoviesSortMode::NameDesc:
    cmp = [](const PosterItem &a, const PosterItem &b) {
      return wxString::FromUTF8(a.name).CmpNoCase(wxString::FromUTF8(b.name)) >
             0;
    };
    break;
  case MoviesSortMode::RatingDesc:
    cmp = [](const PosterItem &a, const PosterItem &b) {
      return a.rating > b.rating;
    };
    break;
  }

  m_moviesCards->SortItems(cmp);
}

void MainFrame::OnMoviesSortChanged(wxCommandEvent &evt) {
  const int sel = m_moviesSortChoice ? m_moviesSortChoice->GetSelection() : 0;
  switch (sel) {
  case 0:
    m_moviesSortMode = MoviesSortMode::Default;
    break;
  case 1:
    m_moviesSortMode = MoviesSortMode::NameAsc;
    break;
  case 2:
    m_moviesSortMode = MoviesSortMode::NameDesc;
    break;
  case 3:
    m_moviesSortMode = MoviesSortMode::RatingDesc;
    break;
  default:
    m_moviesSortMode = MoviesSortMode::Default;
    break;
  }

  if (m_moviesSortMode == MoviesSortMode::Default) {
    // Возврат к порядку из БД — перезагрузка текущего вида.
    if (m_moviesSearchQuery.empty()) {
      SetMoviesListMode(m_moviesListMode);
    } else {
      ApplyMoviesSearch(m_moviesSearchQuery);
    }
    return;
  }

  ApplyMoviesSort();
  evt.Skip();
}

void MainFrame::ReloadMoviesView() {
  if (!m_moviesCards)
    return;
  if (!m_moviesSearchQuery.empty())
    ApplyMoviesSearch(m_moviesSearchQuery);
  else
    SetMoviesListMode(m_moviesListMode);
}

void MainFrame::EnsureSeriesPanel() {
  if (m_seriesPanel)
    return;
  if (!m_notebook)
    return;

  m_seriesPage = new wxPanel(m_notebook, wxID_ANY);
  m_seriesPanel = new SeriesPanel(m_seriesPage, this);

  auto *sizer = new wxBoxSizer(wxVERTICAL);
  sizer->Add(m_seriesPanel, 1, wxEXPAND);
  m_seriesPage->SetSizer(sizer);
  m_seriesPage->Layout();

  m_seriesPageIdx = m_notebook->GetPageCount();

  m_notebook->AddPage(m_seriesPage, "");
  m_seriesPageIdx = m_notebook->FindPage(m_seriesPage);
}

void MainFrame::OnSeriesToggle(wxCommandEvent &) {
  if (!m_btnSeries || !m_btnSeries->IsShown())
    return;

  EnsureSeriesPanel();

  if (m_videoPanel)
    m_videoPanel->SetTabActive(false);

  ToggleHeaderGroup(m_btnSeries);

  if (m_seriesPageIdx != wxNOT_FOUND)
    m_notebook->SetSelection(m_seriesPageIdx);
}

void MainFrame::HandleSeriesPageChanged(int sel) {
  if (m_seriesPageIdx == wxNOT_FOUND || sel != m_seriesPageIdx)
    return;
  if (!m_seriesPanel)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream() || !pl->hasSeries()) {
    // Симметрично Movies: пустая панель, на Channels не уводим, radio не
    // трогаем. SeriesPanel::Reset() даёт пустое состояние без сообщения
    // (SetItems({}) + SetEmptyMessage(wxString())) — как при смене
    // плейлиста на live-only. Флаг сбрасываем вручную: Reset() его не
    // трогает, same-playlist путь не проходит через playlistChanged.
    m_seriesRestorePending = false;
    ResetSeriesState();
    return;
  }

  if (m_seriesRestorePending) {
    RestoreSeriesContext();
    m_seriesRestorePending = false;
  }

  m_seriesPanel->OnActivated();
  // Карточек ещё нет — ConsumePendingFocus не съест pending;
  // refresh-completion / auto-update вызовут её повторно.
  CallAfter([this]() {
    if (m_seriesPanel)
      m_seriesPanel->ConsumePendingFocus();
  });
}

void MainFrame::UpdateSeriesTabVisibility() {
  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  const bool show = pl && pl->isXtream() && pl->hasSeries();
  // Видимость — всегда (см. UpdateMoviesTabVisibility).
  if (m_btnSeries) {
    m_btnSeries->Show(show);
    if (wxWindow *parent = m_btnSeries->GetParent())
      parent->Layout();
  }
  if (!show) {
    // Активный playback: switch/reset откладываем (см. UpdateMoviesTabVisibility).
    if (m_videoPanel && m_videoPanel->IsPlaybackActive())
      return;
    if (m_btnSeries && m_btnSeries->GetValue()) {
      ToggleHeaderGroup(m_btnChannels);
      if (m_channelsPageIdx != wxNOT_FOUND)
        m_notebook->SetSelection(m_channelsPageIdx);
    }
    if (m_seriesPanel)
      ResetSeriesState();
  }
}

void MainFrame::ResetSeriesState() {
  if (m_seriesPanel)
    m_seriesPanel->Reset();
}

void MainFrame::OnXtreamCacheCleared() {
  const bool moviesVisible = m_moviesPanelCreated && m_notebook &&
                             m_moviesPageIdx != wxNOT_FOUND &&
                             m_notebook->GetSelection() == m_moviesPageIdx;

  const bool seriesVisible = m_seriesPanel && m_notebook &&
                             m_seriesPageIdx != wxNOT_FOUND &&
                             m_notebook->GetSelection() == m_seriesPageIdx;

  if (m_moviesPanelCreated) {
    ResetMoviesState();
    if (moviesVisible) {
      PopulateMoviesCategories();
      if (!m_moviesCategoryIds.empty()) {
        m_currentVodCategoryId = m_moviesCategoryIds[0];
        LoadVodPage(true);
      }
    }
  }

  if (m_seriesPanel) {
    ResetSeriesState();
    if (seriesVisible && m_seriesPanel) {
      m_seriesPanel->OnActivated();
    }
  }
}

void MainFrame::OnLiveRefreshCatalog(wxCommandEvent &) {
  if (m_liveRefreshing)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  m_liveRefreshing = true;
  SetStatusText(_U("Channels: loading live channels…"), 0);
  if (m_channelsInfoLabel)
    m_channelsInfoLabel->SetLabel(_U("Loading live channels…"));

  const std::string plUuid = pl->getUniqueId();
  wxWeakRef<MainFrame> weakThis(this);

  const bool started = mgr->RefreshCatalogAsync(
      plUuid, /*mask=*/1,
      [weakThis, plUuid](const std::string &uuid, int okMask,
                         const PlaylistManager::LiveRefreshResult &res) {
        auto *s = weakThis.get();
        if (!s || s->IsBeingDeleted())
          return;
        Playlist *cur = s->GetPlaylistByIndex(s->m_loadedPlaylistIndex);
        if (!cur || cur->getUniqueId() != uuid)
          return;

        s->m_liveRefreshing = false;

        if (okMask != 1 || res.code != ErrorCode::OK) {
          s->SetStatusText(_U("Channels: live refresh failed."), 0);
          if (s->m_channelsInfoLabel)
            s->m_channelsInfoLabel->SetLabel(
                _U("Failed to load live channels."));
          return;
        }

        if (res.channels.empty()) {
          s->SetStatusText(_U("No live channels (VOD-only provider)."), 0);
          if (s->m_channelsInfoLabel)
            s->m_channelsInfoLabel->SetLabel(
                _U("No live channels (VOD-only provider)"));
          cur->setChannels({});
          s->m_allChannels.clear();
          // Clear stale filter dropdowns (FillFilterChoices hides empty
          // group/country/language dropdowns).
          s->FillFilterChoices({});
          // Persist empty channels: lazy refresh already ran, so next
          // launch would not trigger it again (last_update_live is set)
          // and would restore stale channels from JSON.
          if (auto *mgrSave = s->getPlaylistManager())
            mgrSave->savePlaylist(cur);
          s->ApplyFiltersAndSort();
          return;
        }

        cur->setChannels(res.channels);
        s->loadPlaylistChannels(cur->getChannels(),
                                wxString::FromUTF8(cur->getTitle()), uuid);
        // Persist live channels to JSON so next launch shows them from
        // cache without waiting for lazy refresh (which would not trigger
        // because last_update_live is now set).
        if (auto *mgrSave = s->getPlaylistManager())
          mgrSave->savePlaylist(cur);
        s->SetStatusText(_U("Channels: live channels loaded."), 0);
      });

  if (!started) {
    // Слот занят (идёт авто-refresh того же ПЛ) — честный статус, дубля нет.
    m_liveRefreshing = false;
    SetStatusText(_U("Channels: catalog update already in progress."), 0);
    if (m_channelsInfoLabel)
      m_channelsInfoLabel->SetLabel(wxString());
  }
}

void MainFrame::TriggerLiveLazyRefreshIfNeeded() {
  if (m_liveRefreshing)
    return;
  if (!m_channelsPage || !m_channelsInfoLabel)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream())
    return;

  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;

  if (m_liveAutoRefreshStarted)
    return;

  auto *db = mgr->GetXtreamDb(*pl);
  if (!db)
    return;

  if (!db->GetMeta("last_update_live").empty())
    return;

  m_liveAutoRefreshStarted = true;
  wxCommandEvent dummy;
  OnLiveRefreshCatalog(dummy);
}

void MainFrame::OnXtreamCatalogAutoUpdated(const std::string &uuid, int mask) {
  if (IsBeingDeleted())
    return;
  Playlist *cur = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!cur || cur->getUniqueId() != uuid)
    return;

  if (mask & 1) {
    ReloadLiveChannelsFromDb();
  }
  if (mask & 2) {
    if (m_moviesPanelCreated) {
      PopulateMoviesCategories();
      if (!m_moviesCategoryIds.empty()) {
        const bool keep = std::find(m_moviesCategoryIds.begin(),
                                    m_moviesCategoryIds.end(),
                                    m_currentVodCategoryId) !=
                          m_moviesCategoryIds.end();
        if (!keep)
          m_currentVodCategoryId = m_moviesCategoryIds[0];
        // Синхронизация вне проверки активности: populate ставит
        // SetSelection(0), а следующий заход уйдёт в раннюю ветку.
        for (size_t i = 0; i < m_moviesCategoryIds.size(); ++i)
          if (m_moviesCategoryIds[i] == m_currentVodCategoryId) {
            if (m_moviesCategoryChoice)
              m_moviesCategoryChoice->SetSelection(static_cast<int>(i));
            break;
          }
        if (m_notebook && m_notebook->GetSelection() == m_moviesPageIdx) {
          const int64_t infoId = m_currentVodStreamId;
          LoadVodPage(true);
          if (infoId > 0) {
            m_currentVodStreamId = infoId;
            if (!ShowVodInfoFromDb(infoId)) {
              m_pendingVodStreamId = infoId;
              m_moviesInfoDebounce.StartOnce(200);
            }
          }
          CallAfter([this]() {
            if (m_moviesCards)
              ConsumeMoviesFocusRestore();
          });
        }
      }
    }
  }
  if (mask & 4) {
    if (m_seriesPanel && m_notebook &&
        m_notebook->GetSelection() == m_seriesPageIdx) {
      m_seriesPanel->OnActivated();
    }
    CallAfter([this]() {
      if (m_seriesPanel)
        m_seriesPanel->ConsumePendingFocus();
    });
  }
}

void MainFrame::ReloadLiveChannelsFromDb() {
  Playlist *cur = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!cur || !cur->isXtream())
    return;
  auto *mgr = getPlaylistManager();
  if (!mgr)
    return;
  xtream::XtreamDatabase *db = mgr->GetXtreamDb(*cur);
  if (!db)
    return;
  auto *client = mgr->GetXtreamClient();
  if (!client)
    return;

  auto streams = db->GetAllLiveStreams();
  if (streams.empty())
    return;

  const auto liveCats = db->GetCategories("live");
  std::unordered_map<int, std::string> liveCatName;
  liveCatName.reserve(liveCats.size());
  for (const auto &c : liveCats)
    liveCatName[c.id] = c.name;

  std::vector<Channel> channels;
  channels.reserve(streams.size());
  const std::string plTitle = cur->getTitle();
  const std::string plId = cur->getUniqueId();

  for (const auto &s : streams) {
    const std::string url =
        client->BuildLiveUrl(*cur, s.streamId, s.customSid);
    if (url.empty())
      continue;
    Channel ch;
    ch.setName(s.name);
    ch.setUrl(url);
    ch.setTvgId(s.epgChannelId);
    ch.setLogo(s.posterUrl);
    ch.setPlaylistName(plTitle);
    ch.setPlaylistId(plId);
    ch.setStreamId(s.streamId);
    ch.setMediaType(MediaType::Live);
    auto catIt = liveCatName.find(s.categoryId);
    if (catIt != liveCatName.end())
      ch.setGroupTitle(catIt->second);
    channels.push_back(std::move(ch));
  }

  cur->setChannels(std::move(channels));
  loadPlaylistChannels(cur->getChannels(), wxString::FromUTF8(plTitle), plId);
  SetStatusText(_U("Xtream: live channels updated."), 0);
}

wxString MainFrame::FormatAccountInfoShort(const Playlist *pl) {
  if (!pl || !pl->isXtream() || !pl->getXtreamMeta().hasUserInfo())
    return wxString();

  const auto ui = xtream::ParseUserInfo(pl->getXtreamMeta().userInfoJson);
  const wxString status = wxString::FromUTF8(xtream::HumanStatus(ui));

  wxString result;
  if (ui.isTrial)
    result = _U("Trial") + _U(" \xC2\xB7 ");
  result += status;

  if (ui.hasExpDate()) {
    result += _U(" \xC2\xB7 ");
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    if (xtream::IsExpiringSoon(ui.expDate, now, 3))
      result += wxString::FromUTF8("\xE2\x9A\xA0 ");
    result += wxString::Format(
        _U("Expires %s"),
        wxString::FromUTF8(xtream::FormatExpiryDate(ui.expDate)));
  } else {
    result += _U(" \xC2\xB7 ") + _U("Unlimited");
  }

  return result;
}

void MainFrame::UpdateMoviesInfoLabel() {
  if (!m_moviesInfoLabel)
    return;

  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || !pl->isXtream()) {
    m_moviesInfoLabel->SetLabel("");
    return;
  }

  const size_t count = m_moviesCards ? m_moviesCards->GetChannels().size() : 0;

  wxString view;
  if (!m_moviesSearchQuery.empty()) {
    view = wxString::Format(_U("Search \"%s\""),
                            wxString::FromUTF8(m_moviesSearchQuery));
  } else if (m_moviesListMode == MoviesListMode::Favorites) {
    view = _U("Favorites");
  } else if (m_moviesListMode == MoviesListMode::Watchlist) {
    view = _U("Watchlist");
  } else if (m_currentVodCategoryId == kRecentlyAddedCategoryId) {
    view = _U("Recently Added");
  } else if (m_currentVodCategoryId == kAllCategoryId) {
    view = _U("All videos");
  } else {
    int idx = -1;
    for (size_t i = 0; i < m_moviesCategoryIds.size(); ++i) {
      if (m_moviesCategoryIds[i] == m_currentVodCategoryId) {
        idx = static_cast<int>(i);
        break;
      }
    }
    if (idx >= 0 && m_moviesCategoryChoice &&
        idx < static_cast<int>(m_moviesCategoryChoice->GetCount()))
      view = m_moviesCategoryChoice->GetString(idx);
  }

  wxString info;
  if (!view.IsEmpty())
    info = wxString::Format(_U("%s (%zu)"), view, count);

  const wxString acc = FormatAccountInfoShort(pl);
  if (!acc.IsEmpty()) {
    if (!info.IsEmpty())
      info += _U(" \xC2\xB7 ");
    info += acc;
  }

  m_moviesInfoLabel->SetLabel(info);
  if (wxWindow *p = m_moviesInfoLabel->GetParent())
    p->Layout();
}

void MainFrame::ConsumeMoviesFocusRestore() {
  if (!m_moviesCards)
    return;
  if (m_moviesCards->GetMediaKey(0).empty())
    return; // данных ещё нет — ключ ждёт

  const std::string key = m_moviesFocusRestoreKey;
  m_moviesFocusRestoreKey.clear();
  if (key.empty()) {
    m_moviesCards->SetFocusIgnoringChildren();
    return;
  }

  const int64_t anchorId = ParseVodMediaKey(key);
  // Иной фильм уже выбран — restore-фокус неактуален (ДО фокуса).
  if (m_currentVodStreamId != 0 && m_currentVodStreamId != anchorId) {
    m_moviesCards->SetFocusIgnoringChildren();
    return;
  }
  if (m_moviesCards->FocusByMediaKey(key)) {
    // Restore-info мог не отработать (каталог был пуст).
    if (m_currentVodStreamId == 0) {
      m_currentVodStreamId = anchorId;
      if (!ShowVodInfoFromDb(anchorId)) {
        m_pendingVodStreamId = anchorId;
        m_moviesInfoDebounce.StartOnce(200);
      }
    }
    return;
  }

  auto *mgr = getPlaylistManager();
  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  auto *db = (mgr && pl) ? mgr->GetXtreamDb(*pl) : nullptr;
  if (!db || db->GetVod(anchorId).streamId == 0) {
    m_moviesCards->FocusFirst();
    return;
  }
  const std::string plUuid = pl->getUniqueId();
  CallAfter([weak = wxWeakRef<MainFrame>(this), key,
             gen = m_loadMoreGen, plUuid]() {
    auto *self = weak.get();
    if (!self || self->IsBeingDeleted() || gen != self->m_loadMoreGen)
      return;
    self->LoadMoreUntilKey(key, 200, plUuid);
  });
}

void MainFrame::LoadMoreUntilKey(const std::string &key, int stepsLeft,
                                 const std::string &plUuid) {
  if (!m_moviesCards)
    return;
  const int64_t anchorId = ParseVodMediaKey(key);
  if (m_currentVodStreamId != 0 && m_currentVodStreamId != anchorId)
    return; // пользователь выбрал другой фильм
  if (stepsLeft <= 0) {
    m_moviesCards->FocusFirst();
    return;
  }
  if (m_moviesCards->FocusByMediaKey(key))
    return;
  // Ранний выход — только здесь (см. Series-версию).
  if (anchorId > 0 && m_lastVodStreamId > anchorId) {
    m_moviesCards->FocusFirst();
    return;
  }
  if (m_moviesListMode != MoviesListMode::All || !m_moviesSearchQuery.empty() ||
      m_currentVodCategoryId == kRecentlyAddedCategoryId) {
    m_moviesCards->FocusFirst();
    return;
  }
  Playlist *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
  if (!pl || pl->getUniqueId() != plUuid)
    return;
  const size_t before = m_moviesCards->GetChannels().size();
  if (before == 0) {
    m_moviesCards->FocusFirst();
    return;
  }
  LoadVodPage(false);
  if (m_moviesCards->GetChannels().size() == before) {
    m_moviesCards->FocusFirst();
    return;
  }
  CallAfter([weak = wxWeakRef<MainFrame>(this), key, stepsLeft,
             gen = m_loadMoreGen, plUuid]() {
    auto *self = weak.get();
    if (!self || self->IsBeingDeleted() || gen != self->m_loadMoreGen)
      return;
    self->LoadMoreUntilKey(key, stepsLeft - 1, plUuid);
  });
}

void MainFrame::RestoreMoviesContext() {
  auto *cfg = getConfigManager();
  if (!cfg || !m_moviesCategoryChoice)
    return;

  // Сортировка ДО SetMoviesListMode: LoadMoviesFavorites/Watchlist зовут
  // ApplyMoviesSort() синхронно, а в этих режимах populate-путь не
  // выполняется — сортировка после режима потерялась бы.
  const int savedSort = cfg->getInt("last_movies_sort_mode", 0);
  if (savedSort >= 0 && savedSort <= 3) {
    m_moviesSortMode = static_cast<MoviesSortMode>(savedSort);
    if (m_moviesSortChoice)
      m_moviesSortChoice->SetSelection(savedSort);
  }

  const int savedMode = cfg->getInt("last_movies_list_mode", 0);
  if (savedMode >= 0 && savedMode <= 2)
    SetMoviesListMode(static_cast<MoviesListMode>(savedMode));

  // Категория ПОСЛЕ режима — намеренно, код не переставлять!
  // При рестарте m_moviesCategoryIds пуст, LoadVodPage внутри режима —
  // no-op (cat == 0), populate-путь хендлера не пропускается и дропдаун
  // наполняется. Перестановка до режима увела бы хендлер в раннюю ветку.
  m_currentVodCategoryId = cfg->getInt("last_movies_category_id", 0);

  // m_currentVodStreamId обязателен: тик дебаунса снимает pending при
  // m_pendingVodStreamId != m_currentVodStreamId, а ShowVodInfoFromDb
  // его не выставляет. SetMoviesListMode выше уже обнулил current.
  const std::string vodIdStr = cfg->getSetting("last_playing_vod_id", "0");
  int64_t savedVodId = 0;
  try {
    savedVodId = std::stoll(vodIdStr);
  } catch (...) {
  }
  if (savedVodId <= 0)
    return;
  m_moviesFocusRestoreKey = "vod:" + std::to_string(savedVodId);

  CallAfter([this, savedVodId]() {
    if (m_currentVodStreamId != 0)
      return; // пользователь уже выбрал другой фильм
    auto *pl = GetPlaylistByIndex(m_loadedPlaylistIndex);
    auto *mgr = getPlaylistManager();
    if (!pl || !mgr)
      return;
    auto *db = mgr->GetXtreamDb(*pl);
    if (!db || db->GetVod(savedVodId).streamId == 0)
      return; // добор — в ConsumeMoviesFocusRestore
    m_currentVodStreamId = savedVodId;
    if (!ShowVodInfoFromDb(savedVodId)) {
      m_pendingVodStreamId = savedVodId;
      m_moviesInfoDebounce.StartOnce(200);
    }
  });
}

void MainFrame::RestoreSeriesContext() {
  auto *cfg = getConfigManager();
  if (!cfg || !m_seriesPanel)
    return;

  std::string catIdStr = cfg->getSetting("last_series_category_id", "0");
  int savedCatId = 0;
  try {
    savedCatId = std::stoi(catIdStr);
  } catch (...) {
  }
  m_seriesPanel->SetCurrentCategoryId(savedCatId);

  int savedMode = cfg->getInt("last_series_list_mode", 0);
  if (savedMode < 0 || savedMode > 2)
    savedMode = 0;
  m_seriesPanel->SetListMode(static_cast<SeriesListMode>(savedMode));

  int savedSort = cfg->getInt("last_series_sort_mode", 0);
  if (savedSort < 0 || savedSort > 3)
    savedSort = 0;
  m_seriesPanel->SetSortMode(static_cast<SeriesSortMode>(savedSort));

  std::string seriesIdStr = cfg->getSetting("last_series_series_id", "0");
  int64_t savedSeriesId = 0;
  try {
    savedSeriesId = std::stoll(seriesIdStr);
  } catch (...) {
  }

  int savedSeason = cfg->getInt("last_series_season", 0);
  int savedLevel = cfg->getInt("last_series_level", 0);
  if (savedLevel < 0 || savedLevel > 2)
    savedLevel = 0;

  // Info-панель восстанавливаем всегда, включая savedLevel == 0.
  if (savedSeriesId > 0)
    m_seriesPanel->RestoreInfoPanel(savedSeriesId);

  if (savedSeriesId > 0 && savedLevel > 0) {
    m_seriesPanel->RestoreNavigationState(savedSeriesId, savedSeason,
                                          savedLevel);
  }
}
