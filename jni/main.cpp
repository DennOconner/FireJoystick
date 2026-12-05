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

#ifndef FJ_STAGE
#define FJ_STAGE 9
#endif

MYMODCFG(net.user.firejoystick, FireJoystick, 2.0, YourName)

// ---- offset di TheCamera (dari log diagnostik kamu) ----
static const int BETA_OFFS[]  = { 0x1ec, 0x204, 0x36c };   // sudut horizontal
static const int ALPHA_OFFS[] = { 0x1e8, 0x1f4 };          // sudut vertikal
#define ALPHA_MIN (-1.0f)
#define ALPHA_MAX ( 1.2f)
// ---- offset di CPed (BELUM terverifikasi; dicek aman saat runtime) ----
#define PED_ACTIVE_WEAPON_SLOT_OFF 0x718

struct FJConfig {
    float cx = 2175.0f, cy = 755.0f, radius = 190.0f;  // area tombol tembak (pixel)
    float maxdrag = 230.0f;                            // jarak geser = putaran penuh
    float deadzone = 0.08f;
    float speed_x = 2.6f, speed_y = 1.6f;              // radian per detik
    int   invert_x = 0, invert_y = 0;
    int   melee_check = 1;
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
                       "speed_x=%.2f\nspeed_y=%.2f\ninvert_x=0\ninvert_y=0\nmelee_check=1\n",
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
    }
    fclose(f);
}

static void LogStart(long t, float x, float y, int slot)
{
    if (!g_log || g_lines > 300) return;
    fprintf(g_log, "mulai t=%ld pos=(%.0f,%.0f) slot=%d\n", t, x, y, slot);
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
// true = senjata melee (kontrol dimatikan). Jika offset tidak masuk akal: jangan blokir.
static bool IsMelee()
{
    if (!C.melee_check) return false;
    int s = CurrentSlot();
    if (s < 0 || s > 12) return false;
    return s <= 1;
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

static int  g_downFrames[10];
static int  g_id = -1;
static float g_px = 0, g_py = 0;
static long g_lastMs = 0;

static void Tick()
{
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
        else { g_downFrames[i] = 0; if (g_id == i) g_id = -1; }
    }

    // mulai geseran: sentuhan baru yang jatuh di dalam area tombol tembak
    if (g_id < 0) {
        for (int i = 0; i < maxT; i++) {
            if (g_downFrames[i] != 2) continue;
            float x = cachedPos[i*2], y = cachedPos[i*2+1];
            float dx = x - C.cx, dy = y - C.cy;
            if (dx*dx + dy*dy > C.radius * C.radius) continue;
            if (IsMelee()) { LogMelee(now, CurrentSlot()); continue; }
            g_id = i; g_px = x; g_py = y;
            LogStart(now, x, y, CurrentSlot());
            break;
        }
    }
    if (g_id < 0) return;

    if (IsMelee()) { g_id = -1; return; }   // ganti ke melee saat menggeser -> berhenti

    float ax = (cachedPos[g_id*2]   - g_px) / C.maxdrag;
    float ay = (cachedPos[g_id*2+1] - g_py) / C.maxdrag;
    float len = sqrtf(ax*ax + ay*ay);
    if (len > 1.0f) { ax /= len; ay /= len; len = 1.0f; }
    if (len < C.deadzone) return;

    // geser kanan -> pandangan ke kanan (sudut horizontal berkurang)
    float dBeta  = -ax * C.speed_x * dt * (C.invert_x ? -1.0f : 1.0f);
    float dAlpha =  ay * C.speed_y * dt * (C.invert_y ? -1.0f : 1.0f);
    AddAngle(BETA_OFFS,  3, dBeta,  true,  0, 0);
    AddAngle(ALPHA_OFFS, 2, dAlpha, false, ALPHA_MIN, ALPHA_MAX);
}

void (*UpdatePads_orig)();
void UpdatePads_hook()
{
    UpdatePads_orig();
    Tick();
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

    aml->Hook(upd, (void*)UpdatePads_hook, (void**)&UpdatePads_orig);
    logger->Info("FireJoystick v2 aktif");
}
