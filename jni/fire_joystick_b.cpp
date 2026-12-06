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
#include <stdlib.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>

#ifndef FJ_STAGE
#define FJ_STAGE 9
#endif

MYMODCFG(net.user.firejoystick, FireJoystick, 3.3, YourName)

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
    int   mode = 3;            // 2 = suntik "delta sentuhan" (disarankan), 1 = offset sudut kumulatif
    float delta_px = 14.0f;
    float spoof_px = 12.0f;    // mode 3: piksel per frame saat geseran penuh
    float spoof_range = 150.0f; // mode 3: batas jarak posisi palsu dari titik awal    // mode 2: piksel per frame saat geseran penuh
    float hold_sec = 3.0f;     // setelah jempol dilepas, putaran ditahan sekian detik
    float fade_sec = 1.5f;     // lalu dikembalikan pelan-pelan dalam sekian detik (0 = tahan terus)
    int   inject = 1;          // 0 = jangan tulis sudut kamera (untuk mode scan)
    int   scan = 0;            // 1 = catat field kamera yang berubah saat menggeser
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
                       "speed_x=%.2f\nspeed_y=%.2f\ninvert_x=0\ninvert_y=0\nmelee_check=1\nhold_fire=1\nscan=0\ninject=1\nmode=3\ndelta_px=14\nspoof_px=12\nspoof_range=150\n",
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
        else if (!strcmp(k, "inject")) C.inject = (int)v;
        else if (!strcmp(k, "mode")) C.mode = (int)v;
        else if (!strcmp(k, "delta_px")) C.delta_px = v;
        else if (!strcmp(k, "spoof_px")) C.spoof_px = v;
        else if (!strcmp(k, "spoof_range")) C.spoof_range = v;
        else if (!strcmp(k, "hold_sec")) C.hold_sec = v;
        else if (!strcmp(k, "fade_sec")) C.fade_sec = v;
        else if (!strcmp(k, "scan")) C.scan = (int)v;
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

static float g_spX = 0.0f, g_spY = 0.0f;
static bool  g_spOn = false;
static float g_ax = 0.0f, g_ay = 0.0f;   // deflection geseran (-1..1) untuk suntikan delta
static int  g_downFrames[10];
static int  g_id = -1;
static float g_px = 0, g_py = 0;          // titik awal sentuhan (pusat joystick)
static float g_realX = 0, g_realY = 0;    // posisi jempol sebenarnya
static float g_ovX = -1e9f, g_ovY = -1e9f; // posisi palsu yang terakhir kita tulis ke game
static long g_lastMs = 0;
static int  g_dragFrames = 0, g_forced = 0;


// ---------- offset kumulatif: ditambahkan ke sudut kamera di SETIAP frame ----------
// Client menghitung ulang sudut kamera dari statusnya sendiri tiap frame, jadi
// tulisan sesaat hilang. Dengan menambah total offset tiap frame, putaran menumpuk.
static float g_offB = 0.0f, g_offA = 0.0f;
static long  g_relMs = 0, g_applyMs = 0;
static float g_lastBase[5], g_lastW[5];
static bool  g_lw[5];

static void ApplyField(int slot, int off, float O, bool wrap, float lo, float hi)
{
    float* p = (float*)(TheCamera + off);
    float cur = *p;
    // kalau nilainya masih yang kita tulis kemarin, client tidak menimpanya -> pakai basis lama
    float base = (g_lw[slot] && cur == g_lastW[slot]) ? g_lastBase[slot] : cur;
    float v = base + O;
    if (wrap) {
        if (v > 3.1415927f) v -= 6.2831853f;
        else if (v < -3.1415927f) v += 6.2831853f;
    } else {
        if (v < lo) v = lo;
        if (v > hi) v = hi;
    }
    *p = v;
    g_lastBase[slot] = base; g_lastW[slot] = v; g_lw[slot] = (O != 0.0f);
}

