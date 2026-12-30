// The engine's accuracy switches ("quirks", docs/engine.md 10): what a run loads besides the level and the ball order.
// Each record has its own values; they travel in LOAD and are part of the key an engine is loaded with.
#pragma once

#include "common.hpp"

#include <span>

namespace bts {

// The settable values of one record; a switch is 0 or 1. The defaults are the engine's default run.
struct Quirks {
    int32_t legacy_edit = 1;
    int32_t reset_precision = 0;
    int32_t orig_random = 0;
    int32_t extra_x87 = 1;
    int32_t default_mat = 1;
    int32_t screen_modes = 18;
    int32_t view_update = 1;
    bool operator==(const Quirks&) const = default;
};

struct QuirkDef {
    bts_quirk_info info;
    int32_t Quirks::*field;  // null for a locked quirk
};

std::span<const QuirkDef> quirk_table();
// The quirk with this id, or null.
const QuirkDef* find_quirk(const std::string& id);
// Throws BTS_E_ARG for an unknown or locked id or a value outside the quirk's range.
const QuirkDef& settable_quirk(const std::string& id, int32_t value);

// LOAD's quirk bits (bts_load_flags) and screen_modes.
uint32_t quirk_load_flags(const Quirks& q);

}  // namespace bts
