// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LandscapeEditorSubsystem.h"

#include "Algo/Find.h"
#include "Editor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "IAssetTools.h"
#include "Landscape.h"
#include "LandscapeConfigHelper.h"
#include "LandscapeEdit.h"
#include "LandscapeEditLayer.h"
#include "LandscapeEditorModule.h"
#include "LandscapeEditorObject.h"
#include "LandscapeEditorPrivate.h"
#include "LandscapeEditTypes.h"
#include "LandscapeFileFormatInterface.h"
#include "LandscapeImageFileCache.h"
#include "LandscapeImportHelper.h"
#include "LandscapeInfo.h"
#include "LandscapeLayerInfoObject.h"
#include "LandscapeProxy.h"
#include "LandscapeSettings.h"
#include "LandscapeSubsystem.h"
#include "LandscapeTiledImage.h"
#include "LandscapeUtils.h"
#include "LandscapeScriptUtils.h"
#include "Logging/LogMacros.h"
#include "Materials/MaterialInterface.h"
#include "Math/Interval.h"
#include "Misc/App.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "ObjectTools.h"
#include "ScopedTransaction.h"
#include "UObject/Package.h"
#include "UObject/Stack.h"
#include "UObject/UObjectGlobals.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(LandscapeEditorSubsystem)

#define LOCTEXT_NAMESPACE "LandscapeEditorSubsystem"

namespace UE::Landscape::EditorSubsystem::Private
{
	/** Returns the editor world, never null, or the error when there is none. */
	TValueOrScriptError<UWorld*> FindEditorWorld()
	{
		UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		if (World == nullptr)
		{
			return FScriptError(TEXT("there is no editor world."));
		}
		return MakeValue(World);
	}

	/** Returns the landscape subsystem of the editor world, never null, or the error when there is none. */
	TValueOrScriptError<ULandscapeSubsystem*> FindLandscapeSubsystem()
	{
		const TValueOrScriptError<UWorld*> World = FindEditorWorld();
		if (World.HasError())
		{
			return World;
		}

		ULandscapeSubsystem* LandscapeSubsystem = World.GetValue()->GetSubsystem<ULandscapeSubsystem>();
		if (LandscapeSubsystem == nullptr)
		{
			return FScriptError(TEXT("there is no landscape subsystem."));
		}

		return MakeValue(LandscapeSubsystem);
	}

	/** Returns the error when the landscape file formats, which report nothing themselves, left no file behind. */
	FSuccessOrScriptError ValidateFileWasWritten(const FString& FilePath)
	{
		if (IFileManager::Get().FileSize(*FilePath) <= 0)
		{
			return FScriptError(FString::Printf(TEXT("'%s' could not be written."), *FilePath));
		}
		return MakeValue();
	}

	/**
	 * Deletes the file an earlier export left at FilePath, which would otherwise pass for the result of a failed write.
	 * Returns the error when that file can't be deleted.
	 */
	FSuccessOrScriptError DeleteExistingExportFile(const FString& FilePath)
	{
		IFileManager& FileManager = IFileManager::Get();
		// Only Windows refuses to delete a read-only file: elsewhere the delete takes write access to the folder, not to the file.
		const bool bIsReadOnly = FileManager.IsReadOnly(*FilePath);
		if (bIsReadOnly || (!FileManager.Delete(*FilePath, /*RequireExists = */false, /*EvenReadOnly = */false, /*Quiet = */true) && FileManager.FileExists(*FilePath)))
		{
			return FScriptError(FString::Printf(TEXT("'%s' already exists and can't be replaced: it is read-only or in use."), *FilePath));
		}
		return MakeValue();
	}

	bool IsValidQuadsPerSection(int32 QuadsPerSection)
	{
		return Algo::Find(FLandscapeConfig::SubsectionSizeQuadsValues, QuadsPerSection) != nullptr;
	}

	bool IsValidSectionsPerComponent(int32 SectionsPerComponent)
	{
		return Algo::Find(FLandscapeConfig::NumSectionValues, SectionsPerComponent) != nullptr;
	}

	FString JoinValues(TArrayView<const int32> Values)
	{
		return FString::JoinBy(Values, TEXT(", "), [](int32 Value) { return FString::FromInt(Value); });
	}

	/** The New Landscape panel's size rule: whole components, at most MaxComponents per axis and at most 8192 vertices per axis. */
	constexpr int32 MaxLandscapeQuadsPerAxis = 8191;

