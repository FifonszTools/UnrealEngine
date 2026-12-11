// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/PerPlatformProperties.h"
#include "GridSampleGrassSettings.generated.h"

class UMaterialInterface;

/** Fine detail of the blade shape and its shading. */
USTRUCT(BlueprintType)
struct FGridSampleGrassBladeAdvanced
{
	GENERATED_BODY()

	/** Width of the tip as a fraction of the root width. Single-triangle blades widen by (1 + this) instead. */
	UPROPERTY(EditAnywhere, Category = "Blades", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float TipWidthFraction = 0.12f;

	/** How much blades widen to cover the ground lost when Blades Per Clump drops. 1 = full, 0 = off. */
	UPROPERTY(EditAnywhere, Category = "Blades", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float WidthCompensation = 1.0f;

	/** The least any blade leans, as a fraction of Blade Lean Fraction. Raise it so no blade stands bolt
	 *  upright, because an upright blade is edge-on from above and hides no ground. */
	UPROPERTY(EditAnywhere, Category = "Lean", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float LeanMinFraction = 0.45f;

	/** How much height a fully leaning blade gives up, so it curls over instead of stretching out. */
	UPROPERTY(EditAnywhere, Category = "Lean", meta = (ClampMin = 0.0, ClampMax = 0.9))
	float DroopFraction = 0.45f;

	/** Where the curve's middle sits sideways, as a fraction of the lean. Needs more than 1 triangle. */
	UPROPERTY(EditAnywhere, Category = "Lean", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float BowLeanFraction = 0.3f;

	/** How high the curve's middle sits, as a fraction of the drooped height. */
	UPROPERTY(EditAnywhere, Category = "Lean", meta = (ClampMin = 0.1, ClampMax = 0.95))
	float BowHeightFraction = 0.6f;

	/** Darkening at the root, faking the shade inside the canopy. */
	UPROPERTY(EditAnywhere, Category = "Color", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float RootShadeScale = 0.5f;

	/** Tilts the blade's lighting toward straight up. Higher is softer and flatter, lower is contraster. */
	UPROPERTY(EditAnywhere, Category = "Color", meta = (ClampMin = 0.0, ClampMax = 2.0))
	float NormalUpBias = 0.35f;

	/** How much merging a Merged Clump band does when it does not set its own: 3 means one clump covers a
	 *  3x3 patch and nine times fewer are planted. Cheaper, but the blades get visibly wider. */
	UPROPERTY(EditAnywhere, Category = "LOD", meta = (ClampMin = 1.0, ClampMax = 8.0))
	float MergedFootprintScale = 3.0f;
};

/** Blades in a close-up clump; the cheap LODs take half. */
inline constexpr int32 GridSampleGrassBladesPerClumpLod0 = 16;
inline constexpr int32 GridSampleGrassBladesPerClumpCheap = GridSampleGrassBladesPerClumpLod0 / 2;

namespace GridSampleGrassBladeTopology
{
	inline constexpr int32 MaxTrianglesPerBlade = 32;

	inline int32 SnapToPowerOfTwo(int32 Value)
	{
		const int32 Clamped = FMath::Clamp(Value, 1, MaxTrianglesPerBlade);
		int32 Lower = 1;
		while (Lower * 2 <= Clamped)
		{
			Lower *= 2;
		}
		const int32 Upper = FMath::Min(Lower * 2, MaxTrianglesPerBlade);
		return (Clamped - Lower) < (Upper - Clamped) ? Lower : Upper;
	}

	inline int32 TrianglesForLod(int32 EffectiveMax, int32 SimplifyRate, int32 LodIndex)
	{
		const float Divisor = FMath::Pow((float)FMath::Max(SimplifyRate, 1), (float)LodIndex);
		return FMath::Clamp(FMath::FloorToInt32((float)EffectiveMax / Divisor), 1, MaxTrianglesPerBlade);
	}

	inline bool HasPointedTip(int32 Triangles)
	{
		return (Triangles % 2) != 0;
	}

	inline int32 PairRows(int32 Triangles)
	{
		return HasPointedTip(Triangles) ? (Triangles + 1) / 2 : Triangles / 2 + 1;
	}

	inline int32 VertsPerBlade(int32 Triangles)
	{
		return Triangles + 2;
	}

	inline int32 IndicesPerBlade(int32 Triangles)
	{
		return Triangles * 3;
	}

	/** Number of steps in the chain, down to and including one triangle. */
	inline int32 NumBladeLodLevels(int32 EffectiveMax, int32 SimplifyRate)
	{
		const int32 SafeRate = FMath::Max(SimplifyRate, 2);
		int32 Levels = 1;
		while (TrianglesForLod(EffectiveMax, SafeRate, Levels - 1) > 1)
		{
			++Levels;
		}
		return Levels;
	}
}

/** One kind of grass: the shape of a clump and how often it gets used. All distances in cm. */
USTRUCT(BlueprintType)
struct FGridSampleGrassTypeDesc
{
	GENERATED_BODY()

	/** Shortest and tallest blade in cm; every blade lands somewhere in between. */
	UPROPERTY(EditAnywhere, Category = "Blades", meta = (ClampMin = 0.1))
	FVector2f BladeHeightCm = FVector2f(7.0f, 13.0f);

	/** How wide a blade is at its root, narrowest and widest, in cm.*/
	UPROPERTY(EditAnywhere, Category = "Blades", meta = (ClampMin = 0.1))
	FVector2f BladeWidthCm = FVector2f(1.0f, 1.8f);

	/** How far a blade tips over sideways, as a fraction of its height.*/
	UPROPERTY(EditAnywhere, Category = "Blades", meta = (ClampMin = 0.0, ClampMax = 2.0))
	float BladeLeanFraction = 0.9f;

	/** How far a clump spreads out from its center, in cm.*/
	UPROPERTY(EditAnywhere, Category = "Clump", meta = (ClampMin = 1.0))
	float ClumpRadiusCm = 10.0f;

	/** Color at the root of the blade. Enter it as linear, NOT sRGB, or the grass renders too bright. */
	UPROPERTY(EditAnywhere, Category = "Color")
	FLinearColor BaseColor = FLinearColor(0.02f, 0.085f, 0.012f);

	/** Color at the tip of the blade, blended down to Base Color at the root. Linear, NOT sRGB. */
	UPROPERTY(EditAnywhere, Category = "Color")
	FLinearColor TipColor = FLinearColor(0.09f, 0.30f, 0.03f);

	/** How often this type is picked compared to the other types in the list. */
	UPROPERTY(EditAnywhere, Category = "Clump", meta = (ClampMin = 0.0))
	float Weight = 1.0f;

	UPROPERTY(EditAnywhere, Category = "Advanced")
	FGridSampleGrassBladeAdvanced Advanced;
};

/** Most rings a component may have. Bounded so the expansion shader can hold their distances in a float4. */
inline constexpr int32 GridSampleGrassMaxRings = 4;

/** Initial shared boundary jitter, in centimeters. */
inline constexpr float GridSampleGrassDefaultBoundaryJitterCm = 120.0f;

/** Most grass types one component may have. Bounded by the seed shader's two float4s of cumulative weights. */
inline constexpr int32 GridSampleGrassMaxTypes = 8;

/** Capture directions per grass type. The atlas is one tile column per azimuth, so both bound its width. */
inline constexpr int32 GridSampleGrassMinAzimuths = 2;
inline constexpr int32 GridSampleGrassMaxAzimuths = 16;

/** Layout of the packed texture holding every coarse Landscape LOD, one tile per Landscape component and LOD.
 *  LOD 1 tiles start at the texture origin and each coarser LOD sits below the previous one, to their right. */
struct FGridSampleGrassLandscapeLodPackedLayout
{
	/** Height window texel that holds the first tile's vertex 0. */
	FIntPoint WindowTexelOrigin = FIntPoint::ZeroValue;
	/** Zero when the feed has no coarse heights. */
	FIntPoint NumTiles = FIntPoint::ZeroValue;
	int32 ComponentSizeQuads = 0;
	int32 SubsectionSizeQuads = 0;
	int32 NumSubsections = 0;
	/** Coarse LODs in the texture, starting at LOD 1. */
	int32 NumLods = 0;

	bool IsValid() const
	{
		return NumTiles.X > 0 && NumTiles.Y > 0 && NumLods > 0;
	}
};

/** What a band of distance draws, listed most detailed first. A band can never be more detailed than the
 *  one closer to the camera; the list is corrected automatically if it is. */
UENUM(BlueprintType)
enum class EGridSampleGrassRingContent : uint8
{
	/** Real clumps of blades. Clump Lod picks how detailed each blade is. */
	Clump,
	/** One big clump stands in for several, with fewer but much wider blades. Cheap, and lit exactly like
	 *  the near grass, but the wide blades sparkle once they shrink to a pixel or two. */
	MergedClump,
	/** Flat cut-out photos of a clump, turned to face the camera. The cheapest to draw, and the real ground
	 *  shows between the blades, but the see-through gaps cost extra on phones. */
	ImpostorCards,
};

/** The blade count a band starts at: 16 at step 0, 8 otherwise. */
inline int32 GridSampleGrassDefaultBladesPerClump(EGridSampleGrassRingContent Content, int32 ClumpLod)
{
	const bool bDense = Content == EGridSampleGrassRingContent::Clump && ClumpLod <= 0;
	return bDense ? GridSampleGrassBladesPerClumpLod0 : GridSampleGrassBladesPerClumpCheap;
}

inline constexpr int32 GridSampleGrassNumQualityLevels = 4;

/** The shape ring density was saved in while every ring held one value per quality level. Only used to read old data. */
USTRUCT()
struct FGridSampleGrassRingDensitySettings
{
	GENERATED_BODY()

	UPROPERTY()
	float Quality0 = 1.0f;

	UPROPERTY()
	float Quality1 = 1.0f;

	UPROPERTY()
	float Quality2 = 1.0f;

	UPROPERTY()
	float Quality3 = 1.0f;

	float& GetLevel(int32 Quality)
	{
		const int32 Level = FMath::Clamp(Quality, 0, GridSampleGrassNumQualityLevels - 1);
		return Level == 0 ? Quality0 : Level == 1 ? Quality1 : Level == 2 ? Quality2 : Quality3;
	}

	const float& GetLevel(int32 Quality) const
	{
		return const_cast<FGridSampleGrassRingDensitySettings*>(this)->GetLevel(Quality);
	}
};

/** Largest card width and distance growth. A packed byte in the instance record spans 1 to each of these. */
inline constexpr float GridSampleGrassMaxCardWidthScale = 6.0f;
inline constexpr float GridSampleGrassMaxCardDistanceScale = 3.0f;
/** Shortest distance over which cards may grow to their full distance scale. */
inline constexpr float GridSampleGrassMinCardDistanceScaleRangeCm = 100.0f;

/** Rounds a card scale up to the next step its packed byte can hold, so bounds never undershoot the drawn size. */
inline float GridSampleGrassRoundUpCardScale(float Scale, float MaxScale)
{
	const float Steps = 255.0f / (MaxScale - 1.0f);
	return 1.0f + FMath::CeilToFloat((Scale - 1.0f) * Steps) / Steps;
}

/** One LOD ring: how far it reaches and what it draws. */
USTRUCT(BlueprintType)
struct FGridSampleGrassRing
{
	GENERATED_BODY()

	FGridSampleGrassRing() = default;

	/** Positional braces cannot initialize this struct: the editor-only summary member would shift them per build config. */
	FGridSampleGrassRing(float InEndCm, EGridSampleGrassRingContent InContent, int32 InClumpLod = 0, int32 InBladesPerClump = GridSampleGrassBladesPerClumpLod0, float InMergedFootprintScale = 0.0f)
		: EndCm(InEndCm), Content(InContent), ClumpLod(InClumpLod), BladesPerClump(InBladesPerClump), MergedFootprintScale(InMergedFootprintScale)
	{
	}

#if WITH_EDITORONLY_DATA
	/** What this band resolves to at the current quality tier and platform. Read-only. */
	UPROPERTY(VisibleAnywhere, Transient, Category = "Ring", meta = (MultiLine = true))
	FString ResolvedSummary;
#endif

	/** How far from the camera this band reaches. */
	UPROPERTY(EditAnywhere, Category = "Ring", meta = (ClampMin = 50.0, ForceUnits = "cm", DisplayName = "End Distance"))
	float EndCm = 500.0f;

	/** Randomly varies this ring's outer switch-over distance. Any negative value inherits Default Boundary Jitter. */
	UPROPERTY(EditAnywhere, Category = "Ring", meta = (ClampMin = -1.0, ForceUnits = "cm", DisplayName = "Boundary Jitter"))
	float BoundaryJitterCm = -1.0f;

	/** What this band draws. */
	UPROPERTY(EditAnywhere, Category = "Ring")
	EGridSampleGrassRingContent Content = EGridSampleGrassRingContent::Clump;

	/** Which step of the blade detail list this band draws. Higher numbers are cheaper. */
	UPROPERTY(EditAnywhere, Category = "Ring", meta = (ClampMin = 0, ClampMax = 31, EditCondition = "Content != EGridSampleGrassRingContent::ImpostorCards"))
	int32 ClumpLod = 0;

	/** How many blades one clump grows. Starts at the band default, fewer blades are cheaper and wider. */
	UPROPERTY(EditAnywhere, Category = "Ring", meta = (ClampMin = 1, ClampMax = 16, EditCondition = "Content != EGridSampleGrassRingContent::ImpostorCards"))
	int32 BladesPerClump = GridSampleGrassBladesPerClumpLod0;

	/** Merged Clump bands only: how much merging THIS band does, instead of the grass type's setting (0 uses
	 *  the type's). Try 1.5 in the middle distance, 4 or more far away where blades are a pixel wide. */
	UPROPERTY(EditAnywhere, Category = "Ring", meta = (ClampMin = 0.0, ClampMax = 8.0, EditCondition = "Content == EGridSampleGrassRingContent::MergedClump"))
	float MergedFootprintScale = 0.0f;

	/** Widens cards without changing their height. Larger cards cover more pixels and can overlap. */
	UPROPERTY(EditAnywhere, Category = "Ring", meta = (ClampMin = 1.0, ClampMax = 6.0, EditCondition = "Content == EGridSampleGrassRingContent::ImpostorCards"))
	float CardWidthScale = 1.0f;

	/** Use a separate density for this ring instead of the field density. Shown as the checkbox next to the ring's density. */
	UPROPERTY(EditAnywhere, Category = "Ring", meta = (DisplayName = "Own Density"))
	bool bOverrideDensityScale = false;

	// Old data saved one density per quality level on every ring. It moves into Density Scale when the ring set is read.
	UPROPERTY()
	FGridSampleGrassRingDensitySettings DensityScaleByQuality;

	/** Fraction of this ring's clumps or cards to keep, instead of the field density. Global and speed-based scaling still apply. */
	// Declared after the older settings. Placed in the middle, it broke loading a build that was cooked before this setting existed.
	UPROPERTY(EditAnywhere, Category = "Ring", meta = (EditCondition = "bOverrideDensityScale", ClampMin = 0.0, ClampMax = 1.0))
	float DensityScale = 1.0f;

	float ResolveDensityScale(float FieldDensityScale) const
	{
		const float Density = bOverrideDensityScale ? DensityScale : FieldDensityScale;
		return FMath::IsFinite(Density) ? FMath::Clamp(Density, 0.0f, 1.0f) : 1.0f;
	}

};

/** How one quality level scales this setup and limits its reach. */
USTRUCT(BlueprintType)
struct FGridSampleGrassQualityLevel
{
	GENERATED_BODY()

	FGridSampleGrassQualityLevel() = default;
	FGridSampleGrassQualityLevel(float InGridScale, float InRingScale, bool bInDemoteRings, float InBladeTriangleScale, float InMaxDistance, float InShrinkFadeDistance = 150.0f)
		: GridScale(InGridScale), RingScale(InRingScale), bDemoteRings(bInDemoteRings), BladeTriangleScale(InBladeTriangleScale), MaxDistance(InMaxDistance), ShrinkFadeDistance(InShrinkFadeDistance)
	{
	}

	/** Scales grid reach without changing clump spacing. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float GridScale = 1.0f;

	/** Scales the default ring distances. The distance limit is applied afterwards. Not used by a level with its own rings. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = 0.0, ClampMax = 1.0, DisplayName = "Ring Distance Scale"))
	float RingScale = 1.0f;

	/** Drops the default rings one blade-detail step and caps clumps at eight blades. Not used by a level with its own rings. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (DisplayName = "Lower Blade Detail"))
	bool bDemoteRings = false;

	/** Scales the blade triangle budget. Zero keeps one triangle per blade. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float BladeTriangleScale = 1.0f;

	/** Maximum camera-to-root distance after ring scaling. Zero adds no distance limit. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = 0.0, ForceUnits = "cm"))
	float MaxDistance = 0.0f;

	/** Distance over which blades shrink to zero before the final ring or distance limit. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = 1.0, ForceUnits = "cm"))
	float ShrinkFadeDistance = 150.0f;

	/** Use this level's own card fade instead of the shared card setting. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (InlineEditConditionToggle))
	bool bOverrideCardFade = false;

	/** Distance over which the last cards thin out and shrink away at this quality level. Replaces both the Outer Fade Distance and the Shrink Fade Distance of the card settings. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (EditCondition = "bOverrideCardFade", ClampMin = 1.0, ForceUnits = "cm"))
	float CardFadeDistance = 450.0f;

	/** Draws this level's grass in the motion pass. Grass only moves there through the blade material, for example wind, so turn it off to save the pass when that motion does not matter. */
	UPROPERTY(EditAnywhere, Category = "Quality")
	bool bDrawInMotionPass = true;

	/** Rings this quality level draws instead of the default rings, leave it empty to draw the default rings. Ring Distance Scale and Lower Blade Detail do not apply to own rings. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (DisplayName = "Own Rings"))
	TArray<FGridSampleGrassRing> OverrideRings;

	/** A level with an empty list draws the default rings. */
	bool HasOwnRings() const
	{
		return !OverrideRings.IsEmpty();
	}

	GRIDSAMPLEGRASS_API int32 ResolveGridResolution(int32 AuthoredResolution) const;
};

/** Each field starts with the same quality reductions. */
USTRUCT(BlueprintType)
struct FGridSampleGrassQualitySettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Quality", meta = (DisplayName = "Quality 0"))
	FGridSampleGrassQualityLevel Quality0 = FGridSampleGrassQualityLevel(0.4f, 0.4f, true, 0.0f, 2000.0f);

	UPROPERTY(EditAnywhere, Category = "Quality", meta = (DisplayName = "Quality 1"))
	FGridSampleGrassQualityLevel Quality1 = FGridSampleGrassQualityLevel(0.7f, 0.65f, true, 0.0f, 2000.0f);

	UPROPERTY(EditAnywhere, Category = "Quality", meta = (DisplayName = "Quality 2"))
	FGridSampleGrassQualityLevel Quality2 = FGridSampleGrassQualityLevel(0.9f, 0.9f, false, 0.5f, 0.0f);

	UPROPERTY(EditAnywhere, Category = "Quality", meta = (DisplayName = "Quality 3"))
	FGridSampleGrassQualityLevel Quality3;

	FGridSampleGrassQualityLevel& GetLevel(int32 Quality)
	{
		const int32 Level = FMath::Clamp(Quality, 0, GridSampleGrassNumQualityLevels - 1);
		return Level == 0 ? Quality0 : Level == 1 ? Quality1 : Level == 2 ? Quality2 : Quality3;
	}

	const FGridSampleGrassQualityLevel& GetLevel(int32 Quality) const
	{
		return const_cast<FGridSampleGrassQualitySettings*>(this)->GetLevel(Quality);
	}

	/** Returns a safe copy without changing the authored setup. */
	GRIDSAMPLEGRASS_API FGridSampleGrassQualityLevel Resolve(int32 Quality) const;
};

/** The full list of distance bands, nearest first. */
USTRUCT(BlueprintType)
struct FGridSampleGrassRingSet
{
	GENERATED_BODY()

	/** Bands of distance around the camera, nearest first, each never more detailed than the one before it. Every quality level draws these unless it has its own rings. */
	UPROPERTY(EditAnywhere, Category = "Rings", meta = (DisplayName = "Default Rings"))
	TArray<FGridSampleGrassRing> Rings;

	/** How each quality level scales the rings above, or which rings it draws instead. */
	UPROPERTY(EditAnywhere, Category = "Quality")
	FGridSampleGrassQualitySettings QualitySettings;

	/** Forces a legal ring list. Returns true if it changed anything. */
	GRIDSAMPLEGRASS_API bool Sanitize();

	/** Moves density saved per quality level on each ring into the single ring value, keeping what every level draws. Returns true if it changed anything. */
	GRIDSAMPLEGRASS_API bool MigrateLegacyDensity();

	/** The rings a quality level draws: its own list when it has one, the shared list otherwise. */
	GRIDSAMPLEGRASS_API const TArray<FGridSampleGrassRing>& GetRings(int32 Quality) const;

	/** Gives a quality level its own copy of the default rings, with its distance scale and lower blade detail written in, so it keeps drawing what it drew. */
	GRIDSAMPLEGRASS_API void CopyDefaultRingsToLevel(int32 Quality);

	/** A copy whose shared list is the one this quality level draws, so ring code only ever reads Rings. */
	GRIDSAMPLEGRASS_API FGridSampleGrassRingSet ResolveForQuality(int32 Quality) const;

	/** Takes sanitized rings, resolves inherited jitter and prevents boundary crossings after quality scaling and clipmap clamping. */
	GRIDSAMPLEGRASS_API FVector4f ResolveBoundaryJitter(float DefaultJitterCm, float DistanceScale, float MaxEndCm) const;

	/** Whether the authored setup contains cards, including rings outside the current quality's reach. */
	GRIDSAMPLEGRASS_API bool UsesImpostorCards() const;

	/** Whether cards can render after quality scaling, jitter and the distance limit. */
	GRIDSAMPLEGRASS_API bool UsesImpostorCards(int32 Quality, int32 GridResolution, float CellSizeCm, float DefaultJitterCm, int32 ForceRing) const;
};

/** The shape rings were saved in while they had per-platform overrides. Only used to read old assets, the overrides are not loaded. */
USTRUCT()
struct FGridSampleGrassPerPlatformRings
{
	GENERATED_BODY()

	UPROPERTY()
	FGridSampleGrassRingSet Default;

	/** True once an asset actually stored rings in this shape. */
	bool bLoadedFromAsset = false;

	void PostSerialize(const FArchive& Ar)
	{
		if (Ar.IsLoading())
		{
			bLoadedFromAsset = true;
		}
	}
};

template<>
struct TStructOpsTypeTraits<FGridSampleGrassPerPlatformRings> : public TStructOpsTypeTraitsBase2<FGridSampleGrassPerPlatformRings>
{
	enum { WithPostSerialize = true };
};

/** How far each level of detail reaches, and how one blends into the next. */
USTRUCT(BlueprintType)
struct FGridSampleGrassLodTuning
{
	GENERATED_BODY()

	GRIDSAMPLEGRASS_API FGridSampleGrassLodTuning();
	GRIDSAMPLEGRASS_API void PostSerialize(const FArchive& Ar);

	/** Most triangles one blade may use, snapped to a power of two (1 to 32). Quality levels scale it down. */
	UPROPERTY(EditAnywhere, Category = "Blade Detail", meta = (ClampMin = 1, ClampMax = 32, DisplayName = "Max Triangles Per Blade"))
	int32 MaxBladeTriangles = 1;

#if WITH_EDITORONLY_DATA
	// Old assets saved the triangle count with per-platform overrides. Only its default is carried over on load.
	UPROPERTY()
	FPerPlatformInt MaxTrianglesPerBlade_DEPRECATED = INDEX_NONE;
#endif

	/** How fast blade detail falls per step: 2 halves the triangles, 4 quarters them. Power of two. */
	UPROPERTY(EditAnywhere, Category = "Blade Detail", meta = (ClampMin = 2, ClampMax = 32))
	int32 LodSimplifyRate = 2;

	/** Distance bands and their quality levels. Platforms differ only through the quality level they run. */
	UPROPERTY(EditAnywhere, Category = "Rings")
	FGridSampleGrassRingSet RingSet;

#if WITH_EDITORONLY_DATA
	// Old assets saved the rings with per-platform overrides. Only the default set is carried over on load.
	UPROPERTY()
	FGridSampleGrassPerPlatformRings Rings_DEPRECATED;
#endif

	/** Default boundary jitter for rings. */
	UPROPERTY(EditAnywhere, Category = "Rings", AdvancedDisplay, meta = (ClampMin = 0.0, ForceUnits = "cm", DisplayName = "Default Boundary Jitter"))
	float RingBoundaryJitterCm = GridSampleGrassDefaultBoundaryJitterCm;

	/** How much real grass is left standing where cut-out cards take over, so the swap is gradual rather
	 *  than abrupt. 1 keeps every clump, and this only applies when a card band actually follows. */
	UPROPERTY(EditAnywhere, Category = "Handoff", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float GeoHandoffMinPassRate = 0.55f;

	/** How far into the last band of real grass that thinning begins, as a fraction of its distance. */
	UPROPERTY(EditAnywhere, Category = "Handoff", AdvancedDisplay, meta = (ClampMin = 0.0, ClampMax = 1.0))
	float GeoHandoffStartFraction = 0.7f;

	// Keep the old serialized field to preserve authored fades when assets load.
	UPROPERTY()
	float GeoShrinkFadeCm = -1.0f;

	/** Random size range per clump, smallest to largest, so the field is not rows of identical copies. */
	UPROPERTY(EditAnywhere, Category = "Variation")
	FVector2f InstanceScaleRange = FVector2f(0.6f, 1.4f);

	/** Random height range per clump, shortest to tallest. */
	UPROPERTY(EditAnywhere, Category = "Variation", AdvancedDisplay)
	FVector2f InstanceHeightScaleRange = FVector2f(0.7f, 1.3f);

	/** How much the built-in noise pattern varies clump SIZE. It never deletes clumps.*/
	UPROPERTY(EditAnywhere, Category = "Variation", AdvancedDisplay, meta = (ClampMin = 0.0, ClampMax = 1.0))
	float CellDensityToScale = 0.2f;

	/** Safety margin on the test that skips whole grid cells at once. Too small and clumps flicker in and out
	 *  along the far edge of the grass. */
	UPROPERTY(EditAnywhere, Category = "Rings", AdvancedDisplay, meta = (ClampMin = 0.0))
	float CoarseRejectMarginCm = 400.0f;
};

template<>
struct TStructOpsTypeTraits<FGridSampleGrassLodTuning> : public TStructOpsTypeTraitsBase2<FGridSampleGrassLodTuning>
{
	enum { WithPostSerialize = true };
};

/** How grass reacts to things moving through it.*/
USTRUCT(BlueprintType)
struct FGridSampleGrassDeformationTuning
{
	GENERATED_BODY()

	/** How far a flattened blade's tip is shoved sideways, as a fraction of its height. This is how deep the trail looks. */
	UPROPERTY(EditAnywhere, Category = "Deformation", meta = (ClampMin = 0.0, ClampMax = 2.0))
	float BendReach = 0.75f;

	/** Seconds for flattened grass to spring back up. This is how long the trail lasts. */
	UPROPERTY(EditAnywhere, Category = "Deformation", meta = (ClampMin = 0.1))
	float RecoverySeconds = 4.0f;

	/** How much shorter a fully flattened blade gets. */
	UPROPERTY(EditAnywhere, Category = "Deformation", AdvancedDisplay, meta = (ClampMin = 0.0, ClampMax = 1.0))
	float HeightLoss = 0.4f;

	/** How hard something standing still flattens the grass, and how much more each cm/s of movement adds on top, so a sprinting character leaves a deeper trail than a walking one. */
	UPROPERTY(EditAnywhere, Category = "Deformation", AdvancedDisplay, meta = (ClampMin = 0.0, ClampMax = 1.0))
	float BaseStrength = 0.6f;

	UPROPERTY(EditAnywhere, Category = "Deformation", AdvancedDisplay, meta = (ClampMin = 0.0))
	float SpeedStrengthScale = 0.001f;
};

/** Impostor Cards. */
USTRUCT(BlueprintType)
struct FGridSampleGrassImpostorTuning
{
	GENERATED_BODY()

	/** How many cards are planted compared to real clumps, since one card stands in for a whole clump. Multiplies every card ring on top of the ring's own density. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", meta = (ClampMin = 0.01, ClampMax = 2.0, DisplayName = "Cards Per Clump"))
	float DensityScale = 0.4f;

	/** Extra cards right where real grass hands over, easing back to normal over Near Ramp Cm. Above 1 keeps the swap from looking thinner than the grass it replaced. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", AdvancedDisplay, meta = (ClampMin = 0.1, ClampMax = 8.0))
	float NearBoost = 2.2f;

	/** Distance over which Near Boost eases back to the normal card count. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", AdvancedDisplay, meta = (ClampMin = 1.0, ForceUnits = "cm", DisplayName = "Near Ramp Distance"))
	float NearRampCm = 300.0f;

	/** Distance from the camera where the near ramp starts. -1 uses the first card ring's start. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", AdvancedDisplay, meta = (ClampMin = -1.0, ForceUnits = "cm", DisplayName = "Near Ramp Start"))
	float NearRampStartCm = -1.0f;

	/** Thins out the outermost card band, eased in over Far Ramp Cm. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", AdvancedDisplay, meta = (ClampMin = 0.05, ClampMax = 1.0))
	float FarFactor = 0.5f;

	/** Distance over which Far Factor eases in. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", AdvancedDisplay, meta = (ClampMin = 1.0, ForceUnits = "cm", DisplayName = "Far Ramp Distance"))
	float FarRampCm = 400.0f;

	/** How much bigger cards get to make up for the thinning above, for the near and the far band. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", AdvancedDisplay, meta = (ClampMin = 0.0, ClampMax = 2.0))
	float NearScaleBoost = 0.15f;

	/** How much bigger cards get in the far band to make up for Far Factor. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", AdvancedDisplay, meta = (ClampMin = 0.0, ClampMax = 2.0))
	float FarScaleBoost = 0.55f;

	/** Distance over which the last cards thin out before the grass ends. A quality level can replace it with its own Card Fade Distance. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", AdvancedDisplay, meta = (ClampMin = 1.0, ForceUnits = "cm", DisplayName = "Outer Fade Distance"))
	float OuterFadeCm = 450.0f;

	/** Distance over which the last cards shrink away before the grass ends. A quality level can replace it with its own Card Fade Distance. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Density", AdvancedDisplay, meta = (ClampMin = 1.0, ForceUnits = "cm", DisplayName = "Shrink Fade Distance"))
	float ShrinkFadeCm = 300.0f;

	/** Maximum card width and height multiplier with distance. 1 disables growth. Larger cards cost more pixels. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Size", meta = (ClampMin = 1.0, ClampMax = 3.0))
	float DistanceScale = 1.0f;

	/** Camera distance where cards start growing from their original size. Roots stay fixed. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Size", meta = (ClampMin = 0.0, EditCondition = "DistanceScale > 1.0"))
	float DistanceScaleStartCm = 0.0f;

	/** Camera distance where linear growth reaches Distance Scale. Kept at least 1 m past the start so cards never jump in size. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Size", meta = (ClampMin = 100.0, EditCondition = "DistanceScale > 1.0"))
	float DistanceScaleEndCm = 4000.0f;

	/** Two triangles preserve the filtered silhouette. The fitted six-triangle hull can reject more empty pixels. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Geometry")
	bool bUseQuadCards = true;

	/** How many directions around the clump get captured. More is smoother as you walk around it, at the cost of a bigger texture and more draw calls. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Capture", meta = (ClampMin = 2, ClampMax = 16))
	int32 AzimuthCount = 8;

	/** Pixel size of each photo. Raise it if cards look blurry; it halves itself on low-end devices, which is why the floor is 64. The atlas is this squared times Azimuth Count times the number of grass types. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Capture", meta = (ClampMin = 64, ClampMax = 512))
	int32 CaptureTileSizePx = 128;

	/** Multiplies blade widths only in the LOD0 clump photographed for the atlas. Real blade rings are unchanged. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Capture", meta = (ClampMin = 0.01, UIMin = 0.1, UIMax = 4.0))
	float CaptureBladeWidthScale = 1.0f;

	/** Capture the platform's full blade detail even when the active quality tier simplifies live blades. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Capture")
	bool bCaptureFullDetail = true;

	/** Blades in each captured clump. Lower counts open the silhouette without changing live blade rings. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Capture", meta = (ClampMin = 1, ClampMax = 16))
	int32 CaptureBladesPerClump = 16;

	/** How far above the horizon the photo is taken from. It matches the shallow angle cards are normally seen at, so the photo shows lit blade tips rather than dark roots. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Capture", AdvancedDisplay, meta = (ClampMin = 0.0, ClampMax = 60.0))
	float CapturePitchDegrees = 8.0f;

	/** How many clumps are photographed into one card. A card stands in for a patch of grass, and a single clump fills only about a quarter of the picture, which makes cards look thin and dark. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Capture", AdvancedDisplay, meta = (ClampMin = 1, ClampMax = 8))
	int32 CaptureClumpsPerTile = 4;

	/** How far back the extra clumps in the photo are spread, measured in clump widths. Spreading them fills the picture and hides the near clump's dark roots. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Capture", AdvancedDisplay, meta = (ClampMin = 0.0, ClampMax = 4.0))
	float CaptureClumpSpread = 1.5f;

	/** Retained for loading older assets. Card colour now comes from the material. */
	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "Set card colour in the impostor material."))
	FLinearColor CaptureAlbedoTint = FLinearColor::White;

	/** Lets a card use a photo taken from a slightly different direction, so a crowd of cards is not the same picture repeated. The card itself still faces the camera. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Variation", meta = (ClampMin = 0.0, ClampMax = 2.0))
	float AzimuthDitherFraction = 0.8f;

	/** Small random twist per card, so highlights do not line up in rows. */
	UPROPERTY(EditAnywhere, Category = "Impostor Cards|Variation", AdvancedDisplay, meta = (ClampMin = 0.0, ClampMax = 0.25))
	float CardYawJitter = 0.03f;

	GRIDSAMPLEGRASS_API void Sanitize();
};

/** Thins both blades and cards as the view moves faster.*/
USTRUCT(BlueprintType)
struct FGridSampleGrassDynamicDensityTuning
{
	GENERATED_BODY()

	// Avoid a near-instant density change as speed crosses the threshold.
	static constexpr float MinSpeedRangeCmPerSec = 1000.0f;

	/** Reduce generated instance density using automatic view speed. */
	UPROPERTY(EditAnywhere, Category = "Performance|Dynamic Density")
	bool bEnabled = true;

	/** Fraction of the global density retained at Full Speed. */
	UPROPERTY(EditAnywhere, Category = "Performance|Dynamic Density", meta = (EditCondition = "bEnabled", ClampMin = 0.25, ClampMax = 1.0))
	float MinDensityScale = 0.3f;

	/**
	 * View speed at which density starts to decrease, in cm/s.
	 * Unreal's world-space distance convention is 1 Unreal unit = 1 centimeter.
	 */
	UPROPERTY(EditAnywhere, Category = "Performance|Dynamic Density", meta = (EditCondition = "bEnabled", ClampMin = 0.0, ForceUnits = "cm/s"))
	float StartSpeed = 3200.0f;

	/** View speed that targets Min Density Scale, in cm/s.
	 * Kept at least 1000 cm/s above Start Speed when settings are edited or loaded for rendering. */
	UPROPERTY(EditAnywhere, Category = "Performance|Dynamic Density", meta = (EditCondition = "bEnabled", ClampMin = 1000.0, ForceUnits = "cm/s"))
	float FullSpeed = 7040.0f;

	/** Seconds to ramp from full density to Min Density Scale while speeding up. */
	UPROPERTY(EditAnywhere, Category = "Performance|Dynamic Density", meta = (EditCondition = "bEnabled", ClampMin = 0.01))
	float RampDownSeconds = 0.1f;

	/** Seconds for recovery and for anticipating braking. Density is full again by Start Speed. */
	UPROPERTY(EditAnywhere, Category = "Performance|Dynamic Density", meta = (EditCondition = "bEnabled", ClampMin = 0.01))
	float RampUpSeconds = 0.1f;

	/** Smooths rising camera speed over this many seconds. Falling speed takes effect immediately. */
	UPROPERTY(EditAnywhere, Category = "Performance|Dynamic Density", meta = (EditCondition = "bEnabled", ClampMin = 0.01, ClampMax = 2.0))
	float SpeedSmoothingSeconds = 0.1f;

	GRIDSAMPLEGRASS_API void Sanitize();
};

/** Every setting for one grass plane. All distances are in cm. */
USTRUCT(BlueprintType)
struct FGridSampleGrassTuning
{
	GENERATED_BODY()

	GRIDSAMPLEGRASS_API FGridSampleGrassTuning();

#if WITH_EDITORONLY_DATA
	/** Final blade height range once the per-clump size and height variation multiply the authored heights. Read-only. */
	UPROPERTY(VisibleAnywhere, Transient, Category = "Grass")
	FString ResolvedBladeSummary;
#endif

	/** The kinds of grass in this field. Each patch of ground picks one at random, biased by its Weight. */
	UPROPERTY(EditAnywhere, Category = "Grass")
	TArray<FGridSampleGrassTypeDesc> GrassTypes;

#if WITH_EDITORONLY_DATA
	/** What the current quality tier and preview platform resolve the gridmap to. Read-only. */
	UPROPERTY(VisibleAnywhere, Transient, Category = "Gridmap")
	FString ResolvedGridSummary;
#endif

	/** Size of one grid square, in cm. With Max Slots Per Cell this sets how tightly clumps are packed */
	UPROPERTY(EditAnywhere, Category = "Gridmap", meta = (ClampMin = 10.0))
	float CellSizeCm = 30.0f;

	/** How many grid squares across, centered on the camera. Grass reaches HALF of this times Cell Size Cm, less two squares (lower quality tiers shrink it further), so that distance has to cover your last band or the band draws nothing. */
	UPROPERTY(EditAnywhere, Category = "Gridmap", meta = (ClampMin = 16, ClampMax = 512))
	int32 GridResolution = 64;

	/** Change this for a different, equally valid arrangement of the same grass. */
	UPROPERTY(EditAnywhere, Category = "Gridmap")
	int32 PlacementSeed = 1337;

	/** How many clumps fit in one grid square, rounded down to a square number */
	UPROPERTY(EditAnywhere, Category = "Gridmap", meta = (ClampMin = 1, ClampMax = 64))
	int32 MaxSlotsPerCell = 25;

	UPROPERTY(EditAnywhere, Category = "LOD", meta = (ShowOnlyInnerProperties))
	FGridSampleGrassLodTuning Lod;

	UPROPERTY(EditAnywhere, Category = "Performance|Dynamic Density", meta = (ShowOnlyInnerProperties))
	FGridSampleGrassDynamicDensityTuning DynamicDensity;

	UPROPERTY(EditAnywhere, Category = "Deformation", meta = (ShowOnlyInnerProperties))
	FGridSampleGrassDeformationTuning Deformation;

	UPROPERTY(EditAnywhere, Category = "Impostors", meta = (ShowOnlyInnerProperties))
	FGridSampleGrassImpostorTuning Impostor;

	/** Random brightness difference from clump to clump, to break up large areas of one flat tone. */
	UPROPERTY(EditAnywhere, Category = "Look", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float ClumpTintVariation = 0.45f;

	/** Detail of the mask built from the coverage spline, spread over the OUTLINE's own bounds. */
	UPROPERTY(EditAnywhere, Category = "Placement", AdvancedDisplay, meta = (ClampMin = 32, ClampMax = 1024))
	int32 CoverageSplineResolution = 256;

	/** How far inside the spline outline the grass fades in, in cm. 0 cuts exactly at the outline */
	UPROPERTY(EditAnywhere, Category = "Placement", meta = (ClampMin = 0.0))
	float CoverageSplineFeatherCm = 0.0f;

	/** Distance inward from the outline where clumps reach full size. Uses each clump centre, 0 disables falloff. */
	UPROPERTY(EditAnywhere, Category = "Placement", meta = (ClampMin = 0.0))
	float CoverageEdgeFalloffCm = 0.0f;

	/** Target clump size at the outline, 0.6 keeps 60% of its size. Height, width and bend grow smoothly to full size across the falloff. */
	UPROPERTY(EditAnywhere, Category = "Placement", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float CoverageEdgeTargetSize = 0.6f;

	/** How closely the spline's curves are followed. Raise it if tight curves come out as flat corners. */
	UPROPERTY(EditAnywhere, Category = "Placement", AdvancedDisplay, meta = (ClampMin = 1, ClampMax = 32))
	int32 CoverageSplineSamplesPerSegment = 8;

	// Hard references on purpose: a CDO-default soft pointer is delta-serialized away, so cooked builds never packaged the materials.
	/** Material for real grass blades. It must use vertex colour as its base colour, which is how the root-to-tip gradient gets in. */
	UPROPERTY(EditAnywhere, Category = "Materials")
	TObjectPtr<UMaterialInterface> BladeMaterial;

	/** Masked card material. GrassAtlas RGB holds capture-space normals and alpha holds coverage. Vertex colour alpha is the height up the clump, 0 at the root. */
	UPROPERTY(EditAnywhere, Category = "Materials")
	TObjectPtr<UMaterialInterface> ImpostorMaterial;

	/** Density inherited by rings without an override. Global and speed-based density scaling still apply. */
	UPROPERTY(EditAnywhere, Category = "Placement", meta = (ClampMin = 0.0, ClampMax = 1.0))
	float DensityScale = 1.0f;

};

#if WITH_EDITOR
namespace GridSampleGrassEditing
{
	/** Fixes invalid ring lists and triangle budgets after an edit, so the panel shows what will render. */
	GRIDSAMPLEGRASS_API void SanitizeTuning(FGridSampleGrassTuning& Tuning);
	/** Fills the read-only Resolved* display strings inside Tuning, one per ring set entry. */
	GRIDSAMPLEGRASS_API void RefreshResolvedSummaries(FGridSampleGrassTuning& Tuning);
}
#endif
