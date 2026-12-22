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
развёрнута память ai-start v1.1. Сплит NET/LAN (D-002) после теста на целевой
машине (один адаптер/один шлюз 192.168.9.x) признан неработоспособным:
EStats не отдаёт байты чужих соединений (est 49, conn 0, LAN 0, fail 47),
удалённые адреса все публичные. По решению пользователя сплит полностью удалён
из кода (~380 строк) — D-002 superseded D-003.

Текущее состояние: попап показывает Uptime + Traffic (по GetIfTable)
+ серую строку локального IP адаптера (GetLocalIPAddress, GetIpAddrTable,
network→host byte order) + блок маркеров. Строка скорости по умолчанию
скрыта (D-004: `# speed=off`); включается опцией `# speed=on` в том же
`pingres.txt`. Опция хранится в одном файле `pingres.txt` — отдельного
`pingres.cfg` нет. EnsureResFile() генерирует `# speed=off` с пустой
строкой перед директивой. README, help-оверлей и подсказки синхронизированы
с кодом.

## Следующие шаги
- Пользователю: собрать pingres.c, проверить попап (Uptime/Traffic + IP +
  маркеры; строка скорости скрыта), при желании включить `# speed=on`.
- По запросам — доработки pingres: L1/L2, чекпойнт-коммиты «память: …».
- Не брать на себя компиляцию и запуск exe (за пользователем).
