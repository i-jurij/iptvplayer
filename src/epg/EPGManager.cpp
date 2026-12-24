#include "EPGManager.h"
#include "../Channel.h"
#include "../ConfigManager.h"
#include "../HashUtils.h"
#include "../LogControl.h"
#include "../PlaylistManager.h"
#include "xtream/XtreamDatabase.h"
#include "Application.h"
#include "EPGParserExpat.h"
#include "EventIDs.h"
#include "FavoritesManager.h"
#include "Utils_Fs.h"       // FindAppDataFile
#include "Utils_FsPath.h"   // ToFsPath
#include "Utils_Net.h"      // IsNetworkUrl, CheckUrlAvailability
#include "Utils_Perf.h"     // GetAvailableRAM_MB, GetPerformanceTuning
#include "Utils_Platform.h" // _U

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <wx/app.h>
#include <wx/event.h>
#include <wx/filename.h>
#include <wx/mstream.h>
#include <wx/stdpaths.h>
#include <wx/stream.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/weakref.h>
#include <wx/window.h>
#include <wx/zipstrm.h>

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <memory>
#include <thread>
#include <unordered_set>

namespace {
// Сжатие множественных пробелов и удаление ведущих/завершающих пробелов
static void TrimAndCollapseSpaces(std::string &s) {
  std::string out;
  out.reserve(s.size());
  size_t i = 0;
  const size_t n = s.size();

  while (i < n && std::isspace((unsigned char)s[i]))
    ++i;

  bool pendingSpace = false;
  for (; i < n; ++i) {
    unsigned char c = (unsigned char)s[i];
    if (std::isspace(c)) {
      pendingSpace = true;
    } else {
      if (pendingSpace && !out.empty())
        out.push_back(' ');
      pendingSpace = false;
      out.push_back((char)c);
    }
  }
  s = std::move(out);
}

// Удаление суффикса качества (число+p/i в скобках) в конце строки
static std::string RemoveQualityNumericSuffix(const std::string &s) {
  const size_t n = s.size();
  size_t i = n;
  while (i > 0 && std::isspace((unsigned char)s[i - 1]))
    --i;
  if (i == 0 || s[i - 1] != ')')
    return s;

  size_t k = i - 1; // позиция ')'
  while (k > 0 && std::isspace((unsigned char)s[k - 1]))
    --k;
  if (k == 0)
    return s;
  char c = s[k - 1];
  if (c != 'p' && c != 'i')
    return s;
  --k;
  while (k > 0 && std::isspace((unsigned char)s[k - 1]))
    --k;
  size_t digitsEnd = k;
  while (k > 0 && std::isdigit((unsigned char)s[k - 1]))
    --k;
  if (k == digitsEnd)
    return s;
  while (k > 0 && std::isspace((unsigned char)s[k - 1]))
    --k;
  if (k == 0 || s[k - 1] != '(')
    return s;

  size_t cut = k - 1;
  while (cut > 0 && std::isspace((unsigned char)s[cut - 1]))
    --cut;
  return s.substr(0, cut);
}

static bool HasAnyLetter(const std::string &s) {
  for (unsigned char c : s) {
    if (std::isalpha(c))
      return true;
  }
  return false;
}

// --------------------------------------------------------------------------
// Вспомогательные статические функции
// --------------------------------------------------------------------------
static bool IsValidXmltv(const std::string &data) {
  if (data.empty())
    return false;
  std::string lower = data;
  std::transform(
      lower.begin(), lower.end(), lower.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  if (lower.find("<!doctype html") != std::string::npos ||
      lower.find("<html") != std::string::npos) {
    LOG_ERROR("IsValidXmltv: Data appears to be HTML (not XMLTV)");
    return false;
  }
  return lower.find("<?xml") != std::string::npos ||
         lower.find("<tv") != std::string::npos;
}

static bool DecompressIfNeeded(std::string &data,
                               const std::atomic<bool> *abortFlag,
                               bool &outCancelled) {
  outCancelled = false;
  auto isAborted = [abortFlag]() {
    return abortFlag && abortFlag->load();
  };

  // ---------- GZIP ----------
  if (data.size() >= 2 && static_cast<unsigned char>(data[0]) == 0x1F &&
      static_cast<unsigned char>(data[1]) == 0x8B) {
    std::vector<unsigned char> inbuf(data.begin(), data.end());
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) {
      LOG_ERROR("DecompressIfNeeded: inflateInit2 failed");
      return false;
    }
    zs.next_in = inbuf.data();
    zs.avail_in = inbuf.size();

    std::string out;
    char buf[16384];
    int ret;
    do {
      if (isAborted()) {
        inflateEnd(&zs);
        outCancelled = true;
        LOG_DEBUG("DecompressIfNeeded: GZIP decompression cancelled");
        return false;
      }
      zs.next_out = reinterpret_cast<Bytef *>(buf);
      zs.avail_out = sizeof(buf);
      ret = inflate(&zs, Z_NO_FLUSH);
      if (ret != Z_OK && ret != Z_STREAM_END) {
        inflateEnd(&zs);
        LOG_ERROR("DecompressIfNeeded: inflate error %d", ret);
        return false;
      }
      out.append(buf, sizeof(buf) - zs.avail_out);

      if (out.size() > 1024 * 1024 * 1024) {
        inflateEnd(&zs);
        LOG_ERROR("DecompressIfNeeded: decompressed data exceeds 1 GB");
        return false;
      }
    } while (ret != Z_STREAM_END);
    inflateEnd(&zs);

    if (out.empty()) {
      LOG_ERROR("DecompressIfNeeded: decompressed GZIP data is empty");
      return false;
    }
    if (!IsValidXmltv(out)) {
      LOG_ERROR("DecompressIfNeeded: decompressed gzip is not valid XMLTV");
      return false;
    }
    data.swap(out);
    return true;
  }

  // ---------- ZIP ----------
  if (data.size() >= 4 && static_cast<unsigned char>(data[0]) == 0x50 &&
      static_cast<unsigned char>(data[1]) == 0x4B &&
      static_cast<unsigned char>(data[2]) == 0x03 &&
      static_cast<unsigned char>(data[3]) == 0x04) {

    auto readEntryChunked = [isAborted, &outCancelled](
                                wxZipInputStream &zipIn,
                                std::string &out) -> bool {
      char buf[16384];
      out.clear();
      while (true) {
        if (isAborted()) {
          outCancelled = true;
          return false;
        }
        zipIn.Read(buf, sizeof(buf));
        const size_t n = zipIn.LastRead();
        if (n == 0)
          break;
        out.append(buf, n);
        if (out.size() > 1024 * 1024 * 1024) {
          LOG_ERROR("DecompressIfNeeded: ZIP entry exceeds 1 GB");
          return false;
        }
      }
      return zipIn.GetLastError() == wxSTREAM_NO_ERROR || zipIn.Eof();
    };

    wxMemoryInputStream memIn(data.data(), data.size());
    wxZipInputStream zipIn(memIn);
    if (!zipIn.IsOk()) {
      LOG_ERROR("DecompressIfNeeded: wxZipInputStream not OK");
      return false;
    }

    std::string extracted;
    bool foundXml = false;
    std::unique_ptr<wxZipEntry> entry(zipIn.GetNextEntry());
    while (entry) {
      if (!entry->IsDir()) {
        const wxString name = entry->GetName();
        const bool isXml = name.EndsWith(".xml") || name.EndsWith(".XML") ||
                           name.EndsWith(".xml.gz") || name.EndsWith(".XML.GZ");
        if (isXml) {
          if (!readEntryChunked(zipIn, extracted))
            return false;
          foundXml = true;
          break;
        }
      }
      entry.reset(zipIn.GetNextEntry());
    }

    if (!foundXml) {
      wxMemoryInputStream memIn2(data.data(), data.size());
      wxZipInputStream zipIn2(memIn2);
      if (zipIn2.IsOk()) {
        std::unique_ptr<wxZipEntry> entry2(zipIn2.GetNextEntry());
        while (entry2) {
          if (!entry2->IsDir()) {
            std::string tmp;
            if (!readEntryChunked(zipIn2, tmp))
              return false;
            if (IsValidXmltv(tmp)) {
              extracted = std::move(tmp);
              foundXml = true;
              break;
            }
          }
          entry2.reset(zipIn2.GetNextEntry());
        }
      }
    }

    if (!foundXml) {
      LOG_ERROR("DecompressIfNeeded: ZIP archive does not contain XMLTV file");
      return false;
    }
    if (extracted.empty()) {
      LOG_ERROR("DecompressIfNeeded: ZIP archive contains no data");
      return false;
    }
    data.swap(extracted);
    return true;
  }

  // ---------- plain XML ----------
  if (!IsValidXmltv(data)) {
    LOG_ERROR("DecompressIfNeeded: data is not valid XMLTV (no <?xml or <tv)");
    return false;
  }
  return true;
}
} // namespace

// --------------------------------------------------------------------------
// Конструктор / Деструктор
// --------------------------------------------------------------------------
EPGManager::EPGManager(ConfigManager *configManager,
                       PlaylistManager *playlistManager)
    : wxEvtHandler(), m_configManager(configManager),
      m_playlistManager(playlistManager) {

  // 1. Копирование файлов настроек из ресурсов в конфиг-каталог при первом
  // запуске
  EnsureConfigFile("matching_rules.json");
  EnsureConfigFile("channel_aliases.json");

  // 2. Загрузка основных настроек
  LoadSourcesFromConfig();
  InitializeDefaultRegionalSuffixes();

  if (m_configManager) {
    LoadMatchSettings();
  }

  // 3. Загрузка правил и алиасов
  LoadMatchingRules();  // читает matching_rules.json из конфиг-каталога
  LoadChannelAliases(); // читает channel_aliases.json из конфиг-каталога
  RebuildAliasIndex();

  // 4. Открытие БД
  if (!m_dbPath.empty()) {
    OpenDatabase();
  }

  // 5. Остальная инициализация (таймеры, потоки)
  m_autoUpdateTimer = new wxTimer(this);
  m_autoUpdateTimer->Bind(wxEVT_TIMER, &EPGManager::OnAutoUpdateTimer, this);

  m_progressTimer = new wxTimer(this);
  m_progressTimer->Bind(wxEVT_TIMER, &EPGManager::OnProgressTimer, this);

  unsigned cores = std::max(1u, std::thread::hardware_concurrency());
  size_t availMB = GetAvailableRAM_MB();
  auto tuning = GetPerformanceTuning(availMB, cores, 0);
  int recommended = tuning.maxConcurrentLoads;
  m_matchThreads = std::min(recommended, 16);
  m_matchThreads = std::max(1, m_matchThreads);

  LOG_DEBUG("EPGManager: Match threads = %d", m_matchThreads);
}

EPGManager::~EPGManager() {
  // -----------------------------------------------------------------
  // 1) Сигналим всем фоновым задачам "остановись".
  // -----------------------------------------------------------------
  m_downloadProgress.abort = true;
  m_cancelMatching = true;
  m_cancelFavoritesMatching = true;

  ClearRefreshQueue();

  // -----------------------------------------------------------------
  // 2) Снимаем всех подписчиков прогресса ДО ожидания задач.
  //    Если фон всё-таки вызовет UpdateProgress в процессе ожидания,
  //    он возьмёт mutex (mutex'ы ещё живы на этом этапе) и увидит
  //    пустой реестр — no-op. Никаких вызовов в мёртвый UI.
  // -----------------------------------------------------------------
  {
    std::lock_guard<std::mutex> lock(m_progressCallbacksMutex);
    m_progressCallbacks.clear();
  }

  // -----------------------------------------------------------------
  // 3) Дожидаемся всех futures полностью (без таймаута).
  //    Порядок важен: сначала останавливаем таймеры, потом ждём —
  //    иначе Stop() на разрушенном таймере.
  // -----------------------------------------------------------------
  if (m_progressTimer) {
    m_progressTimer->Stop();
    delete m_progressTimer;
    m_progressTimer = nullptr;
  }
  if (m_autoUpdateTimer) {
    m_autoUpdateTimer->Stop();
    delete m_autoUpdateTimer;
    m_autoUpdateTimer = nullptr;
  }

  auto start = std::chrono::steady_clock::now();

  // Ждём все futures. Деструкторы std::future от launch::async и так
  // блокирующие, но мы ждём ЯВНО в теле — до разрушения mutex'ов
  auto waitWithHeartbeat = [](std::future<void> &f, const char *name) {
    if (!f.valid())
      return;
    using namespace std::chrono;
    auto start = steady_clock::now();
    auto lastLog = start;
    while (f.wait_for(milliseconds(100)) != std::future_status::ready) {
      auto now = steady_clock::now();
      if (now - lastLog >= seconds(5)) {
        auto elapsed = duration_cast<seconds>(now - start).count();
        LOG_DEBUG("EPGManager dtor: still waiting for %s (%lld s)...",
                  name, static_cast<long long>(elapsed));
        lastLog = now;
      }
    }
  };

  waitWithHeartbeat(m_matchFuture, "match");
  waitWithHeartbeat(m_favoritesMatchFuture, "favoritesMatch");
  waitWithHeartbeat(m_incrementalRemapFuture, "incrementalRemap");
  waitWithHeartbeat(m_singleRefreshFuture, "singleRefresh");

  auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - start)
                     .count();
  if (elapsed >= 5000) {
    LOG_WARN("EPGManager::~EPGManager: waited %lld ms for async tasks",
             static_cast<long long>(elapsed));
  }
}

EPGManager::MatchingSession::MatchingSession(std::atomic<int> &c, EPGManager *o)
    : counter(c), owner(o) {
  int prev = counter.fetch_add(1, std::memory_order_acq_rel);
  if (prev == 0 && owner) {
    std::lock_guard<std::mutex> lock(owner->m_matchAggMutex);
    owner->m_matchAgg = MatchAggregate{};
  }
}

EPGManager::MatchingSession::~MatchingSession() {
  int remaining = counter.fetch_sub(1, std::memory_order_acq_rel) - 1;
  if (remaining > 0)
    return;
  if (!owner || !wxTheApp)
    return;

  // Снимаем финальную сводку агрегата под мьютексом, чтобы UI получил
  // точные counters для правого статус-бара.
  EpgProgressInfo info;
  {
    std::lock_guard<std::mutex> lock(owner->m_matchAggMutex);
    info.matched = owner->m_matchAgg.matchedCh;
    info.totalChannels = owner->m_matchAgg.totalCh;
    info.favoritesMatched = owner->m_matchAgg.matchedFav;
    info.favoritesTotal = owner->m_matchAgg.totalFav;
  }
  info.stage = EpgProgressStage::Done;
  info.percent = 100;
  info.stageText = _U("Done").ToStdString();

  SafeCallAfter([owner = owner, info]() { owner->UpdateProgress(info); });
}

