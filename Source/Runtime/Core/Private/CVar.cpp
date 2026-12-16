#include <CVar.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <vector>
#include <Assertion.h>
#include <CExec.h>
#include <CommandLine.h>
#include <Log.h>

namespace
{
    // A function-local static, so a variable registered during static
    // initialization does not depend on this list being constructed first.
    std::vector<CVarBase*>& Registry()
    {
        static std::vector<CVarBase*> registry;

        return registry;
    }

    void WriteText(char* buffer, size_t capacity, std::string_view text)
    {
        ensure(capacity > 0);

        const size_t length = text.size() < capacity - 1 ? text.size() : capacity - 1;

        std::memcpy(buffer, text.data(), length);
        buffer[length] = '\0';
    }
}

static void ExecListVariables(std::span<const std::string_view> arguments)
{
    Log::Printf(Log::Sinks::Console, "Variables:");

    for (auto var : CVarBase::GetAll())
    {
        char value[256];
        var->GetString(value, sizeof(value));

        Log::Printf(Log::Sinks::Console, "%s: %s", var->GetName(), value);
    }
}
static CExec s_exec_list_variables("vars", ExecListVariables);

CVarBase::CVarBase(const char* name, CVarType type)
    : name(name), type(type)
{
    // A name is what text resolves, so two variables cannot answer to it.
    ensure(Find(name) == nullptr);

    Registry().push_back(this);
}

CVarBase::~CVarBase()
{
    std::vector<CVarBase*>& registry = Registry();

    for (auto iterator = registry.begin(); iterator != registry.end(); ++iterator)
    {
        if (*iterator == this)
        {
            registry.erase(iterator);

            return;
        }
    }
}

CVarBase* CVarBase::Find(std::string_view name)
{
    for (CVarBase* var : Registry())
    {
        // Names ignore case, so the console does not need the exact spelling.
        const auto same_char = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };

        if (std::ranges::equal(name, std::string_view(var->GetName()), same_char))
        {
            return var;
        }
    }

    return nullptr;
}

bool CVarBase::SetFromLine(std::string_view line)
{
    const size_t begin = line.find_first_not_of(" \t\r\n");

    if (begin == std::string_view::npos)
    {
        return false;
    }

    line.remove_prefix(begin);

    const size_t name_end = line.find_first_of(" \t\r\n");
    CVarBase* var = Find(line.substr(0, name_end));

    // A name on its own is not a set, and an unknown name is not this call's to
    // guess at.
    if (var == nullptr || name_end == std::string_view::npos)
    {
        return false;
    }

    // The rest of the line is the value, so a string variable keeps its spaces.
    std::string_view value = line.substr(name_end);

    const size_t value_begin = value.find_first_not_of(" \t\r\n");

    if (value_begin == std::string_view::npos)
    {
        return false;
    }

    value.remove_prefix(value_begin);

    const size_t value_end = value.find_last_not_of(" \t\r\n");

    return var->SetString(value.substr(0, value_end + 1));
}

void CVarBase::ApplyCommandLine()
{
    for (const std::string_view line : CommandLine::GetArgValues("-cvar"))
    {
        if (!SetFromLine(line))
        {
            Log::Warning("-cvar \"%.*s\": no such variable, or not a value it takes", static_cast<int>(line.size()), line.data());
        }
    }
}

std::span<CVarBase* const> CVarBase::GetAll()
{
    const std::vector<CVarBase*>& registry = Registry();

    return std::span<CVarBase* const>(registry.data(), registry.size());
}

bool CVarTraits<i32>::Parse(std::string_view text, i32& out)
{
    i32 parsed = 0;

    const std::from_chars_result result = std::from_chars(text.data(), text.data() + text.size(), parsed);

    // The whole text has to be the number, so trailing garbage is a failed set
    // rather than a silent partial parse.
    if (result.ec != std::errc() || result.ptr != text.data() + text.size())
    {
        return false;
    }

    out = parsed;

    return true;
}

void CVarTraits<i32>::Format(i32 value, char* buffer, size_t capacity)
{
    ensure(capacity > 0);

    const std::to_chars_result result = std::to_chars(buffer, buffer + capacity - 1, value);

    *result.ptr = '\0';
}

bool CVarTraits<float>::Parse(std::string_view text, float& out)
{
    float parsed = 0.0f;

    const std::from_chars_result result = std::from_chars(text.data(), text.data() + text.size(), parsed);

    if (result.ec != std::errc() || result.ptr != text.data() + text.size())
    {
        return false;
    }

    out = parsed;

    return true;
}

void CVarTraits<float>::Format(float value, char* buffer, size_t capacity)
{
    ensure(capacity > 0);

    const std::to_chars_result result = std::to_chars(buffer, buffer + capacity - 1, value);

    *result.ptr = '\0';
}

bool CVarTraits<bool>::Parse(std::string_view text, bool& out)
{
    if (text == "true")
    {
        out = true;

        return true;
    }

    if (text == "false")
    {
        out = false;

        return true;
    }

    i32 number = 0;

    if (!CVarTraits<i32>::Parse(text, number))
    {
        return false;
    }

    out = number != 0;

    return true;
}

void CVarTraits<bool>::Format(bool value, char* buffer, size_t capacity)
{
    WriteText(buffer, capacity, value ? "true" : "false");
}

void CVarTraits<std::string>::Format(const std::string& value, char* buffer, size_t capacity)
{
    WriteText(buffer, capacity, value);
}
