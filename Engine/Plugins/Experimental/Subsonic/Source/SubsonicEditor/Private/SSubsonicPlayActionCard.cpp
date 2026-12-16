// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SSubsonicPlayActionCard.h"

#include "Algo/AnyOf.h"
#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "ContentBrowserDelegates.h"
#include "Delegates/Delegate.h"
#include "Dialog/SMessageDialog.h"
#include "DragAndDrop/AssetDragDropOp.h"
#include "DragAndDrop/DecoratedDragDropOp.h"
#include "Framework/Application/IMenu.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "GenericPlatform/ICursor.h"
#include "Input/DragAndDrop.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Layout/Geometry.h"
#include "Layout/Margin.h"
#include "Layout/SlateRect.h"
#include "Layout/Visibility.h"
#include "Layout/WidgetPath.h"
#include "Math/Color.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "Metasound.h"
#include "Misc/Attribute.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Optional.h"
#include "Sound/SoundWave.h"
#include "SoundWaveLaneDataCache.h"
#include "SSubsonicAssetSlot.h"
#include "SSoundContainerWidgets.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateColor.h"
#include "Styling/SlateStyleRegistry.h"
#include "Styling/SlateTypes.h"
#include "Styling/WidgetStyle.h"
#include "SubsonicBindingMenu.h"
#include "SubsonicBindingUtils.h"
#include "SubsonicEventCollectionEdits.h"
#include "SubsonicEventCollectionObjects.h"
#include "SubsonicPlayActionEventViewCustomization.h"
#include "SubsonicSoundContainer.h"
#include "SoundContainerEditSource.h"
#include "SWaveformLane.h"
#include "Textures/SlateIcon.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "WaveformLaneData.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SubsonicPlayActionCard"


namespace UE::Subsonic::Editor
{
	namespace PlayActionCardPrivate
	{
		// The body's lane stretches to the height of the card, which the knob bank sets, and never goes below this.
		constexpr float MinLaneHeight = 76.0f;

		// A selector row's mini lane, and the editable lane the row opens to, which stretches to the row's bank.
		constexpr float SelectorRowLaneHeight = 12.0f;
		constexpr float SelectorRowLaneWidth = 52.0f;
		constexpr float SelectorRowOpenLaneHeight = 64.0f;

		constexpr float SummaryLaneHeight = 16.0f;
		constexpr float SummaryLaneWidth = 54.0f;

		// The binding button on a knob, the size of a lane box's (see SWaveformLane): a square around its link icon.
		constexpr float BindButtonSize = 12.0f;
		constexpr float BindIconSize = 10.0f;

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

		// The lanes, the knobs and their Loop toggle and Browse To button, which the card shares with a sound container's
		// details (see SSoundContainerWidgets.h).
		using namespace UE::SoundContainer::Editor::SoundContainerWidgets;

		// Wraps a selector row, which takes a wave dropped on it in place of its own: OnDropped decides and writes, and
		// CanAcceptDrop decides as the drag enters. While it would take one, it outlines the row, and counts itself in
		// AcceptingRows, so the selector's own drop outline, which adds waves, gives way.
		// Shows Reason on the dragged operation's tooltip with the error icon, as the editor's other drop targets do when they
		// refuse a drop, or restores the operation's own tooltip while Reason is empty.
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

		class SSelectorRowDropTarget : public SCompoundWidget
		{
		public:
			SLATE_BEGIN_ARGS(SSelectorRowDropTarget) { }
				SLATE_ARGUMENT(TFunction<bool(const FDragDropEvent&)>, CanAcceptDrop)
				SLATE_ARGUMENT(TFunction<bool(const FDragDropEvent&)>, OnDropped)
				// Why the row refuses a drag it can't take, shown on the drag, or empty to let the drag pass to the card.
				SLATE_ARGUMENT(TFunction<FText(const FDragDropEvent&)>, GetRefusal)
				SLATE_ARGUMENT(TFunction<void()>, OnRefused)
				SLATE_ARGUMENT(TSharedPtr<int32>, AcceptingRows)
				SLATE_ARGUMENT(const FSlateBrush*, DragOverBrush)
				SLATE_DEFAULT_SLOT(FArguments, Content)
			SLATE_END_ARGS()

			void Construct(const FArguments& InArgs)
			{
				CanAcceptDrop = InArgs._CanAcceptDrop;
				OnDropped = InArgs._OnDropped;
				GetRefusal = InArgs._GetRefusal;
				OnRefused = InArgs._OnRefused;
				AcceptingRows = InArgs._AcceptingRows;
				ChildSlot
				[
					SNew(SOverlay)
					+ SOverlay::Slot()
					[
						InArgs._Content.Widget
					]
					+ SOverlay::Slot()
					[
						SNew(SBorder)
						.BorderImage(InArgs._DragOverBrush)
						.Visibility_Lambda([this]()
						{
							return bIsAcceptingDrop ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
						})
					]
				];
			}

			virtual void OnDragEnter(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent) override
			{
				const bool bAccepts = CanAcceptDrop && CanAcceptDrop(DragDropEvent);
				Refusal = bAccepts || !GetRefusal ? FText::GetEmpty() : GetRefusal(DragDropEvent);
				SetTakingDrag(bAccepts, !Refusal.IsEmpty());
			}

			virtual void OnDragLeave(const FDragDropEvent& DragDropEvent) override
			{
				if (bIsRefusingDrop)
				{
					SetDropRefusalTooltip(DragDropEvent, FText::GetEmpty());
				}
				SetTakingDrag(false, false);
			}

			virtual FReply OnDragOver(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent) override
			{
				// Shown on each move, since leaving a row hands the drag's tooltip back to the card.
				if (bIsRefusingDrop)
				{
					SetDropRefusalTooltip(DragDropEvent, Refusal);
				}
				return bIsAcceptingDrop || bIsRefusingDrop ? FReply::Handled() : FReply::Unhandled();
			}

			virtual FReply OnDrop(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent) override
			{
				const bool bWasAccepting = bIsAcceptingDrop;
				const bool bWasRefusing = bIsRefusingDrop;
				SetTakingDrag(false, false);

				// A refused drop is taken all the same, so the card, which would add the wave, never sees it.
				if (bWasRefusing)
				{
					SetDropRefusalTooltip(DragDropEvent, FText::GetEmpty());
					if (OnRefused)
					{
						OnRefused();
					}
					return FReply::Handled();
				}
				return bWasAccepting && OnDropped && OnDropped(DragDropEvent) ? FReply::Handled() : FReply::Unhandled();
			}

		private:
			// A row that takes the drag, accepting it or refusing it, counts among AcceptingRows, so the card's outline gives way.
			void SetTakingDrag(const bool bAccepting, const bool bRefusing)
			{
				const bool bWasTaking = bIsAcceptingDrop || bIsRefusingDrop;
				const bool bIsTaking = bAccepting || bRefusing;
				if (bIsTaking != bWasTaking && AcceptingRows.IsValid())
				{
					*AcceptingRows += bIsTaking ? 1 : -1;
				}
				bIsAcceptingDrop = bAccepting;
				bIsRefusingDrop = bRefusing;
			}

			TFunction<bool(const FDragDropEvent&)> CanAcceptDrop;
			TFunction<bool(const FDragDropEvent&)> OnDropped;
			TFunction<FText(const FDragDropEvent&)> GetRefusal;
			TFunction<void()> OnRefused;
			TSharedPtr<int32> AcceptingRows;
			FText Refusal;
			bool bIsAcceptingDrop = false;
			bool bIsRefusingDrop = false;
		};

		// The assets the drag carries, or none for any other operation. Points into the event's operation.
		TConstArrayView<FAssetData> GetDraggedAssets(const FDragDropEvent& DragDropEvent)
		{
			const TSharedPtr<FAssetDragDropOp> AssetOperation = DragDropEvent.GetOperationAs<FAssetDragDropOp>();
			return AssetOperation.IsValid() ? TConstArrayView<FAssetData>(AssetOperation->GetAssets()) : TConstArrayView<FAssetData>();
		}

		// The action an edit writes and its sound container (see PlayActionCardModel::FindMutableCardSounds).
		struct FMutableCardSounds
		{
			Core::FSubsonicEventActionBase* Action = nullptr;
			const UScriptStruct* ActionStruct = nullptr;
			FSoundContainer* Sounds = nullptr;
			const FSoundContainerConsumer* Consumer = nullptr;

			explicit operator bool() const
			{
				return Action && ActionStruct && Sounds && Consumer && Consumer->Rules;
			}

			PlayActionCardModel::FCardAction AsCardAction() const
			{
				return PlayActionCardModel::FCardAction(*Action, *ActionStruct, *Sounds, *Consumer);
			}
		};

		// Empty when the edit opened no transaction or the action plays from no container.
		FMutableCardSounds FindMutableCardSounds(FScopedActionEdit& Edit, const FActionEventViewContext& Context)
		{
			FMutableCardSounds Found;
			const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
			Found.ActionStruct = Action ? Action->GetScriptStruct() : nullptr;
			Found.Action = Found.ActionStruct ? Edit.GetMutableActionBase(*Found.ActionStruct) : nullptr;
			Found.Sounds = Found.Action ? PlayActionCardModel::FindMutableCardSounds(*Found.Action, *Found.ActionStruct, Found.Consumer) : nullptr;
			return Found;
		}

		// As FindMutableCardSounds, after switching an action in the MetaSound kind to a new container (see
		// PlayActionCardModel::FindOrSwitchToCardSounds), as the Source menu's Single and Selector entries and a drop of
		// waves do.
		FMutableCardSounds FindOrSwitchToMutableCardSounds(FScopedActionEdit& Edit, const FActionEventViewContext& Context)
		{
			FMutableCardSounds Found;
			const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
			Found.ActionStruct = Action ? Action->GetScriptStruct() : nullptr;
			Found.Action = Found.ActionStruct ? Edit.GetMutableActionBase(*Found.ActionStruct) : nullptr;
			Found.Sounds = Found.Action ? PlayActionCardModel::FindOrSwitchToCardSounds(*Found.Action, *Found.ActionStruct, Found.Consumer) : nullptr;
			return Found;
		}

		// Whether a binding drives the MetaSound of an action in the MetaSound kind, which then takes no edit, as the row
		// names the parameter in place of the Source drop-down. False in the Sound Container kind.
		bool IsMetaSoundBound(const FActionEventViewContext& Context)
		{
			const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context);
			return MetaSound && !PlayActionCardModel::FindMetaSoundParameter(*MetaSound).IsNone();
		}

		// Whether Asset is a MetaSound the context's action plays (see FSoundContainerConsumer::IsMetaSoundAsset).
		bool IsPlayableMetaSoundAsset(const FActionEventViewContext& Context, const FAssetData& Asset)
		{
			const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
			const UScriptStruct* ActionStruct = Action ? Action->GetScriptStruct() : nullptr;
			const FSoundContainerConsumer* Consumer = ActionStruct ? SoundContainer::FindConsumer(*ActionStruct) : nullptr;
			return Consumer && Consumer->SwitchToMetaSound && Consumer->IsMetaSoundAsset && Consumer->IsMetaSoundAsset(Asset);
		}

		// The MetaSound among Assets that a drop makes the action play, switching it to the MetaSound kind as the Source menu's
		// MetaSound page does: the only asset dragged, a MetaSound the action plays. Null on a read-only row, while a binding
		// supplies what the action plays, and for any other drag.
		const FAssetData* FindDroppedMetaSound(const FActionEventViewContext& Context, TConstArrayView<FAssetData> Assets)
		{
			const bool bIsDroppable = !Context.bIsReadOnly && Assets.Num() == 1 && PlayActionCardModel::FindSourceParameter(Context).IsNone()
				&& IsPlayableMetaSoundAsset(Context, Assets[0]);
			return bIsDroppable ? &Assets[0] : nullptr;
		}

		// The exact waves among Assets that a drop on an action in the MetaSound kind plays, switching it to a new
		// container as the Source menu's Single and Selector entries do, in drop order and without repeats. Empty on a
		// read-only row, while a binding supplies the MetaSound, and in the Sound Container kind, whose drops
		// CardModel::ResolveSoundDrop decides.
		TArray<FAssetData> FindWavesDroppedOnMetaSound(const FActionEventViewContext& Context, TConstArrayView<FAssetData> Assets)
		{
			TArray<FAssetData> Waves;
			const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context);
			if (!MetaSound || Context.bIsReadOnly || !PlayActionCardModel::FindMetaSoundParameter(*MetaSound).IsNone())
			{
				return Waves;
			}

