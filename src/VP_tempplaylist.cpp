#include "ConfigManager.h"
#include "EventIDs.h"
#include "LogControl.h"
#include "Utils.h"
#include "Utils_FsPath.h"
#include "Utils_UI.h"
#include "VP_SvgIcon.h"
#include "VideoPanel.h"

#include <algorithm>   // std::shuffle/sort/greater/binary_search/lower_bound
#include <map>         // фильтрация OriginalOrder по путям (правка 5)
#include <random>
#include <utility>     // std::move, std::swap
#include <wx/dir.h>
#include <wx/filename.h>
#include <wx/splitter.h>

#include <fstream>
#include <memory>
#include <sstream>

// Название канала из строки #EXTINF: титул после ПЕРВОЙ запятой вне
// кавычек (запятые бывают и в атрибутах group-title="A,B", и в самом
// титуле "Hello, World"), иначе tvg-id="...", иначе — хвост URL.
static wxString ExtinfName(const wxString &extinfLine, const wxString &url) {
  const std::string s = extinfLine.ToUTF8().data();

  size_t comma = std::string::npos;
  bool inQuotes = false;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '"')
      inQuotes = !inQuotes;
    else if (s[i] == ',' && !inQuotes) {
      comma = i;
      break;
    }
  }

  wxString name;
  if (comma != std::string::npos) {
    name = wxString::FromUTF8(s.substr(comma + 1));
    name.Trim(true).Trim(false);
  }
  if (name.IsEmpty()) { // титла нет — пробуем tvg-id="..."
    const size_t p = s.find("tvg-id=\"");
    if (p != std::string::npos) {
      const size_t e = s.find('"', p + 8);
      if (e != std::string::npos)
        name = wxString::FromUTF8(s.substr(p + 8, e - p - 8));
    }
  }
  if (name.IsEmpty())
    name = MediaDisplayName(url, name); // фолбек — хвост ссылки
  return name;
}

// Экранирование поля v2-формата: '|' — разделитель, '%' — escape,
// control-символы — для безопасности любого backend конфига.
static std::string TempEncField(const std::string &s) {
  static const char hex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    if (c == '%' || c == '|' || c < 0x20 || c == 0x7F) {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 0x0F];
    } else {
      out += (char)c;
    }
  }
  return out;
}

// Обратное к TempEncField; невалидные последовательности проходят как есть.
static std::string TempDecField(const std::string &s) {
  auto h = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      int a = h(s[i + 1]), b = h(s[i + 2]);
      if (a >= 0 && b >= 0) {
        out += (char)((a << 4) | b);
        i += 2;
        continue;
      }
    }
    out += s[i];
  }
  return out;
}

