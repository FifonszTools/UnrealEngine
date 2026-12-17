// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AudioModulationEditorSubsystem.h"

#include "AudioDevice.h"
#include "AudioEditorScriptingUtils.h"
#include "AudioModulationSettings.h"
#include "Editor.h"
#include "Framework/Docking/TabManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Paths.h"
#include "ScopedTransaction.h"
#include "SoundControlBus.h"
#include "SoundModulationParameter.h"
#include "SoundModulationPatch.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AudioModulationEditorSubsystem)

#define LOCTEXT_NAMESPACE "AudioModulationEditorSubsystem"


namespace AudioModulation::Editor::SubsystemPrivate
{
	using namespace UE::Audio::EditorScripting;

	enum class EAssetAccess : uint8
	{
		Read,
		Write
	};

	// Returns Asset, or null after raising; callers use the result so static analysis sees the null check.
	template <typename AssetType>
	AssetType* ValidateAsset(const TCHAR* FunctionName, const TCHAR* ArgumentName, AssetType* Asset, EAssetAccess Access)
	{
		if (!Asset)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("%s must not be null"), ArgumentName));
			return nullptr;
		}

		const bool bCanAccess = Access == EAssetAccess::Write ? CheckCanWriteAsset(FunctionName, Asset) : CheckCanReadAsset(FunctionName, Asset);
		return bCanAccess ? Asset : nullptr;
	}

	bool ValidateFinite(const TCHAR* FunctionName, const TCHAR* ArgumentName, float Value)
	{
		if (FMath::IsFinite(Value))
		{
			return true;
		}

		RaiseError(FunctionName, FString::Printf(TEXT("%s %f must be finite"), ArgumentName, Value));
		return false;
	}

	bool ValidateProfileIndex(const TCHAR* FunctionName, int32 ProfileIndex)
	{
		if (ProfileIndex >= 0)
		{
			return true;
		}

		RaiseError(FunctionName, FString::Printf(TEXT("ProfileIndex %d must not be negative"), ProfileIndex));
		return false;
	}

	// Must match AudioModulation::FProfileSerializer::GetMixProfileConfigPath.
	FString GetMixProfileConfigPath(const USoundControlBusMix& Mix, int32 ProfileIndex)
	{
		FString ConfigPath = FPaths::GeneratedConfigDir() + TEXT("AudioModulation") + FPaths::GetPath(Mix.GetPathName()) / Mix.GetName();
		ConfigPath += ProfileIndex > 0 ? FString::Printf(TEXT("%i.ini"), ProfileIndex) : FString(TEXT(".ini"));
		return ConfigPath;
	}

	// Runs the mix's CallInEditor details panel button, so script and the details panel share one implementation.
	bool CallMixButton(const TCHAR* FunctionName, USoundControlBusMix& Mix, FName ButtonName)
	{
		UFunction* Function = Mix.FindFunction(ButtonName);
		if (!Function)
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' has no %s function"), *ToDisplayPath(&Mix), *ButtonName.ToString()));
			return false;
		}

		Mix.ProcessEvent(Function, nullptr);
		return true;
	}

	bool ValidateModulationDevice(const TCHAR* FunctionName, const USoundControlBusMix& Mix)
	{
		UWorld* EditorWorld = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		const FAudioDeviceHandle AudioDevice = EditorWorld ? EditorWorld->GetAudioDevice() : FAudioDeviceHandle();
		if (!AudioDevice.IsValid())
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' cannot be auditioned: the editor world has no audio device"), *ToDisplayPath(&Mix)));
			return false;
		}

		if (!AudioDevice->IsModulationPluginEnabled() || !AudioDevice->ModulationInterface.IsValid())
		{
			RaiseError(FunctionName, FString::Printf(TEXT("'%s' cannot be auditioned: the editor audio device does not have Audio Modulation enabled"), *ToDisplayPath(&Mix)));
			return false;
		}
		return true;
	}

	// Only enabling needs an active mix: a mix's solo and mute clear when it stops, so turning them off is always allowed.
	bool ValidateDebugSoloMute(const TCHAR* FunctionName, const USoundControlBusMix& Mix, bool bEnable)
	{
#if ENABLE_AUDIO_DEBUG
		if (!bEnable || Mix.CanSetDebugSoloMute())
		{
			return true;
		}
		RaiseError(FunctionName, FString::Printf(TEXT("'%s' is not active; activate it first (ActivateMix)"), *ToDisplayPath(&Mix)));
#else
		RaiseError(FunctionName, TEXT("mix solo and mute are not available in this build"));
#endif
		return false;
	}

	FProperty* FindPropertyChecked(const UStruct* Struct, FName PropertyName)
	{
		FProperty* Property = FindFProperty<FProperty>(Struct, PropertyName);
		check(Property);
		return Property;
	}

	void BeginEdit(UObject& Object, FProperty* MemberProperty)
	{
		Object.Modify();
		Object.PreEditChange(MemberProperty);
	}

	void EndEdit(UObject& Object, FProperty* MemberProperty, FProperty* Property)
	{
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Event.SetActiveMemberProperty(MemberProperty);
		Object.PostEditChangeProperty(Event);
		Object.MarkPackageDirty();
	}

	FSoundControlModulationInput* FindPatchInput(const TCHAR* FunctionName, USoundModulationPatch* Patch, int32 InputIndex, EAssetAccess Access)
	{
		Patch = ValidateAsset(FunctionName, TEXT("Patch"), Patch, Access);
		if (!Patch)
		{
			return nullptr;
		}

		TArray<FSoundControlModulationInput>& Inputs = Patch->PatchSettings.Inputs;
		if (!Inputs.IsValidIndex(InputIndex))
		{
			RaiseError(FunctionName, FString::Printf(TEXT("input index %d is out of range for '%s' (%d inputs)"), InputIndex, *ToDisplayPath(Patch), Inputs.Num()));
			return nullptr;
		}

		return &Inputs[InputIndex];
	}

	int32 FindProjectParameterIndex(const UAudioModulationSettings& Settings, const USoundModulationParameter& Parameter)
	{
		const FSoftObjectPath ParameterPath(&Parameter);
		return Settings.Parameters.IndexOfByKey(ParameterPath);
	}

	// Parameters are registered by object name, so two with the same name would replace each other.
	const FSoftObjectPath* FindProjectParameterWithName(const UAudioModulationSettings& Settings, FName ParameterName)
	{
		return Settings.Parameters.FindByPredicate([ParameterName](const FSoftObjectPath& Path) { return FName(Path.GetAssetName()) == ParameterName; });
	}

	// Must match the check in UE::Audio::EditorScripting::SaveDefaultConfig, so nothing is changed that can't be saved.
	bool CheckCanEditProjectSettings(const TCHAR* FunctionName)
	{
		if (FGlobalTabmanager::Get()->GetTabPermissionList()->PassesFilter(FName(TEXT("ProjectSettings"))))
		{
			return true;
		}
		RaiseError(FunctionName, TEXT("Project Settings aren't available in this editor"));
		return false;
	}

	void SetProjectParameters(UAudioModulationSettings& Settings, EPropertyChangeType::Type ChangeType, TArray<FSoftObjectPath> Parameters)
	{
		FProperty* ParametersProperty = FindPropertyChecked(UAudioModulationSettings::StaticClass(), GET_MEMBER_NAME_CHECKED(UAudioModulationSettings, Parameters));

		BeginEdit(Settings, ParametersProperty);
		Settings.Parameters = MoveTemp(Parameters);

		// UAudioModulationSettings registers parameters from the chain event only.
		FEditPropertyChain PropertyChain;
		PropertyChain.AddHead(ParametersProperty);
		PropertyChain.SetActivePropertyNode(ParametersProperty);
		PropertyChain.SetActiveMemberPropertyNode(ParametersProperty);
		FPropertyChangedEvent Event(ParametersProperty, ChangeType);
		FPropertyChangedChainEvent ChainEvent(PropertyChain, Event);
		Settings.PostEditChangeChainProperty(ChainEvent);
	}

	void EditProjectParameters(const TCHAR* FunctionName, UAudioModulationSettings& Settings, EPropertyChangeType::Type ChangeType, TFunctionRef<void(TArray<FSoftObjectPath>&)> EditFunction)
	{
		const FScopedTransaction Transaction(LOCTEXT("EditProjectModulationParameters", "Edit Project Modulation Parameters"));
		const TArray<FSoftObjectPath> PreviousParameters = Settings.Parameters;
		TArray<FSoftObjectPath> NewParameters = Settings.Parameters;
		EditFunction(NewParameters);
		SetProjectParameters(Settings, ChangeType, MoveTemp(NewParameters));

		if (!SaveDefaultConfig(FunctionName, Settings, Settings.GetDefaultConfigFilename()))
		{
			SetProjectParameters(Settings, EPropertyChangeType::ValueSet, PreviousParameters);
		}
	}
} // namespace AudioModulation::Editor::SubsystemPrivate

