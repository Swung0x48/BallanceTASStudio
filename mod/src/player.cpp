// The run state machine (player.hpp). Section and step names (B1, M1, F1, ...) are docs/retail-design.md's.
//
// Ported in substance from Ballrain BallrainIO/src/BallrainIO.cpp and Agent.cpp (commit 62cc8b1): the legacy edit
// (OnLoadScript), the objects of OnLoadObject, the autoload (ScheduleAutoLoad), the key bindings
// (AcquireKeyBindings), SetKeyboardState, ResetKeyboardState, the physics clock reset in the frame-0 tick, the SR
// tail (AgentPreTime, AgentPreInput, AgentProcess) and the physics_RT.dll check (VerifyPhysicsDll, Sha256File). The
// run loop's stop rules and DONE are engine/host/studio_host.cpp's run and run_ipc (Studio commit 3542403).
#include "player.hpp"
#include "ivp2002_read.hpp"
#include "record.hpp"
#include "version.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>

namespace btsio {
namespace {
constexpr int kLoadWaitMs = 30000;
constexpr int kExitSilenceMs = 250;   // the wait between silencing the game and closing it

std::string env(const char *name) {
    const char *v = std::getenv(name);
    return v ? v : "";
}

// bts_end_reason in the log's words.
const char *end_reason_text(int32_t reason) {
    switch (reason) {
        case BTS_END_INPUT: return "the input ran out";
        case BTS_END_FINISH: return "level finished";
        case BTS_END_GAMEOVER: return "game over";
        case BTS_END_END_FRAME: return "end frame reached";
        case BTS_END_CANCELLED: return "cancelled";
        case BTS_END_ERROR: return "error";
        default: return "unknown reason";
    }
}

// Ballrain BallrainIO.cpp Sha256File.
bool sha256_file(const wchar_t *path, std::string &hex) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
              BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    std::vector<char> buf(1 << 16);
    while (ok && file) {
        file.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const auto n = static_cast<ULONG>(file.gcount());
        if (n > 0) ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(buf.data()), n, 0) == 0;
    }
    unsigned char digest[32] = {};
    ok = ok && file.eof() && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return false;
    static const char digits[] = "0123456789abcdef";
    hex.clear();
    for (unsigned char b : digest) {
        hex += digits[b >> 4];
        hex += digits[b & 15];
    }
    return true;
}

// <game>/BuildingBlocks/physics_RT.dll beside the player's Bin folder (the player's own path, not the working
// directory, so a wrong start directory cannot point it at another file).
std::wstring physics_file() {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path = exe;
    path.resize(path.find_last_of(L"\\/") + 1);
    return path + L"..\\BuildingBlocks\\physics_RT.dll";
}

uint32_t bits_of(float f) {
    uint32_t b;
    std::memcpy(&b, &f, sizeof(b));
    return b;
}
}  // namespace

Callbacks *make_player(Shell &shell) { return new Player(shell); }

// ------------------------------------------------------------------------------------------------- helpers

void Player::say(int level, const char *fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    shell_.log(level, text);
    if (!pipe_.open()) return;
    const std::string line = std::string("BTStudioIO: ") + text;
    std::vector<uint8_t> m(sizeof(bts_msg_log) + line.size());
    const bts_msg_log l{level, static_cast<uint32_t>(line.size())};
    std::memcpy(m.data(), &l, sizeof(l));
    std::memcpy(m.data() + sizeof(l), line.data(), line.size());
    pipe_.send(BTS_MSG_LOG, m.data(), static_cast<uint32_t>(m.size()));
}

