// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "GraphDsl/GraphDslServiceTypes.h"
#include "Misc/AutomationTest.h"
#include "UObject/StructOnScope.h"

// UE-417393: a Read of the Animation Blueprint dialect must not change what the Blueprint dialect read, so an Edit of the Blueprint
// dialect that anchors to its own earlier Read still applies. The Blueprint toolset is not exported, so the spec calls it as a script does.
namespace AnimBlueprintReadThenBlueprintEditTestScope
{
	using namespace AnimBlueprintDslTestKit;

	constexpr EAutomationTestFlags SpecFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

	// Calls a static function of the Blueprint dialect's toolset with the named arguments, and returns its return value.
	template <typename ResultType>
	ResultType CallBlueprintToolset(const TCHAR* FunctionName, TFunctionRef<void(FStructOnScope&, const UFunction&)> SetArguments)
	{
		const UClass* Toolset = FindObject<UClass>(nullptr, TEXT("/Script/BlueprintToolsets.BlueprintDslToolset"));
		UFunction* Function = Toolset != nullptr ? Toolset->FindFunctionByName(FunctionName) : nullptr;
		if (Function == nullptr)
		{
			return ResultType();
		}
		FStructOnScope Arguments(Function);
		SetArguments(Arguments, *Function);
		Toolset->GetDefaultObject()->ProcessEvent(Function, Arguments.GetStructMemory());
		const FProperty* Return = Function->GetReturnProperty();
		return Return != nullptr ? *Return->ContainerPtrToValuePtr<ResultType>(Arguments.GetStructMemory()) : ResultType();
	}

	template <typename ValueType>
	void SetArgument(FStructOnScope& Arguments, const UFunction& Function, const TCHAR* Name, const ValueType& Value)
	{
		if (const FProperty* Property = Function.FindPropertyByName(Name))
		{
			*Property->ContainerPtrToValuePtr<ValueType>(Arguments.GetStructMemory()) = Value;
		}
	}

	FGraphDslReadResult ReadBlueprint(const FString& Path)
	{
		return CallBlueprintToolset<FGraphDslReadResult>(TEXT("Read"), [&Path](FStructOnScope& Arguments, const UFunction& Function)
		{
			SetArgument(Arguments, Function, TEXT("AssetPath"), Path);
		});
	}

	FGraphDslWriteResult WriteBlueprint(const FString& Path, const FString& Dsl)
	{
		return CallBlueprintToolset<FGraphDslWriteResult>(TEXT("Write"), [&Path, &Dsl](FStructOnScope& Arguments, const UFunction& Function)
		{
			SetArgument(Arguments, Function, TEXT("AssetPath"), Path);
			SetArgument(Arguments, Function, TEXT("Dsl"), Dsl);
		});
	}

	FGraphDslWriteResult EditBlueprint(const FString& Path, const FString& OldString, const FString& NewString, const FString& Revision)
	{
		return CallBlueprintToolset<FGraphDslWriteResult>(TEXT("Edit"), [&Path, &OldString, &NewString, &Revision](FStructOnScope& Arguments, const UFunction& Function)
		{
			FGraphDslTextReplacement Replacement;
			Replacement.OldString = OldString;
			Replacement.NewString = NewString;
			SetArgument(Arguments, Function, TEXT("AssetPath"), Path);
			SetArgument(Arguments, Function, TEXT("Edits"), TArray<FGraphDslTextReplacement>{ Replacement });
			SetArgument(Arguments, Function, TEXT("Revision"), Revision);
		});
	}
}

BEGIN_DEFINE_SPEC(FAnimBlueprintReadThenBlueprintEditSpec, "GraphDsl.AnimBlueprint.ReadKeepsBlueprintRevision", AnimBlueprintReadThenBlueprintEditTestScope::SpecFlags)
	TUniquePtr<AnimBlueprintReadThenBlueprintEditTestScope::FAnimBlueprintFixture> Fixture;
END_DEFINE_SPEC(FAnimBlueprintReadThenBlueprintEditSpec)

void FAnimBlueprintReadThenBlueprintEditSpec::Define()
{
	using namespace AnimBlueprintReadThenBlueprintEditTestScope;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FAnimBlueprintFixture>(UniquePackageName(TEXT("AnimBlueprintReadThenBlueprintEditTest")));
		// A pin expression makes the Animation Blueprint read probe nodes through the Blueprint dialect.
		WriteOk(*this, Fixture->Path, BlendDoc);
		const FGraphDslWriteResult Written = WriteBlueprint(Fixture->Path, TEXT("(event `DslProbe`\n\t(`KismetSystemLibrary.PrintString` \"a\"))\n"));
		TestFalse(TEXT("the Blueprint dialect writes the event graph"), Written.Revision.IsEmpty());
	});
	AfterEach([this]()
	{
		FGraphDslService::Get().GetSessionManager().InvalidateAsset(Fixture->Path);
		Fixture->Asset->ClearFlags(RF_Standalone);
		Fixture.Reset();
	});

	It("leaves the text of the Blueprint dialect as it was", [this]()
	{
		const FGraphDslReadResult Before = ReadBlueprint(Fixture->Path);
		TestFalse(TEXT("the Animation Blueprint dialect reads"), RaisedText(*this, Fixture->Path).IsEmpty());
		TestEqualSensitive(TEXT("the Blueprint dialect text after the Animation Blueprint read"), ReadBlueprint(Fixture->Path).Dsl, Before.Dsl);
	});

	It("applies a Blueprint dialect edit after an Animation Blueprint read", [this]()
	{
		const FGraphDslReadResult Before = ReadBlueprint(Fixture->Path);
		if (!TestTrue(*FString::Printf(TEXT("the Blueprint dialect reads the event (got: %s)"), *Before.Dsl), Before.Dsl.Contains(TEXT("\"a\""))))
		{
			return;
		}
		TestFalse(TEXT("the Animation Blueprint dialect reads"), RaisedText(*this, Fixture->Path).IsEmpty());
		const FGraphDslWriteResult Edited = EditBlueprint(Fixture->Path, TEXT("\"a\""), TEXT("\"b\""), Before.Revision);
		TestFalse(TEXT("the edit anchored to the first read applies"), Edited.Revision.IsEmpty());
		TestTrue(TEXT("and the event takes the new text"), ReadBlueprint(Fixture->Path).Dsl.Contains(TEXT("\"b\"")));
	});

	It("still refuses a Blueprint dialect edit after an Animation Blueprint write that changed the asset", [this]()
	{
		const FGraphDslReadResult Before = ReadBlueprint(Fixture->Path);
		WriteOk(*this, Fixture->Path, FString(BlendDoc).Replace(TEXT("0.1)"), TEXT("0.2)")));
		const FGraphDslWriteResult Edited = EditBlueprint(Fixture->Path, TEXT("\"a\""), TEXT("\"b\""), Before.Revision);
		TestTrue(TEXT("the edit anchored to the read before the write is refused"), Edited.Revision.IsEmpty());
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
