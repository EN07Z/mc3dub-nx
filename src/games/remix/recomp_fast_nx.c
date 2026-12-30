/*
 * src/games/remix/recomp_fast_nx.c
 *
 * Profile-guided native C / AArch64 NEON implementations for the 53 hottest
 * Core 0 functions measured during live San Diego racing (r32_prof: ~39% of
 * all Core 0 self time and ~47,000 calls/frame).
 *
 * Every function preserves exact x86 ABI, guest stack cleanup, NV2A pushbuffer
 * word layout, and IEEE-754 semantics (-ffp-contract=off, no fast-math drift).
 * Placed in .text.hot via __attribute__((hot)) and compiled at -O3 with
 * -ffixed-x27 -ffixed-x28 (x27=g_xbox_mem_offset, x28=&g_recomp_cpu).
 *
 * Tools/opt_gen_nx.py renames the corresponding lifted bodies in
 * work-remix/gen/recomp_0*.c to sub_XXXXXXXX_orig so these link cleanly.
 */

#define RECOMP_FAST_NX 1
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "recomp_types.h"
#include "xbox_memory_layout.h"

#define FAST_HOT __attribute__((hot))

/* Lifted callees invoked from rare/fallback paths of our native overrides. */
extern void sub_004126A0(void);
extern void sub_00416710(void);
extern void sub_00416850(void);
extern void sub_004164E0(void);
extern void sub_004144B0(void);
extern void sub_004135F0(void);
extern void sub_00413770(void);
extern void sub_004137B0(void);
extern void sub_00413700(void);
extern void sub_00415B00(void);
extern void sub_00415530(void);
extern void sub_00412610(void);
extern void sub_00415D00(void);
extern void sub_00411350(void);
extern void sub_00411D80(void);
extern void sub_00411470(void);
extern void sub_004114A0(void);
extern void sub_00411FB0(void);
extern void sub_00412270(void);
extern void sub_0041C730(void);
extern void sub_0041C8A0(void);
extern void sub_0041CE10(void);
extern void sub_0041CFF0(void);
extern void sub_0041D7A0(void);
extern void sub_0042B06D(void);
/* Wave-2 rare/helper callees */
extern void sub_00412E10(void);
extern void sub_004151C0(void);
extern void sub_00415220(void);
extern void sub_00414850(void);
extern void sub_00415440(void);
extern void sub_00418D50(void);
extern void sub_004169C2(void);
extern void sub_0037F096(void);
extern void sub_004173FD(void);
extern void sub_00211760(void);
extern void sub_000E3D90(void);
extern void sub_00412580(void);
extern void sub_000E45C0(void);
extern void sub_000E2B90(void);
extern void sub_002D1810(void);
extern void sub_0004F690(void);
extern void sub_000E92D0(void);
extern void sub_000E32A0(void);
extern void sub_000DD600(void);

static __forceinline void call_cdecl0(void (*fn)(void))
{
    uint32_t esp = g_esp - 4u;
    MEM32(esp) = 0u;
    g_esp = esp;
    fn();
}

static __forceinline void call_stdcall1(void (*fn)(void), uint32_t a0)
{
    uint32_t esp = g_esp - 8u;
    MEM32(esp + 4u) = a0;
    MEM32(esp) = 0u;
    g_esp = esp;
    fn();
}

static __forceinline void call_stdcall2(void (*fn)(void), uint32_t a0, uint32_t a1)
{
    uint32_t esp = g_esp - 12u;
    MEM32(esp + 8u) = a1;
    MEM32(esp + 4u) = a0;
    MEM32(esp) = 0u;
    g_esp = esp;
    fn();
}

static __forceinline void call_stdcall3(void (*fn)(void), uint32_t a0, uint32_t a1, uint32_t a2)
{
    uint32_t esp = g_esp - 16u;
    MEM32(esp + 12u) = a2;
    MEM32(esp + 8u) = a1;
    MEM32(esp + 4u) = a0;
    MEM32(esp) = 0u;
    g_esp = esp;
    fn();
}

static __forceinline void call_cdecl1(void (*fn)(void), uint32_t a0)
{
    uint32_t esp = g_esp - 8u;
    MEM32(esp + 4u) = a0;
    MEM32(esp) = 0u;
    g_esp = esp;
    fn();
    g_esp += 4u;
}

static __forceinline void call_thiscall0(void (*fn)(void), uint32_t self)
{
    g_ecx = self;
    call_cdecl0(fn);
}

static __forceinline void call_thiscall1(void (*fn)(void), uint32_t self, uint32_t a0)
{
    g_ecx = self;
    call_stdcall1(fn, a0);
}

static __forceinline void call_thiscall2(void (*fn)(void), uint32_t self, uint32_t a0, uint32_t a1)
{
    g_ecx = self;
    call_stdcall2(fn, a0, a1);
}

static __forceinline void call_stdcall4(void (*fn)(void), uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    uint32_t esp = g_esp - 20u;
    MEM32(esp + 16u) = a3;
    MEM32(esp + 12u) = a2;
    MEM32(esp + 8u)  = a1;
    MEM32(esp + 4u)  = a0;
    MEM32(esp)       = 0u;
    g_esp = esp;
    fn();
}

static __forceinline void call_thiscall6(void (*fn)(void), uint32_t self,
                                         uint32_t a0, uint32_t a1, uint32_t a2,
                                         uint32_t a3, uint32_t a4, uint32_t a5)
{
    uint32_t esp = g_esp - 28u;
    MEM32(esp + 24u) = a5;
    MEM32(esp + 20u) = a4;
    MEM32(esp + 16u) = a3;
    MEM32(esp + 12u) = a2;
    MEM32(esp + 8u)  = a1;
    MEM32(esp + 4u)  = a0;
    MEM32(esp)       = 0u;
    g_ecx = self;
    g_esp = esp;
    fn();
}

static __forceinline void call_icall_thiscall0(uint32_t target_va, uint32_t self)
{
    uint32_t saved_esp = g_esp;
    uint32_t esp = saved_esp - 4u;
    MEM32(esp) = 0u;
    g_ecx = self;
    g_esp = esp;
    int nc = 0;
    recomp_func_t fn = recomp_lookup_fast(target_va, &nc);
    if (__builtin_expect(fn != NULL, 1)) {
        fn();
    } else {
        g_esp = saved_esp;
        g_eax = 0u;
    }
}

static __forceinline void call_icall_stdcall1(uint32_t target_va, uint32_t a0, uint32_t site_va)
{
    (void)site_va;
    uint32_t saved_esp = g_esp;
    uint32_t esp = saved_esp - 8u;
    MEM32(esp + 4u) = a0;
    MEM32(esp) = 0u;
    g_esp = esp;
    int nc = 0;
    recomp_func_t fn = recomp_lookup_fast(target_va, &nc);
    if (__builtin_expect(fn != NULL, 1)) {
        fn();
    } else {
        g_esp = saved_esp;
        g_eax = 0u;
    }
}

static __forceinline void call_icall_thiscall1(uint32_t target_va, uint32_t self, uint32_t a0)
{
    uint32_t saved_esp = g_esp;
    uint32_t esp = saved_esp - 8u;
    MEM32(esp + 4u) = a0;
    MEM32(esp) = 0u;
    g_ecx = self;
    g_esp = esp;
    int nc = 0;
    recomp_func_t fn = recomp_lookup_fast(target_va, &nc);
    if (__builtin_expect(fn != NULL, 1)) {
        fn();
    } else {
        g_esp = saved_esp;
        g_eax = 0u;
    }
}

static __forceinline void call_icall_stdcall2(uint32_t target_va, uint32_t a0, uint32_t a1)
{
    uint32_t saved_esp = g_esp;
    uint32_t esp = saved_esp - 12u;
    MEM32(esp + 8u) = a1;
    MEM32(esp + 4u) = a0;
    MEM32(esp) = 0u;
    g_esp = esp;
    int nc = 0;
    recomp_func_t fn = recomp_lookup_fast(target_va, &nc);
    if (__builtin_expect(fn != NULL, 1)) {
        fn();
    } else {
        g_esp = saved_esp;
        g_eax = 0u;
    }
}

static __forceinline void call_icall_stdcall3(uint32_t target_va, uint32_t a0, uint32_t a1, uint32_t a2)
{
    uint32_t saved_esp = g_esp;
    uint32_t esp = saved_esp - 16u;
    MEM32(esp + 12u) = a2;
    MEM32(esp + 8u)  = a1;
    MEM32(esp + 4u)  = a0;
    MEM32(esp)       = 0u;
    g_esp = esp;
    int nc = 0;
    recomp_func_t fn = recomp_lookup_fast(target_va, &nc);
    if (__builtin_expect(fn != NULL, 1)) {
        fn();
    } else {
        g_esp = saved_esp;
        g_eax = 0u;
    }
}

static __forceinline void call_icall_thiscall3(uint32_t target_va, uint32_t self,
                                               uint32_t a0, uint32_t a1, uint32_t a2)
{
    uint32_t saved_esp = g_esp;
    uint32_t esp = saved_esp - 16u;
    MEM32(esp + 12u) = a2;
    MEM32(esp + 8u)  = a1;
    MEM32(esp + 4u)  = a0;
    MEM32(esp)       = 0u;
    g_ecx = self;
    g_esp = esp;
    int nc = 0;
    recomp_func_t fn = recomp_lookup_fast(target_va, &nc);
    if (__builtin_expect(fn != NULL, 1)) {
        fn();
    } else {
        g_esp = saved_esp;
        g_eax = 0u;
    }
}

static __forceinline void call_icall_thiscall4(uint32_t target_va, uint32_t self,
                                               uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    uint32_t saved_esp = g_esp;
    uint32_t esp = saved_esp - 20u;
    MEM32(esp + 16u) = a3;
    MEM32(esp + 12u) = a2;
    MEM32(esp + 8u)  = a1;
    MEM32(esp + 4u)  = a0;
    MEM32(esp)       = 0u;
    g_ecx = self;
    g_esp = esp;
    int nc = 0;
    recomp_func_t fn = recomp_lookup_fast(target_va, &nc);
    if (__builtin_expect(fn != NULL, 1)) {
        fn();
    } else {
        g_esp = saved_esp;
        g_eax = 0u;
    }
}

/* ============================================================================
 * 1. D3D Pushbuffer Flush / KickOff (sub_00416360, sub_004163C0, sub_00416470)
 *    Eliminates the 0x100410 write-combine flush spin loops and ensures strict
 *    AArch64 release/seq_cst ordering before publishing DMA_PUT to Core 1.
 * ============================================================================ */
FAST_HOT void sub_00416360(void)
{
    uint32_t d = MEM32(0x422D78u);
    uint32_t regs = MEM32(d + 0x1C28u);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    __atomic_fetch_and((volatile uint32_t *)XBOX_PTR(regs + 0x100410u), ~0x10000u, __ATOMIC_SEQ_CST);
    g_esp += 4u;
}

FAST_HOT void sub_004163C0(void)
{
    uint32_t dev = g_ecx;
    uint32_t flags = MEM32(dev + 8u);
    uint32_t put = (flags & 4u) ? MEM32(dev + 0x770u) : MEM32(dev);

    if (__builtin_expect((flags & 0x2000u) == 0u, 1)) {
        uint32_t d = MEM32(0x422D78u);
        uint32_t regs = MEM32(d + 0x1C28u);
        __atomic_fetch_and((volatile uint32_t *)XBOX_PTR(regs + 0x100410u), ~0x10000u, __ATOMIC_RELEASE);
        uint32_t user = MEM32(dev + 0x1C20u);
        __atomic_store_n((volatile uint32_t *)XBOX_PTR(user + 0x40u), (put & 0xFFFFFFFu), __ATOMIC_RELEASE);
        xbox_nv2a_kick_put();
        if (__builtin_expect(MEM32(0x4228D0u) != 0u, 0)) {
            do {
                call_cdecl0(sub_004126A0);
            } while (g_eax != 0u);
            MEM32(dev + 8u) |= 0x2000u;
        }
    } else {
        uint32_t p = MEM32(dev) & 0xFFFFFFFu;
        uint32_t user = 0x422880u;
        MEM32(dev + 0x1C20u) = user;
        __atomic_store_n((volatile uint32_t *)XBOX_PTR(user + 0x40u), p, __ATOMIC_RELEASE);
        __atomic_store_n((volatile uint32_t *)XBOX_PTR(user + 0x44u), p, __ATOMIC_RELEASE);
        uint32_t sem = MEM32(dev + 0x30u);
        __atomic_store_n((volatile uint32_t *)XBOX_PTR(sem), MEM32(dev + 0x2Cu) - 2u, __ATOMIC_RELEASE);
        MEM32(dev + 0x1DE4u) = MEM32(dev + 0x2478u);
    }
    g_esp += 4u;
}

FAST_HOT void sub_00416470(void)
{
    uint32_t dev = g_ecx;
    uint32_t flags = MEM32(dev + 8u);
    uint32_t put = (flags & 4u) ? MEM32(dev + 0x770u) : MEM32(dev);

    if (__builtin_expect((flags & 0x2000u) == 0u, 1)) {
        uint32_t d = MEM32(0x422D78u);
        uint32_t regs = MEM32(d + 0x1C28u);
        __atomic_fetch_and((volatile uint32_t *)XBOX_PTR(regs + 0x100410u), ~0x10000u, __ATOMIC_RELEASE);
        uint32_t user = MEM32(dev + 0x1C20u);
        __atomic_store_n((volatile uint32_t *)XBOX_PTR(user + 0x40u), (put & 0xFFFFFFFu), __ATOMIC_RELEASE);
        xbox_nv2a_kick_put();
        do {
            call_cdecl0(sub_004126A0);
        } while (g_eax != 0u);
    }
    g_esp += 4u;
}

/* ============================================================================
 * 2. MSVC _ftol2 (sub_002DAE60) -- 2.18% self, 5,466/f (also inlined at sites)
 *    + sub_0041A2C0 (1,931/f) + sub_000E8F30 (2,248/f)
 * ============================================================================ */
FAST_HOT void sub_002DAE60(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    int top = cpu->fp_top;
    double v = cpu->fp_stack[top];
    cpu->fp_top = (top + 1) & 7;
    uint64_t r = recomp_ftol2_u64(v);
    cpu->eax = (uint32_t)r;
    cpu->edx = (uint32_t)(r >> 32);
    cpu->esp += 4u;
}

FAST_HOT void sub_0041A2C0(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    float v = MEMF(esp + 4u);
    cpu->eax = (__builtin_expect(v >= -2147483648.0f && v < 2147483648.0f, 1))
        ? (uint32_t)(int32_t)v : 0x80000000u;
    cpu->esp = esp + 8u;
}

