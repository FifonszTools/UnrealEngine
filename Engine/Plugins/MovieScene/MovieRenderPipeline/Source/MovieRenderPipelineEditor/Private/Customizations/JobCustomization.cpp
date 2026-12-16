// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Customizations/JobCustomization.h"

#include "Customizations/MoviePipelineCustomizationUtils.h"
#include "Customizations/MoviePipelineBasicConfigCustomization.h"

// MovieRenderPipeline
#include "Graph/MovieGraphConfig.h"
#include "Graph/MovieGraphDataSourceConfig.h"
#include "Graph/MovieGraphCustomizationUtils.h"
#include "MovieJobVariableAssignmentContainer.h"
#include "MoviePipelineBasicConfig.h"
#include "MoviePipelineEditorBlueprintLibrary.h"
#include "MoviePipelinePrimaryConfig.h"
#include "MoviePipelineQueue.h"
#include "Widgets/MoviePipelineQueuePanelUtils.h"
#include "Widgets/SMoviePipelineQueueEditor.h"

// Engine / PropertyEditor
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "IDetailPropertyRow.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyHandle.h"

// Framework
#include "Algo/AllOf.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Misc/ITransaction.h"
#include "Misc/TransactionObjectEvent.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"

// Slate / Widgets
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "MoviePipelineEditor"

namespace UE::MovieRenderPipelineEditor::Private::JobCustomization
{
	/** Returns the value that every job in InJobs has, or nothing if the values differ (or there are no jobs). */
	template <typename ValueType>
	TOptional<ValueType> GetCommonJobValue(const TArray<TWeakObjectPtr<UMoviePipelineExecutorJob>>& InJobs, TFunctionRef<ValueType(const UMoviePipelineExecutorJob&)> InGetValue)
	{
		TOptional<ValueType> CommonValue;
		for (const TWeakObjectPtr<UMoviePipelineExecutorJob>& WeakJob : InJobs)
		{
			if (const UMoviePipelineExecutorJob* Job = WeakJob.Get())
			{
				ValueType JobValue = InGetValue(*Job);
				if (CommonValue.IsSet() && (CommonValue.GetValue() != JobValue))
				{
					return TOptional<ValueType>();
				}
				CommonValue = MoveTemp(JobValue);
			}
		}
		return CommonValue;
	}

	EMoviePipelineConfigMode GetJobConfigMode(const UMoviePipelineExecutorJob& InJob)
	{
		return InJob.GetConfigMode();
	}
}

TSharedRef<IDetailCustomization> FJobDetailsCustomization::MakeInstance()
{
	return MakeShared<FJobDetailsCustomization>();
}

void FJobDetailsCustomization::PendingDelete()
{
	// Unregister delegates. It's important to do this in PendingDelete() vs the destructor because the destructor is not called before the next
	// details panel is created (via ForceRefreshDetails()), leading to an exponential increase in the number of delegates registered.

	UPackage::PackageSavedWithContextEvent.RemoveAll(this);

	for (const TArray<TWeakObjectPtr<UMoviePipelineExecutorJob>>* Jobs : { &SelectedJobs, &SelectedShotOwnerJobs })
	{
		for (const TWeakObjectPtr<UMoviePipelineExecutorJob>& WeakJob : *Jobs)
		{
			if (UMoviePipelineExecutorJob* Job = WeakJob.Get())
			{
				Job->OnJobGraphPresetChanged.RemoveAll(this);
				Job->OnJobConfigModeChanged.RemoveAll(this);
			}
		}
	}

	for (const TWeakObjectPtr<UMoviePipelineExecutorShot>& WeakShot : SelectedShots)
	{
		if (UMoviePipelineExecutorShot* Shot = WeakShot.Get())
		{
			Shot->OnShotGraphPresetChanged.RemoveAll(this);
		}
	}

	if (GEditor)
	{
		GEditor->UnregisterForUndo(this);
	}
}

void FJobDetailsCustomization::CustomizeDetails(const TSharedPtr<IDetailLayoutBuilder>& InDetailBuilder)
{
	WeakDetailBuilder = InDetailBuilder;
	CustomizeDetails(*InDetailBuilder);
}

