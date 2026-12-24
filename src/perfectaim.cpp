// PerfectAim: perfect accuracy and a dot reticle for the player, controlled from the VISE menu.
// GTA VI build 1.0.2.1 only (COFF stamp 0x6AF783D4); the plugin checks the stamp and the original bytes and does
// nothing if either differs.
//
// 1. Accuracy. RVA 0x00B1C870 computes a weapon's accuracy for a shot:
//      void ComputeAccuracy(CWeapon* weapon, CPed* ped, CEntity* target, float range, WeaponAccuracy* out)
//    out+0x0 is the rolled accuracy, a random value between out+0x4 (min) and out+0x8 (max), all 0..1 with 1 =
//    perfect; out+0x10 is set when the roll is ~0. The shot code (call at RVA 0x02528EA9), the reticle (0x00B1C40B)
//    and two other users call it. We detour it: run the original, then, when ped is the local player
//    ([image+0xAB56E38]), set roll/min/max to 1.0 and clear the flag. NPCs keep their normal accuracy.
//    The first 18 bytes (push r14/rsi/rdi/rbx; sub rsp,88h; vmovaps [rsp+70h],xmm6) are position independent and
//    move to a trampoline unchanged.
//
// 1b. Movement penalty. When the shooter has just started moving, the shot code rolls its own chance, sets the
//    inaccurate-shot flag and skips ComputeAccuracy (RVA 0x0252AC0F); a stub skips that store for the player.
//
// 2. Dot reticle. The reticle Scaleform sync (RVA 0x01F69F10) is detoured so "sfSetReticleType" (int +0x158, dirty
//    bit 9) can be forced before it is pushed. The 3-line crosshair is one type; forcing 0 (any of 0..9 tested)
//    gives a plain dot (the game's hitmarkers still show on it). The game's value comes back when the override is
//    cleared.
//
// Control: a page in vise-menu (Extensions & Custom Menus > Perfect Aim), registered through its extension table. The
// choices are saved in PerfectAim.ini next to the plugin. Everything is undone when the plugin unloads.
#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <cstring>
#include <string>

#include <vise.h>
#include <vise_menu_ext.h>

namespace {

constexpr uint32_t kBuildStamp = 0x6AF783D4;
constexpr uint64_t kPlayerPedRva = 0x0AB56E38;

constexpr uint64_t kAccuracyFnRva = 0x00B1C870;
constexpr size_t kPrologueLen = 18;
constexpr uint8_t kPrologue[kPrologueLen] = {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x88,
                                             0x00, 0x00, 0x00, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x70};

// Movement penalty in the shot code: after rolling a chance from time since moving and distance moved, the shot
// code sets the "inaccurate shot" flag (fire state +0x1B4 = WeaponAccuracy+0x10) and skips ComputeAccuracy:
//   RVA 0x0252AC0F: C6 87 B4 01 00 00 01   mov byte ptr [rdi+1B4h],1
//                   E9 9E E2 FF FF         jmp 0x142528EB9
// We jump to a stub that skips the store when the shooter (r15) is the local player. rax and flags are free there:
// the target starts with lea rax,[rdi+150h].
constexpr uint64_t kMoveMissRva = 0x0252AC0F;
constexpr uint64_t kMoveMissResumeRva = 0x02528EB9;
constexpr size_t kMoveMissLen = 12;
constexpr uint8_t kMoveMissOriginal[kMoveMissLen] = {0xC6, 0x87, 0xB4, 0x01, 0x00, 0x00, 0x01,
                                                     0xE9, 0x9E, 0xE2, 0xFF, 0xFF};

struct WeaponAccuracy {
    float roll;   // +0x0
    float min;    // +0x4
    float max;    // +0x8
    float extra;  // +0xC (scaled by the game; left alone)
    uint8_t zero; // +0x10
};

using AccuracyFn = void(__fastcall*)(void* weapon, void* ped, void* target, float range, WeaponAccuracy* out);

const vise_host_api_v1* g_host = nullptr;
vise_handle_t g_tick{}, g_hud{};
uint64_t g_base = 0;

AccuracyFn g_original = nullptr;
std::atomic<int> g_inHook{0};

// One on/off choice: a toggle in the VISE menu and a key in PerfectAim.ini.
struct Setting {
    const wchar_t* key;
    const char* label;
    const char* desc;
    std::atomic<bool> on;
    std::atomic<bool> changed{false};  // changed in the menu: apply and save it on the next tick
};
Setting g_aim{L"PerfectAim", "Perfect aim", "Every shot goes exactly where you aim. Off gives you the game's normal bullet spread.", true};
Setting g_dot{L"DotCrosshair", "Dot crosshair", "Turns the crosshair into a single dot. Off gives you the game's normal crosshair.", true};
Setting g_badge{L"StatusBadge", "Status badge", "Shows a small badge on screen that says what is on.", true};
Setting* const g_settings[] = {&g_aim, &g_dot, &g_badge};

vise_str_view_t view(const char* s) { return vise_str_view_t{s, s ? strlen(s) : 0}; }

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    if (!g_host || !g_host->log) return;
    char b[400], line[440];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    snprintf(line, sizeof line, "PerfectAim: %s", b);
    g_host->log(g_host->ctx, lvl, view(line));
}

