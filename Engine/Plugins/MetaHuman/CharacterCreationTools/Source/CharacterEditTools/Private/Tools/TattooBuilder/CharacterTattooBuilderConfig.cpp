// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/TattooBuilder/CharacterTattooBuilderConfig.h"

#include "Algo/Find.h"
#include "Containers/Set.h"

#if WITH_EDITOR
#include "Algo/Transform.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "CharacterEditToolsLog.h"
#include "Tools/TattooBuilder/ICharacterTattooBuilderEditorServices.h"
#include "Engine/Texture2D.h"
#include "Misc/DataValidation.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderSurfaceData.h"
#include "UObject/ObjectSaveContext.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(CharacterTattooBuilderConfig)

#define LOCTEXT_NAMESPACE "CharacterTattooBuilderConfig"

namespace UE::CharacterEditTools::Tattoo
{
	int32 GetResolutionPixels(ECharacterTattooBuilderResolution InResolution)
	{
		return 128 << static_cast<int32>(InResolution);
	}

	ECharacterTattooBuilderResolution MakeResolution(int32 InPixels)
	{
		// Resolutions are powers of two from 2^7 (128) to 2^13 (8192); round the request up to the next one.
		constexpr int32 MinExponent = 7;
		constexpr int32 MaxExponent = 13;

		const uint32 Pixels = static_cast<uint32>(FMath::Max(InPixels, 1));
		const int32 CeilExponent = static_cast<int32>(FMath::CeilLogTwo(Pixels));
		const int32 Exponent = FMath::Clamp(CeilExponent, MinExponent, MaxExponent);
		return static_cast<ECharacterTattooBuilderResolution>(Exponent - MinExponent);
	}
}

ECharacterTattooBuilderOutputFormat FCharacterTattooBuilderOutputSettings::GetOutputFormat(const FCharacterTattooBuilderSurfaceConfig& InSurface) const
{
	return bOverrideOutputFormat ? OutputFormat : InSurface.OutputFormat;
}

ECharacterTattooBuilderResolution FCharacterTattooBuilderOutputSettings::GetOutputTextureResolution(const FCharacterTattooBuilderSurfaceConfig& InSurface) const
{
	return bOverrideOutputTextureResolution ? OutputTextureResolution : InSurface.OutputTextureResolution;
}

#if WITH_EDITOR
TArray<FName> UCharacterTattooBuilderConfig::GetPresetTags() const
{
	TArray<FName> Names;
	Algo::Transform(Tags, Names, &FCharacterTattooBuilderTag::Name);
	return Names;
}
#endif

const FCharacterTattooBuilderSurfaceConfig* UCharacterTattooBuilderConfig::FindSurface(FName InSurface) const
{
	return Algo::FindBy(Surfaces, InSurface, &FCharacterTattooBuilderSurfaceConfig::Name);
}

const FCharacterTattooBuilderPreset* UCharacterTattooBuilderConfig::FindPreset(FName InPresetId) const
{
	return Algo::FindBy(Presets, InPresetId, &FCharacterTattooBuilderPreset::Name);
}

int32 UCharacterTattooBuilderConfig::GetGutterPixels(int32 InResolution) const
{
	return Quality.GutterPixels < 0 ? InResolution / 256 : Quality.GutterPixels;
}

#if WITH_EDITOR
namespace UE::CharacterEditTools::Tattoo::Private
{
	/**
	 * Whether a preset texture is virtual-textured, without loading it when it can be avoided: a loaded texture answers
	 * itself, an asset on disk answers through its asset-registry tag (VirtualTextureStreaming is AssetRegistrySearchable); only a texture
	 * the registry doesn't know (or without the tag) is loaded.
	 */
	bool IsPresetVirtualTextured(const TSoftObjectPtr<UTexture2D>& InTexture)
	{
		if (const UTexture2D* Loaded = InTexture.Get())
		{
			return Loaded->VirtualTextureStreaming;
		}
		constexpr bool bIncludeOnlyOnDiskAssets = true;
		const FAssetData Asset = IAssetRegistry::GetChecked().GetAssetByObjectPath(InTexture.ToSoftObjectPath(), bIncludeOnlyOnDiskAssets);
		FString Value;
		if (Asset.IsValid() && Asset.GetTagValue(GET_MEMBER_NAME_CHECKED(UTexture, VirtualTextureStreaming), Value))
		{
			return Value.ToBool();
		}
		const UTexture2D* Texture = InTexture.LoadSynchronous();
		return Texture && Texture->VirtualTextureStreaming;
	}
}

