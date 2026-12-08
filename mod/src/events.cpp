// Events, SR and bookkeeping (events.hpp). Ported from engine/host/studio_host.cpp (Studio commit 3542403): the block
// tables kSwitchEvents and kWaitEvents, Host::find_blocks (the lookup only), read_messages, apply, event, the event
// part of after_tick, the points bookkeeping and flags of fill, and fnv. The split between the two hooks is the
// design's (5.3): the state fields at F5 of frame k (record_basic.cpp), everything here at F1 of frame k + 1.
#include "events.hpp"

#include <algorithm>
#include <cstring>
#include <functional>

namespace btsio {
namespace {

uint8_t ball_type_of(const char *name) {
    if (!name) return BTS_BALL_OTHER;
    if (!std::strcmp(name, "Ball_Wood")) return BTS_BALL_WOOD;
    if (!std::strcmp(name, "Ball_Stone")) return BTS_BALL_STONE;
    if (!std::strcmp(name, "Ball_Paper")) return BTS_BALL_PAPER;
    return BTS_BALL_OTHER;
}

// FNV-1a 64 (Ballrain's HASH section uses the same function).
void fnv(uint64_t &h, const void *p, size_t n) {
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t *>(p)[i]) * 1099511628211ull;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------- Lookup

CKObject *Lookup::cached(const char *name, CK_CLASSID cid) {
    CK_ID &id = ids_[name];
    if (id)
        if (CKObject *o = ctx_->GetObject(id)) return o;
    CKObject *o = ctx_->GetObjectByNameAndParentClass(const_cast<CKSTRING>(name), cid, nullptr);
    id = o ? o->GetID() : 0;
    return o;
}

int Lookup::cell(const char *array, int row, int col) {
    int value = 0;
    if (auto *a = static_cast<CKDataArray *>(cached(array, CKCID_DATAARRAY)))
        if (row < a->GetRowCount() && col < a->GetColumnCount()) a->GetElementValue(row, col, &value);
    return value;
}

CK3dEntity *Lookup::current_ball() {
    auto *a = static_cast<CKDataArray *>(cached("CurrentLevel", CKCID_DATAARRAY));
    return a && a->GetColumnCount() > 1 ? CK3dEntity::Cast(a->GetElementObject(0, 1)) : nullptr;
}

// ---------------------------------------------------------------------------------------------------- Events

namespace {
// The blocks BML+ 0.3.12 hooks (EventHook.cpp): the script, the sub-graph holding the block (top level if null) and
// the message. Of several matching blocks the last one counts, as in BML+'s search.
struct BlockRule {
    const char *script, *graph, *message;
    int code;
};
}  // namespace

bool Events::find_blocks(Lookup &lookup, std::string &error) {
    lookup_ = &lookup;
    CKContext *ctx = lookup.context();
    const BlockRule switch_events[] = {   // Switch On Message outputs
        {"Event_handler", nullptr, "Pause Level", PAUSE},
        {"Event_handler", nullptr, "Unpause Level", UNPAUSE},
        {"Event_handler", nullptr, "Start Level", START_LEVEL},
        {"Gameplay_Energy", nullptr, "Counter active", COUNTER_ON},
        {"Gameplay_Energy", nullptr, "Counter inactive", COUNTER_OFF},
    };
    const BlockRule wait_events[] = {   // Wait Message blocks
        {"Gameplay_Events", nullptr, "Checkpoint reached", CHECKPOINT},
        {"Gameplay_Events", nullptr, "Game Over", GAME_OVER},
        {"Gameplay_Events", nullptr, "Level_Finish", FINISH},
        {"Gameplay_Energy", nullptr, "Life_Up", LIFE_UP},
        {"Gameplay_Energy", nullptr, "Ball Off", BALL_OFF},
        {"Gameplay_Energy", nullptr, "Extrapoint", EXTRA_POINT},
        {"Gameplay_Ingame", "CamNav On/Off", "CamNav activate", CAMNAV_ON},
        {"Gameplay_Ingame", "CamNav On/Off", "CamNav deactivate", CAMNAV_OFF},
        {"Gameplay_Ingame", "BallNav On/Off", "BallNav activate", BALLNAV_ON},
        {"Gameplay_Ingame", "BallNav On/Off", "BallNav deactivate", BALLNAV_OFF},
    };
    CKMessageManager *mm = ctx->GetMessageManager();
    auto message_type = [&](const char *name) {   // by name: AddMessageType would add one
        for (int i = 0; i < mm->GetMessageTypeCount(); ++i)
            if (mm->GetMessageTypeName(i) && !std::strcmp(mm->GetMessageTypeName(i), name)) return i;
        return -1;
    };
    auto root = [&](const char *name) -> CKBehavior * {
        const int n = ctx->GetObjectsCountByClassID(CKCID_BEHAVIOR);
        CK_ID *ids = ctx->GetObjectsListByClassID(CKCID_BEHAVIOR);
        for (int i = 0; i < n; ++i) {
            auto *b = static_cast<CKBehavior *>(ctx->GetObject(ids[i]));
            if (b && !b->GetParent() && b->GetName() && !std::strcmp(b->GetName(), name)) return b;
        }
        return nullptr;
    };
    std::function<CKBehavior *(CKBehavior *, const char *)> graph = [&](CKBehavior *b, const char *name) {
        for (int i = 0; b && i < b->GetSubBehaviorCount(); ++i) {
            CKBehavior *sub = b->GetSubBehavior(i);
            if (sub->GetName() && !std::strcmp(sub->GetName(), name)) return sub;
            if (CKBehavior *found = graph(sub, name)) return found;
        }
        return static_cast<CKBehavior *>(nullptr);
    };
    auto last_block = [&](CKBehavior *g, const char *block, int message) {   // message < 0: any
        CKBehavior *found = nullptr;
        for (int i = 0; g && i < g->GetSubBehaviorCount(); ++i) {
            CKBehavior *sub = g->GetSubBehavior(i);
            if (!sub->GetName() || std::strcmp(sub->GetName(), block)) continue;
            CKParameterIn *in = sub->GetInputParameter(0);
            CKParameter *source = in ? in->GetDirectSource() : nullptr;
            int value = -1;
            if (source) source->GetValue(&value);
            if (message < 0 || value == message) found = sub;
        }
        return found;
    };
    switches_.clear();
    waits_.clear();
    for (const BlockRule &r : switch_events) {
        CKBehavior *script = root(r.script);
        CKBehavior *som = last_block(script, "Switch On Message", -1);
        const int type = message_type(r.message);
        if (!som || type < 0 || !script->GetOwner()) {
            error = std::string("no Switch On Message for ") + r.message + " in " + r.script;
            return false;
        }
        switches_.push_back(SwitchWatch{script->GetID(), som->GetID(), script->GetOwner()->GetID(), type,
                                        static_cast<Code>(r.code)});
    }
    for (const BlockRule &r : wait_events) {
        CKBehavior *script = root(r.script);
        const int type = message_type(r.message);
        CKBehavior *wait = last_block(r.graph ? graph(script, r.graph) : script, "Wait Message", type);
        if (!wait || type < 0) {
            error = std::string("no Wait Message for ") + r.message + " in " + r.script;
            return false;
        }
        waits_.push_back(WaitWatch{wait->GetID(), static_cast<Code>(r.code), false});
    }
    return true;
}

void Events::baseline() {
    CKContext *ctx = lookup_->context();
    for (WaitWatch &w : waits_) {
        auto *b = static_cast<CKBehavior *>(ctx->GetObject(w.block));
        w.active = b && b->IsOutputActive(0);
    }
    read_messages();   // delivered before frame 0: events of frame 0 (Host::load)
}

// Host::read_messages: the Switch On Message codes of the next frame.
void Events::read_messages() {
    CKContext *ctx = lookup_->context();
    for (const SwitchWatch &w : switches_) {
        auto *script = static_cast<CKBehavior *>(ctx->GetObject(w.script));
        auto *som = static_cast<CKBehavior *>(ctx->GetObject(w.block));
        auto *owner = static_cast<CKBeObject *>(ctx->GetObject(w.owner));
        if (!script || !som || !owner || !script->IsActive() || !som->IsActive()) continue;
        for (int i = 0; i < owner->GetLastFrameMessageCount(); ++i)
            if (owner->GetLastFrameMessage(i)->GetMsgType() == w.message) {
                pending_.push_back(w.code);
                break;
            }
    }
}

// BML+'s ActiveBallChanged reads Gameplay_Ingame's local "ActiveBall" (Host::active_ball, cached at OnLoadScript).
CK3dEntity *Events::active_ball() {
    auto *param = static_cast<CKParameter *>(active_param_id_ ? lookup_->context()->GetObject(active_param_id_) : nullptr);
    return param ? CK3dEntity::Cast(param->GetValueObject()) : nullptr;
}

// Host::after_tick: the frame's events (delivered at the end of the previous tick), then the SR rule: BML+ 0.3.12's
// timer adds the frame's delta after the frame's events when it runs. d is the frame's GetLastDeltaTime, kept at F5.
void Events::after_tick(float d) {
    CKContext *ctx = lookup_->context();
    const std::vector<Code> now = std::move(pending_);
    pending_.clear();
    for (Code code : now) apply(code);
    for (WaitWatch &w : waits_) {
        auto *b = static_cast<CKBehavior *>(ctx->GetObject(w.block));
        const bool active = b && b->IsOutputActive(0);
        if (w.active && !active) apply(w.code);
        w.active = active;
    }
    CK3dEntity *ball = active_ball();
    const CK_ID id = ball ? ball->GetID() : 0;
    if (id != active_ball_id_) {
        CKObject *old = active_ball_id_ ? ctx->GetObject(active_ball_id_) : nullptr;
        event(BTS_EV_BALL_CHANGE, ball ? ball_type_of(ball->GetName()) : BTS_BALL_NONE,
              old ? ball_type_of(old->GetName()) : BTS_BALL_NONE);
        active_ball_id_ = id;
    }
    if (sr_running_) sr_ += static_cast<double>(d);
}

void Events::finish(bts_trace_record &r, float d) {
    event_frame_ = r.frame;
    after_tick(d);
    // Host::fill's bookkeeping, with the Points cell record k read at F5.
    if (r.points > points_before_) extra_gain_ += r.points - points_before_;   // a rise: pickup points
    points_before_ = r.points;
    r.sr_ms = sr();
    uint16_t flags = r.flags;
    if (ballnav_) flags |= BTS_TF_INGAME;
    if (paused_) flags |= BTS_TF_PAUSED;
    if (finish_index_ >= 0) flags |= BTS_TF_FINISHED;
    if (sr_running_) flags |= BTS_TF_SR_RUNNING;
    r.flags = flags;
    fnv(hash_, &r.frame, sizeof(r.frame));
    fnv(hash_, r.ball_matrix, sizeof(r.ball_matrix));
    read_messages();
}

void Events::tail(float d) {
    after_tick(d);
    read_messages();
}

void Events::apply(Code code) {
    switch (code) {
        case COUNTER_ON:
            sr_running_ = true;
            if (!sr_started_) extra_gain_ = 0;   // the level's starting points are no pickup
            if (!sr_started_) event(BTS_EV_SR_START);
            sr_started_ = true;
            break;
        case COUNTER_OFF: sr_running_ = false; break;
        case PAUSE:
            sr_running_ = false;
            paused_ = true;
            event(BTS_EV_PAUSE, 1);
            break;
        case UNPAUSE:   // BML+ 0.3.12 restarts the timer on any unpause
            sr_running_ = true;
            if (!sr_started_) event(BTS_EV_SR_START);
            sr_started_ = true;
            paused_ = false;
            event(BTS_EV_PAUSE, 0);
            break;
        case START_LEVEL: event(BTS_EV_LEVEL_START, level_); break;
        case CHECKPOINT: event(BTS_EV_SECTOR, lookup_->cell("IngameParameter", 0, 1)); break;
        case BALL_OFF:
            dead_ = true;
            event(BTS_EV_DEATH, lookup_->cell("Energy", 0, 1));
            break;
        case EXTRA_POINT: {
            // The points added since the last EXTRA_POINT event: the Points cell rises in the frame before the event's
            // (the Wait Message hook runs a frame late), and two pickups of one frame give one event.
            const int32_t now = lookup_->cell("Energy", 0, 0);
            extra_gain_ += std::max<int32_t>(0, now - points_before_);
            points_before_ = now;
            event(BTS_EV_EXTRA_POINT, extra_gain_);
            extra_gain_ = 0;
            break;
        }
        case LIFE_UP: event(BTS_EV_EXTRA_LIFE, lookup_->cell("Energy", 0, 1)); break;
        case FINISH:
            if (finish_index_ < 0) finish_index_ = event_frame_;
            event(BTS_EV_LEVEL_FINISH);
            break;
        case GAME_OVER:
            game_over_ = true;
            event(BTS_EV_GAME_OVER);
            break;
        case BALLNAV_ON:
            if (dead_) event(BTS_EV_RESPAWN);
            dead_ = false;
            ballnav_ = true;
            event(BTS_EV_BALLNAV, 1);
            break;
        case BALLNAV_OFF:
            ballnav_ = false;
            event(BTS_EV_BALLNAV, 0);
            break;
        case CAMNAV_ON: event(BTS_EV_CAMNAV, 1); break;
        case CAMNAV_OFF: event(BTS_EV_CAMNAV, 0); break;
    }
}

void Events::event(uint32_t kind, int32_t a, int32_t b) {
    bts_event e{};
    e.size = sizeof(bts_event);
    e.kind = kind;
    e.frame = event_frame_;
    e.a = a;
    e.b = b;
    const size_t at = events_.size();
    events_.resize(at + e.size, 0);
    std::memcpy(events_.data() + at, &e, sizeof(e));
}

}  // namespace btsio
