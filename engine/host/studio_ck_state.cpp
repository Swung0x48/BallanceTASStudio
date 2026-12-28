// The CK half of a snapshot (studio_ck_state.h).
//
// Lists come from the context's per-class lists (GetObjectListByType), never from a walk over every id, except the
// object set itself, which is one pass over the id table. Members are read directly, never through getters that
// compute lazily (GetInverseWorldMatrix would compute and mark the inverse, changing the world).

#ifndef BTS_PHYS2002_HOST

#include "studio_ck_state.h"

#include "CKAll.h"
#include "RCK3dEntity.h"
#include "RCKRenderManager.h"
#include "RCKRenderObject.h"
#include "RCK2dEntity.h"
#include "RCKCamera.h"
#include "RCKLight.h"
#include "RCKMaterial.h"
#include "RCKMesh.h"
#include "RCKTargetCamera.h"
#include "RCKTargetLight.h"
#include "CKSceneGraph.h"
#include "TimeManager.h"
#include "null_managers.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <span>
#include <unordered_map>
#include <unordered_set>

// TT_Gravity_RT/Behaviors/Extra.cpp (common patch 0009): the small-ball list as plain values.
struct TTExtraNode {
    CK_ID ball;
    VxVector position;
    float force;
    bool flag;
};
int TTExtraListGet(CKBehavior *beh, TTExtraNode *out, int max);
// BallanceMMOServer/sim/null_managers.cpp (common patch 0009): the null sound manager's state.
namespace bmmo::sim {
struct null_sound_source {
    int exists;
    int type;
    int play_position;
    int playing;
    CKWaveFormat format;
    CKWaveSoundSettings settings;
    CKWaveSound3DSettings settings_3d;
};
struct null_sound_minion {
    void *original_source;
    CK_ID entity;
    CK_ID original_sound;
    VxVector position, direction, old_position;
    float time_stamp;
    null_sound_source source;
};
bool null_sound_source_get(void *source, null_sound_source &out);
bool null_sound_source_set(void *source, const null_sound_source &in);
bool null_sound_minions_get(CKContext *context, std::vector<null_sound_minion> &out);
bool null_sound_minions_set(CKContext *context, const std::vector<null_sound_minion> &in);
}  // namespace bmmo::sim
void TTExtraListSet(CKBehavior *beh, const TTExtraNode *nodes, int count);
// TT_ParticleSystems_RT/ParticleManager.cpp (common patch 0009): a particle block's emitter as pointer-free bytes.
class ParticleEmitter;
ParticleEmitter *BtsParticleEmitterOf(CKBehavior *beh);
bool BtsEmitterSave(ParticleEmitter *em, XArray<CKBYTE> &out);
bool BtsEmitterLoad(ParticleEmitter *em, const CKBYTE *in, int n);
// TT_Gravity_RT/Behaviors/SimpleShadow.cpp (common patch 0009): the block's struct and its material.
struct BtsShadowImage {
    int exists;
    CK_ID matID;
    CK_ID texID;
    float zoom;
    int nbFloors;
    CK_ID floor[50];
};
void BtsShadowGet(CKBehavior *beh, BtsShadowImage *out);
CKMaterial *BtsShadowMakeMaterial(CKBehavior *beh);
void BtsShadowSetStruct(CKBehavior *beh, const BtsShadowImage *in);
// Logics/Behaviors/Calculator.cpp (common patch 0009): the block's node stack parsed again from its local expression.
bool BtsCalculatorParse(CKBehavior *beh);
int BtsCalculatorNodes(CKBehavior *beh, int *out, int max);
// TT_Gravity_RT/Behaviors/Sky.cpp (common patch 0009): the block's struct as plain values (objects by id).
struct BtsSkyImage {
    int exists;
    float effect;
    VxMatrix projmat;
    CK_ID entity;
    CK_ID orientation;
    int is_on;
};
void BtsSkyGet(CKBehavior *beh, BtsSkyImage *out);
bool BtsSkySet(CKBehavior *beh, const BtsSkyImage *in);

namespace bts_ss {
namespace {

const char *const kPartNames[CK_PART_COUNT] = {
    "ck_time", "tt_time", "behaviours", "links", "parameters", "beobjects", "messages", "behaviour_manager", "scenes",
    "arrays", "entities", "render_lists", "2d_entities", "tt_extra", "tt_shadow", "particles", "input", "sound",
    "groups", "attributes", "heap_parameters", "opaque_blocks", "2d_derived", "materials", "lights", "cameras",
    "textures", "scene_environment", "meshes", "tt_sky", "render_callbacks", "render_context", "dependency_options", "objects",
    "allocator"};

const CKGUID kTTExtraGuid(0x36106bd9, 0x51813906);
const CKGUID kTTShadowGuid(0x7f0517c2, 0x52cc76bb);
const CKGUID kTTSkyGuid(0x36691920, 0x3b261630);

// Blocks that hold a set opaque local (an address, a buffer, an object array or a curve), by prototype name. A block
// of a prototype not in this table holding one makes the state unrestorable: what its local points to is not known.
//   handled:  its heap state has a handler (the physics blocks' IVP handles: the force, joint, spring, collision and
//             contact handlers and the block resets; TT Extra; TT Simple Shadow);
//   constant: the local is set once and what it points to does not change after (settings or a handle made at the
//             block's first run), read in the block's source; its bytes are kept in the state and compared (an address
//             included: states never leave the process), so a claim that does not hold refuses or fails the restore;
//   render:   what it points to only changes the picture (assumption; the render flavour's picture gate checks it).
// Filled from the census of the gate's records (ss_states.json "opaque_blocks").
struct opaque_rule {
    const char *prototype;
    const char *kind;
};
const opaque_rule kOpaqueTable[] = {
    {"SetPhysicsForce", "handled"},
    {"Set Physics Slider", "handled"},
    {"Set Physics Ball Joint", "handled"},
    {"Set Physics Hinge", "handled"},
    {"Set Physics Spring", "handled"},
    {"PhysicsCollDetection", "handled"},
    {"PhysicsContinuousContact", "handled"},
    {"TT Extra", "handled"},
    {"TT Simple Shadow", "handled"},
    {"Particle Systems", "handled"},   // the emitter (CK_PARTICLES); the local is the emitter's address
    {"Op", "constant"},                // the operation's function, found once
    {"Calculator", "handled"},         // the expression parsed into a node stack: parsed again when a restore changes
                                       // the expression the block's string local holds
    {"Text Display", "constant"},      // the font and text settings made at the first run
    {"TT Sky", "handled"},             // its struct (CK_SKY); the sky mesh's colours and faces are in CK_MESHES
    {"TT_TextureSine", "constant"},    // the mesh's texture coordinates as they were when the block was attached
                                       // (its time is a plain local; the coordinates it writes are in CK_MESHES)
};
const char *opaque_kind(const char *prototype) {
    if (!prototype) return nullptr;
    for (const opaque_rule &r : kOpaqueTable)
        if (!std::strcmp(r.prototype, prototype)) return r.kind;
    return nullptr;
}

uint64_t fnv64(const void *p, size_t n, uint64_t h = 1469598103934665603ull) {
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t *>(p)[i]) * 1099511628211ull;
    return h;
}

// Canonical bytes: little-endian values as the machine holds them (states never leave the process).
struct writer {
    bytes &b;
    template <class T> void put(const T &v) {
        const auto *p = reinterpret_cast<const uint8_t *>(&v);
        b.insert(b.end(), p, p + sizeof(T));
    }
    void put_bytes(const void *p, size_t n) {
        put(static_cast<uint32_t>(n));
        b.insert(b.end(), static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + n);
    }
};

struct reader {
    const bytes &b;
    size_t at = 0;
    bool bad = false;
    template <class T> T get() {
        T v{};
        if (at + sizeof(T) > b.size()) {
            bad = true;
            return v;
        }
        std::memcpy(&v, b.data() + at, sizeof(T));
        at += sizeof(T);
        return v;
    }
    const uint8_t *get_bytes(uint32_t &n) {
        n = get<uint32_t>();
        if (bad || at + n > b.size()) {
            bad = true;
            n = 0;
            return nullptr;
        }
        const uint8_t *p = b.data() + at;
        at += n;
        return p;
    }
    bool done() const { return !bad && at == b.size(); }
};

void write_sky(writer &w, const BtsSkyImage &x) {
    w.put(x.exists), w.put(x.effect), w.put(x.projmat), w.put(x.entity), w.put(x.orientation), w.put(x.is_on);
}
BtsSkyImage read_sky(reader &r) {
    BtsSkyImage x{};
    x.exists = r.get<int>(), x.effect = r.get<float>(), x.projmat = r.get<VxMatrix>(), x.entity = r.get<CK_ID>();
    x.orientation = r.get<CK_ID>(), x.is_on = r.get<int>();
    return x;
}
bool same_sky(const BtsSkyImage &a, const BtsSkyImage &b) {
    return a.exists == b.exists && !std::memcmp(&a.effect, &b.effect, 4) && !std::memcmp(&a.projmat, &b.projmat, sizeof(VxMatrix)) &&
           a.entity == b.entity && a.orientation == b.orientation && a.is_on == b.is_on;
}

void write_shadow(writer &w, const BtsShadowImage &x) {
    w.put(x.exists), w.put(x.matID), w.put(x.texID), w.put(x.zoom), w.put(x.nbFloors);
    for (CK_ID f : x.floor) w.put(f);
}
BtsShadowImage read_shadow(reader &r) {
    BtsShadowImage x{};
    x.exists = r.get<int>(), x.matID = r.get<CK_ID>(), x.texID = r.get<CK_ID>(), x.zoom = r.get<float>();
    x.nbFloors = r.get<int>();
    for (CK_ID &f : x.floor) f = r.get<CK_ID>();
    return x;
}
bool same_shadow(const BtsShadowImage &a, const BtsShadowImage &b) {
    return a.exists == b.exists && a.matID == b.matID;   // the struct is the state's: same material
}

uint32_t id_of(CKObject *o) { return o ? static_cast<uint32_t>(o->GetID()) : 0u; }

// The opaque parameter types of BallanceMMO's script capture (script_replay is_opaque): their bytes are an address or
// a container, not a value. Their blocks' heap state is the business of the handlers (TT Extra, the physics blocks).
bool opaque(const CKGUID &g) {
    return g == CKPGUID_POINTER || g == CKPGUID_OBJECTARRAY || g == CKPGUID_VOIDBUF || g == CKPGUID_2DCURVE;
}

// The structural fingerprint of an object (16 bits): a parameter's type, a behaviour's prototype, else 0. With the
// class it tells an id taken again by another object.
uint32_t fingerprint(CKObject *o) {
    uint32_t h = 0;
    auto mix = [&](const CKGUID &g) { h = (g.d1 * 2654435761u) ^ (g.d2 * 40503u); };
    if (CKIsChildClassOf(o, CKCID_PARAMETER)) mix(static_cast<CKParameter *>(o)->GetGUID());
    else if (CKIsChildClassOf(o, CKCID_PARAMETERIN)) mix(static_cast<CKParameterIn *>(o)->GetGUID());
    else if (o->GetClassID() == CKCID_BEHAVIOR) mix(static_cast<CKBehavior *>(o)->GetPrototypeGuid());
    return (h ^ (h >> 16)) & 0xFFFFu;
}

void put_flags(CKObject *o, CKDWORD flags) { o->ModifyObjectFlags(flags, ~flags); }

uint64_t entry_of(CKObject *o) {
    if (!o) return 0;
    const uint32_t print = (static_cast<uint32_t>(o->GetClassID() + 1) & 0xFFFFu) | (fingerprint(o) << 16);
    return static_cast<uint64_t>(print) << 32 | o->GetObjectFlags();
}
CK_CLASSID class_of(uint64_t entry) { return static_cast<CK_CLASSID>(((entry >> 32) & 0xFFFFu) - 1); }
bool same_object(uint64_t a, uint64_t b) { return (a >> 32) == (b >> 32); }

// Classes a window may make that a restore destroys (seen in runs: life HUD copies, the shadow material, the
// level's sky, groups, parameter cells).
bool born_allowed(CK_CLASSID c) {
    return c == CKCID_2DENTITY || c == CKCID_MATERIAL || c == CKCID_MESH || c == CKCID_3DENTITY ||
           c == CKCID_GROUP || c == CKCID_PARAMETEROUT || c == CKCID_TEXTURE;
}

const XObjectPointerArray &list(CKContext *ctx, CK_CLASSID c) { return ctx->GetObjectListByType(c, TRUE); }

TimeManager *tt_time(CKContext *ctx) { return TimeManager::GetManager(ctx); }

void write_message(writer &w, CKMessage *m) {
    w.put(static_cast<int32_t>(m->GetMsgType()));
    w.put(id_of(m->GetSender()));
    w.put(static_cast<int32_t>(m->GetSendingType()));
    w.put(BtsCkAccess::message_recipient(m));
    const int n = m->GetParameterCount();
    w.put(static_cast<int32_t>(n));
    for (int i = 0; i < n; ++i) w.put(id_of(m->GetParameter(i)));
}
// A null source in the comparison form (fields that hold no padding; the format and 3D settings other than the
// position are fixed when the source is made).
constexpr size_t kSourceBytes = 4 * 4 + 5 * sizeof(float) + sizeof(VxVector);
void write_source(writer &w, const bmmo::sim::null_sound_source &s) {
    w.put(s.exists), w.put(s.type), w.put(s.play_position), w.put(s.playing);
    w.put(s.settings.m_Gain), w.put(s.settings.m_Eq), w.put(s.settings.m_Pitch), w.put(s.settings.m_Priority);
    w.put(s.settings.m_Pan), w.put(s.settings_3d.m_Position);
}

void skip_message(reader &r) {
    r.get<int32_t>();
    r.get<uint32_t>();
    r.get<int32_t>();
    r.get<uint32_t>();
    const int n = r.get<int32_t>();
    for (int i = 0; i < n && !r.bad; ++i) r.get<uint32_t>();
}

// An entity's scene-graph node: the scalars the render manager keeps per node, the parent and the children in order
// (as their entities' ids). The time stamp m_TimeFpsCalc is left out (wall clock of the renderer; the witness has it).
void write_node(writer &w, CKSceneGraphNode *n) {
    w.put(static_cast<uint8_t>(n ? 1 : 0));
    if (!n) return;
    w.put(n->m_Flags), w.put(n->m_Index), w.put(n->m_Bbox), w.put(n->m_Priority), w.put(n->m_MaxPriority);
    w.put(n->m_RenderContextMask), w.put(n->m_EntityMask), w.put(n->m_ChildToBeParsedCount);
    w.put(n->m_Parent ? id_of(reinterpret_cast<CKObject *>(n->m_Parent->m_Entity)) : 0u);
    w.put(n->m_Children.Size());
    for (int k = 0; k < n->m_Children.Size(); ++k)
        w.put(n->m_Children[k] ? id_of(reinterpret_cast<CKObject *>(n->m_Children[k]->m_Entity)) : 0u);
}
constexpr size_t kNodeFixed = 4 + 4 + sizeof(VxBbox) + 2 + 2 + 4 + 4 + 4 + 4;
// The node of write_node written back: its scalars, and its children in the stored order (the same children: a
// restore does not make or drop nodes, it puts back their order).
bool read_node(reader &r, CKSceneGraphNode *node, std::string &error) {
    if (r.get<uint8_t>() != (node ? 1 : 0)) {
        error = "a scene-graph node was made or dropped after the state";
        return false;
    }
    if (!node) return true;
    node->m_Flags = r.get<CKDWORD>(), node->m_Index = r.get<int>(), node->m_Bbox = r.get<VxBbox>();
    node->m_Priority = r.get<short>(), node->m_MaxPriority = r.get<short>();
    node->m_RenderContextMask = r.get<CKDWORD>(), node->m_EntityMask = r.get<CKDWORD>();
    node->m_ChildToBeParsedCount = r.get<int>();
    const uint32_t parent = r.get<uint32_t>();
    if (parent != (node->m_Parent ? id_of(reinterpret_cast<CKObject *>(node->m_Parent->m_Entity)) : 0u)) {
        error = "a scene-graph parent differs after the restore";
        return false;
    }
    const int kids = r.get<int>();
    if (kids != node->m_Children.Size()) {
        error = "a scene-graph node's children differ after the restore";
        return false;
    }
    std::vector<CKSceneGraphNode *> order;
    for (int k = 0; k < kids; ++k) {
        const uint32_t want = r.get<uint32_t>();
        CKSceneGraphNode *found = nullptr;
        for (int j = 0; j < kids && !found; ++j)
            if (node->m_Children[j] && id_of(reinterpret_cast<CKObject *>(node->m_Children[j]->m_Entity)) == want)
                found = node->m_Children[j];
        if (!found) {
            error = "a scene-graph node's children differ after the restore";
            return false;
        }
        order.push_back(found);
    }
    for (int k = 0; k < kids; ++k) node->m_Children[k] = order[k];
    return !r.bad;
}

void skip_node(reader &r) {
    if (!r.get<uint8_t>()) return;
    r.at += kNodeFixed;
    const int n = r.get<int>();
    r.at += static_cast<size_t>(n > 0 ? n : 0) * 4;
}

// Whether a child -> parent relation (0: no parent) has no cycle and no self-parent.
bool hierarchy_is_tree(const std::unordered_map<uint32_t, uint32_t> &parent) {
    for (auto &[id, p] : parent) {
        uint32_t at = p;
        for (size_t steps = 0; at; ++steps) {
            if (at == id || steps > parent.size()) return false;
            auto it = parent.find(at);
            at = it == parent.end() ? 0u : it->second;
        }
    }
    return true;
}

// A parameter's value read into `out` only when its size is the size of T (CKParameter::GetValue copies the value's
// own size, whatever the caller's buffer is). False, with `out` cleared, otherwise.
template <class T> bool value_of(CKParameter *p, T &out) {
    out = T{};
    const void *v = p ? p->GetReadDataPtr(FALSE) : nullptr;
    if (!v || p->GetDataSize() != static_cast<int>(sizeof(T))) return false;
    std::memcpy(&out, v, sizeof(T));
    return true;
}

// The dependency-option types (settings of Object Copy, Object Delete and the like) and structures: their save
// functions are not usable here. Both build their chunk with CreateCKStateChunk(nullptr), which picks the overload
// that copies a chunk and so reads a null one (CK2/src/CKCallbackFunctions.cpp, CKDependenciesSaver and CKStructSaver).
bool dependency_type(const CKGUID &g) {
    return g == CKPGUID_COPYDEPENDENCIES || g == CKPGUID_DELETEDEPENDENCIES || g == CKPGUID_SAVEDEPENDENCIES ||
           g == CKPGUID_REPLACEDEPENDENCIES;
}
bool unsaveable_type(const CKParameterTypeDesc *t) {
    return t && (dependency_type(t->Guid) || (t->dwFlags & CKPARAMETERTYPE_STRUCT));
}

// A type that owns heap memory its bytes only point to (a create or delete function) and has a save function: its
// value is carried through that function (collections, 2D curves). A structure's bytes are the ids of its member
// parameters (plain); the dependency options are settings no block changes at run time (assumption): not carried.
bool heap_type(CKParameter *p) {
    const CKParameterTypeDesc *t = p->GetParameterType();
    return t && (t->CreateDefaultFunction || t->DeleteFunction) && t->SaveLoadFunction && !unsaveable_type(t);
}

// The value through the type's save function, as the chunk's buffer (ids and sub-chunks included).
void save_value(CKParameter *p, bytes &out) {
    out.clear();
    if (p->GetGUID() == CKPGUID_OBJECTARRAY) {   // a collection: its ids, in order (the array the value points to)
        XObjectArray *a = nullptr;
        value_of(p, a);
        const int n = a ? a->Size() : -1;
        writer w{out};
        w.put(n);
        for (int k = 0; k < n; ++k) w.put(static_cast<uint32_t>((*a)[k]));
        return;
    }
    CKStateChunk *c = nullptr;
    p->GetParameterType()->SaveLoadFunction(p, &c, FALSE);
    if (!c) return;
    const int n = c->ConvertToBuffer(nullptr);
    out.resize(n > 0 ? static_cast<size_t>(n) : 0);
    if (n > 0) c->ConvertToBuffer(out.data());
    DeleteCKStateChunk(c);
}

// Back through the same function. It writes the parameter's own value (no copy into the destinations).
bool load_value(CKParameter *p, const uint8_t *data, uint32_t n) {
    if (p->GetGUID() == CKPGUID_OBJECTARRAY) {   // the ids written into the collection's own array
        XObjectArray *a = nullptr;
        value_of(p, a);
        int count = -1;
        if (n >= 4) std::memcpy(&count, data, 4);
        if (!a || count < 0 || n != 4u + 4u * static_cast<uint32_t>(count)) return false;
        a->Resize(count);
        for (int k = 0; k < count; ++k) {
            uint32_t id = 0;
            std::memcpy(&id, data + 4 + 4 * k, 4);
            (*a)[k] = static_cast<CK_ID>(id);
        }
        return true;
    }
    if (!n) return true;   // the type saved nothing: nothing to load
    CKStateChunk *c = CreateCKStateChunk(static_cast<CK_CLASSID>(0), nullptr);
    if (!c) return false;
    std::vector<uint8_t> copy(data, data + n);   // ConvertFromBuffer takes a writable buffer
    const bool ok = c->ConvertFromBuffer(copy.data()) != FALSE;
    if (ok) {
        c->StartRead();   // a chunk made from a buffer reads only once started (the load seeks its identifier)
        p->GetParameterType()->SaveLoadFunction(p, &c, TRUE);
    }
    if (c) DeleteCKStateChunk(c);
    return ok;
}

// A local whose bytes are an address or a buffer (set: not all zero) or a curve or object array of a type without a
// save function.
bool is_calculator(CKBehavior *b) {
    return b->IsUsingFunction() && b->GetPrototypeName() && !std::strcmp(b->GetPrototypeName(), "Calculator");
}

bool holds_opaque(CKBehavior *b) {
    if (!b->IsUsingFunction()) return false;
    for (int k = 0; k < b->GetLocalParameterCount(); ++k) {
        CKParameter *p = b->GetLocalParameter(k);
        if (!p || !(p->GetGUID() == CKPGUID_POINTER || p->GetGUID() == CKPGUID_VOIDBUF)) continue;
        const auto *v = static_cast<const uint8_t *>(p->GetReadDataPtr(FALSE));
        const int n = p->GetDataSize();
        for (int i = 0; v && i < n; ++i)
            if (v[i]) return true;
    }
    return false;
}

// The dependency-option values (their type's save function cannot be called, dependency_type): per parameter its
// flags and its per-class options, leaving out the ids in `skip`. Settings no block is known to change in play: a
// restore refuses when they differ (checked, not written).
void write_dependencies(const XObjectPointerArray &ps, bytes &out, const std::unordered_set<uint32_t> &skip) {
    out.clear();
    writer w{out};
    for (int i = 0; i < ps.Size(); ++i) {
        auto *p = static_cast<CKParameter *>(ps[i]);
        if (!dependency_type(p->GetGUID()) || skip.count(id_of(p))) continue;
        CKDependencies *d = nullptr;
        value_of(p, d);
        w.put(id_of(p)), w.put(d ? static_cast<int>(d->m_Flags) : -1), w.put(d ? d->Size() : -1);
        for (int k = 0; d && k < d->Size(); ++k) w.put((*d)[k]);
    }
}

// The blocks holding a set opaque local (holds_opaque), each with its kind of the table; a block of kind `constant`
// with the bytes of its opaque locals as they are (compared: the claim that they do not change is checked). A block
// of a prototype the table does not know makes the state unrestorable (`unrestorable` gets why, once).
void write_opaque(const XObjectPointerArray &bs, bytes &out, std::string &unrestorable) {
    out.clear();
    writer w{out};
    for (int i = 0; i < bs.Size(); ++i) {
        auto *b = static_cast<CKBehavior *>(bs[i]);
        if (!holds_opaque(b)) continue;
        const char *kind = opaque_kind(b->GetPrototypeName());
        const bool constant = kind && !std::strcmp(kind, "constant");
        w.put(id_of(b)), w.put(static_cast<uint8_t>(constant ? 1 : 0));
        if (constant)
            for (int k = 0; k < b->GetLocalParameterCount(); ++k) {
                CKParameter *p = b->GetLocalParameter(k);
                if (!p || !(p->GetGUID() == CKPGUID_POINTER || p->GetGUID() == CKPGUID_VOIDBUF)) continue;
                w.put(k);
                const void *v = p->GetReadDataPtr(FALSE);
                const size_t size = v && p->GetDataSize() > 0 ? static_cast<size_t>(p->GetDataSize()) : 0;
                if (true) {
                    // An address, or a buffer that may hold one (an Op block keeps its operation's function there): the
                    // state says whether it is set and how long it is; that the bytes are the ones this block first
                    // held is this process's to check.
                    static std::map<std::pair<uint32_t, int>, bytes> first;
                    const bytes raw(static_cast<const uint8_t *>(v), static_cast<const uint8_t *>(v) + size);
                    const bool set = std::any_of(raw.begin(), raw.end(), [](uint8_t x) { return x != 0; });
                    if (set) {
                        auto had = first.emplace(std::make_pair(id_of(b), k), raw).first;
                        if (had->second != raw && unrestorable.empty())
                            unrestorable = std::string("the constant state of the block ") +
                                           (b->GetPrototypeName() ? b->GetPrototypeName() : "?") + " (id " +
                                           std::to_string(id_of(b)) + ") changed";
                    }
                    const uint8_t flag[5] = {static_cast<uint8_t>(set ? 1 : 0), static_cast<uint8_t>(size), static_cast<uint8_t>(size >> 8),
                                             static_cast<uint8_t>(size >> 16), static_cast<uint8_t>(size >> 24)};
                    w.put_bytes(flag, sizeof(flag));
                } else {
                    w.put_bytes(v, size);
                }
            }
        if (is_calculator(b)) {   // its node stack as values (entry 1000): the verify sees one not parsed again
            std::vector<int> nodes(4 * 256);
            const int n = BtsCalculatorNodes(b, nodes.data(), 256);
            nodes.resize(4 * static_cast<size_t>(std::max(0, std::min(n, 256))));
            w.put(1000);
            w.put_bytes(nodes.data(), nodes.size() * sizeof(int));
            if (n > 256 && unrestorable.empty())
                unrestorable = "a Calculator's expression has more than 256 nodes";
        }
        w.put(-1);
        if (!kind && unrestorable.empty())
            unrestorable = std::string("the block ") + (b->GetPrototypeName() ? b->GetPrototypeName() : "?") + " (id " +
                           std::to_string(id_of(b)) + ") holds state no snapshot carries";
    }
}

// The entries of write_opaque's bytes for the blocks of kind `constant`: block id, the entry's bytes.
std::map<uint32_t, bytes> constant_entries(const bytes &part) {
    std::map<uint32_t, bytes> out;
    reader r{part};
    while (!r.bad && r.at < r.b.size()) {
        const uint32_t id = r.get<uint32_t>();
        const bool constant = r.get<uint8_t>() != 0;
        const size_t from = r.at;
        for (int k = r.get<int>(); k >= 0 && !r.bad; k = r.get<int>()) {
            uint32_t n = 0;
            r.get_bytes(n);
        }
        if (constant && !r.bad) out[id] = bytes(part.begin() + static_cast<std::ptrdiff_t>(from), part.begin() + static_cast<std::ptrdiff_t>(r.at));
    }
    return out;
}

// Per BeObject its attribute types (sorted: the object's table is a hash), per attribute type the objects that hold
// it, in order (Objects With Attribute iterates these lists), leaving out the ids in `skip`.
void write_attributes(CKContext *ctx, bytes &out, const std::unordered_set<uint32_t> &skip) {
    out.clear();
    writer w{out};
    const XObjectPointerArray &os = ctx->GetObjectListByType(CKCID_BEOBJECT, TRUE);
    for (int i = 0; i < os.Size(); ++i) {
        auto *b = static_cast<CKBeObject *>(os[i]);
        const int n = b->GetAttributeCount();
        if (!n || skip.count(id_of(b))) continue;
        std::vector<int> types;
        for (int k = 0; k < n; ++k) types.push_back(b->GetAttributeType(k));
        std::sort(types.begin(), types.end());
        w.put(id_of(b)), w.put(n);
        for (int t : types) w.put(t);
    }
    w.put(-1);
    CKAttributeManager *am = ctx->GetAttributeManager();
    const int types = am->GetAttributeCount();
    for (int t = 0; t < types; ++t)
        for (const XObjectPointerArray *l : {&am->GetAttributeListPtr(t), &am->GetGlobalAttributeListPtr(t)}) {
            int n = 0;
            for (int k = 0; k < l->Size(); ++k) n += skip.count(id_of((*l)[k])) ? 0 : 1;
            if (!n) continue;
            w.put(t), w.put(n);
            for (int k = 0; k < l->Size(); ++k)
                if (!skip.count(id_of((*l)[k]))) w.put(id_of((*l)[k]));
        }
}

// The picture parts and the class of their objects (derived classes included: target lights, target cameras).
struct picture_kind {
    int part;
    CK_CLASSID cid;
};
const picture_kind kPictureKinds[] = {{CK_MATERIALS, CKCID_MATERIAL}, {CK_LIGHTS, CKCID_LIGHT},
                                      {CK_CAMERAS, CKCID_CAMERA},     {CK_TEXTURES, CKCID_TEXTURE},
                                      {CK_SCENE_ENV, CKCID_SCENE},    {CK_MESHES, CKCID_MESH}};

// A mesh record starts with its geometry (the counts a raw write needs to be equal, which no restore changes:
// vertices, colours, faces, face indices, lines, weights); this many bytes of it. Its material channels follow (count,
// then per channel the material and whether it has texture coordinates of its own): drawing adds and removes them
// (TT Simple Shadow's pre-render callback puts its material on the floors under the ball as a channel), so a restore
// makes them again.
constexpr size_t kMeshHeader = 6 * 4;
size_t mesh_header_size(const uint8_t *, size_t n) { return n < kMeshHeader ? n + 1 : kMeshHeader; }
// The material channels of a stored record (material id, texture coordinates of its own), or false.
bool mesh_channels(const uint8_t *rec, size_t n, std::vector<std::pair<uint32_t, bool>> &out) {
    out.clear();
    int32_t count = 0;
    if (n < kMeshHeader + 4) return false;
    std::memcpy(&count, rec + kMeshHeader, 4);
    // no bound of its own: the count must fit the record (a mesh holds as many channels as its owner added)
    if (count < 0 || static_cast<size_t>(count) > (n - kMeshHeader - 4) / 8) return false;
    for (int c = 0; c < count; ++c) {
        uint32_t id = 0, uv = 0;
        std::memcpy(&id, rec + kMeshHeader + 4 + 8 * c, 4);
        std::memcpy(&uv, rec + kMeshHeader + 8 + 8 * c, 4);
        out.emplace_back(id, uv != 0);
    }
    return true;
}

template <class T> void put_array(writer &w, const XArray<T> &a) {
    if (a.Size()) w.b.insert(w.b.end(), reinterpret_cast<const uint8_t *>(a.Begin()),
                             reinterpret_cast<const uint8_t *>(a.Begin()) + a.Size() * sizeof(T));
}
template <class T> void get_array(reader &r, XArray<T> &a) {
    const size_t n = static_cast<size_t>(a.Size()) * sizeof(T);
    if (r.at + n > r.b.size()) {
        r.bad = true;
        return;
    }
    if (n) std::memcpy(a.Begin(), r.b.data() + r.at, n);
    r.at += n;
}

// Render callbacks (CK_CALLBACKS). A render object keeps its pre-render, render and post-render callbacks in a
// container it makes at the first one added and keeps, emptied, after the last one goes (RCKRenderObject, a protected
// member reached through a member pointer of a derived class); a mesh keeps two (its own and its sub-meshes').
// Scripts add and remove them in play: a particle system shows its particles by adding its drawing as a post-render
// callback of its entity (GeneralParticleSystem.cpp, ShowParticles), and a render object without a mesh is drawn, its
// extents and frustum flags updated, only while it has a container (RCK3dEntity::IsToBeRendered). A temporary
// callback lives until the next frame's start (RCKRenderManager::PreProcess) and is kept as such.
struct render_object_peek : RCKRenderObject {
    static CKCallbacksContainer *RCKRenderObject::*container() { return &render_object_peek::m_Callbacks; }
};
struct mesh_peek : RCKMesh {
    static CKCallbacksContainer *RCKMesh::*own() { return &mesh_peek::m_RenderCallbacks; }
    static CKCallbacksContainer *RCKMesh::*sub() { return &mesh_peek::m_SubMeshCallbacks; }
};
// A callback's function and argument as values that mean the same in another process of this build. The function:
// its distance from a function of this file (the engine is one executable). The argument: the CK object or the
// particle emitter it is; any other address gets a number that only this process can read back, and a state
// holding one is not for another process.
void pointer_anchor() {}
constexpr uint64_t kNoFunction = 0x8000000000000000ull;
struct pointer_codec {
    CKContext *ctx = nullptr;
    // by address: a block (its id), what a block's pointer local points to and a block local's own buffer (the
    // block's id, the local's index << 24)
    std::unordered_map<const void *, uint32_t> blocks, pointees, buffers;
    std::unordered_map<const void *, uint32_t> objects;   // every other object, made when an argument needs it
    bool objects_made = false;
    std::vector<void *> local;   // addresses known to this process only, by index
    std::unordered_map<const void *, uint32_t> local_index;
    int local_written = 0;       // codes written since the last capture began that only this process reads
};
pointer_codec g_codec;
// Before every capture, check and restore step that reads or writes a callback: the blocks and their locals as the
// world holds them now. Never inside a walk of an object list (GetObjectListByType hands out one shared array).
void codec_reset(CKContext *ctx) {
    g_codec.ctx = ctx;
    g_codec.blocks.clear(), g_codec.pointees.clear(), g_codec.buffers.clear(), g_codec.objects.clear();
    g_codec.objects_made = false;
    const XObjectPointerArray &bs = ctx->GetObjectListByType(CKCID_BEHAVIOR, TRUE);
    for (int i = 0; i < bs.Size(); ++i) {
        auto *b = static_cast<CKBehavior *>(bs[i]);
        const uint32_t id = static_cast<uint32_t>(b->GetID());
        g_codec.blocks.emplace(b, id);
        if (!b->IsUsingFunction()) continue;
        // a particle system keeps its emitter in local 0, whatever that local's type
        if (ParticleEmitter *em = BtsParticleEmitterOf(b)) g_codec.pointees.emplace(em, id);
        for (int k = 0; k < b->GetLocalParameterCount() && k < 255; ++k) {
            CKParameter *p = b->GetLocalParameter(k);
            if (!p) continue;
            if (p->GetGUID() == CKPGUID_VOIDBUF && p->GetReadDataPtr(FALSE))   // the buffer itself (TT Sky's struct)
                g_codec.buffers.emplace(p->GetReadDataPtr(FALSE), id | static_cast<uint32_t>(k) << 24);
            if (p->GetGUID() != CKPGUID_POINTER || p->GetDataSize() < static_cast<int>(sizeof(void *))) continue;
            void *v = nullptr;
            std::memcpy(&v, p->GetReadDataPtr(FALSE), sizeof(v));
            if (v) g_codec.pointees.emplace(v, id | static_cast<uint32_t>(k) << 24);
        }
    }
}
uint64_t function_code(const void *fn) {
    if (!fn) return kNoFunction;
    return static_cast<uint64_t>(reinterpret_cast<intptr_t>(fn) - reinterpret_cast<intptr_t>(&pointer_anchor));
}
void *function_of(uint64_t code) {
    if (code == kNoFunction) return nullptr;
    return reinterpret_cast<void *>(reinterpret_cast<intptr_t>(&pointer_anchor) + static_cast<intptr_t>(code));
}
uint64_t argument_code(const void *arg) {
    if (!arg) return 0;
    if (auto e = g_codec.pointees.find(arg); e != g_codec.pointees.end()) return 2ull << 56 | e->second;
    // a block's id passed as the argument (many callbacks take `(void *) beh->GetID()`): a number, not an address
    if (const uintptr_t v = reinterpret_cast<uintptr_t>(arg); v < (1u << 24) && g_codec.ctx && g_codec.ctx->GetObject(static_cast<CK_ID>(v)))
        return 4ull << 56 | v;
    if (auto e = g_codec.blocks.find(arg); e != g_codec.blocks.end()) return 1ull << 56 | e->second;
    if (auto e = g_codec.buffers.find(arg); e != g_codec.buffers.end()) return 6ull << 56 | e->second;
    // a manager (its place among the context's managers is the build's)
    for (int i = 0; g_codec.ctx && i < g_codec.ctx->GetManagerCount(); ++i)
        if (g_codec.ctx->GetManager(i) == arg) return 5ull << 56 | static_cast<uint32_t>(i);
    // any other object: the id table is walked once (not an object list: a caller may be walking one)
    if (!g_codec.objects_made && g_codec.ctx) {
        g_codec.objects_made = true;
        CKObjectManager *om = g_codec.ctx->m_ObjectManager;
        for (int id = 1; id <= om->m_ObjectCount; ++id)
            if (om->m_Objects[id]) g_codec.objects.emplace(om->m_Objects[id], static_cast<uint32_t>(id));
    }
    if (auto o = g_codec.objects.find(arg); o != g_codec.objects.end()) return 1ull << 56 | o->second;
    // an address nothing here can name: only this process reads its number back (capture marks such a state)
    auto l = g_codec.local_index.find(arg);
    if (l == g_codec.local_index.end()) {
        l = g_codec.local_index.emplace(arg, static_cast<uint32_t>(g_codec.local.size())).first;
        g_codec.local.push_back(const_cast<void *>(arg));
    }
    ++g_codec.local_written;
    return 0xFEull << 56 | l->second;
}
void *argument_of(uint64_t code) {
    const uint32_t low = static_cast<uint32_t>(code);
    switch (code >> 56) {
        case 1: return g_codec.ctx ? g_codec.ctx->GetObject(low) : nullptr;
        case 2: {   // what local (low >> 24) of the block (low & 0xFFFFFF) points to
            CKObject *o = g_codec.ctx ? g_codec.ctx->GetObject(low & 0xFFFFFFu) : nullptr;
            auto *b = o && o->GetClassID() == CKCID_BEHAVIOR ? static_cast<CKBehavior *>(o) : nullptr;
            CKParameter *p = b && static_cast<int>(low >> 24) < b->GetLocalParameterCount() ? b->GetLocalParameter(static_cast<int>(low >> 24)) : nullptr;
            void *v = nullptr;
            if (p && p->GetDataSize() >= static_cast<int>(sizeof(v))) std::memcpy(&v, p->GetReadDataPtr(FALSE), sizeof(v));
            return v;
        }
        case 4: return reinterpret_cast<void *>(static_cast<uintptr_t>(low));
        case 6: {   // the buffer of local (low >> 24) of the block (low & 0xFFFFFF)
            CKObject *o = g_codec.ctx ? g_codec.ctx->GetObject(low & 0xFFFFFFu) : nullptr;
            auto *b = o && o->GetClassID() == CKCID_BEHAVIOR ? static_cast<CKBehavior *>(o) : nullptr;
            CKParameter *p = b && static_cast<int>(low >> 24) < b->GetLocalParameterCount() ? b->GetLocalParameter(static_cast<int>(low >> 24)) : nullptr;
            return p ? p->GetReadDataPtr(FALSE) : nullptr;
        }
        case 5: return g_codec.ctx && static_cast<int>(low) < g_codec.ctx->GetManagerCount() ? g_codec.ctx->GetManager(static_cast<int>(low)) : nullptr;
        case 0xFE: return low < g_codec.local.size() ? g_codec.local[low] : nullptr;
        default: return nullptr;
    }
}
void put_callbacks(writer &w, const CKCallbacksContainer *c) {
    w.put(static_cast<uint8_t>(c ? 1 : 0));
    if (!c) return;
    for (const XClassArray<VxCallBack> *list : {&c->m_PreCallBacks, &c->m_PostCallBacks}) {
        w.put(list->Size());
        for (int i = 0; i < list->Size(); ++i) {
            const VxCallBack &cb = (*list)[i];
            w.put(function_code(cb.callback)), w.put(argument_code(cb.argument));
            w.put(static_cast<int32_t>(cb.temp));
        }
    }
    w.put(static_cast<uint8_t>(c->m_Callback ? 1 : 0));
    if (c->m_Callback)
        w.put(function_code(c->m_Callback->callback)), w.put(argument_code(c->m_Callback->argument));
}
// A container made from its stored bytes (null when the object had none), the temporary callbacks registered with the
// render manager as the container's own calls register them.
// The stored callbacks (after the presence byte) added to an empty container.
void fill_callbacks(reader &r, CKCallbacksContainer *c, CKRenderManager *rm) {
    for (int pre = 1; pre >= 0; --pre) {
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            void *fn = function_of(r.get<uint64_t>()), *arg = argument_of(r.get<uint64_t>());
            const CKBOOL temp = r.get<int32_t>();
            if (pre) c->AddPreCallback(fn, arg, temp, rm);
            else c->AddPostCallback(fn, arg, temp, rm);
        }
    }
    if (r.get<uint8_t>()) {
        void *fn = function_of(r.get<uint64_t>()), *arg = argument_of(r.get<uint64_t>());
        c->SetCallBack(fn, arg);
    }
}
CKCallbacksContainer *make_callbacks(reader &r, CKRenderManager *rm) {
    if (!r.get<uint8_t>()) return nullptr;
    auto *c = new CKCallbacksContainer();
    fill_callbacks(r, c, rm);
    return c;
}
// The record of one object: its containers in a fixed order (a render object's; a mesh's own and sub-meshes').
void callbacks_record(CKObject *o, bytes &out) {
    out.clear();
    writer w{out};
    if (CKIsChildClassOf(o, CKCID_MESH)) {
        auto *m = static_cast<RCKMesh *>(o);
        put_callbacks(w, m->*mesh_peek::own()), put_callbacks(w, m->*mesh_peek::sub());
    } else {
        put_callbacks(w, static_cast<RCKRenderObject *>(o)->*render_object_peek::container());
    }
}

