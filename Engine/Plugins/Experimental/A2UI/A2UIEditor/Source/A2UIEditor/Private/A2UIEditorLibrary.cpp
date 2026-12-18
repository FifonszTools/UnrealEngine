// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIEditorLibrary.h"
#include "A2UINavigation.h"

#include "A2UICatalog.h"
#include "A2UIClipboard.h"
#include "A2UIDataModel.h"
#include "A2UIPointerTestWindow.h"
#include "A2UIRowDrag.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "IA2UIEditorModule.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "Fonts/SlateFontInfo.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "HAL/Platform.h"
#include "Internationalization/Text.h"
#include "Math/Vector2D.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "SA2UIPickDialog.h"
#include "SA2UISurface.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Templates/ValueOrError.h"
#include "Types/SlateAttributeMetaData.h"
#include "UObject/Package.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "Widgets/SWidget.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::A2UI::Private
{

static TSharedPtr<FJsonObject> ParseJsonObject(const FString& Text)
{
	TSharedPtr<FJsonObject> Object;
	FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Object);
	return Object;
}

// Wrapped in an object so that a bare scalar parses too.
static TSharedPtr<FJsonValue> ParseJsonValue(const FString& Text)
{
	const TSharedPtr<FJsonObject> Wrapper = ParseJsonObject(FString::Printf(TEXT("{\"v\":%s}"), *Text));
	return Wrapper.IsValid() ? Wrapper->TryGetField(TEXT("v")) : nullptr;
}

static FString ToJsonText(const TSharedRef<FJsonObject>& Object)
{
	FString Text;
	FJsonSerializer::Serialize(Object, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text));
	return Text;
}

static FString ToJsonText(const TArray<TSharedPtr<FJsonValue>>& Array)
{
	FString Text;
	FJsonSerializer::Serialize(Array, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text));
	return Text;
}

static FString ToValueJsonText(const TSharedPtr<FJsonValue>& Value)
{
	const TSharedRef<FJsonObject> Wrapper = MakeShared<FJsonObject>();
	if (Value.IsValid())
	{
		Wrapper->SetField(TEXT("value"), Value);
	}
	return ToJsonText(Wrapper);
}

static FString DescribeMissingSurface(FName SurfaceId)
{
	return FString::Printf(TEXT("No surface '%s' is registered."), *SurfaceId.ToString());
}

} // namespace UE::A2UI::Private

FString UA2UIEditorLibrary::RunTool(const FString& ToolName, const FString& ParamsJson)
{
	const TSharedPtr<const UE::A2UI::FA2UIProtocolBridge> Bridge = UE::A2UI::GetProtocolBridge();
	return Bridge.IsValid() && Bridge->RunTool ? Bridge->RunTool(ToolName, ParamsJson) : FString();
}

FString UA2UIEditorLibrary::BuildDataModel(FName SurfaceId, const FString& Key, const FString& Message, FString& OutError)
{
	OutError.Reset();
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId);
	if (!Provider.IsValid())
	{
		OutError = UE::A2UI::Private::DescribeMissingSurface(SurfaceId);
		return FString();
	}

	const TValueOrError<TSharedRef<FJsonObject>, FString> DataModel = UE::A2UI::BuildSurfaceDataModel(*Provider, Key, Message);
	if (DataModel.HasError())
	{
		OutError = DataModel.GetError();
		return FString();
	}

	return UE::A2UI::Private::ToJsonText(DataModel.GetValue());
}

bool UA2UIEditorLibrary::RunAction(FName SurfaceId, const FString& Name, const FString& ContextJson, FString& OutMessage, FString& OutNewFieldName)
{
	OutMessage.Reset();
	OutNewFieldName.Reset();
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId);
	if (!Provider.IsValid())
	{
		OutMessage = UE::A2UI::Private::DescribeMissingSurface(SurfaceId);
		return false;
	}

	TSharedPtr<FJsonObject> Context = UE::A2UI::Private::ParseJsonObject(ContextJson);
	if (!Context.IsValid())
	{
		Context = MakeShared<FJsonObject>();
	}

	return UE::A2UI::RunSurfaceAction(*Provider, Name, *Context, OutMessage, OutNewFieldName);
}

bool UA2UIEditorLibrary::InvokeTab(FName TabId)
{
	return FGlobalTabmanager::Get()->TryInvokeTab(FTabId(TabId)).IsValid();
}

