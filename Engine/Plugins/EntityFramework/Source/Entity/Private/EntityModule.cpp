// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Modules/ModuleManager.h"

#include "Engine/NetConnection.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityFrameworkAssetTypes.h"
#include "EntityReplicationUtil.h"
#include "EntityStats.h"
#include "ExecutionEngine.h"
#include "TickEvents.h"
#include "TransformEntityComponent.h"
#include "VerseExecution.h"

#include "Iris/ReplicationSystem/Filtering/NetObjectFilterDefinitions.h"
#include "Iris/ReplicationSystem/NetObjectFactoryRegistry.h"
#include "Iris/ReplicationSystem/NetRefHandle.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"

#include "Net/Iris/ReplicationSystem/EngineReplicationBridge.h"
#include "Net/Iris/ReplicationSystem/ReplicationSystemUtil.h"
#include "NetComponentFactory.h"
#include "NetEntityFactory.h"
#include "VersePredicts.h"

#if WITH_EDITOR
#include "Editor.h"
#endif

class FEntityModule : public IModuleInterface
{
public:

	/** IModuleInterface implementation */
	AUTORTFM_DISABLE virtual void StartupModule() override;
	AUTORTFM_DISABLE virtual void ShutdownModule() override;

	void RegisterPredictsTypes();

private:
	void OnReplicationSystemCreated(UReplicationSystem* RepSystem);
	void OnReplicationSystemDestroyed(UReplicationSystem* RepSystem);
	void RegisterParentRelevancyGridFilter(UReplicationSystem* RepSystem);

	FDelegateHandle RepSysCreatedHandle;
	FDelegateHandle RepSysDestroyedHandle;

#if WITH_EDITOR
	TUniquePtr<UE::SceneGraphAPI::FBatchOperationScope> BatchOperationScope;

	void OnPreWorldGenerationProcess(UWorld* World);
	void OnPostWorldGenerationProcess(UWorld* World);
#endif // WITH_EDITOR
};

IMPLEMENT_MODULE(FEntityModule, Entity);

void FEntityModule::StartupModule()
{
	verse::EntityPrefabAssetReflection::Register();
	UE::Net::FNetObjectFactoryRegistry::RegisterFactory(UNetComponentFactory::StaticClass(), UNetComponentFactory::GetFactoryName());
	UE::Net::FNetObjectFactoryRegistry::RegisterFactory(UNetEntityFactory::StaticClass(), UNetEntityFactory::GetFactoryName());
	RegisterPredictsTypes();
	verse::transform_component::RegisterPredictsTransformReplication();

	RepSysCreatedHandle   = UE::Net::FReplicationSystemFactory::GetReplicationSystemCreatedDelegate().AddRaw(this, &FEntityModule::OnReplicationSystemCreated);
	RepSysDestroyedHandle = UE::Net::FReplicationSystemFactory::GetReplicationSystemDestroyedDelegate().AddRaw(this, &FEntityModule::OnReplicationSystemDestroyed);

	// Catch any ReplicationSystems that were created before this module loaded.
	for (UReplicationSystem* RepSystem : UE::Net::FReplicationSystemFactory::GetAllReplicationSystems())
	{
		if (RepSystem)
		{
			RegisterParentRelevancyGridFilter(RepSystem);
		}
	}

#if WITH_EDITOR
	verse::entity::RegisterClassHandlers();

	FEditorDelegates::OnPreWorldGenerationProcess.AddRaw(this, &FEntityModule::OnPreWorldGenerationProcess);
	FEditorDelegates::OnPostWorldGenerationProcess.AddRaw(this, &FEntityModule::OnPostWorldGenerationProcess);
#endif // WITH_EDITOR

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
	UE::Entity::CSVStats::RegisterCSVWriter();
#endif //#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
}

