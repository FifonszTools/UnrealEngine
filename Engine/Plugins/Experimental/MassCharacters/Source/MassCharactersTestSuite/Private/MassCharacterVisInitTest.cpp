// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassCharacterKeyedTestVisualizationHandler.h"
#include "MassCharactersTestFixtures.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassCharacterKeyedTestVisualizationHandler)

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "Components/InstancedSkinnedMeshComponent.h"
#include "CoreGlobals.h"
#include "Engine/SkeletalMesh.h"
#include "Example/MassSimpleMovementTrait.h"
#include "GameFramework/Actor.h"
#include "Mass/Processor.h"
#include "MassCharacterAttachmentTypes.h"
#include "MassCharacterFragments.h"
#include "MassCharacterProcessors.h"
#include "MassCharacterSubsystem.h"
#include "MassCharacterTraits.h"
#include "MassCharacterTypes.h"
#include "MassCharacterVisInitTestTypes.h"
#include "MassCommonFragments.h"
#include "MassEntityConfigAsset.h"
#include "MassEntityTemplate.h"
#include "MassLODFragments.h"
#include "MassNetClientSubsystem.h"
#include "MassNetProcessors.h"
#include "MassNetProfile.h"
#include "MassNetProfileBuilder.h"
#include "MassNetProxy.h"
#include "MassNetworkFragments.h"
#include "MassRepresentationFragments.h"
#include "MassRepresentationSubsystem.h"
#include "MassRepresentationTypes.h"
#include "MassSkinnedMeshRepresentationTypes.h"
#include "MassUpdateSkinnedMeshProcessor.h"
#include "MassVisualizationComponent.h"
#include "Misc/DataValidation.h"
#include "Misc/Optional.h"
#include "Misc/ScopedCVar.h"
#include "SkinningSceneExtensionProxy.h"
#include "UObject/ObjectKey.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

UE_DISABLE_OPTIMIZATION_SHIP

/**
 * Client visualization binding: UMassCharacterSubsystem::BindVisualization, called by UMassCharacterVisInitProcessor for tagged entities
 * and by game processors, and RequestVisualizationInit, which tags entities again when a reference update changes their key.
 */
namespace UE::MassCharacters::Tests::VisInit
{

// Far above anything the process-wide NetID counter issues during a test run.
constexpr uint32 DisabledEntityNetID = 0xFFFFFF01;
constexpr uint32 EnabledEntityNetID = 0xFFFFFF02;
constexpr int32 ExpectedOnce = 1;
// Arbitrary non-zero id. Zero is InvalidMassNetSchemaId.
constexpr FMassNetSchemaId TestSchemaId = 0xC4C4C4C4;
constexpr uint32 TestTemplateId = 0;
constexpr int32 VisualizationKeySlot = 0;
// Arbitrary. Test meshes have no animation provider to read the id.
constexpr int32 StandInTrackId = 7;
// World seconds a component keeps the track of an entity it stopped rendering, set on the console variable for each test.
constexpr float TestTrackReleaseDelaySeconds = 0.5f;
constexpr float TrackReleaseMarginSeconds = 0.1f;
const TCHAR* const TrackReleaseDelayCVarName = TEXT("mass.representation.ISKM.TrackReleaseDelaySeconds");
const FName MissingBoneName("MissingBone");
constexpr int32 BodyEntryIndex = 0;
// A desc is built when it is registered, so a bind lands in its first frame.
constexpr int32 MaxFramesToBind = 1;

/** Element groups FVisInitTestBase::CreateVisInitEntity adds. */
enum class EVisInitElements : uint8
{
	None = 0,
	/** FMassCharacterVisualizationFragment. */
	Visualization = 1 << 0,
	/** FMassRepresentationFragment. */
	Representation = 1 << 1,
	/** FMassCharacterInstancedVisualizationParameters. */
	VisualizationParameters = 1 << 2,
	/** FMassNetworkIDFragment. */
	NetID = 1 << 3,
	/** FMassCharacterClientVisInitTag. */
	VisInitTag = 1 << 4,
	/**
	 * What UMassUpdateInstancedSkinnedMeshProcessor needs to place an instance for the rendered desc, with the
	 * representation set to skinned mesh instances. Needs EVisInitElements::Representation.
	 */
	Rendering = 1 << 5,
	/** FMassCharacterAttachmentsTag. */
	AttachmentsTag = 1 << 6,

	/** What a client character template carries for visualization init. */
	ClientVisInit = Visualization | Representation | VisualizationParameters | NetID | VisInitTag | AttachmentsTag,
};
ENUM_CLASS_FLAGS(EVisInitElements)

struct FVisInitEntityDesc
{
	EVisInitElements Elements = EVisInitElements::ClientVisInit;

	/** Needs EVisInitElements::Visualization. */
	const UObject* VisualizationKey = nullptr;
	UMassCharacterVisualizationHandler* Handler = nullptr;
	bool bAssignHandler = true;

	/** Needs EVisInitElements::NetID. */
	FMassNetworkID NetID;

	/** Needs EVisInitElements::Visualization. */
	FMassCharacterAttachmentSetId AttachmentSetId;
};

/** Which binding paths a test frame runs. */
enum class EFrameBinding : uint8
{
	/** UMassCharacterVisInitProcessor only, for tagged entities. */
	VisInit,
	/** A game processor binding every visualized entity, then UMassCharacterVisInitProcessor. */
	GameThenVisInit,
};

struct FVisInitTestBase : FCharacterTestBase
{
	virtual bool SetUp() override
	{
		if (!FCharacterTestBase::SetUp())
		{
			return false;
		}
		TrackReleaseDelayOverride.Emplace(TrackReleaseDelayCVarName, TestTrackReleaseDelaySeconds);
		FallbackDescHandle = RegisterTestDesc();
		AITEST_TRUE("The fallback desc is expected to register", FallbackDescHandle.IsValid());
		return true;
	}

	virtual void TearDown() override
	{
		TrackReleaseDelayOverride.Reset();
		FCharacterTestBase::TearDown();
	}

protected:
	FMassEntityHandle CreateVisInitEntity(const FVisInitEntityDesc& Desc)
	{
		const bool bKeyWithoutFragment = (Desc.VisualizationKey != nullptr || Desc.AttachmentSetId.IsValid())
			&& !EnumHasAnyFlags(Desc.Elements, EVisInitElements::Visualization);
		const bool bNetIDWithoutFragment = Desc.NetID.IsValid() && !EnumHasAnyFlags(Desc.Elements, EVisInitElements::NetID);
		const bool bRenderingWithoutRepresentation = EnumHasAnyFlags(Desc.Elements, EVisInitElements::Rendering)
			&& !EnumHasAnyFlags(Desc.Elements, EVisInitElements::Representation);
		if (bKeyWithoutFragment || bNetIDWithoutFragment || bRenderingWithoutRepresentation)
		{
			GetTestRunner().AddError(TEXT("FVisInitEntityDesc sets a key, attachment set, NetID or rendering without the element it needs"));
			return FMassEntityHandle();
		}

		TArray<const UScriptStruct*> Types;
		TArray<FInstancedStruct> InitialFragments;
		FMassArchetypeSharedFragmentValues SharedFragments;
		if (EnumHasAnyFlags(Desc.Elements, EVisInitElements::Visualization))
		{
			FMassCharacterVisualizationFragment Visualization;
			Visualization.VisualizationData = FMassCharacterVisualizationKey(Desc.VisualizationKey);
			Visualization.AttachmentSetId = Desc.AttachmentSetId;
			InitialFragments.Add(FInstancedStruct::Make(Visualization));
		}
		if (EnumHasAnyFlags(Desc.Elements, EVisInitElements::Representation))
		{
			FMassRepresentationFragment Representation;
			Representation.SkinnedMeshDescHandle = FallbackDescHandle;
			if (EnumHasAnyFlags(Desc.Elements, EVisInitElements::Rendering))
			{
				Representation.CurrentRepresentation = EMassRepresentationType::SkinnedMeshInstance;
			}
			InitialFragments.Add(FInstancedStruct::Make(Representation));
		}
		if (EnumHasAnyFlags(Desc.Elements, EVisInitElements::Rendering))
		{
			InitialFragments.Add(FInstancedStruct::Make(FTransformFragment()));
			InitialFragments.Add(FInstancedStruct::Make(FMassRepresentationLODFragment()));
			Types.Add(FMassVisualizationChunkFragment::StaticStruct());
			FMassRepresentationSubsystemSharedFragment SubsystemFragment;
			SubsystemFragment.SetRepresentationSubsystem(CharacterSubsystem);
			SharedFragments.Add(EntityManager->GetOrCreateSharedFragment(SubsystemFragment));
		}
		if (EnumHasAnyFlags(Desc.Elements, EVisInitElements::VisualizationParameters))
		{
			FMassCharacterInstancedVisualizationParameters Parameters;
			if (Desc.bAssignHandler)
			{
				Parameters.VisualizationLookupObject = Desc.Handler != nullptr ? Desc.Handler : MakeKeyedHandler(nullptr);
			}
			SharedFragments.Add(EntityManager->GetOrCreateConstSharedFragment(Parameters));
		}
		if (EnumHasAnyFlags(Desc.Elements, EVisInitElements::NetID))
		{
			FMassNetworkIDFragment NetIDFragment;
			NetIDFragment.NetID = Desc.NetID;
			InitialFragments.Add(FInstancedStruct::Make(NetIDFragment));
		}
		if (EnumHasAnyFlags(Desc.Elements, EVisInitElements::VisInitTag))
		{
			Types.Add(FMassCharacterClientVisInitTag::StaticStruct());
		}
		if (EnumHasAnyFlags(Desc.Elements, EVisInitElements::AttachmentsTag))
		{
			Types.Add(FMassCharacterAttachmentsTag::StaticStruct());
		}
		return CreateEntity(Types, InitialFragments, SharedFragments);
	}

	UMassCharacterKeyedTestVisualizationHandler* MakeKeyedHandler(const UObject* Key)
	{
		UMassCharacterKeyedTestVisualizationHandler* Handler = NewAutoDestroyObject<UMassCharacterKeyedTestVisualizationHandler>();
		Handler->Key = Key;
		return Handler;
	}

	FMassEntityHandle CreateClientCharacter(const UObject* VisualizationKey)
	{
		FVisInitEntityDesc Desc;
		Desc.VisualizationKey = VisualizationKey;
		return CreateVisInitEntity(Desc);
	}

	/** A tagged client character that RunRenderFrame places instances for. */
	FMassEntityHandle CreateRenderedCharacter(const UObject* VisualizationKey)
	{
		FVisInitEntityDesc Desc;
		Desc.Elements |= EVisInitElements::Rendering;
		Desc.VisualizationKey = VisualizationKey;
		return CreateVisInitEntity(Desc);
	}

	/**
	 * One client frame of the steps that place instances: visual changes begin, binding, transform batching, then visual
	 * changes end, which removes the instances no entity updated that frame.
	 */
	bool RunRenderFrame(const EFrameBinding Binding = EFrameBinding::VisInit)
	{
		UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		AITEST_NOT_NULL("The character subsystem is expected to own a visualization component", VisualizationComponent);
		VisualizationComponent->BeginVisualChanges();
		const bool bGameBindRan = Binding != EFrameBinding::GameThenVisInit || RunGameBind();
		const bool bProcessorsRan = bGameBindRan && RunVisInit() && RunProcessor<UMassCharacterAttachmentInstanceProcessor>()
			&& RunProcessor<UMassUpdateInstancedSkinnedMeshProcessor>();
		VisualizationComponent->EndVisualChanges();
		return bProcessorsRan;
	}

	bool RunRenderFrames(const int32 FrameCount, const EFrameBinding Binding = EFrameBinding::VisInit)
	{
		for (int32 Frame = 0; Frame < FrameCount; ++Frame)
		{
			if (!RunRenderFrame(Binding))
			{
				return false;
			}
		}
		return true;
	}

	bool RunGameBind()
	{
		return RunProcessor<UMassCharacterBindVisualizationTestProcessor>();
	}

	/** What the last game binding pass did for Entity. False, with a test error, when Entity is missing from it. */
	bool GetLastGameBind(const FMassEntityHandle Entity, FBindTestRecord& OutRecord)
	{
		const UMassCharacterBindVisualizationTestProcessor* const Processor = GetProcessor<UMassCharacterBindVisualizationTestProcessor>();
		const FBindTestRecord* const Record = Processor ? Processor->FindRecord(Entity) : nullptr;
		if (Record == nullptr)
		{
			GetTestRunner().AddError(FString::Printf(TEXT("The game binding pass did not visit entity %d"), Entity.Index));
			return false;
		}
		OutRecord = *Record;
		return true;
	}

	/** True when the last game binding pass returned Expected for Entity. */
	bool LastGameBindWas(const FMassEntityHandle Entity, const UE::MassCharacters::EBindResult Expected)
	{
		FBindTestRecord Record;
		return GetLastGameBind(Entity, Record) && Record.Result == Expected;
	}

	/** Writes SetId on Entity and runs game binding frames until it binds. False, with a test error, past MaxFramesToBind. */
	bool SwapAttachmentSet(const FMassEntityHandle Entity, const FMassCharacterAttachmentSetId SetId)
	{
		if (!SetAttachmentSet(Entity, SetId))
		{
			return false;
		}
		for (int32 Frame = 0; Frame < MaxFramesToBind; ++Frame)
		{
			FBindTestRecord Record;
			if (!RunRenderFrame(EFrameBinding::GameThenVisInit) || !GetLastGameBind(Entity, Record))
			{
				return false;
			}
			if (Record.Result == UE::MassCharacters::EBindResult::Bound || Record.Result == UE::MassCharacters::EBindResult::AlreadyBound)
			{
				return true;
			}
		}
		GetTestRunner().AddError(FString::Printf(TEXT("Entity %d did not bind its attachment set within %d frames"), Entity.Index, MaxFramesToBind));
		return false;
	}

	/** Sets Entity's key and raises the reference update a client raises when it lands. True when the update tags the entity. */
	bool ApplyKeyUpdate(const FMassEntityHandle Entity, const UObject* VisualizationKey)
	{
		const bool bKeySet = SetVisualizationKey(Entity, VisualizationKey);
		const bool bBroadcast = BroadcastObjectRefsApplied(MakeClientProxy(Entity));
		FlushCommands();
		return bKeySet && bBroadcast && HasVisInitTag(Entity);
	}

	/** Instances in the component of mesh MeshIndex of Handle's desc. */
	int32 GetDescInstanceCount(const FSkinnedMeshInstanceVisualizationDescHandle Handle, const int32 MeshIndex = BodyEntryIndex)
	{
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedData = FindDescMeshSharedData(Handle, MeshIndex);
		const UInstancedSkinnedMeshComponent* const Component = SharedData ? SharedData->GetInstancedSkinnedMeshComponent() : nullptr;
		return Component ? Component->GetInstanceCount() : 0;
	}

	bool HasInstance(const FSkinnedMeshInstanceVisualizationDescHandle Handle, const FMassEntityHandle Entity, const int32 MeshIndex = BodyEntryIndex)
	{
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedData = FindDescMeshSharedData(Handle, MeshIndex);
		return SharedData && SharedData->GetEntityToPrimitiveIdMap().FindId(Entity).IsValid();
	}

	/** Copies Handle's desc. False when Handle names no desc. */
	bool CopyDesc(const FSkinnedMeshInstanceVisualizationDescHandle Handle, FSkinnedMeshInstanceVisualizationDesc& OutDesc)
	{
		if (!Handle.IsValid())
		{
			return false;
		}
		FMassInstancedSkinnedMeshInfoArrayView MeshInfos = CharacterSubsystem->GetMutableInstancedSkinnedMeshInfos();
		if (!MeshInfos.IsValidIndex(Handle.ToIndex()))
		{
			return false;
		}
		OutDesc = MeshInfos[Handle.ToIndex()].GetDesc();
		return true;
	}

	/**
	 * The bone attachment socket index of Entity's instance of mesh MeshIndex. Instances following the same parent component
	 * and socket at the same time share one index. INDEX_NONE when that instance is missing or unattached.
	 */
	int32 GetAttachmentSocketIndex(const FSkinnedMeshInstanceVisualizationDescHandle Handle, const int32 MeshIndex, const FMassEntityHandle Entity)
	{
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedData = FindDescMeshSharedData(Handle, MeshIndex);
		const FPrimitiveInstanceId InstanceId = FindInstanceId(Handle, MeshIndex, Entity);
		const UInstancedSkinnedMeshComponent* const Component = SharedData ? SharedData->GetInstancedSkinnedMeshComponent() : nullptr;
		if (!InstanceId.IsValid() || Component == nullptr)
		{
			return INDEX_NONE;
		}
		return Component->GetInstanceBoneAttachmentSocketIndex(InstanceId);
	}

	/** The scene id of the component rendering mesh MeshIndex of Handle's desc. Invalid until the desc's components are built. */
	FPrimitiveComponentId GetDescMeshComponentId(const FSkinnedMeshInstanceVisualizationDescHandle Handle, const int32 MeshIndex = BodyEntryIndex)
	{
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedData = FindDescMeshSharedData(Handle, MeshIndex);
		const UInstancedSkinnedMeshComponent* const Component = SharedData ? SharedData->GetInstancedSkinnedMeshComponent() : nullptr;
		return Component ? Component->GetPrimitiveSceneId() : FPrimitiveComponentId();
	}

