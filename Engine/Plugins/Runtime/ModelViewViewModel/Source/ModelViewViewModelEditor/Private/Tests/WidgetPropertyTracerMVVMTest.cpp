// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "WidgetBlueprintEditorSubsystem.h"
#include "WidgetAnalysisMVVMTestFixtures.h"
#include "WidgetAnalysisMVVMTestFlags.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/UserWidgetVariantResolver.h"
#include "Blueprint/WidgetLayoutLibrary.h"
#include "Blueprint/WidgetTree.h"
#include "Components/SlateWrapperTypes.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/Widget.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "K2Node_CallFunction.h"
#include "K2Node_Event.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet/KismetTextLibrary.h"
#include "Misc/AutomationTest.h"
#include "MVVMBlueprintFunctionReference.h"
#include "MVVMBlueprintPin.h"
#include "MVVMBlueprintView.h"
#include "MVVMBlueprintViewBinding.h"
#include "MVVMEditorSubsystem.h"
#include "MVVMPropertyPath.h"
#include "MVVMViewModelBase.h"
#include "Types/MVVMFieldVariant.h"
#include "UObject/SoftObjectPath.h"
#include "WidgetBlueprint.h"

BEGIN_DEFINE_SPEC(
	FWidgetPropertyTracerMVVMTest,
	"System.Plugins.MVVM.WidgetAnalysis.PropertyTracer",
	WidgetAnalysisMVVMTest::Flags)

UWidgetBlueprint* TestBP = nullptr;
int32 TestCounter = 0;

/** Adds a self-context UK2Node_VariableGet for VariableName (a widget variable, or any other
 *  self-context member, e.g. a plain bool gate variable feeding a branch condition). */
UK2Node_VariableGet* AddSelfVariableGetNode(UEdGraph* Graph, FName VariableName);

/** Adds a UK2Node_VariableSet targeting Property; caller links a widget Get's value pin to its
 *  PN_Self pin to make it a traced write. */
UK2Node_VariableSet* AddVariableSetNode(UEdGraph* Graph, const FProperty* Property);

/** Adds a UK2Node_Event overriding EventFunctionName on OwnerClass (e.g. "PreConstruct",
 *  "Construct", "OnMouseButtonDown", all real UUserWidget override points), exec-wired by the
 *  caller via its PN_Then pin. */
UK2Node_Event* AddOverrideEventNode(UEdGraph* Graph, FName EventFunctionName, UClass* OwnerClass);

END_DEFINE_SPEC(FWidgetPropertyTracerMVVMTest)

UK2Node_VariableGet* FWidgetPropertyTracerMVVMTest::AddSelfVariableGetNode(UEdGraph* Graph, FName VariableName)
{
	UK2Node_VariableGet* VarGet = NewObject<UK2Node_VariableGet>(Graph);
	VarGet->VariableReference.SetSelfMember(VariableName);
	VarGet->CreateNewGuid();
	Graph->AddNode(VarGet, /*bUserAction=*/false, /*bSelectNewNode=*/false);
	VarGet->AllocateDefaultPins();
	return VarGet;
}

UK2Node_VariableSet* FWidgetPropertyTracerMVVMTest::AddVariableSetNode(UEdGraph* Graph, const FProperty* Property)
{
	UK2Node_VariableSet* VarSet = NewObject<UK2Node_VariableSet>(Graph);
	VarSet->VariableReference.SetFromField<FProperty>(Property, false);
	VarSet->CreateNewGuid();
	Graph->AddNode(VarSet, /*bUserAction=*/false, /*bSelectNewNode=*/false);
	VarSet->AllocateDefaultPins();
	return VarSet;
}

UK2Node_Event* FWidgetPropertyTracerMVVMTest::AddOverrideEventNode(UEdGraph* Graph, FName EventFunctionName, UClass* OwnerClass)
{
	UK2Node_Event* EventNode = NewObject<UK2Node_Event>(Graph);
	EventNode->EventReference.SetExternalMember(EventFunctionName, OwnerClass);
	EventNode->bOverrideFunction = true;
	EventNode->CreateNewGuid();
	Graph->AddNode(EventNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);
	EventNode->AllocateDefaultPins();
	return EventNode;
}

