// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AudioDefines.h"
#include "Containers/Map.h"
#include "Delegates/Delegate.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicHandles.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/Views/STableRow.h"

class FDragDropEvent;
class FScopedTransaction;
class SWidget;
class UScriptStruct;


namespace UE::Subsonic::Editor
{
	// Resolves an action by handle from the effective event set, so inherited action rows can
	// display their type and info (the definition's FindAction is local-only).
	const Core::FSubsonicEventActionDefinition* FindEffectiveAction(const USubsonicEventCollection& Collection, const Core::FActionHandle& ActionHandle);

	// What an event view edit changed, which decides how much of the collection and the editor follow it.
	enum class EActionEventViewMutation : uint8
	{
		// Mid-gesture write (a knob drag): pushed to audition only; the gesture's end commits it. Fired
		// directly through OnMutated from inside a held-open FScopedActionEdit, never as a scope's own.
		Interactive,

		// Committed value write: parameters rebind and loaded descendants re-materialize.
		Value,

		// Changed what the action's rows are built from (a parameter entry added or removed, the Sound,
		// an array element): stale bindings are pruned too, and the rows rebuild.
		Structural
	};

	DECLARE_DELEGATE_TwoParams(FOnActionEventViewMutated, const Core::FActionHandle& /* ActionHandle */, EActionEventViewMutation /* Mutation */);
	DECLARE_DELEGATE_RetVal(::Audio::FDeviceId, FOnGetAuditionDeviceId);
	DECLARE_DELEGATE_RetVal(bool, FOnConfirmBindingEdit);

	/**
	 * Everything an event view customization needs to read and edit one action row. Copied by value into
	 * widgets; the action is re-resolved on every read because rows outlive the storage they were built
	 * over (any collection edit may reallocate the action array).
	 */
	struct FActionEventViewContext
	{
		Core::FActionHandle ActionHandle;

		// Set on inherited rows: the body renders, but nothing may write.
		bool bIsReadOnly = false;

		TWeakObjectPtr<USubsonicEventCollection> Collection;

		// Fired by FScopedActionEdit when its transaction closes, and directly by a widget for each
		// Interactive write it makes inside an edit it holds open.
		FOnActionEventViewMutated OnMutated;

		// Asks the owner to regenerate its rows on the next tick.
		FSimpleDelegate OnRequestRefresh;

		// Asks the owner to select this action's row so the Inspector follows the card. Call it from a
		// click or a press, never per value change: selecting refreshes the Inspector synchronously.
		FSimpleDelegate OnRequestSelectRow;

		// The audio device the editor auditions on, or INDEX_NONE while it has none.
		FOnGetAuditionDeviceId OnGetAuditionDeviceId;

		// Asks for a name the action uses but has none for, on its row. Declining undoes the last edit.
		FSimpleDelegate OnRequestName;

		// Asked before a widget adds, changes or removes one of the action's bindings; false cancels the edit. Unbound, the
		// edit goes ahead.
		FOnConfirmBindingEdit OnConfirmBindingEdit;

		// Resolves from the effective set, so inherited rows read their ancestor's action. Null when the
		// handle resolves nothing or the action is not an ActionType.
		template <typename ActionType>
		const ActionType* FindAction() const
		{
			if (const USubsonicEventCollection* ResolvedCollection = Collection.Get())
			{
				if (const Core::FSubsonicEventActionDefinition* Definition = FindEffectiveAction(*ResolvedCollection, ActionHandle))
				{
					return Definition->GetAction().template GetPtr<ActionType>();
				}
			}

			return nullptr;
		}

		// The action, whatever its type, resolved as FindAction resolves it. Null when the handle resolves nothing.
		const TInstancedStruct<Core::FSubsonicEventActionBase>* FindActionStruct() const
		{
			if (const USubsonicEventCollection* ResolvedCollection = Collection.Get())
			{
				if (const Core::FSubsonicEventActionDefinition* Definition = FindEffectiveAction(*ResolvedCollection, ActionHandle))
				{
					return &Definition->GetAction();
				}
			}

			return nullptr;
		}
	};

	/**
	 * RAII edit of one action row. Resolves the local action before opening the transaction, so a stale
	 * handle or a read-only context opens nothing and fires nothing. Otherwise the transaction stays open
	 * for the scope's lifetime and OnMutated fires from the destructor, inside the transaction, so the
	 * rebinding the mutation policy performs lands in the same undo entry as the write. The mutation is
	 * Value or Structural, since a recorded transaction must commit; Interactive ensures and becomes Value.
	 */
	class FScopedActionEdit
	{
	public:
		UE_NONCOPYABLE(FScopedActionEdit);

