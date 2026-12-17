// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TransformComponentBridge.h"
#include "ActorEntitySubsystem.h"
#include "ActorEntityComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/EngineTypes.h"
#include "Engine/World.h"
#include "Entity.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Controller.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PawnMovementComponent.h"
#include "TransformEntityComponent.h"

#include "SceneGraph.transform_bridge_offset_interface.gen.h"
#include "SceneGraph.transform_bridge_offset_interface.gen.ipp"
#include "SceneGraph.transform_bridge_origin.gen.h"
#include "SceneGraph.transform_bridge_origin.gen.ipp"

float CVar_EqualityTolerance_EntityToActor = UE_KINDA_SMALL_NUMBER;
static FAutoConsoleVariableRef CVarEqualityToleranceEntityToActor(TEXT("ActorEntity.TransformBridge.EqualityTolerance.EntityToActor"), CVar_EqualityTolerance_EntityToActor, TEXT(""), ECVF_Default);

float CVar_EqualityTolerance_ActorToEntity = UE_KINDA_SMALL_NUMBER;
static FAutoConsoleVariableRef CVarEqualityToleranceActorToEntity(TEXT("ActorEntity.TransformBridge.EqualityTolerance.ActorToEntity"), CVar_EqualityTolerance_ActorToEntity, TEXT(""), ECVF_Default);

bool CVar_AllowEntityToActorOnClient = false;
static FAutoConsoleVariableRef CVarAllowEntityToActorOnClient(TEXT("ActorEntity.TransformBridge.AllowEntityToActorOnClient"), CVar_AllowEntityToActorOnClient, TEXT(""), ECVF_Default);

static bool CVar_PreservePendingEntityWrites = true;
static FAutoConsoleVariableRef CVarPreservePendingEntityWrites(TEXT("ActorEntity.TransformBridge.PreservePendingEntityWrites"), CVar_PreservePendingEntityWrites,
	TEXT("Where the entity->actor push is bound (authority by default), actor movement doesn't overwrite an entity transform write the push hasn't applied yet, ")
	TEXT("and a push that moves a pawn root driven by its current movement component farther than its velocity and bounds explain lands as a teleport."),
	ECVF_Default);

static bool CVar_ReplicateDefaultTransformOrigin = true;
static FAutoConsoleVariableRef CVarReplicateDefaultTransformOrigin(TEXT("ActorEntity.TransformBridge.ReplicateDefaultOrigin"), CVar_ReplicateDefaultTransformOrigin,
	TEXT("Replicate the authority's resolved default transform bridge origin on UActorEntityComponent so clients do not diverge from the server when local lookup state is not ready yet."),
	ECVF_Default);

static bool CVar_FollowSmoothedProxyRoot = true;
static FAutoConsoleVariableRef CVarFollowSmoothedProxyRoot(TEXT("ActorEntity.TransformBridge.FollowSmoothedProxyRoot"), CVar_FollowSmoothedProxyRoot,
	TEXT("On a client, the entity of a simulated proxy character follows its root where network smoothing draws it, the capsule plus the mesh offset ")
	TEXT("its movement component still has to play out, instead of the capsule alone, which only moves when a movement update arrives."),
	ECVF_Default);

