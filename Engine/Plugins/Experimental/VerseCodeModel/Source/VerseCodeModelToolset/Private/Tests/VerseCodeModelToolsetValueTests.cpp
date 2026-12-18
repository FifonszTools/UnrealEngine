// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::ValueTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/** A value of every kind the value reads tell apart, and module-level constants an initializer may name. */
const TCHAR* ValueSnippet = TEXT(R"(
	using { /Verse.org/Assets }

	vv_limit<public>:float = 3.5

	vv_other_limit<public>:float = 7.0

	vv_count<public>:int = 4

	vv_kind<public> := enum:
	    Red
	    Green

	vv_base_part<public> := class<concrete>:
	    Size<public>:int = 1

	vv_part<public> := class<concrete>(vv_base_part):
	    Color<public>:int = 2

	vv_circle<public> := class<concrete>:
	    Radius<public>:float = 1.0

	vv_holder<public> := class<concrete>:
	    Thing<public>:any = vv_circle{}

	vv_subject<public> := class:
	    Counts<public>:[]int = array{1, 2, 3}
	    Scores<public>:[string]int = map{"a" => 1, "b" => 2}
	    Maybe<public>:?int = false
	    Part<public>:vv_part = vv_part{}
	    Holder<public>:vv_holder = vv_holder{}
	    Mesh<public>:mesh = MakeAsset(mesh, "/Game/Meshes/Cube.Cube")
	    Kind<public>:vv_kind = vv_kind.Red
	    Limit<public>:float = vv_limit
	    Scaled<public>:float = vv_limit * 2.0
)");