void FEntityModule::ShutdownModule()
{
	verse::transform_component::UnregisterPredictsTransformReplication();
	UE::Net::FReplicationSystemFactory::GetReplicationSystemCreatedDelegate().Remove(RepSysCreatedHandle);
	UE::Net::FReplicationSystemFactory::GetReplicationSystemDestroyedDelegate().Remove(RepSysDestroyedHandle);
	RepSysCreatedHandle.Reset();
	RepSysDestroyedHandle.Reset();

	UE::Net::FNetObjectFactoryRegistry::UnregisterFactory(UNetEntityFactory::GetFactoryName());
	UE::Net::FNetObjectFactoryRegistry::UnregisterFactory(UNetComponentFactory::GetFactoryName());
	verse::EntityPrefabAssetReflection::Unregister();

#if WITH_EDITOR
	verse::entity::UnregisterClassHandlers();

	FEditorDelegates::OnPreWorldGenerationProcess.RemoveAll(this);
	FEditorDelegates::OnPostWorldGenerationProcess.RemoveAll(this);
#endif // WITH_EDITOR

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
	UE::Entity::CSVStats::UnregisterCSVWriter();
#endif //#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
}

void FEntityModule::OnReplicationSystemCreated(UReplicationSystem* RepSystem)
{
	if (RepSystem != nullptr)
	{
		RegisterParentRelevancyGridFilter(RepSystem);
	}
}

void FEntityModule::OnReplicationSystemDestroyed(UReplicationSystem* /*RepSystem*/)
{
	// The filter is owned by the ReplicationSystem and torn down with it; no work needed here.
}

void FEntityModule::RegisterParentRelevancyGridFilter(UReplicationSystem* RepSystem)
{
	FNetObjectFilterDefinition Definition;
	Definition.FilterName = UE::Net::EntityReplicationUtil::GetSceneGraphParentRelevancyFilterName();
	Definition.ClassName = FName(TEXT("/Script/IrisCore.NetObjectParentRelevancyGridFilter"));
	Definition.ConfigClassName = FName(TEXT("/Script/IrisCore.NetObjectParentRelevancyGridFilterConfig"));

	RepSystem->CreateFilter(Definition);
}

