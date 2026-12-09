// Copyright 2026 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>
#include "core/arm/arm_interface.h"
#include "core/core_timing.h"
#include "core/hle/mhxx_fps_fixes.h"
#include "video_core/gpu.h"

namespace {

using Core::MhxxFpsFixes;

class MockMemoryView final : public MhxxFpsFixes::MemoryView {
public:
    bool IsReadable(VAddr addr) const override {
        return bytes.find(addr) != bytes.end();
    }

    u8 Read8(VAddr addr) override {
        auto it = bytes.find(addr);
        return it != bytes.end() ? it->second : 0u;
    }

    u16 Read16(VAddr addr) override {
        return static_cast<u16>(Read8(addr)) | (static_cast<u16>(Read8(addr + 1u)) << 8u);
    }

    u32 Read32(VAddr addr) override {
        u32 value = 0;
        for (u32 i = 0; i < 4u; ++i) {
            value |= static_cast<u32>(Read8(addr + i)) << (8u * i);
        }
        return value;
    }

    void Write8(VAddr addr, u8 value) override {
        bytes[addr] = value;
    }

    void Write16(VAddr addr, u16 value) override {
        bytes[addr] = static_cast<u8>(value & 0xFFu);
        bytes[addr + 1u] = static_cast<u8>((value >> 8u) & 0xFFu);
    }

    void Write32(VAddr addr, u32 value) override {
        for (u32 i = 0; i < 4u; ++i) {
            bytes[addr + i] = static_cast<u8>((value >> (8u * i)) & 0xFFu);
        }
    }

    float ReadF32(VAddr addr) {
        const u32 bits = Read32(addr);
        float value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    void WriteF32(VAddr addr, float value) {
        u32 bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        Write32(addr, bits);
    }

    void MapZeroRegion(VAddr base, u32 size) {
        for (u32 i = 0; i < size; ++i) {
            bytes[base + i] = 0u;
        }
    }

    void InstallValidMhxx140Signature() {
        for (const auto& sig : MhxxFpsFixes::GetCodeSignatures()) {
            Write32(sig.addr, sig.word);
        }
        for (const auto& sig : MhxxFpsFixes::GetLimiterSignatures()) {
            Write32(sig.addr, sig.word);
        }
    }

private:
    std::unordered_map<VAddr, u8> bytes;
};

class MockArmCpu final : public Core::ARM_Interface {
public:
    MockArmCpu() : Core::ARM_Interface(0u, nullptr) {}

    void Run() override {}
    void Step() override {}
    void ClearInstructionCache() override {}
    void InvalidateCacheRange(u32, std::size_t) override {}
    void ClearExclusiveState() override {}
    void SetPageTable(const std::shared_ptr<Memory::PageTable>&) override {}
    void SetPC(u32 addr) override {
        regs[15] = addr;
    }
    u32 GetPC() const override {
        return regs[15];
    }
    u32 GetReg(int index) const override {
        return regs[index];
    }
    void SetReg(int index, u32 value) override {
        regs[index] = value;
    }
    u32 GetVFPReg(int index) const override {
        return vfp[index];
    }
    void SetVFPReg(int index, u32 value) override {
        vfp[index] = value;
    }
    u32 GetVFPSystemReg(VFPSystemRegister) const override {
        return 0;
    }
    void SetVFPSystemReg(VFPSystemRegister, u32) override {}
    u32 GetCPSR() const override {
        return cpsr;
    }
    void SetCPSR(u32 value) override {
        cpsr = value;
    }
    u32 GetCP15Register(CP15Register) const override {
        return 0;
    }
    void SetCP15Register(CP15Register, u32) override {}
    void SaveContext(ThreadContext&) override {}
    void LoadContext(const ThreadContext&) override {}
    void PrepareReschedule() override {}

    void SetFloat(int index, float val) {
        u32 bits = 0;
        std::memcpy(&bits, &val, sizeof(bits));
        vfp[index] = bits;
    }
    float GetFloat(int index) const {
        float val = 0.0f;
        std::memcpy(&val, &vfp[index], sizeof(val));
        return val;
    }

protected:
    std::shared_ptr<Memory::PageTable> GetPageTable() const override {
        return nullptr;
    }

private:
    std::array<u32, 16> regs{};
    std::array<u32, 64> vfp{};
    u32 cpsr{0};
};

bool ApproxEqual(float actual, float expected, float tol = 1e-3f) {
    return std::fabs(actual - expected) <= tol;
}

} // namespace

TEST_CASE("MhxxFpsFixes[Lcd60HzTiming]", "[core]") {
    REQUIRE(VideoCore::FRAME_TICKS == 4468531ull);
    REQUIRE(std::fabs(SCREEN_REFRESH_RATE - 60.0) < 1e-5);
    REQUIRE(Core::Timing::MAX_SLICE_LENGTH == 20000);
    REQUIRE(Core::Timing::MAX_IDLE_SLICE_LENGTH == BASE_CLOCK_RATE_ARM11 / 234);
}

TEST_CASE("MhxxFpsFixes[SignatureAndVirtualTrampolines]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();

    MhxxFpsFixes fixes;
    REQUIRE_FALSE(fixes.IsActive());
    REQUIRE_FALSE(fixes.ReadCode(MhxxFpsFixes::FN_ATK_UPDATE).has_value());

    // Wrong Title ID must not activate.
    fixes.OnGameLoaded(0x0004000000187000ull, mem);
    REQUIRE_FALSE(fixes.IsActive());
    REQUIRE_FALSE(fixes.ReadCode(MhxxFpsFixes::FN_ATK_UPDATE).has_value());

    // Wrong binary version signature must not activate.
    mem.Write32(MhxxFpsFixes::FN_W04_UPDATE, 0xE12FFF1Eu);
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
    REQUIRE_FALSE(fixes.IsActive());

    // Restore valid v1.4.0 signature -> activates.
    mem.InstallValidMhxx140Signature();
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
    REQUIRE(fixes.IsActive());

    // Core hook entries emit private SVCs.
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_ATK_UPDATE) == (0xEF000000u | MhxxFpsFixes::SVC_ATK_ENTER));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_ATK_ACTIVE) == (0xEF000000u | MhxxFpsFixes::SVC_ATK_ACTIVE));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_W04_UPDATE) == (0xEF000000u | MhxxFpsFixes::SVC_W04_ENTER));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_W10_UPDATE) == (0xEF000000u | MhxxFpsFixes::SVC_W10_ENTER));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_LIMITER_CMP) == (0xEF000000u | MhxxFpsFixes::SVC_LIMITER_SLEEP));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_COMBOWIN_BEGIN) == (0xEF000000u | MhxxFpsFixes::SVC_COMBOWIN_BEGIN));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_COMBOWIN_TICK) == (0xEF000000u | MhxxFpsFixes::SVC_COMBOWIN_TICK));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_COMBOWIN_END) == (0xEF000000u | MhxxFpsFixes::SVC_COMBOWIN_END));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_STAGEVIEW_PUSH) == (0xEF000000u | MhxxFpsFixes::SVC_STAGEVIEW_PUSH));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_SPUSH_UPDATE) == (0xEF000000u | MhxxFpsFixes::SVC_PUSH_ENTER));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_EMSTALL_1) == (0xEF000000u | MhxxFpsFixes::SVC_EMSTALL_1));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_EMSTALL_2) == (0xEF000000u | MhxxFpsFixes::SVC_EMSTALL_2));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_EMSTALL_3) == (0xEF000000u | MhxxFpsFixes::SVC_EMSTALL_3));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_HATE) == (0xEF000000u | MhxxFpsFixes::SVC_HATE_ENTER));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_NOTICE) == (0xEF000000u | MhxxFpsFixes::SVC_NOTICE_ENTER));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_GROUND) == (0xEF000000u | MhxxFpsFixes::SVC_GROUND_ENTER));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_MOVE) == (0xEF000000u | MhxxFpsFixes::SVC_MOVE_ENTER));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_MASH) == (0xEF000000u | MhxxFpsFixes::SVC_MASH));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_BUFFCYCLE_RELOAD) == (0xEF000000u | MhxxFpsFixes::SVC_BUFFCYCLE_RELOAD));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_BUFFCYCLE_TICK_0) == (0xEF000000u | MhxxFpsFixes::SVC_BUFFCYCLE_TICK_0));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_BUFFCYCLE_TICK_1) == (0xEF000000u | MhxxFpsFixes::SVC_BUFFCYCLE_TICK_1));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_BALLISTA_ADD) == (0xEF000000u | MhxxFpsFixes::SVC_BALLISTA_ADD));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_PLCARRY_1) == (0xEF000000u | MhxxFpsFixes::SVC_PLCARRY_1));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_PLCARRY_2) == (0xEF000000u | MhxxFpsFixes::SVC_PLCARRY_2));

    // Virtual trampolines emit original prologues, exact ARM branches, and exit SVCs.
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_ATK_EXEC) == MhxxFpsFixes::ORIG_ATK_WORD0);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_ATK_BR) == 0xEA22AFF5u);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_ATK_RET) == 0xEF0000F1u);

    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_W04_EXEC) == MhxxFpsFixes::ORIG_W04_WORD0);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_W04_BR) == 0xEA104096u);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_W04_RET) == 0xEF0000F3u);

    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_W10_EXEC) == MhxxFpsFixes::ORIG_W10_WORD0);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_W10_BR) == 0xEA106A41u);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_W10_RET) == 0xEF0000F5u);

    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_LIM_EXEC) == MhxxFpsFixes::ORIG_LIMITER_WORD0);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_LIM_BR) == 0xEA1E795Au);

    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_ATK_ACTIVE_EXEC) == MhxxFpsFixes::ORIG_ATK_ACTIVE_WORD0);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_PUSH_EXEC) == MhxxFpsFixes::ORIG_SPUSH_WORD0);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_PUSH_RET) == (0xEF000000u | MhxxFpsFixes::SVC_PUSH_EXIT));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_PUSH_OFF_RET) == (0xEF000000u | MhxxFpsFixes::SVC_PUSH_OFF_EXIT));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_HATE_EXEC) == MhxxFpsFixes::ORIG_HATE_WORD0);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_NOTICE_EXEC) == MhxxFpsFixes::ORIG_NOTICE_WORD0);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_GROUND_EXEC) == MhxxFpsFixes::ORIG_GROUND_WORD0);
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::TRAMP_MOVE_EXEC) == MhxxFpsFixes::ORIG_MOVE_WORD0);

    // Unrelated addresses (including user cheat padding caves) stay untouched.
    REQUIRE_FALSE(fixes.ReadCode(0x00BF2500u).has_value());
    REQUIRE_FALSE(fixes.ReadCode(MhxxFpsFixes::FN_ATK_UPDATE + 4u).has_value());

    // If a 3GX plugin patches a hooked entry, CheckGuestCodeModified yields cleanly.
    fixes.CheckGuestCodeModified(mem);
    REQUIRE(fixes.IsActive());
    mem.Write32(MhxxFpsFixes::FN_STAGEVIEW_PUSH, 0xE51FF004u);
    fixes.CheckGuestCodeModified(mem);
    REQUIRE_FALSE(fixes.IsActive());
    REQUIRE_FALSE(fixes.ReadCode(MhxxFpsFixes::FN_ATK_UPDATE).has_value());

    // Re-activate then test explicit Reset().
    mem.InstallValidMhxx140Signature();
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
    REQUIRE(fixes.IsActive());

    fixes.Reset();
    REQUIRE_FALSE(fixes.IsActive());
    REQUIRE_FALSE(fixes.IsGameplayActive());
    REQUIRE_FALSE(fixes.IsLimiterSleepEnabled());
    REQUIRE_FALSE(fixes.ReadCode(MhxxFpsFixes::FN_ATK_UPDATE).has_value());
}

