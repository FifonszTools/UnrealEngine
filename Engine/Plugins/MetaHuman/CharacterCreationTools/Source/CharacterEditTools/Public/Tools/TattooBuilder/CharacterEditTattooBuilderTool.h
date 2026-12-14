// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Internationalization/Text.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/Guid.h"
#include "TattooBuilder/CharacterTattooBuilderState.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Tickable.h"
#include "Tools/CharacterEditToolBase.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderConfig.h"
#include "Tools/TattooBuilder/Picking/ICharacterTattooBuilderPicker.h"
#include "Tools/Wardrobe/ICharacterEditWardrobeVisibility.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectPtr.h"
#include "UObject/ScriptInterface.h"
#include "UObject/WeakInterfacePtr.h"
#include "UObject/WeakObjectPtr.h"

#include "CharacterEditTattooBuilderTool.generated.h"

#define UE_API CHARACTEREDITTOOLS_API

class FCharacterEditOperation;
class FCharacterTattooBuilderFootprintCache;
class FScopedTransaction;
class ICharacterTattooBuilderCompositor;
class ICharacterTattooBuilderPicker;
class UCharacterTattooBuilderConfig;
class UMaterialInstanceDynamic;
class USkeletalMesh;
class USkinnedMeshComponent;
class UTexture2D;
class UTextureRenderTarget2D;
struct FCharacterTattooBuilderCompositeRequest;
struct FCharacterTattooBuilderStampRuntime;
struct FCharacterTattooBuilderUprightFrames;
struct FCharacterTattooBuilderViewportRuntime;

/** A surface's output maps, for the host, Assembly and tests. */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderSurfaceOutput
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FName Surface;

	/** RGB = colour (linear), A = coverage max (prototype M). */
	UPROPERTY(meta = (PythonReadOnly))
	TObjectPtr<UTextureRenderTarget2D> Color;

	/** RGB = coverage max replicated (material reads "Tattoos Regions 1"). */
	UPROPERTY(meta = (PythonReadOnly))
	TObjectPtr<UTextureRenderTarget2D> Alpha;

	/** False when no visible layer touches the surface (material gets the inactive binding). */
	UPROPERTY(meta = (PythonReadOnly))
	bool bHasContent = false;

	/** State revision these maps show. */
	UPROPERTY(meta = (PythonReadOnly))
	int64 Revision = 0;
};

/** A stamp's coverage on one surface's UV canvas (prototype uv_projection). */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderStampFootprint
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FGuid LayerId;

	UPROPERTY(meta = (PythonReadOnly))
	FName Surface;

	/** 3 per triangle: canvas (authoring) UV, artwork UV, feather (facing fade 0..1). */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FVector2f> CanvasUVs;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FVector2f> ArtworkUVs;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<float> Feather;

	/** The stamp crosses an ambiguous transfer-target overlap of a Transfer surface (the canvas draws it hatched). */
	UPROPERTY(meta = (PythonReadOnly))
	bool bAmbiguousOverlap = false;
};

/** Why a layer of the working state is kept but not rendered on the current body. */
UENUM(BlueprintType)
enum class ECharacterTattooBuilderLayerIssueReason : uint8
{
	None,
	/** UV footprint touches an ambiguous target-UV overlap of the current body. Not composited on that surface. */
	AmbiguousOverlap,
	/** Stamp anchor does not resolve on the current surface data (revision/triangle). Not composited. */
	UnresolvedAnchor,
	/** Stamp projection failed (budget, non-manifold edge, ambiguous UV0 overlap). Not composited. */
	ProjectionFailed,
};

/** A layer issue: the layer, the surface it is not rendered on, the reason and a message naming the layer. */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderLayerIssue
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FGuid LayerId;

	/** Surface the layer is left out of (UV layers: their surface; stamps: the anchor surface). */
	UPROPERTY(meta = (PythonReadOnly))
	FName Surface;

	UPROPERTY(meta = (PythonReadOnly))
	ECharacterTattooBuilderLayerIssueReason Issue = ECharacterTattooBuilderLayerIssueReason::None;

	UPROPERTY(meta = (PythonReadOnly))
	FText Message;
};

/** Input of the offline generation used by Assembly (no live tool, no viewport). */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderOfflineRequest
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Tattoo")
	TObjectPtr<UCharacterTattooBuilderConfig> Config = nullptr;

	UPROPERTY(EditAnywhere, Category = "Tattoo")
	FCharacterTattooBuilderState State;

	UPROPERTY(EditAnywhere, Category = "Tattoo")
	FName BodyId;

	/** Per surface name, the mesh the maps are for (assembly's solved meshes); missing = reference geometry. */
	UPROPERTY(EditAnywhere, Category = "Tattoo")
	TMap<FName, TObjectPtr<USkeletalMesh>> SurfaceMeshes;

	/** Size of every surface's maps; 0 = each surface's OutputTextureResolution (with SurfaceOutputSettings). */
	UPROPERTY(EditAnywhere, Category = "Tattoo")
	int32 Resolution = 0;

	/** Per surface name, the overrides of the surface's output settings (the appearance's tattoo builder mapping); missing = the config's. */
	UPROPERTY(EditAnywhere, Category = "Tattoo")
	TMap<FName, FCharacterTattooBuilderOutputSettings> SurfaceOutputSettings;

	/**
	 * Outer of the output render targets (null = transient package). The targets stay RF_Transient: saving the outer would not keep
	 * their pixels, so persist them as texture assets (ICharacterTattooBuilderEditorServices::SaveOutputTextures).
	 */
	UPROPERTY(EditAnywhere, Category = "Tattoo")
	TObjectPtr<UObject> Outer = nullptr;

	/** GPU by default; CPU is the reference for tests. */
	UPROPERTY(EditAnywhere, Category = "Tattoo")
	ECharacterTattooBuilderBackend CompositorBackend = ECharacterTattooBuilderBackend::GPU;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnCharacterTattooBuilderOutputsUpdated, int64, Revision);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnCharacterTattooBuilderSelectionChanged, FGuid, LayerId, FName, ActiveSurface);

