// BaseChannelList.cpp
#include "BaseChannelList.h"
#include "ChannelDataModel.h"
#include "ChannelListLogoRenderer.h"
#include "LogControl.h"
#include "LogoCache.h"
#include "MainFrame.h"
#include "Profiler.h"
#include "StarIcon.h"
#include "Utils.h"

#include <wx/app.h>
#include <wx/dc.h>
#include <wx/frame.h>
#include <wx/log.h>
#include <wx/statusbr.h>
#include <wx/timer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <inttypes.h>
#include <thread>

using namespace std::chrono_literals;

// ---------------------------------------------------------------------------
// Configurable constants
// ---------------------------------------------------------------------------

// Watchdog спасает только потерянные колбэки; порог выше
// худшего случая ЖИВОЙ загрузки: ожидание curl-слота + curl TIMEOUT 8 с +
// декод. 12 с = 8 с curl + запас на ожидание слота и декод;
// потерянный колбэк детектируется не позже ~12,7 с (шаг таймера 700 мс).
static constexpr uint64_t kPendingStalledMs = 12000;
static constexpr int kPendingWatchdogIntervalMs = 700;
// Порог большого прыжка в экранах и минимальный пол в строках: прыжок
// дальше этого чистит очередь — промежуточные строки не нужны. Порог в
// единицах экрана. Пол защищает от чистки на каждом
// шаге при дегенеративно мелкой видимой зоне.
static constexpr size_t kLargeJumpScreens = 2;
static constexpr size_t kLargeJumpMinRows = 30;

// Стартовый префетч в экранах (индустриальная норма 3–5 экранов вперёд):
// спроси у Visible-экрана, а не у фиксированного числа строк. Ярусовые
// значения из Utils_Perf остаются потолками.
static constexpr size_t kPrefetchScreens = 3;
static constexpr size_t kPrefetchMinRows = 30;

// ---------------------------------------------------------------------------
// Logging control
// ---------------------------------------------------------------------------
static std::atomic<bool> s_verboseBaseList{false};
static std::atomic<uint32_t> s_baseLogCounter{0};
static constexpr uint32_t SAMPLE_N_BASE = 500;

static inline bool ShouldLogBase() {
  if (s_verboseBaseList.load(std::memory_order_relaxed))
    return true;
  uint32_t c = s_baseLogCounter.fetch_add(1, std::memory_order_relaxed);
  return (c % SAMPLE_N_BASE) == 0;
}

// ---------------------------------------------------------------------------
// Helper: current monotonic ms
// ---------------------------------------------------------------------------
static inline uint64_t NowMs() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// ---------------------------------------------------------------------------
// Inline favorite star renderer
// ---------------------------------------------------------------------------
class InlineFavoriteStarRenderer : public wxDataViewCustomRenderer {
public:
  InlineFavoriteStarRenderer(wxBitmap filled, wxBitmap outline,
                             std::function<void(unsigned int)> onToggle)
      : wxDataViewCustomRenderer("string", wxDATAVIEW_CELL_ACTIVATABLE,
                                 wxALIGN_CENTER),
        m_starOn(filled), m_starOff(outline), m_onToggle(onToggle) {}

  bool SetValue(const wxVariant &value) override {
    m_value = value.GetString();
    return true;
  }

  bool GetValue(wxVariant &value) const override {
    value = m_value;
    return true;
  }

  wxSize GetSize() const override { return wxSize(24, 24); }

  bool Render(wxRect rect, wxDC *dc, int) override {
    const wxBitmap &src = (m_value == "1") ? m_starOn : m_starOff;
    if (!src.IsOk())
      return false;

    int cellW = rect.width;
    int cellH = rect.height;
    int bw = src.GetWidth();
    int bh = src.GetHeight();

    double scaleX = (double)cellW / bw;
    double scaleY = (double)cellH / bh;
    double scale = std::min(scaleX, scaleY);

    int drawW = std::max(1, (int)(bw * scale));
    int drawH = std::max(1, (int)(bh * scale));

    int x = rect.x + (cellW - drawW) / 2;
    int y = rect.y + (cellH - drawH) / 2;

    wxBitmap scaled = wxBitmap(
        src.ConvertToImage().Scale(drawW, drawH, wxIMAGE_QUALITY_HIGH));
    dc->DrawBitmap(scaled, x, y, true);
    return true;
  }

  bool ActivateCell(const wxRect &, wxDataViewModel *model,
                    const wxDataViewItem &item, unsigned int,
                    const wxMouseEvent *) override {
    auto *myModel = static_cast<ChannelDataModel *>(model);
    unsigned int row = myModel->GetRow(item);
    if (m_onToggle)
      m_onToggle(row);
    return true;
  }

private:
  wxBitmap m_starOn;
  wxBitmap m_starOff;
  wxString m_value;
  std::function<void(unsigned int)> m_onToggle;
};

