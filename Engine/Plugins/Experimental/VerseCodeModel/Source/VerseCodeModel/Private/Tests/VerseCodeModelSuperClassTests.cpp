// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
//
// The tests below pull in this namespace and no other, which is what keeps a helper here from going
// ambiguous against an identically named one a sibling puts in UE::VerseCodeModel::Tests.
namespace VerseCodeModelSuperClassTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * One chain of four field shapes - scalar, float, composite, array - so that every kind the panel
 * treats differently is inherited by something. Name is declared at three levels and Size at two,
 * which is what forces the walk to pick the most derived of more than two candidates.
 *
 * shape_base also carries the two access levels that behave differently on inheritance: Secret is
 * <private>, listed on derived classes but untouchable there - the compiler treats its name as taken
 * (script error 3532) and refuses an override of it (3593) - while Shared is <protected> and both. Every
 * field count below therefore counts both.
 */
const TCHAR* ChainSnippet = TEXT(R"(
	point<public> := class<concrete>:
	    X<public>:int = 0
	    Y<public>:int = 0

	shape_base<public> := class<concrete>:
	    Name<public>:string = "base"
	    Size<public>:float = 1.0
	    Origin<public>:point = point{ X := 1, Y := 2 }
	    Counts<public>:[]int = array { 1, 2, 3 }
	    Secret<private>:int = 99
	    Shared<protected>:int = 7

	inherits_everything<public> := class<concrete>(shape_base) {}

	adds_one<public> := class<concrete>(shape_base):
	    Extra<public>:logic = true

	overrides_one<public> := class<concrete>(shape_base):
	    Size<override>:float = 5.0

	chain_middle<public> := class<concrete>(shape_base):
	    Name<override>:string = "middle"
	    Size<override>:float = 2.0

	chain_leaf<public> := class<concrete>(chain_middle):
	    Name<override>:string = "leaf"
	    Own<public>:int = 42

	shape_contract<public> := interface:
	    Label<public>:string = "contract"

	derived_contract<public> := interface(shape_contract) {}
)");

const TCHAR* VarSnippet = TEXT(R"(
	counter_base<public> := class<concrete>:
	    var Count<public>:int = 1

	counter_child<public> := class<concrete>(counter_base) {}
)");

/** Kept out of the other snippets so that, should accessors stop compiling here, only its own test fails. */
const TCHAR* AccessorSnippet = TEXT(R"(
	accessor_base<public> := class:
	    var Guarded<public><getter(GetGuarded)><setter(SetGuarded)>:int
	    GetGuarded(:accessor)<transacts>:int = 0
	    SetGuarded(:accessor, :int)<transacts>:void = false

	accessor_child<public> := class(accessor_base) {}
)");

/** mesh_component is compiled from a digest, which drops <getter> and <setter> from its declarations. */
const TCHAR* DigestAccessorSnippet = TEXT(R"(
	using { /Verse.org/SceneGraph }

	digest_mesh<public> := class(mesh_component) {}
)");

/**
 * Checks a member against both halves of the inheritance contract at once: whether the model reports it
 * inherited, and which class its Verse path says declares it.
 *
 * Deliberately one helper rather than two, because the two answers have to agree. Being inherited decides
 * whether the member can be written, and the path is what a caller reads to find the declaration - a
 * member that claims to be its own while pointing at an ancestor would be worse than either alone.
 */
void TestFieldOrigin(
	FAutomationTestBase& Test,
	const FVerseCodeModelClass& Class,
	FName FieldName,
	EVerseCodeModelMemberOrigin ExpectedOrigin,
	const FString& ExpectedDeclaringClass)
{
	const FString FieldText = FieldName.ToString();

	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("'%s' is present"), *FieldText), Field.Get()))
	{
		return;
	}

	Test.TestFalse(*FString::Printf(TEXT("'%s' is the class's own"), *FieldText), Class.IsFieldInherited(FieldName));

	Test.TestEqual(
		*FString::Printf(TEXT("'%s' origin"), *FieldText),
		static_cast<int32>(Field->GetOrigin()),
		static_cast<int32>(ExpectedOrigin));

	const UE::Core::FVersePath ExpectedPath = MakeChildVersePath(
		UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(ExpectedDeclaringClass),
		FieldText);

	Test.TestEqual(
		*FString::Printf(TEXT("'%s' is declared by '%s'"), *FieldText, *ExpectedDeclaringClass),
		Field->GetVersePath().ToString(),
		ExpectedPath.ToString());
}

