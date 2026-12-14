// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Engine/DataAsset.h"
#include "Engine/EngineTypes.h"
#include "Engine/TextureDefines.h"
#include "InputCoreTypes.h"
#include "Internationalization/Text.h"
#include "Math/Vector2D.h"
#include "TattooBuilder/CharacterTattooBuilderState.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPtr.h"

#include "CharacterTattooBuilderConfig.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class UCharacterTattooBuilderSurfaceData;
class UMaterialInterface;
class USkeletalMesh;
class UStaticMesh;
class UTexture;
class UTexture2D;

/** Where the tool's compositing runs. */
UENUM(BlueprintType)
enum class ECharacterTattooBuilderBackend : uint8
{
	/** GPU compute. The default, and the only backend that runtime builds can use. */
	GPU,
	/** CPU reference (tests). Needs editor source data. */
	CPU,
};

/** How a surface's authoring UV maps to the UV its material samples. */
UENUM(BlueprintType)
enum class ECharacterTattooBuilderUVMode : uint8
{
	/** Authoring UV == the mesh's UV channel the material samples (e.g. UV0 for a face). */
	Native,
	/** Authoring layout (e.g. TattooUV for a body) transferred to the mesh UV through the body's surface data (GPU raster). */
	Transfer,
};

/** A text label drawn on a surface's UV canvas (prototype STattooEditor::DrawLabels). */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderCanvasLabel
{
	GENERATED_BODY()

	/** Label centre in authoring UV. */
	UPROPERTY(EditAnywhere, Category = "Canvas")
	FVector2f UV = FVector2f(0.5f, 0.5f);

	/** Width in UV units available to the text (Long, else Short, else hidden — per Group). */
	UPROPERTY(EditAnywhere, Category = "Canvas")
	float Width = 0.1f;

	UPROPERTY(EditAnywhere, Category = "Canvas")
	FText LongText;

	UPROPERTY(EditAnywhere, Category = "Canvas")
	FText ShortText;

	/** Labels of one group switch Long/Short/hidden together. */
	UPROPERTY(EditAnywhere, Category = "Canvas")
	int32 Group = 0;
};

/** A background image of a surface's UV canvas. */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderGuideTexture
{
	GENERATED_BODY()

	/** Stable key of the guide (unique within its surface). */
	UPROPERTY(EditAnywhere, Category = "Guide")
	FName Name;

	/** Shown in the UI to pick the guide. */
	UPROPERTY(EditAnywhere, Category = "Guide")
	FText Label;

	UPROPERTY(EditAnywhere, Category = "Guide")
	TSoftObjectPtr<UTexture2D> Texture;
};

/**
 * Pixel formats of the live and baked tattoo maps. Material contract (skin material MF_Fortskin_Tats): "Tattoos Base Color" is sampled
 * as sRGB colour (RGB only) and "Tattoos Regions 1" through a Masks (linear) sampler, Tat 1 = R. So two maps are needed: the colour
 * map (RGB = colour, A = coverage) and the coverage map (coverage in R).
 */
UENUM(BlueprintType)
enum class ECharacterTattooBuilderOutputFormat : uint8
{
	/** Colour RGBA16F (linear) + coverage RGBA16F (coverage replicated in RGBA): 16 B/texel, 64 MiB per surface at 2K. */
	Float16,
	/**
	 * Colour RGBA8 sRGB (A = coverage, linear) + coverage R8: 5 B/texel, 20 MiB per surface at 2K. Colour within 1 sRGB 8-bit step of
	 * Float16, coverage within 1/255. The coverage map carries coverage in R only (G/B of "Tattoos Regions 1" read 0 or R, by RHI).
	 */
	Compact8,
};

