// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ComponentTestSuiteClasses.h"
#include "ComponentTestUtils.h"
#include "Components/LightComponent.h"
#include "CoreGlobals.h"
#include "DecalEntityComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "ExecutionManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "Misc/ScopeExit.h"
#include "NiagaraSystem.h"
#include "ParticleSystemEntityComponent.h"
#include "ParticleSystemProxyActor.h"
#include "SceneGraphMassCVarNames.h"
#include "SphereLightEntityComponent.h"
#include "TransformEntityComponent.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
#include "Editor.h"
#include "UObject/PropertyOptional.h"
#include "VerseVM/VVMNames.h"
#endif

#define LOCTEXT_NAMESPACE "EntityTest"

#if WITH_AUTOMATION_WORKER

//----------------------------------------------------------------------//
// Core Entity tests 
//----------------------------------------------------------------------//
namespace FCoreComponentTest
{
	/*
	 
	BEGIN_DEFINE_SPEC(FComponentTemplateTestFixture, "SceneGraph.Entity.Component", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	END_DEFINE_SPEC(FComponentTemplateTestFixture)

	void FComponentTemplateTestFixture::Define()
	{
		BeforeEach([this]()
		{
		});

		Describe("TODO : ", [this]()
		{
			BeforeEach([this]()
			{
				// TODO: Setup
			});

			It("Create a build test", [this]()
			{
				//
			});

			AfterEach([this]()
			{
				// TODO: Reset
			});
		});

		AfterEach([this]()
		{
		});
	}
	*/

