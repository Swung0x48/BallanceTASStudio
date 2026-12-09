#pragma once
// The run state machine and the per-frame sequence of docs/retail-design.md section 5: start-up (B1 to B4, M1, M2,
// P1), every frame (F1 to F5), the SR tail (5.4) and the ended state (5.5).

#include "bts_proto.h"
#include "bts_retail.h"
#include "capture.hpp"
#include "channel.hpp"
#include "events.hpp"
#include "record.hpp"
#include "shell.hpp"
#include "vhook.hpp"

#include <chrono>
#include <cstdint>
#include <string>

namespace btsio {

class Player final : public Callbacks, public PreProcessListener {
public:
    explicit Player(Shell &shell) : shell_(shell) {}

    void on_load() override;
    void on_unload() override;
    void on_load_object(const char *filename) override;
    void on_load_script(CKBehavior *script) override;
    void on_process() override;
    void on_post_start_menu() override;
    void on_pre_load_level() override;
    void on_level_finish() override;
    void on_pre_reset_level() override;
    void on_pre_exit_level() override;

    void time_before() override;
    void time_after() override;
    void input_after() override;

private:
    // inert: no Studio environment. refused: no LOAD came, or LOADED ok 0 said why (the LOAD, the shared block, the
    // menu check or a start-up hook's exception); only BYE is awaited. menu: LOAD taken, before the first RUN. started: the autoload ran. armed: OnPreLoadLevel to the next time hook. playing, tail.
    // stopped: a run ended at the input's end, end_frame or a cancel; a RUN continues it. over: FINISH, GAMEOVER or an
    // error ended the level. exiting: BYE, the pipe or the parent is gone.
    enum class State { inert, refused, menu, started, armed, playing, tail, stopped, over, exiting };

    void say(int level, const char *fmt, ...);
    void start();
    void edit_script(CKBehavior *script);
    bool take_load(const std::vector<uint8_t> &msg, std::string &error);
    void loaded(bool ok, const std::string &error);
    void autoload();
    void publish_record();
    bool stop_requested();
    bool wait_for_run();
    void end_run(int32_t reason, const std::string &error_in = {});
    void fail(const std::string &error) { end_run(BTS_END_ERROR, error); }
    void exit_game(const char *why);
    int stop_sounds();
    void set_keys(uint32_t keys);
    double ms_since(std::chrono::steady_clock::time_point t) const;
    template <class F> void guarded(const char *where, F &&f);
    bool paced() const { return (run_.run_flags & BTS_RUN_WAIT_FOR_INPUT) != 0; }
    void after_render(CKRenderContext *rc);
    static void post_sprite(CKRenderContext *rc, void *self) { static_cast<Player *>(self)->after_render(rc); }

    Shell &shell_;
    State state_ = State::inert;
    Pipe pipe_;
    SharedBlock shm_;
    Parent parent_;
    View view_;   // mapped only when the core asked for pictures (BTS_RETAIL_VIEW_SHM)
    CKRenderContext *render_context_ = nullptr;   // where the picture callback is registered
    Lookup lookup_;
    Events events_;
    IvpFields ivp_;
    Followers followers_;

    // LOAD and options
    int level_ = 0;
    bool legacy_edit_ = true, keep_focus_ = false, sound_ = false, bound_read_ = true;
    bool muted_ = false;   // the listener gain was set to 0 (OnLoad): the exit stops every sound
    uint32_t sr_tail_max_ = 32;
    int64_t draw_every_ = 0;       // diagnosis option draw_every=N: also draw and read back every N-th frame
    std::string view_error_;       // a picture block that does not open: answered at LOAD
    std::string physics_sha256_;
    std::string load_error_;   // a start-up failure LOADED reports
    bool load_taken_ = false, loaded_sent_ = false;   // a LOAD was accepted; LOADED went out (ok or not)

    // game objects
    CKDataArray *current_level_ = nullptr, *keyboard_ = nullptr;
    CKBehavior *exit_main_ = nullptr;
    int codes_[6] = {CKKEY_UP, CKKEY_DOWN, CKKEY_LEFT, CKKEY_RIGHT, CKKEY_LSHIFT, CKKEY_SPACE};
    bool menu_seen_ = false, hooks_ = false;

    // the run
    bts_msg_run run_{};
    bool bye_ = false;
    int64_t i_ = 0;                // the input frame being played (the next one between F5 and F1)
    bts_input_frame cur_{};        // frame i's input, read once at F2
    bts_trace_record rec_{};       // record i - 1 between its F5 and the F1 that finishes it
    bool have_record_ = false;
    int64_t records_ = 0;          // records published
    float d_ = 0;                  // GetLastDeltaTime at the last F5 (the SR step of the next F1)
    double game_time_ = 0;
    bool time_ran_ = false, input_ran_ = false, armed_process_ = false, frame_blocked_ = false;
    bool finish_handled_ = false;
    float finish_delta_ = 0;       // the LevelFinish frame's delta, injected in every tail tick
    int64_t finish_index_ = -1;
    int32_t tail_frames_ = 0;
    double sr_at_finish_ = -1;
    // the picture (S6): the frame being drawn between its F5 and its post-sprite callback (or the next F1), and the FPU
    // words read before its render, put back at the next F1
    int64_t draw_frame_ = -1;
    bool fpu_saved_ = false;
    FpuWords fpu_{};
    double draw_started_ms_ = 0;
    std::string picture_error_;    // the first read-back failure (logged at the run's end)
    bts_retail_result result_{};

    // clocks (the mod's own, from OnLoad)
    std::chrono::steady_clock::time_point t0_, t_run_, t_frame0_, t_exit_;
    std::chrono::steady_clock::time_point t_published_;   // the last record published (the core's stall clock)
    uint64_t focus_check_ms_ = 0;
};

}  // namespace btsio
