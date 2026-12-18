// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelAccessEnforcementTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** A module owning restricted declarations, and another module whose classes the model edits. */
const TCHAR* EnforcementSnippet = TEXT(R"(
	model_owner<public> := module:
	    base_class<public> := class<concrete>:
	        OpenValue<public>:int = 1
	        SharedValue<protected>:int = 2
	        OwnValue<private>:int = 3
	        SharedFunc<public>():void = {}
	        OwnFunc<private>():void = {}

	    sealed_class<public> := class<internal>:
	        Value<public>:int = 4

	    owner_class<public> := class<concrete>:
	        Value<public>:int = 5

	model_outsider<public> := module:
	    derived_class<public> := class<concrete>(model_owner.base_class):
	        Extra<public>:int = 6

	    plain_class<public> := class<concrete>:
	        Extra<public>:int = 7
)");

} // namespace VerseCodeModelAccessEnforcementTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessEnforcementSupertypeTest, "System.VerseCodeModel.AccessEnforcement.Supertype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessEnforcementSupertypeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessEnforcementTestsPrivate;

	const FTestScope Scope(EnforcementSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("model_outsider/plain_class"));
	if (!Plain.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("An open class can be inherited from another module"),
		Plain->CanAddSupertype(FTestScope::MakeTestVersePath(TEXT("model_owner/base_class"))).bOk);

	// class<internal> restricts subclassing to its module, as the compiler does.
	TestFalse(TEXT("class<internal> cannot be inherited from another module"),
		Plain->CanAddSupertype(FTestScope::MakeTestVersePath(TEXT("model_owner/sealed_class"))).bOk);
	TestFalse(TEXT("AddSupertype refuses it too"),
		Plain->AddSupertype(FTestScope::MakeTestVersePath(TEXT("model_owner/sealed_class"))).bOk);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessEnforcementOverrideTest, "System.VerseCodeModel.AccessEnforcement.Override", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessEnforcementOverrideTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessEnforcementTestsPrivate;

	const FTestScope Scope(EnforcementSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Derived = Scope.FindSubjectClass(*this, TEXT("model_outsider/derived_class"));
	if (!Derived.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A public member can be overridden"), Derived->RequestFieldOverride(TEXT("OpenValue")).IsValid());
	TestTrue(TEXT("A protected member can be overridden by a subclass in another module"), Derived->RequestFieldOverride(TEXT("SharedValue")).IsValid());
	TestFalse(TEXT("A private member cannot be overridden"), Derived->RequestFieldOverride(TEXT("OwnValue")).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessEnforcementFieldTest, "System.VerseCodeModel.AccessEnforcement.Field", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessEnforcementFieldTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessEnforcementTestsPrivate;

	const FTestScope Scope(EnforcementSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("model_outsider/plain_class"));
	const TSharedPtr<FVerseCodeModelClass> Owner = Scope.FindSubjectClass(*this, TEXT("model_owner/owner_class"));
	const TSharedPtr<FVerseCodeModelValue> Sealed = CodeModel.MakeValueForClass(FTestScope::MakeTestVersePath(TEXT("model_owner/sealed_class")));
	const TSharedPtr<FVerseCodeModelValue> Open = CodeModel.MakeValueForClass(FTestScope::MakeTestVersePath(TEXT("model_owner/base_class")));
	if (!Plain.IsValid() || !Owner.IsValid() || !TestNotNull(TEXT("Sealed value"), Sealed.Get()) || !TestNotNull(TEXT("Open value"), Open.Get()))
	{
		return false;
	}

	TestTrue(TEXT("A field of an open class can be added from another module"), Plain->AddField(TEXT("OpenHolder"), Open.ToSharedRef()).IsValid());

	// Its archetype would construct a class<internal> from outside its module.
	TestFalse(TEXT("A field constructing class<internal> cannot be added from another module"), Plain->AddField(TEXT("SealedHolder"), Sealed.ToSharedRef()).IsValid());
	TestTrue(TEXT("The same field can be added inside the module"),
		Owner->AddField(TEXT("SealedHolder"), CodeModel.MakeValueForClass(FTestScope::MakeTestVersePath(TEXT("model_owner/sealed_class"))).ToSharedRef()).IsValid());

	// A retype is held to the same rule as a declaration.
	const TSharedPtr<FVerseCodeModelField> Extra = Plain->GetMutableField(TEXT("Extra")).Pin();
	if (TestNotNull(TEXT("Extra"), Extra.Get()))
	{
		TestFalse(TEXT("A field cannot be retyped to a class<internal> from another module"),
			Extra->ChangeType(CodeModel.MakeValueForClass(FTestScope::MakeTestVersePath(TEXT("model_owner/sealed_class"))).ToSharedRef()));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessEnforcementPasteTest, "System.VerseCodeModel.AccessEnforcement.Paste", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessEnforcementPasteTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessEnforcementTestsPrivate;

	const FTestScope Scope(EnforcementSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("model_outsider/plain_class"));
	const TSharedPtr<FVerseCodeModelClass> Owner = Scope.FindSubjectClass(*this, TEXT("model_owner/owner_class"));
	const TSharedPtr<FVerseCodeModelClass> Derived = Scope.FindSubjectClass(*this, TEXT("model_outsider/derived_class"));
	if (!Plain.IsValid() || !Owner.IsValid() || !Derived.IsValid())
	{
		return false;
	}

	// A pasted field constructing class<internal> is refused outside its module, and the pre-check agrees.
	const FString SealedField = TEXT("using { /vcm_tests/model_owner }\n\nSealedHolder:sealed_class = sealed_class{}");
	TestFalse(TEXT("CanImport refuses a field constructing class<internal> in another module"), Plain->CanImportFieldVerseText(SealedField).bOk);
	TestFalse(TEXT("Import adds nothing for it"), Plain->ImportFieldVerseText(SealedField).IsValid());
	TestTrue(TEXT("The same field can be pasted inside the module"), Owner->CanImportFieldVerseText(SealedField).bOk);

	// A pasted override is held to the same rule as the override toggle.
	TestFalse(TEXT("CanImport refuses an override of a private member"), Derived->CanImportFieldVerseText(TEXT("OwnValue<override>:int = 9")).bOk);
	TestTrue(TEXT("An override of a protected member can be pasted"), Derived->CanImportFieldVerseText(TEXT("SharedValue<override>:int = 9")).bOk);

	// The import builds function overrides itself, so the fit check carries the rule.
	TestFalse(TEXT("CanImport refuses an override of a private function"), Derived->CanImportFunctionVerseText(TEXT("OwnFunc<override>():void = {}")).bOk);
	TestTrue(TEXT("An override of a public function can be pasted"), Derived->CanImportFunctionVerseText(TEXT("SharedFunc<override>():void = {}")).bOk);
	TestFalse(TEXT("Import adds no override of a private function"), Derived->ImportFunctionVerseText(TEXT("OwnFunc<override>():void = {}")).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessEnforcementUnbuiltClassTest, "System.VerseCodeModel.AccessEnforcement.UnbuiltClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessEnforcementUnbuiltClassTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessEnforcementTestsPrivate;

	const FTestScope Scope(EnforcementSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath NewClassPath = FTestScope::MakeTestVersePath(TEXT("unbuilt_class"));
	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(NewClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> NewClass = CodeModel.FindClass(NewClassPath).Pin();
	if (!TestNotNull(TEXT("The added class resolves"), NewClass.Get()))
	{
		return false;
	}

	// Checked from its module, which the compiled program has.
	TestFalse(TEXT("An unbuilt class cannot inherit class<internal> from another module"),
		NewClass->CanAddSupertype(FTestScope::MakeTestVersePath(TEXT("model_owner/sealed_class"))).bOk);
	TestTrue(TEXT("An unbuilt class can inherit an open class"),
		NewClass->AddSupertype(FTestScope::MakeTestVersePath(TEXT("model_owner/base_class"))).bOk);

	// Protected depends on being a subtype, which the module cannot tell; an overriding class is one.
	TestTrue(TEXT("An unbuilt class can override a protected member it inherits"), NewClass->RequestFieldOverride(TEXT("SharedValue")).IsValid());
	TestFalse(TEXT("An unbuilt class cannot override a private member"), NewClass->RequestFieldOverride(TEXT("OwnValue")).IsValid());

	// A supertype no build has seen has nothing to check against yet.
	const UE::Core::FVersePath OtherNewPath = FTestScope::MakeTestVersePath(TEXT("unbuilt_subclass"));
	if (TestTrue(TEXT("Second class added"), CodeModel.AddClass(OtherNewPath).IsValid()))
	{
		const TSharedPtr<FVerseCodeModelClass> Subclass = CodeModel.FindClass(OtherNewPath).Pin();
		TestTrue(TEXT("An unbuilt class can inherit another unbuilt class"), Subclass.IsValid() && Subclass->AddSupertype(NewClassPath));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