FAST_HOT void sub_000E8F30(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    uint32_t idx = MEM32(esp + 4u);
    uint32_t arr = MEM32(cpu->ecx + 8u);
    cpu->eax = MEM32(arr + idx * 4u);
    cpu->ecx = idx;
    cpu->esp = esp + 8u;
}

/* ============================================================================
 * 3. AArch64 NEON Matrix / Vector / Frustum / Euler / InvSqrt Math Suite
 *    sub_0008AB20 (1.25%), sub_0008B5D0 (0.59%), sub_0008B5F0 (1.14%),
 *    sub_001A2C70 (1.72%), sub_00086DE0 (0.61%), sub_0008AF80 (0.12%),
 *    sub_0008B080 (0.18%), sub_002D3040 (0.47%), sub_00418C70 (0.36%),
 *    sub_00418D00 (0.48%)  -->  ~6.9% of Core 0 self time!
 * ============================================================================ */
static __forceinline void neon_mat4_mul_ptr(float *dst, const float *a, const float *b)
{
#if defined(__aarch64__)
    float32x4_t a0 = *(const recomp_u_f32x4 *)(a + 0);
    float32x4_t a1 = *(const recomp_u_f32x4 *)(a + 4);
    float32x4_t a2 = *(const recomp_u_f32x4 *)(a + 8);
    float32x4_t a3 = *(const recomp_u_f32x4 *)(a + 12);

    float32x4_t b0 = *(const recomp_u_f32x4 *)(b + 0);
    float32x4_t b1 = *(const recomp_u_f32x4 *)(b + 4);
    float32x4_t b2 = *(const recomp_u_f32x4 *)(b + 8);
    float32x4_t b3 = *(const recomp_u_f32x4 *)(b + 12);

    float32x4_t r0 = vaddq_f32(
        vaddq_f32(vmulq_laneq_f32(a0, b0, 0), vmulq_laneq_f32(a1, b0, 1)),
        vaddq_f32(vmulq_laneq_f32(a2, b0, 2), vmulq_laneq_f32(a3, b0, 3)));
    float32x4_t r1 = vaddq_f32(
        vaddq_f32(vmulq_laneq_f32(a0, b1, 0), vmulq_laneq_f32(a1, b1, 1)),
        vaddq_f32(vmulq_laneq_f32(a2, b1, 2), vmulq_laneq_f32(a3, b1, 3)));
    float32x4_t r2 = vaddq_f32(
        vaddq_f32(vmulq_laneq_f32(a0, b2, 0), vmulq_laneq_f32(a1, b2, 1)),
        vaddq_f32(vmulq_laneq_f32(a2, b2, 2), vmulq_laneq_f32(a3, b2, 3)));
    float32x4_t r3 = vaddq_f32(
        vaddq_f32(vmulq_laneq_f32(a0, b3, 0), vmulq_laneq_f32(a1, b3, 1)),
        vaddq_f32(vmulq_laneq_f32(a2, b3, 2), vmulq_laneq_f32(a3, b3, 3)));

    *(recomp_u_f32x4 *)(dst + 0)  = r0;
    *(recomp_u_f32x4 *)(dst + 4)  = r1;
    *(recomp_u_f32x4 *)(dst + 8)  = r2;
    *(recomp_u_f32x4 *)(dst + 12) = r3;
#else
    float out[16];
    for (int i = 0; i < 4; i++) {
        float x = b[i*4+0], y = b[i*4+1], z = b[i*4+2], w = b[i*4+3];
        out[i*4+0] = x*a[0] + y*a[4] + z*a[8]  + w*a[12];
        out[i*4+1] = x*a[1] + y*a[5] + z*a[9]  + w*a[13];
        out[i*4+2] = x*a[2] + y*a[6] + z*a[10] + w*a[14];
        out[i*4+3] = x*a[3] + y*a[7] + z*a[11] + w*a[15];
    }
    memcpy(dst, out, 64);
#endif
}

static __forceinline void neon_vec4_xform_ptr(float *dst, const float *v, const float *m)
{
#if defined(__aarch64__)
    float32x4_t vv = *(const recomp_u_f32x4 *)v;
    float32x4_t m0 = *(const recomp_u_f32x4 *)(m + 0);
    float32x4_t m1 = *(const recomp_u_f32x4 *)(m + 4);
    float32x4_t m2 = *(const recomp_u_f32x4 *)(m + 8);
    float32x4_t m3 = *(const recomp_u_f32x4 *)(m + 12);
    float32x4_t r = vaddq_f32(
        vaddq_f32(vmulq_laneq_f32(m0, vv, 0), vmulq_laneq_f32(m1, vv, 1)),
        vaddq_f32(vmulq_laneq_f32(m2, vv, 2), vmulq_laneq_f32(m3, vv, 3)));
    *(recomp_u_f32x4 *)dst = r;
#else
    float x = v[0], y = v[1], z = v[2], w = v[3];
    float r0 = x*m[0] + y*m[4] + z*m[8]  + w*m[12];
    float r1 = x*m[1] + y*m[5] + z*m[9]  + w*m[13];
    float r2 = x*m[2] + y*m[6] + z*m[10] + w*m[14];
    float r3 = x*m[3] + y*m[7] + z*m[11] + w*m[15];
    dst[0] = r0; dst[1] = r1; dst[2] = r2; dst[3] = r3;
#endif
}

static __forceinline void mat4_transpose_inplace_ptr(uint32_t *m)
{
    uint32_t t;
    t = m[1];  m[1]  = m[4];  m[4]  = t;
    t = m[2];  m[2]  = m[8];  m[8]  = t;
    t = m[6];  m[6]  = m[9];  m[9]  = t;
    t = m[3];  m[3]  = m[12]; m[12] = t;
    t = m[7];  m[7]  = m[13]; m[13] = t;
    t = m[11]; m[11] = m[14]; m[14] = t;
}

FAST_HOT void sub_0008AB20(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    uint32_t dst = MEM32(esp + 4u);
    uint32_t a   = MEM32(esp + 8u);
    uint32_t b   = MEM32(esp + 12u);
    neon_mat4_mul_ptr((float *)XBOX_PTR(dst), (const float *)XBOX_PTR(a), (const float *)XBOX_PTR(b));
    cpu->esp = esp + 4u;
}

FAST_HOT void sub_0008B5D0(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    uint32_t dst = cpu->ecx;
    uint32_t a   = MEM32(esp + 4u);
    uint32_t b   = MEM32(esp + 8u);
    neon_mat4_mul_ptr((float *)XBOX_PTR(dst), (const float *)XBOX_PTR(a), (const float *)XBOX_PTR(b));
    cpu->eax = dst;
    cpu->esp = esp + 12u;
}

FAST_HOT void sub_0008B5F0(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    uint32_t dst = cpu->ecx;
    uint32_t v   = MEM32(esp + 4u);
    uint32_t m   = MEM32(esp + 8u);
    neon_vec4_xform_ptr((float *)XBOX_PTR(dst), (const float *)XBOX_PTR(v), (const float *)XBOX_PTR(m));
    cpu->eax = dst;
    cpu->esp = esp + 12u;
}

FAST_HOT void sub_001A2C70(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    uint32_t sph_va = MEM32(esp + 4u);
    uint32_t out_va = MEM32(esp + 8u);
    const float *sph = (const float *)XBOX_PTR(sph_va);
    float v[4] = { sph[0], sph[1], sph[2], MEMF(0x447C1Cu) };
    float rad = sph[3];
    float p0[4];
    neon_vec4_xform_ptr(p0, v, (const float *)XBOX_PTR(0x510E30u));
    MEMF(out_va) = p0[3];

    uint32_t res;
    if (p0[0] > rad || p0[1] > rad || p0[2] > rad) {
        res = 0u;
    } else {
        float p1[4];
        neon_vec4_xform_ptr(p1, v, (const float *)XBOX_PTR(0x510E70u));
        if (p1[0] > rad || p1[1] > rad || p1[2] > rad) {
            res = 0u;
        } else {
            float nrad = 0.0f - rad;
            if (p0[2] > nrad) {
                res = 3u;
            } else if (p0[0] > nrad || p0[1] > nrad ||
                       p1[0] > nrad || p1[1] > nrad || p1[2] > nrad) {
                res = 2u;
            } else {
                res = 1u;
            }
        }
    }
    cpu->eax = res;
    cpu->esp = esp + 12u;
}

FAST_HOT void sub_00086DE0(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    float *m = (float *)XBOX_PTR(cpu->ecx);
    const float *ang = (const float *)XBOX_PTR(MEM32(esp + 4u));
    float ax = ang[0], ay = ang[1], az = ang[2];
    float sx, cx, sy, cy, sz, cz;

    if (ax == 0.0f) { sx = 0.0f; cx = 1.0f; } else { cx = cosf(ax); sx = sinf(ax); }
    if (ay == 0.0f) { sy = 0.0f; cy = 1.0f; } else { cy = cosf(ay); sy = sinf(ay); }
    if (az == 0.0f) { sz = 0.0f; cz = 1.0f; } else { cz = cosf(az); sz = sinf(az); }

    float cz_sy = cz * sy;
    float sz_sy = sz * sy;
    m[0] = cz * cy;
    m[1] = sz * cy;
    m[2] = 0.0f - sy;
    m[3] = cz_sy * sx - sz * cx;
    m[4] = sz_sy * sx + cz * cx;
    m[5] = cy * sx;
    m[6] = cz_sy * cx + sz * sx;
    m[7] = sz_sy * cx - cz * sx;
    m[8] = cy * cx;
    cpu->esp = esp + 8u;
}

FAST_HOT void sub_0008AF80(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    memcpy((void *)XBOX_PTR(cpu->ecx), (const void *)XBOX_PTR(MEM32(esp + 4u)), 64);
    cpu->esp = esp + 8u;
}

FAST_HOT void sub_0008B080(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    mat4_transpose_inplace_ptr((uint32_t *)XBOX_PTR(cpu->ecx));
    cpu->esp += 4u;
}

FAST_HOT void sub_002D3040(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esi = MEM32(0x558BB4u);
    MEM8(0x55971Cu) = 0;
    neon_mat4_mul_ptr((float *)XBOX_PTR(0x559920u), (const float *)XBOX_PTR(0x559758u), (const float *)XBOX_PTR(0x5597D8u));
    neon_mat4_mul_ptr((float *)XBOX_PTR(0x559798u), (const float *)XBOX_PTR(esi + 4u),  (const float *)XBOX_PTR(0x559920u));
    neon_mat4_mul_ptr((float *)XBOX_PTR(0x5598A0u), (const float *)XBOX_PTR(esi + 0x44u), (const float *)XBOX_PTR(0x559798u));
    memcpy((void *)XBOX_PTR(0x5598E0u), (const void *)XBOX_PTR(0x559798u), 64);
    mat4_transpose_inplace_ptr((uint32_t *)XBOX_PTR(0x5598E0u));
    cpu->ecx = 0x5598E0u;
    cpu->esp += 4u;
}

static __forceinline double fast_inv_sqrt(float x)
{
    if (__builtin_expect(x > 0.0f, 1))
        return 1.0 / (double)sqrtf(x);
    uint32_t ix;
    memcpy(&ix, &x, 4);
    int32_t iy = (int32_t)(0xBE800000u - ix) >> 1;
    float y;
    memcpy(&y, &iy, 4);
    double d = (double)y * ((double)MEMF(0x4BE884u) - ((double)MEMF(0x4BE880u) * (double)x) * ((double)y * (double)y));
    y = (float)d;
    memcpy(&ix, &y, 4);
    ix &= 0x7FFFFFFFu;
    memcpy(&y, &ix, 4);
    return ((double)MEMF(0x448D90u) - (double)y * (double)y * (double)x) * (double)y * (double)MEMF(0x447C18u);
}

FAST_HOT void sub_00418C70(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    double r = fast_inv_sqrt(MEMF(esp + 4u));
    int top = (cpu->fp_top + 7) & 7;
    cpu->fp_top = top;
    cpu->fp_stack[top] = r;
    cpu->esp = esp + 8u;
}

FAST_HOT void sub_00418D00(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    float *v = (float *)XBOX_PTR(MEM32(esp + 4u));
    float x = v[0], y = v[1], z = v[2];
    float len2 = x * x + y * y + z * z;
    float inv = (float)fast_inv_sqrt(len2);
    v[0] = x * inv;
    v[1] = y * inv;
    v[2] = z * inv;
    cpu->esp = esp + 8u;
}

/* ============================================================================
 * 4. D3D8 Hot Submission Suite (recomp_0083.c / recomp_0084.c / recomp_0070.c)
 *    Native C helpers calling each other with register args (zero guest stack
 *    push/pop, zero TLS spills, zero RECOMP_PREEMPT, memcpy instead of MMX).
 * ============================================================================ */

static __forceinline uint32_t d3d_begin_push(uint32_t dwords)
{
    uint32_t dev = MEM32(0x422D78u);
    uint32_t p = MEM32(dev);
    uint32_t lim = MEM32(dev + 4u) + 0x200u;
    if (__builtin_expect(p + dwords * 4u < lim, 1))
        return p;
    uint32_t sz = MEM32(0x425734u);
    uint32_t half = sz >> 1;
    uint32_t need = dwords * 4u + 0x204u;
    uint32_t a = (need > half) ? need : half;
    uint32_t b = (need > sz)   ? need : sz;
    call_stdcall2(sub_00416710, a, b);
    return g_eax;
}

FAST_HOT void sub_00416860(void)
{
    uint32_t dwords = MEM32(g_esp + 4u);
    uint32_t p = d3d_begin_push(dwords);
    g_eax = p;
    g_esp += 8u;
}

static __forceinline uint32_t d3d_make_space(void)
{
    call_cdecl0(sub_00416850);
    return g_eax;
}

static __forceinline void d3d_push1(uint32_t method, uint32_t val)
{
    uint32_t p = MEM32(0x422D80u) + 8u;
    if (__builtin_expect(p >= MEM32(0x422D84u), 0)) {
        do {
            d3d_make_space();
            p = MEM32(0x422D80u) + 8u;
        } while (p >= MEM32(0x422D84u));
    }
    MEM32(0x422D80u) = p;
    MEM32(p - 8u) = method;
    MEM32(p - 4u) = val;
}

FAST_HOT void sub_00412D80(void)
{
    d3d_push1(g_ecx, g_edx);
    g_esp += 4u;
}