wxString EPGManager::GetConfigDirectory() const {
  if (m_configManager) {
    const std::string dir = m_configManager->getConfigDirectory();
    return wxString::FromUTF8(dir.c_str());
  }
  return wxString();
}

void EPGManager::EnsureConfigFile(const wxString &filename) {
  if (!m_configManager)
    return;
  wxString configDir =
      wxString::FromUTF8(m_configManager->getConfigDirectory().c_str());
  if (configDir.IsEmpty())
    return;
  wxString configPath = configDir + wxFileName::GetPathSeparator() + filename;
  if (wxFileExists(configPath))
    return;

  wxString resourcePath = FindAppDataFile(filename);
  if (resourcePath.IsEmpty())
    return;

  wxCopyFile(resourcePath, configPath, false);
}

bool EPGManager::SafeCallAfter(std::function<void()> fn) {
  if (!fn)
    return false;
  // wxWeakRef проверяет, что wxTheApp не разрушен. Это защищает от
  // CallAfter на мёртвом wxEvtHandler'е — типичный сценарий при выходе
  // из приложения, пока фоновые задачи ещё работают.
  wxWeakRef<wxAppConsole> weakApp(wxTheApp);
  wxAppConsole *app = weakApp.get();
  if (!app)
    return false;
  app->CallAfter(std::move(fn));
  return true;
}

size_t EPGManager::AddOnProgress(ProgressCallback callback) {
  std::lock_guard<std::mutex> lock(m_progressCallbacksMutex);
  size_t token = m_nextProgressToken++;
  m_progressCallbacks.emplace(token, std::move(callback));
  return token;
}

void EPGManager::RemoveOnProgress(size_t token) {
  if (token == 0)
    return;
  std::lock_guard<std::mutex> lock(m_progressCallbacksMutex);
  m_progressCallbacks.erase(token);
}

void EPGManager::UpdateProgress(const EpgProgressInfo &info) {
  // Копия под lock — итерируемся по ней. Позволяет колбэкам вызывать
  // AddOnProgress/RemoveOnProgress (в т.ч. из другого потока), не
  // провоцируя deadlock/UB.
  std::unordered_map<size_t, ProgressCallback> snapshot;
  {
    std::lock_guard<std::mutex> lock(m_progressCallbacksMutex);
    if (m_progressCallbacks.empty())
      return;
    snapshot = m_progressCallbacks;
  }
  for (auto &[token, cb] : snapshot) {
    if (cb)
      cb(info);
  }
}

void EPGManager::UpdateMatchProgress(bool isFavorites, int processed,
                                     int matched, int total, bool finished) {
  (void)finished;

  EpgProgressInfo info;
  {
    std::lock_guard<std::mutex> lock(m_matchAggMutex);
    if (isFavorites) {
      m_matchAgg.processedFav = processed;
      m_matchAgg.totalFav = total;
      m_matchAgg.matchedFav = matched;
    } else {
      m_matchAgg.processedCh = processed;
      m_matchAgg.totalCh = total;
      m_matchAgg.matchedCh = matched;
    }

    int sumProcessed = m_matchAgg.processedCh + m_matchAgg.processedFav;
    int sumTotal = m_matchAgg.totalCh + m_matchAgg.totalFav;

    info.percent = (sumTotal > 0) ? (sumProcessed * 100) / sumTotal : -1;
    info.matched = m_matchAgg.matchedCh;
    info.totalChannels = m_matchAgg.totalCh;
    info.favoritesMatched = m_matchAgg.matchedFav;
    info.favoritesTotal = m_matchAgg.totalFav;
  }

  info.stage = EpgProgressStage::Matching;
  info.stageText = "Matching";
  UpdateProgress(info);
}

void EPGManager::StartProgressTimer() {
  m_downloadProgress.abort = false;
  m_downloadProgress.downloadedBytes = 0;
  m_downloadProgress.totalBytes = 0;
  m_lastDownloadedBytes = 0;
  m_lastProgressTime = std::chrono::steady_clock::now();

  SafeCallAfter([this]() {
    if (m_progressTimer && !m_progressTimer->IsRunning()) {
      m_progressTimer->Start(200); // 200 мс
    }
  });
}

void EPGManager::StopProgressTimer() {
  SafeCallAfter([this]() {
    if (m_progressTimer && m_progressTimer->IsRunning()) {
      m_progressTimer->Stop();
    }
  });
}

void EPGManager::OnProgressTimer(wxTimerEvent &) {
  auto now = std::chrono::steady_clock::now();
  double elapsed =
      std::chrono::duration<double>(now - m_lastProgressTime).count();
  double downloaded = m_downloadProgress.downloadedBytes.load();
  double total = m_downloadProgress.totalBytes.load();

  double speed = 0.0;
  if (elapsed > 0.1) {
    speed = (downloaded - m_lastDownloadedBytes) / elapsed;
    m_lastDownloadedBytes = downloaded;
    m_lastProgressTime = now;
  }

  int percent = (total > 0) ? static_cast<int>((downloaded / total) * 100) : 0;

  std::string stageText = _U("Downloading").ToStdString();
  if (m_downloadProgress.abort.load()) {
    stageText = _U("Cancelled").ToStdString();
    UpdateProgress({EpgProgressStage::Cancelled, percent, stageText, downloaded,
                   total, speed});
    StopProgressTimer();
    return;
  }

  UpdateProgress({EpgProgressStage::Downloading, percent, stageText, downloaded,
                 total, speed});
}

void EPGManager::SetFuzzyThreshold(int value) {
  m_fuzzyThreshold = value;
  if (m_configManager) {
    m_configManager->setInt("epg_fuzzy_threshold", value);
    m_configManager->saveSettings();
  }
}

void EPGManager::SetSubstringMinLength(int value) {
  m_substringMinLength = value;
  if (m_configManager) {
    m_configManager->setInt("epg_substring_min_length", value);
    m_configManager->saveSettings();
  }
}

void EPGManager::SetSubstringMinRatio(int value) {
  m_substringMinRatio = value;
  if (m_configManager) {
    m_configManager->setInt("epg_substring_min_ratio", value);
    m_configManager->saveSettings();
  }
}

void EPGManager::SetMinMatchScore(int value) {
  m_minMatchScore = value;
  if (m_configManager) {
    m_configManager->setInt("epg_min_match_score", value);
    m_configManager->saveSettings();
  }
}

void EPGManager::LoadMatchSettings() {
  if (!m_configManager)
    return;
  m_fuzzyThreshold = m_configManager->getInt("epg_fuzzy_threshold", 75);
  m_substringMinLength = m_configManager->getInt("epg_substring_min_length", 6);
  m_substringMinRatio = m_configManager->getInt("epg_substring_min_ratio", 30);
  m_minMatchScore = m_configManager->getInt("epg_min_match_score", 50);

  // Автообновление EPG.
  m_autoUpdateAllSources =
      m_configManager->getSetting("epg_auto_update_all", "true") == "true";
  m_updateIntervalHours =
      m_configManager->getInt("epg_update_interval_hours", 24);
  m_daysToKeep = m_configManager->getInt("epg_days_to_keep", 3);

  LOG_DEBUG("EPGManager: Loaded settings: fuzzy=%d, subLen=%d, subRatio=%d, "
            "minScore=%d, autoUpdateAll=%d, interval=%d h, daysKeep=%d",
            m_fuzzyThreshold, m_substringMinLength, m_substringMinRatio,
            m_minMatchScore, static_cast<int>(m_autoUpdateAllSources),
            m_updateIntervalHours, m_daysToKeep);
}

void EPGManager::UpdateSourcesDue(bool force) {
  if (m_autoUpdateInProgress.exchange(true)) {
    LOG_DEBUG("UpdateSourcesDue: already in progress (force=%d), skipping",
              static_cast<int>(force));
    return;
  }

  std::vector<EpgSource> sourcesCopy;
  {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    sourcesCopy = m_sources;
  }

  auto work = std::make_shared<
      std::vector<std::pair<std::string, std::string>>>(); // (url, name)

  const time_t now = EpgTime::GetCurrentUtcEpoch();
  const time_t thresholdSecs =
      static_cast<time_t>(m_updateIntervalHours) * 3600;
  const bool allSources = m_autoUpdateAllSources;

  for (const auto &src : sourcesCopy) {
    if (!force) {
      if (!allSources && !src.autoUpdate)
        continue;
      if (src.lastUpdate > 0 && (now - src.lastUpdate) < thresholdSecs)
        continue;
    }
    work->emplace_back(src.url, src.name);
  }

  if (work->empty()) {
    LOG_DEBUG("EPGManager: No sources due for update (force=%d)",
              static_cast<int>(force));
    m_autoUpdateInProgress = false;
    if (force) {
      UpdateProgress({EpgProgressStage::Done, 100,
                      _U("No EPG sources to update").ToStdString()});
    }
    return;
  }

  LOG_DEBUG("EPGManager: enqueueing %zu source(s) (force=%d)", work->size(),
            static_cast<int>(force));

  auto anySuccess = std::make_shared<std::atomic<bool>>(false);
  auto cancelled = std::make_shared<std::atomic<bool>>(false);

  for (const auto &entry : *work) {
    EnqueueRefreshSource(entry.first, entry.second,
                         [this, entry, anySuccess,
                          cancelled](bool success, const std::string &) {
                           if (success) {
                             anySuccess->store(true);
                             std::lock_guard<std::recursive_mutex> lock(
                                 m_mutex);
                             const time_t ts = EpgTime::GetCurrentUtcEpoch();
                             for (auto &src : m_sources) {
                               if (src.url == entry.first) {
                                 src.lastUpdate = ts;
                                 break;
                               }
                             }
                           }
                           if (m_downloadProgress.abort.load())
                             cancelled->store(true);
                         });
  }

  // Финальная задача: матчинг + Done строго после всех источников.
  auto queue = m_refreshQueue;
  queue->Enqueue([this, anySuccess, cancelled, queue]() {
    m_autoUpdateInProgress = false;

    if (anySuccess->load()) {
      SaveSourcesToConfig();
    }

    bool startedMatching = false;
    if (anySuccess->load() && !cancelled->load() &&
        !m_currentPlaylistId.empty() && m_playlistManager) {
      Playlist *pl = m_playlistManager->findByUniqueId(m_currentPlaylistId);
      if (pl && !pl->getChannels().empty()) {
        MatchChannelsAsync(pl->getChannels(), m_currentPlaylistId, nullptr);
        MatchFavoritesAsync(false);
        startedMatching = true;
      }
    }
    if (!startedMatching) {
      UpdateProgress({EpgProgressStage::Done, 100, _U("Done").ToStdString()});
    }
    queue->OnTaskFinished();
  });
}

bool EPGManager::GetMappingEntry(const std::string &playlistId,
                                 const std::string &key, std::string &channelId,
                                 bool &isManual) {
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return false;
  return m_db->GetMappingEntry(playlistId, key, channelId, isManual);
}

std::unordered_map<std::string, MappingEntry>
EPGManager::GetAllMappingsForPlaylist(const std::string &playlistId) {
  std::unordered_map<std::string, MappingEntry> result;
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (m_db && m_db->IsOpen()) {
    m_db->GetAllMappings(playlistId, result);
  }
  return result;
}

// --------------------------------------------------------------------------
// Управление БД
// --------------------------------------------------------------------------
void EPGManager::SetDbPath(const std::string &path) { m_dbPath = path; }

bool EPGManager::OpenDatabase() {
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (m_dbPath.empty()) {
    setLastError("Database path not set");
    return false;
  }

  m_db = std::make_unique<EPGDatabase>();
  if (!m_db->Open(wxString::FromUTF8(m_dbPath.c_str()))) {
    setLastError("Failed to open EPG database");
    return false;
  }

  SetEpgChannelsHash(m_db->GetEpgChannelsHash());
  auto channels = m_db->GetAllChannels();
  m_loaded = !channels.empty();
  if (!m_loaded) {
    LOG_DEBUG(
        "EPGManager: Database opened but no channels found, m_loaded=false");
  } else {
    LOG_DEBUG("EPGManager: Database opened with %zu channels", channels.size());
  }

  // last_update хранится в БД; для диагностики логируем при старте.
  std::string lastUpdateStr = m_db->LoadGlobalMetadata("last_update");
  if (!lastUpdateStr.empty()) {
    LOG_DEBUG("EPGManager: last_update in DB = %s", lastUpdateStr.c_str());
  } else {
    LOG_DEBUG("EPGManager: no last_update in DB");
  }

  // Очистка старых программ
  CleanExpiredPrograms();

  UpdateEpgNameCache();

  LoadFavoritesEpgHashFromDB();

  return true;
}

// --------------------------------------------------------------------------
// Загрузка из URL и файлов
// --------------------------------------------------------------------------
bool EPGManager::LoadFromUrl(const std::string &url,
                             const std::string &userAgent) {
  if (!m_playlistManager) {
    setLastError("PlaylistManager is null");
    LOG_ERROR("EPGManager: PlaylistManager is null");
    return false;
  }

  UrlAvailabilityResult check =
      CheckUrlAvailability(url, userAgent, 5, 250 * 1024 * 1024);
  if (!check.available) {
    std::string err = "Availability check failed: " + check.errorText;
    setLastError(err);
    LOG_ERROR("EPGManager: %s", err.c_str());
    return false;
  }

  if (check.contentLength > 0) {
    LOG_DEBUG("EPGManager: URL %s, Content-Length: %lld bytes", SanitizeUrlForLog(url).c_str(),
              check.contentLength);
  }

  {
    EpgProgressInfo info;
    info.stage = EpgProgressStage::Downloading;
    info.percent = -1;
    info.stageText = _U("Downloading").ToStdString();
    info.downloadedBytes = 0;
    info.totalBytes = check.contentLength > 0 ? check.contentLength : 0;
    info.speedBytesPerSec = 0;
    info.matched = 0;
    info.totalChannels = 0;
    UpdateProgress(info);
  }

  StartProgressTimer();

  m_downloadProgress.abort = false;
  m_downloadProgress.totalBytes =
      check.contentLength > 0 ? check.contentLength : 0;
  m_downloadProgress.downloadedBytes = 0;

  std::string xmlData;
  ErrorCode ec = m_playlistManager->downloadUrl(url, xmlData, userAgent,
                                                &m_downloadProgress);
  if (ec != ErrorCode::OK) {
    StopProgressTimer();
    const std::string safeUrl = SanitizeUrlForLog(url);
    setLastError("Failed to download EPG from " + safeUrl + ": " +
                 m_playlistManager->getLastError());
    LOG_ERROR("EPGManager: Failed to download EPG from %s",
              SanitizeUrlForLog(safeUrl).c_str());

    return false;
  }

  StopProgressTimer();

  if (m_downloadProgress.abort.load()) {
    setLastError("Download cancelled");

    return false;
  }

  UpdateProgress({EpgProgressStage::Extracting, -1,
                  _U("Extracting").ToStdString()});

  // ... дальше распаковка и парсинг
  if (xmlData.size() > 100 * 1024 * 1024) {
    setLastError("Downloaded EPG exceeds 100 MB");
    LOG_ERROR("EPGManager: Downloaded data exceeds 100 MB from %s",
              SanitizeUrlForLog(url).c_str());
    return false;
  }

  bool decompressCancelled = false;
  if (!DecompressIfNeeded(xmlData, &m_downloadProgress.abort,
                          decompressCancelled)) {
    if (decompressCancelled) {
      setLastError("Cancelled during decompression");
      LOG_DEBUG("EPGManager: decompression cancelled for %s", SanitizeUrlForLog(url).c_str());
      return false;
    }
    const std::string safeUrl = SanitizeUrlForLog(url);
    setLastError("Failed to decompress data from " + safeUrl);
    LOG_ERROR("EPGManager: Failed to decompress data from %s",
              SanitizeUrlForLog(safeUrl).c_str());
    return false;
  }

  LOG_DEBUG("EPGManager: Downloaded %zu bytes from %s", xmlData.size(),
            SanitizeUrlForLog(url).c_str());
  if (xmlData.size() > 200) {
    LOG_DEBUG("EPGManager: First 200 bytes: %.200s", xmlData.c_str());
  }

  return ParseAndMerge(xmlData, url);
}

