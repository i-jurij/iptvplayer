#pragma once

#include "Channel.h"
#include "LogoCache.h"
#include "Utils_Cache.h"

#include <wx/dcbuffer.h>
#include <wx/scrolwin.h>
#include <wx/wx.h>

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class MainFrame;

class CardsBase : public wxScrolledWindow {
public:
  MainFrame *GetMainFrame() const;
  // Горизонтальный отступ для центрирования сетки внутри клиентской области
  // (в пикселях)
  int m_gridOffsetX = 0;
  // header
  wxPoint m_lastMouseClientPos{0, 0};

  // Утилита: получить абсолютный rect карточки по колонке/строке
  wxRect GetCardRect(int col, int row) const;
  wxRect GetCardRect(size_t index) const;
  void InvalidateCardClientRect(size_t index, bool eraseBackground = false);
  void InvalidateCardClientRectByIndex(int cardIndex,
                                       bool eraseBackground = false);
  wxRect GetStarRect(int col, int row) const;
  wxPoint GetCardClientCenter(int col, int row) const;
  // Ensure that the given row is visible; scrolls if necessary.
  void EnsureRowVisible(int row);

  using SelectCallback =
      std::function<void(const Channel &, size_t, const wxRect &)>;

  CardsBase(wxWindow *parent);

  void SetSelectCallback(SelectCallback cb) { m_onSelect = std::move(cb); }
  void SetChannelsBase(const std::vector<Channel> &channels);
  void RefreshCards();

  // Инициализация лимитов кэша (вызывать один раз при старте приложения)
  void InitLRULimits();

  // Публичный доступ к лимитам (для отладки/тестов)
  static int GetMaxTileLRU() { return MAX_TILE_LRU; }

  // Information about card layout — all sizes in pixels
  struct LayoutInfo {
    int cardW = 0, cardH = 0; // card width/height
    int pad = 0, logoGap = 0; // padding (in pixels)
    int starSize = 0;         // star size
    int logoZoneLeft = 0, logoZoneRight = 0, logoZoneW = 0; // logo zone
    int favZoneSize = 0;        // right square zone size
    int logoW = 0, logoH = 0;   // actual logo size
    int logoDx = 0, logoDy = 0; // absolute coordinates inside card (pixels)
    int starDx = 0, starDy = 0; // absolute coordinates inside card (pixels)

    int titleH = 0;
    int titleDx = 0, titleDy = 0;
    int titleFontPt = 9;
  };
  // layout
  int m_cardW = 0;
  int m_cardH = 0;
  int m_cols = 0;
  int m_gapX = 0;
  int m_gapY = 0;
  int m_pad = 0;
  int m_logoGap = 0;
  int m_starW = 0;
  int m_logoW = 0;
  int m_logoH = 0;
  int m_rowH = 0;
  int m_colW = 0;

  std::vector<Channel> m_channels;
  std::unordered_set<std::string> m_favorites;

  SelectCallback m_onSelect;
  // Полная очистка всех RAM-кэшей (локальных и DPI-aware).
  // Если clearScaled==true — очищаются отмасштабированные битмапы
  // (LogoCache::ClearMemory вызывается). Если clearTextLayout==true — 
  // очищаются текстовые и layout-кэши.
  void ClearAllCaches(bool clearTextLayout = true);

  // Приостановить все фоновые загрузки/рескейлы логотипов (без удаления
  // очередей). Используется перед массовой очисткой диска/памяти.
  void PauseLogoLoading();
  // Возобновить фоновые загрузки/рескейлы логотипов.
  void ResumeLogoLoading();

  void IncrementCacheVersion() {
    m_cacheVersion.fetch_add(1, std::memory_order_relaxed);
  }
  uint64_t GetCacheVersion() const {
    return m_cacheVersion.load(std::memory_order_relaxed);
  }
  // Инвалидировать все видимые/виртуальные карточки (форсированная
  // перерисовка).
  void InvalidateAll();

  // Virtual: ChannelCards/FavoritesCards rely on m_channels[i].getPlaylistName()
  // (populated via SetChannels). PosterCards overrides as no-op — its own
  // path is RenderTile → GetPosterAsync(m_playlistName, mediaKey, ...).
  virtual void WarmUpFavorites();
  virtual void WarmUpTiles();
  void StopWarmUp();

  void SelectCard(int index); // установит фокус, прокрутит, перерисует
  const std::vector<Channel> &GetChannels() const { return m_channels; }

protected:
  // Активный layout карточки (в DIP), обновляется в UpdateLayout().
  LayoutInfo m_layout;

