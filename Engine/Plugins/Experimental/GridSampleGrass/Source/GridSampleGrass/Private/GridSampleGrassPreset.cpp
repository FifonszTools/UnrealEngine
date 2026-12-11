// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GridSampleGrassPreset.h"

#include "Algo/Sort.h"
#include "Components/SplineComponent.h"
#include "Curve/CurveUtil.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GridSampleGrassComponent.h"
#include "LandscapeProxy.h"
#include "Math/GenericOctree.h"
#include "Misc/App.h"
#include "Polygon2.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/UObjectIterator.h"
#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryModule.h"
#include "EditChangeInfoUtil.h"
#include "Engine/Level.h"
#include "Misc/PackageName.h"
#include "ObjectTools.h"
#include "UObject/Package.h"
#endif

#if WITH_EDITOR
FText GridSampleGrassEditing::GetMemberIssueText(EGridSampleGrassMemberIssue Issue)
{
	switch (Issue)
	{
	case EGridSampleGrassMemberIssue::NoGrassTypes:
		return NSLOCTEXT("GridSampleGrass", "MemberNoGrassTypes", "The grass settings have no grass types, so this patch grows nothing.");
	case EGridSampleGrassMemberIssue::TooSteep:
		return NSLOCTEXT("GridSampleGrass", "MemberTooSteep", "This grass is tilted more than about 84 degrees, so it grows nothing.");
	case EGridSampleGrassMemberIssue::TooSmall:
		return NSLOCTEXT("GridSampleGrass", "MemberTooSmall", "The grass outline has too little usable area seen from above. Check its points and dimensions.");
	case EGridSampleGrassMemberIssue::SelfIntersecting:
		return NSLOCTEXT("GridSampleGrass", "MemberSelfIntersecting", "The grass outline crosses itself, so this patch grows nothing. Move its points apart.");
	case EGridSampleGrassMemberIssue::NoLandscape:
		return NSLOCTEXT("GridSampleGrass", "MemberNoLandscape", "Enable Heightmap is on but no Landscape is loaded, so this grass grows nothing.");
	case EGridSampleGrassMemberIssue::PresetUnavailable:
		return NSLOCTEXT("GridSampleGrass", "MemberPresetUnavailable", "The selected preset is unavailable. Assign a valid grass preset.");
	default:
		return FText::GetEmpty();
	}
}
#endif

namespace
{
	// True when two non-adjacent edges cross, which makes inside and outside ambiguous.
	bool IsSelfIntersecting(TConstArrayView<FVector2D> PolygonCm)
	{
		const int32 Num = PolygonCm.Num();
		FVector HitCm;
		for (int32 First = 0; First < Num; ++First)
		{
			const FVector StartA(PolygonCm[First], 0.0);
			const FVector EndA(PolygonCm[(First + 1) % Num], 0.0);
			for (int32 Second = First + 2; Second < Num; ++Second)
			{
				if (First == 0 && Second == Num - 1)
				{
					continue;
				}
				if (FMath::SegmentIntersection2D(StartA, EndA, FVector(PolygonCm[Second], 0.0), FVector(PolygonCm[(Second + 1) % Num], 0.0), HitCm))
				{
					return true;
				}
			}
		}
		return false;
	}

	/** How long an empty field waits before going away, in case an actor streams back in. */
	constexpr double FieldKeepAliveSeconds = 10.0;
	/** How often grass patches waiting for a Landscape look for one again. */
	constexpr double LandscapeRecheckSeconds = 1.0;

	/** True when two outlines overlap and one sits more than a blade above the other, so sharing a field would leave the lower one bare. */
	bool AreStacked(const FGridSampleGrassMemberOutline& A, const FGridSampleGrassMemberOutline& B, float MaxBladeHeightCm)
	{
		const FBox2D Overlap = FBox2D(FVector2D(A.BoundsCm.Min), FVector2D(A.BoundsCm.Max)).Overlap(FBox2D(FVector2D(B.BoundsCm.Min), FVector2D(B.BoundsCm.Max)));
		if (!Overlap.bIsValid || Overlap.GetArea() <= 0.0)
		{
			return false;
		}
		// Planes are flat, so the biggest gap is at a corner of the overlap box.
		float MaxGapCm = 0.0f;
		for (int32 Corner = 0; Corner < 4; ++Corner)
		{
			const FVector2f PointCm(FVector2D((Corner & 1) ? Overlap.Max.X : Overlap.Min.X, (Corner & 2) ? Overlap.Max.Y : Overlap.Min.Y));
			MaxGapCm = FMath::Max(MaxGapCm, FMath::Abs(A.Plane.GetHeightCm(PointCm) - B.Plane.GetHeightCm(PointCm)));
		}
		if (MaxGapCm <= MaxBladeHeightCm)
		{
			return false;
		}
		// The exact test gets slow with many points. Past this, assume stacked, an extra field is harmless.
		constexpr int64 MaxOverlapTestPairs = 1024 * 1024;
		return (int64)A.PolygonCm.Num() * B.PolygonCm.Num() > MaxOverlapTestPairs || UE::Geometry::FPolygon2f(A.PolygonCm).Overlaps(UE::Geometry::FPolygon2f(B.PolygonCm));
	}
}

