// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SEntityPrefabClassSettings.h"

#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "EntityPrefab.h"
#include "EntityPrefabVersePathRow.h"
#include "Internationalization/Text.h"
#include "SceneGraphEditorUtil.h"
#include "Styling/AppStyle.h"
#include "TedsVersePathAccess.h"
#include "TedsVersePathRegistry.h"
#include "UObject/Class.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SInvalidationPanel.h"
#include "Widgets/SVerseAccessSpecifierCombo.h"
#include "Widgets/SVerseScopeGrantsList.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "EntityPrefabClassSettings"

void SEntityPrefabClassSettings::Construct(const FArguments& InArgs)
{
	Storage = InArgs._Storage;
	WeakPrefab = InArgs._Prefab;
	WeakGeneratedClass = InArgs._GeneratedClass;
	bEditingEnabled = InArgs._bEditingEnabled;

	// Since we're not using a real DetailsCustomization here, add some useful padding/bg colors to add table like row/column outlines
	const FMargin LabelGridLinePadding(0.f, 0.f, 1.f, 1.f);
	const FMargin ValueGridLinePadding(0.f, 0.f, 0.f, 1.f);
	const FMargin LabelContentPadding(20.f, 4.f, 10.f, 4.f);
	const FMargin ValueContentPadding(12.f, 2.f, 4.f, 2.f);

	// Resolve the verse row for the opened prefab once. The widgets below cache this
	// row for their lifetime; the row is not expected to change while the tab is open.
	const UE::Editor::DataStorage::RowHandle VerseRow = GetVerseRowForPrefab();
	const bool bHasVerseRow = (Storage != nullptr && Storage->IsRowAvailable(VerseRow));
	const bool bHasConstructAccess = (bHasVerseRow && RowHasConstructorAccess(VerseRow));

	// Read and Construct Access rows share one condition: both are meaningless without a prefab class.
	// The edited prefab doesn't change for the lifetime of this panel, so this doesn't need to be live.
	const EVisibility AccessRowVisibility = (GetGeneratedClass() != nullptr) ? EVisibility::Visible : EVisibility::Collapsed;

	// Scope-list rows only appear when (a) the row supports the verb and (b) the current
	// access value for that verb is Scoped. When the row isn't supported the conditions
	// can't change at runtime, so we return a static Collapsed attribute and skip the
	// per-tick lambda entirely. Otherwise the lambda re-reads the column on each tick;
	// column reads are hash lookups so this is cheap.
	UE::Editor::DataStorage::ICoreProvider* StorageForVisibility = Storage;
	auto MakeScopedVisibility = [StorageForVisibility, VerseRow](EVerseAccessSpecifierComboVerb Verb, bool bRowSupported) -> TAttribute<EVisibility>
		{
			if (!bRowSupported)
			{
				return TAttribute<EVisibility>(EVisibility::Collapsed);
			}
			return TAttribute<EVisibility>::Create(TAttribute<EVisibility>::FGetter::CreateLambda(
				[StorageForVisibility, VerseRow, Verb]()
					{
						return SVerseAccessSpecifierCombo::ReadAccessValue(StorageForVisibility, VerseRow, Verb) == TOptional<EVerseAccessLevel>(EVerseAccessLevel::Scoped)
							? EVisibility::Visible
							: EVisibility::Collapsed;
					}));
		};
	const TAttribute<EVisibility> ReadScopesRowVisibility = MakeScopedVisibility(EVerseAccessSpecifierComboVerb::Read, bHasVerseRow);
	const TAttribute<EVisibility> ConstructScopesRowVisibility = MakeScopedVisibility(EVerseAccessSpecifierComboVerb::Construct,
		bHasConstructAccess);

	// Each widget below opens its own FScopedTransaction around the TEDS write and calls
	// Prefab->Modify() inside that scope, so dirtying and undo registration happen at the
	// write site. The widgets receive a WeakObjectPtr<UEntityPrefab> argument so they can
	// reach the prefab without a callback hop through the toolkit.
	const TWeakObjectPtr<UEntityPrefab> Prefab = WeakPrefab;

	// Mirrors SVerseAccessSpecifierCombo::IsEditable.
	const bool bCanEditAccess = bHasVerseRow && Prefab.IsValid();

	ChildSlot
	[
#if UE_SLATE_WITH_DYNAMIC_INVALIDATION
		SNew(SInvalidationPanel)
		.UseDynamicInvalidation(true)
		[
#endif
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			[
				// Scoped grant lists can grow past the tab's height
				SNew(SScrollBox)

				// Generic Settings Header at the top of Dock Tab
				+ SScrollBox::Slot()
				.AutoSize()
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryTop"))
					.Padding(FMargin(6.f, 4.f, 6.f, 4.f))
					[
						SNew(STextBlock)
						.Text(LOCTEXT("PrefabEditor_SettingsCategory", "Settings"))
						.TextStyle(FAppStyle::Get(), "DetailsView.CategoryTextStyle")
					]
				]

				// Table of Class Settings properties styled similarly to a standard IDetailsViewCustomization panel
				+ SScrollBox::Slot()
				.AutoSize()
				[
					SNew(SBorder)
					.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
					.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Recessed"))
					.Padding(FMargin(0.f, 1.f, 0.f, 0.f))
					[
						SNew(SGridPanel)
						.FillColumn(1, 1.f)

						+ SGridPanel::Slot(0, 0)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(LabelGridLinePadding)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(LabelContentPadding)
								[
									SNew(STextBlock)
									.Text(LOCTEXT("PrefabEditor_NameLabel", "Name"))
									.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
								]
							]
						]

						+ SGridPanel::Slot(1, 0)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(ValueGridLinePadding)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(ValueContentPadding)
								[
									SNew(SEditableTextBox)
									.Text(this, &SEntityPrefabClassSettings::GetPrefabName)
									.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
									.IsEnabled(false)
								]
							]
						]

						+ SGridPanel::Slot(0, 1)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(LabelGridLinePadding)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(LabelContentPadding)
								[
									SNew(STextBlock)
									.Text(LOCTEXT("PrefabEditor_SuperclassLabel", "Superclass"))
									.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
								]
							]
						]

						+ SGridPanel::Slot(1, 1)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(ValueGridLinePadding)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(ValueContentPadding)
								[
									SNew(SHorizontalBox)

									+ SHorizontalBox::Slot()
									.AutoWidth()
									[
										SNew(SEditableTextBox)
										.Text(this, &SEntityPrefabClassSettings::GetPrefabSuperclassName)
										.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
										.IsReadOnly(true)
										.IsEnabled(false)
									]

									+ SHorizontalBox::Slot()
									.AutoWidth()
									.VAlign(VAlign_Center)
									.Padding(FMargin(12.f, 0.f, 0.f, 0.f))
									[
										SNew(SHyperlink)
										.Text(LOCTEXT("PrefabEditor_OpenSuperclassPrefabLabel", "Open Prefab"))
										.ToolTipText(LOCTEXT("PrefabEditor_OpenSuperclassPrefab_ToolTip", "Click to open the superclass prefab asset in the Prefab Editor."))
										.Style(FAppStyle::Get(), "Common.GotoBlueprintHyperlink")
										.OnNavigate(this, &SEntityPrefabClassSettings::OpenSuperclassInPrefabEditor)
										.Visibility_Lambda([this]()
										{
											// Link is hidden when there's no superclass, or the superclass is a native (non-Blueprint) type with no asset to open
											return CanOpenSuperclassInPrefabEditor() ? EVisibility::Visible : EVisibility::Hidden;
										})
									]
								]
							]
						]

						// Row 2: Access (label)
						+ SGridPanel::Slot(0, 2)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(LabelGridLinePadding)
							.Visibility(AccessRowVisibility)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(LabelContentPadding)
								[
									SNew(STextBlock)
									.Text(LOCTEXT("PrefabEditor_ReadAccessLabel", "Access"))
									.ToolTipText(LOCTEXT("PrefabEditor_ReadAccess_ToolTip", "Controls who can see and use this class. PUBLIC: Anyone can access it, including code and content outside this module. INTERNAL: Only code and content in the same module can access it. SCOPED: Works like Internal and also grants access to the Verse paths listed."))
									.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
								]
							]
						]

						// Row 2: Access (value)
						+ SGridPanel::Slot(1, 2)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(ValueGridLinePadding)
							.Visibility(AccessRowVisibility)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(ValueContentPadding)
								[
									SNew(SVerseAccessSpecifierCombo)
									.Storage(Storage)
									.VerseRow(VerseRow)
									.Verb(EVerseAccessSpecifierComboVerb::Read)
									.Prefab(WeakPrefab)
								]
							]
						]

						// Row 3: Read scope grants (label)
						+ SGridPanel::Slot(0, 3)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(LabelGridLinePadding)
							.Visibility(ReadScopesRowVisibility)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(LabelContentPadding)
								[
									SNew(STextBlock)
									.Text(LOCTEXT("PrefabEditor_ReadScopedToLabel", "Scoped To"))
									.ToolTipText(LOCTEXT("PrefabEditor_ReadScopes_ToolTip", "Verse paths of modules that can also see this class, including their submodules."))
									.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
								]
							]
						]

						// Row 3: Read scope grants (value)
						+ SGridPanel::Slot(1, 3)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(ValueGridLinePadding)
							.Visibility(ReadScopesRowVisibility)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(ValueContentPadding)
								[
									SNew(SVerseScopeGrantsList)
									.IsEnabled(bCanEditAccess)
									.Storage(Storage)
									.VerseRow(VerseRow)
									.Verb(EVerseAccessSpecifierComboVerb::Read)
									.Prefab(WeakPrefab)
								]
							]
						]

						// Row 4: Construct Access (label)
						+ SGridPanel::Slot(0, 4)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(LabelGridLinePadding)
							.Visibility(AccessRowVisibility)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(LabelContentPadding)
								[
									SNew(STextBlock)
									.Text(LOCTEXT("PrefabEditor_ConstructAccessLabel", "Construct Access"))
									.ToolTipText(LOCTEXT("PrefabEditor_ConstructAccess_ToolTip", "Controls who can create new instances of this class, such as placing it in a level or adding it as a component. Restricted by Access, where code that can't access the class can't construct it, even if Construct Access is broader."))
									.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
								]
							]
						]

						// Row 4: Construct Access (value)
						+ SGridPanel::Slot(1, 4)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(ValueGridLinePadding)
							.Visibility(AccessRowVisibility)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(ValueContentPadding)
								[
									SNew(SVerseAccessSpecifierCombo)
									.Storage(Storage)
									.VerseRow(VerseRow)
									.Verb(EVerseAccessSpecifierComboVerb::Construct)
									.Prefab(WeakPrefab)
								]
							]
						]

						// Row 5: Construct scope grants (label)
						+ SGridPanel::Slot(0, 5)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(LabelGridLinePadding)
							.Visibility(ConstructScopesRowVisibility)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(LabelContentPadding)
								[
									SNew(STextBlock)
									.Text(LOCTEXT("PrefabEditor_ConstructScopedToLabel", "Scoped To"))
									.ToolTipText(LOCTEXT("PrefabEditor_ConstructScopes_ToolTip", "Verse paths of modules that can also construct this class, including their submodules."))
									.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
								]
							]
						]

						// Row 5: Construct scope grants (value)
						+ SGridPanel::Slot(1, 5)
						.HAlign(HAlign_Fill)
						.VAlign(VAlign_Fill)
						[
							SNew(SBox)
							.Padding(ValueGridLinePadding)
							.Visibility(ConstructScopesRowVisibility)
							[
								SNew(SBorder)
								.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryMiddle"))
								.BorderBackgroundColor(FAppStyle::Get().GetSlateColor("Colors.Panel"))
								.HAlign(HAlign_Left)
								.VAlign(VAlign_Center)
								.Padding(ValueContentPadding)
								[
									SNew(SVerseScopeGrantsList)
									.IsEnabled(bCanEditAccess)
									.Storage(Storage)
									.VerseRow(VerseRow)
									.Verb(EVerseAccessSpecifierComboVerb::Construct)
									.Prefab(WeakPrefab)
								]
							]
						]
					]
				]
			]
