// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UISurfaces.h"
#include "A2UINavigation.h"

#include "A2UIClipboard.h"
#include "A2UIScriptBridge.h"
#include "A2UISurfaceProvider.h"
#include "Async/Async.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "IPythonScriptPlugin.h"
#include "Internationalization/Text.h"
#include "JsonDomBuilder.h"
#include "Misc/Base64.h"
#include "Misc/Char.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "PythonScriptTypes.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "Templates/UnrealTemplate.h"

DEFINE_LOG_CATEGORY(LogA2UIEditor);

namespace UE::A2UI
{

struct FCustomSurface
{
	FName SurfaceId;
	FString Key;
	FString Uri;
	FString TemplateText;
	TSharedPtr<FJsonValue> Components;
	TArray<FString> ValuePaths;
};

struct FDefaultLayout
{
	FString Uri;
	FString TemplateText;
	TArray<TSharedPtr<FJsonValue>> Components;
	TArray<FString> ValuePaths;
};

static TMap<FName, TSharedRef<IA2UISurfaceProvider>>& GetProviders()
{
	static TMap<FName, TSharedRef<IA2UISurfaceProvider>> Providers;
	return Providers;
}

static TMap<FString, FCustomSurface>& GetCustomSurfaces()
{
	static TMap<FString, FCustomSurface> CustomSurfaces;
	return CustomSurfaces;
}

static TMap<FName, FDefaultLayout>& GetDefaultLayouts()
{
	static TMap<FName, FDefaultLayout> DefaultLayouts;
	return DefaultLayouts;
}

struct FCachedDataModel
{
	FName SurfaceId;
	FString Key;
	uint64 Revision = 0;
	TSharedPtr<FJsonObject> DataModel;
	/** The key and the keys the provider said the model reads. */
	TSet<FString> Dependencies;
	bool bStale = false;
};

static TMap<FString, FCachedDataModel>& GetCachedDataModels()
{
	static TMap<FString, FCachedDataModel> CachedDataModels;
	return CachedDataModels;
}

FOnSurfaceProviderRegistered& OnSurfaceProviderRegistered()
{
	static FOnSurfaceProviderRegistered ProviderRegistered;
	return ProviderRegistered;
}

FOnSurfaceProviderUnregistered& OnSurfaceProviderUnregistered()
{
	static FOnSurfaceProviderUnregistered ProviderUnregistered;
	return ProviderUnregistered;
}

void RegisterSurfaceProvider(const TSharedRef<IA2UISurfaceProvider>& Provider)
{
	// A provider replacing one of the same id must not be served the models the other built.
	for (TPair<FString, FCachedDataModel>& Pair : GetCachedDataModels())
	{
		Pair.Value.bStale |= Pair.Value.SurfaceId == Provider->GetSurfaceId();
	}
	GetProviders().Add(Provider->GetSurfaceId(), Provider);
	OnSurfaceProviderRegistered().Broadcast(Provider);
}

void UnregisterSurfaceProvider(FName SurfaceId)
{
	if (GetProviders().Remove(SurfaceId) > 0)
	{
		GetDefaultLayouts().Remove(SurfaceId);
		for (TMap<FString, FCustomSurface>::TIterator It(GetCustomSurfaces()); It; ++It)
		{
			if (It->Value.SurfaceId == SurfaceId)
			{
				It.RemoveCurrent();
			}
		}
		for (TMap<FString, FCachedDataModel>::TIterator It(GetCachedDataModels()); It; ++It)
		{
			if (It->Value.SurfaceId == SurfaceId)
			{
				It.RemoveCurrent();
			}
		}
		OnSurfaceProviderUnregistered().Broadcast(SurfaceId);
	}
}

TSharedPtr<IA2UISurfaceProvider> FindSurfaceProvider(FName SurfaceId)
{
	if (const TSharedRef<IA2UISurfaceProvider>* Provider = GetProviders().Find(SurfaceId))
	{
		return *Provider;
	}
	return nullptr;
}

TArray<TSharedRef<IA2UISurfaceProvider>> GetSurfaceProviders()
{
	TArray<TSharedRef<IA2UISurfaceProvider>> Providers;
	GetProviders().GenerateValueArray(Providers);
	return Providers;
}

static uint64 ModelRevision = 1;

uint64 GetModelRevision()
{
	return ModelRevision;
}

void BumpModelRevision()
{
	++ModelRevision;
}

static void StaleCachedModels(TFunctionRef<bool(const FCachedDataModel&)> Predicate)
{
	for (TPair<FString, FCachedDataModel>& Pair : GetCachedDataModels())
	{
		if (Predicate(Pair.Value))
		{
			Pair.Value.bStale = true;
		}
	}
}

static void StaleSurfaceModels(FName SurfaceId)
{
	StaleCachedModels([SurfaceId](const FCachedDataModel& Cached) { return Cached.SurfaceId == SurfaceId; });
	BumpModelRevision();
}

static TMap<FString, int32>& GetBuildCounts()
{
	static TMap<FString, int32> BuildCounts;
	return BuildCounts;
}

FSimpleMulticastDelegate& OnSurfaceLayoutChanged()
{
	static FSimpleMulticastDelegate SurfaceLayoutChanged;
	return SurfaceLayoutChanged;
}

FSimpleMulticastDelegate& OnSurfaceDataChanged()
{
	static FSimpleMulticastDelegate SurfaceDataChanged;
	return SurfaceDataChanged;
}

void NotifySurfaceDataChanged()
{
	StaleCachedModels([](const FCachedDataModel&) { return true; });
	BumpModelRevision();
	OnSurfaceDataChanged().Broadcast();
}

void NotifyKeysChanged(const TArray<FString>& Keys)
{
	if (Keys.IsEmpty())
	{
		return;
	}
	StaleCachedModels([&Keys](const FCachedDataModel& Cached)
	{
		return Keys.ContainsByPredicate([&Cached](const FString& Key) { return Cached.Dependencies.Contains(Key); });
	});
	BumpModelRevision();
	OnSurfaceDataChanged().Broadcast();
}

static TMap<FString, FA2UINativeAction>& GetNativeActions()
{
	static TMap<FString, FA2UINativeAction> NativeActions;
	return NativeActions;
}

void RegisterNativeAction(const FString& Name, FA2UINativeAction Action)
{
	GetNativeActions().Add(Name, MoveTemp(Action));
}

void UnregisterNativeAction(const FString& Name)
{
	GetNativeActions().Remove(Name);
}

bool IsNativeAction(const FString& Name)
{
	return GetNativeActions().Contains(Name);
}

static TMap<FName, FA2UIActionScope>& GetActionScopes()
{
	static TMap<FName, FA2UIActionScope> ActionScopes;
	return ActionScopes;
}

void RegisterActionScope(FName ScopeId, FA2UIActionScope Scope)
{
	GetActionScopes().Add(ScopeId, MoveTemp(Scope));
}

void UnregisterActionScope(FName ScopeId)
{
	GetActionScopes().Remove(ScopeId);
}

const FA2UIActionScope* FindActionScope(FName ScopeId)
{
	return GetActionScopes().Find(ScopeId);
}

static TMap<FString, FString>& GetActionTracebacks()
{
	static TMap<FString, FString> Tracebacks;
	return Tracebacks;
}

static TSharedPtr<const FA2UIProtocolBridge>& GetProtocolBridgeStorage()
{
	static TSharedPtr<const FA2UIProtocolBridge> Bridge;
	return Bridge;
}

void SetProtocolBridge(TSharedPtr<const FA2UIProtocolBridge> Bridge)
{
	GetProtocolBridgeStorage() = MoveTemp(Bridge);
}

TSharedPtr<const FA2UIProtocolBridge> GetProtocolBridge()
{
	return GetProtocolBridgeStorage();
}

void IA2UISurfaceProvider::GetDependencies(const FString& Key, const FJsonObject& DataModel, TArray<FString>& OutKeys) const
{
	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (DataModel.TryGetArrayField(TEXT("dependsOn"), Values))
	{
		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			FString Dependency;
			if (Value.IsValid() && Value->TryGetString(Dependency) && !Dependency.IsEmpty())
			{
				OutKeys.Add(Dependency);
			}
		}
	}
}

