// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "InstancedStaticMeshDelegates.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "LandscapeProxy.h"
#include "LandscapeHeightfieldCollisionComponent.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "RenderingThread.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "GridSampleGrassComponent.h"
#include "CoreGlobals.h"
#include "GridSampleGrassExclusionComponent.h"
#include "GridSampleGrassPreset.h"
#include "GridSampleGrassRenderer.h"
#include "GridSampleGrassRingDetails.h"
#include "GridSampleGrassSceneProxy.h"
#include "GridSampleGrassSettings.h"
#include "ShaderCore.h"

#if WITH_EDITOR
#include "ComponentVisualizer.h"
#include "Editor/UnrealEdEngine.h"
#include "EditorViewportClient.h"
#include "GameFramework/Actor.h"
#include "GridSampleGrassExclusion.h"
#include "InputCoreTypes.h"
#include "SceneManagement.h"
#include "Selection.h"
#include "UnrealEdGlobals.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "IDetailCustomization.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "PropertyCustomizationHelpers.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "ScopedTransaction.h"
#include "TimerManager.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Components/SplineComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "LandscapeSubsystem.h"
#include "Misc/TransactionObjectEvent.h"
#include "PhysicsEngine/BodySetup.h"
#include "UObject/UnrealType.h"
#endif