double Player::ms_since(std::chrono::steady_clock::time_point t) const {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

// An exception in a hook stops at the hook boundary (5.5): in a run it ends the run with its text; after LOAD and
// before LOADED it is the refusal LOADED reports, so the game never starts a level on a half-done start-up.
// Elsewhere it is logged only.
template <class F> void Player::guarded(const char *where, F &&f) {
    std::string what;
    try {
        f();
        return;
    } catch (const std::exception &e) {
        what = e.what();
    } catch (...) {
        what = "unknown exception";
    }
    const std::string text = std::string(where) + ": " + what;
    if (state_ == State::playing || state_ == State::tail || state_ == State::armed) fail(text);
    else if (load_taken_ && !loaded_sent_ && state_ != State::exiting) loaded(false, text);
    else say(3, "%s", text.c_str());
}

void Player::exit_game(const char *why) {
    if (state_ == State::exiting) return;
    const int stopped = stop_sounds();
    say(1, "exit: %s%s", why, stopped > 0 ? ("; " + std::to_string(stopped) + " sounds stopped").c_str() : "");
    // What the game had already handed to Windows plays out at volume 0 meanwhile (measured: silent within 0.15 s).
    if (muted_) Sleep(kExitSilenceMs);
    state_ = State::exiting;
    t_exit_ = std::chrono::steady_clock::now();
    shell_.exit_game();
}

// The listener gain of 0 is the game's audio session volume (the Windows session meter shows it at 0 during a run),
// and the game puts that volume back to full as it closes, while its sounds still play: a short burst at every exit.
// So a muted game silences itself at its exit, and again in each frame it runs before it closes (a script may start a
// sound). Stopping every sound is not enough: the sound manager also plays copies of a sound (two hits of one sound
// at once) that belong to no CKWaveSound, and a decaying tail of them still showed on the meter 1.7 s later. Pausing
// the manager, as a paused context does, stops those too. Returns the number of CKWaveSounds that were playing.
int Player::stop_sounds() {
    CKContext *ctx = shell_.context();
    if (!muted_ || !ctx) return 0;
    int stopped = 0;
    const XObjectPointerArray &sounds = ctx->GetObjectListByType(CKCID_WAVESOUND, TRUE);
    for (CKObject *const *it = sounds.Begin(); it != sounds.End(); ++it) {
        auto *sound = static_cast<CKWaveSound *>(*it);
        if (!sound->IsPlaying()) continue;
        sound->Stop();
        ++stopped;
    }
    if (auto *sm = static_cast<CKSoundManager *>(ctx->GetManagerByGuid(SOUND_MANAGER_GUID))) sm->OnCKPause();
    return stopped;
}

// BallrainIO SetKeyboardState with the other 247 entries zeroed (design 10), into the original state buffer.
void Player::set_keys(uint32_t keys) {
    unsigned char *buf = shell_.keyboard_state();
    if (!buf) return;
    std::memset(buf, 0, 256);
    for (int k = 0; k < 6; ++k) buf[codes_[k] & 0xFF] = (keys >> k) & 1u;
    buf[CKKEY_Q] = (keys >> 6) & 1u;
    buf[CKKEY_ESCAPE] = (keys >> 7) & 1u;
    buf[CKKEY_RETURN] = (keys >> 8) & 1u;
}

// ------------------------------------------------------------------------------------------------- start-up

void Player::on_load() { guarded("OnLoad", [&] { start(); }); }

// B1. Without BTS_RETAIL_PIPE nothing is installed, edited or written: one log line.
void Player::start() {
    const std::string pipe = env(BTS_RETAIL_ENV_PIPE);
    if (pipe.empty()) {
        shell_.log(1, "BTStudioIO " BTS_MOD_VERSION " " BTS_MOD_BUILD_ID ": inert (no " BTS_RETAIL_ENV_PIPE ")");
        return;
    }
    t0_ = std::chrono::steady_clock::now();
    for (std::string opts = env(BTS_RETAIL_ENV_OPTIONS) + ","; !opts.empty();) {
        const std::string word = opts.substr(0, opts.find(','));
        opts.erase(0, word.size() + 1);
        keep_focus_ |= word == BTS_RETAIL_OPT_KEEP_FOCUS;
        sound_ |= word == BTS_RETAIL_OPT_SOUND;
        bound_read_ &= word != BTS_RETAIL_OPT_NO_BOUND_READ;
        // Diagnosis (docs/retail.md, "Live playback and pictures"): the game also draws and reads back every N-th
        // frame, to show that drawing leaves the records as they are. No macro in bts_retail.h: the core and the mod
        // name it here and in core/src/retail.cpp.
        if (word.rfind("draw_every=", 0) == 0) draw_every_ = std::strtoll(word.c_str() + 11, nullptr, 10);
    }
    std::string error;
    if (!pipe_.connect(pipe, error)) {
        shell_.log(3, ("BTStudioIO: " + error + ": inert").c_str());
        return;
    }
    state_ = State::refused;   // until LOAD is taken
    // Muted from here, before the LOAD is known: a game that refuses it still reaches its menu, whose music would play
    // until BYE. Design 5.1: the listener gain has no effect on the game (the gates' records show none).
    if (!sound_)
        if (auto *sm = static_cast<CKSoundManager *>(shell_.context()->GetManagerByGuid(SOUND_MANAGER_GUID))) {
            CKListenerSettings s;
            s.m_GlobalGain = 0;
            sm->UpdateListenerSettings(CK_LISTENERSETTINGS_GAIN, s, TRUE);
            muted_ = true;
        }
    std::string shm_error;     // answered at LOAD: the core then gets the reason instead of a load timeout
    const bool shm_ok = shm_.open(env(BTS_RETAIL_ENV_SHM), shm_error);
    if (const unsigned long pid = std::strtoul(env(BTS_RETAIL_ENV_PARENT_PID).c_str(), nullptr, 10))
        if (!parent_.open(static_cast<uint32_t>(pid))) say(2, "cannot watch the parent process %lu", pid);
    if (!sha256_file(physics_file().c_str(), physics_sha256_)) physics_sha256_.clear();
    // Pictures only when the core made a view block; without one nothing is mapped, registered or allocated for them.
    if (const std::string view = env(BTS_RETAIL_ENV_VIEW_SHM); !view.empty()) view_.open(view, view_error_);

    bts_msg_hello hello{};
    hello.proto_version = BTS_PROTO_VERSION;
    hello.engine_flags = BTS_ENGINE_RETAIL | BTS_ENGINE_PHYS2002;
    hello.pointer_bits = 32;
    std::snprintf(hello.build, sizeof(hello.build), "BTStudioIO %s %s; BML+ SDK %s", BTS_MOD_VERSION, BTS_MOD_BUILD_ID,
                  BTS_BML_SDK_VERSION);
    std::snprintf(hello.physics_sha256, sizeof(hello.physics_sha256), "%s", physics_sha256_.c_str());
    pipe_.send(BTS_MSG_HELLO, &hello, sizeof(hello));
    result_.ms_to_hello = ms_since(t0_);
    if (!shm_ok) say(3, "%s", shm_error.c_str());   // logged now in case no LOAD comes

    // The LOAD comes before any script loads, so the legacy edit is known at OnLoadScript.
    for (;;) {
        if (parent_.gone()) {
            exit_game("the Studio's process is gone before LOAD");
            return;
        }
        if (ms_since(t0_) > kLoadWaitMs) {
            say(3, "no LOAD within %d s", kLoadWaitMs / 1000);
            return;
        }
        uint32_t type = 0;
        std::vector<uint8_t> msg;
        const int got = pipe_.receive(type, msg, false);
        if (got < 0) {
            exit_game("the pipe closed before LOAD");
            return;
        }
        if (got == 0) {
            Sleep(1);
            continue;
        }
        if (type == BTS_MSG_BYE) {
            exit_game("BYE before LOAD");
            return;
        }
        if (type != BTS_MSG_LOAD) {
            say(2, "message %u before LOAD ignored", type);
            continue;
        }
        if (!shm_ok) {
            loaded(false, shm_error);
            return;
        }
        if (!view_error_.empty()) {
            loaded(false, view_error_);
            return;
        }
        if (!take_load(msg, error)) {
            loaded(false, error);
            return;
        }
        load_taken_ = true;
        break;
    }

    CKContext *ctx = shell_.context();
    lookup_.set_context(ctx);
    CKTimeManager *tm = shell_.time_manager();
    tm->ChangeLimitOptions(CK_FRAMERATE_FREE);   // speed only: the injected delta wins over the real one
    std::string info;
    if (!install_preprocess_hooks(tm, ctx->GetManagerByGuid(INPUT_MANAGER_GUID), this, info, error)) {
        loaded(false, "PreProcess hooks: " + error);
        return;
    }
    hooks_ = true;
    say(1, "level %d, legacy edit %s, SR tail %u, bound read %s, sound %s, pictures %s; hooks: %s", level_,
        legacy_edit_ ? "on" : "off", sr_tail_max_, bound_read_ ? "on" : "off", sound_ ? "on" : "muted",
        !view_.mapped() ? "none" : draw_every_ > 0 ? ("targets and every " + std::to_string(draw_every_)).c_str() : "targets",
        info.c_str());
    state_ = State::menu;
    if (!keep_focus_) {
        const std::string line = return_foreground();
        if (!line.empty()) say(1, "%s (OnLoad)", line.c_str());
    }
}

// Table 4.3: the fields retail can honour; everything else must say "the game's own".
bool Player::take_load(const std::vector<uint8_t> &msg, std::string &error) {
    if (msg.size() < sizeof(bts_msg_load)) {
        error = "short LOAD: " + std::to_string(msg.size()) + " bytes, want " + std::to_string(sizeof(bts_msg_load));
        return false;
    }
    bts_msg_load l;
    std::memcpy(&l, msg.data(), sizeof(l));
    const uint32_t f = l.load_flags;
    if (l.level < 1 || l.level > 13) error = "level " + std::to_string(l.level) + " is not 1..13";
    else if (f & ~BTS_LOAD_KNOWN_FLAGS) error = "unknown load flags " + std::to_string(f);
    else if (l.boot_ticks >= 0 || l.offset_ticks >= 0 || l.reset_frame >= 0 || l.movement_check >= 0)
        error = "retail has no boot ticks, offset ticks, reset frame or movement check to set (they must be negative)";
    else if (l.seed) error = "retail keeps the game's IVP seed (seed must be 0)";
    else if (f & BTS_LOAD_RESET_PRECISION) error = "retail does not reset the x87 precision";
    else if (!(f & BTS_LOAD_ORIG_RANDOM)) error = "retail runs its own Random blocks (ORIG_RANDOM must be on)";
    else if (!(f & BTS_LOAD_EXTRA_X87)) error = "retail's TT_Gravity_RT is the x87 code (EXTRA_X87 must be on)";
    else if (f & BTS_LOAD_EXPORT_LEVEL) error = "retail sends no level blob (EXPORT_LEVEL)";
    else if (l.screen_modes >= 0) error = "retail lists the driver's screen modes (screen_modes must be negative)";
    else if (strnlen(l.ball_order, sizeof(l.ball_order))) error = "retail keeps its own ball order (ball_order must be empty)";
    if (!error.empty()) return false;
    level_ = l.level;
    legacy_edit_ = (f & BTS_LOAD_LEGACY_EDIT) != 0;
    sr_tail_max_ = l.sr_tail_max ? l.sr_tail_max : 32;
    events_.set_level(level_);
    if (!(f & BTS_LOAD_DEFAULT_MAT)) say(1, "DEFAULT_MAT off is ignored: the retail game does what it does");
    return true;
}

void Player::loaded(bool ok, const std::string &error) {
    bts_msg_loaded reply{};
    reply.ok = ok ? 1 : 0;
    std::snprintf(reply.error, sizeof(reply.error), "%s", error.c_str());
    if (!ok) {
        say(3, "not loaded: %s", error.c_str());
        state_ = State::refused;
    }
    loaded_sent_ = true;
    pipe_.send(BTS_MSG_LOADED, &reply, sizeof(reply));
}

// B2: BallrainIO OnLoadScript (legacy branch) and the ActiveBall local.
void Player::on_load_script(CKBehavior *script) {
    if (state_ == State::inert || state_ == State::refused || !script || !script->GetName()) return;
    guarded("OnLoadScript", [&] { edit_script(script); });
}

void Player::edit_script(CKBehavior *script) {
    const char *name = script->GetName();
    if (legacy_edit_ && (!std::strcmp(name, "Ball_Explosion_Wood") || !std::strcmp(name, "Ball_Explosion_Paper") ||
                         !std::strcmp(name, "Ball_Explosion_Stone"))) {
        if (CKBehavior *beh = shell_.find_first_bb(script, "Set Position")) {
            shell_.delete_bb(script, beh);
            say(1, "legacy edit: %s's first Set Position deleted", name);
        } else {
            say(3, "%s: no Set Position building block", name);
        }
    }
    if (!std::strcmp(name, "Gameplay_Ingame"))
        for (int i = 0; i < script->GetLocalParameterCount(); ++i) {
            CKParameter *p = script->GetLocalParameter(i);
            if (p && p->GetName() && !std::strcmp(p->GetName(), "ActiveBall")) {
                events_.set_active_ball_param(p);
                break;
            }
        }
}

// B3: BallrainIO OnLoadObject.
void Player::on_load_object(const char *filename) {
    if (state_ == State::inert || state_ == State::refused || !filename) return;
    guarded("OnLoadObject", [&] {
        if (!std::strcmp(filename, "3D Entities\\Gameplay.nmo")) current_level_ = shell_.array("CurrentLevel");
        if (!std::strcmp(filename, "3D Entities\\Menu.nmo")) {
            keyboard_ = shell_.array("Keyboard");
            exit_main_ = shell_.find_first_bb(shell_.script("Menu_Main"), "Exit", false, 1, 0);
        }
    });
}

// B4: the loaded DLL, the bounded read, the event blocks; the autoload two ticks later (BallrainIO ScheduleAutoLoad).
void Player::on_post_start_menu() {
    if (state_ != State::menu || menu_seen_) return;
    menu_seen_ = true;
    guarded("OnPostStartMenu", [&] {
        HMODULE dll = GetModuleHandleA("physics_RT.dll");
        wchar_t path[MAX_PATH] = {};
        std::string loaded_hash;
        if (!dll || !GetModuleFileNameW(dll, path, MAX_PATH) || !sha256_file(path, loaded_hash))
            load_error_ = "physics_RT.dll is not loaded or cannot be hashed";
        else if (loaded_hash != physics_sha256_)
            load_error_ = "the loaded physics_RT.dll is not the copy's BuildingBlocks/physics_RT.dll";
        else if (loaded_hash != ivp2002_read::kPhys2002Sha256)
            load_error_ = "physics_RT.dll is not the 2002 DLL (sha256 " + loaded_hash.substr(0, 8) + "...)";
        std::string error;
        if (load_error_.empty() && bound_read_ && !apply_bound_read(ivp2002_read::module_base(), error))
            load_error_ = error;
        if (load_error_.empty() && !events_.find_blocks(lookup_, error)) load_error_ = error;
        if (load_error_.empty()) say(1, "menu: physics_RT.dll is the 2002 DLL, bound read %s, event blocks found",
                                     bound_read_ ? "applied" : "off");
    });
    shell_.add_timer(2, [this] { guarded("autoload", [&] { autoload(); }); });
}

// M1: LOADED, then the first RUN, then BallrainIO's autoload, in the same timer tick.
void Player::autoload() {
    if (state_ != State::menu) return;
    if (load_error_.empty() && !current_level_) load_error_ = "the CurrentLevel array was not found";
    if (load_error_.empty() && !keyboard_) load_error_ = "the Keyboard array was not found";
    if (load_error_.empty() && !exit_main_) load_error_ = "the Menu_Main \"Exit\" block was not found";
    if (load_error_.empty() && !shell_.entity_2d("M_BlackScreen")) load_error_ = "M_BlackScreen was not found";
    // The picture's read-back buffer and callback, before the level loads: nothing is allocated while it plays.
    if (load_error_.empty() && view_.mapped()) {
        std::string error;
        if (!view_.prepare(shell_.render_context(), error)) load_error_ = error;
        else {
            render_context_ = shell_.render_context();
            render_context_->AddPostSpriteRenderCallBack(&Player::post_sprite, this, FALSE);
        }
    }
    if (!load_error_.empty()) {
        loaded(false, load_error_);
        return;
    }
    loaded(true, "");
    result_.ms_to_loaded = ms_since(t0_);
    const auto wait0 = std::chrono::steady_clock::now();
    if (!wait_for_run()) return;
    result_.menu_wait_ms = static_cast<uint32_t>(ms_since(wait0));
    t_run_ = std::chrono::steady_clock::now();

    CKContext *ctx = shell_.context();
    current_level_->SetElementValue(0, 0, &level_);
    CKMessageManager *mm = ctx->GetMessageManager();
    mm->SendMessageSingle(mm->AddMessageType(const_cast<CKSTRING>("Load Level")), ctx->GetCurrentLevel());
    mm->SendMessageSingle(mm->AddMessageType(const_cast<CKSTRING>("Menu_Load")), shell_.group("All_Sound"));
    shell_.entity_2d("M_BlackScreen")->Show(CKHIDE);
    exit_main_->ActivateInput(0);
    exit_main_->Activate();
    state_ = State::started;
}

// M2 (mid-tick P, before frame 0): armed, the key bindings (BallrainIO AcquireKeyBindings). Nothing else.
void Player::on_pre_load_level() {
    if (state_ != State::started) return;
    guarded("OnPreLoadLevel", [&] {
        for (int k = 0; k < 6; ++k) {
            int code = 0;
            if (keyboard_ && keyboard_->GetElementValue(0, k, &code) && code) codes_[k] = code;
        }
        state_ = State::armed;
        armed_process_ = false;
    });
}

// ------------------------------------------------------------------------------------------------- the run

// Between frames and while waiting: the block's cancel, a CANCEL or BYE on the pipe, the parent (Host's stop()).
// Any other message (a RUN sent before this run's DONE, for one) is dropped, as the host's run loop drops it, with a
// log line the host does not write.
bool Player::stop_requested() {
    if (shm_.cancelled(run_.run_id)) return true;
    if (parent_.gone()) {
        bye_ = true;
        return true;
    }
    uint32_t type = 0;
    std::vector<uint8_t> msg;
    const int got = pipe_.receive(type, msg, false);
    if (got < 0 || type == BTS_MSG_BYE) bye_ = true;
    bts_msg_cancel c{};
    if (got > 0 && type == BTS_MSG_CANCEL && msg.size() >= sizeof(c)) std::memcpy(&c, msg.data(), sizeof(c));
    else if (got > 0 && type != BTS_MSG_BYE) say(2, "message %u during a run ignored", type);
    return bye_ || (got > 0 && type == BTS_MSG_CANCEL && c.run_id == run_.run_id);
}

// The waits of M1 and 5.5: blocks the game thread until a RUN that may play (true) or BYE, a closed pipe or a gone
// parent (false, the game exits). A RUN after the level ended is answered with DONE ERROR and the wait goes on. After
// a paced run (S6) the wait delivers the messages sent to the game every 100 ms, as the paced input wait does: the
// Studio may hold a game here for as long as the user looks at its last frame, and a thread that never pumps blocks
// other programs' broadcasts. A batch run's wait (and M1's, before any run) never peeks, as in the references.
bool Player::wait_for_run() {
    uint64_t peek_ms = GetTickCount64();
    for (;;) {
        if (parent_.gone()) {
            exit_game("the Studio's process is gone");
            return false;
        }
        uint32_t type = 0;
        std::vector<uint8_t> msg;
        const int got = pipe_.receive(type, msg, false);
        if (got < 0) {
            exit_game("the pipe closed");
            return false;
        }
        if (got == 0) {
            if (paced() && GetTickCount64() - peek_ms >= 100) {
                MSG m;
                PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);
                peek_ms = GetTickCount64();
            }
            Sleep(1);
            continue;
        }
        if (type == BTS_MSG_BYE) {
            exit_game("BYE");
            return false;
        }
        if (type == BTS_MSG_CANCEL) continue;   // outside a run: nothing to stop
        if (type != BTS_MSG_RUN) {
            say(2, "message %u ignored while waiting for RUN", type);
            continue;
        }
        bts_msg_run req{};
        const char *refuse = nullptr;
        if (msg.size() < sizeof(req)) refuse = "short RUN";
        else std::memcpy(&req, msg.data(), sizeof(req));
        if (!refuse && state_ == State::over) refuse = "the level has ended";
        if (refuse) {
            bts_msg_done d{};
            d.run_id = req.run_id;
            d.end_reason = BTS_END_ERROR;
            d.frames_played = records_;
            d.finish_frame = events_.finish_frame();
            d.sr_ms = events_.sr();
            d.trace_hash = events_.hash();
            std::snprintf(d.error, sizeof(d.error), "%s", refuse);
            pipe_.send(BTS_MSG_DONE, &d, sizeof(d));
            continue;
        }
        run_ = req;
        bye_ = false;
        if (state_ == State::stopped) state_ = State::playing;
        return true;
    }
}

