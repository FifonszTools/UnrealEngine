// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Math/Color.h"
#include "Math/Vector2D.h"
#include "Misc/Attribute.h"
#include "SoundContainerCardModel.h"
#include "SWaveformLane.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Types/WidgetActiveTimerDelegate.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

#define UE_API SOUNDCONTAINEREDITOR_API

class FActiveTimerHandle;
class SWidget;
class USoundWave;
struct FAssetData;
struct FSlateBrush;

namespace UE::SoundContainer::Editor
{
	class FSoundContainerEditSource;
	class ISoundContainerPreview;

	namespace SoundContainerWidgets
	{
		// Where a Loop toggle sits: in a full lane's top right corner, for Single mode's one wave, or at the top right
		// of a selector's shared knobs, as every wave of a selector shares the container's playback mode. The lane
		// dialog shows no shared knobs, so its lane holds the toggle in every mode.
		enum class ELoopTogglePlace : uint8
		{
			Lane,
			SharedKnobs,
			LaneDialog
		};
	} // namespace SoundContainerWidgets

	// Which values a bank of knobs shows (see SSoundContainerKnobBank).
	enum class ESoundContainerKnobBank : uint8
	{
		// Single mode's: the shared level, pitch and filters, and the one entry's window, fades and release, three by
		// three.
		Single,

		// A selector's, beside its waves: the shared level, pitch and filters, two by two. A details panel shows it in
		// Single mode too, leaving the one entry's window, fades and release to its lane.
		Shared,

		// Every value of one entry.
		Entry,

		// One entry's own level, pitch and filters, which stack on the shared ones, two by two: an entry's values in a details
		// panel, which leaves its window, fades and release to its lane.
		EntryLevels
	};

