// Copyright 2026 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include "common/logging/log.h"
#include "core/arm/arm_interface.h"
#include "core/hle/mhxx_fps_fixes.h"
#include "core/memory.h"

namespace Core {

namespace {

constexpr u8 KIND_HUNTER = 1;
constexpr u8 KIND_MONSTER = 2;
constexpr float SWITCH_STEP = 2.0f;
// Guard against tiny floating-point jitter below 2.0f at native 30 FPS.
constexpr float HIGH_FPS_MAX_STEP = 1.99f;
constexpr float HIGH_FPS_MAX_HALF_STEP = 0.995f;
constexpr float C30_FIRE_EPS = 0.01f;
constexpr float STOP_FRAMES = 2.0f;
constexpr float HIT_FLIGHT = 4.0f;
constexpr float EPS = 0.001f;
constexpr float COMBO_WAIT_STEP = 2.0f;
constexpr float BALLISTA_AIM_MAX = 100.0f;
constexpr u32 CPSR_THUMB_BIT = 1u << 5;

bool IsEnvEnabled(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && value[0] == '1' && value[1] == '\0';
}

bool IsEnvDisabledZero(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && value[0] == '0' && value[1] == '\0';
}

int PopCount16(u16 x) {
    int count = 0;
    while (x != 0u) {
        x &= static_cast<u16>(x - 1u);
        ++count;
    }
    return count;
}

class CitraMemoryView final : public MhxxFpsFixes::MemoryView {
public:
    explicit CitraMemoryView(Memory::MemorySystem& memory_) : memory(memory_) {}

    bool IsReadable(VAddr addr) const override {
        return memory.GetPointer(addr) != nullptr;
    }

    u8 Read8(VAddr addr) override {
        return memory.Read8(addr);
    }

    u16 Read16(VAddr addr) override {
        return memory.Read16(addr);
    }

    u32 Read32(VAddr addr) override {
        return memory.Read32(addr);
    }

    void Write8(VAddr addr, u8 value) override {
        memory.Write8(addr, value);
    }

    void Write16(VAddr addr, u16 value) override {
        memory.Write16(addr, value);
    }