// RESULT, then DONE (4.2). FINISH, GAMEOVER and ERROR end the level; the others leave it to a later RUN.
void Player::end_run(int32_t reason, const std::string &error_in) {
    if (state_ != State::playing && state_ != State::tail && state_ != State::armed) return;
    // The events of the tail ticks (and of a frame that ended in an error) are not in a published record's flush.
    std::string error = error_in;
    if (!shm_.flush(events_.bytes()) && reason != BTS_END_ERROR) {
        reason = BTS_END_ERROR;
        error = "the event area is full";
    }
    result_.version = BTS_RETAIL_VERSION;
    result_.run_id = run_.run_id;
    result_.sr_tail_frames = tail_frames_;
    result_.level_finished = events_.finished() ? 1 : 0;
    result_.sr_at_finish = sr_at_finish_;
    result_.bml_sr_ms = shell_.sr_score();
    // The game's own HS at the end (the end of the SR tail after a LevelFinish). Plain reads, no wait: DONE follows at
    // once, well inside the core's stall timeout, which runs from the last record published.
    const auto t_hs = std::chrono::steady_clock::now();
    const HsReadout hs = read_hs(lookup_, followers_, level_);
    const double hs_ms = ms_since(t_hs);
    result_.points = hs.points;
    result_.lives = hs.lives;
    result_.life_bonus = hs.life_bonus;
    result_.level_bonus = hs.level_bonus;
    result_.followers = hs.followers;
    result_.hs = hs.hs;
    result_.bml_hs = shell_.hs_score();
    result_.ms_load = t_frame0_ > t_run_ ? std::chrono::duration<double, std::milli>(t_frame0_ - t_run_).count() : 0;
    result_.ms_run = t_frame0_ > t0_ ? ms_since(t_frame0_) : 0;
    if (view_.mapped())
        say(picture_error_.empty() ? 1 : 3, "pictures: %u frames drawn, %u FPU restores%s%s", result_.frames_drawn,
            result_.fpu_restores, picture_error_.empty() ? "" : "; ", picture_error_.c_str());
    pipe_.send(BTS_MSG_RETAIL_RESULT, &result_, sizeof(result_));

    bts_msg_done d{};
    d.run_id = run_.run_id;
    d.end_reason = reason;
    d.frames_played = records_;
    d.finish_frame = events_.finish_frame();
    d.sr_ms = events_.sr();
    d.trace_hash = events_.hash();
    std::snprintf(d.error, sizeof(d.error), "%s", error.c_str());
    pipe_.send(BTS_MSG_DONE, &d, sizeof(d));
    say(reason == BTS_END_ERROR ? 3 : 1, "run %u ended (%s) after %lld records, finish %lld, SR %.17g%s%s",
        run_.run_id, end_reason_text(reason), static_cast<long long>(records_),
        static_cast<long long>(d.finish_frame), d.sr_ms, error.empty() ? "" : ": ", error.c_str());
    say(1, "HS %d: points %d, lives %d, life bonus %d, level bonus %d, %d small balls flying (read in %.2f ms); DONE "
        "%.1f ms after the last record", hs.hs, hs.points, hs.lives, hs.life_bonus, hs.level_bonus, hs.followers, hs_ms,
        records_ > 0 ? ms_since(t_published_) : 0.0);
    const bool level_over = reason == BTS_END_FINISH || reason == BTS_END_GAMEOVER || reason == BTS_END_ERROR;
    state_ = level_over ? State::over : State::stopped;
    if (bye_) exit_game("BYE during the run");
}

