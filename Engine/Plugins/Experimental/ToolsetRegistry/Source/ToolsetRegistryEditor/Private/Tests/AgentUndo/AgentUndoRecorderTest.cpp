// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetRegistry/IAssetRegistry.h"
#include "Components/SceneComponent.h"
#include "Containers/Array.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FileHelpers.h"
#include "GameFramework/Actor.h"
#include "Internationalization/Text.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEditorSubsystem.h"
#include "LevelInstance/LevelInstanceActor.h"
#include "LevelInstance/LevelInstanceSubsystem.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Subsystems/SubsystemCollection.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Tests/TestAssetSandbox.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "AsyncFunctionResultEditor/TransactionBufferOverride.h"

#include "ToolsetRegistry/AgentUndoRecorder.h"
#include "ToolsetRegistry/AgentUndoSubsystem.h"
#include "ToolsetRegistry/ToolCallRecorder.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "Tests/AgentUndo/AgentUndoTestObjects.h"
#include "Tests/FakeToolset.h"
#include "Tests/ToolsetRegistryTestFlags.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::ToolsetRegistry
{
	// Drives the recorder's private lifecycle handlers directly. Broadcasting
	// the real engine-global delegates from a test reaches unrelated listeners
	// (e.g. EditorTelemetry's PIE handler) that assert in headless automation;
	// the real subscriptions are exercised end-to-end by the Blueprint
	// reinstance regression test below.
	class FAgentUndoRecorderTestAccessor
	{
	public:
		static void PreBeginPIE(FAgentUndoRecorder& Recorder)
		{
			Recorder.HandlePreBeginPIE(false);
		}

		static void MapChange(FAgentUndoRecorder& Recorder)
		{
			Recorder.HandleMapChange(0);
		}

		static void PrepareToCleanse(FAgentUndoRecorder& Recorder, UObject* Object)
		{
			Recorder.HandlePrepareToCleanse(Object);
		}

		static void ObjectsReinstanced(
			FAgentUndoRecorder& Recorder, const TMap<UObject*, UObject*>& OldToNewInstances)
		{
			Recorder.HandleObjectsReinstanced(OldToNewInstances);
		}
	};

	BEGIN_DEFINE_SPEC(
		FAgentUndoRecorderSpec,
		"AIAssistant.ToolsetRegistry.AgentUndoRecorder",
		ToolsetRegistryTest::Flags)
		TSharedPtr<FAgentUndoRecorder> Recorder;
		TStrongObjectPtr<UAgentUndoTestObject> Object;

		void SetInitialState()
		{
			Object->IntValue = 1;
			Object->StringValue = TEXT("original");
			Object->IntArray = {1, 2, 3};
		}

		void MutateState()
		{
			Object->IntValue = 42;
			Object->StringValue = TEXT("mutated");
			Object->IntArray = {9, 8};
		}

		void ExpectInitialState()
		{
			(void)TestEqual(TEXT("IntValue"), Object->IntValue, 1);
			(void)TestEqual(TEXT("StringValue"), Object->StringValue, TEXT("original"));
			(void)TestEqual(TEXT("IntArrayNum"), Object->IntArray.Num(), 3);
		}

		void ExpectMutatedState()
		{
			(void)TestEqual(TEXT("IntValue"), Object->IntValue, 42);
			(void)TestEqual(TEXT("StringValue"), Object->StringValue, TEXT("mutated"));
			(void)TestEqual(TEXT("IntArrayNum"), Object->IntArray.Num(), 2);
		}

		// The id a conversation's call captures under. Calls in these specs never
		// overlap within a conversation, so one id per conversation is enough.
		static FString CallIdFor(const FString& ConversationId)
		{
			return ConversationId + TEXT("-call");
		}

		// Opens a recording of a tool the registry does not know, which is never exempt.
		TUniquePtr<IToolCallRecording> BeginRecordingOfUnregisteredTool(
			const FString& ConversationId)
		{
			return Recorder->BeginRecording(
				ConversationId, TEXT("AgentUndoRecorderSpecUnregistered.Edit"));
		}

		// Install a recording's buffer for the length of one mutation of the test object, as the
		// host running the recorded call does.
		void MutateInRecordingSpan(const IToolCallRecording& Recording)
		{
			const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
				Recording.GetCaptureBuffer().Get());
			Object->Modify();
			MutateState();
		}

		// Registers a fake toolset whose tool SomeTool is annotated with the given access mode.
		// False, with the failure reported, when there is no registry or it refuses the toolset.
		bool RegisterAnnotatedToolset(
			const TSharedRef<FFakeToolset>& Toolset, const FString& AccessMode)
		{
			FToolsetRegistry* Registry = FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("Registry"), Registry))
			{
				return false;
			}
			const TSharedRef<FJsonObject> Annotations = MakeShared<FJsonObject>();
			Annotations->SetStringField(TEXT("accessMode"), AccessMode);
			Toolset->SetToolAnnotations(TEXT("SomeTool"), Annotations);
			return TestTrue(TEXT("Registered"), Registry->RegisterToolset(Toolset));
		}

		// Install a call's buffer for the length of one edit, as the code running
		// a tool call's span does. The recorder hands the buffer out; it does not
		// install it.
		void EditInSpan(const FString& CallId, TFunctionRef<void()> Edit)
		{
			const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
				Recorder->GetCaptureBuffer(CallId).Get());
			Edit();
		}

		// Resets a call's buffer from inside one of its spans, as the editor does once what came before cannot be undone.
		void ResetCaptureBuffer(const FString& CallId)
		{
			if (UTransactor* CaptureBuffer = Recorder->GetCaptureBuffer(CallId).Get())
			{
				CaptureBuffer->Reset(FText::FromString(TEXT("AgentUndoRecorderSpec")));
			}
		}

		// Replace Object as the Blueprint reinstancer does: the old instance is renamed out of
		// the way, and the old-to-new map is broadcast while it is still alive.
		void ReinstanceObject(UObject& Replacement)
		{
			Object->Rename(
				*MakeUniqueObjectName(
					GetTransientPackage(), Object->GetClass(), TEXT("TRASH_AgentUndoSpec"))
					.ToString(),
				nullptr,
				REN_DontCreateRedirectors | REN_NonTransactional);
			TMap<UObject*, UObject*> OldToNew;
			OldToNew.Add(Object.Get(), &Replacement);
			FAgentUndoRecorderTestAccessor::ObjectsReinstanced(*Recorder, OldToNew);
		}

		// Record one transaction in the editor's own buffer, outside any call, as a
		// user's edit is. False, with the failure reported, when nothing was recorded.
		bool RecordEditorHistory()
		{
			if (!TestNotNull(TEXT("EditorBuffer"), OriginalTransBuffer) || !OriginalTransBuffer)
			{
				return false;
			}
			GEditor->BeginTransaction(FText::FromString(TEXT("Edit made outside the calls")));
			Object->Modify();
			MutateState();
			GEditor->EndTransaction();
			return TestTrue(
				TEXT("EditorHistoryRecorded"), OriginalTransBuffer->GetQueueLength() > 0);
		}

		// Begin a call, modify the test object in a span, and finalize an entry.
		bool CommitOneMutation(const FString& ConversationId)
		{
			const FString CallId = CallIdFor(ConversationId);
			if (!Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue())
			{
				return false;
			}
			EditInSpan(CallId, [this]
			{
				Object->Modify();
				MutateState();
			});
			Recorder->FinalizeToolCall(CallId);
			return true;
		}

		// Begin a call, set an object's IntValue to 4242 in a span, and finalize an entry.
		bool CommitEditTo(UAgentUndoTestObject& Edited, const FString& ConversationId)
		{
			const FString CallId = CallIdFor(ConversationId);
			if (!Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue())
			{
				return false;
			}
			EditInSpan(CallId, [&Edited]
			{
				Edited.Modify();
				Edited.IntValue = 4242;
			});
			Recorder->FinalizeToolCall(CallId);
			return true;
		}

		// A world in a map package of its own, holding a level with an object in
		// it: what the editor tears down when it removes a sublevel or commits a
		// Level Instance edit.
		struct FCleansedSublevel
		{
			TStrongObjectPtr<UWorld> World;
			TStrongObjectPtr<ULevel> Level;
			TStrongObjectPtr<UAgentUndoTestObject> ObjectInLevel;
		};

		static FCleansedSublevel MakeSublevel()
		{
			UPackage* Package = CreatePackage(*FString::Printf(
				TEXT("/Temp/AgentUndoRecorderSpec/Sublevel_%ls"),
				*FGuid::NewGuid().ToString(EGuidFormats::Digits)));
			FCleansedSublevel Sublevel;
			Sublevel.World.Reset(NewObject<UWorld>(Package, TEXT("Sublevel")));
			Sublevel.Level.Reset(NewObject<ULevel>(Sublevel.World.Get(), TEXT("PersistentLevel")));
			Sublevel.ObjectInLevel.Reset(
				NewObject<UAgentUndoTestObject>(Sublevel.Level.Get()));
			Sublevel.ObjectInLevel->SetFlags(RF_Transactional);
			return Sublevel;
		}

		// Commits a window that moves IntValue to a caller-chosen value, so two
		// conversations can leave states a later assertion can tell apart.
		bool CommitIntValueChange(const FString& ConversationId, int32 NewValue)
		{
			const FString CallId = CallIdFor(ConversationId);
			if (!Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue())
			{
				return false;
			}
			EditInSpan(CallId, [this, NewValue]
			{
				Object->Modify();
				Object->IntValue = NewValue;
			});
			Recorder->FinalizeToolCall(CallId);
			return true;
		}

		// Begins a call and moves IntValue to NewValue in one of its spans, leaving
		// the call open. Specs overlap two of these to make calls finish in a
		// different order from the one they captured in.
		bool BeginCallSettingIntValue(
			const FString& CallId, const FString& ConversationId, int32 NewValue)
		{
			if (!Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue())
			{
				return false;
			}
			EditInSpan(CallId, [this, NewValue]
			{
				Object->Modify();
				Object->IntValue = NewValue;
			});
			return true;
		}

		// Begins a call and creates an object in one of its spans, leaving the call
		// open. The object is made transactional after construction, as components
		// usually are, so the engine does not save it into the call's transaction
		// and the only record of its creation is the call's tracker until that
		// flushes.
		UAgentUndoTestObject* BeginCallCreatingObject(
			const FString& CallId, const FString& ConversationId)
		{
			if (!Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue())
			{
				return nullptr;
			}
			UAgentUndoTestObject* Created = nullptr;
			EditInSpan(CallId, [&Created]
			{
				Created = NewObject<UAgentUndoTestObject>(GetTransientPackage());
				Created->SetFlags(RF_Transactional);
			});
			return Created;
		}

		// Begins a call and moves an object's IntValue to NewValue in one of its
		// spans, leaving the call open.
		bool BeginCallEditing(
			const FString& CallId,
			const FString& ConversationId,
			UAgentUndoTestObject& Edited,
			int32 NewValue)
		{
			if (!Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue())
			{
				return false;
			}
			EditInSpan(CallId, [&Edited, NewValue]
			{
				Edited.Modify();
				Edited.IntValue = NewValue;
			});
			return true;
		}

		// Replaces the recorder with one whose queue budget is zero, so every commit
		// evicts all but the newest entry. The configured budget is put back once
		// the recorder has read it.
		bool RecreateRecorderWithZeroBudget()
		{
			if (!TestNotNull(TEXT("GConfig"), GConfig))
			{
				return false;
			}
			int32 SavedMaxMb = 0;
			const bool bHadConfiguredBudget = GConfig->GetInt(
				TEXT("AIAssistant"), TEXT("AgentUndoQueueMaxMB"),
				SavedMaxMb, GEditorPerProjectIni);
			GConfig->SetInt(
				TEXT("AIAssistant"), TEXT("AgentUndoQueueMaxMB"), 0, GEditorPerProjectIni);
			Recorder = MakeShared<FAgentUndoRecorder>();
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
			return true;
		}

		// Expects exactly one report with the given outcome.
		void ExpectSingleOutcome(
			const TArray<FAgentRecordRestoreReport>& Reports,
			EAgentRecordRestoreOutcome ExpectedOutcome)
		{
			if (TestEqual(TEXT("ReportCount"), Reports.Num(), 1))
			{
				TestEqual(TEXT("Outcome"), Reports[0].Outcome, ExpectedOutcome);
			}
		}

		// A level instance placed in a saved working level, with both levels in a sandbox.
		// Destroying it puts the editor back on the level it started from.
		struct FPlacedLevelInstance
		{
			FPlacedLevelInstance(ULevelEditorSubsystem& InLevelEditorSubsystem, const FString& InOriginalLevelPath)
				: Sandbox(TEXT("AgentUndoRecorderSpec"))
				, LevelEditorSubsystem(InLevelEditorSubsystem)
				, OriginalLevelPath(InOriginalLevelPath)
			{
			}

			~FPlacedLevelInstance()
			{
				if (FPackageName::IsTempPackage(OriginalLevelPath))
				{
					UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap=*/false);
				}
				else
				{
					LevelEditorSubsystem.LoadLevel(OriginalLevelPath);
				}
			}

			FTestAssetSandbox Sandbox;
			ULevelEditorSubsystem& LevelEditorSubsystem;
			const FString OriginalLevelPath;
			UWorld* World = nullptr;
			ULevelInstanceSubsystem* LevelInstanceSubsystem = nullptr;
			ALevelInstance* LevelInstance = nullptr;
		};

		// Null, with the reason reported, when the level instance could not be placed.
		TUniquePtr<FPlacedLevelInstance> PlaceLevelInstance()
		{
			ULevelEditorSubsystem* LevelEditorSubsystem =
				GEditor ? GEditor->GetEditorSubsystem<ULevelEditorSubsystem>() : nullptr;
			UWorld* OriginalWorld =
				GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
			if (LevelEditorSubsystem == nullptr || OriginalWorld == nullptr)
			{
				AddError(TEXT("No level editor subsystem or editor world"));
				return nullptr;
			}
			TUniquePtr<FPlacedLevelInstance> Placed = MakeUnique<FPlacedLevelInstance>(*LevelEditorSubsystem, OriginalWorld->GetPackage()->GetName());

			const FString SubLevelPath = Placed->Sandbox.Folder() + TEXT("/")
				+ FTestAssetSandbox::UniqueName(TEXT("AgentUndoSubLevel"));
			const FString WorkingLevelPath = Placed->Sandbox.Folder() + TEXT("/")
				+ FTestAssetSandbox::UniqueName(TEXT("AgentUndoWorkingLevel"));
			if (!TestTrue(TEXT("SubLevelCreated"), LevelEditorSubsystem->NewLevel(SubLevelPath))
				|| !TestTrue(TEXT("WorkingLevelCreated"),
					LevelEditorSubsystem->NewLevel(WorkingLevelPath)))
			{
				return nullptr;
			}
			UWorld* World = GEditor->GetEditorWorldContext().World();
			if (World == nullptr)
			{
				AddError(TEXT("No editor world after creating the working level"));
				return nullptr;
			}
			ULevelInstanceSubsystem* LevelInstanceSubsystem =
				UWorld::GetSubsystem<ULevelInstanceSubsystem>(World);
			ALevelInstance* LevelInstance = World->SpawnActor<ALevelInstance>();
			if (LevelInstanceSubsystem == nullptr || LevelInstance == nullptr)
			{
				AddError(TEXT("No level instance subsystem or level instance actor"));
				return nullptr;
			}
			const TSoftObjectPtr<UWorld> SubLevelAsset(FSoftObjectPath(
				SubLevelPath + TEXT(".") + FPackageName::GetShortName(SubLevelPath)));
			if (!TestTrue(TEXT("WorldAssetAssigned"),
				LevelInstance->SetWorldAsset(SubLevelAsset)))
			{
				return nullptr;
			}
			LevelEditorSubsystem->SaveCurrentLevel();

			Placed->World = World;
			Placed->LevelInstanceSubsystem = LevelInstanceSubsystem;
			Placed->LevelInstance = LevelInstance;
			return Placed;
		}

		// A package of its own for each spec, so one that leaves its asset behind
		// cannot fail the next for a different reason. Rolling back its asset
		// leaves the asset registry listing the package as empty; the holder
		// removes that entry, so a spec leaves no registry state behind.
		class FScopedAssetPackage
		{
		public:
			FScopedAssetPackage()
				: Package(CreatePackage(*FString::Printf(
					TEXT("/Temp/AgentUndoRecorderSpecCreatedAsset_%s"),
					*FGuid::NewGuid().ToString())))
			{
			}

			~FScopedAssetPackage()
			{
				if (IAssetRegistry* AssetRegistry = IAssetRegistry::Get())
				{
					AssetRegistry->RemoveEmptyPackage(Package->GetFName());
				}
			}

			UPackage& operator*() const
			{
				return *Package;
			}

			UPackage* operator->() const
			{
				return Package.Get();
			}

		private:
			TStrongObjectPtr<UPackage> Package;
		};

		static constexpr const TCHAR* CreatedAssetName = TEXT("CreatedAsset");

		// Create an asset in Package with the flags an asset factory gives one.
		// Call inside a span so the call's tracker records the creation.
		static UAgentUndoTestObject* NewCreatedAsset(UPackage& Package)
		{
			return NewObject<UAgentUndoTestObject>(
				&Package, CreatedAssetName, RF_Public | RF_Standalone | RF_Transactional);
		}

		// Expect a rolled-back asset to be gone in every way a later tool call
		// looks: destroyed, no longer under its name in its package (where a
		// lookup or a new asset of that name would find it), and no longer
		// flagged as an asset.
		void TestCreatedAssetReleased(UPackage& Package, UObject& Created)
		{
			TestFalse(TEXT("CreatedDestroyed"), IsValid(&Created));
			TestNull(
				TEXT("NameFree"), FindObject<UObject>(&Package, CreatedAssetName));
			TestFalse(TEXT("OutOfItsPackage"), Created.IsIn(&Package));
			TestFalse(
				TEXT("NoLongerFlaggedAsAsset"),
				Created.HasAnyFlags(RF_Public | RF_Standalone));
		}

		// As CommitIntValueChange, on the object that lives in a real package.
		bool CommitPackagedIntValueChange(const FString& ConversationId, int32 NewValue)
		{
			const FString CallId = CallIdFor(ConversationId);
			if (!Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue())
			{
				return false;
			}
			EditInSpan(CallId, [this, NewValue]
			{
				PackagedObject->Modify();
				PackagedObject->IntValue = NewValue;
			});
			Recorder->FinalizeToolCall(CallId);
			return true;
		}

		TStrongObjectPtr<UPackage> PackagedObjectPackage;
		TStrongObjectPtr<UAgentUndoTestObject> PackagedObject;

		static constexpr const TCHAR* PackagedObjectPackageName =
			TEXT("/Temp/AgentUndoPackagedSpec");

	// The editor's own transaction buffer, so a spec can tell whether a capture
	// window's redirect is installed and whether it was put back.
	UTransactor* OriginalTransBuffer = nullptr;
	END_DEFINE_SPEC(FAgentUndoRecorderSpec)

	void FAgentUndoRecorderSpec::Define()
	{
		BeforeEach([this]
		{
			OriginalTransBuffer = GEditor ? GEditor->Trans.Get() : nullptr;
			Recorder = MakeShared<FAgentUndoRecorder>();
			Object.Reset(NewObject<UAgentUndoTestObject>(GetTransientPackage()));
			Object->SetFlags(RF_Transactional);
			SetInitialState();
			PackagedObjectPackage.Reset(CreatePackage(PackagedObjectPackageName));
			PackagedObject.Reset(NewObject<UAgentUndoTestObject>(
				PackagedObjectPackage.Get(), NAME_None, RF_Transactional));
			PackagedObject->IntValue = 1;
		});

		AfterEach([this]
		{
			Recorder.Reset();
			Object.Reset();
			if (PackagedObjectPackage)
			{
				PackagedObjectPackage->SetDirtyFlag(false);
			}
			PackagedObject.Reset();
			PackagedObjectPackage.Reset();
			(void)TestTrue(
				TEXT("NoOverrideLeaked"), GEditor && GEditor->Trans == OriginalTransBuffer);
		});

		Describe(TEXT("capture windows"), [this]
		{
			It(TEXT("rolls back modifications made in the window when aborted"), [this]
			{
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
				});

				TArray<FAgentRecordRestoreReport> Reports =
					Recorder->AbortToolCall(TEXT("conv-1-call")).Reports;

				(void)TestEqual(TEXT("ReportCount"), Reports.Num(), 1);
				ExpectInitialState();
				(void)TestFalse(TEXT("WindowClosed"),
					Recorder->IsToolCallOpen(TEXT("conv-1-call")));
				(void)TestEqual(
					TEXT("NothingQueued"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});

			It(TEXT("leaves a level instance edit able to close when the call that entered it is aborted"), [this]
			{
				const TUniquePtr<FPlacedLevelInstance> Placed = PlaceLevelInstance();
				if (!Placed)
				{
					return;
				}
				ULevelInstanceSubsystem* LevelInstanceSubsystem = Placed->LevelInstanceSubsystem;
				ALevelInstance* LevelInstance = Placed->LevelInstance;
				// Entering the edit resets the transaction buffer, which the span reports as lost capture.
				AddExpectedError(TEXT("cancelled the transaction this span opened"), EAutomationExpectedErrorFlags::Contains, 1);

				if (!TestTrue(TEXT("Began"), Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [LevelInstanceSubsystem, LevelInstance]
				{
					LevelInstanceSubsystem->EditLevelInstance(LevelInstance);
				});
				(void)Recorder->AbortToolCall(TEXT("conv-1-call"));

				// The abort can leave the edit open, and closing it pops the actor editor context the edit pushed.
				if (LevelInstanceSubsystem->IsEditingLevelInstance(LevelInstance))
				{
					LevelInstanceSubsystem->CommitLevelInstance(LevelInstance, /*bDiscardEdits=*/true);
				}
				TestFalse(TEXT("StillEditing"), LevelInstanceSubsystem->IsEditingLevelInstance(LevelInstance));
			});

			It(TEXT("keeps what the call recorded before the editor reset its buffer when aborted"), [this]
			{
				AddExpectedError(TEXT("cancelled the transaction this span opened"), EAutomationExpectedErrorFlags::Contains, 1);
				if (!TestTrue(TEXT("Opened"), Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
					ResetCaptureBuffer(TEXT("conv-1-call"));
				});

				(void)Recorder->AbortToolCall(TEXT("conv-1-call"));

				ExpectMutatedState();
			});

			It(TEXT("reports what the call recorded before the editor reset its buffer as kept"),
				[this]
			{
				AddExpectedError(
					TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains,
					1);
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
					ResetCaptureBuffer(TEXT("conv-1-call"));
				});

				const TArray<FAgentRecordRestoreReport> Reports =
					Recorder->AbortToolCall(TEXT("conv-1-call")).Reports;

				if (!TestEqual(TEXT("ReportCount"), Reports.Num(), 1) || Reports.Num() != 1)
				{
					return;
				}
				TestEqual(
					TEXT("Outcome"),
					Reports[0].Outcome,
					EAgentRecordRestoreOutcome::SkippedKeptByEditorReset);
				TestEqual(TEXT("ObjectPath"), Reports[0].ObjectPath, Object->GetPathName());
			});

			It(TEXT("reports a mid-span editor reset even when the call recorded nothing"),
				[this]
			{
				// The reset cancels the span's transaction, so the edit after it
				// never reaches the call's records.
				AddExpectedError(
					TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains,
					1);
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					ResetCaptureBuffer(TEXT("conv-1-call"));
					Object->Modify();
					MutateState();
				});

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("ResetReported"), Rollback.bEditorResetDuringCall);
				TestTrue(TEXT("NothingRecorded"), Rollback.Reports.IsEmpty());
				ExpectMutatedState();
			});

			It(TEXT("names what the editor reset kept by the path it has when the call is aborted"),
				[this]
			{
				AddExpectedError(
					TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains,
					1);
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
					ResetCaptureBuffer(TEXT("conv-1-call"));
				});
				Object->Rename(
					TEXT("RenamedAfterTheReset"),
					nullptr,
					REN_DontCreateRedirectors | REN_NonTransactional);

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				if (!TestEqual(TEXT("ReportCount"), Rollback.Reports.Num(), 1)
					|| Rollback.Reports.Num() != 1)
				{
					return;
				}
				TestEqual(
					TEXT("ObjectPath"),
					Rollback.Reports[0].ObjectPath,
					Object->GetPathName());
			});

			It(TEXT("reports what a call recorded before the editor discarded its capture"), [this]
			{
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
				});
				Recorder->DropAll(TEXT("the map is changing"));

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestEqual(
					TEXT("Reason"),
					Rollback.CaptureDiscardedReason,
					TEXT("the map is changing"));
				if (!TestEqual(TEXT("ReportCount"), Rollback.Reports.Num(), 1)
					|| Rollback.Reports.Num() != 1)
				{
					return;
				}
				TestEqual(
					TEXT("Outcome"),
					Rollback.Reports[0].Outcome,
					EAgentRecordRestoreOutcome::SkippedCaptureDiscarded);
				TestEqual(
					TEXT("ObjectPath"),
					Rollback.Reports[0].ObjectPath,
					Object->GetPathName());
				ExpectMutatedState();
			});

			It(TEXT("forgets a discarded capture once its call is discarded"), [this]
			{
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
				});
				Recorder->DropAll(TEXT("the map is changing"));
				Recorder->DiscardToolCall(TEXT("conv-1-call"));

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("NoReports"), Rollback.Reports.IsEmpty());
				TestTrue(TEXT("NoReason"), Rollback.CaptureDiscardedReason.IsEmpty());
			});

			It(TEXT("restores nothing when aborting a call that left what it saved unchanged"),
				[this]
			{
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
				});

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("NoReports"), Rollback.Reports.IsEmpty());
				TestFalse(TEXT("NoReset"), Rollback.bEditorResetDuringCall);
				TestTrue(TEXT("NoReason"), Rollback.CaptureDiscardedReason.IsEmpty());
			});

			It(TEXT("rolls back what the call records after the editor reset its buffer when aborted"), [this]
			{
				AddExpectedError(TEXT("cancelled the transaction this span opened"), EAutomationExpectedErrorFlags::Contains, 1);
				if (!TestTrue(TEXT("Opened"), Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					Object->IntValue = 42;
					ResetCaptureBuffer(TEXT("conv-1-call"));
				});
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					Object->StringValue = TEXT("mutated");
				});

				(void)Recorder->AbortToolCall(TEXT("conv-1-call"));

				(void)TestEqual(TEXT("IntValueKept"), Object->IntValue, 42);
				(void)TestEqual(TEXT("StringValueRestored"), Object->StringValue, TEXT("original"));
			});

			It(TEXT("keeps an object the call created before the editor reset its buffer when aborted"), [this]
			{
				AddExpectedError(TEXT("cancelled the transaction this span opened"), EAutomationExpectedErrorFlags::Contains, 1);
				if (!TestTrue(TEXT("Opened"), Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				EditInSpan(TEXT("conv-1-call"), [this, &Created]
				{
					Created = NewObject<UAgentUndoTestObject>(GetTransientPackage(), NAME_None, RF_Transactional);
					ResetCaptureBuffer(TEXT("conv-1-call"));
				});

				(void)Recorder->AbortToolCall(TEXT("conv-1-call"));

				(void)TestTrue(TEXT("CreatedKept"), IsValid(Created));
			});

			It(TEXT("blocks an earlier entry from restoring over what a call recorded before the editor reset its buffer"), [this]
			{
				AddExpectedError(TEXT("cancelled the transaction this span opened"), EAutomationExpectedErrorFlags::Contains, 1);
				if (!TestTrue(TEXT("FirstCommitted"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondOpened"), Recorder->BeginToolCall(TEXT("conv-2-call"), TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-2-call"), [this]
				{
					Object->Modify();
					Object->IntValue = 4242;
					ResetCaptureBuffer(TEXT("conv-2-call"));
				});

				ExpectSingleOutcome(Recorder->UndoAllEntries(TEXT("conv-1")), EAgentRecordRestoreOutcome::SkippedSuperseded);
				(void)TestEqual(TEXT("LaterValueKept"), Object->IntValue, 4242);

				Recorder->DiscardToolCall(TEXT("conv-2-call"));
			});

			It(TEXT("clears the editor's undo history when the editor resets undo during a call"),
				[this]
			{
				// A map load resets undo through GEditor->Trans, which a span points at the
				// call's buffer. History the editor kept would hold the outgoing world alive
				// and fail the editor's world-leak check.
				if (!RecordEditorHistory())
				{
					return;
				}

				AddExpectedError(TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains, 1);
				if (!TestTrue(TEXT("Opened"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), []
				{
					GEditor->ResetTransaction(FText::FromString(TEXT("AgentUndoRecorderSpec")));
				});
				Recorder->DiscardToolCall(TEXT("conv-1-call"));

				TestEqual(TEXT("EditorHistoryCleared"), OriginalTransBuffer->GetQueueLength(), 0);
			});

			It(TEXT("clears the editor's undo history for a call begun inside another call's span"),
				[this]
			{
				// Inside the outer span GEditor->Trans is the outer call's buffer, so the
				// inner call has to take the editor's buffer from the outer call's record.
				if (!RecordEditorHistory())
				{
					return;
				}

				AddExpectedError(TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains, 1);
				if (!TestTrue(TEXT("OuterOpened"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				bool bInnerOpened = false;
				EditInSpan(TEXT("conv-1-call"), [this, &bInnerOpened]
				{
					bInnerOpened = Recorder->BeginToolCall(
						TEXT("conv-2-call"), TEXT("conv-2"), TEXT("test-tool")).HasValue();
				});
				if (!TestTrue(TEXT("InnerOpened"), bInnerOpened))
				{
					Recorder->DiscardToolCall(TEXT("conv-1-call"));
					return;
				}
				EditInSpan(TEXT("conv-2-call"), []
				{
					GEditor->ResetTransaction(FText::FromString(TEXT("AgentUndoRecorderSpec")));
				});
				Recorder->DiscardToolCall(TEXT("conv-2-call"));
				Recorder->DiscardToolCall(TEXT("conv-1-call"));

				TestEqual(TEXT("EditorHistoryCleared"), OriginalTransBuffer->GetQueueLength(), 0);
			});

			It(TEXT("keeps the editor's undo history when a call's buffer is reset outside a span"),
				[this]
			{
				// Only a reset made through GEditor->Trans stands in for the editor's own.
				if (!RecordEditorHistory())
				{
					return;
				}
				const int32 HistoryBefore = OriginalTransBuffer->GetQueueLength();

				if (!TestTrue(TEXT("Opened"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UTransactor* const CallBuffer =
					Recorder->GetCaptureBuffer(TEXT("conv-1-call")).Get();
				if (!TestNotNull(TEXT("CallBuffer"), CallBuffer) || !CallBuffer)
				{
					Recorder->DiscardToolCall(TEXT("conv-1-call"));
					return;
				}
				CallBuffer->Reset(FText::FromString(TEXT("AgentUndoRecorderSpec")));
				Recorder->DiscardToolCall(TEXT("conv-1-call"));

				TestEqual(TEXT("EditorHistoryKept"),
					OriginalTransBuffer->GetQueueLength(), HistoryBefore);
			});

			It(TEXT("clears the editor's undo history when a reset follows a world cleanse"),
				[this]
			{
				// A new map broadcasts the cleanse, which closes the capture, before its own
				// reset, so the reset still has to reach the editor's buffer after the close.
				if (!RecordEditorHistory())
				{
					return;
				}

				AddExpectedError(TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains, 1);
				if (!TestTrue(TEXT("Opened"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				TStrongObjectPtr<UWorld> OutgoingWorld(NewObject<UWorld>(GetTransientPackage()));
				EditInSpan(TEXT("conv-1-call"), [this, &OutgoingWorld]
				{
					FAgentUndoRecorderTestAccessor::PrepareToCleanse(
						*Recorder, OutgoingWorld.Get());
					GEditor->ResetTransaction(FText::FromString(TEXT("AgentUndoRecorderSpec")));
				});

				TestFalse(TEXT("CaptureClosed"), Recorder->IsToolCallOpen(TEXT("conv-1-call")));
				TestEqual(TEXT("EditorHistoryCleared"), OriginalTransBuffer->GetQueueLength(), 0);
			});

			It(TEXT("destroys objects created in the window when aborted"), [this]
			{
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&Created]
				{
					Created = NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);
				});

				(void)Recorder->AbortToolCall(TEXT("conv-1-call"));

				(void)TestFalse(TEXT("CreatedDestroyed"), IsValid(Created));
			});

			It(TEXT("frees the name of an asset created in the window when aborted"), [this]
			{
				const FScopedAssetPackage AssetPackage;
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&Created, &AssetPackage]
				{
					Created = NewCreatedAsset(*AssetPackage);
				});
				if (!TestTrue(TEXT("CreatedIsAsset"), Created && Created->IsAsset()) || !Created)
				{
					return;
				}
				// As an asset tool leaves the package it made to hold a new asset.
				AssetPackage->SetPackageFlags(PKG_NewlyCreated);
				AssetPackage->SetDirtyFlag(true);
				const FString CreatedPath = Created->GetPathName();

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("ReportsTheAssetNameFree"), Rollback.Reports.ContainsByPredicate(
					[&CreatedPath](const FAgentRecordRestoreReport& Report)
					{
						return Report.ObjectPath == CreatedPath
							&& Report.Outcome == EAgentRecordRestoreOutcome::DestroyedCreated
							&& Report.bNameReleased;
					}));

				TestCreatedAssetReleased(*AssetPackage, *Created);
				TestFalse(TEXT("EmptiedPackageNotDirty"), AssetPackage->IsDirty());
			});

			It(TEXT("leaves a package created in the window usable by a retry when aborted"),
				[this]
			{
				// An asset tool asked to create the asset again creates its package by
				// the same name, and so builds the new asset in whatever package
				// still holds that name.
				const FString PackageName = FString::Printf(
					TEXT("/Temp/AgentUndoRecorderSpecCreatedPackage_%s"),
					*FGuid::NewGuid().ToString());
				ON_SCOPE_EXIT
				{
					if (IAssetRegistry* AssetRegistry = IAssetRegistry::Get())
					{
						AssetRegistry->RemoveEmptyPackage(FName(*PackageName));
					}
				};
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UPackage* CreatedPackage = nullptr;
				UAgentUndoTestObject* Created = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&PackageName, &CreatedPackage, &Created]
				{
					CreatedPackage = CreatePackage(*PackageName);
					// As dirtying it inside a transaction does, which is what makes the
					// call record a package it created.
					CreatedPackage->SetFlags(RF_Transactional);
					CreatedPackage->SetPackageFlags(PKG_NewlyCreated);
					Created = NewCreatedAsset(*CreatedPackage);
				});
				if (!TestTrue(TEXT("CreatedIsAsset"), Created && Created->IsAsset()))
				{
					return;
				}
				CreatedPackage->SetDirtyFlag(true);

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("PackageCreationRolledBack"), Rollback.Reports.ContainsByPredicate(
					[&PackageName](const FAgentRecordRestoreReport& Report)
					{
						return Report.ObjectPath == PackageName
							&& Report.Outcome == EAgentRecordRestoreOutcome::DestroyedCreated
							&& Report.bNameReleased;
					}));
				TestCreatedAssetReleased(*CreatedPackage, *Created);
				TestTrue(TEXT("PackageUsable"), IsValid(CreatedPackage));
				TestFalse(TEXT("EmptiedPackageNotDirty"), CreatedPackage->IsDirty());
				TestEqual(
					TEXT("RetryGetsThePackage"), CreatePackage(*PackageName), CreatedPackage);
			});

			It(TEXT("destroys a new asset without RF_Transactional along with the objects inside "
				"it when aborted"), [this]
			{
				// Some asset utilities create an asset with only RF_Public and RF_Standalone,
				// while its constructor creates transactional objects inside it. Destroying only
				// those leaves an asset that crashes the next code that reads them.
				const FString PackageName = FString::Printf(
					TEXT("/Temp/AgentUndoRecorderSpecUntransactedAsset_%s"),
					*FGuid::NewGuid().ToString());
				ON_SCOPE_EXIT
				{
					if (IAssetRegistry* AssetRegistry = IAssetRegistry::Get())
					{
						AssetRegistry->RemoveEmptyPackage(FName(*PackageName));
					}
				};
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				UAgentUndoTestObject* CreatedInner = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&PackageName, &Created, &CreatedInner]
				{
					UPackage* CreatedPackage = CreatePackage(*PackageName);
					Created = NewObject<UAgentUndoTestObject>(
						CreatedPackage, CreatedAssetName, RF_Public | RF_Standalone);
					CreatedInner = NewObject<UAgentUndoTestObject>(
						Created, TEXT("CreatedInner"), RF_Transactional);
				});
				if (!TestTrue(TEXT("CreatedIsAsset"), Created && Created->IsAsset())
					|| !Created || !CreatedInner)
				{
					return;
				}
				const FString CreatedPath = Created->GetPathName();

				const FAgentToolCallRollback Rollback = Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("ReportsTheAssetDestroyed"), Rollback.Reports.ContainsByPredicate(
					[&CreatedPath](const FAgentRecordRestoreReport& Report)
					{
						return Report.ObjectPath == CreatedPath
							&& Report.Outcome == EAgentRecordRestoreOutcome::DestroyedCreated;
					}));
				TestFalse(TEXT("CreatedDestroyed"), IsValid(Created));
				TestFalse(TEXT("InnerDestroyed"), IsValid(CreatedInner));
			});

			It(TEXT("destroys a new asset without RF_Transactional along with the objects inside "
				"it when a retry in the package an earlier abort left alive is aborted too"), [this]
			{
				// The first abort leaves the package alive, so the retry's asset tool finds
				// it by name rather than creating it, and the retry's tracker never sees the
				// package created.
				const FString PackageName = FString::Printf(
					TEXT("/Temp/AgentUndoRecorderSpecRetriedAsset_%s"),
					*FGuid::NewGuid().ToString());
				ON_SCOPE_EXIT
				{
					if (IAssetRegistry* AssetRegistry = IAssetRegistry::Get())
					{
						AssetRegistry->RemoveEmptyPackage(FName(*PackageName));
					}
				};
				const auto CreateAssetInSpan =
					[this, &PackageName](const FString& CallId, UPackage*& OutPackage,
						UAgentUndoTestObject*& OutAsset,
						UAgentUndoTestObject*& OutInner)
					{
						EditInSpan(CallId, [&PackageName, &OutPackage, &OutAsset, &OutInner]
						{
							OutPackage = CreatePackage(*PackageName);
							OutAsset = NewObject<UAgentUndoTestObject>(
								OutPackage, CreatedAssetName, RF_Public | RF_Standalone);
							OutInner = NewObject<UAgentUndoTestObject>(
								OutAsset, TEXT("CreatedInner"), RF_Transactional);
						});
					};
				if (!TestTrue(TEXT("OpenedFirst"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UPackage* FirstPackage = nullptr;
				UAgentUndoTestObject* FirstCreated = nullptr;
				UAgentUndoTestObject* FirstInner = nullptr;
				CreateAssetInSpan(TEXT("conv-1-call"), FirstPackage, FirstCreated, FirstInner);
				Recorder->AbortToolCall(TEXT("conv-1-call"));
				if (!TestFalse(TEXT("FirstCreatedDestroyed"), IsValid(FirstCreated))
					|| !TestTrue(TEXT("OpenedRetry"),
						Recorder->BeginToolCall(
							TEXT("conv-1-retry"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}

				UPackage* RetryPackage = nullptr;
				UAgentUndoTestObject* Created = nullptr;
				UAgentUndoTestObject* CreatedInner = nullptr;
				CreateAssetInSpan(TEXT("conv-1-retry"), RetryPackage, Created, CreatedInner);
				if (!TestEqual(TEXT("RetryFoundTheLeftPackage"), RetryPackage, FirstPackage)
					|| !TestTrue(TEXT("CreatedIsAsset"), Created && Created->IsAsset())
					|| !Created || !CreatedInner)
				{
					return;
				}
				const FString CreatedPath = Created->GetPathName();

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-retry"));

				TestTrue(TEXT("ReportsTheAssetDestroyed"), Rollback.Reports.ContainsByPredicate(
					[&CreatedPath](const FAgentRecordRestoreReport& Report)
					{
						return Report.ObjectPath == CreatedPath
							&& Report.Outcome == EAgentRecordRestoreOutcome::DestroyedCreated;
					}));
				TestFalse(TEXT("CreatedDestroyed"), IsValid(Created));
				TestFalse(TEXT("InnerDestroyed"), IsValid(CreatedInner));
			});

			It(TEXT("keeps an object it created and the editor then flagged transient, with the "
				"objects inside it, when aborted"), [this]
			{
				// An editor cache can build a scratch object during the call and flag it
				// transient afterwards. The cache still holds it, so destroying what was built
				// inside it would leave the cache holding a broken object.
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				UAgentUndoTestObject* CreatedInner = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&Created, &CreatedInner]
				{
					Created = NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);
					CreatedInner = NewObject<UAgentUndoTestObject>(
						Created, NAME_None, RF_Transactional);
					Created->SetFlags(RF_Transient);
				});
				if (!TestNotNull(TEXT("Created"), Created) || !Created || !CreatedInner)
				{
					return;
				}

				const FAgentToolCallRollback Rollback = Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("CreatedKept"), IsValid(Created));
				TestTrue(TEXT("InnerKept"), IsValid(CreatedInner));
				TestFalse(TEXT("NothingDestroyed"), Rollback.Reports.ContainsByPredicate(
					[](const FAgentRecordRestoreReport& Report)
					{
						return Report.Outcome == EAgentRecordRestoreOutcome::DestroyedCreated;
					}));
			});

			It(TEXT("keeps an asset it created and saved whole, and reports it as not rolled "
				"back, when aborted"), [this]
			{
				// Saving writes the asset to disk and flags every object it wrote as loaded.
				// Putting the objects inside it back to states captured after their creation
				// would leave the saved asset half rolled back.
				const FScopedAssetPackage AssetPackage;
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				UAgentUndoTestObject* CreatedInner = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&AssetPackage, &Created, &CreatedInner]
				{
					Created = NewCreatedAsset(*AssetPackage);
					// Made transactional after construction, as graph nodes and components
					// often are, so its first capture is a real state and not its creation.
					CreatedInner = NewObject<UAgentUndoTestObject>(
						Created, TEXT("CreatedInner"));
					CreatedInner->SetFlags(RF_Transactional);
					CreatedInner->Modify();
					CreatedInner->IntValue = 7;

					// What a save leaves on the package and on every object it writes.
					AssetPackage->SetFlags(RF_WasLoaded | RF_LoadCompleted);
					AssetPackage->ClearPackageFlags(PKG_NewlyCreated);
					Created->SetFlags(RF_WasLoaded | RF_LoadCompleted);
					CreatedInner->SetFlags(RF_WasLoaded | RF_LoadCompleted);
				});
				if (!TestNotNull(TEXT("Created"), Created) || !Created || !CreatedInner)
				{
					return;
				}
				ON_SCOPE_EXIT
				{
					Created->ClearFlags(RF_Public | RF_Standalone);
					Created->MarkAsGarbage();
				};
				const FString CreatedPath = Created->GetPathName();
				const FString CreatedInnerPath = CreatedInner->GetPathName();

				const FAgentToolCallRollback Rollback = Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("CreatedKept"), IsValid(Created));
				TestTrue(TEXT("InnerKept"), IsValid(CreatedInner));
				TestEqual(TEXT("InnerKeepsItsSavedState"), CreatedInner->IntValue, 7);
				TestTrue(TEXT("ReportsTheAssetNotRolledBack"), Rollback.Reports.ContainsByPredicate(
					[&CreatedPath](const FAgentRecordRestoreReport& Report)
					{
						return Report.ObjectPath == CreatedPath
							&& Report.bAddressableByAgent
							&& Report.Outcome == EAgentRecordRestoreOutcome::SkippedKeptCreated;
					}));
				// The asset names everything inside it.
				const FAgentRecordRestoreReport* InnerReport = Rollback.Reports.FindByPredicate(
					[&CreatedInnerPath](const FAgentRecordRestoreReport& Report)
					{
						return Report.ObjectPath == CreatedInnerPath;
					});
				if (TestNotNull(TEXT("InnerReported"), InnerReport) && InnerReport)
				{
					TestEqual(TEXT("InnerSkippedAsKept"), InnerReport->Outcome,
						EAgentRecordRestoreOutcome::SkippedKeptCreated);
					TestFalse(TEXT("InnerNotAddressable"), InnerReport->bAddressableByAgent);
				}
			});

			It(TEXT("keeps an asset it saved after another call's abort took its creations, when "
				"aborted"), [this]
			{
				// Aborting another call takes this call's creations so far, so the asset is
				// already recorded as created by the time this call saves it.
				const FScopedAssetPackage AssetPackage;
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue())
					|| !TestTrue(TEXT("OpenedOther"),
						Recorder->BeginToolCall(
							TEXT("conv-2-call"), TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&AssetPackage, &Created]
				{
					Created = NewCreatedAsset(*AssetPackage);
				});
				if (!TestNotNull(TEXT("Created"), Created) || !Created)
				{
					return;
				}
				ON_SCOPE_EXIT
				{
					Created->ClearFlags(RF_Public | RF_Standalone);
					Created->MarkAsGarbage();
				};
				Recorder->AbortToolCall(TEXT("conv-2-call"));
				EditInSpan(TEXT("conv-1-call"), [&AssetPackage, &Created]
				{
					// What a save leaves on the package and on the asset it writes.
					AssetPackage->SetFlags(RF_WasLoaded | RF_LoadCompleted);
					Created->SetFlags(RF_WasLoaded | RF_LoadCompleted);
				});
				const FString CreatedPath = Created->GetPathName();

				const FAgentToolCallRollback Rollback = Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("CreatedKept"), IsValid(Created));
				TestTrue(TEXT("ReportsTheAssetNotRolledBack"), Rollback.Reports.ContainsByPredicate(
					[&CreatedPath](const FAgentRecordRestoreReport& Report)
					{
						return Report.ObjectPath == CreatedPath
							&& Report.Outcome == EAgentRecordRestoreOutcome::SkippedKeptCreated;
					}));
			});

			It(TEXT("frees the name of a subobject created in the window when aborted"), [this]
			{
				// A widget added to an existing widget tree is one of these: a retry
				// that adds it again by name must not find the destroyed one there.
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				EditInSpan(TEXT("conv-1-call"), [this, &Created]
				{
					Created = NewObject<UAgentUndoTestObject>(
						Object.Get(), TEXT("CreatedChild"), RF_Transactional);
				});
				if (!TestNotNull(TEXT("Created"), Created) || !Created)
				{
					return;
				}
				const FString CreatedPath = Created->GetPathName();

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("ReportsTheNameFree"), Rollback.Reports.ContainsByPredicate(
					[&CreatedPath](const FAgentRecordRestoreReport& Report)
					{
						return Report.ObjectPath == CreatedPath
							&& Report.Outcome == EAgentRecordRestoreOutcome::DestroyedCreated
							&& Report.bNameReleased;
					}));

				TestFalse(TEXT("CreatedDestroyed"), IsValid(Created));
				TestNull(
					TEXT("NameFree"), FindObject<UObject>(Object.Get(), TEXT("CreatedChild")));
			});

			It(TEXT("destroys on abort an object made transactional after another call closed"),
				[this]
			{
				// Finalizing a call flushes every open call's creations, often
				// before an object is made transactional after construction.
				if (!TestTrue(TEXT("Opened"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&Created]
				{
					Created = NewObject<UAgentUndoTestObject>(GetTransientPackage());
				});
				if (!TestTrue(TEXT("OtherCommitted"), CommitOneMutation(TEXT("conv-2"))))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [Created]
				{
					Created->SetFlags(RF_Transactional);
				});

				Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestFalse(TEXT("CreatedDestroyed"), IsValid(Created));
			});

			It(TEXT("keeps on abort an object created before an editor reset and made "
				"transactional after it"), [this]
			{
				// The reset keeps everything the call did before it, this creation too.
				AddExpectedError(TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains, 1);
				if (!TestTrue(TEXT("Opened"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				EditInSpan(TEXT("conv-1-call"), [this, &Created]
				{
					Created = NewObject<UAgentUndoTestObject>(GetTransientPackage());
					ResetCaptureBuffer(TEXT("conv-1-call"));
				});
				EditInSpan(TEXT("conv-1-call"), [Created]
				{
					Created->SetFlags(RF_Transactional);
				});

				Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("CreatedKept"), IsValid(Created));
			});

			It(TEXT("keeps on abort an object holding another call's kept edit that it made "
				"transactional later"), [this]
			{
				// Destroying the outer would take the inner, and the kept edit to it, along.
				if (!TestTrue(TEXT("CreatorOpened"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Outer = nullptr;
				UAgentUndoTestObject* Inner = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&Outer, &Inner]
				{
					Outer = NewObject<UAgentUndoTestObject>(GetTransientPackage());
					Inner = NewObject<UAgentUndoTestObject>(
						Outer, NAME_None, RF_Transactional);
				});
				if (!TestTrue(TEXT("EditorOpened"), Recorder->BeginToolCall(
					TEXT("conv-2-call"), TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					Recorder->DiscardToolCall(TEXT("conv-1-call"));
					return;
				}
				EditInSpan(TEXT("conv-2-call"), [Inner]
				{
					Inner->Modify();
					Inner->IntValue = 7;
				});
				Recorder->DiscardToolCall(TEXT("conv-2-call"));
				EditInSpan(TEXT("conv-1-call"), [Outer]
				{
					Outer->SetFlags(RF_Transactional);
				});

				Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestTrue(TEXT("OuterKept"), IsValid(Outer));
				TestEqual(TEXT("KeptEdit"), Inner->IntValue, 7);
			});

			It(TEXT("keeps an object created between its own spans when aborted"), [this]
			{
				// Only work done with the call's buffer installed is the call's.
				// A creation between spans belongs to whoever was editing then,
				// so rollback must leave it alone.
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
				});
				UAgentUndoTestObject* BetweenSpans =
					NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);

				(void)Recorder->AbortToolCall(TEXT("conv-1-call"));

				(void)TestTrue(TEXT("BetweenSpansKept"), IsValid(BetweenSpans));
				ExpectInitialState();
			});

			It(TEXT("keeps an object another call created when aborted"), [this]
			{
				// Every open call's tracker sees every creation, so the one whose
				// buffer is installed has to be the only one that claims it.
				if (!TestTrue(TEXT("Opened1"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				if (!TestTrue(TEXT("Opened2"),
					Recorder->BeginToolCall(TEXT("conv-2-call"), TEXT("conv-2"), TEXT("other-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* SecondCallsObject = nullptr;
				EditInSpan(TEXT("conv-2-call"), [&SecondCallsObject]
				{
					SecondCallsObject = NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);
				});

				(void)Recorder->AbortToolCall(TEXT("conv-1-call"));

				(void)TestTrue(
					TEXT("OtherCallsObjectKept"), IsValid(SecondCallsObject));
				Recorder->DiscardToolCall(TEXT("conv-2-call"));
			});

			It(TEXT("skips a record a call that captured later has committed when aborted"), [this]
			{
				// The committed call's pre-state is this call's edit. Rolling back
				// here would wipe the committed edit, and undoing it later would
				// hand the failed call's edit straight back.
				if (!TestTrue(TEXT("FirstBegan"),
					BeginCallSettingIntValue(TEXT("first-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallSettingIntValue(TEXT("second-call"), TEXT("conv-1"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("second-call"));

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("first-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestEqual(TEXT("CommittedEditKept"), Object->IntValue, 20);
			});

			It(TEXT("restores a record a call that captured earlier has committed when aborted"),
				[this]
			{
				// The committed call's edit is already in this call's pre-state,
				// so rolling back returns the object to that edit.
				if (!TestTrue(TEXT("FirstBegan"),
					BeginCallSettingIntValue(TEXT("first-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallSettingIntValue(TEXT("second-call"), TEXT("conv-1"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("first-call"));

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("second-call")).Reports,
					EAgentRecordRestoreOutcome::Restored);
				TestEqual(TEXT("CommittedEditKept"), Object->IntValue, 10);
			});

			It(TEXT("skips a record a later re-edit by a committed call holds when aborted"),
				[this]
			{
				if (!TestTrue(TEXT("OtherBegan"),
					BeginCallSettingIntValue(TEXT("other-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("AbortedBegan"),
					BeginCallSettingIntValue(TEXT("aborted-call"), TEXT("conv-1"), 20)))
				{
					return;
				}
				EditInSpan(TEXT("other-call"), [this]
				{
					Object->Modify();
					Object->IntValue = 30;
				});
				Recorder->FinalizeToolCall(TEXT("other-call"));

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("aborted-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestEqual(TEXT("OtherCallsSecondEditKept"), Object->IntValue, 30);
			});

			It(TEXT("skips a record a call still capturing took later when aborted"), [this]
			{
				if (!TestTrue(TEXT("FirstBegan"),
					BeginCallSettingIntValue(TEXT("first-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallSettingIntValue(TEXT("second-call"), TEXT("conv-2"), 20)))
				{
					return;
				}

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("first-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestEqual(TEXT("InFlightEditKept"), Object->IntValue, 20);
				Recorder->DiscardToolCall(TEXT("second-call"));
			});

			It(TEXT("keeps an object it created once a later call has captured it when aborted"),
				[this]
			{
				// What a call creates is recorded when its tracker flushes, but it
				// was created before the later call captured it, and that order is
				// what decides whether destroying it would wipe the later edit.
				UAgentUndoTestObject* Created =
					BeginCallCreatingObject(TEXT("first-call"), TEXT("conv-1"));
				if (!TestNotNull(TEXT("Created"), Created))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallEditing(TEXT("second-call"), TEXT("conv-1"), *Created, 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("second-call"));

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("first-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestTrue(TEXT("CreatedKept"), IsValid(Created));
			});

			It(TEXT("keeps an object it created and edited again after a later call captured it"),
				[this]
			{
				// The second edit records the object after the later call did.
				// The record is a creation all the same, so it orders by when the
				// object was created, which is still before the later capture.
				UAgentUndoTestObject* Created =
					BeginCallCreatingObject(TEXT("first-call"), TEXT("conv-1"));
				if (!TestNotNull(TEXT("Created"), Created))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallEditing(TEXT("second-call"), TEXT("conv-1"), *Created, 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("second-call"));
				EditInSpan(TEXT("first-call"), [Created]
				{
					Created->Modify();
					Created->IntValue = 30;
				});

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("first-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestTrue(TEXT("CreatedKept"), IsValid(Created));
			});

			It(TEXT("keeps an object it created once a call still capturing built inside it"),
				[this]
			{
				// What the capturing call creates waits in its tracker until it
				// closes. Destroying this call's object would take the capturing
				// call's inner with it, leaving that call a record it can never
				// account for.
				UAgentUndoTestObject* CreatedOuter =
					BeginCallCreatingObject(TEXT("first-call"), TEXT("conv-1"));
				if (!TestNotNull(TEXT("CreatedOuter"), CreatedOuter))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					Recorder->BeginToolCall(
						TEXT("second-call"), TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* CapturingCallsInner = nullptr;
				EditInSpan(TEXT("second-call"), [&CapturingCallsInner, CreatedOuter]
				{
					CapturingCallsInner = NewObject<UAgentUndoTestObject>(CreatedOuter);
					CapturingCallsInner->SetFlags(RF_Transactional);
				});

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("first-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestTrue(TEXT("CreatedOuterAlive"), IsValid(CreatedOuter));
				TestTrue(TEXT("CapturingCallsInnerAlive"), IsValid(CapturingCallsInner));
				Recorder->DiscardToolCall(TEXT("second-call"));
			});

			It(TEXT("queues an entry and keeps the modifications when committed"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1")))) return;

				ExpectMutatedState();
				(void)TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 1);
				(void)TestEqual(
					TEXT("OtherConversationEmpty"), Recorder->GetEntryCount(TEXT("conv-2")), 0);
			});

			It(TEXT("queues nothing when a window with no modifications is committed"), [this]
			{
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));
				(void)TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});

			It(TEXT("queues nothing when the window only saved an object it left unchanged"), [this]
			{
				const FString CallId = CallIdFor(TEXT("conv-1"));
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(CallId, TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(CallId, [this]
				{
					Object->Modify();
				});

				Recorder->FinalizeToolCall(CallId);

				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});

			It(TEXT("queues nothing for an unchanged object saved in a clean package"),
				[this]
			{
				UPackage* Package = CreatePackage(*FString::Printf(
					TEXT("/Temp/AgentUndoRecorderSpec/Clean_%ls"),
					*FGuid::NewGuid().ToString(EGuidFormats::Digits)));
				if (!TestNotNull(TEXT("Package"), Package))
				{
					return;
				}
				TStrongObjectPtr<UAgentUndoTestObject> ObjectInPackage(
					NewObject<UAgentUndoTestObject>(Package));
				ObjectInPackage->SetFlags(RF_Transactional);
				Package->SetDirtyFlag(false);
				const FString CallId = CallIdFor(TEXT("conv-1"));
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(CallId, TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(CallId, [&ObjectInPackage]
				{
					ObjectInPackage->Modify();
				});
				const bool bPackageDirtied = Package->IsDirty();

				Recorder->FinalizeToolCall(CallId);

				TestTrue(TEXT("PackageDirtied"), bPackageDirtied);
				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				TestTrue(
					TEXT("NoPackagesReported"),
					Recorder->GetTouchedPackageNames(TEXT("conv-1")).IsEmpty());
				Package->SetDirtyFlag(false);
			});

			It(TEXT("queues an entry naming a clean package the window only marked dirty"),
				[this]
			{
				// As an editing library does when it changes an asset without Modify().
				UPackage* Package = CreatePackage(*FString::Printf(
					TEXT("/Temp/AgentUndoRecorderSpec/Dirtied_%ls"),
					*FGuid::NewGuid().ToString(EGuidFormats::Digits)));
				if (!TestNotNull(TEXT("Package"), Package))
				{
					return;
				}
				TStrongObjectPtr<UAgentUndoTestObject> ObjectInPackage(
					NewObject<UAgentUndoTestObject>(Package));
				ObjectInPackage->SetFlags(RF_Transactional);
				Package->SetDirtyFlag(false);
				const FString CallId = CallIdFor(TEXT("conv-1"));
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(CallId, TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(CallId, [&ObjectInPackage]
				{
					ObjectInPackage->MarkPackageDirty();
				});

				Recorder->FinalizeToolCall(CallId);

				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 1);
				TestTrue(
					TEXT("PackageReported"),
					Recorder->GetTouchedPackageNames(TEXT("conv-1")).Contains(
						Package->GetName()));
				Package->SetDirtyFlag(false);
			});

			It(TEXT("queues nothing for a call that leaves an earlier entry's edit unchanged"),
				[this]
			{
				if (!TestTrue(TEXT("FirstCommitted"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondCommitted"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}

				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 1);
			});

			It(TEXT("keeps a record whose object a later call put back to its captured state"),
				[this]
			{
				// The later call's pre-state is this call's edit, so dropping this
				// record would leave that edit as the oldest state an undo restores.
				SetInitialState();
				if (!TestTrue(TEXT("FirstBegan"),
					BeginCallSettingIntValue(TEXT("first-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallSettingIntValue(TEXT("second-call"), TEXT("conv-1"), 1)))
				{
					return;
				}

				Recorder->FinalizeToolCall(TEXT("first-call"));
				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 1);
				Recorder->FinalizeToolCall(TEXT("second-call"));
				TestEqual(TEXT("BothEntriesQueued"), Recorder->GetEntryCount(TEXT("conv-1")), 2);
				TestTrue(TEXT("SecondUndone"), Recorder->UndoLastEntry(TEXT("conv-1")).IsSet());
				TestEqual(TEXT("SecondCallsEditRestored"), Object->IntValue, 10);
				TestTrue(TEXT("FirstUndone"), Recorder->UndoLastEntry(TEXT("conv-1")).IsSet());

				TestEqual(TEXT("OriginalValueRestored"), Object->IntValue, 1);
			});

			It(TEXT("refuses to capture twice under one tool call id"), [this]
			{
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				(void)TestTrue(
					TEXT("SecondOpenFails"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("other-tool")).HasError());
				(void)Recorder->AbortToolCall(TEXT("conv-1-call"));
			});

			It(TEXT("discards the open window without rolling back or queueing anything"), [this]
			{
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
				});

				Recorder->DiscardToolCall(TEXT("conv-1-call"));

				(void)TestFalse(TEXT("WindowClosed"),
					Recorder->IsToolCallOpen(TEXT("conv-1-call")));
				ExpectMutatedState();
				(void)TestEqual(
					TEXT("NothingQueued"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});
		});

		Describe(TEXT("GetCaptureBuffer"), [this]
		{
			It(TEXT("names a buffer the editor is not using while the call captures"), [this]
			{
				// Handed out, not installed: whoever runs the call's spans is
				// what puts it at GEditor->Trans.
				if (!TestTrue(TEXT("Began"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}

				TestTrue(
					TEXT("BufferReturned"),
					Recorder->GetCaptureBuffer(TEXT("conv-1-call")).IsValid());
				TestNotEqual(
					TEXT("NotInstalledByTheRecorder"),
					Recorder->GetCaptureBuffer(TEXT("conv-1-call")).Get(),
					GEditor ? ToRawPtr(GEditor->Trans) : nullptr);

				Recorder->DiscardToolCall(TEXT("conv-1-call"));
			});

			It(TEXT("names nothing for a call that is not capturing"), [this]
			{
				TestFalse(
					TEXT("NoBuffer"),
					Recorder->GetCaptureBuffer(TEXT("conv-1-call")).IsValid());
			});

			It(TEXT("names nothing once the call is finalized"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}

				TestFalse(
					TEXT("NoBuffer"),
					Recorder->GetCaptureBuffer(TEXT("conv-1-call")).IsValid());
			});

			It(TEXT("kills the handle taken during a window when that window closes"), [this]
			{
				// A tool call keeps this handle and reinstalls the buffer on
				// later ticks. If it stayed alive past its window, those edits
				// would land in a buffer wired to no store, or worse to the next
				// window's.
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				const TWeakObjectPtr<UTransactor> HandleFromFirstWindow =
					Recorder->GetCaptureBuffer(TEXT("conv-1-call"));
				if (!TestTrue(TEXT("HandleTaken"), HandleFromFirstWindow.IsValid()))
				{
					return;
				}

				Recorder->DiscardToolCall(TEXT("conv-1-call"));

				TestFalse(TEXT("HandleDead"), HandleFromFirstWindow.IsValid());
			});

			It(TEXT("gives a later window a different buffer than the one before it"), [this]
			{
				// The handle has to name one window. Reusing a single buffer
				// would let a call that outlived its window record into the next
				// window's store, under another conversation and tool call.
				if (!TestTrue(TEXT("OpenedFirst"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				const TWeakObjectPtr<UTransactor> FirstBuffer = Recorder->GetCaptureBuffer(TEXT("conv-1-call"));
				Recorder->DiscardToolCall(TEXT("conv-1-call"));

				if (!TestTrue(TEXT("OpenedSecond"),
					Recorder->BeginToolCall(TEXT("conv-2-call"), TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				const TWeakObjectPtr<UTransactor> SecondBuffer = Recorder->GetCaptureBuffer(TEXT("conv-2-call"));

				TestTrue(TEXT("SecondBufferLive"), SecondBuffer.IsValid());
				TestFalse(TEXT("FirstBufferDead"), FirstBuffer.IsValid());

				Recorder->DiscardToolCall(TEXT("conv-2-call"));
			});
		});

		Describe(TEXT("UndoLastEntry"), [this]
		{
			It(TEXT("restores the newest committed entry"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1")))) return;

				TOptional<TArray<FAgentRecordRestoreReport>> Reports =
					Recorder->UndoLastEntry(TEXT("conv-1"));

				(void)TestTrue(TEXT("ReportsReturned"), Reports.IsSet());
				ExpectInitialState();
				(void)TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});

			It(TEXT("skips a record a later conversation's entry still holds"), [this]
			{
				// Entries from every conversation share one queue but are undone a
				// conversation at a time. Restoring the older entry here would put
				// back the value the newer one replaced, and undoing the newer one
				// afterwards would hand that rejected value straight back.
				if (!TestTrue(TEXT("FirstCommitted"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				const int32 ValueFromFirst = Object->IntValue;
				if (!TestTrue(TEXT("SecondCommitted"),
					CommitIntValueChange(TEXT("conv-2"), 4242)))
				{
					return;
				}

				TOptional<TArray<FAgentRecordRestoreReport>> Reports =
					Recorder->UndoLastEntry(TEXT("conv-1"));

				if (TestTrue(TEXT("ReportsReturned"), Reports.IsSet())
					&& TestEqual(TEXT("ReportCount"), Reports->Num(), 1))
				{
					TestEqual(
						TEXT("Outcome"),
						(*Reports)[0].Outcome,
						EAgentRecordRestoreOutcome::SkippedSuperseded);
				}
				TestEqual(TEXT("NewerEntrysValueKept"), Object->IntValue, 4242);

				// The newer conversation still restores its own pre-state, which is
				// the value the skipped entry wrote. That rejected edit therefore
				// stays applied - the leak the TODO on CollectHeldCaptures
				// names. A follow-up restoring in capture order ends at the
				// pre-agent value instead, and this assertion is what will catch it.
				TOptional<TArray<FAgentRecordRestoreReport>> NewerReports =
					Recorder->UndoLastEntry(TEXT("conv-2"));

				if (TestTrue(TEXT("NewerUndone"), NewerReports.IsSet())
					&& TestEqual(TEXT("NewerReportCount"), NewerReports->Num(), 1))
				{
					TestEqual(
						TEXT("NewerOutcome"),
						(*NewerReports)[0].Outcome,
						EAgentRecordRestoreOutcome::Restored);
				}
				TestEqual(
					TEXT("RejectedEditStillApplied"), Object->IntValue, ValueFromFirst);
			});

			It(TEXT("skips a record an entry queued before it captured later"), [this]
			{
				// Entries queue in the order calls finish. The second call
				// captured on top of the first one's edit, so restoring the first
				// call's pre-state here would wipe the second call's edit.
				if (!TestTrue(TEXT("FirstBegan"),
					BeginCallSettingIntValue(TEXT("first-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallSettingIntValue(TEXT("second-call"), TEXT("conv-1"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("second-call"));
				Recorder->FinalizeToolCall(TEXT("first-call"));

				TOptional<TArray<FAgentRecordRestoreReport>> Reports =
					Recorder->UndoLastEntry(TEXT("conv-1"));

				if (TestTrue(TEXT("ReportsReturned"), Reports.IsSet()))
				{
					ExpectSingleOutcome(*Reports, EAgentRecordRestoreOutcome::SkippedSuperseded);
				}
				TestEqual(TEXT("LaterCaptureKept"), Object->IntValue, 20);
			});

			It(TEXT("skips a record a call that edited the object again later has committed"),
				[this]
			{
				// The other call captured first but edited the object again after
				// this entry's call captured it. Restoring this entry would wipe
				// that second edit, which nothing has undone.
				if (!TestTrue(TEXT("OtherBegan"),
					BeginCallSettingIntValue(TEXT("conv-1-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("ThisBegan"),
					BeginCallSettingIntValue(TEXT("conv-2-call"), TEXT("conv-2"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("conv-2-call"));
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					Object->IntValue = 30;
				});
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));

				TOptional<TArray<FAgentRecordRestoreReport>> Reports =
					Recorder->UndoLastEntry(TEXT("conv-2"));

				if (TestTrue(TEXT("ReportsReturned"), Reports.IsSet()))
				{
					ExpectSingleOutcome(*Reports, EAgentRecordRestoreOutcome::SkippedSuperseded);
				}
				TestEqual(TEXT("OtherCallsSecondEditKept"), Object->IntValue, 30);
			});

			It(TEXT("restores a record an entry queued after it captured earlier"), [this]
			{
				// The other conversation's call captured first and finished last.
				// Its edit is already in this entry's pre-state, so nothing it
				// holds is overwritten by this restore.
				if (!TestTrue(TEXT("OtherBegan"),
					BeginCallSettingIntValue(TEXT("conv-2-call"), TEXT("conv-2"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("ThisBegan"),
					BeginCallSettingIntValue(TEXT("conv-1-call"), TEXT("conv-1"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));
				Recorder->FinalizeToolCall(TEXT("conv-2-call"));

				TOptional<TArray<FAgentRecordRestoreReport>> Reports =
					Recorder->UndoLastEntry(TEXT("conv-1"));

				if (TestTrue(TEXT("ReportsReturned"), Reports.IsSet()))
				{
					ExpectSingleOutcome(*Reports, EAgentRecordRestoreOutcome::Restored);
				}
				TestEqual(TEXT("EarlierCaptureKept"), Object->IntValue, 10);
			});

			It(TEXT("restores over an edit made after the commit"), [this]
			{
				// An undo puts the object back the way the agent found it
				// whatever has happened to it since. Nothing weighs a later edit
				// against the agent's, because editing an object the agent
				// touched is to be refused at the source instead.
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1")))) return;
				Object->IntValue = 7777;

				TOptional<TArray<FAgentRecordRestoreReport>> Reports =
					Recorder->UndoLastEntry(TEXT("conv-1"));

				if (TestTrue(TEXT("ReportsReturned"), Reports.IsSet())
					&& TestEqual(TEXT("ReportCount"), Reports->Num(), 1))
				{
					TestEqual(
						TEXT("Outcome"),
						(*Reports)[0].Outcome, EAgentRecordRestoreOutcome::Restored);
				}
				ExpectInitialState();
			});

			It(TEXT("returns unset for a conversation with no entries"), [this]
			{
				(void)TestFalse(
					TEXT("NoEntries"), Recorder->UndoLastEntry(TEXT("conv-none")).IsSet());
			});
		});

		Describe(TEXT("UndoAllEntries"), [this]
		{
			It(TEXT("frees the name of an asset a committed entry created"), [this]
			{
				// Rejecting the conversation runs this; an agent that rebuilds the
				// rejected work has to be able to create the asset again by name.
				const FScopedAssetPackage AssetPackage;
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&Created, &AssetPackage]
				{
					Created = NewCreatedAsset(*AssetPackage);
				});
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));
				if (!TestTrue(TEXT("CreatedKeptByCommit"), IsValid(Created)))
				{
					return;
				}

				Recorder->UndoAllEntries(TEXT("conv-1"));

				TestCreatedAssetReleased(*AssetPackage, *Created);
			});

			It(TEXT("keeps an object another entry created inside an asset an entry created and "
				"saved"), [this]
			{
				// Undone together, the entry that kept the asset has to spare what the other
				// entry built inside it, or the saved asset loses part of itself.
				const FScopedAssetPackage AssetPackage;
				const FString AssetCallId = TEXT("conv-1-asset-call");
				const FString InnerCallId = TEXT("conv-1-inner-call");
				if (!TestTrue(TEXT("OpenedAssetCall"),
					Recorder->BeginToolCall(
						AssetCallId, TEXT("conv-1"), TEXT("test-tool")).HasValue())
					|| !TestTrue(TEXT("OpenedInnerCall"),
						Recorder->BeginToolCall(
							InnerCallId, TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* Created = nullptr;
				UAgentUndoTestObject* CreatedInner = nullptr;
				EditInSpan(AssetCallId, [&Created, &AssetPackage]
				{
					Created = NewCreatedAsset(*AssetPackage);
				});
				if (!TestNotNull(TEXT("Created"), Created) || !Created)
				{
					return;
				}
				EditInSpan(InnerCallId, [&Created, &CreatedInner]
				{
					CreatedInner = NewObject<UAgentUndoTestObject>(
						Created, TEXT("CreatedInner"), RF_Transactional);
				});
				Recorder->FinalizeToolCall(InnerCallId);
				EditInSpan(AssetCallId, [&AssetPackage, &Created]
				{
					// What a save leaves on the package and on the asset it writes.
					AssetPackage->SetFlags(RF_WasLoaded | RF_LoadCompleted);
					Created->SetFlags(RF_WasLoaded | RF_LoadCompleted);
				});
				Recorder->FinalizeToolCall(AssetCallId);
				ON_SCOPE_EXIT
				{
					Created->ClearFlags(RF_Public | RF_Standalone);
					Created->MarkAsGarbage();
				};

				Recorder->UndoAllEntries(TEXT("conv-1"));

				TestTrue(TEXT("CreatedKept"), IsValid(Created));
				TestTrue(TEXT("InnerKept"), IsValid(CreatedInner));
			});

			It(TEXT("skips a record a later conversation's entry still holds"), [this]
			{
				// The production reject path. Restoring conv-1 here would put back
				// the value conv-2 replaced, and undoing conv-2 afterwards would
				// hand that rejected value straight back.
				if (!TestTrue(TEXT("FirstCommitted"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondCommitted"), CommitIntValueChange(TEXT("conv-2"), 4242)))
				{
					return;
				}
				const int32 ValueAfterBoth = Object->IntValue;

				TArray<FAgentRecordRestoreReport> Reports =
					Recorder->UndoAllEntries(TEXT("conv-1"));

				if (TestEqual(TEXT("ReportCount"), Reports.Num(), 1))
				{
					TestEqual(
						TEXT("Outcome"),
						Reports[0].Outcome, EAgentRecordRestoreOutcome::SkippedSuperseded);
				}
				TestEqual(TEXT("NewerEntrysValueKept"), Object->IntValue, ValueAfterBoth);
			});

			It(TEXT("returns an object its overlapping calls both edited to the pre-agent state"),
				[this]
			{
				// The second call captured on top of the first and finished
				// first, so it is queued first. Undoing in queue order would end
				// on the first call's edit, which is the second call's pre-state.
				if (!TestTrue(TEXT("FirstBegan"),
					BeginCallSettingIntValue(TEXT("first-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallSettingIntValue(TEXT("second-call"), TEXT("conv-1"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("second-call"));
				Recorder->FinalizeToolCall(TEXT("first-call"));

				TArray<FAgentRecordRestoreReport> Reports =
					Recorder->UndoAllEntries(TEXT("conv-1"));

				if (TestEqual(TEXT("ReportCount"), Reports.Num(), 2))
				{
					TestEqual(
						TEXT("FirstOutcome"),
						Reports[0].Outcome, EAgentRecordRestoreOutcome::Restored);
					TestEqual(
						TEXT("SecondOutcome"),
						Reports[1].Outcome, EAgentRecordRestoreOutcome::Restored);
				}
				ExpectInitialState();
				TestEqual(TEXT("QueueEmptied"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});

			It(TEXT("restores a record that a later-queued entry captured before it"),
				[this]
			{
				if (!TestTrue(TEXT("OtherBegan"),
					BeginCallSettingIntValue(TEXT("conv-2-call"), TEXT("conv-2"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("ThisBegan"),
					BeginCallSettingIntValue(TEXT("conv-1-call"), TEXT("conv-1"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));
				Recorder->FinalizeToolCall(TEXT("conv-2-call"));

				ExpectSingleOutcome(
					Recorder->UndoAllEntries(TEXT("conv-1")),
					EAgentRecordRestoreOutcome::Restored);
				TestEqual(TEXT("OtherConversationsEditKept"), Object->IntValue, 10);
			});

			It(TEXT("skips a record the open capture window still holds"), [this]
			{
				// A window open now captured its objects after every queued entry,
				// so a reject arriving mid-call must not restore over it.
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1")))) return;
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-2-call"), TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-2-call"), [this]
				{
					Object->Modify();
					Object->IntValue = 4242;
				});

				TArray<FAgentRecordRestoreReport> Reports =
					Recorder->UndoAllEntries(TEXT("conv-1"));

				if (TestEqual(TEXT("ReportCount"), Reports.Num(), 1))
				{
					TestEqual(
						TEXT("Outcome"),
						Reports[0].Outcome, EAgentRecordRestoreOutcome::SkippedSuperseded);
				}
				TestEqual(TEXT("InFlightEditKept"), Object->IntValue, 4242);
				(void)Recorder->AbortToolCall(TEXT("conv-2-call"));
			});

			It(TEXT("skips a created record the open window has built inside"), [this]
			{
				// What the open window creates waits in its tracker until the
				// window closes. Destroying the earlier entry's actor would take
				// the component the window just added to it, leaving the window
				// a record it can never account for.
				if (!TestTrue(TEXT("Opened1"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* CreatedOuter = nullptr;
				EditInSpan(TEXT("conv-1-call"), [&CreatedOuter]
				{
					CreatedOuter = NewObject<UAgentUndoTestObject>(
						GetTransientPackage(), NAME_None, RF_Transactional);
				});
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));

				if (!TestTrue(TEXT("Opened2"),
					Recorder->BeginToolCall(TEXT("conv-2-call"), TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UAgentUndoTestObject* WindowInner = nullptr;
				// Made transactional after construction, so the engine does not
				// save it into the window's transaction and only the tracker has it.
				EditInSpan(TEXT("conv-2-call"), [&WindowInner, CreatedOuter]
				{
					WindowInner = NewObject<UAgentUndoTestObject>(CreatedOuter);
					WindowInner->SetFlags(RF_Transactional);
				});

				TArray<FAgentRecordRestoreReport> Reports =
					Recorder->UndoAllEntries(TEXT("conv-1"));

				if (TestEqual(TEXT("ReportCount"), Reports.Num(), 1))
				{
					TestEqual(
						TEXT("Outcome"),
						Reports[0].Outcome, EAgentRecordRestoreOutcome::SkippedSuperseded);
				}
				TestTrue(TEXT("CreatedOuterAlive"), IsValid(CreatedOuter));
				TestTrue(TEXT("WindowInnerAlive"), IsValid(WindowInner));
				(void)Recorder->DiscardToolCall(TEXT("conv-2-call"));
			});

			It(TEXT("undoes every committed entry for a conversation and empties its queue"),
				[this]
			{
				if (!TestTrue(TEXT("Committed1"), CommitOneMutation(TEXT("conv-1")))) return;
				SetInitialState();
				if (!TestTrue(TEXT("Committed2"), CommitOneMutation(TEXT("conv-1")))) return;
				(void)TestEqual(TEXT("TwoEntries"), Recorder->GetEntryCount(TEXT("conv-1")), 2);

				TArray<FAgentRecordRestoreReport> Reports =
					Recorder->UndoAllEntries(TEXT("conv-1"));

				(void)TestTrue(TEXT("ReportsReturned"), Reports.Num() >= 1);
				(void)TestEqual(
					TEXT("QueueEmptied"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				ExpectInitialState();
			});

			It(TEXT("leaves other conversations untouched"), [this]
			{
				if (!TestTrue(TEXT("Committed1"), CommitOneMutation(TEXT("conv-1")))) return;
				SetInitialState();
				if (!TestTrue(TEXT("Committed2"), CommitOneMutation(TEXT("conv-2")))) return;

				(void)Recorder->UndoAllEntries(TEXT("conv-1"));

				(void)TestEqual(TEXT("Conv1Emptied"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				(void)TestEqual(TEXT("Conv2Kept"), Recorder->GetEntryCount(TEXT("conv-2")), 1);
			});
		});

		Describe(TEXT("OnEntriesChanged"), [this]
		{
			It(TEXT("notifies with the conversation id on commit and on undo"), [this]
			{
				TArray<FString> Notified;
				Recorder->OnEntriesChanged().AddLambda(
					[&Notified](const TArray<FString>& ConversationIds)
					{
						Notified.Append(ConversationIds);
					});

				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				(void)TestTrue(TEXT("NotifiedOnCommit"), Notified.Contains(TEXT("conv-1")));

				Notified.Reset();
				(void)Recorder->UndoAllEntries(TEXT("conv-1"));
				(void)TestTrue(TEXT("NotifiedOnUndo"), Notified.Contains(TEXT("conv-1")));
			});

			It(TEXT("does not notify from the destructor while entries are dropped"), [this]
			{
				bool bNotified = false;
				Recorder->OnEntriesChanged().AddLambda(
					[&bNotified](const TArray<FString>&)
					{
						bNotified = true;
					});
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				bNotified = false;

				// Destroying the recorder with queued entries must not call back
				// into a client that may itself be mid-teardown.
				Recorder.Reset();

				(void)TestFalse(TEXT("NoTeardownNotify"), bNotified);
				Recorder = MakeShared<FAgentUndoRecorder>();
			});

			It(TEXT("notifies every subscriber until its subscription is removed"), [this]
			{
				int32 FirstNotifyCount = 0;
				int32 SecondNotifyCount = 0;
				const FDelegateHandle FirstHandle = Recorder->OnEntriesChanged().AddLambda(
					[&FirstNotifyCount](const TArray<FString>&)
					{
						++FirstNotifyCount;
					});
				const FDelegateHandle SecondHandle = Recorder->OnEntriesChanged().AddLambda(
					[&SecondNotifyCount](const TArray<FString>&)
					{
						++SecondNotifyCount;
					});
				ON_SCOPE_EXIT
				{
					Recorder->OnEntriesChanged().Remove(FirstHandle);
					Recorder->OnEntriesChanged().Remove(SecondHandle);
				};
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				TestEqual(TEXT("FirstNotifiedOnCommit"), FirstNotifyCount, 1);
				TestEqual(TEXT("SecondNotifiedOnCommit"), SecondNotifyCount, 1);

				Recorder->OnEntriesChanged().Remove(FirstHandle);
				Recorder->UndoAllEntries(TEXT("conv-1"));

				TestEqual(TEXT("FirstNotNotifiedAfterRemoval"), FirstNotifyCount, 1);
				TestEqual(TEXT("SecondNotifiedOnUndo"), SecondNotifyCount, 2);
			});
		});

		Describe(TEXT("BeginRecording"), [this]
		{
			It(TEXT("returns null for a call that names no conversation"), [this]
			{
				AddExpectedMessage(TEXT("names no conversation"), ELogVerbosity::Warning,
					EAutomationExpectedMessageFlags::Contains, 1);

				const TUniquePtr<IToolCallRecording> Recording =
					BeginRecordingOfUnregisteredTool(FString());

				TestNull(TEXT("Recording"), Recording.Get());
				TestFalse(TEXT("Capturing"), Recorder->IsAnyToolCallOpen());
			});

			It(TEXT("returns null for a registered tool annotated as only reading"), [this]
			{
				const TSharedRef<FFakeToolset> Toolset =
					MakeShared<FFakeToolset>(TEXT("AgentUndoRecorderSpecReadOnly"));
				if (!RegisterAnnotatedToolset(Toolset, TEXT("read")))
				{
					return;
				}
				ON_SCOPE_EXIT
				{
					FToolsetRegistry::Get()->UnregisterToolset(Toolset);
				};

				const TUniquePtr<IToolCallRecording> Recording = Recorder->BeginRecording(
					TEXT("conv-1"), TEXT("AgentUndoRecorderSpecReadOnly.SomeTool"));

				TestNull(TEXT("Recording"), Recording.Get());
				TestFalse(TEXT("Capturing"), Recorder->IsAnyToolCallOpen());
			});

			It(TEXT("records a registered tool annotated as writing"), [this]
			{
				const TSharedRef<FFakeToolset> Toolset =
					MakeShared<FFakeToolset>(TEXT("AgentUndoRecorderSpecWriting"));
				if (!RegisterAnnotatedToolset(Toolset, TEXT("write")))
				{
					return;
				}
				ON_SCOPE_EXIT
				{
					FToolsetRegistry::Get()->UnregisterToolset(Toolset);
				};

				const TUniquePtr<IToolCallRecording> Recording = Recorder->BeginRecording(
					TEXT("conv-1"), TEXT("AgentUndoRecorderSpecWriting.SomeTool"));

				TestNotNull(TEXT("Recording"), Recording.Get());
				TestTrue(TEXT("Capturing"), Recorder->IsConversationCapturing(TEXT("conv-1")));
			});

			It(TEXT("returns null while the editor has a transaction of its own open"), [this]
			{
				if (!TestNotNull(TEXT("Editor"), GEditor))
				{
					return;
				}
				AddExpectedMessage(TEXT("another transaction is active"), ELogVerbosity::Warning,
					EAutomationExpectedMessageFlags::Contains, 1);
				const int32 TransactionIndex = GEditor->BeginTransaction(
					FText::FromString(TEXT("AgentUndoRecorderSpec user edit")));

				const TUniquePtr<IToolCallRecording> Recording =
					BeginRecordingOfUnregisteredTool(TEXT("conv-1"));

				GEditor->CancelTransaction(TransactionIndex);
				TestNull(TEXT("Recording"), Recording.Get());
				TestFalse(TEXT("Capturing"), Recorder->IsAnyToolCallOpen());
			});

			It(TEXT("gives overlapping recordings of one conversation their own captures"), [this]
			{
				const TUniquePtr<IToolCallRecording> First =
					BeginRecordingOfUnregisteredTool(TEXT("conv-1"));
				const TUniquePtr<IToolCallRecording> Second =
					BeginRecordingOfUnregisteredTool(TEXT("conv-1"));
				if (!TestNotNull(TEXT("First"), First.Get())
					|| !TestNotNull(TEXT("Second"), Second.Get()))
				{
					return;
				}

				TestTrue(TEXT("FirstHasBuffer"), First->GetCaptureBuffer().IsValid());
				TestTrue(TEXT("SecondHasBuffer"), Second->GetCaptureBuffer().IsValid());
				TestNotEqual(TEXT("DistinctBuffers"),
					First->GetCaptureBuffer().Get(), Second->GetCaptureBuffer().Get());
			});
		});

		Describe(TEXT("a recording"), [this]
		{
			It(TEXT("queues the call as one entry of its conversation when kept"), [this]
			{
				const TUniquePtr<IToolCallRecording> Recording =
					BeginRecordingOfUnregisteredTool(TEXT("conv-1"));
				if (!TestNotNull(TEXT("Recording"), Recording.Get()))
				{
					return;
				}
				MutateInRecordingSpan(*Recording);

				Recording->Keep();

				ExpectMutatedState();
				TestEqual(TEXT("OneEntry"), Recorder->GetEntryCount(TEXT("conv-1")), 1);
				TestFalse(TEXT("Closed"), Recorder->IsAnyToolCallOpen());
				TestFalse(TEXT("BufferReleased"), Recording->GetCaptureBuffer().IsValid());
			});

			It(TEXT("keeps the call's edits without an entry when discarded"), [this]
			{
				const TUniquePtr<IToolCallRecording> Recording =
					BeginRecordingOfUnregisteredTool(TEXT("conv-1"));
				if (!TestNotNull(TEXT("Recording"), Recording.Get()))
				{
					return;
				}
				MutateInRecordingSpan(*Recording);

				Recording->Discard();
				Recording->Keep();

				ExpectMutatedState();
				TestEqual(TEXT("NoEntry"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				TestFalse(TEXT("Closed"), Recorder->IsAnyToolCallOpen());
			});

			It(TEXT("keeps the call's edits without an entry when destroyed while open"), [this]
			{
				TUniquePtr<IToolCallRecording> Recording =
					BeginRecordingOfUnregisteredTool(TEXT("conv-1"));
				if (!TestNotNull(TEXT("Recording"), Recording.Get()))
				{
					return;
				}
				MutateInRecordingSpan(*Recording);

				Recording.Reset();

				ExpectMutatedState();
				TestEqual(TEXT("NoEntry"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				TestFalse(TEXT("Closed"), Recorder->IsAnyToolCallOpen());
			});

			It(TEXT("does nothing once the recorder is gone"), [this]
			{
				TUniquePtr<IToolCallRecording> Recording =
					BeginRecordingOfUnregisteredTool(TEXT("conv-1"));
				if (!TestNotNull(TEXT("Recording"), Recording.Get()))
				{
					return;
				}
				AddExpectedMessage(TEXT("discarding the capture"), ELogVerbosity::Warning,
					EAutomationExpectedMessageFlags::Contains, 1);

				Recorder.Reset();
				Recording->Keep();
				Recording->Discard();

				TestFalse(TEXT("NoBuffer"), Recording->GetCaptureBuffer().IsValid());
				Recording.Reset();
			});
		});

		Describe(TEXT("DiscardConversationToolCalls"), [this]
		{
			It(TEXT("closes only that conversation's calls, keeping their edits and its entries"),
				[this]
			{
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				SetInitialState();
				const FString ConversationCallId = TEXT("conv-1-open-call");
				const FString OtherConversationCallId = CallIdFor(TEXT("conv-2"));
				if (!TestTrue(TEXT("Opened"), Recorder->BeginToolCall(
						ConversationCallId, TEXT("conv-1"), TEXT("test-tool")).HasValue())
					|| !TestTrue(TEXT("OtherOpened"), Recorder->BeginToolCall(
						OtherConversationCallId, TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(ConversationCallId, [this]
				{
					Object->Modify();
					MutateState();
				});

				Recorder->DiscardConversationToolCalls(TEXT("conv-1"));

				TestFalse(TEXT("CallClosed"), Recorder->IsToolCallOpen(ConversationCallId));
				TestTrue(TEXT("OtherCallOpen"), Recorder->IsToolCallOpen(OtherConversationCallId));
				ExpectMutatedState();
				TestEqual(TEXT("EntryKept"), Recorder->GetEntryCount(TEXT("conv-1")), 1);
				Recorder->DiscardToolCall(OtherConversationCallId);
			});
		});

		Describe(TEXT("UAgentUndoSubsystem"), [this]
		{
			It(TEXT("installs the editor's shared recorder on the toolset registry"), [this]
			{
				const UAgentUndoSubsystem* Subsystem =
					GEditor ? GEditor->GetEditorSubsystem<UAgentUndoSubsystem>() : nullptr;
				FToolsetRegistry* Registry = FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("Subsystem"), Subsystem)
					|| !TestNotNull(TEXT("Registry"), Registry))
				{
					return;
				}
				const TSharedPtr<FAgentUndoRecorder> SharedRecorder = Subsystem->GetRecorder();

				TestTrue(TEXT("HasRecorder"), SharedRecorder.IsValid());
				TestTrue(TEXT("Installed"), Registry->GetToolCallRecorder() == SharedRecorder);
			});

			It(TEXT("installs a recorder on initialization and removes it on deinitialization"),
				[this]
			{
				FToolsetRegistry* Registry = FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("Registry"), Registry))
				{
					return;
				}
				const TSharedPtr<IToolCallRecorder> InstalledBefore =
					Registry->GetToolCallRecorder();
				ON_SCOPE_EXIT
				{
					Registry->SetToolCallRecorder(InstalledBefore);
				};
				const TStrongObjectPtr<UAgentUndoSubsystem> Subsystem(
					NewObject<UAgentUndoSubsystem>(GetTransientPackage()));
				FSubsystemCollection<UEditorSubsystem> Collection;

				Subsystem->Initialize(Collection);
				const TSharedPtr<FAgentUndoRecorder> CreatedRecorder = Subsystem->GetRecorder();
				TestTrue(TEXT("Created"), CreatedRecorder.IsValid());
				TestTrue(TEXT("Installed"), Registry->GetToolCallRecorder() == CreatedRecorder);
				Subsystem->Deinitialize();

				TestFalse(TEXT("Released"), Subsystem->GetRecorder().IsValid());
				TestFalse(TEXT("Removed"), Registry->GetToolCallRecorder().IsValid());
			});

			It(TEXT("leaves a recorder installed by another owner in place on deinitialization"),
				[this]
			{
				FToolsetRegistry* Registry = FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("Registry"), Registry))
				{
					return;
				}
				const TSharedPtr<IToolCallRecorder> InstalledBefore =
					Registry->GetToolCallRecorder();
				ON_SCOPE_EXIT
				{
					Registry->SetToolCallRecorder(InstalledBefore);
				};
				const TStrongObjectPtr<UAgentUndoSubsystem> Subsystem(
					NewObject<UAgentUndoSubsystem>(GetTransientPackage()));
				FSubsystemCollection<UEditorSubsystem> Collection;
				Subsystem->Initialize(Collection);
				Registry->SetToolCallRecorder(Recorder);

				Subsystem->Deinitialize();

				TestTrue(TEXT("OtherKept"), Registry->GetToolCallRecorder() == Recorder);
			});

			It(TEXT("drops what its recorder holds on deinitialization"), [this]
			{
				FToolsetRegistry* Registry = FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("Registry"), Registry))
				{
					return;
				}
				const TSharedPtr<IToolCallRecorder> InstalledBefore =
					Registry->GetToolCallRecorder();
				ON_SCOPE_EXIT
				{
					Registry->SetToolCallRecorder(InstalledBefore);
				};
				const TStrongObjectPtr<UAgentUndoSubsystem> Subsystem(
					NewObject<UAgentUndoSubsystem>(GetTransientPackage()));
				FSubsystemCollection<UEditorSubsystem> Collection;
				Subsystem->Initialize(Collection);
				Recorder = Subsystem->GetRecorder();
				if (!TestTrue(TEXT("Created"), Recorder.IsValid())
					|| !TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					Subsystem->Deinitialize();
					return;
				}
				if (!TestEqual(TEXT("EntryQueued"), Recorder->GetEntryCount(TEXT("conv-1")), 1))
				{
					Subsystem->Deinitialize();
					return;
				}

				Subsystem->Deinitialize();

				TestEqual(TEXT("EntriesDropped"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				ExpectMutatedState();
			});

			It(TEXT("notifies no subscriber of its recorder while deinitializing"), [this]
			{
				FToolsetRegistry* Registry = FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("Registry"), Registry))
				{
					return;
				}
				const TSharedPtr<IToolCallRecorder> InstalledBefore =
					Registry->GetToolCallRecorder();
				ON_SCOPE_EXIT
				{
					Registry->SetToolCallRecorder(InstalledBefore);
				};
				const TStrongObjectPtr<UAgentUndoSubsystem> Subsystem(
					NewObject<UAgentUndoSubsystem>(GetTransientPackage()));
				FSubsystemCollection<UEditorSubsystem> Collection;
				Subsystem->Initialize(Collection);
				Recorder = Subsystem->GetRecorder();
				int32 NotificationCount = 0;
				if (!TestTrue(TEXT("Created"), Recorder.IsValid()))
				{
					Subsystem->Deinitialize();
					return;
				}
				Recorder->OnEntriesChanged().AddLambda(
					[&NotificationCount](const TArray<FString>& ConversationIds)
					{
						++NotificationCount;
					});
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					Subsystem->Deinitialize();
					return;
				}
				if (!TestEqual(TEXT("EntryQueued"), Recorder->GetEntryCount(TEXT("conv-1")), 1))
				{
					Subsystem->Deinitialize();
					return;
				}
				NotificationCount = 0;

				Subsystem->Deinitialize();

				TestEqual(TEXT("Notifications"), NotificationCount, 0);
				TestEqual(TEXT("EntriesDropped"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});
		});

		Describe(TEXT("queue lifecycle"), [this]
		{
			It(TEXT("drops queues when PIE starts"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1")))) return;

				FAgentUndoRecorderTestAccessor::PreBeginPIE(*Recorder);

				(void)TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});

			It(TEXT("drops queues when the map changes"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1")))) return;

				FAgentUndoRecorderTestAccessor::MapChange(*Recorder);

				(void)TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});

			It(TEXT("drops queues before the editor cleanses the outgoing world"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}

				TStrongObjectPtr<UWorld> World(NewObject<UWorld>(GetTransientPackage()));
				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, World.Get());

				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				TestTrue(TEXT("NoTouchedPackages"), Recorder->GetTouchedPackageNames(TEXT("conv-1")).IsEmpty());
			});

			It(TEXT("keeps queues holding nothing in a sublevel the editor cleanses"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}

				TStrongObjectPtr<UWorld> World(NewObject<UWorld>(GetTransientPackage()));
				TStrongObjectPtr<ULevel> Level(NewObject<ULevel>(World.Get()));
				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Level.Get());

				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 1);
			});

			It(TEXT("drops an entry holding an object in a sublevel the editor cleanses"), [this]
			{
				const FCleansedSublevel Sublevel = MakeSublevel();
				if (!TestTrue(TEXT("Committed"),
					CommitEditTo(*Sublevel.ObjectInLevel, TEXT("conv-1"))))
				{
					return;
				}

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				TestEqual(TEXT("EditKept"), Sublevel.ObjectInLevel->IntValue, 4242);
			});

			It(TEXT("drops an entry whose pre-state references an object in a cleansed sublevel"),
				[this]
			{
				const FCleansedSublevel Sublevel = MakeSublevel();
				Object->ObjectRef = Sublevel.ObjectInLevel.Get();
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});

			It(TEXT("drops only the entry holding an object in a cleansed sublevel"),
				[this]
			{
				const FCleansedSublevel Sublevel = MakeSublevel();
				if (!TestTrue(TEXT("SublevelEditCommitted"),
					CommitEditTo(*Sublevel.ObjectInLevel, TEXT("conv-1"))))
				{
					return;
				}
				if (!TestTrue(TEXT("OtherEditCommitted"), CommitOneMutation(TEXT("conv-2"))))
				{
					return;
				}

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				TestEqual(TEXT("SublevelEntryDropped"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				TestEqual(TEXT("OtherEntryKept"), Recorder->GetEntryCount(TEXT("conv-2")), 1);
			});

			It(TEXT("discards an open window holding an object in a sublevel the editor cleanses"),
				[this]
			{
				const FCleansedSublevel Sublevel = MakeSublevel();
				if (!TestTrue(TEXT("Opened"),
					BeginCallEditing(
						TEXT("conv-1-call"), TEXT("conv-1"), *Sublevel.ObjectInLevel, 7)))
				{
					return;
				}

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				TestFalse(TEXT("WindowClosed"), Recorder->IsToolCallOpen(TEXT("conv-1-call")));
				TestEqual(TEXT("EditKept"), Sublevel.ObjectInLevel->IntValue, 7);
			});

			It(TEXT("reports what a call recorded before a sublevel cleanse discarded its capture"),
				[this]
			{
				const FCleansedSublevel Sublevel = MakeSublevel();
				if (!TestTrue(TEXT("Opened"),
					BeginCallEditing(
						TEXT("conv-1-call"), TEXT("conv-1"), *Sublevel.ObjectInLevel, 7)))
				{
					return;
				}
				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				TestFalse(TEXT("ReasonGiven"), Rollback.CaptureDiscardedReason.IsEmpty());
				const FString EditedPath = Sublevel.ObjectInLevel->GetPathName();
				TestTrue(TEXT("ReportsTheEdit"), Rollback.Reports.ContainsByPredicate(
					[&EditedPath](const FAgentRecordRestoreReport& Report)
					{
						return Report.ObjectPath == EditedPath;
					}));
				for (const FAgentRecordRestoreReport& Report : Rollback.Reports)
				{
					TestEqual(
						TEXT("Outcome"),
						Report.Outcome,
						EAgentRecordRestoreOutcome::SkippedCaptureDiscarded);
				}
				TestEqual(TEXT("EditKept"), Sublevel.ObjectInLevel->IntValue, 7);
			});

			It(TEXT("discards an open window whose creation lives in a cleansed sublevel"), [this]
			{
				const FCleansedSublevel Sublevel = MakeSublevel();
				if (!TestTrue(TEXT("Began"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				// Made transactional after construction, so until a flush the creation is
				// recorded only in the call's tracker.
				EditInSpan(TEXT("conv-1-call"), [&Sublevel]
				{
					UAgentUndoTestObject* Created =
						NewObject<UAgentUndoTestObject>(Sublevel.Level.Get());
					Created->SetFlags(RF_Transactional);
				});

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				TestFalse(TEXT("WindowClosed"), Recorder->IsToolCallOpen(TEXT("conv-1-call")));
			});

			It(TEXT("drops an entry holding the world of a sublevel the editor cleanses"), [this]
			{
				const FCleansedSublevel Sublevel = MakeSublevel();
				Sublevel.World->SetFlags(RF_Transactional);
				if (!TestTrue(TEXT("Began"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [&Sublevel]
				{
					Sublevel.World->Modify();
				});
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));
				if (!TestEqual(TEXT("EntryQueued"), Recorder->GetEntryCount(TEXT("conv-1")), 1))
				{
					return;
				}

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				TestEqual(TEXT("EntryCount"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
			});

			It(TEXT("notifies the conversation whose entry a sublevel cleanse drops"), [this]
			{
				const FCleansedSublevel Sublevel = MakeSublevel();
				if (!TestTrue(TEXT("Committed"),
					CommitEditTo(*Sublevel.ObjectInLevel, TEXT("conv-1"))))
				{
					return;
				}
				TArray<FString> Notified;
				Recorder->OnEntriesChanged().AddLambda(
					[&Notified](const TArray<FString>& ConversationIds)
					{
						Notified.Append(ConversationIds);
					});

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				if (TestEqual(TEXT("NotifiedCount"), Notified.Num(), 1))
				{
					TestEqual(TEXT("NotifiedConversation"), Notified[0], FString(TEXT("conv-1")));
				}
			});

			It(TEXT("blocks an earlier entry from restoring over a dropped sublevel entry"), [this]
			{
				// Dropping keeps conv-2's change to Object for good, so rejecting conv-1
				// afterwards must not put back the value conv-2 replaced.
				const FCleansedSublevel Sublevel = MakeSublevel();
				if (!TestTrue(TEXT("FirstCommitted"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallSettingIntValue(TEXT("conv-2-call"), TEXT("conv-2"), 4242)))
				{
					return;
				}
				EditInSpan(TEXT("conv-2-call"), [&Sublevel]
				{
					Sublevel.ObjectInLevel->Modify();
					Sublevel.ObjectInLevel->IntValue = 7;
				});
				Recorder->FinalizeToolCall(TEXT("conv-2-call"));

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				ExpectSingleOutcome(
					Recorder->UndoAllEntries(TEXT("conv-1")),
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestEqual(TEXT("DroppedEntryValueKept"), Object->IntValue, 4242);
			});

			It(TEXT("blocks an earlier entry from restoring over a discarded sublevel window"),
				[this]
			{
				const FCleansedSublevel Sublevel = MakeSublevel();
				if (!TestTrue(TEXT("FirstCommitted"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondBegan"),
					BeginCallSettingIntValue(TEXT("conv-2-call"), TEXT("conv-2"), 4242)))
				{
					return;
				}
				EditInSpan(TEXT("conv-2-call"), [&Sublevel]
				{
					Sublevel.ObjectInLevel->Modify();
					Sublevel.ObjectInLevel->IntValue = 7;
				});

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());

				TestFalse(TEXT("WindowClosed"), Recorder->IsToolCallOpen(TEXT("conv-2-call")));
				ExpectSingleOutcome(
					Recorder->UndoAllEntries(TEXT("conv-1")),
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestEqual(TEXT("DiscardedWindowsValueKept"), Object->IntValue, 4242);
			});

			It(TEXT("lets the world of a cleansed sublevel be garbage collected"), [this]
			{
				FCleansedSublevel Sublevel = MakeSublevel();
				if (!TestTrue(TEXT("Committed"),
					CommitEditTo(*Sublevel.ObjectInLevel, TEXT("conv-1"))))
				{
					return;
				}
				const TWeakObjectPtr<UWorld> SublevelWorld(Sublevel.World.Get());

				FAgentUndoRecorderTestAccessor::PrepareToCleanse(*Recorder, Sublevel.Level.Get());
				Sublevel = FCleansedSublevel();
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

				// A leaked world may already be flagged garbage, so garbage counts as
				// still alive.
				TestFalse(TEXT("WorldCollected"), SublevelWorld.IsValid(/*bEvenIfGarbage=*/true));
			});

			It(TEXT("lets go of a level instance's level when its edit is committed"), [this]
			{
				const TUniquePtr<FPlacedLevelInstance> Placed = PlaceLevelInstance();
				if (!Placed)
				{
					return;
				}
				UWorld* World = Placed->World;
				ULevelInstanceSubsystem* LevelInstanceSubsystem = Placed->LevelInstanceSubsystem;
				ALevelInstance* LevelInstance = Placed->LevelInstance;

				LevelInstanceSubsystem->EditLevelInstance(LevelInstance);
				ULevel* EditedLevel = LevelInstanceSubsystem->GetLevelInstanceLevel(LevelInstance);
				if (EditedLevel == nullptr)
				{
					AddError(TEXT("The level instance did not enter edit mode"));
					return;
				}
				const TWeakObjectPtr<UWorld> EditedWorld = EditedLevel->GetTypedOuter<UWorld>();

				if (!TestTrue(TEXT("Began"), Recorder->BeginToolCall(
					TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [World, EditedLevel]
				{
					EditedLevel->Modify();
					FActorSpawnParameters SpawnParameters;
					SpawnParameters.OverrideLevel = EditedLevel;
					World->SpawnActor<AActor>(
						AActor::StaticClass(), FTransform::Identity, SpawnParameters);
				});
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));
				TestEqual(TEXT("EntryQueued"), Recorder->GetEntryCount(TEXT("conv-1")), 1);

				// Saved first so the commit raises no save prompt. A save commit can leave the
				// edit open, which a discard then closes.
				Placed->Sandbox.SaveDirtyPackages();
				LevelInstanceSubsystem->CommitLevelInstance(LevelInstance);
				if (LevelInstanceSubsystem->IsEditingLevelInstance(LevelInstance))
				{
					LevelInstanceSubsystem->CommitLevelInstance(
						LevelInstance, /*bDiscardEdits=*/true);
				}

				TestFalse(TEXT("StillEditing"),
					LevelInstanceSubsystem->IsEditingLevelInstance(LevelInstance));
				TestEqual(TEXT("EntryDropped"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				// A leaked world may already be flagged garbage, so garbage counts as
				// still alive.
				TestFalse(TEXT("EditedWorldStillInMemory"),
					EditedWorld.IsValid(/*bEvenIfGarbage=*/true));
			});

			It(TEXT("discards an open window when a drop trigger fires"), [this]
			{
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
				});

				FAgentUndoRecorderTestAccessor::MapChange(*Recorder);

				// The window is gone and its changes stay applied (never restore
				// into a world that is changing underneath us).
				(void)TestFalse(TEXT("WindowClosed"),
					Recorder->IsToolCallOpen(TEXT("conv-1-call")));
				ExpectMutatedState();
			});

			It(TEXT("drops a single conversation on request"), [this]
			{
				if (!TestTrue(TEXT("Committed1"), CommitOneMutation(TEXT("conv-1")))) return;
				SetInitialState();
				if (!TestTrue(TEXT("Committed2"), CommitOneMutation(TEXT("conv-2")))) return;

				Recorder->DropConversation(TEXT("conv-1"));

				(void)TestEqual(TEXT("Conv1Empty"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				(void)TestEqual(TEXT("Conv2Kept"), Recorder->GetEntryCount(TEXT("conv-2")), 1);
			});

			It(TEXT("blocks an earlier entry from restoring over a dropped conversation"),
				[this]
			{
				// Dropping is the accept path, so conv-2's change is permanent.
				// Rejecting conv-1 afterwards must not put back the value conv-2
				// replaced, even though conv-2's entry is gone from the queue.
				if (!TestTrue(TEXT("FirstCommitted"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				if (!TestTrue(TEXT("SecondCommitted"),
					CommitIntValueChange(TEXT("conv-2"), 4242)))
				{
					return;
				}

				Recorder->DropConversation(TEXT("conv-2"));
				TArray<FAgentRecordRestoreReport> Reports =
					Recorder->UndoAllEntries(TEXT("conv-1"));

				if (TestEqual(TEXT("ReportCount"), Reports.Num(), 1))
				{
					TestEqual(
						TEXT("Outcome"),
						Reports[0].Outcome, EAgentRecordRestoreOutcome::SkippedSuperseded);
				}
				TestEqual(TEXT("AcceptedValueKept"), Object->IntValue, 4242);
			});

			It(TEXT("blocks an entry from restoring over a discarded window"), [this]
			{
				// A discarded window queues nothing but leaves its changes
				// applied, so rejecting an earlier conversation must not put
				// back the value that window replaced.
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-2-call"), TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-2-call"), [this]
				{
					Object->Modify();
					Object->IntValue = 4242;
				});
				Recorder->DiscardToolCall(TEXT("conv-2-call"));

				TArray<FAgentRecordRestoreReport> Reports =
					Recorder->UndoAllEntries(TEXT("conv-1"));

				if (TestEqual(TEXT("ReportCount"), Reports.Num(), 1))
				{
					TestEqual(
						TEXT("Outcome"),
						Reports[0].Outcome, EAgentRecordRestoreOutcome::SkippedSuperseded);
				}
				TestEqual(TEXT("DiscardedWindowsValueKept"), Object->IntValue, 4242);
			});

			It(TEXT("leaves an entry that captured after a discarded call free to restore"),
				[this]
			{
				// The entry captured on top of the discarded call's edit, so its
				// pre-state keeps that edit and restoring it is safe.
				if (!TestTrue(TEXT("DiscardedBegan"),
					BeginCallSettingIntValue(TEXT("discarded-call"), TEXT("conv-2"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("CommittedBegan"),
					BeginCallSettingIntValue(TEXT("committed-call"), TEXT("conv-1"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("committed-call"));
				Recorder->DiscardToolCall(TEXT("discarded-call"));

				ExpectSingleOutcome(
					Recorder->UndoAllEntries(TEXT("conv-1")),
					EAgentRecordRestoreOutcome::Restored);
				TestEqual(TEXT("DiscardedCallsValueKept"), Object->IntValue, 10);
			});

			It(TEXT("blocks a call still capturing from aborting over a discarded call"), [this]
			{
				if (!TestTrue(TEXT("CapturingBegan"),
					BeginCallSettingIntValue(TEXT("capturing-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("DiscardedBegan"),
					BeginCallSettingIntValue(TEXT("discarded-call"), TEXT("conv-2"), 20)))
				{
					return;
				}
				Recorder->DiscardToolCall(TEXT("discarded-call"));

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("capturing-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestEqual(TEXT("DiscardedCallsValueKept"), Object->IntValue, 20);
			});

			It(TEXT("keeps a capturing call's creation that a discarded call edited"),
				[this]
			{
				// The creation is still waiting in the capturing call's tracker
				// when the discard blocks that call's store, so it has to be
				// flushed first or the later abort destroys the kept edit.
				UAgentUndoTestObject* Created =
					BeginCallCreatingObject(TEXT("capturing-call"), TEXT("conv-1"));
				if (!TestNotNull(TEXT("Created"), Created))
				{
					return;
				}
				if (!TestTrue(TEXT("DiscardedBegan"),
					BeginCallEditing(TEXT("discarded-call"), TEXT("conv-2"), *Created, 20)))
				{
					return;
				}
				Recorder->DiscardToolCall(TEXT("discarded-call"));

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("capturing-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				if (TestTrue(TEXT("CreatedKept"), IsValid(Created)))
				{
					TestEqual(TEXT("DiscardedCallsValueKept"), Created->IntValue, 20);
				}
			});

			It(TEXT("blocks an entry queued after a dropped conversation that captured before it"),
				[this]
			{
				// Dropping keeps conv-2's edit for good. conv-1 captured first but
				// finished last, so it is queued after conv-2 and still has to be
				// kept from restoring over it.
				if (!TestTrue(TEXT("RejectedBegan"),
					BeginCallSettingIntValue(TEXT("conv-1-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("AcceptedBegan"),
					BeginCallSettingIntValue(TEXT("conv-2-call"), TEXT("conv-2"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("conv-2-call"));
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));

				Recorder->DropConversation(TEXT("conv-2"));

				ExpectSingleOutcome(
					Recorder->UndoAllEntries(TEXT("conv-1")),
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestEqual(TEXT("AcceptedValueKept"), Object->IntValue, 20);
			});

			It(TEXT("lets an entry queued before a dropped conversation restore if captured later"),
				[this]
			{
				if (!TestTrue(TEXT("AcceptedBegan"),
					BeginCallSettingIntValue(TEXT("conv-2-call"), TEXT("conv-2"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("RejectedBegan"),
					BeginCallSettingIntValue(TEXT("conv-1-call"), TEXT("conv-1"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));
				Recorder->FinalizeToolCall(TEXT("conv-2-call"));

				Recorder->DropConversation(TEXT("conv-2"));

				ExpectSingleOutcome(
					Recorder->UndoAllEntries(TEXT("conv-1")),
					EAgentRecordRestoreOutcome::Restored);
				TestEqual(TEXT("AcceptedValueKept"), Object->IntValue, 10);
			});

			It(TEXT("blocks a call still capturing from aborting over a dropped conversation"),
				[this]
			{
				if (!TestTrue(TEXT("CapturingBegan"),
					BeginCallSettingIntValue(TEXT("capturing-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("AcceptedBegan"),
					BeginCallSettingIntValue(TEXT("conv-2-call"), TEXT("conv-2"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("conv-2-call"));

				Recorder->DropConversation(TEXT("conv-2"));

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("capturing-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestEqual(TEXT("AcceptedValueKept"), Object->IntValue, 20);
			});

			It(TEXT("keeps a capturing call's creation that a dropped conversation edited"),
				[this]
			{
				UAgentUndoTestObject* Created =
					BeginCallCreatingObject(TEXT("capturing-call"), TEXT("conv-1"));
				if (!TestNotNull(TEXT("Created"), Created))
				{
					return;
				}
				if (!TestTrue(TEXT("AcceptedBegan"),
					BeginCallEditing(TEXT("conv-2-call"), TEXT("conv-2"), *Created, 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("conv-2-call"));

				Recorder->DropConversation(TEXT("conv-2"));

				ExpectSingleOutcome(
					Recorder->AbortToolCall(TEXT("capturing-call")).Reports,
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				if (TestTrue(TEXT("CreatedKept"), IsValid(Created)))
				{
					TestEqual(TEXT("AcceptedValueKept"), Created->IntValue, 20);
				}
			});

			It(TEXT("evicts the oldest entry but keeps the newest when over the byte budget"),
				[this]
			{
				// Every committed entry busts a zero budget, so it is warned about
				// on commit and evicted by the commit after it.
				AddExpectedMessage(
					TEXT("alone exceeds the"), ELogVerbosity::Warning,
					EAutomationExpectedMessageFlags::Contains, 0);
				if (!RecreateRecorderWithZeroBudget())
				{
					return;
				}

				TArray<FString> Notified;
				Recorder->OnEntriesChanged().AddLambda(
					[&Notified](const TArray<FString>& ConversationIds)
					{
						Notified.Append(ConversationIds);
					});

				if (!TestTrue(TEXT("Committed1"), CommitOneMutation(TEXT("conv-1")))) return;
				SetInitialState();
				if (!TestTrue(TEXT("Committed2"), CommitOneMutation(TEXT("conv-2")))) return;

				(void)TestEqual(
					TEXT("OldestEvicted"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				(void)TestEqual(
					TEXT("NewestKept"), Recorder->GetEntryCount(TEXT("conv-2")), 1);
				(void)TestTrue(TEXT("EvictionNotified"), Notified.Contains(TEXT("conv-1")));
			});

			It(TEXT("blocks an entry from restoring over an evicted entry that captured after it"),
				[this]
			{
				// Eviction keeps the evicted entry's edit for good. conv-1 captured
				// first but finished last, so its commit evicts conv-2's entry and
				// conv-1 still has to be kept from restoring over that edit.
				AddExpectedMessage(
					TEXT("alone exceeds the"), ELogVerbosity::Warning,
					EAutomationExpectedMessageFlags::Contains, 0);
				if (!RecreateRecorderWithZeroBudget())
				{
					return;
				}
				if (!TestTrue(TEXT("RejectedBegan"),
					BeginCallSettingIntValue(TEXT("conv-1-call"), TEXT("conv-1"), 10)))
				{
					return;
				}
				if (!TestTrue(TEXT("EvictedBegan"),
					BeginCallSettingIntValue(TEXT("conv-2-call"), TEXT("conv-2"), 20)))
				{
					return;
				}
				Recorder->FinalizeToolCall(TEXT("conv-2-call"));
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));
				if (!TestEqual(TEXT("Evicted"), Recorder->GetEntryCount(TEXT("conv-2")), 0))
				{
					return;
				}

				ExpectSingleOutcome(
					Recorder->UndoAllEntries(TEXT("conv-1")),
					EAgentRecordRestoreOutcome::SkippedSuperseded);
				TestEqual(TEXT("EvictedEditKept"), Object->IntValue, 20);
			});
		});

		Describe(TEXT("GetTouchedPackageNames"), [this]
		{
			It(TEXT("reports the packages of objects modified in committed entries"), [this]
			{
				UPackage* Package = CreatePackage(TEXT("/Temp/AgentUndoSpec"));
				if (!TestNotNull(TEXT("Package"), Package) || !Package)
				{
					return;
				}
				TStrongObjectPtr<UAgentUndoTestObject> ObjectInPackage(
					NewObject<UAgentUndoTestObject>(
						Package, NAME_None, RF_Transactional));

				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [&ObjectInPackage]
				{
					ObjectInPackage->Modify();
					ObjectInPackage->IntValue = 42;
				});
				Recorder->FinalizeToolCall(TEXT("conv-1-call"));

				const TSet<FString> Packages = Recorder->GetTouchedPackageNames(TEXT("conv-1"));
				(void)TestTrue(TEXT("ContainsPackage"),
					Packages.Contains(TEXT("/Temp/AgentUndoSpec")));
				(void)TestTrue(TEXT("OtherConversationEmpty"),
					Recorder->GetTouchedPackageNames(TEXT("conv-2")).IsEmpty());
				Package->SetDirtyFlag(false);
			});
		});

		Describe(TEXT("GetAllTouchedPackageNames"), [this]
		{
			It(TEXT("reports the packages of every conversation's committed entries"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitPackagedIntValueChange(TEXT("conv-1"), 42)))
				{
					return;
				}

				TestTrue(TEXT("ContainsPackage"),
					Recorder->GetAllTouchedPackageNames().Contains(PackagedObjectPackageName));
			});

			It(TEXT("reports the packages a call still capturing has touched"), [this]
			{
				const FString CallId = CallIdFor(TEXT("conv-1"));
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(CallId, TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(CallId, [this]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 42;
				});

				TestTrue(TEXT("ContainsPackage"),
					Recorder->GetAllTouchedPackageNames().Contains(PackagedObjectPackageName));
				Recorder->AbortToolCall(CallId);
			});
		});

		Describe(TEXT("ForgetPackages"), [this]
		{
			It(TEXT("discards a package's records without restoring them"), [this]
			{
				const FString CallId = CallIdFor(TEXT("conv-1"));
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(CallId, TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(CallId, [this]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 42;
					Object->Modify();
					MutateState();
				});
				Recorder->FinalizeToolCall(CallId);

				Recorder->ForgetPackages({PackagedObjectPackageName});

				TestTrue(TEXT("PackageNoLongerTouched"),
					Recorder->GetTouchedPackageNames(TEXT("conv-1")).IsEmpty());
				TestEqual(TEXT("EntryKeptForTheRest"), Recorder->GetEntryCount(TEXT("conv-1")), 1);
				Recorder->UndoAllEntries(TEXT("conv-1"));
				TestEqual(TEXT("ForgottenChangeKept"), PackagedObject->IntValue, 42);
				ExpectInitialState();
			});

			It(TEXT("drops an entry left with no records and notifies its conversation"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitPackagedIntValueChange(TEXT("conv-1"), 42)))
				{
					return;
				}
				TArray<FString> NotifiedConversations;
				const FDelegateHandle NotifyHandle = Recorder->OnEntriesChanged().AddLambda(
					[&NotifiedConversations](const TArray<FString>& ConversationIds)
					{
						NotifiedConversations.Append(ConversationIds);
					});

				Recorder->ForgetPackages({PackagedObjectPackageName});

				TestEqual(TEXT("EntryDropped"), Recorder->GetEntryCount(TEXT("conv-1")), 0);
				TestTrue(TEXT("Notified"), NotifiedConversations.Contains(TEXT("conv-1")));
				TestEqual(TEXT("ChangeKept"), PackagedObject->IntValue, 42);
				Recorder->OnEntriesChanged().Remove(NotifyHandle);
			});

			It(TEXT("keeps a call still capturing from restoring the package when aborted"), [this]
			{
				const FString CallId = CallIdFor(TEXT("conv-1"));
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(CallId, TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(CallId, [this]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 42;
				});

				Recorder->ForgetPackages({PackagedObjectPackageName});
				Recorder->AbortToolCall(CallId);

				TestEqual(TEXT("SubmittedChangeKept"), PackagedObject->IntValue, 42);
			});

			It(TEXT("leaves entries that never touched the package alone"), [this]
			{
				if (!TestTrue(TEXT("Committed"), CommitOneMutation(TEXT("conv-1"))))
				{
					return;
				}

				Recorder->ForgetPackages({PackagedObjectPackageName});

				TestEqual(TEXT("EntryKept"), Recorder->GetEntryCount(TEXT("conv-1")), 1);
				Recorder->UndoAllEntries(TEXT("conv-1"));
				ExpectInitialState();
			});

			It(TEXT("blocks an earlier capture of the package from restoring over it"), [this]
			{
				// The earlier call holds the package's oldest pre-state; once the
				// later work is kept for good, aborting the earlier call must not
				// put that pre-state back over it.
				const FString EarlierCallId = CallIdFor(TEXT("conv-2"));
				if (!TestTrue(TEXT("EarlierOpened"), Recorder->BeginToolCall(
					EarlierCallId, TEXT("conv-2"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(EarlierCallId, [this]
				{
					PackagedObject->Modify();
					PackagedObject->IntValue = 7;
				});
				if (!TestTrue(TEXT("LaterCommitted"),
					CommitPackagedIntValueChange(TEXT("conv-1"), 42)))
				{
					Recorder->DiscardToolCall(EarlierCallId);
					return;
				}

				Recorder->ForgetPackages({PackagedObjectPackageName});
				Recorder->AbortToolCall(EarlierCallId);

				TestEqual(TEXT("KeptWorkSurvives"), PackagedObject->IntValue, 42);
			});
		});

		Describe(TEXT("reinstance handling"), [this]
		{
			It(TEXT("remaps window records to replacement instances"), [this]
			{
				TStrongObjectPtr<UAgentUndoTestObject> Replacement(
					NewObject<UAgentUndoTestObject>(GetTransientPackage()));
				Replacement->SetFlags(RF_Transactional);

				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
				});

				// Simulate the reinstancer replacing Object: state moves to the
				// replacement, then the old-to-new map is broadcast.
				Replacement->IntValue = Object->IntValue;
				Replacement->StringValue = Object->StringValue;
				Replacement->IntArray = Object->IntArray;
				TMap<UObject*, UObject*> OldToNew;
				OldToNew.Add(Object.Get(), Replacement.Get());
				FAgentUndoRecorderTestAccessor::ObjectsReinstanced(*Recorder, OldToNew);

				(void)Recorder->AbortToolCall(TEXT("conv-1-call"));

				(void)TestEqual(TEXT("ReplacementIntValue"), Replacement->IntValue, 1);
				(void)TestEqual(
					TEXT("ReplacementStringValue"),
					Replacement->StringValue, TEXT("original"));
				(void)TestEqual(TEXT("ReplacementArrayNum"), Replacement->IntArray.Num(), 3);
			});

			It(TEXT("names a change an editor reset kept by the instance that replaced its object"),
				[this]
			{
				AddExpectedError(
					TEXT("cancelled the transaction this span opened"),
					EAutomationExpectedErrorFlags::Contains,
					1);
				TStrongObjectPtr<UAgentUndoTestObject> Replacement(
					NewObject<UAgentUndoTestObject>(GetTransientPackage()));
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
					ResetCaptureBuffer(TEXT("conv-1-call"));
				});
				ReinstanceObject(*Replacement);

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				if (!TestEqual(TEXT("ReportCount"), Rollback.Reports.Num(), 1)
					|| Rollback.Reports.Num() != 1)
				{
					return;
				}
				TestEqual(TEXT("ObjectPath"), Rollback.Reports[0].ObjectPath,
					Replacement->GetPathName());
			});

			It(TEXT("names a change a discarded capture kept by the instance that replaced its "
				"object"), [this]
			{
				TStrongObjectPtr<UAgentUndoTestObject> Replacement(
					NewObject<UAgentUndoTestObject>(GetTransientPackage()));
				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(
						TEXT("conv-1-call"), TEXT("conv-1"), TEXT("test-tool")).HasValue()))
				{
					return;
				}
				EditInSpan(TEXT("conv-1-call"), [this]
				{
					Object->Modify();
					MutateState();
				});
				Recorder->DropAll(TEXT("the map is changing"));
				ReinstanceObject(*Replacement);

				const FAgentToolCallRollback Rollback =
					Recorder->AbortToolCall(TEXT("conv-1-call"));

				if (!TestEqual(TEXT("ReportCount"), Rollback.Reports.Num(), 1)
					|| Rollback.Reports.Num() != 1)
				{
					return;
				}
				TestEqual(TEXT("ObjectPath"), Rollback.Reports[0].ObjectPath,
					Replacement->GetPathName());
			});

			It(TEXT("survives a Blueprint reinstance inside the window"),
				[this]
			{
				UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
				if (!TestNotNull(TEXT("EditorWorld"), World) || !World) return;

				// A Blueprint actor with a native-classed component: the shape
				// whose binary transaction snapshot crashed the old design when
				// the Blueprint reinstanced mid-transaction.
				const FName BlueprintName = MakeUniqueObjectName(
					GetTransientPackage(), UBlueprint::StaticClass(), TEXT("AgentUndoSpecBP"));
				UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(
					AActor::StaticClass(), GetTransientPackage(), BlueprintName,
					BPTYPE_Normal, UBlueprint::StaticClass(),
					UBlueprintGeneratedClass::StaticClass());
				if (!TestNotNull(TEXT("Blueprint"), Blueprint) || !Blueprint) return;
				FKismetEditorUtilities::CompileBlueprint(Blueprint);

				AActor* Actor = World->SpawnActor(Blueprint->GeneratedClass);
				if (!TestNotNull(TEXT("Actor"), Actor) || !Actor) return;
				USceneComponent* Component = NewObject<USceneComponent>(
					Actor, TEXT("AgentUndoSpecComponent"));
				Component->SetFlags(RF_Transactional);
				Actor->AddInstanceComponent(Component);
				Component->RegisterComponent();
				const FVector OriginalLocation(0.0, 0.0, 0.0);
				Component->SetRelativeLocation(OriginalLocation);

				if (!TestTrue(TEXT("Opened"),
					Recorder->BeginToolCall(TEXT("conv-bp-call"), TEXT("conv-bp"), TEXT("bp-tool")).HasValue()))
				{
					return;
				}

				EditInSpan(TEXT("conv-bp-call"), [Component]
				{
					Component->Modify();
					Component->SetRelativeLocation(FVector(123.0, 45.0, 6.0));
				});

				// Change the class layout and recompile inside the span, so the
				// reinstance happens with the call's buffer installed and its
				// transaction open, as a tool-triggered compile does.
				EditInSpan(TEXT("conv-bp-call"), [Blueprint]
				{
					FEdGraphPinType BoolPinType;
					BoolPinType.PinCategory = TEXT("bool");
					(void)FBlueprintEditorUtils::AddMemberVariable(
						Blueprint, TEXT("AgentUndoSpecVar"), BoolPinType);
					FKismetEditorUtilities::CompileBlueprint(Blueprint);
				});

				// The line that crashed the old design.
				TArray<FAgentRecordRestoreReport> Reports =
					Recorder->AbortToolCall(TEXT("conv-bp-call")).Reports;

				(void)TestTrue(TEXT("RollbackRan"), Reports.Num() > 0);

				// Find the surviving actor instance and its component.
				AActor* SurvivingActor = nullptr;
				for (TActorIterator<AActor> It(World); It; ++It)
				{
					if (IsValid(*It) && It->GetClass() == Blueprint->GeneratedClass.Get())
					{
						SurvivingActor = *It;
						break;
					}
				}
				if (TestNotNull(TEXT("SurvivingActor"), SurvivingActor) && SurvivingActor)
				{
					USceneComponent* SurvivingComponent = nullptr;
					for (UActorComponent* InstanceComponent :
						SurvivingActor->GetInstanceComponents())
					{
						if (InstanceComponent
							&& InstanceComponent->GetFName() == TEXT("AgentUndoSpecComponent"))
						{
							SurvivingComponent = Cast<USceneComponent>(InstanceComponent);
							break;
						}
					}
					if (TestNotNull(TEXT("SurvivingComponent"), SurvivingComponent)
						&& SurvivingComponent)
					{
						(void)TestEqual(
							TEXT("ComponentLocationRestored"),
							SurvivingComponent->GetRelativeLocation(), OriginalLocation);
					}
					(void)World->EditorDestroyActor(SurvivingActor, false);
				}
			});
		});
	}
}

#endif