EGridSampleGrassMemberIssue FGridSampleGrassMemberOutline::Build(const FTransform& Frame, const FVector2D& HalfExtentCm, TArray<FVector2D> OutlineCm)
{
	*this = FGridSampleGrassMemberOutline();
	if (Frame.ContainsNaN() || !FMath::IsFinite(HalfExtentCm.X) || !FMath::IsFinite(HalfExtentCm.Y) || HalfExtentCm.X <= 0.0 || HalfExtentCm.Y <= 0.0 || OutlineCm.ContainsByPredicate([](const FVector2D& Point) { return Point.ContainsNaN(); }))
	{
		return EGridSampleGrassMemberIssue::TooSmall;
	}
	const FVector Normal = Frame.GetUnitAxis(EAxis::Z);
	// Blades always grow straight up, so a near-vertical patch would just show tips poking out sideways.
	constexpr double MinNormalZ = 0.1;
	if (FMath::Abs(Normal.Z) < MinNormalZ)
	{
		return EGridSampleGrassMemberIssue::TooSteep;
	}
	// Crossings are checked on the spline as drawn, cropping can leave edges that touch along the rectangle.
	if (OutlineCm.Num() < 3)
	{
		return EGridSampleGrassMemberIssue::TooSmall;
	}
	// Check this before the area, a symmetric figure-eight has no area at all. The cost grows with the square of the point count.
	constexpr int32 MaxCrossingTestPoints = 1024;
	if (OutlineCm.Num() <= MaxCrossingTestPoints && IsSelfIntersecting(OutlineCm))
	{
		return EGridSampleGrassMemberIssue::SelfIntersecting;
	}
	UE::Geometry::CurveUtil::ClipConvexToBounds<double, FVector2D>(OutlineCm, -HalfExtentCm, HalfExtentCm);
	// Measured in the patch's plane, so it stays precise far from the world origin.
	if (FMath::Abs(UE::Geometry::CurveUtil::SignedArea2<double, FVector2D>(OutlineCm) * Normal.Z) < 1.0)
	{
		return EGridSampleGrassMemberIssue::TooSmall;
	}
	PolygonCm.Reserve(OutlineCm.Num());
	for (const FVector2D& PointCm : OutlineCm)
	{
		const FVector WorldCm = Frame.TransformPositionNoScale(FVector(PointCm, 0.0));
		PolygonCm.Emplace((float)WorldCm.X, (float)WorldCm.Y);
		BoundsCm += WorldCm;
	}
	const FVector OriginCm = Frame.GetLocation();
	Plane.OriginCm = FVector2f(FVector2D(OriginCm));
	Plane.OriginZCm = (float)OriginCm.Z;
	Plane.SlopeZ = FVector2f((float)(-Normal.X / Normal.Z), (float)(-Normal.Y / Normal.Z));
	return EGridSampleGrassMemberIssue::None;
}

UGridSampleGrassPreset::UGridSampleGrassPreset()
{
	// Same defaults as a new grass patch, materials included.
	Tuning = GetDefault<UGridSampleGrassComponent>()->Tuning;
}

#if WITH_EDITOR
void GridSampleGrassEditing::EditProperty(UObject& Object, FName PropertyName, TFunctionRef<void()> Apply, EPropertyChangeType::Type ChangeType)
{
	FProperty* Property = Object.GetClass()->FindPropertyByName(PropertyName);
	check(Property);
	FEditPropertyChain Chain;
	Chain.AddHead(Property);
	Object.Modify();
	{
		// Scene Graph needs the change type before editing, so dragging does not rebuild the entity each step.
		PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
		UE::Editor::EditChangeInfoUtil::FScopedChangeRow ChangeRow((ChangeType & EPropertyChangeType::Interactive) ? &Object : nullptr);
		UE::Editor::EditChangeInfoUtil::SetChangeType(ChangeRow, ChangeType);
		Object.PreEditChange(Chain);
		PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
	}
	Apply();
	FPropertyChangedEvent Event(Property, ChangeType);
	FPropertyChangedChainEvent ChainEvent(Chain, Event);
	Object.PostEditChangeChainProperty(ChainEvent);
}