void UA2UIEditorLibrary::OpenSurface(FName SurfaceId, const FString& Key)
{
	if (IA2UIEditorModule::IsAvailable())
	{
		IA2UIEditorModule::Get().OpenSurface(SurfaceId, Key);
	}
}

bool UA2UIEditorLibrary::NavigateTo(const FString& Path)
{
	FString Error;
	if (UE::A2UI::NavigateTo(Path, Error))
	{
		return true;
	}
	UE_LOGF(LogA2UIEditor, Warning, "navigate_to: %ls", *Error);
	return false;
}

FString UA2UIEditorLibrary::PickFromList(const FString& Title, const FString& ItemsJson)
{
	TArray<UE::A2UI::FA2UIPickItem> Items;
	const TSharedPtr<FJsonValue> Parsed = UE::A2UI::Private::ParseJsonValue(ItemsJson);
	const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
	if (Parsed.IsValid() && Parsed->TryGetArray(Array))
	{
		for (const TSharedPtr<FJsonValue>& Value : *Array)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (Value.IsValid() && Value->TryGetObject(Object))
			{
				UE::A2UI::FA2UIPickItem& Item = Items.AddDefaulted_GetRef();
				(*Object)->TryGetStringField(TEXT("label"), Item.Label);
				(*Object)->TryGetStringField(TEXT("detail"), Item.Detail);
				if (!(*Object)->TryGetStringField(TEXT("value"), Item.Value))
				{
					Item.Value = Item.Label;
				}
			}
		}
	}
	return UE::A2UI::PickFromList(FText::FromString(Title), MoveTemp(Items));
}

FString UA2UIEditorLibrary::ResolveDataModelProperty(const FString& DataModelJson, const FString& PropertyJson)
{
	TSharedPtr<FJsonObject> Root = UE::A2UI::Private::ParseJsonObject(DataModelJson);
	if (!Root.IsValid())
	{
		Root = MakeShared<FJsonObject>();
	}

	const UE::A2UI::FA2UIDataModel Model(Root.ToSharedRef());
	return UE::A2UI::Private::ToValueJsonText(Model.ResolveProperty(UE::A2UI::Private::ParseJsonValue(PropertyJson), FString()));
}

FString UA2UIEditorLibrary::GetTemplateText(FName SurfaceId)
{
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId);
	return Provider.IsValid() ? UE::A2UI::GetTemplateText(*Provider) : FString();
}

FString UA2UIEditorLibrary::GetTemplateUri(FName SurfaceId)
{
	return UE::A2UI::GetTemplateUri(SurfaceId);
}

FString UA2UIEditorLibrary::GetAuthoringUri(FName SurfaceId)
{
	return UE::A2UI::GetAuthoringUri(SurfaceId);
}

FString UA2UIEditorLibrary::GetDataUri(FName SurfaceId)
{
	return UE::A2UI::GetDataUri(SurfaceId);
}

FString UA2UIEditorLibrary::GetSurfaceTemplateUri(FName SurfaceId, const FString& Key)
{
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId);
	return Provider.IsValid() ? UE::A2UI::GetSurfaceTemplateUri(*Provider, Key) : FString();
}

FString UA2UIEditorLibrary::GetSurfaceComponents(FName SurfaceId, const FString& Key)
{
	TArray<TSharedPtr<FJsonValue>> Components;
	if (const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId))
	{
		UE::A2UI::GetSurfaceComponents(*Provider, Key, Components);
	}

	return UE::A2UI::Private::ToJsonText(Components);
}

TArray<FString> UA2UIEditorLibrary::GetCustomValuePaths(FName SurfaceId, const FString& Key)
{
	TArray<FString> ValuePaths;
	if (const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId))
	{
		UE::A2UI::GetCustomValuePaths(*Provider, Key, ValuePaths);
	}

	return ValuePaths;
}

FString UA2UIEditorLibrary::SetCustomSurfaceComponents(FName SurfaceId, const FString& Key, const FString& ComponentsJson, const TArray<FString>& ValuePaths)
{
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId);
	if (!Provider.IsValid())
	{
		return UE::A2UI::Private::DescribeMissingSurface(SurfaceId);
	}

	const TSharedPtr<FJsonValue> Components = ComponentsJson.IsEmpty() ? nullptr : UE::A2UI::Private::ParseJsonValue(ComponentsJson);
	if (!ComponentsJson.IsEmpty() && !Components.IsValid())
	{
		return TEXT("components is not valid JSON");
	}

	return UE::A2UI::SetCustomSurfaceComponents(*Provider, Key, Components, ValuePaths);
}

