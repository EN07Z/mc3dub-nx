/*
 * dk_state.c -- NV2A (OpenGL-style) register enum translation to Deko3D.
 */
#include "dk_state.h"

#include <string.h>

static float reg_f(const uint32_t *r, uint32_t m)
{
    float f;
    memcpy(&f, &r[m / 4], 4);
    return f;
}

DkCompareOp dk_conv_compare(uint32_t nv_func)
{
    switch (nv_func) {
    case 0x200: return DkCompareOp_Never;
    case 0x201: return DkCompareOp_Less;
    case 0x202: return DkCompareOp_Equal;
    case 0x203: return DkCompareOp_Lequal;
    case 0x204: return DkCompareOp_Greater;
    case 0x205: return DkCompareOp_NotEqual;
    case 0x206: return DkCompareOp_Gequal;
    case 0x207: return DkCompareOp_Always;
    default:    return DkCompareOp_Always;
    }
}

DkBlendFactor dk_conv_blend_factor(uint32_t nv_fac)
{
    switch (nv_fac) {
    case 0x0000: return DkBlendFactor_Zero;
    case 0x0001: return DkBlendFactor_One;
    case 0x0300: return DkBlendFactor_SrcColor;
    case 0x0301: return DkBlendFactor_InvSrcColor;
    case 0x0302: return DkBlendFactor_SrcAlpha;
    case 0x0303: return DkBlendFactor_InvSrcAlpha;
    case 0x0304: return DkBlendFactor_DstAlpha;
    case 0x0305: return DkBlendFactor_InvDstAlpha;
    case 0x0306: return DkBlendFactor_DstColor;
    case 0x0307: return DkBlendFactor_InvDstColor;
    case 0x0308: return DkBlendFactor_SrcAlphaSaturate;
    case 0x8001: return DkBlendFactor_ConstColor;
    case 0x8002: return DkBlendFactor_InvConstColor;
    case 0x8003: return DkBlendFactor_ConstAlpha;
    case 0x8004: return DkBlendFactor_InvConstAlpha;
    default:     return DkBlendFactor_One;
    }
}

DkBlendOp dk_conv_blend_op(uint32_t nv_eq)
{
    switch (nv_eq) {
    case 0x8006: return DkBlendOp_Add;
    case 0x8007: return DkBlendOp_Min;
    case 0x8008: return DkBlendOp_Max;
    case 0x800A: return DkBlendOp_Sub;
    case 0x800B: return DkBlendOp_RevSub;
    default:     return DkBlendOp_Add;
    }
}

DkStencilOp dk_conv_stencil_op(uint32_t nv_op)
{
    switch (nv_op) {
    case 0x0000: return DkStencilOp_Zero;
    case 0x150A: return DkStencilOp_Invert;
    case 0x1E00: return DkStencilOp_Keep;
    case 0x1E01: return DkStencilOp_Replace;
    case 0x1E02: return DkStencilOp_Incr;
    case 0x1E03: return DkStencilOp_Decr;
    case 0x8507: return DkStencilOp_IncrWrap;
    case 0x8508: return DkStencilOp_DecrWrap;
    default:     return DkStencilOp_Keep;
    }
}

DkFace dk_conv_cull_face(uint32_t nv_face)
{
    switch (nv_face) {
    case 0x0404: return DkFace_Front;
    case 0x0405: return DkFace_Back;
    case 0x0408: return DkFace_FrontAndBack;
    default:     return DkFace_Back;
    }
}

DkFrontFace dk_conv_front_face(uint32_t nv_ff)
{
    return nv_ff == 0x0900 ? DkFrontFace_CW : DkFrontFace_CCW;
}

DkPrimitive dk_conv_prim(uint32_t nv_prim)
{
    switch (nv_prim) {
    case 1:  return DkPrimitive_Points;
    case 2:  return DkPrimitive_Lines;
    case 3:  return DkPrimitive_LineLoop;
    case 4:  return DkPrimitive_LineStrip;
    case 5:  return DkPrimitive_Triangles;
    case 6:  return DkPrimitive_TriangleStrip;
    case 7:  return DkPrimitive_TriangleFan;
    case 8:  return DkPrimitive_Quads;
    case 9:  return DkPrimitive_QuadStrip;
    case 10: return DkPrimitive_Polygon;
    default: return DkPrimitive_Triangles;
    }
}