FString GridSampleGrassEditing::GetPresetFolder(const UObject& Source)
{
	const ULevel* Level = Source.GetTypedOuter<ULevel>();
	const UPackage* SourcePackage = Level ? Level->GetPackage() : Source.GetPackage();
	if (!SourcePackage || SourcePackage == GetTransientPackage() || SourcePackage->HasAnyFlags(RF_Transient) || SourcePackage->HasAnyPackageFlags(PKG_PlayInEditor) || !FPackageName::IsValidLongPackageName(SourcePackage->GetName()))
	{
		return FString();
	}
	// External actor and entity packages still create presets beside their level.
	return FPackageName::GetLongPackagePath(SourcePackage->GetName());
}

UGridSampleGrassPreset* GridSampleGrassEditing::CreatePresetAsset(const UObject& Source, const FString& Label, const FGridSampleGrassTuning& Tuning)
{
	const FString Folder = GetPresetFolder(Source);
	if (Folder.IsEmpty())
	{
		return nullptr;
	}
	const FString BaseName = ObjectTools::SanitizeObjectName(Label + TEXT("_GrassPreset"));
	FString AssetName = BaseName;
	for (int32 Suffix = 1; FPackageName::DoesPackageExist(Folder / AssetName) || FindPackage(nullptr, *(Folder / AssetName)); ++Suffix)
	{
		AssetName = FString::Printf(TEXT("%s_%d"), *BaseName, Suffix);
	}
	UPackage* Package = CreatePackage(*(Folder / AssetName));
	UGridSampleGrassPreset* Preset = NewObject<UGridSampleGrassPreset>(Package, *AssetName, RF_Public | RF_Standalone | RF_Transactional);
	Preset->Tuning = Tuning;
	FAssetRegistryModule::AssetCreated(Preset);
	Preset->MarkPackageDirty();
	return Preset;
}

void UGridSampleGrassPreset::PostInitProperties()
{
	Super::PostInitProperties();
	// The read-only summaries aren't saved, so fill them here for new presets and in PostLoad for loaded ones.
	if (!HasAnyFlags(RF_ClassDefaultObject) && GIsEditor && !IsRunningCommandlet())
	{
		GridSampleGrassEditing::RefreshResolvedSummaries(Tuning);
	}
}

void UGridSampleGrassPreset::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	GridSampleGrassEditing::SanitizeTuning(Tuning);
	GridSampleGrassEditing::RefreshResolvedSummaries(Tuning);
	Super::PostEditChangeProperty(PropertyChangedEvent);
	// Don't rebuild every field on each step of a slider drag.
	if (!(PropertyChangedEvent.ChangeType & EPropertyChangeType::Interactive))
	{
		UGridSampleGrassFieldSubsystem::NotifyPresetChanged(this);
	}
}
#endif

void UGridSampleGrassPreset::PostLoad()
{
	Super::PostLoad();
	// The settings convert old ring densities as they load. Repeated here so a preset never depends on that, a second pass changes nothing.
	Tuning.Lod.RingSet.MigrateLegacyDensity();
#if WITH_EDITOR
	if (GIsEditor && !IsRunningCommandlet())
	{
		GridSampleGrassEditing::RefreshResolvedSummaries(Tuning);
	}
#endif
}

void UGridSampleGrassFieldSubsystem::AddMember(UObject* Source, FGridSampleGrassGatherMember Gather, FGridSampleGrassReportIssue ReportIssue)
{
	check(Source && Source->GetWorld() == GetWorld());
	FMember& Member = Members.FindOrAdd(Source);
	Member.Registration = ++NextRegistration;
	Member.Gather = MoveTemp(Gather);
	Member.ReportIssue = MoveTemp(ReportIssue);
	DirtyMembers.Add(Source);
}

void UGridSampleGrassFieldSubsystem::RemoveMember(UObject* Member)
{
	// Every grass component calls this, but only members affect a field.
	FMember Removed;
	if (Members.RemoveAndCopyValue(Member, Removed))
	{
		DirtyMembers.Remove(Member);
		WaitingForLandscape.Remove(Member);
		if (Removed.Key.Preset.IsValid())
		{
			DirtyFields.Add(Removed.Key);
		}
	}
}

void UGridSampleGrassFieldSubsystem::MarkMemberDirty(UObject* Member)
{
	if (Members.Contains(Member))
	{
		DirtyMembers.Add(Member);
	}
}

UGridSampleGrassComponent* UGridSampleGrassFieldSubsystem::FindMemberField(const UObject& Member)
{
	// Fields are built on the next tick, so without this BeginPlay would find none.
	if (!bUpdatingFields && (!DirtyMembers.IsEmpty() || !DirtyFields.IsEmpty()))
	{
		UpdateFields();
	}
	// Safe, the lookup only reads. The map keys just aren't const.
	const FMember* Entry = Members.Find(const_cast<UObject*>(&Member));
	return Entry ? FindField(Entry->Key) : nullptr;
}

