// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SA2UISurfacePanel.h"

#include "A2UICatalog.h"
#include "A2UIDataModel.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "IA2UIEditorModule.h"
#include "JsonDomBuilder.h"
#include "SA2UISurface.h"
#include "Styling/AppStyle.h"
#include "Templates/ValueOrError.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"

namespace UE::A2UI
{

void SA2UISurfacePanel::Construct(const FArguments& InArgs)
{
	Provider = InArgs._Provider;
	checkf(Provider.IsValid(), TEXT("SA2UISurfacePanel needs a surface provider."));
	ComponentSource = InArgs._ComponentSource;
	OnKeyPicked = InArgs._OnKeyPicked;
	OnCloseRequested = InArgs._OnCloseRequested;
	Navigate = InArgs._Navigate;
	OnActionRan = InArgs._OnActionRan;
	Catalog = MakeShared<FA2UICatalog>();
	IA2UIEditorModule::Get().BuildSurfaceCatalog(*Catalog, Provider.Get());

	SAssignNew(Surface, SA2UISurface)
		.Catalog(Catalog)
		.OnAction(this, &SA2UISurfacePanel::RunAction);
	RootComponentId = InArgs._RootComponentId;
	bRootRequired = InArgs._bRootRequired;

	ChildSlot
	[
		SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("Brushes.Panel"))
			.Padding(0.0f)
		[
			SAssignNew(SurfaceHost, SBox)
		]
	];
	UpdateScrolling();

	LayoutChangedHandle = OnSurfaceLayoutChanged().AddSP(this, &SA2UISurfacePanel::HandleChanged);
	DataChangedHandle = OnSurfaceDataChanged().AddSP(this, &SA2UISurfacePanel::HandleChanged);
	if (ComponentSource.IsValid())
	{
		SourceChangedHandle = ComponentSource->OnChanged().AddSP(this, &SA2UISurfacePanel::HandleChanged);
	}

	if (!InArgs._RootComponentId.IsEmpty())
	{
		Surface->SetRootComponentId(InArgs._RootComponentId, !InArgs._bRootRequired);
	}
	bShowWithoutKey = InArgs._bShowWithoutKey;
	bShowActionHandledByHost = InArgs._bShowActionHandledByHost;

	if (!InArgs._Key.IsEmpty() || bShowWithoutKey)
	{
		ShowKey(InArgs._Key);
	}
}

SA2UISurfacePanel::~SA2UISurfacePanel()
{
	FTSTicker::GetCoreTicker().RemoveTicker(PendingActionHandle);
	FTSTicker::GetCoreTicker().RemoveTicker(PendingRefreshHandle);
	OnSurfaceLayoutChanged().Remove(LayoutChangedHandle);
	OnSurfaceDataChanged().Remove(DataChangedHandle);
	if (ComponentSource.IsValid())
	{
		ComponentSource->OnChanged().Remove(SourceChangedHandle);
	}
}

void SA2UISurfacePanel::ShowKey(const FString& Key)
{
	if (Key != ShownKey)
	{
		Surface->ResetClientValues();
	}
	ShownKey = Key;
	ShownTemplateUri.Reset();
	Refresh();
}

TSharedRef<SWidget> SA2UISurfacePanel::AsWidget()
{
	return AsShared();
}

const FString& SA2UISurfacePanel::GetShownKey() const
{
	return ShownKey;
}

TSharedPtr<const FJsonValue> SA2UISurfacePanel::FindModelValue(const FString& AbsolutePath) const
{
	return Surface->GetModel()->Resolve(AbsolutePath);
}

bool SA2UISurfacePanel::SetModelValue(const FString& AbsolutePath, const TSharedPtr<FJsonValue>& Value)
{
	return AbsolutePath.StartsWith(TEXT("/ui/")) && Surface->SetModelValue(AbsolutePath, Value);
}

TSharedRef<SA2UISurface> SA2UISurfacePanel::GetSurface() const
{
	return Surface.ToSharedRef();
}

void SA2UISurfacePanel::Refresh(const FString& Message, const FString& NewFieldName)
{
	FTSTicker::GetCoreTicker().RemoveTicker(PendingRefreshHandle);
	PendingRefreshHandle.Reset();

	if (ShownKey.IsEmpty() && !bShowWithoutKey)
	{
		return;
	}

	TValueOrError<TSharedRef<FJsonObject>, FString> DataModel = ShownKey.IsEmpty()
		? MakeError(FString())
		: BuildSurfaceDataModel(*Provider, ShownKey, Message, NewFieldName);
	if (DataModel.HasError())
	{
		FJsonDomBuilder::FObject Failed;
		Failed.Set(Provider->GetKeyField(), ShownKey);
		Failed.Set(TEXT("message"), DataModel.GetError());
		DataModel = MakeValue(Failed.AsJsonObject());
	}

	if (!NewFieldName.IsEmpty())
	{
		Surface->SetModelValue(Provider->GetNewFieldClientPath(), MakeShared<FJsonValueString>(NewFieldName));
	}

	const FString CurrentTemplateUri = ComponentSource.IsValid() ? ComponentSource->GetVersion() : GetSurfaceTemplateUri(*Provider, ShownKey);
	if (CurrentTemplateUri != ShownTemplateUri)
	{
		TArray<TSharedPtr<FJsonValue>> Components;
		if (ComponentSource.IsValid())
		{
			ComponentSource->GetComponents(Components);
		}
		else
		{
			GetSurfaceComponents(*Provider, ShownKey, Components);
		}
		Surface->SetSurface(Components, DataModel.GetValue());
		if (!RootComponentId.IsEmpty() && !bRootRequired && !Surface->FindComponent(RootComponentId).IsValid())
		{
			UE_LOGF(LogA2UIEditor, Log, "The layout of '%ls' for '%ls' has no component '%ls', so its root is drawn.", *Provider->GetSurfaceId().ToString(), *ShownKey, *RootComponentId);
		}
		UpdateScrolling();
		ShownTemplateUri = CurrentTemplateUri;
		return;
	}

	Surface->SetDataModel(DataModel.GetValue());
}