TEST_CASE("MhxxFpsFixes[LimiterDecoupledFromGameplaySignatures]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();

    // Boot-time limiter patch must NOT disable gameplay fixes.
    mem.Write32(MhxxFpsFixes::FN_LIMITER_CMP, 0xE320F000u);
    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
    REQUIRE(fixes.IsActive());
    REQUIRE(fixes.IsGameplayActive());
    REQUIRE(fixes.IsCombat30AtkEnabled());
    REQUIRE(fixes.IsShellStepEnabled());
    REQUIRE_FALSE(fixes.IsLimiterSleepEnabled());
    REQUIRE_FALSE(fixes.ReadCode(MhxxFpsFixes::FN_LIMITER_CMP).has_value());
    REQUIRE_FALSE(fixes.ReadCode(MhxxFpsFixes::TRAMP_LIM_EXEC).has_value());
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_ATK_UPDATE) ==
            (0xEF000000u | MhxxFpsFixes::SVC_ATK_ENTER));

    // Full valid signature enables both; runtime limiter modification disables ONLY limiter sleep.
    mem.InstallValidMhxx140Signature();
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
    REQUIRE(fixes.IsGameplayActive());
    REQUIRE(fixes.IsLimiterSleepEnabled());
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_LIMITER_CMP) ==
            (0xEF000000u | MhxxFpsFixes::SVC_LIMITER_SLEEP));

    mem.Write32(MhxxFpsFixes::FN_LIMITER_SLEEP_CALL, 0xE320F000u);
    fixes.CheckGuestCodeModified(mem);
    REQUIRE(fixes.IsActive());
    REQUIRE(fixes.IsGameplayActive());
    REQUIRE_FALSE(fixes.IsLimiterSleepEnabled());
    REQUIRE_FALSE(fixes.ReadCode(MhxxFpsFixes::FN_LIMITER_CMP).has_value());
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_ATK_UPDATE) ==
            (0xEF000000u | MhxxFpsFixes::SVC_ATK_ENTER));
    REQUIRE(fixes.ReadCode(MhxxFpsFixes::FN_W04_UPDATE) ==
            (0xEF000000u | MhxxFpsFixes::SVC_W04_ENTER));
}

TEST_CASE("MhxxFpsFixes[AtkStepMonsterAndHunterWindows]", "[core]") {
    MockMemoryView mem;
    constexpr VAddr SYS = 0x08001000u;
    constexpr VAddr OWNER = 0x08002000u;
    constexpr VAddr ATK_MON = 0x08003000u;
    constexpr VAddr ATK_HUNTER_WPN = 0x08003200u;
    constexpr VAddr ATK_HUNTER_SHELL = 0x08003400u;

    mem.MapZeroRegion(SYS, 0x100u);
    mem.MapZeroRegion(OWNER, 0x300u);
    mem.MapZeroRegion(ATK_MON, 0x100u);
    mem.MapZeroRegion(ATK_HUNTER_WPN, 0x100u);
    mem.MapZeroRegion(ATK_HUNTER_SHELL, 0x100u);

    mem.Write32(MhxxFpsFixes::G_SYS, SYS);
    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 1.0f); // 60 FPS

    MhxxFpsFixes fixes;

    // 1. Monster attack (Hellblade tail slam: delay=82, open=20, speed=1.207).
    mem.WriteF32(OWNER + MhxxFpsFixes::OWN_SPEED, 1.207f);
    mem.Write8(ATK_MON + MhxxFpsFixes::AT_ALIVE, 1u);
    mem.Write32(ATK_MON + MhxxFpsFixes::AT_OWNER, OWNER);
    mem.Write8(ATK_MON + MhxxFpsFixes::AT_FLAGS, 2u);
    mem.WriteF32(ATK_MON + MhxxFpsFixes::AT_DELAY, 82.0f);
    mem.WriteF32(ATK_MON + MhxxFpsFixes::AT_OPEN, 20.0f);
    mem.Write8(ATK_MON + MhxxFpsFixes::AT_KIND, 2u);

    int slot = -1;
    REQUIRE(fixes.ApplyAtkPre(ATK_MON, mem, slot));
    REQUIRE(ApproxEqual(mem.ReadF32(ATK_MON + MhxxFpsFixes::AT_DELAY), 82.0f));
    REQUIRE(ApproxEqual(mem.ReadF32(ATK_MON + MhxxFpsFixes::AT_OPEN), 21.802f));

    // Simulate one engine countdown step and verify frame 2 does not re-extend.
    mem.WriteF32(ATK_MON + MhxxFpsFixes::AT_DELAY, 82.0f - 1.207f);
    fixes.ApplyAtkPost(ATK_MON, slot, mem);
    const float open_after_start = mem.ReadF32(ATK_MON + MhxxFpsFixes::AT_OPEN);
    REQUIRE(fixes.ApplyAtkPre(ATK_MON, mem, slot));
    REQUIRE(ApproxEqual(mem.ReadF32(ATK_MON + MhxxFpsFixes::AT_OPEN), open_after_start));

    // 2. Hunter weapon attack (Critical Juncture counter: delay=0, open=15, via=0, speed=1.0).
    mem.Write8(ATK_HUNTER_WPN + MhxxFpsFixes::AT_ALIVE, 1u);
    mem.Write8(ATK_HUNTER_WPN + MhxxFpsFixes::AT_VIA, 0u);
    mem.Write8(ATK_HUNTER_WPN + MhxxFpsFixes::AT_FLAGS, 0u);
    mem.WriteF32(ATK_HUNTER_WPN + MhxxFpsFixes::AT_DELAY, 0.0f);
    mem.WriteF32(ATK_HUNTER_WPN + MhxxFpsFixes::AT_OPEN, 15.0f);
    mem.Write8(ATK_HUNTER_WPN + MhxxFpsFixes::AT_KIND, 1u);

    REQUIRE(fixes.ApplyAtkPre(ATK_HUNTER_WPN, mem, slot));
    REQUIRE(ApproxEqual(mem.ReadF32(ATK_HUNTER_WPN + MhxxFpsFixes::AT_DELAY), 1.5f));
    REQUIRE(ApproxEqual(mem.ReadF32(ATK_HUNTER_WPN + MhxxFpsFixes::AT_OPEN), 13.5f));

    // 3. Hunter non-weapon attack (via != 0) must be bypassed untouched.
    mem.Write8(ATK_HUNTER_SHELL + MhxxFpsFixes::AT_ALIVE, 1u);
    mem.Write8(ATK_HUNTER_SHELL + MhxxFpsFixes::AT_VIA, 2u);
    mem.WriteF32(ATK_HUNTER_SHELL + MhxxFpsFixes::AT_DELAY, 0.0f);
    mem.WriteF32(ATK_HUNTER_SHELL + MhxxFpsFixes::AT_OPEN, 15.0f);
    mem.Write8(ATK_HUNTER_SHELL + MhxxFpsFixes::AT_KIND, 1u);

    REQUIRE_FALSE(fixes.ApplyAtkPre(ATK_HUNTER_SHELL, mem, slot));
    REQUIRE(ApproxEqual(mem.ReadF32(ATK_HUNTER_SHELL + MhxxFpsFixes::AT_DELAY), 0.0f));
    REQUIRE(ApproxEqual(mem.ReadF32(ATK_HUNTER_SHELL + MhxxFpsFixes::AT_OPEN), 15.0f));

    // 4. Native 30 FPS (step=2.0 and jitter=1.995) must leave attacks completely untouched.
    fixes.Reset();
    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 1.995f);
    mem.WriteF32(ATK_MON + MhxxFpsFixes::AT_DELAY, 82.0f);
    mem.WriteF32(ATK_MON + MhxxFpsFixes::AT_OPEN, 20.0f);
    REQUIRE(fixes.ApplyAtkPre(ATK_MON, mem, slot));
    REQUIRE(ApproxEqual(mem.ReadF32(ATK_MON + MhxxFpsFixes::AT_DELAY), 82.0f));
    REQUIRE(ApproxEqual(mem.ReadF32(ATK_MON + MhxxFpsFixes::AT_OPEN), 20.0f));
}

