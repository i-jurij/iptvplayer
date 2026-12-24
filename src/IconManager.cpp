#include "IconManager.h"
#include "LogControl.h"
#include "Profiler.h"
#include "Utils.h"

#include <curl/curl.h>
#include <webp/decode.h> // WebPGetInfo, WebPDecodeRGBA, WebPFree

#include <wx/app.h>
#include <wx/bmpbndl.h> // wxBitmapBundle::FromSVG
#include <wx/dir.h>     // wxDir, wxDIR_FILES
#include <wx/ffile.h>   // wxFFile
#include <wx/filename.h>
#include <wx/filefn.h> // wxRemoveFile
#include <wx/image.h> // wxImage
#include <wx/log.h>
#include <wx/mstream.h> // wxMemoryInputStream, wxMemoryOutputStream
#include <wx/stdpaths.h>

#include <algorithm> // std::max, std::min
#include <atomic>
#include <condition_variable>
#include <ctime>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

static constexpr size_t SOFT_LIMIT_BYTES = 1 * 1024 * 1024; // 1 MB
static constexpr size_t HARD_LIMIT_BYTES = 2 * 1024 * 1024; // 2 MB

// ============================================================================
//  STATIC FIELDS
// ============================================================================
std::atomic<bool> IconManager::shuttingDown = false;
// New: paused flag for IconManager (controls whether workers should process)
std::atomic<bool> IconManager::paused{false};
// Cooperative-cancel flag for in-flight curl transfers. Set by Shutdown();
// checked by CURLOPT_XFERINFOFUNCTION so long downloads abort fast instead
// of waiting for CURLOPT_TIMEOUT.
std::atomic<bool> IconManager::cancelDownloads{false};

// Очередь задач (FIFO, приоритеты будут добавлены позже)
namespace {
std::mutex qMutex;
std::condition_variable qCV;

struct Task {
  int priority;   // 0 = highest
  uint64_t seq;   // FIFO-порядок внутри одного приоритета
  bool isNetwork; // задача выполняет сетевой запрос (curl)
  std::function<void()> fn;
};

// Куча на векторе через push_heap/pop_heap: front() — «наибольший» по
// компаратору. «Наибольшим» объявляем меньший приоритет и меньший seq:
// первым выполняется high-priority, внутри приоритета — FIFO.
// Извлечение через std::move(back()) — без копирования буферов до 2 МБ.
struct TaskCmp {
  bool operator()(const Task &a, const Task &b) const {
    if (a.priority != b.priority)
      return a.priority > b.priority;
    return a.seq > b.seq;
  }
};

std::vector<Task> taskQueue;
std::atomic<uint64_t> s_taskSeq{0};
std::atomic<int> s_activeCurl{0};
size_t s_maxCurl = 1;
std::vector<std::thread> s_workers;
std::atomic<bool> s_stopWorkers{false};
std::once_flag s_initFlag;

//  Утилиты для retry-маркеров
constexpr int RETRY_COOLDOWN_RETRYABLE = 30; // секунды (фиксированный)
constexpr int RETRY_COOLDOWN_SERVER = 120;   // секунды (фиксированный)
constexpr int RETRY_MAX_COUNT = 3;           // после 3 retry → permanent

// Удаляет файл только если он существует. wxRemoveFile на несуществующем
// файле даёт ENOENT и захламляет лог при каждой ошибке/успехе.
void RemoveFileIfExists(const wxString &path) {
  if (wxFileName::FileExists(path))
    wxRemoveFile(path);
}

// Negative cache: RAM-карта активных маркеров. Диск — источник истины,
// карта заполняется лениво, снимается всеми путями удаления маркеров.
struct MarkerInfo {
  IconErrorType type;
  uint64_t createdAtMs;
};
std::mutex g_markerIdxMutex;
std::unordered_map<std::string, MarkerInfo> g_markerIndex;
std::atomic<uint64_t> g_markerEpoch{0}; // растёт при purge/clearAll

uint64_t MarkerNowMs() {
  return static_cast<uint64_t>(time(nullptr)) * 1000ull;
}

uint64_t MarkerIndexGetEpoch() {
  return g_markerEpoch.load(std::memory_order_relaxed);
}

std::string MakeMarkerIdxKey(const std::string &playlist,
                             const std::string &channel) {
  return NormalizeFileNameForDisk(playlist.empty() ? "default" : playlist) +
         "/" + NormalizeFileNameForDisk(channel.empty() ? "channel" : channel);
}

// Ключ карты из пути
// "<cache>/icons/<playlist>/{original|posters}/<channel><suffix>".
bool MarkerKeyFromPath(const std::string &path, std::string &keyOut) {
  std::string p = path;
  std::replace(p.begin(), p.end(), '\\', '/');
  static const char *kSuffixes[] = {".marker.retry", ".marker.5xx", ".marker",
                                    ".webp",         ".png",        ".svg"};
  const std::string kIcons = "/icons/";
  const std::string kOrig = "/original/";
  const std::string kPosters = "/posters/";
  const size_t a = p.find(kIcons);
  if (a == std::string::npos)
    return false;
  const size_t plStart = a + kIcons.size();
  size_t b = p.find(kOrig, plStart);
  size_t segLen = kOrig.size();
  if (b == std::string::npos) {
    b = p.find(kPosters, plStart);
    segLen = kPosters.size();
  }
  if (b == std::string::npos)
    return false;
  if (p.find('/', b + segLen) != std::string::npos)
    return false;
  std::string channel = p.substr(b + segLen);
  for (const char *sfx : kSuffixes) {
    const std::string s(sfx);
    if (channel.size() > s.size() &&
        channel.compare(channel.size() - s.size(), s.size(), s) == 0) {
      channel.resize(channel.size() - s.size());
      keyOut = p.substr(plStart, b - plStart) + "/" + channel;
      return true;
    }
  }
  return false;
}

// epoch фиксируется ДО дисковой операции; если purge/clearAll случился
// между проверкой и вставкой — запись отбрасывается (иначе stale permanent).
void MarkerIndexUpsertIfEpoch(uint64_t epoch, const std::string &markerPath,
                              IconErrorType type, uint64_t createdAtMs) {
  if (epoch != MarkerIndexGetEpoch())
    return;
  std::string key;
  if (!MarkerKeyFromPath(markerPath, key))
    return;
  std::lock_guard<std::mutex> lk(g_markerIdxMutex);
  g_markerIndex[key] = MarkerInfo{type, createdAtMs};
}

void MarkerIndexEraseByPath(const std::string &markerPath) {
  std::string key;
  if (!MarkerKeyFromPath(markerPath, key))
    return;
  std::lock_guard<std::mutex> lk(g_markerIdxMutex);
  g_markerIndex.erase(key);
}

// Записать permanent-маркер на диск и в карту (в редких ветках, где
// маркер пишется напрямую, минуя SaveErrorMarkerAsync).
void WritePermanentMarkerNow(const std::string &markerPath) {
  const uint64_t epoch = MarkerIndexGetEpoch();
  wxFFile f(wxString::FromUTF8(markerPath), "wb");
  MarkerIndexUpsertIfEpoch(epoch, markerPath, IconErrorType::Permanent,
                           MarkerNowMs());
}

// Снять все маркеры канала. markerPath всегда заканчивается на ".marker"
// (7 символов); base — база канала без расширения.
// Вызывается при успешном декоде: маркеры перестают быть актуальны.
void ClearChannelMarkers(const std::string &markerPath) {
  const std::string base = markerPath.substr(0, markerPath.size() - 7);
  RemoveFileIfExists(wxString::FromUTF8(base + ".marker"));
  RemoveFileIfExists(wxString::FromUTF8(base + ".marker.retry"));
  RemoveFileIfExists(wxString::FromUTF8(base + ".marker.5xx"));
  MarkerIndexEraseByPath(markerPath);
}
} // namespace

