// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Set.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLightProfile.h"
#include "Engine/World.h"
#include "Light/MassEngineLightFragments.h"
#include "Light/MassEngineLightUtils.h"
#include "Light/MassLightRenderStateFragment.h"
#include "Light/MassLightRenderStateHelper.h"
#include "Lights/RectLightSceneProxy.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Mass/Executor.h"
#include "Mass/ProcessingContext.h"
#include "MassEngineRenderPoseFragments.h"
#include "MassEngineTypes.h"
#include "MassEntitySubsystem.h"
#include "MassSignalSubsystem.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Mesh/MassEngineRenderStateProcessors.h"
#include "Mesh/MassRenderTransformFragments.h"
#include "Misc/App.h"
#include "SceneInterface.h"
#include "StateStream/StateStreamGameInterface.h"
#include "StructUtils/InstancedStruct.h"
#include "Tests/AutomationCommon.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#define UE_MASS_LIGHT_STATE_STREAM_TEST_ROOT "System.Engine.Mass.MassEngine.Light.StateStream"

// The light kind's writes to the light state stream, with the render-state passes driven through the executor in pipeline order.
// An editor world: a game world needs a game instance, and FTestWorldWrapper's plain UGameInstance fails the casts of game modules such as Fortnite's.
// Each light helper owns its entity's handle, whose leak backstop ensures when a live entity is dropped without a release:
// these tests read what the handles last wrote, and the backstop covers the releases.
namespace MassLightStateStreamTests
{

using FLightHandle = UE::StateStream::TStateStreamHandle<UE::StateStream::Light::FEntity>;

/** Enough lights for several chunks. */
constexpr int32 NumLights = 1000;

/** A rebuild clears the created tag in one dirty pass and the create pass after it creates a new entity, so two rounds settle every step. */
constexpr int32 TicksPerStep = 2;

struct FLightWorld
{
	/** False, after reporting, when the world or its Mass subsystems could not be created. */
	bool Initialize(FAutomationTestBase& Test)
	{
		if (!WorldWrapper.CreateTestWorld(EWorldType::Editor))
		{
			Test.AddError(TEXT("Failed to create the test world"));
			return false;
		}
		UWorld* World = WorldWrapper.GetTestWorld();
		UMassEntitySubsystem* EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
		SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>();
		if (!EntitySubsystem || !SignalSubsystem)
		{
			Test.AddError(TEXT("The test world has no Mass entity or signal subsystem"));
			return false;
		}
		EntityManager = &EntitySubsystem->GetMutableEntityManager();

		// The order of the processing phases: setup, then the dirty pass, then the create pass.
		// The destroy and strip passes are observers and run on their own.
		for (UClass* ProcessorClass : { UMassSetupRenderStateProcessor::StaticClass(), UMassRenderStateDirtyUpdateProcessor::StaticClass()
			, UMassCreateRenderStateProcessor::StaticClass() })
		{
			// Outered to the world: the dirty pass subscribes to the signals through GetWorld().
			UMassProcessor* Processor = NewObject<UMassProcessor>(World, ProcessorClass, NAME_None, RF_Transient);
			Processor->CallInitialize(World, EntityManager->AsShared());
			Processors.Emplace(Processor);
		}
		return true;
	}

	/** Whether lights get an entity: NullRHI builds no proxy, and a world without a renderer scene or state stream creates no entity. */
	bool HasLightStateStream() const
	{
		UWorld* World = WorldWrapper.GetTestWorld();
		return FApp::CanEverRender() && World->Scene && World->Scene->GetRenderScene() && UE::StateStream::GetGameProducer(World);
	}

	/** One round of the render-state passes, each flushing its deferred commands like a processing phase. */
	void Tick(const int32 TickCount = TicksPerStep)
	{
		for (int32 Index = 0; Index < TickCount; ++Index)
		{
			for (const TStrongObjectPtr<UMassProcessor>& Processor : Processors)
			{
				UE::Mass::FProcessingContext ProcessingContext(*EntityManager, /*InDeltaSeconds*/0.f, /*bInFlushCommandBuffer*/true);
				UMassProcessor* ProcessorView[] = { Processor.Get() };
				UE::Mass::Executor::RunProcessorsView(ProcessorView, ProcessingContext);
			}
			// The strip queues the render-state removal from an observer, outside any pass.
			EntityManager->FlushCommands();
		}
	}

