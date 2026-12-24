#pragma once
#include "ErrorCode.h"
#include "M3UParser.h"
#include "Playlist.h"
#include <curl/curl.h>
#include "xtream/XtreamApiClient.h"
#include "xtream/XtreamDatabase.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

struct DownloadProgress {
  std::atomic<bool> abort{false};
  std::atomic<double> totalBytes{0.0};
  std::atomic<double> downloadedBytes{0.0};
  std::chrono::steady_clock::time_point lastProgressTime;
  double lastDownloadedBytes = 0.0;
  bool stalled = false;

  // Optional external cancel flag; checked on each curl progress tick.
  // nullptr = no external cancel. Pointer must outlive the call.
  std::atomic<bool> *externalCancel = nullptr;

  // curl timeouts (seconds). 0 = keep current behaviour.
  long connectTimeoutSec = 0;
  long totalTimeoutSec = 0;
};

class CurlGlobal {
public:
  static CurlGlobal &instance() {
    static CurlGlobal inst;
    return inst;
  }

private:
  CurlGlobal() { curl_global_init(CURL_GLOBAL_DEFAULT); }
  ~CurlGlobal() { curl_global_cleanup(); }
  CurlGlobal(const CurlGlobal &) = delete;
  CurlGlobal &operator=(const CurlGlobal &) = delete;
};

class CurlSession {
public:
  CurlSession() : m_handle(curl_easy_init()) {}
  ~CurlSession() {
    if (m_handle)
      curl_easy_cleanup(m_handle);
  }
  CURL *get() const { return m_handle; }
  CurlSession(const CurlSession &) = delete;
  CurlSession &operator=(const CurlSession &) = delete;

private:
  CURL *m_handle = nullptr;
};

class ConfigManager;

class PlaylistManager {
public:
  // Результат RefreshLiveCatalog: каналы для Playlist::setChannels.
  // code == OK: успех (channels может быть пустым — VOD-only провайдер).
  // code != OK: ошибка (network, DB); channels невалиден.
  struct LiveRefreshResult {
    ErrorCode code = ErrorCode::Unknown;
    std::vector<Channel> channels;
  };

  explicit PlaylistManager(const std::string &configDir = "",
                           ConfigManager *cfg = nullptr);
  ~PlaylistManager();

  ErrorCode addPlaylistFromFile(const std::wstring &filePathW,
                                const std::wstring &titleW,
                                bool autoUpdate = true);
  ErrorCode addPlaylistFromUrl(const std::string &url, std::string &title,
                               const std::string &userAgent,
                               bool autoUpdate = true,
                               bool isXtream = false,
                               XtreamMeta xtreamMeta = {});
  ErrorCode downloadUrl(const std::string &url, std::string &content,
                        const std::string &userAgent,
                        DownloadProgress *progress = nullptr);
                        
  std::string derivePlaylistTitleFromUrl(const std::string &url) const;
  std::string makePlaylistFileName(const std::string &title) const;
  std::string normalizePlaylistTitle(const std::string &rawTitle) const;

  ErrorCode updatePlaylist(size_t index);

  // Возвращает индексы плейлистов, подлежащих автообновлению.
  // includeAll = true  → все плейлисты (per-playlist флаг игнорируется).
  // includeAll = false → только плейлисты с getAutoUpdate() == true.
  // Потокобезопасно (под m_playlistsMutex).
  std::vector<size_t> getAutoUpdateIndices(bool includeAll) const;

  ErrorCode removePlaylist(size_t index);
  ErrorCode removePlaylist(size_t index, bool removeSource);
  ErrorCode exportPlaylist(size_t index, const std::string &outputPath);
  ErrorCode editPlaylist(size_t index, const std::string &title,
                         const std::string &source,
                         const std::string &userAgent, bool autoUpdate,
                         const std::string &xtreamUser = std::string(),
                         const std::string &xtreamPass = std::string());

  Playlist *getPlaylist(std::size_t idx);
  std::vector<std::unique_ptr<Playlist>> &getPlaylists() { return m_playlists; }
  std::size_t size() const;

  Playlist *findByTitle(const std::string &title);

  ErrorCode savePlaylist(const Playlist *pl, size_t idx = (size_t)-1) const;
  ErrorCode savePlaylists() const;
  ErrorCode loadPlaylists();

  bool isDuplicate(const std::string &title, const std::string &source) const;

  // Called from UI thread when worker posts SUCCESS event.
  // Pops a completed job, inserts playlist into m_playlists, saves to disk.
  ErrorCode CommitActiveAddFromUrlJob();

  // Signal pending add-from-url worker to abort (curl progress tick).
  // Does NOT wait. Safe from any thread.
  void CancelPendingAddFromUrl();

  std::string getLastError() const;
  void setLastError(const std::string &msg) const;

  Playlist *findByUniqueId(const std::string &uniqueId);

  // Ленивое открытие/получение xtream.db для плейлиста.
  // Возвращает shared_ptr<XtreamDatabase>; nullptr, если playlist не Xtream
  // или БД не открылась. Worker'ы ОБЯЗАНЫ использовать этот метод и
  // захватывать shared_ptr в лямбду — объект переживёт смену плейлиста
  // и CloseAndRemoveXtreamDb.
  std::shared_ptr<xtream::XtreamDatabase>
  GetXtreamDbShared(const Playlist &playlist);