static TAutoConsoleVariable<int32> CVarGridSampleGrass(
	TEXT("r.GridSampleGrass"),
	0,
	TEXT("Enables the grid sample grass rendering technique.\n")
	TEXT(" 0: off (default)\n")
	TEXT(" 1: on"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarGridSampleGrassQuality(
	TEXT("r.GridSampleGrass.Quality"),
	3,
	TEXT("Quality level for grid sample grass (0=lowest .. 3=highest). Scales grid resolution, ring distances, bin capacities and impostor atlas resolution, and demotes every clump ring one blade-detail step on the lower tiers. Applied live: grass components re-register when it changes."),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarGridSampleGrassMaxTrianglesPerBlade(
	TEXT("r.GridSampleGrass.MaxTrianglesPerBlade"),
	0,
	TEXT("Caps each field's Max Triangles Per Blade. The quality level then scales the capped value, so a cap of 8 gives 8 at full quality and 4 where the level halves triangles. 0 adds no cap. Clamped to 1 to 32. Applied live: grass components re-register when it changes."),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarGridSampleGrassDensityScale(
	TEXT("r.GridSampleGrass.DensityScale"),
	1.0f,
	TEXT("Global density multiplier for grid sample grass instances, 0..1. Values above 1 are clamped: bin capacities are sized for full density, so the scale can only thin."),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarGridSampleGrassDeformation(
	TEXT("r.GridSampleGrass.Deformation"),
	1,
	TEXT("Grass deformation from interactors."),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarGridSampleGrassDeformationScale(
	TEXT("r.GridSampleGrass.DeformationScale"),
	1.0f,
	TEXT("Multiplier on how far deformation bends the grass (bend reach and height loss). 0 keeps deformed grass upright, 1 = as authored."),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarGridSampleGrassDeformationRecoverySeconds(
	TEXT("r.GridSampleGrass.DeformationRecoverySeconds"),
	-1.0f,
	TEXT("Overrides how long deformed grass takes to stand back up, in seconds.\n")
	TEXT(" <= 0: use the component's authored RecoverySeconds (default)\n")
	TEXT(" > 0: global override, applied live"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarGridSampleGrassSkipOutOfReach(
	TEXT("r.GridSampleGrass.SkipOutOfReach"),
	1,
	TEXT("Grass fields too far from the camera to place any grass run no compute and draw nothing, and free their instance memory after 2 seconds.\n")
	TEXT(" 0: every field updates and draws every frame\n")
	TEXT(" 1: on (default)"),
	ECVF_RenderThreadSafe);

#if !UE_BUILD_SHIPPING
static TAutoConsoleVariable<int32> CVarGridSampleGrassForceRing(
	TEXT("r.GridSampleGrass.ForceRing"),
	-1,
	TEXT("Debug: collapse every instance into ONE ring at all distances, instead of picking by distance.\n")
	TEXT(" -1: off, rings picked by distance (default)\n")
	TEXT("  0..3: the INDEX of the ring to use everywhere. What you get is whatever content you authored\n")
	TEXT("        there - Clump at its Clump Lod step, MergedClump or ImpostorCards - so to see merged\n")
	TEXT("        geometry at all distances, pass the index of your MergedClump ring. The ring layout,\n")
	TEXT("        with each ring's Clump Lod, blade count and triangle budget, is logged when a proxy is\n")
	TEXT("        created, at Verbose verbosity on LogGridSampleGrass.\n"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarGridSampleGrassForceType(
	TEXT("r.GridSampleGrass.ForceType"),
	-1,
	TEXT("Debug: grow ONE grass type everywhere, instead of picking per cell by weight.\n")
	TEXT(" -1: off, types picked by the seed layer (default)\n")
	TEXT("  0..7: the INDEX into Grass Types to use everywhere, clamped to the last type. Placement,\n")
	TEXT("        density and rings are unchanged; only the type choice is overridden, so use it to\n")
	TEXT("        isolate one type while tuning its shape or color.\n"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarGridSampleGrassDebug(
	TEXT("r.GridSampleGrass.Debug"),
	0,
	TEXT("Debug visualization for grid sample grass.\n")
	TEXT(" 0: off\n")
	TEXT(" 1: tint by ring content (red clump, yellow merged, blue cards), dimmed with ring index\n")
	TEXT(" 2: disable the compute frustum cull - is a disappearance culling or emission?\n")
	TEXT(" 3: seed gridmap + deformation gridmap + impostor atlas + exclusion coverage + height (grey, magenta invalid) overlays at once"),
	ECVF_RenderThreadSafe);

// Text console variables can't be read on the render thread, so changes are copied over.
static FString GGridSampleGrassDebugFieldRenderThread;
static TAutoConsoleVariable<FString> CVarGridSampleGrassDebugField(
	TEXT("r.GridSampleGrass.DebugField"),
	TEXT(""),
	TEXT("Picks the grass field whose overlays r.GridSampleGrass.Debug 3 shows: the first one whose name contains this text, ignoring case.\n")
	TEXT(" empty: the first grass field in the scene (default)\n")
	TEXT(" Grass without a preset goes by its actor's name. A preset field goes by the preset's name, plus _Landscape\n")
	TEXT(" when it follows the Landscape and _Layer<N> for grass actors stacked over others, e.g. Meadow, Landscape or Layer1.\n")
	TEXT(" r.GridSampleGrass.ListFields prints every name."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Variable)
	{
		ENQUEUE_RENDER_COMMAND(GridSampleGrassDebugField)([DebugField = Variable->GetString()](FRHICommandListImmediate&)
		{
			GGridSampleGrassDebugFieldRenderThread = DebugField;
		});
	}),
	ECVF_Default);

static FAutoConsoleCommand CmdGridSampleGrassListFields(
	TEXT("r.GridSampleGrass.ListFields"),
	TEXT("Logs every grass field in the editor and game worlds with the name r.GridSampleGrass.DebugField matches."),
	FConsoleCommandDelegate::CreateLambda([]()
	{
		int32 NumFields = 0;
		for (const UGridSampleGrassComponent* Component : TObjectRange<UGridSampleGrassComponent>())
		{
			const UWorld* World = Component->GetWorld();
			// Grass actors with a preset draw through their field, which is listed instead.
			if (!World || !Component->IsRegistered() || Component->IsPresetMember() || (World->WorldType != EWorldType::Editor && !World->IsGameWorld()))
			{
				continue;
			}
			const UGridSampleGrassPreset* Preset = Component->Preset;
			const FString Kind = Component->IsChunkField() ? FString::Printf(TEXT("shared settings %s, patches: %d"), *GetNameSafe(Preset), Component->GetChunkShapes().Planes.Num()) : Preset ? FString::Printf(TEXT("preset %s, unbounded"), *Preset->GetName()) : Component->DrawsOwnOutline() ? FString(TEXT("no preset, rotated")) : FString(TEXT("no preset"));
			UE_LOGF(LogGridSampleGrass, Display, "  %ls  (%ls %ls, %ls, %ls%ls)", *Component->GetDebugFieldName(), World->IsPlayInEditor() ? TEXT("PIE") : World->IsGameWorld() ? TEXT("game") : TEXT("editor"), *World->GetMapName(), *Kind, Component->IsLandscapeHeightEnabled() ? TEXT("Landscape") : TEXT("plane"), Component->SceneProxy ? TEXT("") : TEXT(", draws nothing"));
			++NumFields;
		}
		UE_LOGF(LogGridSampleGrass, Display, "%d grass fields. Set r.GridSampleGrass.DebugField to part of a name and r.GridSampleGrass.Debug 3 to show its overlays.", NumFields);
	}));

static TAutoConsoleVariable<int32> CVarGridSampleGrassForceGridmapUpdate(
	TEXT("r.GridSampleGrass.ForceGridmapUpdate"),
	0,
	TEXT("Regenerates the gridmaps and instance buffers every frame, instead of only when the clipmap window moves.\n")
	TEXT(" 0: off, buffers are reused while the camera and deformation are quiet (default)\n")
	TEXT(" 1: seed, deformation and expansion run every frame"),
	ECVF_RenderThreadSafe);
#endif

namespace GridSampleGrassCVars
{
	// The height feed reads this from its game-thread tick, the renderer from the render thread.
	bool IsEnabled()
	{
		return CVarGridSampleGrass.GetValueOnAnyThread() != 0;
	}

	int32 GetQualityAnyThread()
	{
		return CVarGridSampleGrassQuality.GetValueOnAnyThread();
	}

	int32 GetMaxBladeTrianglesAnyThread()
	{
		const int32 Cap = CVarGridSampleGrassMaxTrianglesPerBlade.GetValueOnAnyThread();
		return Cap > 0 ? FMath::Min(Cap, GridSampleGrassBladeTopology::MaxTrianglesPerBlade) : GridSampleGrassBladeTopology::MaxTrianglesPerBlade;
	}

	float GetDensityScale()
	{
		return FMath::Min(CVarGridSampleGrassDensityScale.GetValueOnRenderThread(), 1.0f);
	}

	bool IsDeformationEnabled()
	{
		return CVarGridSampleGrassDeformation.GetValueOnRenderThread() != 0;
	}

	float GetDeformationScale()
	{
		return CVarGridSampleGrassDeformationScale.GetValueOnRenderThread();
	}

	float GetDeformationRecoverySecondsOverride()
	{
		return CVarGridSampleGrassDeformationRecoverySeconds.GetValueOnRenderThread();
	}

	bool IsSkipOutOfReachEnabled()
	{
		return CVarGridSampleGrassSkipOutOfReach.GetValueOnRenderThread() != 0;
	}

	int32 GetForceRing()
	{
#if !UE_BUILD_SHIPPING
		// AnyThread: the proxy constructor also sizes bins from this on the game thread.
		return CVarGridSampleGrassForceRing.GetValueOnAnyThread();
#else
		return -1;
#endif
	}

	int32 GetForceType()
	{
#if !UE_BUILD_SHIPPING
		return CVarGridSampleGrassForceType.GetValueOnAnyThread();
#else
		return -1;
#endif
	}

	bool IsGridmapUpdateForced()
	{
#if !UE_BUILD_SHIPPING
		return CVarGridSampleGrassForceGridmapUpdate.GetValueOnRenderThread() != 0;
#else
		return false;
#endif
	}

	EGridSampleGrassDebugMode GetDebugMode()
	{
#if !UE_BUILD_SHIPPING
		switch (CVarGridSampleGrassDebug.GetValueOnRenderThread())
		{
		case (int32)EGridSampleGrassDebugMode::LodTint:
			return EGridSampleGrassDebugMode::LodTint;
		case (int32)EGridSampleGrassDebugMode::DisableCull:
			return EGridSampleGrassDebugMode::DisableCull;
		case (int32)EGridSampleGrassDebugMode::AllOverlays:
			return EGridSampleGrassDebugMode::AllOverlays;
		default:
			return EGridSampleGrassDebugMode::Off;
		}
#else
		return EGridSampleGrassDebugMode::Off;
#endif
	}

	FString GetDebugField()
	{
#if !UE_BUILD_SHIPPING
		return GGridSampleGrassDebugFieldRenderThread;
#else
		return FString();
#endif
	}
}

namespace GridSampleGrassExclusion
{
static TSet<TWeakObjectPtr<const UWorld>> PendingCoverageWorlds;
// Worlds whose footprints are all rebuilt, always also in PendingCoverageWorlds.
static TSet<TWeakObjectPtr<const UWorld>> FullRebuildWorlds;
// Actors whose footprints are rebuilt when their world next updates.
static TSet<TWeakObjectPtr<const AActor>> DirtyActors;
// Worlds waiting for a movement update, with the frame interval of the fastest request. Zero means the timed default.
using FMovedWorlds = TMap<TWeakObjectPtr<const UWorld>, int32>;
static FMovedWorlds PendingMovedWorlds;
struct FLastMovementRebuild
{
	double Seconds = 0.0;
	uint64 Frame = 0;
};
static TMap<TWeakObjectPtr<const UWorld>, FLastMovementRebuild> LastMovementRebuildByWorld;
// Moving props get one update every 0.25 seconds unless they ask for a frame interval, because each update scans footprints and rebuilds coverage.
static constexpr double MovementRebuildIntervalSeconds = 0.25;
// Worker-thread movement requests wait here until the end-of-frame update moves them to PendingMovedWorlds.
static FCriticalSection WorkerMovedWorldsLock;
static FMovedWorlds WorkerMovedWorlds;
static TSet<TWeakObjectPtr<const AActor>> WorkerDirtyActors;

/** Queue a world for a movement update. The fastest request waiting for a world sets how soon it runs. */
static void AddMovedWorld(FMovedWorlds& Worlds, const TWeakObjectPtr<const UWorld>& World, int32 UpdateFrameInterval)
{
	int32& Pending = Worlds.FindOrAdd(World, 0);
	if (UpdateFrameInterval > 0 && (Pending == 0 || UpdateFrameInterval < Pending))
	{
		Pending = UpdateFrameInterval;
	}
}

/** True while a world waits for a movement update that asked for a frame interval. */
static bool HasFrameIntervalRequest(const UWorld* World)
{
	if (PendingMovedWorlds.FindRef(World) > 0)
	{
		return true;
	}
	FScopeLock Lock(&WorkerMovedWorldsLock);
	return WorkerMovedWorlds.FindRef(World) > 0;
}

void RequestRebuild(const UWorld* World)
{
	check(IsInGameThread());
	if (World && FApp::CanEverRender())
	{
		FullRebuildWorlds.Add(World);
		PendingCoverageWorlds.Add(World);
	}
}

void RequestActorRebuild(const AActor* Actor, int32 UpdateFrameInterval)
{
	const UWorld* World = Actor ? Actor->GetWorld() : nullptr;
	if (!World || !FApp::CanEverRender())
	{
		return;
	}
	if (!IsInGameThread())
	{
		FScopeLock Lock(&WorkerMovedWorldsLock);
		WorkerDirtyActors.Add(Actor);
		AddMovedWorld(WorkerMovedWorlds, World, UpdateFrameInterval);
		return;
	}
	DirtyActors.Add(Actor);
	AddMovedWorld(PendingMovedWorlds, World, UpdateFrameInterval);
}

void RequestMovementRebuild(const UWorld* World, int32 UpdateFrameInterval)
{
	if (!World || !FApp::CanEverRender())
	{
		return;
	}
	if (!IsInGameThread())
	{
		// The callback can run on a worker thread, so leave the world for the end-of-frame update instead of queuing a task.
		FScopeLock Lock(&WorkerMovedWorldsLock);
		AddMovedWorld(WorkerMovedWorlds, World, UpdateFrameInterval);
		return;
	}
	AddMovedWorld(PendingMovedWorlds, World, UpdateFrameInterval);
}

// Actors with registered exclusion components, counted per component. The instance delegate is bound only while this is not empty.
static TMap<TWeakObjectPtr<const AActor>, int32> ExclusionOwners;
static FDelegateHandle InstancesChangedHandle;

/** Adding or removing instances moves no component, so watch the instanced meshes of exclusion actors here. */
static void OnInstancesChanged(UInstancedStaticMeshComponent* Component, TArrayView<const FInstancedStaticMeshDelegates::FInstanceIndexUpdateData> Updates)
{
	// Destroy broadcasts can come from garbage collection. The actor updates when its exclusion component unregisters.
	const bool bDestroyed = Updates.ContainsByPredicate([](const FInstancedStaticMeshDelegates::FInstanceIndexUpdateData& Update) { return Update.Type == FInstancedStaticMeshDelegates::EInstanceIndexUpdateType::Destroyed; });
	if (Component && !bDestroyed && ExclusionOwners.Contains(Component->GetOwner()))
	{
		RequestActorRebuild(Component->GetOwner());
	}
}

void AddExclusionOwner(const AActor* Owner)
{
	check(IsInGameThread());
	if (!Owner || !FApp::CanEverRender())
	{
		return;
	}
	// While bound, every instanced mesh builds relocation lists when it removes instances, so only bind it when needed.
	if (ExclusionOwners.IsEmpty())
	{
		InstancesChangedHandle = FInstancedStaticMeshDelegates::OnInstanceIndexUpdated.AddStatic(&OnInstancesChanged);
	}
	++ExclusionOwners.FindOrAdd(Owner);
}

void RemoveExclusionOwner(const AActor* Owner)
{
	check(IsInGameThread());
	int32* Count = Owner ? ExclusionOwners.Find(Owner) : nullptr;
	if (!Count)
	{
		return;
	}
	if (--*Count <= 0)
	{
		ExclusionOwners.Remove(Owner);
	}
	if (ExclusionOwners.IsEmpty())
	{
		FInstancedStaticMeshDelegates::OnInstanceIndexUpdated.Remove(InstancesChangedHandle);
		InstancesChangedHandle.Reset();
	}
}
}

#if WITH_EDITOR
namespace
{
	class FGridSampleGrassComponentDetails final : public IDetailCustomization
	{
	public:
		explicit FGridSampleGrassComponentDetails(TFunction<GridSampleGrassEditing::FPresetTarget(UObject*)> InBindTarget) : BindTarget(MoveTemp(InBindTarget)) {}

		virtual ~FGridSampleGrassComponentDetails() override
		{
			FEditorDelegates::PostUndoRedo.RemoveAll(this);
		}

		static TSharedRef<IDetailCustomization> MakeInstance()
		{
			return GridSampleGrassEditing::MakePresetDetails([](UObject* Object)
			{
				GridSampleGrassEditing::FPresetTarget Target;
				if (UGridSampleGrassComponent* Grass = Cast<UGridSampleGrassComponent>(Object))
				{
					Target.Object = Grass;
					Target.PresetProperty = GET_MEMBER_NAME_CHECKED(UGridSampleGrassComponent, Preset);
					Target.TuningProperty = GET_MEMBER_NAME_CHECKED(UGridSampleGrassComponent, Tuning);
					Target.AssetName = Grass->GetOwner() ? Grass->GetOwner()->GetActorLabel() : Grass->GetName();
					Target.HasPresetReference = [Grass]() { return Grass->Preset != nullptr; };
					Target.GetPreset = [Grass]() { return Grass->Preset.Get(); };
					Target.SetPreset = [Grass](UGridSampleGrassPreset* Preset) { Grass->Preset = Preset; };
					Target.GetTuning = [Grass]() { return Grass->Tuning; };
				}
				return Target;
			});
		}

		virtual void CustomizeDetails(const TSharedPtr<IDetailLayoutBuilder>& DetailBuilder) override
		{
			LayoutBuilder = DetailBuilder;
			// Undo and redo can switch between local tuning and preset rows without using our controls.
			FEditorDelegates::PostUndoRedo.RemoveAll(this);
			FEditorDelegates::PostUndoRedo.AddSPLambda(this, [this](TConstArrayView<UObject*> Objects)
			{
				RefreshLater();
			});
			CustomizeDetails(*DetailBuilder);
		}

		virtual void CustomizeDetails(IDetailLayoutBuilder& DetailBuilder) override
		{
			SelectionFrame = MAX_uint64;
			Targets.Reset();
			ActorPresetHandle.Reset();
			TArray<FAssetData> OwnerAssets;
			TArray<TWeakObjectPtr<UObject>> Objects;
			DetailBuilder.GetObjectsBeingCustomized(Objects);
			for (const TWeakObjectPtr<UObject>& Object : Objects)
			{
				if (Object.IsValid() && !Object->HasAnyFlags(RF_ClassDefaultObject))
				{
					GridSampleGrassEditing::FPresetTarget Target = BindTarget(Object.Get());
					if (Target.Object.IsValid())
					{
						OwnerAssets.Emplace(Object.Get());
						Targets.Add(MoveTemp(Target));
					}
				}
			}
			if (Targets.IsEmpty())
			{
				return;
			}
			// Both source types use the native asset picker, including newly created unsaved presets.
			TSharedRef<IPropertyHandle> PresetHandle = DetailBuilder.GetProperty(Targets[0].PresetProperty);
			DetailBuilder.HideProperty(PresetHandle);
			PresetHandle->SetOnPropertyValueChanged(FSimpleDelegate::CreateSP(this, &FGridSampleGrassComponentDetails::RefreshLater));
			if (Cast<UGridSampleGrassComponent>(Targets[0].Object.Get()))
			{
				ActorPresetHandle = PresetHandle;
			}
			IDetailCategoryBuilder& Category = DetailBuilder.EditCategory(TEXT("Preset"), NSLOCTEXT("GridSampleGrass", "PresetCategory", "Preset"), ECategoryPriority::Variable);
			Category.AddCustomRow(NSLOCTEXT("GridSampleGrass", "PresetFilter", "Preset"))
			.PropertyHandleList({PresetHandle})
			.NameContent()[SNew(STextBlock).Text(NSLOCTEXT("GridSampleGrass", "PresetLabel", "Preset")).Font(IDetailLayoutBuilder::GetDetailFont())]
			.ValueContent().MinDesiredWidth(250.0f)
			[
				SNew(SObjectPropertyEntryBox)
				.AllowedClass(UGridSampleGrassPreset::StaticClass())
				.OwnerAssetDataArray(OwnerAssets)
				.ObjectPath(this, &FGridSampleGrassComponentDetails::GetPresetPath)
				.OnObjectChanged(this, &FGridSampleGrassComponentDetails::OnPresetChanged)
				.CustomContentSlot()
				[
					SNew(STextBlock)
					.Text(this, &FGridSampleGrassComponentDetails::GetPresetStatus)
					.Visibility(this, &FGridSampleGrassComponentDetails::GetPresetStatusVisibility)
					.Font(IDetailLayoutBuilder::GetDetailFont())
				]
			];
			Category.AddCustomRow(NSLOCTEXT("GridSampleGrass", "PresetButtonsFilter", "Preset"))
			.WholeRowContent()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 2.0f, 4.0f, 2.0f)
				[MakeButton(NSLOCTEXT("GridSampleGrass", "CreatePreset", "Create Preset"), NSLOCTEXT("GridSampleGrass", "CreatePresetTip", "Creates a preset from this grass's local settings and switches to it."), EAction::Create)]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 2.0f, 4.0f, 2.0f)
				[MakeButton(NSLOCTEXT("GridSampleGrass", "EditPreset", "Edit Preset"), NSLOCTEXT("GridSampleGrass", "EditPresetTip", "Opens the preset shared by the actors and entities using it."), EAction::Edit)]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.0f, 2.0f, 4.0f, 2.0f)
				[MakeButton(NSLOCTEXT("GridSampleGrass", "MakePresetUnique", "Make Preset Unique"), NSLOCTEXT("GridSampleGrass", "MakePresetUniqueTip", "Copies the selected preset so this grass can be tuned independently."), EAction::Copy)]
			];
			Category.AddCustomRow(NSLOCTEXT("GridSampleGrass", "SettingsSource", "Settings Source"))
			.WholeRowContent()
			[
				SNew(STextBlock).Text(this, &FGridSampleGrassComponentDetails::GetSettingsSource).AutoWrapText(true).Font(IDetailLayoutBuilder::GetDetailFont())
			];
			if (GetSelection().bHasLocalTuning)
			{
				return;
			}
			HideWithInnerProperties(DetailBuilder, DetailBuilder.GetProperty(Targets[0].TuningProperty));
			const FText Summary = NSLOCTEXT("GridSampleGrass", "ResolvedBladeSummary", "Resolved Blade Summary");
			Category.AddCustomRow(Summary)
			.NameContent()[SNew(STextBlock).Text(Summary).Font(IDetailLayoutBuilder::GetDetailFont())]
			.ValueContent()[SNew(STextBlock).Text(this, &FGridSampleGrassComponentDetails::GetPresetSummary).Font(IDetailLayoutBuilder::GetDetailFont())];
		}

	private:
		enum class EAction { Create, Edit, Copy };

		struct FSelection
		{
			TWeakObjectPtr<UGridSampleGrassPreset> CommonPreset;
			bool bMixed = false;
			bool bHasLocalTuning = false;
			bool bHasPreset = false;
			bool bHasUnavailablePreset = false;
			bool bCanCreate = false;
			bool bCanCopy = false;
			bool bHasUnsavableLocalTuning = false;
			bool bHasUnsavablePreset = false;
		};

		const FSelection& GetSelection() const
		{
			if (SelectionFrame != GFrameCounter)
			{
				SelectionFrame = GFrameCounter;
				Selection = FSelection();
				bool bFirst = true;
				bool bFirstHasReference = false;
				for (const GridSampleGrassEditing::FPresetTarget& Target : Targets)
				{
					if (!Target.Object.IsValid())
					{
						continue;
					}
					UGridSampleGrassPreset* Preset = Target.GetPreset();
					const bool bHasReference = Target.HasPresetReference();
					if (bFirst)
					{
						Selection.CommonPreset = Preset;
						bFirstHasReference = bHasReference;
						bFirst = false;
					}
					else
					{
						Selection.bMixed |= Selection.CommonPreset != Preset || bFirstHasReference != bHasReference;
					}
					const bool bCanSave = !GridSampleGrassEditing::GetPresetFolder(*Target.Object).IsEmpty();
					Selection.bHasLocalTuning |= !bHasReference;
					Selection.bHasUnavailablePreset |= bHasReference && !Preset;
					Selection.bHasPreset |= Preset != nullptr;
					Selection.bCanCreate |= !bHasReference && bCanSave;
					Selection.bCanCopy |= Preset && bCanSave;
					Selection.bHasUnsavableLocalTuning |= !bHasReference && !bCanSave;
					Selection.bHasUnsavablePreset |= Preset && !bCanSave;
				}
				if (Selection.bMixed)
				{
					Selection.CommonPreset.Reset();
				}
			}
			return Selection;
		}

		FString GetPresetPath() const
		{
			const UGridSampleGrassPreset* Preset = GetSelection().CommonPreset.Get();
			return Preset ? Preset->GetPathName() : FString();
		}

		FText GetSettingsSource() const
		{
			const FSelection& Current = GetSelection();
			if (Current.bHasUnavailablePreset)
			{
				return NSLOCTEXT("GridSampleGrass", "UnavailableSettingsSource", "One or more assigned presets are unavailable. These patches do not use local settings. Clear or replace their preset reference to choose different settings.");
			}
			if (Current.bMixed)
			{
				return NSLOCTEXT("GridSampleGrass", "MixedSettingsSource", "The selection uses different settings sources. Compatible patches with matching settings share a field, including copies of the same preset.");
			}
			if (Current.bHasLocalTuning)
			{
				return NSLOCTEXT("GridSampleGrass", "LocalSettingsSource", "Local settings belong to this patch. Create or assign a preset to edit settings together. Entity patches with matching local settings can also share a field.");
			}
			return NSLOCTEXT("GridSampleGrass", "SharedSettingsSource", "Editing this preset changes every patch using this asset. Matching presets can share a rendering field, while different ground modes and stacked surfaces need separate fields.");
		}

		FText GetPresetSummary() const
		{
			const UGridSampleGrassPreset* Preset = GetSelection().CommonPreset.Get();
			return Preset ? FText::FromString(Preset->Tuning.ResolvedBladeSummary) : GetPresetStatus();
		}

		FText GetPresetStatus() const
		{
			return GetSelection().bMixed ? NSLOCTEXT("GridSampleGrass", "MultipleValues", "Multiple Values") : NSLOCTEXT("GridSampleGrass", "UnavailablePreset", "Preset unavailable");
		}

		EVisibility GetPresetStatusVisibility() const
		{
			const FSelection& Current = GetSelection();
			return Current.bMixed || Current.bHasUnavailablePreset ? EVisibility::Visible : EVisibility::Collapsed;
		}

		void OnPresetChanged(const FAssetData& Asset)
		{
			UGridSampleGrassPreset* Preset = Cast<UGridSampleGrassPreset>(Asset.GetAsset());
			if (Asset.IsValid() && !Preset)
			{
				return;
			}
			const FScopedTransaction Transaction(NSLOCTEXT("GridSampleGrass", "SetPreset", "Set grass preset"));
			TMap<UObject*, UGridSampleGrassPreset*> Changes;
			for (const GridSampleGrassEditing::FPresetTarget& Target : Targets)
			{
				if (UObject* Object = Target.Object.Get())
				{
					Changes.Add(Object, Preset);
				}
			}
			AssignPresets(Changes);
			RefreshLater();
		}

		void AssignPresets(const TMap<UObject*, UGridSampleGrassPreset*>& Changes)
		{
			if (Changes.IsEmpty())
			{
				return;
			}
			if (ActorPresetHandle.IsValid() && ActorPresetHandle->IsValidHandle())
			{
				TArray<UObject*> Objects;
				TArray<FString> Values;
				ActorPresetHandle->GetOuterObjects(Objects);
				if (ActorPresetHandle->GetPerObjectValues(Values) == FPropertyAccess::Success && Values.Num() == Objects.Num())
				{
					for (int32 Index = 0; Index < Objects.Num(); ++Index)
					{
						if (UGridSampleGrassPreset* const* Preset = Changes.Find(Objects[Index]))
						{
							Values[Index] = *Preset ? (*Preset)->GetPathName() : TEXT("None");
						}
					}
					// PropertyEditor propagates template edits and writes every value before reconstructing actors.
					ActorPresetHandle->SetPerObjectValues(Values);
				}
				return;
			}
			for (const GridSampleGrassEditing::FPresetTarget& Target : Targets)
			{
				if (UObject* Object = Target.Object.Get())
				{
					if (UGridSampleGrassPreset* const* Preset = Changes.Find(Object))
					{
						GridSampleGrassEditing::EditProperty(*Object, Target.PresetProperty, [&Target, Preset]() { Target.SetPreset(*Preset); });
					}
				}
			}
		}

		TSharedRef<SWidget> MakeButton(const FText& Label, const FText& ToolTip, EAction Action)
		{
			return SNew(SButton).Text(Label)
				.ToolTipText(this, &FGridSampleGrassComponentDetails::GetActionToolTip, ToolTip, Action)
				.IsEnabled(this, &FGridSampleGrassComponentDetails::HasTarget, Action)
				.OnClicked(this, &FGridSampleGrassComponentDetails::OnAction, Label, Action);
		}

		FText GetActionToolTip(FText ToolTip, EAction Action) const
		{
			const FSelection& Current = GetSelection();
			if ((Action == EAction::Create && Current.bHasLocalTuning && !Current.bCanCreate) || (Action == EAction::Copy && Current.bHasPreset && !Current.bCanCopy))
			{
				ToolTip = NSLOCTEXT("GridSampleGrass", "PresetNeedsPackage", "Save the owning level or asset outside a temporary or play session before creating a preset.");
			}
			else if ((Action == EAction::Create && Current.bHasUnsavableLocalTuning) || (Action == EAction::Copy && Current.bHasUnsavablePreset))
			{
				ToolTip = FText::Format(NSLOCTEXT("GridSampleGrass", "PresetPartialSelection", "{0}\nUnsaved or temporary targets in this selection will be skipped."), ToolTip);
			}
			return Current.bHasUnavailablePreset ? FText::Format(NSLOCTEXT("GridSampleGrass", "PresetUnavailableSelection", "{0}\nUnavailable preset references are left unchanged. Clear or replace them using the picker."), ToolTip) : ToolTip;
		}

		FReply OnAction(FText Label, EAction Action)
		{
			const FScopedTransaction Transaction(Label);
			TMap<UObject*, UGridSampleGrassPreset*> Changes;
			for (const GridSampleGrassEditing::FPresetTarget& Target : Targets)
			{
				if (!Target.Object.IsValid())
				{
					continue;
				}
				UGridSampleGrassPreset* SelectedPreset = Target.GetPreset();
				if (Action == EAction::Create ? Target.HasPresetReference() : SelectedPreset == nullptr)
				{
					continue;
				}
				if (Action == EAction::Edit)
				{
					GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(SelectedPreset);
				}
				else if (UGridSampleGrassPreset* Preset = GridSampleGrassEditing::CreatePresetAsset(*Target.Object, Target.AssetName, Action == EAction::Create ? Target.GetTuning() : SelectedPreset->Tuning))
				{
					Changes.Add(Target.Object.Get(), Preset);
				}
			}
			AssignPresets(Changes);
			RefreshLater();
			return FReply::Handled();
		}

		static void HideWithInnerProperties(IDetailLayoutBuilder& DetailBuilder, const TSharedRef<IPropertyHandle>& Handle)
		{
			DetailBuilder.HideProperty(Handle);
			uint32 NumChildren = 0;
			if (Handle->GetProperty() && Handle->GetProperty()->HasMetaData(TEXT("ShowOnlyInnerProperties")) && Handle->GetNumChildren(NumChildren) == FPropertyAccess::Success)
			{
				for (uint32 Index = 0; Index < NumChildren; ++Index)
				{
					if (TSharedPtr<IPropertyHandle> Child = Handle->GetChildHandle(Index))
					{
						HideWithInnerProperties(DetailBuilder, Child.ToSharedRef());
					}
				}
			}
		}

		bool HasTarget(EAction Action) const
		{
			const FSelection& Current = GetSelection();
			return Action == EAction::Create ? Current.bCanCreate : Action == EAction::Copy ? Current.bCanCopy : Current.bHasPreset;
		}

		void RefreshLater()
		{
			SelectionFrame = MAX_uint64;
			if (GEditor)
			{
				GEditor->GetTimerManager()->SetTimerForNextTick(FTimerDelegate::CreateLambda([WeakBuilder = LayoutBuilder]()
				{
					if (TSharedPtr<IDetailLayoutBuilder> Builder = WeakBuilder.Pin())
					{
						Builder->ForceRefreshDetails();
					}
				}));
			}
		}

		mutable uint64 SelectionFrame = MAX_uint64;
		mutable FSelection Selection;
		TFunction<GridSampleGrassEditing::FPresetTarget(UObject*)> BindTarget;
		TArray<GridSampleGrassEditing::FPresetTarget> Targets;
		TWeakPtr<IDetailLayoutBuilder> LayoutBuilder;
		TSharedPtr<IPropertyHandle> ActorPresetHandle;
	};

	struct HGridSampleGrassExclusionPoint : HComponentVisProxy
	{
		DECLARE_HIT_PROXY();
		HGridSampleGrassExclusionPoint(const UActorComponent* Component, int32 InIndex) : HComponentVisProxy(Component, HPP_Foreground), Index(InIndex) {}
		int32 Index;
	};
	IMPLEMENT_HIT_PROXY(HGridSampleGrassExclusionPoint, HComponentVisProxy);

	/** Draws the custom outline of a selected exclusion actor and lets its points be dragged or deleted in the viewport. */
	class FGridSampleGrassExclusionVisualizer final : public FComponentVisualizer
	{
	public:
		virtual bool ShouldAutoSelectElementOnHandleClick() const override { return false; }
		virtual UActorComponent* GetEditedComponent() const override { return EditedPath.GetComponent(); }
		virtual void EndEditing() override
		{
			Transaction.Reset();
			EditedPath.Reset();
			SelectedPoint = INDEX_NONE;
		}

		virtual void DrawVisualization(const UActorComponent* Component, const FSceneView*, FPrimitiveDrawInterface* PDI) override
		{
			const UGridSampleGrassExclusionComponent* Exclusion = Cast<UGridSampleGrassExclusionComponent>(Component);
			if (!Exclusion || Exclusion->Shape != EGridSampleGrassExclusionShape::CustomOutline)
			{
				return;
			}
			const AActor* Owner = Exclusion->GetOwner();
			if (!Owner)
			{
				return;
			}
			const TArray<FVector2D>& Points = Exclusion->OutlinePoints;
			const FTransform Frame = Owner->GetActorTransform();
			if (Frame.ContainsNaN() || Points.ContainsByPredicate([](const FVector2D& Point) { return Point.ContainsNaN(); }))
			{
				return;
			}
			if (Points.Num() >= GridSampleGrassExclusion::FSettings::MinOutlinePoints)
			{
				for (int32 Index = 0; Index < Points.Num(); ++Index)
				{
					PDI->DrawLine(Frame.TransformPosition(FVector(Points[Index], 0.0)), Frame.TransformPosition(FVector(Points[(Index + 1) % Points.Num()], 0.0)), FColor(90, 220, 110), SDPG_Foreground, 2.0f);
				}
			}
			// Points are only edited on actors placed in a level. A Blueprint preview shows the outline without handles.
			const UWorld* World = Owner->GetWorld();
			if (!World || World->WorldType != EWorldType::Editor)
			{
				return;
			}
			const bool bEdited = GetEdited() == Exclusion;
			for (int32 Index = 0; Index < Points.Num(); ++Index)
			{
				PDI->SetHitProxy(new HGridSampleGrassExclusionPoint(Exclusion, Index));
				PDI->DrawPoint(Frame.TransformPosition(FVector(Points[Index], 0.0)), bEdited && Index == SelectedPoint ? FColor::Orange : FColor::White, 12.0f, SDPG_Foreground);
				PDI->SetHitProxy(nullptr);
			}
		}

		virtual bool VisProxyHandleClick(FEditorViewportClient*, HComponentVisProxy* Proxy, const FViewportClick&) override
		{
			if (!Proxy || !Proxy->IsA(HGridSampleGrassExclusionPoint::StaticGetType()) || !Proxy->Component.IsValid())
			{
				return false;
			}
			// The move gizmo only shows for something that can be moved. With this component picked in the details panel nothing is, so fall back to the actor.
			UActorComponent* Clicked = const_cast<UActorComponent*>(Proxy->Component.Get());
			if (GEditor && GEditor->GetSelectedComponents()->IsSelected(Clicked))
			{
				GEditor->SelectComponent(Clicked, false, true);
			}
			// Set after the selection change, which ends any edit in progress.
			EditedPath = FComponentPropertyPath(Clicked);
			SelectedPoint = static_cast<HGridSampleGrassExclusionPoint*>(Proxy)->Index;
			return HasPoint();
		}

		virtual bool GetWidgetLocation(const FEditorViewportClient*, FVector& Location) const override
		{
			if (!HasPoint())
			{
				return false;
			}
			const UGridSampleGrassExclusionComponent* Exclusion = GetEdited();
			Location = Exclusion->GetOwner()->GetActorTransform().TransformPosition(FVector(Exclusion->OutlinePoints[SelectedPoint], 0.0));
			return true;
		}

		virtual bool GetCustomInputCoordinateSystem(const FEditorViewportClient* ViewportClient, FMatrix& Matrix) const override
		{
			// World space keeps the world axes, a drag along them still lands in the outline plane.
			if (!HasPoint() || !ViewportClient || ViewportClient->GetWidgetCoordSystemSpace() != COORD_Local)
			{
				return false;
			}
			Matrix = GetEdited()->GetOwner()->GetActorTransform().ToMatrixNoScale();
			return true;
		}

		virtual bool HandleInputDelta(FEditorViewportClient*, FViewport*, FVector& Translate, FRotator&, FVector&) override
		{
			if (!HasPoint())
			{
				return false;
			}
			if (!Translate.IsNearlyZero())
			{
				if (!Transaction)
				{
					Transaction = MakeUnique<FScopedTransaction>(NSLOCTEXT("GridSampleGrass", "MoveExclusionOutlinePoint", "Move Grass Exclusion Outline Point"));
				}
				UGridSampleGrassExclusionComponent* Exclusion = GetEdited();
				Exclusion->Modify();
				Exclusion->OutlinePoints[SelectedPoint] += FVector2D(Exclusion->GetOwner()->GetActorTransform().InverseTransformVector(Translate));
				// The notification can rebuild a Blueprint actor and replace this component, so it comes last.
				NotifyOutlineChanged(Exclusion, EPropertyChangeType::Interactive);
			}
			return true;
		}

		virtual void TrackingStopped(FEditorViewportClient*, bool bMoved) override
		{
			if (bMoved && HasPoint())
			{
				NotifyOutlineChanged(GetEdited(), EPropertyChangeType::ValueSet);
			}
			Transaction.Reset();
		}

		virtual bool HandleInputKey(FEditorViewportClient*, FViewport*, FKey Key, EInputEvent Event) override
		{
			if (Key != EKeys::Delete || Event != IE_Pressed || !HasPoint())
			{
				return false;
			}
			UGridSampleGrassExclusionComponent* Exclusion = GetEdited();
			if (Exclusion->OutlinePoints.Num() > GridSampleGrassExclusion::FSettings::MinOutlinePoints)
			{
				const FScopedTransaction DeleteTransaction(NSLOCTEXT("GridSampleGrass", "DeleteExclusionOutlinePoint", "Delete Grass Exclusion Outline Point"));
				Exclusion->Modify();
				Exclusion->OutlinePoints.RemoveAt(SelectedPoint);
				SelectedPoint = INDEX_NONE;
				NotifyOutlineChanged(Exclusion, EPropertyChangeType::ArrayRemove);
			}
			return true;
		}

		static void NotifyOutlineChanged(UGridSampleGrassExclusionComponent* Exclusion, EPropertyChangeType::Type ChangeType)
		{
			NotifyPropertyModified(Exclusion, FindFProperty<FProperty>(UGridSampleGrassExclusionComponent::StaticClass(), GET_MEMBER_NAME_CHECKED(UGridSampleGrassExclusionComponent, OutlinePoints)), ChangeType);
		}

	private:
		UGridSampleGrassExclusionComponent* GetEdited() const { return Cast<UGridSampleGrassExclusionComponent>(EditedPath.GetComponent()); }
		bool HasPoint() const
		{
			const UGridSampleGrassExclusionComponent* Exclusion = GetEdited();
			return Exclusion && Exclusion->GetOwner() && Exclusion->Shape == EGridSampleGrassExclusionShape::CustomOutline && Exclusion->OutlinePoints.IsValidIndex(SelectedPoint);
		}
		/** Survives a Blueprint actor rebuilding its components while a point is dragged. */
		FComponentPropertyPath EditedPath;
		int32 SelectedPoint = INDEX_NONE;
		TUniquePtr<FScopedTransaction> Transaction;
	};

	/** Same rows and order as the grass exclusion on an entity, with the outline button only offered for a custom outline. */
	class FGridSampleGrassExclusionComponentDetails final : public IDetailCustomization
	{
	public:
		static TSharedRef<IDetailCustomization> MakeInstance() { return MakeShared<FGridSampleGrassExclusionComponentDetails>(); }

		virtual void CustomizeDetails(IDetailLayoutBuilder& DetailBuilder) override
		{
			TArray<TWeakObjectPtr<UObject>> Objects;
			DetailBuilder.GetObjectsBeingCustomized(Objects);
			const auto ResetOutline = [Objects]()
			{
				const FScopedTransaction Transaction(NSLOCTEXT("GridSampleGrass", "ResetExclusionOutline", "Reset Grass Exclusion Outline"));
				for (const TWeakObjectPtr<UObject>& Object : Objects)
				{
					// Exclusions that follow their meshes keep any outline they have stored.
					if (UGridSampleGrassExclusionComponent* Exclusion = Cast<UGridSampleGrassExclusionComponent>(Object.Get()); Exclusion && Exclusion->Shape == EGridSampleGrassExclusionShape::CustomOutline)
					{
						Exclusion->FitOutlineToMesh();
						FGridSampleGrassExclusionVisualizer::NotifyOutlineChanged(Exclusion, EPropertyChangeType::ValueSet);
					}
				}
				return FReply::Handled();
			};
			const auto GetOutlineVisibility = [Objects]()
			{
				for (const TWeakObjectPtr<UObject>& Object : Objects)
				{
					const UGridSampleGrassExclusionComponent* Exclusion = Cast<UGridSampleGrassExclusionComponent>(Object.Get());
					// A Blueprint template has no placed meshes to trace, so the button is only offered on a placed actor.
					if (Exclusion && Exclusion->Shape == EGridSampleGrassExclusionShape::CustomOutline && Exclusion->GetOwner() && !Exclusion->IsTemplate())
					{
						return EVisibility::Visible;
					}
				}
				return EVisibility::Collapsed;
			};
			IDetailCategoryBuilder& Category = DetailBuilder.EditCategory(TEXT("Grass Exclusion"));
			Category.AddProperty(DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UGridSampleGrassExclusionComponent, bEnabled)));
			Category.AddProperty(DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UGridSampleGrassExclusionComponent, Shape)));
			Category.AddCustomRow(NSLOCTEXT("GridSampleGrass", "ExclusionComponentOutlineActions", "Outline"))
			.Visibility(TAttribute<EVisibility>::CreateLambda(GetOutlineVisibility))
			.WholeRowContent()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(NSLOCTEXT("GridSampleGrass", "ResetExclusionComponentOutline", "Reset To Mesh Footprint")).ToolTipText(NSLOCTEXT("GridSampleGrass", "ResetExclusionComponentOutlineTip", "Replace the points with the mesh footprint, to start editing again from the real shape. Only the largest part is used when the meshes form several.")).OnClicked_Lambda(ResetOutline)]
			];
			Category.AddProperty(DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UGridSampleGrassExclusionComponent, OutlinePoints)));
			Category.AddProperty(DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UGridSampleGrassExclusionComponent, EdgeOffsetCm)));
			Category.AddProperty(DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UGridSampleGrassExclusionComponent, bOnlyNearGround)));
			Category.AddProperty(DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UGridSampleGrassExclusionComponent, FadeStartGapCm)));
			Category.AddProperty(DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UGridSampleGrassExclusionComponent, MaxGroundGapCm)));
			Category.AddProperty(DetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UGridSampleGrassExclusionComponent, UpdateRate)));
		}
	};
}