bool UCharacterTattooBuilderConfig::UpdateSurfaceData(bool bForce, FText& OutError)
{
	const ICharacterTattooBuilderEditorServices* Services = ICharacterTattooBuilderEditorServices::Get();
	if (!Services)
	{
		OutError = LOCTEXT("NoSurfaceDataBuilder", "The tattoo surface data builder is not available (CharacterEditToolsEditor is not loaded).");
		return false;
	}
	return Services->UpdateSurfaceData(this, bForce, OutError);
}

void UCharacterTattooBuilderConfig::PreSave(FObjectPreSaveContext SaveContext)
{
	Super::PreSave(SaveContext);

	// The cook saves what the editor built; building there would depend on the cooker's mesh builds.
	if (!SaveContext.IsCooking() && !SaveContext.IsProceduralSave() && ICharacterTattooBuilderEditorServices::Get())
	{
		FText Error;
		if (!UpdateSurfaceData(false, Error))
		{
			UE_LOGF(LogCharacterEditTools, Error, "%ls: surface data update failed: %ls", *GetPathName(), *Error.ToString());
		}
	}
}

EDataValidationResult UCharacterTattooBuilderConfig::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);
	auto AddError = [&Context, &Result](const FText& InError)
	{
		Context.AddError(InError);
		Result = EDataValidationResult::Invalid;
	};

	// Surfaces: layers store the name, so names must be set and unique.
	if (Surfaces.IsEmpty())
	{
		AddError(LOCTEXT("NoSurfaces", "The tattoo config has no surfaces; add at least one (Fort: Body, Face)."));
	}
	TSet<FName> SurfaceNames;
	for (int32 Index = 0; Index < Surfaces.Num(); ++Index)
	{
		const FCharacterTattooBuilderSurfaceConfig& Surface = Surfaces[Index];
		bool bDuplicate = false;
		SurfaceNames.Add(Surface.Name, &bDuplicate);
		if (Surface.Name.IsNone() || bDuplicate)
		{
			AddError(FText::Format(LOCTEXT("BadSurfaceName", "Surface {0} needs a unique name (got '{1}')."), FText::AsNumber(Index), FText::FromName(Surface.Name)));
		}
		if (Surface.MeshName.IsNone())
		{
			AddError(FText::Format(LOCTEXT("NoMeshName", "Surface '{0}' has no mesh name (the host mesh that renders it)."), FText::FromName(Surface.Name)));
		}
		if (Surface.UVMode == ECharacterTattooBuilderUVMode::Transfer)
		{
			if (Surface.SourceMeshByBody.IsEmpty() && Surface.SurfaceData.IsEmpty())
			{
				Context.AddWarning(FText::Format(LOCTEXT("TransferWithoutMeshes", "Transfer surface '{0}' has no source meshes; its layers will not render on any body."),
					FText::FromName(Surface.Name)));
			}
			else if (!Surface.SourceMeshByBody.IsEmpty() && (Surface.TransferReferenceMesh.IsNull() || !Surface.SourceMeshByBody.Contains(Surface.CanonicalBody)))
			{
				AddError(FText::Format(LOCTEXT("TransferSource", "Transfer surface '{0}' needs a transfer reference mesh and a canonical body among its source meshes."),
					FText::FromName(Surface.Name)));
			}
		}
		for (const TPair<FName, TSoftObjectPtr<USkeletalMesh>>& Pair : Surface.SourceMeshByBody)
		{
			if (!Surface.SurfaceData.FindRef(Pair.Key))
			{
				Context.AddWarning(FText::Format(LOCTEXT("SurfaceDataNotBuilt", "Surface '{0}' has no surface data for body '{1}'; save the config to build it."),
					FText::FromName(Surface.Name), FText::FromName(Pair.Key)));
			}
		}
		TSet<FName> GuideNames;
		for (int32 GuideIndex = 0; GuideIndex < Surface.GuideTextures.Num(); ++GuideIndex)
		{
			const FCharacterTattooBuilderGuideTexture& Guide = Surface.GuideTextures[GuideIndex];
			bool bDuplicateGuide = false;
			GuideNames.Add(Guide.Name, &bDuplicateGuide);
			if (Guide.Name.IsNone() || bDuplicateGuide)
			{
				AddError(FText::Format(LOCTEXT("BadGuideName", "Surface '{0}' guide texture {1} needs a unique name (got '{2}')."),
					FText::FromName(Surface.Name), FText::AsNumber(GuideIndex), FText::FromName(Guide.Name)));
			}
			if (Guide.Texture.IsNull())
			{
				AddError(FText::Format(LOCTEXT("NoGuideTexture", "Surface '{0}' guide texture '{1}' has no texture."), FText::FromName(Surface.Name), FText::FromName(Guide.Name)));
			}
		}
		for (int32 LabelIndex = 0; LabelIndex < Surface.CanvasLabels.Num(); ++LabelIndex)
		{
			const FCharacterTattooBuilderCanvasLabel& Label = Surface.CanvasLabels[LabelIndex];
			const bool bInside = Label.UV.X >= 0.f && Label.UV.X <= 1.f && Label.UV.Y >= 0.f && Label.UV.Y <= 1.f;
			if (!bInside || !(Label.Width > 0.f))
			{
				AddError(FText::Format(LOCTEXT("CanvasLabel", "Surface '{0}' canvas label {1} ('{2}') must lie inside [0,1]x[0,1] with a positive width."),
					FText::FromName(Surface.Name), FText::AsNumber(LabelIndex), Label.LongText));
			}
		}
	}

	// Presets: unique names, known tags and a texture.
	TSet<FName> TagIds;
	for (const FCharacterTattooBuilderTag& Tag : Tags)
	{
		bool bDuplicate = false;
		TagIds.Add(Tag.Name, &bDuplicate);
		if (Tag.Name.IsNone() || bDuplicate)
		{
			AddError(FText::Format(LOCTEXT("BadTag", "Tag '{0}' needs a unique, non-empty name."), FText::FromName(Tag.Name)));
		}
	}
	TSet<FName> PresetIds;
	for (const FCharacterTattooBuilderPreset& Preset : Presets)
	{
		bool bDuplicate = false;
		PresetIds.Add(Preset.Name, &bDuplicate);
		if (Preset.Name.IsNone() || bDuplicate)
		{
			AddError(FText::Format(LOCTEXT("BadPresetId", "Preset '{0}' needs a unique, non-empty name."), FText::FromName(Preset.Name)));
		}
		for (const FName PresetTag : Preset.Tags)
		{
			if (!TagIds.Contains(PresetTag))
			{
				AddError(FText::Format(LOCTEXT("UnknownTag", "Preset '{0}' uses tag '{1}', which Tags does not list."), FText::FromName(Preset.Name), FText::FromName(PresetTag)));
			}
		}
		if (Preset.Texture.IsNull())
		{
			AddError(FText::Format(LOCTEXT("NoPresetTexture", "Preset '{0}' has no texture."), FText::FromName(Preset.Name)));
		}
		if (!Preset.Texture.IsNull() && UE::CharacterEditTools::Tattoo::Private::IsPresetVirtualTextured(Preset.Texture))
		{
			AddError(FText::Format(LOCTEXT("PresetVirtualTexture", "Preset '{0}' texture '{1}' is a virtual texture; the tattoo compositor can't sample it."),
				FText::FromName(Preset.Name), FText::FromString(Preset.Texture.ToSoftObjectPath().ToString())));
		}
		if (!FMath::IsFinite(Preset.DefaultUVWidth) || Preset.DefaultUVWidth < Limits.MinUVSize || Preset.DefaultUVWidth > Limits.MaxUVSize)
		{
			AddError(FText::Format(LOCTEXT("PresetWidth", "Preset '{0}' default UV width {1} is outside the limits [{2}, {3}]."), FText::FromName(Preset.Name),
				FText::AsNumber(Preset.DefaultUVWidth), FText::AsNumber(Limits.MinUVSize), FText::AsNumber(Limits.MaxUVSize)));
		}
	}

	// Limits and quality.
	if (Limits.MaxLayers <= 0)
	{
		AddError(LOCTEXT("MaxLayers", "Limits.MaxLayers must be greater than 0."));
	}
	if (!(Limits.SeamEndpointToleranceCm >= 0.f))
	{
		AddError(LOCTEXT("SeamTolerance", "Limits.SeamEndpointToleranceCm must be 0 or greater."));
	}
	if (Limits.MinUVSize <= 0.f || Limits.MinUVSize > Limits.MaxUVSize)
	{
		AddError(LOCTEXT("UVSizeRange", "Limits.MinUVSize must be greater than 0 and not greater than Limits.MaxUVSize."));
	}
	if (Limits.HandleUVSizeRange.X <= 0.f || Limits.HandleUVSizeRange.X > Limits.HandleUVSizeRange.Y)
	{
		AddError(LOCTEXT("HandleRange", "Limits.HandleUVSizeRange must be a positive, increasing range."));
	}
	if (Quality.StampProjection != TEXT("GPU") && Quality.StampProjection != TEXT("CPU"))
	{
		AddError(FText::Format(LOCTEXT("StampProjection", "Quality.StampProjection '{0}' is unknown (CPU or GPU)."), FText::FromName(Quality.StampProjection)));
	}
	if (Limits.MaxStampTriangles < 100)
	{
		AddError(LOCTEXT("MaxStampTriangles", "Limits.MaxStampTriangles must be at least 100."));
	}
	if (Quality.ProjectionCacheEntries < 0 || Quality.ProjectionCacheTriangles < 0)
	{
		AddError(LOCTEXT("ProjectionCache", "Quality.ProjectionCacheEntries and Quality.ProjectionCacheTriangles must be 0 or greater."));
	}
	if (!FMath::IsFinite(Quality.SnapshotWaitSeconds) || Quality.SnapshotWaitSeconds < 0.f || Quality.SnapshotWaitSeconds > 30.f)
	{
		AddError(FText::Format(LOCTEXT("SnapshotWaitSeconds", "Quality.SnapshotWaitSeconds {0} must be a finite number in [0, 30]."), FText::AsNumber(Quality.SnapshotWaitSeconds)));
	}

	// Viewport: handle ranges, budgets, backends and the gesture/gizmo values.
	if (!(Limits.HandleStampSizeRangeCm.X > 0.f) || !(Limits.HandleStampSizeRangeCm.X <= Limits.HandleStampSizeRangeCm.Y))
	{
		AddError(LOCTEXT("HandleStampRange", "Limits.HandleStampSizeRangeCm must be a positive, increasing range."));
	}
	if (Limits.MaxFootprintTriangles <= 0)
	{
		AddError(LOCTEXT("MaxFootprintTriangles", "Limits.MaxFootprintTriangles must be greater than 0."));
	}
	if (Quality.HoverGhostMode != TEXT("Patch") && Quality.HoverGhostMode != TEXT("Projector"))
	{
		AddError(FText::Format(LOCTEXT("HoverGhostMode", "Quality.HoverGhostMode '{0}' is unknown (Patch or Projector)."), FText::FromName(Quality.HoverGhostMode)));
	}
	if (Viewport.HoverGhostMaterial.IsNull())
	{
		Context.AddWarning(LOCTEXT("NoHoverGhostMaterial", "Viewport.HoverGhostMaterial is not set; the viewport shows no hover ghost."));
	}
	if (!(Viewport.KeyboardResizeFactor > 1.f) || !(Viewport.KeyboardRotateDegrees > 0.f))
	{
		AddError(LOCTEXT("KeyboardSteps", "Viewport.KeyboardResizeFactor must be greater than 1 and Viewport.KeyboardRotateDegrees greater than 0."));
	}
	if (!(Viewport.KeyboardMoveUVStep > 0.f) || !(Viewport.KeyboardMoveStampCm > 0.f))
	{
		AddError(LOCTEXT("KeyboardMoveSteps", "Viewport.KeyboardMoveUVStep and Viewport.KeyboardMoveStampCm must be greater than 0."));
	}
	if (!(Viewport.HoverGhostOpacity >= 0.f && Viewport.HoverGhostOpacity <= 1.f))
	{
		AddError(LOCTEXT("GhostOpacity", "Viewport.HoverGhostOpacity must be in [0, 1]."));
	}
	if (!(Viewport.GhostSurfaceOffsetCm >= 0.f) || !(Viewport.GizmoSurfaceOffsetCm >= 0.f))
	{
		AddError(LOCTEXT("SurfaceOffsets", "Viewport.GhostSurfaceOffsetCm and Viewport.GizmoSurfaceOffsetCm must be 0 or greater."));
	}
	if (!(Viewport.GizmoHandlePickRadiusPixels > 0.f) || !(Viewport.GizmoRotateHandleSizePixels > 0.f) || !(Viewport.GizmoHandleSizePixels > 0.f)
		|| !(Viewport.GizmoLineThickness > 0.f))
	{
		AddError(LOCTEXT("GizmoSizes", "Viewport gizmo pick radius, handle sizes and line thickness must be greater than 0."));
	}
	if (!(Viewport.ClickMoveTolerancePixels >= 0.f) || !(Viewport.DragStartPixels >= 0.f) || !(Viewport.VisibilityCheckSeconds >= 0.f))
	{
		AddError(LOCTEXT("GestureThresholds", "Viewport.ClickMoveTolerancePixels, Viewport.DragStartPixels and Viewport.VisibilityCheckSeconds must be 0 or greater."));
	}

	// Input: buttons are mouse buttons, the hold key is a keyboard key, and the gestures don't share a button.
	if (!Input.SelectButton.IsValid() || !Input.SelectButton.IsMouseButton())
	{
		AddError(FText::Format(LOCTEXT("SelectButton", "Input.SelectButton '{0}' must be a mouse button."), Input.SelectButton.GetDisplayName()));
	}
	if (Input.PanButton.IsValid() && (!Input.PanButton.IsMouseButton() || Input.PanButton == Input.SelectButton))
	{
		AddError(FText::Format(LOCTEXT("PanButton", "Input.PanButton '{0}' must be a mouse button other than Input.SelectButton (or None)."), Input.PanButton.GetDisplayName()));
	}
	if (Input.PanHoldKey.IsValid() && (Input.PanHoldKey.IsMouseButton() || Input.PanHoldKey.IsModifierKey() || Input.PanHoldKey.IsAxis1D() || Input.PanHoldKey.IsAxis2D()))
	{
		AddError(FText::Format(LOCTEXT("PanHoldKey", "Input.PanHoldKey '{0}' must be a keyboard key that is not a modifier (or None)."), Input.PanHoldKey.GetDisplayName()));
	}
	if (!Input.PanButton.IsValid() && !Input.PanHoldKey.IsValid())
	{
		Context.AddWarning(LOCTEXT("NoPan", "Input.PanButton and Input.PanHoldKey are both None; the canvas cannot be panned with the mouse."));
	}
	if (!(Input.RotateSnapDegrees > 0.f) || Input.RotateSnapDegrees > 180.f)
	{
		AddError(LOCTEXT("RotateSnap", "Input.RotateSnapDegrees must be in (0, 180]."));
	}
	if (!(Input.CanvasZoomRange.X > 0.f) || !(Input.CanvasZoomRange.X <= 1.f) || !(Input.CanvasZoomRange.Y >= 1.f))
	{
		AddError(LOCTEXT("ZoomRange", "Input.CanvasZoomRange must be a positive range that contains 1 (100 %)."));
	}
	if (!(Input.CanvasZoomStep > 1.f))
	{
		AddError(LOCTEXT("ZoomStep", "Input.CanvasZoomStep must be greater than 1."));
	}

	return Result == EDataValidationResult::Invalid ? EDataValidationResult::Invalid : EDataValidationResult::Valid;
}
#endif

#undef LOCTEXT_NAMESPACE