// ---------------------------------------------------------------------------
// Helper: extract host from URL
// ---------------------------------------------------------------------------
static std::string ExtractHostSimple(const std::string &url) {
  size_t pos = url.find("://");
  size_t start = (pos == std::string::npos) ? 0 : pos + 3;
  size_t end = url.find_first_of("/:?", start);
  if (end == std::string::npos)
    end = url.size();
  return url.substr(start, end - start);
}
// ---------------------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------------------
BaseChannelList::BaseChannelList(wxWindow *parent, wxWindowID id)
    : wxDataViewCtrl(parent, id, wxDefaultPosition, wxDefaultSize,
                     wxDV_ROW_LINES | wxDV_VERT_RULES | wxDV_MULTIPLE),
      m_closing(false), m_model(new ChannelDataModel()),
      m_pendingWatchdogTimer(this) {

  AssociateModel(m_model);
  m_model->DecRef();

  // Model → view enqueue callback
  m_model->SetEnqueueCallback([this](unsigned int row, bool highPriority) {
    const int id = this->GetId();
    CallAfterSafeById(id, [id, row, highPriority]() {
      wxWindow *w = wxWindow::FindWindowById(id);
      if (!w)
        return;
      auto *self = dynamic_cast<BaseChannelList *>(w);
      if (!self || self->m_closing.load())
        return;
      self->EnqueueRowLoad(static_cast<size_t>(row), highPriority);
    });
  });

  m_favIconFilled = CreateFilledStarIcon(wxSize(128, 128));
  m_favIconOutline = CreateOutlineStarIcon(wxSize(128, 128));

  InitColumns();

  Bind(wxEVT_DPI_CHANGED, &BaseChannelList::OnDPIChanged, this);

  m_search = std::make_unique<TypeAheadSearch>(
      this, [this]() { return (int)m_model->GetCount(); },
      [this](int i) {
        return wxString::FromUTF8(m_model->GetChannel(i).getName());
      },
      [this](int i) {
        wxDataViewItem item = m_model->GetItem(i);
        if (item.IsOk()) {
          SetCurrentItem(item);
          EnsureVisible(item);
        }
      });

  Bind(wxEVT_CHAR, [this](wxKeyEvent &e) { m_search->OnChar(e); });

  m_maxPerHost = 6;
  m_inflightPerHost.clear();

  m_dynamicPrefetch.store(kPrefetchCount);

  m_pendingWatchdogTimer.SetOwner(this, wxID_HIGHEST + 7);
  Bind(wxEVT_TIMER, &BaseChannelList::OnPendingWatchdog, this,
       wxID_HIGHEST + 7);
  m_pendingWatchdogTimer.Start(kPendingWatchdogIntervalMs, wxTIMER_CONTINUOUS);

  m_processQueueTimer.SetOwner(this, wxID_HIGHEST + 6);
  Bind(wxEVT_TIMER, &BaseChannelList::OnProcessQueueTimer, this,
       m_processQueueTimer.GetId());

  Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED, &BaseChannelList::OnItemActivated, this);
  Bind(wxEVT_DATAVIEW_COLUMN_SORTED, &BaseChannelList::OnColumnSorted, this);
  Bind(wxEVT_DESTROY, &BaseChannelList::OnDestroy, this);
  Bind(wxEVT_SHOW, &BaseChannelList::OnShowEvent, this);
}

BaseChannelList::~BaseChannelList() {
  PROFILE_SCOPE("BaseChannelList dtor");
  m_closing.store(true);
  m_pendingWatchdogTimer.Stop();
}
// ---------------------------------------------------------------------------
// Columns
// ---------------------------------------------------------------------------
void BaseChannelList::InitColumns() {
  AppendTextColumn(_U("#"), 0, wxDATAVIEW_CELL_INERT, 50, wxALIGN_CENTER)
      ->SetSortable(false);

  AppendColumn(new wxDataViewColumn(_U("Logo"), new ChannelListLogoRenderer(),
                                    1, LIST_LOGO_SIZE_DIP, wxALIGN_CENTER,
                                    wxDATAVIEW_COL_RESIZABLE));

  AppendTextColumn(_U("Name"), 2, wxDATAVIEW_CELL_INERT, wxCOL_WIDTH_AUTOSIZE,
                   wxALIGN_LEFT)
      ->SetSortable(true);

  // "★" — пиктограмма избранного, не текст.
  wxDataViewColumn *favCol = new wxDataViewColumn(
      "★",
      new InlineFavoriteStarRenderer(
          m_favIconFilled, m_favIconOutline,
          [this](unsigned int row) {
            if (row >= m_model->GetCount())
              return;
            const Channel &ch = m_model->GetChannel(row);

            bool isFav = false;
            if (auto *mf =
                    dynamic_cast<MainFrame *>(wxGetTopLevelParent(this))) {
              if (auto *app = mf->getApplication()) {
                isFav = app->getFavoritesManager().isFavorite(ch);
              }
            }
            OnFavoriteToggled(ch, !isFav);
          }),
      3, 40, wxALIGN_CENTER, wxDATAVIEW_COL_RESIZABLE);

  AppendColumn(favCol);
  favCol->SetSortable(true);

  AppendTextColumn(_U("Group"), 4, wxDATAVIEW_CELL_INERT, wxCOL_WIDTH_AUTOSIZE,
                   wxALIGN_LEFT)
      ->SetSortable(true);

  AppendTextColumn(_U("Language"), 5, wxDATAVIEW_CELL_INERT, 100, wxALIGN_LEFT)
      ->SetSortable(true);

  AppendTextColumn(_U("Country"), 6, wxDATAVIEW_CELL_INERT, 100, wxALIGN_LEFT)
      ->SetSortable(true);
}

// ---------------------------------------------------------------------------
// Helpers: visible row, restore
// ---------------------------------------------------------------------------
int BaseChannelList::GetTopVisibleRow() {
  wxDataViewItem item = GetTopItem();
  if (!item.IsOk())
    return 0;
  return m_model->GetRow(item);
}

void BaseChannelList::RestoreTopVisibleRow(int row) {
  if (row < 0 || row >= (int)m_model->GetCount())
    return;
  wxDataViewItem item = m_model->GetItem(row);
  if (item.IsOk())
    EnsureVisible(item);
}

// ---------------------------------------------------------------------------
// Favorites sync
// ---------------------------------------------------------------------------
void BaseChannelList::BeginFavoritesSync() {
  m_favSyncDepth.fetch_add(1);
  m_syncingFavorites = true;
}