bool EPGManager::LoadFromFile(const std::string &filePath) {
  // Сброс abort, унаследованного от предыдущей URL-загрузки (URL-путь
  // сбрасывает его в StartProgressTimer, file-путь — здесь).
  m_downloadProgress.abort = false;

  UpdateProgress({EpgProgressStage::Extracting, -1,
                  _U("Extracting").ToStdString()});

  std::ifstream file(ToFsPath(filePath), std::ios::binary);
  if (!file.is_open()) {
    setLastError("Cannot open file: " + filePath);
    LOG_ERROR("EPGManager: Cannot open file: %s", filePath.c_str());
    return false;
  }

  // Чанковое чтение: abort проверяется между чанками.
  std::string content;
  constexpr size_t kChunk = 64 * 1024;
  char buf[kChunk];
  while (file.good()) {
    if (m_downloadProgress.abort.load()) {
      setLastError("Cancelled while reading file");
      return false;
    }
    file.read(buf, sizeof(buf));
    const std::streamsize n = file.gcount();
    if (n > 0)
      content.append(buf, static_cast<size_t>(n));
    if (content.size() > 500 * 1024 * 1024) {
      setLastError("File too large (max 500 MB): " + filePath);
      LOG_ERROR("EPGManager: file exceeds 500 MB: %s", filePath.c_str());
      return false;
    }
  }
  file.close();

  bool decompressCancelled = false;
  if (!DecompressIfNeeded(content, &m_downloadProgress.abort,
                          decompressCancelled)) {
    if (decompressCancelled) {
      setLastError("Cancelled during decompression");
      return false;
    }
    setLastError("Failed to decompress file: " + filePath);
    LOG_ERROR("EPGManager: Failed to decompress file: %s", filePath.c_str());
    return false;
  }

  return ParseAndMerge(content, "file://" + filePath);
}

void EPGManager::RefreshSourceAsync(
    const std::string &url, const std::string &name,
    std::function<void(bool, const std::string &)> callback) {
  // Если предыдущая задача ещё выполняется, пропускаем новую
  if (m_singleRefreshFuture.valid()) {
    auto status = m_singleRefreshFuture.wait_for(std::chrono::seconds(0));
    if (status != std::future_status::ready) {
      if (callback)
        callback(false,
                 _U("Previous refresh still in progress").ToStdString());
      return;
    }
  }

  m_singleRefreshFuture =
      std::async(std::launch::async, [this, url, name, callback]() {
        bool success = false;
        std::string error;

        try {
          if (IsNetworkUrl(url)) {
            success = LoadFromUrl(url, "");
          } else {
            success = LoadFromFile(url);
          }
        } catch (const std::exception &e) {
          success = false;
          error = std::string("Exception: ") + e.what();
          LOG_ERROR("RefreshSourceAsync: %s", error.c_str());
        } catch (...) {
          success = false;
          error = "Unknown exception";
          LOG_ERROR("RefreshSourceAsync: unknown exception");
        }

        if (!success) {
          if (error.empty())
            error = getLastError();

          EpgProgressInfo info;
          info.percent = 0;
          bool cancelled = IsNetworkUrl(url) && m_downloadProgress.abort.load();
          if (cancelled) {
            info.stage = EpgProgressStage::Cancelled;
            info.stageText = _U("Cancelled").ToStdString();
          } else {
            info.stage = EpgProgressStage::Error;
            info.stageText = _U("Update failed").ToStdString();
            info.errorMessage = error;
          }
          UpdateProgress(info);
        }

        if (callback) {
          SafeCallAfter(
              [callback, success, error]() { callback(success, error); });
        }
      });
}

void EPGManager::EnqueueRefreshSource(
    const std::string &url, const std::string &name,
    std::function<void(bool, const std::string &)> callback) {
  auto queue = m_refreshQueue;
  queue->Enqueue([this, url, name, callback, queue]() {
    // Очередь гарантирует, что предыдущая задача завершена
    // (её OnTaskFinished уже сработал). Значит m_singleRefreshFuture
    // готов, проверка внутри RefreshSourceAsync пройдёт.
    RefreshSourceAsync(url, name,
                       [callback, queue](bool ok, const std::string &err) {
                         if (callback)
                           callback(ok, err);
                         queue->OnTaskFinished();
                       });
  });
}

void EPGManager::ClearRefreshQueue() {
  if (m_refreshQueue)
    m_refreshQueue->Clear();
}

void EPGManager::RegisterEpgSource(const std::string &url,
                                   const std::string &name) {
  if (url.empty())
    return;

  auto sources = GetSources();
  for (const auto &src : sources) {
    if (src.url == url) {
      // Уже есть. Ручной — не трогаем. Auto-created — тоже (idempotent).
      LOG_DEBUG("RegisterEpgSource: source already exists: %s", SanitizeUrlForLog(url).c_str());
      return;
    }
  }

  EpgSource src;
  src.url = url;
  src.name = name;
  src.lastUpdate = 0;
  src.autoUpdate = true;
  src.autoCreated = true;
  sources.push_back(std::move(src));

  SetSources(sources);
  LOG_INFO("RegisterEpgSource: added auto-created source '%s' (%s)",
           name.c_str(), SanitizeUrlForLog(url).c_str());
}

void EPGManager::SetEpgSourceOwner(const std::string &url,
                                   const std::string &playlistId) {
  if (url.empty() || playlistId.empty())
    return;

  auto sources = GetSources();
  bool changed = false;
  for (auto &src : sources) {
    if (src.url != url)
      continue;
    if (!src.autoCreated) {
      LOG_DEBUG("SetEpgSourceOwner: source '%s' is manual, skipping",
                SanitizeUrlForLog(url).c_str());
      return;
    }
    if (std::find(src.ownerPlaylistIds.begin(), src.ownerPlaylistIds.end(),
                  playlistId) != src.ownerPlaylistIds.end()) {
      return; // уже привязан
    }
    src.ownerPlaylistIds.push_back(playlistId);
    changed = true;
    break;
  }

  if (changed) {
    SetSources(sources);
    LOG_DEBUG("SetEpgSourceOwner: attached '%s' to playlist '%s'", SanitizeUrlForLog(url).c_str(),
              playlistId.c_str());
  }
}

void EPGManager::DeleteEpgSourcesForPlaylist(const std::string &playlistId) {
  if (playlistId.empty())
    return;

  auto sources = GetSources();
  bool changed = false;

  auto it = sources.begin();
  while (it != sources.end()) {
    if (!it->autoCreated) {
      ++it;
      continue;
    }
    auto &owners = it->ownerPlaylistIds;
    auto pos = std::find(owners.begin(), owners.end(), playlistId);
    if (pos == owners.end()) {
      ++it;
      continue;
    }
    owners.erase(pos);
    changed = true;
    if (owners.empty()) {
      LOG_INFO("DeleteEpgSourcesForPlaylist: removing orphan source '%s'",
               SanitizeUrlForLog(it->url).c_str());
      it = sources.erase(it);
    } else {
      ++it;
    }
  }

  if (changed) {
    SetSources(sources);
    LOG_DEBUG("DeleteEpgSourcesForPlaylist: playlist '%s' detached",
              playlistId.c_str());
  }
}

void EPGManager::RemoveEpgSourceByUrl(const std::string &url) {
  if (url.empty())
    return;

  auto sources = GetSources();
  bool changed = false;

  auto it = sources.begin();

  while (it != sources.end()) {
    if (it->autoCreated && it->url == url) {
      LOG_INFO("RemoveEpgSourceByUrl: removing auto-created source '%s'",
               SanitizeUrlForLog(url).c_str());

      it = sources.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }

  if (changed) {
    SetSources(sources);
  }
}

void EPGManager::AbortDownload() {
  m_downloadProgress.abort = true;
  ClearRefreshQueue();

  // Если задача не запущена — сбрасываем флаг сразу. Иначе его сбросит
  // колбэк цепочки, когда текущая загрузка завершится.
  bool taskRunning = m_singleRefreshFuture.valid() &&
                     m_singleRefreshFuture.wait_for(std::chrono::seconds(0)) !=
                         std::future_status::ready;
  if (!taskRunning) {
    m_autoUpdateInProgress = false;
  }
}

// --------------------------------------------------------------------------
// Парсинг и сохранение в БД
// --------------------------------------------------------------------------
bool EPGManager::ParseAndMerge(const std::string &xmlData,
                               const std::string &sourceUrl) {
  // Проверка состояния БД — короткий lock.
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (!m_db || !m_db->IsOpen()) {
      setLastError("Database not open");
      return false;
    }
  }

  UpdateProgress({EpgProgressStage::Parsing, -1,
                  _U("Parsing").ToStdString()});

  // Парсинг вне lock (abort проверяется чанками в EPGParserExpat::Parse).
  EPGParserExpat parser;
  if (!parser.Parse(xmlData, &m_downloadProgress.abort)) {
    if (m_downloadProgress.abort.load()) {
      setLastError("Cancelled during XML parse");
      LOG_WARN("EPGManager: XML parse cancelled for %s",
               SanitizeUrlForLog(sourceUrl).c_str());
      return false;
    }
    const std::string safeUrl = SanitizeUrlForLog(sourceUrl);
    setLastError("Failed to parse XML from " + safeUrl);
    LOG_ERROR("EPGManager: Failed to parse XML from %s", SanitizeUrlForLog(safeUrl).c_str());
    return false;
  }

  const auto &newChannels = parser.GetChannels();
  if (newChannels.empty()) {
    const std::string safeUrl = SanitizeUrlForLog(sourceUrl);
    setLastError("No channels found in XMLTV from " + safeUrl);
    LOG_ERROR("EPGManager: No channels found in XMLTV from %s",
              SanitizeUrlForLog(safeUrl).c_str());
    return false;
  }

  // Bulk-import: одна транзакция на весь импорт.
  // BeginBulkImport: DROP INDEX + PRAGMA (synchronous=OFF,
  // locking_mode=EXCLUSIVE, cache_size=-16000). EndBulkImport: CREATE INDEX
  // + PRAGMA restore + wal_checkpoint. Само-восстановление индекса при
  // крэше — в EPGDatabase::Open (EnsureProgramsIndex).
  const size_t total = newChannels.size();
  size_t committedChannels = 0;
  bool cancelled = false;
  bool fatalError = false;

  // m_dbMutex держим всю bulk-фазу: BeginBulkImport + BeginTransaction
  // парны с EndBulkImport + Commit/Rollback. WAL snapshot даёт читателям
  // старые данные во время импорта, но здесь только один writer.
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (!m_db || !m_db->IsOpen()) {
      setLastError("Database closed before import");
      return false;
    }
    if (!m_db->EnsureProgramsIndex()) {
      LOG_WARN("EPGManager::ParseAndMerge: EnsureProgramsIndex failed "
               "(continuing anyway)");
    }
    if (!m_db->BeginBulkImport()) {
      LOG_ERROR("EPGManager::ParseAndMerge: BeginBulkImport failed");
      return false;
    }
    if (!m_db->BeginTransaction()) {
      LOG_ERROR("EPGManager::ParseAndMerge: BeginTransaction failed");
      m_db->EndBulkImport();
      return false;
    }

    constexpr size_t kProgressEvery = 5000;
    for (size_t i = 0; i < total; ++i) {
      if (m_downloadProgress.abort.load()) {
        cancelled = true;
        break;
      }
      const auto &ch = newChannels[i];
      if (!m_db->InsertOrUpdateChannel(ch) ||
          !m_db->InsertPrograms(ch.id, ch.programs)) {
        LOG_ERROR("EPGManager::ParseAndMerge: insert failed for channel %s "
                  "(at=%zu/%zu)",
                  ch.id.c_str(), i, total);
        fatalError = true;
        break;
      }
      committedChannels = i + 1;
      if ((i + 1) % kProgressEvery == 0 || i + 1 == total) {
        const int percent =
            static_cast<int>((committedChannels * 100) / total);
        UpdateProgress({EpgProgressStage::Saving, percent,
                        _U("Saving to database").ToStdString()});
      }
    }

    if (cancelled || fatalError) {
      m_db->RollbackTransaction();
      m_db->EndBulkImport();
      if (cancelled) {
        setLastError("Cancelled during import");
        LOG_WARN("EPGManager: import cancelled, transaction rolled back");
      } else {
        setLastError("Failed to insert data into database");
      }
      return false;
    }

    if (!m_db->CommitTransaction()) {
      LOG_ERROR("EPGManager::ParseAndMerge: CommitTransaction failed");
      m_db->RollbackTransaction();
      m_db->EndBulkImport();
      setLastError("Failed to commit import transaction");
      return false;
    }

    if (!m_db->EndBulkImport()) {
      LOG_WARN("EPGManager::ParseAndMerge: EndBulkImport returned false "
               "(data committed; index will self-heal on next Open)");
    }
  }  // dbLock

  const time_t newLastUpdate = EpgTime::GetCurrentUtcEpoch();

  std::string newHash;
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (m_db && m_db->IsOpen()) {
      bool saved = false;
      for (int attempt = 0; attempt < 2; ++attempt) {
        if (m_db->SaveGlobalMetadata("last_update",
                                      std::to_string(newLastUpdate))) {
          saved = true;
          break;
        }
        LOG_WARN("Failed to save last_update, attempt %d/2", attempt + 1);
        if (attempt == 0) {
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
      }
      if (!saved)
        LOG_ERROR("Failed to save last_update after 2 attempts");

      newHash = m_db->GetEpgChannelsHash();
    }
  }
  SetEpgChannelsHash(newHash);

  CleanExpiredPrograms();
  UpdateEpgNameCache();

  m_loaded = true;

  LOG_DEBUG("EPGManager: Parsed and merged data from %s, %zu/%zu channels",
            SanitizeUrlForLog(sourceUrl).c_str(), committedChannels, total);

  UpdateProgress(
      {EpgProgressStage::Saving, 100,
       _U("Saving complete, waiting for matching...").ToStdString()});
  return true;
}

