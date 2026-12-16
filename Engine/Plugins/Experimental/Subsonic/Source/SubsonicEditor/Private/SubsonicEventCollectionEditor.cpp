// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicEventCollectionEditor.h"

#include "Algo/AnyOf.h"
#include "AudioDevice.h"
#include "AudioDeviceHandle.h"
#include "AudioDeviceManager.h"
#include "CoreGlobals.h"
#include "DragAndDrop/DecoratedDragDropOp.h"
#include "Editor/EditorEngineDelegates.h"
#include "Editor/Transactor.h"
#include "Engine/Engine.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Notifications/NotificationManager.h"
#include "ISinglePropertyView.h"
#include "Input/DragAndDrop.h"
#include "Misc/ITransaction.h"
#include "Misc/MessageDialog.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "PropertyEditorModule.h"
#include "SSubsonicActionAssetPicker.h"
#include "SSubsonicAuditionControls.h"
#include "SSubsonicAudioHandleSelector.h"
#include "SSubsonicCollectionReferences.h"
#include "SSubsonicEventCard.h"
#include "SSubsonicEventCollectionViewport.h"
#include "SSubsonicEventPickerMenu.h"
#include "SSubsonicPlayActionCard.h"
#include "SSubsonicSelectActionMenu.h"
#include "SSubsonicSubmixAnalyzer.h"
#include "ScopedTransaction.h"
#include "Settings/LevelEditorMiscSettings.h"
#include "Sound/SoundWave.h"
#include "SoundControlBusMix.h"
#include "StandardActions/SubsonicAction_GeneratorSource.h"
#include "StandardDataStores/SubsonicGeneratorSourceDataStore.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "Styling/StyleColors.h"
#include "Styling/SlateStyleRegistry.h"
#include "SubsonicActionHeader.h"
#include "SubsonicAudioHandleTypes.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicBuiltInParameters.h"
#include "SubsonicCollectionUtilities.h"
#include "SubsonicContentBrowserTab.h"
#include "SubsonicDataStoreHandle.h"
#include "SubsonicDeviceUtils.h"
#include "SubsonicEditorSubsystem.h"
#include "SubsonicEditorUserSettings.h"
#include "SubsonicEventCollection.h"
#include "SubsonicEventCollectionClipboard.h"
#include "SubsonicEventCollectionEdits.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicEventCollectionEditorCommands.h"
#include "SubsonicExecutor.h"
#include "SubsonicPreviewScene.h"
#include "SubsonicPropertyBindingExtension.h"
#include "SubsonicSoundContainer.h"
#include "SubsonicSubmixAnalyzerRack.h"
#include "SubsonicValidation.h"
#include "UObject/EnumProperty.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SCheckBox.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "SubsonicEditor"


namespace UE::Subsonic::Editor
{
	void TransactEventCollection(FText Description, USubsonicEventCollection& Collection, TFunctionRef<void(Core::FSubsonicEventCollectionDefinition&)> TransactionFunc)
	{
		FScopedTransaction Transaction(Description);
		Collection.Modify();
		const UPropertyBag* ParametersLayoutBefore = Collection.GetDefinition().GetParameters().GetConstParameters().GetPropertyBagStruct();
		const FName TaggedPreviewEventBefore = EventCollectionEdits::GetTaggedBrowserPreviewEvent(Collection.GetDefinition());
		TransactionFunc(Collection.GetMutableDefinition());

		// These edits don't run the collection's post-edit, which tells the Content Browser of a property change.
		if (EventCollectionEdits::GetTaggedBrowserPreviewEvent(Collection.GetDefinition()) != TaggedPreviewEventBefore)
		{
			EventCollectionEdits::UpdateBrowserPreviewTag(Collection);
		}

		// An edit that adds, removes or retypes actions changes which names they bind, and so the handles that loaded
		// descendants inherit. The edit may have synced the handles itself, as a rebind does, so a change to the
		// parameters' layout counts too.
		const bool bSyncChanged = Collection.GetMutableDefinition().SyncAudioHandles();
		if (bSyncChanged || Collection.GetDefinition().GetParameters().GetConstParameters().GetPropertyBagStruct() != ParametersLayoutBefore)
		{
			Collection.PropagateChangeToLoadedDescendants();
		}
	}

	FName FindEditedParameterName(const FEditPropertyChain& PropertyChain)
	{
		for (const FEditPropertyChain::TDoubleLinkedListNode* Node = PropertyChain.GetHead(); Node; Node = Node->GetNextNode())
		{
			const FStructProperty* ChainStructProperty = CastField<FStructProperty>(Node->GetValue());
			if (!ChainStructProperty || ChainStructProperty->Struct != FInstancedPropertyBag::StaticStruct())
			{
				continue;
			}

			// If a property past the bag belongs to the bag's own struct, then it is the parameter, since the bag's Value node
			// and anything inside a parameter belong to other structs.
			for (const FEditPropertyChain::TDoubleLinkedListNode* ParameterNode = Node->GetNextNode(); ParameterNode; ParameterNode = ParameterNode->GetNextNode())
			{
				const FProperty* ParameterProperty = ParameterNode->GetValue();
				if (ParameterProperty && Cast<UPropertyBag>(ParameterProperty->GetOwnerStruct()))
				{
					return ParameterProperty->GetFName();
				}
			}
			break;
		}
		return NAME_None;
	}

	namespace EventCollectionEditorPrivate
	{
		// Shows Reason on the dragged operation's tooltip with the error icon, as the action cards do for a drop they refuse,
		// or restores the operation's own tooltip while Reason is empty.
		void SetDropRefusalTooltip(const FDragDropEvent& DragDropEvent, const FText& Reason)
		{
			const TSharedPtr<FDecoratedDragDropOp> Operation = DragDropEvent.GetOperationAs<FDecoratedDragDropOp>();
			if (!Operation.IsValid())
			{
				return;
			}

			if (Reason.IsEmpty())
			{
				Operation->ResetToDefaultToolTip();
			}
			else
			{
				Operation->SetToolTip(Reason, FAppStyle::GetBrush(TEXT("Graph.ConnectorFeedback.Error")));
			}
		}

		// The names of Definition's own collection parameters, names (see SubsonicDataStoreHandle.h) left out.
		TSet<FName> GetLocalParameterNames(const Core::FSubsonicEventCollectionDefinition& Definition)
		{
			TSet<FName> Names;
			Definition.GetParameters().ForEachParameter([&Names](const FPropertyBagPropertyDesc& Desc, ESubsonicMemberAccess)
			{
				if (!Core::DataStoreNames::IsAudioHandleParameter(Desc))
				{
					Names.Add(Desc.Name);
				}
			});
			return Names;
		}

		const FName TabName_Analyzers = "SubsonicEventCollectionEditor_Analyzers";

		// Also the tab's Content Browser instance name, which its saved filters are kept under.
		const FName TabName_ContentBrowser = "SubsonicEventCollectionEditor_ContentBrowser";
		const FName TabName_Details = "SubsonicEventCollectionEditor_Details";
		const FName TabName_EventTree = "SubsonicEventCollectionEditor_EventTree";
		const FName TabName_References = "SubsonicEventCollectionEditor_References";
		const FName TabName_Variables = "SubsonicEventCollectionEditor_Variables";
		const FName TabName_Viewport = "SubsonicEventCollectionEditor_Viewport";

		constexpr double IconLerpDuration = 0.5;

		// Undoes the edit being made, on the next tick: its transaction must finish before it can be undone. More than one
		// check can ask to undo the same edit, and it is undone once, and only while it is still the last edit. bCanRedo is
		// false, since redoing it would bring back what made the edit unacceptable.
		void UndoEditNextTick(const TCHAR* TickerName)
		{
			// The edit's transaction is the open one, or the last one when the check runs after it closed.
			const FGuid TransactionId = GUndo
				? GUndo->GetContext().TransactionId
				: (GEditor && GEditor->Trans ? GEditor->Trans->GetUndoContext().TransactionId : FGuid());
			if (!TransactionId.IsValid())
			{
				return;
			}

			FTSTicker::GetCoreTicker().AddTicker(TickerName, 0.0f, [TransactionId](float)
			{
				if (GEditor && GEditor->Trans && GEditor->Trans->GetUndoContext().TransactionId == TransactionId)
				{
					GEditor->UndoTransaction(false /* bCanRedo */);
				}
				return false;
			});
		}

		class FActionDragDropOp : public FDragDropOperation
		{
		public:
			DRAG_DROP_OPERATOR_TYPE(FActionDragDropOp, FDragDropOperation)

			Core::FActionHandle SourceAction;

			static TSharedRef<FActionDragDropOp> New(Core::FActionHandle InAction)
			{
				TSharedRef<FActionDragDropOp> Op = MakeShared<FActionDragDropOp>();
				Op->SourceAction = MoveTemp(InAction);
				Op->MouseCursor = EMouseCursor::GrabHandClosed;
				Op->Construct();
				return Op;
			}
		};

		// SListView signals a click on its own background only when it had a selection of its own to
		// clear, and reports the click handled either way. A list whose selected row lives in a nested
		// list therefore never hears about the click at all, so report it unconditionally and leave the
		// owner to clear whichever list holds the selection.
		template <typename ItemType>
		class SBackgroundClickListView : public SListView<ItemType>
		{
		public:
			FSimpleDelegate OnBackgroundClicked;

			virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& MouseEvent) override
			{
				const FReply Reply = SListView<ItemType>::OnMouseButtonDown(Geometry, MouseEvent);

				// Reached only when the click missed every row: a row handles its own mouse down, which
				// stops the event bubbling before it arrives here. Modified clicks extend a selection
				// rather than dropping it, matching what the base class does with them.
				if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && !MouseEvent.IsControlDown() && !MouseEvent.IsShiftDown())
				{
					OnBackgroundClicked.ExecuteIfBound();
				}