	/** Spawns lights in one batch, as mass.debug.Light.SpawnTestGrid does, cycling the three light types. */
	TArray<FMassEntityHandle> SpawnLights(const int32 Count)
	{
		const FMassArchetypeHandle Archetype = EntityManager->CreateArchetype(
			{
				FTransformFragment::StaticStruct(),
				FMassLightFragment::StaticStruct(),
				FMassLightRadianceFragment::StaticStruct(),
				FMassLightInfluenceFragment::StaticStruct()
			});
		TArray<FMassEntityHandle> Entities;
		{
			// The observers wait for the context, so they see the fragments set below.
			const TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext = EntityManager->BatchCreateEntities(Archetype, Count, Entities);
			constexpr EMassLightType LightTypes[] = { EMassLightType::Point, EMassLightType::Spot, EMassLightType::Rect };
			for (int32 Index = 0; Index < Entities.Num(); ++Index)
			{
				const FMassEntityHandle Entity = Entities[Index];
				EntityManager->GetFragmentDataChecked<FTransformFragment>(Entity).GetMutableTransform()
					= FTransform(FVector(static_cast<double>(Index) * 100.0, 0.0, 300.0));

				FMassLightFragment& LightFragment = EntityManager->GetFragmentDataChecked<FMassLightFragment>(Entity);
				LightFragment.LightType = LightTypes[Index % UE_ARRAY_COUNT(LightTypes)];
				LightFragment.bCastDynamicShadow = false;
				EntityManager->GetFragmentDataChecked<FMassLightInfluenceFragment>(Entity).AttenuationRadius = 600.0f;
			}
		}
		return Entities;
	}

	/** Mutates every live light and raises the signal on all of them, as the mass.debug.Light change commands do. */
	void SignalLights(TConstArrayView<FMassEntityHandle> Entities, const FName Signal, TFunctionRef<void(FMassEntityHandle)> Mutate)
	{
		for (const FMassEntityHandle Entity : Entities)
		{
			Mutate(Entity);
		}
		SignalSubsystem->SignalEntities(Signal, Entities);
	}

	/** The light's helper, or null once its render state is stripped. */
	const FMassLightRenderStateHelper* FindHelper(const FMassEntityHandle Entity) const
	{
		FMassLightRenderStateFragment* RenderStateFragment = EntityManager->GetFragmentDataPtr<FMassLightRenderStateFragment>(Entity);
		return RenderStateFragment ? &RenderStateFragment->GetRenderStateHelper<FMassLightRenderStateHelper>() : nullptr;
	}

	/** The light's handle, or null once its render state is stripped. */
	const FLightHandle* FindHandle(const FMassEntityHandle Entity) const
	{
		const FMassLightRenderStateHelper* Helper = FindHelper(Entity);
		return Helper ? &Helper->GetStateStreamHandle() : nullptr;
	}

	/** The colour on the light's entity, or null without a handle or a colour written on it. */
	const UE::StateStream::Light::FColorComponent* FindColor(const FMassEntityHandle Entity) const
	{
		const FLightHandle* Handle = FindHandle(Entity);
		return Handle ? Handle->ReadComponentData<UE::StateStream::Light::FColorComponent>() : nullptr;
	}

	/**
	 * Expects every light to have a proxy, a live entity no other light shares, and the transform of its fragment on it.
	 * Returns the entity indices.
	 */
	TArray<uint32> ExpectLightEntities(FAutomationTestBase& Test, const TCHAR* What, TConstArrayView<FMassEntityHandle> Entities) const
	{
		TArray<uint32> EntityIndices;
		TSet<uint32> UniqueIndices;
		int32 NumUntagged = 0;
		int32 NumWithoutEntity = 0;
		int32 NumStaleTransforms = 0;
		for (const FMassEntityHandle Entity : Entities)
		{
			if (!FMassEntityView(*EntityManager, Entity).HasTag<FMassLightSceneProxyCreatedTag>())
			{
				++NumUntagged;
			}
			const FLightHandle* Handle = FindHandle(Entity);
			if (!Handle || !Handle->IsEntityValid())
			{
				++NumWithoutEntity;
				continue;
			}
			EntityIndices.Add(Handle->GetEntityIndex());
			UniqueIndices.Add(Handle->GetEntityIndex());

			const FVector Location = EntityManager->GetFragmentDataChecked<FTransformFragment>(Entity).GetTransform().GetLocation();
			const UE::StateStream::Light::FTransformComponent* Transform = Handle->ReadComponentData<UE::StateStream::Light::FTransformComponent>();
			if (!Transform || !FVector(Transform->Position).Equals(Location))
			{
				++NumStaleTransforms;
			}
		}
		Test.TestEqual(FString::Printf(TEXT("%s: every light has its proxy"), What), NumUntagged, 0);
		Test.TestEqual(FString::Printf(TEXT("%s: every light has a live entity"), What), NumWithoutEntity, 0);
		Test.TestEqual(FString::Printf(TEXT("%s: no two lights share an entity"), What), UniqueIndices.Num(), EntityIndices.Num());
		Test.TestEqual(FString::Printf(TEXT("%s: every entity holds its light's transform"), What), NumStaleTransforms, 0);
		return EntityIndices;
	}