static void ApplyOffsets()
{
    long now = NowMs();
    float dt = g_applyMs ? (now - g_applyMs) / 1000.0f : 0.016f;
    g_applyMs = now;
    if (dt < 0.0f || dt > 0.1f) dt = 0.016f;

    if (g_id >= 0) g_relMs = now;
    else if ((g_offB != 0.0f || g_offA != 0.0f) && C.fade_sec > 0.0f) {
        float since = (now - g_relMs) / 1000.0f;
        if (since > C.hold_sec) {
            float k = expf(-dt / (C.fade_sec / 3.0f));
            g_offB *= k; g_offA *= k;
            if (fabsf(g_offB) < 1e-4f) g_offB = 0.0f;
            if (fabsf(g_offA) < 1e-4f) g_offA = 0.0f;
        }
    }
    if (g_offB == 0.0f && g_offA == 0.0f && !g_lw[0] && !g_lw[3]) return;

    for (int i = 0; i < 3; i++) ApplyField(i,   BETA_OFFS[i],  g_offB, true,  0, 0);
    for (int i = 0; i < 2; i++) ApplyField(3+i, ALPHA_OFFS[i], g_offA, false, ALPHA_MIN, ALPHA_MAX);
}

static void Tick()
{
    g_crumb = 1;
    g_ax = g_ay = 0.0f;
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
    {
        float rx = cachedPos[g_id*2], ry = cachedPos[g_id*2+1];
        if (!(g_spOn && rx == g_spX && ry == g_spY)) { g_realX = rx; g_realY = ry; }
    }

    float ax = (g_realX - g_px) / C.maxdrag;
    float ay = (g_realY - g_py) / C.maxdrag;
    float len = sqrtf(ax*ax + ay*ay);
    if (len > 1.0f) { ax /= len; ay /= len; len = 1.0f; }
    if (++g_dragFrames % 20 == 0)
        LogLine("geser real=(%.0f,%.0f) off=(%.0f,%.0f) len=%.2f forced=%d mode=%d beta=%.3f alpha=%.3f in270=%.4f in26c=%.4f spoof=(%.0f,%.0f) delta=(%.2f,%.2f)\n",
                g_realX, g_realY, g_realX - g_px, g_realY - g_py, len, g_forced, C.mode,
                *(float*)(TheCamera + 0x1ec), *(float*)(TheCamera + 0x1e8),
                *(float*)(TheCamera + 0x270), *(float*)(TheCamera + 0x26c),
                g_spOn ? g_spX : 0.0f, g_spOn ? g_spY : 0.0f,
                cachedDelta ? cachedDelta[g_id*2] : -999.0f, cachedDelta ? cachedDelta[g_id*2+1] : -999.0f);
    if (len < C.deadzone) return;
    g_ax = ax; g_ay = ay;

    // geser kanan -> pandangan ke kanan (sudut horizontal berkurang)
    float dBeta  = -ax * C.speed_x * dt * (C.invert_x ? -1.0f : 1.0f);
    float dAlpha = -ay * C.speed_y * dt * (C.invert_y ? -1.0f : 1.0f);
    if (C.inject && C.mode == 1) {
        g_offB += dBeta;
        if (g_offB > 3.1415927f) g_offB -= 6.2831853f;
        else if (g_offB < -3.1415927f) g_offB += 6.2831853f;
        g_offA += dAlpha;
        if (g_offA > 2.0f) g_offA = 2.0f;
        if (g_offA < -2.0f) g_offA = -2.0f;
    }
}




// ---- mode 3: posisi sentuhan palsu yang terus bergerak ke arah geseran ----
// Client menghitung putaran kamera dari perubahan posisi jempol di sekitar tombol.
static void SpoofPos()
{
    if (!C.inject || C.mode != 3 || !cachedPos || g_id < 0 || (g_ax == 0.0f && g_ay == 0.0f)) { g_spOn = false; return; }
    if (!g_spOn) { g_spX = g_px; g_spY = g_py; g_spOn = true; }
    g_spX += g_ax * C.spoof_px * (C.invert_x ? -1.0f : 1.0f);
    g_spY += g_ay * C.spoof_px * (C.invert_y ? -1.0f : 1.0f);
    float dx = g_spX - g_px, dy = g_spY - g_py;
    if (dx*dx + dy*dy > C.spoof_range * C.spoof_range) { g_spX = g_px; g_spY = g_py; }
    cachedPos[g_id*2] = g_spX; cachedPos[g_id*2+1] = g_spY;
}