// A render context keeps three callback containers of its own (pre-render, which also holds the post-render
// callbacks drawn before the transparent objects; post-render; post-sprite: RCKRenderContext, CKRenderContext.cpp
// AddPreRenderCallBack .. AddPostSpriteRenderCallBack). Scripts add and remove permanent ones in play (Bitmap Text
// Display, Display Progression Bar) and temporary ones every frame (TT Simple Shadow, Camera Color Filter). The class
// is not reachable from here (its header needs the render engine's sources), so the containers are found through
// the render manager's public record of temporary callbacks: a probe is added to each as a temporary callback, its
// record names the container, and the probe and its record are taken away again at once.
void render_context_probe(CKRenderContext *, void *) {}
int g_render_context_probe_tag = 0;
bool render_context_containers(CKContext *ctx, CKRenderContext *rc, CKCallbacksContainer *out[3]) {
    auto *rm = static_cast<RCKRenderManager *>(ctx->GetRenderManager());
    if (!rm || !rc) return false;
    void *const fn = reinterpret_cast<void *>(&render_context_probe), *const tag = &g_render_context_probe_tag;
    const int pre0 = rm->m_TemporaryPreRenderCallbacks.Size(), post0 = rm->m_TemporaryPostRenderCallbacks.Size();
    rc->AddPreRenderCallBack(render_context_probe, tag, TRUE);
    rc->AddPostRenderCallBack(render_context_probe, tag, TRUE, TRUE);
    rc->AddPostSpriteRenderCallBack(render_context_probe, tag, TRUE);
    out[0] = out[1] = out[2] = nullptr;
    if (rm->m_TemporaryPreRenderCallbacks.Size() == pre0 + 1 && rm->m_TemporaryPostRenderCallbacks.Size() == post0 + 2) {
        const VxCallBack &a = rm->m_TemporaryPreRenderCallbacks[pre0];
        const VxCallBack &b = rm->m_TemporaryPostRenderCallbacks[post0], &c = rm->m_TemporaryPostRenderCallbacks[post0 + 1];
        if (a.argument == fn && a.arg2 == tag && b.argument == fn && b.arg2 == tag && c.argument == fn && c.arg2 == tag)
            out[0] = static_cast<CKCallbacksContainer *>(a.callback), out[1] = static_cast<CKCallbacksContainer *>(b.callback),
            out[2] = static_cast<CKCallbacksContainer *>(c.callback);
    }
    rc->RemovePreRenderCallBack(render_context_probe, tag);
    rc->RemovePostRenderCallBack(render_context_probe, tag);
    rc->RemovePostSpriteRenderCallBack(render_context_probe, tag);
    rm->m_TemporaryPreRenderCallbacks.Resize(pre0);
    rm->m_TemporaryPostRenderCallbacks.Resize(post0);
    return out[0] && out[1] && out[2] && out[0] != out[1] && out[1] != out[2] && out[0] != out[2];
}

}  // namespace

const char *ck_part_name(int part) { return part >= 0 && part < CK_PART_COUNT ? kPartNames[part] : "?"; }
int ck_part_of(const std::string &name) {
    for (int p = 0; p < CK_PART_COUNT; ++p)
        if (name == kPartNames[p]) return p;
    return -1;
}
bool ck_part_compared(int part) { return part != CK_2D_DERIVED; }
bool ck_part_omittable(int part) {
    return part >= 0 && part < CK_PART_COUNT && part != CK_ATTRIBUTES && part != CK_OPAQUE && part != CK_2D_DERIVED &&
           part != CK_DEPENDENCIES && part != CK_OBJECTS && part != CK_ALLOCATOR;
}
bool ck_options::omits(int part) const { return std::find(omit.begin(), omit.end(), part) != omit.end(); }

ck_state::ck_state() = default;

ck_state::~ck_state() {
    for (CKMessage *m : messages) m->Release();
}

uint64_t ck_state::object_entry(uint32_t id) const {
    auto it = std::lower_bound(object_diff.begin(), object_diff.end(), std::make_pair(id, uint64_t(0)),
                               [](const auto &a, const auto &b) { return a.first < b.first; });
    if (it != object_diff.end() && it->first == id) return it->second;
    return id < base->objects.size() ? base->objects[id] : 0;
}

size_t ck_state::size() const {
    size_t n = object_diff.size() * 12 + messages.size() * sizeof(void *) + scripts.block.size();
    for (const bytes &p : parts) n += p.size();
    return n;
}

}  // namespace bts_ss

using namespace bts_ss;

// ------------------------------------------------------------------------------------------------- capture

// ck_state::initial_conditions of the world, leaving out the objects in `skip`.
uint64_t BtsCkAccess::initial_conditions(CKContext *ctx, const std::unordered_set<uint32_t> &skip) {
    std::vector<std::pair<uint64_t, uint64_t>> all;   // (scene id << 32 | object id, chunk address ^ size)
    const XObjectPointerArray &ss = ctx->GetObjectListByType(CKCID_SCENE, TRUE);
    for (int i = 0; i < ss.Size(); ++i) {
        auto *scene = static_cast<CKScene *>(ss[i]);
        for (CKSODHashIt it = scene->m_SceneObjects.Begin(); it != scene->m_SceneObjects.End(); ++it) {
            const uint32_t id = static_cast<uint32_t>(it.GetKey());
            CKStateChunk *c = (*it).m_InitialValue;
            if (!c || skip.count(id)) continue;
            // The chunk's content (its size and checksum), computed once per chunk: a chunk is replaced, never
            // edited, so the same address and size hold the same content.
            static std::unordered_map<uint64_t, uint64_t> seen;
            const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(c)) * 31 + static_cast<uint64_t>(c->GetDataSize());
            auto have = seen.find(key);
            if (have == seen.end())
                have = seen.emplace(key, static_cast<uint64_t>(c->GetDataSize()) << 32 | c->ComputeCRC(0)).first;
            all.emplace_back(static_cast<uint64_t>(id_of(scene)) << 32 | id, have->second);
        }
    }
    std::sort(all.begin(), all.end());
    return fnv64(all.data(), all.size() * sizeof(all[0]));
}


namespace {
// Where the blocks and the values a state saves in ways of their own are looked for.
const XObjectPointerArray &special_blocks(CKContext *ctx, script_source *scripts) {
    return scripts ? scripts->blocks() : list(ctx, CKCID_BEHAVIOR);
}
const XObjectPointerArray &special_values(CKContext *ctx, script_source *scripts) {
    return scripts ? scripts->values() : list(ctx, CKCID_PARAMETER);
}
bool plain_value(CKParameter *p) { return !dependency_type(p->GetGUID()) && !heap_type(p) && !opaque(p->GetGUID()); }
}  // namespace