UGridSampleGrassComponent* UGridSampleGrassFieldSubsystem::FindField(const FFieldKey& Key) const
{
	const UGridSampleGrassPreset* Preset = Key.Preset.Get();
	for (const TPair<TObjectPtr<UGridSampleGrassComponent>, int32>& Pair : Fields)
	{
		if (Preset && Pair.Key && FFieldKey{ Pair.Key->Preset.Get(), Pair.Key->IsLandscapeHeightEnabled(), Pair.Value, Pair.Key->bHideBelowField, Pair.Key->HideBelowFieldOffsetCm } == Key)
		{
			return Pair.Key;
		}
	}
	return nullptr;
}

void UGridSampleGrassFieldSubsystem::NotifyPresetChanged(UGridSampleGrassPreset* Preset)
{
	for (UGridSampleGrassFieldSubsystem* Subsystem : TObjectRange<UGridSampleGrassFieldSubsystem>())
	{
		// Only this asset's patches move groups. Other assets keep their previous settings and field.
		Subsystem->PresetGroups.Remove(Preset);
		for (const TPair<TWeakObjectPtr<UObject>, FMember>& Pair : Subsystem->Members)
		{
			if (Pair.Key.IsValid() && Pair.Value.Data.Preset == Preset)
			{
				Subsystem->DirtyMembers.Add(Pair.Key);
			}
		}
		Subsystem->UpdateFields();
	}
	// Unbounded grass keeps its own field, so re-register it to pick up the new settings.
	for (UGridSampleGrassComponent* Component : TObjectRange<UGridSampleGrassComponent>())
	{
		if (Component->Preset == Preset && Component->IsRegistered() && !Component->IsPresetMember() && !Component->IsChunkField())
		{
			Component->ReregisterComponent();
		}
	}
}

UGridSampleGrassPreset* UGridSampleGrassFieldSubsystem::FindOrAddSharedPreset(UGridSampleGrassPreset& Source)
{
	if (const TWeakObjectPtr<UGridSampleGrassPreset>* Existing = PresetGroups.Find(&Source); Existing && Existing->IsValid())
	{
		return Existing->Get();
	}

	FGridSampleGrassTuning Settings = Source.Tuning;
#if WITH_EDITORONLY_DATA
	// Preview summaries describe settings, they do not change the grass.
	Settings.ResolvedBladeSummary.Reset();
	Settings.ResolvedGridSummary.Reset();
	for (FGridSampleGrassRing& Ring : Settings.Lod.RingSet.Rings)
	{
		Ring.ResolvedSummary.Reset();
	}
	for (int32 Quality = 0; Quality < GridSampleGrassNumQualityLevels; ++Quality)
	{
		for (FGridSampleGrassRing& Ring : Settings.Lod.RingSet.QualitySettings.GetLevel(Quality).OverrideRings)
		{
			Ring.ResolvedSummary.Reset();
		}
	}
#endif
	// Hash common differences first. The full comparison also checks nested settings.
	uint32 SettingsHash = HashCombineFast(GetTypeHash(Settings.BladeMaterial), GetTypeHash(Settings.ImpostorMaterial));
	SettingsHash = HashCombineFast(SettingsHash, GetTypeHash(Settings.GridResolution));
	SettingsHash = HashCombineFast(SettingsHash, GetTypeHash(Settings.MaxSlotsPerCell));
	SettingsHash = HashCombineFast(SettingsHash, GetTypeHash(Settings.PlacementSeed));
	// Identical presets intentionally share the renderer and its runtime material instances.
	for (const TPair<TObjectPtr<UGridSampleGrassPreset>, uint32>& Candidate : SharedPresets)
	{
		if (Candidate.Value == SettingsHash && FGridSampleGrassTuning::StaticStruct()->CompareScriptStruct(&Candidate.Key->Tuning, &Settings, PPF_None))
		{
			PresetGroups.Add(&Source, Candidate.Key);
			return Candidate.Key;
		}
	}

	UGridSampleGrassPreset* Shared = NewObject<UGridSampleGrassPreset>(this, MakeUniqueObjectName(this, UGridSampleGrassPreset::StaticClass(), Source.GetFName()), RF_Transient);
	Shared->Tuning = MoveTemp(Settings);
	SharedPresets.Add(Shared, SettingsHash);
	PresetGroups.Add(&Source, Shared);
	return Shared;
}

void UGridSampleGrassFieldSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddUObject(this, &UGridSampleGrassFieldSubsystem::OnWorldCleanup);
}

void UGridSampleGrassFieldSubsystem::Deinitialize()
{
	FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
	Clear();
	Super::Deinitialize();
}

void UGridSampleGrassFieldSubsystem::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	UpdateFields();
}

TStatId UGridSampleGrassFieldSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UGridSampleGrassFieldSubsystem, STATGROUP_Tickables);
}

bool UGridSampleGrassFieldSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	// Include Blueprint editor previews, so grass Blueprints with a preset show their grass.
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE || WorldType == EWorldType::Editor || WorldType == EWorldType::EditorPreview;
}

void UGridSampleGrassFieldSubsystem::UpdateFields()
{
	UWorld* World = GetWorld();
	if (bUpdatingFields || !World || World->IsCleanedUp())
	{
		return;
	}
	TGuardValue<bool> UpdatingGuard(bUpdatingFields, true);
	// A dedicated server in the editor never draws, same check as the grass component.
	const bool bCanRender = FApp::CanEverRender() && World->GetNetMode() != NM_DedicatedServer;

	for (auto It = Members.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid())
		{
			if (It.Value().Key.Preset.IsValid())
			{
				DirtyFields.Add(It.Value().Key);
			}
			It.RemoveCurrent();
		}
	}
	const double NowSeconds = FPlatformTime::Seconds();
	TOptional<bool> bWorldHasLandscape;
	if (!WaitingForLandscape.IsEmpty() && NowSeconds >= NextLandscapeCheckSeconds)
	{
		NextLandscapeCheckSeconds = NowSeconds + LandscapeRecheckSeconds;
		bWorldHasLandscape = (bool)TActorIterator<ALandscapeProxy>(World);
		if (*bWorldHasLandscape)
		{
			DirtyMembers.Append(WaitingForLandscape);
			WaitingForLandscape.Reset();
		}
	}
	// Gathering can load assets and register more patches. Leave newly queued work for the next update.
	TSet<TWeakObjectPtr<UObject>> MembersToUpdate = MoveTemp(DirtyMembers);
	DirtyMembers.Reset();
	for (const TWeakObjectPtr<UObject>& WeakMember : MembersToUpdate)
	{
		UObject* Member = WeakMember.Get();
		FMember* Entry = Member ? Members.Find(WeakMember) : nullptr;
		if (!Entry)
		{
			continue;
		}
		const uint64 Registration = Entry->Registration;
		const FGridSampleGrassGatherMember Gather = Entry->Gather;
		FGridSampleGrassMemberData Data;
		Gather.ExecuteIfBound(Data);
		Entry = WeakMember.IsValid() ? Members.Find(WeakMember) : nullptr;
		if (!Entry || Entry->Registration != Registration)
		{
			continue;
		}
		// Keep the last accepted patch while a replacement registration waits for its next gather.
		if (Entry->Key.Preset.IsValid())
		{
			DirtyFields.Add(Entry->Key);
		}
		Entry->Key = FFieldKey();
		WaitingForLandscape.Remove(WeakMember);
		Entry->Data = MoveTemp(Data);
		UGridSampleGrassPreset* Preset = Entry->Data.Preset.Get();
		if (!bCanRender || !Entry->Data.bEnabled || !Preset)
		{
			continue;
		}
		const bool bLandscape = Entry->Data.bLandscape;
		EGridSampleGrassMemberIssue Issue = Preset->Tuning.GrassTypes.IsEmpty() ? EGridSampleGrassMemberIssue::NoGrassTypes : Entry->Data.Issue;
		if (Issue == EGridSampleGrassMemberIssue::None && bLandscape)
		{
			if (!bWorldHasLandscape.IsSet())
			{
				bWorldHasLandscape = (bool)TActorIterator<ALandscapeProxy>(World);
			}
			// Join anyway, so grass appears once the Landscape streams in.
			Issue = *bWorldHasLandscape ? EGridSampleGrassMemberIssue::None : EGridSampleGrassMemberIssue::NoLandscape;
			if (!*bWorldHasLandscape)
			{
				WaitingForLandscape.Add(WeakMember);
			}
		}
		if (Issue == EGridSampleGrassMemberIssue::None || Issue == EGridSampleGrassMemberIssue::NoLandscape)
		{
			// Landscape fields ignore the hide, so it must not split them.
			const bool bHideBelow = Entry->Data.bHideBelowField && !bLandscape;
			// A NaN offset never equals itself, so the patch would never find its field.
			const float HideBelowOffsetCm = bHideBelow && FMath::IsFinite(Entry->Data.HideBelowFieldOffsetCm) ? Entry->Data.HideBelowFieldOffsetCm : 0.0f;
			Entry->Key = FFieldKey{ FindOrAddSharedPreset(*Preset), bLandscape, 0, bHideBelow, HideBelowOffsetCm };
			DirtyFields.Add(Entry->Key);
		}
		const FGridSampleGrassReportIssue ReportIssue = Entry->ReportIssue;
		ReportIssue.ExecuteIfBound(Issue);
	}

	TSet<FFieldKey> GroupsToAssign;
	for (const FFieldKey& Key : DirtyFields)
	{
		if (Key.Preset.IsValid())
		{
			GroupsToAssign.Add(Key.GetGroup());
		}
	}
	for (const FFieldKey& Group : GroupsToAssign)
	{
		AssignLayers(Group);
	}

	TSet<FFieldKey> FieldsToUpdate = MoveTemp(DirtyFields);
	DirtyFields.Reset();
	for (const FFieldKey& Key : FieldsToUpdate)
	{
		RebuildField(Key, NowSeconds);
	}

	for (auto It = EmptySinceSeconds.CreateIterator(); It; ++It)
	{
		if (NowSeconds - It.Value() < FieldKeepAliveSeconds)
		{
			continue;
		}
		if (UGridSampleGrassComponent* Field = It.Key().Get())
		{
			Fields.Remove(Field);
			Field->DestroyComponent();
		}
		It.RemoveCurrent();
	}

	TSet<const UGridSampleGrassPreset*> UsedSettings;
	for (const TPair<TWeakObjectPtr<UObject>, FMember>& Member : Members)
	{
		UsedSettings.Add(Member.Value.Key.Preset.Get());
	}
	for (const TPair<TObjectPtr<UGridSampleGrassComponent>, int32>& Field : Fields)
	{
		UsedSettings.Add(Field.Key->Preset.Get());
	}
	for (auto It = SharedPresets.CreateIterator(); It; ++It)
	{
		if (!UsedSettings.Contains(It.Key()))
		{
			It.RemoveCurrent();
		}
	}
	for (auto It = PresetGroups.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid() || !It.Value().IsValid() || !UsedSettings.Contains(It.Value().Get()))
		{
			It.RemoveCurrent();
		}
	}
}

