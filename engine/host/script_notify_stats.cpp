#include "script_notify_stats.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "CKAll.h"
#include "CKDataArray.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#endif

namespace {

enum message { MOVED, READ, EDITED, RELOCATED, DELETED };
const char *const kMessages[] = {"moved", "read", "edited", "relocated", "deleted"};

// Who said it. The first is CK2's interpreter at its own work, which compiled code takes the place of.
enum writer { INTERPRETER, SAME_BLOCK, SAME_SCRIPT, OTHER_SCRIPT, MESSAGES, PHYSICS, ACTIVATION, HOST, WRITERS };
const char *const kWriters[] = {"interpreter", "same block", "same script", "other script", "messages", "physics", "activation", "host"};

// What happened since a script's last execution began: a bit for each message and writer, and this one.
const uint64_t FIRST = uint64_t(1) << 63;   // it is new, or was edited, and has not run since it was looked at
uint64_t bit(message m, writer w) { return uint64_t(1) << (m * WRITERS + w); }

struct place {                       // the CK2 function that said it and who called that, down to the block being called
    std::vector<std::string> functions;
    bool operator<(const place &other) const { return functions < other.functions; }
    bool is(const char *name) const { return !functions.empty() && functions[0] == name; }
    bool is_whole() const { return functions.size() == 8 || (!functions.empty() && functions.back() == "CKBehavior::ExecuteFunction"); }
    bool within(const char *part) const {
        return std::any_of(functions.begin(), functions.end(), [&](const std::string &f) { return f.find(part) != std::string::npos; });
    }
};

#if defined(_WIN32)
const int DEPTH = 16;
using addresses = std::vector<void *>;

addresses stack_here() {
    void *at[DEPTH];
    return addresses(at, at + CaptureStackBackTrace(1, DEPTH, at, nullptr));
}

// The functions at a return address, the inlined ones first.
std::vector<std::string> functions_at(void *address) {
    std::vector<std::string> out;
    const HANDLE process = GetCurrentProcess();
    const DWORD64 pc = reinterpret_cast<DWORD64>(address) - 1;   // in the call, not after it
    alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 512] = {};
    auto *symbol = reinterpret_cast<SYMBOL_INFO *>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 511;
    DWORD64 offset = 0;
    DWORD context = 0, index = 0;
    const DWORD inlined = SymAddrIncludeInlineTrace(process, pc);
    if (inlined && SymQueryInlineTrace(process, pc, INLINE_FRAME_CONTEXT_INIT, pc, pc, &context, &index))
        for (DWORD i = 0; i < inlined; ++i)
            if (SymFromInlineContext(process, pc, context++, &offset, symbol)) out.push_back(symbol->Name);
    out.push_back(SymFromAddr(process, pc, &offset, symbol) ? symbol->Name : "?");
    return out;
}

void load_symbols() {
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);   // fails when the crash reporter has done it, and then it is done
    char program[MAX_PATH] = {};                         // the symbols are next to it
    GetModuleFileNameA(nullptr, program, MAX_PATH - 1);
    SymSetSearchPath(GetCurrentProcess(), std::filesystem::path(program).parent_path().string().c_str());
}

bool has_function(const char *mask) {
    bool found = false;
    const auto first = [](PSYMBOL_INFO, ULONG, PVOID to) -> BOOL { *static_cast<bool *>(to) = true; return FALSE; };
    SymEnumSymbols(GetCurrentProcess(), reinterpret_cast<DWORD64>(GetModuleHandleA(nullptr)), mask, first, &found);
    return found;
}
#else
using addresses = std::vector<void *>;   // elsewhere nothing names a function yet, so missing_function refuses
addresses stack_here() { return {}; }
std::vector<std::string> functions_at(void *) { return {}; }
void load_symbols() {}
bool has_function(const char *) { return false; }
#endif

// The functions a message passes through on its way out of the one that changes something.
bool relay(const std::string &f) {
    if (f.find("script_notify_stats") != std::string::npos) return true;
    for (const char *end : {"::ScriptMoved", "::ScriptAnswered", "::ScriptRead", "::ScriptEdited", "::ScriptFlagsChange"})
        if (const std::string e = end; f.size() > e.size() && f.compare(f.size() - e.size(), e.size(), e) == 0) return true;
    return false;
}

std::string name_of(CKObject *o) { return o && o->GetName() ? o->GetName() : ""; }

