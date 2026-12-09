// LogoCache_Rescale.cpp
// Рескейлинг изображений, пул потоков, GetLogoAsync
#define __LOGOCACHE_CPP__
#include "LogoCache.h"
#include "Profiler.h"
#include "Utils.h"
#include <algorithm>
#include <condition_variable>
#include <queue>
#include <thread>
#include <wx/dcmemory.h>
#include <wx/log.h>
#include "LogControl.h"

// --- Пул потоков для рескейлов ---
class RescaleThreadPool {
public:
  explicit RescaleThreadPool(size_t threads) : m_stop(false) {
    for (size_t i = 0; i < threads; ++i) {
      m_workers.emplace_back([this]() { this->WorkerLoop(); });
    }
  }

  ~RescaleThreadPool() {
    {
      std::lock_guard<std::mutex> lk(m_queueMutex);
      m_stop = true;
    }
    m_cv.notify_all();
    for (auto &t : m_workers) {
      if (t.joinable())
        t.join();
    }
  }

  void Enqueue(std::function<void()> task) {
    {
      std::lock_guard<std::mutex> lk(m_queueMutex);
      m_tasks.push(std::move(task));
    }
    m_cv.notify_one();
  }

private:
  void WorkerLoop() {
    while (true) {
      std::function<void()> task;
      {
        std::unique_lock<std::mutex> lk(m_queueMutex);
        m_cv.wait(lk, [this]() { return m_stop || !m_tasks.empty(); });
        if (m_stop && m_tasks.empty())
          return;
        task = std::move(m_tasks.front());
        m_tasks.pop();
      }
      try {
        task();
      } catch (...) { /* swallow */
      }
    }
  }

  std::vector<std::thread> m_workers;
  std::queue<std::function<void()>> m_tasks;
  std::mutex m_queueMutex;
  std::condition_variable m_cv;
  bool m_stop;
};

// --- Глобальные переменные ---
static std::unique_ptr<RescaleThreadPool> s_rescalePool;
static std::once_flag s_rescalePoolInitFlag;
static std::atomic<size_t> s_maxConcurrentRescales(8);

static void EnsureRescalePoolInitialized() {
  std::call_once(s_rescalePoolInitFlag, []() {
    size_t n = s_maxConcurrentRescales.load(std::memory_order_relaxed);
    if (n == 0)
      n = 1;
    s_rescalePool.reset(new RescaleThreadPool(n));
  });
}

// Разобрать pending по ключу: разослать всем колбэкам nullptr, стереть запись.
// Безопасно звать из worker-потоков: CallAfter потокобезопасен.
// При отсутствии wxTheApp (тесты / ранний старт) колбэки вызываются
// синхронно — консистентно с ClearScaled/ClearAll, никто не теряется.
void LogoCache::FailScaledPending(const std::string &sk) {
  std::vector<LogoCallback> cbs;
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    auto it = s_scaledPending.find(sk);
    if (it == s_scaledPending.end())
      return;
    cbs = std::move(it->second.callbacks);
    s_scaledPending.erase(it);
  }
  if (!wxTheApp) {
    for (auto &cb : cbs)
      if (cb)
        cb(nullptr);
    return;
  }
  for (auto &cb : cbs) {
    if (!cb)
      continue;
    auto cb_copy = cb;
    wxTheApp->CallAfter([cb_copy]() { cb_copy(nullptr); });
  }
}

