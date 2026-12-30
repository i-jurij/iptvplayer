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

class VodInfoMovies : public wxPanel {
public:
  explicit VodInfoMovies(wxWindow *parent);

  void SetVod(const xtream::XtreamDatabase::VodStream &vod,
              const std::string &infoJson, const std::string &playlistName,
              const xtream::XtreamDatabase::PlaybackPosition &playbackPos = {});
  void Clear();

  // Status overlay ("Loading…", error) rendered in the plot block.
  // Cleared by the next SetVod()/Clear().
  void ShowStatusMessage(const wxString &msg);

   using PlayCallback = std::function<void(int64_t streamId,
                                           bool fromBeginning)>;
   void SetPlayCallback(PlayCallback cb) { m_onPlay = std::move(cb); }

   void SetPlayTrailerCallback(xtream::PlayTrailerCallback cb) {
     m_onPlayTrailer = std::move(cb);
   }

private:
  void BuildUi();
  void UpdatePoster();
  void ApplyInfoFields(const xtream::InfoFields &fields);
  void OnSize(wxSizeEvent &evt);
  void OnPlay(wxCommandEvent &evt);
  void OnPlayFromBeginning(wxCommandEvent &evt);
  void OnTrailer(wxCommandEvent &evt);
  void RewrapTexts();

  wxScrolledWindow *m_scroll = nullptr;
  wxStaticBitmap *m_poster = nullptr;
  wxStaticText *m_titleText = nullptr;
  wxStaticText *m_infoText = nullptr;      // ★ rating · year · genre
  wxStaticText *m_durationText = nullptr;  // "Duration: <…>"
  wxStaticText *m_directorText = nullptr;
  wxStaticText *m_castText = nullptr;
  wxStaticText *m_plotHeader = nullptr;
  wxStaticText *m_plotText = nullptr;
  wxButton *m_playBtn = nullptr;
  wxButton *m_playFromBeginningBtn = nullptr;
  wxButton *m_trailerBtn = nullptr;

  std::string m_playlistName;
  int64_t m_streamId = 0;
  double m_resumePos = 0.0;
  bool m_hasResume = false;
  std::string m_posterUrl;
  wxBitmap m_posterBitmap;
   std::string m_trailerUrl;
   PlayCallback m_onPlay;
   xtream::PlayTrailerCallback m_onPlayTrailer;

  static constexpr int kPosterW = 220;
  static constexpr int kPosterH = 330;
};
