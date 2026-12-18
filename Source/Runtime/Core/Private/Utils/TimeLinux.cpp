#if RK_PLATFORM_LINUX

#include "Utils/Time.h"

#include <time.h>

TimeDate TimeDate::FromDate(int P_Year, int P_Month, int P_Day, int P_Hour, int P_Minute, int P_Second)
{
	tm Time_Epoch = {};
	Time_Epoch.tm_year = P_Year - 1900;
	Time_Epoch.tm_mon  = P_Month - 1;
	Time_Epoch.tm_mday = P_Day;
	Time_Epoch.tm_hour = P_Hour;
	Time_Epoch.tm_min  = P_Minute;
	Time_Epoch.tm_sec  = P_Second;

	time_t Time_Since_Epoch = timegm(&Time_Epoch);

	if (Time_Since_Epoch == (time_t)(-1))
	{
		return TimeDate(0);
	}

	if (Time_Since_Epoch < 0)
	{
		return TimeDate(0);
	}

	return TimeDate(static_cast<uint64_t>(Time_Since_Epoch) * TICK_S);
}

void TimeDate::ToDate(int& P_Year, int& P_Month, int& P_Day, int& P_Hour, int& P_Minute, int& P_Second) const
{
	time_t Epoch = static_cast<time_t>(M_Ticks / TICK_S);
	tm Time_Result = {};

	if (!gmtime_r(&Epoch, &Time_Result))
	{
		P_Year = P_Month = P_Day = P_Hour = P_Minute = P_Second = 0;
		return;
	}

	P_Year   = Time_Result.tm_year + 1900;
	P_Month  = Time_Result.tm_mon + 1;
	P_Day    = Time_Result.tm_mday;
	P_Hour   = Time_Result.tm_hour;
	P_Minute = Time_Result.tm_min;
	P_Second = Time_Result.tm_sec;
}

uint64_t Clock::GetTicks()
{
	timespec Ticks;
	clock_gettime(CLOCK_MONOTONIC, &Ticks);
	return static_cast<uint64_t>(Ticks.tv_sec) * TICK_S + Ticks.tv_nsec;
}

uint64_t Clock::GetFrequency()
{
	return TICK_S;
}

#endif
