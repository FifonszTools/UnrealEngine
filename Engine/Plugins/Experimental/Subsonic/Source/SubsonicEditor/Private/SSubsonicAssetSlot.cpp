// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SSubsonicAssetSlot.h"

#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "GenericPlatform/ICursor.h"
#include "Layout/Geometry.h"
#include "Layout/Margin.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "PropertyCustomizationHelpers.h"
#include "Rendering/DrawElements.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateStyleRegistry.h"
#include "Styling/WidgetStyle.h"
#include "Types/PaintArgs.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"


namespace UE::Subsonic::Editor
{
	namespace AssetSlotPrivate
	{
		const ISlateStyle* GetSubsonicStyle()
		{
			const ISlateStyle* Style = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle");
			ensureMsgf(Style, TEXT("Missing slate style 'SubsonicStyle'"));
			return Style;
		}

		const FSlateBrush* GetBrush(FName Name)
		{
			const ISlateStyle* Style = GetSubsonicStyle();
			return Style ? Style->GetBrush(Name) : FAppStyle::GetNoBrush();
		}

		FSlateColor GetColor(FName Name)
		{
			const ISlateStyle* Style = GetSubsonicStyle();
			return Style ? Style->GetSlateColor(Name) : FSlateColor::UseForeground();
		}

		// A one pixel dashed, rounded outline painted over its content. While IsMarching holds, the dashes walk
		// the outline.
		class SDashedBorder : public SCompoundWidget
		{
		public:
			SLATE_BEGIN_ARGS(SDashedBorder)
				: _CornerRadius(0.0f)
			{ }
				SLATE_DEFAULT_SLOT(FArguments, Content)
				SLATE_ATTRIBUTE(FSlateColor, BorderColor)
				SLATE_ARGUMENT(float, CornerRadius)
				SLATE_ATTRIBUTE(bool, IsMarching)
			SLATE_END_ARGS()

			void Construct(const FArguments& InArgs)
			{
				BorderColor = InArgs._BorderColor;
				CornerRadius = InArgs._CornerRadius;
				IsMarching = InArgs._IsMarching;

				SetCanTick(IsMarching.IsSet());

				ChildSlot
				[
					InArgs._Content.Widget
				];
			}

			virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
			{
				// A cached paint would otherwise hold the dashes still, or keep them marching after the last frame.
				const bool bIsMarchingNow = IsMarching.Get(false);
				if (bIsMarchingNow || bWasMarching)
				{
					Invalidate(EInvalidateWidgetReason::Paint);
				}
				bWasMarching = bIsMarchingNow;
			}

			virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
			{
				constexpr float DashLength = 3.0f;
				constexpr float MarchSpeed = 16.0f;

				const int32 ContentLayerId = SCompoundWidget::OnPaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);

				const FVector2f Size = AllottedGeometry.GetLocalSize();
				if (Size.X < 1.0f || Size.Y < 1.0f)
				{
					return ContentLayerId;
				}

				float DashOffset = 0.0f;
				if (IsMarching.Get(false))
				{
					DashOffset = FMath::Fmod(static_cast<float>(Args.GetCurrentTime()) * MarchSpeed, 2.0f * DashLength);
				}

				const ESlateDrawEffect DrawEffects = ShouldBeEnabled(bParentEnabled) ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect;
				const FLinearColor Tint = BorderColor.Get().GetColor(InWidgetStyle) * InWidgetStyle.GetColorAndOpacityTint();
				FSlateDrawElement::MakeDashedLines(OutDrawElements, ContentLayerId + 1, AllottedGeometry.ToPaintGeometry(), MakeOutline(Size), DrawEffects, Tint, 1.0f, DashLength, DashOffset);

				return ContentLayerId + 1;
			}

		private:
			// Closed and clockwise, inset half a pixel so the line lands on pixel centers. Each corner is a few
			// chords of its arc.
			TArray<FVector2f> MakeOutline(const FVector2f& Size) const
			{
				constexpr int32 ChordsPerCorner = 4;

				const float Left = 0.5f;
				const float Top = 0.5f;
				const float Right = Size.X - 0.5f;
				const float Bottom = Size.Y - 0.5f;
				const float Radius = FMath::Clamp(CornerRadius, 0.0f, FMath::Min(Right - Left, Bottom - Top) * 0.5f);

				// A zero radius collapses each arc to its corner, which must stay a single point: the line builder
				// has no direction for a zero-length segment.
				const int32 NumChords = Radius > 0.0f ? ChordsPerCorner : 0;
				const float ChordAngle = NumChords > 0 ? HALF_PI / NumChords : 0.0f;

				// Starting top right, each arc begins where the previous edge ends.
				const FVector2f ArcCenters[] =
				{
					FVector2f(Right - Radius, Top + Radius),
					FVector2f(Right - Radius, Bottom - Radius),
					FVector2f(Left + Radius, Bottom - Radius),
					FVector2f(Left + Radius, Top + Radius)
				};

				TArray<FVector2f> Points;
				Points.Reserve(static_cast<int32>(UE_ARRAY_COUNT(ArcCenters)) * (NumChords + 1) + 1);

				float StartAngle = -HALF_PI;
				for (const FVector2f& ArcCenter : ArcCenters)
				{
					for (int32 Chord = 0; Chord <= NumChords; ++Chord)
					{
						const float Angle = StartAngle + Chord * ChordAngle;
						Points.Add(ArcCenter + FVector2f(FMath::Cos(Angle), FMath::Sin(Angle)) * Radius);
					}
					StartAngle += HALF_PI;
				}
				// Copied first: Add refuses an element of the array it grows, which a reallocation would free.
				const FVector2f Start = Points[0];
				Points.Add(Start);

				return Points;
			}