void UGridSampleGrassFieldSubsystem::AssignLayers(const FFieldKey& Group)
{
	const UGridSampleGrassPreset& Preset = *Group.Preset;
	const bool bLandscape = Group.bLandscape;
	float MaxBladeHeightCm = 0.0f;
	for (const FGridSampleGrassTypeDesc& Type : Preset.Tuning.GrassTypes)
	{
		MaxBladeHeightCm = FMath::Max3(MaxBladeHeightCm, Type.BladeHeightCm.X, Type.BladeHeightCm.Y);
	}
	TArray<FMember*> Patches;
	int64 NumVertices = 0;
	for (TPair<TWeakObjectPtr<UObject>, FMember>& Pair : Members)
	{
		if (Pair.Value.Key.GetGroup() == Group)
		{
			Patches.Add(&Pair.Value);
			NumVertices += Pair.Value.Data.Outline.PolygonCm.Num();
		}
	}
	const auto SetLayer = [this](FMember& Member, int32 Layer)
	{
		if (Member.Key.Layer != Layer)
		{
			DirtyFields.Add(Member.Key);
			Member.Key.Layer = Layer;
			DirtyFields.Add(Member.Key);
		}
	};
	const auto AssignStack = [bLandscape, MaxBladeHeightCm, &SetLayer](TArrayView<FMember*> Stack, int32 FirstLayer)
	{
		FBox Bounds(ForceInit);
		bool bHorizontal = true;
		for (const FMember* Member : Stack)
		{
			Bounds += Member->Data.Outline.BoundsCm;
			bHorizontal &= Member->Data.Outline.Plane.SlopeZ == FVector2f::ZeroVector;
		}
		// Flat patches within one blade height cannot hide one another, even with identical XY bounds.
		if (bLandscape || (bHorizontal && Bounds.Max.Z - Bounds.Min.Z <= MaxBladeHeightCm))
		{
			for (FMember* Member : Stack)
			{
				SetLayer(*Member, FirstLayer);
			}
			return FirstLayer + 1;
		}
		// Lowest bottom first, so the higher of two stacked actors moves up, even when one is a long ramp.
		Algo::Sort(Stack, [](const FMember* A, const FMember* B) { return A->Data.Outline.BoundsCm.Min.Z != B->Data.Outline.BoundsCm.Min.Z ? A->Data.Outline.BoundsCm.Min.Z < B->Data.Outline.BoundsCm.Min.Z : A->Data.Outline.BoundsCm.Max.Z < B->Data.Outline.BoundsCm.Max.Z; });
		struct FStackSemantics
		{
			enum { MaxElementsPerLeaf = 16, MinInclusiveElementsPerNode = 7, MaxNodeDepth = 12 };
			using ElementAllocator = TInlineAllocator<MaxElementsPerLeaf>;
			static FBoxCenterAndExtent GetBoundingBox(const FMember* Member)
			{
				const FBox& Bounds = Member->Data.Outline.BoundsCm;
				return FBoxCenterAndExtent(FVector(FVector2D(Bounds.GetCenter()), 0.0), FVector(FVector2D(Bounds.GetExtent()), 0.0));
			}
			static bool AreElementsEqual(const FMember* A, const FMember* B)
			{
				return A == B;
			}
			static void SetElementId(FMember* Member, FOctreeElementId2 Id)
			{
			}
		};
		struct FLayer
		{
			TArray<FMember*, TInlineAllocator<16>> Members;
			TUniquePtr<TOctree2<FMember*, FStackSemantics>> NearbyPatches;
			FBox Bounds = FBox(ForceInit);
			bool bHorizontal = true;
		};
		TArray<FLayer> Layers;
		for (FMember* Member : Stack)
		{
			const FGridSampleGrassMemberOutline& Outline = Member->Data.Outline;
			const bool bMemberHorizontal = Outline.Plane.SlopeZ == FVector2f::ZeroVector;
			const auto Overlaps = [Member, MaxBladeHeightCm](const FMember* Below) { return AreStacked(Below->Data.Outline, Member->Data.Outline, MaxBladeHeightCm); };
			int32 LayerIndex = 0;
			for (; LayerIndex < Layers.Num(); ++LayerIndex)
			{
				const FLayer& Layer = Layers[LayerIndex];
				const double HeightRange = FMath::Max(Layer.Bounds.Max.Z, Outline.BoundsCm.Max.Z) - FMath::Min(Layer.Bounds.Min.Z, Outline.BoundsCm.Min.Z);
				if (Layer.bHorizontal && bMemberHorizontal && HeightRange <= MaxBladeHeightCm)
				{
					break;
				}
				// One overlapping patch is enough to rule out a layer. Do not visit the rest of it.
				const bool bBlocked = Layer.NearbyPatches
					? Layer.NearbyPatches->FindFirstElementWithBoundsTest(FStackSemantics::GetBoundingBox(Member), [&Overlaps](const FMember* Below) { return !Overlaps(Below); }).IsValidId()
					: Layer.Members.ContainsByPredicate(Overlaps);
				if (!bBlocked)
				{
					break;
				}
			}
			if (LayerIndex == Layers.Num())
			{
				Layers.AddDefaulted();
			}
			FLayer& Layer = Layers[LayerIndex];
			Layer.Bounds += Outline.BoundsCm;
			Layer.bHorizontal &= bMemberHorizontal;
			// Small layers avoid a tree allocation. Larger ones keep only the spatial index.
			if (!Layer.NearbyPatches && Layer.Members.Num() == FStackSemantics::MaxElementsPerLeaf)
			{
				Layer.NearbyPatches = MakeUnique<TOctree2<FMember*, FStackSemantics>>(FVector(FVector2D(Bounds.GetCenter()), 0.0), FMath::Max3(Bounds.GetExtent().X, Bounds.GetExtent().Y, 1.0));
				for (FMember* Existing : Layer.Members)
				{
					Layer.NearbyPatches->AddElement(Existing);
				}
				Layer.Members.Reset();
			}
			if (Layer.NearbyPatches)
			{
				Layer.NearbyPatches->AddElement(Member);
			}
			else
			{
				Layer.Members.Add(Member);
			}
			SetLayer(*Member, FirstLayer + LayerIndex);
		}
		return FirstLayer + Layers.Num();
	};

	using namespace GridSampleGrassExclusion;
	constexpr int32 ShapeBudget = MaxCoverageShapes - ReservedExclusionShapes;
	constexpr int32 VertexBudget = MaxCoverageVertices - ReservedExclusionVertices;
	if (Patches.Num() <= ShapeBudget && NumVertices <= VertexBudget)
	{
		AssignStack(Patches, 0);
		return;
	}
	// Keep each source preset together. Merging must not drop coverage that its separate fields kept.
	Algo::Sort(Patches, [](const FMember* A, const FMember* B)
	{
		const UGridSampleGrassPreset* SourceA = A->Data.Preset.Get();
		const UGridSampleGrassPreset* SourceB = B->Data.Preset.Get();
		return (SourceA ? SourceA->GetUniqueID() : 0u) < (SourceB ? SourceB->GetUniqueID() : 0u);
	});
	int32 FirstPatch = 0;
	int32 NextLayer = 0;
	int64 BatchVertices = 0;
	for (int32 FirstSource = 0; FirstSource < Patches.Num();)
	{
		int32 EndSource = FirstSource;
		int64 SourceVertices = 0;
		while (EndSource < Patches.Num() && Patches[EndSource]->Data.Preset == Patches[FirstSource]->Data.Preset)
		{
			SourceVertices += Patches[EndSource++]->Data.Outline.PolygonCm.Num();
		}
		if (FirstSource > FirstPatch && (EndSource - FirstPatch > ShapeBudget || BatchVertices + SourceVertices > VertexBudget))
		{
			NextLayer = AssignStack(MakeArrayView(Patches).Slice(FirstPatch, FirstSource - FirstPatch), NextLayer);
			FirstPatch = FirstSource;
			BatchVertices = 0;
		}
		BatchVertices += SourceVertices;
		FirstSource = EndSource;
	}
	if (FirstPatch < Patches.Num())
	{
		AssignStack(MakeArrayView(Patches).Slice(FirstPatch, Patches.Num() - FirstPatch), NextLayer);
	}
}

