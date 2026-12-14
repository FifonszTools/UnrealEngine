// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreGlobals.h"
#include "Delegates/Delegate.h"
#include "HAL/Platform.h"
#include "UObject/WeakObjectPtr.h"

class IPhysicsBodyInstanceOwner;
class UObject;
struct FBodyInstance;

/** How the Mass batch initializer left a body instance, see FMassPhysicsBodyInstanceOwnership::OnInitialized. */
enum class EMassPhysicsBodyInstanceInitializationResult : uint8
{
	/** The body has a physics actor. */
	Created,
	/** The request has no mesh, or a mesh without a body setup, to create the body from. */
	NoBodySetup,
	/** FBodyInstance::ValidateTransform rejected the body's transform. */
	InvalidTransform,
	/** The body got no physics actor, for example from a mesh without collision geometry. */
	NotCreated,
	/** Not processed: a null body, an owner whose liveness object is gone, or an initialized body its owner manages. Not reported. */
	Skipped,
};

inline const TCHAR* LexToString(const EMassPhysicsBodyInstanceInitializationResult Result)
{
	switch (Result)
	{
	case EMassPhysicsBodyInstanceInitializationResult::Created: return TEXT("Created");
	case EMassPhysicsBodyInstanceInitializationResult::NoBodySetup: return TEXT("NoBodySetup");
	case EMassPhysicsBodyInstanceInitializationResult::InvalidTransform: return TEXT("InvalidTransform");
	case EMassPhysicsBodyInstanceInitializationResult::NotCreated: return TEXT("NotCreated");
	case EMassPhysicsBodyInstanceInitializationResult::Skipped: return TEXT("Skipped");
	}
	return TEXT("Unknown");
}

/** Reports the result for one body instance. Game thread, outside the physics write lock. */
DECLARE_DELEGATE_TwoParams(FMassPhysicsBodyInstanceInitializedDelegate, FBodyInstance& /*BodyInstance*/, EMassPhysicsBodyInstanceInitializationResult /*Result*/);

/**
 * What a body instance Mass initializes belongs to. The owner implements nothing for Mass.
 * Owner and SourceObject are raw pointers bounded by LivenessObject: once that object is gone, the body is skipped.
 */
struct FMassPhysicsBodyInstanceOwnership
{
	/** Stamped on FBodyInstance::BodyInstanceOwner before the physics actor exists, so the creation-time materials and the body's world come from it. */
	IPhysicsBodyInstanceOwner* Owner = nullptr;

	/** Stamped on FBodyInstance::SourceObject: the shape filter's owner id, and the proxy owner without a primitive component. Null: Owner's source object when the request has no primitive component, else what the component or the request's owner gives. */
	UObject* SourceObject = nullptr;

	/** Bounds Owner and SourceObject. Left unset, they are trusted for the life of the request. */
	TWeakObjectPtr<UObject> LivenessObject;

	/** Hears the result for this body. Bind with CreateSP or CreateWeakLambda, so a destroyed owner is not called. */
	FMassPhysicsBodyInstanceInitializedDelegate OnInitialized;

	bool IsStale() const
	{
		// Off the game thread the plain IsValid can read false while GC marks; the thread-safe test only asks whether the object exists,
		// so a dying owner can read live there: the report checks it again on the game thread (NotifyBodyInstanceOwners).
		// -BH
		return !LivenessObject.IsExplicitlyNull() && !LivenessObject.IsValid(/*bEvenIfPendingKill*/ false, /*bThreadsafeTest*/ !IsInGameThread());
	}
};
