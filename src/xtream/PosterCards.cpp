#include "xtream/PosterCards.h"

#include "BookmarkIcon.h"
#include "LogControl.h"
#include "MainFrame.h"
#include "StarIcon.h"
#include "Utils_Platform.h"
#include "Utils_UI.h"

#include <wx/dcbuffer.h>
#include <wx/dcmemory.h>
#include <wx/settings.h>

#include <algorithm>
#include <cmath>

namespace {

// True if posters are allowed by current MainFrame settings.
bool PostersAllowedByOwner(const wxWindow *w) {
  wxWindow *tlw = wxGetTopLevelParent(const_cast<wxWindow *>(w));
  const MainFrame *mf = dynamic_cast<const MainFrame *>(tlw);
  return mf ? mf->AreLogosEnabled() : true;
}

struct PosterLayoutDips {
  int posterW = 0;
  int posterH = 0;
  int titleH = 0;
  int titleFontPt = 10;
  int iconSizeDip = 24;
  int iconMarginDip = 6;
  int iconGapDip = 6;
  int gapX = 14;
  int gapY = 14;
};

PosterLayoutDips ComputePosterLayout(int displayW_Dip) {
  PosterLayoutDips L;
  if (displayW_Dip <= 1920) {
    L.posterW = 220;
    L.posterH = 330;
    L.titleFontPt = 10;
    L.iconSizeDip = 36;    // было 24 (~2x, как starSize в каналах)
    L.iconMarginDip = 8;   // было 6
    L.iconGapDip = 8;      // было 6
  } else if (displayW_Dip <= 2560) {
    L.posterW = 260;
    L.posterH = 390;
    L.titleFontPt = 11;
    L.iconSizeDip = 42;    // было 28
    L.iconMarginDip = 10;  // было 7
    L.iconGapDip = 10;     // было 7
  } else {
    L.posterW = 300;
    L.posterH = 450;
    L.titleFontPt = 12;
    L.iconSizeDip = 48;    // было 32
    L.iconMarginDip = 12;  // было 8
    L.iconGapDip = 12;     // было 8
  }
  L.titleH = 40;
  return L;
}

// Rounded-rect alpha mask for the rating badge: alphaVal inside, 0 outside.
// GDI brushes ignore colour alpha, so the badge is pre-blended into a small
// 32bpp bitmap and drawn via DrawBitmap (AlphaBlend SourceOver) onto the
// tile DIB. Corner radius is tiny (4 DIP), a binary mask is sufficient.
void BuildRoundedAlphaMask(wxImage &img, int r, unsigned char alphaVal) {
  const int w = img.GetWidth();
  const int h = img.GetHeight();
  r = std::max(0, std::min(r, std::min(w, h) / 2));
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const double cx = x + 0.5;
      const double cy = y + 0.5;
      double dx = 0.0, dy = 0.0;
      if (cx < r)
        dx = r - cx;
      else if (cx > w - r)
        dx = cx - (w - r);
      if (cy < r)
        dy = r - cy;
      else if (cy > h - r)
        dy = cy - (h - r);
      img.SetAlpha(x, y,
                   (dx * dx + dy * dy <= double(r) * r) ? alphaVal : 0);
    }
  }
}

Channel ConvertToChannel(const PosterItem &item) {
  Channel ch;
  ch.setName(item.name);
  ch.setLogo(item.posterUrl);
  return ch;
}

} // namespace

PosterCards::PosterCards(wxWindow *parent) : CardsBase(parent) {
  Bind(wxEVT_CONTEXT_MENU, &PosterCards::OnContextMenu, this);
  Bind(wxEVT_KEY_DOWN, &PosterCards::OnKeyDownIntercept, this);
  Bind(wxEVT_LEFT_DCLICK, &PosterCards::OnLeftDClick, this);
  m_favFilled = CreateFilledStarIcon(wxSize(128, 128));
  m_watchFilled = CreateFilledBookmarkIcon(wxSize(128, 128));

  // Пользователь крутит сам — отложенная цель больше не актуальна.
  Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent &evt) {
    m_scrollToIndexOnLayout = -1;
    evt.Skip();
  });
}

void PosterCards::SetItems(const std::vector<PosterItem> &items) {
  std::vector<PosterItem> copy = items;
  SetItems(std::move(copy));
}

void PosterCards::SetItems(std::vector<PosterItem> &&items) {
  m_items = std::move(items);

  // Sync with MainFrame setting: playlist change/Reset must not
  // "revive" posters if their display is disabled.
  m_loadingPaused.store(!PostersAllowedByOwner(this),
                        std::memory_order_relaxed);

  m_requestedPosters.clear();
  RebuildMediaKeyIndex();

  m_channels.clear();
  m_channels.reserve(m_items.size());
  for (const auto &item : m_items)
    m_channels.push_back(ConvertToChannel(item));

  ClearAllCaches(true);

  m_loadMoreInFlight = false;
  m_lastFetchHadMore = false;
  m_scrollToIndexOnLayout = -1; // новый набор — старая цель невалидна

  const int winId = this->GetId();
  CallAfterSafeById(winId, [winId](wxWindow *w) {
    auto *self = dynamic_cast<PosterCards *>(w);
    if (!self)
      return;
    self->UpdateLayout();
    self->InitLRULimits();
    self->Refresh();
  });
}