	/** INDEX_NONE when the first mesh of Handle's desc holds no track for Entity. */
	int32 GetTrackId(const FSkinnedMeshInstanceVisualizationDescHandle Handle, const FMassEntityHandle Entity)
	{
		const FMassInstancedSkinnedMeshComponentSharedData* const SharedData = FindDescMeshSharedData(Handle, BodyEntryIndex);
		const int32* const TrackId = SharedData ? SharedData->GetEntityToTrackMap().Find(Entity) : nullptr;
		return TrackId ? *TrackId : INDEX_NONE;
	}

	/**
	 * Gives Entity a track on the first mesh of Handle's desc. Test meshes have no animation provider to allocate one, and
	 * the release path only reads the entity to track map.
	 */
	bool GiveStandInTrack(const FSkinnedMeshInstanceVisualizationDescHandle Handle, const FMassEntityHandle Entity)
	{
		FMassInstancedSkinnedMeshComponentSharedData* const SharedData = FindDescMeshSharedData(Handle, BodyEntryIndex);
		AITEST_NOT_NULL("Setup: the desc's components are expected to be built", SharedData);
		bool bAlreadyPresent = false;
		SharedData->GetMutableEntityToTrackMap().FindOrAddId(Entity, StandInTrackId, bAlreadyPresent);
		AITEST_FALSE("Setup: the entity is expected to hold no track yet", bAlreadyPresent);
		return true;
	}

	int32 GetLiveInstanceCount() const
	{
		const UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		const TInlineComponentArray<UInstancedSkinnedMeshComponent*> Components(
			VisualizationComponent ? VisualizationComponent->GetOwner() : nullptr);
		int32 InstanceCount = 0;
		for (const UInstancedSkinnedMeshComponent* const Component : Components)
		{
			InstanceCount += Component->GetInstanceCount();
		}
		return InstanceCount;
	}

	int32 GetLiveTrackCount() const
	{
		const UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		if (VisualizationComponent == nullptr)
		{
			return 0;
		}
		const TInlineComponentArray<UInstancedSkinnedMeshComponent*> Components(VisualizationComponent->GetOwner());
		int32 TrackCount = 0;
		for (const UInstancedSkinnedMeshComponent* const Component : Components)
		{
			if (const FMassInstancedSkinnedMeshComponentSharedData* const SharedData =
				VisualizationComponent->GetSharedDataForInstancedSkinnedMeshComponent(Component))
			{
				TrackCount += SharedData->GetEntityToTrackMap().Num();
			}
		}
		return TrackCount;
	}

	/**
	 * Creates a rendered character keyed to VisualizationKey and runs two frames so it shows. Invalid, with a test error, when the
	 * entity has no instance by then.
	 */
	FSkinnedMeshInstanceVisualizationDescHandle CreateShownCharacter(const UObject* VisualizationKey, FMassEntityHandle& OutEntity)
	{
		OutEntity = CreateRenderedCharacter(VisualizationKey);
		const bool bFirstFrameRan = RunRenderFrame();
		const bool bFramesRan = bFirstFrameRan && RunRenderFrame();
		const FSkinnedMeshInstanceVisualizationDescHandle Handle = GetBoundDesc(OutEntity);
		if (!bFramesRan || !HasInstance(Handle, OutEntity))
		{
			GetTestRunner().AddError(TEXT("Setup: the character is expected to render its bound desc after two frames"));
			return FSkinnedMeshInstanceVisualizationDescHandle();
		}
		return Handle;
	}

	/** Tags Entity and runs the processor. True when the entity ends up with a desc. */
	bool BindVisualization(const FMassEntityHandle Entity)
	{
		AddTag<FMassCharacterClientVisInitTag>(Entity);
		return RunVisInit() && GetBoundDesc(Entity).IsValid();
	}

	/** Invalid when the entity is unbound or has no visualization fragment. */
	FSkinnedMeshInstanceVisualizationDescHandle GetBoundDesc(const FMassEntityHandle Entity) const
	{
		const FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		return Visualization ? Visualization->VisualizationHandle : FSkinnedMeshInstanceVisualizationDescHandle();
	}

	/** Invalid when the entity has no attachment set desc or no visualization fragment. */
	FSkinnedMeshInstanceVisualizationDescHandle GetAttachmentDesc(const FMassEntityHandle Entity) const
	{
		const FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		return Visualization ? Visualization->AttachmentHandle : FSkinnedMeshInstanceVisualizationDescHandle();
	}

	/** Invalid when the entity renders nothing or has no representation fragment. */
	FSkinnedMeshInstanceVisualizationDescHandle GetRenderedDesc(const FMassEntityHandle Entity) const
	{
		const FMassRepresentationFragment* const Representation = GetFragment<FMassRepresentationFragment>(Entity);
		return Representation ? Representation->SkinnedMeshDescHandle : FSkinnedMeshInstanceVisualizationDescHandle();
	}

	bool SetVisualizationKey(const FMassEntityHandle Entity, const UObject* VisualizationKey)
	{
		FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		if (Visualization == nullptr)
		{
			return false;
		}
		Visualization->VisualizationData = FMassCharacterVisualizationKey(VisualizationKey);
		return true;
	}

	bool SetAttachmentSet(const FMassEntityHandle Entity, const FMassCharacterAttachmentSetId SetId)
	{
		FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		if (Visualization == nullptr)
		{
			return false;
		}
		Visualization->AttachmentSetId = SetId;
		return true;
	}

	bool IsBoundToCurrentVisualization(const FMassEntityHandle Entity) const
	{
		const FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		return Visualization && CharacterSubsystem->IsBoundToCurrentVisualization(*Visualization);
	}

	/** An untagged client character keyed to VisualizationKey with SetId, for the game binding path. */
	FMassEntityHandle CreateGameBoundCharacter(const UObject* VisualizationKey, const FMassCharacterAttachmentSetId SetId)
	{
		FVisInitEntityDesc Desc;
		Desc.Elements &= ~EVisInitElements::VisInitTag;
		Desc.VisualizationKey = VisualizationKey;
		Desc.AttachmentSetId = SetId;
		return CreateVisInitEntity(Desc);
	}

	bool HasVisInitTag(const FMassEntityHandle Entity) const
	{
		return HasTag<FMassCharacterClientVisInitTag>(Entity);
	}

	bool RunVisInit()
	{
		return RunProcessor<UMassCharacterVisInitProcessor>();
	}

	USkeletalMesh* MakeTransientMesh()
	{
		return NewAutoDestroyObject<USkeletalMesh>();
	}

	/** A transient data asset with one valid mesh entry. */
	UMassCharacterISKMDataAsset* MakeISKMDataAsset()
	{
		FMassCharacterISKMMeshEntry MeshEntry;
		MeshEntry.SkinnedAsset = MakeTransientMesh();
		return MakeISKMDataAsset(MakeArrayView(&MeshEntry, ExpectedOnce));
	}

	/** A transient data asset holding Entries. */
	UMassCharacterISKMDataAsset* MakeISKMDataAsset(TConstArrayView<FMassCharacterISKMMeshEntry> Entries)
	{
		UMassCharacterISKMDataAsset* const DataAsset = NewAutoDestroyObject<UMassCharacterISKMDataAsset>();
		DataAsset->SetMeshEntriesForTest(TArray<FMassCharacterISKMMeshEntry>(Entries));
		return DataAsset;
	}

	/** A transient data asset with EntryCount unattached entries, each a fresh mesh with AttachBoneName. */
	UMassCharacterISKMDataAsset* MakeBodyDataAsset(const int32 EntryCount = ExpectedOnce)
	{
		TArray<FMassCharacterISKMMeshEntry> Entries;
		for (int32 EntryIndex = 0; EntryIndex < EntryCount; ++EntryIndex)
		{
			Entries.AddDefaulted_GetRef().SkinnedAsset = MakeTransientMeshWithBone(AttachBoneName);
		}
		return MakeISKMDataAsset(Entries);
	}

	/** An entry attaching a fresh transient mesh to AttachBoneName on the body entry. */
	FMassCharacterISKMAttachmentEntry MakeAttachmentEntry()
	{
		FMassCharacterISKMAttachmentEntry Entry;
		Entry.Mesh.SkinnedAsset = MakeTransientMesh();
		Entry.Mesh.AttachSocketName = AttachBoneName;
		Entry.BaseParentEntryIndex = BodyEntryIndex;
		return Entry;
	}

	FMassCharacterAttachmentSetId RegisterSet(const FMassCharacterISKMAttachmentEntry& Entry)
	{
		return CharacterSubsystem->RegisterAttachmentSet(MakeArrayView(&Entry, ExpectedOnce));
	}

	/** Registers a set with one fresh attachment entry. Invalid, with a test error, when registration fails. */
	FMassCharacterAttachmentSetId RegisterTestSet()
	{
		const FMassCharacterAttachmentSetId SetId = RegisterSet(MakeAttachmentEntry());
		if (!SetId.IsValid())
		{
			GetTestRunner().AddError(TEXT("Setup: the attachment set is expected to register"));
		}
		return SetId;
	}

	/** Registers a desc for a fresh transient mesh with the character subsystem. */
	FSkinnedMeshInstanceVisualizationDescHandle RegisterTestDesc()
	{
		FSkinnedMeshInstanceVisualizationDesc Desc;
		Desc.Meshes.AddDefaulted_GetRef().Asset = MakeTransientMesh();
		return CharacterSubsystem->FindOrAddSkinnedMeshVisualizationDesc(Desc);
	}

	/** Stands in for the visualization trait's static desc, which new entities render until they bind. */
	FSkinnedMeshInstanceVisualizationDescHandle FallbackDescHandle;

private:
	TOptional<FScopedCVar<float>> TrackReleaseDelayOverride;
};

struct FVisInitTemplateTestBase : FCharacterTestBase
{
protected:
	/** The elements of a template built from UMassCharacterVisualizationTrait, plus a trait supplying the transform it requires. */
	FMassElementBitSet BuildVisualizationTraitTemplateElements()
	{
		UMassEntityConfigAsset* const ConfigAsset = NewAutoDestroyObject<UMassEntityConfigAsset>();
		ConfigAsset->AddTrait(UMassSimpleMovementTrait::StaticClass());
		ConfigAsset->AddTrait(UMassCharacterVisualizationTrait::StaticClass());
		return ConfigAsset->GetOrCreateEntityTemplate(*World).GetCompositionDescriptor().GetElementsBitSet();
	}
};


struct FVisInitBindsDataAssetKeyTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeISKMDataAsset();
		const FMassEntityHandle Entity = CreateClientCharacter(DataAsset);
		const FMassEntityHandle SharingEntity = CreateClientCharacter(DataAsset);

		AITEST_TRUE("The processor is expected to run", RunVisInit());

		const FSkinnedMeshInstanceVisualizationDescHandle BoundHandle = GetBoundDesc(Entity);
		AITEST_TRUE("An ISKM data asset key is expected to bind a desc", BoundHandle.IsValid());
		AITEST_TRUE("The bound desc is expected to differ from the fallback", BoundHandle != FallbackDescHandle);
		AITEST_TRUE("The representation is expected to render the bound desc", GetRenderedDesc(Entity) == BoundHandle);
		AITEST_TRUE("Entities keyed to one data asset are expected to share its desc"
			, GetBoundDesc(SharingEntity) == BoundHandle);
		AITEST_FALSE("The tag is expected to be removed once bound", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBindsDataAssetKeyTest, "System.Mass.Characters.VisInit.BindsDataAssetKey", WorldTestFlags);


struct FVisInitNullKeyKeepsFallbackTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle Entity = CreateClientCharacter(nullptr);

		AITEST_TRUE("The processor is expected to run", RunVisInit());

