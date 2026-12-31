/*
https://github.com/IgerOK/pingres
pingres.c — мини-индикатор интернета
Компилятор: Pelles C 14.50 (также MinGW / MSVC)
Проект: Win32 Application (GUI)
Subsystem: Windows, Entry point: (авто)
Libraries: kernel32.lib user32.lib gdi32.lib comctl32.lib wininet.lib advapi32.lib iphlpapi.lib shell32.lib shell32.lib
Defines:   UNICODE _UNICODE
Файл сохранять в UTF-8 with BOM.
*/

// СТРОГО ДО ВСЕХ ИНКЛУДОВ: Установка таргетинга на Windows 7+ для доступа к NetIO API
#ifndef WINVER
#define WINVER 0x0601
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x06010000
#endif

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#define WIN32_LEAN_AND_MEAN
// winsock2/ws2ipdef ДО windows.h: netioapi.h открывает MIB_IF_ROW2 и GetIfTable2
// только при определённом _WS2IPDEF_H (без этого Pelles C их не видит).
#include <winsock2.h>
#include <ws2ipdef.h>
#include <windows.h>
#include <wininet.h>
#include <commctrl.h>
#include <shellapi.h>
#include <wchar.h>
#include <string.h>
#include <stdio.h>

// Порядок подключения заголовков сети важен для Pelles C
#include <iphlpapi.h>
#include <netioapi.h> 
#include <math.h>

// AF_INET/AF_INET6 могут быть не видны без winsock-заголовков
#ifndef AF_INET
#define AF_INET 2
#endif
#ifndef AF_INET6
#define AF_INET6 23
#endif

// Константы окон и идентификаторы таймеров
#define WINDOW_CLASS_NAME L"pingres_Class"
#define POPUP_CLASS_NAME L"pingres_Popup_Class"
#define HELP_CLASS_NAME  L"pingres_Help_Class"
#define LIST_CLASS_NAME  L"pingres_List_Class"
#define WM_APP_CHECK_DONE (WM_APP + 1)
#define WM_TOGGLE_LIST    (WM_APP + 2)
#define ID_TIMER_CHECK 1
#define ID_TIMER_POPUP 2
#define ID_TIMER_SPEED_TRACK 3

// Идентификатор глобального хоткея Alt+Esc (вернуть исходное разрешение)
#define HOTKEY_ID_RES 1

// Ключ реестра для сохранения состояния программы
#define REG_KEY_PATH L"Software\\pingres"

// Порог одиночного клика ПКМ: смещение ≤ 5 px между WM_RBUTTONDOWN и WM_RBUTTONUP
#define RMB_CLICK_THRESHOLD 5

// Максимум не нумерованных записей на уровне (практический предел из ТЗ)
#define MAX_UNNUMBERED 50
// Максимум нумерованных слотов на уровне — 10 (0..9)
#define NUM_SLOTS 10

// ============================================================
//  ДАННЫЕ ОКНА СПИСКА ПРОГРАММ (ЛАУНЧЕР)
// ============================================================
// Запись программы: имя, путь, номер слота (-1 — не нумерованная),
// флаг валидности (файл существует на диске). Валидность пересчитывается
// при каждом перечитывании pingres.txt.
struct ProgEntry {
    wchar_t name[96];
    wchar_t path[MAX_PATH];
    int slot;          // -1 = не нумерованная
    BOOL valid;
};

// Группа верхнего уровня ("условная папка"). Свойство пространства слотов
// 0..9 внутри группы независимо от корня и других групп.
struct GroupEntry {
    BOOL used;
    int slot;          // 0..9
    wchar_t name[96];
    struct ProgEntry items[MAX_UNNUMBERED + NUM_SLOTS];
    int nItems;
    // Слоты групп: кто занял (для дедупликации и валидности раскрытия)
    BOOL numberedUsed[NUM_SLOTS];
};

// Уровень корня: программы верхнего уровня + группы. Нумерованные слоты
// групп и элементов корня — в ОБЩЕМ пространстве 0..9.
static struct ProgEntry g_rootProgs[MAX_UNNUMBERED + NUM_SLOTS];
static int g_nRootProgs = 0;
static BOOL g_rootNumberedUsed[NUM_SLOTS] = { 0 };
static struct GroupEntry g_groups[NUM_SLOTS];
static int g_nGroups = 0;

// Состояние окна списка:
// g_listLevel — 0 = корень, 1..10 = группа по слоту (level-1 = слот)
static int  g_listLevel = 0;        // 0 = корень; (N+1) = группа со слотом N
static int  g_listHover = -1;      // индекс строки в текущем виде (-1 = нет)
static BOOL g_listOpen  = FALSE;
static BOOL g_listRmbDown = FALSE; // ПКМ удержан в окне списка → расширенный режим
static POINT g_rmbDownPos = { 0, 0 };
static BOOL  g_rmbDown   = FALSE;

HWND g_hwndList = NULL;

HWND g_hwndMain = NULL;
HWND g_hwndPopup = NULL;
HWND g_hwndHelp = NULL;
BOOL g_isNetworkUp = TRUE;
BOOL g_isChecking = FALSE;
DWORD g_startTick = 0;

// Пользовательские настройки (сохраняются в реестре)
int g_posX = 50;
int g_posY = 50;
int g_sizeLevel = 1; // 0 = 30px, 1 = 50px, 2 = 70px
int g_transparentLevel = 100; // прозрачность индикатора, %: 100=непрозрачно (по умолчанию), диапазон 10..100
int g_showSpeed = 0; // по умолчанию строка скорости выключена; включается в pingres.txt: # speed=on
BOOL g_popupPinned = FALSE;   // TRUE = компактное окно закреплено (2×ЛКМ), остаётся видимым и следует за индикатором
int g_popupPinnedX = 0, g_popupPinnedY = 0; // сохранённая позиция закреплённого окна (экранная система)
BOOL g_popupPinnedInit = FALSE; // TRUE = при следующей отрисовке взять естественную позицию рядом с индикатором

// Переменные для перетаскивания окна мышью
BOOL g_isDragging = FALSE;
POINT g_dragStartMouse;
POINT g_dragStartWindow;

// Дескрипторы графических объектов (шрифты)
HFONT g_hFontNormal = NULL;

// Глобальные переменные для учета сетевого трафика.
// Итог накапливается по дельтам счётчиков каждого интерфейса (dwIndex),
// поэтому разрыв/пересоздание соединения и сброс счётчиков не дают скачка.
ULONGLONG g_totalInBytes = 0;
ULONGLONG g_totalOutBytes = 0;

#define MAX_TRAFFIC_IFS 128
typedef struct {
    ULONG64 luid;          // NET_LUID.Value — стабильный идентификатор интерфейса
    ULONG64 inOctets;
    ULONG64 outOctets;
    DWORD lastSeen;
    BOOL  used;
} TrafficIfState;
static TrafficIfState g_trafficIfs[MAX_TRAFFIC_IFS];
static BOOL g_trafficInitialized = FALSE;
static DWORD g_localIPIndex = 0;   // InterfaceIndex адаптера, чей IPv4 показан в попапе

// Переменные для учета мгновенной скорости
double g_currentSpeedInKb = 0.0;
double g_currentSpeedOutKb = 0.0;
static DWORD g_lastTrafficTick = 0;

// Смена разрешения на лету: родный DEVMODE, имя устройства, флаг изменения
// и строка статуса для попапа (видна ~2 с после каждого действия)
DEVMODEW g_nativeMode;
wchar_t g_resDevice[128] = { 0 };
BOOL g_resChanged = FALSE;
wchar_t g_resStatus[48] = { 0 };
DWORD g_resStatusStart = 0;

// Массив доступных диаметров индикатора
const int g_sizes[] = { 30, 50, 70 };

// Определение прототипов функций
void LoadSettings(void);
void SaveSettings(void);
void ClampPositionToMonitor(int* x, int* y, int size);
void SampleTraffic(void);

DWORD WINAPI NetworkCheckThread(LPVOID lpParam);
void UpdateMainLayeredWindow(void);
void UpdatePopupLayeredWindow(void);
void UpdateHelpLayeredWindow(void);
void ToggleHelpWindow(void);
void ResetDragState(HWND hwnd);
void FillRoundedBackground(DWORD* pixels, int w, int h, int cornerRadius);
void FormatSpeedValue(wchar_t* buffer, size_t bufferSize, double currentKb);
void RecreateFontsForDpi(HWND hwnd);
void CaptureNativeMode(void);
void EnsureResFile(void);
void DoResKey(int key);
void DoRestoreNative(void);
int BuildMarkerLines(wchar_t lines[10][48], wchar_t active[10][48]);

// === Окно списка программ (лаунчер) ===
void ReadLauncherConfig(void);
void UpdateListLayeredWindow(void);
void ToggleListWindow(HWND hwndMain);
void ListCloseWindow(void);
void ListPerformLaunch(int row);
void ListOpenGroupBySlot(int slot);
int  ListNumVisibleRows(void);
LRESULT CALLBACK ListWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

// Учёт трафика через GetIfTable2 (IP Helper API, Windows Vista/7+; 64-битные счётчики).
// Раз в секунду читаем счётчики аппаратных не-loopback интерфейсов и накапливаем
// дельты отдельно по каждому (ключ — NET_LUID интерфейса).
//   • NDIS-фильтры (WFP Native MAC, антивирусный firewall, VirtualBox LWF, QoS,
//     Hyper-V extension) имеют те же счётчики, что и базовый адаптер, поэтому
//     исключаются по FilterInterface — иначе один адаптер считался бы 5–6 раз;
//   • учитывается только интерфейс, чей IPv4 показан в попапе (g_localIPIndex,
//     например Ethernet 192.168.9.97): цифры совпадают со «Свойствами» этого
//     адаптера, а WSL/vEthernet/VPN не примешиваются. Если IP ещё не определён —
//     учитываются аппаратные интерфейсы (HardwareInterface);
//   • базы всех базовых интерфейсов всё равно отслеживаются молча, чтобы при смене
//     IP/адаптера не начислить его старые счётчики целиком;
//   • первый успешный снимок после старта программы — только база (трафик до
//     запуска не входит в итог);
//   • интерфейс, появившийся позже, — все его счётчики относятся к сессии (если
//     он выбран);
//   • сброс счётчика (стал меньше) — начисляются байты после сброса (текущее
//     значение); 64-битные счётчики не требуют эвристики переполнения 4 ГБ;
//   • пропавший интерфейс помнится (lastSeen) и при возврате продолжает дельту.
void SampleTraffic(void) {
    DWORD now = GetTickCount();
    ULONGLONG addedIn = 0, addedOut = 0;
    BOOL seen[MAX_TRAFFIC_IFS] = { 0 };

    PMIB_IF_TABLE2 pIfTable = NULL;
    if (GetIfTable2(&pIfTable) != NO_ERROR || !pIfTable) return;

    for (ULONG r = 0; r < pIfTable->NumEntries; r++) {
        MIB_IF_ROW2* row = &pIfTable->Table[r];
        if (row->Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        if (row->InterfaceAndOperStatusFlags.FilterInterface) continue;

        // Выбор интерфейса для начисления: IP из попапа, иначе — аппаратный.
        BOOL selected;
        if (g_localIPIndex != 0)
            selected = (row->InterfaceIndex == g_localIPIndex);
        else
            selected = row->InterfaceAndOperStatusFlags.HardwareInterface;

        ULONG64 luid = row->InterfaceLuid.Value;
        int found = -1, freeSlot = -1, oldestSlot = -1;
        int i;
        for (i = 0; i < MAX_TRAFFIC_IFS; i++) {
            if (g_trafficIfs[i].used) {
                if (g_trafficIfs[i].luid == luid) { found = i; break; }
                // кандидат на переиспользование — давно пропавший интерфейс
                if (!seen[i] && (oldestSlot < 0 ||
                    g_trafficIfs[i].lastSeen < g_trafficIfs[oldestSlot].lastSeen))
                    oldestSlot = i;
            } else if (freeSlot < 0) {
                freeSlot = i;
            }
        }
        if (found < 0) {
            if (freeSlot >= 0) found = freeSlot;
            else if (oldestSlot >= 0) found = oldestSlot;
            else continue;                   // все 128 слотов заняты видимыми интерфейсами
            g_trafficIfs[found].used = TRUE;
            g_trafficIfs[found].luid = luid;
            g_trafficIfs[found].inOctets = row->InOctets;
            g_trafficIfs[found].outOctets = row->OutOctets;
            g_trafficIfs[found].lastSeen = now;
            // После первого снимка новый интерфейс создан внутри сессии:
            // все его счётчики — это трафик текущей сессии (если он выбран).
            if (g_trafficInitialized && selected) {
                addedIn  += row->InOctets;
                addedOut += row->OutOctets;
            }
        } else {
            g_trafficIfs[found].lastSeen = now;
            ULONG64 prevIn  = g_trafficIfs[found].inOctets;
            ULONG64 prevOut = g_trafficIfs[found].outOctets;
            ULONG64 dIn, dOut;

            if (row->InOctets >= prevIn) dIn = row->InOctets - prevIn;
            else                         dIn = row->InOctets;   // сброс: байты после сброса
            if (row->OutOctets >= prevOut) dOut = row->OutOctets - prevOut;
            else                           dOut = row->OutOctets;

            if (selected) {
                addedIn  += dIn;
                addedOut += dOut;
            }
            g_trafficIfs[found].inOctets = row->InOctets;
            g_trafficIfs[found].outOctets = row->OutOctets;
        }
        seen[found] = TRUE;
    }
    FreeMibTable(pIfTable);

    DWORD elapsed = now - g_lastTrafficTick;
    if (elapsed == 0) elapsed = 1;
    g_lastTrafficTick = now;

    g_trafficInitialized = TRUE;
    g_totalInBytes  += addedIn;
    g_totalOutBytes += addedOut;
    g_currentSpeedInKb  = (double)addedIn  / 1024.0 * 1000.0 / (double)elapsed;
    g_currentSpeedOutKb = (double)addedOut / 1024.0 * 1000.0 / (double)elapsed;
}

// ============================================================
//  Локальный IPv4 адрес основного LAN-адаптера (диагностика попапа)
// ============================================================
static unsigned int g_localIP4 = 0;  // локальный IPv4 основного LAN-адаптера

static void GetLocalIPAddress(void) {
    g_localIP4 = 0;
    g_localIPIndex = 0;
    ULONG sz = 0;
    if (GetIpAddrTable(NULL, &sz, FALSE) != ERROR_INSUFFICIENT_BUFFER || sz == 0) return;
    MIB_IPADDRTABLE* tab = (MIB_IPADDRTABLE*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz);
    if (!tab) return;
    if (GetIpAddrTable(tab, &sz, FALSE) == NO_ERROR) {
        for (ULONG i = 0; i < tab->dwNumEntries; i++) {
            unsigned int addr = (unsigned int)tab->table[i].dwAddr;
            // Переворачиваем байты: dwAddr в network byte order, приводим к host
            addr = (addr >> 24) | ((addr & 0xFF0000) >> 8) | ((addr & 0xFF00) << 8) | (addr << 24);
            // dwAddr хранится в сетевом порядке байтов (network byte order).
            // На little-endian x86/x64 это уже в правильном порядке для вывода.
            // Пропускаем loopback (127.x) и APIPA (169.254.x)
            if ((addr & 0xFF000000u) == 0x7F000000u) continue;
            if ((addr & 0xFFFFFF00u) == 0xA9FE0000u) continue;
            g_localIP4 = addr;
            g_localIPIndex = (DWORD)tab->table[i].dwIndex;
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, tab);
}

// Однократная миграция настроек из старого ключа "Software\PingWWW" в новый
// "Software\pingres". Если старого ключа нет — ничего не делает. Старый
// ключ не удаляем (для безопасности).
static void MigrateLegacyRegistry(void) {
    HKEY hOld = NULL, hNew = NULL;
    DWORD dwType, dwSize, dwValue;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\PingWWW", 0, KEY_READ, &hOld) != ERROR_SUCCESS)
        return;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, NULL,
                        REG_OPTION_NON_VOLATILE, KEY_WRITE, NULL, &hNew, NULL) != ERROR_SUCCESS) {
        RegCloseKey(hOld);
        return;
    }

    dwSize = sizeof(dwValue);
    if (RegQueryValueExW(hOld, L"PosX", NULL, &dwType, (BYTE*)&dwValue, &dwSize) == ERROR_SUCCESS)
        RegSetValueExW(hNew, L"PosX", 0, REG_DWORD, (BYTE*)&dwValue, sizeof(dwValue));

    dwSize = sizeof(dwValue);
    if (RegQueryValueExW(hOld, L"PosY", NULL, &dwType, (BYTE*)&dwValue, &dwSize) == ERROR_SUCCESS)
        RegSetValueExW(hNew, L"PosY", 0, REG_DWORD, (BYTE*)&dwValue, sizeof(dwValue));

    dwSize = sizeof(dwValue);
    if (RegQueryValueExW(hOld, L"SizeLevel", NULL, &dwType, (BYTE*)&dwValue, &dwSize) == ERROR_SUCCESS)
        RegSetValueExW(hNew, L"SizeLevel", 0, REG_DWORD, (BYTE*)&dwValue, sizeof(dwValue));

    dwSize = sizeof(dwValue);
    if (RegQueryValueExW(hOld, L"Transparent", NULL, &dwType, (BYTE*)&dwValue, &dwSize) == ERROR_SUCCESS)
        RegSetValueExW(hNew, L"Transparent", 0, REG_DWORD, (BYTE*)&dwValue, sizeof(dwValue));

    RegCloseKey(hNew);
    RegCloseKey(hOld);
}

