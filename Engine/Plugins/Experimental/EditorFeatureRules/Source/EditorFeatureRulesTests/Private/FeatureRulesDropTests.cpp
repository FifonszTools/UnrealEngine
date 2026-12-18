// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Editor.h"
#include "Editor/EditorFeatures.h"
#include "Engine/StaticMeshActor.h"
#include "EngineUtils.h"
#include "Factories/AssetFactoryInterface.h"
#include "LevelEditorDragDropHandler.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Subsystems/PlacementSubsystem.h"
#include "EditorFeatureRules.h"
#include "EditorFeatureRulesSettings.h"
#include "UObject/Package.h"
#include "FeatureRulesTestState.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::EditorFeatureRulesTests::Drop
{
	FAssetData MakeAssetData(const TCHAR* PackageName, const TCHAR* ClassPath)
	{
		const FString AssetName = FPackageName::GetShortName(PackageName);
		return FAssetData(PackageName, FString::Printf(TEXT("%s.%s"), PackageName, *AssetName), FTopLevelAssetPath(ClassPath));
	}

	// Entity classes are resolved by path so the test does not link EntityFramework.
	const TCHAR* VerseEntityClassPath = TEXT("/EntityFramework/_Verse/VNI/Entity.entity");
	const TCHAR* PrefabEntityFactoryPath = TEXT("/Script/EntityEditor.BlueprintPrefabEntityPlacementFactory");
	const TCHAR* SceneGraphMeshPath = TEXT("/VerseEngineAssets/Cube.Cube");
}

BEGIN_DEFINE_SPEC(FFeatureRulesDropSpec, "Editor.FeatureRules.Drop", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	struct FCase
	{
		FString Name;
		FAssetData AssetData;
		const UObject* Object = nullptr;
		const TCHAR* Hint = TEXT("actors can't be placed");
	};

	TArray<FCase> Rejected;
	TArray<FCase> Accepted;
	// With the switch on these pass only where this editor can turn them into entities.
	TArray<FCase> EntityDropPath;
	// A Static Mesh in a mount with an asset component class (Scene Graph on), if this editor has one.
	TOptional<FCase> SceneGraphMesh;
	// A Static Mesh with no asset component class (a /Game mount without Scene Graph): no entity path can place it.
	FCase NonSceneGraphMesh;

	void BuildCases()
	{
		using namespace UE::EditorFeatureRulesTests::Drop;

		Rejected.Reset();
		Accepted.Reset();
		EntityDropPath.Reset();
		Rejected.Add({ TEXT("AStaticMeshActor class"), FAssetData(AStaticMeshActor::StaticClass()), AStaticMeshActor::StaticClass() });
		Rejected.Add({ TEXT("Blueprint"), MakeAssetData(TEXT("/Game/UE6DropTest/BP_Test"), TEXT("/Script/Engine.Blueprint")) });
		// Not over a target: nothing to apply it to.
		Rejected.Add({ TEXT("Material (no target)"), MakeAssetData(TEXT("/Game/UE6DropTest/M_Test"), TEXT("/Script/Engine.Material")), nullptr, TEXT("mesh or surface") });
		NonSceneGraphMesh = { TEXT("Static Mesh without an asset component class"), MakeAssetData(TEXT("/Game/UE6DropTest/SM_Test"), TEXT("/Script/Engine.StaticMesh")) };
		Rejected.Add(NonSceneGraphMesh);

		SceneGraphMesh.Reset();
		const FAssetData Cube = IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(SceneGraphMeshPath));
		if (Cube.IsValid())
		{
			SceneGraphMesh = FCase{ TEXT("Static Mesh in a Scene Graph mount"), Cube };
			Accepted.Add(*SceneGraphMesh);
		}
		else if (UE::EditorFeatureRulesTests::HasEntityPlugins())
		{
			AddWarning(FString::Printf(TEXT("%s is not in the asset registry; the Scene Graph Static Mesh case is skipped."), SceneGraphMeshPath));
		}
		EntityDropPath.Add({ TEXT("Niagara System"), MakeAssetData(TEXT("/Game/UE6DropTest/NS_Test"), TEXT("/Script/Niagara.NiagaraSystem")) });
		EntityDropPath.Add({ TEXT("Sound Wave"), MakeAssetData(TEXT("/Game/UE6DropTest/SW_Test"), TEXT("/Script/Engine.SoundWave")) });

		EntityDropPath.Add({ TEXT("Basic shape (Cone)"), MakeAssetData(TEXT("/Engine/BasicShapes/Cone"), TEXT("/Script/Engine.StaticMesh")) });
		if (!UE::EditorFeatureRulesTests::HasEntityPlugins())
		{
			AddInfo(TEXT("The entity plugins are disabled; the entity drop cases are skipped."));
			return;
		}
		Accepted.Add({ TEXT("Entity prefab"), MakeAssetData(TEXT("/Game/UE6DropTest/P_Test"), TEXT("/Script/Entity.EntityPrefab")) });
		if (const UClass* EntityClass = FindObject<UClass>(nullptr, VerseEntityClassPath))
		{
			Accepted.Add({ TEXT("Verse entity class"), FAssetData(EntityClass), EntityClass });
		}
		else
		{
			AddWarning(FString::Printf(TEXT("%s is not loaded; the Verse entity class case is skipped."), VerseEntityClassPath));
		}
	}

	void TestHandler(ULevelEditorDragDropHandler& Handler, const TCHAR* HandlerName, const FCase& Case, bool bExpectDrop)
	{
		const FString What = FString::Printf(TEXT("%s: %s"), HandlerName, *Case.Name);
		const bool bPreview = Handler.PreviewDropObjectsAtCoordinates(0, 0, nullptr, nullptr, Case.AssetData);
		TestEqual(*FString::Printf(TEXT("%s preview passes"), *What), bPreview, bExpectDrop);
		TestEqual(*FString::Printf(TEXT("%s GetCanDrop()"), *What), Handler.GetCanDrop(), bExpectDrop);
		if (!bExpectDrop)
		{
			TestTrue(*FString::Printf(TEXT("%s has a hint (\"%s\")"), *What, *Handler.GetPreviewDropHintText().ToString()), Handler.GetPreviewDropHintText().ToString().Contains(Case.Hint));
		}
	}
