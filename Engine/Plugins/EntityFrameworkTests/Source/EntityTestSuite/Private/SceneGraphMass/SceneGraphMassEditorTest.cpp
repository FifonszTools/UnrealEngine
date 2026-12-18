// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Application/ThrottleManager.h"
#include "CapsuleLightEntityComponent.h"
#include "DragAndDrop/Widgets/PreviewWidgetDropHandler.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "FileHelpers.h"
#include "HAL/IConsoleManager.h"
#include "Light/MassEngineLightFragments.h"
#include "LightEntityComponent.h"
#include "Mass/EntityView.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "MeshEntityComponent.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Misc/PackageName.h"
#include "RectLightEntityComponent.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphTestFixtures.h"
#include "SphereLightEntityComponent.h"
#include "SpotLightEntityComponent.h"
#include "TransformEntityComponent.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

/**
 * The editor flow that leaked a scene proxy, run once per kind of render state SceneGraph presents through Mass.
 * A Mass entity in the level editor world is moved through the editor transform path,
 * which removes and re-adds the entity and recreates its Mass entity each time.
 * The level is then replaced with the entity still in it.
 * FScene's destructor checks that no primitive remains,
 * so under a rendering RHI a leaked primitive proxy is fatal within the next frames.
 * NullRHI never creates a proxy.
 */
namespace SceneGraphMassEditorTests
{
	using namespace SceneGraphTestFixtures;

	/** What the entity under test carries, one complex test case per value. */
	enum class EEntityKind : uint8
	{
		/** The sphere light the level places, switched to the Mass path by its first re-add. */
		LevelLight,
		SphereLight,
		SpotLight,
		RectLight,
		CapsuleLight,
		/** A static mesh through the per-entity primitive proxy. */
		StaticMesh,
		/** A static mesh through the automatic instanced static mesh path. */
		AutoISMMesh,
		/** A primitive proxy and a light proxy on one entity. */
		MeshAndSphereLight,
		Num,
	};

	static const TCHAR* const EntityKindNames[] =
	{
		TEXT("LevelLight"),
		TEXT("SphereLight"),
		TEXT("SpotLight"),
		TEXT("RectLight"),
		TEXT("CapsuleLight"),
		TEXT("StaticMesh"),
		TEXT("AutoISMMesh"),
		TEXT("MeshAndSphereLight"),
	};
	static_assert(UE_ARRAY_COUNT(EntityKindNames) == static_cast<SIZE_T>(EEntityKind::Num), "Every entity kind needs a test case name");