	/** Returns the error unless the layout is one the New Landscape panel accepts, including the restrictive-mode resolution limits. */
	FSuccessOrScriptError ValidateConfiguration(FIntPoint ComponentCount, int32 SectionsPerComponent, int32 QuadsPerSection)
	{
		if (!IsValidQuadsPerSection(QuadsPerSection))
		{
			return FScriptError(FString::Printf(TEXT("quads per section %d is not valid. Use one of %s."), QuadsPerSection, *JoinValues(FLandscapeConfig::SubsectionSizeQuadsValues)));
		}

		if (!IsValidSectionsPerComponent(SectionsPerComponent))
		{
			return FScriptError(FString::Printf(TEXT("sections per component %d is not valid. Use one of %s."), SectionsPerComponent, *JoinValues(FLandscapeConfig::NumSectionValues)));
		}

		const int32 QuadsPerComponent = SectionsPerComponent * QuadsPerSection;
		const int32 MaxComponents = FMath::Min(UE::Landscape::Editor::Private::GetMaxSizeInComponents(), MaxLandscapeQuadsPerAxis / QuadsPerComponent);
		if (ComponentCount.X < 1 || ComponentCount.Y < 1 || ComponentCount.X > MaxComponents || ComponentCount.Y > MaxComponents)
		{
			return FScriptError(FString::Printf(TEXT("component count %dx%d is out of range. With %d quads per component, use 1 to %d per axis."),
				ComponentCount.X, ComponentCount.Y, QuadsPerComponent, MaxComponents));
		}

		const ULandscapeSettings* Settings = GetDefault<ULandscapeSettings>();
		if (Settings->IsLandscapeResolutionRestricted())
		{
			const FIntPoint Resolution(ComponentCount.X * QuadsPerComponent + 1, ComponentCount.Y * QuadsPerComponent + 1);
			if (Resolution.X > Settings->GetSideResolutionLimit() || Resolution.Y > Settings->GetSideResolutionLimit()
				|| Resolution.X * Resolution.Y > Settings->GetTotalResolutionLimit())
			{
				return FScriptError(FString::Printf(TEXT("resolution %dx%d exceeds this project's landscape limit of %d vertices per axis and %d in total."),
					Resolution.X, Resolution.Y, Settings->GetSideResolutionLimit(), Settings->GetTotalResolutionLimit()));
			}
		}

		return MakeValue();
	}

	/** Returns the error unless FilePath is an absolute path with an extension a registered landscape file format handles. */
	FSuccessOrScriptError ValidateFileHasSupportedFormat(const FString& FilePath, bool bHeightmap)
	{
		if (FilePath.IsEmpty())
		{
			return FScriptError::ForArg(TEXTVIEW("InFilePath"), TEXT("the file path is empty."));
		}

		// A relative path resolves against the editor's working directory, Engine/Binaries/<Platform>.
		if (FPaths::IsRelative(FilePath))
		{
			return FScriptError::ForArg(TEXTVIEW("InFilePath"), FString::Printf(TEXT("'%s' is a relative path. Pass an absolute path."), *FilePath));
		}

		const ILandscapeEditorModule& LandscapeEditorModule = FModuleManager::GetModuleChecked<ILandscapeEditorModule>("LandscapeEditor");
		const FString Extension = FPaths::GetExtension(FilePath, /*bIncludeDot = */true);
		const bool bHasFormat = bHeightmap
			? LandscapeEditorModule.GetHeightmapFormatByExtension(*Extension) != nullptr
			: LandscapeEditorModule.GetWeightmapFormatByExtension(*Extension) != nullptr;
		if (!bHasFormat)
		{
			return FScriptError::ForArg(TEXTVIEW("InFilePath"), FString::Printf(TEXT("'%s' has no %s file format for extension '%s'. Use %s."),
				*FilePath, bHeightmap ? TEXT("heightmap") : TEXT("weightmap"), *Extension, bHeightmap ? TEXT(".png, .r16 or .raw") : TEXT(".png, .r8 or .raw")));
		}
		return MakeValue();
	}

	/** Creates the folder of FilePath if needed. Returns the error unless FilePath can be exported to: a known format, in a folder that exists or could be created. */
	FSuccessOrScriptError PrepareExportFile(const FString& FilePath, bool bHeightmap)
	{
		if (FSuccessOrScriptError HasFormat = ValidateFileHasSupportedFormat(FilePath, bHeightmap); HasFormat.HasError())
		{
			return HasFormat;
		}

		if (!IFileManager::Get().MakeDirectory(*FPaths::GetPath(FilePath), /*Tree = */true))
		{
			return FScriptError(FString::Printf(TEXT("the folder of '%s' can't be created."), *FilePath));
		}
		return MakeValue();
	}