void BtsCkAccess::capture_scripts(CKContext *ctx, ck_state &s) {
    {
        writer w{s.parts[CK_BEHAVIOURS]};
        const XObjectPointerArray &bs = list(ctx, CKCID_BEHAVIOR);
        w.put(bs.Size());
        for (int i = 0; i < bs.Size(); ++i) {
            auto *b = static_cast<CKBehavior *>(bs[i]);
            w.put(id_of(b)), w.put(b->m_Flags), w.put(b->m_LastExecutionTime);
            w.put(b->m_InputArray.Size());
            for (int k = 0; k < b->m_InputArray.Size(); ++k) w.put(b->m_InputArray[k]->GetObjectFlags());
            w.put(b->m_OutputArray.Size());
            for (int k = 0; k < b->m_OutputArray.Size(); ++k) w.put(b->m_OutputArray[k]->GetObjectFlags());
            const int delayed = b->m_GraphData ? b->m_GraphData->m_Links.Size() : -1;
            w.put(delayed);
            for (int k = 0; k < delayed; ++k) w.put(id_of(b->m_GraphData->m_Links[k]));
        }
    }
    {
        writer w{s.parts[CK_LINKS]};
        const XObjectPointerArray &ls = list(ctx, CKCID_BEHAVIORLINK);
        w.put(ls.Size());
        for (int i = 0; i < ls.Size(); ++i) {
            auto *l = static_cast<CKBehaviorLink *>(ls[i]);
            w.put(id_of(l)), w.put(l->m_ActivationDelay), w.put(l->m_InitialActivationDelay), w.put(l->m_OldFlags);
        }
    }
    // Plain values as bytes. A type with a save function (it owns heap memory: its bytes are an address) goes through
    // that function (CK_HEAP_PARAMS); the opaque types are the blocks' business (CK_OPAQUE).
    writer w{s.parts[CK_PARAMS]};
    const XObjectPointerArray &ps = list(ctx, CKCID_PARAMETER);
    for (int i = 0; i < ps.Size(); ++i) {
        auto *p = static_cast<CKParameter *>(ps[i]);
        if (!plain_value(p)) continue;
        w.put(id_of(p));
        w.put_bytes(p->m_Buffer, p->m_Buffer && p->m_Size > 0 ? static_cast<size_t>(p->m_Size) : 0);
    }
}

void BtsCkAccess::capture(CKContext *ctx, ck_state &s, std::shared_ptr<const ck_baseline> &base,
                          script_source *scripts) {
    codec_reset(ctx);
    g_codec.local_written = 0;
    // A callback argument nothing can name (argument_code) would be another process's address in a state read from a
    // file: such a state is for no restore.
    struct mark_local {
        ck_state &s;
        ~mark_local() {
            if (g_codec.local_written && s.unrestorable.empty())
                s.unrestorable = "a render callback's argument is known to its own process only";
        }
    } mark{s};
    CKObjectManager *om = ctx->m_ObjectManager;
    // The object set: one pass over the id table (ids 1..m_ObjectCount).
    std::vector<uint64_t> objects(static_cast<size_t>(om->m_ObjectCount) + 1, 0);
    for (int id = 1; id <= om->m_ObjectCount; ++id) objects[id] = entry_of(om->m_Objects[id]);
    std::shared_ptr<ck_baseline> fresh;   // the baseline this capture makes (the engine's first state)
    if (!base) {
        auto b = std::make_shared<ck_baseline>();
        fresh = b;
        b->objects = objects;
        b->class_lists.resize(om->m_ClassLists.Size());
        for (int c = 0; c < om->m_ClassLists.Size(); ++c)
            for (int k = 0; k < om->m_ClassLists[c].Size(); ++k) b->class_lists[c].push_back(om->m_ClassLists[c][k]);
        for (int k = 0; k < om->m_DynamicObjects.Size(); ++k) b->dynamic.push_back(om->m_DynamicObjects[k]);
        base = b;
    }
    s.base = base;
    s.object_count = om->m_ObjectCount;
    s.object_diff.clear();
    s.names.clear();
    for (uint32_t id = 1; id < objects.size(); ++id) {
        const uint64_t was = id < base->objects.size() ? base->objects[id] : 0;
        if (objects[id] != was) s.object_diff.emplace_back(id, objects[id]);
        if (objects[id] && !same_object(objects[id], was))
            s.names.emplace_back(id, om->m_Objects[id]->GetName() ? om->m_Objects[id]->GetName() : "");
    }
    for (uint32_t id = static_cast<uint32_t>(objects.size()); id < base->objects.size(); ++id)
        if (base->objects[id]) s.object_diff.emplace_back(id, 0);
    {
        writer w{s.parts[CK_OBJECTS]};
        w.put(s.object_count);
        for (auto &[id, e] : s.object_diff) w.put(id), w.put(e);
    }
    {   // allocator: each list as the length it shares with the baseline's and the rest
        writer w{s.parts[CK_ALLOCATOR]};
        auto put_list = [&](const uint32_t *ids, int n, const std::vector<uint32_t> &was) {
            int same = 0;
            while (same < n && same < static_cast<int>(was.size()) && ids[same] == was[same]) ++same;
            w.put(n), w.put(same);
            for (int k = same; k < n; ++k) w.put(ids[k]);
        };
        w.put(om->m_FreeObjectIDs.Size());
        for (int k = 0; k < om->m_FreeObjectIDs.Size(); ++k) w.put(static_cast<uint32_t>(om->m_FreeObjectIDs[k]));
        w.put(om->m_ClassLists.Size());
        static const std::vector<uint32_t> none;
        for (int c = 0; c < om->m_ClassLists.Size(); ++c)
            put_list(reinterpret_cast<const uint32_t *>(om->m_ClassLists[c].Begin()), om->m_ClassLists[c].Size(),
                     c < static_cast<int>(base->class_lists.size()) ? base->class_lists[c] : none);
        put_list(reinterpret_cast<const uint32_t *>(om->m_DynamicObjects.Begin()), om->m_DynamicObjects.Size(),
                 base->dynamic);
    }
    {
        writer w{s.parts[CK_TIME]};
        CKTimeManager *tm = ctx->GetTimeManager();
        // m_LastTime, m_CurrentTime, m_DeltaTimeFree and the chronometers are wall clock: live, not carried.
        w.put(tm->m_MainTickCount), w.put(tm->m_PlayTime), w.put(tm->m_DeltaTime), w.put(tm->m_LimitFrameRate);
        w.put(tm->m_LimitBehRate), w.put(tm->m_MaximumDeltaTime), w.put(tm->m_MinimumDeltaTime);
        w.put(tm->m_LimitOptions), w.put(tm->m_LimitFPSDeltaTime), w.put(tm->m_LimitBehDeltaTime);
        w.put(tm->m_Paused), w.put(tm->m_TimeScaleFactor);
    }
    {
        writer w{s.parts[CK_TT_TIME]};
        TimeManager *tt = tt_time(ctx);
        w.put(static_cast<uint8_t>(tt ? 1 : 0));
        if (tt) w.put(tt->m_Timing), w.put(tt->m_Time);
    }
    if (scripts) scripts->image.Save(s.scripts);
    else capture_scripts(ctx, s);
    {
        writer x{s.parts[CK_EXTRA]};
        writer sh{s.parts[CK_SHADOW]};
        writer pa{s.parts[CK_PARTICLES]};
        writer sk{s.parts[CK_SKY]};
        XArray<CKBYTE> emitter;
        const XObjectPointerArray &bs = special_blocks(ctx, scripts);
        for (int i = 0; i < bs.Size(); ++i) {
            auto *b = static_cast<CKBehavior *>(bs[i]);
            if (ParticleEmitter *em = BtsParticleEmitterOf(b)) {
                const bool known = BtsEmitterSave(em, emitter);
                pa.put(id_of(b));
                pa.put_bytes(emitter.Begin(), known ? static_cast<size_t>(emitter.Size()) : 0);
            }
            if (b->IsUsingFunction() && b->GetPrototypeGuid() == kTTShadowGuid) {
                BtsShadowImage image;
                BtsShadowGet(b, &image);
                sh.put(id_of(b));
                write_shadow(sh, image);
            }
            if (b->IsUsingFunction() && b->GetPrototypeGuid() == kTTSkyGuid) {
                BtsSkyImage image;
                BtsSkyGet(b, &image);
                sk.put(id_of(b));
                write_sky(sk, image);
            }
            if (b->IsUsingFunction() && b->GetPrototypeGuid() == kTTExtraGuid) {
                // the accessor returns the list's length and fills at most the room it is given
                std::vector<TTExtraNode> nodes(static_cast<size_t>(std::max(0, TTExtraListGet(b, nullptr, 0))));
                const int n = std::min(TTExtraListGet(b, nodes.data(), static_cast<int>(nodes.size())),
                                       static_cast<int>(nodes.size()));
                x.put(id_of(b)), x.put(n);
                for (int k = 0; k < n; ++k)
                    x.put(nodes[k].ball), x.put(nodes[k].position), x.put(nodes[k].force), x.put(nodes[k].flag);
            }
        }
    }
    {
        writer h{s.parts[CK_HEAP_PARAMS]};
        bytes chunk;
        const XObjectPointerArray &ps = special_values(ctx, scripts);
        for (int i = 0; i < ps.Size(); ++i) {
            auto *p = static_cast<CKParameter *>(ps[i]);
            if (dependency_type(p->GetGUID()) || !heap_type(p)) continue;
            save_value(p, chunk);
            h.put(id_of(p));
            h.put_bytes(chunk.data(), chunk.size());
        }
    }
    write_opaque(special_blocks(ctx, scripts), s.parts[CK_OPAQUE], s.unrestorable);
    {   // groups: members in order (each member's group bit follows from the list)
        writer w{s.parts[CK_GROUPS]};
        const XObjectPointerArray &gs = list(ctx, CKCID_GROUP);
        w.put(gs.Size());
        for (int i = 0; i < gs.Size(); ++i) {
            auto *g = static_cast<CKGroup *>(gs[i]);
            const int n = g->GetObjectCount();
            w.put(id_of(g)), w.put(n);
            for (int k = 0; k < n; ++k) w.put(id_of(g->GetObject(k)));
        }
    }
    write_attributes(ctx, s.parts[CK_ATTRIBUTES], {});
    s.initial_conditions = initial_conditions(ctx, {});
    write_dependencies(special_values(ctx, scripts), s.parts[CK_DEPENDENCIES], {});
    {
        writer w{s.parts[CK_BEOBJECTS]};
        const XObjectPointerArray &os = list(ctx, CKCID_BEOBJECT);
        w.put(os.Size());
        for (int i = 0; i < os.Size(); ++i) {
            auto *b = static_cast<CKBeObject *>(os[i]);
            w.put(id_of(b)), w.put(b->m_Waiting), w.put(b->m_Priority), w.put(b->m_LastExecutionTime);
            const int n = b->m_LastFrameMessages ? b->m_LastFrameMessages->Size() : 0;
            w.put(n);
            for (int k = 0; k < n; ++k) {
                CKMessage *m = (*b->m_LastFrameMessages)[k];
                write_message(w, m);
                m->AddRef();
                s.messages.push_back(m);
            }
        }
    }
    {
        writer w{s.parts[CK_MESSAGES]};
        CKMessageManager *mm = ctx->GetMessageManager();
        const int types = mm->GetMessageTypeCount();
        w.put(types);
        for (int t = 0; t < types; ++t) {
            CKWaitingObjectArray *a = mm->m_MsgWaitingList ? mm->m_MsgWaitingList[t] : nullptr;
            const int n = a && a->Size() ? a->Size() : -1;   // no list and an empty one wait for the same: nothing
            w.put(n);
            for (int k = 0; k < n; ++k) {
                const CKWaitingObject &o = (*a)[k];
                w.put(id_of(o.m_BeObject)), w.put(id_of(o.m_Behavior)), w.put(id_of(o.m_Output));
            }
        }
        w.put(mm->m_ReceivedMsgThisFrame.Size());
        for (int k = 0; k < mm->m_ReceivedMsgThisFrame.Size(); ++k) {
            CKMessage *m = mm->m_ReceivedMsgThisFrame[k];
            write_message(w, m);
            m->AddRef();
            s.messages.push_back(m);
        }
        w.put(mm->m_LastFrameObjects.Size());
        for (int k = 0; k < mm->m_LastFrameObjects.Size(); ++k) w.put(id_of(mm->m_LastFrameObjects[k]));
    }
    {
        writer w{s.parts[CK_BEHMANAGER]};
        CKBehaviorManager *bm = ctx->GetBehaviorManager();
        w.put(bm->m_BeObjects.Size());
        for (int k = 0; k < bm->m_BeObjects.Size(); ++k) w.put(id_of(bm->m_BeObjects[k]));
        w.put(bm->m_Behaviors.Size());
        for (int k = 0; k < bm->m_Behaviors.Size(); ++k) w.put(id_of(bm->m_Behaviors[k]));
        // The hash table's order is its layout, not state: written sorted by key.
        std::vector<std::pair<uint32_t, int>> next;
        for (BeObjectTableIt it = bm->m_BeObjectNextFrame.Begin(); it != bm->m_BeObjectNextFrame.End(); ++it)
            next.emplace_back(static_cast<uint32_t>(it.GetKey()), *it);
        std::sort(next.begin(), next.end());
        w.put(static_cast<int>(next.size()));
        for (auto &[k, v] : next) w.put(k), w.put(v);
    }
    {
        writer w{s.parts[CK_SCENES]};
        const XObjectPointerArray &ss = list(ctx, CKCID_SCENE);
        w.put(ss.Size());
        for (int i = 0; i < ss.Size(); ++i) {
            auto *scene = static_cast<CKScene *>(ss[i]);
            std::vector<std::pair<uint32_t, CKDWORD>> descs;
            for (CKSODHashIt it = scene->m_SceneObjects.Begin(); it != scene->m_SceneObjects.End(); ++it)
                descs.emplace_back(static_cast<uint32_t>(it.GetKey()), (*it).m_Flags);
            std::sort(descs.begin(), descs.end());
            w.put(id_of(scene)), w.put(static_cast<int>(descs.size()));
            for (auto &[id, f] : descs) w.put(id), w.put(f);
        }
    }
    {
        writer w{s.parts[CK_ARRAYS]};
        const XObjectPointerArray &as = list(ctx, CKCID_DATAARRAY);
        w.put(as.Size());
        for (int i = 0; i < as.Size(); ++i) {
            auto *a = static_cast<CKDataArray *>(as[i]);
            const int cols = a->GetColumnCount(), rows = a->GetRowCount();
            w.put(id_of(a)), w.put(cols), w.put(rows);
            for (int c = 0; c < cols; ++c) {
                w.put(static_cast<int>(a->GetColumnType(c)));
                // A parameter cell's bytes are written back raw: a type whose bytes point at memory it owns (or an
                // opaque one) would get an address the restore does not make. None is seen; one marks the state.
                if (a->GetColumnType(c) != CKARRAYTYPE_PARAMETER || !s.unrestorable.empty()) continue;
                const CKGUID g = a->GetColumnParameterGuid(c);
                const CKParameterTypeDesc *t = ctx->GetParameterManager()->GetParameterTypeDescription(g);
                if (opaque(g) || !t || t->DeleteFunction)   // a delete function frees memory the bytes point at
                    s.unrestorable = std::string("the data array ") + (a->GetName() ? a->GetName() : "?") +
                                     " has a column whose cells hold memory no snapshot carries";
            }
            for (int r = 0; r < rows; ++r)
                for (int c = 0; c < cols; ++c) {
                    const CKUINTPTR v = (*a->m_DataMatrix[r])[c];
                    switch (a->GetColumnType(c)) {
                        case CKARRAYTYPE_STRING: {
                            const char *t = reinterpret_cast<const char *>(v);
                            w.put(static_cast<uint8_t>(t ? 1 : 0));
                            w.put_bytes(t ? t : "", t ? std::strlen(t) : 0);
                            break;
                        }
                        case CKARRAYTYPE_PARAMETER: {
                            auto *p = reinterpret_cast<CKParameter *>(v);
                            w.put(id_of(p));
                            if (p) w.put_bytes(p->m_Buffer, p->m_Buffer ? static_cast<size_t>(p->m_Size) : 0);
                            break;
                        }
                        case CKARRAYTYPE_OBJECT: w.put(static_cast<uint32_t>(v)); break;   // a CK id
                        default: w.put(static_cast<uint32_t>(v)); break;                   // int or float bits
                    }
                }
        }
    }
    {
        writer w{s.parts[CK_ENTITIES]};
        const XObjectPointerArray &es = list(ctx, CKCID_3DENTITY);
        w.put(es.Size());
        for (int i = 0; i < es.Size(); ++i) {
            auto *e = static_cast<RCK3dEntity *>(es[i]);
            w.put(id_of(e)), w.put(id_of(e->m_Parent));
            w.put(e->m_Children.Size());
            for (int k = 0; k < e->m_Children.Size(); ++k) w.put(id_of(e->m_Children[k]));
            w.put(e->m_LocalMatrix), w.put(e->m_WorldMatrix), w.put(e->m_InverseWorldMatrix);
            w.put(e->m_MoveableFlags), w.put(e->m_3dEntityFlags);
            w.put(e->m_LocalBoundingBox), w.put(e->m_WorldBoundingBox), w.put(e->m_HierarchicalBox);
            w.put(e->m_RenderExtents), w.put(id_of(reinterpret_cast<CKObject *>(e->m_CurrentMesh)));
            write_node(w, e->m_SceneGraphNode);
        }
    }
    {
        writer w{s.parts[CK_2D]};
        writer d{s.parts[CK_2D_DERIVED]};
        const XObjectPointerArray &es = list(ctx, CKCID_2DENTITY);
        w.put(es.Size());
        for (int i = 0; i < es.Size(); ++i) {
            auto *e = static_cast<RCK2dEntity *>(es[i]);
            w.put(id_of(e)), w.put(id_of(e->m_Parent)), w.put(id_of(e->m_Material));
            w.put(e->m_Children.Size());
            for (int k = 0; k < e->m_Children.Size(); ++k) w.put(id_of(e->m_Children[k]));
            w.put(e->m_Rect), w.put(e->m_SourceRect);
            d.put(id_of(e)), d.put(e->m_VtxPos), d.put(e->m_SrcRect);
            w.put(e->m_Flags), w.put(e->m_ZOrder);
            w.put(static_cast<uint8_t>(e->m_HomogeneousRect ? 1 : 0));
            if (e->m_HomogeneousRect) w.put(*e->m_HomogeneousRect);
        }
    }
    {
        writer w{s.parts[CK_RENDER]};
        auto *rm = static_cast<RCKRenderManager *>(ctx->GetRenderManager());
        w.put(static_cast<uint8_t>(rm ? 1 : 0));
        if (rm) {
            w.put(rm->m_MovedEntities.Size());
            for (int k = 0; k < rm->m_MovedEntities.Size(); ++k) w.put(id_of(rm->m_MovedEntities[k]));
            w.put(rm->m_Entities.Size());
            for (int k = 0; k < rm->m_Entities.Size(); ++k) w.put(id_of(rm->m_Entities[k]));
            write_node(w, &rm->m_SceneGraphRootNode);   // the top-level entities' nodes, in order
            // The transparent objects of the last draw, in order (render engines; empty in the headless engine). The
            // list outlives a draw: a node seen again keeps its place, new ones are appended, and the next draw sorts
            // the list with ties left in that order and drops the nodes it did not see (CKSceneGraph.cpp,
            // AddTransparentObject, SortTransparentObjects). Each listed node's INTRANSPARENTLIST flag is in its node
            // scalars (the entities part), so the list must be the state's for the flags to agree with it.
            const auto &t = rm->m_SceneGraphRootNode.m_TransparentObjects;
            w.put(t.Size());
            for (int k = 0; k < t.Size(); ++k) w.put(t[k].m_Node ? id_of(t[k].m_Node->m_Entity) : 0u);
            // The nodes' draw stamps that are not 0 (a node's m_TimeFpsCalc: 0 until a draw lists it; in the render
            // build the stamps no longer hold the wall-clock draw count, before_render / after_render).
            const XObjectPointerArray &es = list(ctx, CKCID_3DENTITY);
            int stamped = 0;
            for (int i = 0; i < es.Size(); ++i) {
                const CKSceneGraphNode *node = static_cast<RCK3dEntity *>(es[i])->m_SceneGraphNode;
                stamped += node && node->m_TimeFpsCalc;
            }
            w.put(stamped);
            for (int i = 0; i < es.Size(); ++i) {
                const CKSceneGraphNode *node = static_cast<RCK3dEntity *>(es[i])->m_SceneGraphNode;
                if (node && node->m_TimeFpsCalc) w.put(id_of(es[i])), w.put(node->m_TimeFpsCalc);
            }
        }
    }
    {
        writer w{s.parts[CK_SOUND]};
        const XObjectPointerArray &ws = list(ctx, CKCID_WAVESOUND);
        std::unordered_map<void *, uint32_t> by_source;
        w.put(ws.Size());
        for (int i = 0; i < ws.Size(); ++i) {
            auto *ws_ = static_cast<CKWaveSound *>(ws[i]);
            by_source[ws_->m_Source] = id_of(ws_);
            w.put(id_of(ws_)), w.put(ws_->m_State), w.put(ws_->m_AttachedObject), w.put(ws_->m_OldPosition);
            w.put(ws_->m_Position), w.put(ws_->m_Direction), w.put(ws_->m_FinalGain), w.put(ws_->m_FadeTime);
            w.put(ws_->m_CurrentTime), w.put(ws_->m_BufferPos), w.put(ws_->m_BufferSize), w.put(ws_->m_DataRead);
            w.put(ws_->m_DataToRead), w.put(ws_->m_DataPlayed), w.put(ws_->m_OldCursorPos), w.put(ws_->m_Duration);
            bmmo::sim::null_sound_source src;
            bmmo::sim::null_sound_source_get(ws_->m_Source, src);
            write_source(w, src);
            s.sources.push_back(src);
        }
        std::vector<bmmo::sim::null_sound_minion> minions;
        const bool have = bmmo::sim::null_sound_minions_get(ctx, minions);
        w.put(static_cast<int>(have ? minions.size() : -1));
        for (const auto &m : minions) {
            w.put(by_source.count(m.original_source) ? by_source[m.original_source] : 0u);
            w.put(m.entity), w.put(m.original_sound), w.put(m.position), w.put(m.direction), w.put(m.old_position);
            w.put(m.time_stamp);
            write_source(w, m.source);
            s.minions.push_back(m);
        }
    }
    {
        writer w{s.parts[CK_INPUT]};
        bmmo::sim::null_input_state in{};
        const bool have = bmmo::sim::null_input_state_get(ctx, in);
        w.put(static_cast<uint8_t>(have ? 1 : 0));
        if (have) w.put(in);
    }
    {   // render contexts: what scripts set on them directly (Set Fog, Set As Active Camera), kept by the context's
        // rendered scene and not by any CK object (RCKRenderContext::SetFogMode .. SetFogColor, SetAmbientLight,
        // AttachViewpointToCamera)
        writer w{s.parts[CK_RENDER_ENV]};
        const XObjectPointerArray &os = list(ctx, CKCID_RENDERCONTEXT);
        for (int i = 0; i < os.Size(); ++i) {
            auto *rc = static_cast<CKRenderContext *>(os[i]);
            w.put(id_of(rc)), w.put(rc->GetAmbientLight()), w.put(static_cast<int32_t>(rc->GetFogMode()));
            w.put(rc->GetFogStart()), w.put(rc->GetFogEnd()), w.put(rc->GetFogDensity()), w.put(rc->GetFogColor());
            w.put(id_of(rc->GetAttachedCamera()));
            CKCallbacksContainer *c[3];
            const bool found = render_context_containers(ctx, rc, c);
            w.put(static_cast<uint8_t>(found ? 1 : 0));
            for (int k = 0; found && k < 3; ++k) put_callbacks(w, c[k]);
        }
    }
    {   // render callbacks: the objects that keep a container (render objects, meshes), by id, in list order
        writer w{s.parts[CK_CALLBACKS]};
        bytes rec;
        for (CK_CLASSID cid : {CKCID_RENDEROBJECT, CKCID_MESH}) {
            const XObjectPointerArray &os = list(ctx, cid);
            for (int i = 0; i < os.Size(); ++i) {
                callbacks_record(os[i], rec);
                if (rec.size() <= (cid == CKCID_MESH ? 2u : 1u)) continue;   // no container
                w.put(id_of(os[i]));
                w.put_bytes(rec.data(), rec.size());
            }
        }
    }
    {   // picture state: the records that differ from the baseline's (a new baseline takes every record)
        bytes rec;
        for (const picture_kind &k : kPictureKinds) {
            writer w{s.parts[k.part]};
            const XObjectPointerArray &os = list(ctx, k.cid);
            for (int i = 0; i < os.Size(); ++i) {
                const uint32_t id = id_of(os[i]);
                picture_record(os[i], k.part, rec);
                if (fresh) fresh->picture[id] = rec;
                auto it = base->picture.find(id);
                if (it != base->picture.end() && it->second == rec) continue;
                w.put(id);
                w.put_bytes(rec.data(), rec.size());
            }
        }
    }
}

// ------------------------------------------------------------------------------------------------- census, witness