		AITEST_FALSE("A null key is expected to leave the entity unbound", GetBoundDesc(Entity).IsValid());
		AITEST_TRUE("A null key is expected to keep the fallback desc", GetRenderedDesc(Entity) == FallbackDescHandle);
		AITEST_FALSE("The tag is expected to be removed whatever the outcome", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitNullKeyKeepsFallbackTest, "System.Mass.Characters.VisInit.NullKeyKeepsFallback", WorldTestFlags);


struct FVisInitBoundEntityRebindsOnKeyChangeTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const SecondAsset = MakeISKMDataAsset();
		const FMassEntityHandle Entity = CreateClientCharacter(MakeISKMDataAsset());
		const FMassEntityHandle SecondKeyEntity = CreateClientCharacter(SecondAsset);
		AITEST_TRUE("The processor is expected to run", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = GetBoundDesc(Entity);
		const FSkinnedMeshInstanceVisualizationDescHandle SecondHandle = GetBoundDesc(SecondKeyEntity);
		AITEST_TRUE("Setup: the first pass is expected to bind", FirstHandle.IsValid());
		AITEST_TRUE("Setup: the two keys are expected to have different descs", SecondHandle.IsValid() && SecondHandle != FirstHandle);

		AITEST_TRUE("Setup: the key is expected to be set", SetVisualizationKey(Entity, SecondAsset));
		AITEST_TRUE("A second pass is expected to leave the entity bound", BindVisualization(Entity));

		AITEST_TRUE("A bound entity is expected to rebind to its new key's desc", GetBoundDesc(Entity) == SecondHandle);
		AITEST_TRUE("A rebound entity is expected to render its new desc", GetRenderedDesc(Entity) == SecondHandle);
		AITEST_FALSE("The tag is expected to be removed from a rebound entity", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBoundEntityRebindsOnKeyChangeTest
	, "System.Mass.Characters.VisInit.BoundEntityRebindsOnKeyChange", WorldTestFlags);


struct FVisInitBoundEntityKeepsDescWhenNewKeyCannotBindTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		GetTestRunner().AddExpectedErrorPlain(TEXT("could not resolve visualization object")
			, EAutomationExpectedErrorFlags::Contains, ExpectedOnce);

		const FMassEntityHandle Entity = CreateClientCharacter(MakeISKMDataAsset());
		AITEST_TRUE("The processor is expected to run", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle BoundHandle = GetBoundDesc(Entity);
		AITEST_TRUE("Setup: the first pass is expected to bind", BoundHandle.IsValid());

		AITEST_TRUE("Setup: the key is expected to be set", SetVisualizationKey(Entity, GetTransientPackage()));
		AITEST_TRUE("A second pass is expected to leave the entity bound", BindVisualization(Entity));

		AITEST_TRUE("A key with no desc is expected to keep the bound desc", GetBoundDesc(Entity) == BoundHandle);
		AITEST_TRUE("A key with no desc is expected to keep rendering the bound desc", GetRenderedDesc(Entity) == BoundHandle);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBoundEntityKeepsDescWhenNewKeyCannotBindTest
	, "System.Mass.Characters.VisInit.BoundEntityKeepsDescWhenNewKeyCannotBind", WorldTestFlags);


struct FVisInitLocalVisualizationDisabledSkipsBindingTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeISKMDataAsset();
		FVisInitEntityDesc DisabledDesc;
		DisabledDesc.VisualizationKey = DataAsset;
		DisabledDesc.NetID = FMassNetworkID(DisabledEntityNetID);
		FVisInitEntityDesc EnabledDesc = DisabledDesc;
		EnabledDesc.NetID = FMassNetworkID(EnabledEntityNetID);
		const FMassEntityHandle DisabledEntity = CreateVisInitEntity(DisabledDesc);
		const FMassEntityHandle EnabledEntity = CreateVisInitEntity(EnabledDesc);
		const bool bDisabled = true;
		CharacterSubsystem->SetLocalVisualizationDisabledForEntity(DisabledDesc.NetID, bDisabled);

		AITEST_TRUE("The processor is expected to run", RunVisInit());

		AITEST_FALSE("An entity with local visualization disabled is expected to stay unbound"
			, GetBoundDesc(DisabledEntity).IsValid());
		AITEST_TRUE("An entity with local visualization disabled is expected to keep the fallback desc"
			, GetRenderedDesc(DisabledEntity) == FallbackDescHandle);
		AITEST_FALSE("The tag is expected to be removed from a skipped entity", HasVisInitTag(DisabledEntity));
		AITEST_TRUE("An entity with another NetID is expected to bind", GetBoundDesc(EnabledEntity).IsValid());

		CharacterSubsystem->SetLocalVisualizationDisabledForEntity(DisabledDesc.NetID, !bDisabled);
		AITEST_TRUE("A re-enabled entity is expected to bind once tagged again", BindVisualization(DisabledEntity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitLocalVisualizationDisabledSkipsBindingTest
	, "System.Mass.Characters.VisInit.LocalVisualizationDisabledSkipsBinding", WorldTestFlags);


struct FVisInitBindsEntityWithoutNetIDTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.Elements &= ~EVisInitElements::NetID;
		Desc.VisualizationKey = MakeISKMDataAsset();
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);

		AITEST_TRUE("The processor is expected to run", RunVisInit());

		AITEST_TRUE("An entity without a NetID is expected to bind", GetBoundDesc(Entity).IsValid());
		AITEST_FALSE("The tag is expected to be removed", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBindsEntityWithoutNetIDTest, "System.Mass.Characters.VisInit.BindsEntityWithoutNetID", WorldTestFlags);


struct FVisInitNonDataAssetKeyWarnsOnceTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		GetTestRunner().AddExpectedErrorPlain(TEXT("could not resolve visualization object")
			, EAutomationExpectedErrorFlags::Contains, ExpectedOnce);

		// Two entities and two passes resolve the same wrong-class key three times.
		const UObject* const WrongClassKey = GetTransientPackage();
		const FMassEntityHandle Entity = CreateClientCharacter(WrongClassKey);
		const FMassEntityHandle SharingEntity = CreateClientCharacter(WrongClassKey);
		AITEST_TRUE("The processor is expected to run", RunVisInit());
		AITEST_FALSE("A second pass is expected to leave the entity unbound", BindVisualization(Entity));

		AITEST_FALSE("A key of the wrong class is expected to leave every entity using it unbound"
			, GetBoundDesc(SharingEntity).IsValid());
		AITEST_TRUE("A key of the wrong class is expected to keep the fallback desc", GetRenderedDesc(Entity) == FallbackDescHandle);
		AITEST_FALSE("The tag is expected to be removed", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitNonDataAssetKeyWarnsOnceTest, "System.Mass.Characters.VisInit.NonDataAssetKeyWarnsOnce", WorldTestFlags);


struct FVisInitRejectsInvalidMeshEntriesTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		GetTestRunner().AddExpectedErrorPlain(TEXT("Null SkinnedAsset at Meshes[0]"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		GetTestRunner().AddExpectedErrorPlain(TEXT("is out of range"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		GetTestRunner().AddExpectedErrorPlain(TEXT("references itself"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		const int32 NumInvalidAssets = 3;
		GetTestRunner().AddExpectedErrorPlain(TEXT("could not resolve visualization object"), EAutomationExpectedErrorFlags::Contains, NumInvalidAssets);

		const int32 OutOfRangeParentIndex = 5;
		const int32 SelfParentIndex = 0;

		FMassCharacterISKMMeshEntry NullMeshEntry;

		FMassCharacterISKMMeshEntry OutOfRangeParentEntry;
		OutOfRangeParentEntry.SkinnedAsset = MakeTransientMesh();
		OutOfRangeParentEntry.AttachParentMeshIndex = OutOfRangeParentIndex;

		FMassCharacterISKMMeshEntry SelfParentEntry;
		SelfParentEntry.SkinnedAsset = MakeTransientMesh();
		SelfParentEntry.AttachParentMeshIndex = SelfParentIndex;

		const FMassEntityHandle Entities[] =
		{
			CreateClientCharacter(MakeISKMDataAsset(MakeArrayView(&NullMeshEntry, 1))),
			CreateClientCharacter(MakeISKMDataAsset(MakeArrayView(&OutOfRangeParentEntry, 1))),
			CreateClientCharacter(MakeISKMDataAsset(MakeArrayView(&SelfParentEntry, 1)))
		};

		// The second pass resolves the same assets again, which reads the cached invalid handle.
		AITEST_TRUE("The processor is expected to run", RunVisInit());
		for (const FMassEntityHandle Entity : Entities)
		{
			AITEST_FALSE("A second pass is expected to leave an entity with invalid mesh entries unbound", BindVisualization(Entity));
			AITEST_TRUE("An entity with invalid mesh entries is expected to keep the fallback desc", GetRenderedDesc(Entity) == FallbackDescHandle);
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRejectsInvalidMeshEntriesTest
	, "System.Mass.Characters.VisInit.RejectsInvalidMeshEntries", WorldTestFlags);


struct FVisInitLateReferenceBindsEndToEndTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.Elements &= ~EVisInitElements::VisInitTag;
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);

		AITEST_TRUE("The processor is expected to run", RunVisInit());
		AITEST_FALSE("Before its reference arrives the entity is expected to stay untagged", HasVisInitTag(Entity));

		const TSharedRef<FMassNetReplicationProfile> Profile = MakeShared<FMassNetReplicationProfile>();
		Profile->SchemaId = TestSchemaId;
		Profile->Fragments.Add(FMassNetProfileBuilder::ScanFragment(*FMassCharacterVisualizationFragment::StaticStruct()
			, FMassNetResolvedExclusions(), EMassNetScanLogging::Silent));
		Profile->NumObjectRefs = Profile->Fragments.Last().ObjectRefFields.Num();
		AITEST_EQUAL("The visualization key is expected to be the fragment's only object reference", Profile->NumObjectRefs, ExpectedOnce);

		UMassNetGenericProxy* const Proxy = MakeClientProxy(Entity);
		AITEST_NOT_NULL("Setup: the client proxy is expected to be created", Proxy);
		Proxy->InitForSchema(Profile, TestTemplateId);
		Proxy->ClientEntityHandle = Entity;
		const UMassCharacterISKMDataAsset* const DataAsset = MakeISKMDataAsset();
		Proxy->ReplicatedObjectRefs[VisualizationKeySlot] = DataAsset;
		Proxy->bReplicatedObjectRefsDirty = true;

		ClientSubsystem->RegisterClientProxy(Proxy);
		ClientSubsystem->TickClientProxies();
		ClientSubsystem->UnregisterClientProxy(Proxy);
		FlushCommands();

		const FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		AITEST_TRUE("The replicated reference is expected to land as the key"
			, Visualization != nullptr && Visualization->VisualizationData.GetKeyData() == DataAsset);
		AITEST_TRUE("A late reference is expected to tag the entity", HasVisInitTag(Entity));

		AITEST_TRUE("The processor is expected to run", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle BoundHandle = GetBoundDesc(Entity);
		AITEST_TRUE("A late reference is expected to bind on the next pass", BoundHandle.IsValid());
		AITEST_TRUE("The late binding is expected to replace the fallback"
			, GetRenderedDesc(Entity) == BoundHandle && BoundHandle != FallbackDescHandle);
		AITEST_FALSE("The tag is expected to be removed once bound", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitLateReferenceBindsEndToEndTest
	, "System.Mass.Characters.VisInit.LateReferenceBindsEndToEnd", WorldTestFlags);


struct FVisInitBoundEntityRebindsOnLateReferenceChangeTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.Elements &= ~EVisInitElements::VisInitTag;
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);

		const TSharedRef<FMassNetReplicationProfile> Profile = MakeShared<FMassNetReplicationProfile>();
		Profile->SchemaId = TestSchemaId;
		Profile->Fragments.Add(FMassNetProfileBuilder::ScanFragment(*FMassCharacterVisualizationFragment::StaticStruct()
			, FMassNetResolvedExclusions(), EMassNetScanLogging::Silent));
		Profile->NumObjectRefs = Profile->Fragments.Last().ObjectRefFields.Num();
		AITEST_EQUAL("Setup: the visualization key is expected to be the fragment's only object reference", Profile->NumObjectRefs, ExpectedOnce);

		UMassNetGenericProxy* const Proxy = MakeClientProxy(Entity);
		AITEST_NOT_NULL("Setup: the client proxy is expected to be created", Proxy);
		Proxy->InitForSchema(Profile, TestTemplateId);
		Proxy->ClientEntityHandle = Entity;

		const UMassCharacterISKMDataAsset* const FirstAsset = MakeISKMDataAsset();
		Proxy->ReplicatedObjectRefs[VisualizationKeySlot] = FirstAsset;
		Proxy->bReplicatedObjectRefsDirty = true;
		ClientSubsystem->RegisterClientProxy(Proxy);
		ClientSubsystem->TickClientProxies();
		ClientSubsystem->UnregisterClientProxy(Proxy);
		FlushCommands();

		AITEST_TRUE("Setup: the processor is expected to run", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle BoundHandle = GetBoundDesc(Entity);
		AITEST_TRUE("Setup: the first reference is expected to bind", BoundHandle.IsValid());
		AITEST_FALSE("Setup: the tag is expected to be removed once bound", HasVisInitTag(Entity));

		const UMassCharacterISKMDataAsset* const SecondAsset = MakeISKMDataAsset();
		AITEST_TRUE("Setup: the second asset is expected to differ from the first", SecondAsset != FirstAsset);
		Proxy->ReplicatedObjectRefs[VisualizationKeySlot] = SecondAsset;
		Proxy->bReplicatedObjectRefsDirty = true;
		ClientSubsystem->RegisterClientProxy(Proxy);
		ClientSubsystem->TickClientProxies();
		ClientSubsystem->UnregisterClientProxy(Proxy);
		FlushCommands();

		const FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		AITEST_TRUE("The second reference is expected to land as the key"
			, Visualization != nullptr && Visualization->VisualizationData.GetKeyData() == SecondAsset);
		AITEST_TRUE("A changed reference is expected to tag the bound entity", HasVisInitTag(Entity));

		AITEST_TRUE("The processor is expected to run", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle ReboundHandle = GetBoundDesc(Entity);
		AITEST_TRUE("A changed reference is expected to rebind the entity to a new desc"
			, ReboundHandle.IsValid() && ReboundHandle != BoundHandle && ReboundHandle != FallbackDescHandle);
		AITEST_TRUE("A rebound entity is expected to render its new desc", GetRenderedDesc(Entity) == ReboundHandle);
		AITEST_FALSE("The tag is expected to be removed after the pass", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBoundEntityRebindsOnLateReferenceChangeTest
	, "System.Mass.Characters.VisInit.BoundEntityRebindsOnLateReferenceChange", WorldTestFlags);


struct FVisInitRebindReleasesOldInstanceTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = CreateShownCharacter(MakeISKMDataAsset(), Entity);
		AITEST_TRUE("Setup: the character is expected to show", FirstHandle.IsValid());
		const int32 BaselineInstanceCount = GetLiveInstanceCount();
		AITEST_EQUAL("Setup: the entity is expected to render one instance", BaselineInstanceCount, ExpectedOnce);

		AITEST_TRUE("Setup: the key update is expected to tag the entity", ApplyKeyUpdate(Entity, MakeISKMDataAsset()));
		AITEST_TRUE("The rebinding frame is expected to run", RunRenderFrame());
		const FSkinnedMeshInstanceVisualizationDescHandle SecondHandle = GetBoundDesc(Entity);
		AITEST_TRUE("The entity is expected to rebind in the frame its key changes", SecondHandle.IsValid() && SecondHandle != FirstHandle);
		AITEST_TRUE("The new desc is expected to render the entity in the rebinding frame", HasInstance(SecondHandle, Entity));
		AITEST_EQUAL("The old desc is expected to remove the instance of the entity it stopped rendering", GetDescInstanceCount(FirstHandle), 0);
		AITEST_EQUAL("The live instance count is expected to stay at baseline", GetLiveInstanceCount(), BaselineInstanceCount);
		AITEST_FALSE("The tag is expected to be removed once bound", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRebindReleasesOldInstanceTest
	, "System.Mass.Characters.VisInit.RebindReleasesOldInstance", WorldTestFlags);


struct FVisInitRebindReleasesOldTrackAfterDelayTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = CreateShownCharacter(MakeISKMDataAsset(), Entity);
		AITEST_TRUE("Setup: the character is expected to show", FirstHandle.IsValid());
		const int32 BaselineTrackCount = GetLiveTrackCount();
		AITEST_TRUE("Setup: the entity is expected to get a track", GiveStandInTrack(FirstHandle, Entity));

		AITEST_TRUE("Setup: the key update is expected to tag the entity", ApplyKeyUpdate(Entity, MakeISKMDataAsset()));
		AITEST_TRUE("The frames that build the new desc and rebind are expected to run", RunRenderFrames(MaxFramesToBind));
		AITEST_FALSE("Setup: the old desc is expected to remove the instance", HasInstance(FirstHandle, Entity));
		AITEST_EQUAL("The old desc is expected to keep the track through its release delay", GetTrackId(FirstHandle, Entity), StandInTrackId);

		const float HalfDelaySeconds = TestTrackReleaseDelaySeconds * 0.5f;
		AdvanceWorldTime(HalfDelaySeconds);
		AITEST_TRUE("A frame inside the delay is expected to run", RunRenderFrame());
		AITEST_EQUAL("The track is expected to outlive a frame inside the delay", GetTrackId(FirstHandle, Entity), StandInTrackId);

		AdvanceWorldTime(HalfDelaySeconds + TrackReleaseMarginSeconds);
		AITEST_TRUE("A frame past the delay is expected to run", RunRenderFrame());
		AITEST_EQUAL("The old desc is expected to release the track once the delay passes", GetTrackId(FirstHandle, Entity), INDEX_NONE);
		AITEST_EQUAL("The live track count is expected to return to baseline", GetLiveTrackCount(), BaselineTrackCount);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRebindReleasesOldTrackAfterDelayTest
	, "System.Mass.Characters.VisInit.RebindReleasesOldTrackAfterDelay", WorldTestFlags);


struct FVisInitDestroyedMidRebindReleasesTrackTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const int32 BaselineInstanceCount = GetLiveInstanceCount();
		const int32 BaselineTrackCount = GetLiveTrackCount();
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = CreateShownCharacter(MakeISKMDataAsset(), Entity);
		AITEST_TRUE("Setup: the character is expected to show", FirstHandle.IsValid());
		AITEST_TRUE("Setup: the entity is expected to get a track", GiveStandInTrack(FirstHandle, Entity));

		AITEST_TRUE("Setup: the key update is expected to tag the entity", ApplyKeyUpdate(Entity, MakeISKMDataAsset()));
		AITEST_TRUE("The frames that build the new desc and rebind are expected to run", RunRenderFrames(MaxFramesToBind));
		AITEST_FALSE("Setup: the old desc is expected to remove the instance", HasInstance(FirstHandle, Entity));
		AITEST_EQUAL("Setup: the old desc is expected to keep the track through its release delay", GetTrackId(FirstHandle, Entity), StandInTrackId);

		EntityManager->DestroyEntity(Entity);
		AdvanceWorldTime(TestTrackReleaseDelaySeconds + TrackReleaseMarginSeconds);
		AITEST_TRUE("A frame past the release delay is expected to run", RunRenderFrame());
		AITEST_EQUAL("The live track count is expected to return to baseline", GetLiveTrackCount(), BaselineTrackCount);
		AITEST_EQUAL("The live instance count is expected to return to baseline", GetLiveInstanceCount(), BaselineInstanceCount);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitDestroyedMidRebindReleasesTrackTest
	, "System.Mass.Characters.VisInit.DestroyedMidRebindReleasesTrack", WorldTestFlags);


struct FVisInitUnchangedKeyKeepsInstanceAndTrackTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BoundHandle = CreateShownCharacter(MakeISKMDataAsset(), Entity);
		AITEST_TRUE("Setup: the character is expected to show", BoundHandle.IsValid());
		AITEST_TRUE("Setup: the entity is expected to get a track", GiveStandInTrack(BoundHandle, Entity));

		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(Entity)));
		FlushCommands();
		AITEST_FALSE("An update that leaves the key unchanged is expected to leave the entity untagged", HasVisInitTag(Entity));

		// Pins the outcome of a tagged pass over an unchanged key.
		AITEST_TRUE("Setup: the tag is expected to be added", AddTag<FMassCharacterClientVisInitTag>(Entity));
		AITEST_TRUE("The tagged frame is expected to run", RunRenderFrame());
		AITEST_TRUE("An unchanged key is expected to keep the bound desc", GetBoundDesc(Entity) == BoundHandle);
		AITEST_TRUE("An unchanged key is expected to keep rendering the bound desc", GetRenderedDesc(Entity) == BoundHandle);
		AITEST_TRUE("An unchanged key is expected to keep the instance", HasInstance(BoundHandle, Entity));
		AITEST_EQUAL("An unchanged key is expected to keep one live instance", GetLiveInstanceCount(), ExpectedOnce);

		AdvanceWorldTime(TestTrackReleaseDelaySeconds + TrackReleaseMarginSeconds);
		AITEST_TRUE("A frame past the release delay is expected to run", RunRenderFrame());
		AITEST_EQUAL("An unchanged key is expected to keep the track", GetTrackId(BoundHandle, Entity), StandInTrackId);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitUnchangedKeyKeepsInstanceAndTrackTest
	, "System.Mass.Characters.VisInit.UnchangedKeyKeepsInstanceAndTrack", WorldTestFlags);


struct FVisInitRebindToFirstKeyReclaimsTrackTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const FirstAsset = MakeISKMDataAsset();
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = CreateShownCharacter(FirstAsset, Entity);
		AITEST_TRUE("Setup: the character is expected to show", FirstHandle.IsValid());
		AITEST_TRUE("Setup: the entity is expected to get a track", GiveStandInTrack(FirstHandle, Entity));

		AITEST_TRUE("Setup: the key update is expected to tag the entity", ApplyKeyUpdate(Entity, MakeISKMDataAsset()));
		AITEST_TRUE("Setup: the rebinding frame is expected to run", RunRenderFrame());
		AITEST_TRUE("Setup: the next frame is expected to run", RunRenderFrame());
		const FSkinnedMeshInstanceVisualizationDescHandle SecondHandle = GetBoundDesc(Entity);
		AITEST_TRUE("Setup: the second desc is expected to render the entity", HasInstance(SecondHandle, Entity));
		AITEST_EQUAL("Setup: the first desc is expected to hold the track through its delay", GetTrackId(FirstHandle, Entity), StandInTrackId);

		AITEST_TRUE("The update back to the first key is expected to tag the entity", ApplyKeyUpdate(Entity, FirstAsset));
		AITEST_TRUE("The frame back on the first key is expected to run", RunRenderFrame());
		AITEST_TRUE("The entity is expected to rebind to the first desc", GetBoundDesc(Entity) == FirstHandle);
		AITEST_TRUE("The entity is expected to render the first desc", GetRenderedDesc(Entity) == FirstHandle);
		AITEST_TRUE("A desc with built components is expected to render the entity in the rebinding frame", HasInstance(FirstHandle, Entity));
		AITEST_FALSE("The second desc is expected to remove the entity's instance", HasInstance(SecondHandle, Entity));
		AITEST_EQUAL("The entity is expected to render one instance", GetLiveInstanceCount(), ExpectedOnce);

		AdvanceWorldTime(TestTrackReleaseDelaySeconds + TrackReleaseMarginSeconds);
		AITEST_TRUE("A frame past the release delay is expected to run", RunRenderFrame());
		AITEST_EQUAL("A track reclaimed inside its delay is expected to stay with the entity", GetTrackId(FirstHandle, Entity), StandInTrackId);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRebindToFirstKeyReclaimsTrackTest
	, "System.Mass.Characters.VisInit.RebindToFirstKeyReclaimsTrack", WorldTestFlags);


struct FVisInitUnboundEntityKeyUpdateReplacesFallbackTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.Elements |= EVisInitElements::Rendering;
		Desc.Elements &= ~EVisInitElements::VisInitTag;
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);
		AITEST_TRUE("Setup: the frame is expected to run", RunRenderFrame());
		AITEST_TRUE("Setup: an unbound entity is expected to render the fallback desc", HasInstance(FallbackDescHandle, Entity));

		AITEST_TRUE("A key update is expected to tag the unbound entity", ApplyKeyUpdate(Entity, MakeISKMDataAsset()));
		AITEST_TRUE("The binding frame is expected to run", RunRenderFrame());
		const FSkinnedMeshInstanceVisualizationDescHandle BoundHandle = GetBoundDesc(Entity);
		AITEST_TRUE("The unbound entity is expected to bind", BoundHandle.IsValid() && BoundHandle != FallbackDescHandle);
		AITEST_FALSE("The fallback desc is expected to remove the entity's instance", HasInstance(FallbackDescHandle, Entity));

		AITEST_TRUE("The next frame is expected to run", RunRenderFrame());
		AITEST_TRUE("The bound desc is expected to render the entity", HasInstance(BoundHandle, Entity));
		AITEST_EQUAL("The entity is expected to render one instance", GetLiveInstanceCount(), ExpectedOnce);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitUnboundEntityKeyUpdateReplacesFallbackTest
	, "System.Mass.Characters.VisInit.UnboundEntityKeyUpdateReplacesFallback", WorldTestFlags);


struct FVisInitClearedKeyKeepsBoundVisualizationTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BoundHandle = CreateShownCharacter(MakeISKMDataAsset(), Entity);
		AITEST_TRUE("Setup: the character is expected to show", BoundHandle.IsValid());
		AITEST_TRUE("Setup: the entity is expected to get a track", GiveStandInTrack(BoundHandle, Entity));