// Загрузка настроек приложения из реестра Windows
void LoadSettings(void) {
    HKEY hKey;
    MigrateLegacyRegistry();
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD dwType, dwSize, dwValue;
        
        dwSize = sizeof(dwValue);
        if (RegQueryValueExW(hKey, L"PosX", NULL, &dwType, (BYTE*)&dwValue, &dwSize) == ERROR_SUCCESS) {
            g_posX = (int)dwValue;
        }
        
        dwSize = sizeof(dwValue);
        if (RegQueryValueExW(hKey, L"PosY", NULL, &dwType, (BYTE*)&dwValue, &dwSize) == ERROR_SUCCESS) {
            g_posY = (int)dwValue;
        }
        
        dwSize = sizeof(dwValue);
        if (RegQueryValueExW(hKey, L"SizeLevel", NULL, &dwType, (BYTE*)&dwValue, &dwSize) == ERROR_SUCCESS) {
            g_sizeLevel = (int)dwValue;
            if (g_sizeLevel < 0 || g_sizeLevel > 2) g_sizeLevel = 1;
        }
        
        dwSize = sizeof(dwValue);
        if (RegQueryValueExW(hKey, L"Transparent", NULL, &dwType, (BYTE*)&dwValue, &dwSize) == ERROR_SUCCESS) {
            g_transparentLevel = (int)dwValue;
            if (g_transparentLevel < 10) g_transparentLevel = 10;
            if (g_transparentLevel > 100) g_transparentLevel = 100;
        }
        
        RegCloseKey(hKey);
    }
    ClampPositionToMonitor(&g_posX, &g_posY, g_sizes[g_sizeLevel]);
}

// Сохранение настроек приложения в реестр Windows
void SaveSettings(void) {
    HKEY hKey;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, NULL, REG_OPTION_NON_VOLATILE, KEY_WRITE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        DWORD dwValue;
        
        dwValue = (DWORD)g_posX;
        RegSetValueExW(hKey, L"PosX", 0, REG_DWORD, (BYTE*)&dwValue, sizeof(dwValue));
        
        dwValue = (DWORD)g_posY;
        RegSetValueExW(hKey, L"PosY", 0, REG_DWORD, (BYTE*)&dwValue, sizeof(dwValue));
        
        dwValue = (DWORD)g_sizeLevel;
        RegSetValueExW(hKey, L"SizeLevel", 0, REG_DWORD, (BYTE*)&dwValue, sizeof(dwValue));
        
        dwValue = (DWORD)g_transparentLevel;
        RegSetValueExW(hKey, L"Transparent", 0, REG_DWORD, (BYTE*)&dwValue, sizeof(dwValue));
        
        RegCloseKey(hKey);
    }
}

// Ограничение координат окна в пределах рабочей области текущего монитора
void ClampPositionToMonitor(int* x, int* y, int size) {
    POINT pt = { *x + size / 2, *y + size / 2 };
    HMONITOR hMonitor = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    mi.cbSize = sizeof(MONITORINFO);
    if (GetMonitorInfoW(hMonitor, &mi)) {
        if (*x < mi.rcWork.left) *x = mi.rcWork.left;
        if (*x + size > mi.rcWork.right) *x = mi.rcWork.right - size;
        if (*y < mi.rcWork.top) *y = mi.rcWork.top;
        if (*y + size > mi.rcWork.bottom) *y = mi.rcWork.bottom - size;
    }
}

// ============================================================
//  СМЕНА РАЗРЕШЕНИЯ НА ЛЕТУ
// ============================================================

// Статичный счётчик цикла для каждого маркера: повторное нажатие той же
// клавиши переключает между разрешениями, помеченными одинаково
static int g_resCycle[10] = { 0 };

// Путь к pingres.txt — файл лежит рядом с исполняемым (хранит разрешения и опцию speed)
void GetResFilePath(wchar_t* out, size_t cap) {
    wchar_t exe[MAX_PATH] = { 0 };
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (slash && slash != exe) *slash = 0;
    swprintf(out, cap, L"%ls\\pingres.txt", exe);
}

