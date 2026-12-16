// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GridSampleGrassExclusionEntityComponent.h"

#include "Bounded.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "GridSampleGrassEntityComponent.h"
#include "MeshEntityComponent.h"
#include "Misc/App.h"
#include "TransformEntityComponent.h"
#include "UObject/Package.h"
#include "VerseStm.h"
#if WITH_EDITOR
#include "GridSampleGrassPreset.h"
#include "RenderingAvailable.h"
#include "VerseVM/VVMNames.h"
#endif

#include "GridSampleGrass.grid_sample_grass_exclusion_shape.gen.ipp"
#include "GridSampleGrass.grid_sample_grass_exclusion_update_rate.gen.ipp"
#include "GridSampleGrass.grid_sample_grass_exclusion_component.gen.ipp"


namespace verse
{
GRID_SAMPLE_GRASS_EXCLUSION_COMPONENT_IMPL();

void grid_sample_grass_exclusion_component::OnAddedToSceneInternal()
{
	Super::OnAddedToSceneInternal();
	if (FApp::CanEverRender() && GetWorld() && GetWorld()->GetNetMode() != NM_DedicatedServer)
	{
		// Internal lifecycle callbacks also run on clients, where the grass is rendered.
		RefreshExclusion();
	}
}

#if WITH_EDITOR
// Components added to the scene while the process could not render skipped their exclusion.
static UE::RenderCore::FOnRenderingAvailableRegistration GGridSampleGrassExclusionsRenderingAvailable(ERenderingAvailablePhase::Dependents, []()
{
	// StaticClass falls back to UObject while the Verse class is unbound, which the iterator would downcast.
	if (grid_sample_grass_exclusion_component::StaticClass() == UObject::StaticClass())
	{
		return;
	}

	UE::RenderCore::RedoForAllObjects<grid_sample_grass_exclusion_component>([](grid_sample_grass_exclusion_component& Component)
	{
		if (Component.IsInScene())
		{
			Component.RefreshExclusion();
		}
	});
});
#endif // WITH_EDITOR

void grid_sample_grass_exclusion_component::OnRemovingFromSceneInternal()
{
	StopExclusion();
	Super::OnRemovingFromSceneInternal();
}

void grid_sample_grass_exclusion_component::BeginDestroy()
{
	StopExclusion();
	Super::BeginDestroy();
}

void grid_sample_grass_exclusion_component::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);
#if WITH_EDITOR
	Collector.AddReferencedObject(CastChecked<grid_sample_grass_exclusion_component>(InThis)->OutlinePreview, InThis);
#endif
}

void grid_sample_grass_exclusion_component::StopExclusion()
{
	MeshObserver.Stop();
	Meshes.Empty();
	GridSampleGrassExclusion::RemoveMeshSource(this);
}

void grid_sample_grass_exclusion_component::RefreshExclusion()
{
	// Only committed settings may change the native coverage cache.
	AutoRTFM::OnCommit([WeakThis = TWeakObjectPtr<grid_sample_grass_exclusion_component>(this)]
	{
		if (grid_sample_grass_exclusion_component* Component = WeakThis.Get())
		{
			Component->UpdateExclusion();
		}
	});
}

void grid_sample_grass_exclusion_component::Enable()
{
	SetEnabled(true);
}
void grid_sample_grass_exclusion_component::Disable()
{
	SetEnabled(false);
}
TOptional<EVerseTrue> grid_sample_grass_exclusion_component::IsEnabled() const
{
	return Enabled.Get() ? TOptional<EVerseTrue>(EVerseTrue::Value) : TOptional<EVerseTrue>();
}

void grid_sample_grass_exclusion_component::SetEnabled(bool Value)
{
	if (Enabled.Get() != Value)
	{
		Enabled.Set(Value, this);
		RefreshExclusion();
	}
}

void grid_sample_grass_exclusion_component::OnRep_Enabled() { RefreshExclusion(); }

bool grid_sample_grass_exclusion_component::GetIncludeDescendantMeshes(Eaccessor)
{
	return IncludeDescendants.Get();
}
void grid_sample_grass_exclusion_component::SetIncludeDescendantMeshes(Eaccessor, bool Value)
{
	if (IncludeDescendants.Get() != Value)
	{
		IncludeDescendants.Set(Value, this);
		RefreshExclusion();
	}
}

void grid_sample_grass_exclusion_component::OnRep_IncludeDescendants() { RefreshExclusion(); }

double grid_sample_grass_exclusion_component::GetEdgeOffset(Eaccessor)
{
	return EdgeOffsetCm.Get();
}
void grid_sample_grass_exclusion_component::SetEdgeOffset(Eaccessor, double Value)
{
	if (EdgeOffsetCm.Get() != Value)
	{
		EdgeOffsetCm.Set(Value, this);
		RefreshExclusion();
	}
}