void EPGManager::CleanExpiredPrograms() {
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return;
  time_t now = EpgTime::GetCurrentUtcEpoch();
  time_t threshold = now - m_daysToKeep * 24 * 3600;
  m_db->DeleteProgramsOlderThan(threshold);
}

// --------------------------------------------------------------------------
// Получение программ
// --------------------------------------------------------------------------
std::vector<EpgProgram>
EPGManager::GetProgramsForChannel(const std::string &tvgId,
                                  const std::string &channelName,
                                  time_t date) const {

  std::vector<EpgProgram> result;
  std::string channelId = LookupChannelId(tvgId, channelName);
  if (channelId.empty())
    return result;

  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return result;

  time_t startOfDay = EpgTime::GetStartOfDay(date);
  time_t endOfDay = EpgTime::GetEndOfDay(date);
  if (startOfDay < 0 || endOfDay < 0)
    return result;

  return m_db->GetProgramsForChannel(channelId, startOfDay, endOfDay);
}

void EPGManager::RequestProgramsForChannelAsync(
    const std::string &playlistId, const std::string &tvgId,
    const std::string &channelName, time_t date,
    std::shared_ptr<std::atomic<bool>> cancelFlag, ProgramsCallback cb) {
  if (!cb)
    return;

  // 1) epg.db (XMLTV) — приоритет.
  auto fromDb = GetProgramsForChannel(tvgId, channelName, date);
  if (!fromDb.empty()) {
    cb(fromDb);
    return;
  }

  // 2) Только для today.
  const time_t today = EpgTime::GetStartOfDay(EpgTime::GetCurrentUtcEpoch());
  const time_t reqStart = EpgTime::GetStartOfDay(date);
  if (reqStart <= 0 || reqStart != today) {
    cb({});
    return;
  }

  // 3) Xtream-плейлист.
  if (playlistId.empty() || playlistId == FAVORITES_PLAYLIST_ID) {
    cb({});
    return;
  }
  Playlist *pl = m_playlistManager
                     ? m_playlistManager->findByUniqueId(playlistId)
                     : nullptr;
  if (!pl || !pl->isXtream()) {
    cb({});
    return;
  }
  // shared_ptr — survives PlaylistManager destruction (UAF fix).
  auto client = m_playlistManager->GetXtreamClientShared();
  if (!client) {
    cb({});
    return;
  }

  // 4) tvgId → streamId (XtreamDatabase, не EPGDatabase).
  if (tvgId.empty()) {
    cb({});
    return;
  }
  int64_t streamId = 0;
  if (auto dbShared = m_playlistManager->GetXtreamDbShared(*pl)) {
    streamId = dbShared->GetLiveStreamIdByTvgId(tvgId);
  }
  if (streamId <= 0) {
    cb({});
    return;
  }

  // 5) In-memory кэш.
  {
    std::lock_guard<std::mutex> lock(m_shortEpgCacheMutex);
    auto it = m_shortEpgCache.find(streamId);
    const auto now = std::chrono::steady_clock::now();
    if (it != m_shortEpgCache.end() && it->second.expiresAt > now) {
      it->second.lastAccess = now;
      auto cached = it->second.programs;
      cb(cached);
      return;
    }
  }

  // 6) Async fetch (curl cancel через *cancelFlag).
  if (!cancelFlag)
    cancelFlag = std::make_shared<std::atomic<bool>>(false);

  const Playlist plCopy = *pl;
  const std::string tvgIdCopy = tvgId;
  wxWeakRef<EPGManager> weakThis(this);

  std::thread([weakThis, client, plCopy, streamId, tvgIdCopy, cancelFlag,
               cb]() {
    if (cancelFlag->load())
      return;

    auto shortProgs =
        client->GetShortEpg(plCopy, streamId, *cancelFlag, 10);
    if (cancelFlag->load())
      return;

    std::vector<EpgProgram> out;
    out.reserve(shortProgs.size());
    for (const auto &p : shortProgs) {
      EpgProgram e;
      e.channelId = tvgIdCopy;
      e.title = p.title;
      e.description = p.description;
      e.startTime = static_cast<time_t>(p.startUtc);
      e.stopTime = static_cast<time_t>(p.stopUtc);
      e.hasArchive = p.hasArchive;
      out.push_back(std::move(e));
    }

    SafeCallAfter([weakThis, streamId, out, cb]() {
      auto *self = weakThis.get();
      if (!self)
        return;

      {
        std::lock_guard<std::mutex> lock(self->m_shortEpgCacheMutex);
        const auto now = std::chrono::steady_clock::now();
        auto &entry = self->m_shortEpgCache[streamId];
        entry.programs = out;
        entry.expiresAt =
            now + std::chrono::minutes(EPGManager::kShortEpgTtlMinutes);
        entry.lastAccess = now;
        while (self->m_shortEpgCache.size() >
               EPGManager::kShortEpgMaxChannels) {
          auto oldest = self->m_shortEpgCache.begin();
          for (auto it = std::next(self->m_shortEpgCache.begin());
               it != self->m_shortEpgCache.end(); ++it) {
            if (it->second.lastAccess < oldest->second.lastAccess)
              oldest = it;
          }
          self->m_shortEpgCache.erase(oldest);
        }
      }

      cb(out);
    });
  }).detach();
}

EpgProgram EPGManager::GetCurrentProgram(const std::string &tvgId) const {
  EpgProgram result;
  std::string channelId = LookupChannelId(tvgId, "");
  if (channelId.empty())
    return result;

  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return result;

  time_t now = EpgTime::GetCurrentUtcEpoch();
  return m_db->GetCurrentProgram(channelId, now);
}

std::string EPGManager::LookupChannelId(const std::string &tvgId,
                                        const std::string &channelName) const {
  std::shared_lock lock(m_mappingMutex);

  auto lookup = [&](const std::string &key) -> std::string {
    if (key.empty())
      return "";
    auto it = m_manualMapping.find(key);
    if (it != m_manualMapping.end())
      return it->second;
    it = m_favoritesManualMapping.find(key);
    if (it != m_favoritesManualMapping.end())
      return it->second;
    it = m_channelMapping.find(key);
    if (it != m_channelMapping.end())
      return it->second;
    it = m_favoritesMapping.find(key);
    if (it != m_favoritesMapping.end())
      return it->second;
    return "";
  };

  std::string channelId = lookup(tvgId);
  if (channelId.empty() && !channelName.empty()) {
    std::string normalized = NormalizeName(channelName);
    channelId = lookup("name:" + normalized);
  }
  return channelId;
}

// --------------------------------------------------------------------------
// Нормализация
// --------------------------------------------------------------------------
std::string EPGManager::NormalizeName(const std::string &name) const {
  std::string result = ToLower(name);

  // Удаляем возрастные рейтинги
  result = RemoveRatingSuffixes(result);

  // Удаляем суффиксы качества (НО НЕ региональные)
  std::string dummy;
  result = ExtractSuffix(result, m_qualitySuffixes, dummy);

  // Заменяем & на and
  size_t pos = result.find('&');
  while (pos != std::string::npos) {
    result.replace(pos, 1, "and");
    pos = result.find('&', pos + 3);
  }

  // Очистка пунктуации и пробелов
  result = CleanPunctuation(result);
  return result;
}

// --------------------------------------------------------------------------
// Сопоставление (Match)
// --------------------------------------------------------------------------
void EPGManager::RebuildAliasIndex() {
  std::unordered_map<std::string, std::string> newIndex;
  {
    std::lock_guard<std::mutex> cacheLock(m_normalizedCacheMutex);
    for (const auto &epg : m_normalizedCache) {
      std::string key = NormalizeAliasKey(epg.displayName);
      if (!key.empty())
        newIndex[key] = epg.id;
    }
  }
  std::unique_lock lock(m_aliasIndexMutex);
  m_aliasIndex.swap(newIndex);
}

void EPGManager::RebuildNormalizedCache() {
  std::vector<std::pair<std::string, std::string>> channels;
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (!m_db || !m_db->IsOpen())
      return;
    channels = m_db->GetAllChannels();
  }

  std::vector<NormalizedChannel> newCache;
  newCache.reserve(channels.size());

  const size_t total = channels.size();
  const size_t reportEvery = std::max<size_t>(1, total / 20);

  for (size_t i = 0; i < total; ++i) {
    const auto &p = channels[i];
    NormalizedChannel nc;
    nc.id = p.first;
    nc.displayName = p.second;
    NormalizeWithAttributes(p.second, nc);

    // Нормализуем id тем же алгоритмом через временную структуру.
    NormalizedChannel idNorm;
    NormalizeWithAttributes(p.first, idNorm);
    nc.normalizedId = std::move(idNorm.baseName);
    nc.idTokens = std::move(idNorm.tokens);

    // Отсеиваем пустые, чисто цифровые и слишком короткие id.
    if (nc.normalizedId.size() < 3 || !HasAnyLetter(nc.normalizedId)) {
      nc.normalizedId.clear();
      nc.idTokens.clear();
    }

    newCache.push_back(std::move(nc));

    if ((i + 1) % reportEvery == 0 || i + 1 == total) {
      EpgProgressInfo info;
      info.stage = EpgProgressStage::Matching;
      info.percent = total > 0 ? (int)((i + 1) * 100 / total) : 100;
      info.stageText = _U("Preparing EPG index").ToStdString();
      UpdateProgress(info);
    }
  }

  // Прямой индекс EPG-id: точное совпадение строк, без нормализации.
  {
    std::unordered_map<std::string, std::string> newIdIndex;
    newIdIndex.reserve(newCache.size());
    for (const auto &nc : newCache) {
      if (!nc.id.empty() && newIdIndex.find(nc.id) == newIdIndex.end()) {
        newIdIndex.emplace(nc.id, nc.id);
      }
    }
    std::unique_lock lock(m_epgIdIndexMutex);
    m_epgIdIndex.swap(newIdIndex);
  }

  {
    std::lock_guard<std::mutex> cacheLock(m_normalizedCacheMutex);
    m_normalizedCache = std::move(newCache);
  }

  // Перестраиваем индекс алиасов — он зависит от m_normalizedCache.
  // Без этого вызова алиасы не работают: в конструкторе кэш ещё пуст.
  RebuildAliasIndex();
}

