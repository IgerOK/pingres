/*
https://github.com/IgerOK/pingres
pingres.c — мини-индикатор интернета
Компилятор: Pelles C 14.50 (также MinGW / MSVC)
Проект: Win32 Application (GUI)
Subsystem: Windows, Entry point: (авто)
Libraries: kernel32.lib user32.lib gdi32.lib comctl32.lib wininet.lib advapi32.lib iphlpapi.lib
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
#include <windows.h>
#include <wininet.h>
#include <commctrl.h>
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
#define WM_APP_CHECK_DONE (WM_APP + 1)
#define ID_TIMER_CHECK 1
#define ID_TIMER_POPUP 2
#define ID_TIMER_SPEED_TRACK 3

// Идентификатор глобального хоткея Alt+Esc (вернуть исходное разрешение)
#define HOTKEY_ID_RES 1

// Ключ реестра для сохранения состояния программы
#define REG_KEY_PATH L"Software\\pingres"

// Глобальные переменные состояния приложения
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
BOOL g_isTransparent = TRUE; // TRUE = 50%, FALSE = 100%

// Переменные для перетаскивания окна мышью
BOOL g_isDragging = FALSE;
POINT g_dragStartMouse;
POINT g_dragStartWindow;

// Дескрипторы графических объектов (шрифты)
HFONT g_hFontNormal = NULL;

// Глобальные переменные для учета сетевого трафика
ULONGLONG g_initialInBytes = 0;
ULONGLONG g_initialOutBytes = 0;

// Переменные для учета мгновенной скорости
ULONGLONG g_lastInBytes = 0;
ULONGLONG g_lastOutBytes = 0;
double g_currentSpeedInKb = 0.0;
double g_currentSpeedOutKb = 0.0;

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
void GetTotalNetworkBytes(ULONGLONG* inBytes, ULONGLONG* outBytes);
void ResolveSplitApi(void);
void SampleTrafficSplit(void);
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

// Функция сбора сетевой статистики через классический IP Helper API (совместимый со всеми версиями SDK)
void GetTotalNetworkBytes(ULONGLONG* inBytes, ULONGLONG* outBytes) {
    *inBytes = 0;
    *outBytes = 0;
    
    ULONG dwSize = 0;
    if (GetIfTable(NULL, &dwSize, FALSE) == ERROR_INSUFFICIENT_BUFFER) {
        MIB_IFTABLE* pIfTable = (MIB_IFTABLE*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, dwSize);
        if (pIfTable) {
            if (GetIfTable(pIfTable, &dwSize, FALSE) == NO_ERROR) {
                for (ULONG i = 0; i < pIfTable->dwNumEntries; i++) {
                    if (pIfTable->table[i].dwType != IF_TYPE_SOFTWARE_LOOPBACK && 
                        pIfTable->table[i].dwOperStatus == MIB_IF_OPER_STATUS_OPERATIONAL) {
                        *inBytes += pIfTable->table[i].dwInOctets;
                        *outBytes += pIfTable->table[i].dwOutOctets;
                    }
                }
            }
            HeapFree(GetProcessHeap(), 0, pIfTable);
        }
    }
}

// ============================================================
//  РАЗДЕЛЕНИЕ ТРАФИКА: ИНТЕРНЕТ (NET) / ЛОКАЛЬНАЯ СЕТЬ (LAN)
// ============================================================
// Windows считает байты только суммарно на адаптер, поэтому на машине, где
// интернет и LAN ходят через ОДИН адаптер, счётчики интерфейса не разделить.
// Здесь — user-mode сплит по активным TCP-соединениям:
//   - GetExtendedTcpTable (IPv4 + IPv6) даёт список ESTABLISHED-соединений;
//   - удалённый адрес классифицируем по таблице маршрутов: маршрут по
//     умолчанию (0.0.0.0/0) => NET, более конкретный (локальный) префикс => LAN;
//   - реальные байты соединения читаем из GetPerTcpConnectionEStats
//     (TcpConnectionEstatsData) и раз в секунду копим дельты по группам.
// Ограничение: учитывается только TCP (UDP/QUIC в сплит не входят).
// Общий трафик (все адаптеры, все протоколы) по-прежнему берётся из GetIfTable.
// ============================================================

#define SPLIT_TRACK_MAX   2048
#define SPLIT_KEY_LEN     40
#define PR_TCP_TABLE_OWNER_PID_ALL 5   // TCP_TABLE_OWNER_PID_ALL
#define PR_TCP_STATE_ESTABLISHED   5   // MIB_TCP_STATE_ESTABLISHED

typedef struct {
    unsigned char key[SPLIT_KEY_LEN];
    ULONGLONG lastIn;
    ULONGLONG lastOut;
    int  kind;       // 1 = LAN, 2 = NET
    int  fresh;      // 1 = соединение видели в текущем такте
} SplitTrack;

typedef struct {
    unsigned int dest;
    unsigned int mask;
} SplitRoute4;

// Свои копии структур строк TCP-таблиц: не зависим от имён полей в SDK.
typedef struct {
    DWORD dwState;
    DWORD dwLocalAddr;
    DWORD dwLocalPort;
    DWORD dwRemoteAddr;
    DWORD dwRemotePort;
    DWORD dwOwningPid;
} SplitTcpRowPid;

typedef struct {
    DWORD dwNumEntries;
    SplitTcpRowPid table[1];
} SplitTcpTablePid;

typedef struct {
    DWORD dwState;
    DWORD dwLocalAddr;
    DWORD dwLocalPort;
    DWORD dwRemoteAddr;
    DWORD dwRemotePort;
} SplitTcpRow;

typedef struct {
    unsigned char ucLocalAddr[16];
    DWORD dwLocalScopeId;
    DWORD dwLocalPort;
    unsigned char ucRemoteAddr[16];
    DWORD dwRemoteScopeId;
    DWORD dwRemotePort;
    DWORD dwState;
    DWORD dwOwningPid;
} SplitTcp6RowPid;

typedef struct {
    DWORD dwNumEntries;
    SplitTcp6RowPid table[1];
} SplitTcp6TablePid;

typedef struct {
    DWORD dwState;
    unsigned char ucLocalAddr[16];
    DWORD dwLocalScopeId;
    DWORD dwLocalPort;
    unsigned char ucRemoteAddr[16];
    DWORD dwRemoteScopeId;
    DWORD dwRemotePort;
} SplitTcp6Row;

// Начало TCP_ESTATS_DATA_ROD_v0 (полный размер ~96 байт). Ровно как в
// tcpestats.h: DataBytesOut, DataSegsOut, DataBytesIn, DataSegsIn, ...
typedef struct {
    ULONGLONG DataBytesOut;
    ULONGLONG DataSegsOut;
    ULONGLONG DataBytesIn;
    ULONGLONG DataSegsIn;
} SplitEstatsHead;

static SplitTrack g_track[SPLIT_TRACK_MAX];
static int g_trackCount = 0;

static SplitRoute4 g_route4[256];
static int g_nRoute4 = 0;
static DWORD g_routeStamp = 0;

static BOOL g_splitEnabled = FALSE;   // EStats доступны
static BOOL g_splitWarmup = TRUE;     // первый такт — только база соединений
static BOOL g_splitLanDet = FALSE;    // замечен LAN-классифицированный TCP-трафик

// Накоплено с запуска (байты) и мгновенная скорость (KB/s) по группам
ULONGLONG g_splitNetIn = 0, g_splitNetOut = 0;
ULONGLONG g_splitLanIn = 0, g_splitLanOut = 0;
double g_splitNetInKb = 0.0, g_splitNetOutKb = 0.0;
double g_splitLanInKb = 0.0, g_splitLanOutKb = 0.0;

// байты, пришедшиеся на последний такт (~1 c)
static ULONGLONG g_ivNetIn = 0, g_ivNetOut = 0, g_ivLanIn = 0, g_ivLanOut = 0;

// GetPerTcpConnectionEStats / GetPerTcp6ConnectionEStats — через GetProcAddress.
// Сигнатура с полями версий (RwVersion/RosVersion/RodVersion) — как в iphlpapi.h.
typedef ULONG (WINAPI *PFN_GET_ESTATS)(void* row, int statsType,
                                      unsigned char* rw, ULONG rwVersion, ULONG rwSize,
                                      unsigned char* ros, ULONG rosVersion, ULONG rosSize,
                                      unsigned char* rod, ULONG rodVersion, ULONG rodSize);
typedef ULONG (WINAPI *PFN_SET_ESTATS)(void* row, int statsType,
                                      unsigned char* rw, ULONG rwVersion,
                                      ULONG rwSize, ULONG offset);
static PFN_GET_ESTATS g_pEst4 = NULL;
static PFN_GET_ESTATS g_pEst6 = NULL;
static PFN_SET_ESTATS g_sEst4 = NULL;
static PFN_SET_ESTATS g_sEst6 = NULL;

// Разрешить функции EStats (Vista+). Нет — сплит выключен, поведение старое.
void ResolveSplitApi(void) {
    HMODULE hIpHlp = GetModuleHandleW(L"iphlpapi.dll");
    if (!hIpHlp) return;
    g_pEst4 = (PFN_GET_ESTATS)GetProcAddress(hIpHlp, "GetPerTcpConnectionEStats");
    g_pEst6 = (PFN_GET_ESTATS)GetProcAddress(hIpHlp, "GetPerTcp6ConnectionEStats");
    g_sEst4 = (PFN_SET_ESTATS)GetProcAddress(hIpHlp, "SetPerTcpConnectionEStats");
    g_sEst6 = (PFN_SET_ESTATS)GetProcAddress(hIpHlp, "SetPerTcp6ConnectionEStats");
    g_splitEnabled = (g_pEst4 && g_pEst6 && g_sEst4 && g_sEst6) ? TRUE : FALSE;
}

// Обновление кэша IPv4-маршрутов (не чаще раза в 2 с).
static void RefreshRoutes4(void) {
    DWORD now = GetTickCount();
    if (g_routeStamp && (now - g_routeStamp) < 2000) return;
    g_routeStamp = now;
    g_nRoute4 = 0;
    ULONG sz = 0;
    if (GetIpForwardTable(NULL, &sz, FALSE) != ERROR_INSUFFICIENT_BUFFER || sz == 0) return;
    MIB_IPFORWARDTABLE* t = (MIB_IPFORWARDTABLE*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz);
    if (!t) return;
    if (GetIpForwardTable(t, &sz, FALSE) == NO_ERROR) {
        for (ULONG i = 0; i < t->dwNumEntries && g_nRoute4 < 256; i++) {
            g_route4[g_nRoute4].dest = t->table[i].dwForwardDest;
            g_route4[g_nRoute4].mask = t->table[i].dwForwardMask;
            g_nRoute4++;
        }
    }
    HeapFree(GetProcessHeap(), 0, t);
}

// Классификация удалённого адреса: 0 = не учитывать, 1 = LAN, 2 = NET.
// IPv4: самый длинный подходящий префикс в таблице маршрутов; если это
// маршрут по умолчанию (длина 0) — интернет, иначе локальная сеть.
static int Classify4(unsigned int addr) {
    if (addr == 0) return 0;                                 // 0.0.0.0
    if ((addr & 0xFF000000u) == 0x7F000000u) return 0;       // 127/8 loopback
    if ((addr & 0xF0000000u) == 0xE0000000u) return 1;       // 224/4 multicast
    int bestLen = -1, bestKind = 2;
    for (int i = 0; i < g_nRoute4; i++) {
        unsigned int mask = g_route4[i].mask;
        if ((addr & mask) != (g_route4[i].dest & mask)) continue;
        unsigned int m = mask;
        int len = 0;
        while (m) { len++; m &= (m - 1); }
        if (len > bestLen) {
            bestLen = len;
            bestKind = (len == 0) ? 2 : 1;
        }
    }
    return bestKind;   // маршрута нет — считаем интернетом
}

// IPv6: по областям действия (глобальный = интернет; ULA/link-local/multicast = LAN)
static int Classify6(const unsigned char* a) {
    if (a[0] == 0 && a[15] == 1) {
        int allz = 1, i;
        for (i = 1; i < 15; i++) if (a[i]) { allz = 0; break; }
        if (allz) return 0;                                  // ::1 loopback
    }
    if (a[0] == 0xFE && (a[1] & 0xC0) == 0x80) return 1;     // fe80::/10 link-local
    if ((a[0] & 0xFE) == 0xFC) return 1;                     // fc00::/7 ULA
    if (a[0] == 0xFF) return 1;                              // multicast
    return 2;                                                // глобальный — интернет
}

static void AccumGroup(int kind, ULONGLONG din, ULONGLONG dout) {
    if (kind == 1) { g_ivLanIn += din; g_ivLanOut += dout; }
    else           { g_ivNetIn += din; g_ivNetOut += dout; }
}

// Учёт соединения: найти в трекере и добавить дельту (или запомнить новое).
static void TrackConnection(const unsigned char* key, int kind,
                            ULONGLONG in, ULONGLONG out) {
    int i;
    for (i = 0; i < g_trackCount; i++) {
        if (g_track[i].kind == kind &&
            memcmp(g_track[i].key, key, SPLIT_KEY_LEN) == 0)
            break;
    }
    if (i < g_trackCount) {
        if (!g_splitWarmup) {
            ULONGLONG din  = (in  >= g_track[i].lastIn)  ? in  - g_track[i].lastIn  : 0;
            ULONGLONG dout = (out >= g_track[i].lastOut) ? out - g_track[i].lastOut : 0;
            AccumGroup(kind, din, dout);
        }
        g_track[i].lastIn  = in;
        g_track[i].lastOut = out;
        g_track[i].fresh   = 1;
    } else if (g_trackCount < SPLIT_TRACK_MAX) {
        if (!g_splitWarmup)
            AccumGroup(kind, in, out);   // новое соединение: весь его объём
        memcpy(g_track[g_trackCount].key, key, SPLIT_KEY_LEN);
        g_track[g_trackCount].kind = kind;
        g_track[g_trackCount].lastIn  = in;
        g_track[g_trackCount].lastOut = out;
        g_track[g_trackCount].fresh   = 1;
        g_trackCount++;
    }
    if (kind == 1) g_splitLanDet = TRUE;   // LAN-направление видно сразу
}

static void SampleSplit4(void) {
    DWORD sz = 0;
    if (GetExtendedTcpTable(NULL, &sz, FALSE, AF_INET, PR_TCP_TABLE_OWNER_PID_ALL, 0) != ERROR_INSUFFICIENT_BUFFER || sz == 0)
        return;
    SplitTcpTablePid* tab = (SplitTcpTablePid*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz);
    if (!tab) return;
    if (GetExtendedTcpTable(tab, &sz, FALSE, AF_INET, PR_TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
        DWORD i;
        for (i = 0; i < tab->dwNumEntries; i++) {
            SplitTcpRowPid* r = &tab->table[i];
            int kind;
            unsigned char rod[256];
            unsigned char enable;
            SplitTcpRow row;
            unsigned char key[SPLIT_KEY_LEN];
            SplitEstatsHead* head;
            if (r->dwState != PR_TCP_STATE_ESTABLISHED) continue;
            kind = Classify4((unsigned int)r->dwRemoteAddr);
            if (kind == 0) continue;
            ZeroMemory(rod, sizeof(rod));
            row.dwState = r->dwState;
            row.dwLocalAddr = r->dwLocalAddr;
            row.dwLocalPort = r->dwLocalPort;
            row.dwRemoteAddr = r->dwRemoteAddr;
            row.dwRemotePort = r->dwRemotePort;
            enable = 1;
            if (g_sEst4(&row, 1 /* TcpConnectionEstatsData */, &enable, 0, sizeof(enable), 0) != NO_ERROR)
                continue;
            if (g_pEst4(&row, 1 /* TcpConnectionEstatsData */, NULL, 0, 0, NULL, 0, 0,
                        rod, 0, (ULONG)sizeof(rod)) != NO_ERROR)
                continue;
            ZeroMemory(key, sizeof(key));
            memcpy(key + 0,  &r->dwLocalAddr, 4);
            memcpy(key + 4,  &r->dwLocalPort, 4);
            memcpy(key + 8,  &r->dwRemoteAddr, 4);
            memcpy(key + 12, &r->dwRemotePort, 4);
            head = (SplitEstatsHead*)rod;
            TrackConnection(key, kind, head->DataBytesIn, head->DataBytesOut);
        }
    }
    HeapFree(GetProcessHeap(), 0, tab);
}