static __forceinline void d3d_set_render_state(uint32_t state, uint32_t val)
{
    if ((int32_t)state < 0x5C) {
        d3d_push1(MEM32(state * 4u + 0x447A98u), val);
        MEM32(state * 4u + 0x422AE0u) = val;
    } else if ((int32_t)state < 0x88) {
        MEM32(0x4228D8u) |= MEM32(state * 4u + 0x447878u);
        MEM32(state * 4u + 0x422AE0u) = val;
    } else {
        call_icall_stdcall1(MEM32(state * 4u + 0x420740u), val, 0x00412E02u);
    }
}

FAST_HOT void sub_00412DB0(void)
{
    uint32_t state = MEM32(g_esp + 4u);
    uint32_t val   = MEM32(g_esp + 8u);
    d3d_set_render_state(state, val);
    g_esp += 12u;
}

static __forceinline void d3d_set_tss(uint32_t stage, uint32_t type, uint32_t val)
{
    if (__builtin_expect((int32_t)type < 0xC, 1)) {
        MEM32(0x4228D8u) |= (1u << (stage & 31u));
        MEM32(((stage << 5) + type) * 4u + 0x4228E0u) = val;
    } else if (type == 0xCu) {
        MEM32(0x4228D8u) |= (val < 0x19u) ? 0x0800u : 0x480Fu;
        MEM32((stage << 7) + 0x422910u) = val;
    } else if ((int32_t)type < 0x16) {
        MEM32(0x4228D8u) |= MEM32(type * 4u + 0x447990u);
        MEM32(((stage << 5) + type) * 4u + 0x4228E0u) = val;
    } else if (type == 0x1Cu) {
        call_stdcall2(sub_004135F0, stage, val);
    } else if (type == 0x1Du) {
        call_stdcall2(sub_00413770, stage, val);
    } else if (type == 0x1Eu) {
        call_stdcall2(sub_004137B0, stage, val);
    } else if ((int32_t)type <= 0x1B) {
        call_stdcall3(sub_00413700, stage, type, val);
    }
}

FAST_HOT void sub_004137F0(void)
{
    uint32_t stage = MEM32(g_esp + 4u);
    uint32_t type  = MEM32(g_esp + 8u);
    uint32_t val   = MEM32(g_esp + 12u);
    d3d_set_tss(stage, type, val);
    g_esp += 16u;
}

static __forceinline void d3d_set_texture(uint32_t stage, uint32_t tex)
{
    uint32_t dev = MEM32(0x422D78u);
    uint32_t old_tex = MEM32(dev + stage * 4u + 0xF88u);
    if (old_tex) {
        uint32_t ref = MEM32(old_tex) + 0xFFF80000u;
        MEM32(old_tex + 8u) = MEM32(dev + 0x2Cu);
        MEM32(old_tex) = ref;
        if (__builtin_expect((ref & 0x78FFFFu) == 0u, 0))
            call_stdcall1(sub_004144B0, old_tex);
    }
    MEM32(dev + stage * 4u + 0xF88u) = tex;
    if (!tex) {
        uint32_t p = MEM32(dev);
        if (__builtin_expect(p >= MEM32(dev + 4u), 0))
            p = d3d_make_space();
        MEM32(p) = (stage << 6) + 0x41B0Cu;
        MEM32(p + 4u) = 0u;
        MEM32(dev) = p + 8u;
        MEM32(dev + stage * 4u + 0xCu) = 0x80000000u;
        MEM32(0x4228D8u) |= 0x4800u;
        return;
    }

    MEM32(tex) += 0x80000u;
    uint32_t p = MEM32(dev);
    if (__builtin_expect(p >= MEM32(dev + 4u), 0))
        p = d3d_make_space();
    MEM32(p)      = (stage + 0x206Cu) << 6;
    MEM32(p + 4u) = MEM32(tex + 4u);
    MEM32(p + 8u) = MEM32(tex + 0xCu);
    p += 0xCu;

    uint32_t sz = MEM32(tex + 0x10u);
    if (sz) {
        uint32_t w = (sz & 0xFFFu) + 1u;
        uint32_t h = ((sz >> 12) & 0xFFFu) + 1u;
        uint32_t d = ((uint32_t)MEM8(tex + 0x13u) + 1u) << 22;
        uint32_t st6 = stage << 6;
        MEM32(p)       = st6 + 0x41B10u;
        MEM32(p + 4u)  = d;
        MEM32(p + 8u)  = st6 + 0x41B1Cu;
        MEM32(p + 12u) = (w << 16) | h;
        p += 0x10u;
    }

    uint32_t fmt = MEM32(tex + 0xCu);
    uint32_t key = fmt & 0x20F4u;
    if (MEM32(dev + stage * 4u + 0xCu) != key) {
        if (key & 0x2000u) {
            uint32_t f8 = fmt & 0xFF00u;
            key &= 0xFFFFDFFFu;
            if (f8 >= 0x2A00u && f8 <= 0x3100u)
                key |= 0x40000000u;
        }
        MEM32(dev + stage * 4u + 0xCu) = key;
        MEM32(0x4228D8u) |= 0x4000u;
        if (!old_tex) {
            MEM32(p)      = (stage << 6) + 0x41B0Cu;
            MEM32(p + 4u) = MEM32(dev + stage * 4u + 0x774u);
            p += 8u;
            MEM32(0x4228D8u) |= 0x800u;
        }
    }
    MEM32(dev) = p;
}

FAST_HOT void sub_004123D0(void)
{
    uint32_t stage = MEM32(g_esp + 4u);
    uint32_t tex   = MEM32(g_esp + 8u);
    d3d_set_texture(stage, tex);
    g_esp += 12u;
}

static __forceinline void d3d_set_stream_source(uint32_t stream, uint32_t vb, uint32_t stride)
{
    uint32_t dev = MEM32(0x422D78u);
    if (vb) MEM32(vb) += 0x80000u;
    uint32_t off = stream * 12u;
    uint32_t old_vb = MEM32(off + 0x425230u);
    if (old_vb) {
        MEM32(old_vb + 8u) = MEM32(dev + 0x2Cu);
        uint32_t ref = MEM32(old_vb) + 0xFFF80000u;
        MEM32(old_vb) = ref;
        if (__builtin_expect((ref & 0x78FFFFu) == 0u, 0))
            call_stdcall1(sub_004144B0, old_vb);
    }
    uint32_t old_stride = MEM32(off + 0x425228u);
    MEM32(off + 0x425228u) = stride;
    MEM32(off + 0x425230u) = vb;
    MEM32(0x4228D8u) |= (stride != old_stride) ? 0x70u : 0x40u;
}

FAST_HOT void sub_00415130(void)
{
    uint32_t stream = MEM32(g_esp + 4u);
    uint32_t vb     = MEM32(g_esp + 8u);
    uint32_t stride = MEM32(g_esp + 12u);
    d3d_set_stream_source(stream, vb, stride);
    g_esp += 16u;
}

static __forceinline void d3d_set_vsc_cached(uint32_t reg, uint32_t ptr_va)
{
    uint32_t p = MEM32(0x422D80u) + 0x1Cu;
    if (__builtin_expect(p >= MEM32(0x422D84u), 0)) {
        do {
            d3d_make_space();
            p = MEM32(0x422D80u) + 0x1Cu;
        } while (p >= MEM32(0x422D84u));
    }
    MEM32(0x422D80u) = p;
    MEM32(p - 28u) = 0x41EA4u;
    MEM32(p - 24u) = reg;
    MEM32(p - 20u) = 0x100B80u;
    uint32_t cache = (reg << 4) + 0x421CC0u;
    const uint32_t *src = (const uint32_t *)XBOX_PTR(ptr_va);
    uint32_t *dst = (uint32_t *)XBOX_PTR(p - 16u);
    uint32_t *cdst = (uint32_t *)XBOX_PTR(cache);
    uint32_t v0 = src[0], v1 = src[1], v2 = src[2], v3 = src[3];
    dst[0] = v0; cdst[0] = v0;
    dst[1] = v1; cdst[1] = v1;
    dst[2] = v2; cdst[2] = v2;
    dst[3] = v3; cdst[3] = v3;
}

FAST_HOT void sub_00414EB0(void)
{
    d3d_set_vsc_cached(g_ecx, g_edx);
    g_esp += 4u;
}

FAST_HOT void sub_00414F10(void)
{
    uint32_t reg = g_ecx, ptr_va = g_edx;
    uint32_t p = MEM32(0x422D80u) + 0x1Cu;
    if (__builtin_expect(p >= MEM32(0x422D84u), 0)) {
        do {
            d3d_make_space();
            p = MEM32(0x422D80u) + 0x1Cu;
        } while (p >= MEM32(0x422D84u));
    }
    MEM32(0x422D80u) = p;
    MEM32(p - 28u) = 0x41EA4u;
    MEM32(p - 24u) = reg;
    MEM32(p - 20u) = 0x100B80u;
    memcpy((void *)XBOX_PTR(p - 16u), (const void *)XBOX_PTR(ptr_va), 16);
    g_esp += 4u;
}

FAST_HOT void sub_00415010(void)
{
    uint32_t reg = g_ecx;
    uint32_t src_va = g_edx;
    uint32_t count = MEM32(g_esp + 4u); /* dwords */
    uint32_t p = MEM32(0x422D80u);
    if (__builtin_expect(p >= MEM32(0x422D84u), 0))
        p = d3d_make_space();
    MEM32(p) = 0x41EA4u;
    MEM32(p + 4u) = reg;
    p += 8u;
    while (count >= 16u) {
        MEM32(p) = 0x400B80u;
        memcpy((void *)XBOX_PTR(p + 4u), (const void *)XBOX_PTR(src_va), 64);
        p += 0x44u;
        count -= 16u;
        if (count == 0u) break;
        src_va += 64u;
        if (count >= 16u && p >= MEM32(0x422D84u)) {
            MEM32(0x422D80u) = p;
            p = d3d_make_space();
        }
    }
    if (count > 0u) {
        MEM32(p) = (count << 18) | 0xB80u;
        memcpy((void *)XBOX_PTR(p + 4u), (const void *)XBOX_PTR(src_va), count * 4u);
        p += 4u + count * 4u;
    }
    MEM32(0x422D80u) = p;
    g_esp += 8u;
}

FAST_HOT void sub_00413240(void)
{
    uint32_t col = MEM32(g_esp + 4u);
    uint32_t dev = MEM32(0x422D78u);
    if (MEM32(dev + 0x784u) == 0u) {
        uint32_t p = MEM32(dev);
        if (__builtin_expect(p >= MEM32(dev + 4u), 0))
            p = d3d_make_space();
        MEM32(p) = 0x400A60u;
        uint32_t *dst = (uint32_t *)XBOX_PTR(p + 4u);
        for (int i = 0; i < 16; i++) dst[i] = col;
        MEM32(dev) = p + 68u;
    }
    MEM32(0x422D30u) = col;
    g_esp += 8u;
}

static __forceinline void d3d_write_mat4_transposed(uint32_t pb_va, uint32_t hdr, const uint32_t *s)
{
    uint32_t *dst = (uint32_t *)XBOX_PTR(pb_va);
    dst[0]  = hdr;
    dst[1]  = s[0];  dst[2]  = s[4];  dst[3]  = s[8];  dst[4]  = s[12];
    dst[5]  = s[1];  dst[6]  = s[5];  dst[7]  = s[9];  dst[8]  = s[13];
    dst[9]  = s[2];  dst[10] = s[6];  dst[11] = s[10]; dst[12] = s[14];
    dst[13] = s[3];  dst[14] = s[7];  dst[15] = s[11]; dst[16] = s[15];
}

FAST_HOT void sub_00416020(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    d3d_write_mat4_transposed(MEM32(esp + 4u), MEM32(esp + 8u),
                              (const uint32_t *)XBOX_PTR(MEM32(esp + 12u)));
    cpu->esp = esp + 16u;
}

static __forceinline uint32_t d3d_comb_input(uint32_t ecx, uint32_t edx, uint32_t edi)
{
    uint32_t esi;
    switch (edi & 0xFu) {
    case 0: esi = 4u; break;
    case 1: esi = (edx & 0x10u) ? 4u : 0xCu; break;
    case 2: {
        uint32_t s = edx & 3u;
        esi = MEM32(0x423D08u + s * 4u) ? (s + 8u) : 0xFFFFFFFFu;
        break;
    }
    case 3: esi = 1u; break;
    case 4: MEM32(0x422D88u) |= 0x40u; esi = 5u; break;
    case 5: esi = 0xDu; break;
    default: esi = 4u; break;
    }
    uint32_t a = (((ecx | edx | edi) >> 1) & 0x10u)
               | (((ecx ^ edi) & 0x10u) << 1)
               | (ecx & 0x40u)
               | esi;
    uint32_t sh = (ecx >> 13) & 0x78u;
    return a << (sh & 31u);
}

FAST_HOT void sub_004201E0(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    cpu->eax = d3d_comb_input(cpu->ecx, cpu->edx, cpu->edi);
    cpu->esp += 4u;
}

/* Forward declarations for Wave-2 D3D helpers called directly from Wave-1 */
static uint32_t d3d_lazy_set_combiners(uint32_t dev, uint32_t flags_arg);
static void     d3d_lazy_set_tex_state(uint32_t dev, uint32_t mask);
static void     d3d_lazy_set_transforms(uint32_t dev, uint32_t arg1);
static uint32_t d3d_update_viewport_fog(uint32_t dev, uint32_t pb);
static void     d3d_set_vertex_shader(uint32_t vs_handle);

static __forceinline void d3d_common_set_render_state(void)
{
    uint32_t flags = MEM32(0x4228D8u);
    uint32_t dev   = MEM32(0x422D78u);
    if (flags & 0x0100u) call_stdcall1(sub_0041C730, dev);
    if (flags & 0x0800u) flags = d3d_lazy_set_combiners(dev, flags);
    if (flags & 0x4000u) call_stdcall1(sub_0041C8A0, dev);
    if (flags & 0x000Fu) d3d_lazy_set_tex_state(dev, flags);
    if (flags & 0x2000u) call_stdcall1(sub_0041CE10, dev);
    if (flags & 0x0400u) call_stdcall1(sub_0041CFF0, dev);
    if (flags & 0xFF1000u) call_stdcall2(sub_0041D7A0, dev, flags);
    if (flags & 0x0200u) d3d_lazy_set_transforms(dev, flags);
    MEM32(0x4228D8u) = flags & 0xC0000070u;
}

FAST_HOT void sub_0041DCF0(void)
{
    d3d_common_set_render_state();
    g_esp += 4u;
}