void BaseChannelList::EndFavoritesSync() {
  int prev = m_favSyncDepth.fetch_sub(1);
  if (prev <= 1) {
    m_syncingFavorites = false;
    m_favSyncDepth.store(0);
  }
}

// ---------------------------------------------------------------------------
// LoadChannels
// ---------------------------------------------------------------------------
void BaseChannelList::LoadChannels(const std::vector<Channel> &channels,
                                   const std::string &playlistName) {
  PROFILE_SCOPE("BaseChannelList::LoadChannels");

  if (m_closing.load())
    return;

  m_ignoreSelectionEvents = true;

  m_playlistName = playlistName;
  double cs = GetContentScale(this);
  int physSize = std::max(1, (int)std::round(LIST_LOGO_SIZE_DIP * cs));

  const size_t initialCount = std::min<size_t>(50, channels.size());
  std::vector<Channel> initialBatch(channels.begin(),
                                    channels.begin() + initialCount);

  for (auto &ch : initialBatch)
    if (ch.getPlaylistName().empty())
      ch.setPlaylistName(playlistName);

  ClearPendingLoads();

  m_model->SetChannels(initialBatch, playlistName, physSize, cs);

  if (auto *mf = dynamic_cast<MainFrame *>(wxGetTopLevelParent(this))) {
    if (auto *app = mf->getApplication()) {
      m_model->SetFavoriteChecker([app](const Channel &c) {
        return app->getFavoritesManager().isFavorite(c);
      });
    }
  }

  ResetVisibleRange();

  Refresh();
  Update();

  size_t top = (size_t)GetTopVisibleRow();
  size_t visible = (size_t)GetCountPerPage();
  if (visible == 0) {
    int rowH = 40;
    visible = std::max<size_t>(1, (size_t)(GetClientSize().GetHeight() / rowH));
  }

  size_t modelCount = m_model->GetCount();

  // Стартовый префетч: 5 экранов от видимой зоны. Ярусовый basePrefetch
  // и бюджет очереди — потолки поверх экранной нормы.
  size_t prefetchLimit = std::min(m_dynamicPrefetch.load(), modelCount);
  prefetchLimit =
      std::min(prefetchLimit,
               std::max<size_t>(visible * kPrefetchScreens, kPrefetchMinRows));
  prefetchLimit = std::min(prefetchLimit, m_maxTotalPending / 4 + (size_t)50);

  size_t visibleEnd = std::min(modelCount, top + visible);
  size_t prefetchEnd = std::min(modelCount, visibleEnd + prefetchLimit);

  for (size_t i = top; i < visibleEnd; ++i)
    m_model->RequestLogoLoadIfMissing((unsigned int)i, true);

  for (size_t i = visibleEnd; i < prefetchEnd; ++i)
    m_model->RequestLogoLoadIfMissing((unsigned int)i, false);

  if (!channels.empty()) {
    const int id = GetId();
    CallAfterSafeById(id, [id]() {
      wxWindow *w = wxWindow::FindWindowById(id);
      if (!w)
        return;
      auto *self = dynamic_cast<BaseChannelList *>(w);
      if (!self || self->m_closing.load())
        return;
      self->DoLazyLoad();
    });
  }
  m_ignoreSelectionEvents = false;
}

void BaseChannelList::LoadFavoritesChannels(
    const std::vector<Channel> &channels, const std::string &playlistName) {
  m_ignoreSelectionEvents = true;

  double cs = GetContentScale(this);
  int physSize = std::max(1, (int)std::round(LIST_LOGO_SIZE_DIP * cs));

  m_model->SetChannels(channels, playlistName, physSize, cs);

  if (auto *mf = dynamic_cast<MainFrame *>(wxGetTopLevelParent(this))) {
    if (auto *app = mf->getApplication()) {
      m_model->SetFavoriteChecker([app](const Channel &c) {
        return app->getFavoritesManager().isFavorite(c);
      });
    }
  }

  m_ignoreSelectionEvents = false;
}

// ---------------------------------------------------------------------------
// Event handlers
// ---------------------------------------------------------------------------
void BaseChannelList::OnDestroy(wxWindowDestroyEvent &) {
  m_closing.store(true);
  m_pendingWatchdogTimer.Stop();
}

void BaseChannelList::OnItemActivated(wxDataViewEvent &evt) {
  if (m_closing.load())
    return;

  unsigned int row = m_model->GetRow(evt.GetItem());
  int col = evt.GetColumn();
  if (row >= m_model->GetCount())
    return;

  const Channel &ch = m_model->GetChannel(row);
  OnChannelActivated(ch, col);
}

void BaseChannelList::OnColumnSorted(wxDataViewEvent &evt) {
  if (m_closing.load())
    return;

  int col = evt.GetColumn();
  wxDataViewColumn *colPtr = GetColumn(col);
  if (!colPtr)
    return;

  bool asc = colPtr->IsSortOrderAscending();
  m_model->SetSorting(col, asc);
}

void BaseChannelList::OnShowEvent(wxShowEvent &evt) {
  if (evt.IsShown()) {
    const int id = GetId();
    CallAfterSafeById(id, [id]() {
      wxWindow *w = wxWindow::FindWindowById(id);
      if (!w)
        return;
      auto *self = dynamic_cast<BaseChannelList *>(w);
      if (!self || self->m_closing.load())
        return;
      self->DoLazyLoad();
    });
  }
  evt.Skip();
}