float UAudioModulationEditorSubsystem::ConvertUnitToNormalized(USoundModulationParameter* Parameter, float UnitValue)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Parameter = ValidateAsset(TEXT("ConvertUnitToNormalized"), TEXT("Parameter"), Parameter, EAssetAccess::Read);
	if (!Parameter)
	{
		return 0.0f;
	}
	return Parameter->ConvertUnitToNormalized(UnitValue);
}

float UAudioModulationEditorSubsystem::ConvertNormalizedToUnit(USoundModulationParameter* Parameter, float NormalizedValue)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Parameter = ValidateAsset(TEXT("ConvertNormalizedToUnit"), TEXT("Parameter"), Parameter, EAssetAccess::Read);
	if (!Parameter)
	{
		return 0.0f;
	}
	return Parameter->ConvertNormalizedToUnit(NormalizedValue);
}

void UAudioModulationEditorSubsystem::SetParameterDefaultUnitValue(USoundModulationParameter* Parameter, float UnitValue)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Parameter = ValidateAsset(TEXT("SetParameterDefaultUnitValue"), TEXT("Parameter"), Parameter, EAssetAccess::Write);
	if (!Parameter
		|| !ValidateFinite(TEXT("SetParameterDefaultUnitValue"), TEXT("UnitValue"), UnitValue))
	{
		return;
	}

	FProperty* SettingsProperty = FindPropertyChecked(USoundModulationParameter::StaticClass(), GET_MEMBER_NAME_CHECKED(USoundModulationParameter, Settings));
	FProperty* UnitValueProperty = FindPropertyChecked(FSoundModulationParameterSettings::StaticStruct(), GET_MEMBER_NAME_CHECKED(FSoundModulationParameterSettings, ValueUnit));

	const FScopedTransaction Transaction(LOCTEXT("SetParameterDefaultUnitValue", "Set Modulation Parameter Default Value"));
	BeginEdit(*Parameter, SettingsProperty);
	Parameter->Settings.ValueUnit = UnitValue;
	Parameter->RefreshNormalizedValue();
	Parameter->RefreshUnitValue();
	EndEdit(*Parameter, SettingsProperty, UnitValueProperty);
}