	/** Whether this kind presents a light through Mass in an editor world. */
	static bool PresentsLightThroughMass(const EEntityKind Kind)
	{
		switch (Kind)
		{
		case EEntityKind::LevelLight:
		case EEntityKind::SphereLight:
		case EEntityKind::MeshAndSphereLight:
			return UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Sphere);
		case EEntityKind::SpotLight:
			return UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Spot);
		case EEntityKind::RectLight:
			return UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Rect);
		case EEntityKind::CapsuleLight:
			return UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Capsule);
		default:
			return false;
		}
	}

	static bool CarriesMesh(const EEntityKind Kind)
	{
		return Kind == EEntityKind::StaticMesh || Kind == EEntityKind::AutoISMMesh || Kind == EEntityKind::MeshAndSphereLight;
	}

	/**
	 * State the latent steps share.
	 * The entity is owned by the editor world, so it is held weakly.
	 * The console overrides live here rather than on the test's stack
	 * because they start in a latent step, after the level load.
	 */
	struct FState
	{
		EEntityKind Kind = EEntityKind::Num;
		TWeakObjectPtr<verse::entity> Entity;
		TOptional<FScopedBoolCVar> MassLights;
		TOptional<FScopedBoolCVar> MassRendering;
		TOptional<FScopedBoolCVar> AutoISM;
	};

	/**
	 * The VersePrototypes levels the leak was seen with.
	 * A project without them runs the flow on its current editor world.
	 */
	static const TCHAR* LightMapPackage = TEXT("/VerseContent/Levels/LightTest");
	static const TCHAR* NextMapPackage = TEXT("/CoreEntityPrototype/PrefabsPrototype");

	/**
	 * Loads the map through the editor command the level menu uses, which does not prompt for unsaved changes.
	 * Returns false when the project has no such map.
	 */
	static bool LoadMapIfPresent(const TCHAR* PackageName)
	{
		FString Filename;
		if (!FPackageName::DoesPackageExist(PackageName, &Filename))
		{
			return false;
		}
		return GEditor->Exec(nullptr, *FString::Printf(TEXT("MAP LOAD FILE=\"%s\" TEMPLATE=0 SHOWPROGRESS=0"), *Filename));
	}

	/** A sphere light entity already in the given world, as a level places it. */
	static verse::entity* FindSceneLightEntity(const TNotNull<UWorld*> World)
	{
		for (TObjectIterator<verse::sphere_light_component> It; It; ++It)
		{
			verse::entity* Entity = It->GetEntity();
			if (Entity && Entity->GetWorld() == World && Entity->IsInScene())
			{
				return Entity;
			}
		}
		return nullptr;
	}

	/**
	 * An entity carrying the kind's components,
	 * created under the world's root simulation entity and added to the scene.
	 */
	static verse::entity* CreateSceneEntity(FAutomationTestBase& Test, const TNotNull<UWorld*> World, const EEntityKind Kind)
	{
		verse::simulation_entity* Root = ResolveRootSimulationEntity(Test, World);
		verse::entity* Child = Root ? CreateDetachedChildUnder(Test, Root) : nullptr;
		if (!Child)
		{
			return nullptr;
		}

		if (CarriesMesh(Kind))
		{
			verse::mesh_component* MeshComponent = Child->GetOrCreateComponentByType<verse::mesh_component>();
			if (!MeshComponent || !BindCubeMesh(Test, MeshComponent))
			{
				return nullptr;
			}
		}
		switch (Kind)
		{
		case EEntityKind::SphereLight:
		case EEntityKind::MeshAndSphereLight:
			Child->GetOrCreateComponentByType<verse::sphere_light_component>();
			break;
		case EEntityKind::SpotLight:
			Child->GetOrCreateComponentByType<verse::spot_light_component>();
			break;
		case EEntityKind::RectLight:
			Child->GetOrCreateComponentByType<verse::rect_light_component>();
			break;
		case EEntityKind::CapsuleLight:
			Child->GetOrCreateComponentByType<verse::capsule_light_component>();
			break;
		default:
			break;
		}

		if (!Root->AddEntitiesNative({ Child }))
		{
			Test.AddError(TEXT("Adding the entity to the scene failed"));
			return nullptr;
		}
		return Child;
	}

	/**
	 * Whether every kind's create pass has run on the entity, which under NullRHI is all that can be observed.
	 * The automatic instanced path carries no created tag.
	 */
	static bool HasRunCreatePasses(FAutomationTestBase& Test, const TNotNull<verse::entity*> Entity, const EEntityKind Kind)
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
		if (!View.IsValid())
		{
			Test.AddError(TEXT("The entity has no Mass representation after the editor moves"));
			return false;
		}
		bool bCreated = true;
		if (PresentsLightThroughMass(Kind) && !View.HasTag<FMassLightSceneProxyCreatedTag>())
		{
			Test.AddError(TEXT("The light's create pass has not run after the editor moves"));
			bCreated = false;
		}
		if (!PresentsLightThroughMass(Kind) && View.HasTag<FMassLightSceneProxyCreatedTag>())
		{
			Test.AddError(TEXT("A Mass light proxy was created when the entity should not present a light through Mass"));
			bCreated = false;
		}
		if ((Kind == EEntityKind::StaticMesh || Kind == EEntityKind::MeshAndSphereLight) && !View.HasTag<FMassSceneProxyCreatedTag>())
		{
			Test.AddError(TEXT("The mesh's create pass has not run after the editor moves"));
			bCreated = false;
		}
		return bCreated;
	}
} // namespace SceneGraphMassEditorTests

IMPLEMENT_COMPLEX_AUTOMATION_TEST(FSceneGraphMassEditorMoveThenLevelChangeTest, "System.Engine.SceneGraph.Mass.Editor.MoveThenLevelChangeReleasesRenderState"
	, SceneGraphTestFixtures::EditorWorldTestFlags)