		FScopedActionEdit(const FActionEventViewContext& InContext, const FText& Description, EActionEventViewMutation InMutation);
		~FScopedActionEdit();

		// Local (never inherited) action, re-resolved per call. Null when the scope opened no transaction
		// or the action is not an ActionType.
		template <typename ActionType>
		ActionType* GetMutableAction()
		{
			return static_cast<ActionType*>(GetMutableActionBase(*ActionType::StaticStruct()));
		}

		// Whether a transaction is open, i.e. whether a write through this scope will land.
		bool IsValid() const;

		// As GetMutableAction, for an action whose type is ActionStruct or one of its subtypes, for a caller that cannot
		// name the type.
		Core::FSubsonicEventActionBase* GetMutableActionBase(const UScriptStruct& ActionStruct);

	private:
		FActionEventViewContext Context;
		EActionEventViewMutation Mutation;
		TUniquePtr<FScopedTransaction> Transaction;
	};

	/**
	 * Inline Event Tree view for one action type: a body under the action row, plus optional header
	 * content. Widgets read the action through the context each frame and write through
	 * FScopedActionEdit. One instance serves one row for the lifetime of that row's handle, so it may
	 * hold per-row state that must survive a drag-over but not a rebuild.
	 */
	class ISubsonicActionEventViewCustomization
	{
	public:
		virtual ~ISubsonicActionEventViewCustomization() = default;

		// Header drop, reached only for operations other than an action reorder. A Handled reply also
		// expands the body.
		virtual FReply AcceptRowDrop(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context);

		virtual TSharedRef<SWidget> BuildBody(const FActionEventViewContext& Context) = 0;

		// Shown in the header in place of the body while the body is collapsed.
		virtual TSharedRef<SWidget> BuildCollapsedSummary(const FActionEventViewContext& Context);

		// Shown in the header right after the action's type, before its handle members, whenever the view is active.
		virtual TSharedRef<SWidget> BuildRowPrefix(const FActionEventViewContext& Context);

		// Shown in the header after the action's display info whenever the view is active.
		virtual TSharedRef<SWidget> BuildRowExtension(const FActionEventViewContext& Context);

		// Unset draws no drop indicator and leaves the drop to the row.
		virtual TOptional<EItemDropZone> CanAcceptRowDrop(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context) const;

		// Why the row refuses a drag that CanAcceptRowDrop leaves unset, which the row shows on the drag while it is over
		// the row, or empty to show nothing.
		virtual FText GetRowDropRefusal(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context) const;

		// Whether the available view shows a body for the action as it stands; evaluated per frame. While it does
		// not, the row keeps its header content and View menu but has no chevron, body or collapsed summary.
		virtual bool HasBody(const FActionEventViewContext& Context) const;

		// Whether the row still shows the action's display info while the view is active.
		virtual bool ShowsDisplayInfo(const FActionEventViewContext& Context) const;

		// Whether the view applies to the action as it stands; evaluated per frame. While it does not, the row
		// is a plain row: no chevron, header content, body or View menu.
		virtual bool IsAvailable(const FActionEventViewContext& Context) const;

		// Expansion for a row the user has not toggled; evaluated per frame, so it may follow the action.
		virtual bool IsBodyExpandedByDefault(const FActionEventViewContext& Context) const;
	};

	DECLARE_DELEGATE_RetVal(TSharedRef<ISubsonicActionEventViewCustomization>, FOnMakeActionEventViewCustomization);

	/**
	 * Maps action structs to event view customization factories. Keyed by struct name; a lookup walks
	 * the super-struct chain, so a registration covers derived action types that register nothing of
	 * their own. The editor module fills the shared instance at startup and empties it at shutdown.
	 */
	class FSubsonicActionEventViewRegistry
	{
	public:
		static FSubsonicActionEventViewRegistry& Get();

		// Null when neither the struct nor any of its supers registered a factory.
		TSharedPtr<ISubsonicActionEventViewCustomization> MakeCustomization(const UScriptStruct* ActionStruct) const;

		void Register(const UScriptStruct& ActionStruct, FOnMakeActionEventViewCustomization Factory);
		void Unregister(const UScriptStruct& ActionStruct);

	private:
		TMap<FName, FOnMakeActionEventViewCustomization> Factories;
	};
} // namespace UE::Subsonic::Editor
