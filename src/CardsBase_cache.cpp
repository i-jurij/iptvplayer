#include "Application.h"
#include "CardsBase.h"
#include "LogControl.h"
#include "LogoCache.h"
#include "MainFrame.h"
#include "Profiler.h"
#include "Utils.h"

#include <algorithm>
#include <mutex>

void CardsBase::RequestLogo(size_t index) {
  PROFILE_SCOPE("CardsBase::RequestLogo");
  LOG_DEBUG("[DIAG] CB::RequestLogo idx=%zu", index);

  if (auto *mf = GetMainFrame();
      mf && mf->m_gridState != ChannelsViewState::Ready)
    return;

  if (wxWindow *top = wxGetTopLevelParent(this)) {
    if (auto *mf = dynamic_cast<MainFrame *>(top)) {
      if (!mf->AreLogosEnabled())
        return;
    }
  }

  if (index >= m_channels.size())
    return;
  if (m_loadingPaused.load(std::memory_order_relaxed))
    return;

  Channel chCopy = m_channels[index];
  const std::string url = chCopy.getLogo();
  if (url.empty())
    return;

  double cs = GetContentScale(this);
  int physW = std::max(1, (int)std::round(m_logoW * cs));
  int physH = std::max(1, (int)std::round(m_logoH * cs));
  int scale100 = std::max(100, (int)std::round(cs * 100.0));

  const std::string key = LogoCache::MakeScaledKey(
      chCopy.getPlaylistName(), chCopy.getName(), physW, physH, scale100);

  if (LogoCache::GetCachedBitmapPtr(key))
    return;

  // Дедуп: ключ уже в полёте (RequestLogo или ProcessLogoQueue).
  LOG_DEBUG("[DIAG] CB::RequestLogo check key=%s pending=%d", key.c_str(),
            (int)m_pendingLogoKeys.count(key));
  if (m_pendingLogoKeys.count(key))
    return;

  // Лимит: все слоты заняты — в очередь с приоритетом 0 (как фаворит).
  // Голый return оставил бы карточку без логотипа до случайного paint.
  // Priority 1 ставил видимый канал вровень с prefetch — при полной
  // очереди (см. лог: queue=22, launched=1) видимый ждал за prefetch.
  // Priority 0 — в голову очереди, впереди prefetch.
  if (m_activeLoads >= m_dynamicParallel) {
    EnqueueLogoPriority(index, 0);
    return;
  }

  uint64_t ver = m_channelsVersion.load(std::memory_order_relaxed);
  uint64_t cacheVer = m_cacheVersion.load(std::memory_order_relaxed);

  m_pendingLogoKeys.insert(key);
  m_activeLoads++;
  m_lastLoadStart = wxGetUTCTimeMillis();

  LOG_DEBUG("[DIAG] CB::RequestLogo START idx=%zu active=%d par=%d url=%s",
            index, m_activeLoads, m_dynamicParallel, url.c_str());

  LogoCache::GetLogoAsync(
      chCopy.getPlaylistName(), chCopy.getName(), url, physW, physH,
      /*dpiY=*/0,
      [this, index, ver, cacheVer, key,
       chCopy](LogoCache::LogoBitmapPtr bmpPtr) {
        auto bmp_copy = bmpPtr;
        auto key_copy = key;
        auto ch_copy = chCopy;
        auto idx_copy = index;
        auto ver_copy = ver;
        auto cacheVer_copy = cacheVer;

        wxTheApp->CallAfter([this, idx_copy, ver_copy, cacheVer_copy, key_copy,
                             bmp_copy, ch_copy]() {
          LOG_DEBUG("[DIAG] CB::RequestLogo DONE idx=%zu bmp=%d active=%d",
                    idx_copy, (bmp_copy && bmp_copy->IsOk()) ? 1 : 0,
                    m_activeLoads);
          // Снимаем ключ ПЕРВОЙ строкой — до всех проверок версий.
          // Иначе при смене версий ключ залипнет навсегда.
          m_pendingLogoKeys.erase(key_copy);

          if (m_activeLoads > 0)
            m_activeLoads--;

          // Измеряем время и здесь: первый показ идёт через
          // RequestLogo, и без этого адаптив слеп (m_lastLoadTimeMs
          // менялся только в ProcessLogoQueueImpl). Замер — до проверок
          // версий, как и в Impl: даже «устаревшая» загрузка даёт честную
          // длительность, EMA не теряет данные.
          int elapsed = 0;
          if (m_lastLoadStart > 0) {
            wxLongLong delta = wxGetUTCTimeMillis() - m_lastLoadStart;
            if (delta > 0) {
              elapsed = static_cast<int>(delta.GetLo());
            }
          }
          m_lastLoadTimeMs = (m_lastLoadTimeMs * 3 + elapsed) / 4;

          if (m_channelsVersion.load(std::memory_order_relaxed) != ver_copy)
            return;
          if (m_cacheVersion.load(std::memory_order_relaxed) != cacheVer_copy)
            return;
          if (idx_copy >= m_channels.size())
            return;

          const Channel &cur = m_channels[idx_copy];
          if (cur.getName() != ch_copy.getName() ||
              cur.getPlaylistName() != ch_copy.getPlaylistName())
            return;
          if (!bmp_copy || !bmp_copy->IsOk() || m_closing)
            return;

          // tile‑only: обновляем только тайл и карточку
          RenderTile(idx_copy);
          MarkCardDirty((int)idx_copy);

          if (!m_logoQueuePQ.empty() && !m_logoTimer.IsRunning())
            m_logoTimer.StartOnce(1);
        });
      },
      cs);
}

