#include "xtream/VodInfoCommon.h"
#include "xtream/VodInfoMovies.h"

#include "LogControl.h"
#include "LogoCache.h"
#include "MainFrame.h"
#include "Utils_Platform.h"
#include "Utils_UI.h"

#include <rapidjson/document.h>

#include <wx/button.h>
#include <wx/dcmemory.h>
#include <wx/image.h>
#include <wx/scrolwin.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/utils.h>

#include <algorithm>
#include <cmath>

namespace {

// True if posters are allowed by current MainFrame settings.
bool PostersAllowedByOwner(const wxWindow *w) {
  wxWindow *tlw = wxGetTopLevelParent(const_cast<wxWindow *>(w));
  const MainFrame *mf = dynamic_cast<const MainFrame *>(tlw);
  return mf ? mf->AreLogosEnabled() : true;
}

wxString Str(const std::string &s) { return wxString::FromUTF8(s); }

wxString FormatTimeShort(double seconds) {
  if (seconds < 0 || std::isnan(seconds) || std::isinf(seconds))
    return "00:00";
  const int total = static_cast<int>(std::round(seconds));
  const int h = total / 3600;
  const int m = (total % 3600) / 60;
  const int s = total % 60;
  if (h > 0)
    return wxString::Format("%d:%02d:%02d", h, m, s);
  return wxString::Format("%02d:%02d", m, s);
}

wxString FormatDuration(const std::string &dur) {
  if (dur.empty())
    return wxString();
  if (dur.find(':') != std::string::npos)
    return wxString::FromUTF8(dur); // "HH:MM:SS" — как есть
  try {
    const int minutes = std::stoi(dur);
    if (minutes <= 0)
      return wxString::FromUTF8(dur);
    const int h = minutes / 60;
    const int m = minutes % 60;
    if (h > 0)
      return wxString::Format("%dh %02dm", h, m);
    return wxString::Format("%dm", m);
  } catch (...) {
  }
  return wxString::FromUTF8(dur);
}

} // namespace

VodInfoMovies::VodInfoMovies(wxWindow *parent) : wxPanel(parent) {
  BuildUi();
  Clear();
}

void VodInfoMovies::BuildUi() {
  SetBackgroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE));

  auto *outer = new wxBoxSizer(wxVERTICAL);

  m_scroll = new wxScrolledWindow(this, wxID_ANY);
  m_scroll->SetScrollRate(0, 10);
  m_scroll->SetBackgroundColour(
      wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE));

  auto *sizer = new wxBoxSizer(wxVERTICAL);

  m_poster = new wxStaticBitmap(m_scroll, wxID_ANY, wxBitmap());
  m_poster->SetMinSize(wxSize(FromDIP(kPosterW), FromDIP(kPosterH)));
  sizer->Add(m_poster, 0, wxALIGN_CENTER_HORIZONTAL | wxALL, FromDIP(10));

  m_titleText = new wxStaticText(m_scroll, wxID_ANY, "");
  {
    wxFont f = m_titleText->GetFont();
    f.SetPointSize(f.GetPointSize() + 2);
    f.SetWeight(wxFONTWEIGHT_BOLD);
    m_titleText->SetFont(f);
  }
  sizer->Add(m_titleText, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  // ★ rating · year · genre
  m_infoText = new wxStaticText(m_scroll, wxID_ANY, "");
  sizer->Add(m_infoText, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  // [Play / Continue] [Play from beginning]  Duration: <…>
  auto *playRow = new wxBoxSizer(wxHORIZONTAL);

  m_playBtn = new wxButton(m_scroll, wxID_ANY,
                           wxString::FromUTF8("\xE2\x96\xB6 ") + _U("Play"));
  m_playBtn->Bind(wxEVT_BUTTON, &VodInfoMovies::OnPlay, this);
  playRow->Add(m_playBtn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));

  m_playFromBeginningBtn =
      new wxButton(m_scroll, wxID_ANY, _U("Play from beginning"));
  m_playFromBeginningBtn->Bind(wxEVT_BUTTON, &VodInfoMovies::OnPlayFromBeginning,
                               this);
  m_playFromBeginningBtn->Hide();
  playRow->Add(m_playFromBeginningBtn, 0,
               wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));

  m_durationText = new wxStaticText(m_scroll, wxID_ANY, "");
  playRow->Add(m_durationText, 0, wxALIGN_CENTER_VERTICAL);

  sizer->Add(playRow, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  auto makeRow = [&](wxStaticText *&label) {
    label = new wxStaticText(m_scroll, wxID_ANY, "");
    wxFont f = label->GetFont();
    f.SetWeight(wxFONTWEIGHT_BOLD);
    label->SetFont(f);
    sizer->Add(label, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));
  };

  makeRow(m_directorText);
  makeRow(m_castText);

  m_plotHeader = new wxStaticText(m_scroll, wxID_ANY, _U("Plot"));
  {
    wxFont f = m_plotHeader->GetFont();
    f.SetWeight(wxFONTWEIGHT_BOLD);
    m_plotHeader->SetFont(f);
  }
  sizer->Add(m_plotHeader, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(10));

  m_plotText = new wxStaticText(m_scroll, wxID_ANY, "");
  sizer->Add(m_plotText, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM,
             FromDIP(10));

  m_trailerBtn = new wxButton(m_scroll, wxID_ANY, _U("Trailer"));
  m_trailerBtn->Bind(wxEVT_BUTTON, &VodInfoMovies::OnTrailer, this);
  m_trailerBtn->Hide();
  sizer->Add(m_trailerBtn, 0, wxLEFT | wxRIGHT | wxTOP | wxBOTTOM,
             FromDIP(10));

  m_scroll->SetSizer(sizer);
  m_scroll->FitInside();
  m_scroll->SetScrollRate(0, 10);

  outer->Add(m_scroll, 1, wxEXPAND);
  SetSizer(outer);

  Bind(wxEVT_SIZE, &VodInfoMovies::OnSize, this);
}

