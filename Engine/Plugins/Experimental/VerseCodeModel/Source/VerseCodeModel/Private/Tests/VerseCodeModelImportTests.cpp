// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Misc/Guid.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

template <typename TValueClass>
static TSharedPtr<TValueClass> FindMutableFieldValue(FAutomationTestBase& Test, FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<TValueClass> Value = ResolveMutableValueAs<TValueClass>(Class.GetMutableField(FieldName));
	Test.TestNotNull(*FString::Printf(TEXT("'%s' holds the expected kind of value"), FieldName), Value.Get());
	return Value;
}

static TOptional<double> GetArchetypeFloat(const FVerseCodeModelArchetypeValue& Archetype, const TCHAR* MemberName)
{
	const TSharedPtr<const FVerseCodeModelFloatValue> Member = CastNode<FVerseCodeModelFloatValue>(Archetype.GetElementValueByName(MemberName).Pin());
	return Member.IsValid() ? TOptional<double>(Member->GetValue()) : TOptional<double>();
}

} // namespace UE::VerseCodeModel::Tests

// -----------------------------------------------------------------------------------------------------
// An archetype copies as the writer would spell it, imports member by member, and is refused whole when any
// member does not fit.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportArchetypeTest, "System.VerseCodeModel.Import.Archetype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportArchetypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		paste_tint<public> := struct<concrete>:
		    R<public>:float = 0.0
		    G<public>:float = 0.5
		    B<public>:float = 0.0

		paste_archetype_subject<public> := class:
		    Source<public>:paste_tint = paste_tint {R := 0.25}
		    Target<public>:paste_tint = paste_tint {}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("paste_archetype_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Source = FindMutableFieldValue<FVerseCodeModelArchetypeValue>(*this, *Class, TEXT("Source"));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Target = FindMutableFieldValue<FVerseCodeModelArchetypeValue>(*this, *Class, TEXT("Target"));
	if (!Source.IsValid() || !Target.IsValid())
	{
		return false;
	}

	const FString Copied = Source->ExportVerseText().Get(FString());
	TestEqual(TEXT("The copy spells the non-default arguments"), StripWhitespace(Copied), FString(TEXT("paste_tint{R:=0.25}")));

	TestTrue(TEXT("Pasting onto the sibling applies"), Target->ImportVerseText(Copied).bOk);
	TestEqual(TEXT("R was imported"), GetArchetypeFloat(*Target, TEXT("R")).Get(-1.0), 0.25);
	TestEqual(TEXT("G kept its default"), GetArchetypeFloat(*Target, TEXT("G")).Get(-1.0), 0.5);
	TestTrue(TEXT("The target is modified"), Target->IsModified());

	TestTrue(TEXT("Pasting the same text again still applies"), Target->ImportVerseText(Copied).bOk);

	// G would fit; B would not. Nothing may be written, G included.
	TestFalse(TEXT("A member that does not fit refuses the whole import"), Source->ImportVerseText(TEXT("paste_tint{G := 1.0, B := \"x\"}")).bOk);
	TestEqual(TEXT("G is untouched"), GetArchetypeFloat(*Source, TEXT("G")).Get(-1.0), 0.5);
	TestFalse(TEXT("The source is unmodified"), Source->IsModified());

	TestFalse(TEXT("Another class's archetype is refused"), Source->ImportVerseText(TEXT("other_tint{R := 1.0}")).bOk);
	TestFalse(TEXT("An unknown member is refused"), Source->ImportVerseText(TEXT("paste_tint{Alpha := 1.0}")).bOk);
	TestFalse(TEXT("Text that is not Verse is refused"), Source->ImportVerseText(TEXT("{{{")).bOk);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Each literal kind round-trips, and a literal of another kind is refused without touching the target.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportLiteralsTest, "System.VerseCodeModel.Import.Literals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportLiteralsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		paste_literals_subject<public> := class:
		    Count<public>:int = 7
		    Other<public>:int = 1
		    Ratio<public>:float = 1.5
		    Scale<public>:float = 2.0
		    Flag<public>:logic = true
		    Words<public>:string = "hi"
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("paste_literals_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelIntValue> Count = FindMutableFieldValue<FVerseCodeModelIntValue>(*this, *Class, TEXT("Count"));
	const TSharedPtr<FVerseCodeModelIntValue> Other = FindMutableFieldValue<FVerseCodeModelIntValue>(*this, *Class, TEXT("Other"));
	const TSharedPtr<FVerseCodeModelFloatValue> Ratio = FindMutableFieldValue<FVerseCodeModelFloatValue>(*this, *Class, TEXT("Ratio"));
	const TSharedPtr<FVerseCodeModelFloatValue> Scale = FindMutableFieldValue<FVerseCodeModelFloatValue>(*this, *Class, TEXT("Scale"));
	const TSharedPtr<FVerseCodeModelLogicValue> Flag = FindMutableFieldValue<FVerseCodeModelLogicValue>(*this, *Class, TEXT("Flag"));
	const TSharedPtr<FVerseCodeModelStringValue> Words = FindMutableFieldValue<FVerseCodeModelStringValue>(*this, *Class, TEXT("Words"));
	if (!Count.IsValid() || !Other.IsValid() || !Ratio.IsValid() || !Scale.IsValid() || !Flag.IsValid() || !Words.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("An int copies as its literal"), Count->ExportVerseText().Get(FString()), FString(TEXT("7")));
	TestTrue(TEXT("An int imports onto an int"), Other->ImportVerseText(TEXT("7")).bOk);
	TestEqual(TEXT("Other is 7"), Other->GetValue(), static_cast<int64>(7));
	TestTrue(TEXT("A negative int imports"), Other->ImportVerseText(TEXT("-3")).bOk);
	TestEqual(TEXT("Other is -3"), Other->GetValue(), static_cast<int64>(-3));

	TestEqual(TEXT("A float copies as its literal"), Ratio->ExportVerseText().Get(FString()), FString(TEXT("1.5")));
	TestTrue(TEXT("A float imports onto a float"), Scale->ImportVerseText(TEXT("1.5")).bOk);
	TestEqual(TEXT("Scale is 1.5"), Scale->GetValue(), 1.5);

	TestEqual(TEXT("A logic copies as its word"), Flag->ExportVerseText().Get(FString()), FString(TEXT("true")));
	TestTrue(TEXT("A logic imports"), Flag->ImportVerseText(TEXT("false")).bOk);
	TestFalse(TEXT("Flag is false"), Flag->GetValue());

	TestEqual(TEXT("A string copies quoted"), Words->ExportVerseText().Get(FString()), FString(TEXT("\"hi\"")));
	TestTrue(TEXT("A string imports"), Words->ImportVerseText(TEXT("\"yo\"")).bOk);
	TestEqual(TEXT("Words is yo"), Words->GetValue(), FString(TEXT("yo")));

	TestTrue(TEXT("The dry run accepts an int for an int"), Count->CanImportVerseText(TEXT("7")).bOk);
	TestFalse(TEXT("The dry run refuses a string for an int"), Count->CanImportVerseText(TEXT("\"x\"")).bOk);
	TestEqual(TEXT("The dry run gives the reason the import would"), Count->CanImportVerseText(TEXT("\"x\"")).Reason.ToString(), Count->ImportVerseText(TEXT("\"x\"")).Reason.ToString());
	TestFalse(TEXT("The dry run refuses text that is not Verse"), Count->CanImportVerseText(TEXT("{{{")).bOk);
	TestFalse(TEXT("A string onto an int is refused"), Count->ImportVerseText(TEXT("\"x\"")).bOk);
	TestEqual(TEXT("Count is untouched"), Count->GetValue(), static_cast<int64>(7));
	TestEqual(TEXT("The refusal says what the text does not spell"), Count->ImportVerseText(TEXT("\"x\"")).Reason.ToString(), FString(TEXT("The text does not spell a value for a 'int'.")));
	TestTrue(TEXT("The refusal of text that is not Verse says so"), Count->ImportVerseText(TEXT("{{{")).Reason.ToString().StartsWith(TEXT("The text does not parse as Verse:")));
	TestFalse(TEXT("A float onto an int is refused"), Count->ImportVerseText(TEXT("1.5")).bOk);
	TestFalse(TEXT("A word onto an int is refused"), Flag->ImportVerseText(TEXT("maybe")).bOk);
	TestTrue(TEXT("Flag is untouched"), !Flag->GetValue());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An array import replaces every element, and the regenerated source shows the new array.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportArrayTest, "System.VerseCodeModel.Import.Array", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportArrayTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		paste_array_subject<public> := class:
		    Counts<public>:[]int = array{1, 2}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("paste_array_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Counts = FindMutableFieldValue<FVerseCodeModelArrayValue>(*this, *Class, TEXT("Counts"));
	if (!Counts.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The array copies as its macro"), StripWhitespace(Counts->ExportVerseText().Get(FString())), FString(TEXT("array{1,2}")));

	TestFalse(TEXT("An element that does not fit refuses the import"), Counts->ImportVerseText(TEXT("array{7, \"x\"}")).bOk);
	TestEqual(TEXT("The elements are untouched"), Counts->GetElementNum(), 2);

	TestTrue(TEXT("An array imports"), Counts->ImportVerseText(TEXT("array{7}")).bOk);
	if (TestEqual(TEXT("One element"), Counts->GetElementNum(), 1))
	{
		const TSharedPtr<const FVerseCodeModelIntValue> Element = CastNode<FVerseCodeModelIntValue>(Counts->GetElementValue(0).Pin());
		if (TestNotNull(TEXT("An int element"), Element.Get()))
		{
			TestEqual(TEXT("Element is 7"), Element->GetValue(), static_cast<int64>(7));
		}
	}

	FString SourceText;
	if (Scope.RegenerateSource(*this, TEXT("paste_array_subject"), SourceText))
	{
		TestTrue(TEXT("The source shows the imported array"), StripWhitespace(SourceText).Contains(TEXT("Counts<public>:[]int=array{7}")));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An asset copies as its MakeAsset call and imports its path.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportAssetTest, "System.VerseCodeModel.Import.Asset", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportAssetTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		using { /Verse.org/Assets }

		paste_asset_subject<public> := class:
		    M<public>:mesh = MakeAsset(mesh, "/Game/Meshes/Cube.Cube")
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("paste_asset_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelAssetValue> Asset = FindMutableFieldValue<FVerseCodeModelAssetValue>(*this, *Class, TEXT("M"));
	if (!Asset.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The asset copies as its call"),
		StripWhitespace(Asset->ExportVerseText().Get(FString())), FString(TEXT("MakeAsset(mesh,\"/Game/Meshes/Cube.Cube\")")));

	TestFalse(TEXT("Another asset type is refused"), Asset->ImportVerseText(TEXT("MakeAsset(material, \"/Game/Other.Other\")")).bOk);
	TestEqual(TEXT("The path is untouched"), Asset->GetObjectPath(), FString(TEXT("/Game/Meshes/Cube.Cube")));

	TestTrue(TEXT("The same type imports"), Asset->ImportVerseText(TEXT("MakeAsset(mesh, \"/Game/Other.Other\")")).bOk);
	TestEqual(TEXT("The path was imported"), Asset->GetObjectPath(), FString(TEXT("/Game/Other.Other")));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An empty option of an asset class, or of a class deriving from one, holds the asset a MakeAsset call names once
// one is imported, and the source spells that call.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportEmptyAssetOptionTest, "System.VerseCodeModel.Import.EmptyAssetOption", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportEmptyAssetOptionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			using { /Verse.org/Assets }

			empty_asset_option_mesh<public> := class<computes>(mesh) {}

			empty_asset_option_subject<public> := class:
			    M<public>:?mesh = false
			    D<public>:?empty_asset_option_mesh = false
			    E<public>:?mesh = false
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("empty_asset_option_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelOptionValue> Mesh = FindMutableFieldValue<FVerseCodeModelOptionValue>(*this, *Class, TEXT("M"));
		const TSharedPtr<FVerseCodeModelOptionValue> Derived = FindMutableFieldValue<FVerseCodeModelOptionValue>(*this, *Class, TEXT("D"));
		const TSharedPtr<FVerseCodeModelOptionValue> Empty = FindMutableFieldValue<FVerseCodeModelOptionValue>(*this, *Class, TEXT("E"));
		if (!Mesh.IsValid() || !Derived.IsValid() || !Empty.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("An option of an asset class starts from an asset"), Mesh->GetDefaultValue().IsA<FVerseCodeModelAssetValue>());

		const TCHAR* MeshText = TEXT("option{MakeAsset(mesh, \"/Game/Meshes/Cube.Cube\")}");
		TestTrue(TEXT("The dry run takes a MakeAsset call"), Mesh->CanImportVerseText(MeshText).bOk);
		TestTrue(TEXT("The MakeAsset call imports"), Mesh->ImportVerseText(MeshText).bOk);
		const TSharedPtr<const FVerseCodeModelAssetValue> Held = CastNode<FVerseCodeModelAssetValue>(Mesh->GetHeldValue().Pin());
		if (TestNotNull(TEXT("The option holds an asset"), Held.Get()))
		{
			TestEqual(TEXT("With the imported path"), Held->GetObjectPath(), FString(TEXT("/Game/Meshes/Cube.Cube")));
		}

		TestFalse(TEXT("Another asset type is refused"), Derived->CanImportVerseText(TEXT("option{MakeAsset(mesh, \"/Game/Other.Other\")}")).bOk);
		TestTrue(TEXT("A class deriving from an asset class imports"),
			Derived->ImportVerseText(TEXT("option{MakeAsset(empty_asset_option_mesh, \"/Game/Meshes/Derived.Derived\")}")).bOk);

		const TSharedPtr<const FVerseCodeModelAssetValue> Started = CastNode<FVerseCodeModelAssetValue>(Empty->Set().Pin());
		if (TestNotNull(TEXT("Set starts from an asset"), Started.Get()))
		{
			TestEqual(TEXT("With no path"), Started->GetObjectPath(), FString());
		}
		Empty->Unset();

		if (!Scope.RegenerateSource(*this, TEXT("empty_asset_option_subject"), UpdatedSourceText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The asset is written"), Stripped.Contains(TEXT("M<public>:?mesh=option{MakeAsset(mesh,\"/Game/Meshes/Cube.Cube\")}")));
	TestTrue(TEXT("The derived asset is written"),
		Stripped.Contains(TEXT("D<public>:?empty_asset_option_mesh=option{MakeAsset(empty_asset_option_mesh,\"/Game/Meshes/Derived.Derived\")}")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("empty_asset_option_subject")))
	{
		const TSharedPtr<FVerseCodeModelOptionValue> Mesh = FindMutableFieldValue<FVerseCodeModelOptionValue>(*this, *Class, TEXT("M"));
		const TSharedPtr<const FVerseCodeModelAssetValue> Held =
			Mesh.IsValid() ? CastNode<FVerseCodeModelAssetValue>(Mesh->GetHeldValue().Pin()) : nullptr;
		if (TestNotNull(TEXT("The reread option holds an asset"), Held.Get()))
		{
			TestEqual(TEXT("With the written path"), Held->GetObjectPath(), FString(TEXT("/Game/Meshes/Cube.Cube")));
		}
		TestFalse(TEXT("Nothing is left modified"), Class->IsModified());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A member copies as its declaration; imported onto a class it is added under a free name with its storage,
// access and attributes, and imported onto a value it applies its initializer.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportDeclarationTest, "System.VerseCodeModel.Import.Declaration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportDeclarationTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		using { /Verse.org/Simulation }

		paste_declaration_source<public> := class:
		    @editable
		    var Weight<public>:float = 0.25

		paste_declaration_target<public> := class:
		    Weight<public>:float = 1.0
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Source = Scope.FindSubjectClass(*this, TEXT("paste_declaration_source"));
	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("paste_declaration_target"));
	if (!Source.IsValid() || !Target.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> SourceWeight = Source->GetField(TEXT("Weight")).Pin();
	if (!TestNotNull(TEXT("Source Weight"), SourceWeight.Get()))
	{
		return false;
	}

	const FString Copied = SourceWeight->ExportVerseText().Get(FString());
	TestTrue(TEXT("The copy carries the file's using lines"), StripWhitespace(Copied).StartsWith(TEXT("using{/Verse.org/Simulation}")));
	TestTrue(TEXT("The copy carries the attribute"), Copied.Contains(TEXT("@editable")));
	TestTrue(TEXT("The copy spells the declaration"), StripWhitespace(Copied).Contains(TEXT("varWeight<public>:float=0.25")));

	TestFalse(TEXT("An expression is not a member"), Target->ImportFieldVerseText(TEXT("42")).IsValid());
	TestEqual(TEXT("The refusal says what the text is not"), Target->ImportFieldVerseText(TEXT("42")).Reason.ToString(), FString(TEXT("The text is not a member declaration with an initializer.")));
	TestEqual(TEXT("The dry run says the same"), Target->CanImportFieldVerseText(TEXT("42")).Reason.ToString(), FString(TEXT("The text is not a member declaration with an initializer.")));
	TestEqual(TEXT("Nor is it a class"), Target->ImportMembersVerseText(TEXT("42")).Reason.ToString(), FString(TEXT("The text is not a class.")));
	TestFalse(TEXT("A member is not a class"), Target->CanImportMembersVerseText(Copied).bOk);
	TestEqual(TEXT("A function refused says so too"), Target->ImportFunctionVerseText(TEXT("42")).Reason.ToString(), FString(TEXT("The text is not a function declaration.")));
	TestEqual(TEXT("Nothing was added"), Target->GetFields().Num(), 1);

	const TSharedPtr<FVerseCodeModelField> Imported = Target->ImportFieldVerseText(Copied).Pin();
	if (!TestNotNull(TEXT("The declaration imported"), Imported.Get()))
	{
		return false;
	}

	TestEqual(TEXT("The taken name gained a suffix"), Imported->GetName().ToString(), FString(TEXT("Weight1")));
	TestEqual(TEXT("Storage is var"), Imported->GetStorage(), EVerseCodeModelFieldStorage::Var);
	TestEqual(TEXT("Access is public"), Imported->GetAccess().GetLevel(), EVerseCodeModelAccess::Public);
	if (TestEqual(TEXT("One attribute"), Imported->GetAttributes().Num(), 1))
	{
		TestTrue(TEXT("It is editable"), Imported->GetAttributes()[0].VersePath.ToString().EndsWith(TEXT("/Simulation/editable")));
	}

	const TSharedPtr<const FVerseCodeModelFloatValue> ImportedValue = CastNode<FVerseCodeModelFloatValue>(Imported->GetValue().Pin());
	if (TestNotNull(TEXT("A float"), ImportedValue.Get()))
	{
		TestEqual(TEXT("With the imported value"), ImportedValue->GetValue(), 0.25);
	}

	const TSharedPtr<FVerseCodeModelField> Plain = Target->ImportFieldVerseText(TEXT("Depth:float = 2.0")).Pin();
	if (TestNotNull(TEXT("An unqualified declaration imports"), Plain.Get()))
	{
		TestEqual(TEXT("With the class's default level"), Plain->GetAccess().GetLevel(), EVerseCodeModelAccess::Internal);
		TestFalse(TEXT("Which the text did not state"), Plain->GetAccess().IsExplicit());
		TestFalse(TEXT("Its copy is unqualified too"), Plain->ExportVerseText().Get(FString()).Contains(TEXT("Depth<")));
	}

	FString SourceText;
	if (Scope.RegenerateSource(*this, TEXT("paste_declaration_target"), SourceText))
	{
		TestTrue(TEXT("The source declares the imported member"), StripWhitespace(SourceText).Contains(TEXT("varWeight1<public>:float=0.25")));
		TestTrue(TEXT("And still the original"), StripWhitespace(SourceText).Contains(TEXT("Weight<public>:float=1.0")));
		TestTrue(TEXT("The unqualified one is written unqualified"), StripWhitespace(SourceText).Contains(TEXT("Depth:float=2.0")));
		TestFalse(TEXT("Not widened to public"), StripWhitespace(SourceText).Contains(TEXT("Depth<public>")));
	}

	if (Plain.IsValid() && TestTrue(TEXT("Re-qualifies the unqualified one"), Plain->SetAccess(EVerseCodeModelAccess::Private))
		&& Scope.RegenerateSource(*this, TEXT("paste_declaration_target"), SourceText))
	{
		TestTrue(TEXT("The chosen level shows"), StripWhitespace(SourceText).Contains(TEXT("Depth<private>:float=2.0")));
	}

	const TSharedPtr<FVerseCodeModelFloatValue> TargetWeight = FindMutableFieldValue<FVerseCodeModelFloatValue>(*this, *Target, TEXT("Weight"));
	if (TargetWeight.IsValid())
	{
		TestTrue(TEXT("A declaration imports onto a value by its initializer"), TargetWeight->ImportVerseText(Copied).bOk);
		TestEqual(TEXT("Weight is 0.25"), TargetWeight->GetValue(), 0.25);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A declaration of a class type resolves the type by name, and one whose value does not fit adds nothing.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportDeclaredTypeTest, "System.VerseCodeModel.Import.DeclaredType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportDeclaredTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		paste_type_tint<public> := struct<concrete>:
		    R<public>:float = 0.0
		    G<public>:float = 0.5

		paste_type_subject<public> := class:
		    Existing<public>:int = 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("paste_type_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A value that does not fit the type adds nothing"),
		!Class->ImportFieldVerseText(TEXT("Bad<public>:paste_type_tint = paste_type_tint{R := \"x\"}")).IsValid());
	TestTrue(TEXT("A type nothing resolves adds nothing"),
		!Class->ImportFieldVerseText(TEXT("Nope<public>:no_such_type = no_such_type{}")).IsValid());
	TestTrue(TEXT("A declaration without an initializer adds nothing"),
		!Class->ImportFieldVerseText(TEXT("Bare<public>:int")).IsValid());
	TestEqual(TEXT("The class is as it was"), Class->GetFields().Num(), 1);

	TestFalse(TEXT("The dry run refuses a value that does not fit the type"),
		Class->CanImportFieldVerseText(TEXT("Bad<public>:paste_type_tint = paste_type_tint{R := \"x\"}")).bOk);
	TestFalse(TEXT("The dry run refuses an expression"), Class->CanImportFieldVerseText(TEXT("42")).bOk);
	TestTrue(TEXT("The dry run accepts a fitting declaration"),
		Class->CanImportFieldVerseText(TEXT("Tint<public>:paste_type_tint = paste_type_tint{R := 1.0}")).bOk);
	TestEqual(TEXT("The dry run wrote nothing"), Class->GetFields().Num(), 1);

	const TSharedPtr<FVerseCodeModelField> Tint = Class->ImportFieldVerseText(
		TEXT("Tint<public>:paste_type_tint = paste_type_tint{R := 1.0}")).Pin();
	if (!TestNotNull(TEXT("The archetype declaration imported"), Tint.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelArchetypeValue> TintValue = CastNode<FVerseCodeModelArchetypeValue>(Tint->GetValue().Pin());
	if (TestNotNull(TEXT("An archetype"), TintValue.Get()))
	{
		TestEqual(TEXT("R was applied"), GetArchetypeFloat(*TintValue, TEXT("R")).Get(-1.0), 1.0);
		TestEqual(TEXT("G is the member's default"), GetArchetypeFloat(*TintValue, TEXT("G")).Get(-1.0), 0.5);
	}

	const TSharedPtr<FVerseCodeModelField> Sizes = Class->ImportFieldVerseText(
		TEXT("Sizes<public>:[]int = array{3, 4}")).Pin();
	if (TestNotNull(TEXT("The array declaration imported"), Sizes.Get()))
	{
		const TSharedPtr<const FVerseCodeModelArrayValue> SizesValue = CastNode<FVerseCodeModelArrayValue>(Sizes->GetValue().Pin());
		if (TestNotNull(TEXT("An array"), SizesValue.Get()))
		{
			TestEqual(TEXT("Two elements"), SizesValue->GetElementNum(), 2);
		}
	}

	FString SourceText;
	if (Scope.RegenerateSource(*this, TEXT("paste_type_subject"), SourceText))
	{
		TestTrue(TEXT("The source declares the archetype member"), StripWhitespace(SourceText).Contains(TEXT("Tint<public>:paste_type_tint=paste_type_tint{R:=1.0}")));
		TestTrue(TEXT("The source declares the array member"), StripWhitespace(SourceText).Contains(TEXT("Sizes<public>:[]int=array{3,4}")));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A unique name skips every member the class reaches, inherited ones included.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUniqueFieldNameTest, "System.VerseCodeModel.Import.UniqueFieldName", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUniqueFieldNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		unique_name_base<public> := class:
		    A2<public>:int = 0

		unique_name_subject<public> := class(unique_name_base):
		    A<public>:int = 0
		    A1<public>:int = 0
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("unique_name_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("Skips own and inherited names"), Class->MakeUniqueFieldName(TEXT("A")).ToString(), FString(TEXT("A3")));
	TestEqual(TEXT("A free name is kept"), Class->MakeUniqueFieldName(TEXT("B")).ToString(), FString(TEXT("B")));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class copies as its declaration with its file's usings, and imported onto another class merges its
// supertypes and members into it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportClassMergeTest, "System.VerseCodeModel.Import.ClassMerge", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportClassMergeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		using { /Verse.org/Simulation }

		paste_merge_contract<public> := interface:
		    Label<public>:string = "unnamed"

		paste_merge_src<public> := class(paste_merge_contract):
		    @editable
		    var B<public>:float = 0.5
		    A<public>:int = 1
		    Label<override>:string = "src"

		paste_merge_dst<public> := class:
		    Existing<public>:int = 0
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Source = Scope.FindSubjectClass(*this, TEXT("paste_merge_src"));
	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("paste_merge_dst"));
	if (!Source.IsValid() || !Target.IsValid())
	{
		return false;
	}

	const FString Copied = CodeModel.Text().ExportClassText(Source->GetVersePath());
	const FString Stripped = StripWhitespace(Copied);
	TestTrue(TEXT("The copy opens with the file's using"), Stripped.StartsWith(TEXT("using{/Verse.org/Simulation}")));
	TestTrue(TEXT("The copy declares the class with its supertype"), Stripped.Contains(TEXT("paste_merge_src<public>:=class(paste_merge_contract)")));
	TestTrue(TEXT("The copy carries the members"), Stripped.Contains(TEXT("@editablevarB<public>:float=0.5")) && Stripped.Contains(TEXT("A<public>:int=1")));
	TestFalse(TEXT("The copy leaves the rest of the file behind"), Stripped.Contains(TEXT("paste_merge_dst")));

	TestFalse(TEXT("A class is not a member"), Target->CanImportFieldVerseText(Copied).bOk);
	TestFalse(TEXT("So it is not imported as one"), Target->ImportFieldVerseText(Copied).IsValid());
	TestTrue(TEXT("The class would import"), Target->CanImportMembersVerseText(Copied).bOk);
	TestEqual(TEXT("Three members imported"), ImportMembersCountingFields(*Target, Copied), 3);

	TestTrue(TEXT("The supertype was added"), Target->GetSupertypes().ContainsByPredicate(
		[](const FVerseCodeModelSupertype& Supertype)
		{
			return Supertype.GetVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("paste_merge_contract"));
		}));

	const TSharedPtr<const FVerseCodeModelField> B = Target->GetField(TEXT("B")).Pin();
	if (TestNotNull(TEXT("B imported"), B.Get()))
	{
		TestEqual(TEXT("B is a var"), B->GetStorage(), EVerseCodeModelFieldStorage::Var);
		TestEqual(TEXT("B keeps its attribute"), B->GetAttributes().Num(), 1);
	}

	const TSharedPtr<const FVerseCodeModelField> Label = Target->GetField(TEXT("Label")).Pin();
	if (TestNotNull(TEXT("Label imported"), Label.Get()))
	{
		TestTrue(TEXT("Label overrides the interface member the imported supertype brought"), Label->IsOverridePending());
	}

	FString SourceText;
	if (Scope.RegenerateSource(*this, TEXT("paste_merge_dst"), SourceText))
	{
		const FString Regenerated = StripWhitespace(SourceText);
		TestTrue(TEXT("The source inherits the contract"), Regenerated.Contains(TEXT("paste_merge_dst<public>:=class(paste_merge_contract)")));
		TestTrue(TEXT("The source declares A"), Regenerated.Contains(TEXT("A<public>:int=1")));
		TestTrue(TEXT("The source overrides Label"), Regenerated.Contains(TEXT("Label<override>:string=\"src\"")));
	}

	// Onto itself: the supertype is already there and is passed over, the members double up under new names,
	// and the override has nothing left to override.
	TestTrue(TEXT("A class imports onto itself"), Source->CanImportMembersVerseText(Copied).bOk);
	TestEqual(TEXT("The two declared members doubled up"), ImportMembersCountingFields(*Source, Copied), 2);
	TestEqual(TEXT("The supertype was not added twice"), Source->GetSupertypes().Num(), 1);
	TestTrue(TEXT("B doubled up as B1"), Source->GetField(TEXT("B1")).IsValid());
	TestTrue(TEXT("A doubled up as A1"), Source->GetField(TEXT("A1")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A imported class's using lines widen the names its members may spell; without them the same text is refused.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportClassUsingTest, "System.VerseCodeModel.Import.ClassUsing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportClassUsingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		paste_tints<public> := module:
		    tint<public> := struct<concrete>:
		        R<public>:float = 0.0

		paste_using_dst<public> := class:
		    Existing<public>:int = 0
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("paste_using_dst"));
	if (!Target.IsValid())
	{
		return false;
	}

	const FString Body = TEXT("paste_using_src<public> := class:\n    T<public>:tint = tint{R := 1.0}\n");
	TestFalse(TEXT("A submodule's type is out of reach without the using"), Target->ImportMembersVerseText(Body).bOk);
	TestEqual(TEXT("Nothing was added"), Target->GetFields().Num(), 1);

	if (TestEqual(TEXT("The using brings the type in reach"), ImportMembersCountingFields(*Target, TEXT("using { /vcm_tests/paste_tints }\n\n") + Body), 1))
	{
		const TSharedPtr<const FVerseCodeModelField> T = Target->GetField(TEXT("T")).Pin();
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Tint = T.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(T->GetValue().Pin()) : nullptr;
		if (TestNotNull(TEXT("T is an archetype"), Tint.Get()))
		{
			TestEqual(TEXT("R was applied"), GetArchetypeFloat(*Tint, TEXT("R")).Get(-1.0), 1.0);
		}
	}

	// `module.name` is one spelling the writer itself uses; the parser gives it back as more than one identifier.
	const TSharedPtr<const FVerseCodeModelField> Q = Target->ImportFieldVerseText(
		TEXT("Q<public>:paste_tints.tint = paste_tints.tint{R := 0.5}")).Pin();
	if (TestNotNull(TEXT("A module-qualified name resolves as the type and as the value"), Q.Get()))
	{
		const TSharedPtr<const FVerseCodeModelArchetypeValue> QTint = Q.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Q->GetValue().Pin()) : nullptr;
		if (TestNotNull(TEXT("Q is an archetype"), QTint.Get()))
		{
			TestEqual(TEXT("Q.R was applied"), GetArchetypeFloat(*QTint, TEXT("R")).Get(-1.0), 0.5);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A imported class that does not fit, in any one part, leaves the class exactly as it was.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportClassRefusalsTest, "System.VerseCodeModel.Import.ClassRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportClassRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		paste_refusal_contract<public> := interface:
		    Label<public>:string = "unnamed"

		paste_refusal_dst<public> := class:
		    Existing<public>:int = 0
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("paste_refusal_dst"));
	if (!Target.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("A member whose type nothing resolves voids the import"), Target->ImportMembersVerseText(
		TEXT("src<public> := class:\n    Good<public>:int = 1\n    Bad<public>:no_such_type = no_such_type{}\n")).bOk);
	TestFalse(TEXT("A supertype the class cannot take voids the import"), Target->ImportMembersVerseText(
		TEXT("src<public> := class(paste_refusal_dst):\n    Good<public>:int = 1\n")).bOk);
	TestFalse(TEXT("A supertype that resolves and a member that does not leave no supertype behind"), Target->ImportMembersVerseText(
		TEXT("src<public> := class(paste_refusal_contract):\n    Bad<public>:no_such_type = no_such_type{}\n")).bOk);
	TestEqual(TEXT("No supertype was kept"), Target->GetSupertypes().Num(), 0);
	TestEqual(TEXT("No member was kept"), Target->GetFields().Num(), 1);

	TestFalse(TEXT("The dry run refuses a class with a member that does not fit"), Target->CanImportMembersVerseText(
		TEXT("src<public> := class(paste_refusal_contract):\n    Bad<public>:no_such_type = no_such_type{}\n")).bOk);
	TestTrue(TEXT("The dry run accepts a class that fits, its override of the imported supertype's member included"), Target->CanImportMembersVerseText(
		TEXT("src<public> := class(paste_refusal_contract):\n    Label<override>:string = \"x\"\n")).bOk);
	TestEqual(TEXT("The dry run added no supertype"), Target->GetSupertypes().Num(), 0);

	const int32 NumFunctionsBefore = Target->GetFunctions().Num();
	TestEqual(TEXT("The two data members imported"), ImportMembersCountingFields(*Target,
		TEXT("src<public> := class:\n    Existing<public>:int = 5\n    F<public>():void = {}\n    Other<public>:int = 2\n")), 2);
	TestEqual(TEXT("And the function with them"), Target->GetFunctions().Num(), NumFunctionsBefore + 1);

	const TSharedPtr<const FVerseCodeModelField> Existing = Target->GetField(TEXT("Existing")).Pin();
	const TSharedPtr<const FVerseCodeModelField> Renamed = Target->GetField(TEXT("Existing1")).Pin();
	if (TestNotNull(TEXT("The taken name gained a suffix"), Renamed.Get()) && TestNotNull(TEXT("The original stayed"), Existing.Get()))
	{
		const TSharedPtr<const FVerseCodeModelIntValue> RenamedValue = CastNode<FVerseCodeModelIntValue>(Renamed->GetValue().Pin());
		const TSharedPtr<const FVerseCodeModelIntValue> ExistingValue = CastNode<FVerseCodeModelIntValue>(Existing->GetValue().Pin());
		TestEqual(TEXT("The imported member holds its value"), RenamedValue.IsValid() ? RenamedValue->GetValue() : INDEX_NONE, static_cast<int64>(5));
		TestEqual(TEXT("The original is untouched"), ExistingValue.IsValid() ? ExistingValue->GetValue() : INDEX_NONE, static_cast<int64>(0));
	}

	const TSharedPtr<FVerseCodeModelIntValue> ExistingMutable = FindMutableFieldValue<FVerseCodeModelIntValue>(*this, *Target, TEXT("Existing"));
	if (ExistingMutable.IsValid())
	{
		TestFalse(TEXT("A class is not a value"), ExistingMutable->ImportVerseText(TEXT("src<public> := class:\n    A<public>:int = 1\n")).bOk);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A copied class imports as a new class: created, filled, shown as editable; a misfit leaves nothing behind.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportNewClassTest, "System.VerseCodeModel.Import.NewClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportNewClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		paste_new_contract<public> := interface:
		    Label<public>:string = "unnamed"

		paste_new_src<public> := class(paste_new_contract):
		    A<public>:int = 1
		    Label<override>:string = "src"
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Source = Scope.FindSubjectClass(*this, TEXT("paste_new_src"));
	if (!Source.IsValid())
	{
		return false;
	}

	const FString Copied = CodeModel.Text().ExportClassText(Source->GetVersePath());
	TestEqual(TEXT("The copied class's name is read"), CodeModel.Text().GetClassNameFromText(Copied), FString(TEXT("paste_new_src")));
	TestTrue(TEXT("A member is not a class"), CodeModel.Text().GetClassNameFromText(TEXT("A<public>:int = 1")).IsEmpty());
	TestTrue(TEXT("A value is not a class"), CodeModel.Text().GetClassNameFromText(TEXT("42")).IsEmpty());

	// Suffixed per run: an added class stays in the editor session, so a second run must not find the name taken.
	const FString NewName = TEXT("paste_new_copy_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const UE::Core::FVersePath NewVersePath = FVerseCodeModelTestScope::MakeTestVersePath(NewName);

	TestTrue(TEXT("A misfit creates nothing"), !CodeModel.Text().ImportClassText(
		TEXT("src<public> := class:\n    Bad<public>:no_such_type = no_such_type{}\n"), NewVersePath));
	TestFalse(TEXT("The path stays unknown"), CodeModel.Query().HasVersePath(NewVersePath));

	TestFalse(TEXT("A taken path is refused"), CodeModel.Text().ImportClassText(Copied, Source->GetVersePath()).bOk);
	TestEqual(TEXT("The taken class is untouched"), Source->GetFields().Num(), 2);

	if (!TestTrue(TEXT("The copied class imports as a new class"), CodeModel.Text().ImportClassText(Copied, NewVersePath).bOk))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Created = CodeModel.FindClass(NewVersePath).Pin();
	if (!TestNotNull(TEXT("The new class is open"), Created.Get()))
	{
		return false;
	}

	TestEqual(TEXT("Both members came over"), Created->GetFields().Num(), 2);
	TestEqual(TEXT("The supertype came over"), Created->GetSupertypes().Num(), 1);
	TestTrue(TEXT("The new class is a path the model knows"), CodeModel.Query().HasVersePath(NewVersePath));
	TestTrue(TEXT("The new class is editable"), CodeModel.Source().IsSourceTextEditable(NewVersePath));

	TestTrue(TEXT("A class added to a file of its own has no file text yet"), CodeModel.Source().GetSourceText(NewVersePath).IsEmpty());

	FString NewSource;
	TestTrue(TEXT("Its source regenerates"), CodeModel.Source().RegenerateClassSourceText(NewVersePath, NewSource));
	const FString Regenerated = StripWhitespace(NewSource);
	TestTrue(TEXT("Its source declares it with the supertype"), Regenerated.Contains(NewName + TEXT("<public>:=class(paste_new_contract)")));
	TestTrue(TEXT("Its source declares A"), Regenerated.Contains(TEXT("A<public>:int=1")));
	TestTrue(TEXT("Its source overrides Label"), Regenerated.Contains(TEXT("Label<override>:string=\"src\"")));

	const UE::Core::FVersePath EmptyVersePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("paste_new_empty_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	TestTrue(TEXT("A class with nothing in it still imports"), CodeModel.Text().ImportClassText(TEXT("src<public> := class {}\n"), EmptyVersePath).bOk);
	const TSharedPtr<FVerseCodeModelClass> Empty = CodeModel.FindClass(EmptyVersePath).Pin();
	if (TestNotNull(TEXT("The empty class is open"), Empty.Get()))
	{
		TestEqual(TEXT("With no members"), Empty->GetFields().Num(), 0);
	}

	const FString InterfaceName = TEXT("paste_new_interface_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const UE::Core::FVersePath InterfaceVersePath = FVerseCodeModelTestScope::MakeTestVersePath(InterfaceName);
	TestTrue(TEXT("An interface imports"), CodeModel.Text().ImportClassText(TEXT("src<public> := interface:\n    var Speed<public>:float = 10.0\n"), InterfaceVersePath).bOk);
	const TSharedPtr<FVerseCodeModelClass> Interface = CodeModel.FindClass(InterfaceVersePath).Pin();
	if (TestNotNull(TEXT("The interface is open"), Interface.Get()))
	{
		TestTrue(TEXT("As an interface"), Interface->GetClassKind() == EVerseCodeModelClassKind::Interface);
		FString InterfaceSource;
		TestTrue(TEXT("Its source regenerates"), CodeModel.Source().RegenerateClassSourceText(InterfaceVersePath, InterfaceSource));
		TestTrue(TEXT("Its source declares it as an interface"), StripWhitespace(InterfaceSource).Contains(InterfaceName + TEXT("<public>:=interface:")));
	}

	const FString StructName = TEXT("paste_new_struct_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const UE::Core::FVersePath StructVersePath = FVerseCodeModelTestScope::MakeTestVersePath(StructName);
	TestTrue(TEXT("A struct imports"), CodeModel.Text().ImportClassText(TEXT("src<public> := struct:\n    Width<public>:float = 1.0\n    Height<public>:int = 2\n"), StructVersePath).bOk);
	const TSharedPtr<FVerseCodeModelClass> Struct = CodeModel.FindClass(StructVersePath).Pin();
	if (TestNotNull(TEXT("The struct is open"), Struct.Get()))
	{
		TestTrue(TEXT("As a struct"), Struct->GetClassKind() == EVerseCodeModelClassKind::Struct);
		TestEqual(TEXT("With its fields"), Struct->GetFields().Num(), 2);
		TestTrue(TEXT("Instantiable"), Struct->CanInstantiate());
		FString StructSource;
		if (TestTrue(TEXT("Its source regenerates"), CodeModel.Source().RegenerateClassSourceText(StructVersePath, StructSource)))
		{
			const FString Stripped = StripWhitespace(StructSource);
			TestTrue(TEXT("Its source declares it as a struct"), Stripped.Contains(StructName + TEXT("<public>:=struct:")));
			TestTrue(TEXT("With its fields"), Stripped.Contains(TEXT("Width<public>:float=1.0")) && Stripped.Contains(TEXT("Height<public>:int=2")));

			const FVerseCodeModelTestScope Rebuilt(StructSource);
			if (Rebuilt.ReportCompiled(*this))
			{
				const TSharedPtr<FVerseCodeModelClass> Built = Rebuilt.FindSubjectClass(*this, StructName);
				TestTrue(TEXT("Compiled as a struct"), Built.IsValid() && Built->GetClassKind() == EVerseCodeModelClassKind::Struct);
			}
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelImportForgottenClassTest, "System.VerseCodeModel.Import.ForgottenClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelImportForgottenClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("import_forgotten_existing<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("import_forgotten_subject"));
	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	// Kept past the removal, as a panel that has not heard of it yet would.
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("The added class resolves"), Class.Get()))
	{
		return false;
	}

	const FString FieldText = TEXT("Depth<public>:float = 2.0");
	const FString FunctionText = TEXT("Twice<public>(X:int):int = X * 2");
	TestTrue(TEXT("A held class takes a field"), Class->ImportFieldVerseText(TEXT("Count<public>:int = 1")).IsValid());
	const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableFields().Num() == 1 ? Class->GetMutableFields()[0].ToSharedPtr() : nullptr;
	if (!TestNotNull(TEXT("The field is there"), Count.Get()))
	{
		return false;
	}
	TestTrue(TEXT("A held class's field exports"), Count->ExportVerseText().IsSet());

	TestTrue(TEXT("The class is removed"), CodeModel.RemoveClass(ClassPath).bOk);
	TestFalse(TEXT("The model no longer holds it"), CodeModel.Held().FindClass(ClassPath).IsValid());

	const FVerseCodeModelResult CanField = Class->CanImportFieldVerseText(FieldText);
	TestFalse(TEXT("The dry run refuses a field"), CanField.bOk);
	TestTrue(TEXT("And says the class is not held"), CanField.Reason.ToString().Contains(TEXT("is not a class the code model holds")));
	TestFalse(TEXT("The dry run refuses a function"), Class->CanImportFunctionVerseText(FunctionText).bOk);

	const TVerseCodeModelNodeResult<FVerseCodeModelField> Fields = Class->ImportFieldVerseText(FieldText);
	TestFalse(TEXT("A field is refused"), Fields.IsValid());
	TestFalse(TEXT("The dry run refuses a class text"), Class->CanImportMembersVerseText(TEXT("src<public> := class:\n    A<public>:int = 1\n")).bOk);
	TestFalse(TEXT("A class text is refused"), Class->ImportMembersVerseText(TEXT("src<public> := class:\n    A<public>:int = 1\n")).bOk);
	TestEqual(TEXT("With the dry run's reason"), Fields.Reason.ToString(), CanField.Reason.ToString());
	TestFalse(TEXT("A function is refused"), Class->ImportFunctionVerseText(FunctionText).IsValid());
	TestEqual(TEXT("Nothing was added to the fields"), Class->GetFields().Num(), 1);
	TestEqual(TEXT("Nor to the functions"), Class->GetFunctions().Num(), 0);
	TestFalse(TEXT("Its field no longer exports"), Count->ExportVerseText().IsSet());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
