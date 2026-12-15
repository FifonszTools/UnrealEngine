// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseActorContentScopes.h"

#include "Containers/Map.h"
#include "CoreGlobals.h"
#include "Templates/UniquePtr.h"
#include "UObject/Object.h"
#include "UObject/ObjectKey.h"
#include "VerseRenewableContentScope.h"
#include "VerseVM/VVMContentScope.h"
#include "Components/ActorComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"

namespace Verse::ActorContentScopes
{
namespace
{
	/** The scopes of one world: one per owner (actor), plus the world's own. */
	class FWorldScopes
	{
	public:
		explicit FWorldScopes(UWorld* InWorld)
			: World(InWorld)
		{
			// Destroy and streaming out are the ways an actor leaves a live world; the world's own end is OnWorldCleanup.
			ActorDestroyedHandle = InWorld->AddOnActorDestroyedHandler(FOnActorDestroyed::FDelegate::CreateRaw(this, &FWorldScopes::HandleActorGone));
			ActorRemovedHandle = InWorld->AddOnActorRemovedFromWorldHandler(FOnActorRemovedFromWorld::FDelegate::CreateRaw(this, &FWorldScopes::HandleActorGone));
		}

		~FWorldScopes()
		{
			if (UWorld* LiveWorld = World.Get())
			{
				LiveWorld->RemoveOnActorDestroyedHandler(ActorDestroyedHandle);
				LiveWorld->RemoveOnActorRemovedFromWorldHandler(ActorRemovedHandle);
			}
			TerminateAll();
		}

		/** Heap-allocated entries, so the TSharedRef a lookup returns stays put when the map rehashes. */
		const TSharedRef<verse::FContentScope>& GetScopeForOwner(UObject* Owner)
		{
			TUniquePtr<FRenewableContentScope>& Entry = OwnerScopes.FindOrAdd(TObjectKey<UObject>(Owner));
			if (!Entry)
			{
				Entry = MakeUnique<FRenewableContentScope>();
			}
			return Entry->Get(Owner);
		}

		const TSharedRef<verse::FContentScope>& GetWorldScope()
		{
			return WorldScope.Get(World.Get());
		}

		void TerminateAll()
		{
			TMap<TObjectKey<UObject>, TUniquePtr<FRenewableContentScope>> Scopes = MoveTemp(OwnerScopes);
			OwnerScopes.Empty();
			for (TPair<TObjectKey<UObject>, TUniquePtr<FRenewableContentScope>>& Pair : Scopes)
			{
				if (Pair.Value)
				{
					Pair.Value->Terminate();
				}
			}
			WorldScope.Terminate();
		}

	private:
		void HandleActorGone(AActor* Actor)
		{
			TUniquePtr<FRenewableContentScope> Entry;
			if (OwnerScopes.RemoveAndCopyValue(TObjectKey<UObject>(Actor), Entry) && Entry)
			{
				Entry->Terminate();
			}
		}

		TWeakObjectPtr<UWorld> World;
		TMap<TObjectKey<UObject>, TUniquePtr<FRenewableContentScope>> OwnerScopes;
		FRenewableContentScope WorldScope;
		FDelegateHandle ActorDestroyedHandle;
		FDelegateHandle ActorRemovedHandle;
	};

	TMap<TObjectKey<UWorld>, TUniquePtr<FWorldScopes>> GWorlds;
	FDelegateHandle GCleanupHandle;

	FWorldScopes* FindOrAddWorld(UWorld* World)
	{
		if (World == nullptr || !IsInGameThread())
		{
			return nullptr;
		}
		const TObjectKey<UWorld> Key(World);
		if (TUniquePtr<FWorldScopes>* Existing = GWorlds.Find(Key))
		{
			return Existing->Get();
		}
		// A world past OnWorldCleanup would never be cleaned up again; Verse that still reaches it gets the process scope.
		if (World->bIsTearingDown && !World->IsInitialized())
		{
			return nullptr;
		}
		TUniquePtr<FWorldScopes>& Entry = GWorlds.Add(Key, MakeUnique<FWorldScopes>(World));
		return Entry.Get();
	}
}

void Startup()
{
	GCleanupHandle = FWorldDelegates::OnWorldCleanup.AddLambda([](UWorld* World, bool, bool)
	{
		// The world is going away: end every task still running on behalf of its actors, then the world's own scope.
		TUniquePtr<FWorldScopes> Entry;
		if (GWorlds.RemoveAndCopyValue(TObjectKey<UWorld>(World), Entry) && Entry)
		{
			Entry.Reset();
		}
	});
}

void Shutdown()
{
	FWorldDelegates::OnWorldCleanup.Remove(GCleanupHandle);
	GWorlds.Empty();
}

UObject* ResolveScopeOwner(UObject* Object)
{
	if (Object == nullptr || Object->IsA<AActor>())
	{
		return Object;
	}
	if (UActorComponent* Component = Cast<UActorComponent>(Object))
	{
		if (AActor* Owner = Component->GetOwner())
		{
			return Owner;
		}
	}
	if (AActor* OuterActor = Object->GetTypedOuter<AActor>())
	{
		return OuterActor;
	}
	return Object;
}

const TSharedRef<verse::FContentScope>* FindScopeForObject(UObject* Object)
{
	if (Object == nullptr || Object->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
	{
		return nullptr;
	}
	if (FWorldScopes* Scopes = FindOrAddWorld(Object->GetWorld()))
	{
		return &Scopes->GetScopeForOwner(ResolveScopeOwner(Object));
	}
	return nullptr;
}

const TSharedRef<verse::FContentScope>* FindWorldScope(UWorld* World)
{
	if (FWorldScopes* Scopes = FindOrAddWorld(World))
	{
		return &Scopes->GetWorldScope();
	}
	return nullptr;
}
}
