// The Script debugger's look into the scripts (bts_view_script.h, docs/engine.md 11.8), included by studio_view.cpp
// inside its unnamed namespace. Everything here reads only: flags, links' runtime bits and parameter buffers. It never
// calls a block, a parameter operation (a value goes through GetReadDataPtr(FALSE), never GetValue, GetStringValue or
// GetTarget, which may compute an operation's output again) or anything that makes or changes an object.

// ---- JSON text ------------------------------------------------------------------------------------------------------

// A string as JSON: the game's Latin-1 as UTF-8, escaped.
void json_str(std::string &out, const char *s) {
    out += '"';
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(s ? s : ""); *p; ++p) {
        const unsigned char c = *p;
        if (c == '"' || c == '\\') out += '\\', out += char(c);
        else if (c < 0x20) {
            char u[8];
            std::snprintf(u, sizeof u, "\\u%04x", c);
            out += u;
        } else if (c < 0x80) out += char(c);
        else out += char(0xC0 | (c >> 6)), out += char(0x80 | (c & 0x3F));
    }
    out += '"';
}
void json_num(std::string &out, long long v) { out += std::to_string(v); }
// The game's Latin-1 text as UTF-8.
std::string utf8(const std::string &latin1) {
    std::string out;
    for (const unsigned char c : latin1)
        if (c < 0x80) out += char(c);
        else out += char(0xC0 | (c >> 6)), out += char(0x80 | (c & 0x3F));
    return out;
}

// ---- Reading without side effects -----------------------------------------------------------------------------------

// The original CK2 scheduler retains a fired-this-frame bit. The replacement
// exposes pending delays only. Do not infer a firing from an active port.
#if !__has_include(<reck2/own/record.hpp>)
// A link's runtime bits belong to the graph scheduler (protected): read through a member pointer taken as the joints'
// are (studio_view.cpp, Expose).
struct LinkOldFlags {
    using type = CKDWORD CKBehaviorLink::*;
    friend type member(LinkOldFlags);
};
template struct Expose<LinkOldFlags, &CKBehaviorLink::m_OldFlags>;
bool fired(CKBehaviorLink *l) { return (l->*member(LinkOldFlags{}) & CKBL_OLD_TRIGGERED_THIS_FRAME) != 0; }
#else
bool fired(CKBehaviorLink *) { return false; }
#endif

// A parameter's buffer as it is (an operation's output as last computed).
const void *buffer_of(CKParameter *p) { return p ? p->GetReadDataPtr(FALSE) : nullptr; }

// The object a block acts on: its target parameter's value as it is, else its owner (CKBehavior::GetTarget's rule
// without its read, which may compute an operation again).
CK_ID target_of(CKBehavior *b) {
    if (!b) return 0;
    if (CKParameterIn *t = b->GetTargetParameter()) {
        CKParameter *src = t->GetRealSource();
        const void *d = buffer_of(src);
        return d && src->GetDataSize() >= int(sizeof(CK_ID)) ? *static_cast<const CK_ID *>(d) : 0;
    }
    CKBeObject *owner = b->GetOwner();
    return owner ? owner->GetID() : 0;
}

const char *object_name(CKContext *ctx, CK_ID id) {
    CKObject *o = id ? ctx->GetObject(id) : nullptr;
    return o && o->GetName() ? o->GetName() : "";
}

