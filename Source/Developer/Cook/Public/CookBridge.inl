typedef struct CookLinks
{
    const uint64_t* dependencies;
    uint32_t dependency_count;
    const uint64_t* streamed_dependencies;
    uint32_t streamed_dependency_count;
} CookLinks;

typedef struct CookBitmap
{
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t mip_count;
    const uint8_t* texels;
    uint64_t texel_size;
} CookBitmap;

typedef struct CookMaterialMap
{
    uint64_t bitmap;
    float uv_scale;
    uint8_t uv_set;
    uint8_t color_space;
} CookMaterialMap;

typedef struct CookMaterial
{
    float base_color[4];
    float emissive[3];
    float metallic;
    float roughness;
    float normal_scale;
    float occlusion_strength;
    CookMaterialMap base_color_map;
    CookMaterialMap metallic_roughness_map;
    CookMaterialMap normal_map;
    CookMaterialMap occlusion_map;
    CookMaterialMap emissive_map;
} CookMaterial;

typedef struct CookSubmesh
{
    uint32_t first_index;
    uint32_t index_count;
    uint32_t material_slot;
} CookSubmesh;

typedef struct CookMaterialSlot
{
    uint64_t name;
    uint64_t material;
} CookMaterialSlot;

typedef struct CookMesh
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
    const CookSubmesh* submeshes;
    uint32_t material_slot_count;
    const CookMaterialSlot* material_slots;
} CookMesh;

typedef struct CookFontGlyph
{
    uint32_t unicode;
    float advance;
    float plane_bounds[4];
    float atlas_bounds[4];
} CookFontGlyph;

typedef struct CookFont
{
    uint64_t atlas;
    float width;
    float height;
    float scale;
    float range;
    float line_height;
    float ascender;
    float descender;
    float underline_y;
    float underline_thickness;
    const CookFontGlyph* glyphs;
    uint32_t glyph_count;
} CookFont;

typedef struct CookShader
{
    uint32_t stage;
    uint32_t format;
    const uint8_t* bytecode;
    uint64_t bytecode_size;
} CookShader;

typedef struct CookSchemaComponent
{
    const char* name;
    uint64_t hash;
    uint32_t stride;
    uint32_t capacity;
    const uint8_t* initial;
    uint32_t field_count;
} CookSchemaComponent;

typedef struct CookSchemaField
{
    const char* name;
    const char* type;
    uint32_t offset;
    uint32_t enumerator_count;
} CookSchemaField;

typedef struct CookLevelComponent
{
    uint64_t hash;
    uint32_t stride;
    uint32_t count;
    const uint32_t* actors;
    const uint8_t* data;
} CookLevelComponent;

COOK_API const char* Cook_GetLastError(void);
COOK_API uint64_t Cook_HashName(const char* name);
COOK_API uint32_t Cook_GetAssetVersion(const char* type_name);
COOK_API void Cook_GetFontGlyphRange(uint32_t* first, uint32_t* count);

COOK_API uint32_t Cook_WriteBitmap(const char* path, const CookBitmap* bitmap, const CookLinks* links);
COOK_API uint32_t Cook_WriteMaterial(const char* path, const CookMaterial* material, const CookLinks* links);
COOK_API uint32_t Cook_WriteMesh(const char* path, const CookMesh* mesh, const CookLinks* links);
COOK_API uint32_t Cook_WriteFont(const char* path, const CookFont* font, const CookLinks* links);
COOK_API uint32_t Cook_WriteShader(const char* path, const CookShader* shader, const CookLinks* links);
COOK_API uint32_t Cook_WriteScript(const char* path, const char* name, const char* source, uint64_t source_size, const CookLinks* links);
COOK_API uint32_t Cook_WriteRegistry(const char* directory, const char* const* paths, uint32_t path_count);
COOK_API uint32_t Cook_WriteLevel(const char* path, uint32_t max_actors, uint32_t actor_count, const CookLevelComponent* components, uint32_t component_count, const CookLinks* links);

COOK_API void* Cook_ReadSchema(const char* path);
COOK_API void Cook_FreeSchema(void* schema);
COOK_API uint32_t Cook_GetSchemaMaxActors(void* schema);
COOK_API uint32_t Cook_GetSchemaComponentCount(void* schema);
COOK_API void Cook_GetSchemaComponent(void* schema, uint32_t component, CookSchemaComponent* result);
COOK_API void Cook_GetSchemaField(void* schema, uint32_t component, uint32_t field, CookSchemaField* result);
COOK_API const char* Cook_GetSchemaEnumerator(void* schema, uint32_t component, uint32_t field, uint32_t enumerator);

COOK_API void Cook_GenerateTangents(const double* positions, const double* normals, const double* uvs, uint32_t vertex_count, const uint32_t* indices, uint32_t index_count, double* tangents);
COOK_API void Cook_EncodeColors(const double* colors, uint32_t component_count, uint32_t color_count, uint32_t* packed);
COOK_API void Cook_BleedTransparentColor(uint8_t* pixels, uint32_t width, uint32_t height, uint32_t pass_count);
COOK_API void Cook_QuaternionFromEuler(const double* euler, float* quaternion);

COOK_API bool Cook_OpenChannel(uint64_t handle);
COOK_API void Cook_SendTaskStarted(const char* source);
COOK_API void Cook_SendTaskFinished(const char* source, bool failed, const char* detail, float duration);
COOK_API void Cook_SendDiagnostic(uint32_t severity, const char* file, uint32_t line, uint32_t column, const char* code, const char* message);
COOK_API void Cook_SendSessionFinished(uint32_t failed_count, float duration);

COOK_API void* Cook_BeginWatch(const char* directory);
COOK_API const char* Cook_PollWatch(void* watch);
COOK_API void Cook_EndWatch(void* watch);