	/** Returns the error unless FilePath can be imported: a known format and, for a plain name rather than a <x>/<y> tile pattern, an existing file. */
	FSuccessOrScriptError ValidateImportFile(const FString& FilePath, bool bHeightmap)
	{
		if (FSuccessOrScriptError HasFormat = ValidateFileHasSupportedFormat(FilePath, bHeightmap); HasFormat.HasError())
		{
			return HasFormat;
		}

		if (!FilePath.Contains(TEXT("<")) && !IFileManager::Get().FileExists(*FilePath))
		{
			return FScriptError::ForArg(TEXTVIEW("InFilePath"), FString::Printf(TEXT("'%s' does not exist."), *FilePath));
		}
		return MakeValue();
	}

	/** Loads a file or tile set at the size of Region, resampling when allowed. Returns its data, one value per vertex of Region, or the error. */
	template <typename T>
	TValueOrScriptError<TArray<T>> LoadImportFile(const FString& FilePath, const FIntRect& Region, bool bResample, bool bFlipY, bool bIgnoreWarnings)
	{
		// The image cache drops a rewritten file only when the directory watcher ticks, so a script that exports, imports and exports
		// again to one path within a frame would import the first file. The Import/Export tool clears it after a region import too.
		FModuleManager::GetModuleChecked<ILandscapeEditorModule>("LandscapeEditor").GetImageFileCache().Clear();

		FLandscapeTiledImage TiledImage;
		const FLandscapeFileInfo FileInfo = TiledImage.Load<T>(*FilePath);
		if (FileInfo.ResultCode == ELandscapeImportResult::Error)
		{
			const TCHAR* TileSetHint = FilePath.Contains(TEXT("<"))
				? TEXT(" (a tile set is named with <x> and <y> in place of the tile numbers, e.g. tiles_x<x>_y<y>.png)")
				: TEXT("");
			return FScriptError(FString::Printf(TEXT("'%s' could not be read: %s%s"), *FilePath, *FileInfo.ErrorMessage.ToString(), TileSetHint));
		}
		if (FileInfo.ResultCode == ELandscapeImportResult::Warning)
		{
			// E.g. an 8-bit heightmap or a colour image, which the format converts. The Import/Export tool shows the warning before the
			// user imports; a script that passed the wrong file would have its data overwritten without knowing.
			if (!bIgnoreWarnings)
			{
				return FScriptError(FString::Printf(TEXT("'%s' was not imported: %s Set bInIgnoreWarnings to import it anyway."), *FilePath, *FileInfo.ErrorMessage.ToString()));
			}
			UE_LOGF(LogLandscapeTools, Warning, "LandscapeEditorSubsystem: '%ls' %ls", *FilePath, *FileInfo.ErrorMessage.ToString());
		}

		const FIntPoint FileResolution = TiledImage.GetResolution();
		const FIntPoint Resolution(Region.Width() + 1, Region.Height() + 1);
		if (FileResolution != Resolution && !bResample)
		{
			return FScriptError(FString::Printf(TEXT("'%s' is %dx%d but InRegion %s is %dx%d vertices. Set bInResample to resample it to fit."),
				*FilePath, FileResolution.X, FileResolution.Y, *Region.ToString(), Resolution.X, Resolution.Y));
		}

		TArray<T> FileData;
		TiledImage.Read<T>(FileData, bFlipY);
		if (FileResolution == Resolution)
		{
			return MakeValue(MoveTemp(FileData));
		}

		TArray<T> ResampledData;
		FLandscapeImportHelper::TransformImportData<T>(FileData, ResampledData, FLandscapeImportResolution(FileResolution.X, FileResolution.Y),
			FLandscapeImportResolution(Resolution.X, Resolution.Y), ELandscapeImportTransformType::Resample);
		return MakeValue(MoveTemp(ResampledData));
	}

	/** Writes stored heights over Region to the edit layer. Same sequence as the Import/Export tool: the scope's callback requests the merge once the accessor has flushed. */
	void WriteStoredHeights(ALandscape* Landscape, ULandscapeInfo* LandscapeInfo, const FGuid& EditLayerGuid, const FIntRect& Region, const TArray<uint16>& StoredHeights)
	{
		const FScopedSetLandscapeEditingLayer Scope(Landscape, EditLayerGuid, [Landscape] { Landscape->RequestLayersContentUpdate(ELandscapeLayerUpdateMode::Update_Heightmap_All); });
		FHeightmapAccessor<false> HeightmapAccessor(LandscapeInfo);
		HeightmapAccessor.SetData(Region.Min.X, Region.Min.Y, Region.Max.X, Region.Max.Y, StoredHeights.GetData());
	}

