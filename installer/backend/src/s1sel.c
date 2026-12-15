/* 第一级的选槽求值（说明见 s1sel.h）。 */
#include "s1sel.h"

#include <string.h>

void gk3w_s1_eval(const uint8_t *misc, const int s2ok[2], gk3w_s1_result *out)
{
    uint8_t bc[32];
    gk3_vab v;
    memset(out, 0, sizeof *out);
    out->slot = -1;
    gk3_vab_parse(misc + GK3_MISC_SYSTEM_OFF, &v);
    out->merge = v.valid ? v.merge_status : GK3_MERGE_UNKNOWN;
    if (gk3_rec_validate(misc + GK3_MISC_GK3_OFF) == GK3_OK && gk3_rec_last_slot(misc + GK3_MISC_GK3_OFF))
        out->hint = gk3_rec_last_slot(misc + GK3_MISC_GK3_OFF) - 1u;
    memcpy(bc, misc + GK3_MISC_BCAB_OFF, sizeof bc);
    /* 种类是 boot 的每一轮标掉一槽，两槽都标过就不再是 boot：三轮足够 */
    for (unsigned round = 0; round < 3; round++) {
        gk3_sel sel;
        unsigned slot;
        gk3_s1_select(bc, out->hint, out->merge, false, &sel);
        out->kind = sel.kind;
        out->bcab_err = sel.bcab_err;
        slot = sel.slot & 1u;
        if (sel.kind == GK3_SEL_BOOT) {
            if (s2ok[slot]) {
                out->slot = (int)slot;
                return;
            }
            gk3_bcab_set_unbootable(bc, slot);
            out->marked |= 1u << slot;
            continue;
        }
        /* BCAB 无效、noslot、merging：不标，先看选出的那一槽（BCAB 无效时是提示槽），再看另一槽 */
        if (sel.kind == GK3_SEL_BCAB_INVALID)
            slot = out->hint;
        if (s2ok[slot])
            out->slot = (int)slot;
        else if (s2ok[slot ^ 1u])
            out->slot = (int)(slot ^ 1u);
        return;
    }
}

int gk3w_s1_boots_android(const gk3w_s1_result *r)
{
    return r->slot >= 0 && (r->kind == GK3_SEL_BOOT || r->kind == GK3_SEL_BCAB_INVALID);
}

const char *gk3w_s1_kind_name(gk3_sel_kind k)
{
    switch (k) {
    case GK3_SEL_BOOT: return gk3_s1sel_name(GK3_S1SEL_BOOT);
    case GK3_SEL_BCAB_INVALID: return gk3_s1sel_name(GK3_S1SEL_BCAB_INVALID);
    case GK3_SEL_NOSLOT: return gk3_s1sel_name(GK3_S1SEL_NOSLOT);
    case GK3_SEL_MERGING: return gk3_s1sel_name(GK3_S1SEL_MERGING);
    }
    return "?";
}
