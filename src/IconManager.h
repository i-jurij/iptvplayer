#ifndef ICON_MANAGER_H
#define ICON_MANAGER_H

#include "ErrorCode.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include <wx/bitmap.h>
#include <wx/image.h>

// Типы ошибок для маркеров
enum class IconErrorType : uint8_t {
  Permanent,  // 404, HTML, невалидный контент — навсегда
  Retryable,  // сетевые ошибки (curl) — retry с cooldown 30 с
  ServerError // HTTP 5xx — retry с cooldown 120 с
};

// ============================================================================
//  IconManager — асинхронный загрузчик master-логотипов
//  (SVG / PNG / WebP / raster), без рескейла и без sync-I/O.
//  Работает только в worker-потоках, возвращает результат через UI callback.
// ============================================================================

class IconManager {
public:
  using IconCallback = std::function<void(const wxImage &)>;

  // ------------------------------------------------------------------------
  //  ИНИЦИАЛИЗАЦИЯ / ЗАВЕРШЕНИЕ
  // ------------------------------------------------------------------------
  static void Shutdown();

  // ------------------------------------------------------------------------
  //  ОСНОВНОЙ API
  // ------------------------------------------------------------------------
  //
  //  EnsureIconAsync:
  //      - загружает master-логотип (оригинальный размер)
  //      - НЕ масштабирует
  //      - НЕ блокирует UI
  //      - НЕ делает sync-диск операций в UI
  //
  //  Поведение:
  //      1) Проверяет наличие master-файла на диске (SVG/PNG/WebP)
  //      2) Если есть — декодирует в worker-потоке → callback(master)
  //      3) Если нет — скачивает → ProcessDownloadedIconAsync →
  //      callback(master)
  //
  //  Гарантия:
  //      callback вызывается ТОЛЬКО в UI-потоке (через CallAfter)
  //
  static void EnsureIconAsync(const std::string &playlist,
                              const std::string &channel,
                              const std::string &url, IconCallback cb,
                              int priority = 0);

  // ------------------------------------------------------------------------
  //  ПУТИ К ФАЙЛАМ
  // ------------------------------------------------------------------------
  static std::string GetCacheDir();
  static std::string GetIconPath(const std::string &playlist,
                                 const std::string &channel);
  static std::string GetSvgPath(const std::string &playlist,
                                const std::string &channel);

  // ------------------------------------------------------------------------
  //  УТИЛИТЫ ДЛЯ ОЧИСТКИ
  // ------------------------------------------------------------------------
  // Удаляет иконки для конкретного плейлиста (playlist может быть UTF-8)
  // Возвращает ErrorCode::OK при успехе.
  static ErrorCode DeletePlaylistIcons(const std::string &playlist);

  // Удаляет все иконки (вся папка icons)
  static ErrorCode DeleteAllIcons();

  // Постеры VOD/Series/сезонов/эпизодов: отдельный каталог posters/,
  // имя = normalized(mediaKey)_hash16(url). Смена URL или исчезновение
  // из каталога делают файл сиротой для SweepPostersNotInDb.
  // mediaKey сезонов содержит series_id ("season:<sid>:<N>"), эпизодов —
  // id Xtream уже включает series_id ("episode:<sid>:...").
  static std::string GetPosterPath(const std::string &playlist,
                                   const std::string &mediaKey,
                                   const std::string &url);

  static std::string PosterNameFor(const std::string &mediaKey,
                                   const std::string &url);

  // Постерный ли pseudo-channel (vod:/series:/season:/episode:).
  static bool IsPosterChannel(const std::string &mediaKey);

  // Удалить в posters/ сироты: точное сверение имён для vod_/series_,
  // по series_id — для season_/episode_. Вызывать из фонового потока.
  static void SweepPostersNotInDb(const std::string &safePlaylist,
                                  const std::set<std::string> &keepExact,
                                  const std::set<int64_t> &keepSeriesIds);

  // Фоновая обёртка: плейлист нормализуется, наборы копируются в задачу.
  static void SweepPostersNotInDbAsync(const std::string &playlist,
                                       std::set<std::string> keepExact,
                                       std::set<int64_t> keepSeriesIds);

  // Единственная точка создания родительского каталога для записи
  // иконки/маркера: принимает ПОЛНЫЙ путь файла, создаёт его
  // родительский каталог рекурсивно. Идемпотентна, гонобезопасна.
  static bool EnsureParentDir(const wxString &filePath);

  // Декларативное создание структуры каталогов плейлиста:
  // icons/<PL>/original и icons/<PL>/posters. Вызывается в начале
  // задачи EnsureIconAsync — до любой дисковой работы.
  static void EnsurePlaylistDirs(const std::string &playlist);

