// FireJoystick - build DIAGNOSTIK stage 7 (tidak mengubah kontrol)
// Mencatat nilai asli dari semua kandidat jalur kamera/analog ke FJ_log.txt
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <math.h>

#ifndef FJ_STAGE
#define FJ_STAGE 7
#endif

MYMODCFG(net.user.firejoystick, FireJoystick, 1.3, YourName)

typedef bool (*IsTouchDown_t)(int);
static IsTouchDown_t IsTouchDown = nullptr;
static float* cachedPos = nullptr;
static int*   pMaxTouches = nullptr;

static FILE* g_log = nullptr;
static int g_lines = 0;
static bool  g_fire = false;
static float g_fx = 0, g_fy = 0;

static long NowMs() {
    timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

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

static void Log2(const char* name, int id, float a, float b, uint32_t raw)
{
    if (!g_log || g_lines > 5000) return;
    fprintf(g_log, "%ld %s id=%d out=(%.4f,%.4f) raw=0x%08x fire=%d\n",
            NowMs(), name, id, a, b, raw, g_fire ? 1 : 0);
    fflush(g_log);
    g_lines++;
}
static bool Changed(float* last, float a, float b) {
    bool c = fabsf(a - last[0]) > 0.0005f || fabsf(b - last[1]) > 0.0005f;
    last[0] = a; last[1] = b; return c;
}

// ---- UpdatePads: baca sentuhan (hook ini terbukti stabil)
void (*UpdatePads_orig)();
void UpdatePads_hook()
{
    UpdatePads_orig();
    int maxT = pMaxTouches ? *pMaxTouches : 4;
    if (maxT < 1) maxT = 1; if (maxT > 10) maxT = 10;
    bool found = false;
    for (int i = 0; i < maxT; i++) {
        if (!IsTouchDown(i)) continue;
        float x = cachedPos[i*2], y = cachedPos[i*2+1];
        if (x > 1900.0f) { g_fx = x; g_fy = y; found = true; }
    }
    g_fire = found;
}

// ---- CPad::GetRightAnalogue / GetLeftAnalogue (this, CVector2D*)
static float lastRA[2], lastLA[2];
uint32_t (*RA_orig)(void*, float*);
uint32_t RA_hook(void* self, float* out) {
    uint32_t r = RA_orig(self, out);
    if (out && (out[0] != 0 || out[1] != 0) && Changed(lastRA, out[0], out[1])) Log2("PadRightAnalogue", -1, out[0], out[1], r);
    return r;
}
uint32_t (*LA_orig)(void*, float*);
uint32_t LA_hook(void* self, float* out) {
    uint32_t r = LA_orig(self, out);
    if (out && (out[0] != 0 || out[1] != 0) && Changed(lastLA, out[0], out[1])) Log2("PadLeftAnalogue", -1, out[0], out[1], r);
    return r;
}

// ---- CPad::GetLookLeft/Right(bool)
static uint32_t lastLL = 0, lastLRt = 0;
uint32_t (*LL_orig)(void*, uint32_t);
uint32_t LL_hook(void* self, uint32_t b) {
    uint32_t r = LL_orig(self, b);
    if ((r & 0xff) != lastLL) { lastLL = r & 0xff; if (lastLL) Log2("PadGetLookLeft", (int)b, 0, 0, r); }
    return r;
}
uint32_t (*LRt_orig)(void*, uint32_t);
uint32_t LRt_hook(void* self, uint32_t b) {
    uint32_t r = LRt_orig(self, b);
    if ((r & 0xff) != lastLRt) { lastLRt = r & 0xff; if (lastLRt) Log2("PadGetLookRight", (int)b, 0, 0, r); }
    return r;
}

// ---- CTouchInterface::GetWidgetValue2(WidgetIDs, float*, float*)  (static)
static float lastW[128][2];
uint32_t (*TW2_orig)(int, float*, float*);
uint32_t TW2_hook(int id, float* x, float* y) {
    uint32_t r = TW2_orig(id, x, y);
    if (x && y && (*x != 0 || *y != 0) && id >= 0 && id < 128 && Changed(lastW[id], *x, *y))
        Log2("TouchGetWidgetValue2", id, *x, *y, r);
    return r;
}

// ---- CWidgetRegionLook::GetWidgetValue2(this, float*, float*)
static float lastRL[2];
uint32_t (*RL2_orig)(void*, float*, float*);
uint32_t RL2_hook(void* self, float* x, float* y) {
    uint32_t r = RL2_orig(self, x, y);
    if (x && y && (*x != 0 || *y != 0) && Changed(lastRL, *x, *y))
        Log2("RegionLookValue2", -1, *x, *y, r);
    return r;
}

extern "C" void OnModLoad()
{
    logger->SetTag("FireJoystick");
    void* h = aml->GetLibHandle("libGTASA.so");
    if (!h) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    IsTouchDown = (IsTouchDown_t)aml->GetSym(h, "_ZN15CTouchInterface11IsTouchDownEi");
    cachedPos   = (float*)aml->GetSym(h, "_ZN15CTouchInterface14m_vecCachedPosE");
    pMaxTouches = (int*)aml->GetSym(h, "_ZN15CTouchInterface13m_nMaxTouchesE");
    void* upd = (void*)aml->GetSym(h, "_ZN4CPad10UpdatePadsEv");
    void* ra  = (void*)aml->GetSym(h, "_ZN4CPad16GetRightAnalogueEP9CVector2D");
    void* la  = (void*)aml->GetSym(h, "_ZN4CPad15GetLeftAnalogueEP9CVector2D");
    void* ll  = (void*)aml->GetSym(h, "_ZN4CPad11GetLookLeftEb");
    void* lr  = (void*)aml->GetSym(h, "_ZN4CPad12GetLookRightEb");
    void* tw2 = (void*)aml->GetSym(h, "_ZN15CTouchInterface15GetWidgetValue2ENS_9WidgetIDsEPfS1_");
    void* rl2 = (void*)aml->GetSym(h, "_ZN17CWidgetRegionLook15GetWidgetValue2EPfS0_");

    if (!IsTouchDown || !cachedPos || !upd || !ra || !la || !ll || !lr || !tw2 || !rl2) {
        logger->Error("Simbol tidak lengkap"); return;
    }
    OpenLog();
    aml->Hook(upd, (void*)UpdatePads_hook, (void**)&UpdatePads_orig);
    aml->Hook(ra,  (void*)RA_hook,  (void**)&RA_orig);
    aml->Hook(la,  (void*)LA_hook,  (void**)&LA_orig);
    aml->Hook(ll,  (void*)LL_hook,  (void**)&LL_orig);
    aml->Hook(lr,  (void*)LRt_hook, (void**)&LRt_orig);
    aml->Hook(tw2, (void*)TW2_hook, (void**)&TW2_orig);
    aml->Hook(rl2, (void*)RL2_hook, (void**)&RL2_orig);
    logger->Info("Diagnostik stage %d aktif", FJ_STAGE);
}
