// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntitySettings.h"
#include "Mass/ModuleElementLedger.h"
#include "ModuleLoadParticipants.h"
#include "MassProcessingPhaseManager.h"
#include "MassLogging.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectGlobals.h"
#include "Misc/CoreDelegates.h"
#include "MassArchetypeData.h"
#include "Algo/RemoveIf.h"


#include UE_INLINE_GENERATED_CPP_BY_NAME(MassEntitySettings)

#if WITH_EDITOR
#include "ObjectEditorUtils.h"
#include "CoreGlobals.h"
#endif // WITH_EDITOR

//----------------------------------------------------------------------//
//  UMassEntitySettings
//----------------------------------------------------------------------//
UMassEntitySettings::UMassEntitySettings(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	for (int32 i = 0; i < static_cast<int32>(EMassProcessingPhase::MAX); ++i)
	{
		ProcessingPhasesConfig[i].PhaseName = *UEnum::GetDisplayValueAsText(static_cast<EMassProcessingPhase>(i)).ToString();
	}

	FCoreDelegates::GetOnPostEngineInit().AddUObject(this, &UMassEntitySettings::OnPostEngineInit);
}

void UMassEntitySettings::PostInitProperties()
{
	Super::PostInitProperties();
	ChunkMemorySize = UE::Mass::SanitizeChunkMemorySize(ChunkMemorySize);
	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		// Only the CDO registers: it is the instance whose ProcessorCDOs the build path fills.
		// Generation-checked so a registration lost to a ledger retire/revive cycle re-registers when this re-runs.
		if (UE::Mass::ModuleElementLedger::IsParticipantRegistrationCurrent(UnloadParticipantHandle) == false)
		{
			auto SweepDeadProcessorCDOs = [this](const UE::Mass::FModuleUnloadContext&
				, const TSharedRef<const UE::Mass::FModuleUnloadManifest>& Manifest)
			{
				// Applied unconditionally: every consumer of the phase configs copies at initialization,
				// so no phase in flight reads the state this sweeps.
				// The prune must land before the broadcast's collection: traced TObjectPtr entries,
				// and the roots BuildProcessorList added under the disregard-for-GC pool.
				OnModulePackagesUnloaded(*Manifest);
				return UE::Mass::EModuleUnloadDisposition::Applied;
			};

			auto DeadlineUnreachable = [](const UE::Mass::EModuleUnloadDeadline)
			{
				// deadlines are broadcast only to parked work, and this participant never parks
				checkNoEntry();
			};

			UnloadParticipantHandle = UE::Mass::ModuleElementLedger::RegisterManifestUnloadParticipant(
				MoveTemp(SweepDeadProcessorCDOs), MoveTemp(DeadlineUnreachable), TEXT("MassEntitySettings"));
		}
		if (UE::Mass::ModuleElementLedger::IsLoadParticipantRegistrationCurrent(LoadParticipantHandle) == false)
		{
			LoadParticipantHandle = UE::Mass::ModuleElementLedger::RegisterLoadParticipant([this]()
				{
					OnLateTypesRegistered();
				}, TEXT("MassEntitySettings"));
		}

		UE::Mass::SetDefaultChunkMemorySize(ChunkMemorySize);

#if WITH_EDITORONLY_DATA
		// UHT can't reference ProcessorListMetadataKey, so the UPROPERTY spells the key out as a literal;
		// a divergence between the two would silently revert the settings-page list to the default
		// presentation, so verify the contract at CDO initialization instead
		const FProperty* ProcessorCDOsProperty = StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UMassEntitySettings, ProcessorCDOs));
		if (ensureMsgf(ProcessorCDOsProperty != nullptr
			, TEXT("ProcessorCDOs is no longer reflected on %s; did it lose its UPROPERTY?"), *GetClass()->GetName()))
		{
			ensureMsgf(ProcessorCDOsProperty->HasMetaData(UE::Mass::ProcessorListMetadataKey)
				, TEXT("ProcessorCDOs no longer carries the %s metadata the Mass settings page customization keys on - the two spellings have drifted apart.")
				, *UE::Mass::ProcessorListMetadataKey.ToString());
		}