/** Init payload, supplied once by the host. */
USTRUCT(meta = (PythonType))
struct FCharacterTattooBuilderToolInitParams
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "CharacterEdit|Tattoo Builder")
	TObjectPtr<UCharacterTattooBuilderConfig> Config = nullptr;

	/** The state the tool starts from (the character's saved state; empty for a new character). */
	UPROPERTY(EditAnywhere, Category = "CharacterEdit|Tattoo Builder")
	FCharacterTattooBuilderState InitialState;

	/** Body id of the character (selects surface data). */
	UPROPERTY(EditAnywhere, Category = "CharacterEdit|Tattoo Builder")
	FName BodyId;

	UPROPERTY(EditAnywhere, Category = "CharacterEdit|Tattoo Builder")
	FText TransactionSessionName;

	UPROPERTY(EditAnywhere, Category = "CharacterEdit|Tattoo Builder")
	FName ToolName;

	/**
	 * Offline tool (Assembly generate / validate): no live output targets, no realtime composite and no picker; the compositor is
	 * only made by SetCompositorBackend (GenerateOutputs needs one). GetOutputs() is empty.
	 */
	UPROPERTY(EditAnywhere, Category = "CharacterEdit|Tattoo Builder")
	bool bOfflineGeneration = false;

	/**
	 * The host's generated mesh per surface name, as SetSurfaceMesh after Initialize, but the skin snapshot (live bind pose, seams,
	 * anchors) is built once for all of them. Unknown surfaces and null meshes are ignored (logged).
	 */
	UPROPERTY(EditAnywhere, Category = "CharacterEdit|Tattoo Builder")
	TMap<FName, TObjectPtr<USkeletalMesh>> SurfaceMeshes;

	/**
	 * Per surface name, the overrides of the surface's output settings, as SetSurfaceOutputSettings after Initialize, but the maps are
	 * made once at their final size and format. Unknown surfaces are ignored.
	 */
	UPROPERTY(EditAnywhere, Category = "CharacterEdit|Tattoo Builder")
	TMap<FName, FCharacterTattooBuilderOutputSettings> SurfaceOutputSettings;
};

/** The material instances a surface's maps are bound to and the parameters they go to (SetSurfaceMaterials). */
USTRUCT()
struct FCharacterTattooBuilderSurfaceMaterials
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<TWeakObjectPtr<UMaterialInstanceDynamic>> Materials;

	UPROPERTY()
	FCharacterTattooBuilderMaterialBinding Binding;
};

/** GPU objects created and buffers uploaded by a tattoo tool session so far (UCharacterEditTattooBuilderTool::GetResourceCounters). */
struct FCharacterTattooBuilderResourceCounters
{
	/** GPU picker: readbacks and timestamp queries created (recycled between picks); 0 with the CPU picker. */
	uint64 PickReadbacksCreated = 0;
	uint64 PickQueriesCreated = 0;
	/** GPU compositor: stamp input buffers uploaded (patches, occluders, triangle lists, surface geometry) and their bytes; 0 with the CPU compositor. */
	uint64 BufferUploads = 0;
	uint64 BufferUploadBytes = 0;
	/** New stamp projections whose occluders were shared with an earlier projection of the same content (no upload). */
	uint64 OccludersShared = 0;
};

/**
 * The tattoo tool model. Owns the committed and working FCharacterTattooBuilderState, the selection, and the realtime
 * Face/Body output render targets. Composites through ICharacterTattooBuilderCompositor and binds the outputs onto the
 * host-supplied surface MIDs.
 *
 * State (UCharacterEditToolBase contract): edits touch the working copy; commits snapshot the committed copy via Modify()
 * inside a transaction (editor only). Every commit and every undo/redo fires OnCommitted; the host persists GetState().
 * Target-optional: works without materials (scripts, tests, -game); SetSurfaceMaterials attaches them.
 */
