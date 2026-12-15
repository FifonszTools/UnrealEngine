// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ActorEntityComponent.h"
#include "ActorEntitySubsystem.h"
#include "CadenceTestWorlds.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"
#include "IVersePredictsModule.h"
#include "Misc/AutomationTest.h"
#include "ReplicationEntityComponent.h"
#include "SimulationEntity.h"
#include "TagComponent.h"
#include "Tests/EnsureScope.h"
#include "Tests/NetTestHelpers.h"
#include "TransformEntityComponent.h"
#include "TransformOriginOverrideProbe.h"
#include "TransformOriginReplicationTestSubsystem.h"

#include "SceneGraph.transform_bridge_origin.gen.h"

#if WITH_EDITOR && WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

BEGIN_DEFINE_CADENCE_SPEC(FTransformOriginReplicationTests, UE::Cadence::Tests::FSpecBase, "Cadence.SceneGraph.TransformOriginReplication", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	FSetupEntityNetTests SetupNetTests;
	bool bSetupStarted = false;
	ACharacter* ServerCharacter = nullptr;
	ACharacter* ClientCharacter = nullptr;
	verse::transform_component* ServerTransform = nullptr;
	verse::transform_component* ClientTransform = nullptr;
	UActorEntityComponent* ServerInterop = nullptr;
	UActorEntityComponent* ClientInterop = nullptr;

	static constexpr int32 MaxWaitTicks = 600;

	static FActorEntityInteropRules MakeCharacterRule()
	{
		FActorEntityInteropRules Rule;
		Rule.ActorClass = ACharacter::StaticClass();
		Rule.ActorEntityConsidered = EConsideredForActorEntityInterop::Partial;
		Rule.RestrictedEntityComponents.Add(verse::tag_component::StaticClass());
		Rule.SubEntitiesConsidered = EConsideredForActorEntityInterop::No;
		Rule.bEnableEntityReplication = true;
		Rule.bDisableRootEntityTransformReplication = true;
		return Rule;
	}

	bool SetUpWorlds(Etransform_bridge_origin InServerOrigin, Etransform_bridge_origin InClientOrigin, bool bReplicateDefaultOrigin, bool bUseOverrideEntity = false)
	{
		UTransformOriginReplicationTestSubsystem::ServerDefaultOrigin = InServerOrigin;
		UTransformOriginReplicationTestSubsystem::ClientDefaultOrigin = InClientOrigin;
		UTransformOriginReplicationTestSubsystem::bEnableForTests = true;

		// Disable VersePrototypesActorEntitySubsystem so our test subsystem is the world's sole UActorEntitySubsystem.
		Fixture.CVars.SetInt(TEXT("ActorEntity.Enabled"), 0);
		Fixture.CVars.SetInt(TEXT("ActorEntity.TransformBridge.AllowEntityToActorOnClient"), 0);
		Fixture.CVars.SetInt(TEXT("ActorEntity.TransformBridge.ReplicateDefaultOrigin"), bReplicateDefaultOrigin ? 1 : 0);
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);

		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		bSetupStarted = true;

		UE::Cadence::Tests::FFixtureOptions Options = FixtureOptions();
		Options.CadenceMode = UE::Cadence::Tests::ECadenceMode::Off;
		Options.bSwapPlayerInput = false;
		Options.OnWorldsCreated = [this](UE::Net::FTestWorlds& Worlds)
		{
			SetupNetTests.OnTestWorldCreated(Worlds);
		};
		if (!Fixture.SetUp(*this, Options))
		{
			return false;
		}

		UTransformOriginReplicationTestSubsystem* ServerSubsystem = Cast<UTransformOriginReplicationTestSubsystem>(UActorEntitySubsystem::Get(Fixture.ServerContext.World));
		UTransformOriginReplicationTestSubsystem* ClientSubsystem = Cast<UTransformOriginReplicationTestSubsystem>(UActorEntitySubsystem::Get(Fixture.ClientContext.World));
		if (!TestNotNull(TEXT("server test actor entity subsystem"), ServerSubsystem)
			|| !TestNotNull(TEXT("client test actor entity subsystem"), ClientSubsystem))
		{
			return false;
		}

		ServerSubsystem->GetMutableInteropRules().Add(MakeCharacterRule());
		ClientSubsystem->GetMutableInteropRules().Add(MakeCharacterRule());

		{
			UE::Cadence::Tests::FScopedGWorld Scope(Fixture.ServerContext.World);
			FActorSpawnParameters Params;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			ServerCharacter = Fixture.ServerContext.World->SpawnActor<ACharacter>(ACharacter::StaticClass(), FVector(100.0, 200.0, 1000.0), FRotator::ZeroRotator, Params);
			APlayerController* Controller = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
			verse::simulation_entity* Sim = ASimulationEntity::GetSimulationEntity(Fixture.ServerContext.World, Fixture.ServerContext.World->PersistentLevel);
			if (!TestTrue(TEXT("server character, controller, and simulation exist"), ServerCharacter && Controller && Sim))
			{
				return false;
			}
			ServerCharacter->SetReplicates(true);
			Controller->Possess(ServerCharacter);
			ServerCharacter->GetCharacterMovement()->SetMovementMode(MOVE_Flying);
			ServerCharacter->GetCharacterMovement()->SetComponentTickEnabled(false);

			verse::entity* ExplicitRootEntity = nullptr;
			if (bUseOverrideEntity)
			{
				ExplicitRootEntity = NewObject<verse::transform_origin_override_probe>(Sim, NAME_None, RF_Transactional);
				if (!TestNotNull(TEXT("explicit override entity"), ExplicitRootEntity))
				{
					return false;
				}
				if (verse::replication_component* Replication = ExplicitRootEntity->GetOrCreateComponentByType<verse::replication_component>())
				{
					Replication->SetReplicationEnabled(true);
				}
			}

			ServerInterop = ServerSubsystem->CreateInteropForActor(ServerCharacter, ExplicitRootEntity, /*bReplicated=*/true, /*bAddToSimulation=*/true);
			verse::entity* ServerEntity = ServerInterop ? ServerInterop->GetRootEntity() : nullptr;
			ServerTransform = ServerEntity ? ServerEntity->GetComponentByType<verse::transform_component>() : nullptr;
			if (!TestTrue(TEXT("server character has interop component and transform"), ServerInterop != nullptr && ServerTransform != nullptr))
			{
				return false;
			}
		}

		for (int32 Tick = 0; Tick < MaxWaitTicks; ++Tick)
		{
			Fixture.Tick();
			ClientCharacter = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerCharacter, Fixture.ClientId);
			ClientInterop = ClientCharacter ? ClientCharacter->FindComponentByClass<UActorEntityComponent>() : nullptr;
			verse::entity* ClientEntity = ClientInterop ? ClientInterop->GetRootEntity() : nullptr;
			ClientTransform = ClientEntity ? ClientEntity->GetComponentByType<verse::transform_component>() : nullptr;
			if (ClientCharacter && ClientInterop && ClientTransform && ClientCharacter->GetLocalRole() == ROLE_AutonomousProxy)
			{
				return true;
			}
		}

		return TestTrue(TEXT("autonomous character and replicated interop arrived on client"), false);
	}

	void TearDownWorlds()
	{
		if (bSetupStarted)
		{
			FEnsureScope IgnoreTeardown([](const FEnsureHandlerArgs& Args)
			{
				return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
			});
			Fixture.TearDown();
			VersePredicts().ResetAllDataAndCallbacks();
			SetupNetTests.AfterEach();
			bSetupStarted = false;
		}
		UTransformOriginReplicationTestSubsystem::bEnableForTests = false;
		UTransformOriginReplicationTestSubsystem::ServerDefaultOrigin = Etransform_bridge_origin::Center;
		UTransformOriginReplicationTestSubsystem::ClientDefaultOrigin = Etransform_bridge_origin::Center;
		ServerCharacter = nullptr;
		ClientCharacter = nullptr;
		ServerTransform = nullptr;
		ClientTransform = nullptr;
		ServerInterop = nullptr;
		ClientInterop = nullptr;
	}

	bool TestLocationNear(const TCHAR* What, const FVector& Actual, const FVector& Expected)
	{
		return TestTrue(FString::Printf(TEXT("%s: actual %s, expected %s"), What, *Actual.ToString(), *Expected.ToString()), Actual.Equals(Expected, 0.5));
	}

