// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseCodeModelEditSequence.h"
#include "VerseCodeModel.h"

// Two or three edits where the second has to see what the first one left, which the program does not have yet: each
// test is the shortest series for one such pair. The longer series are in VerseCodeModelEditSequenceTests.cpp.

// -----------------------------------------------------------------------------------------------------
// A function renamed and not saved yet takes every edit of its signature: the declaration those edits read
// back spells the function's new name.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequencePairRenamedFunctionSignatureTest, "System.VerseCodeModel.EditSequence.RenamedFunctionSignature", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequencePairRenamedFunctionSignatureTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, TEXT(R"(
		eg_sig_host<public> := class:
		    Step<public>(N:int):int =
		        N + 1
	)"), {}, [](FSequence& S)
	{
		const TSharedPtr<FVerseCodeModelClass> Host = S.Class(TEXT("eg_sig_host"));
		const TSharedPtr<FVerseCodeModelFunction> Function = S.Function(TEXT("eg_sig_host"), TEXT("Step"));

		S.Step(TEXT("A function is renamed"), [&] { return Host->RenameFunction(TEXT("Step"), TEXT("Advance")).bOk; });
		S.Step(TEXT("The renamed function takes a parameter"), [&] { return Function->AddParameter(TEXT("Scale:int")); });
		S.Step(TEXT("Its first parameter is renamed"), [&] { return Function->RenameParameter(0, TEXT("Amount")) && Function->SetBodyText(TEXT("Amount + 1")); });
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class is added, then a class the build has is renamed in the same module, before any save.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequencePairRenamedHostTest, "System.VerseCodeModel.EditSequence.RenamedHostOfAddedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequencePairRenamedHostTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, TEXT(R"(
		eg_host_host<public> := class {}

		eg_host_other<public> := class {}
	)"), {}, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		S.Step(TEXT("A class is added"), [&]
		{
			return CodeModel.AddClass(FSequence::Path(TEXT("eg_host_new"))).IsValid();
		});
		S.Step(TEXT("A class the build has is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("eg_host_host")), TEXT("eg_host_moved")).IsValid(); });
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The other way round: a class is added to the module of a class renamed and not saved yet.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequencePairAddedBesideRenamedTest, "System.VerseCodeModel.EditSequence.ClassAddedBesideRenamedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequencePairAddedBesideRenamedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, TEXT(R"(
		eg_beside_host<public> := class {}

		eg_beside_other<public> := class {}
	)"), {}, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		S.Step(TEXT("A class is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("eg_beside_host")), TEXT("eg_beside_moved")).IsValid(); });
		S.Step(TEXT("A class is added to the module of the renamed class"), [&]
		{
			return CodeModel.AddClass(FSequence::Path(TEXT("eg_beside_new"))).IsValid();
		});
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An option and an array make their new values from a default they hold: after a member of the struct
// they hold is renamed, a value made from it is written under the member's new name.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequencePairValueAfterMemberRenameTest, "System.VerseCodeModel.EditSequence.ValueMadeAfterMemberRename", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequencePairValueAfterMemberRenameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, TEXT(R"(
		eg_made_part<public> := struct:
		    Width<public>:int = 1

		eg_made_holder<public> := class:
		    Best<public>:?eg_made_part = false
		    Parts<public>:[]eg_made_part = array{}
	)"), {}, [](FSequence& S)
	{
		const TSharedPtr<FVerseCodeModelClass> Part = S.Class(TEXT("eg_made_part"));
		const TSharedPtr<FVerseCodeModelOptionValue> Best = S.Value<FVerseCodeModelOptionValue>(TEXT("eg_made_holder"), TEXT("Best"));
		const TSharedPtr<FVerseCodeModelArrayValue> Parts = S.Value<FVerseCodeModelArrayValue>(TEXT("eg_made_holder"), TEXT("Parts"));

		S.Step(TEXT("A member of the struct is renamed"), [&] { return Part->RenameField(TEXT("Width"), TEXT("Breadth")).bOk; });
		S.Step(TEXT("An option of the struct is set, and its member"), [&]
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Held = CastNode<FVerseCodeModelArchetypeValue>(Best->Set().Pin());
			return Held.IsValid() && Held->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Breadth"), 2).bOk;
		});
		S.Step(TEXT("An element is added to an array of the struct, and its member set"), [&]
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Element = CastNode<FVerseCodeModelArchetypeValue>(Parts->AddElement().Pin());
			return Element.IsValid() && Element->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Breadth"), 3).bOk;
		});
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An archetype made of a class lists the members the class overrides as its own, whether or not a build
// has seen the overrides.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequencePairArchetypeOverrideTest, "System.VerseCodeModel.EditSequence.ArchetypeOfClassWithNewOverride", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequencePairArchetypeOverrideTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, TEXT(R"(
		eg_over_base<public> := class:
		    Size<public>:int = 1

		eg_over_derived<public> := class(eg_over_base) {}

		eg_over_holder<public> := class {}
	)"), {}, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		const TSharedPtr<FVerseCodeModelClass> Derived = S.Class(TEXT("eg_over_derived"));
		const TSharedPtr<FVerseCodeModelClass> Holder = S.Class(TEXT("eg_over_holder"));

		S.Step(TEXT("A class overrides a field it inherits"), [&]
		{
			return Derived->RequestFieldOverride(TEXT("Size"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(4))).IsValid();
		});
		S.Step(TEXT("Another class is given a field holding it"), [&]
		{
			const TSharedPtr<FVerseCodeModelValue> Archetype = CodeModel.MakeValueForClass(FSequence::Path(TEXT("eg_over_derived")));
			return Archetype.IsValid() && Holder->AddField(TEXT("Held"), Archetype.ToSharedRef()).IsValid();
		});
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A build that has not seen a save puts every rename back and keeps the classes added since: one of
// those that names a renamed class follows the name back, so what a save would write still compiles.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequencePairAddedClassKeptTest, "System.VerseCodeModel.EditSequence.AddedClassNamingRenamedClassAfterBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequencePairAddedClassKeptTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, TEXT(R"(
		eg_kept_base<public> := class {}

		eg_kept_host<public> := class {}
	)"), {}, [](FSequence& S)
	{
		FVerseCodeModel& CodeModel = S.Model();
		S.Step(TEXT("A class is renamed"), [&] { return CodeModel.RenameClass(FSequence::Path(TEXT("eg_kept_base")), TEXT("eg_kept_root")).IsValid(); });
		S.Step(TEXT("A class is added under the renamed class"), [&]
		{
			const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(FSequence::Path(TEXT("eg_kept_new"))).Pin();
			return Added.IsValid() && Added->AddSupertype(FSequence::Path(TEXT("eg_kept_root"))).bOk;
		});
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A body given new text and then its first text again is a kept declaration again: its function, and
// its class, are not left modified with nothing changed.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequencePairBodyPutBackTest, "System.VerseCodeModel.EditSequence.BodyTextPutBack", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequencePairBodyPutBackTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, TEXT(R"(
		eg_body_host<public> := class:
		    Count<public>:int = 1
		    Step<public>():int = Count + 1
	)"), {}, [](FSequence& S)
	{
		const TSharedPtr<FVerseCodeModelFunction> Function = S.Function(TEXT("eg_body_host"), TEXT("Step"));

		S.Step(TEXT("A body is replaced"), [&] { return Function->SetBodyText(TEXT("Count + 2")); });
		S.Step(TEXT("The body takes its first text back"), [&] { return Function->SetBodyText(TEXT("Count + 1")); });
		S.CheckBackToStart();
	});

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A superclass added to a class that already lists an interface is listed first, as a build lists it,
// though the declaration comes to name it after the interface.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequencePairSuperclassOrderTest, "System.VerseCodeModel.EditSequence.SuperclassAddedAfterInterface", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequencePairSuperclassOrderTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunAll(*this, TEXT(R"(
		eg_order_base<public> := class {}

		eg_order_contract<public> := interface {}

		eg_order_subject<public> := class(eg_order_contract) {}
	)"), {}, [](FSequence& S)
	{
		const TSharedPtr<FVerseCodeModelClass> Subject = S.Class(TEXT("eg_order_subject"));
		S.Step(TEXT("A class that lists an interface takes a superclass"), [&] { return Subject->AddSupertype(FSequence::Path(TEXT("eg_order_base"))).bOk; });
	});

	return true;
}

#endif // WITH_AUTOMATION_TESTS
