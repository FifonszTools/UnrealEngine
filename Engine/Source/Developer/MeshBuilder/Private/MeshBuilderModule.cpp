// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IMeshBuilderModule.h"
#include "CoreGlobals.h"
#include "Modules/ModuleManager.h"

#include "Editor/IEditorMeshBuilderProvider.h"
#include "StaticMeshBuilder.h"
#include "Engine/StaticMesh.h"
#include "SkeletalMeshBuilder.h"
#include "Engine/SkeletalMesh.h"
#include "Logging/LogMacros.h"
#include "MeshUtilities.h"
#include "NaniteBuilder.h"

DEFINE_LOG_CATEGORY_STATIC(LogMeshBuilderModule, Display, All);

// Engine-facing provider: dispatches each operation through IMeshBuilderModule::GetForPlatform so
// per-platform builder module selection (XSXMeshBuilder etc.) keeps working.
class FEditorMeshBuilderProvider final : public IEditorMeshBuilderProvider
{
public:
	virtual void LoadForPlatform(const ITargetPlatform* TargetPlatform) override
	{
		Get(TargetPlatform);
	}

	virtual void AppendToDDCKey(const ITargetPlatform* TargetPlatform, FString& DDCKey, EMeshBuilderDDCKeyFlags Flags) override
	{
		// The builder versions are the same for every platform, so they don't go to the platform's builder module.
		if (EnumHasAnyFlags(Flags, EMeshBuilderDDCKeyFlags::StaticMeshBuildVersion))
		{
			DDCKey += FModuleManager::LoadModuleChecked<IMeshUtilities>(TEXT("MeshUtilities")).GetVersionString();
			return;
		}
		if (EnumHasAnyFlags(Flags, EMeshBuilderDDCKeyFlags::NaniteBuildVersion))
		{
			DDCKey += Nanite::IBuilderModule::Get().GetVersionString();
			return;
		}
		Get(TargetPlatform).AppendToDDCKey(DDCKey, Flags);
	}

	virtual bool BuildMesh(const ITargetPlatform* TargetPlatform, FStaticMeshRenderData& OutRenderData, const FStaticMeshBuildParameters& BuildParameters) override
	{
		return Get(TargetPlatform).BuildMesh(OutRenderData, BuildParameters);
	}

	virtual bool BuildMeshVertexPositions(const ITargetPlatform* TargetPlatform, UObject* StaticMesh, TArray<uint32>& Indices, TArray<FVector3f>& Vertices, FStaticMeshSectionArray& Sections) override
	{
		return Get(TargetPlatform).BuildMeshVertexPositions(StaticMesh, Indices, Vertices, Sections);
	}

	virtual bool BuildSkeletalMesh(const ITargetPlatform* TargetPlatform, FSkeletalMeshRenderData& OutRenderData, const FSkeletalMeshBuildParameters& SkeletalMeshBuildParameters) override
	{
		return Get(TargetPlatform).BuildSkeletalMesh(OutRenderData, SkeletalMeshBuildParameters);
	}

	virtual bool BuildSkeletalMeshLODs(const ITargetPlatform* TargetPlatform, FSkeletalMeshRenderData& OutRenderData, USkeletalMesh* SkeletalMesh) override
	{
		// The builder needs the platform itself, where a null platform here means the running platform.
		const ITargetPlatform* BuildPlatform = TargetPlatform ? TargetPlatform : GetTargetPlatformManagerRef().GetRunningTargetPlatform();
		return Get(TargetPlatform).BuildSkeletalMeshLODs(OutRenderData, SkeletalMesh, BuildPlatform);
	}

	virtual void PostBuildSkeletalMesh(const ITargetPlatform* TargetPlatform, FSkeletalMeshRenderData* SkeletalMeshRenderData, USkinnedAsset* SkinnedAsset) override
	{
		Get(TargetPlatform).PostBuildSkeletalMesh(SkeletalMeshRenderData, SkinnedAsset);
	}

private:
	static IMeshBuilderModule& Get(const ITargetPlatform* TargetPlatform)
	{
		return TargetPlatform ? IMeshBuilderModule::GetForPlatform(TargetPlatform) : IMeshBuilderModule::GetForRunningPlatform();
	}
};

