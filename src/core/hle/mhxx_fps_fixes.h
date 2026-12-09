// Copyright 2026 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>
#include "common/common_types.h"

namespace Memory {
class MemorySystem;
}

namespace Core {

class ARM_Interface;

/**
 * High-FPS gameplay fidelity fixes for Monster Hunter XX (3DS, JP v1.4.0, Title ID 0004000000197100),
 * ported from MHGURecomp (P0/P1/P2 + shellstep + limiter_sleep):
 *   - P0: combowin (2-button & 3-button R+X+A combo input window), stageview (cut-in camera stack)
 *   - P1: combat30 (B1 per-attack 30 Hz virtual clock + B2 sHitPush 30 Hz body pushout & smoothing),
 *         emstall (monster stall timers), emjump (bear/Zinogre cubic jumps, Uroktor launch,
 *         Plesioth hop, Seltas Queen lift), emturn (Duramboros/Akantor turns), emtimer
 *         (Duramboros 20/90-wait & roEms004 hold delay), hatestep (attention & noticing 30 Hz)
 *   - P2: mashrate (stun/pin mashing 30 Hz sampler), buffcycle (HUD status plate icon cycle),
 *         ballista (pitch aim speed + carry), plcarry (village carry-run push)
 *   - Plus: shellstep (W04/W10 pierce ammo/arrow) and limiter_sleep (precise frame pacing sleep).
 *
 * Uses virtual-only code-fetch interception (MemoryReadCode + private SVC trampolines) so guest
 * memory, CRO images, and .text padding caves (0x00BF2500..0x00BF3000) remain untouched and 100%
 * compatible with existing cheats and savestates.
 */
class MhxxFpsFixes {
public:
    static constexpr u64 MHXX_JP_TITLE_ID = 0x0004000000197100ull;

    // -------------------------------------------------------------------------
    // 3DS MHXX v1.4.0 verified virtual addresses (code.bin SHA256 6f66928e...)
    // -------------------------------------------------------------------------
    static constexpr VAddr G_SYS = 0x00D4BD4Cu;
    static constexpr VAddr G_SPLAYER = 0x00D3BCA8u; // slot array at +0x14 (4 slots)
    static constexpr VAddr G_SENEMY = 0x00D3A8E0u;  // slot array at +0x14 (10 slots)
    static constexpr VAddr G_SOTOMO = 0x00D3BBF8u;  // slot array at +0x14 (4 slots)

    // Existing hooks: atkstep/combat30 B1, shellstep, limiter_sleep
    static constexpr VAddr FN_ATK_UPDATE = 0x0099BFDCu; // MhHitAtk::update (vt 0x00CF955C + 0x18)
    static constexpr VAddr FN_ATK_ACTIVE = 0x00AF03D0u; // MhHitAtk::isActive
    static constexpr VAddr LR_HIT_SHAPE = 0x00A1160Cu;  // sHitMgr shape update -> isActive
    static constexpr VAddr LR_HIT_TEST = 0x00A11A20u;   // sHitMgr hit test -> isActive
    static constexpr VAddr FN_W04_UPDATE = 0x00500270u; // uShellPlw04_000::update
    static constexpr VAddr FN_W10_UPDATE = 0x0050A92Cu; // uShellPlw10_000::update
    static constexpr VAddr FN_LIMITER_CMP = 0x0088E5A0u;        // cmp r0, #0x40000000
    static constexpr VAddr FN_LIMITER_SLEEP_CALL = 0x0088E5CCu; // bl #0x12ddbc (svcSleepThread)
    static constexpr VAddr FN_LIMITER_SPIN_CHECK = 0x0088E5D0u; // vldr s0, [r6, #0x5c]

    // P0: combowin (in 0x0025C008) & stageview (in 0x003D7F40)
    static constexpr VAddr FN_COMBOWIN_BEGIN = 0x0025C020u;    // ldr r1, [r4, #0x50]
    static constexpr VAddr FN_COMBOWIN_TICK = 0x0025C03Cu;     // vldr s1, [pc, #0x2e0] (1.0f)
    static constexpr VAddr FN_COMBOWIN_END = 0x0025C214u;      // ldrb r0, [r4]
    static constexpr VAddr FN_STAGEVIEW_PUSH = 0x003D7FE4u;    // ldr r0, [r4]
    static constexpr VAddr FN_STAGEVIEW_SKIP_TARGET = 0x003D811Cu;

    // P1: combat30 B2 (sHitPush), emstall, hatestep, emjump (code.bin)
    static constexpr VAddr FN_SPUSH_UPDATE = 0x009C9E00u; // sHitPush::move
    static constexpr VAddr FN_SPUSH_CLEAR = 0x009C7620u;  // sHitPush::clear
    static constexpr VAddr FN_EMSTALL_1 = 0x008AD090u;    // vmla.f32 s1, s16, s0
    static constexpr VAddr FN_EMSTALL_2 = 0x008AD0A0u;    // vadd.f32 s0, s0, s16
    static constexpr VAddr FN_EMSTALL_3 = 0x008AD220u;    // vadd.f32 s0, s0, s16
    static constexpr VAddr FN_HATE = 0x008F1544u;         // monster attention score update
    static constexpr VAddr FN_NOTICE = 0x008ADA98u;       // monster noticing meter update
    static constexpr VAddr FN_GROUND = 0x008BB8ACu;       // monster ground height clamp
    static constexpr VAddr FN_MOVE = 0x008AE2B0u;         // monster vel/accel move

