// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PlayCheckPlacement.h"

#include "PlayCheckDriveManager.h"
#include "PlayCheckModule.h"
#include "PlayCheckPlayers.h"
#include "CollisionQueryParams.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "EngineDefines.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/GameNetworkManager.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(PlayCheckPlacement)

namespace UE::PlayCheck::PlacementPrivate
{
	// How close the owning client's copy must be to the server's for the client to have taken the position: a correction
	// lands on it exactly, but the client's own simulation since can leave it a few units off.
	constexpr double ClientAgreementDistance = 10.0;

	// The pawn has stopped once it moves slower than this, in units a second, and a frame moves it less than the distance.
	constexpr double SettledSpeed = 1.0;
	constexpr double SettledStepDistance = 1.0;

	// The most blocking actors a refusal names.
	constexpr int32 MaxNamedBlockers = 5;

	struct FPlacement
	{
		int32 PlayerNumber = INDEX_NONE;
		TWeakObjectPtr<UWorld> PlayerWorld;
		TWeakObjectPtr<UWorld> AuthorityWorld;
		TWeakObjectPtr<APawn> AuthorityPawn;
		// The owning client's own copy; the authority's pawn itself for a listen host or a standalone player.
		TWeakObjectPtr<APawn> ClientPawn;
		TWeakObjectPtr<APlayerController> ClientController;
		FPlayCheckPlacedPlayer Placed;
		// Where the pawn stood before the teleport, and right after it.
		FVector StartLocation = FVector::ZeroVector;
		FVector PlacedLocation = FVector::ZeroVector;
		FVector LastLocation = FVector::ZeroVector;
		// Distances across the ground are measured in the plane this direction is normal to.
		FVector GravityDirection = FVector::DownVector;
		int32 MaxFrames = 0;
		TFunction<void(const FPlayCheckPlacedPlayer&, const FString&)> OnDone;
	};

	FString DescribeLocation(const FVector& Location)
	{
		return FString::Printf(TEXT("(%.0f, %.0f, %.0f)"), Location.X, Location.Y, Location.Z);
	}

	// The players a PlacePlayer is still waiting on, so a second call cannot report the first one's landing as its own.
	TSet<int32>& GetPlayersBeingPlaced()
	{
		static TSet<int32> PlayersBeingPlaced;
		return PlayersBeingPlaced;
	}

	// The component the pawn moves and collides with: its movement component's updated primitive, else its root if that is a
	// primitive, else its first component that collides.
	const UPrimitiveComponent* FindMovedPrimitive(const APawn& Pawn)
	{
		if (const UPrimitiveComponent* const Updated = Pawn.GetMovementComponent() != nullptr ? Cast<UPrimitiveComponent>(Pawn.GetMovementComponent()->UpdatedComponent) : nullptr)
		{
			return Updated;
		}
		if (const UPrimitiveComponent* const Root = Cast<UPrimitiveComponent>(Pawn.GetRootComponent()))
		{
			return Root;
		}
		TInlineComponentArray<UPrimitiveComponent*> Primitives(&Pawn);
		UPrimitiveComponent* const* const Colliding = Primitives.FindByPredicate([](const UPrimitiveComponent* const Primitive) { return Primitive->IsQueryCollisionEnabled(); });
		return Colliding != nullptr ? *Colliding : nullptr;
	}