void IconManager::EnqueueTask(std::function<void()> fn, int priority,
                              bool isNetwork) {
  if (shuttingDown.load())
    return;

  std::call_once(s_initFlag, []() {
    // Воркеры I/O-bound: curl ждёт сеть, fread ждёт диск, decode — короткий
    // CPU-burst (5-20 мс на картинку). 16 потоков на I/O — почти 0% CPU;
    // decode burst ограничен s_maxCurl и размером пула.
    // Формула: max(8, min(hc * 2, 16)). 1-4 ядра → 8, 8+ → 16.
    unsigned hc = std::thread::hardware_concurrency();
    size_t numThreads =
        (hc == 0 ? 8u
                 : static_cast<size_t>(
                       std::max(8u, std::min(hc * 2, 16u))));
    // s_maxCurl ограничивает параллельные curl отдельно от пула:
    // 8 воркеров → 4 curl, 16 воркеров → 8 curl. Остальные воркеры —
    // диск/декод/SVG. Сеть не страдает от увеличения пула.
    s_maxCurl = std::max<size_t>(4, numThreads / 2);
    s_workers.reserve(numThreads);
    LOG_DEBUG("IconManager: starting thread pool with %zu workers", numThreads);
    for (size_t i = 0; i < numThreads; ++i) {
      try {
        s_workers.emplace_back(IconManager::WorkerLoop);
      } catch (const std::exception &e) {
        LOG_ERROR("IconManager: failed to create worker thread %zu: %s", i,
                  e.what());
      } catch (...) {
        LOG_ERROR("IconManager: unknown error creating worker thread %zu", i);
      }
    }
  });

  {
    std::lock_guard<std::mutex> lock(qMutex);
    taskQueue.push_back(Task{priority,
                             s_taskSeq.fetch_add(1, std::memory_order_relaxed),
                             isNetwork, std::move(fn)});
    std::push_heap(taskQueue.begin(), taskQueue.end(), TaskCmp{});
  }
  qCV.notify_one();
}

// ============================================================================
//  Shutdown — останавливает очередь и worker-потоки
// ============================================================================
void IconManager::Shutdown() {
  LOG_DEBUG("IconManager::Shutdown: stopping thread pool");
  shuttingDown.store(true);
  cancelDownloads.store(true);   // ← сигнал для curl progress callback
  s_stopWorkers.store(true);
  qCV.notify_all();
  for (auto &t : s_workers) {
    if (t.joinable())
      t.join();
  }
  s_workers.clear();
  LOG_DEBUG("IconManager::Shutdown: thread pool stopped");
}

// ============================================================================
//  Постеры VOD/Series/сезонов/эпизодов: имя файла = normalized(mediaKey)_hash16(url)
// ============================================================================

static uint64_t Fnva1a64(const std::string &s) {
  uint64_t h = 1469598103934665603ull;
  for (unsigned char c : s) {
    h ^= c;
    h *= 1099511628211ull;
  }
  return h;
}

std::string IconManager::PosterNameFor(const std::string &mediaKey,
                                       const std::string &url) {
  static const char *hex = "0123456789abcdef";
  const uint64_t h = Fnva1a64(url);
  std::string hs(16, '0');
  for (int i = 0; i < 16; ++i)
    hs[15 - i] = hex[(h >> (i * 4)) & 0xF];
  const std::string safeKey =
      NormalizeFileNameForDisk(mediaKey.empty() ? "poster" : mediaKey);
  return safeKey + "_" + hs;
}

std::string IconManager::GetPosterPath(const std::string &playlist,
                                       const std::string &mediaKey,
                                       const std::string &url) {
  const std::string safePlaylist =
      NormalizeFileNameForDisk(playlist.empty() ? "default" : playlist);
  return GetCacheDir() + "/icons/" + safePlaylist + "/posters/" +
         PosterNameFor(mediaKey, url) + ".webp";
}