		AITEST_TRUE("A cleared key is expected to tag the bound entity", ApplyKeyUpdate(Entity, nullptr));
		AITEST_TRUE("The tagged frame is expected to run", RunRenderFrame());
		AITEST_TRUE("A cleared key is expected to keep the bound desc", GetBoundDesc(Entity) == BoundHandle);
		AITEST_TRUE("A cleared key is expected to keep rendering the bound desc", GetRenderedDesc(Entity) == BoundHandle);
		AITEST_TRUE("A cleared key is expected to keep the instance", HasInstance(BoundHandle, Entity));
		AITEST_FALSE("The tag is expected to be removed after the pass", HasVisInitTag(Entity));

		AdvanceWorldTime(TestTrackReleaseDelaySeconds + TrackReleaseMarginSeconds);
		AITEST_TRUE("A frame past the release delay is expected to run", RunRenderFrame());
		AITEST_EQUAL("A cleared key is expected to keep the track", GetTrackId(BoundHandle, Entity), StandInTrackId);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitClearedKeyKeepsBoundVisualizationTest
	, "System.Mass.Characters.VisInit.ClearedKeyKeepsBoundVisualization", WorldTestFlags);


struct FVisInitRequestTagsUnboundEntityTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.Elements &= ~EVisInitElements::VisInitTag;
		Desc.VisualizationKey = MakeISKMDataAsset();
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);

		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(Entity)));
		AITEST_FALSE("The tag is expected to wait for the next command flush", HasVisInitTag(Entity));
		FlushCommands();

		AITEST_TRUE("An unbound entity is expected to be tagged", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRequestTagsUnboundEntityTest, "System.Mass.Characters.VisInit.RequestTagsUnboundEntity", WorldTestFlags);


struct FVisInitRequestSkipsEntityBoundToCurrentKeyTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle Entity = CreateClientCharacter(MakeISKMDataAsset());
		AITEST_TRUE("Setup: the entity is expected to bind", BindVisualization(Entity));

		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(Entity)));

		AITEST_FALSE("An entity bound to its current key is expected to defer nothing", HasPendingCommands());
		AITEST_FALSE("An entity bound to its current key is expected to stay untagged", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRequestSkipsEntityBoundToCurrentKeyTest
	, "System.Mass.Characters.VisInit.RequestSkipsEntityBoundToCurrentKey", WorldTestFlags);


struct FVisInitRequestRetagsEntityWhoseKeyChangedTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle ChangedEntity = CreateClientCharacter(MakeISKMDataAsset());
		const FMassEntityHandle ClearedEntity = CreateClientCharacter(MakeISKMDataAsset());
		AITEST_TRUE("The processor is expected to run", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle ChangedHandle = GetBoundDesc(ChangedEntity);
		const FSkinnedMeshInstanceVisualizationDescHandle ClearedHandle = GetBoundDesc(ClearedEntity);
		AITEST_TRUE("Setup: the first entity is expected to bind", ChangedHandle.IsValid());
		AITEST_TRUE("Setup: the second entity is expected to bind", ClearedHandle.IsValid());

		AITEST_TRUE("Setup: the key is expected to be set", SetVisualizationKey(ChangedEntity, MakeISKMDataAsset()));
		AITEST_TRUE("Setup: the key is expected to be set", SetVisualizationKey(ClearedEntity, nullptr));
		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(ChangedEntity)));
		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(ClearedEntity)));
		FlushCommands();

		AITEST_TRUE("A bound entity whose key changed is expected to be tagged", HasVisInitTag(ChangedEntity));
		AITEST_TRUE("A bound entity whose key was cleared is expected to be tagged", HasVisInitTag(ClearedEntity));

		AITEST_TRUE("The processor is expected to run", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle ReboundHandle = GetBoundDesc(ChangedEntity);
		AITEST_TRUE("A retagged entity whose key changed is expected to rebind"
			, ReboundHandle.IsValid() && ReboundHandle != ChangedHandle);
		AITEST_TRUE("A retagged entity whose key was cleared is expected to keep its original desc"
			, GetBoundDesc(ClearedEntity) == ClearedHandle);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRequestRetagsEntityWhoseKeyChangedTest
	, "System.Mass.Characters.VisInit.RequestRetagsEntityWhoseKeyChanged", WorldTestFlags);


struct FVisInitRequestIgnoresEntityMissingBindingRequirementsTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeISKMDataAsset();
		const EVisInitElements UntaggedClient = EVisInitElements::ClientVisInit & ~EVisInitElements::VisInitTag;

		FVisInitEntityDesc MissingParametersDesc;
		MissingParametersDesc.Elements = UntaggedClient & ~EVisInitElements::VisualizationParameters;
		MissingParametersDesc.VisualizationKey = DataAsset;

		FVisInitEntityDesc MissingRepresentationDesc;
		MissingRepresentationDesc.Elements = UntaggedClient & ~EVisInitElements::Representation;
		MissingRepresentationDesc.VisualizationKey = DataAsset;

		FVisInitEntityDesc MissingVisualizationDesc;
		MissingVisualizationDesc.Elements = UntaggedClient & ~EVisInitElements::Visualization;

		const FMassEntityHandle Entities[] =
		{
			CreateVisInitEntity(MissingParametersDesc),
			CreateVisInitEntity(MissingRepresentationDesc),
			CreateVisInitEntity(MissingVisualizationDesc)
		};

		for (const FMassEntityHandle Entity : Entities)
		{
			AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(Entity)));
			AITEST_FALSE("An entity the processor cannot bind is expected to defer nothing", HasPendingCommands());
			AITEST_FALSE("An entity the processor cannot bind is expected to stay untagged", HasVisInitTag(Entity));
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRequestIgnoresEntityMissingBindingRequirementsTest
	, "System.Mass.Characters.VisInit.RequestIgnoresEntityMissingBindingRequirements", WorldTestFlags);


struct FVisInitRequestIgnoresAlreadyTaggedEntityTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle Entity = CreateClientCharacter(MakeISKMDataAsset());

		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(Entity)));

		AITEST_FALSE("An entity already tagged is expected to defer nothing", HasPendingCommands());
		AITEST_TRUE("An entity already tagged is expected to keep its tag", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRequestIgnoresAlreadyTaggedEntityTest
	, "System.Mass.Characters.VisInit.RequestIgnoresAlreadyTaggedEntity", WorldTestFlags);


struct FVisInitRequestIgnoresNullProxyTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		UMassNetGenericProxy* const NullProxy = nullptr;
		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(NullProxy));
		AITEST_FALSE("A null proxy is expected to defer nothing", HasPendingCommands());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRequestIgnoresNullProxyTest, "System.Mass.Characters.VisInit.RequestIgnoresNullProxy", WorldTestFlags);


struct FVisInitRequestIgnoresProxyWithoutEntityTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(FMassEntityHandle())));
		AITEST_FALSE("A proxy without a client entity is expected to defer nothing", HasPendingCommands());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRequestIgnoresProxyWithoutEntityTest
	, "System.Mass.Characters.VisInit.RequestIgnoresProxyWithoutEntity", WorldTestFlags);


struct FVisInitRequestIgnoresDestroyedEntityTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.Elements &= ~EVisInitElements::VisInitTag;
		Desc.VisualizationKey = MakeISKMDataAsset();
		const FMassEntityHandle DestroyedEntity = CreateVisInitEntity(Desc);
		EntityManager->DestroyEntity(DestroyedEntity);

		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(DestroyedEntity)));

		AITEST_FALSE("A proxy whose entity was destroyed is expected to defer nothing", HasPendingCommands());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRequestIgnoresDestroyedEntityTest
	, "System.Mass.Characters.VisInit.RequestIgnoresDestroyedEntity", WorldTestFlags);


struct FVisInitAttachmentSetHasItsOwnDescTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const int32 BaseEntryCount = 2;
		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset(BaseEntryCount);
		FMassCharacterISKMAttachmentEntry Attachment = MakeAttachmentEntry();
		Attachment.BaseParentEntryIndex = BaseEntryCount - 1;
		const FMassCharacterAttachmentSetId SetId = RegisterSet(Attachment);
		AITEST_TRUE("Setup: the set is expected to register", SetId.IsValid());

		FVisInitEntityDesc AttachedDesc;
		AttachedDesc.VisualizationKey = DataAsset;
		AttachedDesc.AttachmentSetId = SetId;
		const FMassEntityHandle BodyEntity = CreateClientCharacter(DataAsset);
		const FMassEntityHandle AttachedEntity = CreateVisInitEntity(AttachedDesc);
		AITEST_TRUE("The processor is expected to run", RunVisInit());

		AITEST_TRUE("Setup: the body entity is expected to bind", GetBoundDesc(BodyEntity).IsValid());
		AITEST_TRUE("An entity with a set is expected to bind the same body desc", GetBoundDesc(AttachedEntity) == GetBoundDesc(BodyEntity));
		AITEST_FALSE("An entity without a set is expected to have no attachment desc", GetAttachmentDesc(BodyEntity).IsValid());

		FSkinnedMeshInstanceVisualizationDesc AttachedMeshes;
		AITEST_TRUE("An entity with a set is expected to bind its attachment desc", CopyDesc(GetAttachmentDesc(AttachedEntity), AttachedMeshes));
		AITEST_EQUAL("The attachment desc is expected to hold the set entry only", AttachedMeshes.Meshes.Num(), ExpectedOnce);
		const FMassSkinnedMeshInstanceVisualizationMeshDesc& AttachedMesh = AttachedMeshes.Meshes[0];
		AITEST_TRUE("The set entry is expected to keep its asset", AttachedMesh.Asset == Attachment.Mesh.SkinnedAsset);
		AITEST_EQUAL("The set entry is expected to name no parent inside its desc"
			, AttachedMesh.AttachParentMeshIndex, static_cast<int32>(INDEX_NONE));
		AITEST_TRUE("The set entry is expected to keep its socket", AttachedMesh.AttachSocketName == Attachment.Mesh.AttachSocketName);
		AITEST_TRUE("The attached entity is expected to count as bound to its key and set", IsBoundToCurrentVisualization(AttachedEntity));

		AITEST_TRUE("The reference update is expected to broadcast", BroadcastObjectRefsApplied(MakeClientProxy(AttachedEntity)));
		AITEST_FALSE("An entity bound to its key and set is expected to defer nothing on a reference update", HasPendingCommands());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitAttachmentSetHasItsOwnDescTest
	, "System.Mass.Characters.VisInit.AttachmentSetHasItsOwnDesc", WorldTestFlags);


struct FVisInitAttachmentParentIsBaseRelativeTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const int32 SingleEntryCount = 1;
		const int32 ThreeEntryCount = 3;
		const int32 AttachedMeshIndex = 0;
		const FMassCharacterAttachmentSetId SetId = RegisterTestSet();

		FVisInitEntityDesc SingleDesc;
		SingleDesc.Elements |= EVisInitElements::Rendering;
		SingleDesc.VisualizationKey = MakeBodyDataAsset(SingleEntryCount);
		SingleDesc.AttachmentSetId = SetId;
		FVisInitEntityDesc ThreeDesc = SingleDesc;
		ThreeDesc.VisualizationKey = MakeBodyDataAsset(ThreeEntryCount);
		const FMassEntityHandle SingleEntity = CreateVisInitEntity(SingleDesc);
		const FMassEntityHandle ThreeEntity = CreateVisInitEntity(ThreeDesc);
		AITEST_TRUE("The frames that bind and place the instances are expected to run", RunRenderFrames(MaxFramesToBind));

		const FSkinnedMeshInstanceVisualizationDescHandle SingleHandle = GetBoundDesc(SingleEntity);
		const FSkinnedMeshInstanceVisualizationDescHandle ThreeHandle = GetBoundDesc(ThreeEntity);
		const FSkinnedMeshInstanceVisualizationDescHandle AttachmentHandle = GetAttachmentDesc(SingleEntity);
		AITEST_TRUE("Setup: the two bodies are expected to bind their own descs"
			, SingleHandle.IsValid() && ThreeHandle.IsValid() && SingleHandle != ThreeHandle);
		AITEST_TRUE("Bodies sharing a set are expected to share its desc"
			, AttachmentHandle.IsValid() && GetAttachmentDesc(ThreeEntity) == AttachmentHandle);

		const FPrimitiveComponentId SingleBodyId = GetDescMeshComponentId(SingleHandle);
		const FPrimitiveComponentId ThreeBodyId = GetDescMeshComponentId(ThreeHandle);
		AITEST_TRUE("Setup: the two bodies are expected to render in different components", SingleBodyId.IsValid() && SingleBodyId != ThreeBodyId);
		const int32 SingleSocketIndex = GetAttachmentSocketIndex(AttachmentHandle, AttachedMeshIndex, SingleEntity);
		const int32 ThreeSocketIndex = GetAttachmentSocketIndex(AttachmentHandle, AttachedMeshIndex, ThreeEntity);
		AITEST_TRUE("The single entry entity's attached instance is expected to be attached", SingleSocketIndex != INDEX_NONE);
		AITEST_TRUE("The three entry entity's attached instance is expected to be attached", ThreeSocketIndex != INDEX_NONE);
		AITEST_TRUE("The two attached instances are expected to follow their own bodies, so hold different sockets"
			, SingleSocketIndex != ThreeSocketIndex);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitAttachmentParentIsBaseRelativeTest
	, "System.Mass.Characters.VisInit.AttachmentParentIsBaseRelative", WorldTestFlags);