	// The actors the pawn's moved collision would block on with its root at Location, tested as the engine's own fit test
	// does (UWorld::EncroachingBlockingGeometry): the moved component where it would be, its shape shrunk by
	// p.EncroachEpsilon so a floor it only touches does not count, and none of its own child actors.
	TArray<FString> FindBlockers(const APawn& Pawn, const FVector& Location, const FRotator& Rotation)
	{
		const UPrimitiveComponent* const Moved = FindMovedPrimitive(Pawn);
		const USceneComponent* const Root = Pawn.GetRootComponent();
		check(Root);
		if (Moved == nullptr || !Moved->IsQueryCollisionEnabled())
		{
			return {};
		}
		UWorld* const World = Pawn.GetWorld();
		check(World);
		// The moved component keeps its offset from the root.
		const FTransform MovedAtTarget = Moved->GetComponentTransform().GetRelativeTransform(Root->GetComponentTransform()) * FTransform(Rotation, Location);
		const IConsoleVariable* const EncroachEpsilon = IConsoleManager::Get().FindConsoleVariable(TEXT("p.EncroachEpsilon"));
		const float Shrink = EncroachEpsilon != nullptr ? EncroachEpsilon->GetFloat() : 0.0f;
		FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(PlayCheckPlacePlayer), false, &Pawn);
		TArray<AActor*> ChildActors;
		Pawn.GetAllChildActors(ChildActors);
		QueryParams.AddIgnoredActors(ChildActors);
		FCollisionResponseParams ResponseParams;
		Moved->InitSweepCollisionParams(QueryParams, ResponseParams);
		TArray<FOverlapResult> Overlaps;
		World->OverlapMultiByChannel(Overlaps, MovedAtTarget.GetLocation(), MovedAtTarget.GetRotation(), Moved->GetCollisionObjectType(),
			Moved->GetCollisionShape(-Shrink), QueryParams, ResponseParams);
		TArray<FString> Blockers;
		for (const FOverlapResult& Overlap : Overlaps)
		{
			if (Overlap.bBlockingHit && Overlap.GetActor() != nullptr)
			{
				Blockers.AddUnique(Overlap.GetActor()->GetName());
			}
		}
		return Blockers;
	}

	// Why the pawn does not fit with its root at Location, naming what blocks it.
	FString DescribeBlockers(const APawn& Pawn, const FVector& Location, const FRotator& Rotation)
	{
		TArray<FString> Blockers = FindBlockers(Pawn, Location, Rotation);
		if (Blockers.IsEmpty())
		{
			return TEXT("the engine found no spot near it where the pawn's collision fits");
		}
		const int32 Unnamed = Blockers.Num() - MaxNamedBlockers;
		if (Unnamed > 0)
		{
			Blockers.SetNum(MaxNamedBlockers);
		}
		return FString::Printf(TEXT("the pawn's collision overlaps %s there and no spot near it fits%s"), *FString::Join(Blockers, TEXT(", ")),
			Unnamed > 0 ? *FString::Printf(TEXT(" (and %d more)"), Unnamed) : TEXT(""));
	}

	// Why the server would take a network client's old position back after a teleport: a setting that trusts the client's
	// reported position, read where the engine reads it. Empty when it would keep the server's.
	FString FindClientTrust(const ACharacter& AuthorityCharacter, const ACharacter& ClientCharacter)
	{
		const UCharacterMovementComponent* const AuthorityMovement = AuthorityCharacter.GetCharacterMovement();
		const UCharacterMovementComponent* const ClientMovement = ClientCharacter.GetCharacterMovement();
		check(AuthorityMovement);
		check(ClientMovement);
		if (AuthorityMovement->bServerAcceptClientAuthoritativePosition)
		{
			return TEXT("its character movement has bServerAcceptClientAuthoritativePosition on, so the server takes the client's position over its own");
		}
		if (AuthorityMovement->bIgnoreClientMovementErrorChecksAndCorrection)
		{
			return TEXT("its character movement has bIgnoreClientMovementErrorChecksAndCorrection on, so the server never corrects the client to the new position");
		}
		if (GetDefault<AGameNetworkManager>()->ClientAuthorativePosition)
		{
			return TEXT("the game network manager has ClientAuthorativePosition on, so the server takes the client's position over its own");
		}
		if (ClientMovement->bClientIgnoreMovementCorrections)
		{
			return TEXT("the client's character movement has bClientIgnoreMovementCorrections on, so the client never takes the server's position");
		}
		return FString();
	}

	// The server world in this process that holds Player's pawn, with the pawn: the player's own world for a listen host
	// or a standalone player. Null, with the reason, when no server here holds it, or more than one does.
	APawn* FindAuthorityPawn(const FPlayCheckPlayer& Player, UWorld& PlayerWorld, APawn& OwnPawn, UWorld*& OutAuthorityWorld, FString& OutError)
	{
		OutAuthorityWorld = nullptr;
		if (PlayerWorld.GetNetMode() != NM_Client)
		{
			OutAuthorityWorld = &PlayerWorld;
			return &OwnPawn;
		}
		TArray<TPair<UWorld*, APawn*>> Found;
		FString LastError;
		for (UWorld* const Candidate : ResolveAuthorityWorlds())
		{
			const ENetMode CandidateMode = Candidate->GetNetMode();
			if (CandidateMode != NM_DedicatedServer && CandidateMode != NM_ListenServer)
			{
				continue;
			}
			if (APawn* const ServerPawn = FindPlayerPawnInWorld(Player.Number, *Candidate, LastError))
			{
				Found.Emplace(Candidate, ServerPawn);
			}
		}
		if (Found.Num() == 1)
		{
			OutAuthorityWorld = Found[0].Key;
			return Found[0].Value;
		}
		OutError = Found.IsEmpty()
			? (LastError.IsEmpty()
				? FString::Printf(TEXT("player %d is a network client whose server is not in this process (a separate server process, or one outside the editor), so its position cannot be set from here"), Player.Number)
				: FString::Printf(TEXT("player %d's pawn is not on any server in this process: %s"), Player.Number, *LastError))
			: FString::Printf(TEXT("%d servers in this process hold a pawn for player %d, so which one owns it cannot be told"), Found.Num(), Player.Number);
		return nullptr;
	}

	void Finish(FPlacement& Placement, const FString& Error)
	{
		const TFunction<void(const FPlayCheckPlacedPlayer&, const FString&)> OnDone = MoveTemp(Placement.OnDone);
		GetPlayersBeingPlaced().Remove(Placement.PlayerNumber);
		if (Error.IsEmpty())
		{
			UE_LOGF(LogPlayCheck, Log, "PlacePlayer: player %d landed at %ls after %d frame(s) (fit moved it %.1f, it moved %.1f more, the client is %.1f off), %ls",
				Placement.PlayerNumber, *DescribeLocation(Placement.Placed.LandedLocation), Placement.Placed.FramesWaited, Placement.Placed.FitDistance,
				Placement.Placed.FallDistance, FVector::Distance(Placement.Placed.ClientLocation, Placement.Placed.LandedLocation),
				Placement.Placed.MovementMode.IsEmpty() ? TEXT("no character movement") : *Placement.Placed.MovementMode);
			OnDone(Placement.Placed, FString());
		}
		else
		{
			UE_LOGF(LogPlayCheck, Warning, "PlacePlayer: failed for player %d -- %ls", Placement.PlayerNumber, *Error);
			OnDone(FPlayCheckPlacedPlayer(), Error);
		}
	}

	// Why a character that has not landed is where it is, for a timeout.
	FString DescribeNotLanded(const UCharacterMovementComponent& Movement)
	{
		switch (Movement.MovementMode)
		{
		case MOVE_Falling:
			return TEXT("still falling, so nothing walkable may be under the spot");
		case MOVE_Swimming:
			return TEXT("swimming, in water at the spot");
		case MOVE_None:
			return TEXT("not moving at all (movement mode None: killed, or disabled by the game?)");
		default:
			return FString::Printf(TEXT("%s, not standing on a walkable floor"), *Movement.GetMovementName());
		}
	}

	// Once per frame of the player's world after the teleport: done once the pawn stands still on a walkable floor and the
	// owning client's copy is where the server's is, while the player still controls it. The facing is reported, not waited
	// for: a game can turn its character itself.
	void CheckPlacement(const TSharedRef<FPlacement>& Placement, const int32 FramesWaited)
	{
		APawn* const AuthorityPawn = Placement->AuthorityPawn.Get();
		const APawn* const ClientPawn = Placement->ClientPawn.Get();
		const APlayerController* const ClientController = Placement->ClientController.Get();
		UWorld* const PlayerWorld = Placement->PlayerWorld.Get();
		const UWorld* const AuthorityWorld = Placement->AuthorityWorld.Get();
		if (AuthorityPawn == nullptr || ClientPawn == nullptr || ClientController == nullptr || PlayerWorld == nullptr || AuthorityWorld == nullptr)
		{
			Finish(*Placement, FString::Printf(TEXT("player %d's pawn, or its world, was gone %d frame(s) after it was placed (a respawn, or play ended)"),
				Placement->PlayerNumber, FramesWaited));
			return;
		}
		if (ClientController->GetPawn() != ClientPawn || AuthorityPawn->GetController() == nullptr)
		{
			Finish(*Placement, FString::Printf(TEXT("player %d no longer controls the pawn it placed %d frame(s) earlier (a respawn, or it entered something)"),
				Placement->PlayerNumber, FramesWaited));
			return;
		}
		const FVector Location = AuthorityPawn->GetActorLocation();
		const double Step = FVector::Distance(Location, Placement->LastLocation);
		Placement->LastLocation = Location;
		bool bLanded = true;
		FString MovementMode;
		FString NotLanded;
		if (const ACharacter* const Character = Cast<ACharacter>(AuthorityPawn))
		{
			const UCharacterMovementComponent* const Movement = Character->GetCharacterMovement();
			check(Movement);
			MovementMode = Movement->GetMovementName();
			// A navmesh walker keeps no floor of its own.
			bLanded = Movement->IsMovingOnGround() && (Movement->MovementMode == MOVE_NavWalking || Movement->CurrentFloor.IsWalkableFloor());
			NotLanded = bLanded ? FString() : DescribeNotLanded(*Movement);
		}
		const double ClientGap = FVector::Distance(ClientPawn->GetActorLocation(), Location);
		const bool bClientAgrees = ClientPawn == AuthorityPawn || ClientGap <= ClientAgreementDistance;
		const bool bStopped = ClientPawn->GetVelocity().Size() < SettledSpeed && AuthorityPawn->GetVelocity().Size() < SettledSpeed && Step < SettledStepDistance;
		// A pawn whose own movement puts it back where it stood is not placed, wherever the teleport left it. Compared across the
		// ground only, so a fall from a spot placed high above the floor is not taken for it.
		const bool bWentBack = FVector::VectorPlaneProject(Location - Placement->StartLocation, Placement->GravityDirection).Size()
			< FVector::VectorPlaneProject(Location - Placement->PlacedLocation, Placement->GravityDirection).Size();
		if (FramesWaited > 0 && bLanded && bClientAgrees && bStopped && !bWentBack)
		{
			FPlayCheckPlacedPlayer& Placed = Placement->Placed;
			Placed.LandedLocation = Location;
			Placed.FallDistance = FVector::Distance(Placement->PlacedLocation, Location);
			Placed.ClientLocation = ClientPawn->GetActorLocation();
			Placed.PawnRotation = ClientPawn->GetActorRotation();
			Placed.ControlRotation = ClientController->GetControlRotation();
			Placed.MovementMode = MovementMode;
			const UPrimitiveComponent* const Moved = FindMovedPrimitive(*AuthorityPawn);
			Placed.bCollisionEnabled = AuthorityPawn->GetActorEnableCollision() && Moved != nullptr && Moved->IsCollisionEnabled();
			Placed.FramesWaited = FramesWaited;
			Finish(*Placement, FString());
			return;
		}
		if (FramesWaited >= Placement->MaxFrames || (FramesWaited > 0 && bWentBack && bStopped))
		{
			// The pawn is left where it is: it stands on the authority, and the caller decides what to do from there.
			const FString Paused = AuthorityWorld->IsPaused() ? TEXT(" (its server's world is paused, so no move of the client's is run)") : TEXT("");
			const FString Error = bWentBack
				? FString::Printf(TEXT("player %d's pawn went back toward %s, where it stood, after it was placed at %s: its own movement keeps its position, so PlacePlayer cannot move it"),
					Placement->PlayerNumber, *DescribeLocation(Placement->StartLocation), *DescribeLocation(Placement->PlacedLocation))
				: !bLanded
				? FString::Printf(TEXT("player %d's pawn had not landed %d frame(s) after it was placed at %s: it is %s, at %s%s"),
					Placement->PlayerNumber, FramesWaited, *DescribeLocation(Placement->PlacedLocation), *NotLanded, *DescribeLocation(Location), *Paused)
				: !bClientAgrees
				? FString::Printf(TEXT("player %d's owning client still had its pawn at %s, %.0f units from the server's %s, %d frame(s) after it was placed%s"),
					Placement->PlayerNumber, *DescribeLocation(ClientPawn->GetActorLocation()), ClientGap, *DescribeLocation(Location), FramesWaited, *Paused)
				: FString::Printf(TEXT("player %d's pawn was still moving (%.0f units a second) %d frame(s) after it was placed, now at %s"),
					Placement->PlayerNumber, ClientPawn->GetVelocity().Size(), FramesWaited, *DescribeLocation(Location));
			Finish(*Placement, Error);
			return;
		}
		FPlayCheckModule::GetDriveManager().WaitFrames(*PlayerWorld, 1, [Placement, FramesWaited](const int64, double, const FString& WaitError)
		{
			if (!WaitError.IsEmpty())
			{
				Finish(*Placement, FString::Printf(TEXT("player %d: %s"), Placement->PlayerNumber, *WaitError));
				return;
			}
			CheckPlacement(Placement, FramesWaited + 1);
		});
	}
}

