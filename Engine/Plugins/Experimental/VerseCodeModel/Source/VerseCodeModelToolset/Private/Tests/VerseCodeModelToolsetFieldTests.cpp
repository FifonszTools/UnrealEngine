// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::FieldTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/** Fields of every declaration form the field reads tell apart, and a subclass overriding one. */
const TCHAR* FieldSnippet = TEXT(R"(
	vf_base<public> := class:
	    Size<public>:int = 1
	    var Count<public>:int = 0
	    var<private> Locked<public>:int = 2
	    Bare<public>:int
	    Pick<public>(X:int):int = X
	    Pick<public>(X:float):float = X

	vf_sub<public> := class(vf_base):
	    Size<override>:int = 3

	vf_shape<public> := struct:
	    Width<public>:int = 1
)");

/** A field read and set through accessors, which needs /Verse.org/Verse for `accessor`. */
const TCHAR* AccessorSnippet = TEXT(R"(
	vfx_holder<public> := class:
	    var Guarded<public><getter(GetGuarded)><setter(SetGuarded)>:int
	    GetGuarded(:accessor)<transacts>:int = 0
	    SetGuarded(:accessor, :int)<transacts>:void = false
)");

/** Attribute classes for data members, which only code under an Epic root may declare, in each form a member writes. */
const TCHAR* FieldAttributeSnippet = TEXT(R"(
	@attribscope_data
	vfa_bound<public> := class<computes>(attribute):
	    Parameter<public>:string = ""
	    Scale<public>:int = 1

	@attribscope_data
	vfa_marker<public> := class<computes>(attribute) {}

	@attribscope_class
	vfa_class_only<public> := class<computes>(attribute) {}

	@attribscope_data
	vfa_named_attribute<public> := class<computes>(attribute):
	    Name<public>:string

	vfa_named<public><constructor>(Name:string)<computes> := vfa_named_attribute:
	    Name := Name

	vfa_subject<public> := class:
	    @vfa_bound{Parameter := "Rate"}
	    Bound<public>:int = 1

	    Plain<public>:int = 2
)");