	FTestWorldWrapper WorldWrapper;
	FMassEntityManager* EntityManager = nullptr;
	UMassSignalSubsystem* SignalSubsystem = nullptr;
	TArray<TStrongObjectPtr<UMassProcessor>> Processors;
};

} // namespace MassLightStateStreamTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassLightStateStreamBurstTest,
	UE_MASS_LIGHT_STATE_STREAM_TEST_ROOT ".Burst",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassLightStateStreamBurstTest::RunTest(const FString& Parameters)
{
	using namespace MassLightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return false;
	}
	if (!LightWorld.HasLightStateStream())
	{
		AddInfo(TEXT("Skipped: the test world has no light state stream (NullRHI)."));
		return true;
	}

	TArray<FMassEntityHandle> Entities = LightWorld.SpawnLights(NumLights);

	// Create: each light creates its entity with its proxy and transform.
	LightWorld.Tick();
	const TArray<uint32> CreatedIndices = LightWorld.ExpectLightEntities(*this, TEXT("Create"), Entities);

	// Move: the live proxies take the transform in place, on the same entities.
	LightWorld.SignalLights(Entities, UE::Mass::Signals::TransformChanged, [&LightWorld](const FMassEntityHandle Entity)
	{
		LightWorld.EntityManager->GetFragmentDataChecked<FTransformFragment>(Entity).GetMutableTransform().AddToTranslation(FVector(50.0, 0.0, 0.0));
	});
	LightWorld.Tick();
	TestTrue(TEXT("Move: the lights keep their entities"), LightWorld.ExpectLightEntities(*this, TEXT("Move"), Entities) == CreatedIndices);

	// Recolour: an intensity change updates the live proxies in place, on the same entities.
	LightWorld.SignalLights(Entities, UE::Mass::Signals::LightDynamicPropertyChanged, [&LightWorld](const FMassEntityHandle Entity)
	{
		LightWorld.EntityManager->GetFragmentDataChecked<FMassLightRadianceFragment>(Entity).Intensity *= 2.0f;
	});
	LightWorld.Tick();
	TestTrue(TEXT("Recolour: the lights keep their entities"), LightWorld.ExpectLightEntities(*this, TEXT("Recolour"), Entities) == CreatedIndices);
	// The colour the doubled intensity converts to, as the helper computes it: the lights carry no IES profile.
	int32 NumWrongColors = 0;
	for (const FMassEntityHandle Entity : Entities)
	{
		const UE::StateStream::Light::FColorComponent* Color = LightWorld.FindColor(Entity);
		const FLinearColor ExpectedColor = UE::MassEngine::Light::ComputeLightBrightness(LightWorld.EntityManager->GetFragmentDataChecked<FMassLightFragment>(Entity)
			, LightWorld.EntityManager->GetFragmentDataChecked<FMassLightRadianceFragment>(Entity), /*IESTexture*/nullptr);
		NumWrongColors += (!Color || !Color->Color.Equals(ExpectedColor)) ? 1 : 0;
	}
	TestEqual(TEXT("Recolour: every entity holds the colour of its doubled intensity"), NumWrongColors, 0);

	// Invalidate: the dirty pass releases every entity, and the next create pass creates a new one around the rebuilt proxy.
	LightWorld.SignalLights(Entities, UE::Mass::Signals::LightRenderStateInvalidated, [&LightWorld](const FMassEntityHandle Entity)
	{
		FMassLightFragment& LightFragment = LightWorld.EntityManager->GetFragmentDataChecked<FMassLightFragment>(Entity);
		LightFragment.bUseInverseSquaredFalloff = !LightFragment.bUseInverseSquaredFalloff;
	});
	LightWorld.Tick();
	const TArray<uint32> RebuiltIndices = LightWorld.ExpectLightEntities(*this, TEXT("Invalidate"), Entities);
	// A released entity's index is only reused once the renderer retires its deletion, which no scene update here does.
	int32 NumKeptEntities = 0;
	for (int32 Index = 0; Index < FMath::Min(RebuiltIndices.Num(), CreatedIndices.Num()); ++Index)
	{
		NumKeptEntities += RebuiltIndices[Index] == CreatedIndices[Index] ? 1 : 0;
	}
	TestEqual(TEXT("Invalidate: every light gets a new entity"), NumKeptEntities, 0);

	// Destroy every other light: the destroy observer releases them before their fragments go. The kept ones are untouched.
	TArray<FMassEntityHandle> Destroyed;
	TArray<FMassEntityHandle> Kept;
	for (int32 Index = 0; Index < Entities.Num(); ++Index)
	{
		(Index % 2 != 0 ? Destroyed : Kept).Add(Entities[Index]);
	}
	LightWorld.EntityManager->BatchDestroyEntities(Destroyed);
	LightWorld.Tick();
	LightWorld.ExpectLightEntities(*this, TEXT("After the partial destroy"), Kept);

	// Destroy the rest: the destroy observer releases each entity within BatchDestroyEntities.
	// Its helpers stay alive in the release queue until the end of the next frame, so they can be read right after.
	TArray<const FMassLightRenderStateHelper*> KeptHelpers;
	for (const FMassEntityHandle Entity : Kept)
	{
		KeptHelpers.Add(LightWorld.FindHelper(Entity));
	}
	LightWorld.EntityManager->BatchDestroyEntities(Kept);
	int32 NumUnreleased = 0;
	for (const FMassLightRenderStateHelper* Helper : KeptHelpers)
	{
		NumUnreleased += (!Helper || Helper->HasStateStreamHandle()) ? 1 : 0;
	}
	TestEqual(TEXT("Destroy: every light releases its entity"), NumUnreleased, 0);
	LightWorld.Tick();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassLightStateStreamStripTest,
	UE_MASS_LIGHT_STATE_STREAM_TEST_ROOT ".StripReleases",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassLightStateStreamStripTest::RunTest(const FString& Parameters)
{
	using namespace MassLightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return false;
	}
	if (!LightWorld.HasLightStateStream())
	{
		AddInfo(TEXT("Skipped: the test world has no light state stream (NullRHI)."));
		return true;
	}

	constexpr int32 NumStripped = 64;
	TArray<FMassEntityHandle> Entities = LightWorld.SpawnLights(NumStripped);
	LightWorld.Tick();
	LightWorld.ExpectLightEntities(*this, TEXT("Create"), Entities);

	// The entities live on without their authored light, as a SceneGraph light component removal leaves them:
	// the strip destroys the render state, releasing the entity, before the fragment goes.
	// Its helpers stay alive in the release queue until the end of the next frame, so they can be read after the tick.
	TArray<const FMassLightRenderStateHelper*> StrippedHelpers;
	for (const FMassEntityHandle Entity : Entities)
	{
		StrippedHelpers.Add(LightWorld.FindHelper(Entity));
		LightWorld.EntityManager->RemoveFragmentFromEntity(Entity, FMassLightFragment::StaticStruct());
	}
	LightWorld.Tick();

	int32 NumLeftWithRenderState = 0;
	for (const FMassEntityHandle Entity : Entities)
	{
		NumLeftWithRenderState += LightWorld.FindHandle(Entity) ? 1 : 0;
	}
	TestEqual(TEXT("Strip: no entity keeps its render state"), NumLeftWithRenderState, 0);
	int32 NumUnreleased = 0;
	for (const FMassLightRenderStateHelper* Helper : StrippedHelpers)
	{
		NumUnreleased += (!Helper || Helper->HasStateStreamHandle()) ? 1 : 0;
	}
	TestEqual(TEXT("Strip: every light releases its entity"), NumUnreleased, 0);

	// Already released: destroying the stripped entities has nothing left to release.
	LightWorld.EntityManager->BatchDestroyEntities(Entities);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassLightStateStreamRenderOffsetTest,
	UE_MASS_LIGHT_STATE_STREAM_TEST_ROOT ".RenderOffset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassLightStateStreamRenderOffsetTest::RunTest(const FString& Parameters)
{
	using namespace MassLightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return false;
	}
	if (!LightWorld.HasLightStateStream())
	{
		AddInfo(TEXT("Skipped: the test world has no light state stream (NullRHI)."));
		return true;
	}

	const TArray<FMassEntityHandle> Entities = LightWorld.SpawnLights(1);
	const FMassEntityHandle Light = Entities[0];
	FMassEntityManager& EntityManager = *LightWorld.EntityManager;
	// Rotated about an axis neither offset below turns about, so composing the offset on the wrong side of the simulated rotation shows.
	FTransform& SimulatedTransform = EntityManager.GetFragmentDataChecked<FTransformFragment>(Light).GetMutableTransform();
	SimulatedTransform.SetRotation(FQuat(FVector::RightVector, UE_PI / 5.0));
	const FTransform Simulated = SimulatedTransform;

	// Whether the light's entity holds Expected, without scale, as FMassLightRenderStateHelper::WriteTransform writes it.
	const auto IsDrawnAt = [&LightWorld, Light](const FTransform& Expected)
	{
		const FLightHandle* Handle = LightWorld.FindHandle(Light);
		const UE::StateStream::Light::FTransformComponent* Transform = Handle ? Handle->ReadComponentData<UE::StateStream::Light::FTransformComponent>() : nullptr;
		return Transform && FVector(Transform->Position).Equals(Expected.GetLocation()) && Transform->LightToWorld.Equals(Expected.ToMatrixNoScale());
	};
	// The pose an offset draws over the simulated one, written out independently of UE::MassEngine::RenderPose::ApplyOffset.
	const auto OffsetPose = [&Simulated](const FVector& Translation, const FQuat& Rotation)
	{
		return FTransform((Rotation * Simulated.GetRotation()).GetNormalized(), Simulated.GetLocation() + Translation);
	};

	// Staged before the create pass: the render state is created where the entity is drawn.
	const FVector CreationTranslation(0.0, 0.0, 120.0);
	const FQuat CreationRotation(FVector::ForwardVector, UE_PI / 8.0);
	FMassRenderOffsetFragment RenderOffset;
	RenderOffset.Translation = CreationTranslation;
	RenderOffset.Rotation = CreationRotation;
	const FInstancedStruct RenderOffsetInstance = FInstancedStruct::Make(RenderOffset);
	EntityManager.AddFragmentInstanceListToEntity(Light, MakeArrayView(&RenderOffsetInstance, 1));
	LightWorld.Tick();
	TestTrue(TEXT("Create: the light is drawn at the offset over its simulated pose"), IsDrawnAt(OffsetPose(CreationTranslation, CreationRotation)));

	// A fade moves the offset and raises the render signal, with the simulated transform untouched.
	const FVector FadedTranslation(40.0, -25.0, 60.0);
	const FQuat FadedRotation(FVector::UpVector, UE_PI / 16.0);
	LightWorld.SignalLights(Entities, UE::Mass::Signals::RenderTransformChanged, [&EntityManager, &FadedTranslation, &FadedRotation](const FMassEntityHandle Entity)
	{
		FMassRenderOffsetFragment& Fragment = EntityManager.GetFragmentDataChecked<FMassRenderOffsetFragment>(Entity);
		Fragment.Translation = FadedTranslation;
		Fragment.Rotation = FadedRotation;
	});
	LightWorld.Tick();
	TestTrue(TEXT("Fade: the light follows the offset on the render signal"), IsDrawnAt(OffsetPose(FadedTranslation, FadedRotation)));

	// The end of the fade removes the render offset.
	LightWorld.SignalLights(Entities, UE::Mass::Signals::RenderTransformChanged, [&EntityManager](const FMassEntityHandle Entity)
	{
		EntityManager.RemoveFragmentFromEntity(Entity, FMassRenderOffsetFragment::StaticStruct());
	});
	LightWorld.Tick();
	TestTrue(TEXT("End of the fade: the light is drawn where it is simulated"), IsDrawnAt(Simulated));

	// A mesh override is where a mesh on the entity is rendered, far from the light and rotated.
	FMassMeshRenderTransformOverrideFragment MeshOverride;
	MeshOverride.Transform = FTransform(FQuat(FVector::UpVector, UE_HALF_PI), FVector(5000.0, -3000.0, 750.0));
	const FInstancedStruct MeshOverrideInstance = FInstancedStruct::Make(MeshOverride);
	LightWorld.SignalLights(Entities, UE::Mass::Signals::RenderTransformChanged, [&EntityManager, &MeshOverrideInstance](const FMassEntityHandle Entity)
	{
		EntityManager.AddFragmentInstanceListToEntity(Entity, MakeArrayView(&MeshOverrideInstance, 1));
	});
	LightWorld.Tick();
	TestTrue(TEXT("Mesh override: the light stays where it is simulated"), IsDrawnAt(Simulated));

	EntityManager.BatchDestroyEntities(Entities);
	LightWorld.Tick();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassLightStateStreamRenderInputsTest,
	UE_MASS_LIGHT_STATE_STREAM_TEST_ROOT ".RenderInputs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMassLightStateStreamRenderInputsTest::RunTest(const FString& Parameters)
{
	using namespace MassLightStateStreamTests;

	FLightWorld LightWorld;
	if (!LightWorld.Initialize(*this))
	{
		return false;
	}
	if (!LightWorld.HasLightStateStream())
	{
		AddInfo(TEXT("Skipped: the test world has no light state stream (NullRHI)."));
		return true;
	}

	const TStrongObjectPtr<UTextureLightProfile> IESTexture(NewObject<UTextureLightProfile>(GetTransientPackage(), NAME_None, RF_Transient));
	const TStrongObjectPtr<UTexture2D> SourceTexture(UTexture2D::CreateTransient(4, 4));
	UMaterial* LightFunction = UMaterial::GetDefaultMaterial(MD_LightFunction);
	UTEST_NOT_NULL(TEXT("The source texture is created"), SourceTexture.Get());

	FMassLightAssetsFragment Assets;
	Assets.IESTexture = IESTexture.Get();
	Assets.LightFunctionMaterial = LightFunction;
	Assets.SourceTexture = SourceTexture.Get();

	FMassEntityManager& EntityManager = *LightWorld.EntityManager;
	FMassElementBitSet Composition;
	Composition.Add<FTransformFragment>();
	Composition.Add<FMassLightFragment>();
	Composition.Add<FMassLightRadianceFragment>();
	Composition.Add<FMassLightInfluenceFragment>();
	Composition.Add<FMassLightAssetsFragment>();
	FMassArchetypeSharedFragmentValues SharedValues;
	SharedValues.Add(EntityManager.GetOrCreateConstSharedFragment(Assets));
	SharedValues.Sort();
	TArray<FMassEntityHandle> Entities;
	{
		const TSharedRef<FMassEntityManager::FEntityCreationContext> CreationContext
			= EntityManager.BatchCreateEntities(EntityManager.CreateArchetype(Composition), SharedValues, /*Count*/1, Entities);
		EntityManager.GetFragmentDataChecked<FTransformFragment>(Entities[0]).GetMutableTransform() = FTransform(FVector(0.0, 0.0, 300.0));
		FMassLightFragment& LightFragment = EntityManager.GetFragmentDataChecked<FMassLightFragment>(Entities[0]);
		LightFragment.LightType = EMassLightType::Rect;
		LightFragment.bCastDynamicShadow = false;
		EntityManager.GetFragmentDataChecked<FMassLightInfluenceFragment>(Entities[0]).AttenuationRadius = 600.0f;
	}
	LightWorld.Tick();

	const FMassLightRenderStateHelper* Helper = LightWorld.FindHelper(Entities[0]);
	const FRectLightSceneProxy* Proxy = Helper ? static_cast<const FRectLightSceneProxy*>(Helper->GetSceneProxy()) : nullptr;
	UTEST_NOT_NULL(TEXT("The light has a proxy"), Proxy);
	TestEqual(TEXT("The proxy takes the fragment's IES profile"), Proxy->GetIESTextureHandle().ResolveTexture(), static_cast<const UTextureLightProfile*>(IESTexture.Get()));
	TestEqual(TEXT("The proxy takes the fragment's source texture"), Proxy->SourceTextureHandle.ResolveTexture(), static_cast<const UTexture*>(SourceTexture.Get()));
	const FMaterialRenderProxy* LightFunctionProxy = LightFunction->GetRenderProxy();
	TestEqual(TEXT("The proxy takes the fragment's light function"), Proxy->GetLightFunctionMaterial(), LightFunctionProxy);

	EntityManager.BatchDestroyEntities(Entities);
	LightWorld.Tick();
	return true;
}

#undef UE_MASS_LIGHT_STATE_STREAM_TEST_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