TSharedRef<IDetailCustomization> GridSampleGrassEditing::MakePresetDetails(TFunction<FPresetTarget(UObject*)> BindTarget)
{
	return MakeShared<FGridSampleGrassComponentDetails>(MoveTemp(BindTarget));
}
#endif

class FGridSampleGrassModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("GridSampleGrass"));
		checkf(Plugin.IsValid(), TEXT("GridSampleGrass plugin descriptor not found; every shader in this module needs the /Plugin/GridSampleGrass mapping."));
		if (Plugin.IsValid())
		{
			AddShaderSourceDirectoryMapping(TEXT("/Plugin/GridSampleGrass"), FPaths::Combine(Plugin->GetBaseDir(), TEXT("Shaders")));
		}
		AppliedQuality = CVarGridSampleGrassQuality.GetValueOnAnyThread();
		CVarGridSampleGrassQuality.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate::CreateRaw(this, &FGridSampleGrassModule::OnQualityChanged));
		AppliedMaxBladeTriangles = GridSampleGrassCVars::GetMaxBladeTrianglesAnyThread();
		CVarGridSampleGrassMaxTrianglesPerBlade.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate::CreateRaw(this, &FGridSampleGrassModule::OnMaxBladeTrianglesChanged));
#if !UE_BUILD_SHIPPING
		AppliedForceRing = CVarGridSampleGrassForceRing.GetValueOnAnyThread();
		CVarGridSampleGrassForceRing.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate::CreateRaw(this, &FGridSampleGrassModule::OnForceRingChanged));
