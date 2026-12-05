// FireJoystick - build DIAGNOSTIK stage 8 (tidak mengubah kontrol)
// Memantau TheCamera: mencatat offset float mana yang berubah saat kamera digeser.
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <stdlib.h>

#ifndef FJ_STAGE
#define FJ_STAGE 8
#endif

MYMODCFG(net.user.firejoystick, FireJoystick, 1.4, YourName)

#define CAM_SIZE 0xD00
#define NWORDS   (CAM_SIZE / 4)

static uint8_t* TheCamera = nullptr;
static FILE* g_log = nullptr;
static int g_lines = 0, g_frame = 0;

static float prevv[NWORDS];
static bool  havePrev = false;
static int   cnt[NWORDS];
static float dsum[NWORDS];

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
    if (g_log) { fprintf(g_log, "=== start stage=%d pkg=%s cam=%p ===\n", FJ_STAGE, pkg, TheCamera); fflush(g_log); }
}

static int cmpCnt(const void* a, const void* b)
{
    return cnt[*(const int*)b] - cnt[*(const int*)a];   // terbanyak dulu
}

static void Dump()
{
    static int idx[NWORDS];
    int n = 0;
    for (int i = 0; i < NWORDS; i++)
        if (cnt[i] >= 3) idx[n++] = i;

    if (n > 0 && g_lines < 3000) {
        qsort(idx, n, sizeof(int), cmpCnt);
        if (n > 12) n = 12;
        fprintf(g_log, "--- t=%ld ---\n", NowMs());
        for (int k = 0; k < n; k++) {
            int i = idx[k];
            fprintf(g_log, "off=0x%03x n=%d val=%.4f dsum=%.4f\n", i * 4, cnt[i], prevv[i], dsum[i]);
            g_lines++;
        }
        fflush(g_log);
    }
    memset(cnt, 0, sizeof(cnt));
    memset(dsum, 0, sizeof(dsum));
}

void (*UpdatePads_orig)();
void UpdatePads_hook()
{
    UpdatePads_orig();
    if (!g_log || !TheCamera) return;

    float* cur = (float*)TheCamera;
    if (havePrev) {
        for (int i = 0; i < NWORDS; i++) {
            float v = cur[i], p = prevv[i];
            if (!(v > -7.0f && v < 7.0f) || !(p > -7.0f && p < 7.0f)) continue;
            float d = v - p;
            float ad = fabsf(d);
            if (ad > 0.0001f && ad < 0.6f) { cnt[i]++; dsum[i] += d; }
        }
    }
    memcpy(prevv, cur, sizeof(prevv));
    havePrev = true;

    if (++g_frame % 90 == 0) Dump();
}

extern "C" void OnModLoad()
{
    logger->SetTag("FireJoystick");
    void* h = aml->GetLibHandle("libGTASA.so");
    if (!h) { logger->Error("libGTASA.so tidak ditemukan"); return; }
    TheCamera = (uint8_t*)aml->GetSym(h, "TheCamera");
    void* upd = (void*)aml->GetSym(h, "_ZN4CPad10UpdatePadsEv");
    if (!TheCamera || !upd) { logger->Error("Simbol tidak lengkap"); return; }
    OpenLog();
    aml->Hook(upd, (void*)UpdatePads_hook, (void**)&UpdatePads_orig);
    logger->Info("Diagnostik stage %d aktif", FJ_STAGE);
}