TEST_CASE("MhxxFpsFixes[ShellStepBowgunPierce60Fps]", "[core]") {
    MockMemoryView mem;
    constexpr VAddr SHELL = 0x08010000u;
    mem.MapZeroRegion(SHELL, 0x1300u);

    MhxxFpsFixes fixes;

    mem.WriteF32(SHELL + MhxxFpsFixes::SH_STEP, 1.0f);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_POS, 600.0f);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE, 12.0f);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE_WAS, 11.0f);
    mem.Write8(SHELL + MhxxFpsFixes::SH_HITS, 0u);

    auto st = fixes.ApplyW04Pre(SHELL, mem);
    const float engine_seen_age_before_step = mem.ReadF32(SHELL + MhxxFpsFixes::SH_AGE);
    REQUIRE(ApproxEqual(engine_seen_age_before_step, 13.001f));
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE_WAS, engine_seen_age_before_step);
    mem.Write8(SHELL + MhxxFpsFixes::SH_HITS, 1u);
    fixes.ApplyW04Post(st, mem);

    REQUIRE(ApproxEqual(mem.ReadF32(SHELL + MhxxFpsFixes::SH_POS), 600.0f));
    REQUIRE(ApproxEqual(mem.ReadF32(SHELL + MhxxFpsFixes::SH_AGE), 12.0f));

    st = fixes.ApplyW04Pre(SHELL, mem);
    const float age_in = mem.ReadF32(SHELL + MhxxFpsFixes::SH_AGE);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE_WAS, age_in);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE, age_in + 1.0f);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_POS, mem.ReadF32(SHELL + MhxxFpsFixes::SH_POS) + 50.0f);
    fixes.ApplyW04Post(st, mem);

    REQUIRE(ApproxEqual(mem.ReadF32(SHELL + MhxxFpsFixes::SH_POS), 600.0f));
    REQUIRE(ApproxEqual(mem.ReadF32(SHELL + MhxxFpsFixes::SH_AGE), 12.0f));

    for (int f = 0; f < 4; ++f) {
        st = fixes.ApplyW04Pre(SHELL, mem);
        const float a = mem.ReadF32(SHELL + MhxxFpsFixes::SH_AGE);
        mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE_WAS, a);
        mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE, a + 1.0f);
        mem.WriteF32(SHELL + MhxxFpsFixes::SH_POS, mem.ReadF32(SHELL + MhxxFpsFixes::SH_POS) + 50.0f);
        fixes.ApplyW04Post(st, mem);
    }

    REQUIRE(ApproxEqual(mem.ReadF32(SHELL + MhxxFpsFixes::SH_POS), 800.0f));
    REQUIRE(ApproxEqual(mem.ReadF32(SHELL + MhxxFpsFixes::SH_AGE), 16.0f));

    mem.WriteF32(SHELL + MhxxFpsFixes::SH_STEP, 0.01f);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE, 0.0f);
    st = fixes.ApplyW04Pre(SHELL, mem);
    REQUIRE(mem.ReadF32(SHELL + MhxxFpsFixes::SH_AGE) > 0.0f);
    fixes.ApplyW04Post(st, mem);

    fixes.Reset();
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_STEP, 2.0f);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_POS, 100.0f);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE, 12.0f);
    mem.Write8(SHELL + MhxxFpsFixes::SH_HITS, 0u);
    st = fixes.ApplyW04Pre(SHELL, mem);
    REQUIRE(ApproxEqual(mem.ReadF32(SHELL + MhxxFpsFixes::SH_AGE), 12.0f));
    mem.Write8(SHELL + MhxxFpsFixes::SH_HITS, 1u);
    fixes.ApplyW04Post(st, mem);

    st = fixes.ApplyW04Pre(SHELL, mem);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_POS, 200.0f);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE_WAS, 12.0f);
    mem.WriteF32(SHELL + MhxxFpsFixes::SH_AGE, 14.0f);
    fixes.ApplyW04Post(st, mem);
    REQUIRE(ApproxEqual(mem.ReadF32(SHELL + MhxxFpsFixes::SH_POS), 200.0f));
    REQUIRE(ApproxEqual(mem.ReadF32(SHELL + MhxxFpsFixes::SH_AGE), 14.0f));
}

TEST_CASE("MhxxFpsFixes[ShellStepBowPierceArrow60Fps]", "[core]") {
    MockMemoryView mem;
    constexpr VAddr ARROW1 = 0x08020000u;
    constexpr VAddr ARROW2 = 0x08022000u;
    mem.MapZeroRegion(ARROW1, 0x1300u);
    mem.MapZeroRegion(ARROW2, 0x1300u);

    MhxxFpsFixes fixes;

    auto run_arrow_gap = [&](VAddr arrow) {
        mem.WriteF32(arrow + MhxxFpsFixes::SH_STEP, 1.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_POS, 0.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::AR_VEL, 100.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_AGE, 16.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::AR_SLOW, 0.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::AR_REARM, 0.0f);

        auto st = fixes.ApplyW10Pre(arrow, mem);
        float a = mem.ReadF32(arrow + MhxxFpsFixes::SH_AGE);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_AGE_WAS, a);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_AGE, a + 1.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_POS, mem.ReadF32(arrow + MhxxFpsFixes::SH_POS) + 100.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::AR_SLOW, 3.0f);
        fixes.ApplyW10Post(st, mem);

        st = fixes.ApplyW10Pre(arrow, mem);
        a = mem.ReadF32(arrow + MhxxFpsFixes::SH_AGE);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_AGE_WAS, a);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_AGE, a + 1.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_POS, mem.ReadF32(arrow + MhxxFpsFixes::SH_POS) + 100.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::AR_SLOW, 2.0f);
        fixes.ApplyW10Post(st, mem);

        st = fixes.ApplyW10Pre(arrow, mem);
        a = mem.ReadF32(arrow + MhxxFpsFixes::SH_AGE);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_AGE_WAS, a);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_AGE, a + 1.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_POS, mem.ReadF32(arrow + MhxxFpsFixes::SH_POS) + 100.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::AR_SLOW, 1.0f);
        fixes.ApplyW10Post(st, mem);

        st = fixes.ApplyW10Pre(arrow, mem);
        a = mem.ReadF32(arrow + MhxxFpsFixes::SH_AGE);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_AGE_WAS, a);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_AGE, a + 1.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::AR_VEL, 70.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::SH_POS, mem.ReadF32(arrow + MhxxFpsFixes::SH_POS) + 70.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::AR_SLOW, 0.0f);
        mem.WriteF32(arrow + MhxxFpsFixes::AR_REARM, 1.0f);
        fixes.ApplyW10Post(st, mem);
    };

    run_arrow_gap(ARROW1);
    REQUIRE(ApproxEqual(mem.ReadF32(ARROW1 + MhxxFpsFixes::SH_POS), 340.0f));
    REQUIRE(ApproxEqual(mem.ReadF32(ARROW1 + MhxxFpsFixes::AR_REARM), 0.0f));

    run_arrow_gap(ARROW2);
    REQUIRE(ApproxEqual(mem.ReadF32(ARROW2 + MhxxFpsFixes::SH_POS), 340.0f));
    REQUIRE(ApproxEqual(mem.ReadF32(ARROW2 + MhxxFpsFixes::AR_REARM), 0.0f));
}