void grid_sample_grass_exclusion_component::OnRep_EdgeOffsetCm() { RefreshExclusion(); }

bool grid_sample_grass_exclusion_component::GetUseTightFootprint(Eaccessor)
{
	return TightFootprint.Get();
}
void grid_sample_grass_exclusion_component::SetUseTightFootprint(Eaccessor, bool Value)
{
	if (TightFootprint.Get() != Value)
	{
		TightFootprint.Set(Value, this);
		RefreshExclusion();
	}
}

void grid_sample_grass_exclusion_component::OnRep_TightFootprint() { RefreshExclusion(); }

bool grid_sample_grass_exclusion_component::GetOnlyAffectNearGround(Eaccessor)
{
	return OnlyNearGround.Get();
}
void grid_sample_grass_exclusion_component::SetOnlyAffectNearGround(Eaccessor, bool Value)
{
	if (OnlyNearGround.Get() != Value)
	{
		OnlyNearGround.Set(Value, this);
		RefreshExclusion();
	}
}

void grid_sample_grass_exclusion_component::OnRep_OnlyNearGround() { RefreshExclusion(); }

double grid_sample_grass_exclusion_component::GetMaxGroundGap(Eaccessor)
{
	return MaxGroundGapCm.Get();
}
void grid_sample_grass_exclusion_component::SetMaxGroundGap(Eaccessor, double Value)
{
	if (MaxGroundGapCm.Get() != Value)
	{
		MaxGroundGapCm.Set(Value, this);
		RefreshExclusion();
	}
}

void grid_sample_grass_exclusion_component::OnRep_MaxGroundGapCm() { RefreshExclusion(); }

double grid_sample_grass_exclusion_component::GetFadeStartGap(Eaccessor)
{
	return FadeStartGapCm.Get();
}
void grid_sample_grass_exclusion_component::SetFadeStartGap(Eaccessor, double Value)
{
	if (FadeStartGapCm.Get() != Value)
	{
		FadeStartGapCm.Set(Value, this);
		RefreshExclusion();
	}
}

void grid_sample_grass_exclusion_component::OnRep_FadeStartGapCm() { RefreshExclusion(); }

void grid_sample_grass_exclusion_component::SetOutline(const FGridSampleGrassEntityOutline& Outline)
{
	_Outline.Set(Outline, this);
	RefreshExclusion();
}

void grid_sample_grass_exclusion_component::OnRep__Outline() { RefreshExclusion(); }

Egrid_sample_grass_exclusion_shape grid_sample_grass_exclusion_component::GetShape(Eaccessor)
{
	return ShapeSource.Get();
}
void grid_sample_grass_exclusion_component::SetShape(Eaccessor, Egrid_sample_grass_exclusion_shape Value)
{
	if (ShapeSource.Get() != Value)
	{
		ShapeSource.Set(Value, this);
		RefreshExclusion();
	}
}

void grid_sample_grass_exclusion_component::OnRep_ShapeSource() { RefreshExclusion(); }

Egrid_sample_grass_exclusion_update_rate grid_sample_grass_exclusion_component::GetUpdateRate(Eaccessor)
{
	return UpdateRateSetting.Get();
}
void grid_sample_grass_exclusion_component::SetUpdateRate(Eaccessor, Egrid_sample_grass_exclusion_update_rate Value)
{
	// Read on the next move, so nothing needs a refresh here.
	if (UpdateRateSetting.Get() != Value)
	{
		UpdateRateSetting.Set(Value, this);
	}
}

void grid_sample_grass_exclusion_component::OnRep_UpdateRateSetting() {}

bool grid_sample_grass_exclusion_component::HasCustomOutlineShape() const
{
	return ShapeSource.Get() == Egrid_sample_grass_exclusion_shape::CustomOutline;
}

void grid_sample_grass_exclusion_component::SampleOutline(TArray<FVector2D>& OutPoints) const
{
	OutPoints.Reset();
	if (_Outline.Get().Points.Num() >= GridSampleGrassExclusion::FSettings::MinOutlinePoints)
	{
		// Smooth outlines get a few straight pieces per curve, plenty for the grass grid.
		constexpr int32 SamplesPerSegment = 4;
		_Outline.Get().Sample(OutPoints, SamplesPerSegment);
	}
}

FTransform grid_sample_grass_exclusion_component::GetOutlineTransform() const
{
	const entity* OwnerEntity = GetEntity();
	const transform_component* Transform = OwnerEntity ? OwnerEntity->GetComponentByType<transform_component>() : nullptr;
	return Transform ? Transform->GetGlobalFTransform() : FTransform::Identity;
}