// F1 steps 1 to 7 for record i - 1, then the stop rules on it (Host's run loop).
void Player::publish_record() {
    events_.finish(rec_, d_);
    have_record_ = false;
    if (!shm_.write(rec_) || !shm_.flush(events_.bytes())) {
        fail("the trace or event area is full");
        return;
    }
    records_ = rec_.frame + 1;
    t_published_ = std::chrono::steady_clock::now();
    if (events_.finished() && !finish_handled_) {
        finish_handled_ = true;
        if (run_.run_flags & BTS_RUN_STOP_AT_FINISH) {
            finish_index_ = rec_.frame;
            finish_delta_ = rec_.delta_ms;
            sr_at_finish_ = events_.sr();
            tail_frames_ = 0;
            if (!events_.sr_running()) end_run(BTS_END_FINISH);
            else state_ = State::tail;
            return;
        }
    }
    if ((run_.run_flags & BTS_RUN_STOP_AT_GAMEOVER) && events_.game_over()) end_run(BTS_END_GAMEOVER);
    else if (run_.end_frame >= 0 && i_ >= run_.end_frame) end_run(BTS_END_END_FRAME);
    else if (stop_requested()) end_run(BTS_END_CANCELLED);
}

// F1: the time manager's PreProcess, before the original.
void Player::time_before() {
    guarded("time hook", [&] {
        // F1 begins with the words a drawn frame's render may have changed (before the record and the SR sum).
        if (fpu_saved_) {
            fpu_saved_ = false;
            if (fpu_restore(fpu_)) ++result_.fpu_restores;
        }
        if (draw_frame_ >= 0) {   // the render did not reach the post-sprite callback: no picture of that frame
            if (picture_error_.empty()) picture_error_ = "the game did not draw frame " + std::to_string(draw_frame_);
            view_.fail(picture_error_);
            view_.set_frame(draw_frame_);
            draw_frame_ = -1;
        }
        if (state_ != State::armed && state_ != State::playing && state_ != State::tail && state_ != State::stopped &&
            state_ != State::over)
            return;
        CKTimeManager *tm = shell_.time_manager();
        if ((tm->GetLimitOptions() & CK_FRAMERATE_MASK) != CK_FRAMERATE_FREE) tm->ChangeLimitOptions(CK_FRAMERATE_FREE);
        if (state_ == State::armed) {   // step 0: the baseline; frame 0 starts
            events_.baseline();
            ivp_.baseline(shell_.context());
            events_.set_event_frame(0);
            state_ = State::playing;
            i_ = 0;
            t_frame0_ = std::chrono::steady_clock::now();
            return;
        }
        if (state_ == State::playing && have_record_) publish_record();
        else if (state_ == State::tail && time_ran_) {   // the previous tick was a tail tick (5.4)
            events_.set_event_frame(finish_index_ + 1 + tail_frames_);
            events_.tail(d_);
            ++tail_frames_;
            time_ran_ = input_ran_ = false;
            if (!events_.sr_running() || tail_frames_ >= static_cast<int32_t>(sr_tail_max_)) end_run(BTS_END_FINISH);
        }
        // 5.5: an ended run holds the game here, frozen on its last frame, until a RUN that may continue or BYE.
        if (state_ == State::stopped || state_ == State::over) wait_for_run();
    });
}