struct source {
    message said;
    writer by;
    int place, block;   // the block that was being called: an index into the names of the prototypes, or -1
    auto operator<=>(const source &) const = default;
};

struct script {
    std::string owner, name;
    int blocks = 0;
    long long executions = 0;
    uint64_t since = FIRST;                              // cleared when an execution begins
    std::map<uint64_t, long long> executions_by_since;
    std::map<source, long long> sources;
    long long frames[2] = {}, last_frame[2] = {-1, -1};  // frames in which it was moved, edited, not by the interpreter
    bool look = true;                                    // it is new or was edited: look at it before the next frame
    std::vector<const void *> uses;                      // what code made from it would rely on
    std::vector<CKParameter *> arrays;                   // its parameters that name a data array
};

}  // namespace

struct script_notify_stats::counter final : CKScriptListener {
    // One for every behavior, so it is known which one was moved.
    struct watcher final : CKScriptWatcher {
        counter *all;
        CKBehavior *behavior;
        script *of;
        watcher(counter *all, CKBehavior *behavior, script *of) : all(all), behavior(behavior), of(of) {}
        void Moved() override { all->note(MOVED, *of, behavior); }
        void Read() override { all->note(READ, *of, behavior); }
    };

    CKContext *context;
    long long frame = -1;
    bool pending = true;
    std::unordered_map<CKBehavior *, std::unique_ptr<script>> scripts;             // the root scripts there are
    std::vector<std::unique_ptr<script>> gone;                                     // and those that were deleted
    std::unordered_map<CKBehavior *, std::unique_ptr<watcher>> watchers;
    std::unordered_map<const void *, std::vector<script *>> users;                 // of an object
    std::map<addresses, int> place_at;
    std::map<place, int> place_of;
    std::vector<place> places;
    std::map<std::string, int> prototype_of;
    std::map<std::pair<std::string, int>, long long> array_edits;                  // array and place
    std::map<source, long long> nobodys;                                           // edits of what no script uses

    // ---- who says it ----

    int place_here() {
        const auto [at, fresh] = place_at.try_emplace(stack_here(), 0);
        if (!fresh) return at->second;
        place p;
        for (void *address : at->first)
            for (std::string &f : functions_at(address))
                if (!p.is_whole() && (!p.functions.empty() || !relay(f))) p.functions.push_back(std::move(f));
        const auto [known, added] = place_of.try_emplace(p, static_cast<int>(places.size()));
        if (added) places.push_back(std::move(p));
        return at->second = known->second;
    }

    CKBehavior *current() const { return context->GetBehaviorManager()->m_CurrentBehavior; }

    script *script_of(CKBehavior *b) const {
        const auto at = watchers.find(b);
        return at == watchers.end() ? nullptr : at->second->of;
    }

    // `behavior`: the one that is moved or read, null when it is about the graph.
    writer writer_of(const script *of, CKBehavior *behavior, const place &from) const {
        if (CKBehavior *now = current()) {
            if (now == behavior && now->IsUsingFunction()) return SAME_BLOCK;
            if (script_of(now) != of) return OTHER_SCRIPT;
            return now->IsUsingFunction() ? SAME_SCRIPT : INTERPRETER;
        }
        if (from.within("CKMessageManager::")) return MESSAGES;
        if (from.within("IVP_") || from.within("CKIpionManager::")) return PHYSICS;
        if (from.within("CKBehaviorManager::Execute")) return ACTIVATION;
        return HOST;
    }

    source source_of(message said, const script *of, CKBehavior *behavior) {
        const int from = place_here();
        CKBehavior *now = current();
        int block = -1;
        if (now && now->IsUsingFunction()) {
            const char *prototype = now->GetPrototypeName();
            block = prototype_of.try_emplace(prototype ? prototype : "", static_cast<int>(prototype_of.size())).first->second;
        }
        return {said, writer_of(of, behavior, places[from]), from, block};
    }

    void note(message said, script &s, CKBehavior *behavior) {
        const source from = source_of(said, &s, behavior);
        if (said == MOVED && !current() && behavior && scripts.count(behavior) && places[from.place].is("CKBehavior::Execute")) {
            ++s.executions;
            ++s.executions_by_since[s.since];
            s.since = 0;
            return;
        }
        ++s.sources[from];
        if (from.by == INTERPRETER) return;
        s.since |= bit(said, from.by);
        if (const int kind = said == MOVED ? 0 : said == EDITED ? 1 : -1; kind >= 0 && s.last_frame[kind] != frame)
            s.last_frame[kind] = frame, ++s.frames[kind];
    }

