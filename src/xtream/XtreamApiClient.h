#pragma once

#include "Playlist.h"
#include "xtream/XtreamDatabase.h"

#include <rapidjson/reader.h>   // rapidjson::ParseResult

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace xtream {

// Результат streaming GET: диагностика + ParseResult.
// Ok() == true только если парсинг завершён без ошибок, HTTP 2xx,
// curl без ошибок и cancelFlag не был установлен.
struct HttpStreamResult {
  rapidjson::ParseResult parse; // IsError() == любая ошибка (parse/network/cancel)
  long httpCode = 0;
  int curlCode = 0;             // CURLcode; 0 == CURLE_OK
  std::string curlError;
  std::string contentType;
  bool cancelled = false;       // cancelFlag был установлен во время transfer

  bool Ok() const {
    return !parse.IsError() && curlCode == 0 && httpCode >= 200 &&
           httpCode < 300 && !cancelled;
  }
};

class XtreamApiClient {
public:
  using ProgressFn = std::function<void(int percent, const std::string &stage)>;

  XtreamApiClient();
  ~XtreamApiClient();

  XtreamApiClient(const XtreamApiClient &) = delete;
  XtreamApiClient &operator=(const XtreamApiClient &) = delete;

  // Сбрасывает флаг отмены в начале метода. Устанавливает true —
  // отменяет текущий curl-трансфер через XFERINFO callback.
  void Cancel();
  // сбросить флаг "уже предупредили о размере > 2 GB".
  // Вызывается из PlaylistManager::ClearAllXtreamCaches — после очистки
  // следующее превышение снова даст LOG_WARN.
  static void ResetSizeWarn();

  // ---- Auth ----
  struct AuthResult {
    bool ok = false;
    std::string error;
    std::string userInfoJson;
    std::string serverInfoJson;
    std::string baseUrl;
    std::string username;
    std::string password;
  };

  // player_api.php?username=X&password=Y.
  // Retry: 3 попытки, backoff 2/4/8s + jitter 0-0.5s. Retry на 5xx,
  // 429 (Retry-After, max 60s), network errors. Не retry на 4xx и HTML.
  AuthResult Auth(const Playlist &pl);

  // ---- Categories (DOM) ----
  enum class CategoryType { Live, Vod, Series };

  struct Category {
    int id = 0;
    std::string name;
  };

  // get_short_epg возвращает только ~10 ближайших
  // передач. Не заменяет XMLTV, а дополняет. Поля title/description
  // обычно base64-encoded (с префиксом "base64:" или без) — decode
  // уже применён.
  struct ShortEpgProgram {
    std::string id;
    std::string epgId;
    std::string title;
    std::string description;
    std::string lang;
    std::string channelId;
    int64_t startUtc = 0;
    int64_t stopUtc = 0;
    bool nowPlaying = false;
    bool hasArchive = false;
  };
  std::vector<Category> GetCategories(const Playlist &pl, CategoryType type);
  // get_short_epg. streamId — live_streams.stream_id (не VOD!).
  // limit 1..100 (default 10). Возвращает пустой вектор при ошибке.
  // cancelFlag — per-call cancel (через HttpGetWithCancel).
  // Не сбрасывает общий m_cancel — параллельные операции не задеты.
  std::vector<ShortEpgProgram> GetShortEpg(const Playlist &pl, int64_t streamId,
                                           const std::atomic<bool> &cancelFlag,
                                           int limit = 10);

  // ---- VOD ----
  // SAX-парсинг get_vod_streams → batched INSERT в SQLite.
  // Транзакция: BEGIN IMMEDIATE → ClearVodCategoryMap → N× UpsertVodBatch
  // → SetMeta(last_update_vod_<cat>) → COMMIT. При ошибке — ROLLBACK.
  // cancelFlag опрашивается в SAX handler каждые 1000 записей.
  // progress вызывается каждые 5000 записей: percent=-1, stage="VOD: N items".
  // Возвращает false при: network error, parse error, abort, SQL error.
  bool RefreshVodCategory(const Playlist &pl, int categoryId,
                          XtreamDatabase &db, ProgressFn progress,
                          const std::atomic<bool> &cancelFlag);

  // ---- Series ----
  // SAX-парсинг get_series → batched INSERT в SQLite.
  // Сезоны/эпизоды НЕ загружаются — только карточки сериалов.
  // Полная загрузка сериала (get_series_info) — отдельный метод.
  bool RefreshSeriesCategory(const Playlist &pl, int categoryId,
                             XtreamDatabase &db, ProgressFn progress,
                             const std::atomic<bool> &cancelFlag);
  // Bulk-замена всего каталога VOD/Series за один HTTP-запрос.
  // get_vod_streams без category_id → один массив → SAX → атомарный
  // BEGIN IMMEDIATE → ClearAllVodCategoryMap → N× UpsertVodBatchAll →
  // SetMeta("last_update_vod") → COMMIT. Не трогает vod_info.
  // Разбивается на batch по 5000 внутри SAX, но транзакция одна.
  bool RefreshAllVod(const Playlist &pl, XtreamDatabase &db,
                     ProgressFn progress, const std::atomic<bool> &cancelFlag);
  bool RefreshAllSeries(const Playlist &pl, XtreamDatabase &db,
                        ProgressFn progress,
                        const std::atomic<bool> &cancelFlag);
  // get_live_streams без category_id → один массив → SAX → атомарный
  // BEGIN IMMEDIATE → ClearAllLiveCategoryMap → N× UpsertLiveBatchAll →
  // SetMeta("last_update_live") → COMMIT. Retry: 3 попытки на 5xx/transient
  // network (IsStreamingRetryable).
  bool RefreshAllLive(const Playlist &pl, XtreamDatabase &db,
                      ProgressFn progress,
                      const std::atomic<bool> &cancelFlag);
  // ---- VOD/Series info (DOM) ----
  // get_vod_info: сохраняет raw JSON `info` объекта в vod_info.
  // При отсутствии info — весь response. При повторном открытии UI
  // читает через XtreamDatabase::GetVodInfo (кэш в БД).
  // outJson — заполняется при успехе; пустая строка при ошибке.
  // Однопопытный intentionally (maxAttempts=1): fetch-слот UI не должен
  // удерживаться retry-лупами; повтор — действием пользователя
  // (клик/Space по постеру).
  bool FetchVodInfo(const Playlist &pl, int64_t streamId, XtreamDatabase &db,
                    std::string &outJson, const std::atomic<bool> &cancelFlag);

  // get_series_info: DOM-парсинг, нормализация episodes (dict/list),
  // атомарная замена seasons+episodes через InsertSeriesInfo.
  // Если seasons пуст — синтезируется из episodes.
  // Однопопытный intentionally (maxAttempts=1): fetch-слот UI не должен
  // удерживаться retry-лупами; повтор — действием пользователя
  // (клик/Space по постеру).
  bool FetchSeriesInfo(const Playlist &pl, int64_t seriesId, XtreamDatabase &db,
                       ProgressFn progress,
                       const std::atomic<bool> &cancelFlag);

  // ---- URL builders ----
  // Возвращают пустую строку при ошибке (нет endpoint, невалидные id).
  // container_extension: caller берёт из VodStream/Episode. Если пусто —
  // fallback: "mp4" для VOD, "ts" для episodes/catch-up.
  // URL-encoded: username, password, episode id, catch-up start.

  std::string BuildVodUrl(const Playlist &pl, int64_t streamId,
                          const std::string &containerExt) const;

  std::string BuildSeriesEpisodeUrl(const Playlist &pl,
                                    const std::string &episodeId,
                                    const std::string &containerExt) const;

  // Live URL. canonical: {base}/live/{user}/{pass}/{stream_id}.ts[?sid=..]
  // legacy:    {base}/{user}/{pass}/{stream_id}[?sid=..]
  // Некоторые старые прокси (xTeVe/Threadfin) и провайдеры не знают /live/.
  // legacy = false → canonical. legacy = true → legacy.
  std::string BuildLiveUrl(const Playlist &pl, int64_t streamId,
                           const std::string &customSid = "",
                           bool legacy = false) const;

  // startUtc — UTC epoch (Xtream convention), durationMin — минуты.
  // path-style: {base}/timeshift/{u}/{p}/{dur}/{start}/{id}.ts
  // query-style: {base}/streaming/timeshift.php?username=..&password=..
  //              &stream=..&start=..&duration=..
  // start формат: YYYY-MM-DD:HH-MM (UTC).
  std::string BuildCatchupUrl(const Playlist &pl, int64_t streamId,
                              int64_t startUtc, int durationMin,
                              bool useQueryStyle = false) const;
  // ---- HTTP (public для тестов) ----
  struct HttpResponse {
    bool ok = false;
    long httpCode = 0;
    std::string body;
    std::string error;
  };

  HttpResponse HttpGet(const Playlist &pl, const std::string &url,
                       int timeoutSec = 30);

  // Как HttpGet, но использует переданный cancelFlag для отмены HTTP-трансфера
  // вместо общего m_cancel. Позволяет параллельным операциям (refresh/fetch)
  // не сбрасывать флаг друг друга.
  // maxAttempts — число попыток при 5xx/transient network (по умолчанию 3,
  // backoff 2/4s + jitter, как было). Передавайте 1, чтобы отключить retry —
  // так делают info-пути (FetchVodInfo/FetchSeriesInfo).
  HttpResponse HttpGetWithCancel(const Playlist &pl, const std::string &url,
                                 int timeoutSec,
                                 const std::atomic<bool> &cancelFlag,
                                 int maxAttempts = 3);

  // Streaming GET через pipe + rapidjson::FileReadStream.
  // handler парсит поток инкрементально (SAX). Память O(1) от размера JSON.
  // Одна попытка (без retry) — caller решает по HttpStreamResult.
  //
  // Cancellation:
  //  * curl writer: CURLOPT_XFERINFOFUNCTION → abort transfer
  //  * SAX reader: handler сам проверяет cancelFlag (уже реализовано в
  //    VodStreamSaxHandler/SeriesSaxHandler каждые 1000 записей)
  // При раннем закрытии pipe reader'ом writer получит EPIPE (SIGPIPE
  // игнорируется глобально в Application::OnInit).
  template <typename Handler>
  HttpStreamResult HttpGetStreaming(const Playlist &pl, const std::string &url,
                                    int timeoutSec,
                                    const std::atomic<bool> &cancelFlag,
                                    Handler &handler);

private:
  // base + credentials, извлечённые из XtreamMeta или source.
  struct Endpoint {
    bool ok = false;
    std::string base;
    std::string user;
    std::string pass;
  };
  Endpoint ResolveEndpoint(const Playlist &pl) const;

  // Копирует Playlist::m_xtreamMeta в xtream.db.meta.
  // Идемпотентно: SetMeta использует ON CONFLICT DO UPDATE.
  // Пароль НЕ записывается (остаётся только в Playlist JSON).
  void SyncMetaToDb(const Playlist &pl, XtreamDatabase &db) const;

  std::atomic<bool> m_cancel{false};
};

} // namespace xtream
