/*
 * dk_state.h -- NV2A register/enum translation helpers for Deko3D.
 */
#ifndef NV2A_DK_STATE_H
#define NV2A_DK_STATE_H

#include <deko3d.h>
#include <stdint.h>

DkCompareOp   dk_conv_compare(uint32_t nv_func);
DkBlendFactor dk_conv_blend_factor(uint32_t nv_fac);
DkBlendOp     dk_conv_blend_op(uint32_t nv_eq);
DkStencilOp   dk_conv_stencil_op(uint32_t nv_op);
DkFace        dk_conv_cull_face(uint32_t nv_face);
DkFrontFace   dk_conv_front_face(uint32_t nv_ff);
DkPrimitive   dk_conv_prim(uint32_t nv_prim);
DkWrapMode    dk_conv_wrap(uint32_t nv_wrap);
uint32_t      dk_conv_color_mask(uint32_t nv_mask);

/* Build Deko3D state blocks directly from the NV2A method shadow `r`. */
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
                        uint32_t *signed_blend_eq);

/* Map NV097 direct vertex attribute type/size to DkVtxAttribState fields. */
int dk_conv_vtx_attrib(uint32_t nv_type, uint32_t nv_size,
                       DkVtxAttribSize *out_size, DkVtxAttribType *out_type,
                       int *out_bgra, uint32_t *out_bytes);

#endif /* NV2A_DK_STATE_H */