#endif // WITH_EDITORONLY_DATA
	}
}

void UMassEntitySettings::BeginDestroy()
{
	FCoreDelegates::GetOnPostEngineInit().RemoveAll(this);
	UE::Mass::ModuleElementLedger::UnregisterUnloadParticipant(UnloadParticipantHandle);
	UE::Mass::ModuleElementLedger::UnregisterLoadParticipant(LoadParticipantHandle);
	Super::BeginDestroy();
}

void UMassEntitySettings::OnPostEngineInit()
{
	bEngineInitialized = true;
	BuildProcessorListAndPhases();
}

void UMassEntitySettings::OnModulePackagesUnloaded(const UE::Mass::FModuleUnloadManifest& Manifest)
{
	// every dying class, listed or not: one loaded and unloaded between two rebuilds was never listed, yet stays hashed until the collection.
	// Evaluated now rather than by retaining the manifest, whose package-name backstop would also match a remounted module's new classes.
	TArray<UClass*> ProcessorClasses;
	GetDerivedClasses(UMassProcessor::StaticClass(), ProcessorClasses);
	for (UClass* ProcessorClass : ProcessorClasses)
	{
		if (Manifest.IsAffected(ProcessorClass))
		{
			DeadProcessorClasses.Add(TObjectKey<UClass>(ProcessorClass));
			AnnouncedProcessorClassPaths.Remove(ProcessorClass->GetClassPathName());
		}
	}

	// Unroot before dropping: BuildProcessorList roots plugin CDOs while this settings CDO is disregard-for-GC.
	for (const TObjectPtr<UMassProcessor>& CDO : ProcessorCDOs)
	{
		if (CDO && Manifest.IsAffected(CDO->GetClass()) && RootedProcessorCDOs.Remove(CDO.Get()) > 0)
		{
			CDO->RemoveFromRoot();
		}
	}

	const auto IsDeadEntry = [&Manifest](const TObjectPtr<UMassProcessor>& CDO)
	{
		return !CDO || Manifest.IsAffected(CDO->GetClass());
	};
	ProcessorCDOs.SetNum(Algo::RemoveIf(ProcessorCDOs, IsDeadEntry));

	// pruned per phase so only the phases that lost an entry pay the editor-only re-instantiation; a sweep never adds entries
	for (int32 PhaseIndex = 0; PhaseIndex < static_cast<int32>(EMassProcessingPhase::MAX); ++PhaseIndex)
	{
		FMassProcessingPhaseConfig& PhaseConfig = ProcessingPhasesConfig[PhaseIndex];
		const int32 InitialNum = PhaseConfig.ProcessorCDOs.Num();
		PhaseConfig.ProcessorCDOs.SetNum(Algo::RemoveIf(PhaseConfig.ProcessorCDOs, IsDeadEntry));
		bool bPhaseChanged = PhaseConfig.ProcessorCDOs.Num() != InitialNum;

		// the group class is tested directly, not through IsDeadEntry: that one asks about an entry's class, which for a class object is UClass.
		// Back to the fallback so neither BuildPhase's instance nor a later phase-coordinator descriptor names a class from a dead package.
		if (Manifest.IsAffected(PhaseConfig.PhaseGroupClass.Get()))
		{
			PhaseConfig.PhaseGroupClass = UMassCompositeProcessor::StaticClass();
			bPhaseChanged = true;
		}

		if (bPhaseChanged)
		{
			BuildPhase(PhaseIndex);
		}
	}
}

