#pragma once

#include <functional>
#include <string>

#include <wx/bitmap.h>
#include <wx/gdicmn.h>
#include <wx/stattext.h>
#include <wx/string.h>

class wxScrolledWindow;

namespace xtream {

// Word-wrap a wxStaticText to fit within maxWidth, set its min size,
// and return the estimated wrapped height in DIP units.
int WrapTextToSizer(wxStaticText *ctrl, int maxWidth);

// Общие поля info-блока, извлекаемые из get_vod_info / get_series_info.
// duration и episodeRunTime заполняются независимо (не подменяют друг
// друга): duration <- info.duration; episodeRunTime <- info.episode_run_time,
// fallback на duration если episode_run_time пуст.
struct InfoFields {
  std::string plot;
  std::string cast;
  std::string director;
  std::string genre;
  std::string duration;
  std::string episodeRunTime;
  std::string youtubeTrailer;
  std::string year;
  double rating = 0.0;
};

// Парсит JSON, разворачивает обёртку "info" если она есть.
InfoFields ParseInfoJson(const std::string &json);

// URL проходит как есть. Голый YouTube ID оборачивается в
// https://www.youtube.com/watch?v=<id>.
wxString NormalizeTrailerUrl(const std::string &idOrUrl);

// Год из info: year → releasedate[:4]. Пустая строка при отсутствии.
// Используется XtreamDatabase::InsertVodInfo для backfill vod_streams.year.
std::string ExtractYearFromInfoJson(const std::string &json);
// Fallback постера: системный фон + первая буква названия по центру.
// Пустое name → только фон. Используется VodInfoMovies/VodInfoSeries,
// когда картинки нет, она грузится или постеры отключены.
wxBitmap MakePosterFallback(const wxSize &size, const wxString &name);

// Status overlay ("Loading…", error) rendered in the plot block instead
// of the plot text. Shared by VodInfoMovies / VodInfoSeries.
// Cleared by the next SetVod()/SetSeries()/Clear() — no explicit dismissal.
// wxScrolledWindow форвард-объявлен выше (глобальная область).
void ShowStatusInPlot(wxStaticText *plotHeader, wxStaticText *plotText,
                      wxScrolledWindow *scroll, const wxString &msg);

// True if posters are allowed by current MainFrame settings.
// Определение в VodInfoCommon.cpp (нужен полный тип MainFrame).
bool PostersAllowedByOwner(const wxWindow *w);

// UTF-8 std::string → wxString. Общий хелпер info-панелей.
inline wxString Str(const std::string &s) { return wxString::FromUTF8(s); }

// Общий колбэк клика "Trailer" — используется VodInfoMovies и VodInfoSeries.
using PlayTrailerCallback =
    std::function<void(const std::string &url, const std::string &title)>;

// Общий обработчик клика "Trailer": нормализует URL (голый YouTube ID →
// https://www.youtube.com/watch?v=<id>), вызывает cb(url, title) если URL
// валиден. trailerUrl пуст / невалиден → no-op. titleText может быть
// nullptr (тогда title = "").
void FireTrailer(const std::string &trailerUrl, wxStaticText *titleText,
                 const PlayTrailerCallback &cb);

} // namespace xtream