void SA2UISurfacePanel::RunAction(const FString& Name, const TSharedRef<FJsonObject>& Context)
{
	if (Name == ShowActionName)
	{
		FString PickedKey;
		if (Context->TryGetStringField(Provider->GetKeyField(), PickedKey) && !PickedKey.IsEmpty())
		{
			HandleKeyPicked(PickedKey);
		}
		return;
	}
	if (Name == CloseActionName)
	{
		OnCloseRequested.ExecuteIfBound();
		return;
	}
	// The action is on the shown key unless the layout names one: RunSurfaceAction reads the key from the context alone.
	const FString KeyField = Provider->GetKeyField();
	FString ContextKey;
	if (!ShownKey.IsEmpty() && !KeyField.IsEmpty() && (!Context->TryGetStringField(KeyField, ContextKey) || ContextKey.IsEmpty()))
	{
		const TSharedRef<FJsonObject> KeyedContext = MakeShared<FJsonObject>(*Context);
		KeyedContext->SetStringField(KeyField, ShownKey);
		PendingActions.Emplace(Name, KeyedContext);
	}
	else
	{
		PendingActions.Emplace(Name, Context);
	}
	if (PendingActionHandle.IsValid())
	{
		return;
	}

	// The panel is held until its actions have run. A host can drop it before then, when the click that queued an edit
	// also shows another subject, and while one runs, when the action removes the subject an embedding view is keyed by.
	PendingActionHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Panel = SharedThis(this)](float)
	{
		Panel->RunPendingActions();
		return false;
	}));
}

void SA2UISurfacePanel::RunPendingActions()
{
	PendingActionHandle.Reset();
	const TArray<TPair<FString, TSharedRef<FJsonObject>>> Actions = MoveTemp(PendingActions);
	PendingActions.Reset();
	for (const TPair<FString, TSharedRef<FJsonObject>>& Action : Actions)
	{
		FString Message;
		FString NewFieldName;
		bool bRan = false;
		{
			// A script the action runs navigates in this panel's context. The action runs synchronously, modal dialogs included.
			const FA2UINavigationScope NavigationScope(Navigate);
			bRan = RunSurfaceAction(*Provider, Action.Key, *Action.Value, Message, NewFieldName);
		}
		if (!bRan)
		{
			continue;
		}
		if (OnActionRan.IsBound())
		{
			OnActionRan.Execute(Message, NewFieldName);
		}
		else
		{
			Refresh(Message, NewFieldName);
		}
	}
}

// A root component that says scroll: false fills the panel instead of scrolling, for content that scrolls itself.
void SA2UISurfacePanel::UpdateScrolling()
{
	TSharedPtr<FJsonObject> Root = Surface->FindComponent(RootComponentId.IsEmpty() ? TEXT("root") : RootComponentId);
	if (!Root.IsValid() && !bRootRequired)
	{
		Root = Surface->FindComponent(TEXT("root"));
	}
	bool bScroll = true;
	if (Root.IsValid())
	{
		Root->TryGetBoolField(TEXT("scroll"), bScroll);
	}
	if (bScrolls.IsSet() && bScrolls.GetValue() == bScroll)
	{
		return;
	}

	bScrolls = bScroll;
	if (bScroll)
	{
		SurfaceHost->SetPadding(FMargin(0.0f));
		SurfaceHost->SetContent(SNew(SScrollBox) + SScrollBox::Slot().Padding(4.0f)[Surface.ToSharedRef()]);
	}
	else
	{
		SurfaceHost->SetPadding(FMargin(4.0f));
		SurfaceHost->SetContent(Surface.ToSharedRef());
	}
}

void SA2UISurfacePanel::RequestRefresh()
{
	if (PendingRefreshHandle.IsValid())
	{
		return;
	}

	PendingRefreshHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSPLambda(this, [this](float)
	{
		PendingRefreshHandle.Reset();
		Refresh();
		return false;
	}));
}

void SA2UISurfacePanel::HandleChanged()
{
	RequestRefresh();
}

void SA2UISurfacePanel::HandleKeyPicked(const FString& Key)
{
	if (!bShowActionHandledByHost)
	{
		ShowKey(Key);
	}
	OnKeyPicked.ExecuteIfBound(Key);
}

} // namespace UE::A2UI