static void SampleSplit6(void) {
    DWORD sz = 0;
    if (GetExtendedTcpTable(NULL, &sz, FALSE, AF_INET6, PR_TCP_TABLE_OWNER_PID_ALL, 0) != ERROR_INSUFFICIENT_BUFFER || sz == 0)
        return;
    SplitTcp6TablePid* tab = (SplitTcp6TablePid*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz);
    if (!tab) return;
    if (GetExtendedTcpTable(tab, &sz, FALSE, AF_INET6, PR_TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
        DWORD i;
        for (i = 0; i < tab->dwNumEntries; i++) {
            SplitTcp6RowPid* r = &tab->table[i];
            int kind;
            unsigned char rod[256];
            unsigned char enable;
            SplitTcp6Row row;
            unsigned char key[SPLIT_KEY_LEN];
            SplitEstatsHead* head;
            if (r->dwState != PR_TCP_STATE_ESTABLISHED) continue;
            kind = Classify6(r->ucRemoteAddr);
            if (kind == 0) continue;
            ZeroMemory(rod, sizeof(rod));
            ZeroMemory(&row, sizeof(row));
            memcpy(row.ucLocalAddr, r->ucLocalAddr, 16);
            row.dwLocalScopeId = r->dwLocalScopeId;
            row.dwLocalPort = r->dwLocalPort;
            memcpy(row.ucRemoteAddr, r->ucRemoteAddr, 16);
            row.dwRemoteScopeId = r->dwRemoteScopeId;
            row.dwRemotePort = r->dwRemotePort;
            row.dwState = r->dwState;
            enable = 1;
            if (g_sEst6(&row, 1, &enable, 0, sizeof(enable), 0) != NO_ERROR)
                continue;
            if (g_pEst6(&row, 1, NULL, 0, 0, NULL, 0, 0, rod, 0, (ULONG)sizeof(rod)) != NO_ERROR)
                continue;
            ZeroMemory(key, sizeof(key));
            memcpy(key + 0,  r->ucLocalAddr, 16);
            memcpy(key + 16, &r->dwLocalPort, 4);
            memcpy(key + 20, r->ucRemoteAddr, 16);
            memcpy(key + 36, &r->dwRemotePort, 4);
            head = (SplitEstatsHead*)rod;
            TrackConnection(key, kind, head->DataBytesIn, head->DataBytesOut);
        }
    }
    HeapFree(GetProcessHeap(), 0, tab);
}

// Один такт сплита (вызывается раз в секунду из ID_TIMER_SPEED_TRACK).
void SampleTrafficSplit(void) {
    int i, w;
    if (!g_splitEnabled) return;

    for (i = 0; i < g_trackCount; i++) g_track[i].fresh = 0;
    g_ivNetIn = 0; g_ivNetOut = 0; g_ivLanIn = 0; g_ivLanOut = 0;

    RefreshRoutes4();
    SampleSplit4();
    SampleSplit6();

    // оставить в трекере только живые соединения
    w = 0;
    for (i = 0; i < g_trackCount; i++) {
        if (g_track[i].fresh) {
            if (w != i) g_track[w] = g_track[i];
            w++;
        }
    }
    g_trackCount = w;

    g_splitNetIn  += g_ivNetIn;
    g_splitNetOut += g_ivNetOut;
    g_splitLanIn  += g_ivLanIn;
    g_splitLanOut += g_ivLanOut;
    g_splitNetInKb  = (double)g_ivNetIn  / 1024.0;
    g_splitNetOutKb = (double)g_ivNetOut / 1024.0;
    g_splitLanInKb  = (double)g_ivLanIn  / 1024.0;
    g_splitLanOutKb = (double)g_ivLanOut / 1024.0;

    g_splitWarmup = FALSE;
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
            g_isTransparent = (BOOL)dwValue;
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
        
        dwValue = (DWORD)g_isTransparent;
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

// Путь к pingres.txt — файл лежит рядом с исполняемым
void GetResFilePath(wchar_t* out, size_t cap) {
    wchar_t exe[MAX_PATH] = { 0 };
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (slash && slash != exe) *slash = 0;
    swprintf(out, cap, L"%ls\\pingres.txt", exe);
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
    WriteUtf8Line(f, L"; При выходе из программы исходное разрешение восстанавливается автоматически.\n");
    WriteUtf8Line(f, L"; Формат строки: #N WxH  или  #N WxH@Hz (частота опционально). Строки без маркера #N не используются.\n");
    WriteUtf8Line(f, L"; Несколько строк с одним маркером — циклическое переключение при повторных нажатиях клавиши.\n");
    WriteUtf8Line(f, L"; Файл перечитывается при каждом нажатии — правки применяются без перезапуска.\n");
    WriteUtf8Line(f, L"; По умолчанию маркер #1 стоит на текущем разрешении (первая строка списка).\n");
    WriteUtf8Line(f, L"\n");
    BOOL marked = FALSE;
    for (int i = 0; i < n; i++) {
        // Первая строка, точно совпадающая с родным режимом, получает маркер #1
        if (!marked &&
            uniq[i].dmPelsWidth == g_nativeMode.dmPelsWidth &&
            uniq[i].dmPelsHeight == g_nativeMode.dmPelsHeight &&
            uniq[i].dmDisplayFrequency == g_nativeMode.dmDisplayFrequency) {
            fprintf(f, "#1 %ux%u@%lu\n",
                    (unsigned)uniq[i].dmPelsWidth, (unsigned)uniq[i].dmPelsHeight,
                    (unsigned long)uniq[i].dmDisplayFrequency);
            marked = TRUE;
        } else {
            fprintf(f, "%ux%u@%lu\n",
                    (unsigned)uniq[i].dmPelsWidth, (unsigned)uniq[i].dmPelsHeight,
                    (unsigned long)uniq[i].dmDisplayFrequency);
        }
    }
    if (!marked) {
        wchar_t buf[160];
        swprintf(buf, 160, L"; #1 %ux%u@%lu   <- добавьте этот маркер к нужной строке\n",
                 (unsigned)g_nativeMode.dmPelsWidth, (unsigned)g_nativeMode.dmPelsHeight,
                 (unsigned long)g_nativeMode.dmDisplayFrequency);
        WriteUtf8Line(f, buf);
    }
    fclose(f);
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
    
    BYTE alphaValue = g_isTransparent ? 128 : 255;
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

    // Блок маркеров из pingres.txt: до 10 строк, по 1 маркеру на строку (белый шрифт).
    // active[i] — активное разрешение (жёлтым справа), если у маркера несколько
    // режимов и текущее разрешение монитора совпадает с одним из них.
    // Высота окна растёт под число строк маркеров.
    wchar_t markerLines[10][48];
    wchar_t markerActive[10][48];
    int nMarkerLines = BuildMarkerLines(markerLines, markerActive);
    int mLines = (nMarkerLines > 0) ? nMarkerLines : 1;

    int padX  = MulDiv(PADX96, dpi, 96);
    int padY  = MulDiv(PADY96, dpi, 96);
    int lineH = MulDiv(LINE96, dpi, 96);
    // При сплите NET/LAN те же 3 инфо-строки: uptime + две строки (NET, LAN)
    // вместо общих Traffic/Speed — высота попапа не меняется.
    BOOL showSplit = (g_splitEnabled && g_splitLanDet) ? TRUE : FALSE;
    int h     = MulDiv(PADY96 * 2 + (3 + 4) * LINE96 + mLines * LINE96, dpi, 96);
    int blockTop = padY + 4 * lineH;   // 3 инфо-строки + пустая

    // --- Измеряем реальную ширину самой длинной строки ---
    HDC hdcMeasure = GetDC(NULL);
    SelectObject(hdcMeasure, g_hFontNormal);

    SIZE szTraffic = {0};
    GetTextExtentPoint32W(hdcMeasure, L"Traffic (In/Out/Total): 000.0 / 000.0 / 000.0 MB", 50, &szTraffic);
    int textW = szTraffic.cx;
    if (showSplit) {
        SIZE szSplit = {0};
        const wchar_t* probe = L"NET In/Out: 0000.0 / 0000.0 MB  (0000.0 KB/s / 0000.0 KB/s)";
        GetTextExtentPoint32W(hdcMeasure, probe, (int)wcslen(probe), &szSplit);
        if (szSplit.cx > textW) textW = szSplit.cx;
    }
    // две фиксированные строки внизу
    SIZE szHelp;
    GetTextExtentPoint32W(hdcMeasure, L"LMB+[H] - HELP", 14, &szHelp);
    if (szHelp.cx > textW) textW = szHelp.cx;
    SIZE szMain;
    GetTextExtentPoint32W(hdcMeasure, L"Alt+Esc - main resolution", 26, &szMain);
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

    // --- Статистика ---
    ULONGLONG currentIn = 0, currentOut = 0;
    GetTotalNetworkBytes(&currentIn, &currentOut);

    double mbIn  = (double)(currentIn  - g_initialInBytes)  / 1048576.0;
    double mbOut = (double)(currentOut - g_initialOutBytes) / 1048576.0;

    double totalMb = mbIn + mbOut;

    wchar_t lineUptime[64];
    wchar_t lineTraffic[96];
    wchar_t lineSpeed[64];
    wchar_t lineNet[128], lineLan[128];
    wchar_t spdIn[24], spdOut[24];
    const wchar_t* lineHelp = L"LMB+[H] - HELP";
    const wchar_t* lineMain = L"Alt+Esc - main resolution";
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

    lineNet[0] = 0; lineLan[0] = 0;
    if (showSplit) {
        wchar_t spdNI[24], spdNO[24], spdLI[24], spdLO[24];
        FormatSpeedValue(spdNI, 24, g_splitNetInKb);
        FormatSpeedValue(spdNO, 24, g_splitNetOutKb);
        FormatSpeedValue(spdLI, 24, g_splitLanInKb);
        FormatSpeedValue(spdLO, 24, g_splitLanOutKb);
        swprintf(lineNet, 128, L"NET In/Out: %.1f / %.1f MB  (%ls / %ls)",
                 (double)g_splitNetIn / 1048576.0, (double)g_splitNetOut / 1048576.0, spdNI, spdNO);
        swprintf(lineLan, 128, L"LAN In/Out: %.1f / %.1f MB  (%ls / %ls)",
                 (double)g_splitLanIn / 1048576.0, (double)g_splitLanOut / 1048576.0, spdLI, spdLO);
    }

    SetBkMode(hdcMem, TRANSPARENT);
    SelectObject(hdcMem, g_hFontNormal);

    RECT rcText;
    rcText.left = padX;

    // --- Основной текст: сверху вниз ---
    SetTextColor(hdcMem, RGB(255, 255, 0));
    int top = padY;
    rcText.top = top; DrawTextW(hdcMem, lineUptime,  -1, &rcText, DT_NOCLIP); top += lineH;
    if (showSplit) {
        rcText.top = top; DrawTextW(hdcMem, lineNet, -1, &rcText, DT_NOCLIP); top += lineH;
        rcText.top = top; DrawTextW(hdcMem, lineLan, -1, &rcText, DT_NOCLIP);
    } else {
        rcText.top = top; DrawTextW(hdcMem, lineTraffic, -1, &rcText, DT_NOCLIP); top += lineH;
        rcText.top = top; DrawTextW(hdcMem, lineSpeed,   -1, &rcText, DT_NOCLIP);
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

    // --- Две строки внизу (белый шрифт): HELP над самой нижней строкой ---
    SetTextColor(hdcMem, RGB(255, 255, 255));
    rcText.top = h - padY - 2 * lineH;   // строка HELP
    DrawTextW(hdcMem, lineHelp, -1, &rcText, DT_NOCLIP);
    rcText.top = h - padY - lineH;      // самая нижняя: Alt+Esc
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
void ResetDragState(HWND hwnd) {
    g_isDragging = FALSE;
    ReleaseCapture();
    KillTimer(hwnd, ID_TIMER_POPUP);
    if (g_hwndPopup) ShowWindow(g_hwndPopup, SW_HIDE);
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
    enum { N_LINES = 16 };   // const int не подходит: Pelles C (C89) не примет его в размере массива

    const wchar_t* lines[N_LINES] = {
        L"pingres v1.1",
        L"github.com/IgerOK/pingres",
        L"IgerOK • MIT",
        L"",
        L"Возможности:",
        L" • индикатор наличия сети",
        L" • смена разрешения монитора",
        L" • 10 слотов клавиш [0..9]",
        L" • режимы устанавливаются в pingres.txt (маркеры #N)",
        L" • авто-возврат исходного разрешения при выходе",
        L"",
        L"Управление:",
        L" ЛКМ — drag + попап   |   ПКМ — размер",
        L" 2×ЛКМ — 50%↔100%     |   ЛКМ+Esc — выход",
        L" ЛКМ+[0..9] — режим   |   Alt+Esc — исходное",
        L" ЛКМ+[H] — это окно помощи",
    };

    int padX  = MulDiv(PADX96, dpi, 96);
    int padY  = MulDiv(PADY96, dpi, 96);
    int lineH = MulDiv(LINE96, dpi, 96);
    int h     = padY * 2 + N_LINES * lineH;

    // --- Ширина под самую длинную строку ---
    HDC hdcMeasure = GetDC(NULL);
    SelectObject(hdcMeasure, g_hFontNormal);
    int textW = 0;
    for (int i = 0; i < N_LINES; i++) {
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
    for (int i = 0; i < N_LINES; i++) {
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

// Обработчик системных сообщений для поп-ап окна
LRESULT CALLBACK PopupWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_NCHITTEST: return HTTRANSPARENT;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Главный обработчик событий интерфейса (индикатор)
LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_startTick = GetTickCount();
            ResolveSplitApi();
            
            // Создаём шрифт с учётом DPI текущего монитора
            RecreateFontsForDpi(hwnd);
            
            GetTotalNetworkBytes(&g_initialInBytes, &g_initialOutBytes);
            g_lastInBytes = g_initialInBytes;
            g_lastOutBytes = g_initialOutBytes;
            
            g_hwndPopup = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                POPUP_CLASS_NAME, NULL, WS_POPUP, 0, 0, 1, 1, hwnd, NULL, GetModuleHandle(NULL), NULL);
            g_hwndHelp = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                HELP_CLASS_NAME, NULL, WS_POPUP, 0, 0, 1, 1, hwnd, NULL, GetModuleHandle(NULL), NULL);
                
            SetTimer(hwnd, ID_TIMER_CHECK, 10, NULL);
            SetTimer(hwnd, ID_TIMER_SPEED_TRACK, 1000, NULL);
            return 0;
        }
        
        // Реакция на смену DPI (перетаскивание между мониторами с разным масштабом)
        case WM_DPICHANGED: {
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
        
        // Смена разрешения экрана — ограничить координаты в новой рабочей области
        case WM_DISPLAYCHANGE: {
            ClampPositionToMonitor(&g_posX, &g_posY, g_sizes[g_sizeLevel]);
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
                if (g_isDragging) UpdatePopupLayeredWindow();
            } else if (wp == ID_TIMER_SPEED_TRACK) {
                ULONGLONG currentIn = 0, currentOut = 0;
                GetTotalNetworkBytes(&currentIn, &currentOut);
                
                ULONGLONG diffIn = currentIn - g_lastInBytes;
                ULONGLONG diffOut = currentOut - g_lastOutBytes;
                
                g_currentSpeedInKb = (double)diffIn / 1024.0;
                g_currentSpeedOutKb = (double)diffOut / 1024.0;
                
                g_lastInBytes = currentIn;
                g_lastOutBytes = currentOut;

                SampleTrafficSplit();
            }
            return 0;
            
        case WM_APP_CHECK_DONE: {
            g_isNetworkUp = (BOOL)wp;
            g_isChecking = FALSE;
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
                g_posX = g_dragStartWindow.x + (pt.x - g_dragStartMouse.x);
                g_posY = g_dragStartWindow.y + (pt.y - g_dragStartMouse.y);
                ClampPositionToMonitor(&g_posX, &g_posY, g_sizes[g_sizeLevel]);
                UpdateMainLayeredWindow();
                UpdatePopupLayeredWindow();
            }
            return 0;
        }
        
        case WM_LBUTTONUP: {
            if (g_isDragging) ResetDragState(hwnd);
            return 0;
        }
        
        case WM_LBUTTONDBLCLK:
            g_isTransparent = !g_isTransparent;
            UpdateMainLayeredWindow();
            return 0;
            
        case WM_RBUTTONDOWN: {
            int oldSize = g_sizes[g_sizeLevel];
            g_sizeLevel = (g_sizeLevel + 1) % 3;
            int newSize = g_sizes[g_sizeLevel];
            g_posX = g_posX + (oldSize - newSize) / 2;
            g_posY = g_posY + (oldSize - newSize) / 2;
            ClampPositionToMonitor(&g_posX, &g_posY, newSize);
            UpdateMainLayeredWindow();
            if (g_isDragging) UpdatePopupLayeredWindow();
            if (g_hwndHelp) ShowWindow(g_hwndHelp, SW_HIDE);
            return 0;
        }
        
        case WM_KEYDOWN:
            if (!g_isDragging) return 0;
            // Цифры 0..9 (основной ряд и numpad) - смена разрешения по маркеру #N из pingres.txt
            if (wp >= VK_0 && wp <= VK_9) {
                DoResKey((int)(wp - L'0'));
                return 0;
            }
            if (wp >= VK_NUMPAD0 && wp <= VK_NUMPAD9) {
                DoResKey((int)(wp - VK_NUMPAD0));
                return 0;
            }
            // H (регистр не важен: VK-код одинаков для h и H) — окно помощи
            if (wp == 'H') {
                ToggleHelpWindow();
                return 0;
            }
            // Esc — выход; Alt+Esc — глобальный хоткей (исходное разрешение)
            if (wp == VK_ESCAPE)
                SendMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
            
        // Alt+Esc fallback in case the global hotkey is not registered
        case WM_SYSKEYDOWN:
            if (wp == VK_ESCAPE && g_isDragging) DoRestoreNative();
            return 0;

        // Global Alt+Esc hotkey: restore the native resolution
        case WM_HOTKEY:
            if (wp == HOTKEY_ID_RES) DoRestoreNative();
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
    
    int currentSize = g_sizes[g_sizeLevel];
    g_hwndMain = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        WINDOW_CLASS_NAME, L"pingres", WS_POPUP,
        g_posX, g_posY, currentSize, currentSize, NULL, NULL, hInst, NULL);
        
    if (!g_hwndMain) return 0;
    
    // Зафиксировать исходное разрешение монитора и подготовить pingres.txt
    CaptureNativeMode();
    EnsureResFile();
    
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
