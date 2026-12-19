# AGENTS-инструкция: лишние ресайзы, сбросы кэша и смена темы

## 0. Область действия

Три независимые проблемы производительности/корректности отрисовки карточек. **Restore-фичу не трогаем** — это отдельная инструкция; здесь нет ни `FocusByMediaKey`, ни `GetFocusedIndex`, ни правок панелей.

Что **не** меняем и почему:
* Логику авто-саша сплиттеров (`SetSashPosition(totalWidth/2)` внутри `wxEVT_SIZE` в `MainFrame_XtreamUI.cpp` / `SeriesPanel.cpp`) — после части A/B каждый такой resize становится дешёвым; переписывание логики центрирования даёт риск регресса без выигрыша.
* `CardsBase::UpdateLayout` (база) — там сброс **уже** условный (`oldCardW != m_cardW || oldCS != newCS`), это эталон, на который ровняем `PosterCards`.
* `SetItems` / `AppendItems` —第一个 уже чистит кэши сам, второму сброс не нужен (обоснование ниже).

---

## 1. Опорные факты (сверены по присланному коду)

| Факт | Где |
|---|---|
| `PosterCards::UpdateLayout` чистит кэши **безусловно**: `ClearAllCaches(true)` + `m_requestedPosters.clear()` + сброс 4 иконок | `PosterCards.cpp` |
| База чистит **условно**, только при смене `cardW`/`cs` | `CardsBase_render.cpp`, `CardsBase::UpdateLayout` |
| `SetItems(&&)` уже зовёт `ClearAllCaches(true)` и `m_requestedPosters.clear()`; `SortItems` — **нет** | `PosterCards.cpp` |
| Тайл — битмап карточки, ключ = индекс; позиция считается в `OnPaint` по текущим `m_cols/m_rowH` ⇒ смена `m_cols` тайлы не портит | `CardsBase_render.cpp::OnPaint`, `PosterCards::RenderTile` |
| Ключ постера = `playlist\|mediaKey\|hash(url)\|WxH\|scale100` — **без цвета** | `LogoCache_Poster.cpp::MakePosterKey` |
| `ScalePosterToTarget` заливает холст `bgColor` ⇒ цвет **запечён** в кэшированный постер | `LogoCache_Poster.cpp` |
| `m_cachedTileBG` проверяется только по `cs` + размеру, темы в ключе нет | `CardsBase_utils.cpp::RenderTile` |
| `EnsureScaledIcons` пересобирает иконки только при смене `cs`; размер берёт из `m_iconSizeDip` | `PosterCards.cpp` |
| `OnResize` → `UpdateLayout()` на **каждый** size-event | `CardsBase_events.cpp` |
| `wxEVT_SYS_COLOUR_CHANGED` до дочернего окна **не доходит** (проверено логом) | сборка wx/GTK |
| `ShouldUseDarkColors()` уже зовётся 3× на карточку за paint (`DrawCardBase`) и раз на тайл (`RenderTile`) ⇒ ещё один вызов на paint бесплатен | `CardsBase_render.cpp`, `PosterCards.cpp` |
| Completion постера делает `s_posterCache.Put(key, ptr)` **безусловно**, pending ключуется только key | `LogoCache_Poster.cpp::GetPosterAsync` |

---

## 2. ЧАСТЬ A — `PosterCards`: условный сброс кэшей

> Главный выигрыш. Убирает шторм полных сбросов тайл-кэша на старте и при бесконечном скролле.

### A.1 — начало `UpdateLayout()`

Найти:
```cpp
void PosterCards::UpdateLayout() {
  int clientW = GetClientSize().GetWidth();
```
Вставить между сигнатурой и `int clientW`:
```cpp
  // Геометрия до пересчёта. Тайлы, иконки и ключи in-flight постеров
  // зависят только от cardW/cardH/iconSizeDip/content scale. logoW/logoH
  // берутся из тех же breakpoint-значений, что и cardW/cardH, поэтому
  // отдельного сравнения не требуют.
  const int oldCardW = m_cardW;
  const int oldCardH = m_cardH;
  const int oldIconSizeDip = m_iconSizeDip;
  const double oldCS = m_contentScale;
```

### A.2 — блок сброса в `UpdateLayout()`

