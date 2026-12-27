Теперь у меня полная картина. Вот детальный анализ и предложения.

---

## Анализ текущей логики

### Архитектура навигации по сериалам

`SeriesPanel` использует `wxSimplebook` с тремя страницами (уровнями):

```
SeriesList (Level 0)
    │ PosterCards (постеры сериалов)
    │ + VodInfoSeries (инфо-панель справа)
    │
    ├─▶ Seasons (Level 1)
    │       PosterCards (постеры сезонов)
    │       ❌ Нет кнопок Play/Continue
    │       ❌ Нет контекстного меню
    │
    └─▶ Episodes (Level 2)
            wxDataViewListCtrl (#, Title, Duration, Date)
            ❌ Нет кнопок Play/Continue
            ❌ Нет контекстного меню
```

### Кнопки в VodInfoSeries (SeriesList)

| Кнопка | Без resume | С resume |
|--------|-----------|----------|
| `m_playBtn` | ▶ Watch S1 E1 | ▶ Continue S# E# |
| `m_seasonsBtn` | Seasons / Episodes | Seasons / Episodes |

### Кнопки в VodInfoMovies (Vod)

| Кнопка | Без resume | С resume |
|--------|-----------|----------|
| `m_playBtn` | ▶ Play | ▶ Continue from 00:30 |
| `m_playFromBeginningBtn` | скрыта | Play from beginning |

### Контекстные меню

- **SeriesList (PosterCards)**: Open → Add/Remove Favorites, Add/Remove Watchlist
- **Movies (PosterCards)**: Play, Play from beginning, Add/Remove Favorites, Add/Remove Watchlist, Movie info, Copy URL
- **Seasons (PosterCards)**: ❌ Нет контекстного меню
- **Episodes (DataViewList)**: ❌ Нет контекстного меню

---

## Предложения

### 1. Кнопки на странице Seasons (PosterCards)

**Проблема**: Страница сезонов — просто сетка постеров без кнопок Play/Continue.

**Решение**: Добавить строку кнопок под заголовком, аналогично Movies. Два варианта:

**Вариант A — две кнопки в строке** (как в Movies):
```
[▶ Play S1]  [Play from beginning]
```
- **Play S1** — всегда видна, запускает первый эпизод S1 (или resume, если есть)
- **Play from beginning** — видна только если есть resume-данные для любого эпизода

**Вариант B — одна кнопка с динамическим лейблом** (как в VodInfoSeries):
```
▶ Continue S1 E1   /   ▶ Play S1 E1
```
- Лейбл зависит от resume-точки

**Рекомендую Вариант A**, потому что:
1. Полностью согласовано с Movies (пользовательский паттерн уже знаком)
2. Кнопка "Play from beginning" — явный call-to-action, не спрятан в контекстное меню
3. На тачскринах две отдельные большие кнопки удобнее одной

**Риски**: Добавление нового UI-элемента в `BuildSeasonsPage()`. Не ломает существующее. Нужно учесть, что resume-логика для сезонов — это resume первого эпизода сезона (или null).

### 2. Контекстное меню для Episodes (wxDataViewListCtrl)

**Текущее состояние**: `m_episodesList` — обычный `wxDataViewListCtrl` без `EVT_DATAVIEW_ITEM_CONTEXT_MENU`.

**Решение**: Добавить биндинг:

```cpp
m_episodesList->Bind(wxEVT_DATAVIEW_ITEM_CONTEXT_MENU,
                     &SeriesPanel::OnEpisodeContextMenu, this);
```

Меню (по аналогии с ChannelList):
```
▶ Play (Continue from)    — если есть resume
▶ Play from beginning     — всегда
─────────────────
📋 Copy URL
```

**Риски**: Минимальные. `wxDataViewListCtrl` поддерживает `wxEVT_DATAVIEW_ITEM_CONTEXT_MENU` out-of-the-box (как `ChannelList` и `FavoritesList`).

### 3. Колонка с кнопкой воспроизведения для каждого эпизода

**Анализ тачскрин-поведения**:

| Элемент | Одиночный тап | Двойной тап |
|---------|--------------|-------------|
| PosterCards | Info panel | Play/Activate |
| DataViewList | Selection | Activation (Play) |

Для `wxDataViewListCtrl` на тачскринах:
- **Одиночный тап** = выделение строки (selection), **НЕ** воспроизведение
- **Двойной тап** = activation (воспроизведение)

Это **стандартное поведение wxWidgets** — `EVT_DATAVIEW_ITEM_ACTIVATED` не генерируется на одиночный тап.

**Стоит ли добавлять колонку с кнопкой ▶?**

**Аргументы ЗА**:
- Один тап = воспроизведение (удобно на тачскринах)
- Не нужно двойной тап

**Аргументы ПРОТИВ**:
- **Крупный риск**: кнопка в `wxDataViewListCtrl` — это `wxDataViewCtrl` с кастомным рендерером. Каждый эпизод = отдельный wxWindow. На сериале с 20+ эпизодами в сезоне — 20+ окон, что:
  - Увеличивает потребление памяти
  - Усложняет layout
  - Может вызвать проблемы с DPI/scaling
- Логика `OnEpisodeActivated` уже работает (Enter, dbl-click)
- Контекстное меню (пункт 2) покрывает "Play from beginning"
- Можно добавить `EVT_RIGHT_DOWN` для контекстного меню вместо полноценного контекстного меню

