// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "SoundContainerCardModel.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

#define UE_API SOUNDCONTAINEREDITOR_API

class IPropertyHandle;
class SWidget;
enum class ESoundContainerPlaybackMode : uint8;
struct FSoundContainer;
struct FSoundContainerRules;

namespace UE::SoundContainer::Editor
{
	// How a write of an edit applies (see ISoundContainerEdit::Write).
	enum class ESoundContainerEditStep : uint8
	{
		// The edit's change, as a typed value or a menu entry makes it.
		Final,

		// One step of a drag, which the audition follows. The edit's end sends the last step again as its change.
		Interactive
	};

	/** One undoable edit of a sound container, open from its construction until its destruction commits it. */
	class ISoundContainerEdit
	{
	public:
		virtual ~ISoundContainerEdit() = default;

		// Runs WriteSounds on each container the edit writes, a host's own or the one each object a details panel shows
		// holds, with that container's view, which an edit weighs the container's own window and bindings with. Then
		// applies what it wrote as Step says. False, running nothing, when the edit can write none.
		virtual bool Write(TFunctionRef<void(FSoundContainer& Sounds, const CardModel::FContainerView& View)> WriteSounds, ESoundContainerEditStep Step) = 0;
	};

	/**
	 * What a sound container's knob banks and lanes edit through (see SSoundContainerKnobBank and
	 * SSoundContainerLane): the container, read through its view, and how an edit of it opens. A host's source, such as
	 * the card of an editor that keeps containers in UStructs of its own, edits its container and can offer its bindings on
	 * the knobs, lane boxes and lanes. A details panel's source (FPropertySoundContainerSource) edits a property's container,
	 * which takes no binding.
	 *
	 * Each knob edit below is one undoable edit, which weighs every container the source edits on its own (see
	 * ForEachContainerView): it writes nothing while none would change, and keeps each within its own window. A drag of a knob,
	 * or of a lane's bar or box, is one edit from its first change to its release, which the source holds open, so the drag
	 * stays one undo entry, and destroying the source mid-drag commits it.
	 */
	class UE_INTERNAL FSoundContainerEditSource
	{
	public:
		virtual ~FSoundContainerEditSource() = default;

		// The container's view, resolved again on each call, as the widgets outlive the memory they were built over.
		// Unset while the container resolves nothing. A details panel's source resolves the first object's, which the widgets
		// show.
		virtual TOptional<CardModel::FContainerView> FindContainerView() const = 0;

		// Runs Visit on the view of each container the source edits, which an edit checks before it writes: by default
		// the one FindContainerView resolves, and for a details panel's source the one each object it shows holds.
		UE_API virtual void ForEachContainerView(TFunctionRef<void(const CardModel::FContainerView& View)> Visit) const;

		// Whether nothing may write the container, as on a host's read-only row.
		virtual bool IsReadOnly() const = 0;

		// Opens one undoable edit that Description names. Null while nothing can write the container.
		[[nodiscard]] virtual TUniquePtr<ISoundContainerEdit> BeginEdit(const FText& Description) const = 0;

		// Sets the container's playback mode in one edit, as its Loop toggle does. The mode already set writes nothing, nor does
		// a container without one (see CardModel::GetPlaybackMode), or one a binding supplies whole.
		UE_API virtual void SetPlaybackMode(ESoundContainerPlaybackMode Mode) const;

		// What a knob's tooltip says in place of its value's description while IsReadOnly. Empty keeps the description.
		UE_API virtual FText GetReadOnlyToolTip() const;

		// What a binding drives a knob's value with, said first in the knob's tooltip: a binding of the value's own, or one on
		// what holds the value, such as its entry or the container. Empty while none does, as always for a container that takes
		// no binding.
		UE_API virtual FText DescribeKnobBinding(const CardModel::FKnobTarget& Target) const;

		// The parameter a binding of the value's own drives it with, which a lane box shows in place of its value. None while
		// the value has no binding of its own.
		UE_API virtual FName FindKnobBinding(const CardModel::FKnobTarget& Target) const;

