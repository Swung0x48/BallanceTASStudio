#pragma once
// Ballance TAS Studio engine host (docs/engine.md): one level per process, played with SimTool --tas's frame scheme,
// writing one bts_trace_record per input frame (bts_proto.h). Two modes:
//   --studio-host --batch --tas RAW --level N --root GAME --out DIR [--trace-text FILE] [--stop-at-gameover]
//   --studio-host --pipe NAME --shm NAME --root GAME
// In IPC mode the x64soft and render builds keep snapshots as the core configures them (proto/bts_snapshot.h); the
// x86p2002 build keeps none and refuses every restore.
// plus the accuracy switches of docs/engine.md 10 (--screen-modes N, --no-extra-x87, --no-default-mat; the other three
// are SimTool's --tas-no-legacy, --tas-reset-precision and --tas-orig-random) and, in the x86p2002 build, --physics 2002 (the default: GAME/BuildingBlocks/physics_RT.dll, which must be the 2002
// file) or --physics source.
// Batch mode only, off unless given (x64soft and render builds; refused elsewhere):
//   --snapshots MS       keep a state every MS ms of game time (from the first frame after the level has started)
//   --snapshot-budget MB keep at most MB megabytes of states: over it, the state whose removal leaves the smallest
//                         gap between its neighbours goes (never the first or the last); no bound when not given
//   --ss-dump F           write the state kept at frame F as text (OUT/ss_dump_F.txt) after the run
//   --ss-cold N           take a state also at the first frame the first-state rule allows (as every engine does
//                         over the protocol); with --ss-gate the plan becomes: for every later state, restore that
//                         first one and at once the later one (a restore forward), played to the end for every N-th
//   --ss-export DIR       after the run, write every state held as a file (DIR/state_<frame>.snap) with the
//                         collision surface files they name
//   --ss-cold-import DIR  with --ss-cold-frame F: play only to the first state, read DIR/state_F.snap (another
//                         process's), restore it and play to the end; OUT/ss_cold.json says how it went
//   --ss-census DIR       after the run, compare each state held with DIR's file of its frame, field by field
//                         (OUT/ss_census.txt)
//   --ss-gate SEED        after the run, restore every state once (in an order shuffled with SEED), play each to the
//                         end and compare it with the run's records, events and end; plus repeated, chained and
//                         forward restores. Writes OUT/ss_gate.json
//   --ss-states LIST      with --ss-gate: only the states with these indices (0 = the first; a,b,c or a-b)
//   --ss-capture-at F     test only: also keep a state at frame F, even before the level has started
//   --ss-witness          also keep an independent witness with every state (each object's saved state and every 3D
//                         entity's members), compared wherever the states are compared; each capture takes it twice
//                         (it must be the same) and the state again after it (it must not change the world)
//   --ss-omit PARTS       test only: restores leave out these parts of a state (names as in ss_states.json, comma
//                         separated; only parts a restore writes) and do not check them afterwards, so the gate must
//                         find what is missing
//   --ss-corrupt          test only: every restore moves the ball core by the smallest step and stores that in the
//                         state, so the restore's own check passes and the continuation must differ
//   --ss-test LIST        test only, ";"-separated: globals@F=K/T (before frame F the gravity times K and the time
//                         factor T, T < 0 kept), omit-globals (restores leave out the physics globals), tamper (the
//                         first restore first checks the state with each of five stored fields altered: each must be
//                         refused and the world must not change), omit-surfaces (restores leave the named collision
//                         surfaces as they are and do not compare them), lose (every restore fails after its apply,
//                         so the engine is lost). Also accepted in IPC mode, without --snapshots
//   --ss-edit RAW         after the run, the edited continuation: restore the newest state at or before the first
//                         frame RAW changes and play RAW from there to its end. OUT/ then holds the edited run's
//                         outputs (equal to a run of RAW from frame 0 without snapshots), OUT/record/ the record's,
//                         OUT/ss_edit.json every restore and play. States after the changed frame are dropped first
//   --ss-edit-from K      with --ss-edit: the first changed frame (default: the first frame RAW differs from the record);
//                         RAW must equal the record before it
//   --ss-edit-stale A,P,Q[,T]  with --ss-edit, instead: restore the newest state at or before A, play the record to
//                         frame P, write the edit (at K > P) ahead of the playhead, play the edited record to frame
//                         Q > K, restore the newest state at or before T (default: the first state held after Q, taken
//                         on the record before the edit) and play the edited record to its end; states made stale by
//                         the edit are dropped before the second restore chooses
//   --ss-keep-stale       test only: with --ss-edit, restores drop no state, so a stale one can be restored
//   --ss-pictures         with --ss-gate in the render build (--render WxH --view-frames LIST): the pictures of the
//                         listed frames the straight run drew are kept, and every continuation draws the listed frames
//                         from its state on and compares them with them byte for byte; differing pictures are saved
//                         as PNG beside OUT/ss_gate.json
//   --ss-keep-render LIST test only: restores leave what drawing derives from the picture state as it is (groups: a
//                         mesh's material groups not built for drawing; vertices: their vertex copies and the mesh's
//                         hardware buffer; textures: a texture's copy in video memory), so the picture comparison must
//                         find it
//   --rand-selftest       compare the game's rand generator with the C library's over 10^6 draws, and exit
//   --lean                every graph runs as lean code (reCK2's compiler and executor), none in CK2's
//                         interpreter; what the run gives is the same
//   --no-lean             every graph runs in CK2's interpreter. Without either option the build's default holds
//   --lean-check N        a test of --lean: compare the code with the live graphs at every N-th occasion
//   --script-profile total|scripts  batch only: write OUT/script_profile.json, the time of the script phase from the
//                         level load on (CKScriptProfile.h); scripts: also every root script, its hull building and its
//                         file loading. It changes no result; the total alone costs no clock read
//   --script-image MODE   batch only: the snapshots take the scripts' flags and values from one block that is kept
//                         current (ck_script_image.h) instead of reading all objects. on; check: also compares the block
//                         with CK's objects after every frame and ends the run at a difference; time: also saves,
//                         compares and restores the scripts after every frame, both ways, into OUT/script_image.txt
//   --unwatched MODE      batch only: nobody sees or hears this run, blocks that only draw or sound do nothing
//                         (unwatched_blocks.h). age: particles keep their random draws; draws: the same draws, but of a
//                         particle only its life is kept; skip: age, and scripts that only draw or sound are not executed;
//                         none: for playing a TAS back. The ball at every tick, the events and the finish are the
//                         same, all that only draws or sounds is left out and the camera does not follow; not with
//                         --tas-orig-random, whose scripts share the particles' random numbers
//   --activity-log        batch only: write OUT/activity.txt, which objects' scripts run, in what order, tick by tick
//   --dump-objects        batch only: write OUT/objects-load.txt, after the frame that completed the level, and
//                         OUT/objects-end.txt, after the last: every object under its number, and what the CK API
//                         answers of it (reCK2/tools/ck-load)
//   --script-notify-stats batch only: write OUT/script_notify.json, what CK2 told about every root script while the
//                         frames were played (script_notify_stats.h). It changes no result
//   --kernels             blocks that have a kernel (reck2/blocks/links.hpp: the block's own source, reaching its
//                         parameters by address) run it in the place of their function. It changes no result
//   --no-kernels          every block runs its own function. Without either option the build's default holds
//   --kernels-check N     batch only, test: before every N-th tick compare every link with one made anew, and count the
//                         kernels' calls
//   --hull-store DIR      keep the level's collision hulls in DIR (made if missing), so the next load of the level reads
//                         them instead of computing them (PhysicsHullStore.h). It changes no result; engines may share
//                         DIR, and it can be emptied whenever none runs. Not with the 2002 physics, which computes its own
// Every other argument is SimTool's (--boot-ticks, --tas-offset, --tas-reset-frame, ...), parsed by SimTool's own
// parse() in sim_tool.cpp (engine/patches/common/0001-studio-host-entry.diff), so the defaults are --tas's.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace bmmo::sim {
class headless_engine;
}