  // Очистка иконок плейлиста: удаляет орфанов (файлы каналов, которых нет
  // в списке) всех типов — .webp/.png/.svg и их маркеры. За один проход
  // по каталогу, с классификацией по суффиксу.
  // clearPermanentForValid=true дополнительно снимает permanent-маркеры
  // (.marker) живых каналов — семантика «после обновления плейлиста URL
  // могли измениться, дать свежую попытку» (используется после UpdateAll).
  // Retry-маркеры живых каналов не трогаются в любом случае: их жизненным
  // циклом (cooldown, счётчик retry) управляет IconManager.
  static void CleanupUnusedIcons(const std::string &playlist,
                                 const std::vector<std::string> &validNames,
                                 bool clearPermanentForValid = true);
  // Negative cache: канал с активным маркером ошибки → мгновенный null
  // без очереди и диска. RAM-карта ленивая (диск — источник истины).
  static bool IsNegativeCached(const std::string &playlist,
                               const std::string &channel);

  // Полный сброс RAM-карты — после удаления маркерных файлов вне
  // IconManager (Reload missing logos в настройках).
  static void MarkerIndexClearAll();

  static void PauseLoading();
  static void ResumeLoading();
  static bool IsPausedLoaded();
  static void
  ClearMemory(); // очищает очереди и освобождает RAM-кэш и временные структуры

private:
  IconManager() = delete;

  static void WorkerLoop();
  
  static void MarkerIndexPurgePlaylist(const std::string &safePlaylist);

  // pause control for worker queue
  static std::atomic<bool> paused;

  // ------------------------------------------------------------------------
  //  ВНУТРЕННИЕ WORKER-ФУНКЦИИ (реализация в .cpp)
  // ------------------------------------------------------------------------
  static std::pair<bool, IconErrorType> DownloadIconToBuffer(
      const std::string &url, std::vector<unsigned char> &buffer);

  // Чтение master-файла с диска (SVG/PNG/WebP) → wxImage.
  // Выполняется ВНУТРИ worker-задачи EnsureIconAsync — своих задач не ставит.
  // Пустой wxImage = «декодировать не удалось».
  // SVG-рендер асинхронен: ветка доставляет результат сама через cb
  // (RenderSvgOnUiThread → SafeCallReady) и выставляет asyncStarted=true.
  // Вызвавший при asyncStarted=true не делает ничего: ни CASE A/B/C,
  // ни повторного вызова cb.
  static wxImage LoadMasterFromDisk(const std::string &playlist,
                                    const std::string &channel,
                                    const std::string &url, IconCallback cb,
                                    bool &asyncStarted);

  // Скачивание → ProcessDownloadedIconAsync → decode → bitmap
  static void DownloadAndProcessAsync(const std::string &playlist,
                                      const std::string &channel,
                                      const std::string &url, IconCallback cb,
                                      int priority);

  // Обработка скачанного файла (SVG/PNG/WebP/raster)
  static void ProcessDownloadedIconAsync(const std::vector<unsigned char> &data,
                                         const std::string &finalPathWebP,
                                         IconCallback cb, int priority);

  // SVG: рендер + доставка через CallAfter. Вызывается из worker-задачи,
  // своих задач не ставит.
  static void RenderSvgOnUiThread(const std::string &svgText, IconCallback cb);

  // Синхронные декодеры из памяти. Пустой wxImage = «декодировать
  // не удалось». Доставку результата делает вызывающий.
  static wxImage DecodePngData(const std::vector<unsigned char> &data);
  static wxImage DecodeWebpData(const std::vector<unsigned char> &data);

  // fallback (1×1 прозрачный PNG)
  static void SaveNoLogoMarkerAsync(const std::string &pathWebP,
                                    IconCallback cb);

  // Создание маркера с типом ошибки и cooldown
  static void SaveErrorMarkerAsync(const std::string &pathWebP,
                                   IconErrorType errorType, IconCallback cb);

  // Проверка: retry-маркер активен (cooldown не истёк)?
  // ВАЖНО: файл НЕ удаляется при истечении cooldown — он хранит счётчик
  // retry для SaveErrorMarkerAsync. Удаление чистит только успех/перманент.
  static bool IsErrorMarkerActive(const std::string &pathWebP,
                                  IconErrorType expectedType);

  // Прочитать счётчик retry из файла (формат "timestamp:count")
  static int ReadRetryCount(const std::string &pathMarker);

  // Записать счётчик retry в файл (текущий timestamp + count)
  static void WriteRetryCount(const std::string &pathMarker, int count);

  // ------------------------------------------------------------------------
  //  ВНУТРЕННЯЯ ИНФРАСТРУКТУРА
  // ------------------------------------------------------------------------
  static void EnqueueTask(std::function<void()> fn, int priority = 0,
                          bool isNetwork = false);
  static void ProcessQueue();
  static void SafeCallReady(IconCallback cb, const wxImage &bmp);

  static std::atomic<bool> shuttingDown;
  static std::atomic<bool> queueStarted;
  static std::atomic<bool> cancelDownloads;
};

#endif // ICON_MANAGER_H
