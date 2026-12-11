// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/DataAsset.h"
#include "HAL/PlatformTime.h"
#include "GridSampleGrassExclusion.h"
#include "GridSampleGrassSettings.h"
#include "Subsystems/WorldSubsystem.h"
#include "Templates/Function.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "UObject/UnrealType.h"
#include "GridSampleGrassPreset.generated.h"

class UGridSampleGrassComponent;
class USplineComponent;

/** Why a grass patch grows nothing. Shared by actor and entity authoring. */
enum class EGridSampleGrassMemberIssue : uint8
{
	None,
	NoGrassTypes,
	TooSteep,
	TooSmall,
	SelfIntersecting,
	NoLandscape,
	PresetUnavailable,
};

/** Shared grass settings. Compatible actor and entity patches draw as one field. */
UCLASS(MinimalAPI, BlueprintType)
class UGridSampleGrassPreset : public UDataAsset
{
	GENERATED_BODY()

public:
	UGridSampleGrassPreset();

	UPROPERTY(EditAnywhere, Category = "Grass", meta = (ShowOnlyInnerProperties))
	FGridSampleGrassTuning Tuning;

	//~ Begin UObject Interface
	virtual void PostLoad() override;
#if WITH_EDITOR
	virtual void PostInitProperties() override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif
	//~ End UObject Interface
};

#if WITH_EDITOR
class IDetailCustomization;

namespace GridSampleGrassEditing
{
	GRIDSAMPLEGRASS_API FText GetMemberIssueText(EGridSampleGrassMemberIssue Issue);

	struct FPresetTarget
	{
		TWeakObjectPtr<UObject> Object;
		FName PresetProperty;
		FName TuningProperty;
		FString AssetName;
		// An assigned reference can exist before its asset is available.
		TFunction<bool()> HasPresetReference;
		TFunction<UGridSampleGrassPreset*()> GetPreset;
		TFunction<void(UGridSampleGrassPreset*)> SetPreset;
		TFunction<FGridSampleGrassTuning()> GetTuning;
	};

	GRIDSAMPLEGRASS_API TSharedRef<IDetailCustomization> MakePresetDetails(TFunction<FPresetTarget(UObject*)> BindTarget);
	GRIDSAMPLEGRASS_API FString GetPresetFolder(const UObject& Source);
	GRIDSAMPLEGRASS_API UGridSampleGrassPreset* CreatePresetAsset(const UObject& Source, const FString& Label, const FGridSampleGrassTuning& Tuning);
	/** Notify actor and entity editors when a custom control changes an authored property. */
	GRIDSAMPLEGRASS_API void EditProperty(UObject& Object, FName PropertyName, TFunctionRef<void()> Apply, EPropertyChangeType::Type ChangeType = EPropertyChangeType::ValueSet);
}
#endif

/** A grass patch in world space, shared by actor and entity members. */
struct FGridSampleGrassMemberOutline
{
	TArray<FVector2f> PolygonCm;
	FGridSampleGrassChunkPlane Plane;
	FBox BoundsCm = FBox(ForceInit);

	/** Validate and project a local outline onto the grass plane. Dimensions are in cm. */
	GRIDSAMPLEGRASS_API EGridSampleGrassMemberIssue Build(const FTransform& Frame, const FVector2D& HalfExtentCm, TArray<FVector2D> LocalOutlineCm);

	void AppendTo(FGridSampleGrassChunkShapes& Shapes) const
	{
		Shapes.Outlines.Add(PolygonCm, FBox2f(PolygonCm));
		Shapes.Planes.Add(Plane);
		Shapes.BoundsCm += BoundsCm;
	}
};

/** Authored inputs for one patch, independent of the object that supplies them. */
struct FGridSampleGrassMemberData
{
	TWeakObjectPtr<UGridSampleGrassPreset> Preset;
	FGridSampleGrassMemberOutline Outline;
	TArray<TWeakObjectPtr<USplineComponent>> ExclusionSplines;
	EGridSampleGrassMemberIssue Issue = EGridSampleGrassMemberIssue::None;
	bool bEnabled = false;
	bool bLandscape = false;
	bool bHideBelowField = false;
	float HideBelowFieldOffsetCm = 0.0f;
};

DECLARE_DELEGATE_OneParam(FGridSampleGrassGatherMember, FGridSampleGrassMemberData&);
DECLARE_DELEGATE_OneParam(FGridSampleGrassReportIssue, EGridSampleGrassMemberIssue);