**Рекомендация**: **Не добавлять колонку с кнопками**. Вместо этого:
1. Добавить контекстное меню (пункт 2) — покрывает Play/Continue/Copy URL
2. Документировать, что на тачскринах — двойной тап для воспроизведения, долгое нажатие для контекстного меню

Если пользователь настаивает на кнопке — можно сделать **один** `wxButton` "▶ Play Episode" над списком эпизодов (как "Seasons / Episodes" в VodInfoSeries), который воспроизводит **выделенный** эпизод. Это гораздо проще и безопаснее.

### 4. Контекстное меню для Seasons (PosterCards)

Можно добавить простое контекстное меню для постеров сезонов:

```
▶ Play Season (Continue from)
▶ Play Season from beginning
─────────────────
★ Add/Remove Favorites
🔖 Add/Remove Watchlist
```

**Риски**: Минимальные. PosterCards уже поддерживает `SetContextCallback`.

---

## Сводная таблица предложений

| # | Что | Где | Риски | Согласованность |
|---|-----|-----|-------|-----------------|
| 1 | Кнопки Play/Continue на Seasons | PosterCards seasons page | **Низкие** — новый UI-элемент, не трогает существующее | Высокая — как Movies |
| 2 | Контекстное меню Episodes | wxDataViewListCtrl | **Низкие** — стандартный wxWidgets event | Высокая — как ChannelList |
| 4 | Контекстное меню Seasons | PosterCards seasons page | **Низкие** — уже есть SetContextCallback | Средняя — как Movies |

---

## Приоритет выполнения

1. **Кнопки на Seasons** — максимальная польза, минимальные риски
2. **Контекстное меню Episodes** — стандартный паттерн wxWidgets
3. **Контекстное меню Seasons** — логическое дополнение

---

# Финальная инструкция: S0a → S0b → S1 → S2 → S3 → S4 → S5 → S6 → S7

Применять по порядку. После каждого этапа — сборка. `VodInfoSeries` не трогаем.

**Про заголовки:** в присланной текстовой базе `SeriesPanel.h` / `PosterCards.h` есть артефакты вставки (`std::strin g`, `std::shared_ptr[...]`, `SetEmpt yMessage`). Правки даны для нормального C++-текста реальных файлов. Если артефакты реально лежат в файле — сначала восстановить файл до компилируемого вида, артефакты не копировать.

---

## S0a — Seasons Back: bitmap-кнопка наравне с текстовой

### `SeriesPanel.h`

Найти:
```cpp
void SetBusy(bool busy);
```

Заменить на:
```cpp
void SetBusy(bool busy);
void SetSeasonsBackEnabled(bool enabled);
```

### `SeriesPanel.cpp`

После метода `GoToLevel` (или рядом с ним) добавить:
```cpp
void SeriesPanel::SetSeasonsBackEnabled(bool enabled) {
  if (m_seasonsBackBtn)
    m_seasonsBackBtn->Enable(enabled);
  if (m_seasonsBackBmpBtn)
    m_seasonsBackBmpBtn->Enable(enabled);
}
```

В `GoToLevel` заменить:
```cpp
if (m_seasonsBackBtn)
  m_seasonsBackBtn->Enable(m_pendingSeriesId == 0);
```

на:
```cpp
SetSeasonsBackEnabled(m_pendingSeriesId == 0);
```

Во всём `SeriesPanel.cpp` заменить **все** вхождения:
```cpp
if (m_seasonsBackBtn)
  m_seasonsBackBtn->Enable(true);
```
на:
```cpp
SetSeasonsBackEnabled(true);
```

Заменить **все** вхождения:
```cpp
if (m_seasonsBackBtn)
  m_seasonsBackBtn->Disable();
```
на:
```cpp
SetSeasonsBackEnabled(false);
```

**Это включает:**

- В sync-ветке `DrillIntoSeries` (после `if (m_pendingSeriesId != 0)`).
- В async-колбэке `DrillIntoSeries`, **stale-ветка** (внутри `if (s->m_pendingSeriesId == 0)`):
  ```cpp
  if (s->m_seasonsBackBtn)
    s->m_seasonsBackBtn->Enable(true);
  ```
  → заменить на:
  ```cpp
  s->SetSeasonsBackEnabled(true);
  ```
- В async-колбэке `DrillIntoSeries`, **normal-ветка** (после сброса `m_pendingSeriesId`):
  ```cpp
  if (s->m_seasonsBackBtn)
    s->m_seasonsBackBtn->Enable(true);
  ```
  → заменить на:
  ```cpp
  s->SetSeasonsBackEnabled(true);
  ```

В `Reset()` найти:
```cpp
m_pendingSeriesId = 0;
m_currentSeasons.clear();
```

Заменить на:
```cpp
m_pendingSeriesId = 0;
SetSeasonsBackEnabled(true);
m_currentSeasons.clear();
```

### Проверка S0a

- Если SVG Back есть, во время fetch сезонов bitmap Back disabled.
- После успешного/устаревшего fetch — enabled.
- Reset во время fetch не оставляет кнопку навсегда disabled.

### Коммит S0a

```text
SeriesPanel: keep seasons bitmap Back button in sync with fetch state
```

---

## S0b — безопасный разбор года релиза

### `SeriesPanel.cpp`, анонимный namespace

