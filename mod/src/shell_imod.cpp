// The IMod / IBML shell for the BML+ 0.3.x SDKs (0.3.12 and 0.3.14): the only file of the mod that includes BML
// headers (docs/retail-design.md 3.1). It forwards the callbacks to the player and gives it the calls of shell.hpp.

#include "shell.hpp"
#include "version.hpp"

#include <BML/BMLAll.h>

#include <memory>

namespace {

class Mod final : public IMod, public btsio::Shell {
public:
    explicit Mod(IBML *bml) : IMod(bml) { player_.reset(btsio::make_player(*this)); }

    const char *GetID() override { return "BTStudioIO"; }
    const char *GetVersion() override { return BTS_MOD_VERSION; }
    const char *GetName() override { return "BTStudioIO"; }
    const char *GetAuthor() override { return "Ballance TAS Studio"; }
    const char *GetDescription() override { return "Ballance TAS Studio retail playback (inert without the Studio)."; }
    DECLARE_BML_VERSION;

    void OnLoad() override { player_->on_load(); }
    void OnUnload() override { player_->on_unload(); }
    void OnLoadObject(const char *filename, CKBOOL, const char *, CK_CLASSID, CKBOOL, CKBOOL, CKBOOL, CKBOOL,
                      XObjectArray *, CKObject *) override {
        player_->on_load_object(filename);
    }
    void OnLoadScript(const char *, CKBehavior *script) override { player_->on_load_script(script); }
    void OnProcess() override { player_->on_process(); }
    void OnPostStartMenu() override { player_->on_post_start_menu(); }
    void OnPreLoadLevel() override { player_->on_pre_load_level(); }
    void OnLevelFinish() override { player_->on_level_finish(); }
    void OnPreResetLevel() override { player_->on_pre_reset_level(); }
    void OnPreExitLevel() override { player_->on_pre_exit_level(); }

    // btsio::Shell
    CKContext *context() override { return m_BML->GetCKContext(); }
    CKTimeManager *time_manager() override { return m_BML->GetTimeManager(); }
    unsigned char *keyboard_state() override {
        InputHook *input = m_BML->GetInputManager();
        return input ? input->oGetKeyboardState() : nullptr;
    }
    bool keyboard_blocked() override {
        InputHook *input = m_BML->GetInputManager();
        return input && input->IsBlocked(CK_INPUT_DEVICE_KEYBOARD) != 0;
    }
    void skip_render_next_tick() override { m_BML->SkipRenderForNextTick(); }
    CKRenderContext *render_context() override { return m_BML->GetRenderContext(); }
    void add_timer(unsigned ticks, std::function<void()> fn) override {
        m_BML->AddTimer(static_cast<CKDWORD>(ticks), std::move(fn));
    }
    void exit_game() override { m_BML->ExitGame(); }
    CKDataArray *array(const char *name) override { return m_BML->GetArrayByName(name); }
    CKGroup *group(const char *name) override { return m_BML->GetGroupByName(name); }
    CK2dEntity *entity_2d(const char *name) override { return m_BML->Get2dEntityByName(name); }
    CKBehavior *script(const char *name) override { return m_BML->GetScriptByName(name); }
    CKBehavior *find_first_bb(CKBehavior *script, const char *name, bool hierarchically, int inputs,
                              int outputs) override {
        return ScriptHelper::FindFirstBB(script, name, hierarchically, inputs, outputs);
    }
    void delete_bb(CKBehavior *script, CKBehavior *bb) override { ScriptHelper::DeleteBB(script, bb); }
    void log(int level, const char *text) override {
        ILogger *logger = GetLogger();
        if (level >= 3) logger->Error("%s", text);
        else if (level == 2) logger->Warn("%s", text);
        else logger->Info("%s", text);
    }
    float sr_score() override { return m_BML->GetSRScore(); }
    int hs_score() override { return m_BML->GetHSScore(); }

private:
    std::unique_ptr<btsio::Callbacks> player_;
};

}  // namespace

MOD_EXPORT IMod *BMLEntry(IBML *bml) { return new Mod(bml); }
MOD_EXPORT void BMLExit(IMod *mod) { delete mod; }
