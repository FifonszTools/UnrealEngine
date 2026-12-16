// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PCGCommon.h"
#include "PCGContext.h"
#include "PCGElement.h"
#include "PCGSettings.h"

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"

#if WITH_EDITOR
#include "Elements/PCGMeshTerrainChannelWeightRasterizer.h"

#include "MeshPartitionMeshBuilderCommon.h"
#include "MeshPartitionMeshData.h"

#include "Math/Transform.h"
#include "PixelFormat.h"
#include "RendererInterface.h"
#include "Tasks/Task.h"
#include "Templates/RefCounting.h"
#include "Templates/SharedPointer.h"

#include <atomic>
#endif // WITH_EDITOR

#include "PCGRasterizeMeshTerrainChannelWeights.generated.h"

class UPCGTexture2DArrayData;

namespace UE::MeshPartition
{

/** Precision of the texture that mesh terrain channels are rasterized into. On a section's mesh, a channel is one 32 bit float per vertex. */
UENUM(BlueprintType)
enum class EPCGMeshTerrainChannelRasterPrecision : uint8
{
	/** 8 bit normalized, like the channel textures of the mesh terrain. Clamps the channel to [0, 1]. */
	Unorm8 UMETA(DisplayName = "8 Bit"),
	/** 16 bit float. */
	Float16 UMETA(DisplayName = "16 Bit Float"),
	/** 32 bit float. Keeps the channel as it is on the section's mesh. */
	Float32 UMETA(DisplayName = "32 Bit Float")
};

/** How the size of the texture that mesh terrain channels are rasterized into is chosen. Texels are square in world space either way. */
UENUM(BlueprintType)
enum class EPCGMeshTerrainChannelRasterSizeMode : uint8
{
	/** Texels have a given world size, and the texture gets as many of them as it takes to cover the bounds. */
	TexelSize,
	/** The longest side of the bounds gets a given number of texels, whatever the size of the bounds. */
	Resolution
};

/**
 * Rasterizes the per vertex channel weights of the input mesh terrain sections into a texture array placed over the bounds
 * in world space, with one slice per channel. Each texel looks straight down in world space and takes the weights of the topmost
 * terrain surface under its center, among all the input sections.
 */
UCLASS(BlueprintType, ClassGroup = (Procedural))
class UPCGRasterizeMeshTerrainChannelWeightsSettings : public UPCGSettings
{
	GENERATED_BODY()

public:
	//~ Begin UPCGSettings interface
#if WITH_EDITOR
	virtual FName GetDefaultNodeName() const override { return FName(TEXT("RasterizeMeshTerrainChannelWeights")); }
	virtual FText GetDefaultNodeTitle() const override;
	virtual FText GetNodeTooltipText() const override;
	virtual EPCGSettingsType GetType() const override { return EPCGSettingsType::Generic; }
#endif

	// The channels are read from preview section meshes, which only exist in the editor.
	virtual bool IsEditorOnlySettings() const override { return true; }

protected:
	virtual TArray<FPCGPinProperties> InputPinProperties() const override;
	virtual TArray<FPCGPinProperties> OutputPinProperties() const override;
	virtual FPCGElementPtr CreateElement() const override;
	//~ End UPCGSettings interface

public:
	/** Names of the channels to rasterize, one slice each, in this order. They can be channels that the mesh partition definition does not list. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	TArray<FName> Channels;

	/** How the size of the texture is chosen. Texels are square in world space either way. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	EPCGMeshTerrainChannelRasterSizeMode SizeMode = EPCGMeshTerrainChannelRasterSizeMode::TexelSize;

	/** World size of the side of a texel. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (ClampMin = "0.01", EditCondition = "SizeMode == EPCGMeshTerrainChannelRasterSizeMode::TexelSize", EditConditionHides, PCG_Overridable))
	double TexelSize = 100.0;

	/** Number of texels along the longest side of the bounds. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (ClampMin = "1", EditCondition = "SizeMode == EPCGMeshTerrainChannelRasterSizeMode::Resolution", EditConditionHides, PCG_Overridable))
	int32 Resolution = 1024;

	/** Precision the channels are rasterized at. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	EPCGMeshTerrainChannelRasterPrecision Precision = EPCGMeshTerrainChannelRasterPrecision::Float32;

	/** Filter mode applied when downstream nodes sample the output texture array. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, meta = (PCG_Overridable))
	EPCGTextureFilter Filter = EPCGTextureFilter::Bilinear;

	/** Silences the warning for a channel that none of the input sections has. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = Settings, AdvancedDisplay, meta = (PCG_Overridable))
	bool bSilenceMissingChannelWarnings = false;
};

#if WITH_EDITOR
namespace PCGRasterizeMeshTerrainChannelWeights
{
	/** An input section whose mesh is rasterized. */
	struct FSectionSource
	{
		// Builds of the section's modifiers, launched when the section no longer holds its mesh. Each one returns a part of that mesh.
		TArray<FBuildTaskHandle> MeshBuildTasks;

