#include "studio_script_adapter.h"
#include "headless_engine.hpp"

#if RECK2_HOST_API_AVAILABLE
#include <reck2/CKBehaviorRuntime.h>
#if RECK2_HOST_API_VERSION >= 0x00010001u && __has_include("CKScriptProfile.h")
#include "CKScriptProfile.h"
#include <cstdio>
#endif
#if (RECK2_HOST_API_VERSION >> 16) != 1
#error "The adapter requires version 1"
#endif
#endif

namespace studio_scripts {

std::string prepare(bmmo::sim::headless_engine &engine, host_needs::Options &options,
                    bool libraries, bool print, bool check, std::function<bool(std::string &)> choose) {
#if RECK2_HOST_API_AVAILABLE
    if (auto *runtime = CKGetBehaviorRuntime(engine.context(), CKBR_PASSES)) {
        const auto info = runtime->GetRuntimeInfo();
        if (libraries && !(info.features & CKBR_LIBRARIES)) return "No behavior libraries";
        if (print && !(info.features & CKBR_PRINT)) return "No behavior printer";
        if (check && (!(info.features & CKBR_TESTS) || !(info.features & CKBR_KERNELS))) return "No kernel checks";
#if RECK2_HOST_API_VERSION >= 0x00010001u && __has_include("CKScriptProfile.h")
        if (const auto *profile = engine.context()->GetScriptProfile(); profile && profile->PerBehavior &&
                CKGetBehaviorRuntime(engine.context(), CKBR_DEBUG)) {
            CKBehaviorDebugOptions debug{};
            debug.countRuns = TRUE;
            if (runtime->ConfigureDebug(debug) != CK_OK) return runtime->GetLastErrorText();
        }
#endif
        if (!(info.features & CKBR_KERNELS)) options.kernels = false;
        if ((options.fallback == Fallback::Ask && !(info.features & CKBR_ASK)) ||
            (options.fallback == Fallback::Stitch && !(info.features & CKBR_STITCH)))
            options.fallback = Fallback::Interpret;
        if (options.fallback == Fallback::Ask && (info.features & CKBR_ASK))
            engine.set_process_wait(info.waitStatus, std::move(choose));
        return {};
    }
#endif
    if (libraries || print || check || options.leave_every || options.fault_every)
        return "This engine does not support the requested behavior services";
    options.kernels = false;
    options.fallback = Fallback::Interpret;
    return {};
}

#if RECK2_HOST_API_AVAILABLE
static bool folder(CKContext &context, const std::filesystem::path &dir, bool print, std::string &error) {
    auto *runtime = CKGetBehaviorRuntime(&context, print ? CKBR_PRINT : CKBR_LIBRARIES);
    if (!runtime) return error = "No behavior libraries", false;
    const auto utf8 = dir.u8string();
    const char *path = reinterpret_cast<const char *>(utf8.c_str());
    if ((print ? runtime->PrintTo(path) : runtime->AddDirectory(path)) == CK_OK) return true;
    return error = runtime->GetLastErrorText(), false;
}

bool add(CKContext &context, const std::filesystem::path &dir, std::string &error) {
    return folder(context, dir, false, error);
}

bool print_to(CKContext &context, const std::filesystem::path &dir, std::string &error) {
    return folder(context, dir, true, error);
}

bool resolve(CKContext &context, Fallback choice, std::string &error) {
    auto *runtime = CKGetBehaviorRuntime(&context, CKBR_ASK);
    if (!runtime) return error = "No behavior wait", false;
    if (runtime->ResolveWaiting(choice == Fallback::Stitch ? CKBR_STITCH_MISSING : CKBR_INTERPRET) == CK_OK) return true;
    return error = runtime->GetLastErrorText(), false;
}

Libraries libraries(CKContext &context) {
    Libraries out;
    auto *runtime = CKGetBehaviorRuntime(&context);
    if (!runtime) return out;
    const auto features = runtime->GetRuntimeInfo().features;
    if (features & CKBR_LIBRARIES) {
        runtime->Visit(CKBR_LIBRARY, [](const CKBehaviorRow &row, void *data) {
            static_cast<Libraries *>(data)->libraries.push_back({row.name, row.reason, row.value});
        }, &out);
        runtime->Visit(CKBR_MISSING, [](const CKBehaviorRow &row, void *data) {
            auto &all = static_cast<Libraries *>(data)->missing;
            std::string_view metric = row.metric;
            if (metric == "script") {
                auto &m = all.emplace_back();
                m.script = row.name;
                m.why = row.reason;
                m.printable = row.flags & CKBR_PRINTABLE;
                m.waits = row.flags & CKBR_WAITING;
                m.stitched = row.flags & CKBR_STITCHED;
            } else if (metric == "operations") {
                all.back().operations = static_cast<size_t>(row.value);
                all.back().microseconds = row.microseconds;
            } else if (metric == "bytes") all.back().bytes = static_cast<size_t>(row.value);
            else if (metric == "by_call") all.back().by_call = static_cast<size_t>(row.value);
            else if (metric == "not_stitched") all.back().not_stitched = row.reason;
        }, &out);
    }
    if (features & CKBR_PRINT)
        runtime->Visit(CKBR_PRINT_ERROR, [](const CKBehaviorRow &row, void *data) {
            static_cast<Libraries *>(data)->not_printed.push_back({row.name, row.reason});
        }, &out);
    return out;
}

#if RECK2_HOST_API_VERSION >= 0x00010001u && __has_include("CKScriptProfile.h")
// The batch writer takes the profile just after each sample, once for the
// hidden ticks and once for play. Check both windows before they are merged.
static void check_runs(CKBehaviorRuntimeManager &runtime, const CKScriptProfile &profile, const Counts &totals) {
    decltype(profile.Runs) runs;
    const auto status = runtime.Visit(CKBR_RUNS, [](const CKBehaviorRow &row, void *data) {
        auto &counts = *static_cast<decltype(CKScriptProfile::Runs) *>(data);
        counts[{row.object, row.name}] += row.value;
    }, &runs);
    if (status != CK_OK || runs != profile.Runs) {
        std::fprintf(stderr, "behavior debug: run counts disagree with the profile\n");
        return;
    }
    unsigned long long calls = 0;
    for (const auto &entry : runs) calls += entry.second;
    const auto value = [&](const char *name) -> unsigned long long {
        const auto it = totals.find(name);
        return it == totals.end() ? 0 : it->second;
    };
    std::fprintf(stderr, "behavior debug: %zu keys, %llu runs, %llu native starts, %llu kernel bindings\n",
                 runs.size(), calls, value("native_starts"), value("bound"));
}
#endif

Counts totals(CKContext &context) {
    Counts out;
    if (auto *runtime = CKGetBehaviorRuntime(&context, CKBR_STATS))
        runtime->Visit(CKBR_TOTAL, [](const CKBehaviorRow &row, void *data) {
            (*static_cast<Counts *>(data))[row.metric] = row.value;
        }, &out);
#if RECK2_HOST_API_VERSION >= 0x00010001u && __has_include("CKScriptProfile.h")
    if (const auto *profile = context.GetScriptProfile(); profile && profile->PerBehavior)
        if (auto *runtime = CKGetBehaviorRuntime(&context, CKBR_DEBUG))
            check_runs(*runtime, *profile, out);
#endif
    return out;
}

Runs runs(CKContext &context) {
    Runs out;
    if (auto *runtime = CKGetBehaviorRuntime(&context, CKBR_STATS))
        runtime->Visit(CKBR_SCRIPT, [](const CKBehaviorRow &row, void *data) {
            auto &counts = (*static_cast<Runs *>(data))[row.name];
            counts[row.metric] += row.value;
            if ((row.flags & CKBR_AFTER_EDIT) && std::string_view(row.metric) == "native")
                counts["edited"] = row.value;
        }, &out);
    return out;
}

void check_links(CKContext &context, std::vector<std::string> &wrong) {
    if (auto *runtime = CKGetBehaviorRuntime(&context, CKBR_TESTS))
        runtime->Visit(CKBR_STALE, [](const CKBehaviorRow &row, void *data) {
            static_cast<std::vector<std::string> *>(data)->emplace_back(row.name);
        }, &wrong);
}
#else
bool add(CKContext &, const std::filesystem::path &, std::string &) { return false; }
bool print_to(CKContext &, const std::filesystem::path &, std::string &) { return false; }
bool resolve(CKContext &, Fallback, std::string &) { return false; }
Libraries libraries(CKContext &) { return {}; }
Counts totals(CKContext &) { return {}; }
Runs runs(CKContext &) { return {}; }
void check_links(CKContext &, std::vector<std::string> &) {}
#endif

}  // namespace studio_scripts
