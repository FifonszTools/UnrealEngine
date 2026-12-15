// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"
#include "AnimBlueprintReadCheckTestKit.h"

#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/AutomationTest.h"
#include "UObject/UObjectGlobals.h"

// The Blueprint dialect read makes throwaway nodes to learn the pin defaults of a node type. The spawn of such a node marks the
// Blueprint modified, and that sends a property change notice for the asset: listeners such as the thumbnail manager then load
// the preview mesh on each read. A read must send no such notice.
namespace AnimBlueprintReadModifyNoticeTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;
}

BEGIN_DEFINE_SPEC(FAnimBlueprintReadModifyNoticeSpec, "GraphDsl.AnimBlueprint.ReadSendsNoModifyNotice", AnimBlueprintReadModifyNoticeTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintReadModifyNoticeTestScope::FAnimBlueprintFixture> Fixture;
END_DEFINE_SPEC(FAnimBlueprintReadModifyNoticeSpec)

void FAnimBlueprintReadModifyNoticeSpec::Define()
{
	using namespace AnimBlueprintReadModifyNoticeTestScope;

	AfterEach([this]()
	{
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		Fixture->Asset->ClearFlags(RF_Standalone);
		Fixture.Reset();
	});

	It("sends no property change notice for the asset when the read probes a call node", [this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintReadModifyNoticeTest")));
		UAnimBlueprint& Blueprint = *Fixture->Asset;
		if (!TestFalse(TEXT("the Animation Blueprint has an event graph"), Blueprint.UbergraphPages.IsEmpty()))
		{
			return;
		}
		UEdGraph& Page = *Blueprint.UbergraphPages[0];
		UK2Node_CustomEvent* Event = SpawnNode<UK2Node_CustomEvent>(Page);
		Event->CustomFunctionName = TEXT("ReadModifyNoticeTestEvent");
		FGraphNodeCreator<UK2Node_CallFunction> Creator(Page);
		UK2Node_CallFunction* Print = Creator.CreateNode();
		Print->SetFromFunction(UKismetSystemLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, PrintString)));
		Creator.Finalize();
		UEdGraphPin* Then = Event->FindPin(UEdGraphSchema_K2::PN_Then);
		if (!TestNotNull(TEXT("the event's exec output"), Then))
		{
			return;
		}
		Then->MakeLinkTo(Print->GetExecPin());
		FKismetEditorUtilities::CompileBlueprint(&Blueprint);
		Blueprint.GetOutermost()->SetDirtyFlag(false);

		const UPackage* Package = Blueprint.GetOutermost();
		TArray<FString> Notices;
		const FDelegateHandle Handle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddLambda(
			[Package, &Notices](UObject* Object, const FPropertyChangedEvent&)
			{
				if (Object != nullptr && Object->GetOutermost() == Package)
				{
					Notices.Add(Object->GetName());
				}
			});
		const AnimBlueprintReadCheckTestKit::FReadCheck Result = AnimBlueprintReadCheckTestKit::ReadAndCheck(Blueprint);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(Handle);

		TestTrue(TEXT("the Blueprint read spells the call"), Result.BlueprintText.Contains(TEXT("PrintString")));
		TestEqual(TEXT("the read sends no property change notice for the asset"), FString::Join(Notices, TEXT(", ")), FString());
		TestEqual(TEXT("the read does not change the asset"), Result.Changes, FString());
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