// ---------------------------------------------------------------------------
// OnInternalIdle — главный механизм отслеживания скролла
// ---------------------------------------------------------------------------
void BaseChannelList::OnInternalIdle() {
  wxDataViewCtrl::OnInternalIdle();

  if (m_closing.load())
    return;

  wxDataViewItem topItem = GetTopItem();
  size_t newTop = 0;

  if (topItem.IsOk())
    newTop = m_model->GetRow(topItem);

  if (newTop != m_lastTopRow) {
    HandleVisibleRangeChange();
    m_lastTopRow = newTop;
  }
}

// ---------------------------------------------------------------------------
// DoLazyLoad
// ---------------------------------------------------------------------------
void BaseChannelList::DoLazyLoad() {
  PROFILE_SCOPE("BaseChannelList::DoLazyLoad");

  if (ShouldLogBase()) {
    LOG_DEBUG("DoLazyLoad called this=%p modelCount=%u", this,
              m_model ? m_model->GetCount() : 0);
  }

  if (m_closing.load())
    return;

  if (!IsShownOnScreen())
    return;

  if (m_model->GetCount() == 0)
    return;

  if (wxTheApp && wxTheApp->GetTopWindow()) {
    if (auto *mf = dynamic_cast<MainFrame *>(wxTheApp->GetTopWindow())) {
      if (mf->m_listState == ChannelsViewState::Uninitialized ||
          mf->m_listState == ChannelsViewState::Paused)
        return;
      if (!mf->AreLogosEnabled()) {
        m_pendingLogoLoads.clear();
        return;
      }
      if (mf->m_listState != ChannelsViewState::Ready)
        return;
    }
  }

  HandleVisibleRangeChange();
}
// ---------------------------------------------------------------------------
// HandleVisibleRangeChange
// ---------------------------------------------------------------------------
void BaseChannelList::HandleVisibleRangeChange() {
  PROFILE_SCOPE("BaseChannelList::HandleVisibleRangeChange");

  if (m_closing.load())
    return;

  size_t total = (size_t)m_model->GetCount();
  if (total == 0)
    return;

  size_t newTop = (size_t)GetAccurateTopRow();
  if (newTop >= total)
    newTop = (total > 0) ? (total - 1) : 0;

  size_t visibleCount = (size_t)GetCountPerPage();
  if (visibleCount == 0) {
    const int rowH = LIST_LOGO_SIZE_DIP;
    int h = GetClientSize().GetHeight();
    if (h > 0)
      visibleCount = std::max<size_t>(1, (size_t)(h / rowH));
    else
      visibleCount = 50;
  }

  // AppendChannels → Reset модели выставляет top в N/2. В окне append
  // (300 мс) первый прыжок > 2 экранов — почти наверняка артефакт Reset.
  // Гард one-shot: глотает только первый такой прыжок. Restore от
  // EnsureVisible (dist = |prev - N/2|) проходит штатно и делает
  // enqueue видимой зоны. End/PageDown в окне работают, если мусорный
  // idle уже сгорел флаг; иначе — после 300 мс или повторного скролла.
  if (m_lastVisibleCount > 0 && NowMs() - m_lastAppendMs.load() < 300) {
    size_t dist = (newTop > m_lastTopRow) ? (newTop - m_lastTopRow)
                                          : (m_lastTopRow - newTop);
    if (dist > visibleCount * 2 && !m_appendGuardUsed.exchange(true)) {
      if (ShouldLogBase())
        LOG_DEBUG("LOGO-SKIP-APPEND newTop=%zu prev=%zu dist=%zu", newTop,
                  m_lastTopRow, dist);
      m_lastTopRow = newTop;
      return;
    }
  }

  size_t rangeAbove = visibleCount;
  size_t rangeBelow = visibleCount;

  size_t start = (newTop > rangeAbove) ? newTop - rangeAbove : 0;
  size_t end = std::min(total, newTop + visibleCount + rangeBelow);

  size_t jumpDist = (newTop > m_lastTopRow) ? (newTop - m_lastTopRow)
                                            : (m_lastTopRow - newTop);

  const size_t jumpThreshold =
      std::max<size_t>(visibleCount * kLargeJumpScreens, kLargeJumpMinRows);
  if (jumpDist >= jumpThreshold) {
    std::lock_guard<std::mutex> lk(m_queueMutex);
    m_loadQueue.clear();
    m_queuedKeys.clear();
    m_pendingLogoLoads.clear();
    // Известный риск: очистка pending при живых in-flight загрузках
    // даст повторный GetLogoAsync при быстром возврате назад.
    // Отменять in-flight нельзя, поэтому здесь это не лечится —
    // порог подобран так, чтобы чистка случалась только при реальном
    // прыжке, а не при подрагивании.
    if (ShouldLogBase())
      LOG_DEBUG("LOGO-JUMP-CLEAR dist=%zu threshold=%zu q=%zu", jumpDist,
                jumpThreshold, m_loadQueue.size());
  }

  for (size_t row = start; row < end; ++row) {
    bool highPriority = (row >= newTop && row < newTop + visibleCount);
    m_model->RequestLogoLoadIfMissing((unsigned int)row, highPriority);
  }

  m_lastTopRow = newTop;
  m_lastVisibleCount = visibleCount;
}

