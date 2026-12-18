// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Assets/AssetTypes.h"
#include "AsyncPreloadStallSimulator.h"
#include "Component.h"
#include "Entity.h"
#include "EntityPrefab.h"
#include "EntityMassHelper.h"
#include "EntityReplicationTestClasses.h"
#include "EntityReplicationUtil.h"
#include "EntityTestUtils.h"
#include "ExecutionManager.h"
#include "ExecutionTestUtils.h"
#include "LevelEntity.h"
#include "Mass/EntityView.h"
#include "MassCommonFragments.h"
#include "MeshEntityComponent.h"
#include "ReplicationEntityComponent.h"
#include "SceneGraphUtil.h"
#include "SceneGraphNetAPI.h"
#include "SpatialMath/Transform.h"
#include "TransformEntityComponent.h"

#include "Engine/Level.h"
#include "Engine/PackageMapClient.h"

#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"

#include "Misc/AutomationTest.h"

#include "Net/Core/Misc/NetConditionGroupManager.h"
#include "Net/Iris/ReplicationSystem/ReplicationSystemUtil.h"
#include "Net/Subsystems/NetworkSubsystem.h"

#include "Tests/NetTestHelpers.h"

#include "Iris/ReplicationSystem/NetRefHandle.h"
#include "Iris/ReplicationSystem/ObjectReplicationBridge.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER
#include "ActorFactories/ActorFactoryBasicShape.h"
#include "AssetRegistry/AssetData.h"
#include "Components/AssetComponentHelpers.h"
#include "Engine/StaticMesh.h"

#include "IAssetTools.h"
#include "ObjectTools.h"
#include "AssetToolsModule.h"
#include "Modules/ModuleManager.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetRegistry/AssetRegistryModule.h"

