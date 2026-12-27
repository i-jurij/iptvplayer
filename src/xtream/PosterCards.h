#pragma once

#include "CardsBase.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

struct PosterItem {
  std::string mediaKey; // "vod:<id>" / "series:<id>"
  std::string name;
  std::string posterUrl; // пусто → placeholder
  double rating = 0.0;   // 0.0 → не показывать
  int releaseYear = 0;   // 0 → не показывать; -1 → плашка "No episodes" (сезон без эпизодов, ставит SeriesPanel)
  int64_t added = 0;     // unix epoch; для сортировки по added
  bool isFavorite = false;
  bool isWatchlist = false;
};

class PosterCards : public CardsBase {
public:
  explicit PosterCards(wxWindow *parent);
  static constexpr int kIconSizeDip = 48;
  static constexpr int kIconMarginDip = 8;
  static constexpr int kIconGapDip = 8;

  void SetItems(const std::vector<PosterItem> &items);
  void SetItems(std::vector<PosterItem> &&items);
  void AppendItems(const std::vector<PosterItem> &items);
  using SortComparator =
      std::function<bool(const PosterItem &, const PosterItem &)>;
  void SortItems(SortComparator comp);
  // Текст, который рисуется по центру сетки, когда items пустой.
  // Пустая строка — placeholder не рисуется (базовая отрисовка).
  void SetEmptyMessage(const wxString &msg);
  // Позиция вертикального скролла (в пикселях). Используется для
  // восстановления при drill-down в SeriesPanel (Stage 5.4).
  int GetScrollY() const;
  void SetScrollY(int y);

  const std::string &GetMediaKey(size_t index) const;
  // Set keyboard focus to the first poster (used when the Movies/Series tab
  // becomes active). No-op when items are empty or widget is not shown.
  void FocusFirst();
  // Focus poster matching mediaKey; scroll to it. Returns true if found.
  bool FocusByMediaKey(const std::string &mediaKey);
  // Total item count in DB (for virtual grid size + ghost placeholders).
  // Pass items.size() for flat lists (Recently Added, Favorites, Watchlist,
  // Search); pass DB count for paginated category views.
  void SetTotalCount(size_t total);

  // Infinite-scroll gate: true iff the last fetched page was a full page
  // (page.size() >= kPageSize). The owning panel sets this right after the
  // page fetch, synchronously on the UI thread — no races. Decision is
  // based on the actual fetch result, not on a potentially stale COUNT(*).
  void SetHasMore(bool more) { m_lastFetchHadMore = more; }

  using LoadMoreCallback = std::function<void()>;
  void SetLoadMoreCallback(LoadMoreCallback cb) {
    m_loadMoreCallback = std::move(cb);
  }

  using SelectCallback =
      std::function<void(const std::string &mediaKey, size_t index)>;
  void SetSelectCallback(SelectCallback cb) {
    m_onPosterSelect = std::move(cb);
  }

  using ActivateCallback =
      std::function<void(const std::string &mediaKey, size_t index)>;
  void SetActivateCallback(ActivateCallback cb) {
    m_onActivate = std::move(cb);
  }

  using ContextCallback = std::function<void(const std::string &mediaKey,
                                             const wxPoint &screenPos)>;
  void SetContextCallback(ContextCallback cb) {
    m_onContext = std::move(cb);
  }
  using ToggleCallback = std::function<void(const std::string &mediaKey)>;
  void SetFavoriteToggleCallback(ToggleCallback cb) {
    m_onFavoriteToggle = std::move(cb);
  }
  void SetWatchlistToggleCallback(ToggleCallback cb) {
    m_onWatchlistToggle = std::move(cb);
  }

  // Opt-in action strip under the tile title (Seasons only).
  // Call before the first SetItems(): tile height is baked into layout/cache.
  // Empty primaryLabel disables the strip; Movies/Series remain unchanged.
  void SetTileButtons(const wxString &primaryLabel,
                      const wxString &secondaryLabel);
  using TileActionCallback =
      std::function<void(const std::string &mediaKey, size_t index)>;
  void SetTilePrimaryCallback(TileActionCallback cb) {
    m_onTilePrimary = std::move(cb);
  }
  void SetTileSecondaryCallback(TileActionCallback cb) {
    m_onTileSecondary = std::move(cb);
  }

  // Пересчитать layout при смене display (переопределяем, чтобы не тащить
  // логику LogoCache из базового класса).
  void RefreshPosterLayout();