	/** Writes stored weights of one target layer over Region to the edit layer; the other target layers keep their stored weights. */
	void WriteStoredWeights(ALandscape* Landscape, ULandscapeInfo* LandscapeInfo, const FGuid& EditLayerGuid, ULandscapeLayerInfoObject* LayerInfo, const FIntRect& Region,
		const TArray<uint8>& StoredWeights)
	{
		const FScopedSetLandscapeEditingLayer Scope(Landscape, EditLayerGuid, [Landscape] { Landscape->RequestLayersContentUpdate(ELandscapeLayerUpdateMode::Update_Weightmap_All); });
		TAlphamapAccessor<false> AlphamapAccessor(LandscapeInfo, LayerInfo);
		AlphamapAccessor.SetData(Region.Min.X, Region.Min.Y, Region.Max.X, Region.Max.Y, StoredWeights.GetData(), ELandscapeLayerPaintingRestriction::None);
	}

	/** Exports the stored heights of the edit layer EditLayerGuid over Region. Returns the error for a file that can't be replaced or was not written. */
	FSuccessOrScriptError ExportStoredHeights(ALandscape* Landscape, ULandscapeInfo* LandscapeInfo, const FGuid& EditLayerGuid, const FIntRect& Region, const FString& FilePath)
	{
		if (FSuccessOrScriptError Deleted = DeleteExistingExportFile(FilePath); Deleted.HasError())
		{
			return Deleted;
		}

		// ULandscapeInfo::ExportHeightmap reads the landscape's editing layer.
		const FScopedSetLandscapeEditingLayer Scope(Landscape, EditLayerGuid);
		LandscapeInfo->ExportHeightmap(FilePath, Region);
		return ValidateFileWasWritten(FilePath);
	}

	/** Exports the stored weights of one target layer on the edit layer EditLayerGuid over Region. Returns the error for a file that can't be replaced or was not written. */
	FSuccessOrScriptError ExportStoredWeights(ALandscape* Landscape, ULandscapeInfo* LandscapeInfo, const FGuid& EditLayerGuid, ULandscapeLayerInfoObject* LayerInfo, const FIntRect& Region,
		const FString& FilePath)
	{
		if (FSuccessOrScriptError Deleted = DeleteExistingExportFile(FilePath); Deleted.HasError())
		{
			return Deleted;
		}

		const FScopedSetLandscapeEditingLayer Scope(Landscape, EditLayerGuid);
		LandscapeInfo->ExportLayer(LayerInfo, FilePath, Region);
		return ValidateFileWasWritten(FilePath);
	}
}

TArray<ALandscape*> ULandscapeEditorSubsystem::GetLandscapes() const
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	TArray<ALandscape*> Landscapes;

	const TValueOrScriptError<ULandscapeSubsystem*> LandscapeSubsystem = FindLandscapeSubsystem();
	if (RaiseIfError(LandscapeSubsystem))
	{
		return Landscapes;
	}

	LandscapeSubsystem.GetValue()->ForEachLandscapeInfo([&Landscapes](ULandscapeInfo* LandscapeInfo)
	{
		if (ALandscape* Landscape = LandscapeInfo->LandscapeActor.Get())
		{
			Landscapes.Add(Landscape);
		}
		return true;
	});
	return Landscapes;
}

