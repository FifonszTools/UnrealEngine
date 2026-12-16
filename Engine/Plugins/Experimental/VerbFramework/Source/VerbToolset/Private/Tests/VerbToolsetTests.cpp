// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Modules/ModuleManager.h"
#include "StructUtils/InstancedStruct.h"
#include "Tests/NetTestHelpers.h"
#include "Tests/VerbToolsetTestTypes.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "VerbListenerHandle.h"
#include "VerbSubsystem.h"
#include "VerbToolset.h"
#include "VerbToolsetModule.h"
#include "VerbToolsetWorld.h"
#include "VerbTraceRecorder.h"

namespace UE::VerbToolset::Tests
{
	using FFilterCallback = TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)>;
	using FMessageCallback = TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)>;

	static const TCHAR* TraceCapacityCVar = TEXT("VerbToolset.TraceCapacity");
	static const TCHAR* ExplainAtBroadcastCVar = TEXT("VerbToolset.ExplainAtBroadcast");
	static const TCHAR* RecordFromStartupCVar = TEXT("VerbToolset.RecordFromStartup");

	static TAutoConsoleVariable<int32> CVarBenchmark(
		TEXT("VerbToolset.Test.Benchmark"),
		0,
		TEXT("1 = run the VerbFramework.Toolset recorder benchmark test (off by default; it broadcasts a million verbs)."));

	/** Toolsets register under "<ModuleName>.<ClassName>". */
	static const TCHAR* RegistryToolsetName = TEXT("VerbToolset.VerbToolset");

	static const TCHAR* ToolNames[] = {
		TEXT("GetRecentVerbs"), TEXT("DescribeVerbVocabulary"), TEXT("ListVerbListeners"), TEXT("ExplainVerbDelivery"), TEXT("DryRunVerbFilter"),
		TEXT("SendTestVerb"), TEXT("ResolveVerbParticipant"), TEXT("FindStaleVerbListeners"), TEXT("GetVerbBroadcastStats"),
	};

	/** Calls and last delta seen by a test listener's callback. */
	struct FCallCounter
	{
		int32 Calls = 0;
		double LastDelta = 0.0;
	};

	static FVerbToolsetTestMessage MakeMessage(const int32 Count, const FName Tag = NAME_None)
	{
		FVerbToolsetTestMessage Message;
		Message.Count = Count;
		Message.Tag = Tag;
		return Message;
	}

	static FInstancedStruct MakeFilterArg(const int32 MinCount, const FName RequiredTag = NAME_None)
	{
		FVerbToolsetTestFilter Filter;
		Filter.MinCount = MinCount;
		Filter.RequiredTag = RequiredTag;
		return FInstancedStruct::Make(Filter);
	}

	/**
	 * Registers a shared test filter. Each call builds its own callback variable: registration moves the callback out of the
	 * variable it is given, so a variable must never be reused for a second registration.
	 */
	static UVerbListenerHandle* RegisterTestFilter(UVerbSubsystem& Subsystem, const int32 MinCount, const TSharedRef<FCallCounter>& Counter, const FName RequiredTag = NAME_None)
	{
		TSharedStruct<FVerbFilter> Filter = TSharedStruct<FVerbFilter>::Make<FVerbToolsetTestFilter>();
		Filter.Get<FVerbToolsetTestFilter>().MinCount = MinCount;
		Filter.Get<FVerbToolsetTestFilter>().RequiredTag = RequiredTag;
		FFilterCallback Callback = [Counter](TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, const double Delta)
		{
			++Counter->Calls;
			Counter->LastDelta = Delta;
		};
		return Subsystem.RegisterSharedVerbFilter(Filter, Callback);
	}

	static const FVerbListenerInfo* FindListener(const FVerbListenerListResult& Result, const UVerbListenerHandle* Handle)
	{
		const FString HandleName = GetNameSafe(Handle);
		return Result.Listeners.FindByPredicate([&HandleName](const FVerbListenerInfo& Info) { return Info.HandleName == HandleName; });
	}

	static const FVerbListenerDeliveryInfo* FindDelivery(const FVerbDeliveryExplanation& Result, const UVerbListenerHandle* Handle)
	{
		const FString HandleName = GetNameSafe(Handle);
		return Result.Listeners.FindByPredicate([&HandleName](const FVerbListenerDeliveryInfo& Info) { return Info.HandleName == HandleName; });
	}

	static const FVerbParticipantListenerRef* FindRef(const TArray<FVerbParticipantListenerRef>& Refs, const UVerbListenerHandle* Handle)
	{
		const FString HandleName = GetNameSafe(Handle);
		return Refs.FindByPredicate([&HandleName](const FVerbParticipantListenerRef& Ref) { return Ref.HandleName == HandleName; });
	}

	static const FVerbTypeInfo* FindType(const FVerbVocabularyResult& Result, const UScriptStruct* Struct)
	{
		const FString Path = Struct->GetPathName();
		return Result.Types.FindByPredicate([&Path](const FVerbTypeInfo& Info) { return Info.Path == Path; });
	}

	static const FVerbTraceEntry* FindEntry(const FVerbTraceResult& Result, const int64 SequenceId)
	{
		return Result.Entries.FindByPredicate([SequenceId](const FVerbTraceEntry& Entry) { return Entry.SequenceId == SequenceId; });
	}

	static bool HasFinding(const FVerbStaleListenerResult& Result, const EVerbStaleKind Kind, const FString& HandleName = FString())
	{
		return Result.Findings.ContainsByPredicate([Kind, &HandleName](const FVerbStaleFinding& Finding)
		{
			return Finding.Kind == Kind && (HandleName.IsEmpty() || Finding.HandleName == HandleName);
		});
	}

	static int32 NumFindingsFor(const FVerbStaleListenerResult& Result, const FString& HandleName)
	{
		int32 Num = 0;
		for (const FVerbStaleFinding& Finding : Result.Findings)
		{
			Num += Finding.HandleName == HandleName ? 1 : 0;
		}
		return Num;
	}

	static bool AnyBucketHolds(const UVerbSubsystem& Subsystem, const TSharedStruct<FVerbListenerBase>& Listener)
	{
		for (const TPair<FVerbParticipantKey, TSharedPtr<TVerbListenerArray<TSharedStruct<FVerbListenerBase>>>>& Pair : Subsystem.GetListenerCacheForTooling().ParticipantToListenersMap)
		{
			if (Pair.Value.IsValid() && Pair.Value->Contains(Listener))
			{
				return true;
			}
		}
		return false;
	}

	/** Every string value of a "name" key in a JSON text: toolset, tool and parameter names. */
	static TArray<FString> GetJsonNameValues(const FString& JsonText)
	{
		TArray<FString> Names;
		const FString Key = TEXT("\"name\"");
		int32 Search = 0;
		while (true)
		{
			const int32 KeyAt = JsonText.Find(Key, ESearchCase::CaseSensitive, ESearchDir::FromStart, Search);
			if (KeyAt == INDEX_NONE)
			{
				break;
			}
			int32 Cursor = KeyAt + Key.Len();
			while (Cursor < JsonText.Len() && (FChar::IsWhitespace(JsonText[Cursor]) || JsonText[Cursor] == TEXT(':')))
			{
				++Cursor;
			}
			if (Cursor < JsonText.Len() && JsonText[Cursor] == TEXT('"'))
			{
				const int32 End = JsonText.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, Cursor + 1);
				if (End != INDEX_NONE)
				{
					Names.Add(JsonText.Mid(Cursor + 1, End - Cursor - 1));
					Cursor = End + 1;
				}
			}
			Search = Cursor;
		}
		return Names;
	}

	/** JSON text without whitespace, so checks do not depend on the writer's formatting. */
	static FString CompactJson(const FString& JsonText)
	{
		FString Compact;
		Compact.Reserve(JsonText.Len());
		for (const TCHAR Char : JsonText)
		{
			if (!FChar::IsWhitespace(Char))
			{
				Compact.AppendChar(Char);
			}
		}
		return Compact;
	}

	static UClass* FindRegistryClass()
	{
		return FindObject<UClass>(nullptr, TEXT("/Script/ToolsetRegistry.ToolsetRegistry"));
	}

	/** Calls a static UFUNCTION of /Script/ToolsetRegistry.ToolsetRegistry through reflection: the module does not link the plugin. */
	static bool CallRegistryGetToolsetJsonSchema(UClass* ToolsetClass, FString& OutSchema)
	{
		UClass* RegistryClass = FindRegistryClass();
		UFunction* Function = RegistryClass ? RegistryClass->FindFunctionByName(TEXT("GetToolsetJsonSchema")) : nullptr;
		if (!Function)
		{
			return false;
		}

		uint8* Params = static_cast<uint8*>(FMemory_Alloca_Aligned(Function->ParmsSize, Function->GetMinAlignment()));
		Function->InitializeStruct(Params);
		bool bCalled = false;
		if (FClassProperty* ClassParam = CastField<FClassProperty>(Function->FindPropertyByName(TEXT("InToolsetClass"))))
		{
			ClassParam->SetObjectPropertyValue_InContainer(Params, ToolsetClass);
			RegistryClass->GetDefaultObject()->ProcessEvent(Function, Params);
			if (const FStrProperty* ReturnProperty = CastField<FStrProperty>(Function->GetReturnProperty()))
			{
				OutSchema = *ReturnProperty->ContainerPtrToValuePtr<FString>(Params);
				bCalled = true;
			}
		}
		Function->DestroyStruct(Params);
		return bCalled;
	}

	/** What UToolsetRegistry::ExecuteTool returned, read from its UAsyncFunctionResultString by reflection. */
	struct FRegistryCall
	{
		bool bCalled = false;
		bool bComplete = false;
		FString Value;
		FString Error;
	};

	/** UToolsetRegistry::ExecuteTool(ToolsetName, ToolName, JsonInput) through reflection: the same JSON path an MCP client uses. */
	static FRegistryCall CallRegistryExecuteTool(const FString& ToolName, const FString& JsonInput)
	{
		FRegistryCall Call;
		UClass* RegistryClass = FindRegistryClass();
		UFunction* Function = RegistryClass ? RegistryClass->FindFunctionByName(TEXT("ExecuteTool")) : nullptr;
		if (!Function)
		{
			return Call;
		}

		uint8* Params = static_cast<uint8*>(FMemory_Alloca_Aligned(Function->ParmsSize, Function->GetMinAlignment()));
		Function->InitializeStruct(Params);
		auto SetString = [Function, Params](const TCHAR* Name, const FString& Value)
		{
			if (FStrProperty* Property = CastField<FStrProperty>(Function->FindPropertyByName(Name)))
			{
				Property->SetPropertyValue_InContainer(Params, Value);
				return true;
			}
			return false;
		};

		if (SetString(TEXT("ToolsetName"), RegistryToolsetName) && SetString(TEXT("ToolName"), ToolName) && SetString(TEXT("JsonInput"), JsonInput))
		{
			RegistryClass->GetDefaultObject()->ProcessEvent(Function, Params);
			const FObjectPropertyBase* ReturnProperty = CastField<FObjectPropertyBase>(Function->GetReturnProperty());
			if (UObject* Result = ReturnProperty ? ReturnProperty->GetObjectPropertyValue_InContainer(Params) : nullptr)
			{
				Call.bCalled = true;
				const UClass* ResultClass = Result->GetClass();
				if (const FBoolProperty* Complete = CastField<FBoolProperty>(ResultClass->FindPropertyByName(TEXT("bIsComplete"))))
				{
					Call.bComplete = Complete->GetPropertyValue_InContainer(Result);
				}
				if (const FStrProperty* Value = CastField<FStrProperty>(ResultClass->FindPropertyByName(TEXT("Value"))))
				{
					Call.Value = Value->GetPropertyValue_InContainer(Result);
				}
				if (const FStrProperty* Error = CastField<FStrProperty>(ResultClass->FindPropertyByName(TEXT("Error"))))
				{
					Call.Error = Error->GetPropertyValue_InContainer(Result);
				}
			}
		}
		Function->DestroyStruct(Params);
		return Call;
	}
}