void UA2UIEditorLibrary::LoadPersistedSurfaces(FName SurfaceId, const FString& Directory)
{
	if (const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId))
	{
		UE::A2UI::LoadPersistedSurfaces(*Provider, Directory);
	}
}

FString UA2UIEditorLibrary::GetPersistedSurfaceDirectory(FName SurfaceId)
{
	return UE::A2UI::GetPersistedSurfaceDirectory(SurfaceId);
}

FString UA2UIEditorLibrary::GetPersistedSurfaceFilename(const FString& Directory, const FString& Key)
{
	return UE::A2UI::GetPersistedSurfaceFilename(Directory, Key);
}

FString UA2UIEditorLibrary::GetDefaultLayoutFilename(FName SurfaceId)
{
	const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId);
	return Provider.IsValid() ? Provider->GetDefaultLayoutFilename() : FString();
}

void UA2UIEditorLibrary::ReloadDefaultLayout(FName SurfaceId)
{
	if (const TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider = UE::A2UI::FindSurfaceProvider(SurfaceId))
	{
		UE::A2UI::ReloadDefaultLayout(*Provider);
	}
}

int64 UA2UIEditorLibrary::GetRevision()
{
	return static_cast<int64>(UE::A2UI::GetModelRevision());
}

FString UA2UIEditorLibrary::GetLastActionTraceback(FName SurfaceId, const FString& Key)
{
	return UE::A2UI::GetLastActionTraceback(SurfaceId, Key);
}

int32 UA2UIEditorLibrary::GetDataModelBuildCount(FName SurfaceId, const FString& Key)
{
	return UE::A2UI::GetDataModelBuildCount(SurfaceId, Key);
}

bool UA2UIEditorLibrary::CanReadResource(const FString& Uri)
{
	const TSharedPtr<const UE::A2UI::FA2UIProtocolBridge> Bridge = UE::A2UI::GetProtocolBridge();
	return Bridge.IsValid() && Bridge->CanReadResource && Bridge->CanReadResource(Uri);
}

FString UA2UIEditorLibrary::ReadResource(const FString& Uri, FString& OutError)
{
	OutError.Reset();
	const TSharedPtr<const UE::A2UI::FA2UIProtocolBridge> Bridge = UE::A2UI::GetProtocolBridge();
	if (!Bridge.IsValid() || !Bridge->ReadResource)
	{
		OutError = TEXT("The A2UIEditorMCP plugin is not loaded.");
		return FString();
	}

	TValueOrError<FString, FString> Resource = Bridge->ReadResource(Uri);
	if (Resource.HasError())
	{
		OutError = Resource.StealError();
		return FString();
	}
	return Resource.StealValue();
}

bool UA2UIEditorLibrary::IsResourceListed(const FString& Uri)
{
	const TSharedPtr<const UE::A2UI::FA2UIProtocolBridge> Bridge = UE::A2UI::GetProtocolBridge();
	return Bridge.IsValid() && Bridge->IsResourceListed && Bridge->IsResourceListed(Uri);
}

FString UA2UIEditorLibrary::GetClipboardText()
{
	return UE::A2UI::PasteFromClipboard();
}

void UA2UIEditorLibrary::SetUseTestClipboard(bool bUseTestClipboard)
{
	if (bUseTestClipboard)
	{
		UE::A2UI::BeginTestClipboard();
	}
	else
	{
		UE::A2UI::EndTestClipboard();
	}
}

bool UA2UIEditorLibrary::IsSlateRunning()
{
	return FSlateApplication::IsInitialized();
}

void UA2UIEditorLibrary::ResetTransactions(const FString& Reason)
{
	if (GEditor != nullptr)
	{
		GEditor->ResetTransaction(FText::FromString(Reason));
	}
}

bool UA2UIEditorLibrary::Undo()
{
	return GEditor != nullptr && GEditor->UndoTransaction();
}

bool UA2UIEditorLibrary::Redo()
{
	return GEditor != nullptr && GEditor->RedoTransaction();
}