    // P2: mashrate, buffcycle, ballista, plcarry
    static constexpr VAddr FN_MASH = 0x00A5CFFCu;            // local player mash check leaf
    static constexpr VAddr FN_BUFFCYCLE_RELOAD = 0x004E22F4u; // mov fp, #0x14
    static constexpr VAddr FN_BUFFCYCLE_TICK_0 = 0x004E230Cu; // sub r0, r0, #1 (slot 0)
    static constexpr VAddr FN_BUFFCYCLE_TICK_1 = 0x004E23A0u; // sub r0, r0, #1 (slot 1)
    static constexpr VAddr FN_BALLISTA_ADD = 0x0032A884u;     // vadd.f32 s1, s1, s0
    static constexpr VAddr FN_PLCARRY_1 = 0x002DEAA0u;        // vldr s17, [pc, #0x164] (2.5f)
    static constexpr VAddr FN_PLCARRY_2 = 0x005A1A64u;        // vldr s17, [pc, #0x134] (2.5f)

    // CRO caller LR offsets for code.bin emjump hooks
    static constexpr u32 RO_EM010_BL_HOP_OFF = 0xAFCCu;
    static constexpr u32 RO_EM010_ORIG_BL = 0xEBFFD590u;
    static constexpr u32 RO_EM010_LR_HOP_MOVE = 0xAFD0u; // Plesioth 6:14 hop move return addr
    static constexpr u32 RO_EM069_BL_LIFT_OFF = 0x6ED4u;
    static constexpr u32 RO_EM069_ORIG_BL = 0xEBFFE542u;
    static constexpr u32 RO_EM069_LR_LIFT_MOVE = 0x6ED8u; // Seltas Queen 7:58 lift return addr

    // -------------------------------------------------------------------------
    // Expected original instruction words at each hooked site (version guard)
    // -------------------------------------------------------------------------
    static constexpr u32 ORIG_ATK_WORD0 = 0xE92D41F0u; // push {r4, r5, r6, r7, r8, lr}
    static constexpr u32 ORIG_ATK_WORD1 = 0xE1A04000u; // mov  r4, r0
    static constexpr u32 ORIG_ATK_ACTIVE_WORD0 = 0xE5D01005u; // ldrb r1, [r0, #5]
    static constexpr u32 ORIG_ATK_ACTIVE_WORD1 = 0xE3510000u; // cmp  r1, #0
    static constexpr u32 ORIG_W04_WORD0 = 0xE92D43F0u; // push {r4, r5, r6, r7, r8, sb, lr}
    static constexpr u32 ORIG_W04_WORD1 = 0xE1A04000u; // mov  r4, r0
    static constexpr u32 ORIG_W10_WORD0 = 0xE92D41F0u; // push {r4, r5, r6, r7, r8, lr}
    static constexpr u32 ORIG_W10_WORD1 = 0xE1A04000u; // mov  r4, r0
    static constexpr u32 ORIG_LIMITER_WORD0 = 0xE3500101u;      // cmp  r0, #0x40000000
    static constexpr u32 ORIG_LIMITER_WORD1 = 0xBA000009u;      // blt  #0x88e5d0
    static constexpr u32 ORIG_LIMITER_SLEEP_WORD = 0xEBE27DFAu; // bl   #0x12ddbc

    static constexpr u32 ORIG_COMBOWIN_BEGIN_WORD = 0xE5941050u; // ldr  r1, [r4, #0x50]
    static constexpr u32 ORIG_COMBOWIN_TICK_WORD = 0xEDDF0AB8u;  // vldr s1, [pc, #0x2e0]
    static constexpr u32 ORIG_COMBOWIN_END_WORD = 0xE5D40000u;   // ldrb r0, [r4]
    static constexpr u32 ORIG_STAGEVIEW_PUSH_WORD = 0xE5940000u; // ldr  r0, [r4]

    static constexpr u32 ORIG_SPUSH_WORD0 = 0xE92D4FF8u;       // push {r3-fp, lr}
    static constexpr u32 ORIG_SPUSH_WORD1 = 0xE1A04000u;       // mov  r4, r0
    static constexpr u32 ORIG_SPUSH_CLEAR_WORD0 = 0xE92D41F0u; // push {r4-r8, lr}
    static constexpr u32 ORIG_SPUSH_CLEAR_WORD1 = 0xE3A06000u; // mov  r6, #0
    static constexpr u32 ORIG_EMSTALL_1_WORD = 0xEE480A00u;    // vmla.f32 s1, s16, s0
    static constexpr u32 ORIG_EMSTALL_2_WORD = 0xEE300A08u;    // vadd.f32 s0, s0, s16
    static constexpr u32 ORIG_EMSTALL_3_WORD = 0xEE300A08u;    // vadd.f32 s0, s0, s16
    static constexpr u32 ORIG_HATE_WORD0 = 0xE92D4FF0u;        // push {r4-fp, lr}
    static constexpr u32 ORIG_HATE_WORD1 = 0xE1A04000u;        // mov  r4, r0
    static constexpr u32 ORIG_NOTICE_WORD0 = 0xE92D4FF0u;      // push {r4-fp, lr}
    static constexpr u32 ORIG_NOTICE_WORD1 = 0xE2806A01u;      // add  r6, r0, #0x1000
    static constexpr u32 ORIG_GROUND_WORD0 = 0xE2800A01u;      // add  r0, r0, #0x1000
    static constexpr u32 ORIG_GROUND_WORD1 = 0xE59000A8u;      // ldr  r0, [r0, #0xa8]
    static constexpr u32 ORIG_MOVE_WORD0 = 0xE2803A01u;        // add  r3, r0, #0x1000
    static constexpr u32 ORIG_MOVE_WORD1 = 0xE52DE004u;        // str  lr, [sp, #-4]!