// Чтение опции "speed" из pingres.txt: строка "# speed=on/off" (опция
// после решётки) или "speed=on/off" (совместимость со старым форматом).
// Регистр не важен; также принимаются 1/0. Маркеры разрешений #N WxH не
// путаются с опцией, потому что после # идёт цифра. Комментарии (';')
// и строки без директивы пропускаются. По умолчанию скорость выключена.
// Файл перечитывается при каждом открытии попапа.
void ReadSpeedConfig(void) {
    wchar_t path[MAX_PATH];
    GetResFilePath(path, MAX_PATH);
    HANDLE h = CreateFileW(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { g_showSpeed = 0; return; }  // нет файла — выключено
    static BYTE buf[65536];
    DWORD got = 0;
    if (!ReadFile(h, buf, sizeof(buf), &got, NULL)) { CloseHandle(h); g_showSpeed = 0; return; }
    CloseHandle(h);
    if (got == 0) { g_showSpeed = 0; return; }

    BYTE* p = buf;
    int len = got;
    int utf16 = 0;
    if (len >= 2 && p[0] == 0xFF && p[1] == 0xFE) { p += 2; len -= 2; utf16 = 1; }
    else if (len >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) { p += 3; len -= 3; }
    else if (len >= 2 && p[1] == 0) { utf16 = 1; }
    if (utf16) {
        int j = 0;
        for (int i = 0; i < len; i++)
            if (p[i] != 0) p[j++] = p[i];
        len = j;
    }

    int i = 0;
    g_showSpeed = 0;  // дефолт: выключено, если directive не найдена
    while (i < len) {
        int ls = i;
        while (i < len && p[i] != 10) i++;
        int le = i;
        if (le > ls && p[le - 1] == 13) le--;
        i++;
        int q = ls;
        while (q < le && (p[q] == ' ' || p[q] == 9)) q++;
        if (q >= le) continue;
        // Комментарий (';') — не директива скорости.
        if (p[q] == ';') continue;
        int s = q;
        // Опция вида "# speed=on/off": после # идёт пробел, потом speed=.
        // Маркер разрешения "#1 WxH" начинается с # и цифры — не опция.
        if (p[s] == '#') {
            s++;  // пропускаем '#'
            while (s < le && (p[s] == ' ' || p[s] == 9)) s++;  // пробел(ы)
            if (s < le && p[s] >= '0' && p[s] <= '9') continue; // это #N-маркер
        }
        int ql = le - s;
        if (ql >= 6) {
            const char* kw = "speed=";
            int match = 1;
            for (int k = 0; k < 6; k++) {
                char c = (char)p[s + k];
                if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
                if (c != kw[k]) { match = 0; break; }
            }
            if (match) {
                // Читаем полное значение после "speed=" (до пробела/конца строки)
                int v = s + 6;
                while (v < le && (p[v] == ' ' || p[v] == 9)) v++;
                if (v >= le) { g_showSpeed = 0; return; }  // нет значения
                int val;
                // Читаем слово (до пробела или конца строки), lowercase
                char word[8] = { 0 };
                int wi = 0;
                while (v < le && p[v] != ' ' && p[v] != 9 && wi < 7) {
                    char c = (char)p[v];
                    if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
                    word[wi++] = c;
                    v++;
                }
                word[wi] = 0;
                // Сравнение: "on" → 1, "off" → 0, "1" → 1, "0" → 0, иначе → 0
                if (strcmp(word, "on") == 0)  val = 1;
                else if (strcmp(word, "off") == 0) val = 0;
                else if (strcmp(word, "1") == 0)     val = 1;
                else if (strcmp(word, "0") == 0)     val = 0;
                else val = 0;  // неизвестное значение — выключено
                g_showSpeed = val;
                return;
            }
        }
    }
}

// Имя устройства монитора, на котором сейчас находится индикатор
BOOL GetCurrentResDevice(wchar_t* out, size_t cap) {
    if (!g_hwndMain) return FALSE;
    HMONITOR hm = MonitorFromWindow(g_hwndMain, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW mi;
    mi.cbSize = sizeof(MONITORINFOEXW);
    if (!GetMonitorInfoW(hm, (LPMONITORINFO)&mi)) return FALSE;
    wcsncpy(out, mi.szDevice, cap - 1);
    out[cap - 1] = 0;
    return TRUE;
}

// Установить строку статуса (видна в попапе ~2 с)
void SetResStatus(const wchar_t* text) {
    wcsncpy(g_resStatus, text, sizeof(g_resStatus) / sizeof(g_resStatus[0]) - 1);
    g_resStatus[sizeof(g_resStatus) / sizeof(g_resStatus[0]) - 1] = 0;
    g_resStatusStart = GetTickCount();
}

// Применение режима: сначала CDS_TEST («сухая проба»),
// только при успехе — CDS_UPDATEREGISTRY (как в Параметрах Windows)
BOOL ApplyResolution(const wchar_t* device, const DEVMODEW* dm) {
    if (device[0] == 0) return FALSE;
    DEVMODEW m = *dm;
    m.dmSize = sizeof(m);
    if (ChangeDisplaySettingsExW(device, &m, NULL, CDS_TEST, NULL) != DISP_CHANGE_SUCCESSFUL)
        return FALSE;
    return ChangeDisplaySettingsExW(device, &m, NULL,
                                    CDS_UPDATEREGISTRY, NULL)
           == DISP_CHANGE_SUCCESSFUL;
}

// Поиск DEVMODE по WxH(и частоте, если указана) среди режимов устройства
BOOL FindDevMode(const wchar_t* device, unsigned int w, unsigned int h, int hz, DEVMODEW* out) {
    DEVMODEW dm = { 0 };
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsW(device, i, &dm); i++) {
        if (dm.dmPelsWidth == w && dm.dmPelsHeight == h &&
            (hz == 0 || (int)dm.dmDisplayFrequency == hz)) {
            *out = dm;
            return TRUE;
        }
    }
    return FALSE;
}

// Read pingres.txt byte-wise. Compatible with single-byte files (ANSI /
// UTF-8 with or without BOM) and UTF-16LE files, so both the generated
// version and files edited in Notepad can be read.
// Collect all modes marked with "#N" in file order. Line format:
// "#N WxH" or "#N WxH@Hz" (Hz optional).
// Lines without a marker and
// ';' comments are ignored. The file is re-read on every key press;
// all failures return 0 (silent - nothing is changed).
int GetKeyModes(int key, DEVMODEW* out, int maxOut) {
    int count = 0;
    wchar_t path[MAX_PATH];
    GetResFilePath(path, MAX_PATH);
    HANDLE h = CreateFileW(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    static BYTE buf[65536];
    DWORD got = 0;
    if (!ReadFile(h, buf, sizeof(buf), &got, NULL)) { CloseHandle(h); return 0; }
    CloseHandle(h);
    if (got == 0) return 0;

    BYTE* p = buf;
    int len = got;
    int utf16 = 0;
    if (len >= 2 && p[0] == 0xFF && p[1] == 0xFE)                        { p += 2; len -= 2; utf16 = 1; }
    else if (len >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF)  { p += 3; len -= 3; }
    else if (len >= 2 && p[1] == 0)                                     { utf16 = 1; }
    // In UTF-16LE the ASCII chars of the mode lines sit in even bytes;
    // dropping the zero bytes turns the text into a plain byte stream
    if (utf16) {
        int j = 0;
        for (int i = 0; i < len; i++)
            if (p[i] != 0) p[j++] = p[i];
        len = j;
    }

    int i = 0;
    while (i < len) {
        int ls = i;
        while (i < len && p[i] != 10) i++;
        int le = i;
        if (le > ls && p[le - 1] == 13) le--;
        i++;                                      // skip line terminator
        int q = ls;
        while (q < le && (p[q] == ' ' || p[q] == 9)) q++;
        if (q >= le || p[q] == ';') continue;     // blank line or comment
        int marker = -1;
        if (p[q] == '#') {
            q++;
            if (q < le && p[q] >= '0' && p[q] <= '9') { marker = p[q] - '0'; q++; }
            while (q < le && (p[q] == ' ' || p[q] == 9)) q++;
        }
        if (marker != key) continue;              // not bound to this key
        int w = 0, hh = 0, hz = 0;
        while (q < le && p[q] >= '0' && p[q] <= '9') { w = w * 10 + p[q] - '0'; q++; }
        if (q < le && p[q] == 'x') q++;
        while (q < le && p[q] >= '0' && p[q] <= '9') { hh = hh * 10 + p[q] - '0'; q++; }
        if (w == 0 || hh == 0) continue;          // malformed line
        if (q < le && p[q] == '@') {
            q++;
            while (q < le && p[q] >= '0' && p[q] <= '9') { hz = hz * 10 + p[q] - '0'; q++; }
        }
        DEVMODEW m = { 0 };
        m.dmSize = sizeof(m);
        m.dmPelsWidth = (unsigned int)w;
        m.dmPelsHeight = (unsigned int)hh;
        m.dmDisplayFrequency = (DWORD)hz;
        out[count++] = m;
        if (count == maxOut) break;
    }
    return count;
}

// Строки маркеров для попапа: до 10 клавиш (0-9) -> до 10 строк, по 1 маркеру
// на строку, в порядке возрастания номера клавиши; строка = первый режим
// клавиши. Для клавиши с несколькими режимами, если текущее разрешение
// монитора совпадает с одним из них, active[row] получает значение этого
// режима (выводится жёлтым справа в строке). Файл перечитывается на каждом
// вызове. Возвращает число строк (0, если маркеров нет).
int BuildMarkerLines(wchar_t lines[10][48], wchar_t active[10][48]) {
    for (int i = 0; i < 10; i++) { lines[i][0] = 0; active[i][0] = 0; }
    int wM[10][16] = { 0 }, hM[10][16] = { 0 }, hzM[10][16] = { 0 };
    int nM[10] = { 0 }, has[10] = { 0 };

    wchar_t path[MAX_PATH];
    GetResFilePath(path, MAX_PATH);
    HANDLE fh = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE) return 0;
    static BYTE raw[65536];
    DWORD got = 0;
    if (!ReadFile(fh, raw, sizeof(raw), &got, NULL)) { CloseHandle(fh); return 0; }
    CloseHandle(fh);
    if (got == 0) return 0;

    BYTE* p = raw;
    int len = got;
    int utf16 = 0;
    if (len >= 2 && p[0] == 0xFF && p[1] == 0xFE)                        { p += 2; len -= 2; utf16 = 1; }
    else if (len >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF)  { p += 3; len -= 3; }
    else if (len >= 2 && p[1] == 0)                                     { utf16 = 1; }
    if (utf16) {
        int j = 0;
        for (int i = 0; i < len; i++)
            if (p[i] != 0) p[j++] = p[i];
        len = j;
    }

    int i = 0;
    while (i < len) {
        int ls = i;
        while (i < len && p[i] != 10) i++;
        int le = i;
        if (le > ls && p[le - 1] == 13) le--;
        i++;
        int q = ls;
        while (q < le && (p[q] == ' ' || p[q] == 9)) q++;
        if (q >= le || p[q] == ';') continue;
        int marker = -1;
        if (p[q] == '#') {
            q++;
            if (q < le && p[q] >= '0' && p[q] <= '9') { marker = p[q] - '0'; q++; }
            while (q < le && (p[q] == ' ' || p[q] == 9)) q++;
        }
        if (marker < 0 || nM[marker] >= 16) continue;   // до 16 режимов на маркер
        int w = 0, hh = 0, hz = 0;
        while (q < le && p[q] >= '0' && p[q] <= '9') { w = w * 10 + p[q] - '0'; q++; }
        if (q < le && p[q] == 'x') q++;
        while (q < le && p[q] >= '0' && p[q] <= '9') { hh = hh * 10 + p[q] - '0'; q++; }
        if (w == 0 || hh == 0) continue;
        if (q < le && p[q] == '@') {
            q++;
            while (q < le && p[q] >= '0' && p[q] <= '9') { hz = hz * 10 + p[q] - '0'; q++; }
        }
        has[marker] = 1;
        int slot = nM[marker]++;
        wM[marker][slot] = w; hM[marker][slot] = hh; hzM[marker][slot] = hz;
    }

    // Текущее разрешение монитора, где стоит индикатор
    int curW = 0, curH = 0, curHz = 0;
    {
        DEVMODEW cur = { 0 };
        cur.dmSize = sizeof(cur);
        if (g_resDevice[0] != 0 &&
            EnumDisplaySettingsW(g_resDevice, ENUM_CURRENT_SETTINGS, &cur)) {
            curW = (int)cur.dmPelsWidth;
            curH = (int)cur.dmPelsHeight;
            curHz = (int)cur.dmDisplayFrequency;
        }
    }

    int row = 0, emitted = 0;
    for (int k = 0; k < 10; k++) {
        if (!has[k] || row >= 10) continue;
        wchar_t part[32];
        if (hzM[k][0] > 0) swprintf(part, 32, L"[%d]: %dx%d@%d", k, wM[k][0], hM[k][0], hzM[k][0]);
        else                 swprintf(part, 32, L"[%d]: %dx%d",   k, wM[k][0], hM[k][0]);
        wcscpy(lines[row], part);
        // Маркер с несколькими режимами, и текущее разрешение среди них:
        // активное значение кладём в active[row] (справа в строке, жёлтым)
        if (nM[k] > 1) {
            for (int j = 0; j < nM[k]; j++) {
                BOOL hzOk = !(hzM[k][j] > 0 && curHz > 0 && hzM[k][j] != curHz);
                if (wM[k][j] == curW && hM[k][j] == curH && hzOk) {
                    wchar_t act[32];
                    if (hzM[k][j] > 0) swprintf(act, 32, L"%dx%d@%d", wM[k][j], hM[k][j], hzM[k][j]);
                    else                 swprintf(act, 32, L"%dx%d",   wM[k][j], hM[k][j]);
                    wcscpy(active[row], act);
                    break;
                }
            }
        }
        row++;
        emitted = 1;
    }
    return emitted ? row : 0;
}

// ============================================================
//  ОКНО СПИСКА ПРОГРАММ (ЛАУНЧЕР): ПАРСЕР И ДАННЫЕ
// ============================================================

// Проверка валидности пути: файл/директория существует.
static BOOL PathIsValid(const wchar_t* p) {
    if (!p || p[0] == 0) return FALSE;
    DWORD attr = GetFileAttributesW(p);
    if (attr == INVALID_FILE_ATTRIBUTES) return FALSE;
    return TRUE;  // файл или каталог существуют
}

// Очистка всех данных лаунчера к состоянию "пусто".
static void LauncherReset(void) {
    g_nRootProgs = 0;
    for (int i = 0; i < NUM_SLOTS; i++) g_rootNumberedUsed[i] = FALSE;
    g_nGroups = 0;
    for (int i = 0; i < NUM_SLOTS; i++) {
        g_groups[i].used = FALSE;
        g_groups[i].slot = i;
        g_groups[i].name[0] = 0;
        g_groups[i].nItems = 0;
        for (int s = 0; s < NUM_SLOTS; s++) g_groups[i].numberedUsed[s] = FALSE;
    }
}

// Добавить программу в контекст: activeGroup = -1 → корень, иначе индекс группы.
// numSlot: -1 = не нумерованная, 0..9 = нумерованный слот.
// Возвращает TRUE если запись принята (FALSE — слот занят/переполнение).
static BOOL LauncherAddProg(int activeGroup, int numSlot, const wchar_t* name, const wchar_t* path) {
    struct ProgEntry* target;
    if (activeGroup < 0) {
        if (numSlot >= 0) {
            if (g_rootNumberedUsed[numSlot]) return FALSE;  // дубль слота — первая побеждает
            if (g_nRootProgs >= MAX_UNNUMBERED + NUM_SLOTS) return FALSE;
            g_rootNumberedUsed[numSlot] = TRUE;
            target = &g_rootProgs[g_nRootProgs++];
        } else {
            if (g_nRootProgs >= MAX_UNNUMBERED + NUM_SLOTS) return FALSE;
            target = &g_rootProgs[g_nRootProgs++];
        }
    } else {
        struct GroupEntry* g = &g_groups[activeGroup];
        if (numSlot >= 0) {
            if (g->numberedUsed[numSlot]) return FALSE;
            if (g->nItems >= MAX_UNNUMBERED + NUM_SLOTS) return FALSE;
            g->numberedUsed[numSlot] = TRUE;
            target = &g->items[g->nItems++];
        } else {
            if (g->nItems >= MAX_UNNUMBERED + NUM_SLOTS) return FALSE;
            target = &g->items[g->nItems++];
        }
    }
    wcsncpy(target->name, name, 95); target->name[95] = 0;
    wcsncpy(target->path, path, MAX_PATH - 1); target->path[MAX_PATH - 1] = 0;
    target->slot = numSlot;
    target->valid = PathIsValid(path);
    return TRUE;
}

// Разбор одной строки (уже декодированной в wchar_t, без terminator'ов):
// size=N | group=N=Имя | prog=N=Имя=Путь | prog=Имя=Путь.
// activeGroup: -1 = верхний уровень, 0..9 = индекс активной группы.
static void ParseOneLine(const wchar_t* line, int L, int* activeGroup);
// Финализация: пересчёт g_nGroups по фактически использованным слотам.
static void FinishLauncherParse(void);

// Разбор одной строки (уже декодированной в wchar_t, без terminator'ов):
// size=N | group=N=Имя | prog=N=Имя=Путь | prog=Имя=Путь.
// activeGroup: -1 = верхний уровень, 0..9 = индекс активной группы.
static void ParseOneLine(const wchar_t* line, int L, int* activeGroup) {
    if (L <= 0) return;
    int eq = -1;
    for (int k = 0; k < L; k++) if (line[k] == '=') { eq = k; break; }
    if (eq < 0) return;  // без = — не наша директива
    int keyLen = eq;
    wchar_t key[16];
    if (keyLen > 15) keyLen = 15;
    for (int k = 0; k < keyLen; k++) {
        wchar_t c = line[k];
        if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
        key[k] = c;
    }
    key[keyLen] = 0;
    int valStart = eq + 1;

    if (wcscmp(key, L"size") == 0) {
        int v = valStart;
        while (v < L && (line[v] == L' ' || line[v] == L'\t')) v++;
        int num = 0, hasNum = 0;
        while (v < L && line[v] >= L'0' && line[v] <= L'9') { num = num * 10 + (line[v] - L'0'); hasNum = 1; v++; }
        if (hasNum && num >= 1 && num <= 3) g_sizeLevel = num - 1;
        else g_sizeLevel = 1;  // отсутствие/вне 1..3 → средний
        return;
    }

    if (wcscmp(key, L"transparent") == 0) {
        // transparent=N (10..100): N = непрозрачность индикатора в %
        // (100 = полностью непрозрачно — по умолчанию, 10 = максимально
        //  прозрачно). Значение < 10 клампится к 10. Старые on/off
        // переводятся: on=50, off=100 (для совместимости).
        int v = valStart;
        while (v < L && (line[v] == L' ' || line[v] == L'\t')) v++;
        if (v >= L) return;
        wchar_t word[8] = { 0 };
        int wi = 0;
        while (v < L && line[v] != L' ' && line[v] != L'\t' && wi < 7) {
            wchar_t c = line[v];
            if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
            word[wi++] = c;
            v++;
        }
        word[wi] = 0;
        if (wcscmp(word, L"on") == 0)      g_transparentLevel = 50;
        else if (wcscmp(word, L"off") == 0) g_transparentLevel = 100;
        else {
            // Числовое значение (проценты 10..100)
            int num = 0, hasDigit = 0;
            for (int i = 0; word[i]; i++) {
                if (word[i] >= L'0' && word[i] <= L'9') { num = num * 10 + (word[i] - L'0'); hasDigit = 1; }
            }
            if (hasDigit) {
                if (num < 10) num = 10;
                if (num > 100) num = 100;
                g_transparentLevel = num;
            }
            // неизвестное значение — без изменений
        }
        return;
    }

    if (wcscmp(key, L"group") == 0) {
        // group=N=Имя → слот N, имя после второго =
        int eq2 = -1;
        for (int k = valStart; k < L; k++) if (line[k] == '=') { eq2 = k; break; }
        if (eq2 < 0) return;  // без имени — невалидная строка
        int slot = 0, hasSlot = 0;
        int s = valStart;
        while (s < eq2 && line[s] >= L'0' && line[s] <= L'9') { slot = slot * 10 + (line[s] - L'0'); hasSlot = 1; s++; }
        if (!hasSlot || slot < 0 || slot >= NUM_SLOTS) return;
        // group= внутри активной группы → новая группа верхнего уровня (вложенность нет)
        const wchar_t* gname = line + eq2 + 1;
        if (g_groups[slot].used) return;  // дубль слота — первая побеждает
        g_groups[slot].used = TRUE;
        g_groups[slot].slot = slot;
        g_groups[slot].nItems = 0;
        for (int x = 0; x < NUM_SLOTS; x++) g_groups[slot].numberedUsed[x] = FALSE;
        wcsncpy(g_groups[slot].name, gname, 95); g_groups[slot].name[95] = 0;
        *activeGroup = slot;  // последующие prog= относятся к этой группе
        return;
    }

    if (wcscmp(key, L"prog") == 0) {
        // prog=N=Имя=Путь (нумерованная: N 0..9) или prog=Имя=Путь (не нумерованная).
        // Нумерованная, когда первый символ после "prog=" — цифра И второй — "=".
        int numSlot = -1;
        int nameStart;
        if (valStart < L && line[valStart] >= L'0' && line[valStart] <= L'9' &&
            valStart + 1 < L && line[valStart + 1] == L'=') {
            numSlot = line[valStart] - L'0';
            nameStart = valStart + 2;  // после "N="
        } else {
            nameStart = valStart;      // сразу имя
        }
        // Теперь nameStart указывает на Имя (до следующего =).
        // Ищем разделитель Имя=Путь — ПЕРВЫЙ = после nameStart.
        int secondEq = -1;
        for (int k = nameStart; k < L; k++) if (line[k] == '=') { secondEq = k; break; }
        if (secondEq < 0) return;  // нет пути — невалидно
        const wchar_t* pname = line + nameStart;
        const wchar_t* ppath = line + secondEq + 1;
        // Название обязательно: пустое / только пробелы → строка игнорируется
        // (не попадает ни в отображение, ни в запуск).
        int nameLen = secondEq - nameStart;   // имя — от nameStart до разделителя '='
        int nameHas = 0;
        for (int k = 0; k < nameLen; k++) {
            if (line[nameStart + k] != L' ' && line[nameStart + k] != L'\t') { nameHas = 1; break; }
        }
        if (!nameHas) return;
        wchar_t nameBuf[96];
        int nc = nameLen < 95 ? nameLen : 94;
        wcsncpy(nameBuf, pname, nc); nameBuf[nc] = 0;
        LauncherAddProg(*activeGroup, numSlot, nameBuf, ppath);
        return;
    }
    // остальные директивы (# speed=, маркеры #N, speed=) — не наши; игнорируем.
}

// Финализация: пересчёт g_nGroups по фактически использованным слотам.
static void FinishLauncherParse(void) {
    g_nGroups = 0;
    for (int s = 0; s < NUM_SLOTS; s++) if (g_groups[s].used) g_nGroups++;
}

// Чтение директив size=, group=, prog= из pingres.txt.
// Файл перечитывается при каждом открытии окна списка.
// size=1|2|3 → g_sizeLevel 0/1/2 (вне диапазона — средний=1).
// group=N=Имя  — новая группа верхнего уровня (вложенность не поддерживается;
//   group= внутри активной группы трактуется как новая группа верхнего уровня).
// prog=N=Имя=Путь  — нумерованная запись (N 0..9);
// prog=Имя=Путь    — не нумерованная. Контекст — активная группа (до следующей
//   group= или конца). prog= до первой group= — верхний уровень.
void ReadLauncherConfig(void) {
    LauncherReset();

    wchar_t path[MAX_PATH];
    GetResFilePath(path, MAX_PATH);
    HANDLE h = CreateFileW(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        // файла нет — размер по умолчанию (средний), список пуст
        g_sizeLevel = 1;
        return;
    }
    static BYTE buf[65536];
    DWORD got = 0;
    if (!ReadFile(h, buf, sizeof(buf), &got, NULL)) { CloseHandle(h); g_sizeLevel = 1; return; }
    CloseHandle(h);
    if (got == 0) { g_sizeLevel = 1; return; }

    BYTE* p = buf;
    int len = got;
    int utf16 = 0;
    const wchar_t* wsrc = NULL;   // для UTF-16: указываем на исходный широкий текст
    int bomBytes = 0;            // сколько байтов BOM было пропущено
    if (len >= 2 && p[0] == 0xFF && p[1] == 0xFE)      { p += 2; utf16 = 1; wsrc = (const wchar_t*)p; bomBytes = 2; }
    else if (len >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) { p += 3; len -= 3; }
    else if (len >= 2 && p[1] == 0)                      { utf16 = 1; wsrc = (const wchar_t*)p; bomBytes = 0; }
    if (utf16) {
        // UTF-16LE: читаем строки напрямую как wchar_t (кириллица и ASCII — в порядке).
        // wsrc указывает на текст (для BOM-ветки — после 2-байтового BOM).
        const wchar_t* w = wsrc;
        int wl = (int)((got - bomBytes) / 2);
        int i2 = 0;
        int activeGroup2 = -1;
        while (i2 < wl) {
            int ls = i2;
            while (i2 < wl && w[i2] != L'\n') i2++;
            int le = i2;
            if (le > ls && w[le - 1] == L'\r') le--;
            i2++;  // skip terminator
            int q = ls;
            while (q < le && (w[q] == L' ' || w[q] == L'\t')) q++;
            if (q >= le || w[q] == L';') continue;
            ParseOneLine((const wchar_t*)w + q, le - q, &activeGroup2);
        }
        FinishLauncherParse();
        return;
    }
    // single-byte поток (ASCII / UTF-8 без BOM): декодируем каждую строку в wchar_t
    int i = 0;
    int activeGroup = -1;  // -1 = верхний уровень, 0..9 = индекс группы
    while (i < len) {
        int ls = i;
        while (i < len && p[i] != 10) i++;
        int le = i;
        if (le > ls && p[le - 1] == 13) le--;
        i++;  // skip line terminator
        // trim leading spaces/tabs
        int q = ls;
        while (q < le && (p[q] == ' ' || p[q] == 9)) q++;
        if (q >= le || p[q] == ';') continue;  // пустая/комментарий

        // Декодируем строку в wchar_t (UTF-8 → wide; ASCII — байт:байт).
        wchar_t wline[256];
        int wn = 0;
        int wi = q;
        while (wi < le && wn < 255) {
            unsigned char c = p[wi];
            if (c < 0x80) {
                wline[wn++] = (wchar_t)c; wi++;
            } else if ((c & 0xE0) == 0xC0) {
                if (wi + 1 < le) {
                    wchar_t ch = (wchar_t)(((c & 0x1F) << 6) | (p[wi+1] & 0x3F));
                    wline[wn++] = ch; wi += 2;
                } else { wi = le; }
            } else if ((c & 0xF0) == 0xE0) {
                if (wi + 2 < le) {
                    wchar_t ch = (wchar_t)(((c & 0x0F) << 12) | ((p[wi+1] & 0x3F) << 6) | (p[wi+2] & 0x3F));
                    wline[wn++] = ch; wi += 3;
                } else { wi = le; }
            } else { wi++; }  // неизвестный байт — пропускаем
        }
        wline[wn] = 0;
        if (wn == 0) continue;
        ParseOneLine(wline, wn, &activeGroup);
    }
    FinishLauncherParse();
}

// ============================================================
//  ОКНО СПИСКА ПРОГРАММ (ЛАУНЧЕР): СТРОКИ ВИДА И ДЕЙСТВИЯ
// ============================================================
// Описатель строки текущего вида. Типы:
//   ROW_ROOT_GROUP — группа верхнего уровня (раскрытие)
//   ROW_ROOT_PROG  — программа верхнего уровня
//   ROW_GRP_PROG   — программа внутри открытой группы
typedef enum {
    ROW_ROOT_GROUP = 0,
    ROW_ROOT_PROG,
    ROW_GRP_PROG
} ListRowKind;

struct ListRow {
    ListRowKind kind;
    int slot;          // для нумерованных: 0..9; иначе -1
    BOOL valid;        // активность (валидность/непустота)
    int groupIndex;    // для ROW_ROOT_GROUP: индекс в g_groups (=слот)
    const wchar_t* name;
    const wchar_t* path;
};

// Число видимых строк в текущем виде (кроме хлебных крошек).
int ListNumVisibleRows(void) {
    if (g_listLevel == 0) {
        int n = 0;
        for (int s = 0; s < NUM_SLOTS; s++) if (g_groups[s].used) n++; // группы
        n += g_nRootProgs;                                              // программы корня
        return n;
    }
    int gi = g_listLevel - 1;
    if (gi < 0 || gi >= NUM_SLOTS || !g_groups[gi].used) return 0;
    return g_groups[gi].nItems;
}

// Заполнить строку idx текущего вида (0-based). Возвращает FALSE, если строки нет.
static BOOL ListGetRow(int idx, struct ListRow* out) {
    if (g_listLevel == 0) {
        // Порядок: сначала программы корня (в порядке объявления), затем группы
        // (по слоту). Группа "съедает" порядок: программы идут сначала.
        if (idx < g_nRootProgs) {
            struct ProgEntry* pe = &g_rootProgs[idx];
            out->kind = ROW_ROOT_PROG;
            out->slot = pe->slot;
            out->valid = pe->valid;
            out->groupIndex = -1;
            out->name = pe->name;
            out->path = pe->path;
            return TRUE;
        }
        idx -= g_nRootProgs;
        // теперь идём по группам по слоту
        int seen = 0;
        for (int s = 0; s < NUM_SLOTS; s++) {
            if (!g_groups[s].used) continue;
            if (idx == seen) {
                struct GroupEntry* g = &g_groups[s];
                int cnt = g->nItems;
                // группа активна только если не пуста
                out->kind = ROW_ROOT_GROUP;
                out->slot = s;
                out->valid = (cnt > 0);
                out->groupIndex = s;
                out->name = g->name;
                out->path = NULL;
                return TRUE;
            }
            seen++;
        }
        return FALSE;
    } else {
        int gi = g_listLevel - 1;
        if (gi < 0 || gi >= NUM_SLOTS || !g_groups[gi].used) return FALSE;
        if (idx < 0 || idx >= g_groups[gi].nItems) return FALSE;
        struct ProgEntry* pe = &g_groups[gi].items[idx];
        out->kind = ROW_GRP_PROG;
        out->slot = pe->slot;
        out->valid = pe->valid;
        out->groupIndex = gi;
        out->name = pe->name;
        out->path = pe->path;
        return TRUE;
    }
}

// Запустить программу (валидностью уже проверено вызывающим) и закрыть окно.
void ListPerformLaunch(int row) {
    struct ListRow r;
    if (!ListGetRow(row, &r)) return;
    if (r.kind == ROW_ROOT_GROUP) {  // группа — навигация, не запуск
        ListOpenGroupBySlot(r.groupIndex);
        return;
    }
    if (!r.valid || r.path == NULL || r.path[0] == 0) return;
    if (GetFileAttributesW(r.path) == INVALID_FILE_ATTRIBUTES) return;
    // Запуск без ожидания; окно закрываем после
    ShellExecuteW(NULL, L"open", r.path, NULL, NULL, SW_SHOWNORMAL);
    ListCloseWindow();
}

// Открыть группу по её слоту (g_listLevel = слот+1). Пустые — не открываются.
void ListOpenGroupBySlot(int slot) {
    if (slot < 0 || slot >= NUM_SLOTS || !g_groups[slot].used) return;
    if (g_groups[slot].nItems == 0) return; // пустая группа — не раскрываем
    g_listLevel = slot + 1;
    g_listHover = -1;
    if (g_hwndList) {
        UpdateListLayeredWindow();
    }
}


// Закрыть окно списка (независимо от уровня).
void ListCloseWindow(void) {
    g_listOpen = FALSE;
    g_listLevel = 0;
    g_listHover = -1;
    g_listRmbDown = FALSE;   // не оставлять расширенный режим «в наследство» следующему открытию
    if (g_hwndList) ShowWindow(g_hwndList, SW_HIDE);
}


// Открыть/закрыть окно списка. При открытии: перечитать файл, если открытая
// группа исчезла — возврат на корень. Скрыть попап/помощь (одна зона).
void ToggleListWindow(HWND hwndMain) {
    if (!g_hwndList) return;
    if (g_listOpen) {
        ListCloseWindow();
        // если ЛКМ удержана (drag) — вернуть попап
        if (g_isDragging && g_hwndPopup) {
            UpdatePopupLayeredWindow();
            ShowWindow(g_hwndPopup, SW_SHOWNOACTIVATE);
        }
        return;
    }
    // открытие
    int oldSizeLevel = g_sizeLevel;
    int oldTransparent = g_transparentLevel;
    ReadLauncherConfig();  // перечитывание + применение size= и transparent=
    if (g_sizeLevel != oldSizeLevel) {
        ClampPositionToMonitor(&g_posX, &g_posY, g_sizes[g_sizeLevel]);
    }
    if (g_sizeLevel != oldSizeLevel || g_transparentLevel != oldTransparent) {
        if (g_hwndMain) UpdateMainLayeredWindow();
    }
    // если открытая группа исчезла после перечитывания — корень
    if (g_listLevel > 0) {
        int gi = g_listLevel - 1;
        if (gi >= NUM_SLOTS || !g_groups[gi].used || g_groups[gi].nItems == 0)
            g_listLevel = 0;
    }
    g_listHover = -1;
    g_listRmbDown = FALSE;
    g_listOpen = TRUE;
    // одна зона справа: скрываем попап и помощь
    if (g_hwndPopup) ShowWindow(g_hwndPopup, SW_HIDE);
    if (g_hwndHelp)  ShowWindow(g_hwndHelp, SW_HIDE);
    UpdateListLayeredWindow();
    ShowWindow(g_hwndList, SW_SHOWNOACTIVATE);
    // окно списка должно принимать клавиатуру — активизируем его
    SetFocus(g_hwndList);
    SetForegroundWindow(g_hwndList);
}

// Отрисовка окна списка программ: чёрный фон со скруглёнными углами,
// шапка с именем текущей группы (только внутри группы; на корне её нет),
// строки (цифры/▸ жёлтые, имена белые, невалидные — серые), hover — красный
// текст (без инверсии фона). Ширина под самую длинную строку, высота под
// число строк (в группе +1 на шапку).
void UpdateListLayeredWindow(void) {
    if (!g_hwndList || !g_hFontNormal) return;

    // --- DPI ---
    UINT dpi = 96;
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
        PFN_GetDpiForWindow pGetDpi = (PFN_GetDpiForWindow)GetProcAddress(hUser, "GetDpiForWindow");
        if (pGetDpi && g_hwndMain) dpi = pGetDpi(g_hwndMain);
    }

    const int PADX96 = 14;    // отступ слева/справа
    const int PADY96 = 12;    // отступ сверху/снизу
    const int LINE96 = 24;    // межстрочный шаг (чуть больше попапа — читабельность списка)
    const int MINW96 = 240;
    int lineH = MulDiv(LINE96, dpi, 96);
    int padX = MulDiv(PADX96, dpi, 96);
    int padY = MulDiv(PADY96, dpi, 96);

    // --- Хлебные крошки ---
    // Строка крошек рисуется только ВНУТРИ группы и содержит ТОЛЬКО имя группы
    // (без «Корень» — избыточно и занимает место). На корне строки нет вовсе.
    // Клик по имени группы в крошках — возврат на корень (вместо клика по «Корень»);
    // также ESC/Backspace.
    int gi = (g_listLevel > 0) ? g_listLevel - 1 : -1;
    const wchar_t* groupName = (gi >= 0 && gi < NUM_SLOTS && g_groups[gi].used)
                               ? g_groups[gi].name : NULL;
    // строка крошек: только имя группы (NULL на корне → строки нет)
    wchar_t crumbs[200];
    if (groupName) swprintf(crumbs, 200, L"%ls", groupName);
    else           crumbs[0] = 0;
    int crumbRows = groupName ? 1 : 0;  // число занятых строк крошек

    int nRows = ListNumVisibleRows();
    // общее число рисуемых строк: [крошки (только в группе)] + nRows элементов
    // (если nRows==0 — заглушка "Нет программ"; она учитывается в nRows==0 → 1 строка)
    int bodyLines = (nRows > 0) ? nRows : 1;

    // Расширенный режим: строка с полным путём показывается ТОЛЬКО при ПКМ,
    // когда выделенная (красная) строка — программа. Наведение — компактно.
    int hoverPathRows = 0;
    if (g_listRmbDown && g_listHover >= 0 && g_listHover < nRows) {
        struct ListRow hr;
        if (ListGetRow(g_listHover, &hr) &&
            hr.valid && hr.path && hr.path[0] &&
            hr.kind != ROW_ROOT_GROUP)
            hoverPathRows = 1;
    }
    int h = padY * 2 + crumbRows * lineH + bodyLines * lineH + hoverPathRows * lineH;

    // --- Ширина: крошки (только в группе) + самая длинная строка элемента ---
    HDC hdcMeasure = GetDC(NULL);
    SelectObject(hdcMeasure, g_hFontNormal);
    int textW = 0;
    if (crumbRows > 0) {
        SIZE szCrumbs; GetTextExtentPoint32W(hdcMeasure, crumbs, (int)wcslen(crumbs), &szCrumbs);
        textW = szCrumbs.cx;
    }
    struct ListRow lr;
    for (int r = 0; r < nRows; r++) {
        if (!ListGetRow(r, &lr)) continue;
        wchar_t line[160];
        if (lr.kind == ROW_ROOT_GROUP) {
            swprintf(line, 160, L"%d  %ls  ▸", lr.slot, lr.name);
        } else if (lr.slot >= 0) {
            swprintf(line, 160, L"%d  %ls", lr.slot, lr.name);
        } else {
            wcscpy(line, lr.name);
        }
        SIZE sz; GetTextExtentPoint32W(hdcMeasure, line, (int)wcslen(line), &sz);
        if (sz.cx > textW) textW = sz.cx;
    }
    if (nRows == 0) {
        SIZE sz; GetTextExtentPoint32W(hdcMeasure, L"Нет программ", 12, &sz);
        if (sz.cx > textW) textW = sz.cx;
    }
    // При ПКМ ширина учитывает и полный путь выделенной строки (расширенный режим)
    if (g_listRmbDown && g_listHover >= 0 && g_listHover < nRows) {
        struct ListRow hr;
        if (ListGetRow(g_listHover, &hr) &&
            hr.valid && hr.path && hr.path[0] &&
            hr.kind != ROW_ROOT_GROUP) {
            int pathLen = (int)wcslen(hr.path);
            int maxChars = 300;
            if (pathLen > maxChars) pathLen = maxChars;
            SIZE szPath; GetTextExtentPoint32W(hdcMeasure, hr.path, pathLen, &szPath);
            if (szPath.cx > textW) textW = szPath.cx;
        }
    }
    ReleaseDC(NULL, hdcMeasure);

    int w = textW + padX * 2;
    int minW = MulDiv(MINW96, dpi, 96);
    if (w < minW) w = minW;

    // --- Буфер + фон ---
    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    int nSavedDC = SaveDC(hdcMem);
    BITMAPINFO bmi; ZeroMemory(&bmi, sizeof(BITMAPINFO));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* pvBits = NULL;
    HBITMAP hbmpMem = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, &pvBits, NULL, 0);
    SelectObject(hdcMem, hbmpMem);
    FillRoundedBackground((DWORD*)pvBits, w, h, MulDiv(8, dpi, 96));

    SetBkMode(hdcMem, TRANSPARENT);
    SelectObject(hdcMem, g_hFontNormal);

    int top = padY;
    // --- Хлебные крошки: только имя группы (в группе); на корне строки нет ---
    if (crumbRows > 0) {
        RECT rc = { padX, top, w - padX, top + lineH };
        SetTextColor(hdcMem, RGB(255, 255, 255));
        DrawTextW(hdcMem, groupName, -1, &rc, DT_NOCLIP | DT_LEFT);
        top += lineH;
    }

    // --- Строки элементов ---
    // Наведение: текст красным (без инверсии фона).
    struct ListRow pathRow = { 0 }; // для расширенной строки с путём
    if (g_listRmbDown && g_listHover >= 0 && g_listHover < nRows) {
        if (ListGetRow(g_listHover, &pathRow) &&
            pathRow.valid && pathRow.path && pathRow.path[0] &&
            pathRow.kind != ROW_ROOT_GROUP)
            ; // pathRow заполнен
        else
            pathRow.path = NULL; // не показываем
    }

    for (int r = 0; r < nRows; r++) {
        if (!ListGetRow(r, &lr)) continue;
        BOOL isHover = (r == g_listHover);
        // Цвет текста: hover → красный; валидная → белая; невалидная → серая
        DWORD textColor;
        if (isHover)
            textColor = RGB(255, 60, 60);   // красный
        else if (lr.valid)
            textColor = RGB(255, 255, 255); // белый
        else
            textColor = RGB(120, 120, 120); // серый
        // Цвет акцента (цифры и ▸): hover → красный; иначе → жёлтый
        DWORD accentColor = isHover ? RGB(255, 60, 60) : RGB(255, 220, 0);

        if (lr.kind == ROW_ROOT_GROUP) {
            // <цифра>  <Имя>  ▸
            wchar_t num[8]; swprintf(num, 8, L"%d", lr.slot);
            wchar_t arrow[4] = L"  ▸";
            SetTextColor(hdcMem, accentColor);
            RECT rcNum = { padX, top, w - padX, top + lineH };
            DrawTextW(hdcMem, num, -1, &rcNum, DT_NOCLIP | DT_LEFT);
            SIZE szNum, szArrow;
            GetTextExtentPoint32W(hdcMem, num, (int)wcslen(num), &szNum);
            GetTextExtentPoint32W(hdcMem, arrow, 4, &szArrow);
            int xName = padX + szNum.cx + MulDiv(8, dpi, 96);
            RECT rcName = { xName, top, w - padX, top + lineH };
            SetTextColor(hdcMem, textColor);
            DrawTextW(hdcMem, lr.name, -1, &rcName, DT_NOCLIP | DT_LEFT);
            int xArrow = w - padX - szArrow.cx;
            RECT rcArrow = { xArrow, top, w - padX, top + lineH };
            SetTextColor(hdcMem, accentColor);
            DrawTextW(hdcMem, arrow, -1, &rcArrow, DT_NOCLIP | DT_LEFT);
        } else if (lr.slot >= 0) {
            // <цифра>  <Имя>
            wchar_t num[8]; swprintf(num, 8, L"%d", lr.slot);
            SetTextColor(hdcMem, accentColor);
            RECT rcNum = { padX, top, w - padX, top + lineH };
            DrawTextW(hdcMem, num, -1, &rcNum, DT_NOCLIP | DT_LEFT);
            SIZE szNum; GetTextExtentPoint32W(hdcMem, num, (int)wcslen(num), &szNum);
            int xName = padX + szNum.cx + MulDiv(8, dpi, 96);
            RECT rcName = { xName, top, w - padX, top + lineH };
            SetTextColor(hdcMem, textColor);
            DrawTextW(hdcMem, lr.name, -1, &rcName, DT_NOCLIP | DT_LEFT);
        } else {
            // <Имя>
            RECT rcName = { padX, top, w - padX, top + lineH };
            SetTextColor(hdcMem, textColor);
            DrawTextW(hdcMem, lr.name, -1, &rcName, DT_NOCLIP | DT_LEFT);
        }
        top += lineH;

        // Расширенная строка: путь выделенного элемента (сразу после красной строки)
        if (isHover && pathRow.path) {
            int pathLen = (int)wcslen(pathRow.path);
            int maxChars = 300;
            if (pathLen > maxChars) pathLen = maxChars;
            wchar_t pathStr[320];
            wcsncpy(pathStr, pathRow.path, 300);
            pathStr[300] = 0;
            if (pathLen < 300) pathStr[pathLen] = 0;
            else pathStr[300] = '.'; // эллипсис в конце
            RECT rcPath = { padX, top, w - padX, top + lineH };
            SetTextColor(hdcMem, RGB(150, 150, 150)); // серый
            DrawTextW(hdcMem, pathStr, -1, &rcPath, DT_NOCLIP | DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            top += lineH;
        }
    }

    // --- Заглушка ---
    if (nRows == 0) {
        RECT rcEmpty = { padX, top, w - padX, top + lineH };
        SetTextColor(hdcMem, RGB(120,120,120));
        DrawTextW(hdcMem, L"Нет программ", -1, &rcEmpty, DT_NOCLIP | DT_LEFT);
    }

    // --- Корректируем альфа-канал для букв/инверсии ---
    DWORD* pixels = (DWORD*)pvBits;
    for (int i = 0; i < w * h; i++) {
        DWORD p = pixels[i];
        if ((p & 0xFF000000) == 0 && (p & 0x00FFFFFF) != 0) pixels[i] |= (255u << 24);
    }

    // --- Позиционирование рядом с индикатором (справа, выравнивание по центру) ---
    // anchorH — высота с резервом под расширенную строку пути. Верх окна не
    // зависит от hover/ПКМ: иначе показ строки пути сдвигал окно по вертикали,
    // курсор попадал на соседнюю строку и запускался цикл мерцания.
    int mainSize = g_sizes[g_sizeLevel];
    int margin = MulDiv(8, dpi, 96);
    int baseH = h - hoverPathRows * lineH;
    int anchorH = baseH + lineH;
    int listX = g_posX + mainSize + margin;
    int listY = g_posY + (mainSize - baseH) / 2;
    HMONITOR hMonitor = MonitorFromWindow(g_hwndMain, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(MONITORINFO) };
    if (GetMonitorInfoW(hMonitor, &mi)) {
        if (listX + w > mi.rcWork.right) listX = g_posX - w - margin;
        if (listX < mi.rcWork.left) listX = mi.rcWork.left;
        if (listY < mi.rcWork.top) listY = mi.rcWork.top;
        if (listY + anchorH > mi.rcWork.bottom) listY = mi.rcWork.bottom - anchorH;
    }

    POINT ptSrc = { 0, 0 }, ptDst = { listX, listY };
    SIZE sizeWindow = { w, h };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_hwndList, hdcScreen, &ptDst, &sizeWindow,
                        hdcMem, &ptSrc, 0, &blend, ULW_ALPHA);

    RestoreDC(hdcMem, nSavedDC);
    DeleteObject(hbmpMem);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
}

