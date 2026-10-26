#include "Platform.h"

void Platform::SetThreadName(const char* P_Thread_Name)
{
#if RK_PLATFORM_WINDOWS
        const std::string Name(P_Thread_Name);
        const std::wstring Wide(Name.begin(), Name.end());
        SetThreadDescription(GetCurrentThread(), Wide.c_str());
#elif PLATFORM_APPLE
        pthread_setname_np(P_Name.c_str());
#elif PLATFORM_LINUX
        pthread_setname_np(pthread_self(), P_Name.substr(0, 15).c_str());
#endif
}
