#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "AssetCompilerTypes.h"

// Plain C, so the Python tools read these declarations as they are. Write functions
// return 0 when they fail, with the reason in AssetCompiler_GetLastError, 1 when they
// wrote the file and 2 when it already held the same bytes.
#ifndef ASSET_COMPILER_API
#if defined(_WIN32)
#define ASSET_COMPILER_API __declspec(dllexport)
#else
#define ASSET_COMPILER_API __attribute__((visibility("default")))
#endif
#endif

ASSET_COMPILER_API const char* AssetCompiler_GetLastError(void);
ASSET_COMPILER_API uint64_t AssetCompiler_HashName(const char* name);
ASSET_COMPILER_API uint32_t AssetCompiler_GetAssetVersion(const char* type_name);
ASSET_COMPILER_API void AssetCompiler_GetFontGlyphRange(uint32_t* first, uint32_t* count);
ASSET_COMPILER_API void AssetCompiler_QuaternionFromEuler(const double* euler, float* quaternion);

ASSET_COMPILER_API uint32_t AssetCompiler_WriteBitmap(const char* path, const AssetCompilerBitmap* bitmap, const AssetCompilerLinks* links);
ASSET_COMPILER_API uint32_t AssetCompiler_WriteMaterial(const char* path, const AssetCompilerMaterial* material, const AssetCompilerLinks* links);
ASSET_COMPILER_API uint32_t AssetCompiler_WriteMesh(const char* path, const AssetCompilerMesh* mesh, const AssetCompilerLinks* links);
ASSET_COMPILER_API uint32_t AssetCompiler_WriteFont(const char* path, const AssetCompilerFont* font, const AssetCompilerLinks* links);
ASSET_COMPILER_API uint32_t AssetCompiler_WriteShader(const char* path, const AssetCompilerShader* shader, const AssetCompilerLinks* links);
ASSET_COMPILER_API uint32_t AssetCompiler_WriteAudioClip(const char* path, const AssetCompilerAudioClip* clip, const AssetCompilerLinks* links);
ASSET_COMPILER_API uint32_t AssetCompiler_WriteScript(const char* path, const char* name, const char* source, uint64_t source_size, const AssetCompilerLinks* links);
ASSET_COMPILER_API uint32_t AssetCompiler_WriteLevel(const char* path, uint32_t max_actors, uint32_t actor_count, const AssetCompilerLevelComponent* components, uint32_t component_count, const AssetCompilerLinks* links);
ASSET_COMPILER_API uint32_t AssetCompiler_WriteRegistry(const char* directory, const char* const* paths, uint32_t path_count);
ASSET_COMPILER_API uint32_t AssetCompiler_WritePackage(const char* directory, const char* package);

// A schema stays valid until AssetCompiler_FreeSchema, and so do the strings it hands
// out. The getters return false, or null, past the last element.
ASSET_COMPILER_API void* AssetCompiler_ReadSchema(const char* path, uint32_t* max_actors);
ASSET_COMPILER_API void AssetCompiler_FreeSchema(void* schema);
ASSET_COMPILER_API bool AssetCompiler_GetComponent(void* schema, uint32_t component, AssetCompilerComponent* result);
ASSET_COMPILER_API bool AssetCompiler_GetField(void* schema, uint32_t component, uint32_t field, AssetCompilerField* result);
ASSET_COMPILER_API const char* AssetCompiler_GetEnumerator(void* schema, uint32_t component, uint32_t field, uint32_t enumerator);

// Whether a file under the directory was written, created or removed since the last poll.
ASSET_COMPILER_API void* AssetCompiler_BeginWatch(const char* directory);
ASSET_COMPILER_API bool AssetCompiler_PollWatch(void* watch);
ASSET_COMPILER_API void AssetCompiler_EndWatch(void* watch);
