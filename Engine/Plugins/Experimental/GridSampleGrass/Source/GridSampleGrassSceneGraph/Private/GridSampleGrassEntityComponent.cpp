// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GridSampleGrassEntityComponent.h"

#include "Algo/Compare.h"

#include "Entity.h"
#include "Bounded.h"
#include "MeshEntityComponent.h"
#include "UObject/Package.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "GridSampleGrassComponent.h"
#include "GridSampleGrassExclusion.h"
#include "GridSampleGrassExclusionEntityComponent.h"
#include "HAL/IConsoleManager.h"
#include "Math/InterpCurve.h"
#include "Misc/App.h"
#include "TransformEntityComponent.h"
#include "UObject/UObjectGlobals.h"
#include "VerseStm.h"
#include "Modules/ModuleManager.h"
#if WITH_EDITOR
#include "RenderingAvailable.h"
#include "AssetRegistry/AssetData.h"
#include "VerseAssetEditorUtils.h"
#include "ComponentVisualizer.h"
#include "ComponentVisualizers/EntityComponentVisualizer.h"
#include "Editor/UnrealEdEngine.h"
#include "EditorViewportClient.h"
#include "UnrealEdGlobals.h"
#include "DetailCategoryBuilder.h"
#include "DetailWidgetRow.h"
#include "ScopedTransaction.h"
#include "SceneManagement.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "DetailLayoutBuilder.h"
#include "IDetailPropertyRow.h"
#include "IDetailCustomization.h"
#include "PropertyHandle.h"
#include "PropertyEditorModule.h"
#include "VerseVM/VVMNames.h"
#endif

#include "GridSampleGrassSceneGraph.GridSampleGrass.gen.ipp"
#include "GridSampleGrass.grid_sample_grass_outline.gen.ipp"
#include "GridSampleGrass.grid_sample_grass_tuning.gen.ipp"
#include "GridSampleGrass.grid_sample_grass_preset.gen.ipp"
#include "GridSampleGrass.grid_sample_grass_component.gen.ipp"

bool GridSampleGrassSceneGraph::IsGrassEnabled()
{
	static const IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("r.GridSampleGrass"));
	return Enabled && Enabled->GetInt() != 0;
}

static void StartMeshPolling(UObject* Owner, FTSTicker::FDelegateHandle& Handle, FTickerDelegate Refresh)
{
	check(IsInGameThread());
	FTSTicker::RemoveTicker(Handle);
	constexpr float Interval = 1.0f;
	static uint32 NextPhase = 0;
	const float InitialDelay = Interval * (1 + NextPhase++ % 16) / 16.0f;
	Handle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(Owner, [Owner, &Handle, Refresh, InitialDelay](float DeltaSeconds)
	{
		Handle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateWeakLambda(Owner, [&Handle, Refresh](float DeltaSeconds)
		{
			// Store the next handle first, so removing the component during refresh cancels it too.
			Handle = FTSTicker::GetCoreTicker().AddTicker(Refresh, Interval);
			Refresh.Execute(DeltaSeconds);
			return false;
		}), InitialDelay);
		Refresh.Execute(DeltaSeconds);
		return false;
	}));
}

TArray<GridSampleGrassSceneGraph::FMeshObserver::FRenderCheck> GridSampleGrassSceneGraph::FMeshObserver::RenderChecks;
FTSTicker::FDelegateHandle GridSampleGrassSceneGraph::FMeshObserver::RenderTickerHandle;

bool GridSampleGrassSceneGraph::FMeshObserver::TickRenderOverrides(float DeltaSeconds)
{
	check(IsInGameThread());
	if (IsGrassEnabled() && !IsGarbageCollecting() && !UE::IsSavingPackage())
	{
		static uint64 CheckSerial = 0;
		++CheckSerial;
		// Keep the common check contiguous, so static prefabs only need their mesh's override flag.
		for (FRenderCheck& Check : RenderChecks)
		{
			verse::mesh_component* Mesh = Check.Mesh.Get();
			if (!Mesh || (!Mesh->HasRenderPoseOverride() && !Check.bHadRenderOverride))
			{
				continue;
			}
			Check.bHadRenderOverride = Mesh->HasRenderPoseOverride();
			if (UpdateRenderOverrides(*Mesh, *Check.Subscription) && Check.Observer->LastRenderCheck != CheckSerial)
			{
				Check.Observer->LastRenderCheck = CheckSerial;
				FUpdateConnectorWeak Signal(Check.Observer->ChangeSignal);
				if (Signal.IsActive())
				{
					// Signal queues work, so owner callbacks run later and cannot change this list mid-check.
					FExecutionManager::Get().Signal(Signal);
				}
			}
		}
	}
	return true;
}

void GridSampleGrassSceneGraph::FMeshObserver::Start(verse::component* InOwner, bool bInIncludeDescendants, FSimpleDelegate InRefresh)
{
	check(IsInGameThread());
	if (IsActive() && Owner == InOwner && bIncludeDescendants == bInIncludeDescendants)
	{
		return;
	}
	Stop();
	Owner = InOwner;
	bIncludeDescendants = bInIncludeDescendants;
	Refresh = MoveTemp(InRefresh);
	StartMeshPolling(InOwner, PollTickerHandle, FTickerDelegate::CreateWeakLambda(InOwner, [this](float DeltaSeconds)
	{
		Scan();
		return true;
	}));
	Scan();
}

void GridSampleGrassSceneGraph::FMeshObserver::GatherVisibleMeshes(TArray<GridSampleGrassExclusion::FMeshInstance>& OutMeshes) const
{
	OutMeshes.Reset();
	for (const FMeshSubscription& Entry : Meshes)
	{
		verse::mesh_component* Mesh = Entry.Mesh.Get();
		const bool bInScene = Mesh && Mesh->IsInScene();
		const bool bVisible = Mesh && Mesh->IsEnabled() && Mesh->IsVisible();
		if (Mesh && GridSampleGrassExclusion::CountsTowardShape(bInScene, bVisible, Mesh->IsEditorOnly()))
		{
			FBoundedBox LocalBounds;
			Mesh->GetBoundedLocalBox(LocalBounds);
			const FTransform Transform = Mesh->GetRenderTransform();
			if (LocalBounds.bValid && !Transform.ContainsNaN())
			{
				OutMeshes.Emplace(Cast<UStaticMesh>(Mesh->GetUEAsset()), FBoundedBox::ToFBox(LocalBounds), Transform);
			}
		}
	}
}

void GridSampleGrassSceneGraph::FMeshObserver::ClearSubscriptions()
{
	for (FMeshSubscription& Subscription : Meshes)
	{
		if (verse::mesh_component* Mesh = Subscription.Mesh.Get())
		{
			Mesh->GetOnEnabledChangedDelegate().Remove(Subscription.EnabledChangedHandle);
		}
		if (Subscription.RenderCheckIndex != INDEX_NONE)
		{
			RenderChecks.RemoveAtSwap(Subscription.RenderCheckIndex, EAllowShrinking::No);
			if (RenderChecks.IsValidIndex(Subscription.RenderCheckIndex))
			{
				RenderChecks[Subscription.RenderCheckIndex].Subscription->RenderCheckIndex = Subscription.RenderCheckIndex;
			}
		}
	}
	if (RenderChecks.IsEmpty())
	{
		FTSTicker::RemoveTicker(RenderTickerHandle);
		RenderTickerHandle.Reset();
	}
	Meshes.Reset();
	TransformSources.Reset();
	if (UpdateConnector.IsConnected())
	{
		FExecutionManager::Get().Unregister(UpdateConnector);
	}
	if (ChangeSignal.IsConnected())
	{
		FExecutionManager::Get().Unregister(ChangeSignal);
	}
}

void GridSampleGrassSceneGraph::FMeshObserver::Stop()
{
	if (Owner.IsExplicitlyNull())
	{
		return;
	}
	check(IsInGameThread());
	FTSTicker::RemoveTicker(PollTickerHandle);
	PollTickerHandle.Reset();
	ClearSubscriptions();
	Owner.Reset();
	Refresh.Unbind();
}

bool GridSampleGrassSceneGraph::FMeshObserver::UpdateRenderOverrides(const verse::mesh_component& Mesh, FMeshSubscription& Subscription)
{
	// Where the mesh is drawn, kept only while that is not where it is simulated.
	const TOptional<FTransform> RenderTransform = Mesh.HasRenderPoseOverride() ? TOptional<FTransform>(Mesh.GetRenderTransform()) : TOptional<FTransform>();
	const bool bRenderTransformChanged = RenderTransform.IsSet() != Subscription.RenderTransform.IsSet() || (RenderTransform.IsSet() && !RenderTransform->Equals(*Subscription.RenderTransform, UE_DOUBLE_SMALL_NUMBER));
	if (bRenderTransformChanged)
	{
		Subscription.RenderTransform = RenderTransform;
		return true;
	}
	return false;
}