struct FVisInitInnerAttachmentParentIsBaseRelativeTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const int32 InnerParentEntryIndex = 1;
		const int32 TwoEntryCount = 2;
		const int32 AttachedMeshIndex = 0;
		// The same mesh in both sets, so only the base parent entry differs.
		FMassCharacterISKMAttachmentEntry Attachment = MakeAttachmentEntry();
		const FMassCharacterISKMAttachmentEntry BodyEntryAttachment = Attachment;
		Attachment.BaseParentEntryIndex = InnerParentEntryIndex;
		const FMassCharacterAttachmentSetId InnerSetId = RegisterSet(Attachment);
		const FMassCharacterAttachmentSetId BodySetId = RegisterSet(BodyEntryAttachment);
		AITEST_TRUE("Setup: the sets are expected to register", InnerSetId.IsValid() && BodySetId.IsValid());

		// Both entities share one body, so different sockets mean different parent meshes.
		FVisInitEntityDesc InnerDesc;
		InnerDesc.Elements |= EVisInitElements::Rendering;
		InnerDesc.VisualizationKey = MakeBodyDataAsset(TwoEntryCount);
		InnerDesc.AttachmentSetId = InnerSetId;
		FVisInitEntityDesc BodyDesc = InnerDesc;
		BodyDesc.AttachmentSetId = BodySetId;
		const FMassEntityHandle InnerEntity = CreateVisInitEntity(InnerDesc);
		const FMassEntityHandle BodyEntity = CreateVisInitEntity(BodyDesc);
		AITEST_TRUE("The frames that bind and place the instances are expected to run", RunRenderFrames(MaxFramesToBind));

		const FSkinnedMeshInstanceVisualizationDescHandle InnerAttachment = GetAttachmentDesc(InnerEntity);
		const FSkinnedMeshInstanceVisualizationDescHandle BodyAttachment = GetAttachmentDesc(BodyEntity);
		AITEST_TRUE("Setup: both entities are expected to bind the same body", GetBoundDesc(InnerEntity) == GetBoundDesc(BodyEntity));
		AITEST_TRUE("Setup: both sets are expected to bind", InnerAttachment.IsValid() && BodyAttachment.IsValid());
		AITEST_TRUE("Setup: the sets are expected to differ", InnerSetId != BodySetId);
		AITEST_TRUE("Equal meshes in different sets are expected to share one component"
			, FindDescMeshSharedData(InnerAttachment, AttachedMeshIndex) == FindDescMeshSharedData(BodyAttachment, AttachedMeshIndex));

		const int32 InnerSocketIndex = GetAttachmentSocketIndex(InnerAttachment, AttachedMeshIndex, InnerEntity);
		const int32 BodySocketIndex = GetAttachmentSocketIndex(BodyAttachment, AttachedMeshIndex, BodyEntity);
		AITEST_TRUE("The inner entry attachment is expected to be attached", InnerSocketIndex != INDEX_NONE);
		AITEST_TRUE("The body entry attachment is expected to be attached", BodySocketIndex != INDEX_NONE);
		AITEST_TRUE("The two attached instances are expected to follow different base entries, so hold different sockets"
			, InnerSocketIndex != BodySocketIndex);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitInnerAttachmentParentIsBaseRelativeTest
	, "System.Mass.Characters.VisInit.InnerAttachmentParentIsBaseRelative", WorldTestFlags);


struct FVisInitInvalidAttachmentFallsBackToBodyTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		GetTestRunner().AddExpectedErrorPlain(TEXT("BaseParentEntryIndex 3 is out of range"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		GetTestRunner().AddExpectedErrorPlain(TEXT("socket or bone 'MissingBone' not found"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		GetTestRunner().AddExpectedErrorPlain(TEXT("child bone 'MissingBone' not found"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);

		const int32 OutOfRangeParentIndex = 3;

		FMassCharacterISKMAttachmentEntry OutOfRangeParent = MakeAttachmentEntry();
		OutOfRangeParent.BaseParentEntryIndex = OutOfRangeParentIndex;
		FMassCharacterISKMAttachmentEntry MissingSocket = MakeAttachmentEntry();
		MissingSocket.Mesh.AttachSocketName = MissingBoneName;
		FMassCharacterISKMAttachmentEntry MissingChildBone = MakeAttachmentEntry();
		MissingChildBone.Mesh.AttachChildBoneName = MissingBoneName;
		const FMassCharacterISKMAttachmentEntry InvalidEntries[] = { OutOfRangeParent, MissingSocket, MissingChildBone };

		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset();
		const FMassEntityHandle BodyEntity = CreateGameBoundCharacter(DataAsset, FMassCharacterAttachmentSetId());

		// A child bone the attached mesh has is accepted, so only the missing one falls back.
		FMassCharacterISKMAttachmentEntry FoundChildBone = MakeAttachmentEntry();
		FoundChildBone.Mesh.SkinnedAsset = MakeTransientMeshWithBone(AttachBoneName);
		FoundChildBone.Mesh.AttachChildBoneName = AttachBoneName;
		const FMassEntityHandle FoundChildBoneEntity = CreateGameBoundCharacter(DataAsset, RegisterSet(FoundChildBone));
		TArray<FMassEntityHandle> FallbackEntities;
		for (const FMassCharacterISKMAttachmentEntry& Entry : InvalidEntries)
		{
			const FMassCharacterAttachmentSetId SetId = RegisterSet(Entry);
			AITEST_TRUE("Setup: every set is expected to register", SetId.IsValid());
			// Two entities share each pair, so a pair reports once whoever builds it.
			FallbackEntities.Add(CreateGameBoundCharacter(DataAsset, SetId));
			FallbackEntities.Add(CreateGameBoundCharacter(DataAsset, SetId));
		}

		AITEST_TRUE("The game binding pass is expected to run", RunGameBind());
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = GetBoundDesc(BodyEntity);
		AITEST_TRUE("Setup: the body entity is expected to bind", BodyHandle.IsValid());
		AITEST_TRUE("A child bone found on the attached mesh is expected to bind the attachment desc"
			, LastGameBindWas(FoundChildBoneEntity, UE::MassCharacters::EBindResult::Bound) && GetAttachmentDesc(FoundChildBoneEntity).IsValid());

		// The second pass reads every invalid pair from the cache.
		constexpr int32 BindPasses = 2;
		for (int32 Pass = 0; Pass < BindPasses; ++Pass)
		{
			if (Pass > 0)
			{
				AITEST_TRUE("The game binding pass is expected to run", RunGameBind());
			}
			for (const FMassEntityHandle Entity : FallbackEntities)
			{
				AITEST_TRUE("An invalid pair is expected to report a fallback to the body"
					, LastGameBindWas(Entity, UE::MassCharacters::EBindResult::FellBackToBody));
				AITEST_TRUE("An invalid pair is expected to bind the body desc", GetBoundDesc(Entity) == BodyHandle);
				AITEST_TRUE("An invalid pair is expected to render the body desc", GetRenderedDesc(Entity) == BodyHandle);
				AITEST_FALSE("An invalid pair is expected to bind no attachment desc", GetAttachmentDesc(Entity).IsValid());
				AITEST_TRUE("An entity on the body fallback is expected to count as bound to its key and set", IsBoundToCurrentVisualization(Entity));
			}
		}
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitInvalidAttachmentFallsBackToBodyTest
	, "System.Mass.Characters.VisInit.InvalidAttachmentFallsBackToBody", WorldTestFlags);


struct FVisInitRegisterRejectsUnusableEntryTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		constexpr int32 ExpectedTwice = 2;
		GetTestRunner().AddExpectedErrorPlain(TEXT("RegisterAttachmentSet: attachment entry 0 has no skinned asset")
			, EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		GetTestRunner().AddExpectedErrorPlain(TEXT("must leave AttachParentMeshIndex unset"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		GetTestRunner().AddExpectedErrorPlain(TEXT("has no AttachSocketName"), EAutomationExpectedErrorFlags::Contains, ExpectedTwice);

		FMassCharacterISKMAttachmentEntry NullAsset = MakeAttachmentEntry();
		NullAsset.Mesh.SkinnedAsset = nullptr;
		FMassCharacterISKMAttachmentEntry InnerParentSet = MakeAttachmentEntry();
		InnerParentSet.Mesh.AttachParentMeshIndex = BodyEntryIndex;
		FMassCharacterISKMAttachmentEntry NoSocket = MakeAttachmentEntry();
		NoSocket.Mesh.AttachSocketName = NAME_None;
		GetTestRunner().AddExpectedErrorPlain(TEXT("has a negative BaseParentEntryIndex"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		FMassCharacterISKMAttachmentEntry NegativeParent = MakeAttachmentEntry();
		NegativeParent.BaseParentEntryIndex = INDEX_NONE;

		AITEST_FALSE("An entry with no asset is expected to register no set", RegisterSet(NullAsset).IsValid());
		AITEST_FALSE("An entry with an inner parent index is expected to register no set", RegisterSet(InnerParentSet).IsValid());
		AITEST_FALSE("An entry with no socket is expected to register no set", RegisterSet(NoSocket).IsValid());
		AITEST_FALSE("An entry with a negative base parent index is expected to register no set", RegisterSet(NegativeParent).IsValid());

		const FMassCharacterISKMAttachmentEntry MixedEntries[] = { MakeAttachmentEntry(), NoSocket };
		AITEST_FALSE("A set with one unusable entry is expected to register no set"
			, CharacterSubsystem->RegisterAttachmentSet(MixedEntries).IsValid());

		GetTestRunner().AddExpectedErrorPlain(TEXT("are the same mesh"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		const FMassCharacterISKMAttachmentEntry FirstHand = MakeAttachmentEntry();
		FMassCharacterISKMAttachmentEntry SecondHand = FirstHand;
		SecondHand.BaseParentEntryIndex = BodyEntryIndex + 1;
		const FMassCharacterISKMAttachmentEntry DuplicateMeshEntries[] = { FirstHand, SecondHand };
		AITEST_FALSE("A set with the same mesh twice is expected to register no set"
			, CharacterSubsystem->RegisterAttachmentSet(DuplicateMeshEntries).IsValid());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRegisterRejectsUnusableEntryTest
	, "System.Mass.Characters.VisInit.RegisterRejectsUnusableEntry", WorldTestFlags);


struct FVisInitRegisterAttachmentSetDedupesTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const FMassCharacterISKMAttachmentEntry Entry = MakeAttachmentEntry();
		FMassCharacterISKMAttachmentEntry MovedEntry = Entry;
		const FVector OffsetCm(10.0, 0.0, 0.0);
		MovedEntry.Mesh.LocalTransform = FTransform(OffsetCm);
		FMassCharacterISKMAttachmentEntry OtherParentEntry = Entry;
		OtherParentEntry.BaseParentEntryIndex = BodyEntryIndex + 1;

		const FMassCharacterAttachmentSetId SetId = RegisterSet(Entry);
		const FMassCharacterAttachmentSetId RepeatedSetId = RegisterSet(Entry);
		const FMassCharacterAttachmentSetId MovedSetId = RegisterSet(MovedEntry);
		const FMassCharacterAttachmentSetId OtherParentSetId = RegisterSet(OtherParentEntry);
		AITEST_TRUE("A set is expected to register", SetId.IsValid());
		AITEST_TRUE("Identical entries are expected to share an id", RepeatedSetId == SetId);
		AITEST_TRUE("A different local transform is expected to register a new set", MovedSetId.IsValid() && MovedSetId != SetId);
		AITEST_TRUE("A different base parent is expected to register a new set"
			, OtherParentSetId.IsValid() && OtherParentSetId != SetId && OtherParentSetId != MovedSetId);
		AITEST_FALSE("No entries are expected to register no set", CharacterSubsystem->RegisterAttachmentSet({}).IsValid());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRegisterAttachmentSetDedupesTest
	, "System.Mass.Characters.VisInit.RegisterAttachmentSetDedupes", WorldTestFlags);


struct FVisInitRegisteredAttachmentSetKeepsMeshesAliveTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		TWeakObjectPtr<USkeletalMesh> RegisteredMesh;
		TWeakObjectPtr<USkeletalMesh> UnregisteredMesh;
		{
			FMassCharacterISKMAttachmentEntry CollectableEntry;
			USkeletalMesh* const CollectableMesh = NewObject<USkeletalMesh>(GetTransientPackage());
			CollectableEntry.Mesh.SkinnedAsset = CollectableMesh;
			CollectableEntry.Mesh.AttachSocketName = AttachBoneName;
			RegisteredMesh = CollectableMesh;
			UnregisteredMesh = NewObject<USkeletalMesh>(GetTransientPackage());
			AITEST_TRUE("Setup: a set holding an unrooted mesh is expected to register", RegisterSet(CollectableEntry).IsValid());
		}

		const bool bPerformFullPurge = true;
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, bPerformFullPurge);

		AITEST_FALSE("Setup: an unreferenced mesh is expected to be collected", UnregisteredMesh.IsValid());
		AITEST_TRUE("A mesh held only by a registered set is expected to survive garbage collection", RegisteredMesh.IsValid());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRegisteredAttachmentSetKeepsMeshesAliveTest
	, "System.Mass.Characters.VisInit.RegisteredAttachmentSetKeepsMeshesAlive", WorldTestFlags);


struct FVisInitDescCachedPerKeyAndPerSetTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset();
		const UMassCharacterISKMDataAsset* const SecondDataAsset = MakeBodyDataAsset();
		const FMassCharacterAttachmentSetId SetA = RegisterTestSet();
		const FMassCharacterAttachmentSetId SetB = RegisterTestSet();
		AITEST_TRUE("Setup: the two sets are expected to differ", SetA != SetB);

		const FMassEntityHandle NoSetEntity = CreateGameBoundCharacter(DataAsset, FMassCharacterAttachmentSetId());
		const FMassEntityHandle SetAEntity = CreateGameBoundCharacter(DataAsset, SetA);
		const FMassEntityHandle SetBEntity = CreateGameBoundCharacter(DataAsset, SetB);
		const FMassEntityHandle SecondBodyEntity = CreateGameBoundCharacter(SecondDataAsset, SetA);
		const FMassEntityHandle Entities[] = { NoSetEntity, SetAEntity, SetBEntity, SecondBodyEntity };
		AITEST_TRUE("The game binding pass is expected to run", RunGameBind());

		for (const FMassEntityHandle Entity : Entities)
		{
			AITEST_TRUE("An unbound entity is expected to bind on the first pass", LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Bound));
		}
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = GetBoundDesc(NoSetEntity);
		AITEST_TRUE("Entities with the same key are expected to share a body desc whatever their set"
			, BodyHandle.IsValid() && GetBoundDesc(SetAEntity) == BodyHandle && GetBoundDesc(SetBEntity) == BodyHandle);
		AITEST_TRUE("Another key is expected to have its own body desc"
			, GetBoundDesc(SecondBodyEntity).IsValid() && GetBoundDesc(SecondBodyEntity) != BodyHandle);
		const FSkinnedMeshInstanceVisualizationDescHandle SetAHandle = GetAttachmentDesc(SetAEntity);
		AITEST_TRUE("Each set is expected to have its own desc"
			, SetAHandle.IsValid() && GetAttachmentDesc(SetBEntity).IsValid() && GetAttachmentDesc(SetBEntity) != SetAHandle);
		AITEST_TRUE("Bodies sharing a set are expected to share its desc", GetAttachmentDesc(SecondBodyEntity) == SetAHandle);

		AITEST_TRUE("The repeat pass is expected to run", RunGameBind());
		for (const FMassEntityHandle Entity : Entities)
		{
			AITEST_TRUE("A repeat pass is expected to find each entity bound"
				, LastGameBindWas(Entity, UE::MassCharacters::EBindResult::AlreadyBound));
			AITEST_TRUE("A bound entity is expected to count as bound to its key and set", IsBoundToCurrentVisualization(Entity));
		}

		AITEST_TRUE("Setup: the set is expected to be written", SetAttachmentSet(NoSetEntity, SetB));
		AITEST_FALSE("A changed set is expected to leave the entity bound to a stale set", IsBoundToCurrentVisualization(NoSetEntity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitDescCachedPerKeyAndPerSetTest
	, "System.Mass.Characters.VisInit.DescCachedPerKeyAndPerSet", WorldTestFlags);


struct FVisInitBindIsImmediateTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const FMassEntityHandle Entity = CreateGameBoundCharacter(MakeBodyDataAsset(), RegisterTestSet());

		AITEST_TRUE("The game binding pass is expected to run", RunGameBind());

		FBindTestRecord Record;
		AITEST_TRUE("The game binding pass is expected to visit the entity", GetLastGameBind(Entity, Record));
		AITEST_TRUE("An unbound entity is expected to bind", Record.Result == UE::MassCharacters::EBindResult::Bound);
		AITEST_TRUE("The bound desc is expected to be readable inside the same Execute"
			, Record.HandleAfterBind.IsValid() && Record.HandleAfterBind == GetBoundDesc(Entity));
		AITEST_TRUE("The representation is expected to render the bound desc", GetRenderedDesc(Entity) == Record.HandleAfterBind);
		AITEST_FALSE("A game bind is expected to add no tag", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBindIsImmediateTest, "System.Mass.Characters.VisInit.BindIsImmediate", WorldTestFlags);


/** A set whose desc cannot be built yet leaves the entity as it was, and binds once the desc is built. */
struct FVisInitUnbuiltSetDescIsPendingTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = CreateShownCharacter(MakeBodyDataAsset(), Entity);
		AITEST_TRUE("Setup: the character is expected to show", BodyHandle.IsValid());
		AITEST_TRUE("Setup: the set is expected to be written", SetAttachmentSet(Entity, RegisterTestSet()));
		{
			const bool bConstructOnRegistration = false;
			const FScopedCVar<bool> NoConstruction(TEXT("mass.representation.ISKM.ConstructComponentsOnRegistration"), bConstructOnRegistration);
			AITEST_TRUE("The game binding pass is expected to run", RunGameBind());
		}
		AITEST_TRUE("An unbuilt set desc is expected to report a pending attachment"
			, LastGameBindWas(Entity, UE::MassCharacters::EBindResult::AttachmentPending));
		AITEST_TRUE("The entity is expected to keep its body desc", GetBoundDesc(Entity) == BodyHandle && GetRenderedDesc(Entity) == BodyHandle);
		AITEST_FALSE("The entity is expected to bind no attachment desc yet", GetAttachmentDesc(Entity).IsValid());
		AITEST_FALSE("A pending entity is expected to count as unbound, so it binds again", IsBoundToCurrentVisualization(Entity));

		AITEST_TRUE("The frame that builds the desc and binds again is expected to run", RunRenderFrame(EFrameBinding::GameThenVisInit));
		AITEST_TRUE("The built set is expected to bind", LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Bound));
		const FSkinnedMeshInstanceVisualizationDescHandle AttachmentHandle = GetAttachmentDesc(Entity);
		const int32 AttachedMeshIndex = 0;
		AITEST_TRUE("The attached mesh is expected to render in that frame", HasInstance(AttachmentHandle, Entity, AttachedMeshIndex));
		AITEST_TRUE("The attached mesh is expected to attach in that frame"
			, GetAttachmentSocketIndex(AttachmentHandle, AttachedMeshIndex, Entity) != INDEX_NONE);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitUnbuiltSetDescIsPendingTest, "System.Mass.Characters.VisInit.UnbuiltSetDescIsPending", WorldTestFlags);


/** A bound entity whose set desc cannot be rebuilt right after a component clear is tagged, so VisInit binds it once it can. */
struct FVisInitClearedPendingSetIsRetriedTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.Elements |= EVisInitElements::Rendering;
		Desc.VisualizationKey = MakeBodyDataAsset();
		Desc.AttachmentSetId = RegisterTestSet();
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);
		AITEST_TRUE("Setup: the frames that bind and place the instances are expected to run", RunRenderFrames(MaxFramesToBind));
		AITEST_TRUE("Setup: the set is expected to bind", GetAttachmentDesc(Entity).IsValid());
		AITEST_FALSE("Setup: the bound entity is expected to carry no tag", HasVisInitTag(Entity));

		UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		AITEST_NOT_NULL("Setup: the visualization component is expected to exist", VisualizationComponent);
		VisualizationComponent->ClearAllVisualInstances();
		{
			const bool bConstructOnRegistration = false;
			const FScopedCVar<bool> NoConstruction(TEXT("mass.representation.ISKM.ConstructComponentsOnRegistration"), bConstructOnRegistration);
			AITEST_TRUE("The rebind sweep is expected to run", RunVisInit());
		}
		FlushCommands();
		AITEST_TRUE("A pending rebind is expected to tag the entity", HasVisInitTag(Entity));
		AITEST_TRUE("A pending rebind is expected to render the body meanwhile"
			, GetBoundDesc(Entity).IsValid() && GetRenderedDesc(Entity) == GetBoundDesc(Entity));

		AITEST_TRUE("The frame that builds the descs and binds is expected to run", RunRenderFrame());
		const FSkinnedMeshInstanceVisualizationDescHandle AttachmentHandle = GetAttachmentDesc(Entity);
		const int32 AttachedMeshIndex = 0;
		AITEST_TRUE("The entity is expected to bind its body again", GetBoundDesc(Entity).IsValid());
		AITEST_TRUE("The entity is expected to render its attachment again", HasInstance(AttachmentHandle, Entity, AttachedMeshIndex));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitClearedPendingSetIsRetriedTest, "System.Mass.Characters.VisInit.ClearedPendingSetIsRetried", WorldTestFlags);


/** After a component clear, a key whose data asset cannot build a body rebinds the last body, so the entity keeps a valid desc. */
struct FVisInitClearedBrokenKeyKeepsLastBodyTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		GetTestRunner().AddExpectedErrorPlain(TEXT("Null SkinnedAsset at Meshes[0]"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);

		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset();
		FMassEntityHandle Entity;
		AITEST_TRUE("Setup: the character is expected to show", CreateShownCharacter(DataAsset, Entity).IsValid());
		const FMassCharacterISKMMeshEntry BrokenEntry;
		AITEST_TRUE("Setup: the key is expected to change to an asset that cannot build"
			, SetVisualizationKey(Entity, MakeISKMDataAsset(MakeArrayView(&BrokenEntry, ExpectedOnce))));

		UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		AITEST_NOT_NULL("Setup: the visualization component is expected to exist", VisualizationComponent);
		VisualizationComponent->ClearAllVisualInstances();
		AITEST_TRUE("The rebind sweep is expected to run", RunVisInit());

		const FSkinnedMeshInstanceVisualizationDescHandle ReboundHandle = GetBoundDesc(Entity);
		AITEST_TRUE("The entity is expected to rebind a body", ReboundHandle.IsValid() && GetRenderedDesc(Entity) == ReboundHandle);
		const FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		AITEST_NOT_NULL("The entity is expected to keep its visualization fragment", Visualization);
		AITEST_TRUE("The rebind is expected to use the last bound data asset", Visualization->BoundKey == DataAsset);

		AITEST_TRUE("The next frame is expected to run", RunRenderFrame());
		AITEST_TRUE("The entity is expected to render an instance of the last body", HasInstance(ReboundHandle, Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitClearedBrokenKeyKeepsLastBodyTest
	, "System.Mass.Characters.VisInit.ClearedBrokenKeyKeepsLastBody", WorldTestFlags);


/** A set change binds while the replicated key is null, keeping the last body. */
struct FVisInitSetChangeBindsWithNullKeyTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = CreateShownCharacter(MakeBodyDataAsset(), Entity);
		AITEST_TRUE("Setup: the character is expected to show", BodyHandle.IsValid());
		AITEST_TRUE("Setup: the key is expected to clear", SetVisualizationKey(Entity, nullptr));
		AITEST_TRUE("Setup: the set is expected to be written", SetAttachmentSet(Entity, RegisterTestSet()));

		AITEST_TRUE("The game binding pass is expected to run", RunGameBind());
		AITEST_TRUE("A set change with a null key is expected to bind", LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Bound));
		AITEST_TRUE("The entity is expected to keep its body", GetBoundDesc(Entity) == BodyHandle);
		AITEST_TRUE("The entity is expected to bind the new set", GetAttachmentDesc(Entity).IsValid());

		AITEST_TRUE("The repeat pass is expected to run", RunGameBind());
		AITEST_TRUE("An unchanged set with a null key is expected to skip"
			, LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Skipped));
		AITEST_TRUE("The skip is expected to keep the bound set", GetAttachmentDesc(Entity).IsValid());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitSetChangeBindsWithNullKeyTest, "System.Mass.Characters.VisInit.SetChangeBindsWithNullKey", WorldTestFlags);


struct FVisInitSetChangeBindsWithInvalidKeyTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		GetTestRunner().AddExpectedErrorPlain(TEXT("could not resolve visualization object"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = CreateShownCharacter(MakeBodyDataAsset(), Entity);
		AITEST_TRUE("Setup: the character is expected to show", BodyHandle.IsValid());
		AITEST_TRUE("Setup: the invalid key is assigned", SetVisualizationKey(Entity, GetTransientPackage()));
		AITEST_TRUE("Setup: the set is expected to be written", SetAttachmentSet(Entity, RegisterTestSet()));

		AITEST_TRUE("The game binding pass is expected to run", RunGameBind());
		AITEST_TRUE("A set change with an invalid key is expected to bind", LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Bound));
		AITEST_TRUE("The entity is expected to keep its body", GetBoundDesc(Entity) == BodyHandle);
		AITEST_TRUE("The entity is expected to bind the new set", GetAttachmentDesc(Entity).IsValid());

		AITEST_TRUE("The repeat pass is expected to run", RunGameBind());
		AITEST_TRUE("An unchanged set with an invalid key is expected to skip"
			, LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Skipped));
		AITEST_TRUE("The skip is expected to keep the bound set", GetAttachmentDesc(Entity).IsValid());
		AITEST_TRUE("The attachment set clears", SetAttachmentSet(Entity, FMassCharacterAttachmentSetId()));
		AITEST_TRUE("The game binding pass runs", RunGameBind());
		AITEST_TRUE("The body stays bound", GetBoundDesc(Entity) == BodyHandle);
		AITEST_FALSE("The attachment is removed", GetAttachmentDesc(Entity).IsValid());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitSetChangeBindsWithInvalidKeyTest, "System.Mass.Characters.VisInit.SetChangeBindsWithInvalidKey", WorldTestFlags);


struct FVisInitBindToNewDescRendersSameFrameTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset();
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = CreateShownCharacter(DataAsset, Entity);
		AITEST_TRUE("Setup: the character is expected to show", BodyHandle.IsValid());
		AITEST_TRUE("Setup: the set is expected to be written", SetAttachmentSet(Entity, RegisterTestSet()));

		AITEST_TRUE("The frame that registers the attachment desc is expected to run", RunRenderFrame(EFrameBinding::GameThenVisInit));
		AITEST_TRUE("A bound entity with a new set is expected to bind at once", LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Bound));
		const FSkinnedMeshInstanceVisualizationDescHandle AttachmentHandle = GetAttachmentDesc(Entity);
		AITEST_TRUE("The entity is expected to bind the attachment desc", AttachmentHandle.IsValid());
		AITEST_TRUE("The entity is expected to keep its body desc", GetBoundDesc(Entity) == BodyHandle && GetRenderedDesc(Entity) == BodyHandle);
		AITEST_TRUE("The body instance is expected to survive the bind", HasInstance(BodyHandle, Entity));
		const int32 AttachedMeshIndex = 0;
		AITEST_TRUE("The attached mesh is expected to render in the binding frame", HasInstance(AttachmentHandle, Entity, AttachedMeshIndex));
		AITEST_TRUE("The attached mesh is expected to attach in the binding frame"
			, GetAttachmentSocketIndex(AttachmentHandle, AttachedMeshIndex, Entity) != INDEX_NONE);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBindToNewDescRendersSameFrameTest
	, "System.Mass.Characters.VisInit.BindToNewDescRendersSameFrame", WorldTestFlags);


struct FVisInitAttachmentsNeedTagTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const int32 AttachedMeshIndex = 0;
		const FMassCharacterAttachmentSetId SetId = RegisterTestSet();
		FVisInitEntityDesc TaggedDesc;
		TaggedDesc.Elements |= EVisInitElements::Rendering;
		TaggedDesc.VisualizationKey = MakeBodyDataAsset();
		TaggedDesc.AttachmentSetId = SetId;
		FVisInitEntityDesc UntaggedDesc = TaggedDesc;
		UntaggedDesc.Elements &= ~EVisInitElements::AttachmentsTag;
		const FMassEntityHandle TaggedEntity = CreateVisInitEntity(TaggedDesc);
		const FMassEntityHandle UntaggedEntity = CreateVisInitEntity(UntaggedDesc);
		AITEST_TRUE("The frames that bind and place the instances are expected to run", RunRenderFrames(MaxFramesToBind));

		const FSkinnedMeshInstanceVisualizationDescHandle AttachmentHandle = GetAttachmentDesc(TaggedEntity);
		AITEST_TRUE("Both entities are expected to bind the set"
			, AttachmentHandle.IsValid() && GetAttachmentDesc(UntaggedEntity) == AttachmentHandle);
		AITEST_TRUE("Both entities are expected to render their body", HasInstance(GetBoundDesc(TaggedEntity), TaggedEntity)
			&& HasInstance(GetBoundDesc(UntaggedEntity), UntaggedEntity));
		AITEST_TRUE("A tagged entity is expected to render its attachment", HasInstance(AttachmentHandle, TaggedEntity, AttachedMeshIndex));
		AITEST_FALSE("An untagged entity is expected to render no attachment", HasInstance(AttachmentHandle, UntaggedEntity, AttachedMeshIndex));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitAttachmentsNeedTagTest, "System.Mass.Characters.VisInit.AttachmentsNeedTag", WorldTestFlags);