			TAttribute<FSlateColor> BorderColor;
			TAttribute<bool> IsMarching;
			float CornerRadius = 0.0f;
			bool bWasMarching = false;
		};
	} // namespace AssetSlotPrivate

	void SSubsonicAssetSlot::Construct(const FArguments& InArgs)
	{
		using namespace AssetSlotPrivate;

		AllowedClasses = InArgs._AllowedClasses.IsEmpty() ? TArray<const UClass*>{ InArgs._AllowedClass } : InArgs._AllowedClasses;
		IsDropTarget = InArgs._IsDropTarget;
		OnShouldFilterAsset = InArgs._OnShouldFilterAsset;
		OnAssetPicked = InArgs._OnAssetPicked;

		AccentColor = GetColor("SubsonicEditor.Color.Accent");
		DropTargetBrush = GetBrush("SubsonicEventCollection.DropZone.DropTarget");
		OutlineColor = GetColor("SubsonicEventCollection.DropZone.Outline");

		const FSlateBrush* Icon = InArgs._Icon ? InArgs._Icon : FAppStyle::GetBrush("Icons.PlusCircle");

		TSharedRef<SWidget> SlotContent = SNew(SDashedBorder)
			.BorderColor_Lambda([this]()
			{
				return IsHighlighted() ? AccentColor : OutlineColor;
			})
			.CornerRadius(5.0f)
			.IsMarching(this, &SSubsonicAssetSlot::IsHighlighted)
			[
				SNew(SBorder)
				.BorderImage_Lambda([this]()
				{
					return IsDropTarget.Get(false) ? DropTargetBrush : FAppStyle::GetNoBrush();
				})
				.Padding(FMargin(10.0f, 8.0f))
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					[
						SNew(SImage)
						.Image(Icon)
						.DesiredSizeOverride(FVector2D(14.0f, 14.0f))
						.ColorAndOpacity(this, &SSubsonicAssetSlot::GetContentColor)
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(6.0f, 0.0f, 0.0f, 0.0f)
					[
						SNew(STextBlock)
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
						.ColorAndOpacity(this, &SSubsonicAssetSlot::GetContentColor)
						.Text(InArgs._Hint)
					]
				]
			];

		if (InArgs._OnClicked.IsBound())
		{
			const FSimpleDelegate OnClicked = InArgs._OnClicked;
			ChildSlot
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "NoBorder")
				.ContentPadding(0.0f)
				.Cursor(EMouseCursor::Hand)
				.IsFocusable(false)
				.ToolTipText(InArgs._PickerToolTipText)
				.OnClicked_Lambda([OnClicked]()
				{
					OnClicked.ExecuteIfBound();
					return FReply::Handled();
				})
				[
					SlotContent
				]
			];
			return;
		}

		ChildSlot
		[
			SAssignNew(PickerButton, SComboButton)
			.ButtonStyle(FAppStyle::Get(), "NoBorder")
			.ContentPadding(0.0f)
			.Cursor(EMouseCursor::Hand)
			.HasDownArrow(false)
			.IsFocusable(false)
			.ToolTipText(InArgs._PickerToolTipText)
			.OnGetMenuContent(this, &SSubsonicAssetSlot::MakePickerMenu)
			.ButtonContent()
			[
				SlotContent
			]
		];
	}

	void SSubsonicAssetSlot::ClosePicker()
	{
		if (PickerButton.IsValid())
		{
			PickerButton->SetIsOpen(false);
		}
	}

	FSlateColor SSubsonicAssetSlot::GetContentColor() const
	{
		return IsHighlighted() ? FSlateColor::UseForeground() : FSlateColor::UseSubduedForeground();
	}

	bool SSubsonicAssetSlot::IsHighlighted() const
	{
		return IsHovered() || IsDropTarget.Get(false) || (PickerButton.IsValid() && PickerButton->IsOpen());
	}

	TSharedRef<SWidget> SSubsonicAssetSlot::MakePickerMenu()
	{
		const TArray<UFactory*> NoFactories;

		return PropertyCustomizationHelpers::MakeAssetPickerWithMenu(FAssetData(), false /* AllowClear */, AllowedClasses, NoFactories,
			OnShouldFilterAsset, OnAssetPicked, FSimpleDelegate::CreateSP(this, &SSubsonicAssetSlot::ClosePicker));
	}
} // namespace UE::Subsonic::Editor
