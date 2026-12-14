// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraphSchema_K2.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Misc/AutomationTest.h"
#include "ScopedTransaction.h"
#include "Tests/MVVMTestBlueprintFixture.h"
#include "UObject/MetaData.h"
#include "UObject/UObjectHash.h"

#if WITH_AUTOMATION_WORKER && WITH_METADATA

namespace UE::MVVM::Private::GeneratedSetterMetaDataTest
{

static const TCHAR* GeneratedSetterPrefix = TEXT("__Setter_");
static const FName FieldNotifyVariableName = TEXT("FieldNotifyValue");

FString FindGeneratedSetterFunctions(const UClass* Class, int32& OutCount)
{
	TArray<FString> Names;
	for (TFieldIterator<UFunction> It(Class, EFieldIteratorFlags::ExcludeSuper); It; ++It)
	{
		if (It->GetName().StartsWith(GeneratedSetterPrefix))
		{
			Names.Add(It->GetName());
		}
	}
	Names.Sort();
	OutCount = Names.Num();
	return FString::Join(Names, TEXT(", "));
}

/** Generated __Setter_ graphs owned by the Blueprint, with the Kismet compiler copies of them (named <Graph>_MERGED). */
TArray<FString> FindGeneratedSetterGraphs(const UBlueprint* Blueprint)
{
	TArray<FString> Result;
	ForEachObjectWithOuter(Blueprint, [&Result](UObject* Object)
	{
		if (Object->IsA<UEdGraph>() && Object->GetName().StartsWith(GeneratedSetterPrefix))
		{
			Result.Add(Object->GetName());
		}
	}, EGetObjectsFlags::None);
	return Result;
}

/** The ViewModel bound to a FieldNotify variable defined in the Widget Blueprint (what a Verse field is), in a package of its own. */
struct FFieldNotifyBindingFixture : FTransientMVVMBlueprintFixture
{
	TArray<FSoftObjectPath> FindLiveDefaultGraphNodeKeys() const
	{
		TArray<FSoftObjectPath> Result;
		for (const TPair<FSoftObjectPath, TMap<FName, FString>>& Entry : Package->GetMetaData().ObjectMetaDataMap)
		{
			if (Entry.Value.Contains(FNodeMetadata::DefaultGraphNode) && Entry.Key.ResolveObject() != nullptr)
			{
				Result.Add(Entry.Key);
			}
		}
		return Result;
	}