void BtsCkAccess::census(CKContext *ctx, ck_census &out) {
    out = ck_census{};
    std::map<std::string, ck_census::type_count> types;
    const XObjectPointerArray &ps = list(ctx, CKCID_PARAMETER);
    for (int i = 0; i < ps.Size(); ++i) {
        const CKParameterTypeDesc *t = static_cast<CKParameter *>(ps[i])->GetParameterType();
        if (!t || !(t->CreateDefaultFunction || t->DeleteFunction || t->SaveLoadFunction || t->CopyFunction)) continue;
        ck_census::type_count &c = types[t->TypeName.CStr() ? t->TypeName.CStr() : "?"];
        c.name = t->TypeName.CStr() ? t->TypeName.CStr() : "?";
        ++c.parameters;
        c.create = t->CreateDefaultFunction != nullptr, c.destroy = t->DeleteFunction != nullptr;
        c.save = t->SaveLoadFunction != nullptr && !t->Saver_Manager.IsValid(), c.copy = t->CopyFunction != nullptr;
    }
    for (auto &[n, c] : types) out.heap_types.push_back(c);
    std::map<std::string, int> blocks;
    const XObjectPointerArray &bs = list(ctx, CKCID_BEHAVIOR);
    for (int i = 0; i < bs.Size(); ++i) {
        auto *b = static_cast<CKBehavior *>(bs[i]);
        if (holds_opaque(b)) ++blocks[b->GetPrototypeName() ? b->GetPrototypeName() : "?"];
    }
    for (auto &[n, k] : blocks) out.opaque_blocks.emplace_back(n, k);
}

bool BtsCkAccess::deletions_pending(CKContext *ctx) {
    for (const auto &d : ctx->m_ObjectManager->m_DeferredDeletions)
        if (d.Size()) return true;
    return false;
}

namespace {
// The fixed rule for the objects whose CKSaveObjectState is not taken: those whose save reaches a parameter of a type
// whose save function is not usable (unsaveable_type): such a parameter itself, a BeObject with such an attribute
// parameter, a data array with such a column; and behaviours (below). Decided from the structure, never by catching a
// fault. (A chunk's padding is zeros since common patch 0009, so values of any size and string cells are witnessed.)
bool unsaveable(CKParameter *p) { return p && unsaveable_type(p->GetParameterType()); }
bool witness_skips(CKContext *ctx, CKObject *o) {
    if (CKIsChildClassOf(o, CKCID_PARAMETER)) {
        auto *p = static_cast<CKParameter *>(o);
        if (unsaveable(p)) return true;
        // The address or buffer local of a block the table calls handled holds addresses its handler makes again
        // elsewhere (a Calculator's node stack, a physics handle, a sky's entity): the handler's part of the
        // comparison form holds what they point at. Every other such parameter is witnessed.
        if (p->GetGUID() != CKPGUID_POINTER && p->GetGUID() != CKPGUID_VOIDBUF) return false;
        CKObject *owner = p->GetOwner();
        const char *kind = owner && owner->GetClassID() == CKCID_BEHAVIOR
                               ? opaque_kind(static_cast<CKBehavior *>(owner)->GetPrototypeName()) : nullptr;
        return kind && !std::strcmp(kind, "handled");
    }
    // A building block's memory save holds no run state (it returns before its locals), and a graph's holds its
    // sub-behaviours' local parameters, dependency options among them; the local parameters are witnessed as objects
    // of their own.
    if (o->GetClassID() == CKCID_BEHAVIOR) return true;
    if (o->GetClassID() == CKCID_DATAARRAY) {
        auto *a = static_cast<CKDataArray *>(o);
        CKParameterManager *pm = ctx->GetParameterManager();
        for (int c = 0; c < a->GetColumnCount(); ++c)
            if (a->GetColumnType(c) == CKARRAYTYPE_PARAMETER &&
                unsaveable_type(pm->GetParameterTypeDescription(a->GetColumnParameterGuid(c))))
                return true;
    }
    if (CKIsChildClassOf(o, CKCID_BEOBJECT)) {
        auto *b = static_cast<CKBeObject *>(o);
        for (int k = 0; k < b->GetAttributeCount(); ++k)
            if (unsaveable(b->GetAttributeParameterByIndex(k))) return true;
    }
    return false;
}

// A saved chunk as ConvertToBuffer lays it out: two header DWORDs, the data (a list of identifier sections, each
// [identifier, position of the next one or 0, ...]), then the id, sub-chunk and manager lists. Hashed per identifier
// section, so a difference can be named by the section the class's Save wrote it in.
void hash_sections(const std::vector<uint8_t> &buf, std::vector<std::pair<uint32_t, uint64_t>> &out) {
    const size_t dwords = buf.size() / 4;
    auto at = [&](size_t i) {
        uint32_t v = 0;
        std::memcpy(&v, buf.data() + 4 * i, 4);
        return v;
    };
    if (dwords < 2) {
        out.emplace_back(0xFFFFFFFFu, fnv64(buf.data(), buf.size()));
        return;
    }
    const size_t size = std::min<size_t>(at(1), dwords - 2);   // the data's length in DWORDs
    const uint8_t *data = buf.data() + 8;
    out.emplace_back(0xFFFFFFFEu, fnv64(buf.data(), 8));          // the header: versions and size
    size_t pos = 0;
    for (int guard = 0; size >= 2 && guard < 4096; ++guard) {
        const size_t next = at(2 + pos + 1);
        const size_t end = next > pos && next <= size ? next : size;
        out.emplace_back(at(2 + pos), fnv64(data + 4 * pos, 4 * (end - pos)));
        if (end == size || next <= pos) break;
        pos = next;
    }
    out.emplace_back(0xFFFFFFFFu, fnv64(data + 4 * size, buf.size() - 8 - 4 * size));   // the id and chunk lists
}
}  // namespace

void BtsCkAccess::witness(CKContext *ctx, ck_witness &out) {
    out = ck_witness{};
    CKObjectManager *om = ctx->m_ObjectManager;
    std::vector<uint8_t> buf;
    for (int id = 1; id <= om->m_ObjectCount; ++id) {
        CKObject *o = om->m_Objects[id];
        if (!o) continue;
        if (witness_skips(ctx, o)) {
            ++out.skipped;
            continue;
        }
        // A 3D entity's save sets a bit of its entity flags (seen: 0x00100000 on TT_Sky_Entity at the first save, by the
        // in-process check of the witness): the flags are put back, so taking the witness changes nothing.
        RCK3dEntity *entity = CKIsChildClassOf(o, CKCID_3DENTITY) ? static_cast<RCK3dEntity *>(o) : nullptr;
        const CKDWORD entity_flags = entity ? entity->m_3dEntityFlags : 0, moveable = entity ? entity->m_MoveableFlags : 0;
        CKStateChunk *c = CKSaveObjectState(o, CK_STATESAVE_ALL);
        if (entity) entity->m_3dEntityFlags = entity_flags, entity->m_MoveableFlags = moveable;
        buf.clear();
        if (c) {
            const int n = c->ConvertToBuffer(nullptr);
            buf.resize(n > 0 ? static_cast<size_t>(n) : 0);
            if (n > 0) c->ConvertToBuffer(buf.data());
            DeleteCKStateChunk(c);
        }
        out.chunks.emplace_back(static_cast<uint32_t>(id), fnv64(buf.data(), buf.size()));
        out.section_at.push_back(static_cast<uint32_t>(out.sections.size()));
        hash_sections(buf, out.sections);
    }
    out.section_at.push_back(static_cast<uint32_t>(out.sections.size()));
    // Every member of every 3D entity and its node, pointers as CK ids, arrays by their contents.
    writer w{out.entities};
    const XObjectPointerArray &es = list(ctx, CKCID_3DENTITY);
    for (int i = 0; i < es.Size(); ++i) {
        auto *e = static_cast<RCK3dEntity *>(es[i]);
        out.entity_at.emplace_back(id_of(e), out.entities.size());
        w.put(id_of(e)), w.put(e->GetObjectFlags()), w.put(id_of(e->m_Parent));
        w.put(e->m_Meshes.Size());
        for (int k = 0; k < e->m_Meshes.Size(); ++k) w.put(id_of(e->m_Meshes[k]));
        w.put(id_of(reinterpret_cast<CKObject *>(e->m_CurrentMesh))), w.put(e->m_Place);
        w.put(e->m_ObjectAnimations ? e->m_ObjectAnimations->Size() : -1);
        for (int k = 0; e->m_ObjectAnimations && k < e->m_ObjectAnimations->Size(); ++k)
            w.put(id_of((*e->m_ObjectAnimations)[k]));
        w.put(e->m_3dEntityFlags);
        w.put(static_cast<uint8_t>(e->m_LastFrameMatrix ? 1 : 0));
        if (e->m_LastFrameMatrix) w.put(*e->m_LastFrameMatrix);
        w.put(id_of(reinterpret_cast<CKObject *>(e->m_Skin)));
        w.put(e->m_LocalMatrix), w.put(e->m_WorldMatrix), w.put(e->m_MoveableFlags), w.put(e->m_InverseWorldMatrix);
        w.put(e->m_Children.Size());
        for (int k = 0; k < e->m_Children.Size(); ++k) w.put(id_of(e->m_Children[k]));
        w.put(e->m_LocalBoundingBox), w.put(e->m_WorldBoundingBox), w.put(e->m_HierarchicalBox), w.put(e->m_RenderExtents);
        const XObjectPointerArray &scenes = list(ctx, CKCID_SCENE);
        for (int k = 0; k < scenes.Size(); ++k)
            w.put(static_cast<uint8_t>(e->IsInScene(static_cast<CKScene *>(scenes[k])) ? 1 : 0));
        write_node(w, e->m_SceneGraphNode);
        if (e->m_SceneGraphNode) w.put(e->m_SceneGraphNode->m_TimeFpsCalc);
    }
}

std::string BtsCkAccess::compare_witness(CKContext *ctx, const ck_witness &a, const ck_witness &b, int *count) {
    constexpr int kNamed = 10;   // differences named in full; the rest are counted
    auto name = [&](uint32_t id) {
        CKObject *o = ctx->GetObject(id);
        std::string s = std::to_string(id) + " (" + (o ? CKClassIDToString(o->GetClassID()) : "gone") + " " +
                        (o && o->GetName() ? o->GetName() : "");
        if (o && CKIsChildClassOf(o, CKCID_PARAMETER)) {   // a parameter: its type and the block that owns it
            const CKParameterTypeDesc *t = static_cast<CKParameter *>(o)->GetParameterType();
            CKObject *owner = static_cast<CKParameter *>(o)->GetOwner();
            s += std::string(", type ") + (t && t->TypeName.CStr() ? t->TypeName.CStr() : "?");
            if (owner) {
                s += std::string(", of ") + (owner->GetName() ? owner->GetName() : "?");
                if (owner->GetClassID() == CKCID_BEHAVIOR && static_cast<CKBehavior *>(owner)->GetPrototypeName())
                    s += std::string(" [") + static_cast<CKBehavior *>(owner)->GetPrototypeName() + "]";
            }
        }
        return s + ")";
    };
    // the first section of object i of a and j of b that differs (identifiers as the class's Save writes them)
    auto section = [&](size_t i, size_t j) {
        const size_t a0 = a.section_at[i], a1 = a.section_at[i + 1], b0 = b.section_at[j], b1 = b.section_at[j + 1];
        size_t k = 0;
        while (a0 + k < a1 && b0 + k < b1 && a.sections[a0 + k] == b.sections[b0 + k]) ++k;
        const uint32_t ident = a0 + k < a1 ? a.sections[a0 + k].first : b0 + k < b1 ? b.sections[b0 + k].first : 0;
        char s[48];
        std::snprintf(s, sizeof(s), " section 0x%08x", ident);
        return std::string(s);
    };
    int objects = 0, entities = 0;
    std::string named;
    auto note = [&](const std::string &what) {
        if (objects + entities <= kNamed) named += (named.empty() ? "" : "; ") + what;
    };
    size_t i = 0, j = 0;
    while (i < a.chunks.size() || j < b.chunks.size()) {
        if (j == b.chunks.size() || (i < a.chunks.size() && a.chunks[i].first < b.chunks[j].first)) {
            ++objects, note(name(a.chunks[i].first) + " only in the first");
            ++i;
        } else if (i == a.chunks.size() || b.chunks[j].first < a.chunks[i].first) {
            ++objects, note(name(b.chunks[j].first) + " only in the second");
            ++j;
        } else {
            if (a.chunks[i].second != b.chunks[j].second) ++objects, note(name(a.chunks[i].first) + section(i, j));
            ++i, ++j;
        }
    }
    // The entity dump, entity by entity (independent of the chunks).
    auto slice = [](const ck_witness &w, size_t k) {
        const size_t from = w.entity_at[k].second;
        const size_t to = k + 1 < w.entity_at.size() ? w.entity_at[k + 1].second : w.entities.size();
        return std::make_pair(from, to);
    };
    if (a.entities != b.entities) {
        std::map<uint32_t, size_t> in_b;
        for (size_t k = 0; k < b.entity_at.size(); ++k) in_b[b.entity_at[k].first] = k;
        for (size_t k = 0; k < a.entity_at.size(); ++k) {
            auto it = in_b.find(a.entity_at[k].first);
            if (it == in_b.end()) {
                ++entities, note("3D entity dump of " + name(a.entity_at[k].first) + " only in the first");
                continue;
            }
            const auto x = slice(a, k), y = slice(b, it->second);
            const size_t n = x.second - x.first, m = y.second - y.first;
            size_t at = 0;
            while (at < n && at < m && a.entities[x.first + at] == b.entities[y.first + at]) ++at;
            if (at < n || at < m)
                ++entities, note("3D entity dump of " + name(a.entity_at[k].first) + " at its byte " + std::to_string(at));
            in_b.erase(it);
        }
        for (auto &[id, k] : in_b) ++entities, note("3D entity dump of " + name(id) + " only in the second");
    }
    if (count) *count = objects + entities;
    if (!objects && !entities) return "";
    std::string out = "witness: " + std::to_string(objects) + " objects and " + std::to_string(entities) +
                      " 3D entity dumps differ: " + named;
    if (objects + entities > kNamed) out += "; ...";
    return out;
}

// ------------------------------------------------------------------------------------------------- picture state

namespace {
// Draw stamps the render build gives the listed transparent nodes between draws (the render context's draw count
// restarts every wall-clock second, so it stays far below these).
constexpr CKDWORD kStampStale = 0xFFFFFFFFu;   // before a draw: not seen yet in this draw
constexpr CKDWORD kStampSeen = 0xFFFFFFFEu;    // after a draw: seen in the last draw
void stamp_transparent(CKContext *ctx, CKDWORD value) {
    auto *rm = ctx ? static_cast<RCKRenderManager *>(ctx->GetRenderManager()) : nullptr;
    if (!rm) return;
    auto &tl = rm->m_SceneGraphRootNode.m_TransparentObjects;
    for (int k = 0; k < tl.Size(); ++k)
        if (tl[k].m_Node) tl[k].m_Node->m_TimeFpsCalc = value;
}
}  // namespace

void BtsCkAccess::before_render(CKContext *ctx) { stamp_transparent(ctx, kStampStale); }

void BtsCkAccess::mesh_keep(CKObject *mesh, bytes &out) { picture_record(mesh, CK_MESHES, out); }

bool BtsCkAccess::mesh_put_back(CKContext *ctx, CKObject *mesh, const bytes &rec) {
    return picture_fits(ctx, mesh, CK_MESHES, rec.data(), rec.size()).empty() &&
           picture_write(ctx, mesh, CK_MESHES, rec.data(), rec.size(), ck_options{});
}
void BtsCkAccess::after_render(CKContext *ctx) { stamp_transparent(ctx, kStampSeen); }


void BtsCkAccess::picture_record(CKObject *o, int part, bytes &out) {
    out.clear();
    writer w{out};
    switch (part) {
        case CK_MATERIALS: {
            auto *m = static_cast<RCKMaterial *>(o);
            w.put(m->m_MaterialData), w.put(m->m_SpecularColor);
            for (CKTexture *x : m->m_Textures) w.put(id_of(x));
            w.put(m->m_TextureBlendMode), w.put(m->m_TextureMinMode), w.put(m->m_TextureMagMode);
            w.put(m->m_SourceBlend), w.put(m->m_DestBlend), w.put(m->m_ShadeMode), w.put(m->m_FillMode);
            w.put(m->m_TextureAddressMode), w.put(m->m_TextureBorderColor), w.put(m->m_Flags), w.put(m->m_AlphaRef);
            w.put(id_of(m->m_EffectParameter));
            // The render callback and its argument: compared, never written (a restore refuses when they changed).
            w.put(function_code(reinterpret_cast<const void *>(m->m_Callback))), w.put(argument_code(m->m_CallbackArgument));
            break;
        }
        case CK_LIGHTS: {
            auto *l = static_cast<RCKLight *>(o);
            w.put(l->m_LightData), w.put(l->m_Flags), w.put(l->m_LightPower);
            w.put(o->GetClassID() == CKCID_TARGETLIGHT ? static_cast<uint32_t>(static_cast<RCKTargetLight *>(o)->m_Target)
                                                        : 0u);
            break;
        }
        case CK_CAMERAS: {
            auto *c = static_cast<RCKCamera *>(o);
            w.put(c->m_Fov), w.put(c->m_FrontPlane), w.put(c->m_BackPlane), w.put(c->m_ProjectionType);
            w.put(c->m_OrthographicZoom), w.put(c->m_Width), w.put(c->m_Height);
            w.put(o->GetClassID() == CKCID_TARGETCAMERA
                      ? static_cast<uint32_t>(static_cast<RCKTargetCamera *>(o)->m_Target) : 0u);
            break;
        }
        case CK_TEXTURES: {
            auto *x = static_cast<CKTexture *>(o);
            w.put(x->m_CurrentSlot), w.put(x->m_TransColor), w.put(x->m_BitmapFlags);
            break;
        }
        case CK_SCENE_ENV: {
            auto *s = static_cast<CKScene *>(o);
            w.put(s->m_BackgroundColor), w.put(s->m_BackgroundTexture), w.put(s->m_AmbientLightColor);
            w.put(s->m_FogColor), w.put(s->m_FogMode), w.put(s->m_FogStart), w.put(s->m_FogEnd), w.put(s->m_FogDensity);
            break;
        }
        case CK_MESHES: {
            auto *m = static_cast<RCKMesh *>(o);
            // geometry (mesh_header_size), then the material channels (mesh_channels)
            w.put(m->m_Vertices.Size()), w.put(m->m_VertexColors.Size()), w.put(m->m_Faces.Size());
            w.put(m->m_FaceVertexIndices.Size()), w.put(m->m_LineIndices.Size());
            w.put(m->m_VertexWeights ? m->m_VertexWeights->Size() : -1);
            w.put(m->m_MaterialChannels.Size());
            for (int c = 0; c < m->m_MaterialChannels.Size(); ++c)
                w.put(id_of(m->m_MaterialChannels[c].m_Material)), w.put(m->m_MaterialChannels[c].m_UVs ? 1 : 0);
            // values
            w.put(m->m_Flags), w.put(m->m_BaryCenter), w.put(m->m_Radius), w.put(m->m_LocalBox), w.put(m->m_Valid);
            w.put(m->m_DrawFlags), w.put(m->m_FaceChannelMask);
            put_array(w, m->m_Vertices), put_array(w, m->m_VertexColors), put_array(w, m->m_Faces);
            put_array(w, m->m_FaceVertexIndices), put_array(w, m->m_LineIndices);
            if (m->m_VertexWeights) put_array(w, *m->m_VertexWeights);
            for (int c = 0; c < m->m_MaterialChannels.Size(); ++c) {
                const VxMaterialChannel &ch = m->m_MaterialChannels[c];
                w.put(ch.m_Flags), w.put(ch.m_SourceBlend), w.put(ch.m_DestBlend);
                if (ch.m_UVs) {
                    const auto *u = reinterpret_cast<const uint8_t *>(ch.m_UVs);
                    out.insert(out.end(), u, u + static_cast<size_t>(m->m_Vertices.Size()) * sizeof(Vx2DVector));
                }
            }
            // What drawing builds and keeps in the mesh, with their sizes (drawing changes them, so a restore makes
            // them again; RCKMesh::DefaultRender and CreateRenderGroups in RenderEngine/src/CKMesh.cpp): the texture
            // channels of the last draw, each channel's own face list, and the material groups by their materials.
            w.put(m->m_ActiveTextureChannels.Size());
            put_array(w, m->m_ActiveTextureChannels);
            for (int c = 0; c < m->m_MaterialChannels.Size(); ++c) {
                const XArray<CKWORD> *faces = m->m_MaterialChannels[c].m_FaceIndices;
                w.put(faces ? faces->Size() : -1);
                if (faces) put_array(w, *faces);
            }
            w.put(m->m_MaterialGroups.Size());
            for (int g = 0; g < m->m_MaterialGroups.Size(); ++g)
                w.put(m->m_MaterialGroups[g] ? id_of(m->m_MaterialGroups[g]->m_Material) : 0u);
            break;
        }
        default: break;
    }
}

// The size a stored mesh record has when it parses against the live mesh's structure (its header equal to the live
// one): the values, then what drawing keeps with its own sizes; n + 1 when it does not parse.
size_t BtsCkAccess::mesh_record_size(CKObject *mesh, const uint8_t *rec, size_t n) {
    auto *m = static_cast<RCKMesh *>(mesh);
    std::vector<std::pair<uint32_t, bool>> channels;
    if (mesh_header_size(rec, n) > n || !mesh_channels(rec, n, channels)) return n + 1;
    size_t at = kMeshHeader + 4 + 8 * channels.size();
    at += 4 + sizeof(VxVector) + 4 + sizeof(VxBbox) + 4 + 4 + 4;   // flags .. face channel mask
    at += m->m_Vertices.Size() * sizeof(VxVertex) + m->m_VertexColors.Size() * sizeof(VxColors);
    at += m->m_Faces.Size() * sizeof(CKFace) + m->m_FaceVertexIndices.Size() * sizeof(CKWORD);
    at += m->m_LineIndices.Size() * sizeof(CKWORD);
    if (m->m_VertexWeights) at += m->m_VertexWeights->Size() * sizeof(float);
    for (const auto &c : channels) at += 4 + 4 + 4 + (c.second ? m->m_Vertices.Size() * sizeof(Vx2DVector) : 0);
    const auto count = [&](size_t element) {   // a size, then that many elements
        int32_t k = 0;
        if (at + 4 > n) return false;
        std::memcpy(&k, rec + at, 4);
        at += 4;
        if (k >= 0) at += static_cast<size_t>(k) * element;
        return at <= n;
    };
    if (!count(sizeof(int))) return n + 1;
    for (size_t c = 0; c < channels.size(); ++c)
        if (!count(sizeof(CKWORD))) return n + 1;
    if (!count(sizeof(uint32_t))) return n + 1;
    return at;
}

std::string BtsCkAccess::picture_fits(CKContext *ctx, CKObject *o, int part, const uint8_t *rec, size_t n) {
    auto named = [&] {
        return std::string(o->GetName() ? o->GetName() : "unnamed") + " (id " + std::to_string(id_of(o)) + ")";
    };
    bytes now;
    picture_record(o, part, now);
    if (part == CK_MESHES) {
        const size_t h = mesh_header_size(rec, n);
        if (h > n || now.size() < h || std::memcmp(now.data(), rec, h))
            return "the geometry of the mesh " + named() + " changed after the state";
        // the channels and what drawing keeps vary in size: the stored record must parse against the live geometry
        if (mesh_record_size(o, rec, n) != n)
            return "the stored record of the mesh " + named() + " does not read back";
    } else if (now.size() != n) {
        return "the stored picture record of " + named() + " does not read back";
    }
    if (part == CK_MATERIALS && std::memcmp(now.data() + n - 16, rec + n - 16, 16))
        return "the render callback of the material " + named() + " changed after the state";
    // The ids a record names (textures, materials, targets) are objects of the state: the object-set check has made
    // sure they are alive or made again.
    (void)ctx;
    return "";
}

