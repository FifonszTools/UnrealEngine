// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseCodeModelDebugger.h"

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Delegates/IDelegateInstance.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/Docking/TabManager.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Modules/ModuleInterface.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "SolarisEditorStyle.h"
#include "Textures/SlateIcon.h"
#include "ToolMenu.h"
#include "ToolMenuSection.h"
#include "ToolMenus.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "Widgets/Docking/SDockTab.h"

DEFINE_LOG_CATEGORY(LogVerseCodeModelDebugger);

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

namespace VerseCodeModelDebugger
{
	static const FName TabName("VerseCodeModelDebugger");

	/**
	 * Name UToolMenus derives for the "Verse" submenu SolarisEditor adds to the level editor menu bar.
	 * That submenu is built by a delegate rather than registered, so it can only be reached by this
	 * derived name - see UToolMenus::GenerateSubMenu.
	 */
	static const FName VerseMenuName("LevelEditor.MainMenu.Verse");

	/** Section of the Verse submenu that SolarisEditor fills with Verse Explorer and friends. */
	static const FName VerseMenuToolsSection("Tools");
}

class FVerseCodeModelDebuggerModule : public IVerseCodeModelDebuggerModule
{
public:
	virtual void RegisterDetailsPanelCustomization(
		FName TypeVersePath,
		FOnGetVerseDetailsCustomization Factory,
		const FVerseDetailsPanelCustomizationOptions& InOptions) override
	{
		if (TypeVersePath.IsNone() || !Factory.IsBound())
		{
			UE_LOGF(LogVerseCodeModelDebugger, Warning,
				"Ignoring a details panel customization registered with %ls.",
				TypeVersePath.IsNone() ? TEXT("no type Verse path") : TEXT("an unbound factory"));
			return;
		}

		Customizations.Add(TypeVersePath, FRegisteredCustomization{ MoveTemp(Factory), InOptions });
	}

	virtual void UnregisterDetailsPanelCustomization(FName TypeVersePath) override
	{
		Customizations.Remove(TypeVersePath);
	}

	virtual TSharedPtr<IVerseDetailsCustomization> MakeDetailsPanelCustomization(FName TypeVersePath) const override
	{
		const FRegisteredCustomization* Registered = Customizations.Find(TypeVersePath);
		if (Registered == nullptr)
		{
			return nullptr;
		}

		return Registered->Factory.Execute();
	}

	virtual TOptional<FVerseDetailsPanelCustomizationOptions> FindDetailsPanelCustomizationOptions(
		FName TypeVersePath) const override
	{
		const FRegisteredCustomization* Registered = Customizations.Find(TypeVersePath);
		if (Registered == nullptr)
		{
			return TOptional<FVerseDetailsPanelCustomizationOptions>();
		}

		return Registered->Options;
	}

	virtual void RegisterClassViewExtension(FVerseClassViewExtension Extension) override
	{
		if (Extension.Name.IsNone() || !Extension.Matches.IsBound() || !Extension.MakeWidget.IsBound())
		{
			UE_LOGF(LogVerseCodeModelDebugger, Warning,
				"Ignoring class view extension '%ls': it needs a name, a match and a widget factory.",
				*Extension.Name.ToString());
			return;
		}

		UnregisterClassViewExtension(Extension.Name);
		ClassViewExtensions.Emplace(MoveTemp(Extension));
	}

	virtual void UnregisterClassViewExtension(FName Name) override
	{
		ClassViewExtensions.RemoveAll([Name](const FVerseClassViewExtension& Extension)
			{
				return Extension.Name == Name;
			});
	}

	virtual TArray<FVerseClassViewExtension> FindClassViewExtensions(
		const FVerseCodeModel& CodeModel,
		const UE::Core::FVersePath& VersePath) const override
	{
		TArray<FVerseClassViewExtension> Matched;
		for (const FVerseClassViewExtension& Extension : ClassViewExtensions)
		{
			if (Extension.Matches.Execute(CodeModel, VersePath))
			{
				Matched.Add(Extension);
			}
		}

		return Matched;
	}

	virtual FOnVerseSourceFileWritten& OnVerseSourceFileWritten() override
	{
		return VerseSourceFileWritten;
	}

	virtual void NoteSourceFileWrittenAsText(const FString& FilePath) override
	{
		FilesWrittenAsTextSinceBuild.Add(FPaths::ConvertRelativePathToFull(FilePath));
		EnsureBuildTracking();
	}

	virtual void NoteSourceFileWrittenFromModel(const FString& FilePath) override
	{
		FilesWrittenFromModelSinceEdit.Add(FPaths::ConvertRelativePathToFull(FilePath));
		EnsureBuildTracking();
	}

	virtual void NoteSourceFileEditedInModel(const FString& FilePath) override
	{
		FilesWrittenFromModelSinceEdit.Remove(FPaths::ConvertRelativePathToFull(FilePath));
	}