namespace FEntityTest
{

static bool bEnableTestMassiveEntityTree = false;
static FAutoConsoleVariableRef CVarEnableTestMassiveEntityTree(TEXT("net.EntityTest.EnableTestMassiveEntityTree"), bEnableTestMassiveEntityTree, TEXT("Enable slow TestMassiveEntityTree"));

//------------------------------------------------------------------------
// Basic replication tests on always relevant dynamic entities
//------------------------------------------------------------------------

BEGIN_DEFINE_SPEC(FEntityReplication_Basic, "SceneGraph.Replication(EditorOnly).Basic", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	struct FTestEntity
	{
		verse::entity* Entity = nullptr;
		verse::replication_component* ReplicationComponent = nullptr;
		verse::test_replication_component* TestComponent = nullptr;
		verse::test_replication_object* TestObject = nullptr;
	};

	FSetupEntityNetTests SetupNetTests;

	FTestEntity ServerEntity;
	FTestEntity ClientEntity;
	uint32 ClientId = 0;
	TSharedPtr<UE::Net::FTestWorlds> TestWorld;

	verse::simulation_entity* ServerSimulation = nullptr;
	verse::simulation_entity* ClientSimulation = nullptr;

	TArray<TUniquePtr<UE::Net::FScopedCVarOverrideInt>> TempCVars;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;

	APawn* ServerPawn = nullptr;

END_DEFINE_SPEC(FEntityReplication_Basic)

void FEntityReplication_Basic::Define()
{
	using namespace UE::Net;

	BeforeEach([this]()
	{
		SetupNetTests.BeforeEach();

		// Set up server World
		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());

		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		// Connect a client
		ClientId = TestWorld->ConnectNewClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		ServerSimulation = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
		ClientSimulation = ASimulationEntity::GetRootSimulationEntity(ClientContext.World);

		// Make sure the client's pawn is at location=zero
		{
			APlayerController* ServerPC = ServerContext.World->GetFirstPlayerController();
			ENTITY_TEST_NOT_NULL(TEXT("PlayerController not found on the server"), ServerPC);
		
			ServerPawn = ServerPC->GetPawn();
			ENTITY_TEST_NOT_NULL(TEXT("Client's pawn not found on the server"), ServerPawn);

			// Move the client's pawn to Zero
			TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));
		}

		// Make an always relevant entity parented to the SimEntity
		{
			ServerEntity.Entity = NewObject<verse::entity>(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Unable to create server entity"), ServerEntity.Entity);

			ServerSimulation->AddEntitiesNative({ ServerEntity.Entity });

			ServerEntity.ReplicationComponent = FEntityAutomationAccess::CreateComponent<verse::replication_component>(ServerEntity.Entity);
			ENTITY_TEST_NOT_NULL(TEXT("Unable to create replication component on the server entity"), ServerEntity.ReplicationComponent);

			ServerEntity.TestComponent = FEntityAutomationAccess::CreateComponent<verse::test_replication_component>(ServerEntity.Entity);
			ENTITY_TEST_NOT_NULL(TEXT("Unable to create test component on the server"), ServerEntity.TestComponent);

			ServerEntity.TestObject = NewObject<verse::test_replication_object>(ServerEntity.Entity);
			ENTITY_TEST_NOT_NULL(TEXT("Unable to create test object on the server entity"), ServerEntity.TestObject);

			UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ServerEntity.Entity, ServerEntity.TestObject);
		}

		// Instantiate the entity on the client
		{
			TestWorld->TickAll();

			ClientEntity.Entity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerEntity.Entity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("Unable to create replication component and get the client entity"), ClientEntity.Entity);

			ClientEntity.ReplicationComponent = ClientEntity.Entity->GetComponentByType<verse::replication_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Unable to get the replication component on the client entity"), ClientEntity.ReplicationComponent);

			ClientEntity.TestComponent = ClientEntity.Entity->GetComponentByType<verse::test_replication_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Unable to get test component on the client entity"), ClientEntity.TestComponent);

			ClientEntity.TestObject = Cast<verse::test_replication_object>(TestWorld->FindReplicatedObjectOnClient(ServerEntity.TestObject, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("Unable to get test object on the client entity"), ClientEntity.TestObject);
		}
	});

	AfterEach([this]()
	{
		if (ServerEntity.Entity)
		{
			ServerEntity.Entity->RemoveFromParent();

			FEntityTestHelpers::RemoveTedsEntityData(ServerEntity.Entity);

			ServerEntity = {};
		}

		if (TestWorld.Get())
		{
			TestWorld->TickAll();
		}

		ClientEntity = {};

		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});

	Describe("Replication API", [this]()
	{
		It("Test IsServerWorld / IsClientWorld", [this]()
		{
			using namespace UE::Net;

			ENTITY_TEST_TRUE(TEXT("Server world entity is considered to be on the server"), EntityReplicationUtil::IsServerWorld(ServerEntity.Entity));

			ENTITY_TEST_FALSE(TEXT("Client world entity is not considered to be on the server"), EntityReplicationUtil::IsServerWorld(ClientEntity.Entity));

			ENTITY_TEST_FALSE(TEXT("Server world entity is not considered to be on the client"), EntityReplicationUtil::IsClientWorld(ServerEntity.Entity));

			ENTITY_TEST_TRUE(TEXT("Client world entity is considered to be on the client"), EntityReplicationUtil::IsClientWorld(ClientEntity.Entity));
		});

		It("Test CanBeReplicated", [this]()
		{
			using namespace UE::Net;

			// Make a default entity
			verse::entity* EmptyEntity = ServerSimulation->CreateEntityNative();

			// It's replicatable by default
			ENTITY_TEST_TRUE(TEXT("Component-less entity is considered replicatable"), EntityReplicationUtil::CanBeReplicated(EmptyEntity));

			// Make another entity and force it to not replicate
			verse::entity* NonReplicatedEntity = NewObject<verse::entity>(ServerContext.World);
			verse::replication_component* RepComp = NonReplicatedEntity->CreateComponentNative<verse::replication_component>();
			RepComp->SetReplicationEnabled(false);

			// Test non-replicated entity
			{
				ServerSimulation->AddEntitiesNative( { NonReplicatedEntity });

				ENTITY_TEST_FALSE(TEXT("Entity with replication disabled is not replicatable"), EntityReplicationUtil::CanBeReplicated(NonReplicatedEntity));
			}

			// Add the default replicatable entity to the non-replicated parent
			{
				NonReplicatedEntity->AddEntitiesNative( { EmptyEntity });

				ENTITY_TEST_FALSE(TEXT("The component-less entity is now not replicatable due to it's parent"), EntityReplicationUtil::CanBeReplicated(EmptyEntity));
			}

			// Remove the default entity and add it back to the SimEntity
			{
				EmptyEntity->RemoveFromParent();

				ServerSimulation->AddEntities({ EmptyEntity });

				ENTITY_TEST_TRUE(TEXT("The default entity should be replicatable again"), EntityReplicationUtil::CanBeReplicated(EmptyEntity));
			}

			// Build a long chain of entities starting with the non-replicated entity as the first parent
			TArray<verse::entity*> EntityChain;
			{
				int32 EntitiesToAdd = 10;
				verse::entity* Parent = NonReplicatedEntity;
				do
				{
					verse::entity* NewEntity = NewObject<verse::entity>(ServerContext.World);
					Parent->AddEntities({NewEntity});
					EntityChain.Add(NewEntity);

					Parent = NewEntity;
					EntitiesToAdd--;
				}
				while (EntitiesToAdd > 0);

				TestWorld->TickAll();

				// Make sure they are all not replicated due to the first parent
				for(verse::entity* Entity : EntityChain)
				{
					ENTITY_TEST_FALSE(TEXT("No entities in the chain are replicated"), EntityReplicationUtil::CanBeReplicated(Entity));
				}
			}

			// Change the parent halfway in the chain.
			int32 MiddleOfChain = EntityChain.Num() / 2;
			{
				verse::entity* EntityToReparent = EntityChain[MiddleOfChain];
				EntityToReparent->RemoveFromParent();

				ServerEntity.Entity->AddEntities({EntityToReparent});

				for(int32 Index=0; Index < EntityChain.Num(); Index++)
				{
					if (Index < MiddleOfChain)
					{
						ENTITY_TEST_FALSE(TEXT("First part of the chain should still not be replicated"), EntityReplicationUtil::CanBeReplicated(EntityChain[Index]));
					}
					else
					{
						ENTITY_TEST_TRUE(TEXT("The rest of the chain should be replicated"), EntityReplicationUtil::CanBeReplicated(EntityChain[Index]));
					}
				}
			}
		});
	});

	Describe("Basic Entity Replication Test", [this]()
	{
		It("Test property replication on component", [this]()
		{
			ServerEntity.TestComponent->VarFloat.Set(9999.0, ServerEntity.TestComponent);

			TestWorld->TickAll();

			ENTITY_TEST_EQUAL(TEXT("Entity component float not replicated correctly"), ClientEntity.TestComponent->VarFloat.Get(), 9999.0);
			ENTITY_TEST_EQUAL(TEXT("Entity component float repcount is not correct"), ClientEntity.TestComponent->OnRepVarFloatCount, 1);
		});

#if !WITH_VERSE_VM
		// TODO(SOL-10474): VerseVM creates no UFunction for a method that takes a struct parameter, so there this RepNotify is never resolved or called. Compile this spec for VerseVM once it does.
		It("RepNotify previous value", [this]()
		{
			const FTransform FirstTransform(FQuat::Identity, FVector(100.0, 0.0, 0.0));
			const FTransform SecondTransform(FQuat(FVector::UpVector, UE_HALF_PI), FVector(300.0, 50.0, 0.0), FVector(2.0));

			ServerEntity.TestComponent->VarTransform.Set(VerseSpatialMath::CreateFromFTransform(FirstTransform), ServerEntity.TestComponent);
			TestWorld->TickAll();
			ENTITY_TEST_EQUAL(TEXT("RepNotify count after the first transform"), ClientEntity.TestComponent->OnRepVarTransformCount, 1);

			ServerEntity.TestComponent->VarTransform.Set(VerseSpatialMath::CreateFromFTransform(SecondTransform), ServerEntity.TestComponent);
			TestWorld->TickAll();
			ENTITY_TEST_EQUAL(TEXT("RepNotify count after the second transform"), ClientEntity.TestComponent->OnRepVarTransformCount, 2);

			const FTransform& PreviousTransform = ClientEntity.TestComponent->OnRepPreviousVarTransform;
			TestTrue(FString::Printf(TEXT("RepNotify received the first transform as the previous value (expected %s, actual %s)"), *FirstTransform.ToString(), *PreviousTransform.ToString()), PreviousTransform.Equals(FirstTransform));
		});
#endif // !WITH_VERSE_VM

		It("Test property replication on subobject", [this]()
		{
			ServerEntity.TestObject->VarFloat.Set(9999.0, ServerEntity.TestObject);

			TestWorld->TickAll();

			ENTITY_TEST_EQUAL(TEXT("Entity subobject not replicated correctly"), ClientEntity.TestObject->VarFloat.Get(), 9999.0);
		});

		It("Test property replication on entity", [this]()
		{
			verse::test_entity_with_variables* ServerEntityWithVar = NewObject<verse::test_entity_with_variables>(ServerContext.World);
			ServerEntityWithVar->CreateComponentNative<verse::replication_component>();

			ServerSimulation->AddEntities({ServerEntityWithVar});

			ServerEntityWithVar->VarInt.Set(0x1111, ServerEntityWithVar);

			TestWorld->TickAll();

			verse::test_entity_with_variables* ClientEntityWithVar = TestWorld->FindReplicatedObjectOnClient(ServerEntityWithVar);

			ENTITY_TEST_NOT_NULL(TEXT("Client entity with var was replicated"), ClientEntityWithVar);

			ENTITY_TEST_TRUE(TEXT("Client entity replicated properties were received"), ClientEntityWithVar->VarInt.Get() == 0x1111);
		});

		It("Test dynamic subobject", [this]()
		{
			// Create a new subobject
			ServerEntity.TestComponent->TestReplicatedSubObject = NewObject<verse::test_replication_object>(ServerEntity.Entity);
			UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ServerEntity.Entity, ServerEntity.TestComponent->TestReplicatedSubObject.Get().GetPtrOrNull()->Get());

			TestWorld->TickAll();

			// See if the subobject was replicated to the client
			verse::test_replication_object* ClientSubObject = ClientEntity.TestComponent->TestReplicatedSubObject.Get().GetPtrOrNull() ? ClientEntity.TestComponent->TestReplicatedSubObject.Get().GetPtrOrNull()->Get() : nullptr;
			ENTITY_TEST_NOT_NULL(TEXT("Dynamic subobject should exist on the client"), ClientSubObject);
			if (!ClientSubObject)
			{
				return;
			}

			ServerEntity.TestComponent->TestReplicatedSubObject.Get().GetValue()->VarFloat.Set(1234.0, ServerEntity.TestComponent->TestReplicatedSubObject.Get().GetValue());

			TestWorld->TickAll();

			ENTITY_TEST_EQUAL(TEXT("Dynamic subobject should replicate it's properties"), ClientSubObject->VarFloat.Get(), 1234.0);
		});

		It("Test entity removal from the scene", [this]()
		{
			ServerEntity.Entity->RemoveFromParent();

			TestWorld->TickAll();

			ENTITY_TEST_FALSE(TEXT("Client entity was not removed from the scene when it should have been"), ClientEntity.TestComponent->IsInScene() == TOptional<EVerseTrue>{EVerseTrue::Value});
		});

		It("Test subentity", [this]()
		{
			verse::entity* ServerSubEntity = NewObject<verse::entity>(ServerContext.World);;

			ServerEntity.Entity->AddEntitiesNative({ ServerSubEntity });
			FEntityAutomationAccess::CreateComponent<verse::replication_component>(ServerSubEntity);
			verse::test_replication_component* ServerSubEntityTestReplicationComponent = FEntityAutomationAccess::CreateComponent<verse::test_replication_component>(ServerSubEntity);
			const double TestValue = 4321.12354;
			ServerSubEntityTestReplicationComponent->VarFloat.Set(TestValue, ServerSubEntityTestReplicationComponent);

			TestWorld->TickAll();

			verse::entity* ClientSubEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerSubEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("Unable to create replication component and get the client subentity"), ClientSubEntity);

			verse::test_replication_component* ClientSubEntityTestReplicationComponent = ClientSubEntity->GetComponentByType<verse::test_replication_component>();
			ENTITY_TEST_EQUAL(TEXT("SubEntity component float not replicated correctly"), ClientSubEntityTestReplicationComponent->VarFloat.Get(), TestValue);

			ENTITY_TEST_EQUAL(TEXT("Client SubEntity should be in the scene"), ClientSubEntityTestReplicationComponent->IsInScene(), ServerSubEntityTestReplicationComponent->IsInScene());

			ServerSubEntity->RemoveFromParent();

			TestWorld->TickAll();

			ENTITY_TEST_EQUAL(TEXT("Client SubEntity should not be in the scene anymore"), ClientSubEntityTestReplicationComponent->IsInScene(), ServerSubEntityTestReplicationComponent->IsInScene());

			ServerEntity.Entity->AddEntitiesNative({ ServerSubEntity });

			TestWorld->TickAll();

			// Retrieve the entity and test_replication_component as the older versions may have been GCd.
			ClientSubEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerSubEntity, ClientId));
			ClientSubEntityTestReplicationComponent = ClientSubEntity->GetComponentByType<verse::test_replication_component>();
			ENTITY_TEST_EQUAL(TEXT("Client SubEntity was not added back to the scene when it should have been"), ClientSubEntityTestReplicationComponent->IsInScene(), ServerSubEntityTestReplicationComponent->IsInScene());

			ServerSubEntityTestReplicationComponent->RemoveFromEntity();

			TestWorld->TickAll();

			ENTITY_TEST_EQUAL(TEXT("Client component was not removed from the scene when it should have been"), ClientSubEntityTestReplicationComponent->IsInScene(), ServerSubEntityTestReplicationComponent->IsInScene());
		});

		It("Test reparenting dynamic entity", [this]()
		{
			verse::entity* NewParentEntity = NewObject<verse::entity>(ServerContext.World, TEXT("NewParent"));
			// Add the new parent to the top dynamic entity
			{
				ServerEntity.Entity->AddEntitiesNative({ NewParentEntity });
				NewParentEntity->GetOrCreateComponentByType<verse::replication_component>();
			}

			// Create the child entity
			verse::entity* ChildEntity = NewObject<verse::entity>(ServerContext.World, TEXT("ChildEntity"));
			verse::test_replication_component* TestComponent = ChildEntity->GetOrCreateComponentByType<verse::test_replication_component>();

			// Add the child entity to the top dynamic entity
			{
				ServerEntity.Entity->AddEntitiesNative({ ChildEntity });
			}

			// Test replication on it
			double VarFloatValue = 1111.f;
			TestComponent->VarFloat.Set(VarFloatValue, TestComponent);

			TestWorld->TickAll();

			// Validate the new parent
			{
				ENTITY_TEST_TRUE(TEXT("NewParent should exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(NewParentEntity, ClientId));
			}

			// Validate child replicated properly
			{
				ENTITY_TEST_TRUE(TEXT("ChildEntity should exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(ChildEntity, ClientId));
				ENTITY_TEST_TRUE(TEXT("ChildEntity::TestComponent should exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(TestComponent, ClientId));
				ENTITY_TEST_EQUAL(TEXT("ChildEntity::TestComponent replicated property should be received"), TestWorld->FindReplicatedObjectOnClient<verse::test_replication_component>(TestComponent, ClientId)->VarFloat.Get(), VarFloatValue);
			}

			// Change to the new parent in a single tick
			{
				ChildEntity->RemoveFromParent();
				NewParentEntity->AddEntitiesNative({ ChildEntity });
			}

			TestWorld->TickAll();

			{
				ENTITY_TEST_TRUE(TEXT("ChildEntity should still exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(ChildEntity, ClientId));
				ENTITY_TEST_TRUE(TEXT("ChildEntity::TestComponent should still exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(TestComponent, ClientId));
				ENTITY_TEST_EQUAL(TEXT("ChildEntity::TestComponent replicated property should be received"), TestWorld->FindReplicatedObjectOnClient<verse::test_replication_component>(TestComponent, ClientId)->VarFloat.Get(), VarFloatValue);
			}
			
			// Try replicating the component again
			{
				VarFloatValue = 2222.f;
				TestComponent->VarFloat.Set(VarFloatValue, TestComponent);

				TestWorld->TickAll();
				ENTITY_TEST_EQUAL(TEXT("ChildEntity::TestComponent replicated property should be received"), TestWorld->FindReplicatedObjectOnClient<verse::test_replication_component>(TestComponent, ClientId)->VarFloat.Get(), VarFloatValue);
			}

			// Validate that it has the right parents
			{
				verse::entity* ClientNewParentEntity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(NewParentEntity, ClientId);
				verse::entity* ClientChildEntity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ChildEntity, ClientId);

				ENTITY_TEST_NOT_NULL(TEXT("ClientNewParentEntity"), ClientNewParentEntity);
				ENTITY_TEST_NOT_NULL(TEXT("ChildChildEntity"), ClientChildEntity);

				verse::entity* ParentEntity = ClientChildEntity->GetParentNative();
				ENTITY_TEST_NOT_NULL(TEXT("ClientParentEntity"), ParentEntity);

				ENTITY_TEST_TRUE(TEXT("GoodParent"), ParentEntity == ClientNewParentEntity);
			}

			// Test a join-in-progress client
			const bool bConnected = TestWorld->CreateAndConnectClient();
			const int32 Client2Id = 1;
			ENTITY_TEST_TRUE(TEXT("Player 2 connected"), bConnected);

			// Make sure the reparented entity on the new client is setup correctly
			{
				verse::entity* Client2ChildEntity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ChildEntity, Client2Id);
				ENTITY_TEST_NOT_NULL(TEXT("Client2 ChildEntity"), Client2ChildEntity);

				ENTITY_TEST_TRUE(TEXT("Client2 ChildEntity::TestComponent should exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(TestComponent, Client2Id));

				ENTITY_TEST_EQUAL(TEXT("Client2 ChildEntity::TestComponent replicated property should be received"), 
					TestWorld->FindReplicatedObjectOnClient<verse::test_replication_component>(TestComponent, Client2Id)->VarFloat.Get(), VarFloatValue);

				verse::entity* Client2Parent = Client2ChildEntity->GetParentNative();
				ENTITY_TEST_NOT_NULL(TEXT("Client2's entity parent exists"), Client2Parent);

				ENTITY_TEST_TRUE(TEXT("Client2's parent is the right one"), Client2Parent == TestWorld->FindReplicatedObjectOnClient<verse::entity>(NewParentEntity, Client2Id));
			}
		});

		It("Test Component-Less Entity Trees", [this]()
		{
			TArray<verse::entity*> ServerTree;
			int32 EntityIndex = INDEX_NONE;

			// Add three layers of component-less entities:
			// SimEntity -> ServerEntity -> EmptyEntity_1 -> EmptyEntity_2 -> EmptyEntity_3

			EntityIndex = ServerTree.Add(NewObject<verse::entity>(ServerContext.World, TEXT("EmptyEntity_1")));
			ServerEntity.Entity->AddEntitiesNative({ ServerTree[EntityIndex] });

			EntityIndex = ServerTree.Add(NewObject<verse::entity>(ServerContext.World, TEXT("EmptyEntity_2")));
			ServerTree[EntityIndex-1]->AddEntitiesNative({ ServerTree[EntityIndex] });

			EntityIndex = ServerTree.Add(NewObject<verse::entity>(ServerContext.World, TEXT("EmptyEntity_3")));
			ServerTree[EntityIndex-1]->AddEntitiesNative({ ServerTree[EntityIndex] });

			// At the last layer add an Entity with a test_component
			EntityIndex = ServerTree.Add(NewObject<verse::entity>(ServerContext.World, TEXT("TestEntity")));
			verse::entity* ServerTestEntity = ServerTree[EntityIndex];
			verse::test_replication_component* ServerTestComponent = ServerTestEntity->CreateComponentNative<verse::test_replication_component>();
			ServerTree[EntityIndex-1]->AddEntitiesNative({ ServerTestEntity });

			TestWorld->TickAll();

			// Make sure all entities exist on the client
			{
				for( verse::entity* Entity : ServerTree )
				{
					ENTITY_TEST_TRUE(TEXT("Component-less Entity should exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(Entity, ClientId));
				}

				ENTITY_TEST_TRUE(TEXT("TestComponent should exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(ServerTestComponent, ClientId));
			}

			// Test component replication
			{
				ServerTestComponent->VarFloat = 6789.0;
				
				TestWorld->TickAll();

				verse::test_replication_component* ClientTestComponent = TestWorld->FindReplicatedObjectOnClient<verse::test_replication_component>(ServerTestComponent, ClientId);

				ENTITY_TEST_TRUE(TEXT("TestComponent should replicate"), ServerTestComponent->VarFloat.Get() == ClientTestComponent->VarFloat.Get());
			}

		});

		It("Test reparenting after delay", [this]()
		{
			// Create the child entity
			verse::entity* ChildEntity = NewObject<verse::entity>(ServerContext.World, TEXT("ChildEntity"));
			verse::test_replication_component* TestComponent = ChildEntity->GetOrCreateComponentByType<verse::test_replication_component>();

			// Add the child entity to the top dynamic entity
			ServerEntity.Entity->AddEntitiesNative( { ChildEntity });

			// Test replication on it
			double VarFloatValue = 1111.f;
			TestComponent->VarFloat.Set(VarFloatValue, TestComponent);

			TestWorld->TickAll();

			// Make sure the entity was replicated
			{
				ENTITY_TEST_TRUE(TEXT("ChildEntity should exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(ChildEntity, ClientId));

				ENTITY_TEST_TRUE(TEXT("ChildEntity::TestComponent should exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(TestComponent, ClientId));

				ENTITY_TEST_EQUAL(TEXT("ChildEntity::TestComponent replicated property should be received"), TestWorld->FindReplicatedObjectOnClient<verse::test_replication_component>(TestComponent, ClientId)->VarFloat.Get(), VarFloatValue);
			}

			// Remove the entity from the simulation and thus the client
			{
				// Cache the netHandle before its unbinded on the server
				const FNetRefHandle NetHandle = ServerContext.IrisRepBridge->GetReplicatedRefHandle(ChildEntity);

				// Make sure its valid
				ENTITY_TEST_TRUE(TEXT("ChildEntity still has a NetRefHandle"), NetHandle.IsValid());

				ENTITY_TEST_TRUE(TEXT("ChildEntity NetRefHandle is bound to the object on the client"), ClientContext.IrisRepBridge->IsReplicatedHandle(NetHandle));

				// Remove the entity from the replication system
				ChildEntity->RemoveFromParent();
				TestWorld->TickAllUntil([&]()
				{
					return ClientContext.IrisRepBridge->IsReplicatedHandle(NetHandle) == false;
				});

				ENTITY_TEST_FALSE(TEXT("ChildEntity NetRefHandle is no longer bound to an object on the client"), ClientContext.IrisRepBridge->IsReplicatedHandle(NetHandle));
			}

			// Add the entity back in the simulation via it's old parent
			{
				ServerEntity.Entity->AddEntitiesNative( { ChildEntity } );

				TestWorld->TickAll();
			}

			// Validate everything
			{
				verse::entity* ClientChild = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ChildEntity, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("ChildEntity should exist again on the client"), ClientChild);

				ENTITY_TEST_TRUE(TEXT("ChildEntity::TestComponent should exist again on the client"), TestWorld->DoesReplicatedObjectExistOnClient(TestComponent, ClientId));

				ENTITY_TEST_EQUAL(TEXT("ChildEntity::TestComponent replicated property should be received again"), TestWorld->FindReplicatedObjectOnClient<verse::test_replication_component>(TestComponent, ClientId)->VarFloat.Get(), VarFloatValue);

				verse::entity* ClientParentOfChild = ClientChild->GetParentNative();
				ENTITY_TEST_NOT_NULL(TEXT("ChildEntity should have a valid parent"), ClientParentOfChild);

				ENTITY_TEST_TRUE(TEXT("ChildEntity on client should have the right parent"), ClientParentOfChild == TestWorld->FindReplicatedObjectOnClient(ChildEntity->GetParentNative(), ClientId));
			}

			// Try replicating the component again
			{
				VarFloatValue = 2222.f;
				TestComponent->VarFloat.Set(VarFloatValue, TestComponent);

				TestWorld->TickAll();

				ENTITY_TEST_EQUAL(TEXT("ChildEntity::TestComponent replicated property should be received"), TestWorld->FindReplicatedObjectOnClient<verse::test_replication_component>(TestComponent, ClientId)->VarFloat.Get(), VarFloatValue);
			}
		});

		It("SubObject added to Entity pre-init", [this]()
		{
			verse::entity* ComponentLessEntity = NewObject<verse::entity>(ServerContext.World);

			verse::test_replication_object* ServerEntitySubObject  = NewObject<verse::test_replication_object>(ComponentLessEntity);
			
			// Adding a subobject causes the entity to become replicated. Same as if it was added a component
			UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ComponentLessEntity, ServerEntitySubObject);

			ServerSimulation->AddEntitiesNative({ComponentLessEntity});

			TestWorld->TickAll();

			ENTITY_TEST_NOT_NULL(TEXT("Replicated entity found"), TestWorld->FindReplicatedObjectOnClient(ComponentLessEntity));

			ENTITY_TEST_NOT_NULL(TEXT("Replicated SubObject found"), TestWorld->FindReplicatedObjectOnClient(ServerEntitySubObject));
		});

		Describe("Test subobject registration", [this]()
		{
			It("Component Creation order", [this]()
			{
				verse::test_entity_creationorder* ServerCreationEntity = NewObject<verse::test_entity_creationorder>(ServerContext.World);

				ServerCreationEntity->CreateComponentNative<verse::test_component_creationorder_first>();
				ServerCreationEntity->CreateComponentNative<verse::test_component_creationorder_second>();
				ServerCreationEntity->CreateComponentNative<verse::test_component_creationorder_third>();

				ServerSimulation->AddEntitiesNative({ServerCreationEntity});

				TestWorld->TickAll();

				auto TestCreationOrder = [&](int32 TestClientId)
				{
					verse::test_entity_creationorder* ClientCreationEntity = TestWorld->FindReplicatedObjectOnClient(ServerCreationEntity, TestClientId);
					ENTITY_TEST_NOT_NULL(TEXT("Found creation entity on the client"), ClientCreationEntity);

					for (int32 ServerIndexOrder = 0; ServerIndexOrder < ServerCreationEntity->SubObjectCreationQueue.Num(); ++ServerIndexOrder)
					{
						const FWeakObjectPtr ServerSubObjectKey = ServerCreationEntity->SubObjectCreationQueue[ServerIndexOrder];

						UObject* ServerSubObject = ServerSubObjectKey.Get();
						ENTITY_TEST_NOT_NULL(TEXT("Server subobject found"), ServerSubObject);

						UObject* ClientSubObject = TestWorld->FindReplicatedObjectOnClient(ServerSubObject, TestClientId);
						ENTITY_TEST_NOT_NULL(TEXT("SubObject is replicated"), ClientSubObject);

						const int32 ClientIndexOrder = ClientCreationEntity->SubObjectCreationQueue.Find(FWeakObjectPtr(ClientSubObject));

						ENTITY_TEST_TRUE(TEXT("Client SubObject found in the creation queue"), ClientIndexOrder != INDEX_NONE);

						ENTITY_TEST_TRUE(TEXT("Client subobject was replicated in the expected order"), ClientIndexOrder == ServerIndexOrder);
					}
				};

				TestCreationOrder(ClientId);

				// Connect a new client
				int32 SecondClientId = TestWorld->ConnectNewClient();

				// Re-arrange the component creation order
				{
					verse::test_component_creationorder_first* ServerComp1 = ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_first>();
					ServerComp1->RemoveFromEntity();

					verse::test_component_creationorder_third* ServerComp3 = ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_third>();
					ServerComp3->RemoveFromEntity();

					// Order will now be: 2-3-1
					{
						verse::component* CreatedComp = ServerCreationEntity->CreateComponentNative<verse::test_component_creationorder_third>();
						ENTITY_TEST_NOT_NULL(TEXT("Recreated component 3"), CreatedComp);
					}
				
					{
						verse::component* CreatedComp = ServerCreationEntity->CreateComponentNative<verse::test_component_creationorder_first>();
						ENTITY_TEST_NOT_NULL(TEXT("Recreated component 1"), CreatedComp);
					}
				}

				TestWorld->TickAll();

				TestCreationOrder(SecondClientId);

				TestCreationOrder(ClientId);

				// Remove and re-add component 2 so it's last in the list
				// Order is now: 3-1-2
				{
					verse::test_component_creationorder_second* ServerComp2 = ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_second>();
					ServerComp2->RemoveFromEntity();

					const bool bWasAdded = ServerCreationEntity->AddComponentsNative({ServerComp2});
					ENTITY_TEST_TRUE(TEXT("Re-added component 2 successfully"), bWasAdded);
				}

				TestWorld->TickAll();

				TestCreationOrder(ClientId);

				TestCreationOrder(SecondClientId);
			});

			It("Components created within a component", [this]()
		   	{
			   verse::test_entity_creationorder* ServerCreationEntity = NewObject<verse::test_entity_creationorder>(ServerContext.World);

			   // The embedded component will create a component in each entity lifetime callback
			   ServerCreationEntity->CreateComponentNative<verse::test_component_creationorder_embedded>();
			   ServerSimulation->AddEntitiesNative({ServerCreationEntity});

			   // Rebuild the server creation order manually because the auto-register code doesn't do it correctly
			   ServerCreationEntity->SubObjectCreationQueue.Reset();
			   {
				   ServerCreationEntity->AddCreatedSubObject(ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_embedded>());
				   ServerCreationEntity->AddCreatedSubObject(ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_embedded>()->StableSubObject);

				   ServerCreationEntity->AddCreatedSubObject(ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_first>());
				   ServerCreationEntity->AddCreatedSubObject(ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_first>()->StableSubObject);

				   ServerCreationEntity->AddCreatedSubObject(ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_second>());
				   ServerCreationEntity->AddCreatedSubObject(ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_second>()->StableSubObject);

				   ServerCreationEntity->AddCreatedSubObject(ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_third>());
				   ServerCreationEntity->AddCreatedSubObject(ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_third>()->StableSubObject);
			   }

			   TestWorld->TickAll();

			   auto TestCreationOrder = [&](int32 TestClientId)
			   {
				   verse::test_entity_creationorder* ClientCreationEntity = TestWorld->FindReplicatedObjectOnClient(ServerCreationEntity, TestClientId);
				   ENTITY_TEST_NOT_NULL(TEXT("Found creation entity on the client"), ClientCreationEntity);

				   for (int32 ServerIndexOrder = 0; ServerIndexOrder < ServerCreationEntity->SubObjectCreationQueue.Num(); ++ServerIndexOrder)
				   {
					   const FWeakObjectPtr ServerSubObjectKey = ServerCreationEntity->SubObjectCreationQueue[ServerIndexOrder];

					   UObject* ServerSubObject = ServerSubObjectKey.Get();
					   ENTITY_TEST_NOT_NULL(TEXT("Server subobject exists"), ServerSubObject);

					   UObject* ClientSubObject = TestWorld->FindReplicatedObjectOnClient(ServerSubObject, TestClientId);
					   ENTITY_TEST_NOT_NULL(TEXT("SubObject is replicated"), ClientSubObject);

					   const int32 ClientIndexOrder = ClientCreationEntity->SubObjectCreationQueue.Find(FWeakObjectPtr(ClientSubObject));

					   ENTITY_TEST_TRUE(TEXT("Client subobject found in creation queue"), ClientIndexOrder != INDEX_NONE);

					   ENTITY_TEST_TRUE(TEXT("Client subobject was replicated in the expected order"), ClientIndexOrder == ServerIndexOrder);
				   }
			   };

			   TestCreationOrder(ClientId);

			   // Connect a new client
			   int32 SecondClientId = TestWorld->ConnectNewClient();

			   // Flip the component creation order
			   {
				   verse::test_component_creationorder_first* ServerComp1 = ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_first>();
				   ServerComp1->RemoveFromEntity();

				   verse::test_component_creationorder_third* ServerComp3 = ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_third>();
				   ServerComp3->RemoveFromEntity();

				   // Order will now be 2-3-1
				   {
					   verse::component* CreatedComp = ServerCreationEntity->CreateComponentNative<verse::test_component_creationorder_third>();
					   ENTITY_TEST_NOT_NULL(TEXT("Recreated component 3"), CreatedComp);
				   }
				
				   {
					   verse::component* CreatedComp = ServerCreationEntity->CreateComponentNative<verse::test_component_creationorder_first>();
					   ENTITY_TEST_NOT_NULL(TEXT("Recreated component 1"), CreatedComp);
				   }
			   }

			   TestWorld->TickAll();

			   TestCreationOrder(SecondClientId);

			   TestCreationOrder(ClientId);

			   // Remove and re-add component 2 so it's last in the list
			   // Order is now: 3-1-2
			   {
				   verse::test_component_creationorder_second* ServerComp2 = ServerCreationEntity->GetComponentByType<verse::test_component_creationorder_second>();
				   ServerComp2->RemoveFromEntity();

				   const bool bWasAdded = ServerCreationEntity->AddComponentsNative({ServerComp2});
				   ENTITY_TEST_TRUE(TEXT("Component 2 was added successfully"), bWasAdded);
			   }

			   TestWorld->TickAll();

			   TestCreationOrder(ClientId);

			   TestCreationOrder(SecondClientId);
		    });
		});
	});

	Describe("Replication Special case Test", [this]()
	{
		// This test covers a special case where we would blow the size of a hugeobject and fail to replicate
		// It is slow since it creates a ton of nested entities and therefore disabled by default.
		It("Test Massive Entity Tree", [this]()
		{
			// Disabled
			if (!bEnableTestMassiveEntityTree)
			{				
				return;
			}

			// We need this enabled for this test to work.
			TGuardConsoleVariable<bool> CVarOverride(TEXT("net.Iris.ScheduleCreationDependenciesFirst"), true);

			TArray<verse::entity*> ServerTree;
			int32 EntityIndex = INDEX_NONE;

			// Add deep hierarchy of entities
			// Enough to blow hugeobject packet limit if using adddependentobject
			const int32 NumLevels = 48;
			const int32 NumEntitiesPerLevel = 512;

			EntityIndex = ServerTree.Add(NewObject<verse::entity>(ServerContext.World));
			ServerEntity.Entity->AddEntitiesNative({ ServerTree[EntityIndex] });

			for (int32 LevelIt = 0; LevelIt < NumLevels; ++LevelIt)
			{
				int32 ParentEntityIndex = EntityIndex;
				for (int32 EntityIt = 0; EntityIt < NumEntitiesPerLevel; ++EntityIt)
				{
					EntityIndex = ServerTree.Add(NewObject<verse::entity>(ServerContext.World));
					verse::test_replication_component* ServerTestComponent = ServerTree[EntityIndex]->CreateComponentNative<verse::test_replication_component>();
					ServerTree[ParentEntityIndex]->AddEntitiesNative({ ServerTree[EntityIndex] });
				}
			}

			// It might take a few frames to get all the data through
			const int32 MaxTickCount = 32;
			bool bSuccess = false;
			TestWorld->TickAllUntil([&]()
			{
				bSuccess = true;
				for (verse::entity* Entity : ServerTree)
				{
					if (!TestWorld->DoesReplicatedObjectExistOnClient(Entity, ClientId))
					{
						bSuccess = false;
						break;
					}
				}

				return bSuccess == true;
			}, MaxTickCount);

			ENTITY_TEST_TRUE(TEXT("All entities should have been created on client"), bSuccess);
		});
	});

	Describe("Replication Component Test", [this]()
	{
		It("Always Relevant property", [this]()
		{
			// Make a spatial entity but flag it always relevant
			verse::entity* ServerAlwaysRelevantEntity = NewObject<verse::entity>(ServerContext.World);
			ServerAlwaysRelevantEntity->CreateComponentNative<verse::transform_component>();

			verse::replication_component* ServerReplicationComponent = ServerAlwaysRelevantEntity->GetOrCreateComponentByType<verse::replication_component>();
			ServerReplicationComponent->SetAlwaysRelevant(true);

			ServerSimulation->AddEntitiesNative({ ServerAlwaysRelevantEntity });

			/* We don't support modifying the always relevant flag once the entity starts replicating for now
			{
				//this ensures and does nothing
				ServerReplicationComponent->SetAlwaysRelevant(false); 
				TestWorld->MovePlayerToLocation(ClientId, FVector(10000.0));
				TestWorld->TickAll();
				// This fails because the entity is still always relevant
				ENTITY_TEST_FALSE(TEXT("Entity should no longer be always relevant"), TestWorld->DoesReplicatedObjectExistOnClient(ServerAlwaysRelevantEntity, ClientId));
			}
			*/

			// Move the pawn way past the normal cull distance of the entity and make sure its still relevant.
			{
				TestWorld->MovePlayerToLocation(ClientId, FVector(10000.0));

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Entity forced to be always relevant should still be relevant"), TestWorld->DoesReplicatedObjectExistOnClient(ServerAlwaysRelevantEntity, ClientId));
			}

			// Now stop replicating the entity
			{
				ServerAlwaysRelevantEntity->RemoveFromParent();

				TestWorld->TickAll();
			
				// Remove it's always relevant flag and add it back
				ServerReplicationComponent->SetAlwaysRelevant(false);

				ServerSimulation->AddEntitiesNative({ ServerAlwaysRelevantEntity });

				TestWorld->TickAll();

				ENTITY_TEST_FALSE(TEXT("Entity should be culled out"), TestWorld->DoesReplicatedObjectExistOnClient(ServerAlwaysRelevantEntity, ClientId));
			}

			// Move back within cull distance range
			{
				TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Entity should be relevant within it's cull distance"), TestWorld->DoesReplicatedObjectExistOnClient(ServerAlwaysRelevantEntity, ClientId));
			}
		});

		It("Dynamic entity and component keep their access level on the client", [this]()
		{
			verse::entity* ServerSubEntity = NewObject<verse::entity>(ServerContext.World);
			ServerEntity.Entity->AddEntitiesNative({ ServerSubEntity }, EVerseAccessLevel::EpicInternal);
			FEntityAutomationAccess::CreateComponent<verse::replication_component>(ServerSubEntity);
			verse::test_replication_component* ServerComponent = FEntityAutomationAccess::CreateComponent<verse::test_replication_component>(ServerSubEntity);
			UE::AccessSpecifier::SetOwningFieldAccessSpecifier(ServerComponent, FVerseAccessSpecifier(EVerseAccessLevel::EpicInternal));

			TestWorld->TickAll();

			verse::entity* ClientSubEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerSubEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("Expecting the dynamic child entity to replicate"), ClientSubEntity);
			if (ClientSubEntity)
			{
				ENTITY_TEST_TRUE(TEXT("Expecting the client child entity to keep the EpicInternal access level"), UE::AccessSpecifier::GetOwningFieldAccessSpecifier(ClientSubEntity).GetAccess().Get(EVerseAccessLevel::Public) == EVerseAccessLevel::EpicInternal);

				verse::test_replication_component* ClientComponent = ClientSubEntity->GetComponentByType<verse::test_replication_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Expecting the dynamic component to replicate"), ClientComponent);
				if (ClientComponent)
				{
					ENTITY_TEST_TRUE(TEXT("Expecting the client component to keep the EpicInternal access level"), UE::AccessSpecifier::GetOwningFieldAccessSpecifier(ClientComponent).GetAccess().Get(EVerseAccessLevel::Public) == EVerseAccessLevel::EpicInternal);
				}
			}

			// Re-adding with a different specifier must reach the client even though the subobjects already replicated once.
			ServerSubEntity->RemoveFromParent();
			UE::AccessSpecifier::SetOwningFieldAccessSpecifier(ServerComponent, FVerseAccessSpecifier(EVerseAccessLevel::Public));
			ServerEntity.Entity->AddEntitiesNative({ ServerSubEntity }, EVerseAccessLevel::Public);
			TestWorld->TickAll();

			ClientSubEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerSubEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("Expecting the re-added child entity to replicate"), ClientSubEntity);
			if (ClientSubEntity)
			{
				ENTITY_TEST_TRUE(TEXT("Expecting the re-added client child entity to be Public"), UE::AccessSpecifier::GetOwningFieldAccessSpecifier(ClientSubEntity).GetAccess().Get(EVerseAccessLevel::Public) == EVerseAccessLevel::Public);

				verse::test_replication_component* ClientComponent = ClientSubEntity->GetComponentByType<verse::test_replication_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Expecting the re-added component to replicate"), ClientComponent);
				if (ClientComponent)
				{
					ENTITY_TEST_TRUE(TEXT("Expecting the re-added client component to be Public"), UE::AccessSpecifier::GetOwningFieldAccessSpecifier(ClientComponent).GetAccess().Get(EVerseAccessLevel::Public) == EVerseAccessLevel::Public);
				}

				// A stable component already exists on the client, so its creation header has to carry the server's access too.
				verse::test_stable_component* ServerStableComponent = ServerSubEntity->CreateComponentNative<verse::test_stable_component>();
				verse::test_stable_component* ClientStableComponent = ClientSubEntity->CreateComponentNative<verse::test_stable_component>();
				UE::AccessSpecifier::SetOwningFieldAccessSpecifier(ServerStableComponent, FVerseAccessSpecifier(EVerseAccessLevel::EpicInternal));
				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Expecting the stable component to bind to the client's existing one"), TestWorld->FindReplicatedObjectOnClient<verse::test_stable_component>(ServerStableComponent, ClientId) == ClientStableComponent);
				ENTITY_TEST_TRUE(TEXT("Expecting the client stable component to take the server's EpicInternal access level"), UE::AccessSpecifier::GetOwningFieldAccessSpecifier(ClientStableComponent).GetAccess().Get(EVerseAccessLevel::Public) == EVerseAccessLevel::EpicInternal);
			}

			ServerSubEntity->RemoveFromParent();
			TestWorld->TickAll();
		});

		It("Dynamic Entity", [this]()
		{
			verse::entity* ServerDynamicEntity = NewObject<verse::entity>(ServerContext.World);

			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerDynamicEntity });

			// Only create a test_component and create it first.
			verse::test_replication_component* ServerTestComponent = FEntityAutomationAccess::CreateComponent<verse::test_replication_component>(ServerDynamicEntity);
			
			TestWorld->TickAll();

			verse::entity* ClientDynamicEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerDynamicEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("ClientEntity should exist on the client"), ClientDynamicEntity);

			// Find the creation order of the replication and test components on the client entity
			{
				
				verse::test_replication_component* ClientTestComponent = ClientDynamicEntity->GetComponentByType<verse::test_replication_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Client test component should exist"), ClientTestComponent);

				int32 TestCompCreationOrder = ClientDynamicEntity->GetComponents().IndexOfByPredicate([ClientTestComponent](const auto& rhs)
				{
					return rhs.Get() == ClientTestComponent;
				});

				ENTITY_TEST_TRUE(TEXT("TestComponent should be created after the replication compoment"), TestCompCreationOrder > 0);
			}

			// Find the creation order of the replication and test components on the client entity
			{
				verse::replication_component* ClientReplicationComponent = ClientDynamicEntity->GetComponentByType<verse::replication_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Client replication component should exist"), ClientReplicationComponent);

				int32 RepCompCreationOrder = ClientDynamicEntity->GetComponents().IndexOfByPredicate([ClientReplicationComponent](const auto& rhs)
				{
					return rhs.Get() == ClientReplicationComponent;
				});

				ENTITY_TEST_EQUAL(TEXT("ReplicationComponent should be first in the component list on the client"), RepCompCreationOrder, 0);
			}

			ServerDynamicEntity->RemoveFromParent();

			TestWorld->TickAll();
		});

		/** Test replicated components that get automatically created on clients before they are officially replicated */
		It("Components created on clients first", [this]()
		{
			verse::entity* ServerDynamicEntity = NewObject<verse::entity>(ServerContext.World);
			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerDynamicEntity });

			ServerDynamicEntity->CreateComponentNative<verse::replication_component>();
			
			TestWorld->TickAll();

			verse::entity* ClientDynamicEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerDynamicEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("ClientDynamicEntity should exist on the client"), ClientDynamicEntity);

			// Create the Init component on the Server
			verse::test_component_dependency_init* ServerInitComponent = ServerDynamicEntity->CreateComponentNative<verse::test_component_dependency_init>();

			// Make sure the Auto component was created by the Init component
			verse::test_component_dependency_auto* ServerAutoComponent = ServerDynamicEntity->GetComponentByType<verse::test_component_dependency_auto>();
			ENTITY_TEST_NOT_NULL(TEXT("Server Auto componnent should exist"), ServerAutoComponent);
			
			// Force create the Auto component on the Client before replication happens
			verse::test_component_dependency_auto* ClientAutoComponent = ClientDynamicEntity->CreateComponentNative<verse::test_component_dependency_auto>();
			
			// Replicate the new components
			TestWorld->TickAll();

			verse::test_component_dependency_init* ClientInitComponent = ClientDynamicEntity->GetComponentByType<verse::test_component_dependency_init>();
			ENTITY_TEST_NOT_NULL(TEXT("ClientDynamicEntity should have an Init component after replication"), ClientInitComponent);

			ENTITY_TEST_TRUE(TEXT("The Client Auto component matches the Server one"), TestWorld->FindReplicatedObjectOnClient(ServerAutoComponent, ClientId) == ClientAutoComponent);

			ENTITY_TEST_TRUE(TEXT("The replicated component pointer should be correct"), ClientInitComponent->GetAutoComponent() == ClientAutoComponent);

			// Now test component property replication
			ServerAutoComponent->SetInt(0xAA);
			ServerInitComponent->SetInt(0xBB);
			TestWorld->TickAll();
			ENTITY_TEST_TRUE(TEXT("Auto component should replicate"), ClientAutoComponent->GetInt() == 0xAA);
			ENTITY_TEST_TRUE(TEXT("Init compoment should replicate"), ClientInitComponent->GetInt() == 0xBB);

			// Test removing the Auto component on the server
			{
				ServerAutoComponent->RemoveFromEntity();

				ENTITY_TEST_NULL(TEXT("Server Auto component is not registered"), ServerDynamicEntity->GetComponentByType<verse::test_component_dependency_auto>());
				ENTITY_TEST_FALSE(TEXT("Server Auto component is not in an entity anymore"), ServerAutoComponent->IsInEntity());

				ENTITY_TEST_NOT_NULL(TEXT("The replicated pointer still references the removed component"), ServerInitComponent->GetAutoComponent());

				ENTITY_TEST_TRUE(TEXT("Server Auto component is still valid"), IsValid(ServerAutoComponent));
			}

			TestWorld->TickAll();

			{
				ENTITY_TEST_NULL(TEXT("Client auto component no longer exists"), ClientDynamicEntity->GetComponentByType<verse::test_component_dependency_auto>());

				ENTITY_TEST_TRUE(TEXT("Client Auto component is invalid or uninitialized"), IsValid(ClientAutoComponent) == false || ClientAutoComponent->IsInitialized().IsSet() == false);

				//Note: we can test the invalid components because we didn't run the GC manually during the TickAll. Their memory is still not freed

				// Note that the replicated pointer is still referencing the removed component.
				ENTITY_TEST_NOT_NULL(TEXT("Client replicated pointer still references the removed component"), ClientInitComponent->GetAutoComponent());

				// It's no longer in an entity
				ENTITY_TEST_FALSE(TEXT("Client component is considered removed"), ClientAutoComponent->IsInEntity());

				// And it no longer points at anything usable
				verse::component* ClientReplicatedAutoComponent = ClientInitComponent->GetAutoComponent();
				ENTITY_TEST_TRUE(TEXT("Client Replicated component is invalid or uninitialized"), IsValid(ClientReplicatedAutoComponent) == false || ClientReplicatedAutoComponent->IsInitialized().IsSet() == false);
			}

			// Now add back the auto component on the server
			{
				ServerDynamicEntity->AddComponentsNative({ ServerAutoComponent });

				TestWorld->TickAll();

				verse::test_component_dependency_auto* ClientNewAutoComponent = TestWorld->FindReplicatedObjectOnClient(ServerAutoComponent);

				ENTITY_TEST_NOT_NULL(TEXT("Client has a new auto component"), ClientNewAutoComponent);

				ENTITY_TEST_TRUE(TEXT("Client entity added the new component"), ClientDynamicEntity->GetComponentByType<verse::test_component_dependency_auto>() == ClientNewAutoComponent);

				ENTITY_TEST_TRUE(TEXT("Client new component is simulating"), ClientNewAutoComponent->IsSimulating().IsSet());

				ENTITY_TEST_TRUE(TEXT("Client component was not mapped to the old invalid one"), ClientNewAutoComponent != ClientAutoComponent);

				ENTITY_TEST_TRUE(TEXT("Client new component received replicated properties"), ClientNewAutoComponent->GetInt() == 0xAA);
			}

			ServerDynamicEntity->RemoveFromParent();
			TestWorld->TickAll();
		});

		It("Component::BeginSimulation Entity spawning (instant)", [this]()
		{
			verse::entity* ServerDynamicEntity = NewObject<verse::entity>(ServerContext.World);

			// Create a test_component and make it create a child entity in it's BeginSimulation
			verse::test_replication_component* ServerTestComponent = FEntityAutomationAccess::CreateComponent<verse::test_replication_component>(ServerDynamicEntity);
			ServerTestComponent->bSpawnEntityInBeginSimulation = true;

			// Start the entity outside relevancy
			verse::transform_component* ServerTransformComponent = FEntityAutomationAccess::CreateComponent<verse::transform_component>(ServerDynamicEntity);
			ServerTransformComponent->SetLocalFTransform(FTransform(FVector(30000.0, 30000.0, 30000.0)));
	
			// Make the entity BeginSimulation
			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerDynamicEntity });

			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("ClientEntity should not be relevant yet"), !TestWorld->DoesReplicatedObjectExistOnClient(ServerDynamicEntity, ClientId));

			// Make the entity relevant now
			ServerTransformComponent->SetLocalFTransform(FTransform(FVector(0.0, 0.0, 0.0)));

			TestWorld->TickAll();

			verse::entity* ClientDynamicEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerDynamicEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("ClientEntity should exist on the client"), ClientDynamicEntity);

			verse::entity* ClientChildEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerTestComponent->SpawnedEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("Spawned child entity should exist on the client"), ClientChildEntity);

			ServerDynamicEntity->RemoveFromParent();

			TestWorld->TickAll();
		});

		It("Component::BeginSimulation Entity spawning (delayed)", [this]()
		{
			// Add the entity to the world with no components to it
			verse::entity* ServerDynamicEntity = NewObject<verse::entity>(ServerContext.World);
			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerDynamicEntity });

			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("ClientEntity should not exist on the client"), !TestWorld->IsServerObjectReplicated(ServerDynamicEntity));

			// Create a test_component and make it create a child entity in it's BeginSimulation
			verse::test_replication_component* ServerTestComponent = NewObject<verse::test_replication_component>(ServerDynamicEntity);
			ServerTestComponent->bSpawnEntityInBeginSimulation = true;

			// Create the replication component
			verse::replication_component* ServerReplicationComponent = NewObject<verse::replication_component>(ServerDynamicEntity);

			// Start the entity out of relevancy radius
			verse::transform_component* ServerTransformComponent = NewObject<verse::transform_component>(ServerDynamicEntity);
			ServerTransformComponent->SetLocalFTransform(FTransform(FVector(30000.0, 30000.0, 30000.0)));

			// Add the components and make them BeginSimulation
			ServerDynamicEntity->AddComponentsNative( {ServerTestComponent, ServerReplicationComponent, ServerTransformComponent} );

			// Put it back into relevancy
			ServerTransformComponent->SetLocalFTransform(FTransform(FVector(0.0, 0.0, 0.0)));
			
			TestWorld->TickAll();

			verse::entity* ClientDynamicEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerDynamicEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("ClientEntity should exist on the client"), ClientDynamicEntity);

			verse::entity* ClientChildEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerTestComponent->SpawnedEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("Spawned child entity should exist on the client"), ClientChildEntity);

			ServerDynamicEntity->RemoveFromParent();

			TestWorld->TickAll();
		});

		It("Component::BeginSimulation is always after StartReplication", [this]()
		{
			// First test is with adding a component when the Entity is already BeginPlay
			{
				verse::entity* DynamicEntity = NewObject<verse::entity>(ServerContext.World);

				// Create a test_component but don't add it yet
				verse::test_replication_component* TestComponent = NewObject<verse::test_replication_component>(DynamicEntity);

				// Test if the entity is replicated inside BeginSimulation
				TestComponent->BeginSimulationCallback = [&](verse::component* TestComponent)
				{
					verse::replication_component* RepComponent = TestComponent->Entity->GetComponentByType<verse::replication_component>();
					ENTITY_TEST_NOT_NULL(TEXT("ReplicationComponent exists"), RepComponent);

					ENTITY_TEST_TRUE(TEXT("Entity is already part of replication world in every BeginSimulation"), TestWorld->IsServerObjectReplicated(TestComponent->Entity));
				};

				// Make the entity BeginSimulation
				ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ DynamicEntity });

				ENTITY_TEST_FALSE(TEXT("Entity without any component is not replicated."), TestWorld->IsServerObjectReplicated(DynamicEntity));

				// Give it it's first component
				DynamicEntity->AddComponentsNative( {TestComponent} );

				// The functor above will trigger and test

				DynamicEntity->RemoveFromParent();
			}

			// Second test is for components added before the Entity is in BeginSimulation
			{
				verse::entity* DynamicEntity = NewObject<verse::entity>(ServerContext.World);

				// Assign it a test_component
				verse::test_replication_component* TestComponent = FEntityAutomationAccess::CreateComponent<verse::test_replication_component>(DynamicEntity);

				TestComponent->BeginSimulationCallback = [&](verse::component* TestComponent)
				{
					verse::replication_component* RepComponent = TestComponent->Entity->GetComponentByType<verse::replication_component>();
					ENTITY_TEST_NOT_NULL(TEXT("ReplicationComponent should already exist"), RepComponent);

					ENTITY_TEST_TRUE(TEXT("Entity is already part of replication world in every BeginSimulation"), TestWorld->IsServerObjectReplicated(TestComponent->Entity));
				};

				// Make the entity BeginSimulation
				ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ DynamicEntity });

				// The functor above will trigger and test

				DynamicEntity->RemoveFromParent();
			}


		});
	
		It("Non-replicated components", [this]()
		{
			// Create an entity without any components
			verse::entity* ServerDynamicEntity = NewObject<verse::entity>(ServerContext.World);
			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerDynamicEntity });

			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("ServerDynamicEntity is simulating"), ServerDynamicEntity->IsSimulating());

			ENTITY_TEST_FALSE(TEXT("ServerDynamicEntity with no components should not be replicated"), TestWorld->IsServerObjectReplicated(ServerDynamicEntity));

			// Give the entity a non-replicated component
			verse::test_not_replicated_component* ServerNotReplicatedComp = ServerDynamicEntity->CreateComponentNative<verse::test_not_replicated_component>();
			
			TestWorld->TickAll();

			ENTITY_TEST_FALSE(TEXT("ServerDynamicEntity with only a non-replicated component should not be replicated"), TestWorld->IsServerObjectReplicated(ServerDynamicEntity));

			// Now give the entity a replication component
			verse::replication_component* ReplicationComponent = ServerDynamicEntity->CreateComponentNative<verse::replication_component>();

			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("ServerDynamicEntity should now be replicated"), TestWorld->IsServerObjectReplicated(ServerDynamicEntity));

			verse::entity* ClientDynamicEntity = TestWorld->FindReplicatedObjectOnClient(ServerDynamicEntity);
			ENTITY_TEST_NOT_NULL(TEXT("ClientDynamicEntity should exist on the client"), ClientDynamicEntity);

			ENTITY_TEST_NULL(TEXT("ClientDynamicEntity should not include a non-replicated component"), ClientDynamicEntity->GetComponentByType<verse::test_not_replicated_component>());

			ENTITY_TEST_NOT_NULL(TEXT("ClientDynamicEntity should have a replicated_component despite that component being not replicated"), ClientDynamicEntity->GetComponentByType<verse::replication_component>());

			ServerDynamicEntity->RemoveFromParent();

			TestWorld->TickAll();
		});
	});

	Describe("Filtering Test", [this]()
	{
		It("Exclusion Group", [this]()
		{
			using namespace UE::Net;

			// Create a dynamic entity
			verse::entity* ServerDynamicEntity = NewObject<verse::entity>(ServerContext.World);
			verse::test_replication_component* ServerTestComponent = FEntityAutomationAccess::CreateComponent<verse::test_replication_component>(ServerDynamicEntity);
			
			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerDynamicEntity });
			ENTITY_TEST_TRUE(TEXT("Dynamic entity should be simulating"), ServerDynamicEntity->IsSimulating());
			
			const FNetRefHandle NetRefHandle = ServerContext.IrisRepBridge->GetReplicatedRefHandle(ServerDynamicEntity);
			ENTITY_TEST_TRUE(TEXT("Dynamic entity should be replicating"), NetRefHandle.IsValid());

			// Add it to the NotReplicated group
			ServerContext.IrisRepSystem->AddToGroup(ServerContext.IrisRepSystem->GetNotReplicatedNetObjectGroup(), NetRefHandle);			

			TestWorld->TickAll();

			// The entity will not be replicated to the client
			ENTITY_TEST_FALSE(TEXT("The entity should not exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(ServerDynamicEntity, ClientId));
			
			ServerDynamicEntity->RemoveFromParent();

			TestWorld->TickAll();
		});

		It("Selectively disable component replication", [this]()
		{
				using namespace UE::Net;

				verse::entity* ServerDynamicEntity = NewObject<verse::entity>(ServerContext.World);

				// Create a test_component which will replicate
				verse::test_replication_component* ServerTestComponent = ServerDynamicEntity->GetOrCreateComponentByType<verse::test_replication_component>();

				// Create a transform_component which will not replicate
				verse::transform_component* ServerTransformComponent = ServerDynamicEntity->GetOrCreateComponentByType<verse::transform_component>();

				// Create a replication_component
				verse::replication_component* ServerReplicationComponent = ServerDynamicEntity->GetOrCreateComponentByType<verse::replication_component>();

				// Start the entity outside relevancy
				ServerTransformComponent->SetLocalFTransform(FTransform(FVector(30000.0, 30000.0, 30000.0)));

				// Make the entity BeginSimulation
				ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerDynamicEntity });

				// Check the transform component is due to replicate automatically
				ENTITY_TEST_TRUE(TEXT("Transform component should be simulating"), ServerTransformComponent->IsSimulating().IsSet());
				FNetRefHandle TransformNetRefHandle = ServerContext.IrisRepBridge->GetReplicatedRefHandle(ServerTransformComponent);
				ENTITY_TEST_TRUE(TEXT("Transform component should be replicating"), TransformNetRefHandle.IsValid());

				// Stop replicating the transform_component
				UE::Net::EntityReplicationUtil::SetSubObjectNetCondition(ServerDynamicEntity, ServerTransformComponent, COND_Never);

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("ClientEntity should not be relevant yet"), !TestWorld->DoesReplicatedObjectExistOnClient(ServerDynamicEntity, ClientId));

				// Make the entity relevant now
				ServerTransformComponent->SetLocalFTransform(FTransform(FVector(0.0, 0.0, 0.0)));

				TestWorld->TickAll();

				// Check entity and test component exist on the client but transform component does not
				verse::entity* ClientDynamicEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerDynamicEntity, ClientId));
				ENTITY_TEST_NOT_NULL(TEXT("ClientEntity should exist on the client"), ClientDynamicEntity);

				verse::test_replication_component* ClientTestComponent = ClientDynamicEntity->GetComponentByType<verse::test_replication_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Spawned test component should exist on the client"), ClientTestComponent);

				verse::transform_component* ClientTransformComponent = ClientDynamicEntity->GetComponentByType<verse::transform_component>();
				ENTITY_TEST_NULL(TEXT("Spawned transform component should not exist on the client"), ClientTransformComponent);

				// Now test adding it back
				UE::Net::EntityReplicationUtil::SetSubObjectNetCondition(ServerDynamicEntity, ServerTransformComponent, COND_None);

				TestWorld->TickAll();

				// Check the transform component now exists on the client and that it's the same one returned by the entity
				ClientTransformComponent = Cast<verse::transform_component>(TestWorld->FindReplicatedObjectOnClient(ServerTransformComponent, ClientId));
				ENTITY_TEST_NOT_NULL(TEXT("Spawned transform component should now exist on the client"), ClientTransformComponent);
				ENTITY_TEST_TRUE(TEXT("Spawned transform component should match the component returned by the entity"), ClientTransformComponent == ClientDynamicEntity->GetComponentByType<verse::transform_component>());

				// Now move the transform on the client and make sure the client's component gets the newly replicated values
				ServerTransformComponent->SetLocalFTransform(FTransform(FVector(999.0, 999.0, 999.0)));

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client's transform component should now be receiving transform updates"), ClientTransformComponent->GetLocalFTransform().GetLocation().Equals(FVector(999.0, 999.0, 999.0)));


				// Now test disabling a stable component's replication
				verse::test_stable_component* ServerStableComponent = ServerDynamicEntity->CreateComponentNative<verse::test_stable_component>();
				verse::test_stable_component* ClientStableComponent = ClientDynamicEntity->CreateComponentNative<verse::test_stable_component>();
				
				TestWorld->TickAll();

				verse::test_stable_component* FoundComponent = TestWorld->FindReplicatedObjectOnClient<verse::test_stable_component>(ServerStableComponent, ClientId);
				ENTITY_TEST_TRUE(TEXT("Stable component should be replicated on the client and should be correctly bound to the original"), FoundComponent && FoundComponent == ClientStableComponent);

				// Check replication is working on stable component
				ServerStableComponent->VarInt.Set(1111, ServerStableComponent);

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Stable component's value should replicate correctly"), ClientStableComponent->VarInt.Get() == 1111);

				// Then disable replication on the stable component
				UE::Net::EntityReplicationUtil::SetSubObjectNetCondition(ServerDynamicEntity, ServerStableComponent, COND_Never);

				// And change the value on the server
				ServerStableComponent->VarInt.Set(2222, ServerStableComponent);

				TestWorld->TickAll();

				// Now check the stable component still exists on the client but that the value is now different
				FoundComponent = ClientDynamicEntity->GetComponentByType<verse::test_stable_component>();
				ENTITY_TEST_TRUE(TEXT("Stable component still exist on the client and should still be the original"), FoundComponent && FoundComponent == ClientStableComponent);
				ENTITY_TEST_TRUE(TEXT("Stable component's value should still be at the old value"), ClientStableComponent->VarInt.Get() == 1111);

				// Now test adding the stable component back
				UE::Net::EntityReplicationUtil::SetSubObjectNetCondition(ServerDynamicEntity, ServerStableComponent, COND_None);

				TestWorld->TickAll();

				// And check if the same stable component still exists on the client and the value is immediately updated
				FoundComponent = ClientDynamicEntity->GetComponentByType<verse::test_stable_component>();
				ENTITY_TEST_TRUE(TEXT("Stable component still exist on the client and should still be the original"), FoundComponent && FoundComponent == ClientStableComponent);
				ENTITY_TEST_TRUE(TEXT("Stable component's value should now be the updated value"), ClientStableComponent->VarInt.Get() == 2222);

				// One more change for good measure
				ServerStableComponent->VarInt.Set(3333, ServerStableComponent);

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Stable component's value should be the updated value"), ClientStableComponent->VarInt.Get() == 3333);
				
				ServerDynamicEntity->RemoveFromParent();
				
				TestWorld->TickAll();
		});
	});

	// This test depends on BasicShapes package but the dependency is not inforced by the EntityFramework plugin.
	// We should look at moving this unit test to another test plugin and making more complex async loading tests at the same time.
	/*
	Describe("AsyncLoading", [this]()
	{
		It("AsyncLoad Client", [this]()
		{
			verse::entity* CubeServerEntity = NewObject<verse::entity>(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Unable to create server entity"), CubeServerEntity);

			verse::simulation_entity* SimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Server simulation entity exists"), SimulationEntity);
			SimulationEntity->AddEntitiesNative({ CubeServerEntity });

			TestWorld->TickAll();
			UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, *UActorFactoryBasicShape::BasicCube.ToString());
			ENTITY_TEST_NOT_NULL("CubeMesh", CubeMesh);
			TSubclassOf<verse::component> CubeMeshComponent = FAssetComponentHelpers::FindAssetComponentChildClassForAssetData(FAssetData(CubeMesh));

			//TODO: Some projects have trouble loading the CubeMesh factory. Need to figure why the BasicShapes are not loaded by default.
			if (CubeMeshComponent.Get() == nullptr)
			{
				FAutomationTestFramework::Get().GetCurrentTest()->AddError(TEXT("Could not load BasicShape class in current project"));
				return;
			}

			ENTITY_TEST_NOT_NULL("CubeComponentClass", CubeMeshComponent.Get());
			ENTITY_TEST_NOT_NULL("CubeMeshComponent", UE::SceneGraphAPI::GetOrCreateComponentByType(CubeServerEntity, CubeMeshComponent));

			SuspendAsyncLoading();
			TestWorld->TickAll();

			verse::entity* CubeClientEntity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(CubeServerEntity, ClientId);
			ENTITY_TEST_NOT_NULL(TEXT("Unable to find client entity"), CubeClientEntity);
			verse::mesh_component* MeshComponent = CubeClientEntity->GetComponentByType<verse::mesh_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Unable to find client entity mesh component"), MeshComponent);
			const bool bLoadIfNotFound = false;
			ENTITY_TEST_NULL(TEXT("Expecting client entity mesh component to be not loaded"), MeshComponent->Mesh->Get(bLoadIfNotFound));

			ResumeAsyncLoading();
			FlushAsyncLoading();
			TestWorld->TickAll();

			ENTITY_TEST_NOT_NULL(TEXT("Expecting client entity mesh component to be loaded"), MeshComponent->Mesh->Get(bLoadIfNotFound));			
		});
	});*/
}