void LogoCache::RescaleAsync(const LogoBitmapPtr &master, const std::string &p,
                             const std::string &c, int w, int h, int scale100,
                             double scaleFactor, LogoCallback cb) {
  PROFILE_SCOPE("LogoCache::RescaleAsync");
  // Ранний выход: cb ЕЩЁ НЕ в pending — прямой вызов корректен.
  if (w <= 0 || h <= 0 || !master || !master->IsOk() ||
      s_paused.load(std::memory_order_relaxed)) {
    if (cb) {
      if (wxTheApp) {
        auto cb_copy = cb;
        wxTheApp->CallAfter([cb_copy]() { cb_copy(nullptr); });
      } else {
        cb(nullptr);
      }
    }
    return;
  }
  if (scaleFactor < 1.0)
    scaleFactor = 1.0;

  auto sk = MakeScaledKey(p, c, w, h, scale100);
  auto mk = MakeMasterKey(p, c);
  bool needRescale = false;

  {
    std::lock_guard<std::mutex> lock(s_mutex);
    auto itCache = s_scaledIndex.find(sk);
    if (itCache != s_scaledIndex.end()) {
      auto sp = itCache->second.lock();
      if (sp && sp->IsOk()) {
        // Cache hit: cb ещё не в pending — прямой вызов корректен.
        if (cb) {
          if (wxTheApp) {
            auto cb_copy = cb;
            auto bmp_copy = sp;
            wxTheApp->CallAfter([cb_copy, bmp_copy]() { cb_copy(bmp_copy); });
          } else {
            cb(sp);
          }
        }
        return;
      } else {
        s_scaledIndex.erase(itCache);
        s_scaledToMaster.erase(sk);
      }
    }

    auto it = s_scaledPending.find(sk);
    if (it == s_scaledPending.end() || !it->second.isLoading) {
      s_scaledPending[sk].isLoading = true;
      needRescale = true;
    }
    // ВАЖНО: cb попадает в pending ЗДЕСЬ. С этого момента все ошибочные
    // ветки должны звать ТОЛЬКО FailScaledPending(sk) — он покроет и cb.
    if (cb) {
      auto &ops = s_scaledPending[sk];
      if (ops.callbacks.size() >= MAX_PENDING_PER_KEY) {
        auto oldCb = ops.callbacks.front();
        ops.callbacks.erase(ops.callbacks.begin());
        if (oldCb && wxTheApp) {
          auto cb_copy = oldCb;
          wxTheApp->CallAfter([cb_copy]() { cb_copy(nullptr); });
        }
      }
      ops.callbacks.push_back(cb);
    }
  }

  if (!needRescale) {
    return;
  }

  // ConvertToImage() только на UI-потоке: wxBitmap не потокобезопасен
  // (wxThread docs: "wxBitmap ... explicitly not safe at all in secondary
  // threads"). В пул уходит готовый wxImage — там только пиксельная математика.
  LOG_DEBUG("[DIAG] LC::Rescale ConvertToImage start p=%s c=%s w=%d h=%d",
            p.c_str(), c.c_str(), w, h);
  wxImage img = master->ConvertToImage();
  if (!img.IsOk() || img.GetWidth() <= 1 || img.GetHeight() <= 1) {
    // Невалидный мастер (в т.ч. логотипы-заглушки 1x1): разбираем pending.
    // Прямой cb(nullptr) ЗАПРЕЩЁН — cb уже в pending, FailScaledPending
    // вызовет его тоже. Двойной вызов ломал бы m_activeLoads в CardsBase
    // и вызывал бы бессмысленные ретраи в BaseChannelList.
    FailScaledPending(sk);
    return;
  }

  EnsureRescalePoolInitialized();

  // Захват: p, c, cb не нужны (ключи mk/sk посчитаны, ошибки — через
  // FailScaledPending, успех — через pending). img — move, без копии.
  LOG_DEBUG("[DIAG] LC::Rescale enqueue pool sk=%s", sk.c_str());
  s_rescalePool->Enqueue([img = std::move(img), w, h, sk, mk,
                          scaleFactor]() mutable {
    // Exception-safety: bad_alloc из Rescale/GetSubImage не должен
    // оставить s_scaledPending[sk].isLoading = true навсегда.
    try {
      if (img.HasAlpha()) {
        int iw = img.GetWidth(), ih = img.GetHeight();
        int minX = iw, minY = ih, maxX = -1, maxY = -1;
        const unsigned char *alpha = img.GetAlpha();
        for (int y = 0; y < ih; y++) {
          for (int x = 0; x < iw; x++) {
            if (alpha[y * iw + x] > 0) {
              minX = std::min(minX, x);
              minY = std::min(minY, y);
              maxX = std::max(maxX, x);
              maxY = std::max(maxY, y);
            }
          }
        }
        if (maxX < minX || maxY < minY) {
          // Полностью прозрачное изображение — свойство файла, ретрай
          // бессмысленен. FailScaledPending покрывает cb.
          FailScaledPending(sk);
          return;
        }
        img = img.GetSubImage(
            wxRect(minX, minY, maxX - minX + 1, maxY - minY + 1));
      }

      int origW = img.GetWidth(), origH = img.GetHeight();
      double scale = std::min((double)w / origW, (double)h / origH);
      int newW = std::max(1, (int)(origW * scale));
      int newH = std::max(1, (int)(origH * scale));
      img.Rescale(newW, newH, wxIMAGE_QUALITY_HIGH);

      if (!wxTheApp) {
        // FailScaledPending синхронно вызовет все колбэки.
        FailScaledPending(sk);
        return;
      }
      wxTheApp->CallAfter([img = std::move(img), newW, newH, w, h, mk, sk,
                           scaleFactor]() {
        if (w <= 0 || h <= 0) {
          FailScaledPending(sk);
          return;
        }

        wxBitmap finalBmp(w, h);
        {
          wxMemoryDC dc(finalBmp);
          dc.SetBackground(wxBrush(GetDefaultCardBgColor()));
          dc.Clear();

          int x = (w - newW) / 2, y = (h - newH) / 2;

          bool dim = false;
          {
            long sum = 0;
            int cnt = newW * newH;
            const unsigned char *rgb = img.GetData();
            for (int i = 0; i < cnt; i++) {
              int r = rgb[i * 3], g = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
              sum += (r * 299 + g * 587 + b * 114) / 1000;
            }
            dim = (sum / cnt < 80);
          }

          if (dim) {
            wxImage outline(newW, newH);
            outline.SetRGB(wxRect(0, 0, newW, newH), 255, 255, 255);
            outline.InitAlpha();
            const unsigned char *alpha =
                img.HasAlpha() ? img.GetAlpha() : nullptr;
            unsigned char *oa = outline.GetAlpha();
            for (int i = 0; i < newW * newH; i++) {
              oa[i] = alpha ? (unsigned char)(alpha[i] * 0.35) : 90;
            }
            dc.DrawBitmap(wxBitmap(outline), x + 1, y + 1, true);
          }

          dc.DrawBitmap(wxBitmap(img), x, y, true);
          dc.SelectObject(wxNullBitmap);
        }

        // Помечаем битмап как физический с данным scale factor:
        // DrawBitmap отрисует его как (w/scaleFactor) × (h/scaleFactor) DIP.
        finalBmp.SetScaleFactor(scaleFactor);

        if (!finalBmp.IsOk()) {
          FailScaledPending(sk);
          return;
        }

        LogoBitmapPtr bmpPtr = std::make_shared<wxBitmap>(std::move(finalBmp));

        {
          std::lock_guard<std::mutex> lock(s_mutex);
          LogoEntry *entry = Cache().Get(mk); // touch (MRU)
          if (!entry) {
            // Мастер уже вытеснен — фейлим pending.
            // FailScaledPending здесь НЕЛЬЗЯ: он берёт s_mutex,
            // а мы уже под ним. Инлайним разбор под локом.
            auto pendingIt = s_scaledPending.find(sk);
            if (pendingIt != s_scaledPending.end()) {
              for (auto &pcb : pendingIt->second.callbacks) {
                if (pcb) {
                  auto cb_copy2 = pcb;
                  wxTheApp->CallAfter([cb_copy2]() { cb_copy2(nullptr); });
                }
              }
              s_scaledPending.erase(pendingIt);
            }
            return;
          }

          entry->scaled[sk] = bmpPtr;
          auto now = std::chrono::steady_clock::now();
          entry->scaledLastAccess[sk] = now;
          entry->lastAccess = now;
          s_scaledIndex[sk] = bmpPtr;
          s_scaledToMaster[sk] = mk;

          auto pendingIt = s_scaledPending.find(sk);
          if (pendingIt != s_scaledPending.end()) {
            for (auto &pcb : pendingIt->second.callbacks) {
              if (pcb) {
                auto cb_copy2 = pcb;
                auto bmp_copy = bmpPtr;
                wxTheApp->CallAfter(
                    [cb_copy2, bmp_copy]() { cb_copy2(bmp_copy); });
              }
            }
            s_scaledPending.erase(pendingIt);
          }
        }

        MaybeAdjustLimits();
        EnforceLimits();

        // s_onScaledReady: без внешней проверки без лока (UB).
        // Внутренняя проверка под s_mutex корректна — если колбэк
        // сброшен, ничего не делаем.
        {
          std::string sk_copy = sk;
          wxTheApp->CallAfter([sk_copy]() {
            std::lock_guard<std::mutex> lk(s_mutex);
            if (LogoCache::s_onScaledReady)
              LogoCache::s_onScaledReady(sk_copy);
          });
        }
      });
    } catch (...) {
      // Любое исключение (bad_alloc из Rescale/GetSubImage, сбой
      // CallAfter-очереди) — pending должен быть разобран, иначе
      // isLoading=true навсегда.
      FailScaledPending(sk);
    }
  });
}