void GridSampleGrassSceneGraph::FMeshObserver::Scan()
{
	if (IsGarbageCollecting() || UE::IsSavingPackage())
	{
		return;
	}
	verse::component* Component = Owner.Get();
	if (!Component || !Component->IsInScene() || !Component->GetEntity())
	{
		Stop();
		return;
	}
	if (!IsGrassEnabled())
	{
		return;
	}
	TArray<TWeakObjectPtr<verse::mesh_component>> NewMeshes;
	TArray<FUpdateConnectorWeak> NewTransformSources;
	const auto GatherEntity = [&NewMeshes, &NewTransformSources](verse::entity* Entity)
	{
		FForEachEntityComponentHelper::ForEachComponent(Entity, [&NewMeshes, &NewTransformSources, Entity](verse::component* Candidate)
		{
			if (verse::mesh_component* Mesh = Cast<verse::mesh_component>(Candidate); Mesh && !Mesh->IsEditorOnly())
			{
				// Watch disabled meshes too, so enabling one does not wait for the fallback scan.
				NewMeshes.Add(Mesh);
				if (verse::transform_component* Transform = Entity->GetComponentByType<verse::transform_component>())
				{
					NewTransformSources.AddUnique(Transform->GetTransformChangedConnector());
				}
			}
			return true;
		});
		return true;
	};
	if (bIncludeDescendants)
	{
		FForEachEntityHelper::ForEachEntityAndDescendants(Component->GetEntity(), GatherEntity);
	}
	else
	{
		GatherEntity(Component->GetEntity());
	}
	const bool bSameMeshes = Algo::Compare(Meshes, NewMeshes, [](const FMeshSubscription& Subscription, const TWeakObjectPtr<verse::mesh_component>& Mesh)
	{
		return Subscription.Mesh == Mesh;
	});
	if (!ChangeSignal.IsConnected() || !bSameMeshes || TransformSources != NewTransformSources)
	{
		ClearSubscriptions();
		Meshes.Reserve(NewMeshes.Num());
		TransformSources = MoveTemp(NewTransformSources);
		// Keep refreshes event driven even if all mesh transform sources disappear.
		ChangeSignal = FExecutionManager::Get().RegisterSyncNode(TEXT("GridSampleGrass.MeshChanged"), true, FUpdateDependencies());
		FUpdateDependencies Dependencies;
		Dependencies.SignaledBy = TransformSources;
		Dependencies.SignaledBy.Add(ChangeSignal);
		UpdateConnector = UWorldExecutionSubsystem::GetEndFrameOrGlobal(Component->GetWorld()).RegisterFunction(TEXT("GridSampleGrass.MeshUpdate"), [Callback = Refresh](float DeltaSeconds)
		{
			AutoRTFM::OnCommit([Callback]()
			{
				if (IsGrassEnabled())
				{
					Callback.ExecuteIfBound();
				}
			});
		}, Dependencies);
		for (const TWeakObjectPtr<verse::mesh_component>& WeakMesh : NewMeshes)
		{
			verse::mesh_component* Mesh = WeakMesh.Get();
			if (!Mesh)
			{
				continue;
			}
			const auto SignalRefresh = [WeakOwner = Owner, Signal = FUpdateConnectorWeak(ChangeSignal)](verse::mesh_component&)
			{
				AutoRTFM::OnCommit([WeakOwner, Signal]() mutable
				{
					if (WeakOwner.IsValid() && Signal.IsActive())
					{
						FExecutionManager::Get().Signal(Signal);
					}
				});
			};
			Meshes.Add({WeakMesh, Mesh->GetOnEnabledChangedDelegate().AddWeakLambda(Component, SignalRefresh)});
		}
	}
	// Register after the array is complete, so subscription addresses stay fixed until cleanup.
	for (FMeshSubscription& Subscription : Meshes)
	{
		if (verse::mesh_component* Mesh = Subscription.Mesh.Get())
		{
			if (Subscription.RenderCheckIndex == INDEX_NONE)
			{
				Subscription.RenderCheckIndex = RenderChecks.Add({Subscription.Mesh, this, &Subscription, false});
			}
			UpdateRenderOverrides(*Mesh, Subscription);
			RenderChecks[Subscription.RenderCheckIndex].bHadRenderOverride = Mesh->HasRenderPoseOverride();
		}
	}
	if (!RenderChecks.IsEmpty() && !RenderTickerHandle.IsValid())
	{
		RenderTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&FMeshObserver::TickRenderOverrides));
	}
	// Mesh assets and bounds can change without a transform or enabled notification.
	const FSimpleDelegate Callback = Refresh;
	AutoRTFM::OnCommit([Callback]() { Callback.ExecuteIfBound(); });
}

void FGridSampleGrassEntityOutline::Sample(TArray<FVector2D>& OutPoints, int32 SamplesPerSegment) const
{
	OutPoints.Reset();
	// Leave room for exclusions so a single grass outline is not dropped.
	constexpr int32 MaxInclusionVertices = GridSampleGrassExclusion::MaxCoverageVertices - GridSampleGrassExclusion::ReservedExclusionVertices;
	if ((!bSmooth && Points.Num() <= MaxInclusionVertices) || Points.Num() < 3 || Points.ContainsByPredicate([](const FVector2D& Point) { return Point.ContainsNaN(); }))
	{
		OutPoints = Points;
		return;
	}
	FInterpCurveVector2D Curve;
	Curve.Points.Reserve(Points.Num());
	for (int32 Index = 0; Index < Points.Num(); ++Index)
	{
		// Keys are already ordered, so no insertion search is needed.
		Curve.Points.Emplace((float)Index, Points[Index]);
		Curve.Points.Last().InterpMode = bSmooth ? CIM_CurveAuto : CIM_Linear;
	}
	Curve.SetLoopKey((float)Points.Num());
	Curve.AutoSetTangents(0.0f, false);
	const int32 NumSamples = (int32)FMath::Min<int64>((int64)Points.Num() * FMath::Clamp(SamplesPerSegment, 1, 32), MaxInclusionVertices);
	OutPoints.Reserve(NumSamples);
	for (int32 Index = 0; Index < NumSamples; ++Index)
	{
		OutPoints.Add(Curve.Eval((float)((double)Index * Points.Num() / NumSamples), FVector2D::ZeroVector));
	}
}