ALandscape* ULandscapeEditorSubsystem::CreateLandscape(
	FVector InLocation,
	FRotator InRotation,
	FVector InScale,
	FIntPoint InComponentCount,
	int32 InSectionsPerComponent,
	int32 InQuadsPerSection,
	UMaterialInterface* InMaterial,
	int32 InWorldPartitionGridSize)
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	const TValueOrScriptError<UWorld*> WorldResult = FindEditorWorld();
	if (RaiseIfError(WorldResult))
	{
		return nullptr;
	}

	UWorld* World = WorldResult.GetValue();
	const ULevel* CurrentLevel = World->GetCurrentLevel();
	if (CurrentLevel == nullptr || !CurrentLevel->bIsVisible)
	{
		RaiseScriptError(TEXT("the current level is not visible. Landscapes are created in the current level."));
		return nullptr;
	}

	const TValueOrScriptError<ULandscapeSubsystem*> LandscapeSubsystem = FindLandscapeSubsystem();
	if (RaiseIfError(LandscapeSubsystem))
	{
		return nullptr;
	}

	if (RaiseIfError(ValidateConfiguration(InComponentCount, InSectionsPerComponent, InQuadsPerSection)))
	{
		return nullptr;
	}

	if (FMath::IsNearlyZero(InScale.X) || FMath::IsNearlyZero(InScale.Y) || FMath::IsNearlyZero(InScale.Z))
	{
		RaiseScriptError(FString::Printf(TEXT("scale (%g, %g, %g) must be non-zero on every axis."), InScale.X, InScale.Y, InScale.Z));
		return nullptr;
	}

	if (LandscapeSubsystem.GetValue()->IsGridBased())
	{
		// Larger landscapes need landscape regions, which save the level and every proxy and can't be undone.
		const int32 RegionSize = static_cast<int32>(GetDefault<ULandscapeEditorObject>()->WorldPartitionRegionSize);
		if (InComponentCount.X > RegionSize || InComponentCount.Y > RegionSize)
		{
			RaiseScriptError(FString::Printf(TEXT("component count %dx%d exceeds %d per axis, the largest World Partition landscape that can be created without landscape regions."),
				InComponentCount.X, InComponentCount.Y, RegionSize));
			return nullptr;
		}

		if (InWorldPartitionGridSize < 1 || InWorldPartitionGridSize > 16)
		{
			RaiseScriptError(FString::Printf(TEXT("World Partition grid size %d is out of range. Use 1 to 16 components per streaming proxy."), InWorldPartitionGridSize));
			return nullptr;
		}
	}

	UMaterialInterface* Material = InMaterial;
	if (Material == nullptr)
	{
		Material = GetDefault<ULandscapeSettings>()->GetDefaultLandscapeMaterial().LoadSynchronous();
	}

	const int32 QuadsPerComponent = InSectionsPerComponent * InQuadsPerSection;
	const FIntPoint Resolution(InComponentCount.X * QuadsPerComponent + 1, InComponentCount.Y * QuadsPerComponent + 1);

	// One target layer per material layer, without layer info and without data, as the New Landscape panel creates them.
	TArray<FLandscapeImportLayerInfo> ImportLayers;
	if (Material != nullptr)
	{
		for (const FName LayerName : UE::Landscape::RetrieveTargetLayerNamesFromMaterial(Material, /*bIncludeVisibilityLayer = */false))
		{
			ImportLayers.AddDefaulted_GetRef().LayerName = LayerName;
		}
	}

	// An empty height array imports a flat landscape at mid height.
	TMap<FGuid, TArray<uint16>> HeightDataPerLayer;
	HeightDataPerLayer.Add(FGuid());
	TMap<FGuid, TArray<FLandscapeImportLayerInfo>> MaterialLayerDataPerLayer;
	MaterialLayerDataPerLayer.Add(FGuid(), ImportLayers);

	const FScopedTransaction Transaction(LOCTEXT("CreateLandscape", "Create Landscape"));

	// InLocation is the centre; the actor sits at the min corner, as in the New Landscape panel.
	const FVector Offset = FTransform(InRotation, FVector::ZeroVector, InScale).TransformVector(
		FVector(-InComponentCount.X * QuadsPerComponent / 2.0, -InComponentCount.Y * QuadsPerComponent / 2.0, 0.0));
	ALandscape* Landscape = World->SpawnActor<ALandscape>(InLocation + Offset, InRotation);
	if (Landscape == nullptr)
	{
		RaiseScriptError(TEXT("the editor world refused to spawn a landscape actor."));
		return nullptr;
	}

	Landscape->LandscapeMaterial = Material;
	Landscape->SetActorRelativeScale3D(InScale);
	Landscape->StaticLightingLOD = FMath::DivideAndRoundUp(FMath::CeilLogTwo((Resolution.X * Resolution.Y) / (2048 * 2048) + 1), static_cast<uint32>(2));
	Landscape->Import(FGuid::NewGuid(), 0, 0, Resolution.X - 1, Resolution.Y - 1, InSectionsPerComponent, InQuadsPerSection, HeightDataPerLayer, TEXT(""),
		MaterialLayerDataPerLayer, ELandscapeImportAlphamapType::Additive, TArrayView<const FLandscapeLayer>());

	ULandscapeInfo* LandscapeInfo = Landscape->GetLandscapeInfo();
	check(LandscapeInfo);

	FActorLabelUtilities::SetActorLabelUnique(Landscape, ALandscape::StaticClass()->GetName());
	LandscapeInfo->UpdateLayerInfoMap(Landscape);
	for (const FLandscapeImportLayerInfo& ImportLayer : ImportLayers)
	{
		Landscape->AddTargetLayer(ImportLayer.LayerName, FLandscapeTargetLayerSettings());
	}

	LandscapeSubsystem.GetValue()->ChangeGridSize(LandscapeInfo, static_cast<uint32>(InWorldPartitionGridSize));
	return Landscape;
}

