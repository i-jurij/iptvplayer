#include "CardsBase.h"
#include "LogControl.h"
#include "LogoCache.h"
#include "Profiler.h"
#include "Utils.h"
#include "VP_SvgIcon.h"

#include <wx/display.h>

#include <algorithm>

void CardsBase::UpdateLayout() {
  const int oldCols = m_cols;
  const int oldHover = m_hoverIndex;
  const int oldCardW = m_cardW;
  const double oldCS = m_contentScale;

  int clientW = GetClientSize().GetWidth();
  if (clientW <= 0)
    clientW = 800;

  // displayW_logical — Logical Pixels (wxDoc: GetClientArea → Logical).
  // На MSW Logical = Physical, на GTK/macOS Logical = DIP.
  int displayW_logical = clientW;
  {
    int displayIdx = wxDisplay::GetFromWindow(this);
    if (displayIdx == wxNOT_FOUND)
      displayIdx = 0;
    wxRect area = wxDisplay(displayIdx).GetClientArea();
    if (area.GetWidth() > 0)
      displayW_logical = area.GetWidth();
  }

  // Приводим к DIP — единая семантика на всех платформах.
  // GetDPIScaleFactor() = Physical/DIP (в отличие от GetContentScaleFactor,
  // который на MSW = 1.0). Используем только на MSW: там Logical = Physical,
  // и деление на DPIScale даёт DIP. На GTK/macOS Logical = DIP — no-op.
  int displayW_Dip = displayW_logical;
#if defined(__WXMSW__)
  {
    double dpiScale = GetDPIScaleFactor();
    if (dpiScale > 1.0)
      displayW_Dip = static_cast<int>(std::round(displayW_logical / dpiScale));
  }
#endif
  if (displayW_Dip <= 0)
    displayW_Dip = 1920;

  auto L = ComputeCardLayoutForDisplay(displayW_Dip); // DIP

  // m_layout — эталон в DIP; копируем поле за полем (разные типы)
  m_layout.cardW = L.cardW;
  m_layout.cardH = L.cardH;
  m_layout.pad = L.pad;
  m_layout.logoGap = L.logoGap;
  m_layout.starSize = L.starSize;
  m_layout.logoZoneLeft = L.logoZoneLeft;
  m_layout.logoZoneRight = L.logoZoneRight;
  m_layout.logoZoneW = L.logoZoneW;
  m_layout.favZoneSize = L.favZoneSize;
  m_layout.logoW = L.logoW;
  m_layout.logoH = L.logoH;
  m_layout.logoDx = L.logoDx;
  m_layout.logoDy = L.logoDy;
  m_layout.starDx = L.starDx;
  m_layout.starDy = L.starDy;

  m_layout.titleH      = L.titleH;
  m_layout.titleDx     = L.titleDx;
  m_layout.titleDy     = L.titleDy;
  m_layout.titleFontPt = L.titleFontPt;

  // Поля CardsBase — в Logical Pixels: их напрямую используют
  // GetClientSize-арифметика, RefreshRect, m_cols и LRU.
  m_cardW = FromDIP(L.cardW);
  m_cardH = FromDIP(L.cardH);
  m_pad = FromDIP(L.pad);
  m_logoGap = FromDIP(L.logoGap);
  m_starW = FromDIP(L.starSize);
  m_logoW = FromDIP(L.logoW);
  m_logoH = FromDIP(L.logoH);

  // Гэпы: m_cardW уже Logical → гэпы тоже Logical.
  m_gapX = FromDIP(14);
  m_gapY = FromDIP(14);

  m_colW = m_cardW + m_gapX; // Logical
  m_rowH = m_cardH + m_gapY; // Logical

  m_cols = std::max(1, clientW / std::max(1, m_colW)); // Logical / Logical
  if (!m_channels.empty())
    m_cols = std::min(m_cols, (int)m_channels.size());

  size_t rows =
      m_channels.empty() ? 1 : (m_channels.size() + m_cols - 1) / m_cols;

  int totalGridWidth =
      (m_cols > 0) ? (m_cols * m_cardW + (m_cols - 1) * m_gapX) : 0;

  m_gridOffsetX = std::max(0, (clientW - totalGridWidth) / 2);

  int totalW = std::max(clientW, totalGridWidth);
  int totalH = (int)rows * m_rowH;
  SetVirtualSize(totalW, totalH);

  double newCS = GetContentScale(this);
  m_contentScale = newCS;

  if (oldCardW != m_cardW || oldCS != newCS) {
    const int oldPhysW = std::max(1, (int)std::round(oldCardW * oldCS));
    const int oldPhysH =
        std::max(1, (int)std::round((double)oldCardW * CARD_BASE_H_DIP /
                                    CARD_BASE_W_DIP * oldCS));
    const int oldScale100 = std::max(100, (int)std::round(oldCS * 100.0));

    LogoCache::ClearScaledRemoveSizes(
        {std::make_tuple(oldPhysW, oldPhysH, oldScale100)});

    m_tileCache.Clear();
  }

  Refresh(false);

  bool hoverInvalid = (m_hoverIndex >= (int)m_channels.size());

  bool hoverRowChanged = false;
  if (oldHover >= 0 && oldCols > 0 && m_cols > 0) {
    int oldRow = oldHover / oldCols;
    int newRow = oldHover / m_cols;
    hoverRowChanged = (oldRow != newRow);
  }

  if (hoverInvalid || hoverRowChanged) {
    int old = m_hoverIndex;
    m_hoverIndex = -1;
    m_hoverFav = false;
    if (old >= 0)
      InvalidateCardClientRectByIndex(old);
  }

  int winId = this->GetId();
  CallAfterSafeById(winId, [](wxWindow *w) {
    auto *self = dynamic_cast<CardsBase *>(w);
    if (!self)
      return;
    if (self->m_closing)
      return;
    self->UpdateHoverAtPoint(self->m_lastMouseClientPos);
  });

  {
    std::lock_guard<std::mutex> lock(m_cacheMutex);
    m_textCache.Clear();
  }
}

