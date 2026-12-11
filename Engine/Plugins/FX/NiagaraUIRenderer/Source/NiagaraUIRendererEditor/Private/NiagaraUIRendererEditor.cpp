// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraUIRendererEditorSettings.h"
#include "NiagaraUIRibbonRendererProperties.h"
#include "NiagaraUISpriteRendererProperties.h"
#include "NiagaraEditorModule.h"
#include "NiagaraEditorSettings.h"
#include "NiagaraSystem.h"
#include "SNiagaraUIPreviewTab.h"
#include "Editor.h"
#include "Framework/Docking/LayoutExtender.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/MultiBox/MultiBoxExtender.h"
#include "Materials/MaterialInterface.h"
#include "Modules/ModuleManager.h"
#include "Styling/AppStyle.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/SystemToolkitModes/NiagaraSystemToolkitModeBase.h"
#include "UMGStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "WorkflowOrientedApp/WorkflowTabFactory.h"

#define LOCTEXT_NAMESPACE "NiagaraUIRendererEditor"

namespace NiagaraUIRendererEditorPrivate
{
	static const FName UIPreviewTabId(TEXT("NiagaraSystemEditor_UIPreview"));

	class FUIPreviewTabFactory : public FWorkflowTabFactory
	{
	public:
		FUIPreviewTabFactory(TSharedPtr<FAssetEditorToolkit> InHostingApp, UNiagaraSystem& InSystem)
			: FWorkflowTabFactory(UIPreviewTabId, InHostingApp)
			, WeakSystem(&InSystem)
		{
			TabLabel = LOCTEXT("UIPreviewTabName", "UI Preview");
			TabIcon = FSlateIcon(FUMGStyle::GetStyleSetName(), "ClassIcon.Widget");
			ViewMenuDescription = LOCTEXT("UIPreviewTabMenuName", "UI Preview");
			ViewMenuTooltip = LOCTEXT("UIPreviewTabTooltip", "Plays the system in a UI widget, as the UMG designer does, so UI renderers can be previewed.");
		}

		virtual TSharedRef<SWidget> CreateTabBody(const FWorkflowTabSpawnInfo& Info) const override
		{
			UNiagaraSystem* System = WeakSystem.Get();
			if (System == nullptr)
			{
				return SNullWidget::NullWidget;
			}
			return SNew(SNiagaraUIPreviewTab, *System);
		}

	private:
		TWeakObjectPtr<UNiagaraSystem> WeakSystem;
	};

	static void GetExternalTabsForAsset(TSharedRef<FAssetEditorToolkit> HostToolkit, UObject& Asset, TArray<TSharedRef<FWorkflowTabFactory>>& OutTabFactories)
	{
		if (UNiagaraSystem* System = Cast<UNiagaraSystem>(&Asset))
		{
			OutTabFactories.Add(MakeShared<FUIPreviewTabFactory>(HostToolkit, *System));
		}
	}

	static void ExtendLayoutForAsset(TSharedRef<FLayoutExtender> LayoutExtender, UObject& Asset)
	{
		if (const UNiagaraSystem* System = Cast<UNiagaraSystem>(&Asset))
		{
			const ETabState::Type TabState = SNiagaraUIPreviewTab::HasUIRenderers(*System) ? ETabState::OpenedTab : ETabState::ClosedTab;
			LayoutExtender->ExtendLayout(FNiagaraSystemToolkitModeBase::BlueprintPreviewTabID, ELayoutExtensionPosition::After, FTabManager::FTab(UIPreviewTabId, TabState));
		}
	}

	static TSharedPtr<FTabManager> FindTabManager(TWeakObjectPtr<UNiagaraSystem> WeakSystem)
	{
		UNiagaraSystem* System = WeakSystem.Get();
		IAssetEditorInstance* Editor = System && GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->FindEditorForAsset(System, false) : nullptr;
		return Editor ? Editor->GetAssociatedTabManager() : nullptr;
	}

	static void ToggleUIPreviewTab(TWeakObjectPtr<UNiagaraSystem> WeakSystem)
	{
		const TSharedPtr<FTabManager> TabManager = FindTabManager(WeakSystem);
		if (!TabManager.IsValid())
		{
			return;
		}
		if (const TSharedPtr<SDockTab> ExistingTab = TabManager->FindExistingLiveTab(UIPreviewTabId))
		{
			ExistingTab->RequestCloseTab();
		}
		else
		{
			TabManager->TryInvokeTab(UIPreviewTabId);
		}
	}

	static bool IsUIPreviewTabOpen(TWeakObjectPtr<UNiagaraSystem> WeakSystem)
	{
		const TSharedPtr<FTabManager> TabManager = FindTabManager(WeakSystem);
		return TabManager.IsValid() && TabManager->FindExistingLiveTab(UIPreviewTabId).IsValid();
	}

	static void AddUIPreviewButton(FToolBarBuilder& ToolbarBuilder, TWeakObjectPtr<UNiagaraSystem> WeakSystem)
	{
		ToolbarBuilder.AddToolBarButton(
			FUIAction(FExecuteAction::CreateStatic(&ToggleUIPreviewTab, WeakSystem), FCanExecuteAction(), FIsActionChecked::CreateStatic(&IsUIPreviewTabOpen, WeakSystem)),
			NAME_None,
			LOCTEXT("UIPreviewLabel", "UI Preview"),
			LOCTEXT("UIPreviewButtonTooltip", "Toggles the UI Preview tab, which plays the system in a UI widget so UI renderers can be previewed."),
			FSlateIcon(FUMGStyle::GetStyleSetName(), "ClassIcon.Widget"),
			EUserInterfaceActionType::ToggleButton);
	}