EPGManager::MatchResult
EPGManager::FindBestMatch(const Channel &playlistChannel) const {
  MatchResult result;

  const std::string channelName = playlistChannel.getName();

  // ========================================================================
  // ЭТАП 0: Алиас
  // ========================================================================
  MatchResult aliasResult = MatchByAlias(channelName);
  if (!aliasResult.channelId.empty()) {
    return aliasResult;
  }

  // ========================================================================
  // Нормализация имени канала
  // ========================================================================
  NormalizedChannel playlistNorm;
  NormalizeWithAttributes(channelName, playlistNorm);
  std::string tvgId = playlistChannel.getTvgId();
  if (!tvgId.empty()) {
    // Прямой матч: playlist.tvg-id точно равен XMLTV <channel id>.
    std::shared_lock lock(m_epgIdIndexMutex);
    auto it = m_epgIdIndex.find(tvgId);
    if (it != m_epgIdIndex.end()) {
      result.channelId = it->second;
      result.method = "tvg-id-direct";
      result.score = 100;
      result.confidence = "high";
      return result;
    }
  }

  // ========================================================================
  // ЭТАП 2: Точное совпадение baseName (имя ↔ displayName)
  // ========================================================================
  {
    std::lock_guard<std::mutex> cacheLock(m_normalizedCacheMutex);
    for (const auto &epg : m_normalizedCache) {
      if (epg.baseName == playlistNorm.baseName) {
        bool regionOk = true;
        if (!playlistNorm.region.empty() && !epg.region.empty() &&
            playlistNorm.region != epg.region)
          regionOk = false;
        // quality НЕ проверяем – HD и SD считаем одним каналом
        if (regionOk) {
          result.channelId = epg.id;
          result.method = "exact_name";
          result.score = 100;
          result.confidence = "high";
          return result;
        }
      }
    }
  }

  // ========================================================================
  // ЭТАП 2b: Точное совпадение baseName ↔ normalizedId
  // ========================================================================
  {
    std::lock_guard<std::mutex> cacheLock(m_normalizedCacheMutex);
    const NormalizedChannel *singleMatch = nullptr;
    int matchCount = 0;
    for (const auto &epg : m_normalizedCache) {
      if (epg.normalizedId.empty())
        continue;
      if (epg.normalizedId != playlistNorm.baseName)
        continue;
      bool regionOk = true;
      if (!playlistNorm.region.empty() && !epg.region.empty() &&
          playlistNorm.region != epg.region)
        regionOk = false;
      if (!regionOk)
        continue;
      singleMatch = &epg;
      if (++matchCount > 1)
        break;
    }
    if (matchCount == 1) {
      result.channelId = singleMatch->id;
      result.method = "name_to_id";
      result.score = 95;
      result.confidence = "high";
      return result;
    }
    // matchCount == 0 — просто идём дальше.
    // matchCount > 1 — кандидаты попадут в пул на ЭТАПЕ 3 и будут
    // соревноваться через substring/tokens/Jaro.
  }

  // ========================================================================
  // ЭТАП 3: Фильтрация кандидатов по региону/версии (БЕЗ КАЧЕСТВА)
  // ========================================================================
  struct Candidate {
    std::string id;
    std::string baseName;
    std::vector<std::string> tokens;
    std::string normalizedId;
    std::vector<std::string> idTokens;
    std::string region, quality;
    int score = 0;
    double ratio = 0.0;
    bool fromId = false; // true, если победившее сравнение шло против id
  };
  std::vector<Candidate> candidates;

  {
    std::lock_guard<std::mutex> cacheLock(m_normalizedCacheMutex);
    for (const auto &epg : m_normalizedCache) {
      bool regionOk = true;
      if (!playlistNorm.region.empty() && !epg.region.empty() &&
          playlistNorm.region != epg.region)
        regionOk = false;
      // quality НЕ проверяем
      if (regionOk) {
        Candidate cand;
        cand.id = epg.id;
        cand.baseName = epg.baseName;
        cand.tokens = epg.tokens;
        cand.normalizedId = epg.normalizedId;
        cand.idTokens = epg.idTokens;
        cand.region = epg.region;
        cand.quality = epg.quality;
        candidates.push_back(std::move(cand));
      }
    }
  }

  if (candidates.empty()) {
    return result;
  }

  // ========================================================================
  // ЭТАП 4: Substring (сравниваем и с baseName, и с normalizedId)
  // ========================================================================
  auto trySubstring = [&](const std::string &candName) -> bool {
    if (candName.empty())
      return false;
    const std::string &shortName =
        (playlistNorm.baseName.length() <= candName.length())
            ? playlistNorm.baseName
            : candName;
    const std::string &longName =
        (playlistNorm.baseName.length() > candName.length())
            ? playlistNorm.baseName
            : candName;
    if (shortName.length() < static_cast<size_t>(m_substringMinLen))
      return false;
    if (longName.find(shortName) == std::string::npos)
      return false;
    for (const auto &sw : m_stopwords) {
      if (shortName == sw)
        return false;
    }
    return true;
  };

  for (auto &cand : candidates) {
    bool nameSub = trySubstring(cand.baseName);
    bool idSub = trySubstring(cand.normalizedId);
    if (nameSub || idSub) {
      cand.score = 75;
      cand.fromId = idSub && !nameSub;
    }
  }

  // ========================================================================
  // ЭТАП 5: Token-sort (сравниваем и с tokens, и с idTokens)
  // ========================================================================
  auto computeTokenRatio = [&](const std::vector<std::string> &t2) -> double {
    const auto &t1 = playlistNorm.tokens;
    if (t1.empty() || t2.empty())
      return 0.0;

    std::unordered_set<std::string> set1(t1.begin(), t1.end());
    std::unordered_set<std::string> set2(t2.begin(), t2.end());
    size_t inter = 0;
    for (const auto &t : set1) {
      if (set2.find(t) != set2.end())
        inter++;
    }
    size_t uni = set1.size() + set2.size() - inter;
    double r = (uni > 0) ? static_cast<double>(inter) / uni : 0.0;

    // Строгое подмножество — как в оригинале.
    if (set1 != set2 && inter == std::min(set1.size(), set2.size()))
      r = 0.0;

    return r;
  };

  for (auto &cand : candidates) {
    double r1 = computeTokenRatio(cand.tokens);
    double r2 = computeTokenRatio(cand.idTokens);
    bool fromId = (r2 > r1);
    cand.ratio = std::max(r1, r2);

    if (cand.ratio >= m_tokenHigh) {
      cand.score = 85;
      cand.fromId = fromId;
    } else if (cand.ratio >= m_tokenLow) {
      cand.score = 65;
      cand.fromId = fromId;
    } else {
      cand.score = 0;
    }
  }

  // ========================================================================
  // ЭТАП 6: Jaro-Winkler (max из имени и id) + бонусы
  // ========================================================================
  for (auto &cand : candidates) {
    if (cand.score == 0)
      continue;
    if (cand.score == 85) {
      // уже высокий, можно добавить бонусы позже
    } else {
      double jaro1 = ComputeJaroWinkler(playlistNorm.baseName, cand.baseName);
      double jaro2 =
          cand.normalizedId.empty()
              ? 0.0
              : ComputeJaroWinkler(playlistNorm.baseName, cand.normalizedId);
      double jaro = std::max(jaro1, jaro2);

      // Флаг обновляем только при строгом преимуществе одной стороны,
      // чтобы не сбить результат token-этапа при равенстве.
      if (jaro2 > jaro1)
        cand.fromId = true;
      else if (jaro1 > jaro2)
        cand.fromId = false;

      if (jaro >= m_jaroHigh)
        cand.score += 5;
      else if (jaro >= m_jaroMedium)
        cand.score += 3;
      else if (jaro < m_jaroLow)
        cand.score -= 5;
      if (cand.score > 100)
        cand.score = 100;
      if (cand.score < 0)
        cand.score = 0;
    }

    if (cand.score > 0) {
      // Бонус за совпадение качества (НЕ отсеивает)
      if (!playlistNorm.quality.empty() && !cand.quality.empty() &&
          playlistNorm.quality == cand.quality)
        cand.score += 2;
      if (!playlistNorm.region.empty() && !cand.region.empty() &&
          playlistNorm.region == cand.region)
        cand.score += 2;
      if (cand.score > 100)
        cand.score = 100;
    }
  }

  // ========================================================================
  // ЭТАП 7: Выбор лучшего кандидата
  // ========================================================================
  Candidate *best = nullptr;
  int bestScore = m_minMatchScore - 1;
  for (auto &cand : candidates) {
    if (cand.score > bestScore) {
      bestScore = cand.score;
      best = &cand;
    }
  }

  if (best && bestScore >= m_minMatchScore) {
    result.channelId = best->id;
    if (best->fromId) {
      result.method = "name_to_id";
    } else if (best->score >= 85) {
      result.method = "tokens";
    } else if (best->score >= 70) {
      result.method = "jaro";
    } else {
      result.method = "substring";
    }
    result.score = bestScore;
    if (bestScore >= 85)
      result.confidence = "high";
    else if (bestScore >= 70)
      result.confidence = "medium";
    else if (bestScore >= 60)
      result.confidence = "low";
    else
      result.confidence = "none";
    return result;
  }

  return result;
}

std::vector<std::pair<std::string, std::string>>
EPGManager::GetAllEpgChannels() const {
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return {};
  return m_db->GetAllChannels();
}

// --------------------------------------------------------------------------
// Матчинг
// --------------------------------------------------------------------------
void EPGManager::MatchChannels(const std::vector<Channel> &playlistChannels,
                               const std::string &playlistId,
                               MatchCallback callback) {
  MatchingSession session(m_activeMatchings, this);

  // Сразу уведомляем UI — иначе RebuildNormalizedCache может занять
  // время, а панель всё это время будет «мёртвой» (индикатор не
  // запустится, кнопки не заблокируются).
  {
    EpgProgressInfo info;
    info.stage = EpgProgressStage::Matching;
    info.percent = 0;
    info.stageText = _U("Preparing EPG index").ToStdString();
    UpdateProgress(info);
  }

  if (m_cancelMatching.exchange(false)) {
    LOG_DEBUG("MatchChannels cancelled");
    UpdateMatchProgress(false, 0, 0, 0, true);
    return;
  }

  RebuildNormalizedCache();

  if (m_normalizedCache.empty()) {
    LOG_DEBUG("MatchChannels: normalized cache is empty, finishing early");
    if (callback) {
      SafeCallAfter([callback]() { callback(0, 0, 0, true); });
    }
    UpdateMatchProgress(false, 0, 0, 0, true);
    return;
  }

  int total = static_cast<int>(playlistChannels.size());
  if (total == 0) {
    LOG_DEBUG("MatchChannels: no channels to match");
    if (callback) {
      SafeCallAfter([callback]() { callback(0, 0, 0, true); });
    }
    UpdateMatchProgress(false, 0, 0, 0, true);
    return;
  }

  int threads = m_matchThreads;
  if (threads <= 0)
    threads = 4;
  if (total < 200)
    threads = std::min(threads, 2);
  else if (total < 1000)
    threads = std::min(threads, 4);

  int batchSize = std::max(1, total / threads);
  if (batchSize < 10)
    batchSize = 10;

  // Загружаем существующие ручные маппинги для этого плейлиста из БД.
  // Их нужно: (а) пропустить при матчинге, (б) вернуть в
  // SavePlaylistMapping — иначе Save снесёт их своим DELETE.
  std::unordered_map<std::string, std::string> manualMapping;
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (m_db && m_db->IsOpen()) {
      std::unordered_map<std::string, std::string> dummyAuto;
      size_t cc = 0;
      std::string chash, ehash;
      m_db->LoadPlaylistMapping(playlistId, dummyAuto, manualMapping, cc, chash,
                                ehash);
    }
  }
  LOG_DEBUG("MatchChannels: loaded %zu manual mappings for playlist '%s'",
            manualMapping.size(), playlistId.c_str());

  std::vector<std::vector<Channel>> batches;
  batches.reserve(threads);
  for (int i = 0; i < total; i += batchSize) {
    int end = std::min(i + batchSize, total);
    batches.emplace_back(playlistChannels.begin() + i,
                         playlistChannels.begin() + end);
  }

  std::vector<std::future<std::unordered_map<std::string, std::string>>>
      futures;
  futures.reserve(batches.size());

  std::atomic<int> processed{0};
  std::atomic<int> totalMatched{0};
  int reportInterval = std::max(1, std::min(50, total / 20));

  // Начало матчинга
  UpdateMatchProgress(false, 0, 0, total, false);

  for (const auto &batch : batches) {
    futures.push_back(
        std::async(std::launch::async, [this, batch, &processed, &totalMatched,
                                        &manualMapping, reportInterval, total,
                                        callback]() {
          std::unordered_map<std::string, std::string> localMapping;
          localMapping.reserve(batch.size());

          for (const auto &ch : batch) {
            if (m_cancelMatching) {
              SafeCallAfter([this]() {
                UpdateProgress({EpgProgressStage::Cancelled, 0,
                                _U("Cancelled").ToStdString()});
              });
              break;
            }

            if (m_cancelMatching)
              break;

            std::string key = ch.getTvgId();
            if (key.empty())
              key = "name:" + NormalizeName(ch.getName());

            // Ручной маппинг — не трогаем, сохранится как есть.
            bool isManual = (manualMapping.find(key) != manualMapping.end());
            if (!isManual) {
              MatchResult match = FindBestMatch(ch);
              if (!match.channelId.empty()) {
                localMapping[key] = match.channelId;
                totalMatched++;
              }
            }

            int current = processed.fetch_add(1) + 1;
            if (current % reportInterval == 0 || current == total) {
              int matchedSnapshot = totalMatched.load();
              SafeCallAfter([this, current, matchedSnapshot, total]() {
                UpdateMatchProgress(false, current, matchedSnapshot, total,
                                    false);
              });
              if (callback) {
                SafeCallAfter([callback, current, total]() {
                  callback(0, total, current, true);
                });
              }
            }
          }
          return localMapping;
        }));
  }

  std::unordered_map<std::string, std::string> newMapping;
  size_t matchedCount = 0;

  for (auto &fut : futures) {
    try {
      auto localMap = fut.get();
      for (const auto &[key, epgId] : localMap) {
        newMapping[key] = epgId;
        matchedCount++;
      }
    } catch (const std::exception &e) {
      LOG_ERROR("MatchChannels: exception in async task: %s", e.what());
    }
  }

  std::string channelHash = ComputePlaylistHash(playlistChannels);
  const std::string epgHashSnapshot = GetEpgChannelsHash();
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (!m_db->SavePlaylistMapping(playlistId, newMapping, manualMapping,
                                   playlistChannels.size(), channelHash,
                                   epgHashSnapshot)) {
      LOG_ERROR("Failed to save playlist mapping to DB");
      return;
    }
  }
  {
    std::unique_lock lock(m_mappingMutex);
    m_channelMapping = newMapping;
    m_manualMapping = manualMapping;
  }

  LOG_INFO("EPGManager: Matched %zu/%d channels (parallel)", matchedCount,
           total);

  if (callback) {
    SafeCallAfter([callback, matchedCount, total]() {
      callback(static_cast<int>(matchedCount), total, total, true);
    });
  }

  // Завершение матчинга
  UpdateMatchProgress(false, total, static_cast<int>(matchedCount), total,
                      true);
}

void EPGManager::MatchChannelsAsync(
    const std::vector<Channel> &playlistChannels, const std::string &playlistId,
    MatchCallback callback) {
  m_cancelMatching = false;
  m_matchFuture = std::async(
      std::launch::async, [this, playlistChannels, playlistId, callback]() {
        if (m_cancelMatching) {
          LOG_DEBUG("MatchChannelsAsync: cancelled before start");
          return;
        }
        bool success = true;
        try {
          // Pass callback to MatchChannels (it will report progress)
          this->MatchChannels(playlistChannels, playlistId, callback);
        } catch (...) {
          success = false;
          LOG_ERROR("MatchChannelsAsync: exception in MatchChannels");
        }
        // Final callback with success flag
        if (callback && !m_cancelMatching) {
          int matched, total;
          {
            std::shared_lock lock(m_mappingMutex);
            matched = static_cast<int>(m_channelMapping.size());
          }
          total = static_cast<int>(playlistChannels.size());
          SafeCallAfter([callback, matched, total, success]() {
            callback(matched, total, total,
                     success); // progress = total means finished
          });
        }
      });
}

void EPGManager::ReMatchCurrentPlaylist() {
  // 1) Матчинг текущего загруженного плейлиста (если есть)
  if (m_currentPlaylistId.empty()) {
    LOG_DEBUG(
        "EPGManager::ReMatchCurrentPlaylist: no current playlist, skipping");
  } else {
    if (!m_playlistManager) {
      LOG_ERROR("EPGManager::ReMatchCurrentPlaylist: PlaylistManager is null");
    } else {
      auto *pl = m_playlistManager->findByUniqueId(m_currentPlaylistId);
      if (!pl) {
        LOG_ERROR("EPGManager::ReMatchCurrentPlaylist: playlist not found: %s",
                  m_currentPlaylistId.c_str());
      } else {
        const auto &channels = pl->getChannels();
        if (channels.empty()) {
          LOG_DEBUG("EPGManager::ReMatchCurrentPlaylist: no channels in "
                    "playlist, skipping");
        } else {
          LOG_DEBUG("ReMatchCurrentPlaylist: matching current playlist '%s'",
                    pl->getTitle().c_str());
          CancelMatching(); // отменяем предыдущий матчинг плейлиста
          MatchChannelsAsync(channels, m_currentPlaylistId, nullptr);
        }
      }
    }
  }

  // 2) Принудительный матчинг избранного (всегда, игнорируя хэш)
  LOG_DEBUG("ReMatchCurrentPlaylist: forcing favorites rematch");
  MatchFavoritesAsync(true);
}