bool IconManager::IsPosterChannel(const std::string &mediaKey) {
  return mediaKey.rfind("vod:", 0) == 0 || mediaKey.rfind("series:", 0) == 0 ||
         mediaKey.rfind("season:", 0) == 0 ||
         mediaKey.rfind("episode:", 0) == 0;
}

// ============================================================================
//  EnsureIconAsync — главный API IconManager
//  Загружает master-логотип (оригинальный размер), без рескейла.
//  Работает строго асинхронно, callback вызывается в UI-потоке.
// ============================================================================

void IconManager::EnsureIconAsync(const std::string &playlist,
                                  const std::string &channel,
                                  const std::string &url, IconCallback cb,
                                  int priority) {
  PROFILE_SCOPE("IconManager::EnsureIconAsync");

  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  // Defense: empty playlist/channel would land in icons/default/original/
  // via GetIconPath's NormalizeFileNameForDisk("") → "default". If this
  // fires — a caller is buggy (e.g. PosterCards::WarmUpTiles passed an
  // empty playlistName). Skip with a warning — no disk write.
  if (playlist.empty() || channel.empty()) {
    LOG_WARN("IconManager::EnsureIconAsync: empty playlist/channel "
             "(playlist='%s' channel='%s') — skipped",
             playlist.c_str(), SanitizeUrlForLog(channel).c_str());
    SafeCallReady(cb, wxImage());
    return;
  }

  // Постеры: ключ negative-cache = имя файла на диске (mediaKey + хэш
  // URL) — совпадает с ключом, который MarkerIndexUpsertIfEpoch пишет
  // из пути маркера в posters/.
  if (IsNegativeCached(playlist, IsPosterChannel(channel)
                                        ? PosterNameFor(channel, url)
                                        : channel)) {
    SafeCallReady(cb, wxImage());
    return;
  }

  // Единая задача на логотип: stat + чтение + декод в одном хопе очереди.
  // Раньше цепочка EnsureIconAsync → LoadMasterFromDiskAsync → Decode*
  // ставила 3 задачи, и hop2/hop3 вставали в кучу с НОВЫМ seq и дефолтным
  // приоритетом 0 — видимый логотип мог декодироваться после чужого hop1,
  // вставшего в очередь позже. Теперь приоритет звонящего живёт на всей
  // дисковой стадии.
  EnqueueTask(
      [playlist, channel, url, cb, priority]() {
        // Декларативное создание структуры: icons/<PL>/{original,posters}.
        // Любой первый запрос — канал или постер — делает её полной.
        EnsurePlaylistDirs(playlist);
        bool asyncStarted = false;
        const wxImage bmp =
            LoadMasterFromDisk(playlist, channel, url, cb, asyncStarted);

        // SVG: результат доставляется из RenderSvgOnUiThread — сюда
        // попадаем только когда svg-файл был на диске и рендер запущен.
        if (asyncStarted)
          return;

        // --- CASE A: нашли нормальный master ---
        if (bmp.IsOk() && bmp.GetWidth() > 1 && bmp.GetHeight() > 1) {
          SafeCallReady(cb, bmp);
          return;
        }

        // --- CASE C: файла нет / нечитаем → скачиваем ---
        // Маркеры (permanent/retry/5xx) проверит DownloadAndProcessAsync
        // в своей задаче.
        DownloadAndProcessAsync(
            playlist, channel, url,
            [cb](const wxImage &dlBmp) {
              if (!dlBmp.IsOk() || dlBmp.GetWidth() <= 1 ||
                  dlBmp.GetHeight() <= 1) {
                SafeCallReady(cb, wxImage());
                return;
              }
              SafeCallReady(cb, dlBmp);
            },
            priority + 1);
      },
      priority);
}

// ============================================================================
//  LoadMasterFromDisk — синхронное чтение master-файла (SVG/PNG/WebP).
//  Выполняется внутри worker-задачи EnsureIconAsync; своих задач не ставит.
//  Пустой wxImage = «декодировать не удалось».
//  SVG-рендер асинхронен: cb вызывается из RenderSvgOnUiThread, а
//  asyncStarted=true говорит вызывающему не делать CASE A/B/C.
// ============================================================================

