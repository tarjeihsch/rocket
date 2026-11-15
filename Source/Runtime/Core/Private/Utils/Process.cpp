#include "Utils/Process.h"

#include <Log.h>

#if defined(_WIN32)

#include <cwchar>
#include <map>

#include <Windows.h>

static constexpr DWORD PipeSize = 64 * 1024;

struct Process::State
{
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    HANDLE output = nullptr;
    HANDLE channel = nullptr;

    ~State()
    {
        for (const HANDLE handle : { job, process, output, channel })
        {
            if (handle != nullptr)
            {
                CloseHandle(handle);
            }
        }
    }
};

struct ProcessPipe
{
    HANDLE read = nullptr;
    HANDLE write = nullptr;

    ProcessPipe() = default;
    ProcessPipe(const ProcessPipe&) = delete;
    ProcessPipe& operator=(const ProcessPipe&) = delete;

    ~ProcessPipe()
    {
        for (const HANDLE handle : { read, write })
        {
            if (handle != nullptr)
            {
                CloseHandle(handle);
            }
        }
    }

    bool Create()
    {
        SECURITY_ATTRIBUTES attributes = { sizeof(attributes), nullptr, TRUE };

        return CreatePipe(&read, &write, &attributes, PipeSize) && SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
    }

    HANDLE ReleaseRead()
    {
        return std::exchange(read, nullptr);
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

static std::wstring BuildEnvironment(const ProcessDesc& desc, const std::wstring& channel_value)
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

    if (!desc.channel_variable.empty())
    {
        variables[ToWide(desc.channel_variable)] = channel_value;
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

template<typename ProcessState>
static DWORD Start(ProcessState& state, const ProcessDesc& desc)
{
    ProcessPipe output;
    ProcessPipe channel;
    const bool has_channel = !desc.channel_variable.empty();

    if (!output.Create() || (has_channel && !channel.Create()))
    {
        return GetLastError();
    }

    state.job = CreateJobObjectW(nullptr, nullptr);

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

    if (state.job == nullptr || !SetInformationJobObject(state.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
    {
        return GetLastError();
    }

    std::vector<HANDLE> inherited = { output.write };

    if (has_channel)
    {
        inherited.push_back(channel.write);
    }

    SIZE_T attribute_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);

    std::vector<char> attribute_storage(attribute_size);
    const LPPROC_THREAD_ATTRIBUTE_LIST attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());

    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size))
    {
        return GetLastError();
    }

    std::filesystem::path executable = desc.executable;
    executable.make_preferred();

    std::wstring command_line;
    AppendArgument(command_line, executable.native());

    for (const std::string& argument : desc.arguments)
    {
        AppendArgument(command_line, ToWide(argument));
    }

    std::wstring environment = BuildEnvironment(desc, std::to_wstring(reinterpret_cast<uintptr_t>(channel.write)));

    STARTUPINFOEXW startup = {};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.StartupInfo.hStdOutput = output.write;
    startup.StartupInfo.hStdError = output.write;
    startup.lpAttributeList = attributes;

    PROCESS_INFORMATION information = {};

    const bool created = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(), inherited.size() * sizeof(HANDLE), nullptr, nullptr)
        && CreateProcessW(executable.c_str(), command_line.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
            environment.data(), nullptr, &startup.StartupInfo, &information);

    const DWORD create_error = created ? ERROR_SUCCESS : GetLastError();

    DeleteProcThreadAttributeList(attributes);

    if (!created)
    {
        return create_error;
    }

    state.process = information.hProcess;

    // The child stays suspended until it is in the job, so nothing it starts can escape the job.
    const bool contained = AssignProcessToJobObject(state.job, information.hProcess) && ResumeThread(information.hThread) != static_cast<DWORD>(-1);
    const DWORD contain_error = contained ? ERROR_SUCCESS : GetLastError();

    CloseHandle(information.hThread);

    if (!contained)
    {
        TerminateProcess(information.hProcess, 1);
        return contain_error;
    }

    state.output = output.ReleaseRead();
    state.channel = channel.ReleaseRead();

    return ERROR_SUCCESS;
}

template<typename Container>
static void Drain(HANDLE pipe, Container& destination)
{
    DWORD available = 0;

    while (pipe != nullptr && PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) && available > 0)
    {
        const size_t offset = destination.size();
        destination.resize(offset + available);

        DWORD read = 0;
        const bool succeeded = ReadFile(pipe, destination.data() + offset, available, &read, nullptr) != FALSE;
        destination.resize(offset + (succeeded ? read : 0));

        if (!succeeded)
        {
            break;
        }
    }
}

Process::Process(const ProcessDesc& desc)
    : state(std::make_unique<State>())
{
    const DWORD error = Start(*state, desc);

    if (error != ERROR_SUCCESS)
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

    if (state->process == nullptr || !GetExitCodeProcess(state->process, &code))
    {
        return -1;
    }

    return static_cast<i32>(code);
}

void Process::ReadOutput(std::string& output)
{
    Drain(state->output, output);
}

void Process::ReadChannel(std::vector<u8>& bytes)
{
    Drain(state->channel, bytes);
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

void Process::ReadChannel(std::vector<u8>& bytes)
{
}

#endif