static __forceinline void d3d_lazy_set_state_vb(uint32_t dev, uint32_t base_vtx)
{
    uint32_t flags = MEM32(0x4228D8u);
    MEM32(0x4228D8u) = flags & 0xFFFFFFAFu;
    if (flags & 0x3FFFFF8Fu)
        d3d_common_set_render_state();
    if (__builtin_expect((flags & 0x40000000u) != 0u, 0))
        return;
    if ((flags & 0x40u) == 0u && MEM32(dev + 0x20u) == base_vtx)
        return;

    uint32_t vs = MEM32(dev + 0x794u);
    MEM32(dev + 0x20u) = base_vtx;
    uint32_t map_va = 0x4BE7F4u + (MEM32(vs + 4u) & 0x10u);
    const uint8_t *slot_map = (const uint8_t *)XBOX_PTR(map_va);
    uint32_t p = MEM32(dev);
    if (__builtin_expect(p >= MEM32(dev + 4u), 0))
        p = d3d_make_space();

    if (flags & 0x10u) {
        MEM32(p) = 0x401760u;
        p += 4u;
        for (uint32_t i = 0; i < 16u; i++) {
            uint32_t aoff = ((uint32_t)slot_map[i]) << 4;
            uint32_t attr = vs + aoff;
            uint32_t fmt_val = MEM32(attr + 0x1Cu);
            uint32_t st_idx  = MEM32(attr + 0x14u);
            uint32_t stride  = MEM32(st_idx * 12u + 0x425228u);
            MEM32(p) = (stride << 8) + fmt_val;
            p += 4u;
        }
    }

    if (base_vtx == 0u) {
        for (uint32_t i = 0; i < 16u; i++) {
            uint32_t attr = vs + (((uint32_t)slot_map[i]) << 4);
            if (MEM32(attr + 0x1Cu) == 2u) continue;
            uint32_t st_va = MEM32(attr + 0x14u) * 12u + 0x425228u;
            uint32_t vb = MEM32(st_va + 8u);
            if (!vb) continue;
            uint32_t addr = MEM32(vb + 4u) + MEM32(attr + 0x18u) + MEM32(st_va + 4u);
            MEM32(p)      = 0x41720u + i * 4u;
            MEM32(p + 4u) = addr;
            p += 8u;
        }
    } else {
        for (uint32_t i = 0; i < 16u; i++) {
            uint32_t attr = vs + (((uint32_t)slot_map[i]) << 4);
            if (MEM32(attr + 0x1Cu) == 2u) continue;
            uint32_t st_va = MEM32(attr + 0x14u) * 12u + 0x425228u;
            uint32_t vb = MEM32(st_va + 8u);
            if (!vb) continue;
            uint32_t stride = MEM32(st_va);
            uint32_t addr = (uint32_t)((int32_t)stride * (int32_t)base_vtx)
                          + MEM32(vb + 4u) + MEM32(attr + 0x18u) + MEM32(st_va + 4u);
            MEM32(p)      = 0x41720u + i * 4u;
            MEM32(p + 4u) = addr;
            p += 8u;
        }
    }
    MEM32(dev) = p;
}

FAST_HOT void sub_0041DD70(void)
{
    uint32_t dev = g_ecx;
    uint32_t base_vtx = MEM32(g_esp + 4u);
    d3d_lazy_set_state_vb(dev, base_vtx);
    g_esp += 8u;
}

static __forceinline void d3d_draw_indexed_vertices(uint32_t prim_type, uint32_t count, uint32_t idx_va)
{
    uint32_t dev = MEM32(0x422D78u);
    d3d_lazy_set_state_vb(dev, MEM32(dev + 0x1Cu));
    MEM32(dev + 8u) |= 0x800u;
    uint32_t p = d3d_begin_push(0x209u);
    MEM32(p)      = 0x417FCu;
    MEM32(p + 4u) = prim_type;
    p += 8u;

    uint32_t rem = count;
    while (rem >= 0x3FEu) {
        const uint32_t dwords = 0x1FFu;
        MEM32(p) = 0x40001800u | (dwords << 18);
        memcpy((void *)XBOX_PTR(p + 4u), (const void *)XBOX_PTR(idx_va), dwords * 4u);
        idx_va += dwords * 4u;
        rem    -= dwords * 2u;
        p      += dwords * 4u + 4u;
        MEM32(dev) = p;
        p = d3d_begin_push(0x204u);
    }
    if (rem >= 2u) {
        uint32_t dwords = rem >> 1;
        MEM32(p) = 0x40001800u | (dwords << 18);
        memcpy((void *)XBOX_PTR(p + 4u), (const void *)XBOX_PTR(idx_va), dwords * 4u);
        idx_va += dwords * 4u;
        p      += dwords * 4u + 4u;
    }
    if (rem & 1u) {
        MEM32(p)      = 0x41808u;
        MEM32(p + 4u) = (uint32_t)MEM16(idx_va);
        p += 8u;
    }

    MEM32(p)      = 0x417FCu;
    MEM32(p + 4u) = 0u;
    p += 8u;
    uint32_t flags = MEM32(dev + 8u);
    MEM32(dev) = p;
    MEM32(dev + 8u) = flags & 0xFFFFE7FFu;
    if (__builtin_expect((flags & 0x1000u) != 0u, 0))
        call_stdcall1(sub_004164E0, 1u);
}

FAST_HOT void sub_00417820(void)
{
    uint32_t prim_type = MEM32(g_esp + 4u);
    uint32_t count     = MEM32(g_esp + 8u);
    uint32_t idx_va    = MEM32(g_esp + 12u);
    d3d_draw_indexed_vertices(prim_type, count, idx_va);
    g_esp += 16u;
}

FAST_HOT void sub_000E74A0(void)
{
    uint32_t mesh = g_ecx;
    uint32_t ib_obj = MEM32(g_esp + 4u);
    uint32_t n = (uint32_t)MEM16(mesh + 0x14u);
    if (n > 0u) {
        uint32_t ib_base = MEM32(ib_obj + 0x1Cu);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t entry = MEM32(mesh) + i * 8u;
            uint32_t first = (uint32_t)MEM16(entry);
            uint32_t cnt   = (uint32_t)MEM16(entry + 2u);
            d3d_draw_indexed_vertices(6u, cnt, ib_base + first * 2u);
            n = (uint32_t)MEM16(mesh + 0x14u);
        }
    }
    g_esp += 8u;
}

FAST_HOT void sub_000DCF10(void)
{
    uint32_t obj = g_ecx;
    uint32_t idx = MEM32(g_esp + 4u);
    uint32_t mesh = MEM32(obj + 0x10u) + idx * 24u;
    uint32_t n = (uint32_t)MEM16(mesh + 0x14u);
    if (n > 0u) {
        uint32_t ib_base = MEM32(obj + 0x1Cu);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t entry = MEM32(mesh) + i * 8u;
            uint32_t first = (uint32_t)MEM16(entry);
            uint32_t cnt   = (uint32_t)MEM16(entry + 2u);
            d3d_draw_indexed_vertices(6u, cnt, ib_base + first * 2u);
            n = (uint32_t)MEM16(mesh + 0x14u);
        }
    }
    g_esp += 8u;
}

static void d3d_apply_state_block(uint32_t sb)
{
    uint32_t cur = sb + 0x3Cu;
    uint32_t n;

    n = MEM32(sb);
    for (uint32_t i = 0; i < n; i++, cur += 8u)
        d3d_set_texture(MEM32(cur), MEM32(cur + 4u));

    if (MEM32(sb + 4u))  { call_stdcall1(sub_00415B00, MEM32(cur)); cur += 4u; }
    if (MEM32(sb + 8u))  { d3d_set_vertex_shader(MEM32(cur)); cur += 4u; }
    if (MEM32(sb + 0xCu)){ call_stdcall2(sub_00412610, MEM32(cur + 4u), MEM32(cur)); cur += 8u; }

    n = MEM32(sb + 0x10u);
    for (uint32_t i = 0; i < n; i++, cur += 12u)
        d3d_set_stream_source(MEM32(cur), MEM32(cur + 8u), MEM32(cur + 4u));

    n = MEM32(sb + 0x14u);
    for (uint32_t i = 0; i < n; i++, cur += 0x14u)
        call_stdcall3(sub_00415D00, MEM32(cur), cur + 4u, 1u);

    n = MEM32(sb + 0x18u);
    for (uint32_t i = 0; i < n; i++, cur += 0x14u)
        d3d_set_vsc_cached(MEM32(cur), cur + 4u);

    n = MEM32(sb + 0x1Cu);
    for (uint32_t i = 0; i < n; i++, cur += 8u) {
        uint32_t rs  = MEM32(cur);
        uint32_t val = MEM32(cur + 4u);
        if (MEM32(rs * 4u + 0x422AE0u) != val)
            d3d_set_render_state(rs, val);
    }

    n = MEM32(sb + 0x20u);
    for (uint32_t i = 0; i < n; i++, cur += 12u) {
        uint32_t st   = MEM32(cur);
        uint32_t type = MEM32(cur + 4u);
        uint32_t val  = MEM32(cur + 8u);
        if (MEM32(((st << 5) + type) * 4u + 0x4228E0u) != val)
            d3d_set_tss(st, type, val);
    }

    n = MEM32(sb + 0x24u);
    for (uint32_t i = 0; i < n; i++, cur += 0x44u)
        call_stdcall2(sub_00411350, MEM32(cur), cur + 4u);

    if (MEM32(sb + 0x28u)) { call_stdcall1(sub_00411D80, cur); cur += 0x18u; }
    if (MEM32(sb + 0x2Cu)) { call_stdcall1(sub_00411470, cur); cur += 0x44u; }
    if (MEM32(sb + 0x30u)) { call_stdcall1(sub_004114A0, cur); cur += 0x44u; }

    n = MEM32(sb + 0x34u);
    for (uint32_t i = 0; i < n; i++, cur += 0x6Cu)
        call_stdcall2(sub_00411FB0, MEM32(cur), cur + 4u);

    n = MEM32(sb + 0x38u);
    for (uint32_t i = 0; i < n; i++, cur += 8u)
        call_stdcall2(sub_00412270, MEM32(cur), MEM32(cur + 4u));
}

FAST_HOT void sub_00416DFF(void)
{
    uint32_t sb = MEM32(g_esp + 4u);
    d3d_apply_state_block(sb);
    g_esp += 8u;
}

/* ============================================================================
 * 5. D3DXEffect_SetTexture + Param Search + Resource AddRef/Release
 *    sub_0037D396 (0.78%), sub_0037C901 (0.44%), sub_004145D0 (0.35%),
 *    sub_00414610 (0.32%) --> 1.89% of Core 0!
 * ============================================================================ */
static uint32_t d3d_res_addref(uint32_t res)
{
    uint32_t c = MEM32(res);
    if ((c & 0xFFFFu) == 0u && (c & 0x70000u) == 0x50000u) {
        uint32_t parent = MEM32(res + 0x14u);
        if (parent) d3d_res_addref(parent);
    }
    uint32_t nc = MEM32(res) + 1u;
    MEM32(res) = nc;
    return nc & 0xFFFFu;
}

static uint32_t d3d_res_release(uint32_t res)
{
    uint32_t c = MEM32(res);
    if ((c & 0xFFFFu) == 1u) {
        if ((c & 0x70000u) == 0x50000u) {
            uint32_t parent = MEM32(res + 0x14u);
            if (parent) d3d_res_release(parent);
        }
        c = MEM32(res);
        if ((c & 0x780000u) == 0u) {
            call_stdcall1(sub_004144B0, res);
            return 0u;
        }
    }
    c--;
    MEM32(res) = c;
    return c & 0xFFFFu;
}

static __forceinline uint32_t d3dx_find_param(uint32_t eff, uint32_t want_type, uint32_t key)
{
    uint32_t n = MEM32(eff + 0x14u);
    if (n == 0u) return 0u;
    uint32_t base = MEM32(eff + 0x20u);
    const uint32_t *p = (const uint32_t *)XBOX_PTR(base);
    for (uint32_t i = 0; i < n; i++, p += 3) {
        if (p[0] == key)
            return (p[1] == want_type) ? (base + i * 12u) : 0u;
    }
    return 0u;
}

FAST_HOT void sub_004145D0(void)
{
    uint32_t res = MEM32(g_esp + 4u);
    g_eax = d3d_res_addref(res);
    g_esp += 8u;
}

FAST_HOT void sub_00414610(void)
{
    uint32_t res = MEM32(g_esp + 4u);
    g_eax = d3d_res_release(res);
    g_esp += 8u;
}

FAST_HOT void sub_0037C901(void)
{
    uint32_t eff  = g_ecx;
    uint32_t type = MEM32(g_esp + 4u);
    uint32_t key  = MEM32(g_esp + 8u);
    g_eax = d3dx_find_param(eff, type, key);
    g_esp += 12u;
}

FAST_HOT void sub_0037D396(void)
{
    uint32_t eff = MEM32(g_esp + 4u);
    uint32_t key = MEM32(g_esp + 8u);
    uint32_t tex = MEM32(g_esp + 12u);
    uint32_t param = d3dx_find_param(eff, 4u, key);
    if (!param) {
        g_eax = 0x8876086Cu;
    } else {
        if (tex) d3d_res_addref(tex);
        uint32_t old = MEM32(param + 8u);
        if (old) d3d_res_release(old);
        MEM32(param + 8u) = tex;
        g_eax = 0u;
    }
    g_esp += 16u;
}

/* ============================================================================
 * 6. WMA Bitstream Reader (sub_0042B3CC) -- 0.62% self, 1,870/f
 * ============================================================================ */
FAST_HOT void sub_0042B3CC(void)
{
    uint32_t ctx   = MEM32(g_esp + 4u);
    uint32_t nbits = MEM32(g_esp + 8u);
    uint32_t avail = MEM32(ctx + 0x24u);
    uint32_t ret   = 0u;

    if (avail <= 0x18u) {
        int32_t  rem = (int32_t)MEM32(ctx + 0x1Cu);
        uint32_t buf = MEM32(ctx + 0x18u);
        uint32_t acc = MEM32(ctx + 0x20u);
        while (rem > 0 && avail <= 0x18u) {
            acc = (acc << 8) | (uint32_t)MEM8(buf);
            buf++;
            rem--;
            avail += 8u;
        }
        MEM32(ctx + 0x20u) = acc;
        MEM32(ctx + 0x18u) = buf;
        MEM32(ctx + 0x1Cu) = (uint32_t)rem;
        MEM32(ctx + 0x24u) = avail;

        if (avail <= 0x18u && rem <= 0) {
            uint32_t tmp_slot = g_esp - 4u;
            MEM32(tmp_slot) = ctx;
            g_esp = tmp_slot;
            call_stdcall2(sub_0042B06D, ctx, tmp_slot);
            g_esp += 4u;
            ret = g_eax;
            if ((int32_t)ret < 0) {
                g_eax = ret;
                g_esp += 12u;
                return;
            }
            avail = MEM32(ctx + 0x24u);
        }
    }

    if (nbits > avail) {
        ret = 0x80040004u;
    } else {
        MEM32(ctx + 0x24u) = avail - nbits;
    }
    g_eax = ret;
    g_esp += 12u;
}