/** Another owner of an equal desc, such as a visualization trait's template, releasing it leaves the character's bind intact. */
struct FVisInitSharedDescSurvivesOtherOwnerRemovalTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset();
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = CreateShownCharacter(DataAsset, Entity);
		AITEST_TRUE("Setup: the character is expected to show", BodyHandle.IsValid());

		FSkinnedMeshInstanceVisualizationDesc EqualDesc;
		AITEST_TRUE("Setup: an equal desc is expected to build"
			, CharacterSubsystem->MakeSkinnedMeshVisualizationDescFromDataAsset(DataAsset, EqualDesc));
		AITEST_TRUE("Setup: the equal desc is expected to share the body's handle"
			, CharacterSubsystem->FindOrAddSkinnedMeshVisualizationDesc(EqualDesc) == BodyHandle);
		CharacterSubsystem->RemoveSkinnedMeshVisualizationDesc(BodyHandle);

		FSkinnedMeshInstanceVisualizationDesc OtherDesc;
		AITEST_TRUE("Setup: an unrelated desc is expected to build"
			, CharacterSubsystem->MakeSkinnedMeshVisualizationDescFromDataAsset(MakeBodyDataAsset(), OtherDesc));
		const FSkinnedMeshInstanceVisualizationDescHandle OtherHandle = CharacterSubsystem->FindOrAddSkinnedMeshVisualizationDesc(OtherDesc);
		AITEST_TRUE("An unrelated desc is expected to take a slot of its own", OtherHandle.IsValid() && OtherHandle != BodyHandle);

		AITEST_TRUE("The processor is expected to run", RunVisInit());
		AITEST_TRUE("The entity is expected to keep its desc", GetBoundDesc(Entity) == BodyHandle);
		AITEST_TRUE("The representation is expected to keep rendering its desc", GetRenderedDesc(Entity) == BodyHandle);
		AITEST_TRUE("The entity is expected to stay bound to its current key", IsBoundToCurrentVisualization(Entity));

		AITEST_TRUE("The next frame is expected to run", RunRenderFrame());
		AITEST_TRUE("The entity is expected to keep its instance", HasInstance(BodyHandle, Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitSharedDescSurvivesOtherOwnerRemovalTest
	, "System.Mass.Characters.VisInit.SharedDescSurvivesOtherOwnerRemoval", WorldTestFlags);


struct FVisInitClearedDescsRebindBoundEntityTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset();
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = CreateShownCharacter(DataAsset, Entity);
		AITEST_TRUE("Setup: the character is expected to show", BodyHandle.IsValid());

		UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		AITEST_NOT_NULL("Setup: the visualization component is expected to exist", VisualizationComponent);
		VisualizationComponent->ClearAllVisualInstances();

		// Unrelated descs fill the cleared slots up to the body's, so its old handle names a foreign desc.
		FSkinnedMeshInstanceVisualizationDescHandle OtherHandle;
		for (int32 SlotIndex = 0; SlotIndex <= BodyHandle.ToIndex() && OtherHandle != BodyHandle; ++SlotIndex)
		{
			FSkinnedMeshInstanceVisualizationDesc OtherDesc;
			AITEST_TRUE("Setup: an unrelated desc is expected to build"
				, CharacterSubsystem->MakeSkinnedMeshVisualizationDescFromDataAsset(MakeBodyDataAsset(), OtherDesc));
			OtherHandle = CharacterSubsystem->FindOrAddSkinnedMeshVisualizationDesc(OtherDesc);
		}
		AITEST_TRUE("Setup: an unrelated desc is expected to take the body's cleared slot", OtherHandle == BodyHandle);

		AITEST_TRUE("The processor is expected to run", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle ReboundHandle = GetBoundDesc(Entity);
		AITEST_TRUE("The entity is expected to rebind to a fresh desc", ReboundHandle.IsValid() && ReboundHandle != OtherHandle);
		AITEST_TRUE("The representation is expected to render the fresh desc", GetRenderedDesc(Entity) == ReboundHandle);
		AITEST_TRUE("The entity is expected to be bound to its current key", IsBoundToCurrentVisualization(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitClearedDescsRebindBoundEntityTest
	, "System.Mass.Characters.VisInit.ClearedDescsRebindBoundEntity", WorldTestFlags);


/** A null key cannot name the desc to rebuild, so the entity rebuilds from the data asset it was last bound to. */
struct FVisInitClearedDescsWithNullKeyRebindLastAssetTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		TWeakObjectPtr<const UMassCharacterISKMDataAsset> DataAsset;
		TWeakObjectPtr<const UMassCharacterISKMDataAsset> UnboundDataAsset;
		FMassEntityHandle Entity;
		{
			FMassCharacterISKMMeshEntry MeshEntry;
			MeshEntry.SkinnedAsset = MakeTransientMeshWithBone(AttachBoneName);
			UMassCharacterISKMDataAsset* const CollectableDataAsset = NewObject<UMassCharacterISKMDataAsset>(GetTransientPackage());
			CollectableDataAsset->SetMeshEntriesForTest({ MeshEntry });
			DataAsset = CollectableDataAsset;
			UnboundDataAsset = NewObject<UMassCharacterISKMDataAsset>(GetTransientPackage());

			const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = CreateShownCharacter(CollectableDataAsset, Entity);
			AITEST_TRUE("Setup: the character is expected to show", BodyHandle.IsValid());
			AITEST_TRUE("Setup: the key is expected to clear", SetVisualizationKey(Entity, nullptr));
		}

		UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		AITEST_NOT_NULL("Setup: the visualization component is expected to exist", VisualizationComponent);
		VisualizationComponent->ClearAllVisualInstances();
		const bool bPerformFullPurge = true;
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, bPerformFullPurge);

		AITEST_FALSE("Setup: an unreferenced data asset is expected to be collected", UnboundDataAsset.IsValid());
		AITEST_TRUE("The last bound data asset is expected to survive garbage collection", DataAsset.IsValid());
		AITEST_TRUE("The processor is expected to run", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle ReboundHandle = GetBoundDesc(Entity);
		AITEST_TRUE("The entity is expected to rebind to a fresh desc", ReboundHandle.IsValid());
		AITEST_TRUE("The representation is expected to render the fresh desc", GetRenderedDesc(Entity) == ReboundHandle);
		const FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		AITEST_NOT_NULL("The entity is expected to keep its visualization fragment", Visualization);
		AITEST_TRUE("The rebind is expected to use the last bound data asset", Visualization->BoundKey == DataAsset.Get());

		AITEST_TRUE("The next frame is expected to run", RunRenderFrame());
		AITEST_TRUE("The entity is expected to render an instance of the fresh desc", HasInstance(ReboundHandle, Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitClearedDescsWithNullKeyRebindLastAssetTest
	, "System.Mass.Characters.VisInit.ClearedDescsWithNullKeyRebindLastAsset", WorldTestFlags);


struct FVisInitSocketWithoutParentWarnsTest : FVisInitTestBase
{
	static bool HasSocketWithoutParentWarning(const UMassCharacterISKMDataAsset& DataAsset)
	{
		FDataValidationContext Context;
		DataAsset.IsDataValid(Context);
		return Context.GetIssues().ContainsByPredicate([](const FDataValidationContext::FIssue& Issue)
			{
				return Issue.Severity == EMessageSeverity::Warning && Issue.Message.ToString().Contains(TEXT("AttachParentMeshIndex is unset"));
			});
	}

	virtual bool InstantTest() override
	{
		FMassCharacterISKMMeshEntry Entry;
		Entry.SkinnedAsset = MakeTransientMesh();
		const UMassCharacterISKMDataAsset* const UnattachedDataAsset = MakeISKMDataAsset(MakeArrayView(&Entry, ExpectedOnce));
		Entry.AttachSocketName = AttachBoneName;
		const UMassCharacterISKMDataAsset* const SocketDataAsset = MakeISKMDataAsset(MakeArrayView(&Entry, ExpectedOnce));

		AITEST_FALSE("Setup: an entry without a socket is expected to validate without the warning", HasSocketWithoutParentWarning(*UnattachedDataAsset));
		AITEST_TRUE("An entry with a socket and no parent is expected to warn", HasSocketWithoutParentWarning(*SocketDataAsset));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitSocketWithoutParentWarnsTest
	, "System.Mass.Characters.VisInit.SocketWithoutParentWarns", WorldTestFlags);


/** A game bind between a component clear and the next VisInit pass rebinds the entity. */
struct FVisInitGameBindAfterClearRebindsTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset();
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = CreateShownCharacter(DataAsset, Entity);
		AITEST_TRUE("Setup: the character is expected to show", BodyHandle.IsValid());

		UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		AITEST_NOT_NULL("Setup: the visualization component is expected to exist", VisualizationComponent);
		VisualizationComponent->ClearAllVisualInstances();
		FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		FMassRepresentationFragment* const Representation = GetFragment<FMassRepresentationFragment>(Entity);
		AITEST_NOT_NULL("Setup: the entity is expected to have a visualization fragment", Visualization);
		AITEST_NOT_NULL("Setup: the entity is expected to have a representation fragment", Representation);

		const UE::MassCharacters::EBindResult Result = CharacterSubsystem->BindVisualization(Entity, *Visualization, *Representation, nullptr);
		AITEST_TRUE("The game bind is expected to rebind", Result == UE::MassCharacters::EBindResult::Bound);
		AITEST_TRUE("The entity is expected to hold a desc", Visualization->VisualizationHandle.IsValid());
		AITEST_TRUE("The representation is expected to render the entity's desc"
			, Representation->SkinnedMeshDescHandle == Visualization->VisualizationHandle);

		AITEST_TRUE("The next frame is expected to run", RunRenderFrame());
		AITEST_TRUE("The entity is expected to render an instance of its desc", HasInstance(GetBoundDesc(Entity), Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitGameBindAfterClearRebindsTest
	, "System.Mass.Characters.VisInit.GameBindAfterClearRebinds", WorldTestFlags);


struct FVisInitBindCacheIsNotReplicatedTest : FAITestBase
{
	virtual bool InstantTest() override
	{
		const UScriptStruct* const FragmentStruct = FMassCharacterVisualizationFragment::StaticStruct();
		const FName CacheMemberNames[] = { "BoundKey", "BoundSetId", "bBoundToBodyFallback" };
		for (const FName MemberName : CacheMemberNames)
		{
			AITEST_NULL(*FString::Printf(TEXT("Bind cache member %s is expected to stay out of reflection"), *MemberName.ToString())
				, FindFProperty<FProperty>(FragmentStruct, MemberName));
		}

		constexpr int32 ExpectedReflectedProperties = 3;
		int32 ReflectedProperties = 0;
		for (TFieldIterator<FProperty> It(FragmentStruct); It; ++It)
		{
			++ReflectedProperties;
		}
		AITEST_EQUAL("The fragment is expected to reflect only its key, handle and set", ReflectedProperties, ExpectedReflectedProperties);

		const FMassNetFragmentFieldDesc FieldDesc = FMassNetProfileBuilder::ScanFragment(*FragmentStruct
			, FMassNetResolvedExclusions(), EMassNetScanLogging::Silent);
		AITEST_EQUAL("The visualization key is expected to stay the fragment's only object reference", FieldDesc.ObjectRefFields.Num(), ExpectedOnce);
		AITEST_EQUAL("The fragment is expected to replicate no per-frame bytes", FieldDesc.TotalFieldSize, 0u);
		AITEST_EQUAL("The fragment is expected to replicate no spawn-only fields", FieldDesc.InitialOnlyProperties.Num(), 0);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FVisInitBindCacheIsNotReplicatedTest, "System.Mass.Characters.VisInit.BindCacheIsNotReplicated");


struct FVisInitObjectRefApplyKeepsBindCacheTest : FVisInitTestBase
{
	void ApplyKey(UMassNetGenericProxy& Proxy, const UObject* Key)
	{
		Proxy.ReplicatedObjectRefs[VisualizationKeySlot] = Key;
		Proxy.bReplicatedObjectRefsDirty = true;
		ClientSubsystem->RegisterClientProxy(&Proxy);
		ClientSubsystem->TickClientProxies();
		ClientSubsystem->UnregisterClientProxy(&Proxy);
		FlushCommands();
	}

	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.Elements &= ~EVisInitElements::VisInitTag;
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);

		const TSharedRef<FMassNetReplicationProfile> Profile = MakeShared<FMassNetReplicationProfile>();
		Profile->SchemaId = TestSchemaId;
		Profile->Fragments.Add(FMassNetProfileBuilder::ScanFragment(*FMassCharacterVisualizationFragment::StaticStruct()
			, FMassNetResolvedExclusions(), EMassNetScanLogging::Silent));
		Profile->NumObjectRefs = Profile->Fragments.Last().ObjectRefFields.Num();
		UMassNetGenericProxy* const Proxy = MakeClientProxy(Entity);
		AITEST_NOT_NULL("Setup: the client proxy is expected to be created", Proxy);
		Proxy->InitForSchema(Profile, TestTemplateId);
		Proxy->ClientEntityHandle = Entity;

		const UMassCharacterISKMDataAsset* const FirstAsset = MakeISKMDataAsset();
		ApplyKey(*Proxy, FirstAsset);
		AITEST_TRUE("Setup: the processor is expected to run", RunVisInit());
		const FMassCharacterVisualizationFragment* Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		AITEST_NOT_NULL("Setup: the entity is expected to have a visualization fragment", Visualization);
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = Visualization->VisualizationHandle;
		AITEST_TRUE("Setup: the first key is expected to bind", FirstHandle.IsValid());
		AITEST_TRUE("A bind is expected to record its key", Visualization->BoundKey == FirstAsset);
		AITEST_FALSE("A bind with no set is expected to record no set", Visualization->BoundSetId.IsValid());
		AITEST_FALSE("A bind to the body is expected to record no fallback", Visualization->bBoundToBodyFallback);

		ApplyKey(*Proxy, FirstAsset);
		Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		AITEST_TRUE("Applying the same key is expected to keep the recorded key", Visualization->BoundKey == FirstAsset);
		AITEST_TRUE("Applying the same key is expected to keep the handle", Visualization->VisualizationHandle == FirstHandle);
		AITEST_TRUE("Applying the same key is expected to leave the entity bound", IsBoundToCurrentVisualization(Entity));
		AITEST_FALSE("Applying the same key is expected to leave the entity untagged", HasVisInitTag(Entity));

		const UMassCharacterISKMDataAsset* const SecondAsset = MakeISKMDataAsset();
		ApplyKey(*Proxy, SecondAsset);
		AITEST_FALSE("A new key is expected to leave the record stale", IsBoundToCurrentVisualization(Entity));
		AITEST_TRUE("A new key is expected to tag the entity", HasVisInitTag(Entity));

		AITEST_TRUE("The processor is expected to run", RunVisInit());
		Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		AITEST_TRUE("The rebind is expected to record the new key", Visualization->BoundKey == SecondAsset);
		AITEST_TRUE("The rebind is expected to move the handle"
			, Visualization->VisualizationHandle.IsValid() && Visualization->VisualizationHandle != FirstHandle);
		AITEST_TRUE("The rebound entity is expected to count as bound", IsBoundToCurrentVisualization(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitObjectRefApplyKeepsBindCacheTest
	, "System.Mass.Characters.VisInit.ObjectRefApplyKeepsBindCache", WorldTestFlags);


struct FVisInitBindCacheSurvivesArchetypeChangeTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset();
		const FMassCharacterAttachmentSetId SetId = RegisterTestSet();
		const FMassEntityHandle Entity = CreateGameBoundCharacter(DataAsset, SetId);
		AITEST_TRUE("Setup: the game binding pass is expected to run", RunGameBind());
		AITEST_TRUE("Setup: the entity is expected to bind", LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Bound));
		const FSkinnedMeshInstanceVisualizationDescHandle BoundHandle = GetBoundDesc(Entity);

		AITEST_TRUE("Setup: the tag is expected to be added", AddTag<FMassCharacterClientVisInitTag>(Entity));
		const FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		AITEST_TRUE("The move to a new archetype is expected to keep the recorded key", Visualization->BoundKey == DataAsset);
		AITEST_TRUE("The move to a new archetype is expected to keep the recorded set", Visualization->BoundSetId == SetId);
		AITEST_TRUE("The moved entity is expected to count as bound", IsBoundToCurrentVisualization(Entity));

		AITEST_TRUE("The game binding pass is expected to run", RunGameBind());
		AITEST_TRUE("A repeat bind is expected to return early as already bound"
			, LastGameBindWas(Entity, UE::MassCharacters::EBindResult::AlreadyBound));
		AITEST_TRUE("A repeat bind is expected to keep the handle", GetBoundDesc(Entity) == BoundHandle);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBindCacheSurvivesArchetypeChangeTest
	, "System.Mass.Characters.VisInit.BindCacheSurvivesArchetypeChange", WorldTestFlags);


struct FVisInitBindCacheInvalidationTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterISKMDataAsset* const DataAsset = MakeBodyDataAsset();
		const FMassCharacterAttachmentSetId SetId = RegisterTestSet();
		const FMassEntityHandle Entity = CreateGameBoundCharacter(DataAsset, SetId);
		AITEST_TRUE("Setup: the game binding pass is expected to run", RunGameBind());
		AITEST_TRUE("Setup: the entity is expected to count as bound", IsBoundToCurrentVisualization(Entity));

		AITEST_TRUE("Setup: the set is expected to be cleared", SetAttachmentSet(Entity, FMassCharacterAttachmentSetId()));
		AITEST_FALSE("A changed set is expected to leave the entity unbound", IsBoundToCurrentVisualization(Entity));
		AITEST_TRUE("Setup: the set is expected to be restored", SetAttachmentSet(Entity, SetId));
		AITEST_TRUE("The restored set is expected to match the record again", IsBoundToCurrentVisualization(Entity));

		AITEST_TRUE("Setup: the key is expected to change", SetVisualizationKey(Entity, MakeBodyDataAsset()));
		AITEST_FALSE("A changed key is expected to leave the entity unbound", IsBoundToCurrentVisualization(Entity));
		AITEST_TRUE("Setup: the key is expected to be restored", SetVisualizationKey(Entity, DataAsset));
		AITEST_TRUE("The restored key is expected to match the record again", IsBoundToCurrentVisualization(Entity));

		FMassCharacterVisualizationFragment* const Visualization = GetFragment<FMassCharacterVisualizationFragment>(Entity);
		Visualization->VisualizationHandle = FSkinnedMeshInstanceVisualizationDescHandle();
		AITEST_FALSE("A cleared handle is expected to leave the entity unbound", IsBoundToCurrentVisualization(Entity));
		AITEST_TRUE("The game binding pass is expected to run", RunGameBind());
		AITEST_TRUE("A cleared handle is expected to bind again", LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Bound));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBindCacheInvalidationTest
	, "System.Mass.Characters.VisInit.BindCacheInvalidation", WorldTestFlags);


struct FVisInitMissingVisualizationComponentKeepsTagTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.VisualizationKey = MakeISKMDataAsset();
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);
		AITEST_TRUE("Setup: the entity is expected to start tagged", HasVisInitTag(Entity));

		UMassVisualizationComponent* const VisualizationComponent = CharacterSubsystem->GetVisualizationComponent();
		AITEST_NOT_NULL("Setup: the subsystem is expected to own a visualization component", VisualizationComponent);
		VisualizationComponent->DestroyComponent();
		AITEST_NULL("Setup: the destroyed component is expected to read as missing", CharacterSubsystem->GetVisualizationComponent());

		AITEST_TRUE("The processor is expected to run", RunVisInit());
		AITEST_FALSE("An entity is expected to stay unbound while the component is missing", GetBoundDesc(Entity).IsValid());
		AITEST_TRUE("An entity is expected to keep its tag while the component is missing", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitMissingVisualizationComponentKeepsTagTest
	, "System.Mass.Characters.VisInit.MissingVisualizationComponentKeepsTag", WorldTestFlags);


struct FVisInitBindSkipsDisabledLocalVisualizationTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		FVisInitEntityDesc Desc;
		Desc.Elements &= ~EVisInitElements::VisInitTag;
		Desc.VisualizationKey = MakeBodyDataAsset();
		Desc.AttachmentSetId = RegisterTestSet();
		Desc.NetID = FMassNetworkID(DisabledEntityNetID);
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);
		const bool bDisabled = true;
		CharacterSubsystem->SetLocalVisualizationDisabledForEntity(Desc.NetID, bDisabled);

		AITEST_TRUE("The game binding pass is expected to run", RunGameBind());
		AITEST_TRUE("A disabled entity is expected to be skipped", LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Skipped));
		AITEST_FALSE("A disabled entity is expected to stay unbound", GetBoundDesc(Entity).IsValid());
		AITEST_TRUE("A disabled entity is expected to keep the fallback desc", GetRenderedDesc(Entity) == FallbackDescHandle);

		CharacterSubsystem->SetLocalVisualizationDisabledForEntity(Desc.NetID, !bDisabled);
		AITEST_TRUE("The game binding pass is expected to run", RunGameBind());
		AITEST_TRUE("A re-enabled entity is expected to bind on the next call", LastGameBindWas(Entity, UE::MassCharacters::EBindResult::Bound));
		AITEST_TRUE("A re-enabled entity is expected to count as bound to its key and set", IsBoundToCurrentVisualization(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBindSkipsDisabledLocalVisualizationTest
	, "System.Mass.Characters.VisInit.BindSkipsDisabledLocalVisualization", WorldTestFlags);


struct FVisInitBodyKeyChangeReattachesAttachmentTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const int32 AttachedMeshIndex = 0;
		FVisInitEntityDesc Desc;
		Desc.Elements |= EVisInitElements::Rendering;
		Desc.VisualizationKey = MakeBodyDataAsset();
		Desc.AttachmentSetId = RegisterTestSet();
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);
		AITEST_TRUE("Setup: the frames that bind and place the instances are expected to run", RunRenderFrames(MaxFramesToBind));
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = GetBoundDesc(Entity);
		const FSkinnedMeshInstanceVisualizationDescHandle AttachmentHandle = GetAttachmentDesc(Entity);
		const FPrimitiveInstanceId AttachedInstance = FindInstanceId(AttachmentHandle, AttachedMeshIndex, Entity);
		AITEST_TRUE("Setup: the attached instance is expected to follow the first body"
			, GetAttachmentSocketIndex(AttachmentHandle, AttachedMeshIndex, Entity) != INDEX_NONE);

		const UMassCharacterISKMDataAsset* const SecondBody = MakeBodyDataAsset();
		AITEST_TRUE("Setup: the key update is expected to tag the entity", ApplyKeyUpdate(Entity, SecondBody));
		AITEST_TRUE("The frames that build the new desc and rebind are expected to run", RunRenderFrames(MaxFramesToBind));
		const FSkinnedMeshInstanceVisualizationDescHandle SecondHandle = GetBoundDesc(Entity);
		AITEST_TRUE("Setup: the entity is expected to rebind to the second body", SecondHandle.IsValid() && SecondHandle != FirstHandle);
		AITEST_TRUE("The entity is expected to keep its attachment desc", GetAttachmentDesc(Entity) == AttachmentHandle);
		AITEST_TRUE("Setup: the second body is expected to render the entity", HasInstance(SecondHandle, Entity));
		AITEST_FALSE("Setup: the first body is expected to stop rendering the entity", HasInstance(FirstHandle, Entity));
		AITEST_TRUE("The attached instance is expected to survive the body change"
			, AttachedInstance.IsValid() && FindInstanceId(AttachmentHandle, AttachedMeshIndex, Entity) == AttachedInstance);
		AITEST_TRUE("The surviving attached instance is expected to stay attached"
			, GetAttachmentSocketIndex(AttachmentHandle, AttachedMeshIndex, Entity) != INDEX_NONE);

		// An anchor on the second body shares the entity's socket only if the entity follows that body too.
		FVisInitEntityDesc AnchorDesc = Desc;
		AnchorDesc.VisualizationKey = SecondBody;
		const FMassEntityHandle Anchor = CreateVisInitEntity(AnchorDesc);
		AITEST_TRUE("Setup: the frames that bind and place the anchor are expected to run", RunRenderFrames(MaxFramesToBind));
		AITEST_TRUE("Setup: the anchor is expected to bind to the second body", GetBoundDesc(Anchor) == SecondHandle);
		const int32 AnchorSocketIndex = GetAttachmentSocketIndex(AttachmentHandle, AttachedMeshIndex, Anchor);
		AITEST_TRUE("Setup: the anchor's attached instance is expected to follow the second body", AnchorSocketIndex != INDEX_NONE);
		AITEST_EQUAL("The surviving attached instance is expected to follow the second body"
			, GetAttachmentSocketIndex(AttachmentHandle, AttachedMeshIndex, Entity), AnchorSocketIndex);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitBodyKeyChangeReattachesAttachmentTest
	, "System.Mass.Characters.VisInit.BodyKeyChangeReattachesAttachment", WorldTestFlags);