wxImage IconManager::LoadMasterFromDisk(const std::string &playlist,
                                        const std::string &channel,
                                        const std::string &url, IconCallback cb,
                                        bool &asyncStarted) {
  asyncStarted = false;

  if (shuttingDown.load())
    return wxImage();

  // Постеры VOD/Series/сезонов/эпизодов идут в posters/ с хэшем URL
  // в имени; каналы — как раньше, в original/.
  const bool isPoster = IsPosterChannel(channel);
  std::string svgPath, webpPath;
  if (isPoster) {
    webpPath = GetPosterPath(playlist, channel, url);
    svgPath = webpPath.substr(0, webpPath.size() - 5) + ".svg";
  } else {
    svgPath = GetSvgPath(playlist, channel);
    webpPath = GetIconPath(playlist, channel);
  }
  const std::string pngPath = webpPath.substr(0, webpPath.size() - 5) + ".png";
  const std::string markerPath =
      webpPath.substr(0, webpPath.size() - 5) + ".marker";

  // Файлы на диске — первичный факт; один stat на файл, результат
  // переиспользуется в секциях 1/2/3.
  const bool hasSvg = wxFileName(wxString::FromUTF8(svgPath)).FileExists();
  const bool hasPng = wxFileName(wxString::FromUTF8(pngPath)).FileExists();
  const bool hasWebp = wxFileName(wxString::FromUTF8(webpPath)).FileExists();

  // Маркеры срабатывают только когда файла нет: файл на диске —
  // источник истины, его надо декодировать (при успехе снять маркеры,
  // при неудаче — удалить файл и записать permanent).
  if (!hasSvg && !hasPng && !hasWebp) {
    if (IsErrorMarkerActive(webpPath, IconErrorType::Retryable) ||
        IsErrorMarkerActive(webpPath, IconErrorType::ServerError))
      return wxImage();

    // 0b) Permanent маркер
    const uint64_t epoch = MarkerIndexGetEpoch();
    wxFileName marker(wxString::FromUTF8(markerPath));
    if (marker.FileExists()) {
      MarkerIndexUpsertIfEpoch(epoch, markerPath, IconErrorType::Permanent,
                               MarkerNowMs());
      return wxImage();
    }
  }

  // 1) SVG — асинхронный рендер (в UI через CallAfter).
  if (hasSvg) {
    wxFFile f(wxString::FromUTF8(svgPath), "rb");
    if (f.IsOpened()) {
      wxString svgText;
      f.ReadAll(&svgText);

      if (!svgText.empty() && svgText.StartsWith("<svg")) {
        RenderSvgOnUiThread(
            std::string(svgText.ToUTF8()),
            [cb, markerPath, svgPath](const wxImage &bmp) {
              if (!bmp.IsOk()) {
                // Битый SVG: удалить + permanent-маркер. cb отдаёт пустой
                // образ — скачивания не будет (asyncStarted=true):
                // маркер permanent уже закрыл путь.
                RemoveFileIfExists(wxString::FromUTF8(svgPath));
                WritePermanentMarkerNow(markerPath);
                SafeCallReady(cb, wxImage());
                return;
              }
              // Успех → маркеры канала больше не актуальны
              ClearChannelMarkers(markerPath);
              SafeCallReady(cb, bmp);
            });
        asyncStarted = true;
        return wxImage(); // значение игнорируется — результат идёт через cb
      }
    }
  }

  // 2) PNG — синхронный декод.
  if (hasPng) {
    std::vector<unsigned char> data;
    {
      wxFFile f(wxString::FromUTF8(pngPath), "rb");
      if (f.IsOpened()) {
        // Clamp: на диске файл может быть больше лимита скачивания (старая
        // версия, повреждение). Гигантский resize бросил бы bad_alloc, его
        // глотает catch(...) в WorkerLoop → cb не вызывается, слот залипает.
        // Обрезанный файл не декодируется → ветка ниже удалит его и поставит
        // permanent — та же политика, что и у download-лимитa.
        const size_t size = std::min<size_t>(f.Length(), HARD_LIMIT_BYTES);
        // Конструктор с размером вместо default+resize: одна ветка
        // аллокации, без in-place append (_M_default_append) — GCC не
        // выдаёт ложный -Wfree-nonheap-object на деструкторе.
        std::vector<unsigned char> buf(size);
        // Короткое чтение ≠ битый файл: не удаляем и не ставим permanent,
        // отдаём пустой образ — вызывающий перекачает. size==0 → Read не
        // зовём (nullptr в Read недопустим).
        if (size && f.Read(buf.data(), size) == size)
          data.swap(buf); // O(1), без копирования
      }
    } // файл закрыт ДО декода и возможного удаления: на Windows открытый
      // handle блокирует delete.

    if (!data.empty()) {
      wxImage img = DecodePngData(data);
      if (!img.IsOk()) {
        // Битый файл: удалить + permanent-маркер — следующий запрос
        // вернёт пустой образ без декода и без скачивания (маркер активен).
        RemoveFileIfExists(wxString::FromUTF8(pngPath));
        WritePermanentMarkerNow(markerPath);
        return wxImage();
      }
      ClearChannelMarkers(markerPath);
      return img;
    }
  }

  // 3) WebP — синхронный декод.
  if (hasWebp) {
    std::vector<unsigned char> data;
    {
      wxFFile f(wxString::FromUTF8(webpPath), "rb");
      if (f.IsOpened()) {
        // См. PNG-блок: clamp от bad_alloc + конструктор с размером.
        const size_t size = std::min<size_t>(f.Length(), HARD_LIMIT_BYTES);
        std::vector<unsigned char> buf(size);
        if (size && f.Read(buf.data(), size) == size)
          data.swap(buf);
      }
    } // файл закрыт ДО декода и возможного удаления (Windows).

    if (!data.empty()) {
      wxImage img = DecodeWebpData(data);
      if (!img.IsOk()) {
        RemoveFileIfExists(wxString::FromUTF8(webpPath));
        WritePermanentMarkerNow(markerPath);
        return wxImage();
      }
      ClearChannelMarkers(markerPath);
      return img;
    }
  }

  // 4) Ничего не найдено / нечитаемо → пустой образ.
  return wxImage();
}

// ============================================================================
//  ProcessDownloadedIconAsync
//  Обработка скачанного файла (SVG / PNG / WebP / raster)
//  - определяет формат
//  - сохраняет оригинал на диск
//  - декодирует в worker-потоке
//  - возвращает master-bitmap
// ============================================================================