FString GetTemplateUri(FName SurfaceId)
{
	return TEXT("a2ui://") + SurfaceId.ToString();
}

FString GetAuthoringUri(FName SurfaceId)
{
	return GetTemplateUri(SurfaceId) + TEXT("/authoring");
}

FString GetDataUri(FName SurfaceId)
{
	return GetTemplateUri(SurfaceId) + TEXT("/data");
}

FString GetPersistedSurfaceDirectory(FName SurfaceId)
{
	return FPaths::ProjectSavedDir() / TEXT("A2UIEditor") / TEXT("Layouts") / SurfaceId.ToString();
}

// Every character outside [A-Za-z0-9._-] is escaped, so two keys never share a file and a key cannot leave Directory.
FString GetPersistedSurfaceFilename(const FString& Directory, const FString& Key)
{
	FString Name;
	for (const TCHAR Character : Key.StartsWith(TEXT("/")) ? Key.RightChop(1) : Key)
	{
		if (FChar::IsAlnum(Character) || Character == TEXT('.') || Character == TEXT('_') || Character == TEXT('-'))
		{
			Name.AppendChar(Character);
		}
		else if (Character == TEXT('/'))
		{
			Name.AppendChar(TEXT('+'));
		}
		else
		{
			Name.Appendf(TEXT("%%%04X"), static_cast<uint32>(Character));
		}
	}
	return Directory / Name + TEXT(".json");
}

// "item" and "/item" share one template uri and one persisted file, so they are one layout.
static FString MakeCustomSurfaceKey(FName SurfaceId, const FString& Key)
{
	const TCHAR* const Separator = Key == DefaultLayoutTarget || Key.StartsWith(TEXT("/")) ? TEXT("") : TEXT("/");
	return FString::Printf(TEXT("%s|%s%s"), *SurfaceId.ToString(), Separator, *Key);
}

static const FCustomSurface* FindCustomSurface(FName SurfaceId, const FString& Key)
{
	const TMap<FString, FCustomSurface>& CustomSurfaces = GetCustomSurfaces();
	const FCustomSurface* Custom = CustomSurfaces.Find(MakeCustomSurfaceKey(SurfaceId, Key));
	return Custom ? Custom : CustomSurfaces.Find(MakeCustomSurfaceKey(SurfaceId, DefaultLayoutTarget));
}

static const FCustomSurface* FindExactCustomSurface(FName SurfaceId, const FString& Key)
{
	return GetCustomSurfaces().Find(MakeCustomSurfaceKey(SurfaceId, Key));
}