  // Текущий content scale (1.0 / 1.25 / 2.0 / ...). Обновляется в
  // UpdateLayout().
  double m_contentScale = 1.0;

  // Тема, при которой построен текущий tile-кэш: -1 = ещё не строили,
  // 0 = light, 1 = dark. Тайлы запекают тему в пиксели, событие смены
  // темы до дочерних окон не доходит — ловим в OnPaint.
  int m_tileThemeDark = -1;
  // Хук наследникам: свои кэши поверх базовых.
  virtual void OnThemeChanged() {}

  // Кэш тайлов карточек (один размер — один слой). LRU-порядок поддерживается
  // автоматически (LruCache); при смене breakpoint или scale — полная очистка.
  LruCache<size_t, LogoCache::LogoBitmapPtr> m_tileCache{300};
  
  void OnContextMenu(wxContextMenuEvent &evt);
  
  bool m_mouseInside = false;
  int m_focusIndex = -1; // клавиатурный фокус
  int m_hoverIndex = -1; // hover мыши
  bool m_isFavoritesCards = false;
  // Total item count (DB total for virtual grid size). 0 = use m_channels.size().
  // Set by PosterCards::SetTotalCount; base classes keep it at 0.
  size_t m_totalCount = 0;

  std::unordered_map<std::string, std::vector<int>> m_scaledKeyToIndices;
  void OnLogoScaledReady(const std::string &scaledKey);

  int m_lastTooltipIndex = -1;
  void UpdateTooltip(int index);

  void UpdateHoverAtPoint(const wxPoint &clientPos);
  void OnScroll(wxScrollWinEvent &evt);
  void OnMouseWheel(wxMouseEvent &evt);
  void OnMouseEnter(wxMouseEvent &evt);

  std::atomic<bool> m_layoutRebuildScheduled{false};
  // Единый обработчик для wxEVT_DPI_CHANGED и wxEVT_DISPLAY_CHANGED.
  void OnEnvironmentChanged(wxEvent &evt);

  void EnqueueLogoPriority(size_t index, int priority);

  static int GetStarSizeForCardH(int cardH);
  virtual wxBitmap GetStarBitmap(const Channel &ch) const = 0;
  virtual void OnCardClick(size_t index, bool fav, const wxRect &rect) = 0;
  virtual void RenderTile(size_t index);
  // Called when the viewport is within ~3 rows of the virtual bottom.
  // Base is a no-op; PosterCards overrides for infinite scroll.
  virtual void OnNearBottom() {}

  // общая отрисовка
  void DrawCardBase(wxDC &dc, size_t index, const wxRect &rect, bool hovered);

  // общая логика
  void DrawCardFrame(wxDC &dc, int index, const wxColour &color,
                     int thicknessDIP) const;
  virtual void UpdateLayout();
  virtual void OnPaint(wxPaintEvent &evt);
  virtual void OnMouseDown(wxMouseEvent &event);
  int HitTestIndex(const wxPoint &pos, bool &fav, wxRect *outRect) const;

  void RequestLogo(size_t index);
  void EnqueueLogo(size_t index);
  void ProcessLogoQueue(wxTimerEvent &);
  // Дренаж очереди: за один тик запускает до m_dynamicParallel задач.
  // Requeue-ветки (visible-priority, fav-priority) → continue; paused → break.
  // Потолок итераций защищает от зацикливания на requeue.
  void ProcessLogoQueueImpl();

  void MarkCardDirty(int index);
  void OnRedrawTimer(wxTimerEvent &);

  // обработчики
  void OnResize(wxSizeEvent &event);
  void OnMouseMove(wxMouseEvent &event);
  void OnMouseLeave(wxMouseEvent &event);
  void OnDestroy(wxWindowDestroyEvent &event);
  void OnKeyDown(wxKeyEvent &evt);

  static int MAX_TILE_LRU;

  int m_dynamicParallel = 2; // стартовое значение
  static constexpr int MIN_PARALLEL_LOADS = 1;

  int m_lastLoadTimeMs = 0;
  wxLongLong m_lastLoadStart;

  struct LogoTask {
    size_t index;
    int priority;
  };

    std::deque<LogoTask> m_logoQueuePQ;

  // Дедуп: ключи, для которых GetLogoAsync уже в полёте (из RequestLogo
  // или ProcessLogoQueue). Снимается в CallAfter ПЕРВОЙ строкой, до всех
  // проверок версий — иначе при смене m_channelsVersion/m_cacheVersion
  // ключ залипнет навсегда. Все обращения — UI-поток (RequestLogo ← OnPaint,
  // ProcessLogoQueue ← wxTimer, колбэк ← CallAfter), мьютекс не нужен.
  std::unordered_set<std::string> m_pendingLogoKeys;