namespace UE::ActorEntity::Private
{
	/** Where network smoothing draws the root Component of a simulated proxy character through Mesh; false, OutTransform untouched, when Component is no such root or is not smoothed. */
	static bool FindSmoothedProxyRootTransform(const USceneComponent& Component, const USkeletalMeshComponent& Mesh, FTransform& OutTransform)
	{
		const ACharacter* Character = Cast<ACharacter>(Component.GetOwner());
		const UCharacterMovementComponent* Movement = Character ? Character->GetCharacterMovement() : nullptr;
		if (Movement == nullptr || Character->GetLocalRole() != ROLE_SimulatedProxy || Character->GetRootComponent() != &Component
			|| Movement->UpdatedComponent != &Component || !Movement->HasPredictionData_Client())
		{
			return false;
		}
		/** The movement component plays its offsets out on the mesh alone, and not on one that simulates physics. */
		if (Character->GetMesh() != &Mesh || Mesh.IsSimulatingPhysics())
		{
			return false;
		}
		const ENetworkSmoothingMode SmoothingMode = Movement->NetworkSmoothingMode;
		if (SmoothingMode != ENetworkSmoothingMode::Linear && SmoothingMode != ENetworkSmoothingMode::Exponential)
		{
			return false;
		}
		const FNetworkPredictionData_Client_Character* ClientData = Movement->GetPredictionData_Client_Character();
		OutTransform = Component.GetComponentTransform();
		OutTransform.AddToTranslation(ClientData->MeshTranslationOffset);
		/** Linear smoothing turns the capsule itself; exponential smoothing snaps it and keeps the rest of the turn as an offset on the mesh. */
		if (SmoothingMode == ENetworkSmoothingMode::Exponential)
		{
			OutTransform.SetRotation((OutTransform.GetRotation() * ClientData->MeshRotationOffset).GetNormalized());
		}
		return true;
	}
}

FTransformComponentBridge::~FTransformComponentBridge()
{
	UnBind();
}

void FTransformComponentBridge::Initialize(TNotNull<UObject*> InObject, TNotNull<verse::entity*> InEntity)
{
#if WITH_EDITOR
	CancelSceneUndoRestoration();
#endif
	FActorEntityBridge::Initialize(InObject, InEntity);

	SceneComponent = Cast<USceneComponent>(InObject);

	if (!SceneComponent.IsValid())
	{
		if (AActor* Actor = Cast<AActor>(InObject))
		{
			SceneComponent = Actor->GetRootComponent();
		}
	}

	TransformComponent = InEntity->GetOrCreateComponentByType<verse::transform_component>();
}

bool FTransformComponentBridge::IsBoundTo(const verse::transform_component& Transform, const USceneComponent& Component, const UActorEntityComponent& ExpectedOwner, uint64 Binding) const
{
	return !bBinding && !bUnbinding && IsCurrentBinding(Binding)
		&& TransformComponent.Get() == &Transform && SceneComponent.Get() == &Component && TransformBridgeOwner.Get() == &ExpectedOwner;
}

bool FTransformComponentBridge::IsCurrentBinding(uint64 Binding) const
{
	return bBound && TransformBridgeBinding == Binding
		&& TransformComponent.IsValid() && SceneComponent.IsValid() && TransformBridgeOwner.IsValid();
}

