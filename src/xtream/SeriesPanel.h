#pragma once

#include "xtream/PosterCards.h"
#include "xtream/XtreamDatabase.h"

#include <wx/activityindicator.h>
#include <wx/button.h>
#include <wx/choice.h>
#include <wx/dataview.h>
#include <wx/panel.h>
#include <wx/simplebook.h>
#include <wx/splitter.h>
#include <wx/srchctrl.h>
#include <wx/stattext.h>
#include <wx/tglbtn.h>
#include <wx/timer.h>

#include <cstdint>
#include <functional>
#include <vector>

class MainFrame;
class Playlist;
class VodInfoSeries;
namespace xtream {
class XtreamApiClient;
class XtreamDatabase;
} // namespace xtream

enum class SeriesSortMode {
  Default = 0,
  NameAsc = 1,
  NameDesc = 2,
  RatingDesc = 3
};

enum class SeriesListMode { All = 0, Favorites = 1, Watchlist = 2 };

struct SeriesNavState {
  int level = 0; // static_cast<int>(SeriesPanel::Level)
  int64_t seriesId = 0;
  int seasonNumber = 0;
  int categoryId = 0;
  wxString seriesName;
  int scrollY = 0;
};

class SeriesPanel : public wxPanel {
public:
  enum class Level { SeriesList = 0, Seasons = 1, Episodes = 2 };

  static constexpr int kRecentlyAddedCategoryId = -1;
  static constexpr int kAllCategoryId = -2;

  SeriesPanel(wxWindow *parent, MainFrame *mainFrame);
  ~SeriesPanel() override;

  void OnActivated();
  void Reset();
  void ClearPlayingState();
  void FocusSearch();
  void FocusByMediaKey(int64_t seriesId);   // 0 — first poster
  void RestoreInfoPanel(int64_t seriesId);
  void ConsumePendingFocus();               // SeriesList only; empty cards — pending waits
  void FocusRestoreIfPending();             // pending only, no fallback (for Back)
  PosterCards* GetCards() const { return m_cards; }

  Level CurrentLevel() const { return m_level; }
  void GoToLevel(Level level);
  bool GoBack();
  void GoBackToLevel(Level target);
  // Используется MainFrame::TryRestoreLastPlayback. Работает синхронно от БД,
  // активация панели не требуется.
  void OnSeriesPlayEpisode(int64_t seriesId, int season, int episodeNum,
                           bool fromBeginning);

  wxSimplebook *GetBook() const { return m_book; }

  // Геттеры/сеттеры для сохранения контекста
  int GetCurrentCategoryId() const { return m_currentCategoryId; }
  void SetCurrentCategoryId(int id) { m_currentCategoryId = id; }
  SeriesListMode GetListMode() const { return m_listMode; }
  void SetListMode(SeriesListMode mode) { m_listMode = mode; }
  SeriesSortMode GetSortMode() const { return m_sortMode; }
  void SetSortMode(SeriesSortMode mode) { m_sortMode = mode; }
  const std::vector<int> &GetCategoryIds() const { return m_categoryIds; }
  int64_t GetCurrentSeriesId() const { return m_currentSeriesId; }
  int GetCurrentSeasonNumber() const { return m_currentSeasonNumber; }
  int64_t GetCurrentPlayingSeriesId() const { return m_playingSeriesId; }
  int GetCurrentPlayingSeason() const { return m_playingSeason; }
  std::string GetCurrentPlayingEpisodeId() const { return m_playingEpisodeId; }

  // Восстановить навигационный контекст (сериал, сезон, уровень)
  void RestoreNavigationState(int64_t seriesId, int seasonNumber, int level);
  void PauseLogoLoading();
  void ResumeLogoLoading();

private:
  void BuildUi();
  void BuildSeriesListPage();
  void BuildSeasonsPage();
  void BuildEpisodesPage();

  void PopulateCategories();
  void LoadSeriesPage(bool reset);
  void LoadRecentlyAdded();