// A parameter's value as text (Latin-1, as the game's names), from its buffer: numbers, vectors, colours, strings, an
// object by its name, an enumeration or flags by their names; anything else by its size.
std::string value_text(CKContext *ctx, CKParameter *p) {
    if (!p) return "";
    const void *d = buffer_of(p);
    const int size = p->GetDataSize();
    if (!d || size <= 0) return "";
    CKParameterManager *pm = ctx->GetParameterManager();
    const CKGUID g = p->GetGUID();
    const float *f = static_cast<const float *>(d);
    const int *i = static_cast<const int *>(d);
    char t[160];
    const auto floats = [&](int n) {
        std::string s;
        for (int k = 0; k < n && (k + 1) * 4 <= size; ++k) {
            std::snprintf(t, sizeof t, k ? " %g" : "%g", f[k]);
            s += t;
        }
        return s;
    };
    if (g == CKPGUID_FLOAT || g == CKPGUID_TIME) return size >= 4 ? floats(1) : "";
    if (g == CKPGUID_ANGLE) return size >= 4 ? (std::snprintf(t, sizeof t, "%g\xb0", f[0] * 57.29577951308232), t) : "";
    if (g == CKPGUID_PERCENTAGE) return size >= 4 ? (std::snprintf(t, sizeof t, "%g%%", f[0] * 100.0), t) : "";
    if (g == CKPGUID_BOOL) return size >= 4 ? (i[0] ? "TRUE" : "FALSE") : "";
    if (g == CKPGUID_INT || g == CKPGUID_KEY) return size >= 4 ? std::to_string(i[0]) : "";
    if (g == CKPGUID_STRING) return std::string(static_cast<const char *>(d), strnlen(static_cast<const char *>(d), size_t(size))).substr(0, 120);
    if (g == CKPGUID_VECTOR || g == CKPGUID_EULERANGLES) return floats(3);
    if (g == CKPGUID_2DVECTOR) return floats(2);
    if (g == CKPGUID_COLOR || g == CKPGUID_QUATERNION || g == CKPGUID_RECT) return floats(4);
    if (g == CKPGUID_BOX) return floats(6);
    if (g == CKPGUID_MATRIX) return size >= 64 ? "matrix, at " + (std::snprintf(t, sizeof t, "%g %g %g", f[12], f[13], f[14]), std::string(t)) : "";
    if (pm->IsDerivedFrom(g, CKPGUID_OBJECT)) {
        const CK_ID id = size >= 4 ? static_cast<CK_ID>(i[0]) : 0;
        return id ? std::string(object_name(ctx, id)) : "NULL";
    }
    if (size >= 4) {
        if (CKEnumStruct *e = pm->GetEnumDescByType(p->GetType())) {
            for (int k = 0; k < e->GetNumEnums(); ++k)
                if (e->GetEnumValue(k) == i[0] && e->GetEnumDescription(k)) return e->GetEnumDescription(k);
            return std::to_string(i[0]);
        }
        if (CKFlagsStruct *fl = pm->GetFlagsDescByType(p->GetType())) {
            std::string s;
            for (int k = 0; k < fl->GetNumFlags(); ++k)
                if (fl->GetFlagValue(k) && (i[0] & fl->GetFlagValue(k)) == fl->GetFlagValue(k) && fl->GetFlagDescription(k))
                    s += (s.empty() ? "" : "|") + std::string(fl->GetFlagDescription(k));
            return s.empty() ? std::to_string(i[0]) : s;
        }
        if (size == 4) return std::to_string(i[0]);
    }
    std::snprintf(t, sizeof t, "<%d bytes>", size);
    return t;
}

// The parameter an input takes its value from as drawn: its direct source, else the input it shares (0: none).
CK_ID source_of(CKParameterIn *in) {
    if (!in) return 0;
    if (CKParameter *d = in->GetDirectSource()) return d->GetID();
    if (CKParameterIn *s = in->GetSharedSource()) return s->GetID();
    return 0;
}

const char *type_name(CKContext *ctx, CKParameter *p) {
    const char *n = p ? ctx->GetParameterManager()->ParameterTypeToName(p->GetType()) : nullptr;
    return n ? n : "";
}

// Every behavior of a script, the root first, depth first in the graphs' order.
template <class F>
void each_behavior(CKBehavior *b, F &&f) {
    if (!b) return;
    f(b);
    for (int k = 0; k < b->GetSubBehaviorCount(); ++k) each_behavior(b->GetSubBehavior(k), f);
}

CKBehavior *script_of(CKContext *ctx, CK_ID id) {
    auto *b = CKBehavior::Cast(id ? ctx->GetObject(id) : nullptr);
    return b && b->GetType() == CKBEHAVIORTYPE_SCRIPT ? b : nullptr;
}

// ---- Answers ---------------------------------------------------------------------------------------------------------

