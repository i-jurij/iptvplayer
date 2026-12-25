#include "ConfigManager.h"
#include "IconManager.h"
#include "LogControl.h"
#include "MainFrame.h"
#include "SettingsDialog.h"
#include "UpdateAllThread.h"
#include "UpdateOneThread.h"
#include "Utils.h"
#include "version.h"
#include "xtream/SeriesPanel.h"

#include <wx/dialog.h>
#include <wx/filename.h>
#include <wx/filesys.h>
#include <wx/hyperlink.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/statline.h>
#include <wx/stattext.h>
#include <wx/utils.h>

void MainFrame::onSettings(wxCommandEvent &WXUNUSED(event)) {
  SettingsDialog dlg(this, getConfigManager());
  dlg.ShowModal();
}

void MainFrame::onQuit(wxCommandEvent &WXUNUSED(event)) {
  Close(true);
}

void MainFrame::OnCloseWindow(wxCloseEvent &evt) {
  if (m_closing) {
    evt.Skip();
    return;
  }
  m_closing = true;

  FlushPlaybackPosition(true);
  // Позиция локального файла — до teardown GUI/конфига, без опоры на
  // доступность wxTheApp в деструкторе VideoPanel.
  if (m_videoPanel)
    m_videoPanel->FlushResumePosition(true);

  if (IsShown()) {
    Hide();
    Update();
    wxYield();
  }

  evt.Skip();
}

void MainFrame::onAbout(wxCommandEvent &WXUNUSED(event)) {
  wxString msg = wxString::Format(
      _U("IPTV Player %s\n"
         "Commit: %s\n\n"
         "A IPTV player with XTREAM and EPG support.\n"
         "Built with wxWidgets, libmpv, SQLite, curl, expat, zlib.\n\n"
         "GitHub: https://github.com/i-jurij/iptvplayer\n\n"),
      IPTVPLAYER_VERSION_FULL,
      IPTVPLAYER_GIT_COMMIT[0] ? IPTVPLAYER_GIT_COMMIT : "unknown");

  wxString detailsPath = FindAppDataFile("about.html");

  // Fallback: файла нет — старое поведение, без ссылки.
  if (detailsPath.IsEmpty()) {
    showInfo(this, msg, _U("About IPTV Player"));
    return;
  }

  wxDialog dlg(this, wxID_ANY, _U("About IPTV Player"), wxDefaultPosition,
               wxDefaultSize, wxDEFAULT_DIALOG_STYLE);

  auto *top = new wxBoxSizer(wxVERTICAL);

  auto *text = new wxStaticText(&dlg, wxID_ANY, msg);
  top->Add(text, 0, wxALL, FromDIP(12));

  top->Add(new wxStaticLine(&dlg), 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(12));

  auto *row = new wxBoxSizer(wxHORIZONTAL);
  auto *label = new wxStaticText(&dlg, wxID_ANY, _U("Details:"));
  row->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));

  auto *link = new wxHyperlinkCtrl(
      &dlg, wxID_ANY, wxFileName(detailsPath).GetFullName(), detailsPath);
  link->Bind(wxEVT_HYPERLINK, [detailsPath](wxHyperlinkEvent &) {
    wxString url = wxFileSystem::FileNameToURL(wxFileName(detailsPath));
    if (!wxLaunchDefaultBrowser(url)) {
      LOG_WARN("About: не удалось открыть %s", detailsPath.c_str());
    }
  });
  row->Add(link, 0, wxALIGN_CENTER_VERTICAL);

  top->Add(row, 0, wxALL, FromDIP(12));

  auto *btns = dlg.CreateButtonSizer(wxOK);
  if (btns)
    top->Add(btns, 0, wxEXPAND | wxALL, FromDIP(8));

  dlg.SetSizerAndFit(top);
  dlg.CentreOnParent();
  dlg.ShowModal();
}