void VodInfoMovies::Clear() {
  m_playlistName.clear();
  m_streamId = 0;
  m_posterUrl.clear();
  m_posterBitmap = wxBitmap();
  m_trailerUrl.clear();

  m_poster->SetBitmap(wxBitmap());
  m_titleText->SetLabel(_U("Select a movie"));
  m_infoText->SetLabel("");
  m_infoText->Hide();
  m_durationText->SetLabel("");
  m_durationText->Hide();
  m_directorText->SetLabel("");
  m_directorText->Hide();
  m_castText->SetLabel("");
  m_castText->Hide();
  m_plotHeader->Hide();
  m_plotText->SetLabel("");
  m_plotText->Hide();
  m_playBtn->Disable();
  m_playBtn->SetLabel(wxString::FromUTF8("\xE2\x96\xB6 ") + _U("Play"));
  if (m_playFromBeginningBtn)
    m_playFromBeginningBtn->Hide();
  m_trailerBtn->Hide();
  m_resumePos = 0.0;
  m_hasResume = false;

  Layout();
  m_scroll->Layout();
  m_scroll->FitInside();
}

void VodInfoMovies::SetVod(const xtream::XtreamDatabase::VodStream &vod,
                           const std::string &infoJson,
                           const std::string &playlistName,
                           const xtream::XtreamDatabase::PlaybackPosition &playbackPos) {
  m_streamId = vod.streamId;
  m_playlistName = playlistName;
  m_posterUrl = vod.posterUrl;
  m_posterBitmap = wxBitmap();
  m_trailerUrl.clear();

  m_resumePos = 0.0;
  m_hasResume = false;
  if (playbackPos.hasPosition() && !playbackPos.finished &&
      playbackPos.position >= 10.0) {
    m_resumePos = playbackPos.position;
    m_hasResume = true;
  }

  m_titleText->SetLabel(vod.name.empty() ? _U("(Untitled)") : Str(vod.name));

  const xtream::InfoFields fields = xtream::ParseInfoJson(infoJson);

  // ★ rating · year · genre
  // Year: fields.year (info) → vod.year (из get_vod_streams/backfill).
  wxString info;
  const double rating = fields.rating > 0.0 ? fields.rating : vod.rating;
  const std::string year =
      !fields.year.empty() ? fields.year : vod.year;
  if (rating > 0.0)
    info = wxString::Format("\xE2\x98\x85 %.1f", rating);
  if (!year.empty()) {
    if (!info.IsEmpty())
      info += " \xC2\xB7 ";
    info += Str(year);
  }
  if (!fields.genre.empty()) {
    if (!info.IsEmpty())
      info += " \xC2\xB7 ";
    info += Str(fields.genre);
  }
  m_infoText->SetLabel(info);
  if (info.IsEmpty())
    m_infoText->Hide();
  else
    m_infoText->Show();

  // Duration: …
  const wxString dur = FormatDuration(fields.duration);
  if (dur.IsEmpty()) {
    m_durationText->SetLabel("");
    m_durationText->Hide();
  } else {
    m_durationText->SetLabel(_U("Duration:") + " " + dur);
    m_durationText->Show();
  }

  ApplyInfoFields(fields);

  m_playBtn->Enable(m_streamId > 0);

  if (m_hasResume) {
    m_playBtn->SetLabel(wxString::FromUTF8("\xE2\x96\xB6 ") +
                        wxString::Format(_U("Continue from %s"),
                                         FormatTimeShort(m_resumePos)));
    if (m_playFromBeginningBtn)
      m_playFromBeginningBtn->Show();
  } else {
    m_playBtn->SetLabel(wxString::FromUTF8("\xE2\x96\xB6 ") + _U("Play"));
    if (m_playFromBeginningBtn)
      m_playFromBeginningBtn->Hide();
  }

  UpdatePoster();

  Layout();
  m_scroll->Layout();
  m_scroll->FitInside();
  RewrapTexts();
}

