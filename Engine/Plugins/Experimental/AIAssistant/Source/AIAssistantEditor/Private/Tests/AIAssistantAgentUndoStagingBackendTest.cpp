// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Components/SceneComponent.h"
#include "Containers/Array.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "Editor/TransBuffer.h"
#include "Editor/Transactor.h"
#include "Internationalization/Text.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Guid.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include "AsyncFunctionResultEditor/TransactionBufferOverride.h"

#include "ToolsetRegistry/AgentUndoRecorder.h"
#include "AIAssistantAgentUndoStagingBackend.h"
#include "Tests/AIAssistantStagingBackendTestObject.h"
#include "Tests/AIAssistantTestFlags.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::AIAssistant
{
	// Inner backend that records its lifecycle calls; scopes report into the
	// backend so counts survive scope destruction.
	class FRecordingInnerBackend final : public IAgentStagingBackend
	{
	public:
		class FRecordingScope final : public IToolCallScope
		{
		public:
			explicit FRecordingScope(FRecordingInnerBackend& InBackend)
				: Backend(InBackend)
			{
			}

			virtual void Complete() override
			{
				++Backend.CompleteCount;
			}

			virtual FString Abort() override
			{
				++Backend.AbortCount;
				return Backend.AbortNote;
			}

		private:
			FRecordingInnerBackend& Backend;
		};

		virtual FName GetBackendName() const override
		{
			return FName(TEXT("RecordingInner"));
		}

		virtual TValueOrError<TUniquePtr<IToolCallScope>, FString> BeginToolCall(
			const FString& ToolCallName,
			const TOptional<FString>& ToolCallId,
			const FString& ConversationId) override
		{
			++BeginCount;
			if (bFailBegin)
			{
				return MakeError(FString(TEXT("inner backend rejected the call")));
			}
			return MakeValue(TUniquePtr<IToolCallScope>(MakeUnique<FRecordingScope>(*this)));
		}

		virtual FPendingFileDecisionResult OnPendingFileDecision(
			const FOnPendingFileDecisionOptions& Options) override
		{
			++PendingFileDecisionCount;
			return DecisionResult;
		}

		virtual void SetOnUpdatePendingFileList(
			FOnUpdatePendingFileList InOnUpdatePendingFileList) override
		{
			OnUpdatePendingFileList = MoveTemp(InOnUpdatePendingFileList);
		}

		virtual TArray<FPendingFileMetadata> GetPendingFiles(
			const FString& ConversationId) const override
		{
			return PendingFiles;
		}

		virtual void Reset() override
		{
			++ResetCount;
		}

		// Emit an update for a conversation, as a live backend would on a
		// staging event.
		void EmitUpdate(const FString& ConversationId)
		{
			if (OnUpdatePendingFileList)
			{
				FUpdatePendingFileListOptions Options;
				Options.ConversationId.Emplace(MakeConversationId(ConversationId));
				Options.Files = PendingFiles;
				OnUpdatePendingFileList(MoveTemp(Options));
			}
		}

		bool bFailBegin = false;
		int32 BeginCount = 0;
		int32 CompleteCount = 0;
		int32 AbortCount = 0;
		// What this backend's scopes tell the agent when aborted.
		FString AbortNote;
		int32 PendingFileDecisionCount = 0;
		// What this backend returns for a pending file decision.
		FPendingFileDecisionResult DecisionResult;
		int32 ResetCount = 0;
		TArray<FPendingFileMetadata> PendingFiles;
		FOnUpdatePendingFileList OnUpdatePendingFileList;
	};

	class FAgentUndoStagingBackendTestAccessor
	{
	public:
		static void RecordPackageCreated(
			FAgentUndoStagingBackend& Backend, UPackage& Package)
		{
			Backend.RecordPackageCreatedByAgent(Package);
		}

		// Drives the pre-save hook directly; saving for real would write to disk,
		// and the hook only reads the package and the context.
		static void PackagePreSave(FAgentUndoStagingBackend& Backend, UPackage& Package)
		{
			FObjectSaveContextData SaveData;
			Backend.HandlePackagePreSave(&Package, FObjectPreSaveContext(SaveData));
		}

		static bool IsPackageMarkedCreated(
			const FAgentUndoStagingBackend& Backend, const FString& LongPackageName)
		{
			return Backend.WasPackageCreatedByAgent(LongPackageName);
		}

		// Stands in for the revision control provider: the named packages are
		// opened in a changelist, and every other package is tracked but not
		// opened.
		static void SetOpenedPackages(
			FAgentUndoStagingBackend& Backend, TSet<FString> OpenedPackageNames)
		{
			Backend.RevisionControlStateQuery =
				[OpenedPackageNames = MoveTemp(OpenedPackageNames)](const FString& LongPackageName)
				{
					return OpenedPackageNames.Contains(LongPackageName)
						? FAgentUndoStagingBackend::ERevisionControlState::Opened
						: FAgentUndoStagingBackend::ERevisionControlState::NotOpened;
				};
		}

		// Stands in for a provider that reports one state for every package.
		static void SetAllPackagesState(
			FAgentUndoStagingBackend& Backend,
			FAgentUndoStagingBackend::ERevisionControlState State)
		{
			Backend.RevisionControlStateQuery = [State](const FString&)
				{
					return State;
				};
		}

		// Drives the provider's state-changed notification directly.
		static void RevisionControlStateChanged(FAgentUndoStagingBackend& Backend)
		{
			Backend.HandleRevisionControlStateChanged();
		}

		// Stands in for the provider's status refresh: OnRequest receives each
		// request's package names and the callback that completes it.
		static void SetRefreshRequest(
			FAgentUndoStagingBackend& Backend,
			TFunction<void(const TArray<FString>&, TFunction<void()>)> OnRequest)
		{
			Backend.RevisionControlRefreshRequest =
				[OnRequest = MoveTemp(OnRequest)](
					const TArray<FString>& LongPackageNames, TFunction<void()> OnRefreshed)
				{
					OnRequest(LongPackageNames, MoveTemp(OnRefreshed));
					return true;
				};
		}

		// Moves past the frame a refresh completed in, as the next editor tick does.
		static void EndFrame(FAgentUndoStagingBackend& Backend)
		{
			Backend.RevisionControlRefreshCompletedFrame.Reset();
		}

		using ERevisionControlState = FAgentUndoStagingBackend::ERevisionControlState;
		using FRevisionControlFileStatus = FAgentUndoStagingBackend::FRevisionControlFileStatus;

		static ERevisionControlState Classify(const FRevisionControlFileStatus& Status)
		{
			return FAgentUndoStagingBackend::ClassifyRevisionControlState(Status);
		}
	};

	BEGIN_DEFINE_SPEC(
		FAIAssistantAgentUndoStagingBackendSpec,
		"AIAssistant.Assistant.AgentUndoStagingBackend",
		AIAssistantTest::Flags)
		TSharedPtr<FRecordingInnerBackend> Inner;
		TSharedPtr<ToolsetRegistry::FAgentUndoRecorder> Recorder;
		TSharedPtr<FAgentUndoStagingBackend> Backend;
		TStrongObjectPtr<UAIAssistantStagingBackendTestObject> Object;
		TStrongObjectPtr<UPackage> Package;
		TStrongObjectPtr<UAIAssistantStagingBackendTestObject> PackagedObject;
		TArray<FUpdatePendingFileListOptions> ReceivedUpdates;

		// Package names of each status refresh the backend asked for, in order.
		TArray<TArray<FString>> RefreshRequests;

		// Completions of the refreshes in RefreshRequests not yet completed.
		TArray<TFunction<void()>> PendingRefreshes;

		static constexpr const TCHAR* ConversationId = TEXT("conv-1");
		static constexpr const TCHAR* PackageName = TEXT("/Temp/AgentUndoBackendSpec");

		// A conversation of another host sharing the recorder, as the MCP server's is.
		static constexpr const TCHAR* OtherConversationId = TEXT("mcp");

		// Opens a call of OtherConversationId straight on the shared recorder, as another
		// host does, asserting success.
		bool BeginOtherConversationCall(const FString& CallId)
		{
			return TestTrue(TEXT("OtherConversationCallOpened"), Recorder->BeginToolCall(
				CallId, OtherConversationId, TEXT("other-tool")).HasValue());
		}

		// Commits an edit of the test object for OtherConversationId, asserting success.
		bool CommitOtherConversationMutation()
		{
			const FString CallId = TEXT("other-conversation-call");
			if (!BeginOtherConversationCall(CallId))
			{
				return false;
			}
			{
				const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
					Recorder->GetCaptureBuffer(CallId).Get());
				Object->Modify();
				Object->IntValue = 42;
			}
			Recorder->FinalizeToolCall(CallId);
			return TestEqual(TEXT("OtherConversationEntryQueued"),
				Recorder->GetEntryCount(OtherConversationId), 1);
		}

		// Begin a tool call, asserting success.
		TUniquePtr<IToolCallScope> BeginToolCall(const FString& ToolCallId = TEXT("call-1"))
		{
			TValueOrError<TUniquePtr<IToolCallScope>, FString> Result =
				Backend->BeginToolCall(
					TEXT("test-tool"), TOptional<FString>(ToolCallId), ConversationId);
			if (!TestTrue(TEXT("BeginToolCallSucceeded"), Result.HasValue()))
			{
				return nullptr;
			}
			return Result.StealValue();
		}

		// Install a call's buffer for the length of one edit, as the code running
		// a tool call's span does. The scope names the buffer; it does not
		// install it.
		void EditInSpan(const IToolCallScope& Scope, TFunctionRef<void()> Edit)
		{
			const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
				Scope.GetCaptureBuffer().Get());
			Edit();
		}

		// Route the backend's pending-file-list updates into ReceivedUpdates.
		void CaptureUpdates()
		{
			ReceivedUpdates.Reset();
			Backend->SetOnUpdatePendingFileList(
				[this](FUpdatePendingFileListOptions Options)
				{
					ReceivedUpdates.Add(MoveTemp(Options));
				});
		}

		// Route the backend's status refresh requests into RefreshRequests.
		void CaptureRefreshRequests()
		{
			FAgentUndoStagingBackendTestAccessor::SetRefreshRequest(*Backend,
				[this](const TArray<FString>& LongPackageNames, TFunction<void()> OnRefreshed)
				{
					RefreshRequests.Add(LongPackageNames);
					PendingRefreshes.Add(MoveTemp(OnRefreshed));
				});
		}

		// Complete the oldest refresh still pending, as the provider does once
		// its cache holds the fresh states.
		void CompleteRefresh()
		{
			if (!TestFalse(TEXT("RefreshPending"), PendingRefreshes.IsEmpty()))
			{
				return;
			}
			TFunction<void()> OnRefreshed = MoveTemp(PendingRefreshes[0]);
			PendingRefreshes.RemoveAt(0);
			OnRefreshed();
		}

		// Complete every refresh still pending and move past the frame they
		// completed in, so a spec starts with no request in flight.
		void SettleRefreshes()
		{
			while (!PendingRefreshes.IsEmpty())
			{
				CompleteRefresh();
			}
			FAgentUndoStagingBackendTestAccessor::EndFrame(*Backend);
			RefreshRequests.Reset();
		}

		// Begin a tool call that modifies the packaged object, then commit it.
		bool CommitPackagedObjectMutation()
		{
			TUniquePtr<IToolCallScope> Scope = BeginToolCall();
			if (!Scope)
			{
				return false;
			}
			EditInSpan(*Scope, [this]
			{
				PackagedObject->Modify();
				PackagedObject->IntValue = 42;
			});
			Scope->Complete();
			return true;
		}

		// Whether any reported file's display name refers to the test package.
		static bool ContainsPackageFile(const TArray<FPendingFileMetadata>& Files)
		{
			return Files.ContainsByPredicate([](const FPendingFileMetadata& File)
				{
					return File.DisplayName.Contains(TEXT("AgentUndoBackendSpec"));
				});
		}
	// The editor's own transaction buffer, so a spec can tell whether a capture
	// window's redirect is installed and whether it was put back.
	UTransactor* OriginalTransBuffer = nullptr;
	// What GEditor->Trans held before the spec put ScratchTransBuffer in its place.
	UTransactor* EditorsOwnTransBuffer = nullptr;
	// Stands in for the editor's own buffer during each spec. An editor reset inside a
	// call's span is passed on to the editor's buffer, and on the real one it would clear
	// the user's undo history.
	TStrongObjectPtr<UTransBuffer> ScratchTransBuffer;
	END_DEFINE_SPEC(FAIAssistantAgentUndoStagingBackendSpec)

	void FAIAssistantAgentUndoStagingBackendSpec::Define()
	{
		BeforeEach([this]
		{
			EditorsOwnTransBuffer = GEditor ? GEditor->Trans.Get() : nullptr;
			if (GEditor)
			{
				ScratchTransBuffer.Reset(NewObject<UTransBuffer>());
				ScratchTransBuffer->Initialize(16 * 1024 * 1024);
				GEditor->Trans = ScratchTransBuffer.Get();
			}
			OriginalTransBuffer = GEditor ? GEditor->Trans.Get() : nullptr;
			Inner = MakeShared<FRecordingInnerBackend>();
			Recorder = MakeShared<ToolsetRegistry::FAgentUndoRecorder>();
			Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), Inner);
			Object.Reset(NewObject<UAIAssistantStagingBackendTestObject>(GetTransientPackage()));
			Object->SetFlags(RF_Transactional);
			Object->IntValue = 1;
			Package.Reset(CreatePackage(PackageName));
			PackagedObject.Reset(NewObject<UAIAssistantStagingBackendTestObject>(
				Package.Get(), NAME_None, RF_Transactional));
			PackagedObject->IntValue = 1;
		});

		AfterEach([this]
		{
			ReceivedUpdates.Reset();
			RefreshRequests.Reset();
			PendingRefreshes.Reset();
			Backend.Reset();
			Recorder.Reset();
			Inner.Reset();
			Object.Reset();
			PackagedObject.Reset();
			Package.Reset();
			TestTrue(TEXT("NoOverrideLeaked"), GEditor && GEditor->Trans == OriginalTransBuffer);
			if (GEditor && ScratchTransBuffer)
			{
				GEditor->Trans = EditorsOwnTransBuffer;
			}
			ScratchTransBuffer.Reset();
		});

		It(TEXT("commits the window and completes the inner scope on Complete"), [this]
		{
			TUniquePtr<IToolCallScope> Scope = BeginToolCall();
			if (!Scope) return;
			EditInSpan(*Scope, [this]
			{
				Object->Modify();
				Object->IntValue = 42;
			});

			Scope->Complete();

			(void)TestEqual(TEXT("InnerComplete"), Inner->CompleteCount, 1);
			(void)TestEqual(TEXT("InnerAbort"), Inner->AbortCount, 0);
			(void)TestEqual(TEXT("ChangeKept"), Object->IntValue, 42);
			(void)TestEqual(
				TEXT("EntryQueued"),
				Backend->GetUndoRecorder().GetEntryCount(ConversationId), 1);
		});

		It(TEXT("rolls back and aborts the inner scope on Abort"), [this]
		{
			TUniquePtr<IToolCallScope> Scope = BeginToolCall();
			if (!Scope) return;
			EditInSpan(*Scope, [this]
			{
				Object->Modify();
				Object->IntValue = 42;
			});

			const FString Note = Scope->Abort();

			(void)TestEqual(TEXT("InnerAbort"), Inner->AbortCount, 1);
			(void)TestEqual(TEXT("InnerComplete"), Inner->CompleteCount, 0);
			(void)TestEqual(TEXT("ChangeRolledBack"), Object->IntValue, 1);
			(void)TestEqual(
				TEXT("NothingQueued"),
				Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
			TestTrue(TEXT("NoteCountsTheUndoneChange"), Note.Contains(TEXT("1 of 1")));
		});

		It(TEXT("discards the window without rollback when the scope is destroyed"), [this]
		{
			TUniquePtr<IToolCallScope> Scope = BeginToolCall();
			if (!Scope) return;
			EditInSpan(*Scope, [this]
			{
				Object->Modify();
				Object->IntValue = 42;
			});

			Scope.Reset();

			(void)TestEqual(TEXT("ChangeKept"), Object->IntValue, 42);
			(void)TestEqual(
				TEXT("NothingQueued"),
				Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
			(void)TestFalse(
				TEXT("WindowClosed"), Backend->GetUndoRecorder().IsToolCallOpen(TEXT("call-1")));
		});

		It(TEXT("propagates inner Begin errors and discards the capture"), [this]
		{
			Inner->bFailBegin = true;

			TValueOrError<TUniquePtr<IToolCallScope>, FString> Result =
				Backend->BeginToolCall(
					TEXT("test-tool"), TOptional<FString>(TEXT("call-1")), ConversationId);

			(void)TestTrue(TEXT("BeginFailed"), Result.HasError());
			(void)TestFalse(
				TEXT("CaptureClosed"), Backend->GetUndoRecorder().IsToolCallOpen(TEXT("call-1")));
			(void)TestTrue(
				TEXT("EditorBufferUntouched"), GEditor && GEditor->Trans == OriginalTransBuffer);
		});

		It(TEXT("gives a tool call that overlaps another its own capture"), [this]
		{
			TUniquePtr<IToolCallScope> FirstScope = BeginToolCall(TEXT("call-1"));
			if (!FirstScope) return;
			TUniquePtr<IToolCallScope> SecondScope = BeginToolCall(TEXT("call-2"));
			if (!SecondScope) return;

			(void)TestTrue(
				TEXT("FirstCapturing"),
				Backend->GetUndoRecorder().IsToolCallOpen(TEXT("call-1")));
			(void)TestTrue(
				TEXT("SecondCapturing"),
				Backend->GetUndoRecorder().IsToolCallOpen(TEXT("call-2")));
			(void)TestNotEqual(
				TEXT("SeparateBuffers"),
				FirstScope->GetCaptureBuffer().Get(),
				SecondScope->GetCaptureBuffer().Get());

			const FString Note = SecondScope->Abort();

			(void)TestEqual(TEXT("InnerAbort"), Inner->AbortCount, 1);
			(void)TestTrue(
				TEXT("FirstStillCapturing"),
				Backend->GetUndoRecorder().IsToolCallOpen(TEXT("call-1")));
			(void)TestFalse(
				TEXT("SecondClosed"),
				Backend->GetUndoRecorder().IsToolCallOpen(TEXT("call-2")));
			TestTrue(TEXT("NothingToRollBack"), Note.IsEmpty());
		});

		It(TEXT("does not emit pending-file updates while being destroyed"), [this]
		{
			CaptureUpdates();
			if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;
			ReceivedUpdates.Reset();

			Backend.Reset();

			(void)TestTrue(TEXT("NoUpdateDuringDestruction"), ReceivedUpdates.IsEmpty());
		});

		It(TEXT("works without an inner backend"), [this]
		{
			Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), nullptr);

			TUniquePtr<IToolCallScope> Scope = BeginToolCall();
			if (!Scope) return;
			EditInSpan(*Scope, [this]
			{
				Object->Modify();
				Object->IntValue = 42;
			});

			const FString Note = Scope->Abort();

			(void)TestEqual(TEXT("ChangeRolledBack"), Object->IntValue, 1);
			TestTrue(TEXT("NoteCountsTheUndoneChange"), Note.Contains(TEXT("1 of 1")));
		});

		Describe(TEXT("rollback note"), [this]
		{
			It(TEXT("tells the agent how many changes it undid and which objects it destroyed"),
				[this]
			{
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				UAIAssistantStagingBackendTestObject* Created = nullptr;
				EditInSpan(*Scope, [this, &Created]
				{
					Object->Modify();
					Object->IntValue = 42;
					Created = NewObject<UAIAssistantStagingBackendTestObject>(
						Package.Get(), NAME_None, RF_Transactional);
				});
				if (!TestNotNull(TEXT("Created"), Created) || !Created)
				{
					return;
				}
				const FString CreatedPath = Created->GetPathName();

				const FString Note = Scope->Abort();

				TestTrue(TEXT("CountsWhatWasUndone"), Note.Contains(TEXT("2 of 2")));
				TestTrue(TEXT("NamesTheDestroyedObject"), Note.Contains(CreatedPath));
			});

			It(TEXT("names a created object by the path it had when it was destroyed"), [this]
			{
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				UAIAssistantStagingBackendTestObject* Created = nullptr;
				EditInSpan(*Scope, [this, &Created]
				{
					Created = NewObject<UAIAssistantStagingBackendTestObject>(
						Package.Get(), TEXT("NamedAtCreation"), RF_Transactional);
				});
				if (!TestNotNull(TEXT("Created"), Created) || !Created)
				{
					return;
				}
				const FString PathAtCreation = Created->GetPathName();
				EditInSpan(*Scope, [Created]
				{
					Created->Rename(TEXT("RenamedByTheCall"));
				});
				const FString PathWhenDestroyed = Created->GetPathName();

				const FString Note = Scope->Abort();

				TestTrue(TEXT("NamesTheCurrentPath"), Note.Contains(PathWhenDestroyed));
				TestFalse(TEXT("OmitsThePathAtCreation"), Note.Contains(PathAtCreation));
			});

			It(TEXT("frees the names only of created objects moved out of their outer"), [this]
			{
				// A destroyed component, like a destroyed actor, keeps its name in its
				// outer until garbage collection takes it.
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				UAIAssistantStagingBackendTestObject* CreatedObject = nullptr;
				USceneComponent* CreatedComponent = nullptr;
				EditInSpan(*Scope, [this, &CreatedObject, &CreatedComponent]
				{
					CreatedObject = NewObject<UAIAssistantStagingBackendTestObject>(
						Package.Get(), NAME_None, RF_Transactional);
					CreatedComponent = NewObject<USceneComponent>(
						Package.Get(), NAME_None, RF_Transactional);
				});
				if (!TestNotNull(TEXT("CreatedObject"), CreatedObject)
					|| !TestNotNull(TEXT("CreatedComponent"), CreatedComponent)
					|| !CreatedObject
					|| !CreatedComponent)
				{
					return;
				}
				const FString ObjectPath = CreatedObject->GetPathName();
				const FString ComponentPath = CreatedComponent->GetPathName();

				const FString Note = Scope->Abort();

				TestTrue(
					TEXT("ObjectNameFree"),
					Note.Contains(TEXT("free to use again: ") + ObjectPath));
				TestTrue(
					TEXT("ComponentNameTaken"),
					Note.Contains(TEXT("until garbage collection: ") + ComponentPath));
				TestFalse(
					TEXT("ComponentNameNotClaimedFree"),
					Note.Contains(TEXT("free to use again: ") + ComponentPath));
			});

			It(TEXT("names only the created objects the agent can refer to on their own"), [this]
			{
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				const FString CreatedPackageName = FString::Printf(
					TEXT("/Temp/AgentUndoBackendSpecCreatedPackage_%s"),
					*FGuid::NewGuid().ToString());
				UAIAssistantStagingBackendTestObject* Standalone = nullptr;
				UAIAssistantStagingBackendTestObject* Nested = nullptr;
				UAIAssistantStagingBackendTestObject* InTransientPackage = nullptr;
				UPackage* CreatedPackage = nullptr;
				EditInSpan(*Scope,
					[this, &CreatedPackageName, &Standalone, &Nested, &InTransientPackage,
						&CreatedPackage]
				{
					Standalone = NewObject<UAIAssistantStagingBackendTestObject>(
						Package.Get(), TEXT("StandaloneCreation"), RF_Transactional);
					Nested = NewObject<UAIAssistantStagingBackendTestObject>(
						Standalone, TEXT("NestedCreation"), RF_Transactional);
					InTransientPackage = NewObject<UAIAssistantStagingBackendTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);
					CreatedPackage = CreatePackage(*CreatedPackageName);
					// As dirtying it inside a transaction does, which is what makes a
					// call record a package it created.
					CreatedPackage->SetFlags(RF_Transactional);
				});
				if (!TestNotNull(TEXT("Standalone"), Standalone)
					|| !TestNotNull(TEXT("Nested"), Nested)
					|| !TestNotNull(TEXT("InTransientPackage"), InTransientPackage)
					|| !TestNotNull(TEXT("CreatedPackage"), CreatedPackage)
					|| !Standalone
					|| !Nested
					|| !InTransientPackage
					|| !CreatedPackage)
				{
					return;
				}
				const FString StandalonePath = Standalone->GetPathName();
				const FString NestedPath = Nested->GetPathName();
				const FString TransientPath = InTransientPackage->GetPathName();

				const FString Note = Scope->Abort();

				TestTrue(TEXT("NamesTheStandaloneCreation"), Note.Contains(StandalonePath));
				TestFalse(TEXT("OmitsWhatGoesWithItsOuter"), Note.Contains(NestedPath));
				TestFalse(TEXT("OmitsTheTransientPackage"), Note.Contains(TransientPath));
				TestFalse(TEXT("OmitsTheCreatedPackage"), Note.Contains(CreatedPackageName));
			});

			It(TEXT("counts the changes an editor reset during the call kept"), [this]
			{
				AddExpectedError(
					TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains,
					1);
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				EditInSpan(*Scope, [this, &Scope]
				{
					Object->Modify();
					Object->IntValue = 42;
					if (UTransactor* CaptureBuffer = Scope->GetCaptureBuffer().Get())
					{
						CaptureBuffer->Reset(
							FText::FromString(TEXT("AgentUndoStagingBackendSpec")));
					}
				});
				EditInSpan(*Scope, [this]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 42;
				});

				const FString Note = Scope->Abort();

				TestTrue(TEXT("CountsTheKeptChange"), Note.Contains(TEXT("1 of 2")));
				TestTrue(
					TEXT("NamesTheKeptObject"),
					Note.Contains(TEXT("not rolled back: ") + Object->GetPathName()));
				TestEqual(TEXT("KeptValue"), Object->IntValue, 42);
				TestEqual(TEXT("RolledBackValue"), PackagedObject->IntValue, 1);
			});

			It(TEXT("warns that changes after an editor reset may not have been tracked"), [this]
			{
				AddExpectedError(
					TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains,
					1);
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				EditInSpan(*Scope, [this, &Scope]
				{
					if (UTransactor* CaptureBuffer = Scope->GetCaptureBuffer().Get())
					{
						CaptureBuffer->Reset(
							FText::FromString(TEXT("AgentUndoStagingBackendSpec")));
					}
					Object->Modify();
					Object->IntValue = 42;
				});

				const FString Note = Scope->Abort();

				TestTrue(TEXT("Warned"), Note.Contains(TEXT("may not have been tracked")));
				TestFalse(TEXT("ClaimsARollback"), Note.Contains(TEXT("rolled back its changes")));
				TestEqual(TEXT("UntrackedValueKept"), Object->IntValue, 42);
			});

			It(TEXT("says nothing was rolled back once the editor discarded the call's capture"),
				[this]
			{
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				EditInSpan(*Scope, [this]
				{
					Object->Modify();
					Object->IntValue = 42;
				});
				Backend->GetUndoRecorder().DropAll(TEXT("the map is changing"));

				const FString Note = Scope->Abort();

				TestTrue(
					TEXT("SaysWhy"),
					Note.Contains(TEXT("discarded the call's undo records first "
						"(the map is changing)")));
				TestFalse(TEXT("ClaimsARollback"), Note.Contains(TEXT("rolled back its changes")));
				TestTrue(
					TEXT("NamesTheObject"),
					Note.Contains(TEXT("not rolled back: ") + Object->GetPathName()));
				TestEqual(TEXT("ValueKept"), Object->IntValue, 42);
			});

			It(TEXT("explains a discarded capture even when the call had recorded nothing"), [this]
			{
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				Backend->GetUndoRecorder().DropAll(TEXT("the map is changing"));

				const FString Note = Scope->Abort();

				TestTrue(
					TEXT("SaysWhy"),
					Note.Contains(TEXT("discarded the call's undo records first "
						"(the map is changing)")));
			});

			It(TEXT("names a change it did not roll back and why"), [this]
			{
				TUniquePtr<IToolCallScope> FirstScope = BeginToolCall(TEXT("call-1"));
				TUniquePtr<IToolCallScope> SecondScope = BeginToolCall(TEXT("call-2"));
				if (!FirstScope || !SecondScope)
				{
					return;
				}
				// Already dirty, so neither call records the package itself.
				Package->SetDirtyFlag(true);
				EditInSpan(*FirstScope, [this]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 10;
					Object->Modify();
					Object->IntValue = 10;
				});
				EditInSpan(*SecondScope, [this]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 20;
					Object->Modify();
					Object->IntValue = 20;
				});

				// The second call still holds the objects, so the first one's
				// rollback has to leave them as they are.
				const FString Note = FirstScope->Abort();
				SecondScope->Complete();
				Package->SetDirtyFlag(false);

				TestTrue(TEXT("CountsWhatWasUndone"), Note.Contains(TEXT("0 of 2")));
				TestTrue(
					TEXT("NamesTheObjectNotRolledBack"),
					Note.Contains(TEXT("not rolled back: ") + PackagedObject->GetPathName()));
				TestTrue(
					TEXT("SaysWhy"), Note.Contains(TEXT("(a later tool call changed it too)")));
				TestFalse(
					TEXT("OmitsTheTransientPackage"), Note.Contains(Object->GetPathName()));
			});

			It(TEXT("leaves out a change it did not roll back inside an object the call created"),
				[this]
			{
				TUniquePtr<IToolCallScope> FirstScope = BeginToolCall(TEXT("call-1"));
				TUniquePtr<IToolCallScope> SecondScope = BeginToolCall(TEXT("call-2"));
				if (!FirstScope || !SecondScope)
				{
					return;
				}
				const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
				const FString CreatedName = TEXT("OuterTheCallCreated_") + Suffix;
				const FString NestedName = TEXT("NestedObject_") + Suffix;
				UAIAssistantStagingBackendTestObject* Created = nullptr;
				UAIAssistantStagingBackendTestObject* Nested = nullptr;
				EditInSpan(*FirstScope, [this, &CreatedName, &NestedName, &Created, &Nested]
				{
					Created = NewObject<UAIAssistantStagingBackendTestObject>(
						Package.Get(), *CreatedName, RF_Transactional);
					Nested = NewObject<UAIAssistantStagingBackendTestObject>(
						Created, *NestedName, RF_Transactional);
				});
				if (!TestNotNull(TEXT("Created"), Created)
					|| !TestNotNull(TEXT("Nested"), Nested)
					|| !Created
					|| !Nested)
				{
					return;
				}
				EditInSpan(*SecondScope, [&Nested]
				{
					Nested->Modify();
					Nested->IntValue = 20;
				});

				const FString Note = FirstScope->Abort();
				SecondScope->Complete();
				Package->SetDirtyFlag(false);

				TestTrue(TEXT("NamesTheCreatedOuter"), Note.Contains(CreatedName));
				TestFalse(TEXT("OmitsWhatIsInsideIt"), Note.Contains(NestedName));
			});

			It(TEXT("is empty when the call changed nothing"), [this]
			{
				Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), nullptr);
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}

				TestTrue(TEXT("NoNote"), Scope->Abort().IsEmpty());
			});

			It(TEXT("is empty when the call only saved objects it left unchanged"), [this]
			{
				Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), nullptr);
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				const bool bPackageWasDirty = Package->IsDirty();
				Package->SetDirtyFlag(false);
				EditInSpan(*Scope, [this]
				{
					Object->Modify();
					PackagedObject->Modify();
				});

				const FString Note = Scope->Abort();
				Package->SetDirtyFlag(bPackageWasDirty);

				TestTrue(TEXT("NoNote"), Note.IsEmpty());
			});

			It(TEXT("counts only the objects the call changed among those it saved"), [this]
			{
				Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), nullptr);
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				const bool bPackageWasDirty = Package->IsDirty();
				Package->SetDirtyFlag(false);
				EditInSpan(*Scope, [this]
				{
					Object->Modify();
					Object->IntValue = 42;
					PackagedObject->Modify();
				});

				const FString Note = Scope->Abort();
				Package->SetDirtyFlag(bPackageWasDirty);

				TestTrue(TEXT("CountsTheOneChange"), Note.Contains(TEXT("1 of 1")));
				TestEqual(TEXT("ChangeRolledBack"), Object->IntValue, 1);
			});

			It(TEXT("tells the agent nothing was rolled back when the call ran without capture"),
				[this]
			{
				AddExpectedMessage(TEXT("capture unavailable"),
					EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
				// An open editor transaction is one reason a call cannot capture; the tool
				// still runs, and what it changes stays changed.
				GEditor->BeginTransaction(FText::FromString(TEXT("AgentUndoStagingBackendSpec")));
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				Object->Modify();
				Object->IntValue = 42;
				GEditor->EndTransaction();
				if (!Scope)
				{
					return;
				}

				const FString Note = Scope->Abort();

				TestTrue(TEXT("SaysWhy"), Note.Contains(TEXT("could not track its changes")));
				TestTrue(TEXT("SaysNothingWasRolledBack"),
					Note.Contains(TEXT("none of them were rolled back")));
				TestEqual(TEXT("ValueKept"), Object->IntValue, 42);
			});

			It(TEXT("passes on the wrapped backend's note"), [this]
			{
				Inner->AbortNote = TEXT("The sandbox reverted 1 file.");
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}

				TestTrue(
					TEXT("InnerNoteIncluded"),
					Scope->Abort().Contains(TEXT("The sandbox reverted 1 file.")));
			});
		});

		It(TEXT("drops queues and forwards Reset"), [this]
		{
			TUniquePtr<IToolCallScope> Scope = BeginToolCall();
			if (!Scope) return;
			EditInSpan(*Scope, [this]
			{
				Object->Modify();
				Object->IntValue = 42;
			});
			Scope->Complete();

			Backend->Reset();

			(void)TestEqual(TEXT("InnerReset"), Inner->ResetCount, 1);
			(void)TestEqual(
				TEXT("QueueDropped"),
				Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
		});

		It(TEXT("leaves another conversation's entries and calls in place on Reset"), [this]
		{
			if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())
				|| !CommitOtherConversationMutation())
			{
				return;
			}
			const FString OpenCallId = TEXT("other-conversation-open-call");
			if (!BeginOtherConversationCall(OpenCallId))
			{
				return;
			}
			if (!TestEqual(TEXT("OwnEntryQueued"), Recorder->GetEntryCount(ConversationId), 1))
			{
				return;
			}

			Backend->Reset();

			TestEqual(TEXT("OwnEntryDropped"), Recorder->GetEntryCount(ConversationId), 0);
			TestEqual(TEXT("OtherEntryKept"), Recorder->GetEntryCount(OtherConversationId), 1);
			TestTrue(TEXT("OtherCallOpen"), Recorder->IsToolCallOpen(OpenCallId));
			Recorder->DiscardToolCall(OpenCallId);
		});

		It(TEXT("forgets only its own conversations when destroyed"), [this]
		{
			if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())
				|| !CommitOtherConversationMutation())
			{
				return;
			}
			TUniquePtr<IToolCallScope> OpenScope = BeginToolCall(TEXT("call-2"));
			if (!OpenScope)
			{
				return;
			}
			if (!TestEqual(TEXT("OwnEntryQueued"), Recorder->GetEntryCount(ConversationId), 1))
			{
				return;
			}

			Backend.Reset();

			TestEqual(TEXT("OwnEntryDropped"), Recorder->GetEntryCount(ConversationId), 0);
			TestFalse(TEXT("OwnCallClosed"), Recorder->IsToolCallOpen(TEXT("call-2")));
			TestEqual(TEXT("OtherEntryKept"), Recorder->GetEntryCount(OtherConversationId), 1);
		});

		It(TEXT("emits no pending-file update for another conversation's entries"), [this]
		{
			CaptureUpdates();

			if (!CommitOtherConversationMutation())
			{
				return;
			}

			TestTrue(TEXT("NoUpdate"), ReceivedUpdates.IsEmpty());
		});

		It(TEXT("forwards pending file decisions to the inner backend"), [this]
		{
			FOnPendingFileDecisionOptions Options;
			Backend->OnPendingFileDecision(Options);
			(void)TestEqual(TEXT("InnerDecision"), Inner->PendingFileDecisionCount, 1);
		});

		Describe(TEXT("GetCaptureBuffer"), [this]
		{
			It(TEXT("names the buffer the call's edits are captured into"), [this]
			{
				// A tool call that resumes on a later tick reinstalls the
				// redirect for each step, and this is where it gets the buffer
				// to reinstall. Without it the steps run uncaptured.
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!TestTrue(TEXT("ScopeCreated"), Scope.IsValid()))
				{
					return;
				}

				TestTrue(TEXT("BufferNamed"), Scope->GetCaptureBuffer().IsValid());
				TestEqual(
					TEXT("IsTheManagersBuffer"),
					Scope->GetCaptureBuffer().Get(),
					Backend->GetUndoRecorder().GetCaptureBuffer(TEXT("call-1")).Get());

				Scope->Complete();
			});

			It(TEXT("never names a later call's buffer in place of its own"), [this]
			{
				// The scope can outlive its window, so it must answer for the
				// call it belongs to rather than for whichever window is open.
				TUniquePtr<IToolCallScope> FirstScope = BeginToolCall();
				if (!TestTrue(TEXT("FirstScope"), FirstScope.IsValid()))
				{
					return;
				}
				FirstScope->Complete();

				TUniquePtr<IToolCallScope> SecondScope = BeginToolCall();
				if (!TestTrue(TEXT("SecondScope"), SecondScope.IsValid()))
				{
					return;
				}

				TestFalse(
					TEXT("FirstBufferDead"), FirstScope->GetCaptureBuffer().IsValid());
				TestTrue(
					TEXT("SecondBufferLive"), SecondScope->GetCaptureBuffer().IsValid());

				SecondScope->Complete();
			});

			It(TEXT("names nothing once the call has completed"), [this]
			{
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!TestTrue(TEXT("ScopeCreated"), Scope.IsValid()))
				{
					return;
				}
				Scope->Complete();

				TestFalse(TEXT("NoBuffer"), Scope->GetCaptureBuffer().IsValid());
			});
		});

		Describe(TEXT("pending file list"), [this]
		{
			It(TEXT("emits the touched packages when a tool call commits"), [this]
			{
				CaptureUpdates();
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;

				if (!TestTrue(TEXT("UpdateEmitted"), !ReceivedUpdates.IsEmpty())) return;
				const FUpdatePendingFileListOptions& Update = ReceivedUpdates.Last();
				(void)TestTrue(
					TEXT("ConversationIdSet"), Update.ConversationId.IsSet());
				if (Update.ConversationId.IsSet())
				{
					(void)TestEqual(
						TEXT("ConversationId"),
						Update.ConversationId->Id, FString(ConversationId));
				}
				(void)TestTrue(TEXT("PackageListed"), ContainsPackageFile(Update.Files));
			});

			It(TEXT("reports touched packages through GetPendingFiles"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;

				TArray<FPendingFileMetadata> Files =
					Backend->GetPendingFiles(ConversationId);

				(void)TestTrue(TEXT("PackageListed"), ContainsPackageFile(Files));
			});

			It(TEXT("merges inner backend files into GetPendingFiles"), [this]
			{
				FPendingFileMetadata& InnerFile = Inner->PendingFiles.AddDefaulted_GetRef();
				InnerFile.DisplayName = TEXT("InnerFile.uasset");
				InnerFile.FullPath = TEXT("C:/Fake/InnerFile.uasset");
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;

				TArray<FPendingFileMetadata> Files =
					Backend->GetPendingFiles(ConversationId);

				(void)TestTrue(
					TEXT("InnerFileListed"),
					Files.ContainsByPredicate([](const FPendingFileMetadata& File)
						{
							return File.DisplayName == TEXT("InnerFile.uasset");
						}));
				(void)TestTrue(TEXT("OwnPackageListed"), ContainsPackageFile(Files));
			});

			It(TEXT("merges its own files into inner backend emissions"), [this]
			{
				CaptureUpdates();
				FPendingFileMetadata& InnerFile = Inner->PendingFiles.AddDefaulted_GetRef();
				InnerFile.DisplayName = TEXT("InnerFile.uasset");
				InnerFile.FullPath = TEXT("C:/Fake/InnerFile.uasset");
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;
				ReceivedUpdates.Reset();

				Inner->EmitUpdate(ConversationId);

				if (!TestTrue(TEXT("UpdateForwarded"), !ReceivedUpdates.IsEmpty())) return;
				const FUpdatePendingFileListOptions& Update = ReceivedUpdates.Last();
				(void)TestTrue(
					TEXT("InnerFileListed"),
					Update.Files.ContainsByPredicate([](const FPendingFileMetadata& File)
						{
							return File.DisplayName == TEXT("InnerFile.uasset");
						}));
				(void)TestTrue(TEXT("OwnPackageListed"), ContainsPackageFile(Update.Files));
			});

			It(TEXT("reports a package the agent created as added, not modified"), [this]
			{
				FAgentUndoStagingBackendTestAccessor::RecordPackageCreated(
					*Backend, *Package.Get());
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}

				const TArray<FPendingFileMetadata> Files =
					Backend->GetPendingFiles(ConversationId);

				const FPendingFileMetadata* Created =
					Files.FindByPredicate([](const FPendingFileMetadata& File)
						{
							return File.DisplayName.Contains(TEXT("AgentUndoBackendSpec"));
						});
				if (!TestNotNull(TEXT("PackageListed"), Created))
				{
					return;
				}
				TestEqual(TEXT("Status"), Created->Status, EPendingFileStatus::Added);
			});

			It(TEXT("records a package the agent saved while a call is capturing"), [this]
			{
				// The hook itself, not the bare record call underneath it, so the
				// capturing and newly-created early-outs are covered too. Saved
				// outside any span, as the save before a call completes is.
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				// Only a package with no file behind it yet can be one the agent
				// created, and that is the state the hook filters on.
				Package->MarkAsNewlyCreated();

				FAgentUndoStagingBackendTestAccessor::PackagePreSave(
					*Backend, *Package.Get());

				TestTrue(
					TEXT("MarkedCreated"),
					FAgentUndoStagingBackendTestAccessor::IsPackageMarkedCreated(
						*Backend, PackageName));

				const FString Note = Scope->Abort();
				TestTrue(TEXT("NothingToRollBack"), Note.IsEmpty());
				// Left as it was found: BeforeEach resolves the same package name
				// every spec, so the flag would otherwise carry into the next one.
				Package->ClearPackageFlags(PKG_NewlyCreated);
			});

			It(TEXT("ignores a save raised while only another conversation is capturing"), [this]
			{
				const FString OtherCallId = TEXT("other-conversation-call");
				if (!BeginOtherConversationCall(OtherCallId))
				{
					return;
				}
				Package->MarkAsNewlyCreated();

				FAgentUndoStagingBackendTestAccessor::PackagePreSave(
					*Backend, *Package.Get());

				TestFalse(
					TEXT("MarkedCreated"),
					FAgentUndoStagingBackendTestAccessor::IsPackageMarkedCreated(
						*Backend, PackageName));
				Package->ClearPackageFlags(PKG_NewlyCreated);
				Recorder->DiscardToolCall(OtherCallId);
			});

			It(TEXT("ignores a save raised with no call capturing"), [this]
			{
				Package->MarkAsNewlyCreated();

				FAgentUndoStagingBackendTestAccessor::PackagePreSave(
					*Backend, *Package.Get());

				TestFalse(
					TEXT("MarkedCreated"),
					FAgentUndoStagingBackendTestAccessor::IsPackageMarkedCreated(
						*Backend, PackageName));

				Package->ClearPackageFlags(PKG_NewlyCreated);
			});

			It(TEXT("forgets a created package once its conversation is decided"), [this]
			{
				FAgentUndoStagingBackendTestAccessor::RecordPackageCreated(
					*Backend, *Package.Get());
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}

				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = true;
				Backend->OnPendingFileDecision(Options);

				TestFalse(
					TEXT("StillMarkedCreated"),
					FAgentUndoStagingBackendTestAccessor::IsPackageMarkedCreated(
						*Backend, PackageName));
			});

			It(TEXT("stops listing a package once the byte budget evicts its only entry"), [this]
			{
				if (!TestNotNull(TEXT("GConfig"), GConfig) || !GConfig)
				{
					return;
				}
				// Every committed entry busts a zero budget, so it is warned
				// about on commit and evicted by the commit after it.
				AddExpectedMessage(
					TEXT("alone exceeds the"), ELogVerbosity::Warning,
					EAutomationExpectedMessageFlags::Contains, 0);

				int32 SavedMaxMb = 0;
				const bool bHadConfiguredBudget = GConfig->GetInt(
					TEXT("AIAssistant"), TEXT("AgentUndoQueueMaxMB"),
					SavedMaxMb, GEditorPerProjectIni);
				GConfig->SetInt(
					TEXT("AIAssistant"), TEXT("AgentUndoQueueMaxMB"), 0, GEditorPerProjectIni);
				// The budget is read at construction; rebuild the recorder under
				// the zero budget, then restore the configured value.
				Recorder = MakeShared<ToolsetRegistry::FAgentUndoRecorder>();
				Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), Inner);
				if (bHadConfiguredBudget)
				{
					GConfig->SetInt(
						TEXT("AIAssistant"), TEXT("AgentUndoQueueMaxMB"),
						SavedMaxMb, GEditorPerProjectIni);
				}
				else
				{
					GConfig->RemoveKey(
						TEXT("AIAssistant"), TEXT("AgentUndoQueueMaxMB"), GEditorPerProjectIni);
				}
				CaptureUpdates();

				// The first commit touches the test package; the second (on the
				// transient object) busts the budget and evicts the first.
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope) return;
				EditInSpan(*Scope, [this]
				{
					Object->Modify();
					Object->IntValue = 42;
				});
				Scope->Complete();

				(void)TestEqual(
					TEXT("OnlyNewestQueued"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 1);
				(void)TestEqual(
					TEXT("EvictedChangeStaysApplied"), PackagedObject->IntValue, 42);
				if (!TestTrue(TEXT("UpdateEmitted"), !ReceivedUpdates.IsEmpty())) return;
				(void)TestFalse(
					TEXT("EvictedPackageNoLongerListed"),
					ContainsPackageFile(ReceivedUpdates.Last().Files));
			});
		});

		Describe(TEXT("revision control"), [this]
		{
			It(TEXT("stops listing a package once it is submitted"), [this]
			{
				CaptureUpdates();
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				ReceivedUpdates.Reset();

				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				if (!TestTrue(TEXT("UpdateEmitted"), !ReceivedUpdates.IsEmpty()))
				{
					return;
				}
				TestFalse(TEXT("PackageNoLongerListed"),
					ContainsPackageFile(ReceivedUpdates.Last().Files));
				TestEqual(TEXT("EntryDropped"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
				TestEqual(TEXT("SubmittedChangeKept"), PackagedObject->IntValue, 42);
			});

			It(TEXT("keeps listing a package it never saw opened"), [this]
			{
				// A writable file that was never checked out reads the same as a
				// submitted one, so only the move out of a changelist counts.
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}

				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				TestTrue(TEXT("PackageListed"),
					ContainsPackageFile(Backend->GetPendingFiles(ConversationId)));
				TestEqual(TEXT("EntryKept"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 1);
			});

			It(TEXT("keeps listing a package that is still opened"), [this]
			{
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}

				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				TestTrue(TEXT("PackageListed"),
					ContainsPackageFile(Backend->GetPendingFiles(ConversationId)));
			});

			It(TEXT("leaves a submitted package alone when the conversation is rejected"), [this]
			{
				Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), nullptr);
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!TestTrue(TEXT("ScopeCreated"), Scope.IsValid()))
				{
					return;
				}
				EditInSpan(*Scope, [this]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 42;
					Object->Modify();
					Object->IntValue = 42;
				});
				Scope->Complete();

				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);
				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = false;
				Backend->OnPendingFileDecision(Options);

				TestEqual(TEXT("SubmittedChangeKept"), PackagedObject->IntValue, 42);
				TestEqual(TEXT("UnsubmittedChangeRolledBack"), Object->IntValue, 1);
			});

			It(TEXT("asks the provider to refresh the packages a tool call commits"), [this]
			{
				// The provider's cache can show a just-saved file clean until something
				// re-reads it.
				CaptureRefreshRequests();
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}

				if (!TestEqual(TEXT("RefreshRequested"), RefreshRequests.Num(), 1))
				{
					return;
				}
				TestEqual(TEXT("RefreshesCommittedPackage"),
					RefreshRequests[0], TArray<FString>{PackageName});
			});

			It(TEXT("asks the provider to refresh the packages it saw opened when states change"),
				[this]
			{
				CaptureRefreshRequests();
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				SettleRefreshes();

				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				if (!TestEqual(TEXT("RefreshRequested"), RefreshRequests.Num(), 1))
				{
					return;
				}
				TestEqual(TEXT("RefreshesOpenedPackage"),
					RefreshRequests[0], TArray<FString>{PackageName});
			});

			It(TEXT("asks the provider to refresh a touched package whose state it does not hold"),
				[this]
			{
				CaptureRefreshRequests();
				FAgentUndoStagingBackendTestAccessor::SetAllPackagesState(
					*Backend, FAgentUndoStagingBackendTestAccessor::ERevisionControlState::Unknown);
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				SettleRefreshes();

				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				if (!TestEqual(TEXT("RefreshRequested"), RefreshRequests.Num(), 1))
				{
					return;
				}
				TestTrue(TEXT("RefreshesUnknownPackage"),
					RefreshRequests[0].Contains(FString(PackageName)));
			});

			It(TEXT("asks the provider to refresh a touched package it never saw opened"), [this]
			{
				// A clean state in the cache can be stale, and only a re-read shows a
				// local change made since.
				CaptureRefreshRequests();
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				SettleRefreshes();

				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				if (!TestEqual(TEXT("RefreshRequested"), RefreshRequests.Num(), 1))
				{
					return;
				}
				TestTrue(TEXT("RefreshesNotOpenedPackage"),
					RefreshRequests[0].Contains(FString(PackageName)));
			});

			It(TEXT("stops listing a package once it is submitted after a refresh shows it opened"),
				[this]
			{
				CaptureRefreshRequests();
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				CompleteRefresh();
				FAgentUndoStagingBackendTestAccessor::EndFrame(*Backend);

				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				TestFalse(TEXT("PackageNoLongerListed"),
					ContainsPackageFile(Backend->GetPendingFiles(ConversationId)));
				TestEqual(TEXT("EntryDropped"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
			});

			It(TEXT("stops listing a package it saw opened once it is untracked"),
				[this]
			{
				// A committed deletion, or a reverted add, leaves no tracked file.
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}

				FAgentUndoStagingBackendTestAccessor::SetAllPackagesState(*Backend,
					FAgentUndoStagingBackendTestAccessor::ERevisionControlState::NotControlled);
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				TestFalse(TEXT("PackageNoLongerListed"),
					ContainsPackageFile(Backend->GetPendingFiles(ConversationId)));
				TestEqual(TEXT("EntryDropped"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
			});

			It(TEXT("keeps listing an untracked package it never saw opened"),
				[this]
			{
				FAgentUndoStagingBackendTestAccessor::SetAllPackagesState(*Backend,
					FAgentUndoStagingBackendTestAccessor::ERevisionControlState::NotControlled);
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}

				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				TestTrue(TEXT("PackageListed"),
					ContainsPackageFile(Backend->GetPendingFiles(ConversationId)));
				TestEqual(TEXT("EntryKept"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 1);
			});

			It(TEXT("keeps a package it saw opened while the provider holds no state for it"),
				[this]
			{
				// A provider that disconnected or cleared its cache says nothing
				// about the file, so a submit seen afterwards still counts.
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				FAgentUndoStagingBackendTestAccessor::SetAllPackagesState(
					*Backend, FAgentUndoStagingBackendTestAccessor::ERevisionControlState::Unknown);
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);
				TestTrue(TEXT("PackageListedWhileUnknown"),
					ContainsPackageFile(Backend->GetPendingFiles(ConversationId)));

				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				TestFalse(TEXT("PackageNoLongerListed"),
					ContainsPackageFile(Backend->GetPendingFiles(ConversationId)));
			});

			It(TEXT("stops listing a package submitted while the call that changed it is running"),
				[this]
			{
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!TestTrue(TEXT("ScopeCreated"), Scope.IsValid()))
				{
					return;
				}
				EditInSpan(*Scope, [this]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 42;
				});
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);
				Scope->Complete();

				TestFalse(TEXT("PackageNoLongerListed"),
					ContainsPackageFile(Backend->GetPendingFiles(ConversationId)));
				TestEqual(TEXT("SubmittedChangeKept"), PackagedObject->IntValue, 42);
			});

			It(TEXT("asks for one refresh at a time"), [this]
			{
				CaptureRefreshRequests();
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}

				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				TestEqual(TEXT("OneRefresh"), RefreshRequests.Num(), 1);
			});

			It(TEXT("does not refresh again for the change its own refresh reports"), [this]
			{
				CaptureRefreshRequests();
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);
				CompleteRefresh();

				// The provider reports its refresh's states in the frame it completes.
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);
				TestEqual(TEXT("NoRefreshForOwnReport"), RefreshRequests.Num(), 1);

				FAgentUndoStagingBackendTestAccessor::EndFrame(*Backend);
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);
				TestEqual(TEXT("RefreshForLaterChange"), RefreshRequests.Num(), 2);
			});

			It(TEXT("stops listing a package once a refresh finds it submitted"), [this]
			{
				// The cache can still show a submitted file opened until something
				// re-reads its state, so the refresh's own result has to count.
				CaptureRefreshRequests();
				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {PackageName});
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				FAgentUndoStagingBackendTestAccessor::RevisionControlStateChanged(*Backend);

				FAgentUndoStagingBackendTestAccessor::SetOpenedPackages(*Backend, {});
				CompleteRefresh();

				TestFalse(TEXT("PackageNoLongerListed"),
					ContainsPackageFile(Backend->GetPendingFiles(ConversationId)));
				TestEqual(TEXT("EntryDropped"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
			});
		});

		Describe(TEXT("ClassifyRevisionControlState"), [this]
		{
			using ERevisionControlState =
				FAgentUndoStagingBackendTestAccessor::ERevisionControlState;
			using FRevisionControlFileStatus =
				FAgentUndoStagingBackendTestAccessor::FRevisionControlFileStatus;

			It(TEXT("reports a checked-out file as opened when the provider uses checkout"), [this]
			{
				FRevisionControlFileStatus Status;
				Status.bCheckedOut = true;
				Status.bSourceControlled = true;

				TestTrue(TEXT("Opened"), FAgentUndoStagingBackendTestAccessor::Classify(Status)
					== ERevisionControlState::Opened);
			});

			It(TEXT("reports a file marked for add as opened though it is not checked out"), [this]
			{
				FRevisionControlFileStatus Status;
				Status.bAdded = true;
				Status.bSourceControlled = true;

				TestTrue(TEXT("Opened"), FAgentUndoStagingBackendTestAccessor::Classify(Status)
					== ERevisionControlState::Opened);
			});

			It(TEXT("reports a clean tracked file as not opened when the provider has no checkout"),
				[this]
			{
				// Git-style providers report every tracked file as checked out.
				FRevisionControlFileStatus Status;
				Status.bProviderUsesCheckout = false;
				Status.bCheckedOut = true;
				Status.bSourceControlled = true;

				TestTrue(TEXT("NotOpened"), FAgentUndoStagingBackendTestAccessor::Classify(Status)
					== ERevisionControlState::NotOpened);
			});

			It(TEXT("reports a modified file as opened when the provider has no checkout"), [this]
			{
				FRevisionControlFileStatus Status;
				Status.bProviderUsesCheckout = false;
				Status.bCheckedOut = true;
				Status.bModified = true;
				Status.bSourceControlled = true;

				TestTrue(TEXT("Opened"), FAgentUndoStagingBackendTestAccessor::Classify(Status)
					== ERevisionControlState::Opened);
			});

			It(TEXT("reports an untracked file as not controlled"), [this]
			{
				FRevisionControlFileStatus Status;
				Status.bSourceControlled = false;

				TestTrue(TEXT("NotControlled"),
					FAgentUndoStagingBackendTestAccessor::Classify(Status)
						== ERevisionControlState::NotControlled);
			});
		});

		Describe(TEXT("pending file decisions"), [this]
		{
			It(TEXT("ignores a decision while the conversation has a call running"), [this]
			{
				AddExpectedMessage(
					TEXT("one of its tool calls is still running"),
					ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains);
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;
				TUniquePtr<IToolCallScope> Running = BeginToolCall(TEXT("call-2"));
				if (!Running) return;

				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = true;
				Backend->OnPendingFileDecision(Options);

				(void)TestEqual(
					TEXT("EntryKept"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 1);
				(void)TestEqual(
					TEXT("InnerNotTold"), Inner->PendingFileDecisionCount, 0);

				Running->Complete();
			});

			It(TEXT("decides when only another conversation has a call running"), [this]
			{
				// A background tool in one conversation must not freeze another
				// conversation's accept or reject.
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;
				TValueOrError<TUniquePtr<IToolCallScope>, FString> Other =
					Backend->BeginToolCall(
						TEXT("other-tool"), TOptional<FString>(TEXT("call-2")),
						TEXT("conv-other"));
				if (!TestTrue(TEXT("OtherBegan"), Other.HasValue())) return;
				TUniquePtr<IToolCallScope> OtherScope = Other.StealValue();

				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = true;
				Backend->OnPendingFileDecision(Options);

				(void)TestEqual(
					TEXT("EntryDropped"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
				(void)TestEqual(
					TEXT("InnerTold"), Inner->PendingFileDecisionCount, 1);

				OtherScope->Complete();
			});

			It(TEXT("reject with no inner backend undoes the conversation's entries"), [this]
			{
				Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), nullptr);
				CaptureUpdates();
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;
				ReceivedUpdates.Reset();

				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = false;
				Backend->OnPendingFileDecision(Options);

				(void)TestEqual(TEXT("ChangeRolledBack"), PackagedObject->IntValue, 1);
				(void)TestEqual(
					TEXT("EntriesDropped"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
				if (TestTrue(TEXT("ClearedListEmitted"), !ReceivedUpdates.IsEmpty()))
				{
					(void)TestTrue(
						TEXT("ListEmpty"), ReceivedUpdates.Last().Files.IsEmpty());
				}
			});

			It(TEXT("reject with an inner backend leaves rollback to it"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;

				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = false;
				Backend->OnPendingFileDecision(Options);

				(void)TestEqual(TEXT("ChangeKept"), PackagedObject->IntValue, 42);
				(void)TestEqual(
					TEXT("EntriesDropped"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
				(void)TestEqual(
					TEXT("InnerDecision"), Inner->PendingFileDecisionCount, 1);
			});

			It(TEXT("accept drops entries and keeps the changes"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation())) return;

				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = true;
				Backend->OnPendingFileDecision(Options);

				(void)TestEqual(TEXT("ChangeKept"), PackagedObject->IntValue, 42);
				(void)TestEqual(
					TEXT("EntriesDropped"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 0);
				(void)TestEqual(
					TEXT("InnerDecision"), Inner->PendingFileDecisionCount, 1);
			});
		});

		Describe(TEXT("pending file decision result"), [this]
		{
			It(TEXT("refuses a decision while the conversation has a call running, saying why"),
				[this]
			{
				AddExpectedMessage(
					TEXT("one of its tool calls is still running"),
					ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains);
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				TUniquePtr<IToolCallScope> Running = BeginToolCall(TEXT("call-2"));
				if (!Running)
				{
					return;
				}
				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = false;

				const FPendingFileDecisionResult Result = Backend->OnPendingFileDecision(Options);

				TestFalse(TEXT("Refused"), Result.bApplied);
				TestEqualSensitive(
					TEXT("SaysACallIsRunning"), Result.ReasonCode.Get(FString()),
					FString(PendingFileDecisionReasonCode::ToolCallRunning));
				TestFalse(TEXT("NoOutcomeNote"), Result.OutcomeNote.IsSet());
				Running->Complete();
			});

			It(TEXT("returns a note naming the created objects a reject destroyed"), [this]
			{
				Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), nullptr);
				TUniquePtr<IToolCallScope> Scope = BeginToolCall();
				if (!Scope)
				{
					return;
				}
				// Already dirty, so the call does not record the package itself.
				Package->SetDirtyFlag(true);
				UAIAssistantStagingBackendTestObject* Created = nullptr;
				EditInSpan(*Scope, [this, &Created]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 42;
					Created = NewObject<UAIAssistantStagingBackendTestObject>(
						Package.Get(), NAME_None, RF_Transactional);
				});
				if (!TestNotNull(TEXT("Created"), Created) || !Created)
				{
					return;
				}
				const FString CreatedPath = Created->GetPathName();
				Scope->Complete();
				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = false;

				const FPendingFileDecisionResult Result = Backend->OnPendingFileDecision(Options);

				TestTrue(TEXT("Applied"), Result.bApplied);
				TestFalse(TEXT("NoReasonCode"), Result.ReasonCode.IsSet());
				const FString Note = Result.OutcomeNote.Get(FString());
				TestTrue(TEXT("SaysTheUserRejected"), Note.Contains(TEXT("rejected")));
				TestTrue(TEXT("CountsWhatWasUndone"), Note.Contains(TEXT("2 of 2")));
				TestTrue(TEXT("NamesTheDestroyedObject"), Note.Contains(CreatedPath));
				TestEqual(TEXT("ChangeRolledBack"), PackagedObject->IntValue, 1);
			});

			It(TEXT("returns no note when a reject had nothing to roll back"), [this]
			{
				Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), nullptr);
				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = false;

				const FPendingFileDecisionResult Result = Backend->OnPendingFileDecision(Options);

				TestTrue(TEXT("Applied"), Result.bApplied);
				TestFalse(TEXT("NoOutcomeNote"), Result.OutcomeNote.IsSet());
			});

			It(TEXT("returns applied with nothing to report when the user accepts"), [this]
			{
				Backend = MakeShared<FAgentUndoStagingBackend>(Recorder.ToSharedRef(), nullptr);
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = true;

				const FPendingFileDecisionResult Result = Backend->OnPendingFileDecision(Options);

				TestTrue(TEXT("Applied"), Result.bApplied);
				TestFalse(TEXT("NoReasonCode"), Result.ReasonCode.IsSet());
				TestFalse(TEXT("NoOutcomeNote"), Result.OutcomeNote.IsSet());
			});

			It(TEXT("returns the wrapped backend's result"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				Inner->DecisionResult.bApplied = false;
				Inner->DecisionResult.ReasonCode = TEXT("innerRefused");
				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = false;

				const FPendingFileDecisionResult Result = Backend->OnPendingFileDecision(Options);

				TestFalse(TEXT("Refused"), Result.bApplied);
				TestEqualSensitive(
					TEXT("InnerReasonCode"), Result.ReasonCode.Get(FString()),
					FString(TEXT("innerRefused")));
			});

			It(TEXT("keeps the conversation's undo entries when the wrapped backend refuses"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitPackagedObjectMutation()))
				{
					return;
				}
				Inner->DecisionResult.bApplied = false;
				FOnPendingFileDecisionOptions Options;
				Options.ConversationId = MakeConversationId(ConversationId);
				Options.bAccepted = false;

				Backend->OnPendingFileDecision(Options);

				TestEqual(
					TEXT("EntriesKept"),
					Backend->GetUndoRecorder().GetEntryCount(ConversationId), 1);
			});
		});
	}
}

#endif