void TestFieldInherited(
	FAutomationTestBase& Test,
	const FVerseCodeModelClass& Class,
	FName FieldName,
	const FString& ExpectedDeclaringClass)
{
	const FString FieldText = FieldName.ToString();

	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("'%s' is present"), *FieldText), Field.Get()))
	{
		return;
	}

	Test.TestTrue(*FString::Printf(TEXT("'%s' is inherited"), *FieldText), Class.IsFieldInherited(FieldName));

	const UE::Core::FVersePath ExpectedPath = MakeChildVersePath(
		UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(ExpectedDeclaringClass),
		FieldText);

	Test.TestEqual(
		*FString::Printf(TEXT("'%s' is declared by '%s'"), *FieldText, *ExpectedDeclaringClass),
		Field->GetVersePath().ToString(),
		ExpectedPath.ToString());
}

/** The field's value as a string, for asserting that the surviving declaration is the right one. */
FString GetStringValue(const FVerseCodeModelClass& Class, FName FieldName)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (!Field.IsValid())
	{
		return FString();
	}

	const TSharedPtr<const FVerseCodeModelStringValue> String =
		CastNode<FVerseCodeModelStringValue>(Field->GetValue().Pin());

	return String.IsValid() ? String->GetValue() : FString();
}

} // namespace VerseCodeModelSuperClassTestsPrivate