/* ============================================================================
 * 7. Wave-2 Native C / AArch64 NEON Overrides (+16 functions, ~12.5% self!)
 *    sub_00418AA0, sub_0041DAF0, sub_00420280, sub_0041CC20, sub_00413950,
 *    sub_00415530, sub_001A2F40, sub_0019A460, sub_0019FCE0, sub_0037F975,
 *    sub_000E4F30, sub_0004F4F0, sub_0004FB50, sub_000DD480, sub_000DD550,
 *    sub_000E9360
 * ============================================================================ */

/* 7.1 D3D Mat4x4 Multiply (sub_00418AA0 -- 1.24M calls: dst = a * b)
 * Note: neon_mat4_mul_ptr(dst, lhs_rows, rhs_mat) computes rhs_mat * lhs_rows,
 * so dst = a * b passes (b, a). */
FAST_HOT void sub_00418AA0(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    float tmp[16];
    const float *a = (const float *)XBOX_PTR(MEM32(esp + 8u));
    const float *b = (const float *)XBOX_PTR(MEM32(esp + 12u));
    neon_mat4_mul_ptr(tmp, b, a);
    memcpy((void *)XBOX_PTR(MEM32(esp + 4u)), tmp, 64);
    cpu->esp = esp + 16u;
}

/* 7.2 D3D::LazySetCombiners (sub_00420280 -- 1.70% self, inlines 29 calls to 4201E0) */
FAST_HOT static uint32_t d3d_lazy_set_combiners(uint32_t dev, uint32_t flags_arg)
{
    if (MEM32(dev + 0x784u) != 0u)
        return flags_arg;

    uint32_t saved_dev_flags = MEM32(dev + 8u);
    MEM32(dev + 8u) = saved_dev_flags & 0xFFFEFFBFu;

    uint32_t start_stage = MEM32(0x422CB8u) ? 3u : 0u;
    uint32_t cur_stage = start_stage;
    uint32_t ebx = start_stage | 0x10u;
    uint32_t stage_ptr = (start_stage << 7) + 0x4228E0u;
    uint32_t op = MEM32(stage_ptr + 0x30u);

    uint32_t buf[36];
    buf[0]  = 0x200AC0u;
    buf[9]  = 0x201E40u;
    buf[18] = 0x200260u;
    buf[27] = 0x200AA0u;
    uint32_t k = 0u;

    for (;;) {
        uint32_t arg0 = MEM32(stage_ptr + 0x34u);
        uint32_t arg1 = MEM32(stage_ptr + 0x38u);
        uint32_t arg2 = MEM32(stage_ptr + 0x3Cu);
        uint32_t base_out = (MEM32(stage_ptr + 0x50u) == 5u) ? 0xD00u : 0xC00u;

        for (;;) {
            uint32_t out_word = base_out;
            uint32_t eax = 0u;
            uint32_t esi;

            switch (op) {
            case 1u: /* 0x42033E: D3DTOP_DISABLE */
                if (ebx & 0x10u) {
                    uint32_t c = ebx & 0x20u;
                    eax = (c << 23) | 0x04200000u;
                    if (c == 0u) {
                        buf[1u + k]  = eax;
                        buf[10u + k] = base_out;
                        buf[19u + k] = eax | 0x10000000u;
                        buf[28u + k] = base_out;
                        k++;
                        goto done_stages;
                    }
                } else {
                    out_word = 0u;
                    eax = 0u;
                }
                break;

            case 2u: /* 0x420388: SELECTARG1 */
                eax = d3d_comb_input(0x30000u, ebx, arg1) | 0x200000u;
                break;

            case 3u: /* 0x4203A0: SELECTARG2 */
                eax = d3d_comb_input(0u, ebx, arg2) | 0x2000u;
                break;

            case 6u: /* 0x4203B5: MODULATE4X */
                out_word = base_out | 0x20000u;
                goto op_modulate;
            case 5u: /* 0x4203BE: MODULATE2X */
                out_word = base_out | 0x10000u;
                /* fallthrough */
            case 4u: /* 0x4203C9: MODULATE */
            op_modulate:
                esi = d3d_comb_input(0x30000u, ebx, arg1);
                eax = esi | d3d_comb_input(0x20000u, ebx, arg2);
                break;

            case 9u: /* 0x4203E3: ADDSIGNED2X */
                out_word = base_out | 0x18000u;
                goto op_add;
            case 8u: /* 0x4203EE: ADDSIGNED */
                out_word = base_out | 0x8000u;
                /* fallthrough */
            case 7u: /* 0x4203F6: ADD */
            op_add:
                esi = d3d_comb_input(0x30000u, ebx, arg1) | 0x202000u;
                eax = esi | d3d_comb_input(0u, ebx, arg2);
                break;

            case 10u: /* 0x420411: SUBTRACT */
                esi = d3d_comb_input(0x30000u, ebx, arg1) | 0x204000u;
                eax = esi | d3d_comb_input(0u, ebx, arg2);
                break;

            case 11u: /* 0x42042C: ADDSMOOTH */
                esi = d3d_comb_input(0x30000u, ebx, arg1) | 0x200000u;
                esi |= d3d_comb_input(0x10010u, ebx, arg1);
                eax = esi | d3d_comb_input(0u, ebx, arg2);
                break;

            case 12u: case 13u: case 14u: case 15u: { /* 0x420458 */
                uint32_t t = op - 12u;
                esi = d3d_comb_input(0x30000u, ebx, arg1);
                esi |= d3d_comb_input(0x20020u, ebx, t);
                esi |= d3d_comb_input(0x10030u, ebx, t);
                eax = esi | d3d_comb_input(0u, ebx, arg2);
                break;
            }

            case 16u: /* 0x420489 */
                esi = d3d_comb_input(0x30000u, ebx, arg1) | 0x200000u;
                esi |= d3d_comb_input(0x10030u, ebx, 2u);
                eax = esi | d3d_comb_input(0u, ebx, arg2);
                break;

            case 17u: /* 0x4204AE */
                esi = d3d_comb_input(0x30000u, ebx, arg1);
                if (ebx & 0x10u)
                    eax = esi | d3d_comb_input(0x20000u, ebx, 2u);
                else
                    eax = esi | 0x200000u;
                break;

            case 18u: /* 0x4204EA */
                esi = d3d_comb_input(0x30000u, ebx, arg1) | 0x200000u;
                esi |= d3d_comb_input(0x10020u, ebx, arg1);
                eax = esi | d3d_comb_input(0u, ebx, arg2);
                break;

            case 19u: /* 0x420516 */
                esi = d3d_comb_input(0x30000u, ebx, arg1);
                esi |= d3d_comb_input(0x20000u, ebx, arg2);
                eax = esi | d3d_comb_input(0x10020u, ebx, arg1) | 0x20u;
                break;

            case 20u: /* 0x42051D */
                esi = d3d_comb_input(0x30000u, ebx, arg1) | 0x200000u;
                esi |= d3d_comb_input(0x10030u, ebx, arg1);
                eax = esi | d3d_comb_input(0u, ebx, arg2);
                break;

            case 21u: /* 0x420549 */
                esi = d3d_comb_input(0x30010u, ebx, arg1);
                esi |= d3d_comb_input(0x20000u, ebx, arg2);
                eax = esi | d3d_comb_input(0x10020u, ebx, arg1) | 0x20u;
                break;

            case 22u: /* 0x4205B5: DOTPRODUCT3 */
                esi = d3d_comb_input(0x30040u, ebx, arg1);
                eax = esi | d3d_comb_input(0x20040u, ebx, arg2);
                out_word = (base_out | 0x820000u) >> 4;
                buf[19u + k] = 0u;
                buf[28u + k] = 0u;
                ebx |= 0x80u;
                break;

            case 23u: /* 0x4205FA: MULTIPLYADD */
                esi = d3d_comb_input(0x30000u, ebx, arg0) | 0x200000u;
                esi |= d3d_comb_input(0x10000u, ebx, arg1);
                eax = esi | d3d_comb_input(0u, ebx, arg2);
                break;

            case 24u: /* 0x420623: LERP */
                esi = d3d_comb_input(0x30000u, ebx, arg0);
                esi |= d3d_comb_input(0x20000u, ebx, arg1);
                esi |= d3d_comb_input(0x10010u, ebx, arg0);
                eax = esi | d3d_comb_input(0u, ebx, arg2);
                break;

            case 25u: case 26u: /* 0x420587 */
                eax = d3d_comb_input(0x30000u, ebx, 1u) | 0x200000u;
                MEM32(dev + 8u) |= 0x10000u;
                break;

            default:
                break;
            }

            if ((eax & 0xFF000000u) == 0xFF000000u) {
                eax = ((((~ebx) & 0x10u) | (ebx & 0x20u)) << 23) | 0x04200000u;
            }

            if ((ebx & 0x48u) == 0u) {
                buf[1u + k]  = eax;
                buf[10u + k] = out_word;
            } else {
                buf[19u + k] = eax;
                buf[28u + k] = out_word;
            }

            if ((ebx & 0x80u) != 0u)
                break;

            /* Alpha pass for this stage */
            op   = MEM32(stage_ptr + 0x40u);
            arg0 = MEM32(stage_ptr + 0x44u);
            arg1 = MEM32(stage_ptr + 0x48u);
            arg2 = MEM32(stage_ptr + 0x4Cu);
            ebx |= 0xE8u;
        }

        k++;
        cur_stage++;
        stage_ptr += 0x80u;
        if (cur_stage == 4u)
            break;
        op = MEM32(stage_ptr + 0x30u);
        ebx = cur_stage;
        if (op == 1u)
            break;
    }

done_stages:
    for (uint32_t j = k; j < 8u; j++) {
        buf[1u + j]  = 0u;
        buf[10u + j] = 0u;
        buf[19u + j] = 0u;
        buf[28u + j] = 0u;
    }

    uint32_t pb = MEM32(dev);
    if (__builtin_expect(pb >= MEM32(dev + 4u), 0))
        pb = d3d_make_space();
    MEM32(pb)      = 0x41E60u;
    MEM32(pb + 4u) = k;
    memcpy((void *)XBOX_PTR(pb + 8u), buf, sizeof(buf));
    pb += 0x98u;

    uint32_t cur_flags = MEM32(dev + 8u);
    if (((cur_flags ^ saved_dev_flags) & 0x40u) != 0u && MEM32(0x422C7Cu) == 0u) {
        MEM32(pb)      = 0x403B8u;
        MEM32(pb + 4u) = (cur_flags >> 6) & 1u;
        pb += 8u;
    }

    MEM32(dev) = pb;
    if ((cur_flags | saved_dev_flags) & 0x10000u)
        flags_arg |= 0x400Fu;
    return flags_arg;
}

FAST_HOT void sub_00420280(void)
{
    uint32_t dev   = MEM32(g_esp + 4u);
    uint32_t flags = MEM32(g_esp + 8u);
    g_eax = d3d_lazy_set_combiners(dev, flags);
    g_esp += 12u;
}

/* 7.3 D3D::LazySetTextureState (sub_0041CC20 -- 0.98% self, 450/f) */
FAST_HOT static void d3d_lazy_set_tex_state(uint32_t dev, uint32_t mask)
{
    uint32_t stage_ptr = dev + 0x774u;
    uint32_t cmd_base  = 0x41B14u;
    uint32_t tss       = 0x4228E4u;

    for (uint32_t i = 0; i < 4u; i++, mask >>= 1, stage_ptr += 4u, cmd_base += 0x40u, tss += 0x80u) {
        if ((mask & 1u) == 0u)
            continue;

        uint32_t addr_w = ((MEM32(tss + 4u) << 8) | MEM32(tss)) << 8;
        addr_w |= MEM32((MEM32(tss + 0x6Cu) & 0xFFFFu) * 4u + 0x422C68u);
        addr_w |= MEM32(tss - 4u);

        uint32_t ctl = (MEM32(tss + 0x18u) << 26) | MEM32(tss + 0x28u)
                     | MEM32(tss + 0x20u) | 0x3FFC0u;
        if (MEM32(stage_ptr + 0x814u) != 0u)
            ctl |= 0x40000000u;

        uint32_t minf = MEM32(tss + 8u);
        uint32_t magf = MEM32(tss + 0xCu);
        uint32_t flg  = 0x2000u;
        if (magf >= 3u || minf >= 3u) {
            if (magf <= 3u && minf <= 3u) {
                uint32_t aniso = MEM32(tss + 0x1Cu);
                if (aniso == 0u) {
                    magf = 1u; minf = 1u;
                } else {
                    magf = 2u; minf = 2u;
                    ctl |= (aniso - 1u) << 4;
                }
            } else {
                if (magf == 5u || minf == 5u) flg = 0x4000u;
                flg |= 0x70000u;
                magf = 2u;
                minf = 4u;
            }
        }

        MEM32(stage_ptr) = ctl | 0x40000000u;

        float f = (MEMF(tss + 0x14u) + MEMF(dev + 0x968u)) * MEMF(0x44C494u) + MEMF(0x447C18u);
        int32_t lod = (__builtin_expect(f >= -2147483648.0f && f < 2147483648.0f, 1))
                    ? (int32_t)f : (int32_t)0x80000000u;
        if (lod < -4096) lod = -4096;
        else if (lod > 4095) lod = 4095;

        uint32_t ckey = (MEM32(tss + 0x2Cu) >= 0x19u) ? 0xC0000000u : MEM32(tss + 0x24u);
        uint32_t filt = ((uint32_t)lod & 0x1FFFu)
                      | MEM32((MEM32(tss + 0x10u) + magf * 3u) * 4u + 0x420E14u)
                      | (minf << 24) | ckey | flg;

        uint32_t pb = MEM32(dev);
        if (__builtin_expect(pb >= MEM32(dev + 4u), 0))
            pb = d3d_make_space();
        MEM32(pb)       = cmd_base + 0x3FFF4u;
        MEM32(pb + 4u)  = addr_w;
        MEM32(pb + 8u)  = ctl;
        MEM32(pb + 12u) = cmd_base;
        MEM32(pb + 16u) = filt;
        MEM32(dev) = pb + 20u;
    }
}

FAST_HOT void sub_0041CC20(void)
{
    uint32_t dev  = MEM32(g_esp + 4u);
    uint32_t mask = MEM32(g_esp + 8u);
    d3d_lazy_set_tex_state(dev, mask);
    g_esp += 12u;
}