После `ParseSeriesMediaKey` добавить:
```cpp
int ParseReleaseYear(const std::string &releaseDate) {
  if (releaseDate.size() < 4)
    return 0;
  try {
    const int year = std::stoi(releaseDate.substr(0, 4));
    return year > 0 ? year : 0;
  } catch (...) {
    return 0;
  }
}
```

Во всём `SeriesPanel.cpp` заменить **все 5 одинаковых вхождений**:
```cpp
if (s.releaseDate.size() >= 4)
  item.releaseYear = std::stoi(s.releaseDate.substr(0, 4));
```

на:
```cpp
item.releaseYear = ParseReleaseYear(s.releaseDate);
```

Они находятся в:

- `LoadSeriesPage`
- `LoadRecentlyAdded`
- `LoadSeriesFavorites`
- `LoadSeriesWatchlist`
- `ApplySearch`

### Проверка S0b

- `""`, `"abc"`, `"abcd-01-01"`, `"202"`, `"2024-01-01"` не роняют UI.
- Валидный год отображается как раньше.

### Коммит S0b

```text
SeriesPanel: guard release-year parsing against malformed dates
```

---

## S1 — `_U()` для оставшихся user-visible строк

### `SeriesPanel.cpp`, `PopulateSeasonsCards`

Заменить:
```cpp
if (!s.name.empty())
  item.name = s.name;
else if (s.seasonNumber == 0)
  item.name = "Specials";
else
  item.name = "Season " + std::to_string(s.seasonNumber);
```

на:
```cpp
if (!s.name.empty())
  item.name = s.name;
else if (s.seasonNumber == 0)
  item.name = std::string(_U("Specials").utf8_str().data());
else
  item.name = std::string(
      wxString::Format(_U("Season %d"), s.seasonNumber).utf8_str().data());
```

### `SeriesPanel.cpp`, `PlayEpisode`

Заменить:
```cpp
ch.setName(episode.title.empty()
             ? ("Episode " + std::to_string(episode.episodeNum))
             : episode.title);
```

на:
```cpp
ch.setName(episode.title.empty()
             ? std::string(wxString::Format(_U("Episode %d"),
                                            episode.episodeNum)
                               .utf8_str().data())
             : episode.title);
```

### `SeriesPanel.cpp`, `OnPlayTrailer`

Заменить:
```cpp
ch.setName(title.empty() ? "Trailer" : title);
```

на:
```cpp
ch.setName(title.empty() ? std::string(_U("Trailer").utf8_str().data())
                         : title);
```

### Проверка S1

- Подпись сезона под постером переводится.
- Fallback имени эпизода и трейлера переводится.
- `mediaKey`, URL, config-ключи, логи не тронуты.

### Коммит S1

```text
SeriesPanel: wrap remaining user-visible strings in _U()
```

---

## S2 — контекстное меню сериала

### `SeriesPanel.cpp`

Заменить метод `OnSeriesShowContextMenu` целиком:
```cpp
void SeriesPanel::OnSeriesShowContextMenu(const std::string &mediaKey,
                                          const wxPoint &screenPos) {
  const int64_t seriesId = ParseSeriesMediaKey(mediaKey);
  if (seriesId <= 0)
    return;
  auto *db = GetDb();
  if (!db)
    return;
  const bool isFav =
      db->IsInList(mediaKey, xtream::XtreamDatabase::ListType::Favorites);
  const bool isWatch =
      db->IsInList(mediaKey, xtream::XtreamDatabase::ListType::Watchlist);

  int rSeason = 1, rEpisode = 1;
  const auto pos = db->GetSeriesResumePoint(seriesId, &rSeason, &rEpisode);
  const bool hasResume = pos.hasPosition() && !pos.finished;

  wxMenu menu;
  const int idPlay = wxNewId();
  const int idFromStart = wxNewId();
  const int idSeasons = wxNewId();
  const int idFav = wxNewId();
  const int idWatch = wxNewId();

  menu.Append(idPlay,
              hasResume
                  ? wxString::Format(_U("Continue season %d, episode %d"),
                                     rSeason, rEpisode)
                  : _U("Play"));
  if (hasResume)
    menu.Append(idFromStart, _U("Play from beginning"));
  menu.AppendSeparator();
  menu.Append(idSeasons, _U("Seasons"));
  menu.AppendSeparator();
  menu.Append(idFav,
              isFav ? _U("Remove from favorites") : _U("Add to favorites"));
  menu.Append(idWatch,
              isWatch ? _U("Remove from watchlist") : _U("Add to watchlist"));

  menu.Bind(wxEVT_MENU,
            [this, seriesId, rSeason, rEpisode](wxCommandEvent &) {
              OnSeriesPlayEpisode(seriesId, rSeason, rEpisode, false);
            },
            idPlay);
  if (hasResume) {
    menu.Bind(wxEVT_MENU,
              [this, seriesId, rSeason, rEpisode](wxCommandEvent &) {
                OnSeriesPlayEpisode(seriesId, rSeason, rEpisode, true);
              },
              idFromStart);
  }
  menu.Bind(wxEVT_MENU,
            [this, mediaKey](wxCommandEvent &) { OnSeriesSelected(mediaKey, 0); },
            idSeasons);
  menu.Bind(wxEVT_MENU,
            [this, seriesId](wxCommandEvent &) {
              ToggleSeriesInList(seriesId, /*favorites=*/true);
              ReloadSeriesView();
            },
            idFav);
  menu.Bind(wxEVT_MENU,
            [this, seriesId](wxCommandEvent &) {
              ToggleSeriesInList(seriesId, /*favorites=*/false);
              ReloadSeriesView();
            },
            idWatch);

  PopupMenu(&menu, ScreenToClient(screenPos));
}
```