    // ---- the listener ----

    void changed(message said, CKObject *what) {
        pending = true;
        std::vector<script *> told;
        if (!what) for (auto &[root, s] : scripts) told.push_back(s.get());
        else if (const auto at = users.find(what); at != users.end()) told = at->second;
        if (said == EDITED && what && what->GetClassID() == CKCID_DATAARRAY) {
            ++array_edits[{name_of(what), place_here()}];
            for (auto &[root, s] : scripts)
                if (std::any_of(s->arrays.begin(), s->arrays.end(), [&](CKParameter *p) { return *static_cast<const CK_ID *>(p->GetReadDataPtr(FALSE)) == what->GetID(); }))
                    told.push_back(s.get());
        }
        if (told.empty()) ++nobodys[source_of(said, nullptr, nullptr)];
        for (script *s : told) {
            note(said, *s, nullptr);
            if (said != RELOCATED) s->look = true;
        }
    }
    void Edited(CKObject *what) override { changed(EDITED, what); }
    void Relocated(CKParameter *what) override { changed(RELOCATED, what); }
    void Deleted(CKObject *what) override {
        if (users.count(what)) changed(DELETED, what);
        users.erase(what);
        for (auto &[root, s] : scripts) std::erase(s->arrays, what);
        auto *b = static_cast<CKBehavior *>(what);   // perhaps: only its address is used
        watchers.erase(b);
        if (const auto at = scripts.find(b); at != scripts.end()) {
            forget(*at->second);
            gone.push_back(std::move(at->second));
            scripts.erase(at);
        }
    }
    void Read() override {
        for (auto &[root, s] : scripts) note(READ, *s, nullptr);
    }
    void Restored() override { changed(EDITED, nullptr); }

    // ---- looking at the scripts ----

    void forget(script &s) {
        for (const void *o : s.uses)
            if (const auto at = users.find(o); at != users.end()) std::erase(at->second, &s);
        s.uses.clear();
        s.arrays.clear();
    }

    void use(script &s, CKObject *o) {
        if (!o) return;
        std::vector<script *> &by = users[o];
        if (std::find(by.begin(), by.end(), &s) != by.end()) return;
        by.push_back(&s);
        s.uses.push_back(o);
        if (CKIsChildClassOf(o, CKCID_PARAMETER))
            if (auto *p = static_cast<CKParameter *>(o); p->GetGUID() == CKPGUID_DATAARRAY && p->GetDataSize() == sizeof(CK_ID)) s.arrays.push_back(p);
    }
    void use_input(script &s, CKParameterIn *p) {
        for (int depth = 0; p && depth < 64; ++depth, p = p->GetSharedSource()) {
            use(s, p);
            use(s, p->GetDirectSource());
        }
    }

    void look_at(script &s, CKBehavior *b) {
        ++s.blocks;
        use(s, b);
        auto &w = watchers[b];
        if (!w) w = std::make_unique<watcher>(this, b, &s);
        w->of = &s;
        b->SetScriptWatcher(w.get());
        for (int i = 0; i < b->GetInputCount(); ++i) use(s, b->GetInput(i));
        for (int i = 0; i < b->GetOutputCount(); ++i) use(s, b->GetOutput(i));
        use_input(s, b->GetTargetParameter());
        for (int i = 0; i < b->GetInputParameterCount(); ++i) use_input(s, b->GetInputParameter(i));
        for (int i = 0; i < b->GetLocalParameterCount(); ++i) use(s, b->GetLocalParameter(i));
        for (int i = 0; i < b->GetOutputParameterCount(); ++i) {
            CKParameterOut *p = b->GetOutputParameter(i);
            use(s, p);
            for (int k = 0; k < p->GetDestinationCount(); ++k) use(s, p->GetDestination(k));
        }
        for (int i = 0; i < b->GetSubBehaviorLinkCount(); ++i) use(s, b->GetSubBehaviorLink(i));
        for (int i = 0; i < b->GetParameterOperationCount(); ++i) {
            CKParameterOperation *o = b->GetParameterOperation(i);
            use(s, o);
            use(s, o->GetOutParameter());
            use_input(s, o->GetInParameter1());
            use_input(s, o->GetInParameter2());
        }
        for (int i = 0; i < b->GetSubBehaviorCount(); ++i)
            if (CKBehavior *sub = b->GetSubBehavior(i); sub != b) look_at(s, sub);
    }