bool BtsCkAccess::picture_write(CKContext *ctx, CKObject *o, int part, const uint8_t *rec, size_t n,
                                const ck_options &opt) {
    const bytes stored(rec, rec + n);
    reader r{stored};
    auto object = [&](auto *as) { return static_cast<decltype(as)>(ctx->GetObject(r.get<uint32_t>())); };
    switch (part) {
        case CK_MATERIALS: {
            auto *m = static_cast<RCKMaterial *>(o);
            m->m_MaterialData = r.get<CKMaterialData>(), m->m_SpecularColor = r.get<VxColor>();
            for (CKTexture *&x : m->m_Textures) x = object(static_cast<CKTexture *>(nullptr));
            m->m_TextureBlendMode = r.get<CKDWORD>(), m->m_TextureMinMode = r.get<CKDWORD>();
            m->m_TextureMagMode = r.get<CKDWORD>(), m->m_SourceBlend = r.get<VXBLEND_MODE>();
            m->m_DestBlend = r.get<VXBLEND_MODE>(), m->m_ShadeMode = r.get<CKDWORD>(), m->m_FillMode = r.get<CKDWORD>();
            m->m_TextureAddressMode = r.get<CKDWORD>(), m->m_TextureBorderColor = r.get<CKDWORD>();
            m->m_Flags = r.get<CKDWORD>(), m->m_AlphaRef = r.get<CKDWORD>();
            m->m_EffectParameter = object(static_cast<CKParameter *>(nullptr));
            r.get<uint64_t>(), r.get<uint64_t>();   // the callback: checked equal before the restore
            break;
        }
        case CK_LIGHTS: {
            auto *l = static_cast<RCKLight *>(o);
            l->m_LightData = r.get<CKLightData>(), l->m_Flags = r.get<CKDWORD>(), l->m_LightPower = r.get<float>();
            const CK_ID target = r.get<uint32_t>();
            if (o->GetClassID() == CKCID_TARGETLIGHT) static_cast<RCKTargetLight *>(o)->m_Target = target;
            break;
        }
        case CK_CAMERAS: {
            auto *c = static_cast<RCKCamera *>(o);
            c->m_Fov = r.get<float>(), c->m_FrontPlane = r.get<float>(), c->m_BackPlane = r.get<float>();
            c->m_ProjectionType = r.get<CKDWORD>(), c->m_OrthographicZoom = r.get<float>();
            c->m_Width = r.get<int>(), c->m_Height = r.get<int>();
            const CK_ID target = r.get<uint32_t>();
            if (o->GetClassID() == CKCID_TARGETCAMERA) static_cast<RCKTargetCamera *>(o)->m_Target = target;
            break;
        }
        case CK_TEXTURES: {
            auto *x = static_cast<CKTexture *>(o);
            x->m_CurrentSlot = r.get<int>(), x->m_TransColor = r.get<CKDWORD>(), x->m_BitmapFlags = r.get<CKDWORD>();
            // A render engine keeps the texture's picture in video memory, uploaded from the slot it showed when it was
            // last made or restored (RCKTexture::SetAsCurrent, Restore): the copy may hold another slot or transparent
            // colour now, so it goes, and the next draw makes it again from the state's slot (SystemToVideoMemory).
            // No member of the record changes (FreeVideoMemory touches the video-memory members only).
            if (!(opt.keep_render & ck_options::RENDER_TEXTURES)) x->FreeVideoMemory();
            break;
        }
        case CK_SCENE_ENV: {
            auto *s = static_cast<CKScene *>(o);
            s->m_BackgroundColor = r.get<CKDWORD>(), s->m_BackgroundTexture = r.get<CK_ID>();
            s->m_AmbientLightColor = r.get<CKDWORD>(), s->m_FogColor = r.get<CKDWORD>();
            s->m_FogMode = r.get<VXFOG_MODE>(), s->m_FogStart = r.get<float>(), s->m_FogEnd = r.get<float>();
            s->m_FogDensity = r.get<float>();
            break;
        }
        case CK_MESHES: {   // the structure is the live one (picture_fits)
            auto *m = static_cast<RCKMesh *>(o);
            const bool was_optimized = (m->m_Flags & VXMESH_OPTIMIZED) != 0;
            // The material channels first: when they are not the state's (other materials, or another number), every
            // channel goes and the state's are added again in order through the mesh's own calls, which also keep the
            // faces' channel masks (RCKMesh::AddChannel, RemoveChannel; the masks, flags and texture coordinates are
            // then written raw below). An added channel has texture coordinates of its own when the mesh has
            // vertices; a state whose channel has none there loses the engine.
            std::vector<std::pair<uint32_t, bool>> channels;
            if (!mesh_channels(rec, n, channels)) return false;
            const auto channels_are = [&]() {
                bool same = static_cast<int>(channels.size()) == m->m_MaterialChannels.Size();
                for (int c = 0; same && c < m->m_MaterialChannels.Size(); ++c)
                    same = channels[static_cast<size_t>(c)].first == id_of(m->m_MaterialChannels[c].m_Material) &&
                           channels[static_cast<size_t>(c)].second == (m->m_MaterialChannels[c].m_UVs != nullptr);
                return same;
            };
            if (!channels_are()) {
                while (m->m_MaterialChannels.Size() > 0) m->RemoveChannel(m->m_MaterialChannels.Size() - 1);
                for (const auto &c : channels)
                    if (m->AddChannel(static_cast<CKMaterial *>(ctx->GetObject(c.first)), FALSE) < 0) return false;
                if (!channels_are()) return false;
            }
            std::vector<CK_ID> groups;   // the state's material groups, by material
            const auto write = [&]() {
                r.at = kMeshHeader + 4 + 8 * channels.size();
                r.bad = false;
                m->m_Flags = r.get<CKDWORD>(), m->m_BaryCenter = r.get<VxVector>(), m->m_Radius = r.get<float>();
                m->m_LocalBox = r.get<VxBbox>(), m->m_Valid = r.get<CKDWORD>(), m->m_DrawFlags = r.get<CKDWORD>();
                m->m_FaceChannelMask = r.get<CKDWORD>();
                get_array(r, m->m_Vertices), get_array(r, m->m_VertexColors), get_array(r, m->m_Faces);
                get_array(r, m->m_FaceVertexIndices), get_array(r, m->m_LineIndices);
                if (m->m_VertexWeights) get_array(r, *m->m_VertexWeights);
                for (int c = 0; c < m->m_MaterialChannels.Size() && !r.bad; ++c) {
                    VxMaterialChannel &ch = m->m_MaterialChannels[c];
                    ch.m_Flags = r.get<CKDWORD>(), ch.m_SourceBlend = r.get<VXBLEND_MODE>();
                    ch.m_DestBlend = r.get<VXBLEND_MODE>();
                    if (ch.m_UVs) {
                        const size_t bytes_uv = static_cast<size_t>(m->m_Vertices.Size()) * sizeof(Vx2DVector);
                        if (r.at + bytes_uv > stored.size()) return false;
                        if (bytes_uv) std::memcpy(ch.m_UVs, stored.data() + r.at, bytes_uv);
                        r.at += bytes_uv;
                    }
                }
                // what drawing keeps in the mesh: the active texture channels and the channels' face lists, made to
                // the state's sizes (a face list is the engine's own `new XArray<CKWORD>`, freed with delete)
                const int active = r.get<int>();
                if (active < 0 || r.bad) return false;
                m->m_ActiveTextureChannels.Resize(active);
                get_array(r, m->m_ActiveTextureChannels);
                for (int c = 0; c < m->m_MaterialChannels.Size() && !r.bad; ++c) {
                    VxMaterialChannel &ch = m->m_MaterialChannels[c];
                    const int faces = r.get<int>();
                    if (faces < 0) {
                        delete ch.m_FaceIndices;
                        ch.m_FaceIndices = nullptr;
                        continue;
                    }
                    if (!ch.m_FaceIndices) ch.m_FaceIndices = new XArray<CKWORD>();
                    ch.m_FaceIndices->Resize(faces);
                    get_array(r, *ch.m_FaceIndices);
                }
                const int count = r.get<int>();
                if (count < 0 || r.bad) return false;
                groups.resize(static_cast<size_t>(count));
                for (CK_ID &g : groups) g = r.get<uint32_t>();
                return !r.bad;
            };
            if (!write()) return false;
            // The material groups: drawing builds them from the faces (CreateRenderGroups, on the first draw and
            // after a change that clears VXMESH_OPTIMIZED), pruning the empty ones and renumbering the faces' material
            // indices, and keeps per group the primitives and a copy of its vertices. When the state's groups are not
            // the live ones (other materials, or the state's mesh built for drawing and the live one not), they are
            // made again as a loaded mesh holds them (one bare group per material, RCKMesh::Load), and built for
            // drawing from the state's faces when the state's were; then the record is written again over what the
            // build changed (flags, face lists, counters). A build that does not give the state's groups loses the
            // engine (picture_write fails).
            bool same = static_cast<int>(groups.size()) == m->m_MaterialGroups.Size();
            for (int g = 0; same && g < m->m_MaterialGroups.Size(); ++g)
                same = groups[static_cast<size_t>(g)] ==
                       (m->m_MaterialGroups[g] ? id_of(m->m_MaterialGroups[g]->m_Material) : 0u);
            const bool optimized = (m->m_Flags & VXMESH_OPTIMIZED) != 0;
            if (!same || (optimized && !was_optimized)) {
                m->DeleteRenderGroup();
                for (CK_ID g : groups) m->CreateNewMaterialGroup(static_cast<CKMaterial *>(g ? ctx->GetObject(g) : nullptr));
                // (the negative control leaves the groups bare: the record is the state's, the drawing is not)
                if (optimized && !(opt.keep_render & ck_options::RENDER_GROUPS)) m->CreateRenderGroups();
                if (!write() || static_cast<int>(groups.size()) != m->m_MaterialGroups.Size()) return false;
                for (int g = 0; g < m->m_MaterialGroups.Size(); ++g)
                    if (groups[static_cast<size_t>(g)] !=
                        (m->m_MaterialGroups[g] ? id_of(m->m_MaterialGroups[g]->m_Material) : 0u))
                        return false;
            } else if (!(opt.keep_render & ck_options::RENDER_VERTICES)) {
                // The groups are the state's: their vertex copies (one per group of a mesh with several materials)
                // are taken again from the vertices written above; a draw refreshes them only when the mesh's change
                // flags say so (CKVBuffer::Update).
                for (int g = 0; g < m->m_MaterialGroups.Size(); ++g)
                    if (CKVBuffer *vb = m->m_MaterialGroups[g] ? m->GetVBuffer(m->m_MaterialGroups[g]) : nullptr)
                        vb->Update(m, 1);
            }
            // A render engine keeps the vertices in a hardware buffer of its own: it makes it again from the arrays
            // written here (not part of the state; the headless engine draws nothing).
            if (!(opt.keep_render & ck_options::RENDER_VERTICES)) m->m_VertexBufferReady = 0;
            break;
        }
        default: return false;
    }
    return r.done();
}

// ------------------------------------------------------------------------------------------------- check

