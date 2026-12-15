// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "BlueprintDslDomain.h"

#include "AnimNotifyEventNodeSpawner.h"
#include "Animation/AnimBlueprint.h"
#include "Animation/AnimInstance.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "GameFramework/Actor.h"
#include "GraphDsl/GraphDslService.h"
#include "GraphDsl/GraphDslTestKit.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_Event.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "UObject/Package.h"

// A user-defined AnimNotify event (an event named AnimNotify_<Name> on UAnimInstance, with no function to give it a signature) reads
// in the Blueprint dialect. A write of that text keeps it, or makes a custom event of the name that the notify calls the same way.
namespace BlueprintDslAnimNotifyEventTestScope
{
	using namespace UE::GraphDsl;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	constexpr const TCHAR* EventName = TEXT("AnimNotify_TurnONEngines");

	struct FAnimBlueprintFixture : TestKit::TGraphDslAssetFixture<UAnimBlueprint>
	{
		explicit FAnimBlueprintFixture(const FString& PackageName)
			: TGraphDslAssetFixture<UAnimBlueprint>(*PackageName, TEXT("ABP_AnimNotifyEventTest"),
				[](UPackage* OuterPackage, const TCHAR* Name)
				{
					UAnimBlueprint* Blueprint = CastChecked<UAnimBlueprint>(FKismetEditorUtilities::CreateBlueprint(
						UAnimInstance::StaticClass(), OuterPackage, FName(Name), BPTYPE_Normal,
						UAnimBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass()));
					Blueprint->bIsTemplate = true;
					Blueprint->TargetSkeleton = nullptr;
					return Blueprint;
				})
		{
			Package->ClearFlags(RF_Transient);
		}
	};

	FString ErrorText(const TValueOrError<FGraphDslResult, FGraphDslError>& Result)
	{
		return Result.HasError() ? Result.GetError().FormatForModel() : FString();
	}

	// The events named EventName in the first event graph.
	TArray<UK2Node_Event*> NotifyEvents(UAnimBlueprint& Blueprint)
	{
		TArray<UK2Node_Event*> Events;
		Blueprint.UbergraphPages[0]->GetNodesOfClass(Events);
		Events.RemoveAll([](const UK2Node_Event* Event) { return Event->CustomFunctionName != EventName; });
		return Events;
	}
}

BEGIN_DEFINE_SPEC(FBlueprintDslAnimNotifyEventSpec, "GraphDsl.Blueprint.AnimNotifyEvent", BlueprintDslAnimNotifyEventTestScope::SpecFlags)
	TUniquePtr<BlueprintDslAnimNotifyEventTestScope::FAnimBlueprintFixture> Fixture;
	UK2Node_Event* Event = nullptr;
	FString Text;
	TArray<FString> Warnings;
	int32 NodesBefore = 0;
	int32 NodesAfter = 0;
	EBlueprintStatus StatusBefore = BS_Unknown;
END_DEFINE_SPEC(FBlueprintDslAnimNotifyEventSpec)