void UAudioModulationEditorSubsystem::SetMixStageUnitValue(USoundControlBusMix* Mix, int32 StageIndex, float UnitValue)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("SetMixStageUnitValue"), TEXT("Mix"), Mix, EAssetAccess::Write);
	if (!Mix
		|| !ValidateFinite(TEXT("SetMixStageUnitValue"), TEXT("UnitValue"), UnitValue))
	{
		return;
	}

	if (!Mix->MixStages.IsValidIndex(StageIndex))
	{
		RaiseError(TEXT("SetMixStageUnitValue"), FString::Printf(TEXT("stage index %d is out of range for '%s' (%d stages)"), StageIndex, *ToDisplayPath(Mix), Mix->MixStages.Num()));
		return;
	}

	FSoundControlBusMixStage& Stage = Mix->MixStages[StageIndex];
	if (!Stage.Bus)
	{
		RaiseError(TEXT("SetMixStageUnitValue"), FString::Printf(TEXT("stage %d of '%s' has no bus"), StageIndex, *ToDisplayPath(Mix)));
		return;
	}

	const USoundModulationParameter* Parameter = Stage.Bus->Parameter;
	if (!Parameter)
	{
		RaiseError(TEXT("SetMixStageUnitValue"), FString::Printf(TEXT("bus '%s' on stage %d of '%s' has no parameter"), *ToDisplayPath(Stage.Bus), StageIndex, *ToDisplayPath(Mix)));
		return;
	}

	FProperty* MixStagesProperty = FindPropertyChecked(USoundControlBusMix::StaticClass(), GET_MEMBER_NAME_CHECKED(USoundControlBusMix, MixStages));
	FProperty* TargetValueProperty = FindPropertyChecked(FSoundModulationMixValue::StaticStruct(), GET_MEMBER_NAME_CHECKED(FSoundModulationMixValue, TargetValue));

	const FScopedTransaction Transaction(LOCTEXT("SetMixStageUnitValue", "Set Control Bus Mix Stage Value"));
	BeginEdit(*Mix, MixStagesProperty);
	Stage.Value.TargetValue = Parameter->RequiresUnitConversion() ? Parameter->ConvertUnitToNormalized(UnitValue) : UnitValue;
	Stage.Value.TargetUnitValue = UnitValue;
	EndEdit(*Mix, MixStagesProperty, TargetValueProperty);
}