void CardsBase::DrawCardFrame(wxDC &dc, int index, const wxColour &color,
                              int thicknessDIP) const {
  if (index < 0 || index >= (int)m_channels.size() || m_cols <= 0)
    return;

  const int row = index / m_cols;
  const int col = index % m_cols;
  const int x = m_gridOffsetX + col * m_colW;
  const int y = row * m_rowH;

  const int thickness = FromDIP(thicknessDIP);

  wxPen pen(color, thickness);
  pen.SetCap(wxCAP_BUTT);
  pen.SetJoin(wxJOIN_MITER);
  dc.SetPen(pen);
  dc.SetBrush(*wxTRANSPARENT_BRUSH);

  const int half = thickness / 2;
  dc.DrawRectangle(x + half, y + half, m_cardW - thickness,
                   m_cardH - thickness);
}

wxBitmap CardsBase::GetScaledStar(const wxBitmap &star, int sizeDip) {
  if (!star.IsOk())
    return wxBitmap();

  const int cs100 = (int)std::round(m_contentScale * 100.0);
  ScaledStarKey key{star.GetRefData(), sizeDip, cs100};

  auto it = m_scaledStarCache.find(key);
  if (it != m_scaledStarCache.end())
    return it->second;

  double cs = m_contentScale;
  int sizePhys = std::max(1, (int)std::round(sizeDip * cs));
  wxImage img = star.ConvertToImage();
  img.Rescale(sizePhys, sizePhys, wxIMAGE_QUALITY_HIGH);
  wxBitmap bmp(img);
  bmp.SetScaleFactor(cs); // логический размер = sizeDip

  // emplace вместо operator[]: не создаёт пустую запись с дефолтным
  // wxBitmap и последующим присваиванием — одна вставка вместо двух
  // операций над refcount.
  m_scaledStarCache.emplace(key, std::move(bmp));
  return bmp;
}