bool grid_sample_grass_exclusion_component::MakeMeshOutline(FGridSampleGrassEntityOutline& OutOutline) const
{
	OutOutline = FGridSampleGrassEntityOutline();
	return GridSampleGrassExclusion::TraceMeshOutline(Meshes, GetOutlineTransform(), OutOutline.Points);
}

#if WITH_EDITOR
void grid_sample_grass_exclusion_component::EditOutline(const FGridSampleGrassEntityOutline& Outline, EPropertyChangeType::Type ChangeType)
{
	GridSampleGrassEditing::EditProperty(*this, Verse::Names::VersePropToUEFName(TEXT("_Outline")), [this, &Outline]() { SetOutline(Outline); }, ChangeType);
}

UGridSampleGrassOutlineComponent* grid_sample_grass_exclusion_component::GetOutlinePreview()
{
	if (!OutlinePreview)
	{
		// The editor bridge needs a component for picking. Shape data stays on the entity.
		OutlinePreview = NewObject<UGridSampleGrassOutlineComponent>(this, NAME_None, RF_Transient);
	}
	return OutlinePreview;
}

void grid_sample_grass_exclusion_component::PostEditUndo()
{
	Super::PostEditUndo();
	RefreshExclusion();
}

void grid_sample_grass_exclusion_component::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
	Super::PostEditChangeProperty(Event);
	// Choosing the custom outline with nothing drawn yet starts from the real mesh shape.
	FGridSampleGrassEntityOutline Fitted;
	if (Event.GetPropertyName() == Verse::Names::VersePropToUEFName(TEXT("ShapeSource")) && HasCustomOutlineShape() && _Outline.Get().Points.IsEmpty() && MakeMeshOutline(Fitted))
	{
		_Outline.Set(Fitted, this);
	}
	RefreshExclusion();
}
#endif

void grid_sample_grass_exclusion_component::UpdateExclusion()
{
	UWorld* World = GetWorld();
	if (!FApp::CanEverRender() || !World || World->GetNetMode() == NM_DedicatedServer || !Enabled.Get() || !IsInScene() || !GetEntity())
	{
		StopExclusion();
		return;
	}
	// Always the whole prefab. Include Descendants is kept for saved content and no longer has an effect.
	constexpr bool bIncludeDescendants = true;
	MeshObserver.Start(this, bIncludeDescendants, FSimpleDelegate::CreateUObject(this, &ThisClass::GatherExclusion));
	GatherExclusion();
}

void grid_sample_grass_exclusion_component::GatherExclusion()
{
	if (!GridSampleGrassSceneGraph::IsGrassEnabled() || !MeshObserver.IsActive() || !Enabled.Get() || !IsInScene() || IsGarbageCollecting() || UE::IsSavingPackage())
	{
		return;
	}
	GridSampleGrassExclusion::FSettings Settings;
	const float Offset = (float)EdgeOffsetCm.Get();
	Settings.EdgeOffsetCm = FMath::IsFinite(Offset) ? Offset : 0.0f;
	if (OnlyNearGround.Get())
	{
		const float Gap = (float)MaxGroundGapCm.Get();
		Settings.MaxGroundGapCm = FMath::IsFinite(Gap) ? FMath::Max(0.0f, Gap) : 50.0f;
		const float FadeStart = (float)FadeStartGapCm.Get();
		// A fade start that is not above the max gap does nothing, so it counts as 0 and changing it does not redo the exclusion.
		Settings.FadeStartGapCm = (FMath::IsFinite(FadeStart) && FadeStart > Settings.MaxGroundGapCm) ? FadeStart : 0.0f;
	}
	MeshObserver.GatherVisibleMeshes(Meshes);
	if (HasCustomOutlineShape())
	{
		TArray<FVector2D> OutlinePoints;
		SampleOutline(OutlinePoints);
		// The near ground test measures from the lowest mesh point, as it does for mesh footprints.
		TOptional<double> BottomZCm;
		for (const GridSampleGrassExclusion::FMeshInstance& Mesh : Meshes)
		{
			const double MeshBottomZCm = Mesh.LocalBounds.TransformBy(Mesh.Transform).Min.Z;
			BottomZCm = FMath::Min(BottomZCm.Get(MeshBottomZCm), MeshBottomZCm);
		}
		Settings.SetOutline(OutlinePoints, GetOutlineTransform(), BottomZCm);
	}
	GridSampleGrassExclusion::SetMeshSource(this, Settings, Meshes, GridSampleGrassExclusion::GetUpdateFrameInterval(UpdateRateSetting.Get()));
}
}