void FTransformComponentBridge::Bind()
{
#if WITH_EDITOR
	CancelSceneUndoRestoration();
#endif
	if (bBound || bBinding || bUnbinding)
	{
		return;
	}

	TGuardValue<bool> BindingGuard(bBinding, true);
	AActor* Actor = SceneComponent.IsValid() ? SceneComponent->GetOwner() : nullptr;
	UActorEntityComponent* InteropComponent = ActorEntityComponent.Get();
	UActorEntitySubsystem* Subsystem = InteropComponent ? UActorEntitySubsystem::Get(InteropComponent) : nullptr;
	if (ensure(TransformComponent.IsValid() && SceneComponent.IsValid() && InteropComponent && Subsystem))
	{
		TransformBridgeBinding = Subsystem->ClaimTransformBridge(*TransformComponent.Get(), *SceneComponent.Get(), *InteropComponent, SharedThis(this));
		if (!TransformBridgeBinding)
		{
			return;
		}
		PolicySubsystem = Subsystem;
		TransformBridgeOwner = InteropComponent;
		bBound = true;
		const uint64 Binding = TransformBridgeBinding;
		FActorEntityBridge::Bind();

		RefreshTransformOffset();
		if (!IsCurrentBinding(Binding))
		{
			return;
		}

		/** Bound whatever the role is now: a client's copy of a character can become a simulated proxy later, as when its player leaves it. Before the first mirror, which already follows smoothing in progress. */
		const ACharacter* Character = Cast<ACharacter>(Actor);
		if (Character != nullptr && !Character->HasAuthority() && !CVar_AllowEntityToActorOnClient && Character->GetRootComponent() == SceneComponent.Get() && Character->GetMesh() != nullptr)
		{
			/** Not with sub-entities: each stands for a component that stays with the capsule, and smoothing the root would carry them off those. */
			const FActorEntityInteropRules* InteropRules = Subsystem->FindInteropRulesForActor(Character);
			if (InteropRules == nullptr || InteropRules->SubEntitiesConsidered == EConsideredForActorEntityInterop::No)
			{
				SmoothedMeshComponent = Character->GetMesh();
				Character->GetMesh()->TransformUpdated.AddSP(this, &FTransformComponentBridge::OnSmoothedMeshTransformChanged);
			}
		}

		OnActorComponentTransformChanged(SceneComponent.Get());
		if (!IsCurrentBinding(Binding))
		{
			return;
		}

		SceneComponent->TransformUpdated.AddSP(this, &FTransformComponentBridge::OnActorComponentTransformChanged);

		// A ground origin is offset by the capsule's half height, which can change at runtime.
		if (UCapsuleComponent* CapsuleComponent = Cast<UCapsuleComponent>(SceneComponent.Get()))
		{
			CapsuleComponent->OnCapsuleSizeChanged.AddSP(this, &FTransformComponentBridge::OnCapsuleSizeChanged);
		}

		InteropComponent->OnDefaultTransformOriginChanged.AddSP(this, &FTransformComponentBridge::RefreshTransformOrigin);

		if (CVar_AllowEntityToActorOnClient || (Actor && Actor->HasAuthority()))
		{
			TWeakPtr<FTransformComponentBridge> LocalWeakThis(SharedThis(this));
			TExecuteFn UpdateTransformFn = [LocalWeakThis](float DT)
				{
					TSharedPtr<FTransformComponentBridge> LocalSharedThis = LocalWeakThis.Pin();
					if (LocalSharedThis.IsValid())
					{
						LocalSharedThis->OnEntityComponentTransformChanged();
					}
				};

			// Pushes the finalized entity transform onto the bound scene component right after the TransformComputation graph
			FUpdateDependencies Deps;
			Deps.SignaledBy.Add(TransformComponent->GetTransformChangedConnector());
			UpdateTransformConnector = UWorldExecutionSubsystem::GetPrePhysicsTransformUpdatedOrGlobal(SceneComponent->GetWorld()).RegisterFunction(TEXT("TransformBridgeComponent.UpdateTransformConnector"), MoveTemp(UpdateTransformFn), Deps);
			SyncedEntitySignalSerial = GetEntitySignalSerial();
		}
	}
}

bool FTransformComponentBridge::UnBindForDestruction(UActorEntitySubsystem& ExpectedSubsystem, const TWeakObjectPtr<verse::transform_component>& ExpectedTransform, const TWeakObjectPtr<UActorEntityComponent>& ExpectedOwner, const TWeakObjectPtr<USceneComponent>& ExpectedSceneComponent, uint64 Binding, bool bSuspendForUndo)
{
	// Weak lookups may already fail during GC. Match the old scope without accepting a newer world's local token.
	if (bBound && TransformBridgeBinding == Binding
		&& PolicySubsystem.HasSameIndexAndSerialNumber(TWeakObjectPtr<UActorEntitySubsystem>(&ExpectedSubsystem))
		&& TransformComponent.HasSameIndexAndSerialNumber(ExpectedTransform)
		&& TransformBridgeOwner.HasSameIndexAndSerialNumber(ExpectedOwner)
		&& SceneComponent.HasSameIndexAndSerialNumber(ExpectedSceneComponent))
	{
#if WITH_EDITOR
		if (bSuspendForUndo)
		{
			SuspendedTransformBridgeOwner = ExpectedOwner;
			SuspendedTransformBridgeBinding = Binding;
		}
#endif
		UnBindInternal();
		return true;
	}
	return false;
}

