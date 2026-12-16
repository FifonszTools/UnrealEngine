// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Mass/EntityManager.h"
#include "Mass/Processor.h"
#include "MassEndOfFrameSubsystem.h"
#include "MassEntitySettings.h"
#include "MassEntitySubsystem.h"
#include "MassLateLoadTestUtils.h"
#include "MassUnloadingTestUtils.h"
#include "Misc/ScopeExit.h"
#include "ModuleElementLedgerImpl.h"

UE_DISABLE_OPTIMIZATION_SHIP

/**
 * Reads the end-of-frame stages and the late-loaded processors waiting for them.
 * In the global namespace because UMassEndOfFrameSubsystem befriends it unqualified.
 */
struct FMassEndOfFrameSubsystemTestAccess
{
	static bool AreStagesBuilt(const UMassEndOfFrameSubsystem& Subsystem)
	{
		return Subsystem.bStagesBuilt;
	}

	/** Instances of Class in the stage's pipeline, the one its queue executes. */
	static TArray<const UMassProcessor*> GetStageInstances(const UMassEndOfFrameSubsystem& Subsystem, const FName StageName, const UClass* Class)
	{
		const FMassRuntimePipeline& Pipeline = StageName == UE::MassEngine::EndOfFrameStageNames::Setup
			? Subsystem.SetupPipeline : Subsystem.ApplyPipeline;
		TArray<const UMassProcessor*> Instances;
		for (const UMassProcessor* Processor : Pipeline.GetProcessorsView())
		{
			if (Processor && Processor->GetClass() == Class)
			{
				Instances.Add(Processor);
			}
		}
		return Instances;
	}

	static bool IsPending(const UMassEndOfFrameSubsystem& Subsystem, const UMassProcessor* CDO)
	{
		return Subsystem.PendingStageProcessors.Contains(CDO);
	}
};

namespace FMassLateLoadedProcessorsEndOfFrameTest
{

namespace UnloadingModule = UE::Mass::Test::UnloadingModule;
using UE::Mass::Test::LateLoad::FLateLoadTestBase;

/**
 * Rig for the end-of-frame stages: the late processor declares the Setup stage,
 * and a game world created after the rig set the settings' subscribers aside,
 * so its end-of-frame subsystem is the only one that receives the processor.
 * MassGameplayTestSuite is UncookedOnly, so these tests run in editor and other uncooked targets only, not in cooked Development games.
 */
struct FLateLoadEndOfFrameTestBase : FLateLoadTestBase
{
	UWorld* World = nullptr;
	UMassEndOfFrameSubsystem* EndOfFrame = nullptr;
	const UScriptStruct* ModuleFragment = nullptr;
	FMassEntityHandle Entity;
	FName SavedProcessingPhaseName;
	bool bProcessingPhaseNameChanged = false;

	bool SetUpEndOfFrame()
	{
		if (SetUpLateLoad() == false)
		{
			return false;
		}
		SavedProcessingPhaseName = AutoCDO->GetProcessingPhaseName();
		bProcessingPhaseNameChanged = true;
		AutoCDO->SetProcessingPhaseName(UE::MassEngine::EndOfFrameStageNames::Setup);

		FWorldInitializationValues InitValues;
		InitValues.InitializeScenes(false)
			.AllowAudioPlayback(false)
			.RequiresHitProxies(false)
			.CreatePhysicsScene(false)
			.CreateNavigation(false)
			.CreateAISystem(false)
			.ShouldSimulatePhysics(false)
			.CreateFXSystem(false)
			.SetTransactional(false);
		World = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld=*/false, TEXT("MassLateLoadEndOfFrameTestWorld")
			, /*InWorldPackage=*/nullptr, /*bAddToRoot=*/false, SP_NumPlatforms, &InitValues);
		AITEST_NOT_NULL("The test world is expected to be created", World);
		if (GEngine)
		{
			GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
		}

		EndOfFrame = World->GetSubsystem<UMassEndOfFrameSubsystem>();
		AITEST_NOT_NULL("The test world is expected to host the end-of-frame subsystem", EndOfFrame);
		AITEST_TRUE("The premise: the world built its end-of-frame stages", FMassEndOfFrameSubsystemTestAccess::AreStagesBuilt(*EndOfFrame));
		AITEST_EQUAL("The premise: the Setup stage does not run the late processor"
			, GetStageInstances(UE::MassEngine::EndOfFrameStageNames::Setup).Num(), 0);

		UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
		AITEST_NOT_NULL("The test world is expected to host the entity subsystem", EntitySubsystem);
		ModuleFragment = FindObject<UScriptStruct>(ModulePackage, TEXT("MassUnloadingTestFragment_Int"));
		AITEST_NOT_NULL("The module's fragment type is expected to exist", ModuleFragment);
		// a match for the late processor's query, so the stage has work and its queue runs
		FMassEntityManager& WorldEntityManager = EntitySubsystem->GetMutableEntityManager();
		Entity = WorldEntityManager.CreateEntity(WorldEntityManager.CreateArchetype(MakeArrayView(&ModuleFragment, 1)));
		return true;
	}

	int32 GetModuleFragmentValue() const
	{
		FMassEntityManager& WorldEntityManager = World->GetSubsystem<UMassEntitySubsystem>()->GetMutableEntityManager();
		const FStructView Fragment = WorldEntityManager.GetFragmentDataStruct(Entity, ModuleFragment);
		const FIntProperty* ValueProperty = CastField<FIntProperty>(ModuleFragment->FindPropertyByName(TEXT("Value")));
		return (Fragment.IsValid() && ValueProperty) ? ValueProperty->GetPropertyValue_InContainer(Fragment.GetMemory()) : INDEX_NONE;
	}

	TArray<const UMassProcessor*> GetStageInstances(const FName StageName) const
	{
		return FMassEndOfFrameSubsystemTestAccess::GetStageInstances(*EndOfFrame, StageName, AutoClass);
	}

	int32 CountSetupInstances() const
	{
		return GetStageInstances(UE::MassEngine::EndOfFrameStageNames::Setup).Num();
	}

	/** The notification arrives while the world's entity manager processes, when the stages must not change. */
	bool SimulateLateRegistrationWhileProcessing()
	{
		FMassEntityManager& WorldEntityManager = World->GetSubsystem<UMassEntitySubsystem>()->GetMutableEntityManager();
		FMassEntityManager::FScopedProcessing ProcessingScope = WorldEntityManager.NewProcessingScope();
		return SimulateLateRegistration();
	}

	virtual void TearDown() override
	{
		if (World)
		{
			World->DestroyWorld(/*bInformEngineOfWorld=*/false);
			if (GEngine)
			{
				GEngine->DestroyWorldContext(World);
			}
			World = nullptr;
		}
		if (bProcessingPhaseNameChanged)
		{
			AutoCDO->SetProcessingPhaseName(SavedProcessingPhaseName);
		}
		FLateLoadTestBase::TearDown();
	}
};

/**
 * A late processor declaring an end-of-frame stage joins it on the broadcast, with one runtime copy the stage's queue then runs,
 * so a stage processor subscribing to signals at initialization does not wait for the pass; announcing the class again adds no second instance.
 */
struct FLateLoad_EndOfFrameAppliesLateProcessorOnBroadcast : FLateLoadEndOfFrameTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpEndOfFrame() == false)
		{
			return false;
		}
		const int32 ValueBefore = GetModuleFragmentValue();
		AITEST_NOT_EQUAL("The premise: the module fragment's value is readable", ValueBefore, static_cast<int32>(INDEX_NONE));

		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		const TArray<const UMassProcessor*> SetupInstances = GetStageInstances(UE::MassEngine::EndOfFrameStageNames::Setup);
		AITEST_EQUAL("The broadcast is expected to add one instance of the late processor to its stage", SetupInstances.Num(), 1);
		AITEST_TRUE("The stage instance is expected to be a runtime copy, not the CDO", SetupInstances[0] != AutoCDO);
		AITEST_TRUE("The stage instance is expected to be initialized on the broadcast, ahead of the pass", SetupInstances[0]->IsInitialized());
		AITEST_EQUAL("The late processor is expected to stay out of the stage it does not declare"
			, GetStageInstances(UE::MassEngine::EndOfFrameStageNames::Apply).Num(), 0);
		AITEST_FALSE("Nothing is expected to be held for the pass", FMassEndOfFrameSubsystemTestAccess::IsPending(*EndOfFrame, AutoCDO));

		AITEST_TRUE("The pass is expected to run", EndOfFrame->SendEndOfFrameUpdates());
		AITEST_EQUAL("The stage's queue is expected to have executed the late processor once", GetModuleFragmentValue(), ValueBefore + 1);

		// announced again, so the broadcast carries a class its stage already runs
		FMassEntitySettingsTestAccess::ForgetProcessorClass(*Settings, AutoClass);
		if (SimulateLateRegistration() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the second notification reports the processor", CountBroadcastsContaining(AutoCDO), 2);
		AITEST_FALSE("The second broadcast is expected to be applied, not held", FMassEndOfFrameSubsystemTestAccess::IsPending(*EndOfFrame, AutoCDO));
		AITEST_TRUE("A class the stage already runs is expected to keep its single instance"
			, GetStageInstances(UE::MassEngine::EndOfFrameStageNames::Setup) == SetupInstances);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_EndOfFrameAppliesLateProcessorOnBroadcast
	, "System.Mass.LateLoadedProcessors.EndOfFrame.AppliesLateProcessorOnBroadcast");