#if UE_SLATE_WITH_DYNAMIC_INVALIDATION
		]
#endif
	];
}

UClass* SEntityPrefabClassSettings::GetGeneratedClass() const
{
	if (const UEntityPrefab* Prefab = WeakPrefab.Get())
	{
		return Prefab->GeneratedClass;
	}
	return WeakGeneratedClass.Get();
}

FText SEntityPrefabClassSettings::GetPrefabName() const
{
	if (const UEntityPrefab* Prefab = WeakPrefab.Get())
	{
		return FText::FromString(Prefab->GetName());
	}
	// Cooked prefabs are edited through their generated class
	return UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(WeakGeneratedClass.Get());
}

FText SEntityPrefabClassSettings::GetPrefabSuperclassName() const
{
	if (const UClass* GeneratedClass = GetGeneratedClass())
	{
		if (UClass* SuperClass = GeneratedClass->GetSuperClass())
		{
			return UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(SuperClass);
		}
	}
	return FText::GetEmpty();
}

void SEntityPrefabClassSettings::OpenSuperclassInPrefabEditor() const
{
	if (const UClass* GeneratedClass = GetGeneratedClass())
	{
		UE::SceneGraphEditorUtil::OpenPrefabClassEditor(GeneratedClass->GetSuperClass());
	}
}

