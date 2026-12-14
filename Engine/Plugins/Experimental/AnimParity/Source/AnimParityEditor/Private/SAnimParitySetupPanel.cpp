// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SAnimParitySetupPanel.h"

#include "AnimParityComponent.h"
#include "Animation/AnimInstance.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Components/SkeletalMeshComponent.h"
#include "CoreGlobals.h"
#include "Editor/EditorEngineDelegates.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/Docking/TabManager.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "IRewindDebugger.h"
#include "Misc/ConfigCacheIni.h"
#include "Module/AnimNextModule.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AnimParitySetupPanel"

namespace UE::AnimParity::Editor
{

namespace
{
	const TCHAR* const SettingsSection = TEXT("AnimParity.SetupPanel");
	const TCHAR* const StartOnPlayKey = TEXT("bStartOnPlay");
	const TCHAR* const RecordInRewindDebuggerKey = TEXT("bRecordInRewindDebugger");
	const TCHAR* const ShowCandidateInGameKey = TEXT("bShowCandidateInGame");
	const FName RewindDebuggerTabName("RewindDebugger2");
	constexpr float LabelWidth = 110.0f;
	constexpr float StatusIntervalSeconds = 0.1f;

	const FSlateBrush* GetPillBrush()
	{
		static const FSlateRoundedBoxBrush PillBrush(FLinearColor::White, 10.0f);
		return &PillBrush;
	}

	void LoadSide(const TCHAR* InPrefix, FAnimParitySideSettings& OutSide)
	{
		int32 Kind = static_cast<int32>(OutSide.Kind);
		GConfig->GetInt(SettingsSection, *FString::Printf(TEXT("%sKind"), InPrefix), Kind, GEditorPerProjectIni);
		OutSide.Kind = static_cast<ESystemKind>(FMath::Clamp(Kind, 0, static_cast<int32>(ESystemKind::UAFSystem)));

		FString Path;
		if (GConfig->GetString(SettingsSection, *FString::Printf(TEXT("%sAnimClass"), InPrefix), Path, GEditorPerProjectIni))
		{
			OutSide.AnimClass = TSoftClassPtr<UAnimInstance>(FSoftObjectPath(Path));
		}
		if (GConfig->GetString(SettingsSection, *FString::Printf(TEXT("%sUAFSystem"), InPrefix), Path, GEditorPerProjectIni))
		{
			OutSide.UAFSystem = TSoftObjectPtr<UUAFSystem>(FSoftObjectPath(Path));
		}

		// Loaded so the class picker can show it.
		OutSide.AnimClass.LoadSynchronous();
	}