#endif
		UActorComponent::GlobalCreatePhysicsDelegate.AddRaw(this, &FGridSampleGrassModule::OnLandscapeCollisionChanged);
		UActorComponent::GlobalDestroyPhysicsDelegate.AddRaw(this, &FGridSampleGrassModule::OnLandscapeCollisionChanged);
		FWorldDelegates::OnWorldCleanup.AddRaw(this, &FGridSampleGrassModule::OnWorldCleanup);
		FWorldDelegates::LevelAddedToWorld.AddRaw(this, &FGridSampleGrassModule::OnLevelAdded);
		FWorldDelegates::LevelRemovedFromWorld.AddRaw(this, &FGridSampleGrassModule::OnLevelRemoved);
		FCoreDelegates::OnEndFrame.AddRaw(this, &FGridSampleGrassModule::ProcessPendingUpdates);
		// Bound before any world exists, so the entity update bound later per world on the same delegate runs first.
		FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.AddRaw(this, &FGridSampleGrassModule::OnWorldPreSendAllEndOfFrameUpdates);
#if WITH_EDITOR
		FWorldDelegates::OnPostWorldInitialization.AddRaw(this, &FGridSampleGrassModule::OnPostWorldInitialization);
		// This module loads at PostConfigInit, so GEditor does not exist yet to subscribe to.
		PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FGridSampleGrassModule::BindPreviewPlatformChanged);
