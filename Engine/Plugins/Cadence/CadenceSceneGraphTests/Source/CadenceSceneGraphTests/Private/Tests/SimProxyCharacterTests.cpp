// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Specs for another player's character as an observing client has it: a simulated proxy whose entity follows its root through the transform bridge,
// read every tick by a <predicts> handler that carries an entity above it, and followed by an entity attached through an origin.

#include "ActorEntityComponent.h"
#include "ActorEntitySubsystem.h"
#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceSubsystem.h"
#include "CadenceTestWorlds.h"
#include "Components/CapsuleComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/EngineTypes.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "EntityVerseEngineSubsystem.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "Math/Quat.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "PredictsFollowerProbe.h"
#include "ReplicationEntityComponent.h"
#include "SimProxyTestCharacter.h"
#include "SimulationEntity.h"
#include "TagComponent.h"
#include "Templates/Function.h"
#include "Tests/EnsureScope.h"
#include "Tests/NetTestHelpers.h"
#include "TransformEntityComponent.h"
#include "UObject/UnrealType.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseExecution.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace CadenceSceneGraphTests
{

BEGIN_DEFINE_CADENCE_SPEC(FSimProxyCharacterTests, UE::Cadence::Tests::FSpecBase, "Cadence.SceneGraph.SimProxyCharacter", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	/** What follows the character in a test: nothing, a probe that only reads it, or a probe that places itself above it plus an entity attached through an origin. */
	enum class EFollowers : uint8
	{
		None,
		Reads,
		PlacesAndOrigin,
	};

	/** One client frame as it ended, all in world space; the entity without the bridge's origin offset. */
	struct FFrameSample
	{
		double Seconds = 0.0;
		FVector Capsule = FVector::ZeroVector;
		FVector DrawnRoot = FVector::ZeroVector;
		FVector Entity = FVector::ZeroVector;
		FQuat DrawnRootRotation = FQuat::Identity;
		FQuat EntityRotation = FQuat::Identity;
		FVector PlacedFollowerDrawn = FVector::ZeroVector;
		FVector OriginFollowerDrawn = FVector::ZeroVector;
		/** What the bridge places the entity from: the capsule plus the mesh offset its movement component still has to play out, and the capsule's half height. */
		FVector SmoothedCapsule = FVector::ZeroVector;
		double HalfHeight = 0.0;
		/** The entity where the bridge has it, origin offset included. */
		FVector EntityPlaced = FVector::ZeroVector;
		/** Whether a forward run of the reading probe fell in this frame, and where its last one read the entity. */
		bool bRead = false;
		FVector Read = FVector::ZeroVector;
	};

	/** How a point moved over the frames the character travelled in, against the drawn root's speed around each frame. */
	struct FMotionStats
	{
		int32 Steps = 0;
		int32 Stalls = 0;
		int32 Lurches = 0;
		int32 Backward = 0;
		double MeanSpeed = 0.0;
		double SpeedSd = 0.0;
	};

	/** How far a point was from where it belongs over the frames the character travelled in. */
	struct FErrorStats
	{
		int32 Frames = 0;
		int32 FramesAbove = 0;
		double MaxCm = 0.0;
		double MeanCm = 0.0;
	};

	struct FReadComparison
	{
		int32 ResimRuns = 0;
		int32 Compared = 0;
		int32 Mismatched = 0;
		double MaxErrorCm = 0.0;
		/** How far apart the first and the last forward read were: the reads followed the root only if this is about how far the root went. */
		double ForwardReadSpanCm = 0.0;
	};

	struct FSavedRules
	{
		TWeakObjectPtr<UActorEntitySubsystem> Subsystem;
		TArray<FActorEntityInteropRules> Rules;
	};

	static constexpr double PathSpeed = 600.0;
	static constexpr double PathStraightSeconds = 1.0;
	static constexpr double PathTurnRadius = 400.0;
	static constexpr double PathLeadSeconds = 0.4;
	static constexpr double TravellingSpeed = 300.0;
	static constexpr double ReferenceWindowSeconds = 0.1;

	FSetupEntityNetTests SetupNetTests;
	ACadenceSimProxyTestCharacter* ServerCharacter = nullptr;
	ACadenceSimProxyTestCharacter* ClientCharacter = nullptr;
	verse::entity* ServerCharacterEntity = nullptr;
	verse::transform_component* ClientCharacterTransform = nullptr;
	verse::entity* ServerFollowerEntity = nullptr;
	verse::predicts_follower_probe* ServerFollower = nullptr;
	verse::predicts_follower_probe* ClientFollower = nullptr;
	verse::transform_component* ClientFollowerTransform = nullptr;
	verse::entity* ServerOriginFollowerEntity = nullptr;
	verse::predicts_follower_probe* ServerOriginFollower = nullptr;
	verse::transform_component* ClientOriginFollowerTransform = nullptr;
	TArray<FSavedRules> SavedRules;
	/** The smoothing both copies of the character get before it first moves. */
	ENetworkSmoothingMode SmoothingMode = ENetworkSmoothingMode::Linear;
	EConsideredForActorEntityInterop SubEntitiesConsidered = EConsideredForActorEntityInterop::No;
	bool bAllowEntityToActorOnClient = false;
	FVector PathStart = FVector(100.0, 200.0, 1000.0);
	/** The pitch the character keeps along its path: with one, its turn is not about an axis of its own, and the order its rotations compose in shows. */
	double PathPitchDegrees = 0.0;
	FVector BridgeOffset = FVector::ZeroVector;
	/** The server time the path's first move is made at; negative until RunPathUntil starts it. */
	double PathStartSeconds = -1.0;
	TArray<FFrameSample> Samples;
	/** How many of the client probe's runs the samples have taken in. */
	int32 SampledRuns = 0;
	FDelegateHandle ResimReportHandle;
	int32 ClientResims = 0;
	int32 ClientResimulatedFrames = 0;
	double ClientMaxHeadCm = 0.0;
	double ClientMaxBackCm = 0.0;

	bool SetRule(UWorld* World)
	{
		UActorEntitySubsystem* Subsystem = UActorEntitySubsystem::Get(World);
		FArrayProperty* Property = Subsystem ? FindFProperty<FArrayProperty>(Subsystem->GetClass(), TEXT("ActorEntityRules")) : nullptr;
		FStructProperty* Inner = Property ? CastField<FStructProperty>(Property->Inner) : nullptr;
		if (!TestTrue(TEXT("actor entity subsystem with reflected interop rules of the fixture's type"), Inner && Inner->Struct->GetFName() == TEXT("ActorEntityInteropRules") && Inner->Struct->GetStructureSize() == sizeof(FActorEntityInteropRules)) || Property == nullptr)
		{
			return false;
		}
		TArray<FActorEntityInteropRules>& Rules = *Property->ContainerPtrToValuePtr<TArray<FActorEntityInteropRules>>(Subsystem);
		SavedRules.Add({Subsystem, Rules});
		FActorEntityInteropRules Rule;
		Rule.ActorClass = ACadenceSimProxyTestCharacter::StaticClass();
		Rule.ActorEntityConsidered = EConsideredForActorEntityInterop::Partial;
		Rule.RestrictedEntityComponents.Add(verse::tag_component::StaticClass());
		Rule.SubEntitiesConsidered = SubEntitiesConsidered;
		Rule.bEnableEntityReplication = true;
		Rule.bDisableRootEntityTransformReplication = true;
		Rules.Insert(MoveTemp(Rule), 0);
		return true;
	}

	void CallOnServer(TFunctionRef<void()> Call)
	{
		UWorld* World = Fixture.ServerContext.World;
		UE::Cadence::Tests::FScopedGWorld ScopedGWorld(World);
		verse::simulation_entity* Sim = ASimulationEntity::GetSimulationEntity(World, World->PersistentLevel);
		UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), Sim);
		Call();
	}

	/** A replicated server entity with a transform and a follower probe; null, the error added, when it could not be made. */
	verse::entity* CreateServerFollowerEntity(verse::simulation_entity* Sim, const FVector& Location)
	{
		verse::entity* Entity = FEntityAutomationAccess::CreateEntity(Sim);
		if (!TestNotNull(TEXT("follower entity"), Entity))
		{
			return nullptr;
		}
		UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(Entity);
		Entity->CreateComponentNative<verse::transform_component>()->SetLocalFTransform(FTransform(Location));
		Entity->CreateComponentNative<verse::predicts_follower_probe>();
		return Entity;
	}

	/** Where the client draws the character's root: its mesh without the mesh's base placement under the capsule. */
	FVector ClientDrawnRootLocation() const
	{
		const USkeletalMeshComponent* Mesh = ClientCharacter->GetMesh();
		return Mesh ? Mesh->GetComponentLocation() - ClientCharacter->GetActorQuat().RotateVector(ClientCharacter->GetBaseTranslationOffset()) : ClientCharacter->GetActorLocation();
	}

	/** Has the client's bridge place the entity at the capsule's base, as a replicated ground origin does; false, the error added, when it did not take. */
	bool SetClientGroundOrigin()
	{
		UActorEntityComponent* Interop = ClientCharacter->FindComponentByClass<UActorEntityComponent>();
		FEnumProperty* Property = Interop ? FindFProperty<FEnumProperty>(Interop->GetClass(), TEXT("DefaultTransformOrigin")) : nullptr;
		if (!TestNotNull(TEXT("the client character's interop component has a replicated default origin"), Property) || Interop == nullptr || Property == nullptr)
		{
			return false;
		}
		Property->GetUnderlyingProperty()->SetIntPropertyValue(Property->ContainerPtrToValuePtr<void>(Interop), static_cast<uint64>(EReplicatedTransformBridgeOrigin::Ground));
		Interop->OnDefaultTransformOriginChanged.Broadcast();
		const FVector Offset = ClientCharacterTransform->GetGlobalFTransformUntracked().GetLocation() - ClientCharacter->GetActorLocation();
		const double HalfHeight = ClientCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		return TestTrue(FString::Printf(TEXT("the client's bridge places the entity at the capsule's base (%.2f cm under its centre, half height %.2f)"), -Offset.Z, HalfHeight), HalfHeight > 10.0 && FMath::IsNearlyEqual(-Offset.Z, HalfHeight, 0.05));
	}

	void SetServerCrouched(bool bCrouched, bool bKeepBase)
	{
		UE::Cadence::Tests::FScopedGWorld Scope(Fixture.ServerContext.World);
		CastChecked<UCadenceSimProxyTestMovement>(ServerCharacter->GetCharacterMovement())->ServerSetCrouched(bCrouched, bKeepBase);
	}

	/** Ticks with the server character left where it is, sampling every client frame, the fast ones of a tick included. */
	void TickAndSample(int32 NumTicks)
	{
		Fixture.BeforeFastClientFrame = [this]()
		{
			SampleClientFrame();
		};
		for (int32 Tick = 0; Tick < NumTicks; ++Tick)
		{
			Fixture.Tick();
			SampleClientFrame();
		}
		Fixture.BeforeFastClientFrame = nullptr;
	}

	/** How far the entity was from its place over Samples[First, Last), whether the character travelled or not: from where the bridge places it, or with bFromMesh from where the mesh draws the root. */
	FErrorStats ComputePlacementError(int32 First, int32 Last, bool bGroundOrigin, bool bFromMesh, double AllowedCm) const
	{
		FErrorStats Stats;
		double Sum = 0.0;
		for (int32 Index = FMath::Max(First, 0); Index < FMath::Min(Last, Samples.Num()); ++Index)
		{
			const FFrameSample& Sample = Samples[Index];
			const FVector Placed = (bFromMesh ? Sample.DrawnRoot : Sample.SmoothedCapsule) - FVector(0.0, 0.0, bGroundOrigin ? Sample.HalfHeight : 0.0);
			const double ErrorCm = FVector::Distance(Sample.EntityPlaced, Placed);
			++Stats.Frames;
			Stats.FramesAbove += ErrorCm > AllowedCm ? 1 : 0;
			Stats.MaxCm = FMath::Max(Stats.MaxCm, ErrorCm);
			Sum += ErrorCm;
		}
		Stats.MeanCm = Stats.Frames > 0 ? Sum / Stats.Frames : 0.0;
		return Stats;
	}

	/** How far the reading probe's forward runs read the entity from where it ended their frame, over Samples[First, Last): a mirror made after the handlers ran shows here. */
	FErrorStats ComputeReadError(int32 First, int32 Last, double AllowedCm) const
	{
		FErrorStats Stats;
		double Sum = 0.0;
		for (int32 Index = FMath::Max(First, 0); Index < FMath::Min(Last, Samples.Num()); ++Index)
		{
			const FFrameSample& Sample = Samples[Index];
			if (Sample.bRead)
			{
				const double ErrorCm = FVector::Distance(Sample.Read, Sample.EntityPlaced);
				++Stats.Frames;
				Stats.FramesAbove += ErrorCm > AllowedCm ? 1 : 0;
				Stats.MaxCm = FMath::Max(Stats.MaxCm, ErrorCm);
				Sum += ErrorCm;
			}
		}
		Stats.MeanCm = Stats.Frames > 0 ? Sum / Stats.Frames : 0.0;
		return Stats;
	}

	/** How far the client's entity is from where the server character puts it under the same origin. */
	double ClientEntityFromServerCm(bool bGroundOrigin) const
	{
		const FVector ServerPlaced = ServerCharacter->GetActorLocation() - FVector(0.0, 0.0, bGroundOrigin ? ServerCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight() : 0.0);
		return FVector::Distance(ClientCharacterTransform->GetGlobalFTransformUntracked().GetLocation(), ServerPlaced);
	}

	bool SetUpWorlds(EFollowers Followers)
	{
		Fixture.CVars.SetInt(TEXT("ActorEntity.Enabled"), 1);
		Fixture.CVars.SetInt(TEXT("ActorEntity.TransformBridge.AllowEntityToActorOnClient"), bAllowEntityToActorOnClient ? 1 : 0);
		Fixture.CVars.SetInt(TEXT("Verse.Predicts.Enabled"), 1);
		Fixture.CVars.SetInt(TEXT("SceneGraph.Predicts.PawnTransformRead"), 0);
		Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
		/** Fixed Tick warns that the character's entity moves no body of its own. */
		AddExpectedMessagePlain(TEXT("Declared NO game-thread-driven bodies"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
		SetupNetTests.BeforeEach();
		UE::Cadence::Tests::FFixtureOptions Options = FixtureOptions();
		Options.OnWorldsCreated = [this](UE::Net::FTestWorlds& Worlds)
		{
			SetupNetTests.OnTestWorldCreated(Worlds);
		};
		if (!Fixture.SetUp(*this, Options) || !SetRule(Fixture.ServerContext.World) || !SetRule(Fixture.ClientContext.World))
		{
			return false;
		}
		{
			UWorld* ServerWorld = Fixture.ServerContext.World;
			UE::Cadence::Tests::FScopedGWorld Scope(ServerWorld);
			FActorSpawnParameters Params;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			ServerCharacter = ServerWorld->SpawnActor<ACadenceSimProxyTestCharacter>(ACadenceSimProxyTestCharacter::StaticClass(), PathStart, FRotator::ZeroRotator, Params);
			verse::simulation_entity* Sim = ASimulationEntity::GetSimulationEntity(ServerWorld, ServerWorld->PersistentLevel);
			if (!TestTrue(TEXT("server character and simulation exist"), ServerCharacter && Sim))
			{
				return false;
			}
			ServerCharacter->GetCharacterMovement()->SetMovementMode(MOVE_Flying);
			ServerCharacter->GetCharacterMovement()->NetworkSmoothingMode = SmoothingMode;
			ServerCharacterEntity = UActorEntitySubsystem::Get(ServerWorld)->FindEntityForActor(ServerCharacter);
			if (!TestNotNull(TEXT("server character has a bound entity"), ServerCharacterEntity))
			{
				return false;
			}
			if (Followers != EFollowers::None)
			{
				ServerFollowerEntity = CreateServerFollowerEntity(Sim, PathStart + FVector(0.0, 0.0, verse::predicts_follower_probe::FollowUp));
				ServerFollower = ServerFollowerEntity ? ServerFollowerEntity->GetComponentByType<verse::predicts_follower_probe>() : nullptr;
				if (ServerFollower == nullptr)
				{
					return false;
				}
			}
			if (Followers == EFollowers::PlacesAndOrigin)
			{
				ServerOriginFollowerEntity = CreateServerFollowerEntity(Sim, PathStart + FVector(0.0, 0.0, verse::predicts_follower_probe::FollowUp));
				ServerOriginFollower = ServerOriginFollowerEntity ? ServerOriginFollowerEntity->GetComponentByType<verse::predicts_follower_probe>() : nullptr;
				if (ServerOriginFollower == nullptr)
				{
					return false;
				}
			}
		}
		if (!TestTrue(TEXT("Cadence engaged on both sides"), Fixture.TickUntilEngaged()))
		{
			return false;
		}
		if (Followers != EFollowers::None)
		{
			CallOnServer([this, Followers]()
			{
				ServerFollower->SetFollowed(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerCharacterEntity), Followers == EFollowers::PlacesAndOrigin);
				if (ServerOriginFollower != nullptr)
				{
					ServerOriginFollower->SetOriginEntity(verse::FExecutionContext::GetActiveContext(), TNonNullPtr<verse::entity>(ServerCharacterEntity));
					ServerOriginFollowerEntity->GetComponentByType<verse::transform_component>()->SetLocalFTransform(FTransform(FVector(0.0, 0.0, verse::predicts_follower_probe::FollowUp)));
				}
			});
		}
		const bool bReplicated = Fixture.TickUntil([this, Followers]()
		{
			return FindClientObjects(Followers);
		}, 900);
		if (!TestTrue(TEXT("the client has the character as a simulated proxy with its bridged entity, and what follows it"), bReplicated))
		{
			return false;
		}
		/** The proxy has not moved yet, so the mode it smooths in from here on starts with nothing left over from another. */
		UCharacterMovementComponent* ClientMovement = ClientCharacter->GetCharacterMovement();
		ClientMovement->NetworkSmoothingMode = SmoothingMode;
		if (FNetworkPredictionData_Client_Character* ClientData = ClientMovement->HasPredictionData_Client() ? ClientMovement->GetPredictionData_Client_Character() : nullptr)
		{
			ClientData->MeshTranslationOffset = FVector::ZeroVector;
			ClientData->OriginalMeshTranslationOffset = FVector::ZeroVector;
			ClientData->MeshRotationOffset = SmoothingMode == ENetworkSmoothingMode::Linear ? ClientCharacter->GetActorQuat() : FQuat::Identity;
			ClientData->OriginalMeshRotationOffset = ClientData->MeshRotationOffset;
			ClientData->MeshRotationTarget = ClientData->MeshRotationOffset;
		}
		if (!TestTrue(TEXT("the proxy is drawn on its capsule before it moves"), FVector::Distance(ClientDrawnRootLocation(), ClientCharacter->GetActorLocation()) < 0.01))
		{
			return false;
		}
		BridgeOffset = ClientCharacterTransform->GetGlobalFTransformUntracked().GetLocation() - ClientCharacter->GetActorLocation();
		ResimReportHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report)
		{
			NoteResimReport(Report);
		});
		return true;
	}

	bool FindClientObjects(EFollowers Followers)
	{
		ClientCharacter = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerCharacter, Fixture.ClientId);
		UActorEntitySubsystem* Subsystem = UActorEntitySubsystem::Get(Fixture.ClientContext.World);
		verse::entity* CharacterEntity = ClientCharacter && Subsystem ? Subsystem->FindEntityForActor(ClientCharacter, false) : nullptr;
		ClientCharacterTransform = CharacterEntity ? CharacterEntity->GetComponentByType<verse::transform_component>() : nullptr;
		if (ClientCharacterTransform == nullptr || ClientCharacter->GetLocalRole() != ROLE_SimulatedProxy || !Subsystem->IsTransformBridgedTo(*ClientCharacterTransform, *ClientCharacter->GetRootComponent()))
		{
			return false;
		}
		if (Followers == EFollowers::None)
		{
			return true;
		}
		verse::entity* FollowerEntity = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerFollowerEntity, Fixture.ClientId);
		ClientFollower = FollowerEntity ? FollowerEntity->GetComponentByType<verse::predicts_follower_probe>() : nullptr;
		ClientFollowerTransform = FollowerEntity ? FollowerEntity->GetComponentByType<verse::transform_component>() : nullptr;
		/** A run that read the character proves the followed entity reached the client's handler. */
		if (ClientFollower == nullptr || ClientFollowerTransform == nullptr || ClientFollower->Runs.IsEmpty())
		{
			return false;
		}
		if (Followers == EFollowers::Reads)
		{
			return true;
		}
		verse::entity* OriginFollowerEntity = Fixture.TestWorld->FindReplicatedObjectOnClient(ServerOriginFollowerEntity, Fixture.ClientId);
		ClientOriginFollowerTransform = OriginFollowerEntity ? OriginFollowerEntity->GetComponentByType<verse::transform_component>() : nullptr;
		return ClientOriginFollowerTransform != nullptr && verse::transform_component::GetOriginParentEntity(OriginFollowerEntity) == CharacterEntity;
	}

	void NoteResimReport(const FCadenceResimReport& Report)
	{
		if (Report.World == Fixture.ClientContext.World && !Report.bSkipped)
		{
			++ClientResims;
			ClientResimulatedFrames += Report.ResimulatedFrames;
			ClientMaxHeadCm = FMath::Max(ClientMaxHeadCm, Report.MaxHeadCorrectionCm);
			ClientMaxBackCm = FMath::Max(ClientMaxBackCm, -Report.MinAlongHeadingCm);
		}
	}

	void TearDownWorlds()
	{
		UE::Cadence::Reports::OnResim().Remove(ResimReportHandle);
		ResimReportHandle.Reset();
		Fixture.BeforeFastClientFrame = nullptr;
		Fixture.FrameTimes = UE::Cadence::Tests::FFrameTimes();
		Fixture.LagFrames = 0;
		UCadenceSimProxyTestMovement::bLeaveCapsuleToUpdates = true;
		SmoothingMode = ENetworkSmoothingMode::Linear;
		SubEntitiesConsidered = EConsideredForActorEntityInterop::No;
		bAllowEntityToActorOnClient = false;
		PathPitchDegrees = 0.0;
		for (FSavedRules& Saved : SavedRules)
		{
			if (UActorEntitySubsystem* Subsystem = Saved.Subsystem.Get())
			{
				if (FArrayProperty* Property = FindFProperty<FArrayProperty>(Subsystem->GetClass(), TEXT("ActorEntityRules")))
				{
					*Property->ContainerPtrToValuePtr<TArray<FActorEntityInteropRules>>(Subsystem) = MoveTemp(Saved.Rules);
				}
			}
		}
		SavedRules.Reset();
		FEnsureScope IgnoreTeardown([](const FEnsureHandlerArgs& Args)
		{
			return FCStringAnsi::Strstr(Args.Expression, "IsServerWorld(GWorld)") != nullptr;
		});
		Fixture.TearDown();
		VersePredicts().ResetAllDataAndCallbacks();
		SetupNetTests.AfterEach();
		ServerCharacter = nullptr;
		ClientCharacter = nullptr;
		ServerCharacterEntity = nullptr;
		ClientCharacterTransform = nullptr;
		ServerFollowerEntity = nullptr;
		ServerFollower = nullptr;
		ClientFollower = nullptr;
		ClientFollowerTransform = nullptr;
		ServerOriginFollowerEntity = nullptr;
		ServerOriginFollower = nullptr;
		ClientOriginFollowerTransform = nullptr;
		PathStartSeconds = -1.0;
		Samples.Reset();
		SampledRuns = 0;
		ClientResims = 0;
		ClientResimulatedFrames = 0;
		ClientMaxHeadCm = 0.0;
		ClientMaxBackCm = 0.0;
	}

	/** Each resimulated run that ends its frame against the forward run of that frame, from run FirstRun on; a frame resimulated in parts is judged by its last part. */
	FReadComparison CompareResimReads(int32 FirstRun, double ToleranceCm) const
	{
		FReadComparison Result;
		const TArray<FPredictsFollowerRun>& Runs = ClientFollower->Runs;
		const FPredictsFollowerRun* FirstForward = nullptr;
		const FPredictsFollowerRun* LastForward = nullptr;
		for (int32 Index = FirstRun; Index < Runs.Num(); ++Index)
		{
			const FPredictsFollowerRun& Run = Runs[Index];
			if (!Run.bResimulating)
			{
				FirstForward = FirstForward ? FirstForward : &Run;
				LastForward = &Run;
				continue;
			}
			++Result.ResimRuns;
			const bool bEndsItsFrame = Index + 1 >= Runs.Num() || !Runs[Index + 1].bResimulating || Runs[Index + 1].Frame != Run.Frame;
			FVector ForwardRead;
			if (bEndsItsFrame && ClientFollower->FindForwardRead(Run.Frame, ForwardRead))
			{
				const double ErrorCm = FVector::Distance(Run.Read, ForwardRead);
				++Result.Compared;
				Result.Mismatched += ErrorCm > ToleranceCm ? 1 : 0;
				Result.MaxErrorCm = FMath::Max(Result.MaxErrorCm, ErrorCm);
			}
		}
		Result.ForwardReadSpanCm = FirstForward && LastForward ? FVector::Distance(FirstForward->Read, LastForward->Read) : 0.0;
		return Result;
	}

	static double PathTurnSeconds()
	{
		return 0.5 * UE_DOUBLE_PI * PathTurnRadius / PathSpeed;
	}

	/** How long the whole path takes: a straight run, a quarter turn to the left and a straight run. */
	static double PathSeconds()
	{
		return 2.0 * PathStraightSeconds + PathTurnSeconds();
	}

	/** The pose the server character has Seconds into its path: still before it and after it. */
	void PlaceServerCharacterOnPath(double Seconds)
	{
		const double StraightCm = PathSpeed * PathStraightSeconds;
		FVector Location = PathStart;
		FVector Velocity = FVector::ZeroVector;
		double YawDegrees = 0.0;
		if (Seconds > 0.0 && Seconds <= PathStraightSeconds)
		{
			Location += FVector(PathSpeed * Seconds, 0.0, 0.0);
			Velocity = FVector(PathSpeed, 0.0, 0.0);
		}
		else if (Seconds > PathStraightSeconds && Seconds <= PathStraightSeconds + PathTurnSeconds())
		{
			const double Angle = (Seconds - PathStraightSeconds) * PathSpeed / PathTurnRadius;
			Location += FVector(StraightCm + PathTurnRadius * FMath::Sin(Angle), PathTurnRadius * (1.0 - FMath::Cos(Angle)), 0.0);
			Velocity = FVector(PathSpeed * FMath::Cos(Angle), PathSpeed * FMath::Sin(Angle), 0.0);
			YawDegrees = FMath::RadiansToDegrees(Angle);
		}
		else if (Seconds > PathStraightSeconds + PathTurnSeconds())
		{
			const double Along = FMath::Min(Seconds - PathStraightSeconds - PathTurnSeconds(), PathStraightSeconds);
			Location += FVector(StraightCm + PathTurnRadius, PathTurnRadius + PathSpeed * Along, 0.0);
			Velocity = Along < PathStraightSeconds ? FVector(0.0, PathSpeed, 0.0) : FVector::ZeroVector;
			YawDegrees = 90.0;
		}
		UE::Cadence::Tests::FScopedGWorld Scope(Fixture.ServerContext.World);
		CastChecked<UCadenceSimProxyTestMovement>(ServerCharacter->GetCharacterMovement())->ServerPlace(Location, FRotator(PathPitchDegrees, YawDegrees, 0.0), Velocity);
	}

	void SampleClientFrame()
	{
		const double Seconds = Fixture.ClientContext.World->GetTimeSeconds();
		if (!Samples.IsEmpty() && Samples.Last().Seconds >= Seconds)
		{
			return;
		}
		FFrameSample& Sample = Samples.AddDefaulted_GetRef();
		Sample.Seconds = Seconds;
		Sample.Capsule = ClientCharacter->GetActorLocation();
		Sample.DrawnRoot = ClientDrawnRootLocation();
		Sample.Entity = ClientCharacterTransform->GetGlobalFTransformUntracked().GetLocation() - BridgeOffset;
		const USkeletalMeshComponent* Mesh = ClientCharacter->GetMesh();
		Sample.DrawnRootRotation = Mesh ? (Mesh->GetComponentQuat() * ClientCharacter->GetBaseRotationOffset().Inverse()).GetNormalized() : ClientCharacter->GetActorQuat();
		Sample.EntityRotation = ClientCharacterTransform->GetGlobalFTransformUntracked().GetRotation();
		const UCharacterMovementComponent* Movement = ClientCharacter->GetCharacterMovement();
		Sample.SmoothedCapsule = Sample.Capsule + (Movement->HasPredictionData_Client() ? Movement->GetPredictionData_Client_Character()->MeshTranslationOffset : FVector::ZeroVector);
		Sample.HalfHeight = ClientCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
		Sample.EntityPlaced = ClientCharacterTransform->GetGlobalFTransformUntracked().GetLocation();
		for (; ClientFollower != nullptr && SampledRuns < ClientFollower->Runs.Num(); ++SampledRuns)
		{
			if (!ClientFollower->Runs[SampledRuns].bResimulating)
			{
				Sample.bRead = true;
				Sample.Read = ClientFollower->Runs[SampledRuns].Read;
			}
		}
		if (ClientFollowerTransform != nullptr)
		{
			Sample.PlacedFollowerDrawn = UE::SceneGraphAPI::GetRenderGlobalFTransform(ClientFollowerTransform->GetEntity()).GetLocation();
		}
		if (ClientOriginFollowerTransform != nullptr)
		{
			Sample.OriginFollowerDrawn = UE::SceneGraphAPI::GetRenderGlobalFTransform(ClientOriginFollowerTransform->GetEntity()).GetLocation();
		}
	}

	/** Runs the server character along its path until Seconds into it, sampling every client frame, the fast ones of a tick included; the first call starts the path. */
	void RunPathUntil(double Seconds)
	{
		Fixture.BeforeFastClientFrame = [this]()
		{
			SampleClientFrame();
		};
		if (PathStartSeconds < 0.0)
		{
			PathStartSeconds = Fixture.ServerContext.World->GetTimeSeconds() + PathLeadSeconds;
		}
		for (int32 Tick = 0; Tick < 2000 && Fixture.ServerContext.World->GetTimeSeconds() - PathStartSeconds < Seconds; ++Tick)
		{
			PlaceServerCharacterOnPath(Fixture.ServerContext.World->GetTimeSeconds() - PathStartSeconds);
			Fixture.Tick();
			SampleClientFrame();
		}
		Fixture.BeforeFastClientFrame = nullptr;
	}

	/** The whole path, and long enough after it for the client to draw the character to its end. */
	void RunPath()
	{
		RunPathUntil(PathSeconds() + 0.6);
	}

	/** The drawn root's speed and heading around Samples[Index], over ReferenceWindowSeconds either side; false when the root was not travelling there. */
	bool FindReference(int32 Index, double& OutSpeed, FVector& OutHeading) const
	{
		int32 First = Index;
		int32 Last = Index;
		while (First > 0 && Samples[Index].Seconds - Samples[First].Seconds < ReferenceWindowSeconds)
		{
			--First;
		}
		while (Last < Samples.Num() - 1 && Samples[Last].Seconds - Samples[Index].Seconds < ReferenceWindowSeconds)
		{
			++Last;
		}
		const double Seconds = Samples[Last].Seconds - Samples[First].Seconds;
		const FVector Travel = Samples[Last].DrawnRoot - Samples[First].DrawnRoot;
		if (Seconds <= 0.0 || Travel.Size() / Seconds < TravellingSpeed)
		{
			return false;
		}
		OutSpeed = Travel.Size() / Seconds;
		OutHeading = Travel.GetSafeNormal();
		return true;
	}

	FMotionStats ComputeMotion(TFunctionRef<FVector(const FFrameSample&)> PointOf) const
	{
		FMotionStats Stats;
		double SpeedSum = 0.0;
		double SpeedSquaredSum = 0.0;
		for (int32 Index = 1; Index < Samples.Num(); ++Index)
		{
			double ReferenceSpeed = 0.0;
			FVector Heading;
			const double Seconds = Samples[Index].Seconds - Samples[Index - 1].Seconds;
			if (Seconds <= 0.0 || !FindReference(Index, ReferenceSpeed, Heading))
			{
				continue;
			}
			const FVector Step = PointOf(Samples[Index]) - PointOf(Samples[Index - 1]);
			const double Speed = Step.Size() / Seconds;
			++Stats.Steps;
			Stats.Stalls += Speed < 0.5 * ReferenceSpeed ? 1 : 0;
			Stats.Lurches += Speed > 1.5 * ReferenceSpeed ? 1 : 0;
			Stats.Backward += FVector::DotProduct(Step, Heading) < -0.05 ? 1 : 0;
			SpeedSum += Speed;
			SpeedSquaredSum += Speed * Speed;
		}
		if (Stats.Steps > 0)
		{
			Stats.MeanSpeed = SpeedSum / Stats.Steps;
			Stats.SpeedSd = FMath::Sqrt(FMath::Max(0.0, SpeedSquaredSum / Stats.Steps - Stats.MeanSpeed * Stats.MeanSpeed));
		}
		return Stats;
	}

	/** How far PointOf is from ReferenceOf plus Offset over the travelling frames of Samples[First, Last); a frame is above when it is further than AllowedCm. */
	FErrorStats ComputeError(int32 First, int32 Last, TFunctionRef<FVector(const FFrameSample&)> PointOf, TFunctionRef<FVector(const FFrameSample&)> ReferenceOf, const FVector& Offset, double AllowedCm) const
	{
		FErrorStats Stats;
		double Sum = 0.0;
		for (int32 Index = FMath::Max(First, 1); Index < FMath::Min(Last, Samples.Num()); ++Index)
		{
			double ReferenceSpeed = 0.0;
			FVector Heading;
			if (!FindReference(Index, ReferenceSpeed, Heading))
			{
				continue;
			}
			const double ErrorCm = FVector::Distance(PointOf(Samples[Index]), ReferenceOf(Samples[Index]) + Offset);
			++Stats.Frames;
			Stats.FramesAbove += ErrorCm > AllowedCm ? 1 : 0;
			Stats.MaxCm = FMath::Max(Stats.MaxCm, ErrorCm);
			Sum += ErrorCm;
		}
		Stats.MeanCm = Stats.Frames > 0 ? Sum / Stats.Frames : 0.0;
		return Stats;
	}

	/** The same over every sample, against the drawn root. */
	FErrorStats ComputeErrorFromDrawnRoot(TFunctionRef<FVector(const FFrameSample&)> PointOf, const FVector& Offset, double AllowedCm) const
	{
		return ComputeError(0, Samples.Num(), PointOf, [](const FFrameSample& Sample) { return Sample.DrawnRoot; }, Offset, AllowedCm);
	}

	/** The largest angle between the entity and the drawn root over the travelling frames, in degrees, and in OutTurnedDegrees how far the drawn root turned over them. */
	double ComputeMaxTurnErrorDegrees(double& OutTurnedDegrees) const
	{
		double MaxDegrees = 0.0;
		const FFrameSample* FirstTravelling = nullptr;
		OutTurnedDegrees = 0.0;
		for (int32 Index = 1; Index < Samples.Num(); ++Index)
		{
			double ReferenceSpeed = 0.0;
			FVector Heading;
			if (FindReference(Index, ReferenceSpeed, Heading))
			{
				FirstTravelling = FirstTravelling ? FirstTravelling : &Samples[Index];
				OutTurnedDegrees = FMath::Max(OutTurnedDegrees, FMath::RadiansToDegrees(Samples[Index].DrawnRootRotation.AngularDistance(FirstTravelling->DrawnRootRotation)));
				MaxDegrees = FMath::Max(MaxDegrees, FMath::RadiansToDegrees(Samples[Index].EntityRotation.AngularDistance(Samples[Index].DrawnRootRotation)));
			}
		}
		return MaxDegrees;
	}

	static FString MotionText(const FMotionStats& Stats)
	{
		return FString::Printf(TEXT("steps=%d|stalls=%d|lurches=%d|backward=%d|meanSpeed=%.0f|speedSd=%.0f"), Stats.Steps, Stats.Stalls, Stats.Lurches, Stats.Backward, Stats.MeanSpeed, Stats.SpeedSd);
	}

	static FString ErrorText(const FErrorStats& Stats)
	{
		return FString::Printf(TEXT("frames=%d|above=%d|maxCm=%.2f|meanCm=%.2f"), Stats.Frames, Stats.FramesAbove, Stats.MaxCm, Stats.MeanCm);
	}

	void EntityFollowsDrawnRoot(bool bLeaveCapsuleToUpdates, ENetworkSmoothingMode InSmoothingMode);
	void FollowersStayWithDrawnCharacter(UE::Cadence::Tests::FFrameTimes::EMode FrameMode, uint32 LagFrames = 0);
	void EntityLeavesAndRejoinsDrawnRoot();
	void EntityReturnsToCapsuleWithoutAnUpdate();
	void EntityKeepsToCrouchingProxy(bool bGroundOrigin, bool bKeepBase, bool bNoPredictionData = false);
	void EntityStaysOnCapsule();
	void ResimReadsProxyRoot(bool bPoseCacheForProxies);