void PosterCards::AppendItems(const std::vector<PosterItem> &items) {
  if (items.empty())
    return;

  m_items.reserve(m_items.size() + items.size());
  m_channels.reserve(m_channels.size() + items.size());
  for (const auto &item : items) {
    m_items.push_back(item);
    m_channels.push_back(ConvertToChannel(item));
  }
  RebuildMediaKeyIndex();

  m_loadMoreInFlight = false;

  const int winId = this->GetId();
  CallAfterSafeById(winId, [winId](wxWindow *w) {
    auto *self = dynamic_cast<PosterCards *>(w);
    if (!self || self->IsBeingDeleted())
      return;
    self->UpdateLayout();
    self->Refresh();
  });
}

void PosterCards::SortItems(SortComparator comp) {
  if (!comp || m_items.size() < 2)
    return;

  std::sort(m_items.begin(), m_items.end(), comp);

  RebuildMediaKeyIndex();

  m_channels.clear();
  m_channels.reserve(m_items.size());
  for (const auto &item : m_items)
    m_channels.push_back(ConvertToChannel(item));

  // Indices moved — tiles (key=index) no longer match items.
  // ClearAllCaches was unconditional in old UpdateLayout.
  // m_requestedPosters stays: poster key is mediaKey-based, callback
  // finds new index through m_mediaKeyToIndex — dedup preserved.
  ClearAllCaches(true);

  const int winId = this->GetId();
  CallAfterSafeById(winId, [winId](wxWindow *w) {
    auto *self = dynamic_cast<PosterCards *>(w);
    if (!self || self->IsBeingDeleted())
      return;
    self->UpdateLayout();
    self->Refresh();
  });
}

const std::string &PosterCards::GetMediaKey(size_t index) const {
  static const std::string empty;
  if (index >= m_items.size())
    return empty;
  return m_items[index].mediaKey;
}

void PosterCards::RebuildMediaKeyIndex() {
  m_mediaKeyToIndex.clear();
  m_mediaKeyToIndex.reserve(m_items.size());
  for (size_t i = 0; i < m_items.size(); ++i) {
    if (!m_items[i].mediaKey.empty())
      m_mediaKeyToIndex[m_items[i].mediaKey] = i;
  }
}

void PosterCards::RefreshPosterLayout() {
  UpdateLayout();
  InitLRULimits();
  Refresh();
}

void PosterCards::SetTileButtons(const wxString &primaryLabel,
                                 const wxString &secondaryLabel) {
  m_tilePrimaryLabel = primaryLabel;
  m_tileSecondaryLabel = secondaryLabel;
  m_tileStripH = primaryLabel.IsEmpty() ? 0 : kTileStripDip;
  RefreshPosterLayout();
}

void PosterCards::UpdateLayout() {
  // Geometry before recalc. Tiles, icons, and in-flight poster keys
  // depend only on cardW/cardH/iconSizeDip/content scale. logoW/logoH
  // come from the same breakpoints as cardW/cardH, so no separate compare.
  const int oldCardW = m_cardW;
  const int oldCardH = m_cardH;
  const int oldIconSizeDip = m_iconSizeDip;
  const double oldCS = m_contentScale;

  int clientW = GetClientSize().GetWidth();
  if (clientW <= 0)
    clientW = 800;

  int displayW_Dip = clientW;
#if defined(__WXMSW__)
  {
    const double dpiScale = GetDPIScaleFactor();
    if (dpiScale > 1.0)
      displayW_Dip = static_cast<int>(std::round(clientW / dpiScale));
  }
#endif
  if (displayW_Dip <= 0)
    displayW_Dip = 1920;

  const PosterLayoutDips L = ComputePosterLayout(displayW_Dip);

  auto dip = [this](int v) { return wxWindow::FromDIP(v, this); };

  m_layout.cardW = L.posterW;
  m_layout.cardH = L.posterH + L.titleH + m_tileStripH;
  m_layout.pad = 0;
  m_layout.logoGap = 0;
  m_layout.starSize = 0;
  m_layout.logoZoneLeft = 0;
  m_layout.logoZoneRight = L.posterW;
  m_layout.logoZoneW = L.posterW;
  m_layout.favZoneSize = 0;
  m_layout.logoW = L.posterW;
  m_layout.logoH = L.posterH;
  m_layout.logoDx = 0;
  m_layout.logoDy = 0;
  m_layout.starDx = L.posterW;
  m_layout.starDy = 0;
  m_layout.titleH = L.titleH;
  m_layout.titleDx = 0;
  m_layout.titleDy = L.posterH;
  m_layout.titleFontPt = L.titleFontPt;

  m_cardW = dip(L.posterW);
  m_cardH = dip(L.posterH + L.titleH + m_tileStripH);
  m_pad = 0;
  m_logoGap = 0;
  m_starW = 0;
  m_logoW = dip(L.posterW);
  m_logoH = dip(L.posterH);

  m_gapX = dip(L.gapX);
  m_gapY = dip(L.gapY);

  m_iconSizeDip = L.iconSizeDip;
  m_iconMarginDip = L.iconMarginDip;
  m_iconGapDip = L.iconGapDip;

  m_colW = m_cardW + m_gapX;
  m_rowH = m_cardH + m_gapY;

    m_cols = std::max(1, clientW / std::max(1, m_colW));
  // Cap by loaded count. Virtual size matches loaded content so that
  // OnNearBottom (which checks against GetVirtualSize) fires at the real
  // bottom of loaded items, not at a speculative DB-size bottom.
  const int cap = static_cast<int>(m_channels.size());
  m_cols = std::min(m_cols, std::max(1, cap));

  const int totalGridWidth =
      (m_cols > 0) ? (m_cols * m_cardW + (m_cols - 1) * m_gapX) : 0;
  m_gridOffsetX = std::max(0, (clientW - totalGridWidth) / 2);

  const int totalW = std::max(clientW, totalGridWidth);
  const size_t count = m_channels.size();
  const size_t rows =
      count == 0 ? 1
                 : (count + static_cast<size_t>(m_cols) - 1) /
                       static_cast<size_t>(m_cols);
  const int totalH = static_cast<int>(rows) * m_rowH;
  SetVirtualSize(totalW, totalH);
  m_contentScale = GetContentScale(this);
  // Reset only on geometry/DPI change. Full set clears its own caches
  // in SetItems; resorting clears in SortItems; theme change clears
  // in OnThemeChanged. AppendItems doesn't reorder indices, and tiles
  // (key=index) are positioned in OnPaint by current m_cols/m_rowH,
  // so m_cols changes don't invalidate existing tiles.
  if (oldCardW != m_cardW || oldCardH != m_cardH ||
      oldIconSizeDip != m_iconSizeDip || oldCS != m_contentScale) {
    ClearAllCaches(true);
    m_requestedPosters.clear();
    m_iconsScale = 0.0;
    m_favFilledScaled = wxBitmap();
    m_watchFilledScaled = wxBitmap();
    m_favOutlineScaled = wxBitmap();
    m_watchOutlineScaled = wxBitmap();
  }
  Refresh(false);

  if (m_hoverIndex >= static_cast<int>(m_channels.size())) {
    const int old = m_hoverIndex;
    m_hoverIndex = -1;
    if (old >= 0)
      InvalidateCardClientRectByIndex(old);
  }
  ApplyPendingScrollToIndex();
}