// ---------------------------------------------------------------------------
// EnqueueRowLoad
// ---------------------------------------------------------------------------
void BaseChannelList::EnqueueRowLoad(size_t row, bool highPriority) {
  if (m_closing.load())
    return;

  if (row >= (size_t)m_model->GetCount())
    return;

  if (m_queuePaused.load() || m_loadingPaused.load())
    return;

  const Channel &ch = m_model->GetChannel((unsigned int)row);
  const std::string url = ch.getLogo();
  if (url.empty())
    return;

  // Ключ берём из модели
  std::string key = m_model->MakeCacheKeyForRow((unsigned int)row);
  uint64_t now = NowMs();

  {
    std::lock_guard<std::mutex> lk(m_queueMutex);

    if (m_pendingLogoLoads.count(key))
      return;

    if (m_queuedKeys.count(key)) {
      // Уже в очереди. Если строка стала видимой, а стоит как prefetch —
      // продвигаем в голову: дедуп не даёт пере-поставить её с prio 0,
      // без промоции она стартует последней, позади prefetch-хвоста.
      // Поля (enqueueTs, retryCount, modelVer) сохраняем: та же загрузка,
      // waitMs в логах остаётся честным полным ожиданием.
      if (highPriority) {
        for (auto it2 = m_loadQueue.begin(); it2 != m_loadQueue.end();
             ++it2) {
          if (it2->row == row && it2->priority != 0) {
            QueueItem promoted = *it2;
            promoted.priority = 0;
            m_loadQueue.erase(it2);
            // Insert перед первым prefetch — та же причина, что в
            // основном enqueue: push_front разворачивает порядок.
            auto insertPos = std::find_if(
                m_loadQueue.begin(), m_loadQueue.end(),
                [](const QueueItem &q) { return q.priority > 0; });
            m_loadQueue.insert(insertPos, promoted);
            break;
          }
        }
        // Фикс латентного бага: старый комментарий утверждал, что
        // Schedule вызовется в конце EnqueueRowLoad, но промоушен
        // сидит внутри if (m_queuedKeys.count) → return; — до конца
        // функции управление не доходило. Промоушен работал только
        // за счёт соседних enqueue'ей в том же HandleVisibleRangeChange.
        ScheduleProcessLoadQueue();
      }
      return;
    }

    if (LogoCache::GetCachedBitmapPtr(key)) {
      GetModel()->UpdateRowByName(ch.getPlaylistName(), ch.getName());
      return;
    }

    size_t totalPending = m_pendingLogoLoads.size() + m_loadQueue.size();
    if (totalPending >= m_maxTotalPending) {
      if (!highPriority)
        return;

      if (!m_loadQueue.empty()) {
        const QueueItem &back = m_loadQueue.back();
        std::string qkey = m_model->MakeCacheKeyForRow((unsigned int)back.row);
        m_queuedKeys.erase(qkey);
        m_loadQueue.pop_back();
      }
    }

    uint64_t modelVer = m_model ? m_model->GetModelVersion() : 0;
    int priority = highPriority ? 0 : 1;

    QueueItem qi{row, priority, modelVer, now, 0};
    if (priority == 0) {
      // Insert перед первым prefetch, не push_front: HandleVisibleRangeChange
      // итерирует row по возрастанию, push_front разворачивает порядок —
      // row=49 стартует первым, row=0 последним (см. cold.log). Insert
      // сохраняет обработку сверху вниз, prefetch всегда в хвосте.
      auto insertPos = std::find_if(
          m_loadQueue.begin(), m_loadQueue.end(),
          [](const QueueItem &q) { return q.priority > 0; });
      m_loadQueue.insert(insertPos, qi);
    } else {
      m_loadQueue.push_back(qi);
    }

    m_queuedKeys.insert(key);

    AddKeyMapping(key, row);

    if (ShouldLogBase())
      LOG_DEBUG("LOGO-ENQ row=%zu prio=%d q=%zu inflight=%d", row, priority,
                m_loadQueue.size(), m_inflightLoads.load());
  }

  ScheduleProcessLoadQueue();
}