std::string EPGManager::GetEpgName(const std::string &epgId) const {
  std::lock_guard<std::mutex> lock(m_epgNameCacheMutex);
  auto it = m_epgNameCache.find(epgId);
  if (it != m_epgNameCache.end())
    return it->second;

  return "";
}

void EPGManager::SetEpgChannelsHash(const std::string &hash) {
  std::lock_guard<std::mutex> lock(m_epgHashMutex);
  m_epgChannelsHash = hash;
}

std::string EPGManager::GetEpgChannelsHash() const {
  std::lock_guard<std::mutex> lock(m_epgHashMutex);
  return m_epgChannelsHash;
}

// Обновляет кэш имён EPG-каналов из БД
void EPGManager::UpdateEpgNameCache() {
  std::vector<std::pair<std::string, std::string>> channels;
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (!m_db || !m_db->IsOpen())
      return;
    channels = m_db->GetAllChannels();
  }

  std::lock_guard<std::mutex> lock(m_epgNameCacheMutex);
  m_epgNameCache.clear();
  for (const auto &pair : channels) {
    m_epgNameCache[pair.first] = pair.second;
  }
  LOG_DEBUG("EPGManager: Updated EPG name cache with %zu channels",
            m_epgNameCache.size());
}

// --------------------------------------------------------------------------
// Управление mapping по плейлистам
// --------------------------------------------------------------------------
bool EPGManager::LoadMappingForPlaylist(const std::string &playlistId,
                                        const std::vector<Channel> &channels) {
  // выйти из-под m_dbMutex до вызова IncrementalRemap
  bool needRemap = false;
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (!m_db || !m_db->IsOpen())
      return false;

    std::unordered_map<std::string, std::string> mapping;
    std::unordered_map<std::string, std::string> manualMapping;
    size_t channelCount = 0;
    std::string channelHash, epgHashAtMatch;

    bool metaOk =
        m_db->LoadPlaylistMapping(playlistId, mapping, manualMapping,
                                  channelCount, channelHash, epgHashAtMatch);
    bool hasData = !mapping.empty() || !manualMapping.empty();
    const bool isFavorites = (playlistId == FAVORITES_PLAYLIST_ID);

    if (!metaOk && !hasData) {
      std::unique_lock lock(m_mappingMutex);
      if (isFavorites) {
        m_favoritesMapping.clear();
        m_favoritesManualMapping.clear();
      } else {
        m_channelMapping.clear();
        m_manualMapping.clear();
        m_mappingStale = true;
      }
      return false;
    }

    if (isFavorites) {
      std::unique_lock lock(m_mappingMutex);
      m_favoritesMapping = mapping;
      m_favoritesManualMapping = manualMapping;
      return true;
    }

    std::string currentHash = ComputePlaylistHash(channels);
    bool hashMatch = (currentHash == channelHash);
    bool countMatch = (channelCount == channels.size());

    if (!hashMatch || !countMatch) {
      std::unique_lock lock(m_mappingMutex);
      m_channelMapping = mapping;
      m_manualMapping = manualMapping;
      m_mappingStale = true;
      needRemap = true;
    } else {
      std::unique_lock lock(m_mappingMutex);
      m_channelMapping = mapping;
      m_manualMapping = manualMapping;
      m_mappingStale = false;
      m_currentPlaylistId = playlistId;
    }
  } // dbLock отпущен

  if (needRemap) {
    // IncrementalRemap.wait() безопасен: m_dbMutex НЕ удерживается,
    // фоновый MatchChannels может взять его и завершиться.
    IncrementalRemap(channels, playlistId);
  }
  return true;
}

void EPGManager::InvalidatePlaylistMapping(const std::string &playlistId) {
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (m_db && m_db->IsOpen()) {
      m_db->DeletePlaylistMapping(playlistId);
    }
  }
  if (m_currentPlaylistId == playlistId) {
    std::unique_lock lock(m_mappingMutex);
    m_channelMapping.clear();
    m_manualMapping.clear();
  }
}

// --------------------------------------------------------------------------
// Ручные маппинги
// --------------------------------------------------------------------------
void EPGManager::SetManualMapping(const std::string &playlistId,
                                  const std::string &tvgId,
                                  const std::string &epgId,
                                  const std::string &channelName) {
  if (playlistId.empty() || epgId.empty()) {
    LOG_WARN("EPGManager::SetManualMapping: empty playlistId or epgId");
    return;
  }
  std::string key;
  if (!tvgId.empty()) {
    key = tvgId;
  } else if (!channelName.empty()) {
    key = "name:" + NormalizeName(channelName);
  } else {
    LOG_WARN(
        "EPGManager::SetManualMapping: both tvgId and channelName are empty");
    return;
  }

  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen()) {
    LOG_ERROR("EPGManager::SetManualMapping: database not open");
    return;
  }

  m_db->DeleteMappingEntry(playlistId, key);

  if (m_db->UpdateManualMapping(playlistId, key, epgId)) {
    std::unique_lock lock(m_mappingMutex);
    m_manualMapping[key] = epgId;
    auto it = m_channelMapping.find(key);
    if (it != m_channelMapping.end())
      m_channelMapping.erase(it);
    LOG_DEBUG("Manual mapping set: playlist '%s', key '%s' -> epgId '%s'",
              playlistId.c_str(), key.c_str(), epgId.c_str());
  } else {
    LOG_ERROR("Failed to set manual mapping");
  }
}

void EPGManager::RemoveChannelMapping(const std::string &playlistId,
                                      const Channel &ch) {
  if (playlistId.empty()) {
    LOG_WARN("EPGManager::RemoveChannelMapping: playlistId is empty");
    return;
  }

  std::string tvgId = ch.getTvgId();
  std::string nameKey = "name:" + NormalizeName(ch.getName());

  // Удаляем по tvg-id (если есть)
  if (!tvgId.empty()) {
    RemoveMappingEntry(playlistId, tvgId);
  }

  // Удаляем по имени (если ключ отличается от tvgId)
  if (!nameKey.empty() && (tvgId.empty() || nameKey != tvgId)) {
    RemoveMappingEntry(playlistId, nameKey);
  }

  LOG_DEBUG("EPGManager::RemoveChannelMapping: removed mappings for channel "
            "'%s' in playlist '%s'",
            ch.getName().c_str(), playlistId.c_str());
}

// --------------------------------------------------------------------------
// Вспомогательные
// --------------------------------------------------------------------------
std::string
EPGManager::ComputePlaylistHash(const std::vector<Channel> &channels) const {
  std::vector<Channel> sorted = channels;
  std::sort(sorted.begin(), sorted.end(),
            [](const Channel &a, const Channel &b) {
              int cmp = a.getName().compare(b.getName());
              if (cmp != 0)
                return cmp < 0;
              return a.getUrl() < b.getUrl();
            });
  std::string concatenated;
  for (const auto &ch : sorted) {
    concatenated += ch.getUrl() + "|" + ch.getName() + "|";
  }
  return stable_hash(concatenated);
}

// --------------------------------------------------------------------------
// Региональные суффиксы
// --------------------------------------------------------------------------
void EPGManager::InitializeDefaultRegionalSuffixes() {
  m_regionalSuffixes = {
      "(us)", "(uk)", "(ca)", "(au)", "(nz)", "(ie)", "us",   "uk",   "ca",
      "au",   "nz",   "ie",   "(de)", "(fr)", "(es)", "(it)", "(pt)", "(nl)",
      "(be)", "de",   "fr",   "es",   "it",   "pt",   "nl",   "be",   "(ru)",
      "(ua)", "(by)", "(kz)", "ru",   "ua",   "by",   "kz",   "(jp)", "(kr)",
      "(cn)", "(tw)", "(hk)", "jp",   "kr",   "cn",   "tw",   "hk"};
}

void EPGManager::LoadMatchingRules() {
  // Дефолты
  m_qualitySuffixes = {"hd",   "fhd",  "sd",   "4k",      "uhd",     "1080p",
                       "576p", "480p", "720p", "full hd", "ultra hd"};
  m_stopwords = {"tv",
                 "тв",
                 "канал",
                 "телеканал",
                 "channel",
                 "television",
                 "телекомпания",
                 "live",
                 "online",
                 "трансляция",
                 "broadcast",
                 "streaming",
                 "прямая трансляция",
                 "not 247",
                 "geoblocked"};
  m_tokenHigh = 0.7;
  m_tokenLow = 0.5;
  m_jaroHigh = 0.9;
  m_jaroMedium = 0.85;
  m_jaroLow = 0.8;
  m_substringMinLen = 4;

  wxString jsonPath;
  if (m_configManager) {
    wxString configDir = m_configManager->getConfigDirectory();
    if (!configDir.IsEmpty()) {
      wxFileName fn(configDir, "matching_rules.json");
      if (fn.FileExists())
        jsonPath = fn.GetFullPath();
    }
  }
  wxString jsonContent;
  if (!jsonPath.IsEmpty()) {
    wxFile file(jsonPath);
    if (file.IsOpened() && file.ReadAll(&jsonContent)) {
      rapidjson::Document doc;
      doc.Parse(jsonContent.ToUTF8().data());
      if (!doc.HasParseError() && doc.IsObject()) {
        auto loadArray = [&](const char *key,
                             std::vector<std::string> &target) {
          if (doc.HasMember(key) && doc[key].IsArray()) {
            target.clear();
            for (const auto &val : doc[key].GetArray()) {
              if (val.IsString())
                target.push_back(val.GetString());
            }
          }
        };
        loadArray("regional_suffixes", m_regionalSuffixes);
        loadArray("quality_suffixes", m_qualitySuffixes);
        loadArray("stopwords", m_stopwords);

        if (doc.HasMember("token_high") && doc["token_high"].IsNumber())
          m_tokenHigh = doc["token_high"].GetDouble();
        if (doc.HasMember("token_low") && doc["token_low"].IsNumber())
          m_tokenLow = doc["token_low"].GetDouble();
        if (doc.HasMember("jaro_high") && doc["jaro_high"].IsNumber())
          m_jaroHigh = doc["jaro_high"].GetDouble();
        if (doc.HasMember("jaro_medium") && doc["jaro_medium"].IsNumber())
          m_jaroMedium = doc["jaro_medium"].GetDouble();
        if (doc.HasMember("jaro_low") && doc["jaro_low"].IsNumber())
          m_jaroLow = doc["jaro_low"].GetDouble();
        if (doc.HasMember("substring_min_len") &&
            doc["substring_min_len"].IsInt())
          m_substringMinLen = doc["substring_min_len"].GetInt();
      }
    }
  }
  LOG_DEBUG("EPGManager: Loaded matching rules (quality=%zu, stopwords=%zu)",
            m_qualitySuffixes.size(), m_stopwords.size());
}

void EPGManager::LoadChannelAliases() {
  m_channelAliases.clear();
  wxString jsonPath;
  if (m_configManager) {
    wxString configDir = m_configManager->getConfigDirectory();
    if (!configDir.IsEmpty()) {
      wxFileName fn(configDir, "channel_aliases.json");
      if (fn.FileExists())
        jsonPath = fn.GetFullPath();
    }
  }
  wxString jsonContent;
  if (!jsonPath.IsEmpty()) {
    wxFile file(jsonPath);
    if (file.IsOpened() && file.ReadAll(&jsonContent)) {
      rapidjson::Document doc;
      doc.Parse(jsonContent.ToUTF8().data());
      if (!doc.HasParseError() && doc.IsObject()) {
        for (auto it = doc.MemberBegin(); it != doc.MemberEnd(); ++it) {
          if (!it->value.IsString())
            continue;
          std::string key = it->name.GetString();
          if (key == "comment")
            continue; // служебное поле, не алиас
          std::string value = it->value.GetString();
          std::string normKey = NormalizeAliasKey(key);
          if (!normKey.empty())
            m_channelAliases[normKey] = value;
        }
      }
    }
  }
  LOG_DEBUG("EPGManager: Loaded %zu channel aliases", m_channelAliases.size());
}

void EPGManager::NormalizeWithAttributes(const std::string &rawName,
                                         NormalizedChannel &out) const {
  out.baseName.clear();
  out.region.clear();
  out.quality.clear();
  out.tokens.clear();

  std::string name = ToLower(rawName);
  name = RemoveRatingSuffixes(name);
  name = CleanPunctuation(name);

  // Суффиксы (регион/качество) снимаем ДО стоп-слов. Иначе
  // "Матч ТВ HD" и "Матч ТВ" дадут разные baseName.
  //
  // Идём циклом: region → quality → region → … — потому что
  // порядок суффиксов в разных источниках разный:
  //   "Discovery Russia HD" — region в середине, quality в конце;
  //   "Discovery HD Russia" — quality в середине, region в конце.
  // Цикл покрывает оба порядка, не меняя их местами.
  while (true) {
    std::string tmp;
    std::string before = name;

    // region — одиночный (снять одну региональную метку)
    name = ExtractSuffix(name, m_regionalSuffixes, tmp, false);
    if (name != before) {
      if (out.region.empty())
        out.region = tmp;
      continue;
    }

    // quality — loop (снять все подряд: "HD 1080p 4K")
    name = ExtractSuffix(name, m_qualitySuffixes, tmp, true);
    if (name != before) {
      if (out.quality.empty())
        out.quality = tmp;
      continue;
    }

    break;
  }
  name = CleanPunctuation(name);

  // Хвостовые стоп-слова удаляем в самом конце — тогда " тв"/" tv"/
  // " channel" действительно оказываются в хвосте и корректно снимаются.
  name = RemoveStopwords(name);
  name = CleanPunctuation(name);
  out.baseName = name;

  // Токены (без стоп‑слов) — без изменений
  std::istringstream iss(name);
  std::string token;
  while (iss >> token) {
    bool isStop = false;
    for (const auto &sw : m_stopwords) {
      if (token == sw) {
        isStop = true;
        break;
      }
    }
    if (!isStop && !token.empty())
      out.tokens.push_back(token);
  }
}

