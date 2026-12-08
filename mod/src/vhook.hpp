#pragma once
// PreProcess hooks on the time and input managers by a vtable slot swap (docs/retail-design.md 2, "Hooks"). Slot 5
// of CKBaseManager's vtable is PreProcess (the scalar deleting destructor, SaveData, LoadData, PreClearAll,
// PostClearAll, PreProcess), the slot TASSupport's and BallrainIO's MinHook hooks read (Ballrain BallrainIO/src/
// TASHook.h). The swap gives the same calls for a virtual call; the run counts the calls per tick, so a slot the game
// does not call through shows at once (5.2).

#include <string>

class CKBaseManager;

namespace btsio {

class PreProcessListener {
public:
    virtual ~PreProcessListener() = default;
    virtual void time_before() = 0;   // F1
    virtual void time_after() = 0;    // F2
    virtual void input_after() = 0;   // F3
};

// Swaps slot 5 of both managers' vtables. info names the module each original PreProcess lies in.
bool install_preprocess_hooks(CKBaseManager *time, CKBaseManager *input, PreProcessListener *listener,
                              std::string &info, std::string &error);
// Puts the original slots back (OnUnload).
void remove_preprocess_hooks();

}  // namespace btsio