namespace verse
{
GRID_SAMPLE_GRASS_COMPONENT_IMPL();

UClass* grid_sample_grass_preset::GetAssetStaticClass() const { return UGridSampleGrassPreset::StaticClass(); }

void GridSampleGrass::MakeDefaultTuning(FGridSampleGrassTuning& Tuning)
{
	Tuning = GetDefault<UGridSampleGrassComponent>()->Tuning;
}

void grid_sample_grass_component::OnInitializedInternal()
{
	Super::OnInitializedInternal();
	TransformComponent = UE::SceneGraphAPI::GetOrCreateComponentByType<transform_component>(Entity);
	MigrateOldShape();
}

void grid_sample_grass_component::MigrateOldShape()
{
	// Older content saved one outline and used it whenever it had points. It becomes the first outline of the list, shown as a custom outline.
	if (_Outline.Get().Points.Num() >= GridSampleGrassExclusion::FSettings::MinOutlinePoints && _Outlines.Get().IsEmpty())
	{
		_Outlines.Set(TArray<FGridSampleGrassEntityOutline>{ _Outline.Get() }, this);
		_Shape.Set(Egrid_sample_grass_exclusion_shape::CustomOutline, this);
	}
	if (!_Outline.Get().Points.IsEmpty())
	{
		_Outline.Set(FGridSampleGrassEntityOutline(), this);
	}
	// Older content could also ignore its meshes and grow on a rectangle of a typed size. That rectangle becomes a custom outline, and the switch goes back on so this happens once.
	if (!_UseOwnerBounds.Get())
	{
		const double HalfWidthCm = _HalfWidthCm.Get();
		const double HalfDepthCm = _HalfDepthCm.Get();
		if (_Outlines.Get().IsEmpty() && HalfWidthCm > 0.0 && HalfDepthCm > 0.0)
		{
			FGridSampleGrassEntityOutline Rectangle;
			Rectangle.Points = { FVector2D(-HalfWidthCm, -HalfDepthCm), FVector2D(HalfWidthCm, -HalfDepthCm), FVector2D(HalfWidthCm, HalfDepthCm), FVector2D(-HalfWidthCm, HalfDepthCm) };
			_Outlines.Set(TArray<FGridSampleGrassEntityOutline>{ Rectangle }, this);
			_Shape.Set(Egrid_sample_grass_exclusion_shape::CustomOutline, this);
		}
		_UseOwnerBounds.Set(true, this);
	}
}

void grid_sample_grass_component::OnUninitializingInternal()
{
	TransformComponent.Reset();
	Super::OnUninitializingInternal();
}

void grid_sample_grass_component::OnAddedToSceneInternal()
{
	Super::OnAddedToSceneInternal();
	StartGrass();
}

void grid_sample_grass_component::StartGrass()
{
	UWorld* World = GetWorld();
	if (!FApp::CanEverRender() || !World || World->GetNetMode() == NM_DedicatedServer)
	{
		return;
	}
	FieldSubsystem = World->GetSubsystem<UGridSampleGrassFieldSubsystem>();
	UpdateMeshTracking();
	if (FieldSubsystem.IsValid())
	{
		FieldSubsystem->AddMember(this, FGridSampleGrassGatherMember::CreateUObject(this, &ThisClass::GatherFieldMember), FGridSampleGrassReportIssue::CreateUObject(this, &ThisClass::SetMemberIssue));
	}
	// Follow final transforms in both editor and game worlds, including late prefab movement.
	FUpdateDependencies Dependencies;
	Dependencies.SignaledBy.Add(TransformComponent->GetTransformChangedConnector());
	TransformConnector = UWorldExecutionSubsystem::GetEndFrameOrGlobal(World).RegisterObject(this, (TUObjectExecuteFn)&ThisClass::UpdateTransform, Dependencies);
#if WITH_EDITOR
	PropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddUObject(this, &ThisClass::OnObjectPropertyChanged);
#endif
}

#if WITH_EDITOR
UE::RenderCore::FOnRenderingAvailableRegistration grid_sample_grass_component::RenderingAvailableRegistration(ERenderingAvailablePhase::Dependents, &grid_sample_grass_component::HandleRenderingAvailable);

void grid_sample_grass_component::HandleRenderingAvailable()
{
	// StaticClass falls back to UObject while the Verse class is unbound, which the iterator would downcast.
	if (StaticClass() == UObject::StaticClass())
	{
		return;
	}

	UE::RenderCore::RedoForAllObjects<grid_sample_grass_component>([](grid_sample_grass_component& Component)
	{
		// The transform connector is registered once the start got past the render check.
		if (!Component.IsInScene() || Component.TransformConnector.IsConnected())
		{
			return;
		}
		// The start follows the transform component found when the component initialized, which can have been removed from the
		// entity since, even if it is still alive.
		const entity* OwningEntity = Component.GetEntity();
		if (OwningEntity && Component.TransformComponent.IsValid() && Component.TransformComponent.Get() == OwningEntity->GetTransformComponent())
		{
			Component.StartGrass();
		}
	});
}
#endif // WITH_EDITOR

void grid_sample_grass_component::OnRemovingFromSceneInternal()
{
	StopGrass();
	Super::OnRemovingFromSceneInternal();
}

void grid_sample_grass_component::BeginDestroy()
{
	StopGrass();
	Super::BeginDestroy();
}

void grid_sample_grass_component::StopGrass()
{
	MeshObserver.Stop();
	if (BoundPreset.IsValid())
	{
		BoundPreset->GetOnAssetPathNameReplicated().RemoveAll(this);
		BoundPreset.Reset();
	}
	if (TransformConnector.IsConnected())
	{
		FExecutionManager::Get().Unregister(TransformConnector);
	}
#if WITH_EDITOR
	FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(PropertyChangedHandle);
	PropertyChangedHandle.Reset();
#endif
	if (FieldSubsystem.IsValid())
	{
		for (UGridSampleGrassPieceSource* Piece : ExtraPieces)
		{
			FieldSubsystem->RemoveMember(Piece);
		}
		FieldSubsystem->RemoveMember(this);
	}
	ExtraPieces.Reset();
	FieldSubsystem.Reset();
	MemberIssue = EGridSampleGrassMemberIssue::None;
}

void grid_sample_grass_component::RefreshGrass()
{
	// A rolled-back Verse setting must not change the rendered field.
	AutoRTFM::OnCommit([WeakThis = TWeakObjectPtr<grid_sample_grass_component>(this)]
	{
		if (grid_sample_grass_component* Component = WeakThis.Get(); Component && Component->FieldSubsystem.IsValid())
		{
			Component->UpdateMeshTracking();
			Component->FieldSubsystem->MarkMemberDirty(Component);
			Component->SyncExtraPieces(true);
		}
	});
}

void grid_sample_grass_component::UpdateTransform(float DeltaSeconds) { RefreshGrass(); }

UGridSampleGrassComponent* grid_sample_grass_component::GetField() const
{
	return FieldSubsystem.IsValid() ? FieldSubsystem->FindMemberField(*this) : nullptr;
}

void grid_sample_grass_component::GatherFieldMember(FGridSampleGrassMemberData& Data)
{
	MemberIssue = EGridSampleGrassMemberIssue::None;
	const TOptional<TNonNullPtr<grid_sample_grass_preset>>& Preset = _Preset.Get();
	grid_sample_grass_preset* Asset = Preset.IsSet() ? Preset.GetValue().Get() : nullptr;
	if (BoundPreset.Get() != Asset)
	{
		if (BoundPreset.IsValid())
		{
			BoundPreset->GetOnAssetPathNameReplicated().RemoveAll(this);
		}
		BoundPreset = Asset;
		if (Asset)
		{
			// The asset path can arrive after the replicated component property.
			Asset->GetOnAssetPathNameReplicated().AddUObject(this, &ThisClass::RefreshGrass);
		}
	}
	FillMemberSettings(Data);
	MemberIssue = Preset.IsSet() && !Data.Preset.IsValid() ? EGridSampleGrassMemberIssue::PresetUnavailable : EGridSampleGrassMemberIssue::None;
	bool bPiecesChanged = false;
	if (Data.bEnabled && TransformComponent.IsValid())
	{
		bPiecesChanged = UpdateOwnerMeshOutline();
	}
	// With no mesh to follow and no outline drawn there is nothing to grow on.
	if (Data.bEnabled && TransformComponent.IsValid() && NumPieces() > 0)
	{
		Data.Issue = BuildOutline(Data.Outline);
	}
	else
	{
		Data.bEnabled = false;
	}
	SyncExtraPieces(bPiecesChanged);
}

void grid_sample_grass_component::FillMemberSettings(FGridSampleGrassMemberData& Data)
{
	const bool bHasPreset = _Preset.Get().IsSet();
	if (!bHasPreset && !LocalPreset)
	{
		LocalPreset = NewObject<UGridSampleGrassPreset>(this, NAME_None, RF_Transient);
		LocalPreset->Tuning = _Tuning.Get();
	}
	Data.Preset = bHasPreset ? GetPresetAsset() : LocalPreset.Get();
	Data.bEnabled = _Enabled.Get() && IsInScene().IsSet();
	Data.bLandscape = _UseLandscapeHeight.Get();
	Data.bHideBelowField = _HideBelowField.Get();
	Data.HideBelowFieldOffsetCm = (float)_HideBelowFieldOffsetCm.Get();
#if WITH_EDITOR
	Data.bEnabled &= GetWorld()->IsGameWorld() || !bHiddenInEditor;
#endif
}

void grid_sample_grass_component::SyncExtraPieces(bool bMarkDirty)
{
	// The first outline is this component's own patch. Every further mesh piece or custom outline registers as a patch of its own, so the field treats it like any other.
	const int32 NumWanted = FieldSubsystem.IsValid() ? FMath::Max(NumPieces() - 1, 0) : 0;
	while (ExtraPieces.Num() > NumWanted)
	{
		if (FieldSubsystem.IsValid())
		{
			FieldSubsystem->RemoveMember(ExtraPieces.Last());
		}
		ExtraPieces.Pop();
	}
	if (!FieldSubsystem.IsValid())
	{
		return;
	}
	if (bMarkDirty)
	{
		for (UGridSampleGrassPieceSource* Piece : ExtraPieces)
		{
			FieldSubsystem->MarkMemberDirty(Piece);
		}
	}
	while (ExtraPieces.Num() < NumWanted)
	{
		UGridSampleGrassPieceSource* Piece = NewObject<UGridSampleGrassPieceSource>(this, NAME_None, RF_Transient);
		ExtraPieces.Add(Piece);
		// Pieces only come and go at the end of the list, so the number bound here stays right.
		FieldSubsystem->AddMember(Piece, FGridSampleGrassGatherMember::CreateUObject(this, &ThisClass::GatherExtraPiece, ExtraPieces.Num()));
	}
}

void grid_sample_grass_component::GatherExtraPiece(FGridSampleGrassMemberData& Data, int32 Piece)
{
	if (Piece >= NumPieces() || !TransformComponent.IsValid())
	{
		return;
	}
	FillMemberSettings(Data);
	if (Data.bEnabled)
	{
		Data.Issue = BuildOutline(Data.Outline, Piece);
	}
}

FTransform grid_sample_grass_component::GetGrassTransform() const
{
	FTransform Frame = TransformComponent.IsValid() ? TransformComponent->GetGlobalFTransform() : FTransform::Identity;
	if (UsesMeshFootprint() && !_UseLandscapeHeight.Get())
	{
		// The entity pivot can be anywhere inside the mesh, so lift the grass onto the mesh top.
		Frame.AddToTranslation(Frame.TransformVector(FVector(0.0, 0.0, OwnerMeshTopCm)));
	}
	return Frame;
}

TArray<FGridSampleGrassEntityOutline> grid_sample_grass_component::MakeDefaultOutlines() const
{
	TArray<FGridSampleGrassEntityOutline> Outlines;
	if (UsesMeshFootprint())
	{
		for (const TArray<FVector2D>& Piece : OwnerMeshPieces)
		{
			Outlines.AddDefaulted_GetRef().Points = Piece;
		}
		return Outlines;
	}
	// With no mesh to copy, start from a square that is easy to find and drag into place.
	constexpr double HalfSizeCm = 500.0;
	Outlines.AddDefaulted_GetRef().Points = { FVector2D(-HalfSizeCm, -HalfSizeCm), FVector2D(HalfSizeCm, -HalfSizeCm), FVector2D(HalfSizeCm, HalfSizeCm), FVector2D(-HalfSizeCm, HalfSizeCm) };
	return Outlines;
}

int32 grid_sample_grass_component::NumPieces() const
{
	if (UsesMeshFootprint())
	{
		return OwnerMeshPieces.Num();
	}
	int32 NumUsable = 0;
	for (const FGridSampleGrassEntityOutline& Outline : _Outlines.Get())
	{
		NumUsable += (HasCustomOutlineShape() && Outline.Points.Num() >= GridSampleGrassExclusion::FSettings::MinOutlinePoints) ? 1 : 0;
	}
	return NumUsable;
}

void grid_sample_grass_component::GetPieceOutline(int32 Piece, TArray<FVector2D>& OutPoints) const
{
	// Rendering and the editor preview use the same outlines and sampling settings.
	OutPoints.Reset();
	if (UsesMeshFootprint())
	{
		if (OwnerMeshPieces.IsValidIndex(Piece))
		{
			OutPoints = OwnerMeshPieces[Piece];
		}
		return;
	}
	if (!UsesCustomOutline())
	{
		return;
	}
	const UGridSampleGrassPreset* Preset = GetPresetAsset();
	const int32 SamplesPerSegment = Preset ? Preset->Tuning.CoverageSplineSamplesPerSegment : _Tuning.Get().CoverageSplineSamplesPerSegment;
	int32 NumUsable = 0;
	for (const FGridSampleGrassEntityOutline& Outline : _Outlines.Get())
	{
		if (Outline.Points.Num() >= GridSampleGrassExclusion::FSettings::MinOutlinePoints && NumUsable++ == Piece)
		{
			Outline.Sample(OutPoints, SamplesPerSegment);
			return;
		}
	}
}

EGridSampleGrassMemberIssue grid_sample_grass_component::BuildOutline(FGridSampleGrassMemberOutline& OutOutline, int32 Piece) const
{
	const FTransform Frame = GetGrassTransform();
	const FVector Scale = Frame.GetScale3D();
	TArray<FVector2D> Points;
	GetPieceOutline(Piece, Points);
	FVector2D Extent(1.0);
	for (FVector2D& Point : Points)
	{
		// The shared actor outline builder takes centimeters without transform scale.
		Point *= FVector2D(Scale.X, Scale.Y);
		Extent.X = FMath::Max(Extent.X, FMath::Abs(Point.X));
		Extent.Y = FMath::Max(Extent.Y, FMath::Abs(Point.Y));
	}
	return OutOutline.Build(Frame, Extent, MoveTemp(Points));
}

void grid_sample_grass_component::SetOutlines(const TArray<FGridSampleGrassEntityOutline>& Outlines)
{
	_Outlines.Set(Outlines, this);
	RefreshGrass();
}

void grid_sample_grass_component::OnRep__Outlines() { RefreshGrass(); }

void grid_sample_grass_component::OnRep__Outline()
{
	MigrateOldShape();
	RefreshGrass();
}

void grid_sample_grass_component::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);
	grid_sample_grass_component* Grass = CastChecked<grid_sample_grass_component>(InThis);
	Collector.AddReferencedObject(Grass->LocalPreset, InThis);
	Collector.AddReferencedObjects(Grass->ExtraPieces, InThis);
