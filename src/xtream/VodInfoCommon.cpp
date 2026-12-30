#include "xtream/VodInfoCommon.h"

#include "MainFrame.h"

#include <rapidjson/document.h>

#include <wx/dcmemory.h>
#include <wx/font.h>
#include <wx/scrolwin.h>
#include <wx/settings.h>
#include <wx/tokenzr.h>
#include <wx/utils.h>

#include <algorithm>
#include <cctype>
#include <string>

namespace xtream {

namespace {

std::string GetStr(const rapidjson::Value &v, const char *key) {
  if (!v.IsObject() || !v.HasMember(key))
    return std::string();
  const auto &f = v[key];
  if (f.IsString())
    return f.GetString();
  return std::string();
}

double GetDouble(const rapidjson::Value &v, const char *key) {
  if (!v.IsObject() || !v.HasMember(key))
    return 0.0;
  const auto &f = v[key];
  if (f.IsDouble())
    return f.GetDouble();
  if (f.IsInt())
    return static_cast<double>(f.GetInt());
  if (f.IsString()) {
    try {
      return std::stod(f.GetString());
    } catch (...) {
      return 0.0;
    }
  }
  return 0.0;
}

std::string ReadYear(const rapidjson::Value &v) {
  if (!v.IsObject())
    return std::string();

  // year: строка или число. Если строка длиннее 4 и начинается
  // с 4 цифр — берём первые 4 (провайдеры иногда кладут сюда дату).
  if (v.HasMember("year")) {
    const auto &y = v["year"];
    std::string s;
    if (y.IsString())
      s = y.GetString();
    else if (y.IsInt())
      s = std::to_string(y.GetInt());
    else if (y.IsUint())
      s = std::to_string(y.GetUint());
    else if (y.IsInt64())
      s = std::to_string(y.GetInt64());
    else if (y.IsUint64())
      s = std::to_string(y.GetUint64());

    if (!s.empty()) {
      const bool datePrefix =
          s.size() > 4 &&
          std::isdigit(static_cast<unsigned char>(s[0])) &&
          std::isdigit(static_cast<unsigned char>(s[1])) &&
          std::isdigit(static_cast<unsigned char>(s[2])) &&
          std::isdigit(static_cast<unsigned char>(s[3]));
      return datePrefix ? s.substr(0, 4) : s;
    }
  }

  // releasedate / releaseDate / release_date: "YYYY-…" → первые 4.
  for (const char *k : {"releasedate", "releaseDate", "release_date"}) {
    if (!v.HasMember(k))
      continue;
    const auto &rd = v[k];
    std::string s;
    if (rd.IsString())
      s = rd.GetString();
    else if (rd.IsInt())
      s = std::to_string(rd.GetInt());
    else if (rd.IsInt64())
      s = std::to_string(rd.GetInt64());
    if (s.size() >= 4)
      return s.substr(0, 4);
  }

  return std::string();
}
} // namespace

InfoFields ParseInfoJson(const std::string &json) {
  InfoFields fields;
  if (json.empty())
    return fields;

  rapidjson::Document d;
  if (d.Parse(json.c_str()).HasParseError() || !d.IsObject())
    return fields;

  const rapidjson::Value *info = &d;
  if (d.HasMember("info") && d["info"].IsObject())
    info = &d["info"];

  fields.plot = GetStr(*info, "plot");
  if (fields.plot.empty())
    fields.plot = GetStr(*info, "description");
  fields.cast = GetStr(*info, "cast");
  if (fields.cast.empty())
    fields.cast = GetStr(*info, "actors");
  fields.director = GetStr(*info, "director");
  fields.genre = GetStr(*info, "genre");
  if (fields.genre.empty())
    fields.genre = GetStr(*info, "genres");
  fields.duration = GetStr(*info, "duration");
  fields.episodeRunTime = GetStr(*info, "episode_run_time");
  if (fields.episodeRunTime.empty())
    fields.episodeRunTime = fields.duration;
  fields.youtubeTrailer = GetStr(*info, "youtube_trailer");
  if (fields.youtubeTrailer.empty())
    fields.youtubeTrailer = GetStr(*info, "trailer");
  fields.rating = GetDouble(*info, "rating");
  fields.year = ReadYear(*info);

  return fields;
}

std::string ExtractYearFromInfoJson(const std::string &json) {
  if (json.empty())
    return std::string();

  rapidjson::Document d;
  if (d.Parse(json.c_str()).HasParseError() || !d.IsObject())
    return std::string();

  const rapidjson::Value *info = &d;
  if (d.HasMember("info") && d["info"].IsObject())
    info = &d["info"];

  return ReadYear(*info);
}

wxString NormalizeTrailerUrl(const std::string &idOrUrl) {
  if (idOrUrl.empty())
    return wxString();
  if (idOrUrl.find("://") != std::string::npos)
    return wxString::FromUTF8(idOrUrl);
  return wxString::FromUTF8(
      std::string("https://www.youtube.com/watch?v=") + idOrUrl);
}

void FireTrailer(const std::string &trailerUrl, wxStaticText *titleText,
                 const PlayTrailerCallback &cb) {
  if (trailerUrl.empty() || !cb)
    return;
  const wxString url = NormalizeTrailerUrl(trailerUrl);
  if (url.IsEmpty())
    return;
  const std::string title =
      titleText ? std::string(titleText->GetLabel().utf8_str().data())
                : std::string();
  cb(std::string(url.utf8_str().data()), title);
}

int WrapTextToSizer(wxStaticText *ctrl, int maxWidth) {
  if (!ctrl || !ctrl->IsShown())
    return 0;

  const wxString text = ctrl->GetLabel();
  if (text.IsEmpty())
    return 0;

  // Reset wrap to unlimited first.
  ctrl->Wrap(-1);
  ctrl->Layout();

  // Measure single-line extent.
  wxCoord singleW = 0, singleH = 0;
  ctrl->GetTextExtent(text, &singleW, &singleH);

  if (singleW <= maxWidth) {
    // Fits in one line — restore wrap and let sizer handle it.
    ctrl->Wrap(maxWidth);
    ctrl->Fit();
    return singleH;
  }

  // Manual word-wrap: split into lines by spaces.
  wxString line;
  wxCoord lineW = 0;
  int lines = 0;

  const auto flushLine = [&]() {
    if (!line.IsEmpty()) {
      wxCoord lw = 0, lh = 0;
      ctrl->GetTextExtent(line, &lw, &lh);
      lineW = std::max(lineW, lw);
      lines++;
      line.Clear();
    }
  };

  // Tokenize by spaces.
  wxStringTokenizer tokenizer(text, " \t\n\r", wxTOKEN_STRTOK);
  while (tokenizer.HasMoreTokens()) {
    const wxString word = tokenizer.GetNextToken();
    wxCoord tw = 0, th = 0;
    ctrl->GetTextExtent(word, &tw, &th);

    if (lineW + tw > maxWidth && !line.IsEmpty()) {
      flushLine();
    }

    if (line.IsEmpty()) {
      // Word alone exceeds maxWidth — force it.
      line = word;
      lineW = tw;
    } else {
      line += " " + word;
      lineW += tw;
    }
  }
  flushLine();

  // Set minimum size to the wrapped dimensions.
  ctrl->SetMinSize(wxSize(maxWidth, lines * singleH));
  ctrl->Wrap(maxWidth);
  ctrl->Fit();

  return lines * singleH;
}

wxBitmap MakePosterFallback(const wxSize &size, const wxString &name) {
  const UiPalette &pal = GetUiPalette();

  wxBitmap bmp(size.x, size.y);
  wxMemoryDC mdc(bmp);

  mdc.SetPen(*wxTRANSPARENT_PEN);
  mdc.SetBrush(wxBrush(pal.cardBg));
  mdc.DrawRectangle(0, 0, size.x, size.y);

  const wxString firstChar = name.Left(1).Upper();
  if (!firstChar.IsEmpty()) {
    const int px = std::max(1, size.x / 4);
    mdc.SetFont(wxFontInfo(wxSize(0, px)).Bold());
    mdc.SetTextForeground(pal.cardFallbackFg);
    wxCoord tw = 0, th = 0;
    mdc.GetTextExtent(firstChar, &tw, &th);
    mdc.DrawText(firstChar, (size.x - tw) / 2, (size.y - th) / 2);
  }

  mdc.SelectObject(wxNullBitmap);
  return bmp;
}

void ShowStatusInPlot(wxStaticText *plotHeader, wxStaticText *plotText,
                      wxScrolledWindow *scroll, const wxString &msg) {
  if (plotHeader)
    plotHeader->Hide();
  if (plotText) {
    plotText->SetLabel(msg);
    plotText->Show();
  }
  if (scroll) {
    scroll->Layout();
    scroll->FitInside();
  }
}

bool PostersAllowedByOwner(const wxWindow *w) {
  wxWindow *tlw = wxGetTopLevelParent(const_cast<wxWindow *>(w));
  const MainFrame *mf = dynamic_cast<const MainFrame *>(tlw);
  return mf ? mf->AreLogosEnabled() : true;
}

} // namespace xtream