	BEGIN_DEFINE_SPEC(FComponentTemplateTestFixture, "SceneGraph.Entity.Component", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
		FEntityTestHelpers::FEntityTestContext* TestContext = nullptr;
		FExecutionManager* ExecutionManager;
		UWorld* World = nullptr;
		verse::entity* Entity = nullptr;
		verse::transform_component* TransComp = nullptr;
		verse::entity* IntermediateEntity = nullptr;
		verse::entity* ChildEntity = nullptr;
		verse::transform_component* ChildTransComp = nullptr;
		verse::entity* NewParentEntity = nullptr;
		TFunction<FTransform(verse::transform_component*)> GetGlobalFTransformFunc;

		void CreateNewParentEntity()
		{
			NewParentEntity = NewObject<verse::entity>(World);
			check(NewParentEntity);
			FEntityAutomationAccess::NotifyInitialize(NewParentEntity, World);
		}

		// The order of an inventory item drop: the item moves while its descendants still follow it, then it is detached, moved and added to a new parent
		void DetachMoveAndReAddIntermediate(const FTransform& DropTransform)
		{
			verse::transform_component* IntermediateTransComp = IntermediateEntity->GetComponentByType<verse::transform_component>();
			check(IntermediateTransComp);
			IntermediateTransComp->SetGlobalFTransform(FTransform(FVector(100.0, 0.0, 0.0)));
			IntermediateEntity->RemoveFromParentNative();
			IntermediateTransComp->SetGlobalFTransform(DropTransform);
			NewParentEntity->AddEntitiesNative({ IntermediateEntity });
		}

		END_DEFINE_SPEC(FComponentTemplateTestFixture)

	void FComponentTemplateTestFixture::Define()
	{
		BeforeEach([this]()
		{
			UE::SceneGraphUtil::SetIsTestingRuntimeFlow(true);
			UE::SceneGraphUtil::SetIsEnforcingOneComponentOfAType(true);
			ExecutionManager = new FExecutionManager();
			check(ExecutionManager);
			UExecutionSubsystem::Get()->Override(*ExecutionManager);

			TestContext = new FEntityTestHelpers::FEntityTestContext();
			World = TestContext->TestWorld;
			check(World);
			Entity = NewObject<verse::entity>(World);
			check(Entity);
		});

		AfterEach([this]()
		{
			delete TestContext;
			TestContext = nullptr;

			UE::SceneGraphUtil::SetIsTestingRuntimeFlow(false);
			UE::SceneGraphUtil::RestoreIsEnforcingOneComponentOfATypeDefaults();
			
			UExecutionSubsystem::Get()->Reset();
			delete ExecutionManager;

		});

		Describe({"FTransform", "VerseTransform"}, [this](int32 TransformType)
		{
			BeforeEach([this, TransformType]()
			{
				switch(TransformType)
				{
					case 0:
						GetGlobalFTransformFunc = [](verse::transform_component* TransComp)
							{
								return TransComp->GetGlobalFTransform();
							};
						break;
					case 1:
						GetGlobalFTransformFunc = [](verse::transform_component* TransComp)
							{
								FVTransform GlobalTransform = TransComp->GetGlobalTransform();
								return VerseSpatialMath::GetFTransform(GlobalTransform);
							};
						break;
					default:
						checkf(false, TEXT("Unhandled case"));
						break;
				}
			});

			Describe({"Parent/Child", "Parent/Intermediate/Child", "Origin", "Origin On Intermediate"}, [this](int32 Iterator)
			{
				BeforeEach([this, Iterator]()
				{
					switch(Iterator)
					{
						case 0:
							UE::SceneGraphAPI::SetGlobalFTransform(Entity, FTransform::Identity);

							ChildEntity = FEntityAutomationAccess::CreateEntity(Entity);
							check(ChildEntity);
							UE::SceneGraphAPI::SetGlobalFTransform(ChildEntity, FTransform::Identity);
							FEntityAutomationAccess::NotifyInitialize(Entity, World);
							break;
						case 1:
							UE::SceneGraphAPI::SetGlobalFTransform(Entity, FTransform::Identity);

							IntermediateEntity = FEntityAutomationAccess::CreateEntity(Entity);
							check(IntermediateEntity);
							UE::SceneGraphAPI::SetGlobalFTransform(IntermediateEntity, FTransform::Identity);

							ChildEntity = FEntityAutomationAccess::CreateEntity(IntermediateEntity);
							check(ChildEntity);
							UE::SceneGraphAPI::SetGlobalFTransform(ChildEntity, FTransform::Identity);
							FEntityAutomationAccess::NotifyInitialize(Entity, World);
							break;
						case 2:
						{
							UE::SceneGraphAPI::SetGlobalFTransform(Entity, FTransform::Identity);

							ChildEntity = NewObject<verse::entity>(World);
							check(ChildEntity);
							verse::entity_origin* Origin = NewObject<verse::entity_origin>(ChildEntity);
							Origin->SetEntityNative(Entity);
							UE::SceneGraphAPI::SetTransformOrigin(ChildEntity, Origin);
							UE::SceneGraphAPI::SetGlobalFTransform(ChildEntity, FTransform::Identity);
							FEntityAutomationAccess::NotifyInitialize(Entity, World);
							FEntityAutomationAccess::NotifyInitialize(ChildEntity, World);
							break;
						}
						case 3:
						{
							UE::SceneGraphAPI::SetGlobalFTransform(Entity, FTransform::Identity);

							IntermediateEntity = FEntityAutomationAccess::CreateEntity(Entity);
							check(IntermediateEntity);
							UE::SceneGraphAPI::SetGlobalFTransform(IntermediateEntity, FTransform::Identity);

							ChildEntity = NewObject<verse::entity>(World);
							check(ChildEntity);
							verse::entity_origin* Origin = NewObject<verse::entity_origin>(ChildEntity);
							Origin->SetEntityNative(IntermediateEntity);
							UE::SceneGraphAPI::SetTransformOrigin(ChildEntity, Origin);
							UE::SceneGraphAPI::SetGlobalFTransform(ChildEntity, FTransform::Identity);
							FEntityAutomationAccess::NotifyInitialize(Entity, World);
							FEntityAutomationAccess::NotifyInitialize(ChildEntity, World);
							break;
						}
						default:
							checkf(false, TEXT("Unhandled case"));
							break;
					}

					TransComp = Entity->GetComponentByType<verse::transform_component>();
					check(TransComp);

					ChildTransComp = ChildEntity->GetComponentByType<verse::transform_component>();
					check(ChildTransComp);
				});

				It("Without Offset", [this]()
				{
					const FTransform StartTransform = FTransform::Identity;

					FExecutionManager::Get().Execute();

					ENTITY_TEST_TRUE(TEXT("Expecting the transform to not have change position"),  GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));

					const FTransform NewParentTransform(FVector(10.0f, 20.0f, 30.0f));
					TransComp->SetGlobalFTransform(NewParentTransform);

					const FTransform ResultTransform = NewParentTransform;
					ENTITY_TEST_TRUE(TEXT("Expected the transform to move along with parent"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(ResultTransform.GetLocation()));

					FExecutionManager::Get().Execute();

					ENTITY_TEST_TRUE(TEXT("Expected the transform to move along with parent"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(ResultTransform.GetLocation()));
				});

				It("With Offset", [this]()
				{
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));
					ChildTransComp->SetGlobalFTransform(StartTransform);

					FExecutionManager::Get().Execute();

					ENTITY_TEST_TRUE(TEXT("Expecting the transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));

					const FTransform NewParentTransform = StartTransform;
					TransComp->SetGlobalFTransform(NewParentTransform);

					const FTransform ResultTransform = NewParentTransform + StartTransform;
					ENTITY_TEST_TRUE(TEXT("Expecting the transform to move along with parent"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(ResultTransform.GetLocation()));

					FExecutionManager::Get().Execute();

					ENTITY_TEST_TRUE(TEXT("Expected the transform to move along with parent"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(ResultTransform.GetLocation()));
				});

				It("Set Global On Child", [this]()
				{
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));
					ChildTransComp->SetGlobalFTransform(StartTransform);

					FExecutionManager::Get().Execute();

					ENTITY_TEST_TRUE(TEXT("Expecting the transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));

					const FTransform NewChildTransform = FTransform::Identity;
					ChildTransComp->SetGlobalFTransform(NewChildTransform);

					const FTransform ResultTransform = FTransform::Identity;
					ENTITY_TEST_TRUE(TEXT("Expecting the transform to not have change relative position yet"), ChildTransComp->GetLocalFTransform().GetLocation().Equals(ResultTransform.GetLocation()));

					FExecutionManager::Get().Execute();

					ENTITY_TEST_TRUE(TEXT("Expected the transform to move along with parent"), ChildTransComp->GetLocalFTransform().GetLocation().Equals(ResultTransform.GetLocation()));
				});

				It("Set Global On Parent and Child", [this]()
				{
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));

					FExecutionManager::Get().Execute();

					TransComp->SetGlobalFTransform(StartTransform);
					ChildTransComp->SetGlobalFTransform(StartTransform);

					ENTITY_TEST_TRUE(TEXT("Expecting the transform to be at specified offset"), GetGlobalFTransformFunc(TransComp).GetLocation().Equals(StartTransform.GetLocation()));
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the transform to be at specified offset"), GetGlobalFTransformFunc(TransComp).GetLocation().Equals(StartTransform.GetLocation()));
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));
				});

				It("Set Global On Parent and Local Child", [this]()
				{
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));

					FExecutionManager::Get().Execute();

					TransComp->SetGlobalFTransform(StartTransform);
					ChildTransComp->SetLocalFTransform(StartTransform);

					ENTITY_TEST_TRUE(TEXT("Expecting the transform to be at specified offset"), GetGlobalFTransformFunc(TransComp).GetLocation().Equals(StartTransform.GetLocation()));
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(2.0 * StartTransform.GetLocation()));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the transform to be at specified offset"), GetGlobalFTransformFunc(TransComp).GetLocation().Equals(StartTransform.GetLocation()));
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(2.0 * StartTransform.GetLocation()));
				});

				It("Consuming a signal does not re-signal TransformChanged", [this, Iterator]()
				{
					// @Todo support when dependency is done with through the origin
					if (Iterator != 0)
					{
						return;
					}
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));

					FExecutionManager::Get().Execute();

					// The parent set's signal event marks the child's dependent chain
					TransComp->SetGlobalFTransform(StartTransform);

					const uint64 MarkedSerial = FExecutionManager::Get().GetSignalSerial(ChildTransComp->GetTransformChangedConnector());

					// The getter heal consumes the event: fresh value, no new TransformChanged signal
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to follow the parent"),
						GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));

					const uint64 AfterHealSerial = FExecutionManager::Get().GetSignalSerial(ChildTransComp->GetTransformChangedConnector());

					ENTITY_TEST_EQUAL(TEXT("Expecting the consumption heal to not re-signal TransformChanged"), AfterHealSerial, MarkedSerial);
				});

				It("Set during a pending signal re-signals TransformChanged", [this, Iterator]()
				{
					// @Todo support when dependency is done with through the origin
					if (Iterator != 0)
					{
						return;
					}
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));

					FExecutionManager::Get().Execute();

					TransComp->SetGlobalFTransform(StartTransform);

					const uint64 PendingSerial = FExecutionManager::Get().GetSignalSerial(ChildTransComp->GetTransformChangedConnector());

					// A genuine change during the pending window must stay serial-observable
					ChildTransComp->SetGlobalFTransform(FTransform(FVector(100.0f, 0.0f, 0.0f)));

					const uint64 AfterSetSerial = FExecutionManager::Get().GetSignalSerial(ChildTransComp->GetTransformChangedConnector());

					ENTITY_TEST_NOT_EQUAL(TEXT("Expecting a set during the pending window to signal TransformChanged"), AfterSetSerial, PendingSerial);
				});

				It("Losing the parent dependency re-signals TransformChanged", [this, Iterator]()
				{
					// @Todo support when dependency is done with through the origin
					if (Iterator != 0)
					{
						return;
					}
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));

					TransComp->SetGlobalFTransform(StartTransform);
					FExecutionManager::Get().Execute();

					// Consumed and quiet: the child's dependency chain has nothing pending
					const uint64 QuietSerial = FExecutionManager::Get().GetSignalSerial(ChildTransComp->GetTransformChangedConnector());

					// Removing the parent transform un-gates the child's UpdateTransforms; its next run keeps
					// the child's world position by rebasing Local - a change its dependents must hear about
					TransComp->RemoveFromEntity();
					FExecutionManager::Get().Execute();

					ENTITY_TEST_TRUE(TEXT("Expecting the child to keep its world position"),
						GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));
					ENTITY_TEST_NOT_EQUAL(TEXT("Expecting the structural refresh to signal TransformChanged"),
						FExecutionManager::Get().GetSignalSerial(ChildTransComp->GetTransformChangedConnector()), QuietSerial);
				});

				It("Render transform signal reaches a follower without a move", [this]()
				{
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));

					TransComp->SetGlobalFTransform(StartTransform);
					FExecutionManager::Get().Execute();

					// Consumed and quiet: the child's dependency chain has nothing pending
					const uint64 QuietSerial = FExecutionManager::Get().GetSignalSerial(ChildTransComp->GetTransformChangedConnector());

					// Where the parent is drawn changed, not the parent: what draws the child must hear of it all the same
					TransComp->SignalRenderTransformChanged();

					ENTITY_TEST_NOT_EQUAL(TEXT("Expecting the render transform signal to reach the follower's TransformChanged"),
						FExecutionManager::Get().GetSignalSerial(ChildTransComp->GetTransformChangedConnector()), QuietSerial);
				});

				It("Add a Parent transform", [this, Iterator]()
				{
					// @Todo support when dependency is done with through the origin
					if (Iterator != 0)
					{
						return;
					}
					TransComp->RemoveFromEntity();
					FExecutionManager::Get().Execute();

					const FTransform ResultTransform = FTransform::Identity;
					ChildTransComp->SetGlobalFTransform(ResultTransform);
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(ResultTransform.GetLocation()));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(ResultTransform.GetLocation()));

					// Add the parent transform component
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));
					TransComp->SetGlobalFTransform(StartTransform);
					Entity->AddComponents( { TransComp } );
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to stay at same location"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(ResultTransform.GetLocation()));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to stay at same location"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(ResultTransform.GetLocation()));

					TransComp->SetGlobalFTransform(ResultTransform);
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to stay at - start location"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(-StartTransform.GetLocation()));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to stay at - start location"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(-StartTransform.GetLocation()));

				});

				It("Remove a Parent transform", [this, Iterator]()
				{
					// @Todo support when dependency is done with through the origin
					if (Iterator != 0)
					{
						return;
					}
					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));

					FExecutionManager::Get().Execute();
					TransComp->SetGlobalFTransform(StartTransform);
					ChildTransComp->SetGlobalFTransform(StartTransform);

					ENTITY_TEST_TRUE(TEXT("Expecting the transform to be at specified offset"), GetGlobalFTransformFunc(TransComp).GetLocation().Equals(StartTransform.GetLocation()));
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the transform to be at specified offset"), GetGlobalFTransformFunc(TransComp).GetLocation().Equals(StartTransform.GetLocation()));
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to be at specified offset"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));

					// Remove the parent transform
					TransComp->RemoveFromEntity();

					const FTransform ResultTransform = FTransform::Identity;
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to stay at same location"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to stay at same location"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(StartTransform.GetLocation()));
				});

				It("Reparent right after moving keeps the descendant local transform", [this, Iterator]()
				{
					if (Iterator != 1)
					{
						return;
					}
					const FTransform ChildLocalTransform(FVector(10.0, 20.0, 30.0));
					ChildTransComp->SetLocalFTransform(ChildLocalTransform);
					FExecutionManager::Get().Execute();
					CreateNewParentEntity();

					// The move leaves the child's cached global transform stale until its pending update runs
					const FTransform NewIntermediateTransform(FRotator(0.0, 90.0, 0.0), FVector(100.0, 0.0, 0.0));
					UE::SceneGraphAPI::SetGlobalFTransform(IntermediateEntity, NewIntermediateTransform);
					NewParentEntity->AddEntitiesNative({ IntermediateEntity });

					verse::transform_component* IntermediateTransComp = IntermediateEntity->GetComponentByType<verse::transform_component>();
					ENTITY_TEST_TRUE(TEXT("Expecting the intermediate to keep its new transform"), GetGlobalFTransformFunc(IntermediateTransComp).Equals(NewIntermediateTransform));
					ENTITY_TEST_TRUE(TEXT("Expecting the child to keep its local transform"), ChildTransComp->GetLocalFTransform().Equals(ChildLocalTransform));
					ENTITY_TEST_TRUE(TEXT("Expecting the child to follow the intermediate"), GetGlobalFTransformFunc(ChildTransComp).Equals(ChildLocalTransform * NewIntermediateTransform));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the child to keep its local transform"), ChildTransComp->GetLocalFTransform().Equals(ChildLocalTransform));
				});

				It("Detach, move and re-add keeps the descendant local transform", [this, Iterator]()
				{
					if (Iterator != 1)
					{
						return;
					}
					const FTransform ChildLocalTransform(FVector(10.0, 20.0, 30.0));
					ChildTransComp->SetLocalFTransform(ChildLocalTransform);
					FExecutionManager::Get().Execute();
					CreateNewParentEntity();

					const FTransform DropTransform(FRotator(0.0, 90.0, 0.0), FVector(0.0, 0.0, 500.0));
					DetachMoveAndReAddIntermediate(DropTransform);

					verse::transform_component* IntermediateTransComp = IntermediateEntity->GetComponentByType<verse::transform_component>();
					ENTITY_TEST_TRUE(TEXT("Expecting the intermediate to keep its drop transform"), GetGlobalFTransformFunc(IntermediateTransComp).Equals(DropTransform));
					ENTITY_TEST_TRUE(TEXT("Expecting the child to keep its local transform"), ChildTransComp->GetLocalFTransform().Equals(ChildLocalTransform));
					ENTITY_TEST_TRUE(TEXT("Expecting the child to follow the intermediate"), GetGlobalFTransformFunc(ChildTransComp).Equals(ChildLocalTransform * DropTransform));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the child to keep its local transform"), ChildTransComp->GetLocalFTransform().Equals(ChildLocalTransform));
				});

				It("Detach, move and re-add keeps the local transform of a descendant that follows it through an origin", [this, Iterator]()
				{
					if (Iterator != 1)
					{
						return;
					}
					// The origin proxy has the child as its outer, so a rename of the intermediate also renames the outer chain of the proxy
					verse::entity_origin* Origin = NewObject<verse::entity_origin>(ChildEntity);
					Origin->SetEntityNative(IntermediateEntity);
					UE::SceneGraphAPI::SetTransformOrigin(ChildEntity, Origin);

					const FTransform ChildLocalTransform(FVector(10.0, 20.0, 30.0));
					ChildTransComp->SetLocalFTransform(ChildLocalTransform);
					FExecutionManager::Get().Execute();
					CreateNewParentEntity();

					const FTransform DropTransform(FRotator(0.0, 90.0, 0.0), FVector(0.0, 0.0, 500.0));
					DetachMoveAndReAddIntermediate(DropTransform);

					verse::transform_component* IntermediateTransComp = IntermediateEntity->GetComponentByType<verse::transform_component>();
					ENTITY_TEST_TRUE(TEXT("Expecting the intermediate to keep its drop transform"), GetGlobalFTransformFunc(IntermediateTransComp).Equals(DropTransform));
					ENTITY_TEST_TRUE(TEXT("Expecting the child to keep its local transform"), ChildTransComp->GetLocalFTransform().Equals(ChildLocalTransform));
					ENTITY_TEST_TRUE(TEXT("Expecting the child to follow the intermediate"), GetGlobalFTransformFunc(ChildTransComp).Equals(ChildLocalTransform * DropTransform));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the child to keep its local transform"), ChildTransComp->GetLocalFTransform().Equals(ChildLocalTransform));
				});

				It("Reparent to a new parent keeps the global transform", [this, Iterator]()
				{
					if (Iterator != 1)
					{
						return;
					}
					ChildTransComp->SetLocalFTransform(FTransform(FVector(10.0, 20.0, 30.0)));
					FExecutionManager::Get().Execute();
					const FTransform ChildGlobalTransform = GetGlobalFTransformFunc(ChildTransComp);

					const FTransform NewParentTransform(FRotator(0.0, 45.0, 0.0), FVector(-200.0, 50.0, 10.0));
					NewParentEntity = NewObject<verse::entity>(World);
					check(NewParentEntity);
					UE::SceneGraphAPI::SetGlobalFTransform(NewParentEntity, NewParentTransform);
					FEntityAutomationAccess::NotifyInitialize(NewParentEntity, World);

					NewParentEntity->AddEntitiesNative({ ChildEntity });

					const FTransform ExpectedLocalTransform = ChildGlobalTransform.GetRelativeTransform(NewParentTransform);
					ENTITY_TEST_TRUE(TEXT("Expecting the child to keep its global transform"), GetGlobalFTransformFunc(ChildTransComp).Equals(ChildGlobalTransform));
					ENTITY_TEST_TRUE(TEXT("Expecting the child local transform to be relative to the new parent"), ChildTransComp->GetLocalFTransform().Equals(ExpectedLocalTransform));
					FExecutionManager::Get().Execute();
					ENTITY_TEST_TRUE(TEXT("Expecting the child to keep its global transform"), GetGlobalFTransformFunc(ChildTransComp).Equals(ChildGlobalTransform));
					ENTITY_TEST_TRUE(TEXT("Expecting the child local transform to be relative to the new parent"), ChildTransComp->GetLocalFTransform().Equals(ExpectedLocalTransform));
				});

				It("Detach, move and re-add rewrites the descendant local transform when SceneGraph.Transform.KeepLocalWhenDependencyIsUnchanged is false", [this, Iterator]()
				{
					if (Iterator != 1)
					{
						return;
					}
					IConsoleVariable* KeepLocalCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("SceneGraph.Transform.KeepLocalWhenDependencyIsUnchanged"));
					ENTITY_TEST_NOT_NULL(TEXT("Expecting the rollback CVar to exist"), KeepLocalCVar);
					const bool bOldKeepLocal = KeepLocalCVar->GetBool();
					KeepLocalCVar->Set(false, ECVF_SetByCode);
					ON_SCOPE_EXIT
					{
						KeepLocalCVar->Set(bOldKeepLocal, ECVF_SetByCode);
					};

					const FTransform ChildLocalTransform(FVector(10.0, 20.0, 30.0));
					ChildTransComp->SetLocalFTransform(ChildLocalTransform);
					FExecutionManager::Get().Execute();
					CreateNewParentEntity();

					DetachMoveAndReAddIntermediate(FTransform(FRotator(0.0, 90.0, 0.0), FVector(0.0, 0.0, 500.0)));

					ENTITY_TEST_FALSE(TEXT("Expecting the child local transform to be rewritten from its cached global transform"), ChildTransComp->GetLocalFTransform().Equals(ChildLocalTransform));
				});

				AfterEach([this, Iterator]()
				{
					if (NewParentEntity)
					{
						FEntityAutomationAccess::NotifyUninitialize(NewParentEntity, World);
						NewParentEntity = nullptr;
					}

					switch(Iterator)
					{
						case 0:
						case 1:
							FEntityAutomationAccess::NotifyUninitialize(Entity, World);
							break;
						case 2:
						case 3:
							FEntityAutomationAccess::NotifyUninitialize(Entity, World);
							FEntityAutomationAccess::NotifyUninitialize(ChildEntity, World);
							break;
						default:
							checkf(false, TEXT("Unhandled case"))
							break;				}
				});
			});

			Describe("Add 2 children and set transform immediately", [this]()
			{
				It("", [this]()
				{
					UE::SceneGraphAPI::SetLocalFTransform(Entity, FTransform::Identity);
					IntermediateEntity = FEntityAutomationAccess::CreateEntity(Entity);
					ChildEntity = FEntityAutomationAccess::CreateEntity(IntermediateEntity);
					UE::SceneGraphAPI::SetLocalFTransform(IntermediateEntity, FTransform::Identity);
					UE::SceneGraphAPI::SetLocalFTransform(ChildEntity, FTransform::Identity);

					FEntityAutomationAccess::NotifyInitialize(Entity, World);

					const FTransform StartTransform(FVector(10.0f, 20.0f, 30.0f));
					UE::SceneGraphAPI::SetLocalFTransform(IntermediateEntity, StartTransform);
					UE::SceneGraphAPI::SetLocalFTransform(ChildEntity, StartTransform);

					ChildTransComp = ChildEntity->GetComponentByType<verse::transform_component>();
					check(ChildTransComp);

					ENTITY_TEST_TRUE(TEXT("Expecting the child transform to be offseted by its parent location"), GetGlobalFTransformFunc(ChildTransComp).GetLocation().Equals(2.0*StartTransform.GetLocation()));
				});

				AfterEach([this]()
				{
					FEntityAutomationAccess::NotifyUninitialize(Entity, World);
				});
			});
		});

		Describe("GetComponentKeyType", [this]()
		{
			It("Ensure GetComponentKeyType for subtype of component with <final_super> is not the same as for base type", [this]()
			{
				const TSubclassOf<verse::component> ComponentKeyBase = verse::component::GetComponentKeyType(verse::component::StaticClass());
				const TSubclassOf<verse::component> ComponentKeySubtype = verse::component::GetComponentKeyType(verse::test_component_key_component_base::StaticClass());
				ENTITY_TEST_FALSE(TEXT("Expecting to get a different component key for base component type"), ComponentKeySubtype == ComponentKeyBase);
			});

			It("GetComponentKeyType for components inheriting from a subtype of a component with <final_super> ", [this]()
			{
				const TSubclassOf<verse::component> ComponentKeySubtype = verse::component::GetComponentKeyType(verse::test_component_key_component_base::StaticClass());
				const TSubclassOf<verse::component> ComponentKeySubtypeA = verse::component::GetComponentKeyType(verse::test_component_key_component_a::StaticClass());
				const TSubclassOf<verse::component> ComponentKeySubtypeB = verse::component::GetComponentKeyType(verse::test_component_key_component_b::StaticClass());
				ENTITY_TEST_TRUE(TEXT("Expecting to get base component key for base component type"), ComponentKeySubtypeA ==  ComponentKeySubtype);
				ENTITY_TEST_TRUE(TEXT("Expecting to get base component key for base component type"), ComponentKeySubtypeB == ComponentKeySubtype);
			});
		});
	}

	/** Which implementation particle_system_component hosts its effect on, as SceneGraph.ParticleSystem.DirectSimulation picks it. */
	enum class EParticleSystemHost : uint8
	{
		ProxyActor,
		Direct,
	};

	BEGIN_DEFINE_SPEC(FDrawnPoseTestFixture, "SceneGraph.Entity.Component.DrawnPose", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
		TUniquePtr<FEntityTestHelpers::FEntityTestContext> TestContext;
		UWorld* World = nullptr;
		verse::entity* Entity = nullptr;
		verse::transform_component* TransComp = nullptr;
		bool bEntityInScene = false;
		/** The particle system asset only references its system by path. */
		TStrongObjectPtr<UNiagaraSystem> EmptyNiagaraSystem;

		/**
		 * Gives Component a Niagara system with nothing in it, so that it gets a host at all. A fully loaded system with no emitters
		 * requires nothing of its host, so either host can take it.
		 */
		bool AssignEmptyNiagaraSystem(verse::particle_system_component& Component)
		{
			EmptyNiagaraSystem.Reset(NewObject<UNiagaraSystem>(GetTransientPackage(), NAME_None, RF_Transient));
		#if WITH_EDITORONLY_DATA
			// A new system has script objects but no graph for them, which the editor work in its first full load ensures on.
			// This marks it fully loaded instead, with its requirements computed.
			EmptyNiagaraSystem->ResetToEmptySystem();
		#endif
			verse::particle_system* Asset = NewObject<verse::particle_system>(&Component, NAME_None, RF_Transient);
			Asset->SetFromAsset(EmptyNiagaraSystem.Get());

			// A private Verse field, so written through its property as Verse would write it
			for (TFieldIterator<FObjectPropertyBase> It(Component.GetClass()); It; ++It)
			{
				if (It->PropertyClass != nullptr && It->PropertyClass->IsChildOf(verse::particle_system::StaticClass()))
				{
					It->SetObjectPropertyValue_InContainer(&Component, Asset);
					return Asset->Get<UNiagaraSystem>() == EmptyNiagaraSystem.Get();
				}
			}
			return false;
		}

		void TickWorld()
		{
			// Tick functions run at most once per GFrameCounter.
			// The ExecutionManager and the end-of-frame updates hang off the engine loop, which a test world never reaches.
			++GFrameCounter;
			World->Tick(LEVELTICK_All, 0.016f);
			FExecutionManager::Get().Execute();
			World->SendAllEndOfFrameUpdates();
		}

		/** Where the first actor of the given class in the test world is, unset when it has none: a proxy actor has no accessor outside the editor */
		template <typename TProxyActor>
		TOptional<FVector> FindProxyActorLocation() const
		{
			const TActorIterator<TProxyActor> ProxyActor(World);
			return ProxyActor ? TOptional<FVector>(ProxyActor->GetActorLocation()) : NullOpt;
		}

		/**
		 * Adds the entity to the scene while the world's movement handler draws it away from where it is simulated, then moves and ends that offset.
		 * What presents the entity is expected where the entity is drawn: when it is created, and on every signal of the transform after that.
		 */
		void TestPresentationFollowsDrawnPose(TFunctionRef<TOptional<FVector>()> GetPresentedLocation)
		{
			const FVector SimulatedLocation = TransComp->GetGlobalFTransform().GetLocation();

			FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*World);
			Handler.Drawn = TransComp;
			Handler.Simulated = TransComp->GetGlobalFTransform();
			Handler.Offset = FVector(300.0, 0.0, 0.0);

			FEntityAutomationAccess::NotifyInitialize(Entity, World);
			FEntityAutomationAccess::NotifyAddedToScene(Entity, World);
			bEntityInScene = true;

			// Read before anything ticks, so only the creation placed it
			TOptional<FVector> Presented = GetPresentedLocation();
			ENTITY_TEST_TRUE(TEXT("Expecting the entity to be presented once it is in the scene"), Presented.IsSet());
			TestTrue(TEXT("Expecting the presentation to be created where the entity is drawn"), Presented->Equals(SimulatedLocation + Handler.Offset));

			// The nodes registered at scene entry are placed in the graph by the first Execute: a signal raised before it waits a frame
			TickWorld();

			Handler.Offset = FVector(0.0, 150.0, 0.0);
			TransComp->SignalRenderTransformChanged();
			TickWorld();

			Presented = GetPresentedLocation();
			ENTITY_TEST_TRUE(TEXT("Expecting the entity to still be presented"), Presented.IsSet());
			TestTrue(TEXT("Expecting the presentation to move to where the entity is drawn, on the transform's signal alone"), Presented->Equals(SimulatedLocation + Handler.Offset));

			Handler.Drawn = nullptr;
			TransComp->SignalRenderTransformChanged();
			TickWorld();

			Presented = GetPresentedLocation();
			ENTITY_TEST_TRUE(TEXT("Expecting the entity to be presented to the end"), Presented.IsSet());
			TestTrue(TEXT("Expecting the presentation to be back where the entity is simulated"), Presented->Equals(SimulatedLocation));
		}
	END_DEFINE_SPEC(FDrawnPoseTestFixture)

	void FDrawnPoseTestFixture::Define()
	{
		BeforeEach([this]()
		{
			TestContext = MakeUnique<FEntityTestHelpers::FEntityTestContext>(EWorldType::Game);
			World = TestContext->TestWorld;
			check(World);
			UE::SceneGraphUtil::SetIsTestingRuntimeFlow(true);

			// Away from the origin, where a proxy actor spawns, so one that was never placed can't pass for one that was
			Entity = NewObject<verse::entity>(World);
			check(Entity);
			UE::SceneGraphAPI::SetGlobalFTransform(Entity, FTransform(FVector(100.0, 200.0, 300.0)));
			TransComp = Entity->GetComponentByType<verse::transform_component>();
			check(TransComp);
		});

		AfterEach([this]()
		{
			if (bEntityInScene)
			{
				FEntityTestHelpers::RemoveTedsEntityData(Entity);
				FEntityAutomationAccess::Shutdown(Entity, World);
			}
			bEntityInScene = false;
			Entity = nullptr;
			TransComp = nullptr;
			EmptyNiagaraSystem.Reset();
			UE::SceneGraphUtil::SetIsTestingRuntimeFlow(false);
			World = nullptr;
			TestContext.Reset();
		});

		It("Light proxy follows its drawn entity", [this]()
		{
			// This spec checks the light proxy, which a light only gets with Mass light rendering off
			const FScopedCVar<bool> MassLightsCVar(UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, false);
			const IConsoleVariable* MassLights = IConsoleManager::Get().FindConsoleVariable(UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName);
			ENTITY_TEST_NOT_NULL(TEXT("Expecting the Mass light rendering cvar"), MassLights);
			ENTITY_TEST_TRUE(TEXT("Expecting the scope to turn Mass light rendering off"), !MassLights->GetBool());

			const verse::sphere_light_component* Light = Entity->GetOrCreateComponentByType<verse::sphere_light_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Expecting a light component"), Light);

			TestPresentationFollowsDrawnPose([Light]() -> TOptional<FVector>
			{
				const ULightComponent* ProxyLight = Light->GetProxyLightComponent();
				return ProxyLight ? TOptional<FVector>(ProxyLight->GetComponentLocation()) : NullOpt;
			});
		});

		Describe("Particle system follows its drawn entity", [this]()
		{
			for (const EParticleSystemHost Host : { EParticleSystemHost::ProxyActor, EParticleSystemHost::Direct })
			{
				It(Host == EParticleSystemHost::ProxyActor ? TEXT("on the proxy actor host") : TEXT("on the direct host"), [this, Host]()
				{
					const FScopedCVar<int32> DirectSimulationCVar(TEXT("SceneGraph.ParticleSystem.DirectSimulation"), Host == EParticleSystemHost::ProxyActor ? 1 : 2);

					verse::particle_system_component* ParticleSystem = Entity->GetOrCreateComponentByType<verse::particle_system_component>();
					ENTITY_TEST_NOT_NULL(TEXT("Expecting a particle system component"), ParticleSystem);
					ENTITY_TEST_TRUE(TEXT("Expecting the component to take an empty Niagara system"), AssignEmptyNiagaraSystem(*ParticleSystem));

					TestPresentationFollowsDrawnPose([this, ParticleSystem, Host]() -> TOptional<FVector>
					{
						// A direct host has no actor, so an actor here means the CVar didn't pick the host under test.
						const bool bHasProxyActor = FindProxyActorLocation<AParticleSystemProxyActor>().IsSet();
						TestEqual(TEXT("Expecting the effect on the host under test"), bHasProxyActor, Host == EParticleSystemHost::ProxyActor);

						// The empty system is idle as soon as it plays, and an idle host stops following its entity.
						ParticleSystem->SetDebugHostFinishing();

						const TOptional<FTransform> HostTransform = ParticleSystem->GetDebugHostTransform();
						return HostTransform ? TOptional<FVector>(HostTransform->GetLocation()) : NullOpt;
					});
				});
			}
		});

		It("Decal proxy follows its drawn entity", [this]()
		{
			const verse::decal_component* Decal = Entity->GetOrCreateComponentByType<verse::decal_component>();
			ENTITY_TEST_NOT_NULL(TEXT("Expecting a decal component"), Decal);

			TestPresentationFollowsDrawnPose([this]() -> TOptional<FVector>
			{
				return FindProxyActorLocation<ADecalProxyActor>();
			});
		});
	}