// Определить индекс строки списка по вертикальной координате внутри окна.
// Учитывает текущую раскладку: при ПКМ над валидной программой под ней
// показывается строка пути, которая сдвигает нижележащие строки на lineH.
// Курсор на строке пути относится к той же строке программы — без этого
// hover перескакивал на соседнюю строку, окно меняло высоту и мерцало.
int ListHitRow(int relY) {
    UINT dpi = 96;
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
        PFN_GetDpiForWindow pGetDpi = (PFN_GetDpiForWindow)GetProcAddress(hUser, "GetDpiForWindow");
        if (pGetDpi && g_hwndMain) dpi = pGetDpi(g_hwndMain);
    }
    int lineH = MulDiv(24, dpi, 96);
    int padY = MulDiv(12, dpi, 96);
    int crumbRows = (g_listLevel > 0) ? 1 : 0;
    int nRows = ListNumVisibleRows();
    if (nRows <= 0) return -1;
    int elemTop = padY + crumbRows * lineH;
    if (relY < elemTop) return -1;
    int y = relY - elemTop;

    int pathRow = -1;
    if (g_listRmbDown && g_listHover >= 0 && g_listHover < nRows) {
        struct ListRow hr;
        if (ListGetRow(g_listHover, &hr) &&
            hr.valid && hr.path && hr.path[0] &&
            hr.kind != ROW_ROOT_GROUP)
            pathRow = g_listHover;
    }
    int idx;
    if (pathRow >= 0) {
        int pathTop = (pathRow + 1) * lineH;
        if (y >= pathTop && y < pathTop + lineH)
            return pathRow;                       // строка пути — тот же hover
        if (y >= pathTop + lineH) idx = (y - lineH) / lineH;
        else idx = y / lineH;
    } else {
        idx = y / lineH;
    }
    if (idx < 0 || idx >= nRows) return -1;
    return idx;
}