void ULandscapeEditorSubsystem::DeleteLandscape(ALandscape* InLandscape)
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	if (RaiseIfError(ValidateLandscapeArgIsEditable(InLandscape)))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeInfo*> LandscapeInfoResult = FindLandscapeInfo(*InLandscape);
	if (RaiseIfError(LandscapeInfoResult) || RaiseIfError(ValidateLandscapeIsFullyLoaded(*InLandscape, TEXT("deleting it"))))
	{
		return;
	}

	ULandscapeInfo* LandscapeInfo = LandscapeInfoResult.GetValue();

	TArray<ALandscapeProxy*> StreamingProxies;
	LandscapeInfo->ForEachLandscapeProxy([InLandscape, &StreamingProxies](ALandscapeProxy* LandscapeProxy)
	{
		if (LandscapeProxy != InLandscape)
		{
			StreamingProxies.Add(LandscapeProxy);
		}
		return true;
	});

	UWorld* World = InLandscape->GetWorld();
	const FScopedTransaction Transaction(LOCTEXT("DeleteLandscape", "Delete Landscape"));
	for (ALandscapeProxy* StreamingProxy : StreamingProxies)
	{
		World->EditorDestroyActor(StreamingProxy, /*bShouldModifyLevel = */true);
	}
	World->EditorDestroyActor(InLandscape, /*bShouldModifyLevel = */true);
}

TArray<FName> ULandscapeEditorSubsystem::RetrieveTargetLayerNamesFromMaterial(UMaterialInterface* InMaterial)
{
	if (InMaterial == nullptr)
	{
		UE::Landscape::RaiseScriptError(TEXT("material is None."));
		return TArray<FName>();
	}
	return UE::Landscape::RetrieveTargetLayerNamesFromMaterial(InMaterial, /*bIncludeVisibilityLayer = */false);
}

ULandscapeLayerInfoObject* ULandscapeEditorSubsystem::CreateTargetLayerInfo(FName InPaintLayerName, const FString& InFolderPath)
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	if (InPaintLayerName.IsNone())
	{
		RaiseScriptError(TEXT("the target layer name must not be None."));
		return nullptr;
	}

	FString Folder = InFolderPath;
	if (Folder.IsEmpty())
	{
		const TValueOrScriptError<UWorld*> World = FindEditorWorld();
		if (RaiseIfError(World))
		{
			return nullptr;
		}
		Folder = UE::Landscape::GetSharedAssetsPath(World.GetValue()->GetCurrentLevel());
	}
	Folder.RemoveFromEnd(TEXT("/"));

	const FString AssetName = ObjectTools::SanitizeInvalidChars(InPaintLayerName.ToString(), INVALID_LONGPACKAGE_CHARACTERS) + TEXT("_LayerInfo");
	const FString PackageName = Folder / AssetName;
	if (!FPackageName::IsValidLongPackageName(PackageName))
	{
		RaiseScriptError(FString::Printf(TEXT("'%s' is not a valid content folder. Use a mounted path such as '/Game/Landscape'."), *Folder));
		return nullptr;
	}

	if (!IAssetTools::Get().AllPassWritableFolderFilter({ Folder }))
	{
		RaiseScriptError(FString::Printf(TEXT("folder '%s' is not writable in this project."), *Folder));
		return nullptr;
	}

	if (FPackageName::DoesPackageExist(PackageName) || FindPackage(nullptr, *PackageName) != nullptr)
	{
		RaiseScriptError(FString::Printf(TEXT("asset '%s' already exists. Load it with EditorAssetLibrary.load_asset() or choose another folder."), *PackageName));
		return nullptr;
	}

	// Asset creation is deliberately not transactional: the engine avoids RF_Transactional on a new asset so undo can't mark it as garbage.
	ULandscapeLayerInfoObject* LayerInfo = UE::Landscape::CreateTargetLayerInfo(InPaintLayerName, Folder, AssetName);
	if (LayerInfo == nullptr)
	{
		RaiseScriptError(FString::Printf(TEXT("the layer info asset '%s' could not be created."), *PackageName));
	}
	return LayerInfo;
}

