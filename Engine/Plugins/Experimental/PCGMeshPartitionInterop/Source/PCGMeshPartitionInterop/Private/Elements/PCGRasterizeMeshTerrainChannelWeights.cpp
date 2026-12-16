// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Elements/PCGRasterizeMeshTerrainChannelWeights.h"

#include "PCGPin.h"
#include "Data/PCGMeshTerrainSectionData.h"
#include "Data/PCGTexture2DArrayData.h"
#include "Utils/PCGLogErrors.h"

#if WITH_EDITOR
#include "PCGModule.h"
#include "Data/PCGSpatialData.h"

#include "MeshPartition.h"
#include "MeshPartitionDefinition.h"
#include "MeshPartitionMeshBuilder.h"
#include "MeshPartitionModifierComponent.h"
#include "MeshPartitionPreviewSection.h"

#include "Async/ParallelFor.h"
#include "DynamicRHI.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "HAL/UnrealMemory.h"
#include "Math/Float16.h"
#include "Math/NumericLimits.h"
#include "PooledRenderTarget.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RHIResources.h"
#include "RenderingThread.h"
#include "UObject/WeakObjectPtrTemplates.h"
#endif // WITH_EDITOR

#define LOCTEXT_NAMESPACE "PCGRasterizeMeshTerrainChannelWeightsElement"

namespace UE::MeshPartition
{

namespace PCGRasterizeMeshTerrainChannelWeights
{
	// Optional. The bounds of its data are the world bounds the texture covers.
	const FName BoundingShapePinLabel("Bounding Shape");

#if WITH_EDITOR
	namespace Rasterizer = PCGMeshTerrainChannelWeightRasterizer;

	EPixelFormat GetPixelFormat(EPCGMeshTerrainChannelRasterPrecision InPrecision)
	{
		switch (InPrecision)
		{
		case EPCGMeshTerrainChannelRasterPrecision::Float16:
			return PF_R16F;
		case EPCGMeshTerrainChannelRasterPrecision::Float32:
			return PF_R32_FLOAT;
		case EPCGMeshTerrainChannelRasterPrecision::Unorm8: // fallthrough
		default:
			return PF_G8;
		}
	}

	int32 GetBytesPerTexel(EPixelFormat InPixelFormat)
	{
		switch (InPixelFormat)
		{
		case PF_R16F:
			return sizeof(FFloat16);
		case PF_R32_FLOAT:
			return sizeof(float);
		case PF_G8: // fallthrough
		default:
			return sizeof(uint8);
		}
	}

	/** Converts a slice of a rasterization to tightly packed texels of a pixel format GetPixelFormat returns. */
	TArray64<uint8> ConvertSlice(TConstArrayView<float> InValues, EPixelFormat InPixelFormat)
	{
		TArray64<uint8> Bytes;
		Bytes.SetNumUninitialized(static_cast<int64>(InValues.Num()) * GetBytesPerTexel(InPixelFormat));

		switch (InPixelFormat)
		{
		case PF_R16F:
		{
			FFloat16* Texels = reinterpret_cast<FFloat16*>(Bytes.GetData());
			for (int32 Index = 0; Index < InValues.Num(); ++Index)
			{
				Texels[Index] = FFloat16(InValues[Index]);
			}
			break;
		}
		case PF_R32_FLOAT:
		{
			FMemory::Memcpy(Bytes.GetData(), InValues.GetData(), Bytes.Num());
			break;
		}
		case PF_G8: // fallthrough
		default:
		{
			for (int32 Index = 0; Index < InValues.Num(); ++Index)
			{
				// Clamped as a float first, since a NaN or a large value does not convert to an integer.
				const float Value = FMath::IsNaN(InValues[Index]) ? 0.0f : FMath::Clamp(InValues[Index], 0.0f, 1.0f);
				Bytes[Index] = static_cast<uint8>(FMath::RoundToInt32(Value * MAX_uint8));
			}
			break;
		}
		}

		return Bytes;
	}