	// Saved editor layouts predate the tab, so the toolbar is where most users will find it, next to BP Preview.
	static TSharedRef<FExtender> ExtendSystemToolbar(const TSharedRef<FUICommandList> CommandList, const TArray<UObject*> EditingObjects)
	{
		TSharedRef<FExtender> Extender = MakeShared<FExtender>();
		UNiagaraSystem* System = EditingObjects.Num() == 1 ? Cast<UNiagaraSystem>(EditingObjects[0]) : nullptr;
		if (System)
		{
			Extender->AddToolBarExtension("BlueprintPreview", EExtensionHook::After, CommandList, FToolBarExtensionDelegate::CreateStatic(&AddUIPreviewButton, TWeakObjectPtr<UNiagaraSystem>(System)));
		}
		return Extender;
	}
}

class FNiagaraUIRendererEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		FNiagaraEditorModule& NiagaraEditor = FModuleManager::LoadModuleChecked<FNiagaraEditorModule>("NiagaraEditor");

		NiagaraEditor.RegisterRendererCreationInfo(FNiagaraRendererCreationInfo(
			UNiagaraUISpriteRendererProperties::StaticClass()->GetDisplayNameText(),
			FText::FromString(UNiagaraUISpriteRendererProperties::StaticClass()->GetDescription()),
			UNiagaraUISpriteRendererProperties::StaticClass()->GetClassPathName(),
			FNiagaraRendererCreationInfo::FRendererFactory::CreateLambda([](UObject* OuterEmitter)
			{
				UNiagaraUISpriteRendererProperties* NewRenderer = NewObject<UNiagaraUISpriteRendererProperties>(OuterEmitter, NAME_None, RF_Transactional);
				const UNiagaraUIRendererEditorSettings* Settings = GetDefault<UNiagaraUIRendererEditorSettings>();
				NewRenderer->Material = Cast<UMaterialInterface>(Settings->DefaultSpriteRendererMaterial.TryLoad());
				return NewRenderer;
			})));

		NiagaraEditor.RegisterRendererCreationInfo(FNiagaraRendererCreationInfo(
			UNiagaraUIRibbonRendererProperties::StaticClass()->GetDisplayNameText(),
			FText::FromString(UNiagaraUIRibbonRendererProperties::StaticClass()->GetDescription()),
			UNiagaraUIRibbonRendererProperties::StaticClass()->GetClassPathName(),
			FNiagaraRendererCreationInfo::FRendererFactory::CreateLambda([](UObject* OuterEmitter)
			{
				UNiagaraUIRibbonRendererProperties* NewRenderer = NewObject<UNiagaraUIRibbonRendererProperties>(OuterEmitter, NAME_None, RF_Transactional);
				const UNiagaraUIRendererEditorSettings* Settings = GetDefault<UNiagaraUIRendererEditorSettings>();
				NewRenderer->Material = Cast<UMaterialInterface>(Settings->DefaultRibbonRendererMaterial.TryLoad());
				return NewRenderer;
			})));

		UNiagaraEditorSettings* NiagaraEditorSettings = GetMutableDefault<UNiagaraEditorSettings>();
		ExternalTabsHandle = NiagaraEditorSettings->OnGetExternalTabsForAsset().AddStatic(&NiagaraUIRendererEditorPrivate::GetExternalTabsForAsset);
		ExternalLayoutHandle = NiagaraEditorSettings->OnExternalExtendLayoutForAsset().AddStatic(&NiagaraUIRendererEditorPrivate::ExtendLayoutForAsset);

		FAssetEditorExtender ToolbarExtender = FAssetEditorExtender::CreateStatic(&NiagaraUIRendererEditorPrivate::ExtendSystemToolbar);
		ToolbarExtenderHandle = ToolbarExtender.GetHandle();
		NiagaraEditor.GetToolBarExtensibilityManager()->GetExtenderDelegates().Add(MoveTemp(ToolbarExtender));
	}

	virtual void ShutdownModule() override
	{
		if (FNiagaraEditorModule* NiagaraEditor = FModuleManager::GetModulePtr<FNiagaraEditorModule>("NiagaraEditor"))
		{
			NiagaraEditor->GetToolBarExtensibilityManager()->GetExtenderDelegates().RemoveAll([this](const FAssetEditorExtender& Delegate) { return Delegate.GetHandle() == ToolbarExtenderHandle; });
		}
		if (UObjectInitialized())
		{
			UNiagaraEditorSettings* NiagaraEditorSettings = GetMutableDefault<UNiagaraEditorSettings>();
			NiagaraEditorSettings->OnGetExternalTabsForAsset().Remove(ExternalTabsHandle);
			NiagaraEditorSettings->OnExternalExtendLayoutForAsset().Remove(ExternalLayoutHandle);
		}
	}

private:
	FDelegateHandle ExternalTabsHandle;
	FDelegateHandle ExternalLayoutHandle;
	FDelegateHandle ToolbarExtenderHandle;
};

IMPLEMENT_MODULE(FNiagaraUIRendererEditorModule, NiagaraUIRendererEditor)

#undef LOCTEXT_NAMESPACE
