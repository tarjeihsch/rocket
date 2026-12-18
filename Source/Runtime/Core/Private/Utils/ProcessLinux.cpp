#if RK_PLATFORM_LINUX

#include "Utils/Process.h"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <map>
#include <string_view>

#include <Log.h>

#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

static void WaitPid(pid_t process)
{
    while (waitpid(process, nullptr, 0) < 0 && errno == EINTR)
    {
    }
}

struct Process::State
{
    pid_t process = -1;
    int output = -1;
    bool exited = false;
    i32 exit_code = -1;

    ~State()
    {
        if (process > 0)
        {
            kill(-process, SIGKILL);
            WaitPid(process);
        }

        if (output >= 0)
        {
            close(output);
        }
    }
};

static std::vector<std::string> BuildEnvironment(const ProcessDesc& desc)
{
    std::map<std::string, std::string> variables;

    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry)
    {
        const std::string_view text(*entry);
        const size_t separator = text.find('=');

        if (separator != std::string_view::npos)
        {
            variables[std::string(text.substr(0, separator))] = std::string(text.substr(separator + 1));
        }
    }

    for (const auto& [name, value] : desc.environment)
    {
        variables[name] = value;
    }

    std::vector<std::string> result;

    for (const auto& [name, value] : variables)
    {
        result.push_back(name + '=' + value);
    }

    return result;
}

static std::vector<char*> ToPointers(std::vector<std::string>& strings)
{
    std::vector<char*> pointers;

    for (std::string& text : strings)
    {
        pointers.push_back(text.data());
    }

    pointers.push_back(nullptr);

    return pointers;
}

static void RedirectStream(int source, int target)
{
    if (source < 0)
    {
        return;
    }

    if (source == target)
    {
        // dup2(fd, fd) is a no-op and leaves FD_CLOEXEC set.
        fcntl(target, F_SETFD, 0);
    }
    else
    {
        dup2(source, target);
    }
}

static int Start(Process::State& state, const ProcessDesc& desc)
{
    std::vector<std::string> arguments = { desc.executable.string() };
    arguments.insert(arguments.end(), desc.arguments.begin(), desc.arguments.end());

    std::vector<std::string> environment = BuildEnvironment(desc);

    // Built before the fork, since the child of a program with threads may not allocate.
    const std::vector<char*> argv = ToPointers(arguments);
    const std::vector<char*> envp = ToPointers(environment);

    int output[2] = { -1, -1 };
    int failure[2] = { -1, -1 };

    if (pipe2(output, O_CLOEXEC) != 0)
    {
        return errno;
    }

    if (pipe2(failure, O_CLOEXEC) != 0)
    {
        const int error = errno;
        close(output[0]);
        close(output[1]);
        return error;
    }

    const pid_t parent = getpid();
    const pid_t child = fork();

    if (child == 0)
    {
        setpgid(0, 0);
        prctl(PR_SET_PDEATHSIG, SIGKILL);

        if (getppid() != parent)
        {
            _exit(127);
        }

        // Keep pipe write ends clear of standard descriptors when a parent closed fds 0..2.
        if (failure[1] <= STDERR_FILENO)
        {
            failure[1] = fcntl(failure[1], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        }

        if (output[1] == STDIN_FILENO)
        {
            output[1] = fcntl(output[1], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        }

        const int input = open("/dev/null", O_RDONLY | O_CLOEXEC);
        RedirectStream(input, STDIN_FILENO);
        RedirectStream(output[1], STDOUT_FILENO);
        RedirectStream(output[1], STDERR_FILENO);
        close_range(3, ~0U, CLOSE_RANGE_CLOEXEC);

        execve(argv[0], argv.data(), envp.data());

        const int error = errno;
        [[maybe_unused]] const ssize_t ignored = write(failure[1], &error, sizeof(error));
        _exit(127);
    }

    const int fork_error = child < 0 ? errno : 0;

    close(output[1]);
    close(failure[1]);

    if (child < 0)
    {
        close(output[0]);
        close(failure[0]);
        return fork_error;
    }

    setpgid(child, child);

    // Closed by a successful exec, or written with the errno of a failed one.
    int error = 0;
    ssize_t size = 0;

    do
    {
        size = read(failure[0], &error, sizeof(error));
    }
    while (size < 0 && errno == EINTR);

    close(failure[0]);

    if (size == sizeof(error))
    {
        close(output[0]);
        WaitPid(child);
        return error;
    }

    state.process = child;
    state.output = output[0];
    fcntl(state.output, F_SETFL, O_NONBLOCK);

    return 0;
}

Process::Process(const ProcessDesc& desc)
    : state(std::make_unique<State>())
{
    if (const int error = Start(*state, desc); error != 0)
    {
        Log::Error("[Process] Failed to start %s (%s)\n", desc.executable.string().c_str(), std::strerror(error));
    }
}

Process::~Process() = default;

bool Process::IsRunning() const
{
    if (state->process <= 0 || state->exited)
    {
        return false;
    }

    siginfo_t info = {};
    int waited = 0;

    do
    {
        waited = waitid(P_PID, static_cast<id_t>(state->process), &info, WEXITED | WNOHANG | WNOWAIT);
    }
    while (waited < 0 && errno == EINTR);

    if (waited == 0 && info.si_pid == 0)
    {
        return true;
    }

    state->exited = true;
    state->exit_code = waited == 0 && info.si_code == CLD_EXITED ? info.si_status : -1;

    return false;
}

i32 Process::GetExitCode() const
{
    return IsRunning() ? -1 : state->exit_code;
}

void Process::ReadOutput(std::string& output)
{
    if (state->output < 0)
    {
        return;
    }

    char buffer[4096];

    for (;;)
    {
        const ssize_t size = read(state->output, buffer, sizeof(buffer));

        if (size > 0)
        {
            output.append(buffer, static_cast<size_t>(size));
        }
        else if (size < 0 && errno == EINTR)
        {
            continue;
        }
        else
        {
            return;
        }
    }
}

#endif