bool BtsCkAccess::check(CKContext *ctx, const ck_state &s, ck_plan &plan, std::string &why, script_source *scripts,
                        bool ahead) {
    codec_reset(ctx);
    CKObjectManager *om = ctx->m_ObjectManager;
    plan = ck_plan{};
    // Parameter cells of data arrays at the state: the one kind of dead object a restore makes again.
    std::unordered_set<uint32_t> cells;
    {
        reader r{s.parts[CK_ARRAYS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            r.get<uint32_t>();
            const int cols = r.get<int>(), rows = r.get<int>();
            std::vector<int> types(cols);
            for (int c = 0; c < cols; ++c) types[c] = r.get<int>();
            for (int row = 0; row < rows && !r.bad; ++row)
                for (int c = 0; c < cols; ++c) {
                    uint32_t len = 0;
                    if (types[c] == CKARRAYTYPE_STRING) r.get<uint8_t>(), r.get_bytes(len);
                    else if (types[c] == CKARRAYTYPE_PARAMETER) {
                        const uint32_t id = r.get<uint32_t>();
                        if (id) cells.insert(id), r.get_bytes(len);
                    } else r.get<uint32_t>();
                }
        }
        if (r.bad) {
            why = "the stored data arrays do not read back";
            return false;
        }
    }
    std::unordered_set<uint32_t> shadow_materials;
    {
        reader r{s.parts[CK_SHADOW]};
        while (!r.bad && r.at < r.b.size()) {
            r.get<uint32_t>();
            const BtsShadowImage x = read_shadow(r);
            if (x.exists) shadow_materials.insert(x.matID);
        }
    }
    std::string not_made;
    const int top = std::max<int>(om->m_ObjectCount, s.object_count);
    for (int id = 1; id <= top; ++id) {
        CKObject *now = id <= om->m_ObjectCount ? om->m_Objects[id] : nullptr;
        const uint64_t was = id <= s.object_count ? s.object_entry(static_cast<uint32_t>(id)) : 0;
        const uint64_t is = entry_of(now);
        if (was && is && same_object(was, is)) continue;
        if (is) {   // born since the state (or the id taken by another object)
            const CK_CLASSID c = now->GetClassID();
            if (!born_allowed(c)) {
                why = std::string("a ") + CKClassIDToString(c) + " made after the state (" +
                      (now->GetName() ? now->GetName() : "unnamed") + ") cannot be undone";
                return false;
            }
            plan.born.push_back(static_cast<uint32_t>(id));
            ++plan.born_by_class[c & 63];
        }
        if (was) {   // dead since the state
            if (class_of(was) == CKCID_PARAMETEROUT && cells.count(static_cast<uint32_t>(id))) {
                plan.dead_cells.push_back(static_cast<uint32_t>(id));
                continue;
            }
            if (class_of(was) == CKCID_MATERIAL && shadow_materials.count(static_cast<uint32_t>(id))) {
                plan.dead_shadow_materials.push_back(static_cast<uint32_t>(id));
                continue;
            }
            if (ahead) {
                not_made += std::string(not_made.empty() ? "" : " ") + CKClassIDToString(class_of(was)) + "#" +
                            std::to_string(id);
                continue;
            }
            why = std::string("a ") + CKClassIDToString(class_of(was)) + " (id " + std::to_string(id) +
                  ") destroyed after the state cannot be made again";
            return false;
        }
    }
    if (!not_made.empty()) {
        why = "not made yet: " + not_made;
        return false;
    }
    if (!s.unrestorable.empty()) {
        why = s.unrestorable;
        return false;
    }
    const std::unordered_set<uint32_t> born(plan.born.begin(), plan.born.end());
    {   // scene membership: not written by a restore, so it must already be the state's once the born objects go
        reader r{s.parts[CK_SCENES]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *scene = static_cast<CKScene *>(ctx->GetObject(r.get<uint32_t>()));
            const int count = r.get<int>();
            std::vector<uint32_t> want;
            for (int k = 0; k < count; ++k) want.push_back(r.get<uint32_t>()), r.get<CKDWORD>();
            std::vector<uint32_t> have;
            if (scene)
                for (CKSODHashIt it = scene->m_SceneObjects.Begin(); it != scene->m_SceneObjects.End(); ++it)
                    if (!born.count(static_cast<uint32_t>(it.GetKey()))) have.push_back(static_cast<uint32_t>(it.GetKey()));
            std::sort(have.begin(), have.end());
            if (!scene || have != want) {
                why = std::string("the objects of the scene ") + (scene && scene->GetName() ? scene->GetName() : "?") +
                      " changed after the state";
                return false;
            }
        }
    }
    {   // values of heap-owning types: a collection's ids are written back into its array; for the others (curves,
        // floors) no run has shown their own load to give back the saved value (a collection's did not), so a value
        // that changed since the state refuses the restore
        reader r{s.parts[CK_HEAP_PARAMS]};
        bytes now;
        while (!r.bad && r.at < r.b.size()) {
            const uint32_t id = r.get<uint32_t>();
            uint32_t len = 0;
            const uint8_t *value = r.get_bytes(len);
            auto *p = static_cast<CKParameter *>(ctx->GetObject(id));
            if (!p || !heap_type(p)) continue;   // the object-set check above has refused it already
            save_value(p, now);
            if (now.size() == len && (!len || !std::memcmp(now.data(), value, len))) continue;
            if (p->GetGUID() == CKPGUID_OBJECTARRAY) continue;   // a collection: its ids are written back at C4
            const CKParameterTypeDesc *t = p->GetParameterType();
            why = std::string("a value of the type ") + (t && t->TypeName.CStr() ? t->TypeName.CStr() : "?") +
                  " (parameter " + std::to_string(id) + ") changed after the state";
            return false;
        }
    }
    {   // picture records: a mesh whose structure changed or a material whose render callback changed cannot be
        // written back raw
        for (const picture_kind &k : kPictureKinds) {
            if (k.part != CK_MESHES && k.part != CK_MATERIALS) continue;
            std::unordered_map<uint32_t, std::pair<const uint8_t *, uint32_t>> listed;
            reader r{s.parts[k.part]};
            while (!r.bad && r.at < r.b.size()) {
                const uint32_t id = r.get<uint32_t>();
                uint32_t len = 0;
                const uint8_t *rec = r.get_bytes(len);
                listed[id] = {rec, len};
            }
            const XObjectPointerArray &os = list(ctx, k.cid);
            for (int i = 0; i < os.Size(); ++i) {
                const uint32_t id = id_of(os[i]);
                if (born.count(id)) continue;
                auto l = listed.find(id);
                auto b = s.base->picture.find(id);
                if (l == listed.end() && b == s.base->picture.end()) {
                    why = "the state holds no record of the " + std::string(CKClassIDToString(os[i]->GetClassID())) +
                          " " + (os[i]->GetName() ? os[i]->GetName() : "unnamed");
                    return false;
                }
                const std::string bad = l != listed.end() ? picture_fits(ctx, os[i], k.part, l->second.first, l->second.second)
                                                          : picture_fits(ctx, os[i], k.part, b->second.data(), b->second.size());
                if (!bad.empty()) {
                    why = bad;
                    return false;
                }
            }
        }
    }
    if (initial_conditions(ctx, born) != s.initial_conditions) {
        why = "the initial conditions of a scene object changed after the state";
        return false;
    }
    {   // attributes: checked, not written (no run has needed it); the born objects' entries go with them at T3
        bytes now;
        write_attributes(ctx, now, born);
        if (now != s.parts[CK_ATTRIBUTES]) {
            why = "the attributes of an object changed after the state";
            return false;
        }
        // blocks whose opaque locals the table calls constant: a restore does not write them, so they must not have
        // changed (the same blocks holding them, the same bytes); the handled ones are made again by their handlers
        std::string unused;
        write_opaque(special_blocks(ctx, scripts), now, unused);
        if (unused.find("the constant state") == 0) {
            why = unused;
            return false;
        }
        if (constant_entries(now) != constant_entries(s.parts[CK_OPAQUE])) {
            why = "the state of a block the restore does not write changed after the state";
            const auto x = constant_entries(now), y = constant_entries(s.parts[CK_OPAQUE]);
            int listed = 0;
            for (const auto *m : {&x, &y})
                for (auto &[id, e] : *m) {
                    const auto &other = m == &x ? y : x;
                    auto o = other.find(id);
                    if (o != other.end() && (o->second == e || m == &y)) continue;
                    if (listed++ >= 12) continue;
                    auto *beh = static_cast<CKBehavior *>(ctx->GetObject(id));
                    why += std::string("; ") + (beh && beh->GetPrototypeName() ? beh->GetPrototypeName() : "?") + " " +
                           std::to_string(id) + (o == other.end() ? (m == &x ? " only now" : " only in the state") : " differs") +
                           " (" + std::to_string(e.size()) + " bytes)";
                }
            why += "; " + std::to_string(listed) + " in all";
            return false;
        }
        write_dependencies(special_values(ctx, scripts), now, born);
        if (now != s.parts[CK_DEPENDENCIES]) {
            why = "a dependency option (the settings of an object copy or delete) changed after the state";
            return false;
        }
    }
    {   // the data arrays' columns and the 2D entities' homogeneous rects: the restore writes values, not layouts
        reader r{s.parts[CK_ARRAYS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *a = static_cast<CKDataArray *>(ctx->GetObject(r.get<uint32_t>()));
            const int cols = r.get<int>(), rows = r.get<int>();
            std::vector<int> types(cols);
            for (int c = 0; c < cols; ++c) types[c] = r.get<int>();
            bool same = a && a->GetColumnCount() == cols;
            for (int c = 0; same && c < cols; ++c) same = a->GetColumnType(c) == types[c];
            if (!same) {
                why = "a data array changed its columns after the state";
                return false;
            }
            for (int row = 0; row < rows && !r.bad; ++row)
                for (int c = 0; c < cols; ++c) {
                    uint32_t len = 0;
                    if (types[c] == CKARRAYTYPE_STRING) r.get<uint8_t>(), r.get_bytes(len);
                    else if (types[c] == CKARRAYTYPE_PARAMETER) {
                        if (r.get<uint32_t>()) r.get_bytes(len);
                    } else r.get<uint32_t>();
                }
        }
        reader e{s.parts[CK_2D]};
        const int m = e.get<int>();
        std::unordered_map<uint32_t, uint32_t> parent2d;
        for (int i = 0; i < m && !e.bad; ++i) {
            const uint32_t id = e.get<uint32_t>();
            auto *x = static_cast<RCK2dEntity *>(ctx->GetObject(id));
            parent2d[id] = e.get<uint32_t>();
            e.get<uint32_t>();
            const int children = e.get<int>();
            e.at += static_cast<size_t>(children > 0 ? children : 0) * 4 + sizeof(VxRect) * 2 + 8;
            const bool homogeneous = e.get<uint8_t>() != 0;
            if (homogeneous) e.at += sizeof(VxRect);
            if (!x || !CKIsChildClassOf(x, CKCID_2DENTITY) || homogeneous != (x->m_HomogeneousRect != nullptr)) {
                why = "a 2D entity's homogeneous rect was made or dropped after the state";
                return false;
            }
        }
        if (e.bad || !hierarchy_is_tree(parent2d)) {
            why = "the stored 2D entity hierarchy is not a tree";
            return false;
        }
    }
    // What the apply cannot change and checks again (a difference there would lose the engine): the message types,
    // each behaviour's inputs, outputs and graph data, each 3D entity's scene-graph node and current mesh, and the
    // stored hierarchies (the apply sets every parent through SetParent, detaching first, so a tree is always
    // reachable from any live hierarchy; SetParent refuses only a cycle or a place under a place).
    // An object in a reason: its name and id (a gone or nameless object by its id).
    auto named = [](CKObject *o, uint32_t id) {
        return (o && o->GetName() ? std::string(o->GetName()) + " " : std::string()) + "(id " + std::to_string(id) + ")";
    };
    {
        reader r{s.parts[CK_MESSAGES]};
        if (r.get<int>() != ctx->GetMessageManager()->GetMessageTypeCount()) {
            why = "the number of message types changed after the state";
            return false;
        }
    }
    if (scripts) {
        if (!scripts->image.Accepts(s.scripts, why)) return false;
    } else {
        reader r{s.parts[CK_BEHAVIOURS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            const uint32_t bid = r.get<uint32_t>();
            CKObject *o = ctx->GetObject(bid);
            r.get<CKDWORD>(), r.get<float>();
            const int ins = r.get<int>();
            r.at += static_cast<size_t>(ins > 0 ? ins : 0) * 4;
            const int outs = r.get<int>();
            r.at += static_cast<size_t>(outs > 0 ? outs : 0) * 4;
            const int delayed = r.get<int>();
            r.at += static_cast<size_t>(delayed > 0 ? delayed : 0) * 4;
            auto *b = o && o->GetClassID() == CKCID_BEHAVIOR ? static_cast<CKBehavior *>(o) : nullptr;
            if (!b || ins != b->m_InputArray.Size() || outs != b->m_OutputArray.Size() ||
                (delayed < 0) != (b->m_GraphData == nullptr)) {
                why = "the inputs or outputs of the behaviour " + named(o, bid) + " changed after the state";
                return false;
            }
        }
        if (!r.done()) {
            why = "the stored behaviours do not read back";
            return false;
        }
    }
    {
        reader r{s.parts[CK_ENTITIES]};
        const int n = r.get<int>();
        std::unordered_map<uint32_t, uint32_t> parent;
        for (int i = 0; i < n && !r.bad; ++i) {
            const uint32_t id = r.get<uint32_t>();
            CKObject *o = ctx->GetObject(id);
            parent[id] = r.get<uint32_t>();
            const int children = r.get<int>();
            r.at += static_cast<size_t>(children > 0 ? children : 0) * 4;
            r.at += sizeof(VxMatrix) * 3 + 8 + sizeof(VxBbox) * 3 + sizeof(VxRect);
            const uint32_t mesh = r.get<uint32_t>();
            const size_t node_at = r.at;
            skip_node(r);
            auto *e = o && CKIsChildClassOf(o, CKCID_3DENTITY) ? static_cast<RCK3dEntity *>(o) : nullptr;
            const bool node = node_at < r.b.size() && r.b[node_at] != 0;
            if (!e || node != (e->m_SceneGraphNode != nullptr)) {
                why = "the scene-graph node of the entity " + named(o, id) + " was made or dropped after the state";
                return false;
            }
            if (mesh != id_of(reinterpret_cast<CKObject *>(e->m_CurrentMesh))) {
                why = "the current mesh of the entity " + named(o, id) + " changed after the state";
                return false;
            }
        }
        if (!r.done() || !hierarchy_is_tree(parent)) {
            why = "the stored entity hierarchy is not a tree";
            return false;
        }
        for (auto &[id, p] : parent) {
            CKObject *po = p ? ctx->GetObject(p) : nullptr;
            const bool place = CKIsChildClassOf(ctx->GetObject(id), CKCID_PLACE);
            if ((p && (!po || !parent.count(p))) || (place && po && CKIsChildClassOf(po, CKCID_PLACE))) {
                why = "the stored entity hierarchy cannot be made (a parent missing, or a place under a place)";
                return false;
            }
        }
    }
    return true;
}

void BtsCkAccess::clear_born_cells(CKContext *ctx, const ck_plan &plan) {
    if (plan.born.empty()) return;
    std::unordered_set<CKObject *> born;
    for (uint32_t id : plan.born) born.insert(ctx->GetObject(id));
    const XObjectPointerArray &as = list(ctx, CKCID_DATAARRAY);
    for (int i = 0; i < as.Size(); ++i) {
        auto *a = static_cast<CKDataArray *>(as[i]);
        for (int c = 0; c < a->GetColumnCount(); ++c)
            if (a->GetColumnType(c) == CKARRAYTYPE_PARAMETER)
                for (int r = 0; r < a->GetRowCount(); ++r) {
                    CKUINTPTR &cell = (*a->m_DataMatrix[r])[c];
                    if (born.count(reinterpret_cast<CKObject *>(cell))) cell = 0;
                }
    }
}

int BtsCkAccess::reset_shadows(CKContext *ctx, const ck_state &s) {
    int reset = 0;
    reader r{s.parts[CK_SHADOW]};
    while (!r.bad && r.at < r.b.size()) {
        auto *b = static_cast<CKBehavior *>(ctx->GetObject(r.get<uint32_t>()));
        const BtsShadowImage want = read_shadow(r);
        if (!b) continue;
        BtsShadowImage have;
        BtsShadowGet(b, &have);
        if (have.exists && !same_shadow(have, want)) {
            b->CallCallbackFunction(CKM_BEHAVIORRESET);
            ++reset;
        }
    }
    return reset;
}

void BtsCkAccess::destroy_born(CKContext *ctx, const ck_plan &plan) {
    std::vector<CK_ID> ids;
    for (uint32_t id : plan.born)   // a block reset may have destroyed its own already
        if (ctx->GetObject(id)) ids.push_back(id);
    if (!ids.empty()) ctx->DestroyObjects(ids.data(), static_cast<int>(ids.size()));
}

// ------------------------------------------------------------------------------------------------- restore

namespace {
// A parameter out of type `type` moved to `old_id` (its fresh id given back): a data-array cell destroyed after the
// state (the pause menu remakes its cells) comes back as the object it was. The allocator is written at the end.
CKParameterOut *make_at(CKContext *ctx, uint32_t old_id, const CKGUID &type, bool dynamic) {
    CKObjectManager *om = ctx->m_ObjectManager;
    // The old id may be on the free list (an object destroyed with CK_OBJECT_FREEID): taken off first, so the next
    // object made cannot get it.
    for (int k = om->m_FreeObjectIDs.Size() - 1; k >= 0; --k)
        if (static_cast<uint32_t>(om->m_FreeObjectIDs[k]) == old_id) om->m_FreeObjectIDs.RemoveAt(k);
    if (old_id == 0 || static_cast<int>(old_id) >= om->m_AllocatedObjectCount || om->m_Objects[old_id]) return nullptr;
    CKParameterOut *p = ctx->CreateCKParameterOut(nullptr, type, dynamic ? TRUE : FALSE);
    if (!p) return nullptr;
    const CK_ID fresh = p->GetID();
    om->m_Objects[fresh] = nullptr;
    om->m_Objects[old_id] = p;
    p->m_ID = old_id;
    // Its class list names it by its id until the allocator's write, for whoever lists the parameters before.
    XObjectArray &cells = om->m_ClassLists[CKCID_PARAMETEROUT];
    for (int k = cells.Size() - 1; k >= 0; --k)
        if (cells[k] == fresh) {
            cells[k] = old_id;
            break;
        }
    return p;
}
}  // namespace

void BtsCkAccess::write_param(CKParameter *p, const uint8_t *data, uint32_t n) {
    if (static_cast<uint32_t>(p->m_Size) != n || !p->m_Buffer) {
        if (n) p->CKParameter::SetValue(const_cast<uint8_t *>(data), static_cast<int>(n));
    } else if (n) {
        std::memcpy(p->m_Buffer, data, n);
    }
}

bool BtsCkAccess::restore_scripts(CKContext *ctx, const ck_state &s, const ck_options &o, std::string &error) {
    auto fail = [&](const char *part) {
        error = std::string("the stored part ") + part + " does not read back";
        return false;
    };
    if (!o.omits(CK_BEHAVIOURS)) {   // C3 behaviours, IO flags, delayed-link lists (behaviour flags again at E)
        reader r{s.parts[CK_BEHAVIOURS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *b = static_cast<CKBehavior *>(ctx->GetObject(r.get<uint32_t>()));
            const CKDWORD flags = r.get<CKDWORD>();
            const float last = r.get<float>();
            if (!b) return fail("behaviours");
            b->SetFlags(static_cast<CK_BEHAVIOR_FLAGS>(flags));   // says so, as put_flags does
            b->m_LastExecutionTime = last;
            const int ins = r.get<int>();
            if (ins != b->m_InputArray.Size()) return fail("behaviours");
            for (int k = 0; k < ins; ++k) put_flags(b->m_InputArray[k], r.get<CKDWORD>());
            const int outs = r.get<int>();
            if (outs != b->m_OutputArray.Size()) return fail("behaviours");
            for (int k = 0; k < outs; ++k) put_flags(b->m_OutputArray[k], r.get<CKDWORD>());
            const int delayed = r.get<int>();
            if ((delayed < 0) != (b->m_GraphData == nullptr)) return fail("behaviours");
            if (delayed >= 0) {
                b->m_GraphData->m_Links.Resize(0);
                for (int k = 0; k < delayed; ++k) {
                    CKObject *l = ctx->GetObject(r.get<uint32_t>());
                    if (!l) return fail("behaviours");
                    b->m_GraphData->m_Links.PushBack(l);
                }
            }
        }
        if (!r.done()) return fail("behaviours");
    }
    if (!o.omits(CK_LINKS)) {
        reader r{s.parts[CK_LINKS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *l = static_cast<CKBehaviorLink *>(ctx->GetObject(r.get<uint32_t>()));
            const short delay = r.get<short>(), initial = r.get<short>();
            const CKDWORD old = r.get<CKDWORD>();
            if (!l) return fail("links");
            l->m_ActivationDelay = delay;
            if (l->m_InitialActivationDelay != initial) l->SetInitialActivationDelay(initial);   // it is part of the graph
            l->m_OldFlags = old;
        }
        if (!r.done()) return fail("links");
    }
    if (!o.omits(CK_PARAMS)) {   // C4 parameter values, into their own buffers (no SetValue: it would copy into every destination)
        reader r{s.parts[CK_PARAMS]};
        while (!r.bad && r.at < r.b.size()) {
            const uint32_t id = r.get<uint32_t>();
            auto *p = static_cast<CKParameter *>(ctx->GetObject(id));
            uint32_t len = 0;
            const uint8_t *value = r.get_bytes(len);
            if (!p) {
                error = "the parameter " + std::to_string(id) + " of the state is gone";
                return false;
            }
            write_param(p, value, len);
        }
        if (!r.done()) return fail("parameters");
    }
    return true;
}

bool BtsCkAccess::restore_ck(CKContext *ctx, const ck_state &s, const ck_options &o, std::string &error,
                             script_source *scripts, int *parsed) {
    codec_reset(ctx);
    auto fail = [&](const char *part) {
        error = std::string("the stored part ") + part + " does not read back";
        return false;
    };
    {   // Every object this pass makes (a row's cells, a cell or a shadow material before it moves to its old id) must
        // get an id no object of the state has: the next id goes past the state's last one and the free list is
        // emptied (both are written back from the state at E, which also finds any object made here still alive above
        // the state's last id). Without it a restore forward, whose live allocator is behind the state's, handed a
        // row's new cell an id of the state's. The id table grows as CKObjectManager::RegisterObject grows it.
        CKObjectManager *om = ctx->m_ObjectManager;
        if (s.object_count + 1 >= om->m_AllocatedObjectCount) {
            const int grown = s.object_count + 101;
            auto **table = new CKObject *[grown];
            std::memset(table, 0, sizeof(CKObject *) * static_cast<size_t>(grown));
            if (om->m_Objects) {
                std::memcpy(table, om->m_Objects, sizeof(CKObject *) * static_cast<size_t>(om->m_AllocatedObjectCount));
                delete[] om->m_Objects;
            }
            om->m_Objects = table;
            om->m_AllocatedObjectCount = grown;
        }
        if (om->m_ObjectCount < s.object_count) om->m_ObjectCount = s.object_count;
        om->m_FreeObjectIDs.Resize(0);
    }
    if (!o.omits(CK_TIME)) {   // C1 time
        reader r{s.parts[CK_TIME]};
        CKTimeManager *tm = ctx->GetTimeManager();
        tm->m_MainTickCount = r.get<CKDWORD>();
        tm->m_PlayTime = r.get<float>();
        tm->m_DeltaTime = r.get<float>();
        tm->m_LimitFrameRate = r.get<float>();
        tm->m_LimitBehRate = r.get<float>();
        tm->m_MaximumDeltaTime = r.get<float>();
        tm->m_MinimumDeltaTime = r.get<float>();
        tm->m_LimitOptions = r.get<CKDWORD>();
        tm->m_LimitFPSDeltaTime = r.get<float>();
        tm->m_LimitBehDeltaTime = r.get<float>();
        tm->m_Paused = r.get<CKBOOL>();
        tm->m_TimeScaleFactor = r.get<float>();
        if (!r.done()) return fail("ck_time");
    }
    if (!o.omits(CK_TT_TIME)) {   // C1 the TT_Toolbox chronometer
        reader r{s.parts[CK_TT_TIME]};
        if (r.get<uint8_t>()) {
            TimeManager *tt = tt_time(ctx);
            const bool timing = r.get<bool>();
            const float t = r.get<float>();
            if (!tt) return fail("tt_time");
            tt->m_Timing = timing;
            tt->m_Time = t;
        }
        if (!r.done()) return fail("tt_time");
    }
    if (!o.omits(CK_ARRAYS)) {   // C2 data arrays, the dead cells made again at their ids
        std::vector<CK_ID> extra_cells;
        reader r{s.parts[CK_ARRAYS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *a = static_cast<CKDataArray *>(ctx->GetObject(r.get<uint32_t>()));
            const int cols = r.get<int>(), rows = r.get<int>();
            std::vector<int> types(cols);
            for (int c = 0; c < cols; ++c) types[c] = r.get<int>();
            if (!a || a->GetColumnCount() != cols) {
                error = "a data array changed its columns after the state";
                return false;
            }
            for (int c = 0; c < cols; ++c)
                if (a->GetColumnType(c) != types[c]) {
                    error = "a data array changed a column type after the state";
                    return false;
                }
            while (a->GetRowCount() > rows) a->RemoveRow(a->GetRowCount() - 1);
            while (a->GetRowCount() < rows) a->AddRow();
            for (int row = 0; row < rows && !r.bad; ++row)
                for (int c = 0; c < cols; ++c) {
                    CKUINTPTR &cell = (*a->m_DataMatrix[row])[c];
                    uint32_t len = 0;
                    if (types[c] == CKARRAYTYPE_STRING) {
                        const bool set = r.get<uint8_t>() != 0;
                        const uint8_t *t = r.get_bytes(len);
                        const char *have = reinterpret_cast<const char *>(cell);
                        if (!set) {   // SetElementStringValue keeps a string it is given null for: freed as RemoveRow does
                            delete[] reinterpret_cast<char *>(cell);
                            cell = 0;
                        } else {
                            const std::string want(reinterpret_cast<const char *>(t), len);
                            if (!have || want != have) a->SetElementStringValue(row, c, const_cast<CKSTRING>(want.c_str()));
                        }
                    } else if (types[c] == CKARRAYTYPE_PARAMETER) {
                        const uint32_t id = r.get<uint32_t>();
                        if (!id) {
                            cell = 0;
                            continue;
                        }
                        const uint8_t *value = r.get_bytes(len);
                        auto *p = static_cast<CKParameter *>(ctx->GetObject(id));
                        if (!p) p = make_at(ctx, id, a->GetColumnParameterGuid(c), a->IsDynamic());
                        if (p && !p->GetOwner()) p->SetOwner(a);
                        // A cell AddRow just made (or any other the state does not hold) is not the state's object.
                        auto *had = reinterpret_cast<CKParameter *>(cell);
                        if (had && had != p && !same_object(s.object_entry(id_of(had)), entry_of(had)))
                            extra_cells.push_back(id_of(had));
                        if (!p) {
                            error = "a data-array cell could not be made again";
                            return false;
                        }
                        cell = reinterpret_cast<CKUINTPTR>(p);
                        write_param(p, value, len);
                    } else {
                        cell = r.get<uint32_t>();
                    }
                }
        }
        if (!r.done()) return fail("arrays");
        if (!extra_cells.empty()) ctx->DestroyObjects(extra_cells.data(), static_cast<int>(extra_cells.size()));
    }
    if (!o.omits(CK_SHADOW)) {   // C2 TT Simple Shadow (with the cells: objects made again before anything names them): the struct, and its material made again at its id when it is gone
        reader r{s.parts[CK_SHADOW]};
        while (!r.bad && r.at < r.b.size()) {
            auto *b = static_cast<CKBehavior *>(ctx->GetObject(r.get<uint32_t>()));
            const BtsShadowImage want = read_shadow(r);
            if (!b) return fail("tt_shadow");
            if (want.exists && !ctx->GetObject(want.matID)) {
                CKObjectManager *om = ctx->m_ObjectManager;
                if (!want.matID || static_cast<int>(want.matID) >= om->m_AllocatedObjectCount) return fail("tt_shadow");
                CKMaterial *mat = BtsShadowMakeMaterial(b);
                if (!mat) return fail("tt_shadow");
                const CK_ID fresh = mat->GetID();
                om->m_Objects[fresh] = nullptr;
                om->m_Objects[want.matID] = mat;
                mat->m_ID = want.matID;
                // Its class list still names the fresh id until the allocator's write (E): name the old one, so the
                // passes that list objects by class before it (the picture records at C7) reach the material.
                XObjectArray &cl = om->m_ClassLists[mat->GetClassID()];
                for (int k = 0; k < cl.Size(); ++k)
                    if (cl[k] == fresh) cl[k] = want.matID;
            }
            BtsShadowSetStruct(b, &want);
        }
        if (!r.done()) return fail("tt_shadow");
    }
    {   // C3 behaviours, IO flags, delayed-link lists (behaviour flags again at E), C4 parameter values
        // A Calculator's node stack was parsed from the expression its string local holds now: where the restore
        // writes another expression there, the node stack is parsed again from it (below).
        std::vector<std::pair<CKBehavior *, std::string>> calculators;
        const XObjectPointerArray &bs = special_blocks(ctx, scripts);
        for (int i = 0; i < bs.Size(); ++i) {
            auto *b = static_cast<CKBehavior *>(bs[i]);
            if (!is_calculator(b) || b->GetLocalParameterCount() < 2) continue;
            const char *e = static_cast<const char *>(b->GetLocalParameterReadDataPtr(0));
            calculators.emplace_back(b, e ? e : "");
        }
        if (!(scripts ? scripts->image.Restore(s.scripts, error) : restore_scripts(ctx, s, o, error))) return false;
        for (auto &[b, was] : calculators) {
            const char *e = static_cast<const char *>(b->GetLocalParameterReadDataPtr(0));
            if ((e ? e : "") == was) continue;
            if (!BtsCalculatorParse(b)) {
                error = "a Calculator's expression could not be parsed again";
                return false;
            }
            if (parsed) ++*parsed;
        }
    }
    if (!o.omits(CK_HEAP_PARAMS)) {   // C4 heap-owning types through their own save function, where they differ
        reader r{s.parts[CK_HEAP_PARAMS]};
        bytes now;
        while (!r.bad && r.at < r.b.size()) {
            const uint32_t id = r.get<uint32_t>();
            uint32_t len = 0;
            const uint8_t *value = r.get_bytes(len);
            auto *p = static_cast<CKParameter *>(ctx->GetObject(id));
            if (!p || !heap_type(p)) {
                error = "the parameter " + std::to_string(id) + " of the state is gone or changed its type";
                return false;
            }
            save_value(p, now);
            if (now.size() == len && (!len || !std::memcmp(now.data(), value, len))) continue;
            if (!load_value(p, value, len)) {
                error = "the parameter " + std::to_string(id) + " could not be loaded";
                return false;
            }
        }
        if (!r.done()) return fail("heap_parameters");
    }
    size_t next_message = 0;
    if (!o.omits(CK_BEOBJECTS)) {   // C5 BeObjects and their last-frame messages (the held messages, in capture order)
        reader r{s.parts[CK_BEOBJECTS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *b = static_cast<CKBeObject *>(ctx->GetObject(r.get<uint32_t>()));
            const int waiting = r.get<int>(), priority = r.get<int>();
            const float last = r.get<float>();
            const int count = r.get<int>();
            if (!b) return fail("beobjects");
            b->m_Waiting = waiting;
            b->m_Priority = priority;
            b->m_LastExecutionTime = last;
            b->RemoveAllLastFrameMessage();
            for (int k = 0; k < count; ++k) {
                skip_message(r);
                if (next_message >= s.messages.size()) return fail("beobjects");
                b->AddLastFrameMessage(s.messages[next_message++]);
            }
        }
        if (!r.done()) return fail("beobjects");
    }
    if (o.omits(CK_BEOBJECTS)) {   // the messages part's held messages come after the BeObjects' ones
        reader r{s.parts[CK_BEOBJECTS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            r.get<uint32_t>(), r.get<int>(), r.get<int>(), r.get<float>();
            const int count = r.get<int>();
            for (int k = 0; k < count; ++k) skip_message(r), ++next_message;
        }
    }
    if (!o.omits(CK_MESSAGES)) {
        reader r{s.parts[CK_MESSAGES]};
        CKMessageManager *mm = ctx->GetMessageManager();
        const int types = r.get<int>();
        if (types != mm->GetMessageTypeCount()) return fail("messages");
        for (int t = 0; t < types && !r.bad; ++t) {
            const int n = r.get<int>();
            CKWaitingObjectArray *&a = mm->m_MsgWaitingList[t];
            if (n < 0) {
                if (a) a->Resize(0);   // created since the state; an empty list waits for nothing
                continue;
            }
            if (!a) a = new CKWaitingObjectArray;
            a->Resize(0);
            for (int k = 0; k < n; ++k) {
                CKWaitingObject o{};
                o.m_BeObject = static_cast<CKBeObject *>(ctx->GetObject(r.get<uint32_t>()));
                o.m_Behavior = static_cast<CKBehavior *>(ctx->GetObject(r.get<uint32_t>()));
                o.m_Output = static_cast<CKBehaviorIO *>(ctx->GetObject(r.get<uint32_t>()));
                a->PushBack(o);
            }
        }
        for (int k = 0; k < mm->m_ReceivedMsgThisFrame.Size(); ++k)
            if (mm->m_ReceivedMsgThisFrame[k]) mm->m_ReceivedMsgThisFrame[k]->Release();
        mm->m_ReceivedMsgThisFrame.Resize(0);
        const int received = r.get<int>();
        for (int k = 0; k < received; ++k) {
            skip_message(r);
            if (next_message >= s.messages.size()) return fail("messages");
            CKMessage *m = s.messages[next_message++];
            m->AddRef();
            mm->m_ReceivedMsgThisFrame.PushBack(m);
        }
        mm->m_LastFrameObjects.Resize(0);
        const int last = r.get<int>();
        for (int k = 0; k < last; ++k)
            if (CKObject *o = ctx->GetObject(r.get<uint32_t>())) mm->m_LastFrameObjects.PushBack(o);
        if (!r.done()) return fail("messages");
    }
    if (!o.omits(CK_SCENES)) {   // scene descriptor flags
        reader r{s.parts[CK_SCENES]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *scene = static_cast<CKScene *>(ctx->GetObject(r.get<uint32_t>()));
            const int count = r.get<int>();
            for (int k = 0; k < count; ++k) {
                const uint32_t id = r.get<uint32_t>();
                const CKDWORD f = r.get<CKDWORD>();
                if (!scene) continue;
                CKSODHashIt it = scene->m_SceneObjects.Find(id);
                if (it != scene->m_SceneObjects.End()) (*it).m_Flags = f;
            }
        }
        if (!r.done()) return fail("scenes");
    }
    if (!o.omits(CK_EXTRA)) {   // C6 TT Extra lists, rebuilt where they differ
        reader r{s.parts[CK_EXTRA]};
        while (!r.bad && r.at < r.b.size()) {
            auto *b = static_cast<CKBehavior *>(ctx->GetObject(r.get<uint32_t>()));
            const int n = r.get<int>();
            if (n < 0 || static_cast<size_t>(n) > r.b.size()) return fail("tt_extra");
            std::vector<TTExtraNode> want(static_cast<size_t>(n));
            for (TTExtraNode &x : want)
                x.ball = r.get<CK_ID>(), x.position = r.get<VxVector>(), x.force = r.get<float>(), x.flag = r.get<bool>();
            if (!b) return fail("tt_extra");
            std::vector<TTExtraNode> have(static_cast<size_t>(std::max(0, TTExtraListGet(b, nullptr, 0))));
            const int m = TTExtraListGet(b, have.data(), static_cast<int>(have.size()));
            bool same = m == n;
            for (int k = 0; same && k < n; ++k)
                same = have[k].ball == want[k].ball && !std::memcmp(&have[k].position, &want[k].position, sizeof(VxVector)) &&
                       have[k].force == want[k].force && have[k].flag == want[k].flag;
            if (!same) TTExtraListSet(b, want.data(), n);
        }
        if (!r.done()) return fail("tt_extra");
    }
    if (!o.omits(CK_PARTICLES)) {   // C6 particle emitters
        reader r{s.parts[CK_PARTICLES]};
        while (!r.bad && r.at < r.b.size()) {
            auto *b = static_cast<CKBehavior *>(ctx->GetObject(r.get<uint32_t>()));
            uint32_t len = 0;
            const uint8_t *bytes = r.get_bytes(len);
            ParticleEmitter *em = b ? BtsParticleEmitterOf(b) : nullptr;
            if (!em || !len || !BtsEmitterLoad(em, bytes, static_cast<int>(len))) {
                error = "a particle emitter could not be set back";
                return false;
            }
        }
        if (!r.done()) return fail("particles");
    }
    if (!o.omits(CK_SKY)) {   // C6 TT Sky structs, where they differ (a sky made after the state went at T3)
        reader r{s.parts[CK_SKY]};
        while (!r.bad && r.at < r.b.size()) {
            auto *b = static_cast<CKBehavior *>(ctx->GetObject(r.get<uint32_t>()));
            const BtsSkyImage want = read_sky(r);
            if (!b) return fail("tt_sky");
            BtsSkyImage have;
            BtsSkyGet(b, &have);
            if (!same_sky(have, want) && !BtsSkySet(b, &want)) {
                error = "a TT Sky block's struct could not be set back";
                return false;
            }
        }
        if (!r.done()) return fail("tt_sky");
    }
    {   // C7 hierarchy: the parent through the API where it differs (it keeps the scene graph's links right); the
        // children's order, the matrices and flags are written raw at E. Every entity whose parent differs is first
        // detached, then attached: attaching into the stored tree then never meets a cycle (SetParent refuses one),
        // whatever the live hierarchy was (the check found the stored one a tree).
        std::vector<std::pair<RCK3dEntity *, uint32_t>> moves;
        reader r{s.parts[CK_ENTITIES]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *e = static_cast<RCK3dEntity *>(ctx->GetObject(r.get<uint32_t>()));
            const uint32_t parent = r.get<uint32_t>();
            const int children = r.get<int>();
            for (int k = 0; k < children; ++k) r.get<uint32_t>();
            r.at += sizeof(VxMatrix) * 3 + 8 + sizeof(VxBbox) * 3 + sizeof(VxRect) + 4;
            skip_node(r);
            if (!e) return fail("entities");
            if (id_of(e->m_Parent) != parent) moves.emplace_back(e, parent);
        }
        if (!r.done()) return fail("entities");
        for (auto &[e, parent] : moves)
            if (e->m_Parent) e->SetParent(nullptr, TRUE);
        for (auto &[e, parent] : moves)
            if (parent) e->SetParent(static_cast<CK3dEntity *>(ctx->GetObject(parent)), TRUE);
    }
    if (!o.omits(CK_GROUPS)) {   // C7 groups: emptied and filled in order where they differ (the API keeps each
        // member's group bit right)
        reader r{s.parts[CK_GROUPS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *g = static_cast<CKGroup *>(ctx->GetObject(r.get<uint32_t>()));
            const int count = r.get<int>();
            std::vector<CKBeObject *> want;
            for (int k = 0; k < count; ++k) want.push_back(static_cast<CKBeObject *>(ctx->GetObject(r.get<uint32_t>())));
            if (!g) return fail("groups");
            bool same = g->GetObjectCount() == count;
            for (int k = 0; same && k < count; ++k) same = g->GetObject(k) == want[k];
            if (same) continue;
            g->Clear();
            for (CKBeObject *b : want) {
                if (!b) return fail("groups");
                g->AddObject(b);
            }
        }
        if (!r.done()) return fail("groups");
    }
    for (const picture_kind &k : kPictureKinds) {   // C7 picture state, raw, where the record differs
        if (o.omits(k.part)) continue;
        std::unordered_map<uint32_t, std::pair<const uint8_t *, uint32_t>> listed;
        reader r{s.parts[k.part]};
        while (!r.bad && r.at < r.b.size()) {
            const uint32_t id = r.get<uint32_t>();
            uint32_t len = 0;
            const uint8_t *rec = r.get_bytes(len);
            listed[id] = {rec, len};
        }
        if (!r.done()) return fail(ck_part_name(k.part));
        bytes now;
        const XObjectPointerArray &os = list(ctx, k.cid);
        for (int i = 0; i < os.Size(); ++i) {
            CKObject *ob = os[i];
            const uint8_t *want = nullptr;
            size_t n = 0;
            if (auto l = listed.find(id_of(ob)); l != listed.end()) want = l->second.first, n = l->second.second;
            else if (auto b = s.base->picture.find(id_of(ob)); b != s.base->picture.end()) want = b->second.data(), n = b->second.size();
            else return fail(ck_part_name(k.part));   // the check found a record for every object
            picture_record(ob, k.part, now);
            if (now.size() == n && !std::memcmp(now.data(), want, n)) continue;
            if (!picture_write(ctx, ob, k.part, want, n, o)) {
                error = std::string("the ") + ck_part_name(k.part) + " record of " + (ob->GetName() ? ob->GetName() : "an object") +
                        " could not be written back";
                return false;
            }
        }
    }
    codec_reset(ctx);   // every object the steps above made is in it
    if (!o.omits(CK_RENDER_ENV)) {   // C7 render contexts' ambient light, fog and attached camera, where they differ
        reader r{s.parts[CK_RENDER_ENV]};
        while (!r.bad && r.at < r.b.size()) {
            auto *rc = static_cast<CKRenderContext *>(ctx->GetObject(r.get<uint32_t>()));
            const CKDWORD ambient = r.get<CKDWORD>();
            const auto mode = static_cast<VXFOG_MODE>(r.get<int32_t>());
            const float start = r.get<float>(), end = r.get<float>(), density = r.get<float>();
            const CKDWORD colour = r.get<CKDWORD>();
            const CK_ID camera = r.get<uint32_t>();
            if (!rc || r.bad) return fail("render_context");
            // (each setter only stores its value in the context's rendered scene)
            rc->SetAmbientLight(ambient), rc->SetFogMode(mode), rc->SetFogStart(start), rc->SetFogEnd(end);
            rc->SetFogDensity(density), rc->SetFogColor(colour);
            // the callback containers: where one differs, its callbacks go (with their temporary records) and the
            // state's are added again through the container's own calls
            if (r.get<uint8_t>()) {
                CKCallbacksContainer *c[3];
                if (!render_context_containers(ctx, rc, c)) return fail("render_context");
                auto *rm = ctx->GetRenderManager();
                bytes now;
                for (int k = 0; k < 3; ++k) {
                    const size_t at = r.at;
                    now.clear();
                    writer nw{now};
                    put_callbacks(nw, c[k]);
                    if (r.at + now.size() <= r.b.size() && !std::memcmp(r.b.data() + r.at, now.data(), now.size())) {
                        r.at += now.size();
                        continue;
                    }
                    static_cast<RCKRenderManager *>(rm)->RemoveTemporaryCallback(c[k]);
                    c[k]->Clear();
                    if (!r.get<uint8_t>()) return fail("render_context");   // a context's container always exists
                    fill_callbacks(r, c[k], rm);
                    now.clear();
                    writer again{now};
                    put_callbacks(again, c[k]);
                    if (r.at < at || r.at - at != now.size() || std::memcmp(r.b.data() + at, now.data(), now.size()))
                        return fail("render_context");
                }
            }
            if (id_of(rc->GetAttachedCamera()) != camera) {
                // the camera's matrix goes to the viewpoint entity, whose members the final raw write puts back
                auto *cam = static_cast<CKCamera *>(camera ? ctx->GetObject(camera) : nullptr);
                if (camera && !cam) return fail("render_context");
                if (cam) rc->AttachViewpointToCamera(cam);
                else rc->DetachViewpointFromCamera();
            }
        }
        if (!r.done()) return fail("render_context");
    }
    codec_reset(ctx);   // the objects made or destroyed above are not in it
    if (!o.omits(CK_CALLBACKS)) {   // C7 render callbacks: an object whose containers are not the state's gets them again
        std::unordered_map<uint32_t, std::pair<const uint8_t *, uint32_t>> listed;
        reader r{s.parts[CK_CALLBACKS]};
        while (!r.bad && r.at < r.b.size()) {
            const uint32_t id = r.get<uint32_t>();
            uint32_t len = 0;
            const uint8_t *rec = r.get_bytes(len);
            listed[id] = {rec, len};
        }
        if (!r.done()) return fail("render_callbacks");
        CKRenderManager *rm = ctx->GetRenderManager();
        bytes now;
        for (CK_CLASSID cid : {CKCID_RENDEROBJECT, CKCID_MESH}) {
            const XObjectPointerArray &os = list(ctx, cid);
            for (int i = 0; i < os.Size(); ++i) {
                CKObject *ob = os[i];
                const bool mesh = cid == CKCID_MESH;
                const bytes none = mesh ? bytes{0, 0} : bytes{0};
                auto l = listed.find(id_of(ob));
                const bytes want = l != listed.end() ? bytes(l->second.first, l->second.first + l->second.second) : none;
                callbacks_record(ob, now);
                if (now == want) continue;
                reader x{want};
                if (mesh) {
                    auto *m = static_cast<RCKMesh *>(ob);
                    m->RemoveAllCallbacks();   // also drops their temporary callbacks from the render manager
                    m->m_RenderCallbacks = make_callbacks(x, rm);
                    m->m_SubMeshCallbacks = make_callbacks(x, rm);
                } else {
                    auto *ro = static_cast<RCKRenderObject *>(ob);
                    ro->RemoveAllCallbacks();
                    ro->*render_object_peek::container() = make_callbacks(x, rm);
                }
                callbacks_record(ob, now);
                if (!x.done() || now != want) return fail("render_callbacks");
            }
        }
    }
    if (!o.omits(CK_SOUND)) {   // C8 sound: each wave sound's members and source, then the minions made again
        reader r{s.parts[CK_SOUND]};
        const int n = r.get<int>();
        if (n != static_cast<int>(s.sources.size())) return fail("sound");
        std::unordered_map<uint32_t, void *> source_of;
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *w = static_cast<CKWaveSound *>(ctx->GetObject(r.get<uint32_t>()));
            if (!w) return fail("sound");
            source_of[id_of(w)] = w->m_Source;
            w->m_State = r.get<CKDWORD>(), w->m_AttachedObject = r.get<CK_ID>(), w->m_OldPosition = r.get<VxVector>();
            w->m_Position = r.get<VxVector>(), w->m_Direction = r.get<VxVector>(), w->m_FinalGain = r.get<float>();
            w->m_FadeTime = r.get<float>(), w->m_CurrentTime = r.get<float>(), w->m_BufferPos = r.get<int>();
            w->m_BufferSize = r.get<int>(), w->m_DataRead = r.get<int>(), w->m_DataToRead = r.get<int>();
            w->m_DataPlayed = r.get<int>(), w->m_OldCursorPos = r.get<int>(), w->m_Duration = r.get<int>();
            r.at += kSourceBytes;   // the source: written from s.sources
            if (!bmmo::sim::null_sound_source_set(w->m_Source, s.sources[i])) return fail("sound");
        }
        const int m = r.get<int>();
        if (m >= 0) {
            std::vector<bmmo::sim::null_sound_minion> minions = s.minions;
            for (int k = 0; k < m && !r.bad; ++k) {
                const uint32_t original = r.get<uint32_t>();
                r.at += 8 + 3 * sizeof(VxVector) + 4 + kSourceBytes;   // the rest: from s.minions
                if (!source_of.count(original)) return fail("sound");
                minions[k].original_source = source_of[original];
            }
            if (!bmmo::sim::null_sound_minions_set(ctx, minions)) return fail("sound");
        }
        if (!r.done()) return fail("sound");
    }
    if (!o.omits(CK_INPUT)) {   // C8 input
        reader r{s.parts[CK_INPUT]};
        if (r.get<uint8_t>()) {
            const auto in = r.get<bmmo::sim::null_input_state>();
            if (!bmmo::sim::null_input_state_set(ctx, in)) return fail("input");
        }
        if (!r.done()) return fail("input");
    }
    return true;
}

bool BtsCkAccess::restore_final(CKContext *ctx, const ck_state &s, const ck_options &o, std::string &error,
                                script_source *scripts) {
    codec_reset(ctx);
    auto fail = [&](const char *part) {
        error = std::string("the stored part ") + part + " does not read back";
        return false;
    };
    if (!o.omits(CK_ENTITIES)) {   // 3D entities, raw: no call after this re-derives a matrix or sets a cache bit
        reader r{s.parts[CK_ENTITIES]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *e = static_cast<RCK3dEntity *>(ctx->GetObject(r.get<uint32_t>()));
            const uint32_t parent = r.get<uint32_t>();
            const int children = r.get<int>();
            if (!e || id_of(e->m_Parent) != parent || children != e->m_Children.Size()) {
                error = "an entity's hierarchy differs after the restore";
                return false;
            }
            for (int k = 0; k < children; ++k) {
                CKObject *c = ctx->GetObject(r.get<uint32_t>());
                if (!c) return fail("entities");
                e->m_Children[k] = c;
            }
            e->m_LocalMatrix = r.get<VxMatrix>();
            e->m_WorldMatrix = r.get<VxMatrix>();
            e->m_InverseWorldMatrix = r.get<VxMatrix>();
            e->m_MoveableFlags = r.get<CKDWORD>();
            e->m_3dEntityFlags = r.get<CKDWORD>();
            e->m_LocalBoundingBox = r.get<VxBbox>();
            e->m_WorldBoundingBox = r.get<VxBbox>();
            e->m_HierarchicalBox = r.get<VxBbox>();
            e->m_RenderExtents = r.get<VxRect>();
            if (r.get<uint32_t>() != id_of(reinterpret_cast<CKObject *>(e->m_CurrentMesh))) {
                error = "an entity's current mesh differs after the restore";
                return false;
            }
            if (!read_node(r, e->m_SceneGraphNode, error)) return false;
        }
        if (!r.done()) return fail("entities");
    }
    if (!o.omits(CK_2D)) {   // 2D entities, raw (the parent through the API where it differs, first: every one whose
        // parent differs detached, then attached, so that no step meets a cycle)
        {
            std::vector<std::pair<RCK2dEntity *, uint32_t>> moves;
            reader r{s.parts[CK_2D]};
            const int n = r.get<int>();
            for (int i = 0; i < n && !r.bad; ++i) {
                auto *e = static_cast<RCK2dEntity *>(ctx->GetObject(r.get<uint32_t>()));
                const uint32_t parent = r.get<uint32_t>();
                r.get<uint32_t>();
                const int children = r.get<int>();
                r.at += static_cast<size_t>(children > 0 ? children : 0) * 4 + sizeof(VxRect) * 2 + 8;
                if (r.get<uint8_t>()) r.at += sizeof(VxRect);
                if (!e) return fail("2d_entities");
                if (id_of(e->m_Parent) != parent) moves.emplace_back(e, parent);
            }
            if (r.bad) return fail("2d_entities");
            for (auto &[e, parent] : moves)
                if (e->m_Parent) e->SetParent(nullptr);
            for (auto &[e, parent] : moves)
                if (parent) e->SetParent(static_cast<CK2dEntity *>(ctx->GetObject(parent)));
        }
        reader r{s.parts[CK_2D]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *e = static_cast<RCK2dEntity *>(ctx->GetObject(r.get<uint32_t>()));
            const uint32_t parent = r.get<uint32_t>(), material = r.get<uint32_t>();
            const int children = r.get<int>();
            if (!e) return fail("2d_entities");
            if (id_of(e->m_Parent) != parent) {
                error = "a 2D entity's parent differs after the restore";
                return false;
            }
            e->m_Material = static_cast<CKMaterial *>(ctx->GetObject(material));
            if (children != e->m_Children.Size()) {
                error = "a 2D entity's children differ after the restore";
                return false;
            }
            for (int k = 0; k < children; ++k)
                e->m_Children[k] = static_cast<CK2dEntity *>(ctx->GetObject(r.get<uint32_t>()));
            e->m_Rect = r.get<VxRect>(), e->m_SourceRect = r.get<VxRect>();
            e->m_Flags = r.get<CKDWORD>(), e->m_ZOrder = r.get<int>();
            const bool homogeneous = r.get<uint8_t>() != 0;
            if (homogeneous != (e->m_HomogeneousRect != nullptr)) {
                error = "a 2D entity's homogeneous rect was made or dropped after the state";
                return false;
            }
            if (homogeneous) *e->m_HomogeneousRect = r.get<VxRect>();
        }
        if (!r.done()) return fail("2d_entities");
        reader d{s.parts[CK_2D_DERIVED]};
        for (int i = 0; i < n && !d.bad; ++i) {
            auto *e = static_cast<RCK2dEntity *>(ctx->GetObject(d.get<uint32_t>()));
            if (!e) return fail("2d_derived");
            e->m_VtxPos = d.get<VxRect>(), e->m_SrcRect = d.get<VxRect>();
        }
        if (!d.done()) return fail("2d_derived");
    }
    if (!o.omits(CK_RENDER)) {
        reader r{s.parts[CK_RENDER]};
        auto *rm = static_cast<RCKRenderManager *>(ctx->GetRenderManager());
        if (r.get<uint8_t>()) {
            if (!rm) return fail("render_lists");
            for (XObjectPointerArray *a : {&rm->m_MovedEntities, &rm->m_Entities}) {
                const int n = r.get<int>();
                a->Resize(0);
                for (int k = 0; k < n; ++k)
                    if (CKObject *o = ctx->GetObject(r.get<uint32_t>())) a->PushBack(o);
            }
            if (!read_node(r, &rm->m_SceneGraphRootNode, error)) return false;
            // The transparent list and the nodes' draw stamps made again from the state's.
            const int t = r.get<int>();
            if (t < 0 || r.bad) return fail("render_lists");
            auto &tl = rm->m_SceneGraphRootNode.m_TransparentObjects;
            tl.Resize(0);
            for (int k = 0; k < t; ++k) {
                auto *e = static_cast<RCK3dEntity *>(ctx->GetObject(r.get<uint32_t>()));
                if (!e || !e->m_SceneGraphNode) return fail("render_lists");
                CKTransparentObject entry = {};
                entry.m_Node = e->m_SceneGraphNode;
                tl.PushBack(entry);
            }
            const int stamped = r.get<int>();
            if (stamped < 0 || r.bad) return fail("render_lists");
            std::unordered_map<uint32_t, CKDWORD> stamp;
            for (int k = 0; k < stamped && !r.bad; ++k) {
                const uint32_t id = r.get<uint32_t>();
                stamp[id] = r.get<CKDWORD>();
            }
            const XObjectPointerArray &es = list(ctx, CKCID_3DENTITY);
            for (int i = 0; i < es.Size(); ++i)
                if (CKSceneGraphNode *node = static_cast<RCK3dEntity *>(es[i])->m_SceneGraphNode) {
                    auto it = stamp.find(id_of(es[i]));
                    node->m_TimeFpsCalc = it == stamp.end() ? 0 : it->second;
                }
        }
        if (!r.done()) return fail("render_lists");
    }
    if (!o.omits(CK_BEHMANAGER)) {
        reader r{s.parts[CK_BEHMANAGER]};
        CKBehaviorManager *bm = ctx->GetBehaviorManager();
        for (XObjectPointerArray *a : {&bm->m_BeObjects, &bm->m_Behaviors}) {
            const int n = r.get<int>();
            a->Resize(0);
            for (int k = 0; k < n; ++k) {
                CKObject *o = ctx->GetObject(r.get<uint32_t>());
                if (!o) return fail("behaviour_manager");
                a->PushBack(o);
            }
        }
        bm->m_BeObjectNextFrame.Clear();
        const int next = r.get<int>();
        for (int k = 0; k < next; ++k) {
            const uint32_t key = r.get<uint32_t>();
            const int v = r.get<int>();
            bm->m_BeObjectNextFrame.Insert(key, v, TRUE);
        }
        if (!r.done()) return fail("behaviour_manager");
    }
    if (!scripts && !o.omits(CK_BEHAVIOURS)) {   // behaviour flags again: a call of phases T to P may have set or cleared one
        reader r{s.parts[CK_BEHAVIOURS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *b = static_cast<CKBehavior *>(ctx->GetObject(r.get<uint32_t>()));
            const CKDWORD flags = r.get<CKDWORD>();
            r.get<float>();
            if (b) b->SetFlags(static_cast<CK_BEHAVIOR_FLAGS>(flags));
            // IO flags again: a handler of phase P may have activated an output (a contact block's data, cleared)
            const int ins = r.get<int>();
            for (int k = 0; k < ins; ++k) {
                const CKDWORD f = r.get<CKDWORD>();
                if (b && k < b->m_InputArray.Size()) put_flags(b->m_InputArray[k], f);
            }
            const int outs = r.get<int>();
            for (int k = 0; k < outs; ++k) {
                const CKDWORD f = r.get<CKDWORD>();
                if (b && k < b->m_OutputArray.Size()) put_flags(b->m_OutputArray[k], f);
            }
            const int delayed = r.get<int>();
            if (delayed > 0) r.at += delayed * sizeof(uint32_t);
        }
        if (!r.done()) return fail("behaviours");
    }
    {   // the allocator and the object flags
        CKObjectManager *om = ctx->m_ObjectManager;
        if (om->m_ObjectCount > s.object_count)
            for (int id = s.object_count + 1; id <= om->m_ObjectCount; ++id)
                if (om->m_Objects[id]) {
                    error = "an object above the state's last id is still alive";
                    return false;
                }
        if (s.object_count >= om->m_AllocatedObjectCount) {
            error = "the id table is smaller than the state's";
            return false;
        }
        om->m_ObjectCount = s.object_count;
        for (int id = 1; id <= s.object_count; ++id)
            if (CKObject *o = om->m_Objects[id]) put_flags(o, static_cast<CKDWORD>(s.object_entry(id)));
        reader r{s.parts[CK_ALLOCATOR]};
        const int free_count = r.get<int>();
        om->m_FreeObjectIDs.Resize(0);
        for (int k = 0; k < free_count; ++k) om->m_FreeObjectIDs.PushBack(r.get<uint32_t>());
        auto get_list = [&](XObjectArray &a, const std::vector<uint32_t> &was) {
            const int n = r.get<int>(), same = r.get<int>();
            a.Resize(0);
            for (int k = 0; k < same; ++k) a.PushBack(was[k]);
            for (int k = same; k < n; ++k) a.PushBack(r.get<uint32_t>());
        };
        const int classes = r.get<int>();
        if (classes != om->m_ClassLists.Size()) return fail("allocator");
        static const std::vector<uint32_t> none;
        for (int c = 0; c < classes; ++c)
            get_list(om->m_ClassLists[c], c < static_cast<int>(s.base->class_lists.size()) ? s.base->class_lists[c] : none);
        get_list(om->m_DynamicObjects, s.base->dynamic);
        if (!r.done()) return fail("allocator");
    }
    if (scripts) {   // again, for the reason above; the parts before wrote without a word, so all is read again
        scripts->image.Restored();
        if (!scripts->image.Restore(s.scripts, error)) return false;
    }
    return true;
}

std::string BtsCkAccess::differing_parts(const ck_state &a, const ck_state &b) {
    std::string out;
    if (a.scripts.layout && b.scripts.layout && reck2::image::first_difference(a.scripts, b.scripts)) out = "script_image";
    for (int p = 0; p < CK_PART_COUNT; ++p)
        if (ck_part_compared(p) && a.parts[p] != b.parts[p]) out += std::string(out.empty() ? "" : ", ") + ck_part_name(p);
    return out;
}

namespace {
std::string compare_parts(const ck_state &a, const ck_state &b, const ck_options &o);
}

// The first difference named (compare_parts), with the bytes around it in both states (16 from the first differing
// byte, hex), so a log shows the values and not only the field.
uint32_t BtsCkAccess::message_recipient(CKMessage *m) { return static_cast<uint32_t>(m->m_Recipient); }

bool BtsCkAccess::unborn(CKContext *ctx, const ck_state &s, std::vector<uint32_t> &ids, std::string &why) {
    (void)why;
    CKObjectManager *om = ctx->m_ObjectManager;
    // a TT Simple Shadow's material is made again by its block's handler, not here
    std::unordered_set<uint32_t> shadow_materials;
    {
        reader r{s.parts[CK_SHADOW]};
        while (!r.bad && r.at < r.b.size()) {
            r.get<uint32_t>();
            const BtsShadowImage x = read_shadow(r);
            if (x.exists) shadow_materials.insert(x.matID);
        }
    }
    for (int id = 1; id <= s.object_count; ++id) {
        const uint64_t was = s.object_entry(static_cast<uint32_t>(id));
        CKObject *now = id <= om->m_ObjectCount ? om->m_Objects[id] : nullptr;
        if (!was || (now && same_object(was, entry_of(now)))) continue;
        const CK_CLASSID c = class_of(was);
        if (!(c == CKCID_2DENTITY || (c == CKCID_MATERIAL && !shadow_materials.count(static_cast<uint32_t>(id)))))
            continue;   // a class not made here: the check's to judge
        // Its id may be another object's now (one the game destroyed before it made this one): that one goes first,
        // as the restore would take it away anyway, when it is of a class a restore may destroy.
        if (now && !born_allowed(now->GetClassID())) continue;
        ids.push_back(static_cast<uint32_t>(id));
    }
    return true;
}

bool BtsCkAccess::make_unborn(CKContext *ctx, const ck_state &s, const std::vector<uint32_t> &ids, std::string &error) {
    CKObjectManager *om = ctx->m_ObjectManager;
    // every object made here gets an id past the state's last one first, then moves to its own
    if (om->m_AllocatedObjectCount <= s.object_count + 1 + static_cast<int>(ids.size())) {
        const int grown = s.object_count + 4096 + static_cast<int>(ids.size());
        auto **table = new CKObject *[grown];
        std::memset(table, 0, sizeof(CKObject *) * static_cast<size_t>(grown));
        if (om->m_Objects) {
            std::memcpy(table, om->m_Objects, sizeof(CKObject *) * static_cast<size_t>(om->m_AllocatedObjectCount));
            delete[] om->m_Objects;
        }
        om->m_Objects = table;
        om->m_AllocatedObjectCount = grown;
    }
    if (om->m_ObjectCount < s.object_count) om->m_ObjectCount = s.object_count;
    om->m_FreeObjectIDs.Resize(0);
    {   // the objects sitting at their ids go first (their array cells cleared, as before any destruction)
        ck_plan gone;
        for (uint32_t id : ids)
            if (static_cast<int>(id) <= om->m_ObjectCount && om->m_Objects[id]) gone.born.push_back(id);
        if (!gone.born.empty()) {
            clear_born_cells(ctx, gone);
            destroy_born(ctx, gone);
            om->m_FreeObjectIDs.Resize(0);
        }
    }
    std::unordered_map<uint32_t, std::string> names(s.names.begin(), s.names.end());
    std::unordered_set<uint32_t> made(ids.begin(), ids.end());
    for (uint32_t id : ids) {
        const uint64_t was = s.object_entry(id);
        const bool dynamic = (static_cast<CKDWORD>(was) & CK_OBJECT_DYNAMIC) != 0;
        const std::string &name = names[id];
        CKObject *o = ctx->CreateObject(class_of(was), name.empty() ? nullptr : const_cast<CKSTRING>(name.c_str()),
                                        dynamic ? CK_OBJECTCREATION_DYNAMIC : CK_OBJECTCREATION_NONAMECHECK);
        if (!o || om->m_Objects[id]) return error = "an object of the state could not be made", false;
        const CK_ID fresh = o->GetID();
        om->m_Objects[fresh] = nullptr;
        om->m_Objects[id] = o;
        o->m_ID = id;
        // the lists that name it by id (the steps before the allocator's final write walk them)
        for (int c = 0; c < om->m_ClassLists.Size(); ++c)
            for (int k = 0; k < om->m_ClassLists[c].Size(); ++k)
                if (om->m_ClassLists[c][k] == fresh) om->m_ClassLists[c][k] = id;
        for (int k = 0; k < om->m_DynamicObjects.Size(); ++k)
            if (om->m_DynamicObjects[k] == fresh) om->m_DynamicObjects[k] = id;
    }
    {   // the scenes the state lists them in
        reader r{s.parts[CK_SCENES]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            auto *scene = static_cast<CKScene *>(ctx->GetObject(r.get<uint32_t>()));
            const int count = r.get<int>();
            for (int k = 0; k < count && !r.bad; ++k) {
                const uint32_t id = r.get<uint32_t>();
                r.get<CKDWORD>();
                if (scene && made.count(id)) scene->AddObjectToScene(static_cast<CKSceneObject *>(ctx->GetObject(id)), FALSE);
            }
        }
        if (r.bad) return error = "the stored scenes do not read back", false;
    }
    {   // a 2D entity's homogeneous rect is made with it (the restore writes its value)
        reader e{s.parts[CK_2D]};
        const int m = e.get<int>();
        for (int i = 0; i < m && !e.bad; ++i) {
            const uint32_t id = e.get<uint32_t>();
            e.get<uint32_t>(), e.get<uint32_t>();
            const int children = e.get<int>();
            e.at += static_cast<size_t>(children > 0 ? children : 0) * 4 + sizeof(VxRect) * 2 + 8;
            const bool homogeneous = e.get<uint8_t>() != 0;
            if (homogeneous) e.at += sizeof(VxRect);
            if (!made.count(id)) continue;
            auto *x = static_cast<RCK2dEntity *>(ctx->GetObject(id));
            if (x && homogeneous && !x->m_HomogeneousRect) x->m_HomogeneousRect = new VxRect();
        }
    }
    return true;
}

// The live members of a state read from bytes: its messages made as objects from what the parts say of them, in the
// order a restore takes them, and the sound sources and minions (the fields a part does not carry are the live
// source's: they are fixed when a source is made).
bool BtsCkAccess::revive(CKContext *ctx, ck_state &s, std::string &error) {
    auto message = [&](reader &r) {
        auto *m = new CKMessage(ctx);
        m->m_MessageType = r.get<int32_t>();
        m->m_Sender = r.get<uint32_t>();
        m->m_SendingType = static_cast<CK_MESSAGE_SENDINGTYPE>(r.get<int32_t>());
        m->m_Recipient = r.get<uint32_t>();
        const int n = r.get<int32_t>();
        for (int i = 0; i < n && !r.bad; ++i) {
            if (!m->m_Parameters) m->m_Parameters = new XObjectArray();
            m->m_Parameters->PushBack(r.get<uint32_t>());
        }
        s.messages.push_back(m);
    };
    {
        reader r{s.parts[CK_BEOBJECTS]};
        const int n = r.get<int>();
        for (int i = 0; i < n && !r.bad; ++i) {
            r.get<uint32_t>(), r.get<int>(), r.get<int>(), r.get<float>();
            const int count = r.get<int>();
            for (int k = 0; k < count && !r.bad; ++k) message(r);
        }
        if (!r.done()) return error = "the BeObjects part of the state does not parse", false;
    }
    {
        reader r{s.parts[CK_MESSAGES]};
        const int types = r.get<int>();
        for (int t = 0; t < types && !r.bad; ++t) {
            const int n = r.get<int>();
            for (int k = 0; k < n && !r.bad; ++k) r.get<uint32_t>(), r.get<uint32_t>(), r.get<uint32_t>();
        }
        const int received = r.get<int>();
        for (int k = 0; k < received && !r.bad; ++k) message(r);
        const int last = r.get<int>();
        for (int k = 0; k < last && !r.bad; ++k) r.get<uint32_t>();
        if (!r.done()) return error = "the messages part of the state does not parse", false;
    }
    {
        auto source = [&](reader &r, bmmo::sim::null_sound_source &x) {
            x.exists = r.get<int>(), x.type = r.get<int>(), x.play_position = r.get<int>(), x.playing = r.get<int>();
            x.settings.m_Gain = r.get<float>(), x.settings.m_Eq = r.get<float>(), x.settings.m_Pitch = r.get<float>();
            x.settings.m_Priority = r.get<float>(), x.settings.m_Pan = r.get<float>();
            x.settings_3d.m_Position = r.get<VxVector>();
        };
        reader r{s.parts[CK_SOUND]};
        const int n = r.get<int>();
        std::unordered_map<uint32_t, bmmo::sim::null_sound_source> live;
        for (int i = 0; i < n && !r.bad; ++i) {
            const uint32_t id = r.get<uint32_t>();
            auto *w = static_cast<CKWaveSound *>(ctx->GetObject(id));
            r.get<CKDWORD>(), r.get<CK_ID>(), r.get<VxVector>(), r.get<VxVector>(), r.get<VxVector>();
            r.get<float>(), r.get<float>(), r.get<float>();
            for (int k = 0; k < 7; ++k) r.get<int>();
            bmmo::sim::null_sound_source x{};
            if (!w || !bmmo::sim::null_sound_source_get(w->m_Source, x))
                return error = "a wave sound of the state is not in this world", false;
            live[id] = x;
            source(r, x);
            s.sources.push_back(x);
        }
        const int m = r.get<int>();
        for (int k = 0; k < m && !r.bad; ++k) {
            bmmo::sim::null_sound_minion x{};
            const uint32_t original = r.get<uint32_t>();
            x.entity = r.get<CK_ID>(), x.original_sound = r.get<CK_ID>(), x.position = r.get<VxVector>();
            x.direction = r.get<VxVector>(), x.old_position = r.get<VxVector>(), x.time_stamp = r.get<float>();
            if (!live.count(original)) return error = "a sound minion's wave sound is not in this world", false;
            x.source = live[original];
            source(r, x.source);
            s.minions.push_back(x);
        }
        if (!r.done()) return error = "the sound part of the state does not parse", false;
    }
    return true;
}

std::string BtsCkAccess::compare(const ck_state &a, const ck_state &b, const ck_options &o) {
    std::string named = compare_parts(a, b, o);
    if (named.empty()) return named;
    for (int p = 0; p < CK_PART_COUNT; ++p) {
        if (!ck_part_compared(p) || o.omits(p) || a.parts[p] == b.parts[p]) continue;
        size_t at = 0;
        while (at < a.parts[p].size() && at < b.parts[p].size() && a.parts[p][at] == b.parts[p][at]) ++at;
        auto hex = [&](const bytes &x) {
            std::string h;
            char c[4];
            for (size_t i = at; i < x.size() && i < at + 16; ++i) std::snprintf(c, sizeof c, "%02x", x[i]), h += c;
            return h.empty() ? std::string("(end)") : h;
        };
        named += " [byte " + std::to_string(at) + ": " + hex(a.parts[p]) + " / " + hex(b.parts[p]) + "]";
        break;
    }
    return named;
}

namespace {
std::string compare_parts(const ck_state &a, const ck_state &b, const ck_options &o) {
    if (a.scripts.layout && b.scripts.layout)
        if (const auto item = reck2::image::first_difference(a.scripts, b.scripts))
            return (item->kind == reck2::image::ItemKind::Value ? "parameters: id " : "behaviours: id ") +
                   std::to_string(item->object) + (item->kind == reck2::image::ItemKind::Delayed ? " delayed links" : "");
    for (int p = 0; p < CK_PART_COUNT; ++p) {
        if (!ck_part_compared(p) || o.omits(p) || a.parts[p] == b.parts[p]) continue;
        size_t at = 0;
        while (at < a.parts[p].size() && at < b.parts[p].size() && a.parts[p][at] == b.parts[p][at]) ++at;
        if (p == CK_BEHAVIOURS) {   // name the behaviour and the field
            reader x{a.parts[p]}, y{b.parts[p]};
            const int n = x.get<int>();
            y.get<int>();
            for (int i = 0; i < n && !x.bad && !y.bad; ++i) {
                const size_t start = x.at;
                const uint32_t id = x.get<uint32_t>();
                y.get<uint32_t>();
                const char *field = nullptr;
                if (x.get<CKDWORD>() != y.get<CKDWORD>()) field = "flags";
                if (x.get<float>() != y.get<float>() && !field) field = "last execution time";
                for (int io = 0; io < 2; ++io) {
                    const int m = x.get<int>();
                    if (m != y.get<int>() && !field) field = "IO count";
                    for (int k = 0; k < m; ++k)
                        if (x.get<CKDWORD>() != y.get<CKDWORD>() && !field) field = io ? "output flags" : "input flags";
                }
                const int d = x.get<int>();
                if (d != y.get<int>() && !field) field = "delayed links";
                for (int k = 0; k < d; ++k)
                    if (x.get<uint32_t>() != y.get<uint32_t>() && !field) field = "delayed links";
                if (field || x.at > at) {
                    (void)start;
                    return std::string("behaviours: id ") + std::to_string(id) + " " + (field ? field : "?");
                }
            }
        }
        if (p == CK_ARRAYS) {   // name the array
            reader x{a.parts[p]}, y{b.parts[p]};
            const int n = x.get<int>();
            y.get<int>();
            for (int i = 0; i < n && !x.bad; ++i) {
                const uint32_t id = x.get<uint32_t>();
                const int cols = x.get<int>(), rows = x.get<int>();
                const uint32_t id_b = y.get<uint32_t>();
                y.get<int>();
                const int rows_b = y.get<int>();
                std::vector<int> types(cols);
                for (int c = 0; c < cols; ++c) types[c] = x.get<int>(), y.get<int>();
                for (reader *z : {&x, &y})
                    for (int row = 0; row < (z == &x ? rows : rows_b) && !z->bad; ++row)
                        for (int c = 0; c < cols; ++c) {
                            uint32_t len = 0;
                            if (types[c] == CKARRAYTYPE_STRING) z->get<uint8_t>(), z->get_bytes(len);
                            else if (types[c] == CKARRAYTYPE_PARAMETER) {
                                if (z->get<uint32_t>()) z->get_bytes(len);
                            } else z->get<uint32_t>();
                        }
                if (x.at > at || id != id_b)
                    return "arrays: id " + std::to_string(id) + " rows " + std::to_string(rows) + " / " +
                           std::to_string(rows_b);
            }
        }
        if (p == CK_PARTICLES) {   // name the block and the region of its emitter
            reader x{a.parts[p]};
            while (!x.bad && x.at < x.b.size()) {
                const uint32_t id = x.get<uint32_t>();
                uint32_t len = 0;
                const size_t start = x.at + 4;
                x.get_bytes(len);
                if (x.at <= at) continue;
                int size = 0, pool = 0;
                std::memcpy(&size, a.parts[p].data() + start, 4);
                std::memcpy(&pool, a.parts[p].data() + start + 4 + size, 4);
                const size_t rel = at - start;
                std::string where;
                if (rel < 4u + size) where = "object byte " + std::to_string(rel - 4);
                else {
                    const size_t q = rel - 8 - size;
                    const size_t each = (len - 8 - size - 12) / (pool > 0 ? pool : 1);
                    where = "pool " + std::to_string(pool) + ", particle " + std::to_string(q / (each ? each : 1)) +
                            " byte " + std::to_string(q % (each ? each : 1)) + " of " + std::to_string(each);
                }
                return "particles: block " + std::to_string(id) + " " + where;
            }
        }
        if (p == CK_2D) {   // name the 2D entity and the field
            reader x{a.parts[p]};
            const int n = x.get<int>();
            for (int i = 0; i < n && !x.bad; ++i) {
                const size_t start = x.at;
                const uint32_t id = x.get<uint32_t>();
                x.get<uint32_t>(), x.get<uint32_t>();
                const int children = x.get<int>();
                x.at += children * 4;
                const size_t fixed = x.at;
                x.at += sizeof(VxRect) * 2 + 8;
                const bool h = x.get<uint8_t>() != 0;
                if (h) x.at += sizeof(VxRect);
                if (x.at <= at) continue;
                const char *field = at < start + 12 ? "parent or material" : at < fixed ? "children"
                                  : at < fixed + 16 ? "rect" : at < fixed + 32 ? "source rect"
                                  : at < fixed + 36 ? "flags" : at < fixed + 40 ? "z order" : "homogeneous rect";
                return "2d_entities: id " + std::to_string(id) + " " + field;
            }
        }
        if (p >= CK_MATERIALS && p <= CK_MESHES) {   // name the object (its record, or the list, differs)
            reader x{a.parts[p]}, y{b.parts[p]};
            while (!x.bad && x.at < x.b.size()) {
                const uint32_t id = x.get<uint32_t>(), id_b = y.get<uint32_t>();
                uint32_t len = 0, len_b = 0;
                x.get_bytes(len), y.get_bytes(len_b);
                if (x.at > at || id != id_b) return std::string(ck_part_name(p)) + ": id " + std::to_string(id);
            }
            return std::string(ck_part_name(p)) + ": the list of records differing from the first state";
        }
        if (p == CK_PARAMS) {   // name the parameter
            reader x{a.parts[p]};
            while (!x.bad && x.at < x.b.size()) {
                const uint32_t id = x.get<uint32_t>();
                uint32_t len = 0;
                x.get_bytes(len);
                if (x.at > at) return std::string("parameters: id ") + std::to_string(id);
            }
        }
        if (p == CK_ENTITIES) {   // name the entity and the field
            reader x{a.parts[p]};
            const int n = x.get<int>();
            for (int i = 0; i < n && !x.bad; ++i) {
                const size_t start = x.at;
                const uint32_t id = x.get<uint32_t>();
                x.get<uint32_t>();
                const int children = x.get<int>();
                x.at += children * 4;
                const size_t fixed = x.at;
                x.at += sizeof(VxMatrix) * 3 + 8 + sizeof(VxBbox) * 3 + sizeof(VxRect) + 4;
                skip_node(x);
                if (x.at <= at) continue;
                static const std::pair<size_t, const char *> fields[] = {
                    {0, "local matrix"}, {64, "world matrix"}, {128, "inverse world matrix"}, {192, "moveable flags"},
                    {196, "3d entity flags"}, {200, "local box"}, {224, "world box"}, {248, "hierarchical box"},
                    {272, "render extents"}, {288, "current mesh"}, {292, "scene-graph node"}};
                const char *field = at < fixed ? "parent or children" : "?";
                for (auto &[o, name] : fields)
                    if (at >= fixed && at - fixed >= o) field = name;
                (void)start;
                char extra[96] = "";
                if (at >= fixed && at - fixed >= 292) {   // which field of the node
                    const size_t rel = at - fixed - 292;
                    static const std::pair<size_t, const char *> node[] = {
                        {0, "presence"}, {1, "flags"}, {5, "index"}, {9, "box"}, {33, "priority"}, {35, "max priority"},
                        {37, "render context mask"}, {41, "entity mask"}, {45, "children to parse"}, {49, "parent"},
                        {53, "child count"}, {57, "children order"}};
                    const char *f = "?";
                    for (auto &[o, n] : node)
                        if (rel >= o) f = n;
                    uint32_t va = 0, vb = 0;
                    if (rel >= 1 && rel < 9) {
                        const size_t q = fixed + 292 + (rel < 5 ? 1 : 5);
                        std::memcpy(&va, a.parts[p].data() + q, 4);
                        std::memcpy(&vb, b.parts[p].data() + q, 4);
                    }
                    std::snprintf(extra, sizeof(extra), ": %s %08x / %08x", f, va, vb);
                }
                if (at >= fixed && at - fixed >= 192 && at - fixed < 200) {
                    uint32_t va = 0, vb = 0;
                    std::memcpy(&va, a.parts[p].data() + fixed + (at - fixed >= 196 ? 196 : 192), 4);
                    std::memcpy(&vb, b.parts[p].data() + fixed + (at - fixed >= 196 ? 196 : 192), 4);
                    std::snprintf(extra, sizeof(extra), " %08x / %08x", va, vb);
                }
                return std::string("entities: id ") + std::to_string(id) + " " + field + extra;
            }
        }
        return std::string(ck_part_name(p)) + " (byte " + std::to_string(at) + " of " + std::to_string(a.parts[p].size()) +
               " / " + std::to_string(b.parts[p].size()) + ")";
    }
    return "";
}
}  // namespace

// ------------------------------------------------------------------------------------------------- --script-image

namespace {
double since(std::chrono::steady_clock::time_point &t) {
    const auto now = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(now - t).count();
    t = now;
    return ms;
}
}  // namespace

void script_source::list() {
    image.Refresh();
    if (listed_ == image.Relaid()) return;
    listed_ = image.Relaid();
    blocks_.Resize(0), values_.Resize(0);
    const XObjectPointerArray &bs = ::list(ctx_, CKCID_BEHAVIOR);
    for (int i = 0; i < bs.Size(); ++i) {
        auto *b = static_cast<CKBehavior *>(bs[i]);
        bool special = false;
        for (int k = 0; b->IsUsingFunction() && k < b->GetLocalParameterCount() && !special; ++k) {
            CKParameter *p = b->GetLocalParameter(k);
            special = p && (p->GetGUID() == CKPGUID_POINTER || p->GetGUID() == CKPGUID_VOIDBUF);
        }
        if (special) blocks_.PushBack(b);
    }
    const XObjectPointerArray &ps = ::list(ctx_, CKCID_PARAMETER);
    for (int i = 0; i < ps.Size(); ++i)
        if (auto *p = static_cast<CKParameter *>(ps[i]); dependency_type(p->GetGUID()) || heap_type(p)) values_.PushBack(p);
}

// Where the image holds what a capture writes: per kind and object the item, per link its 8 bytes in the block.
struct script_source::index {
    int made_for = -1;
    std::vector<uint32_t> item[3], link;
    size_t count[3] = {};
};

std::string script_source::check() {
    using namespace reck2::image;
    image.Refresh();
    const std::vector<Item> &items = image.Layout()->items();
    const std::vector<uint8_t> &block = image.Block();
    if (!index_) index_ = std::make_unique<index>();
    index &x = *index_;
    constexpr uint32_t none = 0xFFFFFFFFu;
    if (x.made_for != image.Relaid()) {
        x = index{};
        x.made_for = image.Relaid();
        const size_t ids = static_cast<size_t>(ctx_->m_ObjectManager->GetObjectsCount()) + 1;
        for (std::vector<uint32_t> *v : {&x.item[0], &x.item[1], &x.item[2], &x.link}) v->assign(ids, none);
        for (uint32_t i = 0; i < items.size(); ++i) {
            const int kind = static_cast<int>(items[i].kind);
            x.item[kind][items[i].object] = i, ++x.count[kind];
            if (items[i].kind != ItemKind::Behavior) continue;
            auto *b = static_cast<CKBehavior *>(ctx_->GetObject(items[i].object));
            const int links = b->GetSubBehaviorLinkCount();   // the last of the behaviour's bytes
            for (int k = 0; k < links; ++k)
                x.link[id_of(b->GetSubBehaviorLink(k))] =
                    items[i].offset + 4 + items[i].capacity - 8 * static_cast<uint32_t>(links - k);
        }
    }
    auto held = [&](ItemKind kind, uint32_t id) {
        const uint32_t i = x.item[static_cast<int>(kind)][id];
        return i == none ? std::span<const uint8_t>{} : value(items[i], block);
    };
    auto differs = [&](const char *what, uint32_t id) {   // with the names up to the root script
        std::string out = std::string(what) + " id " + std::to_string(id);
        CKObject *o = ctx_->GetObject(id);
        for (const char *sep = ": "; o; sep = " < ") {
            out += std::string(sep) + (o->GetName() ? o->GetName() : "?");
            if (CKBehavior *b = CKBehavior::Cast(o)) o = b->GetParent();
            else if (CKParameter *p = CKParameter::Cast(o)) o = p->GetOwner();
            else if (CKParameterOperation *op = CKParameterOperation::Cast(o)) o = op->GetOwner();
            else o = nullptr;
        }
        return out;
    };
    ck_state now;
    BtsCkAccess::capture_scripts(ctx_, now);
    size_t behaviours = 0, delayed = 0, values = 0;
    bytes want;
    for (reader r{now.parts[CK_BEHAVIOURS], 4}; r.at < r.b.size();) {
        const uint32_t id = r.get<uint32_t>();
        want.clear();
        writer w{want};
        w.put(r.get<CKDWORD>()), w.put(r.get<float>());
        for (int side = 0; side < 2; ++side)
            for (int k = r.get<int>(); k > 0; --k) w.put(r.get<CKDWORD>());
        const auto have = held(ItemKind::Behavior, id);
        if (have.size() < want.size() || std::memcmp(have.data(), want.data(), want.size())) return differs("behaviour", id);
        ++behaviours;
        const size_t waiting = 4 * static_cast<size_t>(std::max(r.get<int>(), 0));
        const auto list = held(ItemKind::Delayed, id);
        if (list.size() != waiting || (waiting && std::memcmp(list.data(), r.b.data() + r.at, waiting)))
            return differs("delayed links of behaviour", id);
        delayed += x.item[1][id] != none;
        r.at += waiting;
    }
    for (reader r{now.parts[CK_LINKS], 4}; r.at < r.b.size(); r.at += 8) {
        const uint32_t id = r.get<uint32_t>();
        if (x.link[id] == none || std::memcmp(block.data() + x.link[id], r.b.data() + r.at, 8)) return differs("link", id);
    }
    for (reader r{now.parts[CK_PARAMS]}; r.at < r.b.size(); ++values) {
        const uint32_t id = r.get<uint32_t>();
        uint32_t n = 0;
        const uint8_t *v = r.get_bytes(n);
        const auto have = held(ItemKind::Value, id);
        if (x.item[2][id] == none || have.size() != n || (n && std::memcmp(have.data(), v, n))) return differs("parameter", id);
    }
    if (x.count[0] != behaviours || x.count[1] != delayed || x.count[2] != values) return "an object of the image is in no capture";
    return "";
}

script_source::script_source(CKContext *ctx) : image(ctx, plain_value), ctx_(ctx) {}
script_source::~script_source() = default;

// The tick's scripts saved both ways, compared with the last tick's, and written back to the last tick's and forward
// again: half of the two writes is a restore over one tick. The world is as before afterwards.
script_source::times script_source::measure() {
    times t;
    std::string e;
    const ck_options all;
    auto now = std::make_unique<ck_state>();
    if (before_)   // the buffers a host would keep for it, so that the times hold no memory taken anew
        for (int p : {CK_BEHAVIOURS, CK_LINKS, CK_PARAMS}) now->parts[p].reserve(before_->parts[p].size() + 4096);
    if (before_) now->scripts.block.reserve(before_->scripts.block.size() + 4096);
    auto at = std::chrono::steady_clock::now();
    image.Refresh();
    t.refresh = since(at);
    t.items = image.LastRead().size();
    std::vector<size_t> roots;
    for (const uint32_t i : image.LastRead()) {
        roots.push_back(image.Layout()->segment_of(i));
        t.bytes += value(image.Layout()->items()[i], image.Block()).size();
    }
    std::sort(roots.begin(), roots.end());
    t.roots = static_cast<size_t>(std::unique(roots.begin(), roots.end()) - roots.begin());
    since(at);
    now->scripts.layout = image.Layout();
    now->scripts.block.assign(image.Block().begin(), image.Block().end());
    t.save = t.refresh + since(at);
    BtsCkAccess::capture_scripts(ctx_, *now);
    t.old_save = since(at);
    if (before_ && before_->scripts.layout == now->scripts.layout) {
        // equal contents: the whole of both is looked at
        const reck2::image::Saved copy = now->scripts;
        const bytes parts[] = {now->parts[CK_BEHAVIOURS], now->parts[CK_LINKS], now->parts[CK_PARAMS]};
        since(at);
        bool equal = !reck2::image::first_difference(copy, now->scripts);
        t.compare = since(at);
        for (int p : {CK_BEHAVIOURS, CK_LINKS, CK_PARAMS}) equal = equal && parts[p - CK_BEHAVIOURS] == now->parts[p];
        t.old_compare = since(at);
        if (!equal) return t;
        if (!image.Restore(before_->scripts, e) || !image.Restore(now->scripts, e)) return t;
        t.restore = since(at) / 2;
        BtsCkAccess::restore_scripts(ctx_, *before_, all, e), BtsCkAccess::restore_scripts(ctx_, *now, all, e);
        t.old_restore = since(at) / 2;
        image.Restored();   // the old way writes without a word
        image.Refresh();
    }
    before_ = std::move(now);
    return t;
}

#endif
