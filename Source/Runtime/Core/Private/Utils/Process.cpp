#include "Utils/Process.h"

#include <Log.h>

#if defined(_WIN32)

#include <cwchar>
#include <map>

#include <Windows.h>

struct Process::State
{
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    HANDLE output = nullptr;

    ~State()
    {
        for (const HANDLE handle : { job, process, output })
        {
            if (handle != nullptr)
            {
                CloseHandle(handle);
            }
        }
    }
};

struct EnvironmentNameLess
{
    bool operator()(const std::wstring& left, const std::wstring& right) const
    {
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
};

static std::wstring ToWide(const std::string& text)
{
    if (text.empty())
    {
        return {};
    }

    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);

    return wide;
}

static void AppendArgument(std::wstring& command_line, const std::wstring& argument)
{
    if (!command_line.empty())
    {
        command_line += L' ';
    }

    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring::npos)
    {
        command_line += argument;
        return;
    }

    command_line += L'"';

    for (auto character = argument.begin();; ++character)
    {
        size_t backslashes = 0;

        for (; character != argument.end() && *character == L'\\'; ++character)
        {
            ++backslashes;
        }

        if (character == argument.end())
        {
            command_line.append(backslashes * 2, L'\\');
            break;
        }

        command_line.append(*character == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
        command_line += *character;
    }

    command_line += L'"';
}

static std::wstring BuildEnvironment(const ProcessDesc& desc)
{
    std::map<std::wstring, std::wstring, EnvironmentNameLess> variables;

    wchar_t* const block = GetEnvironmentStringsW();

    for (const wchar_t* entry = block; *entry != L'\0'; entry += std::wcslen(entry) + 1)
    {
        const std::wstring text(entry);
        const size_t separator = text.find(L'=', 1);

        if (separator != std::wstring::npos)
        {
            variables[text.substr(0, separator)] = text.substr(separator + 1);
        }
    }

    FreeEnvironmentStringsW(block);

    for (const auto& [name, value] : desc.environment)
    {
        variables[ToWide(name)] = ToWide(value);
    }

    std::wstring result;

    for (const auto& [name, value] : variables)
    {
        result += name;
        result += L'=';
        result += value;
        result += L'\0';
    }

    result += L'\0';

    return result;
}

static DWORD Start(Process::State& state, const ProcessDesc& desc)
{
    SECURITY_ATTRIBUTES security = { sizeof(security), nullptr, TRUE };
    HANDLE write = nullptr;

    if (!CreatePipe(&state.output, &write, &security, 64 * 1024) || !SetHandleInformation(state.output, HANDLE_FLAG_INHERIT, 0))
    {
        return GetLastError();
    }

    state.job = CreateJobObjectW(nullptr, nullptr);

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);

    std::vector<char> attribute_storage(attribute_size);
    const LPPROC_THREAD_ATTRIBUTE_LIST attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());

    std::filesystem::path executable = desc.executable;
    executable.make_preferred();

    std::wstring command_line;
    AppendArgument(command_line, executable.native());

    for (const std::string& argument : desc.arguments)
    {
        AppendArgument(command_line, ToWide(argument));
    }

    std::wstring environment = BuildEnvironment(desc);

    STARTUPINFOEXW startup = {};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = write;
    startup.StartupInfo.hStdError = write;
    startup.lpAttributeList = attributes;

    PROCESS_INFORMATION information = {};
    bool initialized = false;

    // Only the write end of the pipe is inherited, and the child stays suspended until it is
    // in the job, so nothing it starts can outlive the game.
    const bool created = state.job != nullptr
        && SetInformationJobObject(state.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))
        && (initialized = InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size))
        && UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &write, sizeof(write), nullptr, nullptr)
        && CreateProcessW(executable.c_str(), command_line.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
            environment.data(), nullptr, &startup.StartupInfo, &information)
        && AssignProcessToJobObject(state.job, information.hProcess)
        && ResumeThread(information.hThread) != static_cast<DWORD>(-1);

    const DWORD error = created ? ERROR_SUCCESS : GetLastError();

    CloseHandle(write);

    if (initialized)
    {
        DeleteProcThreadAttributeList(attributes);
    }

    if (information.hThread != nullptr)
    {
        CloseHandle(information.hThread);
    }

    state.process = information.hProcess;

    if (!created && state.process != nullptr)
    {
        TerminateProcess(state.process, 1);
    }

    return error;
}

Process::Process(const ProcessDesc& desc)
    : state(std::make_unique<State>())
{
    if (const DWORD error = Start(*state, desc); error != ERROR_SUCCESS)
    {
        Log::Error("[Process] Failed to start %s (error %lu)\n", desc.executable.string().c_str(), error);
    }
}

Process::~Process() = default;

bool Process::IsRunning() const
{
    return state->process != nullptr && WaitForSingleObject(state->process, 0) == WAIT_TIMEOUT;
}

i32 Process::GetExitCode() const
{
    DWORD code = 0;

    return state->process != nullptr && GetExitCodeProcess(state->process, &code) ? static_cast<i32>(code) : -1;
}

void Process::ReadOutput(std::string& output)
{
    DWORD available = 0;

    while (PeekNamedPipe(state->output, nullptr, 0, nullptr, &available, nullptr) && available > 0)
    {
        const size_t offset = output.size();
        output.resize(offset + available);

        DWORD read = 0;
        const bool succeeded = ReadFile(state->output, output.data() + offset, available, &read, nullptr) != FALSE;
        output.resize(offset + (succeeded ? read : 0));

        if (!succeeded)
        {
            return;
        }
    }
}

#else

struct Process::State
{
};

Process::Process(const ProcessDesc& desc)
    : state(std::make_unique<State>())
{
}

Process::~Process() = default;

bool Process::IsRunning() const
{
    return false;
}

i32 Process::GetExitCode() const
{
    return -1;
}

void Process::ReadOutput(std::string& output)
{
}

#endif
