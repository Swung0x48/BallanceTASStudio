// The CK half of a snapshot (studio_snapshot.h): the run-time data of the CK objects, by CK id, read and written
// through the friends of common patch 0009, and the object set (which ids exist, with which class) with the id
// allocator. Every part is written as canonical bytes that hold no address (objects by id, messages by content, lists
// in their order, floats as their bits), so a restore can be verified by capturing again and comparing.
// Compiled out in the x86p2002 build, which keeps no snapshots.
#pragma once

#ifndef BTS_PHYS2002_HOST

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "ck_script_image.h"

class CKContext;
class CKObject;
class CKMessage;
class CKParameter;
namespace bmmo::sim {
struct null_sound_source;
struct null_sound_minion;
}

namespace bts_ss {

using bytes = std::vector<uint8_t>;

// The parts, in the order a capture writes them. The names are what size reports and a failed verify print.
enum ck_part : int {
    CK_TIME,        // CK time manager (deterministic fields)
    CK_TT_TIME,     // the TT_Toolbox chronometer
    CK_BEHAVIOURS,  // behaviour flags, IO flags, each graph's delayed-link list
    CK_LINKS,       // link delays and old flags
    CK_PARAMS,      // parameter values (plain bytes)
    CK_BEOBJECTS,   // waiting flag, priority, last execution time, last-frame messages
    CK_MESSAGES,    // message manager: wait lists, messages received this frame, last-frame objects
    CK_BEHMANAGER,  // behaviour manager: object order, next-frame table, executed list
    CK_SCENES,      // scene descriptor flags
    CK_ARRAYS,      // data arrays: rows and cells (parameter cells by id with their value)
    CK_ENTITIES,    // 3D entities: parent, children order, matrices, flags, boxes
    CK_RENDER,      // render manager: moved entities, last frame's entities
    CK_2D,          // 2D entities: rects, flags, parent, children order, material, z order
    CK_EXTRA,       // TT Extra small-ball lists
    CK_SHADOW,      // TT Simple Shadow structs (their material by id)
    CK_PARTICLES,   // particle emitters: values, particle pools (links as indices), impacts
    CK_INPUT,       // null input manager: keys, previous keys, edges
    CK_SOUND,       // wave sounds (state, times, positions), their null sources, the sound minions
    CK_GROUPS,      // group members in order
    CK_ATTRIBUTES,  // per BeObject its attribute types, per attribute type its objects in order (checked, not written)
    CK_HEAP_PARAMS, // parameters of types that own heap memory: their value through the type's own save function
    CK_OPAQUE,      // blocks holding a set opaque local (address, buffer, object array, curve), by prototype
    CK_2D_DERIVED,  // 2D entities' clipped vertex and source rects (carried, not compared: see compared())
    // Picture state scripts change in play. Stored as the records that differ from the engine's first state (the
    // baseline keeps every object's record once), written back raw:
    CK_MATERIALS,   // materials: colours, texture ids, blend, filter, shade and fill modes, flags, alpha reference
    CK_LIGHTS,      // lights: light data, flags, power, target
    CK_CAMERAS,     // cameras: field of view, clip planes, projection, zoom, aspect, target
    CK_TEXTURES,    // textures: current slot, transparent colour, bitmap flags
    CK_SCENE_ENV,   // scenes: background colour and texture, ambient light, fog
    CK_MESHES,      // meshes: flags, bounds, vertices, colours, faces, lines, weights, channels, and what drawing
                    // keeps in the mesh (its material groups, active texture channels, channels' face lists)
    CK_SKY,         // TT Sky blocks: their struct (sky entity, orientation object, distortion, projection matrix)
    CK_CALLBACKS,   // render callbacks kept by 3D and 2D entities and meshes (the particle systems' drawing among them)
    CK_RENDER_ENV,  // render contexts: ambient light, fog (mode, start, end, density, colour), the attached camera
    CK_DEPENDENCIES,// dependency-option values (Object Copy's and Object Delete's settings): checked, not written
    CK_OBJECTS,     // the object set: per id class and fingerprint, object flags (as a difference to the baseline)
    CK_ALLOCATOR,   // id allocator: last id, free ids, class lists, dynamic objects (difference to the baseline)
    CK_PART_COUNT
};
const char *ck_part_name(int part);
// The part of a name (ck_part_name), or -1.
int ck_part_of(const std::string &name);
// Whether a part is in the comparison form. CK_2D_DERIVED is not: a 2D entity's m_VtxPos and m_SrcRect are written
// only by UpdateExtents when it is drawn (RenderEngine/src/CK2dEntity.cpp), and a new entity's constructor leaves
// them unset, so an entity made again after a restore holds other bytes there than the one of the straight run.
bool ck_part_compared(int part);
// Whether a restore can leave a part out (a negative control): the parts it writes. The object set, the allocator, the
// attributes, the opaque-block list and the 2D derived rects are checked or written in ways an omission does not reach.
bool ck_part_omittable(int part);

// Test switches of a restore (the gate's negative controls): parts whose write is skipped and which the verify does
// not compare, so the gate's later checks must find what is missing.
struct ck_options {
    std::vector<int> omit;   // ck_part values
    // What drawing derives from the picture state, left as it is when the restore writes the state it derives from
    // (a negative control only the picture comparison can see): RENDER_GROUPS, a mesh's material groups made again but
    // not built for drawing; RENDER_VERTICES, the groups' vertex copies and the mesh's hardware buffer not refreshed;
    // RENDER_TEXTURES, a texture's copy in video memory kept.
    enum : unsigned { RENDER_GROUPS = 1, RENDER_VERTICES = 2, RENDER_TEXTURES = 4 };
    unsigned keep_render = 0;
    bool omits(int part) const;
};

// The first state's object table and lists, shared by every later state of the engine (states store differences).
struct ck_baseline {
    std::vector<uint64_t> objects;                 // by id: fingerprint << 32 | object flags; 0: no object
    std::unordered_map<uint32_t, bytes> picture;   // by id: the picture record of every material, light, camera,
                                                   // texture, scene and mesh at the first state
    std::vector<std::vector<uint32_t>> class_lists;
    std::vector<uint32_t> dynamic;
};

struct ck_state {
    std::shared_ptr<const ck_baseline> base;
    int32_t object_count = 0;                       // the allocator's last id
    std::vector<std::pair<uint32_t, uint64_t>> object_diff;   // ids whose entry differs from the baseline's
    bytes parts[CK_PART_COUNT];
    // With --script-image, in place of the parts CK_BEHAVIOURS, CK_LINKS and CK_PARAMS, which are then empty; else no
    // layout.
    reck2::image::Saved scripts;
    std::vector<CKMessage *> messages;              // held (AddRef) for the restore, in the order the parts name them
    std::vector<bmmo::sim::null_sound_source> sources;   // the wave sounds' null sources, in the sound part's order
    std::vector<bmmo::sim::null_sound_minion> minions;   // the sound minions (sources named again at the restore)
    std::string unrestorable;                       // why no restore can be exact to this state ("": it can)
    // The names of the state's objects the first state did not have (a restore forward makes them by class and name).
    std::vector<std::pair<uint32_t, std::string>> names;
    // The identity of every scene object's initial conditions (the chunks TT Save IC and Set IC write and Restore IC
    // reads): per scene and object, the chunk's address and size, hashed in id order. Checked at a restore, not
    // written and not in the comparison form (addresses): a chunk is replaced, never edited, by
    // CKScene::SetObjectInitialValue, so the same addresses mean the same initial conditions.
    uint64_t initial_conditions = 0;
    ck_state();
    ck_state(const ck_state &) = delete;
    ck_state &operator=(const ck_state &) = delete;
    ~ck_state();
    uint64_t object_entry(uint32_t id) const;      // the entry of id at this state
    size_t size() const;
};

// The scripts' part of the states taken from CKScriptImage (--script-image). The blocks and values it leaves out are
// listed when the image's layout is made, so a capture does not look for them among all objects.
class script_source {
public:
    explicit script_source(CKContext *ctx);
    ~script_source();
    CKScriptImage image;
    // Blocks with state outside plain values (an address or a buffer among their locals); parameters that own memory.
    const XObjectPointerArray &blocks() { return list(), blocks_; }
    const XObjectPointerArray &values() { return list(), values_; }
    // The image against CK's objects, read by the captures' own code: empty when equal, else the first difference.
    std::string check();
    // One tick's times in ms, for the scripts' part alone: as the captures' own code does it, and from the image.
    struct times {
        double old_save = 0, old_compare = 0, old_restore = 0, refresh = 0, save = 0, compare = 0, restore = 0;
        size_t items = 0, roots = 0, bytes = 0;   // read again
    };
    times measure();

private:
    void list();
    CKContext *ctx_;
    int listed_ = -1;   // the image's layout the lists were made for
    XObjectPointerArray blocks_, values_;
    std::unique_ptr<struct ck_state> before_;   // measure: the last tick's scripts, both ways
    struct index;
    std::unique_ptr<index> index_;              // check
};

// What a restore must do to the object set, found by check() before anything is touched.
struct ck_plan {
    std::vector<uint32_t> born;        // live now, not at the state (or another class or fingerprint): destroyed
    std::vector<uint32_t> dead_cells;  // data-array parameter cells alive at the state, gone now: made again
    std::vector<uint32_t> dead_shadow_materials;   // TT Simple Shadow materials of the state, gone now: made again
    int born_by_class[64] = {};
};

// The parameter types that own heap memory (a create, delete or save function) and the blocks holding set opaque
// locals, counted at a capture: the census the run reports.
struct ck_census {
    struct type_count {
        std::string name;
        int parameters = 0;
        bool create = false, destroy = false, save = false, copy = false;
    };
    std::vector<type_count> heap_types;              // by type
    std::vector<std::pair<std::string, int>> opaque_blocks;   // prototype, blocks holding a set opaque local
};

// The gate's independent witness of a world (not the carrier): per object the hash of CKSaveObjectState(o,
// CK_STATESAVE_ALL), also per identifier section of the chunk (to name what differs), and a hand-written dump of every
// 3D entity's members and scene-graph node (pointers as CK ids).
struct ck_witness {
    std::vector<std::pair<uint32_t, uint64_t>> chunks;   // id, FNV-1a of the chunk's buffer
    std::vector<uint32_t> section_at;                   // per chunk, its first entry in `sections` (one more at the end)
    std::vector<std::pair<uint32_t, uint64_t>> sections; // identifier, FNV-1a of the section
    bytes entities;
    std::vector<std::pair<uint32_t, size_t>> entity_at;  // each entity's first byte in `entities`
    int skipped = 0;                                    // objects the fixed list leaves out
};

}  // namespace bts_ss