### Проверка S2

- ПКМ по сериалу без resume: `Play`, `Seasons`, fav/watch.
- ПКМ по сериалу с resume: `Continue season ...`, `Play from beginning`, `Seasons`, fav/watch.
- `Play from beginning` стартует resume-эпизод с нуля.
- `Seasons` ведёт туда же, куда раньше вёл `Open`.

### Коммит S2

```text
SeriesPanel: series context menu — play/continue, from beginning, Seasons
```

---

## S3 — контекстное меню эпизода

### `SeriesPanel.cpp`, includes

После:
```cpp
#include <wx/bmpbuttn.h>
```

добавить:
```cpp
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
```

### `SeriesPanel.cpp`, анонимный namespace

После `FormatEpisodeDate` добавить:
```cpp
wxString FormatSecondsShort(double seconds) {
  if (seconds < 0.0)
    seconds = 0.0;
  const int total = static_cast<int>(seconds);
  const int h = total / 3600;
  const int m = (total % 3600) / 60;
  const int s = total % 60;
  return h > 0 ? wxString::Format("%d:%02d:%02d", h, m, s)
               : wxString::Format("%02d:%02d", m, s);
}
```

### `SeriesPanel.cpp`, `BuildEpisodesPage`

После:
```cpp
m_episodesList->Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED,
                     &SeriesPanel::OnEpisodeActivated, this);
```

добавить:
```cpp
m_episodesList->Bind(wxEVT_DATAVIEW_ITEM_CONTEXT_MENU,
                     &SeriesPanel::OnEpisodeContextMenu, this);
```

### `SeriesPanel.cpp`

После `OnEpisodeActivated` добавить:
```cpp
void SeriesPanel::OnEpisodeContextMenu(wxDataViewEvent &evt) {
  if (!m_episodesList)
    return;
  // Без fallback на GetSelection: если item невалиден (клик по пустому
  // месту), меню не показываем. Apps/Shift+F10 и так дают валидный item.
  wxDataViewItem item = evt.GetItem();
  if (!item.IsOk())
    return;
  const size_t idx = static_cast<size_t>(m_episodesList->GetItemData(item));
  if (idx >= m_currentEpisodes.size())
    return;
  const xtream::XtreamDatabase::Episode ep = m_currentEpisodes[idx];

  double resumePos = 0.0;
  if (auto *db = GetDb()) {
    const auto saved = db->GetPlaybackPosition("episode:" + ep.id);
    if (saved.hasPosition() && !saved.finished && saved.position >= 10.0)
      resumePos = saved.position;
  }

  wxMenu menu;
  const int idPlay = wxNewId();
  const int idFromStart = wxNewId();
  const int idCopy = wxNewId();
  menu.Append(idPlay, resumePos > 0.0
                          ? wxString::Format(_U("Continue from %s"),
                                             FormatSecondsShort(resumePos))
                          : _U("Play"));
  menu.Append(idFromStart, _U("Play from beginning"));
  menu.AppendSeparator();
  menu.Append(idCopy, _U("Copy URL"));

  menu.Bind(wxEVT_MENU, [this, ep](wxCommandEvent &) { PlayEpisode(ep, false); },
            idPlay);
  menu.Bind(wxEVT_MENU, [this, ep](wxCommandEvent &) { PlayEpisode(ep, true); },
            idFromStart);
  menu.Bind(wxEVT_MENU,
            [this, ep](wxCommandEvent &) {
              Playlist *pl = GetCurrentPlaylist();
              auto *client = GetClient();
              if (!pl || !client)
                return;
              const std::string url =
                  client->BuildSeriesEpisodeUrl(*pl, ep.id, ep.containerExt);
              if (url.empty())
                return;
              if (wxTheClipboard->Open()) {
                wxTheClipboard->SetData(
                    new wxTextDataObject(wxString::FromUTF8(url)));
                wxTheClipboard->Close();
              }
            },
            idCopy);

  m_episodesList->PopupMenu(&menu);
}
```

### `SeriesPanel.h`

После:
```cpp
void OnEpisodeActivated(wxDataViewEvent &event);
```

добавить:
```cpp
void OnEpisodeContextMenu(wxDataViewEvent &event);
```

### Проверка S3

- ПКМ по строке эпизода: Play/Continue, From beginning, Copy URL.
- ПКМ по пустому месту: меню не появляется.
- Apps/Shift+F10 на выделенной строке работает.
- Copy URL кладёт URL в буфер.

### Коммит S3

```text
SeriesPanel: episodes context menu (play/continue, from beginning, copy URL)
```

---

## S4 — подсказка `Current episode %d` в шапке Episodes

### `SeriesPanel.h`

После:
```cpp
wxStaticText *m_episodesHeaderName = nullptr;
```

добавить:
```cpp
wxStaticText *m_episodesResumeHint = nullptr;
```

После:
```cpp
void PopulateEpisodesList(int seasonNumber);
```

добавить:
```cpp
void UpdateEpisodeResumeHint();
```

### `SeriesPanel.cpp`, `BuildEpisodesPage`

