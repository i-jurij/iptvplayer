#include "Application.h"
#include "CardsBase.h"
#include "LogControl.h"
#include "MainFrame.h"
#include "Profiler.h"
#include "Utils.h"
#include "epg/EPGData.h"
#include "epg/EPGManager.h"

#include <wx/clipbrd.h>
#include <wx/tooltip.h>

int CardsBase::HitTestIndex(const wxPoint &pos, bool &fav,
                            wxRect *outRect) const {
  fav = false;

  if (m_cols <= 0 || m_rowH <= 0 || m_colW <= 0)
    return -1;

  int vx, vy;
  CalcUnscrolledPosition(pos.x, pos.y, &vx, &vy);

  int localVx = vx - m_gridOffsetX;

  if (localVx < 0)
    return -1;
  if (localVx >= m_cols * m_colW)
    return -1;

  const int col = localVx / m_colW;
  const int row = vy / m_rowH;

  if (col < 0 || row < 0)
    return -1;

  const size_t index = (size_t)row * (size_t)m_cols + (size_t)col;
  if (index >= m_channels.size())
    return -1;

  const int localX = localVx - col * m_colW;
  const int localY = vy - row * m_rowH;

  if (localX < 0 || localX >= m_cardW || localY < 0 || localY >= m_cardH)
    return -1;

  const int cardX = m_gridOffsetX + col * m_colW;
  const int cardY = row * m_rowH;

  if (outRect)
    *outRect = wxRect(cardX, cardY, m_cardW, m_cardH);

  wxRect starRect = GetStarRect(col, row);
  fav = starRect.Contains(vx, vy);

  return (int)index;
}

void CardsBase::OnMouseEnter(wxMouseEvent &evt) {
  m_mouseInside = true;
  m_lastMouseClientPos = ScreenToClient(wxGetMousePosition());
  evt.Skip();
}

void CardsBase::OnMouseMove(wxMouseEvent &evt) {
  wxPoint pos = evt.GetPosition();
  m_lastMouseClientPos = pos;

  bool fav = false;
  int idx = HitTestIndex(pos, fav, nullptr);

  UpdateTooltip(idx);
  UpdateHoverAtPoint(pos);

  evt.Skip();
}

void CardsBase::OnMouseLeave(wxMouseEvent &evt) {
  m_mouseInside = false;
  m_lastTooltipIndex = -1;
  UnsetToolTip();

  if (m_hoverIndex >= 0) {
    int old = m_hoverIndex;
    m_hoverIndex = -1;
    InvalidateCardClientRectByIndex(old);
  }

  evt.Skip();
}

void CardsBase::OnMouseDown(wxMouseEvent &evt) {
  bool fav = false;
  wxRect rect;
  int idx = HitTestIndex(evt.GetPosition(), fav, &rect);
  if (idx < 0)
    return;

  if (!fav && idx != m_focusIndex) {
    int oldFocus = m_focusIndex;
    m_focusIndex = idx;
    if (oldFocus >= 0)
      InvalidateCardClientRectByIndex(oldFocus);
    InvalidateCardClientRectByIndex(idx);
  }

  OnCardClick((size_t)idx, fav, rect);
  evt.Skip();
}

void CardsBase::OnResize(wxSizeEvent &evt) {
  evt.Skip(); // wx native scrollbars adjustment — always
  const wxSize sz = GetClientSize();
  if (m_cols > 0 && sz == m_lastLayoutClientSize)
    return; // size unchanged — layout already current
  if (IsShown()) {
    m_lastLayoutClientSize = sz;
    UpdateLayout();
    InitLRULimits();
  } else {
    int winId = this->GetId();
    CallAfterSafeById(winId, [](wxWindow *w) {
      auto *self = dynamic_cast<CardsBase *>(w);
      if (!self)
        return;
      if (self->IsShown()) {
        self->m_lastLayoutClientSize = self->GetClientSize();
        self->UpdateLayout();
        self->InitLRULimits();
      }
    });
  }
}

void CardsBase::OnDestroy(wxWindowDestroyEvent &evt) {
  m_closing = true;
  evt.Skip();
}

void CardsBase::OnScrollStop(wxTimerEvent &) {
  if (m_closing)
    return;

  wxLongLong now = wxGetUTCTimeMillis();
  if (now < m_skipWarmupUntil)
    return;

  WarmUpTiles();
}

