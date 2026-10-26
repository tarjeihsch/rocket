#pragma once

#include <span>
#include <string>
#include <type_traits>
#include <vector>

#include <CoreTypes.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>

// Binary serializer modeled on Unreal's FArchive: the same operator<< reads
// when the archive is loading and writes when it is saving.
//
// Errors are sticky, so callers check IsError() once after serializing.
class Archive
{
public:
    virtual ~Archive() = default;

    virtual void Serialize(void* data, u64 size) = 0;

    bool IsLoading() const { return is_loading; }
    bool IsSaving() const { return !is_loading; }
    bool IsError() const { return is_error; }

    void SetError() { is_error = true; }

    template<typename T> requires std::is_arithmetic_v<T> || std::is_enum_v<T>
    friend Archive& operator<<(Archive& archive, T& value)
    {
        archive.Serialize(&value, sizeof(T));
        return archive;
    }

    template<typename T> requires (std::is_arithmetic_v<T> || std::is_enum_v<T>)
    friend Archive& operator<<(Archive& archive, const T& value)
    {
        // A value that cannot be written to, like a bit-field or a temporary, can
        // only be saved. Loading reads into the copy.
        T copy = value;
        archive.Serialize(&copy, sizeof(T));
        return archive;
    }

    template<typename T, size_t N>
    friend Archive& operator<<(Archive& archive, Math::Vector<T, N>& vector)
    {
        archive.Serialize(vector.data, sizeof(vector.data));
        return archive;
    }

    template<typename T>
    friend Archive& operator<<(Archive& archive, Math::Quaternion<T>& quaternion)
    {
        archive.Serialize(quaternion.Data, sizeof(quaternion.Data));
        return archive;
    }

    friend Archive& operator<<(Archive& archive, std::string& string);

    template<typename T>
    friend Archive& operator<<(Archive& archive, std::vector<T>& vector)
    {
        u32 count = static_cast<u32>(vector.size());
        archive << count;

        if (archive.IsLoading())
        {
            vector.resize(count);
        }

        if constexpr (std::is_trivially_copyable_v<T>)
        {
            archive.Serialize(vector.data(), count * sizeof(T));
        }
        else
        {
            for (T& element : vector)
            {
                archive << element;
            }
        }

        return archive;
    }

protected:
    explicit Archive(bool is_loading)
        : is_loading(is_loading)
    {
    }

    bool is_loading;
    bool is_error = false;
};

class MemoryReader final : public Archive
{
public:
    explicit MemoryReader(std::span<const u8> buffer);

    void Serialize(void* data, u64 size) override;

private:
    std::span<const u8> buffer;
    u64 offset = 0;
};

class MemoryWriter final : public Archive
{
public:
    explicit MemoryWriter(std::vector<u8>& buffer);

    void Serialize(void* data, u64 size) override;

private:
    std::vector<u8>& buffer;
};