void CardsBase::DrawCardBase(wxDC &dc, size_t index, const wxRect &rect,
                             bool /*hovered*/) {
  const Channel &ch = m_channels[index];
  const int pad = m_pad;
  const LayoutInfo &L = m_layout;

  dc.SetBrush(wxBrush(LogoCache::GetDefaultCardBgColor()));
  dc.SetPen(*wxTRANSPARENT_PEN);
  dc.DrawRectangle(rect);

  LogoCache::LogoBitmapPtr bmpPtr = nullptr;
  const std::string &url = ch.getLogo();
  double cs = m_contentScale;
  int physW = std::max(1, (int)std::round(m_logoW * cs));
  int physH = std::max(1, (int)std::round(m_logoH * cs));
  int scale100 = std::max(100, (int)std::round(cs * 100.0));

  if (!url.empty()) {
    const std::string key = LogoCache::MakeScaledKey(
        ch.getPlaylistName(), ch.getName(), physW, physH, scale100);

    bmpPtr = LogoCache::GetCachedBitmapPtr(key);

    if (!bmpPtr)
      RequestLogo(index);
  }

  bool hasLogo = bmpPtr && bmpPtr->IsOk() && bmpPtr->GetWidth() > 8 &&
                 bmpPtr->GetHeight() > 8;

  if (!hasLogo) {
    wxString text = GetTruncatedText(ch);

    int logoAreaLeft = rect.x + FromDIP(L.logoDx);
    int logoAreaRight = rect.x + FromDIP(L.starDx) - pad;
    int logoAreaW = logoAreaRight - logoAreaLeft;

    int fontSize = FromDIP(L.titleFontPt);
    int minFont = FromDIP(8);
    wxFont font = wxFontInfo(fontSize).Bold();
    dc.SetFont(font);

    wxCoord tw, th;
    dc.GetTextExtent(text, &tw, &th);

    while (tw > logoAreaW && fontSize > minFont) {
      fontSize -= 1;
      font = wxFontInfo(fontSize).Bold();
      dc.SetFont(font);
      dc.GetTextExtent(text, &tw, &th);
    }

    if (tw > logoAreaW) {
      while (text.Length() > 3) {
        text.RemoveLast();
        text += "...";
        dc.GetTextExtent(text, &tw, &th);
        if (tw <= logoAreaW)
          break;
        text.RemoveLast(3);
      }
    }

    int tx = logoAreaLeft + (logoAreaW - tw) / 2;
    int ty = rect.y + FromDIP(L.logoDy) + (m_logoH - th) / 2;

    wxColour fg = ShouldUseDarkColors() ? wxColour(240, 240, 240)
                                        : wxColour(32, 32, 32);
    dc.SetTextForeground(fg);
    dc.SetFont(font);
    dc.DrawText(text, tx, ty);
  }

  if (hasLogo)
    dc.DrawBitmap(*bmpPtr, rect.x + FromDIP(L.logoDx),
                  rect.y + FromDIP(L.logoDy), true);

  wxBitmap star = GetStarBitmap(ch);
  if (star.IsOk()) {
    wxBitmap scaled = GetScaledStar(star, L.starSize);
    dc.DrawBitmap(scaled, rect.x + FromDIP(L.starDx),
                  rect.y + FromDIP(L.starDy), true);
  }

  // --- Title bar ---
  {
    const int titleH  = FromDIP(L.titleH);
    const int titlePx = 4;
    const int titleY  = rect.y + FromDIP(L.titleDy);
    const int titleW  = FromDIP(L.cardW);

    wxColour barBg = ShouldUseDarkColors() ? wxColour(40, 43, 45)
                                           : wxColour(170, 170, 170);
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(barBg));
    dc.DrawRectangle(rect.x, titleY, titleW, titleH);

    wxString title = wxString::FromUTF8(ch.getName());
    dc.SetFont(wxFontInfo(FromDIP(L.titleFontPt)));

    wxCoord tw = 0, th = 0;
    dc.GetTextExtent(title, &tw, &th);
    const int availW = titleW - 2 * FromDIP(titlePx);
    if (tw > availW) {
      const wxString ell = "...";
      wxCoord ew = 0;
      dc.GetTextExtent(ell, &ew, nullptr);
      while (!title.IsEmpty()) {
        title.RemoveLast();
        dc.GetTextExtent(title + ell, &tw, nullptr);
        if (tw <= availW) { title += ell; break; }
      }
    }

    wxColour fg = ShouldUseDarkColors() ? wxColour(230, 230, 230)
                                        : wxColour(20, 20, 20);
    dc.SetTextForeground(fg);
    dc.GetTextExtent(title, &tw, &th);
    int tx = rect.x + (titleW - tw) / 2;
    int ty = titleY + (titleH - th) / 2;
    dc.DrawText(title, tx, ty);
  }
}