TEST_CASE("MhxxFpsFixes[LimiterPreciseSleep]", "[core]") {
    auto to_bits = [](float v) {
        u32 bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        return bits;
    };

    const auto sleep_1p5ms = MhxxFpsFixes::ComputeLimiterSleepNs(1.5f);
    REQUIRE(sleep_1p5ms.has_value());
    REQUIRE(*sleep_1p5ms == 1'500'000 - MhxxFpsFixes::LIMITER_SPIN_MARGIN_NS);

    const auto sleep_10p25ms = MhxxFpsFixes::ComputeLimiterSleepNs(10.25f);
    REQUIRE(sleep_10p25ms.has_value());
    REQUIRE(*sleep_10p25ms == 10'250'000 - MhxxFpsFixes::LIMITER_SPIN_MARGIN_NS);

    REQUIRE(MhxxFpsFixes::ComputeLimiterSleepNs(0.015f) == 0);
    REQUIRE(MhxxFpsFixes::ComputeLimiterSleepNs(0.0f) == 0);
    REQUIRE(MhxxFpsFixes::ComputeLimiterSleepNs(-2.5f) == 0);

    REQUIRE_FALSE(MhxxFpsFixes::ComputeLimiterSleepNs(250.0f).has_value());
    REQUIRE_FALSE(
        MhxxFpsFixes::ComputeLimiterSleepNs(std::numeric_limits<float>::quiet_NaN()).has_value());
    REQUIRE_FALSE(
        MhxxFpsFixes::ComputeLimiterSleepNs(std::numeric_limits<float>::infinity()).has_value());

    MhxxFpsFixes fixes;
    {
        u32 r0 = to_bits(1.5f);
        u32 r1 = 0xDEADBEEFu;
        VAddr pc = 0;
        fixes.ApplyLimiterSleep(r0, r0, r1, pc);
        REQUIRE(pc == MhxxFpsFixes::FN_LIMITER_SLEEP_CALL);
        const u64 ns = static_cast<u64>(r0) | (static_cast<u64>(r1) << 32u);
        REQUIRE(ns == static_cast<u64>(1'500'000 - MhxxFpsFixes::LIMITER_SPIN_MARGIN_NS));
    }
    {
        const u32 orig_r0 = to_bits(-0.5f);
        u32 r0 = orig_r0;
        u32 r1 = 0x12345678u;
        VAddr pc = 0;
        fixes.ApplyLimiterSleep(r0, r0, r1, pc);
        REQUIRE(pc == MhxxFpsFixes::FN_LIMITER_SPIN_CHECK);
        REQUIRE(r0 == orig_r0);
        REQUIRE(r1 == 0x12345678u);
    }
    {
        const u32 orig_r0 = to_bits(500.0f);
        u32 r0 = orig_r0;
        u32 r1 = 0x12345678u;
        VAddr pc = 0;
        fixes.ApplyLimiterSleep(r0, r0, r1, pc);
        REQUIRE(pc == MhxxFpsFixes::TRAMP_LIM_EXEC);
        REQUIRE(r0 == orig_r0);
        REQUIRE(r1 == 0x12345678u);
    }
}

TEST_CASE("MhxxFpsFixes[P0Combowin2BtnAnd3Btn]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr SYS = 0x08001000u;
    constexpr VAddr PL = 0x08030000u;
    mem.MapZeroRegion(SYS, 0x100u);
    mem.MapZeroRegion(PL, 0x1200u);
    mem.Write32(MhxxFpsFixes::G_SYS, SYS);
    mem.Write8(PL + MhxxFpsFixes::PL_LOCAL, 1u);

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);

    // 1. 2-button tick scaling: 0.5 at 60 FPS, 0.25 at 120 FPS, 1.0 at 30 FPS or strict.
    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 1.0f);
    REQUIRE(ApproxEqual(fixes.ComputeCombowinTick(mem), 0.5f));
    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 0.5f);
    REQUIRE(ApproxEqual(fixes.ComputeCombowinTick(mem), 0.25f));
    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 2.0f);
    REQUIRE(ApproxEqual(fixes.ComputeCombowinTick(mem), 1.0f));
    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 1.0f);
    fixes.SetCombowinStrictForTesting(true);
    REQUIRE(ApproxEqual(fixes.ComputeCombowinTick(mem), 1.0f));
    fixes.SetCombowinStrictForTesting(false);

    // 2. 3-button (R+X+A) hold-and-wait at 60 FPS (step = 1.0).
    constexpr u16 BTN_R = 0x0040u;
    constexpr u16 BTN_X = 0x0100u;
    constexpr u16 BTN_A = 0x0020u;

    // Frame 0: prime last_pl with no buttons held.
    mem.Write16(PL + MhxxFpsFixes::PL_HELD, 0u);
    mem.Write16(PL + MhxxFpsFixes::PL_NEW, 0u);
    mem.Write32(PL + MhxxFpsFixes::PL_FLAGS, 0u);
    fixes.ApplyCombowinBegin(PL, mem);
    fixes.ApplyCombowinEnd(PL, mem);

    // Frame 1: R already saved in open window, X pressed -> 2 of R+X+A, A not held -> holds X & stops countdown!
    mem.Write16(PL + MhxxFpsFixes::PL_HELD, BTN_R | BTN_X);
    mem.Write16(PL + MhxxFpsFixes::PL_NEW, BTN_X);
    mem.Write32(PL + MhxxFpsFixes::PL_FLAGS, 1u | (static_cast<u32>(BTN_R) << 13u));

    MockArmCpu cpu;
    cpu.SetReg(5, PL);
    cpu.SetReg(4, PL + MhxxFpsFixes::PL_HELD);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_COMBOWIN_BEGIN, cpu, mem));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_COMBOWIN_BEGIN + 4u);
    REQUIRE(cpu.GetReg(1) == (1u | (static_cast<u32>(BTN_R) << 13u)));
    REQUIRE(mem.Read16(PL + MhxxFpsFixes::PL_NEW) == 0u); // X withheld while waiting for A

    // Countdown tick must be frozen (0.0f) while waiting.
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_COMBOWIN_TICK, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(1), 0.0f));

    // End restores original PL_NEW word and executes ldrb r0, [r4].
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_COMBOWIN_END, cpu, mem));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_COMBOWIN_END + 4u);
    REQUIRE(mem.Read16(PL + MhxxFpsFixes::PL_NEW) == BTN_X);
    REQUIRE(cpu.GetReg(0) == (BTN_R & 0xFFu));

    // Frame 2: A arrives! Both held X and new A are delivered together as X|A so R+X+A resolves!
    mem.Write16(PL + MhxxFpsFixes::PL_HELD, BTN_R | BTN_X | BTN_A);
    mem.Write16(PL + MhxxFpsFixes::PL_NEW, BTN_A);
    fixes.ApplyCombowinBegin(PL, mem);
    REQUIRE(mem.Read16(PL + MhxxFpsFixes::PL_NEW) == (BTN_X | BTN_A));
    REQUIRE(ApproxEqual(fixes.ComputeCombowinTick(mem), 0.5f));
    fixes.ApplyCombowinEnd(PL, mem);
    REQUIRE(mem.Read16(PL + MhxxFpsFixes::PL_NEW) == BTN_A);
}

TEST_CASE("MhxxFpsFixes[P0StageviewCutInStack]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr STATE = 0x08040000u;
    constexpr VAddr VIEW = 0x08040100u;
    mem.MapZeroRegion(STATE, 0x20u);
    mem.MapZeroRegion(VIEW, 0x20u);
    mem.Write32(VIEW, 0x00000002u);

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);

    MockArmCpu cpu;
    cpu.SetReg(4, VIEW);
    cpu.SetReg(6, STATE);

    // State 0 (idle): executes original `ldr r0, [r4]` and continues to push.
    mem.Write16(STATE, 0u);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_STAGEVIEW_PUSH, cpu, mem));
    REQUIRE(cpu.GetReg(0) == 2u);
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_STAGEVIEW_PUSH + 4u);

    // State 10 (already showing): skips duplicate push and jumps to 0x003D811C!
    mem.Write16(STATE, 10u);
    cpu.SetReg(0, 0xDEADu);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_STAGEVIEW_PUSH, cpu, mem));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_STAGEVIEW_SKIP_TARGET);
    REQUIRE(cpu.GetReg(0) == 0xDEADu);

    // State 100 (done): does not skip.
    mem.Write16(STATE, 100u);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_STAGEVIEW_PUSH, cpu, mem));
    REQUIRE(cpu.GetReg(0) == 2u);
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_STAGEVIEW_PUSH + 4u);
}