END_DEFINE_CADENCE_SPEC(FSimProxyCharacterTests)

void FSimProxyCharacterTests::EntityFollowsDrawnRoot(bool bLeaveCapsuleToUpdates, ENetworkSmoothingMode InSmoothingMode)
{
	UCadenceSimProxyTestMovement::bLeaveCapsuleToUpdates = bLeaveCapsuleToUpdates;
	SmoothingMode = InSmoothingMode;
	/** Exponential smoothing keeps a turn on the mesh, composed with the capsule's own. */
	PathPitchDegrees = InSmoothingMode == ENetworkSmoothingMode::Exponential ? 20.0 : 0.0;
	Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableFast);
	if (!SetUpWorlds(EFollowers::None))
	{
		return;
	}
	RunPath();

	const FMotionStats RootMotion = ComputeMotion([](const FFrameSample& Sample) { return Sample.DrawnRoot; });
	const FMotionStats CapsuleMotion = ComputeMotion([](const FFrameSample& Sample) { return Sample.Capsule; });
	const FMotionStats EntityMotion = ComputeMotion([](const FFrameSample& Sample) { return Sample.Entity; });
	const FErrorStats EntityError = ComputeErrorFromDrawnRoot([](const FFrameSample& Sample) { return Sample.Entity; }, FVector::ZeroVector, 0.05);
	double TurnedDegrees = 0.0;
	const double MaxTurnErrorDegrees = ComputeMaxTurnErrorDegrees(TurnedDegrees);
	AddInfo(FString::Printf(TEXT("SIMPROXYENTITY|leaveCapsule=%d|samples=%d|root|%s"), bLeaveCapsuleToUpdates ? 1 : 0, Samples.Num(), *MotionText(RootMotion)));
	AddInfo(FString::Printf(TEXT("SIMPROXYENTITY|leaveCapsule=%d|capsule|%s"), bLeaveCapsuleToUpdates ? 1 : 0, *MotionText(CapsuleMotion)));
	AddInfo(FString::Printf(TEXT("SIMPROXYENTITY|leaveCapsule=%d|entity|%s|error|%s|maxTurnDeg=%.2f|turnedDeg=%.1f"), bLeaveCapsuleToUpdates ? 1 : 0, *MotionText(EntityMotion), *ErrorText(EntityError), MaxTurnErrorDegrees, TurnedDegrees));

	if (!TestTrue(FString::Printf(TEXT("the drawn root travelled smoothly over enough client frames to judge by (%d steps, %d stalls) and turned (%.1f degrees)"), RootMotion.Steps, RootMotion.Stalls, TurnedDegrees),
		RootMotion.Steps >= 60 && RootMotion.Stalls * 10 < RootMotion.Steps && TurnedDegrees > 60.0))
	{
		return;
	}
	TestEqual(FString::Printf(TEXT("frames the entity was away from the drawn root (furthest %.2f cm)"), EntityError.MaxCm), EntityError.FramesAbove, 0);
	TestTrue(FString::Printf(TEXT("the entity stalls no more often than the drawn root (%d against %d)"), EntityMotion.Stalls, RootMotion.Stalls), EntityMotion.Stalls <= RootMotion.Stalls);
	TestEqual(TEXT("frames the entity stepped backwards"), EntityMotion.Backward, 0);
	TestTrue(FString::Printf(TEXT("the entity is turned as the drawn root is (furthest apart %.2f degrees)"), MaxTurnErrorDegrees), MaxTurnErrorDegrees < 0.1);
	const double RestErrorCm = FVector::Distance(Samples.Last().Entity, Samples.Last().DrawnRoot);
	TestTrue(FString::Printf(TEXT("the entity rests on the drawn root once the character has stopped (%.2f cm away)"), RestErrorCm), RestErrorCm < 0.05);
}

