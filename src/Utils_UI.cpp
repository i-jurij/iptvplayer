#include "Utils_UI.h"

#include "Utils_Platform.h"   // ShouldUseDarkColors

#include <wx/dcclient.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>
#include <wx/statbox.h>
#include <wx/thread.h>
#include <wx/tokenzr.h>
#include <wx/filename.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>

// ============================================================================
// MeasureWrappedTextHeight
// ============================================================================
int MeasureWrappedTextHeight(wxWindow *parent, const wxString &text,
                             int wrapWidth, const wxFont &font) {
  wxClientDC dc(parent);
  dc.SetFont(font);
  const int lineHeight = dc.GetCharHeight();

  int totalHeight = 0;
  wxStringTokenizer tok(text, "\n", wxTOKEN_RET_EMPTY_ALL);
  while (tok.HasMoreTokens()) {
    wxString para = tok.GetNextToken();
    para.Replace("\r", "");

    if (para.IsEmpty()) {
      totalHeight += lineHeight;
      continue;
    }

    while (!para.IsEmpty()) {
      const int len = static_cast<int>(para.length());
      int fitLen = 0;
      for (int i = 1; i <= len; ++i) {
        int w = 0, h = 0;
        dc.GetTextExtent(para.Left(i), &w, &h);
        if (w > wrapWidth)
          break;
        fitLen = i;
      }
      if (fitLen <= 0)
        fitLen = 1;

      if (fitLen < len) {
        int lastSpace = para.Left(fitLen + 1).Find(' ', true);
        if (lastSpace > 0)
          fitLen = lastSpace;
      }

      para = para.Mid(fitLen);
      para.Trim(false);
      totalHeight += lineHeight;
    }
  }
  return totalHeight;
}

// ============================================================================
// Диалоги
// ============================================================================
void showError(wxWindow *parent, const wxString &message,
               const wxString &title) {
  if (wxIsMainThread()) {
    wxMessageBox(message, title, wxOK | wxICON_ERROR, parent);
  } else {
    wxTheApp->CallAfter([parent, message, title]() {
      wxMessageBox(message, title, wxOK | wxICON_ERROR, parent);
    });
  }
}

// ============================================================================
// Widget helpers
// ============================================================================
wxStaticBoxSizer *AddSectionHeader(wxWindow *parent, wxSizer *parentSizer,
                                   const wxString &text, int border) {
  auto *box = new wxStaticBox(parent, wxID_ANY, text);
  auto *boxSizer = new wxStaticBoxSizer(box, wxVERTICAL);
  parentSizer->Add(boxSizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM,
                   border);
  return boxSizer;
}

void showInfo(wxWindow *parent, const wxString &message,
              const wxString &caption) {
  if (wxIsMainThread()) {
    wxMessageBox(message, caption, wxOK | wxICON_INFORMATION, parent);
  } else {
    wxTheApp->CallAfter([parent, message, caption]() {
      wxMessageBox(message, caption, wxOK | wxICON_INFORMATION, parent);
    });
  }
}

// ============================================================================
// Форматирование времени
// ============================================================================
wxString formatTimestamp(std::time_t timestamp) {
  if (timestamp == 0)
    return "-";
  std::tm *timeInfo = std::localtime(&timestamp);
  if (!timeInfo)
    return "-";
  std::ostringstream oss;
  oss << std::put_time(timeInfo, "%Y-%m-%d %H:%M:%S");
  return wxString(oss.str());
}

std::string FormatLocalTime(time_t t, const wxString &format) {
  if (t <= 0)
    return "";

  struct tm tm_local;
#ifdef _WIN32
  if (localtime_s(&tm_local, &t) != 0)
    return "";
#else
  if (localtime_r(&t, &tm_local) == nullptr)
    return "";
#endif

  std::string fmt = format.ToUTF8().data();
  char buffer[256];
  size_t len = strftime(buffer, sizeof(buffer), fmt.c_str(), &tm_local);
  if (len == 0)
    return "";
  return std::string(buffer, len);
}

wxString FormatBytes(long long bytes) {
  if (bytes < 0)
    return wxString();
  if (bytes < 1024)
    return wxString::Format("%lld B", bytes);
  const double kb = bytes / 1024.0;
  if (kb < 1024.0)
    return wxString::Format("%.1f KB", kb);
  const double mb = kb / 1024.0;
  if (mb < 1024.0)
    return wxString::Format("%.1f MB", mb);
  const double gb = mb / 1024.0;
  return wxString::Format("%.2f GB", gb);
}