TEST_CASE("MhxxFpsFixes[P1Combat30AttackClockAndActiveGate]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr SYS = 0x08001000u;
    constexpr VAddr OWNER = 0x08002000u;
    constexpr VAddr ATK_MS = 0x08003000u;
    constexpr VAddr ATK_MID = 0x08003200u;
    constexpr VAddr STACK_TOP = 0x0FFFF000u;
    mem.MapZeroRegion(SYS, 0x100u);
    mem.MapZeroRegion(OWNER, 0x300u);
    mem.MapZeroRegion(ATK_MS, 0x100u);
    mem.MapZeroRegion(ATK_MID, 0x100u);
    mem.MapZeroRegion(STACK_TOP - 0x100u, 0x100u);
    mem.Write32(MhxxFpsFixes::G_SYS, SYS);
    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 1.0f); // 60 FPS

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);

    // 1. Motion-start hunter attack (mframe == step * speed == 1.0): off-tick on frame 1, tick on frame 2.
    mem.WriteF32(OWNER + MhxxFpsFixes::OWN_MFRAME, 1.0f);
    mem.WriteF32(OWNER + MhxxFpsFixes::OWN_SPEED, 1.0f);
    mem.Write8(ATK_MS + MhxxFpsFixes::AT_ALIVE, 1u);
    mem.Write32(ATK_MS + MhxxFpsFixes::AT_OWNER, OWNER);
    mem.Write8(ATK_MS + MhxxFpsFixes::AT_VIA, 0u);
    mem.WriteF32(ATK_MS + MhxxFpsFixes::AT_DELAY, 0.0f);
    mem.WriteF32(ATK_MS + MhxxFpsFixes::AT_OPEN, 4.0f);
    mem.Write8(ATK_MS + MhxxFpsFixes::AT_KIND, 1u);

    MockArmCpu cpu;
    cpu.SetReg(13, STACK_TOP);
    cpu.SetReg(14, 0x00123450u);
    cpu.SetReg(0, ATK_MS);

    // Frame 1: OffCancelOnly -> sets SYS_STEP = 0.0f and gates sHitMgr isActive calls!
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_ATK_ENTER, cpu, mem));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::TRAMP_ATK_EXEC);
    REQUIRE(ApproxEqual(mem.ReadF32(SYS + MhxxFpsFixes::SYS_STEP), 0.0f));
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_ATK_EXIT, cpu, mem));
    REQUIRE(ApproxEqual(mem.ReadF32(SYS + MhxxFpsFixes::SYS_STEP), 1.0f));

    // isActive gated for LR_HIT_SHAPE and LR_HIT_TEST, NOT for external callers.
    cpu.SetReg(0, ATK_MS);
    cpu.SetReg(14, MhxxFpsFixes::LR_HIT_SHAPE);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_ATK_ACTIVE, cpu, mem));
    REQUIRE(cpu.GetReg(0) == 0u);
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::LR_HIT_SHAPE);

    cpu.SetReg(0, ATK_MS);
    cpu.SetReg(14, MhxxFpsFixes::LR_HIT_TEST);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_ATK_ACTIVE, cpu, mem));
    REQUIRE(cpu.GetReg(0) == 0u);
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::LR_HIT_TEST);

    cpu.SetReg(0, ATK_MS);
    cpu.SetReg(14, 0x00400000u);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_ATK_ACTIVE, cpu, mem));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::TRAMP_ATK_ACTIVE_EXEC);

    // Frame 2: 30 Hz tick -> sets SYS_STEP = 2.0f and opens isActive gate!
    cpu.SetReg(0, ATK_MS);
    cpu.SetReg(13, STACK_TOP);
    cpu.SetReg(14, 0x00123450u);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_ATK_ENTER, cpu, mem));
    REQUIRE(ApproxEqual(mem.ReadF32(SYS + MhxxFpsFixes::SYS_STEP), 2.0f));
    mem.WriteF32(ATK_MS + MhxxFpsFixes::AT_OPEN, 0.0f); // Final tick drains open to 0
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_ATK_EXIT, cpu, mem));
    REQUIRE(ApproxEqual(mem.ReadF32(SYS + MhxxFpsFixes::SYS_STEP), 1.0f));
    REQUIRE_FALSE(fixes.ShouldGateAtkActive(ATK_MS));

    // Frame 3: OffHold (delay<=0 && open<=0 on off-tick) -> sets AT_HIT_MARK=0xFF and returns to LR!
    mem.Write8(ATK_MS + MhxxFpsFixes::AT_HIT_MARK, 0u);
    cpu.SetReg(0, ATK_MS);
    cpu.SetReg(13, STACK_TOP);
    cpu.SetReg(14, 0x00123450u);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_ATK_ENTER, cpu, mem));
    REQUIRE(mem.Read8(ATK_MS + MhxxFpsFixes::AT_HIT_MARK) == 0xFFu);
    REQUIRE(cpu.GetPC() == 0x00123450u);
    REQUIRE(cpu.GetReg(13) == STACK_TOP);

    // 2. Mid-motion hunter attack (mframe = 84.6 > step * speed): fires Tick IMMEDIATELY on frame 1!
    mem.WriteF32(OWNER + MhxxFpsFixes::OWN_MFRAME, 84.6f);
    mem.Write8(ATK_MID + MhxxFpsFixes::AT_ALIVE, 1u);
    mem.Write32(ATK_MID + MhxxFpsFixes::AT_OWNER, OWNER);
    mem.Write8(ATK_MID + MhxxFpsFixes::AT_VIA, 0u);
    mem.WriteF32(ATK_MID + MhxxFpsFixes::AT_DELAY, 0.0f);
    mem.WriteF32(ATK_MID + MhxxFpsFixes::AT_OPEN, 6.0f);
    mem.Write8(ATK_MID + MhxxFpsFixes::AT_KIND, 1u);
    int slot = -1;
    u32 sys_out = 0;
    float saved = 0.0f;
    REQUIRE(fixes.ApplyCombat30AtkPre(ATK_MID, mem, slot, sys_out, saved) ==
            MhxxFpsFixes::C30AtkAction::Tick);
}