void UAudioModulationEditorSubsystem::ActivateMix(USoundControlBusMix* Mix)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("ActivateMix"), TEXT("Mix"), Mix, EAssetAccess::Read);
	if (Mix && ValidateModulationDevice(TEXT("ActivateMix"), *Mix))
	{
		CallMixButton(TEXT("ActivateMix"), *Mix, TEXT("ActivateMix"));
	}
}

void UAudioModulationEditorSubsystem::DeactivateMix(USoundControlBusMix* Mix)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("DeactivateMix"), TEXT("Mix"), Mix, EAssetAccess::Read);
	if (Mix)
	{
		CallMixButton(TEXT("DeactivateMix"), *Mix, TEXT("DeactivateMix"));
	}
}

void UAudioModulationEditorSubsystem::SetMixDebugSoloed(USoundControlBusMix* Mix, bool bSoloed)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("SetMixDebugSoloed"), TEXT("Mix"), Mix, EAssetAccess::Read);
	if (!Mix || !ValidateDebugSoloMute(TEXT("SetMixDebugSoloed"), *Mix, bSoloed))
	{
		return;
	}
#if ENABLE_AUDIO_DEBUG
	Mix->SetDebugSoloed(bSoloed);
#endif
}

void UAudioModulationEditorSubsystem::SetMixDebugMuted(USoundControlBusMix* Mix, bool bMuted)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("SetMixDebugMuted"), TEXT("Mix"), Mix, EAssetAccess::Read);
	if (!Mix || !ValidateDebugSoloMute(TEXT("SetMixDebugMuted"), *Mix, bMuted))
	{
		return;
	}
#if ENABLE_AUDIO_DEBUG
	Mix->SetDebugMuted(bMuted);
#endif
}

bool UAudioModulationEditorSubsystem::IsMixDebugSoloed(USoundControlBusMix* Mix)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("IsMixDebugSoloed"), TEXT("Mix"), Mix, EAssetAccess::Read);
	if (!Mix)
	{
		return false;
	}
#if ENABLE_AUDIO_DEBUG
	return Mix->IsDebugSoloed();
#else
	RaiseError(TEXT("IsMixDebugSoloed"), TEXT("mix solo and mute are not available in this build"));
	return false;
#endif
}

bool UAudioModulationEditorSubsystem::IsMixDebugMuted(USoundControlBusMix* Mix)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("IsMixDebugMuted"), TEXT("Mix"), Mix, EAssetAccess::Read);
	if (!Mix)
	{
		return false;
	}
#if ENABLE_AUDIO_DEBUG
	return Mix->IsDebugMuted();
#else
	RaiseError(TEXT("IsMixDebugMuted"), TEXT("mix solo and mute are not available in this build"));
	return false;