// --- Main async API ---
void LogoCache::GetLogoAsync(const std::string &p, const std::string &c,
                             const std::string &url, int w, int h, int /*dpiY*/,
                             LogoCallback cb, double scaleFactor) {
  PROFILE_SCOPE("LogoCache::GetLogoAsync");
  if (w <= 0 || h <= 0) {
    if (cb) {
      if (wxTheApp)
        wxTheApp->CallAfter([cb]() { cb(nullptr); });
      else
        cb(nullptr);
    }
    return;
  }
  if (scaleFactor < 1.0)
    scaleFactor = 1.0;
  int scale100 = std::max(100, (int)std::round(scaleFactor * 100.0));

  auto mk = MakeMasterKey(p, c);
  auto sk = MakeScaledKey(p, c, w, h, scale100);

  LogoBitmapPtr masterCopy = nullptr;
  {
    std::lock_guard<std::mutex> lock(s_mutex);
    LogoEntry *e = Cache().Get(mk); // touch (MRU)
    if (e) {
      auto it2 = e->scaled.find(sk);
      if (it2 != e->scaled.end() && it2->second && it2->second->IsOk()) {
        auto now = std::chrono::steady_clock::now();
        e->scaledLastAccess[sk] = now;
        e->lastAccess = now;
        if (cb) {
          if (wxTheApp) {
            auto cb_copy = cb;
            auto bmp_copy = it2->second;
            wxTheApp->CallAfter([cb_copy, bmp_copy]() { cb_copy(bmp_copy); });
          } else {
            cb(it2->second);
          }
        }
        return;
      }
      if (e->master && e->master->IsOk()) {
        masterCopy = e->master;
        e->lastAccess = std::chrono::steady_clock::now();
      }
    }
  }

  if (s_paused.load(std::memory_order_relaxed)) {
    if (cb) {
      if (wxTheApp)
        wxTheApp->CallAfter([cb]() { cb(nullptr); });
      else
        cb(nullptr);
    }
    return;
  }

  if (masterCopy) {
    RescaleAsync(masterCopy, p, c, w, h, scale100, scaleFactor, cb);
    return;
  }

  EnsureMaster(p, c, url, [=](LogoBitmapPtr masterPtr) {
    if (!masterPtr || !masterPtr->IsOk()) {
      if (cb)
        cb(nullptr);
      return;
    }
    RescaleAsync(masterPtr, p, c, w, h, scale100, scaleFactor, cb);
  });
}