void UMassEntitySettings::BuildProcessorListAndPhases()
{
	if (bInitialized == true || bEngineInitialized == false)
	{
		return;
	}

	BuildProcessorList();
	BuildPhases();
	bInitialized = true;

	for (const TObjectPtr<UMassProcessor>& ProcessorCDO : ProcessorCDOs)
	{
		AnnouncedProcessorClassPaths.Add(ProcessorCDO->GetClass()->GetClassPathName());
	}

	OnInitializedEvent.Broadcast();
}

void UMassEntitySettings::OnLateTypesRegistered()
{
	check(IsInGameThread());
	// before the initial build there is nothing to extend: that build lists every class loaded by then
	if (bInitialized == false)
	{
		return;
	}

	TArray<TObjectPtr<UMassProcessor>> PreviousBuckets[static_cast<int32>(EMassProcessingPhase::MAX)];
	for (int32 PhaseIndex = 0; PhaseIndex < static_cast<int32>(EMassProcessingPhase::MAX); ++PhaseIndex)
	{
		PreviousBuckets[PhaseIndex] = ProcessingPhasesConfig[PhaseIndex].ProcessorCDOs;
	}

	BuildProcessorList();

	TArray<UMassProcessor*> AddedCDOs;
	for (const TObjectPtr<UMassProcessor>& ProcessorCDO : ProcessorCDOs)
	{
		bool bAlreadyAnnounced = false;
		AnnouncedProcessorClassPaths.Add(ProcessorCDO->GetClass()->GetClassPathName(), &bAlreadyAnnounced);
		if (bAlreadyAnnounced == false && ProcessorCDO->ShouldAutoAddToGlobalList())
		{
			AddedCDOs.Add(ProcessorCDO);
		}
	}

	for (int32 PhaseIndex = 0; PhaseIndex < static_cast<int32>(EMassProcessingPhase::MAX); ++PhaseIndex)
	{
		if (ProcessingPhasesConfig[PhaseIndex].ProcessorCDOs != PreviousBuckets[PhaseIndex])
		{
			BuildPhase(PhaseIndex);
		}
	}

	if (AddedCDOs.Num() > 0)
	{
		UE_LOGF(LogMass, Log, "%hs: %d processor(s) registered after the processor list was built join it, %ls first."
			, __FUNCTION__, AddedCDOs.Num(), *AddedCDOs[0]->GetName());
		++ProcessorsAddedSerial;
		OnProcessorsAdded.Broadcast(AddedCDOs);
	}
}

void UMassEntitySettings::BuildPhases()
{
	for (int32 i = 0; i < static_cast<int32>(EMassProcessingPhase::MAX); ++i)
	{
		BuildPhase(i);
	}
}

void UMassEntitySettings::BuildPhase(const int32 PhaseIndex)
{
#if WITH_EDITOR
	if (GIsEditor)
	{
		FMassProcessingPhaseConfig& PhaseConfig = ProcessingPhasesConfig[PhaseIndex];
		PhaseConfig.PhaseProcessor = NewObject<UMassCompositeProcessor>(this, PhaseConfig.PhaseGroupClass
			, *FString::Printf(TEXT("ProcessingPhase_%s"), *PhaseConfig.PhaseName.ToString()));
		PhaseConfig.PhaseProcessor->SetGroupName(PhaseConfig.PhaseName);
		PhaseConfig.PhaseProcessor->SetProcessingPhase(static_cast<EMassProcessingPhase>(PhaseIndex));

		FMassRuntimePipeline TmpPipeline(EProcessorExecutionFlags::All);
		TmpPipeline.CreateFromArray(PhaseConfig.ProcessorCDOs, *PhaseConfig.PhaseProcessor);
		PhaseConfig.PhaseProcessor->SetChildProcessors(TmpPipeline.MoveProcessorsArray());

		FStringOutputDevice Ar;
		PhaseConfig.PhaseProcessor->DebugOutputDescription(Ar);
		PhaseConfig.Description = FText::FromString(Ar);
	}
#endif // WITH_EDITOR
}