#endif
}

bool UAudioModulationEditorSubsystem::IsMixDebugExplicitlyMuted(USoundControlBusMix* Mix)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("IsMixDebugExplicitlyMuted"), TEXT("Mix"), Mix, EAssetAccess::Read);
	if (!Mix)
	{
		return false;
	}
#if ENABLE_AUDIO_DEBUG
	return Mix->IsDebugExplicitlyMuted();
#else
	RaiseError(TEXT("IsMixDebugExplicitlyMuted"), TEXT("mix solo and mute are not available in this build"));
	return false;
#endif
}

void UAudioModulationEditorSubsystem::SaveMixToProfile(USoundControlBusMix* Mix, int32 ProfileIndex)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("SaveMixToProfile"), TEXT("Mix"), Mix, EAssetAccess::Read);
	if (!Mix || !ValidateProfileIndex(TEXT("SaveMixToProfile"), ProfileIndex))
	{
		return;
	}

	if (!Mix->MixStages.ContainsByPredicate([](const FSoundControlBusMixStage& Stage) { return Stage.Bus != nullptr; }))
	{
		RaiseError(TEXT("SaveMixToProfile"), FString::Printf(TEXT("'%s' has no stages with a bus to save"), *ToDisplayPath(Mix)));
		return;
	}

	{
		TGuardValue<uint32> ProfileIndexGuard(Mix->ProfileIndex, static_cast<uint32>(ProfileIndex));
		if (!CallMixButton(TEXT("SaveMixToProfile"), *Mix, TEXT("SaveMixToProfile")))
		{
			return;
		}
	}

	const FString ConfigPath = GetMixProfileConfigPath(*Mix, ProfileIndex);
	if (!FPaths::FileExists(ConfigPath))
	{
		RaiseError(TEXT("SaveMixToProfile"), FString::Printf(TEXT("failed to write profile %d of '%s' to '%s'"), ProfileIndex, *ToDisplayPath(Mix), *FPaths::ConvertRelativePathToFull(ConfigPath)));
	}
}

TArray<FSoundControlBusMixStage> UAudioModulationEditorSubsystem::LoadMixFromProfile(USoundControlBusMix* Mix, int32 ProfileIndex)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Mix = ValidateAsset(TEXT("LoadMixFromProfile"), TEXT("Mix"), Mix, EAssetAccess::Write);
	if (!Mix || !ValidateProfileIndex(TEXT("LoadMixFromProfile"), ProfileIndex))
	{
		return {};
	}

	const FString ConfigPath = GetMixProfileConfigPath(*Mix, ProfileIndex);
	if (!FPaths::FileExists(ConfigPath))
	{
		RaiseError(TEXT("LoadMixFromProfile"), FString::Printf(TEXT("profile %d of '%s' does not exist ('%s')"), ProfileIndex, *ToDisplayPath(Mix), *FPaths::ConvertRelativePathToFull(ConfigPath)));
		return {};
	}

	// The details panel button also activates the mix, so the profile's buses are checked before running it.
	FConfigFile Profile;
	Profile.Read(ConfigPath);
	TArray<FString> BusPaths;
	Profile.GetKeys(BusPaths);
	bool bHasBus = false;
	for (const FString& BusPath : BusPaths)
	{
		const USoundControlBus* Bus = Cast<USoundControlBus>(FSoftObjectPath(BusPath).TryLoad());
		if (!Bus)
		{
			continue;
		}
		if (!CanReadAsset(Bus))
		{
			RaiseError(TEXT("LoadMixFromProfile"), FString::Printf(TEXT("profile %d of '%s' uses bus '%s', which is not accessible"), ProfileIndex, *ToDisplayPath(Mix), *ToDisplayPath(Bus)));
			return {};
		}
		bHasBus = true;
	}
	if (!bHasBus)
	{
		RaiseError(TEXT("LoadMixFromProfile"), FString::Printf(TEXT("profile %d of '%s' has no stage whose bus loads"), ProfileIndex, *ToDisplayPath(Mix)));
		return {};
	}

	FProperty* MixStagesProperty = FindPropertyChecked(USoundControlBusMix::StaticClass(), GET_MEMBER_NAME_CHECKED(USoundControlBusMix, MixStages));

	const FScopedTransaction Transaction(LOCTEXT("LoadMixFromProfile", "Load Control Bus Mix From Profile"));
	BeginEdit(*Mix, MixStagesProperty);
	{
		TGuardValue<uint32> ProfileIndexGuard(Mix->ProfileIndex, static_cast<uint32>(ProfileIndex));
		CallMixButton(TEXT("LoadMixFromProfile"), *Mix, TEXT("LoadMixFromProfile"));
	}

	for (FSoundControlBusMixStage& Stage : Mix->MixStages)
	{
		if (Stage.Bus && Stage.Bus->Parameter)
		{
			Stage.Value.TargetUnitValue = Stage.Bus->Parameter->ConvertNormalizedToUnit(Stage.Value.TargetValue);
		}
	}
	EndEdit(*Mix, MixStagesProperty, MixStagesProperty);

	return Mix->MixStages;
}

