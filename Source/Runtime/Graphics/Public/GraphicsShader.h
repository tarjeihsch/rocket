#pragma once

#include <array>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>

#include "GraphicsTypes.h"

// A shader is a struct declared with these macros. Its HLSL declares the same parameters, in
// the same order and with the same names, as its push constants; each stage's bytecode is
// checked against them when the pipeline is created:
//
//     BEGIN_SHADER(UIShader)
//         SHADER_VERTEX("Rocket/Shaders/UI/UI.vert.shader")
//         SHADER_FRAGMENT("Rocket/Shaders/UI/UI.frag.shader")
//         SHADER_BLEND(Alpha)
//         BEGIN_SHADER_PARAMETERS()
//             SHADER_ARRAY(UIQuadData, quads)
//             SHADER_VALUE(Vector2, inverse_extent)
//         END_SHADER_PARAMETERS()
//     END_SHADER(UIShader)
//
//     struct UIParameters
//     {
//         UIQuadData* quads;
//         float2 inverse_extent;
//     };
//     [[vk::push_constant]] UIParameters parameters;
//
//     pass.Draw<UIShader>({ { quads }, extent }, 6, count);
//
// Each macro replaces a default of ShaderDefaults. The parameters are packed in the order
// they are declared, and each array or image is declared to the pass for its barriers. The
// attachment formats come from the pass, so a shader has a pipeline for each combination of
// formats it draws to. A declared viewport or scissor is set when the shader is bound;
// otherwise the pass's current one stays. A Matrix4x4 value is a float4x4, column_major as
// HLSL has it by default, so mul(matrix, vector) transforms as Matrix4x4 does in C++.
#define BEGIN_SHADER(Name) \
    struct Name : ::Graphics::ShaderDefaults \
    { \
        static constexpr const char* name = #Name;

#define SHADER_VERTEX(path) static constexpr std::string_view vertex = path;
#define SHADER_FRAGMENT(path) static constexpr std::string_view fragment = path;
#define SHADER_COMPUTE(path) static constexpr std::string_view compute = path;
#define SHADER_BLEND(mode) static constexpr ::Graphics::BlendTargets blend = ::Graphics::Blend::mode;
#define SHADER_BLENDS(...) static constexpr ::Graphics::BlendTargets blend = [] { using enum ::Graphics::Blend; return ::Graphics::BlendTargets{ __VA_ARGS__ }; }();
#define SHADER_CULL(mode) static constexpr ::RHI::GPUCullMode cull = ::RHI::GPUCullMode::mode;
#define SHADER_FRONT_FACE(face) static constexpr ::RHI::GPUFrontFace front_face = ::RHI::GPUFrontFace::face;
#define SHADER_TOPOLOGY(type) static constexpr ::RHI::GPUPrimitiveTopology topology = ::RHI::GPUPrimitiveTopology::type;

#define SHADER_DEPTH(test, write, compare) \
    static constexpr bool depth_test = test; \
    static constexpr bool depth_write = write; \
    static constexpr ::RHI::GPUCompareOp depth_compare = ::RHI::GPUCompareOp::compare;

#define SHADER_VIEWPORT(x, y, width, height) static constexpr ::Graphics::ShaderViewport viewport = { x, y, width, height };
#define SHADER_SCISSOR(x, y, width, height) static constexpr ::Graphics::ShaderScissor scissor = { x, y, width, height };

#define END_SHADER(Name) \
    }; \
    inline const u32 Name##Registration = ::Graphics::GetShaderIndex<Name>();