DkWrapMode dk_conv_wrap(uint32_t nv_wrap)
{
    switch (nv_wrap & 0xF) {
    case 1:  return DkWrapMode_Repeat;
    case 2:  return DkWrapMode_MirroredRepeat;
    case 3:  return DkWrapMode_ClampToEdge;
    case 4:  return DkWrapMode_ClampToBorder;
    case 5:  return DkWrapMode_ClampToEdge; /* match nv2a_gl.c wrap_mode(5) */
    default: return DkWrapMode_Repeat;
    }
}

uint32_t dk_conv_color_mask(uint32_t nv_mask)
{
    uint32_t m = 0;
    if (nv_mask & 0x00010000u) m |= DkColorMask_R;
    if (nv_mask & 0x00000100u) m |= DkColorMask_G;
    if (nv_mask & 0x00000001u) m |= DkColorMask_B;
    if (nv_mask & 0x01000000u) m |= DkColorMask_A;
    return m;
}

void dk_state_from_regs(const uint32_t *r,
                        int has_depth,
                        DkRasterizerState *rast,
                        DkDepthStencilState *ds,
                        DkColorState *col,
                        DkColorWriteState *cw,
                        DkBlendState *bl,
                        uint8_t *stencil_ref,
                        uint8_t *stencil_mask,
                        uint8_t *stencil_wmask,
                        float blend_const[4],
                        uint32_t *signed_blend_eq)
{
    uint32_t blend_en   = r[0x304 / 4];
    uint32_t blend_src  = r[0x344 / 4];
    uint32_t blend_dst  = r[0x348 / 4];
    uint32_t blend_eq   = r[0x350 / 4]; /* NV097_SET_BLEND_EQUATION (0x340 is alpha ref!) */
    uint32_t blend_col  = r[0x34C / 4];
    uint32_t depth_en   = r[0x30C / 4];
    uint32_t depth_func = r[0x354 / 4];
    uint32_t depth_wr   = r[0x35C / 4];
    uint32_t cmask      = r[0x358 / 4];
    uint32_t cull_en    = r[0x308 / 4];
    uint32_t cull_face  = r[0x39C / 4];
    uint32_t front_face = r[0x3A0 / 4];
    uint32_t sten_en    = r[0x32C / 4];
    uint32_t sten_func  = r[0x364 / 4];
    uint32_t sten_ref   = r[0x368 / 4];
    uint32_t sten_mask  = r[0x36C / 4];
    uint32_t sten_op_f  = r[0x370 / 4];
    uint32_t sten_op_z  = r[0x374 / 4];
    uint32_t sten_op_p  = r[0x378 / 4];
    uint32_t sten_wmask = r[0x360 / 4];

    dkRasterizerStateDefaults(rast);
    rast->depthClampEnable = 1; /* NV2A clamps depth instead of clipping */
    rast->cullMode = cull_en ? dk_conv_cull_face(cull_face ? cull_face : 0x0405u) : DkFace_None;
    /* True OriginUpperLeft (sw.y=0 -> row 0) preserves NV2A screen-space winding directly. */
    rast->frontFace = (front_face == 0x0900u) ? DkFrontFace_CW : DkFrontFace_CCW;

    dkDepthStencilStateDefaults(ds);
    ds->depthTestEnable = (has_depth && depth_en) ? 1 : 0;
    ds->depthWriteEnable = (has_depth && depth_wr) ? 1 : 0;
    ds->depthCompareOp = dk_conv_compare(depth_func ? depth_func : 0x203u);
    {
        DkCompareOp sfn = dk_conv_compare(sten_func ? sten_func : 0x207u);
        DkStencilOp sf  = dk_conv_stencil_op(sten_op_f ? sten_op_f : 0x1E00u);
        DkStencilOp sz  = dk_conv_stencil_op(sten_op_z ? sten_op_z : 0x1E00u);
        DkStencilOp sp  = dk_conv_stencil_op(sten_op_p ? sten_op_p : 0x1E00u);
        uint8_t swm = (uint8_t)(sten_wmask & 0xFFu);
        /* Disable hardware stencil test when mathematically a no-op
         * (Always + Keep/Keep/Keep or writeMask==0): unlocks pure Maxwell
         * Zcull fast-Z across ~80-86% of MC3's draws with bit-identical output. */
        int sten_noop = (sfn == DkCompareOp_Always) &&
                        (swm == 0u ||
                         (sf == DkStencilOp_Keep &&
                          sz == DkStencilOp_Keep &&
                          sp == DkStencilOp_Keep));
        ds->stencilTestEnable = (has_depth && sten_en && !sten_noop) ? 1 : 0;
        ds->stencilFrontCompareOp = sfn;
        ds->stencilFrontFailOp = sf;
        ds->stencilFrontDepthFailOp = sz;
        ds->stencilFrontPassOp = sp;
        ds->stencilBackCompareOp = sfn;
        ds->stencilBackFailOp = sf;
        ds->stencilBackDepthFailOp = sz;
        ds->stencilBackPassOp = sp;
    }

    dkColorStateDefaults(col);
    dkColorStateSetBlendEnable(col, 0, blend_en != 0);

    dkColorWriteStateDefaults(cw);
    dkColorWriteStateSetMask(cw, 0, dk_conv_color_mask(cmask));

    dkBlendStateDefaults(bl);
    {
        DkBlendOp op = dk_conv_blend_op(blend_eq);
        DkBlendFactor sf = dk_conv_blend_factor(blend_src);
        DkBlendFactor df = dk_conv_blend_factor(blend_dst);
        dkBlendStateSetOps(bl, op, op);
        dkBlendStateSetFactors(bl, sf, df, sf, df);
    }

    if (signed_blend_eq) {
        if (blend_en && (blend_eq == 0xF005u || blend_eq == 0xF006u) &&
            blend_src == 1u && blend_dst == 1u) {
            *signed_blend_eq = blend_eq;
        } else {
            *signed_blend_eq = 0;
        }
    }

    if (stencil_ref)   *stencil_ref   = (uint8_t)(sten_ref & 0xFF);
    if (stencil_mask)  *stencil_mask  = (uint8_t)(sten_mask & 0xFF);
    if (stencil_wmask) *stencil_wmask = (uint8_t)(sten_wmask & 0xFF);
    if (blend_const) {
        const float k = 1.0f / 255.0f;
        blend_const[0] = (float)((blend_col >> 16) & 0xFF) * k;
        blend_const[1] = (float)((blend_col >> 8)  & 0xFF) * k;
        blend_const[2] = (float)(blend_col         & 0xFF) * k;
        blend_const[3] = (float)((blend_col >> 24) & 0xFF) * k;
    }
    (void)reg_f;
}

