// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "UMGEditorTestFlags.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "Blueprint/WidgetTree.h"
#include "BlueprintEditorLibrary.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "UObject/ObjectSaveContext.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintEditorSubsystem.h"

namespace UE::UMGEditor::Tests::PreSavePrivate
{
	static const FName AddedWidgetName("AddedAfterCompile");

	/** Creates and compiles a widget blueprint, then adds a widget to it without compiling it again. */
	static UWidgetBlueprint* CreateWidgetBlueprintEditedAfterCompile(UWidgetBlueprintEditorSubsystem& Subsystem, const TCHAR* AssetName)
	{
		UWidgetBlueprint* Blueprint = Subsystem.CreateWidgetBlueprint(UE::UMGEditor::Tests::TestMountPoint, AssetName, UUserWidget::StaticClass());
		if (Blueprint == nullptr)
		{
			return nullptr;
		}
		const FUMGWidgetInfo Root = Subsystem.CreateAndAddWidget(Blueprint, UVerticalBox::StaticClass(), TEXT("Root"));
		UBlueprintEditorLibrary::CompileBlueprint(Blueprint);
		Subsystem.CreateAndAddWidget(Blueprint, UTextBlock::StaticClass(), AddedWidgetName.ToString(), Root.Widget);
		return Blueprint;
	}
}

BEGIN_DEFINE_SPEC(FWidgetBlueprintSpec_PreSave,
	"Editor.UMG.WidgetBlueprint.PreSave", UE::UMGEditor::Tests::Flags)
END_DEFINE_SPEC(FWidgetBlueprintSpec_PreSave)

void FWidgetBlueprintSpec_PreSave::Define()
{
	using namespace UE::UMGEditor::Tests::PreSavePrivate;

	BeforeAll([this]()
	{
		UE::UMGEditor::Tests::RegisterTestMountPoint();
	});

	AfterAll([this]()
	{
		UE::UMGEditor::Tests::UnregisterTestMountPoint();
	});

	It("rebuilds the widget tree of the generated class when a blueprint is saved without a compile", [this]()
	{
		UWidgetBlueprintEditorSubsystem* Subsystem = UWidgetBlueprintEditorSubsystem::Get();
		if (!TestNotNull(TEXT("widget blueprint editor subsystem"), Subsystem))
		{
			return;
		}
		UWidgetBlueprint* Blueprint = CreateWidgetBlueprintEditedAfterCompile(*Subsystem, TEXT("WBP_PreSaveRebuildsTree"));
		if (!TestNotNull(TEXT("widget blueprint"), Blueprint))
		{
			return;
		}
		const UWidgetBlueprintGeneratedClass* Class = Cast<UWidgetBlueprintGeneratedClass>(Blueprint->GeneratedClass);
		if (!TestNotNull(TEXT("generated class"), Class) || !TestNotNull(TEXT("widget tree before the save"), Class->GetWidgetTreeArchetype()))
		{
			return;
		}
		TestNull(TEXT("added widget in the generated class before the save"), Class->GetWidgetTreeArchetype()->FindWidget(AddedWidgetName));

		FObjectSaveContextData SaveContextData;
		Blueprint->PreSave(FObjectPreSaveContext(SaveContextData));

		if (TestNotNull(TEXT("widget tree after the save"), Class->GetWidgetTreeArchetype()))
		{
			TestNotNull(TEXT("added widget in the generated class after the save"), Class->GetWidgetTreeArchetype()->FindWidget(AddedWidgetName));
		}
	});

	// A loading thread may be compiling a child blueprint against the generated class while a cook saves it.
	It("leaves the generated class untouched when the save is a cook save", [this]()
	{
		UWidgetBlueprintEditorSubsystem* Subsystem = UWidgetBlueprintEditorSubsystem::Get();
		if (!TestNotNull(TEXT("widget blueprint editor subsystem"), Subsystem))
		{
			return;
		}
		UWidgetBlueprint* Blueprint = CreateWidgetBlueprintEditedAfterCompile(*Subsystem, TEXT("WBP_PreSaveCookLeavesTree"));
		if (!TestNotNull(TEXT("widget blueprint"), Blueprint))
		{
			return;
		}
		const UWidgetBlueprintGeneratedClass* Class = Cast<UWidgetBlueprintGeneratedClass>(Blueprint->GeneratedClass);
		if (!TestNotNull(TEXT("generated class"), Class))
		{
			return;
		}
		const UWidgetTree* TreeBeforeSave = Class->GetWidgetTreeArchetype();
		if (!TestNotNull(TEXT("widget tree before the save"), TreeBeforeSave))
		{
			return;
		}
		const EObjectFlags FlagsBeforeSave = TreeBeforeSave->GetFlags();

		FObjectSaveContextData SaveContextData;
		SaveContextData.TargetPlatform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
		if (!TestNotNull(TEXT("running target platform"), SaveContextData.TargetPlatform))
		{
			return;
		}
		Blueprint->PreSave(FObjectPreSaveContext(SaveContextData));

		TestTrue(TEXT("the generated class has the same widget tree after the save"), Class->GetWidgetTreeArchetype() == TreeBeforeSave);
		TestTrue(TEXT("the widget tree is still inside the generated class"), TreeBeforeSave->GetOuter() == Class);
		TestEqual(TEXT("flags of the widget tree"), static_cast<uint32>(TreeBeforeSave->GetFlags()), static_cast<uint32>(FlagsBeforeSave));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
