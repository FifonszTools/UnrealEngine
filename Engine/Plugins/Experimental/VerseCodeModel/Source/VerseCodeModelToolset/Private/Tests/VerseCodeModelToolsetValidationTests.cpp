// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Types/VerseCodeModelEffect.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::ValidationTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/** Each access level, read, written and constructed from inside its module and from another. */
const TCHAR* AccessSnippet = TEXT(R"(
	va_owner<public> := module:
	    va_class<public> := class<concrete>:
	        Open<public>:int = 1
	        Own<private>:int = 2
	        Guarded<protected>:int = 3
	        var Counter<public>:int = 4
	        var<private> Locked<public>:int = 5

	    va_sealed<public> := class<internal>:
	        Value<public>:int = 6

	    va_abstract<public> := class<abstract>:
	        Value<public>:int = 7

	va_outsider<public> := module:
	    va_reader<public> := class<concrete>:
	        Value<public>:int = 8

	    va_heir<public> := class<concrete>(va_owner.va_class):
	        Extra<public>:int = 9
)");

/** Attribute classes, which only code under an Epic root may declare, and a class with a block clause rule. */
const TCHAR* AttributeSnippet = TEXT(R"(
	@attribscope_class
	vat_class_marker<public> := class<computes>(attribute) {}

	@attribscope_data
	vat_data_marker<public> := class<computes>(attribute) {}

	@attribscope_function
	vat_function_marker<public> := class<computes>(attribute) {}

	vat_target<public> := class:
	    Count<public>:int = 1
	    Run<public>():void = {}

	vat_shape<public> := struct {}

	vat_contract<public> := interface {}
)");

