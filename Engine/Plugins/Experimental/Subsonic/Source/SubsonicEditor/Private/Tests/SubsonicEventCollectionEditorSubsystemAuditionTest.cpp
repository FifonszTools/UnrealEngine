// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ActiveSound.h"
#include "AssetToolsModule.h"
#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "AudioThread.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "CQTest.h"
#include "DSP/Dsp.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "IAssetTools.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/ScopeExit.h"
#include "ObjectTools.h"
#include "Sound/SoundWave.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StandardDataStores/SubsonicActiveSoundDataStore.h"
#include "StandardDataStores/SubsonicActiveSoundInstance.h"
#include "StructUtils/PropertyBag.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "SubsonicDeviceUtils.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionEditor.h"
#include "SubsonicEventCollectionEditorSubsystem.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicParameterStore.h"
#include "SubsonicSoundContainer.h"
#include "Tests/SubsonicEditorTestTransactions.h"
#include "UObject/Package.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include <limits>

namespace UE::Subsonic::Editor::Test
{
	namespace EventCollectionEditorSubsystemAuditionTestPrivate
	{
		const FName PlayEventName = "Play";
		const FName HitEventName = "Hit";
		const FName SecretEventName = "Secret";
		const FName GainName = "Gain";
		const FName CountName = "Count";
		const FName MuteName = "Mute";
		const FName PermissionOwner = "SubsonicEventCollectionEditorSubsystemAuditionTest";
		const TCHAR* TestFolder = TEXT("/Game/SubsonicEventCollectionEditorSubsystemAuditionTest");
		const TCHAR* NoDeviceError = TEXT("couldn't start its audition, as its preview scene has no audio device");
		const FName SoundHandleName = "AuditionSound";
		const FName SharedVolumePath = "Context.Sound.Container.ContainerData.Volume";

		// Play auto-auditions; Hit doesn't; Secret is private. Gain, Count and Mute are public float, int and bool parameters.
		USubsonicEventCollection* MakeAuditionCollection(USubsonicEventCollectionEditorSubsystem& Subsystem)
		{
			USubsonicEventCollection* Collection = NewObject<USubsonicEventCollection>(GetTransientPackage(), NAME_None, RF_Transactional);
			Subsystem.AddEvent(Collection, PlayEventName);
			Subsystem.AddEvent(Collection, HitEventName);
			Subsystem.AddEvent(Collection, SecretEventName);
			Subsystem.SetEventPublic(Collection, SecretEventName, false);
			Collection->GetMutableDefinition().SetAutoAudition(PlayEventName, true);

			FSubsonicParameterStore& Parameters = Collection->GetMutableDefinition().GetMutableParameters();
			Parameters.GetParameters().AddProperty(GainName, EPropertyBagPropertyType::Float);
			Parameters.SetMemberAccess(GainName, ESubsonicMemberAccess::Public);
			Parameters.GetParameters().AddProperty(CountName, EPropertyBagPropertyType::Int32);
			Parameters.SetMemberAccess(CountName, ESubsonicMemberAccess::Public);
			Parameters.GetParameters().AddProperty(MuteName, EPropertyBagPropertyType::Bool);
			Parameters.SetMemberAccess(MuteName, ESubsonicMemberAccess::Public);
			return Collection;
		}

		USubsonicEventCollection* MakeChild(USubsonicEventCollection& Parent)
		{
			USubsonicEventCollection* Child = NewObject<USubsonicEventCollection>(GetTransientPackage(), NAME_None, RF_Transactional);
			Child->GetMutableDefinition().AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(&Parent));
			return Child;
		}

		// RaiseScriptError only reports from inside a script frame, which a direct C++ call doesn't have.
		FString CaptureRaisedError(TFunction<void()>&& Call)
		{
			FScopedScriptExceptionCapture Capture;
			FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
			return Capture.GetCapturedMessage();
		}