void UMassEntitySettings::BuildProcessorList()
{
	// the per-phase buckets are RebuildPhaseBuckets' to reset
	TArray<TObjectPtr<UMassProcessor>> PreviousProcessorCDOs = MoveTemp(ProcessorCDOs);
	ProcessorCDOs.Reset();

	// garbage-tolerant: a class marked garbage ahead of its collection is still in the hash GetDerivedClasses walks
	for (TSet<TObjectKey<UClass>>::TIterator It = DeadProcessorClasses.CreateIterator(); It; ++It)
	{
		if (It->ResolveObjectPtrEvenIfGarbage() == nullptr)
		{
			It.RemoveCurrent();
		}
	}

	TArray<UClass*> SubClasses;
	GetDerivedClasses(UMassProcessor::StaticClass(), SubClasses);

	for (int i = SubClasses.Num() - 1; i >= 0; --i)
	{
		// reload renames a replaced class into the transient package before reinstancing flags it CLASS_NewerVersionExists
		if (SubClasses[i]->HasAnyClassFlags(CLASS_Abstract | CLASS_NewerVersionExists)
			|| SubClasses[i]->GetOutermost() == GetTransientPackage()
			|| DeadProcessorClasses.Contains(TObjectKey<UClass>(SubClasses[i])))
		{
			continue;
		}

		// fetched ahead of the deprecated skip in every config: with compiled-in CDO pre-creation disabled this creates the CDO,
		// and an observer CDO registers with the observer registry on creation
		UMassProcessor* ProcessorCDO = CastChecked<UMassProcessor>(SubClasses[i]->GetDefaultObject());

		// a deprecated class is kept out of the processor list and the phase buckets; an observer still registers through its CDO above
		if (SubClasses[i]->HasAnyClassFlags(CLASS_Deprecated))
		{
#if !NO_LOGGING
			bool bAlreadyWarned = false;
			if (ProcessorCDO->ShouldAutoAddToGlobalList())
			{
				WarnedDeprecatedProcessorClassPaths.Add(SubClasses[i]->GetClassPathName(), &bAlreadyWarned);
				if (bAlreadyWarned == false)
				{
					UE_LOGF(LogMass, Warning, "%hs: %ls is deprecated and no longer joins the processor list, although it auto-registers."
						, __FUNCTION__, *SubClasses[i]->GetName());
				}
			}
#endif // !NO_LOGGING
			continue;
		}

		// we explicitly restrict adding UMassCompositeProcessor. If needed by specific project a derived class can be added
		if (ProcessorCDO && SubClasses[i] != UMassCompositeProcessor::StaticClass()
#if WITH_EDITOR
			&& ProcessorCDO->ShouldShowUpInSettings()
#endif // WITH_EDITOR
		)
		{
			// Observers might register later than the GC disregard window, causing a GC mismatch between this early-initialized class and them.
			const bool bIsDisregardForGC = GUObjectArray.IsDisregardForGC(this);
			if (bIsDisregardForGC && !(GUObjectArray.IsDisregardForGC(ProcessorCDO) || ProcessorCDO->IsRooted()))
			{
				ProcessorCDO->AddToRoot();
				RootedProcessorCDOs.Add(ProcessorCDO);
			}

			ProcessorCDOs.Add(ProcessorCDO);
		}
	}

	// the root added above outlives the listing, so an entry this rebuild dropped (a replaced or hidden class) gives it back
	if (RootedProcessorCDOs.Num() > 0 && PreviousProcessorCDOs.Num() > 0)
	{
		TSet<const UMassProcessor*> ListedCDOs;
		ListedCDOs.Reserve(ProcessorCDOs.Num());
		for (const TObjectPtr<UMassProcessor>& ProcessorCDO : ProcessorCDOs)
		{
			ListedCDOs.Add(ProcessorCDO);
		}
		for (const TObjectPtr<UMassProcessor>& PreviousCDO : PreviousProcessorCDOs)
		{
			if (PreviousCDO && ListedCDOs.Contains(PreviousCDO) == false && RootedProcessorCDOs.Remove(PreviousCDO.Get()) > 0)
			{
				PreviousCDO->RemoveFromRoot();
			}
		}
	}

	RebuildPhaseBuckets();

	ProcessorCDOs.Sort([](UMassProcessor& LHS, UMassProcessor& RHS) {
		return LHS.GetName().Compare(RHS.GetName()) < 0;
	});
}

