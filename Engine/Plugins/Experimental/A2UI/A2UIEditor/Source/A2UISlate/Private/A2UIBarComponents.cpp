// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIBars.h"

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/MultiBoxDefs.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Misc/Attribute.h"
#include "Styling/AppStyle.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "Textures/SlateIcon.h"
#include "UObject/NameTypes.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SWidget.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::A2UI
{

static FA2UIComponentBuilder GToolMenuEntryBuilder;
static TFunction<TSharedRef<SWidget>(const FA2UIBuildContext&, const TSharedPtr<FTabManager>&)> GToolMenuBuilder;

void SetToolMenuEntryBuilder(FA2UIComponentBuilder Builder)
{
	GToolMenuEntryBuilder = MoveTemp(Builder);
}

void SetToolMenuBuilder(TFunction<TSharedRef<SWidget>(const FA2UIBuildContext&, const TSharedPtr<FTabManager>&)> Builder)
{
	GToolMenuBuilder = MoveTemp(Builder);
}

static TArray<TSharedRef<FJsonObject>> GetObjectArray(const FJsonObject& Owner, const TCHAR* Property)
{
	TArray<TSharedRef<FJsonObject>> Objects;
	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (Owner.TryGetArrayField(Property, Values))
	{
		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (Value.IsValid() && Value->TryGetObject(Object))
			{
				Objects.Add(Object->ToSharedRef());
			}
		}
	}
	return Objects;
}

static FSlateIcon FindSlateIconByBrush(const FString& BrushName)
{
	if (BrushName.IsEmpty())
	{
		return FSlateIcon();
	}

	const FName Name(*BrushName);
	if (FAppStyle::Get().GetOptionalBrush(Name, nullptr, nullptr) != nullptr)
	{
		return FSlateIcon(FAppStyle::GetAppStyleSetName(), Name);
	}

	FName StyleSetName;
	FSlateStyleRegistry::IterateAllStyles([&StyleSetName, Name](const ISlateStyle& Style)
	{
		if (Style.GetOptionalBrush(Name, nullptr, nullptr) != nullptr)
		{
			StyleSetName = Style.GetStyleSetName();
		}
		return StyleSetName.IsNone();
	});
	return StyleSetName.IsNone() ? FSlateIcon() : FSlateIcon(StyleSetName, Name);
}

static FUIAction MakeItemAction(const FA2UIBuildContext& Item)
{
	const TAttribute<bool> Enabled = Item.BoolAttribute(TEXT("enabled"), true);
	return FUIAction(
		FExecuteAction::CreateLambda([Item]()
		{
			RunClickAction(Item);
		}),
		FCanExecuteAction::CreateLambda([Enabled]()
		{
			return Enabled.Get();
		}));
}

static TAttribute<EVisibility> ItemVisibility(const FA2UIBuildContext& Item)
{
	const TAttribute<bool> Visible = Item.BoolAttribute(TEXT("visible"), true);
	return TAttribute<EVisibility>::CreateLambda([Visible]()
	{
		return Visible.Get() ? EVisibility::Visible : EVisibility::Collapsed;
	});
}

static void FillMenu(FMenuBuilder& MenuBuilder, const FA2UIBuildContext& Owner, const TArray<TSharedRef<FJsonObject>>& Items, const TFunction<void(FMenuBuilder&)>& WindowMenu)
{
	bool bSectionOpen = false;
	for (const TSharedRef<FJsonObject>& Item : Items)
	{
		const FA2UIBuildContext ItemContext{ Item, Owner.ScopePath, Owner.Model, Owner.Surface };
		if (!ItemContext.BoolAttribute(TEXT("visible"), true).Get())
		{
			continue;
		}
		if (ItemContext.GetBool(TEXT("separator"), false))
		{
			MenuBuilder.AddMenuSeparator();
			continue;
		}
		if (ItemContext.HasProperty(TEXT("heading")))
		{
			if (bSectionOpen)
			{
				MenuBuilder.EndSection();
			}
			MenuBuilder.BeginSection(NAME_None, ItemContext.TextAttribute(TEXT("heading")));
			bSectionOpen = true;
			continue;
		}
		if (ItemContext.GetBool(TEXT("window"), false))
		{
			if (WindowMenu)
			{
				WindowMenu(MenuBuilder);
			}
			continue;
		}
		if (Item->HasField(TEXT("items")))
		{
			const TArray<TSharedRef<FJsonObject>> SubItems = GetObjectArray(*Item, TEXT("items"));
			MenuBuilder.AddSubMenu(
				ItemContext.TextAttribute(TEXT("label")),
				ItemContext.TextAttribute(TEXT("tooltip")),
				FNewMenuDelegate::CreateLambda([ItemContext, SubItems, WindowMenu](FMenuBuilder& SubMenuBuilder)
				{
					FillMenu(SubMenuBuilder, ItemContext, SubItems, WindowMenu);
				}),
				false,
				FindSlateIconByBrush(ItemContext.GetString(TEXT("icon"))));
			continue;
		}
		MenuBuilder.AddMenuEntry(
			ItemContext.TextAttribute(TEXT("label")),
			ItemContext.TextAttribute(TEXT("tooltip")),
			FindSlateIconByBrush(ItemContext.GetString(TEXT("icon"))),
			MakeItemAction(ItemContext));
	}
	if (bSectionOpen)
	{
		MenuBuilder.EndSection();
	}
}