END_DEFINE_CADENCE_SPEC(FTransformOriginReplicationTests)

void FTransformOriginReplicationTests::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});

	It("client adopts server Ground origin even when client local default resolves to Center", [this]()
	{
		if (!SetUpWorlds(Etransform_bridge_origin::Ground, Etransform_bridge_origin::Center, /*bReplicateDefaultOrigin=*/true))
		{
			return;
		}

		const FVector ServerCapsuleLocation = ServerCharacter->GetCapsuleComponent()->GetComponentLocation();
		const FVector ClientCapsuleLocation = ClientCharacter->GetCapsuleComponent()->GetComponentLocation();
		const double HalfHeight = ClientCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		TestTrue(TEXT("character capsule has non-trivial half height"), HalfHeight > 1.0);

		const FVector ExpectedServerEntity = ServerCapsuleLocation - FVector(0.0, 0.0, HalfHeight);
		const FVector ExpectedClientEntity = ClientCapsuleLocation - FVector(0.0, 0.0, HalfHeight);
		TestLocationNear(TEXT("server entity sits at capsule ground"), ServerTransform->GetGlobalFTransformDirect().GetLocation(), ExpectedServerEntity);
		TestLocationNear(TEXT("client entity sits at capsule ground"), ClientTransform->GetGlobalFTransformDirect().GetLocation(), ExpectedClientEntity);
		TestTrue(TEXT("client component received replicated Ground origin"),
			ClientInterop->GetReplicatedDefaultTransformOrigin().Get(Etransform_bridge_origin::Center) == Etransform_bridge_origin::Ground);
	});

	It("client adopts server Center origin even when client local default resolves to Ground", [this]()
	{
		if (!SetUpWorlds(Etransform_bridge_origin::Center, Etransform_bridge_origin::Ground, /*bReplicateDefaultOrigin=*/true))
		{
			return;
		}

		const FVector ServerCapsuleLocation = ServerCharacter->GetCapsuleComponent()->GetComponentLocation();
		const FVector ClientCapsuleLocation = ClientCharacter->GetCapsuleComponent()->GetComponentLocation();
		TestLocationNear(TEXT("server entity sits at capsule center"), ServerTransform->GetGlobalFTransformDirect().GetLocation(), ServerCapsuleLocation);
		TestLocationNear(TEXT("client entity sits at capsule center"), ClientTransform->GetGlobalFTransformDirect().GetLocation(), ClientCapsuleLocation);
		TestTrue(TEXT("client component received replicated Center origin"),
			ClientInterop->GetReplicatedDefaultTransformOrigin().Get(Etransform_bridge_origin::Ground) == Etransform_bridge_origin::Center);
	});

	It("client stays synced when server origin changes on a later capsule resize", [this]()
	{
		if (!SetUpWorlds(Etransform_bridge_origin::Center, Etransform_bridge_origin::Center, /*bReplicateDefaultOrigin=*/true))
		{
			return;
		}

		const FVector InitialClientCapsule = ClientCharacter->GetCapsuleComponent()->GetComponentLocation();
		TestLocationNear(TEXT("client starts at capsule center"), ClientTransform->GetGlobalFTransformDirect().GetLocation(), InitialClientCapsule);

		UTransformOriginReplicationTestSubsystem::ServerDefaultOrigin = Etransform_bridge_origin::Ground;
		const double HalfHeight = ServerCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		const double ResizedHalfHeight = HalfHeight * 0.5;
		{
			UE::Cadence::Tests::FScopedGWorld Scope(Fixture.ServerContext.World);
			ServerCharacter->GetCapsuleComponent()->SetCapsuleHalfHeight(ResizedHalfHeight);
		}

		// Wait for the replicated origin update to reach the client via OnRep.
		const bool bReplicatedUpdate = Fixture.TickUntil([this]()
		{
			return ClientInterop->GetReplicatedDefaultTransformOrigin().Get(Etransform_bridge_origin::Center) == Etransform_bridge_origin::Ground;
		}, MaxWaitTicks);
		TestTrue(TEXT("client received updated Ground origin"), bReplicatedUpdate);

		const FVector ClientCapsuleLocation = ClientCharacter->GetCapsuleComponent()->GetComponentLocation();
		const double ClientHalfHeight = ClientCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		const FVector ExpectedClientEntity = ClientCapsuleLocation - FVector(0.0, 0.0, ClientHalfHeight);
		TestLocationNear(TEXT("client entity shifted to capsule ground after OnRep"), ClientTransform->GetGlobalFTransformDirect().GetLocation(), ExpectedClientEntity);
	});

	It("entity transform_bridge_offset_interface still overrides the replicated default origin", [this]()
	{
		if (!SetUpWorlds(Etransform_bridge_origin::Center, Etransform_bridge_origin::Center, /*bReplicateDefaultOrigin=*/true, /*bUseOverrideEntity=*/true))
		{
			return;
		}

		const FVector ServerCapsuleLocation = ServerCharacter->GetCapsuleComponent()->GetComponentLocation();
		const FVector ClientCapsuleLocation = ClientCharacter->GetCapsuleComponent()->GetComponentLocation();
		const double HalfHeight = ClientCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		TestLocationNear(TEXT("server override entity sits at capsule ground"), ServerTransform->GetGlobalFTransformDirect().GetLocation(), ServerCapsuleLocation - FVector(0.0, 0.0, HalfHeight));
		TestLocationNear(TEXT("client override entity sits at capsule ground"), ClientTransform->GetGlobalFTransformDirect().GetLocation(), ClientCapsuleLocation - FVector(0.0, 0.0, HalfHeight));
		TestFalse(TEXT("entity-selected origin leaves replicated default origin unset"), ServerInterop->GetReplicatedDefaultTransformOrigin().IsSet());
	});

	It("rollback CVar reproduces the original client/server origin mismatch", [this]()
	{
		if (!SetUpWorlds(Etransform_bridge_origin::Ground, Etransform_bridge_origin::Center, /*bReplicateDefaultOrigin=*/false))
		{
			return;
		}

		const FVector ServerCapsuleLocation = ServerCharacter->GetCapsuleComponent()->GetComponentLocation();
		const FVector ClientCapsuleLocation = ClientCharacter->GetCapsuleComponent()->GetComponentLocation();
		const double HalfHeight = ClientCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		TestLocationNear(TEXT("server entity sits at capsule ground"), ServerTransform->GetGlobalFTransformDirect().GetLocation(), ServerCapsuleLocation - FVector(0.0, 0.0, HalfHeight));
		TestLocationNear(TEXT("with rollback off, client falls back to local Center default"), ClientTransform->GetGlobalFTransformDirect().GetLocation(), ClientCapsuleLocation);
	});

	It("rooting a COND_Never actor-bridged transform does not stall client predicts definitions", [this]()
	{
		Fixture.CVars.SetString(TEXT("Verse.Predicts.ReplicationDelaySeconds"), TEXT("0"));
		if (!SetUpWorlds(Etransform_bridge_origin::Center, Etransform_bridge_origin::Center, /*bReplicateDefaultOrigin=*/true))
		{
			return;
		}

		verse::entity* ServerEntity = ServerInterop->GetRootEntity();
		verse::entity* ClientEntity = ClientInterop->GetRootEntity();
		if (!TestNotNull(TEXT("server character entity"), ServerEntity)
			|| !TestNotNull(TEXT("client character entity"), ClientEntity)
			|| !TestTrue(TEXT("bridged server transform keeps a live Iris handle despite COND_Never"), Fixture.TestWorld->IsServerObjectReplicated(ServerTransform))
			|| !TestNull(TEXT("bridged server transform has no Iris replica on client"), Fixture.TestWorld->FindReplicatedObjectOnClient(ServerTransform, Fixture.ClientId)))
		{
			return;
		}

		{
			UE::Cadence::Tests::FScopedGWorld Scope(Fixture.ServerContext.World);
			VersePredicts().ServerAddExtraRoot(Fixture.ServerContext.World, ServerTransform);
		}
		Fixture.Tick(5);

		TestFalse(TEXT("COND_Never transform does not acquire a Predicts cell"), VersePredicts().ObjectIdOf(ServerTransform).IsValid());

		{
			UE::Cadence::Tests::FScopedGWorld Scope(Fixture.ServerContext.World);
			VersePredicts().ServerAddExtraRoot(Fixture.ServerContext.World, ServerEntity);
		}

		const bool bClientBound = Fixture.TickUntil([ClientEntity]()
		{
			return VersePredicts().IsClientObject(ClientEntity);
		}, 120);
		TestTrue(TEXT("unrelated character entity still binds on client without stalling"), bClientBound);
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_EDITOR && WITH_AUTOMATION_WORKER
