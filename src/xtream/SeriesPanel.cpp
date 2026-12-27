#include "xtream/SeriesPanel.h"

#include "ConfigManager.h"
#include "LogControl.h"
#include "MainFrame.h"
#include "Playlist.h"
#include "PlaylistManager.h"
#include "Utils_Platform.h"
#include "Utils_UI.h"
#include "VP_SvgIcon.h"
#include "xtream/VodInfoSeries.h"
#include "xtream/XtreamApiClient.h"
#include "xtream/XtreamDatabase.h"

#include <rapidjson/document.h>

#include <wx/button.h>
#include <wx/bmpbuttn.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/menu.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/tglbtn.h>
#include <wx/weakref.h>

#include <atomic>
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <thread>
#include <unordered_set>

namespace {

// Alias to the shared pagination constant. 
constexpr int kPageSize = xtream::XtreamDatabase::kDefaultPageSize;

int64_t ParseSeriesMediaKey(const std::string &key) {
  if (key.size() <= 7 || key.compare(0, 7, "series:") != 0)
    return 0;
  try {
    return std::stoll(key.substr(7));
  } catch (...) {
    return 0;
  }
}

int ParseReleaseYear(const std::string &releaseDate) {
  if (releaseDate.size() < 4)
    return 0;
  try {
    const int year = std::stoi(releaseDate.substr(0, 4));
    return year > 0 ? year : 0;
  } catch (...) {
    return 0;
  }
}

// "season:<seriesId>:<num>" or legacy "season:<num>".
// outSeriesId = 0 for the legacy form. Returns false on parse error.
bool ParseSeasonMediaKey(const std::string &key, int64_t &outSeriesId,
                         int &outSeasonNumber) {
  outSeriesId = 0;
  outSeasonNumber = 0;
  if (key.size() <= 7 || key.compare(0, 7, "season:") != 0)
    return false;
  const size_t lastColon = key.rfind(':');
  if (lastColon == std::string::npos || lastColon + 1 >= key.size())
    return false;
  try {
    outSeasonNumber = std::stoi(key.substr(lastColon + 1));
  } catch (...) {
    return false;
  }
  if (lastColon > 6) {
    try {
      outSeriesId = std::stoll(key.substr(7, lastColon - 7));
    } catch (...) {
      outSeriesId = 0;
    }
  }
  return true;
}

std::unordered_set<std::string>
LoadListSet(xtream::XtreamDatabase *db, xtream::XtreamDatabase::ListType t) {
  std::unordered_set<std::string> out;
  if (!db)
    return out;
  const auto v = db->GetList(t);
  out.reserve(v.size());
  for (const auto &k : v)
    out.insert(k);
  return out;
}

wxString FormatEpisodeDuration(const std::string &infoJson) {
  if (infoJson.empty())
    return wxString();
  rapidjson::Document d;
  if (d.Parse(infoJson.c_str()).HasParseError() || !d.IsObject())
    return wxString();
  if (!d.HasMember("duration"))
    return wxString();
  const auto &v = d["duration"];
  if (!v.IsString())
    return wxString();
  return wxString::FromUTF8(v.GetString());
}

wxString FormatEpisodeDate(int64_t addedUtc) {
  if (addedUtc <= 0)
    return wxString();
  return wxString::FromUTF8(
      FormatLocalTime(static_cast<time_t>(addedUtc), "%Y-%m-%d"));
}

wxString FormatSecondsShort(double seconds) {
  if (seconds < 0.0)
    seconds = 0.0;
  const int total = static_cast<int>(seconds);
  const int h = total / 3600;
  const int m = (total % 3600) / 60;
  const int s = total % 60;
  return h > 0 ? wxString::Format("%d:%02d:%02d", h, m, s)
               : wxString::Format("%02d:%02d", m, s);
}

} // namespace

SeriesPanel::SeriesPanel(wxWindow *parent, MainFrame *mainFrame)
    : wxPanel(parent), m_mainFrame(mainFrame) {
  BuildUi();
  if (m_mainFrame) {
    wxWeakRef<SeriesPanel> weakThis(this);
    m_playbackListenerId = m_mainFrame->AddPlaybackEndedListener([weakThis]() {
      auto *s = weakThis.get();
      if (s)
        s->OnPlaybackEnded();
    });
  }
}

SeriesPanel::~SeriesPanel() {
  if (m_mainFrame && m_playbackListenerId != 0) {
    m_mainFrame->RemovePlaybackEndedListener(m_playbackListenerId);
    m_playbackListenerId = 0;
  }
}

void SeriesPanel::BuildUi() {
  auto *sizer = new wxBoxSizer(wxVERTICAL);

  m_book = new wxSimplebook(this, wxID_ANY);

  BuildSeriesListPage();
  BuildSeasonsPage();
  BuildEpisodesPage();

  m_book->ChangeSelection(0);

  sizer->Add(m_book, 1, wxEXPAND);
  SetSizer(sizer);

  Bind(wxEVT_CHAR_HOOK, &SeriesPanel::OnEscapeKey, this);

  m_infoDebounce.SetOwner(this);
  Bind(wxEVT_TIMER, &SeriesPanel::OnInfoDebounceTick, this,
       m_infoDebounce.GetId());
}

void SeriesPanel::BuildSeriesListPage() {
  m_seriesListPage = new wxPanel(m_book, wxID_ANY);

  auto *mainSizer = new wxBoxSizer(wxVERTICAL);

  // Line 1: заголовок + информация об аккаунте
  auto *titleSizer = new wxBoxSizer(wxHORIZONTAL);

  m_header = new wxStaticText(m_seriesListPage, wxID_ANY, _U("Series"));
  {
    wxFont f = m_header->GetFont();
    f.SetPointSize(12);
    f.SetWeight(wxFONTWEIGHT_BOLD);
    m_header->SetFont(f);
  }
  titleSizer->Add(m_header, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));

  m_infoLabel = new wxStaticText(m_seriesListPage, wxID_ANY, "");
  {
    wxFont f = m_infoLabel->GetFont();
    f.SetPointSize(f.GetPointSize() - 1);
    m_infoLabel->SetFont(f);
  }
  titleSizer->Add(m_infoLabel, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
  titleSizer->AddStretchSpacer(1);

  const int headerH =
      m_mainFrame ? m_mainFrame->GetHeaderRowHeight() : FromDIP(28);
  titleSizer->SetMinSize(wxSize(-1, headerH));
  mainSizer->Add(titleSizer, 0, wxEXPAND | wxTOP, FromDIP(8));

  // Line 2: фильтры + поиск + сортировка + refresh
  auto *filterSizer = new wxBoxSizer(wxHORIZONTAL);

  m_categoryChoice = new wxChoice(m_seriesListPage, wxID_ANY);
  m_categoryChoice->Bind(wxEVT_CHOICE, &SeriesPanel::OnCategoryChanged, this);
  filterSizer->Add(m_categoryChoice, 0,
                   wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(4));

  m_modeAllBtn = new wxToggleButton(m_seriesListPage, wxID_ANY, _U("All"));
  m_modeFavBtn =
      new wxToggleButton(m_seriesListPage, wxID_ANY,
                         wxString::FromUTF8("\xE2\x98\x85 ") + _U("Favorites"));
  m_modeWatchBtn = new wxToggleButton(m_seriesListPage, wxID_ANY,
                                      wxString::FromUTF8("\xF0\x9F\x94\x96 ") +
                                          _U("Watchlist"));

  m_modeAllBtn->SetValue(true);
  m_modeAllBtn->Bind(wxEVT_TOGGLEBUTTON, &SeriesPanel::OnModeAll, this);
  m_modeFavBtn->Bind(wxEVT_TOGGLEBUTTON, &SeriesPanel::OnModeFavorites, this);
  m_modeWatchBtn->Bind(wxEVT_TOGGLEBUTTON, &SeriesPanel::OnModeWatchlist, this);

  filterSizer->Add(m_modeAllBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(4));
  filterSizer->Add(m_modeFavBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(4));
  filterSizer->Add(m_modeWatchBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(8));

  m_search = new wxSearchCtrl(m_seriesListPage, wxID_ANY);
  m_search->ShowCancelButton(true);
  m_search->SetDescriptiveText(_U("Search series"));
  m_search->SetMinSize(wxSize(FromDIP(320), -1));
  m_search->Bind(wxEVT_TEXT, &SeriesPanel::OnSearchChanged, this);
  filterSizer->Add(m_search, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));

  m_searchDebounce.SetOwner(this);
  Bind(wxEVT_TIMER, &SeriesPanel::OnSearchDebounce, this,
       m_searchDebounce.GetId());

  m_sortChoice = new wxChoice(m_seriesListPage, wxID_ANY);
  m_sortChoice->Append(_U("Default"));
  m_sortChoice->Append(_U("Name A-Z"));
  m_sortChoice->Append(_U("Name Z-A"));
  m_sortChoice->Append(_U("Rating \xE2\x86\x93"));
  m_sortChoice->SetSelection(0);
  m_sortChoice->Bind(wxEVT_CHOICE, &SeriesPanel::OnSortChanged, this);
  filterSizer->Add(m_sortChoice, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(8));

  filterSizer->AddStretchSpacer(1);

  m_activity = new wxActivityIndicator(m_seriesListPage, wxID_ANY);
  m_activity->Hide();
  filterSizer->Add(m_activity, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(8));

  m_refreshBtn =
      new wxButton(m_seriesListPage, wxID_ANY, _U("Refresh catalog"));
  m_refreshBtn->Bind(wxEVT_BUTTON, &SeriesPanel::OnRefreshCatalog, this);
  filterSizer->Add(m_refreshBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                   FromDIP(8));

  mainSizer->Add(filterSizer, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(8));

  m_seriesSplitter = new wxSplitterWindow(
      m_seriesListPage, wxID_ANY, wxDefaultPosition, wxDefaultSize,
      wxSP_LIVE_UPDATE | wxSP_3D);
  m_seriesSplitter->SetMinimumPaneSize(FromDIP(200));

  m_cards = new PosterCards(m_seriesSplitter);
  m_infoPanel = new VodInfoSeries(m_seriesSplitter);

  Playlist *pl = GetCurrentPlaylist();
  if (pl && pl->isXtream())
    m_cards->SetPlaylistName(pl->getTitle());

  m_cards->SetLoadMoreCallback([this]() { LoadSeriesPage(false); });

  // Click / Space -> info panel (as in Movies).
  m_cards->SetSelectCallback([this](const std::string &key, size_t idx) {
    OnSeriesInfoSelected(key, idx);
  });

  // Enter / Double-click / Focus+Enter -> play resume.
  m_cards->SetActivateCallback([this](const std::string &key, size_t idx) {
    OnSeriesPlay(key, idx);
  });
  m_cards->SetTileButtons(_U("Play"), _U("Seasons"));
  m_cards->SetTilePrimaryCallback(
      [this](const std::string &key, size_t idx) { OnSeriesPlay(key, idx); });
  m_cards->SetTileSecondaryCallback(
      [this](const std::string &key, size_t idx) { OnSeriesSelected(key, idx); });

  m_cards->SetFavoriteToggleCallback([this](const std::string &mediaKey) {
    const int64_t id = ParseSeriesMediaKey(mediaKey);
    if (id <= 0)
      return;
    ToggleSeriesInList(id, /*favorites=*/true);
    ReloadSeriesView();
  });

  m_cards->SetWatchlistToggleCallback([this](const std::string &mediaKey) {
    const int64_t id = ParseSeriesMediaKey(mediaKey);
    if (id <= 0)
      return;
    ToggleSeriesInList(id, /*favorites=*/false);
    ReloadSeriesView();
  });

  m_cards->SetContextCallback(
      [this](const std::string &mediaKey, const wxPoint &screenPos) {
        OnSeriesShowContextMenu(mediaKey, screenPos);
      });

  m_infoPanel->SetPlayEpisodeCallback(
      [this](int64_t seriesId, int season, int episodeNum, bool fromBeginning) {
        OnSeriesPlayEpisode(seriesId, season, episodeNum, fromBeginning);
      });
  m_infoPanel->SetSeasonsCallback([this]() { OnSeasonsButtonClicked(); });
  m_infoPanel->SetPlayTrailerCallback(
      [this](const std::string &url, const std::string &title) {
        OnPlayTrailer(url, title);
      });

  m_seriesSplitter->SplitVertically(m_cards, m_infoPanel);

  // Persistence splitter (as in Movies).
  auto *cfg = m_mainFrame ? m_mainFrame->getConfigManager() : nullptr;
  bool userAdjusted = false;
  if (cfg) {
    std::string val = cfg->getSetting("series_split_user_adjusted", "false");
    userAdjusted = (val == "true");
  }

  if (cfg && userAdjusted) {
    int savedPos = cfg->getInt("series_split_pos", -1);
    if (savedPos > 0)
      m_seriesSplitter->SetSashPosition(savedPos);
  }

  m_seriesSplitter->Bind(
      wxEVT_SIZE, [splitter = m_seriesSplitter, cfg](wxSizeEvent &evt) {
        if (cfg) {
          bool adj = (cfg->getSetting("series_split_user_adjusted", "false") ==
                      "true");
          if (!adj) {
            int totalWidth = splitter->GetClientSize().GetWidth();
            if (totalWidth > 0)
              splitter->SetSashPosition(totalWidth / 2);
          }
        }
        evt.Skip();
      });

  m_seriesSplitter->Bind(
      wxEVT_SPLITTER_SASH_POS_CHANGED, [cfg](wxSplitterEvent &evt) {
        if (cfg) {
          cfg->setInt("series_split_pos", evt.GetSashPosition());
          cfg->setSetting("series_split_user_adjusted", "true");
        }
        evt.Skip();
      });

  mainSizer->Add(m_seriesSplitter, 1, wxEXPAND | wxALL, FromDIP(4));

  m_seriesListPage->SetSizer(mainSizer);
  m_seriesListPage->Layout();

  m_book->AddPage(m_seriesListPage, "Series");
}

