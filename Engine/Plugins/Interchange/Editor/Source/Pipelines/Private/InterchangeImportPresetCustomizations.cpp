// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InterchangeImportPresetCustomizations.h"

#include "InterchangePipelineFactories.h"
#include "SInterchangeTranslatorSettingsDialog.h"

#include "InterchangeBlueprintPipelineBase.h"
#include "InterchangeImportPresetAsset.h"
#include "InterchangeImportPresetUtilities.h"
#include "InterchangePipelineBase.h"
#include "InterchangePipelineUtilities.h"
#include "InterchangePresetProjectSettings.h"
#include "InterchangePythonPipelineBase.h"
#include "InterchangeProjectSettings.h"
#include "InterchangeTranslatorBase.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "DetailLayoutBuilder.h"
#include "Editor.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailPropertyRow.h"
#include "IStructureDetailsView.h"
#include "Interfaces/IPluginManager.h"
#include "Kismet2/SClassPickerDialog.h"
#include "Logging/LogCategory.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "StructUtils/InstancedStruct.h"
#include "Subsystems/EditorAssetSubsystem.h"
#include "ThumbnailRendering/SceneThumbnailInfo.h"
#include "UObject/SavePackage.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StructOnScope.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Text/STextBlock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(InterchangeImportPresetCustomizations)

DEFINE_LOG_CATEGORY_STATIC(LogInterchangePresetAsset, Log, All);

#define LOCTEXT_NAMESPACE "InterchangeImportPresetCustomizations"

static bool GImportPresetInternalOnly = false;
static FAutoConsoleVariableRef CCvarImportPresetInternalOnly(
	TEXT("Interchange.FeatureFlags.PresetAsset.InternalOnly"),
	GImportPresetInternalOnly,
	TEXT("Whether Interchange Presets are editable."),
	ECVF_Default);

static bool GImportPresetConvertOverrideEnginePresets = false;
static FAutoConsoleVariableRef CCvarImportPresetConvertOverrideEnginePresets(
	TEXT("Interchange.PresetAsset.ConvertOverrideEnginePresets"),
	GImportPresetConvertOverrideEnginePresets,
	TEXT("Whether the PipelineStackToPreset commandlet may create or overwrite the preset assets that live in the Engine's plugins. ")
	TEXT("When false, presets that would go in the Engine's plugins are created in /Game/PresetsFromPipelineStacks instead."),
	ECVF_Default);

namespace UE::Interchange::PresetAsset
{
	TSharedRef<IDetailCustomization> FImportPresetCustomization::MakeInstance()
	{
		return MakeShareable(new FImportPresetCustomization());
	}

	void FImportPresetCustomization::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
	{
		TArray<TWeakObjectPtr<UObject>> EditingObjects;
		DetailBuilder.GetObjectsBeingCustomized(EditingObjects);
		if (!ensure(EditingObjects.Num() > 0))
		{
			return;
		}

		ImportPreset = Cast<UInterchangeImportPresetAsset>(EditingObjects[0].Get());

		if (!ensure(ImportPreset.IsValid()))
		{
			return;
		}

		// Make sure the class of the translator is set
		if (!ensure(ImportPreset->IsEditable()))
		{
			// Someone called the customized detail panel directly :-(
			UE_LOGF(LogInterchangePresetAsset, Warning, "Cannot open detail panel on %ls because it is not editable.", *ImportPreset->GetName());
			return;
		}

		IDetailCategoryBuilder& CategoryBuilder = DetailBuilder.EditCategory("ImportPresetAsset", FText::GetEmpty(), ECategoryPriority::Important);

		{
			CategoryBuilder.AddProperty(GET_MEMBER_NAME_CHECKED(UInterchangeImportPresetAsset, DisplayName));
		}

		{
			IDetailPropertyRow& PropertyRow = CategoryBuilder.AddProperty(GET_MEMBER_NAME_CHECKED(UInterchangeImportPresetAsset, TranslatorSoftClassPath));
			PropertyRow.ShowPropertyButtons(false);
			PropertyRow.IsEnabled(true);

			FDetailWidgetRow& DetailWidgetRow = PropertyRow.CustomWidget();
			DetailWidgetRow
			.NameContent()
			.MinDesiredWidth(1.0f)
			.MaxDesiredWidth(1.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.HAlign(HAlign_Left)
				[
					SNew(STextBlock)
					.IsEnabled(true)
					.Font(IDetailLayoutBuilder::GetDetailFont())
					.Text(LOCTEXT("ImportPresetCustomization_TranslatorClassText", "Translation Class"))
				]
			]
			.ValueContent()
			.MinDesiredWidth(1.0f)
			.MaxDesiredWidth(1.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.HAlign(HAlign_Left)
				[
					SNew(STextBlock)
					.IsEnabled(false)
					.Text(FText::FromString(ImportPreset->TranslatorSoftClassPath.GetAssetPathString()))
				]
			];
		}

		{
			CategoryBuilder.AddProperty(GET_MEMBER_NAME_CHECKED(UInterchangeImportPresetAsset, TranslatorAssetType));
		}

		{
			static FText NoTranslatorSettingsText(LOCTEXT("ImportPresetCustomization_TranslatorSettingsClassText", "Null pointer or unset by default"));

			IDetailPropertyRow& PropertyRow = CategoryBuilder.AddProperty(GET_MEMBER_NAME_CHECKED(UInterchangeImportPresetAsset, TranslatorSettingsSoftClassPath));
			PropertyRow.ShowPropertyButtons(false);
			PropertyRow.IsEnabled(true);

			const bool bHasSettingClass = ImportPreset->TranslatorSettingsSoftClassPath.IsValid();
			const FText TranslatorSettingsClassText = bHasSettingClass ? FText::FromString(ImportPreset->TranslatorSettingsSoftClassPath.GetAssetPathString()) : NoTranslatorSettingsText;


			TSharedRef<SWidget> EditTranslationButton = PropertyCustomizationHelpers::MakeEditButton(FSimpleDelegate::CreateLambda([this]() -> void
				{
					OnTranslationSettingsEdit();
				}));
			EditTranslationButton->SetEnabled(bHasSettingClass);

			FDetailWidgetRow& DetailWidgetRow = PropertyRow.CustomWidget();
			DetailWidgetRow
			.NameContent()
			.MinDesiredWidth(1.0f)
			.MaxDesiredWidth(1.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.HAlign(HAlign_Left)
				[
					SNew(STextBlock)
					.Font(IDetailLayoutBuilder::GetDetailFont())
					.Text(LOCTEXT("ImportPresetCustomization_TranslatorSettingsText", "Translation Settings"))
				]
			]
			.ValueContent()
			.MinDesiredWidth(1.0f)
			.MaxDesiredWidth(1.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.HAlign(HAlign_Left)
				[
					SNew(STextBlock)
					.IsEnabled(false)
					.Text(TranslatorSettingsClassText)
				]
				+ SHorizontalBox::Slot()
				.Padding(FAppStyle::Get().GetMargin("StandardDialog.SlotPadding"))
				.AutoWidth()
				[
					EditTranslationButton
				]
			];
		}

		{
			CategoryBuilder.AddProperty(GET_MEMBER_NAME_CHECKED(UInterchangeImportPresetAsset, ImportType));
		}

		{
			static const FName ImportPipelinesPropName = GET_MEMBER_NAME_CHECKED(UInterchangeImportPresetAsset, ImportPipelines);

			if (TSharedPtr<IPropertyHandle> PropertyHandle = DetailBuilder.GetProperty(ImportPipelinesPropName))
			{
				TSharedRef<FDetailArrayBuilder> ArrayBuilder = MakeShareable(new FPipelinesDetailArrayBuilder(PropertyHandle.ToSharedRef(), *ImportPreset));
				CategoryBuilder.AddCustomBuilder(ArrayBuilder);
			}
		}

		{
			static const FName BuildSettingsPropName = GET_MEMBER_NAME_CHECKED(UInterchangeImportPresetAsset, BuildSettings);

			if (TSharedPtr<IPropertyHandle> PropertyHandle = DetailBuilder.GetProperty(BuildSettingsPropName))
			{
				// Hide the default map UI (which expands each FInstancedStruct inline) and replace it with a
				// builder that edits each value through a separate window.
				DetailBuilder.HideProperty(PropertyHandle);
				
				// Do not show the Build Settings for Presets that don't support them
				if (TSharedPtr<IPropertyHandleMap> PropertyHandleMap = PropertyHandle->AsMap())
				{
					uint32 NumElements;
					PropertyHandleMap->GetNumElements(NumElements);
					if (NumElements > 0)
					{
						TSharedRef<FBuildSettingsDetailMapBuilder> MapBuilder = MakeShareable(new FBuildSettingsDetailMapBuilder(PropertyHandle.ToSharedRef()));
						CategoryBuilder.AddCustomBuilder(MapBuilder);
					}
				}
			}
		}
	}