FString ULandscapeEditorSubsystem::GetTargetLayerInfoDefaultFolder() const
{
	const UE::Landscape::TValueOrScriptError<UWorld*> World = UE::Landscape::EditorSubsystem::Private::FindEditorWorld();
	if (RaiseIfError(World))
	{
		return FString();
	}

	FString Folder = UE::Landscape::GetSharedAssetsPath(World.GetValue()->GetCurrentLevel());
	Folder.RemoveFromEnd(TEXT("/"));
	return Folder;
}

void ULandscapeEditorSubsystem::ExportEditLayerHeightmap(ALandscape* InLandscape, FName InEditLayerName, const FIntRect& InRegion, const FString& InFilePath)
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	if (RaiseIfError(ValidateLandscapeArgIsEditable(InLandscape)))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeInfo*> LandscapeInfo = FindLandscapeInfo(*InLandscape);
	if (RaiseIfError(LandscapeInfo))
	{
		return;
	}

	const TValueOrScriptError<const ULandscapeEditLayerBase*> EditLayer = FindReadableEditLayer(*InLandscape, InEditLayerName);
	if (RaiseIfError(EditLayer))
	{
		return;
	}

	if (RaiseIfError(ValidateRegionArgIsLoaded(*InLandscape, InRegion))
		|| RaiseIfError(PrepareExportFile(InFilePath, /*bHeightmap = */true)))
	{
		return;
	}

	if (RaiseIfError(ExportStoredHeights(InLandscape, LandscapeInfo.GetValue(), EditLayer.GetValue()->GetGuid(), InRegion, InFilePath)))
	{
		return;
	}
}

void ULandscapeEditorSubsystem::ExportMergedHeightmap(ALandscape* InLandscape, const FIntRect& InRegion, const FString& InFilePath)
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	if (RaiseIfError(ValidateLandscapeArgIsEditable(InLandscape)))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeInfo*> LandscapeInfo = FindLandscapeInfo(*InLandscape);
	if (RaiseIfError(LandscapeInfo))
	{
		return;
	}

	if (RaiseIfError(ValidateRegionArgIsLoaded(*InLandscape, InRegion))
		|| RaiseIfError(PrepareExportFile(InFilePath, /*bHeightmap = */true))
		|| RaiseIfError(ValidateLandscapeMergedResultIsAvailable(*InLandscape)))
	{
		return;
	}

	// A script never lets the landscape tick between a write and a read, so the pending merge is run here.
	InLandscape->ForceUpdateLayersContent();

	// An invalid guid reads the merged result: a component falls back to its final textures for an edit layer it doesn't know.
	if (RaiseIfError(ExportStoredHeights(InLandscape, LandscapeInfo.GetValue(), FGuid(), InRegion, InFilePath)))
	{
		return;
	}
}

void ULandscapeEditorSubsystem::ExportEditLayerWeightmap(ALandscape* InLandscape, FName InEditLayerName, FName InTargetLayerName, const FIntRect& InRegion,
	const FString& InFilePath)
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	if (RaiseIfError(ValidateLandscapeArgIsEditable(InLandscape)))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeInfo*> LandscapeInfo = FindLandscapeInfo(*InLandscape);
	if (RaiseIfError(LandscapeInfo))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeLayerInfoObject*> LayerInfo = FindTargetLayerInfo(*InLandscape, InTargetLayerName);
	if (RaiseIfError(LayerInfo))
	{
		return;
	}

	const TValueOrScriptError<const ULandscapeEditLayerBase*> EditLayer = FindReadableEditLayer(*InLandscape, InEditLayerName);
	if (RaiseIfError(EditLayer))
	{
		return;
	}

	if (RaiseIfError(ValidateRegionArgIsLoaded(*InLandscape, InRegion))
		|| RaiseIfError(PrepareExportFile(InFilePath, /*bHeightmap = */false)))
	{
		return;
	}

	if (RaiseIfError(ExportStoredWeights(InLandscape, LandscapeInfo.GetValue(), EditLayer.GetValue()->GetGuid(), LayerInfo.GetValue(), InRegion, InFilePath)))
	{
		return;
	}
}