void BaseChannelList::processLoadQueue() {
  PROFILE_SCOPE("BaseChannelList::processLoadQueue");

  if (m_closing.load())
    return;
  if (m_queuePaused.load() || m_loadingPaused.load())
    return;

  bool expected = false;
  if (!m_processing.compare_exchange_strong(expected, true))
    return;

  const size_t kMaxStartsPerPass = 5;

  // Резерв слотов для видимых строк: prefetch не имеет права занимать
  // последние reserve слотов. Видимая строка всегда имеет свободный слот
  // в момент остановки скролла. clamp(·/3, 1, 3): 2→1, 3→1, 6→2, 9+→3.
  const int reserve = std::clamp<int>(m_maxConcurrentLoads / 3, 1, 3);

  int inflight = m_inflightLoads.load();
  int canStart = std::max(0, m_maxConcurrentLoads - inflight);
  size_t startsAllowed = std::min<size_t>((size_t)canStart, kMaxStartsPerPass);

  if (startsAllowed == 0) {
    m_processing.store(false);
    return;
  }

  std::vector<QueueItem> toStart;
  toStart.reserve(startsAllowed);

  {
    std::lock_guard<std::mutex> lk(m_queueMutex);

    if (m_loadQueue.empty()) {
      m_processing.store(false);
      return;
    }

    for (auto it = m_loadQueue.begin();
         it != m_loadQueue.end() && toStart.size() < startsAllowed;) {

      const QueueItem &qi = *it;

      if (qi.row >= (size_t)m_model->GetCount()) {
        it = m_loadQueue.erase(it);
        continue;
      }

      const Channel &c = m_model->GetChannel((unsigned int)qi.row);
      const std::string url = c.getLogo();
      if (url.empty()) {
        it = m_loadQueue.erase(it);
        continue;
      }

      // Ключ — из модели. Совпадает с тем, что заполнил GetValueByRow.
      std::string key = m_model->MakeCacheKeyForRow((unsigned int)qi.row);

      if (m_pendingLogoLoads.count(key)) {
        ++it;
        continue;
      }

      if (qi.priority > 0) {
        // Прогнозируемый inflight: летящее сейчас + собранное в этом
        // проходе (InflightGuard создаётся позже, при запуске — поэтому
        // простая проверка m_inflightLoads на двух prefetch подряд
        // пропустила бы оба). continue, не break: видимые при обходе
        // встречаются позже и проходят безусловно.
        const int projected = m_inflightLoads.load() + (int)toStart.size();
        if (projected >= m_maxConcurrentLoads - reserve) {
          ++it;
          continue;
        }
      }

      toStart.push_back(qi);

      // Удаляем ключ из очереди и из маппинга
      m_queuedKeys.erase(key);
      RemoveKeyMapping(key);

      it = m_loadQueue.erase(it);
    }
  }

  // Запускаем загрузки для извлечённых элементов
  for (const auto &qi : toStart) {
    if (m_closing.load())
      break;

    size_t row = qi.row;
    if (row >= (size_t)m_model->GetCount())
      continue;

    Channel ch = m_model->GetChannel((unsigned int)row);
    std::string url = ch.getLogo();
    if (url.empty())
      continue;

    // Ключ — из модели.
    std::string key = m_model->MakeCacheKeyForRow((unsigned int)row);

    // Физический размер bitmap и scale — из модели (зафиксированы в
    // SetChannels/AppendChannels). Ключ — тоже из модели.
    int logoPhysSize = m_model->GetLogoPhysSize();
    if (logoPhysSize <= 0)
      logoPhysSize = std::max(
          1, (int)std::round(LIST_LOGO_SIZE_DIP * GetContentScale(this)));
    double cs = m_model->GetContentScale();

    {
      std::lock_guard<std::mutex> lk(m_queueMutex);
      if (m_pendingLogoLoads.count(key))
        continue;

      m_pendingLogoLoads[key] = NowMs();

      std::string host = ExtractHostSimple(url);
      m_inflightPerHost[host] = m_inflightPerHost[host] + 1;
    }

    std::shared_ptr<InflightGuard> inflightGuard =
        std::make_shared<InflightGuard>(m_inflightLoads);
    m_diag_started.fetch_add(1);

    if (ShouldLogBase())
      LOG_DEBUG("LOGO-STRT row=%zu prio=%d waitMs=%llu inflight=%d q=%zu", row,
                qi.priority, (unsigned long long)(NowMs() - qi.enqueueTs),
                m_inflightLoads.load(), m_loadQueue.size());
                
    const uint64_t expectedModelVer = qi.modelVer;
    const int localWinId = GetId();
    const std::string pl = ch.getPlaylistName();
    const std::string nm = ch.getName();
    const std::string urlCopy = url;
    const std::string keyCopy = key;
    size_t rowCopy = row;

    LogoCache::GetLogoAsync(
        pl, nm, urlCopy, logoPhysSize, logoPhysSize, /*dpiY=*/0,
        [localWinId, keyCopy, rowCopy, pl, nm, urlCopy, expectedModelVer, cs,
         inflightGuard, qi](LogoCache::LogoBitmapPtr bmpPtr) {
          auto bmp_copy = bmpPtr;

          CallAfterSafeById(localWinId, [keyCopy, rowCopy, pl, nm, urlCopy,
                                         expectedModelVer, cs, inflightGuard,
                                         bmp_copy, qi](wxWindow *w) {
            auto *list = dynamic_cast<BaseChannelList *>(w);
            if (!list || list->m_closing.load()) {
              return;
            }

            // Если content scale между запросом и ответом изменился —
            // отбрасываем результат.
            double nowCs = GetContentScale(w);
            if (std::abs(nowCs - cs) > 0.001) {
              std::lock_guard<std::mutex> lk(list->m_queueMutex);
              list->m_pendingLogoLoads.erase(keyCopy);
              std::string host = ExtractHostSimple(urlCopy);
              auto hit = list->m_inflightPerHost.find(host);
              if (hit != list->m_inflightPerHost.end()) {
                hit->second = std::max(0, hit->second - 1);
                if (hit->second == 0)
                  list->m_inflightPerHost.erase(hit);
              }
              return;
            }

            if (!bmp_copy || !bmp_copy->IsOk()) {
              {
                std::lock_guard<std::mutex> lk(list->m_queueMutex);
                list->m_pendingLogoLoads.erase(keyCopy);

                std::string host = ExtractHostSimple(urlCopy);
                auto hit = list->m_inflightPerHost.find(host);
                if (hit != list->m_inflightPerHost.end()) {
                  hit->second = std::max(0, hit->second - 1);
                  if (hit->second == 0)
                    list->m_inflightPerHost.erase(hit);
                }

                if (list->m_queuedKeys.find(keyCopy) ==
                    list->m_queuedKeys.end()) {
                  int newRetry = qi.retryCount + 1;
                  if (newRetry <= 3) {
                    list->m_queuedKeys.insert(keyCopy);
                    QueueItem retryQi{rowCopy, 1, expectedModelVer, NowMs(),
                                      newRetry};
                    list->m_loadQueue.push_back(retryQi);
                    list->AddKeyMapping(keyCopy, rowCopy);
                  } else {
                    LOG_DEBUG("Logo load permanently failed for key=%s",
                              keyCopy.c_str());
                  }
                }
              }
              list->ScheduleProcessLoadQueue();
              return;
            }

            {
              std::lock_guard<std::mutex> lk(list->m_queueMutex);

              uint64_t startedMs = 0;
              auto pit = list->m_pendingLogoLoads.find(keyCopy);
              if (pit != list->m_pendingLogoLoads.end()) {
                startedMs = pit->second;
                list->m_pendingLogoLoads.erase(pit);
              }

              std::string host = ExtractHostSimple(urlCopy);
              auto hit = list->m_inflightPerHost.find(host);
              if (hit != list->m_inflightPerHost.end()) {
                hit->second = std::max(0, hit->second - 1);
                if (hit->second == 0)
                  list->m_inflightPerHost.erase(hit);
              }

              // totalMs = STRT→DONE (in-flight + очереди воркеров).
              // waitMs из LOGO-STRT + totalMs здесь = полный пайплайн.
              if (ShouldLogBase() && qi.priority == 0) {
                const uint64_t totalMs = startedMs ? NowMs() - startedMs : 0;
                if (totalMs > 300) {
                  LOG_WARN("LOGO-SLOW row=%zu totalMs=%llu inflight=%d q=%zu",
                           rowCopy, (unsigned long long)totalMs,
                           list->m_inflightLoads.load(),
                           list->m_loadQueue.size());
                } else {
                  LOG_DEBUG("LOGO-DONE row=%zu totalMs=%llu inflight=%d q=%zu",
                            rowCopy, (unsigned long long)totalMs,
                            list->m_inflightLoads.load(),
                            list->m_loadQueue.size());
                }
              }
            }

            if (auto *model = list->GetModel()) {
              model->UpdateRowByIndex((unsigned int)rowCopy);
              model->SafeUpdateRowByName(pl, nm, bmp_copy, expectedModelVer);
            }

            list->ScheduleProcessLoadQueue();
          });
        },
        cs, qi.priority);
  }

  m_processing.store(false);
}