const FVerseCodeModelFieldInfo* FindField(const TArray<FVerseCodeModelFieldInfo>& Fields, const TCHAR* Name)
{
	return Fields.FindByPredicate([Name](const FVerseCodeModelFieldInfo& Field) { return Field.Name == Name; });
}

} // namespace UE::VerseCodeModel::Toolset::FieldTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFieldReadsTest, "System.VerseCodeModelToolset.FieldReads", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFieldReadsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::FieldTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(FieldSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Base = Scope.Path(TEXT("vf_base"));
	const FString Sub = Scope.Path(TEXT("vf_sub"));
	const FString Errors = CaptureRaisedErrors([this, &Scope, &Base, &Sub]()
	{
		// Found by its own path.
		const FVerseCodeModelFieldInfo Size = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_base/Size")));
		TestTrue(TEXT("A field found by its own path"), Size.Name == TEXT("Size") && Size.VersePath == Scope.Path(TEXT("vf_base/Size")) && Size.ValueText == TEXT("1"));
		TestTrue(TEXT("With an initializer, no accessors, overriding nothing"), Size.bHasInitializer && !Size.bHasAccessors && Size.OverriddenVersePath.IsEmpty());
		TestEqual(TEXT("Compiled at its path"), Size.SourceVersePath, Scope.Path(TEXT("vf_base/Size")));
		TestFalse(TEXT("A declaration of a type alone has no initializer"), UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_base/Bare"))).bHasInitializer);

		// The level a var is set at.
		const FVerseCodeModelFieldInfo Locked = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_base/Locked")));
		TestTrue(TEXT("var<private> is stated"), Locked.VarAccessInfo.bIsExplicit && Locked.VarAccessInfo.Level == EVerseCodeModelAccess::Private);
		TestFalse(TEXT("A var that states none"), UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_base/Count"))).VarAccessInfo.bIsExplicit);

		// An override: what it overrides, and pending until a save.
		const FVerseCodeModelFieldInfo SubSize = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_sub/Size")));
		TestEqual(TEXT("The override names the member it overrides"), SubSize.OverriddenVersePath, Scope.Path(TEXT("vf_base/Size")));
		TestFalse(TEXT("An override the source declares is not pending"), SubSize.bIsOverridePending);
		UVerseCodeModelTools::OverrideField(Sub, TEXT("Count"));
		const FVerseCodeModelFieldInfo* Pending = FindField(UVerseCodeModelTools::GetFields(Sub), TEXT("Count"));
		TestTrue(TEXT("An override made this session is pending"), Pending != nullptr && Pending->bIsOverridePending);
		UVerseCodeModelTools::ClearFieldOverride(Sub, TEXT("Count"));
		const FVerseCodeModelFieldInfo* Cleared = FindField(UVerseCodeModelTools::GetFields(Sub, EVerseCodeModelFieldFilter::All), TEXT("Count"));
		TestTrue(TEXT("Dropped, the member is the base's again"), Cleared != nullptr && Cleared->bIsInherited);

		// A rename leaves the compiled path behind.
		UVerseCodeModelTools::RenameField(Base, TEXT("Bare"), TEXT("Plain"));
		const FVerseCodeModelFieldInfo Renamed = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_base/Plain")));
		TestEqual(TEXT("A renamed field keeps the path it was built under"), Renamed.SourceVersePath, Scope.Path(TEXT("vf_base/Bare")));

		// Names in the class.
		const FVerseCodeModelMemberNameInfo OwnName = UVerseCodeModelTools::GetMemberNameInfo(Sub, TEXT("Size"));
		TestTrue(TEXT("A name the class declares itself"), OwnName.bIsDeclaredOwn && OwnName.bIsDeclared && !OwnName.bIsAmbiguous);
		const FVerseCodeModelMemberNameInfo Inherited = UVerseCodeModelTools::GetMemberNameInfo(Sub, TEXT("Locked"));
		TestTrue(TEXT("A name it inherits"), !Inherited.bIsDeclaredOwn && Inherited.bIsDeclared);
		TestTrue(TEXT("An overloaded name is ambiguous"), UVerseCodeModelTools::GetMemberNameInfo(Base, TEXT("Pick")).bIsAmbiguous);
		TestFalse(TEXT("A name nothing declares"), UVerseCodeModelTools::GetMemberNameInfo(Base, TEXT("Nothing")).bIsDeclared);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	{
		const FToolsetTestScope AccessorScope(AccessorSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") });
		if (AccessorScope.ReportCompiled(*this))
		{
			FVerseCodeModelFieldInfo Guarded;
			TestEqual(TEXT("The accessor field reads"), CaptureRaisedErrors([&Guarded, &AccessorScope]() { Guarded = UVerseCodeModelTools::GetFieldInfo(AccessorScope.Path(TEXT("vfx_holder/Guarded"))); }), FString());
			TestTrue(TEXT("A field with a getter and a setter has accessors"), Guarded.bHasAccessors);
		}
	}

	TestTrue(TEXT("A field a class only inherits is not found under its path"),
		CaptureRaisedErrors([&Scope]() { UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_sub/Locked"))); }).Contains(TEXT("No field at Verse path")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFieldEditsTest, "System.VerseCodeModelToolset.FieldEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFieldEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::FieldTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(FieldSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Base = Scope.Path(TEXT("vf_base"));
	const FString Sub = Scope.Path(TEXT("vf_sub"));
	const FString Shape = Scope.Path(TEXT("vf_shape"));
	const TArray<FString> Module = { TEXT("/vcm_tests") };

	const FString Errors = CaptureRaisedErrors([this, &Scope, &Base, &Sub, &Shape, &Module]()
	{
		// Checks, each allowed and refused.
		TestTrue(TEXT("A field may become a var"), UVerseCodeModelTools::CanSetFieldStorage(Base, TEXT("Size"), EVerseCodeModelFieldStorage::Var).bAllowed);
		const FVerseCodeModelCheckResult OverrideVar = UVerseCodeModelTools::CanSetFieldStorage(Sub, TEXT("Size"), EVerseCodeModelFieldStorage::Var);
		TestTrue(*FString::Printf(TEXT("Not an override: %s"), *OverrideVar.Reason), !OverrideVar.bAllowed && !OverrideVar.Reason.IsEmpty());
		TestFalse(TEXT("Nor a struct member"), UVerseCodeModelTools::CanSetFieldStorage(Shape, TEXT("Width"), EVerseCodeModelFieldStorage::Var).bAllowed);

		TestTrue(TEXT("A field may be made private"), UVerseCodeModelTools::CanSetFieldAccess(Base, TEXT("Size"), EVerseCodeModelAccess::Private).bAllowed);
		TestFalse(TEXT("Not a struct member"), UVerseCodeModelTools::CanSetFieldAccess(Shape, TEXT("Width"), EVerseCodeModelAccess::Private).bAllowed);
		TestFalse(TEXT("Not an override"), UVerseCodeModelTools::CanSetFieldAccess(Sub, TEXT("Size"), EVerseCodeModelAccess::Private).bAllowed);
		TestTrue(TEXT("scoped is asked with its modules"), UVerseCodeModelTools::CanSetFieldAccess(Base, TEXT("Size"), EVerseCodeModelAccess::Scoped).Reason.Contains(TEXT("CanSetFieldScopedAccess")));
		TestTrue(TEXT("A scoped level with its module may be set"), UVerseCodeModelTools::CanSetFieldScopedAccess(Base, TEXT("Size"), Module).bAllowed);
		TestFalse(TEXT("Not on an override"), UVerseCodeModelTools::CanSetFieldScopedAccess(Sub, TEXT("Size"), Module).bAllowed);

		// The edits.
		UVerseCodeModelTools::SetFieldScopedAccess(Base, TEXT("Size"), Module);
		const FVerseCodeModelFieldInfo Size = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_base/Size")));
		TestTrue(TEXT("The field is scoped to the module"), Size.Access == EVerseCodeModelAccess::Scoped && Size.AccessInfo.Scopes == Module);

		UVerseCodeModelTools::SetFieldVarAccess(Base, TEXT("Count"), EVerseCodeModelAccess::Protected);
		const FVerseCodeModelFieldInfo Count = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_base/Count")));
		TestTrue(TEXT("The var states its level"), Count.VarAccessInfo.bIsExplicit && Count.VarAccessInfo.Level == EVerseCodeModelAccess::Protected && Count.VarAccessInfo.bIsChanged);
		UVerseCodeModelTools::SetFieldVarScopedAccess(Base, TEXT("Locked"), Module);
		TestEqual(TEXT("A var scoped to the module"), UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_base/Locked"))).VarAccessInfo.Scopes, Module);
		UVerseCodeModelTools::ClearFieldVarAccess(Base, TEXT("Locked"));
		TestFalse(TEXT("And cleared"), UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vf_base/Locked"))).VarAccessInfo.bIsExplicit);

		// What a member declaration text fits.
		TestTrue(TEXT("A field declaration fits the class"), UVerseCodeModelTools::CanImportMemberText(Base, TEXT("Extra<public>:int = 4")));
		TestTrue(TEXT("A function declaration too"), UVerseCodeModelTools::CanImportMemberText(Base, TEXT("Twice<public>(X:int):int = X * 2")));
		TestFalse(TEXT("Text that declares no member does not"), UVerseCodeModelTools::CanImportMemberText(Base, TEXT("not a declaration (")));
	});
	TestEqual(TEXT("No check raised for a refusal"), Errors, FString());

	FString Source;
	if (Scope.RegenerateAndRecompile(*this, TEXT("vf_base"), Source))
	{
		const FString Stripped = RemoveWhitespace(Source);
		TestTrue(TEXT("The scoped field is written"), Stripped.Contains(TEXT("Size<scoped{/vcm_tests}>:int=1")));
		TestTrue(TEXT("The var's level is written"), Stripped.Contains(TEXT("var<protected>Count<public>:int=0")));
		TestTrue(TEXT("The cleared one is written with none"), Stripped.Contains(TEXT("varLocked<public>:int=2")));
	}

	const FString Refusals = CaptureRaisedErrors([&Base, &Sub]()
	{
		UVerseCodeModelTools::SetFieldVarAccess(Base, TEXT("Size"), EVerseCodeModelAccess::Private);
		UVerseCodeModelTools::CanSetFieldStorage(Base, TEXT("Missing"), EVerseCodeModelFieldStorage::Var);
	});
	TestTrue(TEXT("A field that is no var takes no var level"), Refusals.Contains(TEXT("Cannot change the var access of")));
	TestTrue(TEXT("A check raises for a member the class does not declare"), Refusals.Contains(TEXT("declares no member 'Missing'")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFieldAttributesTest, "System.VerseCodeModelToolset.FieldAttributes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFieldAttributesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::FieldTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(FieldAttributeSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vfa_subject"));
	const FString Bound = Scope.Path(TEXT("vfa_bound"));
	const FString Marker = Scope.Path(TEXT("vfa_marker"));
	const FString ClassOnly = Scope.Path(TEXT("vfa_class_only"));
	const FString Named = Scope.Path(TEXT("vfa_named"));

	const FString Errors = CaptureRaisedErrors([this, &Scope, &Subject, &Bound, &Marker, &Named]()
	{
		const FVerseCodeModelFieldInfo BoundField = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vfa_subject/Bound")));
		if (TestEqual(TEXT("One attribute"), BoundField.AttributeInfos.Num(), 1))
		{
			TestEqual(TEXT("Of its class"), BoundField.AttributeInfos[0].ClassVersePath, Bound);
			TestTrue(*FString::Printf(TEXT("With its arguments: %s"), *BoundField.AttributeInfos[0].ArgumentsText), RemoveWhitespace(BoundField.AttributeInfos[0].ArgumentsText).Contains(TEXT("Parameter:=\"Rate\"")));
		}

		TestTrue(TEXT("A data attribute may be added"), UVerseCodeModelTools::CanAddFieldAttribute(Subject, TEXT("Plain"), Marker).bAllowed);
		UVerseCodeModelTools::AddFieldAttribute(Subject, TEXT("Plain"), Marker);
		UVerseCodeModelTools::AddFieldAttribute(Subject, TEXT("Plain"), Bound, TEXT("vfa_bound{Scale := 4}"));
		const FVerseCodeModelFieldInfo Plain = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vfa_subject/Plain")));
		TestEqual(TEXT("Both are added"), Plain.AttributeInfos.Num(), 2);
		TestFalse(TEXT("Not twice"), UVerseCodeModelTools::CanAddFieldAttribute(Subject, TEXT("Plain"), Marker).bAllowed);
		const FVerseCodeModelCheckResult Constructed = UVerseCodeModelTools::CanAddFieldAttribute(Subject, TEXT("Plain"), Named, TEXT("\"Rate\""));
		TestTrue(TEXT("A string argument through a constructor is allowed, unverified"), Constructed.bAllowed && Constructed.bUnverified);
		UVerseCodeModelTools::AddFieldAttribute(Subject, TEXT("Plain"), Named, TEXT("\"Rate\""));
		const FVerseCodeModelFieldInfo WithNamed = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vfa_subject/Plain")));
		TestTrue(TEXT("It reads back with its argument"), WithNamed.AttributeInfos.ContainsByPredicate([&Named](const FVerseCodeModelAttributeInfo& Attribute) { return Attribute.VersePath == Named && Attribute.bHasArgument && Attribute.Argument == TEXT("Rate"); }));

		UVerseCodeModelTools::SetFieldAttributeValue(Subject, TEXT("Bound"), Bound, TEXT("Parameter"), TEXT("\"Speed\""));
		const FVerseCodeModelFieldInfo Edited = UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vfa_subject/Bound")));
		TestTrue(TEXT("The arguments are edited"), Edited.AttributeInfos.Num() == 1 && RemoveWhitespace(Edited.AttributeInfos[0].ArgumentsText).Contains(TEXT("Parameter:=\"Speed\"")));

		UVerseCodeModelTools::RemoveFieldAttribute(Subject, TEXT("Plain"), Marker);
		TestEqual(TEXT("One is taken off"), UVerseCodeModelTools::GetFieldInfo(Scope.Path(TEXT("vfa_subject/Plain"))).AttributeInfos.Num(), 2);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	FString Source;
	if (Scope.RegenerateAndRecompile(*this, TEXT("vfa_subject"), Source))
	{
		const FString Stripped = RemoveWhitespace(Source);
		TestTrue(TEXT("The edited arguments are written"), Stripped.Contains(TEXT("Parameter:=\"Speed\"")));
		TestTrue(*FString::Printf(TEXT("And the added ones:\n%s"), *Source), Stripped.Contains(TEXT("Scale:=4")) && Stripped.Contains(TEXT("@vfa_named(\"Rate\")")));
		TestFalse(TEXT("Not the one taken off"), Stripped.Contains(TEXT("@vfa_marker")));
	}

	const FVerseCodeModelCheckResult ClassOnlyCheck = UVerseCodeModelTools::CanAddFieldAttribute(Subject, TEXT("Plain"), ClassOnly);
	TestTrue(*FString::Printf(TEXT("A class attribute is refused on a field: %s"), *ClassOnlyCheck.Reason), !ClassOnlyCheck.bAllowed && !ClassOnlyCheck.Reason.IsEmpty());
	const FString Refusals = CaptureRaisedErrors([&Subject, &ClassOnly, &Bound]()
	{
		UVerseCodeModelTools::AddFieldAttribute(Subject, TEXT("Plain"), ClassOnly);
		UVerseCodeModelTools::RemoveFieldAttribute(Subject, TEXT("Bound"), ClassOnly);
		UVerseCodeModelTools::SetFieldAttributeValue(Subject, TEXT("Plain"), ClassOnly, FString(), TEXT("1"));
	});
	TestTrue(TEXT("Adding a refused attribute raises"), Refusals.Contains(TEXT("Cannot add the attribute")));
	TestTrue(TEXT("Removing one the field does not have raises"), Refusals.Contains(TEXT("Cannot remove the attribute")));
	TestTrue(TEXT("Editing one it does not have raises"), Refusals.Contains(TEXT("has no attribute of")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