UA2UISurfaceHarness* UA2UISurfaceHarness::Create(FName SurfaceId)
{
	if (!FSlateApplication::IsInitialized())
	{
		return nullptr;
	}

	const TSharedRef<UE::A2UI::FA2UICatalog> Catalog = MakeShared<UE::A2UI::FA2UICatalog>();
	IA2UIEditorModule::Get().BuildSurfaceCatalog(*Catalog, UE::A2UI::FindSurfaceProvider(SurfaceId).Get());

	UA2UISurfaceHarness* Harness = NewObject<UA2UISurfaceHarness>(GetTransientPackage());
	Harness->Catalog = Catalog;
	Harness->Surface = SNew(UE::A2UI::SA2UISurface)
		.Catalog(Catalog)
		.OnAction_Lambda([WeakHarness = TWeakObjectPtr<UA2UISurfaceHarness>(Harness)](const FString& Name, const TSharedRef<FJsonObject>& Context)
		{
			if (UA2UISurfaceHarness* PinnedHarness = WeakHarness.Get())
			{
				PinnedHarness->LastActionName = Name;
				PinnedHarness->LastActionContext = Context;
			}
		});
	return Harness;
}

bool UA2UISurfaceHarness::HasComponentType(FName ComponentType) const
{
	return Catalog.IsValid() && Catalog->Contains(ComponentType);
}

bool UA2UISurfaceHarness::SetSurface(const FString& ComponentsJson, const FString& DataModelJson)
{
	const TSharedPtr<FJsonValue> Components = UE::A2UI::Private::ParseJsonValue(ComponentsJson);
	const TArray<TSharedPtr<FJsonValue>>* ComponentArray = nullptr;
	const TSharedPtr<FJsonObject> DataModel = UE::A2UI::Private::ParseJsonObject(DataModelJson);
	if (!Surface.IsValid() || !Components.IsValid() || !Components->TryGetArray(ComponentArray) || !DataModel.IsValid())
	{
		return false;
	}

	Surface->SetSurface(*ComponentArray, DataModel.ToSharedRef());
	return true;
}

bool UA2UISurfaceHarness::SetDataModel(const FString& DataModelJson)
{
	const TSharedPtr<FJsonObject> DataModel = UE::A2UI::Private::ParseJsonObject(DataModelJson);
	if (!Surface.IsValid() || !DataModel.IsValid())
	{
		return false;
	}

	Surface->SetDataModel(DataModel.ToSharedRef());
	return true;
}

int32 UA2UISurfaceHarness::CountBuilt(const FString& ComponentId) const
{
	if (!Surface.IsValid())
	{
		return 0;
	}

	int32 Count = 0;
	for (const UE::A2UI::SA2UISurface::FBuiltComponent& Built : Surface->GetBuiltComponents())
	{
		Count += Built.Id == ComponentId ? 1 : 0;
	}

	return Count;
}

TSharedPtr<SWidget> UA2UISurfaceHarness::FindBuiltWidget(const FString& ComponentId, const FString& ScopePath) const
{
	return Surface.IsValid() ? Surface->FindBuiltWidget(ComponentId, ScopePath) : nullptr;
}

int64 UA2UISurfaceHarness::FindBuilt(const FString& ComponentId, const FString& ScopePath)
{
	const TSharedPtr<SWidget> Widget = FindBuiltWidget(ComponentId, ScopePath);
	if (!Widget.IsValid())
	{
		return 0;
	}

	HandedOutWidgets.AddUnique(Widget);
	return static_cast<int64>(reinterpret_cast<UPTRINT>(Widget.Get()));
}

FString UA2UISurfaceHarness::GetBuiltWidgetType(const FString& ComponentId, const FString& ScopePath) const
{
	const TSharedPtr<SWidget> Widget = FindBuiltWidget(ComponentId, ScopePath);
	return Widget.IsValid() ? Widget->GetType().ToString() : FString();
}

bool UA2UISurfaceHarness::GetBuiltTextFont(const FString& ComponentId, const FString& ScopePath, FString& OutTypeface, float& OutSize) const
{
	const TSharedPtr<SWidget> Widget = FindBuiltWidget(ComponentId, ScopePath);
	if (!Widget.IsValid() || Widget->GetType() != TEXT("STextBlock"))
	{
		return false;
	}

	const FSlateFontInfo Font = StaticCastSharedPtr<STextBlock>(Widget)->GetFont();
	OutTypeface = Font.TypefaceFontName.ToString();
	OutSize = Font.Size;
	return true;
}