void FSimProxyCharacterTests::EntityKeepsToCrouchingProxy(bool bGroundOrigin, bool bKeepBase, bool bNoPredictionData)
{
	Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableFast);
	if (!SetUpWorlds(EFollowers::Reads) || (bGroundOrigin && !SetClientGroundOrigin()))
	{
		return;
	}
	/** The character stands still throughout: once it has crouched or stood up, nothing moves its capsule or its mesh again. */
	const double StandingHalfHeight = ClientCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const double StandingZ = ClientCharacter->GetActorLocation().Z;
	TickAndSample(10);
	UCharacterMovementComponent* ClientMovement = ClientCharacter->GetCharacterMovement();
	if (bNoPredictionData)
	{
		/** As a proxy nothing has smoothed since it became relevant: the crouch itself creates its prediction data, after it has resized the capsule. */
		ClientMovement->ResetPredictionData_Client();
	}
	const bool bHadPredictionData = ClientMovement->HasPredictionData_Client();
	if (bNoPredictionData)
	{
		TestFalse(TEXT("the proxy has no prediction data before it crouches"), bHadPredictionData);
	}
	const bool bSmoothingCompleteBefore = ClientMovement->bNetworkSmoothingComplete;
	const int32 CrouchFrom = Samples.Num();
	SetServerCrouched(true, bKeepBase);
	TickAndSample(40);
	const bool bSmoothingCompleteCrouched = ClientMovement->bNetworkSmoothingComplete;
	const double CrouchedOffsetZ = ClientMovement->HasPredictionData_Client() ? ClientMovement->GetPredictionData_Client_Character()->MeshTranslationOffset.Z : 0.0;
	const double CrouchedHalfHeight = ClientCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const double LoweredCm = StandingZ - ClientCharacter->GetActorLocation().Z;
	const double CrouchedFromServerCm = ClientEntityFromServerCm(bGroundOrigin);
	const int32 StandFrom = Samples.Num();
	SetServerCrouched(false, bKeepBase);
	TickAndSample(40);
	const double StoodUpHalfHeight = ClientCharacter->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
	const double StoodUpFromServerCm = ClientEntityFromServerCm(bGroundOrigin);

	const FErrorStats Crouching = ComputePlacementError(CrouchFrom, StandFrom, bGroundOrigin, false, 0.05);
	const FErrorStats StandingUp = ComputePlacementError(StandFrom, Samples.Num(), bGroundOrigin, false, 0.05);
	const FErrorStats FromMesh = ComputePlacementError(CrouchFrom, Samples.Num(), bGroundOrigin, true, 0.05);
	const FErrorStats Reads = ComputeReadError(CrouchFrom, Samples.Num(), 0.05);
	AddInfo(FString::Printf(TEXT("SIMPROXYCROUCH|ground=%d|keepBase=%d|halfHeight=%.2f->%.2f->%.2f|loweredCm=%.2f|crouching|%s|fromServerCm=%.2f|standingUp|%s|fromServerCm=%.2f|fromMesh|%s|reads|%s|hadData=%d|completeBefore=%d|completeCrouched=%d|crouchedOffsetZ=%.2f"),
		bGroundOrigin ? 1 : 0, bKeepBase ? 1 : 0, StandingHalfHeight, CrouchedHalfHeight, StoodUpHalfHeight, LoweredCm, *ErrorText(Crouching), CrouchedFromServerCm, *ErrorText(StandingUp), StoodUpFromServerCm, *ErrorText(FromMesh), *ErrorText(Reads), bHadPredictionData ? 1 : 0, bSmoothingCompleteBefore ? 1 : 0, bSmoothingCompleteCrouched ? 1 : 0, CrouchedOffsetZ));

	/** A base kept in place lowers the capsule's centre by the change in half height; a centre kept in place does not move it. */
	const bool bCapsuleMovedAsAsked = bKeepBase ? LoweredCm > 10.0 : FMath::Abs(LoweredCm) < 0.05;
	if (!TestTrue(FString::Printf(TEXT("the proxy crouched (half height %.2f to %.2f, capsule %.2f cm lower) and stood up again (half height %.2f), read by the probe on %d frames"), StandingHalfHeight, CrouchedHalfHeight, LoweredCm, StoodUpHalfHeight, Reads.Frames),
		CrouchedHalfHeight < StandingHalfHeight - 10.0 && bCapsuleMovedAsAsked && StoodUpHalfHeight > StandingHalfHeight - 1.0 && Crouching.Frames >= 20 && StandingUp.Frames >= 20 && Reads.Frames >= 20))
	{
		return;
	}
	TestEqual(FString::Printf(TEXT("frames a handler read the entity elsewhere than it ended the frame (furthest %.2f cm)"), Reads.MaxCm), Reads.FramesAbove, 0);
	TestEqual(FString::Printf(TEXT("frames the entity was off its place while the proxy crouched (furthest %.2f cm)"), Crouching.MaxCm), Crouching.FramesAbove, 0);
	TestEqual(FString::Printf(TEXT("frames the entity was off its place while the proxy stood up (furthest %.2f cm)"), StandingUp.MaxCm), StandingUp.FramesAbove, 0);
	TestEqual(FString::Printf(TEXT("frames the entity was off where the mesh draws the root (furthest %.2f cm)"), FromMesh.MaxCm), FromMesh.FramesAbove, 0);
	/** A proxy that crouched about its centre is drawn a crouch lower until its next movement update: the engine takes the crouch out of the mesh offset for a move of the capsule that does not come. */
	if (bKeepBase)
	{
		TestTrue(FString::Printf(TEXT("the crouched proxy's entity is where the server character puts it (%.2f cm away)"), CrouchedFromServerCm), CrouchedFromServerCm < 0.05);
	}
	TestTrue(FString::Printf(TEXT("the entity of the proxy that stood up is where the server character puts it (%.2f cm away)"), StoodUpFromServerCm), StoodUpFromServerCm < 0.05);
}