// F2: after the original. Frame i's input, read once; its delta replaces the real one.
void Player::time_after() {
    guarded("time hook", [&] {
        if (state_ == State::tail) {
            time_ran_ = true;
            shell_.time_manager()->SetLastDeltaTime(finish_delta_);
            return;
        }
        if (state_ != State::playing) return;
        if (time_ran_ && !input_ran_) {
            fail("the time-manager PreProcess hook ran twice in one tick");
            return;
        }
        time_ran_ = true;
        uint64_t peek_ms = GetTickCount64();
        for (;;) {
            if (run_.end_frame >= 0 && i_ >= run_.end_frame) {   // a RUN that continues at or past its end_frame
                end_run(BTS_END_END_FRAME);
                if (!wait_for_run()) return;
                continue;
            }
            const int got = shm_.read(i_, cur_);
            if (got > 0) break;
            if (got == 0 && !(run_.run_flags & BTS_RUN_WAIT_FOR_INPUT)) {
                end_run(BTS_END_INPUT);
                if (!wait_for_run()) return;
                continue;
            }
            if (stop_requested()) {   // also a page under rewrite: a stop is checked before asking again
                end_run(BTS_END_CANCELLED);
                if (!wait_for_run()) return;
                continue;
            }
            if (GetTickCount64() - peek_ms >= 100) {   // a paced wait delivers sent messages (design 2, "Waits")
                MSG m;
                PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);
                peek_ms = GetTickCount64();
            }
            Sleep(1);
        }
        shell_.time_manager()->SetLastDeltaTime(cur_.delta_ms);
    });
}