FString Describe(const FVerseCodeModelCheckResult& Check)
{
	return FString::Printf(TEXT("allowed %d, unverified %d, '%s'"), Check.bAllowed ? 1 : 0, Check.bUnverified ? 1 : 0, *Check.Reason);
}

} // namespace UE::VerseCodeModel::Toolset::ValidationTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetAccessChecksTest, "System.VerseCodeModelToolset.AccessChecks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetAccessChecksTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ValidationTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(AccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Owner = Scope.Path(TEXT("va_owner/va_class"));
	const FString Reader = Scope.Path(TEXT("va_outsider/va_reader"));
	const FString Heir = Scope.Path(TEXT("va_outsider/va_heir"));
	const auto Member = [&Owner](const TCHAR* Name) { return FString::Printf(TEXT("%s/%s"), *Owner, Name); };

	const FString Errors = CaptureRaisedErrors([this, &Scope, &Owner, &Reader, &Heir, &Member]()
	{
		// CanRead: each level from inside and from another module.
		TestTrue(TEXT("A public member is read from another module"), UVerseCodeModelTools::CanRead(Reader, Member(TEXT("Open"))).bAllowed);
		const FVerseCodeModelCheckResult Private = UVerseCodeModelTools::CanRead(Reader, Member(TEXT("Own")));
		TestTrue(*FString::Printf(TEXT("A private member is refused from another class, with the reason: %s"), *Describe(Private)), !Private.bAllowed && !Private.bUnverified && !Private.Reason.IsEmpty());
		TestTrue(TEXT("Its own class reads it"), UVerseCodeModelTools::CanRead(Owner, Member(TEXT("Own"))).bAllowed);
		TestTrue(TEXT("A subclass reads a protected member"), UVerseCodeModelTools::CanRead(Heir, Member(TEXT("Guarded"))).bAllowed);
		TestFalse(TEXT("An unrelated class does not"), UVerseCodeModelTools::CanRead(Reader, Member(TEXT("Guarded"))).bAllowed);

		// CanWrite: a var, and one whose var states a narrower level.
		TestTrue(TEXT("A public var is assigned from another module"), UVerseCodeModelTools::CanWrite(Reader, Member(TEXT("Counter"))).bAllowed);
		const FVerseCodeModelCheckResult Locked = UVerseCodeModelTools::CanWrite(Reader, Member(TEXT("Locked")));
		TestTrue(*FString::Printf(TEXT("var<private> is refused from another class: %s"), *Describe(Locked)), !Locked.bAllowed && !Locked.Reason.IsEmpty());
		TestTrue(TEXT("Though it is read"), UVerseCodeModelTools::CanRead(Reader, Member(TEXT("Locked"))).bAllowed);
		TestTrue(TEXT("Its own class assigns it"), UVerseCodeModelTools::CanWrite(Owner, Member(TEXT("Locked"))).bAllowed);

		// CanConstruct and CanInherit: constructor access and abstract.
		TestTrue(TEXT("An open class is constructed from another module"), UVerseCodeModelTools::CanConstruct(Reader, Owner).bAllowed);
		TestFalse(TEXT("class<internal> is not constructed from another module"), UVerseCodeModelTools::CanConstruct(Reader, Scope.Path(TEXT("va_owner/va_sealed"))).bAllowed);
		TestFalse(TEXT("An abstract class is not constructed"), UVerseCodeModelTools::CanConstruct(Reader, Scope.Path(TEXT("va_owner/va_abstract"))).bAllowed);
		TestTrue(TEXT("An abstract class is inherited"), UVerseCodeModelTools::CanInherit(Reader, Scope.Path(TEXT("va_owner/va_abstract"))).bAllowed);
		TestFalse(TEXT("class<internal> is not inherited from another module"), UVerseCodeModelTools::CanInherit(Reader, Scope.Path(TEXT("va_owner/va_sealed"))).bAllowed);

		// CanOverride: a protected member is the subclass's to override, a private one is not.
		TestTrue(TEXT("A subclass overrides a protected member"), UVerseCodeModelTools::CanOverride(Heir, Member(TEXT("Guarded"))).bAllowed);
		TestFalse(TEXT("Nor a private one"), UVerseCodeModelTools::CanOverride(Heir, Member(TEXT("Own"))).bAllowed);

		// A class no build has seen: allowed, and unverified.
		const FString Added = Scope.Path(TEXT("va_outsider/va_added"));
		UVerseCodeModelTools::AddClass(Added);
		const FVerseCodeModelCheckResult Unbuilt = UVerseCodeModelTools::CanConstruct(Reader, Added);
		TestTrue(*FString::Printf(TEXT("A class no build has seen is allowed, unverified: %s"), *Describe(Unbuilt)), Unbuilt.bAllowed && Unbuilt.bUnverified);
	});
	TestEqual(TEXT("No check raised for a refusal"), Errors, FString());

	const FString Unknown = CaptureRaisedErrors([&Reader, &Scope]()
	{
		UVerseCodeModelTools::CanRead(Reader, Scope.Path(TEXT("va_owner/va_class/Missing")));
		UVerseCodeModelTools::CanWrite(Scope.Path(TEXT("va_nowhere/va_none")), Reader);
	});
	TestTrue(TEXT("A path that names nothing raises"), Unknown.Contains(TEXT("va_owner/va_class/Missing")) && Unknown.Contains(TEXT("va_nowhere/va_none")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetAttributeChecksTest, "System.VerseCodeModelToolset.AttributeChecks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetAttributeChecksTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::ValidationTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(AttributeSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Target = Scope.Path(TEXT("vat_target"));
	const FString ClassMarker = Scope.Path(TEXT("vat_class_marker"));
	const FString DataMarker = Scope.Path(TEXT("vat_data_marker"));
	const FString FunctionMarker = Scope.Path(TEXT("vat_function_marker"));

	const FString Errors = CaptureRaisedErrors([this, &Scope, &Target, &ClassMarker, &DataMarker, &FunctionMarker]()
	{
		TestTrue(TEXT("@attribscope_class goes on a class"), UVerseCodeModelTools::CanApplyAttribute(Target, ClassMarker).bAllowed);
		const FVerseCodeModelCheckResult DataOnClass = UVerseCodeModelTools::CanApplyAttribute(Target, DataMarker);
		TestTrue(*FString::Printf(TEXT("@attribscope_data does not, with the reason: %s"), *Describe(DataOnClass)), !DataOnClass.bAllowed && !DataOnClass.Reason.IsEmpty());
		TestFalse(TEXT("Nor a class that is no attribute"), UVerseCodeModelTools::CanApplyAttribute(Target, Scope.Path(TEXT("vat_shape"))).bAllowed);

		TestTrue(TEXT("@attribscope_data goes on a field"), UVerseCodeModelTools::CanApplyMemberAttribute(Target, EVerseCodeModelNodeKind::Field, DataMarker).bAllowed);
		TestFalse(TEXT("Not on a function"), UVerseCodeModelTools::CanApplyMemberAttribute(Target, EVerseCodeModelNodeKind::Function, DataMarker).bAllowed);
		TestTrue(TEXT("@attribscope_function goes on a function"), UVerseCodeModelTools::CanApplyMemberAttribute(Target, EVerseCodeModelNodeKind::Function, FunctionMarker).bAllowed);
		TestFalse(TEXT("A kind that is no member is refused"), UVerseCodeModelTools::CanApplyMemberAttribute(Target, EVerseCodeModelNodeKind::Class, DataMarker).bAllowed);

		// Block clauses: a class takes one, an interface and a struct do not, an added class unverified.
		const FVerseCodeModelCheckResult OnClass = UVerseCodeModelTools::CanAddBlockClause(Target);
		TestTrue(*FString::Printf(TEXT("A class takes a block clause: %s"), *Describe(OnClass)), OnClass.bAllowed && !OnClass.bUnverified);
		const FVerseCodeModelCheckResult OnInterface = UVerseCodeModelTools::CanAddBlockClause(Scope.Path(TEXT("vat_contract")), TEXT("X := 1"));
		TestTrue(*FString::Printf(TEXT("An interface does not, with the reason: %s"), *Describe(OnInterface)), !OnInterface.bAllowed && !OnInterface.Reason.IsEmpty());
		TestFalse(TEXT("Nor a struct"), UVerseCodeModelTools::CanAddBlockClause(Scope.Path(TEXT("vat_shape"))).bAllowed);
		TestFalse(TEXT("Nor a position past the clauses there are"), UVerseCodeModelTools::CanAddBlockClause(Target, FString(), 3).bAllowed);
		const FString Added = Scope.Path(TEXT("vat_added"));
		UVerseCodeModelTools::AddClass(Added);
		TestTrue(TEXT("An added class takes one, unverified"), UVerseCodeModelTools::CanAddBlockClause(Added).bAllowed && UVerseCodeModelTools::CanAddBlockClause(Added).bUnverified);
		TestFalse(TEXT("Asking added nothing"), UVerseCodeModelTools::GetBlockClauses(Target).Num() > 0);

		// Effects a class macro may state.
		TestTrue(TEXT("transacts may be stated"), UVerseCodeModelTools::CanStateClassEffects({ EVerseCodeModelEffect::Transacts }).bAllowed);
		TestTrue(TEXT("No effect may be stated"), UVerseCodeModelTools::CanStateClassEffects({}).bAllowed);
		const FVerseCodeModelCheckResult Decides = UVerseCodeModelTools::CanStateClassEffects({ EVerseCodeModelEffect::Decides });
		TestTrue(*FString::Printf(TEXT("decides may not, with the reason: %s"), *Describe(Decides)), !Decides.bAllowed && Decides.Reason.Contains(TEXT("decides")));
		TestFalse(TEXT("transacts with reads may not"), UVerseCodeModelTools::CanStateClassEffects({ EVerseCodeModelEffect::Transacts, EVerseCodeModelEffect::Reads }).bAllowed);
	});
	TestEqual(TEXT("No check raised for a refusal"), Errors, FString());

	const FString Unknown = CaptureRaisedErrors([&Scope, &ClassMarker]()
	{
		UVerseCodeModelTools::CanApplyAttribute(Scope.Path(TEXT("vat_missing")), ClassMarker);
		UVerseCodeModelTools::CanAddBlockClause(Scope.Path(TEXT("vat_absent")));
	});
	TestTrue(TEXT("A path that names nothing raises"), Unknown.Contains(TEXT("vat_missing")) && Unknown.Contains(TEXT("vat_absent")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
