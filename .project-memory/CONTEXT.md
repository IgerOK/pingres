# CONTEXT

## Что это за проект
pingres — мини-индикатор доступа в интернет для Windows: круглое
полупрозрачное (layered) окно поверх всех окон, зелёное = сеть есть,
красное = нет (проверка через msftconnecttest.com). Дополнительно умеет
менять разрешение монитора по маркерам `pingres.txt` (ЛКМ + цифры,
`Alt+Esc` — исходное). C, Win32 GUI (Pelles C 14.50; совместимо
MinGW/MSVC), без внешних зависимостей, MIT. Автор IgerOK, репозиторий
https://github.com/IgerOK/pingres, версия v1.1 (v1.0 опубликована).

## Как запустить
Агент код НЕ собирает и НЕ запускает — сборку и запуск exe делает
пользователь (правило проекта). Для сборки: Pelles C 14.50 → открыть
`pingres.ppj` → Project/Options: Compiler — `UNICODE _UNICODE`; Linker —
`kernel32.lib user32.lib gdi32.lib comctl32.lib wininet.lib advapi32.lib iphlpapi.lib`
→ Build. Кодировки: `pingres.c` — UTF-8 with BOM; `pingres.ppj` —
UTF-16LE with BOM. Файлы `.project-memory/` — UTF-8 без BOM, LF.
Готовность кода агент подтверждает вычиткой, а не сборкой.

## Текущее состояние
Локальная ветка master, remote origin = https://github.com/IgerOK/pingres;
развёрнута память ai-start v1.1. В v1.1 (D-002) — разделение трафика NET/LAN
по TCP-соединениям: GetExtendedTcpTable (v4+v6), классификация адреса по
таблице маршрутов (default → NET, конкретный префикс → LAN; v6 — по области),
GetPerTcpConnectionEStats + дельты раз в секунду. Строки NET/LAN в попапе —
только при замеченном LAN-трафике; иначе попап прежний. В сплит входит
только TCP (UDP/QUIC — нет), общая строка Traffic по GetIfTable точна.
Компиляция и ручной тест v1.1 — за пользователем.

## Следующие шаги
- Пользователю: собрать v1.1, проверить на целевой машине (один адаптер,
  LAN + интернет через разные шлюзы): попап должен показать NET/LAN.
- По запросам — доработки pingres: L1/L2, чекпойнт-коммиты «память: …».
- Не брать на себя компиляцию и запуск exe (за пользователем).