/** Square map and texture sizes, 128 to 8192. */
UENUM(BlueprintType)
enum class ECharacterTattooBuilderResolution : uint8
{
	Res128 UMETA(DisplayName = "128"),
	Res256 UMETA(DisplayName = "256"),
	Res512 UMETA(DisplayName = "512"),
	Res1024 UMETA(DisplayName = "1024"),
	Res2048 UMETA(DisplayName = "2048"),
	Res4096 UMETA(DisplayName = "4096"),
	Res8192 UMETA(DisplayName = "8192"),
};

namespace UE::CharacterEditTools::Tattoo
{
	UE_API int32 GetResolutionPixels(ECharacterTattooBuilderResolution InResolution);

	/** InPixels rounded up to a power of two, clamped to 128..8192. */
	UE_API ECharacterTattooBuilderResolution MakeResolution(int32 InPixels);
}

/** One paintable skin surface (e.g. Body, Face). */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderSurfaceConfig
{
	GENERATED_BODY()

	/** Stable key stored in layers (FCharacterTattooBuilderUVPlacement::Surface). Renaming breaks saved layers. */
	UPROPERTY(EditAnywhere, Category = "Surface")
	FName Name;

	UPROPERTY(EditAnywhere, Category = "Surface")
	FText DisplayName;

	/**
	 * The host's mesh that renders this surface (Fort: Body, Face). Stamps project on its live geometry and are picked on its
	 * component, whatever the appearance; which materials receive the maps is the appearance's tattoo builder mapping.
	 */
	UPROPERTY(EditAnywhere, Category = "Surface")
	FName MeshName;

	UPROPERTY(EditAnywhere, Category = "Surface")
	ECharacterTattooBuilderUVMode UVMode = ECharacterTattooBuilderUVMode::Native;

	/** Size of the surface's tattoo maps, the live ones and those GenerateOutputs makes for Assembly; an appearance's tattoo builder mapping can override it. */
	UPROPERTY(EditAnywhere, Category = "Output")
	ECharacterTattooBuilderResolution OutputTextureResolution = ECharacterTattooBuilderResolution::Res2048;

	/**
	 * Format of the surface's live and baked maps; an appearance's tattoo builder mapping can override it. Compact8 (default) needs typed
	 * UAV stores of R8 and R8G8B8A8; without them the tool uses Float16 (logged once). The material bindings are the same for both.
	 */
	UPROPERTY(EditAnywhere, Category = "Output")
	ECharacterTattooBuilderOutputFormat OutputFormat = ECharacterTattooBuilderOutputFormat::Compact8;

#if WITH_EDITORONLY_DATA
	/**
	 * Skin mesh of this surface per body id (key "" = any body, e.g. the face archetype). The surface data is built from these meshes
	 * (when the config is saved) and stored in the config.
	 */
	UPROPERTY(EditAnywhere, Category = "Surface|Source")
	TMap<FName, TSoftObjectPtr<USkeletalMesh>> SourceMeshByBody;

	/** Transfer only: body id (key of SourceMeshByBody, picked from a combo) whose mesh matches TransferReferenceMesh; the other bodies are mapped through it. */
	UPROPERTY(EditAnywhere, Category = "Surface|Source", meta = (EditCondition = "UVMode == ECharacterTattooBuilderUVMode::Transfer", EditConditionHides))
	FName CanonicalBody;

	/** Material section of the source meshes (LOD 0) that holds the skin. */
	UPROPERTY(EditAnywhere, Category = "Surface|Source", meta = (ClampMin = "0"))
	int32 SourceMaterialSection = 0;	

	/** Transfer only: static mesh with the mesh UV in UV0 and the authoring layout in UV1, triangulated like the canonical body. */
	UPROPERTY(EditAnywhere, Category = "Surface|Source", meta = (EditCondition = "UVMode == ECharacterTattooBuilderUVMode::Transfer", EditConditionHides))
	TSoftObjectPtr<UStaticMesh> TransferReferenceMesh;
#endif

	/**
	 * Surface data per body id (key "" = any body), built from the source meshes. Native surfaces need it only for stamps/picking;
	 * Transfer surfaces need it for UV layers.
	 */
	UPROPERTY(Instanced, meta = (PythonReadOnly))
	TMap<FName, TObjectPtr<UCharacterTattooBuilderSurfaceData>> SurfaceData;

	/** Backgrounds of the editor canvas (prototype: T_TattooUVBodyGuide / T_TattooUVFaceGuide); the canvas shows the first one. */
	UPROPERTY(EditAnywhere, Category = "Surface", meta = (TitleProperty = "Name"))
	TArray<FCharacterTattooBuilderGuideTexture> GuideTextures;

	/** Anatomical labels of the UV canvas (prototype: 14 Body labels), behind the canvas "Labels" toggle. */
	UPROPERTY(EditAnywhere, Category = "Surface", meta = (TitleProperty = "LongText"))
	TArray<FCharacterTattooBuilderCanvasLabel> CanvasLabels;
};