		// Whether the value can take a binding, or change or lose the one it has.
		UE_API virtual bool CanBindKnob(const CardModel::FKnobTarget& Target) const;

		// Why a lane box's bind button takes no press while its value can take a binding: no parameter could drive the value.
		// Empty otherwise.
		UE_API virtual FText FindKnobBindBlockedReason(const CardModel::FKnobTarget& Target) const;

		// The bind button over a knob's top right, shown while IsHoverSpaceHovered says the knob's column is hovered. Null for
		// a knob with no bind button.
		UE_API virtual TSharedPtr<SWidget> MakeKnobBindButton(const CardModel::FKnobTarget& Target, TFunction<bool()> IsHoverSpaceHovered) const;

		// The binding menu of the value, which a lane box's bind button opens. Null while the value takes no binding.
		UE_API virtual TSharedPtr<SWidget> MakeKnobBindingMenu(const CardModel::FKnobTarget& Target) const;

		// The bind button of the wave of the entry at EntryIndex, before a lane's Browse To button, shown while IsLaneHovered
		// says the lane is hovered. Null for a lane with no bind button.
		UE_API virtual TSharedPtr<SWidget> MakeWaveBindButton(int32 EntryIndex, TFunction<bool()> IsLaneHovered) const;

		// False while nothing may write, for a value the container's settings leave out (see CardModel::IsKnobApplied),
		// while a binding drives the knob's value, and while a binding of its own supplies the wave of its entry, which holds the
		// entry's values at their defaults.
		UE_API bool CanEditKnob(const CardModel::FKnobTarget& Target) const;

		// Whether the knob's randomizing takes an edit, turning it on or off or setting its offset from the readout or an Alt
		// drag: while something may write, for a knob that can randomize and a value the container's settings apply, while no
		// binding drives the whole container, which then supplies every value with its randomizing, nor the wave of the knob's
		// entry, which holds the entry's values at their defaults. A binding on the value itself leaves its randomizing to
		// edit, as each play moves the bound value by the offset.
		UE_API bool CanEditKnobRandomization(const CardModel::FKnobTarget& Target) const;

		// Returns the knob's value to its default, as SetKnobValue sets it, and the randomizing of a value that can randomize
		// to its own default, off with no random offset, in one edit, as Ctrl+click and Reset to Default do. A value the knob
		// cannot edit keeps it, randomizing that takes no edit stays, and a knob at its defaults writes nothing.
		UE_API void ResetKnob(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec) const;

		// Sets the random offset of the knob's value, floored at zero, in one edit, a value a binding drives included. Nothing
		// while the value does not randomize, or for an offset the knob already holds.
		UE_API void SetKnobRandomOffset(const CardModel::FKnobTarget& Target, float Offset) const;

		// Turns randomizing of the knob's value on or off in one edit. Turning it off sets the offset back to zero, as a play
		// reads only the offset. Nothing while the randomizing takes no edit, or for the state it is in already.
		UE_API void SetKnobRandomized(const CardModel::FKnobTarget& Target, bool bRandomize) const;

		// Sets the knob's value to CardModel::ClampKnobValue(Spec, Value), kept within the entry's window
		// (CardModel::ClampKnobToWindow), in one edit. Spec is Target's knob's. A bound value, or a value the knob
		// already holds, writes nothing.
		UE_API void SetKnobValue(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec, float Value) const;

		// Writes one step of a drag of the knob's value, kept as SetKnobValue keeps it, opening the drag's edit on its first
		// change, so a press that moves nothing leaves no undo entry.
		UE_API void DragKnobValue(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec, float Value);

		// Starts a drag that sets the knob's random offset rather than its value, as an Alt drag of a knob does, until EndDrag.
		// Starts none for a value whose randomizing takes no edit, nor for a bypassed filter, which a play leaves bypassed, nor
		// while another drag is underway. True while an offset drag is underway after the call.
		UE_API bool BeginKnobOffsetDrag(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec);