BEGIN_DEFINE_SPEC(FEntityReplication_RootEntities, "SceneGraph.Replication(EditorOnly).Root Entities", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	uint32 ClientId = 0;

	TSharedPtr<UE::Net::FTestWorlds> TestWorld;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;

	verse::simulation_entity* ServerSimulation = nullptr;
	verse::simulation_entity* ClientSimulation = nullptr;

END_DEFINE_SPEC(FEntityReplication_RootEntities)

	void FEntityReplication_RootEntities::Define()
{
	BeforeEach([this]()
	{
		SetupNetTests.BeforeEach();

		// Set up server and client UWorlds. Just need an empty map so we can use Entry.
		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());
		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		// Instrument the client level entity with a scene-add counter at client map load, before
		// the connection completes and the level entity's own creation header can arrive.
		SetupNetTests.SetClientPostLoadMapFunctor([](UWorld* NewClientWorld, int32)
		{
			ALevelEntity* ActorLevelEntity = ALevelEntity::GetLevelEntityActor(NewClientWorld->PersistentLevel);
			verse::level_entity* ClientLevelEntity = CastChecked<verse::level_entity>(ActorLevelEntity->GetLevelEntity());
			ClientLevelEntity->CreateComponentNative<verse::test_scene_counter_component>();
		});

		// Connect a client
		ClientId = TestWorld->ConnectNewClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		ServerSimulation = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
		ClientSimulation = ASimulationEntity::GetRootSimulationEntity(ClientContext.World);
	});

	AfterEach([this]()
	{
		if (TestWorld.Get())
		{
			TestWorld->TickAll();
		}

		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});

	Describe("Level Entities", [this]()
	{
		It("Creation header does not reattach a level entity already correctly parented", [this]()
		{
			ALevelEntity* ServerActorLevelEntity = ALevelEntity::GetLevelEntityActor(ServerContext.World->PersistentLevel);
			ENTITY_TEST_NOT_NULL(TEXT("Server level entity exists"), ServerActorLevelEntity);

			verse::level_entity* ServerLevelEntity = Cast<verse::level_entity>(ServerActorLevelEntity->GetLevelEntity());
			ENTITY_TEST_NOT_NULL(TEXT("Server level_entity exists"), ServerLevelEntity);

			// The precondition for the creation header to carry the parent at all. If this fails, the
			// test is no longer covering the reattach-skip path in UNetEntityFactory::Instantiate.
			ENTITY_TEST_TRUE(TEXT("Server level entity parent differs from its outer"), ServerLevelEntity->GetOuter() != ServerLevelEntity->GetParentNative());

			ALevelEntity* ClientActorLevelEntity = ALevelEntity::GetLevelEntityActor(ClientContext.World->PersistentLevel);
			ENTITY_TEST_NOT_NULL(TEXT("Client level entity exists"), ClientActorLevelEntity);

			verse::level_entity* ClientLevelEntity = Cast<verse::level_entity>(ClientActorLevelEntity->GetLevelEntity());
			ENTITY_TEST_NOT_NULL(TEXT("Client level_entity exists"), ClientLevelEntity);

			// Installed by the post-load-map functor at client map load, before the connection completed.
			verse::test_scene_counter_component* Counter = ClientLevelEntity->GetComponentByType<verse::test_scene_counter_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Client level entity carries the scene-add counter"), Counter);

			TestWorld->TickAll(5);

			{
				verse::level_entity* ClientReplicatedLevelEntity = TestWorld->FindReplicatedObjectOnClient(ServerLevelEntity, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("Client level entity should be replicated"), ClientReplicatedLevelEntity);

				ENTITY_TEST_TRUE(TEXT("The creation header bound to the pre-attached client level entity"), ClientReplicatedLevelEntity == ClientLevelEntity);

				ENTITY_TEST_TRUE(TEXT("Client level entity still parented to the root sim"), ClientLevelEntity->GetParentNative() == ClientSimulation);
				ENTITY_TEST_TRUE(TEXT("Client level entity still simulating"), ClientLevelEntity->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("The creation header never removed the pre-attached level entity from the scene"), Counter->RemovingFromSceneCount == 0);
				ENTITY_TEST_TRUE(TEXT("The creation header never re-added the pre-attached level entity to the scene"), Counter->AddedToSceneCount == 1);
			}
		});

		It("Level Entity reparent Test", [this]()
		{
			ALevelEntity* ServerActorLevelEntity = ALevelEntity::GetLevelEntityActor(ServerContext.World->PersistentLevel);
			ENTITY_TEST_NOT_NULL(TEXT("Server level entity exists"), ServerActorLevelEntity);

			verse::level_entity* ServerLevelEntity = Cast<verse::level_entity>(ServerActorLevelEntity->GetLevelEntity());
			ENTITY_TEST_NOT_NULL(TEXT("Server level_entity exists"), ServerLevelEntity);

			{
				ENTITY_TEST_TRUE(TEXT("Server level entity was parented to the root sim"), ServerLevelEntity->GetParentNative() == ServerSimulation);

				ENTITY_TEST_TRUE(TEXT("Server level entity is stable"), ServerLevelEntity->IsNameStableForNetworking());
			}

			ALevelEntity* ClientActorLevelEntity = ALevelEntity::GetLevelEntityActor(ClientContext.World->PersistentLevel);
			ENTITY_TEST_NOT_NULL(TEXT("Client level entity exists"), ClientActorLevelEntity);

			verse::level_entity* ClientLevelEntity = Cast<verse::level_entity>(ClientActorLevelEntity->GetLevelEntity());
			ENTITY_TEST_NOT_NULL(TEXT("Client level_entity exists"), ClientLevelEntity);

			{
				ENTITY_TEST_TRUE(TEXT("Client level entity was parented to the root sim"), ClientLevelEntity->GetParentNative() == ClientSimulation);

				ENTITY_TEST_TRUE(TEXT("Client level entity is stable"), ClientLevelEntity->IsNameStableForNetworking());
			}

			TestWorld->TickAll();

			{
				ENTITY_TEST_FALSE(TEXT("The Level entity ACTOR does not replicate"), TestWorld->IsServerObjectReplicated(ServerActorLevelEntity));

				ENTITY_TEST_TRUE(TEXT("But the level entity itself should replicate"), TestWorld->IsServerObjectReplicated(ServerLevelEntity));

				verse::level_entity* ClientReplicatedLevelEntity = TestWorld->FindReplicatedObjectOnClient(ServerLevelEntity);
				ENTITY_TEST_NOT_NULL(TEXT("Client level entity should be replicated"), ClientReplicatedLevelEntity);

				ENTITY_TEST_TRUE(TEXT("The initial level entity matches the replicated one"), ClientReplicatedLevelEntity == ClientLevelEntity);

				ENTITY_TEST_TRUE(TEXT("The client level entity held by actor is still the same"), ClientLevelEntity == ClientActorLevelEntity->GetLevelEntity());

				ENTITY_TEST_TRUE(TEXT("The client level entity 'Outer' is still the original actor"), ClientLevelEntity->GetOuter() == ClientActorLevelEntity);

				ENTITY_TEST_TRUE(TEXT("The client level entity 'Parent' is the root simulation"), ClientLevelEntity->GetParentNative() == ClientSimulation);
			}

			// Create a new sub-simulation entity
			verse::simulation_entity* ServerSubSim = NewObject<verse::simulation_entity>(ServerSimulation, TEXT("SubSimulation"));
			ServerSubSim->GetOrCreateComponentByType<verse::replication_component>();

			ServerSimulation->AddEntitiesNative({ServerSubSim});

			TestWorld->TickAll();

			verse::simulation_entity* ClientSubSim = nullptr;
			{
				ClientSubSim = TestWorld->FindReplicatedObjectOnClient(ServerSubSim);
				ENTITY_TEST_NOT_NULL(TEXT("Client sub-sim exists"), ClientSubSim);
			}

			// Re-parent the LevelEntity to the sub-sim
			{
				ServerLevelEntity->RemoveFromParent();

				ENTITY_TEST_FALSE(TEXT("Server level entity no longer simulating"), ServerLevelEntity->IsSimulating());
			
				ServerSubSim->AddEntitiesNative({ServerLevelEntity});

				ENTITY_TEST_TRUE(TEXT("The server reparented level entity 'Parent' is now the sub-simulation"), ServerLevelEntity->GetParentNative() == ServerSubSim);

				ENTITY_TEST_TRUE(TEXT("The server reparented level entity 'Outer' is still the original actor"), ServerLevelEntity->GetOuter() == ServerActorLevelEntity);

				ENTITY_TEST_TRUE(TEXT("The server reparented level entity is still stable"), ServerLevelEntity->IsNameStableForNetworking());
			}

			TestWorld->TickAll(5);

			{
				verse::level_entity* ReparentedLevelEntity = TestWorld->FindReplicatedObjectOnClient(ServerLevelEntity);
				ENTITY_TEST_NOT_NULL(TEXT("The client reparented level entity is stil replicated."), ReparentedLevelEntity);

				ENTITY_TEST_TRUE(TEXT("The client reparented level entity is the same instance as before"), ReparentedLevelEntity == ClientLevelEntity);

				ENTITY_TEST_TRUE(TEXT("The client reparented level entity is still stable"), ClientLevelEntity->IsNameStableForNetworking());

				ENTITY_TEST_TRUE(TEXT("The client reparented level entity 'Parent' is now the sub-simulation"), ClientLevelEntity->GetParentNative() == ClientSubSim);

				ENTITY_TEST_TRUE(TEXT("The client reparented level entity 'Outer' is still the original actor"), ClientLevelEntity->GetOuter() == ClientActorLevelEntity);
			}
		});
	});
}

//------------------------------------------------------------------------
// Basic tests done on (fake) stable entities
//------------------------------------------------------------------------