/**
 * A surface's overrides of its output settings in the tattoo config (FCharacterTattooBuilderSurfaceConfig). These depend on the
 * surface's material and the appearance's target rather than on the tool; a field left unticked uses the config surface's value.
 */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderOutputSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Output", meta = (InlineEditConditionToggle))
	bool bOverrideOutputFormat = false;

	/** Format of the surface's tattoo maps; must match how its material samples them. */
	UPROPERTY(EditAnywhere, Category = "Output", meta = (EditCondition = "bOverrideOutputFormat"))
	ECharacterTattooBuilderOutputFormat OutputFormat = ECharacterTattooBuilderOutputFormat::Compact8;

	UPROPERTY(EditAnywhere, Category = "Output", meta = (InlineEditConditionToggle))
	bool bOverrideOutputTextureResolution = false;

	/** Size of the surface's tattoo maps. */
	UPROPERTY(EditAnywhere, Category = "Output", meta = (EditCondition = "bOverrideOutputTextureResolution"))
	ECharacterTattooBuilderResolution OutputTextureResolution = ECharacterTattooBuilderResolution::Res2048;

	/** The format of InSurface's maps with these overrides. */
	UE_API ECharacterTattooBuilderOutputFormat GetOutputFormat(const FCharacterTattooBuilderSurfaceConfig& InSurface) const;

	/** The size of InSurface's maps with these overrides. */
	UE_API ECharacterTattooBuilderResolution GetOutputTextureResolution(const FCharacterTattooBuilderSurfaceConfig& InSurface) const;
};

/**
 * How a surface's maps are written into its materials: the texture parameters that receive them and the parameters set with them.
 * Authored per appearance in the material edit config's tattoo builder mapping, whose functions back the comboboxes.
 */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderMaterialBinding
{
	GENERATED_BODY()

	/** Receives the colour map (sRGB colour in RGB). */
	UPROPERTY(EditAnywhere, Category = "Material", meta = (GetOptions = "GetTextureParameterOptions"))
	FName ColorTextureParameter;

	/** Receives the coverage map (coverage in R). */
	UPROPERTY(EditAnywhere, Category = "Material", meta = (GetOptions = "GetTextureParameterOptions"))
	FName AlphaTextureParameter;

	/** Bound to AlphaTextureParameter while the surface has no tattoos (e.g. T_Black_Mask). */
	UPROPERTY(EditAnywhere, Category = "Material")
	TSoftObjectPtr<UTexture> ClearTexture;

	/** Textures set with the maps (e.g. "Tattoos Regions 2" = T_Black_Mask). */
	UPROPERTY(EditAnywhere, Category = "Material", meta = (GetKeyOptions = "GetTextureParameterOptions"))
	TMap<FName, TSoftObjectPtr<UTexture>> ConstantTextures;

	/** Scalars set while the surface has tattoos (e.g. Tat 1 = 1, Tat 2..5 = 0) ... */
	UPROPERTY(EditAnywhere, Category = "Material", meta = (GetKeyOptions = "GetScalarParameterOptions"))
	TMap<FName, float> ScalarsWhenActive;

	/** ... and while it has none (e.g. Tat 1..5 = 0). */
	UPROPERTY(EditAnywhere, Category = "Material", meta = (GetKeyOptions = "GetScalarParameterOptions"))
	TMap<FName, float> ScalarsWhenInactive;
};

USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderTag
{
	GENERATED_BODY()

	/** e.g. "Tattoo", "Scar", "Floral". */
	UPROPERTY(EditAnywhere, Category = "Presets")
	FName Name;

	UPROPERTY(EditAnywhere, Category = "Presets")
	FText DisplayName;
};

/** A gallery entry. Saved layers reference Texture directly, so editing presets never changes saved characters. */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderPreset
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Presets")
	FName Name;

	UPROPERTY(EditAnywhere, Category = "Presets")
	FText DisplayName;

	/** The preset's tags, each one of the config's Tags; the gallery lists the preset under each of them. */
	UPROPERTY(EditAnywhere, Category = "Presets", meta = (GetOptions = "GetPresetTags"))
	TArray<FName> Tags;

	UPROPERTY(EditAnywhere, Category = "Presets")
	TSoftObjectPtr<UTexture2D> Texture;

	/** Optional; the texture itself is used when unset. */
	UPROPERTY(EditAnywhere, Category = "Presets")
	TSoftObjectPtr<UTexture2D> Thumbnail;

	UPROPERTY(EditAnywhere, Category = "Presets")
	ECharacterTattooBuilderLayerKind DefaultKind = ECharacterTattooBuilderLayerKind::UV;

	/** UV width; height follows the texture aspect (prototype drop: 0.15). */
	UPROPERTY(EditAnywhere, Category = "Presets")
	float DefaultUVWidth = 0.15f;

	UPROPERTY(EditAnywhere, Category = "Presets")
	float DefaultStampWidthCm = 12.f;

	UPROPERTY(EditAnywhere, Category = "Presets")
	float DefaultRotationDegrees = 0.f;

	UPROPERTY(EditAnywhere, Category = "Presets", meta = (ClampMin = "0", ClampMax = "1"))
	float DefaultOpacity = 1.f;
};

USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderLimits
{
	GENERATED_BODY()

	/** Most layers a tattoo stack may hold; adding past it fails. */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "1", ClampMax = "128"))
	int32 MaxLayers = 64;

	/** Smallest UV size per axis a UV layer may have (prototype numeric boxes: >= .001). */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0.0001", ClampMax = "0.1"))
	float MinUVSize = 0.001f;

	/** Largest UV size per axis a UV layer may have (the prototype had no max; 4 catches script mistakes). */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0.01", ClampMax = "16"))
	float MaxUVSize = 4.f;

	/** Range the canvas/viewport handles clamp to while dragging (prototype TattooUVInteraction: .005..2). */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0.0001", ClampMax = "16"))
	FVector2f HandleUVSizeRange = FVector2f(0.005f, 2.f);

	/** Accepted stamp width and height in cm (min, max); also the stamp size slider range. */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0.01", ClampMax = "200"))
	FVector2f StampSizeRangeCm = FVector2f(0.1f, 60.f);

	/** Accepted stamp projection depth in cm (min, max); also the depth slider range. */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0.01", ClampMax = "100"))
	FVector2f StampDepthRangeCm = FVector2f(0.1f, 20.f);

	/** Accepted stamp MinFacing (min, max): skin facing the projector less than this gets no ink. */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0", ClampMax = "1"))
	FVector2f MinFacingRange = FVector2f(0.1f, 0.9f);

	/** New stamp depth = clamp(max(w,h) * DepthRatio, DepthClamp.X, DepthClamp.Y) (prototype 0.3, 0.3..15). */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0.01", ClampMax = "2"))
	float DepthRatio = 0.3f;

	/** Depth range in cm (min, max) that DepthRatio's result is clamped to for new stamps. */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0.01", ClampMax = "100"))
	FVector2f DepthClampCm = FVector2f(0.3f, 15.f);

	/** MinFacing given to new stamps. */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0", ClampMax = "1"))
	float DefaultMinFacing = 0.25f;

	/** Offset applied by DuplicateLayer to UV layers (prototype 0.015). */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "-0.5", ClampMax = "0.5"))
	FVector2f DuplicateUVOffset = FVector2f(0.015f, 0.015f);

	/** Projection geometry budget per stamp (prototype project_steps max_triangles 20000). */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "100", ClampMax = "500000"))
	int32 MaxStampTriangles = 20000;

	/** Range the viewport handles and W/S clamp stamp sizes to (prototype ClampRatio .5..60 cm). */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0.01", ClampMax = "200"))
	FVector2f HandleStampSizeRangeCm = FVector2f(0.5f, 60.f);

	/** Largest gap between the endpoints of matching boundary edges of two surfaces that still joins them for Skin-scope stamps (prototype multi_surface: 0.0002). */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0", ClampMax = "0.1"))
	float SeamEndpointToleranceCm = 0.0002f;

	/** Canvas footprint budget per surface (prototype uv_projection MAX_TRIANGLES). */
	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "1", ClampMax = "2000000"))
	int32 MaxFootprintTriangles = 120000;
};

USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderQuality
{
	GENERATED_BODY()

	/** Composite at InteractiveResolution while a drag is in progress. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (InlineEditConditionToggle))
	bool bUseInteractiveResolution = false;

	/** Size used while dragging, when 2K can't hold 30 fps; ignored on surfaces whose OutputTextureResolution is not larger. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (EditCondition = "bUseInteractiveResolution"))
	ECharacterTattooBuilderResolution InteractiveResolution = ECharacterTattooBuilderResolution::Res1024;

	/** Gutter in pixels at the surface's OutputTextureResolution; -1 = Resolution / 256 (prototype). */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = "-1", ClampMax = "16"))
	int32 GutterPixels = -1;

	/** Initial auto update state of the tool: recomposite after every edit; when off, maps update only on request. */
	UPROPERTY(EditAnywhere, Category = "Quality")
	bool bAutoUpdate = true;

	/** Quiet time after the last edit before an auto update runs, in seconds; 0 = update on the next tick. */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = "0", ClampMax = "5"))
	float AutoUpdateDebounceSeconds = 0.f;

	/** Layers composited per compute dispatch (SRV batch). */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = "1", ClampMax = "16"))
	int32 LayersPerPass = 8;

	/** Compositor backend; GPU unless a benchmark or test asks for CPU. */
	UPROPERTY(EditAnywhere, Category = "Quality")
	ECharacterTattooBuilderBackend CompositorBackend = ECharacterTattooBuilderBackend::GPU;

	/**
	 * "GPU": projector-depth pass (default, measured: GPU 6.3 ms vs CPU 14.6 ms, pixels match the CPU reference). "CPU": exact CPU
	 * projection + GPU patch raster (prototype path, the CPU reference and the fallback without a renderer).
	 */
	UPROPERTY(EditAnywhere, Category = "Quality")
	FName StampProjection = TEXT("GPU");

	/** Projector depth-map size of the GPU mode (at most 4096). */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (InvalidEnumValues = "Res8192"))
	ECharacterTattooBuilderResolution StampDepthResolution = ECharacterTattooBuilderResolution::Res1024;

	/** Depth bias of the GPU mode in normalized projector depth (prototype CPU reference: 1e-7, exact clipping). */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = "0", ClampMax = "0.1"))
	float StampDepthBias = 0.002f;

	/** Most stamp projections kept in the projection cache (prototype stamp_cache: 32). */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = "0", ClampMax = "256"))
	int32 ProjectionCacheEntries = 32;

	/** Most triangles held across all cached projections (prototype stamp_cache: 100000). */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = "0", ClampMax = "2000000"))
	int32 ProjectionCacheTriangles = 100000;

	/** Clear atlas texels outside the surface's skin triangles + gutter at the end (prototype skin_baker), when the surface has geometry. */
	UPROPERTY(EditAnywhere, Category = "Quality")
	bool bMaskToSkin = true;

	/**
	 * Longest wait of a host snapshot (capture) for its maps before it renders, in seconds; 0 = never wait. Hosts skip the wait
	 * without a renderer or when no layer contributes.
	 */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = "0", ClampMax = "30"))
	float SnapshotWaitSeconds = 2.f;

	/**
	 * Longest wait of an update for artwork that is still streaming in, in seconds. After it the maps are composited with
	 * the resident mips and recomposited at full quality when streaming ends. Never waited without a renderer.
	 */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = "0", ClampMax = "30"))
	float ArtworkStreamingTimeoutSeconds = 2.f;

	/**
	 * GPU (compute ray cast over the renderer's skinned vertices; default, measured: GPU ~0.2 ms vs CPU 5.7-8.0 ms per animated
	 * frame, 100 % hit agreement) or CPU (CPU skinning + BVH; the CPU reference and the fallback without a renderer).
	 */
	UPROPERTY(EditAnywhere, Category = "Quality")
	ECharacterTattooBuilderBackend PickerBackend = ECharacterTattooBuilderBackend::GPU;

	/**
	 * "Patch" (exact stamp projection mapped onto the posed skin; default, measured in the host editor: 1.37 ms hover per frame with the
	 * GPU picker, under the 4 ms target) or "Projector" (decal-style overlay material on the skin components, every frame: 0.50 ms, but it
	 * draws nothing in the asset editor viewport yet).
	 */
	UPROPERTY(EditAnywhere, Category = "Quality")
	FName HoverGhostMode = TEXT("Patch");

	/** Assembly colour maps: BC7 when set, else BC1/BC3 by alpha (default). */
	UPROPERTY(EditAnywhere, Category = "Quality")
	bool bHighQualityAssemblyCompression = false;

	/**
	 * Assembly colour maps: rings of colour dilation (texels) into zero coverage before the mips are built, so mips and bilinear
	 * filtering don't pull black into the edges (16 covers the 4K mip-4 footprint). Coverage and covered texels are unchanged.
	 */
	UPROPERTY(EditAnywhere, Category = "Quality", meta = (ClampMin = "0", ClampMax = "64"))
	int32 AssemblyDilateRings = 16;
};