FString ValueText(const FString& ClassVersePath, const TCHAR* ValuePath)
{
	return RemoveWhitespace(UVerseCodeModelTools::GetValueText(ClassVersePath, ValuePath));
}

} // namespace UE::VerseCodeModel::Toolset::ValueTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetValueReadsTest, "System.VerseCodeModelToolset.ValueReads", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetValueReadsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ValueTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(ValueSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vv_subject"));
	const FString Errors = CaptureRaisedErrors([this, &Scope, &Subject]()
	{
		const FVerseCodeModelValueInfo Kind = UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Kind"));
		TestEqual(TEXT("A reference names its enumerator"), Kind.ReferencedVersePath, Scope.Path(TEXT("vv_kind/Red")));
		TestEqual(TEXT("And displays it"), Kind.DisplayText, FString(TEXT("Red")));

		const FVerseCodeModelValueInfo Mesh = UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Mesh"));
		TestEqual(TEXT("An asset names its object"), Mesh.AssetObjectPath, FString(TEXT("/Game/Meshes/Cube.Cube")));
		TestTrue(*FString::Printf(TEXT("Of its asset class: %s"), *Mesh.AssetClassVersePath), Mesh.AssetClassVersePath.EndsWith(TEXT("/mesh")));

		const FVerseCodeModelValueInfo Limit = UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Limit"));
		TestEqual(TEXT("An initializer naming a constant gives its expression"), RemoveWhitespace(Limit.ExpressionText), FString(TEXT("vv_limit")));
		TestEqual(TEXT("And the constant it names"), Limit.NamedDefinitionVersePath, Scope.Path(TEXT("vv_limit")));
		const FVerseCodeModelValueInfo Scaled = UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Scaled"));
		TestTrue(TEXT("Arithmetic names none"), RemoveWhitespace(Scaled.ExpressionText) == TEXT("vv_limit*2.0") && Scaled.NamedDefinitionVersePath.IsEmpty());

		const FVerseCodeModelValueInfo Thing = UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Holder.Thing"));
		TestTrue(*FString::Printf(TEXT("An unsupported value says what the compiler had: %s"), *Thing.AstNodeName), Thing.Kind == EVerseCodeModelNodeKind::Unsupported && !Thing.AstNodeName.IsEmpty());

		const FVerseCodeModelValueInfo Before = UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Counts.0"));
		TestTrue(TEXT("Unedited, with no original"), !Before.bIsEdited && Before.OriginalDisplayText.IsEmpty() && Before.DisplayText == TEXT("1"));
		UVerseCodeModelTools::SetValue(Subject, TEXT("Counts.0"), TEXT("7"));
		const FVerseCodeModelValueInfo After = UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Counts.0"));
		TestTrue(TEXT("Edited, keeping what it was"), After.bIsEdited && After.bIsModified && After.DisplayText == TEXT("7") && After.OriginalDisplayText == TEXT("1"));

		const FVerseCodeModelValueInfo Parsed = UVerseCodeModelTools::ParseValueText(Subject, TEXT("[]int"), TEXT("array{4, 5}"));
		TestTrue(TEXT("Text parsed as a value of a type, set nowhere"), Parsed.Kind == EVerseCodeModelNodeKind::Array && Parsed.ElementNames.Num() == 2 && RemoveWhitespace(Parsed.DisplayText).Contains(TEXT("4")));
		TestEqual(TEXT("The field it looks like is left as it was"), ValueText(Subject, TEXT("Counts")), FString(TEXT("array{7,2,3}")));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	const FString BadParse = CaptureRaisedErrors([&Subject]() { UVerseCodeModelTools::ParseValueText(Subject, TEXT("[]int"), TEXT("\"not an array\"")); });
	TestTrue(TEXT("Text that is no value of the type raises"), BadParse.Contains(TEXT("is not a value of '[]int'")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetValueEditsTest, "System.VerseCodeModelToolset.ValueEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetValueEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ValueTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(ValueSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vv_subject"));
	const FString Errors = CaptureRaisedErrors([this, &Scope, &Subject]()
	{
		TestEqual(TEXT("An element inserted names its place"), UVerseCodeModelTools::InsertArrayElement(Subject, TEXT("Counts"), 1), FString(TEXT("Counts.1")));
		TestEqual(TEXT("Between the others"), ValueText(Subject, TEXT("Counts")), FString(TEXT("array{1,0,2,3}")));
		UVerseCodeModelTools::MoveArrayElement(Subject, TEXT("Counts.0"), 3);
		TestEqual(TEXT("An element moved to the end"), ValueText(Subject, TEXT("Counts")), FString(TEXT("array{0,2,3,1}")));

		TestEqual(TEXT("An entry inserted first"), UVerseCodeModelTools::InsertMapEntry(Subject, TEXT("Scores"), 0), FString(TEXT("Scores.0")));
		UVerseCodeModelTools::SetValue(Subject, TEXT("Scores.0.0"), TEXT("\"z\""));
		TestEqual(TEXT("Before the others"), ValueText(Subject, TEXT("Scores")), FString(TEXT("map{\"z\"=>0,\"a\"=>1,\"b\"=>2}")));
		UVerseCodeModelTools::MoveMapEntry(Subject, TEXT("Scores.2"), 0);
		TestEqual(TEXT("An entry moved first"), ValueText(Subject, TEXT("Scores")), FString(TEXT("map{\"b\"=>2,\"z\"=>0,\"a\"=>1}")));

		TestEqual(TEXT("An option set holds a value"), UVerseCodeModelTools::SetOption(Subject, TEXT("Maybe")), FString(TEXT("Maybe.Value")));
		UVerseCodeModelTools::SetValue(Subject, TEXT("Maybe.Value"), TEXT("9"));
		TestEqual(TEXT("Which SetValue sets"), ValueText(Subject, TEXT("Maybe")), FString(TEXT("option{9}")));
		UVerseCodeModelTools::UnsetOption(Subject, TEXT("Maybe"));
		TestEqual(TEXT("Unset, it is false"), ValueText(Subject, TEXT("Maybe")), FString(TEXT("false")));

		TestTrue(TEXT("An inherited member the archetype leaves unwritten"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Part.Size")).Kind == EVerseCodeModelNodeKind::UnknownDefault);
		UVerseCodeModelTools::AddMemberInitializer(Subject, TEXT("Part.Size"));
		UVerseCodeModelTools::SetValue(Subject, TEXT("Part.Size"), TEXT("5"));
		TestTrue(TEXT("Given a value, the archetype writes it"), ValueText(Subject, TEXT("Part")).Contains(TEXT("Size:=5")));

		UVerseCodeModelTools::SetAssetObjectPath(Subject, TEXT("Mesh"), TEXT("/Game/Meshes/Sphere.Sphere"));
		TestEqual(TEXT("The asset names another object"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Mesh")).AssetObjectPath, FString(TEXT("/Game/Meshes/Sphere.Sphere")));
		UVerseCodeModelTools::SetReferencedVersePath(Subject, TEXT("Kind"), Scope.Path(TEXT("vv_kind/Green")));
		TestEqual(TEXT("The reference names another enumerator"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Kind")).ReferencedVersePath, Scope.Path(TEXT("vv_kind/Green")));

		UVerseCodeModelTools::SetValueExpression(Subject, TEXT("Scaled"), TEXT("vv_limit * 3.0"));
		TestEqual(TEXT("The expression is replaced"), RemoveWhitespace(UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Scaled")).ExpressionText), FString(TEXT("vv_limit*3.0")));
		UVerseCodeModelTools::NameValueDefinition(Subject, TEXT("Limit"), Scope.Path(TEXT("vv_other_limit")));
		TestEqual(TEXT("The initializer names another constant"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Limit")).NamedDefinitionVersePath, Scope.Path(TEXT("vv_other_limit")));

		TestTrue(TEXT("A value text that fits"), UVerseCodeModelTools::CanImportValueText(Subject, TEXT("Counts"), TEXT("array{1}")));
		TestFalse(TEXT("And one that does not"), UVerseCodeModelTools::CanImportValueText(Subject, TEXT("Counts"), TEXT("\"text\"")));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	FString Source;
	if (Scope.RegenerateAndRecompile(*this, TEXT("vv_subject"), Source))
	{
		const FString Stripped = RemoveWhitespace(Source);
		TestTrue(TEXT("The reordered array is written"), Stripped.Contains(TEXT("Counts<public>:[]int=array{0,2,3,1}")));
		TestTrue(TEXT("The other edits too"), Stripped.Contains(TEXT("Sphere.Sphere")) && Stripped.Contains(TEXT("vv_kind.Green")) && Stripped.Contains(TEXT("vv_limit*3.0")) && Stripped.Contains(TEXT("Limit<public>:float=vv_other_limit")));
	}

	// Renaming a member as an archetype holds it, which a rename of the member in its class does too: the class here does not
	// declare the new name, so nothing is saved after it.
	TestEqual(TEXT("The archetype member rename raises nothing"), CaptureRaisedErrors([&Subject]() { UVerseCodeModelTools::RenameArchetypeMember(Subject, TEXT("Part.Color"), TEXT("Hue")); }), FString());
	TestTrue(TEXT("The archetype lists the member under its new name"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Part")).ElementNames.Contains(TEXT("Hue")));

	const FString Refusals = CaptureRaisedErrors([&Subject]()
	{
		UVerseCodeModelTools::RenameArchetypeMember(Subject, TEXT("Part.Hue"), TEXT("Size"));
		UVerseCodeModelTools::SetAssetObjectPath(Subject, TEXT("Counts"), TEXT("/Game/X.X"));
		UVerseCodeModelTools::SetValueExpression(Subject, TEXT("Scaled"), TEXT("X := 1"));
		UVerseCodeModelTools::NameValueDefinition(Subject, TEXT("Limit"), TEXT("/vcm_tests/vv_count"));
		UVerseCodeModelTools::MoveArrayElement(Subject, TEXT("Counts.9"), 0);
	});
	TestTrue(TEXT("A name the archetype already holds is refused"), Refusals.Contains(TEXT("Cannot rename the archetype member")));
	TestTrue(TEXT("A value that is no asset is refused"), Refusals.Contains(TEXT("the value is not an asset")));
	TestTrue(TEXT("Text that is no initializer is refused"), Refusals.Contains(TEXT("Cannot set the expression of")));
	TestTrue(TEXT("A constant of another type is refused"), Refusals.Contains(TEXT("Cannot name a constant at")));
	TestTrue(TEXT("An element that is not there is refused"), Refusals.Contains(TEXT("Cannot move the array element")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetValueChecksTest, "System.VerseCodeModelToolset.ValueChecks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetValueChecksTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ValueTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(ValueSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vv_subject"));
	const FString Errors = CaptureRaisedErrors([this, &Scope, &Subject]()
	{
		TestTrue(TEXT("An archetype of a concrete class can be instantiated"), UVerseCodeModelTools::CanInstantiateValue(Subject, TEXT("Part")).bAllowed);
		TestTrue(TEXT("So can an array of ints"), UVerseCodeModelTools::CanInstantiateValue(Subject, TEXT("Counts")).bAllowed);
		const FVerseCodeModelCheckResult Thing = UVerseCodeModelTools::CanInstantiateValue(Subject, TEXT("Holder.Thing"));
		TestTrue(TEXT("Not a value the model has no form for, with the reason"), !Thing.bAllowed && !Thing.Reason.IsEmpty());

		TestTrue(TEXT("An expression may take arithmetic"), UVerseCodeModelTools::CanSetValueExpression(Subject, TEXT("Scaled"), TEXT("vv_limit + 1.0")).bAllowed);
		const FVerseCodeModelCheckResult Definition = UVerseCodeModelTools::CanSetValueExpression(Subject, TEXT("Scaled"), TEXT("X := 1"));
		TestTrue(*FString::Printf(TEXT("Not a definition: %s"), *Definition.Reason), !Definition.bAllowed && !Definition.Reason.IsEmpty());
		TestFalse(TEXT("Nor on a value held as a literal"), UVerseCodeModelTools::CanSetValueExpression(Subject, TEXT("Counts.0"), TEXT("1 + 1")).bAllowed);

		TestTrue(TEXT("A float constant may be named"), UVerseCodeModelTools::CanNameValueDefinition(Subject, TEXT("Limit"), Scope.Path(TEXT("vv_other_limit"))).bAllowed);
		const FVerseCodeModelCheckResult IntConstant = UVerseCodeModelTools::CanNameValueDefinition(Subject, TEXT("Limit"), Scope.Path(TEXT("vv_count")));
		TestTrue(*FString::Printf(TEXT("Not an int one: %s"), *IntConstant.Reason), !IntConstant.bAllowed && !IntConstant.Reason.IsEmpty());
	});
	TestEqual(TEXT("No check raised for a refusal"), Errors, FString());

	TestTrue(TEXT("A value path that names nothing raises"),
		CaptureRaisedErrors([&Subject]() { UVerseCodeModelTools::CanInstantiateValue(Subject, TEXT("Missing")); }).Contains(TEXT("has no value at 'Missing'")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