BEGIN_DEFINE_SPEC(FEntityReplication_BasicStable, "SceneGraph.Replication(EditorOnly)", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	
	FSetupEntityNetTests SetupNetTests;
	TSharedPtr<UE::Net::FTestWorlds> TestWorld;
	uint32 ClientId = 0;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;

	struct FTestEntity
	{
		verse::test_stable_entity* Entity = nullptr;
		verse::test_stable_component* StableComponent = nullptr;
		verse::test_replication_component* DynamicComponent = nullptr;
		verse::transform_component* TransformComponent = nullptr;
	};

	const FName StableEntityName = TEXT("StableEntity");
	const FName StableComponentName = TEXT("StableComponent");

	FTestEntity ServerStableEntity;
	FTestEntity ClientStableEntity;

	// The stable entitiy references for each client. Accessed by their client id.
	TArray<TStrongObjectPtr<verse::test_stable_entity>> ClientsStrongEntity;

	APawn* ServerPawn = nullptr;

	verse::test_stable_entity* GetStableEntityOfClient(uint32 Client)
	{
		return ClientsStrongEntity.IsValidIndex(Client) ? ClientsStrongEntity[Client].Get() : nullptr;
	}

END_DEFINE_SPEC(FEntityReplication_BasicStable)

void FEntityReplication_BasicStable::Define()
{
	BeforeEach([this]()
	{
		SetupNetTests.BeforeEach();

		// Set up server World
		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());
		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		ServerContext = TestWorld->Server.GetTestContext();

		// Change the netdriver relevant timeout from 5secs to 1 frame.
		ServerContext.NetDriver->RelevantTimeout = TestWorld->GetTickDeltaSeconds();

		// Create server stable entity
		{
			ServerStableEntity.Entity = NewObject<verse::test_stable_entity>(ServerContext.World, StableEntityName);
			ServerStableEntity.StableComponent = NewObject<verse::test_stable_component>(ServerStableEntity.Entity, StableComponentName);
			ServerStableEntity.Entity->AddComponents( { ServerStableEntity.StableComponent });
			ServerStableEntity.TransformComponent = ServerStableEntity.Entity->CreateComponentNative<verse::transform_component>(); // not stable
			ServerStableEntity.DynamicComponent = ServerStableEntity.Entity->CreateComponentNative<verse::test_replication_component>();

			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerStableEntity.Entity });
		}

		// Set the client entities to be auto-built before connection finishes
		{
			auto CreateStableEntities = [this](UWorld* NewClientWorld, int32 NewClientId)
			{
				FTestEntity StableEntity;

				// Create the client stable entity
				{
					StableEntity.Entity = NewObject<verse::test_stable_entity>(NewClientWorld, StableEntityName);
					StableEntity.StableComponent = NewObject<verse::test_stable_component>(StableEntity.Entity, StableComponentName);
					StableEntity.Entity->AddComponents( { StableEntity.StableComponent });
			
					ASimulationEntity::GetRootSimulationEntity(NewClientWorld)->AddEntitiesNative( { StableEntity.Entity });
				}

				// Cache the entities of the first client for quicker tests
				if (NewClientId == 0)
				{
					ClientStableEntity = StableEntity;
				}

				ClientsStrongEntity.Insert(TStrongObjectPtr<verse::test_stable_entity>(StableEntity.Entity), NewClientId);
			};
			SetupNetTests.SetClientPostLoadMapFunctor(CreateStableEntities);
		}

		// Connect a client
		ClientId = TestWorld->ConnectNewClient();
		ClientContext = TestWorld->GetClientContext(ClientId);
	
		TestWorld->TickAll();

		// Make sure the client parent entity was correctly bound
		{
			verse::test_stable_entity* FoundEntity = TestWorld->FindReplicatedObjectOnClient<verse::test_stable_entity>(ServerStableEntity.Entity, ClientId);
			ENTITY_TEST_NOT_NULL(TEXT("Stable entity should be replicated on the client"), FoundEntity);

			ENTITY_TEST_TRUE(TEXT("Client ReplicationSystem should bind the stable entity correctly"), FoundEntity == ClientStableEntity.Entity);
			
			
			// Make sure the stable component was correctly bound
			{
				verse::test_stable_component* FoundComponent = TestWorld->FindReplicatedObjectOnClient<verse::test_stable_component>(ServerStableEntity.StableComponent, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("Stable component should be replicated on the client"), FoundComponent);

				ENTITY_TEST_TRUE(TEXT("Client ReplicationSystem should bind the stable component correctly"), FoundComponent == ClientStableEntity.StableComponent);
			}

			// Find the dynamic transform component
			{
				ClientStableEntity.TransformComponent = ClientStableEntity.Entity->GetComponentByType<verse::transform_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Client entity has a transform component"), ClientStableEntity.TransformComponent);

				ENTITY_TEST_TRUE(TEXT("Transform component matches the server one"), ClientStableEntity.TransformComponent == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.TransformComponent, ClientId)); 
			}

			// Find the dynamic test component
			{
				ClientStableEntity.DynamicComponent = ClientStableEntity.Entity->GetComponentByType<verse::test_replication_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Client entity has a dynamic test component"), ClientStableEntity.DynamicComponent);

				ENTITY_TEST_TRUE(TEXT("Dynamic component matches the server one"), ClientStableEntity.DynamicComponent == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.DynamicComponent, ClientId)); 
			}
		}
	});

	AfterEach([this]()
	{

		ClientsStrongEntity.Empty();

		if (ServerStableEntity.Entity)
		{
			ServerStableEntity.Entity->RemoveFromParent();
			FEntityTestHelpers::RemoveTedsEntityData(ServerStableEntity.Entity);
			ServerStableEntity = {};
		}

		if (ClientStableEntity.Entity)
		{
			ClientStableEntity.Entity->RemoveFromParent();
			FEntityTestHelpers::RemoveTedsEntityData(ClientStableEntity.Entity);
			ClientStableEntity = {};
		}

		if (TestWorld.Get())
		{
			TestWorld->TickAll();
		}

		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});

	Describe("Stable Entity", [this]()
	{
		It("Basic replication", [this]()
		{
			using namespace UE::Net;

			// Test property replication
			ServerStableEntity.StableComponent->VarInt.Set(0xAAAA, ServerStableEntity.StableComponent);

			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("Replicated"), ClientStableEntity.StableComponent->VarInt.Get() == 0xAAAA);
		});

		It("Join In Progress", [this]()
		{
			using namespace UE::Net;

			// Make a new client join
			const int32 ClientJIPId = TestWorld->ConnectNewClient();
			UE::Net::FTestWorldInstance::FContext JIPContext = TestWorld->GetClientContext(ClientJIPId);

			TestWorld->TickAll();

			// Test the parent entity
			{
				FTestEntity JIPClientEntity;
				JIPClientEntity.Entity = TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.Entity, ClientJIPId);
				ENTITY_TEST_NOT_NULL(TEXT("JIP Client stable entity exists"), JIPClientEntity.Entity);

				{
					verse::test_stable_entity* FoundStableEntity  = GetStableEntityOfClient(ClientJIPId);
					ENTITY_TEST_NOT_NULL(TEXT("JIP Client stable entity exists"), FoundStableEntity);
					ENTITY_TEST_TRUE(TEXT("JIP Client stable entity is mapped to the correct instance"), JIPClientEntity.Entity == FoundStableEntity);
				}

				ENTITY_TEST_TRUE(TEXT("JIP Client stable entity is simulating"), JIPClientEntity.Entity->IsSimulating());

				JIPClientEntity.StableComponent = TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.StableComponent, ClientJIPId);

				ENTITY_TEST_NOT_NULL(TEXT("JIP Client stable component exists"), JIPClientEntity.StableComponent);

				JIPClientEntity.DynamicComponent = TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.DynamicComponent, ClientJIPId);

				ENTITY_TEST_NOT_NULL(TEXT("JIP Client dynamic component exists"), JIPClientEntity.DynamicComponent);

				JIPClientEntity.TransformComponent = TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.TransformComponent, ClientJIPId);

				ENTITY_TEST_NOT_NULL(TEXT("JIP Client transform component exists"), JIPClientEntity.TransformComponent);
			}
		});

		It("Remove then Join In Progress", [this]()
		{
			using namespace UE::Net;

			// Keep a strong ref on the server entity since a client connecting causes the GC to run
			TStrongObjectPtr<UObject> StrongServerEntity(ServerStableEntity.Entity);

			// Remove the stable entity from the simulation
			{
				ServerStableEntity.Entity->RemoveFromParent();

				ENTITY_TEST_FALSE(TEXT("StableEntity no longer simulating"), ServerStableEntity.Entity->IsSimulating());

				TestWorld->TickAll();

				ENTITY_TEST_FALSE(TEXT("Stable entity no longer simulating on client"), ClientStableEntity.Entity->IsSimulating());
			}

			// Make a new client join
			const int32 ClientJIPId = TestWorld->ConnectNewClient();
			UE::Net::FTestWorldInstance::FContext JIPContext = TestWorld->GetClientContext(ClientJIPId);

			TestWorld->TickAll();

			// Test the parent entity
			{
				FTestEntity JIPClientEntity;
				JIPClientEntity.Entity = GetStableEntityOfClient(ClientJIPId);
				ENTITY_TEST_NOT_NULL(TEXT("JIP Client stable entity should still exist locally"), JIPClientEntity.Entity);

				ENTITY_TEST_FALSE(TEXT("JIP Client stable entity should not be simulating"), JIPClientEntity.Entity->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("JIP Client stable entity is valid"), IsValid(JIPClientEntity.Entity));
			}
		});

		It("Remove then re-add then Join In Progress", [this]()
		{
			using namespace UE::Net;

			// Keep a strong ref on the server entity since a client connecting causes the GC to run
			TStrongObjectPtr<UObject> StrongServerEntity(ServerStableEntity.Entity);

			// Remove the stable entity from the simulation
			{
				ServerStableEntity.Entity->RemoveFromParent();

				ENTITY_TEST_FALSE(TEXT("StableEntity no longer simulating"), ServerStableEntity.Entity->IsSimulating());

				TestWorld->TickAll();

				ENTITY_TEST_FALSE(TEXT("Stable entity no longer simulating on client"), ClientStableEntity.Entity->IsSimulating());
			}

			// Add the stable entity back to the same parent
			{
				ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerStableEntity.Entity});

				TestWorld->TickAll(5);
				
				ENTITY_TEST_TRUE(TEXT("Client entity is simulating again"), ClientStableEntity.Entity->IsSimulating());
			}

			// Make a new client join
			const int32 ClientJIPId = TestWorld->ConnectNewClient();
			UE::Net::FTestWorldInstance::FContext JIPContext = TestWorld->GetClientContext(ClientJIPId);

			TestWorld->TickAll();

			// Test the parent entity
			{
				FTestEntity JIPClientEntity;
				JIPClientEntity.Entity = GetStableEntityOfClient(ClientJIPId);
				ENTITY_TEST_NOT_NULL(TEXT("JIP Client stable entity should still exist locally"), JIPClientEntity.Entity);

				ENTITY_TEST_TRUE(TEXT("JIP Client stable entity should be simulating"), JIPClientEntity.Entity->IsSimulating());

				verse::test_stable_entity* FoundStableEntity = TestWorld->FindReplicatedObjectOnClient( ServerStableEntity.Entity, ClientJIPId);
				ENTITY_TEST_TRUE(TEXT("JIP Client stable entity is bound to the replicated instance"), FoundStableEntity == JIPClientEntity.Entity);
			}
		});

		It("Remove then re-add with latency", [this]()
		{
			using namespace UE::Net;

			// Keep a strong ref on the server entity since a client connecting causes the GC to run
			TStrongObjectPtr<UObject> StrongServerEntity(ServerStableEntity.Entity);

			// Remove the stable entity from the simulation
			{
				ServerStableEntity.Entity->RemoveFromParent();

				ENTITY_TEST_FALSE(TEXT("Server StableEntity no longer simulating"), ServerStableEntity.Entity->IsSimulating());
			
				TestWorld->TickServerAndDelay();
				TestWorld->TickClients();

				// Confirm client didn't remove the entity yet
				ENTITY_TEST_TRUE(TEXT("Client StableEntity is still simulating"), ClientStableEntity.Entity->IsSimulating());
			}

			// Add back the entity to the previous parent on the server
			{
				ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntities({ServerStableEntity.Entity});

				ENTITY_TEST_TRUE(TEXT("Server StableEntity is simulating again"), ServerStableEntity.Entity->IsSimulating());
			}

			// Send the delayed packet + latest update
			{
				TestWorld->TickAll();
			
				// The client will have received the packet with the destroy request
				ENTITY_TEST_FALSE(TEXT("Client StableEntity is no longer simulating"), ClientStableEntity.Entity->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("Client StableEntity is still valid"), IsValid(ClientStableEntity.Entity));
			}

			// Here server will receive confirmation that the object is no longer in scope on the client.
			// He will then ask the client to re-instantiate the object again.
			{
				TestWorld->TickAll();
				
				ENTITY_TEST_TRUE(TEXT("Client StableEntity is simulating again"), ClientStableEntity.Entity->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("Client StableEntity is still valid"), IsValid(ClientStableEntity.Entity));
			}
		});

		It("Remove then re-add with loss", [this]()
		{
			using namespace UE::Net;

			// Keep a strong ref on the server entity since a client connecting causes the GC to run
			TStrongObjectPtr<UObject> StrongServerEntity(ServerStableEntity.Entity);

			// Remove the stable entity from the simulation
			{
				ServerStableEntity.Entity->RemoveFromParent();

				ENTITY_TEST_FALSE(TEXT("Server StableEntity no longer simulating"), ServerStableEntity.Entity->IsSimulating());

				TestWorld->TickServerAndDrop();
				TestWorld->TickClients();

				// Confirm client didn't remove the entity yet
				ENTITY_TEST_TRUE(TEXT("Client StableEntity is still simulating"), ClientStableEntity.Entity->IsSimulating());
			}

			// Add back the entity to the previous parent on the server
			{
				ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntities({ ServerStableEntity.Entity });

				ENTITY_TEST_TRUE(TEXT("Server StableEntity is simulating again"), ServerStableEntity.Entity->IsSimulating());
			}

			// Have the client send an NAK and the server resend missing updates
			{
				TestWorld->TickAll(2);

				// Here the server will never resend the destruction info or a new instantiation request because the object didn't blink out in the client's scope.

				ENTITY_TEST_TRUE(TEXT("Client StableEntity is simulating again"), ClientStableEntity.Entity->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("Client StableEntity is still valid"), IsValid(ClientStableEntity.Entity));
			}
		});

		It("Remove and re-add to the same parent", [this]()
		{
			using namespace UE::Net;

			// Keep a strong ref on the server data before removing it.
			TStrongObjectPtr<UObject> StrongServerEntity(ServerStableEntity.Entity);
			TStrongObjectPtr<UObject> StrongServerStableComponent(ServerStableEntity.StableComponent);
			TStrongObjectPtr<UObject> StrongServerDynamicComponent(ServerStableEntity.DynamicComponent);

			// Keep a weak ref on the client data to test it's validity
			FWeakObjectPtr WeakClientEntity(ClientStableEntity.Entity);
			FWeakObjectPtr WeakClientStableComponent(ClientStableEntity.StableComponent);
			FWeakObjectPtr WeakClientDynamicComponent(ClientStableEntity.DynamicComponent);
		
			// Remove the stable entity from the graph
			{
				ServerStableEntity.Entity->RemoveFromParent();

				TestWorld->TickAllUntil([&]()
				{
					return ClientStableEntity.Entity->IsInitialized() == false;
				});
			}

			// Test server and client inactive status pre-GC
			{
				ENTITY_TEST_FALSE(TEXT("Server entity is not initialized"), ServerStableEntity.Entity->IsInitialized());

				ENTITY_TEST_FALSE(TEXT("Client entity is not initialized"), ClientStableEntity.Entity->IsInitialized());

				ENTITY_TEST_FALSE(TEXT("Server stable component is not initialized"), ServerStableEntity.StableComponent->IsInitialized().IsSet());

				ENTITY_TEST_FALSE(TEXT("Client stable component is not initialized"), ClientStableEntity.StableComponent->IsInitialized().IsSet());

				ENTITY_TEST_FALSE(TEXT("Server dynamic component is not initialized"), ServerStableEntity.DynamicComponent->IsInitialized().IsSet());

				ENTITY_TEST_TRUE(TEXT("Client entity is valid"), WeakClientEntity.IsValid());

				ENTITY_TEST_TRUE(TEXT("Client stable component is valid"), WeakClientStableComponent.IsValid());

				ENTITY_TEST_NULL(TEXT("Client entity does not hold the dynamic component anymore"), ClientStableEntity.Entity->GetComponentByType<verse::transform_component>());
			}

			// Force a GC to destroy dangling UObjects
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			// Test client status post-GC
			{
				ENTITY_TEST_TRUE(TEXT("Client entity is still valid post-GC"), WeakClientEntity.IsValid());

				ENTITY_TEST_TRUE(TEXT("Client stable component is still valid"), WeakClientStableComponent.IsValid());

				ENTITY_TEST_FALSE(TEXT("Client dynamic component is destroyed"), WeakClientDynamicComponent.IsValid());
			}

			// Add the stable entity back into the graph
			{
				ENTITY_TEST_TRUE(TEXT("Server entity is valid"), StrongServerEntity.IsValid());

				ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative( { ServerStableEntity.Entity });

				TestWorld->TickAll();
			}

			// Validate the server and client status
			{
				ENTITY_TEST_TRUE(TEXT("Server entity is initialized"), ServerStableEntity.Entity->IsInitialized());
				ENTITY_TEST_TRUE(TEXT("Server entity is in scene"), ServerStableEntity.Entity->IsInScene());
				ENTITY_TEST_TRUE(TEXT("Server entity is simulating"), ServerStableEntity.Entity->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("Client entity is bound to the correct instance"), ClientStableEntity.Entity == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.Entity, ClientId));

				ENTITY_TEST_TRUE(TEXT("Client entity is simulating"), ClientStableEntity.Entity->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("Server stable component is simulating"), ServerStableEntity.StableComponent->IsSimulating().IsSet());

				ENTITY_TEST_TRUE(TEXT("Client stable component is simulating"), ClientStableEntity.StableComponent->IsSimulating().IsSet());

				ENTITY_TEST_TRUE(TEXT("Client stable component is bound to the correct instance"), ClientStableEntity.StableComponent == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.StableComponent, ClientId));

				ENTITY_TEST_TRUE(TEXT("Server dynamic component is simulating"), ServerStableEntity.TransformComponent->IsSimulating().IsSet());

				// Find the new transform component
				{
					verse::transform_component* NewTransformComponent = ClientStableEntity.Entity->GetComponentByType<verse::transform_component>();
					ENTITY_TEST_NOT_NULL(TEXT("Client transform component exists again"), NewTransformComponent);

					ENTITY_TEST_TRUE(TEXT("Client transform component is simulating"), NewTransformComponent->IsSimulating().IsSet());
					ClientStableEntity.TransformComponent = NewTransformComponent;
				}

				// Find the new dynamic component
				{
					verse::test_replication_component* NewDynamicComponent = ClientStableEntity.Entity->GetComponentByType<verse::test_replication_component>();
					ENTITY_TEST_NOT_NULL(TEXT("Client dynamic component exists again"), NewDynamicComponent);

					ENTITY_TEST_TRUE(TEXT("Client dynamic component is simulating"), NewDynamicComponent->IsSimulating().IsSet());
					ClientStableEntity.DynamicComponent = NewDynamicComponent;
				}
			}
		});

		It("Remove and re-add to a different parent", [this]()
		{
			using namespace UE::Net;

			// Keep a weak ref on the client data to test it's validity
			FWeakObjectPtr WeakClientEntity(ClientStableEntity.Entity);
			FWeakObjectPtr WeakClientStableComponent(ClientStableEntity.StableComponent);
			FWeakObjectPtr WeakClientDynamicComponent(ClientStableEntity.DynamicComponent);
			FWeakObjectPtr WeakClientTransformComponent(ClientStableEntity.TransformComponent);

			// Create a new dynamic entity
			verse::entity* ServerDynamicEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->CreateEntityNative();
			{
				ServerDynamicEntity->CreateComponentNative<verse::transform_component>();

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Dynamic Entity is replicated to the client"), TestWorld->DoesReplicatedObjectExistOnClient(ServerDynamicEntity, ClientId));
			}

			// Give the stable entity a new parent
			{
				ServerStableEntity.Entity->RemoveFromParent();

				ENTITY_TEST_FALSE(TEXT("ServerStableEntity should be uninitialized"), ServerStableEntity.Entity->IsInitialized());

				// Make the entity no longer stable similar to how SetParentInternal would clear the  RF_WasLoaded flag
				ServerStableEntity.Entity->bForceDynamic = true;
				ServerStableEntity.StableComponent->bForceDynamic.Set(true, ServerStableEntity.StableComponent);
				ServerDynamicEntity->AddEntitiesNative({ ServerStableEntity.Entity });

				ENTITY_TEST_TRUE(TEXT("ServerStableENtity is simulating again"), ServerStableEntity.Entity->IsSimulating());

				TestWorld->TickAll();
			}

			// Test the reparented entity
			FTestEntity ClientReparentedEntity;
			{
				ClientReparentedEntity.Entity = TestWorld->FindReplicatedObjectOnClient<verse::test_stable_entity>(ServerStableEntity.Entity, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("Reparented entity is replicated to the client"), ClientReparentedEntity.Entity);

				ENTITY_TEST_TRUE(TEXT("Reparented entity spawned a new object instance"), FWeakObjectPtr(ClientReparentedEntity.Entity) != WeakClientEntity);

				ClientReparentedEntity.StableComponent = TestWorld->FindReplicatedObjectOnClient<verse::test_stable_component>(ServerStableEntity.StableComponent, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("Reparented entity stable component is replicated to the client"), ClientReparentedEntity.StableComponent);

				ENTITY_TEST_TRUE(TEXT("Reparented entity spawned a new stable component"), FWeakObjectPtr(ClientReparentedEntity.StableComponent) != WeakClientStableComponent);

				ClientReparentedEntity.DynamicComponent = TestWorld->FindReplicatedObjectOnClient<verse::test_replication_component>(ServerStableEntity.DynamicComponent, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("Reparented entity dynamic component is replicated to the client"), ClientReparentedEntity.DynamicComponent);

				ENTITY_TEST_TRUE(TEXT("Reparented entity dynamic component is a new object instance"), FWeakObjectPtr(ClientReparentedEntity.DynamicComponent) != WeakClientDynamicComponent);

				ClientReparentedEntity.TransformComponent = TestWorld->FindReplicatedObjectOnClient<verse::transform_component>(ServerStableEntity.TransformComponent, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("Reparented entity transform component is replicated to the client"), ClientReparentedEntity.TransformComponent);

				ENTITY_TEST_TRUE(TEXT("Reparented entity spawned a new transform instance"), FWeakObjectPtr(ClientReparentedEntity.TransformComponent) != WeakClientTransformComponent);
			}
			
		});

		It("Reparent a chain of stable entities", [this]()
		{
			using namespace UE::Net;

			const FName ChildEntityName = TEXT("StableChildEntity");

			// Create another stable child entity under the stable entity
			verse::test_stable_entity* ServerChildEntity = NewObject<verse::test_stable_entity>(ServerStableEntity.Entity, ChildEntityName);
			verse::test_stable_component* ServerChildStableComp = ServerChildEntity->CreateComponentNative<verse::test_stable_component>();
			ServerStableEntity.Entity->AddEntitiesNative({ ServerChildEntity });

			// Create the new stable child entity on the client too
			verse::test_stable_entity* ClientChildEntity = NewObject<verse::test_stable_entity>(ClientStableEntity.Entity, ChildEntityName);
			ClientChildEntity->CreateComponentNative<verse::test_stable_component>();
			ClientStableEntity.Entity->AddEntitiesNative({ ClientChildEntity });

			// Wait for the child to be replicated to the client
			TestWorld->TickAllUntil([&]()
			{
				return TestWorld->DoesReplicatedObjectExistOnClient(ServerChildEntity);
			});

			// Validate the replicated child entity
			{
				verse::test_stable_entity* FoundChildEntity = TestWorld->FindReplicatedObjectOnClient<verse::test_stable_entity>(ServerChildEntity, ClientId);
				
				ENTITY_TEST_NOT_NULL(TEXT("Child entity is initially replicated to client"), FoundChildEntity);
				ENTITY_TEST_TRUE(TEXT("Child entity is bound to the original stable version"), FoundChildEntity == ClientChildEntity);
				ENTITY_TEST_TRUE(TEXT("Child entity is initially simulating on client"), FoundChildEntity->IsSimulating());
			}

			// Keep a weak ref to detect orphaned instances after re-parenting
			FWeakObjectPtr WeakClientChildEntity(ClientChildEntity);

			// Create a dynamic entity to use as the new parent
			verse::entity* ServerDynamicEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->CreateEntityNative();
			ServerDynamicEntity->CreateComponentNative<verse::transform_component>();

			// Reparent the stable entity chain
			{
				ENTITY_TEST_TRUE(TEXT("ServerStableEntity is stable"), ServerStableEntity.Entity->IsNameStableForNetworking());
				ENTITY_TEST_TRUE(TEXT("ServerChildEntity is stable"), ServerChildEntity->IsNameStableForNetworking());

				ServerStableEntity.Entity->RemoveFromParent();

				ServerDynamicEntity->AddEntitiesNative({ ServerStableEntity.Entity });

				ENTITY_TEST_FALSE(TEXT("ServerStableEntity is now dynamic"), ServerStableEntity.Entity->IsNameStableForNetworking());
				ENTITY_TEST_FALSE(TEXT("ServerChildEntity is now dynamic"), ServerChildEntity->IsNameStableForNetworking());
			}

			// Wait for the reparent to be finished on the client
			TestWorld->TickAllUntil([&]()
			{
				const bool bOriginalClientStableDetached = !ClientStableEntity.Entity->IsSimulating() && !ClientChildEntity->IsSimulating();
				const bool bNewClientReplicated = TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.Entity) != nullptr && TestWorld->FindReplicatedObjectOnClient(ServerChildEntity) != nullptr;

				return bOriginalClientStableDetached && bNewClientReplicated;
			});

			// Validate the original stable entities
			{
				ENTITY_TEST_FALSE(TEXT("Original client stable entity is no longer simulating"), ClientStableEntity.Entity->IsSimulating());
				ENTITY_TEST_FALSE(TEXT("Original client child entity is no longer simulating"), ClientChildEntity->IsSimulating());
			}

			verse::entity* ClientStablePostReparent_1 = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerStableEntity.Entity);
			verse::test_stable_entity* ClientChildPostReparent_1 = TestWorld->FindReplicatedObjectOnClient<verse::test_stable_entity>(ServerChildEntity, ClientId);

			// Validate the new client entities
			{
				ENTITY_TEST_NOT_NULL(TEXT("New stable entity is replicated to client"), ClientStablePostReparent_1);
				ENTITY_TEST_NOT_NULL(TEXT("New child entity is replicated to client"), ClientChildPostReparent_1);

				ENTITY_TEST_TRUE(TEXT("New stable entity is simulating"), ClientStablePostReparent_1 && ClientStablePostReparent_1->IsSimulating());
				ENTITY_TEST_TRUE(TEXT("New child entity is simulating"), ClientChildPostReparent_1 && ClientChildPostReparent_1->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("New stable entity differs from the original"), ClientStablePostReparent_1 != ClientStableEntity.Entity);
				ENTITY_TEST_TRUE(TEXT("New child entity differs from the original"), ClientChildPostReparent_1 != ClientChildEntity);

				ENTITY_TEST_TRUE(TEXT("New child entity's parent is the new stable entity"), ClientChildPostReparent_1 && ClientChildPostReparent_1->GetParentNative() == ClientStablePostReparent_1);
			}

			// Reparent back to the original parent
			{
				ServerStableEntity.Entity->RemoveFromParent();

				ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerStableEntity.Entity });
			}

			TestWorld->TickAll();

			// Test the original entities
			{
				ENTITY_TEST_FALSE(TEXT("Original client stable entity is still not simulating"), ClientStableEntity.Entity->IsSimulating());
				ENTITY_TEST_FALSE(TEXT("Original client child entity is still not simulating"), ClientChildEntity->IsSimulating());
			}

			// Test the new entities
			{
				verse::entity* ClientStablePostReparent_2 = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerStableEntity.Entity);
				verse::test_stable_entity* ClientChildPostReparent_2 = TestWorld->FindReplicatedObjectOnClient<verse::test_stable_entity>(ServerChildEntity, ClientId);

				ENTITY_TEST_NOT_NULL(TEXT("Stable entity is replicated to client after second reparent"), ClientStablePostReparent_2);
				ENTITY_TEST_NOT_NULL(TEXT("Child entity is replicated to client after second reparent"), ClientChildPostReparent_2);

				ENTITY_TEST_TRUE(TEXT("Stable entity is simulating after second reparent"), ClientStablePostReparent_2 && ClientStablePostReparent_2->IsSimulating());
				ENTITY_TEST_TRUE(TEXT("Child entity is simulating after second reparent"), ClientChildPostReparent_2 && ClientChildPostReparent_2->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("Stable entity is a different instance than after the previous reparent"), ClientStablePostReparent_2 != ClientStablePostReparent_1);
				ENTITY_TEST_TRUE(TEXT("Child entity is a different instance than after the previous reparent"), ClientChildPostReparent_2 != ClientChildPostReparent_1);

				ENTITY_TEST_TRUE(TEXT("Stable entity is a different instance then the original one"), ClientStablePostReparent_2 != ClientStableEntity.Entity);
				ENTITY_TEST_TRUE(TEXT("Child entity is a different instance than the original one"), ClientChildPostReparent_2 != ClientChildEntity);
			}
		});

		It("Remove and re-add stable component while relevant", [this]()
		{
			using namespace UE::Net;

			// Keep a strong ref on the server components before removing them
			TStrongObjectPtr<UObject> StrongServerStableComponent(ServerStableEntity.StableComponent);
			TStrongObjectPtr<UObject> StrongServerDynamicComponent(ServerStableEntity.DynamicComponent);

			// Keep a weak ref on the client components to validate them.
			FWeakObjectPtr WeakClientStableComponent(ClientStableEntity.StableComponent);
			FWeakObjectPtr WeakClientDynamicComponent(ClientStableEntity.DynamicComponent);

			// Make sure replication is going
			TestWorld->TickAllUntil([&]()
				{
					return TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.Entity, ClientId) != nullptr;
				});

			// Remove the stable and dynamic components on the server
			ServerStableEntity.Entity->RemoveComponentsNative({ ServerStableEntity.StableComponent, ServerStableEntity.DynamicComponent });

			// Force a GC to destroy dangling UObjects
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			// On the server add the same components we had previously removed
			{
				ServerStableEntity.Entity->AddComponentsNative({ ServerStableEntity.StableComponent, ServerStableEntity.DynamicComponent });
			}

			TestWorld->TickAllUntil([this]()
				{
					return TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.DynamicComponent, ClientId) != nullptr
						&& ClientStableEntity.StableComponent->IsSimulating().IsSet();
				});

			// Test the client entity
			{
				// The stable entity be in the world
				ENTITY_TEST_TRUE(TEXT("Client entity should be simulating"), ClientStableEntity.Entity->IsSimulating());
			}

			// Test the client's stable component 
			{
				ENTITY_TEST_TRUE(TEXT("The same client stable component should be simulating again"), ClientStableEntity.StableComponent->IsSimulating().IsSet());

				ENTITY_TEST_TRUE(TEXT("The stable component is correctly binded"), ClientStableEntity.StableComponent == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.StableComponent, ClientId));
			}

			// Test the client's dynamic component
			{
				verse::test_replication_component* NewClientDynamicComponent = ClientStableEntity.Entity->GetComponentByType<verse::test_replication_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Client dynamic component should exist"), NewClientDynamicComponent);

				ENTITY_TEST_TRUE(TEXT("Client dynamic component should be assigned correctly"), NewClientDynamicComponent == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.DynamicComponent, ClientId));

				ENTITY_TEST_TRUE(TEXT("Client dynamic component should be a different object"), FWeakObjectPtr(NewClientDynamicComponent) != WeakClientDynamicComponent);

				ENTITY_TEST_TRUE(TEXT("Client dynamic component should be simulating"), NewClientDynamicComponent->IsSimulating().IsSet());

				ClientStableEntity.DynamicComponent = NewClientDynamicComponent;
			}

		});

		It("Going out of relevancy", [this]()
		{
			using namespace UE::Net;

			// Keep a weak ref on the client data to test it's validity
			FWeakObjectPtr WeakClientEntity(ClientStableEntity.Entity);
			FWeakObjectPtr WeakClientStableComponent(ClientStableEntity.StableComponent);
			TWeakObjectPtr<verse::component> WeakClientDynamicComponent(ClientStableEntity.DynamicComponent);
		
			// Move the pawn away from the entity
			{
				TestWorld->MovePlayerToLocation(ClientId, FVector(10000.0));

				TestWorld->TickAllUntil([&]()
				{
					return ClientStableEntity.Entity->IsInitialized() == false;
				});
			}

			// The client entity should not be initialized but still valid pre-GC
			{
				ENTITY_TEST_FALSE(TEXT("Client entity should no longer be initialized"), ClientStableEntity.Entity->IsInitialized());
				
				ENTITY_TEST_TRUE(TEXT("Server entity should still be initialized"), ServerStableEntity.Entity->IsInitialized());

				ENTITY_TEST_TRUE(TEXT("Client entity is valid"), WeakClientEntity.IsValid());
			}

			// Check the stable and dynamic components pre-GC
			{
				ENTITY_TEST_TRUE(TEXT("Server stable compoments should still be initialized"), ServerStableEntity.StableComponent->IsInitialized().IsSet());

				ENTITY_TEST_TRUE(TEXT("Client stable component is valid"), WeakClientStableComponent.IsValid());

				ENTITY_TEST_FALSE(TEXT("Client stable components should still exist but be uninitialized"), ClientStableEntity.StableComponent->IsInitialized().IsSet());

				ENTITY_TEST_NULL(TEXT("Client stable components should no longer be registered"), ClientStableEntity.Entity->GetComponentByType<verse::test_stable_component>());

				ENTITY_TEST_TRUE(TEXT("Client dynamic component should be invalid or uninitialized"), !WeakClientDynamicComponent.IsValid() || WeakClientDynamicComponent->IsInitialized().IsSet() == false);

				ENTITY_TEST_NULL(TEXT("Client dynamic component should no longer be registered"), ClientStableEntity.Entity->GetComponentByType<verse::test_replication_component>());
			}

			// Force a GC to destroy dangling UObjects
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			// Check the client entity post-GC
			{
				ENTITY_TEST_TRUE(TEXT("Client entity is still valid"), WeakClientEntity.IsValid());

				ENTITY_TEST_TRUE(TEXT("Client stable component is still valid"), WeakClientStableComponent.IsValid());

				ENTITY_TEST_FALSE(TEXT("Client dynamic component should still be destroyed"), WeakClientDynamicComponent.IsValid());
			}

			// Move the pawn back into relevancy range
			{
				TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));

				// Change replicated properties
				ServerStableEntity.StableComponent->VarInt.Set(1111, ServerStableEntity.StableComponent);
				ServerStableEntity.DynamicComponent->VarFloat.Set(9999.0, ServerStableEntity.DynamicComponent);

				TestWorld->TickAll();
			}

			// The stable entity should be back in the world
			{
				ENTITY_TEST_TRUE(TEXT("Client entity should be initialized"), ClientStableEntity.Entity->IsInitialized());
				ENTITY_TEST_TRUE(TEXT("Client entity should be in scene"), ClientStableEntity.Entity->IsInScene());
				ENTITY_TEST_TRUE(TEXT("Client entity should be simulating"), ClientStableEntity.Entity->IsSimulating());
				
				ENTITY_TEST_TRUE(TEXT("Server entity should still be simulating"), ServerStableEntity.Entity->IsSimulating());

				ENTITY_TEST_TRUE(TEXT("Server entity should match the client entity"), ClientStableEntity.Entity == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.Entity, ClientId));
			}

			// Test the stable component
			{
				ENTITY_TEST_TRUE(TEXT("Client stable component should be initialized again"), ClientStableEntity.StableComponent->IsInitialized().IsSet());

				ENTITY_TEST_TRUE(TEXT("Client stable component should be simulating again"), ClientStableEntity.StableComponent->IsSimulating().IsSet());

				ENTITY_TEST_TRUE(TEXT("Client stable component should be the same as before"), ClientStableEntity.StableComponent == ClientStableEntity.Entity->GetComponentByType<verse::test_stable_component>());

				ENTITY_TEST_TRUE(TEXT("Client stable component replication worked"), ClientStableEntity.StableComponent->VarInt.Get() == 1111);
			}

			// Test the dynamic component
			{
				verse::test_replication_component* NewClientDynamicComponent = ClientStableEntity.Entity->GetComponentByType<verse::test_replication_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Client dynamic component should exist"), NewClientDynamicComponent);

				TWeakObjectPtr<verse::component> WeakNewComponent(NewClientDynamicComponent);
				ENTITY_TEST_TRUE(TEXT("Client dynamic component will be a different object"), WeakNewComponent != WeakClientDynamicComponent);

				ClientStableEntity.DynamicComponent = NewClientDynamicComponent;

				ENTITY_TEST_TRUE(TEXT("Client dynamic component will be simulating"), ClientStableEntity.DynamicComponent->IsSimulating().IsSet());

				ENTITY_TEST_TRUE(TEXT("Client dynamic component replication works"), ClientStableEntity.DynamicComponent->VarFloat.Get() == ServerStableEntity.DynamicComponent->VarFloat.Get());
			}
		});

		Describe("Remove components", [this]()
		{
			Describe({" while not relevant", " while not in the graph", " while relevant"}, [this](int32 Iterator)
			{
				It("Test removing components", [this, Iterator]()
				{
					//Test 0: move the player to make the entity not relevant to the client
					//Test 1: remove the entity from the graph to make it not relevant
					//Test 2: keep the entity relevant all the time
					const bool bTeleport = Iterator == 0;
					const bool bAlwaysRelevant = Iterator == 2;

					auto MakeRelevant = [&](bool bMakeRelevant)
					{
						if (bAlwaysRelevant)
						{
							TestWorld->TickAll();
							return;
						}

						if (bTeleport)
						{
							// Move the pawn inside the entity radius
							if (bMakeRelevant)
							{
								TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));
							}
							// Move the pawn away from the entity
							else
							{
								TestWorld->MovePlayerToLocation(ClientId, FVector(10000.0));
							}
						}
						else
						{
							if (bMakeRelevant)
							{
								ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative( { ServerStableEntity.Entity });
							}
							else
							{
								// Remove the entity from it's parent
								ServerStableEntity.Entity->RemoveFromParent();
							}
						}
					};
					
					// Make the entity not relevant to the client
					if (!bAlwaysRelevant)
					{
						MakeRelevant(false);

						TestWorld->TickAllUntil([&]()
						{
							return ClientStableEntity.Entity->IsInitialized() == false;
						});
					
						// The stable entity should not be initialized
					
						ENTITY_TEST_FALSE(TEXT("Client entity should not longer be initialized"), ClientStableEntity.Entity->IsInitialized());
					}

					// Remove the components on the server
					{
						ServerStableEntity.Entity->RemoveComponentsNative(
						{
							ServerStableEntity.StableComponent,
							ServerStableEntity.DynamicComponent,
						});

						ENTITY_TEST_FALSE(TEXT("Server stable component should not be initialized"), ServerStableEntity.StableComponent->IsInitialized().IsSet());

						ENTITY_TEST_FALSE(TEXT("Server dynamic component should not be initialized"), ServerStableEntity.DynamicComponent->IsInitialized().IsSet());
					}

					// Make the entity relevant again
					{
						MakeRelevant(true);

						TestWorld->TickAll();
					}

					// The stable entity should be back in the world
					{
						ENTITY_TEST_TRUE(TEXT("Client entity should be simulating"), ClientStableEntity.Entity->IsSimulating());
				
						ENTITY_TEST_TRUE(TEXT("Server entity should match the client entity"), ClientStableEntity.Entity == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.Entity, ClientId));
					}

					// Make sure the stable component was removed
					{
						ENTITY_TEST_FALSE(TEXT("Client stable component should not be initialized"), ClientStableEntity.StableComponent->IsInitialized().IsSet());

						ENTITY_TEST_NULL(TEXT("Client stable component should not be part of the entity"), ClientStableEntity.Entity->GetComponentByType<verse::test_stable_component>());
					}

					// Make sure the dynamic entity was removed
					{
						ENTITY_TEST_FALSE(TEXT("Client dynamic component should not be initialized"), ClientStableEntity.DynamicComponent->IsInitialized().IsSet());

						ENTITY_TEST_NULL(TEXT("Client dynamic component should not be part of the entity"), ClientStableEntity.Entity->GetComponentByType<verse::test_replication_component>());
					}
				});

				It("Test removing a component then re-adding it later", [this, Iterator]()
				{
					using namespace UE::Net;

					//Test 0: move the player to make the entity not relevant to the client
					//Test 1: remove the entity from the graph to make it not relevant
					//Test 2: keep the entity relevant all the time
					const bool bTeleport = Iterator == 0;
					const bool bAlwaysRelevant = Iterator == 2;

					auto MakeRelevant = [&](bool bMakeRelevant)
					{
						if (bAlwaysRelevant)
						{
							TestWorld->TickAll();
							return;
						}

						if (bTeleport)
						{
							// Move the pawn inside the entity radius
							if (bMakeRelevant)
							{
								TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));
							}
							// Move the pawn away from the entity
							else
							{
								TestWorld->MovePlayerToLocation(ClientId, FVector(10000.0));
							}
						}
						else
						{
							if (bMakeRelevant)
							{
								ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative( { ServerStableEntity.Entity });
							}
							else
							{
								// Remove the entity from it's parent
								ServerStableEntity.Entity->RemoveFromParent();
							}
						}

						if (bMakeRelevant)
						{
							TestWorld->TickAll();
						}
						else
						{
							TestWorld->TickAllUntil([&]()
							{
								return ClientStableEntity.Entity->IsInitialized() == false;
							});
						}
					};

					// Keep a strong ref on the server components before removing them
					TStrongObjectPtr<UObject> StrongServerStableComponent(ServerStableEntity.StableComponent);
					TStrongObjectPtr<UObject> StrongServerDynamicComponent(ServerStableEntity.DynamicComponent);

					// Keep a weak ref on the client components to validate them.
					FWeakObjectPtr WeakClientStableComponent(ClientStableEntity.StableComponent);
					FWeakObjectPtr WeakClientDynamicComponent(ClientStableEntity.DynamicComponent);
		
					// Make the entity not relevant to the client
					if (!bAlwaysRelevant)
					{
						MakeRelevant(false);

						// The client entity should not be initialized
						ENTITY_TEST_FALSE(TEXT("Client entity should no longer be initialized"), ClientStableEntity.Entity->IsInitialized());
					}

					// Remove the stable and dynamic components on the server
					{
						ServerStableEntity.Entity->RemoveComponentsNative( {ServerStableEntity.StableComponent, ServerStableEntity.DynamicComponent} );

						ENTITY_TEST_FALSE(TEXT("Server stable component should not be initialized"), ServerStableEntity.StableComponent->IsInitialized().IsSet());

						ENTITY_TEST_FALSE(TEXT("Server dynamic component should not be initialized"), ServerStableEntity.DynamicComponent->IsInitialized().IsSet());
					}

					// Make the entity relevant again
					MakeRelevant(true);

					// Test the client entity
					{
						// The stable entity should be back in the world
						ENTITY_TEST_TRUE(TEXT("Client entity should be initialized"), ClientStableEntity.Entity->IsSimulating());

						// The client stable component should be removed			
						ENTITY_TEST_FALSE(TEXT("Client stable component should not be initialized"), ClientStableEntity.StableComponent->IsInitialized().IsSet());

						ENTITY_TEST_NULL(TEXT("Client stable component should not be part of the entity"), ClientStableEntity.Entity->GetComponentByType<verse::test_stable_component>());

						// The client dynamic component should also be removed
						ENTITY_TEST_FALSE(TEXT("Client dynamic component should not be initialized"), ClientStableEntity.DynamicComponent->IsInitialized().IsSet());

						ENTITY_TEST_NULL(TEXT("Client dynamic component should not be part of the entity"), ClientStableEntity.Entity->GetComponentByType<verse::test_replication_component>());
					}

					// Force a GC to destroy dangling UObjects
					CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

					// Validate the client references
					{
						ENTITY_TEST_TRUE(TEXT("Client stable component is still valid"), WeakClientStableComponent.IsValid());
						ENTITY_TEST_FALSE(TEXT("Client dynamic component is destroyed"), WeakClientDynamicComponent.IsValid());
					}

					// Make the entity not relevant again
					MakeRelevant(false);

					// On the server add the same components we had previously removed
					{
						ServerStableEntity.Entity->AddComponentsNative( { ServerStableEntity.StableComponent, ServerStableEntity.DynamicComponent });
					}

					// Make the entity relevant
					MakeRelevant(true);

					// Test the client entity
					{
						// The stable entity should be back in the world
						ENTITY_TEST_TRUE(TEXT("Client entity should be simulating"), ClientStableEntity.Entity->IsSimulating());
					}

					// Test the client's stable component 
					{
						ENTITY_TEST_TRUE(TEXT("The same client stable component should be simulating again"), ClientStableEntity.StableComponent->IsSimulating().IsSet());

						ENTITY_TEST_TRUE(TEXT("The stable component is correctly binded"), ClientStableEntity.StableComponent == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.StableComponent, ClientId));
					}

					// Test the client's dynamic component
					{
						verse::test_replication_component* NewClientDynamicComponent = ClientStableEntity.Entity->GetComponentByType<verse::test_replication_component>();
						ENTITY_TEST_NOT_NULL(TEXT("Client dynamic component should exist again"), NewClientDynamicComponent);

						ENTITY_TEST_TRUE(TEXT("Client dynamic component should be assigned correctly"), NewClientDynamicComponent == TestWorld->FindReplicatedObjectOnClient(ServerStableEntity.DynamicComponent, ClientId));

						ENTITY_TEST_TRUE(TEXT("Client dynamic component should be different from before"), NewClientDynamicComponent != WeakClientDynamicComponent);
						
						ENTITY_TEST_TRUE(TEXT("Client dynamic component should be simulating"), NewClientDynamicComponent->IsSimulating().IsSet());

						ClientStableEntity.DynamicComponent = NewClientDynamicComponent;
					}
				});

				It("Test removing a stable component then adding a dynamic component of the same type", [this, Iterator]()
				{
					using namespace UE::Net;

					//Test 0: move the player to make the entity not relevant to the client
					//Test 1: remove the entity from the graph to make it not relevant
					//Test 2: keep the entity relevant all the time
					const bool bTeleport = Iterator == 0;
					const bool bAlwaysRelevant = Iterator == 2;	

					auto MakeRelevant = [&](bool bMakeRelevant)
					{
						if (bAlwaysRelevant)
						{
							TestWorld->TickAll();
							return;
						}

						if (bTeleport)
						{
							// Move the pawn inside the entity radius
							if (bMakeRelevant)
							{
								TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));
							}
							// Move the pawn away from the entity
							else
							{
								TestWorld->MovePlayerToLocation(ClientId, FVector(10000.0));
							}
						}
						else
						{
							if (bMakeRelevant)
							{
								ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative( { ServerStableEntity.Entity });
							}
							else
							{
								// Remove the entity from it's parent
								ServerStableEntity.Entity->RemoveFromParent();
							}
						}

						if (bMakeRelevant)
						{
							TestWorld->TickAll();
						}
						else
						{
							TestWorld->TickAllUntil([&]()
							{
								return ClientStableEntity.Entity->IsInitialized() == false;
							});
						}
					};

					// Keep a strong ref on the server components before removing them
					TStrongObjectPtr<UObject> StrongServerStableComponent(ServerStableEntity.StableComponent);
					TStrongObjectPtr<UObject> StrongServerDynamicComponent(ServerStableEntity.DynamicComponent);

					// Keep a weak ref on the client components to validate them.
					FWeakObjectPtr WeakClientStableComponent(ClientStableEntity.StableComponent);
					FWeakObjectPtr WeakClientDynamicComponent(ClientStableEntity.DynamicComponent);
		
					// Make the entity not relevant to the client
					if (!bAlwaysRelevant)
					{
						MakeRelevant(false);

						// The client entity should not be initialized
						ENTITY_TEST_FALSE(TEXT("Client entity should no longer be initialized"), ClientStableEntity.Entity->IsInitialized());
					}

					// Remove the stable and dynamic components on the server
					{
						ServerStableEntity.Entity->RemoveComponentsNative( {ServerStableEntity.StableComponent, ServerStableEntity.DynamicComponent} );

						ENTITY_TEST_FALSE(TEXT("Server stable component should not be initialized"), ServerStableEntity.StableComponent->IsInitialized().IsSet());

						ENTITY_TEST_FALSE(TEXT("Server dynamic component should not be initialized"), ServerStableEntity.DynamicComponent->IsInitialized().IsSet());
					}

					// Make the entity relevant again
					MakeRelevant(true);

					// Test the client entity
					{
						// The stable entity should be back in the world
						ENTITY_TEST_TRUE(TEXT("Client entity should be initialized"), ClientStableEntity.Entity->IsSimulating());

						// The client stable component should be removed			
						ENTITY_TEST_FALSE(TEXT("Client stable component should not be initialized"), ClientStableEntity.StableComponent->IsInitialized().IsSet());

						ENTITY_TEST_NULL(TEXT("Client stable component should not be part of the entity"), ClientStableEntity.Entity->GetComponentByType<verse::test_stable_component>());

						// The client dynamic component should also be removed
						ENTITY_TEST_FALSE(TEXT("Client dynamic component should not be initialized"), ClientStableEntity.DynamicComponent->IsInitialized().IsSet());

						ENTITY_TEST_NULL(TEXT("Client dynamic component should not be part of the entity"), ClientStableEntity.Entity->GetComponentByType<verse::test_replication_component>());
					}

					// Force a GC to destroy dangling UObjects
					CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

					// Validate the client references
					{
						ENTITY_TEST_TRUE(TEXT("Client stable component is still valid"), WeakClientStableComponent.IsValid());
						ENTITY_TEST_FALSE(TEXT("Client dynamic component is destroyed"), WeakClientDynamicComponent.IsValid());
					}

					// Make the entity not relevant again
					MakeRelevant(false);

					// Create a dynamic component of the same class type as the stable one we previously removed
					verse::test_stable_component* ServerStableButDynamicComponent = NewObject<verse::test_stable_component>(ServerStableEntity.Entity);
					{
						ServerStableButDynamicComponent->bForceDynamic.Set(true, ServerStableButDynamicComponent);
						ServerStableEntity.Entity->AddComponentsNative( { ServerStableButDynamicComponent });
					}

					// Make the entity relevant
					MakeRelevant(true);

					// Test the client entity
					{
						// The stable entity should be back in the world
						ENTITY_TEST_TRUE(TEXT("Client entity should be simulating"), ClientStableEntity.Entity->IsSimulating());
					}

					// Test the client's component 
					verse::test_stable_component* ClientStableButDynamicComponent = ClientStableEntity.Entity->GetComponentByType<verse::test_stable_component>();
					{						
						ENTITY_TEST_NOT_NULL(TEXT("The client's stable but dynamic component exists"), ClientStableButDynamicComponent);

						ENTITY_TEST_TRUE(TEXT("The client's new component should not be the same as the removed stable version"), ClientStableButDynamicComponent != ClientStableEntity.StableComponent);

						ENTITY_TEST_TRUE(TEXT("The client's stable but dynamic component is simulating"), ClientStableButDynamicComponent->IsSimulating().IsSet());

						ENTITY_TEST_FALSE(TEXT("The client's old stable component should not be initialized"), ClientStableEntity.StableComponent->IsInitialized().IsSet());
					}

					// Test the component replication
					{
						ServerStableButDynamicComponent->VarInt.Set(1234, ServerStableButDynamicComponent);

						TestWorld->TickAll();

						ENTITY_TEST_TRUE(TEXT("Stable but dynamic componet replication works"), ServerStableButDynamicComponent->VarInt.Get() == ClientStableButDynamicComponent->VarInt.Get());
					}

					// Make sure the dynamic component disappears when the Entity is not relevant
					if (!bAlwaysRelevant)
					{
						MakeRelevant(false);
						
						ENTITY_TEST_NULL(TEXT("The client's stable but dynamic component no longer exists"), ClientStableEntity.Entity->GetComponentByType<verse::test_stable_component>());
					}

					// Test that property changes while not relevant get replicated too
					{
						ServerStableButDynamicComponent->VarInt.Set(2222, ServerStableButDynamicComponent);

						TestWorld->TickAll();

						MakeRelevant(true);

						ClientStableButDynamicComponent = ClientStableEntity.Entity->GetComponentByType<verse::test_stable_component>();

						ENTITY_TEST_NOT_NULL(TEXT("The client's stable but dynamic component exists"), ClientStableButDynamicComponent);

						ENTITY_TEST_TRUE(TEXT("Stable but dynamic componet replication works"), ServerStableButDynamicComponent->VarInt.Get() == ClientStableButDynamicComponent->VarInt.Get());
					}
				});
			});
		});
	
		Describe("Re-adding components", [this]()
		{
			It("Similar base class", [this]()
			{
				verse::test_dynamic_component* ServerSimilarBaseClass = NewObject<verse::test_dynamic_component>(ServerStableEntity.Entity);

				ENTITY_TEST_FALSE(TEXT("ServerSimilarBaseClass should not be considered in the entity yet"), ServerSimilarBaseClass->IsInEntity());

				// Make sure the component class can't be added because it shares the same base class as the stable component
				{
					// Suppress messages that we may encounter to keep the test green even if there's a warning or error.
					AddExpectedMessagePlain("already exist on this entity", EAutomationExpectedMessageFlags::Contains, -1);
					bool bWasAdded = ServerStableEntity.Entity->AddComponentsNative({ServerSimilarBaseClass});
					ENTITY_TEST_FALSE(TEXT("Component should not be add-able yet"), bWasAdded);

					ENTITY_TEST_FALSE(TEXT("ServerSimilarBaseClass should not be considered in the entity here too"), ServerSimilarBaseClass->IsInEntity());
				}

				// Remove the stable component
				ServerStableEntity.StableComponent->RemoveFromEntity();

				// Add a dynamic component that shares a base class with the stable one
				{
					bool bWasAdded = ServerStableEntity.Entity->AddComponentsNative( { ServerSimilarBaseClass });
					ENTITY_TEST_TRUE(TEXT("Component should be added now"), bWasAdded);

					ENTITY_TEST_TRUE(TEXT("ServerSimilarBaseClass should now be considered in the entity"), ServerSimilarBaseClass->IsInEntity());
				}

				TestWorld->TickAll();

				ENTITY_TEST_FALSE(TEXT("Server StableComponent was removed"), ServerStableEntity.StableComponent->IsInEntity());
				ENTITY_TEST_FALSE(TEXT("Client StableComponent was removed"), ClientStableEntity.StableComponent->IsInEntity());

				verse::test_dynamic_component* ClientSimilarBaseClass = ClientStableEntity.Entity->GetComponentByType<verse::test_dynamic_component>();			
				{
					ENTITY_TEST_NOT_NULL(TEXT("The dynamic component was instantiated on the client"), ClientSimilarBaseClass);

					ENTITY_TEST_TRUE(TEXT("Client and server component match"), TestWorld->FindReplicatedObjectOnClient(ServerSimilarBaseClass) == ClientSimilarBaseClass);

					ENTITY_TEST_TRUE(TEXT("ClientSimilarBaseClass component is simulating"), ClientSimilarBaseClass->IsSimulating().IsSet());
					ENTITY_TEST_TRUE(TEXT("ClientSimilarBaseClass component is in the entity"), ClientSimilarBaseClass->IsInEntity());
				}

				// Test component replication
				{
					ServerSimilarBaseClass->ReplicatedInt.Set(111, ServerSimilarBaseClass);

					TestWorld->TickAll();

					ENTITY_TEST_TRUE(TEXT("Dynamic component replication works"), ClientSimilarBaseClass->ReplicatedInt.Get() == 111);
				}
			});

			It("Same class", [this]()
			{
				verse::test_stable_component* ServerDynamicComponent = NewObject<verse::test_stable_component>(ServerStableEntity.Entity);
				ServerDynamicComponent->bForceDynamic = true; // make this a dynamic component.

				ENTITY_TEST_FALSE(TEXT("DynamicComponent should not be considered in the entity yet"), ServerDynamicComponent->IsInEntity());

				// Make sure the new component class can't be added because it is the same class as the stable component
				{
					// Suppress messages that we may encounter to keep the test green even if there's a warning or error.
					AddExpectedMessagePlain("already exist on this entity", EAutomationExpectedMessageFlags::Contains, -1);
					bool bWasAdded = ServerStableEntity.Entity->AddComponentsNative({ServerDynamicComponent});
					ENTITY_TEST_FALSE(TEXT("Component should not be add-able yet"), bWasAdded);

					ENTITY_TEST_FALSE(TEXT("DynamicComponent should not be considered in the entity here too"), ServerDynamicComponent->IsInEntity());
				}

				// Remove the stable component
				ServerStableEntity.StableComponent->RemoveFromEntity();
				ENTITY_TEST_FALSE(TEXT("Server StableComponent was removed"), ServerStableEntity.StableComponent->IsInEntity());

				// Add the dynamic component of the same class
				{
					bool bWasAdded = ServerStableEntity.Entity->AddComponentsNative( { ServerDynamicComponent });
					ENTITY_TEST_TRUE(TEXT("Component should be added now"), bWasAdded);

					ENTITY_TEST_TRUE(TEXT("DynamicComponent should now be considered in the entity"), ServerDynamicComponent->IsInEntity());
				}

				TestWorld->TickAll();

				ENTITY_TEST_FALSE(TEXT("Client StableComponent was removed"), ClientStableEntity.StableComponent->IsInEntity());

				verse::test_stable_component* ClientDynamicComponent = ClientStableEntity.Entity->GetComponentByType<verse::test_stable_component>();
				ENTITY_TEST_NOT_NULL(TEXT("The dynamic entity was instantiated on the client"), ClientDynamicComponent);

				ENTITY_TEST_TRUE(TEXT("Client dynamic component is simulating"), ClientDynamicComponent->IsSimulating().IsSet());
				ENTITY_TEST_TRUE(TEXT("Client dynamic component is simulating"), ClientDynamicComponent->IsInEntity());

				ENTITY_TEST_TRUE(TEXT("Dynamic component match between client and server"), TestWorld->FindReplicatedObjectOnClient(ServerDynamicComponent) == ClientDynamicComponent);

				// Test component replication
				{
					ServerDynamicComponent->ReplicatedInt.Set(111, ServerDynamicComponent);

					TestWorld->TickAll();

					ENTITY_TEST_TRUE(TEXT("Dynamic component replication works"), ClientDynamicComponent->ReplicatedInt.Get() == 111);
				}
			});
		});
	});
}
 