/** A broadcast arriving while the entity manager processes leaves the stages alone and holds the late processor for the next pass, which adds it. */
struct FLateLoad_EndOfFrameHoldsLateProcessorWhileProcessing : FLateLoadEndOfFrameTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpEndOfFrame() == false)
		{
			return false;
		}
		const int32 ValueBefore = GetModuleFragmentValue();
		if (SimulateLateRegistrationWhileProcessing() == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		AITEST_TRUE("The subsystem is expected to hold the processor", FMassEndOfFrameSubsystemTestAccess::IsPending(*EndOfFrame, AutoCDO));
		AITEST_EQUAL("The stage is expected to be left alone while the entity manager processes", CountSetupInstances(), 0);

		AITEST_TRUE("The pass is expected to run", EndOfFrame->SendEndOfFrameUpdates());
		AITEST_EQUAL("The pass is expected to add one instance of the late processor to its stage", CountSetupInstances(), 1);
		AITEST_FALSE("The pass is expected to consume the held processor", FMassEndOfFrameSubsystemTestAccess::IsPending(*EndOfFrame, AutoCDO));
		AITEST_EQUAL("The stage's queue is expected to have executed the late processor once", GetModuleFragmentValue(), ValueBefore + 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_EndOfFrameHoldsLateProcessorWhileProcessing
	, "System.Mass.LateLoadedProcessors.EndOfFrame.HoldsLateProcessorWhileProcessing");

/** A broadcast arriving inside the world's tick holds the late processor as well, until a pass after the tick adds it. */
struct FLateLoad_EndOfFrameHoldsLateProcessorInsideWorldTick : FLateLoadEndOfFrameTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpEndOfFrame() == false)
		{
			return false;
		}
		World->bInTick = true;
		const bool bNotified = SimulateLateRegistration();
		World->bInTick = false;
		if (bNotified == false)
		{
			return false;
		}
		AITEST_EQUAL("The premise: the notification reports the processor", CountBroadcastsContaining(AutoCDO), 1);
		AITEST_TRUE("The subsystem is expected to hold the processor", FMassEndOfFrameSubsystemTestAccess::IsPending(*EndOfFrame, AutoCDO));
		AITEST_EQUAL("The stage is expected to be left alone inside the world's tick", CountSetupInstances(), 0);

		AITEST_TRUE("The pass is expected to run", EndOfFrame->SendEndOfFrameUpdates());
		AITEST_EQUAL("The pass is expected to add one instance of the late processor to its stage", CountSetupInstances(), 1);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_EndOfFrameHoldsLateProcessorInsideWorldTick
	, "System.Mass.LateLoadedProcessors.EndOfFrame.HoldsLateProcessorInsideWorldTick");

/** A module unload between the notification and the pass drops the held processor, so the pass adds nothing of the unloaded module. */
struct FLateLoad_EndOfFrameUnloadDropsHeldProcessor : FLateLoadEndOfFrameTestBase
{
	virtual bool InstantTest() override
	{
		if (SetUpEndOfFrame() == false || SimulateLateRegistrationWhileProcessing() == false)
		{
			return false;
		}
		AITEST_TRUE("The premise: the subsystem holds the processor", FMassEndOfFrameSubsystemTestAccess::IsPending(*EndOfFrame, AutoCDO));
		AITEST_TRUE("The premise: the module's package is Mass-relevant"
			, UnloadingModule::RestoreFodderPackageLedgerRecord(ModulePackage->GetFName()));
		// the base restores the settings' view of the class; this restores the ledger record every sweep drops for the swept package
		ON_SCOPE_EXIT
		{
			UnloadingModule::BroadcastRegisteredFor(UnloadingModule::ModuleName);
			Ledger->NotifyLoadParticipants();
		};

		AITEST_TRUE("The unload broadcast is expected to run", UnloadingModule::BroadcastUnloadFor(FName(UnloadingModule::ScriptPackagePath)));
		AITEST_FALSE("The unload is expected to drop the held processor"
			, FMassEndOfFrameSubsystemTestAccess::IsPending(*EndOfFrame, AutoCDO));
		AITEST_TRUE("The pass is expected to run", EndOfFrame->SendEndOfFrameUpdates());
		AITEST_EQUAL("The pass is expected not to add the unloaded module's processor", CountSetupInstances(), 0);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FLateLoad_EndOfFrameUnloadDropsHeldProcessor, "System.Mass.LateLoadedProcessors.EndOfFrame.UnloadDropsHeldProcessor");

} // namespace FMassLateLoadedProcessorsEndOfFrameTest

UE_ENABLE_OPTIMIZATION_SHIP
