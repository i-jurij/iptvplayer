#pragma once

#include "xtream/VodInfoCommon.h"
#include "xtream/XtreamDatabase.h"

#include <cstdint>
#include <functional>
#include <string>

#include <wx/bitmap.h>
#include <wx/panel.h>

class wxButton;
class wxScrolledWindow;
class wxStaticBitmap;
class wxStaticText;

class VodInfoSeries : public wxPanel {
public:
  struct ResumeInfo {
    bool hasResume = false;
    int season = 1;
    int episode = 1;
  };

  explicit VodInfoSeries(wxWindow *parent);

  void SetSeries(const xtream::XtreamDatabase::Series &series,
                 const std::string &infoJson,
                 const std::string &playlistName,
                 const ResumeInfo &resume);
  void Clear();

  // Status overlay ("Loading…", error) rendered in the plot block.
  // Cleared by the next SetSeries()/Clear().
  void ShowStatusMessage(const wxString &msg);

  using PlayEpisodeCallback = std::function<void(
      int64_t seriesId, int season, int episodeNum, bool fromBeginning)>;
  void SetPlayEpisodeCallback(PlayEpisodeCallback cb) {
    m_onPlayEpisode = std::move(cb);
  }

  using SeasonsCallback = std::function<void()>;
  void SetSeasonsCallback(SeasonsCallback cb) {
    m_onSeasons = std::move(cb);
  }

  using PlayTrailerCallback = std::function<void(
      const std::string &url, const std::string &title)>;
  void SetPlayTrailerCallback(PlayTrailerCallback cb) {
    m_onPlayTrailer = std::move(cb);
  }

  void SetSeasonEpisodeCounts(int seasons, int episodes);

private:
  void BuildUi();
  void UpdatePoster();
  void ApplyInfoFields(const xtream::InfoFields &fields);
  void RefreshPlayButtonLabel();
  void OnSize(wxSizeEvent &evt);
  void OnPlayClicked(wxCommandEvent &evt);
  void OnSeasonsClicked(wxCommandEvent &evt);
  void OnTrailerClicked(wxCommandEvent &evt);
  void RewrapTexts();

  wxScrolledWindow *m_scroll = nullptr;
  wxStaticBitmap *m_poster = nullptr;
  wxStaticText *m_titleText = nullptr;
  wxStaticText *m_metaText = nullptr;
  wxStaticText *m_seasonEpisodeText = nullptr;
  wxStaticText *m_genreText = nullptr;
  wxButton *m_playBtn = nullptr;
  wxButton *m_seasonsBtn = nullptr;
  wxStaticText *m_directorText = nullptr;
  wxStaticText *m_castText = nullptr;
  wxStaticText *m_plotHeader = nullptr;
  wxStaticText *m_plotText = nullptr;
  int m_totalSeasons = 0;
  int m_totalEpisodes = 0;
  wxButton *m_trailerBtn = nullptr;

  int64_t m_seriesId = 0;
  std::string m_playlistName;
  std::string m_posterUrl;
  wxBitmap m_posterBitmap;
  std::string m_trailerUrl;
  ResumeInfo m_resume;

  PlayEpisodeCallback m_onPlayEpisode;
  SeasonsCallback m_onSeasons;
  PlayTrailerCallback m_onPlayTrailer;

  static constexpr int kPosterW = 220;
  static constexpr int kPosterH = 330;
};