// A layout published for the key comes first, then the provider's own for the key, then one published for every key, then the default.
static bool FindProviderKeyLayout(const IA2UISurfaceProvider& Provider, const FString& Key, FA2UIKeyLayout& OutLayout)
{
	return Key != DefaultLayoutTarget && FindExactCustomSurface(Provider.GetSurfaceId(), Key) == nullptr && Provider.FindKeyLayout(Key, OutLayout);
}

static void WritePersistedSurface(const FCustomSurface& Custom)
{
	FJsonDomBuilder::FArray ValuePaths;
	for (const FString& ValuePath : Custom.ValuePaths)
	{
		ValuePaths.Add(ValuePath);
	}

	FJsonDomBuilder::FObject Layout;
	Layout.Set(TEXT("surfaceId"), Custom.SurfaceId.ToString());
	Layout.Set(TEXT("key"), Custom.Key);
	Layout.Set(TEXT("valuePaths"), ValuePaths);
	Layout.Set(TEXT("components"), Custom.Components);

	const FString Filename = GetPersistedSurfaceFilename(GetPersistedSurfaceDirectory(Custom.SurfaceId), Custom.Key);
	if (!FFileHelper::SaveStringToFile(Layout.ToString(), *Filename))
	{
		UE_LOGF(LogA2UIEditor, Warning, "The layout of '%ls' could not be written to '%ls'; it is kept for this session only.", *Custom.Key, *Filename);
	}
}

static void DeletePersistedSurface(FName SurfaceId, const FString& Key)
{
	const FString Filename = GetPersistedSurfaceFilename(GetPersistedSurfaceDirectory(SurfaceId), Key);
	IFileManager& FileManager = IFileManager::Get();
	if (FileManager.FileExists(*Filename))
	{
		FileManager.Delete(*Filename);
	}
}

static FString StripUriQuery(const FString& Uri)
{
	int32 QueryIndex = INDEX_NONE;
	return Uri.FindChar(TEXT('?'), QueryIndex) ? Uri.Left(QueryIndex) : Uri;
}

// A template builds its component once per item, a scope deeper each time, so a cycle through one ends with the data;
// those references go to OutTemplateReferences, the ones built in place to OutReferences.
static void CollectReferences(const FJsonObject& Component, TArray<FString>& OutReferences, TArray<FString>& OutTemplateReferences)
{
	const TArray<TSharedPtr<FJsonValue>>* Children = nullptr;
	if (Component.TryGetArrayField(TEXT("children"), Children))
	{
		for (const TSharedPtr<FJsonValue>& Child : *Children)
		{
			OutReferences.Add(Child.IsValid() ? Child->AsString() : FString());
		}
	}

	const TSharedPtr<FJsonObject>* ChildTemplate = nullptr;
	if (Component.TryGetObjectField(TEXT("children"), ChildTemplate))
	{
		FString TemplateId;
		(*ChildTemplate)->TryGetStringField(TEXT("componentId"), TemplateId);
		OutTemplateReferences.Add(TemplateId);
	}

	for (const TCHAR* Key : {TEXT("child"), TEXT("trigger"), TEXT("content"), TEXT("trailing"), TEXT("header"), TEXT("default")})
	{
		FString Reference;
		if (Component.TryGetStringField(Key, Reference))
		{
			OutReferences.Add(Reference);
		}
	}

	const TSharedPtr<FJsonObject>* Cases = nullptr;
	if (Component.TryGetObjectField(TEXT("cases"), Cases))
	{
		for (const auto& Case : (*Cases)->Values)
		{
			OutReferences.Add(Case.Value.IsValid() ? Case.Value->AsString() : FString());
		}
	}

	const auto CollectItemChildren = [&OutReferences](const FJsonObject& Owner)
	{
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		if (!Owner.TryGetArrayField(TEXT("items"), Items))
		{
			return;
		}
		for (const TSharedPtr<FJsonValue>& Item : *Items)
		{
			const TSharedPtr<FJsonObject>* ItemObject = nullptr;
			FString ItemChild;
			if (Item.IsValid() && Item->TryGetObject(ItemObject) && (*ItemObject)->TryGetStringField(TEXT("child"), ItemChild))
			{
				OutReferences.Add(ItemChild);
			}
		}
	};
	CollectItemChildren(Component);
	const TArray<TSharedPtr<FJsonValue>>* Menus = nullptr;
	if (Component.TryGetArrayField(TEXT("menus"), Menus))
	{
		for (const TSharedPtr<FJsonValue>& Menu : *Menus)
		{
			const TSharedPtr<FJsonObject>* MenuObject = nullptr;
			if (Menu.IsValid() && Menu->TryGetObject(MenuObject))
			{
				CollectItemChildren(**MenuObject);
			}
		}
	}

	const TArray<TSharedPtr<FJsonValue>>* Tabs = nullptr;
	if (Component.TryGetArrayField(TEXT("tabs"), Tabs))
	{
		for (const TSharedPtr<FJsonValue>& Tab : *Tabs)
		{
			const TSharedPtr<FJsonObject>* TabObject = nullptr;
			if (Tab.IsValid() && Tab->TryGetObject(TabObject))
			{
				// A tab naming a panel rather than a child draws what its host publishes under that id, so it references nothing here.
				FString TabChild;
				if ((*TabObject)->TryGetStringField(TEXT("child"), TabChild) || !(*TabObject)->HasField(TEXT("panel")))
				{
					OutReferences.Add(TabChild);
				}
			}
		}
	}
}

enum class EVisitState : uint8
{
	InProgress,
	Done,
};