#endif
	}

	virtual void ShutdownModule() override
	{
		CVarGridSampleGrassQuality.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate());
#if !UE_BUILD_SHIPPING
		CVarGridSampleGrassForceRing.AsVariable()->SetOnChangedCallback(FConsoleVariableDelegate());
#endif
		UActorComponent::GlobalCreatePhysicsDelegate.RemoveAll(this);
		UActorComponent::GlobalDestroyPhysicsDelegate.RemoveAll(this);
		FWorldDelegates::OnWorldCleanup.RemoveAll(this);
		FWorldDelegates::LevelAddedToWorld.RemoveAll(this);
		FWorldDelegates::LevelRemovedFromWorld.RemoveAll(this);
		FCoreDelegates::OnEndFrame.RemoveAll(this);
		FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.RemoveAll(this);
		FInstancedStaticMeshDelegates::OnInstanceIndexUpdated.Remove(GridSampleGrassExclusion::InstancesChangedHandle);
		GridSampleGrassExclusion::InstancesChangedHandle.Reset();
		GridSampleGrassExclusion::ExclusionOwners.Reset();
		GridSampleGrassExclusion::PendingCoverageWorlds.Reset();
		GridSampleGrassExclusion::FullRebuildWorlds.Reset();
		GridSampleGrassExclusion::DirtyActors.Reset();
		GridSampleGrassExclusion::PendingMovedWorlds.Reset();
		{
			FScopeLock Lock(&GridSampleGrassExclusion::WorkerMovedWorldsLock);
			GridSampleGrassExclusion::WorkerMovedWorlds.Reset();
			GridSampleGrassExclusion::WorkerDirtyActors.Reset();
		}
		GridSampleGrassExclusion::ForgetWorld(nullptr);
		GridSampleGrassExclusion::LastMovementRebuildByWorld.Reset();
		PendingHeightWorlds.Reset();