TEST_CASE("MhxxFpsFixes[P1Combat30PushoutClockAndSmoothing]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr SYS = 0x08001000u;
    constexpr VAddr SPLAYER = 0x08004000u;
    constexpr VAddr SENEMY = 0x08004100u;
    constexpr VAddr SOTOMO = 0x08004200u;
    constexpr VAddr PL = 0x08010000u;
    constexpr VAddr EN = 0x08012000u;
    constexpr VAddr EN_ST = 0x08014000u;
    constexpr VAddr OT_ACTIVE = 0x08016000u;
    constexpr VAddr OT_INACTIVE = 0x08018000u;
    constexpr VAddr STACK_TOP = 0x0FFFF000u;

    mem.MapZeroRegion(SYS, 0x100u);
    mem.MapZeroRegion(SPLAYER, 0x80u);
    mem.MapZeroRegion(SENEMY, 0x80u);
    mem.MapZeroRegion(SOTOMO, 0x80u);
    mem.MapZeroRegion(PL, 0x1100u);
    mem.MapZeroRegion(EN, 0x1100u);
    mem.MapZeroRegion(EN_ST, 0x600u);
    mem.MapZeroRegion(OT_ACTIVE, 0x1100u);
    mem.MapZeroRegion(OT_INACTIVE, 0x1100u);
    mem.MapZeroRegion(STACK_TOP - 0x100u, 0x100u);

    mem.Write32(MhxxFpsFixes::G_SYS, SYS);
    mem.Write32(MhxxFpsFixes::G_SPLAYER, SPLAYER);
    mem.Write32(MhxxFpsFixes::G_SENEMY, SENEMY);
    mem.Write32(MhxxFpsFixes::G_SOTOMO, SOTOMO);
    mem.Write32(SPLAYER + MhxxFpsFixes::SINGLETON_SLOTS, PL);
    mem.Write32(SENEMY + MhxxFpsFixes::SINGLETON_SLOTS, EN);
    mem.Write32(EN + MhxxFpsFixes::EN_STATUS, EN_ST);
    mem.Write32(SOTOMO + MhxxFpsFixes::SINGLETON_SLOTS, OT_ACTIVE);
    mem.Write32(SOTOMO + MhxxFpsFixes::SINGLETON_SLOTS + 4u, OT_INACTIVE);
    mem.Write8(OT_ACTIVE + MhxxFpsFixes::OT_INACTIVE, 0u);
    mem.Write8(OT_INACTIVE + MhxxFpsFixes::OT_INACTIVE, 1u);

    // Verify 100% displacement conservation across 60 FPS (2 subframes) and 144 FPS (~4.8 subframes).
    for (const float step : {1.0f, 60.0f / 90.0f, 60.0f / 144.0f}) {
        MhxxFpsFixes fixes;
        fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
        mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, step);
        mem.Write8(PL + MhxxFpsFixes::ENT_AREA, 3u);
        mem.Write8(EN + MhxxFpsFixes::ENT_AREA, 3u);
        mem.Write8(OT_ACTIVE + MhxxFpsFixes::ENT_AREA, 3u);

        float pl_sum = 0.0f;
        float en_sum = 0.0f;
        float ot_sum = 0.0f;
        int tick_count = 0;

        MockArmCpu cpu;
        for (int frame = 0; frame < 10; ++frame) {
            cpu.SetReg(0, 0x08005000u);
            cpu.SetReg(13, STACK_TOP);
            cpu.SetReg(14, 0x00222220u);
            REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_PUSH_ENTER, cpu, mem));
            if (cpu.GetPC() == MhxxFpsFixes::TRAMP_PUSH_EXEC) {
                ++tick_count;
                if (tick_count == 2) {
                    break; // Complete one full 30 Hz pushout cycle!
                }
                // Simulate sHitPush::move writing full 30 Hz pushout vectors.
                mem.WriteF32(PL + MhxxFpsFixes::CH_PUSH_VEC, 12.0f);
                mem.Write8(PL + MhxxFpsFixes::CH_PUSH_FLAG, 1u);
                mem.WriteF32(EN_ST + MhxxFpsFixes::EN_PUSH_VEC, -8.0f);
                mem.Write8(EN_ST + MhxxFpsFixes::EN_PUSH_FLAG, 1u);
                mem.WriteF32(OT_ACTIVE + MhxxFpsFixes::CH_PUSH_VEC, 6.0f);
                mem.Write8(OT_ACTIVE + MhxxFpsFixes::CH_PUSH_FLAG, 1u);
                mem.WriteF32(OT_INACTIVE + MhxxFpsFixes::CH_PUSH_VEC, 99.0f);
                mem.Write8(OT_INACTIVE + MhxxFpsFixes::CH_PUSH_FLAG, 1u);
                REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_PUSH_EXIT, cpu, mem));
            } else {
                // Off-tick routes straight to sHitPush::clear!
                REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_SPUSH_CLEAR);
                mem.WriteF32(PL + MhxxFpsFixes::CH_PUSH_VEC, 0.0f);
                mem.Write8(PL + MhxxFpsFixes::CH_PUSH_FLAG, 0u);
                mem.WriteF32(EN_ST + MhxxFpsFixes::EN_PUSH_VEC, 0.0f);
                mem.Write8(EN_ST + MhxxFpsFixes::EN_PUSH_FLAG, 0u);
                mem.WriteF32(OT_ACTIVE + MhxxFpsFixes::CH_PUSH_VEC, 0.0f);
                mem.Write8(OT_ACTIVE + MhxxFpsFixes::CH_PUSH_FLAG, 0u);
                REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_PUSH_OFF_EXIT, cpu, mem));
            }
            if (mem.Read8(PL + MhxxFpsFixes::CH_PUSH_FLAG) != 0u) {
                pl_sum += mem.ReadF32(PL + MhxxFpsFixes::CH_PUSH_VEC);
            }
            if (mem.Read8(EN_ST + MhxxFpsFixes::EN_PUSH_FLAG) != 0u) {
                en_sum += mem.ReadF32(EN_ST + MhxxFpsFixes::EN_PUSH_VEC);
            }
            if (mem.Read8(OT_ACTIVE + MhxxFpsFixes::CH_PUSH_FLAG) != 0u) {
                ot_sum += mem.ReadF32(OT_ACTIVE + MhxxFpsFixes::CH_PUSH_VEC);
            }
        }
        REQUIRE(ApproxEqual(pl_sum, 12.0f, 1e-2f));
        REQUIRE(ApproxEqual(en_sum, -8.0f, 1e-2f));
        REQUIRE(ApproxEqual(ot_sum, 6.0f, 1e-2f));
    }

    // Area transition cancels remaining smoothed pushout slice immediately.
    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 1.0f);
    mem.Write8(PL + MhxxFpsFixes::ENT_AREA, 3u);
    mem.WriteF32(PL + MhxxFpsFixes::CH_PUSH_VEC, 10.0f);
    mem.Write8(PL + MhxxFpsFixes::CH_PUSH_FLAG, 1u);
    fixes.PushSnapshotAndSlice(2.0f, 1.0f, mem);
    REQUIRE(ApproxEqual(mem.ReadF32(PL + MhxxFpsFixes::CH_PUSH_VEC), 5.0f));
    mem.WriteF32(PL + MhxxFpsFixes::CH_PUSH_VEC, 0.0f);
    mem.Write8(PL + MhxxFpsFixes::CH_PUSH_FLAG, 0u);
    mem.Write8(PL + MhxxFpsFixes::ENT_AREA, 4u); // Zone changed!
    fixes.PushEmitOfftickSlices(1.0f, mem);
    REQUIRE(mem.Read8(PL + MhxxFpsFixes::CH_PUSH_FLAG) == 0u);
}

TEST_CASE("MhxxFpsFixes[P1EmstallTimers]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr EN = 0x08020000u;
    mem.MapZeroRegion(EN, 0x100u);

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);

    MockArmCpu cpu;
    cpu.SetReg(5, EN);

    // 60 FPS (step = 1.0 -> scale = 0.5)
    mem.WriteF32(EN + MhxxFpsFixes::ENT_STEP, 1.0f);
    cpu.SetFloat(1, 100.0f);
    cpu.SetFloat(16, 10.0f);
    cpu.SetFloat(0, 6.0f);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_EMSTALL_1, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(1), 130.0f));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_EMSTALL_1 + 4u);

    cpu.SetFloat(0, 200.0f);
    cpu.SetFloat(16, 10.0f);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_EMSTALL_2, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(0), 205.0f));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_EMSTALL_2 + 4u);

    cpu.SetFloat(0, 50.0f);
    cpu.SetFloat(16, 4.0f);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_EMSTALL_3, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(0), 52.0f));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_EMSTALL_3 + 4u);

    // 30 FPS (step = 2.0 -> scale = 1.0)
    mem.WriteF32(EN + MhxxFpsFixes::ENT_STEP, 2.0f);
    cpu.SetFloat(0, 50.0f);
    cpu.SetFloat(16, 4.0f);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_EMSTALL_3, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(0), 54.0f));
}

TEST_CASE("MhxxFpsFixes[P1HateStepAndNoticeReset]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr EN = 0x08020000u;
    constexpr VAddr ST = 0x08022000u;
    constexpr VAddr STACK_TOP = 0x0FFFF000u;
    mem.MapZeroRegion(EN, 0x1100u);
    mem.MapZeroRegion(ST, 0x400u);
    mem.MapZeroRegion(STACK_TOP - 0x100u, 0x100u);
    mem.Write32(EN + MhxxFpsFixes::EN_STATUS, ST);
    mem.WriteF32(EN + MhxxFpsFixes::ENT_STEP, 1.0f); // 60 FPS

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);

    MockArmCpu cpu;
    int ran = 0;
    for (int f = 0; f < 6; ++f) {
        cpu.SetReg(0, EN);
        cpu.SetReg(13, STACK_TOP);
        cpu.SetReg(14, 0x00333330u);
        REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_HATE_ENTER, cpu, mem));
        if (cpu.GetPC() == MhxxFpsFixes::TRAMP_HATE_EXEC) {
            ++ran;
            REQUIRE(ApproxEqual(mem.ReadF32(EN + MhxxFpsFixes::ENT_STEP), 2.0f));
            REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_HATE_EXIT, cpu, mem));
            REQUIRE(ApproxEqual(mem.ReadF32(EN + MhxxFpsFixes::ENT_STEP), 1.0f));
        } else {
            REQUIRE(cpu.GetPC() == 0x00333330u);
        }
        fixes.OnFrame();
    }
    REQUIRE(ran == 3); // Runs exactly every other frame at 60 FPS (30 Hz)

    // When ST_NOTICE_RESET != 0, FN_NOTICE must bypass gating every frame.
    mem.Write8(ST + MhxxFpsFixes::ST_NOTICE_RESET, 1u);
    for (int f = 0; f < 4; ++f) {
        cpu.SetReg(0, EN);
        cpu.SetReg(13, STACK_TOP);
        cpu.SetReg(14, 0x00333330u);
        REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_NOTICE_ENTER, cpu, mem));
        REQUIRE(cpu.GetPC() == MhxxFpsFixes::TRAMP_NOTICE_EXEC);
        REQUIRE(ApproxEqual(mem.ReadF32(EN + MhxxFpsFixes::ENT_STEP), 1.0f));
    }
}

