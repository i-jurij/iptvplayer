#include "IconManager.h"
#include "Utils.h"
#include "Utils_FsPath.h"
#include "LogControl.h"

#include <curl/curl.h>
#include <filesystem>
#include <webp/decode.h> // WebPGetInfo, WebPDecodeRGBA, WebPFree

#include <wx/app.h>
#include <wx/bmpbndl.h> // wxBitmapBundle::FromSVG
#include <wx/dir.h>     // wxDir, wxDIR_FILES
#include <wx/ffile.h>   // wxFFile
#include <wx/filename.h>
#include <wx/image.h> // wxImage
#include <wx/log.h>
#include <wx/mstream.h> // wxMemoryInputStream, wxMemoryOutputStream
#include <wx/stdpaths.h>

#include <atomic>
#include <mutex>
#include <new>
#include <set>

// ============================================================================
//  SafeCallReady — вызывает callback строго в UI-потоке
// ============================================================================
void IconManager::SafeCallReady(IconCallback cb, const wxImage &bmp) {
  if (!cb || shuttingDown.load())
    return;

  if (!wxTheApp) {
    return;
  }

  try {
    wxTheApp->CallAfter([cb, bmp]() {
      if (!shuttingDown.load()) {
        try {
          cb(bmp);
        } catch (...) {
          // swallow exceptions from UI callback to avoid crashing the app
        }
      }
    });
  } catch (...) {
    // In case CallAfter itself throws for some reason, avoid crashing.
  }
}

// ============================================================================
//  GetCacheDir / GetIconPath / GetSvgPath
// ============================================================================

