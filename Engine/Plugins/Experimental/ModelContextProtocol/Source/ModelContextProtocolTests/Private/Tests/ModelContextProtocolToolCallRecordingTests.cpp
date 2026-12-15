// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ModelContextProtocolServer.h"
#include "ModelContextProtocolServerAccessor.h"
#include "ModelContextProtocolSettings.h"
#include "ModelContextProtocolToolSearch.h"
#include "IModelContextProtocolTool.h"

#include "Async/Async.h"
#include "Async/TaskGraphInterfaces.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HttpServerRequest.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "ToolsetRegistry/ToolCallContext.h"
#include "ToolsetRegistry/ToolCallRecorder.h"
#include "ToolsetRegistry/Toolset.h"
#include "ToolsetRegistry/ToolsetRegistry.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::ModelContextProtocol::Tests
{
	/** What the fake recorder and its recordings were asked to do, shared with the spec. */
	struct FToolCallRecordingLog
	{
		TArray<FString> ConversationIds;
		TArray<FString> ToolNames;
		int32 KeepCalls = 0;
		int32 DiscardCalls = 0;
		int32 DestroyedWhileOpen = 0;
		bool bTouchedOffGameThread = false;
	};

	class FFakeToolCallRecording final : public UE::ToolsetRegistry::IToolCallRecording
	{
	public:
		explicit FFakeToolCallRecording(const TSharedRef<FToolCallRecordingLog>& InLog)
			: Log(InLog)
		{
		}

		virtual ~FFakeToolCallRecording() override
		{
			NoteThread();
			if (bOpen)
			{
				++Log->DestroyedWhileOpen;
			}
		}

		virtual TWeakObjectPtr<UTransactor> GetCaptureBuffer() const override
		{
			return nullptr;
		}

		virtual void Keep() override
		{
			NoteThread();
			++Log->KeepCalls;
			bOpen = false;
		}

		virtual void Discard() override
		{
			NoteThread();
			++Log->DiscardCalls;
			bOpen = false;
		}

	private:
		void NoteThread()
		{
			if (!IsInGameThread())
			{
				Log->bTouchedOffGameThread = true;
			}
		}

		TSharedRef<FToolCallRecordingLog> Log;
		bool bOpen = true;
	};

	class FFakeToolCallRecorder final : public UE::ToolsetRegistry::IToolCallRecorder
	{
	public:
		TSharedRef<FToolCallRecordingLog> Log = MakeShared<FToolCallRecordingLog>();

		/** When false, BeginRecording declines every call, as a recorder does for a read tool. */
		bool bRecord = true;

		virtual TUniquePtr<UE::ToolsetRegistry::IToolCallRecording> BeginRecording(
			const FString& ConversationId, const FString& ToolName) override
		{
			Log->ConversationIds.Add(ConversationId);
			Log->ToolNames.Add(ToolName);
			if (!bRecord)
			{
				return nullptr;
			}
			return MakeUnique<FFakeToolCallRecording>(Log);
		}
	};

	/** One tool, Edit, whose calls stay open until the spec completes them. */
	class FToolCallRecordingTestToolset : public UE::ToolsetRegistry::FToolset
	{
	public:
		TArray<TSharedRef<TPromise<TValueOrError<FString, FString>>>> Completions;
		TArray<UE::ToolsetRegistry::FToolCancellationToken> Tokens;

		virtual FString GetToolsetName() const override
		{
			return TEXT("McpToolCallRecordingTest");
		}

		virtual FString GetToolsetVersion() const override
		{
			return TEXT("1.0");
		}

		virtual FString GetToolsetDescription() const override
		{
			return TEXT("Holds each call open until the spec completes it.");
		}

		FString GetEditToolName() const
		{
			return GetToolsetName() + TEXT(".Edit");
		}

		void CompleteAll(bool bSucceed = true)
		{
			for (const TSharedRef<TPromise<TValueOrError<FString, FString>>>& Completion
				: Completions)
			{
				if (bSucceed)
				{
					Completion->EmplaceValue(MakeValue(FString(TEXT("{}"))));
				}
				else
				{
					Completion->EmplaceValue(MakeError(FString(TEXT("The edit failed."))));
				}
			}
			Completions.Reset();
		}

	protected:
		virtual TFuture<TValueOrError<FString, FString>> ExecuteToolInternal(
			const FString& ToolName,
			const FString& JsonInput,
			UE::ToolsetRegistry::FToolCallContext Context) override
		{
			Tokens.Add(Context.CancellationToken);
			const TSharedRef<TPromise<TValueOrError<FString, FString>>> Completion =
				MakeShared<TPromise<TValueOrError<FString, FString>>>();
			Completions.Add(Completion);
			return Completion->GetFuture();
		}

		virtual UE::ToolsetRegistry::FToolsetJsonSchema GetJsonSchemaInternal() const override
		{
			const TSharedRef<FJsonObject> InputSchema = MakeShared<FJsonObject>();
			InputSchema->SetStringField(TEXT("type"), TEXT("object"));
			const TSharedRef<FJsonObject> Tool = MakeShared<FJsonObject>();
			Tool->SetStringField(TEXT("name"), GetEditToolName());
			Tool->SetObjectField(TEXT("inputSchema"), InputSchema);
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			Schema->SetStringField(TEXT("name"), GetToolsetName());
			Schema->SetArrayField(TEXT("tools"), {MakeShared<FJsonValueObject>(Tool)});
			return UE::ToolsetRegistry::FToolsetJsonSchema(Schema);
		}
	};

	/** Registers the test toolset and installs a fake recorder, restoring both on destruction. */
	struct FToolCallRecordingTestFixture
	{
		UE::ToolsetRegistry::FToolsetRegistry* Registry = nullptr;
		TSharedPtr<UE::ToolsetRegistry::IToolCallRecorder> PreviousRecorder;
		TSharedRef<FFakeToolCallRecorder> Recorder = MakeShared<FFakeToolCallRecorder>();
		TSharedRef<FToolCallRecordingTestToolset> Toolset =
			MakeShared<FToolCallRecordingTestToolset>();
		TSharedPtr<IModelContextProtocolTool> Adapter;
		bool bRegistered = false;
		/** Completions of the calls RunEdit started; outlives every call the fixture completes. */
		int32 CompletionCount = 0;

		FToolCallRecordingTestFixture()
		{
			Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!Registry)
			{
				return;
			}
			PreviousRecorder = Registry->GetToolCallRecorder();
			Registry->SetToolCallRecorder(Recorder);
			bRegistered = Registry->RegisterToolset(Toolset);
			Adapter = FServerAccessor::MakeToolsetToolAdapter(Toolset->GetEditToolName());
		}

		~FToolCallRecordingTestFixture()
		{
			Toolset->CompleteAll();
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			Adapter.Reset();
			if (Registry)
			{
				if (bRegistered)
				{
					Registry->UnregisterToolset(Toolset);
				}
				Registry->SetToolCallRecorder(PreviousRecorder);
			}
		}

		/** Runs Edit through the adapter, counting completions into CompletionCount. */
		void RunEdit(int32 ClientRequestId = 1)
		{
			const FModelContextProtocolToolRequestId RequestId(
				MakeShared<FJsonValueNumber>(ClientRequestId), TEXT("recording-session"));
			Adapter->RunAsync(RequestId, MakeShared<FJsonObject>(),
				[this](const FModelContextProtocolToolResult&)
				{
					++CompletionCount;
				});
		}
	};
}