	void FImportPresetCustomization::OnTranslationSettingsEdit()
	{
		if (ImportPreset.IsValid())
		{
			TSharedRef<SInterchangeTranslatorSettingsDialog> OptionsDialog =
				SNew(SInterchangeTranslatorSettingsDialog)
				.WindowArguments(SWindow::FArguments()
					.IsTopmostWindow(false)
					.MinWidth(500)
					.MinHeight(400)
					.ClientSize(FVector2f{ 500, 400 })
					.SizingRule(ESizingRule::UserSized))
				.TranslatorSettings(ImportPreset->TranslatorSettings);

			OptionsDialog->ShowModal();
		}
	}

	FPipelinesDetailArrayBuilder::FPipelinesDetailArrayBuilder(const TSharedRef<IPropertyHandle>& InBaseProperty, UInterchangeImportPresetAsset& InImportPreset)
		: FDetailArrayBuilder(InBaseProperty, /*InGenerateHeader*/true, /*InDisplayResetToDefault*/false, /*InDisplayElementNum*/false)
		, ImportPreset(InImportPreset)
	{
		TSharedPtr<IPropertyHandleArray> ArrayPropertyHandle = InBaseProperty->AsArray();
		if (ImportPreset.GetPipelineObjectCount() > 0 && ensure(ArrayPropertyHandle))
		{
			uint32 NumChildren = 0;
			ArrayPropertyHandle->GetNumElements(NumChildren);

			ensure((int32)NumChildren == ImportPreset.GetPipelineObjectCount());
		}

	}