#if WITH_EDITOR
	Collector.AddReferencedObject(Grass->OutlinePreview, InThis);
#endif
}

UGridSampleGrassPreset* grid_sample_grass_component::GetPresetAsset() const
{
	const TOptional<TNonNullPtr<grid_sample_grass_preset>>& Preset = _Preset.Get();
	return Preset.IsSet() ? Preset.GetValue()->Get<UGridSampleGrassPreset>() : nullptr;
}

void grid_sample_grass_component::SetPresetAsset(UGridSampleGrassPreset* Preset)
{
	TOptional<TNonNullPtr<grid_sample_grass_preset>> Reference;
	if (Preset)
	{
#if WITH_EDITOR
		// The asset picker records overrides so prefab saves keep the selected preset.
		grid_sample_grass_preset* Wrapper = CastChecked<grid_sample_grass_preset>(UE::VerseAssetsEditor::NewVerseAsset(this, grid_sample_grass_preset::StaticClass(), FAssetData(Preset)));
#else
		grid_sample_grass_preset* Wrapper = NewObject<grid_sample_grass_preset>(this, NAME_None, RF_Transactional);
		Wrapper->SetAssetPath(Preset->GetPathName());
#endif
		Reference = TNonNullPtr<grid_sample_grass_preset>(Wrapper);
	}
	SetPreset(Eaccessor{}, Reference);
}

#if WITH_EDITOR
void grid_sample_grass_component::SetLocalTuning(const FGridSampleGrassTuning& Tuning)
{
	_Tuning.Set(Tuning, this);
	OnTuningChanged();
}

#endif

void grid_sample_grass_component::OnTuningChanged()
{
	AutoRTFM::OnCommit([WeakThis = TWeakObjectPtr<grid_sample_grass_component>(this)]
	{
		if (grid_sample_grass_component* Component = WeakThis.Get())
		{
			if (Component->LocalPreset)
			{
				Component->LocalPreset->Tuning = Component->_Tuning.Get();
				// Rebuild the rendered field too, so edits to local settings appear immediately.
				UGridSampleGrassFieldSubsystem::NotifyPresetChanged(Component->LocalPreset);
			}
			Component->RefreshGrass();
		}
	});
}

// The three settings below are kept so older content and Verse code still load and compile. They no longer change the grass.
bool grid_sample_grass_component::GetUseOwnerBounds(Eaccessor) { return _UseOwnerBounds.Get(); }
void grid_sample_grass_component::SetUseOwnerBounds(Eaccessor, bool Value) {}
void grid_sample_grass_component::OnRep__UseOwnerBounds() {}

Egrid_sample_grass_exclusion_shape grid_sample_grass_component::GetShape(Eaccessor) { return _Shape.Get(); }
void grid_sample_grass_component::SetShape(Eaccessor, Egrid_sample_grass_exclusion_shape Value)
{
	if (_Shape.Get() != Value)
	{
		_Shape.Set(Value, this);
		RefreshGrass();
	}
}
void grid_sample_grass_component::OnRep__Shape() { RefreshGrass(); }

bool grid_sample_grass_component::UpdateOwnerMeshOutline()
{
	TArray<GridSampleGrassExclusion::FMeshInstance> Meshes;
	if (TransformComponent.IsValid() && MeshObserver.IsActive())
	{
		MeshObserver.GatherVisibleMeshes(Meshes);
	}
	if (Meshes.IsEmpty())
	{
		const bool bHadOutline = !OwnerMeshPieces.IsEmpty();
		OwnerMeshPieces.Reset();
		TracedMeshes.Reset();
		return bHadOutline;
	}
	const FTransform Frame = TransformComponent->GetGlobalFTransform();
	TArray<GridSampleGrassExclusion::FMeshInstance> RelativeMeshes = Meshes;
	for (GridSampleGrassExclusion::FMeshInstance& Mesh : RelativeMeshes)
	{
		Mesh.Transform = Mesh.Transform.GetRelativeTransform(Frame);
	}
	// Tracing walks every collision triangle, so it only runs when a mesh changed or moved against the entity.
	// Looser than an exact compare, so rounding noise from moving the entity together with its meshes does not trace again.
	constexpr double SameTransformTolerance = 1.e-4;
	if (Algo::Compare(RelativeMeshes, TracedMeshes, [SameTransformTolerance](const GridSampleGrassExclusion::FMeshInstance& A, const GridSampleGrassExclusion::FMeshInstance& B) { return A.Equals(B, SameTransformTolerance); }))
	{
		return false;
	}
	TracedMeshes = MoveTemp(RelativeMeshes);
	// Only the visible meshes count for the height, a tall hidden helper must not lift the grass.
	OwnerMeshTopCm = -TNumericLimits<double>::Max();
	for (const GridSampleGrassExclusion::FMeshInstance& Mesh : TracedMeshes)
	{
		OwnerMeshTopCm = FMath::Max(OwnerMeshTopCm, Mesh.LocalBounds.TransformBy(Mesh.Transform).Max.Z);
	}
	// Meshes that touch come out as one piece. Separate pieces come out one by one, largest first.
	TArray<TArray<FVector2D>> Pieces;
	GridSampleGrassExclusion::TraceMeshOutlines(Meshes, Frame, Pieces);
	// Every piece is a patch of its own in the field, so their number is limited. Scraps under a square metre are trim and gaps in the mesh, not ground worth a patch.
	constexpr int32 MaxMeshPieces = 8;
	constexpr double MinExtraPieceAreaCmSqr = 100.0 * 100.0;
	for (int32 Index = Pieces.Num() - 1; Index >= 0; --Index)
	{
		const TArray<FVector2D>& Piece = Pieces[Index];
		double TwiceArea = 0.0;
		for (int32 Point = 0, Previous = Piece.Num() - 1; Point < Piece.Num(); Previous = Point++)
		{
			TwiceArea += FVector2D::CrossProduct(Piece[Previous], Piece[Point]);
		}
		if (Index >= MaxMeshPieces || Piece.Num() < GridSampleGrassExclusion::FSettings::MinOutlinePoints || (Index > 0 && 0.5 * FMath::Abs(TwiceArea) < MinExtraPieceAreaCmSqr))
		{
			Pieces.RemoveAt(Index);
		}
	}
	const bool bChanged = Pieces != OwnerMeshPieces;
	OwnerMeshPieces = MoveTemp(Pieces);
	return bChanged;
}

