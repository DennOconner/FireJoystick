// FireJoystick - build DIAGNOSTIK (stage 4)
// Tanpa hook touch. Hanya mencatat data sentuhan ke file log. TIDAK mengubah kontrol.
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

MYMODCFG(net.user.firejoystick, FireJoystick, 1.1, YourName)

typedef void* (*GetPad_t)(int);
typedef bool  (*IsTouchDown_t)(int);
typedef bool  (*IsHeldDown_t)(int, int);

static GetPad_t      CPad_GetPad = nullptr;
static IsTouchDown_t IsTouchDown = nullptr;
static IsHeldDown_t  IsHeldDown  = nullptr;
static float* cachedPos = nullptr;
static int*   pMaxTouches = nullptr;

static FILE* g_log = nullptr;
static int g_frame = 0, g_lines = 0;

static void OpenLog()
{
    char pkg[128] = {0};
    FILE* f = fopen("/proc/self/cmdline", "r");
    if (f) { fread(pkg, 1, sizeof(pkg) - 1, f); fclose(f); }

    char path[320];
    snprintf(path, sizeof(path), "/storage/emulated/0/Android/data/%s/files/FJ_log.txt", pkg);
    g_log = fopen(path, "a");
    if (!g_log) {
        snprintf(path, sizeof(path), "/sdcard/FJ_log.txt");
        g_log = fopen(path, "a");
    }
    if (g_log) {
        fprintf(g_log, "=== start pkg=%s path=%s ===\n", pkg, path);
        fflush(g_log);
    }
    logger->Info("Log file: %s (open=%d)", path, g_log != nullptr);
}

void (*CPad_UpdatePads_orig)();
void CPad_UpdatePads_hook()
{
    CPad_UpdatePads_orig();
    if (!g_log || g_lines > 3000) return;
    if (++g_frame % 10) return;

    int maxT = pMaxTouches ? *pMaxTouches : 5;
    if (maxT < 1) maxT = 1;
    if (maxT > 10) maxT = 10;

    bool down[10];
    bool any = false;
    for (int i = 0; i < maxT; i++) { down[i] = IsTouchDown(i); any |= down[i]; }
    if (!any) return;

    char line[900];
    int n = snprintf(line, sizeof(line), "maxT=%d T:", maxT);
    for (int i = 0; i < maxT; i++)
        if (down[i])
            n += snprintf(line + n, sizeof(line) - n, " t%d=(%.1f,%.1f)", i, cachedPos[i*2], cachedPos[i*2+1]);

    n += snprintf(line + n, sizeof(line) - n, " H:");
    for (int id = 0; id < 48; id++)
        if (IsHeldDown(id, 0))
            n += snprintf(line + n, sizeof(line) - n, " %d", id);

    int16_t* pad = (int16_t*)CPad_GetPad(0);
    n += snprintf(line + n, sizeof(line) - n, " PAD:");
    if (pad)
        for (int k = 0; k < 20; k++)
            n += snprintf(line + n, sizeof(line) - n, " %d", (int)pad[k]);

    fprintf(g_log, "%s\n", line);
    fflush(g_log);
    g_lines++;
}

extern "C" void OnModLoad()
{
    logger->SetTag("FireJoystick");
    void* h = aml->GetLibHandle("libGTASA.so");
    if (!h) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    CPad_GetPad = (GetPad_t)aml->GetSym(h, "_ZN4CPad6GetPadEi");
    IsTouchDown = (IsTouchDown_t)aml->GetSym(h, "_ZN15CTouchInterface11IsTouchDownEi");
    IsHeldDown  = (IsHeldDown_t)aml->GetSym(h, "_ZN15CTouchInterface10IsHeldDownENS_9WidgetIDsEi");
    cachedPos   = (float*)aml->GetSym(h, "_ZN15CTouchInterface14m_vecCachedPosE");
    pMaxTouches = (int*)aml->GetSym(h, "_ZN15CTouchInterface13m_nMaxTouchesE");
    void* upd   = (void*)aml->GetSym(h, "_ZN4CPad10UpdatePadsEv");

    if (!CPad_GetPad || !IsTouchDown || !IsHeldDown || !cachedPos || !upd) {
        logger->Error("Simbol tidak lengkap");
        return;
    }
    OpenLog();
    aml->Hook(upd, (void*)CPad_UpdatePads_hook, (void**)&CPad_UpdatePads_orig);
    logger->Info("Diagnostik aktif");
}