bool UA2UISurfaceHarness::IsBuiltVisible(const FString& ComponentId, const FString& ScopePath) const
{
	const TSharedPtr<SWidget> Widget = FindBuiltWidget(ComponentId, ScopePath);
	if (!Widget.IsValid())
	{
		return false;
	}

	// Bound attributes are only re-read during the widget's update pass, which nothing drives here.
	FSlateAttributeMetaData::UpdateAllAttributes(*Widget, FSlateAttributeMetaData::EInvalidationPermission::AllowInvalidation);
	return Widget->GetVisibility().IsVisible();
}

bool UA2UISurfaceHarness::SetModelValue(const FString& AbsolutePath, const FString& ValueJson)
{
	const TSharedPtr<FJsonValue> Value = UE::A2UI::Private::ParseJsonValue(ValueJson);
	return Surface.IsValid() && Value.IsValid() && Surface->GetModel()->Set(AbsolutePath, Value);
}

bool UA2UISurfaceHarness::SetClientValue(const FString& AbsolutePath, const FString& ValueJson)
{
	const TSharedPtr<FJsonValue> Value = UE::A2UI::Private::ParseJsonValue(ValueJson);
	return Surface.IsValid() && Value.IsValid() && Surface->SetModelValue(AbsolutePath, Value);
}

FString UA2UISurfaceHarness::ResolveModel(const FString& AbsolutePath) const
{
	return UE::A2UI::Private::ToValueJsonText(Surface.IsValid() ? Surface->GetModel()->Resolve(AbsolutePath) : nullptr);
}

bool UA2UISurfaceHarness::TriggerAction(const FString& ComponentId, const FString& ScopePath, const FString& Property)
{
	return Surface.IsValid() && Surface->TriggerAction(ComponentId, ScopePath, *Property);
}

FString UA2UISurfaceHarness::GetLastActionName() const
{
	return LastActionName;
}

FString UA2UISurfaceHarness::GetLastActionContext() const
{
	return LastActionContext.IsValid() ? UE::A2UI::Private::ToJsonText(LastActionContext.ToSharedRef()) : FString();
}

bool UA2UISurfaceHarness::DragBuilt(const FString& ComponentId, const FString& ScopePath, const FString& TargetComponentId, const FString& TargetScopePath, float TargetHeight, const FString& ScreenshotName)
{
	using UE::A2UI::FA2UIPointerTestWindow;

	LastActionName.Reset();
	LastActionContext.Reset();
	LastDragTooltip.Reset();
	bLastDropOffered = false;
	if (!Surface.IsValid())
	{
		return false;
	}

	if (!PointerWindow.IsValid())
	{
		PointerWindow = MakeShared<FA2UIPointerTestWindow>(Surface.ToSharedRef());
	}
	PointerWindow->Redraw();

	const TSharedPtr<SWidget> From = FindBuiltWidget(ComponentId, ScopePath);
	TSharedPtr<SWidget> Target = FindBuiltWidget(TargetComponentId, TargetScopePath);
	if (!From.IsValid() || !Target.IsValid())
	{
		return false;
	}
	for (TSharedPtr<SWidget> Parent = Target; Parent.IsValid(); Parent = Parent->GetParentWidget())
	{
		if (Parent->GetTypeAsString().StartsWith(TEXT("STableRow")))
		{
			Target = Parent;
			break;
		}
	}

	const bool bDragging = PointerWindow->PressAndPull(FA2UIPointerTestWindow::GetPoint(From.ToSharedRef()));
	PointerWindow->MoveTo(FA2UIPointerTestWindow::GetPoint(Target.ToSharedRef(), FVector2f(0.5f, TargetHeight)));
	LastDragTooltip = UE::A2UI::GetRowDragTooltip();
	bLastDropOffered = UE::A2UI::IsRowDropOffered();
	if (!ScreenshotName.IsEmpty())
	{
		PointerWindow->SaveScreenshot(ScreenshotName);
	}
	PointerWindow->Release();
	return bDragging;
}

FString UA2UISurfaceHarness::GetLastDragTooltip() const
{
	return LastDragTooltip;
}

bool UA2UISurfaceHarness::WasLastDropOffered() const
{
	return bLastDropOffered;
}