void IconManager::ProcessDownloadedIconAsync(
    const std::vector<unsigned char> &data, const std::string &finalPathWebP,
    IconCallback cb, int priority) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  EnqueueTask(
      [data, finalPathWebP, cb]() {
        if (paused.load()) { // stale-задача после очистки очереди: каталог мог уехать
          SafeCallReady(cb, wxImage());
          return;
        }

        // -------------------------
        // 0) Проверка на HTML / битые данные
        // -------------------------
        auto isHtml = [&](const std::vector<unsigned char> &d) {
          if (d.empty())
            return true;

          size_t headLen = std::min<size_t>(d.size(), 512);
          std::string head((const char *)d.data(), headLen);
          std::string lower = head;
          std::transform(lower.begin(), lower.end(), lower.begin(),
                         [](unsigned char c) { return std::tolower(c); });

          return lower.find("<html") != std::string::npos ||
                 lower.find("<!doctype") != std::string::npos ||
                 lower.find("<script") != std::string::npos ||
                 lower.find("error") != std::string::npos ||
                 lower.find("not found") != std::string::npos ||
                 lower.find("404") != std::string::npos;
        };

        if (isHtml(data)) {
          SaveErrorMarkerAsync(finalPathWebP, IconErrorType::Permanent, cb);
          return;
        }

        // -------------------------
        // Пути
        // -------------------------
        wxString webpPath = wxString::FromUTF8(finalPathWebP);
        wxString basePath = webpPath.BeforeLast('.');
        wxString svgPath = basePath + ".svg";
        wxString pngPath = basePath + ".png";

        // Страховка записи: структура уже создана EnsurePlaylistDirs,
        // но пишем только после подтверждения каталога. Возврат не
        // проверяем: декодированный образ уже в памяти — важно отдать
        // его в UI, отказ записи даст retry на следующем показе.
        EnsureParentDir(webpPath);

        // -------------------------
        // 1) SVG
        // -------------------------
        {
          std::string head((const char *)data.data(),
                           std::min<size_t>(data.size(), 1024));
          std::string lower = head;
          std::transform(lower.begin(), lower.end(), lower.begin(),
                         [](unsigned char c) { return std::tolower(c); });

          if (lower.find("<svg") != std::string::npos) {

            // сохраняем SVG как есть
            {
              wxFFile f(svgPath, "wb");
              if (f.IsOpened())
                f.Write(data.data(), data.size());
            }

            // рендерим SVG → bitmap
            RenderSvgOnUiThread(
                std::string((const char *)data.data(), data.size()), cb);
            return;
          }
        }

        // -------------------------
        // 2) WebP
        // -------------------------
        if (data.size() >= 12 && data[0] == 'R' && data[1] == 'I' &&
            data[2] == 'F' && data[3] == 'F' && data[8] == 'W' &&
            data[9] == 'E' && data[10] == 'B' && data[11] == 'P') {
          // сохраняем WebP как есть
          {
            wxFFile f(webpPath, "wb");
            if (f.IsOpened())
              f.Write(data.data(), data.size());
          }

          // декодируем
          SafeCallReady(cb, DecodeWebpData(data));
          return;
        }

        // -------------------------
        // 3) PNG
        // -------------------------
        if (data.size() >= 8 && data[0] == 0x89 && data[1] == 'P' &&
            data[2] == 'N' && data[3] == 'G') {
          // сохраняем PNG как есть
          {
            wxFFile f(pngPath, "wb");
            if (f.IsOpened())
              f.Write(data.data(), data.size());
          }

          SafeCallReady(cb, DecodePngData(data));
          return;
        }

        // -------------------------
        // 4) Raster (JPEG, BMP, GIF, etc.)
        // -------------------------
        {
          wxMemoryInputStream stream(data.data(), data.size());
          wxImage img(stream);

          if (img.IsOk()) {
            // сохраняем как PNG (оригинал)
            wxMemoryOutputStream out;
            img.SaveFile(out, wxBITMAP_TYPE_PNG);

            size_t sz = out.GetSize();
            std::vector<unsigned char> pngBuf(sz);
            out.CopyTo(pngBuf.data(), sz);

            {
              wxFFile f(pngPath, "wb");
              if (f.IsOpened())
                f.Write(pngBuf.data(), pngBuf.size());
            }

            if (wxTheApp) {
              wxTheApp->CallAfter([cb, img = std::move(img)]() {
                SafeCallReady(cb,
                              img); // без wxBitmap bmp(img): конверсия не нужна
              });
            } else {
              SafeCallReady(cb, wxImage());
            }
            return;
          }
        }

        // -------------------------
        // 5) Unknown format → fallback
        // -------------------------
        SaveErrorMarkerAsync(finalPathWebP, IconErrorType::Permanent, cb);
      },
      priority);
}

// ============================================================================
//  Утилиты для retry-маркеров
// ============================================================================

int IconManager::ReadRetryCount(const std::string &pathMarker) {
  wxFileName fn(wxString::FromUTF8(pathMarker));
  if (!fn.FileExists())
    return 0;

  wxFFile f(fn.GetFullPath(), "r");
  if (!f.IsOpened())
    return 0;

  wxString line;
  f.ReadAll(&line);
  f.Close();

  // Формат: "timestamp:count"
  auto colon = line.find(':');
  if (colon == wxString::npos)
    return 0;

  long count = 0;
  line.Mid(colon + 1).ToLong(&count);
  return static_cast<int>(count);
}

void IconManager::WriteRetryCount(const std::string &pathMarker, int count) {
  wxFileName fn(wxString::FromUTF8(pathMarker));
  const wxString full = fn.GetFullPath();
  EnsureParentDir(full); // страховка; SaveErrorMarkerAsync уже проверил
  wxFFile f(full, "w");
  if (!f.IsOpened())
    return;

  // Записываем текущий timestamp и счётчик
  time_t now = time(nullptr);
  f.Write(wxString::Format("%ld:%d", static_cast<long>(now), count));
  f.Close();
}