class BtsCkAccess {
public:
    // Reads every part. base: the engine's baseline, made from this capture when null.
    // scripts: the image to take the scripts' part from, as in the functions below; null: read from CK's objects.
    static void capture(CKContext *ctx, bts_ss::ck_state &out, std::shared_ptr<const bts_ss::ck_baseline> &base,
                        bts_ss::script_source *scripts);
    // The scripts' part of a capture and of restore_ck, read from and written to CK's objects.
    static void capture_scripts(CKContext *ctx, bts_ss::ck_state &out);
    static bool restore_scripts(CKContext *ctx, const bts_ss::ck_state &s, const bts_ss::ck_options &o,
                                std::string &error);
    static uint32_t message_recipient(CKMessage *m);
    // The live members of a state read from a file (its messages, sound sources and minions), made from its parts.
    static bool revive(CKContext *ctx, bts_ss::ck_state &s, std::string &error);
    // The objects of the state the world does not have (a restore forward): false with `why` when one is of a class
    // a restore cannot make or its id is another object's now. Touches nothing.
    static bool unborn(CKContext *ctx, const bts_ss::ck_state &s, std::vector<uint32_t> &ids, std::string &why);
    // Makes them, at their ids, in the scenes the state lists them in. The world has changed after this.
    static bool make_unborn(CKContext *ctx, const bts_ss::ck_state &s, const std::vector<uint32_t> &ids, std::string &error);
    // The census of heap-owning parameter types and of blocks holding set opaque locals.
    static void census(CKContext *ctx, bts_ss::ck_census &out);
    // Whether a capture now would hold a deferred deletion (no state is taken then: the next frame is tried).
    static bool deletions_pending(CKContext *ctx);
    // The gate's witness (read only, but CKSaveObjectState is engine code: G0 shows it changes nothing).
    static void witness(CKContext *ctx, bts_ss::ck_witness &out);
    // Every difference of two witnesses: the number of objects whose saved state differs (or that are in one only)
    // and of 3D entities whose dump differs, with the first few named (class, name, first differing section
    // identifier); empty when equal. `count` (optional) gets the number of differing objects and entities.
    static std::string compare_witness(CKContext *ctx, const bts_ss::ck_witness &a, const bts_ss::ck_witness &b,
                                       int *count = nullptr);
    // Refuses (false, why) a state whose object-set difference the restore cannot undo, or whose scene membership or
    // attribute lists differ from the world's once the objects born since are left out; touches nothing. `ahead`: the
    // state is later than the world (a restore forward), so an object of the state missing now has not been made yet.
    static bool check(CKContext *ctx, const bts_ss::ck_state &s, bts_ss::ck_plan &plan, std::string &why,
                      bts_ss::script_source *scripts, bool ahead = false);
    // T0: data-array cells pointing at a born parameter set to 0, so nothing reads a destroyed object.
    static void clear_born_cells(CKContext *ctx, const bts_ss::ck_plan &plan);
    // T1: every TT Simple Shadow whose struct is not the state's reset (its material and struct go).
    static int reset_shadows(CKContext *ctx, const bts_ss::ck_state &s);
    // T3: the born objects still alive destroyed, in one call.
    static void destroy_born(CKContext *ctx, const bts_ss::ck_plan &plan);
    // C: the CK parts that run engine code or must come before the physics (time, arrays with the cells made again,
    // behaviours, links, parameters, BeObjects and messages, TT Extra, hierarchy, input).
    // `parsed` (optional) counts the Calculators whose expression the restore changed and parsed again.
    static bool restore_ck(CKContext *ctx, const bts_ss::ck_state &s, const bts_ss::ck_options &o, std::string &error,
                           bts_ss::script_source *scripts, int *parsed = nullptr);
    // E: the final raw write that no API call follows (entities, render and behaviour manager lists, behaviour flags,
    // object flags, the allocator).
    static bool restore_final(CKContext *ctx, const bts_ss::ck_state &s, const bts_ss::ck_options &o,
                              std::string &error, bts_ss::script_source *scripts);
    // The first compared part in which two states differ, with the first differing byte offset; empty when equal.
    // Parts the options omit are left out.
    static std::string compare(const bts_ss::ck_state &a, const bts_ss::ck_state &b,
                               const bts_ss::ck_options &o = {});
    // Every part in which two states differ, by name ("a, b, c"); empty when equal.
    static std::string differing_parts(const bts_ss::ck_state &a, const bts_ss::ck_state &b);