static FEditorMeshBuilderProvider GEditorMeshBuilderProviderImpl;

class FMeshBuilderModule : public IMeshBuilderModule
{
public:

	FMeshBuilderModule()
	{
	}

	virtual void StartupModule() override
	{
		SetEditorMeshBuilderProvider(&GEditorMeshBuilderProviderImpl);

		// Suppress warnings from LogSkeletalMeshBuilder on build machines (default remains Log elsewhere).
		if (GIsBuildMachine)
		{
			UE_SET_LOG_VERBOSITY(LogSkeletalMeshBuilder, Error);
		}
	}

	virtual void ShutdownModule() override
	{
		SetEditorMeshBuilderProvider(nullptr);
	}

	virtual bool BuildMesh(class FStaticMeshRenderData& OutRenderData, const FStaticMeshBuildParameters& BuildParameters) override;

	virtual bool BuildMeshVertexPositions(
		UObject* StaticMesh,
		TArray<uint32>& Indices,
		TArray<FVector3f>& Vertices,
		FStaticMeshSectionArray& Sections) override;

	virtual bool BuildSkeletalMesh(FSkeletalMeshRenderData& OutRenderData, const FSkeletalMeshBuildParameters& SkeletalMeshBuildParameters) override;

	virtual bool BuildSkeletalMeshLODs(FSkeletalMeshRenderData& OutRenderData, USkeletalMesh* SkeletalMesh, const ITargetPlatform* TargetPlatform) override;

private:

};

IMPLEMENT_MODULE(FMeshBuilderModule, MeshBuilder );

bool FMeshBuilderModule::BuildMesh(FStaticMeshRenderData& OutRenderData, const FStaticMeshBuildParameters& BuildParameters)
{
	//Call the static mesh builder
	return FStaticMeshBuilder().Build(OutRenderData, BuildParameters);
}

bool FMeshBuilderModule::BuildMeshVertexPositions(
	UObject* Mesh,
	TArray<uint32>& Indices,
	TArray<FVector3f>& Vertices,
	FStaticMeshSectionArray& Sections)
{
	UStaticMesh* StaticMesh = Cast< UStaticMesh >(Mesh);
	if (StaticMesh)
	{
		//Call the static mesh builder
		return FStaticMeshBuilder().BuildMeshVertexPositions(StaticMesh, Indices, Vertices, Sections);
	}

	// Add some log lines to help identify why BuildMeshVertexPositions has failed.
	if ( Mesh==nullptr )
	{
		UE_LOGF(LogMeshBuilderModule, Warning, "NULL Mesh UObject passed to BuildMeshVertexPositions");
	}	
	else if (StaticMesh == nullptr)
	{
		UE_LOGF(LogMeshBuilderModule, Warning, "Mesh UObject %ls (%ls) passed to BuildMeshVertexPositions could not be converted to a UStaticMesh", *Mesh->GetFName().ToString(), *Mesh->GetPathName());
	}

	return false;
}

bool FMeshBuilderModule::BuildSkeletalMesh(FSkeletalMeshRenderData& OutRenderData, const FSkeletalMeshBuildParameters& SkeletalMeshBuildParameters)
{
	//Call the skeletal mesh builder
	return FSkeletalMeshBuilder().Build(OutRenderData, SkeletalMeshBuildParameters);
}

bool FMeshBuilderModule::BuildSkeletalMeshLODs(FSkeletalMeshRenderData& OutRenderData, USkeletalMesh* SkeletalMesh, const ITargetPlatform* TargetPlatform)
{
	return FSkeletalMeshBuilder().BuildLODs(OutRenderData, SkeletalMesh, TargetPlatform);
}