    static constexpr u32 ORIG_MASH_WORD0 = 0xE2800A01u;            // add  r0, r0, #0x1000
    static constexpr u32 ORIG_MASH_WORD1 = 0xE5D0104Cu;            // ldrb r1, [r0, #0x4c]
    static constexpr u32 ORIG_BUFFCYCLE_RELOAD_WORD = 0xE3A0B014u; // mov  fp, #0x14
    static constexpr u32 ORIG_BUFFCYCLE_TICK_WORD = 0xE2400001u;   // sub  r0, r0, #1
    static constexpr u32 ORIG_BALLISTA_ADD_WORD = 0xEE700A80u;     // vadd.f32 s1, s1, s0
    static constexpr u32 ORIG_PLCARRY_1_WORD = 0xEDDF8A59u;        // vldr s17, [pc, #0x164]
    static constexpr u32 ORIG_PLCARRY_2_WORD = 0xEDDF8A4Du;        // vldr s17, [pc, #0x134]

    // -------------------------------------------------------------------------
    // Unmapped virtual-only trampoline space (< PROCESS_IMAGE_VADDR 0x00100000)
    // -------------------------------------------------------------------------
    static constexpr VAddr TRAMP_BASE = 0x000F0000u;
    static constexpr VAddr TRAMP_END = 0x000F009Cu;

    static constexpr VAddr TRAMP_ATK_EXEC = TRAMP_BASE + 0x00u;
    static constexpr VAddr TRAMP_ATK_BR = TRAMP_BASE + 0x04u;
    static constexpr VAddr TRAMP_ATK_RET = TRAMP_BASE + 0x08u;

    static constexpr VAddr TRAMP_W04_EXEC = TRAMP_BASE + 0x10u;
    static constexpr VAddr TRAMP_W04_BR = TRAMP_BASE + 0x14u;
    static constexpr VAddr TRAMP_W04_RET = TRAMP_BASE + 0x18u;

    static constexpr VAddr TRAMP_W10_EXEC = TRAMP_BASE + 0x20u;
    static constexpr VAddr TRAMP_W10_BR = TRAMP_BASE + 0x24u;
    static constexpr VAddr TRAMP_W10_RET = TRAMP_BASE + 0x28u;

    static constexpr VAddr TRAMP_LIM_EXEC = TRAMP_BASE + 0x30u;
    static constexpr VAddr TRAMP_LIM_BR = TRAMP_BASE + 0x34u;

    static constexpr VAddr TRAMP_ATK_ACTIVE_EXEC = TRAMP_BASE + 0x40u;
    static constexpr VAddr TRAMP_ATK_ACTIVE_BR = TRAMP_BASE + 0x44u;

    static constexpr VAddr TRAMP_PUSH_EXEC = TRAMP_BASE + 0x50u;
    static constexpr VAddr TRAMP_PUSH_BR = TRAMP_BASE + 0x54u;
    static constexpr VAddr TRAMP_PUSH_RET = TRAMP_BASE + 0x58u;
    static constexpr VAddr TRAMP_PUSH_OFF_RET = TRAMP_BASE + 0x5Cu;

    static constexpr VAddr TRAMP_HATE_EXEC = TRAMP_BASE + 0x60u;
    static constexpr VAddr TRAMP_HATE_BR = TRAMP_BASE + 0x64u;
    static constexpr VAddr TRAMP_HATE_RET = TRAMP_BASE + 0x68u;

    static constexpr VAddr TRAMP_NOTICE_EXEC = TRAMP_BASE + 0x70u;
    static constexpr VAddr TRAMP_NOTICE_BR = TRAMP_BASE + 0x74u;
    static constexpr VAddr TRAMP_NOTICE_RET = TRAMP_BASE + 0x78u;

    static constexpr VAddr TRAMP_GROUND_EXEC = TRAMP_BASE + 0x80u;
    static constexpr VAddr TRAMP_GROUND_BR = TRAMP_BASE + 0x84u;
    static constexpr VAddr TRAMP_GROUND_RET = TRAMP_BASE + 0x88u;