#if WITH_EDITOR
		ExclusionMeshesByWorld.Reset();
		FWorldDelegates::OnPostWorldInitialization.RemoveAll(this);
		for (const TPair<TWeakObjectPtr<UWorld>, FDelegateHandle>& Binding : LandscapeDataChangedHandles)
		{
			const ULandscapeSubsystem* Landscapes = Binding.Key.IsValid() ? Binding.Key->GetSubsystem<ULandscapeSubsystem>() : nullptr;
			if (Landscapes)
			{
				Landscapes->OnLandscapeProxyComponentDataChanged().Remove(Binding.Value);
			}
		}
		LandscapeDataChangedHandles.Reset();
		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		if (FPropertyEditorModule* PropertyEditor = CustomizedClassName.IsNone() ? nullptr : FModuleManager::GetModulePtr<FPropertyEditorModule>(TEXT("PropertyEditor")))
		{
			PropertyEditor->UnregisterCustomClassLayout(CustomizedClassName);
			GridSampleGrassEditing::UnregisterRingLayouts(*PropertyEditor);
		}
		if (FPropertyEditorModule* PropertyEditor = VisualizedClassName.IsNone() ? nullptr : FModuleManager::GetModulePtr<FPropertyEditorModule>(TEXT("PropertyEditor")))
		{
			PropertyEditor->UnregisterCustomClassLayout(VisualizedClassName);
		}
		if (GUnrealEd && !VisualizedClassName.IsNone())
		{
			GUnrealEd->UnregisterComponentVisualizer(VisualizedClassName);
		}
		if (GEditor)
		{
			GEditor->OnPreviewShaderPlatformChanged().Remove(PreviewPlatformChangedHandle);
		}
		if (GEngine)
		{
			GEngine->OnActorMoved().RemoveAll(this);
			GEngine->OnLevelActorAdded().RemoveAll(this);
			GEngine->OnLevelActorDeleted().RemoveAll(this);
		}
		FCoreUObjectDelegates::OnObjectPropertyChanged.RemoveAll(this);
		FCoreUObjectDelegates::OnObjectTransacted.RemoveAll(this);
		FCoreUObjectDelegates::OnObjectsReplaced.RemoveAll(this);
#endif
		// Drop the view extension here, not in static destruction after the renderer is gone.
		FGridSampleGrassSceneRegistry::Get().ReleaseViewExtension_GameThread();
	}

private:
	/** Quality is baked into each proxy at creation, so a tier change must recreate them by re-registering. */
	void OnQualityChanged(IConsoleVariable* Variable)
	{
		const int32 NewQuality = Variable->GetInt();
		// Scalability re-applies every tier variable even when unchanged; only a real change is worth a rebuild.
		if (NewQuality == AppliedQuality)
		{
			return;
		}
		AppliedQuality = NewQuality;
		ReregisterGrassComponents();
	}

	/** The triangle cap is baked into each proxy too, so it rebuilds them the same way. */
	void OnMaxBladeTrianglesChanged(IConsoleVariable* Variable)
	{
		const int32 NewCap = GridSampleGrassCVars::GetMaxBladeTrianglesAnyThread();
		if (NewCap == AppliedMaxBladeTriangles)
		{
			return;
		}
		AppliedMaxBladeTriangles = NewCap;
		ReregisterGrassComponents();
	}

	void ReregisterGrassComponents()
	{
		for (UGridSampleGrassComponent* Component : TObjectRange<UGridSampleGrassComponent>())
		{
			if (Component->IsRegistered())
			{
				Component->ReregisterComponent();
			}
		}
	}

	int32 AppliedQuality = 3;
	int32 AppliedMaxBladeTriangles = GridSampleGrassBladeTopology::MaxTrianglesPerBlade;

#if !UE_BUILD_SHIPPING
	/** A forced ring funnels the whole field into one ring's bins, so capacities must be re-derived. */
	void OnForceRingChanged(IConsoleVariable* Variable)
	{
		const int32 NewForceRing = Variable->GetInt();
		if (NewForceRing == AppliedForceRing)
		{
			return;
		}
		AppliedForceRing = NewForceRing;
		for (UGridSampleGrassComponent* Component : TObjectRange<UGridSampleGrassComponent>())
		{
			if (Component->IsRegistered())
			{
				Component->ReregisterComponent();
			}
		}
	}

	int32 AppliedForceRing = -1;