// LIST: {"object":id,"scripts":[{"id","name","owner","owner_id","active","behaviors","relation"}]}; relation "own"
// (the object's own script), "targets" (a block in it acts on the object) or "all".
bool list_answer(CKContext *ctx, CK_ID object, std::string &out) {
    struct Entry {
        CKBehavior *script;
        const char *relation;
    };
    std::vector<Entry> list;
    std::set<CK_ID> seen;
    const auto add = [&](CKBehavior *s, const char *relation) {
        if (s && s->GetType() == CKBEHAVIORTYPE_SCRIPT && seen.insert(s->GetID()).second) list.push_back({s, relation});
    };
    const int count = ctx->GetObjectsCountByClassID(CKCID_BEHAVIOR);
    CK_ID *ids = ctx->GetObjectsListByClassID(CKCID_BEHAVIOR);
    if (object) {
        auto *bo = CKBeObject::Cast(ctx->GetObject(object));
        if (!bo) return false;
        for (int k = 0; k < bo->GetScriptCount(); ++k) add(bo->GetScript(k), "own");
        for (int k = 0; k < count; ++k)
            if (auto *b = CKBehavior::Cast(ctx->GetObject(ids[k])); b && b->GetType() != CKBEHAVIORTYPE_SCRIPT && target_of(b) == object)
                add(b->GetOwnerScript(), "targets");
    } else {
        for (int k = 0; k < count; ++k) add(CKBehavior::Cast(ctx->GetObject(ids[k])), "all");
    }
    out = "{\"object\":";
    json_num(out, object);
    out += ",\"scripts\":[";
    for (size_t k = 0; k < list.size(); ++k) {
        CKBehavior *s = list[k].script;
        CKBeObject *owner = s->GetOwner();
        int behaviors = 0;
        each_behavior(s, [&](CKBehavior *) { ++behaviors; });
        out += k ? ",{\"id\":" : "{\"id\":";
        json_num(out, s->GetID());
        out += ",\"name\":", json_str(out, s->GetName());
        out += ",\"owner\":", json_str(out, owner ? owner->GetName() : "");
        out += ",\"owner_id\":", json_num(out, owner ? owner->GetID() : 0);
        out += ",\"active\":", json_num(out, s->IsActive() ? 1 : 0);
        out += ",\"behaviors\":", json_num(out, behaviors);
        out += ",\"relation\":", json_str(out, list[k].relation);
        out += '}';
    }
    out += "]}";
    return true;
}

void json_param(std::string &out, CKContext *ctx, CKParameter *p) {
    out += '[', json_num(out, p ? p->GetID() : 0), out += ',', json_str(out, p ? p->GetName() : ""), out += ',';
    json_str(out, type_name(ctx, p));
}
void json_param_in(std::string &out, CKContext *ctx, CKParameterIn *in) {
    out += '[', json_num(out, in ? in->GetID() : 0), out += ',', json_str(out, in ? in->GetName() : ""), out += ',';
    const char *tn = in ? ctx->GetParameterManager()->ParameterTypeToName(in->GetType()) : nullptr;
    json_str(out, tn ? tn : "");
    out += ',', json_num(out, source_of(in)), out += ']';
}