BEGIN_DEFINE_SPEC(FVerbToolsetSpec, "VerbFramework.Toolset", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

TSharedPtr<UE::Net::FTestWorlds> TestWorlds;
UWorld* ServerWorld = nullptr;
UWorld* ClientWorld = nullptr;

void CreateWorlds();
void DestroyWorlds();
AActor* SpawnActor(UWorld* World) const;
UVerbSubsystem* GetServerSubsystem() const;

END_DEFINE_SPEC(FVerbToolsetSpec)

void FVerbToolsetSpec::CreateWorlds()
{
	// Setup noise some host projects log when test worlds start; which lines fire depends on the project, not on these tests.
	AddExpectedErrorPlain(TEXT("ClientSetViewTarget"), EAutomationExpectedErrorFlags::Contains, -1);
	AddExpectedErrorPlain(TEXT("GameplayCueNotify"), EAutomationExpectedErrorFlags::Contains, -1);

	// Engine-only fixture, as in VerbFramework.Native: an Iris server PIE world and one connected client PIE world.
	TestWorlds = MakeShared<UE::Net::FTestWorlds>(EReplicationSystem::Iris);
	TestWorlds->CreateAndConnectClient();
	ServerWorld = TestWorlds->Server.GetTestContext().World;
	ClientWorld = TestWorlds->Clients.IsEmpty() ? nullptr : TestWorlds->Clients[0].GetTestContext().World;
	TestWorlds->TickAll(1);
}

void FVerbToolsetSpec::DestroyWorlds()
{
	TestWorlds = nullptr;
	ServerWorld = nullptr;
	ClientWorld = nullptr;
}

AActor* FVerbToolsetSpec::SpawnActor(UWorld* World) const
{
	return World ? World->SpawnActor<AActor>(AActor::StaticClass()) : nullptr;
}

UVerbSubsystem* FVerbToolsetSpec::GetServerSubsystem() const
{
	return ServerWorld ? ServerWorld->GetSubsystem<UVerbSubsystem>() : nullptr;
}

void FVerbToolsetSpec::Define()
{
	using namespace UE::VerbToolset;
	using namespace UE::VerbToolset::Tests;

	// Tests that create no world. They also run in editors whose game instance cannot host net test worlds.
	Describe("NoWorlds", [this]()
	{
		// Vocabulary positive control.
		It("Vocabulary: describes the test message, the test filter and the base message", [this]()
		{
			FScopedToolErrorCapture Errors;
			const FVerbVocabularyResult Result = UVerbToolset::DescribeVerbVocabulary(TEXT("VerbToolsetTest"), true, 100, /*bIncludeTestTypes*/ true);
			UTEST_FALSE("No tool error", Errors.HasErrors());

			const FVerbTypeInfo* MessageInfo = FindType(Result, FVerbToolsetTestMessage::StaticStruct());
			UTEST_NOT_NULL("Test message listed", MessageInfo);
			UTEST_EQUAL("Message kind", MessageInfo->Kind, FString(TEXT("Message")));
			UTEST_EQUAL("Message parent", MessageInfo->Parent, FVerbMessageBase::StaticStruct()->GetPathName());
			for (const TCHAR* FieldName : { TEXT("Count"), TEXT("Tag"), TEXT("Target") })
			{
				const FVerbFieldInfo* Field = MessageInfo->Fields.FindByPredicate([FieldName](const FVerbFieldInfo& Info) { return Info.Name == FieldName; });
				UTEST_NOT_NULL(FString::Printf(TEXT("Field %s"), FieldName), Field);
				UTEST_FALSE(FString::Printf(TEXT("Field %s is declared here"), FieldName), Field->bInherited);
			}

			const FVerbTypeInfo* ChildInfo = FindType(Result, FVerbToolsetTestChildMessage::StaticStruct());
			UTEST_NOT_NULL("Child message listed", ChildInfo);
			const FVerbFieldInfo* InheritedCount = ChildInfo->Fields.FindByPredicate([](const FVerbFieldInfo& Info) { return Info.Name == TEXT("Count"); });
			UTEST_TRUE("Child inherits Count", InheritedCount && InheritedCount->bInherited);

			const FVerbTypeInfo* FilterInfo = FindType(Result, FVerbToolsetTestFilter::StaticStruct());
			UTEST_NOT_NULL("Test filter listed", FilterInfo);
			UTEST_EQUAL("Filter kind", FilterInfo->Kind, FString(TEXT("Filter")));
			UTEST_TRUE("Filter has MinCount", FilterInfo->Fields.ContainsByPredicate([](const FVerbFieldInfo& Info) { return Info.Name == TEXT("MinCount"); }));

			const FVerbVocabularyResult Base = UVerbToolset::DescribeVerbVocabulary(TEXT("/Script/Verb."), false, 1000);
			UTEST_NOT_NULL("FVerbMessageBase listed", FindType(Base, FVerbMessageBase::StaticStruct()));
			UTEST_NOT_NULL("FVerbFilter listed", FindType(Base, FVerbFilter::StaticStruct()));
			UTEST_TRUE("No fields when not asked", Base.Types.Num() > 0 && Base.Types[0].Fields.IsEmpty());

			const FVerbVocabularyResult One = UVerbToolset::DescribeVerbVocabulary(TEXT("VerbToolsetTest"), false, 1, /*bIncludeTestTypes*/ true);
			UTEST_EQUAL("MaxTypes applies", One.Types.Num(), 1);
			UTEST_TRUE("MaxTypes truncates", One.bTruncated && One.TotalMatched > 1);

			// By default the test-only structs are left out: this module's (declared under Tests/) and those of modules named *Tests.
			const FVerbVocabularyResult Default = UVerbToolset::DescribeVerbVocabulary(TEXT("VerbToolsetTest"), true, 100);
			UTEST_EQUAL("Default: no test struct listed", Default.TotalMatched, 0);
			UTEST_TRUE("Default: test structs counted as excluded", Default.NumTestTypesExcluded >= 4);
			UTEST_EQUAL("Opt-in: nothing excluded", Result.NumTestTypesExcluded, 0);
			const FVerbVocabularyResult DefaultBase = UVerbToolset::DescribeVerbVocabulary(TEXT("/Script/Verb."), false, 1000);
			UTEST_NOT_NULL("Default: FVerbMessageBase still listed", FindType(DefaultBase, FVerbMessageBase::StaticStruct()));
			if (const UScriptStruct* TestModuleFilter = FindObject<UScriptStruct>(nullptr, TEXT("/Script/VerbTests.TestVerbFilter")))
			{
				const FVerbVocabularyResult TestsModule = UVerbToolset::DescribeVerbVocabulary(TEXT("/Script/VerbTests."), false, 1000);
				UTEST_NULL("Default: a struct of a *Tests module is left out", FindType(TestsModule, TestModuleFilter));
				const FVerbVocabularyResult TestsModuleIn = UVerbToolset::DescribeVerbVocabulary(TEXT("/Script/VerbTests."), false, 1000, true);
				UTEST_NOT_NULL("Opt-in: a struct of a *Tests module is listed", FindType(TestsModuleIn, TestModuleFilter));
			}
			else
			{
				AddWarning(TEXT("SKIPPED: /Script/VerbTests.TestVerbFilter is not loaded, so the *Tests-module rule was not exercised (not a pass)."));
			}

			const FVerbVocabularyResult None = UVerbToolset::DescribeVerbVocabulary(TEXT("NoSuchVerbTypeXyz"), true, 100);
			UTEST_EQUAL("Nothing matched", None.TotalMatched, 0);
			UTEST_FALSE("Not an error", Errors.HasErrors());
			return true;
		});

		// No-world path.
		It("NoWorld: world tools return empty results and a note without a play world", [this]()
		{
			FString Note;
			{
				FScopedToolErrorCapture ResolveErrors;
				if (ResolvePlayWorld(nullptr, Note) != nullptr)
				{
					AddWarning(TEXT("SKIPPED: a PIE or Game world exists in this process, so the no-world path was not exercised (not a pass)."));
					return true;
				}
			}

			FScopedToolErrorCapture Errors;
			const FVerbTraceResult Trace = UVerbToolset::GetRecentVerbs(nullptr, TEXT(""), 50);
			UTEST_EQUAL("Trace empty", Trace.Entries.Num(), 0);
			UTEST_EQUAL("Trace note", Trace.Note, FString(NoPlayWorldNote));
			UTEST_TRUE("Trace has no world", Trace.WorldInfo.WorldName.IsEmpty() && Trace.WorldInfo.WorldPath.IsEmpty());
			UTEST_EQUAL("Trace has no PIE instance", Trace.WorldInfo.PIEInstanceId, static_cast<int32>(INDEX_NONE));

			const FVerbListenerListResult Listeners = UVerbToolset::ListVerbListeners(nullptr, TEXT(""), 100, 16);
			UTEST_EQUAL("Listeners empty", Listeners.Listeners.Num(), 0);
			UTEST_EQUAL("Listeners note", Listeners.Note, FString(NoPlayWorldNote));

			const FVerbStaleListenerResult Stale = UVerbToolset::FindStaleVerbListeners(nullptr, 200, false);
			UTEST_EQUAL("Stale empty", Stale.Findings.Num(), 0);
			UTEST_EQUAL("Stale note", Stale.Note, FString(NoPlayWorldNote));
			UTEST_FALSE("Stale still lists what it cannot decide", Stale.CannotDecide.IsEmpty());

			const FVerbBroadcastStatsResult Stats = UVerbToolset::GetVerbBroadcastStats(nullptr, 50, 20);
			UTEST_EQUAL("Stats empty", Stats.Types.Num(), 0);
			UTEST_EQUAL("Stats note", Stats.Note, FString(NoPlayWorldNote));

			UTEST_FALSE("No tool error", Errors.HasErrors());
			return true;
		});

		// Registration with the real registry.
		It("Registration: registers with the toolset registry when one is loaded", [this]()
		{
			const FVerbToolsetModule* Module = FVerbToolsetModule::GetIfLoaded();
			UTEST_NOT_NULL("VerbToolset module loaded", Module);

			if (!FModuleManager::Get().IsModuleLoaded(TEXT("ToolsetRegistry")))
			{
				UTEST_FALSE("Not registered without a registry", Module->IsToolsetRegistered());
				AddWarning(TEXT("SKIPPED: ToolsetRegistry is not loaded in this process, so registration was not exercised (not a pass)."));
				return true;
			}

			AddInfo(TEXT("ToolsetRegistry is loaded: checking the real registration."));
			UTEST_TRUE("Registered", Module->IsToolsetRegistered());

			FString SchemaText;
			UTEST_TRUE("Registry schema call", CallRegistryGetToolsetJsonSchema(UVerbToolset::StaticClass(), SchemaText));
			const TArray<FString> SchemaNames = GetJsonNameValues(SchemaText);
			AddInfo(FString::Printf(TEXT("Registry schema names: %s"), *FString::Join(SchemaNames, TEXT(", "))));

			for (const TCHAR* Expected : ToolNames)
			{
				UTEST_TRUE(FString::Printf(TEXT("Tool %s in the registry schema"), Expected),
					SchemaNames.ContainsByPredicate([Expected](const FString& Name) { return Name == Expected || Name.EndsWith(FString(TEXT(".")) + Expected) || Name.EndsWith(FString(TEXT("_")) + Expected); }));
			}
			return true;
		});

		// DryRunVerbFilter, positive control and the counterfactual.
		It("DryRun: evaluates a filter against a message and names the deciding field", [this]()
		{
			FScopedToolErrorCapture Errors;
			const FVerbFilterDryRunResult Pass = UVerbToolset::DryRunVerbFilter(MakeFilterArg(3), FInstancedStruct::Make(MakeMessage(7, TEXT("Probe"))), true);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_TRUE("Reaches native filters", Pass.bReachesNativeFilters);
			UTEST_TRUE("Passed", Pass.bPassed);
			UTEST_EQUAL("Delta is Count", Pass.Delta, 7.0);
			UTEST_EQUAL("Filter type", Pass.FilterType, FVerbToolsetTestFilter::StaticStruct()->GetPathName());
			UTEST_EQUAL("Message type", Pass.MessageType, FVerbToolsetTestMessage::StaticStruct()->GetPathName());
			UTEST_EQUAL("Resolved type", Pass.ResolvedMessageType, FVerbToolsetTestMessage::StaticStruct()->GetPathName());

			const FVerbFilterDryRunResult Fail = UVerbToolset::DryRunVerbFilter(MakeFilterArg(10), FInstancedStruct::Make(MakeMessage(7, TEXT("Probe"))), true);
			UTEST_FALSE("No tool error (fail case)", Errors.HasErrors());
			UTEST_TRUE("Reaches native filters (fail case)", Fail.bReachesNativeFilters);
			UTEST_FALSE("Rejected", Fail.bPassed);
			UTEST_EQUAL("No delta when rejected", Fail.Delta, 0.0);
			const FVerbFieldInfluence* MinCount = Fail.DecisiveFields.FindByPredicate([](const FVerbFieldInfluence& Influence)
			{
				return Influence.Owner == TEXT("Filter") && Influence.Field == TEXT("MinCount");
			});
			UTEST_NOT_NULL("Filter.MinCount listed", MinCount);
			UTEST_TRUE("Resetting MinCount flips the verdict", MinCount->bFlipsVerdict);
			UTEST_EQUAL("MinCount value", MinCount->ValueText, FString(TEXT("10")));
			UTEST_EQUAL("MinCount default", MinCount->DefaultText, FString(TEXT("0")));
			const FVerbFieldInfluence* Count = Fail.DecisiveFields.FindByPredicate([](const FVerbFieldInfluence& Influence)
			{
				return Influence.Owner == TEXT("Message") && Influence.Field == TEXT("Count");
			});
			UTEST_NOT_NULL("Message.Count listed", Count);
			UTEST_FALSE("Resetting Count does not flip the verdict", Count->bFlipsVerdict);

			// A required tag the message lacks: the tag decides, MinCount does not.
			const FVerbFilterDryRunResult WrongTag = UVerbToolset::DryRunVerbFilter(MakeFilterArg(3, TEXT("Other")), FInstancedStruct::Make(MakeMessage(7, TEXT("Probe"))), true);
			UTEST_FALSE("Wrong tag rejected", WrongTag.bPassed);
			const FVerbFieldInfluence* RequiredTag = WrongTag.DecisiveFields.FindByPredicate([](const FVerbFieldInfluence& Influence)
			{
				return Influence.Owner == TEXT("Filter") && Influence.Field == TEXT("RequiredTag");
			});
			UTEST_TRUE("RequiredTag flips the verdict", RequiredTag && RequiredTag->bFlipsVerdict);

			const FVerbFilterDryRunResult NoExplain = UVerbToolset::DryRunVerbFilter(MakeFilterArg(10), FInstancedStruct::Make(MakeMessage(7)), false);
			UTEST_TRUE("No counterfactual when not asked", NoExplain.DecisiveFields.IsEmpty());
			UTEST_FALSE("No tool error at the end", Errors.HasErrors());
			return true;
		});

		// DryRunVerbFilter, a verdict that cannot be told apart from FVerbFilter's default.
		It("DryRun: flags a verdict that cannot be told apart from FVerbFilter's default", [this]()
		{
			FScopedToolErrorCapture Errors;

			// FVerbFilter itself keeps the default: it passes any message with delta 1.0, so it is flagged.
			const FVerbFilterDryRunResult Base = UVerbToolset::DryRunVerbFilter(FInstancedStruct::Make(FVerbFilter()), FInstancedStruct::Make(MakeMessage(7)), true);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_TRUE("Base filter passes", Base.bPassed);
			UTEST_EQUAL("Base filter delta", Base.Delta, 1.0);
			UTEST_TRUE("Base filter is flagged", Base.bMatchesBaseFilterDefault);
			UTEST_TRUE("The note says so", Base.Note.Contains(TEXT("bMatchesBaseFilterDefault")));

			// A filter with its own Evaluate that also returns delta 1.0 here is not flagged: it rejects the empty probe message.
			const FVerbFilterDryRunResult Own = UVerbToolset::DryRunVerbFilter(MakeFilterArg(1), FInstancedStruct::Make(MakeMessage(1)), true);
			UTEST_TRUE("Own filter passes", Own.bPassed);
			UTEST_EQUAL("Own filter delta is 1.0 too", Own.Delta, 1.0);
			UTEST_FALSE("Own filter is not flagged", Own.bMatchesBaseFilterDefault);
			UTEST_FALSE("No default note", Own.Note.Contains(TEXT("bMatchesBaseFilterDefault")));

			// A rejection is never flagged.
			const FVerbFilterDryRunResult Rejected = UVerbToolset::DryRunVerbFilter(MakeFilterArg(10), FInstancedStruct::Make(MakeMessage(1)), false);
			UTEST_FALSE("Rejected", Rejected.bPassed);
			UTEST_FALSE("Rejection not flagged", Rejected.bMatchesBaseFilterDefault);
			UTEST_FALSE("No tool error at the end", Errors.HasErrors());
			return true;
		});

		// DryRunVerbFilter, rejected inputs.
		It("DryRun: rejects a wrong or empty struct and reports a message that never reaches native filters", [this]()
		{
			{
				FScopedToolErrorCapture Errors;
				const FVerbFilterDryRunResult Result = UVerbToolset::DryRunVerbFilter(FInstancedStruct::Make(MakeMessage(7)), FInstancedStruct::Make(MakeMessage(7)), true);
				UTEST_TRUE("Message in the filter slot is an error", Errors.Contains(TEXT("which is not a VerbFilter")));
				UTEST_FALSE("Nothing evaluated", Result.bPassed || Result.bReachesNativeFilters);
			}
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::DryRunVerbFilter(MakeFilterArg(3), MakeFilterArg(3), true);
				UTEST_TRUE("Filter in the message slot is an error", Errors.Contains(TEXT("which is not a VerbMessageBase")));
			}
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::DryRunVerbFilter(FInstancedStruct(), FInstancedStruct::Make(MakeMessage(7)), true);
				UTEST_TRUE("Empty filter is an error", Errors.Contains(TEXT("Filter is empty")));
			}
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::DryRunVerbFilter(MakeFilterArg(3), FInstancedStruct(), true);
				UTEST_TRUE("Empty message is an error", Errors.Contains(TEXT("Message is empty")));
			}
			{
				// A message with a resolver (as a bridge module's message can be) is refused before it is resolved, as SendTestVerb refuses it.
				FScopedToolErrorCapture Errors;
				FVerbToolsetTestResolverMessage Resolver;
				Resolver.Count = 7;
				const FVerbFilterDryRunResult Result = UVerbToolset::DryRunVerbFilter(MakeFilterArg(3), FInstancedStruct::Make(Resolver), true);
				UTEST_TRUE("Resolver message is refused", Errors.Contains(TEXT("resolves into another message")));
				UTEST_TRUE("Refusal names the way out", Errors.Contains(TEXT("resolved message type")));
				UTEST_FALSE("Resolver: not evaluated", Result.bPassed || Result.bReachesNativeFilters);
				UTEST_TRUE("Resolver: no type reported", Result.MessageType.IsEmpty());
			}
			{
				FScopedToolErrorCapture Errors;
				FVerbToolsetTestNoNativeMessage NoNative;
				NoNative.Count = 7;
				const FVerbFilterDryRunResult Result = UVerbToolset::DryRunVerbFilter(MakeFilterArg(3), FInstancedStruct::Make(NoNative), true);
				UTEST_FALSE("No-native message is not an error", Errors.HasErrors());
				UTEST_FALSE("Never reaches native filters", Result.bReachesNativeFilters);
				UTEST_FALSE("Not evaluated", Result.bPassed);
				UTEST_TRUE("Says why", Result.Note.Contains(TEXT("never reaches native filters")));
			}
			return true;
		});

		// Wire shape: tools called through the registry with JSON, as an MCP client calls them.
		It("Registry: executes tools from JSON with instanced-struct arguments and serializes the results", [this]()
		{
			if (!FModuleManager::Get().IsModuleLoaded(TEXT("ToolsetRegistry")) || !FindRegistryClass())
			{
				AddWarning(TEXT("SKIPPED: ToolsetRegistry is not loaded in this process, so the JSON execute path was not exercised (not a pass)."));
				return true;
			}

			// The registry is loaded: everything below is asserted, starting with the registration the calls depend on.
			const FVerbToolsetModule* Module = FVerbToolsetModule::GetIfLoaded();
			UTEST_TRUE("The toolset is registered with the loaded registry", Module && Module->IsToolsetRegistered());

			// The tool error below goes through RaiseScriptError, which logs it.
			AddExpectedErrorPlain(TEXT("which is not a VerbFilter"), EAutomationExpectedErrorFlags::Contains, -1);

			const FString MessagePath = FVerbToolsetTestMessage::StaticStruct()->GetPathName();
			const FString FilterPath = FVerbToolsetTestFilter::StaticStruct()->GetPathName();

			// DescribeVerbVocabulary: plain arguments, nested array result.
			{
				const FRegistryCall Call = CallRegistryExecuteTool(TEXT("DescribeVerbVocabulary"),
					TEXT("{\"nameFilter\": \"VerbToolsetTest\", \"bIncludeFields\": true, \"maxTypes\": 100, \"bIncludeTestTypes\": true}"));
				UTEST_TRUE("Vocabulary: registry returned a result", Call.bCalled);
				UTEST_TRUE("Vocabulary: completed synchronously", Call.bComplete);
				UTEST_EQUAL("Vocabulary: no error", Call.Error, FString());
				AddInfo(FString::Printf(TEXT("DescribeVerbVocabulary JSON (first 400 chars): %s"), *Call.Value.Left(400)));
				const FString Value = CompactJson(Call.Value);
				UTEST_TRUE("Vocabulary: lists the test message path", Value.Contains(FString::Printf(TEXT("\"%s\""), *MessagePath)));
				UTEST_TRUE("Vocabulary: lists the test filter path", Value.Contains(FString::Printf(TEXT("\"%s\""), *FilterPath)));
				UTEST_TRUE("Vocabulary: lists the MinCount field", Value.Contains(TEXT("\"MinCount\"")));
			}
			// DescribeVerbVocabulary with the default: the test-only structs are left out and counted.
			{
				const FRegistryCall Call = CallRegistryExecuteTool(TEXT("DescribeVerbVocabulary"), TEXT("{\"nameFilter\": \"VerbToolsetTest\"}"));
				UTEST_TRUE("Vocabulary default: completed", Call.bCalled && Call.bComplete);
				UTEST_EQUAL("Vocabulary default: no error", Call.Error, FString());
				const FString Value = CompactJson(Call.Value);
				UTEST_FALSE("Vocabulary default: no test message", Value.Contains(FString::Printf(TEXT("\"%s\""), *MessagePath)));
				UTEST_TRUE("Vocabulary default: nothing matched", Value.Contains(TEXT("\"totalMatched\":0")));
				UTEST_FALSE("Vocabulary default: exclusions counted", Value.Contains(TEXT("\"numTestTypesExcluded\":0")) || !Value.Contains(TEXT("\"numTestTypesExcluded\":")));
			}

			// DryRunVerbFilter, passing: both FInstancedStruct parameters as {"_structType": path, fields...}.
			{
				const FString Json = FString::Printf(TEXT("{\"filter\": {\"_structType\": \"%s\", \"minCount\": 3}, \"message\": {\"_structType\": \"%s\", \"count\": 7, \"tag\": \"Probe\"}, \"bExplainFields\": true}"),
					*FilterPath, *MessagePath);
				const FRegistryCall Call = CallRegistryExecuteTool(TEXT("DryRunVerbFilter"), Json);
				UTEST_TRUE("DryRun pass: registry returned a result", Call.bCalled);
				UTEST_TRUE("DryRun pass: completed synchronously", Call.bComplete);
				UTEST_EQUAL("DryRun pass: no error", Call.Error, FString());
				AddInfo(FString::Printf(TEXT("DryRunVerbFilter JSON (pass): %s"), *Call.Value.Left(600)));
				const FString Value = CompactJson(Call.Value);
				UTEST_TRUE("DryRun pass: reaches native filters", Value.Contains(TEXT("\"bReachesNativeFilters\":true")));
				UTEST_TRUE("DryRun pass: passed", Value.Contains(TEXT("\"bPassed\":true")));
				UTEST_TRUE("DryRun pass: delta 7 (count imported from JSON)", Value.Contains(TEXT("\"delta\":7")));
				UTEST_TRUE("DryRun pass: not the base default", Value.Contains(TEXT("\"bMatchesBaseFilterDefault\":false")));
				UTEST_TRUE("DryRun pass: resolved message type", Value.Contains(FString::Printf(TEXT("\"resolvedMessageType\":\"%s\""), *MessagePath)));
			}

			// DryRunVerbFilter, rejected: minCount 10 imported, and the counterfactual names it.
			{
				const FString Json = FString::Printf(TEXT("{\"filter\": {\"_structType\": \"%s\", \"minCount\": 10}, \"message\": {\"_structType\": \"%s\", \"count\": 7}}"),
					*FilterPath, *MessagePath);
				const FRegistryCall Call = CallRegistryExecuteTool(TEXT("DryRunVerbFilter"), Json);
				UTEST_TRUE("DryRun fail: completed", Call.bCalled && Call.bComplete);
				UTEST_EQUAL("DryRun fail: no error", Call.Error, FString());
				const FString Value = CompactJson(Call.Value);
				UTEST_TRUE("DryRun fail: rejected", Value.Contains(TEXT("\"bPassed\":false")));
				UTEST_TRUE("DryRun fail: MinCount decides", Value.Contains(TEXT("\"field\":\"MinCount\",\"valueText\":\"10\"")));
				UTEST_TRUE("DryRun fail: a field flips the verdict", Value.Contains(TEXT("\"bFlipsVerdict\":true")));
			}

			// A tool error raised inside the tool comes back as the call's error.
			{
				const FString Json = FString::Printf(TEXT("{\"filter\": {\"_structType\": \"%s\", \"count\": 7}, \"message\": {\"_structType\": \"%s\", \"count\": 7}}"),
					*MessagePath, *MessagePath);
				const FRegistryCall Call = CallRegistryExecuteTool(TEXT("DryRunVerbFilter"), Json);
				UTEST_TRUE("DryRun error: completed", Call.bCalled && Call.bComplete);
				AddInfo(FString::Printf(TEXT("DryRunVerbFilter error through the registry: %s"), *Call.Error.Left(400)));
				UTEST_TRUE("DryRun error: the tool's message is the call's error", Call.Error.Contains(TEXT("which is not a VerbFilter")));
			}
			return true;
		});
	});

	// Tests that create net test worlds (UE::Net::FTestWorlds). These cannot run in an editor whose game instance cannot host them.
	Describe("WithWorlds", [this]()
	{
		BeforeEach([this]()
		{
			// Recording starts at the first tool call; start it before the worlds exist, as an earlier tool call would have.
			FVerbTraceRecorder::StartForToolUse();
			CreateWorlds();
		});

		AfterEach([this]()
		{
			DestroyWorlds();
		});

		It("Fixture: server and client are PIE worlds and the recorder runs", [this]()
		{
			UTEST_NOT_NULL("Server world", ServerWorld);
			UTEST_NOT_NULL("Client world", ClientWorld);
			UTEST_TRUE("Server world is PIE", ServerWorld->WorldType == EWorldType::PIE);
			UTEST_TRUE("Client world is PIE", ClientWorld->WorldType == EWorldType::PIE);
			UTEST_TRUE("Client net mode", ClientWorld->GetNetMode() == NM_Client);
			UTEST_TRUE("Server is not a client", ServerWorld->GetNetMode() != NM_Client);
			UTEST_TRUE("Server world has begun play", ServerWorld->HasBegunPlay());
			UTEST_NOT_NULL("Recorder", FVerbTraceRecorder::Get());
			UTEST_NOT_NULL("Server verb subsystem", GetServerSubsystem());
			return true;
		});

		// Trace positive control: the broadcast notification fires for an author no listener follows.
		It("Trace: records a broadcast from an author with no listener", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Author = SpawnActor(ServerWorld);
			UTEST_NOT_NULL("Author", Author);
			UTEST_NULL("No bucket for the author", Subsystem->GetListenerCacheForTooling().ParticipantToListenersMap.Find(FVerbParticipantKey(Author)));

			const int64 ExpectedSequenceId = FVerbTraceRecorder::Get()->PeekNextSequenceId();
			FVerbToolsetTestMessage Message = MakeMessage(7, TEXT("Probe"));
			Message.Target = Author;
			Subsystem->BroadcastVerbMessage(Author, Message);

			FScopedToolErrorCapture Errors;
			const FVerbTraceResult Result = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 50);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_EQUAL("World name", Result.WorldInfo.WorldName, ServerWorld->GetName());
			UTEST_EQUAL("World type", Result.WorldInfo.WorldType, FString(TEXT("PIE")));
			UTEST_EQUAL("World path", Result.WorldInfo.WorldPath, ServerWorld->GetPathName());
			UTEST_EQUAL("PIE instance id", Result.WorldInfo.PIEInstanceId, ServerWorld->GetOutermost()->GetPIEInstanceID());
			UTEST_NOT_EQUAL("Server and client paths differ", Result.WorldInfo.WorldPath, ClientWorld->GetPathName());
			UTEST_TRUE("At least one entry", Result.Entries.Num() >= 1);

			const FVerbTraceEntry& Newest = Result.Entries[0];
			UTEST_EQUAL("Sequence id", Newest.SequenceId, ExpectedSequenceId);
			UTEST_EQUAL("Message type", Newest.MessageType, FVerbToolsetTestMessage::StaticStruct()->GetPathName());
			UTEST_EQUAL("Resolved type", Newest.ResolvedMessageType, FVerbToolsetTestMessage::StaticStruct()->GetPathName());
			UTEST_EQUAL("Author name", Newest.AuthorName, Author->GetName());
			UTEST_EQUAL("Author class", Newest.AuthorClass, AActor::StaticClass()->GetName());
			UTEST_EQUAL("Nothing in the bucket", Newest.NumInBucketAtBroadcast, 0);
			UTEST_EQUAL("Delivered to nobody (dispatch notification ran)", Newest.NumDelivered, 0);
			UTEST_TRUE("Native dispatch", Newest.bNativeDispatch);
			const FVerbToolsetTestMessage* Copy = Newest.Message.GetPtr<FVerbToolsetTestMessage>();
			UTEST_NOT_NULL("Message copy", Copy);
			UTEST_EQUAL("Count", Copy->Count, 7);
			UTEST_TRUE("Tag", Copy->Tag == FName(TEXT("Probe")));
			UTEST_TRUE("Target", Copy->Target.Get() == Author);
			UTEST_EQUAL("Message text", Newest.MessageText, Message.ToString());

			// The filter selects by message type; a filter that matches nothing returns nothing.
			const FVerbTraceResult Filtered = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT("VerbToolsetTestMessage"), 50);
			UTEST_TRUE("Filter keeps the entry", Filtered.Entries.Num() >= 1 && Filtered.Entries[0].SequenceId == ExpectedSequenceId);
			const FVerbTraceResult NoMatch = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT("NoSuchVerbMessageXyz"), 50);
			UTEST_EQUAL("Filter that matches nothing", NoMatch.Entries.Num(), 0);

			// Explaining it says plainly that no listener is registered for the author.
			const FVerbDeliveryExplanation Explained = UVerbToolset::ExplainVerbDelivery(ExpectedSequenceId, 64);
			UTEST_FALSE("Explain: no tool error", Errors.HasErrors());
			UTEST_EQUAL("Explain: no listener entries", Explained.Listeners.Num(), 0);
			UTEST_TRUE("Explain: no listener for the author key", Explained.bNoListenerForAuthorKey);
			UTEST_TRUE("Explain: a note says so", Explained.Notes.ContainsByPredicate([](const FString& Note) { return Note.Contains(TEXT("No listener is registered for this author")); }));
			UTEST_EQUAL("Explain: world path", Explained.WorldInfo.WorldPath, ServerWorld->GetPathName());
			return true;
		});

		// Trace bounds and the capacity cvar.
		It("Trace: bounds the ring and stops recording at capacity 0", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Author = SpawnActor(ServerWorld);
			UTEST_NOT_NULL("Author", Author);

			{
				UE::Net::FScopedCVarOverrideInt Capacity(TraceCapacityCVar, 4);
				UTEST_EQUAL("Capacity applied", FVerbTraceRecorder::GetTraceCapacity(), 4);

				const FVerbTraceResult Before = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 256);
				for (int32 Count = 1; Count <= 6; ++Count)
				{
					Subsystem->BroadcastVerbMessage(Author, MakeMessage(Count));
				}

				const FVerbTraceResult Result = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 256);
				UTEST_EQUAL("Ring holds 4", Result.Entries.Num(), 4);
				UTEST_EQUAL("Recorded 6 more", Result.TotalRecorded - Before.TotalRecorded, 6);
				UTEST_TRUE("Truncated", Result.bTruncated);
				for (int32 Index = 0; Index < 4; ++Index)
				{
					const FVerbToolsetTestMessage* Copy = Result.Entries[Index].Message.GetPtr<FVerbToolsetTestMessage>();
					UTEST_NOT_NULL("Copy", Copy);
					UTEST_EQUAL("Newest first", Copy->Count, 6 - Index);
					if (Index > 0)
					{
						UTEST_TRUE("Ids decrease", Result.Entries[Index].SequenceId < Result.Entries[Index - 1].SequenceId);
					}
				}

				const FVerbTraceResult Two = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 2);
				UTEST_EQUAL("MaxEntries applies", Two.Entries.Num(), 2);
				UTEST_TRUE("MaxEntries truncates", Two.bTruncated);

				{
					const int64 StatsBefore = UVerbToolset::GetVerbBroadcastStats(ServerWorld, 50, 20).TotalBroadcasts;
					UTEST_TRUE("Stats counted while recording", StatsBefore >= 6);
					UE::Net::FScopedCVarOverrideInt Off(TraceCapacityCVar, 0);
					const int64 NextId = FVerbTraceRecorder::Get()->PeekNextSequenceId();
					Subsystem->BroadcastVerbMessage(Author, MakeMessage(99));
					const FVerbTraceResult OffResult = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 256);
					const FVerbBroadcastStatsResult OffStats = UVerbToolset::GetVerbBroadcastStats(ServerWorld, 50, 20);
					UTEST_EQUAL("Capacity 0: statistics not counted either", OffStats.TotalBroadcasts, StatsBefore);
					UTEST_TRUE("Capacity 0: stats note says why", OffStats.Note.Contains(TEXT("TraceCapacity is 0")));
					UTEST_EQUAL("Capacity 0: no broadcast left pending", FVerbTraceRecorder::Get()->GetBroadcastDepth(), 0);
					UTEST_EQUAL("No id consumed", FVerbTraceRecorder::Get()->PeekNextSequenceId(), NextId);
					UTEST_EQUAL("Nothing held", OffResult.Entries.Num(), 0);
					UTEST_EQUAL("Nothing recorded", OffResult.TotalRecorded, Result.TotalRecorded);
					UTEST_TRUE("Note says recording is off", OffResult.Note.Contains(TEXT("off")));
				}
			}
			return true;
		});

		// Trace cleanup: world teardown drops the world's buffer.
		It("Trace: drops a world's entries when the world is cleaned up", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Author = SpawnActor(ServerWorld);
			FVerbToolsetTestMessage Message = MakeMessage(3);
			Message.Target = Author;
			Subsystem->BroadcastVerbMessage(Author, Message);

			const FVerbTraceRecorder* Recorder = FVerbTraceRecorder::Get();
			UTEST_NOT_NULL("Trace exists before teardown", Recorder->FindWorldTrace(ServerWorld));
			const FObjectKey ServerKey(ServerWorld);

			DestroyWorlds();

			UTEST_FALSE("Trace gone after teardown", Recorder->HasWorldTrace(ServerKey));
			return true;
		});

		// A broadcast made after its world's cleanup (from a post-cleanup hook) must not re-create the dropped trace, whose
		// message copies would then keep the world's objects alive for the rest of the session.
		It("Trace: a broadcast after its world's cleanup records nothing", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Author = SpawnActor(ServerWorld);
			UTEST_NOT_NULL("Author", Author);
			const FVerbTraceRecorder* Recorder = FVerbTraceRecorder::Get();

			// Positive control: the same broadcast before cleanup is recorded.
			Subsystem->BroadcastVerbMessage(Author, MakeMessage(1));
			UTEST_NOT_NULL("Recorded before cleanup", Recorder->FindWorldTrace(ServerWorld));

			const FObjectKey ServerKey(ServerWorld);
			const UWorld* CleanedWorld = ServerWorld;
			const TWeakObjectPtr<UVerbSubsystem> WeakSubsystem(Subsystem);
			const TWeakObjectPtr<AActor> WeakAuthor(Author);
			int32 NumLateBroadcasts = 0;
			int32 NumLateObserved = 0;
			const FDelegateHandle ObserverHandle = UE::Verb::Debug::OnVerbMessageBroadcast().AddLambda(
				[&NumLateObserved](const UVerbSubsystem&, TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)
				{
					++NumLateObserved;
				});
			const FDelegateHandle CleanupHandle = FWorldDelegates::OnPostWorldCleanup.AddLambda(
				[CleanedWorld, WeakSubsystem, WeakAuthor, &NumLateBroadcasts](UWorld* World, bool, bool)
				{
					UVerbSubsystem* LateSubsystem = WeakSubsystem.Get(/*bEvenIfGarbage*/ true);
					AActor* LateAuthor = WeakAuthor.Get(/*bEvenIfGarbage*/ true);
					if (World == CleanedWorld && LateSubsystem && LateAuthor && NumLateBroadcasts == 0)
					{
						LateSubsystem->BroadcastVerbMessage(LateAuthor, MakeMessage(2));
						++NumLateBroadcasts;
					}
				});
			const int64 NextIdBefore = Recorder->PeekNextSequenceId();

			DestroyWorlds();
			FWorldDelegates::OnPostWorldCleanup.Remove(CleanupHandle);
			UE::Verb::Debug::OnVerbMessageBroadcast().Remove(ObserverHandle);

			UTEST_EQUAL("The late broadcast was made", NumLateBroadcasts, 1);
			UTEST_TRUE("The recorder's delegate fired for it", NumLateObserved >= 1);
			UTEST_FALSE("No trace re-created for the cleaned-up world", Recorder->HasWorldTrace(ServerKey));
			UTEST_EQUAL("No sequence id consumed", Recorder->PeekNextSequenceId(), NextIdBefore);
			return true;
		});

		// Listeners positive control.
		It("Listeners: lists a filter listener and a type listener with their participants", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* FilterParticipant = SpawnActor(ServerWorld);
			AActor* TypeParticipant = SpawnActor(ServerWorld);

			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			UVerbListenerHandle* FilterHandle = RegisterTestFilter(*Subsystem, 3, Counter);
			UTEST_NOT_NULL("Filter handle", FilterHandle);
			FilterHandle->AddParticipant(FilterParticipant);

			const FMessageCallback TypeCallback = [](TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&) {};
			UVerbListenerHandle* TypeHandle = Subsystem->RegisterVerbMessage(FVerbToolsetTestMessage::StaticStruct(), TypeCallback);
			UTEST_NOT_NULL("Type handle", TypeHandle);
			TypeHandle->AddParticipant(TypeParticipant);

			FScopedToolErrorCapture Errors;
			const FVerbListenerListResult Result = UVerbToolset::ListVerbListeners(ServerWorld, TEXT(""), 100, 16);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_EQUAL("World", Result.WorldInfo.WorldName, ServerWorld->GetName());

			const FVerbListenerInfo* FilterInfo = FindListener(Result, FilterHandle);
			UTEST_NOT_NULL("Filter listener listed", FilterInfo);
			UTEST_EQUAL("Filter kind", FilterInfo->ListenerKind, FString(TEXT("NativeVerbFilterListener_Shared")));
			UTEST_EQUAL("Filter type", FilterInfo->FilterType, FVerbToolsetTestFilter::StaticStruct()->GetPathName());
			const FVerbToolsetTestFilter* FilterCopy = FilterInfo->FilterValue.GetPtr<FVerbToolsetTestFilter>();
			UTEST_NOT_NULL("Filter value", FilterCopy);
			UTEST_EQUAL("MinCount", FilterCopy->MinCount, 3);
			UTEST_TRUE("Filter listener has no message type", FilterInfo->MessageType.IsEmpty());
			UTEST_EQUAL("Filter participants", FilterInfo->NumParticipants, 1);
			UTEST_TRUE("Filter participant path", FilterInfo->Participants.Contains(FilterParticipant->GetPathName()));

			const FVerbListenerInfo* TypeInfo = FindListener(Result, TypeHandle);
			UTEST_NOT_NULL("Type listener listed", TypeInfo);
			UTEST_EQUAL("Type kind", TypeInfo->ListenerKind, FString(TEXT("NativeVerbMessageTypeListener")));
			UTEST_EQUAL("Message type", TypeInfo->MessageType, FVerbToolsetTestMessage::StaticStruct()->GetPathName());
			UTEST_TRUE("Type listener has no filter", TypeInfo->FilterType.IsEmpty() && !TypeInfo->FilterValue.IsValid());
			UTEST_TRUE("Type participant path", TypeInfo->Participants.Contains(TypeParticipant->GetPathName()));

			// The filter argument selects by type.
			const FVerbListenerListResult OnlyFilter = UVerbToolset::ListVerbListeners(ServerWorld, TEXT("VerbToolsetTestFilter"), 100, 16);
			UTEST_NOT_NULL("Filter match", FindListener(OnlyFilter, FilterHandle));
			UTEST_NULL("Type listener filtered out", FindListener(OnlyFilter, TypeHandle));

			Subsystem->UnregisterVerbFilter(FilterHandle);
			Subsystem->UnregisterVerbFilter(TypeHandle);
			const FVerbListenerListResult After = UVerbToolset::ListVerbListeners(ServerWorld, TEXT(""), 100, 16);
			UTEST_NULL("Filter listener gone", FindListener(After, FilterHandle));
			UTEST_NULL("Type listener gone", FindListener(After, TypeHandle));
			return true;
		});

		// A weak filter on caller-owned memory whose handle is gone: the dispatch skips the listener without touching the
		// filter memory (which the owner may have freed), and the read tools must not touch it either.
		It("Listeners: a listener whose handle is gone is reported by kind and state only, without reading its filter", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);

			// Static, so the memory stays allocated after the test: the test itself must never read freed memory.
			static FVerbToolsetTestFilter OwnedFilter;
			OwnedFilter.MinCount = 3;
			const TConstStructView<FVerbFilter> WeakView(OwnedFilter);
			const FString WeakKind(TEXT("NativeVerbFilterListener_Weak"));

			FScopedToolErrorCapture Errors;
			{
				FFilterCallback Callback = [](TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double) {};
				UVerbListenerHandle* WeakHandle = Subsystem->RegisterWeakVerbFilter(WeakView, Callback);
				UTEST_NOT_NULL("Weak handle", WeakHandle);
				WeakHandle->AddParticipant(SpawnActor(ServerWorld));

				// Positive control: while the handle lives, the filter is read.
				const FVerbListenerListResult Alive = UVerbToolset::ListVerbListeners(ServerWorld, TEXT(""), 500, 16);
				const FVerbListenerInfo* AliveInfo = FindListener(Alive, WeakHandle);
				UTEST_NOT_NULL("Alive: listed", AliveInfo);
				UTEST_EQUAL("Alive: kind", AliveInfo->ListenerKind, WeakKind);
				const FVerbToolsetTestFilter* AliveCopy = AliveInfo->FilterValue.GetPtr<FVerbToolsetTestFilter>();
				UTEST_TRUE("Alive: filter value copied", AliveCopy && AliveCopy->MinCount == 3);
			}

			// Nobody holds the handle: GC kills it and the listener stays in the cache until the validation ticker runs.
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			// Poison the owner's memory: a tool that still copied the filter would return this value.
			constexpr int32 Poison = 424242;
			OwnedFilter.MinCount = Poison;

			const FVerbListenerListResult Dead = UVerbToolset::ListVerbListeners(ServerWorld, TEXT(""), 500, 16);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			const FVerbListenerInfo* DeadInfo = Dead.Listeners.FindByPredicate([&WeakKind](const FVerbListenerInfo& Info)
			{
				return Info.ListenerKind == WeakKind && Info.Description.Contains(TEXT("handle is gone"));
			});
			UTEST_NOT_NULL("Dead: listed by kind with its handle state", DeadInfo);
			UTEST_FALSE("Dead: filter value not copied", DeadInfo->FilterValue.IsValid());
			UTEST_TRUE("Dead: filter type not read", DeadInfo->FilterType.IsEmpty());
			UTEST_EQUAL("Dead: participants not listed", DeadInfo->NumParticipants, 0);
			for (const FVerbListenerInfo& Info : Dead.Listeners)
			{
				const FVerbToolsetTestFilter* Copy = Info.FilterValue.GetPtr<FVerbToolsetTestFilter>();
				UTEST_FALSE(FString::Printf(TEXT("No listing carries the poisoned value (%s)"), *Info.HandleName), Copy && Copy->MinCount == Poison);
			}

			const FVerbStaleListenerResult Stale = UVerbToolset::FindStaleVerbListeners(ServerWorld, 1000, false);
			UTEST_FALSE("Stale: no tool error", Errors.HasErrors());
			UTEST_TRUE("Stale: HandleDead for the weak listener, by kind", Stale.Findings.ContainsByPredicate([&WeakKind](const FVerbStaleFinding& Finding)
			{
				return Finding.Kind == EVerbStaleKind::HandleDead && Finding.ListenerKind == WeakKind;
			}));
			return true;
		});

		// Sequence ids and the delivered count.
		It("Trace: ids increase and the delivered count comes from the dispatch", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Heard = SpawnActor(ServerWorld);
			AActor* Unheard = SpawnActor(ServerWorld);

			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 3, Counter));
			UTEST_TRUE("Handle", Handle.IsValid());
			Handle->AddParticipant(Heard);

			const int64 FirstId = FVerbTraceRecorder::Get()->PeekNextSequenceId();
			Subsystem->BroadcastVerbMessage(Heard, MakeMessage(7));
			const int64 SecondId = FVerbTraceRecorder::Get()->PeekNextSequenceId();
			Subsystem->BroadcastVerbMessage(Unheard, MakeMessage(7));
			UTEST_TRUE("Ids increase", SecondId > FirstId);
			UTEST_EQUAL("Callback ran once", Counter->Calls, 1);

			const FVerbTraceResult Result = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 50);
			const FVerbTraceEntry* First = FindEntry(Result, FirstId);
			const FVerbTraceEntry* Second = FindEntry(Result, SecondId);
			UTEST_NOT_NULL("First recorded", First);
			UTEST_NOT_NULL("Second recorded", Second);
			UTEST_EQUAL("Listener in the bucket", First->NumInBucketAtBroadcast, 1);
			UTEST_EQUAL("Matching listener: delivered 1", First->NumDelivered, 1);
			UTEST_EQUAL("No listener: delivered 0", Second->NumDelivered, 0);
			UTEST_EQUAL("No listener: empty bucket", Second->NumInBucketAtBroadcast, 0);
			return true;
		});

		// ExplainVerbDelivery, positive control.
		It("Explain: a passing filter listener is Delivered and the counts agree", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Author = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 3, Counter));
			Handle->AddParticipant(Author);

			const int64 Id = FVerbTraceRecorder::Get()->PeekNextSequenceId();
			Subsystem->BroadcastVerbMessage(Author, MakeMessage(7));

			FScopedToolErrorCapture Errors;
			const FVerbDeliveryExplanation Result = UVerbToolset::ExplainVerbDelivery(Id, 64);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_EQUAL("Id", Result.SequenceId, Id);
			UTEST_EQUAL("World", Result.WorldInfo.WorldName, ServerWorld->GetName());
			UTEST_EQUAL("Author", Result.AuthorName, Author->GetName());
			UTEST_TRUE("Author alive", Result.bAuthorAlive);
			UTEST_EQUAL("Source", Result.Source, FString(TEXT("Reconstructed")));
			UTEST_EQUAL("Recorded delivered", Result.RecordedNumDelivered, 1);
			UTEST_EQUAL("Predicted delivered", Result.PredictedNumDelivered, 1);

			const FVerbListenerDeliveryInfo* Info = FindDelivery(Result, Handle.Get());
			UTEST_NOT_NULL("Listener explained", Info);
			UTEST_TRUE("Delivered", Info->Verdict == EVerbDeliveryVerdict::Delivered);
			UTEST_TRUE("Filter passed", Info->FilterPass == EVerbCheck::Pass);
			UTEST_TRUE("Author is a participant", Info->AuthorIsParticipant == EVerbCheck::Pass);
			UTEST_TRUE("Present at broadcast and now", Info->Presence == EVerbListenerPresence::AtBroadcastAndNow);
			UTEST_EQUAL("Delta", Info->FilterDelta, 7.0);
			UTEST_EQUAL("Filter type", Info->FilterType, FVerbToolsetTestFilter::StaticStruct()->GetPathName());
			UTEST_FALSE("A listener exists for the author key", Result.bNoListenerForAuthorKey);
			UTEST_FALSE("No no-listener note", Result.Notes.ContainsByPredicate([](const FString& Note) { return Note.Contains(TEXT("No listener is registered")); }));
			return true;
		});

		// ExplainVerbDelivery, the three rejections.
		It("Explain: reports FilterRejected, TypeMismatch and AuthorNotParticipant", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			FScopedToolErrorCapture Errors;

			// Filter rejects Count=1.
			{
				AActor* Author = SpawnActor(ServerWorld);
				const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
				const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 3, Counter));
				Handle->AddParticipant(Author);
				const int64 Id = FVerbTraceRecorder::Get()->PeekNextSequenceId();
				Subsystem->BroadcastVerbMessage(Author, MakeMessage(1));
				UTEST_EQUAL("Filter: callback did not run", Counter->Calls, 0);

				const FVerbDeliveryExplanation Result = UVerbToolset::ExplainVerbDelivery(Id, 64);
				const FVerbListenerDeliveryInfo* Info = FindDelivery(Result, Handle.Get());
				UTEST_NOT_NULL("Filter: listener explained", Info);
				UTEST_TRUE("Filter: FilterRejected", Info->Verdict == EVerbDeliveryVerdict::FilterRejected);
				UTEST_TRUE("Filter: filter failed", Info->FilterPass == EVerbCheck::Fail);
				UTEST_EQUAL("Filter: recorded 0", Result.RecordedNumDelivered, 0);
				UTEST_EQUAL("Filter: predicted 0", Result.PredictedNumDelivered, 0);
			}

			// A type listener on the child message hears nothing from a parent message.
			{
				AActor* Author = SpawnActor(ServerWorld);
				int32 TypeCalls = 0;
				const FMessageCallback TypeCallback = [&TypeCalls](TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&) { ++TypeCalls; };
				const TStrongObjectPtr<UVerbListenerHandle> Handle(Subsystem->RegisterVerbMessage(FVerbToolsetTestChildMessage::StaticStruct(), TypeCallback));
				UTEST_TRUE("Type: handle", Handle.IsValid());
				Handle->AddParticipant(Author);
				const int64 Id = FVerbTraceRecorder::Get()->PeekNextSequenceId();
				Subsystem->BroadcastVerbMessage(Author, MakeMessage(7));
				UTEST_EQUAL("Type: callback did not run", TypeCalls, 0);

				const FVerbDeliveryExplanation Result = UVerbToolset::ExplainVerbDelivery(Id, 64);
				const FVerbListenerDeliveryInfo* Info = FindDelivery(Result, Handle.Get());
				UTEST_NOT_NULL("Type: listener explained", Info);
				UTEST_TRUE("Type: TypeMismatch", Info->Verdict == EVerbDeliveryVerdict::TypeMismatch);
				UTEST_TRUE("Type: type check failed", Info->TypeMatch == EVerbCheck::Fail);
				UTEST_EQUAL("Type: listened type", Info->MessageType, FVerbToolsetTestChildMessage::StaticStruct()->GetPathName());
				Subsystem->UnregisterVerbFilter(Handle.Get());
			}

			// Author redirected to Mid, whose key is Target: the listener on Target shares the bucket but not the exact author.
			{
				AActor* Target = SpawnActor(ServerWorld);
				UVerbToolsetTestRedirector* Mid = NewObject<UVerbToolsetTestRedirector>(ServerWorld);
				Mid->Target = Target;
				UVerbToolsetTestRedirector* Sibling = NewObject<UVerbToolsetTestRedirector>(ServerWorld);
				Sibling->Target = Mid;

				const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
				const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 0, Counter));
				Handle->AddParticipant(Target);
				const int64 Id = FVerbTraceRecorder::Get()->PeekNextSequenceId();
				Subsystem->BroadcastVerbMessage(Sibling, MakeMessage(7));
				UTEST_EQUAL("Author: callback did not run", Counter->Calls, 0);

				const FVerbDeliveryExplanation Result = UVerbToolset::ExplainVerbDelivery(Id, 64);
				UTEST_EQUAL("Author: broadcast author is the single redirect", Result.AuthorName, Mid->GetName());
				UTEST_EQUAL("Author: bucket is the target", Result.ParticipantKeyObject, Target->GetPathName());
				const FVerbListenerDeliveryInfo* Info = FindDelivery(Result, Handle.Get());
				UTEST_NOT_NULL("Author: listener explained", Info);
				UTEST_TRUE("Author: AuthorNotParticipant", Info->Verdict == EVerbDeliveryVerdict::AuthorNotParticipant);
				UTEST_TRUE("Author: participant check failed", Info->AuthorIsParticipant == EVerbCheck::Fail);
				UTEST_EQUAL("Author: recorded 0", Result.RecordedNumDelivered, 0);
			}
			UTEST_FALSE("No tool error", Errors.HasErrors());
			return true;
		});

		// ExplainVerbDelivery, sources and errors.
		It("Explain: errors on an unknown id, stops evaluating after a GC, and snapshots at broadcast", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);

			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::ExplainVerbDelivery(MAX_int64 - 1, 64);
				UTEST_TRUE("Unknown id is an error", Errors.Contains(TEXT("is not recorded")));
			}

			AActor* Author = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 3, Counter));
			Handle->AddParticipant(Author);

			// Reconstructed: after a GC the filter is not re-run.
			const int64 ReconstructedId = FVerbTraceRecorder::Get()->PeekNextSequenceId();
			Subsystem->BroadcastVerbMessage(Author, MakeMessage(7));

			// Snapshot: verdicts recorded inside the broadcast.
			int64 SnapshotId = 0;
			{
				UE::Net::FScopedCVarOverrideInt Explain(ExplainAtBroadcastCVar, 1);
				SnapshotId = FVerbTraceRecorder::Get()->PeekNextSequenceId();
				Subsystem->BroadcastVerbMessage(Author, MakeMessage(8));
			}
			UTEST_EQUAL("Both delivered", Counter->Calls, 2);

			{
				FScopedToolErrorCapture Errors;
				const FVerbDeliveryExplanation BeforeGC = UVerbToolset::ExplainVerbDelivery(ReconstructedId, 64);
				UTEST_FALSE("Before GC: no error", Errors.HasErrors());
				UTEST_FALSE("Before GC: no GC since capture", BeforeGC.bGarbageCollectedSinceCapture);
				const FVerbListenerDeliveryInfo* Info = FindDelivery(BeforeGC, Handle.Get());
				UTEST_TRUE("Before GC: filter evaluated", Info && Info->FilterPass == EVerbCheck::Pass);
			}

			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			FScopedToolErrorCapture Errors;
			const FVerbDeliveryExplanation Reconstructed = UVerbToolset::ExplainVerbDelivery(ReconstructedId, 64);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_EQUAL("Reconstructed source", Reconstructed.Source, FString(TEXT("Reconstructed")));
			UTEST_TRUE("GC noticed", Reconstructed.bGarbageCollectedSinceCapture);
			const FVerbListenerDeliveryInfo* ReconstructedInfo = FindDelivery(Reconstructed, Handle.Get());
			UTEST_NOT_NULL("Reconstructed: listener explained", ReconstructedInfo);
			UTEST_TRUE("Reconstructed: filter NotEvaluated", ReconstructedInfo->FilterPass == EVerbCheck::NotEvaluated);
			UTEST_TRUE("Reconstructed: verdict NotReproducible", ReconstructedInfo->Verdict == EVerbDeliveryVerdict::NotReproducible);
			UTEST_TRUE("Reconstructed: author still checked", ReconstructedInfo->AuthorIsParticipant == EVerbCheck::Pass);

			const FVerbDeliveryExplanation Snapshot = UVerbToolset::ExplainVerbDelivery(SnapshotId, 64);
			UTEST_EQUAL("Snapshot source", Snapshot.Source, FString(TEXT("Snapshot")));
			UTEST_TRUE("Snapshot: GC noticed", Snapshot.bGarbageCollectedSinceCapture);
			const FVerbListenerDeliveryInfo* SnapshotInfo = FindDelivery(Snapshot, Handle.Get());
			UTEST_NOT_NULL("Snapshot: listener explained", SnapshotInfo);
			UTEST_TRUE("Snapshot: filter still evaluated", SnapshotInfo->FilterPass == EVerbCheck::Pass);
			UTEST_TRUE("Snapshot: Delivered", SnapshotInfo->Verdict == EVerbDeliveryVerdict::Delivered);
			UTEST_EQUAL("Snapshot: delta", SnapshotInfo->FilterDelta, 8.0);
			UTEST_EQUAL("Snapshot: predicted 1", Snapshot.PredictedNumDelivered, 1);
			return true;
		});

		// SendTestVerb, positive control.
		It("SendTestVerb: broadcasts on the server and reports the delivery and the trace id", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Author = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 3, Counter));
			Handle->AddParticipant(Author);

			FScopedToolErrorCapture Errors;
			const FVerbSendResult Result = UVerbToolset::SendTestVerb(FInstancedStruct::Make(MakeMessage(7)), Author, ServerWorld);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_EQUAL("Callback ran once", Counter->Calls, 1);
			UTEST_EQUAL("Delta", Counter->LastDelta, 7.0);
			UTEST_EQUAL("Delivered 1", Result.NumDelivered, 1);
			UTEST_EQUAL("One listener in the bucket", Result.NumListenersInBucket, 1);
			UTEST_EQUAL("Resolved author", Result.ResolvedAuthor, Author->GetPathName());
			UTEST_EQUAL("World", Result.WorldInfo.WorldName, ServerWorld->GetName());

			const FVerbTraceResult Trace = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 1);
			UTEST_EQUAL("One newest entry", Trace.Entries.Num(), 1);
			UTEST_EQUAL("Sequence id is the newest trace id", Result.SequenceId, Trace.Entries[0].SequenceId);
			UTEST_EQUAL("Trace saw the delivery", Trace.Entries[0].NumDelivered, 1);

			// World omitted: the author's world is used.
			const FVerbSendResult Implicit = UVerbToolset::SendTestVerb(FInstancedStruct::Make(MakeMessage(5)), Author, nullptr);
			UTEST_FALSE("Implicit world: no tool error", Errors.HasErrors());
			UTEST_EQUAL("Implicit world: delivered", Implicit.NumDelivered, 1);
			UTEST_EQUAL("Implicit world: callback ran again", Counter->Calls, 2);
			return true;
		});

		// SendTestVerb, guard rails: nothing is broadcast when a call is refused.
		It("SendTestVerb: refuses editor and client worlds, foreign authors and resolver messages", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* ServerAuthor = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 0, Counter));
			Handle->AddParticipant(ServerAuthor);
			const FInstancedStruct Message = FInstancedStruct::Make(MakeMessage(7));

			const int64 NextIdBefore = FVerbTraceRecorder::Get()->PeekNextSequenceId();
			auto ExpectRefused = [this, &Counter, NextIdBefore](const TCHAR* What, const FScopedToolErrorCapture& Errors, const TCHAR* ExpectedText)
			{
				TestTrue(FString::Printf(TEXT("%s: refused with \"%s\""), What, ExpectedText), Errors.Contains(ExpectedText));
				TestEqual(FString::Printf(TEXT("%s: no broadcast recorded"), What), FVerbTraceRecorder::Get()->PeekNextSequenceId(), NextIdBefore);
				TestEqual(FString::Printf(TEXT("%s: no callback"), What), Counter->Calls, 0);
			};

			// An editor world created for the test.
			{
				UWorld* EditorWorld = UWorld::CreateWorld(EWorldType::Editor, false, TEXT("VerbToolsetEditorProbe"));
				UTEST_NOT_NULL("Editor world", EditorWorld);
				UVerbToolsetTestParticipant* EditorAuthor = NewObject<UVerbToolsetTestParticipant>(EditorWorld);
				{
					FScopedToolErrorCapture Errors;
					UVerbToolset::SendTestVerb(Message, EditorAuthor, EditorWorld);
					ExpectRefused(TEXT("Editor world"), Errors, TEXT("only broadcasts in PIE or Game worlds"));
				}
				{
					FScopedToolErrorCapture Errors;
					UVerbToolset::SendTestVerb(Message, EditorAuthor, nullptr);
					ExpectRefused(TEXT("Editor world (implicit)"), Errors, TEXT("only broadcasts in PIE or Game worlds"));
				}
				EditorWorld->DestroyWorld(false);
			}

			// The client world.
			{
				AActor* ClientAuthor = SpawnActor(ClientWorld);
				UTEST_NOT_NULL("Client author", ClientAuthor);
				FScopedToolErrorCapture Errors;
				UVerbToolset::SendTestVerb(Message, ClientAuthor, ClientWorld);
				ExpectRefused(TEXT("Client world"), Errors, TEXT("is a client world"));
				UTEST_TRUE("Names the server world by path", Errors.Contains(ServerWorld->GetPathName()));
				UTEST_TRUE("Names the client world by path", Errors.Contains(ClientWorld->GetPathName()));
				UTEST_TRUE("Says how to pass the world", Errors.Contains(TEXT("refPath")));
				UTEST_TRUE("Names the net mode", Errors.Contains(TEXT("Client")));
			}

			// An author from the other world.
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::SendTestVerb(Message, ServerAuthor, ClientWorld);
				ExpectRefused(TEXT("Foreign author"), Errors, TEXT("is not in world"));
			}

			// A message that resolves into another message.
			{
				FVerbToolsetTestResolverMessage Resolver;
				Resolver.Count = 7;
				FScopedToolErrorCapture Errors;
				UVerbToolset::SendTestVerb(FInstancedStruct::Make(Resolver), ServerAuthor, ServerWorld);
				ExpectRefused(TEXT("Resolver message"), Errors, TEXT("resolves into another message"));
			}

			// The base message, an empty message, a filter, a null author.
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::SendTestVerb(FInstancedStruct::Make(FVerbMessageBase()), ServerAuthor, ServerWorld);
				ExpectRefused(TEXT("Base message"), Errors, TEXT("pass a concrete child struct"));
			}
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::SendTestVerb(FInstancedStruct(), ServerAuthor, ServerWorld);
				ExpectRefused(TEXT("Empty message"), Errors, TEXT("Message is empty"));
			}
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::SendTestVerb(MakeFilterArg(1), ServerAuthor, ServerWorld);
				ExpectRefused(TEXT("Filter as message"), Errors, TEXT("which is not a VerbMessageBase"));
			}
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::SendTestVerb(Message, nullptr, ServerWorld);
				ExpectRefused(TEXT("Null author"), Errors, TEXT("Author is required"));
			}

			// Positive control in the same test: the same message and author are accepted on the server.
			{
				FScopedToolErrorCapture Errors;
				const FVerbSendResult Accepted = UVerbToolset::SendTestVerb(Message, ServerAuthor, ServerWorld);
				UTEST_FALSE("Server: accepted", Errors.HasErrors());
				UTEST_EQUAL("Server: delivered", Accepted.NumDelivered, 1);
				UTEST_EQUAL("Server: recorded with the next id", Accepted.SequenceId, NextIdBefore);
			}
			return true;
		});

		// ResolveVerbParticipant.
		It("Resolve: shows the redirect, the key rule and exact versus bucket-only listeners", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Target = SpawnActor(ServerWorld);
			UVerbToolsetTestRedirector* Redirector = NewObject<UVerbToolsetTestRedirector>(ServerWorld);
			Redirector->Target = Target;

			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 0, Counter));
			Handle->AddParticipant(Redirector);

			FScopedToolErrorCapture Errors;
			const FVerbParticipantResolution Result = UVerbToolset::ResolveVerbParticipant(Redirector, 100);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_TRUE("Implements IVerbParticipant", Result.bImplementsVerbParticipant);
			UTEST_EQUAL("Redirect target", Result.RedirectTarget, Target->GetPathName());
			UTEST_EQUAL("As author", Result.AsAuthor, Target->GetPathName());
			UTEST_EQUAL("As participant", Result.AsParticipant, Target->GetPathName());
			UTEST_EQUAL("Key", Result.ParticipantKey, Target->GetPathName());
			UTEST_EQUAL("Key rule for a plain actor", Result.KeyRule, FString(TEXT("Self")));
			UTEST_EQUAL("World", Result.WorldInfo.WorldName, ServerWorld->GetName());
			const FVerbParticipantListenerRef* Exact = FindRef(Result.ExactListeners, Handle.Get());
			UTEST_NOT_NULL("Listener hears the redirector exactly", Exact);
			UTEST_EQUAL("Held participant", Exact->HeldParticipant, Target->GetPathName());
			UTEST_NULL("Not bucket-only", FindRef(Result.BucketOnlyListeners, Handle.Get()));

			// Double redirect: Outer -> Mid -> Target. A broadcast from Outer carries Mid, whose bucket is Target's.
			UVerbToolsetTestRedirector* Outer = NewObject<UVerbToolsetTestRedirector>(ServerWorld);
			UVerbToolsetTestRedirector* Mid = NewObject<UVerbToolsetTestRedirector>(ServerWorld);
			Mid->Target = Target;
			Outer->Target = Mid;
			const FVerbParticipantResolution Double = UVerbToolset::ResolveVerbParticipant(Outer, 100);
			UTEST_EQUAL("Double: as author", Double.AsAuthor, Mid->GetPathName());
			UTEST_EQUAL("Double: key", Double.ParticipantKey, Target->GetPathName());
			UTEST_EQUAL("Double: key rule", Double.KeyRule, FString(TEXT("Redirect")));
			UTEST_NULL("Double: not exact", FindRef(Double.ExactListeners, Handle.Get()));
			const FVerbParticipantListenerRef* BucketOnly = FindRef(Double.BucketOnlyListeners, Handle.Get());
			UTEST_NOT_NULL("Double: bucket-only", BucketOnly);
			UTEST_EQUAL("Double: held participant", BucketOnly->HeldParticipant, Target->GetPathName());

			// A plain object with no player and no listener.
			UVerbToolsetTestParticipant* Plain = NewObject<UVerbToolsetTestParticipant>(ServerWorld);
			const FVerbParticipantResolution PlainResult = UVerbToolset::ResolveVerbParticipant(Plain, 100);
			UTEST_FALSE("Plain: no interface", PlainResult.bImplementsVerbParticipant);
			UTEST_EQUAL("Plain: key rule", PlainResult.KeyRule, FString(TEXT("Self")));
			UTEST_EQUAL("Plain: key is itself", PlainResult.ParticipantKey, Plain->GetPathName());
			UTEST_TRUE("Plain: no listeners", PlainResult.ExactListeners.IsEmpty() && PlainResult.BucketOnlyListeners.IsEmpty());

			{
				FScopedToolErrorCapture NullErrors;
				UVerbToolset::ResolveVerbParticipant(nullptr, 100);
				UTEST_TRUE("Null object is an error", NullErrors.Contains(TEXT("Object is required")));
			}
			return true;
		});

		// FindStaleVerbListeners.
		It("Stale: healthy listener has no finding; destroyed participant, dead handle and no participant are found", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			FScopedToolErrorCapture Errors;

			// Positive control: a healthy listener.
			AActor* Healthy = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> HealthyCounter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> HealthyHandle(RegisterTestFilter(*Subsystem, 0, HealthyCounter));
			HealthyHandle->AddParticipant(Healthy);
			const FVerbStaleListenerResult Clean = UVerbToolset::FindStaleVerbListeners(ServerWorld, 200, false);
			UTEST_EQUAL("Healthy: no finding for the listener", NumFindingsFor(Clean, HealthyHandle->GetName()), 0);
			UTEST_TRUE("Healthy: counted", Clean.NumListeners >= 1 && Clean.NumBuckets >= 1);
			UTEST_TRUE("Healthy: validation interval read", Clean.ValidationIntervalSeconds > 0.f);
			AddInfo(FString::Printf(TEXT("Stale scan of the clean world: %d findings over %d listeners."), Clean.Findings.Num(), Clean.NumListeners));

			// A participant destroyed and collected.
			AActor* Doomed = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> DoomedCounter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> DoomedHandle(RegisterTestFilter(*Subsystem, 0, DoomedCounter));
			DoomedHandle->AddParticipant(Doomed);

			// No participant.
			const TSharedRef<FCallCounter> IdleCounter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> IdleHandle(RegisterTestFilter(*Subsystem, 0, IdleCounter));

			// A handle nobody holds.
			AActor* Orphaned = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> DroppedCounter = MakeShared<FCallCounter>();
			{
				UVerbListenerHandle* DroppedHandle = RegisterTestFilter(*Subsystem, 0, DroppedCounter);
				UTEST_NOT_NULL("Dropped handle", DroppedHandle);
				DroppedHandle->AddParticipant(Orphaned);
			}

			Doomed->Destroy();
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			const FVerbStaleListenerResult Result = UVerbToolset::FindStaleVerbListeners(ServerWorld, 200, false);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_TRUE("Destroyed participant: ParticipantNull or ParticipantGarbage",
				HasFinding(Result, EVerbStaleKind::ParticipantNull, DoomedHandle->GetName()) || HasFinding(Result, EVerbStaleKind::ParticipantGarbage, DoomedHandle->GetName()));
			AddInfo(FString::Printf(TEXT("Destroyed participant after GC: %s."),
				HasFinding(Result, EVerbStaleKind::ParticipantNull, DoomedHandle->GetName()) ? TEXT("slot nulled (ParticipantNull)") : TEXT("slot holds the garbage object (ParticipantGarbage)")));
			UTEST_TRUE("No participant: NoParticipants", HasFinding(Result, EVerbStaleKind::NoParticipants, IdleHandle->GetName()));
			const FVerbStaleFinding* Dead = Result.Findings.FindByPredicate([](const FVerbStaleFinding& Finding) { return Finding.Kind == EVerbStaleKind::HandleDead; });
			UTEST_NOT_NULL("Dropped handle: HandleDead", Dead);
			UTEST_TRUE("Dropped handle: the ticker cleans it", Dead->bTickerWillClean);
			UTEST_EQUAL("Healthy: still no finding", NumFindingsFor(Result, HealthyHandle->GetName()), 0);
			UTEST_FALSE("Lists what it cannot decide", Result.CannotDecide.IsEmpty());

			// Referencers of a flagged live handle: the test's strong pointer is not a UObject, so the list may be empty; it must not fail.
			const FVerbStaleListenerResult WithReferencers = UVerbToolset::FindStaleVerbListeners(ServerWorld, 200, true);
			UTEST_FALSE("Referencer search: no tool error", Errors.HasErrors());
			UTEST_TRUE("Referencer search: same findings", WithReferencers.Findings.Num() == Result.Findings.Num());
			return true;
		});

		// Current behaviour: UnregisterListener skips null participant slots, so their bucket entries remain.
		It("Stale: UnregisterListener after a participant was collected (null participant slot)", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Participant = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 0, Counter));
			Handle->AddParticipant(Participant);

			const TSharedStruct<FVerbListenerBase>* Found = Subsystem->GetListenerCacheForTooling().HandleToListenerMap.Find(FVerbHandleKey(Handle.Get()));
			UTEST_NOT_NULL("Listener registered", Found);
			const TSharedStruct<FVerbListenerBase> Listener = *Found;
			UTEST_TRUE("Positive control: a bucket holds the listener", AnyBucketHolds(*Subsystem, Listener));
			const FObjectKey ParticipantKey(Participant);

			Participant->Destroy();
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

			bool bSlotNull = false;
			bool bSlotGarbage = false;
			for (const TObjectPtr<UObject>& Slot : Listener.Get().GetParticipants())
			{
				bSlotNull |= Slot == nullptr;
				bSlotGarbage |= Slot != nullptr && !IsValid(Slot.Get());
			}
			const bool bParticipantFreed = ParticipantKey.ResolveObjectPtrEvenIfGarbage() == nullptr;
			AddInfo(FString::Printf(TEXT("After Destroy + GC: participant slot null=%s, garbage=%s, participant object freed=%s."),
				bSlotNull ? TEXT("yes") : TEXT("no"), bSlotGarbage ? TEXT("yes") : TEXT("no"), bParticipantFreed ? TEXT("yes") : TEXT("no")));

			Subsystem->UnregisterVerbFilter(Handle.Get());
			UTEST_FALSE("Unregistered", Subsystem->IsHandleRegistered(Handle.Get()));
			const bool bOrphan = AnyBucketHolds(*Subsystem, Listener);

			// GC nulls the participant slot, UnregisterListener skips null slots, and the participant bucket keeps the
			// unregistered listener for the rest of the world. These assertions document the current behaviour; if
			// UVerbSubsystem::UnregisterListener starts removing null slots, update them (no bucket keeps the listener,
			// no BucketOrphanListener finding).
			const FVerbStaleListenerResult Stale = UVerbToolset::FindStaleVerbListeners(ServerWorld, 200, false);
			UTEST_TRUE("GC nulled the participant slot", bSlotNull);
			UTEST_TRUE("The participant object was freed", bParticipantFreed);
			UTEST_TRUE("A bucket still holds the unregistered listener", bOrphan);
			UTEST_TRUE("FindStaleVerbListeners reports BucketOrphanListener", HasFinding(Stale, EVerbStaleKind::BucketOrphanListener));
			AddInfo(TEXT("Current behaviour: the participant slot was nulled by GC, UnregisterListener skipped it, and the participant bucket still holds the unregistered listener."));
			return true;
		});

		// The recorder never runs a message's resolver: it records the message as broadcast and flags the resolver.
		It("Trace: a resolver message is recorded as broadcast, without running its resolver", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* Unheard = SpawnActor(ServerWorld);
			AActor* Heard = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 0, Counter));
			Handle->AddParticipant(Heard);

			FVerbToolsetTestCountingResolverMessage Message;
			Message.Count = 5;

			// No bucket: the dispatch never resolves, and neither does the recorder.
			FVerbToolsetTestCountingResolverMessage::NumResolves = 0;
			const int64 UnheardId = FVerbTraceRecorder::Get()->PeekNextSequenceId();
			Subsystem->BroadcastVerbMessage(Unheard, Message);
			UTEST_EQUAL("No bucket: resolver not run", FVerbToolsetTestCountingResolverMessage::NumResolves, 0);
			const FVerbTraceResult Trace = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 50);
			const FVerbTraceEntry* UnheardEntry = FindEntry(Trace, UnheardId);
			UTEST_NOT_NULL("No bucket: still recorded", UnheardEntry);
			UTEST_TRUE("No bucket: the resolver is flagged", UnheardEntry->bHasResolver);
			UTEST_FALSE("No bucket: not resolved, so no native dispatch is reported", UnheardEntry->bNativeDispatch);

			// A native listener in the bucket: only the dispatch resolves.
			FVerbToolsetTestCountingResolverMessage::NumResolves = 0;
			const int64 HeardId = FVerbTraceRecorder::Get()->PeekNextSequenceId();
			Subsystem->BroadcastVerbMessage(Heard, Message);
			UTEST_EQUAL("Delivered to the listener", Counter->Calls, 1);
			UTEST_EQUAL("Bucket: only the dispatch resolves", FVerbToolsetTestCountingResolverMessage::NumResolves, 1);
			const FVerbTraceResult HeardTrace = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 50);
			const FVerbTraceEntry* HeardEntry = FindEntry(HeardTrace, HeardId);
			UTEST_NOT_NULL("Bucket: recorded", HeardEntry);
			UTEST_TRUE("Bucket: the resolver is flagged", HeardEntry->bHasResolver);
			UTEST_TRUE("Bucket: no resolved type", HeardEntry->ResolvedMessageType.IsEmpty());
			const FVerbToolsetTestCountingResolverMessage* HeardCopy = HeardEntry->Message.GetPtr<FVerbToolsetTestCountingResolverMessage>();
			UTEST_TRUE("Bucket: the copy is the message as broadcast", HeardCopy && HeardCopy->Count == 5);
			const FVerbDeliveryExplanation Explained = UVerbToolset::ExplainVerbDelivery(HeardId, 64);
			UTEST_EQUAL("Bucket: explaining runs no resolver either", FVerbToolsetTestCountingResolverMessage::NumResolves, 1);
			UTEST_TRUE("Bucket: explained without a resolved type", Explained.ResolvedMessageType.IsEmpty());
			UTEST_EQUAL("Bucket: the dispatch's count is kept", Explained.RecordedNumDelivered, 1);
			const FVerbListenerDeliveryInfo* Info = FindDelivery(Explained, Handle.Get());
			UTEST_TRUE("Bucket: the native listener is NotReproducible", Info && Info->Verdict == EVerbDeliveryVerdict::NotReproducible && Info->AuthorIsParticipant == EVerbCheck::Pass);
			UTEST_TRUE("Bucket: a note says why", Explained.Notes.ContainsByPredicate([](const FString& Note) { return Note.Contains(TEXT("never runs resolvers")); }));

			// A message without a resolver: resolved type is the message itself, no resolver involved.
			FVerbToolsetTestCountingResolverMessage::NumResolves = 0;
			const int64 PlainId = FVerbTraceRecorder::Get()->PeekNextSequenceId();
			Subsystem->BroadcastVerbMessage(Heard, MakeMessage(4));
			const FVerbDeliveryExplanation Plain = UVerbToolset::ExplainVerbDelivery(PlainId, 64);
			const FVerbListenerDeliveryInfo* PlainInfo = FindDelivery(Plain, Handle.Get());
			UTEST_TRUE("Plain: Delivered from the entry's own copy", PlainInfo && PlainInfo->Verdict == EVerbDeliveryVerdict::Delivered && PlainInfo->FilterDelta == 4.0);
			UTEST_EQUAL("Plain: resolved type is the message type", Plain.ResolvedMessageType, FVerbToolsetTestMessage::StaticStruct()->GetPathName());
			return true;
		});

		// A resolver may have side effects, so recording must not change how often it runs.
		It("Trace: recording does not change how often a resolver runs", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			FVerbTraceRecorder* Recorder = FVerbTraceRecorder::Get();
			UTEST_NOT_NULL("Recorder", Recorder);
			AActor* Author = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 0, Counter));
			Handle->AddParticipant(Author);
			FVerbToolsetTestCountingResolverMessage Message;
			Message.Count = 3;

			auto CountResolves = [Subsystem, Author, &Message]()
			{
				FVerbToolsetTestCountingResolverMessage::NumResolves = 0;
				Subsystem->BroadcastVerbMessage(Author, Message);
				return FVerbToolsetTestCountingResolverMessage::NumResolves;
			};

			// Baseline: the recorder stopped.
			Recorder->Stop();
			const int32 Unrecorded = CountResolves();
			Recorder->Start();
			UTEST_EQUAL("Baseline: the dispatch resolves once", Unrecorded, 1);

			int32 Recorded = 0;
			int32 RecordedWithSnapshot = 0;
			int64 RecordedId = 0;
			int64 SnapshotId = 0;
			{
				UE::Net::FScopedCVarOverrideInt Capacity(TraceCapacityCVar, 256);
				RecordedId = Recorder->PeekNextSequenceId();
				Recorded = CountResolves();
				UE::Net::FScopedCVarOverrideInt Explain(ExplainAtBroadcastCVar, 1);
				SnapshotId = Recorder->PeekNextSequenceId();
				RecordedWithSnapshot = CountResolves();
			}
			UTEST_EQUAL("Recording: as many resolver runs as without the recorder", Recorded, Unrecorded);
			UTEST_EQUAL("Recording with ExplainAtBroadcast: as many resolver runs as without the recorder", RecordedWithSnapshot, Unrecorded);
			UTEST_NOT_NULL("Positive control: the broadcast was recorded", Recorder->FindBySequenceId(RecordedId));
			const FRecordedBroadcast* Snapshot = Recorder->FindBySequenceId(SnapshotId);
			UTEST_TRUE("Positive control: the snapshot was taken", Snapshot && Snapshot->bHasSnapshot);
			UTEST_EQUAL("Every broadcast was delivered", Counter->Calls, 3);
			return true;
		});

		// Recording starts at the first tool call, not at module startup, unless VerbToolset.RecordFromStartup is 1.
		It("Recorder: nothing is bound before the first tool call, which starts recording", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			FVerbTraceRecorder* Recorder = FVerbTraceRecorder::GetInstanceForTests();
			UTEST_NOT_NULL("Recorder instance", Recorder);
			AActor* Author = SpawnActor(ServerWorld);

			// Module startup with the default: nothing bound, nothing recorded.
			Recorder->Stop();
			{
				UE::Net::FScopedCVarOverrideInt FromStartup(RecordFromStartupCVar, 0);
				Recorder->StartAtModuleStartup();
			}
			UTEST_FALSE("Default startup: not started", Recorder->IsStarted());
			UTEST_FALSE("Default startup: no core delegate bound", Recorder->AreCoreDelegatesBoundForTests());
			UTEST_NULL("Default startup: no live recorder", FVerbTraceRecorder::Get());
			const int64 FirstId = Recorder->PeekNextSequenceId();
			Subsystem->BroadcastVerbMessage(Author, MakeMessage(1));
			UTEST_EQUAL("Default startup: the broadcast is not recorded", Recorder->PeekNextSequenceId(), FirstId);

			// The first tool call starts recording and says so.
			FScopedToolErrorCapture Errors;
			const FVerbTraceResult First = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 50);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_TRUE("First call: started and bound", Recorder->IsStarted() && Recorder->AreCoreDelegatesBoundForTests());
			UTEST_TRUE("First call: started by the tool call", Recorder->GetStartReason() == FVerbTraceRecorder::EStartReason::ToolUse);
			UTEST_EQUAL("First call: nothing recorded yet", First.Entries.Num(), 0);
			UTEST_TRUE("First call: the note says recording started now", First.Note.Contains(TEXT("Recording started with this call")));

			Subsystem->BroadcastVerbMessage(Author, MakeMessage(2));
			const FVerbTraceResult Second = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 50);
			UTEST_TRUE("After the first call: the broadcast is recorded", Second.Entries.Num() == 1 && Second.Entries[0].SequenceId == FirstId);
			UTEST_TRUE("After the first call: the note says earlier broadcasts are missing", Second.Note.Contains(TEXT("at the first VerbToolset tool call")));
			const FVerbBroadcastStatsResult Stats = UVerbToolset::GetVerbBroadcastStats(ServerWorld, 50, 20);
			UTEST_EQUAL("Stats: counted from the start of recording", Stats.TotalBroadcasts, int64(1));
			UTEST_TRUE("Stats: the note says so too", Stats.Note.Contains(TEXT("at the first VerbToolset tool call")));
			UTEST_FALSE("No tool error after the reads", Errors.HasErrors());
			{
				FScopedToolErrorCapture ExplainErrors;
				UVerbToolset::ExplainVerbDelivery(MAX_int64 - 1, 64);
				UTEST_TRUE("Explain: an unknown id says when recording started", ExplainErrors.Contains(TEXT("earlier broadcasts were not recorded")));
			}

			// VerbToolset.RecordFromStartup 1 starts recording at module startup.
			Recorder->Stop();
			{
				UE::Net::FScopedCVarOverrideInt FromStartup(RecordFromStartupCVar, 1);
				Recorder->StartAtModuleStartup();
			}
			UTEST_TRUE("RecordFromStartup 1: started and bound at startup", Recorder->IsStarted() && Recorder->AreCoreDelegatesBoundForTests());
			UTEST_TRUE("RecordFromStartup 1: started by module startup", Recorder->GetStartReason() == FVerbTraceRecorder::EStartReason::ModuleStartup);
			const int64 StartupId = Recorder->PeekNextSequenceId();
			Subsystem->BroadcastVerbMessage(Author, MakeMessage(3));
			UTEST_NOT_NULL("RecordFromStartup 1: recorded without a tool call", Recorder->FindBySequenceId(StartupId));
			return true;
		});

		// With recording off, the first call does not also say that recording started.
		It("Recorder: with TraceCapacity 0, the first call only says that recording is off", [this]()
		{
			FVerbTraceRecorder* Recorder = FVerbTraceRecorder::GetInstanceForTests();
			UTEST_NOT_NULL("Recorder instance", Recorder);
			Recorder->Stop();
			UE::Net::FScopedCVarOverrideInt Capacity(TraceCapacityCVar, 0);
			const FVerbTraceResult Result = UVerbToolset::GetRecentVerbs(ServerWorld, TEXT(""), 50);
			UTEST_TRUE("Positive control: this call started recording", Recorder->IsStarted() && Recorder->GetStartReason() == FVerbTraceRecorder::EStartReason::ToolUse);
			UTEST_TRUE("The note says recording is off", Result.Note.Contains(TEXT("Recording is off")));
			UTEST_FALSE("The note does not say recording started", Result.Note.Contains(TEXT("Recording started")));
			return true;
		});

		// An unknown id names an earlier play world only while one that existed when recording started is alive.
		It("Recorder: an unknown id mentions an earlier play world only while that world is alive", [this]()
		{
			FVerbTraceRecorder* Recorder = FVerbTraceRecorder::GetInstanceForTests();
			UTEST_NOT_NULL("Recorder instance", Recorder);
			Recorder->Stop();
			Recorder->Start();
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::ExplainVerbDelivery(MAX_int64 - 1, 64);
				UTEST_TRUE("Positive control: with the worlds alive, the error names a play world", Errors.Contains(TEXT("after a play world began")));
			}
			DestroyWorlds();
			{
				FScopedToolErrorCapture Errors;
				UVerbToolset::ExplainVerbDelivery(MAX_int64 - 1, 64);
				UTEST_TRUE("Worlds gone: still an error", Errors.HasErrors());
				UTEST_FALSE("Worlds gone: no play world named", Errors.Contains(TEXT("after a play world began")));
			}
			return true;
		});

		// Recorder cost per broadcast. Off by default: set VerbToolset.Test.Benchmark 1 to run it.
		It("Benchmark: broadcast cost with the recorder unbound, at capacity 0 and recording", [this]()
		{
			if (CVarBenchmark.GetValueOnGameThread() == 0)
			{
				AddWarning(TEXT("SKIPPED: benchmark is off (set VerbToolset.Test.Benchmark 1 to run it) (not a pass)."));
				return true;
			}

			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			FVerbTraceRecorder* Recorder = FVerbTraceRecorder::Get();
			UTEST_NOT_NULL("Recorder", Recorder);
			AActor* Author = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 0, Counter));
			Handle->AddParticipant(Author);
			const FVerbToolsetTestMessage Message = MakeMessage(7, TEXT("Bench"));

			static constexpr int32 NumBroadcasts = 100000;
			auto TimeBroadcasts = [Subsystem, Author, &Message]()
			{
				const double Start = FPlatformTime::Seconds();
				for (int32 Index = 0; Index < NumBroadcasts; ++Index)
				{
					Subsystem->BroadcastVerbMessage(Author, Message);
				}
				return (FPlatformTime::Seconds() - Start) * 1.0e9 / NumBroadcasts;
			};

			// Warm-up, recording.
			TimeBroadcasts();

			TArray<FString> Lines;
			for (int32 Run = 1; Run <= 3; ++Run)
			{
				Recorder->Stop();
				const double Unbound = TimeBroadcasts();
				Recorder->Start();
				double Off = 0.0;
				{
					UE::Net::FScopedCVarOverrideInt Capacity(TraceCapacityCVar, 0);
					Off = TimeBroadcasts();
				}
				double Recording = 0.0;
				{
					UE::Net::FScopedCVarOverrideInt Capacity(TraceCapacityCVar, 256);
					Recording = TimeBroadcasts();
				}
				Lines.Add(FString::Printf(TEXT("BENCH run %d: %d broadcasts, one matching shared-filter listener: unbound %.1f ns, capacity 0 %.1f ns, recording (256) %.1f ns per broadcast"),
					Run, NumBroadcasts, Unbound, Off, Recording));
			}
			for (const FString& Line : Lines)
			{
				AddInfo(Line);
				UE_LOGF(LogVerbToolset, Display, "%ls", *Line);
			}
			UTEST_EQUAL("Every broadcast was delivered", Counter->Calls, NumBroadcasts * 10);
			UTEST_TRUE("Recorder bound again", FVerbTraceRecorder::Get() != nullptr);
			return true;
		});

		// GetVerbBroadcastStats.
		It("Stats: counts per type and author, sums deliveries, and is gone after world cleanup", [this]()
		{
			UVerbSubsystem* Subsystem = GetServerSubsystem();
			UTEST_NOT_NULL("Verb subsystem", Subsystem);
			AActor* X = SpawnActor(ServerWorld);
			AActor* Y = SpawnActor(ServerWorld);
			const TSharedRef<FCallCounter> Counter = MakeShared<FCallCounter>();
			const TStrongObjectPtr<UVerbListenerHandle> Handle(RegisterTestFilter(*Subsystem, 0, Counter));
			Handle->AddParticipant(X);

			for (int32 Index = 0; Index < 3; ++Index)
			{
				Subsystem->BroadcastVerbMessage(X, MakeMessage(Index + 1));
			}
			for (int32 Index = 0; Index < 2; ++Index)
			{
				FVerbToolsetTestChildMessage Child;
				Child.Count = Index + 1;
				Subsystem->BroadcastVerbMessage(Y, Child);
			}
			UTEST_EQUAL("X heard 3 times", Counter->Calls, 3);

			FScopedToolErrorCapture Errors;
			const FVerbBroadcastStatsResult Result = UVerbToolset::GetVerbBroadcastStats(ServerWorld, 50, 20);
			UTEST_FALSE("No tool error", Errors.HasErrors());
			UTEST_EQUAL("World", Result.WorldInfo.WorldName, ServerWorld->GetName());
			UTEST_EQUAL("Total", Result.TotalBroadcasts, int64(5));
			UTEST_EQUAL("Sequence id at snapshot", Result.SequenceIdAtSnapshot, FVerbTraceRecorder::Get()->PeekNextSequenceId() - 1);
			UTEST_FALSE("Not overflowed", Result.bOverflowed);

			const FString MessagePath = FVerbToolsetTestMessage::StaticStruct()->GetPathName();
			const FString ChildPath = FVerbToolsetTestChildMessage::StaticStruct()->GetPathName();
			const FVerbTypeStats* A = Result.Types.FindByPredicate([&MessagePath](const FVerbTypeStats& Stats) { return Stats.MessageType == MessagePath; });
			const FVerbTypeStats* B = Result.Types.FindByPredicate([&ChildPath](const FVerbTypeStats& Stats) { return Stats.MessageType == ChildPath; });
			UTEST_NOT_NULL("Type A counted", A);
			UTEST_NOT_NULL("Type B counted", B);
			UTEST_EQUAL("A count", A->Count, int64(3));
			UTEST_EQUAL("A delivered", A->NumDelivered, int64(3));
			UTEST_EQUAL("A always had a bucket", A->NumWithNoBucket, int64(0));
			UTEST_EQUAL("B count", B->Count, int64(2));
			UTEST_EQUAL("B delivered", B->NumDelivered, int64(0));
			UTEST_EQUAL("B never had a bucket", B->NumWithNoBucket, int64(2));
			UTEST_EQUAL("Types sorted by count", Result.Types[0].MessageType, MessagePath);

			UTEST_TRUE("Two authors", Result.Authors.Num() >= 2);
			UTEST_EQUAL("Top author", Result.Authors[0].AuthorName, X->GetName());
			UTEST_EQUAL("Top author count", Result.Authors[0].Count, int64(3));
			UTEST_EQUAL("Top author's type", Result.Authors[0].TopMessageType, MessagePath);
			UTEST_TRUE("Top author alive", Result.Authors[0].bAlive);
			UTEST_EQUAL("Second author", Result.Authors[1].AuthorName, Y->GetName());
			UTEST_EQUAL("Second author count", Result.Authors[1].Count, int64(2));
			UTEST_EQUAL("Second author's type", Result.Authors[1].TopMessageType, ChildPath);

			const FVerbBroadcastStatsResult One = UVerbToolset::GetVerbBroadcastStats(ServerWorld, 1, 1);
			UTEST_TRUE("MaxTypes truncates", One.Types.Num() == 1 && One.bTypesTruncated);
			UTEST_TRUE("MaxAuthors truncates", One.Authors.Num() == 1 && One.bAuthorsTruncated);

			const FObjectKey ServerKey(ServerWorld);
			DestroyWorlds();
			UTEST_FALSE("Counters gone after world cleanup", FVerbTraceRecorder::Get()->HasWorldTrace(ServerKey));
			return true;
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