	void FPipelinesDetailArrayBuilder::GenerateHeaderRowContent(FDetailWidgetRow& NodeRow)
	{
		FDetailArrayBuilder::GenerateHeaderRowContent(NodeRow);

		TSharedPtr<IPropertyHandle> ArrayPropertyHandle = GetPropertyHandle();
	
		TSharedRef<SWidget> AddButton =  SNew(SComboButton)
			.ComboButtonStyle(FAppStyle::Get(), "SimpleComboButtonWithIcon")
			.OnGetMenuContent(this, &FPipelinesDetailArrayBuilder::GetPipelinePickerMenuContent)
			.HasDownArrow(false)
			.ButtonContent()
			[
				SNew(SImage)
					.ColorAndOpacity(FSlateColor::UseForeground())
					.Image(FAppStyle::GetBrush("Icons.PlusCircle"))
			];
		TSharedRef<SWidget> EmptyButton = PropertyCustomizationHelpers::MakeEmptyButton(FSimpleDelegate::CreateSP(this, &FPipelinesDetailArrayBuilder::EmptyButton_OnClick));

		NodeRow
		.NameContent()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.HAlign(HAlign_Left)
			[
				SNew(STextBlock)
				.IsEnabled(false)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.Text(FText::FromString(TEXT("Translator Pipelines")))
			]
		]
		.ValueContent()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.Padding(2.0f)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			.AutoWidth()
			[
				AddButton
			]
			+ SHorizontalBox::Slot()
			.Padding(2.0f)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			.AutoWidth()
			[
				EmptyButton
			]
		];
	}

	void FPipelinesDetailArrayBuilder::GenerateChildContent(IDetailChildrenBuilder& ChildrenBuilder)
	{
		using namespace UE::Interchange;

		if (!ensure(GetPropertyHandle().IsValid()))
		{
			return;
		}

		static const FText UndefinedClassText = LOCTEXT("PipelinesDetailArrayBuilder_UndefinedClass", "Undefined Class");
		static const FText MissingClassText = LOCTEXT("PipelinesDetailArrayBuilder_MissingClass", "Object of this class cannot be loaded in project");
		static const FText UndefinedContentText = LOCTEXT("PipelinesDetailArrayBuilder_SomethingWrong", "Undefined Content");

		TSharedPtr<IPropertyHandleArray> ArrayPropertyHandle = GetPropertyHandle()->AsArray();
		if (!ensure(ArrayPropertyHandle))
		{
			return;
		}

		uint32 NumChildren = 0;
		ArrayPropertyHandle->GetNumElements(NumChildren);
		
		for (int32 ChildIndex = 0; ChildIndex < static_cast<int32>(NumChildren); ++ChildIndex)
		{
			TSharedRef<IPropertyHandle> ElementHandle = ArrayPropertyHandle->GetElement(ChildIndex);

			IDetailPropertyRow& Row = ChildrenBuilder.AddProperty(ElementHandle);
			Row.ShowPropertyButtons(false);

			FDetailWidgetRow& WidgetRow = Row.CustomWidget(/*bShowChildren*/false);

			TSharedRef<SWidget> EditButton = PropertyCustomizationHelpers::MakeEditButton(FSimpleDelegate::CreateLambda([this, ChildIndex]() -> void
				{
					EditPipelineButton_OnClick(ChildIndex);
				}));
			TSharedRef<SWidget> RemoveButton = PropertyCustomizationHelpers::MakeDeleteButton(FSimpleDelegate::CreateLambda([this, ChildIndex]() -> void
				{
					RemovePipelineButton_OnClick(ChildIndex);
				}));

			const UObject* PipelineObject = ImportPreset.GetPipelineObjectFromIndex(ChildIndex);
			const FSoftClassPath& ClassPath = ImportPreset.GetPipelineObjectClassFromIndex(ChildIndex);
			const FString PipelineDisplayName = FInterchangePipelineUtilities::GetPipelineDisplayName(PipelineObject);

			WidgetRow
			.NameContent()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.HAlign(HAlign_Left)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.IsEnabled(PipelineObject != nullptr)
					.Font(PipelineObject || PipelineDisplayName.IsEmpty() ? IDetailLayoutBuilder::GetDetailFont() : IDetailLayoutBuilder::GetDetailFontItalic())
					.ColorAndOpacity(ClassPath.IsValid() ? FSlateColor::UseForeground() : FLinearColor::Red)
					.Text(ClassPath.IsValid()  ? FText::FromString(PipelineDisplayName.IsEmpty() ? TEXT("Not Set") : PipelineDisplayName) : UndefinedClassText)
				]
			];
		
			if (!PipelineObject)
			{

				WidgetRow
				.ValueContent()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.Padding(2.0f)
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					.AutoWidth()
					[
						SNew(STextBlock)
						.IsEnabled(false)
						.Font(IDetailLayoutBuilder::GetDetailFont())
						.Text(ClassPath.IsValid() ? MissingClassText : UndefinedContentText)
					]
				];
			}
			else
			{
				WidgetRow
				.ValueContent()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.Padding(2.0f)
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					.AutoWidth()
					[
						EditButton
					]
					+ SHorizontalBox::Slot()
					.Padding(2.0f)
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					.AutoWidth()
					[
						RemoveButton
					]
				];
			}

			WidgetRow
			.ExtensionContent()
			[
				SNullWidget::NullWidget
			];
		}
	}

	TSharedRef<SWidget> FPipelinesDetailArrayBuilder::GetPipelinePickerMenuContent()
	{
		using namespace UE::Interchange;

		TArray<const UClass*> AllowedClasses;
		AllowedClasses.Add(UInterchangePipelineBase::StaticClass());
		AllowedClasses.Add(UInterchangePythonPipelineAsset::StaticClass());
		AllowedClasses.Add(UInterchangeBlueprintPipelineBase::StaticClass());
		
		TArray<const UClass*> DisallowedClasses;
		for (int32 Index = 0; Index < ImportPreset.GetPipelineObjectCount(); ++Index)
		{
			if (const UObject* PipelineObject = ImportPreset.GetPipelineObjectFromIndex(Index))
			{
				if (const UInterchangePipelineBase* Pipeline = FInterchangePipelineUtilities::GetPipelineBase(PipelineObject))
				{
					DisallowedClasses.Add(Pipeline->GetClass());
				}
			}
		}

		return PropertyCustomizationHelpers::MakeAssetPickerWithMenu(
			FAssetData(),
			false /*AllowClear*/,
			false /*AllowCopyPaste*/,
			AllowedClasses,
			PropertyCustomizationHelpers::GetNewAssetFactoriesForClasses(AllowedClasses, DisallowedClasses),
			FOnShouldFilterAsset::CreateLambda([DisallowedClasses](const FAssetData& AssetData)
				{
					if (UClass* PipelineClass = *FInterchangePipelineUtilities::GetInnerClassFromAssetData(AssetData))
					{
						return DisallowedClasses.Contains(PipelineClass);
					}

					return true;
				}),
			FOnAssetSelected::CreateRaw(this, &FPipelinesDetailArrayBuilder::OnAssetPickerPipelineSelected),
			FSimpleDelegate() /*OnClose*/);
	}

	void FPipelinesDetailArrayBuilder::OnAssetPickerPipelineSelected(const struct FAssetData& InAssetData)
	{
		if (UObject* Pipeline = InAssetData.GetAsset())
		{
			FSlateApplication::Get().DismissAllMenus();

			{
				FScopedTransaction Transaction(LOCTEXT("PipelinesDetailArrayBuilder_AddPipelineObject", "Add Pipeline"));

				ImportPreset.PreEditChange(nullptr);

				if (ImportPreset.AddPipelineObject(Pipeline) == INDEX_NONE)
				{
					Transaction.Cancel();
					return;
				}

				FPropertyChangedEvent ChangeEvent(nullptr);
				ImportPreset.PostEditChangeProperty(ChangeEvent);
			}

			RefreshChildren();
		}
		
	}

	void FPipelinesDetailArrayBuilder::EmptyButton_OnClick()
	{
		{
			FScopedTransaction Transaction(LOCTEXT("PipelinesDetailArrayBuilder_RemoveAllPipelineObjects", "Preset Asset: Remove All Pipelines"));

			ImportPreset.PreEditChange(nullptr);

			ImportPreset.RemoveAllPipelineObjects();

			FPropertyChangedEvent ChangeEvent(nullptr);
			ImportPreset.PostEditChangeProperty(ChangeEvent);
		}

		RefreshChildren();
	}

	void FPipelinesDetailArrayBuilder::EditPipelineButton_OnClick(int32 Index)
	{
		using namespace UE::Interchange;

		UObject* Pipeline = FInterchangePipelineUtilities::GetPipelineBase(ImportPreset.GetPipelineObjectFromIndex(Index));
		if (ensure(Pipeline))
		{
			TSharedRef<PresetAsset::SPipelineEditDialog> EditDialog =
				SNew(SPipelineEditDialog)
				.WindowArguments(SWindow::FArguments()
					.IsTopmostWindow(false)
					.MinWidth(1024)
					.MinHeight(600)
					.ClientSize(FVector2f{ 1024, 600 })
					.SizingRule(ESizingRule::UserSized))
				.Pipeline(Pipeline);

			EditDialog->ShowModal();
		}
	}

	void FPipelinesDetailArrayBuilder::RemovePipelineButton_OnClick(int32 Index)
	{
		{
			FScopedTransaction Transaction(LOCTEXT("PipelinesDetailArrayBuilder_RemovePipelineObject", "Remove Pipeline At Index"));

			ImportPreset.PreEditChange(nullptr);

			if (!ImportPreset.RemovePipelineObject(Index))
			{
				Transaction.Cancel();
				return;
			}

			FPropertyChangedEvent ChangeEvent(nullptr);
			ImportPreset.PostEditChangeProperty(ChangeEvent);
		}

		RefreshChildren();
	}

	void SPipelineEditDialog::Construct(const FArguments& InArgs)
	{
		using namespace UE::Interchange;

		PipelinePtr = InArgs._Pipeline;
		if (!PipelinePtr.IsValid())
		{
			SWindow::Construct(SWindow::FArguments(InArgs._WindowArguments)
				.Title(LOCTEXT("PipelineEditDialog_NoPipeline", "No Pipeline"))
				.SupportsMaximize(false)
				.SupportsMinimize(false));
			return;
		}

		static FText CancelText = LOCTEXT("PipelineEditDialog_Cancel", "Cancel");
		static FText DiscardText = LOCTEXT("PipelineEditDialog_Discard", "Discard");

		UClass* OriginalClass = PipelinePtr->GetClass();
		bool bIsCachesValid = FPresetAssetUtilities::PipelineToString(PipelinePtr.Get(), OriginalPipelineJson);
		bIsCachesValid &= FPresetAssetUtilities::PipelineToString(OriginalClass->GetDefaultObject<UObject>(), DefaultPipelineJson);
		if (!bIsCachesValid)
		{
			SWindow::Construct(SWindow::FArguments(InArgs._WindowArguments)
				.Title(LOCTEXT("PipelineEditDialog_NoPipeline", "No Pipeline"))
				.SupportsMaximize(false)
				.SupportsMinimize(false));
			return;
		}

		FPropertyEditorModule& PropertyEditorModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
		FDetailsViewArgs DetailsViewArgs;
		DetailsViewArgs.bAllowSearch = true;
		DetailsViewArgs.bShowPropertyMatrixButton = false;
		DetailsViewArgs.bShowSectionSelector = false;
		DetailsViewArgs.bAllowMultipleTopLevelObjects = false;
		DetailsViewArgs.bShowModifiedPropertiesOption = false;
		DetailsViewArgs.bShowKeyablePropertiesOption = false;
		DetailsViewArgs.bShowAnimatedPropertiesOption = false;
		DetailsViewArgs.bShowHiddenPropertiesWhilePlayingOption = false;
		DetailsViewArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
		TSharedRef<IDetailsView> PipelineDetailsView = PropertyEditorModule.CreateDetailView(DetailsViewArgs);
		PipelineDetailsView->SetObject(PipelinePtr.Get());

		SWindow::Construct(SWindow::FArguments(InArgs._WindowArguments)
		.Title(LOCTEXT("PipelineEditDialog_Title", "Pipeline Settings"))
		.SupportsMaximize(false)
		.SupportsMinimize(false)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("ToolPanel.GroupBorder"))
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					PipelineDetailsView
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.HAlign(HAlign_Left)
					.VAlign(VAlign_Center)
					[
						SNew(SButton)
						.Text(LOCTEXT("PipelineEditDialog_ResetToDefault", "Reset To Default"))
						.OnClicked_Lambda([this]()
						{
							if (!DefaultPipelineJson.IsEmpty())
							{
								if (PipelinePtr.IsValid())
								{
									if (!FPresetAssetUtilities::PipelineFromString(DefaultPipelineJson, PipelinePtr.Get()))
									{
										UE_LOGF(LogInterchangePresetAsset, Error, "Failed to reset pipeline to default value");
									}
									else
									{
										bPipelineModified = true;
									}
								}
							}
							return FReply::Handled();
						})
					]
					// Buttons
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.VAlign(VAlign_Center)
					.HAlign(HAlign_Right)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.Padding(FAppStyle::Get().GetMargin("StandardDialog.SlotPadding"))
						.AutoWidth()
						[
							SNew(SButton)
							.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("PrimaryButton"))
							.Text(LOCTEXT("PipelineEditDialog_Apply", "Apply"))
							.IsEnabled_Lambda([this]()
								{
									return bPipelineModified;
								})
							.OnClicked_Lambda([this]()
							{
								RequestDestroyWindow();
								return FReply::Handled();
							})
						]
						+ SHorizontalBox::Slot()
						.Padding(FAppStyle::Get().GetMargin("StandardDialog.SlotPadding"))
						.AutoWidth()
						[
							SNew(SButton)
							.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("Button"))
							.Text_Lambda([this]()
								{
									return bPipelineModified ? DiscardText : CancelText;
								})
							.OnClicked_Lambda([this]()
							{
								if (bPipelineModified && !OriginalPipelineJson.IsEmpty())
								{
									if (PipelinePtr.IsValid())
									{
										if (!FPresetAssetUtilities::PipelineFromString(OriginalPipelineJson, PipelinePtr.Get()))
										{
											UE_LOGF(LogInterchangePresetAsset, Error, "Failed to reset pipeline to original value");
										}
										else
										{
											bPipelineModified = false;
										}
									}
								}

								RequestDestroyWindow();
								return FReply::Handled();
							})
						]
					]
				]
			]
		]);

		PipelineDetailsView->OnFinishedChangingProperties().AddLambda([this](const FPropertyChangedEvent& PropertyChangedEvent)
			{
				bPipelineModified = true;
			});
}

	bool SPipelineEditDialog::ShowModal()
	{
		if (PipelinePtr.IsValid())
		{
			FSlateApplication::Get().AddModalWindow(StaticCastSharedRef<SWindow>(this->AsShared()), FGlobalTabmanager::Get()->GetRootWindow());
		}

		return bPipelineModified;
	}

	FBuildSettingsDetailMapBuilder::FBuildSettingsDetailMapBuilder(const TSharedRef<IPropertyHandle>& InMapPropertyHandle)
		: MapPropertyHandle(InMapPropertyHandle)
	{
		// Rebuild the rows whenever entries are added or removed.
		if (TSharedPtr<IPropertyHandleMap> MapHandle = MapPropertyHandle->AsMap())
		{
			OnNumElementsChangedHandle = MapHandle->SetOnNumElementsChanged(FSimpleDelegate::CreateRaw(this, &FBuildSettingsDetailMapBuilder::OnNumElementsChanged));
		}
	}

	FBuildSettingsDetailMapBuilder::~FBuildSettingsDetailMapBuilder()
	{
		if (OnNumElementsChangedHandle.IsValid())
		{
			if (TSharedPtr<IPropertyHandleMap> MapHandle = MapPropertyHandle->AsMap())
			{
				MapHandle->UnregisterOnNumElementsChanged(OnNumElementsChangedHandle);
			}
		}
	}

	void FBuildSettingsDetailMapBuilder::OnNumElementsChanged()
	{
		OnRebuildChildren.ExecuteIfBound();
	}

	void FBuildSettingsDetailMapBuilder::GenerateHeaderRowContent(FDetailWidgetRow& NodeRow)
	{
		NodeRow
		.NameContent()
		[
			SNew(STextBlock)
			.Text(LOCTEXT("BuildSettings_HeaderName", "Build Settings"))
			.Font(IDetailLayoutBuilder::GetDetailFont())
		];
	}

	void FBuildSettingsDetailMapBuilder::GenerateChildContent(IDetailChildrenBuilder& ChildrenBuilder)
	{
		TSharedPtr<IPropertyHandleMap> MapHandle = MapPropertyHandle->AsMap();
		if (!ensure(MapHandle.IsValid()))
		{
			return;
		}

		// After a Reset to default, the struct's members are defaulted,
		// we need to recover the inner type and avoid making the entry unresolvable
		// Because otherwise a reset would diff against the empty CDO map and remove the key entirely
		auto MakeResetToDefault = [](const FInstancedStruct& Current)
		{
			FInstancedStruct ResetValue;
			if (const UScriptStruct* InnerType = Current.GetScriptStruct())
			{
				ResetValue.InitializeAs(InnerType);
			}
			return ResetValue;
		};

		uint32 NumElements = 0;
		MapHandle->GetNumElements(NumElements);

		for (uint32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			TSharedRef<IPropertyHandle> ValueHandle = MapHandle->GetElement(static_cast<int32>(ElementIndex));
			TSharedPtr<IPropertyHandle> KeyHandle = ValueHandle->GetKeyHandle();
			
			// Display the Class name of the FSoftClassPath key (e.g: Static Mesh)
			FText KeyDisplayText = LOCTEXT("BuildSettings_UnsetKey", "Unset Class");
			if (KeyHandle.IsValid())
			{
				FString FormattedString, ClassName;
				KeyHandle->GetValueAsFormattedString(FormattedString);				
				FormattedString.Split(TEXT("."), nullptr, &ClassName, ESearchCase::IgnoreCase, ESearchDir::FromEnd);
				KeyDisplayText = FText::FromString(FName::NameToDisplayString(ClassName, false));
			}

			// Add the value row but hide its children so the FInstancedStruct is not expanded inline.
			IDetailPropertyRow& Row = ChildrenBuilder.AddProperty(ValueHandle);
			Row.ShowPropertyButtons(false);

			Row.OverrideResetToDefault(FResetToDefaultOverride::Create(
				FIsResetToDefaultVisible::CreateLambda([MakeResetToDefault](TSharedPtr<IPropertyHandle> Handle) -> bool
				{
					if (!Handle.IsValid())
					{
						return false;
					}

					TArray<const void*> RawData;
					Handle->AccessRawData(RawData);
					for (const void* Data : RawData)
					{
						if (!Data)
						{
							continue;
						}

						// Compare against the same default value typed a reset would produce, so an
						// unmodified (but typed) entry is not reported as different.
						const FInstancedStruct& Value = *static_cast<const FInstancedStruct*>(Data);
						const UScriptStruct* InnerType = Value.GetScriptStruct();
						if (!InnerType)
						{
							continue;
						}

						const FInstancedStruct DefaultStruct = MakeResetToDefault(Value);
						if (!InnerType->CompareScriptStruct(Value.GetMemory(), DefaultStruct.GetMemory(), PPF_None))
						{
							return true;
						}
					}

					return false;
				}),
				FResetToDefaultHandler::CreateLambda([MakeResetToDefault](TSharedPtr<IPropertyHandle> Handle)
				{
					if (!Handle.IsValid())
					{
						return;
					}

					Handle->NotifyPreChange();

					TArray<void*> RawData;
					Handle->AccessRawData(RawData);
					for (void* Data : RawData)
					{
						if (Data)
						{
							// Reset members while keeping the key AND the inner struct's concrete type.
							FInstancedStruct& Value = *static_cast<FInstancedStruct*>(Data);
							Value = MakeResetToDefault(Value);
						}
					}

					Handle->NotifyPostChange(EPropertyChangeType::ValueSet);
					Handle->NotifyFinishedChangingProperties();
				})));

			FDetailWidgetRow& WidgetRow = Row.CustomWidget();

			TSharedRef<SWidget> EditButton = 
				PropertyCustomizationHelpers::MakeEditButton(FSimpleDelegate::CreateSP(this, &FBuildSettingsDetailMapBuilder::EditButton_OnClick, ValueHandle, KeyDisplayText));

			WidgetRow
			.NameContent()
			[
				// Fixed map: the key is fixed, so it is shown read-only rather than as an editable picker.
				SNew(STextBlock)
				.Text(KeyDisplayText)
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.Padding(2.0f)
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				.AutoWidth()
				[
					EditButton
				]
			];
		}
	}

	void FBuildSettingsDetailMapBuilder::SetOnRebuildChildren(FSimpleDelegate InOnRebuildChildren)
	{
		OnRebuildChildren = InOnRebuildChildren;
	}

	void FBuildSettingsDetailMapBuilder::EditButton_OnClick(TSharedRef<IPropertyHandle> ValueHandle, FText KeyDisplayText)
	{
		TSharedRef<SBuildSettingsEditDialog> EditDialog =
			SNew(SBuildSettingsEditDialog)
			.WindowArguments(SWindow::FArguments()
				.IsTopmostWindow(false)
				.MinWidth(600)
				.MinHeight(400)
				.ClientSize(FVector2f{ 600, 400 })
				.SizingRule(ESizingRule::UserSized))
			.ValueHandle(ValueHandle)
			.KeyDisplayText(KeyDisplayText);

		EditDialog->ShowModal();
	}

	void SBuildSettingsEditDialog::Construct(const FArguments& InArgs)
	{
		ValueHandle = InArgs._ValueHandle;

		// Copy the FInstancedStruct map value's inner struct into a scope so the structure details
		// view shows its members with no category header.
		if (ValueHandle.IsValid())
		{
			TArray<const void*> RawData;
			ValueHandle->AccessRawData(RawData);

			// This dialog edits a single map element of a single preset asset,
			// so exactly one raw entry is expected.
			if (ensure(RawData.Num() == 1) && RawData[0])
			{
				const FInstancedStruct& Value = *static_cast<const FInstancedStruct*>(RawData[0]);
				if (const UScriptStruct* InnerType = Value.GetScriptStruct())
				{
					StructScope = MakeShared<FStructOnScope>(InnerType);
					InnerType->CopyScriptStruct(StructScope->GetStructMemory(), Value.GetMemory());
				}
			}
		}

		FPropertyEditorModule& PropertyEditorModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
		FDetailsViewArgs DetailsViewArgs;
		DetailsViewArgs.bAllowSearch = true;
		DetailsViewArgs.bShowPropertyMatrixButton = false;
		DetailsViewArgs.bShowSectionSelector = false;
		DetailsViewArgs.bShowModifiedPropertiesOption = false;
		DetailsViewArgs.bShowKeyablePropertiesOption = false;
		DetailsViewArgs.bShowAnimatedPropertiesOption = false;
		DetailsViewArgs.bShowHiddenPropertiesWhilePlayingOption = false;
		DetailsViewArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;

		FStructureDetailsViewArgs StructureViewArgs;
		StructureDetailsView = PropertyEditorModule.CreateStructureDetailView(DetailsViewArgs, StructureViewArgs, StructScope);

		StructureDetailsView->GetOnFinishedChangingPropertiesDelegate().AddLambda([this](const FPropertyChangedEvent&)
			{
				bModified = true;
			});

		const FText TitleText = FText::Format(LOCTEXT("BuildSettingsEditDialog_Title", "Build Settings - {0}"), InArgs._KeyDisplayText);

		SWindow::Construct(SWindow::FArguments(InArgs._WindowArguments)
		.Title(TitleText)
		.SupportsMaximize(false)
		.SupportsMinimize(false)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::Get().GetBrush("ToolPanel.GroupBorder"))
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					StructureDetailsView->GetWidget().ToSharedRef()
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.FillWidth(1.0f)
					.VAlign(VAlign_Center)
					.HAlign(HAlign_Right)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.Padding(FAppStyle::Get().GetMargin("StandardDialog.SlotPadding"))
						.AutoWidth()
						[
							SNew(SButton)
							.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("PrimaryButton"))
							.Text(LOCTEXT("BuildSettingsEditDialog_Apply", "Apply"))
							.IsEnabled_Lambda([this]()
								{
									return bModified;
								})
							.OnClicked_Lambda([this]()
							{
								if (ValueHandle.IsValid() && StructScope.IsValid() && StructScope->IsValid())
								{
									// Write the edited struct back through the handle so the property
									// system handles the transaction and marks the asset dirty.
									const UScriptStruct* ScriptStruct = Cast<UScriptStruct>(StructScope->GetStruct());

									ValueHandle->NotifyPreChange();

									TArray<void*> RawData;
									ValueHandle->AccessRawData(RawData);

									// Exactly one entry expected (single map element of a single preset asset).
									if (ensure(RawData.Num() == 1) && RawData[0] && ScriptStruct)
									{
										FInstancedStruct& Value = *static_cast<FInstancedStruct*>(RawData[0]);
										// Only write back when the inner type still matches the one the dialog opened with.
										if (Value.GetScriptStruct() == ScriptStruct)
										{
											ScriptStruct->CopyScriptStruct(Value.GetMutableMemory(), StructScope->GetStructMemory());
										}
									}

									ValueHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
									ValueHandle->NotifyFinishedChangingProperties();
								}

								RequestDestroyWindow();
								return FReply::Handled();
							})
						]
						+ SHorizontalBox::Slot()
						.Padding(FAppStyle::Get().GetMargin("StandardDialog.SlotPadding"))
						.AutoWidth()
						[
							SNew(SButton)
							.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("Button"))
							.Text(LOCTEXT("BuildSettingsEditDialog_Cancel", "Cancel"))
							.OnClicked_Lambda([this]()
							{
								RequestDestroyWindow();
								return FReply::Handled();
							})
						]
					]
				]
			]
		]);
	}

	void SBuildSettingsEditDialog::ShowModal()
	{
		FSlateApplication::Get().AddModalWindow(StaticCastSharedRef<SWindow>(this->AsShared()), FGlobalTabmanager::Get()->GetRootWindow());
	}

	namespace
	{
		constexpr const TCHAR* PluginPresetSubfolder = TEXT("Presets");
		constexpr const TCHAR* FallbackPresetFolder = TEXT("/Game/PresetsFromPipelineStacks");
		constexpr const TCHAR* ExternalSettingsFilename = TEXT("InterchangeProjectSettings.ini");
		constexpr const TCHAR* LevelPresetSuffix = TEXT("_Level");

		struct FPresetLocation
		{
			FString PackageName;
			FString Filename;
			bool bInEnginePlugin = false;
		};

		enum class EPresetOutcome : uint8
		{
			Created,
			Updated,
			UpToDate,
			Skipped,
			Failed
		};

		/** What happened to each preset during the conversion, logged at the end of it. */
		struct FConversionReport
		{
			int32 CreatedCount = 0;
			int32 UpdatedCount = 0;
			int32 UpToDateCount = 0;
			int32 SkippedCount = 0;
			int32 FailedCount = 0;
			TArray<FString> Details;

			/** Object path of every preset that exists once the conversion is done, created, updated or already up to date. */
			TSet<FString> PresetObjectPaths;

			void RecordOutcome(EPresetOutcome Outcome, const FSoftObjectPath& PresetPath)
			{
				switch (Outcome)
				{
				case EPresetOutcome::Created:
					++CreatedCount;
					Details.Add(FString::Printf(TEXT("Created %s"), *PresetPath.ToString()));
					break;
				case EPresetOutcome::Updated:
					++UpdatedCount;
					Details.Add(FString::Printf(TEXT("Updated the pipelines of %s"), *PresetPath.ToString()));
					break;
				case EPresetOutcome::UpToDate:
					++UpToDateCount;
					break;
				case EPresetOutcome::Skipped:
					++SkippedCount;
					Details.Add(FString::Printf(TEXT("Left %s untouched because it is an Engine preset and overriding the Engine presets is disabled"), *PresetPath.ToString()));
					break;
				case EPresetOutcome::Failed:
					++FailedCount;
					Details.Add(FString::Printf(TEXT("Failed %s"), *PresetPath.ToString()));
					break;
				}
			}
		};

		struct FConversionContext
		{
			const UInterchangeProjectSettings& ProjectSettings;
			bool bOverrideEnginePresets;
			FConversionReport Report;
		};

		/** Returns the plugin that owns the module the translator class is declared in, or null for engine, game and non native classes. */
		TSharedPtr<IPlugin> FindTranslatorOwningPlugin(const UClass* TranslatorClass)
		{
			const UPackage* ClassPackage = TranslatorClass->GetPackage();
			if (!ClassPackage || !FPackageName::IsScriptPackage(ClassPackage->GetName()))
			{
				return nullptr;
			}

			// Native classes live in the package "/Script/<ModuleName>"
			return IPluginManager::Get().GetModuleOwnerPlugin(FPackageName::GetShortFName(ClassPackage->GetFName()));
		}

		/**
		 * Returns the plugin whose content folder holds the first pipeline of the pipeline stack, or null if that pipeline is not in a plugin's content,
		 * i.e. it is in the project or in the Engine's content.
		 */
		TSharedPtr<IPlugin> FindPluginOwningFirstPipeline(const TArray<FSoftObjectPath>& PipelinePaths)
		{
			const FSoftObjectPath* FirstPipelinePath = PipelinePaths.FindByPredicate([](const FSoftObjectPath& PipelinePath)
				{
					return !PipelinePath.IsNull();
				});
			if (!FirstPipelinePath)
			{
				return nullptr;
			}

			const FString MountedAssetPath = FPackageName::GetPackageMountPoint(FirstPipelinePath->GetLongPackageName(), false).ToString();
			for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
			{
				if (Plugin->GetMountedAssetPath() == MountedAssetPath)
				{
					return Plugin;
				}
			}
			return nullptr;
		}

		/**
		 * A pipeline stack without translator, which gives a preset of the UInterchangeTranslatorBase translator class, does not belong to any translator:
		 * the location of its first pipeline decides. Any other preset belongs to the plugin its translator class resides in.
		 */
		TSharedPtr<IPlugin> FindPresetOwningPlugin(const UClass* TranslatorClass, const TArray<FSoftObjectPath>& PipelinePaths)
		{
			return TranslatorClass == UInterchangeTranslatorBase::StaticClass()
				? FindPluginOwningFirstPipeline(PipelinePaths)
				: FindTranslatorOwningPlugin(TranslatorClass);
		}

		/**
		 * Presets go in the Presets content folder of the plugin that owns them, see FindPresetOwningPlugin.
		 * The location is built from the plugin base directory rather than from its mount point,
		 * because a plugin that does not declare content is not mounted but must still receive the preset.
		 * Presets of the UInterchangeTranslatorBase translator class are never redirected, they stay with their pipelines.
		 * Unless the Engine's presets may be overridden, any other preset that would go in an Engine plugin goes in the project instead.
		 */
		FPresetLocation ResolvePresetLocation(const UClass* TranslatorClass, const TArray<FSoftObjectPath>& PipelinePaths, const FString& PresetAssetName, bool bOverrideEnginePresets)
		{
			FPresetLocation Location;
			const TSharedPtr<IPlugin> OwningPlugin = FindPresetOwningPlugin(TranslatorClass, PipelinePaths);
			const bool bIsEnginePlugin = OwningPlugin.IsValid() && OwningPlugin->GetLoadedFrom() == EPluginLoadedFrom::Engine;
			const bool bIsBaseTranslator = TranslatorClass == UInterchangeTranslatorBase::StaticClass();
			const bool bRedirectToProject = bIsEnginePlugin && !bOverrideEnginePresets && !bIsBaseTranslator;
			Location.bInEnginePlugin = bIsEnginePlugin && !bRedirectToProject;
			if (OwningPlugin.IsValid() && !bRedirectToProject)
			{
				Location.PackageName = FString::Printf(TEXT("/%s/%s/%s"), *OwningPlugin->GetName(), PluginPresetSubfolder, *PresetAssetName);
				Location.Filename = FPaths::Combine(OwningPlugin->GetBaseDir(), TEXT("Content"), PluginPresetSubfolder, PresetAssetName + FPackageName::GetAssetPackageExtension());
			}
			else
			{
				Location.PackageName = FPaths::Combine(FallbackPresetFolder, PresetAssetName);
				Location.Filename = FPackageName::LongPackageNameToFilename(Location.PackageName, FPackageName::GetAssetPackageExtension());
			}
			return Location;
		}

		void MakeFileWritable(const FString& Filename)
		{
			IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
			if (PlatformFile.FileExists(*Filename) && PlatformFile.IsReadOnly(*Filename))
			{
				PlatformFile.SetReadOnly(*Filename, false);
			}
		}

		/** Saves at the exact given location, creating the directory and forcing the file writable first. */
		bool SavePresetPackage(UPackage* PresetPackage, UObject* PresetAsset, const FString& Filename)
		{
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
			MakeFileWritable(Filename);

			FSavePackageArgs SaveArguments;
			SaveArguments.TopLevelFlags = RF_Public | RF_Standalone;
			SaveArguments.SaveFlags = SAVE_NoError;
			return UPackage::SavePackage(PresetPackage, PresetAsset, *Filename, SaveArguments);
		}

		TArray<UObject*> LoadPipelineObjects(const TArray<FSoftObjectPath>& PipelinePaths)
		{
			TArray<UObject*> Pipelines;
			Pipelines.Reserve(PipelinePaths.Num());
			for (const FSoftObjectPath& PipelinePath : PipelinePaths)
			{
				if (UObject* PipelineObject = PipelinePath.TryLoad())
				{
					Pipelines.Add(PipelineObject);
				}
			}
			return Pipelines;
		}

		/** True if the preset does not hold the same pipelines, in the same order and with the same settings, as the pipeline stack. */
		bool DoPipelinesDiffer(const UInterchangeImportPresetAsset& PresetAsset, const TArray<UObject*>& StackPipelines)
		{
			TArray<UObject*> PresetPipelines;
			if (!PresetAsset.GetPipelineObjects(PresetPipelines) || PresetPipelines.Num() != StackPipelines.Num())
			{
				return true;
			}

			for (int32 PipelineIndex = 0; PipelineIndex < StackPipelines.Num(); ++PipelineIndex)
			{
				const UObject* PresetPipeline = PresetPipelines[PipelineIndex];
				const UObject* StackPipeline = StackPipelines[PipelineIndex];
				if (!PresetPipeline || PresetPipeline->GetClass() != StackPipeline->GetClass()
					|| FPresetAssetUtilities::ComparePipelineObjects(PresetPipeline, StackPipeline))
				{
					return true;
				}
			}
			return false;
		}

		/** Keeps an already existing preset in sync with the pipelines that were added to or updated in the pipeline stack. */
		EPresetOutcome SynchronizePresetPipelines(const FSoftObjectPath& PresetPath, const FString& Filename, const TArray<UObject*>& StackPipelines)
		{
			// A stack whose pipelines cannot be loaded must not wipe the pipelines of the preset
			if (StackPipelines.IsEmpty())
			{
				UE_LOGF(LogInterchangePresetAsset, Warning, "Preset %ls was not synchronized because the pipeline stack has no pipeline that can be loaded.", *PresetPath.ToString());
				return EPresetOutcome::Failed;
			}

			UInterchangeImportPresetAsset* PresetAsset = Cast<UInterchangeImportPresetAsset>(PresetPath.TryLoad());
			if (!PresetAsset)
			{
				UE_LOGF(LogInterchangePresetAsset, Warning, "Preset %ls was not synchronized because it could not be loaded.", *PresetPath.ToString());
				return EPresetOutcome::Failed;
			}

			if (!DoPipelinesDiffer(*PresetAsset, StackPipelines))
			{
				return EPresetOutcome::UpToDate;
			}

			if (!PresetAsset->SetPipelineObjects(StackPipelines))
			{
				UE_LOGF(LogInterchangePresetAsset, Warning, "Preset %ls could not be updated with all the pipelines of its pipeline stack.", *PresetPath.ToString());
			}

			PresetAsset->MarkPackageDirty();
			if (!SavePresetPackage(PresetAsset->GetPackage(), PresetAsset, Filename))
			{
				UE_LOGF(LogInterchangePresetAsset, Error, "Preset %ls could not be saved to %ls.", *PresetPath.ToString(), *Filename);
				return EPresetOutcome::Failed;
			}
			return EPresetOutcome::Updated;
		}

		/** Returns the path of the preset, whether it was just created or already existed. Returns a null path if it could not be created. */
		FSoftObjectPath CreatePresetAsset(FConversionContext& Context, const FString& StackName, EImportPresetType ImportType, UClass* TranslatorClass, EInterchangeTranslatorAssetType TranslatorAssetType, const TArray<FSoftObjectPath>& PipelinePaths)
		{
			FString PresetAssetName = StackName + "_" + TranslatorClass->GetName();
			FPresetLocation Location = ResolvePresetLocation(TranslatorClass, PipelinePaths, PresetAssetName, Context.bOverrideEnginePresets);
			FSoftObjectPath PresetPath(Location.PackageName + "." + PresetAssetName);

			// The asset import stacks are converted before the level import ones. When both use the same stack name, the name of the
			// preset is already taken: the level import preset gets a suffix instead of overwriting the pipelines of the asset import preset.
			if (Context.Report.PresetObjectPaths.Contains(PresetPath.ToString()))
			{
				PresetAssetName += LevelPresetSuffix;
				Location = ResolvePresetLocation(TranslatorClass, PipelinePaths, PresetAssetName, Context.bOverrideEnginePresets);
				PresetPath = FSoftObjectPath(Location.PackageName + "." + PresetAssetName);
			}

			const TArray<UObject*> Pipelines = LoadPipelineObjects(PipelinePaths);

			// The file is also checked on disk because the package lookup does not know the content of a plugin that is not mounted
			const bool bPresetExists = FPackageName::DoesPackageExist(Location.PackageName) || IFileManager::Get().FileExists(*Location.Filename);

			// A preset must not be created or overwritten with only the pipelines that could be loaded: it would silently lose the others
			if (Pipelines.Num() != PipelinePaths.Num())
			{
				UE_LOGF(LogInterchangePresetAsset, Warning, "Preset %ls was not created or updated because %d of the %d pipelines of its pipeline stack could not be loaded.",
					*PresetAssetName, PipelinePaths.Num() - Pipelines.Num(), PipelinePaths.Num());
				Context.Report.RecordOutcome(EPresetOutcome::Failed, PresetPath);
				return bPresetExists ? PresetPath : FSoftObjectPath();
			}

			if (bPresetExists)
			{
				// An existing Engine preset is only synchronized when overriding the Engine presets is enabled
				const EPresetOutcome Outcome = (Location.bInEnginePlugin && !Context.bOverrideEnginePresets)
					? EPresetOutcome::Skipped
					: SynchronizePresetPipelines(PresetPath, Location.Filename, Pipelines);
				Context.Report.RecordOutcome(Outcome, PresetPath);
				return PresetPath;
			}

			if (Pipelines.IsEmpty())
			{
				UE_LOGF(LogInterchangePresetAsset, Warning, "Preset %ls was not created because the pipeline stack has no pipeline that can be loaded.", *PresetAssetName);
				Context.Report.RecordOutcome(EPresetOutcome::Failed, PresetPath);
				return FSoftObjectPath();
			}

			UPackage* PresetPackage = CreatePackage(*Location.PackageName);
			if (!PresetPackage)
			{
				Context.Report.RecordOutcome(EPresetOutcome::Failed, PresetPath);
				return FSoftObjectPath();
			}

			PresetPackage->FullyLoad();
			UInterchangeImportPresetAsset* PresetAsset = NewObject<UInterchangeImportPresetAsset>(PresetPackage, *PresetAssetName, RF_Public | RF_Standalone | RF_Transactional);

			PresetAsset->SetTranslatorClass(TranslatorClass);
			PresetAsset->DisplayName = *StackName;
			PresetAsset->ImportType = ImportType;
			PresetAsset->TranslatorAssetType = TranslatorAssetType;
			PresetAsset->SetPipelineObjects(Pipelines);

			FAssetRegistryModule::AssetCreated(PresetAsset);

			if (!SavePresetPackage(PresetPackage, PresetAsset, Location.Filename))
			{
				UE_LOGF(LogInterchangePresetAsset, Error, "Preset %ls could not be saved to %ls.", *PresetAssetName, *Location.Filename);
				Context.Report.RecordOutcome(EPresetOutcome::Failed, PresetPath);
				return FSoftObjectPath();
			}

			Context.Report.RecordOutcome(EPresetOutcome::Created, PresetPath);
			return PresetPath;
		}

		void ConvertPipelineStack(FConversionContext& Context, bool bIsSceneImport, const FString& StackName, UClass* TranslatorClass, EInterchangeTranslatorAssetType TranslatorAssetType, const TArray<FSoftObjectPath>& PipelinePaths)
		{
			const EImportPresetType ImportType = bIsSceneImport ? EImportPresetType::LevelImport : EImportPresetType::AssetImport;
			const FSoftObjectPath PresetPath = CreatePresetAsset(Context, StackName, ImportType, TranslatorClass, TranslatorAssetType, PipelinePaths);
			if (!PresetPath.IsNull())
			{
				Context.Report.PresetObjectPaths.Add(PresetPath.ToString());
			}
		}

		void ConvertImportSettings(FConversionContext& Context, bool bIsSceneImport)
		{
			const FInterchangeImportSettings& InterchangeImportSettings = FInterchangeProjectSettingsUtils::GetImportSettings(Context.ProjectSettings, bIsSceneImport);

			TMap<FName, EInterchangeTranslatorAssetType> MappingStackNameToAssetType;
			if (!bIsSceneImport)
			{
				const TMap<EInterchangeTranslatorAssetType, FName>& PipelineStackOverride = Context.ProjectSettings.ContentImportSettings.DefaultPipelineStackOverride;
				MappingStackNameToAssetType.Reserve(PipelineStackOverride.Num());

				for (const TPair<EInterchangeTranslatorAssetType, FName>& Override : PipelineStackOverride)
				{
					MappingStackNameToAssetType.Add(Override.Value, Override.Key);
				}
			}

			UClass* TranslatorBaseClass = UInterchangeTranslatorBase::StaticClass();
			for (const TPair<FName, FInterchangePipelineStack>& PipelineStackInfo : InterchangeImportSettings.PipelineStacks)
			{
				const FString StackName = PipelineStackInfo.Key.ToString();
				const FInterchangePipelineStack& PipelineStack = PipelineStackInfo.Value;

				const EInterchangeTranslatorAssetType* FoundTranslatorAssetTypePtr = MappingStackNameToAssetType.Find(PipelineStackInfo.Key);
				const EInterchangeTranslatorAssetType StackAssetType = FoundTranslatorAssetTypePtr ? *FoundTranslatorAssetTypePtr : EInterchangeTranslatorAssetType::All;
				ConvertPipelineStack(Context, bIsSceneImport, StackName, TranslatorBaseClass, StackAssetType, PipelineStack.Pipelines);

				// If applicable, check to see if a specific pipeline stack is associated with this translator
				for (const FInterchangeTranslatorPipelines& TranslatorPipelines : PipelineStack.PerTranslatorPipelines)
				{
					if (UClass* TranslatorClass = TranslatorPipelines.Translator.LoadSynchronous())
					{
						const EInterchangeTranslatorAssetType TranslatorAssetType = TranslatorClass->GetDefaultObject<UInterchangeTranslatorBase>()->GetSupportedAssetTypes();
						ConvertPipelineStack(Context, bIsSceneImport, StackName, TranslatorClass, TranslatorAssetType, TranslatorPipelines.Pipelines);
					}
				}
			}
		}

		/**
		 * Writes the object path of every converted preset to [ProjectDir]/Config/InterchangeProjectSettings.ini, one "+PresetAssets=(PresetAsset=\"...\")" line each, lexically sorted.
		 * The lines are the entries of the preset project settings extension, which end up in the Default profile when the config loads.
		 * The file is meant to be merged by hand in the appropriate config file.
		 */
		bool SavePresetsToExternalFile(const TSet<FString>& PresetObjectPaths)
		{
			TArray<FString> SortedPresetObjectPaths = PresetObjectPaths.Array();
			SortedPresetObjectPaths.Sort();

			FString FileContent = FString::Printf(TEXT("[%s]%s"), *UInterchangePresetProjectSettingsExtension::StaticClass()->GetPathName(), LINE_TERMINATOR);
			for (const FString& PresetObjectPath : SortedPresetObjectPaths)
			{
				FileContent += FString::Printf(TEXT("+PresetAssets=(PresetAsset=\"%s\")%s"), *PresetObjectPath, LINE_TERMINATOR);
			}

			const FString ConfigFilename = FPaths::Combine(FPaths::ProjectConfigDir(), ExternalSettingsFilename);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(ConfigFilename), true);
			MakeFileWritable(ConfigFilename);
			if (!FFileHelper::SaveStringToFile(FileContent, *ConfigFilename))
			{
				UE_LOGF(LogInterchangePresetAsset, Error, "The presets could not be written to %ls.", *ConfigFilename);
				return false;
			}

			UE_LOGF(LogInterchangePresetAsset, Display, "  The paths of %d preset(s) were written to %ls, merge them in the appropriate config file.", SortedPresetObjectPaths.Num(), *ConfigFilename);
			return true;
		}

		void LogConversionReport(const FConversionReport& Report)
		{
			UE_LOGF(LogInterchangePresetAsset, Display, "Pipeline stacks to presets conversion: %d preset(s) created, %d updated, %d already up to date, %d left untouched, %d failed.",
				Report.CreatedCount, Report.UpdatedCount, Report.UpToDateCount, Report.SkippedCount, Report.FailedCount);

			for (const FString& Detail : Report.Details)
			{
				UE_LOGF(LogInterchangePresetAsset, Display, "  %ls", *Detail);
			}
		}
	}

	bool ConvertProjectStacksToPresets(bool bForceOverrideEnginePresets)
	{
		const UInterchangeProjectSettings* ProjectSettings = GetDefault<UInterchangeProjectSettings>();
		if (!ProjectSettings)
		{
			return false;
		}

		FConversionContext Context{ *ProjectSettings, bForceOverrideEnginePresets || GImportPresetConvertOverrideEnginePresets };
		ConvertImportSettings(Context, false);
		ConvertImportSettings(Context, true);

		LogConversionReport(Context.Report);

		const bool bPresetsSaved = Context.Report.PresetObjectPaths.IsEmpty() || SavePresetsToExternalFile(Context.Report.PresetObjectPaths);
		return Context.Report.FailedCount == 0 && bPresetsSaved;
	}
}