bool SEntityPrefabClassSettings::CanOpenSuperclassInPrefabEditor() const
{
	if (const UClass* GeneratedClass = GetGeneratedClass())
	{
		return UE::SceneGraphEditorUtil::CanOpenPrefabClassEditor(GeneratedClass->GetSuperClass());
	}
	return false;
}

UE::Editor::DataStorage::RowHandle SEntityPrefabClassSettings::GetVerseRowForPrefab() const
{
	using namespace UE::Editor::DataStorage;

	if (Storage == nullptr)
	{
		return InvalidRowHandle;
	}

	RowHandle Row = InvalidRowHandle;
	const UEntityPrefab* Prefab = WeakPrefab.Get();
	if (Prefab != nullptr && bEditingEnabled)
	{
		// If the project loaded with a failed Verse compile and a prefab that was never cooked it possible there is no row for it.
		// To ensure access specifiers are still editable, create the row if it is missing.  The incorrect access specifier could be the reason for the failure in the first place.
		// Normal happy path will find the existing one.
		Row = UE::EntityPrefabEditor::FindOrCreateVersePathRow(*Storage, *Prefab);
	}
	else if (const UClass* GeneratedClass = GetGeneratedClass())
	{
		// View-only prefabs (cooked, or in a cooked-for-editor package) can't have their access edited, and their rows come from cooked
		// data, so only look the row up.
		Row = ResolveClassVersePathRow(*Storage, *GeneratedClass).GetValueOr(FTedsRowHandle{});
	}

	const EVersePathKind Kind = GetVersePathKind(*Storage, Row).GetValueOr(EVersePathKind::Undetermined);
	if (Kind != EVersePathKind::Class && Kind != EVersePathKind::Interface)
	{
		return InvalidRowHandle;
	}

	return Row;
}

bool SEntityPrefabClassSettings::RowHasConstructorAccess(UE::Editor::DataStorage::RowHandle Row) const
{
	using namespace UE::Editor::DataStorage;

	if (Storage == nullptr)
	{
		return false;
	}
	return GetVersePathAccess(*Storage, Row, EVersePathAccessSetting::Construct).HasValue();
}

#undef LOCTEXT_NAMESPACE