  // Deprecated: для main-thread синхронных операций. Возвращает raw из
  // m_xtreamDbs; объект жив, пока его держит map или какой-то worker.
  // НЕ использовать в фоновых потоках — используйте GetXtreamDbShared.
  xtream::XtreamDatabase *GetXtreamDb(const Playlist &playlist);
  // закрывает xtream.db, если открыт для этого uuid,
  // и удаляет <configDir>/xtream/<uuid>.db + -wal + -shm.
  // Безопасен для не-Xtream плейлистов (no-op, если файлов нет).
  void CloseAndRemoveXtreamDb(const std::string &uuid);
  // закрывает текущую xtream.db (если открыта) и удаляет
  // все <configDir>/xtream/*.db, *.db-wal, *.db-shm.
  // Возвращает FileNotFound, если директории/файлов нет.
  // OK — если что-то удалено (даже частично).
  ErrorCode ClearAllXtreamCaches();
  // суммарный размер всех xtream.db (+ -wal, -shm)
  // в <configDir>/xtream/. Возвращает 0, если файлов нет.
  long long GetTotalXtreamCacheBytes() const;

  // Raw-доступ для main-thread синхронных операций и тестов.
  // НЕ использовать в фоновых потоках — там нужен shared_ptr, чтобы
  // клиент пережил ~PlaylistManager / пересоздание клиента при
  // переподключении. Для потоков: GetXtreamClientShared().
  xtream::XtreamApiClient *GetXtreamClient() { return m_xtreamClient.get(); }

  // shared_ptr-копия для передачи в рабочие потоки. Воркер держит
  // копию до завершения; результат, пришедший после смены плейлиста,
  // отбрасывается guard-проверками (plUuid, m_pendingSeriesId и т.п.).
  std::shared_ptr<xtream::XtreamApiClient> GetXtreamClientShared() const {
    return m_xtreamClient;
  }

  // Только Live: RefreshAllLive + GetAllLiveStreams + GetCategories(live) →
  // channels. Возвращает данные (не мутирует playlist). Вызывается из
  // MainFrame lazy trigger при первом входе на Channels (фоновый поток).
  LiveRefreshResult RefreshLiveCatalog(const Playlist &playlist);

  // стиль Catch-up URL для плейлиста.
  // 1 — path-style (/timeshift/...), 2 — query-style
  // (/streaming/timeshift.php?...).
  // Читается из XtreamDatabase.meta["catchup_style"], при отсутствии —
  // проба (CheckUrlAvailability, 3 сек), результат пишется в meta.
  // Persistent: переживает рестарт. Сброс — только через
  // «Clear Xtream cache» (удаляет БД).
  int GetCatchupStyle(const Playlist &playlist);

  // catalog auto-update.
  // Background thread: первый чек через 60 сек (разнесение с M3U/EPG
  // при старте), далее тик раз в час. Проверяет meta last_update_* по
  // каждому Xtream-плейлисту и обновляет просроченные типы.
  // Если autoupdate выключен в настройках (xtream_catalog_autoupdate),
  // thread всё равно работает, но ничего не делает (дешёвая проверка).
  void StartCatalogAutoUpdate();
  void StopCatalogAutoUpdate();
  void RestartCatalogAutoUpdate();

  // Асинхронный refresh каталога одного Xtream-плейлиста (detached-воркер
  // на снапшотах, join внутрь воркера — ~PlaylistManager мгновенный).
  // mask = 1=Live, 2=VOD, 4=Series (комбинируется).
  // Возвращает false, если слот (uuid, тип) уже занят: вызывающий не должен
  // вешать «Loading catalog…», а показать данные из БД (lazy-on-busy).
  // onDone (опционально) вызывается через CallAfter по завершении воркера —
  // и при успехе, и при провале. okMask — биты только УСПЕШНО завершённых
  // типов: okMask == запрошенная mask → полный успех; okMask == 0 → полный
  // провал; промежуточное — частичный. live — результат live-refresh:
  // валиден (code/channels) только если запрошен бит 1; при провале live
  // channels невалиден (см. комментарий LiveRefreshResult).
  using CatalogRefreshDoneFn =
      std::function<void(const std::string &, int, const LiveRefreshResult &)>;
  bool RefreshCatalogAsync(const std::string &uuid, int mask,
                           CatalogRefreshDoneFn onDone = nullptr);
  // Отменить текущий async-refresh каталога плейлиста. Воркер завершается
  // в пределах текущего HTTP-запроса (флаги проверяются между попытками).
  // Безопасен из любого потока. Не влияет на путь UpdateOneThread
  // (RefreshXtreamCatalog) — тот держит свои локальные флаги.
  void CancelCatalogRefresh(const std::string &uuid);