FAssetCategoryPath UAssetDefinition_InterchangeImportPresetAsset::Interchange(LOCTEXT("Interchange_Category_Path", "Interchange"));

EAssetCommandResult UAssetDefinition_InterchangeImportPresetAsset::OpenAssets(const FAssetOpenArgs& OpenArgs) const
{
	using namespace UE::Interchange;

	if (GImportPresetInternalOnly)
	{
		return EAssetCommandResult::Handled;
	}

	for (UInterchangeImportPresetAsset* ImportPreset : OpenArgs.LoadObjects<UInterchangeImportPresetAsset>())
	{
		if (!ImportPreset->IsEditable())
		{
			UE_LOGF(LogInterchangePresetAsset, Warning, "Cannot open detail panel on %ls because it is not editable.", *ImportPreset->GetName());
			continue;
		}

		FSimpleAssetEditor::CreateEditor(EToolkitMode::Standalone, OpenArgs.ToolkitHost, ImportPreset);
	}

	return EAssetCommandResult::Handled;
}

TSoftClassPtr<UObject> UAssetDefinition_InterchangeImportPresetAsset::GetAssetClass() const
{
	return UInterchangeImportPresetAsset::StaticClass();
}

UThumbnailInfo* UAssetDefinition_InterchangeImportPresetAsset::LoadThumbnailInfo(const FAssetData& InAssetData) const
{
	using namespace UE::Interchange;

	if (GImportPresetInternalOnly)
	{
		return nullptr;
	}

	return UE::Editor::FindOrCreateThumbnailInfo(InAssetData.GetAsset(), USceneThumbnailInfo::StaticClass());
}