void CardsBase::OnScroll(wxScrollWinEvent &evt) {
  int oldY = m_lastScrollY;

  int sx, sy;
  GetViewStart(&sx, &sy);

  int px, py;
  GetScrollPixelsPerUnit(&px, &py);
  if (py <= 0)
    py = 1;

  int newY = sy * py;
  int deltaY = newY - oldY;

  wxLongLong now = wxGetUTCTimeMillis();
  int dt = 0;
  if (m_lastScrollEvent > 0) {
    wxLongLong delta = now - m_lastScrollEvent;
    if (delta > 0) {
      dt = static_cast<int>(delta.GetLo());
    }
  }
  m_lastScrollEvent = now;

  // направление
  if (deltaY > 0)
    m_scrollDirection = +1;
  else if (deltaY < 0)
    m_scrollDirection = -1;
  else
    m_scrollDirection = 0;

  // быстрый скролл → пропустить warmup
  if (std::abs(deltaY) > 2 * m_rowH && dt < 50) {
    m_skipWarmupUntil = now + 80; // короткая пауза
  }

  // всегда перезапускаем debounce‑таймер
  m_scrollStopTimer.StartOnce(80);

  m_lastScrollY = newY;

  // если очень быстрый скролл — сбросить очередь
  if (m_rowH > 0 && std::abs(deltaY) > 15 * m_rowH) {
    m_logoQueuePQ.clear();
    if (m_logoTimer.IsRunning())
      m_logoTimer.Stop();
  }

  // Near-bottom trigger for infinite scroll. Guarded against empty list
  // so a fresh panel (before first SetItems) does not spuriously fire.
  if (m_rowH > 0 && !m_channels.empty()) {
    const int vh = GetVirtualSize().GetHeight();
    const int ch = GetClientSize().GetHeight();
    if (vh > 0 && newY + ch >= vh - 3 * m_rowH)
      OnNearBottom();
  }

  evt.Skip();
}

void CardsBase::OnMouseWheel(wxMouseEvent &evt) {
  int rot = evt.GetWheelRotation();
  wxLongLong now = wxGetUTCTimeMillis();
  int dt = 0;
  if (m_lastScrollEvent > 0) {
    wxLongLong delta = now - m_lastScrollEvent;
    if (delta > 0) {
      dt = static_cast<int>(delta.GetLo());
    }
  }
  m_lastScrollEvent = now;

  if (rot < 0)
    m_scrollDirection = +1;
  else if (rot > 0)
    m_scrollDirection = -1;

  // быстрый скролл → пропустить warmup
  if (std::abs(rot) > 120 && dt < 50) {
    m_skipWarmupUntil = now + 80;
  }

  // debounce‑таймер
  m_scrollStopTimer.StartOnce(80);

  int winId = this->GetId();
  CallAfterSafeById(winId, [](wxWindow *w) {
    auto *self = dynamic_cast<CardsBase *>(w);
    if (!self)
      return;
    if (self->m_mouseInside) {
      self->UpdateHoverAtPoint(self->m_lastMouseClientPos);
    }
    // Near-bottom trigger (wheel scroll applied by default handler; check
    // here in CallAfter so the new position is already in effect).
    if (self->m_rowH > 0 && !self->m_channels.empty()) {
      int sy = 0;
      self->GetViewStart(nullptr, &sy);
      int py = 20;
      self->GetScrollPixelsPerUnit(nullptr, &py);
      if (py <= 0)
        py = 20;
      const int y = sy * py;
      const int vh = self->GetVirtualSize().GetHeight();
      const int ch = self->GetClientSize().GetHeight();
      if (vh > 0 && y + ch >= vh - 3 * self->m_rowH)
        self->OnNearBottom();
    }
  });

  evt.Skip();
}