		// Writes one step of an offset drag (see BeginKnobOffsetDrag): the top of the span a play picks within follows the drag
		// from where it stood as the drag began, setting the offset, and randomizing turns on, in the drag's one edit.
		// ArcPosition is the knob's, 0 at the start of its arc and 1 at its end.
		UE_API void DragKnobOffset(const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec, float ArcPosition);

		// The knob's value as the drag's edit opened, or its value now before any drag's edit is open, which a lane drag of a
		// level above the knob's range falls from.
		UE_API float GetDragStartValue(const CardModel::FKnobTarget& Target) const;

		// Ends the drag underway, committing its edit.
		UE_API void EndDrag();

		// Whether a drag's edit is open: from the drag's first change to its release.
		UE_API bool IsDragging() const;

		// Whether an offset drag is underway (see BeginKnobOffsetDrag).
		UE_API bool IsDraggingKnobOffset() const;

	private:
		// As CanEditKnob and CanEditKnobRandomization, for the container of View.
		bool CanEditKnobOf(const CardModel::FContainerView& View, const CardModel::FKnobTarget& Target) const;
		bool CanEditKnobRandomizationOf(const CardModel::FContainerView& View, const CardModel::FKnobTarget& Target) const;

		TUniquePtr<ISoundContainerEdit> PendingDragEdit;

		// The dragged value as PendingDragEdit opened.
		float PendingDragStartValue = 0.0f;

		// Where the top of the span and the drag stood as an offset drag began, in arc positions.
		struct FPendingOffsetDrag
		{
			float UpperArcAtPress = 0.0f;
			float DragArcAtPress = 0.0f;
		};
		TOptional<FPendingOffsetDrag> PendingOffsetDrag;
	};

	/**
	 * The source of an FSoundContainer a details panel shows (see FSoundContainerCustomization). The widgets show the first
	 * object's container, and each edit writes the container each object holds, as the panel's own rows do: it works on a
	 * copy of each and sets each object's own value through the handle (IPropertyHandle::SetPerObjectValues), so the owners
	 * hear of it, an undo restores it, and a change to a Blueprint default reaches the instances that kept the old one. A
	 * drag's steps go out as Interactive changes, so whatever follows the property's changes, such as an audition, follows them.
	 * The container takes no binding, and plays under the rules registered for the UStruct that holds it (see GetRules).
	 */
	class UE_INTERNAL FPropertySoundContainerSource final : public FSoundContainerEditSource
	{
	public:
		UE_API explicit FPropertySoundContainerSource(const TSharedRef<IPropertyHandle>& InPropertyHandle);

		// FSoundContainerEditSource
		UE_API virtual TOptional<CardModel::FContainerView> FindContainerView() const override;
		UE_API virtual void ForEachContainerView(TFunctionRef<void(const CardModel::FContainerView& View)> Visit) const override;
		UE_API virtual bool IsReadOnly() const override;
		UE_API virtual TUniquePtr<ISoundContainerEdit> BeginEdit(const FText& Description) const override;

		// The container each object the panel shows holds. Empty once the handle no longer resolves, as after the panel
		// rebuilds its rows.
		UE_API TArray<FSoundContainer*> GetContainers() const;

		// The rules of the containers the handle holds: those registered for the nearest UStruct around the property that has
		// a registration for the path from it to the container (see FindRules), else the default rules. Each UStruct asked is
		// the one that declares the next property outward, so a UStruct that only inherits that property is never asked,
		// and a registration of its own does not apply here.
		UE_API const FSoundContainerRules& GetRules() const;

		const TSharedRef<IPropertyHandle>& GetPropertyHandle() const
		{
			return PropertyHandle;
		}

	private:
		TSharedRef<IPropertyHandle> PropertyHandle;
	};
} // namespace UE::SoundContainer::Editor

#undef UE_API