	/** Gets the bounds the texture covers, from the bounding shape pin when it has data and from the execution of the graph otherwise. */
	FBox GetRasterBounds(const FPCGRasterizeMeshTerrainChannelWeightsContext* Context)
	{
		FBox Bounds(ForceInit);

		for (const FPCGTaggedData& BoundingShapeInput : Context->InputData.GetInputsByPin(BoundingShapePinLabel))
		{
			if (const UPCGSpatialData* BoundingShape = Cast<UPCGSpatialData>(BoundingShapeInput.Data.Get()))
			{
				Bounds += BoundingShape->GetBounds();
			}
		}

		if (!Bounds.IsValid && Context->ExecutionSource.IsValid())
		{
			Bounds = Context->ExecutionSource->GetExecutionState().GetBounds();
		}

		return Bounds;
	}

	/** An input section that has a mesh to rasterize, with the mesh terrain it is part of. */
	struct FInputSection
	{
		APreviewSection* PreviewSection = nullptr;
		const AMeshPartition* MeshPartition = nullptr;
	};

	/** Gets the input sections that are editor preview sections of a mesh terrain, and logs on the graph for the other ones. */
	TArray<FInputSection> GetInputSections(FPCGRasterizeMeshTerrainChannelWeightsContext* Context)
	{
		TArray<FInputSection> InputSections;

		for (const FPCGTaggedData& Input : Context->InputData.GetInputsByPin(PCGPinConstants::DefaultInputLabel))
		{
			const UPCGMeshTerrainSectionData* SectionData = Cast<UPCGMeshTerrainSectionData>(Input.Data.Get());
			if (!SectionData)
			{
				continue;
			}

			AActor* SectionActor = SectionData->GetSectionActor();
			if (!SectionActor)
			{
				PCGLog::LogWarningOnGraph(LOCTEXT("InvalidActor", "Input section actor is not valid."), Context);
				continue;
			}

			APreviewSection* PreviewSection = Cast<APreviewSection>(SectionActor);
			const AMeshPartition* MeshPartition = PreviewSection ? PreviewSection->GetParent() : nullptr;
			if (!MeshPartition)
			{
				PCGLog::LogWarningOnGraph(FText::Format(LOCTEXT("NotPreviewSection", "Section '{0}' is not an editor preview section of a mesh terrain, so it has no mesh to rasterize channels from."), FText::FromString(SectionActor->GetName())), Context);
				continue;
			}

			InputSections.Add({ PreviewSection, MeshPartition });
		}

		return InputSections;
	}

	/**
	 * Makes the settings of a build that returns the mesh of a section, channels included, from the modifiers the section was built from.
	 * A rasterization reads vertex positions and channels only, so the build leaves out what the display of a section needs on top of them:
	 * normals, tangents, texture coordinates and channel textures.
	 */
	FBuilderSettings MakeSectionMeshBuilderSettings(const APreviewSection& InPreviewSection, const AMeshPartition& InMeshPartition)
	{
		FBuilderSettings BuilderSettings;
		BuilderSettings.Transform = InMeshPartition.GetActorTransform();
		// The section's modifiers are one group already. A complexity limit could only split its mesh over more builds.
		BuilderSettings.MaxSectionComplexity = TNumericLimits<double>::Max();
		// Rasterizing the same sections again, with other channels or another size, takes the meshes from the builder's cache.
		BuilderSettings.bCacheResult = true;

		if (const UMeshPartitionDefinition* Definition = InMeshPartition.GetMeshPartitionDefinition())
		{
			BuilderSettings.SetDefinitionSettings(*Definition);
		}

		for (const TWeakObjectPtr<UModifierComponent>& Modifier : InPreviewSection.GetModifiers())
		{
			if (UModifierComponent* ModifierComponent = Modifier.Get())
			{
				BuilderSettings.ModifiersToProcess.Add(ModifierComponent);
			}
		}

		return BuilderSettings;
	}

