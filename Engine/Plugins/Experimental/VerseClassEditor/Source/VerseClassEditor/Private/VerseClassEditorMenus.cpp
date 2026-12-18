// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassEditorMenus.h"

#include "Framework/MultiBox/MultiBoxDefs.h"
#include "SVerseClassEditor.h"
#include "TedsNavigationContextMenus.h"
#include "Textures/SlateIcon.h"
#include "ToolMenu.h"
#include "ToolMenus.h"
#include "VerseClassEditorData.h"
#include "VerseClassEditorModule.h"
#include "VerseClassEditorStyle.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseClassEditorMenus)

#define LOCTEXT_NAMESPACE "VerseClassEditorMenus"

namespace UE::VerseClassEditor::Menus
{

namespace Private
{
	const FName OwnerName("VerseClassEditor");

	/** A native entry, built for the document tab the toolbar is generated for. */
	FToolMenuEntry MakeEditorEntry(FName Name, TFunction<void(SVerseClassEditor&, FToolMenuSection&)> Build)
	{
		return FToolMenuEntry::InitDynamicEntry(Name, FNewToolMenuSectionDelegate::CreateLambda([Build = MoveTemp(Build)](FToolMenuSection& Section)
		{
			const UVerseClassEditorMenuContext* Context = Section.FindContext<UVerseClassEditorMenuContext>();
			if (const TSharedPtr<SVerseClassEditor> Editor = Context ? Context->Editor.Pin() : nullptr)
			{
				Build(*Editor, Section);
			}
		}));
	}

	/** The Verse path of the class a right-clicked breadcrumb stands for, empty when it isn't one. */
	FString GetBreadcrumbClassPath(const FToolMenuContext& InContext)
	{
		const UTedsNavigationBreadcrumbMenuContext* Context = InContext.FindContext<UTedsNavigationBreadcrumbMenuContext>();
		return Context && Context->IsValid() ? GetClassPath(*Context->DataStorage, Context->TargetRow) : FString();
	}
}

void RegisterToolbar()
{
	UToolMenus* ToolMenus = UToolMenus::TryGet();
	if (!ToolMenus || ToolMenus->IsMenuRegistered(ToolbarName))
	{
		return;
	}

	FToolMenuOwnerScoped OwnerScoped(Private::OwnerName);
	UToolMenu* Toolbar = ToolMenus->RegisterMenu(ToolbarName, NAME_None, EMultiBoxType::SlimHorizontalToolBar);
	Toolbar->StyleName = "AssetEditorToolbar";

	// Navigation: Open Tabs, then back, forward and the breadcrumbs.
	FToolMenuSection& Navigation = Toolbar->AddSection(NavigationSection);
	Navigation.AddEntry(Private::MakeEditorEntry(OpenTabsEntry, [](SVerseClassEditor& Editor, FToolMenuSection& Section)
	{
		Section.AddEntry(FToolMenuEntry::InitComboButton(
			OpenTabsEntry,
			FUIAction(),
			FNewToolMenuChoice(FOnGetContent::CreateSP(&Editor, &SVerseClassEditor::MakeOpenTabsMenu)),
			LOCTEXT("OpenTabs", "Open Tabs"),
			LOCTEXT("OpenTabsToolTip", "The Verse classes open in any Verse Class Editor tab. Pick one to show it here."),
			FSlateIcon(FVerseClassEditorStyle::GetStyleSetName(), FVerseClassEditorStyle::OpenTabsIconName)));
	}));

	Navigation.AddEntry(Private::MakeEditorEntry(NavigationBarEntry, [](SVerseClassEditor& Editor, FToolMenuSection& Section)
	{
		FToolMenuEntry Entry = FToolMenuEntry::InitWidget(NavigationBarEntry, Editor.MakeNavigationBar(), FText::GetEmpty(), true, false, true);
		Entry.WidgetData.StyleParams.SizeRule = FSizeParam::SizeRule_Stretch;
		Section.AddEntry(Entry);
	}));

	// Last, so a contribution that names no position goes before it.
	Toolbar->AddSection(SpacesSection, TAttribute<FText>(), FToolMenuInsert(NAME_None, EToolMenuInsertType::Last)).AddEntry(Private::MakeEditorEntry(SpacesSection, [](SVerseClassEditor& Editor, FToolMenuSection& Section)
	{
		Section.AddEntry(FToolMenuEntry::InitWidget(SpacesSection, Editor.MakeSpacePicker(), FText::GetEmpty(), true, false, true));
	}));
}

void RegisterBreadcrumbMenu()
{
	UToolMenus* ToolMenus = UToolMenus::TryGet();
	if (!ToolMenus || ToolMenus->IsMenuRegistered(BreadcrumbMenuName))
	{
		return;
	}

	FToolMenuOwnerScoped OwnerScoped(Private::OwnerName);

	// Keeps the default entries (Copy Path, Close) by inheriting them; the class's own entries go first.
	UToolMenu* Menu = ToolMenus->RegisterMenu(BreadcrumbMenuName, UTedsNavigationBreadcrumbMenuContext::GetDefaultMenuName());
	FToolMenuSection& Tabs = Menu->AddSection(
		BreadcrumbTabsSection,
		LOCTEXT("BreadcrumbTabsSection", "Verse Class"),
		FToolMenuInsert(UTedsNavigationBreadcrumbMenuContext::TargetSectionName, EToolMenuInsertType::Before));

	Tabs.AddMenuEntry(
		TEXT("OpenInNewTab"),
		LOCTEXT("OpenInNewTab", "Open in New Tab"),
		LOCTEXT("OpenInNewTabToolTip", "Show this class in a new Verse Class Editor tab."),
		FSlateIcon(),
		FToolUIAction(
			FToolMenuExecuteAction::CreateLambda([](const FToolMenuContext& InContext)
			{
				const FString ClassPath = Private::GetBreadcrumbClassPath(InContext);
				if (!ClassPath.IsEmpty() && FVerseClassEditorModule::IsAvailable())
				{
					FVerseClassEditorModule::Get().OpenEditor(ClassPath, EOpenMode::NewTab);
				}
			}),
			FToolMenuCanExecuteAction::CreateLambda([](const FToolMenuContext& InContext)
			{
				return !Private::GetBreadcrumbClassPath(InContext).IsEmpty();
			}),
			FToolMenuGetActionCheckState()));
}

void UnregisterMenus()
{
	UToolMenus::UnregisterOwner(Private::OwnerName);
	if (UToolMenus* ToolMenus = UToolMenus::TryGet())
	{
		ToolMenus->RemoveMenu(ToolbarName);
		ToolMenus->RemoveMenu(BreadcrumbMenuName);
	}
}

}

#undef LOCTEXT_NAMESPACE
