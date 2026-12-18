// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIFeatureFactory.h"

#include "A2UIBars.h"
#include "A2UICatalog.h"
#include "A2UIDataModel.h"
#include "A2UIFeatureRegistry.h"
#include "A2UIFeatures.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "DataStorage/Features.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "SA2UISurface.h"
#include "SA2UISurfacePanel.h"
#include "TedsFeatureOrchestratorTabs.h"
#include "TedsFeatureOrchestratorColumns.h"
#include "TedsFeatureOrchestratorMenus.h"
#include "TedsNavigationContextColumns.h"
#include "TedsNavigationContextController.h"
#include "ToolMenu.h"
#include "ToolMenus.h"

namespace UE::A2UIFeatures
{

using namespace UE::Editor::DataStorage::FeatureOrchestrator;

namespace FeatureJson
{
	FString GetString(const FJsonObject& Object, const TCHAR* Field)
	{
		FString Value;
		Object.TryGetStringField(Field, Value);
		return Value;
	}

	TArray<TSharedRef<FJsonObject>> GetObjects(const FJsonObject& Object, const TCHAR* Field)
	{
		TArray<TSharedRef<FJsonObject>> Objects;
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (Object.TryGetArrayField(Field, Values))
		{
			for (const TSharedPtr<FJsonValue>& Value : *Values)
			{
				const TSharedPtr<FJsonObject>* Item = nullptr;
				if (Value.IsValid() && Value->TryGetObject(Item))
				{
					Objects.Add(Item->ToSharedRef());
				}
			}
		}
		return Objects;
	}

	TArray<FName> GetNames(const FJsonObject& Object, const TCHAR* Field)
	{
		TArray<FName> Names;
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

	FName ReadAnchor(const FString& RelativeTo)
	{
		if (RelativeTo.IsEmpty() || RelativeTo.Equals(TEXT("center"), ESearchCase::IgnoreCase))
		{
			return FTabRegions::Center;
		}
		if (RelativeTo.Equals(TEXT("left"), ESearchCase::IgnoreCase))
		{
			return FTabRegions::Left;
		}
		if (RelativeTo.Equals(TEXT("right"), ESearchCase::IgnoreCase))
		{
			return FTabRegions::Right;
		}
		if (RelativeTo.Equals(TEXT("bottom"), ESearchCase::IgnoreCase))
		{
			return FTabRegions::Bottom;
		}
		// Another tab's id.
		return FName(*RelativeTo);
	}

	ETabPosition ReadPosition(const FString& Position)
	{
		static const TPair<const TCHAR*, ETabPosition> Positions[] =
		{
			{ TEXT("before"), ETabPosition::Before },
			{ TEXT("after"), ETabPosition::After },
			{ TEXT("left"), ETabPosition::Left },
			{ TEXT("right"), ETabPosition::Right },
			{ TEXT("above"), ETabPosition::Above },
			{ TEXT("below"), ETabPosition::Below },
		};
		for (const TPair<const TCHAR*, ETabPosition>& Entry : Positions)
		{
			if (Position.Equals(Entry.Key, ESearchCase::IgnoreCase))
			{
				return Entry.Value;
			}
		}
		return ETabPosition::After;
	}

	FTabPlacement ReadPlacement(const FJsonObject& Tab)
	{
		FTabPlacement Placement;
		const TSharedPtr<FJsonObject>* PlacementObject = nullptr;
		if (Tab.TryGetObjectField(TEXT("placement"), PlacementObject))
		{
			Placement.RelativeTo = ReadAnchor(GetString(**PlacementObject, TEXT("relativeTo")));
			Placement.Position = ReadPosition(GetString(**PlacementObject, TEXT("position")));
		}
		return Placement;
	}

	/** A component of a type the A2UI bars read, made from a property of the feature, for its menus or toolbar entries. */
	TSharedRef<FJsonObject> MakeBarComponent(const TCHAR* Type, const TCHAR* Field, const TArray<TSharedPtr<FJsonValue>>& Values)
	{
		const TSharedRef<FJsonObject> Component = MakeShared<FJsonObject>();
		Component->SetStringField(TEXT("id"), FString::Printf(TEXT("__feature_%s"), Field));
		Component->SetStringField(TEXT("component"), Type);
		Component->SetArrayField(Field, Values);
		return Component;
	}
}

namespace FeatureMenus
{
	using FPanelPtr = TSharedPtr<UE::A2UI::SA2UISurfacePanel>;