    void look() {
        ++frame;
        if (!std::exchange(pending, false)) return;
        for (CKObject *o : context->GetObjectListByType(CKCID_BEHAVIOR, FALSE)) {
            auto *b = static_cast<CKBehavior *>(o);
            if (b->GetType() != CKBEHAVIORTYPE_SCRIPT) continue;
            auto &s = scripts[b];
            if (!s) {
                s = std::make_unique<script>();
                s->owner = name_of(b->GetOwner());
                s->name = name_of(b);
            }
            if (!std::exchange(s->look, false)) continue;
            forget(*s);
            s->blocks = 0;
            s->since |= FIRST;
            look_at(*s, b);
        }
    }

    // ---- the report ----

    static std::string quoted(const std::string &s) {
        std::string out = "\"";
        for (char c : s) out += c == '"' || c == '\\' || static_cast<unsigned char>(c) < 32 ? '_' : c;
        return out + "\"";
    }
    template <class T> static std::string listed(const T &items) {
        std::string out = "[";
        for (const auto &i : items) out += (out.size() > 1 ? ", " : "") + quoted(i);
        return out + "]";
    }
    static std::string counts(const std::map<source, long long> &sources) {
        std::string out = "[";
        for (const auto &[s, n] : sources)
            out += (out.size() > 1 ? ", [" : "[") + std::to_string(s.said) + ", " + std::to_string(s.by) + ", " + std::to_string(s.place) + ", " + std::to_string(s.block) + ", " + std::to_string(n) + "]";
        return out + "]";
    }
    void write(std::ostream &out) const {
        std::vector<std::string> prototypes(prototype_of.size());
        for (const auto &[name, i] : prototype_of) prototypes[i] = name;
        out << "{\"frames\": " << frame + 1 << ",\n \"messages\": " << listed(kMessages) << ",\n \"writers\": " << listed(kWriters)
            << ",\n \"prototypes\": " << listed(prototypes) << ",\n \"places\": [";
        for (size_t i = 0; i < places.size(); ++i) out << (i ? ",\n  " : "\n  ") << listed(places[i].functions);
        out << "],\n \"arrays\": [";
        const char *sep = "\n  ";
        for (const auto &[at, n] : array_edits) out << std::exchange(sep, ",\n  ") << "[" << quoted(at.first) << ", " << at.second << ", " << n << "]";
        out << "],\n \"unused\": " << counts(nobodys) << ",\n \"scripts\": [";
        sep = "\n  ";
        auto line = [&](const script &s) {
            out << std::exchange(sep, ",\n  ") << "{\"owner\": " << quoted(s.owner) << ", \"script\": " << quoted(s.name) << ", \"blocks\": " << s.blocks
                << ", \"executions\": " << s.executions << ", \"frames_moved\": " << s.frames[0] << ", \"frames_edited\": " << s.frames[1] << ", \"since\": [";
            const char *comma = "";
            for (const auto &[since, n] : s.executions_by_since) out << std::exchange(comma, ", ") << "[" << since << ", " << n << "]";
            out << "], \"sources\": " << counts(s.sources) << "}";
        };
        for (const auto &[root, s] : scripts) line(*s);
        for (const auto &s : gone) line(*s);
        out << "]}\n";
    }
};

// The names an execution and a writer are recognised by, see note, is_whole and writer_of.
const char *script_notify_stats::missing_function() {
    load_symbols();
    for (const char *mask : {"CKBehavior::Execute", "CKBehavior::ExecuteFunction", "CKBehaviorManager::Execute", "CKMessageManager::*", "CKIpionManager::*", "IVP_*"})
        if (!has_function(mask)) return mask;
    return nullptr;
}

script_notify_stats::script_notify_stats(CKContext *context) : counter_(std::make_unique<counter>()) {
    counter_->context = context;
    context->SetScriptListener(counter_.get());
}

script_notify_stats::~script_notify_stats() {
    counter_->context->SetScriptListener(nullptr);
    for (auto &[b, w] : counter_->watchers) b->SetScriptWatcher(nullptr);
}

void script_notify_stats::before_frame() { counter_->look(); }

void script_notify_stats::write(const std::filesystem::path &file) {
    std::ofstream out(file, std::ios::binary);
    counter_->write(out);
}