void UMassEntitySettings::RebuildPhaseBuckets()
{
	for (FMassProcessingPhaseConfig& PhaseConfig : ProcessingPhasesConfig)
	{
		PhaseConfig.ProcessorCDOs.Reset();
	}

	for (const TObjectPtr<UMassProcessor>& ProcessorCDO : ProcessorCDOs)
	{
		if (ProcessorCDO->ShouldAutoAddToGlobalList() == false)
		{
			continue;
		}
		// name-overrides-enum: well-known names bucket like enum declarations, other names stay out of the
		// fixed buckets for UE::Mass::Settings::AppendDeclaredProcessors to pick up at phase registration
		const EMassProcessingPhase ResolvedPhase = ProcessorCDO->GetResolvedProcessingPhase();
		if (ResolvedPhase < EMassProcessingPhase::MAX)
		{
			ProcessingPhasesConfig[static_cast<int32>(ResolvedPhase)].ProcessorCDOs.Add(ProcessorCDO);
		}
		else if (ProcessorCDO->GetProcessingPhaseName().IsNone())
		{
			// MAX is a legal config entry name and SetProcessingPhase is unchecked, so values at or past MAX do reach this sweep
			ensureMsgf(false, TEXT("%s is marked for auto-registration but has no valid processing phase; skipping it."), *ProcessorCDO->GetName());
		}
#if !NO_LOGGING
		else
		{
			// once per declared name, so a plugin loaded after the first sweep still reports
			bool bAlreadyReported = false;
			ReportedNameDeclaredPhaseNames.Add(ProcessorCDO->GetProcessingPhaseName(), &bAlreadyReported);
			if (bAlreadyReported == false)
			{
				UE_LOGF(LogMass, Log, "%hs: %ls declares membership in phase '%ls' - it joins when a phase of that name is registered. Logged once per name."
					, __FUNCTION__, *ProcessorCDO->GetName(), *ProcessorCDO->GetProcessingPhaseName().ToString());
			}
		}
#endif // !NO_LOGGING
	}
}

void UMassEntitySettings::AddToActiveProcessorsList(TSubclassOf<UMassProcessor> ProcessorClass)
{
	if (UMassProcessor* ProcessorCDO = GetMutableDefault<UMassProcessor>(ProcessorClass))
	{
		if (ProcessorClass == UMassCompositeProcessor::StaticClass())
		{
			UE_MASS_DEBUG_LOGF(this, LogMass, Log, "%s adding MassCompositeProcessor to the global processor list is unsupported", __FUNCTION__);
		}
		else if (ProcessorClass->HasAnyClassFlags(CLASS_Abstract))
		{
			UE_MASS_DEBUG_LOGF(this, LogMass, Log, "%s unable to add %ls due to it being an abstract class", __FUNCTION__, *ProcessorClass->GetName());
		}
		else if (ProcessorCDOs.Find(ProcessorCDO) != INDEX_NONE)
		{
			UE_MASS_DEBUG_LOGF(this, LogMass, Log, "%ls already in global processor list", *ProcessorCDO->GetName());
		}
		else
		{
			ensureMsgf(ProcessorCDO->ShouldAutoAddToGlobalList() == false, TEXT("%s missing from the global list while it's already marked to be auto-added"), *ProcessorCDO->GetName());
			ProcessorCDOs.Add(ProcessorCDO);
			ProcessorCDO->SetShouldAutoRegisterWithGlobalList(true);
			// an explicit activation is never pushed into running worlds through OnProcessorsAdded
			AnnouncedProcessorClassPaths.Add(ProcessorClass->GetClassPathName());
		}
	}
}

