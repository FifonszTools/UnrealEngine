// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AudioWidgetsStyle.h"
#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateNoResource.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "SWaveformLane.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateStyleMacros.h"
#include "Styling/SlateStyleRegistry.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"


namespace UE::Subsonic::Editor
{
	// Registers the "SubsonicStyle" set on construction and unregisters it on destruction, so its
	// lifetime is the editor module's. Parented to the AudioWidgets style, so any key not set here
	// resolves through that set rather than rendering as a missing-brush placeholder.
	//
	// Two key prefixes: "SubsonicEditor.*" for toolbar, transport, and row iconography loaded from
	// Content/Editor/Slate/Icons; "SubsonicEventCollection.*" for the asset color and the generated
	// card and row brushes.
	class FSlateStyle final : public FSlateStyleSet
	{
	public:
		FSlateStyle()
			: FSlateStyleSet("SubsonicStyle")
		{
			SetParentStyleName(FAudioWidgetsStyle::Get().GetStyleSetName());

			SetContentRoot(FPaths::EnginePluginsDir() / TEXT("Experimental/Subsonic/Content/Editor/Slate"));
			SetCoreContentRoot(FPaths::EngineContentDir() / TEXT("Slate"));

			static const FVector2f Icon16(16.0f, 16.0f);
			static const FVector2f Icon20(20.0f, 20.0f);
			static const FVector2f Icon40(40.0f, 40.0f);
			static const FVector2f Icon64(64.0f, 64.0f);

			// Subsonic Editor
			{
				Set("SubsonicEventCollection.Color", FColor(156, 0, 255));

				Set("SubsonicEditor.Play", new IMAGE_BRUSH_SVG(TEXT("Icons/play"), Icon40));
				Set("SubsonicEditor.Play.Small", new IMAGE_BRUSH_SVG(TEXT("Icons/play"), Icon20));

				// The play and stop actions' icons, and the shuffle glyph a selector's drop-down shows.
				Set("SubsonicEditor.Speaker", new IMAGE_BRUSH_SVG(TEXT("Icons/speaker"), Icon16));
				Set("SubsonicEditor.Stop.Action", new IMAGE_BRUSH_SVG(TEXT("Icons/stop_action"), Icon16));
				Set("SubsonicEditor.Shuffle", new IMAGE_BRUSH_SVG(TEXT("Icons/shuffle"), Icon16));


				Set("SubsonicEditor.Play.Thumbnail", new IMAGE_BRUSH_SVG(TEXT("Icons/play_thumbnail"), Icon64));
				Set("SubsonicEditor.Play.Thumbnail.Hovered", new IMAGE_BRUSH_SVG(TEXT("Icons/play_thumbnail_hover"), Icon64));

				Set("SubsonicEditor.Play.Active.Valid", new IMAGE_BRUSH_SVG(TEXT("Icons/play_active_valid"), Icon40));
				Set("SubsonicEditor.Play.Active.Warning", new IMAGE_BRUSH_SVG(TEXT("Icons/play_active_warning"), Icon40));
				Set("SubsonicEditor.Play.Inactive.Valid", new IMAGE_BRUSH_SVG(TEXT("Icons/play_inactive_valid"), Icon40));
				Set("SubsonicEditor.Play.Inactive.Warning", new IMAGE_BRUSH_SVG(TEXT("Icons/play_inactive_warning"), Icon40));
				Set("SubsonicEditor.Play.Error", new IMAGE_BRUSH_SVG(TEXT("Icons/play_error"), Icon40));

				Set("SubsonicEditor.Stop", new IMAGE_BRUSH_SVG(TEXT("Icons/stop"), Icon40));

				Set("SubsonicEditor.Stop.Disabled", new IMAGE_BRUSH_SVG(TEXT("Icons/stop_disabled"), Icon40));
				Set("SubsonicEditor.Stop.Active", new IMAGE_BRUSH_SVG(TEXT("Icons/stop_active"), Icon40));
				Set("SubsonicEditor.Stop.Inactive", new IMAGE_BRUSH_SVG(TEXT("Icons/stop_inactive"), Icon40));
				Set("SubsonicEditor.Stop.Thumbnail", new IMAGE_BRUSH_SVG(TEXT("Icons/stop_thumbnail"), Icon64));
				Set("SubsonicEditor.Stop.Thumbnail.Hovered", new IMAGE_BRUSH_SVG(TEXT("Icons/stop_thumbnail_hover"), Icon64));

				Set("SubsonicEditor.SubsonicEventCollection.Icon", new IMAGE_BRUSH_SVG(TEXT("Icons/subsoniceventcollection_icon"), Icon20));
				Set("SubsonicEditor.SubsonicEventCollection.Thumbnail", new IMAGE_BRUSH_SVG(TEXT("Icons/subsoniceventcollection_thumbnail"), Icon20));

				Set("SubsonicEditor.Audition.Small", new IMAGE_BRUSH_SVG(TEXT("Icons/audition_headphones"), Icon20));
				Set("SubsonicEditor.Alert.Triangle", new IMAGE_BRUSH_SVG(TEXT("Icons/alert_triangle"), Icon20));
				Set("SubsonicEditor.Arm.Small", new IMAGE_BRUSH_SVG(TEXT("Icons/arm"), Icon20));
				Set("SubsonicEditor.Sliders", new IMAGE_BRUSH_SVG(TEXT("Icons/sliders"), Icon20));
				Set("SubsonicEditor.Variables", new IMAGE_BRUSH_SVG(TEXT("Icons/variables"), Icon20));

				// The toolbar's Auto-Audition Events drop-down: the stop icon's gray while no event auto-auditions, and the event
				// rows' audition blue while one does.
				Set("SubsonicEditor.Audition.Transport", new IMAGE_BRUSH_SVG(TEXT("Icons/audition_headphones"), Icon40, FLinearColor(FColor(0xC0, 0xC0, 0xC0))));
				Set("SubsonicEditor.Audition.Transport.Active", new IMAGE_BRUSH_SVG(TEXT("Icons/audition_headphones"), Icon40, FLinearColor(FColor(0x4F, 0xC3, 0xF7))));

				Set("SubsonicEditor.Color.Audition", FColor(0x4F, 0xC3, 0xF7));
				Set("SubsonicEditor.Color.Warning", FColor(0xFF, 0xB8, 0x00));

				// Play action inline card accents: a control's default colour. The waveform lane's colours live in
				// FWaveformLaneStyle.
				Set("SubsonicEditor.Color.Accent", FColor(0x4A, 0x90, 0xD9));
			}

			// Card brushes, accent colors, and the shared event/parameter row style.
			{
				Set("SubsonicEventCollection.Card.Header", new FSlateRoundedBoxBrush(FStyleColors::Header, FVector4(5.0f, 5.0f, 0.0f, 0.0f)));
				Set("SubsonicEventCollection.Card.Header.Selected", new FSlateRoundedBoxBrush(FStyleColors::Primary, FVector4(5.0f, 5.0f, 0.0f, 0.0f)));
				Set("SubsonicEventCollection.Card", new FSlateRoundedBoxBrush(FStyleColors::Panel, 6.0f, FStyleColors::Header, 1.0f));
				Set("SubsonicEventCollection.Card.Selected", new FSlateRoundedBoxBrush(FStyleColors::Panel, 6.0f, FStyleColors::Primary, 2.0f));

				// Inherit the engine row style so unset brushes (focus selector, drop indicators) keep their
				// defaults instead of rendering as white boxes, overriding only the backgrounds.
				FTableRowStyle DataRowStyle = FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row");
				DataRowStyle
					.SetSelectorFocusedBrush(FSlateNoResource())
					.SetEvenRowBackgroundBrush(FSlateRoundedBoxBrush(FStyleColors::Recessed, 6.0f))
					.SetOddRowBackgroundBrush(FSlateRoundedBoxBrush(FStyleColors::Recessed, 6.0f))
					.SetEvenRowBackgroundHoveredBrush(FSlateRoundedBoxBrush(FStyleColors::Hover, 6.0f))
					.SetOddRowBackgroundHoveredBrush(FSlateRoundedBoxBrush(FStyleColors::Hover, 6.0f))
					.SetActiveBrush(FSlateRoundedBoxBrush(FStyleColors::Primary, 6.0f))
					.SetActiveHoveredBrush(FSlateRoundedBoxBrush(FStyleColors::Primary, 6.0f))
					.SetInactiveBrush(FSlateRoundedBoxBrush(FStyleColors::Primary, 6.0f))
					.SetInactiveHoveredBrush(FSlateRoundedBoxBrush(FStyleColors::Primary, 6.0f))
					.SetTextColor(FStyleColors::Foreground)
					.SetSelectedTextColor(FStyleColors::White);
				Set("SubsonicEventCollection.DataRow", DataRowStyle);
			}

			// Play action inline card: the card body sits directly under an action row's header, so its
			// top corners stay square where the two meet. FSlateRoundedBoxBrush strokes its outline
			// uniformly; there is no per-edge width, so the body takes a full outline where a divider
			// along its top alone would do.
			{
				Set("SubsonicEventCollection.Card.Body", new FSlateRoundedBoxBrush(FLinearColor(FColor(0x15, 0x15, 0x15)), FVector4(0.0f, 0.0f, 6.0f, 6.0f), FLinearColor(FColor(0x33, 0x33, 0x33)), 1.0f));
				Set("SubsonicEventCollection.SlotCard", new FSlateRoundedBoxBrush(FLinearColor(FColor(0x1C, 0x1C, 0x1C)), 5.0f, FLinearColor(FColor(0x33, 0x33, 0x33)), 1.0f));
				Set("SubsonicEventCollection.SlotCard.DragOver", new FSlateRoundedBoxBrush(FLinearColor(FColor(0x1C, 0x1C, 0x1C)), 5.0f, FStyleColors::Primary, 2.0f));
				Set("SubsonicEventCollection.DropZone.DropTarget", new FSlateRoundedBoxBrush(FLinearColor(FColor(0x4A, 0x90, 0xD9, 0x1A)), 5.0f));
				Set("SubsonicEventCollection.DropZone.Outline", FColor(0x3A, 0x3A, 0x3A));

				// A Selector card's row per wave, outlined brighter while it shows its lane, and the collapsed summary's
				// count of the waves past the first.
				Set("SubsonicEventCollection.WaveRow", new FSlateRoundedBoxBrush(FLinearColor(FColor(0x16, 0x16, 0x16)), 4.0f, FLinearColor(FColor(0x2C, 0x2C, 0x2C)), 1.0f));
				Set("SubsonicEventCollection.WaveRow.Expanded", new FSlateRoundedBoxBrush(FLinearColor(FColor(0x18, 0x18, 0x18)), 4.0f, FLinearColor(FColor(0x3D, 0x4A, 0x56)), 1.0f));
				// Outlines a selector row a dragged wave would replace the wave of.
				Set("SubsonicEventCollection.WaveRow.DragOver", new FSlateRoundedBoxBrush(FLinearColor::Transparent, 4.0f, FStyleColors::Primary, 2.0f));
				Set("SubsonicEventCollection.CountBadge", new FSlateRoundedBoxBrush(FLinearColor(FColor(0x2A, 0x2A, 0x2A)), 3.0f));

				Set("SubsonicEditor.WaveformLane", UE::SoundContainer::Editor::FWaveformLaneStyle());
			}

			// The Play Source row's sound drop-down: an input-styled button opening a panel of entries under a dim
			// header, the chosen entry filled with the selection colour.
			{
				const FLinearColor InputFill = FColor(0x0F, 0x0F, 0x0F);
				const FLinearColor InputBorder = FColor(0x33, 0x33, 0x33);
				const FLinearColor HoveredInputBorder = FColor(0x4A, 0x4A, 0x4A);
				const FButtonStyle SourceButtonStyle = FButtonStyle()
					.SetNormal(FSlateRoundedBoxBrush(InputFill, 4.0f, InputBorder, 1.0f))
					.SetHovered(FSlateRoundedBoxBrush(InputFill, 4.0f, HoveredInputBorder, 1.0f))
					.SetPressed(FSlateRoundedBoxBrush(InputFill, 4.0f, HoveredInputBorder, 1.0f))
					.SetDisabled(FSlateRoundedBoxBrush(InputFill, 4.0f, InputBorder, 1.0f))
					.SetNormalPadding(FMargin(0.0f))
					.SetPressedPadding(FMargin(0.0f));

				// The panel draws its own border, so the menu anchor adds none.
				FComboButtonStyle SourceComboButtonStyle = FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("ComboButton");
				SourceComboButtonStyle
					.SetButtonStyle(SourceButtonStyle)
					.SetMenuBorderBrush(FSlateNoResource())
					.SetMenuBorderPadding(FMargin(0.0f));
				Set("SubsonicEditor.SourceComboButton", SourceComboButtonStyle);

				Set("SubsonicEditor.SourceMenu.Panel", new FSlateRoundedBoxBrush(FLinearColor(FColor(0x1E, 0x1E, 0x1E)), 4.0f, FLinearColor(FColor(0x2A, 0x2A, 0x2A)), 1.0f));
				Set("SubsonicEditor.SourceMenu.Divider", new FSlateColorBrush(FLinearColor(FColor(0x2A, 0x2A, 0x2A))));
				Set("SubsonicEditor.SourceMenu.Hovered", new FSlateColorBrush(FLinearColor(FColor(0x2A, 0x2A, 0x2A))));
				Set("SubsonicEditor.SourceMenu.Selected", new FSlateColorBrush(FLinearColor(FColor(0x26, 0x4F, 0x78))));
				Set("SubsonicEditor.SourceMenu.Icon", FColor(0xC0, 0xC0, 0xC0));
				Set("SubsonicEditor.SourceMenu.Text", FColor(0xB0, 0xB0, 0xB0));
				Set("SubsonicEditor.SourceMenu.TextDim", FColor(0x6A, 0x6A, 0x6A));
			}

			FSlateStyleRegistry::RegisterSlateStyle(*this);
		}

		~FSlateStyle()
		{
			FSlateStyleRegistry::UnRegisterSlateStyle(*this);
		}
	};
} // namespace UE::Subsonic::Editor