	virtual bool IsSourceFileWrittenFromModelSinceEdit(const FString& FilePath) const override
	{
		return FilesWrittenFromModelSinceEdit.Contains(FPaths::ConvertRelativePathToFull(FilePath));
	}

	/** Subscribed on first use: the code model subsystem is not there yet when the module starts. */
	void EnsureBuildTracking()
	{
		if (ModelChangedHandle.IsValid())
		{
			return;
		}

		if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
		{
			FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

			ModelChangedHandle = CodeModel.Event().OnModelChanged().AddRaw(this, &FVerseCodeModelDebuggerModule::OnCodeModelChanged);
		}
	}

	virtual bool IsSourceFileWrittenAsTextSinceBuild(const FString& FilePath) const override
	{
		return FilesWrittenAsTextSinceBuild.Contains(FPaths::ConvertRelativePathToFull(FilePath));
	}

	/** A build read every file: none is ahead of the program, and the model's edits are no longer edits. */
	void OnCodeModelChanged()
	{
		FilesWrittenAsTextSinceBuild.Reset();
		FilesWrittenFromModelSinceEdit.Reset();
	}

	virtual void StartupModule() override
	{
		FGlobalTabmanager::Get()
			->RegisterNomadTabSpawner(VerseCodeModelDebugger::TabName, FOnSpawnTab::CreateRaw(this, &FVerseCodeModelDebuggerModule::SpawnTab))
			.SetDisplayName(LOCTEXT("TabTitle", "Verse Code Model Debugger"))
			.SetTooltipText(LOCTEXT("TabToolTip", "Inspect and edit Verse classes through the Verse Code Model"))
			.SetMenuType(ETabSpawnerMenuType::Hidden);

		UToolMenus::RegisterStartupCallback(
			FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FVerseCodeModelDebuggerModule::RegisterMenus));
	}

	virtual void ShutdownModule() override
	{
		// Registrations outlive their registrant otherwise: a factory delegate can hold a raw pointer into a
		// module that is unloading, and the panel would call it on the next refresh.
		Customizations.Reset();
		ClassViewExtensions.Reset();

		if (UVerseCodeModelSubsystem* CodeModelSubsystem = ModelChangedHandle.IsValid() ? UVerseCodeModelSubsystem::Get() : nullptr)
		{
			CodeModelSubsystem->GetMutableCodeModel().Event().OnModelChanged().Remove(ModelChangedHandle);
		}

		UToolMenus::UnRegisterStartupCallback(this);
		UToolMenus::UnregisterOwner(this);

		FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(VerseCodeModelDebugger::TabName);
	}

private:
	void RegisterMenus()
	{
		FToolMenuOwnerScoped OwnerScoped(this);

		UToolMenu* VerseMenu = UToolMenus::Get()->ExtendMenu(VerseCodeModelDebugger::VerseMenuName);
		if (VerseMenu == nullptr)
		{
			return;
		}

		FToolMenuSection& ToolsSection =
			VerseMenu->FindOrAddSection(VerseCodeModelDebugger::VerseMenuToolsSection, LOCTEXT("ToolsSectionText", "Tools"));

		ToolsSection.AddMenuEntry(
			VerseCodeModelDebugger::TabName,
			LOCTEXT("VerseCodeModelDebuggerMenuEntry", "Verse Code Model Debugger"),
			LOCTEXT("VerseCodeModelDebuggerMenuEntryToolTip", "Inspect a Verse class as source text, AST, VST and code model, and edit it through the code model"),
			FSlateIcon(FSolarisEditorStyle::Get().GetStyleSetName(), FSolarisEditorStyle::VerseIcon),
			FUIAction(FExecuteAction::CreateLambda([]()
				{
					FGlobalTabmanager::Get()->TryInvokeTab(FTabId(VerseCodeModelDebugger::TabName));
				})));
	}

	TSharedRef<SDockTab> SpawnTab(const FSpawnTabArgs& SpawnTabArgs)
	{
		return SNew(SDockTab)
			.TabRole(ETabRole::NomadTab)
			[
				SNew(SVerseCodeModelDebugger)
			];
	}

	struct FRegisteredCustomization
	{
		FOnGetVerseDetailsCustomization Factory;

		FVerseDetailsPanelCustomizationOptions Options;
	};

	TMap<FName, FRegisteredCustomization> Customizations;

	/** In registration order, which is the order their widgets are laid out in. */
	TArray<FVerseClassViewExtension> ClassViewExtensions;

	FOnVerseSourceFileWritten VerseSourceFileWritten;

	/** Full paths, cleared by every build. */
	TSet<FString> FilesWrittenAsTextSinceBuild;

	/** Full paths, cleared by every build and by an edit of a class of the file. */
	TSet<FString> FilesWrittenFromModelSinceEdit;

	FDelegateHandle ModelChangedHandle;
};

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FVerseCodeModelDebuggerModule, VerseCodeModelDebugger)