// GRAPH: {"script":id,"behaviors":[{"id","parent","name","proto","graph","flags","target","ins":[[id,name]],
// "outs":[[id,name]],"pins":[[id,name,type,source]],"pouts":[[id,name,type,[destinations]]],"locals":[[id,name,type,
// setting]],"links":[[id,from,to,delay]],"ops":[[id,name,pin1,pin2,pout]]}]}: from and to are the links' ends (a
// behavior's output or the graph's input, a behavior's input or the graph's output), delay their initial delay.
bool graph_answer(CKContext *ctx, CK_ID id, std::string &out) {
    CKBehavior *script = script_of(ctx, id);
    if (!script) return false;
    out = "{\"script\":";
    json_num(out, id);
    out += ",\"behaviors\":[";
    bool first = true;
    each_behavior(script, [&](CKBehavior *b) {
        out += first ? "{" : ",{";
        first = false;
        CKBehavior *parent = b->GetParent();
        out += "\"id\":", json_num(out, b->GetID());
        out += ",\"parent\":", json_num(out, parent ? parent->GetID() : 0);
        out += ",\"name\":", json_str(out, b->GetName());
        out += ",\"proto\":", json_str(out, b->GetPrototypeName());
        out += ",\"graph\":", json_num(out, (b->GetFlags() & CKBEHAVIOR_USEFUNCTION) ? 0 : 1);
        out += ",\"flags\":", json_num(out, static_cast<CKDWORD>(b->GetFlags()));  // the bits, unsigned on every compiler
        out += ",\"target\":", json_str(out, b->GetTargetParameter() ? object_name(ctx, target_of(b)) : "");
        out += ",\"ins\":[";
        for (int k = 0; k < b->GetInputCount(); ++k) {
            CKBehaviorIO *io = b->GetInput(k);
            out += k ? ",[" : "[", json_num(out, io ? io->GetID() : 0), out += ',', json_str(out, io ? io->GetName() : ""), out += ']';
        }
        out += "],\"outs\":[";
        for (int k = 0; k < b->GetOutputCount(); ++k) {
            CKBehaviorIO *io = b->GetOutput(k);
            out += k ? ",[" : "[", json_num(out, io ? io->GetID() : 0), out += ',', json_str(out, io ? io->GetName() : ""), out += ']';
        }
        out += "],\"pins\":[";
        for (int k = 0; k < b->GetInputParameterCount(); ++k) {
            if (k) out += ',';
            json_param_in(out, ctx, b->GetInputParameter(k));
        }
        out += "],\"pouts\":[";
        for (int k = 0; k < b->GetOutputParameterCount(); ++k) {
            CKParameterOut *po = b->GetOutputParameter(k);
            if (k) out += ',';
            json_param(out, ctx, po);
            out += ",[";
            for (int d = 0; po && d < po->GetDestinationCount(); ++d) {
                if (d) out += ',';
                CKParameter *dest = po->GetDestination(d);
                json_num(out, dest ? dest->GetID() : 0);
            }
            out += "]]";
        }
        out += "],\"locals\":[";
        for (int k = 0; k < b->GetLocalParameterCount(); ++k) {
            if (k) out += ',';
            json_param(out, ctx, b->GetLocalParameter(k));
            out += ',', json_num(out, b->IsLocalParameterSetting(k) ? 1 : 0), out += ']';
        }
        out += "],\"links\":[";
        for (int k = 0, n = 0; k < b->GetSubBehaviorLinkCount(); ++k) {
            CKBehaviorLink *l = b->GetSubBehaviorLink(k);
            if (!l) continue;
            if (n++) out += ',';
            out += '[', json_num(out, l->GetID()), out += ',';
            json_num(out, l->GetInBehaviorIO() ? l->GetInBehaviorIO()->GetID() : 0), out += ',';
            json_num(out, l->GetOutBehaviorIO() ? l->GetOutBehaviorIO()->GetID() : 0), out += ',';
            json_num(out, l->GetInitialActivationDelay()), out += ']';
        }
        out += "],\"ops\":[";
        for (int k = 0, n = 0; k < b->GetParameterOperationCount(); ++k) {
            CKParameterOperation *op = b->GetParameterOperation(k);
            if (!op) continue;
            if (n++) out += ',';
            out += '[', json_num(out, op->GetID()), out += ',';
            json_str(out, ctx->GetParameterManager()->OperationGuidToName(op->GetOperationGuid())), out += ',';
            json_param_in(out, ctx, op->GetInParameter1()), out += ',';
            json_param_in(out, ctx, op->GetInParameter2()), out += ',';
            CKParameterOut *po = op->GetOutParameter();
            json_param(out, ctx, po);
            out += ",[";
            for (int d = 0; po && d < po->GetDestinationCount(); ++d) {
                if (d) out += ',';
                CKParameter *dest = po->GetDestination(d);
                json_num(out, dest ? dest->GetID() : 0);
            }
            out += "]]]";
        }
        out += "]}";
    });
    out += "]}";
    return true;
}

// Every parameter of a script and the parameter that holds its value: each input (its real source), output, local
// parameter and operation parameter, in the graphs' order.
template <class F>
void each_parameter(CKBehavior *script, F &&value) {
    const auto value_in = [&](CKParameterIn *in) {
        if (in) value(in, in->GetRealSource());
    };
    each_behavior(script, [&](CKBehavior *b) {
        for (int k = 0; k < b->GetInputParameterCount(); ++k) value_in(b->GetInputParameter(k));
        for (int k = 0; k < b->GetOutputParameterCount(); ++k) value(b->GetOutputParameter(k), b->GetOutputParameter(k));
        for (int k = 0; k < b->GetLocalParameterCount(); ++k) value(b->GetLocalParameter(k), b->GetLocalParameter(k));
        for (int k = 0; k < b->GetParameterOperationCount(); ++k)
            if (CKParameterOperation *op = b->GetParameterOperation(k)) {
                value_in(op->GetInParameter1());
                value_in(op->GetInParameter2());
                value(op->GetOutParameter(), op->GetOutParameter());
            }
    });
}