void grid_sample_grass_component::UpdateMeshTracking()
{
	if (_Enabled.Get() && !UsesCustomOutline() && IsInScene())
	{
		MeshObserver.Start(this, true, FSimpleDelegate::CreateUObject(this, &ThisClass::OnOwnerMeshesChanged));
	}
	else
	{
		MeshObserver.Stop();
		UpdateOwnerMeshOutline();
	}
}

void grid_sample_grass_component::OnOwnerMeshesChanged()
{
	if (GridSampleGrassSceneGraph::IsGrassEnabled() && !IsGarbageCollecting() && !UE::IsSavingPackage() && UpdateOwnerMeshOutline())
	{
		RefreshGrass();
	}
}

TOptional<TNonNullPtr<grid_sample_grass_preset>> grid_sample_grass_component::GetPreset(Eaccessor) { return _Preset.Get(); }
void grid_sample_grass_component::SetPreset(Eaccessor, const TOptional<TNonNullPtr<grid_sample_grass_preset>>& Value)
{
	_Preset.Set(Value, this);
	RefreshGrass();
}
void grid_sample_grass_component::OnRep__Preset() { RefreshGrass(); }

void grid_sample_grass_component::Enable()
{
	SetEnabled(true);
}
void grid_sample_grass_component::Disable()
{
	SetEnabled(false);
}
TOptional<EVerseTrue> grid_sample_grass_component::IsEnabled() const
{
	return _Enabled.Get() ? TOptional<EVerseTrue>(EVerseTrue::Value) : TOptional<EVerseTrue>();
}

void grid_sample_grass_component::SetEnabled(bool Value)
{
	if (_Enabled.Get() != Value)
	{
		_Enabled.Set(Value, this);
		RefreshGrass();
	}
}
void grid_sample_grass_component::OnRep__Enabled() { RefreshGrass(); }

double grid_sample_grass_component::GetHalfWidthCm(Eaccessor) { return _HalfWidthCm.Get(); }
void grid_sample_grass_component::SetHalfWidthCm(Eaccessor, double Value) {}
void grid_sample_grass_component::OnRep__HalfWidthCm() {}

double grid_sample_grass_component::GetHalfDepthCm(Eaccessor) { return _HalfDepthCm.Get(); }
void grid_sample_grass_component::SetHalfDepthCm(Eaccessor, double Value) {}
void grid_sample_grass_component::OnRep__HalfDepthCm() {}

bool grid_sample_grass_component::GetUseLandscapeHeight(Eaccessor) { return _UseLandscapeHeight.Get(); }
void grid_sample_grass_component::SetUseLandscapeHeight(Eaccessor, bool Value)
{
	_UseLandscapeHeight.Set(Value, this);
	RefreshGrass();
}
void grid_sample_grass_component::OnRep__UseLandscapeHeight() { RefreshGrass(); }

bool grid_sample_grass_component::GetHideBelowField(Eaccessor) { return _HideBelowField.Get(); }
void grid_sample_grass_component::SetHideBelowField(Eaccessor, bool Value)
{
	_HideBelowField.Set(Value, this);
	RefreshGrass();
}
void grid_sample_grass_component::OnRep__HideBelowField() { RefreshGrass(); }

double grid_sample_grass_component::GetHideBelowFieldOffsetCm(Eaccessor) { return _HideBelowFieldOffsetCm.Get(); }
void grid_sample_grass_component::SetHideBelowFieldOffsetCm(Eaccessor, double Value)
{
	_HideBelowFieldOffsetCm.Set(Value, this);
	RefreshGrass();
}
void grid_sample_grass_component::OnRep__HideBelowFieldOffsetCm() { RefreshGrass(); }

#if WITH_EDITOR
FText grid_sample_grass_component::GetPlacementIssue() const
{
	if (!_Enabled.Get())
	{
		return NSLOCTEXT("GridSampleGrass", "EntityDisabled", "This grass patch is disabled. Enable it to render grass.");
	}
	if (bHiddenInEditor)
	{
		return NSLOCTEXT("GridSampleGrass", "EntityHidden", "This grass patch is hidden in the editor.");
	}
	return GridSampleGrassEditing::GetMemberIssueText(MemberIssue);
}

FText grid_sample_grass_component::GetShapeSource() const
{
	if (UsesCustomOutline())
	{
		return NumPieces() > 1
			? FText::Format(NSLOCTEXT("GridSampleGrass", "ShapeCustomOutlinesInUse", "{0} custom outlines, each with its own grass."), NumPieces())
			: NSLOCTEXT("GridSampleGrass", "ShapeCustomOutlineInUse", "Custom outline.");
	}
	if (!UsesMeshFootprint())
	{
		return HasCustomOutlineShape()
			? NSLOCTEXT("GridSampleGrass", "ShapeNoOutline", "No custom outline with three or more points yet, so there is no grass. Press Create Outline.")
			: NSLOCTEXT("GridSampleGrass", "ShapeNoMesh", "No visible mesh on this entity or below it, so there is no grass. Add a mesh, or set Shape to Custom Outline and draw one.");
	}
	if (HasCustomOutlineShape())
	{
		return NSLOCTEXT("GridSampleGrass", "ShapeCustomOutlineEmpty", "No custom outline with three or more points yet. Press Create Outline, until then the grass follows the mesh footprint.");
	}
	return OwnerMeshPieces.Num() > 1
		? FText::Format(NSLOCTEXT("GridSampleGrass", "ShapeOwnerMeshPieces", "Mesh footprint in {0} separate pieces. Follows the outline of each piece seen from above and sits on top of the meshes."), OwnerMeshPieces.Num())
		: NSLOCTEXT("GridSampleGrass", "ShapeOwnerMesh", "Mesh footprint. Follows the outline of the meshes seen from above and sits on top of them.");
}

UGridSampleGrassOutlineComponent* grid_sample_grass_component::GetOutlinePreview()
{
	if (!OutlinePreview)
	{
		// The editor bridge needs a component for picking. Shape data stays on the entity.
		OutlinePreview = NewObject<UGridSampleGrassOutlineComponent>(this, NAME_None, RF_Transient);
	}
	return OutlinePreview;
}

void grid_sample_grass_component::EditOutlines(const TArray<FGridSampleGrassEntityOutline>& Outlines, EPropertyChangeType::Type ChangeType)
{
	GridSampleGrassEditing::EditProperty(*this, Verse::Names::VersePropToUEFName(TEXT("_Outlines")), [this, &Outlines]() { SetOutlines(Outlines); }, ChangeType);
}

void grid_sample_grass_component::SetHiddenInEditor(bool bHidden)
{
	bHiddenInEditor = bHidden;
	RefreshGrass();
}

void grid_sample_grass_component::PostEditUndo()
{
	Super::PostEditUndo();
	OnTuningChanged();
}

void grid_sample_grass_component::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
	FGridSampleGrassTuning Tuning = _Tuning.Get();
	GridSampleGrassEditing::SanitizeTuning(Tuning);
	GridSampleGrassEditing::RefreshResolvedSummaries(Tuning);
	_Tuning.Set(Tuning, this);
	if (!(Event.ChangeType & EPropertyChangeType::Interactive) && (!Event.MemberProperty || Event.MemberProperty->GetFName() == Verse::Names::VersePropToUEFName(TEXT("_Tuning"))))
	{
		OnTuningChanged();
	}
	Super::PostEditChangeProperty(Event);
	// Choosing the custom outline with nothing drawn yet starts from the shape the grass has, one outline for each piece.
	// Scene Graph has the component out of the scene during an edit, so this relies on the mesh pieces traced before it.
	if (Event.GetPropertyName() == Verse::Names::VersePropToUEFName(TEXT("_Shape")) && HasCustomOutlineShape() && !UsesCustomOutline())
	{
		EditOutlines(MakeDefaultOutlines());
	}
	RefreshGrass();
}

void grid_sample_grass_component::OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event)
{
	const TOptional<TNonNullPtr<grid_sample_grass_preset>>& Preset = _Preset.Get();
	// The wrapper broadcasts when its asset path is edited. Preset tuning has its own notification.
	if (Preset.IsSet() && Object == Preset.GetValue().Get())
	{
		RefreshGrass();
	}
}
#endif
}

