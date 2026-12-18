// ps3prof.h -- R66: scope timers for the per-frame update (bots, physics, server) and the model
// passes.  Printed as ACPS3-PROF / ACPS3-PROFM next to every ACPS3-PASS line (see rendergl.cpp).
// Nothing here changes behaviour; on the host build every macro is a no-op.
#ifndef PS3PROF_H
#define PS3PROF_H

enum
{
    PF_UPD_SLEEPS, PF_UPD_SYNCENT, PF_UPD_PHYSFRAME, PF_UPD_WEAPONSTATE, PF_UPD_SHOOT, PF_UPD_BOUNCE,
    PF_UPD_OTHERS, PF_UPD_GETS2C, PF_UPD_BOTS, PF_BOT_ITEMS, PF_BOT_AI, PF_BOT_MOVE, PF_BOT_SENDINFO,
    PF_UPD_LOCAL, PF_UPD_C2S, PF_PHYS_STEP, PF_SERVERSLICE, PF_WAYPOINTS,
    PF_RAYTABLE, PF_MM_LOOP, PF_RM_CALL, PF_RM_LOAD, PF_RM_OCC, PF_BM_RENDER, PF_BM_SHADOW,
    PF_CLIENTS, PF_ENTITIES, PF_BOUNCEENTS, PF_HUDGUN, PF_ENDBATCHES,
    PF_C_OCCLUDED,          // counter only: models rejected by isoccluded()
    PF_W_OCC,               // r95: render_seg_new's per-block occlusion loop (isoccluded per cube)
    PF_C_WCELLS,            // r95: counter only: cubes that loop tested
    PF_COUNT
};

#if defined(PS3) && !defined(ACPS3_RELEASE)   /* release: no per-scope timers */
#include "ps3platform.h"
extern void acps3_prof_add(int id, unsigned us);
extern void acps3_prof_count(int id, unsigned n);
/* R68: which draw phase the per-model table is filling (0 map, 1 edit, 2 clients, 3 entities, 4 hudgun,
   5 reflection, 6 other). */
extern int acps3_prof_phase;
#define PROFPHASE(n) (acps3_prof_phase = (n))
struct ProfScope
{
    int id; unsigned long long t0;
    ProfScope(int i) : id(i), t0(acps3_microseconds()) {}
    ~ProfScope() { acps3_prof_add(id, (unsigned)(acps3_microseconds() - t0)); }
};
#define PROF(id) ProfScope prof_scope_##id(id)
#define PROFN(id, n) acps3_prof_count(id, n)
#else
#define PROF(id) ((void)0)
#define PROFN(id, n) ((void)0)
#define PROFPHASE(n) ((void)0)
#endif

#endif