// The values of the scripts in `ids` as bts_view_script_state's records: false when they did not all fit.
bool script_values(CKContext *ctx, const uint32_t *ids, int n, unsigned char *out, uint32_t capacity, uint32_t &used) {
    used = 0;
    bool all = true;
    for (int w = 0; w < n; ++w)
        if (CKBehavior *script = script_of(ctx, ids[w]))
            each_parameter(script, [&](CKObject *owner, CKParameter *p) {
                if (!owner || !p) return;
                const std::string plain = utf8(value_text(ctx, p));
                size_t len = std::min<size_t>(plain.size(), 255);
                while (len < plain.size() && len > 0 && (static_cast<unsigned char>(plain[len]) & 0xC0) == 0x80) --len;
                if (used + 6 + len > capacity) {
                    all = false;
                    return;
                }
                const uint32_t id = owner->GetID();
                std::memcpy(out + used, &id, 4);
                out[used + 4] = (p->GetObjectFlags() & CK_PARAMETEROUT_PARAMOP) ? BTS_SCRIPT_VALUE_COMPUTED : 0;
                out[used + 5] = static_cast<unsigned char>(len);
                std::memcpy(out + used + 6, plain.data(), len);
                used += uint32_t(6 + len);
            });
    return all;
}

// The request the core asked, answered at `frame` (the frame just played, or the one the engine waits at).
void answer_script(long long frame) {
    if (!g_script || !g_engine) return;
    const uint64_t seq = at(g_script->req_seq).load(std::memory_order_acquire);
    if (seq == at(g_script->done).load(std::memory_order_acquire)) return;
    const uint32_t kind = g_script->req_kind;
    const CK_ID arg = g_script->req_arg;
    CKContext *ctx = g_engine->context();
    std::string text;
    uint32_t status = BTS_SCRIPT_OK;
    if (!(kind == BTS_SCRIPT_LIST ? list_answer(ctx, arg, text) : kind == BTS_SCRIPT_GRAPH && graph_answer(ctx, arg, text)))
        status = BTS_SCRIPT_NOT_FOUND;
    if (text.size() > BTS_VIEW_SCRIPT_ANSWER_BYTES) status = BTS_SCRIPT_TOO_BIG, text.clear();
    std::memcpy(g_script->answer, text.data(), text.size());
    g_script->answer_bytes = text.size();
    g_script->status = status;
    g_script->answer_kind = kind;
    g_script->answer_frame = frame;
    at(g_script->done).store(seq, std::memory_order_release);
}

// ---- Activity ---------------------------------------------------------------------------------------------------------

void read_script_watches(uint32_t out[BTS_VIEW_SCRIPT_WATCHES]) {
    for (int spin = 0; spin < 4096; ++spin) {
        const uint64_t s1 = at(g_script->seq).load(std::memory_order_acquire);
        if (s1 & 1u) continue;
        for (int k = 0; k < BTS_VIEW_SCRIPT_WATCHES; ++k) out[k] = at(g_script->watch[k]).load();
        std::atomic_thread_fence(std::memory_order_acquire);
        if (at(g_script->seq).load() == s1) return;
    }
    std::fill(out, out + BTS_VIEW_SCRIPT_WATCHES, 0u);
}

// The activity of the scripts in `ids` at the frame the world is at: every behavior's flags and its active inputs and
// outputs, every link that fired this frame (its graph ran and set it) or waits out a delay, every parameter's value.
void script_activity(CKContext *ctx, const uint32_t *ids, int n, long long frame, bts_view_script_state &s) {
    s.frame = frame;
    s.behavior_count = s.link_count = s.behavior_total = s.link_total = 0;
    s.values_cut = script_values(ctx, ids, n, s.values, BTS_VIEW_SCRIPT_VALUE_BYTES, s.value_bytes) ? 0 : 1;
    for (int w = 0; w < n; ++w)
        each_behavior(script_of(ctx, ids[w]), [&](CKBehavior *b) {
            const CKDWORD flags = b->GetFlags();
            bts_view_script_behavior e{};
            e.id = b->GetID();
            if (flags & CKBEHAVIOR_ACTIVE) e.flags |= BTS_SCRIPT_ACTIVE;
            const bool ran = (flags & CKBEHAVIOR_EXECUTEDLASTFRAME) != 0;
            if (ran) e.flags |= BTS_SCRIPT_EXECUTED;
            for (int k = 0; k < b->GetInputCount() && k < 32; ++k)
                if (CKBehaviorIO *io = b->GetInput(k); io && io->IsActive()) e.inputs |= 1u << k;
            for (int k = 0; k < b->GetOutputCount() && k < 32; ++k)
                if (CKBehaviorIO *io = b->GetOutput(k); io && io->IsActive()) e.outputs |= 1u << k;
            if (s.behavior_count < BTS_VIEW_SCRIPT_BEHAVIORS) s.behaviors[s.behavior_count++] = e;
            ++s.behavior_total;
            for (int k = 0; k < b->GetSubBehaviorLinkCount(); ++k) {
                CKBehaviorLink *l = b->GetSubBehaviorLink(k);
                if (!l) continue;
                ++s.link_total;
                bts_view_script_link le{};
                le.id = l->GetID();
                // (the bit is cleared and set again each time the graph runs: of an earlier frame when it did not)
                if (ran && fired(l)) le.flags |= BTS_SCRIPT_LINK_FIRED;
                if (l->IsActivationPending()) le.flags |= BTS_SCRIPT_LINK_WAITING, le.delay = int16_t(l->GetActivationDelay());
                if (le.flags && s.link_count < BTS_VIEW_SCRIPT_LINKS) s.links[s.link_count++] = le;
            }
        });
}

