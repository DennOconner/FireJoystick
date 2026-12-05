// FireJoystick v2 - tombol tembak berfungsi seperti joystick kamera.
// Menggeser jempol dari titik awal di tombol tembak -> kamera berputar terus
// ke arah geseran (seperti tombol hydraulics). Nonaktif untuk senjata melee.
// Cara kerja: menambah sudut langsung di struktur TheCamera (hasil diagnostik log).
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <stdarg.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>

#ifndef FJ_STAGE
#define FJ_STAGE 9
#endif

MYMODCFG(net.user.firejoystick, FireJoystick, 2.3, YourName)

// ---- offset di TheCamera (dari log diagnostik kamu) ----
static const int BETA_OFFS[]  = { 0x1ec, 0x204, 0x36c };   // sudut horizontal
static const int ALPHA_OFFS[] = { 0x1e8, 0x1f4 };          // sudut vertikal
#define ALPHA_MIN (-1.0f)
#define ALPHA_MAX ( 1.2f)
// ---- offset di CPed (diturunkan dari disassembly libGTASA kamu) ----
#define PED_ACTIVE_WEAPON_SLOT_OFF 0x71C   // dari CPed::SetCurrentWeapon(int)
#define PED_WEAPONS_OFF            0x5A4   // m_aWeapons[], tiap elemen 0x1C byte, tipe di +0
#define WEAPON_STRIDE              0x1C

struct FJConfig {
    float cx = 2175.0f, cy = 755.0f, radius = 190.0f;  // area tombol tembak (pixel)
    float maxdrag = 150.0f;                            // jarak geser = putaran penuh
    float deadzone = 0.08f;
    float speed_x = 5.5f, speed_y = 3.5f;              // radian per detik
    int   invert_x = 0, invert_y = 0;
    int   melee_check = 1;
    int   hold_fire = 1;       // 1 = tembakan tetap jalan walau jempol keluar dari tombol
} C;

typedef bool  (*IsTouchDown_t)(int);
typedef void* (*FindPlayerPed_t)(int);
static IsTouchDown_t   IsTouchDown   = nullptr;
static FindPlayerPed_t FindPlayerPed = nullptr;
static float*   cachedPos   = nullptr;
static float*   cachedDelta = nullptr;
static int*     pMaxTouches = nullptr;
static uint8_t* TheCamera   = nullptr;

static FILE* g_log = nullptr;
static int   g_lines = 0;
static char  g_dir[256];

static long NowMs() {
    timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void LoadConfig(const char* path)
{
    FILE* f = fopen(path, "r");
    if (!f) {   // buat file default supaya bisa diedit lewat file manager
        f = fopen(path, "w");
        if (f) {
            fprintf(f, "cx=%.0f\ncy=%.0f\nradius=%.0f\nmaxdrag=%.0f\ndeadzone=%.2f\n"
                       "speed_x=%.2f\nspeed_y=%.2f\ninvert_x=0\ninvert_y=0\nmelee_check=1\nhold_fire=1\n",
                    C.cx, C.cy, C.radius, C.maxdrag, C.deadzone, C.speed_x, C.speed_y);
            fclose(f);
        }
        return;
    }
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char k[48]; float v;
        if (sscanf(line, " %47[^= ] = %f", k, &v) != 2) continue;
        if      (!strcmp(k, "cx")) C.cx = v;
        else if (!strcmp(k, "cy")) C.cy = v;
        else if (!strcmp(k, "radius")) C.radius = v;
        else if (!strcmp(k, "maxdrag")) C.maxdrag = v;
        else if (!strcmp(k, "deadzone")) C.deadzone = v;
        else if (!strcmp(k, "speed_x")) C.speed_x = v;
        else if (!strcmp(k, "speed_y")) C.speed_y = v;
        else if (!strcmp(k, "invert_x")) C.invert_x = (int)v;
        else if (!strcmp(k, "invert_y")) C.invert_y = (int)v;
        else if (!strcmp(k, "melee_check")) C.melee_check = (int)v;
        else if (!strcmp(k, "hold_fire")) C.hold_fire = (int)v;
    }
    fclose(f);
}