void UAudioModulationEditorSubsystem::SetPatchInputCurveKeys(USoundModulationPatch* Patch, int32 InputIndex, const TArray<FVector2D>& Keys, bool bCubicInterpolation, bool bSelectCustomCurve)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	FSoundControlModulationInput* Input = FindPatchInput(TEXT("SetPatchInputCurveKeys"), Patch, InputIndex, EAssetAccess::Write);
	if (!Input || !Patch)
	{
		return;
	}

	if (Keys.IsEmpty())
	{
		RaiseError(TEXT("SetPatchInputCurveKeys"), TEXT("Keys must not be empty"));
		return;
	}

	TArray<FVector2D> SortedKeys = Keys;
	SortedKeys.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X; });
	for (int32 KeyIndex = 0; KeyIndex < SortedKeys.Num(); ++KeyIndex)
	{
		const FVector2D& Key = SortedKeys[KeyIndex];
		if (!FMath::IsFinite(static_cast<float>(Key.X)) || !FMath::IsFinite(static_cast<float>(Key.Y)))
		{
			RaiseError(TEXT("SetPatchInputCurveKeys"), FString::Printf(TEXT("key (%f, %f) must be finite"), Key.X, Key.Y));
			return;
		}

		if (Key.X < 0.0 || Key.X > 1.0)
		{
			RaiseError(TEXT("SetPatchInputCurveKeys"), FString::Printf(TEXT("key time %f is outside [0, 1]"), Key.X));
			return;
		}

		if (KeyIndex > 0 && FMath::IsNearlyEqual(Key.X, SortedKeys[KeyIndex - 1].X))
		{
			RaiseError(TEXT("SetPatchInputCurveKeys"), FString::Printf(TEXT("more than one key at time %f"), Key.X));
			return;
		}
	}

	FProperty* PatchSettingsProperty = FindPropertyChecked(USoundModulationPatch::StaticClass(), GET_MEMBER_NAME_CHECKED(USoundModulationPatch, PatchSettings));

	const FScopedTransaction Transaction(LOCTEXT("SetPatchInputCurveKeys", "Set Modulation Patch Input Curve"));
	BeginEdit(*Patch, PatchSettingsProperty);

	FWaveTableTransform& Transform = Input->Transform;
	if (bSelectCustomCurve)
	{
		Transform.Curve = EWaveTableCurve::Custom;
	}
	Transform.CurveCustom.Reset();
	for (const FVector2D& Key : SortedKeys)
	{
		const FKeyHandle KeyHandle = Transform.CurveCustom.AddKey(static_cast<float>(Key.X), static_cast<float>(Key.Y));
		if (bCubicInterpolation)
		{
			Transform.CurveCustom.SetKeyInterpMode(KeyHandle, RCIM_Cubic, false);
		}
	}
	Transform.CurveCustom.AutoSetTangents();

	EndEdit(*Patch, PatchSettingsProperty, PatchSettingsProperty);
}