	/**
	 * Resolves what to rasterize from the settings and the inputs, and gets the mesh of every input section or launches the builds that return it.
	 * Returns false, after logging on the graph, when there is nothing to rasterize.
	 */
	bool GatherSections(FPCGRasterizeMeshTerrainChannelWeightsContext* Context, const UPCGRasterizeMeshTerrainChannelWeightsSettings* Settings)
	{
		if (Settings->SizeMode == EPCGMeshTerrainChannelRasterSizeMode::TexelSize && !(Settings->TexelSize > UE_KINDA_SMALL_NUMBER))
		{
			PCGLog::LogErrorOnGraph(LOCTEXT("NoTexelSize", "The texel size has to be greater than zero."), Context);
			return false;
		}

		if (Settings->SizeMode == EPCGMeshTerrainChannelRasterSizeMode::Resolution && Settings->Resolution < 1)
		{
			PCGLog::LogErrorOnGraph(LOCTEXT("NoResolution", "The resolution has to be at least one texel."), Context);
			return false;
		}

		const TArray<FInputSection> InputSections = GetInputSections(Context);

		TSharedPtr<FSharedRaster> SharedRaster = MakeShared<FSharedRaster>();
		SharedRaster->Params.Bounds = GetRasterBounds(Context);
		SharedRaster->Params.SizeMode = Settings->SizeMode == EPCGMeshTerrainChannelRasterSizeMode::Resolution ? Rasterizer::ESizeMode::Resolution : Rasterizer::ESizeMode::TexelSize;
		SharedRaster->Params.TexelSize = Settings->TexelSize;
		SharedRaster->Params.Resolution = Settings->Resolution;
		SharedRaster->Params.Channels = Settings->Channels;
		SharedRaster->PixelFormat = GetPixelFormat(Settings->Precision);

		const int32 NumChannels = SharedRaster->Params.Channels.Num();
		if (NumChannels == 0)
		{
			PCGLog::LogWarningOnGraph(LOCTEXT("NoChannel", "No channel to rasterize. Name the channels in the Channels setting."), Context);
			return false;
		}

		const int32 MaxNumSlices = static_cast<int32>(FMath::Min<uint32>(GetMaxTextureArrayLayers(), MAX_uint16));
		if (NumChannels > MaxNumSlices)
		{
			PCGLog::LogErrorOnGraph(FText::Format(LOCTEXT("TooManyChannels", "Rasterizing {0} channels takes more slices than a texture array can have, which is {1}. Rasterize fewer channels."),
				FText::AsNumber(NumChannels), FText::AsNumber(MaxNumSlices)), Context);
			return false;
		}

		const Rasterizer::FRasterLayout Layout = Rasterizer::ComputeLayout(SharedRaster->Params);
		if (Layout.Size.X <= 0 || Layout.Size.Y <= 0)
		{
			PCGLog::LogErrorOnGraph(LOCTEXT("NoBounds", "The bounds to rasterize have no area. Connect a bounding shape, or run the graph from a source that has bounds."), Context);
			return false;
		}

		// The size is not lowered to fit, since that would change the texel size or the resolution that was asked for.
		const int32 MaxTextureDimension = static_cast<int32>(GetMax2DTextureDimension());
		if (Layout.Size.X > MaxTextureDimension || Layout.Size.Y > MaxTextureDimension)
		{
			PCGLog::LogErrorOnGraph(FText::Format(LOCTEXT("TooManyTexels", "Covering the bounds takes {0} x {1} texels, and a texture can have {2} on a side at most. Use larger texels, a lower resolution or smaller bounds."),
				FText::AsNumber(Layout.Size.X), FText::AsNumber(Layout.Size.Y), FText::AsNumber(MaxTextureDimension)), Context);
			return false;
		}

		// While it runs, a rasterization holds the depth and one slice per channel as floats, then a copy of the slices in the pixel format of the texture.
		const uint64 BytesPerTexel = (NumChannels + 1) * sizeof(float) + NumChannels * GetBytesPerTexel(SharedRaster->PixelFormat);
		const uint64 RasterBytes = static_cast<uint64>(Layout.Size.X) * Layout.Size.Y * BytesPerTexel;
		if (PCGFeatureSwitches::CVarCheckSamplerMemory.GetValueOnAnyThread() && PCGFeatureSwitches::Helpers::GetAvailableMemoryForSamplers() < RasterBytes)
		{
			PCGLog::LogErrorOnGraph(FText::Format(LOCTEXT("TooLarge", "Skipped - rasterizing {0} channels at {1} x {2} texels takes more memory than is available.\nUse fewer texels or fewer channels, or adjust 'pcg.SamplerMemoryThreshold' if needed."),
				FText::AsNumber(NumChannels), FText::AsNumber(Layout.Size.X), FText::AsNumber(Layout.Size.Y)), Context);
			return false;
		}

		for (const FInputSection& InputSection : InputSections)
		{
			APreviewSection* PreviewSection = InputSection.PreviewSection;
			const AMeshPartition* MeshPartition = InputSection.MeshPartition;

			FSectionSource& Section = Context->Sections.Emplace_GetRef();
			Section.SectionName = PreviewSection->GetName();
			// The mesh of a section is in the space of its mesh terrain, whether the section holds it or a build returns it.
			Section.Transform = MeshPartition->GetActorTransform();

			// The section holds its mesh until its static meshes are built. After that, the mesh is built again from the section's modifiers.
			TSharedPtr<const FMeshData> PreviewMesh = PreviewSection->GetPreviewMesh();
			if (PreviewMesh && PreviewMesh->VertexCount() > 0)
			{
				Section.HeldMesh = MoveTemp(PreviewMesh);
				continue;
			}

			const FBuilderSettings BuilderSettings = MakeSectionMeshBuilderSettings(*PreviewSection, *MeshPartition);
			if (!BuilderSettings.ModifiersToProcess.IsEmpty())
			{
				Section.MeshBuildTasks = Build::LaunchBuilds(BuilderSettings);
			}

			if (Section.MeshBuildTasks.IsEmpty())
			{
				PCGLog::LogWarningOnGraph(FText::Format(LOCTEXT("NoMeshBuild", "Could not launch the mesh build of section '{0}' to rasterize its channels."), FText::FromString(Section.SectionName)), Context);
			}
		}

		Context->SharedRaster = MoveTemp(SharedRaster);
		return true;
	}

