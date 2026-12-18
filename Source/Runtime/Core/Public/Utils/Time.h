#pragma once

#include <Assertion.h>
#include <cmath>
#include <cstdint>
#include <time.h>

static constexpr uint64_t TICK_NS	= 1ULL;
static constexpr uint64_t TICK_US	= 1000ULL * TICK_NS;
static constexpr uint64_t TICK_MS	= 1000ULL * TICK_US;
static constexpr uint64_t TICK_S	= 1000ULL * TICK_MS;

static constexpr uint64_t TICK_M	= 60ULL * TICK_S;
static constexpr uint64_t TICK_H	= 60ULL * TICK_M;
static constexpr uint64_t TICK_D	= 24ULL * TICK_H;

struct Timespan
{
	uint64_t M_Ticks = 0;

	constexpr Timespan() = default;
	constexpr explicit Timespan(const uint64_t P_Ticks)
		: M_Ticks(P_Ticks)
	{
	}

	static constexpr Timespan FromNanoseconds(uint64_t P_Value) { return Timespan(P_Value * TICK_NS); }
	static constexpr Timespan FromMicroseconds(uint64_t P_Value) { return Timespan(P_Value * TICK_US); }
	static constexpr Timespan FromMilliseconds(uint64_t P_Value) { return Timespan(P_Value * TICK_MS); }
	static constexpr Timespan FromSeconds(uint64_t P_Value) { return Timespan(P_Value * TICK_S); }
	static constexpr Timespan FromMinutes(uint64_t P_Value) { return Timespan(P_Value * TICK_M); }
	static constexpr Timespan FromHours(uint64_t P_Value) { return Timespan(P_Value * TICK_H); }
	static constexpr Timespan FromDays(uint64_t P_Value) { return Timespan(P_Value * TICK_D); }

	constexpr double ToNanoseconds() const { return static_cast<double>(M_Ticks) / TICK_NS; }
	constexpr double ToMicroseconds() const { return static_cast<double>(M_Ticks) / TICK_US; }
	constexpr double ToMilliseconds() const { return static_cast<double>(M_Ticks) / TICK_MS; }
	constexpr double ToSeconds() const { return static_cast<double>(M_Ticks) / TICK_S; }
	constexpr double ToMinutes() const { return static_cast<double>(M_Ticks) / TICK_M; }
	constexpr double ToHours() const { return static_cast<double>(M_Ticks) / TICK_H; }
	constexpr double ToDays() const { return static_cast<double>(M_Ticks) / TICK_D; }

	constexpr Timespan operator+(Timespan P_Other) const { return Timespan(M_Ticks + P_Other.M_Ticks); }
	constexpr Timespan operator-(Timespan P_Other) const { return Timespan(M_Ticks - P_Other.M_Ticks); }
	constexpr bool operator<(Timespan P_Other)  const { return M_Ticks < P_Other.M_Ticks; }
	constexpr bool operator>(Timespan P_Other)  const { return M_Ticks > P_Other.M_Ticks; }
	constexpr bool operator<=(Timespan P_Other) const { return M_Ticks <= P_Other.M_Ticks; }
	constexpr bool operator>=(Timespan P_Other) const { return M_Ticks >= P_Other.M_Ticks; }
	constexpr bool operator==(Timespan P_Other) const { return M_Ticks == P_Other.M_Ticks; }
};

struct TimeDate
{
	uint64_t M_Ticks = 0;

	constexpr TimeDate() = default;
	constexpr explicit TimeDate(uint64_t P_Ticks) 
		: M_Ticks(P_Ticks) 
	{
	}

	constexpr Timespan operator-(TimeDate P_Other) const
	{
		return Timespan(M_Ticks - P_Other.M_Ticks);
	}

	constexpr TimeDate operator+(Timespan P_Timespan) const { return TimeDate(M_Ticks + P_Timespan.M_Ticks); }
	constexpr TimeDate operator-(Timespan P_Timespan) const { return TimeDate(M_Ticks - P_Timespan.M_Ticks); }

	constexpr bool operator<(TimeDate P_Other)  const { return M_Ticks < P_Other.M_Ticks; }
	constexpr bool operator>(TimeDate P_Other)  const { return M_Ticks > P_Other.M_Ticks; }
	constexpr bool operator<=(TimeDate P_Other) const { return M_Ticks <= P_Other.M_Ticks; }
	constexpr bool operator>=(TimeDate P_Other) const { return M_Ticks >= P_Other.M_Ticks; }
	constexpr bool operator==(TimeDate P_Other) const { return M_Ticks == P_Other.M_Ticks; }

	static TimeDate Now()
	{
		timespec Time_Now;
		timespec_get(&Time_Now, TIME_UTC);
		return TimeDate(static_cast<uint64_t>(Time_Now.tv_sec) * TICK_S + static_cast<uint64_t>(Time_Now.tv_nsec));
	}

	static TimeDate FromDate(int P_Year, int P_Month, int P_Day, int P_Hour = 0, int P_Minute = 0, int P_Second = 0);

	void ToDate(int &P_Year, int &P_Month, int &P_Day, int &P_Hour, int &P_Minute, int &P_Second) const;
};

struct Clock
{
	static uint64_t GetTicks();
	static uint64_t GetFrequency();

	static Timespan GetDelta(uint64_t P_Start, uint64_t P_End)
	{
		const uint64_t Ticks_Elapsed = P_End - P_Start;
		const uint64_t Frequency = GetFrequency();
		return Timespan((Ticks_Elapsed / Frequency) * TICK_S + ((Ticks_Elapsed % Frequency) * TICK_S) / Frequency);
	}
};