void VodInfoMovies::ApplyInfoFields(const xtream::InfoFields &fields) {
  if (!fields.director.empty()) {
    m_directorText->SetLabel(_U("Director:") + " " + Str(fields.director));
    m_directorText->Show();
  } else {
    m_directorText->Hide();
  }

  if (!fields.cast.empty()) {
    m_castText->SetLabel(_U("Cast:") + " " + Str(fields.cast));
    m_castText->Show();
  } else {
    m_castText->Hide();
  }

  if (!fields.plot.empty()) {
    m_plotText->SetLabel(Str(fields.plot));
    m_plotHeader->Show();
    m_plotText->Show();
  } else {
    m_plotHeader->Hide();
    m_plotText->Hide();
  }

  if (!fields.youtubeTrailer.empty()) {
    m_trailerUrl = fields.youtubeTrailer;
    m_trailerBtn->Show();
  } else {
    m_trailerBtn->Hide();
  }
}

void VodInfoMovies::UpdatePoster() {
  const wxSize sz(FromDIP(kPosterW), FromDIP(kPosterH));

  // Fallback сразу — останется на экране, если картинки нет/не грузится.
  wxString name = m_titleText ? m_titleText->GetLabel() : wxString();
  if (name == _U("(Untitled)"))
    name.clear();
  m_posterBitmap = xtream::MakePosterFallback(sz, name);
  m_poster->SetBitmap(m_posterBitmap);

  if (m_posterUrl.empty() || m_playlistName.empty() || m_streamId <= 0 ||
      !PostersAllowedByOwner(this)) {
    return; // fallback остаётся
  }

  const wxColour bg = wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE);
  const double cs = GetContentScale(this);
  const int physW = std::max(1, static_cast<int>(std::round(sz.x * cs)));
  const int physH = std::max(1, static_cast<int>(std::round(sz.y * cs)));
  const int scale100 = std::max(100, static_cast<int>(std::round(cs * 100.0)));

  const std::string mediaKey = "vod:" + std::to_string(m_streamId);

  auto cached = LogoCache::GetCachedPosterPtr(LogoCache::MakePosterKey(
      m_playlistName, mediaKey, m_posterUrl, physW, physH, scale100));

  if (cached && cached->IsOk()) {
    wxImage img = cached->ConvertToImage();
    if (img.IsOk()) {
      img.Rescale(sz.x, sz.y, wxIMAGE_QUALITY_HIGH);
      m_posterBitmap = wxBitmap(img);
      m_poster->SetBitmap(m_posterBitmap);
      return;
    }
    m_posterBitmap = *cached;
    m_poster->SetBitmap(m_posterBitmap);
    Layout();
    return;
  }

  LogoCache::GetPosterAsync(
      m_playlistName, mediaKey, m_posterUrl, physW, physH, bg,
      [this, sz, streamId = m_streamId](LogoCache::LogoBitmapPtr bmp) {
        if (this->IsBeingDeleted())
          return;
        if (m_streamId != streamId)
          return; // пользователь уже выбрал другой фильм
        if (!bmp || !bmp->IsOk())
          return; // fallback остаётся
        wxImage img = bmp->ConvertToImage();
        if (!img.IsOk())
          return; // fallback остаётся
        img.Rescale(sz.x, sz.y, wxIMAGE_QUALITY_HIGH);
        m_posterBitmap = wxBitmap(img);
        m_poster->SetBitmap(m_posterBitmap);
        Layout();
      },
      cs);
}

void VodInfoMovies::OnSize(wxSizeEvent &evt) {
  evt.Skip();
  RewrapTexts();
}

void VodInfoMovies::RewrapTexts() {
  if (!m_scroll)
    return;

  const int clientW = m_scroll->GetClientSize().GetWidth();
  if (clientW <= 0)
    return;

  const int maxWidth = clientW - FromDIP(20) - FromDIP(4); // left + right margins
  if (maxWidth < FromDIP(80))
    return;

  xtream::WrapTextToSizer(m_plotText, maxWidth);
  xtream::WrapTextToSizer(m_castText, maxWidth);
  xtream::WrapTextToSizer(m_directorText, maxWidth);
  xtream::WrapTextToSizer(m_infoText, maxWidth);

  m_scroll->Layout();
  m_scroll->FitInside();
}

void VodInfoMovies::OnPlay(wxCommandEvent &) {
  if (m_streamId <= 0)
    return;
  if (m_onPlay)
    m_onPlay(m_streamId, /*fromBeginning=*/false);
}

void VodInfoMovies::OnPlayFromBeginning(wxCommandEvent &) {
  if (m_streamId <= 0)
    return;
  if (m_onPlay)
    m_onPlay(m_streamId, /*fromBeginning=*/true);
}

void VodInfoMovies::OnTrailer(wxCommandEvent &) {
  if (m_trailerUrl.empty())
    return;
  const wxString url = xtream::NormalizeTrailerUrl(m_trailerUrl);
  if (!url.IsEmpty())
    wxLaunchDefaultBrowser(url);
}
