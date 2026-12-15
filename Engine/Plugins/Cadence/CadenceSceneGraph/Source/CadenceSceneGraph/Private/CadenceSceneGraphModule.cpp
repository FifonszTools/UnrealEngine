// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceVisualDebugger.h"
#include "CadencePossessedInputComponent.h"
#include "CadencePossessedInputSubsystem.h"
#include "CadencePredictsVarStateSource.h"
#include "CadenceSceneGraphSubsystem.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "InputAction.h"
#include "Iris/ReplicationSystem/NetRefHandle.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"
#include "IVersePredictsModule.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Net/Iris/ReplicationSystem/EngineReplicationBridge.h"
#include "Net/Iris/ReplicationSystem/ReplicationSystemUtil.h"
#include "VerseInputEventsBase.h"
#include "VersePredictsTypes.h"
#include "VerseVM/VVMVerseClass.h"

#include "CadenceSceneGraph.gen.ipp"

namespace UE::CadenceSceneGraph::Private
{
	static UObjectReplicationBridge* FindReplicationBridge(UWorld* World)
	{
		UReplicationSystem* RepSystem = World ? UE::Net::FReplicationSystemUtil::GetReplicationSystem(World) : nullptr;
		return RepSystem ? RepSystem->GetReplicationBridgeAs<UObjectReplicationBridge>() : nullptr;
	}

	static UE::Net::FNetRefHandle FindNetRefHandle(UObject* Obj, UWorld* World)
	{
		UObjectReplicationBridge* Bridge = Obj ? FindReplicationBridge(World) : nullptr;
		return Bridge ? Bridge->GetReplicatedRefHandle(Obj) : UE::Net::FNetRefHandle{};
	}

	/** The possessed_input_component Events is outered to (its content scope at construction), or nullptr. */
	static verse::possessed_input_component* ResolveOwningPossessedInput(const UVerseInputEventsBase* Events)
	{
		return Events ? Cast<verse::possessed_input_component>(Events->GetOuter()) : nullptr;
	}

	/** Entity-scoped events: identity = (host possessed_input_component net handle, InputAction path), relevant wherever the host replicates, so observers of another player's entity get its handlers too. */
	static void RegisterPossessedInputPredictsHandler()
	{
		VersePredicts().WithManagedObjectHandler(TEXT("Cadence:possessed_input_events"),
			[](FVersePredictsManagedObjectHandler& Handler)
		{
			Handler.ServerClaimObject = [](UObject* Obj) -> bool
			{
				UVerseInputEventsBase* Events = Cast<UVerseInputEventsBase>(Obj);
				return Events && ResolveOwningPossessedInput(Events) != nullptr;
			};

			Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info)
			{
				UVerseInputEventsBase* Events = CastChecked<UVerseInputEventsBase>(Obj);
				verse::possessed_input_component* Host = ResolveOwningPossessedInput(Events);
				check(Host);

				UE::Net::FNetRefHandle HostHandle = FindNetRefHandle(Host, Host->GetWorld());
				Info.ManagedID << HostHandle;

				const UInputAction* InputAction = Events->GetAssociatedInputAction();
				FString InputActionPath = InputAction ? InputAction->GetPathName() : FString();
				Info.ManagedID << InputActionPath;
			};

			/** Never relevant when no valid host exists; otherwise follow the host's Iris handle and scope. */
			Handler.ServerGetIrisRelevancyInfo = [](UObject* Obj) -> FIrisRelevancyInfo
			{
				UVerseInputEventsBase* Events = Cast<UVerseInputEventsBase>(Obj);
				verse::possessed_input_component* Host = Events ? ResolveOwningPossessedInput(Events) : nullptr;
				if (!IsValid(Host))
				{
					return { FIrisRelevancyInfo::EStatus::NeverRelevant };
				}

				return { FIrisRelevancyInfo::EStatus::Tracked, Host };
			};

			Handler.ClientFindObjectWithID = [](FVersePredictsManagedObjectClient& Info) -> UObject*
			{
				UE::Net::FNetRefHandle HostHandle;
				Info.ManagedID << HostHandle;

				FString InputActionPath;
				Info.ManagedID << InputActionPath;

				UWorld* World = Info.WorldContext ? Info.WorldContext->GetWorld() : nullptr;
				UObjectReplicationBridge* Bridge = FindReplicationBridge(World);
				UCadencePossessedInputSubsystem* Subsystem = World ? World->GetSubsystem<UCadencePossessedInputSubsystem>() : nullptr;
				if (!Bridge || !Subsystem || !HostHandle.IsValid() || InputActionPath.IsEmpty())
				{
					return nullptr;
				}

				verse::possessed_input_component* Host = Cast<verse::possessed_input_component>(Bridge->GetReplicatedObject(HostHandle));
				const UInputAction* InputAction = FindObject<UInputAction>(nullptr, *InputActionPath);
				if (!IsValid(Host) || !IsValid(InputAction))
				{
					return nullptr;
				}

				return Subsystem->GetOrCreateClientEvents(Host, InputAction);
			};

			Handler.ClientIsObjectValidWithoutID = [](const UObject* Obj) -> bool
			{
				const UVerseInputEventsBase* Events = Cast<UVerseInputEventsBase>(Obj);
				return IsValid(Obj) && Events && IsValid(ResolveOwningPossessedInput(Events));
			};
		});
	}
}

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
		UE::CadenceSceneGraph::Private::RegisterPossessedInputPredictsHandler();
		UE::CadenceSceneGraph::Private::InstallPredictsVarsResolver();
#if WITH_CHAOS_VISUAL_DEBUGGER
		UE::CadenceSceneGraph::Private::InstallRecordedVerseInputReader();
#endif
	}

	virtual void ShutdownModule() override
	{
		UE::Cadence::VD::SetPredictsVarsResolver(UE::Cadence::VD::FPredictsVarsResolver());
#if WITH_CHAOS_VISUAL_DEBUGGER
		UE::Cadence::VD::SetRecordedVerseInputReader(UE::Cadence::VD::FRecordedVerseInputReader());
#endif
	}
};

IMPLEMENT_MODULE(FCadenceSceneGraphModule, CadenceSceneGraph)