void PosterCards::RenderTile(size_t index) {
  const double cs = m_contentScale;
  const int physCardW = std::max(1, static_cast<int>(std::round(m_cardW * cs)));
  const int physCardH = std::max(1, static_cast<int>(std::round(m_cardH * cs)));

  if (index >= m_items.size())
    return;

  auto dip = [this](int v) { return wxWindow::FromDIP(v, this); };
  // Tile bitmap: 32bpp with alpha initialized opaque (InitAlpha fills 255).
  // GDI fills and text write only RGB and leave alpha as is; without init
  // it stays 0 and AlphaBlend (poster above, badge below) would blend
  // against a transparent background. With alpha=255, SourceOver keeps
  // alpha=255 everywhere.
  wxBitmap bmp;
  {
    wxImage init(physCardW, physCardH);
    init.InitAlpha();
    bmp = wxBitmap(init);
  }
  bmp.SetScaleFactor(cs);
  wxMemoryDC mdc(bmp);

  const PosterItem &item = m_items[index];
  const int posterW = m_layout.cardW;
  const int posterH = m_layout.logoH;
  const int titleH = m_layout.titleH;

  const UiPalette &pal = GetUiPalette();
  const wxColour &posterBg = pal.cardBg;
  mdc.SetPen(*wxTRANSPARENT_PEN);
  mdc.SetBrush(wxBrush(posterBg));
  mdc.DrawRectangle(0, 0, posterW, posterH);

  bool drewPoster = false;
  if (!m_loadingPaused.load(std::memory_order_relaxed) &&
      !item.posterUrl.empty() && !m_playlistName.empty()) {
    const int physW = std::max(1, static_cast<int>(std::round(m_cardW * cs)));
    const int physH = std::max(1, static_cast<int>(std::round(m_logoH * cs)));
    const int scale100 =
        std::max(100, static_cast<int>(std::round(cs * 100.0)));
    const std::string mediaKey = item.mediaKey;
    const std::string key = LogoCache::MakePosterKey(
        m_playlistName, mediaKey, item.posterUrl, physW, physH, scale100);

    auto cached = LogoCache::GetCachedPosterPtr(key);
    if (cached && cached->IsOk()) {
      const wxSize ls = cached->GetLogicalSize();
      const int dx = (posterW - ls.x) / 2;
      const int dy = (posterH - ls.y) / 2;
      mdc.DrawBitmap(*cached, dx, dy, true);
      drewPoster = true;
    } else if (m_requestedPosters.insert(key).second) {
      const int winId = GetId();
      LogoCache::GetPosterAsync(
          m_playlistName, mediaKey, item.posterUrl, physW, physH, posterBg,
          [winId, key, mediaKey](LogoCache::LogoBitmapPtr bmp) {
            CallAfterSafeById(
                winId, [key, mediaKey, bmp = std::move(bmp)](wxWindow *w) {
                  auto *self = dynamic_cast<PosterCards *>(w);
                  if (!self)
                    return;
                  self->m_requestedPosters.erase(key);
                  if (!bmp || !bmp->IsOk())
                    return;
                  auto it = self->m_mediaKeyToIndex.find(mediaKey);
                  if (it == self->m_mediaKeyToIndex.end())
                    return;
                  size_t idx = it->second;
                  self->RenderTile(idx);
                  self->MarkCardDirty(static_cast<int>(idx));
                });
          },
          cs);
    }
  }

  if (!drewPoster) {
    const wxString firstChar = wxString::FromUTF8(item.name).Left(1).Upper();
    if (!firstChar.IsEmpty()) {
      wxFont f = wxFontInfo(64).Bold();
      mdc.SetFont(f);
      mdc.SetTextForeground(pal.cardFallbackFg);
      wxCoord tw = 0, th = 0;
      mdc.GetTextExtent(firstChar, &tw, &th);
      mdc.DrawText(firstChar, (posterW - tw) / 2, (posterH - th) / 2);
    }
  }

  EnsureScaledIcons();

  const auto [favZone, watchZone] = IconZonesDip(posterW);
  if (item.isFavorite) {
    if (m_favFilledScaled.IsOk())
      mdc.DrawBitmap(m_favFilledScaled, favZone.x, favZone.y, true);
  } else {
    if (m_favOutlineScaled.IsOk())
      mdc.DrawBitmap(m_favOutlineScaled, favZone.x, favZone.y, true);
  }
  if (item.isWatchlist) {
    if (m_watchFilledScaled.IsOk()) {
      const int dx = (watchZone.GetWidth() -
                      m_watchFilledScaled.GetLogicalSize().GetWidth()) /
                     2;
      mdc.DrawBitmap(m_watchFilledScaled,
                     watchZone.x + (dx > 0 ? dx : 0), watchZone.y, true);
    }
  } else {
    if (m_watchOutlineScaled.IsOk()) {
      const int dx = (watchZone.GetWidth() -
                      m_watchOutlineScaled.GetLogicalSize().GetWidth()) /
                     2;
      mdc.DrawBitmap(m_watchOutlineScaled,
                     watchZone.x + (dx > 0 ? dx : 0), watchZone.y, true);
    }
  }

  const int titleY = posterH;
  mdc.SetPen(*wxTRANSPARENT_PEN);
  mdc.SetBrush(wxBrush(pal.titleBarBg));
  mdc.DrawRectangle(0, titleY, posterW, titleH);

  wxString title = wxString::FromUTF8(item.name);
  mdc.SetFont(wxFontInfo(m_layout.titleFontPt));

  wxCoord tw = 0, th = 0;
  mdc.GetTextExtent(title, &tw, &th);
  const int availW = posterW - 2 * dip(4);
  if (tw > availW) {
    const wxString ell = "...";
    wxCoord ew = 0;
    mdc.GetTextExtent(ell, &ew, nullptr);
    while (!title.IsEmpty()) {
      title.RemoveLast();
      mdc.GetTextExtent(title + ell, &tw, nullptr);
      if (tw <= availW) {
        title += ell;
        break;
      }
    }
  }

  mdc.SetTextForeground(pal.titleBarFg);
  mdc.GetTextExtent(title, &tw, &th);
  mdc.DrawText(title, (posterW - tw) / 2, titleY + (titleH - th) / 2);

  if (m_tileStripH > 0) {
    const int stripY = posterH + titleH;
    mdc.SetPen(*wxTRANSPARENT_PEN);
    mdc.SetBrush(wxBrush(pal.titleBarBg));
    mdc.DrawRectangle(0, stripY, posterW, m_tileStripH);
    const auto zones = TileButtonZonesDip(posterW);
    auto drawBtn = [&](const wxRect &r, const wxString &label, bool enabled) {
      if (r.width <= 0)
        return;
      mdc.SetPen(wxPen(wxSystemSettings::GetColour(wxSYS_COLOUR_3DSHADOW)));
      mdc.SetBrush(wxBrush(pal.cardBg));
      mdc.DrawRoundedRectangle(r.x, r.y, r.width, r.height, 3);
      mdc.SetFont(wxFontInfo(m_layout.titleFontPt));
      wxString t = label;
      wxCoord tw2 = 0, th2 = 0;
      const int avail = r.width - 8;
      mdc.GetTextExtent(t, &tw2, &th2);
      if (tw2 > avail) {
        const wxString ell = "...";
        while (!t.IsEmpty()) {
          t.RemoveLast();
          mdc.GetTextExtent(t + ell, &tw2, nullptr);
          if (tw2 <= avail) {
            t += ell;
            break;
          }
        }
        mdc.GetTextExtent(t, &tw2, &th2);
      }
      mdc.SetTextForeground(
          enabled ? pal.titleBarFg
                  : wxSystemSettings::GetColour(wxSYS_COLOUR_GRAYTEXT));
      mdc.DrawText(t, r.x + (r.width - tw2) / 2, r.y + (r.height - th2) / 2);
    };
    drawBtn(zones.first, m_tilePrimaryLabel, item.releaseYear >= 0);
    drawBtn(zones.second, m_tileSecondaryLabel, true);
  }
  // Rating overlay at bottom of poster, centered.
  // releaseYear < 0 — маркер «нет эпизодов» (сезоны, см. SeriesPanel):
  // рисуем текстовую плашку вместо числа.
  if (item.rating > 0.0 || item.releaseYear != 0) {
    // Build text: "★ 8.5 · 2024" or just "★ 8.5" or just "2024".
    wxString ratingText;
    if (item.releaseYear < 0)
      ratingText = _U("No episodes");
    else if (item.rating > 0.0 && item.releaseYear > 0)
      ratingText = wxString::Format(_U("\xE2\x98\x85 %.1f  \xC2\xB7  %d"),
                                    item.rating, item.releaseYear);
    else if (item.rating > 0.0)
      ratingText = wxString::Format(_U("\xE2\x98\x85 %.1f"), item.rating);
    else
      ratingText = wxString::Format(_U("%d"), item.releaseYear);

    wxCoord rw, rh;
    mdc.GetTextExtent(ratingText, &rw, &rh);
    // In scaled DC coordinates are already in DIP; dip() would double-scale.
    const int pad = 6;
    const int badgeW = rw + 2 * pad;
    const int badgeH = rh + 2 * pad;
    const int badgeX = (posterW - badgeW) / 2;
    const int badgeY = posterH - badgeH - 4;

    // Pre-blend the badge into a small 32bpp bitmap with an alpha mask and
    // draw via DrawBitmap (AlphaBlend SourceOver) — blends against the poster.
    // 4.0 is the badge corner radius in DIP (matches original DrawRoundedRect
    // radius); multiplied by cs for physical pixels. Do NOT use dip(4) here.
    const wxColour &badgeBg = pal.ratingBadgeBg;
    const unsigned char badgeA = badgeBg.Alpha();
    const int physBadgeW =
        std::max(1, static_cast<int>(std::lround(badgeW * cs)));
    const int physBadgeH =
        std::max(1, static_cast<int>(std::lround(badgeH * cs)));
    const int physR = std::max(1, static_cast<int>(std::lround(4.0 * cs)));

    wxImage badgeImg(physBadgeW, physBadgeH);
    badgeImg.SetRGB(wxRect(0, 0, physBadgeW, physBadgeH),
                    badgeBg.Red(), badgeBg.Green(), badgeBg.Blue());
    badgeImg.InitAlpha();
    BuildRoundedAlphaMask(badgeImg, physR, badgeA);

    wxBitmap badgeBmp(badgeImg);
    badgeBmp.SetScaleFactor(cs);
    mdc.DrawBitmap(badgeBmp, badgeX, badgeY, true);

    mdc.SetTextForeground(pal.ratingBadgeFg);
    mdc.DrawText(ratingText, badgeX + pad, badgeY + (badgeH - rh) / 2);
  }

  mdc.SelectObject(wxNullBitmap);

  m_tileCache.Put(index, std::make_shared<wxBitmap>(std::move(bmp)));
}

