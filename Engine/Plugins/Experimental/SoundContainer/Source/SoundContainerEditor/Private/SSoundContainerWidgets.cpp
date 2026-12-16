// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SSoundContainerWidgets.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Ticker.h"
#include "ContentBrowserModule.h"
#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IContentBrowserSingleton.h"
#include "Layout/Margin.h"
#include "Layout/Visibility.h"
#include "Layout/WidgetPath.h"
#include "Modules/ModuleManager.h"
#include "Settings/AudioToolkitFillPainterSettings.h"
#include "Settings/AudioToolkitKnobWidgetSettings.h"
#include "Settings/AudioToolkitValueControlSettings.h"
#include "Sound/SoundWave.h"
#include "SoundWaveLaneDataCache.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateColor.h"
#include "Styling/SlateStyleRegistry.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"
#include "SoundContainer.h"
#include "SoundContainerEditorHooks.h"
#include "SoundContainerEditSource.h"
#include "Textures/SlateIcon.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/SAudioToolkitKnobWidget.h"
#include "Widgets/SAudioToolkitRangeKnobWidget.h"
#include "Widgets/SAudioToolkitValueTextWidget.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"

#define LOCTEXT_NAMESPACE "SoundContainerWidgets"


namespace UE::SoundContainer::Editor
{
	namespace SoundContainerWidgetsPrivate
	{
		const ISlateStyle* GetSoundContainerStyle()
		{
			const ISlateStyle* Style = FSlateStyleRegistry::FindSlateStyle("SoundContainerStyle");
			ensureMsgf(Style, TEXT("Missing slate style 'SoundContainerStyle'"));
			return Style;
		}

		const FSlateBrush* GetBrush(FName Name)
		{
			const ISlateStyle* Style = GetSoundContainerStyle();
			return Style ? Style->GetBrush(Name) : FAppStyle::GetNoBrush();
		}

		FSlateColor GetColor(FName Name)
		{
			const ISlateStyle* Style = GetSoundContainerStyle();
			return Style ? Style->GetSlateColor(Name) : FSlateColor::UseForeground();
		}


		// Syncs the Content Browser to Asset as the editor's own Browse To does, picking the one last used. The drawer can be
		// that one only over an active window with a status bar, which a window of its own, as the lane window is, has not.
		// From such a window, the window below it, which holds the panel, is activated first, and the sync waits for Slate to
		// take the activation, which arrives with the next messages.
		void BrowseToAsset(const FAssetData& Asset, const TSharedPtr<SWidget>& FromWidget)
		{
			const auto Sync = [Asset]()
			{
				FContentBrowserModule& ContentBrowserModule = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
				ContentBrowserModule.Get().SyncBrowserToAssets(TArray<FAssetData>({ Asset }));
			};

			const TSharedPtr<SWindow> OwnWindow = FromWidget.IsValid() ? FSlateApplication::Get().FindWidgetWindow(FromWidget.ToSharedRef()) : nullptr;
			const TSharedPtr<SWindow> HostWindow = OwnWindow.IsValid() ? OwnWindow->GetParentWindow() : nullptr;
			if (!HostWindow.IsValid())
			{
				Sync();
				return;
			}

			HostWindow->BringToFront(true);

			// A few frames at most, so a window that never takes the activation still gets its sync.
			int32 FramesLeft = 10;
			FTSTicker::GetCoreTicker().AddTicker(TEXT("SoundContainerLaneBrowseTo"), 0.0f, [Sync, WeakHostWindow = HostWindow.ToWeakPtr(), FramesLeft](float) mutable
			{
				const TSharedPtr<SWindow> PinnedHostWindow = WeakHostWindow.Pin();
				if (PinnedHostWindow.IsValid() && FSlateApplication::Get().GetActiveTopLevelWindow() != PinnedHostWindow && --FramesLeft > 0)
				{
					return true;
				}

				Sync();
				return false;
			});
		}

		// The edited color while the knob's value is edited, InUneditedColor otherwise. While a binding drives the value, which
		// the knob then shows but takes no edit of, InBoundColor if set, else InUneditedColor, as the authored value is not
		// what plays. Reads the container again each frame. ColorType is FLinearColor for the painted layers and FSlateColor
		// for the text.
		template <typename ColorType>
		TAttribute<ColorType> MakeKnobColorAttribute(const TSharedRef<FSoundContainerEditSource>& InSource, const CardModel::FKnobTarget& InTarget, const ColorType& InUneditedColor, const TOptional<ColorType>& InBoundColor = TOptional<ColorType>())
		{
			return TAttribute<ColorType>::CreateLambda([InSource, InTarget, InUneditedColor, InBoundColor, EditedColor = ColorType(GetColor("SoundContainerEditor.Color.Edited").GetSpecifiedColor())]() -> ColorType
			{
				const TOptional<CardModel::FContainerView> View = InSource->FindContainerView();
				if (View && CardModel::IsKnobBound(*View, InTarget))
				{
					return InBoundColor.Get(InUneditedColor);
				}

				return View && CardModel::IsKnobEdited(View->Sounds, InTarget) ? EditedColor : InUneditedColor;
			});
		}

