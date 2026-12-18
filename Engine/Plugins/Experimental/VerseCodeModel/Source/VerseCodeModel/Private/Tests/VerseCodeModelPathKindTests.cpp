// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "UObject/Class.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelPathKindTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * Every kind some test below asserts. PathKind.Coverage fails on a member missing from this list, so a kind added to
 * EVersePathKind cannot go untested unnoticed: add the assertion, then the kind here.
 */
const EVersePathKind TestedKinds[] =
{
	EVersePathKind::Unknown,
	EVersePathKind::Class,
	EVersePathKind::Interface,
	EVersePathKind::Struct,
	EVersePathKind::Data,
	EVersePathKind::Enumeration,
	EVersePathKind::Enumerator,
	EVersePathKind::Function,
	EVersePathKind::Module,
	EVersePathKind::ModuleAlias,
	EVersePathKind::TypeAlias,
	EVersePathKind::TypeVariable,
	EVersePathKind::Union,
	EVersePathKind::UnionVariant,
};

/** The common kinds. The rest each have a snippet of their own. */
const TCHAR* KindsSnippet = TEXT(R"(
	pathkind_class<public> := class<concrete>:
	    Value<public>:int = 1
	    Method<public>():void = {}

	pathkind_interface<public> := interface:
	    Label<public>:string = "unnamed"

	pathkind_struct<public> := struct:
	    StructValue:int = 2

	pathkind_module<public> := module:
	    nested_class<public> := class<concrete>:
	        NestedValue<public>:int = 3

	pathkind_function<public>():void = {}
)");

/** Kept apart from KindsSnippet so that a type alias the compiler rejects fails only the test that needs it. */
const TCHAR* AliasSnippet = TEXT(R"(
	alias_target<public> := class<concrete>:
	    Value<public>:int = 1

	pathkind_alias<public> := alias_target
)");

/** Kept apart from KindsSnippet for the same reason as AliasSnippet. */
const TCHAR* EnumerationSnippet = TEXT(R"(
	pathkind_enum<public> := enum:
	    First
	    Second
)");

/** Kept apart from KindsSnippet for the same reason as AliasSnippet. */
const TCHAR* ModuleAliasSnippet = TEXT(R"(
	aliased_module<public> := module:
	    aliased_class<public> := class<concrete>:
	        Value<public>:int = 1

	pathkind_module_alias := import(/vcm_tests/aliased_module)
)");

/** The compiler makes `t` a definition of the function that introduces it. */
const TCHAR* TypeVariableSnippet = TEXT(R"(
	pathkind_identity(X:t where t:type):t = X
)");

/** Classes the model edits in memory, against the program's answers. */
const TCHAR* ModelSnippet = TEXT(R"(
	pathkind_model_compiled<public> := class<concrete>:
	    Value<public>:int = 1

	pathkind_model_removed<public> := class<concrete>:
	    Value<public>:int = 1

	pathkind_model_base<public> := class:
	    Inherited<public>:int = 1
	    Run<public>():int = 1

	pathkind_model_derived<public> := class(pathkind_model_base):
	    Own<public>:int = 2
)");

/** The compiler accepts `union` only when it targets the Verse VM and verse.EnableUnions is on. */
const TCHAR* UnionSnippet = TEXT(R"(
	pathkind_union := union:
	    Number:int
	    Nothing:void
)");

