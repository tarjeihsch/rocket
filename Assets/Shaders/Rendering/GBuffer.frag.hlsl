#include <Rendering/GBufferPass.hlsl>
#include <Rendering/GBuffer.hlsl>

struct GBufferTargets
{
    float4 gbuffer_a : SV_Target0;
    float2 gbuffer_b : SV_Target1;
    float4 gbuffer_c : SV_Target2;
    float4 scene_color : SV_Target3;
};

float4 SampleMap(GPUMaterialMap map, float4 uv)
{
    float2 coordinates = (map.uv_set == 0 ? uv.xy : uv.zw) * map.uv_scale;
    return g_textures[NonUniformResourceIndex(map.texture_index)].Sample(g_samplers[NonUniformResourceIndex(map.sampler_index)], coordinates);
}

// The tangent-space normal of a two-channel map, scaled as glTF scales it.
float3 ApplyNormalMap(GPUMaterial material, GBufferVaryings input, float3 normal)
{
    float3 tangent = input.tangent.xyz - normal * dot(normal, input.tangent.xyz);

    if (dot(tangent, tangent) < 1e-8)
    {
        return normal;
    }

    tangent = normalize(tangent);
    float3 bitangent = cross(normal, tangent) * input.tangent.w;

    float2 xy = SampleMap(material.maps[MAP_NORMAL], input.uv).xy * 2.0 - 1.0;
    float z = sqrt(saturate(1.0 - dot(xy, xy)));
    xy *= material.normal_scale;

    return normalize(tangent * xy.x + bitangent * xy.y + normal * z);
}

GBufferTargets PSMain(GBufferVaryings input)
{
    GPUMaterial material = push.materials[input.material];

    float4 base_color = material.base_color * SampleMap(material.maps[MAP_BASE_COLOR], input.uv);
    float4 metallic_roughness = SampleMap(material.maps[MAP_METALLIC_ROUGHNESS], input.uv);
    float occlusion = lerp(1.0, SampleMap(material.maps[MAP_OCCLUSION], input.uv).r, material.occlusion_strength);
    float3 emissive = material.emissive * SampleMap(material.maps[MAP_EMISSIVE], input.uv).rgb;
    float3 normal = ApplyNormalMap(material, input, normalize(input.normal));

    // Emissive is display-referred, as glTF authors it, so it shows the same at any exposure.
    GBufferTargets output;
    output.gbuffer_a = float4(base_color.rgb, occlusion);
    output.gbuffer_b = EncodeOctahedral(normal);
    output.gbuffer_c = float4(saturate(material.metallic * metallic_roughness.b), saturate(material.roughness * metallic_roughness.g), 0.0, SHADING_MODEL_LIT);
    output.scene_color = float4(emissive / push.view[0].camera.w, 1.0);
    return output;
}