    static constexpr VAddr TRAMP_MOVE_EXEC = TRAMP_BASE + 0x90u;
    static constexpr VAddr TRAMP_MOVE_BR = TRAMP_BASE + 0x94u;
    static constexpr VAddr TRAMP_MOVE_RET = TRAMP_BASE + 0x98u;

    // -------------------------------------------------------------------------
    // Private SVC immediates intercepted before 3DS kernel SVC dispatch
    // -------------------------------------------------------------------------
    static constexpr u32 SVC_ATK_ENTER = 0x00F0u;
    static constexpr u32 SVC_ATK_EXIT = 0x00F1u;
    static constexpr u32 SVC_W04_ENTER = 0x00F2u;
    static constexpr u32 SVC_W04_EXIT = 0x00F3u;
    static constexpr u32 SVC_W10_ENTER = 0x00F4u;
    static constexpr u32 SVC_W10_EXIT = 0x00F5u;
    static constexpr u32 SVC_LIMITER_SLEEP = 0x00F6u;

    static constexpr u32 SVC_COMBOWIN_BEGIN = 0x00F7u;
    static constexpr u32 SVC_COMBOWIN_TICK = 0x00F8u;
    static constexpr u32 SVC_COMBOWIN_END = 0x00F9u;
    static constexpr u32 SVC_STAGEVIEW_PUSH = 0x00FAu;

    static constexpr u32 SVC_ATK_ACTIVE = 0x00FBu;
    static constexpr u32 SVC_PUSH_ENTER = 0x00FCu;
    static constexpr u32 SVC_PUSH_EXIT = 0x00FDu;
    static constexpr u32 SVC_PUSH_OFF_EXIT = 0x00FEu;

    static constexpr u32 SVC_EMSTALL_1 = 0x00FFu;
    static constexpr u32 SVC_EMSTALL_2 = 0x0100u;
    static constexpr u32 SVC_EMSTALL_3 = 0x0101u;

    static constexpr u32 SVC_HATE_ENTER = 0x0102u;
    static constexpr u32 SVC_HATE_EXIT = 0x0103u;
    static constexpr u32 SVC_NOTICE_ENTER = 0x0104u;
    static constexpr u32 SVC_NOTICE_EXIT = 0x0105u;

    static constexpr u32 SVC_GROUND_ENTER = 0x0106u;
    static constexpr u32 SVC_GROUND_EXIT = 0x0107u;
    static constexpr u32 SVC_MOVE_ENTER = 0x0108u;
    static constexpr u32 SVC_MOVE_EXIT = 0x0109u;

    static constexpr u32 SVC_MASH = 0x010Au;
    static constexpr u32 SVC_BUFFCYCLE_RELOAD = 0x010Bu;
    static constexpr u32 SVC_BUFFCYCLE_TICK_0 = 0x010Cu;
    static constexpr u32 SVC_BUFFCYCLE_TICK_1 = 0x010Du;
    static constexpr u32 SVC_BALLISTA_ADD = 0x010Eu;
    static constexpr u32 SVC_PLCARRY_1 = 0x010Fu;
    static constexpr u32 SVC_PLCARRY_2 = 0x0110u;

    static constexpr u32 SVC_CRO_BASE = 0x0140u;
    static constexpr std::size_t CRO_SPEC_COUNT = 32;

    // Frame limiter precise-sleep tuning (Citra wakes svcSleepThread at exact CoreTiming ticks)
    static constexpr float LIMITER_MAX_SLEEP_MS = 200.0f;
    static constexpr s64 LIMITER_SPIN_MARGIN_NS = 5'000;
    static constexpr s64 LIMITER_MIN_SLEEP_NS = 10'000;

    // -------------------------------------------------------------------------
    // Verified 3DS MHXX v1.4.0 struct offsets
    // -------------------------------------------------------------------------
    static constexpr u32 SYS_STEP = 0x5Cu;
    static constexpr u32 SINGLETON_SLOTS = 0x14u; // sPlayer / sEnemy / sOtomo slot array

    // Common entity fields (uPlayer / uEnemy / uOtomo / uShell)
    static constexpr u32 ENT_STEP = 0x1Cu;
    static constexpr u32 ENT_AREA = 0x0CF4u;
    static constexpr u32 OWN_MFRAME = 0x298u;
    static constexpr u32 OWN_SPEED = 0x2A4u;

    // MhHitAtk
    static constexpr u32 AT_ALIVE = 0x05u;
    static constexpr u32 AT_HIT_MARK = 0x06u;
    static constexpr u32 AT_OWNER = 0x0Cu;
    static constexpr u32 AT_VIA = 0x10u;
    static constexpr u32 AT_FLAGS = 0x31u;
    static constexpr u32 AT_DELAY = 0x5Cu;
    static constexpr u32 AT_OPEN = 0x60u;
    static constexpr u32 AT_KIND = 0x6Du;