void FSceneGraphMassEditorMoveThenLevelChangeTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	using namespace SceneGraphMassEditorTests;

	// The level light case needs the level; without it the case would only repeat the sphere light one.
	const bool bHasLightMap = FPackageName::DoesPackageExist(LightMapPackage);
	for (int32 KindIndex = 0; KindIndex < static_cast<int32>(EEntityKind::Num); ++KindIndex)
	{
		if (KindIndex == static_cast<int32>(EEntityKind::LevelLight) && !bHasLightMap)
		{
			continue;
		}
		OutBeautifiedNames.Add(EntityKindNames[KindIndex]);
		OutTestCommands.Add(EntityKindNames[KindIndex]);
	}
}

bool FSceneGraphMassEditorMoveThenLevelChangeTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphMassEditorTests;

	// The map loads below replace the editor world without prompting, so a saved package with unsaved edits would lose them.
	// Packages not on disk yet (an untitled map) carry no work the load could lose.
	TArray<UPackage*> DirtyPackages;
	const auto IgnoreUnsavedPackages = [](UPackage* Package)
	{
		return !FPackageName::DoesPackageExist(Package->GetName());
	};
	FEditorFileUtils::GetDirtyWorldPackages(DirtyPackages, IgnoreUnsavedPackages);
	FEditorFileUtils::GetDirtyContentPackages(DirtyPackages, IgnoreUnsavedPackages);
	if (!DirtyPackages.IsEmpty())
	{
		AddWarning(FString::Printf(TEXT("Skipped: %d package(s) have unsaved edits (%s), and this test replaces the editor world without prompting")
			, DirtyPackages.Num(), *DirtyPackages[0]->GetName()));
		return true;
	}

	TSharedRef<FState> State = MakeShared<FState>();
	for (int32 KindIndex = 0; KindIndex < static_cast<int32>(EEntityKind::Num); ++KindIndex)
	{
		if (Parameters == EntityKindNames[KindIndex])
		{
			State->Kind = static_cast<EEntityKind>(KindIndex);
		}
	}
	UTEST_TRUE(TEXT("The test parameter names an entity kind"), State->Kind != EEntityKind::Num);

	UTEST_NOT_NULL(TEXT("Editor"), GEditor);

	// The level loads before the console variables are set,
	// so its light switches to the Mass path only on the first re-add.
	// A mesh component picks its implementation at scene entry, so the entity under test is created after the switch.
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([]()
	{
		LoadMapIfPresent(LightMapPackage);
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FEngineWaitLatentCommand(1.0f));
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		State->MassLights.Emplace(UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true);
		State->MassRendering.Emplace(UE::SceneGraphConfig::MassRenderingEnabledCVarName, true);
		State->AutoISM.Emplace(UE::SceneGraphConfig::MassAutoISMRenderingEnabledCVarName, State->Kind == EEntityKind::AutoISMMesh);
		UWorld* World = GEditor->GetEditorWorldContext().World();
		if (!World || !World->Scene)
		{
			AddError(TEXT("The editor world has no scene"));
			return true;
		}
		verse::entity* Entity = nullptr;
		if (State->Kind == EEntityKind::LevelLight)
		{
			// No fallback: a fresh light would start on the Mass path and never cover the proxy-to-Mass switch this case exists for.
			Entity = FindSceneLightEntity(World);
			if (!Entity)
			{
				AddError(FString::Printf(TEXT("%s places no sphere light entity in the scene"), LightMapPackage));
			}
		}
		else
		{
			Entity = CreateSceneEntity(*this, World, State->Kind);
		}
		State->Entity = Entity;
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FEngineWaitLatentCommand(0.3f));

	// Drag steps through the editor path, each removing and re-adding the entity.
	// The editor loop runs the Mass simulation phases in between.
	// A headless editor draws no viewport, so each step and the check below send the end-of-frame updates themselves to run the pass at a known point of the step.
	for (int32 Step = 1; Step <= 3; ++Step)
	{
		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, Step]()
		{
			verse::entity* Entity = State->Entity.Get();
			verse::transform_component* TransformComponent = Entity ? Entity->GetComponentByType<verse::transform_component>() : nullptr;
			if (!TransformComponent)
			{
				AddError(FString::Printf(TEXT("The entity or its transform component is gone before move step %d"), Step));
				return true;
			}
			// Send the end-of-frame updates first, so the entity the previous step re-added has its render state before this move removes it again.
			if (UWorld* StepWorld = Entity->GetWorld())
			{
				StepWorld->SendAllEndOfFrameUpdates();
			}
			FTransform Moved = TransformComponent->GetGlobalFTransform();
			Moved.AddToTranslation(FVector(10.0 * Step, 0.0, 0.0));
			UE::SceneGraphAPI::SetGlobalTransformOnComponent(TransformComponent, Moved, ETransformElements::Translation);
			return true;
		}));
		ADD_LATENT_AUTOMATION_COMMAND(FEngineWaitLatentCommand(0.3f));
	}

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		verse::entity* Entity = State->Entity.Get();
		if (!Entity)
		{
			AddError(TEXT("The entity is gone after the editor moves"));
			return true;
		}
		if (UWorld* World = Entity->GetWorld())
		{
			World->SendAllEndOfFrameUpdates();
		}
		if (HasRunCreatePasses(*this, Entity, State->Kind))
		{
			AddInfo(FString::Printf(TEXT("Mass entity after the moves: %s"), *UE::SceneGraphAPI::Mass::GetEntityView(Entity).GetEntity().DebugGetDescription()));
		}
		return true;
	}));

	// Restored before the next level loads, so its components start on the default path.
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([State]()
	{
		State->AutoISM.Reset();
		State->MassRendering.Reset();
		State->MassLights.Reset();
		return true;
	}));

	// The world goes away with the entity still in it.
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([]()
	{
		if (!LoadMapIfPresent(NextMapPackage))
		{
			GEditor->NewMap();
		}
		return true;
	}));
	ADD_LATENT_AUTOMATION_COMMAND(FEngineWaitLatentCommand(0.5f));
	return true;
}