void SeriesPanel::BuildSeasonsPage() {
  m_seasonsPage = new wxPanel(m_book, wxID_ANY);

  auto *sizer = new wxBoxSizer(wxVERTICAL);

  // Line 1: header — like on other panels
  auto *titleSizer = new wxBoxSizer(wxHORIZONTAL);

  m_seasonsHeader = new wxStaticText(m_seasonsPage, wxID_ANY, _U("Series"));
  {
    wxFont f = m_seasonsHeader->GetFont();
    f.SetPointSize(12);
    f.SetWeight(wxFONTWEIGHT_BOLD);
    m_seasonsHeader->SetFont(f);
  }
  titleSizer->Add(m_seasonsHeader, 0, wxALIGN_CENTER_VERTICAL | wxLEFT,
                  FromDIP(8));

  m_seasonsHeaderName = new wxStaticText(m_seasonsPage, wxID_ANY, "");
  {
    wxFont f = m_seasonsHeaderName->GetFont();
    f.SetPointSize(f.GetPointSize() - 1);
    m_seasonsHeaderName->SetFont(f);
  }
  titleSizer->Add(m_seasonsHeaderName, 0, wxALIGN_CENTER_VERTICAL | wxLEFT,
                  FromDIP(8));
  titleSizer->AddStretchSpacer(1);

  const int headerH =
      m_mainFrame ? m_mainFrame->GetHeaderRowHeight() : FromDIP(28);
  titleSizer->SetMinSize(wxSize(-1, headerH));
  sizer->Add(titleSizer, 0, wxEXPAND | wxTOP, FromDIP(8));

  // Line 2: Back icon + breadcrumb + activity indicator
  auto *header = new wxBoxSizer(wxHORIZONTAL);

  {
    wxBitmapBundle icon = LoadSvgIcon("back", this);
    if (icon.IsOk()) {
      m_seasonsBackBmpBtn =
          new wxBitmapButton(m_seasonsPage, wxID_ANY, icon);
      m_seasonsBackBmpBtn->Bind(wxEVT_BUTTON, &SeriesPanel::OnBackClicked,
                               this);
      m_seasonsBackBmpBtn->SetToolTip(_U("Back"));
      m_seasonsBackBmpBtn->SetMinSize(wxSize(FromDIP(32), FromDIP(32)));
      header->Add(m_seasonsBackBmpBtn, 0, wxALIGN_CENTER_VERTICAL | wxALL,
                  FromDIP(5));
    } else {
      m_seasonsBackBtn =
          new wxButton(m_seasonsPage, wxID_ANY,
                       wxString::FromUTF8("\xE2\x86\x90 ") + _U("Back"));
      m_seasonsBackBtn->Bind(wxEVT_BUTTON, &SeriesPanel::OnBackClicked, this);
      header->Add(m_seasonsBackBtn, 0, wxALIGN_CENTER_VERTICAL | wxALL,
                  FromDIP(5));
    }
  }

  m_seasonsBreadcrumbSizer = new wxBoxSizer(wxHORIZONTAL);
  header->Add(m_seasonsBreadcrumbSizer, 1,
              wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(16));

  m_seasonsActivity = new wxActivityIndicator(m_seasonsPage, wxID_ANY);
  m_seasonsActivity->Hide();
  header->Add(m_seasonsActivity, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
              FromDIP(8));

  sizer->Add(header, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(8));

  m_seasonsCards = new PosterCards(m_seasonsPage);
  m_seasonsCards->SetTileButtons(_U("Play"), _U("Episodes"));
  m_seasonsCards->SetTilePrimaryCallback(
      [this](const std::string &key, size_t) { OnSeasonPlayFromTile(key); });
  m_seasonsCards->SetContextCallback(
      [this](const std::string &key, const wxPoint &p) {
        OnSeasonContextMenu(key, p);
      });
  m_seasonsCards->SetSelectCallback([this](const std::string &key, size_t idx) {
    OnSeasonSelected(key, idx);
  });

  m_seasonsCards->SetFavoriteToggleCallback([this](const std::string &) {
    if (m_currentSeriesId <= 0)
      return;
    ToggleSeriesInList(m_currentSeriesId, /*favorites=*/true);
    PopulateSeasonsCards();
  });

  m_seasonsCards->SetWatchlistToggleCallback([this](const std::string &) {
    if (m_currentSeriesId <= 0)
      return;
    ToggleSeriesInList(m_currentSeriesId, /*favorites=*/false);
    PopulateSeasonsCards();
  });

  sizer->Add(m_seasonsCards, 1, wxEXPAND | wxALL, FromDIP(4));

  m_seasonsPage->SetSizer(sizer);
  m_seasonsPage->Layout();

  m_book->AddPage(m_seasonsPage, "Seasons");
}

void SeriesPanel::BuildEpisodesPage() {
  m_episodesPage = new wxPanel(m_book, wxID_ANY);

  auto *sizer = new wxBoxSizer(wxVERTICAL);

  // Line 1: header — like on other panels
  auto *titleSizer = new wxBoxSizer(wxHORIZONTAL);

  m_episodesHeader = new wxStaticText(m_episodesPage, wxID_ANY, _U("Series"));
  {
    wxFont f = m_episodesHeader->GetFont();
    f.SetPointSize(12);
    f.SetWeight(wxFONTWEIGHT_BOLD);
    m_episodesHeader->SetFont(f);
  }
  titleSizer->Add(m_episodesHeader, 0, wxALIGN_CENTER_VERTICAL | wxLEFT,
                  FromDIP(8));

  m_episodesHeaderName = new wxStaticText(m_episodesPage, wxID_ANY, "");
  {
    wxFont f = m_episodesHeaderName->GetFont();
    f.SetPointSize(f.GetPointSize() - 1);
    m_episodesHeaderName->SetFont(f);
  }
  titleSizer->Add(m_episodesHeaderName, 0, wxALIGN_CENTER_VERTICAL | wxLEFT,
                  FromDIP(8));
  titleSizer->AddStretchSpacer(1);
  m_episodesResumeHint = new wxStaticText(m_episodesPage, wxID_ANY, "");
  {
    wxFont f = m_episodesResumeHint->GetFont();
    f.SetPointSize(f.GetPointSize() - 1);
    m_episodesResumeHint->SetFont(f);
  }
  m_episodesResumeHint->Hide();
  titleSizer->Add(m_episodesResumeHint, 0,
                  wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
  const int headerH =
      m_mainFrame ? m_mainFrame->GetHeaderRowHeight() : FromDIP(28);
  titleSizer->SetMinSize(wxSize(-1, headerH));
  sizer->Add(titleSizer, 0, wxEXPAND | wxTOP, FromDIP(8));

  // Line 2: Back icon + breadcrumb
  auto *header = new wxBoxSizer(wxHORIZONTAL);

  {
    wxBitmapBundle icon = LoadSvgIcon("back", this);
    if (icon.IsOk()) {
      m_episodesBackBmpBtn =
          new wxBitmapButton(m_episodesPage, wxID_ANY, icon);
      m_episodesBackBmpBtn->Bind(wxEVT_BUTTON, &SeriesPanel::OnBackClicked,
                                 this);
      m_episodesBackBmpBtn->SetToolTip(_U("Back"));
      m_episodesBackBmpBtn->SetMinSize(wxSize(FromDIP(32), FromDIP(32)));
      header->Add(m_episodesBackBmpBtn, 0, wxALIGN_CENTER_VERTICAL | wxALL,
                  FromDIP(5));
    } else {
      m_episodesBackBtn =
          new wxButton(m_episodesPage, wxID_ANY,
                       wxString::FromUTF8("\xE2\x86\x90 ") + _U("Back"));
      m_episodesBackBtn->Bind(wxEVT_BUTTON, &SeriesPanel::OnBackClicked, this);
      header->Add(m_episodesBackBtn, 0, wxALIGN_CENTER_VERTICAL | wxALL,
                  FromDIP(5));
    }
  }

  m_episodesBreadcrumbSizer = new wxBoxSizer(wxHORIZONTAL);
  header->Add(m_episodesBreadcrumbSizer, 1,
              wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(16));

  sizer->Add(header, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(8));

  m_episodesList =
      new wxDataViewListCtrl(m_episodesPage, wxID_ANY, wxDefaultPosition,
                             wxDefaultSize, wxDV_ROW_LINES | wxDV_SINGLE);

  m_episodesList->AppendTextColumn(_U("#"), wxDATAVIEW_CELL_INERT, FromDIP(60),
                                   wxALIGN_RIGHT);
  m_episodesList->AppendTextColumn(_U("Title"), wxDATAVIEW_CELL_INERT,
                                   FromDIP(400), wxALIGN_LEFT);
  m_episodesList->AppendTextColumn(_U("Duration"), wxDATAVIEW_CELL_INERT,
                                   FromDIP(120), wxALIGN_LEFT);
  m_episodesList->AppendTextColumn(_U("Date"), wxDATAVIEW_CELL_INERT,
                                   FromDIP(120), wxALIGN_LEFT);

  m_episodesList->Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED,
                        &SeriesPanel::OnEpisodeActivated, this);
  m_episodesList->Bind(wxEVT_DATAVIEW_ITEM_CONTEXT_MENU,
                        &SeriesPanel::OnEpisodeContextMenu, this);

  sizer->Add(m_episodesList, 1, wxEXPAND | wxALL, FromDIP(4));

  m_episodesPage->SetSizer(sizer);
  m_episodesPage->Layout();

  m_book->AddPage(m_episodesPage, "Episodes");
}

Playlist *SeriesPanel::GetCurrentPlaylist() const {
  if (!m_mainFrame)
    return nullptr;
  return m_mainFrame->GetLoadedPlaylist();
}

xtream::XtreamDatabase *SeriesPanel::GetDb() const {
  Playlist *pl = GetCurrentPlaylist();
  if (!pl || !pl->isXtream())
    return nullptr;
  auto *mgr = m_mainFrame->getPlaylistManager();
  if (!mgr)
    return nullptr;
  return mgr->GetXtreamDb(*pl);
}

std::shared_ptr<xtream::XtreamDatabase> SeriesPanel::GetDbShared() const {
  Playlist *pl = GetCurrentPlaylist();
  if (!pl || !pl->isXtream())
    return nullptr;
  auto *mgr = m_mainFrame->getPlaylistManager();
  if (!mgr)
    return nullptr;
  return mgr->GetXtreamDbShared(*pl);
}

xtream::XtreamApiClient *SeriesPanel::GetClient() const {
  if (!m_mainFrame)
    return nullptr;
  auto *mgr = m_mainFrame->getPlaylistManager();
  return mgr ? mgr->GetXtreamClient() : nullptr;
}

std::shared_ptr<xtream::XtreamApiClient>
SeriesPanel::GetClientShared() const {
  if (!m_mainFrame)
    return nullptr;
  auto *mgr = m_mainFrame->getPlaylistManager();
  return mgr ? mgr->GetXtreamClientShared() : nullptr;
}