void FSimProxyCharacterTests::FollowersStayWithDrawnCharacter(UE::Cadence::Tests::FFrameTimes::EMode FrameMode, uint32 LagFrames)
{
	Fixture.FrameTimes.Reset(FrameMode);
	Fixture.LagFrames = LagFrames;
	if (!SetUpWorlds(EFollowers::PlacesAndOrigin))
	{
		return;
	}
	const int32 FirstRun = ClientFollower->Runs.Num();
	RunPath();

	const FVector FollowOffset = BridgeOffset + FVector(0.0, 0.0, verse::predicts_follower_probe::FollowUp);
	const FMotionStats RootMotion = ComputeMotion([](const FFrameSample& Sample) { return Sample.DrawnRoot; });
	const FMotionStats OriginMotion = ComputeMotion([](const FFrameSample& Sample) { return Sample.OriginFollowerDrawn; });
	const FMotionStats PlacedMotion = ComputeMotion([](const FFrameSample& Sample) { return Sample.PlacedFollowerDrawn; });
	const FErrorStats OriginError = ComputeErrorFromDrawnRoot([](const FFrameSample& Sample) { return Sample.OriginFollowerDrawn; }, FollowOffset, 0.05);
	const FErrorStats PlacedError = ComputeErrorFromDrawnRoot([](const FFrameSample& Sample) { return Sample.PlacedFollowerDrawn; }, FollowOffset, 0.05);
	const FReadComparison Reads = CompareResimReads(FirstRun, 0.05);
	AddInfo(FString::Printf(TEXT("SIMPROXYFOLLOW|lagFrames=%u|samples=%d|root|%s"), LagFrames, Samples.Num(), *MotionText(RootMotion)));
	AddInfo(FString::Printf(TEXT("SIMPROXYFOLLOW|origin|%s|error|%s"), *MotionText(OriginMotion), *ErrorText(OriginError)));
	AddInfo(FString::Printf(TEXT("SIMPROXYFOLLOW|placed|%s|error|%s"), *MotionText(PlacedMotion), *ErrorText(PlacedError)));
	AddInfo(FString::Printf(TEXT("SIMPROXYFOLLOW|resims=%d|replayedFrames=%d|maxHeadCm=%.2f|maxBackCm=%.2f|resimRuns=%d|compared=%d|mismatched=%d|maxReadErrorCm=%.2f"),
		ClientResims, ClientResimulatedFrames, ClientMaxHeadCm, ClientMaxBackCm, Reads.ResimRuns, Reads.Compared, Reads.Mismatched, Reads.MaxErrorCm));

	if (!TestTrue(FString::Printf(TEXT("the drawn root travelled over enough client frames to judge by (%d steps), through resims of the placed follower (%d, %d reads compared)"), RootMotion.Steps, ClientResims, Reads.Compared),
		RootMotion.Steps >= 60 && ClientResims >= 5 && Reads.Compared >= 5))
	{
		return;
	}
	TestEqual(FString::Printf(TEXT("frames the origin follower was drawn away from the drawn character (furthest %.2f cm)"), OriginError.MaxCm), OriginError.FramesAbove, 0);
	TestEqual(TEXT("frames the origin follower stepped backwards"), OriginMotion.Backward, 0);
	TestEqual(FString::Printf(TEXT("frames the placed follower was drawn away from the drawn character (furthest %.2f cm)"), PlacedError.MaxCm), PlacedError.FramesAbove, 0);
	TestEqual(TEXT("frames the placed follower stepped backwards"), PlacedMotion.Backward, 0);
	TestTrue(FString::Printf(TEXT("the placed follower stalls no more often than the drawn root (%d against %d)"), PlacedMotion.Stalls, RootMotion.Stalls), PlacedMotion.Stalls <= RootMotion.Stalls);
	TestTrue(FString::Printf(TEXT("no resim moved the head (largest head correction %.2f cm over %d resims)"), ClientMaxHeadCm, ClientResims), ClientMaxHeadCm < 0.5);
	/** A fast client's frames outnumber its captures, and a resimulated frame with no capture of its own reads the pose of the capture after it. */
	if (FrameMode != UE::Cadence::Tests::FFrameTimes::EMode::VariableFast)
	{
		TestEqual(FString::Printf(TEXT("resimulated runs that read the character elsewhere than the forward run of their frame (furthest %.2f cm)"), Reads.MaxErrorCm), Reads.Mismatched, 0);
	}
}

