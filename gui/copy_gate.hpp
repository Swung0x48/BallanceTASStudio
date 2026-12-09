// Whether a game copy can play, read from its copy check (bts_retail_copy_check) as `btstudio retail play` reads it, so
// the GUI refuses the same copies before a game starts and tests/test_setup.cpp can check the rule. The game's own
// start looks only at the player, the mod, the mods that also drive the game and FullScreen; Overclock, the BML+
// release, the 2002 DLLs and the game files are this check's.
#pragma once

#include <btstudio/btstudio.h>

#include <cstdint>
#include <string>
#include <vector>

namespace copy_gate {

// A required item that is missing or not usable as it is refuses a run. A required file with another hash does not:
// the game plays with the copy's own files, and the verify against headless shows what they change.
inline bool blocks(const bts_game_item& it) {
    return it.required && it.state != BTS_GAME_ITEM_OK && it.state != BTS_GAME_ITEM_WRONG_HASH;
}

struct Verdict {
    std::vector<std::string> blocking;  // "path: detail" for every item that refuses a run, in the check's order
    // The mod is missing or another build, and its install would be taken: the copy has the BML+ release the mod is
    // made for and no mod that also drives the game (bts_retail_install refuses those).
    bool install_helps = false;
};

inline Verdict read(const bts_game_item* items, int32_t count, const bts_retail_copy_info& info) {
    Verdict v;
    for (int32_t k = 0; k < count; ++k) {
        const bts_game_item& it = items[k];
        if (!blocks(it)) continue;
        const char* what = it.detail && *it.detail ? it.detail : it.state == BTS_GAME_ITEM_MISSING ? "missing" : "not usable";
        v.blocking.push_back(std::string(it.path) + ": " + what);
    }
    v.install_helps = info.mod_state != 1 && info.bml_version && *info.bml_version && info.bml_supported &&
                      !(info.conflicts && *info.conflicts);
    return v;
}

// The install plan (bts_retail_install_plan) says a refusal in a line of its own that begins "Refused" ("Refused: why"
// or "Refused now: the copy's Player.exe runs"): the dialog then holds its Install button back.
inline bool plan_refused(const std::string& plan) { return plan.find("\nRefused") != std::string::npos; }

}  // namespace copy_gate