		// Each expected pattern must match only its own error; a pattern that matches two errors claims both log lines.
		FString CaptureError(FAutomationTestBase& TestRunner, const FString& Expected, TFunction<void()>&& Call)
		{
			TestRunner.AddExpectedMessagePlain(Expected, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			return CaptureRaisedError(MoveTemp(Call));
		}
		UAssetEditorSubsystem* GetAssetEditors()
		{
			return GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
		}

		// The Event Collection Editor open on Collection, or null.
		FEventCollectionEditor* FindEditor(USubsonicEventCollection& Collection)
		{
			UAssetEditorSubsystem* AssetEditors = GetAssetEditors();
			IAssetEditorInstance* Instance = AssetEditors ? AssetEditors->FindEditorForAsset(&Collection, false /* bFocusIfOpen */) : nullptr;
			const bool bIsCollectionEditor = Instance && Instance->GetEditorName() == FEventCollectionEditor::EditorName;
			return bIsCollectionEditor ? static_cast<FEventCollectionEditor*>(Instance) : nullptr;
		}

		// Play Sound's type is private to SubsonicEngine, so it is found by name.
		UScriptStruct* FindPlaySoundStruct()
		{
			return FindObject<UScriptStruct>(nullptr, TEXT("/Script/SubsonicEngine.SubsonicEventAction_ActiveSoundPlay"));
		}

		// An engine wave to play, or null when the engine has none.
		USoundWave* FindTestWave()
		{
			for (const TCHAR* Path : { TEXT("/Engine/EngineSounds/WhiteNoise.WhiteNoise"), TEXT("/Engine/EngineSounds/1kSineTonePing.1kSineTonePing") })
			{
				USoundWave* Wave = LoadObject<USoundWave>(nullptr, Path);
				if (Wave)
				{
					return Wave;
				}
			}
			return nullptr;
		}

		// The sound playing under SoundHandleName in Executor's audition, or null.
		TSharedPtr<FSubsonicActiveSoundInstance> FindAuditionSound(const USubsonicEventCollectionExecutor& Executor)
		{
			const Core::FExecutorScopeKey Key(Executor.GetExecutor());
			USubsonicActiveSoundDataStore* DataStore = FindDeviceSubsystem<USubsonicActiveSoundDataStore>(Key);
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = DataStore ? DataStore->FindActiveSound(Key, SoundHandleName) : nullptr;
			return Sound && Sound->IsPlaying() ? Sound : nullptr;
		}

		// The volume multiplier Executor's audio device holds for Sound, read with the audio thread suspended so the query runs here.
		// Unset when the device holds no such sound.
		TOptional<float> ReadDeviceVolume(const USubsonicEventCollectionExecutor& Executor, const FSubsonicActiveSoundInstance& Sound)
		{
			const Core::FExecutorScopeKey Key(Executor.GetExecutor());
			FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
			FAudioDevice* Device = DeviceManager ? DeviceManager->GetAudioDeviceRaw(Key.DeviceId) : nullptr;
			if (!Device)
			{
				return { };
			}

			FAudioThreadSuspendContext AudioThreadSuspend;
			const TSharedRef<TOptional<float>> Volume = MakeShared<TOptional<float>>();
			Device->SendCommandToActiveSounds(Sound.GetAudioComponentID(), [Volume](FActiveSound& ActiveSound)
			{
				*Volume = ActiveSound.VolumeMultiplier;
			});
			return *Volume;
		}
	} // namespace EventCollectionEditorSubsystemAuditionTestPrivate

	TEST_CLASS_WITH_FLAGS(EventCollectionEditorSubsystemAuditionTest, "Audio.Subsonic.Editor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	{
		USubsonicEventCollectionEditorSubsystem* Subsystem = nullptr;
		TUniquePtr<FScopedTestTransactionBuffer> TransactionBuffer;
		TArray<TWeakObjectPtr<USubsonicEventCollection>> OpenedCollections;

		BEFORE_EACH()
		{
			ASSERT_THAT(IsNotNull(GEditor));
			Subsystem = GEditor->GetEditorSubsystem<USubsonicEventCollectionEditorSubsystem>();
			ASSERT_THAT(IsNotNull(Subsystem));
			TransactionBuffer = MakeUnique<FScopedTestTransactionBuffer>();
		}

		AFTER_EACH()
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			if (Subsystem)
			{
				Subsystem->StopAudition();
			}

			UAssetEditorSubsystem* AssetEditors = GetAssetEditors();
			for (const TWeakObjectPtr<USubsonicEventCollection>& Opened : OpenedCollections)
			{
				USubsonicEventCollection* Collection = Opened.Get();
				if (AssetEditors && Collection)
				{
					AssetEditors->CloseAllEditorsForAsset(Collection);
				}
			}
			OpenedCollections.Reset();
			TransactionBuffer.Reset();
		}