bool readBytes(const uint8_t* p, uint8_t* out, size_t n) {
    __try {
        memcpy(out, p, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool unprotect(uint8_t* p, size_t n, DWORD* old) { return VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, old) != 0; }
void reprotect(uint8_t* p, size_t n, DWORD old) {
    DWORD tmp;
    VirtualProtect(p, n, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), p, n);
}

// ------------------------------------------------------------------------------------------------ accuracy hook

void __fastcall accuracyHook(void* weapon, void* ped, void* target, float range, WeaponAccuracy* out) {
    g_inHook.fetch_add(1, std::memory_order_acquire);
    g_original(weapon, ped, target, range, out);
    if (out && ped && g_aim.on.load(std::memory_order_relaxed)) {
        void* player = nullptr;
        memcpy(&player, reinterpret_cast<const void*>(g_base + kPlayerPedRva), sizeof player);
        if (ped == player) {
            out->roll = 1.0f;
            out->min = 1.0f;
            out->max = 1.0f;
            out->extra = 1.0f;  // hit chance: the shot code flags a miss when a random 0..1 is above it
            out->zero = 0;
        }
    }
    g_inHook.fetch_sub(1, std::memory_order_release);
}

// Writes `bytes` over the start of a live function. A thread entering meanwhile spins on "jmp $" (EB FE, one
// 2-byte store) instead of running half-written code.
bool writeFunctionStart(uint8_t* p, const uint8_t* bytes, size_t n) {
    DWORD old;
    if (!unprotect(p, n, &old)) return false;
    *reinterpret_cast<volatile uint16_t*>(p) = 0xFEEB;
    FlushInstructionCache(GetCurrentProcess(), p, 2);
    memcpy(p + 2, bytes + 2, n - 2);
    uint16_t head;
    memcpy(&head, bytes, 2);
    *reinterpret_cast<volatile uint16_t*>(p) = head;
    reprotect(p, n, old);
    return true;
}

void absJmp(uint8_t* at, const void* to) {  // FF 25 00000000 <abs64>: 14 bytes
    at[0] = 0xFF;
    at[1] = 0x25;
    memset(at + 2, 0, 4);
    uint64_t a = reinterpret_cast<uint64_t>(to);
    memcpy(at + 6, &a, 8);
}

// A function-start detour: the original first `len` bytes (position independent) move to a trampoline that jumps
// back; the function start becomes an absolute jump to our hook.
struct Detour {
    const char* name;
    uint64_t rva;
    const uint8_t* prologue;
    size_t len;  // >= 14
    const void* hook;
    void** original;                // set to the trampoline before the jump is written
    uint8_t* site = nullptr;        // non-null while installed
    uint8_t* trampoline = nullptr;  // never freed: a thread could still be inside it
};

bool installDetour(Detour& d) {
    uint8_t* site = reinterpret_cast<uint8_t*>(g_base + d.rva);
    uint8_t cur[32];
    if (!readBytes(site, cur, d.len)) {
        logf(VISE_LOG_ERROR, "cannot read %s", d.name);
        return false;
    }
    if (memcmp(cur, d.prologue, d.len) != 0) {
        logf(VISE_LOG_ERROR, "%s starts with %02X %02X %02X %02X (hooked by something else?); not hooking", d.name,
             cur[0], cur[1], cur[2], cur[3]);
        return false;
    }
    if (!d.trampoline) {
        d.trampoline = static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (!d.trampoline) {
            logf(VISE_LOG_ERROR, "VirtualAlloc failed for %s", d.name);
            return false;
        }
        memcpy(d.trampoline, d.prologue, d.len);
        absJmp(d.trampoline + d.len, site + d.len);
        FlushInstructionCache(GetCurrentProcess(), d.trampoline, 64);
    }
    uint8_t patch[32];
    memset(patch, 0xCC, sizeof patch);
    absJmp(patch, d.hook);
    if (d.original) *d.original = d.trampoline;
    if (!writeFunctionStart(site, patch, d.len)) {
        logf(VISE_LOG_ERROR, "VirtualProtect failed (%lu) for %s", GetLastError(), d.name);
        return false;
    }
    d.site = site;
    logf(VISE_LOG_INFO, "%s hooked at 0x%llX", d.name, (unsigned long long)(uintptr_t)site);
    return true;
}

void removeDetour(Detour& d) {
    if (!d.site) return;
    writeFunctionStart(d.site, d.prologue, d.len);
    d.site = nullptr;
    logf(VISE_LOG_INFO, "%s unhooked", d.name);
}

Detour g_accDetour{"accuracy function", kAccuracyFnRva, kPrologue, kPrologueLen,
                   reinterpret_cast<const void*>(&accuracyHook), reinterpret_cast<void**>(&g_original)};

// ------------------------------------------------------------------------------------------------ reticle overrides
//
// The reticle Scaleform view model is synced by RVA 0x01F69F10 (this = view model, rdx = movie): for each dirty bit
// in [this+0x14C] it pushes one property into the movie. We can force one of them before the push:
//   bit 9  "sfSetReticleType"  int +0x158
// The game's own value is kept and put back when the override is cleared. Changes are logged (with the hitmarker,
// bit 18 "sfShowHitmarker" int +0x184) to learn the values.
constexpr uint64_t kSyncFnRva = 0x01F69F10;
constexpr size_t kSyncPrologueLen = 15;
constexpr uint8_t kSyncPrologue[kSyncPrologueLen] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x8B, 0x81,
                                                     0x4C, 0x01, 0x00, 0x00, 0x48, 0x89, 0xD6};