	/** A bound attribute that also holds the panel, whose surface the binding reads through, for as long as it is shown. */
	template<typename ValueType>
	TAttribute<ValueType> Hold(const TAttribute<ValueType>& Attribute, const FPanelPtr& Panel)
	{
		if (!Attribute.IsBound())
		{
			return Attribute;
		}
		return TAttribute<ValueType>::CreateLambda([Attribute, Panel]()
		{
			return Attribute.Get();
		});
	}

	/** An item of the feature, in the scope of the panel's surface. */
	UE::A2UI::FA2UIBuildContext MakeItemContext(const TSharedRef<FJsonObject>& Item, const FPanelPtr& Panel)
	{
		const TSharedRef<UE::A2UI::SA2UISurface> Surface = Panel->GetSurface();
		return UE::A2UI::FA2UIBuildContext{ Item, FString(), Surface->GetModel(), *Surface };
	}

	FUIAction MakeAction(const UE::A2UI::FA2UIBuildContext& Item, const FPanelPtr& Panel)
	{
		const TAttribute<bool> Enabled = Item.BoolAttribute(TEXT("enabled"), true);
		const TAttribute<bool> Visible = Item.BoolAttribute(TEXT("visible"), true);
		return FUIAction(
			FExecuteAction::CreateLambda([Item, Panel]()
			{
				UE::A2UI::RunClickAction(Item);
			}),
			FCanExecuteAction::CreateLambda([Enabled, Panel]()
			{
				return Enabled.Get();
			}),
			FIsActionChecked(),
			FIsActionButtonVisible::CreateLambda([Visible, Panel]()
			{
				return Visible.Get();
			}));
	}

	/** An entry's name: its label, as ToolMenus names the entries (and submenus) others extend by; else its index. */
	FName MakeEntryName(const UE::A2UI::FA2UIBuildContext& Item, const FString& Prefix, int32 Index)
	{
		const FString Label = Item.TextAttribute(TEXT("label")).Get().ToString();
		return FName(Label.IsEmpty() ? FString::Printf(TEXT("%s.%d"), *Prefix, Index) : Label);
	}

	/** Menu items {label, tooltip, icon, enabled, visible, action} | {items} | {separator} | {heading} as sections of entries. */
	void AddMenuItems(TArray<FToolMenuSection>& OutSections, FName FirstSection, const TArray<TSharedRef<FJsonObject>>& Items, const FPanelPtr& Panel, const FString& Prefix)
	{
		auto AddSection = [&OutSections](FName Name, const TAttribute<FText>& Label) -> int32
		{
			FToolMenuSection& Section = OutSections.AddDefaulted_GetRef();
			Section.InitSection(Name, Label, FToolMenuInsert());
			return OutSections.Num() - 1;
		};
		int32 Current = AddSection(FirstSection, TAttribute<FText>());

		for (int32 Index = 0; Index < Items.Num(); ++Index)
		{
			const UE::A2UI::FA2UIBuildContext Item = MakeItemContext(Items[Index], Panel);
			if (Item.GetBool(TEXT("separator"), false))
			{
				OutSections[Current].AddSeparator(FName(*FString::Printf(TEXT("%s.Separator.%d"), *Prefix, Index)));
				continue;
			}
			if (Item.HasProperty(TEXT("heading")))
			{
				Current = AddSection(FName(*FString::Printf(TEXT("%s.Section.%d"), *Prefix, Index)), Hold(Item.TextAttribute(TEXT("heading")), Panel));
				continue;
			}
			if (Item.GetBool(TEXT("window"), false))
			{
				// The pane's own tabs are its Window menu's.
				continue;
			}

			const FName Name = MakeEntryName(Item, Prefix, Index);
			const FSlateIcon Icon = UE::A2UI::FindSlateIcon(Item.GetString(TEXT("icon")), FSlateIcon());
			if (Items[Index]->HasField(TEXT("items")))
			{
				const TArray<TSharedRef<FJsonObject>> SubItems = FeatureJson::GetObjects(*Items[Index], TEXT("items"));
				const FString SubPrefix = FString::Printf(TEXT("%s.%s"), *Prefix, *Name.ToString());
				OutSections[Current].AddEntry(FToolMenuEntry::InitSubMenu(
					Name,
					Hold(Item.TextAttribute(TEXT("label")), Panel),
					Hold(Item.TextAttribute(TEXT("tooltip")), Panel),
					FNewToolMenuChoice(FNewToolMenuDelegate::CreateLambda([SubItems, Panel, SubPrefix](UToolMenu* SubMenu)
					{
						TArray<FToolMenuSection> SubSections;
						AddMenuItems(SubSections, FName(*SubPrefix), SubItems, Panel, SubPrefix);
						for (const FToolMenuSection& Section : SubSections)
						{
							FToolMenuSection& Target = SubMenu->FindOrAddSection(Section.Name, Section.Label, Section.InsertPosition);
							for (const FToolMenuEntry& Entry : Section.Blocks)
							{
								Target.AddEntry(Entry);
							}
						}
					})),
					false,
					Icon));
				continue;
			}

			OutSections[Current].AddEntry(FToolMenuEntry::InitMenuEntry(
				Name,
				Hold(Item.TextAttribute(TEXT("label")), Panel),
				Hold(Item.TextAttribute(TEXT("tooltip")), Panel),
				Icon,
				FToolUIActionChoice(MakeAction(Item, Panel))));
		}

		OutSections.RemoveAll([](const FToolMenuSection& Section) { return Section.Blocks.IsEmpty(); });
	}