void BuildMenuBar(const FA2UIBuildContext& Context, FMenuBarBuilder& Builder, TFunction<void(FMenuBuilder&)> WindowMenu, const TSharedPtr<FTabManager>& TabManager)
{
	const TWeakPtr<FTabManager> WeakTabManager = TabManager;
	for (const TSharedRef<FJsonObject>& Menu : GetObjectArray(*Context.Component, TEXT("menus")))
	{
		const FA2UIBuildContext MenuContext{ Menu, Context.ScopePath, Context.Model, Context.Surface };
		if (MenuContext.HasProperty(TEXT("toolMenu")))
		{
			Builder.AddPullDownMenu(
				MenuContext.TextAttribute(TEXT("label")),
				MenuContext.TextAttribute(TEXT("tooltip")),
				FOnGetContent::CreateLambda([MenuContext, WeakTabManager]() -> TSharedRef<SWidget>
				{
					return GToolMenuBuilder
						? GToolMenuBuilder(MenuContext, WeakTabManager.Pin())
						: StaticCastSharedRef<SWidget>(SNew(STextBlock).Text(NSLOCTEXT("A2UIBars", "NoToolMenuBuilder", "Editor menus need the editor")));
				}));
			continue;
		}

		const TArray<TSharedRef<FJsonObject>> Items = GetObjectArray(*Menu, TEXT("items"));
		Builder.AddPullDownMenu(
			MenuContext.TextAttribute(TEXT("label")),
			MenuContext.TextAttribute(TEXT("tooltip")),
			FNewMenuDelegate::CreateLambda([MenuContext, Items, WindowMenu](FMenuBuilder& MenuBuilder)
			{
				FillMenu(MenuBuilder, MenuContext, Items, WindowMenu);
			}));
	}
}

TArray<FA2UIMenuBarMenu> GetMenuBarMenus(const FA2UIBuildContext& Context, TFunction<void(FMenuBuilder&)> WindowMenu)
{
	TArray<FA2UIMenuBarMenu> Menus;
	for (const TSharedRef<FJsonObject>& Menu : GetObjectArray(*Context.Component, TEXT("menus")))
	{
		const FA2UIBuildContext MenuContext{ Menu, Context.ScopePath, Context.Model, Context.Surface };
		FA2UIMenuBarMenu& Result = Menus.AddDefaulted_GetRef();
		Result.Label = MenuContext.TextAttribute(TEXT("label")).Get();
		Result.ToolTip = MenuContext.TextAttribute(TEXT("tooltip")).Get();

		if (MenuContext.HasProperty(TEXT("toolMenu")))
		{
			Result.ToolMenu = MenuContext.GetString(TEXT("toolMenu"));
			Result.MakeMenu = [MenuContext](const TSharedPtr<FTabManager>& TabManager) -> TSharedRef<SWidget>
			{
				return GToolMenuBuilder
					? GToolMenuBuilder(MenuContext, TabManager)
					: StaticCastSharedRef<SWidget>(SNew(STextBlock).Text(NSLOCTEXT("A2UIBars", "NoToolMenuBuilder", "Editor menus need the editor")));
			};
			continue;
		}

		Result.Populate = [MenuContext, Items = GetObjectArray(*Menu, TEXT("items")), WindowMenu](FMenuBuilder& MenuBuilder)
		{
			FillMenu(MenuBuilder, MenuContext, Items, WindowMenu);
		};
	}
	return Menus;
}

static TSharedRef<SWidget> MakeMenuBar(const FA2UIBuildContext& Context)
{
	FMenuBarBuilder Builder(nullptr);
	BuildMenuBar(Context, Builder);
	return Builder.MakeWidget();
}

void PopulateToolBar(const FA2UIBuildContext& Context, FToolBarBuilder& Builder)
{
	for (const TSharedRef<FJsonObject>& Item : GetObjectArray(*Context.Component, TEXT("items")))
	{
		const FA2UIBuildContext ItemContext{ Item, Context.ScopePath, Context.Model, Context.Surface };
		if (ItemContext.GetBool(TEXT("separator"), false))
		{
			Builder.AddSeparator();
			continue;
		}

		const FString ChildId = ItemContext.GetString(TEXT("child"));
		if (!ChildId.IsEmpty() || ItemContext.HasProperty(TEXT("entry")))
		{
			const TSharedRef<SWidget> Widget = !ChildId.IsEmpty() ? Context.BuildChild(ChildId)
				: GToolMenuEntryBuilder ? GToolMenuEntryBuilder(ItemContext)
				: StaticCastSharedRef<SWidget>(SNew(STextBlock).Text(NSLOCTEXT("A2UIBars", "NoToolMenuEntryBuilder", "Tool menu entries need the editor")));
			Builder.AddWidget(SNew(SBox).VAlign(VAlign_Center).Visibility(ItemVisibility(ItemContext))[Widget]);
			continue;
		}

		Builder.AddToolBarButton(
			MakeItemAction(ItemContext),
			NAME_None,
			ItemContext.TextAttribute(TEXT("label")),
			ItemContext.TextAttribute(TEXT("tooltip")),
			FindSlateIconByBrush(ItemContext.GetString(TEXT("icon"))),
			EUserInterfaceActionType::Button,
			NAME_None,
			ItemVisibility(ItemContext));
	}
}

static TSharedRef<SWidget> MakeToolBar(const FA2UIBuildContext& Context)
{
	FSlimHorizontalToolBarBuilder Builder(nullptr, FMultiBoxCustomization::None);
	const FString Style = Context.GetString(TEXT("style"));
	if (!Style.IsEmpty())
	{
		Builder.SetStyle(&FAppStyle::Get(), FName(*Style));
	}
	PopulateToolBar(Context, Builder);
	return Builder.MakeWidget();
}

void RegisterBarComponents(FA2UICatalog& Catalog)
{
	Catalog.Register(TEXT("MenuBar"), &MakeMenuBar);
	Catalog.Register(TEXT("ToolBar"), &MakeToolBar);
}

} // namespace UE::A2UI