Найти блок:
```cpp
titleSizer->Add(m_episodesHeaderName, 0, wxALIGN_CENTER_VERTICAL | wxLEFT,
                FromDIP(8));
titleSizer->AddStretchSpacer(1);
const int headerH =
```

Заменить на:
```cpp
titleSizer->Add(m_episodesHeaderName, 0, wxALIGN_CENTER_VERTICAL | wxLEFT,
                FromDIP(8));
titleSizer->AddStretchSpacer(1);
m_episodesResumeHint = new wxStaticText(m_episodesPage, wxID_ANY, "");
{
  wxFont f = m_episodesResumeHint->GetFont();
  f.SetPointSize(f.GetPointSize() - 1);
  m_episodesResumeHint->SetFont(f);
}
m_episodesResumeHint->Hide();
titleSizer->Add(m_episodesResumeHint, 0,
                wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
const int headerH =
```

### `SeriesPanel.cpp`

После `PopulateEpisodesList` добавить:
```cpp
void SeriesPanel::UpdateEpisodeResumeHint() {
  if (!m_episodesResumeHint)
    return;
  wxString text;
  auto *db = GetDb();
  if (db && m_currentSeriesId > 0) {
    int rSeason = 1, rEpisode = 1;
    const auto pos =
        db->GetSeriesResumePoint(m_currentSeriesId, &rSeason, &rEpisode);
    // Номер обязан совпадать с колонкой "#" (episodeNum > 0).
    if (pos.hasPosition() && !pos.finished &&
        rSeason == m_currentSeasonNumber && rEpisode > 0) {
      for (const auto &e : m_currentEpisodes) {
        if (e.episodeNum == rEpisode) {
          text = wxString::Format(_U("Current episode %d"), rEpisode);
          break;
        }
      }
    }
  }
  m_episodesResumeHint->SetLabel(text);
  m_episodesResumeHint->Show(!text.IsEmpty());
  if (m_episodesPage)
    m_episodesPage->Layout();
}
```

В `PopulateEpisodesList` заменить хвост:
```cpp
    m_episodesList->AppendItem(row, static_cast<wxUIntPtr>(i));
  }
  m_episodesPage->Layout();
}
```

на:
```cpp
    m_episodesList->AppendItem(row, static_cast<wxUIntPtr>(i));
  }
  m_episodesPage->Layout();
  UpdateEpisodeResumeHint();
}
```

В `OnActivated` найти:
```cpp
if (!pl || !pl->isXtream() || !pl->hasSeries())
  return;
if (!m_activatedOnce) {
```

**Вставить вручную между двумя строками** (между `return;` и `if (!m_activatedOnce) {` в исходнике есть пустая строка — её сохраняем):
```cpp
if (!pl || !pl->isXtream() || !pl->hasSeries())
  return;
if (m_book && m_book->GetSelection() == static_cast<int>(Level::Episodes))
  UpdateEpisodeResumeHint();
if (!m_activatedOnce) {
```

В `Reset()` найти:
```cpp
if (m_episodesHeaderName)
  m_episodesHeaderName->SetLabel("");
```

Заменить на:
```cpp
if (m_episodesHeaderName)
  m_episodesHeaderName->SetLabel("");
if (m_episodesResumeHint) {
  m_episodesResumeHint->SetLabel("");
  m_episodesResumeHint->Hide();
}
```

### Проверка S4

- Resume в текущем сезоне: подсказка видна, номер совпадает с `#`.
- Resume в другом сезоне / finished / нет resume: подсказки нет.
- Сыграл эпизод → остановил → вернулся на вкладку: подсказка обновилась.
- `m_playedFromList` не потребляется подсказкой.

### Коммит S4

```text
SeriesPanel: "Current episode N" hint in episodes header
```

---

## S5 — фокус на первом элементе только при forward drill

### `SeriesPanel.h`

После:
```cpp
void UpdateEpisodeResumeHint();
```

добавить:
```cpp
void FocusFirstOnDrill(Level level);
```

### `SeriesPanel.cpp`

Добавить метод:
```cpp
void SeriesPanel::FocusFirstOnDrill(Level level) {
  CallAfter([weak = wxWeakRef<SeriesPanel>(this), level]() {
    auto *s = weak.get();
    if (!s || s->IsBeingDeleted() || s->m_level != level)
      return;
    if (level == Level::Seasons) {
      if (s->m_seasonsCards)
        s->m_seasonsCards->FocusFirst();
    } else if (level == Level::Episodes) {
      if (s->m_episodesList && s->m_episodesList->GetItemCount() > 0) {
        s->m_episodesList->SelectRow(0);
        s->m_episodesList->SetFocus();
      }
    }
  });
}
```

В `DrillIntoSeries`, sync-ветка, заменить:
```cpp
PopulateSeasonsCards();
RebuildBreadcrumbs();
GoToLevel(Level::Seasons);
return;
```

на:
```cpp
PopulateSeasonsCards();
RebuildBreadcrumbs();
GoToLevel(Level::Seasons);
FocusFirstOnDrill(Level::Seasons);
return;
```

В async-колбэке `DrillIntoSeries` заменить:
```cpp
s->PopulateSeasonsCards();
s->RebuildBreadcrumbs();
s->GoToLevel(Level::Seasons);
```

на:
```cpp
s->PopulateSeasonsCards();
s->RebuildBreadcrumbs();
s->GoToLevel(Level::Seasons);
s->FocusFirstOnDrill(Level::Seasons);
```