void CardsBase::UpdateTooltip(int index) {
  if (index == m_lastTooltipIndex)
    return;

  if (index < 0 || index >= static_cast<int>(m_channels.size())) {
    UnsetToolTip();
    m_lastTooltipIndex = index;
    return;
  }

  UnsetToolTip();
  m_lastTooltipIndex = index;

  const Channel &ch = m_channels[index];

  wxString name = wxString::FromUTF8(ch.getName());
  wxString group = wxString::FromUTF8(ch.getGroupTitle());
  wxString country = wxString::FromUTF8(ch.getCountry());
  wxString lang = wxString::FromUTF8(ch.getLanguage());

  auto normalize = [](wxString &s) {
    s.Trim(true).Trim(false);
    if (s.IsEmpty())
      return;
    if (s.CmpNoCase("undefined") == 0 || s.CmpNoCase("null") == 0 ||
        s.CmpNoCase("none") == 0) {
      s.clear();
    }
  };

  normalize(group);
  normalize(country);
  normalize(lang);

  wxString tip;
  tip << name;

  if (!group.IsEmpty())
    tip << "\n" << group;

  if (!country.IsEmpty() || !lang.IsEmpty()) {
    tip << "\n";
    if (!country.IsEmpty())
      tip << country;
    if (!country.IsEmpty() && !lang.IsEmpty())
      tip << " • ";
    if (!lang.IsEmpty())
      tip << lang;
  }

  if (tip.IsEmpty()) {
    UnsetToolTip();
    return;
  }

  // Добавляем текущую программу из EPG (если доступна)
  Application *app = static_cast<Application *>(wxTheApp);
  if (app && index >= 0 && index < (int)m_channels.size()) {
    EPGManager *epg = app->GetEPGManager();
    if (epg && epg->IsLoaded()) {
      const Channel &ch = m_channels[index];
      std::string tvgId = ch.getTvgId();
      if (!tvgId.empty()) {
        EpgProgram prog = epg->GetCurrentProgram(tvgId);
        if (!prog.title.empty()) {
          // Format, а не конкатенация: переводчик должен уметь
          // поменять порядок слов вокруг названия программы.
          tip << "\n" << wxString::Format(
                             _U("Program: %s"),
                             wxString::FromUTF8(prog.title));
        }
      }
    }
  }

  CallAfter([this, tip]() {
    SetToolTip(wxEmptyString);
    SetToolTip(tip);
  });
}

void CardsBase::UpdateHoverAtPoint(const wxPoint &clientPos) {
  bool fav = false;
  wxRect dummy;
  int newHover = HitTestIndex(clientPos, fav, &dummy);

  if (newHover == m_hoverIndex && fav == m_hoverFav)
    return;

  int oldHover = m_hoverIndex;

  m_hoverIndex = newHover;
  m_hoverFav = fav;

  if (oldHover >= 0)
    InvalidateCardClientRectByIndex(oldHover);
  if (m_hoverIndex >= 0)
    InvalidateCardClientRectByIndex(m_hoverIndex);
}

