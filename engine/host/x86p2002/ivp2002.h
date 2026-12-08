#pragma once
// Raw memory layout of the 2002 physics_RT.dll (sha256 e72e4afc..., checked by phys2002::load before any read), the
// part the trace record needs. Taken from Ballrain BallrainIO/src/Ivp2002.h at commit fc40c8e (verified there with a
// read-only probe on the retail game, Ballrain docs/state-spec.md sections 2 and 3), plus the offsets Ballrain's
// headless/src/phys2002.cpp (the clock reset) and ballrain_agent.cpp (CP_PRESSURE) use at that commit.
// Every offset is valid for that exact file only.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ivp2002 {
// CKIpionManager (the physics manager)
constexpr ptrdiff_t MGR_MOVABLE_VEC = 0x28;   // IVP_U_Vector<IVP_Real_Object>: u16 memsize, u16 n, void **elems
constexpr ptrdiff_t MGR_ENV = 0xC0;           // IVP_Environment *
constexpr ptrdiff_t MGR_DELTA = 0xC8;         // f32 smoothed delta (ms)

// IVP_Environment
constexpr ptrdiff_t ENV_TIME_MANAGER = 0x04;          // IVP_Time_Manager *
constexpr ptrdiff_t TM_BASE_TIME = 0x18;              // f64 IVP_Time_Manager::base_time
constexpr ptrdiff_t ENV_CURRENT_TIME = 0x120;         // f64
constexpr ptrdiff_t ENV_NEXT_PSI = 0x128;             // f64 time_of_next_psi
constexpr ptrdiff_t ENV_LAST_PSI = 0x130;             // f64 time_of_last_psi
constexpr ptrdiff_t ENV_NEXT_MOVEMENT_CHECK = 0x140;  // i16
// IVP_Real_Object *static_object: not in Ballrain's tables. The 13th pointer of IVP_Environment in the IVP source
// (ivp_environment.hxx; no vtable, as time_manager at 0x04 shows); confirmed by the host finding the ball through it
// wherever the source physics has it (docs/engine.md section 8).
constexpr ptrdiff_t ENV_STATIC_OBJECT = 0x30;

// IVP_Object / IVP_Real_Object
constexpr ptrdiff_t RO_TYPE = 0x04;     // i32 object_type (1 = cluster, 2 = polygon, 3 = ball)
constexpr ptrdiff_t RO_NEXT = 0x08;     // next_in_cluster
constexpr ptrdiff_t RO_PREV = 0x0C;     // prev_in_cluster
constexpr int TYPE_CLUSTER = 1;
constexpr ptrdiff_t RO_FRIC = 0x28;    // IVP_Synapse_Friction * friction_synapses
constexpr ptrdiff_t RO_CORE = 0xA4;     // IVP_Core * physical_core
constexpr ptrdiff_t RO_CLIENT = 0xB0;   // void * client_data (the CK3dEntity)

// IVP_Core
constexpr ptrdiff_t CO_RS = 0x94;    // f32 x3 rot_speed
constexpr ptrdiff_t CO_S = 0xA4;     // f32 x3 speed
constexpr ptrdiff_t CO_POS = 0xB8;   // f64 x3 pos_world_f_core_last_psi
constexpr ptrdiff_t CO_QL = 0xE8;    // f64 x4 q_world_f_core_last_psi (x y z w)

// IVP_Synapse_Friction and its contact point (IVP_Contact_Point_Fast)
constexpr ptrdiff_t SF_NEXT = 0x00;
constexpr ptrdiff_t SF_LOBJ = 0x08;
constexpr ptrdiff_t SF_CPOFF = 0x0C;      // i16 contact_point_offset
constexpr ptrdiff_t CP_SYN0 = 0x08;
constexpr ptrdiff_t CP_SYN1 = 0x1C;
constexpr ptrdiff_t CP_LT = 0x40;         // IVP_Impact_Solver_Long_Term * tmp_contact_info (freed after the PSI)
constexpr ptrdiff_t CP_PRESSURE = 0x54;   // f32 now_friction_pressure
constexpr ptrdiff_t CP_GAP = 0x58;        // f32 last_gap_len
constexpr ptrdiff_t LT_NORMAL = 0x00;     // f32 x3 surf_normal
constexpr ptrdiff_t LT_POINT = 0x20;      // f64 x3 contact_point_ws

constexpr ptrdiff_t RVA_RAND_SEED = 0x685B4;   // IVP_RAND_SEED
}  // namespace ivp2002
