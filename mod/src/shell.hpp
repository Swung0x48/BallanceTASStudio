#pragma once
// The interface the mod uses to reach BML+ (docs/retail-design.md 3.1). Only shell_imod.cpp includes BML headers, so
// a loader with another API (BML+ 0.4) is one new shell file; everything else is plain CK.

#include "CKAll.h"

#include <functional>

namespace btsio {

class Shell {
public:
    virtual ~Shell() = default;
    virtual CKContext *context() = 0;
    virtual CKTimeManager *time_manager() = 0;
    // The input manager's keyboard state buffer through the original slot (BML+'s block does not empty it).
    virtual unsigned char *keyboard_state() = 0;
    virtual bool keyboard_blocked() = 0;
    virtual void skip_render_next_tick() = 0;
    virtual CKRenderContext *render_context() = 0;
    // A BML tick timer: fn runs in the ModManager PostProcess of the tick `ticks` after this one.
    virtual void add_timer(unsigned ticks, std::function<void()> fn) = 0;
    virtual void exit_game() = 0;
    virtual CKDataArray *array(const char *name) = 0;
    virtual CKGroup *group(const char *name) = 0;
    virtual CK2dEntity *entity_2d(const char *name) = 0;
    virtual CKBehavior *script(const char *name) = 0;
    virtual CKBehavior *find_first_bb(CKBehavior *script, const char *name, bool hierarchically = false,
                                      int inputs = -1, int outputs = -1) = 0;
    virtual void delete_bb(CKBehavior *script, CKBehavior *bb) = 0;
    // level 0 debug, 1 info, 2 warn, 3 error (bts_msg_log); also the copy's ModLoader.log.
    virtual void log(int level, const char *text) = 0;
    virtual float sr_score() = 0;
    virtual int hs_score() = 0;
};

// What the shell forwards: the BML callbacks the player uses.
class Callbacks {
public:
    virtual ~Callbacks() = default;
    virtual void on_load() = 0;
    virtual void on_unload() = 0;
    virtual void on_load_object(const char *filename) = 0;
    virtual void on_load_script(CKBehavior *script) = 0;
    virtual void on_process() = 0;
    virtual void on_post_start_menu() = 0;
    virtual void on_pre_load_level() = 0;
    virtual void on_level_finish() = 0;
    virtual void on_pre_reset_level() = 0;
    virtual void on_pre_exit_level() = 0;
};

// Made by the shell at BMLEntry (player.cpp).
Callbacks *make_player(Shell &shell);

}  // namespace btsio