#if WITH_EDITOR
void FTransformComponentBridge::CancelSceneUndoRestoration()
{
	const uint64 Binding = SuspendedTransformBridgeBinding;
	SuspendedTransformBridgeBinding = 0;
	if (Binding)
	{
		if (UActorEntitySubsystem* Subsystem = PolicySubsystem.Get())
		{
			Subsystem->CancelTransformBridgeRestoration(SceneComponent, SuspendedTransformBridgeOwner, Binding);
		}
		SuspendedTransformBridgeOwner.Reset();
	}
}

void FTransformComponentBridge::RestoreAfterSceneUndo(UActorEntitySubsystem& ExpectedSubsystem, const TWeakObjectPtr<verse::transform_component>& ExpectedTransform, const TWeakObjectPtr<UActorEntityComponent>& ExpectedOwner, const TWeakObjectPtr<USceneComponent>& ExpectedSceneComponent, uint64 Binding)
{
	if (SuspendedTransformBridgeBinding == Binding
		&& PolicySubsystem.Get() == &ExpectedSubsystem
		&& TransformComponent.HasSameIndexAndSerialNumber(ExpectedTransform)
		&& SceneComponent.HasSameIndexAndSerialNumber(ExpectedSceneComponent)
		&& SuspendedTransformBridgeOwner.HasSameIndexAndSerialNumber(ExpectedOwner)
		&& ActorEntityComponent.HasSameIndexAndSerialNumber(ExpectedOwner))
	{
		CancelSceneUndoRestoration();
		if (!bBound && !bBinding && !bUnbinding && TransformComponent.IsValid() && SceneComponent.IsValid()
			&& ExpectedOwner.IsValid() && !ExpectedOwner->IsDestroyingTransformBridges()
			&& !ExpectedOwner->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed))
		{
			Bind();
		}
	}
}
#endif

void FTransformComponentBridge::UnBind()
{
#if WITH_EDITOR
	CancelSceneUndoRestoration();
#endif
	UnBindInternal();
}

void FTransformComponentBridge::UnBindInternal()
{
	if (!bBound || bUnbinding)
	{
		return;
	}
	TGuardValue<bool> Unbinding(bUnbinding, true);
	bBound = false;
	const uint64 Binding = TransformBridgeBinding;
	const TWeakObjectPtr<UActorEntityComponent> BindingOwner = TransformBridgeOwner;
	TransformBridgeBinding = 0;
	TransformBridgeOwner.Reset();
	FActorEntityBridge::UnBind();

	// A transaction can retain the garbage-marked scene for undo.
	if (USceneComponent* BoundSceneComponent = SceneComponent.GetEvenIfUnreachable())
	{
		BoundSceneComponent->TransformUpdated.RemoveAll(this);

		if (UCapsuleComponent* CapsuleComponent = Cast<UCapsuleComponent>(BoundSceneComponent))
		{
			CapsuleComponent->OnCapsuleSizeChanged.RemoveAll(this);
		}
	}

	if (USkeletalMeshComponent* MeshComponent = SmoothedMeshComponent.GetEvenIfUnreachable())
	{
		MeshComponent->TransformUpdated.RemoveAll(this);
	}
	SmoothedMeshComponent.Reset();
	bMirrorsSmoothedRoot = false;
	FWorldDelegates::OnWorldPreActorTick.Remove(ResizeMirrorHandle);
	ResizeMirrorHandle.Reset();

	if (UActorEntityComponent* OwnerComponent = BindingOwner.GetEvenIfUnreachable())
	{
		OwnerComponent->OnDefaultTransformOriginChanged.RemoveAll(this);
	}

	if (UExecutionSubsystem* ExecutionSubSystem = UExecutionSubsystem::Get())
	{
		ExecutionSubSystem->GetManager().Unregister(UpdateTransformConnector);
	}

	if (UActorEntitySubsystem* Subsystem = PolicySubsystem.Get())
	{
		Subsystem->ReleaseTransformBridge(TransformComponent, BindingOwner, Binding);
	}
}