/** A modifier key held during a gesture (FInputChord covers discrete commands; this is for drags). */
UENUM(BlueprintType)
enum class ECharacterTattooBuilderModifierKey : uint8
{
	/** The behaviour is off. */
	None,
	/** Either Shift key. */
	Shift,
	/** Either Ctrl key. */
	Control,
	/** Either Alt key. */
	Alt,
	/** Either Command key (Mac). */
	Command,
};

/**
 * Continuous canvas gestures (mouse buttons, held keys, modifiers, steps) that the editor's command system does not cover.
 * Discrete actions (delete, duplicate, fit, cancel) are FCharacterTattooBuilderCommands, remapped in Editor Preferences >
 * Keyboard Shortcuts > Tattoo Builder. Defaults are the prototype's behaviour; nothing in the widgets is literal.
 */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderInputSettings
{
	GENERATED_BODY()

	/** Selects a layer, moves it and drags its handles on the canvas. */
	UPROPERTY(EditAnywhere, Category = "Input")
	FKey SelectButton = EKeys::LeftMouseButton;

	/** Pans the canvas on its own. None = only PanHoldKey + SelectButton pans. */
	UPROPERTY(EditAnywhere, Category = "Input")
	FKey PanButton = EKeys::MiddleMouseButton;

	/** While held, SelectButton pans instead of selecting. None = off. */
	UPROPERTY(EditAnywhere, Category = "Input")
	FKey PanHoldKey = EKeys::SpaceBar;

	/** Held during a rotate drag: the angle snaps to RotateSnapDegrees. */
	UPROPERTY(EditAnywhere, Category = "Input")
	ECharacterTattooBuilderModifierKey RotateSnapModifier = ECharacterTattooBuilderModifierKey::Shift;

	/** Held during a resize drag: the layer's ratio lock is inverted for the drag. */
	UPROPERTY(EditAnywhere, Category = "Input")
	ECharacterTattooBuilderModifierKey AspectLockInvertModifier = ECharacterTattooBuilderModifierKey::Shift;

	/** Rotate snap step (degrees). */
	UPROPERTY(EditAnywhere, Category = "Input", meta = (ClampMin = "0.1", ClampMax = "180"))
	float RotateSnapDegrees = 15.f;

	/** Canvas zoom range (prototype .25..16). */
	UPROPERTY(EditAnywhere, Category = "Input")
	FVector2f CanvasZoomRange = FVector2f(0.25f, 16.f);

	/** Zoom factor per wheel notch and per toolbar -/+ click (prototype 1.2). */
	UPROPERTY(EditAnywhere, Category = "Input", meta = (ClampMin = "1.01"))
	float CanvasZoomStep = 1.2f;
};

USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderViewportSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Viewport")
	bool bAllowHideOutfit = true;

	/** W/S resize factor per press (viewport and canvas) and A/D rotation step (degrees). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float KeyboardResizeFactor = 1.1f;

	UPROPERTY(EditAnywhere, Category = "Viewport")
	float KeyboardRotateDegrees = 5.f;

	/** Arrow-key move step per press: UV layers in atlas units, stamps in cm on the skin. */
	UPROPERTY(EditAnywhere, Category = "Viewport", meta = (ClampMin = "0.0001", UIMin = "0.001", UIMax = "0.05"))
	float KeyboardMoveUVStep = 0.005f;

	UPROPERTY(EditAnywhere, Category = "Viewport", meta = (ClampMin = "0.01", UIMin = "0.1", UIMax = "5.0", Units = "Centimeters"))
	float KeyboardMoveStampCm = 0.5f;

	/** Hover ghost alpha (prototype 0.7). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float HoverGhostOpacity = 0.7f;

	/**
	 * Minimum layout width of the canvas view (toolbar, canvas, hint) in Slate units while the tool is active (usable
	 * from a ~380 px panel). A narrower host scrolls the view horizontally instead of overlapping the toolbar.
	 */
	UPROPERTY(EditAnywhere, Category = "Viewport", meta = (ClampMin = "0"))
	float CanvasMinViewWidth = 360.f;

	/**
	 * Minimum width of the whole tattoo panel in Slate units while the tool is active (left-panel placement:
	 * at the host default of ~180 px the layer stack and the gallery are unusable). 0 = the host's width.
	 */
	UPROPERTY(EditAnywhere, Category = "Viewport", meta = (ClampMin = "0"))
	float PanelMinWidth = 380.f;

	/** Material that previews the stamp under the cursor in the viewport before it is placed. */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	TSoftObjectPtr<UMaterialInterface> HoverGhostMaterial;

	/** Ghost mesh offset along the posed normal (prototype 0.025 cm). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float GhostSurfaceOffsetCm = 0.025f;

	/** Gizmo lines offset along the posed normal (prototype 0.05 cm). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float GizmoSurfaceOffsetCm = 0.05f;

	/** Pick radius of the gizmo handles and selection points, pixels x DPI (prototype 12). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float GizmoHandlePickRadiusPixels = 12.f;

	/** Rotate handle disc size, pixels x DPI (prototype 10). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float GizmoRotateHandleSizePixels = 10.f;

	/** Resize/centre handle disc size, pixels x DPI (prototype 7). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float GizmoHandleSizePixels = 7.f;

	UPROPERTY(EditAnywhere, Category = "Viewport")
	float GizmoLineThickness = 1.5f;

	UPROPERTY(EditAnywhere, Category = "Viewport")
	FLinearColor GizmoFrameColor = FLinearColor(0.95f, 0.55f, 0.12f);

	UPROPERTY(EditAnywhere, Category = "Viewport")
	FLinearColor GizmoHandleColor = FLinearColor(1.f, 0.72f, 0.3f);

	UPROPERTY(EditAnywhere, Category = "Viewport")
	FLinearColor GizmoCenterColor = FLinearColor(0.5f, 0.85f, 1.f);

	/** Press/release distance that still counts as a click (prototype 5 px). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float ClickMoveTolerancePixels = 5.f;

	/** Distance before a press on a stamp starts a move (prototype 3 px). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float DragStartPixels = 3.f;

	/** Hover visibility re-check (hit proxy) period; presses always check fresh (prototype marker tool .1 s). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	float VisibilityCheckSeconds = 0.1f;

	/** Only accept hits whose pixel shows a skin component (prototype hit-proxy gate). */
	UPROPERTY(EditAnywhere, Category = "Viewport")
	bool bRequireVisibleSkin = true;
};

