#include "xtream/VodInfoSeries.h"

#include "LogControl.h"
#include "LogoCache.h"
#include "MainFrame.h"
#include "Utils_Platform.h"
#include "Utils_UI.h"

#include <wx/button.h>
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

bool PostersAllowedByOwner(const wxWindow *w) {
  wxWindow *tlw = wxGetTopLevelParent(const_cast<wxWindow *>(w));
  const MainFrame *mf = dynamic_cast<const MainFrame *>(tlw);
  return mf ? mf->AreLogosEnabled() : true;
}

wxString Str(const std::string &s) { return wxString::FromUTF8(s); }

} // namespace

VodInfoSeries::VodInfoSeries(wxWindow *parent) : wxPanel(parent) {
  BuildUi();
  Clear();
}

void VodInfoSeries::BuildUi() {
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

  m_metaText = new wxStaticText(m_scroll, wxID_ANY, "");
  sizer->Add(m_metaText, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  m_seasonEpisodeText = new wxStaticText(m_scroll, wxID_ANY, "");
  sizer->Add(m_seasonEpisodeText, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  m_genreText = new wxStaticText(m_scroll, wxID_ANY, "");
  {
    wxFont f = m_genreText->GetFont();
    f.SetWeight(wxFONTWEIGHT_BOLD);
    m_genreText->SetFont(f);
  }
  sizer->Add(m_genreText, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  // Play + Seasons row (between genre and director).
  auto *btnRow = new wxBoxSizer(wxHORIZONTAL);

  m_playBtn =
      new wxButton(m_scroll, wxID_ANY,
                   wxString::FromUTF8("\xE2\x96\xB6 ") + _U("Watch S1 E1"));
  m_playBtn->Bind(wxEVT_BUTTON, &VodInfoSeries::OnPlayClicked, this);
  btnRow->Add(m_playBtn, 0, wxRIGHT, FromDIP(8));

  m_seasonsBtn = new wxButton(m_scroll, wxID_ANY, _U("Seasons / Episodes"));
  m_seasonsBtn->Bind(wxEVT_BUTTON, &VodInfoSeries::OnSeasonsClicked, this);
  btnRow->Add(m_seasonsBtn, 0);

  sizer->Add(btnRow, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  m_directorText = new wxStaticText(m_scroll, wxID_ANY, "");
  {
    wxFont f = m_directorText->GetFont();
    f.SetWeight(wxFONTWEIGHT_BOLD);
    m_directorText->SetFont(f);
  }
  sizer->Add(m_directorText, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  m_castText = new wxStaticText(m_scroll, wxID_ANY, "");
  {
    wxFont f = m_castText->GetFont();
    f.SetWeight(wxFONTWEIGHT_BOLD);
    m_castText->SetFont(f);
  }
  sizer->Add(m_castText, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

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
  m_trailerBtn->Bind(wxEVT_BUTTON, &VodInfoSeries::OnTrailerClicked, this);
  m_trailerBtn->Hide();
  sizer->Add(m_trailerBtn, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

  m_scroll->SetSizer(sizer);
  m_scroll->FitInside();
  m_scroll->SetScrollRate(0, 10);

  outer->Add(m_scroll, 1, wxEXPAND);
  SetSizer(outer);

  Bind(wxEVT_SIZE, &VodInfoSeries::OnSize, this);
}

void VodInfoSeries::Clear() {
  m_seriesId = 0;
  m_playlistName.clear();
  m_posterUrl.clear();
  m_posterBitmap = wxBitmap();
  m_trailerUrl.clear();
  m_resume = ResumeInfo{};

  m_poster->SetBitmap(wxBitmap());
  m_titleText->SetLabel(_U("Select a series"));
  m_metaText->SetLabel("");
  m_seasonEpisodeText->SetLabel("");
  m_genreText->SetLabel("");
  m_genreText->Hide();
  m_playBtn->SetLabel(wxString::FromUTF8("\xE2\x96\xB6 ") + _U("Watch S1 E1"));
  m_playBtn->Disable();
  m_seasonsBtn->Disable();
  m_directorText->SetLabel("");
  m_directorText->Hide();
  m_castText->SetLabel("");
  m_castText->Hide();
  m_plotHeader->Hide();
  m_plotText->SetLabel("");
  m_plotText->Hide();
  m_seasonEpisodeText->Hide();
  m_trailerBtn->Hide();

  Layout();
  m_scroll->Layout();
  m_scroll->FitInside();
}

void VodInfoSeries::SetSeries(
    const xtream::XtreamDatabase::Series &series, const std::string &infoJson,
    const std::string &playlistName, const ResumeInfo &resume) {
  m_seriesId = series.seriesId;
  m_playlistName = playlistName;
  m_posterUrl = series.coverUrl;
  m_posterBitmap = wxBitmap();
  m_trailerUrl.clear();
  m_resume = resume;

  m_titleText->SetLabel(series.name.empty() ? _U("(Untitled)")
                                            : Str(series.name));

  const xtream::InfoFields fields = xtream::ParseInfoJson(infoJson);

  // Line 1: Rating + Year + Genre.
  wxString meta;
  const double rating = fields.rating > 0.0 ? fields.rating : series.rating;
  if (rating > 0.0)
    meta += wxString::Format(_U("Rating: %.1f"), rating);

  if (!series.releaseDate.empty()) {
    if (!meta.IsEmpty())
      meta += "  \xC2\xB7  ";
    const std::string &rd = series.releaseDate;
    if (rd.size() >= 4)
      meta += Str(rd.substr(0, 4));
    else
      meta += Str(rd);
  }

  if (!fields.genre.empty()) {
    if (!meta.IsEmpty())
      meta += "  \xC2\xB7  ";
    meta += _U("Genre:") + " " + Str(fields.genre);
  }
  m_metaText->SetLabel(meta);

  // Line 2: Seasons/episodes + duration.
  const int seasons = m_totalSeasons;
  const int episodes = m_totalEpisodes;
  wxString seasonEpisode;
  if (seasons > 0) {
    seasonEpisode += wxString::Format(_U("%d seasons"), seasons);
  }
  if (episodes > 0) {
    if (!seasonEpisode.IsEmpty())
      seasonEpisode += ", ";
    seasonEpisode += wxString::Format(_U("%d episodes"), episodes);
  }
  if (!fields.episodeRunTime.empty()) {
    if (!seasonEpisode.IsEmpty())
      seasonEpisode += "  \xC2\xB7  ";
    seasonEpisode += Str(fields.episodeRunTime) + _U(" min/episode");
  }

  if (!seasonEpisode.IsEmpty()) {
    m_seasonEpisodeText->SetLabel(seasonEpisode);
    m_seasonEpisodeText->Show();
  } else {
    m_seasonEpisodeText->SetLabel("");
    m_seasonEpisodeText->Hide();
  }

  ApplyInfoFields(fields);
  RefreshPlayButtonLabel();

  m_playBtn->Enable(m_seriesId > 0);
  m_seasonsBtn->Enable(m_seriesId > 0);

  UpdatePoster();

  Layout();
  m_scroll->Layout();
  m_scroll->FitInside();
  RewrapTexts();
}

void VodInfoSeries::ApplyInfoFields(const xtream::InfoFields &fields) {
  // Genre is shown in meta line (SetSeries), not here.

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

void VodInfoSeries::RefreshPlayButtonLabel() {
  if (m_seriesId <= 0) {
    m_playBtn->SetLabel(wxString::FromUTF8("\xE2\x96\xB6 ") +
                        _U("Watch S1 E1"));
    return;
  }
  if (m_resume.hasResume) {
    m_playBtn->SetLabel(wxString::FromUTF8("\xE2\x96\xB6 ") +
                        wxString::Format(_U("Continue S%d E%d"),
                                         m_resume.season, m_resume.episode));
  } else {
    m_playBtn->SetLabel(wxString::FromUTF8("\xE2\x96\xB6 ") +
                        _U("Watch S1 E1"));
  }
}

void VodInfoSeries::UpdatePoster() {
  const wxSize sz(FromDIP(kPosterW), FromDIP(kPosterH));

  wxString name = m_titleText ? m_titleText->GetLabel() : wxString();
  if (name == _U("(Untitled)"))
    name.clear();
  m_posterBitmap = xtream::MakePosterFallback(sz, name);
  m_poster->SetBitmap(m_posterBitmap);

  if (m_posterUrl.empty() || m_playlistName.empty() || m_seriesId <= 0 ||
      !PostersAllowedByOwner(this)) {
    return;
  }

  const wxColour bg = wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE);
  const double cs = GetContentScale(this);
  const int physW = std::max(1, static_cast<int>(std::round(sz.x * cs)));
  const int physH = std::max(1, static_cast<int>(std::round(sz.y * cs)));
  const int scale100 = std::max(100, static_cast<int>(std::round(cs * 100.0)));

  const std::string mediaKey = "series:" + std::to_string(m_seriesId);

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
      [this, sz, seriesId = m_seriesId](LogoCache::LogoBitmapPtr bmp) {
        if (this->IsBeingDeleted())
          return;
        if (m_seriesId != seriesId)
          return; // пользователь уже выбрал другой сериал
        if (!bmp || !bmp->IsOk())
          return;
        wxImage img = bmp->ConvertToImage();
        if (!img.IsOk())
          return;
        img.Rescale(sz.x, sz.y, wxIMAGE_QUALITY_HIGH);
        m_posterBitmap = wxBitmap(img);
        m_poster->SetBitmap(m_posterBitmap);
        Layout();
      },
      cs);
}

void VodInfoSeries::SetSeasonEpisodeCounts(int seasons, int episodes) {
  m_totalSeasons = seasons;
  m_totalEpisodes = episodes;
}

void VodInfoSeries::OnSize(wxSizeEvent &evt) {
  evt.Skip();
  RewrapTexts();
}

// Helper: wrap text to fit within maxWidth, return required height.
void VodInfoSeries::RewrapTexts() {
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
  xtream::WrapTextToSizer(m_genreText, maxWidth);

  m_scroll->Layout();
  m_scroll->FitInside();
}

void VodInfoSeries::OnPlayClicked(wxCommandEvent &) {
  if (m_seriesId <= 0)
    return;
  if (m_onPlayEpisode)
    m_onPlayEpisode(m_seriesId, m_resume.season, m_resume.episode,
                    /*fromBeginning=*/false);
}

void VodInfoSeries::OnSeasonsClicked(wxCommandEvent &) {
  if (m_seriesId <= 0)
    return;
  if (m_onSeasons)
    m_onSeasons();
}

void VodInfoSeries::OnTrailerClicked(wxCommandEvent &) {
  if (m_trailerUrl.empty())
    return;
  const wxString url = xtream::NormalizeTrailerUrl(m_trailerUrl);
  if (url.IsEmpty())
    return;
  if (m_onPlayTrailer)
    m_onPlayTrailer(std::string(url.utf8_str().data()),
                    std::string(m_titleText->GetLabel().utf8_str().data()));
}
