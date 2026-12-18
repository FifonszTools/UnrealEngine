// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UISpaces.h"

#include "A2UIFeatureFactory.h"
#include "A2UIFeatureRegistry.h"
#include "A2UIFeatures.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "TedsFeatureOrchestratorSpaceStore.h"
#include "TedsFeatureOrchestratorSpaces.h"

#define LOCTEXT_NAMESPACE "A2UISpaces"

namespace UE::A2UIFeatures
{

using namespace UE::Editor::DataStorage::FeatureOrchestrator;

namespace SpaceJson
{
	TSet<FName> ReadNames(const FJsonObject& Object, const TCHAR* Field)
	{
		TSet<FName> Names;
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (Object.TryGetArrayField(Field, Values))
		{
			for (const TSharedPtr<FJsonValue>& Value : *Values)
			{
				FString Name;
				if (Value.IsValid() && Value->TryGetString(Name) && !Name.IsEmpty())
				{
					Names.Add(FName(*Name));
				}
			}
		}
		return Names;
	}

	TArray<TSharedPtr<FJsonValue>> WriteNames(const TSet<FName>& Names)
	{
		// Sorted, so saving the same space twice writes the same text.
		TArray<FString> Sorted;
		for (const FName Name : Names)
		{
			Sorted.Add(Name.ToString());
		}
		Sorted.Sort();

		TArray<TSharedPtr<FJsonValue>> Values;
		for (const FString& Name : Sorted)
		{
			Values.Add(MakeShared<FJsonValueString>(Name));
		}
		return Values;
	}