TArray<FVector2D> UAudioModulationEditorSubsystem::GetPatchInputCurveKeys(USoundModulationPatch* Patch, int32 InputIndex)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	const FSoundControlModulationInput* Input = FindPatchInput(TEXT("GetPatchInputCurveKeys"), Patch, InputIndex, EAssetAccess::Read);
	if (!Input)
	{
		return {};
	}

	TArray<FVector2D> Keys;
	for (auto KeyIt = Input->Transform.CurveCustom.GetKeyIterator(); KeyIt; ++KeyIt)
	{
		Keys.Emplace(KeyIt->Time, KeyIt->Value);
	}
	return Keys;
}

TArray<USoundModulationParameter*> UAudioModulationEditorSubsystem::GetProjectModulationParameters()
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	TArray<USoundModulationParameter*> Parameters;
	for (const FSoftObjectPath& ParameterPath : GetDefault<UAudioModulationSettings>()->Parameters)
	{
		USoundModulationParameter* Parameter = Cast<USoundModulationParameter>(ParameterPath.TryLoad());
		if (Parameter && CanReadAsset(Parameter))
		{
			Parameters.Add(Parameter);
		}
	}
	return Parameters;
}

void UAudioModulationEditorSubsystem::AddProjectModulationParameter(USoundModulationParameter* Parameter)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Parameter = ValidateAsset(TEXT("AddProjectModulationParameter"), TEXT("Parameter"), Parameter, EAssetAccess::Read);
	if (!Parameter)
	{
		return;
	}

	if (!Parameter->IsAsset())
	{
		RaiseError(TEXT("AddProjectModulationParameter"), FString::Printf(TEXT("'%s' is not an asset"), *ToDisplayPath(Parameter)));
		return;
	}

	UAudioModulationSettings* Settings = GetMutableDefault<UAudioModulationSettings>();
	if (FindProjectParameterIndex(*Settings, *Parameter) != INDEX_NONE)
	{
		RaiseError(TEXT("AddProjectModulationParameter"), FString::Printf(TEXT("'%s' is already a project modulation parameter"), *ToDisplayPath(Parameter)));
		return;
	}

	if (const FSoftObjectPath* SameName = FindProjectParameterWithName(*Settings, Parameter->GetFName()))
	{
		RaiseError(TEXT("AddProjectModulationParameter"), FString::Printf(TEXT("'%s' has the same name as project modulation parameter '%s'"), *ToDisplayPath(Parameter), *ToDisplayPath(SameName->ToString())));
		return;
	}

	if (!CheckCanEditProjectSettings(TEXT("AddProjectModulationParameter")))
	{
		return;
	}

	EditProjectParameters(TEXT("AddProjectModulationParameter"), *Settings, EPropertyChangeType::ArrayAdd, [Parameter](TArray<FSoftObjectPath>& Parameters)
	{
		Parameters.Emplace(Parameter);
	});
}

void UAudioModulationEditorSubsystem::RemoveProjectModulationParameter(USoundModulationParameter* Parameter)
{
	using namespace AudioModulation::Editor::SubsystemPrivate;

	Parameter = ValidateAsset(TEXT("RemoveProjectModulationParameter"), TEXT("Parameter"), Parameter, EAssetAccess::Read);
	if (!Parameter)
	{
		return;
	}

	UAudioModulationSettings* Settings = GetMutableDefault<UAudioModulationSettings>();
	if (FindProjectParameterIndex(*Settings, *Parameter) == INDEX_NONE)
	{
		RaiseError(TEXT("RemoveProjectModulationParameter"), FString::Printf(TEXT("'%s' is not a project modulation parameter"), *ToDisplayPath(Parameter)));
		return;
	}

	if (!CheckCanEditProjectSettings(TEXT("RemoveProjectModulationParameter")))
	{
		return;
	}

	EditProjectParameters(TEXT("RemoveProjectModulationParameter"), *Settings, EPropertyChangeType::ArrayRemove, [Parameter](TArray<FSoftObjectPath>& Parameters)
	{
		Parameters.Remove(FSoftObjectPath(Parameter));
	});
}

#undef LOCTEXT_NAMESPACE // AudioModulationEditorSubsystem