// Each member closes the typedef the one before it opened, so the members form a chain
// that zzVisit walks in declaration order.
#define BEGIN_SHADER_PARAMETERS() \
    struct Parameters \
    { \
        struct zzFirstMember \
        { \
        }; \
        template <typename Visitor> \
        static constexpr void zzVisit(zzFirstMember, Visitor&) \
        { \
        } \
        typedef zzFirstMember

#define SHADER_PARAMETER_MEMBER(Type, Name) \
        zzBefore##Name; \
        Type Name = {}; \
        struct zzAfter##Name \
        { \
        }; \
        template <typename Visitor> \
        static constexpr void zzVisit(zzAfter##Name, Visitor& visitor) \
        { \
            zzVisit(zzBefore##Name(), visitor); \
            visitor(&Parameters::Name, #Name); \
        } \
        typedef zzAfter##Name

#define SHADER_ARRAY(Type, Name) SHADER_PARAMETER_MEMBER(::Graphics::ArrayRef<Type>, Name)
#define SHADER_RW_ARRAY(Type, Name) SHADER_PARAMETER_MEMBER(::Graphics::RWArrayRef<Type>, Name)
#define SHADER_TEXTURE(Name) SHADER_PARAMETER_MEMBER(::Graphics::TextureRef, Name)
#define SHADER_STORAGE_IMAGE(Name) SHADER_PARAMETER_MEMBER(::Graphics::StorageImageRef, Name)
#define SHADER_VALUE(Type, Name) SHADER_PARAMETER_MEMBER(Type, Name)

#define END_SHADER_PARAMETERS() \
        zzLastMember; \
    };

namespace Graphics
{
    // The elements of an array from first on, read by the shader.
    template <typename T>
    struct ArrayRef
    {
        using Element = T;

        Array<T> array;
        u64 first = 0;
    };

    // The elements of an array from first on, read and written by the shader.
    template <typename T>
    struct RWArrayRef
    {
        using Element = T;

        Array<T> array;
        u64 first = 0;
    };

    struct TextureRef
    {
        Image image;
        Sampler sampler = Sampler::LinearClamp;
    };

    // One mip of an image, read and written by the shader.
    struct StorageImageRef
    {
        Image image;
        u32 mip = 0;
    };

    struct ShaderDefaults
    {
        static constexpr const char* name = "Shader";
        static constexpr std::string_view vertex = {};
        static constexpr std::string_view fragment = {};
        static constexpr std::string_view compute = {};
        static constexpr BlendTargets blend = Blend::Opaque;
        static constexpr RHI::GPUCullMode cull = RHI::GPUCullMode::None;
        static constexpr RHI::GPUFrontFace front_face = RHI::GPUFrontFace::CounterClockwise;
        static constexpr RHI::GPUPrimitiveTopology topology = RHI::GPUPrimitiveTopology::TriangleList;
        static constexpr bool depth_test = false;
        static constexpr bool depth_write = false;
        static constexpr RHI::GPUCompareOp depth_compare = RHI::GPUCompareOp::Less;
        static constexpr ShaderViewport viewport = {};
        static constexpr ShaderScissor scissor = {};

        struct Parameters
        {
            struct zzLastMember
            {
            };

            template <typename Visitor>
            static constexpr void zzVisit(zzLastMember, Visitor&)
            {
            }
        };
    };

    struct ParameterLayout
    {
        u32 size = 0;
        u32 alignment = 4;
    };

    template <typename T>
    struct IsArrayRef : std::false_type
    {
    };

    template <typename T>
    struct IsArrayRef<ArrayRef<T>> : std::true_type
    {
    };

    template <typename T>
    struct IsArrayRef<RWArrayRef<T>> : std::true_type
    {
    };

    template <typename T>
    struct IsRWArrayRef : std::false_type
    {
    };

    template <typename T>
    struct IsRWArrayRef<RWArrayRef<T>> : std::true_type
    {
    };

    constexpr u32 AlignParameter(u32 offset, u32 alignment)
    {
        return (offset + alignment - 1) / alignment * alignment;
    }

    // The std430 layout Slang gives push constants.
    template <typename T>
    consteval ParameterLayout GetParameterLayout()
    {
        if constexpr (IsArrayRef<T>::value || std::is_same_v<T, u64>)
        {
            return { 8, 8 };
        }
        else if constexpr (std::is_same_v<T, TextureRef>)
        {
            return { 8, 4 };
        }
        else if constexpr (std::is_same_v<T, StorageImageRef> || std::is_same_v<T, u32> || std::is_same_v<T, i32> || std::is_same_v<T, float>)
        {
            return { 4, 4 };
        }
        else if constexpr (std::is_same_v<T, Vector2>)
        {
            return { 8, 8 };
        }
        else if constexpr (std::is_same_v<T, Vector3>)
        {
            return { 12, 16 };
        }
        else if constexpr (std::is_same_v<T, Vector4>)
        {
            return { 16, 16 };
        }
        else if constexpr (std::is_same_v<T, Matrix4x4>)
        {
            return { 64, 16 };
        }
        else
        {
            static_assert(sizeof(T) == 0, "A shader value is u32, i32, u64, float, Vector2, Vector3, Vector4 or Matrix4x4");
            return {};
        }
    }

    template <typename T>
    consteval ShaderParameterType GetParameterType()
    {
        if constexpr (IsArrayRef<T>::value)
        {
            return ShaderParameterType::Pointer;
        }
        else if constexpr (std::is_same_v<T, TextureRef>)
        {
            return ShaderParameterType::TextureReference;
        }
        else if constexpr (std::is_same_v<T, StorageImageRef> || std::is_same_v<T, u32>)
        {
            return ShaderParameterType::U32;
        }
        else if constexpr (std::is_same_v<T, i32>)
        {
            return ShaderParameterType::I32;
        }
        else if constexpr (std::is_same_v<T, u64>)
        {
            return ShaderParameterType::U64;
        }
        else if constexpr (std::is_same_v<T, float>)
        {
            return ShaderParameterType::Float;
        }
        else if constexpr (std::is_same_v<T, Vector2>)
        {
            return ShaderParameterType::Float2;
        }
        else if constexpr (std::is_same_v<T, Vector3>)
        {
            return ShaderParameterType::Float3;
        }
        else if constexpr (std::is_same_v<T, Vector4>)
        {
            return ShaderParameterType::Float4;
        }
        else
        {
            return ShaderParameterType::Float4x4;
        }
    }

    struct ParameterCounter
    {
        u32 count = 0;

        template <typename P, typename M>
        constexpr void operator()(M P::*, std::string_view)
        {
            ++count;
        }
    };

    template <typename P>
    consteval u32 CountParameters()
    {
        ParameterCounter counter;
        P::zzVisit(typename P::zzLastMember(), counter);
        return counter.count;
    }

    template <u32 Count>
    struct ParameterDescriber
    {
        std::array<ShaderParameter, Count> parameters = {};
        u32 count = 0;
        u32 offset = 0;

        template <typename P, typename M>
        constexpr void operator()(M P::*, std::string_view name)
        {
            constexpr ParameterLayout layout = GetParameterLayout<M>();
            offset = AlignParameter(offset, layout.alignment);

            ShaderParameter& parameter = parameters[count++];
            parameter.name = name;
            parameter.type = GetParameterType<M>();
            parameter.offset = offset;
            if constexpr (IsArrayRef<M>::value)
            {
                parameter.stride = sizeof(typename M::Element);
            }

            offset += layout.size;
        }
    };

    template <typename P>
    consteval std::array<ShaderParameter, CountParameters<P>()> DescribeParameters()
    {
        ParameterDescriber<CountParameters<P>()> describer;
        P::zzVisit(typename P::zzLastMember(), describer);
        return describer.parameters;
    }

    // Lives as long as the program, for the shader's desc to point at.
    template <typename P>
    inline constexpr std::array<ShaderParameter, CountParameters<P>()> ShaderParameters = DescribeParameters<P>();

    struct ParameterSizer
    {
        u32 size = 0;
        bool writes = false;

        template <typename P, typename M>
        constexpr void operator()(M P::*, std::string_view)
        {
            constexpr ParameterLayout layout = GetParameterLayout<M>();
            size = AlignParameter(size, layout.alignment) + layout.size;
            writes = writes || IsRWArrayRef<M>::value || std::is_same_v<M, StorageImageRef>;
        }
    };

    template <typename P>
    consteval ParameterSizer MeasureParameters()
    {
        ParameterSizer sizer;
        P::zzVisit(typename P::zzLastMember(), sizer);
        sizer.size = AlignParameter(sizer.size, 4);
        return sizer;
    }

    // Writes the parameters as the shader reads them, and reports each array and image to use,
    // with whether the shader writes it.
    template <typename P, typename UseFn>
    struct ParameterPacker
    {
        const P* parameters = nullptr;
        u8* data = nullptr;
        UseFn* use = nullptr;
        u32 offset = 0;

        template <typename M>
        void operator()(M P::* member, std::string_view)
        {
            const M& value = parameters->*member;
            constexpr ParameterLayout layout = GetParameterLayout<M>();
            offset = AlignParameter(offset, layout.alignment);
            u8* out = data + offset;
            offset += layout.size;

            if constexpr (IsArrayRef<M>::value)
            {
                using Element = std::remove_pointer_t<decltype(value.array.host)>;
                const u64 address = value.array.IsValid() ? value.array.address + value.first * sizeof(Element) : 0;
                std::memcpy(out, &address, sizeof(address));
                if (value.array.IsValid())
                {
                    (*use)(value.array.handle, IsRWArrayRef<M>::value);
                }
            }
            else if constexpr (std::is_same_v<M, TextureRef>)
            {
                const ShaderTextureReference reference = value.image.GetReference(value.sampler);
                std::memcpy(out, &reference, sizeof(reference));
                if (value.image.IsValid())
                {
                    (*use)(value.image.handle, false);
                }
            }
            else if constexpr (std::is_same_v<M, StorageImageRef>)
            {
                const u32 index = value.image.storage_index != InvalidResourceIndex ? value.image.storage_index + value.mip : InvalidResourceIndex;
                std::memcpy(out, &index, sizeof(index));
                if (value.image.IsValid())
                {
                    (*use)(value.image.handle, true);
                }
            }
            else if constexpr (std::is_same_v<M, Matrix4x4>)
            {
                // Both store a column after another.
                for (u32 index = 0; index < 16; ++index)
                {
                    const float element = static_cast<float>(value.Data[index / 4][index % 4]);
                    std::memcpy(out + index * 4, &element, sizeof(element));
                }
            }
            else if constexpr (std::is_same_v<M, Vector2> || std::is_same_v<M, Vector3> || std::is_same_v<M, Vector4>)
            {
                for (u32 index = 0; index < layout.size / 4; ++index)
                {
                    const float component = static_cast<float>(value.data[index]);
                    std::memcpy(out + index * 4, &component, sizeof(component));
                }
            }
            else
            {
                std::memcpy(out, &value, sizeof(value));
            }
        }
    };

    // Returns the packed size, at most PushConstantSize.
    template <typename P, typename UseFn>
    u32 PackParameters(const P& parameters, u8* data, UseFn&& use)
    {
        constexpr ParameterSizer measured = MeasureParameters<P>();
        std::memset(data, 0, measured.size);

        ParameterPacker<P, std::remove_reference_t<UseFn>> packer = { &parameters, data, &use };
        P::zzVisit(typename P::zzLastMember(), packer);
        return measured.size;
    }

    // Registering works before the device is up, so shaders can register as the program starts.
    u32 RegisterShader(const ShaderDesc& desc);

    // Bytecode used in place of the stage's asset, kept alive by the caller.
    void SetShaderCode(u32 shader, ShaderStage stage, std::span<const u8> code);

    template <typename T>
    ShaderDesc MakeShaderDesc()
    {
        static_assert(T::compute.empty() != T::vertex.empty(), "A shader has either a compute or a vertex stage");
        static_assert(T::compute.empty() || T::fragment.empty(), "A compute shader has no fragment stage");

        constexpr ParameterSizer measured = MeasureParameters<typename T::Parameters>();
        static_assert(measured.size <= PushConstantSize, "The parameters of a shader fit in the push constants");
        static_assert(T::vertex.empty() || !measured.writes, "Only compute shaders write arrays and images");

        ShaderDesc desc;
        desc.name = T::name;
        desc.kind = T::compute.empty() ? ShaderKind::Raster : ShaderKind::Compute;
        desc.vertex = T::vertex;
        desc.fragment = T::fragment;
        desc.compute = T::compute;
        desc.blend = T::blend;
        desc.cull = T::cull;
        desc.front_face = T::front_face;
        desc.topology = T::topology;
        desc.depth_test = T::depth_test;
        desc.depth_write = T::depth_write;
        desc.depth_compare = T::depth_compare;
        desc.viewport = T::viewport;
        desc.scissor = T::scissor;
        desc.parameters = ShaderParameters<typename T::Parameters>;
        desc.push_size = measured.size;
        return desc;
    }

    template <typename T>
    u32 GetShaderIndex()
    {
        static const u32 index = RegisterShader(MakeShaderDesc<T>());
        return index;
    }
}