	/**
	 * The shorthand {orientation, tabs: [{tab, stack, size, paneSize, active, state, optional, hideTabWell}]} as a tab manager layout.
	 * An entry may name its tab as "panel", as the Verse Class Editor's layouts once did.
	 */
	FSpaceLayout ReadShorthand(const FJsonObject& Shorthand)
	{
		FString OrientationName;
		const EOrientation Orientation = Shorthand.TryGetStringField(TEXT("orientation"), OrientationName) && OrientationName == TEXT("horizontal") ? Orient_Horizontal : Orient_Vertical;

		struct FPane
		{
			TSharedRef<FTabManager::FStack> Stack;
			bool bHasForeground = false;
		};

		struct FStackGroup
		{
			float Size = 0.0f;
			TArray<FString> PaneOrder;
			TMap<FString, FPane> Panes;
		};

		FSpaceLayout Result{ FTabManager::NewLayout("A2UIFeatureSpaceLayout") };
		TArray<FString> GroupOrder;
		TMap<FString, FStackGroup> Groups;
		TSet<FName> Added;

		const TArray<TSharedPtr<FJsonValue>>* Tabs = nullptr;
		if (Shorthand.TryGetArrayField(TEXT("tabs"), Tabs))
		{
			for (const TSharedPtr<FJsonValue>& TabValue : *Tabs)
			{
				const TSharedPtr<FJsonObject>* Tab = nullptr;
				FString TabName;
				if (!TabValue.IsValid() || !TabValue->TryGetObject(Tab))
				{
					continue;
				}
				if (!(*Tab)->TryGetStringField(TEXT("tab"), TabName))
				{
					(*Tab)->TryGetStringField(TEXT("panel"), TabName);
				}
				if (TabName.IsEmpty())
				{
					continue;
				}

				// A tab can only be in one place.
				const FName TabId(*TabName);
				if (Added.Contains(TabId))
				{
					continue;
				}
				Added.Add(TabId);

				FString StackName;
				(*Tab)->TryGetStringField(TEXT("stack"), StackName);
				FString GroupName = StackName;
				FString PaneName;
				StackName.Split(TEXT("/"), &GroupName, &PaneName);

				double Size = 1.0;
				(*Tab)->TryGetNumberField(TEXT("size"), Size);
				double PaneSize = 1.0;
				(*Tab)->TryGetNumberField(TEXT("paneSize"), PaneSize);
				bool bActive = false;
				(*Tab)->TryGetBoolField(TEXT("active"), bActive);
				bool bOptional = false;
				(*Tab)->TryGetBoolField(TEXT("optional"), bOptional);
				FString State;
				(*Tab)->TryGetStringField(TEXT("state"), State);
				bool bHideTabWell = false;
				(*Tab)->TryGetBoolField(TEXT("hideTabWell"), bHideTabWell);

				if (bOptional)
				{
					Result.OptionalTabs.Add(TabId);
				}
				if (State == TEXT("contextual"))
				{
					Result.ContextualTabs.Add(TabId);
				}
				const bool bOpen = State.IsEmpty() || State == TEXT("open");

				FStackGroup* Group = Groups.Find(GroupName);
				if (!Group)
				{
					GroupOrder.Add(GroupName);
					Group = &Groups.Add(GroupName);
				}
				Group->Size = FMath::Max(Group->Size, static_cast<float>(FMath::Max(Size, 0.01)));

				FPane* Pane = Group->Panes.Find(PaneName);
				if (!Pane)
				{
					Group->PaneOrder.Add(PaneName);
					Pane = &Group->Panes.Add(PaneName, FPane{ FTabManager::NewStack()->SetSizeCoefficient(static_cast<float>(FMath::Max(PaneSize, 0.01))) });
				}
				else if (PaneSize > Pane->Stack->GetSizeCoefficient())
				{
					Pane->Stack->SetSizeCoefficient(static_cast<float>(PaneSize));
				}

				Pane->Stack->AddTab(TabId, bOpen ? ETabState::OpenedTab : ETabState::ClosedTab);
				if (bHideTabWell)
				{
					Pane->Stack->SetHideTabWell(true);
				}
				if (bOpen && (!Pane->bHasForeground || bActive))
				{
					Pane->Stack->SetForegroundTab(FTabId(TabId));
					Pane->bHasForeground = true;
				}
			}
		}

		const TSharedRef<FTabManager::FArea> Area = FTabManager::NewPrimaryArea()->SetOrientation(Orientation);
		for (const FString& GroupId : GroupOrder)
		{
			const FStackGroup& Group = Groups.FindChecked(GroupId);
			if (Group.PaneOrder.Num() == 1)
			{
				Area->Split(Group.Panes.FindChecked(Group.PaneOrder[0]).Stack->SetSizeCoefficient(Group.Size));
				continue;
			}

			const TSharedRef<FTabManager::FSplitter> Splitter = FTabManager::NewSplitter()
				->SetOrientation(Orientation == Orient_Horizontal ? Orient_Vertical : Orient_Horizontal)
				->SetSizeCoefficient(Group.Size);
			for (const FString& PaneId : Group.PaneOrder)
			{
				Splitter->Split(Group.Panes.FindChecked(PaneId).Stack);
			}
			Area->Split(Splitter);
		}
		Result.Layout->AddArea(Area);
		return Result;
	}

	TSharedPtr<FJsonObject> ReadFile(const FString& Filename)
	{
		FString Text;
		TSharedPtr<FJsonObject> Object;
		if (!FFileHelper::LoadFileToString(Text, *Filename) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Object))
		{
			return nullptr;
		}
		return Object;
	}
}

TOptional<FSpaceLayout> ReadSpaceLayout(const FJsonObject& Space)
{
	const TSharedPtr<FJsonObject>* LayoutJson = nullptr;
	if (!Space.TryGetObjectField(TEXT("layout"), LayoutJson))
	{
		// A record saved before spaces held their layout under "layout" may be the shorthand itself.
		if (Space.HasField(TEXT("tabs")))
		{
			return SpaceJson::ReadShorthand(Space);
		}
		return {};
	}

	FSpaceLayout Result = (*LayoutJson)->HasField(TEXT("tabs"))
		? SpaceJson::ReadShorthand(**LayoutJson)
		: FSpaceLayout{ FTabManager::NewLayout("A2UIFeatureSpaceLayout") };
	if (!(*LayoutJson)->HasField(TEXT("tabs")))
	{
		const TSharedPtr<FTabManager::FLayout> Layout = FTabManager::FLayout::NewFromJson(*LayoutJson);
		if (!Layout.IsValid())
		{
			return {};
		}
		Result.Layout = Layout.ToSharedRef();
	}

	// The space's own lists add to what the shorthand's entries say.
	Result.OptionalTabs.Append(SpaceJson::ReadNames(Space, TEXT("optional")));
	Result.ContextualTabs.Append(SpaceJson::ReadNames(Space, TEXT("contextual")));
	return Result;
}