void FSimProxyCharacterTests::EntityLeavesAndRejoinsDrawnRoot()
{
	UCadenceSimProxyTestMovement::bLeaveCapsuleToUpdates = true;
	Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableFast);
	if (!SetUpWorlds(EFollowers::None))
	{
		return;
	}
	/** Three stretches of the path: following the smoothed root, switched off, switched on again. A few frames after each switch are left out. */
	constexpr int32 SettleFrames = 4;
	RunPathUntil(0.8);
	const int32 OffFrom = Samples.Num() + SettleFrames;
	Fixture.CVars.SetInt(TEXT("ActorEntity.TransformBridge.FollowSmoothedProxyRoot"), 0);
	RunPathUntil(1.6);
	const int32 OnFrom = Samples.Num() + SettleFrames;
	Fixture.CVars.SetInt(TEXT("ActorEntity.TransformBridge.FollowSmoothedProxyRoot"), 1);
	RunPath();

	const auto EntityOf = [](const FFrameSample& Sample) { return Sample.Entity; };
	const auto CapsuleOf = [](const FFrameSample& Sample) { return Sample.Capsule; };
	const auto DrawnRootOf = [](const FFrameSample& Sample) { return Sample.DrawnRoot; };
	const FErrorStats WhileOffFromCapsule = ComputeError(OffFrom, OnFrom - SettleFrames, EntityOf, CapsuleOf, FVector::ZeroVector, 0.05);
	const FErrorStats WhileOffFromDrawnRoot = ComputeError(OffFrom, OnFrom - SettleFrames, EntityOf, DrawnRootOf, FVector::ZeroVector, 0.05);
	const FErrorStats BeforeFromDrawnRoot = ComputeError(0, OffFrom - SettleFrames, EntityOf, DrawnRootOf, FVector::ZeroVector, 0.05);
	const FErrorStats AfterFromDrawnRoot = ComputeError(OnFrom, Samples.Num(), EntityOf, DrawnRootOf, FVector::ZeroVector, 0.05);
	AddInfo(FString::Printf(TEXT("SIMPROXYSWITCH|before|%s|offFromCapsule|%s|offFromDrawnRoot|%s|after|%s"), *ErrorText(BeforeFromDrawnRoot), *ErrorText(WhileOffFromCapsule), *ErrorText(WhileOffFromDrawnRoot), *ErrorText(AfterFromDrawnRoot)));

	if (!TestTrue(FString::Printf(TEXT("travelling frames in each stretch (%d, %d, %d), the capsule away from the drawn root while switched off (furthest %.2f cm)"), BeforeFromDrawnRoot.Frames, WhileOffFromCapsule.Frames, AfterFromDrawnRoot.Frames, WhileOffFromDrawnRoot.MaxCm),
		BeforeFromDrawnRoot.Frames >= 15 && WhileOffFromCapsule.Frames >= 15 && AfterFromDrawnRoot.Frames >= 15 && WhileOffFromDrawnRoot.MaxCm > 5.0))
	{
		return;
	}
	TestEqual(FString::Printf(TEXT("frames the entity was away from the drawn root before the switch (furthest %.2f cm)"), BeforeFromDrawnRoot.MaxCm), BeforeFromDrawnRoot.FramesAbove, 0);
	TestEqual(FString::Printf(TEXT("frames the entity was away from the capsule while switched off (furthest %.2f cm)"), WhileOffFromCapsule.MaxCm), WhileOffFromCapsule.FramesAbove, 0);
	TestEqual(FString::Printf(TEXT("frames the entity was away from the drawn root once switched on again (furthest %.2f cm)"), AfterFromDrawnRoot.MaxCm), AfterFromDrawnRoot.FramesAbove, 0);
}

