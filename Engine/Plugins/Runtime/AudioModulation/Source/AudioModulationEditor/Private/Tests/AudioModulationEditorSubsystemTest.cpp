// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetToolsModule.h"
#include "AudioDevice.h"
#include "AudioModulationEditorSubsystem.h"
#include "AudioModulationSettings.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "Factories/SoundControlBusFactory.h"
#include "Factories/SoundControlBusMixFactory.h"
#include "Factories/SoundModulationGeneratorFactory.h"
#include "Factories/SoundModulationParameterFactory.h"
#include "Factories/SoundModulationPatchFactory.h"
#include "Generators/SoundModulationADEnvelope.h"
#include "Generators/SoundModulationLFO.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Paths.h"
#include "ObjectTools.h"
#include "SoundControlBus.h"
#include "SoundControlBusMix.h"
#include "SoundModulationParameter.h"
#include "SoundModulationPatch.h"
#include "UObject/StrongObjectPtr.h"

BEGIN_DEFINE_SPEC(
	FAudioModulationEditorSubsystemSpec,
	TEXT("Audio.Editor.AudioModulationEditorSubsystem"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	const TCHAR* TestFolder = TEXT("/Game/AudioModulationEditorSubsystemSpec");
	const FName PermissionOwner = TEXT("AudioModulationEditorSubsystemSpec");

	UAudioModulationEditorSubsystem* Subsystem = nullptr;
	TArray<TWeakObjectPtr<UObject>> Created;
	TArray<TWeakObjectPtr<USoundControlBusMix>> ActivatedMixes;
	FString ConfigFileToRestore;
	TOptional<TArray<uint8>> OriginalConfig;

	static IAssetTools& GetAssetTools()
	{
		return FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
	}

	template<typename TAsset>
	TAsset* NewAsset(UClass* AssetClass, UFactory* Factory, const FString& Folder = FString())
	{
		const FString Name = FString::Printf(TEXT("Spec_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short));
		TAsset* Asset = Cast<TAsset>(GetAssetTools().CreateAsset(Name, Folder.IsEmpty() ? FString(TestFolder) : Folder, AssetClass, Factory));
		TestNotNull(TEXT("Created asset"), Asset);
		Created.Add(Asset);
		return Asset;
	}

	USoundModulationParameterVolume* NewVolumeParameter()
	{
		return NewAsset<USoundModulationParameterVolume>(USoundModulationParameterVolume::StaticClass(), NewObject<USoundModulationParameterFactory>());
	}

	USoundControlBus* NewBus(USoundModulationParameter* Parameter, const FString& Folder = FString())
	{
		USoundControlBus* Bus = NewAsset<USoundControlBus>(USoundControlBus::StaticClass(), NewObject<USoundControlBusFactory>(), Folder);
		if (Bus)
		{
			Bus->Parameter = Parameter;
		}
		return Bus;
	}

	USoundControlBusMix* NewMix(TArray<FSoundControlBusMixStage> Stages)
	{
		USoundControlBusMix* Mix = NewAsset<USoundControlBusMix>(USoundControlBusMix::StaticClass(), NewObject<USoundControlBusMixFactory>());
		if (Mix)
		{
			Mix->MixStages = MoveTemp(Stages);
		}
		return Mix;
	}

	USoundControlBusMix* NewVolumeMix(float TargetValue = 1.0f)
	{
		return NewMix({ FSoundControlBusMixStage(NewBus(NewVolumeParameter()), TargetValue) });
	}

	USoundModulationPatch* NewPatch()
	{
		return NewAsset<USoundModulationPatch>(USoundModulationPatch::StaticClass(), NewObject<USoundModulationPatchFactory>());
	}

	FString GetProfileDirectory() const
	{
		return FPaths::GeneratedConfigDir() + TEXT("AudioModulation") + TestFolder;
	}

	static bool HasModulationAudioDevice()
	{
		UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		const FAudioDeviceHandle AudioDevice = EditorWorld ? EditorWorld->GetAudioDevice() : FAudioDeviceHandle();
		return AudioDevice.IsValid() && AudioDevice->IsModulationPluginEnabled() && AudioDevice->ModulationInterface.IsValid();
	}

	// RaiseScriptError only reports from inside a script frame, which a direct C++ call doesn't have.
	static FString CaptureErrors(TFunction<void()>&& Call)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
		return Capture.GetCapturedMessage();
	}

	FString ExpectRaise(const FString& Expected, TFunction<void()>&& Call)
	{
		AddExpectedMessagePlain(Expected, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		const FString Raised = CaptureErrors(MoveTemp(Call));
		// The expected text must stay out of this message, or a missing raise matches the expected log above and passes.
		if (!TestTrue(TEXT("Expected error raised"), Raised.Contains(Expected)))
		{
			AddInfo(FString::Printf(TEXT("Raised: '%s'"), *Raised));
		}
		return Raised;
	}

	void ExpectNoRaise(const TCHAR* What, TFunction<void()>&& Call)
	{
		TestEqual(What, CaptureErrors(MoveTemp(Call)), FString());
	}

END_DEFINE_SPEC(FAudioModulationEditorSubsystemSpec)

void FAudioModulationEditorSubsystemSpec::Define()
{
	BeforeEach([this]()
	{
		Subsystem = GEditor ? GEditor->GetEditorSubsystem<UAudioModulationEditorSubsystem>() : nullptr;
		TestNotNull(TEXT("Subsystem"), Subsystem);
	});

	AfterEach([this]()
	{
		GetAssetTools().GetFolderPermissionList()->UnregisterOwner(PermissionOwner);
		GetAssetTools().GetWritableFolderPermissionList()->UnregisterOwner(PermissionOwner);
		GetAssetTools().GetAssetClassPathPermissionList(EAssetClassAction::CreateAsset)->UnregisterOwner(PermissionOwner);

		for (const TWeakObjectPtr<USoundControlBusMix>& Mix : ActivatedMixes)
		{
			if (Mix.IsValid())
			{
#if ENABLE_AUDIO_DEBUG
				if (Mix->IsDebugSoloed())
				{
					Mix->SetDebugSoloed(false);
				}
				if (Mix->IsDebugExplicitlyMuted())
				{
					Mix->SetDebugMuted(false);
				}
#endif
				CaptureErrors([this, &Mix]() { Subsystem->DeactivateMix(Mix.Get()); });
			}
		}
		ActivatedMixes.Reset();

		TArray<UObject*> ToDelete;
		for (const TWeakObjectPtr<UObject>& Asset : Created)
		{
			if (Asset.IsValid())
			{
				ToDelete.Add(Asset.Get());
			}
		}
		ObjectTools::DeleteObjectsUnchecked(ToDelete);
		Created.Reset();

		IFileManager::Get().DeleteDirectory(*GetProfileDirectory(), false /* RequireExists */, true /* Tree */);

		if (!ConfigFileToRestore.IsEmpty())
		{
			if (OriginalConfig.IsSet())
			{
				FFileHelper::SaveArrayToFile(OriginalConfig.GetValue(), *ConfigFileToRestore);
			}
			else
			{
				IFileManager::Get().Delete(*ConfigFileToRestore);
			}
			ConfigFileToRestore.Reset();
			OriginalConfig.Reset();
		}
	});

	Describe(TEXT("Unit conversion"), [this]()
	{
		It(TEXT("converts between dB and normalized volume"), [this]()
		{
			USoundModulationParameterVolume* Parameter = NewVolumeParameter();
			const float Normalized = Subsystem->ConvertUnitToNormalized(Parameter, -6.0f);
			TestEqual(TEXT("Normalized"), Normalized, FMath::Pow(10.0f, -6.0f / 20.0f), 1.e-3f);
			TestEqual(TEXT("Round trip"), Subsystem->ConvertNormalizedToUnit(Parameter, Normalized), -6.0f, 1.e-3f);
		});

		It(TEXT("rejects a null parameter"), [this]()
		{
			ExpectRaise(TEXT("ConvertUnitToNormalized: Parameter must not be null"), [this]() { Subsystem->ConvertUnitToNormalized(nullptr, 0.0f); });
			ExpectRaise(TEXT("ConvertNormalizedToUnit: Parameter must not be null"), [this]() { Subsystem->ConvertNormalizedToUnit(nullptr, 0.0f); });
		});
	});

	Describe(TEXT("SetParameterDefaultUnitValue"), [this]()
	{
		It(TEXT("sets the default in dB and updates the normalized default"), [this]()
		{
			USoundModulationParameterVolume* Parameter = NewVolumeParameter();
			ExpectNoRaise(TEXT("Raised"), [this, Parameter]() { Subsystem->SetParameterDefaultUnitValue(Parameter, -6.0f); });
			TestEqual(TEXT("Unit default"), Parameter->Settings.ValueUnit, -6.0f, 1.e-3f);
			TestEqual(TEXT("Normalized default"), Parameter->Settings.ValueNormalized, FMath::Pow(10.0f, -6.0f / 20.0f), 1.e-3f);
		});

		It(TEXT("rejects a null parameter or a non-finite value"), [this]()
		{
			USoundModulationParameterVolume* Parameter = NewVolumeParameter();
			ExpectRaise(TEXT("Parameter must not be null"), [this]() { Subsystem->SetParameterDefaultUnitValue(nullptr, -6.0f); });
			ExpectRaise(TEXT("must be finite"), [this, Parameter]() { Subsystem->SetParameterDefaultUnitValue(Parameter, NAN); });
		});
	});

	Describe(TEXT("SetMixStageUnitValue"), [this]()
	{
		It(TEXT("sets the stage target in dB and updates the normalized target"), [this]()
		{
			USoundControlBusMix* Mix = NewVolumeMix();
			ExpectNoRaise(TEXT("Raised"), [this, Mix]() { Subsystem->SetMixStageUnitValue(Mix, 0, -12.0f); });
			TestEqual(TEXT("Normalized target"), Mix->MixStages[0].Value.TargetValue, FMath::Pow(10.0f, -12.0f / 20.0f), 1.e-3f);
			TestEqual(TEXT("Unit target"), Mix->MixStages[0].Value.TargetUnitValue, -12.0f, 1.e-3f);
		});

		It(TEXT("can be undone"), [this]()
		{
			USoundControlBusMix* Mix = NewVolumeMix(1.0f);

			// Keeps the original undo buffer referenced while the guard swaps it out.
			const TStrongObjectPtr<UTransactor> OriginalBuffer(GEditor->Trans.Get());
			const TStrongObjectPtr<UTransBuffer> TestBuffer(NewObject<UTransBuffer>(GetTransientPackage()));
			TestBuffer->Initialize(1024 * 1024);
			TGuardValue<TObjectPtr<UTransactor>> BufferGuard(GEditor->Trans, TestBuffer.Get());

			Subsystem->SetMixStageUnitValue(Mix, 0, -12.0f);
			TestTrue(TEXT("Undo"), GEditor->UndoTransaction());
			TestEqual(TEXT("Target after undo"), Mix->MixStages[0].Value.TargetValue, 1.0f, 1.e-3f);
		});

		It(TEXT("rejects bad stages and values"), [this]()
		{
			USoundControlBus* BusWithoutParameter = NewBus(nullptr);
			USoundControlBusMix* Mix = NewMix({ FSoundControlBusMixStage(NewBus(NewVolumeParameter()), 1.0f), FSoundControlBusMixStage(nullptr, 1.0f), FSoundControlBusMixStage(BusWithoutParameter, 1.0f) });

			ExpectRaise(TEXT("Mix must not be null"), [this]() { Subsystem->SetMixStageUnitValue(nullptr, 0, -6.0f); });
			ExpectRaise(TEXT("stage index 3 is out of range"), [this, Mix]() { Subsystem->SetMixStageUnitValue(Mix, 3, -6.0f); });
			ExpectRaise(TEXT("stage index -1 is out of range"), [this, Mix]() { Subsystem->SetMixStageUnitValue(Mix, -1, -6.0f); });
			ExpectRaise(TEXT("has no bus"), [this, Mix]() { Subsystem->SetMixStageUnitValue(Mix, 1, -6.0f); });
			ExpectRaise(TEXT("has no parameter"), [this, Mix]() { Subsystem->SetMixStageUnitValue(Mix, 2, -6.0f); });
			ExpectRaise(TEXT("must be finite"), [this, Mix]() { Subsystem->SetMixStageUnitValue(Mix, 0, INFINITY); });
		});
	});

	Describe(TEXT("Mix profiles"), [this]()
	{
		It(TEXT("save and load round-trip the stages without changing the mix's profile index"), [this]()
		{
			USoundControlBusMix* Mix = NewVolumeMix(0.25f);
			USoundControlBus* Bus = Mix->MixStages[0].Bus;
			ActivatedMixes.Add(Mix);

			ExpectNoRaise(TEXT("Save raised"), [this, Mix]() { Subsystem->SaveMixToProfile(Mix, 3); });
			Mix->MixStages = { FSoundControlBusMixStage(Bus, 0.9f) };

			TArray<FSoundControlBusMixStage> Loaded;
			ExpectNoRaise(TEXT("Load raised"), [this, Mix, &Loaded]() { Loaded = Subsystem->LoadMixFromProfile(Mix, 3); });
			if (TestEqual(TEXT("Loaded stage count"), Loaded.Num(), 1))
			{
				TestEqual(TEXT("Loaded bus"), Loaded[0].Bus.Get(), Bus);
				TestEqual(TEXT("Loaded target"), Loaded[0].Value.TargetValue, 0.25f, 1.e-3f);
			}
			if (TestEqual(TEXT("Mix stage count"), Mix->MixStages.Num(), 1))
			{
				TestEqual(TEXT("Mix target"), Mix->MixStages[0].Value.TargetValue, 0.25f, 1.e-3f);
				TestEqual(TEXT("Mix target in dB"), Mix->MixStages[0].Value.TargetUnitValue, Bus->Parameter->ConvertNormalizedToUnit(0.25f), 1.e-3f);
			}
			TestEqual(TEXT("Profile index"), Mix->ProfileIndex, 0u);
		});

		It(TEXT("refuse a profile that uses a bus the user cannot see, and keep the mix unchanged"), [this]()
		{
			const FString HiddenFolder = FString(TestFolder) / TEXT("Hidden");
			USoundControlBus* HiddenBus = NewBus(NewVolumeParameter(), HiddenFolder);
			USoundControlBusMix* Mix = NewMix({ FSoundControlBusMixStage(HiddenBus, 0.25f) });
			ActivatedMixes.Add(Mix);
			Subsystem->SaveMixToProfile(Mix, 1);
			USoundControlBus* VisibleBus = NewBus(NewVolumeParameter());
			Mix->MixStages = { FSoundControlBusMixStage(VisibleBus, 0.9f) };

			GetAssetTools().GetFolderPermissionList()->AddDenyListItem(PermissionOwner, HiddenFolder);
			ExpectRaise(TEXT("which is not accessible"), [this, Mix]() { Subsystem->LoadMixFromProfile(Mix, 1); });
			if (TestEqual(TEXT("Stage count"), Mix->MixStages.Num(), 1))
			{
				TestEqual(TEXT("Bus kept"), Mix->MixStages[0].Bus.Get(), VisibleBus);
			}
#if ENABLE_AUDIO_DEBUG
			TestFalse(TEXT("Mix activated"), Mix->CanSetDebugSoloMute());
#endif
		});

		It(TEXT("refuse a profile none of whose buses load, and keep the mix unchanged"), [this]()
		{
			USoundControlBusMix* Mix = NewVolumeMix(0.9f);
			USoundControlBus* Bus = Mix->MixStages[0].Bus;
			ActivatedMixes.Add(Mix);
			const FString ProfilePath = GetProfileDirectory() / Mix->GetName() + TEXT("2.ini");
			TestTrue(TEXT("Profile written"), FFileHelper::SaveStringToFile(FString::Printf(TEXT("[%s/Missing.Missing]\nTargetValue=0.5\n"), TestFolder), *ProfilePath));
			ExpectRaise(TEXT("has no stage whose bus loads"), [this, Mix]() { Subsystem->LoadMixFromProfile(Mix, 2); });
			if (TestEqual(TEXT("Stage count"), Mix->MixStages.Num(), 1))
			{
				TestEqual(TEXT("Bus kept"), Mix->MixStages[0].Bus.Get(), Bus);
			}
#if ENABLE_AUDIO_DEBUG
			TestFalse(TEXT("Mix activated"), Mix->CanSetDebugSoloMute());
#endif
		});

		It(TEXT("reject bad input"), [this]()
		{
			USoundControlBusMix* Mix = NewVolumeMix();
			USoundControlBusMix* MixWithoutBus = NewMix({ FSoundControlBusMixStage(nullptr, 1.0f) });

			ExpectRaise(TEXT("SaveMixToProfile: Mix must not be null"), [this]() { Subsystem->SaveMixToProfile(nullptr, 0); });
			ExpectRaise(TEXT("ProfileIndex -1 must not be negative"), [this, Mix]() { Subsystem->SaveMixToProfile(Mix, -1); });
			ExpectRaise(TEXT("no stages with a bus to save"), [this, MixWithoutBus]() { Subsystem->SaveMixToProfile(MixWithoutBus, 0); });
			ExpectRaise(TEXT("LoadMixFromProfile: Mix must not be null"), [this]() { Subsystem->LoadMixFromProfile(nullptr, 0); });
			ExpectRaise(TEXT("does not exist"), [this, Mix]() { Subsystem->LoadMixFromProfile(Mix, 9); });
		});
	});

	Describe(TEXT("Mix activation, solo and mute"), [this]()
	{
		It(TEXT("reject a null or inactive mix"), [this]()
		{
			USoundControlBusMix* InactiveMix = NewVolumeMix();
			AddExpectedMessagePlain(TEXT("ctivateMix: Mix must not be null"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
			TestTrue(TEXT("ActivateMix raises"), CaptureErrors([this]() { Subsystem->ActivateMix(nullptr); }).StartsWith(TEXT("ActivateMix: Mix must not be null")));
			TestTrue(TEXT("DeactivateMix raises"), CaptureErrors([this]() { Subsystem->DeactivateMix(nullptr); }).StartsWith(TEXT("DeactivateMix: Mix must not be null")));
			ExpectRaise(TEXT("IsMixDebugSoloed: Mix must not be null"), [this]() { Subsystem->IsMixDebugSoloed(nullptr); });
			ExpectRaise(TEXT("IsMixDebugMuted: Mix must not be null"), [this]() { Subsystem->IsMixDebugMuted(nullptr); });
			ExpectRaise(TEXT("IsMixDebugExplicitlyMuted: Mix must not be null"), [this]() { Subsystem->IsMixDebugExplicitlyMuted(nullptr); });
#if ENABLE_AUDIO_DEBUG
			TestTrue(TEXT("Solo says the mix is not active"), ExpectRaise(TEXT("SetMixDebugSoloed: '"), [this, InactiveMix]() { Subsystem->SetMixDebugSoloed(InactiveMix, true); }).Contains(TEXT("is not active; activate it first")));
			TestTrue(TEXT("Mute says the mix is not active"), ExpectRaise(TEXT("SetMixDebugMuted: '"), [this, InactiveMix]() { Subsystem->SetMixDebugMuted(InactiveMix, true); }).Contains(TEXT("is not active; activate it first")));
			TestFalse(TEXT("Inactive mix soloed"), Subsystem->IsMixDebugSoloed(InactiveMix));
#endif
		});

#if ENABLE_AUDIO_DEBUG
		It(TEXT("unsolo and unmute an inactive mix without raising"), [this]()
		{
			USoundControlBusMix* InactiveMix = NewVolumeMix();
			ExpectNoRaise(TEXT("Unsolo raised"), [this, InactiveMix]() { Subsystem->SetMixDebugSoloed(InactiveMix, false); });
			ExpectNoRaise(TEXT("Unmute raised"), [this, InactiveMix]() { Subsystem->SetMixDebugMuted(InactiveMix, false); });
		});
#endif

#if ENABLE_AUDIO_DEBUG
		It(TEXT("solo one active mix, muting the other, then unsolo"), [this]()
		{
			if (!HasModulationAudioDevice())
			{
				AddInfo(TEXT("Skipped: the editor world has no audio device with Audio Modulation enabled."));
				return;
			}

			USoundControlBusMix* Soloed = NewVolumeMix(0.5f);
			USoundControlBusMix* Other = NewVolumeMix(0.5f);
			ActivatedMixes.Append({ Soloed, Other });
			ExpectNoRaise(TEXT("Activate raised"), [this, Soloed, Other]() { Subsystem->ActivateMix(Soloed); Subsystem->ActivateMix(Other); });

			ExpectNoRaise(TEXT("Solo raised"), [this, Soloed]() { Subsystem->SetMixDebugSoloed(Soloed, true); });
			TestTrue(TEXT("Soloed mix soloed"), Subsystem->IsMixDebugSoloed(Soloed));
			TestFalse(TEXT("Soloed mix muted"), Subsystem->IsMixDebugMuted(Soloed));
			TestTrue(TEXT("Other mix muted by the solo"), Subsystem->IsMixDebugMuted(Other));
			TestFalse(TEXT("Other mix explicitly muted by the solo"), Subsystem->IsMixDebugExplicitlyMuted(Other));

			Subsystem->SetMixDebugSoloed(Soloed, false);
			TestFalse(TEXT("Unsoloed"), Subsystem->IsMixDebugSoloed(Soloed));
			TestFalse(TEXT("Other mix unmuted"), Subsystem->IsMixDebugMuted(Other));

			ExpectNoRaise(TEXT("Mute raised"), [this, Other]() { Subsystem->SetMixDebugMuted(Other, true); });
			TestTrue(TEXT("Muted"), Subsystem->IsMixDebugMuted(Other));
			TestTrue(TEXT("Explicitly muted"), Subsystem->IsMixDebugExplicitlyMuted(Other));
		});
#endif
	});

	Describe(TEXT("Factories"), [this]()
	{
		It(TEXT("create the parameter and generator class a script asks for"), [this]()
		{
			const UObject* Volume = NewAsset<UObject>(USoundModulationParameterVolume::StaticClass(), NewObject<USoundModulationParameterFactory>());
			const UObject* Base = NewAsset<UObject>(USoundModulationParameter::StaticClass(), NewObject<USoundModulationParameterFactory>());
			const UObject* LFO = NewAsset<UObject>(USoundModulationGeneratorLFO::StaticClass(), NewObject<USoundModulationGeneratorFactory>());
			const UObject* Envelope = NewAsset<UObject>(USoundModulationGeneratorADEnvelope::StaticClass(), NewObject<USoundModulationGeneratorFactory>());
			TestTrue(TEXT("Volume parameter"), Volume && Volume->IsA<USoundModulationParameterVolume>());
			TestTrue(TEXT("Base parameter"), Base && Base->GetClass() == USoundModulationParameter::StaticClass());
			TestTrue(TEXT("LFO"), LFO && LFO->IsA<USoundModulationGeneratorLFO>());
			TestTrue(TEXT("Envelope"), Envelope && Envelope->IsA<USoundModulationGeneratorADEnvelope>());
		});

		It(TEXT("refuse a class the project does not allow creating"), [this]()
		{
			const TSharedRef<FPathPermissionList>& CreatePermissions = GetAssetTools().GetAssetClassPathPermissionList(EAssetClassAction::CreateAsset);
			CreatePermissions->AddDenyListItem(PermissionOwner, USoundModulationParameterVolume::StaticClass()->GetClassPathName().ToString());
			CreatePermissions->AddDenyListItem(PermissionOwner, USoundModulationGeneratorLFO::StaticClass()->GetClassPathName().ToString());

			UObject* Parameter = nullptr;
			UObject* Generator = nullptr;
			ExpectRaise(TEXT("SoundModulationParameterFactory: this project does not allow creating SoundModulationParameterVolume assets"), [this, &Parameter]()
			{
				Parameter = GetAssetTools().CreateAsset(TEXT("Spec_DeniedParameter"), TestFolder, USoundModulationParameterVolume::StaticClass(), NewObject<USoundModulationParameterFactory>());
			});
			ExpectRaise(TEXT("SoundModulationGeneratorFactory: this project does not allow creating SoundModulationGeneratorLFO assets"), [this, &Generator]()
			{
				Generator = GetAssetTools().CreateAsset(TEXT("Spec_DeniedGenerator"), TestFolder, USoundModulationGeneratorLFO::StaticClass(), NewObject<USoundModulationGeneratorFactory>());
			});
			Created.Append({ Parameter, Generator });
			TestNull(TEXT("Parameter created"), Parameter);
			TestNull(TEXT("Generator created"), Generator);
		});
	});

	Describe(TEXT("Patch input curve keys"), [this]()
	{
		It(TEXT("sets sorted keys, selects the Custom curve and reads them back"), [this]()
		{
			USoundModulationPatch* Patch = NewPatch();
			Patch->PatchSettings.Inputs[0].Transform.Curve = EWaveTableCurve::Exp;

			Subsystem->SetPatchInputCurveKeys(Patch, 0, { FVector2D(1.0, 1.0), FVector2D(0.0, 0.0), FVector2D(0.5, 0.8) });
			TestEqual(TEXT("Curve"), Patch->PatchSettings.Inputs[0].Transform.Curve, EWaveTableCurve::Custom);
			const TArray<FVector2D> Keys = Subsystem->GetPatchInputCurveKeys(Patch, 0);
			if (TestEqual(TEXT("Key count"), Keys.Num(), 3))
			{
				TestEqual(TEXT("Key 0"), Keys[0], FVector2D(0.0, 0.0));
				TestTrue(TEXT("Key 1"), Keys[1].Equals(FVector2D(0.5, 0.8), 1.e-4));
				TestEqual(TEXT("Key 2"), Keys[2], FVector2D(1.0, 1.0));
			}
		});

		It(TEXT("keeps the selected curve type when asked, and keeps keys under another type"), [this]()
		{
			USoundModulationPatch* Patch = NewPatch();
			Patch->PatchSettings.Inputs[0].Transform.Curve = EWaveTableCurve::Linear;

			Subsystem->SetPatchInputCurveKeys(Patch, 0, { FVector2D(0.1, 0.0), FVector2D(0.6, 0.9) }, true /* bCubicInterpolation */, false /* bSelectCustomCurve */);
			TestEqual(TEXT("Curve"), Patch->PatchSettings.Inputs[0].Transform.Curve, EWaveTableCurve::Linear);
			TestEqual(TEXT("Key count"), Subsystem->GetPatchInputCurveKeys(Patch, 0).Num(), 2);
		});

		It(TEXT("rejects bad input"), [this]()
		{
			USoundModulationPatch* Patch = NewPatch();
			const TArray<FVector2D> GoodKeys = { FVector2D(0.0, 0.0), FVector2D(1.0, 1.0) };

			ExpectRaise(TEXT("SetPatchInputCurveKeys: Patch must not be null"), [this, &GoodKeys]() { Subsystem->SetPatchInputCurveKeys(nullptr, 0, GoodKeys); });
			ExpectRaise(TEXT("input index 1 is out of range"), [this, Patch, &GoodKeys]() { Subsystem->SetPatchInputCurveKeys(Patch, 1, GoodKeys); });
			ExpectRaise(TEXT("Keys must not be empty"), [this, Patch]() { Subsystem->SetPatchInputCurveKeys(Patch, 0, {}); });
			ExpectRaise(TEXT("outside [0, 1]"), [this, Patch]() { Subsystem->SetPatchInputCurveKeys(Patch, 0, { FVector2D(1.5, 0.0) }); });
			ExpectRaise(TEXT("more than one key"), [this, Patch]() { Subsystem->SetPatchInputCurveKeys(Patch, 0, { FVector2D(0.5, 0.0), FVector2D(0.5, 1.0) }); });
			ExpectRaise(TEXT("must be finite"), [this, Patch]() { Subsystem->SetPatchInputCurveKeys(Patch, 0, { FVector2D(0.5, NAN) }); });
			AddExpectedMessagePlain(TEXT("must be finite"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			TestTrue(TEXT("A value too large for a float raises"), CaptureErrors([this, Patch]() { Subsystem->SetPatchInputCurveKeys(Patch, 0, { FVector2D(0.5, 1.e300) }); }).Contains(TEXT("must be finite")));
			ExpectRaise(TEXT("GetPatchInputCurveKeys: Patch must not be null"), [this]() { Subsystem->GetPatchInputCurveKeys(nullptr, 0); });
			ExpectRaise(TEXT("input index 2 is out of range"), [this, Patch]() { Subsystem->GetPatchInputCurveKeys(Patch, 2); });
		});
	});

	Describe(TEXT("Project modulation parameters"), [this]()
	{
		It(TEXT("lists the plugin's default parameters"), [this]()
		{
			const TArray<USoundModulationParameter*> Parameters = Subsystem->GetProjectModulationParameters();
			TestTrue(TEXT("Contains the plugin Volume parameter"), Parameters.ContainsByPredicate([](const USoundModulationParameter* Parameter)
			{
				return Parameter && Parameter->GetPathName() == TEXT("/AudioModulation/Volume.Volume");
			}));
		});

		// Writes the project's DefaultAudioModulation.ini like Project Settings does, so AfterEach restores the file.
		// With source control on, the save also checks the file out (or marks it for add) in the default changelist.
		It(TEXT("add and remove a parameter and persist it"), [this]()
		{
			// With source control on, saving a file outside the workspace logs a failed checkout first.
			AddExpectedMessagePlain(TEXT("Command: CheckOut"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, -1);
			// Re-registering logs an error for any parameter the project lists that no longer exists.
			AddExpectedMessagePlain(TEXT("Failed to load parameter"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, -1);

			const FString ConfigFile = FPaths::ConvertRelativePathToFull(GetDefault<UAudioModulationSettings>()->GetDefaultConfigFilename());
			if (FPaths::FileExists(ConfigFile))
			{
				TArray<uint8> ExistingConfig;
				if (!TestTrue(TEXT("Read the project config to restore it"), FFileHelper::LoadFileToArray(ExistingConfig, *ConfigFile)))
				{
					return;
				}
				OriginalConfig = MoveTemp(ExistingConfig);
			}
			ConfigFileToRestore = ConfigFile;

			USoundModulationParameterVolume* Parameter = NewVolumeParameter();
			const FString ParameterPath = Parameter->GetPathName();
			auto IsListed = [this, Parameter]() { return Subsystem->GetProjectModulationParameters().Contains(Parameter); };

			ExpectNoRaise(TEXT("Add raised"), [this, Parameter]() { Subsystem->AddProjectModulationParameter(Parameter); });
			TestTrue(TEXT("Listed after add"), IsListed());
			FString SavedConfig;
			FFileHelper::LoadFileToString(SavedConfig, *ConfigFile);
			TestTrue(TEXT("Saved after add"), SavedConfig.Contains(ParameterPath));
			ExpectRaise(TEXT("is already a project modulation parameter"), [this, Parameter]() { Subsystem->AddProjectModulationParameter(Parameter); });

			ExpectNoRaise(TEXT("Remove raised"), [this, Parameter]() { Subsystem->RemoveProjectModulationParameter(Parameter); });
			TestFalse(TEXT("Listed after remove"), IsListed());
			FFileHelper::LoadFileToString(SavedConfig, *ConfigFile);
			TestFalse(TEXT("Saved after remove"), SavedConfig.Contains(ParameterPath));
			ExpectRaise(TEXT("is not a project modulation parameter"), [this, Parameter]() { Subsystem->RemoveProjectModulationParameter(Parameter); });
		});

		It(TEXT("reject bad input"), [this]()
		{
			ExpectRaise(TEXT("AddProjectModulationParameter: Parameter must not be null"), [this]() { Subsystem->AddProjectModulationParameter(nullptr); });
			ExpectRaise(TEXT("RemoveProjectModulationParameter: Parameter must not be null"), [this]() { Subsystem->RemoveProjectModulationParameter(nullptr); });
			USoundModulationParameterVolume* SameNameAsVolume = Cast<USoundModulationParameterVolume>(GetAssetTools().CreateAsset(TEXT("Volume"), TestFolder, USoundModulationParameterVolume::StaticClass(), NewObject<USoundModulationParameterFactory>()));
			Created.Add(SameNameAsVolume);
			if (TestNotNull(TEXT("Parameter named Volume"), SameNameAsVolume))
			{
				ExpectRaise(TEXT("has the same name as project modulation parameter"), [this, SameNameAsVolume]() { Subsystem->AddProjectModulationParameter(SameNameAsVolume); });
			}
			USoundModulationParameterVolume* NotAnAsset = NewObject<USoundModulationParameterVolume>(GetTransientPackage());
			ExpectRaise(TEXT("is not an asset"), [this, NotAnAsset]() { Subsystem->AddProjectModulationParameter(NotAnAsset); });
		});
	});

	Describe(TEXT("Asset permissions"), [this]()
	{
		It(TEXT("reject editing a read-only asset"), [this]()
		{
			USoundModulationParameterVolume* Parameter = NewVolumeParameter();
			USoundControlBusMix* Mix = NewVolumeMix();
			GetAssetTools().GetWritableFolderPermissionList()->AddDenyListItem(PermissionOwner, TestFolder);

			AddExpectedMessagePlain(TEXT("is read-only"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
			TestTrue(TEXT("Parameter default raises"), CaptureErrors([this, Parameter]() { Subsystem->SetParameterDefaultUnitValue(Parameter, -6.0f); }).Contains(TEXT("is read-only")));
			TestTrue(TEXT("Mix stage raises"), CaptureErrors([this, Mix]() { Subsystem->SetMixStageUnitValue(Mix, 0, -6.0f); }).Contains(TEXT("is read-only")));
			TestEqual(TEXT("Conversion still reads"), CaptureErrors([this, Parameter]() { Subsystem->ConvertUnitToNormalized(Parameter, -6.0f); }), FString());
		});

		It(TEXT("reject reading an asset in a hidden folder"), [this]()
		{
			USoundModulationPatch* Patch = NewPatch();
			GetAssetTools().GetFolderPermissionList()->AddDenyListItem(PermissionOwner, TestFolder);
			ExpectRaise(TEXT("is not accessible"), [this, Patch]() { Subsystem->GetPatchInputCurveKeys(Patch, 0); });
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
