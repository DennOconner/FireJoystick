// FireJoystick - AML mod (32-bit ARM) untuk GTA SA / SA-MP Android
// Tombol tembak berfungsi seperti joystick: geser jempol ke arah mana pun
// -> kamera/aim ikut bergerak. Nonaktif jika senjata aktif = melee.
#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <math.h>
#include <stdint.h>

#ifndef FJ_STAGE
#define FJ_STAGE 3
#endif

MYMODCFG(net.user.firejoystick, FireJoystick, 1.0, YourName)

// ====================== KONFIGURASI (sesuaikan!) ======================
// Posisi & ukuran tombol tembak di layar (pixel). Cek lewat "Pointer location"
// di Developer Options, lalu isi di sini (nanti bisa dipindah ke file .ini).
static float BTN_CX     = 1750.0f;
static float BTN_CY     = 800.0f;
static float BTN_RADIUS = 160.0f;   // radius area tombol
static float MAX_DRAG   = 220.0f;   // jarak geser = stick penuh
static float DEADZONE   = 0.10f;
static float SENS       = 1.0f;
static bool  INVERT_Y   = false;

// Nilai event touch (BELUM terverifikasi: tes dgn LOG, lihat README)
enum { TOUCH_DOWN = 1, TOUCH_UP = 2, TOUCH_MOVE = 3 };

// Offset di struct (VERIFIKASI; beda tiap versi)
#define PED_ACTIVE_WEAPON_SLOT_OFF 0x718  // uint8 m_nActiveWeaponSlot
#define PAD_RIGHT_STICK_X_OFF      0x04   // int16 NewState.RightStickX
#define PAD_RIGHT_STICK_Y_OFF      0x06   // int16 NewState.RightStickY
// Slot senjata SA: 0 = tangan kosong/knuckle, 1 = melee
static inline bool IsMeleeSlot(uint8_t s) { return s <= 1; }
// =======================================================================

static uintptr_t pGTASA = 0;
static void* hGTASA = nullptr;

typedef void* (*FindPlayerPed_t)(int);
typedef void* (*GetPad_t)(int);
static FindPlayerPed_t FindPlayerPed = nullptr;
static GetPad_t        CPad_GetPad   = nullptr;

static volatile bool g_active = false;
static int   g_touchId = -1;
static float g_axisX = 0.0f, g_axisY = 0.0f;

// ---------- Hook: touch event ----------
void (*AND_TouchEvent_orig)(int type, int id, int x, int y);
void AND_TouchEvent_hook(int type, int id, int x, int y)
{
    float fx = (float)x, fy = (float)y;

    if (type == TOUCH_DOWN && !g_active)
    {
        float dx = fx - BTN_CX, dy = fy - BTN_CY;
        if (dx*dx + dy*dy <= BTN_RADIUS*BTN_RADIUS)
        {
            g_active = true;
            g_touchId = id;
            g_axisX = g_axisY = 0.0f;
        }
    }
    else if (g_active && id == g_touchId)
    {
        if (type == TOUCH_MOVE)
        {
            float ax = (fx - BTN_CX) / MAX_DRAG;
            float ay = (fy - BTN_CY) / MAX_DRAG;
            float len = sqrtf(ax*ax + ay*ay);
            if (len > 1.0f) { ax /= len; ay /= len; len = 1.0f; }
            if (len < DEADZONE) { ax = ay = 0.0f; }
            g_axisX = ax;
            g_axisY = INVERT_Y ? -ay : ay;
        }
        else if (type == TOUCH_UP)
        {
            g_active = false;
            g_touchId = -1;
            g_axisX = g_axisY = 0.0f;
        }
    }
    // Selalu teruskan ke game supaya tombol tembak tetap menembak.
    AND_TouchEvent_orig(type, id, x, y);
}

// ---------- Hook: update pad (inject stick kanan = kamera/aim) ----------
void (*CPad_UpdatePads_orig)();
void CPad_UpdatePads_hook()
{
    CPad_UpdatePads_orig();
    if (!g_active) return;

    void* ped = FindPlayerPed ? FindPlayerPed(-1) : nullptr;
    if (!ped) return;

    uint8_t slot = *(uint8_t*)((uintptr_t)ped + PED_ACTIVE_WEAPON_SLOT_OFF);
    if (IsMeleeSlot(slot)) return;      // melee: kontrol aim dimatikan

    uint8_t* pad = (uint8_t*)CPad_GetPad(0);
    if (!pad) return;

    int16_t sx = (int16_t)(g_axisX * 127.0f * SENS);
    int16_t sy = (int16_t)(g_axisY * 127.0f * SENS);
    *(int16_t*)(pad + PAD_RIGHT_STICK_X_OFF) = sx;
    *(int16_t*)(pad + PAD_RIGHT_STICK_Y_OFF) = sy;
}

extern "C" void OnModLoad()
{
    logger->SetTag("FireJoystick");
    pGTASA = aml->GetLib("libGTASA.so");
    hGTASA = aml->GetLibHandle("libGTASA.so");
    if (!hGTASA) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    FindPlayerPed = (FindPlayerPed_t)aml->GetSym(hGTASA, "_Z13FindPlayerPedi");
    CPad_GetPad   = (GetPad_t)aml->GetSym(hGTASA, "_ZN4CPad6GetPadEi");

    void* touch = (void*)aml->GetSym(hGTASA, "_Z14AND_TouchEventiiii");
    void* upd   = (void*)aml->GetSym(hGTASA, "_ZN4CPad10UpdatePadsEv");

    logger->Info("Stage=%d touch=%p upd=%p fpp=%p getpad=%p",
                 FJ_STAGE, touch, upd, (void*)FindPlayerPed, (void*)CPad_GetPad);

    if (!touch || !upd || !FindPlayerPed || !CPad_GetPad)
    {
        logger->Error("Simbol tidak lengkap");
        return;
    }
#if (FJ_STAGE & 1)
    aml->Hook(touch, (void*)AND_TouchEvent_hook, (void**)&AND_TouchEvent_orig);
    logger->Info("Hook touch terpasang");
#endif
#if (FJ_STAGE & 2)
    aml->Hook(upd, (void*)CPad_UpdatePads_hook, (void**)&CPad_UpdatePads_orig);
    logger->Info("Hook UpdatePads terpasang");
#endif
    logger->Info("FireJoystick selesai dimuat");
}