/** Everything configurable about the tattoo tool. Nothing tattoo-specific is hard-coded elsewhere. */
UCLASS(MinimalAPI, BlueprintType)
class UCharacterTattooBuilderConfig : public UDataAsset
{
	GENERATED_BODY()

public:
	/** Paintable surfaces, in the order the UI shows them. */
	UPROPERTY(EditAnywhere, Category = "Surfaces", meta = (TitleProperty = "Name"))
	TArray<FCharacterTattooBuilderSurfaceConfig> Surfaces;

	UPROPERTY(EditAnywhere, Category = "Presets", meta = (TitleProperty = "Name"))
	TArray<FCharacterTattooBuilderTag> Tags;

	UPROPERTY(EditAnywhere, Category = "Presets", meta = (TitleProperty = "Name"))
	TArray<FCharacterTattooBuilderPreset> Presets;

	UPROPERTY(EditAnywhere, Category = "Advanced", AdvancedDisplay)
	FCharacterTattooBuilderLimits Limits;

	UPROPERTY(EditAnywhere, Category = "Advanced", AdvancedDisplay)
	FCharacterTattooBuilderQuality Quality;

	UPROPERTY(EditAnywhere, Category = "Advanced", AdvancedDisplay)
	FCharacterTattooBuilderViewportSettings Viewport;

	/** Canvas mouse buttons, held keys, modifiers and steps. Keyboard commands are in Editor Preferences > Keyboard Shortcuts > Tattoo Builder. */
	UPROPERTY(EditAnywhere, Category = "Advanced", AdvancedDisplay)
	FCharacterTattooBuilderInputSettings Input;

	UE_API const FCharacterTattooBuilderSurfaceConfig* FindSurface(FName InSurface) const;
	UE_API const FCharacterTattooBuilderPreset* FindPreset(FName InPresetId) const;
	/** Resolution / 256 when GutterPixels < 0. */
	int32 GetGutterPixels(int32 InResolution) const;

#if WITH_EDITOR
	/**
	 * Builds the surface data whose source meshes or settings changed since it was built (every entry when bForce), and drops the entries
	 * of bodies without a source mesh. Saving runs it too; call it to update without saving (the config is marked dirty when it changes).
	 * False with OutError when a build fails or the editor module is not loaded.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder")
	UE_API bool UpdateSurfaceData(bool bForce, FText& OutError);

	//~Begin UObject interface
	UE_API virtual void PreSave(FObjectPreSaveContext SaveContext) override;
	UE_API virtual EDataValidationResult IsDataValid(class FDataValidationContext& Context) const override;
	//~End UObject interface

private:
	/** Backs the presets' Tags combobox: the names of Tags. */
	UFUNCTION()
	TArray<FName> GetPresetTags() const;
#endif
};

#undef UE_API