// -----------------------------------------------------------------------------------------------------
// A class that declares nothing still reports everything it inherits.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelInheritsEverythingTest, "System.VerseCodeModel.SuperClass.InheritsEverything", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelInheritsEverythingTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("inherits_everything"));
	if (!Class.IsValid())
	{
		return false;
	}

	// An empty body used to mean an empty panel: every one of these came from the superclass walk.
	TestEqual(TEXT("Reports the base's fields"), Class->GetFields(EVerseCodeModelFieldFilter::All).Num(), 6);

	TestFieldInherited(*this, *Class, TEXT("Name"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Size"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Origin"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Counts"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Shared"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Secret"), TEXT("shape_base"));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Own and inherited fields coexist on one class.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddsOwnFieldTest, "System.VerseCodeModel.SuperClass.AddsOwnField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddsOwnFieldTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_one"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("One of its own plus the base's six"), Class->GetFields(EVerseCodeModelFieldFilter::All).Num(), 7);

	TestFieldOrigin(*this, *Class, TEXT("Extra"), EVerseCodeModelMemberOrigin::Declared, TEXT("adds_one"));
	TestFieldInherited(*this, *Class, TEXT("Name"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Size"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Origin"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Counts"), TEXT("shape_base"));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An <override> replaces the inherited declaration rather than joining it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverrideReplacesTest, "System.VerseCodeModel.SuperClass.OverrideReplaces", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverrideReplacesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("overrides_one"));
	if (!Class.IsValid())
	{
		return false;
	}

	// Six, not seven: the override replaces the base's Size rather than appearing beside it.
	TestEqual(TEXT("Each name reported once"), Class->GetFields(EVerseCodeModelFieldFilter::All).Num(), 6);

	TestFieldOrigin(*this, *Class, TEXT("Size"), EVerseCodeModelMemberOrigin::Override, TEXT("overrides_one"));
	TestFieldInherited(*this, *Class, TEXT("Name"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Origin"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Counts"), TEXT("shape_base"));

	TestFalse(TEXT("A written override cannot be renamed"), Class->RenameField(TEXT("Size"), TEXT("Renamed")).bOk);

	if (const TSharedPtr<const FVerseCodeModelField> Size = Class->GetField(TEXT("Size")).Pin())
	{
		const TSharedPtr<const FVerseCodeModelFloatValue> Float =
			CastNode<FVerseCodeModelFloatValue>(Size->GetValue().Pin());

		if (TestNotNull(TEXT("Size is a float"), Float.Get()))
		{
			// The override's value, not the base's 1.0 - the surviving declaration is the derived one.
			TestEqual(TEXT("Size is the override's value"), Float->GetValue(), 5.0);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Three levels: the most derived of three declarations wins, and each field names its own level.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChainDepthTest, "System.VerseCodeModel.SuperClass.ChainDepth", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChainDepthTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("chain_leaf"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("Each name reported once across three levels"), Class->GetFields(EVerseCodeModelFieldFilter::All).Num(), 7);

	// One field from each level of the chain, which is what a two-level walk would get wrong.
	TestFieldOrigin(*this, *Class, TEXT("Own"), EVerseCodeModelMemberOrigin::Declared, TEXT("chain_leaf"));
	TestFieldOrigin(*this, *Class, TEXT("Name"), EVerseCodeModelMemberOrigin::Override, TEXT("chain_leaf"));
	TestFieldInherited(*this, *Class, TEXT("Size"), TEXT("chain_middle"));
	TestFieldInherited(*this, *Class, TEXT("Origin"), TEXT("shape_base"));
	TestFieldInherited(*this, *Class, TEXT("Counts"), TEXT("shape_base"));

	TestEqual(TEXT("Name is the leaf's value"), GetStringValue(*Class, TEXT("Name")), FString(TEXT("leaf")));

	// The middle level's own view: Name is its declaration there, and the leaf's does not reach back.
	const TSharedPtr<FVerseCodeModelClass> Middle = Scope.FindSubjectClass(*this, TEXT("chain_middle"));
	if (Middle.IsValid())
	{
		TestFieldOrigin(*this, *Middle, TEXT("Name"), EVerseCodeModelMemberOrigin::Override, TEXT("chain_middle"));
		TestEqual(TEXT("Middle keeps its own value"), GetStringValue(*Middle, TEXT("Name")), FString(TEXT("middle")));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The base itself owns everything, so nothing on it is inherited.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBaseOwnsItsFieldsTest, "System.VerseCodeModel.SuperClass.BaseOwnsItsFields", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBaseOwnsItsFieldsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("shape_base"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("Only its own six, private included"), Class->GetFields().Num(), 6);

	TestFieldOrigin(*this, *Class, TEXT("Name"), EVerseCodeModelMemberOrigin::Declared, TEXT("shape_base"));
	TestFieldOrigin(*this, *Class, TEXT("Size"), EVerseCodeModelMemberOrigin::Declared, TEXT("shape_base"));
	TestFieldOrigin(*this, *Class, TEXT("Origin"), EVerseCodeModelMemberOrigin::Declared, TEXT("shape_base"));
	TestFieldOrigin(*this, *Class, TEXT("Counts"), EVerseCodeModelMemberOrigin::Declared, TEXT("shape_base"));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Access level decides what inheritance lets a subclass do, not what it lists: a base's <private> field
// is listed - its name is taken there, script error 3532 - but cannot be overridden (3593), while
// <protected> allows both.
//
// Both directions on purpose: a rule that simply refused anything not <public> would satisfy the Secret
// half and break the Shared half.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessLevelInheritanceTest, "System.VerseCodeModel.SuperClass.AccessLevelInheritance", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessLevelInheritanceTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// Its own class reaches both, so the base is the control: nothing is filtered here.
	if (const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("shape_base")))
	{
		TestFieldOrigin(*this, *Base, TEXT("Secret"), EVerseCodeModelMemberOrigin::Declared, TEXT("shape_base"));
		TestFieldOrigin(*this, *Base, TEXT("Shared"), EVerseCodeModelMemberOrigin::Declared, TEXT("shape_base"));
	}

	// A direct subclass, then one two levels down, because the walk visits ancestors in closure order
	// and a filter applied at only the first hop would pass the first of these and fail the second.
	const TCHAR* DerivedClassNames[] = { TEXT("inherits_everything"), TEXT("chain_leaf") };

	for (const TCHAR* ClassName : DerivedClassNames)
	{
		const TSharedPtr<FVerseCodeModelClass> Derived = Scope.FindSubjectClass(*this, ClassName);
		if (!Derived.IsValid())
		{
			continue;
		}

		TestNotNull(
			*FString::Printf(TEXT("'%s' lists the base's private field"), ClassName),
			Derived->GetField(TEXT("Secret")).Pin().Get());

		TestFalse(
			*FString::Printf(TEXT("'%s' cannot override the base's private field"), ClassName),
			Derived->RequestFieldOverride(TEXT("Secret")).IsValid());

		TestEqual(
			*FString::Printf(TEXT("'%s' treats the private's name as taken"), ClassName),
			Derived->MakeUniqueFieldName(TEXT("Secret")).ToString(), FString(TEXT("Secret1")));

		TestNotNull(
			*FString::Printf(TEXT("'%s' does reach the base's protected field"), ClassName),
			Derived->GetField(TEXT("Shared")).Pin().Get());

		TestTrue(
			*FString::Printf(TEXT("'%s' can override the base's protected field"), ClassName),
			Derived->RequestFieldOverride(TEXT("Shared")).IsValid());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Requesting and dropping an override of an inherited field, before anything is written.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOwnFieldsOnlyTest, "System.VerseCodeModel.SuperClass.OwnFieldsOnly", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOwnFieldsOnlyTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_one"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("Only its own declaration"), Class->GetFields().Num(), 1);
	TestEqual(TEXT("Only what it inherits"), Class->GetFields(EVerseCodeModelFieldFilter::Inherited).Num(), 6);
	TestEqual(TEXT("Both together"), Class->GetFields(EVerseCodeModelFieldFilter::All).Num(), 7);
	TestTrue(TEXT("An inherited member is found"), Class->GetField(TEXT("Size")).IsValid());
	TestFalse(TEXT("An inherited member is not handed out for editing"), Class->GetMutableField(TEXT("Size")).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSupertypeEditsVisibleTest, "System.VerseCodeModel.SuperClass.SupertypeEditsVisible", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSupertypeEditsVisibleTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("shape_base"));
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_one"));
	if (!Base.IsValid() || !Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> BaseSize = Base->GetMutableField(TEXT("Size")).Pin();
	const TSharedPtr<FVerseCodeModelFloatValue> BaseValue =
		BaseSize.IsValid() ? CastNode<FVerseCodeModelFloatValue>(BaseSize->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("Base Size is a float"), BaseValue.Get()))
	{
		return false;
	}

	BaseValue->SetValue(9.0);

	const TSharedPtr<const FVerseCodeModelField> Size = Class->GetField(TEXT("Size")).Pin();
	const TSharedPtr<const FVerseCodeModelFloatValue> Value =
		Size.IsValid() ? CastNode<FVerseCodeModelFloatValue>(Size->GetValue().Pin()) : nullptr;
	if (TestNotNull(TEXT("Size is a float through the subclass"), Value.Get()))
	{
		TestEqual(TEXT("The subclass sees the base's value"), Value->GetValue(), 9.0);
	}

	TestFalse(TEXT("The subclass itself is not modified"), Class->IsModified());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRefusesInheritanceCycleTest, "System.VerseCodeModel.SuperClass.RefusesInheritanceCycle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRefusesInheritanceCycleTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("shape_base"));
	if (!Base.IsValid())
	{
		return false;
	}

	const int32 SupertypeNum = Base->GetSupertypes().Num();
	TestFalse(TEXT("A subclass cannot become its base's supertype"), Base->AddSupertype(FTestScope::MakeTestVersePath(TEXT("adds_one"))).bOk);
	TestEqual(TEXT("The supertype list is unchanged"), Base->GetSupertypes().Num(), SupertypeNum);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverrideRequestTest, "System.VerseCodeModel.SuperClass.OverrideRequest", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverrideRequestTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_one"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("Nothing modified to begin with"), Class->IsModified());

	// Only an inherited field has anything to override.
	TestFalse(TEXT("Refuses a field this class declares"), Class->RequestFieldOverride(TEXT("Extra")).IsValid());
	TestFalse(TEXT("Refuses a field that does not exist"), Class->RequestFieldOverride(TEXT("Nope")).IsValid());

	if (TestTrue(TEXT("Overrides an inherited field"), Class->RequestFieldOverride(TEXT("Size")).IsValid()))
	{
		if (const TSharedPtr<const FVerseCodeModelField> Size = Class->GetField(TEXT("Size")).Pin())
		{
			TestTrue(TEXT("Override is pending"), Size->IsOverridePending());
			TestFalse(TEXT("A pending override cannot be renamed"), Class->RenameField(TEXT("Size"), TEXT("Renamed")).bOk);

			TestEqual(
				TEXT("The pending override is the class's own copy"),
				static_cast<int32>(Size->GetOrigin()),
				static_cast<int32>(EVerseCodeModelMemberOrigin::Override));
		}

		TestTrue(TEXT("A pending declaration is a modification"), Class->IsModified());
	}

	// Asking twice is not an error and does not stack.
	TestTrue(TEXT("Requesting again succeeds"), Class->RequestFieldOverride(TEXT("Size")).IsValid());

	if (TestTrue(TEXT("Drops the pending override"), Class->ClearFieldOverride(TEXT("Size")).IsValid()))
	{
		if (const TSharedPtr<const FVerseCodeModelField> Size = Class->GetField(TEXT("Size")).Pin())
		{
			TestFalse(TEXT("No longer pending"), Size->IsOverridePending());
		}

		TestFalse(TEXT("Back to unmodified"), Class->IsModified());
	}

	TestFalse(TEXT("Nothing left to clear"), Class->ClearFieldOverride(TEXT("Size")).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An interface cannot override a data member, so it is never offered one.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverrideInInterfaceTest, "System.VerseCodeModel.SuperClass.OverrideInInterface", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverrideInInterfaceTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Contract = Scope.FindSubjectClass(*this, TEXT("derived_contract")))
	{
		TestEqual(
			TEXT("Reported as an interface"),
			static_cast<int32>(Contract->GetClassKind()),
			static_cast<int32>(EVerseCodeModelClassKind::Interface));

		// The member is inherited, so it would otherwise qualify - the refusal is about the kind.
		TestFieldInherited(*this, *Contract, TEXT("Label"), TEXT("shape_contract"));
		TestFalse(TEXT("An interface refuses to override"), Contract->RequestFieldOverride(TEXT("Label")).IsValid());
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_one")))
	{
		TestEqual(
			TEXT("A class is reported as one"),
			static_cast<int32>(Class->GetClassKind()),
			static_cast<int32>(EVerseCodeModelClassKind::Class));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The regenerated source declares the override, and does not restate the access level.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverrideSourceTest, "System.VerseCodeModel.SuperClass.OverrideSource", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverrideSourceTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("adds_one"));
	if (!Class.IsValid())
	{
		return false;
	}

	// A value the base does not have, so the assertion cannot pass on the inherited literal.
	const TSharedPtr<FVerseCodeModelFloatValue> Size =
		ResolveMutableValueAs<FVerseCodeModelFloatValue>(Class->RequestFieldOverride(TEXT("Size")).Node);

	if (!TestNotNull(TEXT("Overrides an inherited float field"), Size.Get()))
	{
		return false;
	}

	Size->SetValue(7.5);

	FString SourceText;
	if (!TestTrue(
			TEXT("Source regenerated"),
			Scope.GetCodeModel().Source().RegenerateClassSourceText(FTestScope::MakeTestVersePath(TEXT("adds_one")), SourceText)))
	{
		return false;
	}

	// A whole snippet comes back, not one class, so the assertions have to be about the line this test
	// wrote rather than about the file. 7.5 is the value only that declaration carries, which is what
	// picks it out - shape_base's own `Size<public>` is in here too, and should be.
	TArray<FString> Lines;
	SourceText.ParseIntoArrayLines(Lines);

	const FString* OverrideLine = Lines.FindByPredicate(
		[](const FString& Line)
		{
			return Line.Contains(TEXT("7.5"));
		});

	if (TestNotNull(TEXT("The override was written"), OverrideLine))
	{
		TestTrue(TEXT("Declared with <override>"), OverrideLine->Contains(TEXT("Size<override>")));

		// Error 3650: an override inherits its accessibility, and restating it does not compile.
		TestFalse(TEXT("Carries no access level"), OverrideLine->Contains(TEXT("<public>")));
	}

	// Untouched, which is what keeps every other class inheriting Size reading the base's 1.0.
	TestTrue(
		TEXT("The base still declares Size itself"),
		SourceText.Contains(TEXT("Size<public>:float = 1.0")));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Dropping an override a build has already seen takes the declaration back out, and nothing else with it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveOverrideTest, "System.VerseCodeModel.SuperClass.RemoveOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveOverrideTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("overrides_one"));
	if (!Class.IsValid())
	{
		return false;
	}

	// Written in the source rather than requested here, which is the state a compile leaves behind and
	// the one the panel could not undo before.
	TestFieldOrigin(*this, *Class, TEXT("Size"), EVerseCodeModelMemberOrigin::Override, TEXT("overrides_one"));

	// Recorded when the field was extracted, from the declaration the override shadows.
	if (const TSharedPtr<const FVerseCodeModelField> Size = Class->GetField(TEXT("Size")).Pin())
	{
		TestEqual(
			TEXT("Knows the declaration it overrides"),
			Size->GetOverriddenVersePath().ToString(),
			MakeChildVersePath(FTestScope::MakeTestVersePath(TEXT("shape_base")), TEXT("Size")).ToString());
	}

	if (!TestTrue(TEXT("Drops its own override"), Class->ClearFieldOverride(TEXT("Size")).IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("Dropping it is a modification"), Class->IsModified());

	// The field stays, rather than vanishing from a class that still has the member, and now shows the
	// value it will inherit once the declaration is gone.
	if (const TSharedPtr<const FVerseCodeModelField> Size = Class->GetField(TEXT("Size")).Pin())
	{
		TestTrue(TEXT("Declaration is flagged for removal"), Size->IsDeclarationRemoved());
		TestTrue(TEXT("A declaration on its way out is a modification"), Size->IsModified());
		TestFalse(TEXT("A removed override cannot be renamed"), Class->RenameField(TEXT("Size"), TEXT("Renamed")).bOk);

		const TSharedPtr<const FVerseCodeModelFloatValue> Float =
			CastNode<FVerseCodeModelFloatValue>(Size->GetValue().Pin());

		if (TestNotNull(TEXT("Still a float"), Float.Get()))
		{
			TestEqual(TEXT("Shows the inherited value, not the override's"), Float->GetValue(), 1.0);
		}
	}
	else
	{
		AddError(TEXT("Size disappeared from the class."));
	}

	FString SourceText;
	if (!TestTrue(
			TEXT("Source regenerated"),
			Scope.GetCodeModel().Source().RegenerateClassSourceText(FTestScope::MakeTestVersePath(TEXT("overrides_one")), SourceText)))
	{
		return false;
	}

	// Each class in the snippet gives Size a different value, so each one's presence is unambiguous.
	TestFalse(TEXT("The removed override is gone"), SourceText.Contains(TEXT("5.0")));
	TestTrue(TEXT("Another class's override of the same member survives"), SourceText.Contains(TEXT("2.0")));
	TestTrue(TEXT("The base still declares Size, which overrides_one now inherits"), SourceText.Contains(TEXT("1.0")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveOverrideTakesLiveValueTest, "System.VerseCodeModel.SuperClass.RemoveOverrideTakesLiveValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveOverrideTakesLiveValueTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(ChainSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// The override first: it records the declaration it shadows as it is extracted, before the base is edited.
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("overrides_one"));
	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("shape_base"));
	if (!Class.IsValid() || !Base.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> BaseSize = Base->GetMutableField(TEXT("Size")).Pin();
	const TSharedPtr<FVerseCodeModelFloatValue> BaseValue =
		BaseSize.IsValid() ? CastNode<FVerseCodeModelFloatValue>(BaseSize->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("Base Size is a float"), BaseValue.Get()))
	{
		return false;
	}

	BaseValue->SetValue(9.0);

	if (!TestTrue(TEXT("Drops its own override"), Class->ClearFieldOverride(TEXT("Size")).IsValid()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Size = Class->GetField(TEXT("Size")).Pin();
	const TSharedPtr<const FVerseCodeModelFloatValue> Float =
		Size.IsValid() ? CastNode<FVerseCodeModelFloatValue>(Size->GetValue().Pin()) : nullptr;
	if (TestNotNull(TEXT("Still a float"), Float.Get()))
	{
		TestEqual(TEXT("Shows the base's unsaved value, not the one the build recorded"), Float->GetValue(), 9.0);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An override of a `var` repeats `var`, and the result compiles.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverrideVarTest, "System.VerseCodeModel.SuperClass.OverrideVar", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverrideVarTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	FString SourceText;
	{
		const FTestScope Scope(VarSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("counter_child"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelField> Count = Class->GetField(TEXT("Count")).Pin();
		if (!TestNotNull(TEXT("Count is inherited"), Count.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Count is reported as a var"), Count->GetStorage() == EVerseCodeModelFieldStorage::Var);

		const TSharedPtr<FVerseCodeModelIntValue> Int =
			ResolveMutableValueAs<FVerseCodeModelIntValue>(Class->RequestFieldOverride(TEXT("Count")).Node);
		if (!TestNotNull(TEXT("Overrides an inherited int var"), Int.Get()))
		{
			return false;
		}
		Int->SetValue(5);

		if (!TestTrue(
				TEXT("Source regenerated"),
				Scope.GetCodeModel().Source().RegenerateClassSourceText(FTestScope::MakeTestVersePath(TEXT("counter_child")), SourceText)))
		{
			return false;
		}
	}

	TestTrue(
		TEXT("Declared as a var override"),
		UE::VerseCodeModel::Tests::StripWhitespace(SourceText).Contains(TEXT("varCount<override>:int=5")));

	const FTestScope Reparsed(SourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A field behind <getter> and <setter> cannot be overridden, and has no value to write.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverrideAccessorTest, "System.VerseCodeModel.SuperClass.OverrideAccessor", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverrideAccessorTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope = FTestScope::MakeWithNativePaths(AccessorSnippet, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("accessor_child"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Guarded = Class->GetField(TEXT("Guarded")).Pin();
	if (!TestNotNull(TEXT("Guarded is inherited"), Guarded.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Guarded is reported as having accessors"), Guarded->HasAccessors());
	TestFalse(TEXT("Refuses to override a field with accessors"), Class->RequestFieldOverride(TEXT("Guarded")).IsValid());
	TestFalse(TEXT("Nothing is pending"), Guarded->IsOverridePending());

	// Declared without an initializer, so this would otherwise be written as a fresh `= 5`.
	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("accessor_base"));
	if (!Base.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Declared = Base->GetMutableField(TEXT("Guarded")).Pin();
	if (!TestNotNull(TEXT("The base declares Guarded"), Declared.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelIntValue> Int = CastNode<FVerseCodeModelIntValue>(Declared->GetMutableValue().Pin());
	if (!TestNotNull(TEXT("Guarded is an int"), Int.Get()))
	{
		return false;
	}
	Int->SetValue(5);

	FString SourceText;
	TestFalse(
		TEXT("A value for a field with accessors is not written"),
		Scope.GetCodeModel().Source().RegenerateClassSourceText(FTestScope::MakeTestVersePath(TEXT("accessor_base")), SourceText));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A digest-backed field behind <getter> and <setter> is still recognised, and still refused an override.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOverrideDigestAccessorTest, "System.VerseCodeModel.SuperClass.OverrideDigestAccessor", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOverrideDigestAccessorTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	const FTestScope Scope(DigestAccessorSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("digest_mesh"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Collidable = Class->GetField(TEXT("Collidable")).Pin();
	if (!TestNotNull(TEXT("Collidable is inherited"), Collidable.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Collidable is reported as having accessors"), Collidable->HasAccessors());
	TestFalse(TEXT("Refuses to override Collidable"), Class->RequestFieldOverride(TEXT("Collidable")).IsValid());

	// Mesh is overridden by every mesh_component subclass, so refusing it would mean over-matching.
	if (const TSharedPtr<const FVerseCodeModelField> Mesh = Class->GetField(TEXT("Mesh")).Pin())
	{
		TestFalse(TEXT("Mesh is not reported as having accessors"), Mesh->HasAccessors());
	}
	else
	{
		AddError(TEXT("Mesh is missing from the class."));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A digest-backed field reads its real default rather than its type's zero value, and an override of it
// starts from that default.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDigestNativeDefaultTest, "System.VerseCodeModel.SuperClass.DigestNativeDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDigestNativeDefaultTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelSuperClassTestsPrivate;

	FString SourceText;
	{
		const FTestScope Scope(DigestAccessorSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("digest_mesh"));
		if (!Class.IsValid())
		{
			return false;
		}

		// CastShadow defaults to true and HiddenInGame to false, so zero-filling cannot pass both.
		const TSharedPtr<const FVerseCodeModelField> CastShadow = Class->GetField(TEXT("CastShadow")).Pin();
		const TSharedPtr<const FVerseCodeModelField> HiddenInGame = Class->GetField(TEXT("HiddenInGame")).Pin();
		const TSharedPtr<const FVerseCodeModelField> Collidable = Class->GetField(TEXT("Collidable")).Pin();
		if (!TestNotNull(TEXT("CastShadow is inherited"), CastShadow.Get())
			|| !TestNotNull(TEXT("HiddenInGame is inherited"), HiddenInGame.Get())
			|| !TestNotNull(TEXT("Collidable is inherited"), Collidable.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelLogicValue> CastShadowValue =
			CastNode<FVerseCodeModelLogicValue>(CastShadow->GetValue().Pin());
		if (TestNotNull(TEXT("CastShadow is a logic"), CastShadowValue.Get()))
		{
			TestTrue(TEXT("CastShadow reads its real default"), CastShadowValue->GetValue());
		}

		const TSharedPtr<const FVerseCodeModelLogicValue> HiddenInGameValue =
			CastNode<FVerseCodeModelLogicValue>(HiddenInGame->GetValue().Pin());
		if (TestNotNull(TEXT("HiddenInGame is a logic"), HiddenInGameValue.Get()))
		{
			TestFalse(TEXT("HiddenInGame reads its real default"), HiddenInGameValue->GetValue());
		}

		TestTrue(
			TEXT("Collidable shows no invented value"),
			Collidable->GetValue().Pin()->IsA<FVerseCodeModelUnsupportedValue>());

		if (!TestTrue(TEXT("Overrides CastShadow"), Class->RequestFieldOverride(TEXT("CastShadow")).IsValid()))
		{
			return false;
		}

		if (!TestTrue(
				TEXT("Source regenerated"),
				Scope.GetCodeModel().Source().RegenerateClassSourceText(FTestScope::MakeTestVersePath(TEXT("digest_mesh")), SourceText)))
		{
			return false;
		}
	}

	TestTrue(
		TEXT("The override starts from the real default"),
		UE::VerseCodeModel::Tests::StripWhitespace(SourceText).Contains(TEXT("varCastShadow<override>:logic=true")));

	const FTestScope Reparsed(SourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
