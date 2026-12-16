#pragma once

#include <CoreTypes.h>

#include <span>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

// What a value is, so a caller that only holds text (the console, the config
// file) can say what it is looking at without knowing T.
enum class CVarType : u8
{
    Bool,
    Int,
    Float,
    String,
    Enum
};

// Everything CVar<T> needs to know about T: what it is, how it becomes text, and
// what a bound means for it. A type is supported by specializing this next to the
// type's own definition, the same way a component declares its storage.
template<typename T>
struct CVarTraits
{
    static_assert(sizeof(T) == 0, "CVar<T> needs a CVarTraits specialization, declared next to T");
};

template<>
struct CVarTraits<i32>
{
    // An integer is bounded by a value.
    struct Range
    {
        i32 min;
        i32 max;
    };

    static constexpr CVarType type = CVarType::Int;

    static constexpr void Clamp(i32& value, const Range& range)
    {
        if (value < range.min)
        {
            value = range.min;
        }
        else if (value > range.max)
        {
            value = range.max;
        }
    }

    static bool Parse(std::string_view text, i32& out);
    static void Format(i32 value, char* buffer, size_t capacity);
};

template<>
struct CVarTraits<float>
{
    // A float is bounded by a value.
    struct Range
    {
        float min;
        float max;
    };

    static constexpr CVarType type = CVarType::Float;

    static constexpr void Clamp(float& value, const Range& range)
    {
        if (value < range.min)
        {
            value = range.min;
        }
        else if (value > range.max)
        {
            value = range.max;
        }
    }

    static bool Parse(std::string_view text, float& out);
    static void Format(float value, char* buffer, size_t capacity);
};

template<>
struct CVarTraits<bool>
{
    // A bool has no bound, so its range is empty and an empty range cannot be
    // passed: there is nothing to explain away at the call site.
    struct Range {};

    static constexpr CVarType type = CVarType::Bool;

    static bool Parse(std::string_view text, bool& out);
    static void Format(bool value, char* buffer, size_t capacity);
};

template<>
struct CVarTraits<std::string>
{
    // A string is bounded by its length, which is a different question from a
    // numeric range and says so.
    struct Range
    {
        size_t max_length;
    };

    static constexpr CVarType type = CVarType::String;

    static void Clamp(std::string& value, const Range& range)
    {
        if (value.size() > range.max_length)
        {
            value.resize(range.max_length);
        }
    }

    static bool Parse(std::string_view text, std::string& out)
    {
        out.assign(text);

        return true;
    }

    static void Format(const std::string& value, char* buffer, size_t capacity);
};

/**
 * A named value a system reads in C++ and an operator changes by name from text.
 * The name is the identity: it is all the console and the config file ever see,
 * so a variable holds no help text, flags or history of its own.
 */
class CVarBase
{
public:
    CVarBase(const char* name, CVarType type);
    virtual ~CVarBase();

    CVarBase(const CVarBase&) = delete;
    CVarBase& operator=(const CVarBase&) = delete;

    const char* GetName() const { return name; }
    CVarType GetType() const { return type; }

    // Text is the boundary: everything that cannot speak C++ types comes
    // through these two.
    virtual bool SetString(std::string_view text) = 0;
    virtual void GetString(char* buffer, size_t capacity) const = 0;

    virtual void Reset() = 0;

    // Sets the variable named by the first word to the rest of the line. Text
    // sets a variable the way CExec runs a command: two separate calls, neither
    // knowing about the other.
    static bool SetFromLine(std::string_view line);

    // Sets the variable of each -cvar "name value" on the command line, and warns of the
    // ones it cannot. A main calls it once its modules are attached, and each config
    // calls it again after setting its own, so the command line wins over them.
    static void ApplyCommandLine();

    static CVarBase* Find(std::string_view name);

    // Registration order, for the config file and the console listing.
    static std::span<CVarBase* const> GetAll();

private:
    const char* name;
    CVarType type;
};

template<typename T>
class CVar final : public CVarBase
{
public:
    using Traits = CVarTraits<T>;
    using Range = typename Traits::Range;

    CVar(const char* name, T value)
        : CVarBase(name, Traits::type), value(value), default_value(value)
    {
    }

    // Only a type that has a bound can be given one.
    CVar(const char* name, T value, Range range)
        requires (!std::is_empty_v<Range>)
        : CVarBase(name, Traits::type), range(range), value(value), default_value(value)
    {
    }

    T Get() const { return value; }

    void Set(T new_value)
    {
        if constexpr (!std::is_empty_v<Range>)
        {
            if (range.has_value())
            {
                Traits::Clamp(new_value, *range);
            }
        }

        value = new_value;
    }

    bool SetString(std::string_view text) override
    {
        T parsed = value;

        if (!Traits::Parse(text, parsed))
        {
            return false;
        }

        Set(parsed);

        return true;
    }

    void GetString(char* buffer, size_t capacity) const override
    {
        Traits::Format(value, buffer, capacity);
    }

    void Reset() override { value = default_value; }

private:
    // A variable is bounded only when a bound was given, so an unbounded string
    // is not silently held to a length of zero.
    std::optional<Range> range;

    T value;
    T default_value;
};
