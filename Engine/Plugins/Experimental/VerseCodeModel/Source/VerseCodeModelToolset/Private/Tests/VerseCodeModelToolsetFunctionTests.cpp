// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::FunctionTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/** Attribute classes for functions, which only code under an Epic root may declare, and a function overridden. */
const TCHAR* FunctionSnippet = TEXT(R"(
	@attribscope_function
	vfn_marker<public> := class<computes>(attribute) {}

	@attribscope_function
	vfn_tagged<public> := class<computes>(attribute):
	    Note<public>:string = ""

	@attribscope_data
	vfn_data_only<public> := class<computes>(attribute) {}

	vfn_base<public> := class:
	    Run<public>():void = {}
	    Twice<public>(X:int):int = X * 2

	vfn_sub<public> := class(vfn_base):
	    Run<override>():void = {}
)");

bool HasOwnFunction(const FString& ClassVersePath, const TCHAR* Name)
{
	return UVerseCodeModelTools::GetFunctions(ClassVersePath).ContainsByPredicate([Name](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == Name; });
}

} // namespace UE::VerseCodeModel::Toolset::FunctionTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFunctionReadsTest, "System.VerseCodeModelToolset.FunctionReads", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFunctionReadsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::FunctionTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(FunctionSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Errors = CaptureRaisedErrors([this, &Scope]()
	{
		const FVerseCodeModelFunctionInfo Twice = UVerseCodeModelTools::GetFunctionInfo(Scope.Path(TEXT("vfn_base/Twice")));
		TestTrue(TEXT("A function found by its own path"), Twice.Name == TEXT("Twice") && RemoveWhitespace(Twice.ParametersText) == TEXT("(X:int)"));
		TestTrue(TEXT("It overrides nothing, and carries no attribute"), Twice.OverriddenVersePath.IsEmpty() && Twice.AttributeInfos.IsEmpty());
		TestFalse(TEXT("By the signature the build gave it too"), UVerseCodeModelTools::GetFunctionInfo(Scope.Path(TEXT("vfn_base/Twice")), Twice.Signature).Name.IsEmpty());

		const FVerseCodeModelFunctionInfo SubRun = UVerseCodeModelTools::GetFunctionInfo(Scope.Path(TEXT("vfn_sub/Run")));
		TestEqual(TEXT("An override names the function it overrides"), SubRun.OverriddenVersePath, Scope.Path(TEXT("vfn_base/Run")));
		TestTrue(TEXT("And is one"), SubRun.Origin == EVerseCodeModelMemberOrigin::Override);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	TestTrue(TEXT("A function a class only inherits is not found under its path"),
		CaptureRaisedErrors([&Scope]() { UVerseCodeModelTools::GetFunctionInfo(Scope.Path(TEXT("vfn_sub/Twice"))); }).Contains(TEXT("No one function at Verse path")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFunctionAccessAndOverrideTest, "System.VerseCodeModelToolset.FunctionAccessAndOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFunctionAccessAndOverrideTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::FunctionTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(FunctionSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Base = Scope.Path(TEXT("vfn_base"));
	const FString Sub = Scope.Path(TEXT("vfn_sub"));
	const TArray<FString> Module = { TEXT("/UnrealEngine.com/vcm_tests") };

	const FString Errors = CaptureRaisedErrors([this, &Scope, &Base, &Sub, &Module]()
	{
		TestTrue(TEXT("A function may be made private"), UVerseCodeModelTools::CanSetFunctionAccess(Base, TEXT("Twice"), EVerseCodeModelAccess::Private).bAllowed);
		const FVerseCodeModelCheckResult OverrideAccess = UVerseCodeModelTools::CanSetFunctionAccess(Sub, TEXT("Run"), EVerseCodeModelAccess::Private);
		TestTrue(*FString::Printf(TEXT("Not an override, which inherits its level: %s"), *OverrideAccess.Reason), !OverrideAccess.bAllowed && !OverrideAccess.Reason.IsEmpty());
		TestTrue(TEXT("scoped is asked with its modules"), UVerseCodeModelTools::CanSetFunctionAccess(Base, TEXT("Twice"), EVerseCodeModelAccess::Scoped).Reason.Contains(TEXT("CanSetFunctionScopedAccess")));
		TestTrue(TEXT("A scoped level with its module may be set"), UVerseCodeModelTools::CanSetFunctionScopedAccess(Base, TEXT("Twice"), Module).bAllowed);
		TestFalse(TEXT("Not on an override"), UVerseCodeModelTools::CanSetFunctionScopedAccess(Sub, TEXT("Run"), Module).bAllowed);

		UVerseCodeModelTools::SetFunctionScopedAccess(Base, TEXT("Twice"), Module);
		const FVerseCodeModelFunctionInfo Twice = UVerseCodeModelTools::GetFunctionInfo(Scope.Path(TEXT("vfn_base/Twice")));
		TestTrue(TEXT("The function is scoped to the module"), Twice.Access == EVerseCodeModelAccess::Scoped && Twice.AccessInfo.Scopes == Module);

		UVerseCodeModelTools::OverrideFunction(Sub, TEXT("Twice"));
		TestTrue(TEXT("The subclass overrides it"), HasOwnFunction(Sub, TEXT("Twice")));
		UVerseCodeModelTools::ClearFunctionOverride(Sub, TEXT("Twice"));
		TestFalse(TEXT("And drops the override"), HasOwnFunction(Sub, TEXT("Twice")));
	});
	TestEqual(TEXT("No check raised for a refusal"), Errors, FString());

	FString Source;
	if (Scope.RegenerateAndRecompile(*this, TEXT("vfn_base"), Source))
	{
		TestTrue(TEXT("The scoped function is written"), RemoveWhitespace(Source).Contains(TEXT("Twice<scoped{/UnrealEngine.com/vcm_tests}>(X:int):int")));
		TestFalse(TEXT("And no override is left"), RemoveWhitespace(Source).Contains(TEXT("Twice<override>")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFunctionAttributesTest, "System.VerseCodeModelToolset.FunctionAttributes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFunctionAttributesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::FunctionTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(FunctionSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Base = Scope.Path(TEXT("vfn_base"));
	const FString Marker = Scope.Path(TEXT("vfn_marker"));
	const FString Tagged = Scope.Path(TEXT("vfn_tagged"));
	const FString DataOnly = Scope.Path(TEXT("vfn_data_only"));

	const FString Errors = CaptureRaisedErrors([this, &Scope, &Base, &Marker, &Tagged]()
	{
		// A function the session added: the source declares none of its attributes yet.
		UVerseCodeModelTools::AddFunction(Base, TEXT("Added<public>():void = {}"));
		TestTrue(TEXT("A function attribute may be added"), UVerseCodeModelTools::CanAddFunctionAttribute(Base, TEXT("Added"), Marker).bAllowed);
		UVerseCodeModelTools::AddFunctionAttribute(Base, TEXT("Added"), Marker);
		UVerseCodeModelTools::AddFunctionAttribute(Base, TEXT("Added"), Tagged, TEXT("vfn_tagged{Note := \"x\"}"));
		UVerseCodeModelTools::SetFunctionAttributeValue(Base, TEXT("Added"), Tagged, TEXT("Note"), TEXT("\"y\""));
		const FVerseCodeModelFunctionInfo Added = UVerseCodeModelTools::GetFunctionInfo(Scope.Path(TEXT("vfn_base/Added")));
		if (TestEqual(TEXT("Both attributes are read back"), Added.AttributeInfos.Num(), 2))
		{
			const FVerseCodeModelAttributeInfo* TaggedInfo = Added.AttributeInfos.FindByPredicate([&Tagged](const FVerseCodeModelAttributeInfo& Attribute) { return Attribute.ClassVersePath == Tagged; });
			TestTrue(TEXT("With the edited arguments"), TaggedInfo != nullptr && RemoveWhitespace(TaggedInfo->ArgumentsText).Contains(TEXT("Note:=\"y\"")));
		}
		TestFalse(TEXT("Not twice"), UVerseCodeModelTools::CanAddFunctionAttribute(Base, TEXT("Added"), Marker).bAllowed);
		UVerseCodeModelTools::RemoveFunctionAttribute(Base, TEXT("Added"), Marker);
		TestEqual(TEXT("One taken off"), UVerseCodeModelTools::GetFunctionInfo(Scope.Path(TEXT("vfn_base/Added"))).AttributeInfos.Num(), 1);
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	FString Source;
	if (Scope.RegenerateAndRecompile(*this, TEXT("vfn_base"), Source))
	{
		TestTrue(TEXT("The attribute is written before the added function"), RemoveWhitespace(Source).Contains(TEXT("@vfn_tagged{Note:=\"y\"}Added<public>():void")));
	}

	const FVerseCodeModelCheckResult Declared = UVerseCodeModelTools::CanAddFunctionAttribute(Base, TEXT("Twice"), Marker);
	TestTrue(*FString::Printf(TEXT("A function the source declares takes none: %s"), *Declared.Reason), !Declared.bAllowed && !Declared.Reason.IsEmpty());
	const FString Refusals = CaptureRaisedErrors([&Base, &DataOnly, &Marker]()
	{
		UVerseCodeModelTools::AddFunctionAttribute(Base, TEXT("Twice"), Marker);
		UVerseCodeModelTools::RemoveFunctionAttribute(Base, TEXT("Twice"), DataOnly);
		UVerseCodeModelTools::SetFunctionAttributeValue(Base, TEXT("Twice"), DataOnly, FString(), TEXT("1"));
	});
	TestTrue(TEXT("Adding a refused attribute raises"), Refusals.Contains(TEXT("Cannot add the attribute")));
	TestTrue(TEXT("Removing one the function does not have raises"), Refusals.Contains(TEXT("Cannot remove the attribute")));
	TestTrue(TEXT("Editing one it does not have raises"), Refusals.Contains(TEXT("has no attribute of")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
