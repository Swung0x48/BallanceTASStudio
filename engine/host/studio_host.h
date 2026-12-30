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
//   --snapshot-system S   shared: reCK2's snapshots (studio_saves.h), the default where the build has them, in batch
//                         and in IPC mode. studio: this program's own (studio_snapshot.h), which the options about its
//                         parts, files and tests are for. For comparison while both are here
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
//                         refused and the world must not change), reuse (before the
//                         first restore: a state is refused when an object's number is another's since), omit-surfaces (restores leave the named collision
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
//   --script-profile total|scripts|runs  batch only, changes no result. total, scripts: write OUT/script_profile.json, the
//                         time of the script phase from the level load on (CKScriptProfile.h); scripts: also every root
//                         script, its hull building and its file loading; the total alone costs no clock read.
//                         runs: write OUT/runs.tsv, how often every behavior ran from the engine's start on
//   --view-update on|off  batch override. By default picture, camera or sound needs turn it on.
//                         On uses at least camera+random for camera motion and particle bounds.
//   --needs SET           batch only: what this host needs of the game, of picture, sound, camera and random (the shared
//                         random sequence), joined by +, or the word nothing; without the option all four. That stays as it is to the
//                         byte, with the ball at every tick, the events and the finish, and work that only serves the rest
//                         is left out (host_needs.h). Names of sets: client (all), timeline (camera+random), simulation
//                         or replay (nothing). Without random not with --tas-orig-random.
//                         The CK2 reference takes client, timeline and replay only
//   --trace               batch only: write OUT/trace.bin, a record of every frame, and say in the log what ran the scripts.
//                         --trace-text, --snapshots and the options for tests ask for it too; without it done.json still
//                         has the hash of all records
//   --end-after-flush     batch only: end the process as soon as the outputs are written, without taking the engine down.
//                         Without it the engine is taken down first, as by a program that goes on without it
//   --activity-log        batch only: write OUT/activity.txt, which objects' scripts run, in what order, tick by tick
//   --dump-objects        batch only: write OUT/objects-load.txt, after the frame that completed the level, and
//                         OUT/objects-end.txt, after the last: every object under its number, and what the CK API
//                         answers of it (reCK2/tools/ck-load)
//   --kernels             bodies run the blocks that have one by their kernel (reck2/blocks/kernels.hpp: the block's own
//                         source, reaching its parameters by address) in the place of their function. It changes no result
//   --no-kernels          every block runs its own function. Without either option the build's default holds
//   --kernels-check N     batch only, test: at every N-th tick compare every address table with one made anew, and count
//                         the kernels' calls
//   --modules DIR         the libraries of compiled scripts that lie in DIR; may be given several times, and of two that
//                         have a script the first stays. Without it: the folder CompiledBehaviors beside this program, if
//                         there is one. Only those for the very needs of --needs are taken, and with --script-profile runs only
//                         counted ones. They change no result
//   --modules-late DIR    batch only: a folder that is looked in when a script comes that no library has, be it at the load
//                         or in the middle of the run; may be given several times, one for each time that happens. The tick
//                         waits for it, and the scripts it has run compiled from their first execution on
//   --modules-at TICK DIR batch only, test: a folder that is handed in before the first tick of the engine that has this number
//                         or a later one, whether a script waits or not: scripts that ran interpreted until then (--interpret)
//                         run compiled from there on
//   --interpret           batch only: a script that no library has, those of --modules-late neither, is put together here
//                         from machine code that is in this program (reck2/blocks/stitch.hpp), and runs interpreted where
//                         that cannot be; the log says which did. Without it such a run ends, with status 1, before the
//                         script runs; a script that cannot be printed (reck2/lean/print_cpp.hpp) is none of these and
//                         always runs interpreted. IPC mode always allows it. OUT/scripts.json has, either
//                         way, the libraries that were there, why one was not taken, and the scripts without printed code with
//                         the reason; the log names the tick that waited and what was chosen
//   --interpret-only      the same, but such a script is not stitched: it runs interpreted. In IPC mode too
//   --print-modules DIR   print every script into DIR, from which reck2_aot --compile makes a library (reCK2/tools/aot);
//                         allows what --interpret does. DIR takes the scripts of any level, but for one set of needs, and either counted
//                         ones (--script-profile runs) or not
//   --leave-every N       batch only, test: printed code is left in the middle at every N-th return of a call, and generic
//                         code ends the execution
//   --fault-every N       batch only, test: an exception out of every N-th call of a block that is done ends the execution
//                         likewise
//   --edit-every K        batch only, test: before every K-th tick a script that had printed code gets an edit that changes
//                         nothing, each such script in its turn. Neither changes a result
//   --file-store DIR      keep the game's files that are loaded in DIR (made if missing), unpacked and checked, so the next run
//                         need not do that again while a file has the same path, size and time (studio_tools.h). It changes
//                         no result; engines may share DIR, and it can be emptied whenever none runs. Without it nothing is kept
//   --hull-store DIR      keep the level's collision hulls in DIR (made if missing), so the next load of the level reads
//                         them instead of computing them (studio_tools.h). It changes no result; engines may share
//                         DIR, and it can be emptied whenever none runs. Without it a run that prints scripts keeps them
//                         in the folder reck2-hulls beside that of --print-modules, and any other reads those in the
//                         folder reck2-hulls beside this program, if there is one, and writes nothing
//   --no-hull-store       compute every hull
// A snapshot of this player is reCK2's snapshot of the scripts beside the Studio's parts of the world. It has no written
// form yet: --ss-export, --ss-cold-import and --ss-census are refused, and in IPC mode the player keeps no snapshots.
// With --script-profile runs a restore puts the counts back too, and --ss-gate compares them.
// Every other argument is SimTool's (--boot-ticks, --tas-offset, --tas-reset-frame, ...), parsed by SimTool's own
// parse() in sim_tool.cpp (engine/patches/common/0001-studio-host-entry.diff), so the defaults are --tas's.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "game_scripts.hpp"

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
    // the host's own options
    int screen_modes = -1;      // --screen-modes N: rows of the ScreenModes list; < 0: the NULL rasterizer's 18
    bool extra_x87 = true;      // not --no-extra-x87
    bool default_mat = true;    // not --no-default-mat
    bool batch = false;
    int pair_level = 0;         // --pair LEVEL RAW, alternate one input from each, second output in OUT/pair
    std::string pair_tas;
    bool pair_menu = false;     // --pair-menu, keep another world in the menu
    bool stop_at_gameover = false;
    std::string physics;        // --physics: "source" or "2002"; "" = the build's default
    std::string out_dir, trace_text, pipe, shm;
    double snapshot_ms = 0;    // --snapshots MS (0: off)
    std::string ss_system;     // --snapshot-system shared|studio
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
    std::string ss_edit;        // --ss-edit RAW
    int64_t ss_edit_from = -1;  // --ss-edit-from K (-1: the first frame RAW differs)
    std::string ss_edit_stale;  // --ss-edit-stale A,P,Q[,T]
    bool ss_keep_stale = false; // --ss-keep-stale
    bool rand_selftest = false; // --rand-selftest
    std::string script_image;   // CK2 reference script checks
    std::string script_profile; // --script-profile total|scripts|runs
    std::string view_update;     // empty selects the default for the declared needs
    std::string declared;       // --needs, as it was given
    unsigned needs = host_needs::ALL;   // and the complete set
    std::filesystem::path hull_store;   // --hull-store DIR, absolute
    bool no_hull_store = false; // --no-hull-store
    std::filesystem::path file_store;   // --file-store DIR, absolute
    std::vector<std::filesystem::path> modules;   // --modules DIR, each absolute
    std::vector<std::filesystem::path> modules_late;   // --modules-late DIR, the same
    unsigned long long modules_at_tick = 0;     // --modules-at TICK DIR
    std::filesystem::path modules_at;           // absolute; empty: none
    bool interpret = false;     // --interpret
    bool interpret_only = false;    // --interpret-only
    std::filesystem::path print_modules;   // --print-modules DIR, absolute
    unsigned leave_every = 0;   // --leave-every N
    unsigned fault_every = 0;   // --fault-every N
    unsigned edit_every = 0;    // --edit-every K
    bool trace = false;         // --trace
    bool end_after_flush = false;   // --end-after-flush
    bool activity_log = false;  // --activity-log
    bool dump_objects = false;  // --dump-objects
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