namespace UE::Mass::Settings
{

void AppendDeclaredProcessors(FPhaseDescriptor& InOutDescriptor)
{
	UMassEntitySettings* MassEntitySettings = GetMutableDefault<UMassEntitySettings>();
	check(MassEntitySettings);
	// phase registration may be the processor list's first consumer
	MassEntitySettings->BuildProcessorListAndPhases();
	if (ensureMsgf(MassEntitySettings->HasBuiltProcessorList()
		, TEXT("%hs called before the engine finished initializing - the processor list is not available yet, no declared members appended"), __FUNCTION__))
	{
		AppendDeclaredProcessors(MassEntitySettings->ProcessorCDOs, InOutDescriptor);
	}
}

void AppendDeclaredProcessors(TConstArrayView<TObjectPtr<UMassProcessor>> ProcessorCDOs, FPhaseDescriptor& InOutDescriptor)
{
	if (InOutDescriptor.Name.IsNone())
	{
		return;
	}
	for (const TObjectPtr<UMassProcessor>& ProcessorCDO : ProcessorCDOs)
	{
		if (ProcessorCDO && ProcessorCDO->ShouldAutoAddToGlobalList()
			&& ProcessorCDO->GetProcessingPhaseName() == InOutDescriptor.Name)
		{
			// the caller's explicit seeds may already list a declarer of this name
			InOutDescriptor.SeedProcessors.AddUnique(ProcessorCDO);
		}
	}
}

} // namespace UE::Mass::Settings

TConstArrayView<FMassProcessingPhaseConfig> UMassEntitySettings::GetProcessingPhasesConfig()
{
	BuildProcessorListAndPhases();
	return MakeArrayView(ProcessingPhasesConfig, static_cast<int32>(EMassProcessingPhase::MAX));
}

#if WITH_EDITOR
void UMassEntitySettings::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	static const FName ProcessorCDOsName = GET_MEMBER_NAME_CHECKED(UMassEntitySettings, ProcessorCDOs);
	static const FName ChunkMemorySizeName = GET_MEMBER_NAME_CHECKED(UMassEntitySettings, ChunkMemorySize);

	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.ChangeType == EPropertyChangeType::ArrayAdd)
	{
		// ignore adding elements to arrays since it would be 'None' at first
		return;
	}

	if (PropertyChangedEvent.Property)
	{
		const FName PropName = PropertyChangedEvent.Property->GetFName();
		if (PropName == ProcessorCDOsName)
		{
			BuildProcessorList();
		}
		else if (PropName == ChunkMemorySizeName)
		{
			ChunkMemorySize = UE::Mass::SanitizeChunkMemorySize(ChunkMemorySize);
			UE::Mass::SetDefaultChunkMemorySize(ChunkMemorySize);
		}

		BuildPhases();
		OnSettingsChange.Broadcast(PropertyChangedEvent);
	}
}

void UMassEntitySettings::PostEditChangeChainProperty(struct FPropertyChangedChainEvent& PropertyChangedEvent)
{
	static const FName AutoRegisterName = "bAutoRegisterWithProcessingPhases";

	Super::PostEditChangeChainProperty(PropertyChangedEvent);

	FProperty* Property = PropertyChangedEvent.Property;
	FProperty* MemberProperty = nullptr;
	FEditPropertyChain::TDoubleLinkedListNode* LastPropertyNode = PropertyChangedEvent.PropertyChain.GetActiveMemberNode();
	while (LastPropertyNode && LastPropertyNode->GetNextNode())
	{
		LastPropertyNode = LastPropertyNode->GetNextNode();
	}

	if (LastPropertyNode)
	{
		MemberProperty = LastPropertyNode->GetValue();
	}

	if (MemberProperty && MemberProperty->GetFName() == AutoRegisterName)
	{
		BuildProcessorList();
	}
}
#endif // WITH_EDITOR

