// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceClientManager.h"
#include "Cadence/CadenceVisualDebugger.h"
#include "CadencePredictsVarStateSource.h"
#include "CadenceSceneGraphSubsystem.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "IVersePredictsModule.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "VerseNativeCVars.h"
#include "VerseVM/VVMVerseClass.h"

#include "CadenceSceneGraph.gen.ipp"

namespace UE::CadenceSceneGraph::Private
{
	/** Tells the Cadence visual debugger's predicts var records which vars an object's state cache blob holds, which only this module can resolve (it depends on Cadence, not the reverse). */
	static void InstallPredictsVarsResolver()
	{
		UE::Cadence::VD::SetPredictsVarsResolver([](const UObject& Object, TArray<const FProperty*>& OutVars)
		{
			const UVerseClass* VerseClass = Cast<UVerseClass>(Object.GetClass());
			if (VerseClass == nullptr)
			{
				return;
			}
			for (const FProperty* Var : GetCachedPredictsVars(*VerseClass))
			{
				OutVars.Add(Var);
			}
		});
	}

	/** Answers the Cadence managers for the <predicts> payloads, whose frames this module hands to Cadence as the server's progress. */
	static void BindProgressCarried()
	{
		ACadenceClientManager::OnQueryProgressCarried().BindLambda([](TConstArrayView<APlayerController*> ConnectionControllers, double WithinSeconds)
		{
			/** With the cvar off a manager publishes on its own schedule, whatever payloads go. */
			return ::Verse::GPredictsSendEmptyPayloads && ConnectionControllers.ContainsByPredicate([WithinSeconds](const APlayerController* Controller)
			{
				return Controller != nullptr && VersePredicts().ServerSentPayloadWithin(*Controller, WithinSeconds);
			});
		});
	}

#if WITH_CHAOS_VISUAL_DEBUGGER
	/** Tells the Cadence visual debugger's input records what a resim re-raises for a local player without UCadencePlayerInput: the Verse inputs this module's subsystem recorded for the replayed frame. */
	static void InstallRecordedVerseInputReader()
	{
		UE::Cadence::VD::SetRecordedVerseInputReader([](const APlayerController& PC, uint64 Frame, UE::Cadence::VD::FRecordedVerseInputVisitor Visit)
		{
			const UWorld* World = PC.GetWorld();
			if (const UCadenceSceneGraphSubsystem* Subsystem = World ? World->GetSubsystem<UCadenceSceneGraphSubsystem>() : nullptr)
			{
				Subsystem->ForEachRecordedVerseInputForVD(PC, Frame, Visit);
			}
		});
	}
#endif
}

class FCadenceSceneGraphModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		UE::CadenceSceneGraph::Private::InstallPredictsVarsResolver();
		UE::CadenceSceneGraph::Private::BindProgressCarried();
#if WITH_CHAOS_VISUAL_DEBUGGER
		UE::CadenceSceneGraph::Private::InstallRecordedVerseInputReader();
#endif
	}

	virtual void ShutdownModule() override
	{
		ACadenceClientManager::OnQueryProgressCarried().Unbind();
		UE::Cadence::VD::SetPredictsVarsResolver(UE::Cadence::VD::FPredictsVarsResolver());
#if WITH_CHAOS_VISUAL_DEBUGGER
		UE::Cadence::VD::SetRecordedVerseInputReader(UE::Cadence::VD::FRecordedVerseInputReader());
#endif
	}
};

IMPLEMENT_MODULE(FCadenceSceneGraphModule, CadenceSceneGraph)