BEGIN_DEFINE_SPEC(FEntityReplication_BasicNetCullDistance, "SceneGraph.Replication(EditorOnly).Basic", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	
	FSetupEntityNetTests SetupNetTests;
	TSharedPtr<UE::Net::FTestWorlds> TestWorld;
	const uint32 ClientId = 0;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;

	struct FTestEntity
	{
		verse::entity* Entity = nullptr;
		verse::transform_component* TransformComponent = nullptr;
		verse::replication_component* ReplicationComponent = nullptr;
	};

	FTestEntity ServerEntity;

END_DEFINE_SPEC(FEntityReplication_BasicNetCullDistance)

void FEntityReplication_BasicNetCullDistance::Define()
{
	BeforeEach([this]()
	{
		// Suppress messages that we may encounter to keep the test green even if it's a warning or error.
		AddExpectedMessagePlain("RecordDiagnosticMessage failed", EAutomationExpectedMessageFlags::Contains, -1);

		SetupNetTests.BeforeEach();

		// Set up server World
		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());
		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		// Connect a client
		TestWorld->CreateAndConnectClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		APlayerController* ServerPC = ServerContext.World->GetFirstPlayerController();
		TestTrue(TEXT("PlayerController not found on the server"), ServerPC != nullptr);
		if (!ServerPC)
		{
			return;
		}
		
		APawn* ServerPawn = ServerPC->GetPawn();
		TestTrue(TEXT("Client pawn not found on the server"), ServerPawn != nullptr);
		if (!ServerPawn)
		{
			return;
		}

		// Move the client's pawn to Zero
		{
			ServerPawn->SetActorEnableCollision(false);

			constexpr bool bIsNotTest = false;
			constexpr bool bNoCheck = true;
			ServerPawn->TeleportTo(FVector(0.0, 0.0, 0.0), ServerPawn->GetActorRotation(), bIsNotTest, bNoCheck);
		}

		ServerEntity.Entity = NewObject<verse::entity>(ServerContext.World);
		ServerEntity.TransformComponent = ServerEntity.Entity->GetOrCreateComponentByType<verse::transform_component>();
		ServerEntity.ReplicationComponent = ServerEntity.Entity->GetOrCreateComponentByType<verse::replication_component>();
		ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerEntity.Entity });
		
		TestWorld->TickAll();

		ENTITY_TEST_TRUE(TEXT("ServerEntity is replicated to the client"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
	});

	AfterEach([this]()
	{
		if (ServerEntity.Entity)
		{
			ServerEntity.Entity->RemoveFromParent();
			FEntityTestHelpers::RemoveTedsEntityData(ServerEntity.Entity);
			ServerEntity = {};
		}

		if (TestWorld.Get())
		{
			TestWorld->TickAll();
		}

		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});

	Describe("Basic NetCullDistance Test", [this]()
	{
		It("Change NetCullDistance in Native", [this]()
		{
			// Move the entity 1000 units away from the player
			ServerEntity.TransformComponent->SetGlobalFTransform(FTransform{ FVector(1000.f, 0.0, 0.0) });

			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("Server entity is still relevant"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));

			// Set the netculldistance to 100 units
			{
				ServerEntity.ReplicationComponent->SetNetCullDistance(100.f);

				TestWorld->TickAllUntil([&]()
				{
					return !TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);
				});

				ENTITY_TEST_FALSE(TEXT("Server entity should be culled"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}

			// Restore the default value
			{
				ServerEntity.ReplicationComponent->SetNetCullDistance(GetDefault<verse::replication_component>()->GetNetCullDistance());

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Server entity should be relevant again"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}
		});

		It("Use NetCullDistance Override in Native", [this]()
		{
			// Move the entity 1000 units away from the player
			ServerEntity.TransformComponent->SetGlobalFTransform(FTransform{ FVector(1000.f, 0.0, 0.0) });

			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("Server entity is still relevant"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));

			// Set the net cull distance to 100 units to cull the object
			{
				ServerEntity.ReplicationComponent->SetNetCullDistance(100.f);

				TestWorld->TickAllUntil([&]()
				{
					return !TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);
				});

				ENTITY_TEST_FALSE(TEXT("Server entity should be culled"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}

			// Set the override so it becomes relevant again
			{
				ServerEntity.ReplicationComponent->SetNetCullDistanceOverride(1050.0f);

				TestWorld->TickAllUntil([&]()
				{
					return TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);
				});

				ENTITY_TEST_TRUE(TEXT("Server entity should be relevant again"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}

			// Remove the override
			{
				ServerEntity.ReplicationComponent->ClearNetCullDistanceOverride();

				TestWorld->TickAllUntil([&]()
				{
					return !TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);
				});

				ENTITY_TEST_FALSE(TEXT("Server entity should be culled again"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}

			// Set back the default relevancy distance
			{
				ServerEntity.ReplicationComponent->SetNetCullDistance(GetDefault<verse::replication_component>()->GetNetCullDistance());

				TestWorld->TickAllUntil([&]()
				{
					return TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);
				});

				ENTITY_TEST_TRUE(TEXT("Server entity should be relevant again"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}
		});

		It("Change netculldistance in Verse", [this]()
		{
			// Move the entity 1000 units away from the player
			ServerEntity.TransformComponent->SetGlobalFTransform(FTransform{ FVector(1000.f, 0.0, 0.0) });

			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("Server entity is still relevant"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));

			verse::test_netculldistance* TestComponent = ServerEntity.Entity->GetOrCreateComponentByType<verse::test_netculldistance>();

			// Tick until the component caused the entity to be culled
			{
				TestWorld->TickAllUntil([&]()
				{
					return !TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);
				});

				ENTITY_TEST_FALSE(TEXT("Step1: Server entity should be culled by verse component change"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}

			// Next the component should set a cull distance override and make the entity relevant again
			{
				TestWorld->TickAllUntil([&]()
				{
					return TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);
				});

				ENTITY_TEST_TRUE(TEXT("Step2: Server entity should be relevant from verse component override"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}

			// Next the component will clear the override causing the entity to be culled
			{
				TestWorld->TickAllUntil([&]()
				{
					return !TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);
				});

				ENTITY_TEST_FALSE(TEXT("Step3: Server entity should be culled by verse component clearing the override"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}

			// Next the component will clear the override causing the entity to be culled
			{
				TestWorld->TickAllUntil([&]()
				{
					return TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);
				});

				ENTITY_TEST_TRUE(TEXT("Step4: Server entity should be relevant after reverting all cull distance changes"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId));
			}
		});

		It("AlwaysRelevant entities ignore cull distances", [this]()
		{
			// Create an always relevant entity
			verse::entity* ServerAlwaysRelevant = NewObject<verse::entity>(ServerContext.World);
			verse::replication_component* ServerReplicationComponent = ServerAlwaysRelevant->GetOrCreateComponentByType<verse::replication_component>();
			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerAlwaysRelevant });

			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("Server entity is replicated"), TestWorld->DoesReplicatedObjectExistOnClient(ServerAlwaysRelevant, ClientId));

			// Try putting a small cull distance
			{
				ServerReplicationComponent->SetNetCullDistance(0.000001);

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Server entity is still replicated"), TestWorld->DoesReplicatedObjectExistOnClient(ServerAlwaysRelevant, ClientId));
			}

			// Try putting a small override
			{
				ServerReplicationComponent->SetNetCullDistanceOverride(1.0);

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Server entity is still replicated"), TestWorld->DoesReplicatedObjectExistOnClient(ServerAlwaysRelevant, ClientId));
			}

			ServerAlwaysRelevant->RemoveFromParent();
		});
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityReplication_AlwaysRelevantEntities, "SceneGraph.Replication(EditorOnly).AlwaysRelevantEntities", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityReplication_AlwaysRelevantEntities::RunTest(const FString& Parameters)
{
	using namespace UE::Net;

	if (!GEngine)
	{
		return false;
	}

	auto TestFunction = [&]()
	{
		struct FTestEntity
		{
			verse::entity* Entity = nullptr;
			verse::replication_component* ReplicationComponent = nullptr;
		};

		FSetupEntityNetTests SetupNetTests;
		SetupNetTests.BeforeEach();

		UE::Net::FTestWorlds TestWorld(EReplicationSystem::Iris);
		TestWorld.SetDescription(GetTestFullName());
		SetupNetTests.OnTestWorldCreated(TestWorld);

		// Connect a client
		uint32 ClientId = 0;
		TestWorld.CreateAndConnectClient();
		UE::Net::FTestWorldInstance::FContext ServerContext = TestWorld.Server.GetTestContext();
		UE::Net::FTestWorldInstance::FContext ClientContext = TestWorld.Clients[ClientId].GetTestContext();

		// Change the netdriver relevant timeout from 5secs to 1 frame.
		ServerContext.NetDriver->RelevantTimeout = TestWorld.GetTickDeltaSeconds() - KINDA_SMALL_NUMBER;
		
		FTestEntity ServerAlwaysRelevantEntity;
		
		// Create an always relevant entity (e.g. with no transform component)
		{
			ServerAlwaysRelevantEntity.Entity = NewObject<verse::entity>(ServerContext.World);
			ServerAlwaysRelevantEntity.ReplicationComponent = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::replication_component>(ServerAlwaysRelevantEntity.Entity);
			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerAlwaysRelevantEntity.Entity });
		}

		TestWorld.TickAll();

		TWeakObjectPtr<verse::entity> ClientEntityWeakPtr;
		// Look if the entity was created on the client
		{
			FTestEntity ClientAlwaysRelevantEntity;

			ClientAlwaysRelevantEntity.Entity = TestWorld.FindReplicatedObjectOnClient<verse::entity>(ServerAlwaysRelevantEntity.Entity, ClientId);
			TestTrue(*FString::Printf(TEXT("Always relevant entity %s should exist on the client"), *GetPathNameSafe(ServerAlwaysRelevantEntity.Entity)), ClientAlwaysRelevantEntity.Entity != nullptr);
			if (!ClientAlwaysRelevantEntity.Entity)
			{
				return;
			}

			ClientEntityWeakPtr = ClientAlwaysRelevantEntity.Entity;

			ClientAlwaysRelevantEntity.ReplicationComponent = ClientAlwaysRelevantEntity.Entity->template GetComponentByType<verse::replication_component>();
			TestTrue(TEXT("Always relevant entity should have a replication component"), ClientAlwaysRelevantEntity.ReplicationComponent != nullptr);
			if (!ClientAlwaysRelevantEntity.ReplicationComponent)
			{
				return;
			}
		}

		// Destroy the entity
		{
			ServerAlwaysRelevantEntity.Entity->RemoveFromParent();
			FEntityTestHelpers::RemoveTedsEntityData(ServerAlwaysRelevantEntity.Entity);

			TestWorld.TickAllUntil([&]()
			{
				return !ClientEntityWeakPtr.IsValid();
			});

			TestTrue(TEXT("Always Relevant entity should be destroyed or uninitialized on the client"), !ClientEntityWeakPtr.IsValid() || ClientEntityWeakPtr->IsInitialized() == false);
		}

		SetupNetTests.AfterEach();

	}; // end test function

	TestFunction();


	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityReplication_SpatialEntities, "SceneGraph.Replication(EditorOnly).SpatialEntities.Basic", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityReplication_SpatialEntities::RunTest(const FString& Parameters)
{
	using namespace UE::Net;

	if (!GEngine)
	{
		return false;
	}

	auto TestFunction = [&](FSetupEntityNetTests& SetupNetTests)
	{
		struct FTestEntity
		{
			verse::entity* Entity = nullptr;
			verse::replication_component* ReplicationComponent = nullptr;
			verse::transform_component* TransformComponent = nullptr;

			bool bIsRelevantToClient = false;
		};

		// Enable entity destruction to test entities moving out of relevancy
		SetupNetTests.AddTempCVar(TEXT("Entity.Net.DestroyNotRelevantEntitiesOnClient"), true);

		UE::Net::FTestWorlds TestWorld;
		TestWorld.SetDescription(GetTestFullName());
		SetupNetTests.OnTestWorldCreated(TestWorld);

		// Connect a client
		uint32 ClientId = 0;
		TestWorld.CreateAndConnectClient();
		UE::Net::FTestWorldInstance::FContext ServerContext = TestWorld.Server.GetTestContext();
		UE::Net::FTestWorldInstance::FContext ClientContext = TestWorld.Clients[ClientId].GetTestContext();

		// Change the netdriver relevant timeout from 5secs to 1 frame.
		ServerContext.NetDriver->RelevantTimeout = TestWorld.GetTickDeltaSeconds();

		APlayerController* ServerPC = ServerContext.World->GetFirstPlayerController();
		TestTrue(TEXT("PlayerController not found on the server"), ServerPC != nullptr);
		if (!ServerPC)
		{
			return;
		}
		
		APawn* ServerPawn = ServerPC->GetPawn();
		TestTrue(TEXT("Client pawn not found on the server"), ServerPawn != nullptr);
		if (!ServerPawn)
		{
			return;
		}

		// Move the client's pawn to Zero
		{
			ServerPawn->SetActorEnableCollision(false);

			constexpr bool bIsNotTest = false;
			constexpr bool bNoCheck = true;
			ServerPawn->TeleportTo(FVector(0.0, 0.0, 0.0), ServerPawn->GetActorRotation(), bIsNotTest, bNoCheck);
		}

		// Create server spatial entities
		TArray<FTestEntity> ServerEntities;
		{
			const AActor* ActorCDO = GetDefault<AActor>();
			const float DefaultNetCullDistance = FMath::Sqrt(ActorCDO->GetNetCullDistanceSquared());

			verse::simulation_entity* SimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Server simulation entity exists"), SimulationEntity);

			auto CreateSpatialEntity = [&](FVector TransformLocation, UObject* Outer, bool bPreAddTransformComponent) -> FTestEntity
			{
				FTestEntity SpatialEntity;

				// Create an entity
				SpatialEntity.Entity = NewObject<verse::entity>(Outer);
				if (!TestTrue(TEXT("Could not create spatial entity on server"), IsValid(SpatialEntity.Entity)))
				{
					return FTestEntity{};
				}

				if (!bPreAddTransformComponent)
				{
					SimulationEntity->AddEntitiesNative({ SpatialEntity.Entity });
				}

				// Add a transform component
				SpatialEntity.TransformComponent = FEntityAutomationAccess::CreateComponent<verse::transform_component>(SpatialEntity.Entity);
				if (!TestTrue(TEXT("Unable to create transform component on the server entity"), IsValid(SpatialEntity.TransformComponent)))
				{
					return FTestEntity{};
				}

				// Set the transform's location
				FTransform EntityTransform;
				EntityTransform.SetLocation(TransformLocation);
				SpatialEntity.TransformComponent->SetLocalFTransform(EntityTransform);

				// Find if the actor will be relevant to the client
				SpatialEntity.bIsRelevantToClient = FVector::Dist(ServerPawn->GetActorLocation(), TransformLocation) <= DefaultNetCullDistance;

				if (bPreAddTransformComponent)
				{
					SimulationEntity->AddEntitiesNative({ SpatialEntity.Entity });
				}

				// Cache the replication component
				SpatialEntity.ReplicationComponent = SpatialEntity.Entity->template GetComponentByType<verse::replication_component>();
				if (!TestTrue(TEXT("Replication component should have been created by now on the server entity"), IsValid(SpatialEntity.ReplicationComponent)))
				{
					return FTestEntity{};
				}

				// For generic repsystem, assign a netguid to objects not relevant to anybody so DoesReplicatedObjectExistOnClient considers the object as "replicated" 
				if (!SpatialEntity.bIsRelevantToClient && !ServerContext.NetDriver->IsUsingIrisReplication())
				{
					ServerContext.NetDriver->GetNetGuidCache()->GetOrAssignNetGUID(SpatialEntity.Entity);
				}

				// Entity is fully created
				return SpatialEntity;
			};

			// Make an entity at the pawn's location
			ServerEntities.Add(CreateSpatialEntity(FVector(0.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/true));
			ServerEntities.Add(CreateSpatialEntity(FVector(0.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/false));

			// Make an entity inside the cull distance
			ServerEntities.Add(CreateSpatialEntity(FVector(DefaultNetCullDistance / 2.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/true));
			ServerEntities.Add(CreateSpatialEntity(FVector(DefaultNetCullDistance / 2.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/false));

			// Make an entity at the limit of the cull distance
			ServerEntities.Add(CreateSpatialEntity(FVector(DefaultNetCullDistance - 1.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/true));
			ServerEntities.Add(CreateSpatialEntity(FVector(DefaultNetCullDistance - 1.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/false));

			// Make an entity right outside the cull distance
			ServerEntities.Add(CreateSpatialEntity(FVector(DefaultNetCullDistance + 1.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/true));
			ServerEntities.Add(CreateSpatialEntity(FVector(DefaultNetCullDistance + 1.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/false));

			// Make an entity far from the pawn
			ServerEntities.Add(CreateSpatialEntity(FVector(DefaultNetCullDistance * 2.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/true));
			ServerEntities.Add(CreateSpatialEntity(FVector(DefaultNetCullDistance * 2.0, 0.0, 0.0), ServerContext.World, /*bPreAddTransformComponent*/false));

			// Make a transient entity at the pawn's location
			ServerEntities.Add(CreateSpatialEntity(FVector(0.0, 0.0, 0.0), GetTransientPackage(), /*bPreAddTransformComponent*/true));
			ServerEntities.Add(CreateSpatialEntity(FVector(0.0, 0.0, 0.0), GetTransientPackage(), /*bPreAddTransformComponent*/false));
		}

		TestWorld.TickAll();

		// Check if the relevant entities do exist on the client and are at the right location
		auto TestEntity = [&](const FTestEntity& ServerEntity)
		{
			const bool bExists = TestWorld.DoesReplicatedObjectExistOnClient(ServerEntity.Entity, ClientId);

			// Is the entity supposed to be relevant
			if (ServerEntity.bIsRelevantToClient)
			{
				TestTrue(*FString::Printf(TEXT("Spatial entity at location %s should exist on the client"), ToCStr(ServerEntity.TransformComponent->GetLocalFTransform().GetLocation().ToCompactString())), bExists);
				if (!bExists)
				{
					return;
				}

				// Cache the client info
				FTestEntity ClientEntity;
				ClientEntity.Entity = TestWorld.FindReplicatedObjectOnClient<verse::entity>(ServerEntity.Entity, ClientId);
				ClientEntity.ReplicationComponent = ClientEntity.Entity->template GetComponentByType<verse::replication_component>();
				ClientEntity.TransformComponent = ClientEntity.Entity->template GetComponentByType<verse::transform_component>();

				// See if the transform component match
				const bool bHasSameTransform = ClientEntity.TransformComponent->GetGlobalFTransform().Equals(ServerEntity.TransformComponent->GetGlobalFTransform());
				TestTrue(*FString::Printf(TEXT("Server transform (%s) and client transform (%s) should match"), 
					ToCStr(ServerEntity.TransformComponent->GetGlobalFTransform().GetLocation().ToCompactString()),
					ToCStr(ClientEntity.TransformComponent->GetGlobalFTransform().GetLocation().ToCompactString())),
					bHasSameTransform);
			}
			else
			{
				TestFalse(*FString::Printf(TEXT("Spatial entity at location %s should not be relevant on the client"), ToCStr(ServerEntity.TransformComponent->GetLocalFTransform().GetLocation().ToCompactString())), bExists);
			}
		};


		for (const FTestEntity& SpatialEntity : ServerEntities)
		{
			
			if (TestTrue(TEXT("Server entity must exist"), SpatialEntity.Entity != nullptr))
			{
				TestEntity(SpatialEntity);
			}
			else
			{
				// Skip tests immediately
				return;
			}
		}

		// Move an entity and make sure its position was updated on the client
		{
			FTestEntity& SpatialEntity = ServerEntities[0];
			SpatialEntity.TransformComponent->SetGlobalFTransform(FTransform{ FVector(2222.f, 0.0, 0.0) });

			//TODO LPS: For some reason with the NetEntityFactory it takes two ticks for the transform to be replicated... need to figure out why.
			TestWorld.TickAll(2);

			TestEntity(SpatialEntity);
		}

		// Move an entity so it is no longer relevant
		{
			FTestEntity& SpatialEntity = ServerEntities[1];
			SpatialEntity.TransformComponent->SetGlobalFTransform(FTransform{ FVector(100000.0, 0.0, 0.0) });

			bool bExists = true;

			TestWorld.TickAllUntil([&]
			{
				bExists = TestWorld.DoesReplicatedObjectExistOnClient(SpatialEntity.Entity, ClientId);
				return !bExists;
			});

			TestFalse(*FString::Printf(TEXT("Spatial entity at location %s should no longer be relevant on the client"), *SpatialEntity.TransformComponent->GetLocalFTransform().GetLocation().ToCompactString()), bExists);
		}

		// Move the entity into relevancy range again
		{
			FTestEntity& SpatialEntity = ServerEntities[1];
			SpatialEntity.TransformComponent->SetGlobalFTransform(FTransform{ FVector(555.0, 0.0, 0.0) });

			bool bExists = true;

			TestWorld.TickAllUntil([&]
			{
				bExists = TestWorld.DoesReplicatedObjectExistOnClient(SpatialEntity.Entity, ClientId);
				return bExists;
			});

			TestEntity(SpatialEntity);
		}

		// Clean up the test
		{
			for (const FTestEntity& SpatialEntity : ServerEntities)
			{
				// Creation might have failed, the error was already posted, so just skip this entry
				if (!SpatialEntity.Entity)
				{
					continue;
				}
				SpatialEntity.Entity->RemoveFromParent();
				FEntityTestHelpers::RemoveTedsEntityData(SpatialEntity.Entity);
			}
			ServerEntities.Empty();

			TestWorld.TickAll();
		}
	};
	// end test Lambda

	// Run in Iris
	FSetupEntityNetTests SetupNetTests(EReplicationSystem::Iris);
	SetupNetTests.BeforeEach();
	TestFunction(SetupNetTests);
	SetupNetTests.AfterEach();

	return true;
}

BEGIN_DEFINE_SPEC(FEntityReplication_SpatialEntitiesWithChild, "SceneGraph.Replication(EditorOnly).SpatialEntities.WithChild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	
	FSetupEntityNetTests SetupNetTests;
	TSharedPtr<UE::Net::FTestWorlds> TestWorld;
	uint32 ClientId = 0;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;

	APawn* ServerPawn = nullptr;

	float DefaultNetCullDistance = 0.0f;

	bool bMakeStableEntities = false;

	struct FTestEntity
	{
		verse::entity* Entity = nullptr;
		verse::replication_component* ReplicationComponent = nullptr;
		verse::transform_component* TransformComponent = nullptr;

		// Are we expecting this entity to be relevant on the client
		bool bShouldBeRelevantOnClient = false;
	};

	TArray<FTestEntity> ServerEntities;
	TArray<FTestEntity> ClientEntities;

	struct FCreateParams
	{
		FName EntityName; 
		FVector Location;
		int32 ParentIndex = INDEX_NONE;

		// Spatial
		FCreateParams(FName InEntityName, const FVector& InLocation, int32 InParentIndex)
			: EntityName(InEntityName)
			, Location(InLocation)
			, ParentIndex(InParentIndex)
		{ }

		// Always relevant
		FCreateParams(FName InEntityName, int32 InParentIndex)
			: EntityName(InEntityName)
			, ParentIndex(InParentIndex)
		{ }
	};

	int32 CreateSpatialEntity(const FCreateParams& Params)
	{
		auto InitTransform = [Params](verse::entity* Entity, bool bMakeStable)
		{
			// Add a transform component
			verse::transform_component* TransformComponent = Entity->CreateComponentNative<verse::transform_component>();

			if (bMakeStable)
			{
				TransformComponent->SetFlags(RF_WasLoaded);
			}

			// Set the transform's location
			{
				FTransform Transform;
				Transform.SetLocation(Params.Location);
				TransformComponent->SetLocalFTransform(Transform);
			}
		};

		verse::entity* ServerEntity = nullptr;


		// Create the server entity
		{
			// Find his parent
			verse::entity* ServerParent = nullptr;
			if (Params.ParentIndex == INDEX_NONE)
			{
				ServerParent = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			}
			else
			{
				ServerParent = ServerEntities[Params.ParentIndex].Entity;
			}

			ensureMsgf(!Params.EntityName.IsNone(), TEXT("Stable entities need an unique name"));
			ServerEntity = NewObject<verse::entity>(ServerParent, Params.EntityName);

			if (bMakeStableEntities)
			{
				ServerEntity->SetFlags(RF_WasLoaded);
			}

			InitTransform(ServerEntity, bMakeStableEntities);	

			ServerParent->AddEntitiesNative({ ServerEntity });
		}

		// For stable entities create the child at the same time.
		if (bMakeStableEntities)
		{
			verse::entity* ClientParent = nullptr;
			if (Params.ParentIndex == INDEX_NONE)
			{
				ClientParent = ASimulationEntity::GetRootSimulationEntity(ClientContext.World);
			}
			else
			{
				ClientParent = ClientEntities[Params.ParentIndex].Entity;
			}

			verse::entity* ClientEntity = nullptr;
			ClientEntity = NewObject<verse::entity>(ClientParent, Params.EntityName);
			ClientEntity->SetFlags(RF_WasLoaded);

			InitTransform(ClientEntity, bMakeStableEntities);

			ClientParent->AddEntitiesNative({ClientEntity});

			ClientEntities.Add(
				FTestEntity
				{
					.Entity = ClientEntity,
					.ReplicationComponent = ClientEntity->GetComponentByType<verse::replication_component>(),
					.TransformComponent = ClientEntity->GetComponentByType<verse::transform_component>(),
				});
		}

		int32 Index = ServerEntities.Add(
			FTestEntity
			{
				.Entity = ServerEntity,
				.ReplicationComponent = ServerEntity->GetComponentByType<verse::replication_component>(),
				.TransformComponent = ServerEntity->GetComponentByType<verse::transform_component>(),
			});

		return Index;
	}

	int32 CreateAlwaysRelevantEntity(const FCreateParams& Params)
	{
		verse::entity* ServerEntity = nullptr;
		{
			verse::entity* ServerParent = nullptr;
			if (Params.ParentIndex == INDEX_NONE)
			{
				ServerParent = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			}
			else
			{
				ServerParent = ServerEntities[Params.ParentIndex].Entity;
			}

			ensureMsgf(!Params.EntityName.IsNone(), TEXT("Stable entities need an unique name"));
			ServerEntity = NewObject<verse::entity>(ServerParent, Params.EntityName);

			if (bMakeStableEntities)
			{
				ServerEntity->SetFlags(RF_WasLoaded);
			}

			ServerParent->AddEntitiesNative( { ServerEntity });
		}

		// Add a replication component
		verse::replication_component* RepComponent = ServerEntity->CreateComponentNative<verse::replication_component>();
		
		// Since the entity doesn't have a transform it will be always relevant by default.

		if (bMakeStableEntities)
		{
			verse::entity* ClientParent = nullptr;
			if (Params.ParentIndex == INDEX_NONE)
			{
				ClientParent = ASimulationEntity::GetRootSimulationEntity(ClientContext.World);
			}
			else
			{
				ClientParent = ClientEntities[Params.ParentIndex].Entity;
			}

			verse::entity* ClientEntity = NewObject<verse::entity>(ClientParent, Params.EntityName);
			ClientEntity->SetFlags(RF_WasLoaded);
			verse::replication_component* ClientRepComp = ClientEntity->CreateComponentNative<verse::replication_component>();

			ClientParent->AddEntitiesNative({ClientEntity});

			ClientEntities.Add(
				FTestEntity
				{
					.Entity = ClientEntity,
					.ReplicationComponent = ClientRepComp
				});
		}

		int32 Index = ServerEntities.Add(
			FTestEntity
			{
				.Entity = ServerEntity,
				.ReplicationComponent = ServerEntity->GetComponentByType<verse::replication_component>(),
			});
		return Index;
	}

	void DetermineClientVisibilityStatus()
	{
		for (FTestEntity& TestEntity : ServerEntities)
		{
			bool bIsParentRelevant = true;
				
			verse::entity* Parent = TestEntity.Entity->GetParentNative();				

			while(Parent && !Parent->IsRootEntity() && bIsParentRelevant)
			{
				// Is the parent within culldistance
				if (verse::transform_component* ParentTransform = Parent->GetComponentByType<verse::transform_component>())
				{
					const FTransform GlobalTransform = ParentTransform->GetGlobalFTransform();
					bIsParentRelevant = FVector::Dist(ServerPawn->GetActorLocation(), GlobalTransform.GetLocation()) <= DefaultNetCullDistance;
				}
				else
				{
					bIsParentRelevant = true;
				}

				Parent = Parent->GetParentNative();
			}

			// The parent must be relevant for the child to be relevant
			if (!bIsParentRelevant)
			{
				TestEntity.bShouldBeRelevantOnClient = false;
				continue;
			}

			// Determine if the entity is within cull distance
			if (TestEntity.TransformComponent)
			{
				const FTransform GlobalTransform = TestEntity.TransformComponent->GetGlobalFTransform();
				TestEntity.bShouldBeRelevantOnClient = FVector::Dist(ServerPawn->GetActorLocation(), GlobalTransform.GetLocation()) <= DefaultNetCullDistance;
			}
			else
			{
				// Always relevant if no transforms exist
				TestEntity.bShouldBeRelevantOnClient = true;
			}
		}
	};

	void TestEntities(const TArray<FTestEntity>& Entities)
	{
		for (const FTestEntity& ServerEntity : Entities)
		{
			const bool bExists = TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity);

			// Test spatial
			if (ServerEntity.TransformComponent)
			{
				//FString DebugString = *FString::Printf(TEXT("Spatial entity %s at location %s should follow relevancy distance rules: %s"), *GetNameSafe(ServerEntity.Entity), ToCStr(ServerEntity.TransformComponent->GetLocalFTransform().GetLocation().ToCompactString()),  ServerEntity.bShouldBeRelevantOnClient ? TEXT("Relevant") : TEXT("Culled")),

				ENTITY_TEST_TRUE(TEXT("Spatial entity should follow relevancy rules"), ServerEntity.bShouldBeRelevantOnClient == bExists);

				if (bExists)
				{
					verse::entity* ClientEntity = TestWorld->FindReplicatedObjectOnClient(ServerEntity.Entity);
					ENTITY_TEST_TRUE(TEXT("ClientEntity should be simulating"), ClientEntity->IsSimulating());

					verse::transform_component* ClientTransform = ClientEntity->GetComponentByType<verse::transform_component>();
					ENTITY_TEST_NOT_NULL(TEXT("ClientEntity should have a transform"), ClientTransform);

					// See if the transform component match
					const bool bHasSameTransform = ClientTransform->GetGlobalFTransform().Equals(ServerEntity.TransformComponent->GetGlobalFTransform());

					ENTITY_TEST_TRUE(TEXT("Server and client transform should match"), bHasSameTransform);
				}
			}
			// Test always relevant
			else
			{
				if (ServerEntity.bShouldBeRelevantOnClient)
				{
					ENTITY_TEST_TRUE(TEXT("AlwaysRelevant entity should exist on the client"), bExists);
				}
				else
				{
					ENTITY_TEST_FALSE(TEXT("AlwaysRelevant entity should not exist on the client because it's parent is not relevant"), bExists);
				}
			}
		}
	};

END_DEFINE_SPEC(FEntityReplication_SpatialEntitiesWithChild)

void FEntityReplication_SpatialEntitiesWithChild::Define()
{
	BeforeEach([this]()
	{
		SetupNetTests.BeforeEach();

		// Set up server World
		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());
		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		DefaultNetCullDistance = GetDefault<verse::replication_component>()->GetNetCullDistance();

		// Connect a client
		ClientId = TestWorld->ConnectNewClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		APlayerController* ServerPC = ServerContext.World->GetFirstPlayerController();
		ENTITY_TEST_NOT_NULL(TEXT("ServerPlayerController exists"), ServerPC);

		ServerPawn = ServerPC->GetPawn();
		ENTITY_TEST_NOT_NULL(TEXT("ServerPawn exists"), ServerPawn);

		// Move the client's pawn to Zero
		TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));

		TestWorld->TickAll();
	});

	AfterEach([this]()
	{
		ServerEntities.Empty();
		ClientEntities.Empty();
		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});

	Describe( { " Dynamic entities", " Stable entities" }, [this](int32 Iterator)
	{
		It("Test transform component scenarios", [this, Iterator]()
		{
			bMakeStableEntities = (Iterator == 1);

			int32 ParentIndex = INDEX_NONE;
			int32 CulledParentIndex = INDEX_NONE;
			int32 SubParentIndex = INDEX_NONE;
			{
				// Make a parent entity at the pawn's location
				ParentIndex = CreateSpatialEntity(FCreateParams(TEXT("ParentEntity"), FVector(0.0), INDEX_NONE));
			
				// Make a child entity inside the cull distance
				CreateSpatialEntity(FCreateParams(TEXT("RelevantChild"), FVector(DefaultNetCullDistance / 2.0, 0.0, 0.0), ParentIndex));

				// Make a child entity with no transform.
				int32 AlwaysRelevantChildIdx = CreateAlwaysRelevantEntity(FCreateParams(TEXT("AlwaysRelevantChild"), ParentIndex));
				{
					CreateSpatialEntity(FCreateParams(TEXT("SubAlwaysRelevant_SpatialChild"), FVector(50.0, 50.0, 50.0), AlwaysRelevantChildIdx));

					CreateSpatialEntity(FCreateParams(TEXT("SubAlwaysRelevant_CulledChild"), FVector(DefaultNetCullDistance, 50.0, 50.0), AlwaysRelevantChildIdx));
				}

				// Make a child entity outside the cull distance
				int32 CulledChildIdx = CreateSpatialEntity(FCreateParams(TEXT("CulledChild"), FVector(DefaultNetCullDistance + 1.0, 0.0, 0.0), ParentIndex));
				{
					// Add an always relevant entity to the culled child.
					// They have the always relevant property, but can only be relevant within their parent's netculldistance so they will be culled too
					CreateAlwaysRelevantEntity(FCreateParams(TEXT("AlwaysRelevantOfCulledChild"), CulledChildIdx));
				}

				// Make a sub-parent tree
				{
					SubParentIndex = CreateSpatialEntity(FCreateParams(TEXT("SubParent"), FVector(0.0, 0.0, 0.0), ParentIndex));

					// Make a child entity inside the cull distance
					CreateSpatialEntity(FCreateParams(TEXT("SubRelevantChild"), FVector(DefaultNetCullDistance / 2.0, 0.0, 0.0), SubParentIndex));

					// Make a child entity outside the cull distance
					CreateSpatialEntity(FCreateParams(TEXT("SubCulledChild"), FVector(DefaultNetCullDistance + 1.0, 0.0, 0.0), SubParentIndex));

					// Make a child entity with no transform (e.g. always relevant)
					CreateAlwaysRelevantEntity(FCreateParams(TEXT("SubAlwaysRelevantChild"), SubParentIndex));
				}

				// Make a tree of spatial entities from an AlwaysRelevant parent
				{
					int32 AlwaysRelevantIndex = CreateAlwaysRelevantEntity(FCreateParams(TEXT("AlwaysRelevantTree"), INDEX_NONE));
			
					CreateSpatialEntity(FCreateParams(TEXT("AlwaysRelevantTree_SpatialChild1"), FVector(100.0, 100.0, 100.0), AlwaysRelevantIndex));

					CreateSpatialEntity(FCreateParams(TEXT("AlwaysRelevantTree_SpatialChild2"), FVector(200.0, 200.0, 200.0), AlwaysRelevantIndex));

					CreateSpatialEntity(FCreateParams(TEXT("AlwaysRelevantTree_SpatialChild_Culled"), FVector(DefaultNetCullDistance + 1.0, 0.0, 0.0), AlwaysRelevantIndex));

					CreateAlwaysRelevantEntity(FCreateParams(TEXT("AlwaysRelevantTree_AlwaysRelevantChild"), AlwaysRelevantIndex));
				}
	
				// Make another parent entity outside the cull distance
				{
					CulledParentIndex = CreateSpatialEntity(FCreateParams(TEXT("NotRelevantParent"), FVector(DefaultNetCullDistance*2.0, 0.0, 0.0), INDEX_NONE));

					// Make a child at the pawn's location but that can't be relevant due to his parent being too far
					CreateSpatialEntity(FCreateParams(TEXT("CulledChildDueToParent"), FVector(0.0, 0.0, 0.0), CulledParentIndex));

					// Make an always relevant child that is not relevant due to his parent being too far
					CreateAlwaysRelevantEntity(FCreateParams(TEXT("AlwaysRelevantButCulledChild"), CulledParentIndex));
				}

				TestWorld->TickServer();
			}

			// Tick until all the entities have spawned or despawned on the client
			auto TickUntilAllRelevant = [&]()
			{
				TestWorld->TickUntil([&]()
				{
					for (const FTestEntity& ServerEntity : ServerEntities)
					{
						if (ServerEntity.bShouldBeRelevantOnClient != TestWorld->DoesReplicatedObjectExistOnClient(ServerEntity.Entity))
						{
							// A relevant entity isn't replicated yet
							return false;
						}
					}

					return true;
				});
			};

			// Test discovering all the spawned entities
			{
				DetermineClientVisibilityStatus();
				TickUntilAllRelevant();
				TestEntities(ServerEntities);

				ENTITY_TEST_FALSE(TEXT("Spawned entities all valid"), HasAnyErrors());
			}

			// Move the player outside the relevancy distance
			{
				TestWorld->MovePlayerToLocation(ClientId, FVector(DefaultNetCullDistance * 3.0));

				DetermineClientVisibilityStatus();
				TickUntilAllRelevant();
				TestEntities(ServerEntities);

				ENTITY_TEST_FALSE(TEXT("Moving pawn should not create replication problems"), HasAnyErrors());
			}

			// Move the player back to the original location
			{
				TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));

				DetermineClientVisibilityStatus();
				TickUntilAllRelevant();
				TestEntities(ServerEntities);

				ENTITY_TEST_FALSE(TEXT("Moving pawn back to zero should not create replication problems"), HasAnyErrors());
			}

			// Move the first Parent so it is no longer relevant
			{
				FTestEntity& ParentEntity = ServerEntities[ParentIndex];
				ParentEntity.TransformComponent->SetGlobalFTransform(FTransform{ FVector(100000.0, 0.0, 0.0) });
			
				// Update the transforms
				TestWorld->TickServer();

				DetermineClientVisibilityStatus();
				TickUntilAllRelevant();
				TestEntities(ServerEntities);

				ENTITY_TEST_FALSE(TEXT("All entities no longer relevant"), HasAnyErrors());
			}

			// Move the CulledParent so it is now relevant
			{
				FTestEntity& CulledParent = ServerEntities[CulledParentIndex];
				CulledParent.TransformComponent->SetGlobalFTransform(FTransform{ FVector(0.0, 0.0, 0.0) });
			
				// Update the transforms
				TestWorld->TickServer();

				DetermineClientVisibilityStatus();
				TickUntilAllRelevant();
				TestEntities(ServerEntities);

				ENTITY_TEST_FALSE(TEXT("CullParent now valid"), HasAnyErrors());
			}

			// Make the first parent entity a subentity of the now-relevant culled parent
			{
				FTestEntity& ParentEntity = ServerEntities[ParentIndex];
				ParentEntity.Entity->RemoveFromParent();

				FTestEntity& CulledParent = ServerEntities[CulledParentIndex];
				CulledParent.Entity->AddEntities( {ParentEntity.Entity} );
			
				// Update the transforms
				TestWorld->TickServer();

				DetermineClientVisibilityStatus();
				TickUntilAllRelevant();
				TestEntities(ServerEntities);

				ENTITY_TEST_FALSE(TEXT("Reparented entities all valid"), HasAnyErrors());
			}

			// Move the CulledParent so it again no longer relevant
			{
				FTestEntity& CulledParent = ServerEntities[CulledParentIndex];
				CulledParent.TransformComponent->SetGlobalFTransform(FTransform{ FVector(DefaultNetCullDistance * 10.0, 0.0, 0.0) });
			
				// Update the transforms
				TestWorld->TickServer();

				DetermineClientVisibilityStatus();
				TickUntilAllRelevant();
				TestEntities(ServerEntities);

				ENTITY_TEST_FALSE(TEXT("Culled parent no longer relevant again"), HasAnyErrors());
			}

			
		});

	});

};

BEGIN_DEFINE_SPEC(FEntityReplication_TransformComponent, "SceneGraph.Replication(EditorOnly).Basic", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
struct FTestEntity
{
	verse::entity* Entity = nullptr;
	verse::transform_component* TransformComponent = nullptr;

	void MoveEntity(const FVector& Location)
	{
		if (TransformComponent)
		{
			FTransform Transform;
			Transform.SetLocation(Location);
			TransformComponent->SetLocalFTransform(Transform);
		}
	}

	FVector GetLocalLocation() const
	{
		if (TransformComponent)
		{
			FTransform LocalTransform = TransformComponent->GetLocalFTransform();
			return LocalTransform.GetLocation();
		}

		return FVector::Zero();
	}
};

FSetupEntityNetTests SetupNetTests;

uint32 ClientId = 0;
TSharedPtr<UE::Net::FTestWorlds> TestWorld;

UE::Net::FTestWorldInstance::FContext ServerContext;
UE::Net::FTestWorldInstance::FContext ClientContext;
END_DEFINE_SPEC(FEntityReplication_TransformComponent)


void FEntityReplication_TransformComponent::Define()
{
	using namespace UE::Net;

	BeforeEach([this]()
	{
		SetupNetTests.BeforeEach();

		// Set up server World
		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());
		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		// Connect a client
		ClientId = TestWorld->ConnectNewClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		// Change the netdriver relevant timeout from 5secs to 1 frame.
		ServerContext.NetDriver->RelevantTimeout = TestWorld->GetTickDeltaSeconds();

		TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));
	});

	AfterEach([this]()
	{
		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});


	Describe("Transform Component Test", [this]()
	{
		It("Test Origin", [this]()
		{
			const float DefaultNetCullDistance = GetDefault<verse::replication_component>()->GetNetCullDistance();

			verse::simulation_entity* SimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Server simulation entity exists"), SimulationEntity);

			// Create server spatial entities
			TArray<FTestEntity> ServerEntities;

			FTestEntity ServerEntityA;
			FTestEntity ServerEntityNotRelevant;
			FTestEntity ServerEntityWithOrigin;
			{
				ServerEntityA.Entity = NewObject<verse::entity>(ServerContext.World);
				ServerEntityA.TransformComponent = ServerEntityA.Entity->GetOrCreateComponentByType<verse::transform_component>();
				{
					FTransform Transform;
					Transform.SetLocation(FVector(100.0, 100.0, 100.0));
					ServerEntityA.TransformComponent->SetLocalFTransform(Transform);
				}
				ServerEntities.Add(ServerEntityA);

		
				ServerEntityNotRelevant.Entity = NewObject<verse::entity>(ServerContext.World);
				ServerEntityNotRelevant.TransformComponent = ServerEntityNotRelevant.Entity->GetOrCreateComponentByType<verse::transform_component>();
				{
					FTransform Transform;
					Transform.SetLocation(FVector(DefaultNetCullDistance, DefaultNetCullDistance, DefaultNetCullDistance));
					ServerEntityNotRelevant.TransformComponent->SetLocalFTransform(Transform);
				}
				ServerEntities.Add(ServerEntityNotRelevant);

		
				ServerEntityWithOrigin.Entity = NewObject<verse::entity>(ServerContext.World);
				ServerEntityWithOrigin.TransformComponent = ServerEntityWithOrigin.Entity->GetOrCreateComponentByType<verse::transform_component>();
				{
					FTransform Transform;
					Transform.SetLocation(FVector(0.0, 0.0, 0.0));
					ServerEntityWithOrigin.TransformComponent->SetLocalFTransform(Transform);
					verse::entity_origin* Origin = NewObject<verse::entity_origin>(ServerEntityWithOrigin.Entity);
					Origin->SetEntityNative(ServerEntityA.Entity);
					ServerEntityWithOrigin.TransformComponent->SetOrigin(Origin);
				}
				ServerEntities.Add(ServerEntityWithOrigin);
			}

			for (FTestEntity ServerEntityToAdd : ServerEntities)
			{
				SimulationEntity->AddEntitiesNative({ ServerEntityToAdd.Entity});
			}

			
			TestWorld->TickAll();

			FTestEntity ClientEntityA;
			{
				ClientEntityA.Entity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityA.Entity, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("EntityA is replicated to the client"), ClientEntityA.Entity);

				ClientEntityA.TransformComponent = ClientEntityA.Entity->GetComponentByType<verse::transform_component>();
				ENTITY_TEST_NOT_NULL(TEXT("EntityA has a transform component"), ClientEntityA.TransformComponent);

				ENTITY_TEST_TRUE(TEXT("EntityA replicated location is correct"), ServerEntityA.TransformComponent->GetGlobalFTransform().Equals(ClientEntityA.TransformComponent->GetGlobalFTransform()));
			}

			{
				ENTITY_TEST_FALSE(TEXT("EntityNotRelevant should not exist on the client"), TestWorld->DoesReplicatedObjectExistOnClient(ServerEntityNotRelevant.Entity, ClientId));
			}

			// Make sure the entity using an origin replicates properly
			FTestEntity ClientEntityWithOrigin;
			{
				ClientEntityWithOrigin.Entity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityWithOrigin.Entity, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("EntityWithOrigin is replicated to the client"), ClientEntityWithOrigin.Entity);

				ClientEntityWithOrigin.TransformComponent = ClientEntityWithOrigin.Entity->GetComponentByType<verse::transform_component>();
				ENTITY_TEST_NOT_NULL(TEXT("EntityWithOrigin has a transform component"), ClientEntityWithOrigin.TransformComponent);

				FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();

				ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated location is correct"), ServerTransform.Equals(ClientTransform));
			}

			// Track callbacks to OnTransformUpdated on the client to test that it is called correctly.
			bool bClientTransformUpdateCalled = false;
			
			FUpdateDependencies Dependency;
			Dependency.RunAfter.Add(ClientEntityWithOrigin.TransformComponent->GetTransformChangedConnector());
			FUpdateConnector UpdateTransformCallback = FExecutionManager::Get().RegisterFunction(TEXT("ClientTransformUpdate"), [&bClientTransformUpdateCalled](float)
				{
					bClientTransformUpdateCalled = true;
				}, Dependency);

			ON_SCOPE_EXIT
			{
				FExecutionManager::Get().Unregister(UpdateTransformCallback);
			};

			// Test that setting the local transform of a based entity will result in a TransformUpdate call and the client is also at the right position
			{
				const FTransform OriginalLocalTransform = ServerEntityWithOrigin.TransformComponent->GetLocalFTransform();

				for (const FTransform& TransformOffset : { FTransform({FVector(12.f, 12.f, 12.f)}), FTransform::Identity })
				{
					ServerEntityWithOrigin.TransformComponent->SetLocalFTransform(TransformOffset * OriginalLocalTransform);
					bClientTransformUpdateCalled = false;
					TestWorld->TickAll();
					ENTITY_TEST_TRUE(TEXT("Client UpdateTransform called"), bClientTransformUpdateCalled);
					FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
					FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();
					ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated location is correct after local transform"), ServerTransform.Equals(ClientTransform));

					FTransform OriginServerTransform = ServerEntityA.TransformComponent->GetGlobalFTransform();
					FTransform OriginClientTransform = ClientEntityA.TransformComponent->GetGlobalFTransform();
					ENTITY_TEST_TRUE(TEXT("ServerEntityA replicated location is correct after local transform"), OriginServerTransform.Equals(OriginClientTransform));

					ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated local transform correctly"), (TransformOffset * OriginServerTransform).Equals(ServerTransform));
				}
			}

			// Change the origin to point to a non-relevant entity
			{
				verse::entity_origin* NotRelevantOrigin = NewObject<verse::entity_origin>(ServerEntityWithOrigin.Entity);
				NotRelevantOrigin->SetEntityNative(ServerEntityNotRelevant.Entity);
				ServerEntityWithOrigin.TransformComponent->SetOrigin(NotRelevantOrigin);
			
				bClientTransformUpdateCalled = false;

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client UpdateTransform called"), bClientTransformUpdateCalled);

			
				// This doesn't crash but the 'TVal<TNonNullPtr<entity>> Entity' is indeed null
				const verse::entity* OriginParent = verse::transform_component::GetOriginParentEntity(ClientEntityWithOrigin.Entity);
				ENTITY_TEST_NULL(TEXT("OriginParent should be null since its not relevant to the client"), OriginParent);

				FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated location is correct even if the origin is null"), ServerTransform.Equals(ClientTransform));
			}

			// Move the 'not relevant' entity to a different location and make sure the client is moved to that new location
			{
				FTransform Transform;
				Transform.SetLocation(FVector(DefaultNetCullDistance + 10, DefaultNetCullDistance + 10, DefaultNetCullDistance + 10));
				ServerEntityNotRelevant.TransformComponent->SetLocalFTransform(Transform);
			
				bClientTransformUpdateCalled = false;
				
				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client UpdateTransform called"), bClientTransformUpdateCalled);

				ENTITY_TEST_TRUE(TEXT("Origin of EntityWithOrigin should be set"), ClientEntityWithOrigin.TransformComponent->GetOrigin().IsSet());
				verse::entity* OriginOnClient = CastChecked<verse::entity_origin>(ClientEntityWithOrigin.TransformComponent->GetOrigin().GetValue().GetObject().Get())->GetEntityNative();
				ENTITY_TEST_NULL(TEXT("Origin of EntityWithOrigin should be null"), OriginOnClient);

				FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated location is correct even if the origin entity is not relevant"), ServerTransform.Equals(ClientTransform));
			}

			//Move the not relevant entity to Identity and make sure the client is now at the right location
			{
				ServerEntityNotRelevant.TransformComponent->SetLocalFTransform(FTransform::Identity);

				bClientTransformUpdateCalled = false;

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client UpdateTransform called"), bClientTransformUpdateCalled);

				FTestEntity ClientEntityBecameRelevant;
				{
					ClientEntityBecameRelevant.Entity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityNotRelevant.Entity, ClientId);
					ENTITY_TEST_NOT_NULL(TEXT("EntityBecameRelevant became relevant to the client"), ClientEntityBecameRelevant.Entity);

					ClientEntityBecameRelevant.TransformComponent = ClientEntityBecameRelevant.Entity->GetComponentByType<verse::transform_component>();
					ENTITY_TEST_NOT_NULL(TEXT("EntityBecameRelevant has a transform component"), ClientEntityBecameRelevant.TransformComponent);

					FTransform ServerTransform = ServerEntityNotRelevant.TransformComponent->GetGlobalFTransform();
					FTransform ClientTransform = ClientEntityBecameRelevant.TransformComponent->GetGlobalFTransform();

					ENTITY_TEST_TRUE(TEXT("EntityBecameRelevant replicated location is correct"), ServerTransform.Equals(ClientTransform));
				}

				// Test the entity with an origin. Now it knows to which entity it is attached to
				{
					ENTITY_TEST_TRUE(TEXT("Origin of EntityWithOrigin should be set"), ClientEntityWithOrigin.TransformComponent->GetOrigin().IsSet());
					verse::entity* OriginOnClient = CastChecked<verse::entity_origin>(ClientEntityWithOrigin.TransformComponent->GetOrigin().GetValue().GetObject().Get())->GetEntityNative();
					ENTITY_TEST_NOT_NULL(TEXT("Origin entity of EntityWithOrigin should not be null"), OriginOnClient);
					ENTITY_TEST_TRUE(TEXT("Origin entity of EntityWithOrigin should be Initialized"), OriginOnClient->IsInitialized());
					ENTITY_TEST_TRUE(TEXT("Origin entity of EntityWithOrigin equal to EntityBecameRelevant"), OriginOnClient == ClientEntityBecameRelevant.Entity);

					FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
					FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();
					ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated location is correct even if the origin became relevant"), ServerTransform.Equals(ClientTransform));
				}
			}

			//Move the parent entity to a new location and make sure the client is also at the right location
			{
				FTransform Transform;
				Transform.SetLocation(FVector(-10, -10, -10));
				ServerEntityNotRelevant.TransformComponent->SetLocalFTransform(Transform);
			
				bClientTransformUpdateCalled = false;

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client UpdateTransform called"), bClientTransformUpdateCalled);
			
				FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated location is correct even if the origin became relevant"), ServerTransform.Equals(ClientTransform));
			}

			// Move the parent entity out of relevancy again
			{
				{
					FTransform Transform;
					Transform.SetLocation(FVector(DefaultNetCullDistance + DefaultNetCullDistance/2.0, DefaultNetCullDistance + DefaultNetCullDistance / 2.0, DefaultNetCullDistance + DefaultNetCullDistance / 2.0));
					ServerEntityNotRelevant.TransformComponent->SetLocalFTransform(Transform);
				}
			
				bClientTransformUpdateCalled = false;

				TestWorld->TickAllUntil( [this, &ServerEntityNotRelevant]()
				{
					return !TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityNotRelevant.Entity, ClientId);
				});

				verse::entity* ClientNotRelevantEntity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityNotRelevant.Entity, ClientId);
				ENTITY_TEST_NULL(TEXT("ServerEntityNotRelevant should not be relevant anymore on the client"), ClientNotRelevantEntity);
			
				// Not great but an extra tick needed to realize the entity is not relevant and not in the scene anymore
				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client UpdateTransform called"), bClientTransformUpdateCalled);
			
				ENTITY_TEST_TRUE(TEXT("Origin of EntityWithOrigin should be set"), ClientEntityWithOrigin.TransformComponent->GetOrigin().IsSet());
				verse::entity* OriginOnClient = CastChecked<verse::entity_origin>(ClientEntityWithOrigin.TransformComponent->GetOrigin().GetValue().GetObject().Get())->GetEntityNative();
				ENTITY_TEST_NOT_NULL(TEXT("Origin of EntityWithOrigin should not be null"), OriginOnClient);
				ENTITY_TEST_TRUE(TEXT("Origin of EntityWithOrigin should be back to not be initialized"), !OriginOnClient->IsInitialized());

				FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated location is correct even if the origin entity is not relevant"), ServerTransform.Equals(ClientTransform));
			}

			//Move the not relevant entity back again into relevancy range and make sure the client is still at the right location
			{
				ServerEntityNotRelevant.TransformComponent->SetLocalFTransform(FTransform::Identity);

				bClientTransformUpdateCalled = false;

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client UpdateTransform called"), bClientTransformUpdateCalled);

			
				FTestEntity ClientEntityBecameRelevant;
				ClientEntityBecameRelevant.Entity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityNotRelevant.Entity, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("EntityBecameRelevant became relevant to the client"), ClientEntityBecameRelevant.Entity);

				ClientEntityBecameRelevant.TransformComponent = ClientEntityBecameRelevant.Entity->GetComponentByType<verse::transform_component>();
				ENTITY_TEST_NOT_NULL(TEXT("EntityBecameRelevant has a transform component"), ClientEntityBecameRelevant.TransformComponent);

				{
					FTransform ServerTransform = ServerEntityNotRelevant.TransformComponent->GetGlobalFTransform();
					FTransform ClientTransform = ClientEntityBecameRelevant.TransformComponent->GetGlobalFTransform();
					ENTITY_TEST_TRUE(TEXT("EntityBecameRelevant replicated location is correct"), ServerTransform.Equals(ClientTransform));
				}
			
				ENTITY_TEST_TRUE(TEXT("Origin of EntityWithOrigin should be set"), ClientEntityWithOrigin.TransformComponent->GetOrigin().IsSet());
				verse::entity* OriginOnClient = CastChecked<verse::entity_origin>(ClientEntityWithOrigin.TransformComponent->GetOrigin().GetValue().GetObject().Get())->GetEntityNative();
				ENTITY_TEST_NOT_NULL(TEXT("Origin entity of EntityWithOrigin should not be null"), OriginOnClient);
				ENTITY_TEST_TRUE(TEXT("Origin entity of EntityWithOrigin should be Initialized"), OriginOnClient->IsInitialized());
				ENTITY_TEST_TRUE(TEXT("Origin entity of EntityWithOrigin equal to EntityBecameRelevant"), OriginOnClient == ClientEntityBecameRelevant.Entity);

				{
					FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
					FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();
					ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated location is correct even if the origin became relevant"), ServerTransform.Equals(ClientTransform));
				}
			}

			// Move the entity again out of relevancy
			{
				{
					FTransform Transform;
					Transform.SetLocation(FVector(DefaultNetCullDistance + DefaultNetCullDistance / 2.0, DefaultNetCullDistance + DefaultNetCullDistance / 2.0, DefaultNetCullDistance + DefaultNetCullDistance / 2.0));
					ServerEntityNotRelevant.TransformComponent->SetLocalFTransform(Transform);
				}

				bClientTransformUpdateCalled = false;
			
				TestWorld->TickAllUntil([this, &ServerEntityNotRelevant]()
				{
					return !TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityNotRelevant.Entity, ClientId);
				});

				// Force a GC to destroy dangling UObjects
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

				// Even with a GC we need an extra tick to realize the entity is now null
				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client UpdateTransform called"), bClientTransformUpdateCalled);

				ENTITY_TEST_TRUE(TEXT("Origin of EntityWithOrigin should be set"), ClientEntityWithOrigin.TransformComponent->GetOrigin().IsSet());
				verse::entity* OriginOnClient = CastChecked<verse::entity_origin>(ClientEntityWithOrigin.TransformComponent->GetOrigin().GetValue().GetObject().Get())->GetEntityNative();
				ENTITY_TEST_TRUE(TEXT("Origin of EntityWithOrigin should now be null or uninitialized"), IsValid(OriginOnClient) == false || OriginOnClient->IsInitialized() == false);

				FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				ENTITY_TEST_TRUE(TEXT("EntityWithOrigin replicated location is correct even if the origin entity is not relevant"), ServerTransform.Equals(ClientTransform));
			}

			// Test resetting the origin and changing the entity's transform at the same time
			{
				ServerEntityWithOrigin.TransformComponent->ResetOrigin();
				ServerEntityWithOrigin.TransformComponent->SetGlobalFTransform(FTransform{ FVector(111.f, 111.f, 111.f) });

				bClientTransformUpdateCalled = false;

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client UpdateTransform called"), bClientTransformUpdateCalled);

				ENTITY_TEST_FALSE(TEXT("Server origin is not set."), ServerEntityWithOrigin.TransformComponent->GetOrigin().IsSet());
				ENTITY_TEST_FALSE(TEXT("Client origin is not set."), ClientEntityWithOrigin.TransformComponent->GetOrigin().IsSet());

				FTransform ServerTransform = ServerEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				FTransform ClientTransform = ClientEntityWithOrigin.TransformComponent->GetGlobalFTransform();
				ENTITY_TEST_TRUE(TEXT("Entity with reset origin has correct replicated location"), ServerTransform.Equals(ClientTransform));
			}
		});

		It("Test replicated local transform reaches Mass when the origin entity becomes relevant with it", [this]()
		{
			const float DefaultNetCullDistance = GetDefault<verse::replication_component>()->GetNetCullDistance();

			verse::simulation_entity* SimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Server simulation entity exists"), SimulationEntity);

			// The origin entity starts out of relevancy, so the client follows the transform the server published for it.
			verse::entity* ServerOriginEntity = NewObject<verse::entity>(ServerContext.World);
			verse::transform_component* ServerOriginTransform = ServerOriginEntity->GetOrCreateComponentByType<verse::transform_component>();
			ServerOriginTransform->SetLocalFTransform(FTransform(FVector(DefaultNetCullDistance, DefaultNetCullDistance, DefaultNetCullDistance)));

			verse::entity* ServerFollower = NewObject<verse::entity>(ServerContext.World);
			verse::transform_component* ServerFollowerTransform = ServerFollower->GetOrCreateComponentByType<verse::transform_component>();
			ServerFollowerTransform->SetLocalFTransform(FTransform(FVector(100.0, 100.0, 100.0)));

			SimulationEntity->AddEntitiesNative({ ServerOriginEntity });
			SimulationEntity->AddEntitiesNative({ ServerFollower });
			TestWorld->TickAll();

			// Taking the origin keeps the follower where it is, in relevancy.
			verse::entity_origin* Origin = NewObject<verse::entity_origin>(ServerFollower);
			Origin->SetEntityNative(ServerOriginEntity);
			ServerFollowerTransform->SetOrigin(Origin);
			TestWorld->TickAll();
			TestWorld->TickAll();

			ENTITY_TEST_FALSE(TEXT("The origin entity is not relevant to the client"), TestWorld->DoesReplicatedObjectExistOnClient(ServerOriginEntity, ClientId));
			verse::entity* ClientFollower = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerFollower, ClientId);
			ENTITY_TEST_NOT_NULL(TEXT("The follower is replicated to the client"), ClientFollower);
			verse::transform_component* ClientFollowerTransform = ClientFollower->GetComponentByType<verse::transform_component>();
			ENTITY_TEST_NOT_NULL(TEXT("The follower has a transform component on the client"), ClientFollowerTransform);

			auto GetMassLocation = [ClientFollower](FVector& OutLocation)
			{
				const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(ClientFollower);
				const FTransformFragment* Fragment = View.IsValid() ? View.GetFragmentDataPtr<FTransformFragment>() : nullptr;
				if (Fragment == nullptr)
				{
					return false;
				}
				OutLocation = Fragment->GetTransform().GetLocation();
				return true;
			};

			FVector MassLocation = FVector::ZeroVector;
			ENTITY_TEST_TRUE(TEXT("The follower has a Mass transform on the client"), GetMassLocation(MassLocation));
			ENTITY_TEST_TRUE(TEXT("Mass has the follower where the server has it"), MassLocation.Equals(ServerFollowerTransform->GetGlobalFTransform().GetLocation()));

			// The origin entity enters relevancy in the tick the follower's local transform changes.
			// The origin of the follower stays the same object, so no OnRep_Origin comes with it on the client.
			ServerOriginTransform->SetLocalFTransform(FTransform::Identity);
			ServerFollowerTransform->SetLocalFTransform(FTransform(FVector(20.0, 0.0, 0.0)));
			TestWorld->TickAll();

			ENTITY_TEST_TRUE(TEXT("The origin entity became relevant to the client"), TestWorld->DoesReplicatedObjectExistOnClient(ServerOriginEntity, ClientId));
			const FVector ServerLocation = ServerFollowerTransform->GetGlobalFTransform().GetLocation();
			ENTITY_TEST_TRUE(TEXT("The follower is where the server has it"), ClientFollowerTransform->GetGlobalFTransform().GetLocation().Equals(ServerLocation));
			ENTITY_TEST_TRUE(TEXT("The follower still has a Mass transform on the client"), GetMassLocation(MassLocation));
			ENTITY_TEST_TRUE(TEXT("Mass has the follower where the server has it after the move"), MassLocation.Equals(ServerLocation));

			ServerFollower->RemoveFromParent();
			ServerOriginEntity->RemoveFromParent();
			TestWorld->TickAll();
		});

		It("Test SetOrigin before entity is added to simulation", [this]()
		{
			verse::simulation_entity* SimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Server simulation entity exists"), SimulationEntity);

			// Create two entities. Not adding to simulation yet.
			verse::entity* ServerEntityA = NewObject<verse::entity>(ServerContext.World);
			verse::entity* ServerEntityB = NewObject<verse::entity>(ServerContext.World);

			verse::transform_component* TransformA = ServerEntityA->GetOrCreateComponentByType<verse::transform_component>();
			verse::transform_component* TransformB = ServerEntityB->GetOrCreateComponentByType<verse::transform_component>();

			verse::entity_origin* Origin = NewObject<verse::entity_origin>(ServerEntityA);
			Origin->SetEntityNative(ServerEntityB);
			TransformA->SetOrigin(Origin);

			SimulationEntity->AddEntitiesNative({ ServerEntityA, ServerEntityB });

			TestWorld->TickAll();

			// Verify EntityA and its origin replicated correctly
			verse::entity* ClientEntityA = TestWorld->FindReplicatedObjectOnClient(ServerEntityA, ClientId);
			ENTITY_TEST_NOT_NULL(TEXT("EntityA replicated to client"), ClientEntityA);

			verse::entity* ClientEntityB = TestWorld->FindReplicatedObjectOnClient(ServerEntityB, ClientId);
			ENTITY_TEST_NOT_NULL(TEXT("EntityB replicated to client"), ClientEntityB);

			verse::transform_component* ClientTransform = ClientEntityA->GetComponentByType<verse::transform_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Client EntityA has a transform component"), ClientTransform);

			const TOptional<TInterfaceInstance<verse::origin>> ClientOriginOpt = ClientTransform->GetOrigin();
			ENTITY_TEST_TRUE(TEXT("Client entity has an origin"), ClientOriginOpt.IsSet());

			const verse::entity_origin* ClientOrigin = Cast<verse::entity_origin>(ClientOriginOpt.GetValue().GetObject().Get());
			ENTITY_TEST_NOT_NULL(TEXT("Client origin is valid"), ClientOrigin);

			ENTITY_TEST_TRUE(TEXT("Client origin points to the correct entity"), ClientOrigin->GetEntityNative() == ClientEntityB);

			// Cleanup
			ServerEntityA->RemoveFromParent();
			ServerEntityB->RemoveFromParent();
			TestWorld->TickAll();
		});

		It("Test Disable Transform Replication", [this]()
		{
			const float DefaultNetCullDistance = GetDefault<verse::replication_component>()->GetNetCullDistance();

			verse::simulation_entity* SimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Server simulation entity exists"), SimulationEntity);

			// Create a spatial entity on the server
			FTestEntity ServerEntity;
			{
				ServerEntity.Entity = NewObject<verse::entity>(ServerContext.World);
				ServerEntity.TransformComponent = ServerEntity.Entity->GetOrCreateComponentByType<verse::transform_component>();

				ServerEntity.MoveEntity(FVector(100.0));
			}

			SimulationEntity->AddEntities({ServerEntity.Entity});

			TestWorld->TickAll();

			// Find the spatial entity on the client
			FTestEntity ClientEntity;
			{
				ClientEntity.Entity = TestWorld->FindReplicatedObjectOnClient(ServerEntity.Entity);
				ENTITY_TEST_NOT_NULL(TEXT("Spatial entity should exist on the client"), ClientEntity.Entity);

				ClientEntity.TransformComponent = ClientEntity.Entity->GetComponentByType<verse::transform_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Spatial entity should have a transform"), ClientEntity.TransformComponent);
			}

			// Make sure the transform replicates
			{
				ENTITY_TEST_TRUE(TEXT("Spatial entity local transforms are identical"), ClientEntity.GetLocalLocation().Equals(ServerEntity.GetLocalLocation()));

				ServerEntity.MoveEntity(FVector(500.0));

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Spatial entity local transform was replicated"), ClientEntity.GetLocalLocation().Equals(ServerEntity.GetLocalLocation()));
			}

			// Now disable transform replication 
			{
				ServerEntity.TransformComponent->DisableTransformReplication();

				ServerEntity.MoveEntity(FVector(999.0));

				TestWorld->TickAll();

				ENTITY_TEST_FALSE(TEXT("Client spatial entity did not receive new transform updates"), ClientEntity.GetLocalLocation().Equals(ServerEntity.GetLocalLocation()));
			}

			// Renable transform replication
			{
				ServerEntity.TransformComponent->EnableTransformReplication();

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Client spatial entity received latest transform"), ClientEntity.GetLocalLocation().Equals(ServerEntity.GetLocalLocation()));
			}

			// Now test a JIP player
			{
				ServerEntity.MoveEntity(FVector(444.0));

				ServerEntity.TransformComponent->DisableTransformReplication();

				int32 ClientJIPId = TestWorld->ConnectNewClient();
				TestWorld->MovePlayerToLocation(ClientJIPId, FVector(0.0));

				FTestEntity ClientJIPEntity;
				ClientJIPEntity.Entity = TestWorld->FindReplicatedObjectOnClient(ServerEntity.Entity, ClientJIPId);
				ENTITY_TEST_NOT_NULL(TEXT("Spatial entity is replicated to the JIP client"), ClientJIPEntity.Entity);

				ClientJIPEntity.TransformComponent = ClientJIPEntity.Entity->GetComponentByType<verse::transform_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Spatial entity on JIP client has a transform"), ClientJIPEntity.TransformComponent);

				ENTITY_TEST_FALSE(TEXT("JIP client spatial entity transform won't be the server's latest transform"), ClientJIPEntity.GetLocalLocation().Equals(ServerEntity.GetLocalLocation()));

				ENTITY_TEST_TRUE(TEXT("JIP client's transform will be set to the last replicated value"), ClientJIPEntity.GetLocalLocation().Equals(FVector(999.0)));
			}

			// Test a component that is created with transform component disabled from initialization
			{
				FTestEntity ServerEntityInitDisabled;
				ServerEntityInitDisabled.Entity = NewObject<verse::entity>(ServerContext.World);
				ServerEntityInitDisabled.TransformComponent = ServerEntityInitDisabled.Entity->CreateComponentNative<verse::transform_component>();
				ServerEntityInitDisabled.TransformComponent->DisableTransformReplication();
				ServerEntityInitDisabled.MoveEntity(FVector(111.0));

				SimulationEntity->AddEntities({ServerEntityInitDisabled.Entity});

				TestWorld->TickAll();

				FTestEntity ClientEntityInitDisabled;
				ClientEntityInitDisabled.Entity = TestWorld->FindReplicatedObjectOnClient(ServerEntityInitDisabled.Entity);
				ENTITY_TEST_NOT_NULL(TEXT("Disabled at init entity is replicated to the client"), ClientEntityInitDisabled.Entity);

				ClientEntityInitDisabled.TransformComponent = ClientEntityInitDisabled.Entity->GetComponentByType<verse::transform_component>();
				ENTITY_TEST_NOT_NULL(TEXT("Disabled at init entity has a transform component"), ClientEntityInitDisabled.TransformComponent);

				const FVector ClientLocal = ClientEntityInitDisabled.GetLocalLocation();
				ENTITY_TEST_TRUE(TEXT("Disabled at init entity did not replicate the transform value on discovery"), ClientLocal.Equals(FVector::Zero()));

				// Now change the value on the server
				ServerEntityInitDisabled.MoveEntity(FVector(500.0));

				TestWorld->TickAll();

				ENTITY_TEST_TRUE(TEXT("Disabled at init entity does not replicate new transform changes"), ClientEntityInitDisabled.GetLocalLocation().Equals(FVector::Zero()));
			}
		});

		It("Child Node Joins World Graph", [this]()
		{
			verse::simulation_entity* SimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Server simulation entity exists"), SimulationEntity);

			// The child is parented before the parent joins the simulation, so its components initialize before its entity has a world.
			verse::entity* ServerParent = NewObject<verse::entity>(ServerContext.World);
			verse::entity* ServerChild = NewObject<verse::entity>(ServerContext.World);
			ServerParent->GetOrCreateComponentByType<verse::transform_component>();
			ServerChild->GetOrCreateComponentByType<verse::transform_component>();
			ENTITY_TEST_TRUE(TEXT("Parenting the child succeeds"), ServerParent->AddEntitiesNative({ ServerChild }));
			ENTITY_TEST_TRUE(TEXT("Adding the parent to the simulation succeeds"), SimulationEntity->AddEntitiesNative({ ServerParent }));

			// TickAll runs FExecutionManager::Execute first, which places the registered nodes in their graphs.
			TestWorld->TickAll();

			verse::replication_component* ParentReplication = ServerParent->GetComponentByType<verse::replication_component>();
			ENTITY_TEST_NOT_NULL(TEXT("The parent has a replication component"), ParentReplication);
			verse::replication_component* ChildReplication = ServerChild->GetComponentByType<verse::replication_component>();
			ENTITY_TEST_NOT_NULL(TEXT("The child has a replication component"), ChildReplication);

			const FUpdateNodeBase* ParentNode = FExecutionTestUtils::GetNodeFromConnector(FEntityAutomationAccess::GetOnTransformChangedConnector(ParentReplication));
			ENTITY_TEST_NOT_NULL(TEXT("The parent registered its transform changed node"), ParentNode);
			const FUpdateNodeBase* ChildNode = FExecutionTestUtils::GetNodeFromConnector(FEntityAutomationAccess::GetOnTransformChangedConnector(ChildReplication));
			ENTITY_TEST_NOT_NULL(TEXT("The child registered its transform changed node"), ChildNode);
			ENTITY_TEST_NOT_NULL(TEXT("The parent's node is placed in a graph"), ParentNode->SubGraph);
			TestTrue(TEXT("The child's node is in the graph of its parent's node"), ChildNode->SubGraph == ParentNode->SubGraph);

			// Cleanup
			ServerParent->RemoveFromParent();
			TestWorld->TickAll();
		});
	});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityReplication_DisableReplication, "SceneGraph.Replication(EditorOnly).DisableReplication", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityReplication_DisableReplication::RunTest(const FString& Parameters)
{
	using namespace UE::Net;

	if (!GEngine)
	{
		return false;
	}

	FSetupEntityNetTests SetupNetTests(EReplicationSystem::Iris);

	SetupNetTests.BeforeEach();

	UE::Net::FTestWorlds TestWorld;
	TestWorld.SetDescription(GetTestFullName());
	SetupNetTests.OnTestWorldCreated(TestWorld);

	// Connect a client
	uint32 ClientId = 0;
	TestWorld.CreateAndConnectClient();
	UE::Net::FTestWorldInstance::FContext ServerContext = TestWorld.Server.GetTestContext();
	UE::Net::FTestWorldInstance::FContext ClientContext = TestWorld.Clients[0].GetTestContext();

	verse::simulation_entity* SimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
	TestTrue(TEXT("Server simulation entity exists"), SimulationEntity != nullptr);

	// Create an entity
	verse::entity* ServerEntity = NewObject<verse::entity>(ServerContext.World);
	
	// Create the replication component
	verse::replication_component* ServerReplicationComponent = FEntityAutomationAccess::CreateComponent<verse::replication_component>(ServerEntity);
	
	// Flag it disabled
	ServerReplicationComponent->SetReplicationEnabled(false);


	// Try to replicate it
	{
		SimulationEntity->AddEntitiesNative({ ServerEntity });

		TestWorld.TickAll();

		TestFalse(TEXT("Entity should not be part of the replication world."), TestWorld.IsServerObjectReplicated(ServerEntity));

		TestFalse(TEXT("Entity should not be considered replicatable"), EntityReplicationUtil::CanBeReplicated(ServerEntity));
	}

	// Create a child entity
	verse::entity* ChildEntity = NewObject<verse::entity>(ServerContext.World);
	verse::replication_component* ChildReplicationComponent = FEntityAutomationAccess::CreateComponent<verse::replication_component>(ChildEntity);

	// Make sure it's enabled for replication
	ChildReplicationComponent->SetReplicationEnabled(true);

	// Add it to the non-replicated parent
	{
		ServerEntity->AddEntitiesNative( { ChildEntity });

		TestWorld.TickAll();

		TestFalse(TEXT("Child entity should not replicate because it's parent does not either"), TestWorld.IsServerObjectReplicated(ChildEntity));

		TestFalse(TEXT("Child entity should not be considered replicatable either"), EntityReplicationUtil::CanBeReplicated(ChildEntity));
	}

	// Now test a component that chooses to disable replication on the Entity during it's Initialization
	{
		verse::entity* ServerEntityDisabledByComponent = NewObject<verse::entity>(ServerContext.World);

		verse::test_component_replication_settings* ComponentDisablesReplication = ServerEntityDisabledByComponent->CreateComponentNative<verse::test_component_replication_settings>();
		ComponentDisablesReplication->bDoDisableReplication = true;

		// Add the entity to the Sim
		SimulationEntity->AddEntitiesNative({ServerEntityDisabledByComponent});

		TestFalse(TEXT("Entity should not be part of the replication world."), TestWorld.IsServerObjectReplicated(ServerEntityDisabledByComponent));

		ServerEntityDisabledByComponent->RemoveFromParent();
	}

	
	// Clean up the test
	{
		ServerEntity->RemoveFromParent();
		FEntityTestHelpers::RemoveTedsEntityData(ChildEntity);
		FEntityTestHelpers::RemoveTedsEntityData(ServerEntity);
		
		TestWorld.TickAll();
	}

	SetupNetTests.AfterEach();

	return true;
}

