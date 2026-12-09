// Copyright 2026 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <chrono>
#include <cmath>
#include <memory>
#include <sstream>
#include <thread>
#include <catch2/catch_test_macros.hpp>
#include "audio_core/hle/hle.h"
#include "common/archives.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/memory.h"
#include "core/perf_stats.h"

using namespace std::chrono_literals;

TEST_CASE("PerfStats::ResetTimingOrigin prevents negative speed and NaN after rewind", "[core]") {
    auto stats = std::make_unique<Core::PerfStats>(0);
    stats->ResetTimingOrigin(10'000'000us);

    stats->BeginSystemFrame();
    std::this_thread::sleep_for(260ms);
    stats->EndSystemFrame();
    stats->EndGameFrame();

    const auto before = stats->GetAndResetStats(10'260'000us);
    REQUIRE(std::isfinite(before.frametime));
    REQUIRE(before.emulation_speed > 0.0);
    REQUIRE(before.system_fps > 0.0);
    REQUIRE(before.game_fps > 0.0);

    // Simulate loading an older savestate (emulated time rewinds from 10.26s to 2.0s)
    // after a brief walltime pause.
    std::this_thread::sleep_for(10ms);
    stats->ResetTimingOrigin(2'000'000us);

    // Polling within the 250ms warmup window preserves last_stats rather than returning
    // 0 FPS, quantization spikes, negative emulation speed, or NaN frametime.
    const auto immediate = stats->GetAndResetStats(2'000'000us);
    REQUIRE(std::isfinite(immediate.frametime));
    CHECK(immediate.system_fps == before.system_fps);
    CHECK(immediate.game_fps == before.game_fps);
    CHECK(immediate.emulation_speed == before.emulation_speed);

    // Even after 1 frame inside the <250ms warmup window, keep accumulating without publishing
    // a noisy short-interval sample.
    stats->BeginSystemFrame();
    std::this_thread::sleep_for(16ms);
    stats->EndSystemFrame();
    stats->EndGameFrame();
    const auto short_window = stats->GetAndResetStats(2'016'667us);
    CHECK(short_window.system_fps == before.system_fps);
    CHECK(short_window.emulation_speed == before.emulation_speed);

    // Once >=250ms has elapsed since ResetTimingOrigin, metrics reflect the post-load window.
    std::this_thread::sleep_for(250ms);
    stats->BeginSystemFrame();
    std::this_thread::sleep_for(5ms);
    stats->EndSystemFrame();
    stats->EndGameFrame();

    const auto after = stats->GetAndResetStats(2'271'667us);
    REQUIRE(std::isfinite(after.frametime));
    CHECK(after.emulation_speed > 0.0);
    CHECK(after.system_fps > 0.0);
    CHECK(after.game_fps > 0.0);
    CHECK(after.system_fps != before.system_fps);
}

TEST_CASE("PerfStats::GetAndResetStats handles backward emulated time without negative speed",
          "[core]") {
    auto stats = std::make_unique<Core::PerfStats>(0);
    stats->ResetTimingOrigin(5'000'000us);

    stats->BeginSystemFrame();
    std::this_thread::sleep_for(260ms);
    stats->EndSystemFrame();
    const auto baseline = stats->GetAndResetStats(5'260'000us);
    REQUIRE(baseline.emulation_speed > 0.0);

    // Even if ResetTimingOrigin wasn't called yet, backward system time must not yield negative
    // speed or NaN.
    const auto rewound = stats->GetAndResetStats(1'000'000us);
    REQUIRE(std::isfinite(rewound.frametime));
    CHECK(rewound.emulation_speed == baseline.emulation_speed);
}