static void LogLine(const char* fmt, ...)
{
    if (!g_log || g_lines > 1500) return;
    va_list ap; va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fflush(g_log); g_lines++;
}
static void LogStart(long t, float x, float y, int slot, int type)
{
    if (!g_log || g_lines > 300) return;
    fprintf(g_log, "mulai t=%ld pos=(%.0f,%.0f) slot=%d type=%d\n", t, x, y, slot, type);
    fflush(g_log); g_lines++;
}
static void LogMelee(long t, int slot)
{
    if (!g_log || g_lines > 300) return;
    fprintf(g_log, "melee diabaikan t=%ld slot=%d\n", t, slot);
    fflush(g_log); g_lines++;
}

static int CurrentSlot()
{
    if (!FindPlayerPed) return -1;
    uint8_t* ped = (uint8_t*)FindPlayerPed(-1);
    if (!ped) return -2;
    return ped[PED_ACTIVE_WEAPON_SLOT_OFF];
}
static int CurrentType()
{
    if (!FindPlayerPed) return -1;
    uint8_t* ped = (uint8_t*)FindPlayerPed(-1);
    if (!ped) return -2;
    int slot = ped[PED_ACTIVE_WEAPON_SLOT_OFF];
    if (slot > 12) return -3;
    return *(int*)(ped + PED_WEAPONS_OFF + slot * WEAPON_STRIDE);
}
// true = senjata melee (kontrol dimatikan). Jika offset tidak masuk akal: jangan blokir.
static bool IsMelee()
{
    if (!C.melee_check) return false;
    int slot = CurrentSlot();
    if (slot < 0 || slot > 12) return false;   // offset tidak valid: jangan blokir
    if (slot <= 1) return true;                // 0 = tangan kosong/knuckle, 1 = melee
    int type = CurrentType();
    return (type >= 0 && type <= 9);           // 0..9 = tinju sampai gergaji mesin
}

static void AddAngle(const int* offs, int n, float d, bool wrap, float lo, float hi)
{
    for (int i = 0; i < n; i++) {
        float* p = (float*)(TheCamera + offs[i]);
        float v = *p + d;
        if (wrap) {
            const float PI2 = 6.2831853f;
            if (v > 3.1415927f) v -= PI2;
            else if (v < -3.1415927f) v += PI2;
        } else {
            if (v < lo) v = lo;
            if (v > hi) v = hi;
        }
        *p = v;
    }
}


// ---------- pencatat crash (menulis alamat crash ke FJ_log.txt) ----------
static volatile int g_crumb = 0;
static int g_crashFd = -1;
static uintptr_t g_baseGTA = 0, g_baseSamp = 0, g_baseSelf = 0;
static struct sigaction g_oldSegv, g_oldBus, g_oldAbrt, g_oldIll;

static void WStr(const char* t) { if (g_crashFd >= 0) { ssize_t r = write(g_crashFd, t, strlen(t)); (void)r; } }
static void WHex(const char* tag, uintptr_t v)
{
    if (g_crashFd < 0) return;
    char b[64]; int n = 0;
    for (const char* t = tag; *t && n < 24; t++) b[n++] = *t;
    b[n++] = '0'; b[n++] = 'x';
    for (int sh = 28; sh >= 0; sh -= 4) b[n++] = "0123456789abcdef"[(v >> sh) & 0xF];
    b[n++] = '\n';
    ssize_t r = write(g_crashFd, b, n); (void)r;
}
static void CrashHandler(int sig, siginfo_t* si, void* ctx)
{
    WStr("=== CRASH ===\n");
    WHex("sig=", (uintptr_t)sig);
    WHex("fault=", (uintptr_t)si->si_addr);
#if defined(__arm__)
    ucontext_t* uc = (ucontext_t*)ctx;
    WHex("pc=", (uintptr_t)uc->uc_mcontext.arm_pc);
    WHex("lr=", (uintptr_t)uc->uc_mcontext.arm_lr);
#else
    (void)ctx;
#endif
    WHex("crumb=", (uintptr_t)g_crumb);
    WHex("baseGTASA=", g_baseGTA);
    WHex("baseSamp=", g_baseSamp);
    WHex("baseSelf=", g_baseSelf);
    struct sigaction* old = (sig == SIGSEGV) ? &g_oldSegv : (sig == SIGBUS) ? &g_oldBus
                          : (sig == SIGILL) ? &g_oldIll : &g_oldAbrt;
    sigaction(sig, old, nullptr);   // kembalikan handler asli lalu biarkan crash berjalan normal
}
static void InstallCrashHandler(const char* path)
{
    g_crashFd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    Dl_info di;
    if (dladdr((void*)&CrashHandler, &di)) g_baseSelf = (uintptr_t)di.dli_fbase;
    struct sigaction sa; memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = CrashHandler; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &g_oldSegv);
    sigaction(SIGBUS,  &sa, &g_oldBus);
    sigaction(SIGILL,  &sa, &g_oldIll);
    sigaction(SIGABRT, &sa, &g_oldAbrt);
}