	bool AreMeshBuildsCompleted(const FPCGRasterizeMeshTerrainChannelWeightsContext* Context)
	{
		for (const FSectionSource& Section : Context->Sections)
		{
			if (!Build::AreAllTasksComplete(Section.MeshBuildTasks))
			{
				return false;
			}
		}

		return true;
	}

	/** Launches the task that rasterizes the meshes of the sections and converts the slices to the pixel format. Needs every mesh build to be completed. */
	void LaunchRaster(FPCGRasterizeMeshTerrainChannelWeightsContext* Context)
	{
		FSharedRaster& SharedRaster = *Context->SharedRaster;

		for (FSectionSource& Section : Context->Sections)
		{
			if (Section.HeldMesh)
			{
				SharedRaster.Meshes.Add(Rasterizer::FRasterMesh{ MoveTemp(Section.HeldMesh), Section.Transform });
				continue;
			}

			bool bHasBuiltMesh = false;
			for (const FBuildTaskHandle& MeshBuildTask : Section.MeshBuildTasks)
			{
				TSharedPtr<const FMeshData> BuiltMesh = MeshBuildTask.GetTask()->GetMesh();
				if (BuiltMesh && BuiltMesh->VertexCount() > 0)
				{
					SharedRaster.Meshes.Add(Rasterizer::FRasterMesh{ MoveTemp(BuiltMesh), Section.Transform });
					bHasBuiltMesh = true;
				}
			}

			// A section with no build already has a message from when its builds were launched.
			if (!bHasBuiltMesh && !Section.MeshBuildTasks.IsEmpty())
			{
				PCGLog::LogWarningOnGraph(FText::Format(LOCTEXT("NoBuiltMesh", "The mesh build of section '{0}' produced no mesh to rasterize channels from."), FText::FromString(Section.SectionName)), Context);
			}

			Section.MeshBuildTasks.Empty();
		}

		Context->RasterTask = Tasks::Launch(UE_SOURCE_LOCATION, [SharedRaster = Context->SharedRaster]()
		{
			const double StartSeconds = FPlatformTime::Seconds();
			const int32 NumMeshes = SharedRaster->Meshes.Num();

			SharedRaster->Result = Rasterizer::Rasterize(SharedRaster->Meshes, SharedRaster->Params, [&SharedRaster]() { return SharedRaster->bCancelRequested.load(std::memory_order_relaxed); });

			// Nothing else holds the meshes of the sections that had to be built again.
			SharedRaster->Meshes.Empty();

			if (SharedRaster->Result.bCancelled)
			{
				return;
			}

			SharedRaster->SliceBytes.SetNum(SharedRaster->Result.Slices.Num());
			ParallelFor(SharedRaster->Result.Slices.Num(), [&SharedRaster](int32 SliceIndex)
			{
				SharedRaster->SliceBytes[SliceIndex] = ConvertSlice(SharedRaster->Result.Slices[SliceIndex], SharedRaster->PixelFormat);
				SharedRaster->Result.Slices[SliceIndex].Empty();
			});

			UE_LOGF(LogPCG, Log, "Rasterized %d channels of %d mesh terrain sections top down into %d x %d texels in %.3f s.",
				SharedRaster->SliceBytes.Num(), NumMeshes, SharedRaster->Result.Layout.Size.X, SharedRaster->Result.Layout.Size.Y, FPlatformTime::Seconds() - StartSeconds);
		});
	}

