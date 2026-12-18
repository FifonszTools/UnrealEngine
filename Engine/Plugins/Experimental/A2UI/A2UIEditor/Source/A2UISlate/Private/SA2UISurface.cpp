// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SA2UISurface.h"

#include "A2UICatalog.h"
#include "A2UIDataModel.h"
#include "Containers/Set.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/CString.h"
#include "Widgets/Input/SEditableText.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::A2UI
{

void SA2UISurface::Construct(const FArguments& InArgs)
{
	Catalog = InArgs._Catalog;
	OnAction = InArgs._OnAction;
	Model = MakeShared<FA2UIDataModel>(MakeShared<FJsonObject>());

	ChildSlot
	[
		SAssignNew(Content, SBox)
	];
}

void SA2UISurface::SetSurface(const TArray<TSharedPtr<FJsonValue>>& Components, const TSharedRef<FJsonObject>& DataModel)
{
	ComponentsById.Reset();
	for (const TSharedPtr<FJsonValue>& ComponentValue : Components)
	{
		const TSharedPtr<FJsonObject>* Component = nullptr;
		FString Id;
		if (ComponentValue.IsValid() && ComponentValue->TryGetObject(Component) && (*Component)->TryGetStringField(TEXT("id"), Id))
		{
			ComponentsById.Add(Id, *Component);
		}
	}

	Model->SetRoot(DataModel);
	ReapplyClientValues();
	ExpandedStates.Reset();
	Units.Reset();
	Rebuild();
}

void SA2UISurface::SetDataModel(const TSharedRef<FJsonObject>& DataModel)
{
	Model->SetRoot(DataModel);
	ReapplyClientValues();
	UpdateUnits();
}

void SA2UISurface::SetRootComponentId(const FString& ComponentId, bool bFallBackToRoot)
{
	RootComponentId = ComponentId;
	bRootFallback = bFallBackToRoot;
}

void SA2UISurface::Rebuild()
{
	DirtyUnits.Reset();
	RebuildRoot(false);
}

bool SA2UISurface::IsUnitStale(const FUnit& Unit) const
{
	for (const TPair<FString, TSharedPtr<FJsonValue>>& Read : Unit.Reads)
	{
		const TSharedPtr<FJsonValue> Current = Model->Resolve(Read.Key);
		if (Current.IsValid() != Read.Value.IsValid() || (Current.IsValid() && !FJsonValue::CompareEqual(*Current, *Read.Value)))
		{
			return true;
		}
	}

	for (const FTemplateRecord& Template : Unit.Templates)
	{
		TArray<FString> Scopes;
		Model->GetItemScopes(Template.ArrayPath, Template.KeyField, Scopes);
		if (Scopes != Template.Scopes)
		{
			return true;
		}
	}
	return false;
}

int32 SA2UISurface::GetUnitDepth(const FString& Key) const
{
	int32 Depth = 0;
	for (const FUnit* Unit = Units.Find(Key); Unit != nullptr && !Unit->ParentKey.IsEmpty(); Unit = Units.Find(Unit->ParentKey))
	{
		++Depth;
	}
	return Depth;
}

void SA2UISurface::UpdateUnits()
{
	DirtyUnits.Reset();
	for (const TPair<FString, FUnit>& Pair : Units)
	{
		if (IsUnitStale(Pair.Value))
		{
			DirtyUnits.Add(Pair.Key);
		}
	}
	if (DirtyUnits.IsEmpty())
	{
		return;
	}

	if (IsEditing())
	{
		DirtyUnits.Reset();
		bRebuildPending = true;
		SetCanTick(true);
		return;
	}

	FreshUnits.Reset();
	if (DirtyUnits.Contains(FString()))
	{
		RebuildRoot(true);
	}

	TArray<FString> Pending = DirtyUnits.Array();
	Pending.Sort([this](const FString& Left, const FString& Right)
	{
		return GetUnitDepth(Left) < GetUnitDepth(Right);
	});
	for (const FString& Key : Pending)
	{
		if (!Key.IsEmpty() && Units.Contains(Key) && !FreshUnits.Contains(Key))
		{
			RebuildUnit(Key);
		}
	}
	DirtyUnits.Reset();
	FreshUnits.Reset();
}

// A layout that lacks the requested root, such as one an agent published, falls back to its whole root.
void SA2UISurface::RebuildRoot(bool bReuseRows)
{
	bRebuildPending = false;
	ReusableUnits.Reset();
	if (bReuseRows)
	{
		for (TPair<FString, FUnit>& Pair : Units)
		{
			if (!Pair.Key.IsEmpty())
			{
				ReusableUnits.Add(Pair.Key, MoveTemp(Pair.Value));
			}
		}
	}
	Units.Reset();
	Shortcuts.RemoveAll([bReuseRows](const FShortcut& Shortcut)
	{
		return !bReuseRows || Shortcut.UnitKey.IsEmpty();
	});
	Units.Add(FString());

	const FString BuiltRoot = ComponentsById.Contains(RootComponentId) || !bRootFallback ? RootComponentId : FString(TEXT("root"));
	UnitStack.Reset();
	UnitStack.Add(FString());
	bBuilding = true;
	const TSharedRef<SWidget> Root = ComponentsById.Contains(BuiltRoot) ? BuildComponent(BuiltRoot, FString()) : SNullWidget::NullWidget;
	bBuilding = false;
	UnitStack.Reset();
	Units.FindChecked(FString()).Content = Root;
	ReusableUnits.Reset();
	PruneShortcuts();
	Content->SetContent(Root);
	SetCanTick(bRebuildPending || !LazyComponents.IsEmpty());
}

void SA2UISurface::RebuildUnit(const FString& Key)
{
	const FUnit* Old = Units.Find(Key);
	if (Old == nullptr)
	{
		return;
	}

	const FString ComponentId = Old->ComponentId;
	const FString ScopePath = Old->ScopePath;
	const FString ParentKey = Old->ParentKey;
	const TWeakPtr<SBox> Host = Old->Host;

	TSet<FString> Descendants;
	Descendants.Add(Key);
	for (bool bGrew = true; bGrew;)
	{
		bGrew = false;
		for (const TPair<FString, FUnit>& Pair : Units)
		{
			if (!Descendants.Contains(Pair.Key) && Descendants.Contains(Pair.Value.ParentKey))
			{
				Descendants.Add(Pair.Key);
				bGrew = true;
			}
		}
	}

	ReusableUnits.Reset();
	for (const FString& Descendant : Descendants)
	{
		if (Descendant != Key)
		{
			ReusableUnits.Add(Descendant, MoveTemp(Units.FindChecked(Descendant)));
		}
		Units.Remove(Descendant);
	}
	Shortcuts.RemoveAll([&Key](const FShortcut& Shortcut)
	{
		return Shortcut.UnitKey == Key;
	});

	FUnit& Unit = Units.Add(Key);
	Unit.ComponentId = ComponentId;
	Unit.ScopePath = ScopePath;
	Unit.ParentKey = ParentKey;
	FreshUnits.Add(Key);

	UnitStack.Reset();
	UnitStack.Add(Key);
	bBuilding = true;
	const TSharedRef<SWidget> Built = BuildComponent(ComponentId, ScopePath);
	bBuilding = false;
	UnitStack.Reset();

	FUnit& Rebuilt = Units.FindChecked(Key);
	Rebuilt.Content = Built;
	Rebuilt.Host = Host;
	if (const TSharedPtr<SBox> PinnedHost = Host.Pin())
	{
		PinnedHost->SetContent(Built);
	}
	ReusableUnits.Reset();
	PruneShortcuts();
}

void SA2UISurface::PruneShortcuts()
{
	Shortcuts.RemoveAll([this](const FShortcut& Shortcut)
	{
		return !Units.Contains(Shortcut.UnitKey);
	});
}

void SA2UISurface::MoveReusableDescendants(const FString& Key)
{
	TSet<FString> Moved;
	Moved.Add(Key);
	for (bool bGrew = true; bGrew;)
	{
		bGrew = false;
		for (auto It = ReusableUnits.CreateIterator(); It; ++It)
		{
			if (Moved.Contains(It.Value().ParentKey))
			{
				Moved.Add(It.Key());
				Units.Add(It.Key(), MoveTemp(It.Value()));
				It.RemoveCurrent();
				bGrew = true;
			}
		}
	}
}

TSharedRef<SWidget> SA2UISurface::BuildTemplateItem(const FString& ComponentId, const FString& ScopePath)
{
	const FString Key = ComponentId + TEXT("@") + ScopePath;
	if (Units.Contains(Key))
	{
		return BuildComponent(ComponentId, ScopePath);
	}

	const FString ParentKey = UnitStack.IsEmpty() ? FString() : UnitStack.Last();
	FUnit* Reusable = DirtyUnits.Contains(Key) ? nullptr : ReusableUnits.Find(Key);
	if (Reusable != nullptr && Reusable->Content.IsValid())
	{
		FUnit Unit = MoveTemp(*Reusable);
		ReusableUnits.Remove(Key);
		if (const TSharedPtr<SBox> OldHost = Unit.Host.Pin())
		{
			OldHost->SetContent(SNullWidget::NullWidget);
		}

		const TSharedRef<SBox> Host = SNew(SBox)[Unit.Content.ToSharedRef()];
		Unit.Host = Host;
		Unit.ParentKey = ParentKey;
		Units.Add(Key, MoveTemp(Unit));
		MoveReusableDescendants(Key);
		return Host;
	}

	Shortcuts.RemoveAll([&Key](const FShortcut& Shortcut)
	{
		return Shortcut.UnitKey == Key;
	});
	FUnit& Unit = Units.Add(Key);
	Unit.ComponentId = ComponentId;
	Unit.ScopePath = ScopePath;
	Unit.ParentKey = ParentKey;
	FreshUnits.Add(Key);

	UnitStack.Add(Key);
	const TSharedRef<SWidget> Built = BuildComponent(ComponentId, ScopePath);
	UnitStack.Pop();

	const TSharedRef<SBox> Host = SNew(SBox)[Built];
	FUnit& BuiltUnit = Units.FindChecked(Key);
	BuiltUnit.Content = Built;
	BuiltUnit.Host = Host;
	return Host;
}

SA2UISurface::FUnit* SA2UISurface::GetCurrentUnit()
{
	return Units.Find(UnitStack.IsEmpty() ? FString() : UnitStack.Last());
}

bool SA2UISurface::IsEditing() const
{
	if (ExternalEditCount > 0)
	{
		return true;
	}

	if (!FSlateApplication::IsInitialized() || !FSlateApplication::Get().HasFocusedDescendants(SharedThis(this)))
	{
		return false;
	}

	const TSharedPtr<SWidget> Focused = FSlateApplication::Get().GetKeyboardFocusedWidget();
	if (!Focused.IsValid())
	{
		return false;
	}
	if (Focused->GetType() == TEXT("SEditableText"))
	{
		return !StaticCastSharedPtr<SEditableText>(Focused)->IsTextReadOnly();
	}
	if (Focused->GetType() == TEXT("SMultiLineEditableText"))
	{
		return !StaticCastSharedPtr<SMultiLineEditableText>(Focused)->IsTextReadOnly();
	}
	return false;
}

void SA2UISurface::BeginExternalEdit()
{
	++ExternalEditCount;
}

void SA2UISurface::EndExternalEdit()
{
	if (!ensure(ExternalEditCount > 0))
	{
		return;
	}

	--ExternalEditCount;
	if (ExternalEditCount == 0 && bRebuildPending)
	{
		SetCanTick(true);
	}
}

TSharedRef<FA2UIDataModel> SA2UISurface::GetModel() const
{
	return Model.ToSharedRef();
}

// Under /ui the model is the renderer's own: a filter or a toggle the user typed outlives the next refresh,
// which otherwise replaces the whole model with the editor's seeded defaults.
bool SA2UISurface::SetModelValue(const FString& AbsolutePath, const TSharedPtr<FJsonValue>& Value)
{
	if (!Model->Set(AbsolutePath, Value))
	{
		return false;
	}
	if (AbsolutePath.StartsWith(TEXT("/ui/")))
	{
		ClientValues.Add(AbsolutePath, Value);
	}

	if (!bBuilding)
	{
		bRebuildPending = true;
		SetCanTick(true);
	}
	return true;
}

void SA2UISurface::ResetClientValues()
{
	ClientValues.Reset();
}

void SA2UISurface::ReapplyClientValues()
{
	for (const TPair<FString, TSharedPtr<FJsonValue>>& ClientValue : ClientValues)
	{
		Model->Set(ClientValue.Key, ClientValue.Value);
	}
}

TSharedPtr<SWidget> SA2UISurface::FindBuiltWidget(const FString& ComponentId, const FString& ScopePath) const
{
	for (const TPair<FString, FUnit>& Pair : Units)
	{
		for (const FBuiltComponent& Built : Pair.Value.Built)
		{
			if (Built.Id == ComponentId && Built.ScopePath == ScopePath)
			{
				if (const TSharedPtr<SWidget> Widget = Built.Widget.Pin())
				{
					return Widget;
				}
			}
		}
	}

	return nullptr;
}

bool SA2UISurface::IsBuiltStale(const FString& ComponentId, const FString& ScopePath) const
{
	for (const TPair<FString, FUnit>& Pair : Units)
	{
		const bool bBuiltHere = Pair.Value.Built.ContainsByPredicate([&ComponentId, &ScopePath](const FBuiltComponent& Built)
		{
			return Built.Id == ComponentId && Built.ScopePath == ScopePath;
		});
		if (bBuiltHere)
		{
			return IsUnitStale(Pair.Value);
		}
	}
	return true;
}

TSharedPtr<FJsonObject> SA2UISurface::FindComponent(const FString& ComponentId) const
{
	const TSharedPtr<FJsonObject>* Component = ComponentsById.Find(ComponentId);
	return Component ? *Component : nullptr;
}

TSharedRef<SWidget> SA2UISurface::BuildComponent(const FString& ComponentId, const FString& ScopePath)
{
	const TSharedPtr<FJsonObject> Component = FindComponent(ComponentId);
	if (!Component.IsValid() || !Catalog.IsValid())
	{
		return SNew(STextBlock).Text(FText::FromString(FString::Printf(TEXT("Missing component '%s'"), *ComponentId)));
	}

	const FString BuildKey = ComponentId + TEXT("@") + ScopePath;
	bool bAlreadyBuilding = false;
	ComponentsBeingBuilt.Add(BuildKey, &bAlreadyBuilding);
	if (bAlreadyBuilding)
	{
		return SNew(STextBlock).Text(FText::FromString(FString::Printf(TEXT("Component '%s' contains itself"), *ComponentId)));
	}

	const TSharedRef<SWidget> Widget = Catalog->Build(FA2UIBuildContext{ Component.ToSharedRef(), ScopePath, Model.ToSharedRef(), *this });
	ComponentsBeingBuilt.Remove(BuildKey);
	if (FUnit* Unit = GetCurrentUnit())
	{
		Unit->Built.Add(FBuiltComponent{ ComponentId, Component->GetStringField(TEXT("component")), ScopePath, Widget });
	}
	return Widget;
}

void SA2UISurface::RecordTemplate(const FString& ArrayPath, const FString& KeyField, TArray<FString>& OutScopes)
{
	Model->GetItemScopes(ArrayPath, KeyField, OutScopes);
	if (FUnit* Unit = bBuilding ? GetCurrentUnit() : nullptr)
	{
		Unit->Templates.Add(FTemplateRecord{ ArrayPath, KeyField, OutScopes });
	}
}

void SA2UISurface::RecordBuildRead(const FString& AbsolutePath, const TSharedPtr<FJsonValue>& Value)
{
	if (FUnit* Unit = bBuilding ? GetCurrentUnit() : nullptr)
	{
		// FA2UIDataModel::Set writes into objects and arrays in place, so keeping the shared value would always compare equal.
		const bool bIsContainer = Value.IsValid() && (Value->Type == EJson::Object || Value->Type == EJson::Array);
		Unit->Reads.Add(AbsolutePath, bIsContainer ? FJsonValue::Duplicate(Value) : Value);
	}
}

// A nested object that is neither a binding nor a call is resolved field by field, so a context can group values, such as a new row's {hole: value}.
void SA2UISurface::ResolveContextObject(const FJsonObject& Template, const FString& ScopePath, FJsonObject& OutContext) const
{
	for (const auto& Entry : Template.Values)
	{
		const TSharedPtr<FJsonObject>* Nested = nullptr;
		TSharedPtr<FJsonValue> Resolved;
		if (!FA2UIDataModel::IsDynamic(Entry.Value) && Entry.Value.IsValid() && Entry.Value->TryGetObject(Nested))
		{
			const TSharedRef<FJsonObject> NestedContext = MakeShared<FJsonObject>();
			ResolveContextObject(**Nested, ScopePath, *NestedContext);
			Resolved = MakeShared<FJsonValueObject>(NestedContext);
		}
		else
		{
			Resolved = Model->ResolveProperty(Entry.Value, ScopePath);
		}
		if (Resolved.IsValid())
		{
			OutContext.SetField(FString(Entry.Key), Resolved);
		}
	}
}

void SA2UISurface::DispatchAction(const TSharedPtr<FJsonValue>& Action, const FString& ScopePath)
{
	DispatchAction(Action, ScopePath, TMap<FString, TSharedPtr<FJsonValue>>());
}

void SA2UISurface::DispatchAction(const TSharedPtr<FJsonValue>& Action, const FString& ScopePath, const TMap<FString, TSharedPtr<FJsonValue>>& Extra)
{
	const TSharedPtr<FJsonObject>* ActionObject = nullptr;
	const TSharedPtr<FJsonObject>* Event = nullptr;
	FString Name;
	if (!Action.IsValid() || !Action->TryGetObject(ActionObject) || !(*ActionObject)->TryGetObjectField(TEXT("event"), Event) || !(*Event)->TryGetStringField(TEXT("name"), Name))
	{
		return;
	}

	const TSharedRef<FJsonObject> Context = MakeShared<FJsonObject>();
	const TSharedPtr<FJsonObject>* ContextTemplate = nullptr;
	if ((*Event)->TryGetObjectField(TEXT("context"), ContextTemplate))
	{
		ResolveContextObject(**ContextTemplate, ScopePath, *Context);
	}

	for (const TPair<FString, TSharedPtr<FJsonValue>>& Entry : Extra)
	{
		Context->SetField(Entry.Key, Entry.Value);
	}

	OnAction.ExecuteIfBound(Name, Context);
}

TSharedRef<FJsonObject> SA2UISurface::ResolveContext(const FJsonObject& Template, const FString& ScopePath) const
{
	const TSharedRef<FJsonObject> Context = MakeShared<FJsonObject>();
	ResolveContextObject(Template, ScopePath, *Context);
	return Context;
}

bool& SA2UISurface::FindOrAddExpandedState(const FString& ComponentId, const FString& ScopePath, bool bDefault)
{
	return ExpandedStates.FindOrAdd(ComponentId + TEXT("@") + ScopePath, bDefault);
}

TArray<SA2UISurface::FBuiltComponent> SA2UISurface::GetBuiltComponents() const
{
	TArray<FBuiltComponent> BuiltComponents;
	for (const TPair<FString, FUnit>& Pair : Units)
	{
		BuiltComponents.Append(Pair.Value.Built);
	}
	return BuiltComponents;
}

bool SA2UISurface::TriggerAction(const FString& ComponentId, const FString& ScopePath, const TCHAR* Property)
{
	const TSharedPtr<FJsonObject> Component = FindComponent(ComponentId);
	if (!Component.IsValid())
	{
		return false;
	}

	TSharedPtr<FJsonValue> Value = MakeShared<FJsonValueObject>(Component);
	TArray<FString> Segments;
	FString(Property).ParseIntoArray(Segments, TEXT("/"), true);
	for (const FString& Segment : Segments)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
		if (Value.IsValid() && Value->TryGetObject(Object))
		{
			Value = (*Object)->TryGetField(Segment);
		}
		else if (Value.IsValid() && Value->TryGetArray(Array) && Segment.IsNumeric() && Array->IsValidIndex(FCString::Atoi(*Segment)))
		{
			Value = (*Array)[FCString::Atoi(*Segment)];
		}
		else
		{
			return false;
		}
	}
	if (!Value.IsValid())
	{
		return false;
	}

	DispatchAction(Value, ScopePath);
	return true;
}

