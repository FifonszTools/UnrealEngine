// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ViewModels/Stack/NiagaraStackSystemPropertiesItem.h"

#include "NiagaraTrace.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "NiagaraEmitter.h"
#include "NiagaraSettings.h"
#include "ViewModels/Stack/NiagaraStackObject.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemDetailsCustomization.h"
#include "NiagaraSystemPlaybackTypeResolver.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "ScopedTransaction.h"
#include "ViewModels/NiagaraEmitterHandleViewModel.h"
#include "ViewModels/Stack/NiagaraStackViewModel.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraStackSystemPropertiesItem)

#define LOCTEXT_NAMESPACE "UNiagaraStackSystemItemGroup"

void UNiagaraStackSystemPropertiesItem::Initialize(FRequiredEntryData InRequiredEntryData)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL(UNiagaraStackSystemPropertiesItem::Initialize, NiagaraChannel);

	Super::Initialize(InRequiredEntryData, TEXT("SystemProperties"));
	System = &GetSystemViewModel()->GetSystem();
}

FText UNiagaraStackSystemPropertiesItem::GetDisplayName() const
{
	return LOCTEXT("SystemPropertiesName", "System Properties");
}

FText UNiagaraStackSystemPropertiesItem::GetTooltipText() const
{
	return LOCTEXT("SystemPropertiesTooltip", "Properties of the System. These cannot change at runtime.");
}