std::string IconManager::GetCacheDir() {
  static std::string cacheDir;
  static std::once_flag initFlag;

  std::call_once(initFlag, [] {
    wxString base;

    // --- Основной путь: кроссплатформенный API wx ---
    // GetUserDir(Dir_Cache) возвращает:
    //   Linux   -> ~/.cache
    //   Windows -> C:\Users\username\AppData\Local
    //   macOS   -> ~/Library/Caches
    base = wxStandardPaths::Get().GetUserDir(wxStandardPaths::Dir_Cache);

    // GetUserDir(Dir_Cache) возвращает базу кеша БЕЗ подкаталога приложения
    // (Linux: ~/.cache, macOS: ~/Library/Caches, Win: AppData\Local).
    // Добавляем подкаталог приложения на ВСЕХ платформах, иначе на Linux
    // иконки оказываются прямо в ~/.cache/icons. Директория иконок
    // ("icons") добавляется дальше в GetIconPath/GetSvgPath/Delete*.
#if defined(__WXMSW__)
    if (!base.IsEmpty())
      base += "\\iptvplayer\\Cache";
#else
    if (!base.IsEmpty())
      base += "/iptvplayer";
#endif

    // --- Fallback 1: ручной расчёт пути (актуален для Linux/macOS) ---
    // GetUserDir(Dir_Cache) возвращает пустую строку не только если HOME
    // не определён, но и если каталог кеша ещё НЕ существует — wx
    // отбрасывает непроверенные пути. Типичный случай: свежая учётная
    // запись, ~/.cache ещё не создана ни одним приложением.
    if (base.IsEmpty()) {
      wxString home = wxGetenv("XDG_CACHE_HOME");
      if (home.IsEmpty() || !wxFileName(home).IsAbsolute()) {
        home = wxFileName::GetHomeDir();
        if (!home.IsEmpty())
          home += "/.cache"; // GetHomeDir() может вернуть "" — тогда не
                             // склеиваем "/.cache" с пустотой
      }

      if (!home.IsEmpty()) {
        base = home + "/iptvplayer";
        // Проверяем записываемость ЗДЕСЬ: если каталог не создаётся
        // (read-only home, недоступный XDG-путь), сбрасываем base —
        // тогда сработает Fallback 2 (temp dir) вместо молчаливого
        // использования сломанного пути.
        if (!wxFileName::DirExists(base)) {
          if (!wxFileName::Mkdir(base, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) {
            LOG_WARN("IconManager: fallback cache dir not writable: %s", base);
            base.clear();
          }
        }
        if (!base.IsEmpty())
          LOG_WARN("IconManager: GetUserDir(Dir_Cache) failed, using manual "
                   "fallback: %s",
                   base);
      }
    }

    // --- Fallback 2: временная директория ---
    if (base.IsEmpty()) {
      base = wxFileName::GetTempDir() + wxFILE_SEP_PATH + "iptvplayer-cache";
      LOG_WARN("IconManager: using temporary cache directory: %s", base);
    }

    if (!wxFileName::DirExists(base)) {
      if (!wxFileName::Mkdir(base, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) {
        LOG_WARN("IconManager: could not create cache directory %s", base);
      }
    }

    cacheDir = std::string(base.mb_str(wxConvUTF8));
  });

  return cacheDir;
}

namespace {
// Shared path builder for GetIconPath/GetSvgPath.
// NOTE: "default"/"channel" fallbacks are unreachable via EnsureIconAsync
// (guard catches empty playlist/channel there). Kept as defense against
// path.substr(0, size-5) crash in callers that derive marker/webp/png
// paths from this result — those would crash on size_t(-5) if we returned
// an empty string here.
std::string BuildIconPath(const std::string &playlist,
                          const std::string &channel, const char *ext) {
  namespace fs = std::filesystem;
  std::string safePlaylist =
      NormalizeFileNameForDisk(playlist.empty() ? "default" : playlist);
  std::string safeChannel =
      NormalizeFileNameForDisk(channel.empty() ? "channel" : channel);

  fs::path base = ToFsPath(IconManager::GetCacheDir()) / "icons" /
                  safePlaylist / "original";
  fs::path file = base / (safeChannel + ext);
  return file.string();
}
} // namespace

std::string IconManager::GetIconPath(const std::string &playlist,
                                     const std::string &channel) {
  return BuildIconPath(playlist, channel, ".webp");
}

std::string IconManager::GetSvgPath(const std::string &playlist,
                                    const std::string &channel) {
  return BuildIconPath(playlist, channel, ".svg");
}

// ============================================================================
//  RenderSvgOnUiThread — рендер SVG + доставка в UI через CallAfter.
//  Вызывается из worker-задачи; своих задач не ставит.
// ============================================================================
void IconManager::RenderSvgOnUiThread(const std::string &svgText,
                                      IconCallback cb) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  if (!wxTheApp) {
    SafeCallReady(cb, wxImage());
    return;
  }

  wxString wxSvg = wxString::FromUTF8(svgText);
  const wxSize baseSize(256, 256);

  wxTheApp->CallAfter([cb, wxSvg, baseSize]() {
    if (shuttingDown.load()) {
      SafeCallReady(cb, wxImage());
      return;
    }

    std::string svgUtf8(wxSvg.ToUTF8().data());
    wxBitmapBundle bundle = wxBitmapBundle::FromSVG(svgUtf8.c_str(), baseSize);
    if (!bundle.IsOk()) {
      SafeCallReady(cb, wxImage());
      return;
    }

    wxImage bmp = bundle.GetBitmap(baseSize).ConvertToImage();
    if (!bmp.IsOk() || bmp.GetWidth() <= 1 || bmp.GetHeight() <= 1) {
      SafeCallReady(cb, wxImage());
      return;
    }

    SafeCallReady(cb, bmp);
  });
}

// ============================================================================
//  DecodePngData — синхронный декод PNG из памяти → wxImage
// ============================================================================
wxImage IconManager::DecodePngData(const std::vector<unsigned char> &data) {
  wxMemoryInputStream stream(data.data(), data.size());
  wxImage img(stream, wxBITMAP_TYPE_PNG);

  if (!img.IsOk() || img.GetWidth() <= 1 || img.GetHeight() <= 1)
    return wxImage();
  return img;
}
// ============================================================================
//  DecodeWebpData — синхронный декод WebP из памяти → wxImage
// ============================================================================
wxImage IconManager::DecodeWebpData(const std::vector<unsigned char> &data) {
  int w = 0, h = 0;
  if (!WebPGetInfo(data.data(), data.size(), &w, &h) || w <= 0 || h <= 0)
    return wxImage();

  // HARD_LIMIT_BYTES ограничивает СЖАТЫЙ размер, не декодированный:
  // 2 МБ WebP разворачиваются в сотни МБ RGBA. Логотипы маленькие —
  // отсекаем по пикселям до аллокации. size_t: w*h в int мог бы
  // переполниться на некорректных заголовках.
  constexpr size_t kMaxPixels = 8u * 1024u * 1024u; // 8 Мпикс ≈ 32 МБ RGBA
  const size_t pixels = static_cast<size_t>(w) * static_cast<size_t>(h);
  if (pixels > kMaxPixels) {
    LOG_WARN("IconManager::DecodeWebpData: %dx%d too large, skipped", w, h);
    return wxImage();
  }

  uint8_t *decoded = WebPDecodeRGBA(data.data(), data.size(), &w, &h);
  if (!decoded)
    return wxImage();

  wxImage img(w, h);
  unsigned char *rgb = img.GetData();
  if (!rgb) {
    // OOM: wxImage не выделил пиксельный буфер — GetData() вернул nullptr,
    // цикл ниже упал бы по нулевому указателю до проверки IsOk().
    WebPFree(decoded);
    return wxImage();
  }

  // Alpha: буфер выделяет и освобождает сам wxImage. Раньше здесь был
  // new[] + SetAlpha(alpha, /*static_data=*/true) — при static_data=true
  // wxImage НЕ владеет буфером, а код его не освобождал → утечка w*h
  // байт на каждый декод. InitAlpha() снимает и утечку, и вопрос
  // совпадения аллокаторов (никаких malloc/new/delete вручную).
  img.InitAlpha();
  unsigned char *alpha = img.GetAlpha();
  if (!alpha) {
    WebPFree(decoded);
    return wxImage();
  }

  for (size_t i = 0; i < pixels; ++i) {
    rgb[i * 3 + 0] = decoded[i * 4 + 0];
    rgb[i * 3 + 1] = decoded[i * 4 + 1];
    rgb[i * 3 + 2] = decoded[i * 4 + 2];
    alpha[i] = decoded[i * 4 + 3];
  }

  WebPFree(decoded);
  if (!img.IsOk() || img.GetWidth() <= 1 || img.GetHeight() <= 1)
    return wxImage();
  return img;
}

// ============================================================================
//  DeletePlaylistIcons / CleanupUnusedIcons
// ============================================================================
ErrorCode IconManager::DeletePlaylistIcons(const std::string &playlist) {
  if (playlist.empty()) {
    LOG_WARN(
        "IconManager::DeletePlaylistIcons: empty playlist name, refusing to "
        "delete specific folder. Use DeleteAllIcons() to remove everything.");
    return ErrorCode::InvalidIndex;
  }

  // Та же нормализация, что в GetIconPath/GetSvgPath: файлы пишутся в
  // icons/<normalized>/original, поэтому и удалять нужно нормализованное
  const std::string safePlaylist = NormalizeFileNameForDisk(playlist);

  const wxString base = wxString::FromUTF8(GetCacheDir()) + "/icons/" +
                        wxString::FromUTF8(safePlaylist);

  const wxString iconsBase = wxString::FromUTF8(GetCacheDir()) + "/icons";

  if (!IsSafeSubpath(iconsBase, base)) {
    wxLogError("IconManager::DeletePlaylistIcons: unsafe path detected: %s",
               base);
    return ErrorCode::UnsafePath;
  }

  if (!wxDirExists(base)) {
    wxLogInfo("IconManager::DeletePlaylistIcons: directory not found: %s",
              base);
    return ErrorCode::FileNotFound;
  }

  bool ok = wxFileName::Rmdir(base, wxPATH_RMDIR_RECURSIVE);
  if (!ok) {
    if (!wxDirExists(base)) {
      wxLogInfo("IconManager::DeletePlaylistIcons: directory disappeared "
                "during operation: %s",
                base);
      return ErrorCode::FileNotFound;
    }
    wxLogError("IconManager::DeletePlaylistIcons failed to remove: %s", base);
    return ErrorCode::IoError;
  }

  wxLogInfo("IconManager::DeletePlaylistIcons removed: %s", base);
  MarkerIndexPurgePlaylist(safePlaylist);

  return ErrorCode::OK;
}

ErrorCode IconManager::DeleteAllIcons() {
  // **Не меняем расположение каталогов — используем вашу GetCacheDir()**
  wxString iconsBase = wxString::FromUTF8(GetCacheDir()) + "/icons";

  if (iconsBase.IsEmpty()) {
    wxLogError("IconManager::DeleteAllIcons: icons base is empty");
    return ErrorCode::Unknown;
  }

  if (!IsSafeSubpath(wxString::FromUTF8(GetCacheDir()), iconsBase)) {
    wxLogError(
        "IconManager::DeleteAllIcons: icons base is outside cache dir: %s",
        iconsBase);
    return ErrorCode::UnsafePath;
  }

  if (!wxDirExists(iconsBase)) {
    wxLogInfo("IconManager::DeleteAllIcons: icons directory not found: %s",
              iconsBase);
    return ErrorCode::FileNotFound;
  }

  bool ok = wxFileName::Rmdir(iconsBase, wxPATH_RMDIR_RECURSIVE);
  if (!ok) {
    wxLogError("IconManager::DeleteAllIcons failed to remove: %s", iconsBase);
    return ErrorCode::IoError;
  }

  wxLogInfo("IconManager::DeleteAllIcons removed: %s", iconsBase);
  MarkerIndexClearAll();
  
  return ErrorCode::OK;
}

void IconManager::CleanupUnusedIcons(const std::string &playlist,
                                     const std::vector<std::string> &valid,
                                     bool clearPermanentForValid) {
  // Нормализация как в GetIconPath — иначе функция искала каталог
  // по сырому имени и молча выходила при wxDirExists() == false.
  const std::string safePlaylist =
      NormalizeFileNameForDisk(playlist.empty() ? "default" : playlist);

  const wxString base = wxString::FromUTF8(GetCacheDir()) + "/icons/" +
                        wxString::FromUTF8(safePlaylist) + "/original/";

  const wxString iconsBase = wxString::FromUTF8(GetCacheDir()) + "/icons";
  if (!IsSafeSubpath(iconsBase, base))
    return;

  if (!wxDirExists(base))
    return;

  // Имена файлов на диске нормализованы тем же NormalizeFileNameForDisk
  // (см. GetIconPath/GetSvgPath). Сравнивать их нужно с ТОЙ ЖЕ нормализацией
  std::set<std::string> validSet;
  for (const auto &n : valid) {
    std::string safe = NormalizeFileNameForDisk(n.empty() ? "channel" : n);
    if (!safe.empty())
      validSet.insert(std::move(safe));
  }

  // Один проход по каталогу. Порядок в списке важен: длинные
  // маркерные суффиксы проверяются раньше короткого ".marker", иначе
  // "X.marker.retry" обрезался бы до "X.marker" и решался неверно.
  // Файлы с неизвестным суффиксом не трогаем.
  static const char *kSuffixes[] = {".marker.retry", ".marker.5xx", ".marker",
                                    ".webp",         ".png",        ".svg"};

  wxDir dir(base);
  wxString filename;
  bool cont = dir.GetFirst(&filename, "", wxDIR_FILES);
  while (cont) {
    const std::string fn = filename.ToStdString();
    for (const char *sfx : kSuffixes) {
      const std::string suffix(sfx);
      if (fn.size() > suffix.size() &&
          fn.compare(fn.size() - suffix.size(), suffix.size(), suffix) == 0) {
        const std::string chan = fn.substr(0, fn.size() - suffix.size());
        const bool isValid = validSet.count(chan) != 0;
        // После переезда постеров в posters/ здесь остаются только
        // логотипы каналов; легаси-постеры (vod_/series_/season_/
        // episode_) выметаются первым же cleanup'ом.
        bool remove = !isValid;
        if (!remove && clearPermanentForValid && suffix == ".marker")
          remove = true;
        if (remove)
          wxRemoveFile(base + filename);
        break; // суффикс найден — решение принято
      }
    }
    cont = dir.GetNext(&filename);
  }
  MarkerIndexPurgePlaylist(safePlaylist);
}

// ============================================================================
//  SweepPostersNotInDb — сироты постеров по сверке с каталогом БД
// ============================================================================

// "season_<sid>_<n>_<hash>" / "episode_<sid>_<...>_<hash>" → series id.
static bool ExtractSeriesIdFromName(const std::string &base, int64_t &out) {
  const size_t u = base.find('_');
  if (u == std::string::npos)
    return false;
  const size_t end = base.find('_', u + 1);
  const size_t len = (end == std::string::npos ? base.size() : end) - (u + 1);
  if (len == 0 || len > 18)
    return false;
  for (size_t i = u + 1; i < u + 1 + len; ++i)
    if (base[i] < '0' || base[i] > '9')
      return false;
  out = std::strtoll(base.c_str() + u + 1, nullptr, 10);
  return true;
}

void IconManager::SweepPostersNotInDb(const std::string &safePlaylist,
                                      const std::set<std::string> &keepExact,
                                      const std::set<int64_t> &keepSeriesIds) {
  namespace fs = std::filesystem;
  const fs::path dir =
      ToFsPath(GetCacheDir()) / "icons" / ToFsPath(safePlaylist) / "posters";
  std::error_code ec;
  if (!fs::exists(dir, ec) || ec)
    return;

  // Длинные суффиксы раньше коротких: "X.marker.retry" не должен
  // обрезаться до "X.marker". Файлы с неизвестным суффиксом не трогаем.
  static const char *kSuffixes[] = {".marker.retry", ".marker.5xx",
                                    ".marker",       ".webp",
                                    ".png",          ".svg"};
  size_t removed = 0;

  try {
    for (auto &entry : fs::directory_iterator(
             dir, fs::directory_options::skip_permission_denied)) {
      std::error_code ec2;
      if (!entry.is_regular_file(ec2) || ec2)
        continue;

      const std::string fn = entry.path().filename().string();
      for (const char *sfx : kSuffixes) {
        const std::string suffix(sfx);
        if (fn.size() > suffix.size() &&
            fn.compare(fn.size() - suffix.size(), suffix.size(), suffix) == 0) {
          const std::string base = fn.substr(0, fn.size() - suffix.size());
          bool keep = false;
          if (base.rfind("season_", 0) == 0 ||
              base.rfind("episode_", 0) == 0) {
            // Сезоны/эпизоды: сверяем встроенный series_id с каталогом.
            // Непарсимое имя (битое/легаси) → удалить; постер скачается
            // заново при следующем показе — самовосстановление.
            int64_t sid = 0;
            keep = ExtractSeriesIdFromName(base, sid) &&
                   keepSeriesIds.count(sid) != 0;
          } else {
            keep = keepExact.count(base) != 0;
          }
          if (!keep) {
            fs::remove(entry.path(), ec2); // не удалилось — доедет в след. sweep
            if (!ec2)
              ++removed;
          }
          break; // суффикс найден — решение принято
        }
      }
    }
  } catch (const fs::filesystem_error &e) {
    LOG_WARN("IconManager::SweepPostersNotInDb[%s]: %s",
             safePlaylist.c_str(), e.what());
  }

  if (removed > 0)
    LOG_INFO("IconManager::SweepPostersNotInDb[%s]: removed %zu orphans",
             safePlaylist.c_str(), removed);
}

void IconManager::SweepPostersNotInDbAsync(const std::string &playlist,
                                           std::set<std::string> keepExact,
                                           std::set<int64_t> keepSeriesIds) {
  if (shuttingDown.load())
    return;
  const std::string safe =
      NormalizeFileNameForDisk(playlist.empty() ? "default" : playlist);
  EnqueueTask([safe, keep = std::move(keepExact),
               ids = std::move(keepSeriesIds)]() {
    if (paused.load())
      return;
    SweepPostersNotInDb(safe, keep, ids);
  });
}

// ============================================================================
//  Создание каталогов кэша
//  EnsurePlaylistDirs — декларативно (структура плейлиста целиком),
//  EnsureParentDir — страховка записи (родительский каталог файла).
//  Оба идемпотентны и безопасны при гонке потоков: неудачное создание
//  каталога не считается ошибкой, если каталог появился из-под соседа.
//  Кэширования нет (stat-per-call): детерминизм против внешнего
//  rm -rf важнее микроэкономии на cache-miss.
// ============================================================================

bool IconManager::EnsureParentDir(const wxString &filePath) {
  if (filePath.IsEmpty())
    return true;
  // wxFileName разбирает оба разделителя ('/' и '\') на любой платформе —
  // пути из fs::path на Windows приходят с обратными слэшами.
  const wxString dir = wxFileName(filePath).GetPath();
  if (dir.IsEmpty())
    return true;
  if (wxFileName::DirExists(dir))
    return true;
  if (!wxFileName::Mkdir(dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) {
    if (wxFileName::DirExists(dir))
      return true; // гонка: сосед создал между проверкой и созданием
    LOG_ERROR("IconManager::EnsureParentDir: не удалось создать каталог '%s'",
              dir.utf8_str().data());
    return false;
  }
  return true;
}

void IconManager::EnsurePlaylistDirs(const std::string &playlist) {
  const std::string safe =
      NormalizeFileNameForDisk(playlist.empty() ? "default" : playlist);
  const wxString plDir =
      wxString::FromUTF8(GetCacheDir()) + "/icons/" + wxString::FromUTF8(safe);
  const auto Mk = [&plDir](const wxString &sub) {
    const wxString dir = plDir + "/" + sub;
    if (wxFileName::DirExists(dir))
      return;
    if (!wxFileName::Mkdir(dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL) &&
        !wxFileName::DirExists(dir)) {
      LOG_ERROR("IconManager::EnsurePlaylistDirs: не удалось создать '%s'",
                dir.utf8_str().data());
    }
  };
  Mk("original");
  Mk("posters");
}