// F3: after the input manager's PreProcess: frame i's keys from the copy F2 took.
void Player::input_after() {
    guarded("input hook", [&] {
        if (state_ == State::tail) {
            set_keys(0);
            input_ran_ = true;
            return;
        }
        if (state_ != State::playing) return;
        if (!time_ran_) {
            fail("input before time: the input-manager PreProcess hook ran before the time-manager one");
            return;
        }
        if (input_ran_) {
            fail("the input-manager PreProcess hook ran twice in one tick");
            return;
        }
        set_keys(cur_.keys);
        frame_blocked_ = shell_.keyboard_blocked();
        input_ran_ = true;
    });
}

// F4 (inside the LevelFinish frame): BallrainIO Stop's ResetKeyboardState, Enter untouched.
void Player::on_level_finish() {
    if (state_ != State::playing) return;
    guarded("OnLevelFinish", [&] {
        if (unsigned char *buf = shell_.keyboard_state()) {
            for (int k = 0; k < 6; ++k) buf[codes_[k] & 0xFF] = KS_IDLE;
            buf[CKKEY_Q] = KS_IDLE;
            buf[CKKEY_ESCAPE] = KS_IDLE;
        }
    });
}

void Player::on_pre_reset_level() {
    if (state_ == State::playing || state_ == State::tail)
        guarded("OnPreResetLevel", [&] { fail("the level was reset"); });
}