    // uPlayer / uOtomo / uEnemy pushout & input fields
    static constexpr u32 CH_PUSH_VEC = 0x0CE0u;  // vec3 pushout
    static constexpr u32 CH_PUSH_FLAG = 0x0CF0u; // u8 pushout active
    static constexpr u32 OT_INACTIVE = 0x1048u;  // uOtomo: u8 != 0 when inactive (3DS)
    static constexpr u32 PL_LOCAL = 0x104Cu;     // uPlayer: bit 0 = local player
    static constexpr u32 PL_HELD = 0x1074u;      // uPlayer: u16 held buttons
    static constexpr u32 PL_NEW = 0x1078u;       // uPlayer: u16 newly pressed buttons
    static constexpr u32 PL_STATE = 0x107Cu;     // uPlayer: u32 held buttons + stick dirs
    static constexpr u32 PL_STATE_REL = 0x1080u; // uPlayer: u32 released buttons + stick dirs
    static constexpr u32 PL_STATE_NEW = 0x1084u; // uPlayer: u32 newly pressed buttons + stick dirs
    static constexpr u32 PL_FLAGS = 0x10C4u;     // uPlayer: combo window flags
    static constexpr u32 PL_COMBO_CD = 0x10C8u;  // uPlayer: f32 combo window countdown

    static constexpr u32 EN_STATUS = 0x10A8u;      // uEnemy -> status block ptr
    static constexpr u32 ST_VEL = 0x10u;           // status: vec3 velocity (+0x14 = y)
    static constexpr u32 ST_ACC = 0x20u;           // status: vec3 accel (+0x24 = y)
    static constexpr u32 ST_POS = 0x40u;           // status: vec3 position (+0x44 = y)
    static constexpr u32 ST_NOTICE_RESET = 0x2BCu; // status: u8 noticing meter reset flag
    static constexpr u32 EN_PUSH_VEC = 0x0508u;    // status: vec3 pushout
    static constexpr u32 EN_PUSH_FLAG = 0x0518u;   // status: u8 pushout active

    // uShellPlw04_000 / uShellPlw10_000
    static constexpr u32 SH_STEP = 0x1Cu;
    static constexpr u32 SH_POS = 0x40u;
    static constexpr u32 SH_AGE = 0xFFCu;
    static constexpr u32 SH_AGE_WAS = 0x1000u;
    static constexpr u32 SH_HITS = 0x1258u;   // u8 on 3DS
    static constexpr u32 AR_VEL = 0xCB8u;     // f32[3]
    static constexpr u32 AR_SLOW = 0x1264u;   // f32
    static constexpr u32 AR_REARM = 0x108Cu;  // f32 (embedded atk0 + 0x5C)

    // Pad & mash bit masks (3DS MHXX)
    static constexpr u16 PAD_R = 0x0040u;
    static constexpr u16 PAD_FACE = 0x01B0u;
    static constexpr u16 PAD_XA = 0x0120u;
    static constexpr u32 MASH_BITS = 0x00FF05F0u;
    static constexpr u32 BUFFCYCLE_UNIT = 65536u;

    struct CodeSignature {
        VAddr addr;
        u32 word;
    };

    /// Minimal memory interface to support both Citra MemorySystem and offline unit tests.
    class MemoryView {
    public:
        virtual ~MemoryView() = default;
        virtual bool IsReadable(VAddr addr) const = 0;
        virtual u8 Read8(VAddr addr) = 0;
        virtual u16 Read16(VAddr addr) = 0;
        virtual u32 Read32(VAddr addr) = 0;
        virtual void Write8(VAddr addr, u8 value) = 0;
        virtual void Write16(VAddr addr, u16 value) = 0;
        virtual void Write32(VAddr addr, u32 value) = 0;
    };

    // -------------------------------------------------------------------------
    // Combat30 pure state machine types (ported from MHGURecomp combat30_core.h)
    // -------------------------------------------------------------------------
    struct C30AtkSlot {
        u32 at{};
        float delay{};
        float open{};
        float t{};
        u8 alive{};
        u8 managed{};
        u8 tick_on{1};
        u8 mid_start{};
    };

    enum class C30AtkAction : u8 {
        Bypass = 0,
        Tick,
        OffCancelOnly,
        OffHold,
    };

    struct C30PushClock {
        float t{};
        u8 active{};
    };

    enum class C30PushAction : u8 {
        Bypass = 0,
        Tick,
        Off,
    };

    struct C30PushSlot {
        u32 ent{};
        u32 aux{};
        u8 area{};
        std::array<float, 3> rem{};
        float rem_frames{};
    };

    enum class HateStepAction : u8 {
        Bypass = 0,
        Skip,
        RunWith2,
    };

    struct Grid {
        float age0{};
        float end{};
        float end30{};
        float off{};
    };

    struct PendingAtk {
        VAddr sp_frame{};
        u32 at{};
        int slot{};
        bool combat30{};
        bool restore_step{};
        u32 sys{};
        float saved_step{};
    };

    struct PendingPush {
        VAddr sp_frame{};
        float span{};
        float step{};
        bool is_tick{};
    };

    struct PendingStepRestore {
        VAddr sp_frame{};
        u32 en{};
        float saved_step{};
    };

    struct PendingHop {
        VAddr sp_frame{};
        u32 st{};
        float step{};
        float t{};
        float v{};
        float a{};
        float y0{};
    };

    struct PendingLift {
        VAddr sp_frame{};
        u32 st{};
        std::array<float, 3> acc{};
    };