wxBitmap PosterCards::GetStarBitmap(const Channel & /*ch*/) const {
  return wxBitmap();
}

void PosterCards::OnCardClick(size_t index, bool /*fav*/,
                              const wxRect & /*rect*/) {
  if (index >= m_items.size())
    return;
  if (m_onPosterSelect)
    m_onPosterSelect(m_items[index].mediaKey, index);
}

void PosterCards::OnCardActivate(size_t index) {
  if (index >= m_items.size())
    return;
  // Movies: play via m_onActivate. Series: no m_onActivate set → fall back
  // to m_onPosterSelect (drill-in to seasons), same as a single click.
  if (m_onActivate) {
    m_onActivate(m_items[index].mediaKey, index);
    return;
  }
  if (m_onPosterSelect)
    m_onPosterSelect(m_items[index].mediaKey, index);
}

void PosterCards::OnKeyDownIntercept(wxKeyEvent &evt) {
  const int key = evt.GetKeyCode();
  if (key != WXK_RETURN && key != WXK_NUMPAD_ENTER) {
    evt.Skip(); // let CardsBase::OnKeyDown handle navigation etc.
    return;
  }
  if (!IsShownOnScreen() || m_channels.empty()) {
    evt.Skip();
    return;
  }
  if (m_focusIndex < 0)
    m_focusIndex = 0;
  if (m_focusIndex >= static_cast<int>(m_channels.size())) {
    evt.Skip();
    return;
  }
  OnCardActivate(static_cast<size_t>(m_focusIndex));
  // Intentionally no Skip(): prevent base-class PlayChannel with empty URL.
}

