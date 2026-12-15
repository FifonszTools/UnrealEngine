// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Components/CapsuleComponent.h"
#include "Engine/World.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "MassAgentTraits.h"
#include "MassCommonFragments.h"
#include "MassEntityTemplate.h"
#include "MassEntityTemplateRegistry.h"
#include "MassEntityTestTypes.h"
#include "Translators/MassCapsuleComponentTranslators.h"
#include "Translators/MassTransformHeightAboveFeetFragment.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::AgentTraits::Tests
{

/** An entity template is cached per config guid, so its fragment initializers can outlive the trait objects that added them. */
struct FCapsuleCollisionSyncTrait_InitializerKeepsBuildTimeSettings : FExecutionTestBase
{
	virtual bool InstantTest() override
	{
		constexpr float CapsuleRadius = 34.f;
		constexpr float CapsuleHalfHeight = 88.f;

		UMassAgentCapsuleCollisionSyncTrait* Trait = NewObject<UMassAgentCapsuleCollisionSyncTrait>(GetTransientPackage());
		// bSyncTransform is protected
		const FBoolProperty* SyncTransformProperty = FindFProperty<FBoolProperty>(Trait->GetClass(), TEXT("bSyncTransform"));
		AITEST_NOT_NULL("UMassAgentCapsuleCollisionSyncTrait::bSyncTransform", SyncTransformProperty);
		AITEST_TRUE("The trait is expected to sync the transform by default", SyncTransformProperty->GetPropertyValue_InContainer(Trait));

		FMassEntityTemplateData Template;
		FMassEntityTemplateBuildContext BuildContext(Template);
		UMassEntityTraitBase* Traits[] = { Trait };
		AITEST_TRUE("The template is expected to build", BuildContext.BuildFromTraits(Traits, GetWorld()));
		AITEST_EQUAL("The trait is expected to add one fragment initializer", Template.GetObjectFragmentInitializers().Num(), 1);

		// stands in for the trait being gone: an initializer that still reads the trait sees the new value
		SyncTransformProperty->SetPropertyValue_InContainer(Trait, false);

		UCapsuleComponent* Capsule = NewObject<UCapsuleComponent>(GetTransientPackage());
		Capsule->InitCapsuleSize(CapsuleRadius, CapsuleHalfHeight);

		const FMassEntityHandle Entity = EntityManager->CreateEntity(EntityManager->CreateArchetype({ FCapsuleComponentWrapperFragment::StaticStruct()
			, FAgentRadiusFragment::StaticStruct(), FTransformFragment::StaticStruct(), FMassTransformHeightAboveFeetFragment::StaticStruct() }));
		FMassEntityView EntityView(*EntityManager, Entity);
		Template.GetObjectFragmentInitializers()[0](*Capsule, EntityView, EMassTranslationDirection::ActorToMass);

		AITEST_EQUAL("The initializer is expected to use the setting the trait had when the template was built"
			, EntityView.GetFragmentData<FMassTransformHeightAboveFeetFragment>().Height, CapsuleHalfHeight);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FCapsuleCollisionSyncTrait_InitializerKeepsBuildTimeSettings
	, "System.Mass.AgentTraits.CapsuleCollisionSync.InitializerKeepsBuildTimeSettings");

} // UE::Mass::AgentTraits::Tests

UE_ENABLE_OPTIMIZATION_SHIP