/** Keeps one hidden grass field per matching settings, ground and layer, shared by all patch sources. */
UCLASS(MinimalAPI)
class UGridSampleGrassFieldSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	/** Source identifies a patch and owns its data. Delegates must use weak object bindings. */
	GRIDSAMPLEGRASS_API void AddMember(UObject* Source, FGridSampleGrassGatherMember Gather, FGridSampleGrassReportIssue ReportIssue = {});
	GRIDSAMPLEGRASS_API void RemoveMember(UObject* Source);
	/** Gather changed patches next tick, so moving or streaming many patches costs one update. */
	GRIDSAMPLEGRASS_API void MarkMemberDirty(UObject* Source);
	/** Runs pending updates first, so material access works as soon as a patch registers. */
	GRIDSAMPLEGRASS_API UGridSampleGrassComponent* FindMemberField(const UObject& Source);
	/** Rebuilds the fields of an edited preset in every world. */
	GRIDSAMPLEGRASS_API static void NotifyPresetChanged(UGridSampleGrassPreset* Preset);

	//~ Begin UWorldSubsystem Interface
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	//~ End UWorldSubsystem Interface

	//~ Begin FTickableGameObject Interface
	virtual void Tick(float DeltaTime) override;
	virtual bool IsTickable() const override { return !DirtyMembers.IsEmpty() || !DirtyFields.IsEmpty() || !EmptySinceSeconds.IsEmpty() || (!WaitingForLandscape.IsEmpty() && FPlatformTime::Seconds() >= NextLandscapeCheckSeconds); }
	virtual bool IsTickableInEditor() const override { return true; }
	virtual bool IsTickableWhenPaused() const override { return true; }
	virtual TStatId GetStatId() const override;
	//~ End FTickableGameObject Interface

protected:
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

private:
	/** Immutable settings, ground and layer. Landscape patches follow terrain in a separate field. */
	struct FFieldKey
	{
		TWeakObjectPtr<UGridSampleGrassPreset> Preset;
		bool bLandscape = false;
		/** Separate fields for stacked surfaces and for preset groups that cannot share the coverage budget. */
		int32 Layer = 0;
		/** A field hides as a whole, judged by the patch nearest the camera, so patches that hide differently never share one. Like patches of different presets, their overlaps draw twice and their exclusion splines don't cut each other. */
		bool bHideBelowField = false;
		float HideBelowFieldOffsetCm = 0.0f;

		/** The key without its layer. Patches in one group are stacked into layers together. */
		FFieldKey GetGroup() const
		{
			FFieldKey Group = *this;
			Group.Layer = 0;
			return Group;
		}

		bool operator==(const FFieldKey&) const = default;
		friend uint32 GetTypeHash(const FFieldKey& Key)
		{
			return HashCombineFast(HashCombineFast(GetTypeHash(Key.Preset), (uint32)Key.Layer * 4u + (uint32)Key.bLandscape * 2u + (uint32)Key.bHideBelowField), GetTypeHash(Key.HideBelowFieldOffsetCm));
		}
	};

	struct FMember
	{
		/** The field this outline feeds, unset when it grows nothing. */
		FFieldKey Key;
		FGridSampleGrassMemberData Data;
		uint64 Registration = 0;
		FGridSampleGrassGatherMember Gather;
		FGridSampleGrassReportIssue ReportIssue;
	};

	UGridSampleGrassPreset* FindOrAddSharedPreset(UGridSampleGrassPreset& Source);
	void UpdateFields();
	/** Stacks the patches of one group into layers without adding coverage overflow or hiding stacked surfaces. */
	void AssignLayers(const FFieldKey& Group);
	void RebuildField(const FFieldKey& Key, double NowSeconds);
	UGridSampleGrassComponent* FindField(const FFieldKey& Key) const;
	void DestroyFieldsWhere(TFunctionRef<bool(const UGridSampleGrassComponent&)> Predicate);
	/** Destroys every field and forgets every member. */
	void Clear();
	/** Fields belong to no level, so remove them here before the world tears down. */
	void OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources);

	uint64 NextRegistration = 0;
	TMap<TWeakObjectPtr<UObject>, FMember> Members;
	TSet<TWeakObjectPtr<UObject>> DirtyMembers;
	TSet<FFieldKey> DirtyFields;
	// Source assets stay independent, while fields read immutable copies of their matching settings.
	TMap<TWeakObjectPtr<UGridSampleGrassPreset>, TWeakObjectPtr<UGridSampleGrassPreset>> PresetGroups;
	UPROPERTY(Transient)
	TMap<TObjectPtr<UGridSampleGrassPreset>, uint32> SharedPresets;
	/** Empty fields stay around a while, so streaming back and forth doesn't recapture the atlas. */
	TMap<TWeakObjectPtr<UGridSampleGrassComponent>, double> EmptySinceSeconds;
	/** Actors flagged for a missing Landscape, rechecked once one loads so the warning clears. */
	TSet<TWeakObjectPtr<UObject>> WaitingForLandscape;
	/** A level that never gets a Landscape would otherwise be searched every frame. */
	double NextLandscapeCheckSeconds = 0.0;

	/** Owns the fields. Their preset is an immutable settings copy, and the value records their stacking layer. */
	UPROPERTY(Transient)
	TMap<TObjectPtr<UGridSampleGrassComponent>, int32> Fields;

	bool bWarnedChunkLimit = false;
	/** FindMemberField runs pending updates, which must not start again from inside one. */
	bool bUpdatingFields = false;
	FDelegateHandle WorldCleanupHandle;
};