	void ReportRaster(FPCGRasterizeMeshTerrainChannelWeightsContext* Context, const UPCGRasterizeMeshTerrainChannelWeightsSettings* Settings)
	{
		// With no section to rasterize, zero slices are what is expected.
		if (Context->Sections.IsEmpty())
		{
			return;
		}

		const Rasterizer::FRasterResult& Result = Context->SharedRaster->Result;

		if (!Settings->bSilenceMissingChannelWarnings)
		{
			for (const FName& MissingChannel : Result.MissingChannels)
			{
				if (!MissingChannel.IsNone())
				{
					PCGLog::LogWarningOnGraph(FText::Format(LOCTEXT("MissingChannel", "Channel '{0}' is on none of the input sections, so its slice holds no weight."), FText::FromName(MissingChannel)), Context);
				}
			}
		}

		if (Result.NumCoveredTexels == 0)
		{
			PCGLog::LogWarningOnGraph(LOCTEXT("NoCoverage", "No input section is under the bounds to rasterize, so every slice is zero."), Context);
		}
	}

	/** Enqueues the creation of the texture array on the render thread, and the copy of the rasterized slices into it. */
	void EnqueueUpload(const TSharedPtr<FSharedRaster>& InSharedRaster)
	{
		ENQUEUE_RENDER_COMMAND(PCGRasterizeMeshTerrainChannelWeightsUpload)(
			[SharedRaster = InSharedRaster](FRHICommandListImmediate& RHICmdList)
			{
				const FIntPoint Size = SharedRaster->Result.Layout.Size;
				const int32 NumSlices = SharedRaster->SliceBytes.Num();

				if (!SharedRaster->bCancelRequested.load(std::memory_order_relaxed) && NumSlices > 0)
				{
					const FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2DArray(TEXT("PCGMeshTerrainRasterizedChannelWeights"), Size, static_cast<uint16>(NumSlices), SharedRaster->PixelFormat)
						.SetFlags(ETextureCreateFlags::ShaderResource)
						.SetInitialState(ERHIAccess::SRVMask);

					FTextureRHIRef Texture = RHICmdList.CreateTexture(Desc);
					if (Texture.IsValid())
					{
						const uint32 RowBytes = Size.X * GetBytesPerTexel(SharedRaster->PixelFormat);

						for (int32 SliceIndex = 0; SliceIndex < NumSlices; ++SliceIndex)
						{
							const FRHILockTextureArgs LockArgs = FRHILockTextureArgs::Lock2DArray(Texture, SliceIndex, /*InMipIndex=*/0, RLM_WriteOnly, /*bInLockWithinMiptail=*/false);
							const FRHILockTextureResult Lock = RHICmdList.LockTexture(LockArgs);

							if (Lock.Data)
							{
								const uint8* SourceRow = SharedRaster->SliceBytes[SliceIndex].GetData();
								uint8* DestRow = static_cast<uint8*>(Lock.Data);

								for (int32 Row = 0; Row < Size.Y; ++Row)
								{
									FMemory::Memcpy(DestRow, SourceRow, RowBytes);
									SourceRow += RowBytes;
									DestRow += Lock.Stride;
								}
							}

							RHICmdList.UnlockTexture(LockArgs);
						}

						SharedRaster->TextureHandle = CreateRenderTarget(Texture, TEXT("PCGMeshTerrainRasterizedChannelWeights"));
					}
				}

				SharedRaster->SliceBytes.Empty();
				SharedRaster->bUploadDone.store(true);
			});
	}