void ULandscapeEditorSubsystem::ExportMergedWeightmap(ALandscape* InLandscape, FName InTargetLayerName, const FIntRect& InRegion, const FString& InFilePath)
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	if (RaiseIfError(ValidateLandscapeArgIsEditable(InLandscape)))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeInfo*> LandscapeInfo = FindLandscapeInfo(*InLandscape);
	if (RaiseIfError(LandscapeInfo))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeLayerInfoObject*> LayerInfo = FindTargetLayerInfo(*InLandscape, InTargetLayerName);
	if (RaiseIfError(LayerInfo))
	{
		return;
	}

	if (RaiseIfError(ValidateRegionArgIsLoaded(*InLandscape, InRegion))
		|| RaiseIfError(PrepareExportFile(InFilePath, /*bHeightmap = */false))
		|| RaiseIfError(ValidateLandscapeMergedResultIsAvailable(*InLandscape)))
	{
		return;
	}

	// A script never lets the landscape tick between a write and a read, so the pending merge is run here.
	InLandscape->ForceUpdateLayersContent();

	if (RaiseIfError(ExportStoredWeights(InLandscape, LandscapeInfo.GetValue(), FGuid(), LayerInfo.GetValue(), InRegion, InFilePath)))
	{
		return;
	}
}

void ULandscapeEditorSubsystem::ImportHeightmap(ALandscape* InLandscape, FName InEditLayerName, const FIntRect& InRegion, const FString& InFilePath,
	bool bInResample, bool bInFlipY, bool bInIgnoreWarnings)
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	if (RaiseIfError(ValidateLandscapeArgIsEditable(InLandscape)))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeInfo*> LandscapeInfo = FindLandscapeInfo(*InLandscape);
	if (RaiseIfError(LandscapeInfo))
	{
		return;
	}

	const TValueOrScriptError<const ULandscapeEditLayerBase*> EditLayer = FindWritableEditLayer(*InLandscape, InEditLayerName);
	if (RaiseIfError(EditLayer) || RaiseIfError(EditLayer.GetValue()->ValidateNotLocked()))
	{
		return;
	}

	if (RaiseIfError(ValidateRegionArgIsLoaded(*InLandscape, InRegion))
		|| RaiseIfError(ValidateImportFile(InFilePath, /*bHeightmap = */true)))
	{
		return;
	}

	const TValueOrScriptError<TArray<uint16>> StoredHeights = LoadImportFile<uint16>(InFilePath, InRegion, bInResample, bInFlipY, bInIgnoreWarnings);
	if (RaiseIfError(StoredHeights))
	{
		return;
	}

	WriteStoredHeights(InLandscape, LandscapeInfo.GetValue(), EditLayer.GetValue()->GetGuid(), InRegion, StoredHeights.GetValue());
}

void ULandscapeEditorSubsystem::ImportWeightmap(ALandscape* InLandscape, FName InEditLayerName, FName InTargetLayerName, const FIntRect& InRegion, const FString& InFilePath,
	bool bInResample, bool bInFlipY, bool bInIgnoreWarnings)
{
	using namespace UE::Landscape;
	using namespace UE::Landscape::EditorSubsystem::Private;

	if (RaiseIfError(ValidateLandscapeArgIsEditable(InLandscape)))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeInfo*> LandscapeInfo = FindLandscapeInfo(*InLandscape);
	if (RaiseIfError(LandscapeInfo))
	{
		return;
	}

	const TValueOrScriptError<ULandscapeLayerInfoObject*> LayerInfo = FindTargetLayerInfo(*InLandscape, InTargetLayerName);
	if (RaiseIfError(LayerInfo))
	{
		return;
	}

	const TValueOrScriptError<const ULandscapeEditLayerBase*> EditLayer = FindWritableEditLayer(*InLandscape, InEditLayerName);
	if (RaiseIfError(EditLayer) || RaiseIfError(EditLayer.GetValue()->ValidateNotLocked()))
	{
		return;
	}

	if (RaiseIfError(ValidateRegionArgIsLoaded(*InLandscape, InRegion))
		|| RaiseIfError(ValidateImportFile(InFilePath, /*bHeightmap = */false)))
	{
		return;
	}

	const TValueOrScriptError<TArray<uint8>> StoredWeights = LoadImportFile<uint8>(InFilePath, InRegion, bInResample, bInFlipY, bInIgnoreWarnings);
	if (RaiseIfError(StoredWeights))
	{
		return;
	}

	WriteStoredWeights(InLandscape, LandscapeInfo.GetValue(), EditLayer.GetValue()->GetGuid(), LayerInfo.GetValue(), InRegion, StoredWeights.GetValue());
}

#undef LOCTEXT_NAMESPACE