bool IconManager::IsErrorMarkerActive(const std::string &pathWebP,
                                      IconErrorType expectedType) {
  std::string suffix;
  int cooldown = 0;

  switch (expectedType) {
    case IconErrorType::Retryable:
      suffix = ".marker.retry";
      cooldown = RETRY_COOLDOWN_RETRYABLE;
      break;
    case IconErrorType::ServerError:
      suffix = ".marker.5xx";
      cooldown = RETRY_COOLDOWN_SERVER;
      break;
    case IconErrorType::Permanent:
      // Permanent проверяется напрямую через wxFileName::FileExists
      // в вызывающем коде; эта функция — только для retry-маркеров
      // с cooldown. Возврат true здесь — ловушка для будущих вызовов.
      return false;
  }

  std::string markerPath =
      pathWebP.substr(0, pathWebP.size() - 5) + suffix; // убрать ".webp"

  const uint64_t epoch = MarkerIndexGetEpoch();

  wxFileName fn(wxString::FromUTF8(markerPath));
  if (!fn.FileExists())
    return false;

  // Одно чтение файла: парсим "timestamp:count" целиком.
  // ВАЖНО: файл НЕ удаляем при истечении cooldown. Файл — единственный
  // носитель счётчика; удаление привело бы к тому, что после истечения
  // cooldown SaveErrorMarkerAsync прочитал бы count=0, и retry стал бы
  // бесконечным. Чистит файл только успех или переход в permanent.
  wxString line;
  {
    wxFFile f(fn.GetFullPath(), "r");
    if (!f.IsOpened())
      return false;
    f.ReadAll(&line);
  }

  auto colon = line.find(':');
  if (colon == wxString::npos)
    return false; // битый файл → позволяем retry

  long ts = 0;
  if (!line.Mid(0, colon).ToLong(&ts))
    return false;

  time_t now = time(nullptr);
  const bool active = (now - static_cast<time_t>(ts)) < cooldown;
  if (active)
    MarkerIndexUpsertIfEpoch(epoch, markerPath, expectedType,
                             static_cast<uint64_t>(ts) * 1000ull);
  return active;
}

void IconManager::SaveErrorMarkerAsync(const std::string &pathWebP,
                                       IconErrorType errorType,
                                       IconCallback cb) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  EnqueueTask([pathWebP, errorType, cb]() {
    if (paused.load()) { // stale-задача после очистки очереди: каталог мог уехать
      SafeCallReady(cb, wxImage());
      return;
    }

    std::string basePath =
        pathWebP.substr(0, pathWebP.size() - 5); // remove ".webp"
    if (!EnsureParentDir(wxString::FromUTF8(basePath + ".marker"))) {
      SafeCallReady(cb, wxImage());
      return;
    }

    const uint64_t epoch = MarkerIndexGetEpoch();

    std::string writtenPath;
    IconErrorType writtenType = errorType;

    switch (errorType) {
    case IconErrorType::Permanent: {
      writtenPath = basePath + ".marker";
      {
        wxFFile f(wxString::FromUTF8(writtenPath), "wb");
      }
      RemoveFileIfExists(wxString::FromUTF8(basePath + ".marker.retry"));
      RemoveFileIfExists(wxString::FromUTF8(basePath + ".marker.5xx"));
      break;
    }

    case IconErrorType::Retryable: {
      std::string markerPath = basePath + ".marker.retry";
      int count = ReadRetryCount(markerPath);
      if (count >= RETRY_MAX_COUNT) {
        writtenPath = basePath + ".marker";
        writtenType = IconErrorType::Permanent;
        {
          wxFFile f(wxString::FromUTF8(writtenPath), "wb");
        }
        RemoveFileIfExists(wxString::FromUTF8(markerPath));
      } else {
        WriteRetryCount(markerPath, count + 1);
        writtenPath = markerPath;
      }
      break;
    }

    case IconErrorType::ServerError: {
      std::string markerPath = basePath + ".marker.5xx";
      int count = ReadRetryCount(markerPath);
      if (count >= RETRY_MAX_COUNT) {
        writtenPath = basePath + ".marker";
        writtenType = IconErrorType::Permanent;
        {
          wxFFile f(wxString::FromUTF8(writtenPath), "wb");
        }
        RemoveFileIfExists(wxString::FromUTF8(markerPath));
      } else {
        WriteRetryCount(markerPath, count + 1);
        writtenPath = markerPath;
      }
      break;
    }
    }

    MarkerIndexUpsertIfEpoch(epoch, writtenPath, writtenType, MarkerNowMs());

    LOG_DEBUG("IconManager::SaveErrorMarkerAsync: type=%d path=%s",
              static_cast<int>(errorType),
              SanitizeUrlForLog(pathWebP).c_str());

    SafeCallReady(cb, wxImage());
  });
}

// ============================================================================
//  SaveNoLogoMarkerAsync — создаёт 1×1 прозрачный PNG и возвращает bitmap
// ============================================================================
void IconManager::SaveNoLogoMarkerAsync(const std::string &pathWebP,
                                        IconCallback cb) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  EnqueueTask([pathWebP, cb]() {
    wxString webp = wxString::FromUTF8(pathWebP.c_str());
    wxString markerPath = webp.BeforeLast('.') + ".marker";
    if (!EnsureParentDir(markerPath)) {
      SafeCallReady(cb, wxImage());
      return;
    }
    wxFFile f(markerPath, "wb");
    MarkerIndexUpsertIfEpoch(MarkerIndexGetEpoch(),
                             pathWebP.substr(0, pathWebP.size() - 5) +
                                 ".marker",
                             IconErrorType::Permanent, MarkerNowMs());

    SafeCallReady(cb, wxImage());
  });
}