TOptional<FFeatureSpaceDefinition> ReadSpaceFile(const FJsonObject& Space)
{
	FString Id;
	if (!Space.TryGetStringField(TEXT("id"), Id) || Id.IsEmpty())
	{
		return {};
	}

	TOptional<FSpaceLayout> SpaceLayout = ReadSpaceLayout(Space);
	if (!SpaceLayout.IsSet())
	{
		return {};
	}

	FString DisplayName;
	Space.TryGetStringField(TEXT("displayName"), DisplayName);
	FString ToolTip;
	Space.TryGetStringField(TEXT("tooltip"), ToolTip);
	FString Icon;
	Space.TryGetStringField(TEXT("icon"), Icon);
	double Priority = 0.0;
	Space.TryGetNumberField(TEXT("priority"), Priority);
	bool bCanCustomize = true;
	Space.TryGetBoolField(TEXT("canCustomize"), bCanCustomize);

	return FFeatureSpaceDefinition
	{
		.SpaceId = FName(*Id),
		.DisplayName = FText::FromString(DisplayName.IsEmpty() ? Id : DisplayName),
		.ToolTip = FText::FromString(ToolTip),
		.Icon = UE::A2UI::FindSlateIcon(Icon, FSlateIcon()),
		.Priority = static_cast<int32>(Priority),
		.Layout = SpaceLayout->Layout,
		.OptionalTabs = MoveTemp(SpaceLayout->OptionalTabs),
		.ContextualTabs = MoveTemp(SpaceLayout->ContextualTabs),
		.Location = EFeatureSpaceLocation::BuiltIn,
		.bCanCustomize = bCanCustomize,
	};
}

namespace SpaceJson
{
	/** The icon as a space keeps it: its brush name, which FindSlateIcon finds again in whichever style has it. */
	void WriteIcon(FJsonObject& Object, const FSlateIcon& Icon)
	{
		if (Icon.IsSet())
		{
			Object.SetStringField(TEXT("icon"), Icon.GetStyleName().ToString());
		}
	}
}

TSharedRef<FJsonObject> WriteSpace(const FFeatureSpaceDefinition& Space)
{
	const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
	Object->SetStringField(TEXT("id"), Space.SpaceId.ToString());
	Object->SetStringField(TEXT("displayName"), Space.DisplayName.ToString());
	if (!Space.ToolTip.IsEmpty())
	{
		Object->SetStringField(TEXT("tooltip"), Space.ToolTip.ToString());
	}
	SpaceJson::WriteIcon(*Object, Space.Icon);
	Object->SetNumberField(TEXT("priority"), Space.Priority);
	Object->SetBoolField(TEXT("canCustomize"), Space.bCanCustomize);
	Object->SetStringField(TEXT("location"), LocationToString(Space.Location));
	if (!Space.BasedOn.IsNone())
	{
		Object->SetStringField(TEXT("basedOn"), Space.BasedOn.ToString());
	}
	if (Space.Layout.IsValid())
	{
		Object->SetObjectField(TEXT("layout"), Space.Layout->ToJson());
	}
	Object->SetArrayField(TEXT("optional"), SpaceJson::WriteNames(Space.OptionalTabs));
	Object->SetArrayField(TEXT("contextual"), SpaceJson::WriteNames(Space.ContextualTabs));
	return Object;
}

FString LocationToString(EFeatureSpaceLocation Location)
{
	switch (Location)
	{
	case EFeatureSpaceLocation::User:
		return TEXT("user");
	case EFeatureSpaceLocation::ProjectLocal:
		return TEXT("projectLocal");
	case EFeatureSpaceLocation::ProjectShared:
		return TEXT("projectShared");
	default:
		return TEXT("builtIn");
	}
}