/* 7.4 D3D::UpdateViewportAndFog (sub_00413950 -- 0.52% self, 506/f) */
FAST_HOT static uint32_t d3d_update_viewport_fog(uint32_t dev, uint32_t pb)
{
    uint32_t vs = MEM32(dev + 0x794u);
    float f0, f1;
    if ((MEM8(vs + 4u) & 0x12u) != 0u) {
        uint32_t sp = g_esp - 0x20u;
        g_esp = sp;
        call_stdcall2(sub_00412E10, sp, sp + 0x10u);
        if ((MEM32(dev + 8u) & 0x200u) == 0u) {
            MEM32(pb)        = 0x100A20u;
            MEM32(pb + 4u)   = MEM32(sp);
            MEM32(pb + 8u)   = MEM32(sp + 4u);
            MEM32(pb + 0xCu) = MEM32(sp + 8u);
            MEM32(pb + 0x10u)= MEM32(sp + 0xCu);
            MEM32(pb + 0x14u)= 0x100AF0u;
            MEM32(pb + 0x18u)= MEM32(sp + 0x10u);
            MEM32(pb + 0x1Cu)= MEM32(sp + 0x14u);
            MEM32(pb + 0x20u)= MEM32(sp + 0x18u);
            MEM32(pb + 0x24u)= MEM32(sp + 0x1Cu);
            pb += 0x28u;
        }
        g_esp = sp + 0x20u;
        if ((MEM8(dev + 0x1C18u) & 2u) == 0u) {
            if (MEM32(0x422D1Cu) == 2u) {
                float s = MEMF(dev + 0x948u);
                MEMF(dev + 0x1C14u) = s;
                MEMF(dev + 0x1C10u) = (float)((double)MEMF(dev + 0x944u) * (double)MEMF(dev + 0x93Cu) * (double)s);
            } else {
                MEM32(dev + 0x1C10u) = 0u;
                MEM32(dev + 0x1C14u) = MEM32(dev + 0x948u);
            }
        }
        f0 = MEMF(dev + 0x1C10u);
        f1 = MEMF(dev + 0x1C14u);
    } else {
        double vx = (double)MEM32(dev + 0xEE0u) * (double)MEMF(dev + 0x95Cu) + (double)MEMF(dev + 0xEF8u);
        double vy = (double)MEM32(dev + 0xEE4u) * (double)MEMF(dev + 0x960u) + (double)MEMF(dev + 0xEFCu);
        if ((MEM32(dev + 8u) & 0x8000u) != 0u && MEM32(0x422D40u) != 0u) {
            double h = (double)MEMF(0x447C18u);
            vx -= h;
            vy -= h;
        }
        MEM32(pb)        = 0x100A20u;
        MEMF(pb + 4u)    = (float)vx;
        MEMF(pb + 8u)    = (float)vy;
        MEM32(pb + 0xCu) = 0u;
        MEM32(pb + 0x10u)= 0u;
        pb += 0x14u;

        if ((MEM8(dev + 0x1C18u) & 1u) == 0u) {
            if (MEM32(0x422D1Cu) == 2u) {
                float s = MEMF(dev + 0x948u);
                MEMF(dev + 0x1C0Cu) = s;
                MEMF(dev + 0x1C08u) = (float)((double)MEMF(dev + 0x944u) * (double)MEMF(dev + 0x93Cu) * (double)s);
            } else {
                double s = (double)MEMF(dev + 0x948u);
                MEMF(dev + 0x1C08u) = (float)((double)MEMF(dev + 0xEF0u) * s);
                MEMF(dev + 0x1C0Cu) = (float)((double)MEMF(dev + 0xEF4u) * s);
            }
        }
        f0 = MEMF(dev + 0x1C08u);
        f1 = MEMF(dev + 0x1C0Cu);
    }

    MEM32(pb)      = 0x80394u;
    MEMF(pb + 4u)  = f0;
    MEMF(pb + 8u)  = f1;
    return pb + 0xCu;
}

FAST_HOT void sub_00413950(void)
{
    g_eax = d3d_update_viewport_fog(g_ecx, g_edx);
    g_esp += 4u;
}

/* 7.5 D3DDevice::SetVertexShader (sub_00415530 -- 0.45% self, 436/f) */
FAST_HOT static void d3d_set_vertex_shader(uint32_t vs_handle)
{
    uint32_t dev      = MEM32(0x422D78u);
    uint32_t cur_vs   = MEM32(dev + 0x794u);
    uint32_t old_fl   = MEM32(cur_vs + 4u);
    uint32_t old_slot = MEM32(cur_vs + 0x10u);
    uint32_t vs;

    if ((vs_handle & 1u) != 0u) {
        vs = vs_handle - 1u;
        if ((MEM8(vs_handle + 3u) & 0x10u) != 0u) {
            call_stdcall2(sub_004151C0, vs_handle, 0u);
            call_stdcall2(sub_00415220, vs_handle, 0u);
            return;
        }
    } else {
        vs = 0x425400u;
        call_stdcall2(sub_00414850, vs, vs_handle);
    }

    uint32_t dirty = MEM32(0x4228D8u) | 0x70u;
    if (old_slot != MEM32(vs + 0x10u)) dirty |= 0x400u;
    uint32_t new_fl = MEM32(vs + 4u);
    if (old_fl != new_fl) dirty |= 0x1600u;
    MEM32(0x4228D8u) = dirty;

    MEM32(dev + 0x794u) = vs;
    MEM32(dev + 0x798u) = vs_handle;
    MEM32(dev + 0x79Cu) = 0u;

    uint32_t pb = MEM32(dev);
    if (__builtin_expect(pb >= MEM32(dev + 4u), 0))
        pb = d3d_make_space();

    if ((new_fl & 0x0400u) == 0u) { MEM32(pb) = 0x4194Cu; MEM32(pb + 4u) = 0xFFFFFFFFu; pb += 8u; }
    if ((new_fl & 0x0800u) == 0u) { MEM32(pb) = 0x41950u; MEM32(pb + 4u) = 0u;          pb += 8u; }
    if ((new_fl & 0x1000u) == 0u) { MEM32(pb) = 0x4195Cu; MEM32(pb + 4u) = 0xFFFFFFFFu; pb += 8u; }
    if ((new_fl & 0x2000u) == 0u) { MEM32(pb) = 0x41960u; MEM32(pb + 4u) = 0u;          pb += 8u; }

    if ((new_fl & 2u) != 0u) {
        pb = d3d_update_viewport_fog(dev, pb);
        MEM32(pb)        = 0x41EA0u;
        MEM32(pb + 4u)   = 0u;
        MEM32(pb + 8u)   = 0x81E94u;
        MEM32(pb + 0xCu) = 6u;
        MEM32(pb + 0x10u)= 0u;
        MEM32(dev)       = pb + 0x14u;
        call_thiscall0(sub_00415440, dev);
        return;
    }

    if (((new_fl ^ old_fl) & 0x12u) != 0u) {
        MEM32(pb)      = 0x41E94u;
        MEM32(pb + 4u) = 4u;
        pb = d3d_update_viewport_fog(dev, pb + 8u);
    }
    MEM32(dev) = pb;
}

FAST_HOT void sub_00415530(void)
{
    uint32_t vs = MEM32(g_esp + 4u);
    d3d_set_vertex_shader(vs);
    g_esp += 8u;
}

/* 7.6 D3D::LazySetTransforms (sub_0041DAF0 -- 0.58% self, 483/f) */
FAST_HOT static void d3d_lazy_set_transforms(uint32_t dev, uint32_t arg1)
{
    if ((int32_t)arg1 < 0) return;
    if ((MEM8(MEM32(dev + 0x794u) + 4u) & 0x12u) != 0u) return;
    if ((MEM32(dev + 0x1928u) & 0xFFFFFFEFu) == 1u) return;

    uint32_t pb = MEM32(dev);
    if (__builtin_expect(pb >= MEM32(dev + 4u), 0))
        pb = d3d_make_space();

    float m0[16];
    neon_mat4_mul_ptr(m0, (const float *)XBOX_PTR(dev + 0xC60u),
                          (const float *)XBOX_PTR(dev + 0xDE0u));
    d3d_write_mat4_transposed(pb, 0x400480u, (const uint32_t *)m0);
    pb += 0x44u;

    int need_inv = (MEM32(dev + 0x950u) != 0u || MEM32(0x422C78u) != 0u);
    if (need_inv) {
        uint32_t sp = g_esp - 0x80u;
        memcpy((void *)XBOX_PTR(sp + 0x40u), m0, 64);
        g_esp = sp;
        call_stdcall3(sub_00418D50, sp, sp + 0x40u, MEM32(0x422D18u) == 0u ? 1u : 0u);
        MEM32(pb) = 0x300580u;
        memcpy((void *)XBOX_PTR(pb + 4u), (const void *)XBOX_PTR(sp), 48);
        g_esp = sp + 0x80u;
        pb += 0x34u;
    }

    if (MEM32(0x422D04u) == 0u) {
        float m1[16];
        neon_mat4_mul_ptr(m1, (const float *)XBOX_PTR(dev + 0x980u), m0);
        d3d_write_mat4_transposed(pb, 0x400680u, (const uint32_t *)m1);
        MEM32(dev) = pb + 0x44u;
        return;
    }

    d3d_write_mat4_transposed(pb, 0x400680u, (const uint32_t *)XBOX_PTR(dev + 0x980u));
    pb += 0x44u;
    MEM32(dev) = pb;
    if (__builtin_expect(pb >= MEM32(dev + 4u), 0))
        pb = d3d_make_space();

    for (uint32_t cmd = 0x4004C0u, src_off = 0xE20u; cmd < 0x400580u; cmd += 0x40u, src_off += 0x40u) {
        float m2[16];
        neon_mat4_mul_ptr(m2, (const float *)XBOX_PTR(dev + 0xC60u),
                              (const float *)XBOX_PTR(dev + src_off));
        d3d_write_mat4_transposed(pb, cmd, (const uint32_t *)m2);
        pb += 0x44u;
        if (MEM32(dev + 0x950u) != 0u || MEM32(0x422C78u) != 0u) {
            uint32_t sp = g_esp - 0x80u;
            memcpy((void *)XBOX_PTR(sp + 0x40u), m2, 64);
            g_esp = sp;
            call_stdcall3(sub_00418D50, sp, sp + 0x40u, MEM32(0x422D18u) == 0u ? 1u : 0u);
            MEM32(pb) = cmd + 0xFFF00100u;
            memcpy((void *)XBOX_PTR(pb + 4u), (const void *)XBOX_PTR(sp), 48);
            g_esp = sp + 0x80u;
            pb += 0x34u;
        }
    }
    MEM32(dev) = pb;
}

FAST_HOT void sub_0041DAF0(void)
{
    uint32_t dev  = MEM32(g_esp + 4u);
    uint32_t arg1 = MEM32(g_esp + 8u);
    d3d_lazy_set_transforms(dev, arg1);
    g_esp += 12u;
}

/* 7.7 Frustum_TestSphere2 (sub_001A2F40 -- 0.47% self, 685/f, fused NEON) */
FAST_HOT void sub_001A2F40(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    uint32_t esp = cpu->esp;
    const float *sph = (const float *)XBOX_PTR(MEM32(esp + 4u));
    uint32_t out_w_va = MEM32(esp + 8u);
    uint32_t fidx     = MEM32(esp + 12u);

    float vx = sph[0], vy = sph[1], vz = sph[2], r = sph[3];
    float vw = MEMF(0x447C1Cu);
    uint32_t base = (fidx << 7) + 0x510F30u;
    const float *m0 = (const float *)XBOX_PTR(base);

    float x0, y0, z0, w0;
#if defined(__aarch64__)
    float32x4_t p0 = vmulq_n_f32(vld1q_f32(m0 + 0), vx);
    p0 = vaddq_f32(p0, vmulq_n_f32(vld1q_f32(m0 + 4), vy));
    p0 = vaddq_f32(p0, vmulq_n_f32(vld1q_f32(m0 + 8), vz));
    p0 = vaddq_f32(p0, vmulq_n_f32(vld1q_f32(m0 + 12), vw));
    x0 = vgetq_lane_f32(p0, 0);
    y0 = vgetq_lane_f32(p0, 1);
    z0 = vgetq_lane_f32(p0, 2);
    w0 = vgetq_lane_f32(p0, 3);
#else
    x0 = vx*m0[0] + vy*m0[4] + vz*m0[8]  + vw*m0[12];
    y0 = vx*m0[1] + vy*m0[5] + vz*m0[9]  + vw*m0[13];
    z0 = vx*m0[2] + vy*m0[6] + vz*m0[10] + vw*m0[14];
    w0 = vx*m0[3] + vy*m0[7] + vz*m0[11] + vw*m0[15];
#endif
    MEMF(out_w_va) = w0;

    if (x0 > r || y0 > r || z0 > r) {
        cpu->eax = 0u;
        cpu->esp = esp + 16u;
        return;
    }

    const float *m1 = (const float *)XBOX_PTR(base + 0x40u);
    float x1, y1, z1;
#if defined(__aarch64__)
    float32x4_t p1 = vmulq_n_f32(vld1q_f32(m1 + 0), vx);
    p1 = vaddq_f32(p1, vmulq_n_f32(vld1q_f32(m1 + 4), vy));
    p1 = vaddq_f32(p1, vmulq_n_f32(vld1q_f32(m1 + 8), vz));
    p1 = vaddq_f32(p1, vmulq_n_f32(vld1q_f32(m1 + 12), vw));
    x1 = vgetq_lane_f32(p1, 0);
    y1 = vgetq_lane_f32(p1, 1);
    z1 = vgetq_lane_f32(p1, 2);
#else
    x1 = vx*m1[0] + vy*m1[4] + vz*m1[8]  + vw*m1[12];
    y1 = vx*m1[1] + vy*m1[5] + vz*m1[9]  + vw*m1[13];
    z1 = vx*m1[2] + vy*m1[6] + vz*m1[10] + vw*m1[14];
#endif

    uint32_t res;
    if (x1 > r || y1 > r || z1 > r) {
        res = 0u;
    } else {
        float nr = 0.0f - r;
        if (z0 > nr)
            res = 3u;
        else if (x0 > nr || y0 > nr || x1 > nr || y1 > nr || z1 > nr)
            res = 2u;
        else
            res = 1u;
    }
    cpu->eax = res;
    cpu->esp = esp + 16u;
}