static int  g_downFrames[10];
static int  g_id = -1;
static float g_px = 0, g_py = 0;          // titik awal sentuhan (pusat joystick)
static float g_realX = 0, g_realY = 0;    // posisi jempol sebenarnya
static float g_ovX = -1e9f, g_ovY = -1e9f; // posisi palsu yang terakhir kita tulis ke game
static long g_lastMs = 0;
static int  g_attackCalls = 0, g_dragFrames = 0;

static void Tick()
{
    g_crumb = 1;
    long now = NowMs();
    float dt = g_lastMs ? (now - g_lastMs) / 1000.0f : 0.016f;
    g_lastMs = now;
    if (dt > 0.05f) dt = 0.05f;
    if (dt < 0.0f)  dt = 0.016f;

    int maxT = pMaxTouches ? *pMaxTouches : 4;
    if (maxT < 1) maxT = 1;
    if (maxT > 10) maxT = 10;

    for (int i = 0; i < maxT; i++) {
        if (IsTouchDown(i)) g_downFrames[i]++;
        else { g_downFrames[i] = 0; if (g_id == i) { LogLine("akhir: sentuhan dilepas (IsTouchDown=false) real=(%.0f,%.0f) frames=%d attackCalls=%d\n", g_realX, g_realY, g_dragFrames, g_attackCalls); g_id = -1; } }
    }

    g_crumb = 2;
    // mulai geseran: sentuhan baru yang jatuh di dalam area tombol tembak
    if (g_id < 0) {
        for (int i = 0; i < maxT; i++) {
            if (g_downFrames[i] != 2) continue;
            float x = cachedPos[i*2], y = cachedPos[i*2+1];
            float dx = x - C.cx, dy = y - C.cy;
            if (dx*dx + dy*dy > C.radius * C.radius) continue;
            if (IsMelee()) { LogMelee(now, CurrentSlot()); continue; }
            g_id = i; g_px = x; g_py = y;
            g_realX = x; g_realY = y; g_ovX = x; g_ovY = y; g_attackCalls = 0; g_dragFrames = 0;
            LogStart(now, x, y, CurrentSlot(), CurrentType());
            break;
        }
    }
    if (g_id < 0) return;

    if (IsMelee()) { LogLine("akhir: berganti ke melee\n"); g_id = -1; return; }   // ganti ke melee saat menggeser -> berhenti

    g_crumb = 4;
    // posisi baru dari input? (beda dengan yang terakhir kita tulis) -> itu jempol asli
    float rx = cachedPos[g_id*2], ry = cachedPos[g_id*2+1];
    if (rx != g_ovX || ry != g_ovY) { g_realX = rx; g_realY = ry; }

    float ax = (g_realX - g_px) / C.maxdrag;
    float ay = (g_realY - g_py) / C.maxdrag;
    float len = sqrtf(ax*ax + ay*ay);
    if (len > 1.0f) { ax /= len; ay /= len; len = 1.0f; }
    if (++g_dragFrames % 20 == 0)
        LogLine("geser real=(%.0f,%.0f) off=(%.0f,%.0f) len=%.2f attackCalls=%d touch=%d\n",
                g_realX, g_realY, g_realX - g_px, g_realY - g_py, len, g_attackCalls, (int)IsTouchDown(g_id));
    if (len < C.deadzone) return;

    // geser kanan -> pandangan ke kanan (sudut horizontal berkurang)
    float dBeta  = -ax * C.speed_x * dt * (C.invert_x ? -1.0f : 1.0f);
// FireJoystick v2 - tombol tembak berfungsi seperti joystick kamera.
// Menggeser jempol dari titik awal di tombol tembak -> kamera berputar terus
// ke arah geseran (seperti tombol hydraulics). Nonaktif untuk senjata melee.
// Cara kerja: menambah sudut langsung di struktur TheCamera (hasil diagnostik log).
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <stdarg.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>

#ifndef FJ_STAGE
#define FJ_STAGE 9
#endif

MYMODCFG(net.user.firejoystick, FireJoystick, 2.4, YourName)

// ---- offset di TheCamera (dari log diagnostik kamu) ----
static const int BETA_OFFS[]  = { 0x1ec, 0x204, 0x36c };   // sudut horizontal
static const int ALPHA_OFFS[] = { 0x1e8, 0x1f4 };          // sudut vertikal
#define ALPHA_MIN (-1.0f)
#define ALPHA_MAX ( 1.2f)
// ---- offset di CPed (diturunkan dari disassembly libGTASA kamu) ----
#define PED_ACTIVE_WEAPON_SLOT_OFF 0x71C   // dari CPed::SetCurrentWeapon(int)
#define PED_WEAPONS_OFF            0x5A4   // m_aWeapons[], tiap elemen 0x1C byte, tipe di +0
#define WEAPON_STRIDE              0x1C

struct FJConfig {
    float cx = 2175.0f, cy = 755.0f, radius = 190.0f;  // area tombol tembak (pixel)
    float maxdrag = 150.0f;                            // jarak geser = putaran penuh
    float deadzone = 0.08f;
    float speed_x = 5.5f, speed_y = 3.5f;              // radian per detik
    int   invert_x = 0, invert_y = 0;
    int   melee_check = 1;
    int   hold_fire = 1;       // 1 = tembakan tetap jalan walau jempol keluar dari tombol
} C;

typedef bool  (*IsTouchDown_t)(int);
typedef void* (*FindPlayerPed_t)(int);
static IsTouchDown_t   IsTouchDown   = nullptr;
static FindPlayerPed_t FindPlayerPed = nullptr;
static float*   cachedPos   = nullptr;
static int*     pMaxTouches = nullptr;
static uint8_t* TheCamera   = nullptr;

static FILE* g_log = nullptr;
static int   g_lines = 0;
static char  g_dir[256];

static long NowMs() {
    timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void LoadConfig(const char* path)
{
    FILE* f = fopen(path, "r");
    if (!f) {   // buat file default supaya bisa diedit lewat file manager
        f = fopen(path, "w");
        if (f) {
            fprintf(f, "cx=%.0f\ncy=%.0f\nradius=%.0f\nmaxdrag=%.0f\ndeadzone=%.2f\n"
                       "speed_x=%.2f\nspeed_y=%.2f\ninvert_x=0\ninvert_y=0\nmelee_check=1\nhold_fire=1\n",
                    C.cx, C.cy, C.radius, C.maxdrag, C.deadzone, C.speed_x, C.speed_y);
            fclose(f);
        }
        return;
    }
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char k[48]; float v;
        if (sscanf(line, " %47[^= ] = %f", k, &v) != 2) continue;
        if      (!strcmp(k, "cx")) C.cx = v;
        else if (!strcmp(k, "cy")) C.cy = v;
        else if (!strcmp(k, "radius")) C.radius = v;
        else if (!strcmp(k, "maxdrag")) C.maxdrag = v;
        else if (!strcmp(k, "deadzone")) C.deadzone = v;
        else if (!strcmp(k, "speed_x")) C.speed_x = v;
        else if (!strcmp(k, "speed_y")) C.speed_y = v;
        else if (!strcmp(k, "invert_x")) C.invert_x = (int)v;
        else if (!strcmp(k, "invert_y")) C.invert_y = (int)v;
        else if (!strcmp(k, "melee_check")) C.melee_check = (int)v;
        else if (!strcmp(k, "hold_fire")) C.hold_fire = (int)v;
    }
    fclose(f);
}

static void LogLine(const char* fmt, ...)
{
    if (!g_log || g_lines > 1500) return;
    va_list ap; va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fflush(g_log); g_lines++;
}
static void LogStart(long t, float x, float y, int slot, int type)
{
    if (!g_log || g_lines > 300) return;
    fprintf(g_log, "mulai t=%ld pos=(%.0f,%.0f) slot=%d type=%d\n", t, x, y, slot, type);
    fflush(g_log); g_lines++;
}
static void LogMelee(long t, int slot)
{
    if (!g_log || g_lines > 300) return;
    fprintf(g_log, "melee diabaikan t=%ld slot=%d\n", t, slot);
    fflush(g_log); g_lines++;
}

static int CurrentSlot()
{
    if (!FindPlayerPed) return -1;
    uint8_t* ped = (uint8_t*)FindPlayerPed(-1);
    if (!ped) return -2;
    return ped[PED_ACTIVE_WEAPON_SLOT_OFF];
}
static int CurrentType()
{
    if (!FindPlayerPed) return -1;
    uint8_t* ped = (uint8_t*)FindPlayerPed(-1);
    if (!ped) return -2;
    int slot = ped[PED_ACTIVE_WEAPON_SLOT_OFF];
    if (slot > 12) return -3;
    return *(int*)(ped + PED_WEAPONS_OFF + slot * WEAPON_STRIDE);
}
// true = senjata melee (kontrol dimatikan). Jika offset tidak masuk akal: jangan blokir.
static bool IsMelee()
{
    if (!C.melee_check) return false;
    int slot = CurrentSlot();
    if (slot < 0 || slot > 12) return false;   // offset tidak valid: jangan blokir
    if (slot <= 1) return true;                // 0 = tangan kosong/knuckle, 1 = melee
    int type = CurrentType();
    return (type >= 0 && type <= 9);           // 0..9 = tinju sampai gergaji mesin
}

static void AddAngle(const int* offs, int n, float d, bool wrap, float lo, float hi)
{
    for (int i = 0; i < n; i++) {
        float* p = (float*)(TheCamera + offs[i]);
        float v = *p + d;
        if (wrap) {
            const float PI2 = 6.2831853f;
            if (v > 3.1415927f) v -= PI2;
            else if (v < -3.1415927f) v += PI2;
        } else {
            if (v < lo) v = lo;
            if (v > hi) v = hi;
        }
        *p = v;
    }
}


// ---------- pencatat crash (menulis alamat crash ke FJ_log.txt) ----------
static volatile int g_crumb = 0;
static int g_crashFd = -1;
static uintptr_t g_baseGTA = 0, g_baseSamp = 0, g_baseSelf = 0;
static struct sigaction g_oldSegv, g_oldBus, g_oldAbrt, g_oldIll;

static void WStr(const char* t) { if (g_crashFd >= 0) { ssize_t r = write(g_crashFd, t, strlen(t)); (void)r; } }
static void WHex(const char* tag, uintptr_t v)
{
    if (g_crashFd < 0) return;
    char b[64]; int n = 0;
    for (const char* t = tag; *t && n < 24; t++) b[n++] = *t;
    b[n++] = '0'; b[n++] = 'x';
    for (int sh = 28; sh >= 0; sh -= 4) b[n++] = "0123456789abcdef"[(v >> sh) & 0xF];
    b[n++] = '\n';
    ssize_t r = write(g_crashFd, b, n); (void)r;
}
static void CrashHandler(int sig, siginfo_t* si, void* ctx)
{
    WStr("=== CRASH ===\n");
    WHex("sig=", (uintptr_t)sig);
    WHex("fault=", (uintptr_t)si->si_addr);
#if defined(__arm__)
    ucontext_t* uc = (ucontext_t*)ctx;
    WHex("pc=", (uintptr_t)uc->uc_mcontext.arm_pc);
    WHex("lr=", (uintptr_t)uc->uc_mcontext.arm_lr);
#else
    (void)ctx;
#endif
    WHex("crumb=", (uintptr_t)g_crumb);
    WHex("baseGTASA=", g_baseGTA);
    WHex("baseSamp=", g_baseSamp);
    WHex("baseSelf=", g_baseSelf);
    struct sigaction* old = (sig == SIGSEGV) ? &g_oldSegv : (sig == SIGBUS) ? &g_oldBus
                          : (sig == SIGILL) ? &g_oldIll : &g_oldAbrt;
    sigaction(sig, old, nullptr);   // kembalikan handler asli lalu biarkan crash berjalan normal
}
static void InstallCrashHandler(const char* path)
{
    g_crashFd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    Dl_info di;
    if (dladdr((void*)&CrashHandler, &di)) g_baseSelf = (uintptr_t)di.dli_fbase;
    struct sigaction sa; memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = CrashHandler; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &g_oldSegv);
    sigaction(SIGBUS,  &sa, &g_oldBus);
    sigaction(SIGILL,  &sa, &g_oldIll);
    sigaction(SIGABRT, &sa, &g_oldAbrt);
}

