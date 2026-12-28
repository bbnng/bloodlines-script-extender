#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "barter_hud.h"
#include "dialog_hud.h"
#include "game_hud.h"
#include "input.h"
#include "items.h"
#include "menus.h"
#include "patch_registry.h"
#include "split_link.h"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace blse {
namespace {

// client.dll addresses (RVAs):
//   g_HUD (CHud*)                 : +0x4CFE38
//   CHud::FindElement             : +0xF0ED0
//   C_BasePlayer::s_pLocalPlayer  : +0x4A0D50
//   g_pEntityList ptr             : +0x2B8E98 (array of {pEnt, serial} stride 12 at (*ptr)[3*idx+1])
//   IClientEntityList*            : +0x2B8E9C, GetClientEntity: +0xD0CF0
//   IVEngineClient*               : +0x4A57D4 (vtable +108 = ClientCmd(cmd, 1))
//   g_pVendorTable                : +0x5F9988, count +0x5F9984 (entry +28=id, +12=name, +32=image)
//   All client weapon handles     : +0x49D964, count +0x49D970
//   Barter handle list            : +0x49D978, count +0x49D984, RefreshBarterList: +0x9C350
//   Player weapon handle list     : +0x49D8F8, count +0x49D904
//   VBarterUI::Hide               : +0x16F2C0
//   C_BaseCombatWeapon::GetWpnData: +0x7B160
//   C_BaseCombatWeapon::GetOwner  : +0x7BAB0
//   GetBuyCost / GetSellCost      : +0x7D600 / +0x7D520
//   CanBuy / CanSell              : +0x7D760 / +0x7D790
//   PlayerHasWeapon               : +0x97FD0
//   IsAmmoFull                    : +0x7BD30
//   CAmmoDef::MaxCarry            : +0x79050 (__thiscall on ammo_def)
//   C_BasePlayer::GetAmmoCount    : +0x97F80 (__thiscall on player)
//   GetActiveWeapon               : +0x99BD0
//   CFeedBar victim blood global  : +0x3EDE94
constexpr std::uint32_t rva_hud_global       = 0x4CFE38;
constexpr std::uint32_t rva_find_hud_elem    = 0x0F0ED0;
constexpr std::uint32_t rva_local_player     = 0x4A0D50;
constexpr std::uint32_t rva_ent_list_array   = 0x2B8E98;
constexpr std::uint32_t rva_ent_list_iface   = 0x2B8E9C;
constexpr std::uint32_t rva_get_client_ent   = 0x0D0CF0;
constexpr std::uint32_t rva_engine_client    = 0x4A57D4;
constexpr std::uint32_t rva_ammo_mgr_global  = 0x4A56FC;
constexpr std::uint32_t rva_vendor_count     = 0x5F9984;
constexpr std::uint32_t rva_vendor_table     = 0x5F9988;
constexpr std::uint32_t rva_all_wpn_handles  = 0x49D964;
constexpr std::uint32_t rva_all_wpn_count    = 0x49D970;
constexpr std::uint32_t rva_barter_handles   = 0x49D978;
constexpr std::uint32_t rva_barter_count     = 0x49D984;
constexpr std::uint32_t rva_refresh_barter   = 0x09C350;
constexpr std::uint32_t rva_player_handles   = 0x49D8F8;
constexpr std::uint32_t rva_player_count     = 0x49D904;
constexpr std::uint32_t rva_vbarter_hide     = 0x16F2C0;
constexpr std::uint32_t rva_showbarter_holster = 0x16EF6D; // mov ecx,[g_pEngine]; push "inven_holster dontunholster"; call [edx+70h]
constexpr std::uint32_t rva_showloot_holster   = 0x16F0EF; // mov ecx,[g_pEngine]; push "inven_holster dontunholster"; call [edx+70h]
constexpr std::uint32_t rva_hide_holster       = 0x16F2FC; // mov ecx,[g_pEngine]; push "inven_holster"; call [edx+70h]
constexpr std::uint32_t rva_get_wpn_data     = 0x07B160;
constexpr std::uint32_t rva_get_owner        = 0x07BAB0;
constexpr std::uint32_t rva_get_buy_cost     = 0x07D600;
constexpr std::uint32_t rva_get_sell_cost    = 0x07D520;
constexpr std::uint32_t rva_can_buy          = 0x07D760;
constexpr std::uint32_t rva_can_sell         = 0x07D790;
constexpr std::uint32_t rva_player_has_wpn   = 0x097FD0;
constexpr std::uint32_t rva_is_ammo_full     = 0x07BD30;
constexpr std::uint32_t rva_get_max_ammo     = 0x079050; // CAmmoDef::MaxCarry(__thiscall, this=ammo_def)
constexpr std::uint32_t rva_get_player_ammo  = 0x097F80; // C_BasePlayer::GetAmmoCount(__thiscall, this=player)
constexpr std::uint32_t rva_get_active_wpn   = 0x099BD0;
constexpr std::uint32_t rva_feed_blood_cur   = 0x3EDE94;
constexpr std::uint32_t rva_input            = 0x27BA58; // CInput*
constexpr std::uint32_t rva_crosshair        = 0x3EEF38; // CTargeted: the crosshair picture, null for none
constexpr int slot_is_third_person           = 29;
constexpr std::uint32_t rva_ironsights_hook  = 0x063D79; // CTargeted::Paint jump installed by vtmb-ironsights.vtm
constexpr std::uint32_t rva_te_groups_global = 0x5F8B98; // global CVTraitEffectGroup_t* vector (+4 count, +8 ptr)
constexpr std::uint32_t rva_get_trait_name   = 0x160740; // const char* (__thiscall*)(CVTraitEffect_t*)

// Byte checks (relocated immediates masked out)
const unsigned char code_find_hud[12]     = {0x53, 0x56, 0x8B, 0x5C, 0x24, 0x0C, 0x57, 0x8B, 0xF9, 0x33, 0xF6, 0x8B};
const unsigned char code_vbarter_hide[12] = {0x56, 0x6A, 0x00, 0x8B, 0xF1, 0xE8, 0, 0, 0, 0, 0x8A, 0x86};
const unsigned char mask_vbarter_hide[12] = {1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1};
const unsigned char code_get_buy[10]      = {0x8A, 0x44, 0x24, 0x0C, 0x53, 0x84, 0xC0, 0x57, 0x8B, 0xD9};
const unsigned char code_get_sell[9]      = {0x8A, 0x44, 0x24, 0x0C, 0x84, 0xC0, 0x74, 0x0D, 0xE8};
const unsigned char code_get_wpn[8]       = {0x66, 0x8B, 0x81, 0x5E, 0x09, 0x00, 0x00, 0x50};
const unsigned char code_get_owner[12]    = {0x8B, 0x81, 0x10, 0x09, 0x00, 0x00, 0x83, 0xF8, 0xFF, 0x74, 0x23, 0x8B};
// 16-byte IVEngineClient::ClientCmd("inven_holster...") call site in showbarter/showloot/VBarterUI::Hide:
//   8B 0D <g_pEngine>  68 <str_ptr>  8B 11  FF 52 70
const unsigned char code_holster_call[16] = {
    0x8B, 0x0D, 0, 0, 0, 0, 0x68, 0, 0, 0, 0, 0x8B, 0x11, 0xFF, 0x52, 0x70
};
const unsigned char mask_holster_call[16] = {
    1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1
};

// Struct field offsets:
constexpr std::size_t off_vbarter_panel      = 0x10;
constexpr std::size_t off_vbarter_solo_inv   = 0x181; // 385: 1 = solo inventory, 0 = barter/loot
constexpr std::size_t off_vbarter_open       = 0x4D8; // 1240: 1 = open
constexpr std::size_t off_viteminfo_panel    = 0x10;
constexpr std::size_t off_viteminfo_is_shop  = 0x180; // 384: 1 = shop barter, 0 = loot container
constexpr std::size_t off_panel_vpanel       = 0x04;
constexpr std::size_t off_panel_paint_border = 0x28;
constexpr std::size_t off_panel_paint_bg     = 0x29;
constexpr std::size_t off_panel_paint        = 0x2A;
constexpr std::size_t off_player_history     = 0x14C0; // 5312 (m_iVHistoryID, -1 none)
constexpr std::size_t off_player_money       = 0x14C8; // 5320
constexpr std::size_t off_player_draw_crosshair = 0x16A8; // 5800 (m_bDrawCrosshair: 1 when weapon wants 3rd-person reticle)
constexpr int slot_world_to_screen           = 81;     // IVEngineClient::WorldToScreenMatrix (+0x144)
constexpr std::size_t off_player_te_count    = 0x10E0; // 4320 (m_tEffectList.m_iCount, 0..32)
constexpr std::size_t off_player_te_ids      = 0x10E4; // 4324 (m_tEffectList.m_teIDList[32])
constexpr std::size_t off_player_active_disc = 0x13A8; // 5032 (m_iVActiveDisciplinesBase[17])
constexpr std::size_t off_player_disc_begin  = 0x1438; // 5176 (m_flClientBeginVActiveDisciplineTimers[17])
constexpr std::size_t off_player_disc_dur    = 0x147C; // 5244 (m_flClientVActiveDisciplineDurations[17])
constexpr std::size_t off_player_obf_moving  = 0x15E0; // 5600 (m_bObfWasMoving: 0 = Obfuscate timer paused/lurking)
constexpr std::size_t off_player_feed_max    = 0x14CC; // 5324 (victim max blood)
constexpr std::size_t off_player_feed_intvl  = 0x14D0; // 5328 (float seconds per blood tick)
constexpr std::size_t off_player_is_feeding  = 0x14D4; // 5332 (uint8_t nonzero while actively feeding)
constexpr std::size_t off_player_fov         = 0x1690; // 5776 (m_Local.m_iFOV)
constexpr std::size_t off_player_use_target  = 0x16AC; // 5804 (CHudUseIcon targeted entity index)
constexpr std::size_t off_player_hl_type     = 0x16BC; // 5820 (1=container, 2=locked, 3=unlocked, 4=picking, 5=grab, 7=pickup)
constexpr std::size_t off_player_use_icon    = 0x16C0; // 5824 (6 = Lootable, 73 = ground pickup)
constexpr std::size_t off_pickup_weapon_ptr  = 0x03EC; // pickup wrapper -> C_BaseCombatWeapon*
constexpr int use_icon_pickup                = 73;
constexpr int hl_type_pickup                 = 7;
constexpr std::size_t off_player_barter_tgt  = 0x16D4; // 5844
constexpr std::size_t off_feedbar_pct        = 0x1A8;  // 424 (int 0..100)
constexpr std::size_t off_feedbar_max        = 0x1AC;  // 428 (int max blood)
constexpr std::size_t off_feedbar_last_tick  = 0x1B0;  // 432 (float engine time of last tick)
constexpr std::size_t off_feedbar_hide_time  = 0x1B4;  // 436 (float engine time to hide)
constexpr std::size_t off_progbar_active     = 0x17C;  // 380 (uint8_t active)
constexpr std::size_t off_progbar_pct        = 0x1A8;  // 424 (int 0..100)
constexpr std::size_t off_progbar_diff       = 0x1AC;  // 428 (int difficulty)
constexpr std::size_t off_progbar_failed     = 0x1B0;  // 432 (int failed flag)
constexpr std::size_t off_progbar_flags      = 0x1B4;  // 436 (uint8_t bitmask: 0x01 active, 0x04 lockpick, 0x08 ok, 0x20 bomb, 0x40 armed, 0x80 zombie)
constexpr std::size_t off_npc_vendor_id      = 0x1068; // 4200
constexpr std::size_t off_ent_studio_hdr     = 0x6AC;  // C_BaseAnimating::GetModelPtr -> studiohdr_t* (+12 = name[64])
constexpr std::size_t off_ent_index          = 0x79C;  // 1948 (a1[487])
constexpr std::size_t off_ent_ammo_type      = 0x7A4;  // 1956
constexpr std::size_t off_ent_stack_count    = 0x954;  // 2388
constexpr std::size_t off_ent_hidden_flag    = 0x95C;  // 2396
constexpr std::size_t off_wpn_valid_flag     = 9284;
constexpr std::size_t off_wpn_clip_size      = 9832;   // Dropped_Ammo (rounds per ammo box/speedloader)
constexpr std::size_t off_wpn_ammo_worth     = 9836;   // ammo_worth (base value per ammo box)
constexpr std::size_t off_wpn_droppable      = 327324;
constexpr std::size_t off_wpn_max_stack      = 327336;
constexpr std::size_t off_wpn_ammo_icon_a    = 388048;
constexpr std::size_t off_wpn_ammo_icon_b    = 388052;
constexpr int use_icon_lootable              = 6;      // off_10286FF8[6] = "hud/Context_Icons/Lootable"

// vgui2::IPanel (VGUI_Panel003 via vgui_panels() in menus.h) verified slots:
//   slot 2 = SetPos(VPANEL, int, int); VPanel +0x20 = int pos[2] (x, y)
typedef void (__fastcall* PanelSetPosFn)(void*, void*, unsigned, int, int);
constexpr int slot_ipanel_set_pos = 2;
constexpr std::size_t off_vpanel_pos = 0x20;

void (*log_fn)(const char*) = nullptr;
bool hide_barter = false;

HMODULE verified_client = nullptr;
bool client_code_ok = false;
unsigned char* cached_vbarter = nullptr;
unsigned char* cached_viteminfo = nullptr;

void* ipanel_iface = nullptr;
PanelSetPosFn ipanel_set_pos = nullptr;

// Saved original VPanel positions while hidden offscreen
bool barter_suppressed_now = false;
bool logged_first_suppress = false;
bool logged_first_read = false;
unsigned saved_barter_vp = 0;
int saved_barter_x = 0, saved_barter_y = 0;
unsigned saved_info_vp = 0;
int saved_info_x = 0, saved_info_y = 0;

// Saved original bytes for VBarterUI's 3 inven_holster calls (NOPed while hide_barter is active so
// opening a container or the shop does not make the player put the drawn weapon away).
HMODULE holster_patched_mod = nullptr;
bool holster_patched = false;
unsigned char saved_holster_bytes[3][16] = {};
constexpr std::uint32_t kHolsterRvas[3] = {
    rva_showbarter_holster, rva_showloot_holster, rva_hide_holster
};

bool bytes_match(const unsigned char* at, const unsigned char* code, const unsigned char* mask, std::size_t n) {
    __try {
        for (std::size_t i = 0; i < n; ++i) {
            if ((!mask || mask[i]) && at[i] != code[i]) return false;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void sync_holster_suppression(HMODULE m, bool want_suppress) {
    if (!m) {
        holster_patched = false;
        holster_patched_mod = nullptr;
        return;
    }
    if (want_suppress == holster_patched && (!holster_patched || holster_patched_mod == m)) return;
    auto* base = reinterpret_cast<unsigned char*>(m);
    unsigned char nops[16];
    std::memset(nops, 0x90, sizeof(nops));
    if (holster_patched && holster_patched_mod != m) {
        holster_patched = false;
        holster_patched_mod = nullptr;
    }
    if (want_suppress == holster_patched) return;
    if (want_suppress) {
        // Verify all 3 call sites and confirm each pushes an "inven_holster..." string before patching.
        for (int i = 0; i < 3; ++i) {
            unsigned char* site = base + kHolsterRvas[i];
            if (!bytes_match(site, code_holster_call, mask_holster_call, sizeof(code_holster_call))) {
                return;
            }
            bool str_ok = false;
            __try {
                const char* s = *reinterpret_cast<const char* const*>(site + 7);
                str_ok = (s != nullptr && std::strncmp(s, "inven_holster", 13) == 0);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                str_ok = false;
            }
            if (!str_ok) return;
        }
        for (int i = 0; i < 3; ++i) {
            unsigned char* site = base + kHolsterRvas[i];
            std::memcpy(saved_holster_bytes[i], site, 16);
            if (write_protected(site, nops, sizeof(nops)))
                claim_internal_patch(site, sizeof(nops), PatchKind::call, "barter weapon holstering", saved_holster_bytes[i]);
        }
        holster_patched = true;
        holster_patched_mod = m;
        if (log_fn) log_fn("barter_hud: suppressed VBarterUI weapon holstering (3 sites)");
    } else {
        for (int i = 0; i < 3; ++i) {
            unsigned char* site = base + kHolsterRvas[i];
            write_protected(site, saved_holster_bytes[i], 16);
            patch_registry().release(reinterpret_cast<std::uintptr_t>(site), internal_owner);
        }
        holster_patched = false;
        holster_patched_mod = nullptr;
    }
}

HMODULE check_client() {
    // Cached per engine start (barter_hud_engine_restart forgets it) to avoid acquiring
    // the Windows loader lock via GetModuleHandleW on every mouse move / frame.
    if (verified_client) return client_code_ok ? verified_client : nullptr;
    HMODULE m = GetModuleHandleW(L"client.dll");
    if (!m) {
        verified_client = nullptr;
        client_code_ok = false;
        cached_vbarter = nullptr;
        cached_viteminfo = nullptr;
        barter_suppressed_now = false;
        holster_patched = false;
        holster_patched_mod = nullptr;
        return nullptr;
    }
    if (m != verified_client) {
        verified_client = m;
        cached_vbarter = nullptr;
        cached_viteminfo = nullptr;
        barter_suppressed_now = false;
        saved_barter_vp = saved_info_vp = 0;
        const auto* base = reinterpret_cast<const unsigned char*>(m);
        const bool ok_hud   = bytes_match(base + rva_find_hud_elem, code_find_hud, nullptr, sizeof(code_find_hud));
        const bool ok_hide  = bytes_match(base + rva_vbarter_hide, code_vbarter_hide, mask_vbarter_hide, sizeof(code_vbarter_hide));
        const bool ok_buy   = bytes_match(base + rva_get_buy_cost, code_get_buy, nullptr, sizeof(code_get_buy));
        const bool ok_sell  = bytes_match(base + rva_get_sell_cost, code_get_sell, nullptr, sizeof(code_get_sell));
        const bool ok_wpn   = bytes_match(base + rva_get_wpn_data, code_get_wpn, nullptr, sizeof(code_get_wpn));
        const bool ok_own   = bytes_match(base + rva_get_owner, code_get_owner, nullptr, sizeof(code_get_owner));
        client_code_ok = ok_hud && ok_hide && ok_buy && ok_sell && ok_wpn && ok_own;
        if (log_fn) {
            if (client_code_ok) {
                log_fn("barter_hud: client.dll verified (shop & quickloot hooks active)");
            } else {
                char msg[160];
                std::snprintf(msg, sizeof(msg),
                              "barter_hud: client.dll byte check failed (hud=%d hide=%d buy=%d sell=%d wpn=%d own=%d)",
                              ok_hud ? 1 : 0, ok_hide ? 1 : 0, ok_buy ? 1 : 0,
                              ok_sell ? 1 : 0, ok_wpn ? 1 : 0, ok_own ? 1 : 0);
                log_fn(msg);
            }
        }
    }
    return client_code_ok ? m : nullptr;
}

bool ensure_ipanel() {
    void* p = vgui_panels();
    if (!p) {
        ipanel_iface = nullptr;
        ipanel_set_pos = nullptr;
        return false;
    }
    if (p == ipanel_iface && ipanel_set_pos) return true;
    __try {
        void** vt = *reinterpret_cast<void***>(p);
        ipanel_set_pos = reinterpret_cast<PanelSetPosFn>(vt[slot_ipanel_set_pos]);
        ipanel_iface = p;
        return ipanel_set_pos != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ipanel_iface = nullptr;
        ipanel_set_pos = nullptr;
        return false;
    }
}

void* find_hud_element(HMODULE m, const char* name) {
    auto* base = reinterpret_cast<unsigned char*>(m);
    typedef void* (__fastcall* FindElemFn)(void*, void*, const char*);
    auto fn = reinterpret_cast<FindElemFn>(base + rva_find_hud_elem);
    __try {
        return fn(base + rva_hud_global, nullptr, name);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void read_vpanel_pos(unsigned vpanel, int& x, int& y) {
    x = 0; y = 0;
    if (!vpanel) return;
    __try {
        const auto* vp = reinterpret_cast<const unsigned char*>(static_cast<std::uintptr_t>(vpanel));
        x = *reinterpret_cast<const int*>(vp + off_vpanel_pos);
        y = *reinterpret_cast<const int*>(vp + off_vpanel_pos + 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

unsigned char* get_vbarter(HMODULE m) {
    if (!cached_vbarter && m) cached_vbarter = static_cast<unsigned char*>(find_hud_element(m, "VBarterUI"));
    return cached_vbarter;
}

unsigned char* get_viteminfo(HMODULE m) {
    if (!cached_viteminfo && m) cached_viteminfo = static_cast<unsigned char*>(find_hud_element(m, "VItemInfoUI"));
    return cached_viteminfo;
}

// Returns BLSE_BARTER_MODE_SHOP (1), BLSE_BARTER_MODE_LOOT (2), or BLSE_BARTER_MODE_NONE (0)
int open_vbarter_mode_raw(HMODULE m) {
    auto* vb = get_vbarter(m);
    auto* vi = get_viteminfo(m);
    if (!vb || !vi) return BLSE_BARTER_MODE_NONE;
    __try {
        if (vb[off_vbarter_open] == 0 || vb[off_vbarter_solo_inv] != 0) return BLSE_BARTER_MODE_NONE;
        return vi[off_viteminfo_is_shop] != 0 ? BLSE_BARTER_MODE_SHOP : BLSE_BARTER_MODE_LOOT;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return BLSE_BARTER_MODE_NONE;
    }
}

void sync_barter_panel_suppression(HMODULE m, bool session_open) {
    if (!m) return;
    sync_holster_suppression(m, hide_barter);
    if (!ensure_ipanel()) return;
    auto* vb = get_vbarter(m);
    auto* vi = get_viteminfo(m);
    if (!vb || !vi) return;

    unsigned vb_vp = 0, vi_vp = 0;
    bool solo_inv_open = false;
    __try {
        vb_vp = *reinterpret_cast<unsigned*>(vb + off_vbarter_panel + off_panel_vpanel);
        vi_vp = *reinterpret_cast<unsigned*>(vi + off_viteminfo_panel + off_panel_vpanel);
        solo_inv_open = (vb[off_vbarter_open] != 0 && vb[off_vbarter_solo_inv] != 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!vb_vp) vb_vp = open_screen_panel("inventory");

    // Keep parked offscreen while closed or in shop/loot mode so opening barter/loot never flashes,
    // but restore immediately when solo inventory (`I`) opens so mods that only replace barter/loot
    // do not break vanilla inventory.
    const bool want_park = hide_barter && !solo_inv_open;
    barter_suppressed_now = hide_barter && session_open;
    if (want_park) {
        __try {
            if (vb_vp) {
                int x = 0, y = 0;
                read_vpanel_pos(vb_vp, x, y);
                if (x > -4000) {
                    saved_barter_vp = vb_vp;
                    saved_barter_x = x;
                    saved_barter_y = y;
                    ipanel_set_pos(ipanel_iface, nullptr, vb_vp, -8000, -8000);
                }
            }
            if (vi_vp) {
                int x = 0, y = 0;
                read_vpanel_pos(vi_vp, x, y);
                if (x > -4000) {
                    saved_info_vp = vi_vp;
                    saved_info_x = x;
                    saved_info_y = y;
                    ipanel_set_pos(ipanel_iface, nullptr, vi_vp, -8000, -8000);
                }
            }
            if (barter_suppressed_now && !logged_first_suppress && log_fn) {
                logged_first_suppress = true;
                char msg[128];
                std::snprintf(msg, sizeof(msg), "barter_hud: suppressed vanilla VBarterUI (vp=0x%X) & VItemInfoUI (vp=0x%X)",
                              vb_vp, vi_vp);
                log_fn(msg);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (log_fn) log_fn("barter_hud: exception while suppressing VBarterUI/VItemInfoUI");
        }
    } else if (saved_barter_vp || saved_info_vp) {
        __try {
            if (vb_vp && vb_vp == saved_barter_vp) {
                const int rx = (saved_barter_x > -4000) ? saved_barter_x : 0;
                const int ry = (saved_barter_y > -4000) ? saved_barter_y : 0;
                ipanel_set_pos(ipanel_iface, nullptr, vb_vp, rx, ry);
            }
            if (vi_vp && vi_vp == saved_info_vp) {
                const int rx = (saved_info_x > -4000) ? saved_info_x : 0;
                const int ry = (saved_info_y > -4000) ? saved_info_y : 0;
                ipanel_set_pos(ipanel_iface, nullptr, vi_vp, rx, ry);
            }
            saved_barter_vp = 0;
            saved_info_vp = 0;
            barter_suppressed_now = false;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            saved_barter_vp = 0;
            saved_info_vp = 0;
            barter_suppressed_now = false;
        }
    }
}

void* resolve_handle(unsigned char* base, std::uint32_t handle) {
    if (handle == 0xFFFFFFFFu) return nullptr;
    // off_102B8E98 holds the direct pointer to the entity-list entry array (12-byte stride: {?, pEnt, serial}).
    auto** p_arr = reinterpret_cast<std::uint32_t**>(base + rva_ent_list_array);
    if (!p_arr || !*p_arr) return nullptr;
    std::uint32_t* arr = *p_arr;
    const std::uint32_t idx = handle & 0x1FFFu;
    const std::uint32_t serial = handle >> 13;
    if (arr[3 * idx + 2] != serial) return nullptr;
    return reinterpret_cast<void*>(arr[3 * idx + 1]);
}

void derive_container_name(void* ent, char* out, std::size_t cap) {
    const char* fallback = "Container";
    if (!ent) {
        std::snprintf(out, cap, "%s", fallback);
        return;
    }
    char lower[80] = {};
    __try {
        const auto* hdr = *reinterpret_cast<const unsigned char* const*>(
            static_cast<const unsigned char*>(ent) + off_ent_studio_hdr);
        if (hdr) {
            const char* raw = reinterpret_cast<const char*>(hdr + 12);
            std::size_t n = 0;
            while (n + 1 < sizeof(lower) && raw[n] >= 0x20 && raw[n] <= 0x7E) {
                lower[n] = static_cast<char>(std::tolower(static_cast<unsigned char>(raw[n])));
                ++n;
            }
            lower[n] = '\0';
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        lower[0] = '\0';
    }

    struct Pattern { const char* needle; const char* label; };
    static const Pattern kPatterns[] = {
        {"mailbox",       "Mailbox"},
        {"mail_box",      "Mailbox"},
        {"safe",          "Safe"},
        {"filing",        "Filing Cabinet"},
        {"filecab",       "Filing Cabinet"},
        {"cash_register", "Cash Register"},
        {"register",      "Cash Register"},
        {"refrigerator",  "Refrigerator"},
        {"fridge",        "Refrigerator"},
        {"locker",        "Locker"},
        {"footlocker",    "Footlocker"},
        {"desk",          "Desk"},
        {"drawer",        "Drawer"},
        {"cabinet",       "Cabinet"},
        {"cupboard",      "Cupboard"},
        {"wardrobe",      "Wardrobe"},
        {"dresser",       "Dresser"},
        {"nightstand",    "Nightstand"},
        {"chest",         "Chest"},
        {"briefcase",     "Briefcase"},
        {"suitcase",      "Suitcase"},
        {"luggage",       "Luggage"},
        {"trunk",         "Trunk"},
        {"crate",         "Crate"},
        {"box",           "Box"},
        {"dumpster",      "Dumpster"},
        {"trash",         "Trash"},
        {"garbage",       "Trash"},
        {"cooler",        "Cooler"},
        {"medical",       "Medical Cabinet"},
        {"firstaid",      "First Aid Kit"},
        {"character",     "Body"},
        {"corpse",        "Body"},
    };
    if (lower[0]) {
        for (const auto& p : kPatterns) {
            if (std::strstr(lower, p.needle)) {
                std::snprintf(out, cap, "%s", p.label);
                return;
            }
        }
    }
    std::snprintf(out, cap, "%s", fallback);
}

bool read_barter_state_raw(HMODULE m, BLSE_BarterState& out) {
    auto* base = reinterpret_cast<unsigned char*>(m);
    const int open_mode = open_vbarter_mode_raw(m);
    sync_barter_panel_suppression(m, open_mode != BLSE_BARTER_MODE_NONE);

    typedef void* (__fastcall* GetClientEntFn)(void*, void*, int);
    typedef void (__cdecl* RefreshBarterFn)();
    typedef unsigned char* (__fastcall* GetWpnDataFn)(void*, void*);
    typedef void* (__fastcall* GetOwnerFn)(void*, void*);
    typedef std::int64_t (__fastcall* GetCostFn)(void*, void*, void*, void*, int);
    typedef bool (__fastcall* CanTradeFn)(void*, void*, void*, void*, int);
    typedef void* (__stdcall* PlayerHasWpnFn)(const char*, int);
    typedef bool (__fastcall* IsAmmoFullFn)(void*, void*, void*);
    typedef int (__fastcall* GetAmmoIntFn)(void*, void*, int);
    typedef void* (__fastcall* GetActiveWpnFn)(void*, void*);
    typedef bool (__fastcall* BoolVFn)(void*, void*);
    typedef int (__fastcall* IntVFn)(void*, void*);
    typedef const char* (__fastcall* StrVFn)(void*, void*);

    auto fn_get_ent     = reinterpret_cast<GetClientEntFn>(base + rva_get_client_ent);
    auto fn_refresh     = reinterpret_cast<RefreshBarterFn>(base + rva_refresh_barter);
    auto fn_wpn_data    = reinterpret_cast<GetWpnDataFn>(base + rva_get_wpn_data);
    auto fn_get_owner   = reinterpret_cast<GetOwnerFn>(base + rva_get_owner);
    auto fn_buy_cost    = reinterpret_cast<GetCostFn>(base + rva_get_buy_cost);
    auto fn_sell_cost   = reinterpret_cast<GetCostFn>(base + rva_get_sell_cost);
    auto fn_can_buy     = reinterpret_cast<CanTradeFn>(base + rva_can_buy);
    auto fn_can_sell    = reinterpret_cast<CanTradeFn>(base + rva_can_sell);
    auto fn_has_wpn     = reinterpret_cast<PlayerHasWpnFn>(base + rva_player_has_wpn);
    auto fn_ammo_full   = reinterpret_cast<IsAmmoFullFn>(base + rva_is_ammo_full);
    auto fn_max_ammo    = reinterpret_cast<GetAmmoIntFn>(base + rva_get_max_ammo);
    auto fn_player_ammo = reinterpret_cast<GetAmmoIntFn>(base + rva_get_player_ammo);
    auto fn_active_wpn  = reinterpret_cast<GetActiveWpnFn>(base + rva_get_active_wpn);

    __try {
        void* player = *reinterpret_cast<void**>(base + rva_local_player);
        if (!player) return true;
        auto* pbytes = static_cast<unsigned char*>(player);
        void* ent_list_if = *reinterpret_cast<void**>(base + rva_ent_list_iface);
        if (!ent_list_if) return true;

        int mode = open_mode;
        int target_idx = 0;
        bool use_live_all_weapons = false;
        if (mode != BLSE_BARTER_MODE_NONE) {
            target_idx = *reinterpret_cast<int*>(pbytes + off_player_barter_tgt);
            // In split-process mode, showloot can arrive 1 frame before m_iBarterTgtEntIdx replicates;
            // fall back to the targeted lootable container so the first frame after opening already has contents.
            if (target_idx <= 0 && mode == BLSE_BARTER_MODE_LOOT) {
                const int use_icon = *reinterpret_cast<int*>(pbytes + off_player_use_icon);
                const int use_tgt  = *reinterpret_cast<int*>(pbytes + off_player_use_target);
                if (use_icon == use_icon_lootable && use_tgt > 0) {
                    target_idx = use_tgt;
                    use_live_all_weapons = true;
                }
            }
        } else {
            // Check if player crosshair is hovering an unlocked lootable container (hover preview)
            const int use_icon = *reinterpret_cast<int*>(pbytes + off_player_use_icon);
            const int use_tgt  = *reinterpret_cast<int*>(pbytes + off_player_use_target);
            if (use_icon == use_icon_lootable && use_tgt > 0) {
                mode = BLSE_BARTER_MODE_HOVER_LOOT;
                target_idx = use_tgt;
                use_live_all_weapons = true;
            }
        }
        if (mode == BLSE_BARTER_MODE_NONE || target_idx <= 0) return true;

        void* target = fn_get_ent(ent_list_if, nullptr, target_idx);
        if (!target) return true;

        std::memset(out.merchant_items, 0, sizeof(out.merchant_items));
        std::memset(out.player_items, 0, sizeof(out.player_items));
        out.active = 1;
        out.mode = mode;
        out.target_entity = target_idx;
        out.player_money = *reinterpret_cast<int*>(pbytes + off_player_money);

        if (mode == BLSE_BARTER_MODE_SHOP) {
            // Vendor name & image from client.dll's parsed vendors.txt table
            const int vid = *reinterpret_cast<int*>(static_cast<unsigned char*>(target) + off_npc_vendor_id);
            const int vcount = *reinterpret_cast<int*>(base + rva_vendor_count);
            auto** vtable = *reinterpret_cast<unsigned char***>(base + rva_vendor_table);
            if (vid >= 0 && vcount > 0 && vcount < 256 && vtable) {
                for (int i = 0; i < vcount; ++i) {
                    unsigned char* ve = vtable[i];
                    if (!ve) continue;
                    if (*reinterpret_cast<int*>(ve + 28) == vid) {
                        const char* vname = *reinterpret_cast<const char**>(ve + 12);
                        const char* vimg  = *reinterpret_cast<const char**>(ve + 32);
                        if (vname && vname[0]) dialog_text_utf8(vname, out.merchant_name, sizeof(out.merchant_name));
                        if (vimg && vimg[0])   dialog_text_utf8(vimg, out.merchant_image, sizeof(out.merchant_image));
                        break;
                    }
                }
            }
            if (!out.merchant_name[0]) std::snprintf(out.merchant_name, sizeof(out.merchant_name), "Merchant");
        } else {
            derive_container_name(target, out.merchant_name, sizeof(out.merchant_name));
        }

        // Helper: read current player ammo count for an ammo type
        void* ammo_mgr = *reinterpret_cast<void**>(base + rva_ammo_mgr_global);
        void* ammo_def = nullptr;
        if (ammo_mgr) {
            void** avt = *reinterpret_cast<void***>(ammo_mgr);
            typedef void* (__fastcall* GetAmmoDefFn)(void*, void*);
            ammo_def = reinterpret_cast<GetAmmoDefFn>(avt[6])(ammo_mgr, nullptr);
        }

        auto append_target_item = [&](void* ent) {
            void** evt = *reinterpret_cast<void***>(ent);
            unsigned char* winfo = fn_wpn_data(ent, nullptr);
            if (!winfo) return;
            if (!reinterpret_cast<BoolVFn>(evt[177])(ent, nullptr)) return;
            if (*reinterpret_cast<int*>(winfo + off_wpn_valid_flag) == 0) return;

            const char* cls = reinterpret_cast<StrVFn>(evt[223])(ent, nullptr);
            if (!cls || !cls[0]) return;
            const int sub_id = reinterpret_cast<IntVFn>(evt[169])(ent, nullptr);
            const bool stackable = reinterpret_cast<BoolVFn>(evt[250])(ent, nullptr);
            const int ent_idx = *reinterpret_cast<int*>(static_cast<unsigned char*>(ent) + off_ent_index);
            // Slot 255 (0xFF) marks a removed/unslotted ghost weapon (verified in client.dll 0x1009C7F0 & vampire.dll 0x1032E8B0).
            if (ent_idx < 0 || ent_idx == 255) return;
            const int raw_stack = stackable
                ? std::max(1, *reinterpret_cast<int*>(static_cast<unsigned char*>(ent) + off_ent_stack_count))
                : 1;

            bool is_ammo = false;
            bool is_full = false;
            int ammo_have = 0;
            int max_cnt = 1;
            const int clip_size = std::max(1, *reinterpret_cast<int*>(winfo + off_wpn_clip_size));

            // Match vanilla VBarterUI::Populate (client.dll 0x1016D150) in the shop, containers and the hover preview,
            // scanning live rva_all_wpn_handles owned by the player instead of the stale rva_player_handles cache.
            void* owned = nullptr;
            {
                const int live_cnt = *reinterpret_cast<int*>(base + rva_all_wpn_count);
                auto* live_handles = *reinterpret_cast<std::uint32_t**>(base + rva_all_wpn_handles);
                if (live_cnt > 0 && live_handles) {
                    for (int oi = 0; oi < live_cnt; ++oi) {
                        void* cand = resolve_handle(base, live_handles[oi]);
                        if (!cand || cand == ent) continue;
                        if (fn_get_owner(cand, nullptr) != player) continue;
                        const int cslot = *reinterpret_cast<int*>(static_cast<unsigned char*>(cand) + off_ent_index);
                        if (cslot < 0 || cslot == 255) continue;
                        void** cvt = *reinterpret_cast<void***>(cand);
                        const char* ccls = reinterpret_cast<StrVFn>(cvt[223])(cand, nullptr);
                        if (!ccls || _stricmp(ccls, cls) != 0) continue;
                        const int csub = reinterpret_cast<IntVFn>(cvt[169])(cand, nullptr);
                        if (csub == sub_id) {
                            owned = cand;
                            break;
                        }
                    }
                } else {
                    owned = fn_has_wpn(cls, sub_id);
                }
            }
            if (owned) {
                if (stackable) {
                    unsigned char* own_info = fn_wpn_data(owned, nullptr);
                    const int own_cnt = *reinterpret_cast<int*>(static_cast<unsigned char*>(owned) + off_ent_stack_count);
                    max_cnt = own_info ? *reinterpret_cast<int*>(own_info + off_wpn_max_stack) : 1;
                    if (max_cnt > 0 && own_cnt >= max_cnt) is_full = true;
                } else {
                    auto* ia = *reinterpret_cast<unsigned char**>(winfo + off_wpn_ammo_icon_a);
                    auto* ib = *reinterpret_cast<unsigned char**>(winfo + off_wpn_ammo_icon_b);
                    if (ia && *reinterpret_cast<int*>(ia + 132) != 0 && ib && *reinterpret_cast<int*>(ib + 132) != 0) {
                        is_ammo = true;
                        const int atype = *reinterpret_cast<int*>(static_cast<unsigned char*>(ent) + off_ent_ammo_type);
                        if (atype >= 0) {
                            ammo_have = std::max(0, fn_player_ammo(player, nullptr, atype));
                            if (ammo_def) max_cnt = std::max(0, fn_max_ammo(ammo_def, nullptr, atype));
                        }
                        is_full = fn_ammo_full(ent, nullptr, player) || (max_cnt > 0 && ammo_have >= max_cnt);
                    } else {
                        // Already-owned non-ammo, non-stackable weapon/armor: vanilla VBarterUI skips it
                        // in both Shop and Loot containers (GiveWeaponToPlayer would silently destroy duplicates).
                        return;
                    }
                }
            } else {
                max_cnt = stackable ? *reinterpret_cast<int*>(winfo + off_wpn_max_stack) : 1;
            }

            // Stack identical items (ammo boxes -> total rounds like Skyrim arrows; stackables -> total count;
            // duplicate items -> unit count) across the shop, containers and the hover preview.
            const int add_units = (mode == BLSE_BARTER_MODE_SHOP)
                ? 1
                : (is_ammo ? clip_size : (stackable ? raw_stack : 1));
            for (int k = 0; k < out.merchant_count; ++k) {
                if (_stricmp(out.merchant_items[k].classname, cls) == 0 &&
                    ((out.merchant_items[k].flags & BLSE_BARTER_ITEM_AMMO) != 0) == is_ammo) {
                    out.merchant_items[k].count += add_units;
                    return;
                }
            }
            if (out.merchant_count >= BLSE_BARTER_MAX_ITEMS) return;

            BLSE_BarterItem& it = out.merchant_items[out.merchant_count++];
            std::memset(&it, 0, sizeof(it));
            it.entity_index = ent_idx;
            std::snprintf(it.classname, sizeof(it.classname), "%s", cls);

            const char* raw_name = is_ammo
                ? reinterpret_cast<const char*>(winfo + item_ammo_name)
                : reinterpret_cast<const char*>(winfo + item_printname);
            if (!raw_name || !raw_name[0] || raw_name[0] == '#') {
                raw_name = reinterpret_cast<const char*>(winfo + item_printname);
            }
            if (raw_name && raw_name[0] && raw_name[0] != '#') {
                dialog_text_utf8(raw_name, it.name, sizeof(it.name));
            }

            if (mode == BLSE_BARTER_MODE_SHOP) {
                it.price = static_cast<int>(fn_buy_cost(ent, nullptr, player, target, is_ammo ? 1 : 0));
            } else {
                it.price = is_ammo ? *reinterpret_cast<int*>(winfo + off_wpn_ammo_worth)
                                   : *reinterpret_cast<int*>(winfo + item_worth);
            }
            if (it.price < 0) it.price = 0;
            it.count = add_units;
            it.max_count = max_cnt;
            it.ammo_have = ammo_have;

            unsigned int flags = 0;
            if (is_ammo) flags |= BLSE_BARTER_ITEM_AMMO;
            if (stackable) flags |= BLSE_BARTER_ITEM_STACKABLE;
            if (is_full) flags |= BLSE_BARTER_ITEM_FULL;
            if (mode == BLSE_BARTER_MODE_SHOP) {
                const bool afford = fn_can_buy(ent, nullptr, player, target, is_ammo ? 1 : 0);
                if (afford && !is_full && ent_idx >= 0) flags |= BLSE_BARTER_ITEM_CAN_TRADE;
            } else {
                if (!is_full && ent_idx >= 0) flags |= BLSE_BARTER_ITEM_CAN_TRADE;
            }
            it.flags = flags;
        };

        // 1. Read Merchant / Container items
        if (use_live_all_weapons) {
            const int acount = *reinterpret_cast<int*>(base + rva_all_wpn_count);
            auto* ahandles = *reinterpret_cast<std::uint32_t**>(base + rva_all_wpn_handles);
            if (acount > 0 && ahandles) {
                for (int i = 0; i < acount; ++i) {
                    void* ent = resolve_handle(base, ahandles[i]);
                    if (!ent) continue;
                    void* owner = fn_get_owner(ent, nullptr);
                    if (!owner) continue;
                    auto* net = reinterpret_cast<unsigned char*>(owner) + 8;
                    void** nvt = *reinterpret_cast<void***>(net);
                    const int own_idx = reinterpret_cast<IntVFn>(nvt[9])(net, nullptr); // IClientNetworkable::entindex (+36)
                    if (own_idx == target_idx) append_target_item(ent);
                }
            }
        } else {
            fn_refresh();
            const int mcount = *reinterpret_cast<int*>(base + rva_barter_count);
            auto* mhandles = *reinterpret_cast<std::uint32_t**>(base + rva_barter_handles);
            if (mcount > 0 && mhandles) {
                for (int i = 0; i < mcount; ++i) {
                    void* ent = resolve_handle(base, mhandles[i]);
                    if (ent) append_target_item(ent);
                }
            }
        }

        // 2. Read Player inventory items (for Sell tab in Shop mode, or Store tab in Loot Search mode).
        //    Scan live rva_all_wpn_handles filtered by fn_get_owner(ent) == player instead of the stale
        //    rva_player_handles cache so vbarter give / take updates YOUR ITEMS on the very next frame.
        if (mode == BLSE_BARTER_MODE_SHOP || mode == BLSE_BARTER_MODE_LOOT) {
            void* active_wpn = fn_active_wpn(player, nullptr);
            const int acount = *reinterpret_cast<int*>(base + rva_all_wpn_count);
            auto* ahandles = *reinterpret_cast<std::uint32_t**>(base + rva_all_wpn_handles);
            const int pcount = (acount > 0 && ahandles) ? acount : *reinterpret_cast<int*>(base + rva_player_count);
            auto* phandles = (acount > 0 && ahandles) ? ahandles : *reinterpret_cast<std::uint32_t**>(base + rva_player_handles);
            if (pcount > 0 && phandles) {
                for (int i = 0; i < pcount && out.player_count < BLSE_BARTER_MAX_ITEMS; ++i) {
                    void* ent = resolve_handle(base, phandles[i]);
                    if (!ent) continue;
                    if (fn_get_owner(ent, nullptr) != player) continue;
                    void** evt = *reinterpret_cast<void***>(ent);
                    unsigned char* winfo = fn_wpn_data(ent, nullptr);
                    if (!winfo) continue;
                    if (!reinterpret_cast<BoolVFn>(evt[177])(ent, nullptr)) continue;
                    if (*reinterpret_cast<int*>(winfo + off_wpn_valid_flag) == 0) continue;
                    if (*(static_cast<unsigned char*>(ent) + off_ent_hidden_flag) != 0) continue;

                    const char* cls = reinterpret_cast<StrVFn>(evt[223])(ent, nullptr);
                    if (!cls || !cls[0]) continue;
                    const bool stackable = reinterpret_cast<BoolVFn>(evt[250])(ent, nullptr);
                    const int ent_idx = *reinterpret_cast<int*>(static_cast<unsigned char*>(ent) + off_ent_index);
                    if (ent_idx < 0 || ent_idx == 255) continue;

                    BLSE_BarterItem& it = out.player_items[out.player_count++];
                    std::memset(&it, 0, sizeof(it));
                    it.entity_index = ent_idx;
                    std::snprintf(it.classname, sizeof(it.classname), "%s", cls);

                    const char* raw_name = reinterpret_cast<const char*>(winfo + item_printname);
                    if (raw_name && raw_name[0] && raw_name[0] != '#') {
                        dialog_text_utf8(raw_name, it.name, sizeof(it.name));
                    }

                    if (mode == BLSE_BARTER_MODE_SHOP) {
                        it.price = static_cast<int>(fn_sell_cost(ent, nullptr, player, target, 0));
                    } else {
                        it.price = *reinterpret_cast<int*>(winfo + item_worth);
                    }
                    if (it.price < 0) it.price = 0;
                    it.count = stackable ? std::max(1, *reinterpret_cast<int*>(static_cast<unsigned char*>(ent) + off_ent_stack_count)) : 1;
                    it.max_count = stackable ? *reinterpret_cast<int*>(winfo + off_wpn_max_stack) : 1;

                    unsigned int flags = 0;
                    if (stackable) flags |= BLSE_BARTER_ITEM_STACKABLE;
                    if (ent == active_wpn) flags |= BLSE_BARTER_ITEM_EQUIPPED;
                    if (mode == BLSE_BARTER_MODE_SHOP) {
                        const bool sellable = fn_can_sell(ent, nullptr, player, target, 0);
                        if (sellable && ent_idx >= 0) flags |= BLSE_BARTER_ITEM_CAN_TRADE;
                    } else {
                        const bool droppable = (*reinterpret_cast<int*>(winfo + off_wpn_droppable) != 0);
                        if (droppable && ent != active_wpn && ent_idx >= 0) flags |= BLSE_BARTER_ITEM_CAN_TRADE;
                    }
                    it.flags = flags;
                }
            }
        }
        if (!logged_first_read && log_fn && (out.merchant_count > 0 || out.player_count > 0 || mode != BLSE_BARTER_MODE_HOVER_LOOT)) {
            logged_first_read = true;
            char msg[160];
            std::snprintf(msg, sizeof(msg), "barter_hud: read mode=%d target=%d name='%s' items=%d player_items=%d",
                          mode, target_idx, out.merchant_name, out.merchant_count, out.player_count);
            log_fn(msg);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool run_barter_action_raw(HMODULE m, int action, int entity_index) {
    auto* base = reinterpret_cast<unsigned char*>(m);
    __try {
        if (action == BLSE_BARTER_ACTION_CLOSE) {
            void* vb = find_hud_element(m, "VBarterUI");
            if (!vb) return false;
            typedef char (__fastcall* HideFn)(void*, void*);
            reinterpret_cast<HideFn>(base + rva_vbarter_hide)(vb, nullptr);
            sync_barter_panel_suppression(m, false);
            return true;
        }
        void* engine = *reinterpret_cast<void**>(base + rva_engine_client);
        if (!engine) return false;
        void** evt = *reinterpret_cast<void***>(engine);
        // Must use IVEngineClient::ServerCmd (slot 27, +108 — matching client.dll 0x10170AA0):
        // "vbarter" is a server-only ConCommand (vampire.dll) not in engine.dll's ClientCmd forward
        // whitelist, so ClientCmd (slot 28) fails in process-split mode whereas ServerCmd writes
        // directly to cls.netchan.message ahead of any later ClientCmd("barterend").
        typedef void (__fastcall* ServerCmdFn)(void*, void*, const char*, int);
        auto server_cmd = reinterpret_cast<ServerCmdFn>(evt[27]); // +108 = slot 27

        if (entity_index < 0 || entity_index == 255) return false;
        const char* verb = nullptr;
        if (action == BLSE_BARTER_ACTION_BUY)       verb = "vbarter buy %d";
        else if (action == BLSE_BARTER_ACTION_SELL) verb = "vbarter sell %d";
        else if (action == BLSE_BARTER_ACTION_TAKE) verb = "vbarter take %d";
        else if (action == BLSE_BARTER_ACTION_GIVE) verb = "vbarter give %d";
        if (!verb) return false;

        char cmd[64];
        std::snprintf(cmd, sizeof(cmd), verb, entity_index);
        if (log_fn) {
            char msg[128];
            std::snprintf(msg, sizeof(msg), "barter_hud: ServerCmd('%s')", cmd);
            log_fn(msg);
        }
        server_cmd(engine, nullptr, cmd, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool contains_icase(const char* hay, const char* needle) {
    if (!hay || !needle || !*needle) return false;
    const std::size_t nlen = std::strlen(needle);
    for (const char* p = hay; *p; ++p) {
        std::size_t i = 0;
        while (i < nlen && p[i] &&
               std::tolower(static_cast<unsigned char>(p[i])) == std::tolower(static_cast<unsigned char>(needle[i]))) {
            ++i;
        }
        if (i == nlen) return true;
    }
    return false;
}

int disc_slot_for_group(const char* name) {
    if (!name || !*name) return -1;
    if (contains_icase(name, "animalism")) return 0;
    if (contains_icase(name, "auspex")) return 1;
    if (contains_icase(name, "blood_heal") || contains_icase(name, "bloodheal")) return 2;
    if (contains_icase(name, "celerity")) return 3;
    if (contains_icase(name, "corpus_vampirus") || contains_icase(name, "blood_buff")) return 4;
    if (contains_icase(name, "dementation")) return 5;
    if (contains_icase(name, "dominate")) return 6;
    if (contains_icase(name, "fortitude")) return 7;
    if (contains_icase(name, "obfuscate")) return 8;
    if (contains_icase(name, "potence")) return 9;
    if (contains_icase(name, "presence")) return 10;
    if (contains_icase(name, "protean")) return 11;
    if (contains_icase(name, "thaumaturgy") || contains_icase(name, "blood_shield")) return 12;
    if (contains_icase(name, "shield_of_faith")) return 13;
    if (contains_icase(name, "divine_vision")) return 14;
    if (contains_icase(name, "holy_light")) return 15;
    if (contains_icase(name, "mind_shield")) return 16;
    return -1;
}

void read_status_effects_raw(unsigned char* base, unsigned char* pbytes, double engine_now, BLSE_HudLiveState& out) {
    out.status_effect_count = 0;
    if (!client_code_ok) return;
    __try {
        const int te_count = *reinterpret_cast<const int*>(pbytes + off_player_te_count);
        if (te_count <= 0) return;
        const int clamped_te = (std::min)(te_count, 32);
        const int* te_ids = reinterpret_cast<const int*>(pbytes + off_player_te_ids);

        const int group_total = *reinterpret_cast<const int*>(base + rva_te_groups_global + 4);
        auto** group_list = *reinterpret_cast<unsigned char***>(base + rva_te_groups_global + 8);
        if (!group_list || group_total <= 0 || group_total > 4096) return;

        typedef const char* (__fastcall* GetTraitNameFn)(void*, void*);
        auto fn_trait_name = reinterpret_cast<GetTraitNameFn>(base + rva_get_trait_name);

        const int* active_disc = reinterpret_cast<const int*>(pbytes + off_player_active_disc);
        const float* disc_begin = reinterpret_cast<const float*>(pbytes + off_player_disc_begin);
        const float* disc_dur = reinterpret_cast<const float*>(pbytes + off_player_disc_dur);

        for (int i = 0; i < clamped_te; ++i) {
            const int gid = te_ids[i];
            if (gid < 0 || gid >= group_total) continue;
            unsigned char* grp = group_list[gid];
            if (!grp) continue;

            const char* gname = *reinterpret_cast<const char* const*>(grp + 0x08);
            const int category = *reinterpret_cast<const int*>(grp + 0x0C);
            // Keep temporary Discipline (2) / Numina (3) effects, plus Frenzy (in Clan category 0).
            const bool is_frenzy = (category == 0 && contains_icase(gname, "frenzy"));
            if (category != 2 && category != 3 && !is_frenzy) continue;

            const int eff_count = *reinterpret_cast<const int*>(grp + 0x10);
            unsigned char* eff_base = *reinterpret_cast<unsigned char**>(grp + 0x14);
            if (!eff_base || eff_count <= 0 || eff_count > 64) continue;

            const int dslot = disc_slot_for_group(gname);
            float grp_remaining = 1.0f;
            float grp_duration = 0.0f;
            if (dslot >= 0 && dslot < 17 && active_disc[dslot] > 0) {
                const float dur = disc_dur[dslot];
                const float begin = disc_begin[dslot];
                if (std::isfinite(dur) && std::isfinite(begin) && dur > 0.05f && engine_now > 0.0) {
                    const double elapsed = engine_now - static_cast<double>(begin);
                    if (elapsed >= -0.5 && elapsed <= static_cast<double>(dur) + 1.0) {
                        grp_duration = dur;
                        grp_remaining = std::clamp(1.0f - static_cast<float>(elapsed / static_cast<double>(dur)), 0.0f, 1.0f);
                    }
                }
            }

            for (int e = 0; e < eff_count; ++e) {
                unsigned char* te = eff_base + static_cast<std::size_t>(e) * 68;
                const char* tname = fn_trait_name(te, nullptr);
                if (!tname || !*tname) continue;

                const char* icon_key = nullptr;
                const char* label = nullptr;
                bool is_heal_rate = false;
                if (_stricmp(tname, "Strength") == 0) { icon_key = "strength"; label = "Strength"; }
                else if (_stricmp(tname, "Dexterity") == 0) { icon_key = "dexterity"; label = "Dexterity"; }
                else if (_stricmp(tname, "Stamina") == 0) { icon_key = "stamina"; label = "Stamina"; }
                else if (_stricmp(tname, "Charisma") == 0) { icon_key = "charisma"; label = "Charisma"; }
                else if (_stricmp(tname, "Wits") == 0) { icon_key = "wits"; label = "Wits"; }
                else if (_stricmp(tname, "VampHeal_Type") == 0 || contains_icase(tname, "healing")) {
                    icon_key = "healing_rate";
                    label = "Healing Rate";
                    is_heal_rate = true;
                }
                if (!icon_key) continue;

                const int mod_op = *reinterpret_cast<const int*>(te + 0x10);
                const int mod_val = *reinterpret_cast<const int*>(te + 0x14);

                bool is_debuff = false;
                if (is_heal_rate) {
                    if (mod_op == 0 && mod_val != 0) {
                        is_debuff = (mod_val < 0);
                    } else if (mod_op >= 9 && mod_op <= 11 && mod_val > 0 && mod_val != 100) {
                        is_debuff = (mod_val > 100);
                    } else {
                        continue;
                    }
                } else {
                    // Only show additive stat buffs/debuffs; skip Max/Min cap helpers (e.g. Corpus_Vampirus Max 10).
                    if (mod_op != 0 || mod_val == 0) continue;
                    is_debuff = (mod_val < 0);
                }

                // Merge duplicate (icon_key, is_debuff) entries (e.g. overlapping sources).
                int existing = -1;
                for (int k = 0; k < out.status_effect_count; ++k) {
                    if (std::strcmp(out.status_effects[k].icon, icon_key) == 0 &&
                        (out.status_effects[k].is_debuff != 0) == is_debuff) {
                        existing = k;
                        break;
                    }
                }
                if (existing >= 0) {
                    BLSE_StatusEffect& dst = out.status_effects[existing];
                    if (grp_duration > 0.0f && (dst.duration <= 0.0f || grp_remaining > dst.remaining)) {
                        dst.remaining = grp_remaining;
                        dst.duration = grp_duration;
                    }
                    if (!is_heal_rate) dst.amount += mod_val;
                    continue;
                }
                if (out.status_effect_count >= BLSE_MAX_STATUS_EFFECTS) continue;

                BLSE_StatusEffect& dst = out.status_effects[out.status_effect_count++];
                std::memset(&dst, 0, sizeof(dst));
                std::snprintf(dst.icon, sizeof(dst.icon), "%s", icon_key);
                std::snprintf(dst.label, sizeof(dst.label), "%s", label);
                dst.remaining = is_debuff ? 1.0f : grp_remaining;
                dst.duration = is_debuff ? 0.0f : grp_duration;
                dst.is_debuff = is_debuff ? 1 : 0;
                dst.amount = mod_val;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.status_effect_count = 0;
    }
}

struct DiscTimerTrack {
    int last_lvl = 0;
    float last_dur = 0.0f;
    float last_rem = 0.0f;
    bool paused_latched = false;
    float paused_rem = 0.0f;
};
DiscTimerTrack disc_tracks[17]{};

void read_active_discs_raw(unsigned char* pbytes, double engine_now, BLSE_HudLiveState& out) {
    out.active_disc_count = 0;
    if (!client_code_ok) return;
    static const char* const kDiscNames[17] = {
        "animalism", "auspex", "blood_healing", "celerity", "corpus_vampirus",
        "dementation", "dominate", "fortitude", "obfuscate", "potence",
        "presence", "protean", "thaumaturgy", "shield_of_faith", "divine_vision",
        "holy_light", "mind_shield"
    };
    __try {
        const int* active_disc = reinterpret_cast<const int*>(pbytes + off_player_active_disc);
        const float* disc_begin = reinterpret_cast<const float*>(pbytes + off_player_disc_begin);
        const float* disc_dur = reinterpret_cast<const float*>(pbytes + off_player_disc_dur);
        const bool obf_moving = (*(pbytes + off_player_obf_moving) != 0);
        for (int s = 0; s < 17; ++s) {
            const int lvl = active_disc[s];
            DiscTimerTrack& tr = disc_tracks[s];
            if (lvl <= 0) {
                tr = {};
                continue;
            }
            if (out.active_disc_count >= BLSE_MAX_ACTIVE_DISCS) continue;
            const float dur = disc_dur[s];
            const float begin = disc_begin[s];
            float out_dur = 0.0f;
            float out_rem = 0.0f;
            if (std::isfinite(dur) && std::isfinite(begin) && dur > 0.05f && engine_now > 0.0) {
                const double elapsed = engine_now - static_cast<double>(begin);
                if (elapsed >= -0.5 && elapsed <= static_cast<double>(dur) + 2.0) {
                    out_dur = dur;
                    const float raw_rem = std::clamp(dur - static_cast<float>(elapsed), 0.0f, dur);
                    const bool is_fresh = (tr.last_lvl != lvl) || (std::fabs(tr.last_dur - dur) > 0.05f);
                    const bool is_recast = !is_fresh && (raw_rem > tr.last_rem + 0.65f);

                    if (s == 8) {
                        // Obfuscate: when standing still / lurking (m_bObfWasMoving == 0), the engine
                        // periodically bumps disc_begin forward between network snapshots while engine_now
                        // keeps ticking. Hold the exact remaining time completely frozen instead of jittering.
                        if (!obf_moving) {
                            if (is_fresh || is_recast || !tr.paused_latched) {
                                tr.paused_rem = (is_fresh || is_recast) ? raw_rem : tr.last_rem;
                                tr.paused_latched = true;
                            }
                            out_rem = std::clamp(tr.paused_rem, 0.0f, dur);
                        } else {
                            tr.paused_latched = false;
                            // Avoid minor 1-tick backward bounce when resuming from pause or between snapshots
                            if (!is_fresh && !is_recast && raw_rem > tr.last_rem && (raw_rem - tr.last_rem) < 0.45f) {
                                out_rem = tr.last_rem;
                            } else {
                                out_rem = raw_rem;
                            }
                        }
                    } else {
                        tr.paused_latched = false;
                        // Suppress tiny sub-tick backward jitter on any active discipline timer without blocking recasts
                        if (!is_fresh && !is_recast && raw_rem > tr.last_rem && (raw_rem - tr.last_rem) < 0.35f) {
                            out_rem = tr.last_rem;
                        } else {
                            out_rem = raw_rem;
                        }
                    }
                    tr.last_lvl = lvl;
                    tr.last_dur = dur;
                    tr.last_rem = out_rem;
                }
            }
            BLSE_ActiveDiscipline& dst = out.active_discs[out.active_disc_count++];
            std::memset(&dst, 0, sizeof(dst));
            std::snprintf(dst.name, sizeof(dst.name), "%s", kDiscNames[s]);
            dst.level = lvl;
            dst.duration = out_dur;
            dst.remaining = out_rem;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.active_disc_count = 0;
    }
}

void read_progress_bar_raw(BLSE_HudLiveState& out) {
    __try {
        auto* pb = static_cast<unsigned char*>(game_hud_find_part_panel(BLSE_HUD_PART_PROGRESS));
        if (!pb) return;
        const bool active = (*(pb + off_progbar_active) != 0);
        const int pct = std::clamp(*reinterpret_cast<const int*>(pb + off_progbar_pct), 0, 100);
        const int diff = *reinterpret_cast<const int*>(pb + off_progbar_diff);
        const int failed = *reinterpret_cast<const int*>(pb + off_progbar_failed);
        const std::uint8_t flags = *(pb + off_progbar_flags);

        out.progress_active = (active || ((flags & 0x01u) != 0)) ? 1 : 0;
        out.progress_percent = pct;
        out.progress_difficulty = diff;
        out.progress_failed = failed;
        out.progress_flags = flags;

        const char* label = "";
        if ((flags & 0x04u) != 0) {
            if (out.progress_active) label = "LOCKPICKING";
            else if ((flags & 0x08u) != 0) label = "UNLOCKED";
            else if (failed > 0) label = "LOCKPICKING FAILED";
            else label = "ABORTED";
        } else if ((flags & 0x20u) != 0) {
            if (out.progress_active) label = "ARMING EXPLOSIVE";
            else if ((flags & 0x40u) != 0) label = "EXPLOSIVE ARMED";
            else label = "ABORTED";
        } else if ((flags & 0x80u) != 0) {
            label = out.progress_active ? "ZOMBIE ACTIVE" : "ZOMBIE ENDED";
        } else if (out.progress_active) {
            label = "IN PROGRESS";
        }
        std::snprintf(out.progress_label, sizeof(out.progress_label), "%s", label);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.progress_active = 0;
    }
}

void format_use_key_label(char* out, std::size_t cap) {
    if (!out || cap == 0) return;
    const int k = first_key_bound_to("+use");
    const char* kn = (k >= 0) ? key_name(k) : nullptr;
    if (!kn || !kn[0]) {
        std::snprintf(out, cap, "E");
        return;
    }
    if (_stricmp(kn, "MOUSE1") == 0) { std::snprintf(out, cap, "LMB"); return; }
    if (_stricmp(kn, "MOUSE2") == 0) { std::snprintf(out, cap, "RMB"); return; }
    if (_stricmp(kn, "MOUSE3") == 0) { std::snprintf(out, cap, "MMB"); return; }
    std::size_t i = 0;
    for (; i + 1 < cap && kn[i]; ++i) {
        out[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(kn[i])));
    }
    out[i] = '\0';
}

void read_pickup_target_raw(unsigned char* base, void* player, BLSE_HudLiveState& out) {
    if (!client_code_ok || !player) return;
    auto* pbytes = static_cast<unsigned char*>(player);
    out.use_hl_type = *reinterpret_cast<int*>(pbytes + off_player_hl_type);
    format_use_key_label(out.use_key, sizeof(out.use_key));

    if (out.use_target <= 0) return;
    if (out.use_icon != use_icon_pickup && out.use_hl_type != hl_type_pickup) return;

    __try {
        void* ent_list_if = *reinterpret_cast<void**>(base + rva_ent_list_iface);
        if (!ent_list_if) return;
        typedef void* (__fastcall* GetClientEntFn)(void*, void*, int);
        typedef unsigned char* (__fastcall* GetWpnDataFn)(void*, void*);
        typedef void* (__fastcall* GetOwnerFn)(void*, void*);
        typedef bool (__fastcall* IsAmmoFullFn)(void*, void*, void*);
        typedef bool (__fastcall* BoolVFn)(void*, void*);
        typedef int (__fastcall* IntVFn)(void*, void*);
        typedef const char* (__fastcall* StrVFn)(void*, void*);

        auto fn_get_ent   = reinterpret_cast<GetClientEntFn>(base + rva_get_client_ent);
        auto fn_wpn_data  = reinterpret_cast<GetWpnDataFn>(base + rva_get_wpn_data);
        auto fn_get_owner = reinterpret_cast<GetOwnerFn>(base + rva_get_owner);
        auto fn_ammo_full = reinterpret_cast<IsAmmoFullFn>(base + rva_is_ammo_full);

        void* ent = fn_get_ent(ent_list_if, nullptr, out.use_target);
        if (!ent) return;

        // When use_icon == 73, pickup wrappers store C_BaseCombatWeapon*
        // at +0x3EC (1004). For non-73 hl_type==7 targets, verify the entity is registered in rva_all_wpn_handles.
        void* wpn = nullptr;
        if (out.use_icon == use_icon_pickup) {
            wpn = *reinterpret_cast<void**>(static_cast<unsigned char*>(ent) + off_pickup_weapon_ptr);
        }
        const int acount = *reinterpret_cast<int*>(base + rva_all_wpn_count);
        auto* ahandles = *reinterpret_cast<std::uint32_t**>(base + rva_all_wpn_handles);
        if (!wpn && acount > 0 && ahandles) {
            for (int i = 0; i < acount; ++i) {
                if (resolve_handle(base, ahandles[i]) == ent) {
                    wpn = ent;
                    break;
                }
            }
        }
        if (!wpn) return;

        unsigned char* winfo = fn_wpn_data(wpn, nullptr);
        if (!winfo || *reinterpret_cast<int*>(winfo + off_wpn_valid_flag) == 0) return;

        void** wvt = *reinterpret_cast<void***>(wpn);
        const char* cls = (wvt && wvt[223]) ? reinterpret_cast<StrVFn>(wvt[223])(wpn, nullptr) : nullptr;
        if (!cls || !cls[0]) cls = reinterpret_cast<const char*>(winfo + item_classname);
        if (!cls || !cls[0]) return;

        const int sub_id = (wvt && wvt[169]) ? reinterpret_cast<IntVFn>(wvt[169])(wpn, nullptr) : 0;
        const bool stackable = (wvt && wvt[250]) ? reinterpret_cast<BoolVFn>(wvt[250])(wpn, nullptr) : false;
        const int raw_stack = stackable
            ? (std::max)(1, *reinterpret_cast<int*>(static_cast<unsigned char*>(wpn) + off_ent_stack_count))
            : 1;
        const int clip_size = (std::max)(1, *reinterpret_cast<int*>(winfo + off_wpn_clip_size));

        // Scan live rva_all_wpn_handles for an entity actually owned by the local player right now
        // (never use rva_player_has_wpn, which scans the stale rva_player_handles cache and can
        // falsely match a ground/dropped pickup that is not in the player's inventory).
        void* owned = nullptr;
        if (acount > 0 && ahandles) {
            for (int i = 0; i < acount; ++i) {
                void* cand = resolve_handle(base, ahandles[i]);
                if (!cand || cand == wpn || cand == ent) continue;
                if (fn_get_owner(cand, nullptr) != player) continue;
                void** cvt = *reinterpret_cast<void***>(cand);
                if (!cvt || !cvt[223] || !cvt[169]) continue;
                const bool c_stackable = cvt[250] ? reinterpret_cast<BoolVFn>(cvt[250])(cand, nullptr) : false;
                if (c_stackable && *reinterpret_cast<int*>(static_cast<unsigned char*>(cand) + off_ent_stack_count) <= 0) {
                    continue;
                }
                const char* c_cls = reinterpret_cast<StrVFn>(cvt[223])(cand, nullptr);
                if (!c_cls || _stricmp(c_cls, cls) != 0) continue;
                const int c_sub = reinterpret_cast<IntVFn>(cvt[169])(cand, nullptr);
                if (c_sub != sub_id) continue;
                owned = cand;
                break;
            }
        }
        bool is_ammo = false;
        bool is_full = false;
        if (owned) {
            if (stackable) {
                unsigned char* own_info = fn_wpn_data(owned, nullptr);
                const int own_cnt = *reinterpret_cast<int*>(static_cast<unsigned char*>(owned) + off_ent_stack_count);
                const int max_cnt = own_info ? *reinterpret_cast<int*>(own_info + off_wpn_max_stack) : 1;
                if (max_cnt > 0 && own_cnt >= max_cnt) is_full = true;
            } else {
                auto* ia = *reinterpret_cast<unsigned char**>(winfo + off_wpn_ammo_icon_a);
                auto* ib = *reinterpret_cast<unsigned char**>(winfo + off_wpn_ammo_icon_b);
                if (ia && *reinterpret_cast<int*>(ia + 132) != 0 && ib && *reinterpret_cast<int*>(ib + 132) != 0) {
                    is_ammo = true;
                    is_full = fn_ammo_full(wpn, nullptr, player);
                }
            }
        }

        const char* raw_name = is_ammo
            ? reinterpret_cast<const char*>(winfo + item_ammo_name)
            : reinterpret_cast<const char*>(winfo + item_printname);
        if (!raw_name || !raw_name[0] || raw_name[0] == '#') {
            raw_name = reinterpret_cast<const char*>(winfo + item_printname);
        }

        out.pickup_active = 1;
        std::snprintf(out.pickup_class, sizeof(out.pickup_class), "%s", cls);
        if (raw_name && raw_name[0] && raw_name[0] != '#') {
            dialog_text_utf8(raw_name, out.pickup_name, sizeof(out.pickup_name));
        }
        int worth = is_ammo ? *reinterpret_cast<int*>(winfo + off_wpn_ammo_worth)
                            : *reinterpret_cast<int*>(winfo + item_worth);
        if (worth < 0) worth = 0;
        out.pickup_worth = worth;
        out.pickup_count = is_ammo ? clip_size : (stackable ? raw_stack : 1);
        unsigned int flags = 0;
        if (is_ammo) flags |= BLSE_PICKUP_AMMO;
        if (owned)   flags |= BLSE_PICKUP_OWNED;
        if (is_full) flags |= BLSE_PICKUP_FULL;
        out.pickup_flags = flags;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out.pickup_active = 0;
    }
}

bool read_hud_live_state_raw(HMODULE m, BLSE_HudLiveState& out, bool include_status_effects, bool include_active_discs, bool include_progress, bool include_pickup, bool include_view, bool include_ext) {
    auto* base = reinterpret_cast<unsigned char*>(m);
    __try {
        if (include_ext) out.player_history = -1;
        void* player = *reinterpret_cast<void**>(base + rva_local_player);
        if (!player) return true;
        auto* pbytes = static_cast<unsigned char*>(player);
        out.use_target = *reinterpret_cast<int*>(pbytes + off_player_use_target);
        out.use_icon = *reinterpret_cast<int*>(pbytes + off_player_use_icon);

        const bool is_feeding = (*(pbytes + off_player_is_feeding) != 0);
        const float feed_interval = *reinterpret_cast<float*>(pbytes + off_player_feed_intvl);
        const int cur_blood = *reinterpret_cast<int*>(base + rva_feed_blood_cur);
        const int p_feed_max = *reinterpret_cast<int*>(pbytes + off_player_feed_max);

        // CFeedBar lives in CHudManager (flag BLSE_HUD_PART_FEED = 0x80), not in g_HUD.
        auto* fb = static_cast<unsigned char*>(game_hud_find_part_panel(BLSE_HUD_PART_FEED));
        void* engine = *reinterpret_cast<void**>(base + rva_engine_client);
        double engine_now = 0.0;
        if (engine) {
            void** evt = *reinterpret_cast<void***>(engine);
            typedef double (__fastcall* EngineTimeFn)(void*, void*, int);
            engine_now = reinterpret_cast<EngineTimeFn>(evt[39])(engine, nullptr, 0);
        }

        // The feeding bar's value as the game computes it (client.dll CFeedBar::Update 0x503D0, CFeedBar::Paint 0x50560):
        //  1. Compute base pct directly from cur_blood / live_max (preferring replicated m_iClientFeedMaxBloodPool)
        //     so a frame-1 race before m_iClientFeedMaxBloodPool arrives never freezes CFeedBar's stale 10/15=66%.
        //  2. Mirror CFeedBar::Paint's sub-tick drain accumulator (0x3EDE90) because hiding BLSE_HUD_PART_FEED
        //     skips CFeedBar::Paint; preserving the last sub-tick drain on early release prevents jump-back.
        //  3. Ignore stale cur_blood==0/15 at the very start of a new feed before the first FeedBar message arrives.
        static bool s_was_feeding = false;
        static bool s_saw_valid_blood = false;
        static int s_last_blood = -1;
        static double s_tick_time = 0.0;
        static float s_sub_drain_pct = 0.0f;
        static int s_last_max = 10;

        if (is_feeding && !s_was_feeding) {
            s_saw_valid_blood = (cur_blood > 0 && cur_blood < 15);
            s_last_blood = cur_blood;
            s_tick_time = engine_now;
            s_sub_drain_pct = 0.0f;
        }
        s_was_feeding = is_feeding;

        if (is_feeding && cur_blood > 0 && cur_blood < 15) {
            s_saw_valid_blood = true;
        }
        if (cur_blood != s_last_blood) {
            s_last_blood = cur_blood;
            s_tick_time = engine_now;
            s_sub_drain_pct = 0.0f;
        }

        int feed_max = (p_feed_max > 0 && p_feed_max <= 15) ? p_feed_max : 0;
        float fb_last_tick = 0.0f;
        float fb_hide_time = 0.0f;
        int fb_pct = 0;
        if (fb) {
            fb_pct = *reinterpret_cast<int*>(fb + off_feedbar_pct);
            const int fbm = *reinterpret_cast<int*>(fb + off_feedbar_max);
            if (feed_max <= 0 && fbm > 0 && fbm <= 15) feed_max = fbm;
            fb_last_tick = *reinterpret_cast<float*>(fb + off_feedbar_last_tick);
            fb_hide_time = *reinterpret_cast<float*>(fb + off_feedbar_hide_time);
        }
        if (feed_max > 0) s_last_max = feed_max;
        else feed_max = s_last_max > 0 ? s_last_max : 10;

        const bool valid_blood = (cur_blood > 0 && cur_blood < 15);
        const bool killed_drain = is_feeding && s_saw_valid_blood && (cur_blood == 0);
        const bool hold_after_release = (!is_feeding && valid_blood && fb && engine && engine_now < static_cast<double>(fb_hide_time));
        const bool show_feed = (is_feeding && (valid_blood || killed_drain)) || hold_after_release;

        if (show_feed) {
            float pct = valid_blood
                ? (100.0f * static_cast<float>(cur_blood) / static_cast<float>(feed_max))
                : 0.0f;
            if (is_feeding && valid_blood && feed_interval > 0.001f && feed_max > 0) {
                // Anchor to whichever tick timestamp is more recent (CFeedBar::Update or the edge seen here)
                const double anchor = (fb && static_cast<double>(fb_last_tick) > s_tick_time &&
                                       static_cast<double>(fb_last_tick) <= engine_now + 0.05)
                    ? static_cast<double>(fb_last_tick)
                    : s_tick_time;
                double t = (engine_now - anchor) / static_cast<double>(feed_interval);
                if (t < 0.0) t = 0.0;
                if (t > 1.0) t = 1.0;
                s_sub_drain_pct = (100.0f / static_cast<float>(feed_max)) * static_cast<float>(t);
            }
            if (valid_blood) pct -= s_sub_drain_pct;
            float ratio = pct / 100.0f;
            if (ratio < 0.0f) ratio = 0.0f;
            if (ratio > 1.0f) ratio = 1.0f;

            out.is_feeding = is_feeding ? 1 : 0;
            out.feeding_active = 1;
            out.feeding_ratio = ratio;
            out.feeding_blood = valid_blood ? cur_blood : 0;
            out.feeding_max = feed_max;
        } else {
            out.is_feeding = is_feeding ? 1 : 0;
            if (!is_feeding && (!fb || engine_now >= static_cast<double>(fb_hide_time))) {
                s_sub_drain_pct = 0.0f;
                s_saw_valid_blood = false;
            }
            (void)fb_pct;
        }

        // Detect aiming down iron sights (vtmb-ironsights.vtm) or zoomed vanilla scopes (m_iFOV).
        // The vtmb-ironsights.vtm stub at client.dll+0x63D79:
        //   stub + 14 (0x106D0024) is a scratch variable (often non-zero during hipfire, so it tells nothing).
        //   stub + 23 (0x106D0018) is float g_ironsight_blend (0.0f hipfire, >0.0f..1.0f aiming down sights).
        const int cur_fov = *reinterpret_cast<int*>(pbytes + off_player_fov);
        const bool scoped = (cur_fov > 0 && cur_fov < 55);
        bool ironsights_active = false;
        {
            const unsigned char* patch_site = base + rva_ironsights_hook;
            if (patch_site[0] == 0xE9) {
                std::int32_t rel = 0;
                std::memcpy(&rel, patch_site + 1, 4);
                const unsigned char* stub = patch_site + 5 + rel;
                if (stub[12] == 0x83 && stub[13] == 0x3D && stub[18] == 0x00 &&
                    stub[21] == 0x83 && stub[22] == 0x3D && stub[27] == 0x00) {
                    const float* ads_blend = nullptr;
                    std::memcpy(&ads_blend, stub + 23, 4);
                    if (ads_blend) {
                        const float blend = *ads_blend;
                        if (std::isfinite(blend) && blend > 0.05f && blend <= 1.05f) {
                            ironsights_active = true;
                        }
                    }
                }
            }
        }
        out.aiming_sights = (scoped || ironsights_active) ? 1 : 0;
        if (include_status_effects) {
            read_status_effects_raw(base, pbytes, engine_now, out);
        }
        if (include_active_discs) {
            read_active_discs_raw(pbytes, engine_now, out);
        }
        if (include_progress) {
            read_progress_bar_raw(out);
        }
        if (include_pickup) {
            read_pickup_target_raw(base, player, out);
        }
        if (include_view) {
            // As the game's weapons ask before they set the crosshair (C_BaseCombatWeapon::DrawCrosshair
            // 0x9B9E0): CInput::CAM_IsThirdPerson, slot 29. Camera mods answer it too.
            void* input = *reinterpret_cast<void**>(base + rva_input);
            typedef int(__fastcall* ThirdPersonFn)(void*, void*);
            out.third_person = input && (*reinterpret_cast<ThirdPersonFn**>(input))[slot_is_third_person](input, nullptr) ? 1 : 0;
            out.crosshair = *reinterpret_cast<void**>(base + rva_crosshair) ? 1 : 0;
        }
        if (include_ext) {
            out.scoped_zoom = scoped ? 1 : 0;
            out.ironsights_ads = ironsights_active ? 1 : 0;
            out.player_history = *reinterpret_cast<const int*>(pbytes + off_player_history);
            if (out.third_person && *(pbytes + off_player_draw_crosshair) != 0) {
                float tp_pos[3] = {};
                if (engine && game_hud_tp_target(tp_pos)) {
                    void** evt = *reinterpret_cast<void***>(engine);
                    typedef const float* (__fastcall* WorldToScreenFn)(void*, void*);
                    const float* mat = reinterpret_cast<WorldToScreenFn>(evt[slot_world_to_screen])(engine, nullptr);
                    if (mat) {
                        const float w = tp_pos[0] * mat[12] + tp_pos[1] * mat[13] + tp_pos[2] * mat[14] + mat[15];
                        if (w >= 0.001f) {
                            const float sx = (tp_pos[0] * mat[0] + tp_pos[1] * mat[1] + tp_pos[2] * mat[2] + mat[3]) / w;
                            const float sy = (tp_pos[0] * mat[4] + tp_pos[1] * mat[5] + tp_pos[2] * mat[6] + mat[7]) / w;
                            if (std::isfinite(sx) && std::isfinite(sy) &&
                                sx >= -1.0f && sx <= 1.0f && sy >= -1.0f && sy <= 1.0f) {
                                out.tp_crosshair = 1;
                                out.tp_crosshair_x = 0.5f + 0.5f * sx;
                                out.tp_crosshair_y = 0.5f - 0.5f * sy;
                            }
                        }
                    }
                }
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

void barter_hud_engine_restart() {
    verified_client = nullptr; // client.dll is loaded again: check_client looks at the new one
    client_code_ok = false;
    cached_vbarter = nullptr;
    cached_viteminfo = nullptr;
    holster_patched = false;
    holster_patched_mod = nullptr;
    saved_barter_vp = 0;
    saved_info_vp = 0;
    barter_suppressed_now = false;
}

void init_barter_hud(void (*log)(const char*)) {
    log_fn = log;
    hide_barter = false;
    verified_client = nullptr;
    client_code_ok = false;
    cached_vbarter = nullptr;
    cached_viteminfo = nullptr;
    ipanel_iface = nullptr;
    ipanel_set_pos = nullptr;
    saved_barter_vp = 0;
    saved_info_vp = 0;
    barter_suppressed_now = false;
    logged_first_suppress = false;
}

void set_barter_hidden(bool hide) {
    hide_barter = hide;
    HMODULE m = check_client();
    if (m) sync_barter_panel_suppression(m, open_vbarter_mode_raw(m) != BLSE_BARTER_MODE_NONE);
}

bool barter_overlay_active() {
    if (barter_suppressed_now) return true;
    if (!hide_barter) return false;
    HMODULE m = check_client();
    return m && open_vbarter_mode_raw(m) != BLSE_BARTER_MODE_NONE;
}

bool barter_suppresses_inventory_cover() {
    if (!hide_barter) return false;
    HMODULE m = check_client();
    if (!m) return false;
    auto* vb = get_vbarter(m);
    if (!vb) return false;
    __try {
        // When hide_barter is active and solo inventory is NOT open, any "inventory" VGUI panel
        // still tracked by menus.cpp is an opening or closing Shop/Loot VBarterUI and must never
        // make the overlay hide a mod's elements for a frame.
        const bool solo_inv_open = (vb[off_vbarter_open] != 0 && vb[off_vbarter_solo_inv] != 0);
        return !solo_inv_open;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void barter_hud_tick() {
    HMODULE m = check_client();
    if (m) sync_barter_panel_suppression(m, open_vbarter_mode_raw(m) != BLSE_BARTER_MODE_NONE);
}

bool read_barter_state(BLSE_BarterState& out) {
    const std::size_t sz = out.struct_size ? out.struct_size : sizeof(BLSE_BarterState);
    if (sz < sizeof(BLSE_BarterState)) return false;
    // The two item lists are about 96 KB: a HUD asks every frame, so they are only cleared when there is
    // something to put in them (read_barter_state_raw).
    std::memset(&out, 0, offsetof(BLSE_BarterState, merchant_items));
    out.player_count = 0;
    out.struct_size = sz;
    HMODULE m = check_client();
    if (!m) return false;
    return read_barter_state_raw(m, out);
}

bool run_barter_action(int action, int entity_index) {
    if (split_role() == split_world) return false;
    HMODULE m = check_client();
    if (!m) return false;
    if (action == BLSE_BARTER_ACTION_USE) {
        const int bound_key = first_key_bound_to("+use");
        const int use_key = bound_key >= 0 ? bound_key : key_from_name("e");
        return use_key > 0 && press_key(use_key, 2);
    }
    return run_barter_action_raw(m, action, entity_index);
}

bool read_hud_live_state(BLSE_HudLiveState& out) {
    constexpr std::size_t kMinSize = offsetof(BLSE_HudLiveState, status_effect_count);
    constexpr std::size_t kStatusEnd = offsetof(BLSE_HudLiveState, active_disc_count);
    constexpr std::size_t kDiscEnd = offsetof(BLSE_HudLiveState, progress_active);
    constexpr std::size_t kProgEnd = offsetof(BLSE_HudLiveState, use_hl_type);
    constexpr std::size_t kPickupEnd = offsetof(BLSE_HudLiveState, third_person);
    constexpr std::size_t kViewEnd = offsetof(BLSE_HudLiveState, tp_crosshair);
    const std::size_t sz = out.struct_size ? out.struct_size : sizeof(BLSE_HudLiveState);
    if (sz < kMinSize) return false;
    const std::size_t clear_sz = (std::min)(sz, sizeof(BLSE_HudLiveState));
    std::memset(&out, 0, clear_sz);
    out.struct_size = static_cast<std::uint32_t>(sz);
    HMODULE m = check_client();
    if (!m) return false;
    return read_hud_live_state_raw(m, out, sz >= kStatusEnd, sz >= kDiscEnd, sz >= kProgEnd, sz >= kPickupEnd, sz >= kViewEnd, sz >= sizeof(BLSE_HudLiveState));
}

} // namespace blse