// ============================================================================
// Отображаемые имена
// ============================================================================
wxString MediaDisplayName(const wxString &path, const wxString &name) {
  wxString n = name;
  n.Trim(true).Trim(false);
  if (!n.IsEmpty())
    return n;

  if (path.Find("://") != wxNOT_FOUND) {
    // Хвост URL: режем query/fragment (токены уходят вместе с ним),
    // берём последний сегмент пути.
    wxString s = path.BeforeFirst('?').BeforeFirst('#');
    while (s.EndsWith("/"))
      s.RemoveLast();
    const int slash = s.rfind('/');
    return (slash == wxNOT_FOUND) ? s : s.Mid(slash + 1);
  }

  wxFileName fn(path);
  return fn.GetFullName();
}

// ============================================================================
// DPI / layout
// ============================================================================
double GetContentScale(wxWindow *ctx) {
  if (!ctx)
    return 1.0;
  double cs = ctx->GetContentScaleFactor();
  return cs < 1.0 ? 1.0 : cs;
}

int CardWidthForDisplay(int displayW_Dip) {
  if (displayW_Dip <= 0)
    return 320;
  int w = displayW_Dip / 5;
  return std::clamp(w, 200, 480);
}

CardLayoutInfo ComputeCardLayoutForDisplay(int displayW) {
  CardLayoutInfo L;
  L.cardW = CardWidthForDisplay(displayW);

  const double k = (double)L.cardW / CARD_BASE_W_DIP;
  const int baseCardH = std::max(
      1, (int)std::round((double)L.cardW * CARD_BASE_H_DIP / CARD_BASE_W_DIP));

  L.pad = std::max(2, (int)std::round(4.0 * k));
  L.logoGap = std::max(1, (int)std::round(1.0 * k));

  L.titleH = std::max(20, (int)std::round(24.0 * k));
  L.titleDx = 0;
  L.titleDy = baseCardH;
  L.titleFontPt = std::max(9, (int)std::round(10.0 * k));

  L.cardH = baseCardH + L.titleH;

  const int contentH = baseCardH;

  L.favZoneSize = contentH;
  L.logoZoneLeft = L.pad;
  L.logoZoneRight = L.cardW - L.pad - L.favZoneSize;
  L.logoZoneW = std::max(1, L.logoZoneRight - L.logoZoneLeft - L.logoGap);

  L.logoH = std::max(1, contentH - 2 * L.pad);
  L.starSize = std::max(24, (int)(contentH * 0.6));

  L.logoW = L.logoZoneW;
  L.logoDx = L.logoZoneLeft;
  L.logoDy = L.pad + (contentH - 2 * L.pad - L.logoH) / 2;
  L.starDx = L.logoZoneRight + L.logoGap + (L.favZoneSize - L.starSize) / 2;
  L.starDy = (L.favZoneSize - L.starSize) / 2;

  return L;
}

// ============================================================================
// Палитра карточек и постеров
// ============================================================================
namespace {

UiPalette BuildDarkPalette() {
  UiPalette p;
  p.cardBg = wxColour(60, 63, 65);
  p.cardFallbackFg = wxColour(240, 240, 240);
  p.titleBarBg = wxColour(40, 43, 45);
  p.titleBarFg = wxColour(230, 230, 230);
  p.ratingBadgeBg = wxColour(0, 0, 0, 128);
  p.ratingBadgeFg = wxColour(255, 255, 255);
  p.emptyMessageFg = wxColour(160, 160, 160);
  p.cardFocusBorder = wxColour(140, 140, 140);
  return p;
}

UiPalette BuildLightPalette() {
  UiPalette p;
  p.cardBg = wxColour(200, 200, 200);
  p.cardFallbackFg = wxColour(32, 32, 32);   // CB-эталон
  p.titleBarBg = wxColour(170, 170, 170);
  p.titleBarFg = wxColour(20, 20, 20);
  p.ratingBadgeBg = wxColour(255, 255, 255, 140);
  p.ratingBadgeFg = wxColour(0, 0, 0);
  p.emptyMessageFg = wxColour(120, 120, 120);
  p.cardFocusBorder = wxColour(140, 140, 140);
  return p;
}

} // namespace

const UiPalette &GetUiPalette() {
  static const UiPalette dark = BuildDarkPalette();
  static const UiPalette light = BuildLightPalette();
  return ShouldUseDarkColors() ? dark : light;
}