double EPGManager::ComputeJaroWinkler(const std::string &s1,
                                      const std::string &s2) const {
  if (s1.empty() && s2.empty())
    return 1.0;
  if (s1.empty() || s2.empty())
    return 0.0;

  size_t len1 = s1.size(), len2 = s2.size();
  int matchWindow = std::max(0, static_cast<int>(std::max(len1, len2) / 2) - 1);
  std::vector<bool> matches1(len1, false), matches2(len2, false);
  int matches = 0;
  for (size_t i = 0; i < len1; ++i) {
    int start = std::max(0, static_cast<int>(i) - matchWindow);
    int end =
        std::min(static_cast<int>(len2), static_cast<int>(i) + matchWindow + 1);
    for (int j = start; j < end; ++j) {
      if (matches2[j])
        continue;
      if (s1[i] == s2[j]) {
        matches1[i] = true;
        matches2[j] = true;
        matches++;
        break;
      }
    }
  }
  if (matches == 0)
    return 0.0;
  int transpositions = 0;
  int k = 0;
  for (size_t i = 0; i < len1; ++i) {
    if (!matches1[i])
      continue;
    while (!matches2[k])
      k++;
    if (s1[i] != s2[k])
      transpositions++;
    k++;
  }
  const int halfTranspositions = transpositions / 2;
  double jaro = (static_cast<double>(matches) / len1 +
                 static_cast<double>(matches) / len2 +
                 static_cast<double>(matches - halfTranspositions) / matches) /
                3.0;

  int prefix = 0;
  int maxPrefix = std::min(4, static_cast<int>(std::min(len1, len2)));
  for (int i = 0; i < maxPrefix; ++i) {
    if (s1[i] == s2[i])
      prefix++;
    else
      break;
  }
  return jaro + (prefix * 0.1 * (1.0 - jaro));
}

// --------------------------------------------------------------------------
// Источники EPG (config)
// --------------------------------------------------------------------------
void EPGManager::LoadSourcesFromConfig() {
  if (!m_configManager) {
    LOG_ERROR("EPGManager: ConfigManager is null");
    return;
  }
  std::string sourcesJson = m_configManager->getSetting("epg_sources", "[]");
  rapidjson::Document doc;
  if (doc.Parse(sourcesJson.c_str()).HasParseError()) {
    LOG_ERROR("EPGManager: Failed to parse epg_sources JSON");
    return;
  }
  if (!doc.IsArray()) {
    LOG_ERROR("EPGManager: epg_sources is not an array");
    return;
  }
  m_sources.clear();
  for (const auto &item : doc.GetArray()) {
    EpgSource src;
    if (item.HasMember("url") && item["url"].IsString()) {
      src.url = item["url"].GetString();
    }
    if (item.HasMember("name") && item["name"].IsString()) {
      src.name = item["name"].GetString();
    }
    if (item.HasMember("lastUpdate")) {
      const auto &lu = item["lastUpdate"];
      if (lu.IsInt64())
        src.lastUpdate = lu.GetInt64();
      else if (lu.IsInt())
        src.lastUpdate = lu.GetInt();
      else if (lu.IsUint())
        src.lastUpdate = static_cast<time_t>(lu.GetUint());
      else if (lu.IsUint64())
        src.lastUpdate = static_cast<time_t>(lu.GetUint64());
      else if (lu.IsString()) {
        try {
          src.lastUpdate = static_cast<time_t>(std::stoll(lu.GetString()));
        } catch (...) {
        }
      }
    }
    if (item.HasMember("autoUpdate") && item["autoUpdate"].IsBool()) {
      src.autoUpdate = item["autoUpdate"].GetBool();
    } else {
      src.autoUpdate = true;
    }
    if (item.HasMember("autoCreated") && item["autoCreated"].IsBool()) {
      src.autoCreated = item["autoCreated"].GetBool();
    }
    if (item.HasMember("ownerPlaylistIds") &&
        item["ownerPlaylistIds"].IsArray()) {
      for (const auto &v : item["ownerPlaylistIds"].GetArray()) {
        if (v.IsString())
          src.ownerPlaylistIds.emplace_back(v.GetString());
      }
    }
    m_sources.push_back(std::move(src));
  }
}

void EPGManager::SaveSourcesToConfig() const {
  // m_mutex защищает m_sources от гонки с SetSources / GetSources.
  // Рекурсивный — безопасно, если вызывается из SetSources (уже под lock).
  std::lock_guard<std::recursive_mutex> lock(m_mutex);
  if (!m_configManager) {
    LOG_ERROR("EPGManager: ConfigManager is null");
    return;
  }
  rapidjson::Document doc;
  doc.SetArray();
  auto &allocator = doc.GetAllocator();
  for (const auto &src : m_sources) {
    rapidjson::Value obj(rapidjson::kObjectType);
    obj.AddMember("url", rapidjson::Value(src.url.c_str(), allocator),
                  allocator);
    obj.AddMember("name", rapidjson::Value(src.name.c_str(), allocator),
                  allocator);
    obj.AddMember("lastUpdate", static_cast<int64_t>(src.lastUpdate),
                  allocator);
    obj.AddMember("autoUpdate", src.autoUpdate, allocator);
    obj.AddMember("autoCreated", src.autoCreated, allocator);

    rapidjson::Value ownersArr(rapidjson::kArrayType);
    for (const auto &id : src.ownerPlaylistIds) {
      ownersArr.PushBack(rapidjson::Value(id.c_str(), allocator), allocator);
    }
    obj.AddMember("ownerPlaylistIds", ownersArr, allocator);

    doc.PushBack(obj, allocator);
  }
  rapidjson::StringBuffer buffer;
  rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
  doc.Accept(writer);
  m_configManager->setSetting("epg_sources", buffer.GetString());
  m_configManager->saveSettings();
}

void EPGManager::SetSources(const std::vector<EpgSource> &sources) {
  std::lock_guard<std::recursive_mutex> lock(m_mutex);
  m_sources = sources;
  SaveSourcesToConfig();
}

std::vector<EpgSource> EPGManager::GetSources() const {
  std::lock_guard<std::recursive_mutex> lock(m_mutex);
  return m_sources;
}

// --------------------------------------------------------------------------
// DeleteCache
// --------------------------------------------------------------------------
bool EPGManager::DeleteCache() {
  {
    std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
    if (m_db && m_db->IsOpen()) {
      m_db->Close();
      m_db.reset();
    }
  }

  if (m_dbPath.empty()) {
    LOG_ERROR("EPGManager: DeleteCache called but dbPath is empty");
    return false;
  }

  // Удаляем файл БД
  std::error_code rmEc;
  std::filesystem::remove(ToFsPath(m_dbPath), rmEc);
  if (rmEc && rmEc != std::errc::no_such_file_or_directory) {
    LOG_ERROR("EPGManager: Failed to remove database file: %s (%s)",
              m_dbPath.c_str(), rmEc.message().c_str());
    return false;
  }

  // Создаём новую БД.
  m_db = std::make_unique<EPGDatabase>();
  if (!m_db->Open(wxString::FromUTF8(m_dbPath.c_str()))) {
    LOG_ERROR("EPGManager: Failed to reopen database after deletion");
    m_db.reset();
    return false;
  }

  // Сброс хэша избранного
  {
    std::lock_guard<std::mutex> hashLock(m_favoritesHashMutex);
    m_lastFavoritesEpgHash.clear();
    SaveFavoritesEpgHashToDB("");
  }

  // Восстанавливаем состояние
  SetEpgChannelsHash(m_db->GetEpgChannelsHash());
  m_loaded = false;
  UpdateEpgNameCache();

  LOG_DEBUG("EPGManager: Cache deleted and new database created");
  return true;
}

// --------------------------------------------------------------------------
// Автообновление (таймер)
// --------------------------------------------------------------------------
void EPGManager::StartAutoUpdate() {
  if (!m_autoUpdateTimer)
    return;
  if (m_autoUpdateTimer->IsRunning())
    return;

  // Immediate check при старте — важно после долгого перерыва.
  // CallAfter гарантирует, что UI уже показан (Application::OnInit →
  // mf->Show(true) → start() → StartAutoUpdate).
  SafeCallAfter([this]() { TriggerAutoUpdateNow(); });

  // Periodic tick: 30 минут. Реальное решение «пора ли» принимает
  // OnAutoUpdateTimer по EpgSource::lastUpdate.
  const int tickMs = 30 * 60 * 1000;
  m_autoUpdateTimer->Start(tickMs, wxTIMER_CONTINUOUS);
  LOG_DEBUG("EPGManager: Auto-update timer started (interval=%d h, "
            "tick=30 min)",
            m_updateIntervalHours);
}

void EPGManager::StopAutoUpdate() {
  if (m_autoUpdateTimer && m_autoUpdateTimer->IsRunning()) {
    m_autoUpdateTimer->Stop();
    LOG_DEBUG("EPGManager: Auto-update stopped");
  }
}

void EPGManager::RestartAutoUpdate() {
  StopAutoUpdate();
  StartAutoUpdate();
}

void EPGManager::TriggerAutoUpdateNow() {
  LOG_DEBUG("Auto-update tick: checking due sources");
  UpdateSourcesDue(false);
}

void EPGManager::OnAutoUpdateTimer(wxTimerEvent &) { TriggerAutoUpdateNow(); }

// --------------------------------------------------------------------------
// Обработчики колбэков и статус
// --------------------------------------------------------------------------
std::string EPGManager::getLastError() const {
  std::lock_guard<std::mutex> lock(m_lastErrorMutex);
  return m_lastError;
}

void EPGManager::setLastError(const std::string &msg) const {
  std::lock_guard<std::mutex> lock(m_lastErrorMutex);
  m_lastError = msg;
}

bool EPGManager::HasMapping() const {
  std::shared_lock lock(m_mappingMutex);
  return !m_channelMapping.empty() || !m_manualMapping.empty() ||
         !m_favoritesMapping.empty() || !m_favoritesManualMapping.empty();
}

// --------------------------------------------------------------------------
// Настройки
// --------------------------------------------------------------------------
void EPGManager::SetAutoUpdateAllSources(bool enabled) {
  m_autoUpdateAllSources = enabled;
  if (m_configManager) {
    m_configManager->setSetting("epg_auto_update_all",
                                enabled ? "true" : "false");
    m_configManager->saveSettings();
  }
}
bool EPGManager::IsAutoUpdateAllSources() const {
  return m_autoUpdateAllSources;
}
void EPGManager::SetUpdateIntervalHours(int hours) {
  m_updateIntervalHours = hours;
  if (m_configManager) {
    m_configManager->setInt("epg_update_interval_hours", hours);
    m_configManager->saveSettings();
  }
}
int EPGManager::GetUpdateIntervalHours() const { return m_updateIntervalHours; }
void EPGManager::SetDaysToKeep(int days) {
  m_daysToKeep = days;
  if (m_configManager) {
    m_configManager->setInt("epg_days_to_keep", days);
    m_configManager->saveSettings();
  }
}
int EPGManager::GetDaysToKeep() const { return m_daysToKeep; }

void EPGManager::RemoveMappingEntry(const std::string &playlistId,
                                    const std::string &key) {
  if (playlistId.empty() || key.empty()) {
    LOG_WARN("EPGManager::RemoveMappingEntry: empty playlistId or key");
    return;
  }
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen()) {
    LOG_ERROR("EPGManager::RemoveMappingEntry: database not open");
    return;
  }
  if (m_db->DeleteMappingEntry(playlistId, key)) {
    std::unique_lock lock(m_mappingMutex);
    auto itManual = m_manualMapping.find(key);
    if (itManual != m_manualMapping.end())
      m_manualMapping.erase(itManual);
    auto itAuto = m_channelMapping.find(key);
    if (itAuto != m_channelMapping.end())
      m_channelMapping.erase(itAuto);
    LOG_DEBUG("EPGManager: Removed mapping entry for playlist '%s', key '%s'",
              playlistId.c_str(), key.c_str());
  } else {
    LOG_ERROR("EPGManager::RemoveMappingEntry: failed to delete from DB");
  }
}

void EPGManager::IgnoreAutoMapping(const std::string &playlistId,
                                   const std::string &key) {
  if (playlistId.empty() || key.empty())
    return;
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return;

  bool isManual = false;
  std::string epgId;
  if (m_db->GetMappingEntry(playlistId, key, epgId, isManual)) {
    if (!isManual) {
      m_db->SetIgnored(playlistId, key, true);
      LOG_DEBUG("EPGManager: Auto mapping ignored for playlist '%s', key '%s'",
                playlistId.c_str(), key.c_str());
    }
  }
}

void EPGManager::UnignoreAutoMapping(const std::string &playlistId,
                                     const std::string &key) {
  if (playlistId.empty() || key.empty())
    return;
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return;

  if (m_db->SetIgnored(playlistId, key, false)) {
    LOG_DEBUG("EPGManager: Auto mapping unignored for playlist '%s', key '%s'",
              playlistId.c_str(), key.c_str());
  }
}

std::string EPGManager::ToLower(const std::string &str) {
  wxString wstr = wxString::FromUTF8(str);
  wstr.MakeLower();
  return std::string(wstr.utf8_str());
}

// RemoveRatingSuffixes
std::string EPGManager::RemoveRatingSuffixes(const std::string &str) {
  std::string out;
  out.reserve(str.size());
  size_t i = 0;
  const size_t n = str.size();

  while (i < n) {
    if (str[i] == '(') {
      size_t j = i + 1;
      while (j < n && std::isspace((unsigned char)str[j]))
        ++j;
      size_t digitsStart = j;
      while (j < n && std::isdigit((unsigned char)str[j]))
        ++j;
      if (j > digitsStart) {
        while (j < n && std::isspace((unsigned char)str[j]))
          ++j;
        if (j < n && str[j] == '+') {
          ++j;
          while (j < n && std::isspace((unsigned char)str[j]))
            ++j;
          if (j < n && str[j] == ')') {
            i = j + 1;
            continue;
          }
        }
      }
      out.push_back(str[i]);
      ++i;
    } else {
      out.push_back(str[i]);
      ++i;
    }
  }
  TrimAndCollapseSpaces(out);
  return out;
}

std::string EPGManager::RemoveStopwords(const std::string &str) const {
  std::string result = str;
  for (const auto &sw : m_stopwords) {
    if (sw.empty())
      continue;

    // " sw" в конце
    std::string trailing = " " + sw;
    if (result.length() >= trailing.length() &&
        result.compare(result.length() - trailing.length(), trailing.length(),
                       trailing) == 0) {
      result.erase(result.length() - trailing.length());
      TrimAndCollapseSpaces(result);
    }

    // "(sw)" в любом месте — literal find без regex
    std::string paren = "(" + sw + ")";
    size_t pos;
    while ((pos = result.find(paren)) != std::string::npos) {
      result.erase(pos, paren.length());
    }
    TrimAndCollapseSpaces(result);
  }
  return result;
}