// ---- mode 2: suntik "delta sentuhan" untuk sentuhan tombol tembak ----
// Client menjadikan gerakan jempol di tombol tembak sebagai kecepatan putar kamera.
// Dengan mengisi delta tiap frame sesuai posisi geseran, kamera berputar terus.
static void InjectDelta()
{
    if (!C.inject || C.mode != 2 || !cachedDelta || g_id < 0) return;
    if (g_ax == 0.0f && g_ay == 0.0f) return;
    cachedDelta[g_id*2]   = g_ax * C.delta_px * (C.invert_x ? -1.0f : 1.0f);
    cachedDelta[g_id*2+1] = g_ay * C.delta_px * (C.invert_y ? -1.0f : 1.0f);
}

// ---- CPad::GetWeapon(CPed*, bool): "apakah tombol tembak ditekan?"
// Selama jempol masih menahan geseran dari tombol tembak, selalu jawab "ya".
uint32_t (*GetWeapon_orig)(void*, void*, uint32_t);
uint32_t GetWeapon_hook(void* self, void* ped, uint32_t b)
{
    uint32_t r = GetWeapon_orig(self, ped, b);
    InjectDelta();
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
    SpoofPos();
    InjectDelta();
    if (C.inject && C.mode == 1) ApplyOffsets();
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
    cachedDelta   = (float*)aml->GetSym(h, "_ZN15CTouchInterface16m_vecCachedDeltaE");
    TheCamera     = (uint8_t*)aml->GetSym(h, "TheCamera");
    void* upd     = (void*)aml->GetSym(h, "_ZN4CPad10UpdatePadsEv");
    if (!IsTouchDown || !cachedPos || !TheCamera || !upd) { logger->Error("Simbol tidak lengkap"); return; }

    char pkg[128] = {0};
    FILE* f = fopen("/proc/self/cmdline", "r");
    if (f) { fread(pkg, 1, sizeof(pkg) - 1, f); fclose(f); }
    snprintf(g_dir, sizeof(g_dir), "/storage/emulated/0/Android/data/%s/files", pkg);

    char path[320];
    snprintf(path, sizeof(path), "%s/FireJoystick4.ini", g_dir);
    LoadConfig(path);
    snprintf(path, sizeof(path), "%s/FJ_log.txt", g_dir);
    g_log = fopen(path, "a");
    if (g_log) {
        fprintf(g_log, "=== FireJoystick v3.3 stage=%d mode=%d inject=%d scan=%d delta=%p ===\n", FJ_STAGE, C.mode, C.inject, C.scan, (void*)cachedDelta);
        if (C.scan && !C.inject) fprintf(g_log, "PERINGATAN: scan=1 dan inject=0 -> kamera TIDAK akan digerakkan mod\n");
        fflush(g_log);
    }

    g_baseGTA  = (uintptr_t)aml->GetLib("libGTASA.so");
    g_baseSamp = (uintptr_t)aml->GetLib("libsamp.so");
    InstallCrashHandler(path);
    if (g_log) { fprintf(g_log, "base GTASA=0x%x samp=0x%x\n", (unsigned)g_baseGTA, (unsigned)g_baseSamp); fflush(g_log); }

    void* gw = (void*)aml->GetSym(h, "_ZN4CPad9GetWeaponEP4CPedb");
    aml->Hook(upd, (void*)UpdatePads_hook, (void**)&UpdatePads_orig);
    if (gw) aml->Hook(gw, (void*)GetWeapon_hook, (void**)&GetWeapon_orig);
    else if (g_log) { fprintf(g_log, "CPad::GetWeapon tidak ditemukan\n"); fflush(g_log); }
    logger->Info("FireJoystick v3.3 aktif");
}
// FJ_END_OF_FILE