struct FVisInitSwapBetweenSetsReturnsCountsTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		const int32 AttachedMeshIndex = 0;
		const int32 BodyAndAttachedInstanceCount = 2;
		FMassEntityHandle Entity;
		const FSkinnedMeshInstanceVisualizationDescHandle BodyHandle = CreateShownCharacter(MakeBodyDataAsset(), Entity);
		AITEST_TRUE("Setup: the character is expected to show", BodyHandle.IsValid());
		AITEST_TRUE("Setup: the entity is expected to get a track", GiveStandInTrack(BodyHandle, Entity));
		const int32 BaselineInstanceCount = GetLiveInstanceCount();
		const int32 BaselineTrackCount = GetLiveTrackCount();
		const FMassCharacterAttachmentSetId SetA = RegisterTestSet();
		const FMassCharacterAttachmentSetId SetB = RegisterTestSet();

		AITEST_TRUE("The swap to the first set is expected to bind", SwapAttachmentSet(Entity, SetA));
		const FSkinnedMeshInstanceVisualizationDescHandle HandleA = GetAttachmentDesc(Entity);
		AITEST_TRUE("The body desc is expected to stay", GetBoundDesc(Entity) == BodyHandle);
		AITEST_TRUE("The first set's mesh is expected to render", HasInstance(HandleA, Entity, AttachedMeshIndex));
		AITEST_EQUAL("The body and the first set's mesh are expected to render", GetLiveInstanceCount(), BodyAndAttachedInstanceCount);
		AITEST_EQUAL("The body is expected to keep its track", GetTrackId(BodyHandle, Entity), StandInTrackId);

		AITEST_TRUE("The swap to the second set is expected to bind", SwapAttachmentSet(Entity, SetB));
		const FSkinnedMeshInstanceVisualizationDescHandle HandleB = GetAttachmentDesc(Entity);
		AITEST_TRUE("The body desc is expected to stay", GetBoundDesc(Entity) == BodyHandle);
		AITEST_TRUE("The second set's mesh is expected to render", HasInstance(HandleB, Entity, AttachedMeshIndex));
		AITEST_EQUAL("The first set's mesh is expected to remove its instance", GetDescInstanceCount(HandleA, AttachedMeshIndex), 0);
		AITEST_EQUAL("The body and the second set's mesh are expected to render", GetLiveInstanceCount(), BodyAndAttachedInstanceCount);
		AITEST_EQUAL("The body is expected to keep its track", GetTrackId(BodyHandle, Entity), StandInTrackId);

		AITEST_TRUE("The swap back to no set is expected to bind", SwapAttachmentSet(Entity, FMassCharacterAttachmentSetId()));
		AITEST_TRUE("No set is expected to keep the body desc and drop the attachment desc"
			, GetBoundDesc(Entity) == BodyHandle && !GetAttachmentDesc(Entity).IsValid());
		AITEST_EQUAL("The live instance count is expected to return to the body only", GetLiveInstanceCount(), BaselineInstanceCount);

		AdvanceWorldTime(TestTrackReleaseDelaySeconds + TrackReleaseMarginSeconds);
		AITEST_TRUE("A frame past the release delay is expected to run", RunRenderFrame(EFrameBinding::GameThenVisInit));
		AITEST_EQUAL("The body is expected to keep its track", GetTrackId(BodyHandle, Entity), StandInTrackId);
		AITEST_EQUAL("The live track count is expected to return to baseline", GetLiveTrackCount(), BaselineTrackCount);
		AITEST_EQUAL("The live instance count is expected to stay at the body only", GetLiveInstanceCount(), BaselineInstanceCount);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitSwapBetweenSetsReturnsCountsTest
	, "System.Mass.Characters.VisInit.SwapBetweenSetsReturnsCounts", WorldTestFlags);


struct FVisInitAttachmentSetIdIsNotReplicatedTest : FAITestBase
{
	virtual bool InstantTest() override
	{
		// The scan drops every non-POD field, so the flag is checked on the property itself.
		const FProperty* const SetIdProperty = FindFProperty<FProperty>(FMassCharacterVisualizationFragment::StaticStruct()
			, GET_MEMBER_NAME_CHECKED(FMassCharacterVisualizationFragment, AttachmentSetId));
		AITEST_NOT_NULL("The fragment is expected to declare AttachmentSetId as a property", SetIdProperty);
		AITEST_TRUE("AttachmentSetId is expected to be marked NotReplicated", SetIdProperty->HasAnyPropertyFlags(CPF_RepSkip));

		const FMassNetFragmentFieldDesc FieldDesc = FMassNetProfileBuilder::ScanFragment(*FMassCharacterVisualizationFragment::StaticStruct()
			, FMassNetResolvedExclusions(), EMassNetScanLogging::Silent);

		AITEST_EQUAL("The visualization key is expected to be the fragment's only object reference", FieldDesc.ObjectRefFields.Num(), ExpectedOnce);
		AITEST_TRUE("The only object reference is expected to be the visualization key"
			, FieldDesc.ObjectRefFields[0].MemberPath == TEXT("VisualizationData.KeyData"));
		AITEST_EQUAL("The fragment is expected to replicate no per-frame fields", FieldDesc.Properties.Num(), 0);
		AITEST_EQUAL("The fragment is expected to replicate no per-frame bytes", FieldDesc.TotalFieldSize, 0u);
		AITEST_EQUAL("The fragment is expected to replicate no spawn-only fields", FieldDesc.InitialOnlyProperties.Num(), 0);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FVisInitAttachmentSetIdIsNotReplicatedTest, "System.Mass.Characters.VisInit.AttachmentSetIdIsNotReplicated");


struct FVisInitKeyWithoutHandlerKeepsFallbackTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		GetTestRunner().AddExpectedErrorPlain(TEXT("could not resolve visualization object"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);
		FVisInitEntityDesc Desc;
		Desc.VisualizationKey = MakeISKMDataAsset();
		Desc.bAssignHandler = false;
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);
		AITEST_TRUE("The processor runs", RunVisInit());
		AITEST_FALSE("A key without a handler stays unbound", GetBoundDesc(Entity).IsValid());
		AITEST_TRUE("The fallback remains", GetRenderedDesc(Entity) == FallbackDescHandle);
		AITEST_FALSE("A failed resolve stops retrying", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitKeyWithoutHandlerKeepsFallbackTest,
	"System.Mass.Characters.VisInit.KeyWithoutHandlerKeepsFallback", WorldTestFlags);

struct FVisInitRuntimeBodyAttachmentsAndClearTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		UMassCharacterRuntimeDescriptionTestHandler* Handler = NewAutoDestroyObject<UMassCharacterRuntimeDescriptionTestHandler>();
		Handler->Description.Meshes.AddDefaulted_GetRef().Asset = MakeTransientMeshWithBone(AttachBoneName);
		FVisInitEntityDesc Desc;
		Desc.Handler = Handler;
		Desc.VisualizationKey = GetTransientPackage();
		Desc.AttachmentSetId = RegisterTestSet();
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);
		AITEST_TRUE("Pending binding runs", RunVisInit());
		AITEST_TRUE("Pending bodies retain their retry tag", HasVisInitTag(Entity));
		AITEST_TRUE("A pending body keeps the fallback", GetRenderedDesc(Entity) == FallbackDescHandle);
		Handler->bPending = false;
		AITEST_TRUE("Completion binds the runtime body", RunVisInit());
		AITEST_TRUE("The runtime body is bound", GetBoundDesc(Entity).IsValid());
		AITEST_TRUE("Attachments accept meshes from a runtime description", GetAttachmentDesc(Entity).IsValid());
		AITEST_FALSE("Completed attachments stop retrying", HasVisInitTag(Entity));
		CharacterSubsystem->RemoveSkinnedMeshVisualizationDesc(GetBoundDesc(Entity));
		FSkinnedMeshInstanceVisualizationDesc PinnedDescription;
		AITEST_TRUE("The bound runtime body can still be read", CopyDesc(GetBoundDesc(Entity), PinnedDescription));
		AITEST_TRUE("The bound runtime body stays pinned", PinnedDescription == Handler->Description);

		AITEST_TRUE("A null replicated key is applied", SetVisualizationKey(Entity, nullptr));
		CharacterSubsystem->GetVisualizationComponent()->ClearAllVisualInstances();
		const FSkinnedMeshInstanceVisualizationDescHandle OtherHandle = RegisterTestDesc();
		AITEST_TRUE("An unrelated description reuses cleared storage", OtherHandle.IsValid());
		AITEST_TRUE("Cleared bindings recover", RunVisInit());
		AITEST_TRUE("The runtime body recovers from its retained key", GetBoundDesc(Entity).IsValid());
		AITEST_TRUE("The new body differs from the unrelated description", GetBoundDesc(Entity) != OtherHandle);
		AITEST_TRUE("Attachments recover with the body", GetAttachmentDesc(Entity).IsValid());
		FSkinnedMeshInstanceVisualizationDesc ReboundDescription;
		AITEST_TRUE("The recovered description can be read", CopyDesc(GetBoundDesc(Entity), ReboundDescription));
		AITEST_TRUE("The prepared runtime body was registered again", ReboundDescription == Handler->Description);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitRuntimeBodyAttachmentsAndClearTest,
	"System.Mass.Characters.VisInit.RuntimeBodyAttachmentsAndClear", WorldTestFlags);

struct FVisInitPendingBodySwapAndClearTest : FVisInitTestBase
{
	virtual bool InstantTest() override
	{
		UMassCharacterRuntimeDescriptionTestHandler* Handler = NewAutoDestroyObject<UMassCharacterRuntimeDescriptionTestHandler>();
		Handler->Description.Meshes.AddDefaulted_GetRef().Asset = MakeTransientMeshWithBone(AttachBoneName);
		Handler->bPending = false;
		FVisInitEntityDesc Desc;
		Desc.Handler = Handler;
		Desc.VisualizationKey = GetTransientPackage();
		Desc.AttachmentSetId = RegisterTestSet();
		const FMassEntityHandle Entity = CreateVisInitEntity(Desc);
		AITEST_TRUE("The first body binds", RunVisInit());
		const FSkinnedMeshInstanceVisualizationDescHandle FirstHandle = GetBoundDesc(Entity);
		AITEST_TRUE("The first body is valid", FirstHandle.IsValid());
		Handler->bPending = true;
		AITEST_TRUE("The new runtime key is applied", SetVisualizationKey(Entity, Handler));
		AITEST_TRUE("Binding a pending swap keeps a body", BindVisualization(Entity));
		AITEST_TRUE("The previous body remains while loading", GetBoundDesc(Entity) == FirstHandle);
		AITEST_TRUE("The pending swap retains its retry tag", HasVisInitTag(Entity));
		CharacterSubsystem->GetVisualizationComponent()->ClearAllVisualInstances();
		AITEST_TRUE("The pending swap survives a clear", RunVisInit());
		AITEST_FALSE("The cleared handle is no longer bound", GetBoundDesc(Entity).IsValid());
		AITEST_TRUE("The clear preserves the retry", HasVisInitTag(Entity));
		Handler->Description.Meshes[0].Asset = MakeTransientMeshWithBone(AttachBoneName);
		Handler->bPending = false;
		AITEST_TRUE("The new body completes after the clear", RunVisInit());
		AITEST_TRUE("The new body is bound", GetBoundDesc(Entity).IsValid());
		AITEST_TRUE("Attachments bind to the new body", GetAttachmentDesc(Entity).IsValid());
		AITEST_FALSE("Completion removes the retry tag", HasVisInitTag(Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitPendingBodySwapAndClearTest,
	"System.Mass.Characters.VisInit.PendingBodySwapAndClear", WorldTestFlags);

struct FVisInitTemplateAddsTagOnClientTest : FVisInitTemplateTestBase
{
	virtual bool InstantTest() override
	{
		// The trait has no fallback mesh configured.
		GetTestRunner().AddExpectedErrorPlain(TEXT("needs a fallback SKM asset set up"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);

		const FMassElementBitSet Elements = BuildVisualizationTraitTemplateElements();

		AITEST_TRUE("Setup: the template is expected to carry the visualization fragment"
			, Elements.Contains<FMassCharacterVisualizationFragment>());
		AITEST_TRUE("A client template is expected to carry the visualization init tag", Elements.Contains<FMassCharacterClientVisInitTag>());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitTemplateAddsTagOnClientTest, "System.Mass.Characters.VisInit.TemplateAddsTagOnClient", WorldTestFlags);


struct FVisInitTemplateOmitsTagOnServerTest : FVisInitTemplateTestBase
{
	FVisInitTemplateOmitsTagOnServerTest()
	{
		WorldNetMode = NM_DedicatedServer;
	}

	virtual bool InstantTest() override
	{
		const FMassElementBitSet Elements = BuildVisualizationTraitTemplateElements();

		AITEST_TRUE("Setup: the template is expected to carry the visualization fragment"
			, Elements.Contains<FMassCharacterVisualizationFragment>());
		AITEST_FALSE("A server template is expected to omit the visualization init tag", Elements.Contains<FMassCharacterClientVisInitTag>());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FVisInitTemplateOmitsTagOnServerTest, "System.Mass.Characters.VisInit.TemplateOmitsTagOnServer", WorldTestFlags);


struct FVisInitProcessorRegistrationTest : FAITestBase
{
	virtual bool InstantTest() override
	{
		const UMassCharacterVisInitProcessor* const Processor = GetDefault<UMassCharacterVisInitProcessor>();
		const FMassProcessorExecutionOrder& ExecutionOrder = Processor->GetExecutionOrder();

		AITEST_TRUE("The processor is expected to run on clients"
			, EnumHasAnyFlags(Processor->GetExecutionFlags(GetTransientPackage()), EProcessorExecutionFlags::Client));
		AITEST_TRUE("The processor is expected to run in PrePhysics", Processor->GetProcessingPhase() == EMassProcessingPhase::PrePhysics);
		AITEST_TRUE("The processor is expected to register itself", Processor->ShouldAutoAddToGlobalList());
		AITEST_TRUE("The processor is expected to run on the game thread", Processor->DoesRequireGameThreadExecution());
		AITEST_TRUE("The processor is expected to run in the character visualization group"
			, ExecutionOrder.ExecuteInGroup == UE::Mass::ProcessorGroupNames::CharacterVisualization);
		AITEST_TRUE("The processor is expected to run after references are applied"
			, ExecutionOrder.ExecuteAfter.Contains(UMassNetClientApplyProcessor::StaticClass()->GetFName()));
		AITEST_TRUE("The processor is expected to run before the instance processor"
			, ExecutionOrder.ExecuteBefore.Contains(UMassCharacterInstanceProcessor::StaticClass()->GetFName()));
		AITEST_TRUE("The processor is expected to run before representation"
			, ExecutionOrder.ExecuteBefore.Contains(UE::Mass::ProcessorGroupNames::Representation));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FVisInitProcessorRegistrationTest, "System.Mass.Characters.VisInit.ProcessorRegistration");

} // namespace UE::MassCharacters::Tests::VisInit

UE_ENABLE_OPTIMIZATION_SHIP

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