	void SaveSide(const TCHAR* InPrefix, const FAnimParitySideSettings& InSide)
	{
		GConfig->SetInt(SettingsSection, *FString::Printf(TEXT("%sKind"), InPrefix), static_cast<int32>(InSide.Kind), GEditorPerProjectIni);
		GConfig->SetString(SettingsSection, *FString::Printf(TEXT("%sAnimClass"), InPrefix), *InSide.AnimClass.ToSoftObjectPath().ToString(), GEditorPerProjectIni);
		GConfig->SetString(SettingsSection, *FString::Printf(TEXT("%sUAFSystem"), InPrefix), *InSide.UAFSystem.ToSoftObjectPath().ToString(), GEditorPerProjectIni);
	}
}

SAnimParitySetupPanel::~SAnimParitySetupPanel()
{
	UE::Editor::PIE::OnPostStarted.RemoveAll(this);
	UE::Editor::PIE::OnEnd.RemoveAll(this);
	if (PendingAutoStartHandle.IsValid())
	{
		FTSTicker::RemoveTicker(PendingAutoStartHandle);
	}
}

void SAnimParitySetupPanel::Construct(const FArguments& InArgs, const TSharedRef<FAnimParityScrubState>& InScrubState)
{
	ScrubState = InScrubState;
	Candidate.Kind = ESystemKind::AnimBlueprint;
	LoadSettings();
	RefreshTargets();

	UE::Editor::PIE::OnPostStarted.AddSP(this, &SAnimParitySetupPanel::OnPlayStarted);
	UE::Editor::PIE::OnEnd.AddSP(this, &SAnimParitySetupPanel::OnPlayEnded);
	RegisterActiveTimer(StatusIntervalSeconds, FWidgetActiveTimerDelegate::CreateSP(this, &SAnimParitySetupPanel::UpdateStatus));

	const FSimpleDelegate SaveOnChange = FSimpleDelegate::CreateSP(this, &SAnimParitySetupPanel::SaveSettings);
	ChildSlot
	[
		SNew(SScrollBox)
		+ SScrollBox::Slot()
		.Padding(6.0f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				MakePanelSection(LOCTEXT("TargetSection", "Target"), MakeTargetRow())
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 6.0f, 0.0f, 0.0f)
			[
				MakePanelSection(LOCTEXT("SystemsSection", "Systems"),
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(0.0f, 0.0f, 3.0f, 0.0f)
					[
						SNew(SAnimParitySystemCard, Baseline)
						.Title(LOCTEXT("BaselineTitle", "Baseline"))
						.Subtitle(LOCTEXT("BaselineSubtitle", "Drives the visible mesh"))
						.Accent(FStyleColors::AccentOrange)
						.Kinds({ ESystemKind::Detect, ESystemKind::AnimBlueprint, ESystemKind::UAFSystem })
						.OnChanged(SaveOnChange)
					]
					+ SHorizontalBox::Slot().FillWidth(1.0f).Padding(3.0f, 0.0f, 0.0f, 0.0f)
					[
						SNew(SAnimParitySystemCard, Candidate)
						.Title(LOCTEXT("CandidateTitle", "Candidate"))
						.Subtitle(LOCTEXT("CandidateSubtitle", "Runs on a hidden shadow mesh"))
						.Accent(FStyleColors::AccentBlue)
						.Kinds({ ESystemKind::AnimBlueprint, ESystemKind::UAFOwnerComponents, ESystemKind::UAFSystem })
						.OnChanged(SaveOnChange)
					])
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 6.0f, 0.0f, 0.0f)
			[
				MakePanelSection(LOCTEXT("OptionsSection", "Options"), MakeOptionsRows())
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 10.0f, 0.0f, 0.0f)
			[
				MakeActionBar()
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 10.0f, 0.0f, 0.0f)
			[
				MakePanelSection(LOCTEXT("ReadoutSection", "Live Divergence"),
					SNew(SAnimParityLiveReadout)
					.Comparison_Lambda([this]() -> const UAnimParityComponent* { return FindComparison(); }))
			]
		]
	];
}

TSharedRef<SWidget> SAnimParitySetupPanel::MakeTargetRow()
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SBox)
			.WidthOverride(LabelWidth)
			[
				SNew(STextBlock).Text(LOCTEXT("TargetLabel", "Target"))
			]
		]
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			SAssignNew(TargetCombo, SComboBox<TSharedPtr<FTargetOption>>)
			.OptionsSource(&TargetOptions)
			.OnComboBoxOpening_Lambda([this]() { RefreshTargets(); })
			.OnGenerateWidget_Lambda([](TSharedPtr<FTargetOption> InOption)
			{
				return SNew(STextBlock).Text(InOption->Label);
			})
			.OnSelectionChanged_Lambda([this](TSharedPtr<FTargetOption> InOption, ESelectInfo::Type InSelectInfo)
			{
				if (InOption)
				{
					SelectedTarget = InOption;
				}
			})
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return SelectedTarget ? SelectedTarget->Label : FText::GetEmpty(); })
			]
		];
}

TSharedRef<SWidget> SAnimParitySetupPanel::MakeOptionsRows()
{
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			MakeSettingCheckBox(LOCTEXT("StartOnPlay", "Start on the player pawn when Play begins"),
				LOCTEXT("StartOnPlayTip", "Starts one frame after Play begins, once the pawn has finished setting up its meshes."),
				&bStartOnPlay)
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			MakeSettingCheckBox(LOCTEXT("RecordRewind", "Record in the Rewind Debugger when starting"),
				LOCTEXT("RecordRewindTip", "Opens the Rewind Debugger and starts a recording, so the comparison can be scrubbed afterwards."),
				&bRecordInRewindDebugger)
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			MakeSettingCheckBox(LOCTEXT("ShowInGame", "Show the Candidate mesh in game"),
				LOCTEXT("ShowInGameTip", "Draws the Candidate's shadow mesh in the game view."),
				&bShowCandidateInGame)
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			MakeScrubStateCheckBox(LOCTEXT("Ghost", "Show the Candidate ghost while scrubbing"),
				LOCTEXT("GhostTip", "Shows the Candidate pose as a ghost over the Baseline while the Rewind Debugger is scrubbing."),
				&FAnimParityScrubState::bShowCandidateGhost)
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			MakeScrubStateCheckBox(LOCTEXT("Roots", "Draw the roots while scrubbing"),
				LOCTEXT("RootsTip", "Draws both root bones, and the path each took over the last second, while the Rewind Debugger is scrubbing."),
				&FAnimParityScrubState::bShowRoots)
		];
}