void MainFrame::OnEpgProgress(const EpgProgressInfo &info) {
  bool isActive = (info.stage != EpgProgressStage::None &&
                   info.stage != EpgProgressStage::Done &&
                   info.stage != EpgProgressStage::Cancelled &&
                   info.stage != EpgProgressStage::Error);

  if (isActive) {
    // Gauge — часть chrome. При скрытом UI (fullscreen, автоскрытие)
    // не показываем: иначе он «протекает» поверх видео и отвлекает.
    // При показанном UI — обычное поведение.
    const bool uiVisible =
        !m_videoPanel || m_videoPanel->IsControlsVisible();

    if (uiVisible && !m_gaugeTop->IsShown()) {
      m_gaugeTop->Show();
      m_gaugeTop->SetMinSize(wxSize(-1, FromDIP(20)));
      if (m_gaugeTop->GetParent()) {
        m_gaugeTop->GetParent()->Layout();
      }
      m_gaugeTop->Refresh();
    }

    m_gaugeOwner = GaugeOwner::Epg;
    m_gaugeTop->SetRange(100);

    if (info.percent >= 0) {
      int percent = info.percent;
      if (info.stage == EpgProgressStage::Downloading && info.totalBytes > 0) {
        percent =
            static_cast<int>((info.downloadedBytes / info.totalBytes) * 100);
      }
      if (percent < 0)
        percent = 0;
      if (percent > 100)
        percent = 100;
      m_gaugeTop->SetValue(percent);
    } else {
      m_gaugeTop->Pulse();
    }

    // Панель 0: краткое действие
    wxString brief;
    switch (info.stage) {
    case EpgProgressStage::Downloading:
      brief = _U("EPG: Downloading");
      break;
    case EpgProgressStage::Extracting:
      brief = _U("EPG: Extracting");
      break;
    case EpgProgressStage::Parsing:
      brief = _U("EPG: Parsing");
      break;
    case EpgProgressStage::Saving:
      brief = _U("EPG: Saving to database");
      break;
    case EpgProgressStage::Matching:
      brief = _U("EPG: Matching channels");
      break;
    default:
      brief = _U("EPG: ") + wxString::FromUTF8(info.stageText);
      break;
    }
    SetStatusText(brief, 0);

    // Панель 1: детали
    wxString details = wxString::FromUTF8(info.stageText);
    if (info.stage == EpgProgressStage::Downloading && info.totalBytes > 0) {
      double downloadedMB = info.downloadedBytes / (1024.0 * 1024.0);
      double totalMB = info.totalBytes / (1024.0 * 1024.0);
      double speedKB = info.speedBytesPerSec / 1024.0;
      details += wxString::Format(_U(" (%.1f MB / %.1f MB, %.1f KB/s)"),
                                  downloadedMB, totalMB, speedKB);
    } else if (info.stage == EpgProgressStage::Matching) {
      wxString parts;
      if (info.totalChannels > 0) {
        parts += wxString::Format(_U("Channels %d/%d"), info.matched,
                                  info.totalChannels);
      }
      if (info.favoritesTotal > 0) {
        if (!parts.IsEmpty())
          parts += ", ";
        parts += wxString::Format(_U("Favorites %d/%d"),
                                  info.favoritesMatched,
                                  info.favoritesTotal);
      }
      if (!parts.IsEmpty()) {
        details += " (" + parts + ")";  // разделители, не текст
      } else if (info.percent >= 0) {
        details += wxString::Format(" (%d%%)", info.percent);  // только цифры
      }
    } else if (info.percent >= 0) {
      details += wxString::Format(" (%d%%)", info.percent);  // только цифры
    }
    SetStatusText(details, 1);
  } else {
    if (m_gaugeOwner == GaugeOwner::Epg) {
      m_gaugeOwner = GaugeOwner::None;
      if (m_gaugeTop->IsShown()) {
        m_gaugeTop->Hide();
        m_gaugeTop->SetValue(0);
        if (m_gaugeTop->GetParent()) {
          m_gaugeTop->GetParent()->Layout();
        }
      }
    }

    // Статус-бар завершения
    if (info.stage == EpgProgressStage::Done) {
      if (info.totalChannels == 0 && info.favoritesTotal == 0) {
        SetStatusText(_U("EPG: no channels matched"), 0);
        SetStatusText("", 1);
      } else {
        SetStatusText(_U("EPG Matching Done"), 0);
        wxString parts;
        if (info.totalChannels > 0) {
          parts += wxString::Format(_U("Channels %d/%d"), info.matched,
                                    info.totalChannels);
        }
        if (info.favoritesTotal > 0) {
          if (!parts.IsEmpty())
            parts += ", ";
          parts += wxString::Format(_U("Favorites %d/%d"),
                                    info.favoritesMatched,
                                    info.favoritesTotal);
        }
        SetStatusText(parts, 1);
      }
    } else if (info.stage == EpgProgressStage::Cancelled) {
      SetStatusText(_U("EPG cancel"), 0);            // опечатка исправлена
      SetStatusText(_U("EPG update cancelled"), 1);
    } else if (info.stage == EpgProgressStage::Error) {
      SetStatusText(_U("EPG error"), 0);
      SetStatusText(wxString::FromUTF8(info.errorMessage), 1);
    } else {
      SetStatusText("", 0);
      SetStatusText("", 1);
    }

    // Обновляем панели EPG (каналы и избранное)
    if (m_epgChannels && m_epgChannels->HasChannel()) {
      m_epgChannels->LoadProgramsForChannel(
          m_epgChannels->GetCurrentChannelId(),
          m_epgChannels->GetCurrentDate());
    }
    if (m_epgFavorites && m_epgFavorites->HasChannel()) {
      m_epgFavorites->LoadProgramsForChannel(
          m_epgFavorites->GetCurrentChannelId(),
          m_epgFavorites->GetCurrentDate());
    }
  }
}