BEGIN_DEFINE_SPEC(FModelContextProtocolToolCallRecordingTests,
	"AIAssistant.ModelContextProtocol.ToolCallRecording",
	EAutomationTestFlags::ProductFilter | EAutomationTestFlags_ApplicationContextMask)
	TUniquePtr<UE::ModelContextProtocol::Tests::FToolCallRecordingTestFixture> Fixture;

	/** False, with the failure reported, when the fixture could not set up the registry. */
	bool IsFixtureReady()
	{
		return TestNotNull(TEXT("The toolset registry is available"), Fixture->Registry)
			&& TestTrue(TEXT("The test toolset registered"), Fixture->bRegistered);
	}
END_DEFINE_SPEC(FModelContextProtocolToolCallRecordingTests)

void FModelContextProtocolToolCallRecordingTests::Define()
{
	using namespace UE::ModelContextProtocol::Tests;

	BeforeEach([this]()
	{
		Fixture = MakeUnique<FToolCallRecordingTestFixture>();
	});

	AfterEach([this]()
	{
		Fixture.Reset();
	});

	Describe(TEXT("A toolset tool adapter"), [this]()
	{
		It(TEXT("begins a recording under the mcp conversation with the qualified tool name"),
			[this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}

			Fixture->RunEdit();

			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			if (!TestEqual(TEXT("One recording began"), Log.ToolNames.Num(), 1))
			{
				return;
			}
			TestEqual(TEXT("Conversation"), Log.ConversationIds[0], FString(TEXT("mcp")));
			TestEqual(TEXT("Tool name"), Log.ToolNames[0], Fixture->Toolset->GetEditToolName());
			TestEqual(TEXT("The recording stays open while the call runs"), Log.KeepCalls, 0);
		});

		It(TEXT("discards the recording once when the call succeeds"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->RunEdit();

			Fixture->Toolset->CompleteAll(/*bSucceed=*/true);

			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			TestEqual(TEXT("The call completed"), Fixture->CompletionCount, 1);
			TestEqual(TEXT("Discard calls"), Log.DiscardCalls, 1);
			TestEqual(TEXT("Keep calls"), Log.KeepCalls, 0);
			TestEqual(TEXT("Recordings destroyed while open"), Log.DestroyedWhileOpen, 0);
		});

		It(TEXT("discards the recording once when the call fails"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->RunEdit();

			Fixture->Toolset->CompleteAll(/*bSucceed=*/false);

			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			TestEqual(TEXT("The call completed"), Fixture->CompletionCount, 1);
			TestEqual(TEXT("Discard calls"), Log.DiscardCalls, 1);
			TestEqual(TEXT("Keep calls"), Log.KeepCalls, 0);
			TestEqual(TEXT("Recordings destroyed while open"), Log.DestroyedWhileOpen, 0);
		});

		It(TEXT("discards the recording once when a cancelled call completes"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			const FModelContextProtocolToolRequestId RequestId(
				MakeShared<FJsonValueNumber>(1), TEXT("recording-session"));
			Fixture->Adapter->RunAsync(RequestId, MakeShared<FJsonObject>(),
				[RecordingFixture = Fixture.Get()](const FModelContextProtocolToolResult&)
				{
					++RecordingFixture->CompletionCount;
				});

			Fixture->Adapter->CancelAsync(RequestId);
			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			TestEqual(TEXT("Cancelling alone discards nothing"), Log.DiscardCalls, 0);
			Fixture->Toolset->CompleteAll(/*bSucceed=*/false);

			TestEqual(TEXT("The call completed"), Fixture->CompletionCount, 1);
			TestEqual(TEXT("Discard calls"), Log.DiscardCalls, 1);
			TestEqual(TEXT("Keep calls"), Log.KeepCalls, 0);
			TestEqual(TEXT("Recordings destroyed while open"), Log.DestroyedWhileOpen, 0);
		});

		It(TEXT("discards each overlapping call's own recording when that call completes"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->RunEdit(1);
			Fixture->RunEdit(2);
			if (!TestEqual(TEXT("Both calls reached the toolset"),
				Fixture->Toolset->Completions.Num(), 2))
			{
				return;
			}

			Fixture->Toolset->Completions[0]->EmplaceValue(MakeValue(FString(TEXT("{}"))));
			Fixture->Toolset->Completions.RemoveAt(0);

			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			TestEqual(TEXT("Discard calls after the first completes"), Log.DiscardCalls, 1);
			Fixture->Toolset->CompleteAll();
			TestEqual(TEXT("Discard calls after both complete"), Log.DiscardCalls, 2);
			TestEqual(TEXT("Keep calls"), Log.KeepCalls, 0);
			TestEqual(TEXT("Recordings destroyed while open"), Log.DestroyedWhileOpen, 0);
		});

		It(TEXT("discards the recording on the game thread when the call completes on a worker"),
			[this]()
		{
			if (!FPlatformProcess::SupportsMultithreading())
			{
				AddInfo(TEXT("Skipped: the platform runs no worker threads."));
				return;
			}
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->RunEdit();
			if (!TestEqual(TEXT("The call reached the toolset"),
				Fixture->Toolset->Completions.Num(), 1))
			{
				return;
			}
			const TSharedRef<TPromise<TValueOrError<FString, FString>>> Completion =
				Fixture->Toolset->Completions[0];
			Fixture->Toolset->Completions.Reset();

			Async(EAsyncExecution::Thread, [Completion]()
			{
				Completion->EmplaceValue(MakeValue(FString(TEXT("{}"))));
			}).Wait();
			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			TestEqual(TEXT("Nothing is discarded before the game thread runs"),
				Log.DiscardCalls, 0);
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);

			TestEqual(TEXT("The call completed"), Fixture->CompletionCount, 1);
			TestEqual(TEXT("Discard calls"), Log.DiscardCalls, 1);
			TestEqual(TEXT("Keep calls"), Log.KeepCalls, 0);
			TestFalse(TEXT("The recording was only touched on the game thread"),
				Log.bTouchedOffGameThread);
		});

		It(TEXT("runs the call unchanged when the recorder declines to record it"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->Recorder->bRecord = false;

			Fixture->RunEdit();
			TestEqual(TEXT("The call reached the toolset"),
				Fixture->Toolset->Completions.Num(), 1);
			Fixture->Toolset->CompleteAll();

			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			TestEqual(TEXT("The recorder was asked"), Log.ToolNames.Num(), 1);
			TestEqual(TEXT("The call completed"), Fixture->CompletionCount, 1);
			TestEqual(TEXT("Keep calls"), Log.KeepCalls, 0);
		});

		It(TEXT("runs the call unchanged when no recorder is installed"), [this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->Registry->SetToolCallRecorder(nullptr);

			Fixture->RunEdit();
			TestEqual(TEXT("The call reached the toolset"),
				Fixture->Toolset->Completions.Num(), 1);
			Fixture->Toolset->CompleteAll();

			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			TestEqual(TEXT("The call completed"), Fixture->CompletionCount, 1);
			TestEqual(TEXT("The uninstalled recorder was not asked"), Log.ToolNames.Num(), 0);
		});

		It(TEXT("destroys an open recording without keeping it when the adapter goes away"),
			[this]()
		{
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->RunEdit();

			Fixture->Adapter.Reset();
			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			TestEqual(TEXT("Recordings destroyed while open"), Log.DestroyedWhileOpen, 1);
			Fixture->Toolset->CompleteAll();

			TestEqual(TEXT("The call still completed"), Fixture->CompletionCount, 1);
			TestEqual(TEXT("Keep calls"), Log.KeepCalls, 0);
		});

		It(TEXT("destroys an open recording on the game thread when a worker drops the adapter"),
			[this]()
		{
			if (!FPlatformProcess::SupportsMultithreading())
			{
				AddInfo(TEXT("Skipped: the platform runs no worker threads."));
				return;
			}
			if (!IsFixtureReady())
			{
				return;
			}
			Fixture->RunEdit();
			TSharedPtr<IModelContextProtocolTool> Adapter = MoveTemp(Fixture->Adapter);

			Async(EAsyncExecution::Thread, [Adapter = MoveTemp(Adapter)]() mutable
			{
				Adapter.Reset();
			}).Wait();
			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			TestEqual(TEXT("Nothing is destroyed before the game thread runs"),
				Log.DestroyedWhileOpen, 0);
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);

			TestEqual(TEXT("Recordings destroyed while open"), Log.DestroyedWhileOpen, 1);
			TestFalse(TEXT("The recording was only touched on the game thread"),
				Log.bTouchedOffGameThread);
		});
	});

	Describe(TEXT("call_tool"), [this]()
	{
		It(TEXT("records the toolset tool it dispatches and discards it when the call completes"),
			[this]()
		{
			using namespace UE::ModelContextProtocol;
			if (!IsFixtureReady())
			{
				return;
			}
			UModelContextProtocolSettings* Settings =
				GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPreviousToolSearch = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = true;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT
			{
				Settings->bEnableToolSearch = bPreviousToolSearch;
				OnToolSearchEnabledChanged().Broadcast();
			};
			FModelContextProtocolServer Server;
			ON_SCOPE_EXIT
			{
				Fixture->Toolset->CompleteAll();
			};
			const TSharedRef<FModelContextProtocolSession> Session =
				FServerAccessor::AddInitializedSession(Server, TEXT("recording-call-tool"));
			const TSharedPtr<FJsonObject> Arguments = MakeShared<FJsonObject>();
			Arguments->SetStringField(TEXT("toolset_name"), Fixture->Toolset->GetToolsetName());
			Arguments->SetStringField(TEXT("tool_name"), TEXT("Edit"));

			FServerAccessor::RunToolCall(Server, Session, MakeShared<FJsonValueNumber>(1),
				CallToolName, FHttpServerRequest(), Arguments);
			const FToolCallRecordingLog& Log = *Fixture->Recorder->Log;
			if (!TestEqual(TEXT("One recording began"), Log.ToolNames.Num(), 1))
			{
				return;
			}
			TestEqual(TEXT("Conversation"), Log.ConversationIds[0], FString(TEXT("mcp")));
			TestEqual(TEXT("Tool name"), Log.ToolNames[0], Fixture->Toolset->GetEditToolName());
			Fixture->Toolset->CompleteAll();

			TestEqual(TEXT("Discard calls"), Log.DiscardCalls, 1);
			TestEqual(TEXT("Keep calls"), Log.KeepCalls, 0);
			TestEqual(TEXT("Recordings destroyed while open"), Log.DestroyedWhileOpen, 0);
			TestTrue(TEXT("The request retired"), Session->RequestState.ActiveRequests.IsEmpty());
		});
	});
}

#endif