UInterchangeImportPresetAssetFactory::UInterchangeImportPresetAssetFactory()
{
	using namespace UE::Interchange;

	if (GImportPresetInternalOnly)
	{
		bCreateNew = false;
		bEditAfterNew = false;
		bEditorImport = false;
		SupportedClass = nullptr;
		return;
	}

	bCreateNew = true;
	bEditAfterNew = false;
	bEditorImport = false;
	SupportedClass = UInterchangeImportPresetAsset::StaticClass();
}

UObject* UInterchangeImportPresetAssetFactory::FactoryCreateNew(UClass* Class, UObject* InParent, FName InName, EObjectFlags InFlags, UObject* Context, FFeedbackContext* Warn)
{
	UInterchangeImportPresetAsset* ImportPreset = nullptr;
	if (TranslatorClass && TranslatorClass->IsChildOf(UInterchangeTranslatorBase::StaticClass()))
	{
		ImportPreset = NewObject<UInterchangeImportPresetAsset>(InParent, InName, InFlags | RF_Transactional);
		ImportPreset->SetTranslatorClass(TranslatorClass);
	}
	return ImportPreset;
}

FText UInterchangeImportPresetAssetFactory::GetDisplayName() const
{
	using namespace UE::Interchange;

	if (GImportPresetInternalOnly)
	{
		return FText::GetEmpty();
	}

	return LOCTEXT("ImportPresetAssetFactory_MenuEntry", "Interchange Import Preset");
}