struct studio_host_args {
    // SimTool's arguments as its parse() read them
    std::string root;           // --root
    std::string map;            // --map: a custom map (UTF-8 path) loaded into the level's slot (BallanceMMO step CMAP)
    std::string tas;            // --tas: raw frames (batch)
    int level = 0;              // --level (batch; IPC: the LOAD message)
    int boot_ticks = 400;       // --boot-ticks
    int offset = 34;            // --tas-offset
    int reset_frame = 1;        // --tas-reset-frame
    int movement_check = 4;     // --tas-movement-check
    unsigned seed = 3560118427u;   // --tas-seed
    bool legacy = true;         // not --tas-no-legacy
    bool reset_precision = false;  // --tas-reset-precision
    bool orig_random = false;   // --tas-orig-random
    void (*legacy_edit)(bmmo::sim::headless_engine &) = nullptr;   // SimTool's apply_tas_legacy_edit
    // the host's own options
    int screen_modes = -1;      // --screen-modes N: rows of the ScreenModes list; < 0: the NULL rasterizer's 18
    bool extra_x87 = true;      // not --no-extra-x87
    bool default_mat = true;    // not --no-default-mat
    bool batch = false;
    bool stop_at_gameover = false;
    std::string physics;        // --physics: "source" or "2002"; "" = the build's default
    std::string out_dir, trace_text, pipe, shm;
    double snapshot_ms = 0;    // --snapshots MS (0: off)
    bool ss_gate = false;       // --ss-gate SEED
    int ss_cold = 0;            // --ss-cold STRIDE (the cold-restore check)
    std::string ss_export;      // --ss-export DIR: every state held, as files (the gates' second process reads them)
    std::string ss_census;      // --ss-census DIR: each of those files against this run's state of the same frame
    std::string ss_cold_import; // --ss-cold-import DIR with --ss-cold-frame F: play to the first state, restore the file
    int64_t ss_cold_frame = -1;
    uint32_t ss_seed = 0;
    std::string ss_states;      // --ss-states LIST
    int64_t ss_capture_at = -1; // --ss-capture-at F
    bool ss_witness = false;    // --ss-witness
    std::string ss_omit;        // --ss-omit PARTS
    bool ss_corrupt = false;    // --ss-corrupt
    bool ss_pictures = false;   // --ss-pictures
    std::string ss_keep_render; // --ss-keep-render LIST
    double ss_budget_mb = 0;    // --snapshot-budget MB (0: no bound)
    int64_t ss_dump = -1;       // --ss-dump F
    std::string ss_test;        // --ss-test LIST
    int lean = -1;              // --lean: 1, --no-lean: 0; -1: the build's default
    unsigned long long lean_check = 0;   // --lean-check N
    std::string ss_edit;        // --ss-edit RAW
    int64_t ss_edit_from = -1;  // --ss-edit-from K (-1: the first frame RAW differs)
    std::string ss_edit_stale;  // --ss-edit-stale A,P,Q[,T]
    bool ss_keep_stale = false; // --ss-keep-stale
    bool rand_selftest = false; // --rand-selftest
    std::string script_profile; // --script-profile total|scripts
    std::string unwatched;      // --unwatched age|draws|none|skip
    std::string script_image;   // --script-image on|check|time
    std::filesystem::path hull_store;   // --hull-store DIR, absolute
    bool activity_log = false;  // --activity-log
    bool dump_objects = false;  // --dump-objects
    bool script_notify_stats = false;   // --script-notify-stats
    int kernels = -1;           // --kernels: 1, --no-kernels: 0; -1: the build's default
    unsigned kernels_check = 0; // --kernels-check N
};