UCLASS(MinimalAPI, Transient, meta = (PythonType))
class UCharacterEditTattooBuilderTool 
	: public UCharacterEditToolBase
	, public FTickableGameObject
{
	GENERATED_BODY()

public:
	/** Native: fired on the game thread after a GPU update of the maps has landed (Revision = state revision). */
	TMulticastDelegate<void(int64 /*Revision*/)> OnOutputsUpdatedNative;

	/** Scripts: same as OnOutputsUpdatedNative (the preview-ready event). */
	UPROPERTY(meta = (PythonReadOnly))
	FOnCharacterTattooBuilderOutputsUpdated OnOutputsUpdated;

	UPROPERTY(meta = (PythonReadOnly))
	FOnCharacterTattooBuilderSelectionChanged OnSelectionChanged;

	/** Native: same as OnSelectionChanged (selected layer, active surface), for views that would otherwise poll. */
	TMulticastDelegate<void(const FGuid& /*LayerId*/, FName /*ActiveSurface*/)> OnSelectionChangedNative;

	// ---------------- Lifecycle (host) ----------------

	/** Seeds config and state; creates the output render targets. Applies nothing until SetSurfaceMaterials. Call once. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API void Initialize(const FCharacterTattooBuilderToolInitParams& InParams);

	/**
	 * Attaches the MIDs that receive Surface's maps and the parameters they are written to (the appearance's tattoo builder
	 * mapping); an empty array detaches. Held weakly; call again whenever the host recreates the MIDs or changes appearance.
	 * Binds immediately.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API void SetSurfaceMaterials(FName InSurface, const TArray<UMaterialInstanceDynamic*>& InMaterials, const FCharacterTattooBuilderMaterialBinding& InBinding);

	/**
	 * The overrides of InSurface's output settings (the appearance's tattoo builder mapping, like SetSurfaceMaterials). When the
	 * resulting size or format changes, the surface's live maps are made again, rebound to its materials and composited in full.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API void SetSurfaceOutputSettings(FName InSurface, const FCharacterTattooBuilderOutputSettings& InSettings);

	/** The size, in pixels, of InSurface's maps: its config value or the override (SetSurfaceOutputSettings); 0 for an unknown surface. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API int32 GetSurfaceOutputResolution(FName InSurface) const;

	/** The format of InSurface's maps: its config value or the override (SetSurfaceOutputSettings), before any RHI fallback. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API ECharacterTattooBuilderOutputFormat GetSurfaceOutputFormat(FName InSurface) const;

	/**
	 * Host: the generated skeletal mesh of InSurface (e.g. the character's face/body). Its LOD0 bind-pose positions replace the
	 * surface data's reference positions for projection when the topology matches; otherwise the reference geometry is used
	 * and IsSupported's reason mentions it. Null detaches (reference geometry). Held weakly; call again after regeneration.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API bool SetSurfaceMesh(FName InSurface, USkeletalMesh* InMesh, FText& OutError);
	/** Native: the host-generated mesh of InSurface (SetSurfaceMesh), null when none was set or it is gone. Hosts' wiring tests read it. */
	UE_API TWeakObjectPtr<USkeletalMesh> GetSurfaceMesh(FName InSurface) const;

	/**
	 * How the surface data of InSurface is bound to its SetSurfaceMesh mesh's render vertices (the render order is resolved from
	 * UV0 + topology; another DDC producer may order the same mesh differently). True when bound: bOutIdentity = the stored order,
	 * OutRemappedVertices = vertices found elsewhere, OutTriangles = surface triangles matched. False (OutInfo = why) without a mesh or
	 * when the topology differs.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API bool GetSurfaceBindingInfo(FName InSurface, bool& bOutIdentity, int32& OutRemappedVertices, int32& OutTriangles, FText& OutInfo) const;

	/**
	 * The render binding GetSurfaceBindingInfo describes, per surface-data vertex of InSurface: the render vertex of its SetSurfaceMesh
	 * mesh's LOD. Read live render data of the surface data's vertices through it, never through the stored RenderVertexIndices
	 * (one DDC producer's order). False (OutInfo = why, OutRenderVertexOfVertex empty) when the surface has no bound live mesh.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API bool GetSurfaceRenderVertices(FName InSurface, TArray<int32>& OutRenderVertexOfVertex, FText& OutInfo) const;

	/** Changes the body (selects surface data); re-composites. Unsupported body: maps cleared, IsSupported() false. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API bool SetBody(FName InBodyId, FText& OutError);

	/** The current body id (selects the surface data); NAME_None before Initialize or when the host gave none. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	FName GetBodyId() const { return BodyId; }

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Lifecycle")
	UE_API bool IsSupported(FText& OutReason) const;

	/** Releases render targets and MID bindings (restores the inactive binding), cancels jobs. Host calls on teardown. */
	UE_API virtual void Shutdown() override;

	// ---------------- Config / presets / artwork ----------------

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Config")
	UE_API UCharacterTattooBuilderConfig* GetConfig() const;

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Config")
	UE_API TArray<FCharacterTattooBuilderSurfaceConfig> GetSurfaces() const;

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Presets")
	UE_API TArray<FCharacterTattooBuilderTag> GetTags() const;

	/** Presets tagged InTag in config order; NAME_None = all. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Presets")
	UE_API TArray<FCharacterTattooBuilderPreset> GetPresets(FName InTag = NAME_None) const;

	/**
	 * Library thumbnail of InArtwork (made on the GPU): a new transient InSize x InSize sRGB render
	 * target with the artwork letterboxed by aspect and area-filtered in linear light by the thumbnail compute pass. Authoring scripts
	 * save it as Preset.Thumbnail (RenderingLibrary.convert_render_target_to_texture2d_editor_only). Null with OutError without a
	 * renderer or when the artwork has no GPU resource.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Artwork")
	static UE_API UTextureRenderTarget2D* MakeArtworkThumbnail(UTexture2D* InArtwork, int32 InSize, FText& OutError);

	// ---------------- Layers: queries ----------------

	/** Working layers, bottom to top. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API TArray<FCharacterTattooBuilderLayer> GetLayers() const;

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API bool GetLayer(const FGuid& InLayerId, FCharacterTattooBuilderLayer& OutLayer) const;

	/** Index in the stack, or INDEX_NONE. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API int32 GetLayerIndex(const FGuid& InLayerId) const;

	/** Layers of the working state that are kept but not rendered on the current body, with the reason (UV guard, stamp issues). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API TArray<FCharacterTattooBuilderLayerIssue> GetLayerIssues() const;

	/** The issue of one layer (Issue == None when it renders). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API FCharacterTattooBuilderLayerIssue GetLayerIssue(const FGuid& InLayerId) const;

	// ---------------- Layers: structural edits (commit; one undo entry each, or batched) ----------------

	/**
	 * Adds a UV layer on top. Height is width * texture aspect when bInMatchTextureAspect. Refuses: unknown surface,
	 * null/virtual-texture artwork, non-finite values, size outside limits, MaxLayers reached. Returns the new Id (invalid on failure).
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API FGuid AddUVLayer(UTexture2D* InArtwork, const FCharacterTattooBuilderUVPlacement& InPlacement, bool bInMatchTextureAspect, FText& OutError);

	/** Adds a UV layer from a config preset at InCenter on InSurface with the preset defaults. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API FGuid AddPresetLayer(FName InPresetId, FName InSurface, FVector2D InCenter, FText& OutError);

	/** Adds a stamp at an anchor. Depth from the config rule when InDepthCm <= 0. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API FGuid AddStamp(UTexture2D* InArtwork, const FCharacterTattooBuilderSurfaceAnchor& InAnchor, FVector2D InSizeCm, float InRotationDegrees, float InDepthCm, FText& OutError);

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API bool RemoveLayer(const FGuid& InLayerId, FText& OutError);

	/** Copies the layer above itself with a new Id (UV: + Limits.DuplicateUVOffset). Returns the new Id. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API FGuid DuplicateLayer(const FGuid& InLayerId, FText& OutError);

	/** Moves to InNewIndex (clamped to [0, Num-1]). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API bool MoveLayer(const FGuid& InLayerId, int32 InNewIndex, FText& OutError);

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layers")
	UE_API bool RenameLayer(const FGuid& InLayerId, const FString& InName, FText& OutError);

	// ---------------- Layer properties (commit) ----------------

	/** UV layers: new placement (surface may change: moves the layer to another surface). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool SetUVPlacement(const FGuid& InLayerId, const FCharacterTattooBuilderUVPlacement& InPlacement, FText& OutError);

	/** Stamps: size/rotation/depth/min facing (anchor unchanged). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool SetStampTransform(const FGuid& InLayerId, FVector2D InSizeCm, float InRotationDegrees, float InDepthCm, FText& OutError);

	/** Stamps: new anchor (move on the skin). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool SetStampAnchor(const FGuid& InLayerId, const FCharacterTattooBuilderSurfaceAnchor& InAnchor, FText& OutError);

	/** W/S: UV = size × factor about the centre (HandleUVSizeRange); stamp = size × factor ratio-clamped (HandleStampSizeRangeCm), depth by the rule. One commit. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool ScaleLayer(const FGuid& InLayerId, float InFactor, FText& OutError);

	/** A/D: adds InDeltaDegrees to the layer rotation (UV clockwise on the canvas, stamp CCW in the projector frame). One commit. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool RotateLayer(const FGuid& InLayerId, float InDeltaDegrees, FText& OutError);

	/**
	 * Arrow keys: moves the layer by InOffset as seen (+X right, +Y up). UV layers: atlas units on the canvas. Stamps: cm on the skin as
	 * seen from outside along the anchor normal, in the upright anchor frame (not the stamp rotation); the moved point is projected back
	 * onto the skin and may cross into another surface over a seam. One commit.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool NudgeLayer(const FGuid& InLayerId, FVector2D InOffset, FText& OutError);

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool SetLayerOpacity(const FGuid& InLayerId, float InOpacity, FText& OutError);

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool SetLayerVisible(const FGuid& InLayerId, bool bInVisible, FText& OutError);

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool SetAspectLocked(const FGuid& InLayerId, bool bInLocked, FText& OutError);

	/** Replaces the artwork (UV: keeps width, height follows aspect when locked). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool SetLayerTexture(const FGuid& InLayerId, UTexture2D* InArtwork, FText& OutError);

	/** Replaces a whole layer (same Id). For scripts that edit structs; validated like the specific setters. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool SetLayer(const FCharacterTattooBuilderLayer& InLayer, FText& OutError);

	/**
	 * Converts a layer to InKind in place (same Id, name, artwork, opacity and stack position), keeping where it sits and how big it looks on the
	 * skin: UV -> stamp anchors at the UV centre, stamp -> UV maps the anchor back to the anchor surface's authoring UV. Sizes are clamped to the
	 * handle ranges; a mirrored UV island can't be kept by a stamp. Converting to the current kind is a no-op.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Layer Properties")
	UE_API bool ConvertLayer(const FGuid& InLayerId, ECharacterTattooBuilderLayerKind InKind, FText& OutError);

	// ---------------- Live (gesture) edits: no transaction, maps update ----------------

	/** Live layer replacement while dragging (canvas/viewport). Validated; refused values leave the working state. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Live")
	UE_API bool PreviewLayer(const FCharacterTattooBuilderLayer& InLayer, FText& OutError);

	/** Commits the working state as one undoable edit (no-op when unchanged). InDescription labels the transaction. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Live")
	UE_API void Commit(const FText& InDescription);

	/** Drops uncommitted live edits (working = committed). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Live")
	UE_API void CancelPreview();

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Live")
	UE_API bool HasUncommittedChanges() const;

	// ---------------- Batching ----------------

	/** Opens a batch: committing setters inside it record into one undo entry, committed at EndEdit. Nests (counted). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Transactions")
	UE_API void BeginEdit(const FText& InDescription);

	/** Closes the batch; at depth 0 commits the working state once. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Transactions")
	UE_API void EndEdit();

	/** True while a batch (BeginEdit) is open. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Transactions")
	UE_API bool IsEditing() const;

	/**
	 * Closes every open batch level and commits, as the final EndEdit would. For hosts that must persist the edits before releasing
	 * the tool (Shutdown commits too, but by then the host may no longer accept the commit). No-op without an open batch.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Transactions")
	UE_API void CommitOpenEdit();

	// ---------------- Selection / view (transient, not undone) ----------------

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Selection")
	UE_API FGuid GetSelectedLayer() const;

	/** Invalid Guid clears. Selecting a UV layer also makes its surface active. Fires OnSelectionChanged. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Selection")
	UE_API bool SetSelectedLayer(const FGuid& InLayerId, FText& OutError);

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Selection")
	UE_API FName GetActiveSurface() const;

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Selection")
	UE_API bool SetActiveSurface(FName InSurface, FText& OutError);

	/** Topmost UV layer of InSurface containing InUV (rotation-aware), for canvas picking. Invalid when none. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Selection")
	UE_API FGuid FindUVLayerAt(FName InSurface, FVector2D InUV) const;

	// ---------------- Placement helpers: tracing and anchors ----------------

	/**
	 * Traces the skin with the picker (Quality.PickerBackend), nearest hit over all surfaces. With skin components (SetSkinComponents):
	 * the posed skin in world space. Without: the reference pose in reference space (component transform = identity), bPosed = false.
	 * In -game without CPU skin weights: the GPU backend if available, else the reference pose (bPosed = false, one-time warning).
	 * UV = the hit's authoring UV; LayerId = the topmost stamp whose cached patch covers the hit triangle, else the topmost UV layer of
	 * that surface containing the UV (FindUVLayerAt). Works without a viewport.
	 * Blocking: answers on the current pose and waits for the picker (the GPU backend flushes the render thread and waits for the
	 * GPU). For scripts and tests; interactive code (hover, drag, drop) uses TraceSkinLatest or the picker's latest-result Pick.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Placement")
	UE_API FCharacterTattooBuilderSurfaceHit TraceSkin(FVector InWorldOrigin, FVector InWorldDirection) const;

	/**
	 * Native, interactive: TraceSkin on the newest published posed positions (ICharacterTattooBuilderPicker::PickLatestPose), never
	 * waiting for the GPU. Same hit contents as TraceSkin. False when no posed positions are published yet (OutHit = miss); the
	 * caller may then fall back to TraceSkin once.
	 */
	UE_API bool TraceSkinLatest(FVector InWorldOrigin, FVector InWorldDirection, FCharacterTattooBuilderSurfaceHit& OutHit) const;

	/** Native: fills the authoring UV and the layer under the hit of a picker hit (Pick / PickLatestPose), as TraceSkin does. */
	UE_API FCharacterTattooBuilderSurfaceHit ResolveSkinHit(const FCharacterTattooBuilderSurfaceHit& InPickerHit) const;

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Placement")
	UE_API bool MakeAnchorFromUV(FName InSurface, FVector2D InUV, FCharacterTattooBuilderSurfaceAnchor& OutAnchor, FText& OutError) const;

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Placement")
	UE_API bool MakeAnchorFromSurfacePoint(FName InSurface, int32 InTriangle, FVector InBarycentric, FCharacterTattooBuilderSurfaceAnchor& OutAnchor, FText& OutError) const;

	/** Posed skin component used by TraceSkin / hover (host-supplied, weak). */
	UE_API void SetSkinComponents(const TMap<FName, TWeakObjectPtr<class USkinnedMeshComponent>>& InComponentsBySurface);
	/** Native: the host skin components per surface (SetSkinComponents); the ITF visibility gate and the projector ghost read them. */
	const TMap<FName, TWeakObjectPtr<USkinnedMeshComponent>>& GetSkinComponents() const { return SkinComponents; }

	// ---------------- Placement helpers: frames, footprints, previews ----------------

	/**
	 * Anchor for a trace hit (TraceSkin / viewport). bInContinueFrame: the right axis follows the upright-frame history
	 * (prototype UprightFrames: transport from the previous anchor, pole recovery); false = single-sample upright rule.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Placement")
	UE_API bool MakeAnchorFromHit(const FCharacterTattooBuilderSurfaceHit& InHit, bool bInContinueFrame, FCharacterTattooBuilderSurfaceAnchor& OutAnchor, FText& OutError);

	/** Clears the upright-frame history; with a valid InSeed the history continues from it (resume a saved stamp). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Placement")
	UE_API void ResetAnchorFrame(const FCharacterTattooBuilderSurfaceAnchor& InSeed);

	/** Coverage of the visible stamps on InSurface's canvas (stamp footprints). False while projections are pending (OutFootprints = ready ones). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Placement")
	UE_API bool GetStampFootprints(FName InSurface, TArray<FCharacterTattooBuilderStampFootprint>& OutFootprints) const;

	/** Native: posed ghost mesh of a stamp (hover/drag preview), world space. */
	struct FStampPreviewMesh
	{
		/** 3 per triangle, posed + normal * Viewport.GhostSurfaceOffsetCm. */
		TArray<FVector3f> Positions;
		TArray<FVector3f> Normals;
		TArray<FVector2f> ArtworkUVs;

		TArray<float> Facing;

		/** Projection key the mesh was built from (ghost keeps the last compatible mesh while a newer one computes). */
		FString Key;

		uint64 PoseKey = 0;
	};

	/**
	 * Native: posed preview mesh of InStampLayer (not necessarily in the state: hover ghost / drag). Launches the projection
	 * when missing (latest wins per InPreviewSlot) and returns the newest ready mesh for that slot, or false.
	 */
	UE_API bool GetStampPreviewMesh(FName InPreviewSlot, const FCharacterTattooBuilderLayer& InStampLayer, FStampPreviewMesh& OutMesh);
	/** Native: why the newest projection of InPreviewSlot failed (its mesh was cleared); empty when it succeeded or is pending. */
	UE_API FText GetLastPreviewError(FName InPreviewSlot) const;
	/** Native: a preview mesh became ready (slot). */
	TMulticastDelegate<void(FName /*PreviewSlot*/)> OnStampPreviewReadyNative;

	// ---------------- Output ----------------

	/** Requests a map update of the working state now (Auto update does this on every change). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	UE_API void RequestUpdate();

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	UE_API bool IsBusy() const;

	/** Blocks until submitted updates landed (flushes rendering). For scripts/tests. False on timeout. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	UE_API bool WaitForIdle(float InTimeoutSeconds = 10.f);

	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	UE_API bool IsAutoUpdate() const;

	/** Session option, not saved/undone (the Auto update toggle). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	UE_API void SetAutoUpdate(bool bInAutoUpdate);

	/** Current realtime maps per surface. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	UE_API TArray<FCharacterTattooBuilderSurfaceOutput> GetOutputs() const;

	/**
	 * Composites the committed state at InResolution (0 = each surface's GetSurfaceOutputResolution) into new transient render targets,
	 * synchronously (flushes). For Assembly and tier 2/3. OutOutputs keyed by surface. Like the live maps, layers with an issue on this
	 * body (ambiguous UV overlap, failed or unresolved stamp) are left out: call ValidateForAssembly first to refuse such a state
	 * instead (GenerateOutputsForState does).
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	UE_API bool GenerateOutputs(int32 InResolution, UObject* InOuter, TArray<FCharacterTattooBuilderSurfaceOutput>& OutOutputs, FText& OutError);

	/** Assembly check: committed state valid, body supported, artwork loadable, no unresolved stamps. Never stale (maps come from the recipe). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	UE_API bool ValidateForAssembly(FText& OutReason) const;

	/**
	 * Assembly (tier 1): composites InRequest.State without a live tool, synchronously, after the same checks as
	 * ValidateForAssembly. OutOutputs keyed by surface; render targets outered to InRequest.Outer. Runtime-safe.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	static UE_API bool GenerateOutputsForState(const FCharacterTattooBuilderOfflineRequest& InRequest, TArray<FCharacterTattooBuilderSurfaceOutput>& OutOutputs, FText& OutError);

	/** The checks of GenerateOutputsForState without generating (body support, artwork, layer issues incl. stamps). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Output")
	static UE_API bool ValidateStateForAssembly(const FCharacterTattooBuilderOfflineRequest& InRequest, FText& OutReason);

	// ---------------- State I/O ----------------

	/** Committed state (host persists this on OnCommitted). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|State")
	UE_API FCharacterTattooBuilderState GetState() const;

	/** Working state including live edits. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|State")
	UE_API FCharacterTattooBuilderState GetWorkingState() const;

	/** Host restore (open/SyncToolsFromAsset): replaces committed + working, no transaction, no OnCommitted. */
	UE_API void RestoreState(const FCharacterTattooBuilderState& InState);

	/** Scripts: replaces the state as one undoable, validated edit (fires OnCommitted). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|State")
	UE_API bool SetState(const FCharacterTattooBuilderState& InState, FText& OutError);

	// ---------------- Viewport conveniences ----------------

	/**
	 * Requests the host to hide the outfit (viewport only, not saved, not undone). Forwards to the host service with requester =
	 * the tool name; refused when !Config->Viewport.bAllowHideOutfit or without a service. Shutdown releases the tool's request.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Viewport")
	UE_API bool SetWardrobeHidden(bool bInHidden, FText& OutError);

	/** The host service's state (false without a service). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Viewport")
	UE_API bool IsWardrobeHidden() const;

	/**
	 * True while this tool holds its own hide request (SetWardrobeHidden(true) not yet released). Unlike IsWardrobeHidden, other requesters
	 * of the host service don't count: UI toggles and session restores act on this, so they never add or drop another requester's hide.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Viewport")
	UE_API bool IsWardrobeHiddenByTool() const;

	/** Host: the outfit visibility service (the host's editor actor). Null detaches (SetWardrobeHidden then fails). */
	UE_API void SetWardrobeVisibility(TScriptInterface<ICharacterEditWardrobeVisibility> InService);

	/** False when no host service or nothing to hide. */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Viewport")
	UE_API bool CanHideWardrobe() const;

	/**
	 * Why the last refused call of this tool failed (empty after a call that succeeded). Scripts: UE Python returns None for a
	 * refused bool/FGuid call and drops OutError, so read the reason here.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Scripting")
	UE_API FText GetLastError() const;

	/** Forces a compositor backend ("CPU"/"GPU") for this session (CPU-vs-GPU measurements, tests, scripts). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Scripting")
	UE_API bool SetCompositorBackend(ECharacterTattooBuilderBackend InBackend, FText& OutError);

	/**
	 * Forces a picker backend for this session instead of Quality.PickerBackend (benchmarks, tests, scripts). A GPU
	 * request without a renderer falls back to CPU and says so in OutError (the call still succeeds).
	 */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Scripting")
	UE_API bool SetPickerBackend(ECharacterTattooBuilderBackend InBackend, FText& OutError);

	/** Native: the picker (ITF hover uses the latest-result query). Null before Initialize and after Shutdown. */
	UE_API ICharacterTattooBuilderPicker* GetPicker() const;

	/**
	 * Native (tests, benchmarks): what the current picker and compositor created and uploaded so far. Counters restart with a new
	 * backend (SetPickerBackend / SetCompositorBackend); compare deltas. Flushes rendering commands.
	 */
	UE_API FCharacterTattooBuilderResourceCounters GetResourceCounters() const;

	/** State revision: increments on every working change; outputs report the revision they show (OnOutputsUpdated). */
	UFUNCTION(meta = (PythonCallable), Category = "CharacterEdit|Tattoo Builder|Scripting")
	UE_API int64 GetRevision() const;

	//~Begin FTickableGameObject interface (coalesced update submission, completion polling)
	UE_API virtual void Tick(float DeltaTime) override;
	UE_API virtual ETickableTickType GetTickableTickType() const override;
	UE_API virtual bool IsTickable() const override;
	UE_API virtual bool IsTickableInEditor() const override;
	UE_API virtual TStatId GetStatId() const override;
	//~End FTickableGameObject interface

	//~Begin UObject interface
	/**
	 * Tool destroyed without Shutdown (GC): an open batch is dropped (its transaction cancelled, nothing committed, no OnCommitted)
	 * and running projections and viewport jobs are cancelled.
	 */
	UE_API virtual void BeginDestroy() override;
	//~End UObject interface

protected:
	//~Begin UCharacterEditToolBase interface
	/** working = committed, prune selection, RequestUpdate. Base fires OnCommitted after. */
	UE_API virtual void ReconcileAfterUndo() override;
	//~End UCharacterEditToolBase interface

private:
	/** Validates InState against config limits; OutError names the layer and field. */
	bool ValidateAgainstConfig(const FCharacterTattooBuilderState& InState, FText& OutError) const;
	/** Applies a working change: revision++, NotifyChanged, schedule update. */
	void ApplyWorking(FCharacterTattooBuilderState&& InState);
	/** Commits when not batching (transaction + Modify + NotifyCommitted). */
	void CommitIfNotBatching(const FText& InDescription);
	void BindSurfaceMaterials(FName InSurface);
	void SubmitUpdate();
	/** After a composite with partially streamed artwork: requests the full-quality update once every composited artwork is ready. */
	void RequestFullQualityArtworkUpdate();
	/** Advances the texture compiler and the streamer for artwork that is not ready, for waits that block the game thread. */
	void PumpArtworkStreaming() const;
	/** Whether InLayer of the working state is composited (it contributes and has no layer issue) with artwork that is not ready yet. */
	bool IsWaitingForArtwork(const FCharacterTattooBuilderLayer& InLayer) const;

	/** InSurface's output settings with its overrides (SurfaceOutputSettings). */
	ECharacterTattooBuilderResolution GetOutputTextureResolution(const FCharacterTattooBuilderSurfaceConfig& InSurface) const;
	ECharacterTattooBuilderOutputFormat GetOutputFormat(const FCharacterTattooBuilderSurfaceConfig& InSurface) const;

	/** Takes the asset lock for a script-facing edit when the tool is attached; refuses after Shutdown. */
	bool BeginToolOperation(const TCHAR* InOperationName, FCharacterEditOperation& OutOperation, FText& OutError) const;
	/** Validates one layer against the structural rules and the config limits; OutError names the layer and field. */
	bool ValidateLayer(const FCharacterTattooBuilderLayer& InLayer, FText& OutError) const;
	/** InLayer as a stamp (ConvertLayer); false with OutError when the UV centre is off the skin. */
	bool MakeStampFromUVLayer(const FCharacterTattooBuilderLayer& InLayer, FCharacterTattooBuilderLayer& OutLayer, FText& OutError);
	/** InLayer as a UV layer (ConvertLayer); false with OutError when the anchor has no authoring UV. */
	bool MakeUVLayerFromStamp(const FCharacterTattooBuilderLayer& InLayer, FCharacterTattooBuilderLayer& OutLayer, FText& OutError);
	/** Shared body of the committing setters: lock, edit a copy of the working state, validate, apply, commit. */
	bool ApplyEdit(const TCHAR* InOperationName, const FText& InDescription, TFunctionRef<bool(FCharacterTattooBuilderState&, FText&)> InEdit, FText& OutError);
	/** Selects without validation and fires OnSelectionChanged when the selection or the active surface changed. */
	void SelectLayerInternal(const FGuid& InLayerId);
	/** Why InSurface can't render for the current body (empty when it can). */
	FText GetSurfaceUnavailableReason(const FCharacterTattooBuilderSurfaceConfig& InSurface) const;
	/** ValidateForAssembly for maps generated at InResolution (GenerateOutputs; 0 = each surface's map size): the UV guard samples at that size. */
	bool ValidateForAssemblyAt(int32 InResolution, FText& OutReason) const;
	/**
	 * Builds the composite request of InState into InTargets (one per config surface) at InResolution, with UV layers and the cached
	 * stamp projections in stack order. OutSurfaceKeys gets the dirty key of every surface (same order as InTargets). False when
	 * artwork is not resident yet.
	 */
	bool BuildRequest(const FCharacterTattooBuilderState& InState, TConstArrayView<FCharacterTattooBuilderSurfaceOutput> InTargets,
		FCharacterTattooBuilderCompositeRequest& OutRequest, TArray<bool>& OutHasContent, TArray<uint64>& OutSurfaceKeys, bool bInForceResident) const;
	/** Completion of a submitted request: InHasContent holds the surfaces that request contained (completions map by surface name). */
	void HandleCompositeDone(int64 InRevision, TMap<FName, bool> InHasContent, bool bInSucceeded = true);
	/** Recomputes LayerIssues for the working state on the current body (UV guard and stamp issues). */
	void RefreshLayerIssues();
	/** Rebuilds the skin snapshot (surface views, seams) after SetBody / SetSurfaceMesh / config change; bumps SnapshotRevision. */
	void RebuildSkinSnapshot();
	/**
	 * Makes sure every contributing, resolved stamp of InState has a cached projection (or a recorded failure): launches the missing
	 * ones off the game thread (latest wins per layer), or projects them inline when bInSynchronous. False = projections pending.
	 */
	bool ResolveStamps(const FCharacterTattooBuilderState& InState, bool bInSynchronous);
	/** Game thread: applies a finished projection job when the snapshot revision and the layer's key still match. */
	void HandleProjectionDone(uint64 InJobId);
	/** Game thread: applies the projection jobs that finished since the last call. */
	void DrainProjections();
	/** Remembers InError as GetLastError() (empty = success) and returns it. */
	const FText& SetLastError(const FText& InError) const;
	/** Recreates the picker over the current surfaces, snapshot and skin components (SetBody, SetSurfaceMesh, SetSkinComponents, RebuildSkinSnapshot). */
	void RebuildPicker();

	/** Committed; transactional (undo snapshots it). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State")
	FCharacterTattooBuilderState State;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	FCharacterTattooBuilderState WorkingState;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TObjectPtr<UCharacterTattooBuilderConfig> Config;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TArray<FCharacterTattooBuilderSurfaceOutput> Outputs;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	FGuid SelectedLayer;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	FName ActiveSurface;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	FName BodyId;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	bool bAutoUpdate = true;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TMap<FName, FCharacterTattooBuilderSurfaceMaterials> SurfaceMaterials;

	/** Overrides of the surfaces' output settings by surface name (SetSurfaceOutputSettings); missing = the config's. */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TMap<FName, FCharacterTattooBuilderOutputSettings> SurfaceOutputSettings;

	TSharedPtr<ICharacterTattooBuilderCompositor> Compositor;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	int64 WorkingRevision = 0;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	int64 SubmittedRevision = 0;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	int64 CompletedRevision = 0;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	int32 EditDepth = 0;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	FText BatchDescription;

	/** Set by Shutdown(): edits are refused and nothing ticks. */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	bool bShutdown = false;

	/** FCharacterTattooBuilderToolInitParams::bOfflineGeneration: no live targets, realtime composites or picker. */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	bool bOfflineGeneration = false;

	/** Explicit RequestUpdate() (submits even when auto update is off). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	bool bUpdateRequested = false;

	/** FPlatformTime::Seconds() of the last working change (AutoUpdateDebounceSeconds). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	double LastChangeSeconds = 0.0;

	/** "<MID path>" entries already reported for missing binding parameters (Verbose, once per MID). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TSet<FString> LoggedMissingParameterMaterials;

	/** Working-state layers kept but not rendered on the current body, by layer id (RefreshLayerIssues). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TMap<FGuid, FCharacterTattooBuilderLayerIssue> LayerIssues;

	/** Host-generated skeletal mesh per surface (SetSurfaceMesh), weak. */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TMap<FName, TWeakObjectPtr<USkeletalMesh>> SurfaceMeshes;
	/** Immutable skin view shared with projection tasks. */
	TSharedPtr<const struct FCharacterTattooBuilderSkinSnapshot> SkinSnapshot;
	TSharedPtr<class FCharacterTattooBuilderProjectionCache> ProjectionCache;

	/** Per surface: dirty key of the last submitted contributions (skips unchanged surfaces). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TMap<FName, uint64> SubmittedSurfaceKeys;

	/** Incremented by RebuildSkinSnapshot; projection results of an older snapshot are dropped. */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	uint64 SnapshotRevision = 0;

	/** FCharacterTattooBuilderSurfaceRequest::TargetGeneration of the live outputs: incremented whenever they may hold content the compositor did not write. */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	uint64 TargetGeneration = 0;

	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	int32 PendingProjections = 0;
	/** Projection jobs, failures, live geometry and skin masks of the stamps, shared with projection tasks. */
	TSharedPtr<FCharacterTattooBuilderStampRuntime> StampRuntime;

	/** GFrameCounter when the open batch began (a batch left open past its frame is closed by Tick). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	uint64 BatchFrame = 0;

	/** FPlatformTime::Seconds() since which an update waits for artwork streaming (0 = not waiting). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	double ArtworkWaitStartSeconds = 0.0;

	/** The last submission used artwork that was not fully streamed in; recomposite when it is. */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	bool bSubmittedPartialArtwork = false;

	/** Reason of the last refused call (GetLastError). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	mutable FText LastError;

	/** Skin picker: Quality.PickerBackend or SetPickerBackend. */
	TSharedPtr<ICharacterTattooBuilderPicker> Picker;

	/** Host skin components per surface (SetSkinComponents), weak. */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TMap<FName, TWeakObjectPtr<USkinnedMeshComponent>> SkinComponents;
	/** Upright-frame history of MakeAnchorFromHit (one per tool, spans every surface). */
	TUniquePtr<FCharacterTattooBuilderUprightFrames> UprightFrames;
	/** Stamp footprints on the canvases, shared with projection tasks. */
	TSharedPtr<FCharacterTattooBuilderFootprintCache> FootprintCache;
	/** Newest ready preview mesh per slot (GetStampPreviewMesh). */
	TMap<FName, FStampPreviewMesh> PreviewMeshes;

	/** Projection key in flight per slot (latest wins). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TMap<FName, FString> PendingPreviewKeys;

	/** Error of the newest failed projection per slot (GetLastPreviewError). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	TMap<FName, FText> PreviewErrors;
	/** Viewport-model jobs and caches (preview projections, footprint work), shared with tasks; defined by the tool .cpp. */
	TSharedPtr<FCharacterTattooBuilderViewportRuntime> ViewportRuntime;
	/** Host outfit visibility service (SetWardrobeVisibility). */
	TWeakInterfacePtr<ICharacterEditWardrobeVisibility> WardrobeVisibility;

	/** The tool holds a hide request on WardrobeVisibility (released by SetWardrobeHidden(false) and Shutdown). */
	UPROPERTY(VisibleAnywhere, Category = "CharacterEdit|Tattoo Builder|State", Transient, NonTransactional)
	bool bWardrobeHiddenByTool = false;
#if WITH_EDITOR
	/** Shared pointer so the public header needs no FScopedTransaction definition (UnrealEd). */
	TSharedPtr<FScopedTransaction> BatchTransaction;
#endif
};

#undef UE_API