#if WITH_EDITOR
namespace
{
	struct HGridSampleGrassOutlinePoint : HComponentVisProxy
	{
		DECLARE_HIT_PROXY();
		HGridSampleGrassOutlinePoint(const UActorComponent* Component, int32 InLoop, int32 InIndex) : HComponentVisProxy(Component, HPP_Foreground), Loop(InLoop), Index(InIndex) {}
		int32 Loop;
		int32 Index;
	};
	IMPLEMENT_HIT_PROXY(HGridSampleGrassOutlinePoint, HComponentVisProxy);

	/** The component an outline belongs to, either a grass patch or a grass exclusion. */
	struct FGridSampleGrassOutlineOwner
	{
		explicit FGridSampleGrassOutlineOwner(UObject* Object) : Grass(Cast<verse::grid_sample_grass_component>(Object)), Exclusion(Cast<verse::grid_sample_grass_exclusion_component>(Object)) {}
		bool IsValid() const { return Grass || Exclusion; }
		bool ShowsOutline() const { return Grass || Exclusion->HasCustomOutlineShape(); }
		/** Points can only be picked and dragged while the authored outline is the chosen shape. */
		bool HasHandles() const { return Grass ? Grass->HasCustomOutlineShape() : Exclusion->HasCustomOutlineShape(); }
		FTransform GetFrame() const { return Grass ? Grass->GetGrassTransform() : Exclusion->GetOutlineTransform(); }
		/** A grass patch can have several authored outlines, an exclusion has one. */
		int32 NumOutlines() const { return Grass ? Grass->GetOutlines().Num() : 1; }
		const FGridSampleGrassEntityOutline& GetOutline(int32 Loop) const { return Grass ? Grass->GetOutlines()[Loop] : Exclusion->GetOutline(); }
		UActorComponent* GetPreview() const { return Grass ? Grass->GetOutlinePreview() : Exclusion->GetOutlinePreview(); }
		void Edit(int32 Loop, const FGridSampleGrassEntityOutline& Outline, EPropertyChangeType::Type ChangeType = EPropertyChangeType::ValueSet) const
		{
			if (Grass)
			{
				TArray<FGridSampleGrassEntityOutline> Outlines(Grass->GetOutlines());
				Outlines[Loop] = Outline;
				Grass->EditOutlines(Outlines, ChangeType);
			}
			else
			{
				Exclusion->EditOutline(Outline, ChangeType);
			}
		}
		/** Every outline as straight pieces, for drawing. */
		void GetPieces(TArray<TArray<FVector2D>>& OutPieces) const
		{
			OutPieces.Reset();
			if (!Grass)
			{
				Exclusion->SampleOutline(OutPieces.AddDefaulted_GetRef());
				return;
			}
			for (int32 Piece = 0; Piece < Grass->NumPieces(); ++Piece)
			{
				Grass->GetPieceOutline(Piece, OutPieces.AddDefaulted_GetRef());
			}
		}
		bool HasIssue() const
		{
			FGridSampleGrassMemberOutline Validated;
			return Grass && Grass->BuildOutline(Validated) != EGridSampleGrassMemberIssue::None;
		}
		verse::grid_sample_grass_component* Grass;
		verse::grid_sample_grass_exclusion_component* Exclusion;
	};

	class FGridSampleGrassOutlineVisualizer final : public FComponentVisualizer
	{
	public:
		virtual bool ShouldAutoSelectElementOnHandleClick() const override { return false; }
		virtual UActorComponent* GetEditedComponent() const override { return GetOwner().IsValid() ? GetOwner().GetPreview() : nullptr; }
		virtual void EndEditing() override
		{
			Transaction.Reset();
			Edited.Reset();
			SelectedPoint = INDEX_NONE;
		}

		virtual void DrawVisualization(const UActorComponent* Component, const FSceneView*, FPrimitiveDrawInterface* PDI) override
		{
			// Saving a prefab rebuilds its placed copies, and the editor can still ask to draw the old one for a frame.
			if (!Component)
			{
				return;
			}
			const FGridSampleGrassOutlineOwner Source(Component->GetOuter());
			if (!Source.IsValid() || !Source.ShowsOutline())
			{
				return;
			}
			TArray<TArray<FVector2D>> Pieces;
			Source.GetPieces(Pieces);
			const FTransform Frame = Source.GetFrame();
			if (Frame.ContainsNaN())
			{
				return;
			}
			const FColor Color = Source.HasIssue() ? FColor::Red : FColor(90, 220, 110);
			for (const TArray<FVector2D>& Points : Pieces)
			{
				if (Points.ContainsByPredicate([](const FVector2D& Point) { return Point.ContainsNaN(); }))
				{
					continue;
				}
				for (int32 Index = 0; Index < Points.Num(); ++Index)
				{
					PDI->DrawLine(Frame.TransformPosition(FVector(Points[Index], 0.0)), Frame.TransformPosition(FVector(Points[(Index + 1) % Points.Num()], 0.0)), Color, SDPG_Foreground, 2.0f);
				}
			}
			if (!Source.HasHandles())
			{
				return;
			}
			for (int32 Loop = 0; Loop < Source.NumOutlines(); ++Loop)
			{
				const FGridSampleGrassEntityOutline& Outline = Source.GetOutline(Loop);
				for (int32 Index = 0; Index < Outline.Points.Num(); ++Index)
				{
					if (Outline.Points[Index].ContainsNaN())
					{
						continue;
					}
					PDI->SetHitProxy(new HGridSampleGrassOutlinePoint(Component, Loop, Index));
					const bool bSelected = Edited.Get() == Component->GetOuter() && Loop == SelectedLoop && Index == SelectedPoint;
					PDI->DrawPoint(Frame.TransformPosition(FVector(Outline.Points[Index], 0.0)), bSelected ? FColor::Orange : FColor::White, 12.0f, SDPG_Foreground);
					PDI->SetHitProxy(nullptr);
				}
			}
		}

		virtual bool VisProxyHandleClick(FEditorViewportClient*, HComponentVisProxy* Proxy, const FViewportClick&) override
		{
			if (!Proxy || !Proxy->IsA(HGridSampleGrassOutlinePoint::StaticGetType()) || !Proxy->Component.IsValid())
			{
				return false;
			}
			Edited = Proxy->Component->GetOuter();
			SelectedLoop = static_cast<HGridSampleGrassOutlinePoint*>(Proxy)->Loop;
			SelectedPoint = static_cast<HGridSampleGrassOutlinePoint*>(Proxy)->Index;
			return HasPoint();
		}

		virtual bool GetWidgetLocation(const FEditorViewportClient*, FVector& Location) const override
		{
			if (!HasPoint())
			{
				return false;
			}
			const FGridSampleGrassOutlineOwner Owner = GetOwner();
			Location = Owner.GetFrame().TransformPosition(FVector(Owner.GetOutline(SelectedLoop).Points[SelectedPoint], 0.0));
			return true;
		}