bool UInterchangeImportPresetAssetFactory::ShouldShowInNewMenu() const
{
	return !GImportPresetInternalOnly && Super::ShouldShowInNewMenu();
}

bool UInterchangeImportPresetAssetFactory::ConfigureProperties()
{
	using namespace UE::Interchange;
	using namespace UE::Interchange::PresetAsset;

	if (GImportPresetInternalOnly)
	{
		return false;
	}

	FClassViewerInitializationOptions Options;
	Options.Mode = EClassViewerMode::ClassPicker;

	TSharedPtr<FInterchangePipelineClassViewerFilter> Filter = MakeShared<FInterchangePipelineClassViewerFilter>();
	Options.ClassFilters.Add(Filter.ToSharedRef());

	//CLASS_HideDropDown prevent sub preset to show in the list
	Filter->DisallowedClassFlags = CLASS_Deprecated | CLASS_HideDropDown | CLASS_Hidden | CLASS_Transient;
	Filter->AllowedChildrenOfClasses.Add(UInterchangeTranslatorBase::StaticClass());

	const FText TitleText = LOCTEXT("ImportPresetAssetFactory_CreateOptions", "Pick a Translator Class");
	UClass* ChosenClass = nullptr;
	const bool bPressedOk = SClassPickerDialog::PickClass(TitleText, Options, ChosenClass, UInterchangeTranslatorBase::StaticClass());

	if (bPressedOk)
	{
		TranslatorClass = ChosenClass;
	}

	return bPressedOk;
}

#undef LOCTEXT_NAMESPACE