// Обработчик окна списка: наведение, клик по строке/крошкам, клавиши 0-9/
// ESC/Backspace. Окно принимает фокус (не click-through).
LRESULT CALLBACK ListWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTCLIENT;  // окно списка всегда принимает клики (не click-through)
        case WM_MOUSEMOVE: {
            POINT pt; GetCursorPos(&pt);
            RECT rc; GetWindowRect(hwnd, &rc);
            int relX = pt.x - rc.left;
            int relY = pt.y - rc.top;
            // Отпускание ПКМ могло потеряться (курсор ушёл из окна списка) —
            // сверяемся с реальным состоянием кнопки, чтобы расширенный режим
            // со строкой пути не «залипал» и не вызывал мерцание.
            BOOL rmbChanged = FALSE;
            if (g_listRmbDown && (GetAsyncKeyState(VK_RBUTTON) & 0x8000) == 0) {
                g_listRmbDown = FALSE;
                rmbChanged = TRUE;
            }
            int newHover = -1;
            if (relX >= 0 && relX <= (rc.right - rc.left))
                newHover = ListHitRow(relY);
            if (newHover != g_listHover || rmbChanged) {
                g_listHover = newHover;
                UpdateListLayeredWindow();
            }
            return 0;
        }
        case WM_RBUTTONDOWN: {
            // ПКМ по красной строке — расширенный режим (путь в том же окне списка).
            g_listRmbDown = TRUE;
            if (g_listHover >= 0) UpdateListLayeredWindow();
            return 0;
        }
        case WM_RBUTTONUP: {
            // Отпустили ПКМ — обратно компактно.
            g_listRmbDown = FALSE;
            UpdateListLayeredWindow();
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt; GetCursorPos(&pt);
            RECT rc; GetWindowRect(hwnd, &rc);
            int relY = pt.y - rc.top;
            UINT dpi = 96;
            HMODULE hUser = GetModuleHandleW(L"user32.dll");
            if (hUser) {
                typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
                PFN_GetDpiForWindow pGetDpi = (PFN_GetDpiForWindow)GetProcAddress(hUser, "GetDpiForWindow");
                if (pGetDpi && g_hwndMain) dpi = pGetDpi(g_hwndMain);
            }
            int lineH = MulDiv(24, dpi, 96);
            int padY = MulDiv(12, dpi, 96);
            int crumbRows = (g_listLevel > 0) ? 1 : 0;
            // Клик по имени группы в крошках (только в группе) → возврат на корень.
            int crumbTop = padY;
            if (crumbRows > 0 && relY >= crumbTop && relY < crumbTop + lineH) {
                g_listLevel = 0; g_listHover = -1;
                UpdateListLayeredWindow();
                return 0;
            }
            // Клик по строке элемента (раскладка учитывает строку пути при ПКМ).
            int idx = ListHitRow(relY);
            if (idx >= 0) {
                struct ListRow r;
                if (ListGetRow(idx, &r)) {
                    if (r.kind == ROW_ROOT_GROUP) {
                        if (r.valid) ListOpenGroupBySlot(r.groupIndex);
                        // пустая группа — клик ничего не делает
                    } else if (r.valid && r.path && r.path[0]) {
                        ListPerformLaunch(idx);
                    }
                    // невалидная — ничего не происходит
                }
            }
            return 0;
        }
        case WM_KEYDOWN: {
            int key = -1;
            if (wp >= VK_0 && wp <= VK_9) key = (int)(wp - L'0');
            else if (wp >= VK_NUMPAD0 && wp <= VK_NUMPAD9) key = (int)(wp - VK_NUMPAD0);

            if (key >= 0) {
                // Горячая клавиша 0-9: текущий уровень.
                struct ListRow r;
                // ищем строку с этим слотом на текущем уровне
                int nRows = ListNumVisibleRows();
                int hit = -1;
                for (int rix = 0; rix < nRows; rix++) {
                    if (ListGetRow(rix, &r) && r.slot == key) { hit = rix; break; }
                }
                if (hit >= 0) {
                    struct ListRow rr; ListGetRow(hit, &rr);
                    if (rr.kind == ROW_ROOT_GROUP) {
                        if (rr.valid) ListOpenGroupBySlot(rr.groupIndex);
                    } else if (rr.valid) {
                        ListPerformLaunch(hit);
                    }
                }
                return 0;
            }
            if (wp == VK_ESCAPE) {
                if (g_listLevel > 0) { g_listLevel = 0; g_listHover = -1; UpdateListLayeredWindow(); }
                else if (g_hwndMain) PostMessageW(g_hwndMain, WM_TOGGLE_LIST, 0, 0);
                return 0;
            }
            if (wp == VK_BACK) {
                if (g_listLevel > 0) { g_listLevel = 0; g_listHover = -1; UpdateListLayeredWindow(); }
                return 0;
            }
            return 0;
        }
        case WM_ACTIVATE:
            // при деактивации (запущенная программа украла фокус) — если окно всё
            // ещё открыто и пользователь не запустил из него, просто остаёмся;
            // закрытие только явное (ESC/ПКМ/запуск).
            return 0;
        case WM_MOUSELEAVE:
            if (g_listHover != -1) { g_listHover = -1; UpdateListLayeredWindow(); }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Зафиксировать исходное (родное) разрешение и имя устройства монитора.
// Вызывается один раз при старте, ДО любой смены разрешения.
void CaptureNativeMode(void) {
    if (g_resDevice[0] != 0) return;
    HMONITOR hm = MonitorFromWindow(g_hwndMain, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW mi;
    mi.cbSize = sizeof(MONITORINFOEXW);
    if (!GetMonitorInfoW(hm, (LPMONITORINFO)&mi)) return;
    g_nativeMode.dmSize = sizeof(g_nativeMode);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &g_nativeMode)) {
        wcsncpy(g_resDevice, mi.szDevice, sizeof(g_resDevice) / sizeof(g_resDevice[0]) - 1);
        g_resDevice[sizeof(g_resDevice) / sizeof(g_resDevice[0]) - 1] = 0;
    }
}

// Записать широкую строку в файл в UTF-8. Кириллица берётся из wide-литерала
// L"...", что не зависит от execution-кодировки компилятора (узкие литералы в
// этом UNICODE-проекте кодят кириллицу в '?' — отсюда битая шапка).
static void WriteUtf8Line(FILE* f, const wchar_t* s) {
    int n = (int)wcslen(s);
    // cch = длина БЕЗ завершающего NUL: иначе WideCharToMultiByte кодирует
    // и сам NUL (байт 0x00) и fwrite положит его в файл - лишний символ
    // перед строкой маркера. Кириллица из wide-литерала (см. комментарий выше).
    int need = WideCharToMultiByte(CP_UTF8, 0, s, n, NULL, 0, NULL, NULL);
    if (need <= 0) return;
    static char buf[2048];
    int w = WideCharToMultiByte(CP_UTF8, 0, s, n, buf, need, NULL, NULL);
    if (w > 0) fwrite(buf, 1, w, f);
}

// Миграция со старой версии: если рядом с exe остался конфиг под старым
// именем PingWWW.txt — перенести его в pingres.txt (сохраняя пользовательские
// маркеры). Если новый файл уже существует, старый переименовывается в .bak,
// чтобы данные не потерялись.
static void MigrateLegacyResFile(void) {
    wchar_t oldPath[MAX_PATH], newPath[MAX_PATH];
    wchar_t exe[MAX_PATH] = { 0 };
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (slash && slash != exe) *slash = 0;
    swprintf(oldPath, MAX_PATH, L"%ls\\PingWWW.txt", exe);
    swprintf(newPath, MAX_PATH, L"%ls\\pingres.txt", exe);
    if (GetFileAttributesW(oldPath) == INVALID_FILE_ATTRIBUTES) return;
    if (GetFileAttributesW(newPath) != INVALID_FILE_ATTRIBUTES) {
        wchar_t bak[MAX_PATH];
        swprintf(bak, MAX_PATH, L"%ls.bak", oldPath);
        MoveFileW(oldPath, bak);
    } else {
        MoveFileW(oldPath, newPath);
    }
}

// Первый запуск: файла нет или он пуст — сгенерировать полный список
// доступных режимов (дедупликация по WxHxHz, сортировка по убыванию пикселей)
void EnsureResFile(void) {
    MigrateLegacyResFile();
    wchar_t path[MAX_PATH];
    GetResFilePath(path, MAX_PATH);
    HANDLE h = CreateFileW(path, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz = { 0 };
        GetFileSizeEx(h, &sz);
        CloseHandle(h);
        if (sz.QuadPart > 0) return;     // пользовательский файл не трогаем
    }
    if (g_resDevice[0] == 0) return;

    DEVMODEW uniq[256];
    int n = 0;
    DEVMODEW dm = { 0 };
    for (DWORD i = 0; EnumDisplaySettingsW(g_resDevice, i, &dm); i++) {
        int dup = 0;
        for (int j = 0; j < n; j++) {
            if (uniq[j].dmPelsWidth == dm.dmPelsWidth &&
                uniq[j].dmPelsHeight == dm.dmPelsHeight &&
                uniq[j].dmDisplayFrequency == dm.dmDisplayFrequency) { dup = 1; break; }
        }
        if (!dup && n < 256) uniq[n++] = dm;
    }
    // Сортировка: по убыванию пикселей, при равенстве — по убыванию частоты
    for (int a = 0; a < n; a++) {
        for (int b = a + 1; b < n; b++) {
            unsigned long pa = (unsigned long)uniq[a].dmPelsWidth * uniq[a].dmPelsHeight;
            unsigned long pb = (unsigned long)uniq[b].dmPelsWidth * uniq[b].dmPelsHeight;
            if (pb > pa ||
                (pb == pa && uniq[b].dmDisplayFrequency > uniq[a].dmDisplayFrequency)) {
                DEVMODEW t = uniq[a]; uniq[a] = uniq[b]; uniq[b] = t;
            }
        }
    }

    // Пишем в UTF-8 (с BOM): кириллица идёт через широкие L-литералы +
    // WideCharToMultiByte, поэтому не зависит от execution-кодировки.
    // Парсер GetKeyModes понимает UTF-8 с BOM (и UTF-16, ANSI).
    FILE* f = _wfopen(path, L"w");
    if (!f) return;
    static const unsigned char utf8bom[3] = { 0xEF, 0xBB, 0xBF };
    fwrite(utf8bom, 1, 3, f);
    WriteUtf8Line(f, L"; pingres.txt — список разрешений для pingres.exe\n");
    WriteUtf8Line(f, L"; Клавиши 1..9 и 0 (при зажатой ЛКМ на индикаторе) привязаны к маркерам #N строк этого файла.\n");
    WriteUtf8Line(f, L"; Alt+Esc (в любой момент) — вернуться к исходному разрешению, зафиксированному при старте программы.\n");
    WriteUtf8Line(f, L"; ЛКМ+H (регистр не важен) — окно помощи (программа, автор, лицензия); клик по окну — закрыть.\n");
    WriteUtf8Line(f, L"; ЛКМ+E (регистр не важен) — открыть этот файл для редактирования.\n");
    WriteUtf8Line(f, L"; 2×ЛКМ по индикатору — компактное закреплённое окно IP/Up/Tr.\n");
    WriteUtf8Line(f, L"; При выходе из программы исходное разрешение восстанавливается автоматически.\n");
    WriteUtf8Line(f, L"; Формат строки: #N WxH  или  #N WxH@Hz (частота опционально). Строки без маркера #N не используются.\n");
    WriteUtf8Line(f, L"; Несколько строк с одним маркером — циклическое переключение при повторных нажатиях клавиши.\n");
    WriteUtf8Line(f, L"; Файл перечитывается при каждом нажатии — правки применяются без перезапуска.\n");
    WriteUtf8Line(f, L"; По умолчанию маркер #1 стоит на текущем разрешении (первая строка списка).\n");
    WriteUtf8Line(f, L"; Опция строки скорости в попапе: # speed=on (показано) или # speed=off (скрыто); по умолчанию выключено.\n");
    WriteUtf8Line(f, L"; Локальный IPv4-адрес первого сетевого адаптера показывается серой строкой IP: x.x.x.x в попапе.\n");
    WriteUtf8Line(f, L"; --- Лаунчер: окно списка программ открывается одиночным кликом ПКМ по индикатору.\n");
    WriteUtf8Line(f, L"; size=1|2|3 — размер круглого индикатора (1 малый, 2 средний (по умолчанию), 3 большой).\n");
    WriteUtf8Line(f, L";   Отсутствие/вне 1..3 — средний. Применяется сразу при перечитывании файла.\n");
    WriteUtf8Line(f, L"; transparent=N — непрозрачность индикатора в % (10..100, по умолчанию 100 = непрозрачно; <10 → 10).\n");
    WriteUtf8Line(f, L";   Совместимость: transparent=on/off (on=50, off=100).\n");
    WriteUtf8Line(f, L"; group=N=Имя — группа (слот N 0..9). Последующие prog= относятся к ней до следующей group=.\n");
    WriteUtf8Line(f, L"; prog=N=Имя=Путь — нумерованная запись (запуск кликом или клавишей N). Имя обязательно.\n");
    WriteUtf8Line(f, L"; prog=Имя=Путь — не нумерованная запись (только клик). Имя обязательно. Вложенность групп — нет (1 уровень).\n");
    WriteUtf8Line(f, L"; В списке отображаются только номер (если назначен) и имя; путь не виден (используется для запуска).\n");
    WriteUtf8Line(f, L"; Запись без имени игнорируется (не отображается и не запускается).\n");
    WriteUtf8Line(f, L"; Невалидные пути / пустые группы — строка серая, неактивна. Нумерованных слотов: 0..9 на каждом уровне.\n");
    WriteUtf8Line(f, L"; Примеры (замените на свои программы; невалидные пути автоматически серые):\n");
    WriteUtf8Line(f, L";   group=0=Мои инструменты\n");
    WriteUtf8Line(f, L";   prog=0=Блокнот=C:\\Windows\\System32\\notepad.exe\n");
    WriteUtf8Line(f, L";   prog=1=Калькулятор=C:\\Windows\\System32\\calc.exe\n");
    WriteUtf8Line(f, L";   prog=Проводник=C:\\Windows\\explorer.exe\n");
    WriteUtf8Line(f, L"\n");
    fprintf(f, "# speed=off\n");
    fprintf(f, "size=2\n");
    fprintf(f, "transparent=100\n");
    WriteUtf8Line(f, L"\n");
    // Стартовые группы (без комментариев) — пользователь редактирует/удаляет их.
    WriteUtf8Line(f, L"; --- Лаунчер (измените, удалите или впишите свои программы): ---\n");
    WriteUtf8Line(f, L"group=0=Системные\n");
    WriteUtf8Line(f, L"prog=0=Блокнот=C:\\Windows\\System32\\notepad.exe\n");
    WriteUtf8Line(f, L"prog=1=Калькулятор=C:\\Windows\\System32\\calc.exe\n");
    WriteUtf8Line(f, L"prog=2=Проводник=C:\\Windows\\explorer.exe\n");
    WriteUtf8Line(f, L"\n");
    WriteUtf8Line(f, L"; --- Лаунчер (удалите или впишите свои программы): ---\n");
    WriteUtf8Line(f, L"group=1=Мои инструменты\n");
    WriteUtf8Line(f, L"prog=0=имя1 - изменить в pingres.txt=путь1\n");
    WriteUtf8Line(f, L"prog=1=имя2 - изменить в pingres.txt=путь2\n");
    WriteUtf8Line(f, L"prog=2=имя3 - изменить в pingres.txt=путь3\n");
    WriteUtf8Line(f, L"\n");
    // #1 и #2 — фиксированные маркеры, ставятся в САМОМ ВЕРХУ списка
    // разрешений (выше всех найденных строк): #1 = 3840x2160@59,
    // #2 = 1920x1080@60.
    fprintf(f, "#1 3840x2160@59\n");
    fprintf(f, "#2 1920x1080@60\n");
    // #1 и #2 выводятся всегда (фиксированные маркеры наверху).
    for (int i = 0; i < n; i++) {
        fprintf(f, "%ux%u@%lu\n",
                (unsigned)uniq[i].dmPelsWidth, (unsigned)uniq[i].dmPelsHeight,
                (unsigned long)uniq[i].dmDisplayFrequency);
    }
    // Заголовок «#1 стоит на текущем разрешении» больше не актуален —
    // #1 и #2 фиксированы наверху, а найденные разрешения идут без маркеров.
    fclose(f);
}

