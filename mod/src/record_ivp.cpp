// The record's IVP clock and PSI counts, the camera, the ball's IVP core and its friction contacts (record.hpp).
//
// Ported from engine/host/studio_host.cpp (Studio commit 485c034): the clock, PSI and camera part of Host::fill,
// Host::read_ivp's 2002 branch, store_contact, live_entity and contact_kind, except: a contact's `other` is
// 0xFFFFFFFF (the host's name_index needs the level blob, which retail does not send); its normal and point stay zero
// (the host takes them from its contact observers; the retail game has none, docs/retail-design.md 2 "Image
// patches"); and nothing allocates (record.hpp): objects are cached by CK id in members, live_entity checks the
// pointer's own id instead of a set of the context's entities, and contact kinds are not cached.
#include "events.hpp"
#include "ivp2002_read.hpp"
#include "record.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace btsio {
namespace {
bool starts_with(const char *s, const char *prefix) { return s && std::strncmp(s, prefix, std::strlen(prefix)) == 0; }

// The CK id stored in what may be an object, 0 if it cannot be read.
CK_ID id_at(const void *p) noexcept {
    __try {
        return static_cast<CKObject *>(const_cast<void *>(p))->GetID();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// A pointer read from the DLL's memory (a contact partner's client_data) as a 3D entity, only if it is one of the
// context's live 3D entities: the object of the id it holds is itself (the host looks it up in a set of them).
CK3dEntity *live_entity(CKContext *context, const void *p) {
    const CK_ID id = p ? id_at(p) : 0;
    CKObject *o = id ? context->GetObject(id) : nullptr;
    return o == p && CKIsChildClassOf(o, CKCID_3DENTITY) ? static_cast<CK3dEntity *>(o) : nullptr;
}
}  // namespace

CKObject *IvpFields::cached(CKContext *context, CK_ID &id, const char *name, CK_CLASSID cid) {
    if (id)
        if (CKObject *o = context->GetObject(id)) return o;
    CKObject *o = context->GetObjectByNameAndParentClass(const_cast<CKSTRING>(name), cid, nullptr);
    id = o ? o->GetID() : 0;
    return o;
}

void IvpFields::baseline(CKContext *context) {
    double now = 0, last_psi = 0;
    if (ivp2002_read::read_clock(context, now, last_psi)) psi_before_ = std::llround(last_psi * 66.0);
}

void IvpFields::fill(Lookup &lookup, bts_trace_record &r) {
    CKContext *ctx = lookup.context();
    double now = 0, last_psi = 0;
    if (ivp2002_read::read_clock(ctx, now, last_psi)) {
        r.ivp_time = now;
        const int64_t psi = std::llround(last_psi * 66.0);
        r.psis_this_frame = static_cast<uint16_t>(std::max<int64_t>(0, psi - psi_before_));
        r.psi_count = clock_reset_ ? static_cast<uint32_t>(psi) : 0;
        psi_before_ = psi;
    }
    uint16_t flags = 0;
    if (CK3dEntity *ball = (r.flags & BTS_TF_BALL) ? lookup.current_ball() : nullptr)
        if (read_ball(ctx, ball, r)) {
            flags |= BTS_TF_IVP;
            if (r.contact_total == 0) flags |= BTS_TF_AIRBORNE;
        }
    if (auto *cam = CK3dEntity::Cast(cached(ctx, cam_id_, "InGameCam", CKCID_3DENTITY))) {
        flags |= BTS_TF_CAMERA;
        const VxMatrix &m = cam->GetWorldMatrix();
        for (int k = 0; k < 3; ++k) {
            r.camera_pos[k] = m[3][k];
            r.camera_dir[k] = m[2][k];
        }
        // InGameCam is a target camera: only Render() turns it to its target, so its own z axis is stale in a game
        // that does not draw. The direction to the target is what Render() turns it to. Read only.
        CK3dEntity *target = CKIsChildClassOf(cam, CKCID_CAMERA) ? static_cast<CKCamera *>(cam)->GetTarget() : nullptr;
        if (target) {
            VxVector t;
            target->GetPosition(&t);
            const float d[3] = {t.x - m[3][0], t.y - m[3][1], t.z - m[3][2]};
            const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (length > 0)
                for (int k = 0; k < 3; ++k) r.camera_dir[k] = d[k] / length;
        }
        if (auto *ref = CK3dEntity::Cast(cached(ctx, cam_ref_id_, "Cam_OrientRef", CKCID_3DENTITY))) {
            const VxMatrix &o = ref->GetWorldMatrix();
            r.camera_yaw = static_cast<float>(std::atan2(static_cast<double>(o[2][0]), static_cast<double>(o[2][2])));
        }
    }
    r.flags |= flags;
}

// Host::read_ivp, the 2002 branch, with store_contact folded in. False when the ball has no physics object.
bool IvpFields::read_ball(CKContext *ctx, CK3dEntity *ball, bts_trace_record &r) {
    ivp2002_read::ball_core core;
    if (!ivp2002_read::read_ball(ctx, ball, core)) return false;
    std::memcpy(r.ivp_pos, core.pos, sizeof(r.ivp_pos));
    std::memcpy(r.ivp_quat, core.quat, sizeof(r.ivp_quat));
    std::memcpy(r.velocity, core.speed, sizeof(r.velocity));
    std::memcpy(r.angular_velocity, core.rot_speed, sizeof(r.angular_velocity));
    ivp2002_read::contact c[BTS_TRACE_CONTACTS];
    const unsigned total = ivp2002_read::read_contacts(core.real, c, BTS_TRACE_CONTACTS);
    r.contact_total = static_cast<uint8_t>(total);
    r.contact_count = static_cast<uint8_t>(std::min<unsigned>(total, BTS_TRACE_CONTACTS));
    for (int i = 0; i < r.contact_count; ++i) {
        bts_trace_contact &out = r.contacts[i];
        out.other = 0xFFFFFFFFu;
        out.kind = contact_kind(ctx, live_entity(ctx, c[i].partner));
        out.pressure = c[i].pressure;
        out.gap = c[i].gap;
    }
    return true;
}

// The partner's kind from the level's physics groups and from the names of the gameplay objects.
uint8_t IvpFields::contact_kind(CKContext *context, CK3dEntity *e) {
    if (!e) return BTS_CONTACT_UNKNOWN;
    auto in = [&](CK_ID &id, const char *group) {
        auto *g = static_cast<CKGroup *>(cached(context, id, group, CKCID_GROUP));
        return g && e->IsInGroup(g);
    };
    const char *n = e->GetName();
    if (in(floors_id_, "Phys_Floors")) return BTS_CONTACT_FLOOR;
    if (in(rails_id_, "Phys_FloorRails")) return BTS_CONTACT_RAIL;
    if (in(stoppers_id_, "Phys_FloorStopper")) return BTS_CONTACT_STOPPER;
    if (n && std::strstr(n, "Modul")) return BTS_CONTACT_MODULE;   // P_Modul_*, and Modul17_* parts
    if (starts_with(n, "Ball_") || starts_with(n, "P_Ball_")) return BTS_CONTACT_BALL;
    if (starts_with(n, "P_Box")) return BTS_CONTACT_WOOD;
    return BTS_CONTACT_UNKNOWN;
}

}  // namespace btsio