END_DEFINE_SPEC(FFeatureRulesDropSpec)

void FFeatureRulesDropSpec::Define()
{
	using namespace UE::EditorFeatureRulesTests::Drop;

	It(TEXT("rejects drops that spawn actors only without actor authoring and keeps entity and apply drops"), [this]()
	{
		// EntityEditor registers the restriction that rejects actor drops: without the entity plugins actor drops pass.
		const bool bRuled = UE::EditorFeatureRulesTests::IsRuleSetApplied(EEditorFeatureRuleSet::ActorAuthoring) && UE::EditorFeatureRulesTests::HasEntityPlugins();

		UPlacementSubsystem* PlacementSubsystem = GEditor ? GEditor->GetEditorSubsystem<UPlacementSubsystem>() : nullptr;
		if (!TestNotNull(TEXT("UPlacementSubsystem"), PlacementSubsystem))
		{
			return;
		}

		BuildCases();

		// The base class, plus whatever subclass GEditor uses (Fortnite / UEFN), which must reach the base check through Super.
		ULevelEditorDragDropHandler* BaseHandler = NewObject<ULevelEditorDragDropHandler>(GetTransientPackage());
		ULevelEditorDragDropHandler* EditorHandler = GEditor ? GEditor->GetLevelEditorDragDropHandler() : nullptr;
		if (!TestNotNull(TEXT("GEditor drag drop handler"), EditorHandler))
		{
			return;
		}
		AddInfo(FString::Printf(TEXT("GEditor drag drop handler: %s"), *EditorHandler->GetClass()->GetName()));

		for (const FCase& Case : Rejected)
		{
			const bool bExpectDrop = !bRuled;
			TestEqual(*FString::Printf(TEXT("Restriction: %s"), *Case.Name), PlacementSubsystem->PassesPlacementRestrictions(Case.AssetData), bExpectDrop);
			TestHandler(*BaseHandler, TEXT("Base handler"), Case, bExpectDrop);
			TestHandler(*EditorHandler, *EditorHandler->GetClass()->GetName(), Case, bExpectDrop);
		}
		for (const FCase& Case : Accepted)
		{
			TestTrue(*FString::Printf(TEXT("Restriction: %s"), *Case.Name), PlacementSubsystem->PassesPlacementRestrictions(Case.AssetData));
			TestHandler(*BaseHandler, TEXT("Base handler"), Case, true);
			TestHandler(*EditorHandler, *EditorHandler->GetClass()->GetName(), Case, true);
		}

		for (const FCase& Case : EntityDropPath)
		{
			const bool bPasses = PlacementSubsystem->PassesPlacementRestrictions(Case.AssetData);
			AddInfo(FString::Printf(TEXT("%s %s the placement restrictions"), *Case.Name, bPasses ? TEXT("passes") : TEXT("fails")));
			if (!bRuled)
			{
				TestTrue(*FString::Printf(TEXT("Restriction: %s"), *Case.Name), bPasses);
			}
			TestHandler(*BaseHandler, TEXT("Base handler"), Case, bPasses);
		}

		// Pre-drop on the base handler only: the Fortnite override dereferences World after Super succeeds.
		TArray<AActor*> NewActors;
		TestEqual(TEXT("Base handler pre-drop: AStaticMeshActor class"),
			BaseHandler->PreDropObjectsAtCoordinates(0, 0, nullptr, nullptr, { AStaticMeshActor::StaticClass() }, NewActors), !bRuled);
		for (const FCase& Case : Accepted)
		{
			if (Case.Object)
			{
				TestTrue(*FString::Printf(TEXT("Base handler pre-drop: %s"), *Case.Name),
					BaseHandler->PreDropObjectsAtCoordinates(0, 0, nullptr, nullptr, { const_cast<UObject*>(Case.Object) }, NewActors));
			}
		}

		// Known factory (the TEDS placement-subsystem drop op passes it): actor factories are rejected.
		{
			const FAssetData& StaticMesh = NonSceneGraphMesh.AssetData;
			const TScriptInterface<IAssetFactoryInterface> MeshFactory = PlacementSubsystem->FindAssetFactoryFromAssetData(StaticMesh);
			if (TestTrue(TEXT("Static Mesh has a placement factory"), MeshFactory.GetObject() != nullptr))
			{
				TestEqual(*FString::Printf(TEXT("Restriction with factory %s"), *MeshFactory.GetObject()->GetClass()->GetName()),
					PlacementSubsystem->PassesPlacementRestrictions(StaticMesh, MeshFactory.GetObject()), !bRuled);
			}

			if (UE::EditorFeatureRulesTests::HasEntityPlugins())
			{
				const TScriptInterface<IAssetFactoryInterface> PrefabFactory = PlacementSubsystem->GetAssetFactoryFromFactoryClass(FSoftClassPath(PrefabEntityFactoryPath).ResolveClass());
				if (TestTrue(TEXT("BlueprintPrefabEntityPlacementFactory is registered"), PrefabFactory.GetObject() != nullptr))
				{
					TestTrue(TEXT("Restriction with BlueprintPrefabEntityPlacementFactory"),
						PlacementSubsystem->PassesPlacementRestrictions(MakeAssetData(TEXT("/Game/UE6DropTest/P_Test"), TEXT("/Script/Entity.EntityPrefab")), PrefabFactory.GetObject()));
				}
			}
		}
	});

	It(TEXT("rejects actor placement only while actor authoring is off"), [this]()
	{
		const UPlacementSubsystem* PlacementSubsystem = GEditor ? GEditor->GetEditorSubsystem<UPlacementSubsystem>() : nullptr;
		if (TestNotNull(TEXT("UPlacementSubsystem"), PlacementSubsystem))
		{
			TestEqual(TEXT("AStaticMeshActor class passes the placement restrictions"),
				PlacementSubsystem->PassesPlacementRestrictions(FAssetData(AStaticMeshActor::StaticClass())),
				UE::Editor::Features::IsActorAuthoringEnabled() || !UE::EditorFeatureRulesTests::HasEntityPlugins());
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