Найти:
```cpp
  SetVirtualSize(totalW, totalH);
  m_contentScale = GetContentScale(this);
  ClearAllCaches(true);
  m_requestedPosters.clear();
  m_iconsScale = 0.0;
  m_favFilledScaled = wxBitmap();
  m_watchFilledScaled = wxBitmap();
  m_favOutlineScaled = wxBitmap();
  m_watchOutlineScaled = wxBitmap();
  Refresh(false);
```
Заменить на:
```cpp
  SetVirtualSize(totalW, totalH);
  m_contentScale = GetContentScale(this);
  // Сброс только при смене геометрии/DPI. Полная замена набора чистит
  // кэши сама в SetItems, пересортировка — в SortItems, смена темы —
  // в OnThemeChanged. AppendItems индексы существующих элементов не
  // двигает, а тайл — картинка карточки: позиция считается в OnPaint
  // по текущим m_cols/m_rowH, поэтому смена m_cols (cap по числу
  // загруженных) тайлы не портит.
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
```
`Refresh(false)` остаётся безусловным.

### A.3 — `SortItems()`

Найти (уникально для `SortItems` — в `SetItems` за этим циклом идёт `ClearAllCaches`):
```cpp
  for (const auto &item : m_items)
    m_channels.push_back(ConvertToChannel(item));
  const int winId = this->GetId();
```
Вставить перед `const int winId`:
```cpp
  // Индексы переехали — тайлы (ключ = индекс) больше не соответствуют
  // элементам. Раньше это делал безусловный сброс в UpdateLayout.
  // m_requestedPosters не чистим: ключ постера mediaKey-based, колбэк
  // найдёт новый индекс через m_mediaKeyToIndex — дедуп сохраняется.
  ClearAllCaches(true);
```

**Чекпоинт A:** собрать, прогнать проверки 1–5 из §7. Дальше не идти, пока сортировка не показывает правильные постеры.

---

## 3. ЧАСТЬ B — пустые resize не гоняют layout

`OnResize` шлёт `UpdateLayout()` на каждый чих (авто-саш сплиттера, `Layout()`, показ страницы). Данные и DPI приходят своими путями (`SetItems`/`AppendItems`/`SortItems` → отложенный `UpdateLayout`; `OnEnvironmentChanged` → `UpdateLayout`), поэтому повтор при неизменном клиентском размере не нужен.

### B.1 — `CardsBase.h`, protected (рядом с `m_cachedTileBG`)

```cpp
// Клиентский размер, для которого уже посчитан layout. Пустые resize
// (сплиттер / Layout() / показ страницы шлют их пачками) не должны
// заново гонять UpdateLayout: данные и DPI приходят своими путями.
wxSize m_lastLayoutClientSize{-1, -1};
```

### B.2 — `CardsBase_events.cpp`, `OnResize` (заменить целиком)

```cpp
void CardsBase::OnResize(wxSizeEvent &evt) {
  evt.Skip(); // штатная обработка wx (AdjustScrollbars) — всегда
  const wxSize sz = GetClientSize();
  if (m_cols > 0 && sz == m_lastLayoutClientSize)
    return; // размер не изменился — layout уже актуален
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
```

Почему безопасно:
* `evt.Skip()` первой строкой сохранён — внутренняя перестройка скроллбаров wx идёт независимо от нашего `UpdateLayout`.
* Все пути, меняющие содержимое или DPI, зовут `UpdateLayout` сами (`SetItems`/`AppendItems`/`SortItems`, `OnEnvironmentChanged`, `RefreshCards`, `RefreshPosterLayout`) — гвард их не задевает. Виртуальный размер после смены данных всегда актуален (важно для restore-фичи).
* `m_cols > 0` не даёт пропустить самый первый layout.

---

## 4. ЧАСТЬ C — смена темы

Событие до дочернего окна не доходит, поэтому ловим смену **там, где кэш потребляется** — в `OnPaint`. Работает при любом источнике смены темы (системная, GTK-стиль, настройка приложения) и для всех карточек сразу.

### C.1 — `CardsBase.h`, protected (рядом с `m_contentScale`)

