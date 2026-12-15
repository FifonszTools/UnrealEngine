// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

// UE-417111: a refused Write leaves the Animation Blueprint as it was, also its compile status and its dirty flag; before, the status
// stayed BS_Dirty after the rollback.
namespace AnimBlueprintRefusedWriteStatusTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;
}

BEGIN_DEFINE_SPEC(FAnimBlueprintRefusedWriteStatusSpec, "GraphDsl.AnimBlueprint.RefusedWriteStatus", AnimBlueprintRefusedWriteStatusTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintRefusedWriteStatusTestScope::FAnimBlueprintFixture> Fixture;
END_DEFINE_SPEC(FAnimBlueprintRefusedWriteStatusSpec)

void FAnimBlueprintRefusedWriteStatusSpec::Define()
{
	using namespace AnimBlueprintRefusedWriteStatusTestScope;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintRefusedWriteStatusTest")));
		WriteOk(*this, Fixture->Path, LocomotionDoc);
		FKismetEditorUtilities::CompileBlueprint(Fixture->Asset);
		Fixture->Asset->GetOutermost()->SetDirtyFlag(false);
	});
	AfterEach([this]()
	{
		Fixture.Reset();
	});

	It("keeps the compile status and the dirty flag after a refused write", [this]()
	{
		const EBlueprintStatus StatusBefore = Fixture->Asset->Status;
		TestEqual(TEXT("the fixture is compiled"), (int32)StatusBefore, (int32)BS_UpToDate);
		FString Doc(LocomotionDoc);
		Doc.ReplaceInline(TEXT("(rule (or (< (`self.Speed`) 1.0) (> (`self.Speed`) 600.0)))"), TEXT("(rule 1)"), ESearchCase::CaseSensitive);
		ExpectRefusedUnchanged(*this, Fixture->Path, Doc, Codes::MalformedForm, TEXT("a rule that is a number"));
		TestEqual(TEXT("the compile status is as before"), (int32)Fixture->Asset->Status, (int32)StatusBefore);
		TestFalse(TEXT("the package is not dirty"), Fixture->Asset->GetOutermost()->IsDirty());
	});

	It("keeps the dirty flag of a package that was dirty before", [this]()
	{
		Fixture->Asset->GetOutermost()->SetDirtyFlag(true);
		FString Doc(LocomotionDoc);
		Doc.ReplaceInline(TEXT("(rule (or (< (`self.Speed`) 1.0) (> (`self.Speed`) 600.0)))"), TEXT("(rule 1)"), ESearchCase::CaseSensitive);
		ExpectRefusedUnchanged(*this, Fixture->Path, Doc, Codes::MalformedForm, TEXT("a rule that is a number"));
		TestTrue(TEXT("the package is still dirty"), Fixture->Asset->GetOutermost()->IsDirty());
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