void PosterCards::OnLeftDClick(wxMouseEvent &evt) {
  bool fav = false;
  const int idx = HitTestIndex(evt.GetPosition(), fav, nullptr);
  if (idx < 0 || idx >= static_cast<int>(m_items.size())) {
    evt.Skip();
    return;
  }

  // Ignore dbl-click on fav/watch icon overlays (filled or outline):
  // the 1st LEFT_DOWN already toggled (or toggles on next press), and
  // activating play here would be surprising. Same zone math as OnMouseDown.
  const wxPoint pos = evt.GetPosition();
  const auto [favZone, watchZone] = IconZones(CardRectForIndex(idx));
  if (favZone.Contains(pos) || watchZone.Contains(pos)) {
    evt.Skip();
    return;
  }
  bool primaryBtn = false;
  if (TileStripHit(pos, idx, primaryBtn)) {
    evt.Skip();
    return;
  }

  OnCardActivate(static_cast<size_t>(idx));
  evt.Skip();
}

void PosterCards::OnContextMenu(wxContextMenuEvent &evt) {
  if (!m_onContext)
    return;

  wxPoint pos = evt.GetPosition();
  if (pos == wxDefaultPosition)
    pos = wxGetMousePosition();

  const wxPoint clientPos = ScreenToClient(pos);

  bool fav = false;
  wxRect rect;
  const int idx = HitTestIndex(clientPos, fav, &rect);
  if (idx < 0 || idx >= static_cast<int>(m_items.size()))
    return;

  m_onContext(m_items[idx].mediaKey, pos);
}

void PosterCards::SetEmptyMessage(const wxString &msg) {
  if (m_emptyMessage == msg)
    return;
  m_emptyMessage = msg;
  Refresh();
}

void PosterCards::OnPaint(wxPaintEvent &evt) {
  if (!m_channels.empty() || m_emptyMessage.empty()) {
    CardsBase::OnPaint(evt);
    return;
  }

  wxAutoBufferedPaintDC dc(this);
  PrepareDC(dc);
  dc.SetBackground(wxBrush(GetBackgroundColour()));
  dc.Clear();

  const wxSize sz = GetClientSize();
  if (sz.x <= 0 || sz.y <= 0)
    return;

  wxFont f = dc.GetFont();
  f.SetPointSize(f.GetPointSize() + 4);
  dc.SetFont(f);
  dc.SetTextForeground(GetUiPalette().emptyMessageFg);

  wxCoord tw = 0, th = 0;
  dc.GetTextExtent(m_emptyMessage, &tw, &th);
  dc.DrawText(m_emptyMessage, (sz.x - tw) / 2, (sz.y - th) / 2);
}