	/** Wraps the uploaded texture in the output data. Returns false while the output data is not ready, and has to be called again then. */
	bool InitializeOutput(FPCGRasterizeMeshTerrainChannelWeightsContext* Context, const UPCGRasterizeMeshTerrainChannelWeightsSettings* Settings)
	{
		if (!Context->OutputTextureData)
		{
			Context->OutputTextureData = FPCGContext::NewObject_AnyThread<UPCGTexture2DArrayData>(Context);
		}

		const FSharedRaster& SharedRaster = *Context->SharedRaster;
		const FBox2D& CoveredRect = SharedRaster.Result.Layout.CoveredRect;
		const FVector2D Center = CoveredRect.GetCenter();
		const FVector2D Extent = CoveredRect.GetExtent();

		// A texture data covers [-1, 1] in its own space.
		FPCGTexture2DArrayDataInitParams Params;
		Params.Transform = FTransform(FQuat::Identity, FVector(Center.X, Center.Y, SharedRaster.Params.Bounds.GetCenter().Z), FVector(Extent.X, Extent.Y, FMath::Max(SharedRaster.Params.Bounds.GetExtent().Z, 1.0)));
		Params.Filter = Settings->Filter;

		return Context->OutputTextureData->Initialize(SharedRaster.TextureHandle, Params);
	}

	void EmitOutputs(FPCGRasterizeMeshTerrainChannelWeightsContext* Context)
	{
		FPCGTaggedData& Output = Context->OutputData.TaggedData.Emplace_GetRef();
		Output.Data = Context->OutputTextureData;
		Output.Pin = PCGPinConstants::DefaultOutputLabel;
	}

	/** Advances the rasterization. Returns true once the node is done, and false when it has to be called again, in which case the context is paused. */
	bool Execute(FPCGRasterizeMeshTerrainChannelWeightsContext* Context, const UPCGRasterizeMeshTerrainChannelWeightsSettings* Settings)
	{
		using EPhase = FPCGRasterizeMeshTerrainChannelWeightsContext::EPhase;

		if (Context->Phase == EPhase::GatherSections)
		{
			if (!GatherSections(Context, Settings))
			{
				return true;
			}

			Context->Phase = EPhase::WaitForMeshes;
		}

		if (Context->Phase == EPhase::WaitForMeshes)
		{
			if (!AreMeshBuildsCompleted(Context))
			{
				Context->PauseUntilNextFrame();
				return false;
			}

			LaunchRaster(Context);
			Context->Phase = EPhase::WaitForRaster;
		}

		if (Context->Phase == EPhase::WaitForRaster)
		{
			if (!Context->RasterTask.IsCompleted())
			{
				Context->PauseUntilNextFrame();
				return false;
			}

			if (Context->SharedRaster->Result.bCancelled)
			{
				return true;
			}

			ReportRaster(Context, Settings);
			EnqueueUpload(Context->SharedRaster);
			Context->Phase = EPhase::WaitForUpload;
		}

		if (Context->Phase == EPhase::WaitForUpload)
		{
			if (!Context->SharedRaster->bUploadDone.load())
			{
				Context->PauseUntilNextFrame();
				return false;
			}

			if (!Context->SharedRaster->TextureHandle)
			{
				PCGLog::LogErrorOnGraph(LOCTEXT("NoTexture", "Could not create the output texture array."), Context);
				return true;
			}

			Context->Phase = EPhase::CreateOutput;
		}

		if (!InitializeOutput(Context, Settings))
		{
			Context->PauseUntilNextFrame();
			return false;
		}

		EmitOutputs(Context);
		return true;
	}
#endif // WITH_EDITOR
}

#if WITH_EDITOR
FText UPCGRasterizeMeshTerrainChannelWeightsSettings::GetDefaultNodeTitle() const
{
	return LOCTEXT("NodeTitle", "Rasterize Mesh Terrain Channel Weights");
}

FText UPCGRasterizeMeshTerrainChannelWeightsSettings::GetNodeTooltipText() const
{
	return LOCTEXT("NodeTooltip", "Rasterizes the per vertex channel weights of the input mesh terrain sections into a texture array placed over the bounds in world space, with one slice per channel. Each texel looks straight down and takes the weights of the topmost terrain surface under its center. Editor only.");
}
#endif // WITH_EDITOR

TArray<FPCGPinProperties> UPCGRasterizeMeshTerrainChannelWeightsSettings::InputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties;