TSharedRef<SWidget> SAnimParitySetupPanel::MakeSettingCheckBox(const FText& InLabel, const FText& InToolTip, bool* InValue)
{
	return SNew(SCheckBox)
		.ToolTipText(InToolTip)
		.IsChecked_Lambda([InValue]() { return *InValue ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
		.OnCheckStateChanged_Lambda([this, InValue](ECheckBoxState InState)
		{
			*InValue = InState == ECheckBoxState::Checked;
			SaveSettings();
			if (UAnimParityComponent* const Component = FindComparison())
			{
				Component->SetShadowVisible(bShowCandidateInGame);
			}
		})
		[
			SNew(STextBlock).Text(InLabel)
		];
}

TSharedRef<SWidget> SAnimParitySetupPanel::MakeScrubStateCheckBox(const FText& InLabel, const FText& InToolTip, bool FAnimParityScrubState::* InFlag)
{
	return SNew(SCheckBox)
		.ToolTipText(InToolTip)
		.IsChecked_Lambda([this, InFlag]() { return (*ScrubState).*InFlag ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
		.OnCheckStateChanged_Lambda([this, InFlag](ECheckBoxState InState)
		{
			(*ScrubState).*InFlag = InState == ECheckBoxState::Checked;
			++ScrubState->Version;
		})
		[
			SNew(STextBlock).Text(InLabel)
		];
}

TSharedRef<SWidget> SAnimParitySetupPanel::MakeActionBar()
{
	auto MakeButtonContent = [](const FName InIconName, const FText& InLabel)
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SImage)
				.Image(FAppStyle::GetBrush(InIconName))
				.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
				.ColorAndOpacity(FSlateColor::UseForeground())
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock).Text(InLabel)
			];
	};

	static const FName PlayIconName("Icons.Play");
	static const FName StopIconName("PlayWorld.StopPlaySession");
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "PrimaryButton")
			.ContentPadding(FMargin(10.0f, 3.0f))
			.ToolTipText(LOCTEXT("StartTip", "Start comparing on the target."))
			.IsEnabled_Lambda([this]() { return ResolveTarget() != nullptr && FindComparison() == nullptr; })
			.OnClicked(this, &SAnimParitySetupPanel::OnStartClicked)
			[
				MakeButtonContent(PlayIconName, LOCTEXT("Start", "Start"))
			]
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.Padding(0.0f, 0.0f, 10.0f, 0.0f)
		[
			SNew(SButton)
			.ContentPadding(FMargin(10.0f, 3.0f))
			.ToolTipText(LOCTEXT("StopTip", "End the comparison on the target and restore its mesh."))
			.IsEnabled_Lambda([this]() { return FindComparison() != nullptr; })
			.OnClicked(this, &SAnimParitySetupPanel::OnStopClicked)
			[
				MakeButtonContent(StopIconName, LOCTEXT("Stop", "Stop"))
			]
		]
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			SNew(SBorder)
			.BorderImage(GetPillBrush())
			.BorderBackgroundColor_Lambda([this]() { return GetStatusFillColor(Status); })
			.Padding(FMargin(10.0f, 4.0f))
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return StatusText; })
				.ColorAndOpacity_Lambda([this]() { return GetStatusTextColor(Status); })
			]
		];
}

FSlateColor SAnimParitySetupPanel::GetStatusFillColor(EStatus InStatus)
{
	constexpr float FillOpacity = 0.2f;
	switch (InStatus)
	{
	case EStatus::Comparing:
		return FSlateColor(FStyleColors::AccentGreen.GetSpecifiedColor().CopyWithNewOpacity(FillOpacity));
	case EStatus::Problem:
		return FSlateColor(FStyleColors::Warning.GetSpecifiedColor().CopyWithNewOpacity(FillOpacity));
	default:
		return FStyleColors::Header;
	}
}

FSlateColor SAnimParitySetupPanel::GetStatusTextColor(EStatus InStatus)
{
	switch (InStatus)
	{
	case EStatus::Comparing:
		return FStyleColors::AccentGreen;
	case EStatus::Problem:
		return FStyleColors::Warning;
	default:
		return FStyleColors::Foreground;
	}
}

UWorld* SAnimParitySetupPanel::FindPlayWorld()
{
	for (const FWorldContext& WorldContext : GEngine->GetWorldContexts())
	{
		UWorld* const World = WorldContext.World();
		if (World && WorldContext.WorldType == EWorldType::PIE && World->GetNetMode() != NM_DedicatedServer)
		{
			return World;
		}
	}
	return nullptr;
}