  void OnCategoryChanged(wxCommandEvent &event);
  void OnSearchChanged(wxCommandEvent &event);
  void OnSearchDebounce(wxTimerEvent &event);
  void OnSortChanged(wxCommandEvent &event);
  void OnModeAll(wxCommandEvent &event);
  void OnModeFavorites(wxCommandEvent &event);
  void OnModeWatchlist(wxCommandEvent &event);
  void SetSeriesListMode(SeriesListMode mode);
  void LoadSeriesFavorites();
  void LoadSeriesWatchlist();
  void ReloadSeriesView();
  void OnSeriesShowContextMenu(const std::string &mediaKey,
                               const wxPoint &screenPos);
  void ToggleSeriesInList(int64_t seriesId, bool favorites);
  void ApplySearch(const std::string &queryLower);
  void ApplySort();
  void OnRefreshCatalog(wxCommandEvent &event);
  void OnSeriesSelected(const std::string &mediaKey, size_t index);
  void OnSeasonSelected(const std::string &mediaKey, size_t index);
  void OnSeasonPlayFromTile(const std::string &mediaKey);
  void OnSeasonContextMenu(const std::string &mediaKey,
                           const wxPoint &screenPos);
  void OnEpisodeActivated(wxDataViewEvent &event);
  void OnEpisodeContextMenu(wxDataViewEvent &event);
  void OnPlaybackEnded();
  void PlayNextEpisode();
   void OnBackClicked(wxCommandEvent &event);

   void OnSeriesInfoSelected(const std::string &mediaKey, size_t index);
   // Debounced info fetch (mirror of MainFrame Movies logic).
   void OnInfoDebounceTick(wxTimerEvent &event);
   void StartSeriesInfoFetch(int64_t seriesId);
   // Рендер сериала из БД: общий путь cache-hit ветки OnSeriesInfoSelected,
   // тика дебаунса и success-завершения фетча (FetchSeriesInfo сам пишет
   // infoJson в БД). Обновляет m_infoSeriesName, счётчики сезонов/эпизодов
   // и resume. Возвращает true, если infoJson в БД непуст (cache-hit).
   bool ShowSeriesInfoFromDb(int64_t seriesId);
    void OnSeriesPlay(const std::string &mediaKey, size_t index);
    void OnSeasonsButtonClicked();
   void OnPlayTrailer(const std::string &url, const std::string &title);

   void DrillIntoSeries(int64_t seriesId, const wxString &seriesName);
   void LoadMoreUntilKey(const std::string &key, int stepsLeft,
                         const std::string &plUuid);
  void PopulateSeasonsCards();
  void PopulateEpisodesList(int seasonNumber);
  void UpdateEpisodeResumeHint();
  void FocusFirstOnDrill(Level level);
   void PlayEpisode(const xtream::XtreamDatabase::Episode &episode,
                    bool fromBeginning = false);

  void PushCurrentState();
  bool PopAndRestore();
  void RebuildBreadcrumbs();
  void RebuildSeasonsBreadcrumb();
  void RebuildEpisodesBreadcrumb();
  void AddBreadcrumbSegment(wxBoxSizer *sizer, wxWindow *parent,
                            const wxString &text,
                            const std::function<void()> &action);
  void AddBreadcrumbSeparator(wxBoxSizer *sizer, wxWindow *parent);
  void OnEscapeKey(wxKeyEvent &evt);
  void SetBusy(bool busy);
  void SetSeasonsBackEnabled(bool enabled);
  void UpdateInfoLabel();

  Playlist *GetCurrentPlaylist() const;
  xtream::XtreamDatabase *GetDb() const;  // main-thread sync only
  std::shared_ptr<xtream::XtreamDatabase> GetDbShared() const;  // workers
  xtream::XtreamApiClient *GetClient() const;
  std::shared_ptr<xtream::XtreamApiClient>
  GetClientShared() const; // for worker threads

  MainFrame *m_mainFrame = nullptr;
  wxSimplebook *m_book = nullptr;
  Level m_level = Level::SeriesList;

  uint64_t m_playbackListenerId = 0;