void CardsBase::ProcessLogoQueue(wxTimerEvent &) { ProcessLogoQueueImpl(); }

void CardsBase::ProcessLogoQueueImpl() {
  PROFILE_SCOPE("CardsBase::ProcessLogoQueue");
  LOG_DEBUG("[DIAG] CB::ProcessLogoQueueImpl start queue=%zu active=%d par=%d",
            m_logoQueuePQ.size(), m_activeLoads, m_dynamicParallel);

  if (auto *mf = GetMainFrame();
      mf && mf->m_gridState != ChannelsViewState::Ready)
    return;

  if (wxWindow *top = wxGetTopLevelParent(this)) {
    if (auto *mf = dynamic_cast<MainFrame *>(top)) {
      if (!mf->AreLogosEnabled()) {
        m_logoTimer.Stop();
        m_logoQueuePQ.clear();
        return;
      }
    }
  }

  // Адаптив отключён: m_lastLoadTimeMs включает ожидание воркера
  // IconManager, из-за чего параллелизм режется при насыщении пула.
  // Сеть ограничивает curl-лимит, CPU — пул воркеров.
  m_dynamicParallel = m_maxParallelLoads;

  if (m_logoQueuePQ.empty()) {
    m_logoTimer.Stop();
    return;
  }

  // Потолок итераций: весь текущий бэклог + запас на requeue. Защита
  // от зацикливания, если все задачи в очереди — requeue-ветки.
  int maxIter = (int)m_logoQueuePQ.size() + m_dynamicParallel * 2;
  int iter = 0;

  while (iter++ < maxIter && !m_logoQueuePQ.empty() &&
         m_activeLoads < m_dynamicParallel) {

    // Requeue-ветка paused: pause не меняется за тик → break, не continue.
    if (m_loadingPaused.load(std::memory_order_relaxed))
      break;

    LogoTask task = m_logoQueuePQ.front();
    m_logoQueuePQ.pop_front();

    size_t index = task.index;
    if (index >= m_channels.size())
      continue;

    const Channel ch = m_channels[index];
    const std::string url = ch.getLogo();
    if (url.empty())
      continue;

    double cs = GetContentScale(this);
    int physW = std::max(1, (int)std::round(m_logoW * cs));
    int physH = std::max(1, (int)std::round(m_logoH * cs));
    int scale100 = std::max(100, (int)std::round(cs * 100.0));
    const uint64_t ver = m_channelsVersion.load(std::memory_order_relaxed);

    const std::string key = LogoCache::MakeScaledKey(
        ch.getPlaylistName(), ch.getName(), physW, physH, scale100);

    if (LogoCache::GetCachedBitmapPtr(key))
      continue;

    if (m_pendingLogoKeys.count(key))
      continue;

    // --- Предиктивный prefetch ---
    int sx, sy;
    GetViewStart(&sx, &sy);
    int px, py;
    GetScrollPixelsPerUnit(&px, &py);
    if (px <= 0)
      px = 1;
    if (py <= 0)
      py = 1;

    const int scrollY = sy * py;
    const int clientH = GetClientSize().GetHeight();
    const int row = index / m_cols;
    const int y = row * m_rowH;

    bool visible = !(y + m_rowH < scrollY - m_rowH * 2 ||
                     y > scrollY + clientH + m_rowH * 2);

    if (visible && task.priority > 1) {
      EnqueueLogoPriority(index, 1);
      continue;
    }

    int prefetchRows = 4;
    int predictedRow = row + m_scrollDirection * prefetchRows;

    if (m_scrollDirection != 0) {
      int totalRows = (int)((m_channels.size() + m_cols - 1) / m_cols);
      if (predictedRow >= 0 && predictedRow < totalRows) {
        int predictedIndex = predictedRow * m_cols + (index % m_cols);
        if (predictedIndex < (int)m_channels.size()) {
          const Channel preCh = m_channels[predictedIndex];
          const std::string preUrl = preCh.getLogo();
          if (!preUrl.empty()) {
            const std::string preKey = LogoCache::MakeScaledKey(
                preCh.getPlaylistName(), preCh.getName(), physW, physH,
                scale100);
            if (!LogoCache::GetCachedBitmapPtr(preKey)) {
              EnqueueLogoPriority(predictedIndex, 2);
            }
          }
        }
      }
    }

    bool isFav = false;
    if (MainFrame *mf = dynamic_cast<MainFrame *>(wxGetTopLevelParent(this))) {
      isFav = mf->getApplication()->getFavoritesManager().isFavorite(ch);
    }
    int basePriority = isFav ? 0 : task.priority;
    if (basePriority != task.priority) {
      EnqueueLogoPriority(index, basePriority);
      continue;
    }

    const uint64_t cacheVer = m_cacheVersion.load(std::memory_order_relaxed);

    LOG_DEBUG("[DIAG] CB::Impl insert key=%s", key.c_str());
    m_pendingLogoKeys.insert(key);
    m_activeLoads++;
    m_lastLoadStart = wxGetUTCTimeMillis();

    LogoCache::GetLogoAsync(
        ch.getPlaylistName(), ch.getName(), url, physW, physH, /*dpiY=*/0,
        [this, index, ver, cacheVer, key, ch](LogoCache::LogoBitmapPtr bmpPtr) {
          auto bmp_copy = bmpPtr;
          auto key_copy = key;
          auto ch_copy = ch;
          auto idx_copy = index;
          auto ver_copy = ver;
          auto cacheVer_copy = cacheVer;

          wxTheApp->CallAfter([this, idx_copy, ver_copy, cacheVer_copy,
                               key_copy, bmp_copy, ch_copy]() {
            m_pendingLogoKeys.erase(key_copy);

            if (m_activeLoads > 0)
              m_activeLoads--;

            // --- Измеряем время загрузки ---
            int elapsed = 0;
            if (m_lastLoadStart > 0) {
              wxLongLong delta = wxGetUTCTimeMillis() - m_lastLoadStart;
              if (delta > 0) {
                elapsed = static_cast<int>(delta.GetLo());
              }
            }
            m_lastLoadTimeMs = (m_lastLoadTimeMs * 3 + elapsed) / 4;

            if (m_channelsVersion.load(std::memory_order_relaxed) != ver_copy)
              return;
            if (m_cacheVersion.load(std::memory_order_relaxed) != cacheVer_copy)
              return;
            if (idx_copy >= m_channels.size())
              return;

            const Channel &cur = m_channels[idx_copy];
            if (cur.getName() != ch_copy.getName() ||
                cur.getPlaylistName() != ch_copy.getPlaylistName())
              return;
            if (!bmp_copy || !bmp_copy->IsOk() || m_closing)
              return;

            RenderTile(idx_copy);
            MarkCardDirty((int)idx_copy);

            if (!m_logoQueuePQ.empty() && !m_logoTimer.IsRunning())
              m_logoTimer.StartOnce(1);
          });
        },
        cs);
  }

  LOG_DEBUG("[DIAG] CB::ProcessLogoQueueImpl done launched=%d queue=%zu active=%d",
            iter, m_logoQueuePQ.size(), m_activeLoads);

  // Следующий тик: если очередь не пуста — ждём timer; если пуста — стоп.
  if (m_logoQueuePQ.empty() && m_logoTimer.IsRunning())
    m_logoTimer.Stop();
}