void SeriesPanel::OnActivated() {
  Playlist *pl = GetCurrentPlaylist();
  LOG_DEBUG("SeriesPanel::OnActivated: pl=%p isXtream=%d hasSeries=%d "
            "activated=%d cardsNull=%d mediaKey0Empty=%d loading=%d "
            "categories=%zu currentCat=%d restored=%d level=%d navStack=%zu",
            (void *)pl, pl ? pl->isXtream() : 0, pl ? pl->hasSeries() : 0,
            m_activatedOnce ? 1 : 0, m_cards ? 0 : 1,
            (m_cards && m_cards->GetMediaKey(0).empty()) ? 1 : 0,
            m_loading ? 1 : 0, m_categoryIds.size(), m_currentCategoryId,
            m_restoredState ? 1 : 0, static_cast<int>(m_level), m_navStack.size());

  if (!pl || !pl->isXtream() || !pl->hasSeries())
    return;
  if (m_book && m_book->GetSelection() == static_cast<int>(Level::Episodes))
    UpdateEpisodeResumeHint();

  if (!m_activatedOnce) {
    m_activatedOnce = true;
    m_navStack.clear();
  }

  if (m_cards && !m_cards->GetMediaKey(0).empty()) {
    // playback был → VodInfo устарел. Обновляем, если видим
    // (VodInfo физически на странице SeriesList; на Seasons/Episodes
    // Simplebook показывает другую страницу).
    if (m_playedFromList && m_book &&
        m_book->GetSelection() == static_cast<int>(Level::SeriesList) &&
        m_infoPanel) {
      m_playedFromList = false;
      const int64_t sid = m_playedFromListId;
      m_playedFromListId = 0;
      if (sid > 0) {
        m_infoSeriesId = sid;
        m_currentSeriesId = sid; // инвариант: выравниваем по played id
        if (!ShowSeriesInfoFromDb(sid)) {
          // Cache-miss: армим дебаунс, как в OnSeriesInfoSelected.
          m_pendingInfoSeriesId = sid;
          m_infoDebounce.StartOnce(200);
        }
      }
    }
    LOG_DEBUG("OnActivated: cards not empty, returning early");
    return;
  }

  if (m_loading)
    return;

  // one-shot auto-refresh per playlist session, if catalog has
  // never been downloaded (no "last_update_series" meta).
  if (!m_seriesAutoRefreshStarted) {
    auto *db = GetDb();
    if (db && db->GetMeta("last_update_series").empty()) {
      m_seriesAutoRefreshStarted = true;
      wxCommandEvent dummy;
      OnRefreshCatalog(dummy);
      return; // callback handles categories + page load
    }
  }

  // Catalog previously downloaded (or auto-refresh already attempted).
  PopulateCategories();
  LOG_DEBUG("SeriesPanel::OnActivated: after PopulateCategories, "
            "categories=%zu currentCat=%d",
            m_categoryIds.size(), m_currentCategoryId);
  if (!m_categoryIds.empty()) {
    // -1 (Recently Added) и -2 (All series) — валидные ID категорий;
    // принимаем их наравне с положительными.
    const bool keepCurrent =
        (m_currentCategoryId == kRecentlyAddedCategoryId ||
         m_currentCategoryId == kAllCategoryId ||
         m_currentCategoryId > 0) &&
        std::find(m_categoryIds.begin(), m_categoryIds.end(),
                  m_currentCategoryId) != m_categoryIds.end();
    if (!keepCurrent)
      m_currentCategoryId = m_categoryIds[0];

    // Синхронизируем UI-селектор с m_currentCategoryId (PopulateCategories
    // всегда ставит 0).
    for (size_t i = 0; i < m_categoryIds.size(); ++i) {
      if (m_categoryIds[i] == m_currentCategoryId) {
        if (m_categoryChoice)
          m_categoryChoice->SetSelection(static_cast<int>(i));
        break;
      }
    }

    // Загружаем SeriesList данные для корректной навигации Back.
    // Если состояние восстановлено — не меняем уровень (GoToLevel),
    // но данные нужны, чтобы Back из Seasons/Episodes не показал пустой список.
    if (m_restoredState) {
      // Загружаем данные, но не меняем UI-уровень.
      switch (m_listMode) {
      case SeriesListMode::All:
        LoadSeriesPage(true);
        break;
      case SeriesListMode::Favorites:
        LoadSeriesFavorites();
        break;
      case SeriesListMode::Watchlist:
        LoadSeriesWatchlist();
        break;
      }
    } else {
      SetSeriesListMode(m_listMode);
    }
  }
}

void SeriesPanel::Reset() {
  m_level = Level::SeriesList;
  if (m_book)
    m_book->ChangeSelection(0);

  m_activatedOnce = false;
  m_restoredState = false;
  m_loading = false;
  m_refreshing = false;
  m_seriesAutoRefreshStarted = false;

  // Debounced info fetch: остановить таймер и очистить pending/slot;
  // info-панель — в исходное состояние (id старого ПЛ невалиден).
  m_infoDebounce.Stop();
  m_pendingInfoSeriesId = 0;
  m_activeInfoFetchId = 0;
  m_pendingFocusSeriesId = 0;
  m_infoShownOk = false;
  ++m_focusLoadGen;
  if (m_infoPanel)
    m_infoPanel->Clear();

  if (m_cards) {
    m_cards->SetItems({});
    m_cards->SetPlaylistName("");
    m_cards->SetEmptyMessage(wxString());
  }
  if (m_categoryChoice)
    m_categoryChoice->Clear();

  if (m_modeAllBtn) {
    m_modeAllBtn->SetValue(true);
    m_modeAllBtn->Enable(true);
    m_modeFavBtn->SetValue(false);
    m_modeFavBtn->Enable(true);
    m_modeWatchBtn->SetValue(false);
    m_modeWatchBtn->Enable(true);
  }
  m_listMode = SeriesListMode::All;

  if (m_sortChoice) {
    m_sortChoice->SetSelection(0);
    m_sortChoice->Enable(true);
  }
  m_sortMode = SeriesSortMode::Default;
  m_searchDebounce.Stop();
  m_searchQuery.clear();
  if (m_search)
    m_search->ChangeValue("");

  m_categoryIds.clear();
  m_currentCategoryId = 0;
  m_lastSeriesId = 0;

  m_currentSeriesId = 0;
  m_currentSeriesName.clear();
  m_currentSeasonNumber = 0;
  m_pendingSeriesId = 0;
  SetSeasonsBackEnabled(true);
  m_currentSeasons.clear();
  m_currentEpisodes.clear();
  m_navStack.clear();
  ClearPlayingState();
  m_playedFromList = false;
  m_playedFromListId = 0;

  if (m_seasonsCards) {
    m_seasonsCards->SetItems({});
    m_seasonsCards->SetPlaylistName("");
    m_seasonsCards->SetEmptyMessage(wxString());
  }
  if (m_episodesList)
    m_episodesList->DeleteAllItems();

  if (m_header)
    m_header->SetLabel(_U("Series"));
  if (m_infoLabel)
    m_infoLabel->SetLabel("");
  if (m_seasonsBreadcrumbSizer)
    m_seasonsBreadcrumbSizer->Clear(true);
  if (m_episodesBreadcrumbSizer)
    m_episodesBreadcrumbSizer->Clear(true);
  if (m_seasonsHeaderName)
    m_seasonsHeaderName->SetLabel("");
  if (m_episodesHeaderName)
    m_episodesHeaderName->SetLabel("");
  if (m_episodesResumeHint) {
    m_episodesResumeHint->SetLabel("");
    m_episodesResumeHint->Hide();
  }
  if (m_cards)
    m_cards->SetTotalCount(0);
  if (m_activity) {
    m_activity->Stop();
    m_activity->Hide();
  }
  if (m_seasonsActivity) {
    m_seasonsActivity->Stop();
    m_seasonsActivity->Hide();
  }
  SetBusy(false);

  if (m_infoPanel)
    m_infoPanel->Clear();
  m_infoSeriesId = 0;
  m_infoSeriesName.clear();
}

void SeriesPanel::GoToLevel(Level level) {
  m_level = level;
  if (m_book)
    m_book->ChangeSelection(static_cast<int>(level));
  SetSeasonsBackEnabled(m_pendingSeriesId == 0);
}

bool SeriesPanel::GoBack() { return PopAndRestore(); }

void SeriesPanel::GoBackToLevel(Level target) {
  while (m_level != target && !m_navStack.empty()) {
    if (!PopAndRestore())
      break;
  }
}

void SeriesPanel::PushCurrentState() {
  SeriesNavState s;
  s.level = static_cast<int>(m_level);
  s.seriesId = m_currentSeriesId;
  s.seasonNumber = m_currentSeasonNumber;
  s.categoryId = m_currentCategoryId;
  s.seriesName = m_currentSeriesName;

  switch (m_level) {
  case Level::SeriesList:
    // Записи SeriesList не несут drill-контекста.
    s.seriesId = 0;
    s.seriesName.clear();
    s.scrollY = m_cards ? m_cards->GetScrollY() : 0;
    break;
  case Level::Seasons:
    s.scrollY = m_seasonsCards ? m_seasonsCards->GetScrollY() : 0;
    break;
  case Level::Episodes:
    s.scrollY = 0;
    break;
  }
  m_navStack.push_back(s);
}

bool SeriesPanel::PopAndRestore() {
  if (m_navStack.empty())
    return false;

  const SeriesNavState s = m_navStack.back();
  m_navStack.pop_back();

  const Level target = static_cast<Level>(s.level);

  if (target == Level::SeriesList) {
    // Инвариант: info-панель продолжает показывать выбранный сериал.
    m_currentSeriesId = m_infoSeriesId;
    m_currentSeriesName = m_infoSeriesName;
    m_currentSeasonNumber = 0;
    m_currentSeasons.clear();
    m_currentEpisodes.clear();
    m_currentCategoryId = s.categoryId;
    if (m_categoryChoice) {
      for (size_t i = 0; i < m_categoryIds.size(); ++i) {
        if (m_categoryIds[i] == s.categoryId) {
          m_categoryChoice->SetSelection(static_cast<int>(i));
          break;
        }
      }
    }
  } else if (target == Level::Seasons) {
    m_currentSeriesId = s.seriesId;
    m_currentSeriesName = s.seriesName;
    m_currentSeasonNumber = 0;
    m_currentEpisodes.clear();
    PopulateSeasonsCards();
  }

  RebuildBreadcrumbs();
  GoToLevel(target);

  // playback был, а пользователь вернулся на SeriesList через
  // Back-навигацию (старт был с Episodes / Seasons). OnActivated для этого
  // случая не срабатывал. Проверяем фактическое состояние UI после
  // GoToLevel, а не target.
  if (m_book &&
      m_book->GetSelection() == static_cast<int>(Level::SeriesList) &&
      m_playedFromList) {
    m_playedFromList = false;
    const int64_t sid = m_playedFromListId;
    m_playedFromListId = 0;
    if (sid > 0 && m_infoPanel) {
      m_infoSeriesId = sid;
      m_currentSeriesId = sid; // инвариант: выравниваем по played id
      if (!ShowSeriesInfoFromDb(sid)) {
        // Cache-miss: армим дебаунс, как в OnSeriesInfoSelected.
        m_pendingInfoSeriesId = sid;
        m_infoDebounce.StartOnce(200);
      }
    }
  }

  const int restoreY = s.scrollY;
  if (target == Level::SeriesList && m_cards) {
    CallAfter([this, restoreY]() {
      if (m_cards && m_level == Level::SeriesList)
        m_cards->SetScrollY(restoreY);
    });
  } else if (target == Level::Seasons && m_seasonsCards) {
    CallAfter([this, restoreY]() {
      if (m_seasonsCards && m_level == Level::Seasons)
        m_seasonsCards->SetScrollY(restoreY);
    });
  }
  // CallAfter FIFO: сначала SetScrollY(restoreY), затем фокус.
  // Раньше вставлять нельзя: сохранённый скролл (у синтетического
  // root = 0) уведёт вид от якоря.
  if (target == Level::SeriesList)
    CallAfter([this]() { FocusRestoreIfPending(); });
  return true;
}

void SeriesPanel::SetBusy(bool busy) {
  if (m_activity) {
    if (busy) {
      m_activity->Show();
      m_activity->Start();
    } else {
      m_activity->Stop();
      m_activity->Hide();
    }
  }
  if (m_refreshBtn)
    m_refreshBtn->Enable(!busy);
  if (m_categoryChoice)
    m_categoryChoice->Enable(!busy && m_level == Level::SeriesList &&
                              m_searchQuery.empty());
  if (m_search)
    m_search->Enable(!busy);
  if (m_sortChoice)
    m_sortChoice->Enable(!busy);

  if (!busy && m_searchQuery.empty() && m_modeAllBtn) {
    m_modeAllBtn->Enable(true);
    m_modeFavBtn->Enable(true);
    m_modeWatchBtn->Enable(true);
  }
}

void SeriesPanel::SetSeasonsBackEnabled(bool enabled) {
  if (m_seasonsBackBtn)
    m_seasonsBackBtn->Enable(enabled);
  if (m_seasonsBackBmpBtn)
    m_seasonsBackBmpBtn->Enable(enabled);
}

void SeriesPanel::PopulateCategories() {
  if (!m_categoryChoice)
    return;

  m_categoryChoice->Clear();
  m_categoryIds.clear();

  auto *db = GetDb();
  if (!db)
    return;

  m_categoryChoice->Append(_U("Recently Added"));
  m_categoryIds.push_back(kRecentlyAddedCategoryId);

  m_categoryChoice->Append(_U("All series"));
  m_categoryIds.push_back(kAllCategoryId);

  const auto cats = db->GetCategories("series");
  for (const auto &c : cats) {
    m_categoryIds.push_back(c.id);
    m_categoryChoice->Append(wxString::FromUTF8(c.name));
  }

  if (!m_categoryIds.empty())
    m_categoryChoice->SetSelection(0);

  UpdateInfoLabel();
}