	/**
	 * A bank of knobs over a sound container's playback values (see ESoundContainerKnobBank), which a host's card, the
	 * container's details (see FSoundContainerCustomization) and its lane dialog share. Each knob reads its value every frame
	 * and writes it through the source, a drag as one undo entry. Its readout under the caption takes a typed value, clamped to
	 * the knob's bounds (see CardModel::ClampKnobToBounds).
	 *
	 * Any knob's right-click menu turns randomizing on (see CardModel::CanRandomizeKnob): the knob then draws the span
	 * a play picks the value within as a band as thick as its arc, outside it, and shows the random offset under its readout,
	 * typed into as the readout is, both in the default text color. The offset's line is kept while the value does not
	 * randomize, so the bank keeps its height. An Alt drag of the knob sets only the offset, the band's end following the
	 * mouse, and a Ctrl+click, as Reset to Default, stops randomizing as it resets the value.
	 *
	 * Where the source offers bindings, as a host's card's can, each knob has a bind button over its top right, shown while
	 * the knob or its readouts are hovered. A bound knob shows the parameter's default in the desaturated binding blue a lane
	 * draws a bound wave in, and its tooltip names the parameter. It takes no edit of its value, nor typing into its readout,
	 * but still randomizes.
	 *
	 * A value the container's rules never apply (see CardModel::IsKnobAppliedByRules) has no knob, and one its
	 * settings leave out, as a loop leaves out its window's fade out, is grayed out.
	 */
	class UE_INTERNAL SSoundContainerKnobBank : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SSoundContainerKnobBank)
			: _Bank(ESoundContainerKnobBank::Single)
			, _EntryIndex(INDEX_NONE)
		{ }
			SLATE_ARGUMENT(ESoundContainerKnobBank, Bank)

			// The entry an Entry or EntryLevels bank shows. The other banks ignore it.
			SLATE_ARGUMENT(int32, EntryIndex)
		SLATE_END_ARGS()

		UE_API void Construct(const FArguments& InArgs, const TSharedRef<FSoundContainerEditSource>& InSource);

		UE_API virtual ~SSoundContainerKnobBank() override;

	private:
		// A knob for the value Target names, with the source's bind button, and while the value randomizes, the band a play
		// picks within and the random offset under it (BuildKnobRandomOffset).
		TSharedRef<SWidget> BuildKnob(const CardModel::FKnobTarget& Target);
		TSharedRef<SWidget> BuildKnobRandomOffset(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec);

		TSharedPtr<FSoundContainerEditSource> Source;

		// Whether one of the bank's knobs drags, from its first change to its release.
		bool bHasDrag = false;
	};

	/**
	 * The full lane of one entry's wave, which a host's card and the sound container's lane dialog share. It draws the wave
	 * and the entry's window, fades and level, whose bars and boxes drag as the knobs turn (see SWaveformLane), and in its top
	 * right the source's bind button for the wave, a Play button, a Browse To button and the Loop toggle where it belongs (see
	 * SoundContainerWidgets::MakeLoopToggle). A bar or a box of a value the container leaves out neither drags nor binds. A
	 * binding of the wave's own holds the entry's values at their defaults, so the lane then draws no envelope, bars or boxes.
	 *
	 * The Play button plays the wave, with the container's values and the wave's own, through the preview registered as the
	 * lane is built (see FindPreview); with none registered, the lane has no Play button. It shows only while the lane
	 * is hovered, with the event row's play icon at the event row's size, and stays in view with a stop square of that size
	 * while the wave plays. Edits reach the playing wave, and the lane stops it if it goes first.
	 */
	class UE_INTERNAL SSoundContainerLane : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SSoundContainerLane)
			: _EntryIndex(0)
			, _Height(76.0f)
			, _LoopTogglePlace(SoundContainerWidgets::ELoopTogglePlace::Lane)
		{ }
			SLATE_ARGUMENT(int32, EntryIndex)

			// The lane's desired height. A taller slot stretches it.
			SLATE_ARGUMENT(float, Height)

			// Lane, as a host's card places the Loop toggle, or LaneDialog, whose lane holds it in every mode.
			SLATE_ARGUMENT(SoundContainerWidgets::ELoopTogglePlace, LoopTogglePlace)
		SLATE_END_ARGS()

		// Wave is the entry's, which the lane draws the peaks of as they stand now.
		UE_API void Construct(const FArguments& InArgs, const TSharedRef<FSoundContainerEditSource>& InSource, const USoundWave& Wave);

		UE_API virtual ~SSoundContainerLane() override;

		// Plays the wave, or stops it while it plays, as the Play button does. Nothing without a Play button.
		UE_API void TogglePreview();

		// Whether the lane has a Play button: only when a preview was registered as it was built.
		UE_API bool HasPlayButton() const;

	private:
		void OnHandleBindRequested(EWaveformLaneHandle Handle, const FVector2D& ScreenPosition);

		// Bound by shared pointer: the lane reports a drag's end from its own destructor, which runs after this widget's
		// members are gone.
		void OnHandleDragEnded();
		void OnHandleDragged(EWaveformLaneHandle Handle, float Value);

		// The Play button, which shows Play while IsLaneHovered returns true, and Stop while the wave plays.
		TSharedRef<SWidget> MakePreviewButton(TFunction<bool()> IsLaneHovered);
		const FSlateBrush* GetPreviewButtonImage() const;
		FText GetPreviewButtonToolTip() const;
		FReply OnPreviewButtonClicked();
		bool IsPreviewPlaying() const;

		// While the preview plays, sends it the container as it stands, so it follows the knobs and the bars as they move.
		EActiveTimerReturnType UpdatePreview(double CurrentTime, float DeltaTime);

		TSharedPtr<FSoundContainerEditSource> Source;
		int32 EntryIndex = 0;

		// Whether one of the lane's bars or boxes drags, from its first change to its release.
		bool bHasDrag = false;

		// The preview the lane plays through, registered as the lane was built; null without a Play button.
		TSharedPtr<ISoundContainerPreview> Preview;

		// The preview the lane last played, and the timer that updates it while it plays.
		int32 PreviewId = INDEX_NONE;
		TSharedPtr<FActiveTimerHandle> PreviewTimer;
	};

	// The pieces of a sound container's editors that a host's card, the lanes and the container's details share.
	namespace SoundContainerWidgets
	{
		// Lets drags on a lane's bars and boxes edit them, and its boxes bind. Default-constructed, the lane is read-only.
		struct FLaneHandleEditing
		{
			FIsWaveformLaneHandleBindable CanBindHandle;
			FGetWaveformLaneHandleLabel GetHandleLabel;
			FIsWaveformLaneHandleBound IsHandleBound;
			FIsWaveformLaneHandleEditable IsHandleEditable;
			FOnWaveformLaneHandleBindRequested OnHandleBindRequested;
			FGetWaveformLaneHandleLabel GetHandleBindBlockedReason;
			FSimpleDelegate OnHandleDragEnded;
			FOnWaveformLaneHandleDragged OnHandleDragged;
		};

		// A lane of Wave. A full lane shows its axis labels, envelope outline and boxes; a mini lane, as a collapsed summary's
		// or a selector row's, is too small for any of them. Draws in the binding color while IsWaveBound says a binding
		// supplies the wave, and nothing while the SoundContainer style set is missing.
		UE_INTERNAL UE_API TSharedRef<SWidget> MakeLane(const USoundWave& Wave, float Height, bool bIsFullLane, const TAttribute<FWaveformLaneEnvelope>& Envelope, const FLaneHandleEditing& HandleEditing = FLaneHandleEditing(), const TAttribute<bool>& IsWaveBound = false, bool bShowEnvelope = true);

		// The envelope of the entry at EntryIndex as the container plays it (see CardModel::MakeCardLaneEnvelope),
		// read again each frame, so a lane follows the knobs and the Details panel alike.
		UE_INTERNAL UE_API TAttribute<FWaveformLaneEnvelope> MakeLaneEnvelopeAttribute(const TSharedRef<FSoundContainerEditSource>& Source, int32 EntryIndex);

		// Whether a binding supplies the wave of the entry at EntryIndex, on the wave or anything that holds it, read again each
		// frame, so a lane draws in the binding color while one does.
		UE_INTERNAL UE_API TAttribute<bool> MakeWaveBoundAttribute(const TSharedRef<FSoundContainerEditSource>& Source, int32 EntryIndex);

		// The Loop toggle at Place, filled while the container loops and struck through while it plays once, which sets
		// its playback mode through the source (see FSoundContainerEditSource::SetPlaybackMode). Collapsed for a
		// container without one, and where its mode puts the toggle elsewhere: in a card lane of a selector, and over
		// Single mode's knobs. Disabled while nothing may write, and while a binding supplies the whole container, its
		// playback mode included.
		UE_INTERNAL UE_API TSharedRef<SWidget> MakeLoopToggle(const TSharedRef<FSoundContainerEditSource>& Source, ELoopTogglePlace Place);

		// Finds Wave by its path, so it still finds it once the wave is unloaded, in the Content Browser last used, as the
		// editor's own Browse To picks it: the drawer too, from the lane window, over the window that holds its panel.
		// Disabled with no wave, as a binding whose default leaves it empty.
		UE_INTERNAL UE_API TSharedRef<SWidget> MakeBrowseToWaveButton(const USoundWave* Wave);

		// The lanes' style, whose binding button the knobs' matches.
		UE_INTERNAL UE_API const FWaveformLaneStyle& GetLaneStyle();

		// The binding blue, desaturated, as a lane draws a wave a binding supplies (see SWaveformLane's IsWaveBound).
		UE_INTERNAL UE_API FLinearColor GetBoundWaveColor();

		// Whether the cursor is over Widget while it is hovered. A widget can stay marked hovered after a menu it opened takes
		// the mouse and closes, so the bind buttons that show on hover check where the cursor is too. The cursor is in desktop
		// space, as is only the tick space geometry: the paint space one is in its window's space, so it matches the cursor
		// only in a window whose origin is the desktop's.
		UE_INTERNAL UE_API bool IsUnderCursor(const TSharedPtr<SWidget>& Widget);

		// Wave's name, read live, so an asset rename shows without a rebuild; "None" without a wave.
		UE_INTERNAL UE_API TAttribute<FText> MakeWaveNameText(const USoundWave* Wave);

		// Wave's length and channels: "1.25 s, Stereo".
		UE_INTERNAL UE_API FText FormatWaveInfo(const USoundWave& Wave);

		// The pickers list USoundWave and its subclasses, of which a container holds only exact USoundWaves (see
		// CardModel::IsWaveAsset), so they filter out the rest.
		UE_INTERNAL UE_API bool ShouldFilterWaveAsset(const FAssetData& Asset);
	} // namespace SoundContainerWidgets
} // namespace UE::SoundContainer::Editor

#undef UE_API