// ЛКМ+E — открыть pingres.txt в программе по умолчанию для *.txt
// (это может быть не Блокнот — любая ассоциация Windows).
// Если файла нет или он пуст — сначала создаётся шаблон (EnsureResFile).
// Если ассоциация для .txt отсутствует — открываем в Блокноте (notepad.exe).
void OpenResFileForEdit(void) {
    EnsureResFile();
    wchar_t path[MAX_PATH];
    GetResFilePath(path, MAX_PATH);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return;

    HINSTANCE hRes = ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)hRes <= 32) {
        // Запасной вариант: Блокнот с путём в кавычках (путь может содержать пробелы).
        wchar_t params[MAX_PATH + 2];
        swprintf(params, MAX_PATH + 2, L"\"%ls\"", path);
        ShellExecuteW(NULL, L"open", L"notepad.exe", params, NULL, SW_SHOWNORMAL);
    }
}

// Обработчик цифры 0..9: режимы из pingres.txt по маркеру #key
// (применяются к монитору, на котором сейчас стоит индикатор).
// Все сбои — молча: нет файла/маркера/режима или CDS_TEST провален.
void DoResKey(int key) {
    wchar_t curDev[128] = { 0 };
    if (g_resDevice[0] == 0) return;
    if (!GetCurrentResDevice(curDev, sizeof(curDev) / sizeof(curDev[0])))
        wcscpy(curDev, g_resDevice);

    DEVMODEW modes[16];
    int n = GetKeyModes(key, modes, 16);
    if (n == 0) return;                       // маркера #key в файле нет

    // Повторное нажатие той же клавиши — следующее разрешение в цикле
    int idx = g_resCycle[key] % n;
    g_resCycle[key] = (idx + 1) % n;
    DEVMODEW m = modes[idx];
    if (!FindDevMode(curDev, m.dmPelsWidth, m.dmPelsHeight,
                     (int)m.dmDisplayFrequency, &m))
        return;                               // режим больше не поддерживается
    if (!ApplyResolution(curDev, &m)) return; // CDS_TEST провален

    g_resChanged = TRUE;
    ClampPositionToMonitor(&g_posX, &g_posY, g_sizes[g_sizeLevel]);
    UpdateMainLayeredWindow();
    if (g_isDragging) {
        GetCursorPos(&g_dragStartMouse);
        g_dragStartWindow.x = g_posX;
        g_dragStartWindow.y = g_posY;
    }
    swprintf(g_resStatus, 48, L"%ux%u OK", m.dmPelsWidth, m.dmPelsHeight);
    g_resStatusStart = GetTickCount();
    if (g_isDragging) UpdatePopupLayeredWindow();
}

// Alt+Esc (глобальный хоткей) — вернуть исходное разрешение,
// зафиксированное при старте программы. Все сбои — молча.
void DoRestoreNative(void) {
    if (g_resDevice[0] == 0) return;
    DEVMODEW cur = { 0 };
    cur.dmSize = sizeof(cur);
    if (EnumDisplaySettingsW(g_resDevice, ENUM_CURRENT_SETTINGS, &cur) &&
        cur.dmPelsWidth == g_nativeMode.dmPelsWidth &&
        cur.dmPelsHeight == g_nativeMode.dmPelsHeight &&
        cur.dmDisplayFrequency == g_nativeMode.dmDisplayFrequency)
        return;                               // уже в исходном разрешении
    if (!ApplyResolution(g_resDevice, &g_nativeMode)) return;
    g_resChanged = TRUE;
    ClampPositionToMonitor(&g_posX, &g_posY, g_sizes[g_sizeLevel]);
    UpdateMainLayeredWindow();
    if (g_isDragging) {
        GetCursorPos(&g_dragStartMouse);
        g_dragStartWindow.x = g_posX;
        g_dragStartWindow.y = g_posY;
    }
    SetResStatus(L"native OK");
    if (g_isDragging) UpdatePopupLayeredWindow();
}

// Потоковая функция для проверки доступности сети Интернет
DWORD WINAPI NetworkCheckThread(LPVOID lpParam) {
    HWND hwnd = (HWND)lpParam;
    HINTERNET hSession = NULL, hUrl = NULL;
    BOOL success = FALSE;
    
    // Используем INTERNET_OPEN_TYPE_DIRECT вместо PRECONFIG,
    // чтобы запросы не блокировались системными прокси-серверами или VPN
    hSession = InternetOpenW(L"pingres_Agent", INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
    if (hSession) {
        DWORD timeout = 1500;
        InternetSetOptionW(hSession, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
        InternetSetOptionW(hSession, INTERNET_OPTION_SEND_TIMEOUT, &timeout, sizeof(timeout));
        InternetSetOptionW(hSession, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));
        
        // Флаги игнорирования кэша и принудительного перезапуска соединения
        DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_IGNORE_REDIRECT_TO_HTTP | INTERNET_FLAG_IGNORE_REDIRECT_TO_HTTPS;
        
        hUrl = InternetOpenUrlW(hSession, L"http://www.msftconnecttest.com/connecttest.txt", NULL, 0, flags, 0);
        if (hUrl) {
            DWORD statusCode = 0;
            DWORD length = sizeof(statusCode);
            if (HttpQueryInfoW(hUrl, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &statusCode, &length, NULL)) {
                if (statusCode == 200) {
                    success = TRUE;
                }
            }
            InternetCloseHandle(hUrl);
        }
        InternetCloseHandle(hSession);
    }
    
    PostMessageW(hwnd, WM_APP_CHECK_DONE, (WPARAM)success, 0);
    return 0;
}

// Пересоздание шрифтов с учётом DPI текущего монитора.
// ВАЖНО: используем ANTIALIASED_QUALITY (grayscale-AA) вместо CLEARTYPE_QUALITY,
// потому что при отрисовке в 32-битную DIB-секцию с последующим UpdateLayeredWindow
// ClearType оставляет цветные субпиксельные каёмки — текст выглядит мыльным.
void RecreateFontsForDpi(HWND hwnd) {
    UINT dpi = 96;
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
        PFN_GetDpiForWindow pGetDpi = (PFN_GetDpiForWindow)GetProcAddress(hUser, "GetDpiForWindow");
        if (pGetDpi && hwnd) {
            dpi = pGetDpi(hwnd);
        }
    }

    LOGFONTW lf;
    ZeroMemory(&lf, sizeof(LOGFONTW));
    lf.lfHeight  = -MulDiv(13, dpi, 96);
    lf.lfWeight  = FW_NORMAL;
    lf.lfQuality = ANTIALIASED_QUALITY;   // grayscale-AA, а не ClearType
    wcsncpy(lf.lfFaceName, L"Segoe UI", 32);

    if (g_hFontNormal) DeleteObject(g_hFontNormal);
    g_hFontNormal = CreateFontIndirectW(&lf);
}

// Форматирование значения скорости (авто-выбор KB/s или MB/s)
void FormatSpeedValue(wchar_t* buffer, size_t bufferSize, double currentKb) {
    if (currentKb >= 1024.0) swprintf(buffer, bufferSize, L"%.1f MB/s", currentKb / 1024.0);
    else swprintf(buffer, bufferSize, L"%.1f KB/s", currentKb);
}

// Генерация круглого сглаженного индикатора
void UpdateMainLayeredWindow(void) {
    int size = g_sizes[g_sizeLevel];
    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    int nSavedDC = SaveDC(hdcMem);
    
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(BITMAPINFO));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    
    void* pvBits = NULL;
    HBITMAP hbmpMem = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, &pvBits, NULL, 0);
    SelectObject(hdcMem, hbmpMem);
    
    BYTE alphaValue = (BYTE)(g_transparentLevel * 255 / 100);  // 100% → 255, 10% → 25
    BYTE rTarget = g_isNetworkUp ? 46 : 231;
    BYTE gTarget = g_isNetworkUp ? 204 : 76;
    BYTE bTarget = g_isNetworkUp ? 113 : 60;
    
    double radius = size / 2.0;
    double cx = radius, cy = radius;
    
    DWORD* pixels = (DWORD*)pvBits;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            double dx = (x + 0.5) - cx;
            double dy = (y + 0.5) - cy;
            double dist = sqrt(dx * dx + dy * dy);
            
            BYTE a = 0;
            if (dist <= radius - 0.5) a = alphaValue;
            else if (dist >= radius + 0.5) a = 0;
            else a = (BYTE)(alphaValue * (radius + 0.5 - dist));
            
            if (a > 0) {
                pixels[y * size + x] = (a << 24) | (((rTarget * a) / 255) << 16) | (((gTarget * a) / 255) << 8) | ((bTarget * a) / 255);
            } else pixels[y * size + x] = 0;
        }
    }
    
    POINT ptSrc = { 0, 0 }, ptDst = { g_posX, g_posY };
    SIZE sizeWindow = { size, size };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_hwndMain, hdcScreen, &ptDst, &sizeWindow, hdcMem, &ptSrc, 0, &blend, ULW_ALPHA);
    
    RestoreDC(hdcMem, nSavedDC);
    DeleteObject(hbmpMem);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
}

// Фон со скруглёнными углами (чёрный непрозрачный, углы вырезаны) —
// общий для информационного попапа и окна помощи
void FillRoundedBackground(DWORD* pixels, int w, int h, int cornerRadius) {
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            BOOL isInside = TRUE;
            if (x < cornerRadius && y < cornerRadius &&
                (x-cornerRadius)*(x-cornerRadius)+(y-cornerRadius)*(y-cornerRadius) > cornerRadius*cornerRadius) isInside = FALSE;
            if (x >= w-cornerRadius && y < cornerRadius &&
                (x-(w-cornerRadius))*(x-(w-cornerRadius))+(y-cornerRadius)*(y-cornerRadius) > cornerRadius*cornerRadius) isInside = FALSE;
            if (x < cornerRadius && y >= h-cornerRadius &&
                (x-cornerRadius)*(x-cornerRadius)+(y-(h-cornerRadius))*(y-(h-cornerRadius)) > cornerRadius*cornerRadius) isInside = FALSE;
            if (x >= w-cornerRadius && y >= h-cornerRadius &&
                (x-(w-cornerRadius))*(x-(w-cornerRadius))+(y-(h-cornerRadius))*(y-(h-cornerRadius)) > cornerRadius*cornerRadius) isInside = FALSE;

            pixels[y * w + x] = isInside ? (255u << 24) : 0;
        }
    }
}