void PosterCards::OnThemeChanged() {
  // On top of base clear: dedup in-flight, scaled icons, and RAM poster
  // cache. Letterbox bgColor is baked into ScalePosterToTarget, and
  // MakePosterKey doesn't include color — without reset old-color
  // bars would persist.
  m_requestedPosters.clear();
  m_iconsScale = 0.0;
  m_favFilledScaled = wxBitmap();
  m_watchFilledScaled = wxBitmap();
  m_favOutlineScaled = wxBitmap();
  m_watchOutlineScaled = wxBitmap();
  LogoCache::ClearPosterMemory();
}

void PosterCards::EnsureScaledIcons() {
  const double cs = m_contentScale;
  if (m_iconsScale == cs && m_favFilledScaled.IsOk() &&
      m_watchFilledScaled.IsOk() && m_favOutlineScaled.IsOk() &&
      m_watchOutlineScaled.IsOk())
    return;

  const int physSize =
      std::max(1, static_cast<int>(std::round(m_iconSizeDip * cs)));
  // Толщина контура пропорционально иконке: ~1/16 её DIP-размера,
  // минимум 2 DIP. При росте иконки (24→48→56→64) контур утолщается
  // 2→3→4→4, и визуальная «весомость» outline не падает.
  const int penDip =
      std::max(2, static_cast<int>(std::round(m_iconSizeDip / 16.0)));
  const int penPhys = std::max(1, static_cast<int>(std::round(penDip * cs)));

  auto buildFilled = [&](const wxBitmap &base128, int size) -> wxBitmap {
    if (!base128.IsOk())
      return wxBitmap();
    wxImage img = base128.ConvertToImage();
    if (!img.IsOk())
      return wxBitmap();
    img.Rescale(size, size, wxIMAGE_QUALITY_HIGH);
    wxBitmap out(img);
    out.SetScaleFactor(cs);
    return out;
  };

  auto buildOutline = [&](bool fav) -> wxBitmap {
    // Рисуем outline сразу в целевом размере: rescale 128px-канвы с
    // pen=2 «схлопывает» контур в <1 физ. px (иконка кажется пустой/
    // микроскопической).
    // Закладка визуально больше звезды (прямоугольник vs пустые углы),
    // поэтому уменьшаем её на 20% для балансировки.
    const int bookmarkSize =
        static_cast<int>(std::round(physSize * 0.8));
    wxBitmap bmp =
        fav ? CreateOutlineStarIcon(wxSize(physSize, physSize), wxNullColour,
                                    penPhys)
            : CreateOutlineBookmarkIcon(wxSize(bookmarkSize, bookmarkSize),
                                        wxNullColour, penPhys);
    if (!bmp.IsOk())
      return wxBitmap();
    bmp.SetScaleFactor(cs);
    return bmp;
  };

  m_favFilledScaled = buildFilled(m_favFilled, physSize);
  m_watchFilledScaled =
      buildFilled(m_watchFilled,
                  static_cast<int>(std::round(physSize * 0.8)));
  m_favOutlineScaled = buildOutline(true);
  m_watchOutlineScaled = buildOutline(false);
  m_iconsScale = cs;
}

std::pair<wxRect, wxRect>
PosterCards::IconZonesDip(int cardWidthDip) const {
  const int xIcon = cardWidthDip - m_iconMarginDip - m_iconSizeDip;
  const int yFav = m_iconMarginDip;
  const int yWatch = yFav + m_iconSizeDip + m_iconGapDip;
  return {wxRect(xIcon, yFav, m_iconSizeDip, m_iconSizeDip),
          wxRect(xIcon, yWatch, m_iconSizeDip, m_iconSizeDip)};
}

wxRect PosterCards::CardRectForIndex(int idx) const {
  if (idx < 0 || m_cols <= 0)
    return wxRect();
  const int row = idx / m_cols;
  const int col = idx % m_cols;
  const int scrollY = GetScrollY();
  // Та же формула, что в OnPaint (`m_gridOffsetX + col*m_colW`,
  // `row*m_rowH`), минус scrollY — переводим в клиентские координаты.
  return wxRect(m_gridOffsetX + col * m_colW, row * m_rowH - scrollY,
                m_cardW, m_cardH);
}

std::pair<wxRect, wxRect>
PosterCards::IconZones(const wxRect &cardRect) const {
  // m_layout.cardW — DIP-ширина карточки. cardRect.width всегда равна
  // FromDIP(m_layout.cardW) для постеров (все карточки одного размера),
  // поэтому формулу берём в DIP и масштабируем в логические пиксели.
  const auto [favDip, watchDip] = IconZonesDip(m_layout.cardW);
  auto toLogical = [this, &cardRect](const wxRect &r) {
    return wxRect(cardRect.x + FromDIP(r.x), cardRect.y + FromDIP(r.y),
                  FromDIP(r.width), FromDIP(r.height));
  };
  return {toLogical(favDip), toLogical(watchDip)};
}

std::pair<wxRect, wxRect>
PosterCards::TileButtonZonesDip(int cardWidthDip) const {
  if (m_tileStripH <= 0)
    return {wxRect(), wxRect()};
  const int top = m_layout.logoH + m_layout.titleH;
  const int margin = 4, gap = 6, pad = 3;
  const int h = m_tileStripH - 2 * pad;
  const int w = m_tileSecondaryLabel.IsEmpty()
                    ? (cardWidthDip - 2 * margin)
                    : (cardWidthDip - 2 * margin - gap) / 2;
  const wxRect primary(margin, top + pad, w, h);
  if (m_tileSecondaryLabel.IsEmpty())
    return {primary, wxRect()};
  return {primary, wxRect(margin + w + gap, top + pad, w, h)};
}