BEGIN_DEFINE_SPEC(FEntityReplication_PrefabEntities, "SceneGraph.Replication(EditorOnly).Prefabs", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

struct FTestEntity
{
	verse::entity* Entity = nullptr;
	verse::replication_component* ReplicationComponent = nullptr;
	verse::test_replication_component* TestComponent = nullptr;
	verse::transform_component* TransformComponent = nullptr;
};

UEntityPrefab* PrefabAsset = nullptr;

FSetupEntityNetTests SetupNetTests;

// Server entities
FTestEntity ServerPrefabEntity;
FTestEntity ServerChildOne;
FTestEntity ServerChildTwo;
FTestEntity ServerChildThree;

// Client entities
FTestEntity ClientPrefabEntity;
FTestEntity ClientChildOne;
FTestEntity ClientChildTwo;
FTestEntity ClientChildThree;

uint32 ClientId = 0;
TSharedPtr<UE::Net::FTestWorlds> TestWorld;
UE::Net::FTestWorldInstance::FContext ServerContext;
UE::Net::FTestWorldInstance::FContext ClientContext;

verse::simulation_entity* ServerSimulation = nullptr;

END_DEFINE_SPEC(FEntityReplication_PrefabEntities)

void FEntityReplication_PrefabEntities::Define()
{
	BeforeEach([this]()
	{
		using namespace UE::Net;

		SetupNetTests.BeforeEach();

		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());
		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		// Connect a client
		ClientId = TestWorld->ConnectNewClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		// Change the netdriver relevant timeout from 5secs to 1 frame.
		ServerContext.NetDriver->RelevantTimeout = TestWorld->GetTickDeltaSeconds();

		// Make sure the client's pawn is at location=zero
		TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));

		ServerSimulation = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);

		PrefabAsset = FEntityTestHelpers::LoadPrefabAsset(TEXT("/EntityFramework/ReplicationTest"), TEXT("Prefab_RepTest_ParentChild"));
		ENTITY_TEST_NOT_NULL(TEXT("Could not create prefab asset from file: Prefab_RepTest_ParentChild"), PrefabAsset);
		
		// Spawn the server entity from the prefab
		{
			TSubclassOf<verse::entity> EntityClass = PrefabAsset->GeneratedClass.Get();

			ServerPrefabEntity.Entity = ServerSimulation->CreateEntityNative(EntityClass);
			ENTITY_TEST_NOT_NULL(TEXT("Entity spawned from prefab"), ServerPrefabEntity.Entity);

			// Find the replication component
			ServerPrefabEntity.ReplicationComponent = ServerPrefabEntity.Entity->GetComponentByType<verse::replication_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Entity spawned from prefab should have a replication component"), ServerPrefabEntity.ReplicationComponent);

			// Find the transform component
			ServerPrefabEntity.TransformComponent = ServerPrefabEntity.Entity->GetComponentByType<verse::transform_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Entity spawned from prefab should have a transform component"), ServerPrefabEntity.TransformComponent);

			// Add a dynamic test component to the entity
			ServerPrefabEntity.TestComponent = ServerPrefabEntity.Entity->CreateComponentNative<verse::test_replication_component>();
			ENTITY_TEST_NOT_NULL(TEXT("TestComponent added to entity spawned from prefab"), ServerPrefabEntity.TestComponent);
		}

		auto FindTestChildEntity = [&](verse::entity* Entity, const FString& ChildEntityName) -> FTestEntity
		{
			// Find the child entity
			const TArray<TNonNullPtr<verse::entity>>& ChildEntities = Entity->GetEntities();
			const TNonNullPtr<verse::entity>* FoundChild = ChildEntities.FindByPredicate([ChildEntityName](const TNonNullPtr<verse::entity>& Entity)
			{
				return Entity->GetName().Equals(ChildEntityName);
			});

			TestTrue(*FString::Printf(TEXT("Entity spawned from prefab has an entity named: %s"), *ChildEntityName), FoundChild != nullptr);
			if (FoundChild == nullptr)
			{
				return {};
			}

			FTestEntity TestEntity;
			TestEntity.Entity = (*FoundChild).Get();
			
			// Find the replication component
			TestEntity.ReplicationComponent = TestEntity.Entity->GetComponentByType<verse::replication_component>();
			TestTrue(*FString::Printf(TEXT("Entity %s should have a replication component"), ToCStr(TestEntity.Entity->GetName())), TestEntity.ReplicationComponent != nullptr);

			// Find the transform component
			TestEntity.TransformComponent = TestEntity.Entity->GetComponentByType<verse::transform_component>();
			TestTrue(*FString::Printf(TEXT("Entity %s should have a transform component"), ToCStr(TestEntity.Entity->GetName())), TestEntity.TransformComponent != nullptr);

			// Create or find a test component
			{
				// On the server create a dynamic test component
				if (EntityReplicationUtil::IsServerWorld(Entity))
				{
					TestTrue(*FString::Printf(TEXT("Entity %s should not have a test component yet"), ToCStr(TestEntity.Entity->GetName())), TestEntity.Entity->GetComponentByType<verse::test_replication_component>() == nullptr);
					TestEntity.TestComponent = TestEntity.Entity->GetOrCreateComponentByType<verse::test_replication_component>();
				}
				// On the client find the replicated test component
				else
				{
					TestEntity.TestComponent = TestEntity.Entity->GetComponentByType<verse::test_replication_component>();
				}

				TestTrue(*FString::Printf(TEXT("Entity %s should have a test component"), ToCStr(TestEntity.Entity->GetName())), TestEntity.TestComponent != nullptr);
			}

			// Validate the data
			if (TestEntity.ReplicationComponent == nullptr || TestEntity.TransformComponent == nullptr || TestEntity.TestComponent == nullptr)
			{
				return {};
			}

			return TestEntity;
		};

		// Find the server child entities in the prefab
		{
			ServerChildOne = FindTestChildEntity(ServerPrefabEntity.Entity, TEXT("ChildOne"));
			ENTITY_TEST_NOT_NULL(TEXT("ChildOne found in prefab"), ServerChildOne.Entity);

			ServerChildTwo = FindTestChildEntity(ServerPrefabEntity.Entity, TEXT("ChildTwo"));
			ENTITY_TEST_NOT_NULL(TEXT("ChildTwo found in prefab"), ServerChildTwo.Entity);

			// This one is a child of a child
			ServerChildThree = FindTestChildEntity(ServerChildTwo.Entity, TEXT("SubChildThree"));
			ENTITY_TEST_NOT_NULL(TEXT("SubChildThree found in prefab"), ServerChildThree.Entity);
		}

		TestWorld->TickAll();

		// Now find the replicated prefab on the client
		{
			ClientPrefabEntity.Entity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerPrefabEntity.Entity, ClientId);
			ENTITY_TEST_NOT_NULL(TEXT("Entity spawned from prefab was not found on the client"), ClientPrefabEntity.Entity);
		
			// Find it's components
			ClientPrefabEntity.ReplicationComponent = ClientPrefabEntity.Entity->GetComponentByType<verse::replication_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Client prefab entity should have a replication component"), ClientPrefabEntity.ReplicationComponent);

			ClientPrefabEntity.TransformComponent = ClientPrefabEntity.Entity->GetComponentByType<verse::transform_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Client prefab entity should have a transform component"), ClientPrefabEntity.TransformComponent);

			ClientPrefabEntity.TestComponent = ClientPrefabEntity.Entity->GetComponentByType<verse::test_replication_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Client prefab entity should have a test component"), ClientPrefabEntity.TestComponent);

			// Find the child entities on the prefab
			{
				ClientChildOne = FindTestChildEntity(ClientPrefabEntity.Entity, TEXT("ChildOne"));
				ENTITY_TEST_NOT_NULL(TEXT("ChildOne found in client prefab"), ClientChildOne.Entity);

				ClientChildTwo = FindTestChildEntity(ClientPrefabEntity.Entity, TEXT("ChildTwo"));
				ENTITY_TEST_NOT_NULL(TEXT("ChildTwo found in client prefab"), ClientChildTwo.Entity);

				ClientChildThree = FindTestChildEntity(ClientChildTwo.Entity, TEXT("SubChildThree"));
				ENTITY_TEST_NOT_NULL(TEXT("ChildThree found in client prefab"), ClientChildThree.Entity);
			}

			// Make sure the attached child entities match with the original network references
			{
				ENTITY_TEST_TRUE(TEXT("ChildEntityOne must match the owned entity in the parent"), TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerChildOne.Entity, ClientId) == ClientChildOne.Entity );
			
				ENTITY_TEST_TRUE(TEXT("ChildEntityTwo must match the owned entity in the parent"), TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerChildTwo.Entity, ClientId) == ClientChildTwo.Entity);

				ENTITY_TEST_TRUE(TEXT("ChildEntityThree must match the owned entity in the parent"), TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerChildThree.Entity, ClientId) == ClientChildThree.Entity);
			}
		}
	});

	AfterEach([this]()
	{
		// Destroy the entities
		if (ServerPrefabEntity.Entity)
		{
			ServerPrefabEntity.Entity->RemoveFromParent();
			FEntityTestHelpers::RemoveTedsEntityData(ServerPrefabEntity.Entity);
		}

		TestWorld->TickAll();
		// Need to tick after getting ack from client to release references.
		TestWorld->TickAll();

		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});

	It("Test replication", [this]()
	{
		// Dirty the parent entity
		{
			ServerPrefabEntity.TestComponent->VarFloat = 500.0;
			ServerPrefabEntity.TransformComponent->SetLocalFTransform(FTransform(FVector(500.0, 500.0, 500.0)));
		}
		
		// Dirty the child entities
		{
			ServerChildOne.TestComponent->VarFloat = 100.0;
			ServerChildOne.TransformComponent->SetLocalFTransform(FTransform(FVector(100.0, 100.0, 100.0)));

			ServerChildTwo.TestComponent->VarFloat = 200.0;
			ServerChildTwo.TransformComponent->SetLocalFTransform(FTransform(FVector(200.0, 200.0, 200.0)));

			ServerChildThree.TestComponent->VarFloat = 300.0;
			ServerChildThree.TransformComponent->SetLocalFTransform(FTransform(FVector(300.0, 300.0, 300.0)));
		}

		TestWorld->TickAll();

		// Validate parent entity
		{
			ENTITY_TEST_TRUE(TEXT("Parent Float replicated var received"), ClientPrefabEntity.TestComponent->VarFloat.Get() == 500.0);
			ENTITY_TEST_TRUE(TEXT("Parent Transform local position received"), ClientPrefabEntity.TransformComponent->GetLocalFTransform().GetLocation().Equals(FVector(500.0, 500.0, 500.0)));
		}

		//	Validate child entities
		{
			ENTITY_TEST_TRUE(TEXT("ChildOne Float replicated var received"), ClientChildOne.TestComponent->VarFloat.Get() == 100.0);
			ENTITY_TEST_TRUE(TEXT("ChildOne Transform ChildOne local position received"), ClientChildOne.TransformComponent->GetLocalFTransform().GetLocation().Equals(FVector(100.0, 100.0, 100.0)));
		
			ENTITY_TEST_TRUE(TEXT("ChildTwo Float replicated var received"), ClientChildTwo.TestComponent->VarFloat.Get() == 200.0);
			ENTITY_TEST_TRUE(TEXT("ChildTwo Transform ChildTwo local transform received"), ClientChildTwo.TransformComponent->GetLocalFTransform().GetLocation().Equals(FVector(200.0, 200.0, 200.0)));

			ENTITY_TEST_TRUE(TEXT("ChildThree Float replicated var received"), ClientChildThree.TestComponent->VarFloat.Get() == 300.0);
			ENTITY_TEST_TRUE(TEXT("ChildThree Transform ChildTwo local transform received"), ClientChildThree.TransformComponent->GetLocalFTransform().GetLocation().Equals(FVector(300.0, 300.0, 300.0)));
		}
	});

	It("Reparenting a child within the prefab keeps the grandchild replicated", [this]()
	{
		using namespace UE::Net;

		TStrongObjectPtr<UObject> StrongServerChildTwo(ServerChildTwo.Entity);
		TStrongObjectPtr<UObject> StrongServerChildThree(ServerChildThree.Entity);
		TStrongObjectPtr<UObject> StrongClientChildTwo(ClientChildTwo.Entity);
		TStrongObjectPtr<UObject> StrongClientChildThree(ClientChildThree.Entity);

		// Cache the original stable entities on the client.
		verse::entity* OriginalClientChildTwo = ClientChildTwo.Entity;
		verse::entity* OriginalClientChildThree = ClientChildThree.Entity;

		{
			ENTITY_TEST_TRUE(TEXT("Pre-condition: server ChildTwo is parented to the root"), ServerChildTwo.Entity->GetParentNative() == ServerPrefabEntity.Entity);
			ENTITY_TEST_TRUE(TEXT("Pre-condition: server ChildThree is parented to ChildTwo"), ServerChildThree.Entity->GetParentNative() == ServerChildTwo.Entity);

			ENTITY_TEST_TRUE(TEXT("Pre-condition: client ChildTwo is parented to the root"), ClientChildTwo.Entity->GetParentNative() == ClientPrefabEntity.Entity);
			ENTITY_TEST_TRUE(TEXT("Pre-condition: client ChildThree is parented to ChildTwo"), ClientChildThree.Entity->GetParentNative() == ClientChildTwo.Entity);
		}

		// Reparent ChildTwo which will also reparent ChildThree
		{
			ServerChildTwo.Entity->RemoveFromParent();
			ServerChildOne.Entity->AddEntitiesNative({ ServerChildTwo.Entity });

			ENTITY_TEST_TRUE(TEXT("ChildTwo's parent is now ChildOne"), ServerChildTwo.Entity->GetParentNative() == ServerChildOne.Entity);
			ENTITY_TEST_TRUE(TEXT("ChildThree's parent is still ChildTwo"), ServerChildThree.Entity->GetParentNative() == ServerChildTwo.Entity);
			ENTITY_TEST_TRUE(TEXT("ChildTwo is simulating"), ServerChildTwo.Entity->IsSimulating());
			ENTITY_TEST_TRUE(TEXT("ChildThree is simulating"), ServerChildThree.Entity->IsSimulating());
		}

		// Change replicated data
		{
			ServerChildTwo.TestComponent->VarFloat = 222.0;
			ServerChildThree.TestComponent->VarFloat = 333.0;
		}

		// Update the client about the reparenting
		TestWorld->TickAllUntil([&]()
		{
			verse::entity* NewClientChildTwo = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerChildTwo.Entity);
			verse::entity* NewClientChildThree = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerChildThree.Entity);
			return NewClientChildTwo && NewClientChildThree
				&& OriginalClientChildTwo != NewClientChildTwo
				&& OriginalClientChildThree != NewClientChildThree;
		});

		verse::entity* NewClientChildTwo = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerChildTwo.Entity);
		verse::entity* NewClientChildThree = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerChildThree.Entity);

		verse::test_replication_component* NewClientChildTwoTest = NewClientChildTwo->GetComponentByType<verse::test_replication_component>();
		verse::test_replication_component* NewClientChildThreeTest = NewClientChildThree->GetComponentByType<verse::test_replication_component>();

		ENTITY_TEST_NOT_NULL(TEXT("Client: new ChildTwo has a test component"), NewClientChildTwoTest);
		ENTITY_TEST_NOT_NULL(TEXT("Client: new ChildThree has a test component"), NewClientChildThreeTest);

		// Test the reparented entities
		{
			ENTITY_TEST_NOT_NULL(TEXT("Client: ChildTwo is relevant"), NewClientChildTwo);
			ENTITY_TEST_NOT_NULL(TEXT("Client: ChildThree is relevant"), NewClientChildThree);

			ENTITY_TEST_TRUE(TEXT("Client: ChildTwo is simulating"), NewClientChildTwo->IsSimulating());
			ENTITY_TEST_TRUE(TEXT("Client: ChildThree is simulating"), NewClientChildThree->IsSimulating());

			ENTITY_TEST_TRUE(TEXT("Client: ChildTwo was re-instantiated after the reparent"), NewClientChildTwo != OriginalClientChildTwo);
			ENTITY_TEST_TRUE(TEXT("Client: ChildThree was re-instantiated after the reparent"), NewClientChildThree != OriginalClientChildThree);

			ENTITY_TEST_TRUE(TEXT("Client: ChildTwo's parent is the original client ChildOne"), NewClientChildTwo->GetParentNative() == ClientChildOne.Entity);
			ENTITY_TEST_TRUE(TEXT("Client: ChildThree's parent is the new client ChildTwo"), NewClientChildThree->GetParentNative() == NewClientChildTwo);

			ENTITY_TEST_TRUE(TEXT("Client: new ChildTwo received the reparented float value"), NewClientChildTwoTest->VarFloat.Get() == 222.0);
			ENTITY_TEST_TRUE(TEXT("Client: new ChildThree received the reparented float value"), NewClientChildThreeTest->VarFloat.Get() == 333.0);
		}

		// Test the original entities still in the prefab
		{
			ENTITY_TEST_TRUE(TEXT("Client: ChildOne lists the new ChildTwo as an owned entity"), ClientChildOne.Entity->GetEntities().ContainsByPredicate([&](const TNonNullPtr<verse::entity>& E){ return E.Get() == NewClientChildTwo; }));

			ENTITY_TEST_TRUE(TEXT("Client: new ChildTwo lists the new ChildThree as an owned entity"), NewClientChildTwo->GetEntities().ContainsByPredicate([&](const TNonNullPtr<verse::entity>& E){ return E.Get() == NewClientChildThree; }));

			ENTITY_TEST_FALSE(TEXT("Client: root does have the new ChildTwo as an owned entity"), ClientPrefabEntity.Entity->GetEntities().ContainsByPredicate([&](const TNonNullPtr<verse::entity>& E){ return E.Get() == NewClientChildTwo; }));

			ENTITY_TEST_FALSE(TEXT("Client: root does have the original ChildTwo as an owned entity"), ClientPrefabEntity.Entity->GetEntities().ContainsByPredicate([&](const TNonNullPtr<verse::entity>& E){ return E.Get() == OriginalClientChildTwo; }));
		}

		// Test the original entities that were reparented
		{
			ENTITY_TEST_FALSE(TEXT("Client: Original ChildTwo is no longer simulating"), OriginalClientChildTwo->IsSimulating());
			ENTITY_TEST_FALSE(TEXT("Client: Original ChildThree is no longer simulating"), OriginalClientChildThree->IsSimulating());

			ENTITY_TEST_TRUE(TEXT("Client: Original ChildTwo did not receive the reparented float value"), ClientChildTwo.TestComponent->VarFloat.Get() != 222.0);
			ENTITY_TEST_TRUE(TEXT("Client: Original ChildThree did not receive the reparented float value"), ClientChildThree.TestComponent->VarFloat.Get() != 333.0);
		}

		// Replicate data in the reparented entities
		{
			ServerChildTwo.TestComponent->VarFloat = 2222.0;
			ServerChildThree.TestComponent->VarFloat = 777.0;

			TestWorld->TickAll();
		}

		// Validate that replication works
		{
			ENTITY_TEST_TRUE(TEXT("Client: new ChildTwo float var replicates after reparent"), NewClientChildTwoTest->VarFloat.Get() == 2222.0);
			ENTITY_TEST_TRUE(TEXT("Client: new ChildThree float var replicates after reparent"), NewClientChildThreeTest->VarFloat.Get() == 777.0);
		}
	});

}