// Отрисовка информационного поп-апа (DPI-зависимый layout, авто-ширина)
void UpdatePopupLayeredWindow(void) {
    if (!g_hwndPopup) return;

    // --- Определяем DPI текущего монитора ---
    UINT dpi = 96;
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
        PFN_GetDpiForWindow pGetDpi = (PFN_GetDpiForWindow)GetProcAddress(hUser, "GetDpiForWindow");
        if (pGetDpi && g_hwndMain) dpi = pGetDpi(g_hwndMain);
    }

    // --- Масштабируемые размеры (в единицах 96 DPI) ---
    const int PADX96 = 12;    // отступ слева/справа
    const int PADY96 = 12;    // отступ сверху/снизу
    const int LINE96 = 21;    // межстрочный шаг
    const int MINW96 = 260;   // минимальная ширина окна

    // Нижние фиксированные строки попапа: одни и те же при замере ширины и отрисовке
    const wchar_t* lineHelp = L"H - HELP v1.2.3";
    const wchar_t* lineEdit = L"E - edit pingres.txt";
    const wchar_t* lineMain = L"Alt+Esc - main resolution";

    // Блок маркеров из pingres.txt: до 10 строк, по 1 маркеру на строку (белый шрифт).
    // active[i] — активное разрешение (жёлтым справа), если у маркера несколько
    // режимов и текущее разрешение монитора совпадает с одним из них.
    // Высота окна растёт под число строк маркеров.
    wchar_t markerLines[10][48];
    wchar_t markerActive[10][48];
    int nMarkerLines = BuildMarkerLines(markerLines, markerActive);
    int mLines = (nMarkerLines > 0) ? nMarkerLines : 1;

    ReadSpeedConfig();
    // uptime + traffic [+ speed] + IP (строка IP всегда рисуется)
    int infoTopLines = g_showSpeed ? 4 : 3;

    int padX  = MulDiv(PADX96, dpi, 96);
    int padY  = MulDiv(PADY96, dpi, 96);
    int lineH = MulDiv(LINE96, dpi, 96);

    // --- Компактное закреплённое окно (2×ЛКМ): три строки IP / Up / Tr ---
    // Показывается только в закреплённом режиме; обычный попап при drag — полный.
    if (g_popupPinned) {
        double mIn  = (double)g_totalInBytes  / 1048576.0;
        double mOut = (double)g_totalOutBytes / 1048576.0;
        double totalMb = mIn + mOut;
        wchar_t lineIP[96], lineUp[64], lineTr[64];

        if (g_localIP4 != 0) {
            swprintf(lineIP, 96, L"IP: %u.%u.%u.%u",
                     (g_localIP4 >> 24) & 0xFF, (g_localIP4 >> 16) & 0xFF,
                     (g_localIP4 >> 8) & 0xFF, g_localIP4 & 0xFF);
        } else {
            swprintf(lineIP, 96, L"IP: 0.0.0.0");
        }
        DWORD elapsed = GetTickCount() - g_startTick;
        swprintf(lineUp, 64, L"Up: %02u:%02u:%02u",
                 elapsed / 3600000, (elapsed / 60000) % 60, (elapsed / 1000) % 60);
        swprintf(lineTr, 64, L"Tr: %.1f MB", totalMb);

        HDC hdcMeasure = GetDC(NULL);
        SelectObject(hdcMeasure, g_hFontNormal);
        int textW = 0, textH = 0;
        SIZE sz;
        GetTextExtentPoint32W(hdcMeasure, lineIP, (int)wcslen(lineIP), &sz);
        if (sz.cx > textW) textW = sz.cx;
        if (sz.cy > textH) textH = sz.cy;
        GetTextExtentPoint32W(hdcMeasure, lineUp, (int)wcslen(lineUp), &sz);
        if (sz.cx > textW) textW = sz.cx;
        if (sz.cy > textH) textH = sz.cy;
        GetTextExtentPoint32W(hdcMeasure, lineTr, (int)wcslen(lineTr), &sz);
        if (sz.cx > textW) textW = sz.cx;
        if (sz.cy > textH) textH = sz.cy;
        ReleaseDC(NULL, hdcMeasure);

        // Минимальные внутренние отступы и шаг строк = высоте шрифта
        // (без дополнительных межстрочных интервалов) — только для компактного окна.
        int cpadX = MulDiv(4, dpi, 96);
        int cpadY = MulDiv(3, dpi, 96);
        int clineH = (textH > 0) ? textH : lineH;   // защита от нулевой метрики
        int w = textW + cpadX * 2;
        int h = cpadY * 2 + 3 * clineH;

        HDC hdcScreen = GetDC(NULL);
        HDC hdcMem = CreateCompatibleDC(hdcScreen);
        int nSavedDC = SaveDC(hdcMem);
        BITMAPINFO bmi;
        ZeroMemory(&bmi, sizeof(BITMAPINFO));
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = w;
        bmi.bmiHeader.biHeight      = h;
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* pvBits = NULL;
        HBITMAP hbmpMem = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, &pvBits, NULL, 0);
        SelectObject(hdcMem, hbmpMem);
        FillRoundedBackground((DWORD*)pvBits, w, h, MulDiv(4, dpi, 96));

        SetBkMode(hdcMem, TRANSPARENT);
        SelectObject(hdcMem, g_hFontNormal);
        RECT rcText;
        rcText.left = cpadX;
        int top = cpadY;
        SetTextColor(hdcMem, RGB(128, 128, 128));
        rcText.top = top; DrawTextW(hdcMem, lineIP, -1, &rcText, DT_NOCLIP); top += clineH;
        SetTextColor(hdcMem, RGB(255, 255, 0));
        rcText.top = top; DrawTextW(hdcMem, lineUp, -1, &rcText, DT_NOCLIP); top += clineH;
        rcText.top = top; DrawTextW(hdcMem, lineTr, -1, &rcText, DT_NOCLIP);

        DWORD* pixels = (DWORD*)pvBits;
        for (int i = 0; i < w * h; i++) {
            DWORD p = pixels[i];
            if ((p >> 24) == 0 && (p & 0x00FFFFFF) != 0) pixels[i] |= (255u << 24);
        }

        int mainSize = g_sizes[g_sizeLevel];
        int margin   = MulDiv(8, dpi, 96);
        int popX = g_posX + mainSize + margin;
        int popY = g_posY + (mainSize - h) / 2;
        HMONITOR hMonitor = MonitorFromWindow(g_hwndMain, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi = { sizeof(MONITORINFO) };
        if (GetMonitorInfoW(hMonitor, &mi)) {
            if (popX + w > mi.rcWork.right)  popX = g_posX - w - margin;
            if (popY < mi.rcWork.top)        popY = mi.rcWork.top;
            if (popY + h > mi.rcWork.bottom) popY = mi.rcWork.bottom - h;
        }
        if (g_popupPinnedInit) {
            g_popupPinnedX = popX;
            g_popupPinnedY = popY;
            g_popupPinnedInit = FALSE;
        } else {
            popX = g_popupPinnedX;
            popY = g_popupPinnedY;
        }

        POINT ptSrc = { 0, 0 }, ptDst = { popX, popY };
        SIZE  sizeWindow = { w, h };
        BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_hwndPopup, hdcScreen, &ptDst, &sizeWindow,
                            hdcMem, &ptSrc, 0, &blend, ULW_ALPHA);

        RestoreDC(hdcMem, nSavedDC);
        DeleteObject(hbmpMem);
        DeleteDC(hdcMem);
        ReleaseDC(NULL, hdcScreen);
        return;
    }

    // Высота по содержанию: инфо-блок + mLines строк маркеров + 1 пустая строка
    // после маркеров + 3 нижние строки подсказок.
    int h     = MulDiv(PADY96 * 2 + (infoTopLines + 1 + 3) * LINE96 + mLines * LINE96, dpi, 96);
    int blockTop = padY + infoTopLines * lineH;

    // --- Измеряем реальную ширину самой длинной строки ---
    HDC hdcMeasure = GetDC(NULL);
    SelectObject(hdcMeasure, g_hFontNormal);

    SIZE szTraffic = {0};
    GetTextExtentPoint32W(hdcMeasure, L"Traffic (In/Out/Total): 000.0 / 000.0 / 000.0 MB", 50, &szTraffic);
    int textW = szTraffic.cx;
    // три фиксированные строки внизу
    SIZE szHelp;
    GetTextExtentPoint32W(hdcMeasure, lineHelp, (int)wcslen(lineHelp), &szHelp);
    if (szHelp.cx > textW) textW = szHelp.cx;
    SIZE szEdit;
    GetTextExtentPoint32W(hdcMeasure, lineEdit, (int)wcslen(lineEdit), &szEdit);
    if (szEdit.cx > textW) textW = szEdit.cx;
    SIZE szMain;
    GetTextExtentPoint32W(hdcMeasure, lineMain, (int)wcslen(lineMain), &szMain);
    if (szMain.cx > textW) textW = szMain.cx;
    if (nMarkerLines > 0) {
        for (int i = 0; i < nMarkerLines; i++) {
            SIZE szM;
            GetTextExtentPoint32W(hdcMeasure, markerLines[i], (int)wcslen(markerLines[i]), &szM);
            if (szM.cx > textW) textW = szM.cx;
        }
    } else {
        SIZE szDef;
        GetTextExtentPoint32W(hdcMeasure, L"Keys: pingres.txt", 17, &szDef);
        if (szDef.cx > textW) textW = szDef.cx;
    }
    // Probes for diagnostic lines (always shown)
    {
        SIZE szDiag;
        GetTextExtentPoint32W(hdcMeasure, L"IP: 000.000.000.000", 20, &szDiag);
        if (szDiag.cx > textW) textW = szDiag.cx;
    }
    ReleaseDC(NULL, hdcMeasure);

    int w = textW + padX * 2;
    int minW = MulDiv(MINW96, dpi, 96);
    if (w < minW) w = minW;

    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    int nSavedDC = SaveDC(hdcMem);

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(BITMAPINFO));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = w;
    bmi.bmiHeader.biHeight      = h;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* pvBits = NULL;
    HBITMAP hbmpMem = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, &pvBits, NULL, 0);
    SelectObject(hdcMem, hbmpMem);

    // --- Фон со скруглёнными углами ---
    FillRoundedBackground((DWORD*)pvBits, w, h, MulDiv(8, dpi, 96));

    // --- Статистика (накопленные итоги, переживают разрыв/смену соединения) ---
    double mbIn  = (double)g_totalInBytes  / 1048576.0;
    double mbOut = (double)g_totalOutBytes / 1048576.0;

    double totalMb = mbIn + mbOut;

    wchar_t lineUptime[64];
    wchar_t lineTraffic[96];
    wchar_t lineSpeed[64];
    wchar_t spdIn[24], spdOut[24];
    // Статус действия (~2 с) накладывается на первую строку блока маркеров
    wchar_t lineStatus[48];
    BOOL statusActive = (g_resStatus[0] && GetTickCount() - g_resStatusStart < 2000);
    if (statusActive)
        wcsncpy(lineStatus, g_resStatus, 47);
    else
        lineStatus[0] = 0;

    DWORD elapsed = GetTickCount() - g_startTick;
    swprintf(lineUptime, 64, L"Uptime: %02u:%02u:%02u",
             elapsed / 3600000, (elapsed / 60000) % 60, (elapsed / 1000) % 60);
    swprintf(lineTraffic, 96, L"Traffic (In/Out/Total): %.1f / %.1f / %.1f MB", mbIn, mbOut, totalMb);

    FormatSpeedValue(spdIn,  24, g_currentSpeedInKb);
    FormatSpeedValue(spdOut, 24, g_currentSpeedOutKb);
    swprintf(lineSpeed, 64, L"Speed In/Out: %ls / %ls", spdIn, spdOut);


    // Диагностика: локальный IP адаптера
    wchar_t lineDiag1[96];
    if (g_localIP4 != 0) {
        swprintf(lineDiag1, 96, L"IP: %u.%u.%u.%u",
                 (g_localIP4 >> 24) & 0xFF, (g_localIP4 >> 16) & 0xFF,
                 (g_localIP4 >> 8) & 0xFF, g_localIP4 & 0xFF);
    } else {
        swprintf(lineDiag1, 96, L"IP: 0.0.0.0");
    }

    RECT rcText;
    rcText.left = padX;

    SetBkMode(hdcMem, TRANSPARENT);
    SelectObject(hdcMem, g_hFontNormal);

    // --- Строка IP адаптера (серая) — самая первая: контекст для остальной статистики ---
    SetTextColor(hdcMem, RGB(128, 128, 128));
    int top = padY;
    rcText.top = top; DrawTextW(hdcMem, lineDiag1, -1, &rcText, DT_NOCLIP); top += lineH;

    // --- Основной текст: uptime, traffic, [speed] ---
    SetTextColor(hdcMem, RGB(255, 255, 0));
    rcText.top = top; DrawTextW(hdcMem, lineUptime,  -1, &rcText, DT_NOCLIP); top += lineH;
    rcText.top = top; DrawTextW(hdcMem, lineTraffic, -1, &rcText, DT_NOCLIP); top += lineH;
    if (g_showSpeed) {
        rcText.top = top; DrawTextW(hdcMem, lineSpeed, -1, &rcText, DT_NOCLIP);
        top += lineH;
    }

    // --- Блок маркеров: пустая строка, затем до 10 строк (по 1 клавише, белый шрифт) ---
    for (int i = 0; i < mLines; i++) {
        rcText.top = blockTop + i * lineH;
        if (i == 0 && statusActive) {
            SetTextColor(hdcMem, RGB(255, 200, 0));       // статус — янтарный
            DrawTextW(hdcMem, lineStatus, -1, &rcText, DT_NOCLIP);
        } else if (nMarkerLines > 0) {
            SetTextColor(hdcMem, RGB(255, 255, 255));     // маркеры — белые
            DrawTextW(hdcMem, markerLines[i], -1, &rcText, DT_NOCLIP);
            // Активное разрешение (если у маркера несколько режимов) — жёлтым
            // справа в той же строке, прижато к правому краю, без нахлёста
            // на белый текст маркера
            if (markerActive[i][0]) {
                SIZE actSz, leftSz;
                GetTextExtentPoint32W(hdcMem, markerActive[i], (int)wcslen(markerActive[i]), &actSz);
                GetTextExtentPoint32W(hdcMem, markerLines[i], (int)wcslen(markerLines[i]), &leftSz);
                int gap  = MulDiv(8, dpi, 96);
                int ax   = w - padX - actSz.cx;          // право-выравнивание
                int minAx = padX + leftSz.cx + gap;      // не налезать на левый текст
                if (ax < minAx) ax = minAx;
                RECT rcAct = rcText;
                rcAct.left = ax;
                SetTextColor(hdcMem, RGB(255, 220, 0));
                DrawTextW(hdcMem, markerActive[i], -1, &rcAct, DT_NOCLIP);
                SetTextColor(hdcMem, RGB(255, 255, 255));
            }
        } else {
            SetTextColor(hdcMem, RGB(200, 180, 0));       // запасная подсказка
            DrawTextW(hdcMem, L"Keys: pingres.txt", -1, &rcText, DT_NOCLIP);
        }
    }

    // --- Три строки внизу (белый шрифт): HELP, E (редактирование), Alt+Esc ---
    SetTextColor(hdcMem, RGB(255, 255, 255));
    rcText.top = h - padY - 3 * lineH;   // строка HELP
    DrawTextW(hdcMem, lineHelp, -1, &rcText, DT_NOCLIP);
    rcText.top = h - padY - 2 * lineH;   // строка E — редактирование pingres.txt
    DrawTextW(hdcMem, lineEdit, -1, &rcText, DT_NOCLIP);
    rcText.top = h - padY - lineH;       // самая нижняя: Alt+Esc
    DrawTextW(hdcMem, lineMain, -1, &rcText, DT_NOCLIP);

    // --- Корректируем альфа-канал для букв ---
    DWORD* pixels = (DWORD*)pvBits;
    for (int i = 0; i < w * h; i++) {
        DWORD p = pixels[i];
        if ((p >> 24) == 0 && (p & 0x00FFFFFF) != 0) {
            pixels[i] |= (255u << 24);
        }
    }

    // --- Позиционирование относительно индикатора ---
    int mainSize = g_sizes[g_sizeLevel];
    int margin   = MulDiv(8, dpi, 96);
    int popX = g_posX + mainSize + margin;
    int popY = g_posY + (mainSize - h) / 2;

    HMONITOR hMonitor = MonitorFromWindow(g_hwndMain, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(MONITORINFO) };
    if (GetMonitorInfoW(hMonitor, &mi)) {
        if (popX + w > mi.rcWork.right)  popX = g_posX - w - margin;
        if (popY < mi.rcWork.top)        popY = mi.rcWork.top;
        if (popY + h > mi.rcWork.bottom) popY = mi.rcWork.bottom - h;
    }

    POINT ptSrc = { 0, 0 }, ptDst = { popX, popY };
    SIZE  sizeWindow = { w, h };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_hwndPopup, hdcScreen, &ptDst, &sizeWindow,
                        hdcMem, &ptSrc, 0, &blend, ULW_ALPHA);

    RestoreDC(hdcMem, nSavedDC);
    DeleteObject(hbmpMem);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
}

// Сброс состояния перетаскивания и скрытие информационного попапа.
// Нужен, если событие отпускания ЛКМ потерялось (например, при смене
// разрешения): иначе попап остаётся видимым до наведения мыши на индикатор.
// При закреплённом компактном окне (g_popupPinned) таймер и окно НЕ сбрасываются —
// они принадлежат фиксации, а не drag-состоянию.
void ResetDragState(HWND hwnd) {
    g_isDragging = FALSE;
    ReleaseCapture();
    if (!g_popupPinned) {
        KillTimer(hwnd, ID_TIMER_POPUP);
        if (g_hwndPopup) ShowWindow(g_hwndPopup, SW_HIDE);
    }
}

// Обработчик окна помощи: клик по нему закрывает окно
LRESULT CALLBACK HelpWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_LBUTTONDOWN:
            ShowWindow(hwnd, SW_HIDE);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Отрисовка окна помощи: программа, автор, лицензия (стилистика как у попапа)
void UpdateHelpLayeredWindow(void) {
    if (!g_hwndHelp) return;

    // --- Определяем DPI текущего монитора ---
    UINT dpi = 96;
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
        PFN_GetDpiForWindow pGetDpi = (PFN_GetDpiForWindow)GetProcAddress(hUser, "GetDpiForWindow");
        if (pGetDpi && g_hwndMain) dpi = pGetDpi(g_hwndMain);
    }

    // --- Масштабируемые размеры (в единицах 96 DPI) ---
    const int PADX96 = 12;
    const int PADY96 = 12;
    const int LINE96 = 21;
    // Число строк вычисляется из самого массива: при правке текста забытый
    // счётчик приводил к wcslen(NULL) и падению программы при показе помощи.
    const wchar_t* const lines[] = {
        L"pingres v1.2.3",
        L"github.com/IgerOK/pingres",
        L"IgerOK • MIT",
        L"",
        L"Возможности:",
        L" • индикатор наличия сети",
        L" • смена разрешения монитора",
        L" • 10 слотов клавиш [0..9]",
        L" • режимы в pingres.txt (маркеры #N)",
        L" • локальный IP + строка скорости (опция # speed=on/off)",
        L" • лаунчер: окно списка программ (ПКМ), size=/prog=/group=",
        L" • 2×ЛКМ — компактное окно: IP, Up, Tr",
        L" • авто-возврат исходного разрешения при выходе",
        L" • при смене разрешения — индикатор в верхний левый угол",
        L"",
        L"Управление:",
        L" ЛКМ — drag + попап   |   ПКМ — список программ",
        L" 2×ЛКМ — компактное окно | ЛКМ+Esc — выход",
        L" ЛКМ+[0..9] — режим   |   Alt+Esc — исходное",
        L" ЛКМ+[H] — это окно помощи",
        L" ЛКМ+[E] — edit pingres.txt",
        L" ПКМ — открыть/закрыть список; 0–9 — запуск/раскрытие",
        L" ESC / Backspace — выход из группы; ESC на корне — закрыть",
        L" Клик по строке — запуск; клик по группе — раскрыть",
        L" Клик по имени группы в шапке — возврат на корень",
        L" Список: номер+имя (путь не виден); имя обязательно",
    };
    const int nLines = (int)(sizeof(lines) / sizeof(lines[0]));

    int padX  = MulDiv(PADX96, dpi, 96);
    int padY  = MulDiv(PADY96, dpi, 96);
    int lineH = MulDiv(LINE96, dpi, 96);
    int h     = padY * 2 + nLines * lineH;

    // --- Ширина под самую длинную строку ---
    HDC hdcMeasure = GetDC(NULL);
    SelectObject(hdcMeasure, g_hFontNormal);
    int textW = 0;
    for (int i = 0; i < nLines; i++) {
        SIZE sz;
        GetTextExtentPoint32W(hdcMeasure, lines[i], (int)wcslen(lines[i]), &sz);
        if (sz.cx > textW) textW = sz.cx;
    }
    ReleaseDC(NULL, hdcMeasure);

    int w = textW + padX * 2;

    HDC hdcScreen = GetDC(NULL);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    int nSavedDC = SaveDC(hdcMem);

    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(BITMAPINFO));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = w;
    bmi.bmiHeader.biHeight      = h;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* pvBits = NULL;
    HBITMAP hbmpMem = CreateDIBSection(hdcMem, &bmi, DIB_RGB_COLORS, &pvBits, NULL, 0);
    SelectObject(hdcMem, hbmpMem);

    // --- Фон со скруглёнными углами ---
    FillRoundedBackground((DWORD*)pvBits, w, h, MulDiv(8, dpi, 96));

    // --- Текст ---
    SetBkMode(hdcMem, TRANSPARENT);
    SelectObject(hdcMem, g_hFontNormal);
    RECT rcText = { padX, 0, w - padX, 0 };

    int top = padY;
    for (int i = 0; i < nLines; i++) {
        rcText.top = top;
        if (i == 0)      SetTextColor(hdcMem, RGB(255, 255, 0));  // заголовок
        else if (i == 6) SetTextColor(hdcMem, RGB(200, 180, 0));  // подпись
        else             SetTextColor(hdcMem, RGB(255, 255, 255));
        DrawTextW(hdcMem, lines[i], -1, &rcText, DT_NOCLIP);
        top += lineH;
    }

    // --- Корректируем альфа-канал для букв ---
    DWORD* pixels = (DWORD*)pvBits;
    for (int i = 0; i < w * h; i++) {
        DWORD p = pixels[i];
        if ((p >> 24) == 0 && (p & 0x00FFFFFF) != 0) {
            pixels[i] |= (255u << 24);
        }
    }

    // --- Позиционирование относительно индикатора (справа, при нехватке — слева) ---
    int mainSize = g_sizes[g_sizeLevel];
    int margin   = MulDiv(8, dpi, 96);
    int popX = g_posX + mainSize + margin;
    int popY = g_posY + (mainSize - h) / 2;

    HMONITOR hMonitor = MonitorFromWindow(g_hwndMain, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(MONITORINFO) };
    if (GetMonitorInfoW(hMonitor, &mi)) {
        if (popX + w > mi.rcWork.right)  popX = g_posX - w - margin;
        if (popY < mi.rcWork.top)        popY = mi.rcWork.top;
        if (popY + h > mi.rcWork.bottom) popY = mi.rcWork.bottom - h;
    }

    POINT ptSrc = { 0, 0 }, ptDst = { popX, popY };
    SIZE  sizeWindow = { w, h };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_hwndHelp, hdcScreen, &ptDst, &sizeWindow,
                        hdcMem, &ptSrc, 0, &blend, ULW_ALPHA);

    RestoreDC(hdcMem, nSavedDC);
    DeleteObject(hbmpMem);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
}