TEST_CASE("FrameLimiter::Reset re-anchors pacing across savestate rewind", "[core]") {
    const u16 saved_limit = Settings::values.frame_limit.GetValue();
    Settings::values.frame_limit.SetValue(100);

    Core::FrameLimiter limiter;
    limiter.Reset(10'000'000us);

    // Advance one normal frame so previous_system_time_us is 10.016s.
    std::this_thread::sleep_for(2ms);
    limiter.DoFrameLimiting(10'016'667us);

    // Simulate a 40ms savestate load stall that rewinds emulated time to 1.0s.
    std::this_thread::sleep_for(40ms);
    limiter.Reset(1'000'000us);

    // Next frame should pace normally (~16.6ms) instead of bursting immediately with -25ms debt
    // or stalling an extra 25ms.
    const auto start = Core::FrameLimiter::Clock::now();
    limiter.DoFrameLimiting(1'016'667us);
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(Core::FrameLimiter::Clock::now() - start);

    Settings::values.frame_limit.SetValue(saved_limit);
    CHECK(elapsed.count() >= 10);
    CHECK(elapsed.count() < 60);
}

TEST_CASE("FrameLimiter backward time guard avoids burst without explicit Reset", "[core]") {
    const u16 saved_limit = Settings::values.frame_limit.GetValue();
    Settings::values.frame_limit.SetValue(100);

    Core::FrameLimiter limiter;
    limiter.Reset(10'000'000us);

    // Backward jump triggers re-anchor immediately without sleeping or banking -25ms debt.
    const auto rewind_start = Core::FrameLimiter::Clock::now();
    limiter.DoFrameLimiting(2'000'000us);
    const auto rewind_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        Core::FrameLimiter::Clock::now() - rewind_start);
    CHECK(rewind_elapsed.count() < 20);

    // Subsequent frame should pace properly (~16.6ms).
    const auto next_start = Core::FrameLimiter::Clock::now();
    limiter.DoFrameLimiting(2'016'667us);
    const auto next_elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        Core::FrameLimiter::Clock::now() - next_start);

    Settings::values.frame_limit.SetValue(saved_limit);
    CHECK(next_elapsed.count() >= 10);
    CHECK(next_elapsed.count() < 60);
}

TEST_CASE("CoreTiming::UpdateClockSpeed restores 300% CPU clock scaling after Timer creation",
          "[core]") {
    Core::Timing timing(2, 100, 0);
    auto timer = timing.GetTimer(0);
    timer->Advance();
    timer->SetNextSlice(Core::Timing::MAX_SLICE_LENGTH);
    const s64 initial_dc = timer->GetDowncount();
    REQUIRE(initial_dc == Core::Timing::MAX_SLICE_LENGTH);

    // At 100% clock, 3000 cycles consumes 3000 downcount.
    timer->AddTicks(3000);
    CHECK(timer->GetDowncount() == initial_dc - 3000);

    // After applying 300% clock speed (as done post-LoadState), 3000 cycles consumes 1000 downcount.
    timing.UpdateClockSpeed(300);
    timer->AddTicks(3000);
    CHECK(timer->GetDowncount() == initial_dc - 4000);
}