		// Name of the section, for messages.
		FString SectionName;

		// Transform that takes the section's mesh to world space.
		FTransform Transform = FTransform::Identity;

		// Mesh the section still holds. Not set when the mesh comes from the builds.
		TSharedPtr<const FMeshData> HeldMesh;
	};

	/** State of a rasterization that the game thread, the rasterization task and the render thread share. It outlives the context when the graph is cancelled. */
	struct FSharedRaster
	{
		// Inputs. Not written once the rasterization task is launched.
		TArray<PCGMeshTerrainChannelWeightRasterizer::FRasterMesh> Meshes;
		PCGMeshTerrainChannelWeightRasterizer::FRasterParams Params;
		EPixelFormat PixelFormat = PF_Unknown;

		// Written by the rasterization task, then read once that task is completed.
		PCGMeshTerrainChannelWeightRasterizer::FRasterResult Result;

		// Slices of the result in the pixel format, one tightly packed buffer per slice.
		TArray<TArray64<uint8>> SliceBytes;

		// Written by the render thread, then read once bUploadDone is set. Null when the texture could not be created.
		TRefCountPtr<IPooledRenderTarget> TextureHandle;

		std::atomic<bool> bUploadDone{ false };
		std::atomic<bool> bCancelRequested{ false };
	};
}
#endif // WITH_EDITOR

struct FPCGRasterizeMeshTerrainChannelWeightsContext : public FPCGContext
{
#if WITH_EDITOR
	enum class EPhase : uint8
	{
		// Gather the input sections and launch the builds of the meshes they no longer hold.
		GatherSections,
		// Wait for the mesh builds, then launch the rasterization.
		WaitForMeshes,
		// Wait for the rasterization, then enqueue the upload of its slices.
		WaitForRaster,
		// Wait for the upload.
		WaitForUpload,
		// Wrap the uploaded texture in the output data.
		CreateOutput
	};

	EPhase Phase = EPhase::GatherSections;

	TArray<PCGRasterizeMeshTerrainChannelWeights::FSectionSource> Sections;

	TSharedPtr<PCGRasterizeMeshTerrainChannelWeights::FSharedRaster> SharedRaster;

	Tasks::FTask RasterTask;

	TObjectPtr<UPCGTexture2DArrayData> OutputTextureData = nullptr;

protected:
	virtual void AddExtraStructReferencedObjects(FReferenceCollector& Collector) override;
#endif // WITH_EDITOR
};

class FPCGRasterizeMeshTerrainChannelWeightsElement : public IPCGElementWithCustomContext<FPCGRasterizeMeshTerrainChannelWeightsContext>
{
public:
	virtual bool CanExecuteOnlyOnMainThread(FPCGContext* Context) const override { return true; }
	virtual bool IsCacheable(const UPCGSettings* InSettings) const override { return false; }

protected:
	virtual bool ExecuteInternal(FPCGContext* InContext) const override;
	virtual void AbortInternal(FPCGContext* InContext) const override;
};

} // namespace UE::MeshPartition