void SeriesPanel::LoadSeriesPage(bool reset) {
  if (m_currentCategoryId == kRecentlyAddedCategoryId) {
    LoadRecentlyAdded();
    return;
  }
  if (m_loading)
    return;
  if (m_currentCategoryId != kAllCategoryId && m_currentCategoryId <= 0)
    return;

  Playlist *pl = GetCurrentPlaylist();
  auto *db = GetDb();
  if (!pl || !db)
    return;

  if (reset) {
    m_lastSeriesId = 0;
    if (m_cards) {
      m_cards->SetItems({});
      m_cards->SetPlaylistName(pl->getTitle());
      m_cards->SetEmptyMessage(wxString());
    }
  }

  m_loading = true;
  SetBusy(true);

  std::vector<xtream::XtreamDatabase::Series> page;
  if (m_currentCategoryId == kAllCategoryId)
    page = db->GetAllSeriesPage(m_lastSeriesId, kPageSize);
  else
    page = db->GetSeriesPage(m_currentCategoryId, m_lastSeriesId, kPageSize);

  if (!page.empty())
    m_lastSeriesId = page.back().seriesId;

  const auto favSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Favorites);
  const auto watchSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Watchlist);

  std::vector<PosterItem> items;
  items.reserve(page.size());
  for (const auto &s : page) {
    PosterItem item;
    item.mediaKey = "series:" + std::to_string(s.seriesId);
    item.name = s.name;
    item.posterUrl = s.coverUrl;
    item.rating = s.rating;
    item.releaseYear = ParseReleaseYear(s.releaseDate);
    item.added = s.lastModified;
    item.isFavorite = favSet.count(item.mediaKey) > 0;
    item.isWatchlist = watchSet.count(item.mediaKey) > 0;
    items.push_back(std::move(item));
  }

  if (m_cards) {
    if (reset)
      m_cards->SetItems(std::move(items));
    else
      m_cards->AppendItems(items);

    ApplySort();

    if (reset) {
      m_cards->SetEmptyMessage(
          m_cards->GetMediaKey(0).empty() ? _U("Empty category") : wxString());
    }
  }

  // Infinite-scroll gate: MUST run AFTER SetItems/AppendItems.
  // SetItems() resets m_lastFetchHadMore to false (new list = new state),
  // so calling SetHasMore before it would be wiped out immediately.
  // AppendItems() does not touch the flag, but placing the call after both
  // keeps the invariant "the flag always reflects the last fetch result"
  // independent of reset/append branch.
  const bool more = (page.size() >= static_cast<size_t>(kPageSize));
  if (m_cards)
    m_cards->SetHasMore(more);

  LOG_DEBUG("SeriesPanel::LoadSeriesPage: reset=%d cat=%d page=%zu "
            "lastId=%lld more=%d",
            reset ? 1 : 0, m_currentCategoryId, page.size(),
            static_cast<long long>(m_lastSeriesId), more ? 1 : 0);

  UpdateInfoLabel();

  // Total count for virtual grid + infinite scroll.
  if (db) {
    const int64_t total = (m_currentCategoryId == kAllCategoryId)
                              ? db->GetSeriesCountAll()
                              : db->GetSeriesCount(m_currentCategoryId);
    if (m_cards)
      m_cards->SetTotalCount(static_cast<size_t>(total));
  }

  m_loading = false;
  SetBusy(false);

  m_seriesListPage->Layout();
}

void SeriesPanel::LoadRecentlyAdded() {
  if (m_loading)
    return;

  Playlist *pl = GetCurrentPlaylist();
  auto *db = GetDb();
  if (!pl || !db)
    return;

  m_loading = true;
  SetBusy(true);

  const auto list = db->GetRecentlyAddedSeries(100);

  const auto favSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Favorites);
  const auto watchSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Watchlist);

  std::vector<PosterItem> items;
  items.reserve(list.size());
  for (const auto &s : list) {
    PosterItem item;
    item.mediaKey = "series:" + std::to_string(s.seriesId);
    item.name = s.name;
    item.posterUrl = s.coverUrl;
    item.rating = s.rating;
    item.releaseYear = ParseReleaseYear(s.releaseDate);
    item.added = s.lastModified;
    item.isFavorite = favSet.count(item.mediaKey) > 0;
    item.isWatchlist = watchSet.count(item.mediaKey) > 0;
    items.push_back(std::move(item));
  }

  if (m_cards) {
    m_cards->SetItems(std::move(items));
    m_cards->SetPlaylistName(pl->getTitle());
    ApplySort();
    m_cards->SetEmptyMessage(m_cards->GetMediaKey(0).empty() ? _U("No series")
                                                             : wxString());
  }

  UpdateInfoLabel();

  // Flat list (no pagination): total = items.size().
  if (m_cards)
    m_cards->SetTotalCount(m_cards->GetChannels().size());

  m_loading = false;
  SetBusy(false);

  m_seriesListPage->Layout();
}

void SeriesPanel::OnCategoryChanged(wxCommandEvent &) {
  const int sel = m_categoryChoice ? m_categoryChoice->GetSelection() : -1;
  if (sel < 0 || sel >= static_cast<int>(m_categoryIds.size()))
    return;

  m_currentCategoryId = m_categoryIds[sel];
  LoadSeriesPage(true);
  m_cards->SetScrollY(0);
}

void SeriesPanel::OnSeriesSelected(const std::string &mediaKey,
                                   size_t /*index*/) {
  const int64_t seriesId = ParseSeriesMediaKey(mediaKey);
  if (seriesId <= 0)
    return;

  auto *db = GetDb();
  if (!db)
    return;

  const auto series = db->GetSeries(seriesId);
  const wxString seriesName =
      series.name.empty() ? _U("(Untitled)") : wxString::FromUTF8(series.name);

  DrillIntoSeries(seriesId, seriesName);
}

void SeriesPanel::DrillIntoSeries(int64_t seriesId,
                                  const wxString &seriesName) {
  // Отмена async-фетча предыдущего drill'а: иначе его колбэк пройдёт
  // проверку m_pendingSeriesId == seriesId и затрёт сезоны нового.
  if (m_pendingSeriesId != 0) {
    m_pendingSeriesId = 0;
    if (m_seasonsActivity) {
      m_seasonsActivity->Stop();
      m_seasonsActivity->Hide();
    }
    SetSeasonsBackEnabled(true);
  }
  m_currentSeriesId = seriesId;
  m_currentSeriesName = seriesName;
  m_currentSeasonNumber = 0;
  m_currentSeasons.clear();
  m_currentEpisodes.clear();
  m_pendingFocusSeriesId = 0;

  // db-проверка ДО армирования дебаунса: иначе при недоступной БД
  // таймер уводит в fetch-ветку, а StartSeriesInfoFetch выходит молча.
  auto db = GetDbShared();
  if (!db)
    return;

  // Инвариант: drill мимо info-панели (контекстное меню «Open»).
  if (m_infoSeriesId != seriesId || !m_infoShownOk) {
    m_infoSeriesId = seriesId;
    if (!ShowSeriesInfoFromDb(seriesId)) {
      m_pendingInfoSeriesId = seriesId;
      m_infoDebounce.StartOnce(200);
    }
  }

  const auto existing = db->GetSeasons(seriesId);
  if (!existing.empty()) {
    PushCurrentState();
    m_currentSeasons = existing;
    PopulateSeasonsCards();
    RebuildBreadcrumbs();
    GoToLevel(Level::Seasons);
    FocusFirstOnDrill(Level::Seasons);
    return;
  }

  // shared_ptr copy — survives PlaylistManager destruction (UAF fix).
  auto client = GetClientShared();
  Playlist *pl = GetCurrentPlaylist();
  if (!client || !pl)
    return;

  m_pendingSeriesId = seriesId;
  if (m_seasonsActivity) {
    m_seasonsActivity->Show();
    m_seasonsActivity->Start();
  }
  SetSeasonsBackEnabled(false);

  const Playlist plCopy = *pl;
  wxWeakRef<SeriesPanel> weakThis(this);
  std::thread([weakThis, db, client, plCopy, seriesId]() {
    std::atomic<bool> cancel{false};
    const bool ok =
        client->FetchSeriesInfo(plCopy, seriesId, *db, nullptr, cancel);
    wxTheApp->CallAfter([weakThis, db, seriesId, ok]() {
      auto *s = weakThis.get();
      if (!s || s->IsBeingDeleted())
        return;
      if (s->m_pendingSeriesId != seriesId) {
        // Фетч устарел. Спиннер/кнопка принадлежат новому фетчу;
        // чистим только если pending свободен.
        if (s->m_pendingSeriesId == 0) {
          if (s->m_seasonsActivity) {
            s->m_seasonsActivity->Stop();
            s->m_seasonsActivity->Hide();
          }
          s->SetSeasonsBackEnabled(true);
        }
        return;
      }
      s->m_pendingSeriesId = 0;
      if (s->m_seasonsActivity) {
        s->m_seasonsActivity->Stop();
        s->m_seasonsActivity->Hide();
      }
      s->SetSeasonsBackEnabled(true);
      if (!ok) {
        LOG_WARN("SeriesPanel: FetchSeriesInfo failed for %lld",
                 static_cast<long long>(seriesId));
        s->m_infoShownOk = false;
        if (s->m_mainFrame && !s->m_mainFrame->IsBeingDeleted())
          s->m_mainFrame->SetStatusText(_U("Failed to load series info."), 0);
        return;
      }
      s->PushCurrentState();
      s->m_currentSeasons = db->GetSeasons(seriesId);
      s->PopulateSeasonsCards();
      s->RebuildBreadcrumbs();
      s->GoToLevel(Level::Seasons);
      s->FocusFirstOnDrill(Level::Seasons);
    });
  }).detach();
}

void SeriesPanel::PopulateSeasonsCards() {
  if (!m_seasonsCards)
    return;

  Playlist *pl = GetCurrentPlaylist();
  const std::string plName = pl ? pl->getTitle() : std::string();

  auto *db = GetDb();
  std::string seriesCover;
  if (db) {
    const auto s = db->GetSeries(m_currentSeriesId);
    seriesCover = s.coverUrl;
  }

  const auto favSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Favorites);
  const auto watchSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Watchlist);

  std::vector<PosterItem> items;
  items.reserve(m_currentSeasons.size());
  for (const auto &s : m_currentSeasons) {
    PosterItem item;
    item.mediaKey = "season:" + std::to_string(m_currentSeriesId) + ":" +
                    std::to_string(s.seasonNumber);
    if (!s.name.empty())
      item.name = s.name;
    else if (s.seasonNumber == 0)
      item.name = std::string(_U("Specials").utf8_str().data());
    else
      item.name = std::string(
          wxString::Format(_U("Season %d"), s.seasonNumber).utf8_str().data());
    item.posterUrl = !s.coverUrl.empty() ? s.coverUrl : seriesCover;

    // Сезон без эпизодов в кэше: панель отдала метаданные сезонов (постеры,
    // episode_count), но файлов нет. Тот же запрос, что использует UI.
    // releaseYear = -1 — маркер текстовой плашки (см. PosterCards.h).
    if (db && db->GetEpisodes(m_currentSeriesId, s.seasonNumber).empty())
      item.releaseYear = -1;

    const std::string favKey = "series:" + std::to_string(m_currentSeriesId);

    item.isFavorite = favSet.count(favKey) > 0;
    item.isWatchlist = watchSet.count(favKey) > 0;

    items.push_back(std::move(item));
  }

  m_seasonsCards->SetItems(std::move(items));
  m_seasonsCards->SetPlaylistName(plName);
  m_seasonsCards->SetEmptyMessage(
      m_seasonsCards->GetMediaKey(0).empty() ? _U("No seasons") : wxString());

  m_seasonsPage->Layout();
}

void SeriesPanel::OnSeasonSelected(const std::string &mediaKey,
                                    size_t /*index*/) {
  int64_t keySeriesId = 0;
  int seasonNumber = 0;
  if (!ParseSeasonMediaKey(mediaKey, keySeriesId, seasonNumber))
    return;
  PushCurrentState();
  m_currentSeasonNumber = seasonNumber;
  PopulateEpisodesList(seasonNumber);
  RebuildBreadcrumbs();
  GoToLevel(Level::Episodes);
  FocusFirstOnDrill(Level::Episodes);
}

void SeriesPanel::OnSeasonPlayFromTile(const std::string &mediaKey) {
  int64_t keySeriesId = 0;
  int seasonNumber = 0;
  if (!ParseSeasonMediaKey(mediaKey, keySeriesId, seasonNumber))
    return;
  const int64_t seriesId = m_currentSeriesId;
  auto *db = GetDb();
  if (seriesId <= 0 || !db)
    return;
  const auto episodes = db->GetEpisodes(seriesId, seasonNumber);
  if (episodes.empty()) {
    if (m_mainFrame && !m_mainFrame->IsBeingDeleted())
      m_mainFrame->SetStatusText(_U("No episodes available."), 0);
    return;
  }
  int rSeason = 1, rEpisode = 1;
  const auto pos = db->GetSeriesResumePoint(seriesId, &rSeason, &rEpisode);
  const bool resumeHere =
      pos.hasPosition() && !pos.finished && rSeason == seasonNumber;
  OnSeriesPlayEpisode(seriesId, seasonNumber,
                      resumeHere ? rEpisode : episodes.front().episodeNum,
                      /*fromBeginning=*/false);
}