static bool FindReferenceCycle(const FString& Id, const TMap<FString, TArray<FString>>& ReferencesById, TMap<FString, EVisitState>& VisitStates, TArray<FString>& OutPath)
{
	if (const EVisitState* State = VisitStates.Find(Id))
	{
		if (*State == EVisitState::InProgress)
		{
			OutPath.Add(Id);
			return true;
		}
		return false;
	}

	const TArray<FString>* References = ReferencesById.Find(Id);
	if (References == nullptr)
	{
		return false;
	}

	VisitStates.Add(Id, EVisitState::InProgress);
	OutPath.Add(Id);
	for (const FString& Reference : *References)
	{
		if (FindReferenceCycle(Reference, ReferencesById, VisitStates, OutPath))
		{
			return true;
		}
	}
	OutPath.Pop();
	VisitStates.Add(Id, EVisitState::Done);
	return false;
}

static FString ValidateComponents(const TArray<TSharedPtr<FJsonValue>>& Components)
{
	TArray<FString> Problems;
	TSet<FString> Ids;
	for (int32 Index = 0; Index < Components.Num(); ++Index)
	{
		const TSharedPtr<FJsonObject>* Component = nullptr;
		if (!Components[Index].IsValid() || !Components[Index]->TryGetObject(Component))
		{
			Problems.Add(FString::Printf(TEXT("components[%d] is not an object"), Index));
			continue;
		}

		FString Id;
		FString Type;
		if (!(*Component)->TryGetStringField(TEXT("id"), Id) || Id.IsEmpty())
		{
			Problems.Add(FString::Printf(TEXT("components[%d] has no id"), Index));
		}
		if (!(*Component)->TryGetStringField(TEXT("component"), Type) || Type.IsEmpty())
		{
			Problems.Add(FString::Printf(TEXT("components[%d] has no component type"), Index));
		}
		if (!Id.IsEmpty() && Ids.Contains(Id))
		{
			Problems.Add(FString::Printf(TEXT("id '%s' is used twice"), *Id));
		}
		Ids.Add(Id);
	}

	if (!Ids.Contains(TEXT("root")))
	{
		Problems.Add(TEXT("no component has id 'root'"));
	}

	TMap<FString, TArray<FString>> ReferencesById;
	for (const TSharedPtr<FJsonValue>& ComponentValue : Components)
	{
		const TSharedPtr<FJsonObject>* Component = nullptr;
		if (!ComponentValue.IsValid() || !ComponentValue->TryGetObject(Component))
		{
			continue;
		}

		FString Id;
		(*Component)->TryGetStringField(TEXT("id"), Id);
		TArray<FString> References;
		TArray<FString> TemplateReferences;
		CollectReferences(**Component, References, TemplateReferences);
		for (const TArray<FString>* ReferenceList : {&References, &TemplateReferences})
		{
			for (const FString& Reference : *ReferenceList)
			{
				if (!Ids.Contains(Reference))
				{
					Problems.Add(FString::Printf(TEXT("'%s' references undefined component '%s'"), *Id, *Reference));
				}
			}
		}
		ReferencesById.FindOrAdd(Id).Append(MoveTemp(References));
	}

	TMap<FString, EVisitState> VisitStates;
	TArray<FString> CyclePath;
	for (const TPair<FString, TArray<FString>>& Pair : ReferencesById)
	{
		if (FindReferenceCycle(Pair.Key, ReferencesById, VisitStates, CyclePath))
		{
			Problems.Add(FString::Printf(TEXT("components reference each other in a cycle: %s"), *FString::Join(CyclePath, TEXT(" -> "))));
			break;
		}
	}

	return FString::Join(Problems, TEXT("\n"));
}

static FString ValidateSurfaceComponents(const FString& Key, const TSharedPtr<FJsonValue>& Components)
{
	if (Key.IsEmpty())
	{
		return TEXT("key is empty");
	}

	const TArray<TSharedPtr<FJsonValue>>* ComponentArray = nullptr;
	if (!Components.IsValid() || !Components->TryGetArray(ComponentArray))
	{
		return TEXT("components must be an array of component objects");
	}

	return ValidateComponents(*ComponentArray);
}

static FString MakeTemplateText(FName SurfaceId, const TSharedPtr<FJsonValue>& Components)
{
	FJsonDomBuilder::FObject CreateSurface;
	CreateSurface.Set(TEXT("surfaceId"), SurfaceId.ToString());
	CreateSurface.Set(TEXT("catalogId"), CatalogId);

	FJsonDomBuilder::FObject CreateMessage;
	CreateMessage.Set(TEXT("version"), ProtocolVersion);
	CreateMessage.Set(TEXT("createSurface"), CreateSurface);

	FJsonDomBuilder::FObject UpdateComponents;
	UpdateComponents.Set(TEXT("surfaceId"), SurfaceId.ToString());
	UpdateComponents.Set(TEXT("components"), Components);

	FJsonDomBuilder::FObject UpdateMessage;
	UpdateMessage.Set(TEXT("version"), ProtocolVersion);
	UpdateMessage.Set(TEXT("updateComponents"), UpdateComponents);

	FJsonDomBuilder::FArray Messages;
	Messages.Add(CreateMessage);
	Messages.Add(UpdateMessage);
	return Messages.ToString<TCondensedJsonPrintPolicy>();
}