void FJobDetailsCustomization::RequestLayoutRefresh() const
{
	if (bIsRefreshSuppressed)
	{
		return;
	}

	// The builder must not be kept alive by this call: refreshing replaces the layout, and requires it to be uniquely owned
	if (IDetailLayoutBuilder* LiveDetailBuilder = WeakDetailBuilder.Pin().Get())
	{
		LiveDetailBuilder->ForceRefreshDetails();
	}
}

void FJobDetailsCustomization::RefreshLayout(const FString&, UPackage*, FObjectPostSaveContext) const
{
	RequestLayoutRefresh();
}

void FJobDetailsCustomization::RefreshLayout(UMoviePipelineExecutorShot*, UMovieGraphConfig*) const
{
	RequestLayoutRefresh();
}

void FJobDetailsCustomization::RefreshLayout(UMoviePipelineExecutorJob*, UMovieGraphConfig*) const
{
	RequestLayoutRefresh();
}

void FJobDetailsCustomization::RefreshLayout(UMoviePipelineExecutorJob*, EMoviePipelineConfigMode) const
{
	RequestLayoutRefresh();
}

bool FJobDetailsCustomization::MatchesContext(const FTransactionContext& InContext, const TArray<TPair<UObject*, FTransactionObjectEvent>>& TransactionObjectContexts) const
{
	return TransactionObjectContexts.ContainsByPredicate([this](const TPair<UObject*, FTransactionObjectEvent>& TransactionObjectContext)
	{
		return IsCustomizedObjectOrSubobject(TransactionObjectContext.Key);
	});
}

void FJobDetailsCustomization::PostUndo(bool bSuccess)
{
	// Undo can swap in different variable assignments (or a differently laid out assignment bag), which the existing rows can't display
	RequestLayoutRefresh();
}

void FJobDetailsCustomization::PostRedo(bool bSuccess)
{
	RequestLayoutRefresh();
}

bool FJobDetailsCustomization::IsCustomizedObjectOrSubobject(const UObject* InObject) const
{
	if (!InObject)
	{
		return false;
	}

	auto IsObjectOrSubobjectOf = [InObject](const UObject* InCustomizedObject)
	{
		return InCustomizedObject && ((InObject == InCustomizedObject) || InObject->IsIn(InCustomizedObject));
	};

	for (const TArray<TWeakObjectPtr<UMoviePipelineExecutorJob>>* Jobs : { &SelectedJobs, &SelectedShotOwnerJobs })
	{
		for (const TWeakObjectPtr<UMoviePipelineExecutorJob>& WeakJob : *Jobs)
		{
			if (IsObjectOrSubobjectOf(WeakJob.Get()))
			{
				return true;
			}
		}
	}

	for (const TWeakObjectPtr<UMoviePipelineExecutorShot>& WeakShot : SelectedShots)
	{
		if (IsObjectOrSubobjectOf(WeakShot.Get()))
		{
			return true;
		}
	}

	return false;
}

void FJobDetailsCustomization::ModifySelectedJobs(const FText& InTransactionText, TFunctionRef<void(UMoviePipelineExecutorJob&)> InFunction)
{
	{
		const FScopedTransaction Transaction(InTransactionText);

		// Each job announces its own change (eg, of its graph preset or configuration mode), which would rebuild the layout once per job
		TGuardValue<bool> SuppressRefreshGuard(bIsRefreshSuppressed, true);

		// Iterate a copy, since the jobs the customization tracks shouldn't be able to change while the function runs
		const TArray<TWeakObjectPtr<UMoviePipelineExecutorJob>> JobsToModify = SelectedJobs;
		for (const TWeakObjectPtr<UMoviePipelineExecutorJob>& WeakJob : JobsToModify)
		{
			if (UMoviePipelineExecutorJob* Job = WeakJob.Get())
			{
				InFunction(*Job);
			}
		}
	}

	RequestLayoutRefresh();
}