void CardsBase::OnKeyDown(wxKeyEvent &evt) {
  if (!this->IsShownOnScreen() || m_channels.empty()) {
    evt.Skip();
    return;
  }

  const int key = evt.GetKeyCode();

  if (m_focusIndex < 0)
    m_focusIndex = 0;

  auto moveFocus = [&](int newIndex) {
    if (newIndex < 0 || newIndex >= (int)m_channels.size())
      return;

    int old = m_focusIndex;
    m_focusIndex = newIndex;

    if (old >= 0 && old != newIndex)
      InvalidateCardClientRectByIndex(old, false);
    InvalidateCardClientRectByIndex(newIndex, false);
  };

  auto ensureVisible = [&](int index) {
    int row = index / m_cols;

    int sx, sy;
    GetViewStart(&sx, &sy);
    int px, py;
    GetScrollPixelsPerUnit(&px, &py);
    if (py <= 0)
      py = 1;

    int viewTop = sy * py;
    int viewBottom = viewTop + GetClientSize().GetHeight();

    int itemTop = row * m_rowH;
    int itemBottom = itemTop + m_rowH;

    if (itemTop < viewTop) {
      Scroll(-1, itemTop / py);
    } else if (itemBottom > viewBottom) {
      Scroll(-1, (itemBottom - GetClientSize().GetHeight()) / py);
    }
  };

  const int totalRows = (int)((m_channels.size() + m_cols - 1) / m_cols);
  int curRow = m_focusIndex / m_cols;
  int curCol = m_focusIndex % m_cols;

  int clientH = GetClientSize().GetHeight();
  if (clientH <= 0)
    clientH = m_rowH;

  switch (key) {
  case WXK_LEFT:
    if (curCol > 0) {
      int ni = m_focusIndex - 1;
      moveFocus(ni);
      ensureVisible(ni);
      if (m_onSelect && ni >= 0 && ni < (int)m_channels.size()) {
        m_onSelect(m_channels[ni], ni, wxRect());
      }
    }
    break;

  case WXK_RIGHT:
    if (m_focusIndex + 1 < (int)m_channels.size()) {
      int ni = m_focusIndex + 1;
      moveFocus(ni);
      ensureVisible(ni);
      if (m_onSelect && ni >= 0 && ni < (int)m_channels.size()) {
        m_onSelect(m_channels[ni], ni, wxRect());
      }
    }
    break;

  case WXK_UP:
    if (curRow > 0) {
      int ni = m_focusIndex - m_cols;
      moveFocus(ni);
      ensureVisible(ni);
      if (m_onSelect && ni >= 0 && ni < (int)m_channels.size()) {
        m_onSelect(m_channels[ni], ni, wxRect());
      }
    }
    break;

  case WXK_DOWN:
    if (m_focusIndex + m_cols < (int)m_channels.size()) {
      int ni = m_focusIndex + m_cols;
      moveFocus(ni);
      ensureVisible(ni);
      if (m_onSelect && ni >= 0 && ni < (int)m_channels.size()) {
        m_onSelect(m_channels[ni], ni, wxRect());
      }
    }
    break;

  case WXK_PAGEUP:
  case 380: {
    int sx, sy;
    GetViewStart(&sx, &sy);
    int px, py;
    GetScrollPixelsPerUnit(&px, &py);
    if (py <= 0)
      py = 1;

    int rowsVisible = clientH / m_rowH;
    if (rowsVisible < 1)
      rowsVisible = 1;

    int targetRow = curRow - rowsVisible;
    if (targetRow < 0)
      targetRow = 0;

    int targetTop = targetRow * m_rowH;
    Scroll(-1, targetTop / py);

    GetViewStart(&sx, &sy);
    int realTop = sy * py;
    int focusRow = (realTop + m_rowH / 2) / m_rowH;
    int index = focusRow * m_cols;
    if (index >= (int)m_channels.size())
      index = (int)m_channels.size() - 1;

    moveFocus(index);

    if (m_onSelect && index >= 0 && index < (int)m_channels.size()) {
      m_onSelect(m_channels[index], index, wxRect());
    }
    break;
  }

  case WXK_PAGEDOWN:
  case 381: {
    int sx, sy;
    GetViewStart(&sx, &sy);
    int px, py;
    GetScrollPixelsPerUnit(&px, &py);
    if (py <= 0)
      py = 1;

    int rowsVisible = clientH / m_rowH;
    if (rowsVisible < 1)
      rowsVisible = 1;

    int targetRow = curRow + rowsVisible;
    if (targetRow >= totalRows)
      targetRow = totalRows - 1;

    int targetTop = targetRow * m_rowH;
    Scroll(-1, targetTop / py);

    GetViewStart(&sx, &sy);
    int realTop = sy * py;
    int focusRow = (realTop + m_rowH / 2) / m_rowH;
    int index = focusRow * m_cols;
    if (index >= (int)m_channels.size())
      index = (int)m_channels.size() - 1;

    moveFocus(index);

    if (m_onSelect && index >= 0 && index < (int)m_channels.size()) {
      m_onSelect(m_channels[index], index, wxRect());
    }
    break;
  }

  case WXK_HOME:
  case 375:
    Scroll(-1, 0);
    moveFocus(0);
    if (m_onSelect) {
      m_onSelect(m_channels[0], 0, wxRect());
    }
    break;

  case WXK_END:
  case 382: {
    int lastIndex = (int)m_channels.size() - 1;

    int px, py;
    GetScrollPixelsPerUnit(&px, &py);
    if (py <= 0)
      py = 1;

    int totalH = totalRows * m_rowH;
    int targetTop = std::max(0, totalH - clientH);

    Scroll(-1, targetTop / py);
    moveFocus(lastIndex);
    if (m_onSelect && lastIndex >= 0) {
      m_onSelect(m_channels[lastIndex], lastIndex, wxRect());
    }
    break;
  }

  case WXK_SPACE: {
    if (m_focusIndex < 0 || m_focusIndex >= (int)m_channels.size())
      break;

    if (m_cols <= 0 || m_cardW <= 0 || m_cardH <= 0)
      break;

    int idx = m_focusIndex;
    int oldFocus = m_focusIndex;

    int col = idx % m_cols;
    int row = idx / m_cols;
    int cardX = m_gridOffsetX + col * m_colW;
    int cardY = row * m_rowH;
    wxRect rect(cardX, cardY, m_cardW, m_cardH);

    OnCardClick(static_cast<size_t>(idx), true, rect);

    m_focusIndex = idx;

    if (oldFocus >= 0 && oldFocus != m_focusIndex)
      InvalidateCardClientRectByIndex(oldFocus, false);
    InvalidateCardClientRectByIndex(m_focusIndex, false);

    {
      int sx, sy;
      GetViewStart(&sx, &sy);
      int px, py;
      GetScrollPixelsPerUnit(&px, &py);
      if (py <= 0)
        py = 1;

      int viewTop = sy * py;
      int viewBottom = viewTop + GetClientSize().GetHeight();

      int itemTop = row * m_rowH;
      int itemBottom = itemTop + m_rowH;

      if (itemTop < viewTop) {
        Scroll(-1, itemTop / py);
      } else if (itemBottom > viewBottom) {
        Scroll(-1, (itemBottom - GetClientSize().GetHeight()) / py);
      }
    }

    CallAfter([this, idx, oldFocus]() {
      if (IsBeingDeleted() || !IsShownOnScreen())
        return;

      m_focusIndex = idx;

      if (oldFocus >= 0 && oldFocus != m_focusIndex)
        InvalidateCardClientRectByIndex(oldFocus, false);
      InvalidateCardClientRectByIndex(m_focusIndex, false);

      int row = idx / m_cols;
      int sx, sy;
      GetViewStart(&sx, &sy);
      int px, py;
      GetScrollPixelsPerUnit(&px, &py);
      if (py <= 0)
        py = 1;

      int viewTop = sy * py;
      int viewBottom = viewTop + GetClientSize().GetHeight();
      int itemTop = row * m_rowH;
      int itemBottom = itemTop + m_rowH;

      if (itemTop < viewTop) {
        Scroll(-1, itemTop / py);
      } else if (itemBottom > viewBottom) {
        Scroll(-1, (itemBottom - GetClientSize().GetHeight()) / py);
      }
    });

    return;
  }

  case WXK_RETURN:
  case WXK_NUMPAD_ENTER: {
    if (m_focusIndex < 0 || m_focusIndex >= (int)m_channels.size())
      break;
    const Channel &ch = m_channels[m_focusIndex];
    if (m_onSelect)
      m_onSelect(ch, m_focusIndex, wxRect()); // загружаем EPG
    MainFrame *mf = dynamic_cast<MainFrame *>(wxGetTopLevelParent(this));
    if (mf) {
      mf->PlayChannel(ch); // запускаем видео
    }
    return;
  }

  default:
    evt.Skip();
    return;
  }
}

