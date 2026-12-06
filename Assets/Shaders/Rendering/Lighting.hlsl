#ifndef RENDERING_LIGHTING_HLSL
#define RENDERING_LIGHTING_HLSL

static const float PI = 3.14159265359;

// Perceptual roughness below this aliases badly.
static const float MIN_ROUGHNESS = 0.045;

float D_GGX(float NoH, float alpha)
{
    float alpha2 = alpha * alpha;
    float f = (NoH * alpha2 - NoH) * NoH + 1.0;
    return alpha2 / (PI * f * f);
}

float V_SmithGGXCorrelated(float NoV, float NoL, float alpha)
{
    float alpha2 = alpha * alpha;
    float lambda_v = NoL * sqrt((NoV - NoV * alpha2) * NoV + alpha2);
    float lambda_l = NoV * sqrt((NoL - NoL * alpha2) * NoL + alpha2);
    return 0.5 / (lambda_v + lambda_l);
}

float3 F_Schlick(float3 f0, float VoH)
{
    float f = pow(1.0 - VoH, 5.0);
    return f0 + (1.0 - f0) * f;
}

// Karis' analytic fit of the split-sum environment BRDF.
float3 EnvBRDFApprox(float3 f0, float roughness, float NoV)
{
    const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    const float4 c1 = float4(1.0, 0.0425, 1.04, -0.04);
    float4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NoV)) * r.x + r.y;
    float2 scale_bias = float2(-1.04, 1.04) * a004 + r.zw;
    return f0 * scale_bias.x + scale_bias.y;
}

struct ShadingInput
{
    float3 diffuse_color;
    float3 f0;
    float roughness;
    float alpha;
    float3 normal;
    float3 view;
    float NoV;
};

ShadingInput MakeShadingInput(float3 base_color, float metallic, float roughness, float3 normal, float3 view)
{
    ShadingInput input;
    input.diffuse_color = base_color * (1.0 - metallic);
    input.f0 = lerp(0.04, base_color, metallic);
    input.roughness = max(roughness, MIN_ROUGHNESS);
    input.alpha = input.roughness * input.roughness;
    input.normal = normal;
    input.view = view;
    input.NoV = max(dot(normal, view), 1e-4);
    return input;
}

// Lambert diffuse and GGX specular, times the illuminance arriving along the light direction.
float3 ShadeDirect(ShadingInput input, float3 light_direction, float3 illuminance)
{
    float NoL = saturate(dot(input.normal, light_direction));

    if (NoL <= 0.0)
    {
        return 0.0;
    }

    float3 half_vector = normalize(input.view + light_direction);
    float NoH = saturate(dot(input.normal, half_vector));
    float VoH = saturate(dot(input.view, half_vector));

    float3 specular = D_GGX(NoH, input.alpha) * V_SmithGGXCorrelated(input.NoV, NoL, input.alpha) * F_Schlick(input.f0, VoH);
    float3 diffuse = input.diffuse_color / PI;

    return (diffuse + specular) * illuminance * NoL;
}

// Smooth to zero at the range, as in Frostbite.
float DistanceWindow(float distance2, float range)
{
    float ratio = distance2 / (range * range);
    float window = saturate(1.0 - ratio * ratio);
    return window * window;
}

float3 EvaluateLight(GPULight light, ShadingInput input, float3 position)
{
    if (light.type == LIGHT_DIRECTIONAL)
    {
        return ShadeDirect(input, -light.direction, light.color);
    }

    float3 to_light = light.position - position;
    float distance2 = max(dot(to_light, to_light), 1e-4);
    float3 light_direction = to_light * rsqrt(distance2);
    float3 illuminance = light.color * DistanceWindow(distance2, light.range) / distance2;

    if (light.type == LIGHT_SPOT)
    {
        float cone = saturate((dot(-light_direction, light.direction) - light.cos_outer) * light.cone_scale);
        illuminance *= cone * cone;
    }

    return ShadeDirect(input, light_direction, illuminance);
}

// A sky gradient over a ground color, in nits.
float3 SkyRadiance(GPUView view, float3 direction)
{
    float3 sky = lerp(view.sky_horizon.rgb, view.sky_zenith.rgb, sqrt(saturate(direction.y)));
    return lerp(view.ground.rgb, sky, smoothstep(-0.05, 0.0, direction.y));
}

float3 EvaluateAmbient(GPUView view, ShadingInput input, float occlusion)
{
    float3 sky_average = lerp(view.sky_horizon.rgb, view.sky_zenith.rgb, 0.5);
    float3 irradiance = lerp(view.ground.rgb, sky_average, input.normal.y * 0.5 + 0.5);
    float3 reflected = SkyRadiance(view, reflect(-input.view, input.normal));

    float3 diffuse = input.diffuse_color * irradiance;
    float3 specular = EnvBRDFApprox(input.f0, input.roughness, input.NoV) * reflected;

    return (diffuse + specular) * occlusion;
}

#endif