BEGIN_DEFINE_SPEC(FEntityReplication_ReplicationCondition, "SceneGraph.Replication(EditorOnly).ReplicationCondition", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	struct FTestEntity
	{
		verse::entity* Entity = nullptr;
		verse::component* Component = nullptr;
	};

	FSetupEntityNetTests SetupNetTests;

	FTestEntity ServerEntity;
	FTestEntity ClientEntity;
	uint32 ClientId = 0;
	TSharedPtr<UE::Net::FTestWorlds> TestWorld;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;
END_DEFINE_SPEC(FEntityReplication_ReplicationCondition)

void FEntityReplication_ReplicationCondition::Define()
{
	using namespace UE::Net;

	BeforeEach([this]()
	{
		SetupNetTests.BeforeEach();

		// Set up server World
		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());
		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		// Connect a client
		ClientId = TestWorld->ConnectNewClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		// Change the netdriver relevant timeout from 5secs to 1 frame.
		ServerContext.NetDriver->RelevantTimeout = TestWorld->GetTickDeltaSeconds();

		APlayerController* ServerPC = ServerContext.World->GetFirstPlayerController();
		TestTrue(TEXT("PlayerController not found on the server"), ServerPC != nullptr);
		if (!ServerPC)
		{
			return;
		}

		APawn* ServerPawn = ServerPC->GetPawn();
		TestTrue(TEXT("Client pawn not found on the server"), ServerPawn != nullptr);
		if (!ServerPawn)
		{
			return;
		}

		// Move the client's pawn to Zero
		{
			ServerPawn->SetActorEnableCollision(false);

			constexpr bool bIsNotTest = false;
			constexpr bool bNoCheck = true;
			ServerPawn->TeleportTo(FVector(0.0, 0.0, 0.0), ServerPawn->GetActorRotation(), bIsNotTest, bNoCheck);
		}
	});

	AfterEach([this]()
	{
		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});


	Describe("Replication Condition Test", [this]()
	{
		It("Test Replication Conditions", [this]()
		{
			const float DefaultNetCullDistance = GetDefault<verse::replication_component>()->GetNetCullDistance();

			verse::simulation_entity* SimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
			ENTITY_TEST_NOT_NULL(TEXT("Server simulation entity exists"), SimulationEntity);

			// Create a server component with a component with a COND_Never replication condition.
			FTestEntity ServerEntityNeverReplicateComponent;
			{
				ServerEntityNeverReplicateComponent.Entity = NewObject<verse::entity>(ServerContext.World);

				ServerEntityNeverReplicateComponent.Component = ServerEntityNeverReplicateComponent.Entity->GetOrCreateComponentByType<verse::test_component_never_replicate_condition>();
			}

			SimulationEntity->AddEntitiesNative({ ServerEntityNeverReplicateComponent.Entity });

			TestWorld->TickAll();

			FTestEntity ClientEntityA;
			{
				ClientEntityA.Entity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityNeverReplicateComponent.Entity, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("ServerEntityNeverReplicateComponent is replicated to the client"), ClientEntityA.Entity);

				ClientEntityA.Component = ClientEntityA.Entity->GetComponentByType<verse::test_component_never_replicate_condition>();
				ENTITY_TEST_NULL(TEXT("EntityA should not have a replicated test component"), ClientEntityA.Component);
			}

			// NB: these tests work as expected (i.e. the object still does not replicate) but cause an ensure(false) to fire as we're trying to set a net condition on an unreplicated object.
/*
			// Try calling SetSubObjectNetCondition(COND_None) on a component that was COND_Never. This should always fail.
			UE::Net::EntityReplicationUtil::SetSubObjectNetCondition(ServerEntityNeverReplicateComponent.Entity, ServerEntityNeverReplicateComponent.Component, COND_None);
			TestWorld->TickAll();

			{
				ClientEntityA.Entity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityNeverReplicateComponent.Entity, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("ServerEntityNeverReplicateComponent is replicated to the client"), ClientEntityA.Entity);

				ClientEntityA.Component = ClientEntityA.Entity->GetComponentByType<verse::test_component_never_replicate_condition>();
				ENTITY_TEST_NULL(TEXT("EntityA should not have a replicated test component"), ClientEntityA.Component);
			}

			// Try setting it to COND_NetGroup. It should still not replicate.
			UE::Net::EntityReplicationUtil::SetSubObjectNetCondition(ServerEntityNeverReplicateComponent.Entity, ServerEntityNeverReplicateComponent.Component, COND_NetGroup);
			TestWorld->TickAll();

			{
				ClientEntityA.Entity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntityNeverReplicateComponent.Entity, ClientId);
				ENTITY_TEST_NOT_NULL(TEXT("ServerEntityNeverReplicateComponent is replicated to the client"), ClientEntityA.Entity);

				ClientEntityA.Component = ClientEntityA.Entity->GetComponentByType<verse::test_component_never_replicate_condition>();
				ENTITY_TEST_NULL(TEXT("EntityA should not have a replicated test component"), ClientEntityA.Component);
			}
			*/
		});
	});
}

