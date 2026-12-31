#include "studio_witness.h"

#if BMMO_CK_SNAPSHOTS

#include "CKAll.h"
#include "CKSceneGraph.h"
#include "RCK3dEntity.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

namespace studio_witness {
namespace {

// Blocks with an address in a local parameter, by prototype.
constexpr const char *kMadeAgain[] = {
    "SetPhysicsForce", "Set Physics Slider", "Set Physics Ball Joint", "Set Physics Hinge", "Set Physics Spring",
    "PhysicsCollDetection", "PhysicsContinuousContact", "Particle Systems", "Calculator", "TT Sky"};

uint64_t fnv64(const void *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t *>(p)[i]) * 1099511628211ull;
    return h;
}

struct writer {
    std::vector<uint8_t> &b;
    template <class T> void put(const T &v) {
        const auto *p = reinterpret_cast<const uint8_t *>(&v);
        b.insert(b.end(), p, p + sizeof(T));
    }
};

uint32_t id_of(CKObject *o) { return o ? static_cast<uint32_t>(o->GetID()) : 0u; }
// A copy: CK fills one list of its own at every call.
XObjectPointerArray list(CKContext *ctx, CK_CLASSID c) { return ctx->GetObjectListByType(c, TRUE); }

// An entity's scene-graph node: the scalars the render manager keeps per node, the parent and the children in order
// (as their entities' ids). The time stamp m_TimeFpsCalc is left out; the caller has it.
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

// The fixed rule for the objects whose CKSaveObjectState is not taken: those whose save reaches a parameter of a type
// whose save function is not usable (unsaveable_type): such a parameter itself, a BeObject with such an attribute
// parameter, a data array with such a column; and behaviors (below). Decided from the structure, never by catching a
// fault.
bool unsaveable(CKParameter *p) { return p && unsaveable_type(p->GetParameterType()); }
// What differs from world to world: the machine's free memory; in the record of TT Extra's small balls their lifetimes,
// numbers of a counter that every context of the process shares (NextObjectLifetime in CK2), and nothing else there.
struct ThisRunOnly {
    const char *block;
    CKGUID type;   // of its parameters; none: all of them
};
const ThisRunOnly kThisRunOnly[] = {{"TT GetMemoryStatus", CKGUID(0, 0)}, {"TT Extra", CKPGUID_VOIDBUF}};
const char *owner_block(CKParameter *p) {
    CKObject *owner = p->GetOwner();
    return owner && owner->GetClassID() == CKCID_BEHAVIOR ? static_cast<CKBehavior *>(owner)->GetPrototypeName() : nullptr;
}
bool this_run_only(CKObject *o) {
    if (!CKIsChildClassOf(o, CKCID_PARAMETER)) return false;
    auto *p = static_cast<CKParameter *>(o);
    const char *block = owner_block(p);
    return block && std::ranges::any_of(kThisRunOnly, [&](const ThisRunOnly &row) {
        return !std::strcmp(row.block, block) && (!row.type.IsValid() || row.type == p->GetGUID());
    });
}
bool witness_skips(CKContext *ctx, CKObject *o) {
    if (CKIsChildClassOf(o, CKCID_PARAMETER)) {
        auto *p = static_cast<CKParameter *>(o);
        if (unsaveable(p)) return true;
        // The address local of such a block names what a restore makes again elsewhere (a Calculator's node stack, a
        // physics handle, a sky's entity). Every other such parameter is witnessed.
        if (p->GetGUID() != CKPGUID_POINTER && p->GetGUID() != CKPGUID_VOIDBUF) return false;
        const char *prototype = owner_block(p);
        return prototype && std::ranges::any_of(kMadeAgain, [&](const char *name) { return !std::strcmp(name, prototype); });
    }
    // A building block's memory save holds no run state (it returns before its locals), and a graph's holds its
    // sub-behaviors' local parameters, dependency options among them; the local parameters are witnessed as objects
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

void take(CKContext *ctx, Witness &out, bool other_world) {
    out = {};
    CKObjectManager *om = ctx->m_ObjectManager;
    std::vector<uint8_t> buf;
    for (int id = 1; id <= om->m_ObjectCount; ++id) {
        CKObject *o = om->GetObject(id);
        if (!o) continue;
        if (witness_skips(ctx, o) || (other_world && this_run_only(o))) {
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
    const XObjectPointerArray es = list(ctx, CKCID_3DENTITY), scenes = list(ctx, CKCID_SCENE);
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
        for (int k = 0; k < scenes.Size(); ++k)
            w.put(static_cast<uint8_t>(e->IsInScene(static_cast<CKScene *>(scenes[k])) ? 1 : 0));
        write_node(w, e->m_SceneGraphNode);
        if (e->m_SceneGraphNode) w.put(e->m_SceneGraphNode->m_TimeFpsCalc);
    }
}

std::string compare(CKContext *ctx, const Witness &a, const Witness &b) {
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
    auto slice = [](const Witness &w, size_t k) {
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
    if (!objects && !entities) return "";
    std::string out = "witness: " + std::to_string(objects) + " objects and " + std::to_string(entities) +
                      " 3D entity dumps differ: " + named;
    if (objects + entities > kNamed) out += "; ...";
    return out;
}

}  // namespace studio_witness

#endif