void FTransformComponentBridge::OnEntityComponentTransformChanged()
{
	BRIDGE_GUARD(FName("Transform"))

	if (bBound && TransformComponent.IsValid() && SceneComponent.IsValid())
	{
		const uint64 Binding = TransformBridgeBinding;
		// Read before the push, so an entity write made by something reacting to the actor's move still counts as pending.
		SyncedEntitySignalSerial = GetEntitySignalSerial();

		FTransform NewTransform = TransformComponent->GetGlobalFTransformUntracked();
		// Healing an origin can run gameplay code that unbinds or replaces this binding.
		if (!IsCurrentBinding(Binding))
		{
			return;
		}
		NewTransform.AddToTranslation(-TransformOffset);
		if (!SceneComponent->GetComponentTransform().Equals(NewTransform, CVar_EqualityTolerance_EntityToActor))
		{
			// A jump farther than the component's own movement can carry it in a frame is applied as a teleport.
			AActor* Actor = SceneComponent->GetOwner();
			const UWorld* World = SceneComponent->GetWorld();
			const APawn* Pawn = Cast<APawn>(Actor);
			const UPawnMovementComponent* MovementComponent = Pawn ? Pawn->GetMovementComponent() : nullptr;
			const bool bCanTeleport = CVar_PreservePendingEntityWrites && World && MovementComponent
				&& MovementComponent->UpdatedComponent == SceneComponent.Get() && Pawn->GetRootComponent() == SceneComponent.Get();
			const double ExplainedDistance = bCanTeleport ? SceneComponent->GetComponentVelocity().Size() * World->GetDeltaSeconds() + SceneComponent->Bounds.SphereRadius : 0.0;
			if (bCanTeleport && FVector::Distance(SceneComponent->GetComponentLocation(), NewTransform.GetLocation()) > ExplainedDistance)
			{
				SceneComponent->SetWorldTransform(NewTransform, false, nullptr, ETeleportType::TeleportPhysics);
				Actor->TeleportSucceeded(false);

				// Turn a teleported pawn's view to its new rotation. ClientSetRotation must only be sent from the authority.
				AController* Controller = Pawn->GetController();
				if (Controller && Controller->GetLocalRole() == ROLE_Authority && Actor->GetRootComponent() == SceneComponent)
				{
					Controller->ClientSetRotation(NewTransform.Rotator());
				}
			}
			else
			{
				SceneComponent->SetWorldTransform(NewTransform);
			}
		}
	}
}

void FTransformComponentBridge::OnActorComponentTransformChanged(USceneComponent* InSceneComponent, EUpdateTransformFlags UpdateTransformFlags, ETeleportType Teleport)
{
	BRIDGE_GUARD(FName("Transform"))

	if (bBound && TransformComponent.IsValid() && SceneComponent.IsValid())
	{
		const uint64 Binding = TransformBridgeBinding;
		const FTransform CurrentTransform = TransformComponent->GetGlobalFTransformUntracked();
		// The private mirror write belongs only to the binding that survived this heal.
		if (!IsCurrentBinding(Binding))
		{
			return;
		}
		FTransform NewTransform = SceneComponent->GetComponentTransform();
		bMirrorsSmoothedRoot = FindSmoothedRootTransform(NewTransform);
		NewTransform.AddToTranslation(TransformOffset);
		if (!CurrentTransform.Equals(NewTransform, CVar_EqualityTolerance_ActorToEntity))
		{
			// The entity write wins, and the push it signaled applies it to the actor.
			if (CVar_PreservePendingEntityWrites && HasPendingEntityWrite())
			{
				return;
			}

			TransformComponent->SetGlobalFTransformUntracked(NewTransform, CurrentTransform);
		}

		if (IsCurrentBinding(Binding) && UpdateTransformConnector.IsConnected())
		{
			SyncedEntitySignalSerial = GetEntitySignalSerial();
		}
	}
}