static int  g_downFrames[10];
static int  g_id = -1;
static float g_px = 0, g_py = 0;          // titik awal sentuhan (pusat joystick)
static float g_realX = 0, g_realY = 0;    // posisi jempol sebenarnya
static float g_ovX = -1e9f, g_ovY = -1e9f; // posisi palsu yang terakhir kita tulis ke game
static long g_lastMs = 0;
static int  g_dragFrames = 0, g_forced = 0;

static void Tick()
{
    g_crumb = 1;
    long now = NowMs();
    float dt = g_lastMs ? (now - g_lastMs) / 1000.0f : 0.016f;
    g_lastMs = now;
    if (dt > 0.05f) dt = 0.05f;
    if (dt < 0.0f)  dt = 0.016f;

    int maxT = pMaxTouches ? *pMaxTouches : 4;
    if (maxT < 1) maxT = 1;
    if (maxT > 10) maxT = 10;

    for (int i = 0; i < maxT; i++) {
        if (IsTouchDown(i)) g_downFrames[i]++;
        else { g_downFrames[i] = 0; if (g_id == i) { LogLine("akhir: sentuhan dilepas (IsTouchDown=false) real=(%.0f,%.0f) frames=%d forced=%d\n", g_realX, g_realY, g_dragFrames, g_forced); g_id = -1; } }
    }

    g_crumb = 2;
    // mulai geseran: sentuhan baru yang jatuh di dalam area tombol tembak
    if (g_id < 0) {
        for (int i = 0; i < maxT; i++) {
            if (g_downFrames[i] != 2) continue;
            float x = cachedPos[i*2], y = cachedPos[i*2+1];
            float dx = x - C.cx, dy = y - C.cy;
            if (dx*dx + dy*dy > C.radius * C.radius) continue;
            if (IsMelee()) { LogMelee(now, CurrentSlot()); continue; }
            g_id = i; g_px = x; g_py = y;
            g_realX = x; g_realY = y; g_ovX = x; g_ovY = y; g_forced = 0; g_dragFrames = 0;
            LogStart(now, x, y, CurrentSlot(), CurrentType());
            break;
        }
    }
    if (g_id < 0) return;

    if (IsMelee()) { LogLine("akhir: berganti ke melee\n"); g_id = -1; return; }   // ganti ke melee saat menggeser -> berhenti

    g_crumb = 4;
    g_realX = cachedPos[g_id*2];
    g_realY = cachedPos[g_id*2+1];

    float ax = (g_realX - g_px) / C.maxdrag;
    float ay = (g_realY - g_py) / C.maxdrag;
    float len = sqrtf(ax*ax + ay*ay);
    if (len > 1.0f) { ax /= len; ay /= len; len = 1.0f; }
    if (++g_dragFrames % 20 == 0)
        LogLine("geser real=(%.0f,%.0f) off=(%.0f,%.0f) len=%.2f forced=%d beta=%.3f alpha=%.3f\n",
                g_realX, g_realY, g_realX - g_px, g_realY - g_py, len, g_forced,
                *(float*)(TheCamera + 0x1ec), *(float*)(TheCamera + 0x1e8));
    if (len < C.deadzone) return;

    // geser kanan -> pandangan ke kanan (sudut horizontal berkurang)
    float dBeta  = -ax * C.speed_x * dt * (C.invert_x ? -1.0f : 1.0f);
    float dAlpha = -ay * C.speed_y * dt * (C.invert_y ? -1.0f : 1.0f);
    AddAngle(BETA_OFFS,  3, dBeta,  true,  0, 0);
    AddAngle(ALPHA_OFFS, 2, dAlpha, false, ALPHA_MIN, ALPHA_MAX);
}