using SyncFn = void(__fastcall*)(uint8_t* self, void* movie);

struct ForcedProp {
    const char* name;
    uint32_t offset;
    uint32_t bit;
    std::atomic<int32_t> forced{-1};  // -1 = game's own value
    std::atomic<bool> changed{false}; // forced value changed: push it
    bool active = false;              // field currently holds our value (sync thread only)
    int32_t gameValue = 0;            // game's value while we override (sync thread only)
    std::atomic<int32_t> lastLogged{INT32_MIN};
};

ForcedProp g_type{"type", 0x158, 1u << 9};
constexpr int32_t kDotType = 0;  // reticle type forced for the dot
std::atomic<uint8_t*> g_lastSelf{nullptr};  // reticle view model seen by the sync hook
std::atomic<int32_t> g_lastHitLogged{INT32_MIN};
std::atomic<int> g_logBudget{120};

void logValue(const char* what, int32_t v, std::atomic<int32_t>& last) {
    if (last.exchange(v) == v) return;
    if (g_logBudget.fetch_sub(1) > 0) logf(VISE_LOG_INFO, "reticle %s = %d", what, v);
}

// Runs on the thread that syncs the reticle, just before the original pushes the dirty properties.
void applyForced(ForcedProp& p, uint8_t* self, uint32_t& bits) {
    int32_t* field = reinterpret_cast<int32_t*>(self + p.offset);
    if (bits & p.bit) {  // the game just set its own value
        p.gameValue = *field;
        logValue(p.name, p.gameValue, p.lastLogged);
    }
    const int32_t forced = p.forced.load(std::memory_order_relaxed);
    bool push = p.changed.exchange(false);
    if (forced >= 0) {
        if (!p.active) {
            if (!(bits & p.bit)) p.gameValue = *field;
            p.active = true;
            push = true;
            if (g_logBudget.fetch_sub(1) > 0)
                logf(VISE_LOG_INFO, "reticle %s: game value %d, forcing %d", p.name, p.gameValue, forced);
        }
        *field = forced;
        if (push) bits |= p.bit;
    } else if (p.active) {
        *field = p.gameValue;
        bits |= p.bit;
        p.active = false;
    }
}

void __fastcall syncHook(uint8_t* self, void* movie);
Detour g_syncDetour{"reticle sync", kSyncFnRva, kSyncPrologue, kSyncPrologueLen,
                    reinterpret_cast<const void*>(&syncHook), nullptr};