void SA2UISurface::RegisterLazy(const TSharedRef<SBox>& Box, const TAttribute<bool>& Visible, const TSharedRef<FJsonObject>& Component, const FString& ScopePath)
{
	LazyComponents.Add(FLazyComponent{ Box, Visible, Component, ScopePath, UnitStack.IsEmpty() ? FString() : UnitStack.Last() });
	SetCanTick(true);
}

void SA2UISurface::RegisterShortcut(const FInputChord& Chord, const TSharedRef<FJsonObject>& Component, const FString& ScopePath)
{
	Shortcuts.Add(FShortcut{ Chord, Component, ScopePath, UnitStack.IsEmpty() ? FString() : UnitStack.Last() });
}

bool SA2UISurface::SupportsKeyboardFocus() const
{
	return true;
}

FReply SA2UISurface::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	const FInputChord Pressed(InKeyEvent.GetKey(), InKeyEvent.IsShiftDown(), InKeyEvent.IsControlDown(), InKeyEvent.IsAltDown(), InKeyEvent.IsCommandDown());
	for (const FShortcut& Shortcut : Shortcuts)
	{
		const FA2UIBuildContext ShortcutContext{ Shortcut.Component, Shortcut.ScopePath, Model.ToSharedRef(), *this };
		if (Shortcut.Chord == Pressed && ShortcutContext.GetBool(TEXT("enabled"), true))
		{
			return RunClickAction(ShortcutContext);
		}
	}
	return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
}

FReply SA2UISurface::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
}

void SA2UISurface::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
	if (bRebuildPending && !IsEditing())
	{
		bRebuildPending = false;
		UpdateUnits();
	}

	for (int32 Index = LazyComponents.Num() - 1; Index >= 0; --Index)
	{
		const FLazyComponent Lazy = LazyComponents[Index];
		const TSharedPtr<SBox> Box = Lazy.Box.Pin();
		if (Box.IsValid() && !Lazy.Visible.Get())
		{
			continue;
		}

		LazyComponents.RemoveAt(Index);
		if (Box.IsValid() && Catalog.IsValid())
		{
			UnitStack.Reset();
			UnitStack.Add(Units.Contains(Lazy.UnitKey) ? Lazy.UnitKey : FString());
			bBuilding = true;
			Box->SetContent(Catalog->BuildContent(FA2UIBuildContext{ Lazy.Component, Lazy.ScopePath, Model.ToSharedRef(), *this }));
			bBuilding = false;
			UnitStack.Reset();
		}
	}
	SetCanTick(bRebuildPending || !LazyComponents.IsEmpty());
}

} // namespace UE::A2UI