void CardsBase::EnqueueLogoPriority(size_t index, int priority) {
  if ((int)m_logoQueuePQ.size() >= MAX_LOGO_QUEUE) {
    if (priority > 0)
      return;
  }

  for (auto &t : m_logoQueuePQ)
    if (t.index == index)
      return;
  LogoTask task{index, priority};
  auto it = std::find_if(
      m_logoQueuePQ.begin(), m_logoQueuePQ.end(),
      [&](const LogoTask &other) { return priority < other.priority; });
  m_logoQueuePQ.insert(it, task);
  if (!m_logoTimer.IsRunning())
    m_logoTimer.StartOnce(1);
}

void CardsBase::WarmUpFavorites() {
  PROFILE_SCOPE("CardsBase::WarmUpFavorites");

  auto *mf = GetMainFrame();
  if (!mf || !mf->AreLogosEnabled())
    return;

  if (mf && mf->m_gridState != ChannelsViewState::Ready)
    return;

  if (MainFrame *mf2 = dynamic_cast<MainFrame *>(wxGetTopLevelParent(this))) {
    auto &favMgr = mf2->getApplication()->getFavoritesManager();
    double cs = GetContentScale(this);
    int physW = std::max(1, (int)std::round(m_logoW * cs));
    int physH = std::max(1, (int)std::round(m_logoH * cs));
    int scale100 = std::max(100, (int)std::round(cs * 100.0));
    const uint64_t ver = m_channelsVersion.load(std::memory_order_relaxed);

    for (size_t i = 0; i < m_channels.size(); ++i) {
      const Channel ch = m_channels[i];
      const std::string &url = ch.getLogo();
      if (!favMgr.isFavorite(ch))
        continue;
      if (url.empty())
        continue;

      const std::string key = LogoCache::MakeScaledKey(
          ch.getPlaylistName(), ch.getName(), physW, physH, scale100);

      if (LogoCache::GetCachedBitmapPtr(key))
        continue;

      LogoCache::GetLogoAsync(
          ch.getPlaylistName(), ch.getName(), url, physW, physH, /*dpiY=*/0,
          [this, i, ver, key, ch](LogoCache::LogoBitmapPtr bmpPtr) {
            auto bmp_copy = bmpPtr;
            auto key_copy = key;
            auto ch_copy = ch;
            auto idx_copy = i;
            auto ver_copy = ver;

            wxTheApp->CallAfter([this, idx_copy, ver_copy, key_copy, bmp_copy,
                                 ch_copy]() {
              if (m_channelsVersion.load(std::memory_order_relaxed) != ver_copy)
                return;
              if (idx_copy >= m_channels.size())
                return;
              const Channel &cur = m_channels[idx_copy];
              if (cur.getName() != ch_copy.getName() ||
                  cur.getPlaylistName() != ch_copy.getPlaylistName())
                return;
              if (!bmp_copy || !bmp_copy->IsOk() || m_closing)
                return;

              // tile‑only
              RenderTile(idx_copy);
              MarkCardDirty((int)idx_copy);
            });
          },
          cs);
    }
  }
}