BEGIN_DEFINE_SPEC(FEntityReplication_SubObjects, "SceneGraph.Replication(EditorOnly).SubObjects", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	struct FTestEntity
	{
		verse::test_entity_creationorder* Entity = nullptr;

		verse::test_component_creationorder_first* Component_1 = nullptr;
		verse::test_component_creationorder_second* Component_2 = nullptr;
	};

	FSetupEntityNetTests SetupNetTests;

	FTestEntity ServerEntity;
	FTestEntity ClientEntity;
	uint32 ClientId = 0;
	TSharedPtr<UE::Net::FTestWorlds> TestWorld;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;

	verse::simulation_entity* ServerSimulation = nullptr;

END_DEFINE_SPEC(FEntityReplication_SubObjects)

void FEntityReplication_SubObjects::Define()
{
	BeforeEach([this]()
	{
		SetupNetTests.BeforeEach();

		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());
		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		// Connect a client
		ClientId = TestWorld->ConnectNewClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		ServerSimulation = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);

		// Move the client's pawn to Zero
		TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));

		// Setup the basic entity
		ServerEntity.Entity = NewObject<verse::test_entity_creationorder>(ServerContext.World);

		ServerEntity.Component_1 = ServerEntity.Entity->CreateComponentNative<verse::test_component_creationorder_first>();
		ServerEntity.Component_2 = ServerEntity.Entity->CreateComponentNative<verse::test_component_creationorder_second>();

		ServerSimulation->AddEntitiesNative({ ServerEntity.Entity });

		TestWorld->TickAll();

		// Find and validate the client entity
		{
			ClientEntity.Entity = TestWorld->FindReplicatedObjectOnClient(ServerEntity.Entity);
			ENTITY_TEST_NOT_NULL(TEXT("Found replicated entity on client"), ClientEntity.Entity);
			
			ClientEntity.Component_1 = TestWorld->FindReplicatedObjectOnClient(ServerEntity.Component_1);
			ENTITY_TEST_NOT_NULL(TEXT("Found replicated component 1 on client"), ClientEntity.Component_1);
			
			ClientEntity.Component_2 = TestWorld->FindReplicatedObjectOnClient(ServerEntity.Component_2);
			ENTITY_TEST_NOT_NULL(TEXT("Found replicated component 2 on client"), ClientEntity.Component_2);
		}
	});

	AfterEach([this]()
	{
		if (ServerEntity.Entity)
		{
			ServerEntity.Entity->RemoveFromParent();
			FEntityTestHelpers::RemoveTedsEntityData(ServerEntity.Entity);
		}

		ServerEntity = {};

		if (TestWorld.Get())
		{
			TestWorld->TickAll();
		}

		ClientEntity = {};

		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});
	
	Describe("Test subobject API", [this]()
	{
		It("Basic", [this]()
		{
			// Test the stable subobjects that came with the components
			{
				ENTITY_TEST_NOT_NULL(TEXT("Component_1 stable subobject is replicated"), TestWorld->FindReplicatedObjectOnClient(ServerEntity.Component_1->StableSubObject));

				ENTITY_TEST_NOT_NULL(TEXT("Component_2 stable subobject is replicated"), TestWorld->FindReplicatedObjectOnClient(ServerEntity.Component_2->StableSubObject));
			}

			// Create some dynamic subobjects attached to each component.
			verse::test_replication_object* ServerSubObject_1 = NewObject<verse::test_replication_object>(ServerEntity.Component_1);

			verse::test_replication_object* ServerSubObject_2 = NewObject<verse::test_replication_object>(ServerEntity.Component_2);

			UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ServerEntity.Component_1, ServerSubObject_1);
			UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ServerEntity.Component_2, ServerSubObject_2);

			TestWorld->TickAll();

			{
				verse::test_replication_object* ClientSubObject_1 = TestWorld->FindReplicatedObjectOnClient(ServerSubObject_1);
				ENTITY_TEST_NOT_NULL(TEXT("Found replicated subobject 1 on client"), ClientSubObject_1);

				verse::test_replication_object* ClientSubObject_2 = TestWorld->FindReplicatedObjectOnClient(ServerSubObject_2);
				ENTITY_TEST_NOT_NULL(TEXT("Found replicated subobject 2 on client"), ClientSubObject_2);

				ENTITY_TEST_TRUE(TEXT("ClientSubobject_1 outer is component_1"), ClientSubObject_1->GetOuter() == ClientEntity.Component_1);

				ENTITY_TEST_TRUE(TEXT("ClientSubobject_2 outer is component_2"), ClientSubObject_2->GetOuter() == ClientEntity.Component_2);
			}

			// Remove component_1 from the entity
			{
				const bool bRemoved = ServerEntity.Entity->RemoveComponent(ServerEntity.Component_1);
				ENTITY_TEST_TRUE(TEXT("Removed component 1"), bRemoved);
			}

			TestWorld->TickAll();

			// Test the removed components and the subobjects owned by it
			{
				ENTITY_TEST_FALSE(TEXT("Component 1 is no longer replicated"), TestWorld->IsServerObjectReplicated(ServerEntity.Component_1));

				ENTITY_TEST_FALSE(TEXT("Server subobject 1 is no longer replicated"), TestWorld->IsServerObjectReplicated(ServerSubObject_1));

				ENTITY_TEST_FALSE(TEXT("Server stable subobject of component 1 is no longer replicated"), TestWorld->IsServerObjectReplicated(ServerEntity.Component_1->StableSubObject));

				ENTITY_TEST_NULL(TEXT("Client entity does not have a component 1 anymore"), ClientEntity.Entity->GetComponentByType<verse::test_component_creationorder_first>());
			}

			// Add the component back
			ServerEntity.Entity->AddComponentsNative({ServerEntity.Component_1});

			TestWorld->TickAll();

			// Test the re-added component on the client
			{
				ENTITY_TEST_NOT_NULL(TEXT("Component 1 is replicated again"), TestWorld->FindReplicatedObjectOnClient(ServerEntity.Component_1));

				ENTITY_TEST_NOT_NULL(TEXT("Component 1 stable subobject is replicated again"), TestWorld->FindReplicatedObjectOnClient(ServerEntity.Component_1->StableSubObject));

				ENTITY_TEST_FALSE(TEXT("Component 1 dynamic subobject is NOT replicated because we didn't add it back to the replicated list"), TestWorld->IsServerObjectReplicated(ServerSubObject_1));
			}

			// Add the dynamic subobject back in the list
			UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ServerEntity.Component_1, ServerSubObject_1);

			TestWorld->TickAll();

			ENTITY_TEST_NOT_NULL(TEXT("Dynamic subobject is replicated once again"), TestWorld->FindReplicatedObjectOnClient(ServerSubObject_1));

		});

		It("Dynamic Subobjects with a stable subobject", [this]()
		{
			verse::test_subobject_with_subobject* ServerSubObject_1 = NewObject<verse::test_subobject_with_subobject>(ServerEntity.Component_1);
			{
				ServerSubObject_1->Init(ServerEntity.Component_1);
				ServerSubObject_1->SetVarValue(1111);
			}

			TestWorld->TickAll();

			verse::test_subobject_with_subobject* ClientSubObject_1 = TestWorld->FindReplicatedObjectOnClient(ServerSubObject_1);
			{

				ENTITY_TEST_NOT_NULL(TEXT("Dynamic subobject replicated to the client"), ClientSubObject_1);

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject property replicated"), ClientSubObject_1->VarInt.Get() == 1111);

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject's stable subobject is valid"), IsValid(ClientSubObject_1->StableSubObject));

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject's stable subobject bound to stable instance"), ClientSubObject_1->StableSubObject == TestWorld->FindReplicatedObjectOnClient(ServerSubObject_1->StableSubObject));

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject's stable subobject property replicated"), ClientSubObject_1->StableSubObject->VarInt.Get() == 1111);
			}

			// Only remove the stable subobject 
			{
				UE::Net::FSceneGraphNetAPI::RemoveReplicatedSubObject(ServerEntity.Component_1, ServerSubObject_1->StableSubObject);
			}

			TestWorld->TickAll();

			{
				ENTITY_TEST_FALSE(TEXT("Dynamic subobject's stable subobject no longer replicated"), TestWorld->IsServerObjectReplicated(ServerSubObject_1->StableSubObject));
			}

			// Add it back
			{
				const bool bAdded = UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ServerEntity.Component_1, ServerSubObject_1->StableSubObject);

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject's stable subobject added correctly"), bAdded);
			}

			TestWorld->TickAll();

			{
				ENTITY_TEST_NOT_NULL(TEXT("Dynamic subobject's stable subobject is replicated again"), TestWorld->FindReplicatedObjectOnClient(ServerSubObject_1->StableSubObject));

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject's stable subobject bound to the same local instance again"), ClientSubObject_1->StableSubObject == TestWorld->FindReplicatedObjectOnClient(ServerSubObject_1->StableSubObject));
			}

			// Remove the dynamic subobject
			ServerSubObject_1->Uninit();

			TestWorld->TickAll();

			{
				ENTITY_TEST_FALSE(TEXT("Dynamic subobject no longer replicated"), TestWorld->IsServerObjectReplicated(ServerSubObject_1));

				ENTITY_TEST_FALSE(TEXT("Dynamic subobject's stable subobject no longer replicated"), TestWorld->IsServerObjectReplicated(ServerSubObject_1->StableSubObject));

				ENTITY_TEST_FALSE(TEXT("Dynamic subobject is destroyed on the client"), IsValid(ClientSubObject_1));
			}
		});

		It("Subobjects owned by a component removed and added", [this]()
		{
			verse::test_subobject_with_subobject* ServerSubObject_1 = NewObject<verse::test_subobject_with_subobject>(ServerEntity.Component_1);
			{
				ServerSubObject_1->Init(ServerEntity.Component_1);
				ServerSubObject_1->SetVarValue(1111);
			}

			verse::test_subobject_with_subobject* ServerSubObject_2 = NewObject<verse::test_subobject_with_subobject>(ServerEntity.Component_2);
			{
				ServerSubObject_2->Init(ServerEntity.Component_2);
				ServerSubObject_2->SetVarValue(2222);
			}

			TestWorld->TickAll();

			verse::test_subobject_with_subobject* ClientSubObject_1 = TestWorld->FindReplicatedObjectOnClient(ServerSubObject_1);
			{

				ENTITY_TEST_NOT_NULL(TEXT("Dynamic subobject 1 is replicated"), ClientSubObject_1);

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 1 property replicated"), ClientSubObject_1->VarInt.Get() == 1111);

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 1 stable subobject replicated"), IsValid(ClientSubObject_1->StableSubObject));

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 1 stable subobject bound to stable instance"), ClientSubObject_1->StableSubObject == TestWorld->FindReplicatedObjectOnClient(ServerSubObject_1->StableSubObject));

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 1 stable subobject property replicated"), ClientSubObject_1->StableSubObject->VarInt.Get() == 1111);
			}

			verse::test_subobject_with_subobject* ClientSubObject_2 = TestWorld->FindReplicatedObjectOnClient(ServerSubObject_2);
			{

				ENTITY_TEST_NOT_NULL(TEXT("Dynamic subobject 2 is replicated"), ClientSubObject_2);

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 2 property replicated"), ClientSubObject_2->VarInt.Get() == 2222);

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 2 stable subobject replicated"), IsValid(ClientSubObject_2->StableSubObject));

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 2 stable subobject bound to stable instance"), ClientSubObject_2->StableSubObject == TestWorld->FindReplicatedObjectOnClient(ServerSubObject_2->StableSubObject));

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 2 stable subobject property replicated"), ClientSubObject_2->StableSubObject->VarInt.Get() == 2222);
			}

			// Remove the second component
			ServerEntity.Entity->RemoveComponent(ServerEntity.Component_2);

			TestWorld->TickAll();

			{
				ENTITY_TEST_FALSE(TEXT("Dynamic subobject 2 no longer replicated"), TestWorld->IsServerObjectReplicated(ServerSubObject_2));

				ENTITY_TEST_FALSE(TEXT("Dynamic subobject 2's stable subobject no longer replicated"), TestWorld->IsServerObjectReplicated(ServerSubObject_2->StableSubObject));

				ENTITY_TEST_FALSE(TEXT("Dynamic subobject 2 is destroyed"), IsValid(ClientSubObject_2));

				ENTITY_TEST_NULL(TEXT("Component 2 no longer on the client entity"), ClientEntity.Entity->GetComponentByType<verse::test_component_creationorder_second>());
			}

			//Add back the component
			{
				ServerEntity.Entity->AddComponentsNative({ServerEntity.Component_2});
			
				// The SubObject needs to be initialized again to register itself as a subobject in the component
				ServerSubObject_2->Init(ServerEntity.Component_2);
			}

			TestWorld->TickAll();

			{
				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 2 is again replicated"), TestWorld->DoesReplicatedObjectExistOnClient(ServerSubObject_2));

				ENTITY_TEST_TRUE(TEXT("Dynamic subobject 2's stable subobject is replicating again"), TestWorld->DoesReplicatedObjectExistOnClient(ServerSubObject_2->StableSubObject));

				ENTITY_TEST_FALSE(TEXT("Original Client subobject 2 is still destroyed"), IsValid(ClientSubObject_2));

				ENTITY_TEST_NOT_NULL(TEXT("Component 2 exists on the client entity again"), ClientEntity.Entity->GetComponentByType<verse::test_component_creationorder_second>());
			}
		});

		It("SubObjects with Net Conditions", [this]()
		{
			// Test a subobject owned by dynamic component with a NEVER condition
			{
				verse::test_component_never_replicate_condition* ServerComponentNeverCond = ServerEntity.Entity->CreateComponentNative<verse::test_component_never_replicate_condition>();

				ENTITY_TEST_NOT_NULL(TEXT("Component with Never condition added"), ServerComponentNeverCond);

				// Add a dynamic subobject to the NEVER component
				verse::test_replication_object* ServerSubObjectNeverCond = NewObject<verse::test_replication_object>(ServerComponentNeverCond);
				UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ServerComponentNeverCond, ServerSubObjectNeverCond);

				{
					TestWorld->TickAll();

					ENTITY_TEST_FALSE(TEXT("Component with Never condition should not be replicated"), TestWorld->IsServerObjectReplicated(ServerComponentNeverCond));

					ENTITY_TEST_FALSE(TEXT("SubObject parent to the Never component should not be replicated"), TestWorld->IsServerObjectReplicated(ServerSubObjectNeverCond));

					ENTITY_TEST_NULL(TEXT("Component with Never condition should not exist on the client"), ClientEntity.Entity->GetComponentByType<verse::test_component_never_replicate_condition>());
				}
			}

			// Test a subobject owned by dynamic component with a NetGroup condition
			{
				verse::test_component_netgroup_condition* ServerComponentNetGroup = ServerEntity.Entity->CreateComponentNative<verse::test_component_netgroup_condition>();

				ENTITY_TEST_NOT_NULL(TEXT("Component with NetGroup condition added"), ServerComponentNetGroup);

				// Give the component a subobject
				verse::test_replication_object* ServerSubObjectNetGroup = NewObject<verse::test_replication_object>(ServerComponentNetGroup);
				UE::Net::FSceneGraphNetAPI::AddReplicatedSubObject(ServerComponentNetGroup, ServerSubObjectNetGroup);

				// Assign the component to a netgroup
				UNetworkSubsystem* NetSubsystem = ServerContext.World->GetSubsystem<UNetworkSubsystem>();
				ENTITY_TEST_NOT_NULL(TEXT("NetworkSubsystem exists"), NetSubsystem);
				FName EntityTestNetGroup = TEXT("EntityTestNetGroup");
				NetSubsystem->GetNetConditionGroupManager().RegisterSubObjectInGroup(ServerComponentNetGroup, EntityTestNetGroup);

				// Tell Iris to refresh the NetGroup memberships of the component
				// TODO: This should be automated somehow.
				UE::Net::FReplicationSystemUtil::UpdateSubObjectGroupMemberships(ServerComponentNetGroup, ServerContext.World);
				{
					TestWorld->TickAll();

					ENTITY_TEST_TRUE(TEXT("Component with NetGroup should be replicated"), TestWorld->IsServerObjectReplicated(ServerComponentNetGroup));

					ENTITY_TEST_NULL(TEXT("Component with NetGroup should be filtered out on the client"), TestWorld->FindReplicatedObjectOnClient(ServerComponentNetGroup));

					ENTITY_TEST_NULL(TEXT("Component with NetGroup should not exist on the client entity"), ClientEntity.Entity->GetComponentByType<verse::test_component_netgroup_condition>());

					ENTITY_TEST_TRUE(TEXT("SubObject of NetGroup component should be replicated"), TestWorld->IsServerObjectReplicated(ServerSubObjectNetGroup));

					ENTITY_TEST_NULL(TEXT("SubObject of NetGroup component should not exist on the client entity"), TestWorld->FindReplicatedObjectOnClient(ServerSubObjectNetGroup));
				}

				// Now add the client player to the netgroup
				APlayerController* ServerPC = TestWorld->GetServerPlayerControllerOfClient(ClientId);

				ENTITY_TEST_NOT_NULL(TEXT("PlayerController of client 1 exists"), ServerPC);

				ServerPC->IncludeInNetConditionGroup(EntityTestNetGroup);

				{
					TestWorld->TickAll(5);

					ENTITY_TEST_NOT_NULL(TEXT("Component with NetGroup should now be replicated to the client"), TestWorld->FindReplicatedObjectOnClient(ServerComponentNetGroup));

					ENTITY_TEST_NOT_NULL(TEXT("SubObject of component with NetGroup should now be replicated to the client"), TestWorld->FindReplicatedObjectOnClient(ServerSubObjectNetGroup));
				}

				// Now remove the component
				{
					ServerComponentNetGroup->RemoveFromEntity();

					TestWorld->TickAll();

					ENTITY_TEST_FALSE(TEXT("Component with NetGroup should no longer be replicated"), TestWorld->IsServerObjectReplicated(ServerComponentNetGroup));

					ENTITY_TEST_FALSE(TEXT("SubObject of NetGroup component should no longer be replicated"), TestWorld->IsServerObjectReplicated(ServerSubObjectNetGroup));
				}
			}
		});
	});
}

//------------------------------------------------------------------------
// Entity name replication tests
//------------------------------------------------------------------------

BEGIN_DEFINE_SPEC(FEntityReplication_EntityName, "SceneGraph.Replication(EditorOnly).Basic.Debug", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	TSharedPtr<UE::Net::FTestWorlds> TestWorld;
	uint32 ClientId = 0;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;

	verse::simulation_entity* ServerSimulation = nullptr;
	verse::simulation_entity* ClientSimulation = nullptr;

END_DEFINE_SPEC(FEntityReplication_EntityName)

void FEntityReplication_EntityName::Define()
{
	using namespace UE::Net;

	BeforeEach([this]()
	{
		SetupNetTests.BeforeEach();

		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());
		UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
		SetupNetTests.OnTestWorldCreated(*TestPtr);

		ClientId = TestWorld->ConnectNewClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		ServerSimulation = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
		ClientSimulation = ASimulationEntity::GetRootSimulationEntity(ClientContext.World);

		TestWorld->MovePlayerToLocation(ClientId, FVector(0.0));
	});

	AfterEach([this]()
	{
		TestWorld = nullptr;
		SetupNetTests.AfterEach();
	});

	Describe("Test Replicate Entity Name CVar", [this]()
	{
		It("On", [this]()
		{
			SetupNetTests.AddTempCVar(TEXT("Entity.Net.ReplicateEntityName"), true);

			// Default-named entity, ex: entity_1. Should not be replicated
			{
				verse::entity* ServerEntity = NewObject<verse::entity>(ServerSimulation);
				UE_LOGF(LogNet, Display, "Server entity name:%ls", *ServerEntity->GetFName().ToString());
				ServerEntity->CreateComponentNative<verse::replication_component>();
				ServerSimulation->AddEntitiesNative({ServerEntity});

				// Create a dummy client entity so the entity_1 name is already used.
				{
					verse::entity* ClientDummyEntity = NewObject<verse::entity>(ClientSimulation);
					UE_LOGF(LogNet, Display, "Dummy Client name:%ls", *ClientDummyEntity->GetFName().ToString());
				}

				TestWorld->TickAll();

				verse::entity* ClientEntity = TestWorld->FindReplicatedObjectOnClient(ServerEntity);
				ENTITY_TEST_NOT_NULL(TEXT("Default-named entity replicated to the client"), ClientEntity);

				ENTITY_TEST_EQUAL(TEXT("Client entity plain name is the class name"), ClientEntity->GetFName().GetPlainNameString(), FString(TEXT("entity")));

				// Make sure only the server is entity_0 and the client is entity_1
				ENTITY_TEST_FALSE(TEXT("Client entity name index does not match the server"), ServerEntity->GetFName().GetNumber() == ClientEntity->GetFName().GetNumber() );

				ENTITY_TEST_FALSE(TEXT("Client entity name does not the match the server "), ServerEntity->GetFName() == ClientEntity->GetFName());
			}

			// Explicitly named entity: custom name should be replicated
			{
				const FName CustomEntityName(TEXT("CustomEntityName"));
				verse::entity* ServerEntity = NewObject<verse::entity>(ServerSimulation, verse::entity::StaticClass(), CustomEntityName);

				ServerEntity->CreateComponentNative<verse::replication_component>();
				ServerSimulation->AddEntitiesNative({ServerEntity});

				TestWorld->TickAll();

				verse::entity* ClientEntity = TestWorld->FindReplicatedObjectOnClient(ServerEntity);
				ENTITY_TEST_NOT_NULL(TEXT("Custom named entity replicated to client"), ClientEntity);

				ENTITY_TEST_EQUAL(TEXT("Client entity has the same name as the server entity"), ClientEntity->GetFName(), ServerEntity->GetFName());
			}

			// Use ConstructEntity to make an entity with an universally unique name
			{
				verse::entity* ServerEntity = UE::SceneGraphAPI::ConstructEntity(ServerSimulation, verse::entity::StaticClass());
				ServerEntity->CreateComponentNative<verse::replication_component>();
				ServerSimulation->AddEntitiesNative({ServerEntity});

				TestWorld->TickAll();

				verse::entity* ClientEntity = TestWorld->FindReplicatedObjectOnClient(ServerEntity);
				ENTITY_TEST_NOT_NULL(TEXT("UUID-named entity replicated to client"), ClientEntity);

				ENTITY_TEST_EQUAL(TEXT("Client entity has the same UUID name as the server entity"), ClientEntity->GetFName(), ServerEntity->GetFName());
			}

			// Show what happens when the entity name already exists on the client
			{
				const FName NameClash(TEXT("NameClash"));
				verse::entity* ServerEntity = NewObject<verse::entity>(ServerSimulation, verse::entity::StaticClass(), NameClash);
				ServerEntity->CreateComponentNative<verse::replication_component>();
				ServerSimulation->AddEntitiesNative({ServerEntity});

				// Create a different client entity using that name
				verse::entity* ClashingClientEntity = NewObject<verse::entity>(ClientSimulation, verse::entity::StaticClass(), NameClash);

				TestWorld->TickAll();

				verse::entity* ClientEntity = TestWorld->FindReplicatedObjectOnClient(ServerEntity);
				ENTITY_TEST_NOT_NULL(TEXT("Entity with clashing name was replicated to the client"), ClientEntity);

				ENTITY_TEST_TRUE(TEXT("Client entity is different from the existing one with the same name"), ClientEntity != ClashingClientEntity);

				ENTITY_TEST_TRUE(TEXT("Client entity name is different from the server"), ServerEntity->GetName() != ClientEntity->GetName());
			}

		});

		It("Off (default)", [this]()
		{
			SetupNetTests.AddTempCVar(TEXT("Entity.Net.ReplicateEntityName"), false);

			const FName EntityName(TEXT("CustomName"));
			verse::entity* ServerEntity = NewObject<verse::entity>(ServerSimulation, verse::entity::StaticClass(), EntityName);
			ServerEntity->CreateComponentNative<verse::replication_component>();
			ServerSimulation->AddEntitiesNative({ServerEntity});

			TestWorld->TickAll();

			verse::entity* ClientEntity = TestWorld->FindReplicatedObjectOnClient(ServerEntity);
			ENTITY_TEST_NOT_NULL(TEXT("Entity replicated to client"), ClientEntity);

			ENTITY_TEST_NOT_EQUAL(TEXT("Client entity name differs from server when CVar is disabled"), ClientEntity->GetFName(), EntityName);
			ENTITY_TEST_EQUAL(TEXT("Client entity plain name is the class name"), ClientEntity->GetFName().GetPlainNameString(), FString(TEXT("entity")));
		});
	});
}

#if WITH_REPLICATION_COMPONENT_ASYNC_STALL_DEBUG

BEGIN_DEFINE_SPEC(FEntityReplication_DetachDuringPreload, "SceneGraph.Replication(EditorOnly).Preload.Stop Replication", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;

	uint32 ClientId = 0;

	TSharedPtr<UE::Net::FTestWorlds> TestWorld;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;

	verse::simulation_entity* ServerSimulation = nullptr;
	verse::simulation_entity* ClientSimulation = nullptr;

END_DEFINE_SPEC(FEntityReplication_DetachDuringPreload)

void FEntityReplication_DetachDuringPreload::Define()
{
	using namespace UE::Net;

	BeforeEach([this]()
	{
		SetupNetTests.BeforeEach();

		TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>(EReplicationSystem::Iris);
		TestWorld->SetDescription(GetTestFullName());

		SetupNetTests.OnTestWorldCreated(*TestWorld.Get());

		ClientId = TestWorld->ConnectNewClient();

		ServerContext = TestWorld->Server.GetTestContext();
		ClientContext = TestWorld->Clients[ClientId].GetTestContext();

		ServerSimulation = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
		ClientSimulation = ASimulationEntity::GetRootSimulationEntity(ClientContext.World);
	});

	AfterEach([this]()
	{
		if (TestWorld.Get())
		{
			TestWorld->TickAll();
		}

		TestWorld = nullptr;

		SetupNetTests.AfterEach();
	});

	It("Entity stops replication during initial preload", [this]()
	{
		// Detach a dynamic entity from replication while its net-init preload is held,
		// then release the preload and verify the entity was not added back to the scene graph.
		verse::entity* ServerParent = NewObject<verse::entity>(ServerContext.World);
		ServerParent->CreateComponentNative<verse::replication_component>();
		ServerSimulation->AddEntitiesNative({ ServerParent });

		TestWorld->TickAll();

		verse::entity* ClientParent = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerParent, ClientId);
		ENTITY_TEST_NOT_NULL(TEXT("Client parent should exist"), ClientParent);

		verse::FScopedAsyncPreloadStall ForceAsyncPreloadStallScope;

		verse::entity* ServerPreloadingChild = NewObject<verse::entity>(ServerContext.World);
		ServerPreloadingChild->CreateComponentNative<verse::replication_component>();
		ServerParent->AddEntitiesNative({ ServerPreloadingChild });
		ENTITY_TEST_TRUE(TEXT("Server preloading child is simulating"), ServerPreloadingChild->IsSimulating());

		// Registering the server handle stalls the client copy's preload, which starts before the test can reference that copy.
		const FNetRefHandle PreloadingChildHandle = verse::FAsyncPreloadStallSimulator::GetEntityNetRefHandle(ServerPreloadingChild);
		ENTITY_TEST_TRUE(TEXT("Server preloading child should be replicating"), PreloadingChildHandle.IsValid());
		verse::FAsyncPreloadStallSimulator::AddStalledEntity(PreloadingChildHandle);

		TestWorld->TickAll();

		verse::entity* ClientPreloadingChild = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerPreloadingChild, ClientId);
		ENTITY_TEST_NOT_NULL(TEXT("Client preloading child should be instantiated"), ClientPreloadingChild);
		ENTITY_TEST_NULL(TEXT("Client preloading child is not in the scene graph while preloading"), ClientPreloadingChild->GetParentNative());
		ENTITY_TEST_FALSE(TEXT("Client preloading child is not simulating while preloading"), ClientPreloadingChild->IsSimulating());

		// Now stop replicating the preloading entity on the server
		ServerPreloadingChild->RemoveFromParent();

		// Two ticks with no replication assertion: the destroy replicates on the first, the client detach settles on the second, and the server-object helpers ensure on objects that stopped replicating.
		TestWorld->TickAll(2);

		verse::FAsyncPreloadStallSimulator::ReleaseStalledEntity(PreloadingChildHandle);

		// Trigger the preloading finish event
		TestWorld->TickAll();

		// The preloading entity should not have been added by the finish event
		ENTITY_TEST_NULL(TEXT("Client preloading child must not be added to the scene graph by the preload finish event"), ClientPreloadingChild->GetParentNative());
		ENTITY_TEST_FALSE(TEXT("Client preloading child must not be simulating after the preload finish event"), ClientPreloadingChild->IsSimulating());
	});

	It("Component stops replicating while it is still preloading", [this]()
	{
		// Detach a dynamic component from replication while its discovery preload is held,
		// then release the preload and verify the component was not added to the entity.

		verse::entity* ServerEntity = NewObject<verse::entity>(ServerContext.World);
		ServerEntity->CreateComponentNative<verse::replication_component>();
		ServerSimulation->AddEntitiesNative({ ServerEntity });

		TestWorld->TickAll();

		verse::entity* ClientEntity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntity, ClientId);
		ENTITY_TEST_NOT_NULL(TEXT("Client entity should exist"), ClientEntity);

		verse::FScopedAsyncPreloadStall ForceAsyncPreloadStallScope;
		verse::FAsyncPreloadStallSimulator::AddStalledComponentClass(ClientEntity, verse::test_component_asset_anim::StaticClass());

		verse::test_component_asset_anim* ServerPreloadingComponent = ServerEntity->CreateComponentNative<verse::test_component_asset_anim>();
		ENTITY_TEST_NOT_NULL(TEXT("Server preloading component should exist"), ServerPreloadingComponent);

		TestWorld->TickAll();

		verse::test_component_asset_anim* ClientPreloadingComponent = TestWorld->FindReplicatedObjectOnClient<verse::test_component_asset_anim>(ServerPreloadingComponent, ClientId);
		ENTITY_TEST_NOT_NULL(TEXT("Client preloading component should be instantiated on the client"), ClientPreloadingComponent);
		ENTITY_TEST_FALSE(TEXT("Client preloading component is not attached while preloading"), ClientPreloadingComponent->IsInEntity());

		// Detaching the component mid-preload is the point of this test, so the completion callback finding nothing left to add is expected.
		AddExpectedMessagePlain(TEXT("PreloadComponentsAssets had invalid components"), EAutomationExpectedMessageFlags::Contains, -1);

		ENTITY_TEST_TRUE(TEXT("Server preloading component should be removed"), ServerEntity->RemoveComponentOfType<verse::test_component_asset_anim>());

		// Two ticks with no replication assertion: the destroy replicates on the first, the client detach settles on the second, and the server-object helpers ensure on objects that stopped replicating.
		TestWorld->TickAll(2);

		// Finish the real async load first so the released completion fires no later than the next tick.
		FlushAsyncLoading();
		verse::FAsyncPreloadStallSimulator::ReleaseStalledComponentClass(ClientEntity, verse::test_component_asset_anim::StaticClass());

		TestWorld->TickAll();

		ENTITY_TEST_NULL(TEXT("Detached component must not be added to the entity by the released preload"), ClientEntity->GetComponentByType<verse::test_component_asset_anim>());
		ENTITY_TEST_FALSE(TEXT("Detached component must not report being in an entity"), ClientPreloadingComponent->IsInEntity());
	});

	It("Entity stops replicating while a replicated component is still preloading", [this]()
	{
		// Stop replicating an entity while one of its component is still preloading.
		// Then finish the preload and verify nothing was registered onto the detached entity.

		verse::entity* ServerEntity = NewObject<verse::entity>(ServerContext.World);
		ServerEntity->CreateComponentNative<verse::replication_component>();
		ServerSimulation->AddEntitiesNative({ ServerEntity });

		TestWorld->TickAll();

		verse::entity* ClientEntity = TestWorld->FindReplicatedObjectOnClient<verse::entity>(ServerEntity, ClientId);
		ENTITY_TEST_NOT_NULL(TEXT("Client entity should exist"), ClientEntity);

		verse::FScopedAsyncPreloadStall ForceAsyncPreloadStallScope;
		verse::FAsyncPreloadStallSimulator::AddStalledComponentClass(ClientEntity, verse::test_component_asset_anim::StaticClass());

		verse::test_component_asset_anim* ServerPreloadingComponent = ServerEntity->CreateComponentNative<verse::test_component_asset_anim>();
		ENTITY_TEST_NOT_NULL(TEXT("Server preloading component should exist"), ServerPreloadingComponent);

		TestWorld->TickAll();

		verse::test_component_asset_anim* ClientPreloadingComponent = TestWorld->FindReplicatedObjectOnClient<verse::test_component_asset_anim>(ServerPreloadingComponent, ClientId);
		ENTITY_TEST_NOT_NULL(TEXT("Client preloading component should be instantiated on the client"), ClientPreloadingComponent);
		ENTITY_TEST_FALSE(TEXT("Client preloading component is not attached while preloading"), ClientPreloadingComponent->IsInEntity());

		ServerEntity->RemoveFromParent();

		TestWorld->TickAll(2);

		ENTITY_TEST_FALSE(TEXT("The client entity should no longer be simulating"), ClientEntity->IsSimulating());

		// Unblock the preload task
		{
			FlushAsyncLoading();
			verse::FAsyncPreloadStallSimulator::ReleaseStalledComponentClass(ClientEntity, verse::test_component_asset_anim::StaticClass());

			TestWorld->TickAll();
		}

		ENTITY_TEST_NULL(TEXT("The preloading component should not be attached to the not-relevant entity"), ClientEntity->GetComponentByType<verse::test_component_asset_anim>());
		ENTITY_TEST_FALSE(TEXT("The preloading component should not be added to an entity"), ClientPreloadingComponent->IsInEntity());
	});
}

#endif // WITH_REPLICATION_COMPONENT_ASYNC_STALL_DEBUG

} // end namespace FEntityTest

#endif //WITH_AUTOMATION_WORKER
#endif //WITH_EDITOR