void UGridSampleGrassFieldSubsystem::RebuildField(const FFieldKey& Key, double NowSeconds)
{
	UGridSampleGrassPreset* Preset = Key.Preset.Get();
	if (!Preset)
	{
		// A deleted preset can't be looked up by key anymore, so drop every field left without one.
		DestroyFieldsWhere([](const UGridSampleGrassComponent& Field) { return !IsValid(Field.Preset); });
		return;
	}
	FGridSampleGrassChunkShapes Shapes;
	// Members' exclusion splines cut the shared field, like props do.
	TArray<TObjectPtr<USplineComponent>> ExclusionSplines;
	for (const TPair<TWeakObjectPtr<UObject>, FMember>& Pair : Members)
	{
		if (!Pair.Key.IsValid() || Pair.Value.Key != Key)
		{
			continue;
		}
		if (Shapes.Planes.Num() >= (int32)FGridSampleGrassChunkShapes::NoChunk)
		{
			UE_CLOGF(!bWarnedChunkLimit, LogGridSampleGrass, Warning, "Grass preset '%ls' has more than %u grass patches in one world, the rest grow no grass.", *Preset->GetPathName(), FGridSampleGrassChunkShapes::NoChunk);
			bWarnedChunkLimit = true;
			break;
		}
		Pair.Value.Data.Outline.AppendTo(Shapes);
		for (const TWeakObjectPtr<USplineComponent>& WeakSpline : Pair.Value.Data.ExclusionSplines)
		{
			if (USplineComponent* Spline = WeakSpline.Get())
			{
				ExclusionSplines.Add(Spline);
			}
		}
	}

	if (UGridSampleGrassComponent* Field = FindField(Key))
	{
		if (Shapes.IsEmpty())
		{
			EmptySinceSeconds.FindOrAdd(Field, NowSeconds);
		}
		else
		{
			EmptySinceSeconds.Remove(Field);
		}
		if (Field->ExclusionSplines != ExclusionSplines)
		{
			Field->ExclusionSplines = MoveTemp(ExclusionSplines);
			GridSampleGrassExclusion::RequestMovementRebuild(GetWorld());
		}
		Field->SetChunkShapes(MoveTemp(Shapes));
		return;
	}
	if (Shapes.IsEmpty())
	{
		return;
	}
	// The name is what r.GridSampleGrass.DebugField matches.
	const FString FieldName = Preset->GetName() + (Key.bLandscape ? TEXT("_Landscape") : TEXT("")) + (Key.Layer > 0 ? FString::Printf(TEXT("_Layer%d"), Key.Layer) : FString());
	UGridSampleGrassComponent* Field = NewObject<UGridSampleGrassComponent>(this, MakeUniqueObjectName(this, UGridSampleGrassComponent::StaticClass(), FName(FieldName)), RF_Transient);
	Field->ExclusionSplines = MoveTemp(ExclusionSplines);
	Field->InitChunkField(*Preset, Key.bLandscape, Key.bHideBelowField, Key.HideBelowFieldOffsetCm, MoveTemp(Shapes));
	Field->RegisterComponentWithWorld(GetWorld());
	Fields.Add(Field, Key.Layer);
}

void UGridSampleGrassFieldSubsystem::DestroyFieldsWhere(TFunctionRef<bool(const UGridSampleGrassComponent&)> Predicate)
{
	for (auto It = Fields.CreateIterator(); It; ++It)
	{
		UGridSampleGrassComponent* Field = It.Key();
		if (Field && Predicate(*Field))
		{
			EmptySinceSeconds.Remove(Field);
			It.RemoveCurrent();
			Field->DestroyComponent();
		}
	}
}

void UGridSampleGrassFieldSubsystem::Clear()
{
	DestroyFieldsWhere([](const UGridSampleGrassComponent&) { return true; });
	Fields.Reset();
	PresetGroups.Reset();
	SharedPresets.Reset();
	EmptySinceSeconds.Reset();
	WaitingForLandscape.Reset();
	Members.Reset();
	DirtyMembers.Reset();
	DirtyFields.Reset();
}

void UGridSampleGrassFieldSubsystem::OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources)
{
	// Members re-register if the world is reused, and a cleaned-up world must not make new fields.
	if (World == GetWorld())
	{
		Clear();
	}
}