namespace SceneGraphMassEditorTests
{
	/** Exposes the editor tick hold that the drag callbacks drive in production. */
	class FPreviewWidgetDropHandlerUnderTest final : public UE::Editor::FPreviewWidgetDropHandler
	{
	public:
		FPreviewWidgetDropHandlerUnderTest()
			: FPreviewWidgetDropHandler(nullptr)
		{
		}

		using FPreviewWidgetDropHandler::HoldEditorTick;
		using FPreviewWidgetDropHandler::ReleaseEditorTick;
	};
} // namespace SceneGraphMassEditorTests

// The mouse press that starts a drag keeps Slate in responsive mode until release, which stops the editor world tick.
// A drop preview handler lifts that for as long as it owns previews.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEditorDropPreviewHoldsEditorTickTest
	, "System.Engine.SceneGraph.Mass.Editor.DropPreviewHoldsEditorTick", SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassEditorDropPreviewHoldsEditorTickTest::RunTest(const FString& Parameters)
{
	FSlateThrottleManager& ThrottleManager = FSlateThrottleManager::Get();
	FThrottleRequest ResponsiveMode = ThrottleManager.EnterResponsiveMode();
	ON_SCOPE_EXIT
	{
		ThrottleManager.LeaveResponsiveMode(ResponsiveMode);
	};

	if (ThrottleManager.IsAllowingExpensiveTasks())
	{
		AddInfo(TEXT("Slate throttling is disabled in this session, so the hold has nothing to lift"));
		return true;
	}

	{
		SceneGraphMassEditorTests::FPreviewWidgetDropHandlerUnderTest Handler;
		Handler.HoldEditorTick();
		UTEST_TRUE(TEXT("A held handler lets the editor tick while a mouse press throttles Slate"), ThrottleManager.IsAllowingExpensiveTasks());

		Handler.HoldEditorTick();
		Handler.ReleaseEditorTick();
		UTEST_FALSE(TEXT("A second hold does not stack, so one release restores the throttle"), ThrottleManager.IsAllowingExpensiveTasks());

		Handler.ReleaseEditorTick();
		UTEST_FALSE(TEXT("A release without a hold changes nothing"), ThrottleManager.IsAllowingExpensiveTasks());

		Handler.HoldEditorTick();
		UTEST_TRUE(TEXT("The handler can hold again after a release"), ThrottleManager.IsAllowingExpensiveTasks());
	}
	UTEST_FALSE(TEXT("Destroying a holding handler releases its hold"), ThrottleManager.IsAllowingExpensiveTasks());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