void FWidgetPropertyTracerMVVMTest::Define()
{
	// TraceWidgetPropertyOverrides
	Describe("TraceWidgetPropertyOverrides: Chains/Winners/Flags", [this]()
	{
		BeforeEach([this]()
		{
			WidgetAnalysisMVVMTest::RegisterTestMountPoint();
		});
		AfterEach([this]()
		{
			TestBP = nullptr;
			WidgetAnalysisMVVMTest::UnregisterTestMountPoint();
		});



















		It("reports MVVMBinding with ApplicationStatus=DeclaredButUnconfirmed for an enabled MVVM field binding and no Blueprint-graph write", [this]()
		{
			TestBP = WidgetAnalysisMVVMTest::MakeEmptyWidgetBlueprintForTest(TEXT("WBP_TracerFR4_"), TestCounter);
			UWidgetConnectionMapperTestWidget* Widget = TestBP->WidgetTree->ConstructWidget<UWidgetConnectionMapperTestWidget>(UWidgetConnectionMapperTestWidget::StaticClass(), TEXT("Solo"));
			TestBP->WidgetTree->RootWidget = Widget;

			UMVVMEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>() : nullptr;
			TestNotNull(TEXT("MVVM editor subsystem available"), Subsystem);
			if (!Subsystem)
			{
				return;
			}
			Subsystem->RequestView(TestBP);
			const FGuid ViewModelId = Subsystem->AddViewModel(TestBP, UWidgetConnectionMapperTestViewModel::StaticClass());

			FProperty* TestFieldProperty = UWidgetConnectionMapperTestViewModel::StaticClass()->FindPropertyByName(TEXT("TestField"));
			FProperty* IntDestinationProperty = UWidgetConnectionMapperTestWidget::StaticClass()->FindPropertyByName(TEXT("IntDestination"));
			TestNotNull(TEXT("TestField property exists"), TestFieldProperty);
			TestNotNull(TEXT("IntDestination property exists"), IntDestinationProperty);
			if (!TestFieldProperty || !IntDestinationProperty)
			{
				return;
			}

			FMVVMBlueprintViewBinding& Binding = Subsystem->AddBinding(TestBP);
			Binding.BindingType = EMVVMBindingMode::OneWayToDestination;
			Binding.SourcePath.SetViewModelId(ViewModelId);
			Binding.SourcePath.AppendPropertyPath(TestBP, UE::MVVM::FMVVMConstFieldVariant(TestFieldProperty));
			Binding.DestinationPath.SetWidgetName(TEXT("Solo"));
			Binding.DestinationPath.AppendPropertyPath(TestBP, UE::MVVM::FMVVMConstFieldVariant(IntDestinationProperty));

			const FWidgetPropertyOverrideResult Result = UWidgetBlueprintEditorSubsystem::Get()->TraceWidgetPropertyOverrides(TestBP, TEXT("IntDestination"));
			TestEqual(TEXT("one Chains row"), Result.Chains.Num(), 1);
			if (Result.Chains.Num() == 1)
			{
				TestEqual(TEXT("Source=MVVMBinding"), Result.Chains[0].Source, EWidgetPropertyAssignmentSource::MVVMBinding);
				TestEqual(TEXT("ApplicationStatus=DeclaredButUnconfirmed"), Result.Chains[0].ApplicationStatus, EWidgetPropertyApplicationStatus::DeclaredButUnconfirmed);
				TestTrue(TEXT("names the source ViewModel field"), Result.Chains[0].SourceDetail.Contains(TEXT("TestField")));
			}
		});

		It("reports the MVVMBinding a parent Widget Blueprint declares when tracing a child that has no View", [this]()
		{
			UMVVMEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>() : nullptr;
			TestNotNull(TEXT("MVVM editor subsystem available"), Subsystem);
			if (!Subsystem)
			{
				return;
			}

			UWidgetBlueprint* ParentBP = WidgetAnalysisMVVMTest::MakeEmptyWidgetBlueprintForTest(TEXT("WBP_TracerParent_"), TestCounter);
			UWidgetConnectionMapperTestWidget* Widget = ParentBP->WidgetTree->ConstructWidget<UWidgetConnectionMapperTestWidget>(UWidgetConnectionMapperTestWidget::StaticClass(), TEXT("Solo"));
			ParentBP->WidgetTree->RootWidget = Widget;
			Subsystem->RequestView(ParentBP);
			const FGuid ViewModelId = Subsystem->AddViewModel(ParentBP, UWidgetConnectionMapperTestViewModel::StaticClass());

			FProperty* TestFieldProperty = UWidgetConnectionMapperTestViewModel::StaticClass()->FindPropertyByName(TEXT("TestField"));
			FProperty* IntDestinationProperty = UWidgetConnectionMapperTestWidget::StaticClass()->FindPropertyByName(TEXT("IntDestination"));
			TestNotNull(TEXT("TestField property exists"), TestFieldProperty);
			TestNotNull(TEXT("IntDestination property exists"), IntDestinationProperty);
			if (!TestFieldProperty || !IntDestinationProperty)
			{
				return;
			}

			FMVVMBlueprintViewBinding& Binding = Subsystem->AddBinding(ParentBP);
			Binding.BindingType = EMVVMBindingMode::OneWayToDestination;
			Binding.SourcePath.SetViewModelId(ViewModelId);
			Binding.SourcePath.AppendPropertyPath(ParentBP, UE::MVVM::FMVVMConstFieldVariant(TestFieldProperty));
			Binding.DestinationPath.SetWidgetName(TEXT("Solo"));
			Binding.DestinationPath.AppendPropertyPath(ParentBP, UE::MVVM::FMVVMConstFieldVariant(IntDestinationProperty));

			FKismetEditorUtilities::CompileBlueprint(ParentBP, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
			TestNotNull(TEXT("parent generated class"), ParentBP->GeneratedClass.Get());
			if (!ParentBP->GeneratedClass)
			{
				return;
			}

			const FString ChildName = FString::Printf(TEXT("WBP_TracerChild_%d"), TestCounter++);
			UPackage* ChildPackage = CreatePackage(*(WidgetAnalysisMVVMTest::TestMountPoint / ChildName));
			TestBP = UWidgetBlueprintEditorSubsystem::CreateWidgetBlueprint(
				ChildPackage, FName(*ChildName), BPTYPE_Normal,
				TSubclassOf<UUserWidget>(ParentBP->GeneratedClass.Get()), nullptr, NAME_None, /*bRegisterAndCompile=*/false);
			TestNotNull(TEXT("child widget blueprint"), TestBP);
			if (!TestBP)
			{
				return;
			}

			const FWidgetPropertyOverrideResult Result = UWidgetBlueprintEditorSubsystem::Get()->TraceWidgetPropertyOverrides(TestBP, TEXT("IntDestination"));
			const FWidgetPropertyOverrideEntry* BindingEntry = Result.Chains.FindByPredicate([](const FWidgetPropertyOverrideEntry& Entry)
			{
				return Entry.Source == EWidgetPropertyAssignmentSource::MVVMBinding;
			});
			TestNotNull(TEXT("MVVMBinding row from the parent's View"), BindingEntry);
			if (BindingEntry)
			{
				TestTrue(TEXT("names the source ViewModel field"), BindingEntry->SourceDetail.Contains(TEXT("TestField")));
			}
		});

		It("names the ViewModel field an MVVM binding reads through a conversion function", [this]()
		{
			TestBP = WidgetAnalysisMVVMTest::MakeEmptyWidgetBlueprintForTest(TEXT("WBP_TracerFR4_"), TestCounter);
			UWidgetConnectionMapperTestWidget* Widget = TestBP->WidgetTree->ConstructWidget<UWidgetConnectionMapperTestWidget>(UWidgetConnectionMapperTestWidget::StaticClass(), TEXT("Solo"));
			TestBP->WidgetTree->RootWidget = Widget;

			UMVVMEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>() : nullptr;
			TestNotNull(TEXT("MVVM editor subsystem available"), Subsystem);
			if (!Subsystem)
			{
				return;
			}
			Subsystem->RequestView(TestBP);
			const FGuid ViewModelId = Subsystem->AddViewModel(TestBP, UWidgetConnectionMapperTestViewModel::StaticClass());

			FProperty* TestFieldProperty = UWidgetConnectionMapperTestViewModel::StaticClass()->FindPropertyByName(TEXT("TestField"));
			FProperty* TextDestinationProperty = UWidgetConnectionMapperTestWidget::StaticClass()->FindPropertyByName(TEXT("TextDestination"));
			const UFunction* ConversionFunction = UKismetTextLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetTextLibrary, Conv_IntToText));
			TestNotNull(TEXT("TestField property exists"), TestFieldProperty);
			TestNotNull(TEXT("TextDestination property exists"), TextDestinationProperty);
			TestNotNull(TEXT("Conv_IntToText exists"), ConversionFunction);
			if (!TestFieldProperty || !TextDestinationProperty || !ConversionFunction)
			{
				return;
			}

			FMVVMBlueprintViewBinding& Binding = Subsystem->AddBinding(TestBP);
			Binding.BindingType = EMVVMBindingMode::OneWayToDestination;
			Binding.DestinationPath.SetWidgetName(TEXT("Solo"));
			Binding.DestinationPath.AppendPropertyPath(TestBP, UE::MVVM::FMVVMConstFieldVariant(TextDestinationProperty));
			Subsystem->SetSourceToDestinationConversionFunction(TestBP, Binding, FMVVMBlueprintFunctionReference(TestBP, ConversionFunction));
			FMVVMBlueprintPropertyPath TestFieldPath;
			TestFieldPath.SetViewModelId(ViewModelId);
			TestFieldPath.AppendPropertyPath(TestBP, UE::MVVM::FMVVMConstFieldVariant(TestFieldProperty));
			const FName ValuePinName(TEXT("Value"));
			Subsystem->SetPathForConversionFunctionArgument(TestBP, Binding, FMVVMBlueprintPinId(MakeArrayView(&ValuePinName, 1)), TestFieldPath, /*bSourceToDestination=*/true);

			const FWidgetPropertyOverrideResult Result = UWidgetBlueprintEditorSubsystem::Get()->TraceWidgetPropertyOverrides(TestBP, TEXT("TextDestination"));
			TestEqual(TEXT("one Chains row"), Result.Chains.Num(), 1);
			if (Result.Chains.Num() == 1)
			{
				TestEqual(TEXT("Source=MVVMBinding"), Result.Chains[0].Source, EWidgetPropertyAssignmentSource::MVVMBinding);
				TestTrue(TEXT("names the source ViewModel field"), Result.Chains[0].SourceDetail.Contains(TEXT("TestField")));
			}
		});

		It("still reports an enabled MVVMBinding row alongside a coexisting ConstructSetter write, ordered and flagged Conflict rather than Redundant", [this]()
		{
			TestBP = WidgetAnalysisMVVMTest::MakeEmptyWidgetBlueprintForTest(TEXT("WBP_TracerFR4_"), TestCounter);
			UWidgetConnectionMapperTestWidget* Widget = TestBP->WidgetTree->ConstructWidget<UWidgetConnectionMapperTestWidget>(UWidgetConnectionMapperTestWidget::StaticClass(), TEXT("Solo"));
			TestBP->WidgetTree->RootWidget = Widget;
			Widget->bIsVariable = true;
			FKismetEditorUtilities::CompileBlueprint(TestBP);

			UMVVMEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>() : nullptr;
			TestNotNull(TEXT("MVVM editor subsystem available"), Subsystem);
			if (!Subsystem)
			{
				return;
			}
			Subsystem->RequestView(TestBP);
			const FGuid ViewModelId = Subsystem->AddViewModel(TestBP, UWidgetConnectionMapperTestViewModel::StaticClass());

			FProperty* TestFieldProperty = UWidgetConnectionMapperTestViewModel::StaticClass()->FindPropertyByName(TEXT("TestField"));
			FProperty* IntDestinationProperty = UWidgetConnectionMapperTestWidget::StaticClass()->FindPropertyByName(TEXT("IntDestination"));
			TestNotNull(TEXT("TestField property exists"), TestFieldProperty);
			TestNotNull(TEXT("IntDestination property exists"), IntDestinationProperty);
			if (!TestFieldProperty || !IntDestinationProperty)
			{
				return;
			}

			FMVVMBlueprintViewBinding& Binding = Subsystem->AddBinding(TestBP);
			Binding.BindingType = EMVVMBindingMode::OneWayToDestination;
			Binding.SourcePath.SetViewModelId(ViewModelId);
			Binding.SourcePath.AppendPropertyPath(TestBP, UE::MVVM::FMVVMConstFieldVariant(TestFieldProperty));
			Binding.DestinationPath.SetWidgetName(TEXT("Solo"));
			Binding.DestinationPath.AppendPropertyPath(TestBP, UE::MVVM::FMVVMConstFieldVariant(IntDestinationProperty));

			UEdGraph* EventGraph = TestBP->UbergraphPages.Num() > 0 ? ToRawPtr(TestBP->UbergraphPages[0]) : nullptr;
			TestNotNull(TEXT("EventGraph"), EventGraph);
			if (!EventGraph)
			{
				return;
			}

			UK2Node_VariableGet* WidgetGet = AddSelfVariableGetNode(EventGraph, TEXT("Solo"));
			UK2Node_VariableSet* VarSet = AddVariableSetNode(EventGraph, IntDestinationProperty);
			VarSet->FindPin(UEdGraphSchema_K2::PN_Self)->MakeLinkTo(WidgetGet->GetValuePin());
			UK2Node_Event* ConstructEvent = AddOverrideEventNode(EventGraph, TEXT("Construct"), UUserWidget::StaticClass());
			ConstructEvent->FindPin(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(VarSet->FindPin(UEdGraphSchema_K2::PN_Execute));

			const FWidgetPropertyOverrideResult Result = UWidgetBlueprintEditorSubsystem::Get()->TraceWidgetPropertyOverrides(TestBP, TEXT("IntDestination"));
			TestEqual(TEXT("two Chains rows: the graph write and the MVVM binding, neither dropping the other"), Result.Chains.Num(), 2);
			if (Result.Chains.Num() == 2)
			{
				TestEqual(TEXT("Order 0 is the ConstructSetter write"), Result.Chains[0].Source, EWidgetPropertyAssignmentSource::ConstructSetter);
				TestEqual(TEXT("Order 0 Applied"), Result.Chains[0].ApplicationStatus, EWidgetPropertyApplicationStatus::Applied);
				TestEqual(TEXT("Order 1 is the MVVM binding"), Result.Chains[1].Source, EWidgetPropertyAssignmentSource::MVVMBinding);
				TestEqual(TEXT("Order 1 DeclaredButUnconfirmed"), Result.Chains[1].ApplicationStatus, EWidgetPropertyApplicationStatus::DeclaredButUnconfirmed);
			}

			TestEqual(TEXT("one Winner"), Result.Winners.Num(), 1);
			if (Result.Winners.Num() == 1)
			{
				TestTrue(TEXT("bCertain, since the ConstructSetter write is the certain Winner"), Result.Winners[0].bCertain);
				TestEqual(TEXT("winning source is the ConstructSetter write"), Result.Winners[0].WinningSource, EWidgetPropertyAssignmentSource::ConstructSetter);
			}

			TestEqual(TEXT("one Flags row: the MVVM binding, since it comes after the winner"), Result.Flags.Num(), 1);
			if (Result.Flags.Num() == 1)
			{
				TestEqual(TEXT("Conflict, not Redundant, since the MVVM binding could still silently override the winner"), Result.Flags[0].Kind, EWidgetPropertyOverrideFlagKind::Conflict);
			}
		});

		It("flags a disabled MVVM binding's Conflict row as statically inert rather than claiming genuine runtime uncertainty", [this]()
		{
			TestBP = WidgetAnalysisMVVMTest::MakeEmptyWidgetBlueprintForTest(TEXT("WBP_TracerFR4_"), TestCounter);
			UWidgetConnectionMapperTestWidget* Widget = TestBP->WidgetTree->ConstructWidget<UWidgetConnectionMapperTestWidget>(UWidgetConnectionMapperTestWidget::StaticClass(), TEXT("Solo"));
			TestBP->WidgetTree->RootWidget = Widget;
			Widget->bIsVariable = true;
			FKismetEditorUtilities::CompileBlueprint(TestBP);

			UMVVMEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UMVVMEditorSubsystem>() : nullptr;
			TestNotNull(TEXT("MVVM editor subsystem available"), Subsystem);
			if (!Subsystem)
			{
				return;
			}
			Subsystem->RequestView(TestBP);
			const FGuid ViewModelId = Subsystem->AddViewModel(TestBP, UWidgetConnectionMapperTestViewModel::StaticClass());

			FProperty* TestFieldProperty = UWidgetConnectionMapperTestViewModel::StaticClass()->FindPropertyByName(TEXT("TestField"));
			FProperty* IntDestinationProperty = UWidgetConnectionMapperTestWidget::StaticClass()->FindPropertyByName(TEXT("IntDestination"));
			TestNotNull(TEXT("TestField property exists"), TestFieldProperty);
			TestNotNull(TEXT("IntDestination property exists"), IntDestinationProperty);
			if (!TestFieldProperty || !IntDestinationProperty)
			{
				return;
			}

			FMVVMBlueprintViewBinding& Binding = Subsystem->AddBinding(TestBP);
			Binding.BindingType = EMVVMBindingMode::OneWayToDestination;
			Binding.SourcePath.SetViewModelId(ViewModelId);
			Binding.SourcePath.AppendPropertyPath(TestBP, UE::MVVM::FMVVMConstFieldVariant(TestFieldProperty));
			Binding.DestinationPath.SetWidgetName(TEXT("Solo"));
			Binding.DestinationPath.AppendPropertyPath(TestBP, UE::MVVM::FMVVMConstFieldVariant(IntDestinationProperty));
			Binding.bEnabled = false;

			UEdGraph* EventGraph = TestBP->UbergraphPages.Num() > 0 ? ToRawPtr(TestBP->UbergraphPages[0]) : nullptr;
			TestNotNull(TEXT("EventGraph"), EventGraph);
			if (!EventGraph)
			{
				return;
			}

			UK2Node_VariableGet* WidgetGet = AddSelfVariableGetNode(EventGraph, TEXT("Solo"));
			UK2Node_VariableSet* VarSet = AddVariableSetNode(EventGraph, IntDestinationProperty);
			VarSet->FindPin(UEdGraphSchema_K2::PN_Self)->MakeLinkTo(WidgetGet->GetValuePin());
			UK2Node_Event* ConstructEvent = AddOverrideEventNode(EventGraph, TEXT("Construct"), UUserWidget::StaticClass());
			ConstructEvent->FindPin(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(VarSet->FindPin(UEdGraphSchema_K2::PN_Execute));

			const FWidgetPropertyOverrideResult Result = UWidgetBlueprintEditorSubsystem::Get()->TraceWidgetPropertyOverrides(TestBP, TEXT("IntDestination"));
			TestEqual(TEXT("two Chains rows"), Result.Chains.Num(), 2);
			if (Result.Chains.Num() == 2)
			{
				TestEqual(TEXT("Order 1 is the disabled MVVM binding"), Result.Chains[1].Source, EWidgetPropertyAssignmentSource::MVVMBinding);
				TestEqual(TEXT("Order 1 KnownNotApplied"), Result.Chains[1].ApplicationStatus, EWidgetPropertyApplicationStatus::KnownNotApplied);
			}

			TestEqual(TEXT("one Winner, certain"), Result.Winners.Num(), 1);
			if (Result.Winners.Num() == 1)
			{
				TestTrue(TEXT("bCertain, since the ConstructSetter write is the certain Winner"), Result.Winners[0].bCertain);
			}

			TestEqual(TEXT("one Flags row for the disabled binding"), Result.Flags.Num(), 1);
			if (Result.Flags.Num() == 1)
			{
				TestTrue(TEXT("recommendation says no action needed, not that it might silently override the winner"),
					Result.Flags[0].Recommendation.Contains(TEXT("No action needed")));
				TestFalse(TEXT("recommendation does not ask the caller to confirm a runtime push that can't happen"),
					Result.Flags[0].Recommendation.Contains(TEXT("actually populated and pushes a value at runtime")));
			}
		});


	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