// ---------------------------------------------------------------------------
// OnPendingWatchdog
// ---------------------------------------------------------------------------
void BaseChannelList::OnPendingWatchdog(wxTimerEvent &evt) {
  (void)evt;

  if (m_closing.load())
    return;

  uint64_t now = NowMs();
  std::vector<std::pair<std::string, size_t>> toRetry; // key, row pairs

  {
    std::lock_guard<std::mutex> lk(m_queueMutex);

    for (auto &kv : m_pendingLogoLoads) {
      uint64_t age = now - kv.second;
      if (age >= kPendingStalledMs) {
        // row из маппинга O(1)
        {
          std::lock_guard<std::mutex> lk2(m_keyToRowMutex);
          auto it = m_keyToRow.find(kv.first);
          if (it != m_keyToRow.end()) {
            toRetry.push_back({kv.first, it->second});
          }
        }
      }
    }

    for (const auto &[key, row] : toRetry) {
      m_pendingLogoLoads.erase(key);
      RemoveKeyMapping(key); // Очисти маппинг
    }
  }

  // Простой и прямой retry
  for (const auto &kv : toRetry) {
    const int id = GetId();
    const int row = kv.second;
    CallAfterSafeById(id, [id, row]() {
      wxWindow *w = wxWindow::FindWindowById(id);
      if (!w)
        return;
      auto *self = dynamic_cast<BaseChannelList *>(w);
      if (!self || self->m_closing.load())
        return;
      if (row >= 0 && row < static_cast<int>(self->m_model->GetCount())) {
        self->EnqueueRowLoad(row, true);
      }
    });
  }
}

// ---------------------------------------------------------------------------
// ExtractHost
// ---------------------------------------------------------------------------
std::string BaseChannelList::ExtractHost(const std::string &url) {
  return ExtractHostSimple(url);
}

void BaseChannelList::PauseLogoLoading() {
  PROFILE_SCOPE("BaseChannelList::PauseLogoLoading");
  if (m_closing.load())
    return;

  m_queuePaused.store(true);
  m_loadingPaused.store(true);

  {
    std::lock_guard<std::mutex> lk(m_queueMutex);
    m_loadQueue.clear();
    m_inflightPerHost.clear();
    m_queuedKeys.clear();
    m_pendingLogoLoads.clear();
  }

  {
    std::lock_guard<std::mutex> lk(m_keyToRowMutex);
    m_keyToRow.clear();
  }
}

void BaseChannelList::ResumeLogoLoading() {
  PROFILE_SCOPE("BaseChannelList::ResumeLogoLoading");
  LOG_DEBUG("BaseChannelList::ResumeLogoLoading start");
  if (m_closing.load())
    return;

  // Respect MainFrame state
  if (wxTheApp && wxTheApp->GetTopWindow()) {
    if (auto *mf = dynamic_cast<MainFrame *>(wxTheApp->GetTopWindow())) {
      if (!mf->AreLogosEnabled())
        return;
      if (mf->m_listState != ChannelsViewState::Ready)
        return;
    }
  }

  // ------------------------------------------------------------
  // Performance mode auto-selection (RAM + CPU + playlist size)
  // ------------------------------------------------------------
  {
    size_t availMB = GetAvailableRAM_MB();
    unsigned int cores =
        std::max<unsigned int>(1, std::thread::hardware_concurrency());
    size_t modelCount = m_model ? m_model->GetCount() : 0;

    PerformanceTuning t = GetPerformanceTuning(availMB, cores, modelCount);
    m_perfMode = DetectPerformanceMode(availMB, cores, modelCount);

    // Apply tuning
    m_maxConcurrentLoads = std::max(2, t.maxConcurrentLoads);
    m_maxTotalPending = std::clamp<size_t>(t.maxTotalPending, 100, 50000);

    // Base prefetch for adaptive logic
    m_dynamicPrefetch.store(
        std::clamp<size_t>(t.basePrefetch, (size_t)100, (size_t)50000));

    // Apply LRU limits to LogoCache
    LogoCache::SetCacheLimits(t.lru.rowLRU, t.lru.tileLRU);

    if (ShouldLogBase()) {
      LOG_DEBUG("PerfMode=%d availMB=%zu cores=%u modelCount=%zu "
                "maxConcurrent=%d maxPending=%zu basePrefetch=%zu "
                "lru_rowLRU=%d lru_tileLRU=%d",
                (int)m_perfMode, availMB, cores, modelCount,
                m_maxConcurrentLoads, m_maxTotalPending, t.basePrefetch,
                t.lru.rowLRU, t.lru.tileLRU);
    }
  }

  // ------------------------------------------------------------
  // Per-host throttling (unchanged)
  // ------------------------------------------------------------
  m_maxPerHost = std::clamp<int>(
      std::max<int>(2, (int)std::min<unsigned int>(m_maxConcurrentLoads, 8u)),
      2, 24);

  // ------------------------------------------------------------
  // Resume loading
  // ------------------------------------------------------------
  m_loadingPaused.store(false);
  m_queuePaused.store(false);

  if (m_model && m_model->GetCount() > 0) {
    CoalescedDoLazyLoadSchedule();
  }
  LOG_DEBUG("BaseChannelList::ResumeLogoLoading end");
}

