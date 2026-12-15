// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialBakeTool.h"

#include "MaterialBakeAsset.h"
#include "MaterialBakeToolLog.h"
#include "MaterialBakeStreaming.h"
#include "MaterialBakeValidation.h"

#include "IMaterialBakingModule.h"
#include "MaterialBakingStructures.h"
#include "Modules/ModuleManager.h"

#include "Materials/MaterialInstanceBuildData.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInstanceEngineData.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"
#include "Engine/Texture2D.h"

#include "Async/ParallelFor.h"
#include "AssetCompilingManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "Logging/StructuredLog.h"
#include "Math/Float16Color.h"
#include "Misc/PackageName.h"
#include "PixelFormat.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "RenderCooker/TextureBuildData.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialBakeTool)

namespace UE::MaterialBakeTool::Private
{
	static TAutoConsoleVariable<int32> CVarBatchMemoryBudgetMB(
		TEXT("MaterialBakeTool.BatchMemoryBudgetMB"),
		0,
		TEXT("Most CPU memory, in MiB, that the render readback of one bake batch may use. Entries that don't fit are baked in later batches. 0 uses half of the available physical memory."),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarStreamingTimeoutSeconds(
		TEXT("MaterialBakeTool.StreamingTimeoutSeconds"),
		45.0f,
		TEXT("How long a bake waits for its source textures to stream in fully before it splits the batch or fails."),
		ECVF_Default);

#if WITH_DEV_AUTOMATION_TESTS
	int32 GNumRenderBatchesForTests = 0;
#endif


	/** Log an error and record it in the result. */
	static void AddError(FMaterialBakeResult& Result, FString Message)
	{
		UE_LOGFMT(LogMaterialBakeTool, Error, "{Message}", Message);
		Result.Errors.Add(MoveTemp(Message));
	}

	/** Log a warning and record it in the result. */
	static void AddWarning(FMaterialBakeResult& Result, FString Message)
	{
		UE_LOGFMT(LogMaterialBakeTool, Warning, "{Message}", Message);
		Result.Warnings.Add(MoveTemp(Message));
	}

	static bool HasMaterialCompilationErrors(UMaterialInterface& Material, FString& OutReason)
	{
		FMaterialResource* Resource = Material.GetMaterialResource(GMaxRHIShaderPlatform);
		if (Resource == nullptr)
		{
			return false;
		}

		// Static permutations defer ordinary rendering shader jobs. Finish their submitted work, but
		// do not require a finalized rendering shader map: MaterialBaking compiles its own export shaders.
		Resource->FinishCompilation();
		Resource = Material.GetMaterialResource(GMaxRHIShaderPlatform);
		if (Resource == nullptr)
		{
			return false;
		}

		const TArray<FString>& CompileErrors = Resource->GetCompileErrors();
		if (CompileErrors.IsEmpty())
		{
			return false;
		}

		OutReason = FString::Printf(TEXT("shader compilation failed: %s"), *CompileErrors[0]);
		return true;
	}

	/**
	 * Find an existing asset in memory before loading it from disk. This preserves unsaved outputs
	 * from earlier bakes and lets subsequent bakes update the same object.
	 *
	 * Returns null if not found.
	 */
	template <typename AssetType>
	static AssetType* FindOrLoadAsset(const FString& PackageName, const FString& AssetName)
	{
		const FString ObjectPath = PackageName + TEXT(".") + AssetName;
		if (AssetType* Existing = FindObject<AssetType>(nullptr, *ObjectPath))
		{
			return Existing;
		}

		if (FPackageName::DoesPackageExist(PackageName))
		{
			return LoadObject<AssetType>(nullptr, *ObjectPath);
		}
		return nullptr;
	}

	// Use the standard sRGB transfer curve when a property's returned color space differs from the
	// destination texture's. Alpha is always linear.
	static float LinearToSrgb(float Linear)
	{
		Linear = FMath::Clamp(Linear, 0.0f, 1.0f);
		return (Linear <= 0.0031308f) ? (Linear * 12.92f) : (1.055f * FMath::Pow(Linear, 1.0f / 2.4f) - 0.055f);
	}

	static float SrgbToLinear(float Srgb)
	{
		Srgb = FMath::Clamp(Srgb, 0.0f, 1.0f);
		return (Srgb <= 0.04045f) ? (Srgb / 12.92f) : (FMath::Pow((Srgb + 0.055f) / 1.055f, 2.4f));
	}

	/**
	 * Collect the (sourceChannel -> destinationChannel) routes a mapping defines, skipping any
	 * material output channel whose target is None.
	 *
	 * Source/destination are 0=R,1=G,2=B,3=A.
	 */
	static void GatherRoutes(const FMaterialBakeChannelMapping& Mapping, TArray<TPair<int32, int32>>& OutRoutes)
	{
		OutRoutes.Reset();
		const EMaterialBakeTextureChannel Targets[4] =
		{
			Mapping.RTarget, Mapping.GTarget, Mapping.BTarget, Mapping.ATarget
		};
		for (int32 SourceChannel = 0; SourceChannel < 4; ++SourceChannel)
		{
			const int32 DestinationChannel = ToTextureChannelIndex(Targets[SourceChannel]);
			if (DestinationChannel != INDEX_NONE)
			{
				OutRoutes.Add({ SourceChannel, DestinationChannel });
			}
		}
	}

	/**
	 * Whether the output's effective buffer format is RGBA16F, honoring an explicit format override.
	 */
	static bool IsHighPrecisionOutput(const FMaterialBakeOutput& Output)
	{
		const EMaterialBakePixelFormat Format = Output.bOverrideBufferFormat
			? Output.BufferFormat
			: UMaterialBakeAsset::BufferFormatFromCompression(Output.Compression);
		return Format == EMaterialBakePixelFormat::RGBA16F;
	}

	/** Get a texture value, resolving chained outputs against those already baked. */
	static UTexture* ResolveOverrideTexture(const FMaterialBakeParameterOverride& Override, const TMap<FName, TObjectPtr<UTexture>>& BakedOutputs, FMaterialBakeResult& Result)
	{
		if (Override.TextureSource == EMaterialBakeTextureSource::ExternalTexture)
		{
			return Override.ExternalTexture;
		}

		// Validation guarantees a producer exists and the bake order runs it first, but its bake can still fail.
		UTexture* Texture = BakedOutputs.FindRef(Override.BakeOutputName);
		if (Texture == nullptr)
		{
			AddError(Result, FString::Printf(TEXT("Texture parameter '%s' uses bake output '%s', which failed to bake."),
				*Override.Parameter.Name.ToString(), *Override.BakeOutputName.ToString()));
		}
		return Texture;
	}

	/**
	 * Parent a constant instance to Material. A dynamic instance can't be a parent, so for a dynamic
	 * Material this uses its parent and sets the values Material overrides.
	 */
	static void SetInstanceSource(TNotNull<UMaterialInstanceConstant*> Instance, TNotNull<UMaterialInterface*> Material)
	{
		const UMaterialInstanceDynamic* SourceInstance = Cast<UMaterialInstanceDynamic>(Material);
		if (SourceInstance == nullptr)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(Material);
			return;
		}

		Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(SourceInstance->Parent);

		// Using manual loop as CopyMaterialUniformParametersEditorOnly only matches by name
		for (const FScalarParameterValue& Value : SourceInstance->ScalarParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetScalarParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
		for (const FVectorParameterValue& Value : SourceInstance->VectorParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetVectorParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
		for (const FDoubleVectorParameterValue& Value : SourceInstance->DoubleVectorParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetDoubleVectorParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
		for (const FTextureParameterValue& Value : SourceInstance->TextureParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetTextureParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
		for (const FFontParameterValue& Value : SourceInstance->FontParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetFontParameterValueEditorOnly(Value.ParameterInfo, Value.FontValue, Value.FontPage);
		}
		for (const FTextureCollectionParameterValue& Value : SourceInstance->TextureCollectionParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetTextureCollectionParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
		for (const FRuntimeVirtualTextureParameterValue& Value : SourceInstance->RuntimeVirtualTextureParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetRuntimeVirtualTextureParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
		for (const FSparseVolumeTextureParameterValue& Value : SourceInstance->SparseVolumeTextureParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetSparseVolumeTextureParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
		for (const FMaterialCacheFieldParameterValue& Value : SourceInstance->MaterialCacheFieldParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetMaterialCacheFieldParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
		for (const FToonProfileParameterValue& Value : SourceInstance->ToonProfileParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetToonProfileParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
		for (const FParameterCollectionParameterValue& Value : SourceInstance->ParameterCollectionParameterValues)
		{
			Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParameterCollectionParameterValueEditorOnly(Value.ParameterInfo, Value.ParameterValue);
		}
	}

	/**
	 * Apply overrides to a transient dynamic material instance, or return the source material if
	 * there are none.
	 *
	 * Static switches use a transient constant instance to compile a new permutation.
	 *
	 * The caller waits for compilation after building all proxies, so their shaders compile in
	 * parallel.
	 *
	 * Returns null, after reporting why, if a chained texture input is missing or a final material
	 * instance refuses the static switch overrides.
	 */
	static UMaterialInterface* BuildProxyMaterial(
		const FMaterialBakeEntry& Entry,
		TConstArrayView<FMaterialBakeParameterOverride> Overrides,
		const TMap<FName, TObjectPtr<UTexture>>& BakedOutputs,
		FMaterialBakeResult& Result)
	{
		if (Overrides.Num() == 0)
		{
			return Entry.Material;
		}

		const bool bHasStaticSwitch = Overrides.ContainsByPredicate([](const FMaterialBakeParameterOverride& Override)
		{
			return Override.Type == EMaterialBakeParameterType::StaticSwitch;
		});

		if (bHasStaticSwitch)
		{
			const FName Name = MakeUniqueObjectName(GetTransientPackage(), UMaterialInstanceConstant::StaticClass(), *FString::Printf(TEXT("MIC_Bake_%s"), *Entry.Name.ToString()));
			UMaterialInstanceConstant* Instance = NewObject<UMaterialInstanceConstant>(GetTransientPackage(), Name, RF_Transient);
			SetInstanceSource(Instance, Entry.Material.Get());

			// The engine silently ignores static switch values below a final instance, which would bake the wrong permutation.
			if (const UMaterialInstance* FinalAncestor = Instance->FindFinalAncestor())
			{
				AddError(Result, FString::Printf(TEXT("Entry '%s' has static switch overrides, but its material is below the final material instance '%s', which doesn't allow them."),
					*Entry.Name.ToString(), *FinalAncestor->GetPathName()));
				return nullptr;
			}

			for (const FMaterialBakeParameterOverride& Override : Overrides)
			{
				switch (Override.Type)
				{
					case EMaterialBakeParameterType::Scalar:
						Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetScalarParameterValueEditorOnly(Override.Parameter, Override.ScalarValue);
						break;
					case EMaterialBakeParameterType::Vector:
						Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetVectorParameterValueEditorOnly(Override.Parameter, Override.VectorValue);
						break;
					case EMaterialBakeParameterType::Texture:
					{
						UTexture* Texture = ResolveOverrideTexture(Override, BakedOutputs, Result);
						if (Texture == nullptr)
						{
							return nullptr;
						}
						Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetTextureParameterValueEditorOnly(Override.Parameter, Texture);
						break;
					}
					case EMaterialBakeParameterType::StaticSwitch:
						Instance->GetPartial<FMaterialInstanceBuildData>().SetStaticSwitchParameterValueEditorOnly(Override.Parameter, Override.bStaticSwitchValue);
						break;
				}
			}

			Instance->UpdateStaticPermutation();
			return Instance;
		}

		UMaterialInstanceDynamic* Instance = CreateDynamicInstance(Entry.Material.Get());
		for (const FMaterialBakeParameterOverride& Override : Overrides)
		{
			switch (Override.Type)
			{
				case EMaterialBakeParameterType::Scalar:
					Instance->SetScalarParameterValueByInfo(Override.Parameter, Override.ScalarValue);
					break;
				case EMaterialBakeParameterType::Vector:
					Instance->SetVectorParameterValueByInfo(Override.Parameter, Override.VectorValue);
					break;
				case EMaterialBakeParameterType::Texture:
				{
					UTexture* Texture = ResolveOverrideTexture(Override, BakedOutputs, Result);
					if (Texture == nullptr)
					{
						return nullptr;
					}
					Instance->SetTextureParameterValueByInfo(Override.Parameter, Texture);
					break;
				}
				case EMaterialBakeParameterType::StaticSwitch:
					// Handled by the constant instance path above.
					break;
			}
		}
		return Instance;
	}

	/** One material property as the engine bake rendered it. */
	struct FRenderedProperty
	{
		const TArray<FFloat16Color>* HDRData = nullptr;
		const TArray<FColor>* LDRData = nullptr;
		FIntPoint Size = FIntPoint::ZeroValue;

		/** Whether RGB is stored linear rather than sRGB-encoded. Alpha is always linear. */
		bool bLinear = true;

		bool HasData() const
		{
			const int64 PixelCount = static_cast<int64>(Size.X) * Size.Y;
			if (HDRData != nullptr)
			{
				return HDRData->Num() == PixelCount;
			}
			return LDRData != nullptr && LDRData->Num() == PixelCount;
		}

		/** A channel (0=R,1=G,2=B,3=A) of a pixel, normalized, in the space it's stored in. */
		float Read(int64 PixelIndex, int32 Channel) const
		{
			if (HDRData != nullptr)
			{
				const FFloat16Color& Color = (*HDRData)[PixelIndex];
				switch (Channel)
				{
					case 0:  return Color.R.GetFloat();
					case 1:  return Color.G.GetFloat();
					case 2:  return Color.B.GetFloat();
					default: return Color.A.GetFloat();
				}
			}

			const FColor& Color = (*LDRData)[PixelIndex];
			switch (Channel)
			{
				case 0:  return Color.R / 255.0f;
				case 1:  return Color.G / 255.0f;
				case 2:  return Color.B / 255.0f;
				default: return Color.A / 255.0f;
			}
		}
	};

	/** An output's pixels in its storage format: 8-bit BGRA or float16 RGBA. */
	struct FPackedOutput
	{
		bool bFloat = false;
		TArray<FColor> Bytes;
		TArray<FFloat16Color> Halves;

		const uint8* GetData() const
		{
			return bFloat ? reinterpret_cast<const uint8*>(Halves.GetData()) : reinterpret_cast<const uint8*>(Bytes.GetData());
		}
	};

	static void SetChannel(FColor& Color, int32 Channel, float Value)
	{
		const uint8 Byte = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Value * 255.0f), 0, 255));
		switch (Channel)
		{
			case 0:  Color.R = Byte; break;
			case 1:  Color.G = Byte; break;
			case 2:  Color.B = Byte; break;
			default: Color.A = Byte; break;
		}
	}

	static void SetChannel(FFloat16Color& Color, int32 Channel, float Value)
	{
		switch (Channel)
		{
			case 0:  Color.R = FFloat16(Value); break;
			case 1:  Color.G = FFloat16(Value); break;
			case 2:  Color.B = FFloat16(Value); break;
			default: Color.A = FFloat16(Value); break;
		}
	}

	/**
	 * The render texels a box filter averages for each output texel along one axis, with weights.
	 *
	 * Each output texel covers SourceSize / DestinationSize render texels; a render texel it only
	 * partly covers is weighted by the covered part.
	 *
	 * Taps of output texel I are [Start[I], Start[I + 1]).
	 */
	struct FBoxTaps
	{
		TArray<int32> Start;
		TArray<int32> Texels;
		TArray<float> Weights;

		void Build(int32 SourceSize, int32 DestinationSize)
		{
			// Positions are in units of 1 / DestinationSize render texels, so the arithmetic is exact.
			const int64 Footprint = SourceSize;
			Start.Reserve(DestinationSize + 1);
			for (int32 Index = 0; Index < DestinationSize; ++Index)
			{
				Start.Add(Texels.Num());
				const int64 Low = static_cast<int64>(Index) * SourceSize;
				const int64 High = Low + Footprint;
				const int32 FirstTexel = static_cast<int32>(Low / DestinationSize);
				const int32 LastTexel = static_cast<int32>((High - 1) / DestinationSize);
				for (int32 Texel = FirstTexel; Texel <= LastTexel; ++Texel)
				{
					const int64 Covered = FMath::Min(High, (static_cast<int64>(Texel) + 1) * DestinationSize) - FMath::Max(Low, static_cast<int64>(Texel) * DestinationSize);
					Texels.Add(Texel);
					Weights.Add(static_cast<float>(static_cast<double>(Covered) / static_cast<double>(Footprint)));
				}
			}
			Start.Add(Texels.Num());
		}
	};

	/**
	 * Write one material output channel into one texture channel of every pixel, resampling from the
	 * render size to the output size and converting between color spaces.
	 */
	template <typename PixelType>
	static void WriteRoute(
		const FRenderedProperty& Rendered,
		int32 SourceChannel,
		int32 DestinationChannel,
		bool bDestinationSrgb,
		const FIntPoint& Size,
		EMaterialBakeResampleFilter Filter,
		TArray<PixelType>& Pixels)
	{
		const FIntPoint RenderSize = Rendered.Size;
		const bool bSourceSrgb = !Rendered.bLinear && SourceChannel != 3;
		const bool bBoxFilter = RenderSize != Size && Filter == EMaterialBakeResampleFilter::Box;

		FBoxTaps TapsX;
		FBoxTaps TapsY;
		if (bBoxFilter)
		{
			TapsX.Build(RenderSize.X, Size.X);
			TapsY.Build(RenderSize.Y, Size.Y);
		}

		ParallelFor(Size.Y, [&Rendered, SourceChannel, DestinationChannel, bDestinationSrgb, Size, &Pixels, RenderSize, bSourceSrgb, bBoxFilter, &TapsX, &TapsY](int32 Y)
		{
			for (int32 X = 0; X < Size.X; ++X)
			{
				float Value = 0.0f;
				if (bBoxFilter)
				{
					// Average in linear space, so sRGB-encoded colors don't darken.
					for (int32 TapY = TapsY.Start[Y]; TapY < TapsY.Start[Y + 1]; ++TapY)
					{
						const int64 RowStart = static_cast<int64>(TapsY.Texels[TapY]) * RenderSize.X;
						float RowSum = 0.0f;
						for (int32 TapX = TapsX.Start[X]; TapX < TapsX.Start[X + 1]; ++TapX)
						{
							const float Sample = Rendered.Read(RowStart + TapsX.Texels[TapX], SourceChannel);
							RowSum += TapsX.Weights[TapX] * (bSourceSrgb ? SrgbToLinear(Sample) : Sample);
						}
						Value += TapsY.Weights[TapY] * RowSum;
					}
					if (bDestinationSrgb)
					{
						Value = LinearToSrgb(Value);
					}
				}
				else
				{
					// The rendered texel under the center of the output texel; the same texel when the sizes match.
					const int64 SourceX = ((2 * static_cast<int64>(X) + 1) * RenderSize.X) / (2 * static_cast<int64>(Size.X));
					const int64 SourceY = ((2 * static_cast<int64>(Y) + 1) * RenderSize.Y) / (2 * static_cast<int64>(Size.Y));
					Value = Rendered.Read(SourceY * RenderSize.X + SourceX, SourceChannel);

					// Converting only when the spaces differ keeps an sRGB Base Color byte-identical in an sRGB texture.
					if (bSourceSrgb && !bDestinationSrgb)
					{
						Value = SrgbToLinear(Value);
					}
					else if (!bSourceSrgb && bDestinationSrgb)
					{
						Value = LinearToSrgb(Value);
					}
				}

				SetChannel(Pixels[static_cast<int64>(Y) * Size.X + X], DestinationChannel, Value);
			}
		});
	}

	/**
	 * Pack an output from its rendered properties.
	 *
	 * FindRendered returns the render of a property at the output's render size and precision.
	 *
	 * Returns false if a property wasn't rendered.
	 */
	static bool PackOutput(
		const FMaterialBakeOutput& Output,
		TFunctionRef<const FRenderedProperty*(EMaterialProperty)> FindRendered,
		FPackedOutput& OutPacked,
		FMaterialBakeResult& Result)
	{
		const FIntPoint Size = Output.Size;
		const int64 PixelCount = static_cast<int64>(Size.X) * Size.Y;
		OutPacked.bFloat = IsHighPrecisionOutput(Output);

		// Unmapped channels keep the default color.
		if (OutPacked.bFloat)
		{
			const FLinearColor DefaultLinear(
				Output.DefaultColor.R / 255.0f,
				Output.DefaultColor.G / 255.0f,
				Output.DefaultColor.B / 255.0f,
				Output.DefaultColor.A / 255.0f);
			OutPacked.Halves.Init(FFloat16Color(DefaultLinear), PixelCount);
		}
		else
		{
			OutPacked.Bytes.Init(Output.DefaultColor, PixelCount);
		}

		// Collisions (a texture channel targeted twice) are rejected up front by validation.
		TArray<TPair<int32, int32>> Routes;
		for (const FMaterialBakeChannelMapping& Channel : Output.Channels)
		{
			GatherRoutes(Channel, Routes);
			if (Routes.Num() == 0)
			{
				continue;
			}

			const EMaterialProperty Property = Channel.SourceProperty.GetValue();
			const FRenderedProperty* Rendered = FindRendered(Property);
			if (Rendered == nullptr || !Rendered->HasData())
			{
				AddError(Result, FString::Printf(TEXT("Output '%s': the engine bake returned no data for %s."),
					*Output.Name.ToString(), *StaticEnum<EMaterialProperty>()->GetNameStringByValue(Property)));
				return false;
			}

			for (const TPair<int32, int32>& Route : Routes)
			{
				const int32 SourceChannel = Route.Key;
				const int32 DestinationChannel = Route.Value;

				// fp16 outputs store linear; 8-bit sRGB outputs store RGB as sRGB and alpha as linear.
				const bool bDestinationSrgb = !OutPacked.bFloat && Output.bSRGB && DestinationChannel != 3;
				if (OutPacked.bFloat)
				{
					WriteRoute(*Rendered, SourceChannel, DestinationChannel, bDestinationSrgb, Size, Output.ResampleFilter, OutPacked.Halves);
				}
				else
				{
					WriteRoute(*Rendered, SourceChannel, DestinationChannel, bDestinationSrgb, Size, Output.ResampleFilter, OutPacked.Bytes);
				}
			}
		}
		return true;
	}

	/**
	 * Create the output texture from its packed pixels: a new transient texture for chain
	 * intermediates and InMemory bakes, otherwise a new or updated asset under OutputPath.
	 */
	static UTexture2D* CreateOutputTexture(
		const FMaterialBakeOutput& Output,
		const FPackedOutput& Packed,
		const FString& OutputPath,
		const FMaterialBakeOptions& Options)
	{
		const ETextureSourceFormat SourceFormat = Packed.bFloat ? TSF_RGBA16F : TSF_BGRA8;

		const FString TextureName = Output.Name.ToString();
		const bool bInMemory = Output.bTransient || Options.Destination == EMaterialBakeDestination::InMemory;
		UObject* Outer = nullptr;
		FName ObjectName = Output.Name;
		EObjectFlags Flags = RF_NoFlags;
		UPackage* Package = nullptr;
		UTexture2D* Texture = nullptr;

		if (bInMemory)
		{
			// Always a new object with a unique name. Reusing one by name would let repeated or overlapping
			// bakes overwrite textures that an earlier caller still holds.
			Outer = (Options.Outer != nullptr && !Output.bTransient) ? Options.Outer.Get() : GetTransientPackage();
			ObjectName = MakeUniqueObjectName(Outer, UTexture2D::StaticClass(), Output.Name);
			Flags = RF_Transient;
		}
		else
		{
			const FString PackageName = OutputPath / TextureName;
			Flags = RF_Public | RF_Standalone;
			Texture = FindOrLoadAsset<UTexture2D>(PackageName, TextureName);
			Package = (Texture != nullptr) ? Texture->GetOutermost() : CreatePackage(*PackageName);
			Outer = Package;
		}

		// Preserve references held by materials and editors when rebaking an existing texture. Edit
		// notifications invalidate its cached platform data and refresh those consumers.
		const bool bCreated = Texture == nullptr;
		if (bCreated)
		{
			Texture = NewObject<UTexture2D>(Outer, ObjectName, Flags);
		}
		else
		{
			Texture->PreEditChange(nullptr);
		}

		Texture->GetPartial<FTextureBuildData>().Source.Init(Output.Size.X, Output.Size.Y, /*NumSlices*/ 1, /*NumMips*/ 1, SourceFormat, Packed.GetData());
		Texture->SRGB = Output.bSRGB;

		if (Output.bTransient)
		{
			// Keep uncompressed but preserve the source precision so downstream sampling is exact.
			Texture->CompressionSettings = Packed.bFloat ? TC_HDR : TC_VectorDisplacementmap;
			Texture->GetPartial<FTextureBuildData>().MipGenSettings = TMGS_NoMipmaps;
		}
		else
		{
			Texture->CompressionSettings = Output.Compression;
			Texture->LODGroup = Output.bOverrideLODGroup
				? Output.LODGroup.GetValue()
				: UMaterialBakeAsset::LODGroupFromCompression(Output.Compression);
			Texture->VirtualTextureStreaming = Output.bVirtualTextureStreaming;
			Texture->GetPartial<FTextureBuildData>().MipGenSettings = Output.MipGenSettings;
			Texture->AddressX = Output.AddressX;
			Texture->AddressY = Output.AddressY;
		}

		Texture->UpdateResource();
		Texture->PostEditChange();

		if (!bInMemory && Package != nullptr)
		{
			// Only a freshly created asset needs registering; an update just dirties the package.
			if (bCreated)
			{
				FAssetRegistryModule::AssetCreated(Texture);
			}
			Package->MarkPackageDirty();
		}

		return Texture;
	}

	/** Set a value read from another material. Only CopyableParameterTypes are handled. */
	static void SetCopiedParameterValue(UMaterialInstanceConstant& Instance, const FMaterialParameterInfo& Parameter, const FMaterialParameterValue& Value)
	{
		switch (Value.Type)
		{
			case EMaterialParameterType::Scalar:
				Instance.GetPartial<FMaterialInstanceConstantBuildData>().SetScalarParameterValueEditorOnly(Parameter, Value.AsScalar());
				break;
			case EMaterialParameterType::Vector:
				Instance.GetPartial<FMaterialInstanceConstantBuildData>().SetVectorParameterValueEditorOnly(Parameter, Value.AsLinearColor());
				break;
			case EMaterialParameterType::DoubleVector:
				Instance.GetPartial<FMaterialInstanceConstantBuildData>().SetDoubleVectorParameterValueEditorOnly(Parameter, Value.AsVector4d());
				break;
			case EMaterialParameterType::Texture:
				Instance.GetPartial<FMaterialInstanceConstantBuildData>().SetTextureParameterValueEditorOnly(Parameter, Cast<UTexture>(Value.AsTextureObject()));
				break;
			case EMaterialParameterType::StaticSwitch:
				Instance.GetPartial<FMaterialInstanceBuildData>().SetStaticSwitchParameterValueEditorOnly(Parameter, Value.AsStaticSwitch());
				break;
			case EMaterialParameterType::StaticComponentMask:
				Instance.GetPartial<FMaterialInstanceBuildData>().SetStaticComponentMaskParameterValueEditorOnly(Parameter, Value.AsStaticComponentMask());
				break;
			default:
				checkNoEntry();
				break;
		}
	}

	/**
	 * Copy the target material's chosen parameters from the entry's source material.
	 *
	 * Returns true if a static parameter was copied, so the instance's static permutation needs updating.
	 */
	static bool CopySourceParameters(const FMaterialBakeTargetMaterial& Target, const UMaterialInterface& Source, UMaterialInstanceConstant& Instance)
	{
		bool bCopiedStaticValues = false;

		if (Target.bCopyAllNumericalParameters)
		{
			constexpr EMaterialParameterType NumericalTypes[] =
			{
				EMaterialParameterType::Scalar,
				EMaterialParameterType::Vector,
				EMaterialParameterType::DoubleVector
			};

			for (const EMaterialParameterType Type : NumericalTypes)
			{
				// The instance has no values yet, so these are the parent's.
				TMap<FMaterialParameterInfo, FMaterialParameterMetadata> InstanceParameters;
				Instance.GetAllParametersOfType(Type, InstanceParameters);
				for (const TPair<FMaterialParameterInfo, FMaterialParameterMetadata>& Parameter : InstanceParameters)
				{
					// Only differing values become overrides, so the instance still follows its parent for the rest.
					FMaterialParameterMetadata SourceValue;
					if (Source.GetParameterValue(Type, Parameter.Key, SourceValue) && SourceValue.Value != Parameter.Value.Value)
					{
						SetCopiedParameterValue(Instance, Parameter.Key, SourceValue.Value);
					}
				}
			}
		}

		for (const FMaterialParameterInfo& Parameter : Target.ParametersToCopy)
		{
			FMaterialParameterValue SourceValue;
			if (!FindCopyableParameterValue(Source, Parameter, SourceValue))
			{
				continue;
			}

			// Setting a static value compiles a new permutation, so only values that change Parent's are set.
			if (IsStaticMaterialParameter(SourceValue.Type))
			{
				if (!ShouldCopyStaticValue(*Target.Parent, Parameter, SourceValue))
				{
					continue;
				}
				bCopiedStaticValues = true;
			}

			SetCopiedParameterValue(Instance, Parameter, SourceValue);
		}

		return bCopiedStaticValues;
	}

	/**
	 * Create the entry's target material instance once every output is baked: a new transient instance
	 * in InMemory mode, otherwise a new or updated asset under OutputPath.
	 *
	 * Returns null on failure.
	 */
	static UMaterialInstanceConstant* CreateTargetMaterial(
		const FMaterialBakeEntry& Entry,
		const TMap<FName, TObjectPtr<UTexture>>& BakedOutputs,
		const FString& OutputPath,
		const FMaterialBakeOptions& Options,
		FMaterialBakeResult& Result)
	{
		const FMaterialBakeTargetMaterial& Target = Entry.TargetMaterial;

		// Resolve textures before touching the instance, so a failed input doesn't leave an existing asset half updated.
		TArray<UTexture*> Textures;
		Textures.Reserve(Target.ParameterValues.Num());
		for (const FMaterialBakeParameterOverride& Value : Target.ParameterValues)
		{
			UTexture* Texture = nullptr;
			if (Value.Type == EMaterialBakeParameterType::Texture)
			{
				Texture = ResolveOverrideTexture(Value, BakedOutputs, Result);
				if (Texture == nullptr)
				{
					AddError(Result, FString::Printf(TEXT("Target material '%s' was not created because a texture it uses is missing."), *Target.Name.ToString()));
					return nullptr;
				}
			}
			Textures.Add(Texture);
		}

		UMaterialInstanceConstant* Instance = nullptr;
		UPackage* Package = nullptr;
		bool bCreated = false;
		if (Options.Destination == EMaterialBakeDestination::InMemory)
		{
			// Always a new object, like the in-memory textures, so repeated bakes don't change instances an earlier caller holds.
			UObject* Outer = Options.Outer != nullptr ? Options.Outer.Get() : GetTransientPackage();
			const FName ObjectName = MakeUniqueObjectName(Outer, UMaterialInstanceConstant::StaticClass(), Target.Name);
			Instance = NewObject<UMaterialInstanceConstant>(Outer, ObjectName, RF_Transient);
			bCreated = true;
		}
		else
		{
			const FString PackageName = OutputPath / Target.Name.ToString();
			Instance = FindOrLoadAsset<UMaterialInstanceConstant>(PackageName, Target.Name.ToString());
			if (Instance != nullptr)
			{
				// Update the existing asset in place, so whatever references it picks up the change.
				Package = Instance->GetPackage();
				Instance->PreEditChange(nullptr);

				// Start from the parent again, so values from an earlier bake that are no longer set don't linger.
				Instance->GetPartial<FMaterialInstanceConstantBuildData>().ClearParameterValuesEditorOnly();

				// That keeps static values, so drop them and their permutation too. This happens before the parent is
				// set, since a parent change compiles the instance's current permutation against the new parent.
				Instance->UpdateStaticPermutation(FStaticParameterSet());
			}
			else
			{
				Package = CreatePackage(*PackageName);
				Instance = NewObject<UMaterialInstanceConstant>(Package, Target.Name, RF_Public | RF_Standalone);
				bCreated = true;
			}
		}

		Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(Target.Parent);

		bool bHasStaticValues = false;
		if (Entry.Material != nullptr)
		{
			bHasStaticValues = CopySourceParameters(Target, *Entry.Material, *Instance);
		}

		for (int32 ValueIndex = 0; ValueIndex < Target.ParameterValues.Num(); ++ValueIndex)
		{
			const FMaterialBakeParameterOverride& Value = Target.ParameterValues[ValueIndex];
			switch (Value.Type)
			{
				case EMaterialBakeParameterType::Scalar:
					Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetScalarParameterValueEditorOnly(Value.Parameter, Value.ScalarValue);
					break;
				case EMaterialBakeParameterType::Vector:
					Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetVectorParameterValueEditorOnly(Value.Parameter, Value.VectorValue);
					break;
				case EMaterialBakeParameterType::Texture:
					Instance->GetPartial<FMaterialInstanceConstantBuildData>().SetTextureParameterValueEditorOnly(Value.Parameter, Textures[ValueIndex]);
					break;
				case EMaterialBakeParameterType::StaticSwitch:
					Instance->GetPartial<FMaterialInstanceBuildData>().SetStaticSwitchParameterValueEditorOnly(Value.Parameter, Value.bStaticSwitchValue);
					bHasStaticValues = true;
					break;
			}
		}

		// Without static values the instance uses its parent's shaders, which works for a cooked parent.
		//
		// The update is forced because the setters above already changed the instance's static values, so an
		// unforced update would find nothing to compile.
		if (bHasStaticValues)
		{
			Instance->UpdateStaticPermutation();
			FAssetCompilingManager::Get().FinishAllCompilation();
		}

		Instance->PostEditChange();

		if (Package != nullptr)
		{
			if (bCreated)
			{
				FAssetRegistryModule::AssetCreated(Instance);
			}
			Package->MarkPackageDirty();
		}

		return Instance;
	}

	/** A material property an entry renders: one per distinct property, render size and precision. */
	struct FRenderRequest
	{
		EMaterialProperty Property = MP_MAX;
		FIntPoint Size = FIntPoint::ZeroValue;
		bool bHighPrecision = false;

		/** The entry's FMaterialData that renders it. */
		int32 MaterialDataIndex = INDEX_NONE;

		bool Matches(EMaterialProperty InProperty, const FIntPoint& InSize, bool bInHighPrecision) const
		{
			return Property == InProperty && Size == InSize && bHighPrecision == bInHighPrecision;
		}
	};

	/** An entry's render requests, shared by outputs with matching property, size, and precision. */
	struct FEntryRender
	{
		int32 EntryIndex = INDEX_NONE;
		TStrongObjectPtr<UMaterialInterface> Material;
		TArray<FRenderRequest> Requests;

		/**
		 * MaterialBaking renders each property of an FMaterialData once, at one size, so a property
		 * needed at two sizes or precisions goes into a second FMaterialData for the same material.
		 */
		TArray<FMaterialData> MaterialData;

		TArray<UTexture*> SourceTextures;

		/** CPU memory the engine bake holds for this entry's renders until the batch completes. */
		int64 ReadbackBytes = 0;
	};

	/** State shared by every batch of one bake. */
	struct FBakeContext
	{
		const TArray<FMaterialBakeEntry>& Entries;
		const FString& OutputPath;
		const FMaterialBakeOptions& Options;
		FMaterialBakeResult& Result;
		IMaterialBakingModule& BakingModule;

		TMap<FName, TObjectPtr<UTexture>> BakedOutputs;
		TSet<int32> FailedEntries;
		bool bSuccess = true;

		/** Source textures already checked for mips the cook dropped, so a texture several entries share is reported once. */
		TSet<const UTexture*> CheckedCookedTextures;
	};

	static FEntryRender PlanEntryRender(int32 EntryIndex, const FMaterialBakeEntry& Entry, UMaterialInterface* Material)
	{
		FEntryRender Render;
		Render.EntryIndex = EntryIndex;
		Render.Material = TStrongObjectPtr<UMaterialInterface>(Material);

		TArray<TPair<int32, int32>> Routes;
		for (const FMaterialBakeOutput& Output : Entry.Outputs)
		{
			const FIntPoint RenderSize = GetRenderSize(Output);
			const bool bHighPrecision = IsHighPrecisionOutput(Output);

			for (const FMaterialBakeChannelMapping& Channel : Output.Channels)
			{
				// A mapping with every target set to None renders nothing.
				GatherRoutes(Channel, Routes);
				const EMaterialProperty Property = Channel.SourceProperty.GetValue();
				if (Routes.Num() == 0 || Render.Requests.ContainsByPredicate([Property, RenderSize, bHighPrecision](const FRenderRequest& Request)
				{
					return Request.Matches(Property, RenderSize, bHighPrecision);
				}))
				{
					continue;
				}

				FRenderRequest& Request = Render.Requests.AddDefaulted_GetRef();
				Request.Property = Property;
				Request.Size = RenderSize;
				Request.bHighPrecision = bHighPrecision;

				Request.MaterialDataIndex = Render.MaterialData.IndexOfByPredicate([Property](const FMaterialData& Data)
				{
					return !Data.PropertySizes.Contains(Property);
				});

				if (Request.MaterialDataIndex == INDEX_NONE)
				{
					FMaterialData& Data = Render.MaterialData.AddDefaulted_GetRef();
					Data.Material = Material;
					Data.BackgroundColor = FColor::Black;
					Data.LinearBakeMode = EMaterialBakeLinearMode::Corrected;

					// The bake renders a full UV-space quad, so there are no UV islands to dilate and no benefit to
					// shrinking. Disable both so the readback buffers are always full size.
					Data.bPerformBorderSmear = false;
					Data.bPerformShrinking = false;

					Request.MaterialDataIndex = Render.MaterialData.Num() - 1;
				}

				FMaterialData& Data = Render.MaterialData[Request.MaterialDataIndex];
				Data.PropertySizes.Add(Property, RenderSize);
				// Emissive must use HDR even for an SDR destination so it bypasses the engine's
				// emissive normalization. Other properties use HDR only when the output needs fp16.
				Data.PerPropertyOutputMode.Add(Property,
					Property == MP_EmissiveColor || bHighPrecision
						? EMaterialBakeOutputMode::HDR
						: EMaterialBakeOutputMode::SDR);

				const int64 PixelCount = static_cast<int64>(RenderSize.X) * RenderSize.Y;
				const bool bHasFloatReadback = bHighPrecision || Property == MP_EmissiveColor;
				Render.ReadbackBytes += PixelCount * (bHasFloatReadback ? sizeof(FFloat16Color) : sizeof(FColor));
			}
		}

		return Render;
	}

	/** Render a batch of entries in one engine bake, so their work overlaps, then pack and create their outputs. */
	static void RenderBatch(TConstArrayView<FEntryRender*> Batch, FBakeContext& Context)
	{
		TArray<FMaterialData*> MaterialSettings;
		TArray<int32> FirstMaterialDataIndex;
		for (FEntryRender* Render : Batch)
		{
			FirstMaterialDataIndex.Add(MaterialSettings.Num());
			for (FMaterialData& Data : Render->MaterialData)
			{
				MaterialSettings.Add(&Data);
			}
		}

		// A null MeshDescription renders the standard UV-space quad.
		TArray<FMeshData> Meshes;
		Meshes.SetNum(MaterialSettings.Num());
		TArray<FMeshData*> MeshSettings;
		for (FMeshData& Mesh : Meshes)
		{
			MeshSettings.Add(&Mesh);
		}

		TArray<FBakeOutput> BakeOutputs;
		Context.BakingModule.BakeMaterials(MaterialSettings, MeshSettings, BakeOutputs);

#if WITH_DEV_AUTOMATION_TESTS
		++GNumRenderBatchesForTests;
#endif

		for (int32 BatchIndex = 0; BatchIndex < Batch.Num(); ++BatchIndex)
		{
			FEntryRender& Render = *Batch[BatchIndex];
			const FMaterialBakeEntry& Entry = Context.Entries[Render.EntryIndex];

			for (const FMaterialBakeOutput& Output : Entry.Outputs)
			{
				const FIntPoint RenderSize = GetRenderSize(Output);
				const bool bHighPrecision = IsHighPrecisionOutput(Output);

				FRenderedProperty Rendered;
				const auto FindRendered = [&Render, RenderSize, bHighPrecision, &FirstMaterialDataIndex, BatchIndex, &BakeOutputs, &Rendered](EMaterialProperty Property) -> const FRenderedProperty*
				{
					const FRenderRequest* Request = Render.Requests.FindByPredicate([Property, RenderSize, bHighPrecision](const FRenderRequest& Candidate)
					{
						return Candidate.Matches(Property, RenderSize, bHighPrecision);
					});
					const int32 OutputIndex = Request != nullptr ? FirstMaterialDataIndex[BatchIndex] + Request->MaterialDataIndex : INDEX_NONE;
					if (!BakeOutputs.IsValidIndex(OutputIndex))
					{
						return nullptr;
					}

					const FBakeOutput& Baked = BakeOutputs[OutputIndex];
					Rendered.HDRData = Baked.HDRPropertyData.Find(Property);
					Rendered.LDRData = Baked.PropertyData.Find(Property);
					Rendered.Size = RenderSize;

					// Missing SDR encoding metadata falls back to the request's linear-data policy.
					const bool* bLinear = Baked.PropertyIsLinearColor.Find(Property);
					Rendered.bLinear = Rendered.HDRData != nullptr || bLinear == nullptr || *bLinear;
					return &Rendered;
				};

				FPackedOutput Packed;
				if (!PackOutput(Output, FindRendered, Packed, Context.Result))
				{
					Context.FailedEntries.Add(Render.EntryIndex);
					Context.bSuccess = false;
					continue;
				}

				UTexture2D* Texture = CreateOutputTexture(Output, Packed, Context.OutputPath, Context.Options);
				Context.BakedOutputs.Add(Output.Name, Texture);
				Context.Result.Textures.Add(Output.Name, Texture);
				UE_LOGFMT(LogMaterialBakeTool, Log, "Baked output '{Output}' ({SizeX}x{SizeY}, rendered at {RenderX}x{RenderY}).",
					Output.Name, Output.Size.X, Output.Size.Y, RenderSize.X, RenderSize.Y);
			}

			// Nothing else needs the entry's temporary material instance.
			Render.Material.Reset();
		}
	}

	static int64 GetBatchMemoryBudget()
	{
		const int32 BudgetMB = CVarBatchMemoryBudgetMB.GetValueOnGameThread();
		if (BudgetMB > 0)
		{
			return static_cast<int64>(BudgetMB) * 1024 * 1024;
		}

		constexpr int64 MinimumBudget = 256ll * 1024 * 1024;
		return FMath::Max<int64>(static_cast<int64>(FPlatformMemory::GetStats().AvailablePhysical / 2), MinimumBudget);
	}

	static void AddResidencyError(int32 EntryIndex, const FResidencyProblem& Problem, FBakeContext& Context)
	{
		const FMaterialBakeEntry& Entry = Context.Entries[EntryIndex];
		AddError(Context.Result, FString::Printf(
			TEXT("Entry '%s' was not baked, because source texture '%s' isn't at full resolution: %s. Baking it would give a blurry result."),
			*Entry.Name.ToString(), *Problem.TexturePath, *Problem.Reason));
		Context.FailedEntries.Add(EntryIndex);
		Context.bSuccess = false;
	}

	/**
	 * Bake entries that don't depend on each other.
	 *
	 * As many as fit in the memory budget render together. If their source textures can't all stream
	 * in fully at once, the batch is split and retried, down to a single entry, before failing.
	 */
	static void BakeLevel(TConstArrayView<int32> EntryIndices, FBakeContext& Context)
	{
		TArray<FEntryRender> Renders;
		Renders.Reserve(EntryIndices.Num());
		for (const int32 EntryIndex : EntryIndices)
		{
			const FMaterialBakeEntry& Entry = Context.Entries[EntryIndex];
			UMaterialInterface* Material = BuildProxyMaterial(Entry, Entry.ParameterOverrides, Context.BakedOutputs, Context.Result);
			if (Material == nullptr)
			{
				AddError(Context.Result, FString::Printf(TEXT("Entry '%s' was not baked because its overrides couldn't be applied."), *Entry.Name.ToString()));
				Context.FailedEntries.Add(EntryIndex);
				Context.bSuccess = false;
				continue;
			}

			Renders.Add(PlanEntryRender(EntryIndex, Entry, Material));
		}

		// Static switch overrides started shader compiles for their permutations; wait for all of them at
		// once rather than one entry at a time, so they compile in parallel.
		FAssetCompilingManager::Get().FinishAllCompilation();

		// The textures can only be known once the permutation is compiled, as static switches change them.
		TArray<int32> Ready;
		for (int32 RenderIndex = 0; RenderIndex < Renders.Num(); ++RenderIndex)
		{
			FEntryRender& Render = Renders[RenderIndex];
			const FMaterialBakeEntry& Entry = Context.Entries[Render.EntryIndex];
			FString ShaderFailure;
			if (HasMaterialCompilationErrors(*Render.Material, ShaderFailure))
			{
				AddError(Context.Result, FString::Printf(TEXT("Entry '%s' was not baked because material '%s' has compilation errors: %s"),
					*Entry.Name.ToString(), *Render.Material->GetPathName(), *ShaderFailure));
				Context.FailedEntries.Add(Render.EntryIndex);
				Context.bSuccess = false;
				continue;
			}

			Render.SourceTextures = GetBakeSourceTextures(*Render.Material);

			bool bHasVirtualTexture = false;
			for (const UTexture* Texture : Render.SourceTextures)
			{
				if (IsVirtualTextureSource(*Texture))
				{
					AddError(Context.Result, GetVirtualTextureSourceError(*Texture, FText::FromName(Entry.Name)).ToString());
					bHasVirtualTexture = true;
				}
			}

			if (bHasVirtualTexture)
			{
				Context.FailedEntries.Add(Render.EntryIndex);
				Context.bSuccess = false;
				continue;
			}

			for (const UTexture* Texture : Render.SourceTextures)
			{
				bool bAlreadyChecked = false;
				Context.CheckedCookedTextures.Add(Texture, &bAlreadyChecked);
				if (bAlreadyChecked)
				{
					continue;
				}

				const FString Loss = GetCookedResolutionLoss(*Texture);
				if (!Loss.IsEmpty())
				{
					AddWarning(Context.Result, FString::Printf(
						TEXT("Source texture '%s' isn't at full resolution: %s. The missing mips can't be restored, so entries that use it are baked from the reduced data and may look blurry."),
						*Texture->GetPathName(), *Loss));
				}
			}
			Ready.Add(RenderIndex);
		}

		// Split up front by the memory the readback needs; residency checks may split further.
		const int64 Budget = GetBatchMemoryBudget();
		TArray<TArray<int32>> Pending;
		int64 PendingBytes = 0;
		for (const int32 RenderIndex : Ready)
		{
			if (Pending.Num() == 0 || (Pending.Last().Num() > 0 && PendingBytes + Renders[RenderIndex].ReadbackBytes > Budget))
			{
				Pending.AddDefaulted();
				PendingBytes = 0;
			}
			Pending.Last().Add(RenderIndex);
			PendingBytes += Renders[RenderIndex].ReadbackBytes;
		}

		const double StreamingTimeout = CVarStreamingTimeoutSeconds.GetValueOnGameThread();
		while (Pending.Num() > 0)
		{
			const TArray<int32> Batch = Pending[0];
			Pending.RemoveAt(0);

			TArray<UTexture*> Textures;
			for (const int32 RenderIndex : Batch)
			{
				for (UTexture* Texture : Renders[RenderIndex].SourceTextures)
				{
					Textures.AddUnique(Texture);
				}
			}

			FScopedFullResidency Residency(Textures);
			const TArray<FResidencyProblem> Problems = Residency.WaitAndVerify(StreamingTimeout);
			if (Problems.Num() == 0)
			{
				TArray<FEntryRender*> BatchRenders;
				for (const int32 RenderIndex : Batch)
				{
					BatchRenders.Add(&Renders[RenderIndex]);
				}

				UE_LOGFMT(LogMaterialBakeTool, Log, "Rendering {Count} entries with {TextureCount} fully resident source textures.", Batch.Num(), Textures.Num());
				RenderBatch(BatchRenders, Context);
				continue;
			}

			// Problems that retrying can't fix fail the entries that use those textures.
			TArray<const FResidencyProblem*> FatalProblems;
			for (const FResidencyProblem& Problem : Problems)
			{
				if (!Problem.bRetryable)
				{
					FatalProblems.Add(&Problem);
				}
			}

			TArray<int32> Remaining;
			for (const int32 RenderIndex : Batch)
			{
				const FEntryRender& Render = Renders[RenderIndex];
				bool bFailed = false;
				for (const FResidencyProblem* Problem : FatalProblems)
				{
					if (Render.SourceTextures.Contains(Textures[Problem->TextureIndex]))
					{
						AddResidencyError(Render.EntryIndex, *Problem, Context);
						bFailed = true;
					}
				}

				if (!bFailed)
				{
					Remaining.Add(RenderIndex);
				}
			}

			if (Remaining.Num() == 0)
			{
				continue;
			}

			if (FatalProblems.Num() > 0)
			{
				// The rest may stream in fine without the failed entries' textures.
				Pending.Insert(Remaining, 0);
				continue;
			}

			if (Remaining.Num() > 1)
			{
				const int32 Half = Remaining.Num() / 2;
				UE_LOGFMT(LogMaterialBakeTool, Log, "Source textures for {Count} entries didn't all stream in fully; baking them in two smaller batches.", Remaining.Num());
				Pending.Insert(TArray<int32>(Remaining.GetData() + Half, Remaining.Num() - Half), 0);
				Pending.Insert(TArray<int32>(Remaining.GetData(), Half), 0);
				continue;
			}

			for (const FResidencyProblem& Problem : Problems)
			{
				FResidencyProblem Advice = Problem;
				Advice.Reason += TEXT(". Close other applications or raise r.Streaming.PoolSize, then bake again");
				AddResidencyError(Renders[Remaining[0]].EntryIndex, Advice, Context);
			}
		}
	}

	/**
	 * Group entries into render levels so each source material uses outputs from earlier levels.
	 *
	 * Target material instances are created after all levels, so their dependencies do not affect grouping.
	 */
	static TArray<TArray<int32>> GetBakeLevels(const TArray<FMaterialBakeEntry>& Entries, TConstArrayView<int32> BakeOrder)
	{
		TMap<FName, int32> OutputToEntry;
		for (int32 EntryIndex = 0; EntryIndex < Entries.Num(); ++EntryIndex)
		{
			for (const FMaterialBakeOutput& Output : Entries[EntryIndex].Outputs)
			{
				OutputToEntry.Add(Output.Name, EntryIndex);
			}
		}

		TArray<int32> EntryLevels;
		EntryLevels.Init(0, Entries.Num());
		TArray<TArray<int32>> Levels;
		for (const int32 EntryIndex : BakeOrder)
		{
			int32 Level = 0;
			for (const FMaterialBakeParameterOverride& Override : Entries[EntryIndex].ParameterOverrides)
			{
				if (Override.Type == EMaterialBakeParameterType::Texture && Override.TextureSource == EMaterialBakeTextureSource::BakeOutput)
				{
					if (const int32* Producer = OutputToEntry.Find(Override.BakeOutputName))
					{
						Level = FMath::Max(Level, EntryLevels[*Producer] + 1);
					}
				}
			}

			EntryLevels[EntryIndex] = Level;
			if (Levels.Num() <= Level)
			{
				Levels.SetNum(Level + 1);
			}
			Levels[Level].Add(EntryIndex);
		}
		return Levels;
	}
}

bool UE::MaterialBakeTool::GetRequiredEntryNames(const UMaterialBakeAsset& Asset, TConstArrayView<FName> EntryNames, TArray<FName>& OutRequiredEntryNames, TArray<FString>& OutErrors)
{
	using namespace UE::MaterialBakeTool::Private;

	OutRequiredEntryNames.Reset();
	OutErrors.Reset();
	TArray<int32> Indices;
	const FValidationResult Selection = SelectBakeEntries(Asset.Entries, Asset.ParameterOverrides, EntryNames, Indices);
	for (const FValidationMessage& Message : Selection.Messages)
	{
		if (Message.bIsError)
		{
			OutErrors.Add(Message.Text.ToString());
		}
	}
	if (!OutErrors.IsEmpty())
	{
		return false;
	}
	for (const int32 EntryIndex : Indices)
	{
		OutRequiredEntryNames.Add(Asset.Entries[EntryIndex].Name);
	}
	return true;
}

bool UE::MaterialBakeTool::BakeAsset(UMaterialBakeAsset* Asset)
{
	if (Asset == nullptr)
	{
		UE_LOGFMT(LogMaterialBakeTool, Error, "BakeAsset called with a null asset.");
		return false;
	}

	return BakeAsset(*Asset, FMaterialBakeOptions()).bSuccess;
}

FMaterialBakeResult UE::MaterialBakeTool::BakeAsset(const UMaterialBakeAsset& Asset, const FMaterialBakeOptions& Options)
{
	using namespace UE::MaterialBakeTool::Private;

	FMaterialBakeResult Result;

	if (Asset.Entries.Num() == 0)
	{
		AddWarning(Result, FString::Printf(TEXT("%s: there are no entries to bake."), *Asset.GetName()));
		return Result;
	}

	const FString OutputPath = GetOutputPath(Asset);

	// Validate before creating outputs so invalid inputs cannot produce misleading results. Any
	// preflight validation error aborts the whole bake.
	TArray<FMaterialBakeEntry> Entries;
	const FValidationResult Validation = PrepareBake(Asset, Options, Entries);
	for (const FValidationMessage& Message : Validation.Messages)
	{
		FString Text = FString::Printf(TEXT("%s: %s"), *Asset.GetName(), *Message.Text.ToString());
		if (Message.bIsError)
		{
			AddError(Result, MoveTemp(Text));
		}
		else
		{
			AddWarning(Result, MoveTemp(Text));
		}
	}

	if (Validation.HasErrors())
	{
		UE_LOGFMT(LogMaterialBakeTool, Log, "Bake of '{Asset}' failed validation; nothing was baked.", Asset.GetName());
		return Result;
	}

	IMaterialBakingModule& BakingModule = FModuleManager::LoadModuleChecked<IMaterialBakingModule>("MaterialBaking");
	FBakeContext Context{ Entries, OutputPath, Options, Result, BakingModule };

	for (const TArray<int32>& Level : GetBakeLevels(Entries, Validation.BakeOrder))
	{
		BakeLevel(Level, Context);
	}

	// Target materials can use the outputs of any entry, so they're created once everything is baked.
	for (int32 EntryIndex = 0; EntryIndex < Entries.Num(); ++EntryIndex)
	{
		const FMaterialBakeEntry& Entry = Entries[EntryIndex];
		if (Entry.TargetMaterial.Parent == nullptr || Context.FailedEntries.Contains(EntryIndex))
		{
			continue;
		}

		UMaterialInstanceConstant* Instance = CreateTargetMaterial(Entry, Context.BakedOutputs, OutputPath, Options, Result);
		if (Instance != nullptr)
		{
			Result.Materials.Add(Entry.TargetMaterial.Name, Instance);
		}
		else
		{
			Context.bSuccess = false;
		}
	}

	// The engine keeps its render targets and material proxies for the next bake; free them now.
	BakingModule.ReleaseResources();

	UE_LOGFMT(LogMaterialBakeTool, Log, "Bake of '{Asset}' complete ({Count} outputs, {MaterialCount} materials).",
		Asset.GetName(), Context.BakedOutputs.Num(), Result.Materials.Num());
	Result.bSuccess = Context.bSuccess && Result.Errors.Num() == 0;
	return Result;
}