			for (const FAssetData& Asset : Assets)
			{
				if (CardModel::IsWaveAsset(Asset) && !Waves.ContainsByPredicate([&Asset](const FAssetData& Wave) { return Wave.GetSoftObjectPath() == Asset.GetSoftObjectPath(); }))
				{
					Waves.Add(Asset);
				}
			}
			return Waves;
		}

		// Drops the parameters the action holds for a MetaSound its sound no longer offers, for an action that holds them.
		void RemoveStaleParameters(const FMutableCardSounds& Action)
		{
			if (Action.Consumer->RemoveStaleParameters)
			{
				Action.Consumer->RemoveStaleParameters(*Action.Action);
			}
		}

		// The binding path of the knob's value in the context's action; None while it has no card.
		FName GetKnobBindingPath(const FActionEventViewContext& Context, const CardModel::FKnobTarget& Target)
		{
			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			return Action ? CardModel::GetKnobPropertyPath(Action->Consumer.ContainerPath, Target) : NAME_None;
		}

		// Whether the action loops and so leaves out the value at BindingPath, an entry's stop or decay, which then takes no
		// binding (see SoundContainer::IsBindingLeftOutByLoop).
		bool IsLeftOutByLoop(const FActionEventViewContext& Context, FName BindingPath)
		{
			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			return Action && SoundContainer::IsBindingLeftOutByLoop(Action->Sounds, Action->Consumer.ContainerPath, BindingPath);
		}

		// False on a read-only row, while a binding on what holds the value at BindingPath, such as its entry or the whole
		// container, drives it, as the Inspector offers no binding under a bound one, and for a value a loop leaves out. A
		// binding of the value's own can still be changed or removed.
		bool CanBindValue(const FActionEventViewContext& Context, FName BindingPath)
		{
			// In the MetaSound kind, the MetaSound is the one value the card binds, and nothing holds a binding over it.
			if (const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context))
			{
				return !Context.bIsReadOnly && !BindingPath.IsNone() && BindingPath == MetaSound->Consumer->MetaSoundPath;
			}

			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			if (!Action || !Action->Action || Context.bIsReadOnly)
			{
				return false;
			}

			// If the container loops, then an entry's stop and decay take no binding, since a loop never reaches its window's end.
			if (IsLeftOutByLoop(Context, BindingPath))
			{
				return false;
			}

			// If a binding of the value's own drives it, then it can be changed or removed. If a binding drives the whole
			// container, then nothing inside it takes a binding of its own, since the container's binding supplies all of it.
			FName BoundPath;
			if (!PlayActionCardModel::FindBoundParameter(*Action, BindingPath, &BoundPath).IsNone())
			{
				return BoundPath == BindingPath
					|| (BoundPath == Action->Consumer.ContainerPath && SoundContainer::CanBindInContainer(*Action->Action, BoundPath, BindingPath));
			}

			// If a binding of its own supplies the wave of the entry the value belongs to, then the value takes no binding, since
			// it stays at its default while the wave can be any wave.
			int32 EntryIndex = INDEX_NONE;
			FString Rest;
			return !PlayActionCardModel::ParseEntryBindingPath(Action->Consumer.ContainerPath, BindingPath, EntryIndex, Rest)
				|| !Rest.StartsWith(FString(TEXT(".")) + GET_MEMBER_NAME_STRING_CHECKED(FSoundContainerEntry, EntryData), ESearchCase::CaseSensitive)
				|| Action->Action->GetBoundParameterForProperty(SoundContainer::MakeWavePropertyPath(Action->Consumer.ContainerPath, EntryIndex)).IsNone();
		}

		// False on a read-only row, and while a binding drives the Sound.
		bool CanEditSound(const FActionEventViewContext& Context)
		{
			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			return Action && CardModel::CanAcceptWave(*Action, Context.bIsReadOnly);
		}

		// The parameter driving the value at BindingPath of the context's action, or None.
		FName GetBoundParameter(const FActionEventViewContext& Context, FName BindingPath)
		{
			const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
			const Core::FSubsonicEventActionBase* ActionBase = Action ? Action->GetPtr() : nullptr;
			return ActionBase && !BindingPath.IsNone() ? ActionBase->GetBoundParameterForProperty(BindingPath) : NAME_None;
		}

		// Names the parameter ParameterName a binding on the knob reads, and the level it reads it from, as the runtime binds
		// it (see BindingMenu::FindParameterLevel). The binding copies the parameter's default into the knob's value (see
		// FSubsonicEventCollectionDefinition::BindAllParameters), which the knob shows.
		FText MakeBoundParameterText(const FActionEventViewContext& Context, FName ParameterName, const FProperty* TargetProperty)
		{
			const USubsonicEventCollection* Collection = Context.Collection.Get();
			const BindingMenu::EParameterLevel Level = Collection
				? BindingMenu::FindParameterLevel(Collection->GetDefinition(), Context.ActionHandle.Event.EventName, ParameterName, TargetProperty)
				: BindingMenu::EParameterLevel::None;

			switch (Level)
			{
				case BindingMenu::EParameterLevel::Event:
					return FText::Format(LOCTEXT("BoundToEventParameter", "Bound to the Event parameter '{0}', whose default the knob shows."), FText::FromName(ParameterName));

				case BindingMenu::EParameterLevel::Collection:
					return FText::Format(LOCTEXT("BoundToCollectionParameter", "Bound to the Collection parameter '{0}', whose default the knob shows."), FText::FromName(ParameterName));

				default:
					return FText::Format(LOCTEXT("BoundToMissingParameter", "Bound to '{0}', which neither the Event nor the Collection defines."), FText::FromName(ParameterName));
			}
		}

		// What a binding on a sound supplies, which its bind button's tooltip names.
		enum class EBoundSound : uint8
		{
			// A lane's wave.
			Wave,

			// The whole container.
			Sounds,

			// The MetaSound kind's MetaSound.
			MetaSound
		};

		// Names the parameter a binding on a sound reads, and the level it reads it from, as MakeBoundParameterText does for a
		// knob.
		FText MakeBoundSoundText(const FActionEventViewContext& Context, FName ParameterName, const FProperty* TargetProperty, const EBoundSound BoundSound)
		{
			const USubsonicEventCollection* Collection = Context.Collection.Get();
			const BindingMenu::EParameterLevel Level = Collection
				? BindingMenu::FindParameterLevel(Collection->GetDefinition(), Context.ActionHandle.Event.EventName, ParameterName, TargetProperty)
				: BindingMenu::EParameterLevel::None;

			const FText Parameter = FText::FromName(ParameterName);
			switch (Level)
			{
				case BindingMenu::EParameterLevel::Event:
					switch (BoundSound)
					{
						case EBoundSound::Sounds:
							return FText::Format(LOCTEXT("SoundsBoundToEventParameter", "Bound to the Event parameter '{0}', whose default the card shows."), Parameter);
						case EBoundSound::MetaSound:
							return FText::Format(LOCTEXT("MetaSoundBoundToEventParameter", "Bound to the Event parameter '{0}', whose default MetaSound the action plays."), Parameter);
						default:
							return FText::Format(LOCTEXT("WaveBoundToEventParameter", "Bound to the Event parameter '{0}', whose default the lane shows."), Parameter);
					}

				case BindingMenu::EParameterLevel::Collection:
					switch (BoundSound)
					{
						case EBoundSound::Sounds:
							return FText::Format(LOCTEXT("SoundsBoundToCollectionParameter", "Bound to the Collection parameter '{0}', whose default the card shows."), Parameter);
						case EBoundSound::MetaSound:
							return FText::Format(LOCTEXT("MetaSoundBoundToCollectionParameter", "Bound to the Collection parameter '{0}', whose default MetaSound the action plays."), Parameter);
						default:
							return FText::Format(LOCTEXT("WaveBoundToCollectionParameter", "Bound to the Collection parameter '{0}', whose default the lane shows."), Parameter);
					}

				default:
					return FText::Format(LOCTEXT("SoundBoundToMissingParameter", "Bound to '{0}', which neither the Event nor the Collection defines."), Parameter);
			}
		}

		// The property a binding on BindingPath of the context's action sets, whose type the parameters a menu offers must fit.
		const FProperty* FindBindingTargetProperty(const FActionEventViewContext& Context, FName BindingPath)
		{
			const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
			const Core::FSubsonicEventActionBase* ActionBase = Action ? Action->GetPtr() : nullptr;
			return ActionBase && !BindingPath.IsNone()
				? Core::BindingUtils::ResolvePropertyByPath(ActionBase, Action->GetScriptStruct(), BindingPath).Property
				: nullptr;
		}

		// Whether a parameter the action's event can read could drive TargetProperty: one of the Event's own or the
		// Collection's, as the binding menu would offer it (see BindingMenu::HasCompatibleParameter).
		bool HasBindableParameter(const FActionEventViewContext& Context, const FProperty* TargetProperty)
		{
			const USubsonicEventCollection* Collection = Context.Collection.Get();
			return Collection && TargetProperty && BindingMenu::HasCompatibleParameter(Collection->GetDefinition(), Context.ActionHandle.Event.EventName, *TargetProperty);
		}

		// The parameter type that can drive TargetProperty, named as the Variables tab names it: Float, Sound Wave, and so on.
		FText GetParameterTypeText(const FProperty& TargetProperty)
		{
			if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(&TargetProperty); ObjectProperty && ObjectProperty->PropertyClass)
			{
				return ObjectProperty->PropertyClass->GetDisplayNameText();
			}
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(&TargetProperty); StructProperty && StructProperty->Struct)
			{
				return StructProperty->Struct->GetDisplayNameText();
			}
			if (TargetProperty.IsA<FFloatProperty>() || TargetProperty.IsA<FDoubleProperty>())
			{
				return LOCTEXT("FloatParameterType", "Float");
			}
			if (TargetProperty.IsA<FIntProperty>())
			{
				return LOCTEXT("IntegerParameterType", "Integer");
			}
			if (TargetProperty.IsA<FBoolProperty>())
			{
				return LOCTEXT("BooleanParameterType", "Boolean");
			}
			return FText::FromString(TargetProperty.GetCPPType());
		}

		// Why a value with no binding of its own can't be bound: no Event or Collection parameter can drive it.
		FText MakeNoBindableParameterText(const FProperty* TargetProperty)
		{
			return TargetProperty
				? FText::Format(LOCTEXT("NoBindableParameterTooltip", "No Event or Collection parameter can drive this. Add a {0} parameter in the Variables tab to bind it."), GetParameterTypeText(*TargetProperty))
				: LOCTEXT("NoBindableParameterUntypedTooltip", "No Event or Collection parameter can drive this.");
		}

		// Whether the bind button for the value at BindingPath, which TargetProperty holds, takes a press: where the value
		// can take a binding (see CanBindValue), and while it has one of its own or a parameter could drive it.
		bool CanOpenBindingMenu(const FActionEventViewContext& Context, const FName BindingPath, const FProperty* TargetProperty)
		{
			return CanBindValue(Context, BindingPath) && (!GetBoundParameter(Context, BindingPath).IsNone() || HasBindableParameter(Context, TargetProperty));
		}

		// The path of the wave of the entry at EntryIndex, and of the whole container. None for an action with no card.
		FName GetWaveBindingPath(const FActionEventViewContext& Context, int32 EntryIndex)
		{
			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			return Action ? SoundContainer::MakeWavePropertyPath(Action->Consumer.ContainerPath, EntryIndex) : NAME_None;
		}

		FName GetContainerBindingPath(const FActionEventViewContext& Context)
		{
			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			return Action ? Action->Consumer.ContainerPath : NAME_None;
		}

		// The path the bind button that ends the action row's sentence binds: the whole container's, or in the MetaSound kind
		// the MetaSound's. None for an action that plays neither.
		FName GetSourceBindingPath(const FActionEventViewContext& Context)
		{
			if (const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context))
			{
				return Action->Consumer.ContainerPath;
			}

			const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context);
			return MetaSound ? MetaSound->Consumer->MetaSoundPath : NAME_None;
		}

		// Whether a binding drives the whole container of the context's action.
		bool IsContainerBound(const FActionEventViewContext& Context)
		{
			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			return Action && PlayActionCardModel::IsContainerBound(*Action);
		}

		// The parameter a binding supplies the wave of the entry at EntryIndex from, on the wave or anything that holds it, or
		// None.
		FName FindWaveParameter(const FActionEventViewContext& Context, int32 EntryIndex)
		{
			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			return Action ? PlayActionCardModel::FindBoundParameter(*Action, SoundContainer::MakeWavePropertyPath(Action->Consumer.ContainerPath, EntryIndex)) : NAME_None;
		}

		// A hash of the bindings that decide what the card builds: on the container and on its entries and their waves, but
		// not on the playback values inside them, whose knobs follow their bindings as they draw.
		uint32 HashStructuralBindings(const PlayActionCardModel::FCardAction& Action)
		{
			static const FString ContainerDataSegment = FString(TEXT(".")) + GET_MEMBER_NAME_STRING_CHECKED(FSoundContainer, ContainerData);
			static const FString EntryDataSegment = FString(TEXT("].")) + GET_MEMBER_NAME_STRING_CHECKED(FSoundContainerEntry, EntryData);
			uint32 Hash = 0;
			if (!Action.Action)
			{
				return Hash;
			}

			const FString ContainerPath = Action.Consumer.ContainerPath.ToString();
			for (const TPair<FName, Core::FSubsonicEventActionBoundProperties>& Binding : Action.Action->GetBindings())
			{
				for (const FName& Path : Binding.Value.Properties)
				{
					const FString PathString = Path.ToString();
					const bool bIsInContainer = PathString.Equals(ContainerPath, ESearchCase::IgnoreCase) || PathString.StartsWith(ContainerPath + TEXT("."), ESearchCase::IgnoreCase);
					const bool bIsOnPlaybackValues = PathString.Contains(ContainerDataSegment, ESearchCase::IgnoreCase) || PathString.Contains(EntryDataSegment, ESearchCase::IgnoreCase);
					if (bIsInContainer && !bIsOnPlaybackValues)
					{
						// XOR, so the order the bindings are kept in does not matter.
						Hash ^= HashCombineFast(GetTypeHash(Path), GetTypeHash(Binding.Key));
					}
				}
			}
			return Hash;
		}

		// "Wave 2" for a binding on the wave of the entry at index 2, "Wave 2 Volume" for one on a value inside it, "Shared
		// Volume" for one on a shared value, and the path itself for anything else.
		FText MakeEntryBindingLabel(FName ContainerPath, FName Path)
		{
			const FString Prefix = FString::Printf(TEXT("%s.%s["), *ContainerPath.ToString(), *GET_MEMBER_NAME_CHECKED(FSoundContainer, SoundData).ToString());
			const FString SharedPrefix = FString::Printf(TEXT("%s.%s."), *ContainerPath.ToString(), *GET_MEMBER_NAME_CHECKED(FSoundContainer, ContainerData).ToString());
			const FString PathString = Path.ToString();
			if (PathString.StartsWith(SharedPrefix, ESearchCase::CaseSensitive))
			{
				return FText::Format(LOCTEXT("SharedValueBindingLabel", "Shared {0}"), FText::FromString(FName::NameToDisplayString(PathString.Mid(SharedPrefix.Len()), false)));
			}

			const int32 CloseIndex = PathString.StartsWith(Prefix, ESearchCase::CaseSensitive)
				? PathString.Find(TEXT("]"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Prefix.Len())
				: INDEX_NONE;
			if (CloseIndex == INDEX_NONE)
			{
				return FText::FromName(Path);
			}

			const FText Index = FText::FromString(PathString.Mid(Prefix.Len(), CloseIndex - Prefix.Len()));
			FString Field = PathString.Mid(CloseIndex + 1);
			int32 LastDot = INDEX_NONE;
			if (Field.FindLastChar(TEXT('.'), LastDot))
			{
				Field = Field.Mid(LastDot + 1);
			}

			if (Field.IsEmpty() || Field == GET_MEMBER_NAME_CHECKED(FSoundContainerEntry, SoundWave).ToString())
			{
				return FText::Format(LOCTEXT("EntryBindingLabel", "Wave {0}"), Index);
			}
			return FText::Format(LOCTEXT("EntryValueBindingLabel", "Wave {0} {1}"), Index, FText::FromString(FName::NameToDisplayString(Field, false)));
		}

		// Asks whether binding BindingPath of the card's action may remove the bindings it replaces (see
		// Editor::ConfirmSoundBindingReplacements). The dialog ticks the editor, so the action is read before it opens.
		bool ConfirmBindingReplacements(const FActionEventViewContext& Context, FName BindingPath)
		{
			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			if (!Action || !Action->Action || !Action->ActionStruct)
			{
				return true;
			}
			return ConfirmSoundBindingReplacements(*Action->Action, *Action->ActionStruct, BindingPath);
		}

		// Binds the value at BindingPath to ParameterName in one Structural edit, as SetWaveBinding, SetContainerBinding and
		// SetMetaSoundBinding do, as the Inspector binds it (see EventCollectionEdits::BindPickedProperty). In the same edit, a
		// binding on the whole container removes the bindings inside it, one on a wave holds its entry's values at their
		// defaults, with no bindings (see SoundContainer::ResetValuesOfBoundWaves), and one on a sound drops the parameters
		// its default does not offer.
		void SetPathBinding(const FActionEventViewContext& Context, FName BindingPath, FName ParameterName, const FText& Description)
		{
			if (BindingPath.IsNone() || ParameterName.IsNone() || !CanBindValue(Context, BindingPath) || GetBoundParameter(Context, BindingPath) == ParameterName)
			{
				return;
			}

			// Asked before the edit opens, as a confirmation dialog runs a nested loop that ticks the editor.
			if (Context.OnConfirmBindingEdit.IsBound() && !Context.OnConfirmBindingEdit.Execute())
			{
				return;
			}

			const USubsonicEventCollection* Collection = Context.Collection.Get();
			if (!Collection)
			{
				return;
			}

			// Structural, as the binding's default can change the waves the card is built over.
			FScopedActionEdit Edit(Context, Description, EActionEventViewMutation::Structural);
			const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
			const UScriptStruct* ActionStruct = Action ? Action->GetScriptStruct() : nullptr;
			if (Core::FSubsonicEventActionBase* MutableAction = ActionStruct ? Edit.GetMutableActionBase(*ActionStruct) : nullptr)
			{
				EventCollectionEdits::BindPickedProperty(Collection->GetDefinition(), Context.ActionHandle.Event.EventName, *MutableAction, *ActionStruct, ParameterName, BindingPath);
			}
		}

		// Removes the binding on BindingPath in one Structural edit, as RemoveWaveBinding, RemoveContainerBinding and
		// RemoveMetaSoundBinding do.
		void RemovePathBinding(const FActionEventViewContext& Context, FName BindingPath, const FText& Description)
		{
			if (Context.bIsReadOnly || BindingPath.IsNone() || GetBoundParameter(Context, BindingPath).IsNone())
			{
				return;
			}

			if (Context.OnConfirmBindingEdit.IsBound() && !Context.OnConfirmBindingEdit.Execute())
			{
				return;
			}

			// Structural, as a lane the binding drew, such as an empty one that named it, goes with it.
			FScopedActionEdit Edit(Context, Description, EActionEventViewMutation::Structural);
			const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
			const UScriptStruct* ActionStruct = Action ? Action->GetScriptStruct() : nullptr;
			if (Core::FSubsonicEventActionBase* MutableAction = ActionStruct ? Edit.GetMutableActionBase(*ActionStruct) : nullptr)
			{
				EventCollectionEdits::UnbindActionProperty(*MutableAction, BindingPath);
			}
		}

		// Binds the value at BindingPath to ParameterName in one Value edit, as a knob's value binds, once the context's
		// OnConfirmBindingEdit agrees. The value takes the parameter's, as an Inspector binding does (see
		// BindingMenu::SeedBoundValues). A read-only row, or a parameter the value is bound to already, writes nothing.
		void BindValue(const FActionEventViewContext& Context, FName BindingPath, FName ParameterName, const FText& Description)
		{
			if (BindingPath.IsNone() || ParameterName.IsNone() || !CanBindValue(Context, BindingPath) || GetBoundParameter(Context, BindingPath) == ParameterName)
			{
				return;
			}

			// Asked before the edit opens, as a confirmation dialog runs a nested loop that ticks the editor.
			if (Context.OnConfirmBindingEdit.IsBound() && !Context.OnConfirmBindingEdit.Execute())
			{
				return;
			}

			const USubsonicEventCollection* Collection = Context.Collection.Get();
			if (!Collection)
			{
				return;
			}

			FScopedActionEdit Edit(Context, Description, EActionEventViewMutation::Value);
			if (const FMutableCardSounds MutableAction = FindMutableCardSounds(Edit, Context))
			{
				EventCollectionEdits::BindActionProperty(Collection->GetDefinition(), Context.ActionHandle.Event.EventName, *MutableAction.Action, *MutableAction.ActionStruct, ParameterName, BindingPath);
			}
		}

		// Removes the binding on BindingPath in one Value edit, as a knob's value unbinds, once the context's
		// OnConfirmBindingEdit agrees. A value no binding of its own drives, or a read-only row, writes nothing.
		void UnbindValue(const FActionEventViewContext& Context, FName BindingPath, const FText& Description)
		{
			if (Context.bIsReadOnly || BindingPath.IsNone() || GetBoundParameter(Context, BindingPath).IsNone())
			{
				return;
			}

			// Asked before the edit opens, as a confirmation dialog runs a nested loop that ticks the editor.
			if (Context.OnConfirmBindingEdit.IsBound() && !Context.OnConfirmBindingEdit.Execute())
			{
				return;
			}

			FScopedActionEdit Edit(Context, Description, EActionEventViewMutation::Value);
			if (const FMutableCardSounds MutableAction = FindMutableCardSounds(Edit, Context))
			{
				EventCollectionEdits::UnbindActionProperty(*MutableAction.Action, BindingPath);
			}
		}

		// The parameter menu for the value at BindingPath, as MakeKnobBindingMenu builds a knob's.
		TSharedRef<SWidget> MakePathBindingMenu(const FActionEventViewContext& Context, FName BindingPath, TFunction<void(FName)> OnBind, TFunction<void()> OnUnbind)
		{
			const USubsonicEventCollection* Collection = Context.Collection.Get();
			BindingMenu::FMenuArgs Args;
			Args.Collection = Collection ? &Collection->GetDefinition() : nullptr;
			Args.EventName = Context.ActionHandle.Event.EventName;
			Args.TargetProperty = FindBindingTargetProperty(Context, BindingPath);
			Args.GetCurrentBinding = [Context, BindingPath]()
			{
				return GetBoundParameter(Context, BindingPath);
			};
			Args.OnBind = MoveTemp(OnBind);
			Args.OnUnbind = MoveTemp(OnUnbind);
			return BindingMenu::MakeMenu(Args);
		}

		// The chain button over a knob's top right, drawn as a lane box's, for the value at BindingPath, which TargetProperty
		// holds: shown while IsHoverSpaceHovered says the knob's column is hovered, while its menu is open, and always while the
		// value has a binding of its own, when it turns blue and its chain links. Not shown where CanBindValue refuses, as an
		// inherited row shows only a binding and a knob a binding on its entry or container drives offers none, and disabled,
		// saying why, while no parameter could drive the value.
		TSharedRef<SWidget> MakeKnobBindButton(const FActionEventViewContext& Context, FName BindingPath, const FProperty* TargetProperty, TFunction<TSharedRef<SWidget>()> MakeMenu, TFunction<bool()> IsHoverSpaceHovered)
		{
			const TSharedRef<SComboButton> Button = SNew(SComboButton)
				.ComboButtonStyle(&FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("SimpleComboButton"))
				// No padding or hover background of the button's own, which drew a ring around the fill below.
				.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
				.HasDownArrow(false)
				.ContentPadding(FMargin(0.0f))
				.IsEnabled_Lambda([Context, BindingPath, TargetProperty]()
				{
					return CanOpenBindingMenu(Context, BindingPath, TargetProperty);
				})
				.ToolTipText_Lambda([Context, BindingPath, TargetProperty]()
				{
					const FName BoundParameter = GetBoundParameter(Context, BindingPath);
					if (!BoundParameter.IsNone())
					{
						return FText::Format(LOCTEXT("ChangeKnobBindingTooltip", "{0} Click to change or remove the binding."), MakeBoundParameterText(Context, BoundParameter, TargetProperty));
					}

					// If no parameter could drive the value, then the button says so, since that is why it takes no press.
					return HasBindableParameter(Context, TargetProperty)
						? LOCTEXT("BindKnobTooltip", "Bind this value to a parameter.")
						: MakeNoBindableParameterText(TargetProperty);
				})
				.OnGetMenuContent_Lambda([MakeMenu]()
				{
					return MakeMenu();
				})
				.ButtonContent()
				[
					SNew(SBorder)
					.BorderImage(&GetLaneStyle().BindButtonBrush)
					.BorderBackgroundColor_Lambda([Context, BindingPath]()
					{
						const UE::SoundContainer::Editor::FWaveformLaneStyle& LaneStyle = GetLaneStyle();
						return FSlateColor(GetBoundParameter(Context, BindingPath).IsNone() ? LaneStyle.BindButtonColor : LaneStyle.BoundColor);
					})
					.Padding(0.5f * (BindButtonSize - BindIconSize))
					[
						SNew(SImage)
						.Image_Lambda([Context, BindingPath]()
						{
							return UE::SoundContainer::Editor::GetBindButtonIcon(!GetBoundParameter(Context, BindingPath).IsNone());
						})
						.DesiredSizeOverride(FVector2D(BindIconSize, BindIconSize))
						.ColorAndOpacity_Lambda([Context, BindingPath]()
						{
							const UE::SoundContainer::Editor::FWaveformLaneStyle& LaneStyle = GetLaneStyle();
							return FSlateColor(GetBoundParameter(Context, BindingPath).IsNone() ? LaneStyle.BindIconColor : LaneStyle.BoundIconColor);
						})
					]
				];

			Button->SetVisibility(TAttribute<EVisibility>::CreateLambda([Context, BindingPath, IsHoverSpaceHovered, WeakButton = Button.ToWeakPtr()]()
			{
				// If the action loops, then an entry's stop and decay show no button at all, since the loop leaves the value out
				// and turning it on removed the value's binding (see SSubsonicPlayActionCard::SetPlaybackMode).
				if (IsLeftOutByLoop(Context, BindingPath))
				{
					return EVisibility::Collapsed;
				}

				if (!GetBoundParameter(Context, BindingPath).IsNone())
				{
					return EVisibility::Visible;
				}

				const TSharedPtr<SComboButton> PinnedButton = WeakButton.Pin();
				const bool bIsInUse = IsHoverSpaceHovered() || (PinnedButton.IsValid() && PinnedButton->IsOpen());
				return bIsInUse && CanBindValue(Context, BindingPath) ? EVisibility::Visible : EVisibility::Collapsed;
			}));

			return Button;
		}

		// A chain bind button for the value at the path GetPath returns, sized to sit beside a lane's Play button, browse-to
		// button and Loop toggle, with the face BindingMenu::MakeButtonFace draws: the linked chain on BoundColor while the
		// path has a binding of its own, else the broken chain on a clear background. As a knob's, it shows while
		// IsHoverSpaceHovered says its lane or row is hovered or its menu is open, and always while the path has a binding of
		// its own. Hidden, and disabled, where CanBindValue refuses, as under a binding on the whole container. It never takes
		// the keyboard focus, so the space bar still auditions after a click.
		TSharedRef<SWidget> MakeBindButton(const FActionEventViewContext& Context, TFunction<FName()> GetPath, TFunction<TSharedRef<SWidget>()> MakeMenu, TFunction<FText()> GetToolTip, TFunction<bool()> IsHoverSpaceHovered)
		{
			const TSharedRef<SComboButton> Button = SNew(SComboButton)
				.ComboButtonStyle(&FAppStyle::Get().GetWidgetStyle<FComboButtonStyle>("SimpleComboButton"))
				// No padding or hover background of the button's own, which drew a ring around the fill below.
				.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
				.HasDownArrow(false)
				.ContentPadding(FMargin(0.0f))
				.IsFocusable(false)
				.IsEnabled_Lambda([Context, GetPath]()
				{
					const FName Path = GetPath();
					return CanOpenBindingMenu(Context, Path, FindBindingTargetProperty(Context, Path));
				})
				.ToolTipText_Lambda([Context, GetPath, GetToolTip]()
				{
					// If no parameter could drive the value, then the button says so, since that is why it takes no press.
					const FName Path = GetPath();
					const FProperty* TargetProperty = FindBindingTargetProperty(Context, Path);
					if (CanBindValue(Context, Path) && !CanOpenBindingMenu(Context, Path, TargetProperty))
					{
						return MakeNoBindableParameterText(TargetProperty);
					}
					return GetToolTip();
				})
				.OnGetMenuContent_Lambda([MakeMenu]()
				{
					return MakeMenu();
				})
				// Selects the action's row as the menu opens, as a press inside the card does, so the Inspector shows the action it
				// edits.
				.OnMenuOpenChanged_Lambda([Context](const bool bIsOpen)
				{
					if (bIsOpen)
					{
						Context.OnRequestSelectRow.ExecuteIfBound();
					}
				})
				.ButtonContent()
				[
					BindingMenu::MakeButtonFace(TAttribute<bool>::CreateLambda([Context, GetPath]()
					{
						return !GetBoundParameter(Context, GetPath()).IsNone();
					}))
				];

			// Hidden rather than collapsed, so what sits beside it holds its place as it shows and hides.
			Button->SetVisibility(TAttribute<EVisibility>::CreateLambda([Context, GetPath, IsHoverSpaceHovered, WeakButton = Button.ToWeakPtr()]()
			{
				const FName Path = GetPath();
				if (!GetBoundParameter(Context, Path).IsNone())
				{
					return EVisibility::Visible;
				}

				const TSharedPtr<SComboButton> PinnedButton = WeakButton.Pin();
				const bool bIsInUse = (IsHoverSpaceHovered && IsHoverSpaceHovered()) || (PinnedButton.IsValid() && PinnedButton->IsOpen());
				return bIsInUse && CanBindValue(Context, Path) ? EVisibility::Visible : EVisibility::Hidden;
			}));
			return Button;
		}

		// The bind button of the wave of the entry at EntryIndex, before a lane's Play button, browse-to button and Sound
		// mode's Loop toggle. It shows while IsLaneHovered says anywhere on the lane is hovered, and always while the wave has
		// a binding of its own.
		TSharedRef<SWidget> MakeWaveBindButton(const FActionEventViewContext& Context, int32 EntryIndex, TFunction<bool()> IsLaneHovered)
		{
			return MakeBindButton(Context,
				[Context, EntryIndex]()
				{
					return GetWaveBindingPath(Context, EntryIndex);
				},
				[Context, EntryIndex]()
				{
					return MakePathBindingMenu(Context, GetWaveBindingPath(Context, EntryIndex),
						[Context, EntryIndex](FName ParameterName)
						{
							// Asked once the menu has closed, before the binding removes any binding on the entry's values.
							if (ConfirmBindingReplacements(Context, GetWaveBindingPath(Context, EntryIndex)))
							{
								SSubsonicPlayActionCard::SetWaveBinding(Context, EntryIndex, ParameterName);
							}
						},
						[Context, EntryIndex]()
						{
							SSubsonicPlayActionCard::RemoveWaveBinding(Context, EntryIndex);
						});
				},
				[Context, EntryIndex]()
				{
					const FName Path = GetWaveBindingPath(Context, EntryIndex);
					const FName BoundParameter = GetBoundParameter(Context, Path);
					if (!BoundParameter.IsNone())
					{
						return FText::Format(LOCTEXT("ChangeWaveBindingTooltip", "{0} Click to change or remove the binding."), MakeBoundSoundText(Context, BoundParameter, FindBindingTargetProperty(Context, Path), EBoundSound::Wave));
					}

					return IsContainerBound(Context)
						? LOCTEXT("WaveBoundWithSoundsTooltip", "The sounds are bound to a parameter, which supplies this wave.")
						: LOCTEXT("BindWaveTooltip", "Bind the wave to a parameter.");
				},
				MoveTemp(IsLaneHovered));
		}

		// An entry with no wave, hinted as never picked, unless a binding supplies its wave, which its row's "(Bound to ...)"
		// names (see MakeBoundToSuffix).
		TSharedRef<SWidget> MakeEmptyEntryLabel(const FActionEventViewContext& Context, int32 EntryIndex)
		{
			return SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Visibility_Lambda([Context, EntryIndex]()
				{
					return FindWaveParameter(Context, EntryIndex).IsNone() ? EVisibility::Visible : EVisibility::Collapsed;
				})
				.Text(LOCTEXT("EmptyWaveHint", "empty, so never picked"));
		}

		// "(Bound to <Parameter>)", ending a lane's header while a binding supplies the wave of the entry at EntryIndex, on
		// the wave or anything that holds it; collapsed otherwise.
		TSharedRef<SWidget> MakeBoundToSuffix(const FActionEventViewContext& Context, int32 EntryIndex)
		{
			return SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
				.ColorAndOpacity(FSlateColor(GetBoundWaveColor()))
				.Visibility_Lambda([Context, EntryIndex]()
				{
					return FindWaveParameter(Context, EntryIndex).IsNone() ? EVisibility::Collapsed : EVisibility::Visible;
				})
				.Text_Lambda([Context, EntryIndex]()
				{
					return FText::Format(LOCTEXT("BoundToSuffix", "(Bound to '{0}')"), FText::FromName(FindWaveParameter(Context, EntryIndex)));
				});
		}

		// Why a drag of sounds over the card or its row, or over the selector row of the entry at EntryIndex (INDEX_NONE for
		// the card), can't set them: a binding supplies them. Empty for a drag that carries no sound, or one no binding refuses.
		FText FindBoundDropRefusal(const FActionEventViewContext& Context, const FDragDropEvent& DragDropEvent, int32 EntryIndex)
		{
			const bool bCarriesSound = Algo::AnyOf(GetDraggedAssets(DragDropEvent), [&Context](const FAssetData& Asset)
			{
				return CardModel::IsWaveAsset(Asset) || IsPlayableMetaSoundAsset(Context, Asset);
			});
			if (!bCarriesSound || Context.bIsReadOnly)
			{
				return FText::GetEmpty();
			}

			// If the action is in the MetaSound kind and a binding drives its MetaSound, then no drop sets a MetaSound or waves
			// in its place (see FindDroppedMetaSound and FindWavesDroppedOnMetaSound), since the play takes the binding's.
			const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
			if (!Action)
			{
				const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context);
				const FName MetaSoundParameter = MetaSound ? PlayActionCardModel::FindMetaSoundParameter(*MetaSound) : NAME_None;
				return MetaSoundParameter.IsNone()
					? FText::GetEmpty()
					: FText::Format(LOCTEXT("MetaSoundBoundDropRefusal", "The MetaSound is bound to '{0}', so it can't be set directly."), FText::FromName(MetaSoundParameter));
			}

			const FName ContainerParameter = GetBoundParameter(Context, Action->Consumer.ContainerPath);
			if (!ContainerParameter.IsNone())
			{
				return FText::Format(LOCTEXT("SoundsBoundDropRefusal", "The sounds are bound to '{0}', so they can't be set directly."), FText::FromName(ContainerParameter));
			}

			// A row sets its own wave; the card sets Single mode's one wave, and adds to a selector.
			const int32 WaveIndex = EntryIndex != INDEX_NONE ? EntryIndex : (Action->Sounds.IsMode<FSoundContainerMode_Selector>() ? INDEX_NONE : 0);
			const FName WaveParameter = WaveIndex == INDEX_NONE ? NAME_None : FindWaveParameter(Context, WaveIndex);
			return WaveParameter.IsNone()
				? FText::GetEmpty()
				: FText::Format(LOCTEXT("WaveBoundDropRefusal", "The wave is bound to '{0}', so it can't be set directly."), FText::FromName(WaveParameter));
		}

		TSharedRef<SWidget> MakeHint(const FText& Hint)
		{
			return SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 8))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Text(Hint);
		}

		// The binding menu for the knob's value, which writes through SSubsonicPlayActionCard::SetKnobBinding and
		// RemoveKnobBinding. The menu can outlive a rebuild of the card, so it holds the context, never the card.
		TSharedRef<SWidget> MakeKnobBindingMenu(const FActionEventViewContext& Context, const CardModel::FKnobTarget& Target)
		{
			const USubsonicEventCollection* Collection = Context.Collection.Get();
			const FName BindingPath = GetKnobBindingPath(Context, Target);

			BindingMenu::FMenuArgs Args;
			Args.Collection = Collection ? &Collection->GetDefinition() : nullptr;
			Args.EventName = Context.ActionHandle.Event.EventName;
			Args.TargetProperty = CardModel::GetKnobProperty(Target);
			Args.GetCurrentBinding = [Context, BindingPath]()
			{
				return GetBoundParameter(Context, BindingPath);
			};
			Args.OnBind = [Context, Target](FName ParameterName)
			{
				SSubsonicPlayActionCard::SetKnobBinding(Context, Target, ParameterName);
			};
			Args.OnUnbind = [Context, Target]()
			{
				SSubsonicPlayActionCard::RemoveKnobBinding(Context, Target);
			};
			return BindingMenu::MakeMenu(Args);
		}

		// An edit of the context's action through FScopedActionEdit, whose steps go out as Interactive mutations, so the
		// audition follows a drag.
		class FActionSoundContainerEdit final : public UE::SoundContainer::Editor::ISoundContainerEdit
		{
		public:
			FActionSoundContainerEdit(const FActionEventViewContext& InContext, const FText& Description)
				: Context(InContext)
				, Edit(InContext, Description, EActionEventViewMutation::Value)
			{
			}

			virtual bool Write(TFunctionRef<void(FSoundContainer& Sounds, const CardModel::FContainerView& View)> WriteSounds, const UE::SoundContainer::Editor::ESoundContainerEditStep Step) override
			{
				const FMutableCardSounds MutableAction = FindMutableCardSounds(Edit, Context);
				if (!MutableAction)
				{
					return false;
				}

				WriteSounds(*MutableAction.Sounds, MutableAction.AsCardAction());

				// A drag's step reaches the audition at once; the edit's end commits the drag.
				if (Step == UE::SoundContainer::Editor::ESoundContainerEditStep::Interactive)
				{
					Context.OnMutated.ExecuteIfBound(Context.ActionHandle, EActionEventViewMutation::Interactive);
				}
				return true;
			}

		private:
			FActionEventViewContext Context;
			FScopedActionEdit Edit;
		};

		// What the card's knobs and lanes edit: the context's action, whose bindings each knob, lane box and lane offers.
		class FActionSoundContainerSource final : public UE::SoundContainer::Editor::FSoundContainerEditSource
		{
		public:
			explicit FActionSoundContainerSource(const FActionEventViewContext& InContext)
				: Context(InContext)
			{
			}

			virtual TOptional<CardModel::FContainerView> FindContainerView() const override
			{
				const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
				return Action ? TOptional<CardModel::FContainerView>(*Action) : TOptional<CardModel::FContainerView>();
			}

			virtual bool IsReadOnly() const override
			{
				return Context.bIsReadOnly;
			}

			virtual TUniquePtr<UE::SoundContainer::Editor::ISoundContainerEdit> BeginEdit(const FText& Description) const override
			{
				return MakeUnique<FActionSoundContainerEdit>(Context, Description);
			}

			// A loop also removes the bindings on the values it leaves out, in the same edit.
			virtual void SetPlaybackMode(const ESoundContainerPlaybackMode Mode) const override
			{
				SSubsonicPlayActionCard::SetPlaybackMode(Context, Mode);
			}

			virtual FText GetReadOnlyToolTip() const override
			{
				return LOCTEXT("KnobReadOnlyTooltip", "Inherited: edit this on the ancestor that authors this action.");
			}

			virtual FText DescribeKnobBinding(const CardModel::FKnobTarget& Target) const override
			{
				const FName BindingPath = GetKnobBindingPath(Context, Target);
				const FName BoundParameter = GetBoundParameter(Context, BindingPath);
				if (!BoundParameter.IsNone())
				{
					return MakeBoundParameterText(Context, BoundParameter, CardModel::GetKnobProperty(Target));
				}

				// A binding on what holds the value, such as its entry or the container, drives it too.
				const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
				FName HolderPath;
				const FName HolderParameter = Action ? PlayActionCardModel::FindBoundParameter(*Action, BindingPath, &HolderPath) : NAME_None;
				return HolderParameter.IsNone()
					? FText::GetEmpty()
					: FText::Format(LOCTEXT("KnobHolderBoundTooltip", "Driven by the binding of {0} to {1}; change it in the Inspector."), FText::FromName(HolderPath), FText::FromName(HolderParameter));
			}

			virtual FName FindKnobBinding(const CardModel::FKnobTarget& Target) const override
			{
				return GetBoundParameter(Context, GetKnobBindingPath(Context, Target));
			}

			virtual bool CanBindKnob(const CardModel::FKnobTarget& Target) const override
			{
				return CanBindValue(Context, GetKnobBindingPath(Context, Target));
			}

			// If no parameter could drive the value, then its lane box's button says so, as the knob's does.
			virtual FText FindKnobBindBlockedReason(const CardModel::FKnobTarget& Target) const override
			{
				const FProperty* TargetProperty = CardModel::GetKnobProperty(Target);
				return CanOpenBindingMenu(Context, GetKnobBindingPath(Context, Target), TargetProperty) ? FText::GetEmpty() : MakeNoBindableParameterText(TargetProperty);
			}

			virtual TSharedPtr<SWidget> MakeKnobBindButton(const CardModel::FKnobTarget& Target, TFunction<bool()> IsHoverSpaceHovered) const override
			{
				return PlayActionCardPrivate::MakeKnobBindButton(Context, GetKnobBindingPath(Context, Target), CardModel::GetKnobProperty(Target),
					[MenuContext = Context, Target]()
					{
						return PlayActionCardPrivate::MakeKnobBindingMenu(MenuContext, Target);
					},
					MoveTemp(IsHoverSpaceHovered));
			}

			virtual TSharedPtr<SWidget> MakeKnobBindingMenu(const CardModel::FKnobTarget& Target) const override
			{
				return PlayActionCardPrivate::MakeKnobBindingMenu(Context, Target);
			}

			virtual TSharedPtr<SWidget> MakeWaveBindButton(int32 EntryIndex, TFunction<bool()> IsLaneHovered) const override
			{
				return PlayActionCardPrivate::MakeWaveBindButton(Context, EntryIndex, MoveTemp(IsLaneHovered));
			}

		private:
			FActionEventViewContext Context;
		};
	} // namespace PlayActionCardPrivate

	bool ConfirmSoundBindingReplacements(const Core::FSubsonicEventActionBase& ActionBase, const UScriptStruct& ActionStruct, FName BindingPath)
	{
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(ActionBase, ActionStruct);
		if (!Action || !Action->Action)
		{
			return true;
		}

		const TArray<FName> ReplacedPaths = PlayActionCardModel::FindSoundBindingReplacements(*Action, BindingPath);
		if (ReplacedPaths.IsEmpty())
		{
			return true;
		}

		const FName ContainerPath = Action->Consumer.ContainerPath;
		const bool bIsContainer = BindingPath == ContainerPath;
		TArray<FText> Lines;
		for (const FName& Path : ReplacedPaths)
		{
			Lines.Add(FText::Format(LOCTEXT("EntryBindingLine", "{0}, bound to '{1}'"), PlayActionCardPrivate::MakeEntryBindingLabel(ContainerPath, Path), FText::FromName(Action->Action->GetBoundParameterForProperty(Path))));
		}

		const FText List = FText::Join(FText::FromString(TEXT("\n")), Lines);
		const TSharedRef<SMessageDialog> Dialog = SNew(SMessageDialog)
			.Title(bIsContainer ? LOCTEXT("ConfirmContainerBindingTitle", "Bind the Sounds") : LOCTEXT("ConfirmWaveBindingTitle", "Bind the Wave"))
			.Message(bIsContainer
				? FText::Format(LOCTEXT("ConfirmContainerBinding", "Binding the sounds removes the bindings inside them, since the parameter then supplies everything in them:\n\n{0}"), List)
				: FText::Format(LOCTEXT("ConfirmWaveBinding", "Binding the wave removes the bindings on its values, which stay at their defaults while a parameter supplies the wave:\n\n{0}"), List))
			.Buttons({
				SCustomDialog::FButton(LOCTEXT("ConfirmContainerBindingBind", "Bind")).SetPrimary(true),
				SCustomDialog::FButton(LOCTEXT("ConfirmContainerBindingCancel", "Cancel"))
			});

		// Bind is the first button. Closing the dialog, or an unattended run, which answers INDEX_NONE, cancels.
		return Dialog->ShowModal() == 0;
	}

	void SSubsonicPlayActionCard::Construct(const FArguments& InArgs)
	{
		Context = InArgs._Context;
		Source = MakeShared<PlayActionCardPrivate::FActionSoundContainerSource>(Context);

		// A reimport or edit of a wave a lane draws refreshes the view (see OnLaneDataInvalidated).
		if (UE::SoundContainer::Editor::FSoundWaveLaneDataCache* Cache = UE::SoundContainer::Editor::FSoundWaveLaneDataCache::Get())
		{
			Cache->OnInvalidated().AddSP(this, &SSubsonicPlayActionCard::OnLaneDataInvalidated);
		}

		BuildContent();
	}

	void SSubsonicPlayActionCard::BuildContent()
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;
		using namespace PlayActionCardPrivate;

		// What an earlier build left.
		SelectorRowAreas.Reset();
		ExpandedWaveIndex = INDEX_NONE;
		BuiltWavePaths.Reset();
		BuiltModeType = nullptr;
		BuiltBindingsHash = 0;

		// The view shows no body for any other action, so the card would never show.
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (!Action)
		{
			ChildSlot
			[
				SNullWidget::NullWidget
			];
			return;
		}

		// What Tick compares the action against, to rebuild once a binding gives the entries other sounds.
		BuiltModeType = Action->Sounds.Mode.GetScriptStruct();
		for (const FSoundContainerEntry& Entry : Action->Sounds.SoundData)
		{
			BuiltWavePaths.Add(Entry.SoundWave.ToSoftObjectPath());
		}
		BuiltBindingsHash = HashStructuralBindings(*Action);

		TSharedRef<SVerticalBox> SoundBox = SNew(SVerticalBox);
		const bool bIsSelector = Action->Sounds.IsMode<FSoundContainerMode_Selector>();
		const USoundWave* Sound = bIsSelector ? nullptr : CardModel::LoadSound(*Action);
		if (bIsSelector)
		{
			SoundBox->AddSlot()
			.FillHeight(1.0f)
			[
				BuildSelector(*Action)
			];
		}
		else if (Sound)
		{
			SoundBox->AddSlot()
			.FillHeight(1.0f)
			[
				BuildLane(*Sound)
			];
		}
		else
		{
			SoundBox->AddSlot()
			.AutoHeight()
			[
				BuildEmptySlot(false)
			];
			// If a binding supplies the Sound and its default leaves it empty, then an empty lane names the parameter, as a bound
			// lane shows the binding's default wave.
			if (PlayActionCardModel::IsSoundBound(*Action))
			{
				SoundBox->AddSlot()
				.AutoHeight()
				[
					BuildBoundEmptyLane(0)
				];
			}
			else
			{
				SoundBox->AddSlot()
				.AutoHeight()
				[
					SNew(SBox)
					.Visibility_Lambda([this]()
					{
						return CanEditSound(Context) ? EVisibility::Collapsed : EVisibility::Visible;
					})
					[
						MakeHint(LOCTEXT("NoSoundHint", "No sound"))
					]
				];
			}
		}

		ChildSlot
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SoundBox
			]
			// Centred beside the sounds, which a selector's rows can make much taller than the bank.
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(12.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SVerticalBox)
				// A selector's Loop toggle, at the shared knobs' top right, as every wave shares the playback mode. Collapsed in
				// Single mode, whose lane holds it.
				+ SVerticalBox::Slot()
				.AutoHeight()
				.HAlign(HAlign_Right)
				.Padding(0.0f, 0.0f, 0.0f, 4.0f)
				[
					MakeLoopToggle(Source.ToSharedRef(), ELoopTogglePlace::SharedKnobs)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(UE::SoundContainer::Editor::SSoundContainerKnobBank, Source.ToSharedRef())
					.Bank(bIsSelector ? UE::SoundContainer::Editor::ESoundContainerKnobBank::Shared : UE::SoundContainer::Editor::ESoundContainerKnobBank::Single)
				]
			]
		];
	}

	void SSubsonicPlayActionCard::AddWaves(const FActionEventViewContext& Context, TConstArrayView<USoundWave*> Waves)
	{
		TArray<USoundWave*> NewWaves;
		if (const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context))
		{
			// A selector made from a bound Sound would keep the binding on its first entry, where the card no longer shows it.
			if (PlayActionCardModel::IsContainerBound(*Action) || (!Action->Sounds.IsMode<FSoundContainerMode_Selector>() && PlayActionCardModel::IsSoundBound(*Action)))
			{
				return;
			}

			NewWaves = CardModel::FindNewWaves(*Action, Waves);
			if (NewWaves.IsEmpty() && Action->Sounds.IsMode<FSoundContainerMode_Selector>())
			{
				return;
			}
		}
		else
		{
			// In the MetaSound kind, the waves switch the action to a new container, which holds none of them yet.
			if (!PlayActionCardModel::FindCardMetaSound(Context) || PlayActionCardPrivate::IsMetaSoundBound(Context))
			{
				return;
			}

			for (USoundWave* Wave : Waves)
			{
				if (Wave && UE::SoundContainer::CanHoldWave(*Wave))
				{
					NewWaves.AddUnique(Wave);
				}
			}
			if (NewWaves.IsEmpty())
			{
				return;
			}
		}

		FScopedActionEdit Edit(Context, LOCTEXT("AddWavesTransaction", "Add Waves"), EActionEventViewMutation::Structural);
		if (const PlayActionCardPrivate::FMutableCardSounds MutableAction = PlayActionCardPrivate::FindOrSwitchToMutableCardSounds(Edit, Context))
		{
			PlayActionCardModel::AddWaves(*MutableAction.Action, *MutableAction.ActionStruct, NewWaves);
		}
	}

	bool SSubsonicPlayActionCard::CanAcceptSoundDrop(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context)
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;

		const TConstArrayView<FAssetData> Assets = PlayActionCardPrivate::GetDraggedAssets(DragDropEvent);
		if (PlayActionCardPrivate::FindDroppedMetaSound(Context, Assets))
		{
			return true;
		}

		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		return Action
			? ResolveSoundDrop(*Action, Assets, Context.bIsReadOnly) != ESoundDrop::None
			: !PlayActionCardPrivate::FindWavesDroppedOnMetaSound(Context, Assets).IsEmpty();
	}

	bool SSubsonicPlayActionCard::DropSounds(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context)
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;

		const TConstArrayView<FAssetData> Assets = PlayActionCardPrivate::GetDraggedAssets(DragDropEvent);
		if (const FAssetData* MetaSoundAsset = PlayActionCardPrivate::FindDroppedMetaSound(Context, Assets))
		{
			// A null MetaSound would clear the action's, so one that fails to load is refused instead.
			UObject* MetaSound = MetaSoundAsset->GetAsset();
			if (!MetaSound)
			{
				return false;
			}

			SetMetaSound(Context, MetaSound);
			return true;
		}

		// In the MetaSound kind, one wave plays alone and several from a selector, as on a new container.
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		const TArray<FAssetData> WavesOnMetaSound = Action ? TArray<FAssetData>() : PlayActionCardPrivate::FindWavesDroppedOnMetaSound(Context, Assets);
		const ESoundDrop Drop = Action
			? ResolveSoundDrop(*Action, Assets, Context.bIsReadOnly)
			: (WavesOnMetaSound.IsEmpty() ? ESoundDrop::None : (WavesOnMetaSound.Num() == 1 ? ESoundDrop::SetSound : ESoundDrop::AddWaves));
		switch (Drop)
		{
			case ESoundDrop::SetSound:
			{
				// A null Sound would clear the action's, so a sound that fails to load is refused instead.
				USoundWave* Sound = Cast<USoundWave>((Action ? Assets[0] : WavesOnMetaSound[0]).GetAsset());
				if (!Sound)
				{
					return false;
				}

				SetSound(Context, Sound);
				return true;
			}

			case ESoundDrop::AddWaves:
			{
				TArray<USoundWave*> Waves;
				for (const FAssetData& Asset : Action ? FindWavesToAdd(*Action, Assets) : WavesOnMetaSound)
				{
					if (USoundWave* Wave = Cast<USoundWave>(Asset.GetAsset()))
					{
						Waves.Add(Wave);
					}
				}

				if (Waves.IsEmpty())
				{
					return false;
				}

				AddWaves(Context, Waves);
				return true;
			}

			default:
				return false;
		}
	}

	FText SSubsonicPlayActionCard::FindSoundDropRefusal(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context)
	{
		return PlayActionCardPrivate::FindBoundDropRefusal(Context, DragDropEvent, INDEX_NONE);
	}

	void SSubsonicPlayActionCard::RemoveKnobBinding(const FActionEventViewContext& Context, const CardModel::FKnobTarget& Target)
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;

		PlayActionCardPrivate::UnbindValue(Context, PlayActionCardPrivate::GetKnobBindingPath(Context, Target),
			FText::Format(LOCTEXT("UnbindKnobTransaction", "Unbind {0}"), GetKnobSpec(Target.Knob, 0.0f).Caption));
	}

	void SSubsonicPlayActionCard::RemoveWave(const FActionEventViewContext& Context, int32 Index)
	{
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (!Action || !Action->Sounds.SoundData.IsValidIndex(Index) || PlayActionCardModel::IsContainerBound(*Action))
		{
			return;
		}

		FScopedActionEdit Edit(Context, LOCTEXT("RemoveWaveTransaction", "Remove Wave"), EActionEventViewMutation::Structural);
		if (const PlayActionCardPrivate::FMutableCardSounds MutableAction = PlayActionCardPrivate::FindMutableCardSounds(Edit, Context))
		{
			PlayActionCardModel::RemoveWave(*MutableAction.Action, *MutableAction.ActionStruct, Index);
		}
	}

	void SSubsonicPlayActionCard::SetKnobBinding(const FActionEventViewContext& Context, const CardModel::FKnobTarget& Target, FName ParameterName)
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;

		PlayActionCardPrivate::BindValue(Context, PlayActionCardPrivate::GetKnobBindingPath(Context, Target), ParameterName,
			FText::Format(LOCTEXT("BindKnobTransaction", "Bind {0}"), GetKnobSpec(Target.Knob, 0.0f).Caption));
	}

	void SSubsonicPlayActionCard::SetKnobRandomOffset(const FActionEventViewContext& Context, const CardModel::FKnobTarget& Target, float Offset)
	{
		PlayActionCardPrivate::FActionSoundContainerSource(Context).SetKnobRandomOffset(Target, Offset);
	}

	void SSubsonicPlayActionCard::SetKnobRandomized(const FActionEventViewContext& Context, const CardModel::FKnobTarget& Target, bool bRandomize)
	{
		PlayActionCardPrivate::FActionSoundContainerSource(Context).SetKnobRandomized(Target, bRandomize);
	}

	void SSubsonicPlayActionCard::ResetKnob(const FActionEventViewContext& Context, const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec)
	{
		PlayActionCardPrivate::FActionSoundContainerSource(Context).ResetKnob(Target, Spec);
	}

	void SSubsonicPlayActionCard::SetKnobValue(const FActionEventViewContext& Context, const CardModel::FKnobTarget& Target, const CardModel::FKnobSpec& Spec, float Value)
	{
		PlayActionCardPrivate::FActionSoundContainerSource(Context).SetKnobValue(Target, Spec, Value);
	}

	void SSubsonicPlayActionCard::SetSound(const FActionEventViewContext& Context, USoundWave* Sound)
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;

		if (Sound && !UE::SoundContainer::CanHoldWave(*Sound))
		{
			return;
		}

		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (Action)
		{
			if (PlayActionCardModel::IsContainerBound(*Action))
			{
				return;
			}

			// By path, so a wave that fails to load can still be cleared, as SetContainerSound counts it.
			const TArray<FSoundContainerEntry>& Entries = Action->Sounds.SoundData;
			const FSoftObjectPath HeldPath = Entries.IsEmpty() ? FSoftObjectPath() : Entries[0].SoundWave.ToSoftObjectPath();
			if (Action->Sounds.IsMode<FSoundContainerMode_Single>() && Entries.Num() <= 1 && HeldPath == FSoftObjectPath(Sound))
			{
				return;
			}
		}
		// In the MetaSound kind, the sound switches the action to a new container.
		else if (!PlayActionCardModel::FindCardMetaSound(Context) || PlayActionCardPrivate::IsMetaSoundBound(Context))
		{
			return;
		}

		FScopedActionEdit Edit(Context, LOCTEXT("SetSoundTransaction", "Set Sound"), EActionEventViewMutation::Structural);
		if (const PlayActionCardPrivate::FMutableCardSounds MutableAction = PlayActionCardPrivate::FindOrSwitchToMutableCardSounds(Edit, Context))
		{
			ApplySound(*MutableAction.Action, *MutableAction.ActionStruct, Sound);
		}
	}

	void SSubsonicPlayActionCard::SetMetaSound(const FActionEventViewContext& Context, UObject* MetaSound)
	{
		// A binding on what the action plays would lose what it supplies to a switch, so it refuses one, as the row names the
		// parameter in place of the Source drop-down.
		const TInstancedStruct<Core::FSubsonicEventActionBase>* Action = Context.FindActionStruct();
		const UScriptStruct* ActionStruct = Action ? Action->GetScriptStruct() : nullptr;
		const FSoundContainerConsumer* Consumer = ActionStruct ? SoundContainer::FindConsumer(*ActionStruct) : nullptr;
		if (!Consumer || !Consumer->SwitchToMetaSound || !PlayActionCardModel::FindSourceParameter(Context).IsNone()
			|| (MetaSound && !PlayActionCardPrivate::IsPlayableMetaSoundAsset(Context, FAssetData(MetaSound))))
		{
			return;
		}

		const TOptional<PlayActionCardModel::FCardMetaSound> Current = PlayActionCardModel::FindCardMetaSound(Context);
		if (Current && Current->Path == FSoftObjectPath(MetaSound))
		{
			return;
		}

		FScopedActionEdit Edit(Context, LOCTEXT("SetMetaSoundTransaction", "Set MetaSound"), EActionEventViewMutation::Structural);
		if (Core::FSubsonicEventActionBase* MutableAction = Edit.GetMutableActionBase(*ActionStruct))
		{
			PlayActionCardModel::ApplyMetaSound(*MutableAction, *ActionStruct, MetaSound);
		}
	}

	void SSubsonicPlayActionCard::ReplaceWave(const FActionEventViewContext& Context, const int32 Index, USoundWave* Wave)
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;

		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (!Action || !Wave || !Action->Sounds.IsMode<FSoundContainerMode_Selector>() || !Action->Sounds.SoundData.IsValidIndex(Index)
			|| !UE::SoundContainer::CanHoldWave(*Wave)
			|| !FindBoundParameter(*Action, SoundContainer::MakeWavePropertyPath(Action->Consumer.ContainerPath, Index)).IsNone())
		{
			return;
		}

		// By the loaded object too, which a redirect from a renamed asset leads to where the stored path does not.
		const TSoftObjectPtr<USoundWave>& HeldWave = Action->Sounds.SoundData[Index].SoundWave;
		if (HeldWave.Get() == Wave || HeldWave.ToSoftObjectPath() == FSoftObjectPath(Wave))
		{
			return;
		}

		FScopedActionEdit Edit(Context, LOCTEXT("ReplaceWaveTransaction", "Replace Wave"), EActionEventViewMutation::Structural);
		if (const PlayActionCardPrivate::FMutableCardSounds MutableAction = PlayActionCardPrivate::FindMutableCardSounds(Edit, Context))
		{
			WriteEntryWave(MutableAction.AsCardAction(), *MutableAction.Sounds, Index, Wave);
		}
	}

	void SSubsonicPlayActionCard::SetWaveBinding(const FActionEventViewContext& Context, int32 EntryIndex, FName ParameterName)
	{
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (Action && Action->Sounds.SoundData.IsValidIndex(EntryIndex))
		{
			PlayActionCardPrivate::SetPathBinding(Context, PlayActionCardPrivate::GetWaveBindingPath(Context, EntryIndex), ParameterName, LOCTEXT("BindWaveTransaction", "Bind Wave"));
		}
	}

	void SSubsonicPlayActionCard::SetContainerBinding(const FActionEventViewContext& Context, FName ParameterName)
	{
		PlayActionCardPrivate::SetPathBinding(Context, PlayActionCardPrivate::GetContainerBindingPath(Context), ParameterName, LOCTEXT("BindSoundsTransaction", "Bind Sounds"));
	}

	void SSubsonicPlayActionCard::RemoveWaveBinding(const FActionEventViewContext& Context, int32 EntryIndex)
	{
		PlayActionCardPrivate::RemovePathBinding(Context, PlayActionCardPrivate::GetWaveBindingPath(Context, EntryIndex), LOCTEXT("UnbindWaveTransaction", "Unbind Wave"));
	}

	void SSubsonicPlayActionCard::RemoveContainerBinding(const FActionEventViewContext& Context)
	{
		PlayActionCardPrivate::RemovePathBinding(Context, PlayActionCardPrivate::GetContainerBindingPath(Context), LOCTEXT("UnbindSoundsTransaction", "Unbind Sounds"));
	}

	void SSubsonicPlayActionCard::SetMetaSoundBinding(const FActionEventViewContext& Context, FName ParameterName)
	{
		if (const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context))
		{
			PlayActionCardPrivate::SetPathBinding(Context, MetaSound->Consumer->MetaSoundPath, ParameterName, LOCTEXT("BindMetaSoundTransaction", "Bind MetaSound"));
		}
	}

	void SSubsonicPlayActionCard::RemoveMetaSoundBinding(const FActionEventViewContext& Context)
	{
		if (const TOptional<PlayActionCardModel::FCardMetaSound> MetaSound = PlayActionCardModel::FindCardMetaSound(Context))
		{
			PlayActionCardPrivate::RemovePathBinding(Context, MetaSound->Consumer->MetaSoundPath, LOCTEXT("UnbindMetaSoundTransaction", "Unbind MetaSound"));
		}
	}

	TSharedRef<SWidget> SSubsonicPlayActionCard::MakeSourceBindButton(const FActionEventViewContext& Context, TFunction<bool()> IsRowHovered)
	{
		using namespace PlayActionCardPrivate;

		return MakeBindButton(Context,
			[Context]()
			{
				return GetSourceBindingPath(Context);
			},
			[Context]()
			{
				return MakePathBindingMenu(Context, GetSourceBindingPath(Context),
					[Context](FName ParameterName)
					{
						if (PlayActionCardModel::FindCardMetaSound(Context))
						{
							SetMetaSoundBinding(Context, ParameterName);
						}
						// Asked once the menu has closed, before the binding removes any binding on the entries.
						else if (PlayActionCardPrivate::ConfirmBindingReplacements(Context, GetContainerBindingPath(Context)))
						{
							SetContainerBinding(Context, ParameterName);
						}
					},
					[Context]()
					{
						if (PlayActionCardModel::FindCardMetaSound(Context))
						{
							RemoveMetaSoundBinding(Context);
						}
						else
						{
							RemoveContainerBinding(Context);
						}
					});
			},
			[Context]()
			{
				const FName Path = GetSourceBindingPath(Context);
				const FName BoundParameter = GetBoundParameter(Context, Path);
				const bool bIsMetaSound = PlayActionCardModel::FindCardMetaSound(Context).IsSet();
				if (BoundParameter.IsNone())
				{
					return bIsMetaSound
						? LOCTEXT("BindMetaSoundTooltip", "Bind the MetaSound to a parameter, which then supplies the MetaSound the action plays.")
						: LOCTEXT("BindSoundsTooltip", "Bind the sounds to a parameter. The parameter then supplies everything in them, the values every wave plays with included, so nothing in them takes a binding of its own.");
				}
				return FText::Format(LOCTEXT("ChangeSoundsBindingTooltip", "{0} Click to change or remove the binding."),
					MakeBoundSoundText(Context, BoundParameter, FindBindingTargetProperty(Context, Path), bIsMetaSound ? EBoundSound::MetaSound : EBoundSound::Sounds));
			},
			MoveTemp(IsRowHovered));
	}

	void SSubsonicPlayActionCard::SetPlaybackMode(const FActionEventViewContext& Context, const ESoundContainerPlaybackMode Mode)
	{
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		const TOptional<ESoundContainerPlaybackMode> CurrentMode = Action ? TOptional<ESoundContainerPlaybackMode>(Action->Sounds.PlaybackMode) : TOptional<ESoundContainerPlaybackMode>();
		if (!CurrentMode.IsSet() || CurrentMode.GetValue() == Mode || PlayActionCardModel::IsContainerBound(*Action))
		{
			return;
		}

		// The knobs and lanes read which values a loop leaves out every frame, so nothing the card is built from changes. In
		// the same edit, a loop drops the bindings on the values it leaves out, as they no longer take one.
		FScopedActionEdit Edit(Context, LOCTEXT("SetPlaybackModeTransaction", "Set Playback Mode"), EActionEventViewMutation::Value);
		if (const PlayActionCardPrivate::FMutableCardSounds MutableAction = PlayActionCardPrivate::FindMutableCardSounds(Edit, Context))
		{
			PlayActionCardModel::WritePlaybackMode(*MutableAction.Action, *MutableAction.ActionStruct, Mode);
			SoundContainer::RemoveBindingsLeftOutByLoop(*MutableAction.Action, *MutableAction.Sounds, MutableAction.Consumer->ContainerPath);
		}
	}

	void SSubsonicPlayActionCard::SetSoundMode(const FActionEventViewContext& Context, const UScriptStruct& ModeType)
	{
		static const FName AbstractName = "Abstract";
		if (!ensureMsgf(!ModeType.HasMetaData(AbstractName), TEXT("'%s' is an abstract sound mode"), *ModeType.GetName()))
		{
			return;
		}

		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (!Action)
		{
			// In the MetaSound kind, the mode switches the action to a new container first.
			if (!PlayActionCardModel::FindCardMetaSound(Context) || PlayActionCardPrivate::IsMetaSoundBound(Context))
			{
				return;
			}

			FScopedActionEdit Edit(Context, LOCTEXT("SetSoundModeTransaction", "Set Sound Mode"), EActionEventViewMutation::Structural);
			if (const PlayActionCardPrivate::FMutableCardSounds MutableAction = PlayActionCardPrivate::FindOrSwitchToMutableCardSounds(Edit, Context))
			{
				PlayActionCardModel::SwitchSoundMode(*MutableAction.Action, *MutableAction.ActionStruct, ModeType);
			}
			return;
		}

		const bool bWouldHideBinding = !Action->Sounds.IsMode<FSoundContainerMode_Selector>()
			&& ModeType.IsChildOf(FSoundContainerMode_Selector::StaticStruct()) && PlayActionCardModel::IsSoundBound(*Action);
		if (Action->Sounds.Mode.GetScriptStruct() == &ModeType || bWouldHideBinding || PlayActionCardModel::IsContainerBound(*Action))
		{
			return;
		}

		// One selection rule for another changes nothing the card is built from, as the row's drop-down reads the rule every
		// frame, unless conforming empties entries the card has rows for: a wave the action's rules do not select, which the Details
		// array let in.
		const bool bEmptiesEntries = Algo::AnyOf(Action->Sounds.SoundData, [&Action](const FSoundContainerEntry& Entry)
		{
			const USoundWave* Wave = Entry.SoundWave.IsNull() ? nullptr : Entry.SoundWave.LoadSynchronous();
			return Wave && !UE::SoundContainer::CanHoldWave(*Wave);
		});
		const bool bIsRuleChange = Action->Sounds.IsMode<FSoundContainerMode_Selector>() && ModeType.IsChildOf(FSoundContainerMode_Selector::StaticStruct())
			&& !bEmptiesEntries;
		FScopedActionEdit Edit(Context,
			bIsRuleChange ? LOCTEXT("SetWaveSelectionTransaction", "Set Wave Selection") : LOCTEXT("SetSoundModeTransaction", "Set Sound Mode"),
			bIsRuleChange ? EActionEventViewMutation::Value : EActionEventViewMutation::Structural);
		if (const PlayActionCardPrivate::FMutableCardSounds MutableAction = PlayActionCardPrivate::FindMutableCardSounds(Edit, Context))
		{
			PlayActionCardModel::SwitchSoundMode(*MutableAction.Action, *MutableAction.ActionStruct, ModeType);
		}
	}

	void SSubsonicPlayActionCard::OnDragEnter(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent)
	{
		bIsAcceptingSoundDrag = CanAcceptSoundDrop(DragDropEvent, Context);

		// If a binding supplies the sounds the drop would set, then the card takes the drag only to say so on it.
		SoundDragRefusal = bIsAcceptingSoundDrag ? FText::GetEmpty() : FindSoundDropRefusal(DragDropEvent, Context);
	}

	void SSubsonicPlayActionCard::OnDragLeave(const FDragDropEvent& DragDropEvent)
	{
		if (!SoundDragRefusal.IsEmpty())
		{
			PlayActionCardPrivate::SetDropRefusalTooltip(DragDropEvent, FText::GetEmpty());
			SoundDragRefusal = FText::GetEmpty();
		}
		bIsAcceptingSoundDrag = false;
	}

	FReply SSubsonicPlayActionCard::OnDragOver(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent)
	{
		// Shown on each move, since leaving a selector row hands the drag's tooltip back to the card.
		if (!SoundDragRefusal.IsEmpty())
		{
			PlayActionCardPrivate::SetDropRefusalTooltip(DragDropEvent, SoundDragRefusal);
			return FReply::Handled();
		}
		return bIsAcceptingSoundDrag ? FReply::Handled() : FReply::Unhandled();
	}

	FReply SSubsonicPlayActionCard::OnDrop(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent)
	{
		bIsAcceptingSoundDrag = false;

		// A refused drop is taken all the same, so the row the card sits in does not take it either.
		if (!SoundDragRefusal.IsEmpty())
		{
			PlayActionCardPrivate::SetDropRefusalTooltip(DragDropEvent, FText::GetEmpty());
			SoundDragRefusal = FText::GetEmpty();
			return FReply::Handled();
		}
		return DropSounds(DragDropEvent, Context) ? FReply::Handled() : FReply::Unhandled();
	}

	void SSubsonicPlayActionCard::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

		// If the entries name other waves, the mode changed, or the bindings that decide what the card builds did, since the
		// card was built over them, as when a binding's new default reaches the action through the collection's rebind,
		// then the card rebuilds itself in place, since its lanes draw the waves they were built with. The view's refresh
		// would rebuild the whole event tree, which flickers.
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (!Action)
		{
			// If the action no longer plays from a container, as after a switch to the MetaSound kind in the Inspector, then the
			// card empties.
			if (BuiltModeType && !Source->IsDragging())
			{
				BuildContent();
			}
			return;
		}

		// Built with no card, it builds once the action has one.
		if (!BuiltModeType)
		{
			if (!Source->IsDragging())
			{
				BuildContent();
			}
			return;
		}

		const TArray<FSoundContainerEntry>& Entries = Action->Sounds.SoundData;
		bool bIsAsBuilt = Action->Sounds.Mode.GetScriptStruct() == BuiltModeType && Entries.Num() == BuiltWavePaths.Num()
			&& PlayActionCardPrivate::HashStructuralBindings(*Action) == BuiltBindingsHash;
		for (int32 Index = 0; bIsAsBuilt && Index < Entries.Num(); ++Index)
		{
			bIsAsBuilt = Entries[Index].SoundWave.ToSoftObjectPath() == BuiltWavePaths[Index];
		}

		// Not mid-drag, as the drag's edit holds the lanes and knobs it drags.
		if (!bIsAsBuilt && !Source->IsDragging())
		{
			BuildContent();
		}
	}

	FReply SSubsonicPlayActionCard::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		// The row's own press handling would start an action drag from the body; the right button still
		// reaches the row for its context menu.
		return MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton ? FReply::Handled() : FReply::Unhandled();
	}

	FReply SSubsonicPlayActionCard::OnPreviewMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
	{
		// Preview, because the lanes and buttons consume the press before it would bubble here.
		if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
		{
			Context.OnRequestSelectRow.ExecuteIfBound();
		}

		return FReply::Unhandled();
	}

	TSharedRef<SWidget> SSubsonicPlayActionCard::BuildEmptySlot(bool bIsSelector)
	{
		using namespace PlayActionCardPrivate;

		// A selector's waves bind to no parameter, so only a read-only row keeps it from adding one. Either picker lists
		// SoundWaves and their subclasses, which the filter narrows to the exact SoundWaves a container holds. A MetaSound
		// the action plays can still be dropped on the slot, which switches the action to it (see DropSounds).
		return SNew(SSubsonicAssetSlot)
			.AllowedClass(USoundWave::StaticClass())
			.Hint(bIsSelector ? LOCTEXT("AddWavesSlotHint", "drop sounds here") : LOCTEXT("EmptySoundSlotHint", "drop a sound here"))
			.IsDropTarget_Lambda([this]()
			{
				return bIsAcceptingSoundDrag;
			})
			.OnShouldFilterAsset_Static(&ShouldFilterWaveAsset)
			.OnAssetPicked(this, bIsSelector ? &SSubsonicPlayActionCard::OnWavePicked : &SSubsonicPlayActionCard::OnSoundPicked)
			.PickerToolTipText(bIsSelector
				? LOCTEXT("AddWaveTooltip", "Pick a SoundWave to add, or drop several here")
				: LOCTEXT("PickSoundTooltip", "Pick a SoundWave, or drop one here. A MetaSound dropped here plays in place of the waves; several SoundWaves dropped together make a Selector."))
			.Visibility_Lambda([this, bIsSelector]()
			{
				const bool bCanAdd = bIsSelector ? !Context.bIsReadOnly && !IsContainerBound(Context) : CanEditSound(Context);
				return bCanAdd ? EVisibility::Visible : EVisibility::Collapsed;
			});
	}

	TSharedRef<SWidget> SSubsonicPlayActionCard::BuildBoundEmptyLane(int32 EntryIndex)
	{
		using namespace PlayActionCardPrivate;

		return SNew(SBorder)
			.BorderImage(GetBrush("SubsonicEventCollection.SlotCard"))
			.Padding(8.0f)
			[
				MakeBoundEmptyLane(EntryIndex, MinLaneHeight)
			];
	}

	TSharedRef<SWidget> SSubsonicPlayActionCard::MakeBoundEmptyLane(int32 EntryIndex, float Height)
	{
		using namespace PlayActionCardPrivate;

		// The box takes the mouse, so the whole lane, empty as it is, is its bind button's hover space.
		const FActionEventViewContext LaneContext = Context;
		const TSharedRef<SOverlay> Lane = SNew(SOverlay)
			+ SOverlay::Slot()
			[
				SNew(SBox)
				.Visibility(EVisibility::Visible)
				.HeightOverride(Height)
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Italic", 9))
					.ColorAndOpacity(FSlateColor(GetBoundWaveColor()))
					.Text_Lambda([LaneContext, EntryIndex]()
					{
						// As a lane's header reads for a bound wave: the default's name, None when it holds no wave, then the parameter.
						const FName Parameter = EntryIndex == INDEX_NONE
							? GetBoundParameter(LaneContext, GetContainerBindingPath(LaneContext))
							: FindWaveParameter(LaneContext, EntryIndex);
						const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(LaneContext);
						const bool bHasDefault = Action && Action->Sounds.SoundData.IsValidIndex(EntryIndex) && !Action->Sounds.SoundData[EntryIndex].SoundWave.IsNull();
						const FText DefaultName = bHasDefault
							? FText::FromString(Action->Sounds.SoundData[EntryIndex].SoundWave.GetAssetName())
							: LOCTEXT("EmptyWaveEntry", "None");
						return FText::Format(LOCTEXT("BoundEmptyLaneLabel", "{0} (Bound to '{1}')"), DefaultName, FText::FromName(Parameter));
					})
				]
			];

		// An entry's lane carries a full lane's buttons, though there is no wave to browse to.
		if (EntryIndex != INDEX_NONE)
		{
			Lane->AddSlot()
				.HAlign(HAlign_Right)
				.VAlign(VAlign_Top)
				.Padding(0.0f, 2.0f, 4.0f, 0.0f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.Padding(0.0f, 0.0f, 2.0f, 0.0f)
					[
						MakeWaveBindButton(LaneContext, EntryIndex, [WeakLane = Lane.ToWeakPtr()]()
						{
							return IsUnderCursor(WeakLane.Pin());
						})
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.Padding(0.0f, 0.0f, 2.0f, 0.0f)
					[
						MakeBrowseToWaveButton(nullptr)
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						MakeLoopToggle(Source.ToSharedRef(), ELoopTogglePlace::Lane)
					]
				];
		}
		return Lane;
	}

	TSharedRef<SWidget> SSubsonicPlayActionCard::BuildLane(const USoundWave& Wave)
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;
		using namespace PlayActionCardPrivate;

		const FSlateBrush* DragOverBrush = GetBrush("SubsonicEventCollection.SlotCard.DragOver");
		const FSlateBrush* SlotBrush = GetBrush("SubsonicEventCollection.SlotCard");

		return SNew(SBorder)
			.BorderImage_Lambda([this, DragOverBrush, SlotBrush]()
			{
				return bIsAcceptingSoundDrag ? DragOverBrush : SlotBrush;
			})
			.Padding(8.0f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 0.0f, 0.0f, 2.0f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
						.Text(MakeWaveNameText(&Wave))
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(6.0f, 0.0f, 0.0f, 0.0f)
					[
						SNew(STextBlock)
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())
						.Text(FormatWaveInfo(Wave))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.VAlign(VAlign_Center)
					.Padding(6.0f, 0.0f, 0.0f, 0.0f)
					[
						// Single mode's one wave is the first entry.
						MakeBoundToSuffix(Context, 0)
					]
				]
				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					// Single mode's one wave is the first entry.
					SNew(UE::SoundContainer::Editor::SSoundContainerLane, Source.ToSharedRef(), Wave)
					.EntryIndex(0)
					.Height(MinLaneHeight)
				]
			];
	}

	TSharedRef<SWidget> SSubsonicPlayActionCard::BuildSelector(const PlayActionCardModel::FCardAction& Action)
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;
		using namespace PlayActionCardPrivate;

		const FSlateBrush* DragOverBrush = GetBrush("SubsonicEventCollection.SlotCard.DragOver");
		const FSlateBrush* SlotBrush = GetBrush("SubsonicEventCollection.SlotCard");
		const FSlateBrush* RowDragOverBrush = GetBrush("SubsonicEventCollection.WaveRow.DragOver");

		// The rows that take a drag now, replacing their wave or refusing it while a binding supplies it, while the selector's
		// outline, which adds waves, gives way to them.
		const TSharedRef<int32> AcceptingRows = MakeShared<int32>(0);

		// The first wave with a lane starts open, so the card shows a lane as it does in Single mode.
		const TArray<FSoundContainerEntry>& Entries = Action.Sounds.SoundData;
		ExpandedWaveIndex = INDEX_NONE;
		for (int32 Index = 0; Index < Entries.Num() && ExpandedWaveIndex == INDEX_NONE; ++Index)
		{
			if (GetEntryWave(Action, Index))
			{
				ExpandedWaveIndex = Index;
			}
		}

		TSharedRef<SVerticalBox> Rows = SNew(SVerticalBox);
		for (int32 Index = 0; Index < Entries.Num(); ++Index)
		{
			// A wave dropped on a row takes the place of its wave; one dropped anywhere else on the card is added, as the empty
			// slot at the end shows.
			Rows->AddSlot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 3.0f)
			[
				SNew(SSelectorRowDropTarget)
				.AcceptingRows(AcceptingRows)
				.DragOverBrush(RowDragOverBrush)
				.CanAcceptDrop([this, Index](const FDragDropEvent& DragDropEvent)
				{
					const TOptional<FCardAction> RowAction = FindCardAction(Context);
					return RowAction && FindReplacementWave(*RowAction, Index, GetDraggedAssets(DragDropEvent), Context.bIsReadOnly) != nullptr;
				})
				.GetRefusal([this, Index](const FDragDropEvent& DragDropEvent)
				{
					return FindBoundDropRefusal(Context, DragDropEvent, Index);
				})
				.OnRefused([this]()
				{
					bIsAcceptingSoundDrag = false;
				})
				.OnDropped([this, Index](const FDragDropEvent& DragDropEvent)
				{
					const TOptional<FCardAction> RowAction = FindCardAction(Context);
					const FAssetData* Asset = RowAction ? FindReplacementWave(*RowAction, Index, GetDraggedAssets(DragDropEvent), Context.bIsReadOnly) : nullptr;
					USoundWave* Wave = Asset ? Cast<USoundWave>(Asset->GetAsset()) : nullptr;
					if (!Wave)
					{
						return false;
					}

					// The row takes the drop, so the card, which would add it, never sees it to clear its own outline.
					bIsAcceptingSoundDrag = false;
					ReplaceWave(Context, Index, Wave);
					return true;
				})
				[
					BuildSelectorRow(Index, Entries[Index].SoundWave.IsNull() ? nullptr : Entries[Index].SoundWave.LoadSynchronous())
				]
			];
		}

		FillSelectorRow(ExpandedWaveIndex);

		// If a binding drives the whole container and its default holds no entry, then one empty lane names the parameter,
		// since there is no row to show it on.
		if (Entries.IsEmpty() && PlayActionCardModel::IsContainerBound(Action))
		{
			Rows->AddSlot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 3.0f)
			[
				BuildBoundEmptyLane(INDEX_NONE)
			];
		}

		Rows->AddSlot()
		.AutoHeight()
		[
			BuildEmptySlot(true)
		];

		if (Entries.IsEmpty() && Context.bIsReadOnly)
		{
			Rows->AddSlot()
			.AutoHeight()
			[
				MakeHint(LOCTEXT("NoWavesHint", "No waves"))
			];
		}

		return SNew(SBorder)
			.BorderImage_Lambda([this, DragOverBrush, SlotBrush, AcceptingRows]()
			{
				return bIsAcceptingSoundDrag && *AcceptingRows == 0 ? DragOverBrush : SlotBrush;
			})
			.Padding(8.0f)
			[
				Rows
			];
	}

	TSharedRef<SWidget> SSubsonicPlayActionCard::BuildSelectorRow(int32 Index, const USoundWave* Wave)
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;
		using namespace PlayActionCardPrivate;

		const FSlateBrush* RowBrush = GetBrush("SubsonicEventCollection.WaveRow");
		const FSlateBrush* OpenRowBrush = GetBrush("SubsonicEventCollection.WaveRow.Expanded");
		const bool bHasLane = Wave && UE::SoundContainer::CanHoldWave(*Wave);

		// A row whose wave a binding supplies opens even when no lane can draw the binding's default, empty or not an exact
		// SoundWave: to a lane with the lane's buttons that names it.
		const bool bCanOpen = bHasLane || !FindWaveParameter(Context, Index).IsNone();

		TSharedRef<SHorizontalBox> Header = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(SImage)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Image_Lambda([this, Index]()
				{
					return ExpandedWaveIndex == Index ? FAppStyle::GetBrush("TreeArrow_Expanded") : FAppStyle::GetBrush("TreeArrow_Collapsed");
				})
				.Visibility(bCanOpen ? EVisibility::Visible : EVisibility::Hidden)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				.Text(MakeWaveNameText(Wave))
			];

		if (bHasLane)
		{
			Header->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(6.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SBox)
				.WidthOverride(SelectorRowLaneWidth)
				.HeightOverride(SelectorRowLaneHeight)
				[
					MakeLane(*Wave, SelectorRowLaneHeight, false, MakeLaneEnvelopeAttribute(Source.ToSharedRef(), Index), FLaneHandleEditing(), MakeWaveBoundAttribute(Source.ToSharedRef(), Index))
				]
			];
			Header->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(6.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Text(FormatWaveInfo(*Wave))
			];
		}
		else
		{
			Header->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(6.0f, 0.0f, 0.0f, 0.0f)
			[
				Wave ? MakeHint(LOCTEXT("UnplayableWaveHint", "not exactly a SoundWave, so never picked")) : MakeEmptyEntryLabel(Context, Index)
			];
		}

		Header->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(6.0f, 0.0f, 0.0f, 0.0f)
		[
			MakeBoundToSuffix(Context, Index)
		];
		Header->AddSlot()
		.FillWidth(1.0f)
		[
			SNullWidget::NullWidget
		];
		Header->AddSlot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SButton)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.ContentPadding(1.0f)
			.IsFocusable(false)
			.ToolTipText(LOCTEXT("RemoveWaveTooltip", "Remove this wave (or middle-click its row)"))
			.Visibility(Context.bIsReadOnly ? EVisibility::Collapsed : EVisibility::Visible)
			.IsEnabled_Lambda([this]()
			{
				return !PlayActionCardPrivate::IsContainerBound(Context);
			})
			.OnClicked_Lambda([this, Index]()
			{
				RemoveWave(Context, Index);
				return FReply::Handled();
			})
			[
				SNew(SImage)
				.ColorAndOpacity(FSlateColor::UseForeground())
				.DesiredSizeOverride(FVector2D(12.0f, 12.0f))
				.Image(FAppStyle::GetBrush("Icons.X"))
			]
		];

		TSharedRef<SVerticalBox> Row = SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				// Only one row shows its lane at a time, or a long selector runs the card off the screen.
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "NoBorder")
				.ContentPadding(0.0f)
				.Cursor(bCanOpen ? EMouseCursor::Hand : EMouseCursor::Default)
				.IsFocusable(false)
				.OnClicked_Lambda([this, Index, bCanOpen]()
				{
					if (bCanOpen)
					{
						ExpandedWaveIndex = ExpandedWaveIndex == Index ? INDEX_NONE : Index;
						FillSelectorRow(ExpandedWaveIndex);
					}
					return FReply::Handled();
				})
				[
					Header
				]
			];

		if (bCanOpen)
		{
			// Filled as the row first opens (see FillSelectorRow).
			const TSharedRef<SBox> OpenArea = SNew(SBox)
				.Visibility_Lambda([this, Index]()
				{
					return ExpandedWaveIndex == Index ? EVisibility::Visible : EVisibility::Collapsed;
				});
			SelectorRowAreas.Add(Index, FSelectorRowArea{ .Area = OpenArea, .Wave = Wave });

			Row->AddSlot()
			.AutoHeight()
			.Padding(0.0f, 4.0f, 0.0f, 2.0f)
			[
				OpenArea
			];
		}

		// A middle click anywhere on the row, its lanes included, removes its wave, as its X button does, and a right click
		// opens a menu whose Delete does the same. The middle button works as a button does: the row takes the mouse as it
		// goes down, and removes the wave only if it comes up over the row again.
		const TSharedRef<TWeakPtr<SWidget>> RowWidget = MakeShared<TWeakPtr<SWidget>>();
		TSharedRef<SBorder> RowBorder = SNew(SBorder)
			.BorderImage_Lambda([this, Index, RowBrush, OpenRowBrush]()
			{
				return ExpandedWaveIndex == Index ? OpenRowBrush : RowBrush;
			})
			.Padding(FMargin(6.0f, 3.0f))
			.OnMouseButtonDown_Lambda([this, RowWidget](const FGeometry&, const FPointerEvent& MouseEvent)
			{
				const FKey Button = MouseEvent.GetEffectingButton();
				const TSharedPtr<SWidget> PressedRow = RowWidget->Pin();
				// If a binding drives the whole container, then a row takes no removal, since the binding supplies the waves.
				if (Context.bIsReadOnly || PlayActionCardPrivate::IsContainerBound(Context) || !PressedRow.IsValid())
				{
					return FReply::Unhandled();
				}

				if (Button == EKeys::MiddleMouseButton)
				{
					return FReply::Handled().CaptureMouse(PressedRow.ToSharedRef());
				}

				// The right button opens the row's own menu as it comes up, rather than the action row's.
				return Button == EKeys::RightMouseButton ? FReply::Handled() : FReply::Unhandled();
			})
			.OnMouseButtonUp_Lambda([this, Index, RowWidget](const FGeometry& RowGeometry, const FPointerEvent& MouseEvent)
			{
				if (Context.bIsReadOnly)
				{
					return FReply::Unhandled();
				}

				if (MouseEvent.GetEffectingButton() == EKeys::MiddleMouseButton)
				{
					const TSharedPtr<SWidget> ReleasedRow = RowWidget->Pin();
					if (!ReleasedRow.IsValid() || !ReleasedRow->HasMouseCapture())
					{
						return FReply::Unhandled();
					}

					if (RowGeometry.IsUnderLocation(MouseEvent.GetScreenSpacePosition()))
					{
						RemoveWave(Context, Index);
					}
					return FReply::Handled().ReleaseMouseCapture();
				}

				if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton)
				{
					return FReply::Unhandled();
				}

				// Its Delete removes this wave alone, where the action row's would delete the whole action.
				FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection*/ true, nullptr);
				MenuBuilder.AddMenuEntry(
					LOCTEXT("DeleteWaveMenuEntry", "Delete"),
					LOCTEXT("DeleteWaveMenuTooltip", "Remove this wave from the selector."),
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Delete"),
					FUIAction(FExecuteAction::CreateSPLambda(this, [this, Index]()
					{
						RemoveWave(Context, Index);
					})));

				const FWidgetPath WidgetPath = MouseEvent.GetEventPath() ? *MouseEvent.GetEventPath() : FWidgetPath();
				FSlateApplication::Get().PushMenu(AsShared(), WidgetPath, MenuBuilder.MakeWidget(), MouseEvent.GetScreenSpacePosition(), FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
				return FReply::Handled();
			})
			[
				Row
			];
		*RowWidget = RowBorder;
		return RowBorder;
	}

	void SSubsonicPlayActionCard::FillSelectorRow(int32 Index)
	{
		FSelectorRowArea* RowArea = SelectorRowAreas.Find(Index);
		if (!RowArea || !RowArea->Area.IsValid() || RowArea->bIsFilled)
		{
			return;
		}

		// A row whose wave a binding supplies opens to a lane without a waveform when no lane can draw the binding's default.
		const USoundWave* Wave = RowArea->Wave.Get();
		const bool bHasLane = Wave && UE::SoundContainer::CanHoldWave(*Wave);
		if (!bHasLane && PlayActionCardPrivate::FindWaveParameter(Context, Index).IsNone())
		{
			return;
		}

		// The open row reads as a Single mode card: the wave's lane, stretched to the height of a bank of its own
		// values.
		TSharedRef<SWidget> Lane = SNullWidget::NullWidget;
		if (bHasLane)
		{
			Lane = SNew(UE::SoundContainer::Editor::SSoundContainerLane, Source.ToSharedRef(), *Wave)
				.EntryIndex(Index)
				.Height(PlayActionCardPrivate::SelectorRowOpenLaneHeight);
		}
		else
		{
			Lane = MakeBoundEmptyLane(Index, PlayActionCardPrivate::SelectorRowOpenLaneHeight);
		}

		RowArea->bIsFilled = true;
		RowArea->Area->SetContent(
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				Lane
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(8.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(UE::SoundContainer::Editor::SSoundContainerKnobBank, Source.ToSharedRef())
				.Bank(UE::SoundContainer::Editor::ESoundContainerKnobBank::Entry)
				.EntryIndex(Index)
			]);
	}

	void SSubsonicPlayActionCard::OnLaneDataInvalidated(const USoundWave& Wave)
	{
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (Action && CardModel::GetCardWaves(*Action).Contains(&Wave))
		{
			Context.OnRequestRefresh.ExecuteIfBound();
		}
	}

	void SSubsonicPlayActionCard::OnSoundPicked(const FAssetData& Asset)
	{
		// The slot's picker offers no clear, so a null here is a sound that failed to load.
		if (USoundWave* Sound = Cast<USoundWave>(Asset.GetAsset()))
		{
			SetSound(Context, Sound);
		}
	}

	void SSubsonicPlayActionCard::OnWavePicked(const FAssetData& Asset)
	{
		if (USoundWave* Wave = Cast<USoundWave>(Asset.GetAsset()))
		{
			USoundWave* const Waves[] = { Wave };
			AddWaves(Context, Waves);
		}
	}

	void SSubsonicPlayActionCardSummary::Construct(const FArguments& InArgs)
	{
		Context = InArgs._Context;
		Source = MakeShared<PlayActionCardPrivate::FActionSoundContainerSource>(Context);
		BuildContent();
	}

	void SSubsonicPlayActionCardSummary::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

		// If the entries name other waves, or the mode changed, since the summary was built over them, then it rebuilds
		// itself in place, as the card does (see SSubsonicPlayActionCard::Tick).
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (!Action)
		{
			return;
		}

		// Built with no card, it builds once the action has one.
		if (!BuiltModeType)
		{
			BuildContent();
			return;
		}

		const TArray<FSoundContainerEntry>& Entries = Action->Sounds.SoundData;
		bool bIsAsBuilt = Action->Sounds.Mode.GetScriptStruct() == BuiltModeType && Entries.Num() == BuiltWavePaths.Num();
		for (int32 Index = 0; bIsAsBuilt && Index < Entries.Num(); ++Index)
		{
			bIsAsBuilt = Entries[Index].SoundWave.ToSoftObjectPath() == BuiltWavePaths[Index];
		}
		if (!bIsAsBuilt)
		{
			BuildContent();
		}
	}

	void SSubsonicPlayActionCardSummary::BuildContent()
	{
		using namespace PlayActionCardModel;
		using namespace CardModel;
		using namespace PlayActionCardPrivate;

		BuiltWavePaths.Reset();
		BuiltModeType = nullptr;

		// Any other Single Sound shows no sound on its card, so the summary has none to show either.
		const TOptional<PlayActionCardModel::FCardAction> Action = PlayActionCardModel::FindCardAction(Context);
		if (!Action)
		{
			ChildSlot
			[
				SNullWidget::NullWidget
			];
			return;
		}

		// What Tick compares the action against.
		BuiltModeType = Action->Sounds.Mode.GetScriptStruct();
		for (const FSoundContainerEntry& Entry : Action->Sounds.SoundData)
		{
			BuiltWavePaths.Add(Entry.SoundWave.ToSoftObjectPath());
		}

		const TArray<const USoundWave*> Waves = GetCardWaves(*Action);
		if (Waves.IsEmpty())
		{
			ChildSlot
			[
				MakeHint(Action->Sounds.IsMode<FSoundContainerMode_Selector>() ? LOCTEXT("NoWavesHint", "No waves") : LOCTEXT("NoSoundHint", "No sound"))
			];
			return;
		}

		// The entry the first wave belongs to, whose own values its lane draws; Single mode's one wave is the first
		// entry.
		const USoundWave* FirstWave = Waves[0];
		int32 FirstEntryIndex = 0;
		if (Action->Sounds.IsMode<FSoundContainerMode_Selector>())
		{
			for (int32 Index = 0; Index < Action->Sounds.SoundData.Num(); ++Index)
			{
				if (GetEntryWave(*Action, Index) == FirstWave)
				{
					FirstEntryIndex = Index;
					break;
				}
			}
		}

		TSharedRef<SHorizontalBox> Summary = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.WidthOverride(SummaryLaneWidth)
				.HeightOverride(SummaryLaneHeight)
				[
					MakeLane(*FirstWave, SummaryLaneHeight, false, MakeLaneEnvelopeAttribute(Source.ToSharedRef(), FirstEntryIndex), FLaneHandleEditing(), MakeWaveBoundAttribute(Source.ToSharedRef(), FirstEntryIndex))
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
				.Text(MakeWaveNameText(FirstWave))
			];

		if (Waves.Num() > 1)
		{
			Summary->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(5.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SBorder)
				.BorderImage(GetBrush("SubsonicEventCollection.CountBadge"))
				.Padding(FMargin(4.0f, 0.0f))
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.Text(FText::Format(LOCTEXT("OtherWavesBadge", "+{0}"), Waves.Num() - 1))
				]
			];
		}

		ChildSlot
		[
			Summary
		];
	}
} // namespace UE::Subsonic::Editor

#undef LOCTEXT_NAMESPACE