void CardsBase::MarkCardDirty(int index) {
  if (index < 0 || m_cols <= 0)
    return;
  int row = index / m_cols;
  int col = index % m_cols;

  m_dirtyCards.push_back(index);
  if (!m_redrawTimer.IsRunning())
    m_redrawTimer.StartOnce(16);

  // RefreshRect ожидает client coordinates. m_gridOffsetX + col*m_colW —
  // виртуальные, для карточек ниже кромки viewport уезжают за границу
  // клиентской области и игнорируются. 
  wxRect virt(m_gridOffsetX + col * m_colW, row * m_rowH, m_cardW, m_cardH);
  wxPoint clientTopLeft;
  CalcScrolledPosition(virt.x, virt.y, &clientTopLeft.x, &clientTopLeft.y);
  wxRect clientRect(clientTopLeft.x, clientTopLeft.y, virt.width, virt.height);
  RefreshRect(clientRect, false);
}

void CardsBase::OnRedrawTimer(wxTimerEvent &) {
  if (m_dirtyCards.empty())
    return;
  wxRect dirty;
  bool hasDirty = false;
  for (int idx : m_dirtyCards) {
    if (idx < 0 || idx >= (int)m_channels.size() || m_cols <= 0)
      continue;
    int row = idx / m_cols;
    int col = idx % m_cols;
    // См. MarkCardDirty: RefreshRect ожидает client coordinates,
    // конвертируем через CalcScrolledPosition.
    wxRect virt(m_gridOffsetX + col * m_colW, row * m_rowH, m_cardW, m_cardH);
    wxPoint clientTopLeft;
    CalcScrolledPosition(virt.x, virt.y, &clientTopLeft.x, &clientTopLeft.y);
    wxRect clientRect(clientTopLeft.x, clientTopLeft.y, virt.width,
                      virt.height);
    dirty.Union(clientRect);
    hasDirty = true;
  }
  m_dirtyCards.clear();
  if (hasDirty)
    RefreshRect(dirty, false);
}

void CardsBase::OnPaint(wxPaintEvent &) {
  PROFILE_SCOPE("OnPaint");
  const int dark = ShouldUseDarkColors() ? 1 : 0;
  if (m_tileThemeDark != dark) {
    const bool first = (m_tileThemeDark < 0);
    m_tileThemeDark = dark;
    if (!first) {
      LOG_DEBUG("CardsBase: theme changed -> rebuild tiles");
      ClearAllCaches(true);
      // BG placeholder checked only by cs and size (RenderTile) —
      // theme not in its key, clear explicitly.
      m_cachedTileBG = wxBitmap();
      m_cachedTileBG_CS = 0.0;
      OnThemeChanged();
    }
  }

  int sx, sy;
  GetViewStart(&sx, &sy);
  int px, py;
  GetScrollPixelsPerUnit(&px, &py);
  if (px <= 0)
    px = 1;
  if (py <= 0)
    py = 1;
  int scrollY = sy * py;

  wxAutoBufferedPaintDC dc(this);
  PrepareDC(dc);
  dc.SetBackground(wxBrush(GetBackgroundColour()));
  dc.Clear();

  if (m_cols <= 0 || m_rowH <= 0)
    return;

  const int clientH = GetClientSize().GetHeight();
  int firstRow = scrollY / m_rowH;
  int lastRow = (scrollY + clientH + m_rowH - 1) / m_rowH;
  if (firstRow < 0)
    firstRow = 0;

  const size_t maxRows =
      m_channels.empty() ? 1 : (m_channels.size() + m_cols - 1) / m_cols;
  if (lastRow > (int)maxRows)
    lastRow = (int)maxRows;

  for (int row = firstRow; row < lastRow; ++row) {
    int y = row * m_rowH;
    for (int col = 0; col < m_cols; ++col) {
      int index = row * m_cols + col;
      if (index >= (int)m_channels.size())
        break;

      auto *ptr = m_tileCache.Get((size_t)index);

      if (ptr && *ptr && (*ptr)->IsOk()) {
        int x = m_gridOffsetX + col * m_colW;
        dc.DrawBitmap(**ptr, x, y, true);
        continue;
      }

      RenderTile((size_t)index);

      ptr = m_tileCache.Get((size_t)index);
      if (ptr && *ptr && (*ptr)->IsOk()) {
        int x = m_gridOffsetX + col * m_colW;
        dc.DrawBitmap(**ptr, x, y, true);
      }
    }
  }

  if (m_hoverIndex >= 0) {
    DrawCardFrame(dc, m_hoverIndex, wxColour(140, 140, 140), 2);
  }

  if (m_focusIndex >= 0) {
    DrawCardFrame(dc, m_focusIndex, wxColour(140, 140, 140), 3);
  }
}