	FPCGPinProperties& InputPin = PinProperties.Emplace_GetRef(PCGPinConstants::DefaultInputLabel, FPCGDataTypeInfoMeshTerrainSection::AsId(), /*bInAllowMultipleConnections=*/true, /*bAllowMultipleData=*/true,
		LOCTEXT("InputPinTooltip", "Mesh terrain sections to rasterize. All of them are rasterized into the same texture array."));
	InputPin.SetRequiredPin();

	PinProperties.Emplace(PCGRasterizeMeshTerrainChannelWeights::BoundingShapePinLabel, EPCGDataType::Spatial, /*bInAllowMultipleConnections=*/true, /*bAllowMultipleData=*/true,
		LOCTEXT("BoundingShapePinTooltip", "Optional. Its bounds are the world bounds the texture covers. The bounds of the graph's execution are used when it is not connected."));

	return PinProperties;
}

TArray<FPCGPinProperties> UPCGRasterizeMeshTerrainChannelWeightsSettings::OutputPinProperties() const
{
	TArray<FPCGPinProperties> PinProperties;

	FPCGPinProperties& OutputPin = PinProperties.Emplace_GetRef(PCGPinConstants::DefaultOutputLabel, FPCGDataTypeInfoTexture2DArray::AsId(), /*bInAllowMultipleConnections=*/true, /*bAllowMultipleData=*/true,
		LOCTEXT("OutputPinTooltip", "Texture array with one slice per rasterized channel, placed over the bounds in world space."));
	// Has to be set after the pin properties are constructed, since allowing multiple connections turns multiple data on.
	OutputPin.bAllowMultipleData = false;

	return PinProperties;
}

FPCGElementPtr UPCGRasterizeMeshTerrainChannelWeightsSettings::CreateElement() const
{
	return MakeShared<FPCGRasterizeMeshTerrainChannelWeightsElement>();
}

#if WITH_EDITOR
void FPCGRasterizeMeshTerrainChannelWeightsContext::AddExtraStructReferencedObjects(FReferenceCollector& Collector)
{
	FPCGContext::AddExtraStructReferencedObjects(Collector);

	if (OutputTextureData)
	{
		Collector.AddReferencedObject(OutputTextureData);
	}
}
#endif // WITH_EDITOR

bool FPCGRasterizeMeshTerrainChannelWeightsElement::ExecuteInternal(FPCGContext* InContext) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPCGRasterizeMeshTerrainChannelWeightsElement::ExecuteInternal);

#if WITH_EDITOR
	FPCGRasterizeMeshTerrainChannelWeightsContext* Context = static_cast<FPCGRasterizeMeshTerrainChannelWeightsContext*>(InContext);
	const UPCGRasterizeMeshTerrainChannelWeightsSettings* Settings = Context->GetInputSettings<UPCGRasterizeMeshTerrainChannelWeightsSettings>();
	check(Settings);

	return PCGRasterizeMeshTerrainChannelWeights::Execute(Context, Settings);
#else
	PCGLog::LogWarningOnGraph(LOCTEXT("EditorOnly", "Mesh terrain channels can only be rasterized in the editor."), InContext);
	return true;
#endif // WITH_EDITOR
}

void FPCGRasterizeMeshTerrainChannelWeightsElement::AbortInternal(FPCGContext* InContext) const
{
#if WITH_EDITOR
	FPCGRasterizeMeshTerrainChannelWeightsContext* Context = static_cast<FPCGRasterizeMeshTerrainChannelWeightsContext*>(InContext);

	// The rasterization does not touch the context, so it is left to stop on its own.
	if (Context && Context->SharedRaster)
	{
		Context->SharedRaster->bCancelRequested.store(true);
	}
#endif // WITH_EDITOR
}

} // namespace UE::MeshPartition

#undef LOCTEXT_NAMESPACE
