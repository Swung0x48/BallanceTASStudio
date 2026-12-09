// The HS readout and the small score balls still flying to the player ball (record.hpp).
//
// The count is engine/host/studio_host.cpp's Host::followers and find_score_balls (Studio working tree of 2026-12-08,
// after 485c034), itself Ballrain's Agent::CountFollowers without its watched-group filter, in fixed arrays instead of
// a vector, strings and a map (nothing is allocated in a frame, record.hpp). The readout is Ballrain's
// BallrainIO/src/Agent.cpp AgentSnapHs (commit 62cc8b1: Energy row 0 columns 0, 1 and 5, AllLevel column 6 of the
// current level, all of them ints) with the HS rule of Ballrain docs/benchmarks.md "HS readout": the end screen's
// score is Points + 20 x the small balls still flying + Lifes x LifeBonus + LevelBonus, read when the SR tail ends
// (the frame the counter stops).
#include "events.hpp"
#include "record.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace btsio {
namespace {
// A score ball's objects are P_Extra_Point_Ball<k><nnn>: k = 0 the ball the player touches, 1..6 its small balls,
// nnn the instance (-1: none, the template). Ballrain's ParseFollowerName.
bool score_ball_name(const char *n, int &instance, int &k) {
    static const char kPrefix[] = "P_Extra_Point_Ball";
    const size_t length = sizeof(kPrefix) - 1;
    if (!n || std::strncmp(n, kPrefix, length) || n[length] < '0' || n[length] > '6') return false;
    const char *rest = n + length + 1;
    const size_t r = std::strlen(rest);
    if (r && !(r == 3 && std::isdigit(static_cast<unsigned char>(rest[0])) &&
               std::isdigit(static_cast<unsigned char>(rest[1])) && std::isdigit(static_cast<unsigned char>(rest[2]))))
        return false;
    instance = r ? (rest[0] - '0') * 100 + (rest[1] - '0') * 10 + (rest[2] - '0') : -1;
    k = n[length] - '0';
    return true;
}

bool int_cell(CKDataArray *a, int row, int col, int32_t &out) {
    if (!a || row >= a->GetRowCount() || col >= a->GetColumnCount() || a->GetColumnType(col) != CKARRAYTYPE_INT)
        return false;
    int v = 0;
    if (!a->GetElementValue(row, col, &v)) return false;
    out = v;
    return true;
}
}  // namespace

// The game hides the touched ball when its 100 points are added, and a small ball when it arrives (+20) or is lost at a
// checkpoint, so the count needs no history. An instance whose touched ball is missing counts none.
uint8_t Followers::count(CKContext *context) {
    // The objects are found again when the 3D entities (of every class: the balls are 3D sprites) change in number, or
    // a cached one is gone or renamed (an id is reused once its object is gone).
    int entities = 0;
    for (CK_CLASSID cid = 0; cid < CKGetClassCount(); ++cid)
        if (CKIsChildClassOf(cid, CKCID_3DENTITY)) entities += context->GetObjectsCountByClassID(cid);
    bool fresh = entities == entities_;
    for (int i = 0; fresh && i < found_; ++i)
        for (int k = 0; fresh && k < 7; ++k)
            if (const CK_ID id = score_balls_[i].ball[k]) {
                CKObject *o = context->GetObject(id);
                fresh = o && o->GetName() && !std::strcmp(score_balls_[i].name[k], o->GetName());
            }
    if (!fresh) {
        find(context);
        entities_ = entities;
    }
    unsigned n = 0;
    for (int i = 0; i < found_; ++i) {
        const ScoreBall &s = score_balls_[i];
        CKObject *touched = s.ball[0] ? context->GetObject(s.ball[0]) : nullptr;
        if (!touched || touched->IsVisible()) continue;
        for (int k = 1; k < 7; ++k)
            if (CKObject *o = s.ball[k] ? context->GetObject(s.ball[k]) : nullptr) n += o->IsVisible() ? 1 : 0;
    }
    return static_cast<uint8_t>(std::min(n, 255u));
}

// Every object of every 3D entity class (the context's own id lists: nothing is allocated), grouped by instance.
void Followers::find(CKContext *context) {
    found_ = 0;
    for (CK_CLASSID cid = 0; cid < CKGetClassCount(); ++cid) {
        if (!CKIsChildClassOf(cid, CKCID_3DENTITY)) continue;
        const int count = context->GetObjectsCountByClassID(cid);
        const CK_ID *ids = context->GetObjectsListByClassID(cid);
        for (int j = 0; ids && j < count; ++j) {
            CKObject *o = context->GetObject(ids[j]);
            int instance = 0, k = 0;
            if (!o || !score_ball_name(o->GetName(), instance, k)) continue;
            int i = 0;
            while (i < found_ && score_balls_[i].instance != instance) ++i;
            if (i == found_) {
                if (found_ == kMaxInstances) continue;   // more instances than any level has: the rest is not counted
                score_balls_[found_++] = ScoreBall{instance, {}, {}};
            }
            score_balls_[i].ball[k] = o->GetID();
            std::snprintf(score_balls_[i].name[k], sizeof(score_balls_[i].name[k]), "%s", o->GetName());
        }
    }
}

HsReadout read_hs(Lookup &lookup, Followers &followers, int level) {
    HsReadout h;
    auto *energy = static_cast<CKDataArray *>(lookup.cached("Energy", CKCID_DATAARRAY));
    const bool parts = int_cell(energy, 0, 0, h.points) & int_cell(energy, 0, 1, h.lives) &
                       int_cell(energy, 0, 5, h.life_bonus);
    int32_t current = 0;
    if (int_cell(static_cast<CKDataArray *>(lookup.cached("CurrentLevel", CKCID_DATAARRAY)), 0, 0, current) &&
        current >= 1)
        level = current;
    const bool bonus = level >= 1 &&
                       int_cell(static_cast<CKDataArray *>(lookup.cached("AllLevel", CKCID_DATAARRAY)), level - 1, 6,
                                h.level_bonus);
    h.followers = followers.count(lookup.context());
    if (parts && bonus) h.hs = h.points + 20 * h.followers + h.lives * h.life_bonus + h.level_bonus;
    return h;
}

}  // namespace btsio