TOptional<EFeatureSpaceLocation> LocationFromString(const FString& Location)
{
	for (const EFeatureSpaceLocation Candidate : { EFeatureSpaceLocation::BuiltIn, EFeatureSpaceLocation::User, EFeatureSpaceLocation::ProjectLocal, EFeatureSpaceLocation::ProjectShared })
	{
		if (Location.Equals(LocationToString(Candidate), ESearchCase::IgnoreCase))
		{
			return Candidate;
		}
	}
	return {};
}

TArray<FSpaceEntry> GetBuiltInSpaces(FName SurfaceId)
{
	TArray<FSpaceEntry> Spaces;

	const FString Directory = GetSpacesDirectory(SurfaceId);
	if (!Directory.IsEmpty())
	{
		TArray<FString> Filenames;
		IFileManager::Get().FindFiles(Filenames, *(Directory / TEXT("*.json")), true, false);
		Filenames.Sort();
		for (const FString& Name : Filenames)
		{
			const FString Filename = Directory / Name;
			const TSharedPtr<FJsonObject> Object = SpaceJson::ReadFile(Filename);
			TOptional<FFeatureSpaceDefinition> Space = Object.IsValid() ? ReadSpaceFile(*Object) : TOptional<FFeatureSpaceDefinition>();
			if (!Space.IsSet())
			{
				UE_LOGF(LogTemp, Warning, "A2UI Features: '%ls' holds no space with an id and a layout; skipped.", *Filename);
				continue;
			}
			if (Spaces.ContainsByPredicate([&Space](const FSpaceEntry& Other) { return Other.Definition.GetRef() == Space->GetRef(); }))
			{
				UE_LOGF(LogTemp, Warning, "A2UI Features: '%ls' is a second space '%ls'; skipped.", *Filename, *Space->SpaceId.ToString());
				continue;
			}

			// The picker tells spaces apart by their icons as much as by their names. Said once per file, as spaces are read again and again.
			static TSet<FString> FilesWarnedAbout;
			const FSpaceEntry* SameIcon = Space->Icon.IsSet()
				? Spaces.FindByPredicate([&Space](const FSpaceEntry& Other) { return Other.Definition.Icon == Space->Icon; })
				: nullptr;
			if ((!Space->Icon.IsSet() || SameIcon) && !FilesWarnedAbout.Contains(Filename))
			{
				FilesWarnedAbout.Add(Filename);
				if (SameIcon)
				{
					UE_LOGF(LogTemp, Warning, "A2UI Features: the space '%ls' has the icon of '%ls'; give each space an icon of its own.", *Space->SpaceId.ToString(), *SameIcon->Definition.SpaceId.ToString());
				}
				else
				{
					UE_LOGF(LogTemp, Warning, "A2UI Features: the space '%ls' (%ls) has no icon, or none any style has; the picker shows a generic one.", *Space->SpaceId.ToString(), *Filename);
				}
			}
			Spaces.Add(FSpaceEntry{ MoveTemp(*Space), Filename });
		}
	}

	return Spaces;
}

TArray<FSpaceEntry> GetSpaces(FName SurfaceId)
{
	TArray<FSpaceEntry> Spaces = GetBuiltInSpaces(SurfaceId);

	// Spaces the user saved.
	if (const TSharedPtr<IFeatureSpaceStore> Store = GetFileSpaceStore(SurfaceId))
	{
		for (FFeatureSpaceDefinition& Space : Store->ReadSpaces())
		{
			const FString Filename = GetSpaceStoreFilename(SurfaceId, Space.SpaceId, Space.Location);
			Spaces.Add(FSpaceEntry{ MoveTemp(Space), Filename });
		}
	}
	return Spaces;
}

FString SaveSpace(FName SurfaceId, const FFeatureSpaceDefinition& Space)
{
	if (Space.Location == EFeatureSpaceLocation::BuiltIn)
	{
		return TEXT("A built-in space is a file the editor ships, not one that is saved; save it to user, projectLocal or projectShared.");
	}
	const TSharedPtr<IFeatureSpaceStore> Store = GetFileSpaceStore(SurfaceId);
	return Store.IsValid() ? Store->WriteSpace(Space) : TEXT("The surface has no id to keep its spaces under.");
}