				return Reply;
			}
		};

		::Audio::FDeviceId GetPreviewDeviceId()
		{
			if (FAudioDeviceManager* DeviceManager = GEngine->GetAudioDeviceManager())
			{
				if (FAudioDeviceHandle ActiveDevice = DeviceManager->GetActiveAudioDevice(); ActiveDevice.IsValid())
				{
					return ActiveDevice->DeviceID;
				}
			}

			return INDEX_NONE;
		}

		const FSlateBrush& GetSlateBrushSafe(FName InName)
		{
			const ISlateStyle* SubsonicStyle = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle");
			if (ensureMsgf(SubsonicStyle, TEXT("Missing slate style 'SubsonicStyle'")))
			{
				const FSlateBrush* Brush = SubsonicStyle->GetBrush(InName);
				if (ensureMsgf(Brush, TEXT("Missing brush '%s'"), *InName.ToString()))
				{
					return *Brush;
				}
			}

			if (const FSlateBrush* NoBrush = FAppStyle::GetBrush("NoBrush"))
			{
				return *NoBrush;
			}

			static const FSlateBrush NullBrush;
			return NullBrush;
		}

		FSlateColor GetSlateColorSafe(FName InName)
		{
			const ISlateStyle* SubsonicStyle = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle");
			if (ensureMsgf(SubsonicStyle, TEXT("Missing slate style 'SubsonicStyle'")))
			{
				return SubsonicStyle->GetSlateColor(InName);
			}

			return FSlateColor::UseForeground();
		}

		// Tint for a row's alert icon: the theme's error red for an Error finding, the style's warning
		// amber otherwise. Both read distinctly against the foreground-tinted action icons.
		FSlateColor GetSeverityColor(Core::Validation::ESeverity Severity)
		{
			if (Severity == Core::Validation::ESeverity::Error)
			{
				return FStyleColors::Error;
			}

			return GetSlateColorSafe("SubsonicEditor.Color.Warning");
		}

		// Shared row style for action rows: transparent normal rows over the card body, rounded Hover /
		// Primary on hover / select. Returns nullptr when the style is absent so the table row falls back
		// to its engine default.
		const FTableRowStyle* GetDataRowStyle()
		{
			if (const ISlateStyle* SubsonicStyle = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle"))
			{
				static const FName DataRowStyleName("SubsonicEventCollection.DataRow");
				if (SubsonicStyle->HasWidgetStyle<FTableRowStyle>(DataRowStyleName))
				{
					return &SubsonicStyle->GetWidgetStyle<FTableRowStyle>(DataRowStyleName);
				}
			}

			return nullptr;
		}

		TSharedPtr<IPropertyHandle> GetEventKeyHandle(TSharedRef<ISinglePropertyView> CollectionView, FName EventName)
		{
			TSharedPtr<IPropertyHandle> CollectionProperty = CollectionView->GetPropertyHandle();
			if (!CollectionProperty)
			{
				return { };
			}

			TSharedPtr<IPropertyHandle> EventsHandle = CollectionProperty->GetChildHandle(Core::FSubsonicEventCollectionDefinition::GetEventsPropertyName());
			if (!EventsHandle)
			{
				return { };
			}

			TSharedPtr<IPropertyHandleMap> EventMapHandle = EventsHandle->AsMap();
			if (!EventMapHandle)
			{
				return { };
			}

			uint32 NumEvents = 0;
			if (EventMapHandle->GetNumElements(NumEvents) != FPropertyAccess::Success || NumEvents <= 0)
			{
				return { };
			}

			for (uint32 EventIndex = 0; EventIndex < NumEvents; ++EventIndex)
			{
				TSharedRef<IPropertyHandle> EventEntryHandle = EventMapHandle->GetElement(EventIndex);
				if (TSharedPtr<IPropertyHandle> EventKeyHandle = EventEntryHandle->GetKeyHandle(); EventKeyHandle.IsValid())
				{
					FName Name;
					if (EventKeyHandle->GetValue(Name) == FPropertyAccess::Success
						&& EventName == Name)
					{
						return EventKeyHandle;
					}
				}
			}

			return { };
		}

		// Resolves an event from the effective set (local first, then ancestors). Unlike the
		// definition's local-only FindEvent, this returns inherited events too, so inherited tree
		// rows can render their content.
		const Core::FSubsonicEvent* FindEffectiveEvent(const USubsonicEventCollection& Collection, FName EventName)
		{
			return Collection.GetDefinition().FindEffectiveEvent(EventName);
		}

		// Tooltip for an action row: the reflected comment on the action's concrete struct, or a
		// placeholder when no action type has been set on the row yet.
		FText GetActionTooltipText(const USubsonicEventCollection& Collection, const Core::FActionHandle& ActionHandle)
		{
			if (const Core::FSubsonicEventActionDefinition* Action = FindEffectiveAction(Collection, ActionHandle))
			{
				if (const UScriptStruct* ActionStruct = Action->GetAction().GetScriptStruct())
				{
					return ActionStruct->GetToolTipText();
				}
			}

			return LOCTEXT("ActionNotSet_Tooltip", "Action not set");
		}

		// An event is considered enabled while any of its actions is enabled; an event with no actions
		// is enabled. The event-enable checkbox derives its state from this and cascades to the actions.
		bool IsEventEnabled(const USubsonicEventCollection& Collection, FName EventName)
		{
			if (const Core::FSubsonicEvent* Event = FindEffectiveEvent(Collection, EventName))
			{
				const TArray<Core::FSubsonicEventActionDefinition>& Actions = Event->GetActionCollection();
				if (Actions.IsEmpty())
				{
					return true;
				}

				for (const Core::FSubsonicEventActionDefinition& Action : Actions)
				{
					if (Action.IsEnabled())
					{
						return true;
					}
				}

				return false;
			}

			return true;
		}

		// Slot in the target event's action array; an INDEX_NONE TargetIndex appends. The caller removes
		// the source action before inserting, which only shifts the target array when both events share
		// it -- hence the same-event-only decrement.
		int32 ResolveActionDropIndex(int32 SourceIndex, bool bIsSameEvent, int32 TargetActionCount, int32 TargetIndex, bool bInsertAbove)
		{
			int32 InsertAt = TargetIndex == INDEX_NONE
				? TargetActionCount
				: (bInsertAbove ? TargetIndex : TargetIndex + 1);

			if (bIsSameEvent && InsertAt > SourceIndex)
			{
				--InsertAt;
			}

			return InsertAt;
		}
	} // namespace EventCollectionEditorPrivate

	const FName FEventCollectionEditor::EditorName = "SubsonicEventCollectionEditor";

	TSharedRef<FEventCollectionEditor::SHandleVariantTableRow> FEventCollectionEditor::InitDraggableEventRow(TSharedPtr<FEventCollectionEditor::FHandleVariant> HandleVariant, const TSharedRef<STableViewBase>& TableView)
	{
		using namespace EventCollectionEditorPrivate;

		if (!HandleVariant.IsValid())
		{
			return SNew(SHandleVariantTableRow, TableView);
		}

		const FTableRowStyle* RowStyle = GetDataRowStyle();
		if (!RowStyle)
		{
			RowStyle = &FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row");
		}

		// Whether the row shows its event view's refusal on the drag over it (see
		// ISubsonicActionEventViewCustomization::GetRowDropRefusal), which it takes back as the drag leaves.
		const TSharedRef<bool> bIsShowingDropRefusal = MakeShared<bool>(false);

		return SNew(SHandleVariantTableRow, TableView)
		.Style(RowStyle)
		.OnDragDetected_Lambda([this, HandleVariant](const FGeometry& Geometry, const FPointerEvent& MouseEvent)
		{
			using namespace UE::Subsonic::Core;

			if (const USubsonicEventCollection* Collection = GetEventCollection())
			{
				if (HandleVariant->IsAction())
				{
					FActionHandle ActionHandle = HandleVariant->GetAction();
					if (const FSubsonicEventActionDefinition* Action = Collection->GetDefinition().FindAction(ActionHandle))
					{
						return FReply::Handled().BeginDragDrop(FActionDragDropOp::New(MoveTemp(ActionHandle)));
					}
				}
			}
			return FReply::Unhandled();
		})
		.OnCanAcceptDrop_Lambda([this, bIsShowingDropRefusal](const FDragDropEvent& DragDropEvent, EItemDropZone InitZone, TSharedPtr<FHandleVariant> TargetVariant)
		{
			const TOptional<EItemDropZone> Zone = HandleRow_CanAcceptDrop(DragDropEvent, InitZone, TargetVariant);

			// If the row's event view refuses a drag that is not a reorder, then the drag says why while it is over the row,
			// since a row with no body, such as a Play action's in the MetaSound kind, has nothing else to say it.
			const TSharedPtr<FDragDropOperation> Operation = DragDropEvent.GetOperation();
			const bool bIsViewDrag = !Zone.IsSet() && TargetVariant.IsValid() && Operation.IsValid() && !Operation->IsOfType<FActionDragDropOp>()
				&& IsActionEventViewActive(*TargetVariant) && !TargetVariant->GetCustomizationContext().bIsReadOnly;
			const FText Refusal = bIsViewDrag
				? TargetVariant->GetCustomization()->GetRowDropRefusal(DragDropEvent, TargetVariant->GetCustomizationContext())
				: FText::GetEmpty();
			if (!Refusal.IsEmpty() || *bIsShowingDropRefusal)
			{
				SetDropRefusalTooltip(DragDropEvent, Refusal);
				*bIsShowingDropRefusal = !Refusal.IsEmpty();
			}

			return Zone;
		})
		.OnAcceptDrop(this, &FEventCollectionEditor::HandleRow_AcceptDrop)
		.OnDragLeave_Lambda([bIsShowingDropRefusal](const FDragDropEvent& DragDropEvent)
		{
			if (*bIsShowingDropRefusal)
			{
				SetDropRefusalTooltip(DragDropEvent, FText::GetEmpty());
				*bIsShowingDropRefusal = false;
			}
		});
	}

	TOptional<EItemDropZone> FEventCollectionEditor::HandleRow_CanAcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone InitZone, TSharedPtr<FHandleVariant> TargetVariant) const
	{
		using namespace EventCollectionEditorPrivate;
		using namespace UE::Subsonic::Core;

		TOptional<EItemDropZone> ToReturn;

		TSharedPtr<FDragDropOperation> Op = DragDropEvent.GetOperation();
		if (!TargetVariant.IsValid() || !Op.IsValid())
		{
			return ToReturn;
		}

		// Anything but a reorder (a Content Browser asset, say) is the row's event view to judge.
		if (!Op->IsOfType<FActionDragDropOp>())
		{
			if (IsActionEventViewActive(*TargetVariant) && !TargetVariant->GetCustomizationContext().bIsReadOnly)
			{
				ToReturn = TargetVariant->GetCustomization()->CanAcceptRowDrop(DragDropEvent, TargetVariant->GetCustomizationContext());
			}

			return ToReturn;
		}

		const FActionHandle& SourceAction = StaticCastSharedRef<FActionDragDropOp>(Op.ToSharedRef())->SourceAction;
		if (InheritedEventNames.Contains(TargetVariant->GetEvent().EventName)
			|| InheritedEventNames.Contains(SourceAction.Event.EventName))
		{
			return ToReturn;
		}

		ToReturn = TargetVariant->IsEvent()
			? EItemDropZone::OntoItem
			: (InitZone == EItemDropZone::AboveItem ? EItemDropZone::AboveItem : EItemDropZone::BelowItem);

		return ToReturn;
	}

	FReply FEventCollectionEditor::HandleRow_AcceptDrop(const FDragDropEvent& DragDropEvent, EItemDropZone DropZone, TSharedPtr<FHandleVariant> TargetVariant)
	{
		using namespace EventCollectionEditorPrivate;

		TSharedPtr<FDragDropOperation> Op = DragDropEvent.GetOperation();
		if (Op.IsValid() && !Op->IsOfType<FActionDragDropOp>() && TargetVariant.IsValid()
			&& IsActionEventViewActive(*TargetVariant) && !TargetVariant->GetCustomizationContext().bIsReadOnly)
		{
			const FReply Reply = TargetVariant->GetCustomization()->AcceptRowDrop(DragDropEvent, TargetVariant->GetCustomizationContext());
			if (Reply.IsEventHandled())
			{
				// A header drop fills the body, so show it.
				if (const Core::FSubsonicEventActionBase* ExpansionKey = GetActionBodyExpansionKey(*TargetVariant))
				{
					ActionBodyExpansionOverrides.Add(ExpansionKey, true);
				}

				RefreshEventListLayout();
			}

			return Reply;
		}

		if (Op.IsValid() && Op->IsOfType<FActionDragDropOp>() && TargetVariant.IsValid())
		{
			const FActionHandle& SourceAction = StaticCastSharedRef<FActionDragDropOp>(Op.ToSharedRef())->SourceAction;
			MoveDroppedAction(SourceAction, *TargetVariant, DropZone);
		}

		return FReply::Handled();
	}

	TSharedRef<ITableRow> FEventCollectionEditor::OnEventTree_GenerateRow(TSharedPtr<FEventCollectionEditor::FHandleVariant> HandleVariant, const TSharedRef<STableViewBase>& TableView)
	{
		using namespace UE::Subsonic::Core;

		TSharedRef<SHandleVariantTableRow> NewRow = InitDraggableEventRow(HandleVariant, TableView);

		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!HandleVariant.IsValid() || !Collection)
		{
			return NewRow;
		}

		const FName RowEventName = HandleVariant->GetEvent().EventName;
		const bool bIsInherited = InheritedEventNames.Contains(RowEventName);
		const bool bIsOverridden = OverriddenEventNames.Contains(RowEventName);

		auto IsRowHovered = [RowWeak = NewRow.ToWeakPtr()]()
		{
			return RowWeak.IsValid() && RowWeak.Pin()->IsHovered();
		};
		TSharedRef<SWidget> RowContent = BuildRowContent(HandleVariant.ToSharedRef(), bIsInherited, bIsOverridden, MoveTemp(IsRowHovered));

		// A middle click on a local action's header deletes the action, as its trash button does, and as a middle click on a
		// selector's wave row removes the wave. It works as a button does: the header takes the mouse as it goes down, and
		// deletes only if it comes up over the header again.
		if (HandleVariant->IsAction() && !bIsInherited)
		{
			const TSharedRef<TWeakPtr<SWidget>> HeaderWidget = MakeShared<TWeakPtr<SWidget>>();
			const TSharedRef<SBorder> HeaderBorder = SNew(SBorder)
				.BorderImage(FAppStyle::GetNoBrush())
				.Padding(0.0f)
				.OnMouseButtonDown_Lambda([HeaderWidget](const FGeometry&, const FPointerEvent& MouseEvent)
				{
					const TSharedPtr<SWidget> PressedHeader = HeaderWidget->Pin();
					return MouseEvent.GetEffectingButton() == EKeys::MiddleMouseButton && PressedHeader.IsValid()
						? FReply::Handled().CaptureMouse(PressedHeader.ToSharedRef())
						: FReply::Unhandled();
				})
				.OnMouseButtonUp_Lambda([this, HeaderWidget, HandleRef = HandleVariant.ToSharedRef()](const FGeometry& HeaderGeometry, const FPointerEvent& MouseEvent)
				{
					const TSharedPtr<SWidget> ReleasedHeader = HeaderWidget->Pin();
					if (MouseEvent.GetEffectingButton() != EKeys::MiddleMouseButton || !ReleasedHeader.IsValid() || !ReleasedHeader->HasMouseCapture())
					{
						return FReply::Unhandled();
					}

					if (HeaderGeometry.IsUnderLocation(MouseEvent.GetScreenSpacePosition()))
					{
						DeleteHandle(*HandleRef);
					}
					return FReply::Handled().ReleaseMouseCapture();
				})
				[
					RowContent
				];
			*HeaderWidget = HeaderBorder;
			RowContent = HeaderBorder;
		}

		const TSharedPtr<ISubsonicActionEventViewCustomization>& Customization = HandleVariant->GetCustomization();
		if (!Customization.IsValid())
		{
			NewRow->SetContent(RowContent);
			return NewRow;
		}

		// The body is built even in Advanced mode and collapsed, so switching modes or toggling the
		// chevron never regenerates the row.
		NewRow->SetContent(
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				RowContent
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SBorder)
				.BorderImage(&EventCollectionEditorPrivate::GetSlateBrushSafe("SubsonicEventCollection.Card.Body"))
				.Padding(8.0f)
				.Visibility_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
				{
					return IsActionBodyVisible(*HandleRef) ? EVisibility::Visible : EVisibility::Collapsed;
				})
				[
					Customization->BuildBody(HandleVariant->GetCustomizationContext())
				]
			]);
		return NewRow;
	}

	TSharedRef<SWidget> FEventCollectionEditor::BuildRowContent(const TSharedRef<FHandleVariant>& HandleRef, bool bIsInherited, bool bIsOverridden, TFunction<bool()> IsHovered)
	{
		using namespace UE::Subsonic::Core;

		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return SNullWidget::NullWidget;
		}

		const TSharedPtr<FHandleVariant> HandleVariant = HandleRef;
		const FName RowEventName = HandleVariant->GetEvent().EventName;

		FText RowDisplayName = FText::FromName(NAME_None);
		constexpr float RowIndent = 5.f;

		// The header line this builds, whose hover shows what the line shows only on hover, such as the container's bind
		// button: the card below it is the row's too, but not the header's. Set once the line exists.
		const TSharedRef<TWeakPtr<SWidget>> HeaderLine = MakeShared<TWeakPtr<SWidget>>();
		auto IsHeaderLineHovered = [HeaderLine]()
		{
			// The cursor too, as a line can stay marked hovered after a menu one of its buttons opened takes the mouse and
			// closes. The cursor is in desktop space, as is only the tick space geometry, so the check holds in any window.
			const TSharedPtr<SWidget> Header = HeaderLine->Pin();
			return Header.IsValid() && Header->IsHovered() && Header->GetTickSpaceGeometry().IsUnderLocation(FSlateApplication::Get().GetCursorPos());
		};
		if (HandleVariant->IsAction())
		{
			if (const FSubsonicEventActionDefinition* Action = FindEffectiveAction(*Collection, HandleVariant->GetAction()))
			{
				if (const UScriptStruct* ActionStruct = Action->GetAction().GetScriptStruct())
				{
					RowDisplayName = ActionStruct->GetDisplayNameText();
				}
			}
		}
		else if (HandleVariant->IsEvent())
		{
			RowDisplayName = FText::FromName(HandleVariant->GetEvent().EventName);
		}
		else
		{
			checkNoEntry();
		}

		TSharedPtr<SWidget> NameWidget = SNullWidget::NullWidget;
		if (HandleVariant->IsEvent())
		{
			if (bIsInherited)
			{
				NameWidget = SNew(SEditableTextBox)
				.Text(FText::FromName(RowEventName))
				.IsReadOnly(true);
			}
			else if (CollectionView.IsValid())
			{
				TSharedPtr<IPropertyHandle> EventNameProperty = EventCollectionEditorPrivate::GetEventKeyHandle(CollectionView.ToSharedRef(), HandleVariant->GetEvent().EventName);
				if (EventNameProperty.IsValid())
				{
					TSharedRef<SEditableTextBox> EventNameBox = SNew(SEditableTextBox)
					.Text_Lambda([HandleRef = HandleVariant.ToSharedRef()]()
					{
						return FText::FromName(HandleRef->GetEvent().EventName);
					})
					.HintText(LOCTEXT("EventNameHint", "Event Name"))
					.OnContextMenuOpening_Lambda([this, EventName = RowEventName]() -> TSharedPtr<SWidget>
					{
						SelectEventInTree(EventName);
						return BuildEventTreeContextMenu();
					})
					.OnVerifyTextChanged_Lambda([this, HandleRef = HandleVariant.ToSharedRef()](const FText& NewText, FText& OutError)
					{
						OutError = GetEventRenameError(NewText.ToString(), HandleRef->GetEvent().EventName);
						return OutError.IsEmpty();
					})
					.OnTextCommitted_Lambda([this, HandleRef = HandleVariant.ToSharedRef(), EventNameProperty](const FText& NewText, ETextCommit::Type CommitType)
					{
						const FName CommittedName = CommitEventRename(HandleRef, EventNameProperty, NewText);
						if (CommitType == ETextCommit::OnEnter || CommitType == ETextCommit::OnCleared)
						{
							RestoreEventTreeFocus(CommittedName);
						}
					});

					if (!PendingRenameEventName.IsNone() && RowEventName == PendingRenameEventName)
					{
						PendingRenameTextBox = EventNameBox;
					}

					NameWidget = EventNameBox;
				}
			}
		}
		else if (const FSubsonicEventActionDefinition* Action = FindEffectiveAction(*Collection, HandleVariant->GetAction()))
		{
			const UScriptStruct* CurrentActionStruct = Action->GetAction().GetScriptStruct();
			const FText ActionDisplayName = CurrentActionStruct ? CurrentActionStruct->GetDisplayNameText() : FText::FromName("None");

			// Styled as the combo box it replaces; the dropdown is the Add Action menu, opened on this action's type.
			const FComboBoxStyle& ComboBoxStyle = FAppStyle::Get().GetWidgetStyle<FComboBoxStyle>("ComboBox");
			TSharedPtr<SComboButton> ComboBox = SNew(SComboButton)
			.ComboButtonStyle(&ComboBoxStyle.ComboButtonStyle)
			.ContentPadding(ComboBoxStyle.ContentPadding)
			.OnGetMenuContent_Lambda([this, HandleRef = HandleVariant.ToSharedRef(), CurrentActionStruct]()
			{
				return BuildActionTypeMenu(CurrentActionStruct, SSubsonicSelectActionMenu::FOnActionStructPicked::CreateLambda(
					[this, HandleRef, CurrentActionStruct](const UScriptStruct& ActionStruct)
				{
					if (&ActionStruct == CurrentActionStruct)
					{
						return;
					}

					const USubsonicEventCollection* NamedCollection = GetEventCollection();
					const FSubsonicEventActionDefinition* ReplacedAction = NamedCollection ? FindEffectiveAction(*NamedCollection, HandleRef->GetAction()) : nullptr;
					const TArray<FName> Names = AudioHandleTypes::GetCarriedNames(ActionStruct, ReplacedAction ? &ReplacedAction->GetAction() : nullptr);

					bool bIsTypeSet = false;
					TransactEventCollection(FText::Format(LOCTEXT("SetActionDescription", "Set action type to '{0}'"), ActionStruct.GetDisplayNameText()), [&HandleRef, &ActionStruct, &Names, &bIsTypeSet](FSubsonicEventCollectionDefinition& Definition)
					{
						if (FSubsonicEventActionDefinition* Action = Definition.FindMutableAction(HandleRef->GetAction()))
						{
							TInstancedStruct<FSubsonicEventActionBase> NewConfig;
							NewConfig.InitializeAsScriptStruct(&ActionStruct);
							AudioHandleTypes::SetSlotNames(ActionStruct, NewConfig.GetMutable(), Names);
							if (AudioHandleTypes::FindUsedAudioHandleSlots(ActionStruct, NewConfig.Get()).IsEmpty())
							{
								FSubsonicEventActionBase::InitializeDefaultActionName(NewConfig, HandleRef->GetEvent());
							}
							Action->SetAction(MoveTemp(NewConfig));
							bIsTypeSet = true;
						}
					});

					if (bIsTypeSet)
					{
						// Asked before the rebuild, which then keeps the action's event in view when the new type takes it
						// out of the tree's filter. The open list or text box closes when it loses keyboard focus, so the
						// selected row must not take it.
						const bool bNeedsName = BeginActionNameRequest(HandleRef->GetAction());
						RebuildEventTree(true /* bRebuildListView */);
						SelectActionInTree(HandleRef->GetAction(), !bNeedsName /* bTakeKeyboardFocus */);
					}
				}));
			})
			.ButtonContent()
			[
				SNew(STextBlock).Text(ActionDisplayName)
			];

			// The view's prefix reads right after the type, as part of the header's sentence.
			TSharedRef<SWidget> TypePicker = ComboBox.ToSharedRef();
			const TSharedPtr<ISubsonicActionEventViewCustomization>& PrefixCustomization = HandleVariant->GetCustomization();
			if (PrefixCustomization.IsValid())
			{
				TypePicker = SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.VAlign(VAlign_Center)
					.AutoWidth()
					[
						ComboBox.ToSharedRef()
					]
					+ SHorizontalBox::Slot()
					.VAlign(VAlign_Center)
					.AutoWidth()
					.Padding(5.0f, 0.0f, 0.0f, 0.0f)
					[
						SNew(SBox)
						.Visibility_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
						{
							return IsActionEventViewActive(*HandleRef) ? EVisibility::Visible : EVisibility::Collapsed;
						})
						[
							PrefixCustomization->BuildRowPrefix(HandleVariant->GetCustomizationContext())
						]
					];
			}

			TSharedRef<SHorizontalBox> ActionNameBox = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.VAlign(VAlign_Center)
			.AutoWidth()
			[
				BuildActionHeader(HandleVariant.ToSharedRef(), TypePicker)
			]
			+ SHorizontalBox::Slot()
			.VAlign(VAlign_Center)
			.AutoWidth()
			.Padding(0.f, 0.f, 5.0f, 0.f)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 10))
				.Visibility_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
				{
					const TSharedPtr<ISubsonicActionEventViewCustomization>& Customization = HandleRef->GetCustomization();
					if (!Customization.IsValid() || !IsActionEventViewActive(*HandleRef))
					{
						return EVisibility::Visible;
					}

					const bool bShowsInfo = Customization->ShowsDisplayInfo(HandleRef->GetCustomizationContext());
					return bShowsInfo ? EVisibility::Visible : EVisibility::Collapsed;
				})
				.Text_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
				{
					if (const USubsonicEventCollection* Collection = GetEventCollection())
					{
						if (const FSubsonicEventActionDefinition* Action = FindEffectiveAction(*Collection, HandleRef->GetAction()))
						{
							if (const FSubsonicEventActionBase* ActionBase = Action->GetAction().GetPtr())
							{
								return ActionBase->GetDisplayInfo();
							}
						}
					}
					return FText();
				})
			];

			if (const TSharedPtr<ISubsonicActionEventViewCustomization>& Customization = HandleVariant->GetCustomization())
			{
				const FActionEventViewContext& Context = HandleVariant->GetCustomizationContext();

				ActionNameBox->AddSlot()
				.VAlign(VAlign_Center)
				.AutoWidth()
				.Padding(0.f, 0.f, 5.0f, 0.f)
				[
					SNew(SBox)
					.Visibility_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
					{
						return IsActionEventViewActive(*HandleRef) ? EVisibility::Visible : EVisibility::Collapsed;
					})
					[
						Customization->BuildRowExtension(Context)
					]
				];

				// If the action plays a sound container or a MetaSound, then its sentence ends with the button that binds what it
				// plays, the whole container or the MetaSound, in either view, shown as a knob's is: while the header line is
				// hovered, and always while it is bound.
				if (CurrentActionStruct && SoundContainer::FindConsumer(*CurrentActionStruct))
				{
					ActionNameBox->AddSlot()
					.VAlign(VAlign_Center)
					.AutoWidth()
					.Padding(0.f, 0.f, 5.0f, 0.f)
					[
						SSubsonicPlayActionCard::MakeSourceBindButton(Context, IsHeaderLineHovered)
					];
				}

				ActionNameBox->AddSlot()
				.VAlign(VAlign_Center)
				.AutoWidth()
				.Padding(0.f, 0.f, 5.0f, 0.f)
				[
					SNew(SBox)
					.Visibility_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
					{
						return HasActionBody(*HandleRef) && !IsActionBodyVisible(*HandleRef) ? EVisibility::Visible : EVisibility::Collapsed;
					})
					[
						Customization->BuildCollapsedSummary(Context)
					]
				];
			}

			NameWidget = ActionNameBox;
		}

		TSharedPtr<SHorizontalBox> RowBox;
		TSharedRef<SHorizontalBox> NameBox = SNew(SHorizontalBox);

		if (HandleVariant->IsAction())
		{
			if (HandleVariant->GetCustomization().IsValid())
			{
				NameBox->AddSlot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.f, 0.f, 2.0f, 0.f)
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.ContentPadding(0.0f)
					.IsFocusable(false)
					.ToolTipText(LOCTEXT("ToggleActionBodyExpansion_Tooltip", "Expand or collapse this action's card"))
					.Visibility_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
					{
						return HasActionBody(*HandleRef) ? EVisibility::Visible : EVisibility::Collapsed;
					})
					.OnClicked_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
					{
						if (const Core::FSubsonicEventActionBase* ExpansionKey = GetActionBodyExpansionKey(*HandleRef))
						{
							ActionBodyExpansionOverrides.Add(ExpansionKey, !IsActionBodyVisible(*HandleRef));
						}

						RefreshEventListLayout();
						return FReply::Handled();
					})
					[
						SNew(SImage)
						.Image_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
						{
							return IsActionBodyVisible(*HandleRef)
								? FAppStyle::Get().GetBrush("TreeArrow_Expanded")
								: FAppStyle::Get().GetBrush("TreeArrow_Collapsed");
						})
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
				];
			}

			// Drag grip. The row-level OnDragDetected performs the reorder; the grip is the visible
			// affordance and shows the grab cursor on hover.
			NameBox->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 4.0f, 0.f)
			[
				SNew(SImage)
				.Image(FAppStyle::Get().GetBrush("Icons.DragHandle"))
				.ColorAndOpacity(FSlateColor::UseForeground())
				.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
				.Cursor(EMouseCursor::GrabHand)
			];

			// Enable / disable this action. Disabled actions are skipped at execution.
			NameBox->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 4.0f, 0.f)
			[
				SNew(SCheckBox)
				.IsEnabled(!bIsInherited)
				.ToolTipText(LOCTEXT("ToggleActionEnabled_Tooltip", "Enable or disable this action"))
				.IsChecked_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
				{
					const USubsonicEventCollection* CheckCollection = GetEventCollection();
					const FSubsonicEventActionDefinition* ActionDef = CheckCollection ? FindEffectiveAction(*CheckCollection, HandleRef->GetAction()) : nullptr;
					return (ActionDef && ActionDef->IsEnabled()) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([this, HandleRef = HandleVariant.ToSharedRef()](ECheckBoxState NewState)
				{
					const bool bEnable = NewState == ECheckBoxState::Checked;
					TransactEventCollection(LOCTEXT("ToggleActionEnabled", "Toggle action enabled"), [&](FSubsonicEventCollectionDefinition& Definition)
					{
						if (FSubsonicEventActionDefinition* ActionDef = Definition.FindMutableAction(HandleRef->GetAction()))
						{
							ActionDef->SetEnabled(bEnable);
						}
					});
				})
			];

			NameBox->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 4.0f, 0.f)
			[
				SNew(SImage)
				.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
				.ColorAndOpacity_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
				{
					if (const FActionDiagnostic* Diagnostic = FindActionDiagnostic(HandleRef->GetAction()))
					{
						return EventCollectionEditorPrivate::GetSeverityColor(Diagnostic->Severity);
					}

					if (const USubsonicEventCollection* IconCollection = GetEventCollection())
					{
						const FSubsonicEventActionDefinition* ActionDef = FindEffectiveAction(*IconCollection, HandleRef->GetAction());
						if (!ActionDef || !ActionDef->GetAction().GetPtr())
						{
							return EventCollectionEditorPrivate::GetSeverityColor(Core::Validation::ESeverity::Error);
						}
					}

					return FSlateColor::UseForeground();
				})
				.Image_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]() -> const FSlateBrush*
				{
					if (FindActionDiagnostic(HandleRef->GetAction()))
					{
						return &EventCollectionEditorPrivate::GetSlateBrushSafe("SubsonicEditor.Alert.Triangle");
					}

					if (const USubsonicEventCollection* IconCollection = GetEventCollection())
					{
						if (const FSubsonicEventActionDefinition* ActionDef = FindEffectiveAction(*IconCollection, HandleRef->GetAction()))
						{
							if (const FSubsonicEventActionBase* ActionBase = ActionDef->GetAction().GetPtr())
							{
								return ActionBase->GetEditorIcon();
							}
							else
							{
								return &EventCollectionEditorPrivate::GetSlateBrushSafe("SubsonicEditor.Alert.Triangle");
							}
						}
					}
					return nullptr;
				})
				.ToolTipText_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
				{
					if (const FActionDiagnostic* Diagnostic = FindActionDiagnostic(HandleRef->GetAction()))
					{
						return Diagnostic->Message;
					}

					return FText::GetEmpty();
				})
			];
		}
		else
		{
			// Findings that name the event but no action, such as a name it shares with a collection parameter.
			NameBox->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 4.0f, 0.f)
			[
				SNew(SImage)
				.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
				.Image(&EventCollectionEditorPrivate::GetSlateBrushSafe("SubsonicEditor.Alert.Triangle"))
				.Visibility_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
				{
					return FindEventDiagnostic(HandleRef->GetEvent().EventName) ? EVisibility::Visible : EVisibility::Collapsed;
				})
				.ColorAndOpacity_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
				{
					const FActionDiagnostic* Diagnostic = FindEventDiagnostic(HandleRef->GetEvent().EventName);
					return Diagnostic ? EventCollectionEditorPrivate::GetSeverityColor(Diagnostic->Severity) : FSlateColor::UseForeground();
				})
				.ToolTipText_Lambda([this, HandleRef = HandleVariant.ToSharedRef()]()
				{
					const FActionDiagnostic* Diagnostic = FindEventDiagnostic(HandleRef->GetEvent().EventName);
					return Diagnostic ? Diagnostic->Message : FText::GetEmpty();
				})
			];
		}

		NameBox->AddSlot()
		.VAlign(VAlign_Center)
		.FillWidth(1.0f)
		.Padding(0.f, 0.f, 5.0f, 0.f)
		[
			// Inherited or disabled rows show the same name / action widgets, greyed and non-interactive.
			// The enable checkbox sits outside this box so it stays interactive while the content grays.
			SNew(SBox)
			.IsEnabled_Lambda([this, EnableHandle = HandleVariant.ToSharedRef(), bIsInherited]()
			{
				if (bIsInherited)
				{
					return false;
				}
				const USubsonicEventCollection* EnableCollection = GetEventCollection();
				if (!EnableCollection)
				{
					return true;
				}
				if (EnableHandle->IsAction())
				{
					const FSubsonicEventActionDefinition* ActionDef = FindEffectiveAction(*EnableCollection, EnableHandle->GetAction());
					return ActionDef ? ActionDef->IsEnabled() : true;
				}
				return EventCollectionEditorPrivate::IsEventEnabled(*EnableCollection, EnableHandle->GetEvent().EventName);
			})
			[
				NameWidget.ToSharedRef()
			]
		];


		if (HandleVariant->IsEvent())
		{
			NameBox->AddSlot()
			.VAlign(VAlign_Center)
			.AutoWidth()
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.IsEnabled_Lambda([this, HandleRef, bIsInherited]()
				{
					return !bIsInherited && !IsEventPromotionBlocked(HandleRef->GetEvent().EventName);
				})
				.OnClicked_Lambda([this, HandleRef]()
				{
					TransactEventCollection(LOCTEXT("ToggleEventAccessor", "Toggle event accessor"), [&](FSubsonicEventCollectionDefinition& Definition)
					{
						const FSubsonicEvent* Event = Definition.FindEvent(HandleRef->GetEvent());
						if (!Event)
						{
							return;
						}
						const bool bWasPublic = Event->GetAccess() == ESubsonicMemberAccess::Public;
						EventCollectionEdits::SetEventPublic(Definition, HandleRef->GetEvent(), !bWasPublic);
						if (const USubsonicEventCollection* EditedCollection = bWasPublic ? GetEventCollection() : nullptr)
						{
							EventCollectionEdits::ClearStaleBrowserPreviewEventsOfDescendants(*EditedCollection);
						}
					});
					return FReply::Handled();
				})
				.ToolTipText_Lambda([this, HandleRef]()
				{
					if (IsEventPromotionBlocked(HandleRef->GetEvent().EventName))
					{
						return LOCTEXT("IsEventPrivateInParent_Tooltip", "Event is private in the parent collection it overrides, so it stays private here.");
					}
					if (const USubsonicEventCollection* Collection = GetEventCollection())
					{
						if (const FSubsonicEvent* Event = EventCollectionEditorPrivate::FindEffectiveEvent(*Collection, HandleRef->GetEvent().EventName))
						{
							if (Event->GetAccess() == ESubsonicMemberAccess::Public)
							{
								return LOCTEXT("IsEventPublic_Tooltip", "Event can be executed from outside of internal actions (i.e. Blueprint or code).");
							}
						}
					}
					return LOCTEXT("IsEventPrivate_Tooltip", "Event can only be executed from actions contained in this event collection (i.e. not from Blueprint or code).");
				})
				.ForegroundColor(FSlateColor::UseForeground())
				.ContentPadding(0)
				.IsFocusable(false)
				[
					SNew(SImage)
					.Image_Lambda([this, HandleRef]()
					{
						if (const USubsonicEventCollection* Collection = GetEventCollection())
						{
							if (const FSubsonicEvent* Event = EventCollectionEditorPrivate::FindEffectiveEvent(*Collection, HandleRef->GetEvent().EventName); Event && Event->GetAccess() == ESubsonicMemberAccess::Public)
							{
								return FAppStyle::GetBrush("Kismet.VariableList.ExposeForInstance");
							}
						}

						return FAppStyle::GetBrush("Kismet.VariableList.HideForInstance");
					})
					.ColorAndOpacity(FSlateColor::UseForeground())
					.DesiredSizeOverride(FVector2D(16.f, 16.f))
				]
			];
			NameBox->AddSlot()
			.VAlign(VAlign_Center)
			.AutoWidth()
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				// Auto-audition is a per-collection editor preference, so the toggle stays enabled even on an
				// inherited (ancestor) row -- the child controls whether the event auto-fires in its own preview.
				// It is only disabled for Private events, which cannot auto-audition.
				.IsEnabled_Lambda([this, HandleRef]()
				{
					if (const USubsonicEventCollection* Collection = GetEventCollection())
					{
						if (const FSubsonicEvent* Event = EventCollectionEditorPrivate::FindEffectiveEvent(*Collection, HandleRef->GetEvent().EventName))
						{
							return Event->GetAccess() == ESubsonicMemberAccess::Public;
						}
					}
					return false;
				})
				.OnClicked_Lambda([this, HandleRef]()
				{
					// Auto-audition now lives in the definition's EventMetadata sidecar, not on FSubsonicEvent.
					// Writing the sidecar by name works for local and inherited rows alike.
					TransactEventCollection(LOCTEXT("ToggleAutoAudition", "Toggle event auto audition"), [&](FSubsonicEventCollectionDefinition& Definition)
					{
						const FName EventName = HandleRef->GetEvent().EventName;
						Definition.SetAutoAudition(EventName, !Definition.GetAutoAudition(EventName));
					});
					return FReply::Handled();
				})
				.ToolTipText_Lambda([this, HandleRef]()
				{
					if (const USubsonicEventCollection* Collection = GetEventCollection())
					{
						const FName EventName = HandleRef->GetEvent().EventName;
						if (Collection->GetDefinition().GetAutoAudition(EventName))
						{
							return LOCTEXT("AutoAuditionEnabled_Tooltip", "Auto Audition is enabled. Event will execute automatically when audition starts.");
						}
					}
					return LOCTEXT("AutoAuditionDisabled_Tooltip", "Auto Audition is disabled. Click to enable.");
				})
				.Visibility_Lambda([this, HandleRef, IsHovered]()
				{
					if (IsHovered())
					{
						return EVisibility::Visible;
					}

					if (const USubsonicEventCollection* Collection = GetEventCollection())
					{
						const FName EventName = HandleRef->GetEvent().EventName;
						if (Collection->GetDefinition().GetAutoAudition(EventName))
						{
							return EVisibility::Visible;
						}
					}
					return EVisibility::Hidden;
				})
				.ForegroundColor(FSlateColor::UseForeground())
				.ContentPadding(0)
				.IsFocusable(false)
				[
					SNew(SImage)
					.Image(&EventCollectionEditorPrivate::GetSlateBrushSafe("SubsonicEditor.Audition.Small"))
					.ColorAndOpacity_Lambda([this, HandleRef]() -> FSlateColor
					{
						if (const USubsonicEventCollection* Collection = GetEventCollection())
						{
							const FName EventName = HandleRef->GetEvent().EventName;
							if (Collection->GetDefinition().GetAutoAudition(EventName))
							{
								const ISlateStyle* SubsonicStyle = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle");
								if (ensureMsgf(SubsonicStyle, TEXT("Missing slate style 'SubsonicStyle'")))
								{
									return SubsonicStyle->GetSlateColor("SubsonicEditor.Color.Audition");
								}
							}
						}
						return FSlateColor::UseForeground();
					})
					.DesiredSizeOverride(FVector2D(16.f, 16.f))
				]
			];
			NameBox->AddSlot()
			.VAlign(VAlign_Center)
			.AutoWidth()
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.OnClicked_Lambda([this, HandleRef]()
				{
					ExecutePreviewEvent(HandleRef->GetEvent());
					return FReply::Handled();
				})
				.ToolTipText(LOCTEXT("Test Execute", "Execute the given event using the editor world as a test."))
				.ForegroundColor(FSlateColor::UseForeground())
				.ContentPadding(0)
				.IsFocusable(false)
				[
					SNew(SImage)
					.Image(&EventCollectionEditorPrivate::GetSlateBrushSafe("SubsonicEditor.Play.Small"))
					.ColorAndOpacity_Lambda([this, EventName = HandleRef->GetEvent().EventName]() -> FSlateColor
					{
						if (const double* LerpTime = EventExecuteLerpTimes.Find(EventName))
						{
							const double Elapsed = FMath::Max(0.0, FSlateApplication::Get().GetCurrentTime() - *LerpTime);
							if (Elapsed < EventCollectionEditorPrivate::IconLerpDuration)
							{
								const float Alpha = static_cast<float>(Elapsed / EventCollectionEditorPrivate::IconLerpDuration);
								const FLinearColor ForegroundColor = FStyleColors::Foreground.GetSpecifiedColor();
								return FSlateColor(FLinearColor::LerpUsingHSV(FLinearColor::Green, ForegroundColor, Alpha));
							}
						}
						return FSlateColor::UseForeground();
					})
					.DesiredSizeOverride(FVector2D(16.f, 16.f))
					.Visibility_Lambda([this, EventName = HandleRef->GetEvent().EventName, IsHovered]()
					{
						if (IsHovered())
						{
							return EVisibility::Visible;
						}

						if (const double* LerpTime = EventExecuteLerpTimes.Find(EventName))
						{
							const double Elapsed = FMath::Max(0.0, FSlateApplication::Get().GetCurrentTime() - *LerpTime);
							if (Elapsed < EventCollectionEditorPrivate::IconLerpDuration)
							{
								return EVisibility::Visible;
							}
						}
						return EVisibility::Hidden;
					})
				]
			];
		}

		// It takes the mouse, which it hands on, so the line is hovered across its gaps too.
		TSharedRef<SWidget> RowContent =
			SNew(SBox)
			.Visibility(EVisibility::Visible)
			.HAlign(HAlign_Fill)
			.VAlign(VAlign_Fill)
			.Padding(RowIndent, 5.0f, 5.0f, 5.0f)
			[
				SAssignNew(RowBox, SHorizontalBox)
				+ SHorizontalBox::Slot()
				.HAlign(HAlign_Left)
				.VAlign(VAlign_Fill)
				[ NameBox ]
			];
		*HeaderLine = RowContent;

		// Trailing slot: a delete (trash) button on local rows, replaced by a lock (override) / unlock
		// (revert) toggle on rows backed by an ancestor. Inherited action rows keep the trash glyph but
		// disabled (an inherited action cannot be deleted; override the owning event first).
		TSharedRef<SWidget> TrashOrToggleButton = SNullWidget::NullWidget;
		if (HandleVariant->IsEvent() && (bIsInherited || bIsOverridden))
		{
			const FName ToggleBrushName = bIsOverridden ? FName("DetailsView.OverrideHere") : FName("DetailsView.OverrideNone");
			const FText ToggleToolTip = bIsOverridden
				? FText::Format(LOCTEXT("RevertEventToolTip_Format", "Revert event '{0}' to inherited (remove the local override)"), FText::FromName(RowEventName))
				: FText::Format(LOCTEXT("OverrideEventToolTip_Format", "Override inherited event '{0}' to edit it locally"), FText::FromName(RowEventName));

			TrashOrToggleButton = SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.OnClicked_Lambda([this, HandleRef, bIsOverridden]()
				{
					if (bIsOverridden)
					{
						TransactEventCollection(LOCTEXT("RevertEventDesc", "Revert event to inherited"), [&](FSubsonicEventCollectionDefinition& Definition)
						{
							const FName EventName = HandleRef->GetEvent().EventName;
							Definition.RemoveEvent(HandleRef->GetEvent());
							// Drop any local auto-audition entry; the event reverts to inherited.
							Definition.SetAutoAudition(EventName, false);
						});

						// The local override is gone, so its per-user favorite (keyed to this collection) no
						// longer resolves; drop it to match the delete path and avoid an orphan.
						USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
						USubsonicEventCollection* OwningCollection = GetEventCollection();
						if (EditorSubsystem && OwningCollection)
						{
							EditorSubsystem->RemoveFavorite(FSoftObjectPath(OwningCollection), HandleRef->GetEvent().EventName);
						}
					}
					else
					{
						TransactEventCollection(LOCTEXT("OverrideEventDesc", "Override inherited event"), [&](FSubsonicEventCollectionDefinition& Definition)
						{
							EventCollectionEdits::OverrideInheritedEvent(*GetEventCollection(), Definition, HandleRef->GetEvent().EventName);
						});
					}
					RebuildEventTree(true /* bRebuildListView */);
					SyncCollectionToRegistry();
					return FReply::Handled();
				})
				.ToolTipText(ToggleToolTip)
				.ForegroundColor(FSlateColor::UseForeground())
				.ContentPadding(0)
				.IsFocusable(false)
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush(ToggleBrushName))
					.ColorAndOpacity(FSlateColor::UseForeground())
				];
		}
		else
		{
			TrashOrToggleButton = SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.IsEnabled(!bIsInherited)
				.OnClicked_Lambda([this, HandleRef]()
				{
					// This row, not the selection: the button is hover-revealed, so the row under the cursor
					// need not be the selected one.
					DeleteHandle(*HandleRef);
					return FReply::Handled();
				})
				.ToolTipText(HandleRef->IsEvent()
					? FText::Format(LOCTEXT("DeleteEventToolTip_Format", "Delete event '{0}' from Subsonic Event Collection"), FText::FromName(HandleRef->GetEvent().EventName))
					: LOCTEXT("DeleteActionToolTip_Format", "Delete action from event (or middle-click its header)"))
				.ForegroundColor(FSlateColor::UseForeground())
				.ContentPadding(0)
				.Visibility_Lambda([IsHovered]() { return IsHovered() ? EVisibility::Visible : EVisibility::Hidden; })
				.IsFocusable(false)
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.Delete"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				];
		}

		// Duplicate (copy) control: action rows only, revealed on hover beside delete. An event header has no
		// single action to copy, so it gets no duplicate button.
		TSharedRef<SWidget> DuplicateButton = SNullWidget::NullWidget;
		if (HandleVariant->IsAction())
		{
			DuplicateButton = SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.IsEnabled(!bIsInherited)
				.OnClicked_Lambda([this, HandleRef]()
				{
					DuplicateAction(HandleRef->GetAction());
					return FReply::Handled();
				})
				.ToolTipText(LOCTEXT("DuplicateActionToolTip", "Duplicate this action"))
				.ForegroundColor(FSlateColor::UseForeground())
				.ContentPadding(0)
				.IsFocusable(false)
				.Visibility_Lambda([IsHovered]() { return IsHovered() ? EVisibility::Visible : EVisibility::Hidden; })
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.Duplicate"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				];
		}

		// Favorite toggle: event rows only. A per-user favorite (machine-local, never checked in) that pins
		// the event to the top of the Add Event picker. The star reads filled when favorited and outline
		// otherwise, and is hidden on an unfavorited row until hovered (an event card header passes an
		// always-true hover predicate, so it shows there). Enabled on inherited rows too: a favorite is a
		// per-user view preference, not an edit, and keys against the authoring collection.
		TSharedRef<SWidget> FavoriteButton = SNullWidget::NullWidget;
		if (HandleVariant->IsEvent())
		{
			FavoriteButton = SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.OnClicked_Lambda([this, HandleRef]()
				{
					ToggleEventFavorite(HandleRef->GetEvent().EventName);
					return FReply::Handled();
				})
				.ToolTipText_Lambda([this, HandleRef]()
				{
					return IsEventFavorited(HandleRef->GetEvent().EventName)
						? LOCTEXT("RemoveFavoriteToolTip", "Remove this event from your favorites")
						: LOCTEXT("AddFavoriteToolTip", "Favorite this event so it pins to the top of the 'Copy Existing Event' menu");
				})
				.ForegroundColor(FSlateColor::UseForeground())
				.ContentPadding(0)
				.IsFocusable(false)
				.Visibility_Lambda([this, HandleRef, IsHovered]()
				{
					if (IsHovered())
					{
						return EVisibility::Visible;
					}
					return IsEventFavorited(HandleRef->GetEvent().EventName) ? EVisibility::Visible : EVisibility::Hidden;
				})
				[
					SNew(SImage)
					.Image_Lambda([this, HandleRef]() -> const FSlateBrush*
					{
						return FAppStyle::Get().GetBrush(IsEventFavorited(HandleRef->GetEvent().EventName) ? "Icons.Star" : "Icons.Star.Outline");
					})
					.ColorAndOpacity(FSlateColor::UseForeground())
				];
		}

		RowBox->AddSlot()
		.HAlign(HAlign_Right)
		.VAlign(VAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				FavoriteButton
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				DuplicateButton
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				TrashOrToggleButton
			]
		];

		// Action rows surface the reflected comment on the action's concrete struct as their tooltip;
		// rows with no action type set fall back to a placeholder.
		if (HandleVariant->IsAction())
		{
			RowContent->SetToolTipText(TAttribute<FText>::CreateLambda([this, HandleRef = HandleVariant.ToSharedRef()]()
			{
				if (const USubsonicEventCollection* TooltipCollection = GetEventCollection())
				{
					return EventCollectionEditorPrivate::GetActionTooltipText(*TooltipCollection, HandleRef->GetAction());
				}
				return LOCTEXT("ActionNotSet_Tooltip", "Action not set");
			}));
		}

		return RowContent;
	}

	TSharedRef<SWidget> FEventCollectionEditor::BuildEventCardHeader(const TSharedRef<FHandleVariant>& EventHandleRef, const TSharedRef<SWidget>& ParentRow)
	{
		const FName EventName = EventHandleRef->GetEvent().EventName;
		const bool bIsInherited = InheritedEventNames.Contains(EventName);
		const bool bIsOverridden = OverriddenEventNames.Contains(EventName);

		// Leading expand / collapse chevron. Toggles this event's entry in CollapsedEventNames; the card
		// body SBox visibility is bound to that set, so toggling needs no rebuild.
		TSharedRef<SHorizontalBox> NewCard = SNew(SHorizontalBox);

		NewCard->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(2.0f, 0.0f, 2.0f, 0.0f)
		[
			SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.ContentPadding(0.0f)
			.IsFocusable(false)
			.ToolTipText(LOCTEXT("ToggleEventExpansion_Tooltip", "Expand or collapse this event's actions"))
			.OnClicked_Lambda([this, EventName]()
			{
				if (CollapsedEventNames.Contains(EventName))
				{
					CollapsedEventNames.Remove(EventName);
				}
				else
				{
					CollapsedEventNames.Add(EventName);
				}

				RefreshEventListLayout();
				return FReply::Handled();
			})
			[
				SNew(SImage)
				.Image_Lambda([this, EventName]()
				{
					return CollapsedEventNames.Contains(EventName)
						? FAppStyle::Get().GetBrush("TreeArrow_Collapsed")
						: FAppStyle::Get().GetBrush("TreeArrow_Expanded");
				})
				.ColorAndOpacity(FSlateColor::UseForeground())
			]
		];

		NewCard->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(2.0f, 0.0f, 4.0f, 0.0f)
		[
			// Enable / disable the event. Disabling cascades to every action; an event with any enabled
			// action reads as enabled (see EventCollectionEditorPrivate::IsEventEnabled). Disablement is
			// editable only on the owning local collection, so the toggle is off for inherited events; it
			// is also off for an event with no actions, where the derived state has nothing to toggle.
			SNew(SCheckBox)
			.IsEnabled_Lambda([this, EventName, bIsInherited]()
			{
				if (bIsInherited)
				{
					return false;
				}
				const USubsonicEventCollection* Collection = GetEventCollection();
				const FSubsonicEvent* Event = Collection ? EventCollectionEditorPrivate::FindEffectiveEvent(*Collection, EventName) : nullptr;
				return Event != nullptr && !Event->GetActionCollection().IsEmpty();
			})
			.ToolTipText(LOCTEXT("ToggleEventEnabled_Tooltip", "Enable or disable this event and all of its actions"))
			.IsChecked_Lambda([this, EventName]()
			{
				const USubsonicEventCollection* Collection = GetEventCollection();
				return (Collection && EventCollectionEditorPrivate::IsEventEnabled(*Collection, EventName))
					? ECheckBoxState::Checked
					: ECheckBoxState::Unchecked;
			})
			.OnCheckStateChanged_Lambda([this, EventHandleRef](ECheckBoxState NewState)
			{
				const bool bEnable = NewState == ECheckBoxState::Checked;
				TransactEvent(EventHandleRef->GetEvent(), LOCTEXT("ToggleEventEnabled", "Toggle event enabled"), [bEnable](FSubsonicEvent& Event)
				{
					for (FSubsonicEventActionDefinition& Action : Event.GetMutableActionCollection())
					{
						Action.SetEnabled(bEnable);
					}
				});
			})
		];

		NewCard->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			SNew(SImage)
			.Image(FAppStyle::Get().GetBrush("GraphEditor.Event_16x"))
			.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
		];

		NewCard->AddSlot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			BuildRowContent(EventHandleRef, bIsInherited, bIsOverridden, [RowWeak = ParentRow.ToWeakPtr()]()
			{
				return RowWeak.IsValid() && RowWeak.Pin()->IsHovered();
			})
		];

		return NewCard;
	}

	TSharedRef<SWidget> FEventCollectionEditor::BuildEventOverflowMenu(FName EventName)
	{
		const bool bIsFavorited = IsEventFavorited(EventName);

		FMenuBuilder MenuBuilder(true /* bShouldCloseWindowAfterMenuSelection */, nullptr);
		MenuBuilder.AddMenuEntry(
			bIsFavorited ? LOCTEXT("RemoveFavorite", "Remove Favorite") : LOCTEXT("AddFavorite", "Favorite Event"),
			bIsFavorited
				? LOCTEXT("RemoveFavoriteMenuToolTip", "Remove this event from your favorites")
				: LOCTEXT("AddFavoriteMenuToolTip", "Favorite this event so it pins to the top of the 'Copy Existing Event' menu"),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), bIsFavorited ? "Icons.Star" : "Icons.Star.Outline"),
			FUIAction(FExecuteAction::CreateLambda([this, EventName]() { ToggleEventFavorite(EventName); })));

		return MenuBuilder.MakeWidget();
	}

	FSoftObjectPath FEventCollectionEditor::GetFavoriteCollectionForEvent(FName EventName) const
	{
		USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return FSoftObjectPath();
		}
		return EventCollectionEdits::GetFavoriteCollection(*Collection, EventName);
	}

	bool FEventCollectionEditor::IsEventFavorited(FName EventName) const
	{
		const USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
		return EditorSubsystem && EditorSubsystem->IsEventFavorited(GetFavoriteCollectionForEvent(EventName), EventName);
	}

	void FEventCollectionEditor::ToggleEventFavorite(FName EventName)
	{
		if (USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr)
		{
			EditorSubsystem->ToggleEventFavorite(GetFavoriteCollectionForEvent(EventName), EventName);
		}
	}

	void FEventCollectionEditor::SyncCollectionToRegistry() const
	{
		USubsonicEventCollection* Collection = GetEventCollection();
		USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
		if (Collection && EditorSubsystem)
		{
			EditorSubsystem->UpdateCollection(*Collection);
		}
	}

	TSharedRef<SWidget> FEventCollectionEditor::BuildAddActionButton(const TSharedRef<FHandleVariant>& EventHandleRef)
	{
		const FName EventName = EventHandleRef->GetEvent().EventName;
		const bool bIsInherited = InheritedEventNames.Contains(EventName);

		if (bIsInherited)
		{
			return SNullWidget::NullWidget;
		}

		const Core::FEventHandle EventHandle = EventHandleRef->GetEvent();
		return SNew(SComboButton)
			.HasDownArrow(false)
			.IsEnabled(!bIsInherited)
			.ContentPadding(FMargin(4.0f, 4.0f, 6.0f, 4.0f))
			.ToolTipText(LOCTEXT("AddActionButton_Tooltip", "Add an action to this event"))
			.OnGetMenuContent_Lambda([this, EventHandle]()
			{
				return BuildActionTypeMenu(nullptr, SSubsonicSelectActionMenu::FOnActionStructPicked::CreateLambda([this, EventHandle](const UScriptStruct& ActionStruct)
				{
					AddActionOfType(EventHandle, &ActionStruct);
				}));
			})
			.ButtonContent()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 2.0f, 0.0f)
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.Plus"))
					.DesiredSizeOverride(FVector2D(14.0f, 14.0f))
					.ColorAndOpacity(FStyleColors::AccentGreen)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("AddActionButton", "Add Action"))
					.Font(FAppStyle::Get().GetFontStyle("NormalFontBold"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Fill)
				.Padding(6.0f, 2.0f, 6.0f, 2.0f)
				[
					SNew(SSeparator)
					.Orientation(Orient_Vertical)
					.Thickness(1.0f)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.ChevronDown"))
					.DesiredSizeOverride(FVector2D(16.0f, 16.0f))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			];
	}

	TSharedRef<SWidget> FEventCollectionEditor::BuildActionTypeMenu(const UScriptStruct* SelectedActionStruct, SSubsonicSelectActionMenu::FOnActionStructPicked OnPicked)
	{
		TArray<const UScriptStruct*> ActionStructs;
		if (USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr)
		{
			EditorSubsystem->ForEachActionStruct([&ActionStructs](const UScriptStruct& ActionStruct)
			{
				ActionStructs.Add(&ActionStruct);
			});
		}

		return SNew(SSubsonicSelectActionMenu)
			.ActionStructs(MoveTemp(ActionStructs))
			.SelectedActionStruct(SelectedActionStruct)
			.OnActionStructPicked(MoveTemp(OnPicked));
	}

	TSharedRef<ITableRow> FEventCollectionEditor::OnEventList_GenerateCard(TSharedPtr<FHandleVariant> EventHandle, const TSharedRef<STableViewBase>& TableView)
	{
		TSharedRef<SHandleVariantTableRow> CardRow = SNew(SHandleVariantTableRow, TableView)
			.ShowSelection(false)
			.Padding(FMargin(4.f, 4.f, 4.f, 0.f))
			.OnCanAcceptDrop(this, &FEventCollectionEditor::HandleRow_CanAcceptDrop)
			.OnAcceptDrop(this, &FEventCollectionEditor::HandleRow_AcceptDrop);

		if (!EventHandle.IsValid() || !EventHandle->IsEvent())
		{
			return CardRow;
		}

		const FName EventName = EventHandle->GetEvent().EventName;

		// Each event card owns a nested list of its action rows, sourced from the event handle's own
		// action-handle array. That address is stable and kept alive by this card (the lambdas below
		// capture EventHandle), so a tree rebuild -- which allocates fresh handles -- never frees the
		// storage a still-live card is reading. The list is registered so single selection can be
		// coordinated across every card and the outer event list (see the selection handlers below).
		// Rows reuse OnEventTree_GenerateRow to keep one row builder and drag/drop path.
		TSharedRef<SListView<TSharedPtr<FHandleVariant>>> ActionList = SNew(SListView<TSharedPtr<FHandleVariant>>)
			.ListItemsSource(&EventHandle->GetActionRowHandles())
			.OnGenerateRow(this, &FEventCollectionEditor::OnEventTree_GenerateRow)
			.OnSelectionChanged(this, &FEventCollectionEditor::OnActionList_SelectionChanged)
			.OnContextMenuOpening(this, &FEventCollectionEditor::BuildEventTreeContextMenu)
			.OnKeyDownHandler(this, &FEventCollectionEditor::HandleEventTreeKeyDown)
			.OnItemsRebuilt(this, &FEventCollectionEditor::OnActionListRowsGenerated)
			.SelectionMode(ESelectionMode::Single);

		ActionListViews.Add(EventName, ActionList);

		CardRow->SetContent(
			SNew(SSubsonicEventCard)
			.IsSelected_Lambda([this, EventHandle]()
			{
				return EventListView.IsValid() && EventListView->GetSelectedItems().Contains(EventHandle);
			})
			.HeaderContent()
			[
				BuildEventCardHeader(EventHandle.ToSharedRef(), CardRow)
			]
			.BodyContent()
			[
				SNew(SBox)
				.Visibility_Lambda([this, EventName]()
				{
					return CollapsedEventNames.Contains(EventName) ? EVisibility::Collapsed : EVisibility::Visible;
				})
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					.HAlign(HAlign_Left)
					.Padding(0.0f, 4.0f, 4.0f, 6.0f)
					[
						BuildAddActionButton(EventHandle.ToSharedRef())
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						ActionList
					]
				]
			]
		);

		return CardRow;
	}

	void FEventCollectionEditor::OnEventList_SelectionChanged(TSharedPtr<FHandleVariant> EventHandle, ESelectInfo::Type SelectInfo)
	{
		if (bIsSyncingSelection)
		{
			return;
		}

		// A null handle with Direct select info is selection lost to a list rebuild (handles are
		// recreated each RebuildEventTree); ignore it so the Inspector stays on the last selection.
		// A null handle with OnMouseClick is a genuine empty-space deselect and falls through to clear.
		if (!EventHandle.IsValid() && SelectInfo != ESelectInfo::OnMouseClick)
		{
			return;
		}

		// Selecting an event clears every action list so only one row is highlighted at a time.
		bIsSyncingSelection = true;
		for (const TPair<FName, TWeakPtr<SListView<TSharedPtr<FHandleVariant>>>>& ActionListPair : ActionListViews)
		{
			if (const TSharedPtr<SListView<TSharedPtr<FHandleVariant>>> ActionList = ActionListPair.Value.Pin())
			{
				ActionList->ClearSelection();
			}
		}
		bIsSyncingSelection = false;

		OnEventTree_RowSelected(EventHandle, SelectInfo);
	}

	void FEventCollectionEditor::OnActionList_SelectionChanged(TSharedPtr<FHandleVariant> ActionHandle, ESelectInfo::Type SelectInfo)
	{
		if (bIsSyncingSelection)
		{
			return;
		}

		// A null handle with Direct select info is selection lost to a list rebuild; ignore it. A null
		// handle with OnMouseClick is a genuine empty-space deselect and falls through to clear.
		if (!ActionHandle.IsValid() && SelectInfo != ESelectInfo::OnMouseClick)
		{
			return;
		}

		// Selecting an action clears the event list and every other action list, leaving the source
		// list untouched so its highlight survives.
		bIsSyncingSelection = true;
		if (EventListView.IsValid())
		{
			EventListView->ClearSelection();
		}
		for (const TPair<FName, TWeakPtr<SListView<TSharedPtr<FHandleVariant>>>>& ActionListPair : ActionListViews)
		{
			if (const TSharedPtr<SListView<TSharedPtr<FHandleVariant>>> ActionList = ActionListPair.Value.Pin())
			{
				if (!ActionList->GetSelectedItems().Contains(ActionHandle))
				{
					ActionList->ClearSelection();
				}
			}
		}
		bIsSyncingSelection = false;

		OnEventTree_RowSelected(ActionHandle, SelectInfo);
	}

	void FEventCollectionEditor::ClearEventTreeSelection(ESelectInfo::Type SelectInfo)
	{
		// A background click drops the event list's own selection but not one held by an action card's
		// nested list, which the click never reached. Both are swept here rather than reasoning about
		// which list the click landed in, with the per-list callbacks suppressed so the routing happens
		// once at the end -- and not at all when there was nothing selected to drop.
		bool bClearedSelection = false;

		bIsSyncingSelection = true;
		if (EventListView.IsValid() && EventListView->GetNumItemsSelected() > 0)
		{
			EventListView->ClearSelection();
			bClearedSelection = true;
		}
		for (const TPair<FName, TWeakPtr<SListView<TSharedPtr<FHandleVariant>>>>& ActionListPair : ActionListViews)
		{
			const TSharedPtr<SListView<TSharedPtr<FHandleVariant>>> ActionList = ActionListPair.Value.Pin();
			if (ActionList.IsValid() && ActionList->GetNumItemsSelected() > 0)
			{
				ActionList->ClearSelection();
				bClearedSelection = true;
			}
		}
		bIsSyncingSelection = false;

		if (bClearedSelection)
		{
			OnEventTree_RowSelected(nullptr, SelectInfo);
		}
	}

	void FEventCollectionEditor::OnEventTree_RowSelected(TSharedPtr<FHandleVariant> HandleVariant, ESelectInfo::Type SelectInfo)
	{
		// The user's choice wins over a selection still waiting for its row.
		if (SelectInfo != ESelectInfo::Direct)
		{
			PendingActionSelection = { };
		}

		// The Details panel shows one selection; an event or action takes it back from an audio object.
		if (HandleVariant.IsValid() && bIsInspectingAudioObject)
		{
			if (VariablesView.IsValid())
			{
				VariablesView->ClearAudioObjectSelection();
			}
			ShowAudioObjectInDetails(NAME_None);
		}

		if (TreeDetailsView.IsValid())
		{
			if (!HandleVariant.IsValid())
			{
				// Deselect: clear the target so the Inspector customization finds no effective event and
				// renders empty.
				TreeDetailsView->Event = NAME_None;
				TreeDetailsView->ActionIndex = INDEX_NONE;
			}
			else if (HandleVariant->IsAction())
			{
				const FActionHandle ActionHandle = HandleVariant->GetAction();
				TreeDetailsView->Event = ActionHandle.Event.EventName;
				TreeDetailsView->ActionIndex = ActionHandle.Index;
			}
			else
			{
				TreeDetailsView->Event = HandleVariant->GetEvent().EventName;
				TreeDetailsView->ActionIndex = INDEX_NONE;
			}

			USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
			const USubsonicEventCollection* Collection = GetEventCollection();
			if (EditorSubsystem && Collection)
			{
				const FActionHandle Selection { .Event = { .Collection = Collection->GetHandle(), .EventName = TreeDetailsView->Event }, .Index = TreeDetailsView->ActionIndex };
				EditorSubsystem->SetSelection(*this, *Collection, Selection);
			}
		}

		if (EventTreeInspectorView.IsValid())
		{
			EventTreeInspectorView->ForceRefresh();
		}

		// Only a selection the user drove moves the foreground tab. Direct means code set the
		// selection -- restoring it after a rebuild, or following a binding chip -- and yanking the
		// tab stack out from under the user on every edit would be worse than leaving it alone.
		if (SelectInfo != ESelectInfo::Direct)
		{
			ForegroundTab(HandleVariant.IsValid()
				? EventCollectionEditorPrivate::TabName_Details
				: EventCollectionEditorPrivate::TabName_Analyzers);
		}
	}

	void FEventCollectionEditor::SelectEventInTree(FName EventName)
	{
		if (!EventListView.IsValid())
		{
			return;
		}
		for (const TSharedPtr<FHandleVariant>& Handle : EventTreeRootHandles)
		{
			if (Handle.IsValid() && Handle->IsEvent() && Handle->GetEvent().EventName == EventName)
			{
				EventListView->SetSelection(Handle, ESelectInfo::Direct);
				EventListView->RequestScrollIntoView(Handle);

				// The pending restore would otherwise scroll back from the first card.
				PendingEventListScrollOffset.Reset();
				return;
			}
		}
	}

	void FEventCollectionEditor::ExpandAllEvents()
	{
		CollapsedEventNames.Reset();
		for (const TSharedPtr<FHandleVariant>& RootHandle : EventTreeRootHandles)
		{
			if (!RootHandle.IsValid())
			{
				continue;
			}

			for (const TSharedPtr<FHandleVariant>& ActionRowHandle : RootHandle->GetActionRowHandles())
			{
				if (ActionRowHandle.IsValid() && ActionRowHandle->GetCustomization().IsValid())
				{
					if (const Core::FSubsonicEventActionBase* ExpansionKey = GetActionBodyExpansionKey(*ActionRowHandle))
					{
						ActionBodyExpansionOverrides.Add(ExpansionKey, true);
					}
				}
			}
		}

		RefreshEventListLayout();
	}

	void FEventCollectionEditor::RefreshEventListLayout()
	{
		// A user's expand or collapse keeps whatever offset results.
		PendingEventListScrollOffset.Reset();
		if (EventListView.IsValid())
		{
			EventListView->RequestListRefresh();
		}
	}

	void FEventCollectionEditor::OnActionListRowsGenerated()
	{
		if (!EventListView.IsValid())
		{
			return;
		}

		const bool bWasSnappedToTop = EventListView->GetScrollOffset() == 0.0f;
		if (bWasSnappedToTop && PendingEventListScrollOffset.IsSet())
		{
			EventListView->SetScrollOffset(PendingEventListScrollOffset.GetValue());
		}
		EventListView->RequestListRefresh();
	}

	void FEventCollectionEditor::OnEventListRowsGenerated()
	{
		if (EventListView.IsValid() && EventListView->GetScrollOffset() > 0.0f)
		{
			PendingEventListScrollOffset.Reset();
		}
	}

	void FEventCollectionEditor::CollapseAllEvents()
	{
		CollapsedEventNames.Reset();
		for (const TSharedPtr<FHandleVariant>& RootHandle : EventTreeRootHandles)
		{
			if (!RootHandle.IsValid() || !RootHandle->IsEvent())
			{
				continue;
			}

			CollapsedEventNames.Add(RootHandle->GetEvent().EventName);
			for (const TSharedPtr<FHandleVariant>& ActionRowHandle : RootHandle->GetActionRowHandles())
			{
				if (ActionRowHandle.IsValid() && ActionRowHandle->GetCustomization().IsValid())
				{
					if (const Core::FSubsonicEventActionBase* ExpansionKey = GetActionBodyExpansionKey(*ActionRowHandle))
					{
						ActionBodyExpansionOverrides.Add(ExpansionKey, false);
					}
				}
			}
		}

		RefreshEventListLayout();
	}

	void FEventCollectionEditor::ForegroundTab(FName TabName) const
	{
		if (!TabManager.IsValid())
		{
			return;
		}

		// Deliberately not TryInvokeTab, which would reopen a tab the user closed. SetDirectly rather
		// than UserClickedOnTab so the tab surfaces without taking keyboard focus off the event tree,
		// whose command list is gated on holding it.
		if (const TSharedPtr<SDockTab> Tab = TabManager->FindExistingLiveTab(FTabId(TabName)))
		{
			Tab->ActivateInParent(ETabActivationCause::SetDirectly);
		}
	}

	void FEventCollectionEditor::TryInvokeTab(FName TabName) const
	{
		if (TabManager.IsValid())
		{
			TabManager->TryInvokeTab(TabName);
		}
	}

	void FEventCollectionEditor::RefreshValidationDiagnostics()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEventCollectionEditor::RefreshValidationDiagnostics);

		using namespace UE::Subsonic::Core;

		ActionDiagnostics.Reset();
		EventDiagnostics.Reset();
		bHasValidationFindings = false;

		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		Validation::FPassContext PassContext;
		PassContext.bCheckInheritance = true;

		TArray<Validation::FSubsonicDataValidationContext> Findings;
		Validation::ValidateDefinition(Collection->GetDefinition(), PassContext, Findings);

		const FCollectionHandle CollectionHandle = Collection->GetHandle();
		for (const Validation::FSubsonicDataValidationContext& Finding : Findings)
		{
			// Info findings are advisory: they mark no row and leave the transport reading valid.
			if (Finding.Severity == Validation::ESeverity::Info)
			{
				continue;
			}

			bHasValidationFindings = true;

			if (Finding.EventName.IsNone())
			{
				continue;
			}

			// One row can collect several findings: it reports the worst severity and stacks the messages
			// that carry text into its tooltip. Severity accumulates independently of the text, so a finding
			// that carries no message still raises the row.
			FActionDiagnostic* DiagnosticPtr = nullptr;
			if (Finding.ActionIndex == INDEX_NONE)
			{
				DiagnosticPtr = &EventDiagnostics.FindOrAdd(Finding.EventName);
			}
			else
			{
				const FActionHandle ActionHandle
				{
					.Event = { .Collection = CollectionHandle, .EventName = Finding.EventName },
					.Index = Finding.ActionIndex
				};
				DiagnosticPtr = &ActionDiagnostics.FindOrAdd(ActionHandle);
			}

			FActionDiagnostic& Diagnostic = *DiagnosticPtr;
			if (Finding.Severity > Diagnostic.Severity)
			{
				Diagnostic.Severity = Finding.Severity;
			}

			if (!Finding.Message.IsEmpty())
			{
				Diagnostic.Message = Diagnostic.Message.IsEmpty()
					? Finding.Message
					: FText::Format(LOCTEXT("DiagnosticMessageJoin", "{0}\n{1}"), Diagnostic.Message, Finding.Message);
			}
		}
	}

	const FEventCollectionEditor::FActionDiagnostic* FEventCollectionEditor::FindEventDiagnostic(FName EventName) const
	{
		return EventDiagnostics.Find(EventName);
	}

	const FEventCollectionEditor::FActionDiagnostic* FEventCollectionEditor::FindActionDiagnostic(const Core::FActionHandle& ActionHandle) const
	{
		return ActionDiagnostics.Find(ActionHandle);
	}

	void FEventCollectionEditor::RebuildEventTree(bool bRebuildListView)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEventCollectionEditor::RebuildEventTree);

		// Renamed, added and removed events and actions change what the Variables tab's audio object rows show.
		ScheduleAudioObjectsRefresh();

		ActionListViews.Reset();
		EventTreeRootHandles.Reset();
		InheritedEventNames.Reset();
		OverriddenEventNames.Reset();

		if (!GEditor)
		{
			return;
		}

		USubsonicEventCollection* EventCollection = GetEventCollection();
		if (!EventCollection)
		{
			return;
		}

		// Remove Lerp entries for events no longer in the effective set (renamed, deleted, or an
		// inherited source removed). Membership is the effective view so an inherited event's
		// play-flash state is not evicted on every rebuild.
		if (EventExecuteLerpTimes.Num() > 0)
		{
			for (auto It = EventExecuteLerpTimes.CreateIterator(); It; ++It)
			{
				if (!EventCollectionEditorPrivate::FindEffectiveEvent(*EventCollection, It->Key))
				{
					It.RemoveCurrent();
				}
			}
		}

		FPropertyEditorModule& PropertyEditor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
		CollectionView = PropertyEditor.CreateSingleProperty(EventCollection, USubsonicEventCollection::GetDefinitionPropertyName(), { });

		// Seed root handles from the EFFECTIVE event set (local + inherited) so inherited ancestor
		// events render in the tree. Inherited-only names are tracked in InheritedEventNames; local
		// names that shadow an ancestor entry are tracked in OverriddenEventNames. The row generator
		// reads both to render inherited rows disabled and drive the lock / revert toggle.
		struct FEffectiveEventEntry
		{
			FName EventName;
			const FSubsonicEvent* Event = nullptr;
			bool bIsInherited = false;
		};

		const FSubsonicEventCollectionDefinition& Definition = EventCollection->GetDefinition();

		TArray<FEffectiveEventEntry> SortedEvents;
		TSet<const Core::FSubsonicEventActionBase*> LiveActions;
		Definition.ForEachEffectiveEvent(
		[this, &SortedEvents, &LiveActions](FName EventName, const FSubsonicEvent& Event, bool bIsInherited, const Core::FEventCollectionAncestorMetadata&)
		{
			for (const FSubsonicEventActionDefinition& Action : Event.GetActionCollection())
			{
				LiveActions.Add(Action.GetAction().GetPtr());
			}

			const bool bPassesFilter = EventViewFilter.IsEmpty()
				// Always surface a just-added event awaiting rename, even under an active filter, so it
				// is visible and its row generates (the rename focus depends on the row existing).
				|| EventName == PendingRenameEventName
				// Likewise the event of an action whose name is being asked for: the selector that asks lives on the
				// action's row, and a retype can take the event out of the filter.
				|| (ActionNameRequest.IsSet() && EventName == ActionNameRequest->Action.Event.EventName)
				|| EventName.ToString().Contains(EventViewFilter)
				|| Event.GetActionCollection().ContainsByPredicate([this](const FSubsonicEventActionDefinition& Action)
				{
					const UScriptStruct* Struct = Action.GetAction().GetScriptStruct();
					return Struct && Struct->GetDisplayNameText().ToString().Contains(EventViewFilter);
				});
			if (!bPassesFilter)
			{
				return;
			}

			SortedEvents.Add({ EventName, &Event, bIsInherited });
			if (bIsInherited)
			{
				InheritedEventNames.Add(EventName);
			}
		});

		for (TMap<const Core::FSubsonicEventActionBase*, bool>::TIterator It = ActionBodyExpansionOverrides.CreateIterator(); It; ++It)
		{
			if (!LiveActions.Contains(It.Key()))
			{
				It.RemoveCurrent();
			}
		}

		// A local event whose name also exists in an ancestor is an override (not purely local).
		for (const TPair<FName, FSubsonicEvent>& LocalEvent : Definition.GetEvents())
		{
			for (const FSubsonicEventCollectionDefinition* Ancestor : Definition.GetEffectiveAncestors())
			{
				if (Ancestor && Ancestor->FindEvent(LocalEvent.Key))
				{
					OverriddenEventNames.Add(LocalEvent.Key);
					break;
				}
			}
		}

		SortedEvents.Sort([](const FEffectiveEventEntry& A, const FEffectiveEventEntry& B)
		{
			return A.EventName.LexicalLess(B.EventName);
		});
		for (const FEffectiveEventEntry& Entry : SortedEvents)
		{
			FHandleVariant EventVariant;
			const FEventHandle EventHandle = { .Collection = EventCollection->GetHandle(), .EventName = Entry.EventName };
			EventVariant.Set(EventHandle);
			TSharedPtr<FHandleVariant> EventPtr = MakeShared<FHandleVariant>(MoveTemp(EventVariant));
			EventTreeRootHandles.Add(EventPtr);

			TArray<TSharedPtr<FHandleVariant>>& ChildHandles = EventPtr->GetActionRowHandles();
			int32 ActionIndex = 0;
			for (const FSubsonicEventActionDefinition& ActionDefinition : Entry.Event->GetActionCollection())
			{
				FHandleVariant ActionVariant;
				const FActionHandle ActionHandle = { .Event = EventHandle, .Index = ActionIndex++ };
				ActionVariant.Set(ActionHandle);
				const TSharedRef<FHandleVariant> ActionPtr = MakeShared<FHandleVariant>(MoveTemp(ActionVariant));

				// Built after the handle exists so the row-select request can reach it.
				const UScriptStruct* ActionStruct = ActionDefinition.GetAction().GetScriptStruct();
				if (TSharedPtr<ISubsonicActionEventViewCustomization> Customization = FSubsonicActionEventViewRegistry::Get().MakeCustomization(ActionStruct))
				{
					FActionEventViewContext Context;
					Context.ActionHandle = ActionHandle;
					Context.bIsReadOnly = Entry.bIsInherited;
					Context.Collection = EventCollection;
					Context.OnMutated = FOnActionEventViewMutated::CreateSP(this, &FEventCollectionEditor::HandleActionEventViewMutated);
					Context.OnConfirmBindingEdit = FOnConfirmBindingEdit::CreateSP(this, &FEventCollectionEditor::ConfirmBindingEdit);
					Context.OnRequestRefresh = FSimpleDelegate::CreateSP(this, &FEventCollectionEditor::RequestActionEventViewRefresh);
					Context.OnRequestSelectRow = FSimpleDelegate::CreateSP(this, &FEventCollectionEditor::SelectActionRowInList, ActionPtr.ToWeakPtr());
					Context.OnGetAuditionDeviceId = FOnGetAuditionDeviceId::CreateSPLambda(this, [this]()
					{
						return PreviewScene.IsValid() ? PreviewScene->GetAudioDeviceId() : static_cast<::Audio::FDeviceId>(INDEX_NONE);
					});
					Context.OnRequestName = FSimpleDelegate::CreateSPLambda(this, [this, ActionHandle]()
					{
						BeginActionNameRequest(ActionHandle);
					});
					ActionPtr->SetCustomization(MoveTemp(Customization), MoveTemp(Context));
				}

				ChildHandles.Add(ActionPtr);
			}
		}

		RefreshValidationDiagnostics();

		if (bRebuildListView && EventListView.IsValid())
		{
			EventListView->RequestListRefresh();

			// Fresh cards are measured before their nested action lists generate rows, so the first pass under-sizes them
			// and can snap the list to the top; OnActionListRowsGenerated re-measures and restores the offset.
			PendingEventListScrollOffset.Reset();
			const float ScrollOffset = EventListView->GetScrollOffset();
			if (ScrollOffset > 0.0f)
			{
				PendingEventListScrollOffset = ScrollOffset;
			}
		}
	}

	void FEventCollectionEditor::RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
	{
		WorkspaceMenuCategory = InTabManager->AddLocalWorkspaceMenuCategory(LOCTEXT("WorkspaceMenu_SubsonicEventCollectionEditor", "Subsonic EventCollection Editor"));

		FDetailsViewArgs DetailViewArgs;
		DetailViewArgs.bHideSelectionTip = true;
		DetailViewArgs.NotifyHook = this;

		FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");

		VariablesDetailsView = PropertyModule.CreateDetailView(DetailViewArgs);
		InTabManager->RegisterTabSpawner(EventCollectionEditorPrivate::TabName_Variables, FOnSpawnTab::CreateLambda([ViewRef = InitVariablesView()](const FSpawnTabArgs&)
		{
			return SNew(SDockTab).Label(LOCTEXT("SubsonicEventCollectionVariablesTitle", "Variables")) [ ViewRef ];
		}))
		.SetDisplayName(LOCTEXT("VariablesTab", "Variables"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef())
		.SetIcon(FSlateIcon("SubsonicStyle", "SubsonicEditor.Variables"));

		InTabManager->RegisterTabSpawner(EventCollectionEditorPrivate::TabName_References, FOnSpawnTab::CreateLambda([ViewRef = InitReferencesView()](const FSpawnTabArgs&)
		{
			return SNew(SDockTab).Label(LOCTEXT("SubsonicEventCollectionReferencesTitle", "References")) [ ViewRef ];
		}))
		.SetDisplayName(LOCTEXT("ReferencesTab", "References"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Layers"));

		InTabManager->RegisterTabSpawner(EventCollectionEditorPrivate::TabName_ContentBrowser, FOnSpawnTab::CreateLambda([](const FSpawnTabArgs&)
		{
			const TSharedRef<SDockTab> Tab = SNew(SDockTab)
				.Label(LOCTEXT("SubsonicEventCollectionContentBrowserTitle", "Content Browser"));

			Tab->SetContent(ContentBrowserTab::CreateContentBrowser(EventCollectionEditorPrivate::TabName_ContentBrowser, Tab));
			return Tab;
		}))
		.SetDisplayName(LOCTEXT("ContentBrowserTab", "Content Browser"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "ContentBrowser.TabIcon"));

		InTabManager->RegisterTabSpawner(EventCollectionEditorPrivate::TabName_EventTree, FOnSpawnTab::CreateLambda([ViewRef = InitEventTreeView()](const FSpawnTabArgs& Args)
		{
			return SNew(SDockTab).Label(LOCTEXT("SubsonicEventCollectionEventsTreeTitle", "Event Tree")) [ ViewRef ];
		}))
		.SetDisplayName(LOCTEXT("EventTreeTab", "Event Tree"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Outliner"));

		InTabManager->RegisterTabSpawner(EventCollectionEditorPrivate::TabName_Viewport, FOnSpawnTab::CreateLambda(
			[WeakEditor = TWeakPtr<FEventCollectionEditor>(SharedThis(this))](const FSpawnTabArgs&)
			{
				const TSharedRef<SDockTab> ViewportTab = SNew(SDockTab)
					.Label(LOCTEXT("SubsonicEventCollectionViewportTitle", "Viewport"));

				if (const TSharedPtr<FEventCollectionEditor> Editor = WeakEditor.Pin())
				{
					ViewportTab->SetContent(
						SAssignNew(Editor->ViewportWidget, SSubsonicEventCollectionViewport, Editor->GetOrCreatePreviewScene())
						.OnToggleAudition(FSimpleDelegate::CreateSP(Editor.ToSharedRef(), &FEventCollectionEditor::ToggleAudition)));
				}

				return ViewportTab;
			}))
		.SetDisplayName(LOCTEXT("ViewportTab", "Viewport"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Viewports"));

		DetailViewArgs.bAllowSearch = false;
		EventTreeInspectorView = PropertyModule.CreateDetailView(DetailViewArgs);
		InTabManager->RegisterTabSpawner(EventCollectionEditorPrivate::TabName_Details, FOnSpawnTab::CreateLambda([ViewRef = EventTreeInspectorView.ToSharedRef()](const FSpawnTabArgs&)
		{
			return SNew(SDockTab).Label(LOCTEXT("SubsonicEventCollectionInspectorTitle", "Details")) [ ViewRef ];
		}))
		.SetDisplayName(LOCTEXT("DetailsTab", "Details"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Details"));
		TWeakPtr<FEventCollectionEditor> WeakThis(SharedThis(this));
		EventTreeInspectorView->SetExtensionHandler(MakeShared<FSubsonicPropertyBindingExtension>(
			[WeakThis](FName EventName)
			{
				if (TSharedPtr<FEventCollectionEditor> Editor = WeakThis.Pin())
				{
					// None = collection level parameters, so just invoke/bring focus to that tab
					if (EventName.IsNone())
					{
						Editor->GetTabManager()->TryInvokeTab(EventCollectionEditorPrivate::TabName_Variables);
					}
					else
					{
						Editor->SelectEventInTree(EventName);
					}
				}
			},
			[WeakThis]()
			{
				const TSharedPtr<FEventCollectionEditor> Editor = WeakThis.Pin();
				return !Editor.IsValid() || Editor->ConfirmBindingEdit();
			}
		));

		InTabManager->RegisterTabSpawner(EventCollectionEditorPrivate::TabName_Analyzers, FOnSpawnTab::CreateLambda(
			[WeakEditor = TWeakPtr<FEventCollectionEditor>(SharedThis(this))](const FSpawnTabArgs& Args)
			{
				const TSharedRef<SDockTab> AnalyzerTab = SNew(SDockTab)
					.Label(LOCTEXT("SubsonicOutputTitle", "Output"));

				if (const TSharedPtr<FEventCollectionEditor> Editor = WeakEditor.Pin())
				{
					if (const TSharedPtr<FSubsonicSubmixAnalyzerRack> AnalyzerRack = Editor->GetOrCreateSubmixAnalyzerRack())
					{
						AnalyzerTab->SetContent(SNew(SSubsonicSubmixAnalyzer, AnalyzerRack.ToSharedRef(), AnalyzerTab, Args));
					}
				}

				return AnalyzerTab;
			}))
		.SetDisplayName(LOCTEXT("OutputTab", "Output"))
		.SetGroup(WorkspaceMenuCategory.ToSharedRef())
		.SetIcon(FSlateIcon("SubsonicStyle", "SubsonicEditor.Sliders"));

		FAssetEditorToolkit::RegisterTabSpawners(InTabManager);
	}

	void FEventCollectionEditor::UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
	{
		FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);

		InTabManager->UnregisterTabSpawner(EventCollectionEditorPrivate::TabName_Analyzers);
		InTabManager->UnregisterTabSpawner(EventCollectionEditorPrivate::TabName_ContentBrowser);
		InTabManager->UnregisterTabSpawner(EventCollectionEditorPrivate::TabName_Details);
		InTabManager->UnregisterTabSpawner(EventCollectionEditorPrivate::TabName_EventTree);
		InTabManager->UnregisterTabSpawner(EventCollectionEditorPrivate::TabName_References);
		InTabManager->UnregisterTabSpawner(EventCollectionEditorPrivate::TabName_Variables);
		InTabManager->UnregisterTabSpawner(EventCollectionEditorPrivate::TabName_Viewport);
	}

	FEventCollectionEditor::~FEventCollectionEditor()
	{
		if (USubsonicEventCollection* Collection = GetEventCollection())
		{
			Collection->GetMutableDefinition().GetOnStaleBindingsDetectedDelegate().Remove(StaleBindingsDelegateHandle);
			Collection->GetOnAncestorSignatureChangedDelegate().Remove(AncestorSignatureChangedHandle);
		}

		StopAudition();

		if (ApplicationActivationHandle.IsValid() && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().OnApplicationActivationStateChanged().Remove(ApplicationActivationHandle);
		}

		UE::Editor::PIE::OnShutdown.Remove(EndPIEHandle);

		USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
		if (EditorSubsystem)
		{
			EditorSubsystem->GetOnCollectionEditedDelegate().Remove(CollectionEditedHandle);
			EditorSubsystem->RemoveSelection(*this);
		}

		// The analyzer unregisters its patch from a submix on the preview device, so it goes first. The
		// two resets below only drop this toolkit's own references: the dock tab holds the widget, and
		// the widget and its viewport client hold the scene, so either may outlive the toolkit briefly.
		SubmixAnalyzerRack.Reset();
		ViewportWidget.Reset();
		PreviewScene.Reset();

		if (GEditor)
		{
			GEditor->UnregisterForUndo(this);
		}
	}

	void FEventCollectionEditor::InitBindings()
	{
		using namespace UE::Subsonic::Core;
		using namespace UE::Subsonic::Core::BindingUtils;

		USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
		Definition.RemoveStaleBindings(Collection->GetHandle());
		KnownParameterNames = EventCollectionEditorPrivate::GetLocalParameterNames(Definition);
		BindingUtils::FOnStaleBindingsDetected& StaleBindingsDelegate = Definition.GetOnStaleBindingsDetectedDelegate();
		StaleBindingsDelegate.Remove(StaleBindingsDelegateHandle);

		// Refresh this editor's views when an ANCESTOR collection changes. The collection fires
		// OnAncestorSignatureChanged after its inherited content is re-materialized by an ancestor edit
		// (USubsonicEventCollection::RefreshInheritedContent). Deferred to next tick so the rebuild runs
		// outside the originating collection's edit / undo dispatch.
		USubsonicEventCollection::FOnAncestorSignatureChanged& AncestorDelegate = Collection->GetOnAncestorSignatureChangedDelegate();
		AncestorDelegate.Remove(AncestorSignatureChangedHandle);
		AncestorSignatureChangedHandle = AncestorDelegate.AddSPLambda(this, [this](const USubsonicEventCollection&)
		{
			bIsSelectionRestorePending = true;
			RequestRefreshAllViews();
		});

		USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
		if (EditorSubsystem)
		{
			USubsonicEditorSubsystem::FOnCollectionEdited& EditedDelegate = EditorSubsystem->GetOnCollectionEditedDelegate();
			EditedDelegate.Remove(CollectionEditedHandle);
			CollectionEditedHandle = EditedDelegate.AddSP(this, &FEventCollectionEditor::HandleCollectionEdited);
		}

		// A card edit to a mix, or another subobject of the collection, goes through no action edit, so the row
		// diagnostics refresh here.
		FCoreUObjectDelegates::OnObjectPropertyChanged.AddSPLambda(this, [this](UObject* Object, FPropertyChangedEvent& PropertyChangedEvent)
		{
			const bool bIsInteractive = (PropertyChangedEvent.ChangeType & EPropertyChangeType::Interactive) != 0;
			const USubsonicEventCollection* EditedCollection = GetEventCollection();
			if (bIsInteractive || !Object || !EditedCollection)
			{
				return;
			}

			// A Details edit to the Variables tab, or a name edit (see AudioHandleTypes), lands on the collection itself.
			if (Object == EditedCollection)
			{
				RevertParameterNameClashes();
				RefreshValidationDiagnostics();
				ScheduleAudioObjectsRefresh();
				return;
			}

			const UObject* Outer = Object->GetOuter();
			const bool bIsCollectionSubobject = Outer == EditedCollection;
			const bool bIsMix = Object->IsA<USoundControlBusMix>();
			if (!bIsCollectionSubobject && !bIsMix)
			{
				return;
			}

			RefreshValidationDiagnostics();
		});

		// Register handler to show a confirmation dialog when a structural parameter change
		// (type or name change) would invalidate editor property bindings.
		StaleBindingsDelegateHandle = StaleBindingsDelegate.AddLambda([WeakCol = TWeakObjectPtr<USubsonicEventCollection>(Collection)](const FStaleBindingsMap& StaleBindings, EStaleBindingResponse& OutResponse)
		{
			// Ignore if another delegate handler responded that it reverted on stale binding detection.
			if (OutResponse != EStaleBindingResponse::Revert)
			{
				if (const USubsonicEventCollection* PinnedCol = WeakCol.Get())
				{
					BindingUtils::PromptForStaleBindings(PinnedCol->GetDefinition(), StaleBindings, OutResponse);
				}

				// Redoing the reverted parameter change would bring back the stale bindings that were declined. The same
				// edit can also clash with an event name (see RevertParameterNameClashes), and is undone once.
				if (OutResponse == EStaleBindingResponse::Revert)
				{
					EventCollectionEditorPrivate::UndoEditNextTick(TEXT("SubsonicEventCollectionEditor::UndoParameterTransaction"));
				}
			}
		});
	}

	void FEventCollectionEditor::Init(const EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& InitToolkitHost, USubsonicEventCollection& InEventCollection)
	{
		// Support undo/redo
		InEventCollection.SetFlags(RF_Transactional);

		if (GEditor)
		{
			GEditor->RegisterForUndo(this);
		}

		const TSharedRef<FTabManager::FLayout> StandaloneDefaultLayout = FTabManager::NewLayout("Standalone_SubsonicEventCollectionEditor_Layout_v19")
			->AddArea
			(
				FTabManager::NewPrimaryArea()
				->SetOrientation(Orient_Horizontal)
				->Split
				(
					FTabManager::NewSplitter()
					->SetOrientation(Orient_Vertical)
					->SetSizeCoefficient(0.25f)
					->Split
					(
						FTabManager::NewStack()
						->SetSizeCoefficient(0.4f)
						->AddTab(EventCollectionEditorPrivate::TabName_Viewport, ETabState::OpenedTab)
					)
					->Split
					(
						FTabManager::NewStack()
						->SetSizeCoefficient(0.6f)
						->AddTab(EventCollectionEditorPrivate::TabName_Variables, ETabState::OpenedTab)
						->AddTab(EventCollectionEditorPrivate::TabName_References, ETabState::OpenedTab)
						->AddTab(EventCollectionEditorPrivate::TabName_ContentBrowser, ETabState::SidebarTab, ESidebarLocation::Left, 0.25f)
						->SetForegroundTab(EventCollectionEditorPrivate::TabName_Variables)
					)
				)
				->Split
				(
					FTabManager::NewStack()
					->SetSizeCoefficient(0.5f)
					->AddTab(EventCollectionEditorPrivate::TabName_EventTree, ETabState::OpenedTab)
				)
				->Split
				(
					FTabManager::NewStack()
					->SetSizeCoefficient(0.25f)
					->AddTab(EventCollectionEditorPrivate::TabName_Details, ETabState::OpenedTab)
					->AddTab(EventCollectionEditorPrivate::TabName_Analyzers, ETabState::OpenedTab)
				)
			);

		FEventCollectionEditorCommands::Register();
		BuildTransport();

		{
			constexpr bool bCreateDefaultStandaloneMenu = true;
			constexpr bool bCreateDefaultToolbar = true;
			constexpr bool bToolbarFocusable = false;
			constexpr bool bUseSmallToolbarIcons = true;

			FAssetEditorToolkit::InitAssetEditor(
				Mode,
				InitToolkitHost,
				FName("SubsonicEventCollectionEditorApp"),
				StandaloneDefaultLayout,
				bCreateDefaultStandaloneMenu,
				bCreateDefaultToolbar,
				&InEventCollection,
				bToolbarFocusable,
				bUseSmallToolbarIcons);
		}

		USubsonicEventCollection* EventCollection = GetEventCollection();
		check(EventCollection);

		InitBindings();

		RebuildEventTree(true /* bRebuildListView */);

		if (VariablesDetailsView.IsValid())
		{
			VariablesView.Reset(NewObject<USubsonicCollectionVariablesView>());
			VariablesView->SetCollection(EventCollection);
			VariablesView->OnRenameAudioObject = FOnSubsonicAudioObjectRenamed::CreateSP(this, &FEventCollectionEditor::RenameAudioObject);
			VariablesView->OnAudioObjectSelectionChanged = FOnSubsonicAudioObjectAction::CreateSP(this, &FEventCollectionEditor::ShowAudioObjectInDetails);
			VariablesDetailsView->SetObject(VariablesView.Get());
		}

		if (EventTreeInspectorView.IsValid())
		{
			TreeDetailsView.Reset(NewObject<USubsonicEventTreeDetailsView>());
			TreeDetailsView->SetCollection(EventCollection);
			EventTreeInspectorView->SetObject(TreeDetailsView.Get());

			AudioObjectDetailsView.Reset(NewObject<USubsonicAudioObjectDetailsView>());
			AudioObjectDetailsView->SetCollection(EventCollection);
		}

		RegenerateMenusAndToolbars();
		const FEventCollectionEditorCommands& Commands = FEventCollectionEditorCommands::Get();
		ToolkitCommands->MapAction(
			Commands.StartAudition,
			FExecuteAction::CreateSP(this, &FEventCollectionEditor::StartAudition));

		ToolkitCommands->MapAction(
			Commands.StopAudition,
			FExecuteAction::CreateSP(this, &FEventCollectionEditor::StopAudition));

		ToolkitCommands->MapAction(
			Commands.ToggleAudition,
			FExecuteAction::CreateSP(this, &FEventCollectionEditor::ToggleAudition));

		BindEventTreeCommands();
	}

	TSharedRef<SWidget> FEventCollectionEditor::InitEventTreeView()
	{
		auto SetFilterString = [this](const FText& InFilterText)
		{
			EventViewFilter = InFilterText.ToString();
			RebuildEventTree(true /* bRebuildListView */);
		};

		using SEventListView = EventCollectionEditorPrivate::SBackgroundClickListView<TSharedPtr<FHandleVariant>>;
		const TSharedRef<SEventListView> EventList = SNew(SEventListView)
			.ListItemsSource(&EventTreeRootHandles)
			.OnGenerateRow(this, &FEventCollectionEditor::OnEventList_GenerateCard)
			.OnSelectionChanged(this, &FEventCollectionEditor::OnEventList_SelectionChanged)
			.OnContextMenuOpening(this, &FEventCollectionEditor::BuildEventTreeContextMenu)
			.OnKeyDownHandler(this, &FEventCollectionEditor::HandleEventTreeKeyDown)
			.OnItemsRebuilt(this, &FEventCollectionEditor::OnEventListRowsGenerated)
			.SelectionMode(ESelectionMode::Single);
		EventList->OnBackgroundClicked = FSimpleDelegate::CreateSP(this, &FEventCollectionEditor::ClearEventTreeSelection, ESelectInfo::OnMouseClick);
		EventListView = EventList;

		return SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.VAlign(VAlign_Center)
			.AutoWidth()
			.HAlign(HAlign_Right)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SButton)
					.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("ComboButton").ButtonStyle)
					.ContentPadding(FMargin(4.0f, 4.0f, 6.0f, 4.0f))
					.IsFocusable(false)
					.ToolTipText(LOCTEXT("AddEventToolTip", "Add a new event to the collection"))
					.OnClicked_Lambda([this]()
					{
						AddEvent();
						return FReply::Handled();
					})
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(0.0f, 0.0f, 2.0f, 0.0f)
						[
							SNew(SImage)
							.Image(FAppStyle::Get().GetBrush("Icons.Plus"))
							.DesiredSizeOverride(FVector2D(14.0f, 14.0f))
							.ColorAndOpacity(FStyleColors::AccentGreen)
						]
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						[
							SNew(STextBlock)
							.Text(LOCTEXT("AddEventButtonLabel", "Add Event"))
							.Font(FAppStyle::Get().GetFontStyle("NormalFontBold"))
						]
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SComboButton)
					.ComboButtonStyle(&FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("ComboButton"))
					.HasDownArrow(true)
					.ToolTipText(LOCTEXT("AddEventFromExistingToolTip", "Add an event copied from any collection"))
					.OnGetMenuContent_Lambda([this]()
					{
						return SNew(SSubsonicEventPickerMenu)
							.OnEventPicked(FOnSubsonicEventPicked::CreateSP(this, &FEventCollectionEditor::HandlePickEvent));
					})
				]
			]
			+ SHorizontalBox::Slot()
			.Padding(6.f)
			.FillWidth(1.0f)
			[
				SNew(SSearchBox)
				.HintText(LOCTEXT("SearchDetailsHint", "Search"))
				.OnTextChanged_Lambda(SetFilterString)
				.AddMetaData<FTagMetaData>(TEXT("Details.Search"))
			]

			+ SHorizontalBox::Slot()
			.VAlign(VAlign_Center)
			.HAlign(HAlign_Right)
			.AutoWidth()
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.OnClicked_Lambda([this]()
				{
					TransactEventCollection(LOCTEXT("ClearAllEventsDescription", "Clear all Subsonic Collection Events"), [&](Core::FSubsonicEventCollectionDefinition& Definition)
					{
						Definition.ClearEvents();
						if (const USubsonicEventCollection* EditedCollection = GetEventCollection())
						{
							EventCollectionEdits::ClearStaleBrowserPreviewEventsOfDescendants(*EditedCollection);
						}
						RebuildEventTree(true /* bRebuildListView */);
					});
					return FReply::Handled();
				})
				.ToolTipText(LOCTEXT("DeleteAllEventsToolTip", "Delete all events in collection"))
				.ForegroundColor(FSlateColor::UseForeground())
				.ContentPadding(0)
				.IsFocusable(false)
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.Delete"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
			+ SHorizontalBox::Slot()
			.VAlign(VAlign_Center)
			.HAlign(HAlign_Right)
			.AutoWidth()
			[
				SNew(SComboButton)
				.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButton")
				.HasDownArrow(false)
				.ContentPadding(0)
				.ForegroundColor(FSlateColor::UseForeground())
				.ToolTipText(LOCTEXT("EventTreeOptionsToolTip", "Event tree options"))
				.OnGetMenuContent_Lambda([this]()
				{
					FMenuBuilder MenuBuilder(true, nullptr);
					MenuBuilder.AddMenuEntry(
						LOCTEXT("ExpandAllEvents", "Expand All"),
						LOCTEXT("ExpandAllEvents_Tooltip", "Expand all events in the tree"),
						FSlateIcon(),
						FUIAction(FExecuteAction::CreateSP(this, &FEventCollectionEditor::ExpandAllEvents))
					);
					MenuBuilder.AddMenuEntry(
						LOCTEXT("CollapseAllEvents", "Collapse All"),
						LOCTEXT("CollapseAllEvents_Tooltip", "Collapse all events in the tree"),
						FSlateIcon(),
						FUIAction(FExecuteAction::CreateSP(this, &FEventCollectionEditor::CollapseAllEvents))
					);
					return MenuBuilder.MakeWidget();
				})
				.ButtonContent()
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.Filter"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		]
		+ SVerticalBox::Slot()
		// Fills the tab rather than hugging its rows, so the list keeps a background area below the last
		// card. Right-clicking there is the only way to reach Paste when no row is selected, which is the
		// whole of a collection with no events yet. It also lets the list scroll once the cards overflow.
		.FillHeight(1.0f)
		[
			EventList
		];
	}

	TSharedRef<SWidget> FEventCollectionEditor::InitVariablesView()
	{
		if (!VariablesDetailsView.IsValid())
		{
			return SNullWidget::NullWidget;
		}

		// Rows take the clicks meant for them, so a left click that reaches here landed beside them.
		return SNew(SBorder)
			.BorderImage(FAppStyle::GetNoBrush())
			.Padding(0.0f)
			.OnMouseButtonDown_Lambda([this](const FGeometry&, const FPointerEvent& MouseEvent)
			{
				if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && VariablesView.IsValid() && !VariablesView->GetSelectedAudioObject().IsNone())
				{
					VariablesView->SelectAudioObject(NAME_None);
				}
				return FReply::Unhandled();
			})
			[
				VariablesDetailsView.ToSharedRef()
			];
	}

	void FEventCollectionEditor::RenameAudioObject(const UScriptStruct& HandleType, FName OldName, FName NewName)
	{
		if (USubsonicEventCollection* Collection = GetEventCollection())
		{
			AudioHandleTypes::RenameHandle(*Collection, HandleType, OldName, NewName);
		}
	}

	void FEventCollectionEditor::ScheduleAudioObjectsRefresh()
	{
		if (bIsAudioObjectsRefreshScheduled || !VariablesDetailsView.IsValid())
		{
			return;
		}

		bIsAudioObjectsRefreshScheduled = true;
		FTSTicker::GetCoreTicker().AddTicker(TEXT("SubsonicEventCollectionEditor::RefreshAudioObjects"), 0.0f, [WeakThis = TWeakPtr<FEventCollectionEditor>(SharedThis(this))](float)
		{
			if (const TSharedPtr<FEventCollectionEditor> Editor = WeakThis.Pin())
			{
				Editor->bIsAudioObjectsRefreshScheduled = false;
				Editor->RefreshAudioObjects();
			}
			return false;
		});
	}

	void FEventCollectionEditor::RefreshAudioObjects()
	{
		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection || !VariablesView.IsValid() || !VariablesDetailsView.IsValid())
		{
			return;
		}

		const TArray<FAudioObjectGroup> AudioObjects = CollectAudioObjects(*Collection);

		// A rename elsewhere, an undo or a deleted action can take the selected name away.
		const FName SelectedName = VariablesView->GetSelectedAudioObject();
		const bool bIsSelectionShown = Algo::AnyOf(AudioObjects, [SelectedName](const FAudioObjectGroup& Group)
		{
			return Algo::AnyOf(Group.AudioObjects, [SelectedName](const FAudioObject& AudioObject)
			{
				return AudioObject.Name == SelectedName;
			});
		});
		if (!SelectedName.IsNone() && !bIsSelectionShown)
		{
			VariablesView->SelectAudioObject(NAME_None);
		}

		// An edit can settle a name clash without changing an audio object, as an event rename away from a parameter's
		// name does, which changes only the parameter rows' findings.
		const TMap<FName, FRowDiagnostic> ParameterDiagnostics = CollectParameterDiagnostics(*Collection);
		if (AudioObjects != VariablesView->ShownAudioObjects || !ParameterDiagnostics.OrderIndependentCompareEqual(VariablesView->ShownParameterDiagnostics))
		{
			VariablesDetailsView->ForceRefresh();
		}

		// The Event Tree's rows read their findings live, but an edit that rebuilt the tree inside its transaction did so
		// before the handle sync that ends the transaction (see TransactEventCollection).
		RefreshValidationDiagnostics();

		if (bIsInspectingAudioObject && EventTreeInspectorView.IsValid())
		{
			EventTreeInspectorView->ForceRefresh();
		}
	}

	void FEventCollectionEditor::ShowAudioObjectInDetails(FName Name)
	{
		if (!EventTreeInspectorView.IsValid() || !AudioObjectDetailsView.IsValid() || !TreeDetailsView.IsValid())
		{
			return;
		}

		if (Name.IsNone())
		{
			if (bIsInspectingAudioObject)
			{
				bIsInspectingAudioObject = false;
				EventTreeInspectorView->SetObject(TreeDetailsView.Get(), true /* bForceRefresh */);
			}
			return;
		}

		// Cleared first: clearing reports an empty Event Tree selection, which would leave the panel showing nothing.
		ClearEventTreeSelection();
		AudioObjectDetailsView->Name = Name;
		bIsInspectingAudioObject = true;
		EventTreeInspectorView->SetObject(AudioObjectDetailsView.Get(), true /* bForceRefresh */);
		ForegroundTab(EventCollectionEditorPrivate::TabName_Details);
	}

	void FEventCollectionEditor::RevertParameterNameClashes()
	{
		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		const FSubsonicEventCollectionDefinition& Definition = Collection->GetDefinition();
		TSet<FName> ParameterNames = EventCollectionEditorPrivate::GetLocalParameterNames(Definition);
		FName ClashingName;
		for (const FName ParameterName : ParameterNames)
		{
			if (!KnownParameterNames.Contains(ParameterName) && Core::CollectionUtilities::FindNameInUse(Definition, ParameterName).Kind == Core::CollectionUtilities::FNameInUse::EKind::Event)
			{
				ClashingName = ParameterName;
				break;
			}
		}

		KnownParameterNames = MoveTemp(ParameterNames);
		if (ClashingName.IsNone())
		{
			return;
		}

		FNotificationInfo Info(FText::Format(LOCTEXT("ParameterNameClashUndone", "\"{0}\" is already the name of an event, and events and collection parameters need different names, so the edit was undone."), FText::FromName(ClashingName)));
		Info.ExpireDuration = 5.0f;
		FSlateNotificationManager::Get().AddNotification(Info);

		EventCollectionEditorPrivate::UndoEditNextTick(TEXT("SubsonicEventCollectionEditor::UndoParameterNameClash"));
	}

	TSharedRef<SWidget> FEventCollectionEditor::InitReferencesView()
	{
		USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return SNullWidget::NullWidget;
		}

		return SAssignNew(ReferencesWidget, SSubsonicCollectionReferences, *Collection)
			.OnAddCollection(FOnSubsonicCollectionPicked::CreateSP(this, &FEventCollectionEditor::AddCollectionReference))
			.OnRemoveCollection(FOnSubsonicCollectionReferenceRemoved::CreateSP(this, &FEventCollectionEditor::RemoveCollectionReference));
	}

	void FEventCollectionEditor::AddCollectionReference(const FSoftObjectPath& CollectionPath)
	{
		USubsonicEventCollection* Collection = GetEventCollection();
		USubsonicEventCollection* Reference = Cast<USubsonicEventCollection>(CollectionPath.TryLoad());
		if (!Collection || !Reference)
		{
			return;
		}

		// The picker filters candidates over the registry's soft-path graph, which trails an unsaved
		// reference edit made elsewhere. Re-run the engine's own predicate now the asset is resident: the
		// guard that would otherwise catch this drops the edge silently, with nothing to explain it.
		if (USubsonicEventCollection::WouldCreateCycle(*Collection, *Reference))
		{
			FNotificationInfo NotificationInfo(FText::Format(
				LOCTEXT("CyclicReferenceRejected", "'{0}' already inherits from this collection, so referencing it would form a cycle."),
				FText::FromString(CollectionPath.GetAssetName())));
			NotificationInfo.ExpireDuration = 5.0f;
			FSlateNotificationManager::Get().AddNotification(NotificationInfo);
			return;
		}

		TransactEventCollection(LOCTEXT("AddCollectionReferenceTransaction", "Add Collection Reference"),
			[Collection, Reference](FSubsonicEventCollectionDefinition& Definition)
			{
				Definition.AddReferencedCollection(TScriptInterface<Core::ISubsonicEventCollectionCore>(Reference));
				Definition.BindAllParameters();
				Collection->PropagateChangeToLoadedDescendants();
			});

		HandleCollectionReferencesChanged();
	}

	void FEventCollectionEditor::RemoveCollectionReference(USubsonicEventCollection& Reference)
	{
		USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		const uint32 ReferenceId = Reference.GetDefinition().GetCollectionId();
		TransactEventCollection(LOCTEXT("RemoveCollectionReferenceTransaction", "Remove Collection Reference"),
			[Collection, ReferenceId](FSubsonicEventCollectionDefinition& Definition)
			{
				Definition.RemoveReferencedCollectionById(ReferenceId);
				Definition.BindAllParameters();
				Collection->PropagateChangeToLoadedDescendants();
			});

		HandleCollectionReferencesChanged();
	}

	void FEventCollectionEditor::HandleCollectionReferencesChanged()
	{
		// The picker groups events by inheritance, so push the changed parent set into the registry for
		// the open collection instead of waiting for the asset to be saved.
		SyncCollectionToRegistry();

		// Deferred for the same reason the details-panel path defers: rebuilding a view inside the edit
		// that triggered it tears the panel down mid-walk.
		TWeakPtr<FEventCollectionEditor> WeakThis = SharedThis(this);
		FTSTicker::GetCoreTicker().AddTicker(TEXT("SubsonicEventCollectionEditor::RefreshOnReferencesChange"), 0.0f, [WeakThis](float)
		{
			if (TSharedPtr<FEventCollectionEditor> Editor = WeakThis.Pin())
			{
				Editor->RefreshAllViews();
			}
			return false;
		});
	}

	void FEventCollectionEditor::TransactEvent(const FEventHandle EventHandle, FText Description, TFunctionRef<void(Core::FSubsonicEvent&)> TransactionFunc) const
	{
		using namespace UE::Subsonic::Core;

		if (USubsonicEventCollection* Collection = GetEventCollection())
		{
			if (FSubsonicEvent* Event = Collection->GetMutableDefinition().FindMutableEvent(EventHandle))
			{
				FScopedTransaction Transaction(Description);
				Collection->Modify();
				TransactionFunc(*Event);
			}
		}
	}

	void FEventCollectionEditor::TransactEventCollection(FText Description, TFunctionRef<void(FSubsonicEventCollectionDefinition&)> TransactionFunc) const
	{
		if (USubsonicEventCollection* Collection = GetEventCollection())
		{
			UE::Subsonic::Editor::TransactEventCollection(Description, *Collection, TransactionFunc);
		}
	}

	USubsonicEventCollection* FEventCollectionEditor::GetEventCollection() const
	{
		return Cast<USubsonicEventCollection>(GetEditingObject());
	}

	FName FEventCollectionEditor::GetToolkitFName() const
	{
		return FEventCollectionEditor::EditorName;
	}

	FText FEventCollectionEditor::GetBaseToolkitName() const
	{
		return LOCTEXT("AppLabel", "Subsonic Event Collection Editor");
	}

	FString FEventCollectionEditor::GetWorldCentricTabPrefix() const
	{
		return LOCTEXT("WorldCentricTabPrefix", "Subsonic Event Collection ").ToString();
	}

	FLinearColor FEventCollectionEditor::GetWorldCentricTabColorScale() const
	{
		if (const ISlateStyle* Style = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle"))
		{
			return Style->GetColor("SubsonicEventCollection.Color");
		}

		return FLinearColor(0.3f, 0.2f, 0.5f, 0.5f);
	}

	const FSlateBrush* FEventCollectionEditor::GetDefaultTabIcon() const
	{
		if (const ISlateStyle* Style = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle"))
		{
			if (const FSlateBrush* Brush = Style->GetBrush("SubsonicEditor.SubsonicEventCollection.Icon"))
			{
				return Brush;
			}
		}

		if (const FSlateBrush* NoBrush = FAppStyle::GetBrush("NoBrush"))
		{
			return NoBrush;
		}

		static const FSlateBrush NullBrush;
		return &NullBrush;
	}

	FLinearColor FEventCollectionEditor::GetDefaultTabColor() const
	{
		if (const ISlateStyle* Style = FSlateStyleRegistry::FindSlateStyle("SubsonicStyle"))
		{
			return Style->GetColor("SubsonicEventCollection.Color");
		}

		return FAssetEditorToolkit::GetDefaultTabColor();
	}

	Core::FSubsonicEventActionDefinition* FEventCollectionEditor::InsertAction(const FEventCollectionEditor::FHandleVariant& InHandleVariant)
	{
		FSubsonicEventActionDefinition* NewAction= nullptr;

		const FText TransactionDesc = FText::Format(
			InHandleVariant.IsEvent()
			? LOCTEXT("AddActionToEndofEventToolTip_Format", "Add action to end of event '{0}' array")
			: LOCTEXT("InsertActionInEventToolTip_Format", "Insert new action in event '{0}' array"),
			FText::FromName(InHandleVariant.GetEvent().EventName));

		TransactEventCollection(TransactionDesc, [&](FSubsonicEventCollectionDefinition& Definition)
		{
			const FEventHandle& EventHandle = InHandleVariant.GetEvent();
			int32 InsertIndex = InHandleVariant.IsEvent() ? INDEX_NONE : InHandleVariant.GetAction().Index;
			NewAction = Definition.AddAction(EventHandle, InsertIndex);
		});

		return NewAction;
	}

	void FEventCollectionEditor::AddActionOfType(const Core::FEventHandle EventHandle, const UScriptStruct* ActionStruct)
	{
		using namespace UE::Subsonic::Core;

		if (!ActionStruct)
		{
			return;
		}

		const FText TransactionDesc = FText::Format(
			LOCTEXT("AddTypedActionDescription", "Add '{0}' action to event '{1}'"),
			ActionStruct->GetDisplayNameText(),
			FText::FromName(EventHandle.EventName));

		int32 NewActionIndex = INDEX_NONE;
		TransactEventCollection(TransactionDesc, [&EventHandle, ActionStruct, &NewActionIndex](FSubsonicEventCollectionDefinition& Definition)
		{
			if (FSubsonicEventActionDefinition* NewAction = Definition.AddAction(EventHandle, INDEX_NONE))
			{
				NewAction->SetAction(EventCollectionEdits::MakeDefaultAction(*ActionStruct, EventHandle));

				// Appended, so it's the last action.
				const FSubsonicEvent* Event = Definition.FindEvent(EventHandle);
				if (Event)
				{
					NewActionIndex = Event->GetActionCollection().Num() - 1;
				}
			}
		});

		if (NewActionIndex == INDEX_NONE)
		{
			RebuildEventTree(true /* bRebuildListView */);
			return;
		}

		// Move the Inspector off any prior selection onto the new action, leaving focus to a name request.
		const FActionHandle NewActionHandle { .Event = EventHandle, .Index = NewActionIndex };
		const bool bNeedsName = BeginActionNameRequest(NewActionHandle);
		SelectActionInTree(NewActionHandle, !bNeedsName /* bTakeKeyboardFocus */);
	}

	bool FEventCollectionEditor::BeginActionNameRequest(const Core::FActionHandle& ActionHandle)
	{
		const USubsonicEventCollection* Collection = GetEventCollection();
		const FSubsonicEventActionDefinition* ActionDefinition = Collection ? FindEffectiveAction(*Collection, ActionHandle) : nullptr;
		const UScriptStruct* ActionStruct = ActionDefinition ? ActionDefinition->GetAction().GetScriptStruct() : nullptr;
		if (!ActionStruct)
		{
			return false;
		}

		// One member is asked for at a time; any other member without a name is left for the user to fill on the card.
		const TArray<AudioHandleTypes::FAudioHandleSlot> Slots = AudioHandleTypes::FindUsedAudioHandleSlots(*ActionStruct, ActionDefinition->GetAction().Get());
		const AudioHandleTypes::FAudioHandleSlot* UnnamedSlot = Slots.FindByPredicate([ActionDefinition](const AudioHandleTypes::FAudioHandleSlot& Slot)
		{
			return AudioHandleTypes::GetSlotName(ActionDefinition->GetAction().Get(), Slot.MemberPath).IsNone();
		});
		if (!UnnamedSlot)
		{
			return false;
		}

		ActionNameRequest = FActionNameRequest
		{
			.Action = ActionHandle,
			.PropertyName = UnnamedSlot->MemberPath,
			.TransactionId = GEditor && GEditor->Trans ? GEditor->Trans->GetUndoContext().TransactionId : FGuid()
		};

		// A collapsed card never builds the action's row, and so never shows the selector that asks.
		CollapsedEventNames.Remove(ActionHandle.Event.EventName);
		return true;
	}

	bool FEventCollectionEditor::IsActionNameRequested(const Core::FActionHandle& ActionHandle, FName PropertyName) const
	{
		return ActionNameRequest.IsSet() && ActionNameRequest->Action == ActionHandle && ActionNameRequest->PropertyName == PropertyName;
	}

	void FEventCollectionEditor::DeclineActionNameRequest(const Core::FActionHandle& ActionHandle, FName PropertyName)
	{
		if (!IsActionNameRequested(ActionHandle, PropertyName))
		{
			return;
		}

		const FGuid TransactionId = ActionNameRequest->TransactionId;
		ActionNameRequest.Reset();
		if (!TransactionId.IsValid())
		{
			return;
		}

		// Deferred: the decline arrives from inside the selector's focus or menu handling, and undo rebuilds every view.
		FTSTicker::GetCoreTicker().AddTicker(TEXT("SubsonicEventCollectionEditor::UndoUnnamedAction"), 0.0f, [TransactionId](float)
		{
			if (GEditor && GEditor->Trans && GEditor->Trans->GetUndoContext().TransactionId == TransactionId)
			{
				GEditor->UndoTransaction(false /* bCanRedo */);
			}
			return false;
		});
	}

	void FEventCollectionEditor::SetActionName(const Core::FActionHandle& ActionHandle, FName PropertyName, FName NewName)
	{
		using namespace UE::Subsonic::Core;

		USubsonicEventCollection* Collection = GetEventCollection();
		const FSubsonicEventActionDefinition* ActionDefinition = Collection ? FindEffectiveAction(*Collection, ActionHandle) : nullptr;
		const UScriptStruct* ActionStruct = ActionDefinition ? ActionDefinition->GetAction().GetScriptStruct() : nullptr;
		// Compared with case, which names ignore: picking the spelling the list offers corrects an action's display.
		if (!ActionStruct || AudioHandleTypes::GetSlotName(ActionDefinition->GetAction().Get(), PropertyName).IsEqual(NewName, ENameCase::CaseSensitive))
		{
			return;
		}

		const TArray<AudioHandleTypes::FAudioHandleSlot> Slots = AudioHandleTypes::FindAudioHandleSlots(*ActionStruct);
		const AudioHandleTypes::FAudioHandleSlot* Slot = Slots.FindByPredicate([PropertyName](const AudioHandleTypes::FAudioHandleSlot& Candidate)
		{
			return Candidate.MemberPath == PropertyName;
		});
		const FText EditDescription = Slot
			? FText::Format(LOCTEXT("SetActionAudioHandleDescription", "Set {0}"), AudioHandleTypes::GetDisplayName(Slot->HandleType))
			: LOCTEXT("SetActionAudioObjectDescription", "Set audio object");

		// The edit's rebind declares a name no entry holds yet.
		FScopedActionEdit Edit(MakeActionEditContext(ActionHandle), EditDescription, EActionEventViewMutation::Value);
		if (FSubsonicEventActionBase* Action = Edit.GetMutableAction<FSubsonicEventActionBase>())
		{
			AudioHandleTypes::SetSlotName(*Action, PropertyName, NewName);
		}
	}

	FActionEventViewContext FEventCollectionEditor::MakeActionEditContext(const Core::FActionHandle& ActionHandle)
	{
		FActionEventViewContext Context;
		Context.ActionHandle = ActionHandle;
		Context.bIsReadOnly = InheritedEventNames.Contains(ActionHandle.Event.EventName);
		Context.Collection = GetEventCollection();
		Context.OnMutated = FOnActionEventViewMutated::CreateSP(this, &FEventCollectionEditor::HandleActionEventViewMutated);
		Context.OnConfirmBindingEdit = FOnConfirmBindingEdit::CreateSP(this, &FEventCollectionEditor::ConfirmBindingEdit);
		return Context;
	}

	TSharedRef<SWidget> FEventCollectionEditor::BuildActionHeader(const TSharedRef<FHandleVariant>& ActionHandleRef, const TSharedRef<SWidget>& TypePicker)
	{
		const USubsonicEventCollection* Collection = GetEventCollection();
		const FSubsonicEventActionDefinition* ActionDefinition = Collection ? FindEffectiveAction(*Collection, ActionHandleRef->GetAction()) : nullptr;
		const UScriptStruct* ActionStruct = ActionDefinition ? ActionDefinition->GetAction().GetScriptStruct() : nullptr;
		const Core::FSubsonicEventActionBase* Action = ActionDefinition ? ActionDefinition->GetAction().GetPtr() : nullptr;
		if (!ActionStruct || !Action)
		{
			return TypePicker;
		}

		const TArray<AudioHandleTypes::FAudioHandleSlot> Slots = AudioHandleTypes::FindAudioHandleSlots(*ActionStruct);
		const TSharedRef<SHorizontalBox> Header = SNew(SHorizontalBox);
		for (const ActionHeader::FSegment& Segment : ActionHeader::GetSegments(*ActionStruct, *Action))
		{
			TSharedRef<SWidget> SegmentWidget = SNullWidget::NullWidget;
			const AudioHandleTypes::FAudioHandleSlot* Slot = Slots.FindByPredicate([&Segment](const AudioHandleTypes::FAudioHandleSlot& Candidate)
			{
				return Candidate.MemberPath == Segment.Argument;
			});
			if (Segment.Argument.IsNone())
			{
				SegmentWidget = SNew(STextBlock)
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.Text(Segment.Text);
			}
			else if (Segment.Argument == ActionHeader::TypeArgument)
			{
				SegmentWidget = TypePicker;
			}
			else if (Slot)
			{
				SegmentWidget = BuildActionHandleSelector(ActionHandleRef, *Slot);
			}
			else if (ActionHeader::GetArgumentKind(*ActionStruct, ActionDefinition->GetAction().GetMemory(), Segment.Argument) == ActionHeader::EArgumentKind::Asset)
			{
				SegmentWidget = SNew(SSubsonicActionAssetPicker)
					.Context(MakeActionEditContext(ActionHandleRef->GetAction()))
					.PropertyPath(Segment.Argument);
			}
			else
			{
				// Shown as written, so the format's author sees which argument names nothing the header can show.
				SegmentWidget = SNew(STextBlock)
					.Text(FText::FromString(FString::Printf(TEXT("{%s}"), *Segment.Argument.ToString())));
			}

			Header->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 5.0f, 0.f)
			[
				SegmentWidget
			];
		}

		return Header;
	}

	TSharedRef<SWidget> FEventCollectionEditor::BuildActionHandleSelector(const TSharedRef<FHandleVariant>& ActionHandleRef, const AudioHandleTypes::FAudioHandleSlot& Slot)
	{
		constexpr float MaxSelectorWidth = 240.0f;

		// The action is looked up again wherever it is read: rows outlive the storage they were built over, and any
		// collection edit may reallocate the actions.
		return SNew(SBox)
			.MaxDesiredWidth(MaxSelectorWidth)
			[
				SNew(SSubsonicAudioHandleSelector)
				.HandleType(Slot.HandleType)
				.SelectedName_Lambda([this, ActionHandleRef, Slot]()
				{
					const USubsonicEventCollection* NamedCollection = GetEventCollection();
					const FSubsonicEventActionDefinition* Action = NamedCollection ? FindEffectiveAction(*NamedCollection, ActionHandleRef->GetAction()) : nullptr;
					const Core::FSubsonicEventActionBase* ActionBase = Action ? Action->GetAction().GetPtr() : nullptr;
					return ActionBase ? AudioHandleTypes::GetSlotName(*ActionBase, Slot.MemberPath) : FName();
				})
				.OnGetNames_Lambda([this, Slot]()
				{
					const USubsonicEventCollection* NamedCollection = GetEventCollection();
					return NamedCollection ? AudioHandleTypes::GetNamesToOffer(*NamedCollection, *Slot.HandleType) : TArray<FName>();
				})
				.OnGetNameError_Lambda([this, Slot](const FString& Text, FName RenamedName)
				{
					const USubsonicEventCollection* NamedCollection = GetEventCollection();
					if (!NamedCollection)
					{
						return AudioHandleTypes::GetNameError(Text);
					}

					return RenamedName.IsNone()
						? AudioHandleTypes::GetNewNameError(NamedCollection->GetDefinition(), *Slot.HandleType, Text)
						: AudioHandleTypes::GetRenameError(NamedCollection->GetDefinition(), Text, RenamedName);
				})
				.OnGetHandleDescription_Lambda([this](FName Name)
				{
					const USubsonicEventCollection* NamedCollection = GetEventCollection();
					return NamedCollection ? AudioHandleTypes::GetHandleDescription(NamedCollection->GetDefinition(), Name) : FText::GetEmpty();
				})
				.OnNameCommitted_Lambda([this, ActionHandleRef, Slot](FName NewName)
				{
					if (IsActionNameRequested(ActionHandleRef->GetAction(), Slot.MemberPath))
					{
						ActionNameRequest.Reset();
					}

					AudioHandleTypes::NoteNameUsed(*Slot.HandleType, NewName);
					SetActionName(ActionHandleRef->GetAction(), Slot.MemberPath, NewName);
				})
				// Asked again by the row's next selector when a rebuild replaces this one before the user answers.
				.bRequestName(IsActionNameRequested(ActionHandleRef->GetAction(), Slot.MemberPath))
				.OnNameRequestDeclined_Lambda([this, ActionHandleRef, Slot]()
				{
					DeclineActionNameRequest(ActionHandleRef->GetAction(), Slot.MemberPath);
				})
				.OnNameRenamed_Lambda([this, Slot](FName OldName, FName NewName)
				{
					if (USubsonicEventCollection* RenamedCollection = GetEventCollection())
					{
						AudioHandleTypes::RenameHandle(*RenamedCollection, *Slot.HandleType, OldName, NewName);
					}
				})
				.OnCanRenameName_Lambda([this, Slot](FName Name)
				{
					const USubsonicEventCollection* RenamedCollection = GetEventCollection();
					return RenamedCollection && AudioHandleTypes::IsLocalHandle(RenamedCollection->GetDefinition(), *Slot.HandleType, Name);
				})
			];
	}

	void FEventCollectionEditor::DuplicateAction(const Core::FActionHandle ActionHandle)
	{
		using namespace UE::Subsonic::Core;

		TransactEventCollection(LOCTEXT("DuplicateActionDescription", "Duplicate action"), [&](FSubsonicEventCollectionDefinition& Definition)
		{
			const FSubsonicEventActionDefinition* SourceAction = Definition.FindMutableAction(ActionHandle);
			if (!SourceAction)
			{
				return;
			}

			// Snapshot the source before inserting: AddAction can reallocate the action array and leave
			// SourceAction dangling. The copy carries the action's type, values, and enabled state.
			const FSubsonicEventActionDefinition ActionCopy = *SourceAction;
			if (FSubsonicEventActionDefinition* NewAction = Definition.AddAction(ActionHandle.Event, ActionHandle.Index + 1))
			{
				*NewAction = ActionCopy;
				CallOnPostDuplicate(*GetEventCollection(), { NewAction });
			}
		});

		RebuildEventTree(true /* bRebuildListView */);
	}

	void FEventCollectionEditor::DuplicateEvent(FName EventName)
	{
		using namespace UE::Subsonic::Core;

		const USubsonicEventCollection* Collection = GetEventCollection();
		const FSubsonicEvent* SourceEvent = Collection ? EventCollectionEditorPrivate::FindEffectiveEvent(*Collection, EventName) : nullptr;
		if (!SourceEvent)
		{
			return;
		}

		// The full deep copy keeps every binding: the duplicate lives in the same collection under the
		// same parameter surface, so nothing it referenced can have become unresolvable.
		FSubsonicEvent Instance = CollectionUtilities::DuplicateEvent(*SourceEvent);
		const FName NewEventName = GenerateUniqueEventName(EventName);
		TransactEventCollection(LOCTEXT("DuplicateEventDescription", "Duplicate Subsonic event"), [this, NewEventName, &Instance](FSubsonicEventCollectionDefinition& Definition)
		{
			EventCollectionEdits::AddDuplicatedEvent(*GetEventCollection(), Definition, NewEventName, MoveTemp(Instance));
		});

		SyncCollectionToRegistry();
		BeginInlineRename(NewEventName);
	}

	FName FEventCollectionEditor::GenerateUniqueEventName(FName BaseName, TConstArrayView<FName> ReservedNames) const
	{
		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return NAME_None;
		}
		return EventCollectionEdits::MakeUniqueEventName(Collection->GetDefinition(), BaseName, ReservedNames);
	}

	FText FEventCollectionEditor::GetEventRenameError(const FString& Text, FName OldName) const
	{
		if (Text.Len() >= NAME_SIZE)
		{
			return FText::Format(LOCTEXT("EventNameTooLong", "Event name must be shorter than {0} characters."), FText::AsNumber(NAME_SIZE));
		}

		// Checked as CommitEventRename spells the name, untrimmed: " Play " holds the parameter _Play_.
		const USubsonicEventCollection* Collection = GetEventCollection();
		const FName NewName(*Text);
		if (!Collection || NewName.IsNone() || NewName == OldName)
		{
			return FText::GetEmpty();
		}

		const Core::CollectionUtilities::FNameInUse Use = Core::CollectionUtilities::FindParameterInUse(Collection->GetDefinition(), NewName);
		if (Use.IsSet())
		{
			return FText::Format(LOCTEXT("EventNameInUse", "\"{0}\" is already {1}. Events and collection parameters need different names."), FText::FromString(Text), Core::CollectionUtilities::DescribeNameInUse(Use));
		}

		return FText::GetEmpty();
	}

	void FEventCollectionEditor::BeginInlineRename(FName EventName)
	{
		// Drop the event straight into rename mode. RebuildEventTree repopulates the handles but the row
		// widgets are generated asynchronously on a later tick, so: flag the pending name (the row
		// generator records its text box in PendingRenameTextBox once built), rebuild, select / scroll the
		// row into view, then poll on a list-view active timer until the box is realized and focus +
		// select-all it. Registering the timer here, not during row generation, keeps it clear of the
		// list view's own generation pass.
		PendingRenameEventName = EventName;
		PendingRenameTextBox.Reset();
		RebuildEventTree(true /* bRebuildListView */);
		SelectEventInTree(EventName);

		if (EventListView.IsValid())
		{
			const double StartTime = FSlateApplication::Get().GetCurrentTime();
			EventListView->RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateLambda(
				[this, StartTime](double CurrentTime, float) -> EActiveTimerReturnType
				{
					if (PendingRenameEventName.IsNone())
					{
						return EActiveTimerReturnType::Stop;
					}

					if (const TSharedPtr<SEditableTextBox> RenameBox = PendingRenameTextBox.Pin())
					{
						FSlateApplication::Get().SetKeyboardFocus(RenameBox, EFocusCause::SetDirectly);
						RenameBox->SelectAllText();
						PendingRenameEventName = NAME_None;
						PendingRenameTextBox.Reset();
						return EActiveTimerReturnType::Stop;
					}

					// Row not realized yet. Keep polling briefly, but give up after a short window so a
					// filtered-out or never-generated row can never spin the timer forever.
					if (CurrentTime - StartTime > 2.0)
					{
						PendingRenameEventName = NAME_None;
						return EActiveTimerReturnType::Stop;
					}

					return EActiveTimerReturnType::Continue;
				}));
		}
	}

	FName FEventCollectionEditor::CommitEventRename(const TSharedRef<FHandleVariant>& HandleRef, const TSharedPtr<IPropertyHandle>& EventNameProperty, const FText& NewText)
	{
		using namespace UE::Subsonic::Core;

		const FName OldName = HandleRef->GetEvent().EventName;

		const FString NewNameString = NewText.ToString();
		if (NewNameString.Len() >= NAME_SIZE)
		{
			return OldName;
		}

		const FName NewName(*NewNameString);
		if (NewName.IsNone() || NewName == OldName || !GetEventRenameError(NewNameString, OldName).IsEmpty())
		{
			return OldName;
		}

		USubsonicEventCollection* RenameCollection = GetEventCollection();
		if (!RenameCollection || !EventNameProperty.IsValid())
		{
			return OldName;
		}

		FScopedTransaction Transaction(LOCTEXT("RenameEventDesc", "Rename Subsonic event"));
		RenameCollection->Modify();

		// Before the key changes, as the collection's post-edit clears a preview event that names no event.
		const Core::FSubsonicBrowserPreviewSettings PreviewSettingsBefore = RenameCollection->GetDefinition().GetBrowserPreviewSettings();
		EventCollectionEdits::RenameBrowserPreviewEvent(RenameCollection->GetMutableDefinition(), OldName, NewName);

		if (EventNameProperty->SetValue(NewName, EPropertyValueSetFlags::NotTransactable) != FPropertyAccess::Success)
		{
			RenameCollection->GetMutableDefinition().SetBrowserPreviewSettings(PreviewSettingsBefore);
			Transaction.Cancel();
			return OldName;
		}

		FEventHandle NewEvent = HandleRef->GetEvent();
		NewEvent.EventName = NewName;
		HandleRef->Set(MoveTemp(NewEvent));

		SyncCollectionToRegistry();
		if (USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr)
		{
			EditorSubsystem->RenameFavorite(FSoftObjectPath(RenameCollection), OldName, NewName);
		}

		RebuildEventTree(true /* bRebuildListView */);
		return NewName;
	}

	void FEventCollectionEditor::RestoreEventTreeFocus(FName EventName)
	{
		if (!EventListView.IsValid())
		{
			return;
		}

		EventListView->RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateLambda(
			[this, EventName](double, float) -> EActiveTimerReturnType
			{
				SelectEventInTree(EventName);
				if (EventListView.IsValid())
				{
					FSlateApplication::Get().SetKeyboardFocus(EventListView, EFocusCause::SetDirectly);
				}
				return EActiveTimerReturnType::Stop;
			}));
	}

	void FEventCollectionEditor::SelectActionInTree(const FActionHandle& ActionHandle, bool bTakeKeyboardFocus)
	{
		TSharedRef<FHandleVariant> ActionVariant = MakeShared<FHandleVariant>();
		ActionVariant->Set(ActionHandle);
		OnEventTree_RowSelected(ActionVariant, ESelectInfo::Direct);

		// Expand the card so the selected row is visible.
		CollapsedEventNames.Remove(ActionHandle.Event.EventName);

		PendingActionSelection = ActionHandle;
		RebuildEventTree(true /* bRebuildListView */);

		SelectPendingActionWhenRealized(bTakeKeyboardFocus);
	}

	void FEventCollectionEditor::SelectPendingActionWhenRealized(bool bTakeKeyboardFocus)
	{
		if (!EventListView.IsValid())
		{
			PendingActionSelection = { };
			return;
		}

		const double StartTime = FSlateApplication::Get().GetCurrentTime();
		EventListView->RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateLambda(
			[this, StartTime, bTakeKeyboardFocus](double CurrentTime, float) -> EActiveTimerReturnType
			{
				if (PendingActionSelection.Index == INDEX_NONE)
				{
					return EActiveTimerReturnType::Stop;
				}

				const FName PendingEventName = PendingActionSelection.Event.EventName;
				const TWeakPtr<SListView<TSharedPtr<FHandleVariant>>>* ActionListWeak = ActionListViews.Find(PendingEventName);
				const TSharedPtr<SListView<TSharedPtr<FHandleVariant>>> ActionList = ActionListWeak ? ActionListWeak->Pin() : nullptr;
				if (ActionList.IsValid())
				{
					for (const TSharedPtr<FHandleVariant>& RootHandle : EventTreeRootHandles)
					{
						if (!RootHandle.IsValid() || RootHandle->GetEvent().EventName != PendingEventName)
						{
							continue;
						}

						const TArray<TSharedPtr<FHandleVariant>>& ActionRowHandles = RootHandle->GetActionRowHandles();
						if (ActionRowHandles.IsValidIndex(PendingActionSelection.Index))
						{
							ActionList->SetSelection(ActionRowHandles[PendingActionSelection.Index], ESelectInfo::Direct);
							ActionList->RequestScrollIntoView(ActionRowHandles[PendingActionSelection.Index]);

							if (bTakeKeyboardFocus)
							{
								FSlateApplication::Get().SetKeyboardFocus(ActionList, EFocusCause::SetDirectly);
							}
						}
						break;
					}

					PendingActionSelection = { };
					return EActiveTimerReturnType::Stop;
				}

				if (CurrentTime - StartTime > 2.0)
				{
					PendingActionSelection = { };
					return EActiveTimerReturnType::Stop;
				}

				return EActiveTimerReturnType::Continue;
			}));
	}

	bool FEventCollectionEditor::IsActionEventViewSimple(const FActionHandle& ActionHandle) const
	{
		const USubsonicEventCollection* Collection = GetEventCollection();
		const FSubsonicEventActionDefinition* Action = Collection ? FindEffectiveAction(*Collection, ActionHandle) : nullptr;
		const UScriptStruct* ActionStruct = Action ? Action->GetAction().GetScriptStruct() : nullptr;
		if (!ActionStruct)
		{
			return false;
		}

		return !GetDefault<USubsonicEditorUserSettings>()->AdvancedActionEventViewStructs.Contains(ActionStruct->GetFName());
	}

	bool FEventCollectionEditor::IsActionEventViewActive(const FHandleVariant& HandleVariant) const
	{
		return HandleVariant.IsAction()
			&& HandleVariant.GetCustomization().IsValid()
			&& HandleVariant.GetCustomization()->IsAvailable(HandleVariant.GetCustomizationContext())
			&& IsActionEventViewSimple(HandleVariant.GetAction());
	}

	bool FEventCollectionEditor::HasActionBody(const FHandleVariant& HandleVariant) const
	{
		return IsActionEventViewActive(HandleVariant) && HandleVariant.GetCustomization()->HasBody(HandleVariant.GetCustomizationContext());
	}

	bool FEventCollectionEditor::IsActionBodyVisible(const FHandleVariant& HandleVariant) const
	{
		if (!HasActionBody(HandleVariant))
		{
			return false;
		}

		if (const bool* bIsExpanded = ActionBodyExpansionOverrides.Find(GetActionBodyExpansionKey(HandleVariant)))
		{
			return *bIsExpanded;
		}

		return HandleVariant.GetCustomization()->IsBodyExpandedByDefault(HandleVariant.GetCustomizationContext());
	}

	const Core::FSubsonicEventActionBase* FEventCollectionEditor::GetActionBodyExpansionKey(const FHandleVariant& HandleVariant) const
	{
		const USubsonicEventCollection* Collection = GetEventCollection();
		const Core::FSubsonicEventActionDefinition* Action = Collection && HandleVariant.IsAction() ? FindEffectiveAction(*Collection, HandleVariant.GetAction()) : nullptr;
		return Action ? Action->GetAction().GetPtr() : nullptr;
	}

	void FEventCollectionEditor::SetActionEventViewMode(FName ActionStructName, ESubsonicActionEventViewMode Mode)
	{
		USubsonicEditorUserSettings* Settings = GetMutableDefault<USubsonicEditorUserSettings>();
		Settings->SetActionEventViewMode(ActionStructName, Mode);

		// The menu was opened on the selected row, and Advanced hands its editing to the Details tab.
		if (Mode == ESubsonicActionEventViewMode::Advanced)
		{
			ForegroundTab(EventCollectionEditorPrivate::TabName_Details);
		}
	}

	void FEventCollectionEditor::HandleActionEventViewMutated(const FActionHandle& ActionHandle, EActionEventViewMutation Mutation)
	{
		if (Mutation == EActionEventViewMutation::Interactive)
		{
			PushActionParametersToAudition(ActionHandle);
			NotifyActionEdited(ActionHandle, true /* bIsInteractive */);
			return;
		}

		USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		// What USubsonicEventCollection::PostEditChangeChainProperty runs for the same edit made through
		// a details panel, which a card write never reaches.
		FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
		if (Mutation == EActionEventViewMutation::Structural)
		{
			Definition.RemoveStaleBindings(Collection->GetHandle(), true /* bPromptRemoval */);
		}
		Definition.BindAllParameters();
		Collection->PropagateChangeToLoadedDescendants();
		ScheduleAudioObjectsRefresh();

		PushActionParametersToAudition(ActionHandle);
		NotifyActionEdited(ActionHandle, false /* bIsInteractive */);

		if (Mutation == EActionEventViewMutation::Structural)
		{
			RequestActionEventViewRefresh();
		}
	}

	void FEventCollectionEditor::PushActionParametersToAudition(const FActionHandle& ActionHandle)
	{
		using namespace UE::Subsonic::Core;

		if (!PreviewExecutor.IsValid())
		{
			return;
		}

		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		// The action's own hook sends what its sound takes live (see FSoundContainerConsumer::PushAuditionValues).
		const FSubsonicEventActionDefinition* ActionDef = Collection->GetDefinition().FindAction(ActionHandle);
		const FSubsonicEventActionBase* Action = ActionDef ? ActionDef->GetAction().GetPtr() : nullptr;
		const UScriptStruct* ActionStruct = ActionDef ? ActionDef->GetAction().GetScriptStruct() : nullptr;
		const FSoundContainerConsumer* Consumer = ActionStruct ? SoundContainer::FindConsumer(*ActionStruct) : nullptr;
		if (Action && Consumer && Consumer->PushAuditionValues)
		{
			Consumer->PushAuditionValues(PreviewExecutor->GetExecutor(), *Action);
		}
	}

	void FEventCollectionEditor::NotifyActionEdited(const FActionHandle& ActionHandle, bool bIsInteractive)
	{
		using namespace UE::Subsonic::Core;

		USubsonicEventCollection* Collection = GetEventCollection();
		FSubsonicEventActionDefinition* ActionDef = Collection ? Collection->GetMutableDefinition().FindMutableAction(ActionHandle) : nullptr;
		FSubsonicEventActionBase* Action = ActionDef ? ActionDef->GetMutableActionBase() : nullptr;
		if (Action && Action->OnPostEditChange(ActionHandle, bIsInteractive, Collection))
		{
			// The hook ran after this edit's own rebind and propagation, so its changes need another pass.
			FSubsonicEventCollectionDefinition& Definition = Collection->GetMutableDefinition();
			Definition.RemoveStaleBindings(Collection->GetHandle(), true /* bPromptRemoval */);
			Definition.BindAllParameters();
			Collection->PropagateChangeToLoadedDescendants();

			RequestActionEventViewRefresh();
		}
		else if (Action && !bIsInteractive && Collection->GetMutableDefinition().SyncAudioHandles())
		{
			// An Inspector edit reaches no rebind of its own. One that hides a handle member, such as switching a mix to an
			// asset, drops the member's name here, in the same edit.
			Collection->PropagateChangeToLoadedDescendants();
			ScheduleAudioObjectsRefresh();
			RequestActionEventViewRefresh();
		}
	}

	void FEventCollectionEditor::SelectActionRowInList(TWeakPtr<FHandleVariant> WeakHandle)
	{
		const TSharedPtr<FHandleVariant> Handle = WeakHandle.Pin();
		if (!Handle.IsValid() || !Handle->IsAction())
		{
			return;
		}

		const TWeakPtr<SListView<TSharedPtr<FHandleVariant>>>* ActionListWeak = ActionListViews.Find(Handle->GetEvent().EventName);
		const TSharedPtr<SListView<TSharedPtr<FHandleVariant>>> ActionList = ActionListWeak ? ActionListWeak->Pin() : nullptr;
		if (ActionList.IsValid() && !ActionList->IsItemSelected(Handle))
		{
			ActionList->SetSelection(Handle, ESelectInfo::Direct);
		}
	}

	void FEventCollectionEditor::RequestActionEventViewRefresh()
	{
		// Deferred: a request can arrive from inside a property-change dispatch or from a widget in the
		// row the rebuild replaces.
		if (bIsActionEventViewRefreshPending)
		{
			return;
		}
		bIsActionEventViewRefreshPending = true;

		TWeakPtr<FEventCollectionEditor> WeakThis = SharedThis(this);
		FTSTicker::GetCoreTicker().AddTicker(TEXT("SubsonicEventCollectionEditor::RefreshActionEventViews"), 0.0f, [WeakThis](float)
		{
			TSharedPtr<FEventCollectionEditor> Editor = WeakThis.Pin();
			if (Editor.IsValid())
			{
				Editor->bIsActionEventViewRefreshPending = false;
			}

			const USubsonicEventCollection* Collection = Editor.IsValid() ? Editor->GetEventCollection() : nullptr;
			if (!Collection || !Editor->TreeDetailsView.IsValid())
			{
				return false;
			}

			Editor->RebuildEventTree(true /* bRebuildListView */);
			Editor->RestoreSelectionFromInspector();
			return false;
		});
	}

	bool FEventCollectionEditor::IsEventPromotionBlocked(FName EventName) const
	{
		const USubsonicEventCollection* Collection = GetEventCollection();
		const FSubsonicEvent* Event = Collection ? Collection->GetDefinition().FindEvent(EventName) : nullptr;
		const bool bIsPrivate = Event && Event->GetAccess() == ESubsonicMemberAccess::Private;
		return bIsPrivate && EventCollectionEdits::IsPrivateInAncestor(Collection->GetDefinition(), EventName);
	}

	void FEventCollectionEditor::RestoreSelectionFromInspector()
	{
		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection || !TreeDetailsView.IsValid())
		{
			return;
		}

		// Restoring the highlight re-points and refreshes the Inspector; keyboard focus stays wherever the user is typing.
		const USubsonicEventTreeDetailsView& Inspected = *TreeDetailsView;
		if (Inspected.ActionIndex != INDEX_NONE)
		{
			PendingActionSelection =
			{
				.Event = { .Collection = Collection->GetHandle(), .EventName = Inspected.Event },
				.Index = Inspected.ActionIndex
			};
			SelectPendingActionWhenRealized(false /* bTakeKeyboardFocus */);
		}
		else if (!Inspected.Event.IsNone())
		{
			SelectEventInTree(Inspected.Event);
		}
	}

	void FEventCollectionEditor::AddEvent()
	{
		using namespace UE::Subsonic::Core;

		USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		const FName NewEventName = GenerateUniqueEventName();
		TransactEventCollection(LOCTEXT("AddEventDescription", "Add new Subsonic event to collection"), [&](FSubsonicEventCollectionDefinition& Definition)
		{
			Definition.AddEvent(NewEventName);
		});

		SyncCollectionToRegistry();
		BeginInlineRename(NewEventName);
	}

	void FEventCollectionEditor::HandlePickEvent(FName EventName, const FSoftObjectPath& SourceCollection)
	{
		using namespace UE::Subsonic::Core;

		USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		// The source must be resident to deep-copy; a synchronous load is acceptable on this explicit pick.
		const USubsonicEventCollection* Source = Cast<USubsonicEventCollection>(SourceCollection.TryLoad());
		const FSubsonicEvent* SourceEvent = Source ? Source->GetDefinition().FindEffectiveEvent(EventName) : nullptr;
		if (!SourceEvent)
		{
			return;
		}

		FSubsonicEvent Instance = CollectionUtilities::DuplicateEventForReuse(*SourceEvent);
		const TArray<FName> BoundNames = EventCollectionEdits::GetBoundNames(Instance);
		const FName NewEventName = GenerateUniqueEventName(EventName, BoundNames);
		TransactEventCollection(LOCTEXT("AddPickedEventDescription", "Add event copied from collection"), [this, NewEventName, &Instance](FSubsonicEventCollectionDefinition& Definition)
		{
			EventCollectionEdits::AddEventFromCollection(*GetEventCollection(), Definition, NewEventName, MoveTemp(Instance));
		});

		SyncCollectionToRegistry();
		BeginInlineRename(NewEventName);
	}

	void FEventCollectionEditor::MoveDroppedAction(const FActionHandle& SourceAction, const FHandleVariant& TargetHandle, EItemDropZone DropZone)
	{
		using namespace UE::Subsonic::Core;

		const USubsonicEventCollection* Collection = GetEventCollection();
		const FEventHandle TargetEventHandle = TargetHandle.GetEvent();
		const FSubsonicEvent* TargetEvent = Collection ? Collection->GetDefinition().FindEffectiveEvent(TargetEventHandle.EventName) : nullptr;
		if (!TargetEvent)
		{
			return;
		}

		const bool bIsSameEvent = SourceAction.Event == TargetEventHandle;
		const int32 InsertAt = EventCollectionEditorPrivate::ResolveActionDropIndex(
			SourceAction.Index,
			bIsSameEvent,
			TargetEvent->GetActionCollection().Num(),
			TargetHandle.IsEvent() ? INDEX_NONE : TargetHandle.GetAction().Index,
			DropZone == EItemDropZone::AboveItem);

		if (bIsSameEvent && InsertAt == SourceAction.Index)
		{
			return;
		}

		int32 MovedIndex = INDEX_NONE;
		TransactEventCollection(LOCTEXT("MoveActionDescription", "Move action in Subsonic Event Collection"), [&](FSubsonicEventCollectionDefinition& Definition)
		{
			MovedIndex = EventCollectionEdits::MoveAction(Definition, SourceAction, TargetEventHandle, InsertAt);
		});

		if (MovedIndex == INDEX_NONE)
		{
			RebuildEventTree(true /* bRebuildListView */);
			return;
		}

		// A collapsed target would hide the row that was added, so unmark as collapsed before selecting.
		CollapsedEventNames.Remove(TargetEventHandle.EventName);
		SelectActionInTree(FActionHandle { .Event = TargetEventHandle, .Index = MovedIndex });
	}

	void FEventCollectionEditor::BindEventTreeCommands()
	{
		FGenericCommands::Register();
		const FGenericCommands& Commands = FGenericCommands::Get();

		EventTreeCommands = MakeShared<FUICommandList>();

		EventTreeCommands->MapAction(
			Commands.Cut,
			FExecuteAction::CreateSP(this, &FEventCollectionEditor::CutSelection),
			FCanExecuteAction::CreateSP(this, &FEventCollectionEditor::CanCutSelection));

		EventTreeCommands->MapAction(
			Commands.Copy,
			FExecuteAction::CreateSP(this, &FEventCollectionEditor::CopySelection),
			FCanExecuteAction::CreateSP(this, &FEventCollectionEditor::CanCopySelection));

		EventTreeCommands->MapAction(
			Commands.Duplicate,
			FExecuteAction::CreateSP(this, &FEventCollectionEditor::DuplicateSelection),
			FCanExecuteAction::CreateSP(this, &FEventCollectionEditor::CanDuplicateSelection));

		EventTreeCommands->MapAction(
			Commands.Paste,
			FExecuteAction::CreateSP(this, &FEventCollectionEditor::PasteFromClipboard),
			FCanExecuteAction::CreateSP(this, &FEventCollectionEditor::CanPasteFromClipboard));

		EventTreeCommands->MapAction(
			Commands.Rename,
			FExecuteAction::CreateSP(this, &FEventCollectionEditor::RenameSelection),
			FCanExecuteAction::CreateSP(this, &FEventCollectionEditor::CanRenameSelection));

		EventTreeCommands->MapAction(
			Commands.Delete,
			FExecuteAction::CreateSP(this, &FEventCollectionEditor::DeleteSelection),
			FCanExecuteAction::CreateSP(this, &FEventCollectionEditor::CanDeleteSelection));
	}

	TSharedPtr<SWidget> FEventCollectionEditor::BuildEventTreeContextMenu()
	{
		if (!EventTreeCommands.IsValid())
		{
			return { };
		}

		const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();

		const FGenericCommands& Commands = FGenericCommands::Get();

		FMenuBuilder MenuBuilder(true /* bShouldCloseWindowAfterMenuSelection */, EventTreeCommands);
		MenuBuilder.BeginSection("SubsonicEventTreeEdit", LOCTEXT("EventTreeEditSection", "Edit"));
		{
			MenuBuilder.AddMenuEntry(Commands.Cut);
			MenuBuilder.AddMenuEntry(Commands.Copy);
			MenuBuilder.AddMenuEntry(Commands.Duplicate);
			MenuBuilder.AddMenuEntry(Commands.Paste);
			MenuBuilder.AddSeparator();

			// An action has no name of its own, so Rename is offered only on an event row (disabled there
			// when the event is inherited, whose name box is read-only).
			if (SelectedHandle.IsValid() && SelectedHandle->IsEvent())
			{
				MenuBuilder.AddMenuEntry(Commands.Rename);
			}

			MenuBuilder.AddMenuEntry(Commands.Delete);
		}
		MenuBuilder.EndSection();

		// The mode is per user and per action type, so the Advanced label names the scope it applies to.
		const USubsonicEventCollection* Collection = GetEventCollection();
		if (Collection && SelectedHandle.IsValid() && SelectedHandle->IsAction() && SelectedHandle->GetCustomization().IsValid()
			&& SelectedHandle->GetCustomization()->IsAvailable(SelectedHandle->GetCustomizationContext()))
		{
			const FActionHandle ActionHandle = SelectedHandle->GetAction();
			const FSubsonicEventActionDefinition* Action = FindEffectiveAction(*Collection, ActionHandle);
			if (const UScriptStruct* ActionStruct = Action ? Action->GetAction().GetScriptStruct() : nullptr)
			{
				const FName ActionStructName = ActionStruct->GetFName();
				MenuBuilder.BeginSection("SubsonicEventTreeView", LOCTEXT("EventTreeViewSection", "View"));
				{
					MenuBuilder.AddMenuEntry(
						LOCTEXT("ViewActionAsSimple", "View as Lane Editor"),
						LOCTEXT("ViewActionAsSimple_Tooltip", "Edit actions of this type in the lane editor under their row."),
						FSlateIcon(),
						FUIAction(
							FExecuteAction::CreateSP(this, &FEventCollectionEditor::SetActionEventViewMode, ActionStructName, ESubsonicActionEventViewMode::Simple),
							FCanExecuteAction(),
							FIsActionChecked::CreateSPLambda(this, [this, ActionHandle]()
							{
								return IsActionEventViewSimple(ActionHandle);
							})),
						NAME_None,
						EUserInterfaceActionType::RadioButton);

					MenuBuilder.AddMenuEntry(
						FText::Format(LOCTEXT("ViewActionAsAdvanced", "View in Details Panel (all '{0}' actions)"), ActionStruct->GetDisplayNameText()),
						LOCTEXT("ViewActionAsAdvanced_Tooltip", "Edit actions of this type in the Details panel, with every property exposed."),
						FSlateIcon(),
						FUIAction(
							FExecuteAction::CreateSP(this, &FEventCollectionEditor::SetActionEventViewMode, ActionStructName, ESubsonicActionEventViewMode::Advanced),
							FCanExecuteAction(),
							FIsActionChecked::CreateSPLambda(this, [this, ActionHandle]()
							{
								return !IsActionEventViewSimple(ActionHandle);
							})),
						NAME_None,
						EUserInterfaceActionType::RadioButton);
				}
				MenuBuilder.EndSection();
			}
		}

		return MenuBuilder.MakeWidget();
	}

	FReply FEventCollectionEditor::HandleEventTreeKeyDown(const FGeometry& /*Geometry*/, const FKeyEvent& KeyEvent) const
	{
		if (EventTreeCommands.IsValid() && IsEventTreeListFocused() && EventTreeCommands->ProcessCommandBindings(KeyEvent))
		{
			return FReply::Handled();
		}

		return FReply::Unhandled();
	}

	bool FEventCollectionEditor::IsEventTreeListFocused() const
	{
		// Key presses bubble from a row's own controls up to the list view, and several of the mapped
		// chords are bare keys. Unguarded, a Backspace typed into an inline rename box would reach the
		// Delete chord and destroy the event being renamed, so only act when a list view has focus.
		const TSharedPtr<SWidget> FocusedWidget = FSlateApplication::Get().GetKeyboardFocusedWidget();
		const SWidget* FocusedRaw = FocusedWidget.Get();
		if (!FocusedRaw)
		{
			return false;
		}

		if (FocusedRaw == EventListView.Get())
		{
			return true;
		}

		for (const TPair<FName, TWeakPtr<SListView<TSharedPtr<FHandleVariant>>>>& ActionListPair : ActionListViews)
		{
			if (ActionListPair.Value.Pin().Get() == FocusedRaw)
			{
				return true;
			}
		}

		return false;
	}

	TSharedPtr<FEventCollectionEditor::FHandleVariant> FEventCollectionEditor::GetSelectedHandle() const
	{
		if (EventListView.IsValid())
		{
			const TArray<TSharedPtr<FHandleVariant>> SelectedEvents = EventListView->GetSelectedItems();
			if (!SelectedEvents.IsEmpty())
			{
				return SelectedEvents[0];
			}
		}

		for (const TPair<FName, TWeakPtr<SListView<TSharedPtr<FHandleVariant>>>>& ActionListPair : ActionListViews)
		{
			if (CollapsedEventNames.Contains(ActionListPair.Key))
			{
				continue;
			}

			if (const TSharedPtr<SListView<TSharedPtr<FHandleVariant>>> ActionList = ActionListPair.Value.Pin())
			{
				const TArray<TSharedPtr<FHandleVariant>> SelectedActions = ActionList->GetSelectedItems();
				if (!SelectedActions.IsEmpty())
				{
					return SelectedActions[0];
				}
			}
		}

		return { };
	}

	void FEventCollectionEditor::CopySelection() const
	{
		using namespace UE::Subsonic::Core;

		const USubsonicEventCollection* Collection = GetEventCollection();
		const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();
		if (!Collection || !SelectedHandle.IsValid())
		{
			return;
		}

		FSubsonicEventCollectionClipboardData ClipboardData;
		if (SelectedHandle->IsAction())
		{
			if (const FSubsonicEventActionDefinition* Action = FindEffectiveAction(*Collection, SelectedHandle->GetAction()))
			{
				ClipboardData.Actions.Add(*Action);
				CopyActionsToClipboard(ClipboardData);
			}
			return;
		}

		const FName EventName = SelectedHandle->GetEvent().EventName;
		if (const FSubsonicEvent* Event = EventCollectionEditorPrivate::FindEffectiveEvent(*Collection, EventName))
		{
			ClipboardData.EventNames.Add(EventName);
			ClipboardData.Events.Add(CollectionUtilities::DuplicateEvent(*Event));
			CopyEventsToClipboard(ClipboardData);
		}
	}

	bool FEventCollectionEditor::CanCopySelection() const
	{
		return GetSelectedHandle().IsValid();
	}

	void FEventCollectionEditor::CutSelection()
	{
		CopySelection();
		DeleteSelection();
	}

	bool FEventCollectionEditor::CanCutSelection() const
	{
		return CanCopySelection() && CanDeleteSelection();
	}

	void FEventCollectionEditor::DeleteHandle(const FHandleVariant& HandleVariant)
	{
		using namespace UE::Subsonic::Core;

		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		const bool bIsEventRow = HandleVariant.IsEvent();
		const FName RemovedEventName = HandleVariant.GetEvent().EventName;

		FText TransactionDesc;
		if (bIsEventRow)
		{
			TransactionDesc = FText::Format(
				LOCTEXT("RemoveEventDescription", "Remove Event \"{0}\" from Collection \"{1}\""),
				FText::FromName(RemovedEventName),
				FText::FromString(Collection->GetName()));
		}
		else
		{
			const FActionHandle ActionHandle = HandleVariant.GetAction();

			FText ActionDisplayName = FText::FromName(NAME_None);
			if (const FSubsonicEventActionDefinition* Action = FindEffectiveAction(*Collection, ActionHandle))
			{
				if (const UScriptStruct* ActionStruct = Action->GetAction().GetScriptStruct())
				{
					ActionDisplayName = ActionStruct->GetDisplayNameText();
				}
			}

			TransactionDesc = FText::Format(
				LOCTEXT("RemoveActionDescription", "Remove Action \"{0}\" (Index {1}) from Event \"{2}\""),
				ActionDisplayName,
				FText::AsNumber(ActionHandle.Index, &FNumberFormattingOptions::DefaultNoGrouping()),
				FText::FromName(RemovedEventName));
		}

		TransactEventCollection(TransactionDesc, [&](FSubsonicEventCollectionDefinition& Definition)
		{
			const bool bRemovedHandleItem = bIsEventRow
				? Definition.RemoveEvent(HandleVariant.GetEvent())
				: Definition.RemoveAction(HandleVariant.GetAction());
			if (bRemovedHandleItem)
			{
				if (bIsEventRow)
				{
					EventCollectionEdits::ClearStaleBrowserPreviewEventsOfDescendants(*Collection);
				}
				RebuildEventTree(true /* bRebuildListView */);
			}
		});
		SyncCollectionToRegistry();

		if (bIsEventRow)
		{
			if (USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr)
			{
				EditorSubsystem->RemoveFavorite(FSoftObjectPath(Collection), RemovedEventName);
			}
		}
	}

	void FEventCollectionEditor::DeleteSelection()
	{
		const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();
		if (!SelectedHandle.IsValid())
		{
			return;
		}

		DeleteHandle(*SelectedHandle);

		if (EventListView.IsValid())
		{
			FSlateApplication::Get().SetKeyboardFocus(EventListView, EFocusCause::SetDirectly);
		}
	}

	bool FEventCollectionEditor::CanDeleteSelection() const
	{
		const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();
		if (!SelectedHandle.IsValid())
		{
			return false;
		}

		const FName RowEventName = SelectedHandle->GetEvent().EventName;
		if (InheritedEventNames.Contains(RowEventName))
		{
			return false;
		}

		return !SelectedHandle->IsEvent() || !OverriddenEventNames.Contains(RowEventName);
	}

	void FEventCollectionEditor::DuplicateSelection()
	{
		const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();
		if (!SelectedHandle.IsValid())
		{
			return;
		}

		if (SelectedHandle->IsAction())
		{
			const FActionHandle SourceAction = SelectedHandle->GetAction();
			DuplicateAction(SourceAction);

			const FActionHandle CopiedAction = { .Event = SourceAction.Event, .Index = SourceAction.Index + 1 };
			SelectActionInTree(CopiedAction);
		}
		else
		{
			DuplicateEvent(SelectedHandle->GetEvent().EventName);
		}
	}

	bool FEventCollectionEditor::CanDuplicateSelection() const
	{
		const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();
		if (!SelectedHandle.IsValid())
		{
			return false;
		}

		return SelectedHandle->IsEvent() || !InheritedEventNames.Contains(SelectedHandle->GetEvent().EventName);
	}

	void FEventCollectionEditor::PasteFromClipboard()
	{
		using namespace UE::Subsonic::Core;

		const ESubsonicClipboardContent ClipboardContent = PeekClipboardContent();
		if (ClipboardContent == ESubsonicClipboardContent::Events)
		{
			FSubsonicEventCollectionClipboardData ClipboardData;
			if (PasteEventsFromClipboard(ClipboardData))
			{
				PasteEvents(ClipboardData);
			}
			return;
		}

		if (ClipboardContent != ESubsonicClipboardContent::Actions)
		{
			return;
		}

		const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();
		if (!SelectedHandle.IsValid() || InheritedEventNames.Contains(SelectedHandle->GetEvent().EventName))
		{
			return;
		}

		FSubsonicEventCollectionClipboardData ClipboardData;
		if (PasteActionsFromClipboard(ClipboardData))
		{
			const int32 InsertIndex = SelectedHandle->IsAction() ? SelectedHandle->GetAction().Index + 1 : INDEX_NONE;
			PasteActions(ClipboardData, SelectedHandle->GetEvent(), InsertIndex);
		}
	}

	bool FEventCollectionEditor::CanPasteFromClipboard() const
	{
		switch (PeekClipboardContent())
		{
			case ESubsonicClipboardContent::Events:
			{
				return true;
			}

			case ESubsonicClipboardContent::Actions:
			{
				const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();
				return SelectedHandle.IsValid() && !InheritedEventNames.Contains(SelectedHandle->GetEvent().EventName);
			}

			default:
			{
				return false;
			}
		}
	}

	void FEventCollectionEditor::PasteEvents(const FSubsonicEventCollectionClipboardData& ClipboardData)
	{
		using namespace UE::Subsonic::Core;

		USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		TArray<FName> BoundNames;
		for (const FSubsonicEvent& Event : ClipboardData.Events)
		{
			for (const FSubsonicEventActionDefinition& ActionDefinition : Event.GetActionCollection())
			{
				AudioHandleTypes::AppendBoundNames(ActionDefinition, BoundNames);
			}
		}

		FName FirstPastedName;
		TransactEventCollection(LOCTEXT("PasteEventsDescription", "Paste Subsonic events"), [this, &ClipboardData, &BoundNames, &FirstPastedName, Collection](FSubsonicEventCollectionDefinition& Definition)
		{
			TArray<FName> PastedEventNames;
			for (int32 EventIndex = 0; EventIndex < ClipboardData.Events.Num(); ++EventIndex)
			{
				const FName NewEventName = GenerateUniqueEventName(ClipboardData.EventNames[EventIndex], BoundNames);
				FSubsonicEvent Instance = CollectionUtilities::DuplicateEvent(ClipboardData.Events[EventIndex]);
				FSubsonicEvent* PastedEvent = Definition.AddEvent(NewEventName, MoveTemp(Instance));
				if (!PastedEvent)
				{
					continue;
				}

				for (FSubsonicEventActionDefinition& ActionDefinition : PastedEvent->GetMutableActionCollection())
				{
					if (FSubsonicEventActionBase* ActionBase = ActionDefinition.GetMutableActionBase())
					{
						ActionBase->OnPostLoad();
					}
				}

				PastedEventNames.Add(NewEventName);
				if (FirstPastedName.IsNone())
				{
					FirstPastedName = NewEventName;
				}
			}

			const TArray<FSubsonicEventActionDefinition*> PastedActions = EventCollectionEdits::GetMutableEventActions(Definition, PastedEventNames);
			EventCollectionEdits::AdoptCopiedActions(*Collection, Definition, PastedActions);
			Definition.RemoveStaleBindings(Collection->GetHandle());
			Definition.BindAllParameters();
		});

		SyncCollectionToRegistry();

		if (FirstPastedName.IsNone())
		{
			RebuildEventTree(true /* bRebuildListView */);
			return;
		}

		BeginInlineRename(FirstPastedName);
	}

	void FEventCollectionEditor::PasteActions(const FSubsonicEventCollectionClipboardData& ClipboardData, const FEventHandle& EventHandle, int32 InsertIndex)
	{
		using namespace UE::Subsonic::Core;

		USubsonicEventCollection* Collection = GetEventCollection();
		const FSubsonicEvent* TargetEvent = Collection ? Collection->GetDefinition().FindEvent(EventHandle) : nullptr;
		if (!TargetEvent)
		{
			return;
		}

		const int32 NumExistingActions = TargetEvent->GetActionCollection().Num();
		const int32 FirstPastedIndex = (InsertIndex >= 0 && InsertIndex < NumExistingActions) ? InsertIndex : NumExistingActions;

		const FText TransactionDesc = FText::Format(
			LOCTEXT("PasteActionsDescription", "Paste actions into event '{0}'"),
			FText::FromName(EventHandle.EventName));

		int32 NumPasted = 0;
		TransactEventCollection(TransactionDesc, [&ClipboardData, &EventHandle, FirstPastedIndex, &NumPasted, Collection](FSubsonicEventCollectionDefinition& Definition)
		{
			const TArray<FSubsonicEventActionDefinition*> PastedActions = EventCollectionEdits::PasteActions(*Collection, Definition, EventHandle, FirstPastedIndex, ClipboardData.Actions);
			NumPasted = PastedActions.Num();

			Definition.RemoveStaleBindings(Collection->GetHandle());
			Definition.BindAllParameters();
		});

		if (NumPasted == 0)
		{
			return;
		}

		SyncCollectionToRegistry();

		// Select the last of the run so a repeated paste continues below it rather than re-inserting at
		// the original position.
		const FActionHandle PastedHandle = { .Event = EventHandle, .Index = FirstPastedIndex + NumPasted - 1 };
		SelectActionInTree(PastedHandle);
	}

	void FEventCollectionEditor::RenameSelection()
	{
		const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();
		if (SelectedHandle.IsValid() && SelectedHandle->IsEvent())
		{
			BeginInlineRename(SelectedHandle->GetEvent().EventName);
		}
	}

	bool FEventCollectionEditor::CanRenameSelection() const
	{
		// An action has no name of its own, and an inherited event row renders a read-only name box.
		const TSharedPtr<FHandleVariant> SelectedHandle = GetSelectedHandle();
		return SelectedHandle.IsValid()
			&& SelectedHandle->IsEvent()
			&& !InheritedEventNames.Contains(SelectedHandle->GetEvent().EventName);
	}

	void FEventCollectionEditor::BuildTransport()
	{
		TSharedRef<FExtender> ToolbarExtender = MakeShared<FExtender>();
		ToolbarExtender->AddToolBarExtension(
			"Asset",
			EExtensionHook::After,
			GetToolkitCommands(),
			FToolBarExtensionDelegate::CreateLambda([this](FToolBarBuilder& ToolbarBuilder)
			{
				const FEventCollectionEditorCommands& Commands = FEventCollectionEditorCommands::Get();

				ToolbarBuilder.BeginSection("Transport");
				{
					ToolbarBuilder.BeginStyleOverride("Toolbar.BackplateLeft");
					{
						ToolbarBuilder.AddToolBarButton(Commands.StartAudition, NAME_None, { }, { },
							TAttribute<FSlateIcon>::Create([this]()
							{
								if (!PreviewExecutor.IsValid())
								{
									static const FSlateIcon IconInactiveValid = FSlateIcon("SubsonicStyle", "SubsonicEditor.Play.Inactive.Valid");
									static const FSlateIcon IconInactiveWarning = FSlateIcon("SubsonicStyle", "SubsonicEditor.Play.Inactive.Warning");
									return bHasValidationFindings ? IconInactiveWarning : IconInactiveValid;
								}

								static const FSlateIcon IconActiveValid = FSlateIcon("SubsonicStyle", "SubsonicEditor.Play.Active.Valid");
								static const FSlateIcon IconActiveWarning = FSlateIcon("SubsonicStyle", "SubsonicEditor.Play.Active.Warning");
								return bHasValidationFindings ? IconActiveWarning : IconActiveValid;
							})
						);
					}
					ToolbarBuilder.EndStyleOverride();

					ToolbarBuilder.BeginStyleOverride("Toolbar.BackplateRight");
					{
						ToolbarBuilder.AddToolBarButton(Commands.StopAudition, NAME_None, { }, { },
							TAttribute<FSlateIcon>::Create([this]()
							{
								if (PreviewExecutor.IsValid())
								{
									static const FSlateIcon IconActive = FSlateIcon("SubsonicStyle", "SubsonicEditor.Stop.Active");
									return IconActive;
								}

								static const FSlateIcon IconInactive = FSlateIcon("SubsonicStyle", "SubsonicEditor.Stop.Inactive");
								return IconInactive;
							})
						);
					}
					ToolbarBuilder.EndStyleOverride();
				}
				ToolbarBuilder.EndSection();

				// A drop-down of its own, as the level editor's Cinematics is. Not a simple combo box, which the toolbar would fold
				// into Stop, the button before it, as Stop's options.
				ToolbarBuilder.BeginSection("AutoAudition");
				{
					ToolbarBuilder.BeginStyleOverride("AssetEditorToolbar");
					{
						ToolbarBuilder.AddComboButton(
							FUIAction(),
							FOnGetContent::CreateSP(this, &FEventCollectionEditor::BuildAutoAuditionMenu),
							LOCTEXT("AutoAuditionEvents", "Auto-Audition Events"),
							LOCTEXT("AutoAuditionEvents_ToolTip", "Select from the dropdown events that execute as soon as audition begins in this tool (using spacebar or the adjacent \"play\" icon)."),
							TAttribute<FSlateIcon>::Create([this]()
							{
								static const FSlateIcon IconActive = FSlateIcon("SubsonicStyle", "SubsonicEditor.Audition.Transport.Active");
								static const FSlateIcon IconInactive = FSlateIcon("SubsonicStyle", "SubsonicEditor.Audition.Transport");
								const USubsonicEventCollection* EventCollection = GetEventCollection();
								return EventCollection && AuditionControls::HasAutoAuditionEvents(EventCollection->GetDefinition()) ? IconActive : IconInactive;
							}));
					}
					ToolbarBuilder.EndStyleOverride();
				}
				ToolbarBuilder.EndSection();

				// The Content Browser's preview of the collection, which audition does not play. The event's drop-down is laid out as
				// the level editor's mode drop-down, naming what is picked.
				ToolbarBuilder.BeginSection("BrowserPreview");
				{
					ToolbarBuilder.AddSeparator();

					ToolbarBuilder.BeginStyleOverride("CalloutToolbar");
					{
						ToolbarBuilder.AddComboButton(
							FUIAction(),
							FOnGetContent::CreateSP(this, &FEventCollectionEditor::BuildPreviewEventMenu),
							TAttribute<FText>::Create([this]()
							{
								const USubsonicEventCollection* EventCollection = GetEventCollection();
								const FName EventName = EventCollection ? EventCollection->GetDefinition().GetBrowserPreviewSettings().EventName : NAME_None;
								return EventName.IsNone() ? LOCTEXT("PreviewEvent", "Preview Event") : FText::FromName(EventName);
							}),
							LOCTEXT("PreviewEvent_ToolTip", "Event executed in Content Browsers to be previewed."),
							FSlateIcon("SubsonicStyle", "SubsonicEditor.Speaker"));
					}
					ToolbarBuilder.EndStyleOverride();

					ToolbarBuilder.AddWidget(SNew(SSubsonicPreviewTimeout).Collection(GetEventCollection()));
				}
				ToolbarBuilder.EndSection();
			})
		);

		AddToolbarExtender(ToolbarExtender);
	}

	TSharedRef<SWidget> FEventCollectionEditor::BuildAutoAuditionMenu()
	{
		FMenuBuilder MenuBuilder(true /* bInShouldCloseWindowAfterMenuSelection */, nullptr);
		MenuBuilder.BeginSection("AutoAuditionEvents", LOCTEXT("AutoAuditionEventsSection", "Auto-Audition Events"));
		MenuBuilder.AddWidget(SNew(SSubsonicAutoAuditionEvents).Collection(GetEventCollection()), FText::GetEmpty(), true /* bNoIndent */);
		MenuBuilder.EndSection();
		return MenuBuilder.MakeWidget();
	}

	TSharedRef<SWidget> FEventCollectionEditor::BuildPreviewEventMenu()
	{
		return SNew(SSubsonicPreviewEventPicker)
			.Collection(GetEventCollection())
			.OnPicked_Lambda([]()
			{
				FSlateApplication::Get().DismissAllMenus();
			});
	}

	void FEventCollectionEditor::ExecutePreviewEvent(const FEventHandle& EventHandle)
	{
		if (!PreviewExecutor.IsValid())
		{
			// Starting the executor validates as part of the audition attempt.
			RestartAudition(false /* bAutoEventsEnabled */);
		}
		else
		{
			// Auditioning against an executor that is already running is still an audition attempt.
			RefreshValidationDiagnostics();
		}

		if (PreviewExecutor.IsValid())
		{
			PreviewExecutor->GetExecutor().ExecuteEvent(EventHandle.EventName, { });

			// Record Lerp start time for the play button green Lerp animation
			EventExecuteLerpTimes.Add(EventHandle.EventName, FSlateApplication::Get().GetCurrentTime());

			// Register an active timer on the event list to force repaints during the Lerp
			if (EventListView.IsValid())
			{
				EventListView->RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateLambda(
					[this](double, float) -> EActiveTimerReturnType
					{
						const double Now = FSlateApplication::Get().GetCurrentTime();
						bool bAnyActive = false;
						for (auto It = EventExecuteLerpTimes.CreateIterator(); It; ++It)
						{
							if (Now - It->Value < EventCollectionEditorPrivate::IconLerpDuration)
							{
								bAnyActive = true;
							}
							else
							{
								It.RemoveCurrent();
							}
						}
						return bAnyActive ? EActiveTimerReturnType::Continue : EActiveTimerReturnType::Stop;
					}
				));
			}
		}
	}

	FName FEventCollectionEditor::GetEditorName() const
	{
		return FEventCollectionEditor::EditorName;
	}

	void FEventCollectionEditor::NotifyPostChange(const FPropertyChangedEvent& PropertyChangedEvent, FEditPropertyChain* PropertyThatChanged)
	{
		using namespace UE::Subsonic::Core;

		// A change to the collection's inheritance references alters the effective event and parameter
		// surface, so the event tree, the Parameters and Details tabs must re-derive their rows.
		// Match the references property anywhere in the chain (the chain root is the embedded
		// CollectionDefinition), mirroring USubsonicEventCollection::PostEditChangeChainProperty.
		// The parameter store is matched on its owning struct as well as its name: an event carries a
		// store under the same property name, and an edit to that one leaves the collection's own
		// parameters alone.
		const FName ReferencesPropertyName = FSubsonicEventCollectionDefinition::GetCollectionReferencesPropertyName();
		const FName ParametersPropertyName = FSubsonicEventCollectionDefinition::GetParametersPropertyName();
		const FName ActionCollectionPropertyName = FSubsonicEvent::GetActionCollectionPropertyName();
		bool bIsReferencesChange = false;
		bool bIsParametersChange = false;
		bool bIsActionChange = false;
		bool bIsParameterStoreChange = false;
		if (PropertyThatChanged)
		{
			for (FEditPropertyChain::TDoubleLinkedListNode* Node = PropertyThatChanged->GetHead(); Node; Node = Node->GetNextNode())
			{
				const FProperty* ChainProperty = Node->GetValue();
				if (!ChainProperty)
				{
					continue;
				}

				if (ChainProperty->GetFName() == ReferencesPropertyName)
				{
					bIsReferencesChange = true;
					break;
				}

				if (ChainProperty->GetFName() == ParametersPropertyName
					&& ChainProperty->GetOwnerStruct() == FSubsonicEventCollectionDefinition::StaticStruct())
				{
					bIsParametersChange = true;
				}

				if (ChainProperty->GetFName() == ActionCollectionPropertyName
					&& ChainProperty->GetOwnerStruct() == FSubsonicEvent::StaticStruct())
				{
					bIsActionChange = true;
				}

				const FStructProperty* ChainStructProperty = CastField<FStructProperty>(ChainProperty);
				if (ChainStructProperty && ChainStructProperty->Struct == FInstancedPropertyBag::StaticStruct())
				{
					bIsParameterStoreChange = true;
				}
			}
		}

		if (bIsReferencesChange)
		{
			// Defer to next tick: the collection's PostEditChangeChainProperty rebinds parameters after
			// this returns, and the Parameters view that is mid-dispatch must not be rebuilt here.
			TWeakPtr<FEventCollectionEditor> WeakThis = SharedThis(this);
			FTSTicker::GetCoreTicker().AddTicker(TEXT("SubsonicEventCollectionEditor::RefreshOnReferencesChange"), 0.0f, [WeakThis](float)
			{
				if (TSharedPtr<FEventCollectionEditor> Editor = WeakThis.Pin())
				{
					Editor->RefreshAllViews();
					// The picker groups events by inheritance, so push the changed parent set into the
					// registry for the open collection instead of waiting for the asset to be saved.
					Editor->SyncCollectionToRegistry();
				}
				return false;
			});
		}
		else if (bIsParametersChange && (PropertyChangedEvent.ChangeType & EPropertyChangeType::Interactive) == 0)
		{
			// Overriding, reverting, adding, removing or renaming a variable changes the set of names the
			// collection authors locally, which is what the References cards count as shadowed and what
			// the registry entry carries for the pickers. Sync rather than refresh: the registry only
			// broadcasts once the name set actually differs, and the views that care are listening, so a
			// value edit costs a comparison and a details panel mid-edit is never rebuilt under the user.
			TWeakPtr<FEventCollectionEditor> WeakThis = SharedThis(this);
			FTSTicker::GetCoreTicker().AddTicker(TEXT("SubsonicEventCollectionEditor::SyncOnParametersChange"), 0.0f, [WeakThis](float)
			{
				if (TSharedPtr<FEventCollectionEditor> Editor = WeakThis.Pin())
				{
					Editor->SyncCollectionToRegistry();
				}
				return false;
			});
		}

		// If a collection parameter's value changed, then what the audition plays follows it, through each binding on it,
		// Private parameters included, as their seeded values are what a play reads (see
		// FSubsonicExecutor::NotifyCollectionParametersEdited). The collection's PostEditChangeChainProperty has seeded the
		// new value into the properties bound to it by now. If the chain names no one parameter, as for a paste over the
		// whole bag, then the edit can have changed any of them.
		if (bIsParametersChange && PreviewExecutor.IsValid() && PropertyThatChanged)
		{
			TArray<FName> EditedNames;
			if (const FName EditedName = FindEditedParameterName(*PropertyThatChanged); !EditedName.IsNone())
			{
				EditedNames.Add(EditedName);
			}
			else if (const USubsonicEventCollection* Collection = GetEventCollection())
			{
				Collection->GetDefinition().GetParameters().ForEachParameter([&EditedNames](const FPropertyBagPropertyDesc& Desc, ESubsonicMemberAccess /*Access*/)
				{
					EditedNames.Add(Desc.Name);
				});
			}

			PreviewExecutor->GetExecutor().NotifyCollectionParametersEdited(EditedNames);
		}

		// Inspector -> card. An edit that changes what an inspected card's rows are built from (an array
		// element added, removed or replaced, a new wave, a mode such as Play Source's Single or Selector,
		// whether an enum or an instanced struct's type, such as the kind of sound a Play Source plays) regenerates the row. The collection's own PostEditChangeChainProperty has already pruned and
		// rebound by now, so only the view follows. Other value sets need nothing: card widgets re-read the
		// action every frame, and nothing inside a parameter store shapes a card's rows.
		const EPropertyChangeType::Type StructuralChangeTypes = EPropertyChangeType::ArrayAdd
			| EPropertyChangeType::ArrayRemove
			| EPropertyChangeType::ArrayClear
			| EPropertyChangeType::ArrayMove
			| EPropertyChangeType::Duplicate;
		const FProperty* ChangedProperty = PropertyChangedEvent.Property;
		const FStructProperty* ChangedStructProperty = CastField<FStructProperty>(ChangedProperty);
		const bool bIsInstancedStructChange = ChangedStructProperty && ChangedStructProperty->Struct == FInstancedStruct::StaticStruct();
		const bool bIsCardSourceChange = ChangedProperty && (ChangedProperty->IsA<FObjectPropertyBase>() || ChangedProperty->IsA<FEnumProperty>() || bIsInstancedStructChange);
		if (bIsActionChange
			&& !bIsParameterStoreChange
			&& (PropertyChangedEvent.ChangeType & EPropertyChangeType::Interactive) == 0
			&& ((PropertyChangedEvent.ChangeType & StructuralChangeTypes) != 0 || bIsCardSourceChange)
			&& TreeDetailsView.IsValid())
		{
			for (const TSharedPtr<FHandleVariant>& RootHandle : EventTreeRootHandles)
			{
				if (RootHandle.IsValid() && RootHandle->GetEvent().EventName == TreeDetailsView->Event)
				{
					const TArray<TSharedPtr<FHandleVariant>>& ActionRowHandles = RootHandle->GetActionRowHandles();
					if (ActionRowHandles.IsValidIndex(TreeDetailsView->ActionIndex) && ActionRowHandles[TreeDetailsView->ActionIndex]->GetCustomization().IsValid())
					{
						RequestActionEventViewRefresh();
					}
					break;
				}
			}
		}

		// Preserve the audition-parameter live-update behavior handled by the leaf overload.
		FNotifyHook::NotifyPostChange(PropertyChangedEvent, PropertyThatChanged);
	}

	void FEventCollectionEditor::NotifyPostChange(const FPropertyChangedEvent& PropertyChangedEvent, FProperty* PropertyThatChanged)
	{
		if (!TreeDetailsView.IsValid() || TreeDetailsView->ActionIndex < 0)
		{
			return;
		}

		const USubsonicEventCollection* Collection = GetEventCollection();
		if (!Collection)
		{
			return;
		}

		const FCollectionHandle CollectionHandle = Collection->GetHandle();
		const FActionHandle ActionHandle =
		{
			.Event = { .Collection = CollectionHandle, .EventName = TreeDetailsView->Event },
			.Index = TreeDetailsView->ActionIndex
		};

		PushActionParametersToAudition(ActionHandle);
		NotifyActionEdited(ActionHandle, (PropertyChangedEvent.ChangeType & EPropertyChangeType::Interactive) != 0);
	}

	void FEventCollectionEditor::RefreshAllViews()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEventCollectionEditor::RefreshAllViews);

		// The subsystem carried the selection through an edit made outside this editor, to this collection or a parent.
		// Applied before the Inspector refreshes below, so it never shows the old target.
		// An audio object in the Details panel keeps it.
		USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
		const bool bRestoresSelection = bIsSelectionRestorePending && !bIsInspectingAudioObject;
		bIsSelectionRestorePending = false;
		if (bRestoresSelection && EditorSubsystem && TreeDetailsView.IsValid())
		{
			const FActionHandle Selection = EditorSubsystem->GetSelection(*this);
			TreeDetailsView->Event = Selection.Event.EventName;
			TreeDetailsView->ActionIndex = Selection.Index;

			// The selected action may have moved into a collapsed event.
			if (Selection.Index != INDEX_NONE)
			{
				CollapsedEventNames.Remove(Selection.Event.EventName);
			}
		}

		RebuildEventTree(true /* bRebuildListView */);

		// The Parameters tab and the event Inspector are property customizations over view objects that
		// pull in the collection's data indirectly, so a structural change to the collection (overriding
		// or reverting an inherited parameter, an ancestor edit) does not otherwise prompt them to rebuild,
		// leaving stale rows. Force both to re-derive their rows from the current data.
		if (VariablesDetailsView.IsValid())
		{
			VariablesDetailsView->ForceRefresh();
		}
		if (EventTreeInspectorView.IsValid())
		{
			EventTreeInspectorView->ForceRefresh();
		}

		// Cards are re-derived rather than patched: undo can drop a reference with no gesture from the tab.
		if (ReferencesWidget.IsValid())
		{
			ReferencesWidget->Refresh();
		}

		if (const USubsonicEventCollection* Collection = GetEventCollection())
		{
			KnownParameterNames = EventCollectionEditorPrivate::GetLocalParameterNames(Collection->GetDefinition());
		}

		if (bRestoresSelection)
		{
			RestoreSelectionFromInspector();
		}
	}

	void FEventCollectionEditor::HandleCollectionEdited(const USubsonicEventCollection& EditedCollection)
	{
		if (&EditedCollection != GetEventCollection())
		{
			return;
		}

		// Actions may have moved, so per-action UI state is stale and the rows held before the edit are gone.
		FSlateApplication::Get().DismissAllMenus();
		ActionBodyExpansionOverrides.Empty();
		ActionNameRequest.Reset();
		PendingActionSelection = { };

		// The subsystem moved the selection along with the edit; clearing the rows resets it, so it is put back.
		USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
		const FActionHandle Selection = EditorSubsystem ? EditorSubsystem->GetSelection(*this) : FActionHandle();
		ClearEventTreeSelection(ESelectInfo::Direct);
		if (EditorSubsystem)
		{
			EditorSubsystem->SetSelection(*this, EditedCollection, Selection);
		}

		bIsSelectionRestorePending = true;
		RequestRefreshAllViews();

		// An edit made outside the editor, such as a script's, can change any collection parameter's default, so the audition is
		// told of every one.
		if (PreviewExecutor.IsValid())
		{
			TArray<FName> EditedNames;
			EditedCollection.GetDefinition().GetParameters().ForEachParameter([&EditedNames](const FPropertyBagPropertyDesc& Desc, ESubsonicMemberAccess /*Access*/)
			{
				EditedNames.Add(Desc.Name);
			});
			PreviewExecutor->GetExecutor().NotifyCollectionParametersEdited(EditedNames);
		}
	}

	void FEventCollectionEditor::RequestRefreshAllViews()
	{
		if (bIsRefreshAllViewsPending)
		{
			return;
		}

		bIsRefreshAllViewsPending = true;
		TWeakPtr<FEventCollectionEditor> WeakThis = SharedThis(this);
		FTSTicker::GetCoreTicker().AddTicker(TEXT("SubsonicEventCollectionEditor::RefreshAllViews"), 0.0f, [WeakThis](float)
		{
			TSharedPtr<FEventCollectionEditor> Editor = WeakThis.Pin();
			if (Editor.IsValid())
			{
				Editor->bIsRefreshAllViewsPending = false;
				Editor->RefreshAllViews();
			}
			return false;
		});
	}

	void FEventCollectionEditor::PostUndo(bool bSuccess)
	{
		FSlateApplication::Get().DismissAllMenus();

		// Undo and redo free every action and allocate new ones, often at the addresses just freed, so a key
		// that survives would attach its choice to whichever action now sits there.
		ActionBodyExpansionOverrides.Empty();

		// The action a name was asked for may be gone, and the edit a decline would undo may no longer be the latest.
		ActionNameRequest.Reset();

		// The selection a script edit carried over fits the layout this undo just replaced, so the Inspector's stands,
		// unless its event is gone, as after undoing a rename.
		bIsSelectionRestorePending = false;
		const USubsonicEventCollection* Collection = GetEventCollection();
		const FName TargetEventName = TreeDetailsView.IsValid() ? TreeDetailsView->Event : NAME_None;
		const Core::FSubsonicEvent* TargetEvent = Collection ? Collection->GetDefinition().FindEffectiveEvent(TargetEventName) : nullptr;
		if (!TargetEventName.IsNone() && !TargetEvent)
		{
			TreeDetailsView->Event = NAME_None;
			TreeDetailsView->ActionIndex = INDEX_NONE;
		}
		RefreshAllViews();

		USubsonicEditorSubsystem* SelectionSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr;
		if (SelectionSubsystem && Collection && TreeDetailsView.IsValid())
		{
			const FActionHandle Selection { .Event = { .Collection = Collection->GetHandle(), .EventName = TreeDetailsView->Event }, .Index = TreeDetailsView->ActionIndex };
			SelectionSubsystem->SetSelection(*this, *Collection, Selection);
		}
		SyncCollectionToRegistry();

		// Favorites are a per-user preference outside the transaction buffer, so undo / redo cannot restore
		// one it dropped, but it can leave one pointing at an event that no longer exists (a reverted rename
		// or delete). Prune those orphans now rather than waiting for the next editor load.
		if (USubsonicEditorSubsystem* EditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<USubsonicEditorSubsystem>() : nullptr)
		{
			EditorSubsystem->ReconcileFavorites();
		}

		FEditorUndoClient::PostUndo(bSuccess);
	}

	void FEventCollectionEditor::RestartAudition(bool bAutoEventsEnabled)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FEventCollectionEditor::RestartAudition);

		// Every path that spins up the preview executor funnels through here, so this is where an
		// audition attempt re-runs validation: the rows and the transport icon report the collection's
		// current state before it is heard, not the state it was in at the last edit.
		RefreshValidationDiagnostics();

		const USubsonicEventCollection* EventCollection = GetEventCollection();
		if (!EventCollection)
		{
			return;
		}

		const TSharedRef<FSubsonicPreviewScene> Scene = GetOrCreatePreviewScene();
		AActor* EmitterActor = Scene->GetEmitterActor();
		if (!EmitterActor || !Scene->GetAudioDevice())
		{
			return;
		}

		if (PreviewExecutor.IsValid())
		{
			PreviewExecutor->Unregister();
		}

		// Parenting to the emitter rather than the transient package is what gives executor-scoped
		// components an attach target, and so a position to attenuate from.
		PreviewExecutor.Reset(USubsonicEventCollectionExecutor::Create(*EmitterActor, "PreviewExecutor", *EventCollection, Scene->GetAudioDeviceId()));

		Scene->SetAuditioning(true);

		if (!bAutoEventsEnabled)
		{
			return;
		}

		const double LerpTime = FSlateApplication::Get().GetCurrentTime();
		const FSubsonicEventCollectionDefinition& CollectionDefinition = EventCollection->GetDefinition();

		// Iterate the EFFECTIVE event set so an inherited event whose authoring ancestor has
		// auto-audition set also auto-fires (GetAutoAudition resolves through ancestors),
		// consistent with the flag shown on inherited Inspector rows.
		CollectionDefinition.ForEachEffectiveEvent(
		[this, &CollectionDefinition, LerpTime](FName EventName, const FSubsonicEvent& /*Event*/, bool /*bIsInherited*/, const Core::FEventCollectionAncestorMetadata&)
		{
			if (CollectionDefinition.GetAutoAudition(EventName))
			{
				PreviewExecutor->GetExecutor().ExecuteEvent(EventName, { });
				EventExecuteLerpTimes.Add(EventName, LerpTime);
			}
		});

		// Register an active timer to repaint during the Lerp
		if (EventExecuteLerpTimes.Num() > 0 && EventListView.IsValid())
		{
			EventListView->RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateLambda(
				[this](double, float) -> EActiveTimerReturnType
				{
					const double Now = FSlateApplication::Get().GetCurrentTime();
					bool bAnyActive = false;
					for (auto It = EventExecuteLerpTimes.CreateIterator(); It; ++It)
					{
						if (Now - It->Value < EventCollectionEditorPrivate::IconLerpDuration)
						{
							bAnyActive = true;
						}
						else
						{
							It.RemoveCurrent();
						}
					}
					return bAnyActive ? EActiveTimerReturnType::Continue : EActiveTimerReturnType::Stop;
				}
			));
		}
	}

	void FEventCollectionEditor::StartAudition()
	{
		if (!PreviewExecutor.IsValid())
		{
			RestartAudition();
		}
	}

	void FEventCollectionEditor::StopAudition()
	{
		if (PreviewExecutor.IsValid())
		{
			PreviewExecutor->Unregister();
			PreviewExecutor.Reset();
		}

		if (!PreviewScene.IsValid())
		{
			return;
		}

		PreviewScene->ResetAudioState();
		PreviewScene->SetAuditioning(false);
	}

	bool FEventCollectionEditor::IsAuditioning() const
	{
		return PreviewExecutor.IsValid();
	}

	USubsonicEventCollectionExecutor* FEventCollectionEditor::GetAuditionExecutor() const
	{
		return PreviewExecutor.Get();
	}

	void FEventCollectionEditor::ToggleAudition()
	{
		if (PreviewExecutor.IsValid())
		{
			StopAudition();
		}
		else
		{
			RestartAudition();
		}
	}

	bool FEventCollectionEditor::ConfirmBindingEdit()
	{
		if (!PreviewExecutor.IsValid())
		{
			return true;
		}

		const EAppReturnType::Type Result = FMessageDialog::Open(EAppMsgType::OkCancel,
			LOCTEXT("StopAuditionForBindingEdit", "Changing a parameter binding stops audition.\r\n\r\nStop audition and apply binding?"),
			LOCTEXT("StopAuditionForBindingEdit_Title", "Stop Audition?"));
		if (Result != EAppReturnType::Ok)
		{
			return false;
		}

		StopAudition();
		return true;
	}

	void FEventCollectionEditor::HandleEndPIE(const bool /*bIsSimulatingInEditor*/)
	{
		if (!PreviewScene.IsValid())
		{
			return;
		}

		StopAudition();

		if (!PreviewScene->RecreateAudioDevice())
		{
			return;
		}

		// Told afterwards rather than before: the analyzer holds the submix it patched by weak pointer,
		// and that submix went with the device, so there is no live registration left to unwind.
		if (SubmixAnalyzerRack.IsValid())
		{
			SubmixAnalyzerRack->SetAudioDeviceId(PreviewScene->GetAudioDeviceId());
		}
	}

	TSharedRef<FSubsonicPreviewScene> FEventCollectionEditor::GetOrCreatePreviewScene()
	{
		if (!PreviewScene.IsValid())
		{
			PreviewScene = MakeShared<FSubsonicPreviewScene>();

			// Guarded rather than tied to the scene: a scene is stood up again after a PIE session, and
			// both of these outlive any one of them.
			if (!ApplicationActivationHandle.IsValid())
			{
				ApplicationActivationHandle = FSlateApplication::Get().OnApplicationActivationStateChanged().AddSP(
					this, &FEventCollectionEditor::HandleApplicationActivationChanged);
			}

			if (!EndPIEHandle.IsValid())
			{
				EndPIEHandle = UE::Editor::PIE::OnShutdown.AddSP(this, &FEventCollectionEditor::HandleEndPIE);
			}
		}

		return PreviewScene.ToSharedRef();
	}

	TSharedPtr<FSubsonicSubmixAnalyzerRack> FEventCollectionEditor::GetOrCreateSubmixAnalyzerRack()
	{
		if (SubmixAnalyzerRack.IsValid())
		{
			return SubmixAnalyzerRack;
		}

		const ::Audio::FDeviceId PreviewDeviceId = GetOrCreatePreviewScene()->GetAudioDeviceId();
		if (PreviewDeviceId == INDEX_NONE)
		{
			return nullptr;
		}

		SubmixAnalyzerRack = MakeShared<FSubsonicSubmixAnalyzerRack>(PreviewDeviceId);

		return SubmixAnalyzerRack;
	}

	void FEventCollectionEditor::HandleApplicationActivationChanged(bool bIsActive)
	{
		if (!PreviewScene.IsValid())
		{
			return;
		}

		const bool bAllowBackgroundAudio = GetDefault<ULevelEditorMiscSettings>()->bAllowBackgroundAudio;
		PreviewScene->SetMuted(!bIsActive && !bAllowBackgroundAudio);
	}
} // namespace UE::Subsonic::Editor
#undef LOCTEXT_NAMESPACE // SubsonicEditor
