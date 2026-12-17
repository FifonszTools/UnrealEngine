// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Entity.h"
#include "IDetailTreeNode.h"
#include "IPropertyRowGenerator.h"
#include "LevelEntity.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "SceneGraphUtil.h"
#include "ScopedTransaction.h"
#include "SphereLightEntityComponent.h"
#include "TickableEditorObject.h"
#include "UObject/PropertyAccessUtil.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UnrealType.h"
#include "VerseVM/VVMNames.h"

namespace UE::EntityComponentOptionalRowRefreshSpec
{
	TSharedPtr<IPropertyHandle> FindDisplayedPropertyHandle(
		const IPropertyRowGenerator& RowGenerator,
		const FName ExpectedPropertyName)
	{
		TArray<TSharedRef<IDetailTreeNode>> Stack = RowGenerator.GetRootTreeNodes();
		while (!Stack.IsEmpty())
		{
			const TSharedRef<IDetailTreeNode> Node = Stack.Pop(EAllowShrinking::No);
			if (const TSharedPtr<IPropertyHandle> Handle = Node->CreatePropertyHandle(); Handle.IsValid())
			{
				const FProperty* Property = Handle->GetProperty();
				const FOptionalProperty* OwnerOptional = Property != nullptr ? Property->GetOwner<FOptionalProperty>() : nullptr;
				if ((Property != nullptr && Property->GetFName() == ExpectedPropertyName)
					|| (OwnerOptional != nullptr && OwnerOptional->GetFName() == ExpectedPropertyName))
				{
					return Handle;
				}
			}

			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children);
			Stack.Append(Children);
		}

		return nullptr;
	}

	void TickDetailsPanel()
	{
		// Drain any prior ChildrenRebuilt flag and then process pending RequestRebuildChildren.
		FTickableEditorObject::TickObjects(0.0f);
		FTickableEditorObject::TickObjects(0.0f);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FEntityComponentOptionalRowRefreshTest,
	"Editor.EntityFramework.ComponentDetails.OptionalPropertyRefresh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityComponentOptionalRowRefreshTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityComponentOptionalRowRefreshSpec;

	if (!TestNotNull(TEXT("GEngine available"), GEngine) || !TestNotNull(TEXT("GEditor available"), GEditor))
	{
		return false;
	}

	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Editor);
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, /*bInformEngineOfWorld*/ false);
	WorldContext.SetCurrentWorld(World);

	ON_SCOPE_EXIT
	{
		GEditor->ResetTransaction(FText::FromString(TEXT("OptionalPropertyRefresh teardown")));
		if (World != nullptr)
		{
			World->DestroyWorld(/*bInformEngineOfWorld*/ false);
			GEngine->DestroyWorldContext(World);
		}
	};

	if (!TestNotNull(TEXT("Editor world created"), World) || !TestNotNull(TEXT("Persistent level exists"), World->PersistentLevel.Get()))
	{
		return false;
	}

	ALevelEntity* LevelEntityActor = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);
	if (!TestNotNull(TEXT("Level entity actor created"), LevelEntityActor))
	{
		return false;
	}

	UE::SceneGraphUtil::FCreateEntityParams EntityParams(World, verse::entity::StaticClass());
	EntityParams.ParentEntity = LevelEntityActor->GetLevelEntity();
	verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(EntityParams);
	if (!TestNotNull(TEXT("Entity created"), Entity))
	{
		return false;
	}

	verse::sphere_light_component* Light = Entity->GetOrCreateComponentByType<verse::sphere_light_component>();
	if (!TestNotNull(TEXT("Sphere light component created"), Light))
	{
		return false;
	}

	Light->SetFlags(RF_Transactional);
	Light->SetAttenuationRadius(Eaccessor{}, TOptional<double>());

	const FName AttenuationPropertyName = ::Verse::Names::VersePropToUEFName(TEXT("_AttenuationRadius"));
	FProperty* AttenuationProperty = Light->GetClass()->FindPropertyByName(AttenuationPropertyName);
	if (!TestNotNull(TEXT("_AttenuationRadius property resolved"), AttenuationProperty))
	{
		return false;
	}

	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	const TSharedRef<IPropertyRowGenerator> RowGenerator = PropertyModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	RowGenerator->SetObjects({ Light });
	TickDetailsPanel();

	// Unset optional displays the FOptionalProperty ("Set to Value") row
	TSharedPtr<IPropertyHandle> DisplayedHandle = FindDisplayedPropertyHandle(*RowGenerator, AttenuationPropertyName);
	if (!TestTrue(TEXT("Unset optional row is present"), DisplayedHandle.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Unset optional displays FOptionalProperty row"),
		DisplayedHandle->GetProperty() != nullptr && DisplayedHandle->GetProperty()->IsA<FOptionalProperty>());

	// External property write (matching ITF manipulator accessors) sets the optional inside a transaction
	{
		FScopedTransaction Transaction(FText::FromString(TEXT("Set Attenuation Radius")));
		Light->Modify();

		const TOptional<double> NewRadius(450.0);
		const EPropertyAccessResultFlags WriteResult = PropertyAccessUtil::SetPropertyValue_InContainer(
			AttenuationProperty,
			Light,
			/*InArchetypeInstContainerData*/ {},
			AttenuationProperty,
			&NewRadius,
			INDEX_NONE,
			PropertyAccessUtil::EditorReadOnlyFlags,
			/*bOwnerIsTemplate*/ false,
			[AttenuationProperty, Light]()
			{
				return PropertyAccessUtil::BuildBasicChangeNotify(
					AttenuationProperty,
					Light,
					EPropertyAccessChangeNotifyMode::Default,
					EPropertyChangeType::ValueSet);
			});
		TestEqual(TEXT("External optional write succeeded"), WriteResult, EPropertyAccessResultFlags::Success);
	}

	TickDetailsPanel();

	DisplayedHandle = FindDisplayedPropertyHandle(*RowGenerator, AttenuationPropertyName);
	if (!TestTrue(TEXT("Set optional row is present after external write"), DisplayedHandle.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Set optional rebuilt into inner FDoubleProperty value row"),
		DisplayedHandle->GetProperty() != nullptr && DisplayedHandle->GetProperty()->IsA<FDoubleProperty>());

	double DisplayedRadius = 0.0;
	TestEqual(TEXT("Inner value handle reads the set value"), DisplayedHandle->GetValue(DisplayedRadius), FPropertyAccess::Success);
	TestTrue(TEXT("Displayed value matches 450.0"), FMath::IsNearlyEqual(DisplayedRadius, 450.0, 1e-4));

	// Undo transitions Set -> Unset and must rebuild back to the FOptionalProperty ("Set to Value") row
	TestTrue(TEXT("Undo succeeded"), GEditor->UndoTransaction());
	TickDetailsPanel();

	DisplayedHandle = FindDisplayedPropertyHandle(*RowGenerator, AttenuationPropertyName);
	if (!TestTrue(TEXT("Undone optional row is present"), DisplayedHandle.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Undone optional rebuilt back to FOptionalProperty row"),
		DisplayedHandle->GetProperty() != nullptr && DisplayedHandle->GetProperty()->IsA<FOptionalProperty>());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
