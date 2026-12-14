// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "AutoRTFM.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Entity.h"
#include "GameFramework/Actor.h"
#include "LevelEntity.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "NiagaraComponent.h"
#include "NiagaraEffectType.h"
#include "NiagaraSystem.h"
#include "ParticleSystemEntityComponent.h"

namespace SceneGraphClosedParticleSystemTestPrivate
{
	UNiagaraComponent* GetProxyNiagaraComponent(const verse::particle_system_component* Component)
	{
		if (!Component)
		{
			return nullptr;
		}
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		return Component->GetDebugNiagaraComponent();
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
	}

	UNiagaraSystem* CreateTransientTestSystem(UNiagaraEffectType* EffectType)
	{
		UNiagaraSystem* DefaultSystem = LoadObject<UNiagaraSystem>(nullptr, TEXT("/Niagara/DefaultAssets/DefaultSystem.DefaultSystem"));
		if (!DefaultSystem)
		{
			return nullptr;
		}

		UNiagaraSystem* TestSystem = DuplicateObject<UNiagaraSystem>(DefaultSystem, GetTransientPackage());
		if (!TestSystem)
		{
			return nullptr;
		}
		TestSystem->SetFlags(RF_Transient);
		if (EffectType)
		{
			TestSystem->SetEffectType(EffectType);
		}
		if (TestSystem->HasOutstandingCompilationRequests(true))
		{
			TestSystem->WaitForCompilationComplete(true);
			TestSystem->PollForCompilationComplete();
		}
		return TestSystem;
	}

	UNiagaraEffectType* CreateCappedSpawnOnlyEffectType(int32 MaxInstances)
	{
		UNiagaraEffectType* EffectType = NewObject<UNiagaraEffectType>(GetTransientPackage(), NAME_None, RF_Transient);
		EffectType->UpdateFrequency = ENiagaraScalabilityUpdateFrequency::SpawnOnly;
		EffectType->CullReaction = ENiagaraCullReaction::DeactivateImmediate;
		EffectType->SignificanceHandler = nullptr;

		FNiagaraSystemScalabilitySettings Settings;
		Settings.bCullMaxInstanceCount = true;
		Settings.MaxInstances = MaxInstances;
		EffectType->SystemScalabilitySettings.Settings.Add(Settings);

		return EffectType;
	}