static void StoreCustomSurface(FName SurfaceId, const FString& Key, const TSharedPtr<FJsonValue>& Components, const TArray<FString>& ValuePaths)
{
	static int32 PublishSerial = 0;
	FCustomSurface& Custom = GetCustomSurfaces().FindOrAdd(MakeCustomSurfaceKey(SurfaceId, Key));
	Custom.SurfaceId = SurfaceId;
	Custom.Key = Key;
	Custom.Uri = FString::Printf(TEXT("%s%s%s?v=%d"), *GetTemplateUri(SurfaceId), Key.StartsWith(TEXT("/")) ? TEXT("") : TEXT("/"), *Key, ++PublishSerial);
	Custom.TemplateText = MakeTemplateText(SurfaceId, Components);
	Custom.Components = Components;
	Custom.ValuePaths = ValuePaths;
}

static TArray<FString> ReadValuePaths(const FJsonObject& Layout)
{
	TArray<FString> ValuePaths;
	const TArray<TSharedPtr<FJsonValue>>* ValuePathValues = nullptr;
	if (Layout.TryGetArrayField(TEXT("valuePaths"), ValuePathValues))
	{
		for (const TSharedPtr<FJsonValue>& ValuePathValue : *ValuePathValues)
		{
			FString ValuePath;
			if (ValuePathValue.IsValid() && ValuePathValue->TryGetString(ValuePath) && !ValuePath.IsEmpty())
			{
				ValuePaths.Add(ValuePath);
			}
		}
	}
	return ValuePaths;
}

static FDefaultLayout ReadDefaultLayout(const IA2UISurfaceProvider& Provider)
{
	const FString Filename = Provider.GetDefaultLayoutFilename();
	FString Text;
	TSharedPtr<FJsonObject> File;
	const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
	FString Problems;
	FDefaultLayout Layout;
	if (!FFileHelper::LoadFileToString(Text, *Filename))
	{
		Problems = FString::Printf(TEXT("'%s' could not be read."), *Filename);
	}
	else if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), File) || !File.IsValid() || !File->TryGetArrayField(TEXT("components"), Components) || Components == nullptr)
	{
		Problems = FString::Printf(TEXT("'%s' is not a JSON object with a components array."), *Filename);
	}
	else
	{
		Problems = ValidateComponents(*Components);
		if (Problems.IsEmpty())
		{
			Layout.Components = *Components;
			Layout.ValuePaths = ReadValuePaths(*File);
		}
	}

	if (!Problems.IsEmpty())
	{
		UE_LOGF(LogA2UIEditor, Warning, "The default layout of '%ls' was not loaded: %ls", *Provider.GetSurfaceId().ToString(), *Problems);
		const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("id"), TEXT("root"));
		Root->SetStringField(TEXT("component"), TEXT("Text"));
		Root->SetStringField(TEXT("text"), FString::Printf(TEXT("The default layout could not be loaded:\n%s"), *Problems));
		Layout.Components.Add(MakeShared<FJsonValueObject>(Root));
	}
	Layout.TemplateText = MakeTemplateText(Provider.GetSurfaceId(), MakeShared<FJsonValueArray>(Layout.Components));
	return Layout;
}

static const FDefaultLayout& GetDefaultLayout(const IA2UISurfaceProvider& Provider)
{
	TMap<FName, FDefaultLayout>& Layouts = GetDefaultLayouts();
	FDefaultLayout* Loaded = Layouts.Find(Provider.GetSurfaceId());
	if (Loaded == nullptr)
	{
		FDefaultLayout Layout = ReadDefaultLayout(Provider);
		Layout.Uri = GetTemplateUri(Provider.GetSurfaceId());
		Loaded = &Layouts.Add(Provider.GetSurfaceId(), MoveTemp(Layout));
	}
	return *Loaded;
}

void ReloadDefaultLayout(const IA2UISurfaceProvider& Provider)
{
	static int32 ReloadSerial = 0;
	FDefaultLayout Layout = ReadDefaultLayout(Provider);
	Layout.Uri = FString::Printf(TEXT("%s?v=%d"), *GetTemplateUri(Provider.GetSurfaceId()), ++ReloadSerial);
	GetDefaultLayouts().Add(Provider.GetSurfaceId(), MoveTemp(Layout));
	StaleSurfaceModels(Provider.GetSurfaceId());
	OnSurfaceLayoutChanged().Broadcast();
}

FString GetTemplateText(const IA2UISurfaceProvider& Provider)
{
	return GetDefaultLayout(Provider).TemplateText;
}

FString GetSurfaceTemplateUri(const IA2UISurfaceProvider& Provider, const FString& Key)
{
	FA2UIKeyLayout KeyLayout;
	if (FindProviderKeyLayout(Provider, Key, KeyLayout))
	{
		return KeyLayout.Uri;
	}
	const FCustomSurface* Custom = FindCustomSurface(Provider.GetSurfaceId(), Key);
	return Custom ? Custom->Uri : GetDefaultLayout(Provider).Uri;
}

void GetCustomValuePaths(const IA2UISurfaceProvider& Provider, const FString& Key, TArray<FString>& OutValuePaths)
{
	FA2UIKeyLayout KeyLayout;
	if (FindProviderKeyLayout(Provider, Key, KeyLayout))
	{
		OutValuePaths = MoveTemp(KeyLayout.ValuePaths);
		return;
	}
	const FCustomSurface* Custom = FindCustomSurface(Provider.GetSurfaceId(), Key);
	OutValuePaths = Custom ? Custom->ValuePaths : GetDefaultLayout(Provider).ValuePaths;
}