		// A knob on a 46 px dial: ticks in the outer 2.5 px, the arc 3 to 5 px in, a 14 px disc with a 1 px rim, and a pointer
		// from the center to 1 px short of the rim. The caption and the readout sit under the dial. The toolkit softens every
		// edge with an extra pixel, so the lines are set thinner than they are meant to look.
		FAudioToolkitKnobWidgetSettings MakeKnobSettings(const FText& InCaption)
		{
			return FAudioToolkitKnobWidgetSettings {
				.BackgroundPadding     = FMargin(0.0f),
				.TrackBackground       = FAudioToolkitFillPainterSettings(FLinearColor(FColor(0x2A, 0x2A, 0x2A))),
				.TrackThickness        = 0.67f,
				.TrackToBodyOffset     = 4.5f,
				.bShowTicks            = true,
				.TickLength            = 1.5f,
				.TickToTrackOffset     = 1.5f,
				.MajorTickThickness    = 0.5f,
				.MinorTickThickness    = 0.35f,
				.MajorTickColor        = FLinearColor(FColor(0x4A, 0x4A, 0x4A)),
				.MinorTickColor        = FLinearColor(FColor(0x33, 0x33, 0x33)),
				.Body                  = FAudioToolkitFillPainterSettings(FLinearColor(FColor(0x0F, 0x0F, 0x0F))),
				.BodySize              = 0.7f,
				.BodyOutlineColor      = FLinearColor(FColor(0x3A, 0x3A, 0x3A)),
				.BodyOutlineThickness  = 0.5f,
				.IndicatorSize         = FVector2D(1.0, 13.0),
				.IndicatorRadialOffset = 0.325f,
				.Title                 =
				{
					.Title         = InCaption.ToUpper(),
					.TitlePosition = EAudioToolkitValueControlLabelPosition::Tail,
					.TitleFont     = FCoreStyle::GetDefaultFontStyle("Bold", 7)
				},
				.DesiredSize           = FVector2D(46.0, 46.0),
				// The bank draws the value's readout itself, under the caption (see BuildKnob).
				.Behavior              =
				{
					.bShowLabel           = false,
					.LabelBackgroundColor = FLinearColor::Transparent,
					.LabelPadding         = FMargin(0.0f),
					.LabelFont            = FCoreStyle::GetDefaultFontStyle("Mono", 7)
				},
				.Interaction           = { .bWheelEnabled = false }
			};
		}
	} // namespace SoundContainerWidgetsPrivate

	void SSoundContainerKnobBank::Construct(const FArguments& InArgs, const TSharedRef<FSoundContainerEditSource>& InSource)
	{
		using namespace CardModel;

		Source = InSource;

		// Three rows of three: the level and the window on top, pitch and the filters in the middle, the envelope stages at the
		// bottom. A bank of levels alone, a selector's shared values or an entry's own in a details panel, leaves the window and
		// the envelope to the lane, so its level, pitch and filters make a square of their own: the level and pitch over the
		// filters.
		struct FKnobCell
		{
			EKnob Knob;
			int32 Column;
			int32 Row;
		};

		constexpr FKnobCell Cells[] =
		{
			{ EKnob::Volume, 0, 0 },
			{ EKnob::Start, 1, 0 },
			{ EKnob::Stop, 2, 0 },
			{ EKnob::Pitch, 0, 1 },
			{ EKnob::HighPass, 1, 1 },
			{ EKnob::LowPass, 2, 1 },
			{ EKnob::Attack, 0, 2 },
			{ EKnob::Decay, 1, 2 },
			{ EKnob::Release, 2, 2 }
		};

		constexpr FKnobCell SharedCells[] =
		{
			{ EKnob::Volume, 0, 0 },
			{ EKnob::Pitch, 1, 0 },
			{ EKnob::HighPass, 0, 1 },
			{ EKnob::LowPass, 1, 1 }
		};

		const ESoundContainerKnobBank Bank = InArgs._Bank;
		const bool bIsLevelsOnly = Bank == ESoundContainerKnobBank::Shared || Bank == ESoundContainerKnobBank::EntryLevels;
		const TOptional<FContainerView> View = Source->FindContainerView();
		TSharedRef<SGridPanel> Grid = SNew(SGridPanel);
		for (const FKnobCell& Cell : bIsLevelsOnly ? TConstArrayView<FKnobCell>(SharedCells) : TConstArrayView<FKnobCell>(Cells))
		{
			TOptional<FKnobTarget> Target;
			switch (Bank)
			{
				case ESoundContainerKnobBank::Single:
					Target = View ? GetBankKnobTarget(*View, Cell.Knob) : TOptional<FKnobTarget>();
					break;

				case ESoundContainerKnobBank::Shared:
					Target = FKnobTarget{ .Knob = Cell.Knob, .EntryIndex = INDEX_NONE };
					break;

				case ESoundContainerKnobBank::Entry:
				case ESoundContainerKnobBank::EntryLevels:
					Target = FKnobTarget{ .Knob = Cell.Knob, .EntryIndex = InArgs._EntryIndex };
					break;
			}

			// A value the container's rules never apply has no knob, and leaves its cell empty. One its settings leave out, as a
			// loop leaves out its window's fade out, grays out instead (see FSoundContainerEditSource::CanEditKnob).
			if (!Target.IsSet() || !View || !IsKnobAppliedByRules(*View, Cell.Knob))
			{
				continue;
			}

			// A 58 px knob column, top-aligned. Every knob keeps the line its random offset shows on, so the rows keep one height
			// whichever knobs randomize.
			Grid->AddSlot(Cell.Column, Cell.Row)
			.Padding(2.0f)
			.VAlign(VAlign_Top)
			[
				SNew(SBox)
				.WidthOverride(58.0f)
				[
					BuildKnob(*Target)
				]
			];
		}

		ChildSlot
		[
			Grid
		];
	}

	SSoundContainerKnobBank::~SSoundContainerKnobBank()
	{
		// If the bank goes while one of its knobs drags, as when its panel rebuilds, then the drag ends with it, as the knob can
		// no longer report the release.
		if (bHasDrag && Source.IsValid())
		{
			Source->EndDrag();
		}
	}