    // The render build, around every Render() (render/studio_render.cpp). A draw keeps the transparent objects it sees
    // in a list that outlives it and stamps each with the render context's draw count; the next draw keeps the listed
    // nodes whose stamp equals the count and drops the others (CKSceneGraph.cpp, SortTransparentObjects). That count
    // starts again at 0 once a wall-clock second has passed since it last did (CKRenderContext.cpp, after DrawScene),
    // so with draws a second or more apart a node seen in the last draw can pass as seen in this one: what a draw
    // shows then depends on the time between draws. before_render marks every listed node as not seen yet (a stamp
    // the count never reaches) and after_render marks the listed nodes as seen in the last draw, so a draw keeps
    // exactly the nodes it sees, whatever the time, and the stamps between draws follow from the draws alone.
    static void before_render(CKContext *ctx);
    static void after_render(CKContext *ctx);
    // The render build's ghost balls (render/studio_view.cpp, proto/bts_view_ghosts.h): a mesh drawn with other
    // materials keeps what that draw builds (its render groups, texture channels, face lists). mesh_keep reads the
    // mesh's picture record before such draws and mesh_put_back writes it back after them, as a restore does, so the
    // mesh is left as the world's own draws made it.
    static void mesh_keep(CKObject *mesh, bts_ss::bytes &out);
    static bool mesh_put_back(CKContext *ctx, CKObject *mesh, const bts_ss::bytes &rec);

private:
    // ck_state::initial_conditions of the world, leaving out the objects in `skip`.
    static uint64_t initial_conditions(CKContext *ctx, const std::unordered_set<uint32_t> &skip);
    // A stored value into the parameter's own buffer (resized through the base SetValue only when the size differs).
    static void write_param(CKParameter *p, const uint8_t *data, uint32_t n);
    // The picture record of an object of a picture part (CK_MATERIALS .. CK_MESHES), canonical bytes.
    static void picture_record(CKObject *o, int part, bts_ss::bytes &out);
    // Whether a record can be written into the object as it is now (same mesh structure, same material callback):
    // empty, or why not. Nothing is touched.
    static std::string picture_fits(CKContext *ctx, CKObject *o, int part, const uint8_t *rec, size_t n);
    // The size a stored mesh record has when it parses against the live mesh's structure; n + 1 when it does not.
    static size_t mesh_record_size(CKObject *mesh, const uint8_t *rec, size_t n);
    // The record written back raw (no setter: they post messages or mark render caches).
    static bool picture_write(CKContext *ctx, CKObject *o, int part, const uint8_t *rec, size_t n,
                              const bts_ss::ck_options &opt);
};

#endif