namespace UE::PlayCheck
{
	void PlacePlayer(const FPlayCheckPlayer& Player, const FVector& Location, const TOptional<FRotator>& Rotation, const int32 MaxFrames,
		TFunction<void(const FPlayCheckPlacedPlayer& Placed, const FString& Error)> OnDone)
	{
		using namespace PlacementPrivate;
		check(IsInGameThread());
		const auto Refuse = [&OnDone, &Player](const FString& Error)
		{
			UE_LOGF(LogPlayCheck, Warning, "PlacePlayer: refused for player %d -- %ls", Player.Number, *Error);
			OnDone(FPlayCheckPlacedPlayer(), Error);
		};
		if (Location.ContainsNaN() || Location.GetAbsMax() > UE_LARGE_WORLD_MAX)
		{
			Refuse(FString::Printf(TEXT("Location must be finite and inside the world, got %s"), *Location.ToString()));
			return;
		}
		if (Rotation.IsSet() && Rotation->ContainsNaN())
		{
			Refuse(FString::Printf(TEXT("Rotation must be finite, got %s"), *Rotation->ToString()));
			return;
		}
		if (MaxFrames < 1 || MaxFrames > MaxPlacementFrames)
		{
			Refuse(FString::Printf(TEXT("MaxFrames must be in 1..%d, got %d"), MaxPlacementFrames, MaxFrames));
			return;
		}
		if (Player.Role == EPlayCheckPlayerRole::DedicatedServer)
		{
			Refuse(FString::Printf(TEXT("player %d is the dedicated server, which has no pawn of its own: name a client"), Player.Number));
			return;
		}
		if (GetPlayersBeingPlaced().Contains(Player.Number))
		{
			Refuse(FString::Printf(TEXT("player %d is still being placed by an earlier PlacePlayer -- wait for it first"), Player.Number));
			return;
		}
		UWorld* const PlayerWorld = Player.World.Get();
		APlayerController* const ClientController = Player.Controller.Get();
		APawn* const ClientPawn = ClientController != nullptr ? ClientController->GetPawn().Get() : nullptr;
		if (PlayerWorld == nullptr || ClientPawn == nullptr)
		{
			Refuse(FString::Printf(TEXT("player %d has no local controller possessing a pawn to place"), Player.Number));
			return;
		}
		// A network client's position is its server's to set: a move of the client's own copy is corrected back.
		UWorld* AuthorityWorld = nullptr;
		FString PawnError;
		APawn* const AuthorityPawn = FindAuthorityPawn(Player, *PlayerWorld, *ClientPawn, AuthorityWorld, PawnError);
		if (AuthorityPawn == nullptr)
		{
			Refuse(PawnError);
			return;
		}
		check(AuthorityWorld);
		TArray<FString> RunningDrives;
		for (const FPlayCheckActiveDriveInfo& Drive : FPlayCheckModule::GetDriveManager().GetActiveDrives())
		{
			if (Drive.Player.Number == Player.Number)
			{
				RunningDrives.Add(FString::FromInt(Drive.DriveId));
			}
		}
		if (!RunningDrives.IsEmpty())
		{
			Refuse(FString::Printf(TEXT("player %d has drives running (%s), which would carry on from the new spot -- WaitForDrive or ReleaseInputs first"),
				Player.Number, *FString::Join(RunningDrives, TEXT(", "))));
			return;
		}
		ACharacter* const AuthorityCharacter = Cast<ACharacter>(AuthorityPawn);
		ACharacter* const ClientCharacter = Cast<ACharacter>(ClientPawn);
		if (AuthorityPawn != ClientPawn)
		{
			// Only character movement corrects an owning client to its server's position.
			if (AuthorityCharacter == nullptr || ClientCharacter == nullptr)
			{
				Refuse(FString::Printf(TEXT("player %d's pawn %s has no character movement, so a position set on its server would not reach its owning client: PlacePlayer places a network client's character"),
					Player.Number, *AuthorityPawn->GetName()));
				return;
			}
			const FString ClientTrust = FindClientTrust(*AuthorityCharacter, *ClientCharacter);
			if (!ClientTrust.IsEmpty())
			{
				Refuse(FString::Printf(TEXT("player %d's pawn %s cannot be placed from the server: %s"), Player.Number, *AuthorityPawn->GetName(), *ClientTrust));
				return;
			}
		}

		// A character stands upright, so it takes only the yaw; its look follows the control rotation instead.
		const FRotator PawnRotation = !Rotation.IsSet() ? AuthorityPawn->GetActorRotation()
			: AuthorityCharacter != nullptr ? FRotator(0.0, Rotation->Yaw, 0.0) : Rotation.GetValue();
		const FVector StartLocation = AuthorityPawn->GetActorLocation();
		// TeleportTo tests the fit only for a primitive root; a pawn rooted in a plain scene component is tested here.
		if (Cast<UPrimitiveComponent>(AuthorityPawn->GetRootComponent()) == nullptr)
		{
			const TArray<FString> Blockers = FindBlockers(*AuthorityPawn, Location, PawnRotation);
			if (!Blockers.IsEmpty())
			{
				Refuse(FString::Printf(TEXT("player %d's pawn does not fit at %s: its collision overlaps %s there"), Player.Number, *DescribeLocation(Location),
					*FString::Join(Blockers, TEXT(", "))));
				return;
			}
		}
		// Not a test, and checked: the engine moves the pawn clear of what its collision would overlap, or refuses.
		if (!AuthorityPawn->TeleportTo(Location, PawnRotation, false, false))
		{
			Refuse(FString::Printf(TEXT("player %d's pawn does not fit at %s: %s"), Player.Number, *DescribeLocation(Location),
				*DescribeBlockers(*AuthorityPawn, Location, PawnRotation)));
			return;
		}
		if (AuthorityCharacter != nullptr)
		{
			UCharacterMovementComponent* const Movement = AuthorityCharacter->GetCharacterMovement();
			check(Movement);
			// The game's own mode for where it now stands (walking on land, swimming in water, falling with no floor), from rest.
			Movement->StopMovementImmediately();
			Movement->SetDefaultMovementMode();
		}
		if (Rotation.IsSet())
		{
			// The owning client steers its own control rotation and its character's facing, which no server correction
			// carries, so a network client is told to take it and its own copy is turned in this process.
			APlayerController* const AuthorityController = Cast<APlayerController>(AuthorityPawn->GetController());
			if (AuthorityController != nullptr && AuthorityController != ClientController)
			{
				AuthorityController->ClientSetRotation(Rotation.GetValue(), true);
				AuthorityController->SetControlRotation(Rotation.GetValue());
				ClientController->SetControlRotation(Rotation.GetValue());
				ClientPawn->SetActorRotation(PawnRotation, ETeleportType::TeleportPhysics);
			}
			else
			{
				ClientController->SetControlRotation(Rotation.GetValue());
			}
		}

		const TSharedRef<FPlacement> Placement = MakeShared<FPlacement>();
		Placement->PlayerNumber = Player.Number;
		Placement->PlayerWorld = PlayerWorld;
		Placement->AuthorityWorld = AuthorityWorld;
		Placement->AuthorityPawn = AuthorityPawn;
		Placement->ClientPawn = ClientPawn;
		Placement->ClientController = ClientController;
		Placement->StartLocation = StartLocation;
		Placement->PlacedLocation = AuthorityPawn->GetActorLocation();
		Placement->LastLocation = Placement->PlacedLocation;
		if (AuthorityCharacter != nullptr)
		{
			Placement->GravityDirection = AuthorityCharacter->GetCharacterMovement()->GetGravityDirection();
		}
		Placement->MaxFrames = MaxFrames;
		Placement->OnDone = MoveTemp(OnDone);
		FPlayCheckPlacedPlayer& Placed = Placement->Placed;
		Placed.Player = Player.Number;
		Placed.RequestedLocation = Location;
		Placed.FitDistance = FVector::Distance(Location, Placement->PlacedLocation);
		Placed.AuthorityWorld = AuthorityWorld->GetName();
		Placed.Pawn = AuthorityPawn->GetPathName();
		UE_LOGF(LogPlayCheck, Log, "PlacePlayer: player %d's pawn %ls moved from %ls to %ls in %ls (asked %ls), waiting up to %d frame(s) for it to land%ls",
			Player.Number, *AuthorityPawn->GetName(), *DescribeLocation(StartLocation), *DescribeLocation(Placement->PlacedLocation), *AuthorityWorld->GetName(),
			*DescribeLocation(Location), MaxFrames, AuthorityPawn != ClientPawn ? TEXT(" and its owning client to take the position") : TEXT(""));
		GetPlayersBeingPlaced().Add(Player.Number);
		CheckPlacement(Placement, 0);
	}
}