FString SetCustomSurfaceComponents(const IA2UISurfaceProvider& Provider, const FString& Key, const TSharedPtr<FJsonValue>& Components, const TArray<FString>& ValuePaths)
{
	if (Key.IsEmpty())
	{
		return TEXT("key is empty");
	}

	const FName SurfaceId = Provider.GetSurfaceId();
	const TArray<TSharedPtr<FJsonValue>>* ComponentArray = nullptr;
	if (!Components.IsValid() || Components->Type == EJson::Null || (Components->TryGetArray(ComponentArray) && ComponentArray->IsEmpty()))
	{
		GetCustomSurfaces().Remove(MakeCustomSurfaceKey(SurfaceId, Key));
		DeletePersistedSurface(SurfaceId, Key);
		StaleSurfaceModels(SurfaceId);
		OnSurfaceLayoutChanged().Broadcast();
		return FString();
	}

	const FString Problems = ValidateSurfaceComponents(Key, Components);
	if (!Problems.IsEmpty())
	{
		return Problems;
	}

	if (Key != DefaultLayoutTarget)
	{
		const TValueOrError<TSharedRef<FJsonObject>, FString> DataModel = BuildSurfaceDataModel(Provider, Key, FString(), FString());
		if (DataModel.HasError())
		{
			return DataModel.GetError();
		}
	}

	StoreCustomSurface(SurfaceId, Key, Components, ValuePaths);
	WritePersistedSurface(GetCustomSurfaces()[MakeCustomSurfaceKey(SurfaceId, Key)]);
	StaleSurfaceModels(SurfaceId);
	OnSurfaceLayoutChanged().Broadcast();
	return FString();
}

void LoadPersistedSurfaces(const IA2UISurfaceProvider& Provider, const FString& Directory)
{
	TArray<FString> Filenames;
	IFileManager::Get().FindFiles(Filenames, *Directory, TEXT("json"));
	if (Filenames.IsEmpty())
	{
		return;
	}

	for (const FString& Filename : Filenames)
	{
		const FString Path = Directory / Filename;
		FString Text;
		TSharedPtr<FJsonObject> Layout;
		if (!FFileHelper::LoadFileToString(Text, *Path) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Layout) || !Layout.IsValid())
		{
			UE_LOGF(LogA2UIEditor, Warning, "'%ls' is not a layout file; skipped.", *Path);
			continue;
		}

		FString Key;
		if (!Layout->TryGetStringField(TEXT("key"), Key))
		{
			Layout->TryGetStringField(TEXT("classVersePath"), Key);
		}
		const TSharedPtr<FJsonValue> Components = Layout->TryGetField(TEXT("components"));
		const FString Problems = ValidateSurfaceComponents(Key, Components);
		if (!Problems.IsEmpty())
		{
			UE_LOGF(LogA2UIEditor, Warning, "The layout in '%ls' was not accepted; skipped: %ls", *Path, *Problems);
			continue;
		}

		StoreCustomSurface(Provider.GetSurfaceId(), Key, Components, ReadValuePaths(*Layout));
	}

	StaleSurfaceModels(Provider.GetSurfaceId());
	OnSurfaceLayoutChanged().Broadcast();
}

void GetSurfaceComponents(const IA2UISurfaceProvider& Provider, const FString& Key, TArray<TSharedPtr<FJsonValue>>& OutComponents)
{
	FA2UIKeyLayout KeyLayout;
	if (FindProviderKeyLayout(Provider, Key, KeyLayout))
	{
		OutComponents = MoveTemp(KeyLayout.Components);
		return;
	}
	const FCustomSurface* Custom = FindCustomSurface(Provider.GetSurfaceId(), Key);
	const TArray<TSharedPtr<FJsonValue>>* CustomComponents = nullptr;
	if (Custom && Custom->Components.IsValid() && Custom->Components->TryGetArray(CustomComponents))
	{
		OutComponents = *CustomComponents;
		return;
	}

	OutComponents = GetDefaultLayout(Provider).Components;
}

bool ReadSurfaceTemplate(const FString& Uri, FString& OutTemplateText)
{
	const FString BareUri = StripUriQuery(Uri);
	for (const TSharedRef<IA2UISurfaceProvider>& Provider : GetSurfaceProviders())
	{
		if (BareUri == GetTemplateUri(Provider->GetSurfaceId()))
		{
			OutTemplateText = GetTemplateText(*Provider);
			return true;
		}
	}

	for (const TPair<FString, FCustomSurface>& Pair : GetCustomSurfaces())
	{
		if (StripUriQuery(Pair.Value.Uri) == BareUri)
		{
			OutTemplateText = Pair.Value.TemplateText;
			return true;
		}
	}

	return false;
}

void GetSurfaceTemplateUris(TArray<FString>& OutUris)
{
	for (const TSharedRef<IA2UISurfaceProvider>& Provider : GetSurfaceProviders())
	{
		OutUris.Add(GetTemplateUri(Provider->GetSurfaceId()));
	}
	for (const TPair<FString, FCustomSurface>& Pair : GetCustomSurfaces())
	{
		OutUris.Add(Pair.Value.Uri);
	}
}

void RunOnGameThread(TFunction<void()>&& Work)
{
	if (IsInGameThread())
	{
		Work();
	}
	else
	{
		AsyncTask(ENamedThreads::GameThread, MoveTemp(Work));
	}
}

static TValueOrError<TSharedRef<FJsonObject>, FString> BuildProviderDataModel(const IA2UISurfaceProvider& Provider, const FString& Key)
{
	TArray<FString> ValuePaths;
	GetCustomValuePaths(Provider, Key, ValuePaths);
	return Provider.BuildDataModel(Key, ValuePaths);
}