	verse::particle_system_component* CreateParticleSystemComponent(verse::entity* Entity, UNiagaraSystem* System)
	{
		verse::particle_system_component* Component = NewObject<verse::particle_system_component>(Entity, NAME_None, RF_Transient);
		Component->SetEnabled(true);
		Component->SetAutoPlay(true);
		Component->SetAutoPlayInEditor(true);
		if (verse::particle_system* ParticleAsset = Component->GetParticleSystem())
		{
			ParticleAsset->SetAssetPath(System->GetPathName());
		}
		return Component;
	}
} // namespace SceneGraphClosedParticleSystemTestPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphClosedParticleSystemLifecycleTest,
	"System.Engine.EntityFramework.ClosedLifecycle.ParticleSystem.Lifecycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSceneGraphClosedParticleSystemLifecycleTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphClosedParticleSystemTestPrivate;

	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return true;
	}

	const FScopedCVar<int32> DisableDirectSimulation(TEXT("SceneGraph.ParticleSystem.DirectSimulation"), 0);

	UNiagaraSystem* TestSystem = CreateTransientTestSystem(nullptr);
	if (!TestNotNull(TEXT("Transient Niagara system created"), TestSystem))
	{
		return false;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	verse::entity* Entity = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity()->CreateEntityNative();
	verse::particle_system_component* Particle = CreateParticleSystemComponent(Entity, TestSystem);

	// Record assertions in open code so they survive an abort. Evaluate the conditions in closed code.
	auto Observe = [&] AUTORTFM_ENABLE (const TCHAR* What, bool bValue)
	{
		AutoRTFM::Open([&]() { TestTrue(What, bValue); });
	};

	auto CheckAdded = [&] AUTORTFM_ENABLE ()
	{
		UNiagaraComponent* NiagaraComp = GetProxyNiagaraComponent(Particle);
		Observe(TEXT("Addition creates proxy immediately"), NiagaraComp != nullptr);
		if (NiagaraComp)
		{
			Observe(TEXT("Proxy has assigned Niagara system"), NiagaraComp->GetAsset() == TestSystem);
			Observe(TEXT("Added actor is in level immediately"), World->PersistentLevel->Actors.Contains(NiagaraComp->GetOwner()));
		}
	};

	const int32 ActorSlotsBefore = World->PersistentLevel->Actors.Num();
	TestTrue(TEXT("Creation aborts"), AutoRTFM::Transact([&]()
	{
		Entity->AddComponentsNative({Particle});
		CheckAdded();
		AutoRTFM::AbortTransaction();
	}) == AutoRTFM::ETransactionResult::AbortedByRequest);
	TestNull(TEXT("Creation abort restores handle"), GetProxyNiagaraComponent(Particle));
	TestNull(TEXT("Creation abort restores membership"), Entity->GetComponentByType<verse::particle_system_component>());
	TestEqual(TEXT("Creation abort restores actor slots"), World->PersistentLevel->Actors.Num(), ActorSlotsBefore);

	TestTrue(TEXT("Creation commits"), AutoRTFM::Transact([&]()
	{
		Entity->AddComponentsNative({Particle});
		CheckAdded();
	}) == AutoRTFM::ETransactionResult::Committed);

	UNiagaraComponent* ProxyNiagara = GetProxyNiagaraComponent(Particle);
	if (!TestNotNull(TEXT("Committed proxy"), ProxyNiagara))
	{
		return false;
	}
	AActor* Proxy = ProxyNiagara->GetOwner();
	TestTrue(TEXT("Proxy is transient"), Proxy->HasAnyFlags(RF_Transient));
	if (FApp::CanEverRender())
	{
		TestTrue(TEXT("Proxy Niagara component activates on commit"), ProxyNiagara->IsActive());
	}

	auto Remove = [&] AUTORTFM_ENABLE ()
	{
		Entity->RemoveComponentsNative({Particle});
		Observe(TEXT("Removal clears handle immediately"), GetProxyNiagaraComponent(Particle) == nullptr);
		Observe(TEXT("Removal clears component membership immediately"), Entity->GetComponentByType<verse::particle_system_component>() == nullptr);
	};

	auto CheckDestroyed = [&](AActor* RemovedProxy)
	{
		TestTrue(TEXT("Committed removal destroys actor"), !IsValid(RemovedProxy) || RemovedProxy->IsActorBeingDestroyed());
		TestTrue(TEXT("Committed removal clears level membership"), !World->PersistentLevel->Actors.Contains(RemovedProxy));
	};

	auto CheckRestored = [&]()
	{
		TestTrue(TEXT("Abort restores live actor"), IsValid(Proxy) && !Proxy->IsActorBeingDestroyed());
		TestTrue(TEXT("Abort restores proxy handle"), GetProxyNiagaraComponent(Particle) == ProxyNiagara);
		TestTrue(TEXT("Abort restores entity membership"), Entity->GetComponentByType<verse::particle_system_component>() == Particle);
		TestTrue(TEXT("Abort restores level membership"), World->PersistentLevel->Actors.Contains(Proxy));
	};

	TestTrue(TEXT("Removal aborts"), AutoRTFM::Transact([&]()
	{
		Remove();
		AutoRTFM::AbortTransaction();
	}) == AutoRTFM::ETransactionResult::AbortedByRequest);
	CheckRestored();

	TestTrue(TEXT("Nested abort then outer commit"), AutoRTFM::Transact([&]()
	{
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]()
		{
			Remove();
			AutoRTFM::AbortTransaction();
		});
		Observe(TEXT("Nested removal aborts by request"), Result == AutoRTFM::ETransactionResult::AbortedByRequest);
		Observe(TEXT("Nested abort restores handle inside outer transaction"), GetProxyNiagaraComponent(Particle) == ProxyNiagara);
	}) == AutoRTFM::ETransactionResult::Committed);
	CheckRestored();

	TestTrue(TEXT("Nested commit then outer abort"), AutoRTFM::Transact([&]()
	{
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact(Remove);
		Observe(TEXT("Nested removal commits"), Result == AutoRTFM::ETransactionResult::Committed);
		AutoRTFM::AbortTransaction();
	}) == AutoRTFM::ETransactionResult::AbortedByRequest);
	CheckRestored();

	auto Readd = [&] AUTORTFM_ENABLE ()
	{
		Remove();
		Entity->AddComponentsNative({Particle});
		CheckAdded();
		Observe(TEXT("Re-add replaces proxy immediately"), GetProxyNiagaraComponent(Particle) != ProxyNiagara);
	};

	const int32 ActorSlotsAfterCreation = World->PersistentLevel->Actors.Num();
	TestTrue(TEXT("Remove/re-add aborts"), AutoRTFM::Transact([&]()
	{
		Readd();
		AutoRTFM::AbortTransaction();
	}) == AutoRTFM::ETransactionResult::AbortedByRequest);
	CheckRestored();
	TestEqual(TEXT("Re-add abort restores actor slots"), World->PersistentLevel->Actors.Num(), ActorSlotsAfterCreation);

	TestTrue(TEXT("Remove/re-add commits"), AutoRTFM::Transact(Readd) == AutoRTFM::ETransactionResult::Committed);
	CheckDestroyed(Proxy);
	ProxyNiagara = GetProxyNiagaraComponent(Particle);
	if (!TestNotNull(TEXT("Replacement proxy"), ProxyNiagara))
	{
		return false;
	}
	Proxy = ProxyNiagara->GetOwner();
	if (FApp::CanEverRender())
	{
		TestTrue(TEXT("Replacement proxy Niagara component activates on commit"), ProxyNiagara->IsActive());
	}

	TestTrue(TEXT("Closed Stop aborts"), AutoRTFM::Transact([&]()
	{
		Particle->Stop();
		AutoRTFM::AbortTransaction();
	}) == AutoRTFM::ETransactionResult::AbortedByRequest);
	if (FApp::CanEverRender())
	{
		TestTrue(TEXT("Aborted Stop leaves proxy active"), ProxyNiagara->IsActive());
	}

	TestTrue(TEXT("Closed Stop commits"), AutoRTFM::Transact([&]()
	{
		Particle->Stop();
	}) == AutoRTFM::ETransactionResult::Committed);

	TestTrue(TEXT("Closed Play commits"), AutoRTFM::Transact([&]()
	{
		Particle->Play();
	}) == AutoRTFM::ETransactionResult::Committed);
	if (FApp::CanEverRender())
	{
		TestTrue(TEXT("Committed Play keeps proxy active"), ProxyNiagara->IsActive());
	}

	TestTrue(TEXT("Removal commits"), AutoRTFM::Transact(Remove) == AutoRTFM::ETransactionResult::Committed);
	TestNull(TEXT("Committed removal clears handle"), GetProxyNiagaraComponent(Particle));
	CheckDestroyed(Proxy);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphClosedParticleSystemPreCullTest,
	"System.Engine.EntityFramework.ClosedLifecycle.ParticleSystem.PreCull",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSceneGraphClosedParticleSystemPreCullTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphClosedParticleSystemTestPrivate;

	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return true;
	}
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipping PreCull test because FApp::CanEverRender() is false (NullRHI)."));
		return true;
	}

	const FScopedCVar<int32> DisableDirectSimulation(TEXT("SceneGraph.ParticleSystem.DirectSimulation"), 0);

	UNiagaraEffectType* EffectType = CreateCappedSpawnOnlyEffectType(/*MaxInstances*/ 1);
	UNiagaraSystem* TestSystem = CreateTransientTestSystem(EffectType);
	if (!TestNotNull(TEXT("Transient Niagara system created"), TestSystem))
	{
		return false;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	verse::entity* LevelEntity = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* EntityA = LevelEntity->CreateEntityNative();
	verse::entity* EntityB = LevelEntity->CreateEntityNative();

	verse::particle_system_component* ParticleA = CreateParticleSystemComponent(EntityA, TestSystem);
	verse::particle_system_component* ParticleB = CreateParticleSystemComponent(EntityB, TestSystem);

	// Baseline: A activates and occupies the single instance slot; B is pre-culled while A is live.
	TestTrue(TEXT("Baseline add A commits"), AutoRTFM::Transact([&]()
	{
		EntityA->AddComponentsNative({ParticleA});
	}) == AutoRTFM::ETransactionResult::Committed);

	UNiagaraComponent* NiagaraA = GetProxyNiagaraComponent(ParticleA);
	if (!TestNotNull(TEXT("Baseline A proxy"), NiagaraA))
	{
		return false;
	}
	TestTrue(TEXT("Baseline A is active"), NiagaraA->IsActive());
	TestEqual(TEXT("Baseline effect type instance count is 1"), EffectType->NumInstances, 1);

	TestTrue(TEXT("Baseline add B while capped commits"), AutoRTFM::Transact([&]()
	{
		EntityB->AddComponentsNative({ParticleB});
	}) == AutoRTFM::ETransactionResult::Committed);
	UNiagaraComponent* NiagaraB = GetProxyNiagaraComponent(ParticleB);
	if (!TestNotNull(TEXT("Baseline B proxy"), NiagaraB))
	{
		return false;
	}
	TestFalse(TEXT("Baseline B is pre-culled while A occupies the cap"), NiagaraB->IsActive());
	TestTrue(TEXT("Baseline remove B commits"), AutoRTFM::Transact([&]()
	{
		EntityB->RemoveComponentsNative({ParticleB});
	}) == AutoRTFM::ETransactionResult::Committed);
	TestEqual(TEXT("Instance count still 1 after removing culled B"), EffectType->NumInstances, 1);

	// The old proxy occupies the only instance slot until its destruction callback runs.
	AActor* OldProxyA = NiagaraA->GetOwner();
	TestTrue(TEXT("Remove + re-add A aborts cleanly"), AutoRTFM::Transact([&]()
	{
		EntityA->RemoveComponentsNative({ParticleA});
		EntityA->AddComponentsNative({ParticleA});
		AutoRTFM::AbortTransaction();
	}) == AutoRTFM::ETransactionResult::AbortedByRequest);
	TestTrue(TEXT("Aborted remove + re-add preserves A proxy"), GetProxyNiagaraComponent(ParticleA) == NiagaraA);
	TestTrue(TEXT("Aborted remove + re-add keeps A active"), NiagaraA->IsActive());
	TestEqual(TEXT("Aborted remove + re-add keeps instance count 1"), EffectType->NumInstances, 1);

	TestTrue(TEXT("Remove + re-add A commits"), AutoRTFM::Transact([&]()
	{
		EntityA->RemoveComponentsNative({ParticleA});
		EntityA->AddComponentsNative({ParticleA});
	}) == AutoRTFM::ETransactionResult::Committed);
	TestTrue(TEXT("Old proxy A destroyed at commit"), !IsValid(OldProxyA) || OldProxyA->IsActorBeingDestroyed());
	NiagaraA = GetProxyNiagaraComponent(ParticleA);
	if (!TestNotNull(TEXT("Replacement A proxy"), NiagaraA))
	{
		return false;
	}
	TestTrue(TEXT("Remove + re-add A: replacement activates after commit"), NiagaraA->IsActive());
	TestEqual(TEXT("Remove + re-add A: instance count is 1"), EffectType->NumInstances, 1);

	OldProxyA = NiagaraA->GetOwner();
	TestTrue(TEXT("Remove A then add B commits"), AutoRTFM::Transact([&]()
	{
		EntityA->RemoveComponentsNative({ParticleA});
		EntityB->AddComponentsNative({ParticleB});
	}) == AutoRTFM::ETransactionResult::Committed);
	TestTrue(TEXT("Old proxy A destroyed at commit"), !IsValid(OldProxyA) || OldProxyA->IsActorBeingDestroyed());
	TestNull(TEXT("A handle cleared"), GetProxyNiagaraComponent(ParticleA));
	NiagaraB = GetProxyNiagaraComponent(ParticleB);
	if (!TestNotNull(TEXT("Committed B proxy"), NiagaraB))
	{
		return false;
	}
	TestTrue(TEXT("Remove A then add B: B activates after commit"), NiagaraB->IsActive());
	TestEqual(TEXT("Remove A then add B: instance count is 1"), EffectType->NumInstances, 1);

	// A is pre-culled because its activation runs before B's destruction frees the slot.
	AActor* OldProxyB = NiagaraB->GetOwner();
	TestTrue(TEXT("Add A then remove B aborts cleanly"), AutoRTFM::Transact([&]()
	{
		EntityA->AddComponentsNative({ParticleA});
		EntityB->RemoveComponentsNative({ParticleB});
		AutoRTFM::AbortTransaction();
	}) == AutoRTFM::ETransactionResult::AbortedByRequest);
	TestTrue(TEXT("Aborted add A + remove B preserves B"), GetProxyNiagaraComponent(ParticleB) == NiagaraB && NiagaraB->IsActive());
	TestNull(TEXT("Aborted add A + remove B removes A"), GetProxyNiagaraComponent(ParticleA));
	TestEqual(TEXT("Aborted add A + remove B keeps instance count 1"), EffectType->NumInstances, 1);

	TestTrue(TEXT("Add A then remove B commits"), AutoRTFM::Transact([&]()
	{
		EntityA->AddComponentsNative({ParticleA});
		EntityB->RemoveComponentsNative({ParticleB});
	}) == AutoRTFM::ETransactionResult::Committed);
	TestTrue(TEXT("Old proxy B destroyed at commit"), !IsValid(OldProxyB) || OldProxyB->IsActorBeingDestroyed());
	TestNull(TEXT("B handle cleared"), GetProxyNiagaraComponent(ParticleB));
	NiagaraA = GetProxyNiagaraComponent(ParticleA);
	if (!TestNotNull(TEXT("Committed A proxy"), NiagaraA))
	{
		return false;
	}
	TestFalse(TEXT("Add A then remove B: A is pre-culled in FIFO order"), NiagaraA->IsActive());
	TestEqual(TEXT("Add A then remove B: instance count is 0"), EffectType->NumInstances, 0);

	// Case 4: An aborted transaction must not spuriously replay an inactive component
	// (e.g. a one-shot effect that finished on its own while Enabled/AutoPlayInEditor remain true).
	TestFalse(TEXT("A inactive before abort test"), NiagaraA->IsActive());
	TestTrue(TEXT("Unrelated aborted transaction"), AutoRTFM::Transact([&]()
	{
		AutoRTFM::AbortTransaction();
	}) == AutoRTFM::ETransactionResult::AbortedByRequest);
	TestFalse(TEXT("Aborted transaction does not replay inactive A"), NiagaraA->IsActive());

	TestTrue(TEXT("Final remove A commits"), AutoRTFM::Transact([&]()
	{
		EntityA->RemoveComponentsNative({ParticleA});
	}) == AutoRTFM::ETransactionResult::Committed);
	TestEqual(TEXT("Final instance count is 0"), EffectType->NumInstances, 0);

	return true;
}

#endif
