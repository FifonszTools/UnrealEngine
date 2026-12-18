// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "UMGEditorTestFlags.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "BlueprintEditorLibrary.h"
#include "Components/NamedSlot.h"
#include "Components/VerticalBox.h"
#include "Misc/ScopeExit.h"
#include "UObject/Package.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintEditorSubsystem.h"

namespace UE::UMGEditor::Tests::CookedParentPrivate
{
	static const FName SlotName("Slot_Main");
	static const FName InstanceOnlySlotName("Slot_InstanceOnly");
}

BEGIN_DEFINE_SPEC(FWidgetBlueprintCompilerSpec_CookedParentNamedSlots,
	"Editor.UMG.WidgetBlueprint.Compiler.CookedParentNamedSlots", UE::UMGEditor::Tests::Flags)
END_DEFINE_SPEC(FWidgetBlueprintCompilerSpec_CookedParentNamedSlots)

void FWidgetBlueprintCompilerSpec_CookedParentNamedSlots::Define()
{
	using namespace UE::UMGEditor::Tests::CookedParentPrivate;

	BeforeAll([this]()
	{
		UE::UMGEditor::Tests::RegisterTestMountPoint();
	});

	AfterAll([this]()
	{
		UE::UMGEditor::Tests::UnregisterTestMountPoint();
	});

	It("inherits the named slots of a parent whose source blueprint is not available because it is cooked", [this]()
	{
		UWidgetBlueprintEditorSubsystem* Subsystem = UWidgetBlueprintEditorSubsystem::Get();
		if (!TestNotNull(TEXT("widget blueprint editor subsystem"), Subsystem))
		{
			return;
		}

		UWidgetBlueprint* ParentBlueprint = Subsystem->CreateWidgetBlueprint(UE::UMGEditor::Tests::TestMountPoint, TEXT("WBP_CookedParent"), UUserWidget::StaticClass());
		if (!TestNotNull(TEXT("parent blueprint"), ParentBlueprint))
		{
			return;
		}
		const FUMGWidgetInfo Root = Subsystem->CreateAndAddWidget(ParentBlueprint, UVerticalBox::StaticClass(), TEXT("SlotHostRoot"));
		Subsystem->CreateAndAddWidget(ParentBlueprint, UNamedSlot::StaticClass(), SlotName.ToString(), Root.Widget);
		UNamedSlot* InstanceOnlySlot = Cast<UNamedSlot>(Subsystem->CreateAndAddWidget(ParentBlueprint, UNamedSlot::StaticClass(), InstanceOnlySlotName.ToString(), Root.Widget).Widget);
		if (!TestNotNull(TEXT("instance-only named slot"), InstanceOnlySlot))
		{
			return;
		}
		InstanceOnlySlot->bExposeOnInstanceOnly = true;
		UBlueprintEditorLibrary::CompileBlueprint(ParentBlueprint);

		UWidgetBlueprintGeneratedClass* ParentClass = Cast<UWidgetBlueprintGeneratedClass>(ParentBlueprint->GeneratedClass);
		if (!TestNotNull(TEXT("parent generated class"), ParentClass))
		{
			return;
		}

		UWidgetBlueprint* ChildBlueprint = Subsystem->CreateWidgetBlueprint(UE::UMGEditor::Tests::TestMountPoint, TEXT("WBP_ChildOfCooked"), ParentClass);
		if (!TestNotNull(TEXT("child blueprint"), ChildBlueprint))
		{
			return;
		}

		{
			// Simulate the cooked editor: a cooked widget class has no ClassGeneratedBy and lives in a cooked package.
			UPackage* ParentPackage = ParentClass->GetPackage();
			ParentClass->ClassGeneratedBy = nullptr;
			ParentPackage->SetPackageFlags(PKG_Cooked);
			ON_SCOPE_EXIT
			{
				ParentPackage->ClearPackageFlags(PKG_Cooked);
				ParentClass->ClassGeneratedBy = ParentBlueprint;
			};

			UBlueprintEditorLibrary::CompileBlueprint(ChildBlueprint);

			const UWidgetBlueprintGeneratedClass* ChildClass = Cast<UWidgetBlueprintGeneratedClass>(ChildBlueprint->GeneratedClass);
			if (TestNotNull(TEXT("child generated class"), ChildClass))
			{
				TestTrue(TEXT("child NamedSlots has the parent's slot"), ChildClass->NamedSlots.Contains(SlotName));
				TestTrue(TEXT("child NamedSlots has the parent's instance-only slot"), ChildClass->NamedSlots.Contains(InstanceOnlySlotName));
				TestTrue(TEXT("child InstanceNamedSlots has the parent's open slot"), ChildClass->InstanceNamedSlots.Contains(SlotName));
				TestTrue(TEXT("child InstanceNamedSlots has the parent's instance-only slot"), ChildClass->InstanceNamedSlots.Contains(InstanceOnlySlotName));
				TestTrue(TEXT("child AvailableNamedSlots has the parent's open slot"), ChildClass->AvailableNamedSlots.Contains(SlotName));
				TestFalse(TEXT("child AvailableNamedSlots excludes the instance-only slot"), ChildClass->AvailableNamedSlots.Contains(InstanceOnlySlotName));
			}
		}

		// Compiled against the uncooked parent again so the sandbox teardown reinstances a normal parent/child pair.
		UBlueprintEditorLibrary::CompileBlueprint(ChildBlueprint);
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
