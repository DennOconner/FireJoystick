// FireJoystick - build DIAGNOSTIK stage 5/6 (tidak mengubah kontrol)
// Stage 5: hook CPad::LookAround*   Stage 6: hook CPad::AimWeapon*
// Hook hanya meneruskan nilai asli dan mencatatnya ke FJ_log.txt.
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#ifndef FJ_STAGE
#define FJ_STAGE 5
#endif

MYMODCFG(net.user.firejoystick, FireJoystick, 1.2, YourName)

typedef bool (*IsTouchDown_t)(int);
static IsTouchDown_t IsTouchDown = nullptr;
static float* cachedPos = nullptr;
static int*   pMaxTouches = nullptr;

static FILE* g_log = nullptr;
static int g_lines = 0, g_frame = 0;

// status sentuhan di area kanan layar (kandidat tombol tembak)
static bool  g_fire = false;
static float g_fx = 0, g_fy = 0, g_px = 0, g_py = 0;

static void OpenLog()
{
    char pkg[128] = {0};
    FILE* f = fopen("/proc/self/cmdline", "r");
    if (f) { fread(pkg, 1, sizeof(pkg) - 1, f); fclose(f); }
    char path[320];
    snprintf(path, sizeof(path), "/storage/emulated/0/Android/data/%s/files/FJ_log.txt", pkg);
    g_log = fopen(path, "a");
    if (!g_log) { snprintf(path, sizeof(path), "/sdcard/FJ_log.txt"); g_log = fopen(path, "a"); }
    if (g_log) { fprintf(g_log, "=== start stage=%d pkg=%s ===\n", FJ_STAGE, pkg); fflush(g_log); }
}

static void Logf(const char* name, uint32_t raw, const char* extra)
{
    if (!g_log || g_lines > 4000) return;
    float fv; memcpy(&fv, &raw, 4);
    fprintf(g_log, "%s raw=0x%08x int=%d float=%.5f %s fire=%d pos=(%.0f,%.0f) off=(%.0f,%.0f)\n",
            name, raw, (int)raw, fv, extra, g_fire ? 1 : 0, g_fx, g_fy, g_fx - g_px, g_fy - g_py);
    fflush(g_log);
    g_lines++;
}

// ---- UpdatePads: baca sentuhan lewat fungsi game (aman, hook ini terbukti stabil)
void (*UpdatePads_orig)();
void UpdatePads_hook()
{
    UpdatePads_orig();
    int maxT = pMaxTouches ? *pMaxTouches : 4;
    if (maxT < 1) maxT = 1;
    if (maxT > 10) maxT = 10;
    bool found = false;
    for (int i = 0; i < maxT; i++) {
        if (!IsTouchDown(i)) continue;
        float x = cachedPos[i*2], y = cachedPos[i*2+1];
        if (x > 1900.0f) {               // area tombol tembak (kanan layar)
            if (!g_fire) { g_px = x; g_py = y; }
            g_fx = x; g_fy = y; found = true;
        }
    }
    g_fire = found;
    g_frame++;
}

// ---- Getter hooks: nilai dikembalikan APA ADANYA (raw 32 bit di r0)
#define PASS_LOG(NAME, ORIG, LASTVAR, EXTRA) \
    static uint32_t LASTVAR = 0xDEADBEEF;

static uint32_t lastLR = 0xDEADBEEF, lastUD = 0xDEADBEEF, lastALR = 0xDEADBEEF, lastAUD = 0xDEADBEEF;

uint32_t (*LookLR_orig)(void*);
uint32_t LookLR_hook(void* self) {
    uint32_t r = LookLR_orig(self);
    if (r != 0 && (r != lastLR || g_frame % 30 == 0)) Logf("LookLR", r, "");
    lastLR = r; return r;
}
uint32_t (*LookUD_orig)(void*);
uint32_t LookUD_hook(void* self) {
    uint32_t r = LookUD_orig(self);
    if (r != 0 && (r != lastUD || g_frame % 30 == 0)) Logf("LookUD", r, "");
    lastUD = r; return r;
}
uint32_t (*AimLR_orig)(void*, void*, bool*);
uint32_t AimLR_hook(void* self, void* ped, bool* fl) {
    uint32_t r = AimLR_orig(self, ped, fl);
    if (r != 0 && (r != lastALR || g_frame % 30 == 0)) {
        char e[32]; snprintf(e, sizeof(e), "flag=%d", fl ? (int)*fl : -1);
        Logf("AimLR", r, e);
    }
    lastALR = r; return r;
}
uint32_t (*AimUD_orig)(void*, void*, bool*);
uint32_t AimUD_hook(void* self, void* ped, bool* fl) {
    uint32_t r = AimUD_orig(self, ped, fl);
    if (r != 0 && (r != lastAUD || g_frame % 30 == 0)) {
        char e[32]; snprintf(e, sizeof(e), "flag=%d", fl ? (int)*fl : -1);
        Logf("AimUD", r, e);
    }
    lastAUD = r; return r;
}

extern "C" void OnModLoad()
{
    logger->SetTag("FireJoystick");
    void* h = aml->GetLibHandle("libGTASA.so");
    if (!h) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    IsTouchDown = (IsTouchDown_t)aml->GetSym(h, "_ZN15CTouchInterface11IsTouchDownEi");
    cachedPos   = (float*)aml->GetSym(h, "_ZN15CTouchInterface14m_vecCachedPosE");
    pMaxTouches = (int*)aml->GetSym(h, "_ZN15CTouchInterface13m_nMaxTouchesE");
    void* upd   = (void*)aml->GetSym(h, "_ZN4CPad10UpdatePadsEv");
    void* lookLR= (void*)aml->GetSym(h, "_ZN4CPad19LookAroundLeftRightEv");
    void* lookUD= (void*)aml->GetSym(h, "_ZN4CPad16LookAroundUpDownEv");
    void* aimLR = (void*)aml->GetSym(h, "_ZN4CPad18AimWeaponLeftRightEP4CPedPb");
    void* aimUD = (void*)aml->GetSym(h, "_ZN4CPad15AimWeaponUpDownEP4CPedPb");

    if (!IsTouchDown || !cachedPos || !upd || !lookLR || !lookUD || !aimLR || !aimUD) {
        logger->Error("Simbol tidak lengkap"); return;
    }
    OpenLog();
    aml->Hook(upd, (void*)UpdatePads_hook, (void**)&UpdatePads_orig);
#if FJ_STAGE == 5
    aml->Hook(lookLR, (void*)LookLR_hook, (void**)&LookLR_orig);
    aml->Hook(lookUD, (void*)LookUD_hook, (void**)&LookUD_orig);
#elif FJ_STAGE == 6
    aml->Hook(aimLR, (void*)AimLR_hook, (void**)&AimLR_orig);
    aml->Hook(aimUD, (void*)AimUD_hook, (void**)&AimUD_orig);
#endif
    logger->Info("Diagnostik stage %d aktif", FJ_STAGE);
}