void MainFrame::OnEpgDebounceTimer(wxTimerEvent &) {
  if (m_epgPendingPanel) {
    m_epgPendingPanel->SetChannel(m_epgPendingChannel);
    m_epgPendingPanel = nullptr;
  }
}

void MainFrame::OnEpgToggle(wxCommandEvent &) {
  // Ленивое создание панели источников EPG при первом входе на вкладку.
  EnsureEpgSourcesPanel();

  if (m_videoPanel)
    m_videoPanel->SetTabActive(false);

  ToggleHeaderGroup(m_btnEpg);

  if (m_epgPageIdx != wxNOT_FOUND)
    m_notebook->SetSelection(m_epgPageIdx);
}

void MainFrame::OnGlobalCharHook(wxKeyEvent &evt) {
  int key = evt.GetKeyCode();

  // Ctrl+F — фокус в поиск текущей вкладки (Stage 7.1b)
  if (evt.ControlDown() && (key == 'f' || key == 'F')) {
    FocusCurrentSearch();
    evt.Skip(false);
    return;
  }

  // ESC – выход из fullscreen (если он активен)
  if (key == WXK_ESCAPE) {
    // TypeAheadSearch перехватывает ESC в своих виджетах и не передаёт дальше,
    // поэтому здесь ESC не дойдёт, если фокус в поиске.
    if (m_videoPanel && m_videoPanel->IsFullscreen()) {
      m_videoPanel->ToggleFullscreen();
      evt.Skip(false);
      return;
    }
  }
  // F/F – переключение fullscreen
  else if (key == 'f' || key == 'F') {
    if (m_videoPanel) {
      bool isFullscreen = m_videoPanel->IsFullscreen();
      bool isVideoPage = IsVideoPageActive();

      // Если fullscreen уже включён – выключаем всегда (с любой страницы)
      if (isFullscreen) {
        m_videoPanel->ToggleFullscreen();
        evt.Skip(false);
        return;
      }
      // Если fullscreen выключен – включаем только на Video
      else if (isVideoPage) {
        m_videoPanel->ToggleFullscreen();
        evt.Skip(false);
        return;
      }
    }
  }

  evt.Skip();
}

void MainFrame::OnFavoritesMatchDone(wxCommandEvent &evt) {
  int matched = evt.GetInt();
  int total = evt.GetExtraLong();
  LOG_DEBUG("Favorites match done: %d/%d", matched, total);

  if (m_epgFavorites && m_epgFavorites->IsActive() &&
      m_epgFavorites->HasChannel()) {
    // Обновляем EPG для текущего канала в избранном
    m_epgFavorites->LoadProgramsForChannel(
        m_epgFavorites->GetCurrentChannelId(),
        m_epgFavorites->GetCurrentDate());
  }
}
