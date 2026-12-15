// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "Misc/AutomationTest.h"

// UE-417395: a write that leaves out an entry keeps it and warns. The warning names a way to delete the entry that this dialect accepts,
// not a (Head Name :!delete) tombstone, which it refuses.
namespace AnimBlueprintKeptEntryWarningTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	// The AnimGraph of LocomotionDoc without its state machine node.
	constexpr const TCHAR* AnimGraphWithoutMachine = TEXT(
		"(animgraph `AnimGraph`\n"
		"\t(bind Pose (`IdentityPose`))\n"
		"\t(bind Root_0 (`Root` :`Result` Pose)))\n");
}

BEGIN_DEFINE_SPEC(FAnimBlueprintKeptEntryWarningSpec, "GraphDsl.AnimBlueprint.KeptEntryWarning", AnimBlueprintKeptEntryWarningTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintKeptEntryWarningTestScope::FAnimBlueprintFixture> Fixture;
END_DEFINE_SPEC(FAnimBlueprintKeptEntryWarningSpec)

void FAnimBlueprintKeptEntryWarningSpec::Define()
{
	using namespace AnimBlueprintKeptEntryWarningTestScope;

	AfterEach([this]()
	{
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		Fixture->Asset->ClearFlags(RF_Standalone);
		Fixture.Reset();
	});

	It("warns about a state machine left out of the text with a way to delete it that the dialect accepts", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintKeptEntryWarningTest")));
		if (!WriteOk(*this, Fixture->Path, LocomotionDoc))
		{
			return;
		}
		// Only the AnimGraph, with the machine node still in it: the machine's own entry is left out.
		const TValueOrError<FGraphDslResult, FGraphDslError> Write = FGraphDslService::Get().Write(Domain(), Fixture->Path, TEXT(
			"(animgraph `AnimGraph`\n"
			"\t(bind Locomotion (`StateMachine` :`Machine` `Locomotion`))\n"
			"\t(bind Root_0 (`Root` :`Result` Locomotion)))\n"), FString());
		if (!TestFalse(*FString::Printf(TEXT("the write succeeds (%s)"), *ErrorText(Write)), Write.HasError()))
		{
			return;
		}
		const FString Warnings = FString::Join(Write.GetValue().Warnings, TEXT("\n"));
		TestTrue(*FString::Printf(TEXT("a warning names the kept machine (got: %s)"), *Warnings), Warnings.Contains(TEXT("state machine 'Locomotion'")));
		TestFalse(*FString::Printf(TEXT("no warning suggests a tombstone (got: %s)"), *Warnings), Warnings.Contains(TEXT(":!delete")));
		TestTrue(*FString::Printf(TEXT("the warning names the way to delete it (got: %s)"), *Warnings),
			Warnings.Contains(TEXT("leave the node that holds it out of the text of its graph")));
		TestTrue(TEXT("the machine is kept"), Fixture->Machine() != nullptr);

		// The way the warning names: leave the node that holds the machine out of the text of its graph.
		if (WriteOk(*this, Fixture->Path, AnimGraphWithoutMachine))
		{
			TestNull(TEXT("the machine is deleted with its node"), Fixture->Machine());
		}
	});

	It("warns about an AnimGraph left out of the text that it cannot be deleted", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintKeptEntryWarningTest")));
		if (!WriteOk(*this, Fixture->Path, LocomotionDoc))
		{
			return;
		}
		// Only the state machine: the AnimGraph's entry is left out.
		FString MachineOnly(LocomotionDoc);
		MachineOnly.RightChopInline(MachineOnly.Find(TEXT("(statemachine")));
		const TValueOrError<FGraphDslResult, FGraphDslError> Write = FGraphDslService::Get().Write(Domain(), Fixture->Path, MachineOnly, FString());
		if (!TestFalse(*FString::Printf(TEXT("the write succeeds (%s)"), *ErrorText(Write)), Write.HasError()))
		{
			return;
		}
		const FString Warnings = FString::Join(Write.GetValue().Warnings, TEXT("\n"));
		TestTrue(*FString::Printf(TEXT("the warning says the AnimGraph cannot be deleted (got: %s)"), *Warnings),
			Warnings.Contains(TEXT("AnimGraph 'AnimGraph'")) && Warnings.Contains(TEXT("cannot be deleted")));
		TestFalse(*FString::Printf(TEXT("no warning suggests a tombstone (got: %s)"), *Warnings), Warnings.Contains(TEXT(":!delete")));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