void SAnimParitySetupPanel::RefreshTargets()
{
	const TWeakObjectPtr<AActor> PreviousActor = SelectedTarget ? SelectedTarget->Actor : nullptr;
	const bool bPreviousWasPlayer = SelectedTarget == nullptr || SelectedTarget->bPlayerPawn;

	TargetOptions.Reset();
	TSharedRef<FTargetOption> PlayerOption = MakeShared<FTargetOption>();
	PlayerOption->Label = LOCTEXT("PlayerPawn", "Player pawn");
	PlayerOption->bPlayerPawn = true;
	TargetOptions.Add(PlayerOption);
	SelectedTarget = PlayerOption;

	if (UWorld* const World = FindPlayWorld())
	{
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* const Actor = *It;
			if (Actor->HasAnyFlags(RF_Transient) || Actor->FindComponentByClass<USkeletalMeshComponent>() == nullptr)
			{
				continue;
			}

			TSharedRef<FTargetOption> Option = MakeShared<FTargetOption>();
			Option->Actor = Actor;
			Option->Label = FText::FromString(Actor->GetActorNameOrLabel());
			TargetOptions.Add(Option);
			if (!bPreviousWasPlayer && Actor == PreviousActor.Get())
			{
				SelectedTarget = Option;
			}
		}
	}

	if (TargetCombo)
	{
		TargetCombo->RefreshOptions();
	}
}

AActor* SAnimParitySetupPanel::ResolveTarget() const
{
	if (SelectedTarget && !SelectedTarget->bPlayerPawn)
	{
		return SelectedTarget->Actor.Get();
	}

	if (UWorld* const World = FindPlayWorld())
	{
		if (const APlayerController* const PlayerController = World->GetFirstPlayerController())
		{
			return PlayerController->GetPawn();
		}
	}
	return nullptr;
}

UAnimParityComponent* SAnimParitySetupPanel::FindComparison() const
{
	const AActor* const Target = ResolveTarget();
	return Target ? UE::AnimParity::FindComparison(*Target) : nullptr;
}

bool SAnimParitySetupPanel::ResolveSide(const FAnimParitySideSettings& InSide, const FText& InSideName, FSystemChoice& OutChoice, FText& OutError)
{
	OutChoice.Kind = InSide.Kind;
	if (InSide.Kind == ESystemKind::AnimBlueprint)
	{
		OutChoice.AnimClass = InSide.AnimClass.LoadSynchronous();
		if (OutChoice.AnimClass == nullptr)
		{
			OutError = FText::Format(LOCTEXT("NeedsAnimClass", "{0} needs an Animation Blueprint."), InSideName);
			return false;
		}
	}
	else if (InSide.Kind == ESystemKind::UAFSystem)
	{
		OutChoice.UAFSystem = InSide.UAFSystem.LoadSynchronous();
		if (OutChoice.UAFSystem == nullptr)
		{
			OutError = FText::Format(LOCTEXT("NeedsSystem", "{0} needs a UAF System."), InSideName);
			return false;
		}
	}
	return true;
}

FReply SAnimParitySetupPanel::OnStartClicked()
{
	if (AActor* const Target = ResolveTarget())
	{
		StartOn(*Target);
	}
	return FReply::Handled();
}

FReply SAnimParitySetupPanel::OnStopClicked()
{
	if (AActor* const Target = ResolveTarget())
	{
		StopComparison(*Target);
		Status = EStatus::Ready;
		StatusText = FText::Format(LOCTEXT("Stopped", "Stopped the comparison on {0}."), FText::FromString(Target->GetActorNameOrLabel()));
		bHoldStatusMessage = true;
	}
	return FReply::Handled();
}

void SAnimParitySetupPanel::StartOn(AActor& InTarget)
{
	const FText TargetName = FText::FromString(InTarget.GetActorNameOrLabel());

	FComparisonRequest Request;
	FText Error;
	if (!ResolveSide(Candidate, LOCTEXT("CandidateName", "The Candidate"), Request.Candidate, Error)
		|| !ResolveSide(Baseline, LOCTEXT("BaselineName", "The Baseline"), Request.Baseline, Error))
	{
		SetProblem(Error);
		return;
	}

	if (bRecordInRewindDebugger)
	{
		FGlobalTabmanager::Get()->TryInvokeTab(FTabId(RewindDebuggerTabName));
		IRewindDebugger* const RewindDebugger = IRewindDebugger::Instance();
		if (RewindDebugger && !RewindDebugger->IsRecording() && RewindDebugger->CanStartRecording())
		{
			RewindDebugger->StartRecording();
		}
	}

	UAnimParityComponent* const Component = StartComparison(InTarget, Request);
	if (Component == nullptr)
	{
		SetProblem(FText::Format(LOCTEXT("AlreadyCompared", "{0} already has an AnimParity component."), TargetName));
		return;
	}

	Component->SetShadowVisible(bShowCandidateInGame);
	if (!Component->IsComparing() && !Component->IsStartPending())
	{
		SetProblem(FText::Format(LOCTEXT("StartFailed", "{0} did not start. LogAnimParity in the Output Log says why."), TargetName));
	}
}

