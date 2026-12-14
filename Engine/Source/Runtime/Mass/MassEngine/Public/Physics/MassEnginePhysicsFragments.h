// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/EngineTypes.h"
#include "Mass/EntityElementTypes.h"
#include "Mass/ExternalSubsystemTraits.h"
#include "Physics/MassPhysicsBodyInstanceOwnership.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/WeakInterfacePtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "MassEnginePhysicsFragments.generated.h"

class FChaosUserDefinedEntity;
class IPhysicsBodyInstanceOwner;
struct FBodyInstance;

namespace UE::Mass::Signals
{
	inline const FName CollisionSettingsChanged = FName(TEXT("CollisionSettingsChanged"));
} // UE::Mass::Signals

#define UE_API MASSENGINE_API

/**
 * Fragment holding data related to physics collision setup
 */
USTRUCT()
struct FMassPhysicsCollisionSettingsFragment : public FMassConstSharedFragment
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = Physics)
	TEnumAsByte<ECollisionEnabled::Type> CollisionType = ECollisionEnabled::NoCollision;

	UPROPERTY(VisibleAnywhere, Category = Physics)
	FCollisionResponseContainer CollisionResponse;

	// Primary gate for navigation contribution.
	// When false the entity is skipped by IsNavigationRelevant() even if its collision would otherwise affect navigation.
	UPROPERTY(VisibleAnywhere, Category = Navigation)
	bool bCanAffectNavigation = true;
};

/**
 * Fragment holding data related to a specific rigid body instance
 */
USTRUCT()
struct FMassPhysicsBodyInstanceFragment : public FMassFragment
{
	GENERATED_BODY()

	FMassPhysicsBodyInstanceFragment() = default;

	explicit FMassPhysicsBodyInstanceFragment(const TSharedRef<FBodyInstance>& BodyInstance)
		: BodyInstance(BodyInstance)
	{
	}

	/** Weak object pointer to the owning component. Validate before using BodyInstance and ChaosUserDefinedEntity,
	 * as those pointers may outlive the owner and become semantically stale. */
	UPROPERTY(VisibleAnywhere, Category = Physics)
	TWeakObjectPtr<UObject> BodyInstanceOwnerObject;

	/** Shared pointer to the BodyInstance created by the owning component. */
	TSharedPtr<FBodyInstance> BodyInstance = nullptr;

	/** Optional. Stamped on BodyInstance before its physics actor exists; valid while BodyInstanceOwnerObject is. */
	IPhysicsBodyInstanceOwner* BodyInstanceOwner = nullptr;

	/** Optional. Stamped on BodyInstance as its source object, else the owner's; valid while BodyInstanceOwnerObject is. */
	UObject* SourceObject = nullptr;

	/** Optional. Hears how the batch initializer left BodyInstance, on the game thread. */
	FMassPhysicsBodyInstanceInitializedDelegate OnInitialized;

	/**
	 * Optional payload to associate with the created PhysicsObject
	 * after BodyInstance initialization (i.e., FWritePhysicsObjectInterface::SetUserDefinedEntity).
	 */
	TSharedPtr<FChaosUserDefinedEntity> ChaosUserDefinedEntity = nullptr;
};

template <>
struct TMassFragmentTraits<FMassPhysicsBodyInstanceFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

/**
 * Tag that indicates that a given body should be initialized as dynamic with the possibility to be simulated in the physics scene
 * @see FMassPhysicsSimulatedBodyTag
 */
USTRUCT()
struct FMassPhysicsDynamicBodyTag : public FMassTag
{
	GENERATED_BODY()
};

/**
 * Tag that indicates that a given body should be simulated in the physics scene
 */
USTRUCT()
struct FMassPhysicsSimulatedBodyTag : public FMassTag
{
	GENERATED_BODY()
};

/**
 * Tag added after a body instance has been batched for initialization.
 * Entities with this tag are excluded from further batching. Removed by
 * UMassPhysicsBodyInstanceReInitializer to re-trigger the initialization cycle.
 */
USTRUCT()
struct FMassPhysicsBodyInstanceInitializedTag : public FMassTag
{
	GENERATED_BODY()
};

/**
 * Tag for a body instance whose owner applies collision and dynamic changes to the live body itself.
 * UMassPhysicsBodyInstanceReInitializer and UMassPhysicsBodyInstanceCollisionSettingsChangedProcessor leave such an
 * entity initialized, so the body keeps its particle, velocity and sleep state across those changes.
 */
USTRUCT()
struct FMassPhysicsBodyInstanceOwnerManagedTag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FMassPhysicsBodyInstancesInitializationRequestFragment : public FMassFragment
{
	GENERATED_BODY()

	/** Mandatory weak pointer to the mesh used by all instances */
	UPROPERTY(Transient, VisibleAnywhere, Category = Physics)
	TWeakObjectPtr<const UStaticMesh> StaticMesh = nullptr;

	/** Mandatory list of transforms that should match the number of body instances */
	UPROPERTY(Transient, VisibleAnywhere, Category = Physics)
	TArray<FTransform> Transforms;

	/** Mandatory list of body instances to initialize */
	TArray<TSharedPtr<FBodyInstance>> InstanceBodies;

	/** Optional. Empty, or one per body instance: what each body belongs to and who hears its result. */
	TArray<FMassPhysicsBodyInstanceOwnership> BodyInstanceOwnerships;

	/**
	 * Set when the instances carry FMassPhysicsBodyInstanceOwnerManagedTag. The batcher keeps such instances in requests of
	 * their own, and the initializer keeps one that has a physics actor already instead of creating it again.
	 */
	bool bOwnerManaged = false;

	/**
	 * Optional interface pointer that will be provided to the BodyInstance initialization
	 */
	UPROPERTY(Transient, VisibleAnywhere, Category = Physics)
	TObjectPtr<UPrimitiveComponent> PrimitiveComponent;

	/**
	 * Optional owner of every body whose ownership names none.
	 * Stored as a TWeakInterfacePtr; check IsStale() before use.
	 */
	TWeakInterfacePtr<IPhysicsBodyInstanceOwner> BodyInstanceOwner;

	/**
	 * Optional list of user data payloads to associate to the created PhysicsObjects after the body instances get initialized.
	 * @note It is possible to provide a single payload for owners relying on body indices (i.e., InstanceBodyIndex).
	 */
	TArray<TSharedPtr<FChaosUserDefinedEntity>> ChaosUserDefinedEntity;

	/** Whether the instances are simulated/dynamic physics objects */
	UPROPERTY(Transient, VisibleAnywhere, Category = Physics)
	bool bDynamic = false;
};

template <>
struct TMassFragmentTraits<FMassPhysicsBodyInstancesInitializationRequestFragment> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

#undef UE_API