    struct PendingW04 {
        VAddr sp_frame{};
        u32 shell{};
        float step{};
        std::array<float, 3> p0{};
        u8 hits{};
        int last_idx{};
        Grid grid{};
    };

    struct PendingW10 {
        VAddr sp_frame{};
        u32 shell{};
        float step{};
        float timer0{};
        std::array<float, 3> p0{};
        std::array<float, 3> v0{};
        Grid grid{};
    };

    MhxxFpsFixes();
    ~MhxxFpsFixes() = default;

    /// Returns the table of verified gameplay code.bin signature words for MHXX JP v1.4.0.
    static const std::vector<CodeSignature>& GetCodeSignatures();

    /// Returns the decoupled frame-limiter signature words for MHXX JP v1.4.0.
    static const std::vector<CodeSignature>& GetLimiterSignatures();

    /// Resets runtime state and activates hooks if the loaded game matches MHXX JP v1.4.0.
    void OnGameLoaded(u64 title_id, Memory::MemorySystem& memory);
    void OnGameLoaded(u64 title_id, MemoryView& memory);

    /// Registers virtual CRO hooks when LDR::RO loads a known MHXX monster module.
    void OnCroLoaded(std::string_view module_name, VAddr base_vaddr, Memory::MemorySystem& memory);
    void OnCroLoaded(std::string_view module_name, VAddr base_vaddr, MemoryView& memory);

    /// Removes virtual CRO hooks when LDR::RO unloads a CRO module.
    void OnCroUnloaded(VAddr base_vaddr);

    /// Clears all dynamic CRO hooks (called on LDR::RO Shutdown / Reset).
    void ClearCroHooks();

    /// Increments the emulated frame counter (called once per top-screen swap).
    void OnFrame();

    /// Deactivates built-in hooks if guest code (e.g. a 3GX plugin) patched any hooked entry.
    void CheckGuestCodeModified(Memory::MemorySystem& memory);
    void CheckGuestCodeModified(MemoryView& memory);

    /// Disables hooks and clears all runtime tracking tables.
    void Reset();

    [[nodiscard]] bool IsActive() const {
        return active || limiter_sleep_active;
    }

    [[nodiscard]] bool IsGameplayActive() const {
        return active;
    }

    [[nodiscard]] bool IsAtkStepEnabled() const {
        return active && (combat30_atk_enabled || atkstep_enabled);
    }

    [[nodiscard]] bool IsCombat30AtkEnabled() const {
        return active && combat30_atk_enabled;
    }

    [[nodiscard]] bool IsCombat30PushEnabled() const {
        return active && combat30_push_enabled;
    }

    [[nodiscard]] bool IsShellStepEnabled() const {
        return active && shellstep_enabled;
    }

    [[nodiscard]] bool IsLimiterSleepEnabled() const {
        return limiter_sleep_active && limiter_sleep_enabled;
    }

    [[nodiscard]] std::size_t ActiveCroHookCount() const {
        return active_cro_hooks.size();
    }

    [[nodiscard]] VAddr GetLoadedRoEm010Base() const {
        return cro_roEm010_base;
    }

    [[nodiscard]] VAddr GetLoadedRoEm069Base() const {
        return cro_roEm069_base;
    }

    [[nodiscard]] static std::optional<s64> ComputeLimiterSleepNs(float remaining_ms);
    void ApplyLimiterSleep(u32 r0_bits, u32& out_r0, u32& out_r1, VAddr& out_pc) const;

    /**
     * Virtual instruction fetch hook for Dynarmic/DynCom.
     * Returns an override instruction word for hooked code.bin/CRO sites and virtual trampolines,
     * or std::nullopt to fall back to normal guest memory fetch.
     */
    [[nodiscard]] std::optional<u32> ReadCode(VAddr vaddr) const;

    /**
     * Handles private hook SVCs (0x00F0..0x017F).
     * Returns true if the SVC was consumed by MhxxFpsFixes (caller must not forward to kernel).
     */
    bool HandleSvc(u32 swi, ARM_Interface& cpu, Memory::MemorySystem& memory);
    bool HandleSvc(u32 swi, ARM_Interface& cpu, MemoryView& mem);

    // -------------------------------------------------------------------------
    // Pure state machines & per-module helpers exposed for deterministic tests
    // -------------------------------------------------------------------------
    static C30AtkAction C30AtkStep(C30AtkSlot& s, bool seen_before, float step, u8 alive,
                                   float delay, float open, bool has_owner_motion, float mframe,
                                   float own_speed, bool* out_started = nullptr);
    static void C30AtkPost(C30AtkSlot& s, u32 at, u8 alive, float delay, float open);
    static C30PushAction C30PushClockStep(C30PushClock& clk, float step, float& out_span);
    static void C30PushSlotClear(C30PushSlot& slot);
    static bool C30PushSlotTake(C30PushSlot& slot, float step, std::array<float, 3>& out_apply);
    static bool C30PushSlotBegin(C30PushSlot& slot, u32 ent, u32 aux, u8 area,
                                 const std::array<float, 3>& vec, float span, float step,
                                 std::array<float, 3>& out_apply);