	TSharedRef<SWidget> SSoundContainerKnobBank::BuildKnob(const CardModel::FKnobTarget& Target)
	{
		using namespace CardModel;
		using namespace SoundContainerWidgetsPrivate;

		// Only a time knob spans its wave's length, which loads the wave to measure it.
		const TSharedRef<FSoundContainerEditSource> BankSource = Source.ToSharedRef();
		const TOptional<FContainerView> ViewAtBuild = IsTimeKnob(Target.Knob) ? BankSource->FindContainerView() : TOptional<FContainerView>();
		const float TimeLimitSeconds = ViewAtBuild ? GetKnobTimeLimit(*ViewAtBuild, Target.EntryIndex) : 0.0f;
		const FKnobSpec Spec = GetKnobSpec(Target.Knob, TimeLimitSeconds, Target.EntryIndex != INDEX_NONE && !IsTimeKnob(Target.Knob));

		const FLinearColor AccentColor = GetColor("SoundContainerEditor.Color.Accent").GetSpecifiedColor();

		// The knob's and its readout's: what the value does, and the binding that drives it, if any.
		const auto GetToolTipText = [BankSource, Spec, Target]()
		{
			const TOptional<FContainerView> View = BankSource->FindContainerView();
			if (View && !IsKnobApplied(*View, Target.Knob))
			{
				return FText::Format(LOCTEXT("KnobNotAppliedTooltip", "Not used while the Playback Mode is Loop.\n\n{0}"), Spec.Tooltip);
			}

			const FText ReadOnlyToolTip = BankSource->IsReadOnly() ? BankSource->GetReadOnlyToolTip() : FText::GetEmpty();
			FText About = ReadOnlyToolTip.IsEmpty() ? Spec.Tooltip : ReadOnlyToolTip;

			// If the value randomizes, then the tooltip says how far a play can move it.
			if (View && IsKnobRandomized(View->Sounds, Target))
			{
				About = FText::Format(LOCTEXT("KnobRandomizedTooltip", "{0}\n\nEach play moves it by a random amount within {1}. Alt+drag the knob sets the offset."),
					About, FormatKnobRandomOffset(Spec, ReadKnobRandomOffset(View->Sounds, Target)));
			}

			const FText Binding = BankSource->DescribeKnobBinding(Target);
			return Binding.IsEmpty() ? About : FText::Format(LOCTEXT("KnobBoundTooltip", "{0}\n\n{1}"), Binding, About);
		};

		// The knob turns in arc positions (0 at the start of the arc, 1 at its end); the spec maps them to the value. A bound
		// knob shows the parameter's default, which the binding copies into the value, and names the parameter in its tooltip.
		// Its readout is the bank's, under the caption (see ValueReadout).
		UE::Audio::WidgetToolkit::SAudioToolkitKnobWidget::FArguments KnobArgs;
		KnobArgs
			.Settings(MakeKnobSettings(Spec.Caption))
			.FillColor(MakeKnobColorAttribute(BankSource, Target, AccentColor, TOptional<FLinearColor>(SoundContainerWidgets::GetBoundWaveColor())))
			.IndicatorColor(MakeKnobColorAttribute(BankSource, Target, AccentColor, TOptional<FLinearColor>(SoundContainerWidgets::GetBoundWaveColor())))
			.TitleColor(MakeKnobColorAttribute(BankSource, Target, FSlateColor::UseSubduedForeground()))
			.Value_Lambda([BankSource, Spec, Target]()
			{
				const TOptional<FContainerView> View = BankSource->FindContainerView();
				return View ? KnobValueToArcPosition(Spec, ReadKnobValue(View->Sounds, Target)) : 0.0f;
			})
			.OnValueChanged_Lambda([this, BankSource, Spec, Target](float ArcPosition)
			{
				// If Alt is held as the drag of a knob whose value can randomize begins, then the drag sets the random offset
				// instead of the value until its release, with or without Alt.
				if (!BankSource->IsDragging() && !BankSource->IsDraggingKnobOffset() && FSlateApplication::Get().GetModifierKeys().IsAltDown())
				{
					BankSource->BeginKnobOffsetDrag(Target, Spec);
				}

				if (BankSource->IsDraggingKnobOffset())
				{
					BankSource->DragKnobOffset(Target, Spec, ArcPosition);
				}
				// If a binding drives the value, then a drag without Alt moves nothing, since the knob takes edits only for its
				// randomizing.
				else if (BankSource->CanEditKnob(Target))
				{
					BankSource->DragKnobValue(Target, Spec, ArcPositionToKnobValue(Spec, ArcPosition));
				}
				bHasDrag |= BankSource->IsDragging() || BankSource->IsDraggingKnobOffset();
			})
			.OnMouseCaptureEnd_Lambda([this, BankSource]()
			{
				BankSource->EndDrag();
				bHasDrag = false;
			})
			.OnResetToDefault_Lambda([BankSource, Spec, Target]()
			{
				BankSource->ResetKnob(Target, Spec);
			})
			.OnContextMenuOpening_Lambda([this, Spec, Target]()
			{
				FMenuBuilder MenuBuilder(true /*bInShouldCloseWindowAfterMenuSelection*/, nullptr);
				MenuBuilder.AddMenuEntry(
					LOCTEXT("ResetKnobToDefault", "Reset to Default"),
					CanRandomizeKnob(Target)
						? LOCTEXT("ResetRandomizableKnobToDefault_Tooltip", "Return this value to its default and stop randomizing it. Ctrl+click the knob does the same.")
						: LOCTEXT("ResetKnobToDefault_Tooltip", "Return this value to its default. Ctrl+click the knob does the same."),
					FSlateIcon(),
					FUIAction(
						FExecuteAction::CreateSPLambda(this, [this, Spec, Target]()
						{
							Source->ResetKnob(Target, Spec);
						}),
						FCanExecuteAction::CreateSPLambda(this, [this, Target]()
						{
							return Source->CanEditKnob(Target) || Source->CanEditKnobRandomization(Target);
						})));

				// A value can randomize: each play then moves it within the offset shown under the knob.
				if (CanRandomizeKnob(Target))
				{
					MenuBuilder.AddMenuEntry(
						LOCTEXT("RandomizeKnob", "Randomize"),
						LOCTEXT("RandomizeKnob_Tooltip", "Each play moves this value by a random amount within the offset under the knob, either way. Alt+drag the knob sets the offset."),
						FSlateIcon(),
						FUIAction(
							FExecuteAction::CreateSPLambda(this, [this, Target]()
							{
								const TOptional<FContainerView> View = Source->FindContainerView();
								Source->SetKnobRandomized(Target, !(View && IsKnobRandomized(View->Sounds, Target)));
							}),
							FCanExecuteAction::CreateSPLambda(this, [this, Target]()
							{
								return Source->CanEditKnobRandomization(Target);
							}),
							FGetActionCheckState::CreateSPLambda(this, [this, Target]()
							{
								const TOptional<FContainerView> View = Source->FindContainerView();
								return View && IsKnobRandomized(View->Sounds, Target) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
							})),
						NAME_None,
						EUserInterfaceActionType::ToggleButton);
				}

				return TSharedPtr<SWidget>(MenuBuilder.MakeWidget());
			});

		// A value that randomizes draws the span a play picks within as a band just outside the arc, in the default text color
		// its random offset's readout takes too.
		const TSharedRef<SWidget> Knob = SNew(UE::Audio::WidgetToolkit::SAudioToolkitRangeKnobWidget)
			.KnobArgs(KnobArgs)
			.RangeIndicator_Lambda([BankSource, Spec, Target]() -> TOptional<FVector2f>
			{
				const TOptional<FContainerView> View = BankSource->FindContainerView();
				return View && IsKnobRandomized(View->Sounds, Target)
					? GetKnobRandomArcSpan(Spec, ReadKnobValue(View->Sounds, Target), ReadKnobRandomOffset(View->Sounds, Target))
					: TOptional<FVector2f>();
			})
			.RangeIndicatorColor(FStyleColors::Foreground.GetSpecifiedColor())
			// Enabled while its value or its randomizing takes edits, so a value a binding drives can still randomize, turned on
			// from the menu and its offset set by an Alt drag.
			.IsEnabled_Lambda([BankSource, Target]()
			{
				return BankSource->CanEditKnob(Target) || BankSource->CanEditKnobRandomization(Target);
			})
			.ToolTipText_Lambda(GetToolTipText);

		// The value's readout under the caption, typed into as the knob's own was, a value past the knob's bounds clamping to
		// them. It takes no typing where the knob takes no edit of its value, as while a binding drives it.
		const TSharedRef<UE::Audio::WidgetToolkit::SAudioToolkitValueTextWidget> ValueReadout = SNew(UE::Audio::WidgetToolkit::SAudioToolkitValueTextWidget)
			.ValueText_Lambda([BankSource, Spec, Target]()
			{
				const TOptional<FContainerView> View = BankSource->FindContainerView();
				return View ? FormatKnobValue(Spec, ReadKnobValue(View->Sounds, Target)) : FText::GetEmpty();
			})
			.OnValueTextCommitted_Lambda([BankSource, Spec, Target](const FText& Text)
			{
				const TOptional<float> Value = ParseKnobValue(Spec, Text);
				if (Value.IsSet() && BankSource->CanEditKnob(Target))
				{
					BankSource->SetKnobValue(Target, Spec, ClampKnobToBounds(Spec, *Value));
				}
			})
			.IsEnabled_Lambda([BankSource, Target]()
			{
				return BankSource->CanEditKnob(Target);
			})
			.ToolTipText_Lambda(GetToolTipText);
		ValueReadout->SetTextColor(MakeKnobColorAttribute(BankSource, Target, FSlateColor::UseForeground()));
		ValueReadout->SetTextFont(FCoreStyle::GetDefaultFontStyle("Mono", 7));
		ValueReadout->SetBackgroundColor(FLinearColor::Transparent);
		ValueReadout->SetPadding(FMargin(0.0f));

		// The value's bind button over the knob's top right, where the source offers one, shown while the knob's column, the
		// knob and its readouts, is hovered.
		const TSharedRef<TWeakPtr<SWidget>> ColumnSpace = MakeShared<TWeakPtr<SWidget>>();
		const TSharedRef<SOverlay> KnobWithButton = SNew(SOverlay)
			+ SOverlay::Slot()
			[
				Knob
			];
		const TSharedPtr<SWidget> BindButton = BankSource->MakeKnobBindButton(Target, [ColumnSpace]()
		{
			const TSharedPtr<SWidget> Column = ColumnSpace->Pin();
			return Column.IsValid() && Column->IsHovered();
		});
		if (BindButton.IsValid())
		{
			KnobWithButton->AddSlot()
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Top)
			[
				BindButton.ToSharedRef()
			];
		}

