#include "Utils/Thread.h"

#if RK_PLATFORM_WINDOWS
#include <Windows.h>
#endif

void SetCurrentThreadName(const char* name)
{
#if RK_PLATFORM_WINDOWS
    const std::string narrow(name);
    const std::wstring wide(narrow.begin(), narrow.end());
    SetThreadDescription(GetCurrentThread(), wide.c_str());
#endif
}
