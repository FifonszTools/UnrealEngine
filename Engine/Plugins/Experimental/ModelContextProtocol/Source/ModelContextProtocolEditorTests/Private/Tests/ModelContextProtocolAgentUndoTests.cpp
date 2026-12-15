// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IModelContextProtocolTool.h"
#include "Tests/ModelContextProtocolServerAccessor.h"

#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#include "AsyncFunctionResult/AsyncFunctionResultCaptureStep.h"
#include "Components/SceneComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "ScopedTransaction.h"
#include "ToolsetRegistry/AgentUndoRecorder.h"
#include "ToolsetRegistry/ToolCallContext.h"
#include "ToolsetRegistry/Toolset.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace UE::ModelContextProtocol::Tests
{
	/**
	 * Edit moves the target component in a transaction inside the call's capture step, then
	 * answers as configured; Inspect is annotated as only reading.
	 */
	class FAgentUndoTestToolset : public UE::ToolsetRegistry::FToolset
	{
	public:
		TWeakObjectPtr<USceneComponent> Target;
		bool bEditSucceeds = true;

		/** Whether the most recent call arrived with a capture buffer, i.e. was being recorded. */
		bool bLastCallRecorded = false;

		/** When set, Edit leaves its call open until the spec fulfills this promise. */
		TSharedPtr<TPromise<TValueOrError<FString, FString>>> PendingCompletion;

		virtual FString GetToolsetName() const override
		{
			return TEXT("McpAgentUndoTest");
		}

		virtual FString GetToolsetVersion() const override
		{
			return TEXT("1.0");
		}

		virtual FString GetToolsetDescription() const override
		{
			return TEXT("Moves a test component so its tool calls leave something to undo.");
		}

		FString QualifiedName(const TCHAR* ToolName) const
		{
			return GetToolsetName() + TEXT(".") + ToolName;
		}

	protected:
		virtual TFuture<TValueOrError<FString, FString>> ExecuteToolInternal(
			const FString& ToolName,
			const FString& JsonInput,
			UE::ToolsetRegistry::FToolCallContext Context) override
		{
			bLastCallRecorded = Context.CaptureBuffer.IsValid();
			if (ToolName.EndsWith(TEXT("Edit")) && Target.IsValid())
			{
				const TUniquePtr<UE::AsyncFunctionResult::ICaptureStep> CaptureStep =
					UE::AsyncFunctionResult::BeginCaptureStep(Context.CaptureBuffer.Get());
				const FScopedTransaction Transaction(INVTEXT("Move the test component"));
				Target->Modify();
				Target->SetRelativeLocation_Direct(FVector(10.0, 20.0, 30.0));
			}
			if (PendingCompletion.IsValid())
			{
				return PendingCompletion->GetFuture();
			}
			if (!bEditSucceeds)
			{
				return MakeFulfilledPromise<TValueOrError<FString, FString>>(
					MakeError(FString(TEXT("The edit failed.")))).GetFuture();
			}
			return MakeFulfilledPromise<TValueOrError<FString, FString>>(
				MakeValue(FString(TEXT("{}")))).GetFuture();
		}

		virtual UE::ToolsetRegistry::FToolsetJsonSchema GetJsonSchemaInternal() const override
		{
			const TSharedRef<FJsonObject> InputSchema = MakeShared<FJsonObject>();
			InputSchema->SetStringField(TEXT("type"), TEXT("object"));

			const TSharedRef<FJsonObject> EditTool = MakeShared<FJsonObject>();
			EditTool->SetStringField(TEXT("name"), QualifiedName(TEXT("Edit")));
			EditTool->SetObjectField(TEXT("inputSchema"), InputSchema);

			const TSharedRef<FJsonObject> ReadAnnotations = MakeShared<FJsonObject>();
			ReadAnnotations->SetStringField(TEXT("accessMode"), TEXT("read"));
			const TSharedRef<FJsonObject> InspectTool = MakeShared<FJsonObject>();
			InspectTool->SetStringField(TEXT("name"), QualifiedName(TEXT("Inspect")));
			InspectTool->SetObjectField(TEXT("inputSchema"), InputSchema);
			InspectTool->SetObjectField(TEXT("annotations"), ReadAnnotations);

			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			Schema->SetStringField(TEXT("name"), GetToolsetName());
			Schema->SetArrayField(TEXT("tools"), {
				MakeShared<FJsonValueObject>(EditTool),
				MakeShared<FJsonValueObject>(InspectTool)});
			return UE::ToolsetRegistry::FToolsetJsonSchema(Schema);
		}
	};

	/**
	 * Installs a fresh agent undo recorder on the shared registry, so the specs read their own
	 * queues rather than the editor's, and restores the editor's recorder on destruction.
	 */
	struct FModelContextProtocolAgentUndoTestFixture
	{
		UE::ToolsetRegistry::FToolsetRegistry* Registry = nullptr;
		TSharedPtr<UE::ToolsetRegistry::IToolCallRecorder> PreviousRecorder;
		TSharedPtr<UE::ToolsetRegistry::FAgentUndoRecorder> Recorder;
		TSharedRef<FAgentUndoTestToolset> Toolset = MakeShared<FAgentUndoTestToolset>();
		TStrongObjectPtr<USceneComponent> Target;
		bool bRegistered = false;

		FModelContextProtocolAgentUndoTestFixture()
		{
			Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!Registry)
			{
				return;
			}
			Target.Reset(NewObject<USceneComponent>(GetTransientPackage()));
			Target->SetFlags(RF_Transactional);
			Toolset->Target = Target.Get();
			Recorder = MakeShared<UE::ToolsetRegistry::FAgentUndoRecorder>();
			PreviousRecorder = Registry->GetToolCallRecorder();
			Registry->SetToolCallRecorder(Recorder);
			bRegistered = Registry->RegisterToolset(Toolset);
		}

		~FModelContextProtocolAgentUndoTestFixture()
		{
			if (Toolset->PendingCompletion.IsValid())
			{
				Toolset->PendingCompletion->EmplaceValue(MakeValue(FString(TEXT("{}"))));
			}
			if (Registry)
			{
				if (bRegistered)
				{
					Registry->UnregisterToolset(Toolset);
				}
				Registry->SetToolCallRecorder(PreviousRecorder);
			}
			Recorder.Reset();
		}

		TSharedRef<IModelContextProtocolTool> MakeAdapter(const TCHAR* ToolName) const
		{
			return FServerAccessor::MakeToolsetToolAdapter(Toolset->QualifiedName(ToolName));
		}

		/** Runs one call through Adapter, counting completions into CompletionCount. */
		static void Run(IModelContextProtocolTool& Adapter, int32& CompletionCount)
		{
			const FModelContextProtocolToolRequestId RequestId(
				MakeShared<FJsonValueNumber>(1), TEXT("agent-undo-session"));
			Adapter.RunAsync(RequestId, MakeShared<FJsonObject>(),
				[&CompletionCount](const FModelContextProtocolToolResult&)
				{
					++CompletionCount;
				});
		}

		int32 GetMcpEntryCount() const
		{
			return Recorder->GetEntryCount(TEXT("mcp"));
		}
	};
}