void FEntityModule::RegisterPredictsTypes()
{
	static auto FindReplicationBridge = [](UWorld* World) -> UObjectReplicationBridge*
	{
		check(World);
		if (auto* RepSystem = UE::Net::FReplicationSystemUtil::GetReplicationSystem(World))
		{
			return RepSystem->GetReplicationBridgeAs<UObjectReplicationBridge>();
		}
		return nullptr;
	};

	static auto FindNetRefHandle = [](UObject* Obj, UWorld* World) -> UE::Net::FNetRefHandle
	{
		check(World);
		check(Obj);
		if (UObjectReplicationBridge* Bridge = FindReplicationBridge(World))
		{
			return Bridge->GetReplicatedRefHandle(Obj);
		}
		return UE::Net::FNetRefHandle{};
	};

	static auto GetWorldForEntityOrComponent = [](UObject* Obj) -> UWorld*
	{
		if (verse::entity* Entity = Cast<verse::entity>(Obj))
		{
			return Entity->GetWorld();
		}
		if (verse::component* Component = Cast<verse::component>(Obj))
		{
			return Component->GetWorld();
		}
		return nullptr;
	};

	VersePredicts().WithManagedObjectHandler(TEXT("EntityModule"), [](FVersePredictsManagedObjectHandler& Handler)
	{
		Handler.ServerClaimObject = [](UObject* Obj)
		{
			return Cast<verse::entity>(Obj) || Cast<verse::component>(Obj);
		};

		Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info)
		{
			if (!Obj->IsSupportedForNetworking())
			{
				return;
			}

			UE::Net::FNetRefHandle NetRefHandle;
			if (UWorld* World = GetWorldForEntityOrComponent(Obj))
			{
				NetRefHandle = FindNetRefHandle(Obj, World);
			}
			if (!ensure(NetRefHandle.IsValid()))
			{
				return;
			}

			Info.ManagedID << NetRefHandle;
		};

		Handler.ServerGetIrisRelevancyInfo = [](UObject* Obj) -> FIrisRelevancyInfo
		{
			if (!Obj->IsSupportedForNetworking())
			{
				return {FIrisRelevancyInfo::EStatus::NeverRelevant};
			}
			return {FIrisRelevancyInfo::EStatus::Tracked};
		};

		Handler.ClientFindObjectWithID = [](FVersePredictsManagedObjectClient& Info) -> UObject*
		{
			if (Info.ManagedID.TotalSize() == 0)
			{
				return nullptr;
			}

			UE::Net::FNetRefHandle NetRefHandle;
			Info.ManagedID << NetRefHandle;
			if (!NetRefHandle.IsValid() || !Info.WorldContext)
			{
				return nullptr;
			}

			UWorld* World = Info.WorldContext->GetWorld();
			if (!World)
			{
				return nullptr;
			}

			if (UObjectReplicationBridge* Bridge = FindReplicationBridge(World))
			{
				if (UObject* Obj = Bridge->GetReplicatedObject(NetRefHandle);
					IsValid(Obj))
				{
					return Obj;
				}
			}

			return nullptr;
		};

		Handler.ClientSetObjectID = [](UObject* Obj, FVersePredictsManagedObjectClient& Info)
		{
			if (verse::component* Component = Cast<verse::component>(Obj))
			{
				Component->OnPredictsClientSetObjectID();
			}
		};

		Handler.ClientIsObjectValidWithoutID = [](const UObject* Obj) -> bool
		{
			if (!IsValid(Obj))
			{
				return false;
			}

			const verse::entity* Entity = Cast<verse::entity>(Obj);
			if (!Entity)
			{
				if (const auto* Component = Cast<verse::component>(Obj);
					IsValid(Component))
				{
					Entity = Component->GetEntity();
				}
			}

			return Entity && IsValid(Entity) && Entity->IsInValidState();

			// TODO: predicts-core needs to allow native interop modules (like this one) to
			//       establish a runtime distinction between "is this object valid" vs "is this
			//       object valid *and* can have <predicts> functions called on it". for this
			//       specific module, the "can call <predicts> function" predicate requires the
			//       entity to have a parent + IsSimulating().
		};
	});

	// A world's <predicts> TickEvents subscribers reach clients as Predicts functions in the context of their phase listenable,
	// an object no replication carries, so a client resolves the server's listenable to the same phase of its own tick events.
	// The identity is the phase's tick group, the same six keys on every world, TG_EndFrame for the phase past every group.
	VersePredicts().WithManagedObjectHandler(TEXT("SceneGraph:tick_events_predicts"), [](FVersePredictsManagedObjectHandler& Handler)
	{
		Handler.ServerClaimObject = [](UObject* Obj) -> bool
		{
			const verse::execution_listenable* Listenable = Cast<verse::execution_listenable>(Obj);
			return Listenable != nullptr && Listenable->GetTickEventsGroup().IsSet();
		};

		Handler.ServerGetObjectID = [](UObject* Obj, FVersePredictsManagedObjectServer& Info)
		{
			// Claimed above, so the key is set
			uint8 Key = static_cast<uint8>(CastChecked<verse::execution_listenable>(Obj)->GetTickEventsGroup().GetValue());
			Info.ManagedID << Key;
		};

		// Every client world has the phases, whatever Iris replicates to it
		Handler.ServerGetIrisRelevancyInfo = [](UObject*) -> FIrisRelevancyInfo
		{
			return {FIrisRelevancyInfo::EStatus::AlwaysRelevant};
		};

		Handler.ClientFindObjectWithID = [](FVersePredictsManagedObjectClient& Info) -> UObject*
		{
			uint8 Group = 0;
			Info.ManagedID << Group;

			const verse::tick_events* TickEvents = verse::tick_events::FindForWorld(Info.WorldContext ? Info.WorldContext->GetWorld() : nullptr);
			verse::execution_listenable* Listenable = TickEvents ? TickEvents->GetPhaseListenable(static_cast<ETickingGroup>(Group)) : nullptr;
			return Listenable;
		};

		Handler.ClientIsObjectValidWithoutID = [](const UObject* Obj) -> bool
		{
			return IsValid(Obj);
		};
	});
}

#if WITH_EDITOR
void FEntityModule::OnPreWorldGenerationProcess(UWorld* World)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FEntityModule::OnPreWorldGenerationProcess);

	check(!BatchOperationScope);
	BatchOperationScope = MakeUnique<UE::SceneGraphAPI::FBatchOperationScope>(World);

	// Temporary solution to avoid triggering the BPVM runaway detection when generating large maps with Verse objects.
	FBlueprintCoreDelegates::SetScriptMaximumLoopIterations(MAX_int32);
}

void FEntityModule::OnPostWorldGenerationProcess(UWorld* World)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FEntityModule::OnPostWorldGenerationProcess);

	check(BatchOperationScope);
	check(BatchOperationScope->World == World);
	BatchOperationScope.Reset();

	FBlueprintCoreDelegates::SetScriptMaximumLoopIterations(GEngine->MaximumLoopIterationCount);
}
#endif // WITH_EDITOR