void CardsBase::OnContextMenu(wxContextMenuEvent &evt) {
  wxPoint pos = evt.GetPosition();
  if (pos == wxDefaultPosition) {
    pos = wxGetMousePosition();
  }

  wxPoint clientPos = ScreenToClient(pos);
  bool fav = false;
  wxRect rect;
  int idx = HitTestIndex(clientPos, fav, &rect);
  if (idx < 0)
    return;

  // Правый клик не порождает EVT_LEFT_DOWN, поэтому фокус не выставляется
  // автоматически. Ставим его вручную, чтобы карточка была визуально
  // выделена и Play из меню работал как обычный клик.
  if (idx != m_focusIndex) {
    int oldFocus = m_focusIndex;
    m_focusIndex = idx;
    if (oldFocus >= 0)
      InvalidateCardClientRectByIndex(oldFocus);
    InvalidateCardClientRectByIndex(idx);
    Refresh();
  }

  wxMenu menu;
  int idPlay = wxNewId();
  int idCopyUrl = wxNewId();
  int idCopyName = wxNewId();
  int idRemove = wxNewId();
  menu.Append(idPlay, _U("Play"));
  menu.AppendSeparator();
  menu.Append(idCopyUrl, _U("Copy URL"));
  menu.Append(idCopyName, _U("Copy Name"));
  menu.Append(idRemove, m_isFavoritesCards ? _U("Remove from favorites")
                                           : _U("Remove from playlist"));

  int selection = GetPopupMenuSelectionFromUser(menu);
  if (selection == idPlay) {
    const Channel &ch = m_channels[idx];
    if (m_onSelect)
      m_onSelect(ch, (size_t)idx, rect);
    MainFrame *mf = GetMainFrame();
    if (mf)
      mf->PlayChannel(ch);
  } else if (selection == idCopyUrl) {
    if (wxTheClipboard->Open()) {
      wxTheClipboard->SetData(
          new wxTextDataObject(wxString::FromUTF8(m_channels[idx].getUrl())));
      wxTheClipboard->Close();
    }
  } else if (selection == idCopyName) {
    if (wxTheClipboard->Open()) {
      wxTheClipboard->SetData(
          new wxTextDataObject(wxString::FromUTF8(m_channels[idx].getName())));
      wxTheClipboard->Close();
    }
  } else if (selection == idRemove) {
    MainFrame *mf = GetMainFrame();
    if (!mf)
      return;

    if (m_isFavoritesCards) {
      mf->getApplication()->getFavoritesManager().remove(m_channels[idx]);
      mf->refreshFavorites();
    } else {
      mf->RemoveChannelFromPlaylist(m_channels[idx]);
    }
  }
}