    // Legacy atkstep (fallback when combat30 B1 is disabled)
    bool ApplyAtkPre(u32 at, MemoryView& mem, int& out_slot);
    void ApplyAtkPost(u32 at, int slot, MemoryView& mem);

    // Combat30 B1 & B2
    C30AtkAction ApplyCombat30AtkPre(u32 at, MemoryView& mem, int& out_slot, u32& out_sys,
                                     float& out_saved_step);
    void ApplyCombat30AtkPost(u32 at, int slot, MemoryView& mem);
    [[nodiscard]] bool ShouldGateAtkActive(u32 at) const;
    C30PushAction ApplyCombat30PushStep(MemoryView& mem, float& out_span, float& out_step);
    void PushSnapshotAndSlice(float span, float step, MemoryView& mem);
    void PushEmitOfftickSlices(float step, MemoryView& mem);

    // Shellstep
    PendingW04 ApplyW04Pre(u32 shell, MemoryView& mem);
    void ApplyW04Post(const PendingW04& state, MemoryView& mem);
    PendingW10 ApplyW10Pre(u32 shell, MemoryView& mem);
    void ApplyW10Post(const PendingW10& state, MemoryView& mem);

    // P0: combowin & stageview
    void ApplyCombowinBegin(u32 pl, MemoryView& mem);
    [[nodiscard]] float ComputeCombowinTick(MemoryView& mem) const;
    void ApplyCombowinEnd(u32 pl, MemoryView& mem);
    void SetCombowinStrictForTesting(bool strict) {
        combowin_strict = strict;
    }
    [[nodiscard]] bool ShouldSkipStageviewPush(u32 state_addr, MemoryView& mem) const;

    // P1: emstall, hatestep, emjump, emturn, emtimer
    [[nodiscard]] float ComputeEmstallScale(u32 en, MemoryView& mem) const;
    HateStepAction ApplyHateStepPre(u32 en, bool is_notice, MemoryView& mem, float& out_step);
    void ApplyEmjumpPos(u32 status_base, int axis, float jerk, MemoryView& mem) const;
    void ApplyEmjumpVel(u32 status_base, int axis, float jerk, MemoryView& mem) const;
    void ApplyEmjumpAcc(u32 status_base, int axis, float jerk, MemoryView& mem) const;
    void ApplyEmjumpLaunch(u32 status_base, u32 en, float v_in, MemoryView& mem) const;
    PendingHop ApplyPlesiothHopPre(u32 en, MemoryView& mem);
    void ApplyPlesiothHopPost(const PendingHop& hop, u32 lifted_result, MemoryView& mem) const;
    bool ApplySeltasLiftPre(u32 en, MemoryView& mem, PendingLift& out_lift) const;
    void ApplySeltasLiftPost(const PendingLift& lift, MemoryView& mem) const;
    float ComputeEmturnDiv(u32 en, float a, float b, float half_step);
    float ComputeEmturnPerUpdate(u32 en, float a, float b, MemoryView& mem);
    [[nodiscard]] float ComputeEmtimerSub(u32 en, float lhs, float rhs, MemoryView& mem) const;

    // P2: mashrate, buffcycle, ballista, plcarry
    u32 ApplyMashRate(u32 pl, MemoryView& mem);
    [[nodiscard]] u32 ComputeBuffcycleReload() const;
    [[nodiscard]] u32 ComputeBuffcycleTick(MemoryView& mem) const;
    float ComputeBallistaAimAdd(u32 pl, float aim, float add, MemoryView& mem);
    [[nodiscard]] float ComputePlcarryPush(u32 pl, MemoryView& mem) const;

private:
    static constexpr u32 MakeArmBranch(VAddr from, VAddr to) {
        const s32 delta = static_cast<s32>(to) - static_cast<s32>(from + 8u);
        return 0xEA000000u | (static_cast<u32>(delta >> 2) & 0x00FFFFFFu);
    }

    static constexpr u32 MakeArmSvc(u32 imm24) {
        return 0xEF000000u | (imm24 & 0x00FFFFFFu);
    }

    struct ActiveCroHook {
        VAddr vaddr{};
        VAddr cro_base{};
        u32 spec_index{};
    };

    void ClearState();
    void RecomputeCroRange();
    [[nodiscard]] float ReadSystemStep(MemoryView& mem) const;
    [[nodiscard]] float EmjumpStepS(MemoryView& mem) const;
    [[nodiscard]] bool OwnerHasMotion(u32 owner, u8 kind, MemoryView& mem) const;
    [[nodiscard]] int C30AtkFind(u32 at) const;
    void PushClearAllSlots();
    float EmturnCarryFor(u32 en, float add, bool keep);
    float* BallistaCarryOf(u32 pl, bool make);

    static float ReadF32(MemoryView& mem, VAddr addr);
    static void WriteF32(MemoryView& mem, VAddr addr, float value);
    static float GetFloatReg(const ARM_Interface& cpu, int index);
    static void SetFloatReg(ARM_Interface& cpu, int index, float value);

    Grid GridBefore(u32 shell, float step, float due, MemoryView& mem);
    void GridAfter(u32 shell, const Grid& g, MemoryView& mem);

    int HeldSlot(u32 shell) const;
    int LastSlot(u32 shell) const;
    int ArrowSlot(u32 shell) const;