#endif

	void OnWorldCleanup(UWorld* World, bool, bool)
	{
		GridSampleGrassExclusion::PendingCoverageWorlds.Remove(World);
		GridSampleGrassExclusion::PendingMovedWorlds.Remove(World);
		// Actors of this world, and any already destroyed, would otherwise wait in the dirty sets forever.
		const auto PruneActors = [World](TSet<TWeakObjectPtr<const AActor>>& Actors)
		{
			for (auto It = Actors.CreateIterator(); It; ++It)
			{
				if (!It->IsValid() || (*It)->GetWorld() == World)
				{
					It.RemoveCurrent();
				}
			}
		};
		PruneActors(GridSampleGrassExclusion::DirtyActors);
		{
			FScopeLock Lock(&GridSampleGrassExclusion::WorkerMovedWorldsLock);
			GridSampleGrassExclusion::WorkerMovedWorlds.Remove(World);
			PruneActors(GridSampleGrassExclusion::WorkerDirtyActors);
		}
		GridSampleGrassExclusion::LastMovementRebuildByWorld.Remove(World);
		GridSampleGrassExclusion::FullRebuildWorlds.Remove(World);
		GridSampleGrassExclusion::ForgetWorld(World);
		PendingHeightWorlds.Remove(World);
#if WITH_EDITOR
		ExclusionMeshesByWorld.Remove(World);
		FDelegateHandle LandscapeDataChangedHandle;
		if (LandscapeDataChangedHandles.RemoveAndCopyValue(World, LandscapeDataChangedHandle))
		{
			if (const ULandscapeSubsystem* Landscapes = World->GetSubsystem<ULandscapeSubsystem>())
			{
				Landscapes->OnLandscapeProxyComponentDataChanged().Remove(LandscapeDataChangedHandle);
			}
		}
#endif
	}

	/** Level events in worlds without grass need no work. */
	static bool HasGrassField(const UWorld* World)
	{
		for (const UGridSampleGrassComponent* Component : TObjectRange<UGridSampleGrassComponent>())
		{
			if (Component->GetWorld() == World)
			{
				return true;
			}
		}
		return false;
	}

	/** Rebuild exclusion actors once their level is visible, to catch meshes registered after their exclusion component. */
	void OnLevelAdded(ULevel* Level, UWorld* World)
	{
		if (!FApp::CanEverRender() || !Level || !World || !HasGrassField(World))
		{
			return;
		}
		for (const AActor* Actor : Level->Actors)
		{
			if (Actor && GridSampleGrassExclusion::ExclusionOwners.Contains(Actor))
			{
				GridSampleGrassExclusion::RequestActorRebuild(Actor);
			}
		}
		RefreshHeightsForLevel(*Level, World);
	}

	/** Refresh streamed Landscape here. Exclusion components request their own updates when they unregister. */
	void OnLevelRemoved(ULevel* Level, UWorld* World)
	{
		if (FApp::CanEverRender() && Level && World && HasGrassField(World))
		{
			RefreshHeightsForLevel(*Level, World);
		}
	}

	void RefreshHeightsForLevel(const ULevel& Level, const UWorld* World)
	{
		// Check the class directly because actors may already be marked invalid while their level is being removed.
		for (const AActor* Actor : Level.Actors)
		{
			if (Actor && Actor->IsA<ALandscapeProxy>())
			{
				RequestHeightRefresh(World);
				return;
			}
		}
	}

	void OnLandscapeCollisionChanged(UActorComponent* Component)
	{
		const ULandscapeHeightfieldCollisionComponent* Collision = Cast<ULandscapeHeightfieldCollisionComponent>(Component);
		const UWorld* World = Collision ? Collision->GetWorld() : nullptr;
		if (World && FApp::CanEverRender())
		{
			// Physics state delegates fire on the game thread, and the pending map is not thread safe.
			check(IsInGameThread());
			// Only fields whose exclusions reach this tile re-run their ground test.
			const FBox Bounds = Collision->Bounds.GetBox();
			PendingCollisionAreasByWorld.FindOrAdd(World).Add(FBox2f(FVector2f((float)Bounds.Min.X, (float)Bounds.Min.Y), FVector2f((float)Bounds.Max.X, (float)Bounds.Max.Y)));
		}
	}

	TMap<TWeakObjectPtr<const UWorld>, TArray<FBox2f>> PendingCollisionAreasByWorld;

	void RequestHeightRefresh(const UWorld* World)
	{
		// Physics, level and Landscape delegates all fire on the game thread, and PendingHeightWorlds is not thread safe.
		check(IsInGameThread());
		if (World && FApp::CanEverRender())
		{
			PendingHeightWorlds.Add(World);
		}
	}

	TSet<TWeakObjectPtr<const UWorld>> PendingHeightWorlds;

	/** Exclusions with a frame interval update after actors and entities moved and before this frame is drawn, otherwise the cut trails a fast object by one frame. */
	void OnWorldPreSendAllEndOfFrameUpdates(UWorld* World)
	{
		// A flush in the middle of the tick is too early, objects can still move this frame.
		if (World && !World->bInTick && GridSampleGrassExclusion::HasFrameIntervalRequest(World))
		{
			// Other worlds wait for their own flush, their objects may not have moved yet this frame.
			TGuardValue<const UWorld*> OnlyThisWorld(MovedWorldToProcess, World);
			ProcessPendingUpdates();
		}
	}

	/** Set while one world's flush runs the update, so movement in other worlds stays queued. */
	const UWorld* MovedWorldToProcess = nullptr;

	/** Handle height and coverage requests in one component scan. Gather footprints once per world that needs coverage. */
	void ProcessPendingUpdates()
	{
		// Keep delayed movement requests so a prop that stops still gets its final exclusion update.
		{
			FScopeLock Lock(&GridSampleGrassExclusion::WorkerMovedWorldsLock);
			for (const TPair<TWeakObjectPtr<const UWorld>, int32>& Moved : GridSampleGrassExclusion::WorkerMovedWorlds)
			{
				GridSampleGrassExclusion::AddMovedWorld(GridSampleGrassExclusion::PendingMovedWorlds, Moved.Key, Moved.Value);
			}
			GridSampleGrassExclusion::WorkerMovedWorlds.Reset();
			GridSampleGrassExclusion::DirtyActors.Append(GridSampleGrassExclusion::WorkerDirtyActors);
			GridSampleGrassExclusion::WorkerDirtyActors.Reset();
		}
		const double NowSeconds = FPlatformTime::Seconds();
		// The engine frame counts drawn frames only, GFrameCounter also counts the extra steps of a fixed sub-tick.
		const uint64 EngineFrame = UEngine::GetEngineFrameCounter();
		if (!GridSampleGrassExclusion::PendingMovedWorlds.IsEmpty())
		{
			// A component unregistering during world cleanup can queue a world after OnWorldCleanup purged it.
			for (auto It = GridSampleGrassExclusion::LastMovementRebuildByWorld.CreateIterator(); It; ++It)
			{
				if (!It.Key().IsValid())
				{
					It.RemoveCurrent();
				}
			}
		}
		for (auto It = GridSampleGrassExclusion::PendingMovedWorlds.CreateIterator(); It; ++It)
		{
			if (MovedWorldToProcess && It.Key() != MovedWorldToProcess)
			{
				continue;
			}
			const GridSampleGrassExclusion::FLastMovementRebuild* Last = GridSampleGrassExclusion::LastMovementRebuildByWorld.Find(It.Key());
			// A frame interval follows the frame rate of the platform, and nothing ever waits longer than the default 0.25 seconds.
			const int32 FrameInterval = It.Value();
			const bool bDue = !Last || (FrameInterval > 0 && EngineFrame - Last->Frame >= (uint64)FrameInterval) || NowSeconds - Last->Seconds >= GridSampleGrassExclusion::MovementRebuildIntervalSeconds;
			if (bDue)
			{
				GridSampleGrassExclusion::PendingCoverageWorlds.Add(It.Key());
				GridSampleGrassExclusion::LastMovementRebuildByWorld.Add(It.Key(), {NowSeconds, EngineFrame});
				It.RemoveCurrent();
			}
		}
		// Grass that is never drawn needs no exclusions. Keep the requests queued so they run once rendering turns on.
		if (!GridSampleGrassCVars::IsEnabled())
		{
			// Collision changes only mark their world for a refresh. Unchanged footprints keep their ground answers until the next height refill re-tests them.
			for (const TPair<TWeakObjectPtr<const UWorld>, TArray<FBox2f>>& Pair : PendingCollisionAreasByWorld)
			{
				GridSampleGrassExclusion::PendingCoverageWorlds.Add(Pair.Key);
			}
			PendingCollisionAreasByWorld.Reset();
			// Changed actors become one full rebuild of their world, so nothing piles up while grass stays off.
			for (const TWeakObjectPtr<const AActor>& WeakActor : GridSampleGrassExclusion::DirtyActors)
			{
				if (const UWorld* World = WeakActor.IsValid() ? WeakActor->GetWorld() : nullptr)
				{
					GridSampleGrassExclusion::FullRebuildWorlds.Add(World);
					GridSampleGrassExclusion::PendingCoverageWorlds.Add(World);
				}
			}
			GridSampleGrassExclusion::DirtyActors.Reset();
			return;
		}
		if ((GridSampleGrassExclusion::PendingCoverageWorlds.IsEmpty() && PendingHeightWorlds.IsEmpty() && PendingCollisionAreasByWorld.IsEmpty()) || IsGarbageCollecting() || UE::IsSavingPackage())
		{
			return;
		}
		// Requests made while processing belong to the next batch.
		const auto PendingWorlds = MoveTemp(GridSampleGrassExclusion::PendingCoverageWorlds);
		const auto FullWorlds = MoveTemp(GridSampleGrassExclusion::FullRebuildWorlds);
		const auto HeightWorlds = MoveTemp(PendingHeightWorlds);
		const auto CollisionAreasByWorld = MoveTemp(PendingCollisionAreasByWorld);
		for (const auto& World : PendingWorlds)
		{
			// This update already sees every current position.
			GridSampleGrassExclusion::PendingMovedWorlds.Remove(World);
		}
		TMap<const UWorld*, TArray<UGridSampleGrassComponent*>> ExclusionFieldsByWorld;
		for (UGridSampleGrassComponent* Component : TObjectRange<UGridSampleGrassComponent>())
		{
			const UWorld* World = Component->IsRegistered() ? Component->GetWorld() : nullptr;
			// A dedicated server inside the editor never draws, so its fields skip exclusions as well as heights.
			if (!World || World->GetNetMode() == NM_DedicatedServer)
			{
				continue;
			}
			if (HeightWorlds.Contains(World))
			{
				Component->RequestHeightRefresh();
			}
			if (const TArray<FBox2f>* CollisionAreas = CollisionAreasByWorld.Find(World))
			{
				Component->NotifyLandscapeCollisionChanged(*CollisionAreas);
			}
			if (PendingWorlds.Contains(World))
			{
				ExclusionFieldsByWorld.FindOrAdd(World).Add(Component);
			}
		}
		// Rebuild only the actors that changed, then every field keeps the footprints that reach it.
		for (const auto& WeakWorld : PendingWorlds)
		{
			const UWorld* World = WeakWorld.Get();
			TArray<TWeakObjectPtr<const AActor>> ChangedActors;
			for (auto It = GridSampleGrassExclusion::DirtyActors.CreateIterator(); It; ++It)
			{
				const AActor* Actor = It->Get();
				if (!Actor || Actor->GetWorld() == World)
				{
					ChangedActors.Add(*It);
					It.RemoveCurrent();
				}
			}
			const TArray<UGridSampleGrassComponent*>* Fields = ExclusionFieldsByWorld.Find(World);
			if (!World || !Fields)
			{
				// Without grass the footprints are not needed, and the first field rebuilds them all.
				if (World)
				{
					GridSampleGrassExclusion::ForgetWorld(World);
				}
				continue;
			}
#if WITH_EDITOR
			const GridSampleGrassExclusion::FFootprintsBySource& Footprints = GridSampleGrassExclusion::UpdateFootprints(World, FullWorlds.Contains(World), ChangedActors, &ExclusionMeshesByWorld.FindOrAdd(World));
#else
			const GridSampleGrassExclusion::FFootprintsBySource& Footprints = GridSampleGrassExclusion::UpdateFootprints(World, FullWorlds.Contains(World), ChangedActors);
#endif
			for (UGridSampleGrassComponent* Component : *Fields)
			{
				Component->RefreshExclusionsFromFootprints(Footprints);
			}
		}
	}