    void Write32(VAddr addr, u32 value) override {
        memory.Write32(addr, value);
    }

private:
    Memory::MemorySystem& memory;
};

enum class CroHookKind : u8 {
    EmjumpPos,
    EmjumpVel,
    EmjumpAcc,
    EmjumpLaunch,
    EmturnDiv,
    EmturnPerUpdate,
    EmtimerSub,
};

struct CroHookSpec {
    std::string_view module_name;
    u32 offset;
    u32 orig_word;
    CroHookKind kind;
    u8 base_reg; // Status ptr (emjump) or monster ptr (emturn/emtimer)
    u8 dst_sreg; // Output VFP s-reg (emturn/emtimer)
    u8 lhs_sreg; // LHS VFP s-reg (emturn/emtimer)
    u8 rhs_sreg; // RHS VFP s-reg (emturn/emtimer)
    s8 axis;     // 0=x, 1=y, 2=z (emjump)
    float jerk;  // -0.2f or 0.0f (emjump)
};

// Verified 3DS MHXX v1.4.0 CRO mid-function hook table (32 specs across 6 monster CROs).
// Plus roEm010 / roEm069 base addresses tracked for code.bin FN_GROUND / FN_MOVE LR checks.
constexpr std::array<CroHookSpec, MhxxFpsFixes::CRO_SPEC_COUNT> CRO_HOOK_SPECS{{
    // Uroktor (roEms040) 7:44 ground launch
    {"roEms040", 0x1400u, 0xED800A05u, CroHookKind::EmjumpLaunch, 0, 0, 0, 0, 1, 0.0f},

    // Arzuros / Lagombi / Volvidon (roEm060) Block 1: Volvidon body press rising
    {"roEm060", 0x9D1Cu, 0xED820A10u, CroHookKind::EmjumpPos, 2, 0, 0, 0, 0, 0.0f},
    {"roEm060", 0x9D30u, 0xED800A11u, CroHookKind::EmjumpPos, 0, 0, 0, 0, 1, -0.2f},
    {"roEm060", 0x9D44u, 0xED800A12u, CroHookKind::EmjumpPos, 0, 0, 0, 0, 2, 0.0f},
    {"roEm060", 0x9D58u, 0xED800A04u, CroHookKind::EmjumpVel, 0, 0, 0, 0, 0, 0.0f},
    {"roEm060", 0x9D6Cu, 0xED800A05u, CroHookKind::EmjumpVel, 0, 0, 0, 0, 1, -0.2f},
    {"roEm060", 0x9D80u, 0xED800A06u, CroHookKind::EmjumpVel, 0, 0, 0, 0, 2, 0.0f},
    {"roEm060", 0x9D90u, 0xED800A09u, CroHookKind::EmjumpAcc, 0, 0, 0, 0, 1, -0.2f},

    // roEm060 Block 2: Volvidon body press falling
    {"roEm060", 0x9E10u, 0xED820A10u, CroHookKind::EmjumpPos, 2, 0, 0, 0, 0, 0.0f},
    {"roEm060", 0x9E24u, 0xED800A11u, CroHookKind::EmjumpPos, 0, 0, 0, 0, 1, -0.2f},
    {"roEm060", 0x9E38u, 0xED800A12u, CroHookKind::EmjumpPos, 0, 0, 0, 0, 2, 0.0f},
    {"roEm060", 0x9E4Cu, 0xED800A04u, CroHookKind::EmjumpVel, 0, 0, 0, 0, 0, 0.0f},
    {"roEm060", 0x9E60u, 0xED800A05u, CroHookKind::EmjumpVel, 0, 0, 0, 0, 1, -0.2f},
    {"roEm060", 0x9E74u, 0xED800A06u, CroHookKind::EmjumpVel, 0, 0, 0, 0, 2, 0.0f},
    {"roEm060", 0x9E84u, 0xED800A09u, CroHookKind::EmjumpAcc, 0, 0, 0, 0, 1, -0.2f},

    // roEm060 Block 3: Bear hop 1 (vertical)
    {"roEm060", 0x9F70u, 0xEDC20A11u, CroHookKind::EmjumpPos, 2, 0, 0, 0, 1, -0.2f},
    {"roEm060", 0x9F84u, 0xEDC00A05u, CroHookKind::EmjumpVel, 0, 0, 0, 0, 1, -0.2f},
    {"roEm060", 0x9F94u, 0xEDC00A09u, CroHookKind::EmjumpAcc, 0, 0, 0, 0, 1, -0.2f},

    // roEm060 Block 4: Bear hop 2 (vertical)
    {"roEm060", 0x9FDCu, 0xED820A11u, CroHookKind::EmjumpPos, 2, 0, 0, 0, 1, -0.2f},
    {"roEm060", 0x9FF0u, 0xED800A05u, CroHookKind::EmjumpVel, 0, 0, 0, 0, 1, -0.2f},
    {"roEm060", 0xA000u, 0xED800A09u, CroHookKind::EmjumpAcc, 0, 0, 0, 0, 1, -0.2f},

    // Zinogre (roEm057) jump (no jerk, status ptr in r1)
    {"roEm057", 0x6070u, 0xED810A10u, CroHookKind::EmjumpPos, 1, 0, 0, 0, 0, 0.0f},
    {"roEm057", 0x6080u, 0xED810A11u, CroHookKind::EmjumpPos, 1, 0, 0, 0, 1, 0.0f},
    {"roEm057", 0x6090u, 0xED810A12u, CroHookKind::EmjumpPos, 1, 0, 0, 0, 2, 0.0f},
    {"roEm057", 0x60A4u, 0xED810A04u, CroHookKind::EmjumpVel, 1, 0, 0, 0, 0, 0.0f},
    {"roEm057", 0x60B4u, 0xED810A05u, CroHookKind::EmjumpVel, 1, 0, 0, 0, 1, 0.0f},
    {"roEm057", 0x60C8u, 0xED810A06u, CroHookKind::EmjumpVel, 1, 0, 0, 0, 2, 0.0f},

    // Duramboros (roEm055) 7:32 step-div turn: vdiv.f32 s1, s2, s0 (en = r4)
    {"roEm055", 0x4210u, 0xEEC10A00u, CroHookKind::EmturnDiv, 4, 1, 2, 0, 0, 0.0f},

    // Akantor (roEm033) 7:0 / 7:36 quarter turn: vdiv.f32 s2, s1, s0 (en = r4)
    {"roEm033", 0x2A20u, 0xEE801A80u, CroHookKind::EmturnPerUpdate, 4, 2, 1, 0, 0, 0.0f},

    // Duramboros (roEm055) 20-wait timer: vsub.f32 s1, s1, s2 (en = r4)
    {"roEm055", 0x9F34u, 0xEE700AC1u, CroHookKind::EmtimerSub, 4, 1, 1, 2, 0, 0.0f},

    // Duramboros (roEm055) 90-wait timer: vsub.f32 s0, s0, s1 (en = r5; r4 = r5 + 0x1000)
    {"roEm055", 0xB648u, 0xEE300A60u, CroHookKind::EmtimerSub, 5, 0, 0, 1, 0, 0.0f},

    // roEms004 staggered motion-resume delay: vsub.f32 s3, s2, s1 (en = r4)
    {"roEms004", 0x0E58u, 0xEE711A60u, CroHookKind::EmtimerSub, 4, 3, 2, 1, 0, 0.0f},
}};

} // namespace

const std::vector<MhxxFpsFixes::CodeSignature>& MhxxFpsFixes::GetCodeSignatures() {
    static const std::vector<CodeSignature> signatures{
        {FN_ATK_UPDATE, ORIG_ATK_WORD0},
        {FN_ATK_UPDATE + 4u, ORIG_ATK_WORD1},
        {FN_ATK_ACTIVE, ORIG_ATK_ACTIVE_WORD0},
        {FN_ATK_ACTIVE + 4u, ORIG_ATK_ACTIVE_WORD1},
        {FN_W04_UPDATE, ORIG_W04_WORD0},
        {FN_W04_UPDATE + 4u, ORIG_W04_WORD1},
        {FN_W10_UPDATE, ORIG_W10_WORD0},
        {FN_W10_UPDATE + 4u, ORIG_W10_WORD1},
        {FN_COMBOWIN_BEGIN, ORIG_COMBOWIN_BEGIN_WORD},
        {FN_COMBOWIN_TICK, ORIG_COMBOWIN_TICK_WORD},
        {FN_COMBOWIN_END, ORIG_COMBOWIN_END_WORD},
        {FN_STAGEVIEW_PUSH, ORIG_STAGEVIEW_PUSH_WORD},
        {FN_SPUSH_UPDATE, ORIG_SPUSH_WORD0},
        {FN_SPUSH_UPDATE + 4u, ORIG_SPUSH_WORD1},
        {FN_SPUSH_CLEAR, ORIG_SPUSH_CLEAR_WORD0},
        {FN_SPUSH_CLEAR + 4u, ORIG_SPUSH_CLEAR_WORD1},
        {FN_EMSTALL_1, ORIG_EMSTALL_1_WORD},
        {FN_EMSTALL_2, ORIG_EMSTALL_2_WORD},
        {FN_EMSTALL_3, ORIG_EMSTALL_3_WORD},
        {FN_HATE, ORIG_HATE_WORD0},
        {FN_HATE + 4u, ORIG_HATE_WORD1},
        {FN_NOTICE, ORIG_NOTICE_WORD0},
        {FN_NOTICE + 4u, ORIG_NOTICE_WORD1},
        {FN_GROUND, ORIG_GROUND_WORD0},
        {FN_GROUND + 4u, ORIG_GROUND_WORD1},
        {FN_MOVE, ORIG_MOVE_WORD0},
        {FN_MOVE + 4u, ORIG_MOVE_WORD1},
        {FN_MASH, ORIG_MASH_WORD0},
        {FN_MASH + 4u, ORIG_MASH_WORD1},
        {FN_BUFFCYCLE_RELOAD, ORIG_BUFFCYCLE_RELOAD_WORD},
        {FN_BUFFCYCLE_TICK_0, ORIG_BUFFCYCLE_TICK_WORD},
        {FN_BUFFCYCLE_TICK_1, ORIG_BUFFCYCLE_TICK_WORD},
        {FN_BALLISTA_ADD, ORIG_BALLISTA_ADD_WORD},
        {FN_PLCARRY_1, ORIG_PLCARRY_1_WORD},
        {FN_PLCARRY_2, ORIG_PLCARRY_2_WORD},
    };
    return signatures;
}

const std::vector<MhxxFpsFixes::CodeSignature>& MhxxFpsFixes::GetLimiterSignatures() {
    static const std::vector<CodeSignature> signatures{
        {FN_LIMITER_CMP, ORIG_LIMITER_WORD0},
        {FN_LIMITER_CMP + 4u, ORIG_LIMITER_WORD1},
        {FN_LIMITER_SLEEP_CALL, ORIG_LIMITER_SLEEP_WORD},
    };
    return signatures;
}

MhxxFpsFixes::MhxxFpsFixes() {
    const bool no_combat30 = IsEnvEnabled("CITRA_NO_MHXX_COMBAT30");
    const bool no_atkstep = IsEnvEnabled("CITRA_NO_MHXX_ATKSTEP");
    const bool legacy_atk = IsEnvEnabled("CITRA_MHXX_ATKSTEP_LEGACY");

    combat30_atk_enabled =
        !no_combat30 && !IsEnvEnabled("CITRA_NO_MHXX_ATK30") && !no_atkstep && !legacy_atk;
    atkstep_enabled = !combat30_atk_enabled && !no_atkstep;
    combat30_push_enabled = !no_combat30 && !IsEnvEnabled("CITRA_NO_MHXX_PUSHSTEP");
    push_smooth_enabled = !IsEnvDisabledZero("CITRA_MHXX_PUSHSTEP_SMOOTH");

    shellstep_enabled = !IsEnvEnabled("CITRA_NO_MHXX_SHELLSTEP");
    limiter_sleep_enabled = !IsEnvEnabled("CITRA_NO_MHXX_LIMITER");

    combowin_enabled = !IsEnvEnabled("CITRA_NO_MHXX_COMBOWIN");
    combowin_strict = IsEnvEnabled("CITRA_MHXX_COMBOWIN_STRICT");
    stageview_enabled = !IsEnvEnabled("CITRA_NO_MHXX_STAGEVIEW");

    emstall_enabled = !IsEnvEnabled("CITRA_NO_MHXX_EMSTALL");
    emjump_enabled = !IsEnvEnabled("CITRA_NO_MHXX_EMJUMP");
    emturn_enabled = !IsEnvEnabled("CITRA_NO_MHXX_EMTURN");
    emtimer_enabled = !IsEnvEnabled("CITRA_NO_MHXX_EMTIMER");
    hatestep_enabled = !IsEnvEnabled("CITRA_NO_MHXX_HATESTEP");
    noticestep_enabled = !IsEnvEnabled("CITRA_NO_MHXX_NOTICESTEP");

    mashrate_enabled = !IsEnvEnabled("CITRA_NO_MHXX_MASHRATE");
    buffcycle_enabled = !IsEnvEnabled("CITRA_NO_MHXX_BUFFCYCLE");
    ballista_enabled = !IsEnvEnabled("CITRA_NO_MHXX_BALLISTA");
    plcarry_enabled = !IsEnvEnabled("CITRA_NO_MHXX_PLCARRY");
}

void MhxxFpsFixes::ClearState() {
    frame_counter = 1;
    ClearCroHooks();

    seen_atk.fill({});
    seen_atk_next = 0;

    c30_atk.fill({});
    c30_atk_next = 0;
    push_clk = {};
    PushClearAllSlots();

    combo_last_pl = 0;
    combo_last_held = 0;
    combo_waiting = 0;
    combo_last_multi = 0;
    combo_leftover = 0;
    combo_waited = 0.0f;
    combo_stop = false;
    combo_active_pl = 0;
    combo_saved_word = 0;

    hate_slots.fill({});
    notice_slots.fill({});
    hop_slots.fill({});
    turn_carry.fill({});
    turn_carry_next = 0;
    mash_slots.fill({});
    ballista_carry.fill({});
    ballista_carry_next = 0;

    held_shells.fill({});
    last_shells.fill({});
    arrows.fill({});
    arrow_factor = 1.0f;

    pending_atk.clear();
    pending_push.clear();
    pending_hate.clear();
    pending_notice.clear();
    pending_hop.clear();
    pending_lift.clear();
    pending_w04.clear();
    pending_w10.clear();
}

void MhxxFpsFixes::ClearCroHooks() {
    active_cro_hooks.clear();
    cro_hook_vaddr.fill(0u);
    cro_min_vaddr = 0u;
    cro_max_vaddr = 0u;
    cro_roEm010_base = 0u;
    cro_roEm069_base = 0u;
}

void MhxxFpsFixes::RecomputeCroRange() {
    if (active_cro_hooks.empty()) {
        cro_min_vaddr = 0u;
        cro_max_vaddr = 0u;
        return;
    }
    VAddr lo = active_cro_hooks.front().vaddr;
    VAddr hi = lo;
    for (const auto& hook : active_cro_hooks) {
        lo = std::min(lo, hook.vaddr);
        hi = std::max(hi, hook.vaddr);
    }
    cro_min_vaddr = lo;
    cro_max_vaddr = hi;
}

void MhxxFpsFixes::Reset() {
    active = false;
    limiter_sleep_active = false;
    ClearState();
}

void MhxxFpsFixes::OnFrame() {
    ++frame_counter;
}

void MhxxFpsFixes::OnGameLoaded(u64 title_id, Memory::MemorySystem& memory) {
    CitraMemoryView view{memory};
    OnGameLoaded(title_id, view);
}

void MhxxFpsFixes::OnGameLoaded(u64 title_id, MemoryView& memory) {
    Reset();

    if (title_id != MHXX_JP_TITLE_ID) {
        return;
    }

    const bool any_gameplay_enabled =
        combat30_atk_enabled || combat30_push_enabled || atkstep_enabled || shellstep_enabled ||
        combowin_enabled || stageview_enabled || emstall_enabled || emjump_enabled ||
        emturn_enabled || emtimer_enabled || hatestep_enabled || noticestep_enabled ||
        mashrate_enabled || buffcycle_enabled || ballista_enabled || plcarry_enabled;
    if (!any_gameplay_enabled && !limiter_sleep_enabled) {
        LOG_INFO(Core, "MHXX 60fps gameplay fixes disabled via environment variables");
        return;
    }

    for (const auto& sig : GetCodeSignatures()) {
        if (!memory.IsReadable(sig.addr)) {
            LOG_WARNING(Core,
                        "MHXX detected (title {:016X}), but code address 0x{:08X} is not mapped",
                        title_id, sig.addr);
            return;
        }
        const u32 actual = memory.Read32(sig.addr);
        if (actual != sig.word) {
            LOG_WARNING(Core,
                        "MHXX title {:016X} code signature mismatch at 0x{:08X} "
                        "(got {:08X}, expected {:08X} for JP v1.4.0); 60fps gameplay fixes inactive",
                        title_id, sig.addr, actual, sig.word);
            return;
        }
    }

    active = any_gameplay_enabled;

    if (limiter_sleep_enabled) {
        bool limiter_ok = true;
        for (const auto& sig : GetLimiterSignatures()) {
            if (!memory.IsReadable(sig.addr) || memory.Read32(sig.addr) != sig.word) {
                LOG_INFO(Core,
                         "MHXX limiter sleep signature mismatch at 0x{:08X}; "
                         "disabling limiter sleep only (gameplay hooks remain active)",
                         sig.addr);
                limiter_ok = false;
                break;
            }
        }
        limiter_sleep_active = limiter_ok;
    }

    LOG_INFO(Core,
             "MHXX JP v1.4.0 60fps gameplay fixes activated "
             "(P0: combowin={}, stageview={}; "
             "P1: combat30_atk={}, combat30_push={}, push_smooth={}, atkstep_legacy={}, "
             "emstall={}, emjump={}, emturn={}, emtimer={}, hatestep={}, noticestep={}; "
             "P2: mashrate={}, buffcycle={}, ballista={}, plcarry={}; "
             "shellstep={}, limiter_sleep={})",
             combowin_enabled, stageview_enabled, combat30_atk_enabled, combat30_push_enabled,
             push_smooth_enabled, atkstep_enabled, emstall_enabled, emjump_enabled, emturn_enabled,
             emtimer_enabled, hatestep_enabled, noticestep_enabled, mashrate_enabled,
             buffcycle_enabled, ballista_enabled, plcarry_enabled, shellstep_enabled,
             limiter_sleep_active);
}

void MhxxFpsFixes::OnCroLoaded(std::string_view module_name, VAddr base_vaddr,
                               Memory::MemorySystem& memory) {
    CitraMemoryView view{memory};
    OnCroLoaded(module_name, base_vaddr, view);
}

void MhxxFpsFixes::OnCroLoaded(std::string_view module_name, VAddr base_vaddr, MemoryView& memory) {
    if (!active || base_vaddr == 0u) {
        return;
    }

    // Remove any stale entries at this base (e.g. idempotent reload or savestate sync)
    OnCroUnloaded(base_vaddr);

    if (module_name == "roEm010") {
        if (emjump_enabled && memory.IsReadable(base_vaddr + RO_EM010_BL_HOP_OFF) &&
            memory.Read32(base_vaddr + RO_EM010_BL_HOP_OFF) == RO_EM010_ORIG_BL) {
            cro_roEm010_base = base_vaddr;
            LOG_INFO(Core, "MHXX CRO hook registered: roEm010 @ 0x{:08X} (Plesioth hop)",
                     base_vaddr);
        }
        return;
    }
    if (module_name == "roEm069") {
        if (emjump_enabled && memory.IsReadable(base_vaddr + RO_EM069_BL_LIFT_OFF) &&
            memory.Read32(base_vaddr + RO_EM069_BL_LIFT_OFF) == RO_EM069_ORIG_BL) {
            cro_roEm069_base = base_vaddr;
            LOG_INFO(Core, "MHXX CRO hook registered: roEm069 @ 0x{:08X} (Seltas Queen lift)",
                     base_vaddr);
        }
        return;
    }

    std::size_t added = 0;
    for (u32 i = 0; i < static_cast<u32>(CRO_HOOK_SPECS.size()); ++i) {
        const auto& spec = CRO_HOOK_SPECS[i];
        if (spec.module_name != module_name) {
            continue;
        }
        const bool enabled = (spec.kind == CroHookKind::EmturnDiv ||
                              spec.kind == CroHookKind::EmturnPerUpdate)
                                 ? emturn_enabled
                             : (spec.kind == CroHookKind::EmtimerSub) ? emtimer_enabled
                                                                      : emjump_enabled;
        if (!enabled) {
            continue;
        }

        const VAddr vaddr = base_vaddr + spec.offset;
        if (!memory.IsReadable(vaddr)) {
            LOG_WARNING(Core, "MHXX CRO {} +0x{:X} (0x{:08X}) not readable; skipping hook",
                        module_name, spec.offset, vaddr);
            continue;
        }
        const u32 actual = memory.Read32(vaddr);
        if (actual != spec.orig_word) {
            LOG_WARNING(Core,
                        "MHXX CRO {} +0x{:X} signature mismatch (got {:08X}, expected {:08X}); "
                        "skipping hook",
                        module_name, spec.offset, actual, spec.orig_word);
            continue;
        }

        active_cro_hooks.push_back(ActiveCroHook{vaddr, base_vaddr, i});
        cro_hook_vaddr[i] = vaddr;
        ++added;
    }

    if (added > 0) {
        RecomputeCroRange();
        LOG_INFO(Core, "MHXX CRO hooks registered: {} @ 0x{:08X} ({} sites)", module_name,
                 base_vaddr, added);
    }
}

void MhxxFpsFixes::OnCroUnloaded(VAddr base_vaddr) {
    if (base_vaddr == 0u) {
        return;
    }
    if (cro_roEm010_base == base_vaddr) {
        cro_roEm010_base = 0u;
    }
    if (cro_roEm069_base == base_vaddr) {
        cro_roEm069_base = 0u;
    }

    const auto prev_size = active_cro_hooks.size();
    active_cro_hooks.erase(
        std::remove_if(active_cro_hooks.begin(), active_cro_hooks.end(),
                       [&](const ActiveCroHook& hook) {
                           if (hook.cro_base == base_vaddr) {
                               if (hook.spec_index < CRO_SPEC_COUNT &&
                                   cro_hook_vaddr[hook.spec_index] == hook.vaddr) {
                                   cro_hook_vaddr[hook.spec_index] = 0u;
                               }
                               return true;
                           }
                           return false;
                       }),
        active_cro_hooks.end());

    if (active_cro_hooks.size() != prev_size) {
        RecomputeCroRange();
    }
}

void MhxxFpsFixes::CheckGuestCodeModified(Memory::MemorySystem& memory) {
    if (!active && !limiter_sleep_active) {
        return;
    }
    CitraMemoryView view{memory};
    CheckGuestCodeModified(view);
}

void MhxxFpsFixes::CheckGuestCodeModified(MemoryView& memory) {
    if (!active && !limiter_sleep_active) {
        return;
    }
    if (active) {
        for (const auto& sig : GetCodeSignatures()) {
            if (!memory.IsReadable(sig.addr) || memory.Read32(sig.addr) != sig.word) {
                LOG_INFO(Core,
                         "MHXX built-in 60fps hooks deactivated: guest code modified at 0x{:08X} "
                         "(yielding to 3GX plugin or external patch)",
                         sig.addr);
                Reset();
                return;
            }
        }
    }
    if (limiter_sleep_active) {
        for (const auto& sig : GetLimiterSignatures()) {
            if (!memory.IsReadable(sig.addr) || memory.Read32(sig.addr) != sig.word) {
                LOG_INFO(Core,
                         "MHXX limiter sleep hook deactivated: guest code modified at 0x{:08X} "
                         "(gameplay hooks remain active)",
                         sig.addr);
                limiter_sleep_active = false;
                break;
            }
        }
    }
}

// -----------------------------------------------------------------------------
// Frame limiter precise sleep
// -----------------------------------------------------------------------------

std::optional<s64> MhxxFpsFixes::ComputeLimiterSleepNs(float remaining_ms) {
    if (!std::isfinite(remaining_ms) || remaining_ms > LIMITER_MAX_SLEEP_MS) {
        return std::nullopt;
    }
    if (remaining_ms <= 0.0f) {
        return 0;
    }
    const s64 remaining_ns = static_cast<s64>(static_cast<double>(remaining_ms) * 1'000'000.0);
    if (remaining_ns <= LIMITER_SPIN_MARGIN_NS + LIMITER_MIN_SLEEP_NS) {
        return 0;
    }
    return remaining_ns - LIMITER_SPIN_MARGIN_NS;
}

void MhxxFpsFixes::ApplyLimiterSleep(u32 r0_bits, u32& out_r0, u32& out_r1, VAddr& out_pc) const {
    if (!limiter_sleep_enabled) {
        out_pc = TRAMP_LIM_EXEC;
        return;
    }
    float remaining_ms = 0.0f;
    std::memcpy(&remaining_ms, &r0_bits, sizeof(remaining_ms));
    const auto sleep_ns = ComputeLimiterSleepNs(remaining_ms);
    if (!sleep_ns.has_value()) {
        out_pc = TRAMP_LIM_EXEC;
        return;
    }
    if (*sleep_ns <= 0) {
        out_pc = FN_LIMITER_SPIN_CHECK;
        return;
    }
    const u64 ns = static_cast<u64>(*sleep_ns);
    out_r0 = static_cast<u32>(ns & 0xFFFFFFFFu);
    out_r1 = static_cast<u32>(ns >> 32u);
    out_pc = FN_LIMITER_SLEEP_CALL;
}

// -----------------------------------------------------------------------------
// Virtual instruction fetch interception (code.bin + trampolines + CROs)
// -----------------------------------------------------------------------------

std::optional<u32> MhxxFpsFixes::ReadCode(VAddr vaddr) const {
    if (!active && !limiter_sleep_active) {
        return std::nullopt;
    }

    static constexpr u32 BR_ATK = MakeArmBranch(TRAMP_ATK_BR, FN_ATK_UPDATE + 4u);
    static constexpr u32 BR_W04 = MakeArmBranch(TRAMP_W04_BR, FN_W04_UPDATE + 4u);
    static constexpr u32 BR_W10 = MakeArmBranch(TRAMP_W10_BR, FN_W10_UPDATE + 4u);
    static constexpr u32 BR_LIM = MakeArmBranch(TRAMP_LIM_BR, FN_LIMITER_CMP + 4u);
    static constexpr u32 BR_ATK_ACTIVE = MakeArmBranch(TRAMP_ATK_ACTIVE_BR, FN_ATK_ACTIVE + 4u);
    static constexpr u32 BR_PUSH = MakeArmBranch(TRAMP_PUSH_BR, FN_SPUSH_UPDATE + 4u);
    static constexpr u32 BR_HATE = MakeArmBranch(TRAMP_HATE_BR, FN_HATE + 4u);
    static constexpr u32 BR_NOTICE = MakeArmBranch(TRAMP_NOTICE_BR, FN_NOTICE + 4u);
    static constexpr u32 BR_GROUND = MakeArmBranch(TRAMP_GROUND_BR, FN_GROUND + 4u);
    static constexpr u32 BR_MOVE = MakeArmBranch(TRAMP_MOVE_BR, FN_MOVE + 4u);
    static_assert(BR_ATK == 0xEA22AFF5u);
    static_assert(BR_W04 == 0xEA104096u);
    static_assert(BR_W10 == 0xEA106A41u);
    static_assert(BR_LIM == 0xEA1E795Au);

    if (vaddr == FN_LIMITER_CMP) {
        if (limiter_sleep_active && limiter_sleep_enabled) {
            return MakeArmSvc(SVC_LIMITER_SLEEP);
        }
        return std::nullopt;
    }

    if (vaddr >= TRAMP_BASE && vaddr < TRAMP_END) {
        if (vaddr == TRAMP_LIM_EXEC) {
            return limiter_sleep_active ? std::optional<u32>{ORIG_LIMITER_WORD0} : std::nullopt;
        }
        if (vaddr == TRAMP_LIM_BR) {
            return limiter_sleep_active ? std::optional<u32>{BR_LIM} : std::nullopt;
        }
        if (!active) {
            return std::nullopt;
        }
        switch (vaddr) {
        case TRAMP_ATK_EXEC:
            return ORIG_ATK_WORD0;
        case TRAMP_ATK_BR:
            return BR_ATK;
        case TRAMP_ATK_RET:
            return MakeArmSvc(SVC_ATK_EXIT);
        case TRAMP_W04_EXEC:
            return ORIG_W04_WORD0;
        case TRAMP_W04_BR:
            return BR_W04;
        case TRAMP_W04_RET:
            return MakeArmSvc(SVC_W04_EXIT);
        case TRAMP_W10_EXEC:
            return ORIG_W10_WORD0;
        case TRAMP_W10_BR:
            return BR_W10;
        case TRAMP_W10_RET:
            return MakeArmSvc(SVC_W10_EXIT);
        case TRAMP_ATK_ACTIVE_EXEC:
            return ORIG_ATK_ACTIVE_WORD0;
        case TRAMP_ATK_ACTIVE_BR:
            return BR_ATK_ACTIVE;
        case TRAMP_PUSH_EXEC:
            return ORIG_SPUSH_WORD0;
        case TRAMP_PUSH_BR:
            return BR_PUSH;
        case TRAMP_PUSH_RET:
            return MakeArmSvc(SVC_PUSH_EXIT);
        case TRAMP_PUSH_OFF_RET:
            return MakeArmSvc(SVC_PUSH_OFF_EXIT);
        case TRAMP_HATE_EXEC:
            return ORIG_HATE_WORD0;
        case TRAMP_HATE_BR:
            return BR_HATE;
        case TRAMP_HATE_RET:
            return MakeArmSvc(SVC_HATE_EXIT);
        case TRAMP_NOTICE_EXEC:
            return ORIG_NOTICE_WORD0;
        case TRAMP_NOTICE_BR:
            return BR_NOTICE;
        case TRAMP_NOTICE_RET:
            return MakeArmSvc(SVC_NOTICE_EXIT);
        case TRAMP_GROUND_EXEC:
            return ORIG_GROUND_WORD0;
        case TRAMP_GROUND_BR:
            return BR_GROUND;
        case TRAMP_GROUND_RET:
            return MakeArmSvc(SVC_GROUND_EXIT);
        case TRAMP_MOVE_EXEC:
            return ORIG_MOVE_WORD0;
        case TRAMP_MOVE_BR:
            return BR_MOVE;
        case TRAMP_MOVE_RET:
            return MakeArmSvc(SVC_MOVE_EXIT);
        default:
            return std::nullopt;
        }
    }

    if (!active) {
        return std::nullopt;
    }

    switch (vaddr) {
    case FN_ATK_UPDATE:
        if (combat30_atk_enabled || atkstep_enabled) {
            return MakeArmSvc(SVC_ATK_ENTER);
        }
        return std::nullopt;
    case FN_ATK_ACTIVE:
        if (combat30_atk_enabled) {
            return MakeArmSvc(SVC_ATK_ACTIVE);
        }
        return std::nullopt;
    case FN_W04_UPDATE:
        if (shellstep_enabled) {
            return MakeArmSvc(SVC_W04_ENTER);
        }
        return std::nullopt;
    case FN_W10_UPDATE:
        if (shellstep_enabled) {
            return MakeArmSvc(SVC_W10_ENTER);
        }
        return std::nullopt;
    case FN_COMBOWIN_BEGIN:
        if (combowin_enabled) {
            return MakeArmSvc(SVC_COMBOWIN_BEGIN);
        }
        return std::nullopt;
    case FN_COMBOWIN_TICK:
        if (combowin_enabled) {
            return MakeArmSvc(SVC_COMBOWIN_TICK);
        }
        return std::nullopt;
    case FN_COMBOWIN_END:
        if (combowin_enabled) {
            return MakeArmSvc(SVC_COMBOWIN_END);
        }
        return std::nullopt;
    case FN_STAGEVIEW_PUSH:
        if (stageview_enabled) {
            return MakeArmSvc(SVC_STAGEVIEW_PUSH);
        }
        return std::nullopt;
    case FN_SPUSH_UPDATE:
        if (combat30_push_enabled) {
            return MakeArmSvc(SVC_PUSH_ENTER);
        }
        return std::nullopt;
    case FN_EMSTALL_1:
        if (emstall_enabled) {
            return MakeArmSvc(SVC_EMSTALL_1);
        }
        return std::nullopt;
    case FN_EMSTALL_2:
        if (emstall_enabled) {
            return MakeArmSvc(SVC_EMSTALL_2);
        }
        return std::nullopt;
    case FN_EMSTALL_3:
        if (emstall_enabled) {
            return MakeArmSvc(SVC_EMSTALL_3);
        }
        return std::nullopt;
    case FN_HATE:
        if (hatestep_enabled) {
            return MakeArmSvc(SVC_HATE_ENTER);
        }
        return std::nullopt;
    case FN_NOTICE:
        if (noticestep_enabled) {
            return MakeArmSvc(SVC_NOTICE_ENTER);
        }
        return std::nullopt;
    case FN_GROUND:
        if (emjump_enabled) {
            return MakeArmSvc(SVC_GROUND_ENTER);
        }
        return std::nullopt;
    case FN_MOVE:
        if (emjump_enabled) {
            return MakeArmSvc(SVC_MOVE_ENTER);
        }
        return std::nullopt;
    case FN_MASH:
        if (mashrate_enabled) {
            return MakeArmSvc(SVC_MASH);
        }
        return std::nullopt;
    case FN_BUFFCYCLE_RELOAD:
        if (buffcycle_enabled) {
            return MakeArmSvc(SVC_BUFFCYCLE_RELOAD);
        }
        return std::nullopt;
    case FN_BUFFCYCLE_TICK_0:
        if (buffcycle_enabled) {
            return MakeArmSvc(SVC_BUFFCYCLE_TICK_0);
        }
        return std::nullopt;
    case FN_BUFFCYCLE_TICK_1:
        if (buffcycle_enabled) {
            return MakeArmSvc(SVC_BUFFCYCLE_TICK_1);
        }
        return std::nullopt;
    case FN_BALLISTA_ADD:
        if (ballista_enabled) {
            return MakeArmSvc(SVC_BALLISTA_ADD);
        }
        return std::nullopt;
    case FN_PLCARRY_1:
        if (plcarry_enabled) {
            return MakeArmSvc(SVC_PLCARRY_1);
        }
        return std::nullopt;
    case FN_PLCARRY_2:
        if (plcarry_enabled) {
            return MakeArmSvc(SVC_PLCARRY_2);
        }
        return std::nullopt;
    default:
        break;
    }

    if (!active_cro_hooks.empty() && vaddr >= cro_min_vaddr && vaddr <= cro_max_vaddr) {
        for (const auto& hook : active_cro_hooks) {
            if (hook.vaddr == vaddr) {
                return MakeArmSvc(SVC_CRO_BASE + hook.spec_index);
            }
        }
    }

    return std::nullopt;
}

// -----------------------------------------------------------------------------
// Memory / register helpers
// -----------------------------------------------------------------------------

float MhxxFpsFixes::ReadF32(MemoryView& mem, VAddr addr) {
    const u32 bits = mem.Read32(addr);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void MhxxFpsFixes::WriteF32(MemoryView& mem, VAddr addr, float value) {
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    mem.Write32(addr, bits);
}

float MhxxFpsFixes::GetFloatReg(const ARM_Interface& cpu, int index) {
    const u32 bits = cpu.GetVFPReg(index);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void MhxxFpsFixes::SetFloatReg(ARM_Interface& cpu, int index, float value) {
    u32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    cpu.SetVFPReg(index, bits);
}

float MhxxFpsFixes::ReadSystemStep(MemoryView& mem) const {
    if (!mem.IsReadable(G_SYS)) {
        return SWITCH_STEP;
    }
    const u32 sys = mem.Read32(G_SYS);
    if (sys == 0u || !mem.IsReadable(sys + SYS_STEP)) {
        return SWITCH_STEP;
    }
    return ReadF32(mem, sys + SYS_STEP);
}

// -----------------------------------------------------------------------------
// P0: combowin & stageview
// -----------------------------------------------------------------------------

void MhxxFpsFixes::ApplyCombowinBegin(u32 pl, MemoryView& mem) {
    if (!combowin_enabled || pl == 0u || !mem.IsReadable(pl + PL_LOCAL) ||
        !mem.IsReadable(pl + PL_HELD) || !mem.IsReadable(pl + PL_NEW) ||
        !mem.IsReadable(pl + PL_FLAGS)) {
        return;
    }
    if ((mem.Read8(pl + PL_LOCAL) & 1u) == 0u) {
        return;
    }

    const float step = ReadSystemStep(mem);
    const u16 held = mem.Read16(pl + PL_HELD);
    if (pl != combo_last_pl || combowin_strict || !(step > 0.0f && step < HIGH_FPS_MAX_STEP)) {
        combo_last_pl = pl;
        combo_last_held = held;
        combo_waiting = 0u;
        combo_waited = 0.0f;
        combo_last_multi = 0u;
        combo_leftover = 0u;
        return;
    }

    // On 3DS, sMhPad already maps R/ZR before writing player inputs, so modifier is fixed PAD_R.
    constexpr u16 mod = PAD_R;
    constexpr u16 attack = mod | PAD_FACE; // 0x1F0
    constexpr u16 three = mod | PAD_XA;    // 0x160

    const u16 word = mem.Read16(pl + PL_NEW);
    const u32 flags = mem.Read32(pl + PL_FLAGS);
    const u16 real = static_cast<u16>(word & ~combo_last_held);
    combo_last_held = held;

    const bool window = (flags & 1u) != 0u;
    const u16 saved = window ? static_cast<u16>((flags >> 13u) & 0x0FFFu) : 0u;
    u16 press = static_cast<u16>(word & attack & (real | static_cast<u16>(~mod)));
    if (window) {
        press &= real;
    }
    if ((combo_last_multi & ~held) != 0u) {
        combo_leftover |= static_cast<u16>(combo_last_multi & held);
        combo_last_multi = 0u;
    }
    combo_leftover &= held;
    press &= static_cast<u16>(real | static_cast<u16>(~combo_leftover));

    if (combo_waiting != 0u) {
        combo_waiting |= static_cast<u16>(real & three);
        combo_waited += step;
        const bool got_all_three = ((held | saved | combo_waiting) & three) == three;
        const bool other_attack = (real & attack & ~three) != 0u;
        const bool released = (combo_waiting & ~held) != 0u;
        if (got_all_three || other_attack || released || combo_waited >= COMBO_WAIT_STEP) {
            press |= combo_waiting;
            combo_waiting = 0u;
            combo_waited = 0.0f;
        } else {
            press = 0u;
            combo_stop = true;
        }
    } else {
        const u16 got = static_cast<u16>((saved | press) & three);
        if (PopCount16(got) == 2 && (press & three & real) != 0u && (press & ~three) == 0u &&
            (three & ~got & held) == 0u) {
            combo_waiting = press;
            press = 0u;
            combo_stop = true;
        }
    }

    if (press != 0u && PopCount16(static_cast<u16>((saved | press) & attack)) >= 2) {
        combo_last_multi = static_cast<u16>((saved | press) & attack);
    }

    combo_active_pl = pl;
    combo_saved_word = word;
    mem.Write16(pl + PL_NEW, static_cast<u16>((word & ~attack) | press));
}

float MhxxFpsFixes::ComputeCombowinTick(MemoryView& mem) const {
    if (combo_stop) {
        return 0.0f;
    }
    if (!combowin_enabled || combowin_strict) {
        return 1.0f;
    }
    const float s = ReadSystemStep(mem) * 0.5f;
    return (s > 0.0f && s < HIGH_FPS_MAX_HALF_STEP) ? s : 1.0f;
}

void MhxxFpsFixes::ApplyCombowinEnd(u32 pl, MemoryView& mem) {
    if (combo_active_pl == pl && pl != 0u && mem.IsReadable(pl + PL_NEW)) {
        mem.Write16(pl + PL_NEW, combo_saved_word);
    }
    combo_active_pl = 0u;
    combo_stop = false;
}

bool MhxxFpsFixes::ShouldSkipStageviewPush(u32 state_addr, MemoryView& mem) const {
    if (!stageview_enabled || state_addr == 0u || !mem.IsReadable(state_addr)) {
        return false;
    }
    return static_cast<s16>(mem.Read16(state_addr)) == 10;
}

// -----------------------------------------------------------------------------
// P1: combat30 (B1 per-attack 30 Hz virtual clock + B2 sHitPush 30 Hz & smooth)
// -----------------------------------------------------------------------------

MhxxFpsFixes::C30AtkAction MhxxFpsFixes::C30AtkStep(C30AtkSlot& s, bool seen_before, float step,
                                                    u8 alive, float delay, float open,
                                                    bool has_owner_motion, float mframe,
                                                    float own_speed, bool* out_started) {
    if (out_started != nullptr) {
        *out_started = false;
    }

    if (alive == 0u) {
        s.managed = 0u;
        s.tick_on = 1u;
        s.t = 0.0f;
        s.alive = 0u;
        s.delay = delay;
        s.open = open;
        return C30AtkAction::Bypass;
    }

    if (!(step > 0.0f) || step >= HIGH_FPS_MAX_STEP) {
        s.managed = 0u;
        s.tick_on = 1u;
        s.t = 0.0f;
        return C30AtkAction::Bypass;
    }

    const bool start = !seen_before || s.alive == 0u || delay > s.delay + EPS ||
                       (!(delay > 0.0f) && open > s.open + EPS);

    if (start) {
        if (!(delay > 0.0f) && !(open > 0.0f)) {
            s.managed = 0u;
            s.tick_on = 1u;
            s.t = 0.0f;
            return C30AtkAction::Bypass;
        }
        const float spd = own_speed > 0.0f ? own_speed : 0.0f;
        const bool mid = has_owner_motion && (mframe > step * spd + EPS);
        s.managed = 1u;
        s.mid_start = mid ? 1u : 0u;
        s.t = mid ? (SWITCH_STEP - step) : 0.0f;
        if (out_started != nullptr) {
            *out_started = true;
        }
    }

    if (s.managed == 0u) {
        s.tick_on = 1u;
        return C30AtkAction::Bypass;
    }

    s.t += step;
    if (s.t >= SWITCH_STEP - C30_FIRE_EPS) {
        s.t -= SWITCH_STEP;
        if (s.t > SWITCH_STEP) {
            s.t = 0.0f;
        }
        s.tick_on = 1u;
        return C30AtkAction::Tick;
    }

    s.tick_on = 0u;
    return (delay > 0.0f || open > 0.0f) ? C30AtkAction::OffCancelOnly : C30AtkAction::OffHold;
}

void MhxxFpsFixes::C30AtkPost(C30AtkSlot& s, u32 at, u8 alive, float delay, float open) {
    s.at = at;
    s.alive = alive;
    s.delay = delay;
    s.open = open;
    if (alive == 0u) {
        s.managed = 0u;
        s.tick_on = 1u;
        s.t = 0.0f;
    }
}

MhxxFpsFixes::C30PushAction MhxxFpsFixes::C30PushClockStep(C30PushClock& clk, float step,
                                                           float& out_span) {
    out_span = SWITCH_STEP;
    if (!(step > 0.0f) || step >= HIGH_FPS_MAX_STEP) {
        clk.t = 0.0f;
        clk.active = 0u;
        return C30PushAction::Bypass;
    }
    if (clk.active == 0u) {
        clk.active = 1u;
        clk.t = SWITCH_STEP - step;
    }
    clk.t += step;
    if (clk.t >= SWITCH_STEP - C30_FIRE_EPS) {
        clk.t -= SWITCH_STEP;
        if (clk.t > SWITCH_STEP) {
            clk.t = 0.0f;
        }
        out_span = std::fmax(SWITCH_STEP - clk.t, step);
        return C30PushAction::Tick;
    }
    return C30PushAction::Off;
}

void MhxxFpsFixes::C30PushSlotClear(C30PushSlot& slot) {
    slot.ent = 0u;
    slot.aux = 0u;
    slot.area = 0u;
    slot.rem = {0.0f, 0.0f, 0.0f};
    slot.rem_frames = 0.0f;
}

bool MhxxFpsFixes::C30PushSlotTake(C30PushSlot& slot, float step, std::array<float, 3>& out_apply) {
    if (!(slot.rem_frames > EPS) || !(step > 0.0f)) {
        slot.rem_frames = 0.0f;
        slot.rem = {0.0f, 0.0f, 0.0f};
        return false;
    }
    const float take = step < slot.rem_frames ? step : slot.rem_frames;
    const bool last = (slot.rem_frames - take) <= EPS;
    const float frac = last ? 1.0f : (take / slot.rem_frames);
    for (std::size_t i = 0; i < 3; ++i) {
        out_apply[i] = slot.rem[i] * frac;
        slot.rem[i] = last ? 0.0f : (slot.rem[i] - out_apply[i]);
    }
    slot.rem_frames = last ? 0.0f : (slot.rem_frames - take);
    return true;
}

bool MhxxFpsFixes::C30PushSlotBegin(C30PushSlot& slot, u32 ent, u32 aux, u8 area,
                                    const std::array<float, 3>& vec, float span, float step,
                                    std::array<float, 3>& out_apply) {
    const float mag2 = vec[0] * vec[0] + vec[1] * vec[1] + vec[2] * vec[2];
    if (!(mag2 > 1e-12f)) {
        C30PushSlotClear(slot);
        return false;
    }
    slot.ent = ent;
    slot.aux = aux;
    slot.area = area;
    slot.rem = vec;
    slot.rem_frames = span > step ? span : step;
    return C30PushSlotTake(slot, step, out_apply);
}

bool MhxxFpsFixes::OwnerHasMotion(u32 owner, u8 kind, MemoryView& mem) const {
    if (owner == 0u) {
        return false;
    }
    if (kind == KIND_HUNTER) {
        return true;
    }
    if (kind == KIND_MONSTER && mem.IsReadable(G_SENEMY)) {
        const u32 sen = mem.Read32(G_SENEMY);
        if (sen != 0u && mem.IsReadable(sen + SINGLETON_SLOTS)) {
            for (u32 i = 0; i < static_cast<u32>(MAX_EN); ++i) {
                const VAddr slot_addr = sen + SINGLETON_SLOTS + 4u * i;
                if (mem.IsReadable(slot_addr) && mem.Read32(slot_addr) == owner) {
                    return true;
                }
            }
        }
    }
    return false;
}

int MhxxFpsFixes::C30AtkFind(u32 at) const {
    for (int i = 0; i < ATK_SLOTS; ++i) {
        if (c30_atk[i].at == at) {
            return i;
        }
    }
    return -1;
}

MhxxFpsFixes::C30AtkAction MhxxFpsFixes::ApplyCombat30AtkPre(u32 at, MemoryView& mem, int& out_slot,
                                                             u32& out_sys, float& out_saved_step) {
    out_slot = -1;
    out_sys = 0u;
    out_saved_step = SWITCH_STEP;

    if (at == 0u || !mem.IsReadable(at + AT_KIND) || !mem.IsReadable(at + AT_OPEN)) {
        return C30AtkAction::Bypass;
    }

    const u8 kind = mem.Read8(at + AT_KIND);
    if (kind != KIND_MONSTER && (kind != KIND_HUNTER || mem.Read8(at + AT_VIA) != 0u)) {
        return C30AtkAction::Bypass;
    }

    const u32 sys = mem.IsReadable(G_SYS) ? mem.Read32(G_SYS) : 0u;
    const float step =
        (sys != 0u && mem.IsReadable(sys + SYS_STEP)) ? ReadF32(mem, sys + SYS_STEP) : SWITCH_STEP;
    out_sys = sys;
    out_saved_step = step;

    const u8 alive = mem.Read8(at + AT_ALIVE);
    const float delay = ReadF32(mem, at + AT_DELAY);
    const float open = ReadF32(mem, at + AT_OPEN);

    int idx = C30AtkFind(at);
    const bool seen = idx >= 0;
    if (!seen) {
        idx = static_cast<int>(c30_atk_next++ % static_cast<u32>(ATK_SLOTS));
        c30_atk[idx] = C30AtkSlot{};
        c30_atk[idx].at = at;
        c30_atk[idx].tick_on = 1u;
    }
    out_slot = idx;

    const u32 owner = mem.Read32(at + AT_OWNER);
    const bool has_mot = OwnerHasMotion(owner, kind, mem) && mem.IsReadable(owner + OWN_MFRAME) &&
                         mem.IsReadable(owner + OWN_SPEED);
    const float mframe = has_mot ? ReadF32(mem, owner + OWN_MFRAME) : 0.0f;
    const float own_speed = has_mot ? ReadF32(mem, owner + OWN_SPEED) : 1.0f;

    return C30AtkStep(c30_atk[idx], seen, step, alive, delay, open, has_mot, mframe, own_speed);
}

void MhxxFpsFixes::ApplyCombat30AtkPost(u32 at, int slot, MemoryView& mem) {
    if (at == 0u || slot < 0 || slot >= ATK_SLOTS || !mem.IsReadable(at + AT_ALIVE) ||
        !mem.IsReadable(at + AT_DELAY) || !mem.IsReadable(at + AT_OPEN)) {
        return;
    }
    C30AtkPost(c30_atk[slot], at, mem.Read8(at + AT_ALIVE), ReadF32(mem, at + AT_DELAY),
               ReadF32(mem, at + AT_OPEN));
}

bool MhxxFpsFixes::ShouldGateAtkActive(u32 at) const {
    const int idx = C30AtkFind(at);
    return idx >= 0 && c30_atk[idx].managed != 0u && c30_atk[idx].tick_on == 0u;
}

void MhxxFpsFixes::PushClearAllSlots() {
    for (auto& slot : push_pl) {
        C30PushSlotClear(slot);
    }
    for (auto& slot : push_en) {
        C30PushSlotClear(slot);
    }
    for (auto& slot : push_ot) {
        C30PushSlotClear(slot);
    }
}

MhxxFpsFixes::C30PushAction MhxxFpsFixes::ApplyCombat30PushStep(MemoryView& mem, float& out_span,
                                                                float& out_step) {
    out_step = ReadSystemStep(mem);
    const C30PushAction act = C30PushClockStep(push_clk, out_step, out_span);
    if (act == C30PushAction::Bypass) {
        PushClearAllSlots();
    }
    return act;
}

void MhxxFpsFixes::PushSnapshotAndSlice(float span, float step, MemoryView& mem) {
    auto write_vec = [&](u32 base, u32 vec_off, u32 flag_off, const std::array<float, 3>& v) {
        WriteF32(mem, base + vec_off + 0u, v[0]);
        WriteF32(mem, base + vec_off + 4u, v[1]);
        WriteF32(mem, base + vec_off + 8u, v[2]);
        mem.Write8(base + flag_off, 1u);
    };

    const u32 sp = mem.IsReadable(G_SPLAYER) ? mem.Read32(G_SPLAYER) : 0u;
    for (u32 i = 0; i < static_cast<u32>(MAX_PL); ++i) {
        const u32 pl = (sp != 0u && mem.IsReadable(sp + SINGLETON_SLOTS + 4u * i))
                           ? mem.Read32(sp + SINGLETON_SLOTS + 4u * i)
                           : 0u;
        if (pl != 0u && mem.IsReadable(pl + CH_PUSH_FLAG) && mem.IsReadable(pl + ENT_AREA) &&
            mem.Read8(pl + CH_PUSH_FLAG) != 0u) {
            const std::array<float, 3> v{
                ReadF32(mem, pl + CH_PUSH_VEC),
                ReadF32(mem, pl + CH_PUSH_VEC + 4u),
                ReadF32(mem, pl + CH_PUSH_VEC + 8u),
            };
            std::array<float, 3> apply{};
            if (C30PushSlotBegin(push_pl[i], pl, 0u, mem.Read8(pl + ENT_AREA), v, span, step,
                                 apply)) {
                write_vec(pl, CH_PUSH_VEC, CH_PUSH_FLAG, apply);
            }
        } else {
            C30PushSlotClear(push_pl[i]);
        }
    }

    const u32 sen = mem.IsReadable(G_SENEMY) ? mem.Read32(G_SENEMY) : 0u;
    for (u32 i = 0; i < static_cast<u32>(MAX_EN); ++i) {
        const u32 en = (sen != 0u && mem.IsReadable(sen + SINGLETON_SLOTS + 4u * i))
                           ? mem.Read32(sen + SINGLETON_SLOTS + 4u * i)
                           : 0u;
        const u32 st = (en != 0u && mem.IsReadable(en + EN_STATUS)) ? mem.Read32(en + EN_STATUS) : 0u;
        if (en != 0u && st != 0u && mem.IsReadable(st + EN_PUSH_FLAG) &&
            mem.IsReadable(en + ENT_AREA) && mem.Read8(st + EN_PUSH_FLAG) != 0u) {
            const std::array<float, 3> v{
                ReadF32(mem, st + EN_PUSH_VEC),
                ReadF32(mem, st + EN_PUSH_VEC + 4u),
                ReadF32(mem, st + EN_PUSH_VEC + 8u),
            };
            std::array<float, 3> apply{};
            if (C30PushSlotBegin(push_en[i], en, st, mem.Read8(en + ENT_AREA), v, span, step,
                                 apply)) {
                write_vec(st, EN_PUSH_VEC, EN_PUSH_FLAG, apply);
            }
        } else {
            C30PushSlotClear(push_en[i]);
        }
    }

    const u32 sot = mem.IsReadable(G_SOTOMO) ? mem.Read32(G_SOTOMO) : 0u;
    for (u32 i = 0; i < static_cast<u32>(MAX_OT); ++i) {
        const u32 ot = (sot != 0u && mem.IsReadable(sot + SINGLETON_SLOTS + 4u * i))
                           ? mem.Read32(sot + SINGLETON_SLOTS + 4u * i)
                           : 0u;
        if (ot != 0u && mem.IsReadable(ot + OT_INACTIVE) && mem.IsReadable(ot + CH_PUSH_FLAG) &&
            mem.IsReadable(ot + ENT_AREA) && mem.Read8(ot + OT_INACTIVE) == 0u &&
            mem.Read8(ot + CH_PUSH_FLAG) != 0u) {
            const std::array<float, 3> v{
                ReadF32(mem, ot + CH_PUSH_VEC),
                ReadF32(mem, ot + CH_PUSH_VEC + 4u),
                ReadF32(mem, ot + CH_PUSH_VEC + 8u),
            };
            std::array<float, 3> apply{};
            if (C30PushSlotBegin(push_ot[i], ot, 0u, mem.Read8(ot + ENT_AREA), v, span, step,
                                 apply)) {
                write_vec(ot, CH_PUSH_VEC, CH_PUSH_FLAG, apply);
            }
        } else {
            C30PushSlotClear(push_ot[i]);
        }
    }
}

void MhxxFpsFixes::PushEmitOfftickSlices(float step, MemoryView& mem) {
    auto write_vec = [&](u32 base, u32 vec_off, u32 flag_off, const std::array<float, 3>& v) {
        WriteF32(mem, base + vec_off + 0u, v[0]);
        WriteF32(mem, base + vec_off + 4u, v[1]);
        WriteF32(mem, base + vec_off + 8u, v[2]);
        mem.Write8(base + flag_off, 1u);
    };

    const u32 sp = mem.IsReadable(G_SPLAYER) ? mem.Read32(G_SPLAYER) : 0u;
    for (u32 i = 0; i < static_cast<u32>(MAX_PL); ++i) {
        C30PushSlot& s = push_pl[i];
        if (!(s.rem_frames > EPS)) {
            continue;
        }
        const u32 pl = (sp != 0u && mem.IsReadable(sp + SINGLETON_SLOTS + 4u * i))
                           ? mem.Read32(sp + SINGLETON_SLOTS + 4u * i)
                           : 0u;
        if (pl == 0u || pl != s.ent || !mem.IsReadable(pl + ENT_AREA) ||
            mem.Read8(pl + ENT_AREA) != s.area) {
            C30PushSlotClear(s);
            continue;
        }
        std::array<float, 3> apply{};
        if (C30PushSlotTake(s, step, apply)) {
            write_vec(pl, CH_PUSH_VEC, CH_PUSH_FLAG, apply);
        }
    }

    const u32 sen = mem.IsReadable(G_SENEMY) ? mem.Read32(G_SENEMY) : 0u;
    for (u32 i = 0; i < static_cast<u32>(MAX_EN); ++i) {
        C30PushSlot& s = push_en[i];
        if (!(s.rem_frames > EPS)) {
            continue;
        }
        const u32 en = (sen != 0u && mem.IsReadable(sen + SINGLETON_SLOTS + 4u * i))
                           ? mem.Read32(sen + SINGLETON_SLOTS + 4u * i)
                           : 0u;
        const u32 st = (en != 0u && mem.IsReadable(en + EN_STATUS)) ? mem.Read32(en + EN_STATUS) : 0u;
        if (en == 0u || en != s.ent || st == 0u || st != s.aux || !mem.IsReadable(en + ENT_AREA) ||
            mem.Read8(en + ENT_AREA) != s.area) {
            C30PushSlotClear(s);
            continue;
        }
        std::array<float, 3> apply{};
        if (C30PushSlotTake(s, step, apply)) {
            write_vec(st, EN_PUSH_VEC, EN_PUSH_FLAG, apply);
        }
    }

    const u32 sot = mem.IsReadable(G_SOTOMO) ? mem.Read32(G_SOTOMO) : 0u;
    for (u32 i = 0; i < static_cast<u32>(MAX_OT); ++i) {
        C30PushSlot& s = push_ot[i];
        if (!(s.rem_frames > EPS)) {
            continue;
        }
        const u32 ot = (sot != 0u && mem.IsReadable(sot + SINGLETON_SLOTS + 4u * i))
                           ? mem.Read32(sot + SINGLETON_SLOTS + 4u * i)
                           : 0u;
        if (ot == 0u || ot != s.ent || !mem.IsReadable(ot + OT_INACTIVE) ||
            mem.Read8(ot + OT_INACTIVE) != 0u || !mem.IsReadable(ot + ENT_AREA) ||
            mem.Read8(ot + ENT_AREA) != s.area) {
            C30PushSlotClear(s);
            continue;
        }
        std::array<float, 3> apply{};
        if (C30PushSlotTake(s, step, apply)) {
            write_vec(ot, CH_PUSH_VEC, CH_PUSH_FLAG, apply);
        }
    }
}

// -----------------------------------------------------------------------------
// P1: emstall, hatestep, emjump, emturn, emtimer
// -----------------------------------------------------------------------------

float MhxxFpsFixes::ComputeEmstallScale(u32 en, MemoryView& mem) const {
    if (!emstall_enabled || en == 0u || !mem.IsReadable(en + ENT_STEP)) {
        return 1.0f;
    }
    const float step = ReadF32(mem, en + ENT_STEP);
    return step > 0.0f ? step * 0.5f : 1.0f;
}

MhxxFpsFixes::HateStepAction MhxxFpsFixes::ApplyHateStepPre(u32 en, bool is_notice, MemoryView& mem,
                                                            float& out_step) {
    out_step = SWITCH_STEP;
    const bool enabled = is_notice ? noticestep_enabled : hatestep_enabled;
    if (!enabled || en == 0u || !mem.IsReadable(en + ENT_STEP)) {
        return HateStepAction::Bypass;
    }

    if (is_notice && mem.IsReadable(en + EN_STATUS)) {
        const u32 st = mem.Read32(en + EN_STATUS);
        if (st != 0u && mem.IsReadable(st + ST_NOTICE_RESET) &&
            mem.Read8(st + ST_NOTICE_RESET) != 0u) {
            return HateStepAction::Bypass;
        }
    }

    const float step = ReadF32(mem, en + ENT_STEP);
    out_step = step;
    if (!(step > 0.0f && step < HIGH_FPS_MAX_STEP)) {
        return HateStepAction::Bypass;
    }

    auto& tab = is_notice ? notice_slots : hate_slots;
    int s = 0;
    int oldest = 0;
    while (s < HATE_SLOTS && tab[s].en != en) {
        if (tab[s].seen < tab[oldest].seen) {
            oldest = s;
        }
        ++s;
    }
    if (s == HATE_SLOTS) {
        s = oldest;
        tab[s].en = en;
        tab[s].t = SWITCH_STEP - step;
    }
    tab[s].seen = frame_counter;
    tab[s].t += step;
    if (tab[s].t < SWITCH_STEP) {
        return HateStepAction::Skip;
    }
    tab[s].t = std::fmod(tab[s].t, SWITCH_STEP);
    return HateStepAction::RunWith2;
}

float MhxxFpsFixes::EmjumpStepS(MemoryView& mem) const {
    if (!emjump_enabled) {
        return 1.0f;
    }
    const float s = ReadSystemStep(mem) * 0.5f;
    return (s > 0.0f && s < HIGH_FPS_MAX_HALF_STEP) ? s : 1.0f;
}

void MhxxFpsFixes::ApplyEmjumpPos(u32 status_base, int axis, float jerk, MemoryView& mem) const {
    if (status_base == 0u) {
        return;
    }
    const u32 b = status_base + 4u * static_cast<u32>(axis);
    if (!mem.IsReadable(b + ST_POS) || !mem.IsReadable(b + ST_VEL) || !mem.IsReadable(b + ST_ACC)) {
        return;
    }
    const float s = EmjumpStepS(mem);
    const float c2 = s * (s - 1.0f) * 0.5f;
    const float c3 = c2 * (s - 2.0f) / 3.0f;
    const float pos = ReadF32(mem, b + ST_POS) + s * ReadF32(mem, b + ST_VEL) +
                      c2 * ReadF32(mem, b + ST_ACC) + c3 * jerk;
    WriteF32(mem, b + ST_POS, pos);
}

void MhxxFpsFixes::ApplyEmjumpVel(u32 status_base, int axis, float jerk, MemoryView& mem) const {
    if (status_base == 0u) {
        return;
    }
    const u32 b = status_base + 4u * static_cast<u32>(axis);
    if (!mem.IsReadable(b + ST_VEL) || !mem.IsReadable(b + ST_ACC)) {
        return;
    }
    const float s = EmjumpStepS(mem);
    const float vel = ReadF32(mem, b + ST_VEL) + s * ReadF32(mem, b + ST_ACC) +
                      s * (s - 1.0f) * 0.5f * jerk;
    WriteF32(mem, b + ST_VEL, vel);
}

void MhxxFpsFixes::ApplyEmjumpAcc(u32 status_base, int axis, float jerk, MemoryView& mem) const {
    if (status_base == 0u) {
        return;
    }
    const u32 b = status_base + 4u * static_cast<u32>(axis);
    if (!mem.IsReadable(b + ST_ACC)) {
        return;
    }
    WriteF32(mem, b + ST_ACC, ReadF32(mem, b + ST_ACC) + EmjumpStepS(mem) * jerk);
}

void MhxxFpsFixes::ApplyEmjumpLaunch(u32 status_base, u32 en, float v_in, MemoryView& mem) const {
    if (status_base == 0u || !mem.IsReadable(status_base + ST_VEL + 4u)) {
        return;
    }
    float v = v_in;
    if (emjump_enabled && en != 0u && mem.IsReadable(en + ENT_STEP) &&
        mem.IsReadable(status_base + ST_ACC + 4u)) {
        const float t = ReadF32(mem, en + ENT_STEP);
        const float a = ReadF32(mem, status_base + ST_ACC + 4u);
        if (t > 0.0f && t < HIGH_FPS_MAX_STEP) {
            v = (2.0f * v + 2.0f * a - 0.5f * t * t * a) / t;
        }
    }
    WriteF32(mem, status_base + ST_VEL + 4u, v);
}

MhxxFpsFixes::PendingHop MhxxFpsFixes::ApplyPlesiothHopPre(u32 en, MemoryView& mem) {
    PendingHop hop{};
    if (en == 0u || !mem.IsReadable(en + EN_STATUS) || !mem.IsReadable(en + ENT_STEP)) {
        return hop;
    }
    const u32 st = mem.Read32(en + EN_STATUS);
    if (st == 0u || !mem.IsReadable(st + ST_VEL + 4u) || !mem.IsReadable(st + ST_ACC + 4u) ||
        !mem.IsReadable(st + ST_POS + 4u)) {
        return hop;
    }

    const float step = ReadF32(mem, en + ENT_STEP);
    const float v = ReadF32(mem, st + ST_VEL + 4u);
    const float a = ReadF32(mem, st + ST_ACC + 4u);
    const float y0 = ReadF32(mem, st + ST_POS + 4u);

    int k = 0;
    while (k < HOP_SLOTS - 1 && hop_slots[k].st != 0u && hop_slots[k].st != st) {
        ++k;
    }
    const bool cont = hop_slots[k].st == st &&
                      std::fabs(v - (hop_slots[k].v + a * step)) <=
                          EPS + 0.01f * std::fabs(a * step);
    const float t = cont ? (hop_slots[k].t + step) : step;
    hop_slots[k].st = st;
    hop_slots[k].t = t;
    hop_slots[k].v = v;

    hop.st = st;
    hop.step = step;
    hop.t = t;
    hop.v = v;
    hop.a = a;
    hop.y0 = y0;
    return hop;
}

void MhxxFpsFixes::ApplyPlesiothHopPost(const PendingHop& hop, u32 lifted_result,
                                        MemoryView& mem) const {
    if (hop.st == 0u || lifted_result != 1u || !(hop.step > 0.0f && hop.step < HIGH_FPS_MAX_STEP) ||
        hop.t >= SWITCH_STEP - C30_FIRE_EPS || !(hop.v > 0.0f) ||
        !mem.IsReadable(hop.st + ST_POS + 4u)) {
        return;
    }
    const float y = ReadF32(mem, hop.st + ST_POS + 4u);
    const float left = SWITCH_STEP - hop.t;
    const float rise = hop.v * left + 0.5f * hop.a * left * left;
    if (!(rise > 0.0f)) {
        return;
    }
    const float y1 = (hop.y0 + rise <= y) ? (y - rise) : hop.y0;
    WriteF32(mem, hop.st + ST_POS + 4u, y1);
}

bool MhxxFpsFixes::ApplySeltasLiftPre(u32 en, MemoryView& mem, PendingLift& out_lift) const {
    out_lift = {};
    if (!emjump_enabled || en == 0u || !mem.IsReadable(en + ENT_STEP) ||
        !mem.IsReadable(en + EN_STATUS)) {
        return false;
    }
    const float t = ReadF32(mem, en + ENT_STEP);
    if (!(t > 0.0f && t < HIGH_FPS_MAX_STEP)) {
        return false;
    }
    const u32 st = mem.Read32(en + EN_STATUS);
    if (st == 0u || !mem.IsReadable(st + ST_ACC + 8u)) {
        return false;
    }

    const float scale = SWITCH_STEP / t;
    out_lift.st = st;
    for (u32 i = 0; i < 3u; ++i) {
        const float a = ReadF32(mem, st + ST_ACC + 4u * i);
        out_lift.acc[i] = a;
        WriteF32(mem, st + ST_ACC + 4u * i, a * scale);
    }
    return true;
}

void MhxxFpsFixes::ApplySeltasLiftPost(const PendingLift& lift, MemoryView& mem) const {
    if (lift.st == 0u || !mem.IsReadable(lift.st + ST_ACC + 8u)) {
        return;
    }
    for (u32 i = 0; i < 3u; ++i) {
        WriteF32(mem, lift.st + ST_ACC + 4u * i, lift.acc[i]);
    }
}

float MhxxFpsFixes::EmturnCarryFor(u32 en, float add, bool keep) {
    int s = 0;
    while (s < TURN_SLOTS && turn_carry[s].en != en) {
        ++s;
    }
    if (s == TURN_SLOTS) {
        if (!keep) {
            return add;
        }
        s = static_cast<int>(turn_carry_next++ & static_cast<u32>(TURN_SLOTS - 1));
        turn_carry[s].en = en;
        turn_carry[s].frac = 0.0f;
    }
    const float v = add + turn_carry[s].frac;
    turn_carry[s].frac = keep ? (v - std::trunc(v)) : 0.0f;
    return v;
}

float MhxxFpsFixes::ComputeEmturnDiv(u32 en, float a, float b, float half_step) {
    const float q = a / b;
    if (!emturn_enabled || !(half_step > 0.0f && half_step < HIGH_FPS_MAX_HALF_STEP)) {
        return EmturnCarryFor(en, q, false);
    }
    return EmturnCarryFor(en, q * half_step * half_step, true);
}

float MhxxFpsFixes::ComputeEmturnPerUpdate(u32 en, float a, float b, MemoryView& mem) {
    const float q = a / b;
    const float half_step = (en != 0u && mem.IsReadable(en + ENT_STEP))
                                ? ReadF32(mem, en + ENT_STEP) * 0.5f
                                : 1.0f;
    if (!emturn_enabled || !(half_step > 0.0f && half_step < HIGH_FPS_MAX_HALF_STEP)) {
        return EmturnCarryFor(en, q, false);
    }
    return EmturnCarryFor(en, q * half_step, true);
}

float MhxxFpsFixes::ComputeEmtimerSub(u32 en, float lhs, float rhs, MemoryView& mem) const {
    if (!emtimer_enabled || en == 0u || !mem.IsReadable(en + ENT_STEP)) {
        return lhs - rhs;
    }
    const float step = ReadF32(mem, en + ENT_STEP);
    const float dec = (step > 0.0f && step < HIGH_FPS_MAX_STEP) ? (step * 0.5f) : rhs;
    return lhs - dec;
}

// -----------------------------------------------------------------------------
// P2: mashrate, buffcycle, ballista, plcarry
// -----------------------------------------------------------------------------

u32 MhxxFpsFixes::ApplyMashRate(u32 pl, MemoryView& mem) {
    if (pl == 0u || !mem.IsReadable(pl + ENT_STEP) || !mem.IsReadable(pl + PL_LOCAL) ||
        !mem.IsReadable(pl + PL_NEW) || !mem.IsReadable(pl + PL_STATE) ||
        !mem.IsReadable(pl + PL_STATE_REL) || !mem.IsReadable(pl + PL_STATE_NEW)) {
        return 0u;
    }

    const float step = ReadF32(mem, pl + ENT_STEP);
    if (!mashrate_enabled || !(step > 0.0f && step < HIGH_FPS_MAX_STEP)) {
        if ((mem.Read8(pl + PL_LOCAL) & 1u) == 0u) {
            return 0u;
        }
        const bool btn = (mem.Read16(pl + PL_NEW) & 0x05F0u) != 0u;
        const bool stk = (mem.Read32(pl + PL_STATE_NEW) & 0x00FF0000u) != 0u;
        return (btn || stk) ? 1u : 0u;
    }

    int s = 0;
    while (s < MASH_SLOTS - 1 && mash_slots[s].pl != 0u && mash_slots[s].pl != pl) {
        ++s;
    }
    if (mash_slots[s].pl != pl || frame_counter - mash_slots[s].update > 1u) {
        const u32 cur_state = mem.Read32(pl + PL_STATE);
        const u32 cur_rel = mem.Read32(pl + PL_STATE_REL);
        const u32 cur_new = mem.Read32(pl + PL_STATE_NEW);
        // Exact previous-update state reconstructed from 3DS (cur, released, newly-pressed):
        const u32 prev_state = (cur_state & ~cur_new) | cur_rel;
        mash_slots[s].pl = pl;
        mash_slots[s].state = prev_state;
        mash_slots[s].t = SWITCH_STEP - step;
        mash_slots[s].update = frame_counter - 1u;
    }
    if (mash_slots[s].update != frame_counter) {
        mash_slots[s].update = frame_counter;
        mash_slots[s].t += step;
        mash_slots[s].got = false;
        if (mash_slots[s].t >= SWITCH_STEP) {
            const u32 state = mem.Read32(pl + PL_STATE);
            const bool local = (mem.Read8(pl + PL_LOCAL) & 1u) != 0u;
            mash_slots[s].got = local && ((state & ~mash_slots[s].state & MASH_BITS) != 0u);
            mash_slots[s].state = state;
            mash_slots[s].t = std::fmod(mash_slots[s].t, SWITCH_STEP);
        }
    }
    return mash_slots[s].got ? 1u : 0u;
}

u32 MhxxFpsFixes::ComputeBuffcycleReload() const {
    return buffcycle_enabled ? (20u * BUFFCYCLE_UNIT) : 20u;
}

u32 MhxxFpsFixes::ComputeBuffcycleTick(MemoryView& mem) const {
    if (!buffcycle_enabled) {
        return 1u;
    }
    float s = ReadSystemStep(mem) * 0.5f;
    if (!(s > 0.0f && s < HIGH_FPS_MAX_HALF_STEP)) {
        s = 1.0f;
    }
    const u32 t = static_cast<u32>(s * static_cast<float>(BUFFCYCLE_UNIT) + 0.5f);
    return t != 0u ? t : 1u;
}

float* MhxxFpsFixes::BallistaCarryOf(u32 pl, bool make) {
    for (int s = 0; s < BALLISTA_SLOTS; ++s) {
        if (ballista_carry[s].pl == pl) {
            return &ballista_carry[s].frac;
        }
    }
    if (!make) {
        return nullptr;
    }
    const u32 s = ballista_carry_next++ & static_cast<u32>(BALLISTA_SLOTS - 1);
    ballista_carry[s].pl = pl;
    ballista_carry[s].frac = 0.0f;
    return &ballista_carry[s].frac;
}

float MhxxFpsFixes::ComputeBallistaAimAdd(u32 pl, float aim, float add, MemoryView& mem) {
    const float step = (pl != 0u && mem.IsReadable(pl + ENT_STEP)) ? ReadF32(mem, pl + ENT_STEP)
                                                                   : SWITCH_STEP;
    if (!ballista_enabled || !(step > 0.0f && step < HIGH_FPS_MAX_STEP)) {
        return aim + add;
    }
    float* frac = BallistaCarryOf(pl, add != 0.0f);
    float to = aim + add * step * 0.5f;
    if (frac != nullptr) {
        to += *frac;
        *frac = (add == 0.0f || to >= BALLISTA_AIM_MAX || to <= -BALLISTA_AIM_MAX)
                    ? 0.0f
                    : (to - std::trunc(to));
    }
    return to;
}

float MhxxFpsFixes::ComputePlcarryPush(u32 pl, MemoryView& mem) const {
    if (!plcarry_enabled || pl == 0u || !mem.IsReadable(pl + ENT_STEP)) {
        return 2.5f;
    }
    const float step = ReadF32(mem, pl + ENT_STEP);
    if (!(step > 0.0f && step < HIGH_FPS_MAX_STEP)) {
        return 2.5f;
    }
    return 2.5f * step * 0.5f;
}

// -----------------------------------------------------------------------------
// Legacy atkstep & shellstep (W04/W10)
// -----------------------------------------------------------------------------

int MhxxFpsFixes::HeldSlot(u32 shell) const {
    for (int i = 0; i < MAX_HELD; ++i) {
        if (held_shells[i].shell == shell) {
            return i;
        }
    }
    return -1;
}

int MhxxFpsFixes::LastSlot(u32 shell) const {
    for (int i = 0; i < MAX_HELD; ++i) {
        if (last_shells[i].shell == shell) {
            return i;
        }
    }
    return -1;
}

int MhxxFpsFixes::ArrowSlot(u32 shell) const {
    for (int i = 0; i < MAX_HELD; ++i) {
        if (arrows[i].shell == shell) {
            return i;
        }
    }
    return -1;
}

bool MhxxFpsFixes::ApplyAtkPre(u32 at, MemoryView& mem, int& out_slot) {
    out_slot = ATK_SLOTS;
    if (at == 0u || !mem.IsReadable(at + AT_KIND) || !mem.IsReadable(at + AT_OPEN)) {
        return false;
    }

    const u8 kind = mem.Read8(at + AT_KIND);
    if (kind != KIND_MONSTER && (kind != KIND_HUNTER || mem.Read8(at + AT_VIA) != 0u)) {
        return false;
    }

    const float step = ReadSystemStep(mem);
    float delay = ReadF32(mem, at + AT_DELAY);
    float open = ReadF32(mem, at + AT_OPEN);

    int k = 0;
    while (k < ATK_SLOTS && seen_atk[k].at != at) {
        ++k;
    }
    out_slot = k;

    const bool start = k == ATK_SLOTS || delay > seen_atk[k].delay + EPS ||
                       (!(delay > 0.0f) && open > seen_atk[k].open + EPS);

    if (start && step > 0.0f && step < HIGH_FPS_MAX_STEP && mem.Read8(at + AT_ALIVE) != 0u &&
        open > 0.0f) {
        const u32 owner = mem.Read32(at + AT_OWNER);
        const bool use_speed =
            (mem.Read8(at + AT_FLAGS) & 2u) != 0u && owner != 0u && mem.IsReadable(owner + OWN_SPEED);
        const float speed = use_speed ? ReadF32(mem, owner + OWN_SPEED) : 1.0f;
        const float grid = SWITCH_STEP * speed;
        const float d0 = delay > 0.0f ? delay : 0.0f;
        const float end = d0 + open;

        if (grid > 0.01f) {
            const float orig_delay = delay;
            const float orig_open = open;

            const float first =
                grid * std::fmax(1.0f, std::ceil(d0 / grid - EPS)) - 0.5f * step * speed;
            if (first > d0 + EPS && first < end) {
                delay = first;
                open = end - first;
            }

            if (kind == KIND_MONSTER) {
                const float last = grid * std::ceil(end / grid - EPS);
                if (last > end + EPS) {
                    open += last - end;
                }
            }

            if (delay != orig_delay || open != orig_open) {
                WriteF32(mem, at + AT_DELAY, delay);
                WriteF32(mem, at + AT_OPEN, open);
            }
        }
    }

    return true;
}

void MhxxFpsFixes::ApplyAtkPost(u32 at, int slot, MemoryView& mem) {
    if (at == 0u || !mem.IsReadable(at + AT_DELAY) || !mem.IsReadable(at + AT_OPEN)) {
        return;
    }

    int k = slot;
    if (k < 0 || k >= ATK_SLOTS) {
        k = 0;
        while (k < ATK_SLOTS && seen_atk[k].at != at) {
            ++k;
        }
    }
    if (k == ATK_SLOTS) {
        k = static_cast<int>(seen_atk_next++ % static_cast<u32>(ATK_SLOTS));
    }
    seen_atk[k].at = at;
    seen_atk[k].delay = ReadF32(mem, at + AT_DELAY);
    seen_atk[k].open = ReadF32(mem, at + AT_OPEN);
}

MhxxFpsFixes::Grid MhxxFpsFixes::GridBefore(u32 shell, float step, float due, MemoryView& mem) {
    Grid g{};
    if (!mem.IsReadable(shell + SH_AGE)) {
        return g;
    }

    g.age0 = ReadF32(mem, shell + SH_AGE);
    g.end = g.age0 + step;
    g.end30 = g.end;
    if (!(step > 0.0f && step < HIGH_FPS_MAX_STEP)) {
        return g;
    }

    if (due > 0.0f && g.age0 < due - EPS && g.end > due) {
        g.end30 = due;
    }

    const float steps30 = std::fmax(1.0f, std::ceil((g.end30 - 0.05f) / SWITCH_STEP));
    g.off = SWITCH_STEP * steps30 - g.end + EPS;
    WriteF32(mem, shell + SH_AGE, g.age0 + g.off);
    return g;
}

void MhxxFpsFixes::GridAfter(u32 shell, const Grid& g, MemoryView& mem) {
    if (g.off == 0.0f && g.end30 == g.end) {
        return;
    }
    if (!mem.IsReadable(shell + SH_AGE) || !mem.IsReadable(shell + SH_AGE_WAS)) {
        return;
    }

    float age = ReadF32(mem, shell + SH_AGE) - g.off;
    if (age > g.age0 + EPS) {
        age -= g.end - g.end30;
    }
    WriteF32(mem, shell + SH_AGE, age);
    WriteF32(mem, shell + SH_AGE_WAS, ReadF32(mem, shell + SH_AGE_WAS) - g.off);
}

MhxxFpsFixes::PendingW04 MhxxFpsFixes::ApplyW04Pre(u32 shell, MemoryView& mem) {
    PendingW04 state{};
    state.shell = shell;
    state.last_idx = -1;

    if (shell == 0u || !mem.IsReadable(shell + SH_STEP) || !mem.IsReadable(shell + SH_POS + 8u) ||
        !mem.IsReadable(shell + SH_AGE) || !mem.IsReadable(shell + SH_HITS)) {
        return state;
    }

    state.step = ReadF32(mem, shell + SH_STEP);
    state.p0[0] = ReadF32(mem, shell + SH_POS);
    state.p0[1] = ReadF32(mem, shell + SH_POS + 4u);
    state.p0[2] = ReadF32(mem, shell + SH_POS + 8u);
    state.hits = mem.Read8(shell + SH_HITS);

    int l = LastSlot(shell);
    const float cur_age = ReadF32(mem, shell + SH_AGE);
    if (l >= 0 && !(cur_age >= last_shells[l].age && cur_age < last_shells[l].age + HIT_FLIGHT)) {
        last_shells[l].shell = 0;
        l = -1;
    }
    state.last_idx = l;
    state.grid = GridBefore(shell, state.step, l >= 0 ? last_shells[l].age + HIT_FLIGHT : 0.0f, mem);
    return state;
}

void MhxxFpsFixes::ApplyW04Post(const PendingW04& state, MemoryView& mem) {
    const u32 shell = state.shell;
    if (shell == 0u || !mem.IsReadable(shell + SH_POS + 8u) || !mem.IsReadable(shell + SH_AGE) ||
        !mem.IsReadable(shell + SH_AGE_WAS) || !mem.IsReadable(shell + SH_HITS)) {
        return;
    }

    GridAfter(shell, state.grid, mem);

    std::array<float, 3> p{};
    p[0] = ReadF32(mem, shell + SH_POS);
    p[1] = ReadF32(mem, shell + SH_POS + 4u);
    p[2] = ReadF32(mem, shell + SH_POS + 8u);

    int l = state.last_idx;
    if (l >= 0 && last_shells[l].shell != shell) {
        l = LastSlot(shell);
    }
    int k = HeldSlot(shell);

    const u8 hits_after = mem.Read8(shell + SH_HITS);
    if (hits_after != state.hits && state.step > 0.0f && state.step < HIGH_FPS_MAX_STEP) {
        if (l < 0) {
            l = LastSlot(0);
        }
        if (l < 0) {
            l = 0;
        }
        last_shells[l].shell = shell;
        last_shells[l].age = ReadF32(mem, shell + SH_AGE);

        if (k < 0) {
            k = HeldSlot(0);
        }
        if (k < 0) {
            k = 0;
        }
        held_shells[k].shell = shell;
        held_shells[k].left = STOP_FRAMES - state.step;
        return;
    }

    if (k >= 0) {
        const float hold = state.step > 0.0f ? std::fmin(held_shells[k].left, state.step) : 0.0f;
        const float keep = state.step > 0.0f ? 1.0f - hold / state.step : 1.0f;
        held_shells[k].left -= hold;
        if (!(held_shells[k].left > 0.0f)) {
            held_shells[k].shell = 0;
        }
        for (u32 i = 0; i < 3u; ++i) {
            WriteF32(mem, shell + SH_POS + 4u * i, state.p0[i] + (p[i] - state.p0[i]) * keep);
        }
        const float age_was = ReadF32(mem, shell + SH_AGE_WAS);
        const float age_now = ReadF32(mem, shell + SH_AGE);
        WriteF32(mem, shell + SH_AGE, age_was + (age_now - age_was) * keep);
    }
}

MhxxFpsFixes::PendingW10 MhxxFpsFixes::ApplyW10Pre(u32 shell, MemoryView& mem) {
    PendingW10 state{};
    state.shell = shell;

    if (shell == 0u || !mem.IsReadable(shell + SH_STEP) || !mem.IsReadable(shell + SH_POS + 8u) ||
        !mem.IsReadable(shell + AR_VEL + 8u) || !mem.IsReadable(shell + SH_AGE) ||
        !mem.IsReadable(shell + AR_SLOW)) {
        return state;
    }

    state.step = ReadF32(mem, shell + SH_STEP);
    state.timer0 = ReadF32(mem, shell + AR_SLOW);
    for (u32 i = 0; i < 3u; ++i) {
        state.p0[i] = ReadF32(mem, shell + SH_POS + 4u * i);
        state.v0[i] = ReadF32(mem, shell + AR_VEL + 4u * i);
    }

    const int k = ArrowSlot(shell);
    const float due =
        k >= 0 ? ReadF32(mem, shell + SH_AGE) + arrows[k].hit_at - arrows[k].since : 0.0f;
    state.grid = GridBefore(shell, state.step, due, mem);
    return state;
}

void MhxxFpsFixes::ApplyW10Post(const PendingW10& state, MemoryView& mem) {
    const u32 shell = state.shell;
    if (shell == 0u || !mem.IsReadable(shell + SH_POS + 8u) ||
        !mem.IsReadable(shell + AR_VEL + 8u) || !mem.IsReadable(shell + AR_SLOW) ||
        !mem.IsReadable(shell + AR_REARM)) {
        return;
    }

    GridAfter(shell, state.grid, mem);

    const float timer = ReadF32(mem, shell + AR_SLOW);
    int k = ArrowSlot(shell);

    if (state.step > 0.0f && state.step < HIGH_FPS_MAX_STEP && timer > state.timer0 + EPS) {
        const float len = timer + state.step;
        const float from =
            SWITCH_STEP * std::ceil((len - SWITCH_STEP) / SWITCH_STEP - EPS);
        if (k < 0) {
            k = ArrowSlot(0);
        }
        if (k < 0) {
            k = 0;
        }
        arrows[k].shell = shell;
        arrows[k].since = state.step;
        arrows[k].slow_from = from > 0.0f ? from : 0.0f;
        arrows[k].hit_at = arrows[k].slow_from + SWITCH_STEP;
        arrows[k].after = 0.0f;
        arrows[k].after_slowed = 0.0f;
        arrows[k].slowed = false;
    } else if (k >= 0 && state.step > 0.0f) {
        const float t0 = arrows[k].since;
        const float t1 = t0 + state.step;
        arrows[k].since = t1;

        const float slow = std::clamp(
            std::fmin(t1, arrows[k].hit_at) - std::fmax(t0, arrows[k].slow_from), 0.0f,
            state.step);
        const float wait =
            std::clamp(t1 - std::fmax(t0, arrows[k].hit_at), 0.0f, state.step);

        float keep = 1.0f;
        float over = 0.0f;

        if (!arrows[k].slowed && state.timer0 > 0.0f && !(timer > 0.0f)) {
            const float n0 = std::sqrt(state.v0[0] * state.v0[0] + state.v0[1] * state.v0[1] +
                                       state.v0[2] * state.v0[2]);
            const float vx = ReadF32(mem, shell + AR_VEL);
            const float vy = ReadF32(mem, shell + AR_VEL + 4u);
            const float vz = ReadF32(mem, shell + AR_VEL + 8u);
            const float n1 = std::sqrt(vx * vx + vy * vy + vz * vz);
            const float f = n0 > 0.0f ? n1 / n0 : 1.0f;

            over = arrows[k].after_slowed - f * arrows[k].after;
            if (f > 0.0f && f < 1.0f) {
                arrow_factor = f;
            }

            const float wait0 = ReadF32(mem, shell + AR_REARM);
            if (wait0 > 0.0f) {
                WriteF32(mem, shell + AR_REARM, std::fmax(0.0f, wait0 - (SWITCH_STEP - state.step)));
            }
            arrows[k].slowed = true;
        } else if (!arrows[k].slowed && !(timer > 0.0f)) {
            arrows[k].shell = 0;
        } else if (!arrows[k].slowed && slow > 0.0f) {
            keep -= slow * (1.0f - arrow_factor) / state.step;
            arrows[k].after += slow;
            arrows[k].after_slowed += slow * arrow_factor;
        }

        if (arrows[k].shell != 0u) {
            keep -= wait / state.step;
            if (keep < 0.0f) {
                keep = 0.0f;
            }
            for (u32 i = 0; i < 3u; ++i) {
                const float a = ReadF32(mem, shell + SH_POS + 4u * i);
                WriteF32(mem, shell + SH_POS + 4u * i,
                         state.p0[i] + (a - state.p0[i]) * keep - state.v0[i] * over);
            }
            if (t1 >= arrows[k].hit_at - EPS) {
                arrows[k].shell = 0;
            }
        }
    }
}

// -----------------------------------------------------------------------------
// Private SVC dispatcher
// -----------------------------------------------------------------------------

bool MhxxFpsFixes::HandleSvc(u32 swi, ARM_Interface& cpu, Memory::MemorySystem& memory) {
    if ((!active && !limiter_sleep_active) || swi < SVC_ATK_ENTER ||
        swi >= SVC_CRO_BASE + static_cast<u32>(CRO_SPEC_COUNT)) {
        return false;
    }
    CitraMemoryView mem{memory};
    return HandleSvc(swi, cpu, mem);
}

bool MhxxFpsFixes::HandleSvc(u32 swi, ARM_Interface& cpu, MemoryView& mem) {
    if ((!active && !limiter_sleep_active) || swi < SVC_ATK_ENTER ||
        swi >= SVC_CRO_BASE + static_cast<u32>(CRO_SPEC_COUNT)) {
        return false;
    }
    if (swi == SVC_LIMITER_SLEEP) {
        if (!limiter_sleep_active) {
            cpu.SetPC(FN_LIMITER_CMP);
            return true;
        }
        u32 r0 = cpu.GetReg(0);
        u32 r1 = cpu.GetReg(1);
        VAddr next_pc = TRAMP_LIM_EXEC;
        ApplyLimiterSleep(r0, r0, r1, next_pc);
        cpu.SetReg(0, r0);
        cpu.SetReg(1, r1);
        cpu.SetPC(next_pc);
        return true;
    }
    if (!active) {
        return false;
    }

    auto return_to_lr = [&](ARM_Interface& target) {
        const VAddr lr = target.GetReg(14);
        if ((lr & 1u) != 0u) {
            target.SetCPSR(target.GetCPSR() | CPSR_THUMB_BIT);
            target.SetPC(lr & ~1u);
        } else {
            target.SetCPSR(target.GetCPSR() & ~CPSR_THUMB_BIT);
            target.SetPC(lr);
        }
    };

    auto can_push_frame = [&]() -> bool {
        const VAddr sp_frame = cpu.GetReg(13) - 8u;
        return mem.IsReadable(sp_frame) && mem.IsReadable(sp_frame + 4u);
    };

    auto push_frame = [&](VAddr ret_tramp, u32 obj, VAddr& out_sp_frame) -> bool {
        const VAddr orig_sp = cpu.GetReg(13);
        const VAddr orig_lr = cpu.GetReg(14);
        const VAddr sp_frame = orig_sp - 8u;
        if (!mem.IsReadable(sp_frame) || !mem.IsReadable(sp_frame + 4u)) {
            return false;
        }
        mem.Write32(sp_frame, orig_lr);
        mem.Write32(sp_frame + 4u, obj);
        cpu.SetReg(13, sp_frame);
        cpu.SetReg(14, ret_tramp);
        out_sp_frame = sp_frame;
        return true;
    };

    auto pop_frame = [&](VAddr& out_sp_frame, VAddr& out_orig_lr, u32& out_obj) {
        out_sp_frame = cpu.GetReg(13);
        out_orig_lr = mem.Read32(out_sp_frame);
        out_obj = mem.Read32(out_sp_frame + 4u);
        cpu.SetReg(13, out_sp_frame + 8u);
        cpu.SetReg(14, out_orig_lr);
        if ((out_orig_lr & 1u) != 0u) {
            cpu.SetCPSR(cpu.GetCPSR() | CPSR_THUMB_BIT);
            cpu.SetPC(out_orig_lr & ~1u);
        } else {
            cpu.SetCPSR(cpu.GetCPSR() & ~CPSR_THUMB_BIT);
            cpu.SetPC(out_orig_lr);
        }
    };

    // Dynamic CRO mid-function hooks (SVC_CRO_BASE .. SVC_CRO_BASE + 31)
    if (swi >= SVC_CRO_BASE) {
        const u32 idx = swi - SVC_CRO_BASE;
        if (idx >= CRO_SPEC_COUNT || cro_hook_vaddr[idx] == 0u) {
            return false;
        }
        const auto& spec = CRO_HOOK_SPECS[idx];
        const VAddr next_pc = cro_hook_vaddr[idx] + 4u;

        switch (spec.kind) {
        case CroHookKind::EmjumpPos:
            ApplyEmjumpPos(cpu.GetReg(spec.base_reg), spec.axis, spec.jerk, mem);
            break;
        case CroHookKind::EmjumpVel:
            ApplyEmjumpVel(cpu.GetReg(spec.base_reg), spec.axis, spec.jerk, mem);
            break;
        case CroHookKind::EmjumpAcc:
            ApplyEmjumpAcc(cpu.GetReg(spec.base_reg), spec.axis, spec.jerk, mem);
            break;
        case CroHookKind::EmjumpLaunch:
            ApplyEmjumpLaunch(cpu.GetReg(0), cpu.GetReg(4), GetFloatReg(cpu, 0), mem);
            break;
        case CroHookKind::EmturnDiv: {
            const float half_step = ReadSystemStep(mem) * 0.5f;
            const float res = ComputeEmturnDiv(cpu.GetReg(spec.base_reg),
                                               GetFloatReg(cpu, spec.lhs_sreg),
                                               GetFloatReg(cpu, spec.rhs_sreg), half_step);
            SetFloatReg(cpu, spec.dst_sreg, res);
            break;
        }
        case CroHookKind::EmturnPerUpdate: {
            const float res = ComputeEmturnPerUpdate(cpu.GetReg(spec.base_reg),
                                                     GetFloatReg(cpu, spec.lhs_sreg),
                                                     GetFloatReg(cpu, spec.rhs_sreg), mem);
            SetFloatReg(cpu, spec.dst_sreg, res);
            break;
        }
        case CroHookKind::EmtimerSub: {
            const float res = ComputeEmtimerSub(cpu.GetReg(spec.base_reg),
                                                GetFloatReg(cpu, spec.lhs_sreg),
                                                GetFloatReg(cpu, spec.rhs_sreg), mem);
            SetFloatReg(cpu, spec.dst_sreg, res);
            break;
        }
        }
        cpu.SetPC(next_pc);
        return true;
    }

    switch (swi) {
    // ---- Attacks (combat30 B1 or legacy atkstep fallback) ----
    case SVC_ATK_ENTER: {
        const u32 at = cpu.GetReg(0);
        if (combat30_atk_enabled) {
            if (can_push_frame()) {
                int slot = -1;
                u32 sys = 0u;
                float saved_step = SWITCH_STEP;
                const C30AtkAction act =
                    ApplyCombat30AtkPre(at, mem, slot, sys, saved_step);
                if (slot >= 0) {
                    if (act == C30AtkAction::OffHold) {
                        if (mem.IsReadable(at + AT_HIT_MARK)) {
                            mem.Write8(at + AT_HIT_MARK, 0xFFu);
                        }
                        ApplyCombat30AtkPost(at, slot, mem);
                        return_to_lr(cpu);
                        return true;
                    }
                    bool restore_step = false;
                    if (act == C30AtkAction::Tick && sys != 0u && mem.IsReadable(sys + SYS_STEP)) {
                        WriteF32(mem, sys + SYS_STEP, SWITCH_STEP);
                        restore_step = true;
                    } else if (act == C30AtkAction::OffCancelOnly && sys != 0u &&
                               mem.IsReadable(sys + SYS_STEP)) {
                        WriteF32(mem, sys + SYS_STEP, 0.0f);
                        restore_step = true;
                    }
                    VAddr sp_frame = 0;
                    if (push_frame(TRAMP_ATK_RET, at, sp_frame)) {
                        if (pending_atk.size() >= MAX_PENDING) {
                            pending_atk.erase(pending_atk.begin());
                        }
                        pending_atk.push_back(
                            PendingAtk{sp_frame, at, slot, true, restore_step, sys, saved_step});
                    } else if (restore_step) {
                        WriteF32(mem, sys + SYS_STEP, saved_step);
                    }
                }
            }
            cpu.SetPC(TRAMP_ATK_EXEC);
            return true;
        }

        int slot = ATK_SLOTS;
        if (atkstep_enabled && ApplyAtkPre(at, mem, slot)) {
            VAddr sp_frame = 0;
            if (push_frame(TRAMP_ATK_RET, at, sp_frame)) {
                if (pending_atk.size() >= MAX_PENDING) {
                    pending_atk.erase(pending_atk.begin());
                }
                pending_atk.push_back(
                    PendingAtk{sp_frame, at, slot, false, false, 0u, SWITCH_STEP});
            }
        }
        cpu.SetPC(TRAMP_ATK_EXEC);
        return true;
    }
    case SVC_ATK_EXIT: {
        VAddr sp_frame = 0;
        VAddr orig_lr = 0;
        u32 at = 0;
        pop_frame(sp_frame, orig_lr, at);

        PendingAtk entry{};
        bool found = false;
        for (auto it = pending_atk.rbegin(); it != pending_atk.rend(); ++it) {
            if (it->sp_frame == sp_frame && it->at == at) {
                entry = *it;
                pending_atk.erase(std::next(it).base());
                found = true;
                break;
            }
        }
        if (found && entry.combat30) {
            if (entry.restore_step && entry.sys != 0u && mem.IsReadable(entry.sys + SYS_STEP)) {
                WriteF32(mem, entry.sys + SYS_STEP, entry.saved_step);
            }
            ApplyCombat30AtkPost(at, entry.slot, mem);
        } else if (atkstep_enabled) {
            ApplyAtkPost(at, found ? entry.slot : ATK_SLOTS, mem);
        }
        return true;
    }
    case SVC_ATK_ACTIVE: {
        const VAddr lr = cpu.GetReg(14);
        if (combat30_atk_enabled && (lr == LR_HIT_SHAPE || lr == LR_HIT_TEST) &&
            ShouldGateAtkActive(cpu.GetReg(0))) {
            cpu.SetReg(0, 0u);
            return_to_lr(cpu);
            return true;
        }
        cpu.SetPC(TRAMP_ATK_ACTIVE_EXEC);
        return true;
    }

    // ---- Shellstep (W04/W10) ----
    case SVC_W04_ENTER: {
        const u32 shell = cpu.GetReg(0);
        if (shellstep_enabled && can_push_frame()) {
            PendingW04 state = ApplyW04Pre(shell, mem);
            VAddr sp_frame = 0;
            if (push_frame(TRAMP_W04_RET, shell, sp_frame)) {
                state.sp_frame = sp_frame;
                if (pending_w04.size() >= MAX_PENDING) {
                    pending_w04.erase(pending_w04.begin());
                }
                pending_w04.push_back(state);
            }
        }
        cpu.SetPC(TRAMP_W04_EXEC);
        return true;
    }
    case SVC_W04_EXIT: {
        VAddr sp_frame = 0;
        VAddr orig_lr = 0;
        u32 shell = 0;
        pop_frame(sp_frame, orig_lr, shell);

        for (auto it = pending_w04.rbegin(); it != pending_w04.rend(); ++it) {
            if (it->sp_frame == sp_frame && it->shell == shell) {
                const PendingW04 state = *it;
                pending_w04.erase(std::next(it).base());
                if (shellstep_enabled) {
                    ApplyW04Post(state, mem);
                }
                break;
            }
        }
        return true;
    }
    case SVC_W10_ENTER: {
        const u32 shell = cpu.GetReg(0);
        if (shellstep_enabled && can_push_frame()) {
            PendingW10 state = ApplyW10Pre(shell, mem);
            VAddr sp_frame = 0;
            if (push_frame(TRAMP_W10_RET, shell, sp_frame)) {
                state.sp_frame = sp_frame;
                if (pending_w10.size() >= MAX_PENDING) {
                    pending_w10.erase(pending_w10.begin());
                }
                pending_w10.push_back(state);
            }
        }
        cpu.SetPC(TRAMP_W10_EXEC);
        return true;
    }
    case SVC_W10_EXIT: {
        VAddr sp_frame = 0;
        VAddr orig_lr = 0;
        u32 shell = 0;
        pop_frame(sp_frame, orig_lr, shell);

        for (auto it = pending_w10.rbegin(); it != pending_w10.rend(); ++it) {
            if (it->sp_frame == sp_frame && it->shell == shell) {
                const PendingW10 state = *it;
                pending_w10.erase(std::next(it).base());
                if (shellstep_enabled) {
                    ApplyW10Post(state, mem);
                }
                break;
            }
        }
        return true;
    }

    // ---- P0: combowin & stageview ----
    case SVC_COMBOWIN_BEGIN: {
        ApplyCombowinBegin(cpu.GetReg(5), mem);
        const VAddr r4 = cpu.GetReg(4);
        if (mem.IsReadable(r4 + 0x50u)) {
            cpu.SetReg(1, mem.Read32(r4 + 0x50u));
        }
        cpu.SetPC(FN_COMBOWIN_BEGIN + 4u);
        return true;
    }
    case SVC_COMBOWIN_TICK: {
        SetFloatReg(cpu, 1, ComputeCombowinTick(mem));
        cpu.SetPC(FN_COMBOWIN_TICK + 4u);
        return true;
    }
    case SVC_COMBOWIN_END: {
        ApplyCombowinEnd(cpu.GetReg(5), mem);
        const VAddr r4 = cpu.GetReg(4);
        if (mem.IsReadable(r4)) {
            cpu.SetReg(0, mem.Read8(r4));
        }
        cpu.SetPC(FN_COMBOWIN_END + 4u);
        return true;
    }
    case SVC_STAGEVIEW_PUSH: {
        if (ShouldSkipStageviewPush(cpu.GetReg(6), mem)) {
            cpu.SetPC(FN_STAGEVIEW_SKIP_TARGET);
        } else {
            const VAddr r4 = cpu.GetReg(4);
            if (mem.IsReadable(r4)) {
                cpu.SetReg(0, mem.Read32(r4));
            }
            cpu.SetPC(FN_STAGEVIEW_PUSH + 4u);
        }
        return true;
    }

    // ---- P1: combat30 B2 (sHitPush) ----
    case SVC_PUSH_ENTER: {
        float span = SWITCH_STEP;
        float step = SWITCH_STEP;
        const C30PushAction act =
            combat30_push_enabled ? ApplyCombat30PushStep(mem, span, step) : C30PushAction::Bypass;
        if (act == C30PushAction::Bypass) {
            cpu.SetPC(TRAMP_PUSH_EXEC);
            return true;
        }
        if (act == C30PushAction::Tick) {
            if (push_smooth_enabled && can_push_frame()) {
                VAddr sp_frame = 0;
                if (push_frame(TRAMP_PUSH_RET, cpu.GetReg(0), sp_frame)) {
                    if (pending_push.size() >= MAX_PENDING) {
                        pending_push.erase(pending_push.begin());
                    }
                    pending_push.push_back(PendingPush{sp_frame, span, step, true});
                }
            }
            cpu.SetPC(TRAMP_PUSH_EXEC);
            return true;
        }
        // Off-tick: call sHitPush::clear directly, then emit smoothed slices on exit
        if (push_smooth_enabled && can_push_frame()) {
            VAddr sp_frame = 0;
            if (push_frame(TRAMP_PUSH_OFF_RET, cpu.GetReg(0), sp_frame)) {
                if (pending_push.size() >= MAX_PENDING) {
                    pending_push.erase(pending_push.begin());
                }
                pending_push.push_back(PendingPush{sp_frame, span, step, false});
            }
        }
        cpu.SetPC(FN_SPUSH_CLEAR);
        return true;
    }
    case SVC_PUSH_EXIT:
    case SVC_PUSH_OFF_EXIT: {
        VAddr sp_frame = 0;
        VAddr orig_lr = 0;
        u32 obj = 0;
        pop_frame(sp_frame, orig_lr, obj);

        for (auto it = pending_push.rbegin(); it != pending_push.rend(); ++it) {
            if (it->sp_frame == sp_frame) {
                const PendingPush st = *it;
                pending_push.erase(std::next(it).base());
                if (st.is_tick) {
                    PushSnapshotAndSlice(st.span, st.step, mem);
                } else {
                    PushEmitOfftickSlices(st.step, mem);
                }
                break;
            }
        }
        return true;
    }

    // ---- P1: emstall ----
    case SVC_EMSTALL_1: {
        const float scale = ComputeEmstallScale(cpu.GetReg(5), mem);
        const float s1 = GetFloatReg(cpu, 1);
        const float s16 = GetFloatReg(cpu, 16);
        const float s0 = GetFloatReg(cpu, 0);
        SetFloatReg(cpu, 1, s1 + s16 * s0 * scale);
        cpu.SetPC(FN_EMSTALL_1 + 4u);
        return true;
    }
    case SVC_EMSTALL_2: {
        const float scale = ComputeEmstallScale(cpu.GetReg(5), mem);
        SetFloatReg(cpu, 0, GetFloatReg(cpu, 0) + GetFloatReg(cpu, 16) * scale);
        cpu.SetPC(FN_EMSTALL_2 + 4u);
        return true;
    }
    case SVC_EMSTALL_3: {
        const float scale = ComputeEmstallScale(cpu.GetReg(5), mem);
        SetFloatReg(cpu, 0, GetFloatReg(cpu, 0) + GetFloatReg(cpu, 16) * scale);
        cpu.SetPC(FN_EMSTALL_3 + 4u);
        return true;
    }

    // ---- P1: hatestep ----
    case SVC_HATE_ENTER:
    case SVC_NOTICE_ENTER: {
        const bool is_notice = (swi == SVC_NOTICE_ENTER);
        const VAddr exec_tramp = is_notice ? TRAMP_NOTICE_EXEC : TRAMP_HATE_EXEC;
        const VAddr ret_tramp = is_notice ? TRAMP_NOTICE_RET : TRAMP_HATE_RET;
        auto& pending_vec = is_notice ? pending_notice : pending_hate;

        const u32 en = cpu.GetReg(0);
        float saved_step = SWITCH_STEP;
        const HateStepAction act = ApplyHateStepPre(en, is_notice, mem, saved_step);
        if (act == HateStepAction::Skip) {
            return_to_lr(cpu);
            return true;
        }
        if (act == HateStepAction::RunWith2 && can_push_frame()) {
            VAddr sp_frame = 0;
            if (push_frame(ret_tramp, en, sp_frame)) {
                WriteF32(mem, en + ENT_STEP, SWITCH_STEP);
                if (pending_vec.size() >= MAX_PENDING) {
                    pending_vec.erase(pending_vec.begin());
                }
                pending_vec.push_back(PendingStepRestore{sp_frame, en, saved_step});
            }
        }
        cpu.SetPC(exec_tramp);
        return true;
    }
    case SVC_HATE_EXIT:
    case SVC_NOTICE_EXIT: {
        auto& pending_vec = (swi == SVC_NOTICE_EXIT) ? pending_notice : pending_hate;
        VAddr sp_frame = 0;
        VAddr orig_lr = 0;
        u32 en = 0;
        pop_frame(sp_frame, orig_lr, en);

        for (auto it = pending_vec.rbegin(); it != pending_vec.rend(); ++it) {
            if (it->sp_frame == sp_frame && it->en == en) {
                const float saved_step = it->saved_step;
                pending_vec.erase(std::next(it).base());
                if (en != 0u && mem.IsReadable(en + ENT_STEP)) {
                    WriteF32(mem, en + ENT_STEP, saved_step);
                }
                break;
            }
        }
        return true;
    }

    // ---- P1: emjump (code.bin Plesioth hop & Seltas Queen lift) ----
    case SVC_GROUND_ENTER: {
        if (emjump_enabled && cro_roEm010_base != 0u &&
            cpu.GetReg(14) == cro_roEm010_base + RO_EM010_LR_HOP_MOVE && can_push_frame()) {
            PendingHop hop = ApplyPlesiothHopPre(cpu.GetReg(0), mem);
            if (hop.st != 0u) {
                VAddr sp_frame = 0;
                if (push_frame(TRAMP_GROUND_RET, hop.st, sp_frame)) {
                    hop.sp_frame = sp_frame;
                    if (pending_hop.size() >= MAX_PENDING) {
                        pending_hop.erase(pending_hop.begin());
                    }
                    pending_hop.push_back(hop);
                }
            }
        }
        cpu.SetPC(TRAMP_GROUND_EXEC);
        return true;
    }
    case SVC_GROUND_EXIT: {
        VAddr sp_frame = 0;
        VAddr orig_lr = 0;
        u32 st = 0;
        pop_frame(sp_frame, orig_lr, st);

        for (auto it = pending_hop.rbegin(); it != pending_hop.rend(); ++it) {
            if (it->sp_frame == sp_frame && it->st == st) {
                const PendingHop hop = *it;
                pending_hop.erase(std::next(it).base());
                ApplyPlesiothHopPost(hop, cpu.GetReg(0), mem);
                break;
            }
        }
        return true;
    }
    case SVC_MOVE_ENTER: {
        if (emjump_enabled && cro_roEm069_base != 0u &&
            cpu.GetReg(14) == cro_roEm069_base + RO_EM069_LR_LIFT_MOVE && can_push_frame()) {
            PendingLift lift{};
            if (ApplySeltasLiftPre(cpu.GetReg(0), mem, lift)) {
                VAddr sp_frame = 0;
                if (push_frame(TRAMP_MOVE_RET, lift.st, sp_frame)) {
                    lift.sp_frame = sp_frame;
                    if (pending_lift.size() >= MAX_PENDING) {
                        pending_lift.erase(pending_lift.begin());
                    }
                    pending_lift.push_back(lift);
                } else {
                    ApplySeltasLiftPost(lift, mem);
                }
            }
        }
        cpu.SetPC(TRAMP_MOVE_EXEC);
        return true;
    }
    case SVC_MOVE_EXIT: {
        VAddr sp_frame = 0;
        VAddr orig_lr = 0;
        u32 st = 0;
        pop_frame(sp_frame, orig_lr, st);

        for (auto it = pending_lift.rbegin(); it != pending_lift.rend(); ++it) {
            if (it->sp_frame == sp_frame && it->st == st) {
                const PendingLift lift = *it;
                pending_lift.erase(std::next(it).base());
                ApplySeltasLiftPost(lift, mem);
                break;
            }
        }
        return true;
    }

    // ---- P2: mashrate, buffcycle, ballista, plcarry ----
    case SVC_MASH: {
        cpu.SetReg(0, ApplyMashRate(cpu.GetReg(0), mem));
        return_to_lr(cpu);
        return true;
    }
    case SVC_BUFFCYCLE_RELOAD: {
        cpu.SetReg(11, ComputeBuffcycleReload());
        cpu.SetPC(FN_BUFFCYCLE_RELOAD + 4u);
        return true;
    }
    case SVC_BUFFCYCLE_TICK_0: {
        cpu.SetReg(0, cpu.GetReg(0) - ComputeBuffcycleTick(mem));
        cpu.SetPC(FN_BUFFCYCLE_TICK_0 + 4u);
        return true;
    }
    case SVC_BUFFCYCLE_TICK_1: {
        cpu.SetReg(0, cpu.GetReg(0) - ComputeBuffcycleTick(mem));
        cpu.SetPC(FN_BUFFCYCLE_TICK_1 + 4u);
        return true;
    }
    case SVC_BALLISTA_ADD: {
        const float res =
            ComputeBallistaAimAdd(cpu.GetReg(6), GetFloatReg(cpu, 1), GetFloatReg(cpu, 0), mem);
        SetFloatReg(cpu, 1, res);
        cpu.SetPC(FN_BALLISTA_ADD + 4u);
        return true;
    }
    case SVC_PLCARRY_1: {
        SetFloatReg(cpu, 17, ComputePlcarryPush(cpu.GetReg(4), mem));
        cpu.SetPC(FN_PLCARRY_1 + 4u);
        return true;
    }
    case SVC_PLCARRY_2: {
        SetFloatReg(cpu, 17, ComputePlcarryPush(cpu.GetReg(4), mem));
        cpu.SetPC(FN_PLCARRY_2 + 4u);
        return true;
    }
    default:
        return false;
    }
}

} // namespace Core