std::pair<wxRect, wxRect>
PosterCards::TileButtonZones(const wxRect &cardRect) const {
  const auto [p, s] = TileButtonZonesDip(m_layout.cardW);
  auto toLogical = [this, &cardRect](const wxRect &r) {
    if (r.width <= 0)
      return wxRect();
    return wxRect(cardRect.x + FromDIP(r.x), cardRect.y + FromDIP(r.y),
                  FromDIP(r.width), FromDIP(r.height));
  };
  return {toLogical(p), toLogical(s)};
}

bool PosterCards::TileStripHit(const wxPoint &pos, int idx,
                               bool &primary) const {
  if (m_tileStripH <= 0)
    return false;
  const auto zones = TileButtonZones(CardRectForIndex(idx));
  if (zones.first.Contains(pos)) {
    primary = true;
    return true;
  }
  if (zones.second.width > 0 && zones.second.Contains(pos)) {
    primary = false;
    return true;
  }
  return false;
}

void PosterCards::OnMouseDown(wxMouseEvent &evt) {
  bool fav = false;
  const int idx = HitTestIndex(evt.GetPosition(), fav, nullptr);
  if (idx < 0 || idx >= static_cast<int>(m_items.size())) {
    CardsBase::OnMouseDown(evt);
    return;
  }

  const PosterItem &item = m_items[idx];
  const wxPoint pos = evt.GetPosition();
  // Не доверяем rect из HitTestIndex: на прокрученных рядах он может
  // прийти в виртуальных координатах. Считаем клиентский rect сами.
  const auto [favZone, watchZone] = IconZones(CardRectForIndex(idx));

  if (favZone.Contains(pos)) {
    if (m_onFavoriteToggle)
      m_onFavoriteToggle(item.mediaKey);
    return;
  }
  if (watchZone.Contains(pos)) {
    if (m_onWatchlistToggle)
      m_onWatchlistToggle(item.mediaKey);
    return;
  }
  bool primaryBtn = false;
  if (TileStripHit(pos, idx, primaryBtn)) {
    if (primaryBtn) {
      if (item.releaseYear >= 0 && m_onTilePrimary)
        m_onTilePrimary(item.mediaKey, static_cast<size_t>(idx));
    } else if (m_onTileSecondary) {
      m_onTileSecondary(item.mediaKey, static_cast<size_t>(idx));
    } else if (m_onPosterSelect) {
      m_onPosterSelect(item.mediaKey, static_cast<size_t>(idx));
    }
    return;
  }

  CardsBase::OnMouseDown(evt);
}

int PosterCards::GetScrollY() const {
  int sx = 0, sy = 0;
  const_cast<PosterCards *>(this)->GetViewStart(&sx, &sy);
  int px = 1, py = 1;
  const_cast<PosterCards *>(this)->GetScrollPixelsPerUnit(&px, &py);
  if (py <= 0)
    py = 1;
  return sy * py;
}

void PosterCards::SetScrollY(int y) {
  if (y <= 0) {
    Scroll(-1, 0);
    return;
  }
  int px = 1, py = 1;
  GetScrollPixelsPerUnit(&px, &py);
  if (py <= 0)
    py = 1;
  Scroll(-1, y / py);
}

void PosterCards::FocusFirst() {
  if (m_items.empty())
    return;
  if (!IsShown())
    return;
  // SelectCard handles m_focusIndex, EnsureRowVisible, invalidation, Refresh.
  // It is a no-op if m_cols == 0 (layout not ready) — widget focus still
  // applies, and CardsBase::OnKeyDown will set m_focusIndex = 0 on first key.
  SelectCard(0);
  SetFocusIgnoringChildren();
}

bool PosterCards::FocusByMediaKey(const std::string &mediaKey) {
  const auto it = m_mediaKeyToIndex.find(mediaKey);
  if (it == m_mediaKeyToIndex.end())
    return false;
  if (m_cols <= 0)
    return false; // layout not ready — SelectCard would be no-op, don't lie
  const int idx = static_cast<int>(it->second);
  SelectCard(idx);            // highlight + EnsureRowVisible (may be truncated)
  SetFocusIgnoringChildren(); // widget focus — like FocusFirst
  // Scroll may fire before deferred UpdateLayout (old virtual size / m_cols)
  // or before the first real resize (clientH == 0).
  // Keep the target and repeat it at the end of each UpdateLayout.
  m_scrollToIndexOnLayout = idx;
  m_scrollToTries = 0;
  ApplyPendingScrollToIndex();
  return true;
}

void PosterCards::ApplyPendingScrollToIndex() {
  if (m_scrollToIndexOnLayout < 0)
    return;
  const int idx = m_scrollToIndexOnLayout;
  if (idx >= static_cast<int>(m_items.size()) || m_focusIndex != idx) {
    m_scrollToIndexOnLayout = -1; // set changed / user moved focus
    return;
  }
  const int clientH = GetClientSize().GetHeight();
  if (m_cols <= 0 || m_rowH <= 0 || clientH <= 0)
    return; // window not laid out yet — wait for OnResize → UpdateLayout
  const int rowTop = (idx / m_cols) * m_rowH;
  const int rowBottom = rowTop + m_cardH;
  if (GetVirtualSize().GetHeight() < rowBottom)
    return; // scroll range still old — wait for next UpdateLayout
  int y = GetScrollY();
  if (rowTop >= y && rowBottom <= y + clientH) {
    m_scrollToIndexOnLayout = -1; // already visible
    return;
  }
  if (m_cardH >= clientH)
    y = rowTop; // card taller than window — show its top
  else if (rowTop < y)
    y = rowTop;
  else
    y = rowBottom - clientH;
  SetScrollY(std::max(0, y));
  // SetScrollY rounds down to scroll units — allow one step tolerance.
  int px = 1, py = 1;
  GetScrollPixelsPerUnit(&px, &py);
  if (py <= 0)
    py = 1;
  const int y2 = GetScrollY();
  if (rowTop >= y2 - py && rowBottom <= y2 + clientH + py)
    m_scrollToIndexOnLayout = -1; // target reached
  else if (++m_scrollToTries >= 5)
    m_scrollToIndexOnLayout = -1; // scroll won't "stick" — don't fight UI
}