void GetCachedKeys(FName SurfaceId, TArray<FString>& OutKeys)
{
	for (const TPair<FString, FCachedDataModel>& Pair : GetCachedDataModels())
	{
		if (Pair.Value.SurfaceId == SurfaceId)
		{
			OutKeys.Add(Pair.Value.Key);
		}
	}
}

FString ValidateLayoutComponents(const TArray<TSharedPtr<FJsonValue>>& Components)
{
	return ValidateComponents(Components);
}

int32 GetDataModelBuildCount(FName SurfaceId, const FString& Key)
{
	return GetBuildCounts().FindRef(MakeCustomSurfaceKey(SurfaceId, Key));
}

FString GetLastActionTraceback(FName SurfaceId, const FString& Key)
{
	return GetActionTracebacks().FindRef(MakeCustomSurfaceKey(SurfaceId, Key));
}

TValueOrError<TSharedRef<FJsonObject>, FString> BuildSurfaceDataModel(const IA2UISurfaceProvider& Provider, const FString& Key, const FString& Message, const FString& NewFieldName)
{
	const FString CacheKey = MakeCustomSurfaceKey(Provider.GetSurfaceId(), Key);
	FCachedDataModel* Cached = GetCachedDataModels().Find(CacheKey);
	if (Cached == nullptr || Cached->bStale)
	{
		++GetBuildCounts().FindOrAdd(CacheKey);
		TValueOrError<TSharedRef<FJsonObject>, FString> Built = BuildProviderDataModel(Provider, Key);
		if (Built.HasError())
		{
			GetCachedDataModels().Remove(CacheKey);
			return Built;
		}
		TArray<FString> Dependencies;
		Provider.GetDependencies(Key, *Built.GetValue(), Dependencies);
		FCachedDataModel Entry{ Provider.GetSurfaceId(), Key, GetModelRevision(), Built.GetValue() };
		Entry.Dependencies.Add(Key);
		Entry.Dependencies.Append(Dependencies);
		Cached = &GetCachedDataModels().Add(CacheKey, MoveTemp(Entry));
	}

	TSharedPtr<FJsonObject> DataModel = MakeShared<FJsonObject>();
	FJsonObject::Duplicate(Cached->DataModel, DataModel);
	DataModel->SetNumberField(TEXT("revision"), static_cast<double>(Cached->Revision));
	DataModel->SetStringField(TEXT("message"), Message);
	DataModel->SetStringField(TEXT("traceback"), GetLastActionTraceback(Provider.GetSurfaceId(), Key));
	if (!NewFieldName.IsEmpty())
	{
		Provider.ApplyNewFieldName(*DataModel, NewFieldName);
	}
	return MakeValue(DataModel.ToSharedRef());
}

static FString FindActionScript(const IA2UISurfaceProvider& Provider, const FString& Script)
{
	if (!Script.EndsWith(TEXT(".py")) || Script.Contains(TEXT("/")) || Script.Contains(TEXT("\\")) || Script.Contains(TEXT("..")))
	{
		return FString();
	}

	const FString ScriptPath = Provider.GetActionsDirectory() / Script;
	return FPaths::FileExists(ScriptPath) ? FPaths::ConvertRelativePathToFull(ScriptPath) : FString();
}

TSharedPtr<FJsonObject> RunPythonScript(const FString& ScriptPath, const FJsonObject& Context, FString& OutMessage)
{
	IPythonScriptPlugin* Python = IPythonScriptPlugin::Get();
	if (Python == nullptr || !Python->IsPythonAvailable())
	{
		OutMessage = TEXT("Python is not available in this editor.");
		return nullptr;
	}

	FString ContextJson;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&ContextJson);
	FJsonSerializer::Serialize(MakeShared<FJsonObject>(Context), Writer);
	const FTCHARToUTF8 ContextUtf8(*ContextJson);
	const FTCHARToUTF8 ScriptPathUtf8(*ScriptPath);

	UA2UIScriptBridge::TakeResult();
	FPythonCommandEx Command;
	Command.ExecutionMode = EPythonCommandExecutionMode::ExecuteFile;
	Command.Command = FString::Printf(
		TEXT("import base64, json, runpy, traceback, unreal\n")
		TEXT("try:\n")
		TEXT("    _a2ui_result = runpy.run_path(base64.b64decode('%s').decode('utf-8'), init_globals={'context': json.loads(base64.b64decode('%s').decode('utf-8'))}).get('result') or {}\n")
		TEXT("except Exception as _a2ui_error:\n")
		TEXT("    _a2ui_result = {'error': str(_a2ui_error), 'traceback': traceback.format_exc()}\n")
		TEXT("unreal.A2UIScriptBridge.set_result(json.dumps(_a2ui_result))\n"),
		*FBase64::Encode(reinterpret_cast<const uint8*>(ScriptPathUtf8.Get()), ScriptPathUtf8.Length()),
		*FBase64::Encode(reinterpret_cast<const uint8*>(ContextUtf8.Get()), ContextUtf8.Length()));
	const bool bSucceeded = Python->ExecPythonCommandEx(Command);

	TSharedPtr<FJsonObject> Result;
	const FString ResultJson = UA2UIScriptBridge::TakeResult();
	if (!ResultJson.IsEmpty() && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ResultJson), Result) && Result.IsValid())
	{
		Result->TryGetStringField(TEXT("message"), OutMessage);
	}
	else if (!bSucceeded)
	{
		for (const FPythonLogOutputEntry& Entry : Command.LogOutput)
		{
			if (Entry.Type == EPythonLogOutputType::Error)
			{
				TArray<FString> Lines;
				Entry.Output.ParseIntoArrayLines(Lines);
				if (!Lines.IsEmpty())
				{
					OutMessage = Lines.Last().TrimStartAndEnd();
				}
			}
		}
	}

	if (!bSucceeded && OutMessage.IsEmpty())
	{
		OutMessage = Command.CommandResult.IsEmpty() ? FString::Printf(TEXT("%s failed."), *FPaths::GetCleanFilename(ScriptPath)) : Command.CommandResult.TrimStartAndEnd();
	}
	return Result;
}