// ============================================================================
//  DownloadAndProcessAsync — скачивание + передача в
//  ProcessDownloadedIconAsync
// ============================================================================
void IconManager::DownloadAndProcessAsync(const std::string &playlist,
                                          const std::string &channel,
                                          const std::string &url,
                                          IconCallback cb, int priority) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  const bool isPoster = IsPosterChannel(channel);
  const std::string basePath =
      isPoster ? GetPosterPath(playlist, channel, url)
               : GetIconPath(playlist, channel);
  const std::string markerPath =
      basePath.substr(0, basePath.size() - 5) + ".marker";

  EnqueueTask(
      [playlist, channel, url, cb, basePath, markerPath, priority]() {
        // --- 1. Проверяем permanent маркер ---
        {
          const uint64_t epoch = MarkerIndexGetEpoch();
          wxFileName marker(wxString::FromUTF8(markerPath));
          if (marker.FileExists()) {
            MarkerIndexUpsertIfEpoch(epoch, markerPath,
                                     IconErrorType::Permanent, MarkerNowMs());
            SafeCallReady(cb, wxImage());
            return;
          }
        }

        // --- 1a. Проверить retry-маркеры (cooldown) ---
        if (IsErrorMarkerActive(basePath, IconErrorType::Retryable)) {
          SafeCallReady(cb, wxImage());
          return;
        }
        if (IsErrorMarkerActive(basePath, IconErrorType::ServerError)) {
          SafeCallReady(cb, wxImage());
          return;
        }

        // --- 2. Скачиваем ---
        std::vector<unsigned char> buffer;
        auto [ok, errorType] = DownloadIconToBuffer(url, buffer);
        if (!ok) {
          SaveErrorMarkerAsync(basePath, errorType, cb);
          return;
        }

        // --- 3. Обрабатываем скачанное ---
        ProcessDownloadedIconAsync(
            buffer, basePath,
            [cb, markerPath](const wxImage &bmp) {
          if (!bmp.IsOk()) {
            // декодирование не удалось → создаём маркер
            WritePermanentMarkerNow(markerPath);
            SafeCallReady(cb, wxImage());
            return;
          }

          // Успех → чистим retry-маркеры: счётчик должен начинаться
          // с нуля при следующей сетевой ошибке. Арифметика: markerPath
          // заканчивается на ".marker" (7 символов) — base = путь без него.
          const std::string base = markerPath.substr(0, markerPath.size() - 7);
          RemoveFileIfExists(wxString::FromUTF8(base + ".marker.retry"));
          RemoveFileIfExists(wxString::FromUTF8(base + ".marker.5xx"));
          MarkerIndexEraseByPath(markerPath);

          SafeCallReady(cb, bmp);
            }, priority);
      },
      priority, true); // сеть: низкий приоритет + лимит параллельных curl
}

std::pair<bool, IconErrorType> IconManager::DownloadIconToBuffer(
    const std::string &url, std::vector<unsigned char> &buffer) {
  PROFILE_SCOPE("IconManager::DownloadIconToBuffer");

  struct DownloadContext {
    std::vector<unsigned char> *buf;
    bool softExceeded;
    DownloadContext(std::vector<unsigned char> *b)
        : buf(b), softExceeded(false) {}
  };

  // static write callback (C-compatible)
  auto write_cb =
      +[](void *ptr, size_t size, size_t nmemb, void *userdata) -> size_t {
    DownloadContext *ctx = static_cast<DownloadContext *>(userdata);
    size_t total = size * nmemb;

    // safety: check pointer
    if (!ctx || !ctx->buf)
      return 0;

    // HARD_LIMIT_BYTES and SOFT_LIMIT_BYTES must be visible here
    if (ctx->buf->size() + total > HARD_LIMIT_BYTES) {
      // Too large — abort transfer
      LOG_DEBUG("IconManager: icon too large (> %zu bytes), aborting.",
                (size_t)HARD_LIMIT_BYTES);
      return 0; // causes libcurl to abort with CURLE_WRITE_ERROR
    }
    if (ctx->buf->size() + total > SOFT_LIMIT_BYTES) {
      ctx->softExceeded = true;
    }

    ctx->buf->insert(ctx->buf->end(), (unsigned char *)ptr,
                     (unsigned char *)ptr + total);
    return total;
  };

  CURL *curl = curl_easy_init();
  if (!curl) {
    LOG_ERROR("IconManager: curl_easy_init() failed.");
    return {false, IconErrorType::Retryable};
  }

  ApplyCurlCaBundle(curl);

  buffer.clear();
  DownloadContext ctx(&buffer);

  curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 3L);     // connect: 3s
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);            // total: 8s
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1000L); // 1 KB/s minimum
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 5L);     // 5s → прервать
  curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0 iptvplayer/1.0");

#if defined(CURLOPT_MAXFILESIZE_LARGE)
  curl_off_t hard_limit = (curl_off_t)HARD_LIMIT_BYTES;
  curl_easy_setopt(curl, CURLOPT_MAXFILESIZE_LARGE, hard_limit);
#else
  // fallback (may be 32-bit)
  curl_easy_setopt(curl, CURLOPT_MAXFILESIZE, (long)HARD_LIMIT_BYTES);
#endif

  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
  // Cooperative cancellation: libcurl вызывает этот callback примерно раз
  // в секунду (или чаще при активном обмене). Возврат ненулевого значения
  // прерывает передачу с CURLE_ABORTED_BY_CALLBACK. Без этого join() в
  // Shutdown() будет ждать полный CURLOPT_TIMEOUT (10 с), и GNOME увидит
  // зависшее приложение.
  auto progress_cb = +[](void *clientp, curl_off_t, curl_off_t, curl_off_t,
                         curl_off_t) -> int {
    auto *flag = static_cast<std::atomic<bool> *>(clientp);
    return (flag && flag->load(std::memory_order_relaxed)) ? 1 : 0;
  };
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_cb);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, (void *)&cancelDownloads);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L); // 0 = включить callback

  CURLcode res = curl_easy_perform(curl);

  long httpCode = 0;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);

  char *contentType = nullptr;
  curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &contentType);

  curl_easy_cleanup(curl);

  if (res != CURLE_OK) {
    if (res == CURLE_ABORTED_BY_CALLBACK && cancelDownloads.load()) {
      LOG_DEBUG("IconManager: download cancelled (shutdown)");
      return {false, IconErrorType::Retryable};
    }
    LOG_ERROR("IconManager: curl error: %s", curl_easy_strerror(res));
    return {false, IconErrorType::Retryable};
  }

  if (httpCode < 200 || httpCode >= 300) {
    LOG_WARN("IconManager: HTTP %ld for %s", httpCode, SanitizeUrlForLog(url).c_str());
    if (httpCode >= 500) {
      return {false, IconErrorType::ServerError};
    }
    return {false, IconErrorType::Permanent};
  }

  if (buffer.empty()) {
    LOG_WARN("IconManager: empty buffer for %s", SanitizeUrlForLog(url).c_str());
    return {false, IconErrorType::Permanent};
  }

  if (contentType &&
      std::string(contentType).find("text/html") != std::string::npos) {
    LOG_WARN("IconManager: content-type HTML for %s", SanitizeUrlForLog(url).c_str());
    return {false, IconErrorType::Permanent};
  }

  return {true, IconErrorType::Permanent}; // success, type unused
}