// ЛКМ+H — показать/скрыть окно помощи.
// Окна занимают одну зону справа от индикатора, поэтому свопим: пока
// видна помощь — попап скрыт; при закрытии помощи (повторное ЛКМ+H)
// попап показывается обратно, если ЛКМ ещё удержана (drag-режим).
void ToggleHelpWindow(void) {
    if (!g_hwndHelp) return;
    if (IsWindowVisible(g_hwndHelp)) {
        ShowWindow(g_hwndHelp, SW_HIDE);
        if (g_isDragging && g_hwndPopup) {
            UpdatePopupLayeredWindow();
            ShowWindow(g_hwndPopup, SW_SHOWNOACTIVATE);
        }
    } else {
        if (g_hwndPopup) ShowWindow(g_hwndPopup, SW_HIDE);
        UpdateHelpLayeredWindow();
        ShowWindow(g_hwndHelp, SW_SHOWNOACTIVATE);
    }
}

// Обработчик информационного попапа / закреплённого компактного окна.
// Без фиксации — клики проходят насквозь (HTTRANSPARENT). При фиксации окно
// принимает клики (HTCLIENT): одиночный клик по нему снимает фиксацию и скрывает.
LRESULT CALLBACK PopupWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST:
            return g_popupPinned ? HTCLIENT : HTTRANSPARENT;
        case WM_LBUTTONDOWN:
            if (g_popupPinned) {
                g_popupPinned = FALSE;
                g_popupPinnedInit = FALSE;
                if (g_hwndMain) KillTimer(g_hwndMain, ID_TIMER_POPUP);
                ShowWindow(g_hwndPopup, SW_HIDE);
                return 0;
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Главный обработчик событий интерфейса (индикатор)
LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_startTick = GetTickCount();
            GetLocalIPAddress();
            
            // Создаём шрифт с учётом DPI текущего монитора
            RecreateFontsForDpi(hwnd);
            
            // Запомнить текущие счётчики интерфейсов как базу; итог — с нуля.
            g_lastTrafficTick = GetTickCount();
            SampleTraffic();
            
            // Применить size= и transparent= из pingres.txt сразу при старте
            // (WinMain уже вызывал ReadLauncherConfig, но окно могло быть
            // создано до чтения конфига — здесь гарантируем корректность)
            int oldSize = g_sizeLevel;
            ReadLauncherConfig();
            if (g_sizeLevel != oldSize) {
                int newSize = g_sizes[g_sizeLevel];
                SetWindowPos(hwnd, NULL, g_posX, g_posY, newSize, newSize,
                             SWP_NOACTIVATE | SWP_NOZORDER);
                ClampPositionToMonitor(&g_posX, &g_posY, newSize);
            }
            
            g_hwndPopup = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                POPUP_CLASS_NAME, NULL, WS_POPUP, 0, 0, 1, 1, hwnd, NULL, GetModuleHandle(NULL), NULL);
            g_hwndHelp = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                HELP_CLASS_NAME, NULL, WS_POPUP, 0, 0, 1, 1, hwnd, NULL, GetModuleHandle(NULL), NULL);
            g_hwndList = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                LIST_CLASS_NAME, NULL, WS_POPUP, 0, 0, 1, 1, hwnd, NULL, GetModuleHandle(NULL), NULL);
                
            SetTimer(hwnd, ID_TIMER_CHECK, 10, NULL);
            SetTimer(hwnd, ID_TIMER_SPEED_TRACK, 1000, NULL);
            return 0;
        }
        
        // Реакция на смену DPI (перетаскивание между мониторами с разным масштабом)
        case WM_DPICHANGED: {
            if (g_popupPinned) {
                g_popupPinned = FALSE;
                g_popupPinnedInit = FALSE;
                KillTimer(hwnd, ID_TIMER_POPUP);
                if (g_hwndPopup) ShowWindow(g_hwndPopup, SW_HIDE);
            }
            RecreateFontsForDpi(hwnd);
            if (g_isDragging && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0)
                ResetDragState(hwnd);      // отпускание ЛКМ потерялось — сбрасываем
            else if (g_isDragging) {
                // Пересинхронизировать «базу» перетаскивания, чтобы окно не
                // сдвинулось относительно курсора после смены масштаба
                GetCursorPos(&g_dragStartMouse);
                g_dragStartWindow.x = g_posX;
                g_dragStartWindow.y = g_posY;
                UpdatePopupLayeredWindow();
            }
            if (g_hwndHelp) ShowWindow(g_hwndHelp, SW_HIDE);
            return 0;
        }
        
        // Смена разрешения экрана — переместить индикатор в верхний левый угол
        case WM_DISPLAYCHANGE: {
            if (g_popupPinned) {
                g_popupPinned = FALSE;
                g_popupPinnedInit = FALSE;
                KillTimer(hwnd, ID_TIMER_POPUP);
                if (g_hwndPopup) ShowWindow(g_hwndPopup, SW_HIDE);
            }
            // Индикатор уходит в верхний левый угол рабочей области того
            // монитора, где он сейчас (центр до перемещения определяет монитор)
            {
                int curSize = g_sizes[g_sizeLevel];
                POINT pt = { g_posX + curSize / 2, g_posY + curSize / 2 };
                HMONITOR hMonitor = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi;
                mi.cbSize = sizeof(MONITORINFO);
                if (GetMonitorInfoW(hMonitor, &mi)) {
                    g_posX = mi.rcWork.left;
                    g_posY = mi.rcWork.top;
                }
            }
            UpdateMainLayeredWindow();
            if (g_isDragging && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
                // Событие отпускания ЛКМ могло потеряться при смене разрешения:
                // сбрасываем перетаскивание и прячем попап без наведения мыши
                ResetDragState(hwnd);
            } else if (g_isDragging) {
                GetCursorPos(&g_dragStartMouse);
                g_dragStartWindow.x = g_posX;
                g_dragStartWindow.y = g_posY;
                UpdatePopupLayeredWindow();
            }
            if (g_hwndHelp) ShowWindow(g_hwndHelp, SW_HIDE);
            return 0;
        }
        
        case WM_TIMER:
            if (wp == ID_TIMER_CHECK) {
                KillTimer(hwnd, ID_TIMER_CHECK);
                if (!g_isChecking) {
                    g_isChecking = TRUE;
                    CreateThread(NULL, 0, NetworkCheckThread, hwnd, 0, NULL);
                }
            } else if (wp == ID_TIMER_POPUP) {
                if (g_isDragging || g_popupPinned) UpdatePopupLayeredWindow();
            } else if (wp == ID_TIMER_SPEED_TRACK) {
                SampleTraffic();
            }
            return 0;
            
        case WM_APP_CHECK_DONE: {
            g_isNetworkUp = (BOOL)wp;
            g_isChecking = FALSE;
            GetLocalIPAddress();   // обновить IP и выбранный для трафика адаптер
            UpdateMainLayeredWindow();
            SetTimer(hwnd, ID_TIMER_CHECK, g_isNetworkUp ? 5000 : 1000, NULL);
            return 0;
        }
        
        case WM_LBUTTONDOWN: {
            g_isDragging = TRUE;
            SetCapture(hwnd);
            GetCursorPos(&g_dragStartMouse);
            g_dragStartWindow.x = g_posX; g_dragStartWindow.y = g_posY;

            if (g_hwndHelp) ShowWindow(g_hwndHelp, SW_HIDE);
            // Попап (ЛКМ) должен быть поверх окна списка (ПКМ) во время drag.
            // Оба окна topmost, поэтому сначала поднимаем список, затем попап:
            // последний SetWindowPos(HWND_TOPMOST) оказывается выше остальных.
            if (g_hwndList) SetWindowPos(g_hwndList, HWND_TOPMOST, 0, 0, 0, 0,
                                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            if (g_hwndPopup) SetWindowPos(g_hwndPopup, HWND_TOPMOST, 0, 0, 0, 0,
                                          SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            UpdatePopupLayeredWindow();
            ShowWindow(g_hwndPopup, SW_SHOWNOACTIVATE);
            SetTimer(hwnd, ID_TIMER_POPUP, 100, NULL);
            return 0;
        }
        
        case WM_MOUSEMOVE: {
            // Если ЛКМ на самом деле не зажата (событие отпускания потерялось,
            // например при смене разрешения) — сбрасываем состояние перетаскивания
            if (g_isDragging && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
                ResetDragState(hwnd);
                return 0;
            }
            if (g_isDragging) {
                POINT pt; GetCursorPos(&pt);
                int newX = g_dragStartWindow.x + (pt.x - g_dragStartMouse.x);
                int newY = g_dragStartWindow.y + (pt.y - g_dragStartMouse.y);
                ClampPositionToMonitor(&newX, &newY, g_sizes[g_sizeLevel]);
                // Зафиксированный попап следует за индикатором: сдвигаем его
                // сохранённую позицию на ту же дельту, что и сам индикатор
                if (g_popupPinned) {
                    g_popupPinnedX += (newX - g_posX);
                    g_popupPinnedY += (newY - g_posY);
                }
                g_posX = newX;
                g_posY = newY;
                UpdateMainLayeredWindow();
                UpdatePopupLayeredWindow();
                // открытое окно списка следует за индикатором (уровень сохраняется)
                if (g_listOpen) UpdateListLayeredWindow();
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (g_isDragging) {
                // Одиночный клик (без движения) по индикатору снимает фиксацию.
                // Двойной клик (второе нажатие) фиксацию не трогает — её
                // переключает WM_LBUTTONDBLCLK.
                BOOL hadMove = (g_posX != g_dragStartWindow.x || g_posY != g_dragStartWindow.y);
                if (!hadMove) {
                    static DWORD lastLBtnUpTick = 0;
                    DWORD now = GetTickCount();
                    if (now - lastLBtnUpTick > (DWORD)GetDoubleClickTime()) {
                        g_popupPinned = FALSE;
                        g_popupPinnedInit = FALSE;
                    }
                    lastLBtnUpTick = now;
                }
                ResetDragState(hwnd);
                // Отпустили ЛКМ — окно списка (ПКМ) снова поверх попапа
                if (g_hwndList) SetWindowPos(g_hwndList, HWND_TOPMOST, 0, 0, 0, 0,
                                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                // Если окно помощи открыто — оно остаётся поверх (не скрывается ResetDragState)
                if (g_hwndHelp && IsWindowVisible(g_hwndHelp))
                    SetWindowPos(g_hwndHelp, HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            // Двойной клик переключает закреплённое компактное окно (IP/Up/Tr).
            // При включении окно встаёт рядом с индикатором (естественная позиция)
            // и далее следует за ним; обновляется таймером.
            g_popupPinned = !g_popupPinned;
            if (g_popupPinned) {
                g_popupPinnedInit = TRUE;
                UpdatePopupLayeredWindow();
                ShowWindow(g_hwndPopup, SW_SHOWNOACTIVATE);
                SetTimer(hwnd, ID_TIMER_POPUP, 100, NULL);
            } else {
                g_popupPinnedInit = FALSE;
                KillTimer(hwnd, ID_TIMER_POPUP);
                if (g_hwndPopup) ShowWindow(g_hwndPopup, SW_HIDE);
            }
            return 0;
        }
            
        // ПКМ: одиночный клик (≤ 5px) открывает/закрывает окно списка. Перетаскивание
        // ПКМ полностью игнорируется (ранее смена размера) — отключено по ТЗ.
        case WM_RBUTTONDOWN: {
            g_rmbDown = TRUE;
            GetCursorPos(&g_rmbDownPos);
            return 0;
        }
        case WM_RBUTTONUP: {
            if (g_rmbDown) {
                g_rmbDown = FALSE;
                POINT pNow; GetCursorPos(&pNow);
                int dx = pNow.x - g_rmbDownPos.x;
                int dy = pNow.y - g_rmbDownPos.y;
                if (dx * dx + dy * dy <= RMB_CLICK_THRESHOLD * RMB_CLICK_THRESHOLD)
                    ToggleListWindow(hwnd);
            }
            return 0;
        }
        
        case WM_KEYDOWN:
            // Ниже — только при удержании ЛКМ (drag-режим)
            if (!g_isDragging) return 0;
            // Цифры 0..9 (основной ряд и numpad) - смена разрешения по маркеру #N
            if (wp >= VK_0 && wp <= VK_9) {
                DoResKey((int)(wp - L'0'));
                return 0;
            }
            if (wp >= VK_NUMPAD0 && wp <= VK_NUMPAD9) {
                DoResKey((int)(wp - VK_NUMPAD0));
                return 0;
            }
            // Esc — выход (только ЛКМ+Esc)
            if (wp == VK_ESCAPE)
                SendMessageW(hwnd, WM_CLOSE, 0, 0);
            // H (регистр не важен) — окно помощи
            if (wp == 'H') {
                ToggleHelpWindow();
                return 0;
            }
            // E (регистр не важен) — открыть pingres.txt для редактирования.
            // Перед запуском редактора завершаем drag, чтобы попап не «залип»
            // и захват мыши не мешал работе редактора.
            if (wp == 'E') {
                ResetDragState(hwnd);
                OpenResFileForEdit();
                return 0;
            }
            return 0;
            
        // Alt+Esc fallback in case the global hotkey is not registered
        case WM_SYSKEYDOWN:
            if (wp == VK_ESCAPE && g_isDragging) DoRestoreNative();
            return 0;

        // Global Alt+Esc hotkey: restore native resolution; H: toggle help
        case WM_HOTKEY:
            if (wp == HOTKEY_ID_RES) DoRestoreNative();
            return 0;

        // Окно списка просит переключить себя (ESC на корне)
        case WM_TOGGLE_LIST:
            if (g_listOpen) {
                ListCloseWindow();
                if (g_isDragging && g_hwndPopup) {
                    UpdatePopupLayeredWindow();
                    ShowWindow(g_hwndPopup, SW_SHOWNOACTIVATE);
                }
            }
            return 0;

        case WM_CLOSE:
            SaveSettings();
            // Если разрешение менялось за сессию — вернуть исходное
            if (g_resChanged && g_resDevice[0])
                ApplyResolution(g_resDevice, &g_nativeMode);
            if (g_hwndHelp) {
                DestroyWindow(g_hwndHelp);
                g_hwndHelp = NULL;
            }
            if (g_hwndList) {
                DestroyWindow(g_hwndList);
                g_hwndList = NULL;
            }
            DestroyWindow(hwnd);
            return 0;
            
        case WM_DESTROY:
            UnregisterHotKey(hwnd, HOTKEY_ID_RES);
            KillTimer(hwnd, ID_TIMER_CHECK);
            KillTimer(hwnd, ID_TIMER_POPUP);
            KillTimer(hwnd, ID_TIMER_SPEED_TRACK);
            if (g_hFontNormal) DeleteObject(g_hFontNormal);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Главная точка входа WinMain
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmd, int nShow) {
    // Включаем per-monitor DPI-awareness ДО создания окон.
    // Без этого Windows растягивает всё окно целиком, что мылит текст.
    HMODULE hUser = GetModuleHandleW(L"user32.dll");
    if (hUser) {
        typedef BOOL (WINAPI *PFN_SetCtx)(HANDLE);
        PFN_SetCtx pSetCtx = (PFN_SetCtx)GetProcAddress(hUser, "SetProcessDpiAwarenessContext");
        if (pSetCtx) {
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)-4
            pSetCtx((HANDLE)-4);
        } else {
            // Fallback для Windows 7/8
            SetProcessDPIAware();
        }
    }
    
    HANDLE hMutex = CreateMutexW(NULL, TRUE, L"pingres_SingleInstance_Mutex");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(NULL, L"Программа pingres уже запущена!", L"Предупреждение", MB_OK | MB_ICONWARNING);
        return 0;
    }
    
    LoadSettings();
    
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(WNDCLASSEXW));
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = WINDOW_CLASS_NAME;
    wc.style = CS_DBLCLKS; 
    RegisterClassExW(&wc);
    
    wc.lpfnWndProc = PopupWndProc;
    wc.lpszClassName = POPUP_CLASS_NAME;
    wc.style = 0;
    RegisterClassExW(&wc);
    
    wc.lpfnWndProc = HelpWndProc;
    wc.lpszClassName = HELP_CLASS_NAME;
    wc.style = 0;
    RegisterClassExW(&wc);

    wc.lpfnWndProc = ListWndProc;
    wc.lpszClassName = LIST_CLASS_NAME;
    wc.style = 0;
    RegisterClassExW(&wc);
    
    int currentSize = g_sizes[g_sizeLevel];
    g_hwndMain = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        WINDOW_CLASS_NAME, L"pingres", WS_POPUP,
        g_posX, g_posY, currentSize, currentSize, NULL, NULL, hInst, NULL);
        
    if (!g_hwndMain) return 0;
    
    // Зафиксировать исходное разрешение монитора и подготовить pingres.txt
    CaptureNativeMode();
    EnsureResFile();

    // Применить size= и transparent= из pingres.txt сразу при старте
    int oldSize = g_sizeLevel;
    ReadLauncherConfig();
    if (g_sizeLevel != oldSize) {
        // Размер изменился — пересоздаём окно с новым размером
        int newSize = g_sizes[g_sizeLevel];
        SetWindowPos(g_hwndMain, NULL, g_posX, g_posY, newSize, newSize,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        ClampPositionToMonitor(&g_posX, &g_posY, newSize);
    }
    
    // Global Alt+Esc hotkey: restore the native resolution at any time
    RegisterHotKey(g_hwndMain, HOTKEY_ID_RES, MOD_ALT, VK_ESCAPE);
    
    ShowWindow(g_hwndMain, nShow);
    UpdateWindow(g_hwndMain);
    UpdateMainLayeredWindow();
    
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    
    ReleaseMutex(hMutex);
    CloseHandle(hMutex);
    return (int)msg.wParam;
}