void FBlueprintDslAnimNotifyEventSpec::Define()
{
	using namespace BlueprintDslAnimNotifyEventTestScope;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(FString::Printf(TEXT("/Temp/BlueprintDslAnimNotifyTest_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
		Event = Cast<UK2Node_Event>(UAnimNotifyEventNodeSpawner::Create(FSoftObjectPath(), TEXT("TurnONEngines"))
			->Invoke(Fixture->Asset->UbergraphPages[0], IBlueprintNodeBinder::FBindingSet(), FVector2D::ZeroVector));
		TestNotNull(TEXT("the editor makes the AnimNotify event"), Event);
		NodesBefore = Fixture->Asset->UbergraphPages[0]->Nodes.Num();
		StatusBefore = Fixture->Asset->Status;
		const TValueOrError<FGraphDslResult, FGraphDslError> Read = FGraphDslService::Get().Read(BlueprintDsl::FBlueprintDslDomain::Get(), Fixture->Path, FString(), false);
		TestFalse(*FString::Printf(TEXT("the Blueprint dialect reads it (%s)"), *ErrorText(Read)), Read.HasError());
		Text = Read.HasError() ? FString() : Read.GetValue().Dsl;
		Warnings = Read.HasError() ? TArray<FString>() : Read.GetValue().Warnings;
		NodesAfter = Fixture->Asset->UbergraphPages[0]->Nodes.Num();
	});
	AfterEach([this]()
	{
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		Fixture->Asset->ClearFlags(RF_Standalone);
		Fixture->Package->SetFlags(RF_Transient);
		Fixture.Reset();
	});

	It("reads the event by its name, with no warning, and leaves the event as it was", [this]()
	{
		TestTrue(*FString::Printf(TEXT("the text names the event (got: %s)"), *Text), Text.Contains(FString::Printf(TEXT("(event `%s`"), EventName)));
		TestEqual(TEXT("no warning"), FString::Join(Warnings, TEXT("\n")), FString());
		const TArray<UK2Node_Event*> Events = NotifyEvents(*Fixture->Asset);
		TestTrue(TEXT("the event is the only one of that name"), Events.Num() == 1 && Events[0] == Event);
		TestEqual(TEXT("the read adds no node to the event graph"), NodesAfter, NodesBefore);
		TestEqual(TEXT("the read leaves the status of the Blueprint"), static_cast<int32>(Fixture->Asset->Status), static_cast<int32>(StatusBefore));
	});

	It("keeps the event when the text is written back", [this]()
	{
		const TValueOrError<FGraphDslResult, FGraphDslError> Write = FGraphDslService::Get().Write(BlueprintDsl::FBlueprintDslDomain::Get(), Fixture->Path, Text, FString());
		TestFalse(*FString::Printf(TEXT("the write succeeds (%s)"), *ErrorText(Write)), Write.HasError());
		const TArray<UK2Node_Event*> Events = NotifyEvents(*Fixture->Asset);
		TestTrue(TEXT("the same event is the only one of that name"), Events.Num() == 1 && Events[0] == Event);
	});

	It("makes a custom event of that name, which reads back as the same text, when the text is written to a Blueprint without the event", [this]()
	{
		if (!TestNotNull(TEXT("the AnimNotify event"), Event))
		{
			return;
		}
		FBlueprintEditorUtils::RemoveNode(Fixture->Asset, Event, /*bDontRecompile*/ true);
		// The session keeps the text of the last read; the node went away outside it.
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const TValueOrError<FGraphDslResult, FGraphDslError> Write = FGraphDslService::Get().Write(BlueprintDsl::FBlueprintDslDomain::Get(), Fixture->Path, Text, FString());
		TestFalse(*FString::Printf(TEXT("the write succeeds (%s)"), *ErrorText(Write)), Write.HasError());
		const TArray<UK2Node_Event*> Events = NotifyEvents(*Fixture->Asset);
		if (!TestEqual(TEXT("one event of that name"), Events.Num(), 1))
		{
			return;
		}
		TestTrue(TEXT("a custom event"), Events[0]->IsA<UK2Node_CustomEvent>());
		FKismetEditorUtilities::CompileBlueprint(Fixture->Asset);
		const UFunction* Function = Fixture->Asset->GeneratedClass->FindFunctionByName(EventName);
		TestTrue(TEXT("the compiled class has a function of that name with no parameter, which a notify calls"), Function != nullptr && Function->NumParms == 0);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const TValueOrError<FGraphDslResult, FGraphDslError> Again = FGraphDslService::Get().Read(BlueprintDsl::FBlueprintDslDomain::Get(), Fixture->Path, FString(), false);
		TestEqual(TEXT("a second read gives the same text"), Again.HasError() ? ErrorText(Again) : Again.GetValue().Dsl, Text);
	});

	It("refuses to make the event when a function has its name", [this]()
	{
		if (!TestNotNull(TEXT("the AnimNotify event"), Event))
		{
			return;
		}
		FBlueprintEditorUtils::RemoveNode(Fixture->Asset, Event, /*bDontRecompile*/ true);
		UEdGraph* Function = FBlueprintEditorUtils::CreateNewGraph(Fixture->Asset, EventName, UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
		FBlueprintEditorUtils::AddFunctionGraph<UClass>(Fixture->Asset, Function, /*bIsUserCreated*/ true, nullptr);
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		const TValueOrError<FGraphDslResult, FGraphDslError> Write = FGraphDslService::Get().Write(BlueprintDsl::FBlueprintDslDomain::Get(), Fixture->Path, Text, FString());
		TestTrue(*FString::Printf(TEXT("the write is refused, naming the event (got: %s)"), *ErrorText(Write)), Write.HasError() && ErrorText(Write).Contains(EventName));
		TestEqual(TEXT("no event of that name"), NotifyEvents(*Fixture->Asset).Num(), 0);
	});

	It("keeps a custom event of that name in a Blueprint that is not an Animation Blueprint", [this]()
	{
		const FString Path = FString::Printf(TEXT("/Temp/BlueprintDslAnimNotifyPlain_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
		TestKit::TGraphDslAssetFixture<UBlueprint> Plain(*Path, TEXT("BP_AnimNotifyEventTest"), [](UPackage* OuterPackage, const TCHAR* Name)
		{
			return FKismetEditorUtilities::CreateBlueprint(AActor::StaticClass(), OuterPackage, FName(Name), BPTYPE_Normal,
				UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
		});
		Plain.Package->ClearFlags(RF_Transient);
		const TValueOrError<FGraphDslResult, FGraphDslError> Write = FGraphDslService::Get().Write(BlueprintDsl::FBlueprintDslDomain::Get(), Plain.Path, Text, FString());
		TestFalse(*FString::Printf(TEXT("the write succeeds (%s)"), *ErrorText(Write)), Write.HasError());
		TArray<UK2Node_CustomEvent*> Events;
		FBlueprintEditorUtils::GetAllNodesOfClass(Plain.Asset, Events);
		TestTrue(TEXT("a custom event of that name"), Events.ContainsByPredicate([](const UK2Node_CustomEvent* Custom) { return Custom->CustomFunctionName == EventName; }));
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Plain.Path);
		Plain.Asset->ClearFlags(RF_Standalone);
		Plain.Package->SetFlags(RF_Transient);
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