FString RemoveSpace(FName SurfaceId, FName SpaceId, EFeatureSpaceLocation Location)
{
	if (Location == EFeatureSpaceLocation::BuiltIn)
	{
		return TEXT("A built-in space can't be removed; delete its file instead.");
	}
	const TSharedPtr<IFeatureSpaceStore> Store = GetFileSpaceStore(SurfaceId);
	return Store.IsValid() ? Store->RemoveSpace(SpaceId, Location) : TEXT("The surface has no id to keep its spaces under.");
}

// FA2UISpacesFeature

FA2UISpacesFeature::~FA2UISpacesFeature()
{
	Unsubscribe();
}

FText FA2UISpacesFeature::GetDisplayName() const
{
	return LOCTEXT("SpacesFeatureDisplayName", "A2UI Feature Spaces");
}

bool FA2UISpacesFeature::IsAvailable(const IFeatureContext& Context) const
{
	const FA2UIFeatureHostScope* Host = FindHostScope(Context);
	if (!Host || !Host->Provider.IsValid())
	{
		return false;
	}

	const FName SurfaceId = Host->Provider->GetSurfaceId();
	return IsSurfaceRegistered(SurfaceId) && !FindKey(Context, SurfaceId).IsEmpty();
}

void FA2UISpacesFeature::MakeAvailable(IFeatureContext& Context) const
{
	const FA2UIFeatureHostScope* Host = FindHostScope(Context);
	if (!Host || !Host->Provider.IsValid())
	{
		return;
	}

	Subscribe();
	FInstance& Instance = Instances.Add(Context.GetContextRow());
	Instance.Context = &Context;
	Instance.SurfaceId = Host->Provider->GetSurfaceId();
	Refresh(Instance);
}

void FA2UISpacesFeature::RemoveAvailability(IFeatureContext& Context) const
{
	FInstance Instance;
	if (Instances.RemoveAndCopyValue(Context.GetContextRow(), Instance) && Instance.Context)
	{
		for (const FFeatureSpaceRef& Space : Instance.Registered)
		{
			Instance.Context->UnregisterFeatureSpace(Space.SpaceId, Space.Location);
		}
	}
	if (Instances.IsEmpty())
	{
		Unsubscribe();
	}
}

void FA2UISpacesFeature::Refresh(FInstance& Instance) const
{
	if (!Instance.Context)
	{
		return;
	}

	// Built-ins only. The pane's space model registers saved spaces.
	TArray<FFeatureSpaceRef> Registered;
	for (FSpaceEntry& Entry : GetBuiltInSpaces(Instance.SurfaceId))
	{
		Registered.Add(Entry.Definition.GetRef());
		Instance.Context->RegisterFeatureSpace(MoveTemp(Entry.Definition));
	}

	// Whatever went is withdrawn after what is there was registered, so a space moved to another location never leaves a gap.
	for (const FFeatureSpaceRef& Previous : Instance.Registered)
	{
		if (!Registered.Contains(Previous))
		{
			Instance.Context->UnregisterFeatureSpace(Previous.SpaceId, Previous.Location);
		}
	}
	Instance.Registered = MoveTemp(Registered);
}

void FA2UISpacesFeature::RefreshAll() const
{
	for (TPair<UE::Editor::DataStorage::RowHandle, FInstance>& Entry : Instances)
	{
		Refresh(Entry.Value);
	}
}

void FA2UISpacesFeature::Subscribe() const
{
	if (!SpacesChangedHandle.IsValid())
	{
		SpacesChangedHandle = OnSpacesChanged().AddRaw(this, &FA2UISpacesFeature::RefreshAll);
	}
}

void FA2UISpacesFeature::Unsubscribe() const
{
	OnSpacesChanged().Remove(SpacesChangedHandle);
	SpacesChangedHandle.Reset();
}

}

#undef LOCTEXT_NAMESPACE