#if WITH_EDITOR
	BEGIN_DEFINE_SPEC(FTransformOriginAuthoringTestFixture, "SceneGraph.Entity.Component.TransformOriginAuthoring", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
		FEntityTestHelpers::FEntityTestContext* TestContext = nullptr;
		FExecutionManager* ExecutionManager = nullptr;
		verse::entity* Root = nullptr;
		verse::entity* Cube = nullptr;
		verse::entity* Cone = nullptr;
		verse::entity* Sphere = nullptr;
		verse::entity* Other = nullptr;

		static FProperty* FindTransformProperty(const TCHAR* VerseName)
		{
			FProperty* Property = verse::transform_component::StaticClass()->FindPropertyByName(::Verse::Names::VersePropToUEFName(VerseName));
			check(Property);
			return Property;
		}

		static void WriteOriginProperty(verse::transform_component* TransComp, FProperty* Property, const TOptional<TInterfaceInstance<verse::origin>>& Value)
		{
			*Property->ContainerPtrToValuePtr<TOptional<TInterfaceInstance<verse::origin>>>(TransComp) = Value;
		}

		static UObject* ReadOriginObject(verse::transform_component* TransComp, FProperty* Property)
		{
			const TOptional<TInterfaceInstance<verse::origin>>& Value = *Property->ContainerPtrToValuePtr<TOptional<TInterfaceInstance<verse::origin>>>(TransComp);
			return Value.IsSet() ? Value.GetValue().GetObject().Get() : nullptr;
		}

		// Mimics a Details panel edit: writes OriginInternal directly, bypassing SetOrigin(). An inner value edit is reported
		// with the optional's value property as the member and OriginInternal as the chain's active member node.
		void EditOriginProperty(const TOptional<TInterfaceInstance<verse::origin>>& NewOrigin, bool bEditInnerValue = false)
		{
			verse::transform_component* TransComp = Sphere->GetComponentByType<verse::transform_component>();
			FProperty* OriginProperty = FindTransformProperty(TEXT("OriginInternal"));
			FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(OriginProperty);
			check(TransComp && (!bEditInnerValue || OptionalProperty));
			FProperty* EditedProperty = bEditInnerValue ? OptionalProperty->GetValueProperty() : OriginProperty;

			FEditPropertyChain Chain;
			Chain.AddTail(OriginProperty);
			if (bEditInnerValue)
			{
				Chain.AddTail(EditedProperty);
				Chain.SetActiveMemberPropertyNode(OriginProperty);
			}
			TransComp->PreEditChange(Chain);
			WriteOriginProperty(TransComp, OriginProperty, NewOrigin);
			FPropertyChangedEvent Event(EditedProperty);
			FPropertyChangedChainEvent ChainEvent(Chain, Event);
			TransComp->PostEditChangeChainProperty(ChainEvent);
			FExecutionManager::Get().Execute();
		}

		TInterfaceInstance<verse::origin> MakeOrigin(verse::entity* Target)
		{
			verse::entity_origin* Origin = NewObject<verse::entity_origin>(Sphere);
			Origin->SetEntityNative(Target);
			return TInterfaceInstance<verse::origin>(Origin);
		}

		// Authoring moves remove and re-add the moved entity's subtree
		bool DoesSphereFollow(verse::entity* Moved)
		{
			const FVector SphereStart = UE::SceneGraphAPI::GetGlobalFTransform(Sphere).GetLocation();
			const FVector Offset(10.0, 20.0, 30.0);
			UE::SceneGraphAPI::SetGlobalFTransform(Moved, FTransform(UE::SceneGraphAPI::GetGlobalFTransform(Moved).GetLocation() + Offset));
			FExecutionManager::Get().Execute();
			return UE::SceneGraphAPI::GetGlobalFTransform(Sphere).GetLocation().Equals(SphereStart + Offset);
		}
	END_DEFINE_SPEC(FTransformOriginAuthoringTestFixture)

	void FTransformOriginAuthoringTestFixture::Define()
	{
		BeforeEach([this]()
		{
			UE::SceneGraphUtil::SetIsTestingRuntimeFlow(false);
			ExecutionManager = new FExecutionManager();
			UExecutionSubsystem::Get()->Override(*ExecutionManager);

			TestContext = new FEntityTestHelpers::FEntityTestContext(EWorldType::Editor);
			UWorld* World = TestContext->TestWorld;
			Root = NewObject<verse::entity>(World, NAME_None, RF_Transactional);
			Cube = FEntityAutomationAccess::CreateEntity(Root);
			Cone = FEntityAutomationAccess::CreateEntity(Cube);
			Sphere = FEntityAutomationAccess::CreateEntity(Cone);
			Other = FEntityAutomationAccess::CreateEntity(Root);
			for (verse::entity* Entity : { Cube, Cone, Sphere, Other })
			{
				UE::SceneGraphAPI::SetGlobalFTransform(Entity, FTransform::Identity);
			}
			FEntityAutomationAccess::NotifyInitialize(Root, World);

			// A raw entity origin gets a new proxy object on every rebuild, unlike an in-entity entity_origin
			UE::SceneGraphAPI::SetTransformOrigin(Sphere, TInterfaceInstance<verse::origin>(Cube));
			FExecutionManager::Get().Execute();
		});

		AfterEach([this]()
		{
			GEditor->ResetTransaction(FText::FromString(TEXT("TransformOriginAuthoring teardown")));
			FEntityAutomationAccess::Shutdown(Root, TestContext->TestWorld);
			Root = Cube = Cone = Sphere = Other = nullptr;
			delete TestContext;
			TestContext = nullptr;

			UExecutionSubsystem::Get()->Reset();
			delete ExecutionManager;
			ExecutionManager = nullptr;
		});

		It("Changing the origin property rebinds the origin", [this]()
		{
			EditOriginProperty(MakeOrigin(Cone));
			ENTITY_TEST_TRUE(TEXT("Expecting the sphere to follow its new origin"), DoesSphereFollow(Cone));
		});

		// The optional's inner value property shares OriginInternal's name, so a member name check covers both nodes
		It("Changing the origin's inner value rebinds the origin", [this]()
		{
			EditOriginProperty(MakeOrigin(Cone), /*bEditInnerValue*/true);
			ENTITY_TEST_TRUE(TEXT("Expecting the sphere to follow its new origin"), DoesSphereFollow(Cone));
		});

		It("Clearing the origin property falls back to the parent", [this]()
		{
			EditOriginProperty(TOptional<TInterfaceInstance<verse::origin>>());
			ENTITY_TEST_TRUE(TEXT("Expecting the sphere to follow its parent"), DoesSphereFollow(Cone));
		});

		It("Reinitializing keeps the origin and the local transform", [this]()
		{
			const FTransform LocalTransform(FVector(1.0, 2.0, 3.0));
			UE::SceneGraphAPI::SetLocalFTransform(Sphere, LocalTransform);
			FExecutionManager::Get().Execute();
			ENTITY_TEST_TRUE(TEXT("Expecting the sphere to keep its edited local transform"), UE::SceneGraphAPI::GetLocalFTransform(Sphere).Equals(LocalTransform));
			ENTITY_TEST_TRUE(TEXT("Expecting the sphere to follow its origin"), DoesSphereFollow(Cube));
			ENTITY_TEST_TRUE(TEXT("Expecting the sphere to keep its local transform"), UE::SceneGraphAPI::GetLocalFTransform(Sphere).Equals(LocalTransform));
		});

		Describe("Undo", [this]()
		{
			BeforeEach([this]()
			{
				GEditor->BeginTransaction(FText::FromString(TEXT("EditOrigin")));
				EditOriginProperty(MakeOrigin(Other));
				GEditor->EndTransaction();
				ENTITY_TEST_TRUE(TEXT("Expecting the undo to succeed"), GEditor->UndoTransaction());
				FExecutionManager::Get().Execute();
			});

			// Checks redo before moving anything: authoring moves are transactions and would clear the redo buffer
			It("Redo rebinds the edited origin", [this]()
			{
				ENTITY_TEST_TRUE(TEXT("Expecting the redo to succeed"), GEditor->RedoTransaction());
				FExecutionManager::Get().Execute();
				ENTITY_TEST_TRUE(TEXT("Expecting the sphere to follow the redone origin"), DoesSphereFollow(Other));
			});

			It("Undo rebinds the previous origin", [this]()
			{
				ENTITY_TEST_FALSE(TEXT("Expecting the sphere to ignore the undone origin"), DoesSphereFollow(Other));
				ENTITY_TEST_FALSE(TEXT("Expecting the sphere to ignore its parent"), DoesSphereFollow(Cone));
				ENTITY_TEST_TRUE(TEXT("Expecting the sphere to follow the restored origin"), DoesSphereFollow(Cube));
			});
		});

		Describe("Invalid data", [this]()
		{
			It("A garbage origin proxy is rebuilt on initialization", [this]()
			{
				verse::transform_component* TransComp = Sphere->GetComponentByType<verse::transform_component>();
				FProperty* ProxyProperty = FindTransformProperty(TEXT("OriginProxyInternal"));
				UObject* OldProxy = ReadOriginObject(TransComp, ProxyProperty);
				ENTITY_TEST_NOT_NULL(TEXT("Expecting an origin proxy"), OldProxy);
				OldProxy->MarkAsGarbage();

				// Any authoring edit reinitializes the entity
				UE::SceneGraphAPI::SetLocalFTransform(Sphere, FTransform(FVector(1.0, 2.0, 3.0)));
				FExecutionManager::Get().Execute();
				UObject* NewProxy = ReadOriginObject(TransComp, ProxyProperty);
				ENTITY_TEST_TRUE(TEXT("Expecting a valid rebuilt proxy"), IsValid(NewProxy) && NewProxy != OldProxy);
				ENTITY_TEST_TRUE(TEXT("Expecting the sphere to follow its origin"), DoesSphereFollow(Cube));
			});

			// Iris can run rep notifies before the component is bound to its entity
			It("Rep notifies on a component without an entity do not crash", [this]()
			{
				verse::transform_component* Unbound = NewObject<verse::transform_component>(TestContext->TestWorld);
				for (const TCHAR* VerseName : { TEXT("OriginProxyInternal"), TEXT("LocalTransformInternal") })
				{
					UFunction* RepNotify = Unbound->FindFunction(FindTransformProperty(VerseName)->GetRepNotifyFunc());
					ENTITY_TEST_NOT_NULL(TEXT("Expecting a rep notify"), RepNotify);
					TArray<uint8> Parms;
					Parms.SetNumZeroed(RepNotify->ParmsSize);
					Unbound->ProcessEvent(RepNotify, Parms.GetData());
				}
			});
		});
	}
#endif // WITH_EDITOR
}

#endif // WITH_AUTOMATION_WORKER

#undef LOCTEXT_NAMESPACE