// The render build's batch pictures (render/studio_view.cpp fills this at install when --view-frames is given; it
// stays empty in the other builds). The snapshot gate takes the pictures through `sink` instead of PNG files.
struct studio_pictures {
    bool available = false;   // the render build draws the --view-frames list
    // Called after the view drew and read back a listed frame (RGBA8, row 0 at the top; ms: drawing and read-back).
    // Returns true when it took the picture (the view then writes no PNG).
    bool (*sink)(int64_t frame, int width, int height, const std::vector<unsigned char> &rgba, double ms) = nullptr;
    bool (*save_png)(const std::string &path, int width, int height, const std::vector<unsigned char> &rgba) = nullptr;
    // IPC with a view block: the host restored state `frame`, so the next frame played is `frame` (the view block's
    // engine_frame becomes frame - 1). Null without a view block.
    void (*restored)(int64_t frame) = nullptr;
    // Called while an IPC run waits for its next input frame, and between runs while the host waits for the next
    // message (about every millisecond): the view draws the frame it last played again when its ghosts changed
    // (bts_view_ghosts.h). Null without a ghost block.
    void (*waiting)() = nullptr;
};
extern studio_pictures g_studio_pictures;

// Removes the host's own options from argv; the rest goes to SimTool's parse().
std::vector<char *> studio_host_take_options(int argc, char **argv, studio_host_args &host);
int studio_host_main(const studio_host_args &host);

// studio_ipc.cpp: the control stream (a named pipe on Windows, a Unix socket elsewhere) and the shared block.
namespace studio_ipc {
bool connect(const std::string &name, std::string &error);
bool send(uint32_t type, const void *payload, uint32_t length);
// 1: a message was read; 0: none waiting (wait = false only); -1: the stream closed or failed.
int receive(uint32_t &type, std::vector<uint8_t> &payload, bool wait);
// Maps the block the core created; nullptr with error when it cannot.
uint8_t *map_shared(const std::string &name, std::string &error);
void sleep_ms(int ms);

// A path given as UTF-8 (the core names its folders that way, whatever the system's code page is).
std::filesystem::path utf8_path(const std::string &utf8);
// A path given on the command line, in the system's own narrow form, as UTF-8.
std::string native_to_utf8(const std::string &native);

// A file (its path as UTF-8) mapped for reading for as long as the object lives; data() is nullptr when it could
// not be mapped (an empty file cannot). The file itself is closed again before the constructor returns.
class mapped_file {
public:
    explicit mapped_file(const std::string &utf8_file);
    ~mapped_file();
    mapped_file(const mapped_file &) = delete;
    mapped_file &operator=(const mapped_file &) = delete;
    const uint8_t *data() const { return data_; }
    size_t size() const { return size_; }

private:
    const uint8_t *data_ = nullptr;
    size_t size_ = 0;
};
}