  static constexpr int MAX_LOGO_QUEUE = 2000;

  int m_lastScrollY = 0;
  int m_scrollDirection = 0; // -1 вверх, +1 вниз

  bool RemoveChannel(const std::string &name, const std::string &playlistName);

protected:
  wxBitmap CreateTileBackground(int w, int h);
  // --- DPI & Layout ---
  bool IsBitmapNonEmpty(const wxBitmap &bmp);

  // Кеш отмасштабированных звёзд. Ключ — (refdata star, sizeDip, cs×100).
  // Потребители: ChannelCards::GetStarBitmap (isFav ? m_favFilled :
  // m_favOutline) и FavoritesCards::GetStarBitmap (m_favFilled) — оба
  // возвращают члены класса, созданные один раз в конструкторе, поэтому
  // RefData стабилен на весь срок контрола, коллизий нет. COW-копии делят
  // тот же RefData — ключ по GetRefData() корректен.
  // PosterCards::GetStarBitmap возвращает пустой wxBitmap и в кеш не
  // попадает (guard IsOk() в RenderTile стоит до обращения к кешу).
  // Звёзд 2-4 варианта × несколько масштабов — кеш не растёт. Очищается
  // в UpdateLayout (смена cardW/cs) и ClearAllCaches. Только UI-поток.
  struct ScaledStarKey {
    const void *data;
    int sizeDip;
    int cs100;
    bool operator==(const ScaledStarKey &o) const {
      return data == o.data && sizeDip == o.sizeDip && cs100 == o.cs100;
    }
  };
  struct ScaledStarKeyHash {
    size_t operator()(const ScaledStarKey &k) const {
      return std::hash<const void *>{}(k.data) ^
             (std::hash<int>{}(k.sizeDip) << 1) ^
             (std::hash<int>{}(k.cs100) << 2);
    }
  };
  std::unordered_map<ScaledStarKey, wxBitmap, ScaledStarKeyHash>
      m_scaledStarCache;

  wxBitmap GetScaledStar(const wxBitmap &star, int size);
  // Text cache: truncated fallback labels, keyed by (group + "_" + m_logoW).
  // UI-thread only (no per-call lock); Clear() under m_cacheMutex for
  // consistency with the rest of the cache lifecycle. LruCache evicts
  // automatically — no TrimTextCache() needed.
  LruCache<std::string, wxString> m_textCache{15000};

  wxString GetTruncatedText(const Channel &ch);

  // hover
  bool m_hoverFav = false;

  bool m_closing = false;

  // batched redraw
  wxTimer m_redrawTimer;
  std::vector<int> m_dirtyCards;

  // Background tile cache: per-instance (was previously namespace-scope
  // globals shared across CardsBase instances, which was fragile — relied
  // on all instances having identical card size + cs). Invalidated on
  // card size or content scale change in RenderTile().
  wxBitmap m_cachedTileBG;
  double m_cachedTileBG_CS = 0.0;

  // Client size for which layout is already computed. Empty resizes
  // (splitter / Layout() / page show fire in batches) must not
  // re-run UpdateLayout: data and DPI arrive through their own paths.
  wxSize m_lastLayoutClientSize{-1, -1};

  // throttling
  wxTimer m_logoTimer;
  int m_activeLoads = 0;
  // Потолок адаптивного m_dynamicParallel. Вычисляется в конструкторе:
  // clamp(hardware_concurrency() / 2, 4, 8). MAX ≤ 8 = не больше воркеров
  // IconManager. MIN 4 = порог «видимые мгновенно» (15–40 карточек).
  int m_maxParallelLoads = 4;

  int FromDIP(int v) const { return wxWindow::FromDIP(v, this); }

  std::atomic<uint64_t> m_channelsVersion{0};

  // Мьютекс для защиты локальных кэшей (m_scaledCache, DPI-кэши и
  // т.д.)
  std::mutex m_cacheMutex;

  // Версия кэша: bump'ается при ClearAllCaches, используется для игнорирования
  // устаревших колбэков.
  std::atomic<uint64_t> m_cacheVersion{0};

  // Флаг паузы загрузок (локальный для CardsBase). При true — не стартуем новые
  // загрузки.
  std::atomic<bool> m_loadingPaused{false};

  wxTimer m_scrollStopTimer;
  wxLongLong m_skipWarmupUntil = 0;
  wxLongLong m_lastScrollEvent = 0;
  void OnScrollStop(wxTimerEvent &);
};