void FSimProxyCharacterTests::EntityReturnsToCapsuleWithoutAnUpdate()
{
	UCadenceSimProxyTestMovement::bLeaveCapsuleToUpdates = true;
	Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableFast);
	if (!SetUpWorlds(EFollowers::None))
	{
		return;
	}
	RunPathUntil(0.8);
	const double AwayAtSwitchCm = Samples.IsEmpty() ? 0.0 : FVector::Distance(Samples.Last().Entity, Samples.Last().Capsule);
	if (!TestTrue(FString::Printf(TEXT("smoothing has the entity off the capsule when following is switched off (%.2f cm)"), AwayAtSwitchCm), AwayAtSwitchCm > 5.0))
	{
		return;
	}
	Fixture.CVars.SetInt(TEXT("ActorEntity.TransformBridge.FollowSmoothedProxyRoot"), 0);
	/** The server character is not placed again, so no movement update moves the capsule: only the mesh still moves, as smoothing plays out. */
	Fixture.Tick();
	const double AwayNextTickCm = FVector::Distance(ClientCharacterTransform->GetGlobalFTransformUntracked().GetLocation() - BridgeOffset, ClientCharacter->GetActorLocation());
	const double DrawnAwayNextTickCm = FVector::Distance(ClientDrawnRootLocation(), ClientCharacter->GetActorLocation());
	Fixture.Tick(39);
	const double AwayAfterCm = FVector::Distance(ClientCharacterTransform->GetGlobalFTransformUntracked().GetLocation() - BridgeOffset, ClientCharacter->GetActorLocation());
	AddInfo(FString::Printf(TEXT("SIMPROXYSWITCH|noUpdate|awayAtSwitchCm=%.2f|awayNextTickCm=%.2f|drawnAwayNextTickCm=%.2f|awayAfterCm=%.2f"), AwayAtSwitchCm, AwayNextTickCm, DrawnAwayNextTickCm, AwayAfterCm));
	TestTrue(FString::Printf(TEXT("the entity is back on the capsule a tick after the switch (%.2f cm away, the root still drawn %.2f cm off the capsule)"), AwayNextTickCm, DrawnAwayNextTickCm), AwayNextTickCm < 0.05);
	TestTrue(FString::Printf(TEXT("the entity is back on the capsule with no movement update after the switch (%.2f cm away)"), AwayAfterCm), AwayAfterCm < 0.05);
}