void __fastcall syncHook(uint8_t* self, void* movie) {
    g_inHook.fetch_add(1, std::memory_order_acquire);
    g_lastSelf.store(self, std::memory_order_relaxed);
    __try {
        uint32_t bits = *reinterpret_cast<uint32_t*>(self + 0x14C);
        if (bits & (1u << 18)) logValue("hitmarker", *reinterpret_cast<int32_t*>(self + 0x184), g_lastHitLogged);
        applyForced(g_type, self, bits);
        *reinterpret_cast<uint32_t*>(self + 0x14C) = bits;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    reinterpret_cast<SyncFn>(g_syncDetour.trampoline)(self, movie);
    g_inHook.fetch_sub(1, std::memory_order_release);
}

// At unload: put the game's value back into the view model and mark it dirty so the movie gets it.
void restoreForcedDirect() {
    uint8_t* self = g_lastSelf.load();
    if (!self || !g_type.active) return;
    __try {
        *reinterpret_cast<int32_t*>(self + g_type.offset) = g_type.gameValue;
        _InterlockedOr(reinterpret_cast<volatile long*>(self + 0x14C), static_cast<long>(g_type.bit));
        g_type.active = false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void setForced(ForcedProp& p, int32_t v) {
    if (p.forced.exchange(v) == v) return;
    p.changed = true;
    if (v >= 0)
        logf(VISE_LOG_INFO, "forcing reticle %s = %d", p.name, v);
    else
        logf(VISE_LOG_INFO, "reticle %s back to the game's value", p.name);
}

void installHooks() {
    installDetour(g_accDetour);
    installDetour(g_syncDetour);
}

void removeHooks() {
    removeDetour(g_syncDetour);
    removeDetour(g_accDetour);
    // let threads already inside a hook leave before this DLL can be unloaded
    for (int i = 0; i < 200 && g_inHook.load(std::memory_order_acquire) > 0; i++) Sleep(1);
}

// ------------------------------------------------------------------------------------------------ movement miss

uint8_t* g_moveSite = nullptr;  // null if not usable
uint8_t* g_moveStub = nullptr;
bool g_movePatched = false;

// Memory within rel32 reach of the game image, so 5-byte jumps work both ways. Never freed.
uint8_t* allocNearImage(size_t size) {
    const uint64_t step = 0x10000;
    for (uint64_t d = 0x01000000; d < 0x70000000; d += step) {
        uint64_t want = (g_base - d) & ~(step - 1);
        if (void* p = VirtualAlloc(reinterpret_cast<void*>(want), size, MEM_COMMIT | MEM_RESERVE,
                                   PAGE_EXECUTE_READWRITE))
            return static_cast<uint8_t*>(p);
    }
    return nullptr;
}

void putRel32(uint8_t* at, uint8_t opcode, const uint8_t* to) {
    at[0] = opcode;
    int32_t rel = static_cast<int32_t>(reinterpret_cast<intptr_t>(to) - reinterpret_cast<intptr_t>(at + 5));
    memcpy(at + 1, &rel, 4);
}

void initMoveMissPatch() {
    uint8_t* site = reinterpret_cast<uint8_t*>(g_base + kMoveMissRva);
    uint8_t cur[kMoveMissLen];
    if (!readBytes(site, cur, sizeof cur) || memcmp(cur, kMoveMissOriginal, kMoveMissLen) != 0) {
        logf(VISE_LOG_ERROR, "unexpected bytes at the movement penalty; movement fix off");
        return;
    }
    uint8_t* s = allocNearImage(64);
    if (!s) {
        logf(VISE_LOG_ERROR, "no memory near the game image; movement fix off");
        return;
    }
    size_t i = 0;
    s[i++] = 0x48;  // mov rax, [moffs64]  (local player ped pointer)
    s[i++] = 0xA1;
    uint64_t playerSlot = g_base + kPlayerPedRva;
    memcpy(s + i, &playerSlot, 8);
    i += 8;
    s[i++] = 0x4C;  // cmp rax, r15
    s[i++] = 0x39;
    s[i++] = 0xF8;
    s[i++] = 0x74;  // je +7 (skip the store)
    s[i++] = 0x07;
    memcpy(s + i, kMoveMissOriginal, 7);  // mov byte ptr [rdi+1B4h],1
    i += 7;
    putRel32(s + i, 0xE9, reinterpret_cast<uint8_t*>(g_base + kMoveMissResumeRva));  // jmp back
    i += 5;
    FlushInstructionCache(GetCurrentProcess(), s, 64);
    g_moveStub = s;
    g_moveSite = site;
}

void setMoveMissPatched(bool on) {
    if (!g_moveSite || on == g_movePatched) return;
    uint8_t patch[kMoveMissLen];
    memset(patch, 0x90, sizeof patch);
    putRel32(patch, 0xE9, g_moveStub);
    if (writeFunctionStart(g_moveSite, on ? patch : kMoveMissOriginal, kMoveMissLen)) {
        g_movePatched = on;
        logf(VISE_LOG_INFO, "movement penalty fix %s", on ? "on" : "off");
    }
}

// ------------------------------------------------------------------------------------------------ settings

std::wstring g_ini;  // PerfectAim.ini next to the plugin

void findIni() {
    wchar_t path[MAX_PATH] = {};
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&findIni), &self);
    GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring dir = path;
    dir.resize(dir.find_last_of(L"\\/") + 1);
    // with enable_plugin_watch, VISE runs a copy of the plugin from plugins\.vise-hot
    const std::wstring hot = L".vise-hot\\";
    if (dir.size() > hot.size() && _wcsicmp(dir.c_str() + dir.size() - hot.size(), hot.c_str()) == 0)
        dir.resize(dir.size() - hot.size());
    g_ini = dir + L"PerfectAim.ini";
}

void loadSettings() {
    for (Setting* s : g_settings) s->on = GetPrivateProfileIntW(L"PerfectAim", s->key, s->on, g_ini.c_str()) != 0;
}

void applySettings() {
    setMoveMissPatched(g_aim.on);
    setForced(g_type, g_dot.on ? kDotType : -1);
}

// Applies and saves what was changed in the menu.
void takeMenuChanges() {
    bool any = false;
    for (Setting* s : g_settings) {
        if (!s->changed.exchange(false)) continue;
        any = true;
        const bool on = s->on;
        logf(VISE_LOG_INFO, "%s %s", s->label, on ? "on" : "off");
        if (!WritePrivateProfileStringW(L"PerfectAim", s->key, on ? L"1" : L"0", g_ini.c_str()))
            logf(VISE_LOG_WARN, "cannot save PerfectAim.ini (error %lu)", GetLastError());
    }
    if (any) applySettings();
}

// ------------------------------------------------------------------------------------------------ VISE menu page

const char kMenuPage[] = "perfect_aim";
const vise_menu_ext_v1* g_menu = nullptr;  // non-null while our page is in the menu
vise_menu_ext_handle_t g_menuPage = 0;
double g_menuWait = 0;  // seconds until the next try
bool g_menuWarned = false;

const vise_menu_ext_v1* menuExt() {
    HMODULE m = GetModuleHandleW(L"vise-menu.asi");
    if (!m) return nullptr;
    auto get = reinterpret_cast<vise_menu_get_ext_v1_fn>(GetProcAddress(m, "vise_menu_get_ext_v1"));
    const vise_menu_ext_v1* e = get ? get() : nullptr;
    // toggles are in every version of the table
    if (!e || e->abi_major != VISE_MENU_EXT_ABI_MAJOR || e->size < offsetof(vise_menu_ext_v1, is_menu_open))
        return nullptr;
    return e;
}

// May run on the overlay thread, so it only notes the change.
void VISE_CALL onMenuToggle(void* user, int32_t enabled) {
    auto* s = static_cast<Setting*>(user);
    s->on = enabled != 0;
    s->changed = true;
}

bool attachMenu() {
    const vise_menu_ext_v1* e = menuExt();
    if (!e) return false;
    vise_menu_ext_handle_t page = 0;
    vise_status_t st = e->register_submenu(kMenuPage, "Perfect Aim",
                                           "No bullet spread for you, and a dot crosshair. Saved to PerfectAim.ini.", &page);
    for (Setting* s : g_settings) {
        if (st != VISE_OK) break;
        vise_menu_ext_handle_t row = 0;
        st = e->register_toggle(kMenuPage, s->label, s->desc, s->on, onMenuToggle, s, &row);
    }
    if (st != VISE_OK) {
        if (page) e->unregister_submenu(page);
        if (!g_menuWarned) logf(VISE_LOG_WARN, "vise-menu refused the settings page (%s)", vise_status_name(st));
        g_menuWarned = true;
        return false;
    }
    g_menu = e;
    g_menuPage = page;
    logf(VISE_LOG_INFO, "settings page added to vise-menu (Extensions & Custom Menus > Perfect Aim)");
    return true;
}

// The plugin is unloading: take the page out, so vise-menu does not call into it any more.
void detachMenu() {
    if (g_menu && menuExt() == g_menu) g_menu->unregister_submenu(g_menuPage);  // its rows go with it
    g_menu = nullptr;
    g_menuPage = 0;
}

void VISE_CALL onTick(void*, double dt) {
    takeMenuChanges();
    if (g_menu) return;
    g_menuWait -= dt;  // vise-menu may load after this plugin
    if (g_menuWait > 0) return;
    g_menuWait = 2.0;
    attachMenu();
}

// ------------------------------------------------------------------------------------------------ status badge

void VISE_CALL onHud(void*, const vise_draw_api_v1* d) {
    const bool aim = g_aim.on, dot = g_dot.on;
    if (!d || !g_badge.on || !(aim || dot)) return;
    const float x = 24, y = 280, w = 210, h = 30;
    d->draw_rect(d->ctx, x, y, w, h, 0.05f, 0.07f, 0.06f, 0.80f, 6.0f);
    d->draw_rect(d->ctx, x, y, 4, h, 0.30f, 0.95f, 0.45f, 0.95f, 2.0f);
    d->draw_text(d->ctx, x + 14, y + 7, view(aim && dot ? "PERFECT AIM + DOT" : aim ? "PERFECT AIM" : "DOT"), 1.0f,
                 0.75f, 1.0f, 0.80f, 1.0f, VISE_TEXT_ALIGN_LEFT);
}

// sdk/vise.h is newer than what we call: everything here is in ABI 1.4, so any VISE from then on will do.
// (vise_host_compatible() would ask for the header's own version.)
constexpr uint16_t kAbiMinor = 4;

bool hostUsable(const vise_host_api_v1* h) {
    return h && h->abi_major == VISE_ABI_MAJOR && h->abi_minor >= kAbiMinor &&
           h->size >= offsetof(vise_host_api_v1, unregister_hud) + sizeof(h->unregister_hud);
}

}  // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    if (!hostUsable(host)) return VISE_ERR_ABI_MISMATCH;
    if (!info || !host->log || !host->target_image || !host->register_tick) return VISE_ERR_NOT_SUPPORTED;
    if (g_host) return VISE_ERR_ALREADY_REGISTERED;
    g_host = host;

    static const char kName[] = "PerfectAim", kVer[] = PERFECTAIM_VERSION, kAuthor[] = "perfect_aim";
    info->size = sizeof *info;
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = kAbiMinor;
    info->name = view(kName);
    info->version = view(kVer);
    info->author = view(kAuthor);

    vise_target_image_info_v1 ti{};
    ti.size = sizeof ti;
    if (host->target_image(host->ctx, &ti) != VISE_OK || !ti.base_address) {
        logf(VISE_LOG_WARN, "no game image matched; doing nothing");
        return VISE_OK;
    }
    if (ti.coff_timestamp != kBuildStamp) {
        logf(VISE_LOG_WARN, "game build stamp 0x%08X is not 1.0.2.1; doing nothing", ti.coff_timestamp);
        return VISE_OK;
    }
    g_base = ti.base_address;
    logf(VISE_LOG_INFO, "version %s loaded (game build 1.0.2.1)", PERFECTAIM_VERSION);

    findIni();
    loadSettings();
    installHooks();
    initMoveMissPatch();
    applySettings();
    vise_status_t st = host->register_tick(host->ctx, onTick, nullptr, &g_tick);
    if (st != VISE_OK) logf(VISE_LOG_ERROR, "no script tick (%s): no settings page in the VISE menu", vise_status_name(st));
    if (host->register_hud) host->register_hud(host->ctx, onHud, nullptr, &g_hud);
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (host != g_host) return;
    detachMenu();
    if (vise_handle_valid(g_tick) && host->unregister_tick) host->unregister_tick(host->ctx, g_tick);
    if (vise_handle_valid(g_hud) && host->unregister_hud) host->unregister_hud(host->ctx, g_hud);
    takeMenuChanges();  // a change made since the last tick
    setMoveMissPatched(false);
    removeHooks();
    restoreForcedDirect();  // after unhooking, so the hook cannot overwrite it again
    g_tick = g_hud = vise_handle_t{};
    g_host = nullptr;
}