TEST_CASE("MhxxFpsFixes[P1EmjumpCubicLaunchHopAndLift]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr SYS = 0x08001000u;
    constexpr VAddr EN = 0x08020000u;
    constexpr VAddr ST = 0x08022000u;
    constexpr VAddr STACK_TOP = 0x0FFFF000u;
    mem.MapZeroRegion(SYS, 0x100u);
    mem.MapZeroRegion(EN, 0x1100u);
    mem.MapZeroRegion(ST, 0x100u);
    mem.MapZeroRegion(STACK_TOP - 0x100u, 0x100u);
    mem.Write32(MhxxFpsFixes::G_SYS, SYS);
    mem.Write32(EN + MhxxFpsFixes::EN_STATUS, ST);

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);

    // 1. Cubic Newton forward differences (bear hop with jerk = -0.2):
    //    After 10x 30 FPS updates vs 20x 60 FPS / 80x 240 FPS updates, pos/vel/acc match identically!
    auto sim_cubic = [&](int subframes_per_30) {
        mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 2.0f / static_cast<float>(subframes_per_30));
        mem.WriteF32(ST + MhxxFpsFixes::ST_POS + 4u, 10.0f);
        mem.WriteF32(ST + MhxxFpsFixes::ST_VEL + 4u, 40.0f);
        mem.WriteF32(ST + MhxxFpsFixes::ST_ACC + 4u, -2.0f);
        for (int i = 0; i < 10 * subframes_per_30; ++i) {
            fixes.ApplyEmjumpPos(ST, 1, -0.2f, mem);
            fixes.ApplyEmjumpVel(ST, 1, -0.2f, mem);
            fixes.ApplyEmjumpAcc(ST, 1, -0.2f, mem);
        }
        return std::array<float, 3>{
            mem.ReadF32(ST + MhxxFpsFixes::ST_POS + 4u),
            mem.ReadF32(ST + MhxxFpsFixes::ST_VEL + 4u),
            mem.ReadF32(ST + MhxxFpsFixes::ST_ACC + 4u),
        };
    };
    const auto ref30 = sim_cubic(1);
    const auto res60 = sim_cubic(2);
    const auto res240 = sim_cubic(8);
    for (std::size_t i = 0; i < 3; ++i) {
        REQUIRE(ApproxEqual(res60[i], ref30[i], 1e-3f));
        REQUIRE(ApproxEqual(res240[i], ref30[i], 1e-2f));
    }

    // 2. Uroktor launch (roEms040): 1 move at step=0.25 must displace same 2v + 2a as 30 FPS!
    mem.WriteF32(EN + MhxxFpsFixes::ENT_STEP, 0.25f);
    mem.WriteF32(ST + MhxxFpsFixes::ST_ACC + 4u, -0.6f);
    fixes.ApplyEmjumpLaunch(ST, EN, 100.0f, mem);
    const float v_launch = mem.ReadF32(ST + MhxxFpsFixes::ST_VEL + 4u);
    const float disp_240 = v_launch * 0.25f + 0.5f * (-0.6f) * 0.25f * 0.25f;
    const float disp_30 = 100.0f * 2.0f + 0.5f * (-0.6f) * 4.0f;
    REQUIRE(ApproxEqual(disp_240, disp_30, 1e-2f));

    // 3. Plesioth water hop (roEm010): 60 FPS frame 1 lifted to ground (y=0) is held below ground
    //    so frame 2 reaches ground with speed 132 (matching 30 FPS arc!).
    constexpr VAddr RO_EM010 = 0x01200000u;
    mem.Write32(RO_EM010 + MhxxFpsFixes::RO_EM010_BL_HOP_OFF, MhxxFpsFixes::RO_EM010_ORIG_BL);
    fixes.OnCroLoaded("roEm010", RO_EM010, mem);
    REQUIRE(fixes.GetLoadedRoEm010Base() == RO_EM010);

    mem.WriteF32(EN + MhxxFpsFixes::ENT_STEP, 1.0f);
    mem.WriteF32(ST + MhxxFpsFixes::ST_VEL + 4u, 138.0f);
    mem.WriteF32(ST + MhxxFpsFixes::ST_ACC + 4u, -6.0f);
    mem.WriteF32(ST + MhxxFpsFixes::ST_POS + 4u, -200.0f);

    MockArmCpu cpu;
    cpu.SetReg(0, EN);
    cpu.SetReg(13, STACK_TOP);
    cpu.SetReg(14, RO_EM010 + MhxxFpsFixes::RO_EM010_LR_HOP_MOVE);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_GROUND_ENTER, cpu, mem));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::TRAMP_GROUND_EXEC);
    // Simulate FN_GROUND lifting y from -200 to 0.0 and returning r0 = 1.
    mem.WriteF32(ST + MhxxFpsFixes::ST_POS + 4u, 0.0f);
    cpu.SetReg(0, 1u);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_GROUND_EXIT, cpu, mem));
    // Expected: left = 1.0, rise = 138*1 + 0.5*(-6)*1 = 135 -> y1 = 0 - 135 = -135!
    REQUIRE(ApproxEqual(mem.ReadF32(ST + MhxxFpsFixes::ST_POS + 4u), -135.0f));

    // 4. Seltas Queen lift (roEm069): scales accel by 2/t during FN_MOVE, restores on exit!
    constexpr VAddr RO_EM069 = 0x01300000u;
    mem.Write32(RO_EM069 + MhxxFpsFixes::RO_EM069_BL_LIFT_OFF, MhxxFpsFixes::RO_EM069_ORIG_BL);
    fixes.OnCroLoaded("roEm069", RO_EM069, mem);
    REQUIRE(fixes.GetLoadedRoEm069Base() == RO_EM069);

    mem.WriteF32(EN + MhxxFpsFixes::ENT_STEP, 0.25f); // 240 FPS -> scale 8x
    mem.WriteF32(ST + MhxxFpsFixes::ST_ACC + 0u, 1.0f);
    mem.WriteF32(ST + MhxxFpsFixes::ST_ACC + 4u, 5.0f);
    mem.WriteF32(ST + MhxxFpsFixes::ST_ACC + 8u, -2.0f);

    cpu.SetReg(0, EN);
    cpu.SetReg(13, STACK_TOP);
    cpu.SetReg(14, RO_EM069 + MhxxFpsFixes::RO_EM069_LR_LIFT_MOVE);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_MOVE_ENTER, cpu, mem));
    REQUIRE(ApproxEqual(mem.ReadF32(ST + MhxxFpsFixes::ST_ACC + 4u), 40.0f));
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_MOVE_EXIT, cpu, mem));
    REQUIRE(ApproxEqual(mem.ReadF32(ST + MhxxFpsFixes::ST_ACC + 4u), 5.0f));
}

TEST_CASE("MhxxFpsFixes[P1EmturnDuramborosAndAkantor]", "[core]") {
    MockMemoryView mem;
    constexpr VAddr EN = 0x08020000u;
    mem.MapZeroRegion(EN, 0x100u);
    MhxxFpsFixes fixes;

    // Duramboros 7:32: 1 update at 30 FPS vs 8 updates at 240 FPS with integer truncation carry.
    // b30 = 44.0, a = 5461.0 -> q30 = 124.1136 -> int 124.
    // At 240 FPS (half_step = 0.125): game passes b = 44 * 0.125 = 5.5 -> q = 992.9 -> * 0.125^2 = 15.514.
    // Over 8 updates with carry: trunc sums to 124!
    int sum_dura = 0;
    for (int i = 0; i < 8; ++i) {
        const float turn = fixes.ComputeEmturnDiv(EN, 5461.0f, 44.0f * 0.125f, 0.125f);
        sum_dura += static_cast<int>(turn);
    }
    REQUIRE(sum_dura == 124);

    // Akantor 7:0 / 7:36: 16384 / (motion_len/2) scaled by step/2 with carry.
    // motion_len = 80 (40 30-FPS updates) -> 16384 / 40 = 409.6 per 30 FPS update.
    // Over 10 30-FPS updates = 80 240-FPS updates -> total 4096.
    mem.WriteF32(EN + MhxxFpsFixes::ENT_STEP, 0.25f);
    int sum_aka = 0;
    for (int i = 0; i < 80; ++i) {
        const float turn = fixes.ComputeEmturnPerUpdate(EN, 16384.0f, 40.0f, mem);
        sum_aka += static_cast<int>(turn);
    }
    REQUIRE(sum_aka == 4096);
}

TEST_CASE("MhxxFpsFixes[P1EmtimerDuramborosAndEms004]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr EN = 0x08020000u;
    constexpr VAddr RO_EM055 = 0x01400000u;
    constexpr VAddr RO_EMS004 = 0x01500000u;
    mem.MapZeroRegion(EN, 0x100u);
    mem.Write32(RO_EM055 + 0x4210u, 0xEEC10A00u);
    mem.Write32(RO_EM055 + 0x9F34u, 0xEE700AC1u);
    mem.Write32(RO_EM055 + 0xB648u, 0xEE300A60u);
    mem.Write32(RO_EMS004 + 0x0E58u, 0xEE711A60u);

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
    fixes.OnCroLoaded("roEm055", RO_EM055, mem);
    fixes.OnCroLoaded("roEms004", RO_EMS004, mem);

    mem.WriteF32(EN + MhxxFpsFixes::ENT_STEP, 0.5f); // 120 FPS -> dec = 0.25

    // roEm055 +0x9F34: vsub.f32 s1, s1, s2 (en = r4)
    MockArmCpu cpu;
    cpu.SetReg(4, EN);
    cpu.SetFloat(1, 20.0f);
    cpu.SetFloat(2, 1.0f);
    const auto svc_wait20 = fixes.ReadCode(RO_EM055 + 0x9F34u);
    REQUIRE(svc_wait20.has_value());
    REQUIRE(fixes.HandleSvc(*svc_wait20 & 0x00FFFFFFu, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(1), 19.75f));
    REQUIRE(cpu.GetPC() == RO_EM055 + 0x9F38u);

    // roEm055 +0xB648: vsub.f32 s0, s0, s1 (en = r5!)
    cpu.SetReg(5, EN);
    cpu.SetFloat(0, 90.0f);
    cpu.SetFloat(1, 1.0f);
    const auto svc_wait90 = fixes.ReadCode(RO_EM055 + 0xB648u);
    REQUIRE(svc_wait90.has_value());
    REQUIRE(fixes.HandleSvc(*svc_wait90 & 0x00FFFFFFu, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(0), 89.75f));
    REQUIRE(cpu.GetPC() == RO_EM055 + 0xB64Cu);

    // roEms004 +0x0E58: vsub.f32 s3, s2, s1 (en = r4; s2 and s1 MUST remain untouched!)
    cpu.SetReg(4, EN);
    cpu.SetFloat(2, 12.0f);
    cpu.SetFloat(1, 1.0f);
    const auto svc_hold = fixes.ReadCode(RO_EMS004 + 0x0E58u);
    REQUIRE(svc_hold.has_value());
    REQUIRE(fixes.HandleSvc(*svc_hold & 0x00FFFFFFu, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(3), 11.75f));
    REQUIRE(ApproxEqual(cpu.GetFloat(2), 12.0f));
    REQUIRE(ApproxEqual(cpu.GetFloat(1), 1.0f));
    REQUIRE(cpu.GetPC() == RO_EMS004 + 0x0E5Cu);
}