```cpp
// Тема, при которой построен текущий tile-кэш: -1 = ещё не строили,
// 0 = light, 1 = dark. Тайлы запекают ShouldUseDarkColors() в пиксели,
// а событие смены темы до дочерних окон не доходит — ловим в OnPaint.
int m_tileThemeDark = -1;
// Хук наследникам: свои кэши поверх базовых (иконки, постеры).
virtual void OnThemeChanged() {}
```

### C.2 — `CardsBase_render.cpp`

**Include:** файл **не включает** `LogControl.h` — добавить `#include "LogControl.h"` к include-блоку.

Найти:
```cpp
void CardsBase::OnPaint(wxPaintEvent &) {
  PROFILE_SCOPE("OnPaint");
  int sx, sy;
```
Вставить между `PROFILE_SCOPE` и `int sx, sy;`:
```cpp
  const int dark = ShouldUseDarkColors() ? 1 : 0;
  if (m_tileThemeDark != dark) {
    const bool first = (m_tileThemeDark < 0);
    m_tileThemeDark = dark;
    if (!first) {
      LOG_DEBUG("CardsBase: theme changed -> rebuild tiles");
      ClearAllCaches(true);
      // Фон-заготовка проверяется только по cs и размеру (RenderTile) —
      // тема в её ключ не входит, сбрасываем явно.
      m_cachedTileBG = wxBitmap();
      m_cachedTileBG_CS = 0.0;
      OnThemeChanged();
    }
  }
```

`ClearAllCaches` внутри paint безопасен: `Refresh` он ставит через `CallAfterSafeById` (не реентрантно), а `IncrementCacheVersion()` отсекает in-flight колбэки логотипов — ровно тот механизм, для которого он сделан. Тайлы пересоберутся в этом же paint уже с новой темой.

### C.3 — `PosterCards.h`, protected (рядом с остальными override)

```cpp
void OnThemeChanged() override;
```

### C.4 — `PosterCards.cpp` (рядом с `EnsureScaledIcons`)

```cpp
void PosterCards::OnThemeChanged() {
  // Поверх базового сброса: дедуп in-flight, масштабированные иконки и
  // RAM-кэш постеров. bgColor леттербокса запекается ScalePosterToTarget,
  // а MakePosterKey цвет не включает — без сброса полосы по краям
  // останутся старого цвета.
  m_requestedPosters.clear();
  m_iconsScale = 0.0;
  m_favFilledScaled = wxBitmap();
  m_watchFilledScaled = wxBitmap();
  m_favOutlineScaled = wxBitmap();
  m_watchOutlineScaled = wxBitmap();
  LogoCache::ClearPosterMemory();
}
```

`m_requestedPosters.clear()` обязателен: `ClearPosterMemory` дренажит pending колбэками `nullptr`, а колбэк `PosterCards` делает `erase(key); if (!bmp) return;`. Без очистки сета `RenderTile` дойдёт до `insert(key).second == false` → новый запрос не уйдёт и карточка останется с буквой-заглушкой до случайного paint.

Скрытые гриды не рисуются → проверку не проходят → сбросят тайлы при первом paint после показа. Двойного `ClearPosterMemory` не будет: одновременно видим только один `PosterCards`.

---

## 5. ЧАСТЬ D — поколение кэша постеров (применять вместе с C)

Без этого часть C даёт гонку: запрос, стартовавший до сброса, по завершении кладёт в кэш битмап со **старым** `bgColor` (цвет не в ключе) и, если уже выдан новый запрос по тому же ключу, разбирает его pending и отдаёт старый битмап новым колбэкам. Та же гонка уже есть в пути `MainFrame::ResetLogoCaches` → `ClearPosterMemory` (кнопка «RAM»).

Все правки в `LogoCache_Poster.cpp`.

**D.1** — в анонимном namespace, после `constexpr size_t kMaxPendingPerKey = 16;`:
```cpp
// Поколение кэша постеров: ++ в ClearPosterMemory. Запрос, стартовавший
// до сброса, не должен класть в кэш битмап со старым bgColor и не должен
// разбирать pending нового запроса по тому же ключу.
std::atomic<uint64_t> s_posterGen{0};
```
(`<atomic>` уже тянется через `LogoCache.h`.)

**D.2** — `ClearPosterMemory()`, первой строкой тела:
```cpp
  s_posterGen.fetch_add(1, std::memory_order_relaxed);
```

