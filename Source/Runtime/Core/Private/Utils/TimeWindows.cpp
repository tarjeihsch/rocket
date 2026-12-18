#if RK_PLATFORM_WINDOWS

#include "Utils/Time.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

static constexpr uint64_t EPOCH_OFFSET = 116444736000000000ULL;

TimeDate TimeDate::FromDate(int P_Year, int P_Month, int P_Day, int P_Hour, int P_Minute, int P_Second)
{
	SYSTEMTIME System_Time = {};
	System_Time.wYear = static_cast<WORD>(P_Year);
	System_Time.wMonth  = static_cast<WORD>(P_Month);
	System_Time.wDay = static_cast<WORD>(P_Day);
	System_Time.wHour = static_cast<WORD>(P_Hour);
	System_Time.wMinute = static_cast<WORD>(P_Minute);
	System_Time.wSecond = static_cast<WORD>(P_Second);

	FILETIME File_Time;
	if (!SystemTimeToFileTime(&System_Time, &File_Time))
	{
		return TimeDate(0);
	}

	uint64_t Ticks = (static_cast<uint64_t>(File_Time.dwHighDateTime) << 32) | File_Time.dwLowDateTime;

	if (Ticks < EPOCH_OFFSET)
	{
		// Underflow
		return TimeDate(0);
	}

	return TimeDate((Ticks - EPOCH_OFFSET) * 100ULL);
}

void TimeDate::ToDate(int& P_Year, int& P_Month, int& P_Day, int& P_Hour, int& P_Minute, int& P_Second) const
{
	uint64_t Ticks_100ns = (M_Ticks / 100ULL) + EPOCH_OFFSET;

	FILETIME File_Time;
	File_Time.dwLowDateTime  = static_cast<DWORD>(Ticks_100ns);
	File_Time.dwHighDateTime = static_cast<DWORD>(Ticks_100ns >> 32);

	SYSTEMTIME System_Time;
	if (!FileTimeToSystemTime(&File_Time, &System_Time))
	{
		P_Year = P_Month = P_Day = P_Hour = P_Minute = P_Second = 0;
		return;
	}

	P_Year   = System_Time.wYear;
	P_Month  = System_Time.wMonth;
	P_Day    = System_Time.wDay;
	P_Hour   = System_Time.wHour;
	P_Minute = System_Time.wMinute;
	P_Second = System_Time.wSecond;
}

uint64_t Clock::GetTicks()
{
	LARGE_INTEGER Ticks;
	QueryPerformanceCounter(&Ticks);
	return static_cast<uint64_t>(Ticks.QuadPart);
}

uint64_t Clock::GetFrequency()
{
	static const uint64_t Frequency = []
	{
		LARGE_INTEGER Value;
		QueryPerformanceFrequency(&Value);
		return static_cast<uint64_t>(Value.QuadPart);
	}();
	return Frequency;
}

#endif