TEST_CASE("MemorySystem::Reset preserves backing RAM allocations and clears mappings",
          "[core][memory]") {
    Core::System system;
    Memory::MemorySystem memory{system};

    u8* const fcram_before = memory.GetFCRAMPointer(0);
    u8* const vram_before = memory.GetPhysicalPointer(Memory::VRAM_PADDR);
    u8* const n3ds_before = memory.GetPhysicalPointer(Memory::N3DS_EXTRA_RAM_PADDR);

    auto page_table = std::make_shared<Memory::PageTable>();
    page_table->Clear();
    memory.RegisterPageTable(page_table);
    memory.SetCurrentPageTable(page_table);
    memory.MapMemoryRegion(*page_table, Memory::LINEAR_HEAP_VADDR, Memory::CITRA_PAGE_SIZE,
                           memory.GetFCRAMRef(0));
    memory.RasterizerMarkRegionCached(Memory::FCRAM_PADDR, Memory::CITRA_PAGE_SIZE, true);
    CHECK(page_table->attributes[Memory::LINEAR_HEAP_VADDR >> Memory::CITRA_PAGE_BITS] ==
          Memory::PageType::RasterizerCachedMemory);

    memory.Reset();

    // Backing buffers remain at identical addresses (no 266 MiB reallocation).
    CHECK(memory.GetFCRAMPointer(0) == fcram_before);
    CHECK(memory.GetPhysicalPointer(Memory::VRAM_PADDR) == vram_before);
    CHECK(memory.GetPhysicalPointer(Memory::N3DS_EXTRA_RAM_PADDR) == n3ds_before);
    CHECK(memory.GetCurrentPageTable() == nullptr);

    // Re-mapping after Reset must NOT inherit stale RasterizerCachedMemory marker.
    auto new_page_table = std::make_shared<Memory::PageTable>();
    new_page_table->Clear();
    memory.RegisterPageTable(new_page_table);
    memory.SetCurrentPageTable(new_page_table);
    memory.MapMemoryRegion(*new_page_table, Memory::LINEAR_HEAP_VADDR, Memory::CITRA_PAGE_SIZE,
                           memory.GetFCRAMRef(0));
    CHECK(new_page_table->attributes[Memory::LINEAR_HEAP_VADDR >> Memory::CITRA_PAGE_BITS] ==
          Memory::PageType::Memory);
}

TEST_CASE("DspHle::PrepareForLoadState and RebindTiming cleanly survive Timing replacement",
          "[audio_core][hle]") {
    Core::System system;
    Memory::MemorySystem memory{system};
    auto timing_old = std::make_unique<Core::Timing>(1, 100, 0);

    AudioCore::DspHle hle{system, memory, *timing_old};
    int interrupt_count = 0;
    hle.SetInterruptHandler(
        [&interrupt_count](Service::DSP::InterruptType, AudioCore::DspPipe) { ++interrupt_count; });

    // Initialize DSP HLE audio pipe so state becomes On and pipe has data.
    const std::array<u8, 4> init_cmd = {0, 0, 0, 0};
    hle.PipeWrite(AudioCore::DspPipe::Audio, init_cmd);
    REQUIRE(hle.RecvData(0) == 0); // On
    REQUIRE(hle.GetPipeReadableSize(AudioCore::DspPipe::Audio) > 0);
    hle.GetDspMemory()[0] = 0x5A;

    // PrepareForLoadState must unschedule from old timing, clear pipes/memory, and detach timing.
    hle.PrepareForLoadState();
    CHECK(hle.RecvData(0) == 1); // Off
    CHECK(hle.GetPipeReadableSize(AudioCore::DspPipe::Audio) == 0);
    CHECK(hle.GetDspMemory()[0] == 0);

    // Destroying the old Timing instance must not leave dangling pointers in DspHle.
    timing_old.reset();

    // Rebinding to a brand-new Timing instance and re-scheduling must resume tick callbacks.
    auto timing_new = std::make_unique<Core::Timing>(1, 100, 0);
    hle.RebindTiming(*timing_new, true);
    int new_interrupts = 0;
    hle.SetInterruptHandler(
        [&new_interrupts](Service::DSP::InterruptType, AudioCore::DspPipe) { ++new_interrupts; });
    hle.PipeWrite(AudioCore::DspPipe::Audio, init_cmd);
    const int after_init_interrupts = new_interrupts;
    REQUIRE(after_init_interrupts == 1);

    // Advance new timing past one audio frame (1310720 cycles) to confirm tick callback fires.
    auto timer = timing_new->GetTimer(0);
    timer->Advance();
    timer->SetNextSlice();
    for (int i = 0; i < 80 && new_interrupts == after_init_interrupts; ++i) {
        timer->AddTicks(timer->GetDowncount());
        timer->Advance();
        timer->SetNextSlice();
    }
    CHECK(new_interrupts > after_init_interrupts);
}