void SeriesPanel::OnSeasonContextMenu(const std::string &mediaKey,
                                      const wxPoint &screenPos) {
  int64_t keySeriesId = 0;
  int seasonNumber = 0;
  if (!ParseSeasonMediaKey(mediaKey, keySeriesId, seasonNumber))
    return;
  const int64_t seriesId = m_currentSeriesId;
  auto *db = GetDb();
  if (seriesId <= 0 || !db)
    return;
  const auto episodes = db->GetEpisodes(seriesId, seasonNumber);
  const bool hasEpisodes = !episodes.empty();
  const int firstEpNum = hasEpisodes ? episodes.front().episodeNum : 0;

  int rSeason = 1, rEpisode = 1;
  const auto pos = db->GetSeriesResumePoint(seriesId, &rSeason, &rEpisode);
  const bool resumeHere =
      pos.hasPosition() && !pos.finished && rSeason == seasonNumber;

  const std::string listKey = "series:" + std::to_string(seriesId);
  const bool isFav =
      db->IsInList(listKey, xtream::XtreamDatabase::ListType::Favorites);
  const bool isWatch =
      db->IsInList(listKey, xtream::XtreamDatabase::ListType::Watchlist);

  wxMenu menu;
  const int idPlay = wxNewId();
  const int idFromStart = wxNewId();
  const int idEpisodes = wxNewId();
  const int idFav = wxNewId();
  const int idWatch = wxNewId();

  menu.Append(idPlay,
              resumeHere
                  ? wxString::Format(_U("Continue season %d, episode %d"),
                                     rSeason, rEpisode)
                  : wxString::Format(_U("Play season %d"), seasonNumber));
  menu.Append(idFromStart, _U("Play season from beginning"));
  menu.AppendSeparator();
  menu.Append(idEpisodes, _U("Episodes"));
  menu.AppendSeparator();
  menu.Append(idFav,
              isFav ? _U("Remove from favorites") : _U("Add to favorites"));
  menu.Append(idWatch,
              isWatch ? _U("Remove from watchlist") : _U("Add to watchlist"));
  menu.Enable(idPlay, hasEpisodes);
  menu.Enable(idFromStart, hasEpisodes);

  menu.Bind(
      wxEVT_MENU,
      [this, seriesId, seasonNumber, resumeHere, rEpisode, firstEpNum,
       hasEpisodes](wxCommandEvent &) {
        if (!hasEpisodes)
          return;
        OnSeriesPlayEpisode(seriesId, seasonNumber,
                            resumeHere ? rEpisode : firstEpNum, false);
      },
      idPlay);
  menu.Bind(
      wxEVT_MENU,
      [this, seriesId, seasonNumber, firstEpNum, hasEpisodes](wxCommandEvent &) {
        if (!hasEpisodes)
          return;
        OnSeriesPlayEpisode(seriesId, seasonNumber, firstEpNum, true);
      },
      idFromStart);
  menu.Bind(wxEVT_MENU,
            [this, mediaKey](wxCommandEvent &) { OnSeasonSelected(mediaKey, 0); },
            idEpisodes);
  menu.Bind(wxEVT_MENU,
            [this, seriesId](wxCommandEvent &) {
              ToggleSeriesInList(seriesId, true);
              PopulateSeasonsCards();
            },
            idFav);
  menu.Bind(wxEVT_MENU,
            [this, seriesId](wxCommandEvent &) {
              ToggleSeriesInList(seriesId, false);
              PopulateSeasonsCards();
            },
            idWatch);

  PopupMenu(&menu, ScreenToClient(screenPos));
}

void SeriesPanel::PopulateEpisodesList(int seasonNumber) {
  if (!m_episodesList)
    return;

  m_episodesList->DeleteAllItems();
  m_currentEpisodes.clear();

  auto *db = GetDb();
  if (!db)
    return;

  m_currentEpisodes = db->GetEpisodes(m_currentSeriesId, seasonNumber);

  for (size_t i = 0; i < m_currentEpisodes.size(); ++i) {
    const auto &e = m_currentEpisodes[i];

    const wxString numStr =
        wxString::Format("%d", e.episodeNum > 0 ? e.episodeNum : (int)i + 1);
    const wxString title =
        e.title.empty() ? _U("(Untitled)") : wxString::FromUTF8(e.title);
    const wxString duration = FormatEpisodeDuration(e.infoJson);
    const wxString date = FormatEpisodeDate(e.added);

    wxVector<wxVariant> row;
    row.push_back(wxVariant(numStr));
    row.push_back(wxVariant(title));
    row.push_back(wxVariant(duration));
    row.push_back(wxVariant(date));

    m_episodesList->AppendItem(row, static_cast<wxUIntPtr>(i));
  }

  m_episodesPage->Layout();
  UpdateEpisodeResumeHint();
}

void SeriesPanel::UpdateEpisodeResumeHint() {
  if (!m_episodesResumeHint)
    return;
  wxString text;
  auto *db = GetDb();
  if (db && m_currentSeriesId > 0) {
    int rSeason = 1, rEpisode = 1;
    const auto pos =
        db->GetSeriesResumePoint(m_currentSeriesId, &rSeason, &rEpisode);
    if (pos.hasPosition() && !pos.finished &&
        rSeason == m_currentSeasonNumber && rEpisode > 0) {
      for (const auto &e : m_currentEpisodes) {
        if (e.episodeNum == rEpisode) {
          text = wxString::Format(_U("Current episode %d"), rEpisode);
          break;
        }
      }
    }
  }
  m_episodesResumeHint->SetLabel(text);
  m_episodesResumeHint->Show(!text.IsEmpty());
  if (m_episodesPage)
    m_episodesPage->Layout();
}

void SeriesPanel::FocusFirstOnDrill(Level level) {
  CallAfter([weak = wxWeakRef<SeriesPanel>(this), level]() {
    auto *s = weak.get();
    if (!s || s->IsBeingDeleted() || s->m_level != level)
      return;
    if (level == Level::Seasons) {
      if (s->m_seasonsCards)
        s->m_seasonsCards->FocusFirst();
    } else if (level == Level::Episodes) {
      if (s->m_episodesList && s->m_episodesList->GetItemCount() > 0) {
        s->m_episodesList->SelectRow(0);
        s->m_episodesList->SetFocus();
      }
    }
  });
}

void SeriesPanel::OnEpisodeActivated(wxDataViewEvent &evt) {
  wxDataViewItem item = evt.GetItem();
  if (!item.IsOk())
    return;

  const wxUIntPtr data = m_episodesList->GetItemData(item);
  const size_t idx = static_cast<size_t>(data);
  if (idx >= m_currentEpisodes.size())
    return;

  PlayEpisode(m_currentEpisodes[idx]);
}

void SeriesPanel::OnEpisodeContextMenu(wxDataViewEvent &evt) {
  if (!m_episodesList)
    return;
  wxDataViewItem item = evt.GetItem();
  if (!item.IsOk())
    return;
  const size_t idx = static_cast<size_t>(m_episodesList->GetItemData(item));
  if (idx >= m_currentEpisodes.size())
    return;
  const xtream::XtreamDatabase::Episode ep = m_currentEpisodes[idx];

  double resumePos = 0.0;
  if (auto *db = GetDb()) {
    const auto saved = db->GetPlaybackPosition("episode:" + ep.id);
    if (saved.hasPosition() && !saved.finished && saved.position >= 10.0)
      resumePos = saved.position;
  }

  wxMenu menu;
  const int idPlay = wxNewId();
  const int idFromStart = wxNewId();
  const int idCopy = wxNewId();
  menu.Append(idPlay, resumePos > 0.0
                          ? wxString::Format(_U("Continue from %s"),
                                             FormatSecondsShort(resumePos))
                          : _U("Play"));
  menu.Append(idFromStart, _U("Play from beginning"));
  menu.AppendSeparator();
  menu.Append(idCopy, _U("Copy URL"));

  menu.Bind(wxEVT_MENU, [this, ep](wxCommandEvent &) { PlayEpisode(ep, false); },
            idPlay);
  menu.Bind(wxEVT_MENU, [this, ep](wxCommandEvent &) { PlayEpisode(ep, true); },
            idFromStart);
  menu.Bind(wxEVT_MENU,
            [this, ep](wxCommandEvent &) {
              Playlist *pl = GetCurrentPlaylist();
              auto *client = GetClient();
              if (!pl || !client)
                return;
              const std::string url =
                  client->BuildSeriesEpisodeUrl(*pl, ep.id, ep.containerExt);
              if (url.empty())
                return;
              if (wxTheClipboard->Open()) {
                wxTheClipboard->SetData(
                    new wxTextDataObject(wxString::FromUTF8(url)));
                wxTheClipboard->Close();
              }
            },
            idCopy);

  m_episodesList->PopupMenu(&menu);
}

void SeriesPanel::PlayEpisode(const xtream::XtreamDatabase::Episode &episode,
                              bool fromBeginning) {
  auto *pl = GetCurrentPlaylist();
  auto *client = GetClient();
  auto *db = GetDb();
  if (!pl || !client || !m_mainFrame)
    return;

  const std::string url =
      client->BuildSeriesEpisodeUrl(*pl, episode.id, episode.containerExt);
  if (url.empty()) {
    if (!m_mainFrame->IsBeingDeleted())
      m_mainFrame->SetStatusText(_U("Cannot build episode URL."), 0);
    return;
  }

  int64_t streamId = 0;
  try {
    streamId = std::stoll(episode.id);
  } catch (...) {
    streamId = 0;
  }

  const std::string mediaKey = "episode:" + episode.id;
  double startPosition = 0.0;
  if (!fromBeginning && db) {
    const auto saved = db->GetPlaybackPosition(mediaKey);
    if (saved.hasPosition() && !saved.finished && saved.position >= 10.0) {
      int rewind = 15;
      if (auto *cfg = m_mainFrame->getConfigManager())
        rewind = cfg->getInt("xtream_resume_rewind_sec", 15);
      if (rewind < 5)
        rewind = 5;
      if (rewind > 30)
        rewind = 30;
      startPosition = saved.position - static_cast<double>(rewind);
      if (startPosition < 0.0)
        startPosition = 0.0;
      LOG_DEBUG("SeriesPanel: resume %s from %.1f (saved %.1f)",
                mediaKey.c_str(), startPosition, saved.position);
    }
  }

  m_playingSeriesId = m_currentSeriesId;
  m_playingSeason = m_currentSeasonNumber;
  m_playingEpisodeId = episode.id;

  Channel ch;
  ch.setName(episode.title.empty()
                 ? std::string(wxString::Format(_U("Episode %d"),
                                                episode.episodeNum)
                                   .utf8_str().data())
                 : episode.title);
  ch.setUrl(url);
  ch.setPlaylistName(pl->getTitle());
  ch.setMediaType(MediaType::Episode);
  ch.setStreamId(streamId);

  // Устанавливаем источник для возврата при отсутствии след. эпизода
  if (m_mainFrame && m_mainFrame->getSeriesPageIdx() != wxNOT_FOUND) {
    m_mainFrame->getVideoPanel()->m_playbackSource = m_mainFrame->getSeriesPage();
  }

  // любой старт playback (info-button, double-click/Enter, auto-next,
  // EpisodesList) помечает VodInfo как потенциально устаревший. Уровень
  // не проверяем: возврат обрабатывается либо в OnActivated (SeriesList
  // уже активен), либо в PopAndRestore (пользователь дойдёт Back до него).
  m_playedFromList = true;
  m_playedFromListId = m_currentSeriesId;

  m_mainFrame->PlayChannel(ch, startPosition, mediaKey);
}

void SeriesPanel::OnBackClicked(wxCommandEvent &) { GoBack(); }

void SeriesPanel::RebuildBreadcrumbs() {
  RebuildSeasonsBreadcrumb();
  RebuildEpisodesBreadcrumb();
}

void SeriesPanel::AddBreadcrumbSegment(wxBoxSizer *sizer, wxWindow *parent,
                                       const wxString &text,
                                       const std::function<void()> &action) {
  auto *lbl = new wxStaticText(parent, wxID_ANY, text);
  wxFont f = lbl->GetFont();
  f.SetWeight(wxFONTWEIGHT_BOLD);
  if (action) {
    f.SetUnderlined(true);
    lbl->SetFont(f);
    lbl->Bind(wxEVT_LEFT_DOWN, [action](wxMouseEvent &) { action(); });
  } else {
    lbl->SetFont(f);
  }
  sizer->Add(lbl, 0, wxALIGN_CENTER_VERTICAL);
}