		// Opens the Event Collection Editor on Collection, as a script does with AssetEditorSubsystem.
		FEventCollectionEditor* OpenEditor(USubsonicEventCollection& Collection)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			UAssetEditorSubsystem* AssetEditors = GetAssetEditors();
			if (!AssetEditors)
			{
				return nullptr;
			}
			AssetEditors->OpenEditorForAsset(&Collection);
			OpenedCollections.Add(&Collection);
			return FindEditor(Collection);
		}

		// Whether the editor's preview scene has an audio device, checked on the editor so nothing raises.
		bool HasDevice(FEventCollectionEditor& Editor)
		{
			Editor.StartAudition();
			const bool bHasDevice = Editor.IsAuditioning();
			Editor.StopAudition();
			return bHasDevice;
		}

		// Starts the audition of Collection's open editor. False, logging the skip, when the editor's own audition doesn't start,
		// as its preview scene gets no audio device under -nosound; checked on the editor first, so nothing raises then.
		bool StartWithAudio(USubsonicEventCollection* Collection)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			FEventCollectionEditor* Editor = Collection ? FindEditor(*Collection) : nullptr;
			if (!Editor)
			{
				AddError(TEXT("No Event Collection Editor is open"));
				return false;
			}

			if (!HasDevice(*Editor))
			{
				AddWarning(TEXT("Skipped: the Event Collection Editor's preview scene has no audio device"));
				return false;
			}

			const FString Error = CaptureRaisedError([this, Collection]() { Subsystem->StartAudition(Collection); });
			if (!Error.IsEmpty())
			{
				AddError(FString::Printf(TEXT("StartAudition raised: %s"), *Error));
				return false;
			}
			return Subsystem->IsAuditioning();
		}

		// A collection whose Hit event plays an engine wave through Play Sound on SoundHandleName, its shared volume bound to Gain
		// when bBindVolume is set, with its editor open and its audition started. Null, logging the skip, without a wave or a device.
		USubsonicEventCollection* StartPlaySoundAudition(bool bBindVolume)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			UScriptStruct* PlaySoundStruct = FindPlaySoundStruct();
			if (!PlaySoundStruct)
			{
				AddError(TEXT("Play Sound's type isn't loaded"));
				return nullptr;
			}

			USoundWave* Wave = FindTestWave();
			if (!Wave)
			{
				AddWarning(TEXT("Skipped: the engine has no wave to play"));
				return nullptr;
			}

			USubsonicEventCollection* Collection = MakeAuditionCollection(*Subsystem);
			Subsystem->AddAction(Collection, HitEventName, PlaySoundStruct);
			Subsystem->SetActionAudioHandle(Collection, HitEventName, 0, SoundHandleName.ToString());
			Subsystem->SetContainerSound(Collection, HitEventName, 0, Wave);
			if (bBindVolume)
			{
				Subsystem->BindActionProperty(Collection, HitEventName, 0, SharedVolumePath, GainName);
			}

			if (!OpenEditor(*Collection))
			{
				AddError(TEXT("The Event Collection Editor didn't open"));
				return nullptr;
			}
			return StartWithAudio(Collection) ? Collection : nullptr;
		}

		TEST_METHOD(BrowserPreviewSettingsAreSetAsTheToolbarSetsThem)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = MakeAuditionCollection(*Subsystem);
			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();
			Subsystem->SetBrowserPreviewEvent(Collection, PlayEventName);
			Subsystem->SetBrowserPreviewTimeout(Collection, true, 2.5f);
			ASSERT_THAT(AreEqual(TransactionCount + 2, TransactionBuffer->GetUndoableTransactionCount()));
			FSubsonicEventCollectionDescription Description = Subsystem->DescribeEventCollection(Collection);
			ASSERT_THAT(AreEqual(PlayEventName, Description.BrowserPreviewEvent));
			ASSERT_THAT(IsTrue(Description.bBrowserPreviewTimeoutEnabled));
			ASSERT_THAT(IsNear(2.5f, Description.BrowserPreviewTimeout, UE_KINDA_SMALL_NUMBER));

			// The same settings change nothing.
			Subsystem->SetBrowserPreviewEvent(Collection, PlayEventName);
			Subsystem->SetBrowserPreviewTimeout(Collection, true, 2.5f);
			ASSERT_THAT(AreEqual(TransactionCount + 2, TransactionBuffer->GetUndoableTransactionCount()));

			// The drop-down lists only public events; a timeout can't be negative.
			FString Error = CaptureError(*TestRunner, TEXT("SetBrowserPreviewEvent: event 'Secret'"), [this, Collection]() { Subsystem->SetBrowserPreviewEvent(Collection, SecretEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("previews only public events"))));
			Error = CaptureError(*TestRunner, TEXT("SetBrowserPreviewTimeout: Seconds must be zero or more"), [this, Collection]() { Subsystem->SetBrowserPreviewTimeout(Collection, true, -1.0f); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			// Removing the event clears the preview event, and undo brings both back.
			Subsystem->RemoveEvent(Collection, PlayEventName);
			ASSERT_THAT(IsTrue(Subsystem->DescribeEventCollection(Collection).BrowserPreviewEvent.IsNone()));
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(AreEqual(PlayEventName, Subsystem->DescribeEventCollection(Collection).BrowserPreviewEvent));

			Subsystem->SetBrowserPreviewEvent(Collection, NAME_None);
			ASSERT_THAT(IsTrue(Subsystem->DescribeEventCollection(Collection).BrowserPreviewEvent.IsNone()));
		}

		TEST_METHOD(StartAuditionRaisesWithoutAnOpenEditor)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = MakeAuditionCollection(*Subsystem);
			const FString Error = CaptureError(*TestRunner, TEXT("StartAudition: no Event Collection Editor is open for"), [this, Collection]() { Subsystem->StartAudition(Collection); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("open one with AssetEditorSubsystem first"))));
			ASSERT_THAT(IsFalse(Subsystem->IsAuditioning()));

			const FString NullError = CaptureError(*TestRunner, TEXT("StartAudition: Collection must not be null"), [this]() { Subsystem->StartAudition(nullptr); });
			ASSERT_THAT(IsFalse(NullError.IsEmpty()));
		}

		TEST_METHOD(StartAuditionRaisesWithoutAnAudioDevice)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = MakeAuditionCollection(*Subsystem);
			FEventCollectionEditor* Editor = OpenEditor(*Collection);
			ASSERT_THAT(IsNotNull(Editor));
			if (HasDevice(*Editor))
			{
				AddInfo(TEXT("Skipped: the preview scene has an audio device, so the start doesn't raise"));
				return;
			}

			// Without a device the start raises and starts nothing.
			const FString Error = CaptureError(*TestRunner, TEXT("StartAudition: the Event Collection Editor of"), [this, Collection]() { Subsystem->StartAudition(Collection); });
			ASSERT_THAT(IsTrue(Error.Contains(NoDeviceError)));
			ASSERT_THAT(IsFalse(Editor->IsAuditioning()));
			ASSERT_THAT(IsFalse(Subsystem->IsAuditioning()));

			// Firing an event starts the audition when none runs, so it raises the same.
			const FString FireError = CaptureError(*TestRunner, TEXT("FireAuditionEvent: the Event Collection Editor of"), [this]() { Subsystem->FireAuditionEvent(HitEventName); });
			ASSERT_THAT(IsTrue(FireError.Contains(TEXT("has no audio device"))));
		}

		TEST_METHOD(AuditionCallsRaiseOnceTheEditorClosesOrTheAuditionStops)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = MakeAuditionCollection(*Subsystem);
			ASSERT_THAT(IsNotNull(OpenEditor(*Collection)));
			if (!StartWithAudio(Collection))
			{
				// Without a device the start still names the collection, so the calls below find its editor stopped.
				CaptureError(*TestRunner, TEXT("StartAudition: the Event Collection Editor of"), [this, Collection]() { Subsystem->StartAudition(Collection); });
			}
			// The editor's own Stop Audition, which the script still follows.
			FEventCollectionEditor* Editor = FindEditor(*Collection);
			ASSERT_THAT(IsNotNull(Editor));
			Editor->StopAudition();
			ASSERT_THAT(IsFalse(Subsystem->IsAuditioning()));

			struct FCase
			{
				const TCHAR* Name;
				TFunction<void()> Call;
			};
			const TArray<FCase> Cases = {
				{ TEXT("SetAuditionFloatParameter"), [this]() { Subsystem->SetAuditionFloatParameter(GainName, 0.5f); } },
				{ TEXT("SetAuditionIntParameter"), [this]() { Subsystem->SetAuditionIntParameter(CountName, 2); } },
				{ TEXT("SetAuditionBoolParameter"), [this]() { Subsystem->SetAuditionBoolParameter(MuteName, true); } },
				{ TEXT("SetAuditionParameter"), [this]() { Subsystem->SetAuditionParameter(GainName, TEXT("0.5")); } },
				{ TEXT("ClearAuditionParameter"), [this]() { Subsystem->ClearAuditionParameter(GainName); } },
				{ TEXT("ClearAuditionParameters"), [this]() { Subsystem->ClearAuditionParameters(); } },
				{ TEXT("GetAuditionParameters"), [this]() { Subsystem->GetAuditionParameters(); } }
			};
			for (const FCase& Case : Cases)
			{
				const FString Expected = FString::Printf(TEXT("%s: the audition of"), Case.Name);
				const FString Error = CaptureError(*TestRunner, Expected, [&Case]() { Case.Call(); });
				ASSERT_THAT(IsTrue(Error.Contains(TEXT("isn't running, as its editor stopped it; call StartAudition again"))));
			}

			// Closing the editor ends its audition, and the calls say so.
			UAssetEditorSubsystem* AssetEditors = GetAssetEditors();
			ASSERT_THAT(IsNotNull(AssetEditors));
			AssetEditors->CloseAllEditorsForAsset(Collection);
			const FString Error = CaptureError(*TestRunner, TEXT("FireAuditionEvent: the Event Collection Editor of"), [this]() { Subsystem->FireAuditionEvent(HitEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("was closed, which stops its audition"))));
			ASSERT_THAT(IsFalse(Subsystem->IsAuditioning()));

			// StopAudition forgets the audition, so the calls ask for a start.
			Subsystem->StopAudition();
			const FString StartError = CaptureError(*TestRunner, TEXT("SetAuditionFloatParameter: no audition was started"), [this]() { Subsystem->SetAuditionFloatParameter(GainName, 0.5f); });
			ASSERT_THAT(IsTrue(StartError.Contains(TEXT("call StartAudition with it first"))));
		}

		TEST_METHOD(StartAuditionStartsTheOpenEditorsAuditionAndFiresItsAutoAuditionEvents)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = MakeAuditionCollection(*Subsystem);
			FEventCollectionEditor* Editor = OpenEditor(*Collection);
			ASSERT_THAT(IsNotNull(Editor));
			if (!StartWithAudio(Collection))
			{
				return;
			}

			// The script drives the editor's own audition, which its toolbar shows and stops.
			ASSERT_THAT(IsTrue(Editor->IsAuditioning()));
			ASSERT_THAT(IsNotNull(Editor->GetAuditionExecutor()));
			const USubsonicEventCollectionExecutor* Executor = Editor->GetAuditionExecutor();

			// A running audition keeps running.
			Subsystem->StartAudition(Collection);
			ASSERT_THAT(IsTrue(Editor->GetAuditionExecutor() == Executor));

			Editor->StopAudition();
			ASSERT_THAT(IsFalse(Subsystem->IsAuditioning()));

			// The event's play button starts the audition again when none runs.
			Subsystem->FireAuditionEvent(HitEventName);
			ASSERT_THAT(IsTrue(Subsystem->IsAuditioning()));

			Subsystem->StopAudition();
			ASSERT_THAT(IsFalse(Editor->IsAuditioning()));
		}

		TEST_METHOD(FireAuditionEventRefusesMissingAndPrivateEvents)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = MakeAuditionCollection(*Subsystem);
			ASSERT_THAT(IsNotNull(OpenEditor(*Collection)));
			if (!StartWithAudio(Collection))
			{
				return;
			}

			FString Error = CaptureError(*TestRunner, TEXT("FireAuditionEvent: '"), [this]() { Subsystem->FireAuditionEvent("Missing"); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("has no event 'Missing' (see DescribeEventCollection)"))));
			Error = CaptureError(*TestRunner, TEXT("FireAuditionEvent: event 'Secret'"), [this]() { Subsystem->FireAuditionEvent(SecretEventName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("call SetEventPublic to audition it"))));
			ASSERT_THAT(IsTrue(Subsystem->IsAuditioning()));
		}

		TEST_METHOD(AuditionOverridesWriteThePublicParameterTheExecutorReads)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			// The child's private Bool Gain shadows the parent's public Float Gain, which the executor writes (1071697).
			USubsonicEventCollection* Parent = MakeAuditionCollection(*Subsystem);
			USubsonicEventCollection* Collection = MakeChild(*Parent);
			FSubsonicParameterStore& Parameters = Collection->GetMutableDefinition().GetMutableParameters();
			Parameters.GetParameters().AddProperty(GainName, EPropertyBagPropertyType::Bool);
			Parameters.GetParameters().AddProperty("Label", EPropertyBagPropertyType::String);
			Parameters.SetMemberAccess("Label", ESubsonicMemberAccess::Public);
			Parameters.GetParameters().AddProperty("Secret", EPropertyBagPropertyType::Float);
			Parameters.GetParameters().AddContainerProperty("Gains", EPropertyBagContainerType::Array, EPropertyBagPropertyType::Float);
			Parameters.SetMemberAccess("Gains", ESubsonicMemberAccess::Public);
			Parameters.GetParameters().AddProperty("Sounds", EPropertyBagPropertyType::Struct, FSoundContainer::StaticStruct());
			Parameters.SetMemberAccess("Sounds", ESubsonicMemberAccess::Public);
			FEventCollectionEditor* Editor = OpenEditor(*Collection);
			ASSERT_THAT(IsNotNull(Editor));
			if (!StartWithAudio(Collection))
			{
				return;
			}
			const USubsonicEventCollectionExecutor* Executor = Editor->GetAuditionExecutor();
			ASSERT_THAT(IsNotNull(Executor));

			Subsystem->SetAuditionFloatParameter(GainName, 0.5f);
			Subsystem->SetAuditionIntParameter(CountName, 3);
			Subsystem->SetAuditionBoolParameter(MuteName, true);
			Subsystem->SetAuditionParameter("Label", TEXT("Loud"));
			const FSubsonicParameterStore& Overrides = Executor->GetExecutor().GetParameters();
			ASSERT_THAT(IsTrue(Overrides.HasParameter(GainName)));
			ASSERT_THAT(IsTrue(Overrides.HasParameter(CountName)));
			ASSERT_THAT(IsTrue(Overrides.HasParameter(MuteName)));
			ASSERT_THAT(IsTrue(Overrides.HasParameter("Label")));

			const TMap<FName, FString> ReadBack = Subsystem->GetAuditionParameters();
			ASSERT_THAT(AreEqual(4, ReadBack.Num()));
			ASSERT_THAT(AreEqual(FString(TEXT("0.500000")), ReadBack.FindRef(GainName)));
			ASSERT_THAT(AreEqual(FString(TEXT("3")), ReadBack.FindRef(CountName)));
			ASSERT_THAT(AreEqual(FString(TEXT("True")), ReadBack.FindRef(MuteName)));
			ASSERT_THAT(AreEqual(FString(TEXT("Loud")), ReadBack.FindRef("Label")));

			// A struct value keeps its zero-valued fields, so the text sets the same value again.
			Subsystem->SetAuditionParameter("Sounds", TEXT("(LoadBehavior=OnExecution)"));
			const FString SoundsText = Subsystem->GetAuditionParameters().FindRef("Sounds");
			ASSERT_THAT(IsTrue(SoundsText.Contains(TEXT("LoadBehavior=OnExecution"))));
			Subsystem->SetAuditionParameter("Sounds", SoundsText);
			ASSERT_THAT(AreEqual(SoundsText, Subsystem->GetAuditionParameters().FindRef("Sounds")));

			// Values written as plain decimal text, which the float importer reads, small and large ones included.
			for (const float Value : { 0.5f, 1.0e-5f, 1.0e10f })
			{
				Subsystem->SetAuditionFloatParameter(GainName, Value);
				const TValueOrError<float, EPropertyBagResult> Stored = Executor->GetExecutor().GetParameters().GetConstParameters().GetValueFloat(GainName);
				ASSERT_THAT(IsTrue(Stored.HasValue()));
				ASSERT_THAT(IsNear(Value, Stored.GetValue(), FMath::Abs(Value) * 1.0e-6f));
			}

			Subsystem->ClearAuditionParameter(GainName);
			ASSERT_THAT(IsFalse(Executor->GetExecutor().GetParameters().HasParameter(GainName)));
			FString Error = CaptureError(*TestRunner, TEXT("ClearAuditionParameter: the audition doesn't override parameter 'Gain'"), [this]() { Subsystem->ClearAuditionParameter(GainName); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("set it with a SetAudition function first"))));
			Subsystem->ClearAuditionParameters();
			ASSERT_THAT(IsFalse(Executor->GetExecutor().GetParameters().HasParameter(CountName)));
			ASSERT_THAT(IsTrue(Subsystem->GetAuditionParameters().IsEmpty()));

			struct FRefusedCase
			{
				const TCHAR* Expected;
				const TCHAR* Hint;
				TFunction<void()> Call;
			};
			const TArray<FRefusedCase> Cases = {
				{ TEXT("SetAuditionFloatParameter: parameter 'Secret' of"), TEXT("call SetParameterPublic first"), [this]() { Subsystem->SetAuditionFloatParameter("Secret", 1.0f); } },
				{ TEXT("SetAuditionFloatParameter: '"), TEXT("see Parameters in DescribeEventCollection"), [this]() { Subsystem->SetAuditionFloatParameter("Missing", 1.0f); } },
				{ TEXT("SetAuditionIntParameter: parameter 'Gain' of"), TEXT("SetAuditionParameter with its value as text"), [this]() { Subsystem->SetAuditionIntParameter(GainName, 1); } },
				{ TEXT("SetAuditionFloatParameter: parameter 'Gains' of"), TEXT("overrides single values only"), [this]() { Subsystem->SetAuditionFloatParameter("Gains", 1.0f); } },
				{ TEXT("SetAuditionFloatParameter: Value must be a finite number"), TEXT("finite"), [this]() { Subsystem->SetAuditionFloatParameter(GainName, std::numeric_limits<float>::infinity()); } },
				{ TEXT("SetAuditionParameter: 'loud' is not a valid"), TEXT("use the format DescribeEventCollection exports"), [this]() { Subsystem->SetAuditionParameter(CountName, TEXT("loud")); } },
				{ TEXT("SetAuditionBoolParameter: Name must not be None"), TEXT("None"), [this]() { Subsystem->SetAuditionBoolParameter(NAME_None, true); } },
				{ TEXT("ClearAuditionParameter: Name must not be None"), TEXT("None"), [this]() { Subsystem->ClearAuditionParameter(NAME_None); } }
			};
			for (const FRefusedCase& Case : Cases)
			{
				Error = CaptureError(*TestRunner, Case.Expected, [&Case]() { Case.Call(); });
				ASSERT_THAT(IsTrue(Error.Contains(Case.Hint)));
			}
		}

		TEST_METHOD(AScriptEditOfAParameterDefaultReachesTheAuditionsPlayingSound)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = StartPlaySoundAudition(true /* bBindVolume */);
			if (!Collection)
			{
				return;
			}
			FEventCollectionEditor* Editor = FindEditor(*Collection);
			ASSERT_THAT(IsNotNull(Editor));
			const USubsonicEventCollectionExecutor* Executor = Editor->GetAuditionExecutor();
			ASSERT_THAT(IsNotNull(Executor));

			// Runs the device's commands here, so the play and each edit sent to the sound are there to read at once.
			FAudioThreadSuspendContext AudioThreadSuspend;
			Subsystem->FireAuditionEvent(HitEventName);
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = FindAuditionSound(*Executor);
			ASSERT_THAT(IsNotNull(Sound));
			CA_ASSUME(Sound);
			ASSERT_THAT(IsNear(1.0f, ReadDeviceVolume(*Executor, *Sound).Get(0.0f), 0.001f));

			// Gain's new default reaches the playing sound's volume.
			Subsystem->SetParameterValue(Collection, NAME_None, GainName, TEXT("-6.0"));
			ASSERT_THAT(IsNear(::Audio::ConvertToLinear(-6.0f), ReadDeviceVolume(*Executor, *Sound).Get(0.0f), 0.001f));
		}

		TEST_METHOD(AScriptEditOfAnActionReachesTheAuditionsPlayingSound)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = StartPlaySoundAudition(false /* bBindVolume */);
			if (!Collection)
			{
				return;
			}
			FEventCollectionEditor* Editor = FindEditor(*Collection);
			ASSERT_THAT(IsNotNull(Editor));
			const USubsonicEventCollectionExecutor* Executor = Editor->GetAuditionExecutor();
			ASSERT_THAT(IsNotNull(Executor));

			// Runs the device's commands here, so the play and each edit sent to the sound are there to read at once.
			FAudioThreadSuspendContext AudioThreadSuspend;
			Subsystem->FireAuditionEvent(HitEventName);
			const TSharedPtr<FSubsonicActiveSoundInstance> Sound = FindAuditionSound(*Executor);
			ASSERT_THAT(IsNotNull(Sound));
			CA_ASSUME(Sound);
			ASSERT_THAT(IsNear(1.0f, ReadDeviceVolume(*Executor, *Sound).Get(0.0f), 0.001f));

			// The action's new shared volume reaches the playing sound.
			Subsystem->SetActionProperty(Collection, HitEventName, 0, SharedVolumePath, TEXT("-6.0"));
			ASSERT_THAT(IsNear(::Audio::ConvertToLinear(-6.0f), ReadDeviceVolume(*Executor, *Sound).Get(0.0f), 0.001f));
		}

		TEST_METHOD(EventAutoAuditionIsSetAndReadAsOneUndoableEdit)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = MakeAuditionCollection(*Subsystem);
			ASSERT_THAT(IsFalse(Subsystem->GetEventAutoAudition(Collection, HitEventName)));

			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();
			Subsystem->SetEventAutoAudition(Collection, HitEventName, true);
			ASSERT_THAT(AreEqual(TransactionCount + 1, TransactionBuffer->GetUndoableTransactionCount()));
			ASSERT_THAT(IsTrue(Subsystem->GetEventAutoAudition(Collection, HitEventName)));

			// The editor reads the same flag.
			ASSERT_THAT(IsTrue(Collection->GetDefinition().GetAutoAudition(HitEventName)));

			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(IsFalse(Subsystem->GetEventAutoAudition(Collection, HitEventName)));
			ASSERT_THAT(IsTrue(GEditor->RedoTransaction()));
			ASSERT_THAT(IsTrue(Subsystem->GetEventAutoAudition(Collection, HitEventName)));

			// Setting the flag it holds writes nothing.
			const int32 SetCount = TransactionBuffer->GetUndoableTransactionCount();
			Subsystem->SetEventAutoAudition(Collection, HitEventName, true);
			ASSERT_THAT(AreEqual(SetCount, TransactionBuffer->GetUndoableTransactionCount()));

			Subsystem->SetEventAutoAudition(Collection, HitEventName, false);
			ASSERT_THAT(IsFalse(Subsystem->GetEventAutoAudition(Collection, HitEventName)));
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(IsTrue(Subsystem->GetEventAutoAudition(Collection, HitEventName)));
		}

		TEST_METHOD(EventAutoAuditionIsSetOnAnInheritedEvent)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Parent = MakeAuditionCollection(*Subsystem);
			USubsonicEventCollection* Child = MakeChild(*Parent);
			ASSERT_THAT(IsFalse(Subsystem->GetEventAutoAudition(Child, PlayEventName)));

			Subsystem->SetEventAutoAudition(Child, HitEventName, true);
			ASSERT_THAT(IsTrue(Subsystem->GetEventAutoAudition(Child, HitEventName)));
			ASSERT_THAT(IsFalse(Subsystem->GetEventAutoAudition(Parent, HitEventName)));
			ASSERT_THAT(IsTrue(GEditor->UndoTransaction()));
			ASSERT_THAT(IsFalse(Subsystem->GetEventAutoAudition(Child, HitEventName)));
		}

		TEST_METHOD(EventAutoAuditionRaisesForBadArguments)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			USubsonicEventCollection* Collection = MakeAuditionCollection(*Subsystem);

			FString Error = CaptureError(*TestRunner, TEXT("SetEventAutoAudition: Collection must not be null"), [this]() { Subsystem->SetEventAutoAudition(nullptr, HitEventName, true); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("GetEventAutoAudition: Collection must not be null"), [this]() { Subsystem->GetEventAutoAudition(nullptr, HitEventName); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("SetEventAutoAudition: EventName must not be None"), [this, Collection]() { Subsystem->SetEventAutoAudition(Collection, NAME_None, true); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("GetEventAutoAudition: EventName must not be None"), [this, Collection]() { Subsystem->GetEventAutoAudition(Collection, NAME_None); });
			ASSERT_THAT(IsFalse(Error.IsEmpty()));

			Error = CaptureError(*TestRunner, TEXT("SetEventAutoAudition: '"), [this, Collection]() { Subsystem->SetEventAutoAudition(Collection, "Missing", true); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("has no event 'Missing' (see DescribeEventCollection)"))));

			Error = CaptureError(*TestRunner, TEXT("GetEventAutoAudition: '"), [this, Collection]() { Subsystem->GetEventAutoAudition(Collection, "Missing"); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("has no event 'Missing' (see DescribeEventCollection)"))));

			const int32 TransactionCount = TransactionBuffer->GetUndoableTransactionCount();
			Error = CaptureError(*TestRunner, TEXT("SetEventAutoAudition: event 'Secret'"), [this, Collection]() { Subsystem->SetEventAutoAudition(Collection, SecretEventName, true); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("is private, and only public events can auto-audition; call SetEventPublic first"))));
			ASSERT_THAT(AreEqual(TransactionCount, TransactionBuffer->GetUndoableTransactionCount()));
			ASSERT_THAT(IsFalse(Subsystem->GetEventAutoAudition(Collection, SecretEventName)));
		}

		TEST_METHOD(EventAutoAuditionIsReadableButNotSettableOnAReadOnlyCollection)
		{
			using namespace EventCollectionEditorSubsystemAuditionTestPrivate;

			const FString AssetName = FString::Printf(TEXT("SSC_Test_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short));
			USubsonicEventCollection* Collection = Subsystem->CreateEventCollection(TestFolder, AssetName);
			ASSERT_THAT(IsNotNull(Collection));
			Subsystem->AddEvent(Collection, HitEventName);

			IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
			AssetTools.GetWritableFolderPermissionList()->AddDenyListItem(PermissionOwner, TestFolder);
			ON_SCOPE_EXIT
			{
				AssetTools.GetWritableFolderPermissionList()->UnregisterOwner(PermissionOwner);
				ObjectTools::DeleteObjectsUnchecked({ Collection });
			};

			const FString Error = CaptureError(*TestRunner, TEXT("is read-only"), [this, Collection]() { Subsystem->SetEventAutoAudition(Collection, HitEventName, true); });
			ASSERT_THAT(IsTrue(Error.Contains(TEXT("SetEventAutoAudition: "))));
			const FString ReadError = CaptureRaisedError([this, Collection]() { Subsystem->GetEventAutoAudition(Collection, HitEventName); });
			ASSERT_THAT(AreEqual(FString(), ReadError));
			ASSERT_THAT(IsFalse(Subsystem->GetEventAutoAudition(Collection, HitEventName)));
		}
	};
} // namespace UE::Subsonic::Editor::Test