/* 7.8 Light helper leaf (sub_0019A460 -- 1.01M calls) + Light lookup (sub_0019FCE0 -- 0.49%) */
static __forceinline int32_t light_get_count(uint32_t obj)
{
    uint32_t p = MEM32(obj + 0x10u);
    return p ? (int32_t)SMEM8(p + 0x97u) : 0;
}

FAST_HOT void sub_0019A460(void)
{
    RecompCpu *cpu = recomp_cpu_ptr();
    cpu->eax = (uint32_t)light_get_count(cpu->ecx);
    cpu->esp += 4u;
}

FAST_HOT void sub_0019FCE0(void)
{
    uint32_t self = g_ecx;
    if ((MEM8(0x5100A8u) & 1u) == 0u) {
        memcpy((void *)XBOX_PTR(0x510078u), (const void *)XBOX_PTR(0x4B0038u), 48);
        MEM32(0x5100A8u) |= 1u;
    }
    uint32_t found = 0u;
    int32_t cnt = light_get_count(self);
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t fn = MEM32(MEM32(self) + 0x24u);
        call_icall_thiscall1(fn, self, (uint32_t)i);
        uint32_t lt = g_eax;
        uint8_t fl = MEM8(lt + 0x22u);
        if ((fl & 8u) != 0u && (fl & 1u) != 0u) {
            found = lt;
            goto copy_light;
        }
        cnt = light_get_count(self);
    }
    {
        uint32_t fn = MEM32(MEM32(self) + 0x24u);
        call_icall_thiscall1(fn, self, 0u);
        found = g_eax;
    }
    if (!found) {
        g_eax = 0x4B0038u;
        g_esp += 4u;
        return;
    }
copy_light:
    MEM32(0x510090u) = MEM32(found + 0x10u);
    MEM32(0x510094u) = MEM32(found + 0x14u);
    MEM32(0x510098u) = MEM32(found + 0x18u);
    MEM32(0x51009Cu) = MEM32(found);
    MEM32(0x5100A0u) = MEM32(found + 4u);
    MEM32(0x5100A4u) = MEM32(found + 8u);
    g_eax = 0x510078u;
    g_esp += 4u;
}

/* 7.9 D3DXEffect::ApplyPass (sub_0037F975 -- 0.76% self, 351/f) */
FAST_HOT void sub_0037F975(void)
{
    uint32_t pass = g_ecx;
    uint32_t use_sb = MEM32(g_esp + 4u);
    if (use_sb != 0u) {
        if (MEM32(pass + 0xCu) == 0u) {
            call_cdecl0(sub_004169C2);
            uint32_t n = MEM32(pass + 0x10u);
            for (uint32_t i = 0; i < n; i++) {
                uint32_t ent = MEM32(pass + 0x14u) + i * 0x20u;
                if ((MEM8(ent + 0x18u) & 1u) != 0u)
                    call_thiscall1(sub_0037F096, ent, MEM32(pass + 4u));
                n = MEM32(pass + 0x10u);
            }
            call_stdcall1(sub_004173FD, pass + 0xCu);
        }
        d3d_apply_state_block(MEM32(pass + 0xCu));
    }
    uint32_t n = MEM32(pass + 0x10u);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t ent = MEM32(pass + 0x14u) + i * 0x20u;
        if (use_sb == 0u || (MEM8(ent + 0x18u) & 1u) == 0u)
            call_thiscall1(sub_0037F096, ent, MEM32(pass + 4u));
        n = MEM32(pass + 0x10u);
    }
    g_eax = 0u;
    g_esp += 8u;
}

/* 7.10 MC3 Texture::Bind(stage) (sub_000E4F30 -- 0.93% self, 715/f) */
FAST_HOT void sub_000E4F30(void)
{
    uint32_t self  = g_ecx;
    uint32_t stage = MEM32(g_esp + 4u);
    float f = MEMF(0x453E9Cu);
    MEMF(0x4B0ECCu) = f;
    MEMF(0x4B0EC8u) = f;

    int32_t lod = (int32_t)MEM32(0x507C98u);
    int32_t max_lod = (int32_t)(uint32_t)MEM8(self + 0x68u);
    if (lod >= max_lod) lod = max_lod - 1;
    uint32_t slot = self + 0xCu + ((uint32_t)lod << 4);

    uint32_t mode = MEM32(0x4B0D74u);
    uint32_t ok;
    if (mode == 0u) {
        ok = (MEM32(slot) != 0u);
    } else if (mode == 1u) {
        call_thiscall0(sub_000E3D90, slot);
        ok = (g_eax & 0xFFu);
    } else {
        uint32_t tex = MEM32(slot);
        if (!tex) {
            call_thiscall2(sub_00211760, slot, 3u, MEM32(0x4B2DECu));
            ok = (g_eax & 0xFFu);
        } else {
            uint32_t info = MEM32(tex + 4u);
            if (info) {
                float pri = MEMF(0x4B2DECu);
                MEM32(info + 0xCu) = MEM32(0x4B2DE4u);
                if (pri > MEMF(info + 8u) || 0.0f > pri)
                    MEMF(info + 8u) = pri;
            }
            MEM32(tex + 0x1Cu) |= MEM32(0x536000u);
            ok = 1u;
        }
    }

    if (ok && (MEM8(0x507B70u) == 0u || MEM32(self + 0x6Cu) == 0u)) {
        uint32_t tex = MEM32(slot);
        MEM32(tex + 0x24u) = (tex + 0x80u) & 0x07FFFFFFu;
        uint32_t st_off = stage << 7;
        uint32_t bit    = 1u << (stage & 31u);
        uint32_t dirty  = 0u;

        uint32_t v = (MEM8(self + 0x69u) != 0u) ? 3u : 1u;
        if (MEM32(st_off + 0x5594B8u) != v) {
            MEM32(st_off + 0x5594B8u) = v;
            MEM32(st_off + 0x4228E0u) = v;
            dirty = bit;
        }
        v = (MEM8(self + 0x6Au) != 0u) ? 3u : 1u;
        if (MEM32(st_off + 0x5594BCu) != v) {
            MEM32(st_off + 0x5594BCu) = v;
            MEM32(st_off + 0x4228E4u) = v;
            dirty = bit;
        }
        uint8_t flt = MEM8(self + 0x6Bu);
        v = (flt == 2u) ? 2u : 1u;
        if (MEM32(st_off + 0x5594CCu) != v) {
            MEM32(st_off + 0x5594CCu) = v;
            MEM32(st_off + 0x4228F4u) = v;
            dirty = bit;
        }
        v = (flt != 0u) ? 2u : 1u;
        if (MEM32(st_off + 0x5594C8u) != v) {
            MEM32(st_off + 0x5594C8u) = v;
            MEM32(st_off + 0x4228F0u) = v;
            dirty = bit;
        }
        if (MEM32(st_off + 0x5594C4u) != v) {
            MEM32(st_off + 0x5594C4u) = v;
            MEM32(st_off + 0x4228ECu) = v;
            dirty = bit;
        }
        if (dirty) MEM32(0x4228D8u) |= dirty;

        uint32_t d3d_tex = MEM32(slot) + 0x20u;
        if (MEM32(stage * 4u + 0x5594A4u) != d3d_tex) {
            MEM32(stage * 4u + 0x5594A4u) = d3d_tex;
            d3d_set_texture(stage, d3d_tex);
        }
        uint32_t pal = MEM32(self + 0x78u);
        if (pal != 0u && MEM32(stage * 4u + 0x559490u) != pal) {
            MEM32(stage * 4u + 0x559490u) = pal;
            call_stdcall2(sub_00412580, stage, pal);
        }
        g_esp += 8u;
        return;
    }

    uint32_t fb_tex = MEM32(self + 0x6Cu);
    if (fb_tex != 0u && MEM32(0x507C9Cu) != 0u) {
        call_stdcall4(sub_000E45C0, fb_tex, stage,
                      (uint32_t)MEM8(self + 0x69u), (uint32_t)MEM8(self + 0x6Au));
        g_esp += 8u;
        return;
    }

    uint32_t def_tex = MEM32(0x5078D4u);
    if (self != def_tex) {
        uint32_t fn = MEM32(MEM32(def_tex) + 0x24u);
        /* Tail call: reuse current stack frame (stage arg + ret addr) with ecx = def_tex */
        g_ecx = def_tex;
        int nc = 0;
        recomp_func_t fptr = recomp_lookup_fast(fn, &nc);
        if (__builtin_expect(fptr != NULL, 1)) {
            fptr();
            return;
        }
    }
    g_esp += 8u;
}

/* 7.11 MC3 Material::Apply (sub_0004F4F0 -- 0.97% self) + DrawPasses (sub_0004FB50 -- 0.78% self, 22.3% incl) */
FAST_HOT static void mc3_material_apply(uint32_t mat)
{
    uint32_t def = MEM32(0x5078D0u);
    uint32_t fl  = MEM32(0x507A80u);
    MEM32(0x507ADCu) = def;
    fl = (def != MEM32(0x507B74u)) ? (fl | 0x00000001u) : (fl & 0xFFFFFFFEu);
    MEM32(0x507AE8u) = def;
    fl = (def != MEM32(0x507B80u)) ? (fl | 0x00000100u) : (fl & 0xFFFFFEFFu);
    MEM32(0x507AF4u) = def;
    fl = (def != MEM32(0x507B8Cu)) ? (fl | 0x00010000u) : (fl & 0xFFFEFFFFu);
    MEM32(0x507B00u) = def;
    fl = (def != MEM32(0x507B98u)) ? (fl | 0x01000000u) : (fl & 0xFEFFFFFFu);
    MEM32(0x507A80u) = fl;

    if (MEM32(0x507BA4u) == 0u && fl <= 1u) {
        if (fl == 1u) {
            MEM32(0x507A80u) = 0u;
            MEM32(0x507B74u) = def;
            call_icall_thiscall1(MEM32(MEM32(def) + 0x24u), def, 0u);
        }
    } else {
        call_cdecl0(sub_000E2B90);
    }

    uint32_t tmpl = MEM32(mat + 0xCu);
    int32_t cnt = (int32_t)MEM32(tmpl + 0x1Cu);
    for (int32_t i = 0; i < cnt; i++) {
        uint32_t entry = MEM32(mat + 0x10u) + (uint32_t)i * 0x44u;
        uint32_t kind  = MEM32(entry);
        uint32_t p_off = 0x20u + (uint32_t)i * 4u;
        if (kind <= 3u) {
            uint32_t eff  = MEM32(tmpl + 4u);
            uint32_t vtbl = MEM32(eff);
            uint32_t key  = MEM32(tmpl + p_off);
            if (kind == 0u)
                call_icall_stdcall3(MEM32(vtbl + 0x1Cu), eff, key, MEM32(entry + 4u));
            else if (kind == 1u)
                call_icall_stdcall3(MEM32(vtbl + 0x24u), eff, key, MEM32(entry + 4u));
            else if (kind == 2u)
                call_icall_stdcall3(MEM32(vtbl + 0x2Cu), eff, key, entry + 4u);
            else
                call_icall_stdcall3(MEM32(vtbl + 0x34u), eff, key, entry + 4u);
        } else if (kind == 4u) {
            uint32_t tex = MEM32(entry + 4u);
            if (tex != 0u) {
                call_icall_thiscall0(MEM32(MEM32(tex) + 0x54u), tex);
                uint32_t val = g_eax;
                tmpl = MEM32(mat + 0xCu);
                uint32_t eff = MEM32(tmpl + 4u);
                call_icall_stdcall3(MEM32(MEM32(eff) + 0x3Cu), eff, MEM32(tmpl + p_off), val);
            }
        }
        tmpl = MEM32(mat + 0xCu);
        cnt  = (int32_t)MEM32(tmpl + 0x1Cu);
    }

    uint32_t ps = MEM32(tmpl + 0x6Cu);
    if (ps != 0u) {
        call_cdecl1(sub_002D1810, ps);
        call_stdcall3(sub_00415D00, 0u, 0x500F18u, 1u);
    }
}

FAST_HOT void sub_0004F4F0(void)
{
    mc3_material_apply(g_ecx);
    g_esp += 4u;
}

FAST_HOT void sub_0004FB50(void)
{
    uint32_t mat  = g_ecx;
    uint32_t arg0 = MEM32(g_esp + 4u);
    uint32_t arg2 = MEM32(g_esp + 12u);

    mc3_material_apply(mat);

    uint32_t tmpl = MEM32(mat + 0xCu);
    uint32_t tech = MEM32(tmpl + MEM32(tmpl + 0x18u) * 4u + 8u);
    uint32_t slot = g_esp - 4u;
    g_esp = slot;
    call_icall_stdcall2(MEM32(MEM32(tech) + 0x20u), tech, slot);
    uint32_t passes = MEM32(slot);
    g_esp = slot + 4u;

    uint32_t cap = MEM32(0x4B0CD8u);
    if (passes >= cap) passes = cap;

    for (uint32_t p = 0; p < passes; p++) {
        tmpl = MEM32(mat + 0xCu);
        tech = MEM32(tmpl + MEM32(tmpl + 0x18u) * 4u + 8u);
        call_icall_stdcall2(MEM32(MEM32(tech) + 0x24u), tech, p);
        call_icall_thiscall1(MEM32(MEM32(arg0) + 4u), arg0, arg2);
    }

    tmpl = MEM32(mat + 0xCu);
    tech = MEM32(tmpl + MEM32(tmpl + 0x18u) * 4u + 8u);
    call_icall_stdcall1(MEM32(MEM32(tech) + 0x28u), tech, 0u);
    if (MEM32(tmpl + 0x6Cu) != 0u)
        call_cdecl1(sub_002D1810, 0u);
    call_thiscall0(sub_0004F690, mat);
    g_esp += 20u;
}

/* 7.12 MC3 Mesh Subset Draw Loops (sub_000DD480 0.52%/15% incl, sub_000DD550 0.59%/20.5% incl, sub_000E9360 0.68%/12.7% incl) */
FAST_HOT static void mc3_mesh_draw_buckets(uint32_t mesh, uint32_t mat_set,
                                           uint32_t pass_param, uint32_t bucket, uint32_t extra)
{
    call_icall_thiscall3(MEM32(MEM32(mesh) + 0x10u), mesh, 0u, 0u, 0u);

    uint32_t ov = MEM32(0x507680u);
    int32_t n = (int32_t)(uint32_t)MEM16(mesh + 8u);
    if (ov == 0u) {
        for (int32_t i = 0; i < n; i++) {
            uint32_t idx = (uint32_t)MEM16(MEM32(mesh + 0xCu) + (uint32_t)i * 2u);
            uint32_t mat = MEM32(MEM32(mat_set + 4u) + idx * 4u);
            if (((MEM32(mat + 4u) >> 7) & 0x1Fu) == bucket)
                call_icall_thiscall4(MEM32(MEM32(mat) + 0x20u), mat, mesh, pass_param, (uint32_t)i, extra);
            n = (int32_t)(uint32_t)MEM16(mesh + 8u);
        }
    } else if (((MEM32(ov + 4u) >> 7) & 0x1Fu) == bucket) {
        for (int32_t i = 0; i < n; i++) {
            uint32_t mat = MEM32(0x507680u);
            call_icall_thiscall4(MEM32(MEM32(mat) + 0x20u), mat, mesh, pass_param, (uint32_t)i, extra);
            n = (int32_t)(uint32_t)MEM16(mesh + 8u);
        }
    }
    call_icall_thiscall1(MEM32(MEM32(mesh) + 0x14u), mesh, 0u);
}