#if WITH_EDITOR
	void BindPreviewPlatformChanged()
	{
		if (GEditor)
		{
			PreviewPlatformChangedHandle = GEditor->OnPreviewShaderPlatformChanged().AddRaw(this, &FGridSampleGrassModule::OnPreviewPlatformChanged);
			GEditor->OnActorMoved().AddRaw(this, &FGridSampleGrassModule::OnExclusionActorChanged);
			GEditor->OnLevelActorAdded().AddRaw(this, &FGridSampleGrassModule::OnExclusionActorChanged);
			GEditor->OnLevelActorDeleted().AddRaw(this, &FGridSampleGrassModule::OnExclusionActorChanged);
			FCoreUObjectDelegates::OnObjectPropertyChanged.AddRaw(this, &FGridSampleGrassModule::OnExclusionPropertyChanged);
			FCoreUObjectDelegates::OnObjectTransacted.AddRaw(this, &FGridSampleGrassModule::OnExclusionTransacted);
			FCoreUObjectDelegates::OnObjectsReplaced.AddRaw(this, &FGridSampleGrassModule::OnExclusionObjectsReplaced);
			CustomizedClassName = UGridSampleGrassComponent::StaticClass()->GetFName();
			FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).RegisterCustomClassLayout(CustomizedClassName, FOnGetDetailCustomizationInstance::CreateStatic(&FGridSampleGrassComponentDetails::MakeInstance));
			GridSampleGrassEditing::RegisterRingLayouts(FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")));
		}
		if (GUnrealEd)
		{
			VisualizedClassName = UGridSampleGrassExclusionComponent::StaticClass()->GetFName();
			FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).RegisterCustomClassLayout(VisualizedClassName, FOnGetDetailCustomizationInstance::CreateStatic(&FGridSampleGrassExclusionComponentDetails::MakeInstance));
			const TSharedPtr<FComponentVisualizer> Visualizer = MakeShared<FGridSampleGrassExclusionVisualizer>();
			GUnrealEd->RegisterComponentVisualizer(VisualizedClassName, Visualizer);
			Visualizer->OnRegister();
		}
	}

	void OnExclusionObjectsReplaced(const TMap<UObject*, UObject*>& Replacements)
	{
		for (const auto& Pair : Replacements)
		{
			// Only the new object (Value) is used. The old object (Key) can return a world that was already destroyed after PIE.
			UObject* Replacement = Pair.Value;
			if (!Replacement)
			{
				continue;
			}
			// Footprints come from every mesh on an exclusion actor, so a replaced mesh component counts too.
			const AActor* Actor = GetEditedActor(Replacement);
			if (Replacement->IsA<UGridSampleGrassExclusionComponent>() || Replacement->IsA<UGridSampleGrassComponent>() || (Actor && Actor->FindComponentByClass<UGridSampleGrassExclusionComponent>()))
			{
				GridSampleGrassExclusion::RequestRebuild(Replacement->GetWorld());
			}
		}
	}

	void OnExclusionActorChanged(AActor* Actor)
	{
		if (const ALandscapeProxy* Landscape = Cast<ALandscapeProxy>(Actor))
		{
			RequestHeightRefresh(Landscape->GetWorld());
		}
		if (Actor && Actor->FindComponentByClass<UGridSampleGrassExclusionComponent>())
		{
			GridSampleGrassExclusion::RequestActorRebuild(Actor);
		}
	}

	/** Find the mesh being edited, including edits to its collision body. */
	static UStaticMesh* GetEditedStaticMesh(UObject* Object)
	{
		if (UStaticMesh* Mesh = Cast<UStaticMesh>(Object))
		{
			return Mesh;
		}
		return Cast<UBodySetup>(Object) ? Object->GetTypedOuter<UStaticMesh>() : nullptr;
	}

	/** The edited actor, or the actor that owns the edited component. */
	static AActor* GetEditedActor(UObject* Object)
	{
		AActor* Actor = Cast<AActor>(Object);
		return (Actor || !Object) ? Actor : Object->GetTypedOuter<AActor>();
	}

	/** Use the mesh list from the footprint scan to rebuild only worlds whose exclusions use this mesh. */
	void RequestRebuildForMesh(UStaticMesh* Mesh)
	{
		for (const auto& Pair : ExclusionMeshesByWorld)
		{
			if (Pair.Value.Contains(Mesh))
			{
				GridSampleGrassExclusion::RequestRebuild(Pair.Key.Get());
			}
		}
	}

	void OnExclusionPropertyChanged(UObject* Object, FPropertyChangedEvent& Event)
	{
		if (UStaticMesh* Mesh = GetEditedStaticMesh(Object))
		{
			// Wait until the edit is committed instead of rebuilding during a slider drag.
			if (!(Event.ChangeType & EPropertyChangeType::Interactive))
			{
				RequestRebuildForMesh(Mesh);
			}
		}
		else if (Object)
		{
			OnExclusionActorChanged(GetEditedActor(Object));
			// Scripted spline edits commit without a transaction, so they need the same nudge as drags.
			if (!(Event.ChangeType & EPropertyChangeType::Interactive))
			{
				RebuildIfCoverageSpline(Object);
			}
		}
	}

	void RebuildIfCoverageSpline(UObject* Object)
	{
		const AActor* Actor = GetEditedActor(Object);
		UGridSampleGrassComponent* Grass = Actor ? Actor->FindComponentByClass<UGridSampleGrassComponent>() : nullptr;
		if (Grass && Grass->CoverageSpline.Get() == Object)
		{
			Grass->RebuildCoverageMask();
		}
	}

	void OnExclusionTransacted(UObject* Object, const FTransactionObjectEvent&)
	{
		// Collision edits record undo changes on the body setup, so listen for those too.
		if (UStaticMesh* Mesh = GetEditedStaticMesh(Object))
		{
			RequestRebuildForMesh(Mesh);
			return;
		}
		const AActor* Actor = GetEditedActor(Object);
		if (const ALandscapeProxy* Landscape = Cast<ALandscapeProxy>(Actor))
		{
			RequestHeightRefresh(Landscape->GetWorld());
		}
		if (Actor && (Actor->FindComponentByClass<UGridSampleGrassExclusionComponent>() || Object->IsA<UGridSampleGrassExclusionComponent>() || Actor->FindComponentByClass<UGridSampleGrassComponent>()))
		{
			GridSampleGrassExclusion::RequestRebuild(Actor->GetWorld());
		}
		// Dragging spline points, and undoing it, only touches the spline, so the grass needs a nudge to pick up the new shape.
		RebuildIfCoverageSpline(Object);
	}

	/** Sculpting changes the heightmap without a streaming or physics event, so listen for the Landscape's own change event. */
	void OnPostWorldInitialization(UWorld* World, const UWorld::InitializationValues)
	{
		if (const ULandscapeSubsystem* Landscapes = World ? World->GetSubsystem<ULandscapeSubsystem>() : nullptr)
		{
			// A world can initialize again without a cleanup in between, so drop the old binding first.
			FDelegateHandle PreviousHandle;
			if (LandscapeDataChangedHandles.RemoveAndCopyValue(World, PreviousHandle))
			{
				Landscapes->OnLandscapeProxyComponentDataChanged().Remove(PreviousHandle);
			}
			LandscapeDataChangedHandles.Add(World, Landscapes->OnLandscapeProxyComponentDataChanged().AddRaw(this, &FGridSampleGrassModule::OnLandscapeDataChanged));
		}
	}

	void OnLandscapeDataChanged(ALandscapeProxy* Proxy, const FLandscapeProxyComponentDataChangedParams&)
	{
		if (Proxy)
		{
			RequestHeightRefresh(Proxy->GetWorld());
		}
	}

	void OnPreviewPlatformChanged(EShaderPlatform)
	{
		for (UGridSampleGrassComponent* Component : TObjectRange<UGridSampleGrassComponent>())
		{
			if (Component->IsRegistered())
			{
				Component->ReregisterComponent();
			}
		}
	}

	TMap<TWeakObjectPtr<const UWorld>, TSet<TWeakObjectPtr<UStaticMesh>>> ExclusionMeshesByWorld;
	TMap<TWeakObjectPtr<UWorld>, FDelegateHandle> LandscapeDataChangedHandles;
	FDelegateHandle PostEngineInitHandle;
	/** Saved at registration, since the class may be gone by shutdown. */
	FName CustomizedClassName;
	FName VisualizedClassName;
	FDelegateHandle PreviewPlatformChangedHandle;
#endif
};

IMPLEMENT_MODULE(FGridSampleGrassModule, GridSampleGrass)