int dk_conv_vtx_attrib(uint32_t nv_type, uint32_t nv_size,
                       DkVtxAttribSize *out_size, DkVtxAttribType *out_type,
                       int *out_bgra, uint32_t *out_bytes)
{
    static const DkVtxAttribSize sz8[5]  = { DkVtxAttribSize_1x8, DkVtxAttribSize_1x8, DkVtxAttribSize_2x8, DkVtxAttribSize_3x8, DkVtxAttribSize_4x8 };
    static const DkVtxAttribSize sz16[5] = { DkVtxAttribSize_1x16, DkVtxAttribSize_1x16, DkVtxAttribSize_2x16, DkVtxAttribSize_3x16, DkVtxAttribSize_4x16 };
    static const DkVtxAttribSize sz32[5] = { DkVtxAttribSize_1x32, DkVtxAttribSize_1x32, DkVtxAttribSize_2x32, DkVtxAttribSize_3x32, DkVtxAttribSize_4x32 };

    if (nv_size == 0 || nv_size > 4)
        return 0;
    *out_bgra = 0;

    switch (nv_type) {
    case 0: /* D3DCOLOR: 4 bytes B,G,R,A normalized */
        *out_size = DkVtxAttribSize_4x8;
        *out_type = DkVtxAttribType_Unorm;
        *out_bgra = 1;
        *out_bytes = 4;
        return 1;
    case 1: /* S1: signed normalized short */
        *out_size = sz16[nv_size];
        *out_type = DkVtxAttribType_Snorm;
        *out_bytes = nv_size * 2u;
        return 1;
    case 2: /* Float */
        *out_size = sz32[nv_size];
        *out_type = DkVtxAttribType_Float;
        *out_bytes = nv_size * 4u;
        return 1;
    case 4: /* Unsigned byte normalized */
        *out_size = sz8[nv_size];
        *out_type = DkVtxAttribType_Unorm;
        *out_bytes = nv_size;
        return 1;
    case 5: /* S32K: signed short scaled (as-is) */
        *out_size = sz16[nv_size];
        *out_type = DkVtxAttribType_Sscaled;
        *out_bytes = nv_size * 2u;
        return 1;
    default:
        return 0;
    }
}
