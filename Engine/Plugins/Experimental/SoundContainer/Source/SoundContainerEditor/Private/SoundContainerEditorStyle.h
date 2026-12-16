// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AudioWidgetsStyle.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Misc/Paths.h"
#include "SWaveformLane.h"
#include "Styling/SlateStyleMacros.h"
#include "Styling/SlateStyleRegistry.h"


namespace UE::SoundContainer::Editor
{
	// Registers the "SoundContainerStyle" set on construction and unregisters it on destruction, so its lifetime is the
	// editor module's. Parented to the AudioWidgets style, so any key not set here resolves through that set rather than
	// rendering as a missing-brush placeholder. Its "SoundContainerEditor.*" keys hold the lanes' and knob banks' icons,
	// loaded from Content/Editor/Slate/Icons, and their colors and brushes.
	class FSlateStyle final : public FSlateStyleSet
	{
	public:
		FSlateStyle()
			: FSlateStyleSet("SoundContainerStyle")
		{
			SetParentStyleName(FAudioWidgetsStyle::Get().GetStyleSetName());

			SetContentRoot(FPaths::EnginePluginsDir() / TEXT("Experimental/SoundContainer/Content/Editor/Slate"));
			SetCoreContentRoot(FPaths::EngineContentDir() / TEXT("Slate"));

			static const FVector2f Icon16(16.0f, 16.0f);
			static const FVector2f Icon20(20.0f, 20.0f);

			// A lane's Play button, and the stop square it shows while its wave plays.
			Set("SoundContainerEditor.Play.Small", new IMAGE_BRUSH_SVG(TEXT("Icons/play"), Icon20));
			Set("SoundContainerEditor.Stop.Action", new IMAGE_BRUSH_SVG(TEXT("Icons/stop_action"), Icon16));

			// The engine's loop icon ("Animation.Loop.Enabled"), dimmed and struck through, for a lane's Loop toggle while the
			// container plays once.
			Set("SoundContainerEditor.Loop.Off", new IMAGE_BRUSH_SVG(TEXT("Icons/loop_off"), Icon20));

			// A wave's bars and an arrow out of them, for the button that opens a sound container wave's lane in a window of its
			// own (see FSoundContainerCustomization).
			Set("SoundContainerEditor.LaneEditor", new IMAGE_BRUSH_SVG(TEXT("Icons/lane_editor"), Icon16));

			// A knob's default color, and the one it takes once its value differs from the default. The waveform lane's colors
			// live in FWaveformLaneStyle.
			Set("SoundContainerEditor.Color.Accent", FColor(0x4A, 0x90, 0xD9));
			Set("SoundContainerEditor.Color.Edited", FColor(0xFF, 0xB8, 0x00));

			// The slot a lane window's lane sits in, under the wave's name and length.
			Set("SoundContainerEditor.SlotCard", new FSlateRoundedBoxBrush(FLinearColor(FColor(0x1C, 0x1C, 0x1C)), 5.0f, FLinearColor(FColor(0x33, 0x33, 0x33)), 1.0f));

			Set("SoundContainerEditor.WaveformLane", FWaveformLaneStyle());

			FSlateStyleRegistry::RegisterSlateStyle(*this);
		}

		~FSlateStyle()
		{
			FSlateStyleRegistry::UnRegisterSlateStyle(*this);
		}
	};
} // namespace UE::SoundContainer::Editor