**Примечание:** S7 ниже заменит `OnSeasonSelected` ещё раз, с общим парсером. Фокус-вызов останется.

### Проверка S5

- Series → Seasons: фокус на первом постере.
- Seasons → Episodes: фокус и выделение на первой строке.
- Back / Esc / крошки: скролл и якорь восстанавливаются как раньше.
- Restore на старте: без фокус-прыжка.
- Auto-next: фокус не ворует.
- Toggle ★/🔖 на Seasons: фокус не сбрасывает.

### Коммит S5

```text
SeriesPanel: focus first item on forward drill only
```

---

## S6 — opt-in полоса кнопок в PosterCards, инертная

**Важно:** исходный код содержит пустые строки между find-блоками и следующим кодом. Правки ниже вставлять **по смыслу, сохраняя существующие пустые строки**. Не копировать find-блок дословно, если после него в исходнике стоит пустая строка.

### `PosterCards.h`, public

После блока:
```cpp
void SetWatchlistToggleCallback(ToggleCallback cb) {
  m_onWatchlistToggle = std::move(cb);
}
```

добавить:
```cpp
// Opt-in action strip under the tile title (Seasons only).
// Call before the first SetItems(): tile height is baked into layout/cache.
// Empty primaryLabel disables the strip; Movies/Series remain unchanged.
void SetTileButtons(const wxString &primaryLabel,
                    const wxString &secondaryLabel);
using TileActionCallback =
    std::function<void(const std::string &mediaKey, size_t index)>;
void SetTilePrimaryCallback(TileActionCallback cb) {
  m_onTilePrimary = std::move(cb);
}
```

### `PosterCards.h`, private

После объявления:
```cpp
std::pair<wxRect, wxRect> IconZones(const wxRect &cardRect) const;
```

добавить:
```cpp
static constexpr int kTileStripDip = 34;
wxString m_tilePrimaryLabel;
wxString m_tileSecondaryLabel;
TileActionCallback m_onTilePrimary;
int m_tileStripH = 0; // DIP; 0 = strip disabled
std::pair<wxRect, wxRect> TileButtonZonesDip(int cardWidthDip) const;
std::pair<wxRect, wxRect> TileButtonZones(const wxRect &cardRect) const;
bool TileStripHit(const wxPoint &pos, int idx, bool &primary) const;
```

### `PosterCards.cpp`, includes

После:
```cpp
#include <wx/dcmemory.h>
```

добавить:
```cpp
#include <wx/settings.h>
```

### `PosterCards.cpp`

После `RefreshPosterLayout` добавить:
```cpp
void PosterCards::SetTileButtons(const wxString &primaryLabel,
                                 const wxString &secondaryLabel) {
  m_tilePrimaryLabel = primaryLabel;
  m_tileSecondaryLabel = secondaryLabel;
  m_tileStripH = primaryLabel.IsEmpty() ? 0 : kTileStripDip;
  RefreshPosterLayout();
}
```

После `IconZones` добавить:
```cpp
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
```

В `UpdateLayout` заменить:
```cpp
m_layout.cardH = L.posterH + L.titleH;
```

на:
```cpp
m_layout.cardH = L.posterH + L.titleH + m_tileStripH;
```

Заменить:
```cpp
m_cardH = dip(L.posterH + L.titleH);
```

на:
```cpp
m_cardH = dip(L.posterH + L.titleH + m_tileStripH);
```

В `RenderTile` найти блок:
```cpp
mdc.DrawText(title, (posterW - tw) / 2, titleY + (titleH - th) / 2);
// Rating overlay at bottom of poster, centered.
```

Между этими двумя строками в исходнике есть **пустая строка**. Заменить весь блок (сохраняя пустую строку внутри) на:
```cpp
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
```

В `OnMouseDown` найти блок:
```cpp
if (watchZone.Contains(pos)) {
  if (m_onWatchlistToggle)
    m_onWatchlistToggle(item.mediaKey);
  return;
}
CardsBase::OnMouseDown(evt);
```

Между `}` и `CardsBase::OnMouseDown(evt);` в исходнике есть **пустая строка**. Заменить блок (сохраняя пустую строку) на:
```cpp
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
  } else if (m_onPosterSelect) {
    m_onPosterSelect(item.mediaKey, static_cast<size_t>(idx));
  }
  return;
}

CardsBase::OnMouseDown(evt);
```

В `OnLeftDClick` найти блок:
```cpp
if (favZone.Contains(pos) || watchZone.Contains(pos)) {
  evt.Skip();
  return;
}
OnCardActivate(static_cast<size_t>(idx));
```

Между `}` и `OnCardActivate(...)` в исходнике есть **пустая строка**. Заменить (сохраняя пустую строку) на:
```cpp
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
```

### Проверка S6

- Сборка.
- Movies и Series: высота плитки и вид **не изменились**.
- Seasons пока без полосы, потому что `SetTileButtons` ещё не вызывается.
- ★/🔖, клик, Enter, dbl-click работают как раньше.

### Коммит S6

```text
PosterCards: opt-in tile action strip (inert, no caller yet)
```

---

## S7 — Seasons: Play с плитки, меню сезона, общий парсер ключа

### `SeriesPanel.cpp`, анонимный namespace