  // Callback для UI: (uuid, mask), где mask = 1=Live, 2=VOD, 4=Series.
  // Вызывается через wxTheApp->CallAfter (в main-потоке).
  using CatalogUpdatedFn = std::function<void(const std::string &, int)>;
  void SetCatalogUpdatedCallback(CatalogUpdatedFn fn);

private:
  // Per-uuid слоты занятости каталога (маска: 1=Live, 2=VOD, 4=Series).
  // Каждый busy-флаг — отдельный shared_ptr<atomic>: воркер держит копию
  // и снимает busy по завершении, даже если PlaylistManager разрушен или
  // слот удалён из карты. Захват — под m_catalogSlotsMutex (check+set
  // атомарны относительно других захватов), гонка check-then-act старых
  // process-wide AtomicFlagGuard-ов устранена.
  struct CatalogSlot {
    std::shared_ptr<std::atomic<bool>> busyLive =
        std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> busyVod =
        std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> busySeries =
        std::make_shared<std::atomic<bool>>(false);
    // cancel создаётся при первом async-захвате; CancelCatalogRefresh
    // ставит его, воркер завершается в пределах текущего HTTP-запроса.
    std::shared_ptr<std::atomic<bool>> cancel;
  };
  std::unordered_map<std::string, CatalogSlot> m_catalogSlots;
  mutable std::mutex m_catalogSlotsMutex;

  // VOD и Series — отдельные refresh-методы (для sequential и parallel).
  bool RefreshVodCatalog(const Playlist &playlist);
  bool RefreshSeriesCatalog(const Playlist &playlist);

  // auto-update infrastructure.
  ConfigManager *m_configManager = nullptr;
  std::thread m_catalogAutoUpdateThread;
  std::atomic<bool> m_catalogStop{false};
  std::mutex m_catalogMutex;
  std::condition_variable m_catalogCV;

  CatalogUpdatedFn m_catalogUpdatedCallback;
  std::mutex m_catalogCallbackMutex;

  // Проверить все Xtream-плейлисты на due и запустить refresh
  // (один detached-воркер на все due-плейлисты, обход по очереди).
  void CheckCatalogDueForAll();
  // Определить, какие типы просрочены (возвращает маску).
  int ComputeDueMask(const Playlist &pl);

  // Async catalog refresh (замена RunCatalogRefresh/AtomicFlagGuard).
  // Снапшотный воркер по выкройке AddFromUrlJob: только job-поля, никогда
  // не `this`. Слоты захватываются в BuildCatalogJob на потоке вызова
  // (scheduler / UI), снимаются воркером по завершении.
  struct CatalogJob;
  std::string CurrentCatalogMode() const;
  std::shared_ptr<std::atomic<bool>> CatalogBusyFlag(const std::string &uuid,
                                                     int maskBit);
  std::shared_ptr<CatalogJob>
  BuildCatalogJob(const std::string &uuid, int mask, const std::string &mode,
                  CatalogRefreshDoneFn onDone);
  static void
  RunCatalogJobs(std::shared_ptr<std::vector<std::shared_ptr<CatalogJob>>>
                     jobs);
  static void ReleaseJobSlots(CatalogJob &job);
  // Полный рефреш Xtream-каталога: RefreshAllLive + RefreshAllVod +
  // RefreshAllSeries + категории. Мутирует playlist->setChannels() и
  // setHasVod/setHasSeries. Вызывается из updatePlaylist (фоновый поток
  // UpdateOneThread).
  ErrorCode RefreshXtreamCatalog(Playlist *playlist);
  mutable std::mutex m_lastErrorMutex;
  mutable std::string m_lastError;

  // Detached worker state. Worker holds shared_ptr<AddFromUrlJob>, accesses
  // only job fields (never `this`). ~PlaylistManager signals cancel and
  // returns immediately; thread dies with process.
  struct AddFromUrlJob;
  std::shared_ptr<AddFromUrlJob> m_activeAddFromUrlJob;
  mutable std::mutex m_addFromUrlJobMutex;

  static void RunAddFromUrlWorker(std::shared_ptr<AddFromUrlJob> job);
  static void PostAddFromUrlEvent(int eventId,
                                  std::shared_ptr<AddFromUrlJob> job,
                                  const std::string &errorMsg);

  std::string m_configDir;
  std::vector<std::unique_ptr<Playlist>> m_playlists;
  mutable std::mutex m_playlistsMutex;
  M3UParser m_parser;

  std::shared_ptr<xtream::XtreamApiClient> m_xtreamClient;
  // Один экземпляр XtreamDatabase на UUID. shared_ptr позволяет worker'ам
  // (FetchVodInfo, RefreshVodCategory, FetchSeriesInfo, RefreshSeriesCategory)
  // держать объект живым после CloseAndRemoveXtreamDb: файл БД удаляется
  // при последнем Close() (см. XtreamDatabase::MarkForDeferredDelete).
  std::unordered_map<std::string, std::shared_ptr<xtream::XtreamDatabase>>
      m_xtreamDbs;
  mutable std::mutex m_xtreamDbMutex;

  void setError(const std::string &msg) const;

  ErrorCode loadPlaylistContent(Playlist *playlist);
  bool readFile(const std::string &path, std::string &outContent);

  bool atomicWrite(const std::string &path, const std::string &data) const;
};