void PosterCards::SetTotalCount(size_t total) {
  // Reset in-flight flag: fresh total means a new page (or full reload) has
  // landed, and the next near-bottom trigger is allowed again.
  m_loadMoreInFlight = false;
  m_totalCount = total;
  // No UpdateLayout/Refresh here: virtual size depends on
  // m_channels.size() (see UpdateLayout), which is updated by
  // SetItems/AppendItems. m_totalCount is log-only now; the infinite-scroll
  // gate is m_lastFetchHadMore (set via SetHasMore by the owning panel).
  LOG_DEBUG("PosterCards::SetTotalCount: total=%zu loaded=%zu", total,
            m_channels.size());
}

void PosterCards::WarmUpTiles() {
  if (!IsShownOnScreen())
    return;

  wxLongLong now = wxGetUTCTimeMillis();
  if (now < m_skipWarmupUntil)
    return;

  if (m_loadingPaused.load(std::memory_order_relaxed))
    return;

  auto *mf = GetMainFrame();
  if (!mf || !mf->AreLogosEnabled())
    return;

  if (m_items.empty() || m_cols <= 0 || m_rowH <= 0)
    return;

  // Empty playlist would route every request through GetIconPath("") →
  // icons/default/original/ — bail out before that.
  if (m_playlistName.empty())
    return;

  int sx = 0, sy = 0;
  GetViewStart(&sx, &sy);
  int px = 1, py = 1;
  GetScrollPixelsPerUnit(&px, &py);
  if (py <= 0)
    py = 1;

  const int scrollY = sy * py;
  const int clientH = GetClientSize().GetHeight();

  // Prefetch depth: 3 screens ahead. One screen was too shallow to be
  // noticeable on a cold cache (network download ~100ms+/tile). Backward
  // stays one screen: scrolling up almost always hits the warm RAM LRU
  // (~300 tiles), so deep backward prefetch is wasted requests.
  constexpr int kPrefetchScreensAhead = 3;
  const int rowsPerScreen = std::max(1, clientH / m_rowH);
  int firstRow = scrollY / m_rowH - rowsPerScreen;
  int lastRow = (scrollY + clientH) / m_rowH +
                rowsPerScreen * kPrefetchScreensAhead;
  if (firstRow < 0)
    firstRow = 0;

  const int totalRows = static_cast<int>(
      (m_items.size() + static_cast<size_t>(m_cols) - 1) /
      static_cast<size_t>(m_cols));
  if (lastRow >= totalRows)
    lastRow = totalRows - 1;

  const double cs = m_contentScale;
  const int physW = std::max(1, static_cast<int>(std::round(m_cardW * cs)));
  const int physH = std::max(1, static_cast<int>(std::round(m_logoH * cs)));
  const int scale100 =
      std::max(100, static_cast<int>(std::round(cs * 100.0)));
  const wxColour bg = LogoCache::GetDefaultCardBgColor();

  const int winId = GetId();

  for (int row = firstRow; row <= lastRow; ++row) {
    for (int col = 0; col < m_cols; ++col) {
      const int index = row * m_cols + col;
      if (index >= static_cast<int>(m_items.size()))
        break;

      const PosterItem &item = m_items[index];
      if (item.posterUrl.empty())
        continue;

      const std::string key = LogoCache::MakePosterKey(
          m_playlistName, item.mediaKey, item.posterUrl, physW, physH,
          scale100);

      if (LogoCache::GetCachedPosterPtr(key))
        continue;

      if (!m_requestedPosters.insert(key).second)
        continue; // уже в полёте (RenderTile или другой WarmUpTiles)

      const std::string mediaKey = item.mediaKey;

      LogoCache::GetPosterAsync(
          m_playlistName, mediaKey, item.posterUrl, physW, physH, bg,
          [winId, key, mediaKey](LogoCache::LogoBitmapPtr bmp) {
            CallAfterSafeById(
                winId, [key, mediaKey, bmp = std::move(bmp)](wxWindow *w) {
                  auto *self = dynamic_cast<PosterCards *>(w);
                  if (!self)
                    return;
                  self->m_requestedPosters.erase(key);
                  if (!bmp || !bmp->IsOk())
                    return;
                  auto it = self->m_mediaKeyToIndex.find(mediaKey);
                  if (it == self->m_mediaKeyToIndex.end())
                    return; // список успел измениться (SetItems/AppendItems)
                  const size_t idx = it->second;
                  self->RenderTile(idx);
                  self->MarkCardDirty(static_cast<int>(idx));
                });
          },
          cs, /*priority=*/1);
    }
  }
}

void PosterCards::OnNearBottom() {
  if (!m_loadMoreCallback || m_loadMoreInFlight)
    return;
  // Gate: the panel says whether the LAST fetched page was a full page.
  // Replaces the old `loaded >= total` check: COUNT(*) may go stale after
  // a catalog refresh during scroll (loaded > total would block loading
  // forever), while the fetch-result flag is always up to date.
  if (!m_lastFetchHadMore)
    return;
  m_loadMoreInFlight = true;
  m_loadMoreCallback();
}
