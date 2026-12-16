// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "IPropertyTypeCustomization.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Templates/SharedPointer.h"

class FAssetThumbnailPool;
class FDetailWidgetRow;
class IDetailChildrenBuilder;
class IPropertyHandle;
class IPropertyUtilities;
class SWidget;
class UScriptStruct;
class USoundWave;
struct FAssetData;

namespace UE::SoundContainer::Editor
{
	class FPropertySoundContainerSource;
	class FSoundContainerEditSource;
	enum class ESoundContainerKnobBank : uint8;

	/**
	 * Lays out an FSoundContainer wherever a details panel shows one whole, as a parameter's value or a Blueprint variable,
	 * to look like the card a host lays a container out on with the same widgets (see SSoundContainerKnobBank): its banks of
	 * knobs for the level, pitch and filters, but no lane, which is too large for a details panel. The rows follow the mode:
	 * - Single mode: Mode, Playback Mode, a Sound picker of exact SoundWaves with a lane button, the bank of the level,
	 *   pitch and filters Single mode plays with, and Load Behavior.
	 * - A selector: Mode, Playback Mode, the bank of the level, pitch and filters every wave shares, then the Waves: a group
	 *   per entry headed by its wave picker and lane button, holding the bank of the wave's own level, pitch and filters, and
	 *   Load Behavior.
	 * A wave's window, fades and release are times in the wave, so they show only on its lane, beside the wave: the lane
	 * button opens the lane with every value of the wave in a window of its own (see OpenLaneDialog). With containers of both
	 * kinds of mode selected, or selectors of different lengths or waves, only Mode, Playback Mode and Load Behavior show.
	 *
	 * Every edit goes through an FPropertySoundContainerSource, each one undoable, under the rules registered for the UStruct
	 * that holds the container, or the default rules (see FPropertySoundContainerSource::GetRules): a mode change conforms the
	 * entries, and a wave picked in place of another scales its entry's window, fades and release to its length. A host that
	 * lays a container out itself, as on a card of its own, can register a customization of the UStruct that holds it.
	 */
	class FSoundContainerCustomization : public IPropertyTypeCustomization
	{
	public:
		static TSharedRef<IPropertyTypeCustomization> MakeInstance();

		// IPropertyTypeCustomization
		virtual void CustomizeHeader(TSharedRef<IPropertyHandle> PropertyHandle, FDetailWidgetRow& HeaderRow, IPropertyTypeCustomizationUtils& Utils) override;
		virtual void CustomizeChildren(TSharedRef<IPropertyHandle> PropertyHandle, IDetailChildrenBuilder& ChildBuilder, IPropertyTypeCustomizationUtils& Utils) override;

		// Gives every container Source holds a new mode of ModeType, a concrete FSoundContainerMode subtype, in one edit (see
		// CardModel::SwitchMode). Writes nothing while every one has a mode of that type already, nor, with an
		// ensure, for an abstract type.
		static void SetMode(const FPropertySoundContainerSource& Source, const UScriptStruct& ModeType);

		// Makes Sound the one wave of every container Source holds, in Single mode, in one edit (see
		// CardModel::ApplySound). Null empties the one entry and keeps it. A wave the container does not hold (see
		// UE::SoundContainer::CanHoldWave), or the one every container holds already, writes nothing.
		static void SetSound(const FPropertySoundContainerSource& Source, USoundWave* Sound);

		// Puts Wave in place of the wave of the entry at EntryIndex of every container Source holds, in one edit (see
		// CardModel::WriteEntryWave). Null empties the entry. A wave the container does not hold, or the one every entry
		// holds already, writes nothing.
		static void SetEntryWave(const FPropertySoundContainerSource& Source, int32 EntryIndex, USoundWave* Wave);

	private:
		// Opens the lane of the entry at EntryIndex beside its bank of knobs, every value Single mode plays with or
		// every value of a selector wave's own, window, fades and release included, in a window titled with the
		// property's and the wave's names. The lane holds the Loop toggle in every mode, and the space bar plays and
		// stops its wave while the window has the keyboard focus. The window is a child of ParentWidget's, as a color
		// picker is: it stays above that window while the panel beside it is in use, and a modal opened later shows
		// above it. The editor shows one at a time, so another entry's lane takes the place of the one open. Its knobs
		// and lane edit through the source as the user works, each drag or typed value one undoable edit. The window
		// closes with its Close button, and by itself once its container goes from the panel, as when the panel closes
		// or shows other objects; when the panel lays the same container out again, as after an undo, the new layout
		// takes the window over (see TakeOverLaneDialog). Nothing for an entry with no exact wave, which has no lane.
		void OpenLaneDialog(int32 EntryIndex, const TSharedPtr<SWidget>& ParentWidget);

		// Shows the open lane window's entry through this layout's source when the window shows this property of this panel,
		// as when the panel lays it out again after an undo or a mode change, so the window follows the edit rather than close
		// with the rows it came with. Closes it when the entry no longer holds an exact wave.
		void TakeOverLaneDialog();

		void AddSoundRows(IDetailChildrenBuilder& ChildBuilder);
		void AddSelectorRows(IDetailChildrenBuilder& ChildBuilder);

		// One selector entry of the Waves array: a group headed by its wave picker, holding the bank of the wave's own values.
		void OnGenerateWaveEntry(TSharedRef<IPropertyHandle> EntryHandle, int32 Index, IDetailChildrenBuilder& ChildBuilder);

		// Fills Row with a bank of knobs, named Name.
		void FillBankRow(FDetailWidgetRow& Row, const FText& Name, const FText& ToolTip, ESoundContainerKnobBank Bank, int32 EntryIndex);

		// The lane button, a wave and an arrow out of it, that opens the lane of the entry at EntryIndex (see OpenLaneDialog),
		// enabled while the entry holds an exact wave.
		TSharedRef<SWidget> MakeLaneButton(int32 EntryIndex);

		TSharedRef<SWidget> MakeModeMenu();

		// The header's summary: Single mode's wave, or a selector's rule and its count of waves.
		FText GetSummaryText() const;

		FText GetModeText() const;
		FString GetSoundPath() const;
		FString GetEntryWavePath(int32 EntryIndex) const;

		bool IsEditable() const;

		void OnSoundPicked(const FAssetData& Asset);
		void OnEntryWavePicked(const FAssetData& Asset, int32 EntryIndex);

		// The rows follow the mode and the waves as they stood when built, so an edit of either rebuilds them.
		void RequestRefresh() const;

		TSharedPtr<IPropertyHandle> StructPropertyHandle;

		// The container's entries, FSoundContainer::SoundData, which a selector's Waves rows lay out.
		TSharedPtr<IPropertyHandle> SoundDataHandle;

		TSharedPtr<FPropertySoundContainerSource> Source;
		TWeakPtr<IPropertyUtilities> PropertyUtilitiesWeak;
		TSharedPtr<FAssetThumbnailPool> ThumbnailPool;
	};
} // namespace UE::SoundContainer::Editor