void FJobDetailsCustomization::CustomizeDetails(IDetailLayoutBuilder& InDetailBuilder)
{
	using namespace UE::MovieRenderPipelineEditor::Private;

	DetailBuilder = &InDetailBuilder;

	// Refresh the customization every time a save happens. Use this opportunity to update the variables in the UI. We could update the UI before
	// a save occurs, but this would be very difficult to get right when multiple subgraphs are involved.
	UPackage::PackageSavedWithContextEvent.AddSP(this, &FJobDetailsCustomization::RefreshLayout);

	TArray<TWeakObjectPtr<UObject>> ObjectsBeingCustomized;
	InDetailBuilder.GetObjectsBeingCustomized(ObjectsBeingCustomized);

	TArray<UMoviePipelineExecutorJob*> Jobs;
	TArray<UMoviePipelineExecutorShot*> Shots;

	for (const TWeakObjectPtr<UObject>& SelectedObject : ObjectsBeingCustomized)
	{
		if (UMoviePipelineExecutorJob* SelectedJobTemp = Cast<UMoviePipelineExecutorJob>(SelectedObject.Get()))
		{
			Jobs.Add(SelectedJobTemp);
		}
		else if (UMoviePipelineExecutorShot* SelectedShotTemp = Cast<UMoviePipelineExecutorShot>(SelectedObject.Get()))
		{
			Shots.Add(SelectedShotTemp);
		}
	}

	// Hide the original assignments properties (since they present an asset picker by default) for both jobs and shots
	const TSharedRef<IPropertyHandle> JobAssignmentsProperty =
		InDetailBuilder.GetProperty(TEXT("GraphVariableAssignments"), UMoviePipelineExecutorJob::StaticClass());
	const TSharedRef<IPropertyHandle> ShotAssignmentsProperty =
		InDetailBuilder.GetProperty(TEXT("GraphVariableAssignments"), UMoviePipelineExecutorShot::StaticClass());
	const TSharedRef<IPropertyHandle> ShotPrimaryGraphAssignmentsProperty =
		InDetailBuilder.GetProperty(TEXT("PrimaryGraphVariableAssignments"), UMoviePipelineExecutorShot::StaticClass());
	InDetailBuilder.HideProperty(JobAssignmentsProperty);
	InDetailBuilder.HideProperty(ShotAssignmentsProperty);
	InDetailBuilder.HideProperty(ShotPrimaryGraphAssignmentsProperty);
	InDetailBuilder.HideProperty(
		InDetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UMoviePipelineExecutorJob, JobName)));
	InDetailBuilder.HideProperty(
		InDetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UMoviePipelineExecutorJob, Sequence)));

	// A job's data source shows as the settings of what it renders, in place of a picker for its class; a level sequence job
	// has none, so it shows nothing. Settings show only when every selected job has one, as Map shows one value for all of them.
	InDetailBuilder.HideProperty(
		InDetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UMoviePipelineExecutorJob, DataSource)));
	if (!Jobs.IsEmpty() && Shots.IsEmpty())
	{
		TArray<UObject*> DataSources;
		for (const UMoviePipelineExecutorJob* Job : Jobs)
		{
			if (Job->DataSource)
			{
				DataSources.Add(Job->DataSource);
			}
		}
		if (DataSources.Num() == Jobs.Num())
		{
			InDetailBuilder.EditCategory(TEXT("Movie Render Pipeline"))
				.AddExternalObjects(DataSources, EPropertyLocation::Default, FAddPropertyParams().HideRootObjectNode(true));
		}
	}

	if (!Jobs.IsEmpty() && Shots.IsEmpty())
	{
		const auto GetMapPath = [ObjectsBeingCustomized]()
		{
			FSoftObjectPath MapPath;
			for (int32 Index = 0; Index < ObjectsBeingCustomized.Num(); ++Index)
			{
				const UMoviePipelineExecutorJob* Job = Cast<UMoviePipelineExecutorJob>(ObjectsBeingCustomized[Index].Get());
				if (!Job || (Index > 0 && Job->Map != MapPath))
				{
					return FSoftObjectPath();
				}
				MapPath = Job->Map;
			}
			return MapPath;
		};

		// Customize the appearance of the "Job" property
		const TSharedRef<IPropertyHandle> MapProperty = InDetailBuilder.GetProperty(GET_MEMBER_NAME_CHECKED(UMoviePipelineExecutorJob, Map));
		if (IDetailPropertyRow* MapRow = InDetailBuilder.EditDefaultProperty(MapProperty))
		{
			TSharedPtr<SWidget> NameWidget;
			TSharedPtr<SWidget> ValueWidget;
			FDetailWidgetRow DefaultRow;
			MapRow->GetDefaultWidgets(NameWidget, ValueWidget, DefaultRow);
			FDetailWidgetRow& CustomRow = MapRow->CustomWidget();
			CustomRow = DefaultRow;
			CustomRow
				.ValueContent()
				.MaxDesiredWidth(TOptional<float>())
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					[
						ValueWidget.ToSharedRef()
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(2.f, 0.f)
					[
						PropertyCustomizationHelpers::MakeEditButton(
							FSimpleDelegate::CreateLambda([GetMapPath]()
							{
								OpenMap(GetMapPath());
							}),
							LOCTEXT("EditJobMap", "Edit this map"),
							TAttribute<bool>::CreateLambda([GetMapPath]()
							{
								return CanOpenMap(GetMapPath());
							}))
					]
				];
		}
	}

	// The customized UI below is only displayed if the selection is made up entirely of jobs, or entirely of shots
	const bool bAreJobsSelected = !Jobs.IsEmpty() && Shots.IsEmpty();
	const bool bAreShotsSelected = !Shots.IsEmpty() && Jobs.IsEmpty();
	if (!bAreJobsSelected && !bAreShotsSelected)
	{
		return;
	}

	if (GEditor)
	{
		GEditor->RegisterForUndo(this);
	}

	// The jobs whose configuration applies to the selection: the selected jobs themselves, or the jobs that own the selected shots
	TArray<UMoviePipelineExecutorJob*> ConfigJobs;
	bool bAllShotsHaveJob = true;

	// Refresh the UI if the graph preset changes (so the new variable assignments are displayed)
	if (bAreShotsSelected)
	{
		for (UMoviePipelineExecutorShot* Shot : Shots)
		{
			SelectedShots.Add(Shot);
			Shot->OnShotGraphPresetChanged.AddSP(this, &FJobDetailsCustomization::RefreshLayout);

			// Also listen for changes to the primary job. Changes to the primary job can trigger an update to shot variable assignments.
			if (UMoviePipelineExecutorJob* PrimaryJob = Shot->GetTypedOuter<UMoviePipelineExecutorJob>())
			{
				if (!ConfigJobs.Contains(PrimaryJob))
				{
					ConfigJobs.Add(PrimaryJob);
					SelectedShotOwnerJobs.Add(PrimaryJob);
				}
			}
			else
			{
				bAllShotsHaveJob = false;
			}
		}
	}
	else
	{
		ConfigJobs = Jobs;
		SelectedJobs.Append(Jobs);
	}

	for (UMoviePipelineExecutorJob* Job : ConfigJobs)
	{
		Job->OnJobGraphPresetChanged.AddSP(this, &FJobDetailsCustomization::RefreshLayout);
		Job->OnJobConfigModeChanged.AddSP(this, &FJobDetailsCustomization::RefreshLayout);
	}

	// Settings specific to a configuration mode are only displayed if the whole selection uses that mode
	const bool bHasConfigJobs = !ConfigJobs.IsEmpty() && bAllShotsHaveJob;
	const bool bIsGraphMode = bHasConfigJobs && Algo::AllOf(ConfigJobs, [](const UMoviePipelineExecutorJob* Job)
	{
		return Job->IsUsingGraphConfiguration();
	});
	// Guard on the BasicConfig pointer -- the enum may indicate Basic before the object is ready.
	const bool bIsBasicMode = bHasConfigJobs && Algo::AllOf(ConfigJobs, [](const UMoviePipelineExecutorJob* Job)
	{
		return Job->IsUsingBasicConfiguration() && Job->GetBasicConfig();
	});
	const bool bHasMixedConfigModes = !ConfigJobs.IsEmpty() && !Algo::AllOf(ConfigJobs, [FirstConfigMode = ConfigJobs[0]->GetConfigMode()](const UMoviePipelineExecutorJob* Job)
	{
		return Job->GetConfigMode() == FirstConfigMode;
	});

	// Set up the categories for variable assignments.
	IDetailCategoryBuilder& PrimaryGraphVariablesCategory = InDetailBuilder.EditCategory(
		"PrimaryGraphVariables", LOCTEXT("PrimaryGraphVariablesCategory", "Primary Graph Variables"));
	IDetailCategoryBuilder& PrimaryGraphVariablesShotOverridesCategory = InDetailBuilder.EditCategory(
		"PrimaryGraphVariablesShotOverrides", LOCTEXT("PrimaryGraphVariablesShotOverridesCategory", "Primary Graph Variables (shot overrides)"));
	IDetailCategoryBuilder& ShotGraphVariablesCategory = InDetailBuilder.EditCategory(
		"ShotGraphVariables", LOCTEXT("ShotGraphVariablesCategory", "Shot Graph Variables"));

	// Set all categories as hidden by default. Individual categories will be made visible if variables are added under them.
	PrimaryGraphVariablesCategory.SetCategoryVisibility(false);
	PrimaryGraphVariablesShotOverridesCategory.SetCategoryVisibility(false);
	ShotGraphVariablesCategory.SetCategoryVisibility(false);

	if (bIsGraphMode)
	{
		using FVariableAssignments = TArray<TObjectPtr<UMovieJobVariableAssignmentContainer>>;

		if (bAreShotsSelected)
		{
			TArray<const FVariableAssignments*> ShotAssignments;
			TArray<const FVariableAssignments*> ShotPrimaryGraphAssignments;
			for (UMoviePipelineExecutorShot* Shot : Shots)
			{
				ShotAssignments.Add(&Shot->GetGraphVariableAssignments());
				ShotPrimaryGraphAssignments.Add(&Shot->GetPrimaryGraphVariableAssignments());
			}

			const FText ShotGraphsNotSharedText = LOCTEXT("ShotGraphsNotSharedInfo", "Some selected shots use different graphs; only shared graph variables are shown.");
			AddVariableAssignmentsForMultipleOwners(ShotAssignments, ShotGraphVariablesCategory, DetailBuilder, ShotGraphsNotSharedText);
			AddVariableAssignmentsForMultipleOwners(ShotPrimaryGraphAssignments, PrimaryGraphVariablesShotOverridesCategory, DetailBuilder, ShotGraphsNotSharedText);
		}
		else
		{
			TArray<const FVariableAssignments*> JobAssignments;
			for (UMoviePipelineExecutorJob* Job : Jobs)
			{
				JobAssignments.Add(&Job->GetGraphVariableAssignments());
			}

			const FText JobGraphsNotSharedText = LOCTEXT("JobGraphsNotSharedInfo", "Some selected jobs use different graphs; only shared graph variables are shown.");
			AddVariableAssignmentsForMultipleOwners(JobAssignments, PrimaryGraphVariablesCategory, DetailBuilder, JobGraphsNotSharedText);
		}
	}

	IDetailCategoryBuilder& MovieRenderPipelineCategory = InDetailBuilder.EditCategory("Movie Render Pipeline");

	// The Console Variable Overrides category should be collapsed by default. It's considered advanced, and most people won't need to use it.
	IDetailCategoryBuilder& ConsoleVariableOverridesCategory = InDetailBuilder.EditCategory("Console Variable Overrides");
	ConsoleVariableOverridesCategory.InitiallyCollapsed(true);

	// Add Configuration mode row (only for primary jobs, not shots).
	if (bAreJobsSelected)
	{
		AddConfigurationModeRow(MovieRenderPipelineCategory);
	}

	if (bHasMixedConfigModes)
	{
		AddInfoRow(MovieRenderPipelineCategory, bAreShotsSelected
			? LOCTEXT("ShotJobsMixedConfigModesInfo", "The jobs of the selected shots use different configuration modes; mode-specific settings are hidden.")
			: LOCTEXT("JobsMixedConfigModesInfo", "Selected jobs use different configuration modes; mode-specific settings are hidden."));
	}

	// In Basic mode, surface Basic config properties organized into Output and Rendering categories.
	// For primary jobs: display the jobs' BasicConfigs (always editable).
	// For shots: display the shots' BasicShotConfigs with per-property override toggles.
	// Config lifetime: each is held as a UPROPERTY on its job/shot, which the details panel references
	// via TWeakObjectPtr. The panel is rebuilt (ForceRefreshDetails) on any mode/preset change, so
	// the configs captured by the Basic config rows stay valid as long as the owning jobs/shots stay alive.
	TArray<UMoviePipelineBasicConfig*> ActiveConfigs;
	if (bIsBasicMode)
	{
		if (bAreJobsSelected)
		{
			for (const UMoviePipelineExecutorJob* Job : Jobs)
			{
				ActiveConfigs.Add(Job->GetBasicConfig());
			}
		}
		else
		{
			for (UMoviePipelineExecutorShot* Shot : Shots)
			{
				ActiveConfigs.Add(Shot->GetBasicShotConfig());
			}
		}

		// Shots added after the job switched to Basic mode have no config until one is set up for them. Edits would silently skip those, so
		// only show the settings if every selected item has a config.
		if (ActiveConfigs.Contains(nullptr))
		{
			const bool bHasAnyConfig = ActiveConfigs.ContainsByPredicate([](const UMoviePipelineBasicConfig* InConfig)
			{
				return InConfig != nullptr;
			});

			if (bHasAnyConfig)
			{
				AddInfoRow(MovieRenderPipelineCategory, bAreShotsSelected
					? LOCTEXT("ShotsMissingBasicConfigInfo", "Some of the selected shots have no Basic settings; Basic settings are hidden.")
					: LOCTEXT("JobsMissingBasicConfigInfo", "Some of the selected jobs have no Basic settings; Basic settings are hidden."));
			}
			else
			{
				AddInfoRow(MovieRenderPipelineCategory, bAreShotsSelected
					? LOCTEXT("ShotsWithoutBasicConfigInfo", "The selected shots have no Basic settings.")
					: LOCTEXT("JobsWithoutBasicConfigInfo", "The selected jobs have no Basic settings."));
			}

			ActiveConfigs.Reset();
		}
	}

	if (!ActiveConfigs.IsEmpty())
	{
		AddBasicConfigProperties(InDetailBuilder, ActiveConfigs, bAreShotsSelected);

		// Re-acquire categories created by the helpers above
		// (EditCategory returns the existing builder when called with the same ID).
		IDetailCategoryBuilder& OutputCategory = InDetailBuilder.EditCategory("Output");
		IDetailCategoryBuilder& RenderingCategory = InDetailBuilder.EditCategory("Rendering");

		// Give the categories a specific ordering for Basic mode.
		int32 SortOrder = 0;
		MovieRenderPipelineCategory.SetSortOrder(SortOrder);
		OutputCategory.SetSortOrder(++SortOrder);
		RenderingCategory.SetSortOrder(++SortOrder);
		ConsoleVariableOverridesCategory.SetSortOrder(++SortOrder);
	}
	else
	{
		// Give the categories a specific ordering for Graph/Legacy mode.
		int32 SortOrder = 0;
		MovieRenderPipelineCategory.SetSortOrder(SortOrder);
		PrimaryGraphVariablesCategory.SetSortOrder(++SortOrder);
		PrimaryGraphVariablesShotOverridesCategory.SetSortOrder(++SortOrder);
		ShotGraphVariablesCategory.SetSortOrder(++SortOrder);
		ConsoleVariableOverridesCategory.SetSortOrder(++SortOrder);
	}
}