После `ParseSeriesMediaKey` добавить:
```cpp
// "season:<seriesId>:<num>" or legacy "season:<num>".
// outSeriesId = 0 for the legacy form. Returns false on parse error.
bool ParseSeasonMediaKey(const std::string &key, int64_t &outSeriesId,
                         int &outSeasonNumber) {
  outSeriesId = 0;
  outSeasonNumber = 0;
  if (key.size() <= 7 || key.compare(0, 7, "season:") != 0)
    return false;
  const size_t lastColon = key.rfind(':');
  if (lastColon == std::string::npos || lastColon + 1 >= key.size())
    return false;
  try {
    outSeasonNumber = std::stoi(key.substr(lastColon + 1));
  } catch (...) {
    return false;
  }
  if (lastColon > 6) {
    try {
      outSeriesId = std::stoll(key.substr(7, lastColon - 7));
    } catch (...) {
      outSeriesId = 0;
    }
  }
  return true;
}
```

### `SeriesPanel.cpp`, `BuildSeasonsPage`

Найти:
```cpp
m_seasonsCards = new PosterCards(m_seasonsPage);
m_seasonsCards->SetSelectCallback([this](const std::string &key, size_t idx) {
  OnSeasonSelected(key, idx);
});
```

Заменить на:
```cpp
m_seasonsCards = new PosterCards(m_seasonsPage);
m_seasonsCards->SetTileButtons(_U("Play"), _U("Episodes"));
m_seasonsCards->SetTilePrimaryCallback(
    [this](const std::string &key, size_t) { OnSeasonPlayFromTile(key); });
m_seasonsCards->SetContextCallback(
    [this](const std::string &key, const wxPoint &p) {
      OnSeasonContextMenu(key, p);
    });
m_seasonsCards->SetSelectCallback([this](const std::string &key, size_t idx) {
  OnSeasonSelected(key, idx);
});
```

### `SeriesPanel.cpp`

Заменить `OnSeasonSelected` целиком:
```cpp
void SeriesPanel::OnSeasonSelected(const std::string &mediaKey,
                                   size_t /*index*/) {
  int64_t keySeriesId = 0;
  int seasonNumber = 0;
  if (!ParseSeasonMediaKey(mediaKey, keySeriesId, seasonNumber))
    return;
  PushCurrentState();
  m_currentSeasonNumber = seasonNumber;
  PopulateEpisodesList(seasonNumber);
  RebuildBreadcrumbs();
  GoToLevel(Level::Episodes);
  FocusFirstOnDrill(Level::Episodes);
}
```

После `OnSeasonSelected` добавить:
```cpp
void SeriesPanel::OnSeasonPlayFromTile(const std::string &mediaKey) {
  int64_t keySeriesId = 0;
  int seasonNumber = 0;
  if (!ParseSeasonMediaKey(mediaKey, keySeriesId, seasonNumber))
    return;
  const int64_t seriesId = m_currentSeriesId;
  auto *db = GetDb();
  if (seriesId <= 0 || !db)
    return;
  const auto episodes = db->GetEpisodes(seriesId, seasonNumber);
  if (episodes.empty()) {
    // Без guard'а OnSeriesPlayEpisode молча уходит в ДРУГОЙ сезон.
    if (m_mainFrame && !m_mainFrame->IsBeingDeleted())
      m_mainFrame->SetStatusText(_U("No episodes available."), 0);
    return;
  }
  int rSeason = 1, rEpisode = 1;
  const auto pos = db->GetSeriesResumePoint(seriesId, &rSeason, &rEpisode);
  const bool resumeHere =
      pos.hasPosition() && !pos.finished && rSeason == seasonNumber;
  OnSeriesPlayEpisode(seriesId, seasonNumber,
                      resumeHere ? rEpisode : episodes.front().episodeNum,
                      /*fromBeginning=*/false);
}

void SeriesPanel::OnSeasonContextMenu(const std::string &mediaKey,
                                      const wxPoint &screenPos) {
  int64_t keySeriesId = 0;
  int seasonNumber = 0;
  if (!ParseSeasonMediaKey(mediaKey, keySeriesId, seasonNumber))
    return;
  const int64_t seriesId = m_currentSeriesId;
  auto *db = GetDb();
  if (seriesId <= 0 || !db)
    return;
  const auto episodes = db->GetEpisodes(seriesId, seasonNumber);
  const bool hasEpisodes = !episodes.empty();
  const int firstEpNum = hasEpisodes ? episodes.front().episodeNum : 0;

  int rSeason = 1, rEpisode = 1;
  const auto pos = db->GetSeriesResumePoint(seriesId, &rSeason, &rEpisode);
  const bool resumeHere =
      pos.hasPosition() && !pos.finished && rSeason == seasonNumber;

  const std::string listKey = "series:" + std::to_string(seriesId);
  const bool isFav =
      db->IsInList(listKey, xtream::XtreamDatabase::ListType::Favorites);
  const bool isWatch =
      db->IsInList(listKey, xtream::XtreamDatabase::ListType::Watchlist);

  wxMenu menu;
  const int idPlay = wxNewId();
  const int idFromStart = wxNewId();
  const int idEpisodes = wxNewId();
  const int idFav = wxNewId();
  const int idWatch = wxNewId();

  menu.Append(idPlay,
              resumeHere
                  ? wxString::Format(_U("Continue season %d, episode %d"),
                                     rSeason, rEpisode)
                  : wxString::Format(_U("Play season %d"), seasonNumber));
  menu.Append(idFromStart, _U("Play season from beginning"));
  menu.AppendSeparator();
  menu.Append(idEpisodes, _U("Episodes"));
  menu.AppendSeparator();
  menu.Append(idFav,
              isFav ? _U("Remove from favorites") : _U("Add to favorites"));
  menu.Append(idWatch,
              isWatch ? _U("Remove from watchlist") : _U("Add to watchlist"));
  menu.Enable(idPlay, hasEpisodes);
  menu.Enable(idFromStart, hasEpisodes);

  menu.Bind(
      wxEVT_MENU,
      [this, seriesId, seasonNumber, resumeHere, rEpisode, firstEpNum,
       hasEpisodes](wxCommandEvent &) {
        if (!hasEpisodes)
          return;
        OnSeriesPlayEpisode(seriesId, seasonNumber,
                            resumeHere ? rEpisode : firstEpNum, false);
      },
      idPlay);
  menu.Bind(
      wxEVT_MENU,
      [this, seriesId, seasonNumber, firstEpNum, hasEpisodes](wxCommandEvent &) {
        if (!hasEpisodes)
          return;
        OnSeriesPlayEpisode(seriesId, seasonNumber, firstEpNum, true);
      },
      idFromStart);
  menu.Bind(wxEVT_MENU,
            [this, mediaKey](wxCommandEvent &) { OnSeasonSelected(mediaKey, 0); },
            idEpisodes);
  menu.Bind(wxEVT_MENU,
            [this, seriesId](wxCommandEvent &) {
              ToggleSeriesInList(seriesId, true);
              PopulateSeasonsCards();
            },
            idFav);
  menu.Bind(wxEVT_MENU,
            [this, seriesId](wxCommandEvent &) {
              ToggleSeriesInList(seriesId, false);
              PopulateSeasonsCards();
            },
            idWatch);

  PopupMenu(&menu, ScreenToClient(screenPos));
}
```