FSlateIcon FindSlateIcon(const FString& BrushName, const FSlateIcon& Fallback)
{
	if (BrushName.IsEmpty())
	{
		return Fallback;
	}

	const FName Brush(*BrushName);
	FName StyleSetName;
	FSlateStyleRegistry::IterateAllStyles([&StyleSetName, Brush](const ISlateStyle& Style)
	{
		if (Style.GetOptionalBrush(Brush, nullptr, nullptr) != nullptr)
		{
			StyleSetName = Style.GetStyleSetName();
		}
		return StyleSetName.IsNone();
	});
	return StyleSetName.IsNone() ? Fallback : FSlateIcon(StyleSetName, Brush);
}

// False when the script raised or Python could not run it, so the caller's scope can cancel the action.
static bool RunPythonAction(const IA2UISurfaceProvider& Provider, const FString& Key, const FString& ScriptPath, const FJsonObject& Context, FString& OutMessage, FString& OutNewFieldName)
{
	FString& Message = OutMessage;
	const TSharedPtr<FJsonObject> Result = RunPythonScript(ScriptPath, Context, Message);
	const FString TracebackKey = MakeCustomSurfaceKey(Provider.GetSurfaceId(), Key);
	GetActionTracebacks().Remove(TracebackKey);
	if (!Result.IsValid())
	{
		return false;
	}

	FString Error;
	const bool bRaised = Result->TryGetStringField(TEXT("error"), Error);
	if (bRaised)
	{
		Message = Provider.DescribeActionError(Error);
		FString Traceback;
		Result->TryGetStringField(TEXT("traceback"), Traceback);
		if (Traceback.IsEmpty())
		{
			Traceback = Error;
		}
		UE_LOGF(LogA2UIEditor, Warning, "%ls raised; its edits were cancelled:\n%ls", *FPaths::GetCleanFilename(ScriptPath), *Traceback);
		GetActionTracebacks().Add(TracebackKey, MoveTemp(Traceback));
	}
	Result->TryGetStringField(TEXT("newFieldName"), OutNewFieldName);
	FString ClipboardText;
	if (Result->TryGetStringField(TEXT("clipboard"), ClipboardText))
	{
		CopyToClipboard(ClipboardText);
	}
	return !bRaised;
}

TSharedPtr<FJsonValue> EvaluatePythonFunction(const FJsonObject& Arguments)
{
	FString Script;
	Arguments.TryGetStringField(TEXT("script"), Script);
	for (const TSharedRef<IA2UISurfaceProvider>& Provider : GetSurfaceProviders())
	{
		const FString ScriptPath = FindActionScript(*Provider, Script);
		if (ScriptPath.IsEmpty())
		{
			continue;
		}

		FString Message;
		const TSharedPtr<FJsonObject> Result = RunPythonScript(ScriptPath, Arguments, Message);
		return Result.IsValid() ? Result->TryGetField(TEXT("value")) : nullptr;
	}

	return nullptr;
}

bool RunSurfaceAction(const IA2UISurfaceProvider& Provider, const FString& Name, const FJsonObject& Context, FString& OutMessage, FString& OutNewFieldName)
{
	OutMessage.Reset();
	OutNewFieldName.Reset();

	FString Key;
	Context.TryGetStringField(Provider.GetKeyField(), Key);
	if (const FA2UINativeAction* NativeAction = GetNativeActions().Find(Name))
	{
		// Copied: the action may register or unregister native actions while it runs.
		const FA2UINativeAction Action = *NativeAction;
		GetActionTracebacks().Remove(MakeCustomSurfaceKey(Provider.GetSurfaceId(), Key));
		OutMessage = Action(Provider, Key, Context);
		NotifyKeysChanged({ Key });
		return true;
	}

	FString Script;
	Context.TryGetStringField(TEXT("script"), Script);
	const FString ScriptPath = Name == RunPythonActionName ? FindActionScript(Provider, Script) : FString();
	if (ScriptPath.IsEmpty())
	{
		return false;
	}

	FString Description;
	if (!Context.TryGetStringField(TEXT("description"), Description) || Description.IsEmpty())
	{
		Description = FPaths::GetBaseFilename(ScriptPath);
	}
	Provider.RunInActionScope(Key, FText::FromString(Description), [&Provider, &Key, &ScriptPath, &Context, &OutMessage, &OutNewFieldName]()
	{
		return RunPythonAction(Provider, Key, ScriptPath, Context, OutMessage, OutNewFieldName);
	});
	// Without a key, the script's subject is unknown: every surface refreshes.
	if (Key.IsEmpty())
	{
		NotifySurfaceDataChanged();
	}
	else
	{
		NotifyKeysChanged({ Key });
	}
	return true;
}

} // namespace UE::A2UI