		virtual bool GetCustomInputCoordinateSystem(const FEditorViewportClient* ViewportClient, FMatrix& Matrix) const override
		{
			// World space keeps the world axes, a drag along them still lands in the outline plane.
			if (!HasPoint() || !ViewportClient || ViewportClient->GetWidgetCoordSystemSpace() != COORD_Local)
			{
				return false;
			}
			Matrix = GetOwner().GetFrame().ToMatrixNoScale();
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
					Transaction = MakeUnique<FScopedTransaction>(NSLOCTEXT("GridSampleGrass", "MoveOutlinePoint", "Move Grass Outline Point"));
				}
				const FGridSampleGrassOutlineOwner Owner = GetOwner();
				FGridSampleGrassEntityOutline Outline = Owner.GetOutline(SelectedLoop);
				Outline.Points[SelectedPoint] += FVector2D(Owner.GetFrame().InverseTransformVector(Translate));
				Owner.Edit(SelectedLoop, Outline, EPropertyChangeType::Interactive);
			}
			return true;
		}

		virtual void TrackingStopped(FEditorViewportClient*, bool bMoved) override
		{
			if (bMoved && HasPoint())
			{
				GetOwner().Edit(SelectedLoop, FGridSampleGrassEntityOutline(GetOwner().GetOutline(SelectedLoop)));
			}
			Transaction.Reset();
		}

		virtual bool HandleInputKey(FEditorViewportClient*, FViewport*, FKey Key, EInputEvent Event) override
		{
			if (Key != EKeys::Delete || Event != IE_Pressed || !HasPoint())
			{
				return false;
			}
			const FGridSampleGrassOutlineOwner Owner = GetOwner();
			if (Owner.GetOutline(SelectedLoop).Points.Num() > 3)
			{
				const FScopedTransaction DeleteTransaction(NSLOCTEXT("GridSampleGrass", "DeleteOutlinePoint", "Delete Grass Outline Point"));
				FGridSampleGrassEntityOutline Outline = Owner.GetOutline(SelectedLoop);
				Outline.Points.RemoveAt(SelectedPoint);
				Owner.Edit(SelectedLoop, Outline);
				SelectedPoint = INDEX_NONE;
			}
			return true;
		}

	private:
		FGridSampleGrassOutlineOwner GetOwner() const { return FGridSampleGrassOutlineOwner(Edited.Get()); }
		bool HasPoint() const
		{
			const FGridSampleGrassOutlineOwner Owner = GetOwner();
			return Owner.IsValid() && Owner.HasHandles() && SelectedLoop >= 0 && SelectedLoop < Owner.NumOutlines() && Owner.GetOutline(SelectedLoop).Points.IsValidIndex(SelectedPoint);
		}
		TWeakObjectPtr<UObject> Edited;
		int32 SelectedLoop = 0;
		int32 SelectedPoint = INDEX_NONE;
		TUniquePtr<FScopedTransaction> Transaction;
	};

	class FGridSampleGrassEntityDetails final : public IDetailCustomization
	{
	public:
		explicit FGridSampleGrassEntityDetails(TSharedRef<IDetailCustomization> InPresetDetails) : PresetDetails(MoveTemp(InPresetDetails)) {}

		virtual void CustomizeDetails(const TSharedPtr<IDetailLayoutBuilder>& DetailBuilder) override
		{
			PresetDetails->CustomizeDetails(DetailBuilder);
			AddGrassProperties(*DetailBuilder);
		}

		virtual void CustomizeDetails(IDetailLayoutBuilder& DetailBuilder) override
		{
			PresetDetails->CustomizeDetails(DetailBuilder);
			AddGrassProperties(DetailBuilder);
		}

	private:
		enum class EOutlineAction { Create, AddPoint, Clear };

		static void AddGrassProperties(IDetailLayoutBuilder& DetailBuilder)
		{
			TArray<TWeakObjectPtr<UObject>> Objects;
			DetailBuilder.GetObjectsBeingCustomized(Objects);
			bool bHasLocalTuning = false;
			for (const TWeakObjectPtr<UObject>& Object : Objects)
			{
				if (const verse::grid_sample_grass_component* Grass = Cast<verse::grid_sample_grass_component>(Object.Get()))
				{
					// Match the display-name category created by Scene Graph, which also adds hidden properties.
					DetailBuilder.HideCategory(*Grass->GetClass()->GetDisplayNameText().ToString());
					bHasLocalTuning |= !Grass->HasPresetReference();
				}
			}
			IDetailCategoryBuilder& Category = DetailBuilder.EditCategory(TEXT("Grass"));
			const auto GetStatus = [Objects](bool bShape)
			{
				FText Result;
				bool bFirst = true;
				for (const TWeakObjectPtr<UObject>& Object : Objects)
				{
					if (const verse::grid_sample_grass_component* Grass = Cast<verse::grid_sample_grass_component>(Object.Get()))
					{
						const FText Text = bShape ? Grass->GetShapeSource() : Grass->GetPlacementIssue();
						if (!bFirst && !Result.EqualTo(Text))
						{
							return NSLOCTEXT("GridSampleGrass", "MixedGrassStatus", "Multiple values. Select one grass component to see its status.");
						}
						Result = Text;
						bFirst = false;
					}
				}
				return Result;
			};
			Category.AddCustomRow(NSLOCTEXT("GridSampleGrass", "GrassStatus", "Grass Status"))
			.Visibility(TAttribute<EVisibility>::CreateLambda([GetStatus]() { return GetStatus(false).IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; }))
			.WholeRowContent()[SNew(STextBlock).Text_Lambda([GetStatus]() { return GetStatus(false); }).AutoWrapText(true).Font(IDetailLayoutBuilder::GetDetailFont())];
			Category.AddCustomRow(NSLOCTEXT("GridSampleGrass", "ShapeSource", "Shape Source"))
			.WholeRowContent()[SNew(STextBlock).Text_Lambda([GetStatus]() { return GetStatus(true); }).AutoWrapText(true).Font(IDetailLayoutBuilder::GetDetailFont())];
			const auto ChangeOutline = [Objects](EOutlineAction Action)
			{
				const FScopedTransaction Transaction(NSLOCTEXT("GridSampleGrass", "EditGrassOutline", "Edit Grass Outline"));
				for (const TWeakObjectPtr<UObject>& Object : Objects)
				{
					// Grass that follows its meshes has no outline to edit.
					if (verse::grid_sample_grass_component* Grass = Cast<verse::grid_sample_grass_component>(Object.Get()); Grass && Grass->HasCustomOutlineShape())
					{
						TArray<FGridSampleGrassEntityOutline> Outlines(Grass->GetOutlines());
						if (Action == EOutlineAction::Create && !Grass->UsesCustomOutline())
						{
							Outlines = Grass->MakeDefaultOutlines();
						}
						else if (Action == EOutlineAction::AddPoint)
						{
							// The new point goes on the longest edge of all the outlines.
							int32 LongestLoop = INDEX_NONE;
							int32 Longest = 0;
							double LongestSqr = 0.0;
							for (int32 Loop = 0; Loop < Outlines.Num(); ++Loop)
							{
								const TArray<FVector2D>& LoopPoints = Outlines[Loop].Points;
								for (int32 Index = 0; LoopPoints.Num() >= 3 && Index < LoopPoints.Num(); ++Index)
								{
									const double EdgeSqr = FVector2D::DistSquared(LoopPoints[Index], LoopPoints[(Index + 1) % LoopPoints.Num()]);
									if (EdgeSqr > LongestSqr)
									{
										LongestSqr = EdgeSqr;
										LongestLoop = Loop;
										Longest = Index;
									}
								}
							}
							if (LongestLoop == INDEX_NONE)
							{
								continue;
							}
							TArray<FVector2D>& Points = Outlines[LongestLoop].Points;
							Points.Insert((Points[Longest] + Points[(Longest + 1) % Points.Num()]) * 0.5, Longest + 1);
						}
						else if (Action == EOutlineAction::Clear)
						{
							Outlines.Reset();
						}
						else
						{
							continue;
						}
						Grass->EditOutlines(Outlines);
					}
				}
				return FReply::Handled();
			};
			// A row is greyed out while one of the selected grass components does not use its setting.
			const auto MakeUsedAttribute = [Objects](TFunction<bool(const verse::grid_sample_grass_component&)> IsUsed)
			{
				return TAttribute<bool>::CreateLambda([Objects, IsUsed = MoveTemp(IsUsed)]()
				{
					for (const TWeakObjectPtr<UObject>& Object : Objects)
					{
						const verse::grid_sample_grass_component* Grass = Cast<verse::grid_sample_grass_component>(Object.Get());
						if (Grass && !IsUsed(*Grass))
						{
							return false;
						}
					}
					return true;
				});
			};
			const auto AddRow = [&DetailBuilder, &Category, &MakeUsedAttribute](const TCHAR* Name, TFunction<bool(const verse::grid_sample_grass_component&)> IsUsed = nullptr)
			{
				const TSharedRef<IPropertyHandle> Property = DetailBuilder.GetProperty(Verse::Names::VersePropToUEFName(Name), verse::grid_sample_grass_component::StaticClass());
				if (Property->IsValidHandle())
				{
					IDetailPropertyRow& Row = Category.AddProperty(Property);
					if (IsUsed)
					{
						Row.IsEnabled(MakeUsedAttribute(MoveTemp(IsUsed)));
					}
				}
			};
			const auto HasOutlineShape = [](const verse::grid_sample_grass_component& Grass) { return Grass.HasCustomOutlineShape(); };
			AddRow(TEXT("_Enabled"));
			AddRow(TEXT("_Shape"));
			Category.AddCustomRow(NSLOCTEXT("GridSampleGrass", "OutlineActions", "Outline"))
			.WholeRowContent()
			[
				SNew(SHorizontalBox)
				.IsEnabled(MakeUsedAttribute(HasOutlineShape))
				+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(NSLOCTEXT("GridSampleGrass", "CreateOutline", "Create Outline")).OnClicked_Lambda([ChangeOutline]() { return ChangeOutline(EOutlineAction::Create); })]
				+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)[SNew(SButton).Text(NSLOCTEXT("GridSampleGrass", "AddOutlinePoint", "Add Point")).ToolTipText(NSLOCTEXT("GridSampleGrass", "AddOutlinePointTip", "Split the longest edge, then drag the new point into place.")).OnClicked_Lambda([ChangeOutline]() { return ChangeOutline(EOutlineAction::AddPoint); })]
				+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(NSLOCTEXT("GridSampleGrass", "ClearOutline", "Clear Outline")).OnClicked_Lambda([ChangeOutline]() { return ChangeOutline(EOutlineAction::Clear); })]
			];
			AddRow(TEXT("_Outlines"), HasOutlineShape);
			AddRow(TEXT("_UseLandscapeHeight"));
			// Hiding below the field does nothing on Landscape terrain, so both rows are greyed out there.
			AddRow(TEXT("_HideBelowField"), [](const verse::grid_sample_grass_component& Grass) { return !Grass.UsesLandscapeHeight(); });
			AddRow(TEXT("_HideBelowFieldOffsetCm"), [](const verse::grid_sample_grass_component& Grass) { return Grass.IsHideBelowFieldEnabled() && !Grass.UsesLandscapeHeight(); });
			if (bHasLocalTuning)
			{
				AddRow(TEXT("_Tuning"));
			}
		}

		TSharedRef<IDetailCustomization> PresetDetails;
	};

	/** Lists the exclusion settings that apply to the chosen shape, with the outline buttons. */
	class FGridSampleGrassExclusionDetails : public IDetailCustomization
	{
	public:
		virtual void CustomizeDetails(IDetailLayoutBuilder& DetailBuilder) override
		{
			TArray<TWeakObjectPtr<UObject>> Objects;
			DetailBuilder.GetObjectsBeingCustomized(Objects);
			const auto ResetOutline = [Objects]()
			{
				const FScopedTransaction Transaction(NSLOCTEXT("GridSampleGrass", "EditExclusionOutline", "Edit Grass Exclusion Outline"));
				for (const TWeakObjectPtr<UObject>& Object : Objects)
				{
					// Exclusions that follow their meshes keep any outline they have stored.
					if (verse::grid_sample_grass_exclusion_component* Exclusion = Cast<verse::grid_sample_grass_exclusion_component>(Object.Get()); Exclusion && Exclusion->HasCustomOutlineShape())
					{
						FGridSampleGrassEntityOutline Outline;
						if (Exclusion->MakeMeshOutline(Outline))
						{
							Exclusion->EditOutline(Outline);
						}
					}
				}
				return FReply::Handled();
			};
			const auto GetOutlineVisibility = [Objects]()
			{
				for (const TWeakObjectPtr<UObject>& Object : Objects)
				{
					const verse::grid_sample_grass_exclusion_component* Exclusion = Cast<verse::grid_sample_grass_exclusion_component>(Object.Get());
					if (Exclusion && Exclusion->HasCustomOutlineShape())
					{
						return EVisibility::Visible;
					}
				}
				return EVisibility::Collapsed;
			};
			UClass* ExclusionClass = verse::grid_sample_grass_exclusion_component::StaticClass();
			// Scene Graph lists every property under the component's display name. Replace that list, the deprecated settings are no longer offered.
			DetailBuilder.HideCategory(*ExclusionClass->GetDisplayNameText().ToString());
			IDetailCategoryBuilder& Category = DetailBuilder.EditCategory(TEXT("Grass Exclusion"));
			const auto AddRow = [&DetailBuilder, &Category, ExclusionClass](const TCHAR* Name) -> IDetailPropertyRow*
			{
				const TSharedRef<IPropertyHandle> Property = DetailBuilder.GetProperty(Verse::Names::VersePropToUEFName(Name), ExclusionClass);
				return Property->IsValidHandle() ? &Category.AddProperty(Property) : nullptr;
			};
			AddRow(TEXT("Enabled"));
			AddRow(TEXT("ShapeSource"));
			Category.AddCustomRow(NSLOCTEXT("GridSampleGrass", "ExclusionOutlineActions", "Outline"))
			.Visibility(TAttribute<EVisibility>::CreateLambda(GetOutlineVisibility))
			.WholeRowContent()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(NSLOCTEXT("GridSampleGrass", "FitExclusionOutline", "Reset To Mesh Footprint")).ToolTipText(NSLOCTEXT("GridSampleGrass", "FitExclusionOutlineTip", "Replace the points with the mesh footprint, to start editing again from the real shape. Only the largest part is used when the meshes form several. The exclusion has to be enabled.")).OnClicked_Lambda(ResetOutline)]
			];
			if (IDetailPropertyRow* OutlineRow = AddRow(TEXT("_Outline")))
			{
				OutlineRow->Visibility(TAttribute<EVisibility>::CreateLambda(GetOutlineVisibility));
			}
			AddRow(TEXT("EdgeOffsetCm"));
			AddRow(TEXT("OnlyNearGround"));
			for (const TCHAR* GapName : { TEXT("FadeStartGapCm"), TEXT("MaxGroundGapCm") })
			{
				IDetailPropertyRow* GapRow = AddRow(GapName);
				if (!GapRow)
				{
					continue;
				}
				// Greyed out while the near ground test is off, like the actor's edit condition.
				GapRow->IsEnabled(TAttribute<bool>::CreateLambda([Objects]()
				{
					for (const TWeakObjectPtr<UObject>& Object : Objects)
					{
						verse::grid_sample_grass_exclusion_component* Exclusion = Cast<verse::grid_sample_grass_exclusion_component>(Object.Get());
						if (Exclusion && !Exclusion->GetOnlyAffectNearGround(Eaccessor{}))
						{
							return false;
						}
					}
					return true;
				}));
			}
			AddRow(TEXT("UpdateRateSetting"));
		}
	};
}
#endif

class FGridSampleGrassSceneGraphModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
#if WITH_EDITOR
		FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FGridSampleGrassSceneGraphModule::RegisterDetails);
#endif
	}

	virtual void ShutdownModule() override
	{
#if WITH_EDITOR
		FCoreDelegates::GetOnPostEngineInit().RemoveAll(this);
		if (CustomizedClass.IsNone())
		{
			return;
		}
		// Only names saved at registration are used here. The Verse classes are already gone at editor shutdown, and asking for one crashes.
		UE::SceneGraphEditorUtil::UnregisterEntityComponentBridgeVisualizer(CustomizedClass);
		UE::SceneGraphEditorUtil::UnregisterEntityComponentBridgeVisualizer(CustomizedExclusionClass);
		if (GUnrealEd)
		{
			GUnrealEd->UnregisterComponentVisualizer(OutlineComponentClass);
		}
		if (FPropertyEditorModule* Properties = FModuleManager::GetModulePtr<FPropertyEditorModule>(TEXT("PropertyEditor")))
		{
			Properties->UnregisterCustomClassLayout(CustomizedClass);
			Properties->UnregisterCustomClassLayout(CustomizedExclusionClass);
		}
#endif
	}

#if WITH_EDITOR
private:
	FName CustomizedClass;
	FName CustomizedExclusionClass;
	FName OutlineComponentClass;

	void RegisterDetails()
	{
		if (!GIsEditor || IsRunningCommandlet() || !GUnrealEd)
		{
			return;
		}
		CustomizedClass = verse::grid_sample_grass_component::StaticClass()->GetFName();
		CustomizedExclusionClass = verse::grid_sample_grass_exclusion_component::StaticClass()->GetFName();
		OutlineComponentClass = UGridSampleGrassOutlineComponent::StaticClass()->GetFName();
		TSharedRef<FGridSampleGrassOutlineVisualizer> Visualizer = MakeShared<FGridSampleGrassOutlineVisualizer>();
		GUnrealEd->RegisterComponentVisualizer(OutlineComponentClass, Visualizer);
		UE::SceneGraphEditorUtil::RegisterEntityComponentBridgeVisualizer(CustomizedClass, Visualizer, [](verse::component* Component) { return CastChecked<verse::grid_sample_grass_component>(Component)->GetOutlinePreview(); });
		UE::SceneGraphEditorUtil::RegisterEntityComponentBridgeVisualizer(CustomizedExclusionClass, Visualizer, [](verse::component* Component) { return CastChecked<verse::grid_sample_grass_exclusion_component>(Component)->GetOutlinePreview(); });
		FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).RegisterCustomClassLayout(CustomizedClass, FOnGetDetailCustomizationInstance::CreateLambda([]()
		{
			return MakeShared<FGridSampleGrassEntityDetails>(GridSampleGrassEditing::MakePresetDetails([](UObject* Object)
			{
				GridSampleGrassEditing::FPresetTarget Target;
				if (verse::grid_sample_grass_component* Grass = Cast<verse::grid_sample_grass_component>(Object))
				{
					Target.Object = Grass;
					Target.PresetProperty = Verse::Names::VersePropToUEFName(TEXT("_Preset"));
					Target.TuningProperty = Verse::Names::VersePropToUEFName(TEXT("_Tuning"));
					Target.AssetName = Grass->GetEntity() ? Grass->GetEntity()->GetName() : Grass->GetName();
					Target.HasPresetReference = [Grass]() { return Grass->HasPresetReference(); };
					Target.GetPreset = [Grass]() { return Grass->GetPresetAsset(); };
					Target.SetPreset = [Grass](UGridSampleGrassPreset* Preset) { Grass->SetPresetAsset(Preset); };
					Target.GetTuning = [Grass]() { return Grass->GetLocalTuning(); };
				}
				return Target;
			}));
		}));
		FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).RegisterCustomClassLayout(CustomizedExclusionClass, FOnGetDetailCustomizationInstance::CreateLambda([]() -> TSharedRef<IDetailCustomization> { return MakeShared<FGridSampleGrassExclusionDetails>(); }));
	}
#endif
};

IMPLEMENT_MODULE(FGridSampleGrassSceneGraphModule, GridSampleGrassSceneGraph)