void FTransformComponentBridge::OnCapsuleSizeChanged(UCapsuleComponent& CapsuleComponent)
{
	RefreshTransformOrigin();
	/** A crouching proxy's movement component edits its mesh offset right after the resize, creating its prediction data if it had none, and neither the capsule nor the mesh moves to tell of it: one more mirror is owed. */
	const AActor* CapsuleOwner = CapsuleComponent.GetOwner();
	if (!ResizeMirrorHandle.IsValid() && SmoothedMeshComponent.IsValid() && CapsuleOwner != nullptr && CapsuleOwner->GetLocalRole() == ROLE_SimulatedProxy && IsCurrentBinding(TransformBridgeBinding))
	{
		ResizeMirrorHandle = FWorldDelegates::OnWorldPreActorTick.AddSP(this, &FTransformComponentBridge::OnWorldPreActorTickAfterResize);
	}
}

void FTransformComponentBridge::OnWorldPreActorTickAfterResize(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	const USceneComponent* RootComponent = SceneComponent.Get();
	if (RootComponent == nullptr || RootComponent->GetWorld() == World)
	{
		FWorldDelegates::OnWorldPreActorTick.Remove(ResizeMirrorHandle);
		ResizeMirrorHandle.Reset();
		MirrorSmoothedRoot();
	}
}

bool FTransformComponentBridge::FindSmoothedRootTransform(FTransform& OutTransform) const
{
	const USceneComponent* RootComponent = SceneComponent.Get();
	const USkeletalMeshComponent* MeshComponent = SmoothedMeshComponent.Get();
	/** Not where the entity also drives the actor: the push would move the capsule onto the smoothed pose. */
	if (!CVar_FollowSmoothedProxyRoot || RootComponent == nullptr || MeshComponent == nullptr || UpdateTransformConnector.IsConnected())
	{
		return false;
	}
	return UE::ActorEntity::Private::FindSmoothedProxyRootTransform(*RootComponent, *MeshComponent, OutTransform);
}

void FTransformComponentBridge::OnSmoothedMeshTransformChanged(USceneComponent* MeshComponent, EUpdateTransformFlags UpdateTransformFlags, ETeleportType Teleport)
{
	/** Any mesh move that is not smoothing comes with a move of the root, which mirrors by itself. */
	MirrorSmoothedRoot();
}

void FTransformComponentBridge::MirrorSmoothedRoot()
{
	FTransform SmoothedTransform;
	if (bMirrorsSmoothedRoot || FindSmoothedRootTransform(SmoothedTransform))
	{
		OnActorComponentTransformChanged(SceneComponent.Get());
	}
}

void FTransformComponentBridge::RefreshTransformOrigin()
{
	const uint64 Binding = TransformBridgeBinding;
	if (!IsCurrentBinding(Binding))
	{
		return;
	}

	const bool bOffsetChanged = RefreshTransformOffset();
	if (bOffsetChanged && IsCurrentBinding(Binding))
	{
		// Neither a capsule resize nor a replicated origin change moves the scene component, so push the new offset now.
		OnActorComponentTransformChanged(SceneComponent.Get());
	}
}