BEGIN_DEFINE_SPEC(FModelContextProtocolAgentUndoTests,
	"AIAssistant.ModelContextProtocol.AgentUndo",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags_ApplicationContextMask)
	TUniquePtr<UE::ModelContextProtocol::Tests::FModelContextProtocolAgentUndoTestFixture> Fixture;

	/** False, with the failure reported, when the fixture could not set up the registry. */
	bool IsFixtureReady()
	{
		return TestNotNull(TEXT("The toolset registry is available"), Fixture->Registry)
			&& TestTrue(TEXT("The test toolset registered"), Fixture->bRegistered);
	}
END_DEFINE_SPEC(FModelContextProtocolAgentUndoTests)

void FModelContextProtocolAgentUndoTests::Define()
{
	using namespace UE::ModelContextProtocol::Tests;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FModelContextProtocolAgentUndoTestFixture>();
	});

	AfterEach([this]()
	{
		Fixture.Reset();
	});

	Describe(TEXT("An MCP tool call"), [this]()
	{
		It(TEXT("records a writing tool and queues no mcp undo entry once it succeeds"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			const TSharedRef<IModelContextProtocolTool> Adapter =
				Fixture->MakeAdapter(TEXT("Edit"));
			int32 CompletionCount = 0;

			FModelContextProtocolAgentUndoTestFixture::Run(*Adapter, CompletionCount);

			TestEqual(TEXT("The call completed"), CompletionCount, 1);
			TestTrue(TEXT("The call ran with a recording"), Fixture->Toolset->bLastCallRecorded);
			TestEqual(TEXT("The edit applied"), Fixture->Target->GetRelativeLocation(),
				FVector(10.0, 20.0, 30.0));
			TestEqual(TEXT("mcp entries"), Fixture->GetMcpEntryCount(), 0);
			TestFalse(TEXT("No call is left capturing"), Fixture->Recorder->IsAnyToolCallOpen());
		});

		It(TEXT("queues no mcp undo entry and keeps the edit when a writing tool fails"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->Toolset->bEditSucceeds = false;
			const TSharedRef<IModelContextProtocolTool> Adapter =
				Fixture->MakeAdapter(TEXT("Edit"));
			int32 CompletionCount = 0;

			FModelContextProtocolAgentUndoTestFixture::Run(*Adapter, CompletionCount);

			TestEqual(TEXT("The call completed"), CompletionCount, 1);
			TestEqual(TEXT("mcp entries"), Fixture->GetMcpEntryCount(), 0);
			TestEqual(TEXT("The edit stays"), Fixture->Target->GetRelativeLocation(),
				FVector(10.0, 20.0, 30.0));
			TestFalse(TEXT("No call is left capturing"), Fixture->Recorder->IsAnyToolCallOpen());
		});

		It(TEXT("keeps a writing tool's edit out of the editor's undo history"), [this]()
		{
			UTransactor* const EditorUndoBuffer = GEditor ? GEditor->Trans.Get() : nullptr;
			TestNotNull(TEXT("The editor's undo buffer"), EditorUndoBuffer);
			if (!IsFixtureReady() || EditorUndoBuffer == nullptr)
			{
				return;
			}
			const int32 QueueLengthBefore = EditorUndoBuffer->GetQueueLength();
			const TSharedRef<IModelContextProtocolTool> Adapter =
				Fixture->MakeAdapter(TEXT("Edit"));
			int32 CompletionCount = 0;

			FModelContextProtocolAgentUndoTestFixture::Run(*Adapter, CompletionCount);

			TestEqual(TEXT("The call completed"), CompletionCount, 1);
			TestEqual(TEXT("The edit was applied"), Fixture->Target->GetRelativeLocation(),
				FVector(10.0, 20.0, 30.0));
			TestEqual(TEXT("The editor's undo queue length"), EditorUndoBuffer->GetQueueLength(),
				QueueLengthBefore);
		});

		It(TEXT("stops an AI Assistant rollback from overwriting a writing tool's edit"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			const FString AssistantConversationId(TEXT("assistant-conversation"));
			TUniquePtr<UE::ToolsetRegistry::IToolCallRecording> AssistantCall =
				Fixture->Recorder->BeginRecording(AssistantConversationId, TEXT("Assistant.Move"));
			if (!TestTrue(TEXT("The assistant call is recorded"), AssistantCall.IsValid()))
			{
				return;
			}
			{
				const TUniquePtr<UE::AsyncFunctionResult::ICaptureStep> CaptureStep =
					UE::AsyncFunctionResult::BeginCaptureStep(
						AssistantCall->GetCaptureBuffer().Get());
				Fixture->Target->Modify();
				Fixture->Target->SetRelativeLocation_Direct(FVector(1.0, 2.0, 3.0));
			}
			AssistantCall->Keep();
			const TSharedRef<IModelContextProtocolTool> Adapter =
				Fixture->MakeAdapter(TEXT("Edit"));
			int32 CompletionCount = 0;
			FModelContextProtocolAgentUndoTestFixture::Run(*Adapter, CompletionCount);

			Fixture->Recorder->UndoAllEntries(AssistantConversationId);

			TestEqual(TEXT("The MCP edit stays"), Fixture->Target->GetRelativeLocation(),
				FVector(10.0, 20.0, 30.0));
		});

		It(TEXT("records nothing for a tool annotated as only reading"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			const TSharedRef<IModelContextProtocolTool> Adapter =
				Fixture->MakeAdapter(TEXT("Inspect"));
			int32 CompletionCount = 0;

			FModelContextProtocolAgentUndoTestFixture::Run(*Adapter, CompletionCount);

			TestEqual(TEXT("The call completed"), CompletionCount, 1);
			TestFalse(TEXT("The call ran without a recording"),
				Fixture->Toolset->bLastCallRecorded);
			TestEqual(TEXT("mcp entries"), Fixture->GetMcpEntryCount(), 0);
		});

		It(TEXT("queues no entry when the adapter goes away while the call is open"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->Toolset->PendingCompletion =
				MakeShared<TPromise<TValueOrError<FString, FString>>>();
			TSharedPtr<IModelContextProtocolTool> Adapter = Fixture->MakeAdapter(TEXT("Edit"));
			int32 CompletionCount = 0;
			FModelContextProtocolAgentUndoTestFixture::Run(*Adapter, CompletionCount);
			TestTrue(TEXT("The call is capturing"), Fixture->Recorder->IsAnyToolCallOpen());

			Adapter.Reset();
			TestFalse(TEXT("No call is left capturing"), Fixture->Recorder->IsAnyToolCallOpen());
			Fixture->Toolset->PendingCompletion->EmplaceValue(MakeValue(FString(TEXT("{}"))));
			Fixture->Toolset->PendingCompletion.Reset();

			TestEqual(TEXT("The call still completed"), CompletionCount, 1);
			TestEqual(TEXT("mcp entries"), Fixture->GetMcpEntryCount(), 0);
			TestEqual(TEXT("The edit stays"), Fixture->Target->GetRelativeLocation(),
				FVector(10.0, 20.0, 30.0));
		});
	});
}

#endif