	/** Where a section goes: {name, position: before | after | first | last}, as FToolMenuInsert; the default without a position. */
	FToolMenuInsert ReadInsert(const FJsonObject& Insert)
	{
		const FString Name = FeatureJson::GetString(Insert, TEXT("name"));
		const FString Position = FeatureJson::GetString(Insert, TEXT("position"));
		static const TPair<const TCHAR*, EToolMenuInsertType> Positions[] =
		{
			{ TEXT("before"), EToolMenuInsertType::Before },
			{ TEXT("after"), EToolMenuInsertType::After },
			{ TEXT("first"), EToolMenuInsertType::First },
			{ TEXT("last"), EToolMenuInsertType::Last },
		};
		for (const TPair<const TCHAR*, EToolMenuInsertType>& Entry : Positions)
		{
			if (Position.Equals(Entry.Key, ESearchCase::IgnoreCase))
			{
				return FToolMenuInsert(FName(*Name), Entry.Value);
			}
		}
		return FToolMenuInsert();
	}

	/** Toolbar items {icon, label, tooltip, enabled, visible, action} | {separator} | {child} | {menu, section, entry} as one section. */
	FToolMenuSection MakeToolbarSection(FName SectionName, const TArray<TSharedRef<FJsonObject>>& Items, const FPanelPtr& Panel, const FString& Prefix)
	{
		FToolMenuSection Section;
		Section.InitSection(SectionName, TAttribute<FText>(), FToolMenuInsert());
		for (int32 Index = 0; Index < Items.Num(); ++Index)
		{
			const UE::A2UI::FA2UIBuildContext Item = MakeItemContext(Items[Index], Panel);
			if (Item.GetBool(TEXT("separator"), false))
			{
				Section.AddSeparator(FName(*FString::Printf(TEXT("%s.Separator.%d"), *Prefix, Index)));
				continue;
			}

			const FName Name = MakeEntryName(Item, Prefix, Index);
			const FString ChildId = Item.GetString(TEXT("child"));
			if (!ChildId.IsEmpty())
			{
				// Built each time the toolbar is, as one widget can't be in two toolbars.
				const TSharedRef<FJsonObject> ItemObject = Items[Index];
				Section.AddEntry(FToolMenuEntry::InitDynamicEntry(Name, FNewToolMenuSectionDelegate::CreateLambda([ItemObject, ChildId, Panel, Name](FToolMenuSection& Target)
				{
					const UE::A2UI::FA2UIBuildContext ChildItem = MakeItemContext(ItemObject, Panel);
					Target.AddEntry(FToolMenuEntry::InitWidget(Name, ChildItem.BuildChild(ChildId), FText::GetEmpty()));
				})));
				continue;
			}

			if (Item.HasProperty(TEXT("entry")))
			{
				// An entry the editor registered with ToolMenus, shown as it is, bound to its owner.
				const FName MenuName(*Item.GetString(TEXT("menu")));
				const FName SourceSection(*Item.GetString(TEXT("section")));
				const FName EntryName(*Item.GetString(TEXT("entry")));
				Section.AddEntry(FToolMenuEntry::InitDynamicEntry(Name, FNewToolMenuSectionDelegate::CreateLambda([MenuName, SourceSection, EntryName](FToolMenuSection& Target)
				{
					UToolMenu* SourceMenu = UToolMenus::Get()->FindMenu(MenuName);
					const FToolMenuSection* Found = SourceMenu ? SourceMenu->FindSection(SourceSection) : nullptr;
					if (const FToolMenuEntry* Entry = Found ? Found->FindEntry(EntryName) : nullptr)
					{
						Target.AddEntry(*Entry);
					}
				})));
				continue;
			}

			Section.AddEntry(FToolMenuEntry::InitToolBarButton(
				Name,
				FToolUIActionChoice(MakeAction(Item, Panel)),
				Hold(Item.TextAttribute(TEXT("label")), Panel),
				Hold(Item.TextAttribute(TEXT("tooltip")), Panel),
				UE::A2UI::FindSlateIcon(Item.GetString(TEXT("icon")), FSlateIcon())));
		}
		return Section;
	}
}

const FA2UIFeatureHostScope* FindHostScope(const IFeatureContext& Context)
{
	UE::Editor::DataStorage::ICoreProvider* Storage = Context.GetStorage();
	return Storage ? Storage->GetScopeData<FA2UIFeatureHostScope>(Context.GetScopeRow()) : nullptr;
}

FString FindKey(const IFeatureContext& Context, FName SurfaceId)
{
	const FA2UIFeatureHostScope* Host = FindHostScope(Context);
	if (!Host || !Host->Provider.IsValid() || Host->Provider->GetSurfaceId() != SurfaceId || !Host->GetKey)
	{
		return FString();
	}
	return Host->GetKey(*Context.GetStorage(), Context.GetTargetRow());
}

UE::A2UI::FA2UINavigate MakeFeatureNavigator(UE::Editor::DataStorage::RowHandle ScopeRow)
{
	return [ScopeRow](const FString& Path, FString& OutError) -> bool
	{
		using namespace UE::Editor::DataStorage;
		namespace Navigation = UE::Editor::DataStorage::NavigationContext;

		// Found anew each time: the pane can move between views, and its rows can go before its panels do.
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!Storage)
		{
			OutError = FString(TEXT("No storage feature."));
			return false;
		}
		
		RowHandle ViewRow = ScopeRow;
		while (Storage->IsRowAvailable(ViewRow) && !Storage->HasColumns<FNavigationViewTag>(ViewRow))
		{
			ViewRow = Storage->GetParentScope(ViewRow);
		}

		// The view relation: its subject is the target the pane shows, its object the navigation context.
		const FResolvedRelationResult View = Storage->IsRowAvailable(ViewRow) ? Storage->ResolveRelation(ViewRow) : FResolvedRelationResult();
		if (!View.IsValid() || !Storage->IsRowAvailable(View.Object) || !Storage->HasColumns<FNavigationHistoryColumn>(View.Object))
		{
			return UE::A2UI::NavigateWithFallback(Path, OutError);
		}

		// Resolved first, so a path nothing resolves fails here with a message, and the context is left as it was.
		if (!Storage->IsRowAvailable(Navigation::ResolveTarget(Storage, View.Object, Navigation::GetPathInfo(Path))))
		{
			OutError = FString::Printf(TEXT("Nothing is at '%s' to navigate to."), *Path);
			return false;
		}

		Navigation::FNavigationController Controller(Storage, View.Object);
		const RowHandle ViewScope = Controller.NavigateTo(Navigation::FNavigateArgs{ .TargetPath = Path, .RelativeTo = View.Subject });
		if (!Storage->IsRowAvailable(ViewScope))
		{
			OutError = FString::Printf(TEXT("Could not navigate to '%s'."), *Path);
			return false;
		}
		return true;
	};
}

bool EvaluateCondition(const TSharedPtr<FJsonValue>& Condition, const UE::A2UI::IA2UISurfaceProvider& Provider, const FString& Key, bool bDefault)
{
	if (!Condition.IsValid())
	{
		return bDefault;
	}
	if (!UE::A2UI::FA2UIDataModel::IsDynamic(Condition))
	{
		return UE::A2UI::ValueToBool(Condition, bDefault);
	}

	// A binding needs the key's data: without it, the condition doesn't hold rather than holding for the wrong key.
	const TValueOrError<TSharedRef<FJsonObject>, FString> Built = UE::A2UI::BuildSurfaceDataModel(Provider, Key, FString());
	if (!Built.HasValue())
	{
		return false;
	}
	const UE::A2UI::FA2UIDataModel Model(Built.GetValue());
	return UE::A2UI::ValueToBool(Model.ResolveProperty(Condition, FString()), false);
}

FA2UIFeatureFactory::FA2UIFeatureFactory(const TSharedRef<FFeatureDocument>& InDocument)
	: Document(InDocument)
{
	DocumentChangedHandle = Document->OnChanged().AddRaw(this, &FA2UIFeatureFactory::HandleDocumentChanged);
}

FA2UIFeatureFactory::~FA2UIFeatureFactory()
{
	Document->OnChanged().Remove(DocumentChangedHandle);
}

FText FA2UIFeatureFactory::GetDisplayName() const
{
	const FString DisplayName = FeatureJson::GetString(*Document->GetDefinition(), TEXT("displayName"));
	return FText::FromString(DisplayName.IsEmpty() ? Document->GetFeatureId().ToString() : DisplayName);
}

bool FA2UIFeatureFactory::IsAvailable(const IFeatureContext& Context) const
{
	// Read first, so a change to the data or to the feature's file evaluates this again.
	GetRevision()->Get();
	if (Document->IsRemoved())
	{
		return false;
	}

	const FA2UIFeatureHostScope* Host = FindHostScope(Context);
	const FString Key = FindKey(Context, Document->GetSurfaceId());
	if (Key.IsEmpty())
	{
		return false;
	}
	return EvaluateCondition(Document->GetDefinition()->TryGetField(TEXT("available")), *Host->Provider, Key, true);
}

void FA2UIFeatureFactory::MakeAvailable(IFeatureContext& Context) const
{
	const FA2UIFeatureHostScope* Host = FindHostScope(Context);
	const FString Key = FindKey(Context, Document->GetSurfaceId());
	if (!Host || Key.IsEmpty())
	{
		return;
	}

	FInstance& Instance = Instances.Add(Context.GetContextRow());
	Instance.Context = &Context;
	Instance.Provider = Host->Provider;
	Instance.Key = Key;
	Instance.ShowKey = Host->ShowKey;
	Instance.RequestClose = Host->RequestClose;
	Instance.Navigate = MakeFeatureNavigator(Context.GetScopeRow());

	// The menu bar the pane's menus are generated as, which the feature's menus go on.
	const FFeatureOrchestratorHostScope* OrchestratorHost = Context.GetStorage()->GetScopeData<FFeatureOrchestratorHostScope>(Context.GetScopeRow());
	Instance.MenuBarName = OrchestratorHost && !OrchestratorHost->MenuBarName.IsNone() ? OrchestratorHost->MenuBarName : DefaultMenuBarName;
	Apply(Instance);
}

TSharedPtr<UE::A2UI::SA2UISurfacePanel> FA2UIFeatureFactory::FindCommandPanel(UE::Editor::DataStorage::RowHandle ContextRow) const
{
	const FInstance* Instance = Instances.Find(ContextRow);
	return Instance ? Instance->CommandPanel : nullptr;
}

void FA2UIFeatureFactory::RemoveAvailability(IFeatureContext& Context) const
{
	FInstance Instance;
	if (Instances.RemoveAndCopyValue(Context.GetContextRow(), Instance))
	{
		Withdraw(Instance);
	}
}

bool FA2UIFeatureFactory::IsContextuallyRelevant(const IFeatureContext& Context) const
{
	GetRevision()->Get();
	const TSharedPtr<FJsonValue> Relevant = Document->GetDefinition()->TryGetField(TEXT("relevant"));
	const FA2UIFeatureHostScope* Host = FindHostScope(Context);
	const FString Key = FindKey(Context, Document->GetSurfaceId());
	return Relevant.IsValid() && !Key.IsEmpty() && EvaluateCondition(Relevant, *Host->Provider, Key, false);
}

void FA2UIFeatureFactory::ShowContextually(IFeatureContext& Context) const
{
	for (const FName TabId : FeatureJson::GetNames(*Document->GetDefinition(), TEXT("contextualTabs")))
	{
		Context.OpenTab(TabId);
	}
}

void FA2UIFeatureFactory::HideContextually(IFeatureContext& Context) const
{
	for (const FName TabId : FeatureJson::GetNames(*Document->GetDefinition(), TEXT("contextualTabs")))
	{
		Context.CloseTab(TabId);
	}
}

void FA2UIFeatureFactory::HandleDocumentChanged() const
{
	// What the panes have follows the file. Whether they still have the feature is the orchestrator's to say: the
	// registry moves the revision, which IsAvailable reads.
	for (TPair<UE::Editor::DataStorage::RowHandle, FInstance>& Entry : Instances)
	{
		if (!Document->IsRemoved())
		{
			Apply(Entry.Value);
		}
	}
}

void FA2UIFeatureFactory::Apply(FInstance& Instance) const
{
	if (!Instance.Context || !Instance.Provider.IsValid())
	{
		return;
	}

	IFeatureContext& Context = *Instance.Context;
	const TSharedRef<FJsonObject>& Definition = Document->GetDefinition();
	const FString FeatureId = Document->GetFeatureId().ToString();
	const TSharedRef<UE::A2UI::IA2UISurfaceProvider> Provider = Instance.Provider.ToSharedRef();
	const TSharedRef<FFeatureDocument> Source = Document;
	const FString Key = Instance.Key;
	const TFunction<void(const FString&)> ShowKey = Instance.ShowKey;
	const TFunction<void()> RequestClose = Instance.RequestClose;
	const UE::A2UI::FA2UINavigate Navigate = Instance.Navigate;

	// Tabs: each draws one root of the feature's components for the key.
	TArray<FName> Tabs;
	for (const TSharedRef<FJsonObject>& Tab : FeatureJson::GetObjects(*Definition, TEXT("tabs")))
	{
		const FString TabId = FeatureJson::GetString(*Tab, TEXT("id"));
		const FString Root = FeatureJson::GetString(*Tab, TEXT("root"));
		if (TabId.IsEmpty() || Root.IsEmpty())
		{
			UE_LOGF(LogTemp, Warning, "A2UI Features: a tab of '%ls' has no id or root; skipped.", *FeatureId);
			continue;
		}

		const FString Title = FeatureJson::GetString(*Tab, TEXT("title"));
		Tabs.Add(FName(*TabId));
		Context.RegisterTab(FTabRegistration
		{
			.TabId = FName(*TabId),
			.DisplayName = FText::FromString(Title.IsEmpty() ? TabId : Title),
			.ToolTip = FText::FromString(FeatureJson::GetString(*Tab, TEXT("tooltip"))),
			.Icon = UE::A2UI::FindSlateIcon(FeatureJson::GetString(*Tab, TEXT("icon")), Provider->GetIcon()),
			.Placement = FeatureJson::ReadPlacement(*Tab),
			.CreateContent = [Provider, Source, Key, Root, ShowKey, RequestClose, Navigate]() -> TSharedRef<SWidget>
			{
				return SNew(UE::A2UI::SA2UISurfacePanel)
					.Provider(Provider)
					.ComponentSource(Source)
					.Key(Key)
					.RootComponentId(Root)
					.bRootRequired(true)
					.Navigate(Navigate)
					.OnKeyPicked_Lambda([ShowKey](const FString& PickedKey)
					{
						if (ShowKey)
						{
							ShowKey(PickedKey);
						}
					})
					.OnCloseRequested_Lambda([RequestClose]()
					{
						if (RequestClose)
						{
							RequestClose();
						}
					});
			},
		});
	}
	for (const FName Previous : Instance.Tabs)
	{
		if (!Tabs.Contains(Previous))
		{
			Context.UnregisterTab(Previous);
		}
	}
	Instance.Tabs = MoveTemp(Tabs);

	// Menus and toolbar entries bind and act through a panel of the feature's components that is never shown.
	const TArray<TSharedPtr<FJsonValue>>* MenuValues = nullptr;
	const bool bHasMenus = Definition->TryGetArrayField(TEXT("menus"), MenuValues) && !MenuValues->IsEmpty();
	const TSharedPtr<FJsonObject>* ToolbarObject = nullptr;
	const bool bHasToolbar = Definition->TryGetObjectField(TEXT("toolbar"), ToolbarObject);
	if ((bHasMenus || bHasToolbar) && !Instance.CommandPanel.IsValid())
	{
		Instance.CommandPanel = SNew(UE::A2UI::SA2UISurfacePanel)
			.Provider(Provider)
			.ComponentSource(Source)
			.Key(Key)
			.Navigate(Navigate)
			.OnKeyPicked_Lambda([ShowKey](const FString& PickedKey)
			{
				if (ShowKey)
				{
					ShowKey(PickedKey);
				}
			})
			.OnCloseRequested_Lambda([RequestClose]()
			{
				if (RequestClose)
				{
					RequestClose();
				}
			});
	}
	const TSharedPtr<UE::A2UI::SA2UISurfacePanel> Panel = Instance.CommandPanel;

	// One contribution per menu: the menu bar's entries, each menu's sections, each toolbar's section.
	TArray<FMenuContribution> Contributions;
	if (bHasMenus && Panel.IsValid() && !Instance.MenuBarName.IsNone())
	{
		const FName MenuBarSection(*FString::Printf(TEXT("%s.Menus"), *FeatureId));
		FToolMenuSection BarSection;
		BarSection.InitSection(MenuBarSection, TAttribute<FText>(), FToolMenuInsert());

		// The editor menus a menu shows by name ({toolMenu}) are drawn as A2UI draws them.
		const TSharedRef<UE::A2UI::SA2UISurface> Surface = Panel->GetSurface();
		const TArray<UE::A2UI::FA2UIMenuBarMenu> BarMenus = UE::A2UI::GetMenuBarMenus(
			UE::A2UI::FA2UIBuildContext{ FeatureJson::MakeBarComponent(TEXT("MenuBar"), TEXT("menus"), *MenuValues), FString(), Surface->GetModel(), *Surface });
		const TArray<TSharedRef<FJsonObject>> MenuObjects = FeatureJson::GetObjects(*Definition, TEXT("menus"));
		for (int32 Index = 0; Index < MenuObjects.Num() && Index < BarMenus.Num(); ++Index)
		{
			const UE::A2UI::FA2UIMenuBarMenu& BarMenu = BarMenus[Index];
			const UE::A2UI::FA2UIBuildContext MenuItem = FeatureMenus::MakeItemContext(MenuObjects[Index], Panel);
			const FName MenuName = FeatureMenus::MakeEntryName(MenuItem, FeatureId + TEXT(".Menu"), Index);
			const TAttribute<FText> Label = FeatureMenus::Hold(MenuItem.TextAttribute(TEXT("label")), Panel);
			const TAttribute<FText> ToolTip = FeatureMenus::Hold(MenuItem.TextAttribute(TEXT("tooltip")), Panel);

			// A Window menu only places the pane's own, which takes its place.
			if (MenuName == WindowMenuName || BarMenu.ToolMenu == TEXT("MainFrame.MainMenu.Window"))
			{
				BarSection.AddEntry(FToolMenuEntry::InitSubMenu(WindowMenuName, Label, ToolTip, FNewToolMenuChoice()));
				continue;
			}

			if (BarMenu.MakeMenu)
			{
				BarSection.AddEntry(FToolMenuEntry::InitSubMenu(MenuName, Label, ToolTip, FNewToolMenuChoice(FOnGetContent::CreateLambda([MakeMenu = BarMenu.MakeMenu, Panel]()
				{
					return MakeMenu(nullptr);
				}))));
				continue;
			}

			// A menu of items is a submenu ToolMenus names "<menu bar>.<label>", which the items are contributed to.
			BarSection.AddEntry(FToolMenuEntry::InitSubMenu(MenuName, Label, ToolTip, FNewToolMenuChoice()));
			FMenuContribution& MenuContribution = Contributions.AddDefaulted_GetRef();
			MenuContribution.ContributionId = FName(*FString::Printf(TEXT("%s.Menu.%s"), *FeatureId, *MenuName.ToString()));
			MenuContribution.Location = UToolMenus::JoinMenuPaths(Instance.MenuBarName, MenuName);
			FeatureMenus::AddMenuItems(MenuContribution.Sections, FName(*FeatureId), FeatureJson::GetObjects(*MenuObjects[Index], TEXT("items")), Panel, FeatureId);
		}

		FMenuContribution& BarContribution = Contributions.AddDefaulted_GetRef();
		BarContribution.ContributionId = FName(*FString::Printf(TEXT("%s.MenuBar"), *FeatureId));
		BarContribution.Location = Instance.MenuBarName;
		BarContribution.Sections.Add(MoveTemp(BarSection));
	}

	if (bHasToolbar && Panel.IsValid())
	{
		// Each key names a toolbar location, which the host gives meaning to: the feature only passes it on.
		for (const TPair<FJsonObject::FStringType, TSharedPtr<FJsonValue>>& Location : (*ToolbarObject)->Values)
		{
			// The items alone, or {section, label, insert: {name, position}, items}, placing the section in the toolbar.
			TArray<TSharedRef<FJsonObject>> Items;
			FToolMenuInsert Insert;
			FName SectionName(*FeatureId);
			FString SectionLabel;
			const TSharedPtr<FJsonObject>* Placed = nullptr;
			if (Location.Key.IsEmpty() || !Location.Value.IsValid())
			{
				continue;
			}
			if (Location.Value->TryGetObject(Placed))
			{
				Items = FeatureJson::GetObjects(**Placed, TEXT("items"));
				const FString Section = FeatureJson::GetString(**Placed, TEXT("section"));
				if (!Section.IsEmpty())
				{
					SectionName = FName(*Section);
				}
				SectionLabel = FeatureJson::GetString(**Placed, TEXT("label"));
				const TSharedPtr<FJsonObject>* InsertObject = nullptr;
				if ((*Placed)->TryGetObjectField(TEXT("insert"), InsertObject))
				{
					Insert = FeatureMenus::ReadInsert(**InsertObject);
				}
			}
			else
			{
				Items = FeatureJson::GetObjects(**ToolbarObject, *Location.Key);
			}
			if (Items.IsEmpty())
			{
				continue;
			}

			FToolMenuSection Section = FeatureMenus::MakeToolbarSection(SectionName, Items, Panel, FeatureId);
			Section.InsertPosition = Insert;
			if (!SectionLabel.IsEmpty())
			{
				Section.Label = FText::FromString(SectionLabel);
			}

			FMenuContribution& ToolbarContribution = Contributions.AddDefaulted_GetRef();
			ToolbarContribution.ContributionId = FName(*FString::Printf(TEXT("%s.Toolbar.%s"), *FeatureId, *Location.Key));
			ToolbarContribution.Location = FName(*Location.Key);
			ToolbarContribution.Sections.Add(MoveTemp(Section));
		}
	}

	TArray<FName> ContributionIds;
	for (FMenuContribution& Contribution : Contributions)
	{
		ContributionIds.Add(Contribution.ContributionId);
		Context.RegisterMenuContribution(MoveTemp(Contribution));
	}
	for (const FName Previous : Instance.MenuContributions)
	{
		if (!ContributionIds.Contains(Previous))
		{
			Context.UnregisterMenuContribution(Previous);
		}
	}
	Instance.MenuContributions = MoveTemp(ContributionIds);
}

void FA2UIFeatureFactory::Withdraw(FInstance& Instance) const
{
	if (Instance.Context)
	{
		for (const FName TabId : Instance.Tabs)
		{
			Instance.Context->UnregisterTab(TabId);
		}
		for (const FName ContributionId : Instance.MenuContributions)
		{
			Instance.Context->UnregisterMenuContribution(ContributionId);
		}
	}
	Instance = FInstance();
}

}