void CardsBase::WarmUpTiles() {
  PROFILE_SCOPE("CardsBase::WarmUpTiles");
  LOG_DEBUG("[DIAG] CB::WarmUpTiles start channels=%zu", m_channels.size());

  wxLongLong now = wxGetUTCTimeMillis();
  if (now < m_skipWarmupUntil)
    return;

  auto *mf = GetMainFrame();
  if (!mf || !mf->AreLogosEnabled())
    return;

  if (mf->m_gridState != ChannelsViewState::Ready)
    return;

  if (m_channels.empty() || m_cols <= 0 || m_rowH <= 0)
    return;

  int sx = 0, sy = 0;
  GetViewStart(&sx, &sy);
  int px = 1, py = 1;
  GetScrollPixelsPerUnit(&px, &py);
  if (py <= 0)
    py = 1;

  int scrollY = sy * py;
  int clientH = GetClientSize().GetHeight();

  int rowsPerScreen = std::max(1, clientH / m_rowH);

  int firstRow = scrollY / m_rowH - rowsPerScreen;
  int lastRow = (scrollY + clientH) / m_rowH + rowsPerScreen;

  if (firstRow < 0)
    firstRow = 0;

  int totalRows = (int)((m_channels.size() + m_cols - 1) / m_cols);
  if (lastRow >= totalRows)
    lastRow = totalRows - 1;

  double cs = GetContentScale(this);
  int physW = std::max(1, (int)std::round(m_logoW * cs));
  int physH = std::max(1, (int)std::round(m_logoH * cs));
  int scale100 = std::max(100, (int)std::round(cs * 100.0));
  m_scaledKeyToIndices.clear();

  for (int row = firstRow; row <= lastRow; ++row) {
    for (int col = 0; col < m_cols; ++col) {
      int index = row * m_cols + col;
      if (index >= (int)m_channels.size())
        break;

      const Channel &ch = m_channels[index];
      const std::string &url = ch.getLogo();
      if (url.empty())
        continue;

      const std::string key = LogoCache::MakeScaledKey(
          ch.getPlaylistName(), ch.getName(), physW, physH, scale100);

      m_scaledKeyToIndices[key].push_back(index);

      // логотип уже есть → убедиться, что тайл создан
      if (LogoCache::GetCachedBitmapPtr(key)) {
        const LogoCache::LogoBitmapPtr *existing =
            m_tileCache.Peek((size_t)index);
        if (!existing || !*existing || !(*existing)->IsOk()) {
          RenderTile((size_t)index);
          // Точечная инвалидация: без неё карточка не увидит построенный
          // тайл до следующего OnPaint (после удаления Refresh в A5-3
          // в простое его не будет).
          MarkCardDirty((int)index);
        }
        continue;
      }

      // логотипа нет → ставим в очередь
      EnqueueLogoPriority(index, 1);
    }
  }

  LOG_DEBUG("[DIAG] CB::WarmUpTiles done queue=%zu", m_logoQueuePQ.size());

  if (!m_logoTimer.IsRunning() && !m_logoQueuePQ.empty()) {
    m_logoTimer.StartOnce(1);
  }
}