void BaseChannelList::OnDPIChanged(wxDPIChangedEvent &evt) {
  PROFILE_SCOPE("BaseChannelList::OnDPIChanged");

  PauseLogoLoading();
  LogoCache::ClearScaled();

  m_ignoreSelectionEvents = true;
  if (m_model)
    m_model->Reset(m_model->GetCount());
  m_ignoreSelectionEvents = false;

  int localWinId = GetId();
  CallAfterSafeById(localWinId, [](wxWindow *w) {
    auto *self = dynamic_cast<BaseChannelList *>(w);
    if (!self)
      return;
    if (self->m_closing.load())
      return;
    self->ResumeLogoLoading();
    self->Refresh();
  });

  evt.Skip();
}

void BaseChannelList::ResetVisibleRange() {
  std::lock_guard<std::mutex> lk(m_queueMutex);
  m_lastTopRow = 0;
  m_lastVisibleCount = 0;
  ++m_lazySeq;

  m_loadQueue.clear();
  m_inflightPerHost.clear();
  m_queuedKeys.clear();
  m_pendingLogoLoads.clear();

  {
    std::lock_guard<std::mutex> lk2(m_keyToRowMutex);
    m_keyToRow.clear();
  }
}

void BaseChannelList::NoteAppendApplied() {
  m_lastAppendMs.store(NowMs());
  m_appendGuardUsed.store(false);
}

void BaseChannelList::CoalescedDoLazyLoadSchedule() {
  const int id = GetId();
  if (m_appendCoalesced.exchange(true))
    return;

  CallAfterSafeById(id, [id]() {
    wxWindow *w = wxWindow::FindWindowById(id);
    if (!w)
      return;
    auto *self = dynamic_cast<BaseChannelList *>(w);
    if (!self)
      return;
    self->m_appendCoalesced.store(false);
    self->DoLazyLoad();
  });
}

int BaseChannelList::GetCountPerPage() const {
  int rowH = 40;
  int h = GetClientSize().GetHeight();
  if (h <= 0)
    return 0;
  return std::max(1, h / rowH);
}

bool BaseChannelList::IsShownOnScreen() const {
#if wxCHECK_VERSION(3, 1, 0)
  return wxWindow::IsShownOnScreen();
#else
  if (!IsShown())
    return false;
  wxWindow *top = wxTheApp ? wxTheApp->GetTopWindow() : nullptr;
  if (!top)
    return true;
  return top->IsShown();
#endif
}

int BaseChannelList::GetAccurateTopRow() {
  wxDataViewItem topItem = GetTopItem();

  if (!HasScrollbar(wxVERTICAL)) {
    if (topItem.IsOk())
      return m_model->GetRow(topItem);
    return 0;
  }

  const int rowH = LIST_LOGO_SIZE_DIP;

  int scrollPos = 0;
  if (GetScrollThumb(wxVERTICAL) > 0) {
    scrollPos = GetScrollPos(wxVERTICAL);
    if (scrollPos < 0)
      scrollPos = 0;
  }

  int fromScroll = (rowH > 0) ? (scrollPos / rowH) : 0;

  if (topItem.IsOk()) {
    int fromTop = m_model->GetRow(topItem);
    return std::max(0, std::min(fromScroll, fromTop));
  }

  return std::max(0, fromScroll);
}

void BaseChannelList::OnProcessQueueTimer(wxTimerEvent &) {
  // Проверяем, есть ли работа (на случай, если очередь опустела за время
  // задержки)
  if (m_loadQueue.empty() && m_pendingLogoLoads.empty()) {
    return;
  }
  processLoadQueue();
}

void BaseChannelList::ClearPendingLoads() {
  std::lock_guard<std::mutex> lock(m_queueMutex);
  m_loadQueue.clear();
  m_pendingLogoLoads.clear();
  m_queuedKeys.clear();
  m_inflightPerHost.clear();
  // Если есть другие очереди — очистить их
}

bool BaseChannelList::SelectChannel(const Channel &ch) {
  if (!m_model)
    return false;
  int count = m_model->GetCount();
  for (int i = 0; i < count; ++i) {
    const Channel &c = m_model->GetChannel(i);
    if (c.getName() == ch.getName() &&
        c.getPlaylistName() == ch.getPlaylistName()) {
      wxDataViewItem item = m_model->GetItem(i);
      Select(item);
      SetCurrentItem(item);
      EnsureVisible(item);
      return true;
    }
  }
  return false;
}