/** Compared as enum names so that a failure reports both kinds by name rather than by number. */
void TestPathKind(FAutomationTestBase& Test, const FTestScope& Scope, const FString& RelativePath, EVersePathKind ExpectedKind)
{
	const EVersePathKind Kind = Scope.GetCodeModel().Query().GetVersePathKind(FTestScope::MakeTestVersePath(RelativePath));

	Test.TestEqual(
		*FString::Printf(TEXT("'%s' kind"), *RelativePath),
		UEnum::GetValueAsString(Kind),
		UEnum::GetValueAsString(ExpectedKind));
}

} // namespace VerseCodeModelPathKindTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPathKindTest, "System.VerseCodeModel.PathKind.Declarations", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPathKindTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelPathKindTestsPrivate;

	const FTestScope Scope(KindsSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestPathKind(*this, Scope, TEXT("pathkind_class"), EVersePathKind::Class);
	TestPathKind(*this, Scope, TEXT("pathkind_class/Value"), EVersePathKind::Data);
	TestPathKind(*this, Scope, TEXT("pathkind_class/Method"), EVersePathKind::Function);

	// The compiler gives interfaces and structs the definition kind of a class; the path kind splits them out.
	TestPathKind(*this, Scope, TEXT("pathkind_interface"), EVersePathKind::Interface);
	TestPathKind(*this, Scope, TEXT("pathkind_struct"), EVersePathKind::Struct);
	TestPathKind(*this, Scope, TEXT("pathkind_struct/StructValue"), EVersePathKind::Data);

	// The path and the class extracted from it have to agree.
	const TSharedPtr<FVerseCodeModelClass> Interface = Scope.FindSubjectClass(*this, TEXT("pathkind_interface"));
	const TSharedPtr<FVerseCodeModelClass> Struct = Scope.FindSubjectClass(*this, TEXT("pathkind_struct"));
	if (Interface.IsValid() && Struct.IsValid())
	{
		TestTrue(TEXT("'pathkind_interface' extracts as an interface"), Interface->GetClassKind() == EVerseCodeModelClassKind::Interface);
		TestTrue(TEXT("'pathkind_struct' extracts as a struct"), Struct->GetClassKind() == EVerseCodeModelClassKind::Struct);
	}

	TestPathKind(*this, Scope, TEXT("pathkind_module"), EVersePathKind::Module);
	TestPathKind(*this, Scope, TEXT("pathkind_module/nested_class"), EVersePathKind::Class);
	TestPathKind(*this, Scope, TEXT("pathkind_module/nested_class/NestedValue"), EVersePathKind::Data);

	TestPathKind(*this, Scope, TEXT("pathkind_function"), EVersePathKind::Function);

	TestPathKind(*this, Scope, TEXT("does_not_exist"), EVersePathKind::Unknown);
	TestPathKind(*this, Scope, TEXT("pathkind_class/DoesNotExist"), EVersePathKind::Unknown);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPathKindAliasTest, "System.VerseCodeModel.PathKind.Alias", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPathKindAliasTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelPathKindTestsPrivate;

	const FTestScope Scope(AliasSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestPathKind(*this, Scope, TEXT("pathkind_alias"), EVersePathKind::TypeAlias);
	TestPathKind(*this, Scope, TEXT("alias_target"), EVersePathKind::Class);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPathKindEnumerationTest, "System.VerseCodeModel.PathKind.Enumeration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPathKindEnumerationTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelPathKindTestsPrivate;

	const FTestScope Scope(EnumerationSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestPathKind(*this, Scope, TEXT("pathkind_enum"), EVersePathKind::Enumeration);
	TestPathKind(*this, Scope, TEXT("pathkind_enum/First"), EVersePathKind::Enumerator);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPathKindModuleAliasTest, "System.VerseCodeModel.PathKind.ModuleAlias", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPathKindModuleAliasTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelPathKindTestsPrivate;

	const FTestScope Scope(ModuleAliasSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestPathKind(*this, Scope, TEXT("pathkind_module_alias"), EVersePathKind::ModuleAlias);
	TestPathKind(*this, Scope, TEXT("aliased_module"), EVersePathKind::Module);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPathKindTypeVariableTest, "System.VerseCodeModel.PathKind.TypeVariable", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPathKindTypeVariableTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelPathKindTestsPrivate;

	const FTestScope Scope(TypeVariableSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestPathKind(*this, Scope, TEXT("pathkind_identity"), EVersePathKind::Function);
	TestPathKind(*this, Scope, TEXT("pathkind_identity/t"), EVersePathKind::TypeVariable);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPathKindUnionTest, "System.VerseCodeModel.PathKind.Union", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPathKindUnionTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelPathKindTestsPrivate;

	// Matches how the compiler picks its target VM: a BPVM build rejects the union macro whatever the cvar says.
#if WITH_VERSE_BPVM
	AddInfo(TEXT("Skipped: Verse unions need a target that compiles for the Verse VM rather than the BPVM."));
	return true;
#else
	IConsoleVariable* EnableUnions = IConsoleManager::Get().FindConsoleVariable(TEXT("verse.EnableUnions"));
	if (!TestNotNull(TEXT("verse.EnableUnions exists"), EnableUnions))
	{
		return false;
	}

	// Process-wide, and read while the snippet compiles, so it has to be on before the scope builds and back off after.
	const bool bWasEnabled = EnableUnions->GetBool();
	EnableUnions->Set(true, ECVF_SetByCode);
	ON_SCOPE_EXIT
	{
		EnableUnions->Set(bWasEnabled, ECVF_SetByCode);
	};

	const FTestScope Scope(UnionSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestPathKind(*this, Scope, TEXT("pathkind_union"), EVersePathKind::Union);
	TestPathKind(*this, Scope, TEXT("pathkind_union/Number"), EVersePathKind::UnionVariant);

	return true;
#endif
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPathKindModelTest, "System.VerseCodeModel.PathKind.Model", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPathKindModelTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelPathKindTestsPrivate;

	const FTestScope Scope(ModelSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();

	const UE::Core::FVersePath AddedPath = FTestScope::MakeTestVersePath(TEXT("pathkind_model_added"));
	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.FindClass(AddedPath).Pin();
	if (!TestNotNull(TEXT("Added class resolves"), Added.Get())
		|| !TestTrue(TEXT("Field added to the added class"), Added->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid()))
	{
		return false;
	}

	TestPathKind(*this, Scope, TEXT("pathkind_model_added"), EVersePathKind::Class);
	TestPathKind(*this, Scope, TEXT("pathkind_model_added/Count"), EVersePathKind::Data);
	TestPathKind(*this, Scope, TEXT("pathkind_model_added/Missing"), EVersePathKind::Unknown);
	TestTrue(TEXT("FindDefinition finds the added class"),
		CodeModel.FindDefinition(AddedPath).Pin().Get() == Added.Get());
	TestTrue(TEXT("FindDefinition finds the added class's field"),
		CodeModel.FindDefinition(FTestScope::MakeTestVersePath(TEXT("pathkind_model_added/Count"))).IsValid());

	const TSharedPtr<FVerseCodeModelClass> Compiled = Scope.FindSubjectClass(*this, TEXT("pathkind_model_compiled"));
	if (!Compiled.IsValid()
		|| !TestTrue(TEXT("Field added to the compiled class"), Compiled->AddField(TEXT("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(4)).IsValid()))
	{
		return false;
	}

	TestPathKind(*this, Scope, TEXT("pathkind_model_compiled/Value"), EVersePathKind::Data);
	TestPathKind(*this, Scope, TEXT("pathkind_model_compiled/Extra"), EVersePathKind::Data);
	TestTrue(TEXT("FindDefinition finds the field added to the compiled class"),
		CodeModel.FindDefinition(FTestScope::MakeTestVersePath(TEXT("pathkind_model_compiled/Extra"))).IsValid());

	// A requested override is declared by the class that requests it, at that class's path, where the program has
	// nothing until a build: the kind comes from the model. Before the request the subclass only inherits the member,
	// which is declared at the base's path.
	const TSharedPtr<FVerseCodeModelClass> Derived = Scope.FindSubjectClass(*this, TEXT("pathkind_model_derived"));
	if (Derived.IsValid())
	{
		TestPathKind(*this, Scope, TEXT("pathkind_model_derived/Inherited"), EVersePathKind::Unknown);
		TestPathKind(*this, Scope, TEXT("pathkind_model_derived/Run"), EVersePathKind::Unknown);

		const TSharedPtr<FVerseCodeModelField> Inherited = Derived->RequestFieldOverride(TEXT("Inherited")).Pin();
		if (TestNotNull(TEXT("Requested an override of Inherited"), Inherited.Get()))
		{
			TestPathKind(*this, Scope, TEXT("pathkind_model_derived/Inherited"), EVersePathKind::Data);
			TestTrue(TEXT("FindDefinition finds the requested field override"),
				CodeModel.FindDefinition(FTestScope::MakeTestVersePath(TEXT("pathkind_model_derived/Inherited"))).Pin().Get() == Inherited.Get());
		}

		const TSharedPtr<FVerseCodeModelFunction> Run = Derived->RequestFunctionOverride(TEXT("Run")).Pin();
		if (TestNotNull(TEXT("Requested an override of Run"), Run.Get()))
		{
			TestPathKind(*this, Scope, TEXT("pathkind_model_derived/Run"), EVersePathKind::Function);
			TestTrue(TEXT("FindDefinition finds the requested function override"),
				CodeModel.FindDefinition(FTestScope::MakeTestVersePath(TEXT("pathkind_model_derived/Run"))).Pin().Get() == Run.Get());
		}

		TestPathKind(*this, Scope, TEXT("pathkind_model_base/Inherited"), EVersePathKind::Data);
		TestPathKind(*this, Scope, TEXT("pathkind_model_base/Run"), EVersePathKind::Function);
	}

	// A class RemoveClass took out is gone as the user will have it after the save, built or not, and its members with it.
	TestTrue(TEXT("Removed the compiled class"), CodeModel.RemoveClass(FTestScope::MakeTestVersePath(TEXT("pathkind_model_removed"))).bOk);
	TestPathKind(*this, Scope, TEXT("pathkind_model_removed"), EVersePathKind::Unknown);
	TestPathKind(*this, Scope, TEXT("pathkind_model_removed/Value"), EVersePathKind::Unknown);
	TestFalse(TEXT("HasVersePath reads the removed class as gone"), CodeModel.Query().HasVersePath(FTestScope::MakeTestVersePath(TEXT("pathkind_model_removed"))));
	TestFalse(TEXT("FindClass no longer hands out the removed class"), CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("pathkind_model_removed"))).IsValid());

	const UE::Core::FVersePath DroppedPath = FTestScope::MakeTestVersePath(TEXT("pathkind_model_dropped"));
	if (TestTrue(TEXT("Added the class to drop"), CodeModel.AddClass(DroppedPath).IsValid()))
	{
		TestPathKind(*this, Scope, TEXT("pathkind_model_dropped"), EVersePathKind::Class);
		TestTrue(TEXT("Removed the added class"), CodeModel.RemoveClass(DroppedPath).bOk);
		TestPathKind(*this, Scope, TEXT("pathkind_model_dropped"), EVersePathKind::Unknown);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelPathKindCoverageTest, "System.VerseCodeModel.PathKind.Coverage", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelPathKindCoverageTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelPathKindTestsPrivate;

	const UEnum* KindEnum = StaticEnum<EVersePathKind>();

	// NumEnums counts the _MAX entry UHT appends.
	for (int32 Index = 0; Index < KindEnum->NumEnums() - 1; ++Index)
	{
		const EVersePathKind Kind = static_cast<EVersePathKind>(KindEnum->GetValueByIndex(Index));
		TestTrue(
			*FString::Printf(TEXT("%s is asserted by a PathKind test"), *KindEnum->GetNameStringByIndex(Index)),
			TArrayView<const EVersePathKind>(TestedKinds).Contains(Kind));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
