# AGENTS.md — pingres

## Стек и окружение
- C, Win32 GUI (Pelles C 14.50; совместимо MinGW/MSVC). Файл `pingres.c` — UTF-8 with BOM, `UNICODE _UNICODE`. Проект `pingres.ppj` — **UTF-16LE с BOM** (специфика IDE Pelles C; на GitHub рендерится по BOM, править только с сохранением этой кодировки).
- Заголовки: windows.h, wininet.h, commctrl.h, netioapi.h. Око — layered (UpdateLayeredWindow, premultiplied ARGB), Per-Monitor V2 DPI.
- Окружение: W = 512K, профиль: широкое.
- Зона ответственности агента: код, README, TASK.md. **Компиляцию и запуск exe делает пользователь сам** — агент не собирает и не предлагает сборку; готовность кода подтверждает вычиткой (синтаксис, типы, очевидные дефекты).
- Diagnostics Zed для C неинформативны: language server без Windows SDK (windows.h «not found»).

## Структура
- `pingres.c` — весь код в одном файле (~1450 строк): классы окон (main/popup/help), отрисовка, смена разрешения, реестр `HKCU\Software\pingres` (однократная миграция из `Software\PingWWW` при старте).
- `pingres.txt` — шаблон разрешений (автогенерируется при запуске, UTF-8 с BOM; при апгрейде со старой версии `PingWWW.txt` мигрируется в `pingres.txt`).
- `pingres.ppx` / `pingres.tag` — служебные файлы IDE (положение окон, индексы).
- `.agnes/work/github-check/` — рабочая копия для проверки репо, не правится.

## Решения
- Окно помощи (ЛКМ+H) и инфопопап занимают одну зону справа от индикатора — поэтому `ToggleHelpWindow` их свопит (показ помощи скрывает попап и наоборот), а не налагает друг на друга.
- Скрытые дефекты отпускания ЛКМ (потеря LBUTTONUP при смене разрешения) ловятся `GetAsyncKeyState(VK_LBUTTON)` в `WM_DISPLAYCHANGE`/`WM_DPICHANGED`/`WM_MOUSEMOVE` — единый сброс через `ResetDragState()`.
- `FillRoundedBackground()` вынесен в хелпер (общий для попапа и помощи).
- Help окно не click-through (в отличие от попапа): клик по нему закрывает; `WM_CLOSE` main-окна уничтожает его.
- Попап: инфо-блок (uptime/трафик/скорости) → пустая строка → блок маркеров из `pingres.txt` (по одному на строку, до 10, белым; активное разрешение многомодового маркера — жёлтым справа) → пустая строка → две белые нижние строки `LMB+[H] - HELP` и `Alt+Esc - main resolution`. `BASE96 = 171`, `LINE96 = 21`, `MINW96 = 260`.
- Кириллица в `pingres.txt` пишется через широкий литерал + `WideCharToMultiByte` (`WriteUtf8Line`) — узкие литералы в этом UNICODE-проекте кодят кириллицу в `?`, этого делать нельзя.
- Имена, оставленные `PingWWW` в `pingres.c` намеренно (4 шт.): код миграции — чтение `Software\PingWWW` и `PingWWW.txt`.
- Бинарники `*.exe` в репозиторий **не включаются** — публикуются как Releases (см. `.gitignore`).

## Репозиторий
- Новый: `https://github.com/IgerOK/pingres` (создан 2026-11-29, пуш делает пользователь).
- В этой директории git-репозитория нет; локальные правки пользователь загружает сам.