void FSimProxyCharacterTests::EntityStaysOnCapsule()
{
	UCadenceSimProxyTestMovement::bLeaveCapsuleToUpdates = true;
	Fixture.FrameTimes.Reset(UE::Cadence::Tests::FFrameTimes::EMode::VariableFast);
	if (!SetUpWorlds(EFollowers::None))
	{
		return;
	}
	RunPath();

	const auto EntityOf = [](const FFrameSample& Sample) { return Sample.Entity; };
	const auto CapsuleOf = [](const FFrameSample& Sample) { return Sample.Capsule; };
	const auto DrawnRootOf = [](const FFrameSample& Sample) { return Sample.DrawnRoot; };
	const FErrorStats FromCapsule = ComputeError(0, Samples.Num(), EntityOf, CapsuleOf, FVector::ZeroVector, 0.05);
	const FErrorStats CapsuleFromDrawnRoot = ComputeError(0, Samples.Num(), CapsuleOf, DrawnRootOf, FVector::ZeroVector, 0.05);
	AddInfo(FString::Printf(TEXT("SIMPROXYCAPSULE|subEntities=%d|entityToActor=%d|fromCapsule|%s|capsuleFromDrawnRoot|%s"),
		static_cast<int32>(SubEntitiesConsidered), bAllowEntityToActorOnClient ? 1 : 0, *ErrorText(FromCapsule), *ErrorText(CapsuleFromDrawnRoot)));

	if (TestTrue(FString::Printf(TEXT("travelling frames to judge by (%d), with smoothing drawing the root off the capsule (furthest %.2f cm)"), FromCapsule.Frames, CapsuleFromDrawnRoot.MaxCm),
		FromCapsule.Frames >= 60 && CapsuleFromDrawnRoot.MaxCm > 5.0))
	{
		TestEqual(FString::Printf(TEXT("frames the entity was away from the capsule (furthest %.2f cm)"), FromCapsule.MaxCm), FromCapsule.FramesAbove, 0);
	}
}