void UNiagaraStackSystemPropertiesItem::RefreshChildrenInternal(const TArray<UNiagaraStackEntry*>& CurrentChildren, TArray<UNiagaraStackEntry*>& NewChildren, TArray<FStackIssue>& NewIssues)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL(UNiagaraStackSystemPropertiesItem::RefreshChildrenInternal, NiagaraChannel);

	if (SystemObject == nullptr)
	{
		SystemObject = NewObject<UNiagaraStackObject>(this);
		FRequiredEntryData RequiredEntryData(GetSystemViewModel(), GetEmitterViewModel(), FExecutionCategoryNames::System, NAME_None, GetStackEditorData());
		bool bIsTopLevelObject = true;
		bool bHideTopLevelCategories = false;
		SystemObject->Initialize(RequiredEntryData, System.Get(), bIsTopLevelObject, bHideTopLevelCategories, GetStackEditorDataKey());
		SystemObject->RegisterInstancedCustomPropertyLayout(UNiagaraSystem::StaticClass(), FOnGetDetailCustomizationInstance::CreateStatic(&FNiagaraSystemDetails::MakeInstance));
	}
	NewChildren.Add(SystemObject);
	bCanResetToBase.Reset();

	//Check if we're trying to override scalability settings without an EffectType. Ideally we can allow this but it's somewhat awkward so for now we just post a warning and ignore this.
	UNiagaraSystem* SystemPtr = System.Get();
	TWeakPtr<FNiagaraSystemViewModel> WeakSysViewModel = GetSystemViewModel();
	if (SystemPtr && SystemPtr->GetOverrideScalabilitySettings() && SystemPtr->GetEffectType() == nullptr)
	{
		FText FixDescription = LOCTEXT("FixOverridesWithNoEffectType", "Disable Overrides");
		FStackIssueFix FixIssue(
			FixDescription,
			FStackIssueFixDelegate::CreateLambda([=]()
				{
					if (auto Pinned = WeakSysViewModel.Pin())
					{
						FScopedTransaction ScopedTransaction(FixDescription);
						Pinned->GetSystem().Modify();
						Pinned->GetSystem().SetOverrideScalabilitySettings(false);
						Pinned->RefreshAll();
					}
				}));

		FStackIssue OverridesWithNoEffectTypeWarning(
			EStackIssueSeverity::Warning,
			LOCTEXT("FixOverridesWithNoEffectTypeSummaryText", "Scalability overrides with no Effect Type."),
			LOCTEXT("FixOverridesWithNoEffectTypeErrorText", "Scalability settings cannot be overridden if the System has no Effect Type."),
			GetStackEditorDataKey(),
			false,
			FixIssue);

		NewIssues.Add(OverridesWithNoEffectTypeWarning);
	}

	if (SystemPtr)
	{
		const ENiagaraSystemPlaybackTypeMode PlaybackTypeMode = SystemPtr->GetPlaybackTypeMode();
		const FNiagaraPlaybackTypeResult PlaybackTypeResult = FNiagaraSystemPlaybackTypeResolver::Resolve(*SystemPtr);
		const ENiagaraSystemPlaybackType ExplicitPlaybackType = PlaybackTypeMode == ENiagaraSystemPlaybackTypeMode::OneShot ? ENiagaraSystemPlaybackType::OneShot : ENiagaraSystemPlaybackType::Continuous;
		const bool bCouldNotDetect = PlaybackTypeMode == ENiagaraSystemPlaybackTypeMode::Auto && PlaybackTypeResult.PlaybackType == ENiagaraSystemPlaybackType::Undefined;
		const bool bDetectedMismatch = PlaybackTypeMode != ENiagaraSystemPlaybackTypeMode::Auto && PlaybackTypeResult.PlaybackType != ENiagaraSystemPlaybackType::Undefined && PlaybackTypeResult.PlaybackType != ExplicitPlaybackType;
		if (bCouldNotDetect || bDetectedMismatch)
		{
			auto MakeSetModeFix = [WeakSysViewModel](ENiagaraSystemPlaybackTypeMode NewMode, FText FixDescription)
			{
				return FStackIssueFix(
					FixDescription,
					FStackIssueFixDelegate::CreateLambda([WeakSysViewModel, NewMode, FixDescription]()
						{
							if (TSharedPtr<FNiagaraSystemViewModel> Pinned = WeakSysViewModel.Pin())
							{
								FScopedTransaction ScopedTransaction(FixDescription);
								Pinned->GetSystem().Modify();
								Pinned->GetSystem().SetPlaybackTypeMode(NewMode);
								Pinned->RefreshAll();
							}
						}));
			};

			const int32 MaxReasons = 8;
			TArray<FString> ReasonLines;
			for (const FNiagaraPlaybackTypeReason& Reason : PlaybackTypeResult.Reasons)
			{
				if (ReasonLines.Num() == MaxReasons)
				{
					ReasonLines.Add(TEXT("..."));
					break;
				}
				ReasonLines.Add(Reason.EmitterName.IsNone() ? Reason.Text : FString::Printf(TEXT("%s: %s"), *Reason.EmitterName.ToString(), *Reason.Text));
			}
			const FText ReasonsText = FText::FromString(FString::Join(ReasonLines, TEXT("\n")));

			if (bCouldNotDetect)
			{
				TArray<FStackIssueFix> Fixes;
				Fixes.Add(MakeSetModeFix(ENiagaraSystemPlaybackTypeMode::OneShot, LOCTEXT("FixPlaybackTypeSetOneShot", "Set Playback Type to One Shot")));
				Fixes.Add(MakeSetModeFix(ENiagaraSystemPlaybackTypeMode::Continuous, LOCTEXT("FixPlaybackTypeSetContinuous", "Set Playback Type to Continuous")));
				NewIssues.Emplace(
					EStackIssueSeverity::Warning,
					LOCTEXT("PlaybackTypeUndefinedSummary", "Playback type could not be detected."),
					FText::Format(LOCTEXT("PlaybackTypeUndefinedText", "It could not be worked out whether this system ends by itself (One Shot) or runs until it is stopped (Continuous). Set the playback type explicitly.\n{0}"), ReasonsText),
					GetStackEditorDataKey(),
					true,
					Fixes);
			}
			else
			{
				const UEnum* PlaybackTypeEnum = StaticEnum<ENiagaraSystemPlaybackType>();
				NewIssues.Emplace(
					EStackIssueSeverity::Info,
					LOCTEXT("PlaybackTypeMismatchSummary", "Playback type does not match what was detected."),
					FText::Format(LOCTEXT("PlaybackTypeMismatchText", "The playback type is set to {0} but the system looks like it is {1}. This can be ignored if the setting is intended.\n{2}"), PlaybackTypeEnum->GetDisplayNameTextByValue(int64(ExplicitPlaybackType)), PlaybackTypeEnum->GetDisplayNameTextByValue(int64(PlaybackTypeResult.PlaybackType)), ReasonsText),
					GetStackEditorDataKey(),
					true,
					MakeSetModeFix(ENiagaraSystemPlaybackTypeMode::Auto, LOCTEXT("FixPlaybackTypeSetAuto", "Set Playback Type to Auto")));
			}
		}

		const bool bWantsLateStart = SystemPtr->GetPlaybackType() == ENiagaraSystemPlaybackType::OneShot && SystemPtr->GetLateStartMode() != ENiagaraSystemLateStartMode::Never;
		if (bWantsLateStart && !SystemPtr->GetPlaybackDuration().IsSet())
		{
			const FText CausesText = PlaybackTypeResult.DurationIssues.Num() > 0
				? FText::FromString(FString::Join(PlaybackTypeResult.DurationIssues, TEXT("\n")))
				: LOCTEXT("LateStartDurationNotOneShot", "The system was not detected as One Shot, so its duration is not worked out.");
			const FText FixDescription = LOCTEXT("FixLateStartSetNever", "Set Late Start Mode to Never");
			// Late start is on by default, so this is a note on every one shot without a duration and not a mistake someone made.
			NewIssues.Emplace(
				EStackIssueSeverity::Info,
				LOCTEXT("LateStartDurationUnknownSummary", "This system cannot start late."),
				FText::Format(LOCTEXT("LateStartDurationUnknownText", "How long this system runs could not be worked out, so a viewer who missed its start does not see it. To let it start late, change what prevents the duration being worked out:\n{0}"), CausesText),
				GetStackEditorDataKey(),
				true,
				FStackIssueFix(
					FixDescription,
					FStackIssueFixDelegate::CreateLambda(
						[WeakSysViewModel, FixDescription]()
						{
							if (TSharedPtr<FNiagaraSystemViewModel> Pinned = WeakSysViewModel.Pin())
							{
								FScopedTransaction ScopedTransaction(FixDescription);
								Pinned->GetSystem().Modify();
								Pinned->GetSystem().SetLateStartMode(ENiagaraSystemLateStartMode::Never);
								Pinned->RefreshAll();
							}
						}
					)
				)
			);
		}
	}
	//Check emitters don't have a max delta time that exceeds the warmup delta time.
	if (System->NeedsWarmup())
	{
		float WarmupDelta = System->GetWarmupTickDelta();
		const UNiagaraSettings* NiagaraSettings = GetDefault<UNiagaraSettings>();
		for (FNiagaraEmitterHandle& EmitterHandle : System->GetEmitterHandles())
		{
			if (NiagaraSettings->bLimitDeltaTime && NiagaraSettings->MaxDeltaTimePerTick < WarmupDelta)
			{
				TArray<FStackIssueFix> Fixes;

				float MaxEmitterDt = NiagaraSettings->MaxDeltaTimePerTick;
				//This emitter does not allow ticks with a delta time so large.
				FText FixDescriptionReduceWarmupDt = LOCTEXT("FixWarmupDeltaTime", "Reduce System Warmup Delta Time");
				Fixes.Emplace(
					FixDescriptionReduceWarmupDt,
					FStackIssueFixDelegate::CreateLambda([=]()
						{
							if (auto Pinned = WeakSysViewModel.Pin())
							{
								FScopedTransaction ScopedTransaction(FixDescriptionReduceWarmupDt);
								Pinned->GetSystem().Modify();
								Pinned->GetSystem().SetWarmupTickDelta(MaxEmitterDt);
								Pinned->RefreshAll();
							}
						}));

				FStackIssue WarmupDeltaTimeExceedsEmitterDeltaTimeWarning(
					EStackIssueSeverity::Warning,
					LOCTEXT("WarmupDeltaTimeExceedsEmitterDeltaTimeWarningSummary", "System Warmup Delta Time Exceeds Emitter Max Delta Time."),
					FText::Format(LOCTEXT("WarmupDeltaTimeExceedsEmitterDeltaTimeWarningText", "Emitter {0} has a Max Tick Delta Time smaller than the System's Warmup Delta Time. This could cause unintended results during warmup for this emitter.\nThe max tick delta time can be changed in the Niagara setting."), FText::FromString(EmitterHandle.GetUniqueInstanceName())),
					GetStackEditorDataKey(),
					false,
					Fixes);

				NewIssues.Add(WarmupDeltaTimeExceedsEmitterDeltaTimeWarning);
			}
		}
	}

	Super::RefreshChildrenInternal(CurrentChildren, NewChildren, NewIssues);
}

void UNiagaraStackSystemPropertiesItem::SystemPropertiesChanged()
{
	bCanResetToBase.Reset();

	GetSystemViewModel()->GetSystemStackViewModel()->RequestValidationUpdate();
	for (TSharedRef<FNiagaraEmitterHandleViewModel> EmitterHandleViewModel : GetSystemViewModel()->GetEmitterHandleViewModels())
	{
		EmitterHandleViewModel->GetEmitterStackViewModel()->RequestValidationUpdate();
	}
}

#undef LOCTEXT_NAMESPACE