void FJobDetailsCustomization::AddConfigurationModeRow(IDetailCategoryBuilder& InCategory)
{
	using namespace UE::MovieRenderPipelineEditor::Private::JobCustomization;

	const TWeakPtr<IDetailLayoutBuilder> CachedBuilder = WeakDetailBuilder;
	const TArray<TWeakObjectPtr<UMoviePipelineExecutorJob>> WeakJobs = SelectedJobs;
	const TWeakPtr<FJobDetailsCustomization> WeakThis = StaticCastSharedRef<FJobDetailsCustomization>(AsShared());

	// Configuration mode segmented control. No segment is highlighted if the selected jobs use different modes; clicking a segment switches
	// every selected job to that mode.
	const TSharedRef<SWidget> ConfigButtonBox =
		SNew(SSegmentedControl<EMoviePipelineConfigMode>)
		.Style(&UE::MovieRenderPipelineEditor::Private::GetConfigModeSegmentedControlStyle())
		.Values_Lambda([WeakJobs]()
		{
			TArray<EMoviePipelineConfigMode> CommonModes;
			const TOptional<EMoviePipelineConfigMode> CommonMode = GetCommonJobValue<EMoviePipelineConfigMode>(WeakJobs, &GetJobConfigMode);
			if (CommonMode.IsSet())
			{
				CommonModes.Add(CommonMode.GetValue());
			}
			return CommonModes;
		})
		.OnValueChanged_Lambda([WeakThis](const EMoviePipelineConfigMode NewMode)
		{
			const TSharedPtr<FJobDetailsCustomization> This = WeakThis.Pin();
			if (!This)
			{
				return;
			}

			This->ModifySelectedJobs(LOCTEXT("SetConfigMode_Transaction", "Set Configuration Mode"), [NewMode](UMoviePipelineExecutorJob& Job)
			{
				Job.Modify();
				if (!Job.SetConfigMode(NewMode))
				{
					// SetConfigMode fails for Graph when no graph is assigned; assign the default
					// from project settings. AssignDefaultGraphPresetToJob calls SetGraphPreset,
					// which internally switches ConfigMode to Graph.
					SMoviePipelineQueueEditor::AssignDefaultGraphPresetToJob(&Job);
				}
				else if (NewMode == EMoviePipelineConfigMode::Preset)
				{
					UMoviePipelineEditorBlueprintLibrary::EnsureJobHasDefaultSettings(&Job);
				}
			});
		})
		+ SSegmentedControl<EMoviePipelineConfigMode>::Slot(EMoviePipelineConfigMode::Basic)
			.Text(LOCTEXT("ConfigMode_Basic", "Basic"))
		+ SSegmentedControl<EMoviePipelineConfigMode>::Slot(EMoviePipelineConfigMode::Graph)
			.Text(LOCTEXT("ConfigMode_Graph", "Graph"))
		+ SSegmentedControl<EMoviePipelineConfigMode>::Slot(EMoviePipelineConfigMode::Preset)
			.Text(LOCTEXT("ConfigMode_Preset", "Preset"));

	// Makes an asset picker that shows the asset common to all selected jobs (InGetAssetPath) and assigns the picked asset to all of them
	// (InSetAsset). If the jobs have different assets, the picker is empty and a "Multiple Values" label is shown next to it.
	auto MakeAssetPicker = [WeakJobs, WeakThis](
		const UClass* InAllowedClass,
		const TFunction<FString(const UMoviePipelineExecutorJob&)>& InGetAssetPath,
		const FText& InTransactionText,
		const TFunction<void(UMoviePipelineExecutorJob&, UObject*)>& InSetAsset) -> TSharedRef<SWidget>
	{
		auto GetCommonAssetPath = [WeakJobs, InGetAssetPath]()
		{
			return GetCommonJobValue<FString>(WeakJobs, InGetAssetPath);
		};

		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			[
				SNew(SObjectPropertyEntryBox)
				.AllowedClass(InAllowedClass)
				.ObjectPath_Lambda([GetCommonAssetPath]() -> FString
				{
					return GetCommonAssetPath().Get(FString());
				})
				.OnObjectChanged_Lambda([WeakThis, InTransactionText, InSetAsset](const FAssetData& AssetData)
				{
					if (const TSharedPtr<FJobDetailsCustomization> This = WeakThis.Pin())
					{
						UObject* Asset = AssetData.GetAsset();
						This->ModifySelectedJobs(InTransactionText, [&InSetAsset, Asset](UMoviePipelineExecutorJob& Job)
						{
							Job.Modify();
							InSetAsset(Job, Asset);
						});
					}
				})
				.AllowClear(true)
				.DisplayThumbnail(false)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Font(IDetailLayoutBuilder::GetDetailFontItalic())
				.Text(LOCTEXT("MultipleValues", "Multiple Values"))
				.Visibility_Lambda([GetCommonAssetPath]()
				{
					return GetCommonAssetPath().IsSet() ? EVisibility::Collapsed : EVisibility::Visible;
				})
			];
	};

	// Build the mode-dependent sub-widget. It's only displayed if the selected jobs all use the same mode.
	TSharedRef<SWidget> SubWidget = SNullWidget::NullWidget;
	const TOptional<EMoviePipelineConfigMode> CommonConfigMode = GetCommonJobValue<EMoviePipelineConfigMode>(WeakJobs, &GetJobConfigMode);

	if (CommonConfigMode.IsSet() && (CommonConfigMode.GetValue() == EMoviePipelineConfigMode::Basic))
	{
		// The Save... menu operates on a single job, so it's only available when one job is selected
		const TWeakObjectPtr<UMoviePipelineExecutorJob> WeakJob = (WeakJobs.Num() == 1) ? WeakJobs[0] : nullptr;
		if (WeakJob.IsValid())
		{
			// Save... combo button with menu.
			SubWidget = SNew(SComboButton)
				.OnGetMenuContent_Lambda([WeakJob, CachedBuilder]() -> TSharedRef<SWidget>
				{
					FMenuBuilder MenuBuilder(true, nullptr);

					MenuBuilder.BeginSection(NAME_None, LOCTEXT("SaveGraphSection", "Save Movie Render Graph"));
					{
						MenuBuilder.AddMenuEntry(
							LOCTEXT("SaveAsGraphConfig", "Save As Movie Render Graph Config..."),
							FText(),
							FSlateIcon(),
							FUIAction(FExecuteAction::CreateLambda([WeakJob, CachedBuilder]()
							{
								if (WeakJob.IsValid() && UMoviePipelineEditorBlueprintLibrary::SaveBasicConfigAsGraphConfig(WeakJob.Get()))
								{
									// SaveBasicConfigAsGraphConfig sets the graph preset on the job,
									// which switches the config mode to Graph.
									if (IDetailLayoutBuilder* LiveBuilder = CachedBuilder.Pin().Get())
									{
										LiveBuilder->ForceRefreshDetails();
									}
								}
							}))
						);
					}
					MenuBuilder.EndSection();

					MenuBuilder.BeginSection(NAME_None, LOCTEXT("SaveBasicSection", "Save Basic Config"));
					{
						MenuBuilder.AddMenuEntry(
							LOCTEXT("SaveBasicAsDefault", "Save Basic Config As Default"),
							LOCTEXT("SaveBasicAsDefaultTooltip", "Save the current Basic configuration as the default for new jobs."),
							FSlateIcon(),
							FUIAction(FExecuteAction::CreateLambda([WeakJob]()
							{
								if (const UMoviePipelineExecutorJob* Job = WeakJob.Get())
								{
									if (const UMoviePipelineBasicConfig* Config = Job->GetBasicConfig())
									{
										UMoviePipelineBasicConfig::SaveAsDefault(Config);
									}
								}
							}))
						);
					}
					MenuBuilder.EndSection();

					return MenuBuilder.MakeWidget();
				})
				.ButtonContent()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0, 0, 4, 0)
					[
						SNew(SImage)
						.Image(FAppStyle::Get().GetBrush("AssetEditor.SaveAsset"))
						.DesiredSizeOverride(FVector2D(16.f, 16.f))
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.TextStyle(FAppStyle::Get(), "SmallText")
						.Text(LOCTEXT("SaveBasicButton", "Save..."))
					]
				];
		}
	}
	else if (CommonConfigMode.IsSet() && (CommonConfigMode.GetValue() == EMoviePipelineConfigMode::Graph))
	{
		// Graph asset picker.
		SubWidget = MakeAssetPicker(
			UMovieGraphConfig::StaticClass(),
			[](const UMoviePipelineExecutorJob& Job) -> FString
			{
				const UMovieGraphConfig* Graph = Job.GetGraphPreset();
				return Graph ? Graph->GetPathName() : FString();
			},
			LOCTEXT("SetGraphPreset_Transaction", "Set Graph Preset"),
			[](UMoviePipelineExecutorJob& Job, UObject* Asset)
			{
				Job.SetGraphPreset(Cast<UMovieGraphConfig>(Asset));
			});
	}
	else if (CommonConfigMode.IsSet() && (CommonConfigMode.GetValue() == EMoviePipelineConfigMode::Preset))
	{
		// Preset asset picker.
		SubWidget = MakeAssetPicker(
			UMoviePipelinePrimaryConfig::StaticClass(),
			[](const UMoviePipelineExecutorJob& Job) -> FString
			{
				const UMoviePipelinePrimaryConfig* Preset = Job.GetPresetOrigin();
				return Preset ? Preset->GetPathName() : FString();
			},
			LOCTEXT("SetPresetOrigin_Transaction", "Set Preset"),
			[](UMoviePipelineExecutorJob& Job, UObject* Asset)
			{
				Job.SetPresetOrigin(Cast<UMoviePipelinePrimaryConfig>(Asset));
			});
	}

	// Single "Configuration" row: buttons on top, sub-widget below.
	InCategory.AddCustomRow(LOCTEXT("ConfigTypeFilter", "Configuration"))
		.NameContent()
		[
			SNew(STextBlock)
			.Text(LOCTEXT("ConfigTypeLabel", "Configuration"))
			.Font(IDetailLayoutBuilder::GetDetailFont())
		]
		.ValueContent()
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 2, 0, 4)
			[
				ConfigButtonBox
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SubWidget
			]
		];
}

#undef LOCTEXT_NAMESPACE