FAST_HOT void sub_000DD480(void)
{
    uint32_t mesh = g_ecx;
    uint32_t a0 = MEM32(g_esp + 4u);
    uint32_t a1 = MEM32(g_esp + 8u);
    uint32_t a2 = MEM32(g_esp + 12u);
    uint32_t a3 = MEM32(g_esp + 16u);
    mc3_mesh_draw_buckets(mesh, a0, a1, a2, a3);
    g_esp += 20u;
}

FAST_HOT void sub_000DD550(void)
{
    uint32_t mesh = g_ecx;
    uint32_t a0 = MEM32(g_esp + 4u);
    uint32_t a1 = MEM32(g_esp + 8u);
    uint32_t a2 = MEM32(g_esp + 12u);
    uint32_t a3 = MEM32(g_esp + 16u);
    uint32_t a4 = MEM32(g_esp + 20u);

    if (MEM16(mesh + 0xAu) == 0u) {
        mc3_mesh_draw_buckets(mesh, a0, a1, a2, a3);
        g_esp += 24u;
        return;
    }

    call_icall_thiscall3(MEM32(MEM32(mesh) + 0x10u), mesh, a4 + 1u, 0u, 0u);
    int32_t n = (int32_t)(uint32_t)MEM16(mesh + 8u);
    for (int32_t i = 0; i < n; i++) {
        uint32_t mat = MEM32(0x507680u);
        if (!mat) {
            uint32_t idx = (uint32_t)MEM16(MEM32(mesh + 0xCu) + (uint32_t)i * 2u);
            mat = MEM32(MEM32(a0 + 4u) + idx * 4u);
        }
        if (((MEM32(mat + 4u) >> 7) & 0x1Fu) == a2)
            call_icall_thiscall4(MEM32(MEM32(mat) + 0x20u), mat, mesh, a1, (uint32_t)i, a3);
        n = (int32_t)(uint32_t)MEM16(mesh + 8u);
    }
    call_icall_thiscall1(MEM32(MEM32(mesh) + 0x14u), mesh, 0u);
    g_esp += 24u;
}

FAST_HOT void sub_000E9360(void)
{
    uint32_t self = g_ecx;
    uint32_t a0 = MEM32(g_esp + 4u);
    uint32_t a1 = MEM32(g_esp + 8u);
    uint32_t a2 = MEM32(g_esp + 12u);
    uint32_t a3 = MEM32(g_esp + 16u);
    uint32_t a4 = MEM32(g_esp + 20u);
    uint32_t a5 = MEM32(g_esp + 24u);

    call_thiscall2(sub_000E92D0, self, a4, a0);
    int32_t lod = (int32_t)g_eax;
    if (lod < 0) {
        g_esp += 28u;
        return;
    }

    uint32_t grp = MEM32(self + (uint32_t)lod * 4u);
    call_icall_thiscall1(MEM32(MEM32(grp) + 0x10u), grp, 0u);
    if (g_eax != 0u) {
        call_icall_thiscall1(MEM32(MEM32(grp) + 0x10u), grp, 0u);
        uint32_t cnt8 = (uint32_t)MEM8(g_eax + 4u);
        if (cnt8 != 0u) {
            call_cdecl1(sub_000E32A0, 0x4B0038u);
            call_icall_thiscall1(MEM32(MEM32(grp) + 0x10u), grp, 0u);
            call_thiscall6(sub_000DD600, g_eax, a0, a1, a2, cnt8, a3, (uint32_t)lod);
            g_esp += 28u;
            return;
        }
    }

    int32_t n = (int32_t)(uint32_t)MEM16(grp + 6u);
    uint32_t last_mtx = 0xFFFFFFFFu;
    for (int32_t i = 0; i < n; i++) {
        call_icall_thiscall1(MEM32(MEM32(grp) + 0x10u), grp, (uint32_t)i);
        uint32_t mesh = g_eax;
        if (!mesh) continue;
        uint32_t mtx_idx = (uint32_t)MEM8(mesh + 6u);
        if (a5 != 0u && mtx_idx != last_mtx) {
            uint32_t bits = MEM32(a5);
            if ((MEM32(bits + (mtx_idx >> 5) * 4u) & (1u << (mtx_idx & 31u))) == 0u)
                continue;
        }
        if (mtx_idx != last_mtx) {
            last_mtx = mtx_idx;
            call_cdecl1(sub_000E32A0, a2 + mtx_idx * 48u);
        }
        mc3_mesh_draw_buckets(mesh, a0, a1, a3, (uint32_t)lod);
    }
    g_esp += 28u;
}

/* ── HUD Indicator & Sprite Fixes (PRESS BACK edge + thin border) ────
 *
 * Root-caused via RenderDoc (ev=7756, 128x64 BC1_UNORM) and lifted code:
 * 1. hudIndicator::Draw (0x000D1010) checks only enabled (+0x28) and omits
 *    m_Showing (+0xD0) / state (+0x54: 0=INACTIVE, 1=DELAY), drawing the
 *    dismissed PRESS BACK badge at inactive_x every frame. Its layout
 *    (0x000D0AF0) anchors to the 5% CRT safe zone (screen_w/20 = 36 in
 *    720x480), leaving active_x at [+11..+139] (floating gap on flat left
 *    edge) and inactive_x at [-117..+11] (right 11 px poking on-screen on
 *    0%-overscan LCD displays). Shift left-edge indicators flush at x=-1 when
 *    active and fully off-screen (right <= -2) when inactive, and skip Draw
 *    when !m_Showing or state <= 1.
 * 2. hud_messageOn_* lacks the D3DTADDRESS_CLAMP asset flag bits, so
 *    sub_002D3130 binds it as Repeat. Its col 0 is opaque blue while col 127
 *    is transparent and u1=1.000; at scale > 1 (720p/1080p), the rightmost
 *    pixel center crosses 127.5/128 and wraps ~19% of col 0 into col 127,
 *    producing a 1 px dark vertical line 13 px right of the badge. Set
 *    CLAMP_U | CLAMP_V (0x00010001u) on non-tiled [0..1] hudSprite textures.
 * Set MC3_HUD_INDICATOR_FIX=0 to disable.
 */
extern void sub_000D0AF0_orig(void);
extern void sub_000D1010_orig(void);
extern void sub_000C4C90_orig(void);
extern void sub_000C4A30_orig(void);

static int hud_indicator_fix_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("MC3_HUD_INDICATOR_FIX");
        on = !(e && e[0] == '0');
    }
    return on;
}

static int hud_ram_ok(uint32_t va)
{
    return (va >= 0x00010000u && va < 0x08000000u)
        || (va >= 0x80000000u && va < 0x88000000u);
}

static void hud_sprite_clamp_tex(uint32_t sprite)
{
    if (!hud_ram_ok(sprite))
        return;
    float u0 = MEMF(sprite + 0x24u);
    float v0 = MEMF(sprite + 0x28u);
    float u1 = MEMF(sprite + 0x2Cu);
    float v1 = MEMF(sprite + 0x30u);
    if (u0 >= 0.0f && u0 <= 1.0f && u1 >= 0.0f && u1 <= 1.0f &&
        v0 >= 0.0f && v0 <= 1.0f && v1 >= 0.0f && v1 <= 1.0f) {
        uint32_t tex = MEM32(sprite + 0x3Cu);
        if (hud_ram_ok(tex))
            MEM32(tex + 0x0Cu) |= 0x00010001u; /* bit0=CLAMP_U, bit16=CLAMP_V */
    }
}

static void hud_indicator_fix_layout(uint32_t self)
{
    static int s_logged = 0;
    if (!hud_ram_ok(self))
        return;
    int32_t in_x  = (int32_t)MEM32(self + 0x10u);
    int32_t act_x = (int32_t)MEM32(self + 0x58u);
    int32_t sz_x  = (int32_t)MEM32(self + 0x4Cu);
    int32_t asz_x = (int32_t)MEM32(self + 0x68u);
    float sp_off_x = MEMF(self + 0x90u + 0x04u);
    float sp_scl_x = MEMF(self + 0x90u + 0x0Cu);
    if (sz_x > 0 && asz_x > 0 && sp_scl_x > 0.0f) {
        float half_w   = (float)sz_x  * sp_scl_x * 0.5f;
        float ahalf_w  = (float)asz_x * sp_scl_x * 0.5f;
        float in_right = (float)in_x  + sp_off_x + half_w;
        float act_left = (float)act_x + sp_off_x - ahalf_w;

        /* Left-edge indicator protruding past x=0 due to CRT safe-zone anchor. */
        if (in_x < 0 && act_x > in_x && in_right > 0.0f && in_right < 32.0f) {
            int32_t shift_in = (int32_t)ceilf(in_right) + 2;
            int32_t new_in = in_x - shift_in;
            int32_t new_act = act_x;
            MEM32(self + 0x10u) = (uint32_t)new_in;
            if (act_left > 0.0f && act_left < 32.0f) {
                int32_t shift_act = (int32_t)ceilf(act_left) + 1;
                new_act = act_x - shift_act;
                MEM32(self + 0x58u) = (uint32_t)new_act;
            }
            if (!s_logged) {
                s_logged = 1;
                printf("  [HUD] indicator 0x%08X layout fixed: in_x %d->%d act_x %d->%d (sz=%d)\n",
                       self, in_x, new_in, act_x, new_act, sz_x);
            }
        }
    }
    hud_sprite_clamp_tex(self + 0x90u);
    {
        uint32_t tex = MEM32(self + 0x34u);
        if (hud_ram_ok(tex))
            MEM32(tex + 0x0Cu) |= 0x00010001u;
    }
}

void sub_000D0AF0(void)
{
    uint32_t self = g_ecx;
    sub_000D0AF0_orig();
    if (hud_indicator_fix_on())
        hud_indicator_fix_layout(self);
}

void sub_000D1010(void)
{
    uint32_t self = g_ecx;
    if (hud_indicator_fix_on() && hud_ram_ok(self)) {
        if (!MEM8(self + 0x28u) || !MEM8(self + 0xD0u) || MEM32(self + 0x54u) <= 1u) {
            g_esp += 4u;
            return;
        }
        hud_indicator_fix_layout(self);
    }
    sub_000D1010_orig();
}

void sub_000C4C90(void)
{
    if (hud_indicator_fix_on())
        hud_sprite_clamp_tex(g_ecx);
    sub_000C4C90_orig();
}

void sub_000C4A30(void)
{
    if (hud_indicator_fix_on())
        hud_sprite_clamp_tex(g_ecx);
    sub_000C4A30_orig();
}

/* ── Switch Default Driving Controls: Flip A<->B and X<->Y ───────────
 *
 * With RECOMP_PAD_LAYOUT=label (the Switch default, so menus match Nintendo's
 * A=Accept / B=Back prompts), Xbox driving presets land on Switch's opposite
 * face-button positions (Handbrake on right A instead of bottom B, Nitro on
 * top X instead of left Y). Flip dev==6 face buttons (0x40<->0x20 [A<->B],
 * 0x80<->0x10 [X<->Y]) in loaded driving presets (slots 0..26, 35..39), while
 * preserving POPUP_* slots (27..34) so in-game popups keep A=Select / B=Back.
 * Auto-disabled when RECOMP_PAD_LAYOUT=position; set MC3_DRIVE_FLIP_FACE=0 to
 * restore stock Xbox button labels for driving.
 */
extern void sub_00269720_orig(void);
extern void sub_00276940_orig(void);

static int drive_flip_face_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("MC3_DRIVE_FLIP_FACE");
        if (e && *e) {
            on = (e[0] != '0');
        } else {
            const char *lay = getenv("RECOMP_PAD_LAYOUT");
            on = !(lay && strcmp(lay, "position") == 0);
        }
    }
    return on;
}

static uint32_t flip_pad_face_code(uint32_t code)
{
    switch (code) {
        case 0x0040u: return 0x0020u; /* A (XButton) <-> B (Circle)   */
        case 0x0020u: return 0x0040u;
        case 0x0080u: return 0x0010u; /* X (Square)  <-> Y (Triangle) */
        case 0x0010u: return 0x0080u;
        default:      return code;
    }
}

static void flip_drive_map(uint32_t map_va)
{
    if (!hud_ram_ok(map_va))
        return;
    for (uint32_t s = 0; s < 40u; s++) {
        if (s >= 27u && s <= 34u)
            continue; /* keep POPUP_* (POPUP_SELECT=33, POPUP_BACK=34) on A/B */
        uint32_t dev  = MEM32(map_va + s * 8u);
        uint32_t code = MEM32(map_va + s * 8u + 4u);
        if (dev == 6u) {
            uint32_t nc = flip_pad_face_code(code);
            if (nc != code)
                MEM32(map_va + s * 8u + 4u) = nc;
        }
    }
}

void sub_00269720(void)
{
    uint32_t self = g_ecx;
    sub_00269720_orig();
    if (!drive_flip_face_on() || !hud_ram_ok(self))
        return;
    uint32_t arr = MEM32(self + 4u);
    int32_t  cnt = (int32_t)MEM32(self + 8u);
    if (!hud_ram_ok(arr) || cnt <= 0 || cnt > 32)
        return;
    for (int32_t i = 0; i < cnt; i++)
        flip_drive_map(arr + (uint32_t)i * 0x14Cu);
    printf("  [CTRL] flipped driving A<->B, X<->Y across %d presets (preset0: HB=0x%X WX=0x%X NITRO=0x%X LB=0x%X)\n",
           cnt,
           MEM32(arr + 7u * 8u + 4u),
           MEM32(arr + 8u * 8u + 4u),
           MEM32(arr + 9u * 8u + 4u),
           MEM32(arr + 10u * 8u + 4u));
}

void sub_00276940(void)
{
    uint32_t self = g_ecx;
    sub_00276940_orig();
    if (drive_flip_face_on())
        flip_drive_map(self);
}