	bool TryInitializeWithFieldNotifyBinding(FAutomationTestBase& Test, const TCHAR* FixtureName)
	{
		// Package metadata is keyed by object path, so the widget needs its own package rather than the shared transient package.
		Package = CreatePackage(*FString::Printf(TEXT("/Temp/%s_%s"), FixtureName, *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		if (!Test.TestNotNull(TEXT("The test package was created"), Package))
		{
			return false;
		}
		Package->SetFlags(RF_Transient);
		if (!TryInitialize(Test, FixtureName, Package))
		{
			return false;
		}

		// The MVVM compiler cannot set such a variable from native, so it generates a __Setter_ function for the binding.
		FEdGraphPinType IntPinType;
		IntPinType.PinCategory = UEdGraphSchema_K2::PC_Int;
		if (!Test.TestTrue(TEXT("The FieldNotify variable was added"),
			FBlueprintEditorUtils::AddMemberVariable(WidgetBlueprint, FieldNotifyVariableName, IntPinType)))
		{
			return false;
		}
		FBlueprintEditorUtils::SetBlueprintVariableMetaData(
			WidgetBlueprint, FieldNotifyVariableName, nullptr, FBlueprintMetadata::MD_FieldNotify, TEXT(""));
		CompileWidget(Test);
		return TryAddValueBinding(Test, FieldNotifyVariableName);
	}

	bool TryCompile(FAutomationTestBase& Test, EBlueprintCompileOptions Options)
	{
		return CompileWidget(Test, Options) != nullptr
			&& Test.TestFalse(TEXT("The Widget Blueprint compiled without errors"), WidgetBlueprint->Status == BS_Error);
	}

	UPackage* Package = nullptr;
};

} // namespace UE::MVVM::Private::GeneratedSetterMetaDataTest


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMGeneratedSetterMetaDataTest,
	"System.Plugins.MVVM.Compiler.GeneratedSetterMetaDataDoesNotGrow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMVVMGeneratedSetterMetaDataTest::RunTest(const FString& Parameters)
{
	using namespace UE::MVVM::Private::GeneratedSetterMetaDataTest;

	FFieldNotifyBindingFixture Fixture;
	if (!Fixture.TryInitializeWithFieldNotifyBinding(*this, TEXT("MVVMGeneratedSetterMetaDataTest")))
	{
		return false;
	}

	// Recompile without a garbage collection in between, as the Verse field authoring tools do, then once with one.
	constexpr int32 NumCompiles = 6;
	FString FirstSetterFunctions;
	int32 FirstMetaDataCount = INDEX_NONE;
	for (int32 CompileIndex = 0; CompileIndex < NumCompiles; ++CompileIndex)
	{
		const bool bLastCompile = CompileIndex == NumCompiles - 1;
		if (!Fixture.TryCompile(*this, bLastCompile ? EBlueprintCompileOptions::None : EBlueprintCompileOptions::SkipGarbageCollection))
		{
			return false;
		}

		int32 NumSetterFunctions = 0;
		const FString SetterFunctions = FindGeneratedSetterFunctions(Fixture.WidgetClass, NumSetterFunctions);
		const TArray<FSoftObjectPath> OrphanedKeys = UE::MVVM::Private::FindOrphanedMetaDataKeys(Fixture.Package);
		const int32 MetaDataCount = Fixture.Package->GetMetaData().ObjectMetaDataMap.Num();
		AddInfo(FString::Printf(TEXT("Compile %d: setter functions [%s], %d metadata entries, %d orphaned"),
			CompileIndex, *SetterFunctions, MetaDataCount, OrphanedKeys.Num()));
		int32 NumOrphanedSetterKeys = 0;
		for (const FSoftObjectPath& OrphanedKey : OrphanedKeys)
		{
			AddInfo(FString::Printf(TEXT("  orphaned metadata key: %s"), *OrphanedKey.ToString()));
			NumOrphanedSetterKeys += OrphanedKey.GetSubPathString().StartsWith(GeneratedSetterPrefix, ESearchCase::CaseSensitive) ? 1 : 0;
		}

		if (CompileIndex == 0)
		{
			if (!TestEqual(TEXT("The binding generates one setter function"), NumSetterFunctions, 1))
			{
				return false;
			}
			FirstSetterFunctions = SetterFunctions;
			FirstMetaDataCount = MetaDataCount;
		}
		else
		{
			TestEqual(FString::Printf(TEXT("Compile %d keeps the generated setter name"), CompileIndex), SetterFunctions, FirstSetterFunctions);
			TestEqual(FString::Printf(TEXT("Compile %d keeps the package metadata entry count"), CompileIndex), MetaDataCount, FirstMetaDataCount);
		}
		TestEqual(FString::Printf(TEXT("Compile %d leaves no metadata for generated setter graphs that no longer exist"), CompileIndex),
			NumOrphanedSetterKeys, 0);
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMOrphanedGraphNodeMetaDataTest,
	"System.Plugins.MVVM.Compiler.OrphanedGraphNodeMetaDataIsRemoved",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMVVMOrphanedGraphNodeMetaDataTest::RunTest(const FString& Parameters)
{
	using namespace UE::MVVM::Private::GeneratedSetterMetaDataTest;

	FFieldNotifyBindingFixture Fixture;
	if (!Fixture.TryInitializeWithFieldNotifyBinding(*this, TEXT("MVVMOrphanedGraphNodeMetaDataTest"))
		|| !Fixture.TryCompile(*this, EBlueprintCompileOptions::None))
	{
		return false;
	}

	// Entries left by the nodes of generated graphs replaced in past edits and compiles.
	FMetaData& MetaData = Fixture.Package->GetMetaData();
	const FString BlueprintPath = FSoftObjectPath(Fixture.WidgetBlueprint).ToString();
	const FSoftObjectPath OrphanedSetterNode(FString::Printf(TEXT("%s:__Setter_FieldNotifyValue_41.K2Node_FunctionEntry_0"), *BlueprintPath));
	const FSoftObjectPath OrphanedRemovedSetterNode(FString::Printf(TEXT("%s:__Setter_RemovedVariable.K2Node_FunctionEntry_0"), *BlueprintPath));
	const FSoftObjectPath OrphanedConversionNode(FString::Printf(
		TEXT("%s:__0f8e2c1a-5b7d-4e3f-9a6c-2d1b8e7f4a30_SourceToDest_Async.MVVMK2Node_MakeBrushFromSoftMaterial_0"), *BlueprintPath));
	const FSoftObjectPath OrphanedConversionEntryNode(FString::Printf(
		TEXT("%s:__ConversionFunction3c9d7b2e-1f4a-4b8c-8e5d-6a2f9c1b7d40.K2Node_FunctionEntry_0"), *BlueprintPath));
	MetaData.ObjectMetaDataMap.FindOrAdd(OrphanedSetterNode).Add(FNodeMetadata::DefaultGraphNode, TEXT("true"));
	MetaData.ObjectMetaDataMap.FindOrAdd(OrphanedRemovedSetterNode).Add(FNodeMetadata::DefaultGraphNode, TEXT("true"));
	MetaData.ObjectMetaDataMap.FindOrAdd(OrphanedConversionNode).Add(TEXT("ConversionFunction"), TEXT(""));
	MetaData.ObjectMetaDataMap.FindOrAdd(OrphanedConversionEntryNode).Add(FNodeMetadata::DefaultGraphNode, TEXT("true"));

	// Entries the cleanup must keep: a deleted user graph (undo can restore it) and a missing generated graph outside this Blueprint.
	const FSoftObjectPath DeletedUserGraphNode(FString::Printf(TEXT("%s:DeletedUserGraph.K2Node_FunctionEntry_3"), *BlueprintPath));
	MetaData.ObjectMetaDataMap.FindOrAdd(DeletedUserGraphNode).Add(FNodeMetadata::DefaultGraphNode, TEXT("true"));
	const FSoftObjectPath MissingObjectOutsideBlueprint(
		FString::Printf(TEXT("%s.SomeOtherAsset:__Setter_Value.K2Node_FunctionEntry_0"), *Fixture.Package->GetName()));
	MetaData.ObjectMetaDataMap.FindOrAdd(MissingObjectOutsideBlueprint).Add(FNodeMetadata::DefaultGraphNode, TEXT("true"));

	const TArray<FSoftObjectPath> LiveKeysBeforeCompile = Fixture.FindLiveDefaultGraphNodeKeys();
	TestTrue(TEXT("Graph nodes of the Blueprint have entries"), LiveKeysBeforeCompile.Num() > 0);

	if (!Fixture.TryCompile(*this, EBlueprintCompileOptions::SkipGarbageCollection))
	{
		return false;
	}

	TestFalse(TEXT("The orphaned entry of a past generated setter is removed"), MetaData.ObjectMetaDataMap.Contains(OrphanedSetterNode));
	TestFalse(TEXT("The orphaned entry of a setter no longer generated is removed"), MetaData.ObjectMetaDataMap.Contains(OrphanedRemovedSetterNode));
	TestFalse(TEXT("The orphaned entry of a replaced conversion node is removed"), MetaData.ObjectMetaDataMap.Contains(OrphanedConversionNode));
	TestFalse(TEXT("The orphaned entry of a replaced conversion graph is removed"), MetaData.ObjectMetaDataMap.Contains(OrphanedConversionEntryNode));
	TestTrue(TEXT("The entry of a deleted user graph is kept"), MetaData.ObjectMetaDataMap.Contains(DeletedUserGraphNode));
	TestTrue(TEXT("An entry outside the compiled Blueprint is kept"), MetaData.ObjectMetaDataMap.Contains(MissingObjectOutsideBlueprint));

	for (const FSoftObjectPath& LiveKey : LiveKeysBeforeCompile)
	{
		TestTrue(FString::Printf(TEXT("The entry of the live node %s is kept"), *LiveKey.ToString()), MetaData.ObjectMetaDataMap.Contains(LiveKey));
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMGeneratedSetterUndoRedoTest,
	"System.Plugins.MVVM.Compiler.GeneratedSetterSurvivesUndoRedo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMVVMGeneratedSetterUndoRedoTest::RunTest(const FString& Parameters)
{
	using namespace UE::MVVM::Private::GeneratedSetterMetaDataTest;

	FFieldNotifyBindingFixture Fixture;
	if (!Fixture.TryInitializeWithFieldNotifyBinding(*this, TEXT("MVVMGeneratedSetterUndoRedoTest")))
	{
		return false;
	}

	// Undo/redo of a view edit moves the generated graphs out of the Blueprint and recompiles.
	auto TryCompileAndCheck = [this, &Fixture](const TCHAR* Step)
	{
		if (!Fixture.TryCompile(*this, EBlueprintCompileOptions::SkipGarbageCollection))
		{
			return false;
		}
		int32 NumSetterFunctions = 0;
		const FString SetterFunctions = FindGeneratedSetterFunctions(Fixture.WidgetClass, NumSetterFunctions);
		TestEqual(FString::Printf(TEXT("%s: the class has the one generated setter, under its own name"), Step),
			SetterFunctions, FString(TEXT("__Setter_FieldNotifyValue")));

		const TArray<FString> SetterGraphs = FindGeneratedSetterGraphs(Fixture.WidgetBlueprint);
		AddInfo(FString::Printf(TEXT("%s: setter graphs owned by the Blueprint [%s]"), Step, *FString::Join(SetterGraphs, TEXT(", "))));
		const int32 NumCompilerCopies = SetterGraphs.FilterByPredicate([](const FString& Name) { return Name.EndsWith(TEXT("_MERGED")); }).Num();
		TestEqual(FString::Printf(TEXT("%s: the Blueprint owns only the current generated setter graph"), Step),
			SetterGraphs.Num() - NumCompilerCopies, 1);
		TestTrue(FString::Printf(TEXT("%s: the Blueprint owns at most one compiler copy of it"), Step), NumCompilerCopies <= 1);
		return true;
	};

	if (!TryCompileAndCheck(TEXT("Initial compile")))
	{
		return false;
	}
	{
		const FScopedTransaction Transaction(FText::FromString(TEXT("Add a second ViewModel")));
		Fixture.EditorSubsystem->AddViewModel(Fixture.WidgetBlueprint, Fixture.ViewModelClass);
	}
	if (!TryCompileAndCheck(TEXT("After the edit")))
	{
		return false;
	}
	if (!TestTrue(TEXT("The edit is undone"), GEditor->UndoTransaction()) || !TryCompileAndCheck(TEXT("After undo")))
	{
		return false;
	}
	return TestTrue(TEXT("The edit is redone"), GEditor->RedoTransaction()) && TryCompileAndCheck(TEXT("After redo"));
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FMVVMGeneratedSetterBindingTest,
	"System.Plugins.MVVM.Compiler.GeneratedSetterBindingUpdatesWidgetAfterRecompiles",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)


bool FMVVMGeneratedSetterBindingTest::RunTest(const FString& Parameters)
{
	using namespace UE::MVVM::Private::GeneratedSetterMetaDataTest;

	FFieldNotifyBindingFixture Fixture;
	if (!Fixture.TryInitializeWithFieldNotifyBinding(*this, TEXT("MVVMGeneratedSetterBindingTest")))
	{
		return false;
	}

	// Each compile replaces the generated setter graph; the binding must call the setter of the last compile.
	for (int32 CompileIndex = 0; CompileIndex < 3; ++CompileIndex)
	{
		if (!Fixture.TryCompile(*this, EBlueprintCompileOptions::SkipGarbageCollection))
		{
			return false;
		}
	}
	{
		const FScopedTransaction Transaction(FText::FromString(TEXT("Add a second ViewModel")));
		Fixture.EditorSubsystem->AddViewModel(Fixture.WidgetBlueprint, Fixture.ViewModelClass);
	}
	if (!Fixture.TryCompile(*this, EBlueprintCompileOptions::SkipGarbageCollection))
	{
		return false;
	}
	if (!TestTrue(TEXT("The edit is undone"), GEditor->UndoTransaction()))
	{
		return false;
	}
	if (!Fixture.TryCompile(*this, EBlueprintCompileOptions::SkipGarbageCollection))
	{
		return false;
	}

	UE::MVVM::Private::FScopedConstructedView ScopedView;
	if (!ScopedView.TryConstruct(*this, Fixture.WidgetClass, TEXT("MVVMGeneratedSetterBindingTestInstance")))
	{
		return false;
	}
	const FMVVMView_Source* ViewModelSource = ScopedView.FindSource(Fixture.ViewModelClass);
	UMVVMViewBlueprintPreCompileTestViewModel* ViewModel =
		ViewModelSource ? Cast<UMVVMViewBlueprintPreCompileTestViewModel>(ViewModelSource->Source.Get()) : nullptr;
	const FIntProperty* WidgetValueProperty = FindFProperty<FIntProperty>(Fixture.WidgetClass, FieldNotifyVariableName);
	if (!TestNotNull(TEXT("The view created the ViewModel instance"), ViewModel)
		|| !TestNotNull(TEXT("The widget class has the FieldNotify variable"), WidgetValueProperty))
	{
		return false;
	}

	// The generated setter is what broadcasts the widget variable's FieldNotify; a direct property write would not.
	UUserWidget* Widget = ScopedView.Widget;
	const UE::FieldNotification::FFieldId WidgetFieldId =
		Widget->GetFieldNotificationDescriptor().GetField(Widget->GetClass(), FieldNotifyVariableName);
	const UE::FieldNotification::FFieldId ViewModelFieldId =
		ViewModel->GetFieldNotificationDescriptor().GetField(ViewModel->GetClass(), TEXT("Value"));
	if (!TestTrue(TEXT("The widget variable is a FieldNotify field"), WidgetFieldId.IsValid())
		|| !TestTrue(TEXT("The ViewModel value is a FieldNotify field"), ViewModelFieldId.IsValid()))
	{
		return false;
	}
	int32 NumWidgetBroadcasts = 0;
	const FDelegateHandle BroadcastHandle = Widget->AddFieldValueChangedDelegate(WidgetFieldId,
		INotifyFieldValueChanged::FFieldValueChangedDelegate::CreateLambda([&NumWidgetBroadcasts](UObject*, UE::FieldNotification::FFieldId)
		{
			++NumWidgetBroadcasts;
		}));

	for (const int32 NewValue : { 7, 11 })
	{
		const int32 NumBroadcastsBefore = NumWidgetBroadcasts;
		ViewModel->Value = NewValue;
		ViewModel->BroadcastFieldValueChanged(ViewModelFieldId);
		TestEqual(FString::Printf(TEXT("The widget variable receives %d"), NewValue),
			WidgetValueProperty->GetPropertyValue_InContainer(Widget), NewValue);
		TestEqual(FString::Printf(TEXT("Setting %d broadcasts the widget variable once"), NewValue), NumWidgetBroadcasts, NumBroadcastsBefore + 1);
	}

	Widget->RemoveFieldValueChangedDelegate(WidgetFieldId, BroadcastHandle);
	return true;
}

#endif // WITH_AUTOMATION_WORKER && WITH_METADATA
