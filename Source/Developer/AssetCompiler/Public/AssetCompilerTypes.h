#pragma once

#include <stdint.h>

typedef struct AssetCompilerLinks
{
    const uint64_t* dependencies;
    uint32_t dependency_count;
    const uint64_t* streamed_dependencies;
    uint32_t streamed_dependency_count;
} AssetCompilerLinks;

typedef struct AssetCompilerBitmap
{
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t mip_count;
    const uint8_t* texels;
    uint64_t texel_size;
    uint32_t flags;
} AssetCompilerBitmap;

typedef struct AssetCompilerMaterialMap
{
    uint64_t bitmap;
    float uv_scale;
    uint8_t uv_set;
    uint8_t color_space;
} AssetCompilerMaterialMap;

typedef struct AssetCompilerMaterial
{
    float base_color[4];
    float emissive[3];
    float metallic;
    float roughness;
    float normal_scale;
    float occlusion_strength;
    AssetCompilerMaterialMap maps[5];
} AssetCompilerMaterial;

typedef struct AssetCompilerSubmesh
{
    uint32_t first_index;
    uint32_t index_count;
    uint32_t material_slot;
} AssetCompilerSubmesh;

typedef struct AssetCompilerMaterialSlot
{
    uint64_t name;
    uint64_t material;
} AssetCompilerMaterialSlot;

typedef struct AssetCompilerMesh
{
    uint32_t vertex_count;
    const float* positions;
    const float* normals;
    const uint32_t* colors;
    const float* uv0;
    const float* uv1;
    const float* tangents;
    uint32_t index_count;
    const uint32_t* indices;
    uint32_t submesh_count;
    const AssetCompilerSubmesh* submeshes;
    uint32_t material_slot_count;
    const AssetCompilerMaterialSlot* material_slots;
} AssetCompilerMesh;

typedef struct AssetCompilerGlyph
{
    uint32_t unicode;
    float advance;
    float plane_bounds[4];
    float atlas_bounds[4];
} AssetCompilerGlyph;

typedef struct AssetCompilerFont
{
    uint64_t atlas;
    float metrics[9];
    const AssetCompilerGlyph* glyphs;
    uint32_t glyph_count;
} AssetCompilerFont;

typedef struct AssetCompilerShader
{
    uint32_t stage;
    uint32_t format;
    const uint8_t* bytecode;
    uint64_t bytecode_size;
} AssetCompilerShader;

// The samples are interleaved by channel, frame_count * channel_count of them.
typedef struct AssetCompilerAudioClip
{
    uint32_t sample_rate;
    uint32_t channel_count;
    uint64_t frame_count;
    uint32_t compression;
    const int16_t* samples;
} AssetCompilerAudioClip;

typedef struct AssetCompilerComponent
{
    const char* name;
    uint64_t hash;
    uint32_t stride;
    uint32_t capacity;
    const uint8_t* initial;
} AssetCompilerComponent;

typedef struct AssetCompilerField
{
    const char* name;
    const char* type;
    uint32_t offset;
} AssetCompilerField;

typedef struct AssetCompilerLevelComponent
{
    uint64_t hash;
    uint32_t stride;
    uint32_t count;
    const uint32_t* actors;
    const uint8_t* data;
} AssetCompilerLevelComponent;