void CardsBase::ClearAllCaches(bool clearLRU, bool clearTextLayout) {
  IncrementCacheVersion();

  {
    std::lock_guard<std::mutex> lock(m_cacheMutex);

    if (clearTextLayout) {
      m_textCache.Clear();
    }

    // LruCache.Clear covers storage + LRU state; clearLRU is kept for API
    // compatibility but has no additional effect.
    (void)clearLRU;
    m_tileCache.Clear();

    m_scaledKeyToIndices.clear();
    m_dirtyCards.clear();
    m_pendingLogoKeys.clear();
  }

  if (m_logoTimer.IsRunning())
    m_logoTimer.Stop();
  m_logoQueuePQ.clear();

  int winId = this->GetId();
  CallAfterSafeById(winId, [](wxWindow *w) {
    auto *self = dynamic_cast<CardsBase *>(w);
    if (!self)
      return;
    if (self->m_closing)
      return;
    self->Refresh();
  });
}

void CardsBase::StopWarmUp() {
  PROFILE_SCOPE("CardsBase::StopWarmUp");

  if (m_logoTimer.IsRunning())
    m_logoTimer.Stop();

  m_logoQueuePQ.clear();
  m_scaledKeyToIndices.clear();

  LOG_DEBUG("CardsBase::StopWarmUp - warm-up stopped");
}