// ============================================================================
//  New control methods: Pause/Resume/ClearMemory for IconManager
// ============================================================================
void IconManager::PauseLoading() {
  bool expected = false;
  if (paused.compare_exchange_strong(expected, true)) {
    LOG_DEBUG("IconManager::PauseLoading - paused");
  }
}

void IconManager::ResumeLoading() {
  bool expected = true;
  if (paused.compare_exchange_strong(expected, false)) {
    LOG_DEBUG("IconManager::ResumeLoading - resumed");
    qCV.notify_all();
  }
}

bool IconManager::IsPausedLoaded() {
  return paused.load(std::memory_order_relaxed);
}

void IconManager::ClearMemory() {
    LOG_DEBUG("IconManager::ClearMemory: clearing task queue");
    {
        std::lock_guard<std::mutex> lock(qMutex);
        taskQueue.clear();
    }
    qCV.notify_all();
}

bool IconManager::IsNegativeCached(const std::string &playlist,
                                   const std::string &channel) {
  const std::string key = MakeMarkerIdxKey(playlist, channel);
  std::lock_guard<std::mutex> lk(g_markerIdxMutex);
  auto it = g_markerIndex.find(key);
  if (it == g_markerIndex.end())
    return false;
  uint64_t ttlMs;
  switch (it->second.type) {
  case IconErrorType::Retryable:
    ttlMs = uint64_t(RETRY_COOLDOWN_RETRYABLE) * 1000ull;
    break;
  case IconErrorType::ServerError:
    ttlMs = uint64_t(RETRY_COOLDOWN_SERVER) * 1000ull;
    break;
  default: // Permanent — без TTL, снимается только purge/clearAll
    return true;
  }
  if (MarkerNowMs() - it->second.createdAtMs > ttlMs) {
    g_markerIndex.erase(it);
    return false;
  }
  return true;
}

void IconManager::MarkerIndexClearAll() {
  std::lock_guard<std::mutex> lk(g_markerIdxMutex);
  g_markerIndex.clear();
  g_markerEpoch.fetch_add(1, std::memory_order_relaxed);
}

void IconManager::MarkerIndexPurgePlaylist(const std::string &safePlaylist) {
  std::lock_guard<std::mutex> lk(g_markerIdxMutex);
  if (!g_markerIndex.empty()) {
    const std::string prefix = safePlaylist + "/";
    for (auto it = g_markerIndex.begin(); it != g_markerIndex.end();) {
      if (it->first.compare(0, prefix.size(), prefix) == 0)
        it = g_markerIndex.erase(it);
      else
        ++it;
    }
  }
  // Осиротевшие каталоги (переименование плейлиста мимо purge).
  const wxString iconsBase = wxString::FromUTF8(GetCacheDir()) + "/icons";
  for (auto it = g_markerIndex.begin(); it != g_markerIndex.end();) {
    const size_t slash = it->first.find('/');
    const std::string dir =
        slash == std::string::npos ? std::string() : it->first.substr(0, slash);
    if (dir.empty() || !wxDirExists(iconsBase + "/" + wxString::FromUTF8(dir)))
      it = g_markerIndex.erase(it);
    else
      ++it;
  }
  g_markerEpoch.fetch_add(1, std::memory_order_relaxed);
}

void IconManager::WorkerLoop() {
  while (true) {
    Task job;
    {
      std::unique_lock<std::mutex> lock(qMutex);

      // Ждём: есть задачи И не пауза И не остановка.
      // Сетевые задачи дополнительно ждут свободного слота curl:
      // curl-попытки не должны занимать все воркеры, пока в очереди
      // есть дисковые декоды с приоритетом 0.
      qCV.wait(lock, [] {
        return s_stopWorkers.load() || shuttingDown.load() ||
               (!paused.load() && !taskQueue.empty() &&
                (!taskQueue.front().isNetwork ||
                 s_activeCurl.load() < static_cast<int>(s_maxCurl)));
      });

      // Если остановка и очередь пуста — выходим
      if ((s_stopWorkers.load() || shuttingDown.load()) && taskQueue.empty()) {
        break;
      }

      // Если очередь пуста (spurious wakeup) — продолжаем цикл
      if (taskQueue.empty()) {
        continue;
      }

      std::pop_heap(taskQueue.begin(), taskQueue.end(), TaskCmp{});
      job = std::move(taskQueue.back());
      taskQueue.pop_back();

      // Слот curl занимаем под тем же локом: предикат уже проверил
      // activeCurl < maxCurl под ним же — гонки нет, перебор исключён.
      if (job.isNetwork)
        s_activeCurl.fetch_add(1, std::memory_order_relaxed);
    }

    try {
      if (job.fn)
        job.fn();
    } catch (...) {
      // Игнорируем ошибки в задачах
    }

    if (job.isNetwork) {
      {
        std::lock_guard<std::mutex> lock(qMutex);
        s_activeCurl.fetch_sub(1, std::memory_order_relaxed);
      }
      qCV.notify_all(); // будим воркеров, ждущих на лимите curl
    }
  }
}