bool FTransformComponentBridge::RefreshTransformOffset()
{
	const uint64 Binding = TransformBridgeBinding;
	if (!IsCurrentBinding(Binding))
	{
		return false;
	}
	USceneComponent* LocalSceneComponent = SceneComponent.Get();
	AActor* Actor = LocalSceneComponent->GetOwner();
	if (!IsValid(Actor))
	{
		return false;
	}

	const Etransform_bridge_origin Origin = FindTransformOrigin(*Actor, *LocalSceneComponent);
	if (!IsCurrentBinding(Binding) || !IsValid(Actor))
	{
		return false;
	}
	FVector NewOffset = FVector::ZeroVector;
	if (Origin == Etransform_bridge_origin::Ground)
	{
		// Read the capsule rather than AActor::GetSimpleCollisionHalfHeight(), which needs the actor's
		// components to be registered and returns 0 while the interop is set up during pre-spawn.
		double HalfHeight = 0.0;
		if (const UCapsuleComponent* CapsuleComponent = Cast<UCapsuleComponent>(LocalSceneComponent))
		{
			HalfHeight = CapsuleComponent->GetScaledCapsuleHalfHeight();
		}
		else
		{
			HalfHeight = Actor->GetSimpleCollisionHalfHeight();
		}
		NewOffset = FVector(0.0, 0.0, -HalfHeight);
	}

	// GetTransformOrigin may run Verse code; an old invocation must not overwrite a replacement binding's offset.
	if (IsCurrentBinding(Binding) && TransformOffset != NewOffset)
	{
		TransformOffset = NewOffset;
		return true;
	}
	return false;
}

bool FTransformComponentBridge::HasPendingEntityWrite() const
{
	return UpdateTransformConnector.IsConnected() && GetEntitySignalSerial() != SyncedEntitySignalSerial;
}

uint64 FTransformComponentBridge::GetEntitySignalSerial() const
{
	return FExecutionManager::Get().GetSignalSerial(TransformComponent->GetTransformChangedConnector());
}

Etransform_bridge_origin FTransformComponentBridge::FindTransformOrigin(const AActor& Actor, const USceneComponent& BoundSceneComponent) const
{
	const uint64 Binding = TransformBridgeBinding;
	verse::transform_component* LocalTransformComponent = TransformComponent.Get();
	if (verse::entity* OwnerEntity = LocalTransformComponent ? LocalTransformComponent->GetEntity() : nullptr)
	{
		// Prefabs can supply a default origin without overriding an explicit component choice.
		if (OwnerEntity->GetClass()->ImplementsInterface(verse::transform_bridge_offset_interface::StaticClass()))
		{
			TIfNoRuntimeError<TOptional<Etransform_bridge_origin>> EntityOrigin = TInterfaceInstance<verse::transform_bridge_offset_interface>(OwnerEntity)->GetTransformOrigin(verse::FExecutionContext::GetActiveContext());
			if (!IsCurrentBinding(Binding) || !IsValid(&Actor))
			{
				return Etransform_bridge_origin::Center;
			}
			if (EntityOrigin.IsSet())
			{
				TOptional<Etransform_bridge_origin> Origin = EntityOrigin.GetValue();
				if (Origin.IsSet())
				{
					return *Origin;
				}
			}
		}
	}

	UActorEntityComponent* InteropComponent = TransformBridgeOwner.Get();
	const bool bMatchesRootActorComponent = CVar_ReplicateDefaultTransformOrigin
		&& InteropComponent != nullptr
		&& InteropComponent->GetOwner() == &Actor
		&& Actor.GetRootComponent() == &BoundSceneComponent;

	if (bMatchesRootActorComponent && !Actor.HasAuthority())
	{
		if (const TOptional<Etransform_bridge_origin> ReplicatedOrigin = InteropComponent->GetReplicatedDefaultTransformOrigin())
		{
			return *ReplicatedOrigin;
		}
	}

	Etransform_bridge_origin DefaultOrigin = Etransform_bridge_origin::Center;
	if (const UActorEntitySubsystem* ActorEntitySubsystem = UActorEntitySubsystem::Get(&Actor))
	{
		DefaultOrigin = ActorEntitySubsystem->GetDefaultTransformOrigin(&Actor);
	}

	if (bMatchesRootActorComponent && Actor.HasAuthority() && IsCurrentBinding(Binding))
	{
		InteropComponent->SetReplicatedDefaultTransformOrigin(DefaultOrigin);
	}

	return DefaultOrigin;
}