void SeriesPanel::AddBreadcrumbSeparator(wxBoxSizer *sizer, wxWindow *parent) {
  auto *sep = new wxStaticText(parent, wxID_ANY, wxString::FromUTF8(" / "));
  wxFont f = sep->GetFont();
  f.SetWeight(wxFONTWEIGHT_NORMAL);
  sep->SetFont(f);
  sep->SetForegroundColour(
      wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
  sizer->Add(sep, 0, wxALIGN_CENTER_VERTICAL);
}

void SeriesPanel::RebuildSeasonsBreadcrumb() {
  if (!m_seasonsBreadcrumbSizer || !m_seasonsPage)
    return;

  m_seasonsBreadcrumbSizer->Clear(true);

  const wxString name =
      m_currentSeriesName.empty() ? _U("No name") : m_currentSeriesName;

  AddBreadcrumbSegment(m_seasonsBreadcrumbSizer, m_seasonsPage, _U("Series"),
                       [this]() { GoBackToLevel(Level::SeriesList); });
  AddBreadcrumbSeparator(m_seasonsBreadcrumbSizer, m_seasonsPage);
  AddBreadcrumbSegment(m_seasonsBreadcrumbSizer, m_seasonsPage, name, {});

  if (m_seasonsHeaderName)
    m_seasonsHeaderName->SetLabel(name);
  m_seasonsPage->Layout();
}

void SeriesPanel::RebuildEpisodesBreadcrumb() {
  if (!m_episodesBreadcrumbSizer || !m_episodesPage)
    return;

  m_episodesBreadcrumbSizer->Clear(true);

  const wxString name =
      m_currentSeriesName.empty() ? _U("No name") : m_currentSeriesName;
  const wxString seasonLabel =
      (m_currentSeasonNumber == 0)
          ? _U("Specials")
          : wxString::Format(_U("Season %d"), m_currentSeasonNumber);

  AddBreadcrumbSegment(m_episodesBreadcrumbSizer, m_episodesPage,
                       _U("Series"), [this]() {
                         GoBackToLevel(Level::SeriesList);
                       });
  AddBreadcrumbSeparator(m_episodesBreadcrumbSizer, m_episodesPage);
  AddBreadcrumbSegment(m_episodesBreadcrumbSizer, m_episodesPage, name,
                       [this]() { GoBackToLevel(Level::Seasons); });
  AddBreadcrumbSeparator(m_episodesBreadcrumbSizer, m_episodesPage);
  AddBreadcrumbSegment(m_episodesBreadcrumbSizer, m_episodesPage, seasonLabel,
                       {});

  if (m_episodesHeaderName)
    m_episodesHeaderName->SetLabel(name);
  m_episodesPage->Layout();
}

void SeriesPanel::OnRefreshCatalog(wxCommandEvent &) {
  if (m_refreshing)
    return;

  Playlist *pl = GetCurrentPlaylist();
  if (!pl || !pl->isXtream())
    return;
  auto *mgr = m_mainFrame ? m_mainFrame->getPlaylistManager() : nullptr;
  if (!mgr)
    return;

  m_refreshing = true;
  SetBusy(true);

  // Stage 8.4: placeholder for the empty-cards case. If cards already
  // present — leave them, no flicker.
  const bool hadCards = m_cards && !m_cards->GetMediaKey(0).empty();
  if (!hadCards && m_cards)
    m_cards->SetEmptyMessage(_U("Loading catalog…"));

  const std::string plUuid = pl->getUniqueId();
  wxWeakRef<SeriesPanel> weakThis(this);
  MainFrame *mf = m_mainFrame;

  const bool started = mgr->RefreshCatalogAsync(
      plUuid, /*mask=*/4,
      [weakThis, mf, plUuid,
       hadCards](const std::string &uuid, int okMask,
                 const PlaylistManager::LiveRefreshResult &) {
        auto *s = weakThis.get();
        if (!s || s->IsBeingDeleted())
          return;
        Playlist *cur = s->GetCurrentPlaylist();
        if (!cur || cur->getUniqueId() != uuid)
          return;

        s->m_refreshing = false;
        s->SetBusy(false);

        const bool ok = (okMask & 4) != 0;

        if (mf && !mf->IsBeingDeleted()) {
          mf->SetStatusText(ok ? _U("Series: catalog refreshed.")
                               : _U("Series: catalog refresh failed."),
                            0);
        }

        if (!ok) {
          // Error placeholder only when there were no cards.
          if (!hadCards && s->m_cards)
            s->m_cards->SetEmptyMessage(_U(
                "Failed to load catalog. Use \"Refresh catalog\" to retry."));
          return;
        }

        s->PopulateCategories();
        if (!s->m_categoryIds.empty()) {
          const bool keep = std::find(s->m_categoryIds.begin(),
                                      s->m_categoryIds.end(),
                                      s->m_currentCategoryId) !=
                            s->m_categoryIds.end();
          if (!keep)
            s->m_currentCategoryId = s->m_categoryIds[0];
          // PopulateCategories всегда ставит SetSelection(0) — синхронизируем.
          for (size_t i = 0; i < s->m_categoryIds.size(); ++i)
            if (s->m_categoryIds[i] == s->m_currentCategoryId) {
              if (s->m_categoryChoice)
                s->m_categoryChoice->SetSelection(static_cast<int>(i));
              break;
            }
          s->LoadSeriesPage(true);
          s->CallAfter([weakThis]() {
            auto *s2 = weakThis.get();
            if (s2 && !s2->IsBeingDeleted())
              s2->ConsumePendingFocus();
          });
        }
      });

  if (!started) {
    // Слот занят (идёт авто-refresh того же ПЛ) — плейсхолдер снят,
    // честный статус, дубля нет.
    m_refreshing = false;
    SetBusy(false);
    if (!hadCards && m_cards)
      m_cards->SetEmptyMessage(wxString());
    if (mf && !mf->IsBeingDeleted())
      mf->SetStatusText(_U("Series: catalog update already in progress."), 0);
  }
}

void SeriesPanel::OnModeAll(wxCommandEvent &) {
  SetSeriesListMode(SeriesListMode::All);
}

void SeriesPanel::OnModeFavorites(wxCommandEvent &) {
  SetSeriesListMode(SeriesListMode::Favorites);
}

void SeriesPanel::OnModeWatchlist(wxCommandEvent &) {
  SetSeriesListMode(SeriesListMode::Watchlist);
}

void SeriesPanel::SetSeriesListMode(SeriesListMode mode) {
  m_listMode = mode;

  if (m_modeAllBtn) {
    m_modeAllBtn->SetValue(mode == SeriesListMode::All);
    m_modeFavBtn->SetValue(mode == SeriesListMode::Favorites);
    m_modeWatchBtn->SetValue(mode == SeriesListMode::Watchlist);
    m_modeAllBtn->Enable(true);
    m_modeFavBtn->Enable(true);
    m_modeWatchBtn->Enable(true);
  }

  if (m_categoryChoice)
    m_categoryChoice->Enable(mode == SeriesListMode::All &&
                             m_searchQuery.empty());

  switch (mode) {
  case SeriesListMode::All:
    LoadSeriesPage(true);
    break;
  case SeriesListMode::Favorites:
    LoadSeriesFavorites();
    break;
  case SeriesListMode::Watchlist:
    LoadSeriesWatchlist();
    break;
  }
}

void SeriesPanel::LoadSeriesFavorites() {
  Playlist *pl = GetCurrentPlaylist();
  auto *db = GetDb();
  if (!pl || !db || !m_cards)
    return;

  const auto list =
      db->GetSeriesByList(xtream::XtreamDatabase::ListType::Favorites, 1000);

  const auto watchSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Watchlist);

  std::vector<PosterItem> items;
  items.reserve(list.size());
  for (const auto &s : list) {
    PosterItem item;
    item.mediaKey = "series:" + std::to_string(s.seriesId);
    item.name = s.name;
    item.posterUrl = s.coverUrl;
    item.rating = s.rating;
    item.releaseYear = ParseReleaseYear(s.releaseDate);
    item.added = s.lastModified;
    item.isFavorite = true;
    item.isWatchlist = watchSet.count(item.mediaKey) > 0;
    items.push_back(std::move(item));
  }

  m_cards->SetItems(std::move(items));
  m_cards->SetPlaylistName(pl->getTitle());
  ApplySort();
  m_cards->SetEmptyMessage(m_cards->GetMediaKey(0).empty() ? _U("No favorites")
                                                           : wxString());

  UpdateInfoLabel();

  m_cards->SetTotalCount(m_cards->GetChannels().size());

  m_seriesListPage->Layout();
}

void SeriesPanel::LoadSeriesWatchlist() {
  Playlist *pl = GetCurrentPlaylist();
  auto *db = GetDb();
  if (!pl || !db || !m_cards)
    return;

  const auto list =
      db->GetSeriesByList(xtream::XtreamDatabase::ListType::Watchlist, 1000);

  const auto favSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Favorites);

  std::vector<PosterItem> items;
  items.reserve(list.size());
  for (const auto &s : list) {
    PosterItem item;
    item.mediaKey = "series:" + std::to_string(s.seriesId);
    item.name = s.name;
    item.posterUrl = s.coverUrl;
    item.rating = s.rating;
    item.releaseYear = ParseReleaseYear(s.releaseDate);
    item.added = s.lastModified;
    item.isFavorite = favSet.count(item.mediaKey) > 0;
    item.isWatchlist = true;
    items.push_back(std::move(item));
  }

  m_cards->SetItems(std::move(items));
  m_cards->SetPlaylistName(pl->getTitle());
  ApplySort();
  m_cards->SetEmptyMessage(
      m_cards->GetMediaKey(0).empty() ? _U("Watchlist is empty") : wxString());

  UpdateInfoLabel();

  m_cards->SetTotalCount(m_cards->GetChannels().size());

  m_seriesListPage->Layout();
}

void SeriesPanel::ReloadSeriesView() {
  if (!m_cards)
    return;
  if (!m_searchQuery.empty())
    ApplySearch(m_searchQuery);
  else
    SetSeriesListMode(m_listMode);
}

void SeriesPanel::ToggleSeriesInList(int64_t seriesId, bool favorites) {
  if (seriesId <= 0)
    return;

  auto *db = GetDb();
  if (!db)
    return;

  const std::string mediaKey = "series:" + std::to_string(seriesId);
  const auto lt = favorites ? xtream::XtreamDatabase::ListType::Favorites
                            : xtream::XtreamDatabase::ListType::Watchlist;

  if (db->IsInList(mediaKey, lt))
    db->RemoveFromList(mediaKey, lt);
  else
    db->AddToList(mediaKey, lt);

  LOG_DEBUG("SeriesPanel: ToggleSeriesInList %s %s", mediaKey.c_str(),
            favorites ? "fav" : "watch");
}

void SeriesPanel::OnSeriesShowContextMenu(const std::string &mediaKey,
                                          const wxPoint &screenPos) {
  const int64_t seriesId = ParseSeriesMediaKey(mediaKey);
  if (seriesId <= 0)
    return;
  auto *db = GetDb();
  if (!db)
    return;
  const bool isFav =
      db->IsInList(mediaKey, xtream::XtreamDatabase::ListType::Favorites);
  const bool isWatch =
      db->IsInList(mediaKey, xtream::XtreamDatabase::ListType::Watchlist);

  int rSeason = 1, rEpisode = 1;
  const auto pos = db->GetSeriesResumePoint(seriesId, &rSeason, &rEpisode);
  const bool hasResume = pos.hasPosition() && !pos.finished;

  wxMenu menu;
  const int idPlay = wxNewId();
  const int idFromStart = wxNewId();
  const int idSeasons = wxNewId();
  const int idFav = wxNewId();
  const int idWatch = wxNewId();

  menu.Append(idPlay,
              hasResume
                  ? wxString::Format(_U("Continue season %d, episode %d"),
                                     rSeason, rEpisode)
                  : _U("Play"));
  if (hasResume)
    menu.Append(idFromStart, _U("Play from beginning"));
  menu.AppendSeparator();
  menu.Append(idSeasons, _U("Seasons"));
  menu.AppendSeparator();
  menu.Append(idFav,
              isFav ? _U("Remove from favorites") : _U("Add to favorites"));
  menu.Append(idWatch,
              isWatch ? _U("Remove from watchlist") : _U("Add to watchlist"));

  menu.Bind(wxEVT_MENU,
            [this, seriesId, rSeason, rEpisode](wxCommandEvent &) {
              OnSeriesPlayEpisode(seriesId, rSeason, rEpisode, false);
            },
            idPlay);
  if (hasResume) {
    menu.Bind(wxEVT_MENU,
              [this, seriesId, rSeason, rEpisode](wxCommandEvent &) {
                OnSeriesPlayEpisode(seriesId, rSeason, rEpisode, true);
              },
              idFromStart);
  }
  menu.Bind(wxEVT_MENU,
            [this, mediaKey](wxCommandEvent &) { OnSeriesSelected(mediaKey, 0); },
            idSeasons);
  menu.Bind(wxEVT_MENU,
            [this, seriesId](wxCommandEvent &) {
              ToggleSeriesInList(seriesId, /*favorites=*/true);
              ReloadSeriesView();
            },
            idFav);
  menu.Bind(wxEVT_MENU,
            [this, seriesId](wxCommandEvent &) {
              ToggleSeriesInList(seriesId, /*favorites=*/false);
              ReloadSeriesView();
            },
            idWatch);

  PopupMenu(&menu, ScreenToClient(screenPos));
}

void SeriesPanel::OnEscapeKey(wxKeyEvent &evt) {
  if (evt.GetKeyCode() != WXK_ESCAPE) {
    evt.Skip();
    return;
  }
  if (m_level == Level::SeriesList) {
    evt.Skip();
    return;
  }
  GoBack();
  evt.StopPropagation();
}

void SeriesPanel::OnSearchChanged(wxCommandEvent &evt) {
  evt.Skip();
  m_searchDebounce.Stop();
  m_searchDebounce.StartOnce(300);
}

void SeriesPanel::OnSearchDebounce(wxTimerEvent &) {
  if (!m_search)
    return;

  const wxString q = m_search->GetValue().Trim();
  const std::string qLower = std::string(q.Lower().utf8_str().data());

  if (qLower == m_searchQuery)
    return;
  m_searchQuery = qLower;

  if (qLower.empty()) {
    if (m_sortChoice)
      m_sortChoice->Enable(true);
    if (m_modeAllBtn) {
      m_modeAllBtn->Enable(true);
      m_modeFavBtn->Enable(true);
      m_modeWatchBtn->Enable(true);
    }
    SetSeriesListMode(m_listMode);
  } else {
    ApplySearch(qLower);
  }
}