// The watched scripts' activity with a picture (inside its slot's odd seq); a posed picture's world is another
// frame's: none.
void write_scripts(long long frame, bool world, bts_view_script_state &s) {
    uint32_t watch[BTS_VIEW_SCRIPT_WATCHES];
    read_script_watches(watch);
    s.frame = frame;
    s.behavior_count = s.link_count = s.behavior_total = s.link_total = s.value_bytes = s.values_cut = 0;
    CKContext *ctx = g_engine ? g_engine->context() : nullptr;
    if (!world || !ctx) return;
    int n = 0;
    for (uint32_t w : watch)
        if (w) watch[n++] = w;
    script_activity(ctx, watch, n, frame, s);
}

// --view-script-test (batch): every frame drawn, every script's graph, and the activity and values of every script, 16
// at a time as a picture carries them; on the frames saved, the sizes and the time printed.
void script_test(CKContext *ctx, long long frame) {
    const auto t0 = clock_type::now();
    std::string list;
    list_answer(ctx, 0, list);
    const int count = ctx->GetObjectsCountByClassID(CKCID_BEHAVIOR);
    CK_ID *ids = ctx->GetObjectsListByClassID(CKCID_BEHAVIOR);
    std::vector<uint32_t> scripts;
    for (int k = 0; k < count; ++k)
        if (auto *b = CKBehavior::Cast(ctx->GetObject(ids[k])); b && b->GetType() == CKBEHAVIORTYPE_SCRIPT) scripts.push_back(b->GetID());
    size_t graph_max = 0, values_max = 0, graph_sum = 0;
    std::string text, biggest;
    for (uint32_t id : scripts) {
        graph_answer(ctx, id, text);
        graph_sum += text.size();
        if (text.size() > graph_max) graph_max = text.size(), biggest = object_name(ctx, id);
    }
    static bts_view_script_state state;
    uint32_t links = 0, behaviors = 0, waiting = 0, fired = 0, executed = 0;
    for (size_t k = 0; k < scripts.size(); k += BTS_VIEW_SCRIPT_WATCHES) {
        const int n = int(std::min<size_t>(BTS_VIEW_SCRIPT_WATCHES, scripts.size() - k));
        script_activity(ctx, scripts.data() + k, n, frame, state);
        values_max = std::max<size_t>(values_max, state.value_bytes);
        behaviors += state.behavior_total, links += state.link_total;
        for (uint32_t b = 0; b < state.behavior_count; ++b) executed += (state.behaviors[b].flags & BTS_SCRIPT_EXECUTED) != 0;
        for (uint32_t l = 0; l < state.link_count; ++l)
            fired += (state.links[l].flags & BTS_SCRIPT_LINK_FIRED) != 0, waiting += (state.links[l].flags & BTS_SCRIPT_LINK_WAITING) != 0;
    }
    if (!o.frames.count(frame)) return;
    std::fprintf(stderr,
                 "render: view: script test at frame %lld: %zu scripts, %u behaviors (%u ran), %u links (%u fired, %u "
                 "waiting); list %zu B, graphs %zu B (largest %zu B, %s), values of 16 scripts at most %zu B; %.1f ms\n",
                 frame, scripts.size(), behaviors, executed, links, fired, waiting, list.size(), graph_sum, graph_max,
                 biggest.c_str(), values_max, std::chrono::duration<double, std::milli>(clock_type::now() - t0).count());
}
