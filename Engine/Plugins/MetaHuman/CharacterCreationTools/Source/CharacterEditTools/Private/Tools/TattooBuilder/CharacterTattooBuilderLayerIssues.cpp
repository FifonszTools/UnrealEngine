// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CharacterTattooBuilderLayerIssues.h"

#include "TattooBuilder/CharacterTattooBuilderState.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderConfig.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderSurfaceData.h"

#define LOCTEXT_NAMESPACE "CharacterTattooBuilderLayerIssues"

namespace UE::CharacterEditTools::Tattoo
{
	void ComputeUVLayerIssues(const FCharacterTattooBuilderState& InState, TNotNull<const UCharacterTattooBuilderConfig*> InConfig,
		FSurfaceDataResolver InResolveSurfaceData, TMap<FGuid, FCharacterTattooBuilderLayerIssue>& OutIssues,
		const TMap<FName, FCharacterTattooBuilderOutputSettings>* InOutputSettings, const TMap<FName, int32>* InSamplingResolutions)
	{
		// Prototype reference.validate_recipe: only Transfer surfaces have target-UV overlaps (Native surfaces sample their own UV0).
		for (const FCharacterTattooBuilderSurfaceConfig& Surface : InConfig->Surfaces)
		{
			if (Surface.UVMode != ECharacterTattooBuilderUVMode::Transfer)
			{
				continue;
			}
			bool bHasLayers = false;
			for (const FCharacterTattooBuilderLayer& Layer : InState.Layers)
			{
				if (Layer.Kind == ECharacterTattooBuilderLayerKind::UV && Layer.UV.Surface == Surface.Name)
				{
					bHasLayers = true;
					break;
				}
			}
			if (!bHasLayers)
			{
				// No load of the surface data for a surface without UV layers.
				continue;
			}

			const UCharacterTattooBuilderSurfaceData* Data = InResolveSurfaceData(Surface);
			if (!Data || Data->AmbiguousTargetRegions.IsEmpty())
			{
				continue;
			}

			const int32* SamplingResolution = InSamplingResolutions ? InSamplingResolutions->Find(Surface.Name) : nullptr;
			const FCharacterTattooBuilderOutputSettings* OutputSettings = InOutputSettings ? InOutputSettings->Find(Surface.Name) : nullptr;
			const int32 Pixels = SamplingResolution ? *SamplingResolution
				: UE::CharacterEditTools::Tattoo::GetResolutionPixels(OutputSettings ? OutputSettings->GetOutputTextureResolution(Surface) : Surface.OutputTextureResolution);
			// Raster coverage can reach half a texel beyond the layer edge, and bilinear filtering reaches another half texel.
			const float SamplingRadius = 1.f / FMath::Max(1, Pixels);
			const FVector2f SamplingFootprint(SamplingRadius, SamplingRadius);

			for (const FCharacterTattooBuilderLayer& Layer : InState.Layers)
			{
				// Hidden and opacity-0 layers never reach the composite, so they can't bake wrong (prototype: skipped).
				if (Layer.Kind != ECharacterTattooBuilderLayerKind::UV || Layer.UV.Surface != Surface.Name || !Layer.bVisible || !(Layer.Opacity > 0.f)
					|| OutIssues.Contains(Layer.Id))
				{
					continue;
				}
				for (const FBox2f& Region : Data->AmbiguousTargetRegions)
				{
					const FBox2f ExpandedRegion(Region.Min - SamplingFootprint, Region.Max + SamplingFootprint);
					if (TouchesRegion(Layer.UV, ExpandedRegion))
					{
						FCharacterTattooBuilderLayerIssue& Issue = OutIssues.Add(Layer.Id);
						Issue.LayerId = Layer.Id;
						Issue.Surface = Surface.Name;
						Issue.Issue = ECharacterTattooBuilderLayerIssueReason::AmbiguousOverlap;
						Issue.Message = FText::Format(LOCTEXT("AmbiguousOverlap", "Layer {0}: Tattoo footprint touches an ambiguous foot UV overlap; move or resize the layer."),
							Layer.Describe());
						break;
					}
				}
			}
		}
	}

	bool TouchesRegion(const FCharacterTattooBuilderUVPlacement& InPlacement, const FBox2f& InRegion)
	{
		// Match the compositor's float-angle arithmetic; inclusive comparison means touching the region counts.
		const float Angle = FMath::DegreesToRadians(InPlacement.RotationDegrees);
		const float Cos = FMath::Abs(FMath::Cos(Angle));
		const float Sin = FMath::Abs(FMath::Sin(Angle));
		const float Width = static_cast<float>(InPlacement.Size.X);
		const float Height = static_cast<float>(InPlacement.Size.Y);
		const float RadiusX = (Cos * Width + Sin * Height) * 0.5f;
		const float RadiusY = (Sin * Width + Cos * Height) * 0.5f;
		const float U = static_cast<float>(InPlacement.Center.X);
		const float V = static_cast<float>(InPlacement.Center.Y);
		return U + RadiusX >= InRegion.Min.X && U - RadiusX <= InRegion.Max.X
			&& V + RadiusY >= InRegion.Min.Y && V - RadiusY <= InRegion.Max.Y;
	}
}

#undef LOCTEXT_NAMESPACE
