#include "Utils/Thread.h"

#if RK_PLATFORM_WINDOWS
#include <Windows.h>
#elif RK_PLATFORM_LINUX
#include <cstring>

#include <pthread.h>
#endif

void SetCurrentThreadName(const char* name)
{
#if RK_PLATFORM_WINDOWS
    const std::string narrow(name);
    const std::wstring wide(narrow.begin(), narrow.end());
    SetThreadDescription(GetCurrentThread(), wide.c_str());
#elif RK_PLATFORM_LINUX
    // Linux refuses a name of more than 15 characters, so a longer one is cut.
    char truncated[16] = {};
    std::strncpy(truncated, name, sizeof(truncated) - 1);
    pthread_setname_np(pthread_self(), truncated);
#endif
}