std::string EPGManager::ExtractSuffix(const std::string &str,
                                      const std::vector<std::string> &suffixes,
                                      std::string &outSuffix, bool loop) const {
  std::string result = str;
  outSuffix.clear();

  while (!result.empty() && std::isspace((unsigned char)result.back()))
    result.pop_back();

  // Одна попытка снять любой суффикс (trailing или в скобках).
  auto tryOne = [&]() -> bool {
    for (const auto &suf : suffixes) {
      if (suf.empty())
        continue;

      std::string pattern = " " + suf;
      if (result.length() >= pattern.length() &&
          result.compare(result.length() - pattern.length(), pattern.length(),
                         pattern) == 0) {
        // Guard: не снимаем, если baseName станет пустым.
        if (result.length() == pattern.length())
          continue;
        outSuffix = suf;
        result.erase(result.length() - pattern.length());
        TrimAndCollapseSpaces(result);
        return true;
      }

      std::string paren = "(" + suf + ")";
      size_t pos = result.find(paren);
      if (pos != std::string::npos) {
        // Guard: аналогично trailing-ветке — после удаления
        // должно остаться непустое имя.
        size_t after = result.length() - paren.length();
        if (after == 0)
          continue;
        outSuffix = suf;
        while ((pos = result.find(paren)) != std::string::npos) {
          result.erase(pos, paren.length());
        }
        TrimAndCollapseSpaces(result);
        return true;
      }
    }
    return false;
  };

  if (loop) {
    while (tryOne()) {
    }
  } else {
    tryOne();
  }
  return result;
}

// CleanPunctuation
std::string EPGManager::CleanPunctuation(const std::string &str) const {
  std::string result = str;
  // Удаляем \r\n
  result.erase(std::remove(result.begin(), result.end(), '\r'), result.end());
  result.erase(std::remove(result.begin(), result.end(), '\n'), result.end());
  // Заменяем пунктуацию на пробелы, кроме '+'
  std::transform(result.begin(), result.end(), result.begin(), [](char c) {
    if (std::ispunct(static_cast<unsigned char>(c)) && c != '+')
      return ' ';
    return c;
  });
  TrimAndCollapseSpaces(result);
  return result;
}

std::string EPGManager::NormalizeAliasKey(const std::string &name) const {
  std::string result = ToLower(name);
  result = RemoveQualityNumericSuffix(result);
  TrimAndCollapseSpaces(result);
  return result;
}

EPGManager::MatchResult
EPGManager::MatchByAlias(const std::string &playlistName) const {
  MatchResult result;
  std::string normPlaylist = NormalizeAliasKey(playlistName);

  auto aliasIt = m_channelAliases.find(normPlaylist);
  if (aliasIt == m_channelAliases.end())
    return result;

  std::string targetName = aliasIt->second;
  std::string normTarget = NormalizeAliasKey(targetName);

  std::shared_lock lock(m_aliasIndexMutex);
  auto indexIt = m_aliasIndex.find(normTarget);
  if (indexIt != m_aliasIndex.end()) {
    result.channelId = indexIt->second;
    result.method = "alias";
    result.score = 100;
    result.confidence = "high";
  }
  return result;
}

void EPGManager::MatchFavoritesAsync(bool force) {
  // 1) Проверка/отмена предыдущего матчинга.
  // Если задача уже идёт — просто пропускаем вызов.
  bool expected = false;
  if (!m_favoritesMatchInProgress.compare_exchange_strong(expected, true)) {
    LOG_DEBUG(
        "MatchFavoritesAsync: already in progress, skipping duplicate call");
    return;
  }

  // Сброс cancel — только теперь, когда мы владеем слотом.
  // В первой строке функции это стирало бы пользовательский CancelMatching.
  m_cancelFavoritesMatching = false;

  // 2) Запуск асинхронной задачи. Сессия создаётся внутри лямбды —
  // тогда счётчик инкрементируется ровно при старте работы, а dtor
  // сработает и при исключении, и при отмене.
  m_favoritesMatchFuture = std::async(std::launch::async, [this, force]() {
    // RAII-сброс m_favoritesMatchInProgress на любом выходе из лямбды,
    // включая исключения (SaveFavoritesEpgHashToDB, GetMappingEntry и т.п.).
    struct FlagGuard {
      std::atomic<bool> &flag;
      explicit FlagGuard(std::atomic<bool> &f) : flag(f) {}
      ~FlagGuard() { flag.store(false, std::memory_order_release); }
      FlagGuard(const FlagGuard &) = delete;
      FlagGuard &operator=(const FlagGuard &) = delete;
    } guard(m_favoritesMatchInProgress);

    // Сессию создаём сразу: счётчик держится ≥1 всё время работы favorites,
    // финальный Done снимает объединённый аггрегат (Ch + Fav).
    MatchingSession session(m_activeMatchings, this);

    LOG_DEBUG("MatchFavoritesAsync: starting background task (force=%d)",
              force);

    // 3) Проверка необходимости матчинга
    if (!m_loaded) {
      LOG_DEBUG("MatchFavoritesAsync: EPG not loaded, skipping");
      return;
    }

    Application *app = static_cast<Application *>(wxTheApp);
    if (!app) {
      LOG_ERROR("MatchFavoritesAsync: Application is null");
      return;
    }

    auto favChannels = app->getFavoritesManager().list();
    if (favChannels.empty()) {
      LOG_DEBUG("MatchFavoritesAsync: no favorites, saving current hash");
      {
        std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
        if (m_db && m_db->IsOpen()) {
          EPGDatabase::PlaylistMetadata meta;
          meta.channelCount = 0;
          meta.channelHash = ComputePlaylistHash(favChannels);
          meta.epgHashAtMatch = GetEpgChannelsHash();
          meta.lastMatchTime = EpgTime::GetCurrentUtcEpoch();
          m_db->SavePlaylistMetadata(FAVORITES_PLAYLIST_ID, meta);
        }
      }
      std::lock_guard<std::mutex> hashLock(m_favoritesHashMutex);
      m_lastFavoritesEpgHash = GetEpgChannelsHash();
      SaveFavoritesEpgHashToDB(m_lastFavoritesEpgHash);
      return;
    }
    if (!force && !IsFavoritesEpgHashChanged()) {
      LOG_DEBUG("MatchFavoritesAsync: favorites EPG hash unchanged, skipping");
      return;
    }

    // FindBestMatch работает только по m_normalizedCache/m_epgIdIndex,
    // которые строит MatchChannels. Если в этой сессии канальный плейлист
    // не рематчился (mapping загрузился из БД без ремаппинга), кэш пуст —
    // favorites не найдёт ни одного совпадения. Строим сами.
    {
      bool cacheEmpty = false;
      {
        std::lock_guard<std::mutex> cacheLock(m_normalizedCacheMutex);
        cacheEmpty = m_normalizedCache.empty();
      }
      if (cacheEmpty) {
        LOG_DEBUG("MatchFavoritesAsync: normalized cache empty, rebuilding");
        RebuildNormalizedCache();
      }
    }

    // Собираем названия плейлистов, которые есть в избранном
    std::unordered_set<std::string> playlistNames;
    for (const auto &ch : favChannels) {
      if (!ch.getPlaylistName().empty())
        playlistNames.insert(ch.getPlaylistName());
    }

    // Строим индексы:
    // 1) playlistName -> playlistId
    // 2) playlistName -> (url -> tvgId)
    std::unordered_map<std::string, std::string> nameToId;
    std::unordered_map<std::string,
                       std::unordered_map<std::string, std::string>>
        urlToTvgId;
    if (m_playlistManager) {
      for (const auto &pl : m_playlistManager->getPlaylists()) {
        const std::string &name = pl->getTitle();
        if (playlistNames.find(name) == playlistNames.end())
          continue;
        nameToId[name] = pl->getUniqueId();
        auto &urlMap = urlToTvgId[name];
        for (const auto &ch : pl->getChannels()) {
          if (!ch.getTvgId().empty() && !ch.getUrl().empty()) {
            urlMap[ch.getUrl()] = ch.getTvgId();
          }
        }
      }
    }

    // Основной цикл по избранным каналам
    int matched = 0;
    int processed = 0;
    int totalFav = static_cast<int>(favChannels.size());
    int step = std::max(1, totalFav / 5);
    std::string favoritesPlaylistId = FAVORITES_PLAYLIST_ID;
    for (const auto &favCh : favChannels) {
      if (m_cancelFavoritesMatching)
        break;

      ++processed;
      if (processed % 5 == 0 || processed % step == 0 ||
          processed == totalFav) {
        int matchedSnapshot = matched;
        SafeCallAfter([this, processed, matchedSnapshot, totalFav]() {
          UpdateMatchProgress(true, processed, matchedSnapshot, totalFav,
                              false);
        });
      }

      std::string key = favCh.getTvgId();
      if (key.empty())
        key = "name:" + NormalizeName(favCh.getName());

      // Проверяем, есть ли уже ручной маппинг – пропускаем
      std::string existingEpgId;
      bool isManual = false;
      if (GetMappingEntry(favoritesPlaylistId, key, existingEpgId, isManual) &&
          isManual)
        continue;

      // Ищем наилучшее совпадение
      MatchResult match = FindBestMatch(favCh);
      if (!match.channelId.empty()) {
        AddFavoritesAutoMapping(favoritesPlaylistId, key, match.channelId);
        matched++;
        continue;
      }

      // Fallback: поиск по URL (оптимизированный через индекс)
      const std::string &playlistName = favCh.getPlaylistName();
      if (!playlistName.empty() && !favCh.getUrl().empty()) {
        auto itName = urlToTvgId.find(playlistName);
        if (itName != urlToTvgId.end()) {
          auto itUrl = itName->second.find(favCh.getUrl());
          if (itUrl != itName->second.end()) {
            std::string tvgId = itUrl->second;
            auto itId = nameToId.find(playlistName);
            if (itId != nameToId.end()) {
              std::string sourcePlaylistId = itId->second;
              std::string epgId;
              bool isManualSrc = false;
              if (GetMappingEntry(sourcePlaylistId, tvgId, epgId,
                                  isManualSrc) &&
                  !epgId.empty()) {
                AddFavoritesAutoMapping(favoritesPlaylistId, key, epgId);
                matched++;
                LOG_DEBUG("MatchFavoritesAsync: fallback URL match for '%s' -> "
                          "'%s' (via %s)",
                          favCh.getName().c_str(), epgId.c_str(),
                          tvgId.c_str());
              }
            }
          }
        }
      }

      if (m_cancelFavoritesMatching)
        break;
    }

    // Сохраняем хэш, если матчинг завершился успешно (не был отменён)
    if (!m_cancelFavoritesMatching) {
      // Без PlaylistMetadata для "favorites" LoadPlaylistMapping возвращает
      // false даже при наличии строк в playlist_mappings — тогда
      // LoadMappingForPlaylist не заполнит m_channelMapping, и EPG избранного
      // пропадёт после перезапуска / смены плейлиста.
      {
        std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
        if (m_db && m_db->IsOpen()) {
          EPGDatabase::PlaylistMetadata meta;
          meta.channelCount = favChannels.size();
          meta.channelHash = ComputePlaylistHash(favChannels);
          meta.epgHashAtMatch = GetEpgChannelsHash();
          meta.lastMatchTime = EpgTime::GetCurrentUtcEpoch();
          if (!m_db->SavePlaylistMetadata(FAVORITES_PLAYLIST_ID, meta)) {
            LOG_ERROR("MatchFavoritesAsync: failed to save favorites metadata");
          }
        }
      }

      std::lock_guard<std::mutex> hashLock(m_favoritesHashMutex);
      m_lastFavoritesEpgHash = GetEpgChannelsHash();
      SaveFavoritesEpgHashToDB(m_lastFavoritesEpgHash);
      LOG_DEBUG("MatchFavoritesAsync: completed, matched %d favorites",
                matched);
    } else {
      LOG_DEBUG("MatchFavoritesAsync: cancelled, not saving hash");
    }

    UpdateMatchProgress(true, processed, matched, totalFav, true);

    if (wxTheApp && wxTheApp->GetTopWindow()) {
      wxWeakRef<wxAppConsole> weakApp(wxTheApp);
      wxWindow *top = wxTheApp->GetTopWindow();
      SafeCallAfter([weakApp, top, matched, totalFav = favChannels.size()]() {
        if (!weakApp.get() || !top)
          return;
        wxCommandEvent evt(EVT_FAVORITES_MATCH_DONE);
        evt.SetInt(matched);
        evt.SetExtraLong(static_cast<int>(totalFav));
        wxQueueEvent(top, evt.Clone());
      });
    }
  });
}

void EPGManager::LoadFavoritesEpgHashFromDB() {
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return;
  std::lock_guard<std::mutex> hashLock(m_favoritesHashMutex);
  m_lastFavoritesEpgHash = m_db->LoadGlobalMetadata("favorites_epg_hash");
  LOG_DEBUG("EPGManager: Loaded favorites EPG hash: '%s'",
            m_lastFavoritesEpgHash.c_str());
}

void EPGManager::SaveFavoritesEpgHashToDB(const std::string &hash) {
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return;
  if (m_db->SaveGlobalMetadata("favorites_epg_hash", hash)) {
    LOG_DEBUG("EPGManager: Saved favorites EPG hash: '%s'", hash.c_str());
  } else {
    LOG_ERROR("EPGManager: Failed to save favorites EPG hash");
  }
}

bool EPGManager::IsFavoritesEpgHashChanged() const {
  std::lock_guard<std::mutex> hashLock(m_favoritesHashMutex);
  return GetEpgChannelsHash() != m_lastFavoritesEpgHash;
}

void EPGManager::IncrementalRemap(const std::vector<Channel> &channels,
                                  const std::string &playlistId) {
  if (m_incrementalRemapFuture.valid()) {
    m_incrementalRemapFuture.wait();
  }
  m_incrementalRemapFuture =
      std::async(std::launch::async, [this, channels, playlistId]() {
        std::vector<Channel> toMatch;
        {
          std::shared_lock lock(m_mappingMutex);
          for (const auto &ch : channels) {
            std::string key = ch.getTvgId();
            if (key.empty())
              key = "name:" + NormalizeName(ch.getName());
            if (m_channelMapping.find(key) == m_channelMapping.end() &&
                m_manualMapping.find(key) == m_manualMapping.end()) {
              toMatch.push_back(ch);
            }
          }
        }
        if (!toMatch.empty()) {
          LOG_DEBUG("IncrementalRemap: remapping %zu channels", toMatch.size());
          MatchChannels(toMatch, playlistId, nullptr);
        }
        m_mappingStale = false;
      });
}

void EPGManager::AddFavoritesAutoMapping(const std::string &playlistId,
                                         const std::string &key,
                                         const std::string &epgId) {
  std::lock_guard<std::recursive_mutex> dbLock(m_dbMutex);
  if (!m_db || !m_db->IsOpen())
    return;
  m_db->InsertAutoMapping(playlistId, key, epgId);
  {
    std::unique_lock lock(m_mappingMutex);
    m_favoritesMapping[key] = epgId;
  }
}