void SAnimParitySetupPanel::SetProblem(const FText& InMessage)
{
	Status = EStatus::Problem;
	StatusText = InMessage;
	bHoldStatusMessage = true;
}

void SAnimParitySetupPanel::OnPlayStarted(bool bIsSimulating)
{
	RefreshTargets();
	if (!bStartOnPlay || bIsSimulating)
	{
		return;
	}

	AutoStartAfterFrame = GFrameCounter;
	if (!PendingAutoStartHandle.IsValid())
	{
		PendingAutoStartHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(this, &SAnimParitySetupPanel::TickPendingAutoStart));
	}
}

void SAnimParitySetupPanel::OnPlayEnded(bool bIsSimulating)
{
	if (PendingAutoStartHandle.IsValid())
	{
		FTSTicker::RemoveTicker(PendingAutoStartHandle);
		PendingAutoStartHandle.Reset();
	}
	bHoldStatusMessage = false;
	RefreshTargets();
}

bool SAnimParitySetupPanel::TickPendingAutoStart(float InDeltaTime)
{
	if (GFrameCounter <= AutoStartAfterFrame)
	{
		return true;
	}

	PendingAutoStartHandle.Reset();
	if (UWorld* const World = FindPlayWorld())
	{
		if (const APlayerController* const PlayerController = World->GetFirstPlayerController())
		{
			if (APawn* const Pawn = PlayerController->GetPawn())
			{
				StartOn(*Pawn);
			}
		}
	}
	return false;
}

EActiveTimerReturnType SAnimParitySetupPanel::UpdateStatus(double InCurrentTime, float InDeltaTime)
{
	const UAnimParityComponent* const Component = FindComparison();
	if (Component && Component->IsComparing())
	{
		Status = EStatus::Comparing;
		StatusText = FText::Format(LOCTEXT("Comparing", "Comparing on {0}"), FText::FromString(Component->GetOwner()->GetActorNameOrLabel()));
		bHoldStatusMessage = false;
	}
	else if (!bHoldStatusMessage)
	{
		const bool bPlaying = FindPlayWorld() != nullptr;
		Status = bPlaying ? EStatus::Ready : EStatus::WaitingForPlay;
		StatusText = bPlaying ? LOCTEXT("Ready", "Ready. Pick the systems and press Start.") : LOCTEXT("WaitingForPlay", "Press Play to compare.");
	}
	return EActiveTimerReturnType::Continue;
}

void SAnimParitySetupPanel::LoadSettings()
{
	LoadSide(TEXT("Baseline"), Baseline);
	LoadSide(TEXT("Candidate"), Candidate);
	if (Candidate.Kind == ESystemKind::Detect)
	{
		Candidate.Kind = ESystemKind::AnimBlueprint;
	}

	GConfig->GetBool(SettingsSection, StartOnPlayKey, bStartOnPlay, GEditorPerProjectIni);
	GConfig->GetBool(SettingsSection, RecordInRewindDebuggerKey, bRecordInRewindDebugger, GEditorPerProjectIni);
	GConfig->GetBool(SettingsSection, ShowCandidateInGameKey, bShowCandidateInGame, GEditorPerProjectIni);
}

void SAnimParitySetupPanel::SaveSettings() const
{
	SaveSide(TEXT("Baseline"), Baseline);
	SaveSide(TEXT("Candidate"), Candidate);
	GConfig->SetBool(SettingsSection, StartOnPlayKey, bStartOnPlay, GEditorPerProjectIni);
	GConfig->SetBool(SettingsSection, RecordInRewindDebuggerKey, bRecordInRewindDebugger, GEditorPerProjectIni);
	GConfig->SetBool(SettingsSection, ShowCandidateInGameKey, bShowCandidateInGame, GEditorPerProjectIni);
}

} // namespace UE::AnimParity::Editor

#undef LOCTEXT_NAMESPACE
