// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicActionEventViewCustomization.h"

#include "Containers/Array.h"
#include "ScopedTransaction.h"
#include "UObject/Class.h"
#include "Widgets/SNullWidget.h"


namespace UE::Subsonic::Editor
{
	const Core::FSubsonicEventActionDefinition* FindEffectiveAction(const USubsonicEventCollection& Collection, const Core::FActionHandle& ActionHandle)
	{
		if (const Core::FSubsonicEvent* Event = Collection.GetDefinition().FindEffectiveEvent(ActionHandle.Event.EventName))
		{
			const TArray<Core::FSubsonicEventActionDefinition>& Actions = Event->GetActionCollection();
			if (Actions.IsValidIndex(ActionHandle.Index))
			{
				return &Actions[ActionHandle.Index];
			}
		}

		return nullptr;
	}

	FScopedActionEdit::FScopedActionEdit(const FActionEventViewContext& InContext, const FText& Description, EActionEventViewMutation InMutation)
		: Context(InContext)
		, Mutation(InMutation)
	{
		// The scope always records a transaction, so it must commit on close. Interactive is only ever
		// fired directly, by a widget inside a scope it holds open.
		if (!ensureMsgf(Mutation != EActionEventViewMutation::Interactive, TEXT("FScopedActionEdit must commit; open it as Value or Structural and fire Interactive through OnMutated.")))
		{
			Mutation = EActionEventViewMutation::Value;
		}

		if (Context.bIsReadOnly)
		{
			return;
		}

		USubsonicEventCollection* Collection = Context.Collection.Get();
		if (!Collection || !Collection->GetMutableDefinition().FindMutableAction(Context.ActionHandle))
		{
			return;
		}

		Transaction = MakeUnique<FScopedTransaction>(Description);
		Collection->Modify();
	}

	FScopedActionEdit::~FScopedActionEdit()
	{
		if (Transaction.IsValid())
		{
			Context.OnMutated.ExecuteIfBound(Context.ActionHandle, Mutation);
		}
	}

	bool FScopedActionEdit::IsValid() const
	{
		return Transaction.IsValid();
	}

	Core::FSubsonicEventActionBase* FScopedActionEdit::GetMutableActionBase(const UScriptStruct& ActionStruct)
	{
		if (!Transaction.IsValid())
		{
			return nullptr;
		}

		USubsonicEventCollection* Collection = Context.Collection.Get();
		if (!Collection)
		{
			return nullptr;
		}

		Core::FSubsonicEventActionDefinition* Definition = Collection->GetMutableDefinition().FindMutableAction(Context.ActionHandle);
		if (!Definition)
		{
			return nullptr;
		}

		const UScriptStruct* Struct = Definition->GetAction().GetScriptStruct();
		if (!Struct || !Struct->IsChildOf(&ActionStruct))
		{
			return nullptr;
		}

		return Definition->GetMutableActionBase();
	}

	FReply ISubsonicActionEventViewCustomization::AcceptRowDrop(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context)
	{
		return FReply::Unhandled();
	}

	TSharedRef<SWidget> ISubsonicActionEventViewCustomization::BuildCollapsedSummary(const FActionEventViewContext& Context)
	{
		return SNullWidget::NullWidget;
	}

	TSharedRef<SWidget> ISubsonicActionEventViewCustomization::BuildRowPrefix(const FActionEventViewContext& Context)
	{
		return SNullWidget::NullWidget;
	}

	TSharedRef<SWidget> ISubsonicActionEventViewCustomization::BuildRowExtension(const FActionEventViewContext& Context)
	{
		return SNullWidget::NullWidget;
	}

	TOptional<EItemDropZone> ISubsonicActionEventViewCustomization::CanAcceptRowDrop(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context) const
	{
		return { };
	}

	FText ISubsonicActionEventViewCustomization::GetRowDropRefusal(const FDragDropEvent& DragDropEvent, const FActionEventViewContext& Context) const
	{
		return FText::GetEmpty();
	}

	bool ISubsonicActionEventViewCustomization::HasBody(const FActionEventViewContext& Context) const
	{
		return true;
	}

	bool ISubsonicActionEventViewCustomization::ShowsDisplayInfo(const FActionEventViewContext& Context) const
	{
		return true;
	}

	bool ISubsonicActionEventViewCustomization::IsAvailable(const FActionEventViewContext& Context) const
	{
		return true;
	}

	bool ISubsonicActionEventViewCustomization::IsBodyExpandedByDefault(const FActionEventViewContext& Context) const
	{
		return true;
	}

	FSubsonicActionEventViewRegistry& FSubsonicActionEventViewRegistry::Get()
	{
		static FSubsonicActionEventViewRegistry Registry;
		return Registry;
	}

	TSharedPtr<ISubsonicActionEventViewCustomization> FSubsonicActionEventViewRegistry::MakeCustomization(const UScriptStruct* ActionStruct) const
	{
		for (const UStruct* Struct = ActionStruct; Struct; Struct = Struct->GetSuperStruct())
		{
			if (const FOnMakeActionEventViewCustomization* Factory = Factories.Find(Struct->GetFName()))
			{
				if (Factory->IsBound())
				{
					return Factory->Execute();
				}
			}
		}

		return nullptr;
	}

	void FSubsonicActionEventViewRegistry::Register(const UScriptStruct& ActionStruct, FOnMakeActionEventViewCustomization Factory)
	{
		Factories.Add(ActionStruct.GetFName(), MoveTemp(Factory));
	}

	void FSubsonicActionEventViewRegistry::Unregister(const UScriptStruct& ActionStruct)
	{
		Factories.Remove(ActionStruct.GetFName());
	}
} // namespace UE::Subsonic::Editor