TEST_CASE("MhxxFpsFixes[P2MashRate30HzSampler]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr PL = 0x08030000u;
    mem.MapZeroRegion(PL, 0x1200u);
    mem.Write8(PL + MhxxFpsFixes::PL_LOCAL, 1u);
    mem.WriteF32(PL + MhxxFpsFixes::ENT_STEP, 0.5f); // 120 FPS (samples every 4th update)

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);

    // Rapid mashing alternating button A (0x0020) every single 120 FPS frame for 8 frames:
    // At 30 Hz cadence, at most 2 samples occur (frames 0 and 4).
    int hits = 0;
    for (int f = 0; f < 8; ++f) {
        const u32 cur = (f % 2 == 0) ? 0x0020u : 0x0000u;
        const u32 prev = (f % 2 == 0) ? 0x0000u : 0x0020u;
        mem.Write16(PL + MhxxFpsFixes::PL_NEW, static_cast<u16>(cur & ~prev));
        mem.Write32(PL + MhxxFpsFixes::PL_STATE, cur);
        mem.Write32(PL + MhxxFpsFixes::PL_STATE_REL, prev & ~cur);
        mem.Write32(PL + MhxxFpsFixes::PL_STATE_NEW, cur & ~prev);

        const u32 r1 = fixes.ApplyMashRate(PL, mem);
        const u32 r2 = fixes.ApplyMashRate(PL, mem); // Multiple calls on same frame must match!
        REQUIRE(r1 == r2);
        hits += static_cast<int>(r1);
        fixes.OnFrame();
    }
    // Frame 0 samples cur=0x20 vs prev=0 -> hit (1); frame 4 samples cur=0x20 vs frame0's 0x20 -> 0!
    // Total hits must be <= 2 (strictly 1 here because alternating every frame aliases at 30 Hz!).
    REQUIRE(hits == 1);

    // 30 FPS bypass: returns exact original leaf check via SVC_MASH.
    mem.WriteF32(PL + MhxxFpsFixes::ENT_STEP, 2.0f);
    mem.Write16(PL + MhxxFpsFixes::PL_NEW, 0x0020u);
    mem.Write32(PL + MhxxFpsFixes::PL_STATE_NEW, 0u);
    MockArmCpu cpu;
    cpu.SetReg(0, PL);
    cpu.SetReg(14, 0x00555550u);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_MASH, cpu, mem));
    REQUIRE(cpu.GetReg(0) == 1u);
    REQUIRE(cpu.GetPC() == 0x00555550u);
}

TEST_CASE("MhxxFpsFixes[P2BuffCycleBallistaPlCarry]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr SYS = 0x08001000u;
    constexpr VAddr PL = 0x08030000u;
    mem.MapZeroRegion(SYS, 0x100u);
    mem.MapZeroRegion(PL, 0x100u);
    mem.Write32(MhxxFpsFixes::G_SYS, SYS);

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
    MockArmCpu cpu;

    // 1. Buffcycle: reload 20*65536, ticks 40 times at 60 FPS and 20 times at 30 FPS.
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_BUFFCYCLE_RELOAD, cpu, mem));
    REQUIRE(cpu.GetReg(11) == 20u * MhxxFpsFixes::BUFFCYCLE_UNIT);
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_BUFFCYCLE_RELOAD + 4u);

    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 1.0f); // 60 FPS -> tick = 32768
    s32 counter = static_cast<s32>(cpu.GetReg(11));
    int frames_60 = 0;
    while (counter > 0) {
        cpu.SetReg(0, static_cast<u32>(counter));
        REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_BUFFCYCLE_TICK_0, cpu, mem));
        counter = static_cast<s32>(cpu.GetReg(0));
        ++frames_60;
    }
    REQUIRE(frames_60 == 40);

    mem.WriteF32(SYS + MhxxFpsFixes::SYS_STEP, 2.0f); // 30 FPS -> tick = 65536
    counter = static_cast<s32>(20u * MhxxFpsFixes::BUFFCYCLE_UNIT);
    int frames_30 = 0;
    while (counter > 0) {
        cpu.SetReg(0, static_cast<u32>(counter));
        REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_BUFFCYCLE_TICK_1, cpu, mem));
        counter = static_cast<s32>(cpu.GetReg(0));
        ++frames_30;
    }
    REQUIRE(frames_30 == 20);

    // 2. Ballista pitch: at 240 FPS (step=0.25), stick=4.2/update -> 0.525/update with carry;
    //    over 8 updates truncated aim advances by trunc(8*0.525) = 4 (exact match to 1 30-FPS step!).
    mem.WriteF32(PL + MhxxFpsFixes::ENT_STEP, 0.25f);
    float aim = 0.0f;
    for (int i = 0; i < 8; ++i) {
        cpu.SetReg(6, PL);
        cpu.SetFloat(1, aim);
        cpu.SetFloat(0, 4.2f);
        REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_BALLISTA_ADD, cpu, mem));
        REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_BALLISTA_ADD + 4u);
        aim = std::trunc(cpu.GetFloat(1));
    }
    REQUIRE(ApproxEqual(aim, 4.0f));

    // Stick release drops fractional carry.
    cpu.SetFloat(1, aim);
    cpu.SetFloat(0, 0.0f);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_BALLISTA_ADD, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(1), 4.2f)); // Remaining 0.2 emitted once, carry now 0
    cpu.SetFloat(1, 4.0f);
    cpu.SetFloat(0, 0.0f);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_BALLISTA_ADD, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(1), 4.0f));

    // 3. Plcarry: both sites scale 2.5f by step/2 at high FPS, 2.5f at 30 FPS.
    cpu.SetReg(4, PL);
    mem.WriteF32(PL + MhxxFpsFixes::ENT_STEP, 1.0f);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_PLCARRY_1, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(17), 1.25f));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_PLCARRY_1 + 4u);

    mem.WriteF32(PL + MhxxFpsFixes::ENT_STEP, 0.25f);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_PLCARRY_2, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(17), 0.3125f));
    REQUIRE(cpu.GetPC() == MhxxFpsFixes::FN_PLCARRY_2 + 4u);

    mem.WriteF32(PL + MhxxFpsFixes::ENT_STEP, 2.0f);
    REQUIRE(fixes.HandleSvc(MhxxFpsFixes::SVC_PLCARRY_1, cpu, mem));
    REQUIRE(ApproxEqual(cpu.GetFloat(17), 2.5f));
}

TEST_CASE("MhxxFpsFixes[CroDynamicLoadUnloadAndValidation]", "[core]") {
    MockMemoryView mem;
    mem.InstallValidMhxx140Signature();
    constexpr VAddr RO_EM057 = 0x01600000u;
    mem.Write32(RO_EM057 + 0x6070u, 0xED810A10u);
    mem.Write32(RO_EM057 + 0x6080u, 0xED810A11u);
    mem.Write32(RO_EM057 + 0x6090u, 0xED810A12u);
    mem.Write32(RO_EM057 + 0x60A4u, 0xED810A04u);
    mem.Write32(RO_EM057 + 0x60B4u, 0xED810A05u);
    mem.Write32(RO_EM057 + 0x60C8u, 0x00000000u); // Deliberate mismatch on 6th site!

    MhxxFpsFixes fixes;
    fixes.OnGameLoaded(MhxxFpsFixes::MHXX_JP_TITLE_ID, mem);
    fixes.OnCroLoaded("roEm057", RO_EM057, mem);

    // 5 valid sites registered, 1 mismatched site rejected.
    REQUIRE(fixes.ActiveCroHookCount() == 5u);
    REQUIRE(fixes.ReadCode(RO_EM057 + 0x6070u).has_value());
    REQUIRE_FALSE(fixes.ReadCode(RO_EM057 + 0x60C8u).has_value());

    // Unloading removes all hooks cleanly.
    fixes.OnCroUnloaded(RO_EM057);
    REQUIRE(fixes.ActiveCroHookCount() == 0u);
    REQUIRE_FALSE(fixes.ReadCode(RO_EM057 + 0x6070u).has_value());
}