void Player::on_pre_exit_level() {
    if (state_ == State::playing || state_ == State::tail)
        guarded("OnPreExitLevel", [&] { fail("the level was exited"); });
}

// F5 and P1: ModManager::PostProcess, after the physics and the BML timers.
void Player::on_process() {
    if (state_ == State::inert) return;
    if (!keep_focus_ && state_ != State::exiting && GetTickCount64() - focus_check_ms_ >= 100) {
        focus_check_ms_ = GetTickCount64();
        const std::string line = return_foreground();
        if (!line.empty()) say(1, "%s", line.c_str());
    }
    if (state_ == State::exiting) {   // 5.5: ExitGame did not end the process in 2 s
        if (ms_since(t_exit_) > 2000) TerminateProcess(GetCurrentProcess(), 0);
        if (const int stopped = stop_sounds()) say(1, "exit: %d sounds stopped", stopped);
        return;
    }
    if (state_ == State::refused) {   // inert until BYE
        uint32_t type = 0;
        std::vector<uint8_t> msg;
        const int got = pipe_.receive(type, msg, false);
        if (got < 0 || (got > 0 && type == BTS_MSG_BYE) || parent_.gone()) exit_game("refused, then BYE");
        return;
    }
    guarded("OnProcess", [&] {
        if (state_ == State::armed) {   // P1: the PreLoadLevel tick
            if (armed_process_) fail("the time-manager PreProcess hook was not called");
            armed_process_ = true;
            shell_.skip_render_next_tick();
            return;
        }
        if (state_ == State::tail) {
            if (!time_ran_ || !input_ran_)
                fail(!time_ran_ ? "the time-manager PreProcess hook was not called in a tail tick"
                                : "the input-manager PreProcess hook was not called in a tail tick");
            d_ = shell_.time_manager()->GetLastDeltaTime();
            shell_.skip_render_next_tick();
            return;
        }
        if (state_ != State::playing) return;
        if (!time_ran_ || !input_ran_) {
            fail(!time_ran_ ? "the time-manager PreProcess hook was not called"
                            : "the input-manager PreProcess hook was not called");
            return;
        }
        CKContext *ctx = shell_.context();
        game_time_ += cur_.delta_ms;
        fill_basic(lookup_, i_, cur_, game_time_, rec_);
        ivp_.fill(lookup_, rec_);
        rec_.followers = followers_.count(ctx);
        have_record_ = true;
        d_ = shell_.time_manager()->GetLastDeltaTime();
        if (bits_of(d_) != bits_of(cur_.delta_ms)) ++result_.delta_mismatches;
        if (frame_blocked_ || shell_.keyboard_blocked()) ++result_.key_blocked_frames;
        if (i_ == 0) {
            // The reset after frame 0's physics step (fact 6): BallrainIO's 1-tick timer ran in this same
            // ModManager::PostProcess before OnProcess, and nothing in between steps or reads the IVP clock.
            ivp2002_read::read_cold_values(ctx, result_.movement_check_0, result_.rand_seed_0);
            if (ivp2002_read::reset_clock(ctx, shell_.time_manager()->GetLastDeltaTime())) ivp_.clock_was_reset();
            else say(3, "frame 0: the physics clock could not be reset (no IVP environment)");
            say(1, "frame 0: clock reset; cold values: movement check %u, IVP seed %u", result_.movement_check_0,
                result_.rand_seed_0);
        }
        // The render decision: only the frame the core asks for (and, as a diagnosis, every draw_every-th) is drawn,
        // with the FPU words read before its render; every other frame skips it, as the references did.
        if (view_.mapped() && (view_.target() == i_ || (draw_every_ > 0 && i_ % draw_every_ == 0))) {
            fpu_ = fpu_read();
            fpu_saved_ = true;
            draw_frame_ = i_;
            draw_started_ms_ = std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now().time_since_epoch()).count();
            ++result_.frames_drawn;
        } else {
            shell_.skip_render_next_tick();
            view_.set_frame(i_);
        }
        ++i_;
        time_ran_ = input_ran_ = frame_blocked_ = false;
    });
}

// The post-sprite callback: the picture of the frame drawn, then that frame as the one played (the core reads the
// frame first, so it never sees it without its picture). Not guarded: it reports through the block, never throws.
void Player::after_render(CKRenderContext *rc) {
    if (draw_frame_ < 0) return;
    std::string error;
    if (!view_.capture(rc, draw_frame_, draw_started_ms_, error)) {
        if (picture_error_.empty()) picture_error_ = error;
        view_.fail(picture_error_);
    }
    view_.set_frame(draw_frame_);
    draw_frame_ = -1;
}

void Player::on_unload() {
    if (render_context_) render_context_->RemovePostSpriteRenderCallBack(&Player::post_sprite, this);
    render_context_ = nullptr;
    if (hooks_) remove_preprocess_hooks();
    hooks_ = false;
}

}  // namespace btsio