  void SetPlaylistName(const std::string &name) { m_playlistName = name; }

  // PosterCards-specific prefetch: GetPosterAsync with correct
  // m_playlistName + item.mediaKey (same key as RenderTile → cache hit).
  // WarmUpFavorites stays no-op — movies/series "favorites" are flags on
  // the same list, not a separate channel list like
  // ChannelCards/FavoritesCards.
  void WarmUpFavorites() override {}
  void WarmUpTiles() override;

protected:
  void RenderTile(size_t index) override;
  void UpdateLayout() override;
  void OnPaint(wxPaintEvent &evt) override;
  void OnThemeChanged() override;
  wxBitmap GetStarBitmap(const Channel &ch) const override;
  void OnCardClick(size_t index, bool fav, const wxRect &rect) override;
  void OnContextMenu(wxContextMenuEvent &evt);
  void OnMouseDown(wxMouseEvent &evt) override;
  void OnKeyDownIntercept(wxKeyEvent &evt);
  void OnLeftDClick(wxMouseEvent &evt);
  void OnCardActivate(size_t index);
  void OnNearBottom() override;
  void EnsureScaledIcons();

private:
  std::vector<PosterItem> m_items;
  SelectCallback m_onPosterSelect;
  ActivateCallback m_onActivate;
  LoadMoreCallback m_loadMoreCallback;
  bool m_loadMoreInFlight = false;
  bool m_lastFetchHadMore = false;
  wxString m_emptyMessage;
  ContextCallback m_onContext;
  ToggleCallback m_onFavoriteToggle;
  ToggleCallback m_onWatchlistToggle;

  std::string m_playlistName;
  std::unordered_set<std::string> m_requestedPosters;

  // Reverse-index: mediaKey → index in m_items. Rebuilt whenever m_items
  // is mutated (SetItems/AppendItems/SortItems). Used by the poster-fetch
  // callback to locate the current row in O(1) without linear scan —
  // important for paginated categories with 1000+ items.
  std::unordered_map<std::string, size_t> m_mediaKeyToIndex;
  void RebuildMediaKeyIndex();

  // Hit-test/отрисовочная геометрия иконок fav/watch.
  // Возвращает {favZone, watchZone} относительно (0,0) карточки, в DIP.
  // Единственный источник формулы xIcon/yFav/yWatch — все три call-site
  // (RenderTile, OnMouseDown, OnLeftDClick) используют её.
  std::pair<wxRect, wxRect> IconZonesDip(int cardWidthDip) const;

  // Клиентский прямоугольник карточки с индексом `idx` (с учётом
  // вертикального скролла). Единственный источник истины для hit-зон
  // в mouse-обработчиках: rect из HitTestIndex не используем — на
  // прокрученных рядах он приходит в виртуальных координатах, из-за
  // чего зоны иконок уезжают.
  wxRect CardRectForIndex(int idx) const;

  // Иконные зоны fav/watch в клиентских координатах для карточки
  // `cardRect` (обычно — из CardRectForIndex). Внутри — IconZonesDip +
  // FromDIP на каждую координату.
  std::pair<wxRect, wxRect> IconZones(const wxRect &cardRect) const;
  static constexpr int kTileStripDip = 34;
  wxString m_tilePrimaryLabel;
  wxString m_tileSecondaryLabel;
  TileActionCallback m_onTilePrimary;
  TileActionCallback m_onTileSecondary;
  int m_tileStripH = 0; // DIP; 0 = strip disabled
  std::pair<wxRect, wxRect> TileButtonZonesDip(int cardWidthDip) const;
  std::pair<wxRect, wxRect> TileButtonZones(const wxRect &cardRect) const;
  bool TileStripHit(const wxPoint &pos, int idx, bool &primary) const;
  wxBitmap m_favFilled;
  wxBitmap m_watchFilled;
  double m_iconsScale = 0.0;
  wxBitmap m_favFilledScaled;
  wxBitmap m_watchFilledScaled;
  wxBitmap m_favOutlineScaled;
  wxBitmap m_watchOutlineScaled;
  int m_iconSizeDip = kIconSizeDip;
  int m_iconMarginDip = kIconMarginDip;
  int m_iconGapDip = kIconGapDip;

  // Отложенная прокрутка к индексу: применяется в конце UpdateLayout,
  // пока ряд не станет видимым. -1 — цели нет.
  int m_scrollToIndexOnLayout = -1;
  int m_scrollToTries = 0;
  void ApplyPendingScrollToIndex();
};