**D.3** — `GetPosterAsync()`, перед `IconManager::EnsureIconAsync(`:
```cpp
  const uint64_t gen = s_posterGen.load(std::memory_order_relaxed);
```
(лямбда уже захватывает `[=]` — `gen` попадёт по значению.)

**D.4** — ветка невалидного мастера, первой строкой **под уже взятым локом**:
```cpp
    std::vector<LogoCallback> cbs;
    {
      std::lock_guard<std::mutex> lock(s_posterMutex);
      if (gen != s_posterGen.load(std::memory_order_relaxed))
        return; // кэш сброшен: результат устарел, pending чужой
      auto it = s_posterPending.find(key);
```

**D.5** — success-ветка, аналогично:
```cpp
    std::vector<LogoCallback> cbs;
    {
      std::lock_guard<std::mutex> lock(s_posterMutex);
      if (gen != s_posterGen.load(std::memory_order_relaxed))
        return; // кэш сброшен: старый bgColor в кэш не кладём
      auto it = s_posterPending.find(key);
```

Ранний `return` под `lock_guard` корректен (деструктор снимает замок). Мастер при этом остаётся в кэше `IconManager` — новый запрос не полезет в сеть.

---

## 6. ⚠ Сверить при применении

1. **`m_iconSizeDip` в `PosterCards.h` должен иметь инициализатор** (`= 24`). Заголовок не присылался; если инициализатора нет — добавить, иначе первое чтение `oldIconSizeDip` в A.1 обращается к неинициализированному значению. `m_cardW`/`m_cardH`/`m_contentScale` инициализированы в `CardsBase.h` (проверено).
2. **`StarIcon.cpp` / `ChannelCards.cpp` не присылались.** Если заполненные звёзды/закладки создаются в конструкторе с цветом от темы, они останутся старого цвета: `ClearAllCaches` чистит только `m_scaledStarCache`, а не базовые битмапы. Проверить визуально (проверка 9); при подтверждении — пересоздавать базовые иконки в `OnThemeChanged` соответствующего класса.
3. **Свой переключатель темы в приложении.** Если тема меняется из настроек и грид при этом не перерисовывается, ленивая проверка не сработает до следующего paint. Учесть: `MainFrame::RefreshAllCards()` обновляет channel/fav/movies, но **не series** — если после смены темы сериалы остались в старых цветах, добавить series в этот путь (или `Refresh()` у панелей).

---

## 7. Проверки

**После A:**
1. **Сортировка** Name A-Z / Z-A / Rating → постеры соответствуют названиям (главный регресс-риск).
2. Resize окна и перетаскивание сплиттера **без** пересечения breakpoint → постеры не мигают, повторных запросов в логе нет.
3. Resize **с** пересечением 1920/2560 DIP → карточки и иконки перерисовываются в новом размере.
4. Бесконечный скролл (append) → уже видимые постеры не мигают.
5. Смена плейлиста / Refresh catalog / Favorites↔All → постеры нового набора.

**После B:**
6. Стартовый шторм resize не вызывает перерисовку постеров; сетка стоит на месте, скролл работает.
7. Данные/DPI: смена категории, append, смена DPI → layout пересчитывается (виртуальный размер соответствует набору).

**После C+D:**
8. **Смена темы на лету** → в логе `theme changed -> rebuild tiles`; карточки, иконки **и полосы леттербокса у постеров** сразу в новых цветах, без ресайза и без залипших букв-заглушек.
9. Каналы/Избранное → цвета обновились; отдельно посмотреть на звёзды/закладки (п.2 сверки).
10. Смена темы при неактивной вкладке → переключиться на неё → цвета новые с первого кадра.
11. Кнопка «Clear RAM» во время активной загрузки постеров → нет карточек со старым/чужим фоном, нет зависших заглушек.

**Совместимость:**
12. Если restore-фича применяется отдельно: прокрутка к дальнему якорю по-прежнему работает — часть B не пропускает data-driven `UpdateLayout`.

---

## 8. Порядок применения

`A` → собрать → проверки 1–5 → `B` → проверки 6–7 → `D` → `C` → проверки 8–12.

Часть D ставится **до** C, чтобы к моменту включения сброса постеров по теме гонка была уже закрыта.