### `SeriesPanel.h`

После:
```cpp
void OnSeasonSelected(const std::string &mediaKey, size_t index);
```

добавить:
```cpp
void OnSeasonPlayFromTile(const std::string &mediaKey);
void OnSeasonContextMenu(const std::string &mediaKey,
                         const wxPoint &screenPos);
```

### Проверка S7

- На Seasons под постером: `[Play | Episodes]`.
- Клик по постеру / Enter / dbl-click: переход в Episodes, как раньше.
- Клик по `Episodes`: переход в Episodes.
- Клик по `Play`: играет нужный сезон; если resume в этом сезоне — continue.
- Сезон без эпизодов: `Play` погашена; клик ничего не запускает; меню Play disabled.
- ПКМ по сезону: меню работает; fav/watch обновляют иконки без смены уровня.
- Legacy-ключ `season:<num>` всё ещё работает.

### Коммит S7

```text
SeriesPanel: season tile Play + season context menu; shared season key parser
```

---

# Финальный регрессионный чек-лист

После всех этапов:

1. **Movies / Series list**
   - высота плитки не изменилась;
   - клик / Enter / dbl-click / ★ / 🔖 / ПКМ работают как раньше;
   - поиск, сортировка, категории, infinite scroll не задеты.

2. **Series → Seasons**
   - фокус на первом постере;
   - Back возвращает на SeriesList с сохранённым скроллом;
   - крошки работают.

3. **Seasons → Episodes**
   - фокус и выделение на первой строке;
   - Back возвращает на Seasons с сохранённым скроллом;
   - Enter / dbl-click по эпизоду играет.

4. **Playback**
   - авто-next не ворует фокус;
   - возврат на SeriesList обновляет VodInfoSeries;
   - подсказка `Current episode N` обновляется после playback;
   - `m_playedFromList` не потребляется подсказкой.

5. **Restore**
   - восстановление на старте на уровнях Seasons / Episodes не ломается;
   - фокус-прыжка при restore нет.

6. **Пустой сезон**
   - `Play` погашена;
   - меню Play disabled;
   - нет молчаливого запуска другого сезона.

7. **Смена плейлиста / Reset**
   - новые подсказки скрыты;
   - Back-кнопки не залипают disabled;
   - старые id не воспроизводятся.

---

# Новые msgid для каталога

Добавить/проверить в каталоге переводов:

```text
Play
Episodes
Seasons
Play from beginning
Continue season %d, episode %d
Play season %d
Play season from beginning
Current episode %d
Continue from %s
Copy URL
Episode %d
```

`Specials`, `Season %d`, `Trailer` уже должны существовать; S1 только начинает их использовать в дополнительных местах.

Правило для кнопки `VodInfoSeries`: она не меняется. Если её msgid `Continue S%d E%d` переводится, перевод держать компактным; полная форма — только в новых меню.

---

Все шесть замечаний учтены:

| # | Замечание | Где исправлено |
|---|---|---|
| 1 | S0a — два дополнительных `Enable(true)` в async-колбэке | S0a, явный список замен |
| 2 | S6 — пустые строки между блоками | S6, оговорено «вставлять по смыслу» |
| 3 | S6 — неверный комментарий про DC | S6, комментарий убран |
| 4 | S3 — убрать fallback на `GetSelection()` | S3, убрано |
| 5 | S4 — пустая строка в `OnActivated` | S4, вставка вручную с сохранением пустой строки |
| 6 | S7 — guard `if (!hasEpisodes)` в колбэках | S7, добавлено в обе лямбды |