void VideoPanel::LoadTempPlaylistFromConfig() {
  Application *app = dynamic_cast<Application *>(wxTheApp);
  if (!app)
    return;

  ConfigManager *cfg = app->getConfigManager();
  if (!cfg)
    return;

  std::string raw = cfg->getSetting("temp_playlist", "");
  if (raw.empty())
    return;

  wxArrayString files;
  wxArrayString names;

  if (raw.rfind("v2|", 0) == 0) {
    // v2: "v2|path1|name1|path2|name2|..."
    std::vector<std::string> parts;
    {
      std::stringstream ss(raw);
      std::string item;
      while (std::getline(ss, item, '|'))
        parts.push_back(std::move(item));
    }
    // parts[0] == "v2"; остальные — пары (path, name).
    // Сирота без имени (ручное редактирование/миграция) → пустое имя.
    for (size_t i = 1; i < parts.size(); i += 2) {
      std::string p = TempDecField(parts[i]);
      if (p.empty())
        continue;
      files.Add(wxString::FromUTF8(p));
      names.Add((i + 1 < parts.size())
                    ? wxString::FromUTF8(TempDecField(parts[i + 1]))
                    : wxString());
    }
  } else {
    // backward-compat: старый формат "path1;path2;..." — имён нет.
    std::stringstream ss(raw);
    std::string item;
    while (std::getline(ss, item, ';')) {
      if (!item.empty()) {
        files.Add(wxString::FromUTF8(item));
        names.Add(wxString()); // пусто → фолбек на хвост URL
      }
    }
  }

  if (files.IsEmpty())
    return;

  AddToTempPlaylist(files, names);

  int idx = cfg->getInt("temp_playlist_index", -1);
  if (idx >= 0 && idx < static_cast<int>(m_tempPlaylist.size())) {
    m_tempCurrentIndex = idx;
  }

  // Состояние shuffle после перезапуска: флаг и исходный порядок.
  m_shuffleActive = cfg->getInt("temp_playlist_shuffled", 0) != 0;
  m_tempPlaylistOriginalOrder.clear();
  const std::string origRaw = cfg->getSetting("temp_playlist_original", "");
  if (m_shuffleActive && origRaw.rfind("v2|", 0) == 0) {
    std::stringstream ss(origRaw);
    std::string item;
    bool first = true;
    while (std::getline(ss, item, '|')) {
      if (first) {
        first = false;
        continue;
      } // маркер "v2"
      std::string p = TempDecField(item);
      if (p.empty())
        continue;
      TempEntry e;
      e.path = wxString::FromUTF8(p);
      e.name = wxString();
      m_tempPlaylistOriginalOrder.push_back(std::move(e));
    }
  }

  // Синхронизация UI кнопки shuffle после перезапуска.
  if (m_btnShuffle) {
    if (m_shuffleActive) {
      m_btnShuffle->SetBackgroundColour(wxColour(80, 120, 255));
    } else {
      m_btnShuffle->SetBackgroundColour(wxNullColour);
    }
    m_btnShuffle->Refresh();
  }

  if (m_tempPlaylist.size() > 1) {
    ShowTempPlaylist();
  }
  // восстанавливаем выделение после загрузки
  if (m_tempCurrentIndex >= 0) {
    m_tempPlaylistList->SetItemState(m_tempCurrentIndex, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
    m_tempPlaylistList->EnsureVisible(m_tempCurrentIndex);
  }
}

void VideoPanel::SaveTempPlaylistToConfig() {
  Application *app = dynamic_cast<Application *>(wxTheApp);
  if (!app)
    return;

  ConfigManager *cfg = app->getConfigManager();
  if (!cfg)
    return;

  if (m_tempPlaylist.empty()) {
    cfg->removeSetting("temp_playlist");
    cfg->removeSetting("temp_playlist_index");
    cfg->removeSetting("temp_playlist_shuffled");
    cfg->removeSetting("temp_playlist_original");
    return;
  }

  std::string joined = "v2";
  for (const auto &e : m_tempPlaylist) {
    joined += '|';
    joined += TempEncField(std::string(e.path.ToUTF8().data()));
    joined += '|';
    joined += TempEncField(std::string(e.name.ToUTF8().data()));
  }

  // loadSettings() пересоздаёт ВЕСЬ конфиг к дефолтам при файле > 5 MiB.
  // Гигантский m3u не должен убивать настройки — не персистим его.
  // Запас 1 MiB до лимита: прочий конфиг — единицы KiB.
  if (joined.size() > 4u * 1024u * 1024u) {
    LOG_WARN("SaveTempPlaylistToConfig: playlist too large to persist "
             "(%lu bytes), skipping",
             (unsigned long)joined.size());
    cfg->removeSetting("temp_playlist");
    cfg->removeSetting("temp_playlist_index");
    cfg->removeSetting("temp_playlist_shuffled");
    cfg->removeSetting("temp_playlist_original");
    return;
  }

  // Пишем в память. На диск уйдёт ближайшим saveSettings (запуск трека,
  // resume, штатный выход: ~VideoPanel -> Save -> ~ConfigManager -> save).
  cfg->setSetting("temp_playlist", joined);
  cfg->setInt("temp_playlist_index", m_tempCurrentIndex);

  // Состояние shuffle переживает перезапуск: флаг + исходный порядок.
  cfg->setInt("temp_playlist_shuffled", m_shuffleActive ? 1 : 0);
  if (m_shuffleActive && !m_tempPlaylistOriginalOrder.empty()) {
    std::string orig = "v2";
    for (const auto &e : m_tempPlaylistOriginalOrder) {
      orig += '|';
      orig += TempEncField(std::string(e.path.ToUTF8().data()));
    }
    if (orig.size() > 4u * 1024u * 1024u) {
      // Слишком велик: после рестарта порядок не восстановить — играем
      // сохранённый перемешанный (у фильтрации гард на пустой OriginalOrder).
      cfg->removeSetting("temp_playlist_original");
    } else {
      cfg->setSetting("temp_playlist_original", orig);
    }
  } else {
    cfg->removeSetting("temp_playlist_original");
  }
}

void VideoPanel::AddToTempPlaylist(const wxArrayString &files,
                                   const wxArrayString &names) {
  m_tempPlaylist.clear();
  m_tempPlaylist.reserve(files.size());
  for (size_t i = 0; i < files.size(); ++i) {
    TempEntry e;
    e.path = files[i];
    e.name = (i < names.size()) ? names[i] : wxString();
    m_tempPlaylist.push_back(std::move(e));
  }

  // Обновляем отображение списка (без сортировки)
  m_tempPlaylistList->DeleteAllItems();
  for (size_t i = 0; i < m_tempPlaylist.size(); ++i) {
    long idx =
        m_tempPlaylistList->InsertItem(i, wxString::Format("%d", (int)i + 1));
    wxString nm = m_tempPlaylist[i].name;
    if (nm.IsEmpty())
      nm = MediaDisplayName(m_tempPlaylist[i].path, m_tempPlaylist[i].name);
    m_tempPlaylistList->SetItem(idx, 1, nm);
  }

  m_tempPlaylistList->SetColumnWidth(1, wxLIST_AUTOSIZE);
  m_tempPlaylistList->SetColumnWidth(1, wxLIST_AUTOSIZE_USEHEADER);
  m_tempPlaylistList->SetColumnWidth(0, FromDIP(40));
}

bool VideoPanel::LoadPlaylistFile(const wxString &path, wxArrayString &out,
                                  wxArrayString *outNames, bool *outEmpty) {
  if (outEmpty)
    *outEmpty = false;

  std::ifstream f(ToFsPath(std::string(path.ToUTF8())), std::ios::binary);
  if (!f.is_open())
    return false;

  std::string line;

  // --- Пропускаем UTF-8 BOM, если есть ---
  {
    char bom[3] = {0};
    f.read(bom, 3);
    const std::streamsize got = f.gcount();
    // Файл короче 3 байт: read ставит eofbit|failbit, и seekg на потоке
    // с failbit — no-op (sentry). clear() возвращает поток в рабочее
    // состояние, чтобы мини-файл дочитался с начала.
    f.clear();
    const bool hasBom = got == 3 && bom[0] == '\xEF' && bom[1] == '\xBB' &&
                        bom[2] == '\xBF';
    f.seekg(hasBom ? 3 : 0);
  }

  wxFileName base(path);
  wxString baseDir = base.GetPath();

  bool sawContent = false; // есть строки, не являющиеся пустыми и комментариями
  wxString lastExtinf; // строка #EXTINF текущего элемента

  while (std::getline(f, line)) {
    // Убираем CRLF
    if (!line.empty() && line.back() == '\r')
      line.pop_back();

    if (line.empty())
      continue;

    // Комментарии
    if (line[0] == '#') {
      if (line.rfind("#EXTINF", 0) == 0)
        lastExtinf = wxString::FromUTF8(line);
      continue;
    }

    // Строка-кандидат: не пустая и не комментарий. Даже если FromUTF8
    // вернёт пусто (не-UTF8) — файл не пустой: это фолбек, а не «пусто».
    sawContent = true;
    
    wxString w = wxString::FromUTF8(line);
    if (w.empty())
      continue;

    // Относительные пути → делаем абсолютными
    if (!w.StartsWith("http://") && !w.StartsWith("https://") &&
        !w.StartsWith("rtsp://") && !wxFileName(w).IsAbsolute()) {
      wxFileName rel(baseDir, w);
      w = rel.GetFullPath();
    }

    if (outNames) {
      // Нет #EXTINF → пустая строка: хелпер сразу даст фолбек на хвост URL.
      // Саму строку URL в парсер титула НЕ передаём — в URL и именах
      // файлов бывают запятые.
      outNames->Add(ExtinfName(lastExtinf, w));
    }

    out.Add(w);

    //LOG_DEBUG("LoadPlaylistFile: add '%s'", w);

    lastExtinf.clear();
  }

  if (out.IsEmpty()) {
    if (outEmpty)
      *outEmpty = !sawContent; // файл открылся, содержательных строк нет
    return false;
  }
  return true;
}

void VideoPanel::PlayNextTempItem() {
  if (!m_isTempPlaylistPlaying)
    return;

  if (m_tempPlaylist.empty())
    return;

  int current = -1;

  if (m_tempCurrentIndex >= 0)
    current = m_tempCurrentIndex;
  else if (m_pendingTempPlay && m_pendingTempIndex >= 0)
    current = m_pendingTempIndex;
  else
    current = -1; // нет текущего → начинаем с начала списка (next = 0)

  int next = current + 1;

  if (next >= (int)m_tempPlaylist.size()) {
    Stop();
    return;
  }

  m_tempCurrentIndex = next;

  wxString path = m_tempPlaylist[next].path;

  m_tempState = TempPlayState::Loading;
  UpdateUiButtons();

  if (m_tempPlaylistList) {
    m_tempPlaylistList->SetItemState(next, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
    m_tempPlaylistList->EnsureVisible(next);
  }

  StartTempPlayAsync(path, next, false, "next");
}

void VideoPanel::OnTempPlaylistRemove() {
  // Собираем все выделенные строки (GetNextItem идёт по возрастанию)
  std::vector<long> toRemove;
  long item = -1;
  for (;;) {
    item = m_tempPlaylistList->GetNextItem(item, wxLIST_NEXT_ALL,
                                         wxLIST_STATE_SELECTED);
    if (item == -1)
      break;
    toRemove.push_back(item);
  }
  if (toRemove.empty())
    return;

  // Asc-копия для пересчёта индексов; удалять будем по desc.
  std::vector<long> removedAsc = toRemove;
  std::sort(removedAsc.begin(), removedAsc.end());

  const int oldSize = (int)m_tempPlaylist.size();
  const int oldCurrent = m_tempCurrentIndex;
  const int oldPending = m_pendingTempPlay ? m_pendingTempIndex : -1;

  auto isRemoved = [&removedAsc](long idx) {
    return std::binary_search(removedAsc.begin(), removedAsc.end(), idx);
  };
  // Старый индекс → новый (-1 если элемент удалён). Арифметика по индексам,
  // не поиск по пути: пути в плейлисте могут повторяться.
  auto mapIndex = [&removedAsc, &isRemoved](int oldIdx) -> int {
    if (oldIdx < 0 || isRemoved(oldIdx))
      return -1;
    const int below =
        (int)(std::lower_bound(removedAsc.begin(), removedAsc.end(),
                               (long)oldIdx) -
              removedAsc.begin());
    return oldIdx - below;
  };

  // Пересчёт ДО удаления, в старых индексах.
  int newCurrent = mapIndex(oldCurrent);
  if (oldCurrent >= 0 && newCurrent < 0) {
    // Текущий трек удалён: ближайший выживший справа, иначе слева.
    for (int i = oldCurrent + 1; i < oldSize; ++i) {
      if (!isRemoved(i)) {
        newCurrent = mapIndex(i);
        break;
      }
    }
    if (newCurrent < 0) {
      for (int i = oldCurrent - 1; i >= 0; --i) {
        if (!isRemoved(i)) {
          newCurrent = mapIndex(i);
          break;
        }
      }
    }
  }
  // Pending-запуск (Loading): тот же пересчёт — иначе на Playing выделится
  // чужой трек. Restore-кейс pending = -1 (файл вне плейлиста) не трогаем.
  const int newPending = mapIndex(oldPending);
  const bool pendingRemoved =
      m_pendingTempPlay && oldPending >= 0 && newPending < 0;

  // Удаляем с конца, чтобы индексы не смещались
  std::sort(toRemove.begin(), toRemove.end(), std::greater<long>());
  for (long idx : toRemove) {
    if (idx >= 0 && idx < (long)m_tempPlaylist.size()) {
      m_tempPlaylist.erase(m_tempPlaylist.begin() + idx);
      m_tempPlaylistList->DeleteItem(idx);
    }
  }

  // Если всё удалили → скрываем панель
  if (m_tempPlaylist.empty()) {
    ClearTempPlaylist();
    return;
  }

  m_tempCurrentIndex = newCurrent;
  if (m_tempCurrentIndex >= (int)m_tempPlaylist.size()) // страховка
    m_tempCurrentIndex = (int)m_tempPlaylist.size() - 1;

  if (pendingRemoved) {
    // Загружающийся трек удалён из списка: доигрывает как одиночный,
    // автопереход по плейлисту для него отключается.
    m_pendingTempPlay = false;
    m_pendingTempIndex = -1;
  } else if (m_pendingTempPlay) {
    m_pendingTempIndex = newPending;
  }

  if (m_tempCurrentIndex >= 0) {
    m_tempPlaylistList->SetItemState(m_tempCurrentIndex, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
    m_tempPlaylistList->EnsureVisible(m_tempCurrentIndex);
  }

  // Сохраняем изменения
  SaveTempPlaylistToConfig();
  m_tempPlaylistList->SetFocus();
}

void VideoPanel::OnTempPlaylistOpenFolder(wxCommandEvent &) {
  long sel = m_tempPlaylistList->GetNextItem(-1, wxLIST_NEXT_ALL,
                                             wxLIST_STATE_SELECTED);

  if (sel == wxNOT_FOUND)
    return;

  if (sel < 0 || sel >= (int)m_tempPlaylist.size())
    return;

  wxFileName fn(m_tempPlaylist[sel].path);
  wxString folder = fn.GetPath();

  if (!folder.empty())
    wxLaunchDefaultApplication(folder);
}

void VideoPanel::ShowTempPlaylist() {
  if (!m_splitter || !m_tempPlaylistPanel || !m_videoPanel)
    return;

  if (!m_splitter->IsSplit()) {
    m_splitter->SplitVertically(m_tempPlaylistPanel, m_videoPanel, 250);
  }

  m_tempPlaylistPanel->Show();
  Layout();
}

void VideoPanel::ClearTempPlaylist() {
  m_tempPlaylist.clear();

  if (m_tempPlaylistList)
    m_tempPlaylistList->DeleteAllItems();

  m_isTempPlaylistPlaying = false;
  m_tempCurrentIndex = -1;

  // сбрасываем имя при очистке плейлиста
  m_currentName.clear();

  if (m_splitter && m_splitter->IsSplit())
    m_splitter->Unsplit(m_tempPlaylistPanel);

  if (m_tempPlaylistPanel)
    m_tempPlaylistPanel->Hide();

  Layout();
  SaveTempPlaylistToConfig();
}

void VideoPanel::OnTempPlaylistListActivate(wxListEvent &evt) {
  if (evt.GetId() != ID_VP_TEMP_PLAYLIST_LIST)
    return;

  int sel = evt.GetIndex();
  if (sel < 0 || sel >= (int)m_tempPlaylist.size())
    return;

  wxString path = m_tempPlaylist[sel].path;

  // Помечаем pending запуск из temp playlist и сохраняем индекс
  m_pendingTempPlay = true;
  m_pendingTempIndex = sel;

  //LOG_DEBUG("OnTempPlaylistListActivate: pending set idx=%d",
    //        m_pendingTempIndex);
  m_tempState = TempPlayState::Loading;
  UpdateUiButtons();

  StartTempPlayAsync(path, sel, false, "activate");

  m_tempPlaylistList->SetItemState(sel, wxLIST_STATE_SELECTED,
                                   wxLIST_STATE_SELECTED);

  this->CallAfter([this, sel]() {
    if (m_tempPlaylistList) {
      m_tempPlaylistList->SetFocus();
      m_tempPlaylistList->EnsureVisible(sel);
    }
  });
}

void VideoPanel::OnTempPlaylistContextMenu(wxContextMenuEvent &evt) {
  if (evt.GetId() != ID_VP_TEMP_PLAYLIST_LIST)
    return;

  // Проверяем, есть ли выделенный элемент
  long sel = m_tempPlaylistList->GetNextItem(-1, wxLIST_NEXT_ALL,
                                             wxLIST_STATE_SELECTED);

  if (sel == wxNOT_FOUND)
    return;

  auto menuPtr = std::make_shared<wxMenu>();
  wxMenu &menu = *menuPtr;

  int idPlay = wxWindow::NewControlId();
  int idUp = wxWindow::NewControlId();
  int idDown = wxWindow::NewControlId();
  int idRename = wxWindow::NewControlId();
  int idRemove = wxWindow::NewControlId();
  int idClear = wxWindow::NewControlId();
  int idOpenFolder = wxWindow::NewControlId();

  menu.Append(idPlay, _U("Play (Enter)"));
  menu.Append(idUp, _U("Move up (Ctrl+↑)"));
  menu.Append(idDown, _U("Move down (Ctrl+↓)"));
  menu.AppendSeparator();
  menu.Append(idRename, _U("Rename (F2)"));
  menu.AppendSeparator();
  menu.Append(idRemove, _U("Remove (Delete)"));
  menu.Append(idClear, _U("Clear playlist (Ctrl+L)"));
  menu.AppendSeparator();
  menu.Append(idOpenFolder, _U("Open containing folder"));

  menu.Bind(
      wxEVT_MENU, [this](wxCommandEvent &) { TempPlaylistPlay(); }, idPlay);
  menu.Bind(
      wxEVT_MENU, [this](wxCommandEvent &) { TempPlaylistMoveUp(); }, idUp);
  menu.Bind(
      wxEVT_MENU, [this](wxCommandEvent &) { TempPlaylistMoveDown(); }, idDown);
  menu.Bind(
      wxEVT_MENU, [this](wxCommandEvent &) { TempPlaylistRename(); }, idRename);
  menu.Bind(
      wxEVT_MENU, [this](wxCommandEvent &) { OnTempPlaylistRemove(); },
      idRemove);
  menu.Bind(
      wxEVT_MENU, [this](wxCommandEvent &) { ClearTempPlaylist(); }, idClear);
  menu.Bind(wxEVT_MENU, &VideoPanel::OnTempPlaylistOpenFolder, this,
            idOpenFolder);

  CallAfter([this, menuPtr]() { PopupMenu(menuPtr.get()); });
}

void VideoPanel::TempPlaylistPlay() {
  long sel = m_tempPlaylistList->GetNextItem(-1, wxLIST_NEXT_ALL,
                                             wxLIST_STATE_SELECTED);
  if (sel < 0)
    return;

  wxString path = m_tempPlaylist[sel].path;

  // Помечаем pending запуск из temp playlist и сохраняем индекс
  m_pendingTempPlay = true;
  m_pendingTempIndex = (int)sel;

  //LOG_DEBUG("TempPlaylistPlay: pending set idx=%d", m_pendingTempIndex);
  m_tempState = TempPlayState::Loading;
  UpdateUiButtons();

  StartTempPlayAsync(path, sel, false, "manual");

  // Обновляем выделение в UI (UX), но не меняем m_tempCurrentIndex пока нет
  // Playing
  m_tempPlaylistList->SetItemState(sel, wxLIST_STATE_SELECTED,
                                   wxLIST_STATE_SELECTED);

  this->CallAfter([this, sel]() {
    if (m_tempPlaylistList) {
      m_tempPlaylistList->SetFocus();
      m_tempPlaylistList->EnsureVisible(sel);
    }
  });
}

void VideoPanel::TempPlaylistMoveUp() {
  long sel = m_tempPlaylistList->GetNextItem(-1, wxLIST_NEXT_ALL,
                                             wxLIST_STATE_SELECTED);
  if (sel <= 0)
    return;

  std::swap(m_tempPlaylist[sel], m_tempPlaylist[sel - 1]);

  // Пересчёт по позициям (не по путям): при дубликатах find-path
  // неоднозначен. Элемент sel переехал на sel-1; элемент sel-1 -> sel.
  auto remap = [sel](int &idx) {
    if (idx == (int)sel)
      idx = (int)(sel - 1);
    else if (idx == (int)(sel - 1))
      idx = (int)sel;
  };
  remap(m_tempCurrentIndex);
  if (m_pendingTempPlay)
    remap(m_pendingTempIndex);

  RefreshTempPlaylistWithoutSorting();

  m_tempPlaylistList->SetItemState(sel - 1, wxLIST_STATE_SELECTED,
                                   wxLIST_STATE_SELECTED);
  m_tempPlaylistList->SetFocus();
}

void VideoPanel::TempPlaylistMoveDown() {
  long sel = m_tempPlaylistList->GetNextItem(-1, wxLIST_NEXT_ALL,
                                             wxLIST_STATE_SELECTED);
  if (sel == wxNOT_FOUND || sel >= (long)m_tempPlaylist.size() - 1)
    return;

  std::swap(m_tempPlaylist[sel], m_tempPlaylist[sel + 1]);

  auto remap = [sel](int &idx) {
    if (idx == (int)sel)
      idx = (int)(sel + 1);
    else if (idx == (int)(sel + 1))
      idx = (int)sel;
  };
  remap(m_tempCurrentIndex);
  if (m_pendingTempPlay)
    remap(m_pendingTempIndex);

  RefreshTempPlaylistWithoutSorting();

  m_tempPlaylistList->SetItemState(sel + 1, wxLIST_STATE_SELECTED,
                                   wxLIST_STATE_SELECTED);
  m_tempPlaylistList->SetFocus();
}

void VideoPanel::RefreshTempPlaylistWithoutSorting() {
  m_tempPlaylistList->DeleteAllItems();

  for (size_t i = 0; i < m_tempPlaylist.size(); ++i) {
    long idx =
        m_tempPlaylistList->InsertItem(i, wxString::Format("%d", (int)i + 1));
    wxString nm = m_tempPlaylist[i].name;
    if (nm.IsEmpty())
      nm = MediaDisplayName(m_tempPlaylist[i].path, m_tempPlaylist[i].name);
    m_tempPlaylistList->SetItem(idx, 1, nm);
  }

  m_tempPlaylistList->SetColumnWidth(1, wxLIST_AUTOSIZE);
  m_tempPlaylistList->SetColumnWidth(1, wxLIST_AUTOSIZE_USEHEADER);
  m_tempPlaylistList->SetColumnWidth(0, FromDIP(40));

  // Восстановить выделение и фокус
  // Во время Loading m_tempCurrentIndex сброшен в -1 (StartTempPlayAsync),
  // но m_pendingTempIndex хранит актуальную позицию — без этого Move/Shuffle
  // во время загрузки сбрасывали бы выделение в 0.
  int target = m_tempCurrentIndex;
  if (target < 0 && m_pendingTempPlay && m_pendingTempIndex >= 0)
    target = m_pendingTempIndex;

  if (target >= 0 && target < (int)m_tempPlaylist.size()) {
    m_tempPlaylistList->SetItemState(target, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
    m_tempPlaylistList->EnsureVisible(target);
  } else if (!m_tempPlaylist.empty()) {
    m_tempCurrentIndex = 0;
    m_tempPlaylistList->SetItemState(0, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
    m_tempPlaylistList->EnsureVisible(0);
  }

  m_tempPlaylistList->SetFocus();
}

void VideoPanel::OnTempPlaylistKeyDown(wxKeyEvent &evt) {
  //LOG_DEBUG("OnTempPlaylistKeyDown: key=%d id=%d obj=%p", evt.GetKeyCode(),
    //        evt.GetId(), evt.GetEventObject());
  // helper: снять текущее выделение
  auto clearCurrentSelection = [this]() {
    long cur = m_tempPlaylistList->GetNextItem(-1, wxLIST_NEXT_ALL,
                                               wxLIST_STATE_SELECTED);
    if (cur != -1)
      m_tempPlaylistList->SetItemState(cur, 0, wxLIST_STATE_SELECTED);
  };

  long sel = m_tempPlaylistList->GetNextItem(-1, wxLIST_NEXT_ALL,
                                             wxLIST_STATE_SELECTED);
  long count = m_tempPlaylistList->GetItemCount();

  bool ctrl = evt.ControlDown();

  // CTRL + L → Clear playlist
  if (evt.ControlDown() &&
      (evt.GetKeyCode() == 'L' || evt.GetKeyCode() == 'l')) {
    ClearTempPlaylist();
    return;
  }

  switch (evt.GetKeyCode()) {
  // -------------------------
  // ENTER → Play
  // -------------------------
  case WXK_RETURN:
  case WXK_NUMPAD_ENTER:
    TempPlaylistPlay();
    evt.StopPropagation();
    return;
  // -------------------------
  // DELETE → Remove
  // -------------------------
  case WXK_DELETE:
    OnTempPlaylistRemove();
    evt.StopPropagation();
    return;

  case WXK_SPACE:
    if (m_playerController) {
      if (m_playerController->GetState() == PlayerState::Playing) {
        Pause();
      } else {
        Play();
      }
    }
    evt.StopPropagation();
    return;
  // -------------------------
  // CTRL + UP → Move Up
  // -------------------------
  case WXK_UP:
    if (ctrl) {
      TempPlaylistMoveUp();
      return;
    }
    if (sel > 0) {
      clearCurrentSelection();
      m_tempCurrentIndex = sel - 1;
      m_tempPlaylistList->SetItemState(
          m_tempCurrentIndex, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
      m_tempPlaylistList->EnsureVisible(m_tempCurrentIndex);
    }
    return;
  // -------------------------
  // CTRL + DOWN → Move Down
  // -------------------------
  case WXK_DOWN:
    if (ctrl) {
      TempPlaylistMoveDown();
      return;
    }
    if (sel >= 0 && sel < count - 1) {
      clearCurrentSelection();
      m_tempCurrentIndex = sel + 1;
      m_tempPlaylistList->SetItemState(
          m_tempCurrentIndex, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
      m_tempPlaylistList->EnsureVisible(m_tempCurrentIndex);
    }
    return;

  case WXK_PAGEUP: {
    long target = std::max<long>(0, sel - 10);
    clearCurrentSelection();
    m_tempCurrentIndex = target;
    m_tempPlaylistList->SetItemState(target, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
    m_tempPlaylistList->EnsureVisible(target);
    return;
  }

  case WXK_PAGEDOWN: {
    long target = std::min<long>(count - 1, sel + 10);
    clearCurrentSelection();
    m_tempCurrentIndex = target;
    m_tempPlaylistList->SetItemState(target, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
    m_tempPlaylistList->EnsureVisible(target);
    return;
  }

  case WXK_HOME:
    if (count > 0) {
      clearCurrentSelection();
      m_tempCurrentIndex = 0;
      m_tempPlaylistList->SetItemState(0, wxLIST_STATE_SELECTED,
                                       wxLIST_STATE_SELECTED);
      m_tempPlaylistList->EnsureVisible(0);
    }
    return;

  case WXK_END:
    if (count > 0) {
      long last = count - 1;
      clearCurrentSelection();
      m_tempCurrentIndex = last;
      m_tempPlaylistList->SetItemState(last, wxLIST_STATE_SELECTED,
                                       wxLIST_STATE_SELECTED);
      m_tempPlaylistList->EnsureVisible(last);
    }
    return;

  default:
    evt.Skip();
    return;
  }
}

void VideoPanel::TempPlaylistRename() {
  long sel = m_tempPlaylistList->GetNextItem(-1, wxLIST_NEXT_ALL,
                                             wxLIST_STATE_SELECTED);
  if (sel < 0)
    return;
  if (sel >= (long)m_tempPlaylist.size())
    return;

  wxString oldName = m_tempPlaylistList->GetItemText(sel, 1);

  wxTextEntryDialog dlg(this, _U("Rename item:"), _U("Rename"), oldName);
  if (dlg.ShowModal() != wxID_OK)
    return;

  wxString newName = dlg.GetValue();
  newName.Trim(true).Trim(false);

  // Источник истины — запись в векторе: любая перерисовка
  // (refresh/shuffle/move/remove) берёт имя отсюда. Файл на диске не трогаем.
  m_tempPlaylist[sel].name = newName;

  // Пустое имя допустимо: фолбек показываем сразу, а не после refresh.
  wxString disp = newName;
  if (disp.IsEmpty())
    disp = MediaDisplayName(m_tempPlaylist[sel].path, m_tempPlaylist[sel].name);
  m_tempPlaylistList->SetItem(sel, 1, disp);

  // Пишем в конфиг (в память). На диск уйдёт ближайшим saveSettings
  // (запуск трека, resume, штатный выход) — как remove/clear.
  SaveTempPlaylistToConfig();
}

void VideoPanel::PlayPrevTempItem() {
  if (!m_isTempPlaylistPlaying || m_tempPlaylist.empty())
    return;

  // Вычисляем текущий индекс как в PlayNextTempItem
  int current = -1;
  if (m_tempCurrentIndex >= 0) {
    current = m_tempCurrentIndex;
  } else if (m_pendingTempPlay && m_pendingTempIndex >= 0) {
    current = m_pendingTempIndex;
  } else {
    current = 0;
  }

  int prev = current - 1;
  if (prev < 0)
    return;

  m_tempCurrentIndex = prev;
  wxString path = m_tempPlaylist[prev].path;

  m_tempState = TempPlayState::Loading;
  UpdateUiButtons();

  StartTempPlayAsync(path, prev, false, "prev");

  // выделение
  m_tempPlaylistList->SetItemState(prev, wxLIST_STATE_SELECTED,
                                   wxLIST_STATE_SELECTED);

  m_tempPlaylistList->EnsureVisible(prev);
}

void VideoPanel::ToggleShuffleTempPlaylist(bool enable) {
  if (m_tempPlaylist.size() < 2)
    return;

  // Запоминаем пути текущего и pending — пересчёт после shuffle/фильтра.
  wxString currentPath;
  if (m_tempCurrentIndex >= 0 &&
      m_tempCurrentIndex < (int)m_tempPlaylist.size())
    currentPath = m_tempPlaylist[m_tempCurrentIndex].path;
  wxString pendingPath;
  if (m_pendingTempPlay && m_pendingTempIndex >= 0 &&
      m_pendingTempIndex < (int)m_tempPlaylist.size())
    pendingPath = m_tempPlaylist[m_pendingTempIndex].path;

  if (enable) {
    m_tempPlaylistOriginalOrder = m_tempPlaylist;

    static std::random_device rd;
    static std::mt19937 g(rd());
    std::shuffle(m_tempPlaylist.begin(), m_tempPlaylist.end(), g);

    m_shuffleActive = true;
  } else {
    if (!m_tempPlaylistOriginalOrder.empty()) {
      // Удалённые через Remove не воскресают: оставляем в OriginalOrder
      // только пути, ещё присутствующие в текущем; дубликаты — в
      // количестве вхождений в текущем.
      std::map<wxString, int> curCounts;
      for (const auto &e : m_tempPlaylist)
        curCounts[e.path]++;
      std::vector<TempEntry> filtered;
      filtered.reserve(m_tempPlaylistOriginalOrder.size());
      for (const auto &e : m_tempPlaylistOriginalOrder) {
        auto it = curCounts.find(e.path);
        if (it != curCounts.end() && it->second > 0) {
          filtered.push_back(e);
          it->second--;
        }
      }
      m_tempPlaylist = filtered;
    }
    m_shuffleActive = false;
  }

  // Пересчёт индексов по пути (для shuffle это единственный якорь —
  // элементы перемешаны произвольно).
  auto findPathIndex = [this](const wxString &p) -> int {
    for (size_t i = 0; i < m_tempPlaylist.size(); ++i)
      if (m_tempPlaylist[i].path == p)
        return (int)i;
    return -1;
  };

  if (!currentPath.IsEmpty()) {
    int newIndex = findPathIndex(currentPath);
    if (newIndex >= 0)
      m_tempCurrentIndex = newIndex;
  }
  if (!pendingPath.IsEmpty()) {
    int newIndex = findPathIndex(pendingPath);
    if (newIndex >= 0)
      m_pendingTempIndex = newIndex;
  }

  RefreshTempPlaylistWithoutSorting();

  if (m_tempCurrentIndex >= 0 &&
      m_tempCurrentIndex < (int)m_tempPlaylist.size()) {
    m_tempPlaylistList->SetItemState(m_tempCurrentIndex, wxLIST_STATE_SELECTED,
                                     wxLIST_STATE_SELECTED);
  }
}