		const TSharedRef<SVerticalBox> Column = SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				KnobWithButton
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				ValueReadout
			];

		if (CanRandomizeKnob(Target))
		{
			Column->AddSlot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				BuildKnobRandomOffset(Target, Spec)
			];
		}

		// The column takes the mouse along its whole width, so it is hovered beside its readouts too.
		const TSharedRef<SBox> ColumnBox = SNew(SBox)
			.Visibility(EVisibility::Visible)
			[
				Column
			];
		*ColumnSpace = ColumnBox;
		return ColumnBox;
	}

	TSharedRef<SWidget> SSoundContainerKnobBank::BuildKnobRandomOffset(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec)
	{
		using namespace CardModel;

		// The offset types in as the knob's readout does, with the sign and the units optional, while the value's randomizing
		// takes an edit, a binding on the value included.
		const TSharedRef<FSoundContainerEditSource> BankSource = Source.ToSharedRef();
		const TSharedRef<UE::Audio::WidgetToolkit::SAudioToolkitValueTextWidget> Readout = SNew(UE::Audio::WidgetToolkit::SAudioToolkitValueTextWidget)
			.ValueText_Lambda([BankSource, Spec, Target]()
			{
				const TOptional<FContainerView> View = BankSource->FindContainerView();
				return View ? FormatKnobRandomOffset(Spec, ReadKnobRandomOffset(View->Sounds, Target)) : FText::GetEmpty();
			})
			.OnValueTextCommitted_Lambda([BankSource, Spec, Target](const FText& Text)
			{
				if (const TOptional<float> Offset = ParseKnobRandomOffset(Spec, Text))
				{
					BankSource->SetKnobRandomOffset(Target, ClampKnobRandomOffset(Spec, *Offset));
				}
			})
			.IsEnabled_Lambda([BankSource, Target]()
			{
				return BankSource->CanEditKnobRandomization(Target);
			})
			.ToolTipText(LOCTEXT("KnobRandomOffsetTooltip", "How far each play can move the value either way. Alt+drag the knob sets it too."));
		Readout->SetTextColor(FSlateColor::UseForeground());
		Readout->SetTextFont(FCoreStyle::GetDefaultFontStyle("Mono", 7));
		Readout->SetBackgroundColor(FLinearColor::Transparent);
		Readout->SetPadding(FMargin(0.0f));

		// Under the value's readout while the value randomizes. Hidden rather than collapsed while it does not, so the knob keeps
		// its height and the bank, and the lane beside it, do not resize as randomizing turns on and off.
		Readout->SetVisibility(TAttribute<EVisibility>::CreateLambda([BankSource, Target]()
		{
			const TOptional<FContainerView> View = BankSource->FindContainerView();
			return View && IsKnobRandomized(View->Sounds, Target) ? EVisibility::Visible : EVisibility::Hidden;
		}));
		return Readout;
	}

	void SSoundContainerLane::Construct(const FArguments& InArgs, const TSharedRef<FSoundContainerEditSource>& InSource, const USoundWave& Wave)
	{
		using namespace CardModel;
		using namespace SoundContainerWidgets;

		Source = InSource;
		EntryIndex = InArgs._EntryIndex;

		const TOptional<FContainerView> ViewAtBuild = Source->FindContainerView();
		const float TimeLimitSeconds = ViewAtBuild ? GetKnobTimeLimit(*ViewAtBuild, EntryIndex) : 0.0f;

		FLaneHandleEditing HandleEditing;
		HandleEditing.CanBindHandle = FIsWaveformLaneHandleBindable::CreateSPLambda(this, [this](EWaveformLaneHandle Handle)
		{
			const TOptional<FContainerView> View = Source->FindContainerView();
			return View && IsKnobApplied(*View, GetKnobForLaneHandle(Handle)) && Source->CanBindKnob(GetLaneHandleTarget(*View, Handle, EntryIndex));
		});
		HandleEditing.GetHandleLabel = FGetWaveformLaneHandleLabel::CreateSPLambda(this, [this, TimeLimitSeconds](EWaveformLaneHandle Handle)
		{
			const TOptional<FContainerView> View = Source->FindContainerView();
			if (!View)
			{
				return FText::GetEmpty();
			}

			const FKnobTarget Target = GetLaneHandleTarget(*View, Handle, EntryIndex);
			const FName BoundParameter = Source->FindKnobBinding(Target);
			if (!BoundParameter.IsNone())
			{
				return FText::FromName(BoundParameter);
			}

			const FKnobSpec Spec = GetKnobSpec(Target.Knob, TimeLimitSeconds);
			return FText::Format(LOCTEXT("LaneBoxLabel", "{0} {1}"), Spec.Caption, FormatKnobValue(Spec, ReadKnobValue(View->Sounds, Target)));
		});
		// Bound by a binding of its own, whose button changes or removes it. A box a binding on its entry or container drives
		// shows no button, as its knob shows none, and only stops taking drags (see IsHandleEditable).
		HandleEditing.IsHandleBound = FIsWaveformLaneHandleBound::CreateSPLambda(this, [this](EWaveformLaneHandle Handle)
		{
			const TOptional<FContainerView> View = Source->FindContainerView();
			return View && !Source->FindKnobBinding(GetLaneHandleTarget(*View, Handle, EntryIndex)).IsNone();
		});
		HandleEditing.IsHandleEditable = FIsWaveformLaneHandleEditable::CreateSPLambda(this, [this](EWaveformLaneHandle Handle)
		{
			// A bar or a box of a value the container does not apply never drags.
			const TOptional<FContainerView> View = Source->FindContainerView();
			return View && IsKnobApplied(*View, GetKnobForLaneHandle(Handle)) && Source->CanEditKnob(GetLaneHandleTarget(*View, Handle, EntryIndex));
		});
		HandleEditing.GetHandleBindBlockedReason = FGetWaveformLaneHandleLabel::CreateSPLambda(this, [this](EWaveformLaneHandle Handle)
		{
			const TOptional<FContainerView> View = Source->FindContainerView();
			return View ? Source->FindKnobBindBlockedReason(GetLaneHandleTarget(*View, Handle, EntryIndex)) : FText::GetEmpty();
		});
		HandleEditing.OnHandleBindRequested = FOnWaveformLaneHandleBindRequested::CreateSP(this, &SSoundContainerLane::OnHandleBindRequested);
		HandleEditing.OnHandleDragEnded = FSimpleDelegate::CreateSP(this, &SSoundContainerLane::OnHandleDragEnded);
		HandleEditing.OnHandleDragged = FOnWaveformLaneHandleDragged::CreateSP(this, &SSoundContainerLane::OnHandleDragged);

		// If a binding of its own supplies the wave, then the lane draws no envelope, bars or boxes, since the entry's values
		// are held at their defaults while the wave can be any wave.
		const bool bShowEnvelope = !ViewAtBuild || !IsKnobHeldAtDefault(*ViewAtBuild, FKnobTarget{ .Knob = EKnob::Start, .EntryIndex = EntryIndex });

		const TSharedRef<FSoundContainerEditSource> LaneSource = Source.ToSharedRef();
		const TSharedRef<SOverlay> Lane = SNew(SOverlay)
			+ SOverlay::Slot()
			[
				MakeLane(Wave, InArgs._Height, true, MakeLaneEnvelopeAttribute(LaneSource, EntryIndex), HandleEditing, MakeWaveBoundAttribute(LaneSource, EntryIndex), bShowEnvelope)
			];

		// The whole lane is the hover space of its bind button and its Play button, as a knob is its own bind button's.
		const TFunction<bool()> IsLaneHovered = [WeakLane = Lane.ToWeakPtr()]()
		{
			return IsUnderCursor(WeakLane.Pin());
		};

		const TSharedRef<SHorizontalBox> Buttons = SNew(SHorizontalBox);
		if (const TSharedPtr<SWidget> WaveBindButton = Source->MakeWaveBindButton(EntryIndex, IsLaneHovered))
		{
			Buttons->AddSlot()
			.AutoWidth()
			.Padding(0.0f, 0.0f, 2.0f, 0.0f)
			[
				WaveBindButton.ToSharedRef()
			];
		}

		// If no preview is registered, then the lane has no Play button, since nothing could play the wave.
		Preview = FindPreview();
		if (Preview.IsValid())
		{
			Buttons->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 2.0f, 0.0f)
			[
				MakePreviewButton(IsLaneHovered)
			];
		}
		Buttons->AddSlot()
		.AutoWidth()
		.Padding(0.0f, 0.0f, 2.0f, 0.0f)
		[
			MakeBrowseToWaveButton(&Wave)
		];
		Buttons->AddSlot()
		.AutoWidth()
		[
			MakeLoopToggle(LaneSource, InArgs._LoopTogglePlace)
		];

		Lane->AddSlot()
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Top)
			.Padding(0.0f, 2.0f, 4.0f, 0.0f)
			[
				Buttons
			];

		ChildSlot
		[
			Lane
		];
	}

	void SSoundContainerLane::OnHandleBindRequested(EWaveformLaneHandle Handle, const FVector2D& ScreenPosition)
	{
		const TOptional<CardModel::FContainerView> View = Source->FindContainerView();
		if (!View)
		{
			return;
		}

		const CardModel::FKnobTarget Target = CardModel::GetLaneHandleTarget(*View, Handle, EntryIndex);
		const TSharedPtr<SWidget> Menu = Source->CanBindKnob(Target) ? Source->MakeKnobBindingMenu(Target) : nullptr;
		if (Menu.IsValid())
		{
			FSlateApplication::Get().PushMenu(AsShared(), FWidgetPath(), Menu.ToSharedRef(), FVector2f(ScreenPosition), FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
		}
	}

	SSoundContainerLane::~SSoundContainerLane()
	{
		// If the lane goes mid-drag, then the drag ends with it: its own drag-end report, from the SWaveformLane it holds, comes
		// too late to reach this widget.
		if (bHasDrag && Source.IsValid())
		{
			Source->EndDrag();
		}

		// Nothing would show the preview's Stop once the lane is gone.
		if (Preview.IsValid() && Preview->IsPlaying(PreviewId))
		{
			Preview->Stop();
		}
	}

	void SSoundContainerLane::TogglePreview()
	{
		if (!Preview.IsValid())
		{
			return;
		}

		if (Preview->IsPlaying(PreviewId))
		{
			Preview->Stop();
			return;
		}

		const TOptional<CardModel::FContainerView> View = Source->FindContainerView();
		PreviewId = View ? Preview->Play(View->Sounds, EntryIndex) : INDEX_NONE;
		if (PreviewId != INDEX_NONE && !PreviewTimer.IsValid())
		{
			PreviewTimer = RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateSP(this, &SSoundContainerLane::UpdatePreview));
		}
	}

	TSharedRef<SWidget> SSoundContainerLane::MakePreviewButton(TFunction<bool()> IsLaneHovered)
	{
		// The event row's play icon, and a stop square of its size, flat as the corner's other buttons are.
		return SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.ContentPadding(FMargin(3.0f))
			// A click leaves the keyboard focus where it was, so the space bar still auditions.
			.IsFocusable(false)
			// If the wave plays, then the button shows Stop whether or not the lane is hovered, since nothing else on the lane
			// stops the wave. Else the button shows Play only while the lane is hovered. It is hidden rather than collapsed, so the
			// buttons beside it keep their places.
			.Visibility(TAttribute<EVisibility>::CreateSPLambda(this, [this, IsLaneHovered = MoveTemp(IsLaneHovered)]()
			{
				return IsPreviewPlaying() || IsLaneHovered() ? EVisibility::Visible : EVisibility::Hidden;
			}))
			.ToolTipText(TAttribute<FText>::CreateSP(this, &SSoundContainerLane::GetPreviewButtonToolTip))
			.OnClicked(this, &SSoundContainerLane::OnPreviewButtonClicked)
			[
				SNew(SImage)
				.Image(TAttribute<const FSlateBrush*>::CreateSP(this, &SSoundContainerLane::GetPreviewButtonImage))
				.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
				.ColorAndOpacity(FSlateColor::UseForeground())
			];
	}

	const FSlateBrush* SSoundContainerLane::GetPreviewButtonImage() const
	{
		return SoundContainerWidgetsPrivate::GetBrush(IsPreviewPlaying() ? "SoundContainerEditor.Stop.Action" : "SoundContainerEditor.Play.Small");
	}

	FText SSoundContainerLane::GetPreviewButtonToolTip() const
	{
		return IsPreviewPlaying()
			? LOCTEXT("StopPreviewTooltip", "Stop the wave.")
			: LOCTEXT("PlayPreviewTooltip", "Play the wave with its window, fades and values, as Play Sound plays it. Edits reach it as it plays.");
	}

	FReply SSoundContainerLane::OnPreviewButtonClicked()
	{
		TogglePreview();
		return FReply::Handled();
	}

	bool SSoundContainerLane::IsPreviewPlaying() const
	{
		return Preview.IsValid() && Preview->IsPlaying(PreviewId);
	}

	bool SSoundContainerLane::HasPlayButton() const
	{
		return Preview.IsValid();
	}

	EActiveTimerReturnType SSoundContainerLane::UpdatePreview(double /*CurrentTime*/, float /*DeltaTime*/)
	{
		if (!Preview.IsValid() || !Preview->IsPlaying(PreviewId))
		{
			PreviewTimer.Reset();
			return EActiveTimerReturnType::Stop;
		}

		if (const TOptional<CardModel::FContainerView> View = Source->FindContainerView())
		{
			Preview->Update(PreviewId, View->Sounds);
		}
		return EActiveTimerReturnType::Continue;
	}

	void SSoundContainerLane::OnHandleDragEnded()
	{
		Source->EndDrag();
		bHasDrag = false;
	}

	void SSoundContainerLane::OnHandleDragged(EWaveformLaneHandle Handle, float Value)
	{
		using namespace CardModel;

		const TOptional<FContainerView> View = Source->FindContainerView();
		if (!View)
		{
			return;
		}

		// A selector's lane draws its wave's level stacked on the shared one, so the shared level comes off what the drag
		// reports before it reaches the wave's own.
		const FKnobTarget Target = GetLaneHandleTarget(*View, Handle, EntryIndex);
		const bool bEditsStackedLevel = Target.Knob == EKnob::Volume && Target.EntryIndex != INDEX_NONE;
		const float LevelOffsetDecibels = bEditsStackedLevel ? ReadKnobValue(View->Sounds, FKnobTarget{ .Knob = EKnob::Volume, .EntryIndex = INDEX_NONE }) : 0.0f;

		// A level typed in above the knob's range drags down from where it was at the press rather than jump to the range's
		// top; the first change of a drag reads it before writing.
		const float ValueAtPress = Source->GetDragStartValue(Target);
		Source->DragKnobValue(Target, GetKnobSpec(Target.Knob, GetKnobTimeLimit(*View, EntryIndex)), LaneHandleValueToKnobValue(Handle, Value, LevelOffsetDecibels, ValueAtPress));
		bHasDrag |= Source->IsDragging();
	}

	namespace SoundContainerWidgets
	{
		TSharedRef<SWidget> MakeLane(const USoundWave& Wave, float Height, bool bIsFullLane, const TAttribute<FWaveformLaneEnvelope>& Envelope, const FLaneHandleEditing& HandleEditing, const TAttribute<bool>& IsWaveBound, bool bShowEnvelope)
		{
			const ISlateStyle* Style = SoundContainerWidgetsPrivate::GetSoundContainerStyle();
			if (!Style)
			{
				return SNullWidget::NullWidget;
			}

			FSoundWaveLaneDataCache* Cache = FSoundWaveLaneDataCache::Get();
			return SNew(SWaveformLane)
				.bShowAxisLabels(bIsFullLane)
				.bShowEnvelope(bIsFullLane && bShowEnvelope)
				.CanBindHandle(HandleEditing.CanBindHandle)
				.Data(Cache ? Cache->GetOrBuild(Wave) : nullptr)
				.Envelope(Envelope)
				.GetHandleLabel(HandleEditing.GetHandleLabel)
				.IsHandleBound(HandleEditing.IsHandleBound)
				.IsHandleEditable(HandleEditing.IsHandleEditable)
				.IsWaveBound(IsWaveBound)
				.LaneHeight(Height)
				.OnHandleBindRequested(HandleEditing.OnHandleBindRequested)
				.GetHandleBindBlockedReason(HandleEditing.GetHandleBindBlockedReason)
				.OnHandleDragEnded(HandleEditing.OnHandleDragEnded)
				.OnHandleDragged(HandleEditing.OnHandleDragged)
				.Style(&Style->GetWidgetStyle<FWaveformLaneStyle>("SoundContainerEditor.WaveformLane"));
		}

		TAttribute<FWaveformLaneEnvelope> MakeLaneEnvelopeAttribute(const TSharedRef<FSoundContainerEditSource>& Source, int32 EntryIndex)
		{
			return TAttribute<FWaveformLaneEnvelope>::CreateLambda([Source, EntryIndex]()
			{
				const TOptional<CardModel::FContainerView> View = Source->FindContainerView();
				return View
					? CardModel::MakeCardLaneEnvelope(*View, EntryIndex)
					: FWaveformLaneEnvelope();
			});
		}

		TAttribute<bool> MakeWaveBoundAttribute(const TSharedRef<FSoundContainerEditSource>& Source, int32 EntryIndex)
		{
			return TAttribute<bool>::CreateLambda([Source, EntryIndex]()
			{
				const TOptional<CardModel::FContainerView> View = Source->FindContainerView();
				return View && !CardModel::FindBoundParameter(*View, CardModel::GetWavePropertyPath(View->ContainerPath, EntryIndex)).IsNone();
			});
		}

		TSharedRef<SWidget> MakeLoopToggle(const TSharedRef<FSoundContainerEditSource>& Source, const ELoopTogglePlace Place)
		{
			auto GetPlaybackMode = [Source]()
			{
				const TOptional<CardModel::FContainerView> View = Source->FindContainerView();
				return View ? TOptional<ESoundContainerPlaybackMode>(View->Sounds.PlaybackMode) : TOptional<ESoundContainerPlaybackMode>();
			};
			auto IsPlacedHere = [Source, Place]()
			{
				if (Place == ELoopTogglePlace::LaneDialog)
				{
					return true;
				}

				const TOptional<CardModel::FContainerView> View = Source->FindContainerView();
				const bool bIsSelector = View && View->Sounds.IsMode<FSoundContainerMode_Selector>();
				return bIsSelector == (Place == ELoopTogglePlace::SharedKnobs);
			};

			return SNew(SCheckBox)
				.Style(&FAppStyle::Get().GetWidgetStyle<FCheckBoxStyle>("ToggleButtonCheckbox"))
				.Padding(FMargin(3.0f))
				// A click leaves the keyboard focus where it was, so the space bar still auditions.
				.IsFocusable(false)
				// If a binding drives the whole container, then the toggle is disabled, since the binding supplies the playback mode.
				.IsEnabled_Lambda([Source]()
				{
					const TOptional<CardModel::FContainerView> View = Source->FindContainerView();
					return !Source->IsReadOnly() && View && !CardModel::IsContainerBound(*View);
				})
				.ToolTipText_Lambda([GetPlaybackMode]()
				{
					return GetPlaybackMode() == ESoundContainerPlaybackMode::Loop
						? LOCTEXT("LoopOnTooltip", "Loop: plays until stopped. Click to play once.")
						: LOCTEXT("LoopOffTooltip", "One Shot: plays once. Click to loop.");
				})
				.Visibility_Lambda([GetPlaybackMode, IsPlacedHere]()
				{
					return GetPlaybackMode().IsSet() && IsPlacedHere() ? EVisibility::Visible : EVisibility::Collapsed;
				})
				.IsChecked_Lambda([GetPlaybackMode]()
				{
					return GetPlaybackMode() == ESoundContainerPlaybackMode::Loop ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([Source](const ECheckBoxState NewState)
				{
					Source->SetPlaybackMode(NewState == ECheckBoxState::Checked ? ESoundContainerPlaybackMode::Loop : ESoundContainerPlaybackMode::OneShot);
				})
				[
					SNew(SImage)
					.Image_Lambda([GetPlaybackMode]()
					{
						return GetPlaybackMode() == ESoundContainerPlaybackMode::Loop ? FAppStyle::Get().GetBrush("Animation.Loop.Enabled") : SoundContainerWidgetsPrivate::GetBrush("SoundContainerEditor.Loop.Off");
					})
					.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
					.ColorAndOpacity(FSlateColor::UseForeground())
				];
		}

		TSharedRef<SWidget> MakeBrowseToWaveButton(const USoundWave* Wave)
		{
			const FSoftObjectPath WavePath(Wave);

			// The button, which its click finds its window by, once it exists.
			const TSharedRef<TWeakPtr<SWidget>> ButtonWidget = MakeShared<TWeakPtr<SWidget>>();
			const TSharedRef<SButton> Button = SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.ContentPadding(FMargin(3.0f))
				.IsFocusable(false)
				.IsEnabled(Wave != nullptr)
				.ToolTipText(Wave ? LOCTEXT("BrowseToWaveTooltip", "Browse to the wave in the Content Browser.") : LOCTEXT("NoWaveToBrowseToTooltip", "There is no wave to browse to."))
				.OnClicked_Lambda([WavePath, ButtonWidget]()
				{
					const IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
					const FAssetData WaveAsset = AssetRegistry.GetAssetByObjectPath(WavePath);
					if (WaveAsset.IsValid())
					{
						SoundContainerWidgetsPrivate::BrowseToAsset(WaveAsset, ButtonWidget->Pin());
					}
					return FReply::Handled();
				})
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.BrowseContent"))
					.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
					.ColorAndOpacity(FSlateColor::UseForeground())
				];
			*ButtonWidget = Button;
			return Button;
		}

		const FWaveformLaneStyle& GetLaneStyle()
		{
			const ISlateStyle* Style = SoundContainerWidgetsPrivate::GetSoundContainerStyle();
			return Style ? Style->GetWidgetStyle<FWaveformLaneStyle>("SoundContainerEditor.WaveformLane") : FWaveformLaneStyle::GetDefault();
		}

		FLinearColor GetBoundWaveColor()
		{
			return GetLaneStyle().BoundColor.Desaturate(0.5f).CopyWithNewOpacity(1.0f);
		}

		bool IsUnderCursor(const TSharedPtr<SWidget>& Widget)
		{
			return Widget.IsValid() && Widget->IsHovered() && Widget->GetTickSpaceGeometry().IsUnderLocation(FSlateApplication::Get().GetCursorPos());
		}

		TAttribute<FText> MakeWaveNameText(const USoundWave* Wave)
		{
			return TAttribute<FText>::CreateLambda([WeakWave = TWeakObjectPtr<const USoundWave>(Wave)]()
			{
				const USoundWave* LiveWave = WeakWave.Get();
				return LiveWave ? FText::FromName(LiveWave->GetFName()) : LOCTEXT("EmptyWaveEntry", "None");
			});
		}

		FText FormatWaveInfo(const USoundWave& Wave)
		{
			FNumberFormattingOptions DurationFormat;
			DurationFormat.MinimumFractionalDigits = 2;
			DurationFormat.MaximumFractionalDigits = 2;

			FText Channels;
			switch (Wave.NumChannels)
			{
				case 1:
					Channels = LOCTEXT("MonoChannels", "Mono");
					break;

				case 2:
					Channels = LOCTEXT("StereoChannels", "Stereo");
					break;

				default:
					Channels = FText::Format(LOCTEXT("MultiChannels", "{0} ch"), Wave.NumChannels);
					break;
			}

			return FText::Format(LOCTEXT("WaveInfo", "{0} s, {1}"), FText::AsNumber(Wave.Duration, &DurationFormat), Channels);
		}

		bool ShouldFilterWaveAsset(const FAssetData& Asset)
		{
			return !CardModel::IsWaveAsset(Asset);
		}
	} // namespace SoundContainerWidgets
} // namespace UE::SoundContainer::Editor

#undef LOCTEXT_NAMESPACE