    bool active{false};
    bool limiter_sleep_active{false};

    // Feature toggles (all enabled by default when MHXX JP v1.4.0 matches)
    bool combat30_atk_enabled{true};
    bool combat30_push_enabled{true};
    bool push_smooth_enabled{true};
    bool atkstep_enabled{false}; // Legacy fallback if combat30 B1 is disabled
    bool shellstep_enabled{true};
    bool limiter_sleep_enabled{true};
    bool combowin_enabled{true};
    bool combowin_strict{false};
    bool stageview_enabled{true};
    bool emstall_enabled{true};
    bool emjump_enabled{true};
    bool emturn_enabled{true};
    bool emtimer_enabled{true};
    bool hatestep_enabled{true};
    bool noticestep_enabled{true};
    bool mashrate_enabled{true};
    bool buffcycle_enabled{true};
    bool ballista_enabled{true};
    bool plcarry_enabled{true};

    // Emulated frame counter (starts at 1 so frame_counter - 1 never underflows)
    u64 frame_counter{1};

    // Dynamic CRO hook table
    std::vector<ActiveCroHook> active_cro_hooks;
    std::array<VAddr, CRO_SPEC_COUNT> cro_hook_vaddr{};
    VAddr cro_min_vaddr{0};
    VAddr cro_max_vaddr{0};
    VAddr cro_roEm010_base{0};
    VAddr cro_roEm069_base{0};

    // Legacy atkstep state
    static constexpr int ATK_SLOTS = 256;
    struct SeenAtk {
        u32 at{};
        float delay{};
        float open{};
    };
    std::array<SeenAtk, ATK_SLOTS> seen_atk{};
    u32 seen_atk_next{0};

    // Combat30 B1 & B2 state
    static constexpr int MAX_PL = 4;
    static constexpr int MAX_EN = 10;
    static constexpr int MAX_OT = 4;
    std::array<C30AtkSlot, ATK_SLOTS> c30_atk{};
    u32 c30_atk_next{0};
    C30PushClock push_clk{};
    std::array<C30PushSlot, MAX_PL> push_pl{};
    std::array<C30PushSlot, MAX_EN> push_en{};
    std::array<C30PushSlot, MAX_OT> push_ot{};

    // Combowin state
    u32 combo_last_pl{0};
    u16 combo_last_held{0};
    u16 combo_waiting{0};
    u16 combo_last_multi{0};
    u16 combo_leftover{0};
    float combo_waited{0.0f};
    bool combo_stop{false};
    u32 combo_active_pl{0};
    u16 combo_saved_word{0};

    // Hatestep state
    static constexpr int HATE_SLOTS = 32;
    struct HateSlot {
        u32 en{};
        u64 seen{};
        float t{};
    };
    std::array<HateSlot, HATE_SLOTS> hate_slots{};
    std::array<HateSlot, HATE_SLOTS> notice_slots{};

    // Emjump Plesioth hop state
    static constexpr int HOP_SLOTS = 4;
    struct HopSlot {
        u32 st{};
        float t{};
        float v{};
    };
    std::array<HopSlot, HOP_SLOTS> hop_slots{};

    // Emturn fractional carry state
    static constexpr int TURN_SLOTS = 8;
    struct TurnCarry {
        u32 en{};
        float frac{};
    };
    std::array<TurnCarry, TURN_SLOTS> turn_carry{};
    u32 turn_carry_next{0};

    // Mashrate state
    static constexpr int MASH_SLOTS = 4;
    struct MashSlot {
        u32 pl{};
        u32 state{};
        u64 update{};
        float t{};
        bool got{};
    };
    std::array<MashSlot, MASH_SLOTS> mash_slots{};

    // Ballista fractional carry state
    static constexpr int BALLISTA_SLOTS = 4;
    struct BallistaCarry {
        u32 pl{};
        float frac{};
    };
    std::array<BallistaCarry, BALLISTA_SLOTS> ballista_carry{};
    u32 ballista_carry_next{0};

    // Shellstep state
    static constexpr int MAX_HELD = 16;
    struct HeldShell {
        u32 shell{};
        float left{};
    };
    struct LastShell {
        u32 shell{};
        float age{};
    };
    struct ArrowState {
        u32 shell{};
        float since{};
        float slow_from{};
        float hit_at{};
        float after{};
        float after_slowed{};
        bool slowed{};
    };
    std::array<HeldShell, MAX_HELD> held_shells{};
    std::array<LastShell, MAX_HELD> last_shells{};
    std::array<ArrowState, MAX_HELD> arrows{};
    float arrow_factor{1.0f};

    // Per-call host-side state matched against guest stack frame SP
    static constexpr std::size_t MAX_PENDING = 64;
    std::vector<PendingAtk> pending_atk;
    std::vector<PendingPush> pending_push;
    std::vector<PendingStepRestore> pending_hate;
    std::vector<PendingStepRestore> pending_notice;
    std::vector<PendingHop> pending_hop;
    std::vector<PendingLift> pending_lift;
    std::vector<PendingW04> pending_w04;
    std::vector<PendingW10> pending_w10;
};

} // namespace Core