// ---- CPad::GetWeapon(CPed*, bool): "apakah tombol tembak ditekan?"
// Selama jempol masih menahan geseran dari tombol tembak, selalu jawab "ya".
uint32_t (*GetWeapon_orig)(void*, void*, uint32_t);
uint32_t GetWeapon_hook(void* self, void* ped, uint32_t b)
{
    uint32_t r = GetWeapon_orig(self, ped, b);
    if (g_id >= 0 && C.hold_fire) {
        void* pl = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
        if (!pl || ped == pl) { g_forced++; return 1; }
    }
    return r;
}

void (*UpdatePads_orig)();
void UpdatePads_hook()
{
    g_crumb = 10;
    UpdatePads_orig();
    g_crumb = 11;
    Tick();
    g_crumb = 12;
}

extern "C" void OnModLoad()
{
    logger->SetTag("FireJoystick");
    void* h = aml->GetLibHandle("libGTASA.so");
    if (!h) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    IsTouchDown   = (IsTouchDown_t)aml->GetSym(h, "_ZN15CTouchInterface11IsTouchDownEi");
    FindPlayerPed = (FindPlayerPed_t)aml->GetSym(h, "_Z13FindPlayerPedi");
    cachedPos     = (float*)aml->GetSym(h, "_ZN15CTouchInterface14m_vecCachedPosE");
    pMaxTouches   = (int*)aml->GetSym(h, "_ZN15CTouchInterface13m_nMaxTouchesE");
    TheCamera     = (uint8_t*)aml->GetSym(h, "TheCamera");
    void* upd     = (void*)aml->GetSym(h, "_ZN4CPad10UpdatePadsEv");
    if (!IsTouchDown || !cachedPos || !TheCamera || !upd) { logger->Error("Simbol tidak lengkap"); return; }

    char pkg[128] = {0};
    FILE* f = fopen("/proc/self/cmdline", "r");
    if (f) { fread(pkg, 1, sizeof(pkg) - 1, f); fclose(f); }
    snprintf(g_dir, sizeof(g_dir), "/storage/emulated/0/Android/data/%s/files", pkg);

    char path[320];
    snprintf(path, sizeof(path), "%s/FireJoystick.ini", g_dir);
    LoadConfig(path);
    snprintf(path, sizeof(path), "%s/FJ_log.txt", g_dir);
    g_log = fopen(path, "a");
    if (g_log) { fprintf(g_log, "=== FireJoystick v2 stage=%d ===\n", FJ_STAGE); fflush(g_log); }

    g_baseGTA  = (uintptr_t)aml->GetLib("libGTASA.so");
    g_baseSamp = (uintptr_t)aml->GetLib("libsamp.so");
    InstallCrashHandler(path);
    if (g_log) { fprintf(g_log, "base GTASA=0x%x samp=0x%x\n", (unsigned)g_baseGTA, (unsigned)g_baseSamp); fflush(g_log); }

    void* gw = (void*)aml->GetSym(h, "_ZN4CPad9GetWeaponEP4CPedb");
    aml->Hook(upd, (void*)UpdatePads_hook, (void**)&UpdatePads_orig);
    if (gw) aml->Hook(gw, (void*)GetWeapon_hook, (void**)&GetWeapon_orig);
    else if (g_log) { fprintf(g_log, "CPad::GetWeapon tidak ditemukan\n"); fflush(g_log); }
    logger->Info("FireJoystick v2.1 aktif");
}