void FSimProxyCharacterTests::ResimReadsProxyRoot(bool bPoseCacheForProxies)
{
	Fixture.CVars.SetInt(TEXT("cadence.ExternalPoseCache.SimulatedProxies"), bPoseCacheForProxies ? 1 : 0);
	if (!SetUpWorlds(EFollowers::Reads))
	{
		return;
	}
	UE::Cadence::Tests::FScopedGWorld Scope(Fixture.ClientContext.World);
	USceneComponent* Root = ClientCharacter->GetRootComponent();
	const int32 FirstRun = ClientFollower->Runs.Num();
	const FVector FirstLocation = Root->GetComponentLocation();
	/** The root moves before each tick, where a movement update lands: the frame's handlers read the pose it moved to. */
	for (int32 Index = 0; Index < 60; ++Index)
	{
		Root->SetWorldLocation(Root->GetComponentLocation() + FVector(3.0, 0.0, 0.0), false, nullptr, ETeleportType::TeleportPhysics);
		Fixture.Tick();
	}
	const double MovedCm = FVector::Distance(Root->GetComponentLocation(), FirstLocation);
	const FReadComparison Reads = CompareResimReads(FirstRun, 0.05);
	AddInfo(FString::Printf(TEXT("SIMPROXYREAD|poseCache=%d|moved=%.1f|forwardReadSpan=%.1f|resimRuns=%d|compared=%d|mismatched=%d|maxErrorCm=%.2f"),
		bPoseCacheForProxies ? 1 : 0, MovedCm, Reads.ForwardReadSpanCm, Reads.ResimRuns, Reads.Compared, Reads.Mismatched, Reads.MaxErrorCm));
	if (TestTrue(FString::Printf(TEXT("forward runs read the root as it moved (%.1f of %.1f cm), and resimulated runs have a forward run of their frame to compare with (%d)"), Reads.ForwardReadSpanCm, MovedCm, Reads.Compared),
		Reads.ForwardReadSpanCm > 0.8 * MovedCm && Reads.Compared >= 5))
	{
		if (bPoseCacheForProxies)
		{
			TestEqual(FString::Printf(TEXT("resimulated runs that read the root elsewhere than the forward run of their frame (furthest %.2f cm)"), Reads.MaxErrorCm), Reads.Mismatched, 0);
		}
		else
		{
			TestTrue(FString::Printf(TEXT("with the switch off, resimulated runs read the root elsewhere than the forward run of their frame (%d of %d)"), Reads.Mismatched, Reads.Compared), Reads.Mismatched > 0);
		}
	}
}

void FSimProxyCharacterTests::Define()
{
	AfterEach([this]()
	{
		TearDownWorlds();
	});
	/** Variable Tick alone: Fixed Tick resimulates on a misprediction only, and nothing here mispredicts. */
	DefineForCadenceMode(UE::Cadence::Tests::ECadenceMode::VariableTick, [this]()
	{
		It("a resimulated frame reads a simulated proxy's root where the forward frame read it", [this]()
		{
			ResimReadsProxyRoot(true);
		});

		It("a resimulated frame reads a simulated proxy's root elsewhere than the forward frame did with cadence.ExternalPoseCache.SimulatedProxies off", [this]()
		{
			ResimReadsProxyRoot(false);
		});
	});
	DefineForEachCadenceMode([this]()
	{
		It("a simulated proxy's entity follows the root where it is drawn while the capsule waits for movement updates", [this]()
		{
			EntityFollowsDrawnRoot(true, ENetworkSmoothingMode::Linear);
		});

		It("a simulated proxy's entity follows the root where it is drawn while the capsule is simulated forward between updates", [this]()
		{
			EntityFollowsDrawnRoot(false, ENetworkSmoothingMode::Linear);
		});

		It("a simulated proxy's entity follows the root where it is drawn under exponential smoothing", [this]()
		{
			EntityFollowsDrawnRoot(true, ENetworkSmoothingMode::Exponential);
		});

		It("a simulated proxy's entity goes back onto its capsule when following the drawn root is switched off, and onto the drawn root when it is switched on again", [this]()
		{
			EntityLeavesAndRejoinsDrawnRoot();
		});

		It("a simulated proxy's entity goes back onto its capsule when following the drawn root is switched off and no movement update follows", [this]()
		{
			EntityReturnsToCapsuleWithoutAnUpdate();
		});

		It("a simulated proxy's entity stays on its capsule when its rule considers sub-entities", [this]()
		{
			SubEntitiesConsidered = EConsideredForActorEntityInterop::Partial;
			EntityStaysOnCapsule();
		});

		It("a simulated proxy's entity stays on its capsule when the entity can drive the actor on the client", [this]()
		{
			bAllowEntityToActorOnClient = true;
			EntityStaysOnCapsule();
		});

		It("a simulated proxy's entity keeps to the proxy as it crouches and stands up without moving", [this]()
		{
			EntityKeepsToCrouchingProxy(false, true);
		});

		It("a simulated proxy's entity at the capsule's base keeps to the proxy as it crouches and stands up without moving", [this]()
		{
			EntityKeepsToCrouchingProxy(true, true);
		});

		It("a simulated proxy's entity keeps to the proxy as it crouches and stands up about its centre", [this]()
		{
			EntityKeepsToCrouchingProxy(false, false);
		});

		It("a simulated proxy's entity at the capsule's base keeps to the proxy as it crouches and stands up about its centre", [this]()
		{
			EntityKeepsToCrouchingProxy(true, false);
		});

		It("a simulated proxy's entity keeps to the proxy that crouches before anything has smoothed it", [this]()
		{
			EntityKeepsToCrouchingProxy(false, true, true);
		});

		It("a simulated proxy's entity keeps to the proxy that crouches about its centre before anything has smoothed it", [this]()
		{
			EntityKeepsToCrouchingProxy(false, false, true);
		});

		It("what follows a simulated proxy stays with the drawn character on a client faster than the movement updates", [this]()
		{
			FollowersStayWithDrawnCharacter(UE::Cadence::Tests::FFrameTimes::EMode::VariableFast);
		});

		It("what follows a simulated proxy stays with the drawn character under independent frame times", [this]()
		{
			FollowersStayWithDrawnCharacter(UE::Cadence::Tests::FFrameTimes::EMode::VariableIndependent);
		});

		It("what follows a simulated proxy stays with the drawn character with the network three frames late each way", [this]()
		{
			FollowersStayWithDrawnCharacter(UE::Cadence::Tests::FFrameTimes::EMode::VariableIndependent, 3);
		});
	});
}

} // namespace CadenceSceneGraphTests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