void SeriesPanel::ApplySearch(const std::string &queryLower) {
  auto *db = GetDb();
  Playlist *pl = GetCurrentPlaylist();
  if (!db || !pl || !m_cards)
    return;

  const auto list = db->SearchSeries(queryLower, 200);

  const auto favSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Favorites);
  const auto watchSet =
      LoadListSet(db, xtream::XtreamDatabase::ListType::Watchlist);

  std::vector<PosterItem> items;
  items.reserve(list.size());
  for (const auto &s : list) {
    PosterItem item;
    item.mediaKey = "series:" + std::to_string(s.seriesId);
    item.name = s.name;
    item.posterUrl = s.coverUrl;
    item.rating = s.rating;
    item.releaseYear = ParseReleaseYear(s.releaseDate);
    item.added = s.lastModified;
    item.isFavorite = favSet.count(item.mediaKey) > 0;
    item.isWatchlist = watchSet.count(item.mediaKey) > 0;
    items.push_back(std::move(item));
  }

  m_cards->SetItems(std::move(items));
  m_cards->SetPlaylistName(pl->getTitle());
  ApplySort();
  m_cards->SetEmptyMessage(m_cards->GetMediaKey(0).empty() ? _U("Nothing found")
                                                           : wxString());
  UpdateInfoLabel();

  m_cards->SetTotalCount(m_cards->GetChannels().size());

  if (m_categoryChoice)
    m_categoryChoice->Disable();
  if (m_modeAllBtn) {
    m_modeAllBtn->Disable();
    m_modeFavBtn->Disable();
    m_modeWatchBtn->Disable();
  }

  m_seriesListPage->Layout();
}

void SeriesPanel::OnSortChanged(wxCommandEvent &evt) {
  const int sel = m_sortChoice ? m_sortChoice->GetSelection() : 0;
  switch (sel) {
  case 0:
    m_sortMode = SeriesSortMode::Default;
    break;
  case 1:
    m_sortMode = SeriesSortMode::NameAsc;
    break;
  case 2:
    m_sortMode = SeriesSortMode::NameDesc;
    break;
  case 3:
    m_sortMode = SeriesSortMode::RatingDesc;
    break;
  default:
    m_sortMode = SeriesSortMode::Default;
    break;
  }

  if (m_sortMode == SeriesSortMode::Default) {
    if (m_searchQuery.empty())
      LoadSeriesPage(true);
    else
      ApplySearch(m_searchQuery);
    evt.Skip();
    return;
  }

  ApplySort();
  evt.Skip();
}

void SeriesPanel::ApplySort() {
  if (!m_cards)
    return;

  PosterCards::SortComparator cmp;
  switch (m_sortMode) {
  case SeriesSortMode::Default:
    return;
  case SeriesSortMode::NameAsc:
    cmp = [](const PosterItem &a, const PosterItem &b) {
      return wxString::FromUTF8(a.name).CmpNoCase(wxString::FromUTF8(b.name)) <
             0;
    };
    break;
  case SeriesSortMode::NameDesc:
    cmp = [](const PosterItem &a, const PosterItem &b) {
      return wxString::FromUTF8(a.name).CmpNoCase(wxString::FromUTF8(b.name)) >
             0;
    };
    break;
  case SeriesSortMode::RatingDesc:
    cmp = [](const PosterItem &a, const PosterItem &b) {
      return a.rating > b.rating;
    };
    break;
  }

  m_cards->SortItems(cmp);
}

void SeriesPanel::ClearPlayingState() {
  m_playingSeriesId = 0;
  m_playingSeason = 0;
  m_playingEpisodeId.clear();
}

void SeriesPanel::OnPlaybackEnded() {
  if (m_playingEpisodeId.empty() || m_playingSeriesId <= 0)
    return;

  PlayNextEpisode();
}

void SeriesPanel::PlayNextEpisode() {
  auto *db = GetDb();
  if (!db || m_playingSeriesId <= 0)
    return;

  auto currentEpisodes = db->GetEpisodes(m_playingSeriesId, m_playingSeason);

  // Найти текущий по id, взять следующий
  std::string nextId;
  int nextSeason = m_playingSeason;
  int nextEpNum = 0;

  size_t currentIdx = SIZE_MAX;
  for (size_t i = 0; i < currentEpisodes.size(); ++i) {
    if (currentEpisodes[i].id == m_playingEpisodeId) {
      currentIdx = i;
      break;
    }
  }

  if (currentIdx != SIZE_MAX && currentIdx + 1 < currentEpisodes.size()) {
    nextId = currentEpisodes[currentIdx + 1].id;
    nextEpNum = currentEpisodes[currentIdx + 1].episodeNum;
  } else {
    // Сезон кончился — взять первый эпизод следующего сезона.
    const auto seasons = db->GetSeasons(m_playingSeriesId);
    bool foundCurrent = false;
    for (const auto &s : seasons) {
      if (foundCurrent) {
        const auto eps = db->GetEpisodes(m_playingSeriesId, s.seasonNumber);
        if (!eps.empty()) {
          nextId = eps[0].id;
          nextSeason = s.seasonNumber;
          nextEpNum = eps[0].episodeNum;
          break;
        }
      }
      if (s.seasonNumber == m_playingSeason)
        foundCurrent = true;
    }
  }

  if (nextId.empty()) {
    LOG_INFO("SeriesPanel: no next episode after %s (season %d)",
             m_playingEpisodeId.c_str(), m_playingSeason);
    if (m_mainFrame && !m_mainFrame->IsBeingDeleted())
      m_mainFrame->SetStatusText(_U("Season finished."), 0);
    ClearPlayingState();

    // Возврат на вкладку Series при отсутствии след. эпизода
    const int seriesIdx = m_mainFrame ? m_mainFrame->getSeriesPageIdx()
                                      : wxNOT_FOUND;
    if (seriesIdx != wxNOT_FOUND) {
      m_mainFrame->getNotebook()->SetSelection(seriesIdx);
    }
    return;
  }

  // Найти полный Episode объект
  const auto nextEps = db->GetEpisodes(m_playingSeriesId, nextSeason);
  const xtream::XtreamDatabase::Episode *nextEp = nullptr;
  for (const auto &e : nextEps) {
    if (e.id == nextId) {
      nextEp = &e;
      break;
    }
  }

  if (!nextEp) {
    LOG_WARN("SeriesPanel: next episode %s not found", nextId.c_str());
    ClearPlayingState();
    return;
  }

  LOG_INFO("SeriesPanel: auto-next %s -> %s (S%dE%d)",
           m_playingEpisodeId.c_str(), nextId.c_str(), nextSeason, nextEpNum);

  // Выравниваем drill-контекст по играющему сериалу.
  m_currentSeriesId = m_playingSeriesId;
  m_currentSeriesName =
      wxString::FromUTF8(db->GetSeries(m_playingSeriesId).name);
  m_currentSeasonNumber = nextSeason;
  PopulateEpisodesList(nextSeason);
  RebuildBreadcrumbs();

  PlayEpisode(*nextEp);
}

void SeriesPanel::FocusSearch() {
  if (m_search) {
    m_search->SetFocus();
    m_search->SelectAll();
  }
}

void SeriesPanel::UpdateInfoLabel() {
  if (!m_infoLabel)
    return;

  Playlist *pl = GetCurrentPlaylist();
  if (!pl || !pl->isXtream()) {
    m_infoLabel->SetLabel("");
    return;
  }

  const size_t count = m_cards ? m_cards->GetChannels().size() : 0;

  wxString view;
  if (!m_searchQuery.empty()) {
    view = wxString::Format(_U("Search \"%s\""),
                            wxString::FromUTF8(m_searchQuery));
  } else if (m_listMode == SeriesListMode::Favorites) {
    view = _U("Favorites");
  } else if (m_listMode == SeriesListMode::Watchlist) {
    view = _U("Watchlist");
  } else if (m_currentCategoryId == kRecentlyAddedCategoryId) {
    view = _U("Recently Added");
  } else if (m_currentCategoryId == kAllCategoryId) {
    view = _U("All series");
  } else {
    int idx = -1;
    for (size_t i = 0; i < m_categoryIds.size(); ++i) {
      if (m_categoryIds[i] == m_currentCategoryId) {
        idx = static_cast<int>(i);
        break;
      }
    }
    if (idx >= 0 && m_categoryChoice &&
        idx < static_cast<int>(m_categoryChoice->GetCount()))
      view = m_categoryChoice->GetString(idx);
  }

  wxString info;
  if (!view.IsEmpty())
    info = wxString::Format(_U("%s (%zu)"), view, count);

  const wxString acc = MainFrame::FormatAccountInfoShort(pl);
  if (!acc.IsEmpty()) {
    if (!info.IsEmpty())
      info += _U(" \xC2\xB7 ");
    info += acc;
  }

  m_infoLabel->SetLabel(info);
  if (wxWindow *p = m_infoLabel->GetParent())
    p->Layout();
}

void SeriesPanel::RestoreNavigationState(int64_t seriesId, int seasonNumber,
                                         int level) {
  if (seriesId <= 0 || level < 0 || level > 2)
    return;

  auto *db = GetDb();
  if (!db)
    return;

  auto series = db->GetSeries(seriesId);
  if (series.seriesId == 0)
    return;

  m_currentSeriesId = seriesId;
  m_currentSeriesName = wxString::FromUTF8(series.name);
  m_currentSeasonNumber = seasonNumber;

  const auto seasons = db->GetSeasons(seriesId);
  if (seasons.empty()) {
    LOG_WARN("RestoreNavigationState: no seasons for series %lld",
             static_cast<long long>(seriesId));
    return;
  }

  m_currentSeasons = seasons;

  if (level == 0)
    return;

  // Восстановление "прошло": блокируем m_navStack.clear() в OnActivated()
  // на первой активации, иначе восстановленный стек будет стёрт.
  m_activatedOnce = true;

  // Синтетический стек, эквивалентный тому, что пушит PushCurrentState()
  // при обычном drill-down. Нужен, чтобы Back/Esc/крошки работали после
  // восстановления.
  m_navStack.clear();
  {
    SeriesNavState root;
    root.level = static_cast<int>(Level::SeriesList);
    root.categoryId = m_currentCategoryId;
    m_navStack.push_back(std::move(root));
  }

  PopulateSeasonsCards();

  if (level == 1) {
    RebuildBreadcrumbs();
    GoToLevel(Level::Seasons);
    return;
  }

  const auto episodes = db->GetEpisodes(seriesId, seasonNumber);
  if (episodes.empty()) {
    RebuildBreadcrumbs();
    GoToLevel(Level::Seasons);
    return;
  }

  {
    SeriesNavState seasonsState;
    seasonsState.level = static_cast<int>(Level::Seasons);
    seasonsState.seriesId = seriesId;
    seasonsState.seriesName = m_currentSeriesName;
    seasonsState.seasonNumber = seasonNumber;
    seasonsState.categoryId = m_currentCategoryId;
    m_navStack.push_back(std::move(seasonsState));
  }

  m_currentEpisodes = episodes;
  PopulateEpisodesList(seasonNumber);
  RebuildBreadcrumbs();
  GoToLevel(Level::Episodes);

  // Mark successful restoration so OnActivated() doesn't reload
  // the SeriesList (which would overwrite restored state,
  // especially for Favorites/Watchlist modes).
  m_restoredState = true;
  LOG_INFO("RestoreNavigationState: SUCCESS level=%d navStack.size=%zu",
           static_cast<int>(m_level), m_navStack.size());
}

// ---------------------------------------------------------------------------
// Logo loading pause/resume (called from MainFrame when user toggles logos)
// ---------------------------------------------------------------------------
void SeriesPanel::PauseLogoLoading() {
  if (m_cards) {
    m_cards->PauseLogoLoading();
    m_cards->InvalidateAll();
    m_cards->RefreshCards();
  }
  if (m_seasonsCards) {
    m_seasonsCards->PauseLogoLoading();
    m_seasonsCards->InvalidateAll();
    m_seasonsCards->RefreshCards();
  }
}

// Fix asymmetry with PauseLogoLoading: invalidate+refresh on resume so
// placeholder tiles are replaced by actual posters immediately.
void SeriesPanel::ResumeLogoLoading() {
  if (m_cards) {
    m_cards->ResumeLogoLoading();
    m_cards->InvalidateAll();
    m_cards->RefreshCards();
  }
  if (m_seasonsCards) {
    m_seasonsCards->ResumeLogoLoading();
    m_seasonsCards->InvalidateAll();
    m_seasonsCards->RefreshCards();
  }
}

void SeriesPanel::OnSeriesInfoSelected(const std::string &mediaKey,
                                       size_t /*index*/) {
  const int64_t seriesId = ParseSeriesMediaKey(mediaKey);
  if (seriesId <= 0 || !m_infoPanel)
    return;
  // Инвариант: выделенный в info сериал = текущий (drill-контекст).
  m_currentSeriesId = seriesId;
  if (auto *db = GetDb())
    m_currentSeriesName = wxString::FromUTF8(db->GetSeries(seriesId).name);
  // «Уже показан» ≠ «показ провалился»: после ошибки повторный клик
  // обязан ретраить fetch — панель обещает это текстом.
  if (m_infoSeriesId != seriesId || !m_infoShownOk) {
    m_infoSeriesId = seriesId;
    if (ShowSeriesInfoFromDb(seriesId))
      return;
    m_pendingInfoSeriesId = seriesId;
    m_infoDebounce.StartOnce(200);
  }
}

