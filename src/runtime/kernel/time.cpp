// Clocks, sleeping and time zones.
#include "../core/call.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "errors.h"
#include "thread.h"

#include <chrono>
#include <cstring>

using namespace kernel;

namespace {

constexpr int64_t kSecond = 1000000000;

struct TimeSpec {
    int64_t seconds, nanoseconds;
};
struct TimeValue {
    int64_t seconds, microseconds;
};
struct TimeZone {
    int32_t minutes, summer_minutes;
};
struct TimeSeconds {
    int64_t time;
    uint32_t offset, summer;
};

// When the process started, on each clock.
uint64_t first_ticks = host::Ticks(), first_now = host::Now(), first_wall = host::WallTime();
const core::Reset reset([] { first_ticks = host::Ticks(), first_now = host::Now(), first_wall = host::WallTime(); });

int32_t SleepFor(uint64_t nanoseconds) {
    Waiting waiting("sleep", nullptr, nullptr, nanoseconds);
    host::Sleep(nanoseconds);
    return kOk;
}
int32_t SleepFor(const TimeSpec *time, TimeSpec *left) {
    if (!time || time->seconds < 0 || time->nanoseconds < 0 || time->nanoseconds >= kSecond) return kInvalid;
    if (left) *left = {};
    return SleepFor(uint64_t(time->seconds * kSecond + time->nanoseconds));
}

TimeSpec Spec(uint64_t nanoseconds) { return {int64_t(nanoseconds / kSecond), int64_t(nanoseconds % kSecond)}; }

uint64_t ProcessMicroseconds() {
    const uint64_t ticks = host::Ticks() - first_ticks, second = host::TicksPerSecond();
    return ticks / second * 1000000 + ticks % second * 1000000 / second;
}

int32_t Clock(int32_t clock, TimeSpec *time) {
    if (!time) return kFault;
    switch (clock) {
    case 0: case 9: case 10: case 13: *time = Spec(host::WallTime()); return kOk;
    case 4: case 5: case 7: case 8: case 11: case 12: *time = Spec(host::Now()); return kOk;
    case 1: case 2: case 14: *time = Spec(host::ThreadTime()); return kOk; // near enough for the process's
    case 15: *time = Spec(ProcessMicroseconds() * 1000); return kOk;
    case 16: case 17: case 18: case 19: *time = Spec(first_wall + host::Now() - first_now); return kOk; // the network's time
    default: return kInvalid;
    }
}

int32_t Day(TimeValue *time, TimeZone *zone) {
    const uint64_t now = host::WallTime();
    if (time) *time = {int64_t(now / kSecond), int64_t(now % kSecond / 1000)};
    if (zone) {
        const host::Zone here = host::ZoneAt(int64_t(now / kSecond));
        *zone = {here.offset / 60, here.summer / 60};
    }
    return kOk;
}

} // namespace

PS4(int32_t, nanosleep, const TimeSpec *time, TimeSpec *left) { return Posix(SleepFor(time, left)); }
PS4(int32_t, sceKernelNanosleep, const TimeSpec *time, TimeSpec *left) { return Sce(SleepFor(time, left)); }
PS4(int32_t, usleep, uint32_t microseconds) { return SleepFor(uint64_t(microseconds) * 1000); }
PS4_ALSO(sceKernelUsleep, usleep)
PS4(int32_t, sceKernelSleep, uint32_t seconds) { return SleepFor(uint64_t(seconds) * kSecond); }

PS4(int32_t, clock_gettime, int32_t clock, TimeSpec *time) { return Posix(Clock(clock, time)); }
PS4(int32_t, sceKernelClockGettime, int32_t clock, TimeSpec *time) { return Sce(Clock(clock, time)); }
PS4(int32_t, gettimeofday, TimeValue *time, TimeZone *zone) { return Day(time, zone); }
PS4(int32_t, sceKernelGettimeofday, TimeValue *time) { return Day(time, nullptr); }

PS4(int32_t, sceKernelConvertLocaltimeToUtc, int64_t local, int64_t, int64_t *utc, TimeZone *zone, int32_t *summer) {
    if (!zone) return Sce(kInvalid);
    Day(nullptr, zone);
    if (utc) *utc = local - int64_t(zone->minutes + zone->summer_minutes) * 60;
    if (summer) *summer = zone->summer_minutes * 60;
    return 0;
}
PS4(int32_t, sceKernelConvertUtcToLocaltime, int64_t utc, int64_t *local, TimeSeconds *seconds, uint64_t *summer) {
    const host::Zone zone = host::ZoneAt(utc);
    if (local) *local = utc + zone.offset + zone.summer;
    if (seconds) *seconds = {utc, uint32_t(zone.offset), uint32_t(zone.summer)};
    if (summer) *summer = uint64_t(zone.summer);
    return 0;
}

PS4(uint64_t, sceKernelGetProcessTime) { return ProcessMicroseconds(); }
PS4(uint64_t, sceKernelGetProcessTimeCounter) { return host::Ticks() - first_ticks; }
PS4(uint64_t, sceKernelGetProcessTimeCounterFrequency) { return host::TicksPerSecond(); }
PS4_ALSO(sceKernelGetTscFrequency, sceKernelGetProcessTimeCounterFrequency)
PS4(uint64_t, sceKernelReadTsc) { return host::Ticks(); }

// The network library counts microseconds since the year 1.
PS4(int32_t, sceRtcGetCurrentTick, uint64_t *tick) {
    if (!tick) return int32_t(0x80B50002);
    *tick = 62135596800000000 + host::WallTime() / 1000;
    return 0;
}
PS4(int32_t, sceRtcGetCurrentClock, uint16_t *date, int32_t minutes_ahead) {
    if (!date) return int32_t(0x80B50002);
    const uint64_t microseconds = host::WallTime() / 1000 + uint64_t(int64_t(minutes_ahead) * 60000000);
    const auto now = std::chrono::sys_time<std::chrono::microseconds>(std::chrono::microseconds(microseconds));
    const auto day = std::chrono::floor<std::chrono::days>(now);
    const std::chrono::year_month_day calendar(day);
    const std::chrono::hh_mm_ss time(now - day);
    const uint16_t fields[] = {uint16_t(int(calendar.year())), uint16_t(unsigned(calendar.month())), uint16_t(unsigned(calendar.day())),
                               uint16_t(time.hours().count()), uint16_t(time.minutes().count()), uint16_t(time.seconds().count())};
    const auto rest = uint32_t(time.subseconds().count());
    memcpy(date, fields, sizeof fields);
    memcpy(date + 6, &rest, sizeof rest);
    return 0;
}
