// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/MathFwd.h"
#include "Misc/EnumClassFlags.h"

#define UE_API MESHBUILD_API

// NoOfflineRayTracingData is inverted on purpose: omitting it always appends the offline-BVH key suffix
// (never a silent DDC-key collision), so only the caller that knows no BVH is cooked drops it. Declared
// outside WITH_EDITORONLY_DATA so IMeshBuilderModule.h can name it.
// StaticMeshBuildVersion and NaniteBuildVersion each append only that builder version, the same on every
// platform, and ignore the other flags: they let a key that can't load the builder modules include them.
enum class EMeshBuilderDDCKeyFlags : uint8
{
	None                    = 0,
	Skeletal                = 1 << 0,
	NoOfflineRayTracingData = 1 << 1,
	// The static mesh utilities version: its own version, the static mesh reduction version and the triangle order suffix.
	StaticMeshBuildVersion  = 1 << 2,
	// The Nanite builder version.
	NaniteBuildVersion      = 1 << 3,
};
ENUM_CLASS_FLAGS(EMeshBuilderDDCKeyFlags);

// WITH_EDITORONLY_DATA (not the folder-usual WITH_EDITOR): mesh building runs on the editor-only-data
// DDC/build paths (DistanceFieldAtlas, MeshCardRepresentation) which are compiled whenever
// WITH_EDITORONLY_DATA is set, editor or not.
#if WITH_EDITORONLY_DATA

class ITargetPlatform;
class UObject;
class USkeletalMesh;
class USkinnedAsset;
class FStaticMeshRenderData;
struct FStaticMeshBuildParameters;
class FStaticMeshSectionArray;
class FSkeletalMeshRenderData;
struct FSkeletalMeshBuildParameters;

// Mesh-build operations Engine invokes on the per-platform mesh builder modules (MeshBuilder,
// XSXMeshBuilder, ...), inverted so Engine no longer includes the MeshBuilder-owned
// IMeshBuilderModule.h. Registered by the MeshBuilder module; it dispatches each operation to
// IMeshBuilderModule::GetForPlatform(TargetPlatform) so per-platform builder selection
// (ITargetPlatform::GetMeshBuilderModuleName) is preserved.
//
// TargetPlatform == nullptr means the running platform (IMeshBuilderModule::GetForRunningPlatform).
class IEditorMeshBuilderProvider
{
public:
	virtual ~IEditorMeshBuilderProvider() = default;

	/**
	 * IMeshBuilderModule::GetForPlatform(TargetPlatform) for the load side effect only: ensures the
	 * platform's mesh builder module is loaded (call on the game thread before async build tasks).
	 */
	virtual void LoadForPlatform(const ITargetPlatform* TargetPlatform) = 0;

	virtual void AppendToDDCKey(const ITargetPlatform* TargetPlatform, FString& DDCKey, EMeshBuilderDDCKeyFlags Flags) = 0;

	/** IMeshBuilderModule::BuildMesh(OutRenderData, BuildParameters). */
	virtual bool BuildMesh(const ITargetPlatform* TargetPlatform, FStaticMeshRenderData& OutRenderData, const FStaticMeshBuildParameters& BuildParameters) = 0;

	/** IMeshBuilderModule::BuildMeshVertexPositions(StaticMesh, Indices, Vertices, Sections). */
	virtual bool BuildMeshVertexPositions(const ITargetPlatform* TargetPlatform, UObject* StaticMesh, TArray<uint32>& Indices, TArray<FVector3f>& Vertices, FStaticMeshSectionArray& Sections) = 0;

	/** IMeshBuilderModule::BuildSkeletalMesh(OutRenderData, SkeletalMeshBuildParameters). */
	virtual bool BuildSkeletalMesh(const ITargetPlatform* TargetPlatform, FSkeletalMeshRenderData& OutRenderData, const FSkeletalMeshBuildParameters& SkeletalMeshBuildParameters) = 0;

	/** IMeshBuilderModule::BuildSkeletalMeshLODs(OutRenderData, SkeletalMesh, TargetPlatform). */
	virtual bool BuildSkeletalMeshLODs(const ITargetPlatform* TargetPlatform, FSkeletalMeshRenderData& OutRenderData, USkeletalMesh* SkeletalMesh) = 0;

	/** IMeshBuilderModule::PostBuildSkeletalMesh(SkeletalMeshRenderData, SkinnedAsset). */
	virtual void PostBuildSkeletalMesh(const ITargetPlatform* TargetPlatform, FSkeletalMeshRenderData* SkeletalMeshRenderData, USkinnedAsset* SkinnedAsset) = 0;
};

UE_API void SetEditorMeshBuilderProvider(IEditorMeshBuilderProvider* InProvider);

/**
 * Never returns null on editor/cook paths: loads the MeshBuilder module (which registers the
 * provider in StartupModule) if no provider is set yet — same deterministic on-demand loading as
 * the old direct FModuleManager::LoadModuleChecked<IMeshBuilderModule> call sites.
 */
UE_API IEditorMeshBuilderProvider* GetEditorMeshBuilderProvider();

#endif // WITH_EDITORONLY_DATA

#undef UE_API
