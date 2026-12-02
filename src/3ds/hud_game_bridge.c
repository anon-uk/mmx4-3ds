// Game-state bridge between MMX4 decomp structs (common.h/obj.h) and the 3DS bottom-screen UI.
#include "common.h"
#include "main/objects.h"
#include "main/player.h"
#include "main/player_common.h"
#include "main/player_weapon.h"
#include "platform_3ds.h"

void mmx4_3ds_bridge_snapshot(Mmx4HudSnapshot* out) {
    if (!out) {
        return;
    }
    out->in_stage = (g_Player.active != 0 && engine_obj.state != 0) ? 1 : 0;
    out->character = (engine_obj.cur_character != 0) ? 1 : 0;
    out->hp = HP_VALUE(g_Player.hp);
    out->max_hp = engine_obj.max_hp > 0 ? engine_obj.max_hp : 32;
    out->lives = engine_obj.player_lives;
    out->current_weapon = (int)(u8)g_Player.weapon;
    out->unlocked_mask = (uint8_t)g_Player.boss_flags;

    out->weapon_energy[0] = 0x30;
    for (int i = 1; i <= 8; i++) {
        int e = g_Player.weapon_energy[i];
        if (e < 0) e = 0;
        if (e > 0x30) e = 0x30;
        out->weapon_energy[i] = e;
    }

    out->has_tank[0] = (engine_obj.collected_upgrades & 0x1000) ? 1 : 0;
    out->has_tank[1] = (engine_obj.collected_upgrades & 0x2000) ? 1 : 0;
    out->has_tank[2] = (engine_obj.collected_upgrades & 0x4000) ? 1 : 0;
    for (int t = 0; t < 3; t++) {
        out->tank_energy[t] = TANK_VALUE(engine_obj.sub_tanks[t]);
    }
    out->title_frames = (const uint8_t*)SP_TITLE_FRAMES;
}

void mmx4_3ds_bridge_equip_weapon(int weapon_id) {
    if (g_Player.active == 0 || engine_obj.state == 0) {
        return;
    }
    // Only X (cur_character == 0) switches equipped special weapons; Zero's techniques are always active.
    if (engine_obj.cur_character != 0 || g_Player.unk2 != 0) {
        return;
    }
    if (weapon_id < 0 || weapon_id > 8) {
        return;
    }
    if (weapon_id > 0 && !(((u8)g_Player.boss_flags >> (weapon_id - 1)) & 1)) {
        return;
    }
    if ((u8)g_Player.weapon == (u8)weapon_id) {
        return;
    }
    g_Player.weapon = (u8)weapon_id;
    player_reset_charge(&g_Player);
    g_Player.stock_charge = 0;
    player_update_shot_types(&g_Player);
    player_equip_weapon(&g_Player);
}

void mmx4_3ds_bridge_use_tank(int tank_idx) {
    if (g_Player.active == 0 || engine_obj.state == 0 || tank_idx < 0 || tank_idx > 2) {
        return;
    }
    int energy = TANK_VALUE(engine_obj.sub_tanks[tank_idx]);
    if (energy <= 0) {
        return;
    }
    if (tank_idx < 2) {
        // Sub Tank (E-Tank): transfer energy into player HP up to max_hp.
        if (!(engine_obj.collected_upgrades & (tank_idx == 0 ? 0x1000 : 0x2000))) {
            return;
        }
        int cur_hp = HP_VALUE(g_Player.hp);
        int max_hp = engine_obj.max_hp > 0 ? engine_obj.max_hp : 32;
        if (cur_hp >= max_hp) {
            return;
        }
        int need = max_hp - cur_hp;
        int take = energy < need ? energy : need;
        g_Player.hp = (s8)(cur_hp + take);
        engine_obj.sub_tanks[tank_idx] = (s8)((energy - take) | (engine_obj.sub_tanks[tank_idx] & 0x80));
    } else {
        // Weapon Tank (W-Tank): refill all unlocked weapons.
        if (!(engine_obj.collected_upgrades & 0x4000)) {
            return;
        }
        int used = 0;
        for (int i = 1; i <= 8 && energy > 0; i++) {
            if (!(((u8)g_Player.boss_flags >> (i - 1)) & 1)) {
                continue;
            }
            if (g_Player.weapon_energy[i] < 0x30) {
                int need = 0x30 - g_Player.weapon_energy[i];
                int give = (energy * 2) < need ? (energy * 2) : need;
                g_Player.weapon_energy[i] = (s8)(g_Player.weapon_energy[i] + give);
                int cost = (give + 1) / 2;
                energy = energy > cost ? (energy - cost) : 0;
                used = 1;
            }
        }
        if (used) {
            engine_obj.sub_tanks[2] = (s8)(energy | (engine_obj.sub_tanks[2] & 0x80));
        }
    }
}