bool SeriesPanel::ShowSeriesInfoFromDb(int64_t seriesId) {
  m_infoShownOk = false;
  if (seriesId <= 0 || !m_infoPanel)
    return false;

  auto *db = GetDb();
  Playlist *pl = GetCurrentPlaylist();
  if (!db || !pl)
    return false;

  const auto series = db->GetSeries(seriesId);
  m_infoSeriesName = wxString::FromUTF8(series.name);

  int rSeason = 1, rEpisode = 1;
  const auto pos = db->GetSeriesResumePoint(seriesId, &rSeason, &rEpisode);
  VodInfoSeries::ResumeInfo resume;
  resume.hasResume = pos.hasPosition() && !pos.finished;
  resume.season = rSeason;
  resume.episode = rEpisode;

  const std::string infoJson = db->GetSeriesInfoJson(seriesId);

  // Count seasons and episodes.
  const auto seasons = db->GetSeasons(seriesId);
  int seasonCount = static_cast<int>(seasons.size());
  int episodeCount = 0;
  for (const auto &s : seasons) {
    episodeCount +=
        static_cast<int>(db->GetEpisodes(seriesId, s.seasonNumber).size());
  }
  m_infoPanel->SetSeasonEpisodeCounts(seasonCount, episodeCount);

  m_infoPanel->SetSeries(series, infoJson, pl->getTitle(), resume);
  m_infoShownOk = !infoJson.empty();
  return m_infoShownOk;
}

void SeriesPanel::OnInfoDebounceTick(wxTimerEvent &) {
  m_infoDebounce.Stop();

  // Элемент больше не текущий (переход, Reset, сменa ПЛ) — pending неактуален.
  if (m_pendingInfoSeriesId == 0 || m_pendingInfoSeriesId != m_infoSeriesId) {
    m_pendingInfoSeriesId = 0;
    return;
  }
  const int64_t seriesId = m_pendingInfoSeriesId;

  // Перепроверка кеша: infoJson мог заполниться, пока шёл таймер
  // (например, DrillIntoSeries по тому же сериалу).
  if (ShowSeriesInfoFromDb(seriesId)) {
    m_pendingInfoSeriesId = 0;
    return;
  }

  // Слот занят: pending остаётся, стартует по завершении текущего fetch'а.
  if (m_activeInfoFetchId != 0)
    return;

  m_infoPanel->ShowStatusMessage(_U("Loading…"));
  m_pendingInfoSeriesId = 0;
  m_activeInfoFetchId = seriesId;
  StartSeriesInfoFetch(seriesId);
}

void SeriesPanel::StartSeriesInfoFetch(int64_t seriesId) {
  if (seriesId <= 0)
    return;

  Playlist *pl = GetCurrentPlaylist();
  auto dbShared = GetDbShared();
  // shared_ptr copy — survives PlaylistManager destruction (UAF fix).
  auto client = GetClientShared();
  if (!pl || !client || !dbShared) {
    m_activeInfoFetchId = 0; // слот не залипает
    m_infoShownOk = false;
    if (m_infoPanel)
      m_infoPanel->ShowStatusMessage(
          _U("Failed to load info. Click (or press Space) on the "
             "selected item again to retry."));
    return;
  }

  const std::string plUuid = pl->getUniqueId();
  const Playlist plCopy = *pl;
  wxWeakRef<SeriesPanel> weakThis(this);

  std::thread([weakThis, dbShared, client, plCopy, seriesId, plUuid]() {
    std::atomic<bool> cancel{false};
    // FetchSeriesInfo сам пишет infoJson в БД; UI читает оттуда.
    const bool ok =
        client->FetchSeriesInfo(plCopy, seriesId, *dbShared, nullptr, cancel);

    wxTheApp->CallAfter([weakThis, seriesId, ok, plUuid]() {
      auto *s = weakThis.get();
      if (!s || s->IsBeingDeleted())
        return;

      // Снимаем busy ДО guard-проверок: иначе смена ПЛ между стартом
      // и завершением fetch'а оставит слот занятым навсегда.
      s->m_activeInfoFetchId = 0;

      Playlist *cur = s->GetCurrentPlaylist();
      if (!cur || cur->getUniqueId() != plUuid)
        return;
      if (s->m_infoSeriesId != seriesId)
        return;

      if (ok) {
        s->ShowSeriesInfoFromDb(seriesId); // затирает «Loading…»
      } else if (s->m_infoPanel) {
        s->m_infoShownOk = false;
        s->m_infoPanel->ShowStatusMessage(
            _U("Failed to load info. Click (or press Space) on the "
               "selected item again to retry."));
      }

      // Флаш отложенного pending: клик во время fetch'а по ДРУГОМУ сериалу.
      // Совпадение с только что завершённым id не стартуем — результат
      // уже на экране.
      if (s->m_pendingInfoSeriesId != 0 &&
          s->m_pendingInfoSeriesId != seriesId &&
          s->m_pendingInfoSeriesId == s->m_infoSeriesId) {
        const int64_t pending = s->m_pendingInfoSeriesId;
        s->m_pendingInfoSeriesId = 0;
        s->m_activeInfoFetchId = pending;
        s->StartSeriesInfoFetch(pending);
      }
    });
  }).detach();
}

void SeriesPanel::OnSeriesPlay(const std::string &mediaKey,
                               size_t /*index*/) {
  const int64_t seriesId = ParseSeriesMediaKey(mediaKey);
  if (seriesId <= 0)
    return;

  int rSeason = 1, rEpisode = 1;
  if (auto *db = GetDb())
    db->GetSeriesResumePoint(seriesId, &rSeason, &rEpisode);

  OnSeriesPlayEpisode(seriesId, rSeason, rEpisode, /*fromBeginning=*/false);
}

void SeriesPanel::OnSeriesPlayEpisode(int64_t seriesId, int season,
                                      int episodeNum, bool fromBeginning) {
  auto *db = GetDb();
  Playlist *pl = GetCurrentPlaylist();
  if (!db || !pl || !m_mainFrame)
    return;

  // Инвариант: playback-пути (Enter, dbl-click, info-панель) минуют
  // DrillIntoSeries — синхронизируем info здесь.
  if (m_infoSeriesId != seriesId || !m_infoShownOk) {
    m_infoSeriesId = seriesId;
    if (!ShowSeriesInfoFromDb(seriesId)) {
      m_pendingInfoSeriesId = seriesId;
      m_infoDebounce.StartOnce(200);
    }
  }
  m_pendingFocusSeriesId = 0; // restore-фокус неактуален: явный выбор

  auto episodes = db->GetEpisodes(seriesId, season);
  if (episodes.empty()) {
    const auto allSeasons = db->GetSeasons(seriesId);
    for (const auto &s : allSeasons) {
      auto eps = db->GetEpisodes(seriesId, s.seasonNumber);
      if (!eps.empty()) {
        season = s.seasonNumber;
        episodes = std::move(eps);
        break;
      }
    }
    if (episodes.empty()) {
      if (!m_mainFrame->IsBeingDeleted())
        m_mainFrame->SetStatusText(_U("No episodes available."), 0);
      return;
    }
    episodeNum = episodes[0].episodeNum;
  }

  const xtream::XtreamDatabase::Episode *ep = nullptr;
  for (const auto &e : episodes) {
    if (e.episodeNum == episodeNum) {
      ep = &e;
      break;
    }
  }
  if (!ep) {
    ep = &episodes[0];
    season = ep->seasonNumber;
  }

  m_currentSeriesId = seriesId;
  m_currentSeriesName = wxString::FromUTF8(db->GetSeries(seriesId).name);
  m_currentSeasonNumber = season;

  PlayEpisode(*ep, fromBeginning);
}

void SeriesPanel::OnSeasonsButtonClicked() {
  if (m_infoSeriesId <= 0)
    return;
  DrillIntoSeries(m_infoSeriesId, m_infoSeriesName);
}

void SeriesPanel::OnPlayTrailer(const std::string &url,
                                const std::string &title) {
  if (!m_mainFrame || url.empty())
    return;

  Channel ch;
  ch.setName(title.empty() ? std::string(_U("Trailer").utf8_str().data())
                           : title);
  ch.setUrl(url);
  Playlist *pl = GetCurrentPlaylist();
  if (pl)
    ch.setPlaylistName(pl->getTitle());
  ch.setMediaType(MediaType::Vod);
  ch.setStreamId(0);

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
}

void SeriesPanel::FocusByMediaKey(int64_t seriesId) {
  if (!m_cards)
    return;
  if (seriesId <= 0) {
    m_cards->FocusFirst(); // якоря нет (первый запуск)
    return;
  }
  const std::string key = "series:" + std::to_string(seriesId);
  if (m_cards->FocusByMediaKey(key))
    return;
  auto *db = GetDb();
  if (!db || db->GetSeries(seriesId).seriesId == 0) {
    m_cards->FocusFirst(); // нет в каталоге
    return;
  }
  Playlist *pl = GetCurrentPlaylist();
  if (!pl) {
    m_cards->FocusFirst();
    return;
  }
  const std::string plUuid = pl->getUniqueId();
  CallAfter([weak = wxWeakRef<SeriesPanel>(this), key,
             gen = m_focusLoadGen, plUuid]() {
    auto *self = weak.get();
    if (!self || self->IsBeingDeleted() || gen != self->m_focusLoadGen)
      return;
    self->LoadMoreUntilKey(key, 200, plUuid);
  });
}

void SeriesPanel::ConsumePendingFocus() {
  if (m_level != Level::SeriesList)
    return; // на drill-уровнях pending НЕ съедаем (см. B.8)
  if (!m_cards || m_cards->GetMediaKey(0).empty())
    return; // карточек ещё нет — pending ждёт refresh-completion
  if (m_pendingFocusSeriesId != 0) {
    const int64_t id = m_pendingFocusSeriesId;
    m_pendingFocusSeriesId = 0;
    // Restore-info мог не отработать: каталог был пуст на момент restore.
    if (m_infoSeriesId == 0) {
      RestoreInfoPanel(id);
      m_pendingFocusSeriesId = 0; // метод взводит pending — потребляем здесь
    }
    FocusByMediaKey(id);
    return;
  }
  // Без pending — только фокус виджета: прокрутка колеса без клика
  // не должна прыгать в начало. Клавиатура поднимет m_focusIndex сама.
  m_cards->SetFocusIgnoringChildren();
}

void SeriesPanel::FocusRestoreIfPending() {
  if (m_level != Level::SeriesList || m_pendingFocusSeriesId == 0)
    return;
  if (!m_cards || m_cards->GetMediaKey(0).empty())
    return;
  const int64_t id = m_pendingFocusSeriesId;
  m_pendingFocusSeriesId = 0;
  FocusByMediaKey(id);
}

void SeriesPanel::RestoreInfoPanel(int64_t seriesId) {
  if (seriesId <= 0 || !m_infoPanel)
    return;
  // Pending взводим ДО проверки существования: если сериала нет,
  // FocusByMediaKey сам сделает FocusFirst.
  m_pendingFocusSeriesId = seriesId;
  auto *db = GetDb();
  if (!db)
    return;
  const auto series = db->GetSeries(seriesId);
  if (series.seriesId == 0)
    return;
  m_infoSeriesId = seriesId;
  m_currentSeriesId = seriesId;
  m_infoSeriesName = wxString::FromUTF8(series.name);
  m_currentSeriesName = m_infoSeriesName;
  if (!ShowSeriesInfoFromDb(seriesId)) {
    m_pendingInfoSeriesId = seriesId;
    m_infoDebounce.StartOnce(200);
  }
}

void SeriesPanel::LoadMoreUntilKey(const std::string &key, int stepsLeft,
                                   const std::string &plUuid) {
  if (!m_cards)
    return;
  const int64_t anchorId = ParseSeriesMediaKey(key);
  // Пользователь уже выбрал другой сериал — не трогаем ни выделение,
  // ни скролл (проверяем ДО любых FocusFirst/FocusByMediaKey).
  if (m_infoSeriesId != 0 && m_infoSeriesId != anchorId)
    return;
  if (stepsLeft <= 0 || m_level != Level::SeriesList) {
    m_cards->FocusFirst();
    return;
  }
  if (m_cards->FocusByMediaKey(key))
    return;
  // Ранний выход — только здесь, когда якорь уже проверен в наборе.
  // Keyset идёт по возрастанию series_id: прошли якорь — его тут нет.
  if (anchorId > 0 && m_lastSeriesId > anchorId) {
    m_cards->FocusFirst();
    return;
  }
  if (m_listMode != SeriesListMode::All || !m_searchQuery.empty() ||
      m_currentCategoryId == kRecentlyAddedCategoryId) {
    m_cards->FocusFirst();
    return;
  }
  Playlist *pl = GetCurrentPlaylist();
  if (!pl || pl->getUniqueId() != plUuid)
    return; // ПЛ сменился — чужой список не трогаем
  const size_t before = m_cards->GetChannels().size();
  if (before == 0) {
    m_cards->FocusFirst();
    return;
  }
  LoadSeriesPage(false);
  if (m_cards->GetChannels().size() == before) {
    m_cards->FocusFirst(); // данных больше нет
    return;
  }
  CallAfter([weak = wxWeakRef<SeriesPanel>(this), key, stepsLeft,
             gen = m_focusLoadGen, plUuid]() {
    auto *self = weak.get();
    if (!self || self->IsBeingDeleted() || gen != self->m_focusLoadGen)
      return;
    self->LoadMoreUntilKey(key, stepsLeft - 1, plUuid);
  });
}