  // Page 0 — Series list
  wxPanel *m_seriesListPage = nullptr;
  wxStaticText *m_header = nullptr;
  wxStaticText *m_infoLabel = nullptr;
  wxChoice *m_categoryChoice = nullptr;
  wxToggleButton *m_modeAllBtn = nullptr;
  wxToggleButton *m_modeFavBtn = nullptr;
  wxToggleButton *m_modeWatchBtn = nullptr;
  SeriesListMode m_listMode = SeriesListMode::All;
  wxSearchCtrl *m_search = nullptr;
  wxChoice *m_sortChoice = nullptr;
  wxTimer m_searchDebounce;
  std::string m_searchQuery;
  SeriesSortMode m_sortMode = SeriesSortMode::Default;
  wxButton *m_refreshBtn = nullptr;
  wxActivityIndicator *m_activity = nullptr;
  PosterCards *m_cards = nullptr;

  // Split layout: posters left, info panel right.
  wxSplitterWindow *m_seriesSplitter = nullptr;
  VodInfoSeries *m_infoPanel = nullptr;
  int64_t m_infoSeriesId = 0;
  wxString m_infoSeriesName;
  // --- Debounced series info fetch (same pattern as Movies) ---
  // Клик по uncached-постеру не стартует fetch немедленно: id кладётся в
  // pending, через 200 мс тик решает — актуален ли элемент и свободен ли
  // слот. Серия быстрых кликов даёт ровно один fetch (последний элемент).
  wxTimer m_infoDebounce;
  int64_t m_pendingInfoSeriesId = 0; // id, ожидающий старта (0 = нет)
  int64_t m_pendingFocusSeriesId = 0;
  bool m_infoShownOk = false; // info реально показан (не «Failed to load…»)
  int m_focusLoadGen = 0;     // поколение цепочки; ++ в Reset()

  // Playback started — VodInfo may be stale on return. Flag is set in
  // PlayEpisode(), consumed in OnActivated() or PopAndRestore()
  // cleared in Reset(). Each playback start re-sets the flag;
  // each return to SeriesList consumes it once.
  bool    m_playedFromList   = false;
  int64_t m_playedFromListId = 0;
  int64_t m_activeInfoFetchId = 0;   // id fetch'а в полёте (0 = слот свободен)

  std::vector<int> m_categoryIds;
  int m_currentCategoryId = 0;
  int64_t m_lastSeriesId = 0;
  bool m_loading = false;
  bool m_activatedOnce = false;
  bool m_refreshing = false;
  // one-shot auto-refresh per playlist session. Set when
  // OnActivated triggers initial catalog load; reset in Reset().
  bool m_seriesAutoRefreshStarted = false;
  // Set to true when RestoreNavigationState successfully completes.
  // Prevents OnActivated() from reloading SeriesList (which would
  // overwrite restored state, especially for Favorites/Watchlist modes).
  bool m_restoredState = false;

  // Page 1 — Seasons
  wxPanel *m_seasonsPage = nullptr;
  wxButton *m_seasonsBackBtn = nullptr;
  wxBitmapButton *m_seasonsBackBmpBtn = nullptr;
  wxStaticText *m_seasonsHeader = nullptr;
  wxStaticText *m_seasonsHeaderName = nullptr;
  wxBoxSizer *m_seasonsBreadcrumbSizer = nullptr;
  wxActivityIndicator *m_seasonsActivity = nullptr;
  PosterCards *m_seasonsCards = nullptr;

  // Page 2 — Episodes
  wxPanel *m_episodesPage = nullptr;
  wxButton *m_episodesBackBtn = nullptr;
  wxBitmapButton *m_episodesBackBmpBtn = nullptr;
  wxStaticText *m_episodesHeader = nullptr;
  wxStaticText *m_episodesHeaderName = nullptr;
  wxStaticText *m_episodesResumeHint = nullptr;
  wxBoxSizer *m_episodesBreadcrumbSizer = nullptr;
  wxDataViewListCtrl *m_episodesList = nullptr;

  // Drill-down state
  int64_t m_currentSeriesId = 0;
  int64_t m_playingSeriesId = 0;
  int m_playingSeason = 0;
  std::string m_playingEpisodeId;
  wxString m_currentSeriesName;
  int m_currentSeasonNumber = 0;
  int64_t m_pendingSeriesId = 0;

  std::vector<xtream::XtreamDatabase::Season> m_currentSeasons;
  std::vector<xtream::XtreamDatabase::Episode> m_currentEpisodes;
  std::vector<SeriesNavState> m_navStack;
};
