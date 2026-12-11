// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Insights/Common/SourceFileOpenHelper.h"

#include "Features/IModularFeatures.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/Commands/UICommandInfo.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "ISourceCodeAccessModule.h"
#include "ISourceCodeAccessor.h"
#include "Internationalization/Text.h"
#include "Misc/PathViews.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Textures/SlateIcon.h"

// TraceInsightsCore
#include "InsightsCore/Common/Log.h"

// TraceInsights
#include "Insights/Common/SourceFilePathHelper.h"
#include "Insights/ISourceFileOpener.h"
#include "Insights/InsightsManager.h"
#include "Insights/InsightsStyle.h"

#define LOCTEXT_NAMESPACE "UE::Insights::SourceFileOpenHelper"

namespace UE::Insights
{

const FName SourceFileOpenerFeatureName(TEXT("InsightsSourceFileOpener"));

////////////////////////////////////////////////////////////////////////////////////////////////////

TArray<FString> FindRelativeSourceFiles(FStringView RelativeFile, TConstArrayView<FString> RootDirs)
{
	TArray<FString> Files;
	if (RelativeFile.IsEmpty())
	{
		return Files;
	}

	if (!FPathViews::IsRelativePath(RelativeFile))
	{
		FString File(RelativeFile);
		FPaths::NormalizeFilename(File);
		if (FPaths::FileExists(File))
		{
			Files.Add(MoveTemp(File));
		}
		return Files;
	}

	for (const FString& RootDir : RootDirs)
	{
		if (RootDir.IsEmpty())
		{
			continue;
		}
		FString Root = RootDir;
		FPaths::NormalizeDirectoryName(Root);
		FString File = FPaths::Combine(Root, FString(RelativeFile));
		FPaths::NormalizeFilename(File);
		if (!FPaths::CollapseRelativeDirectories(File) || !FPaths::IsUnderDirectory(File, Root))
		{
			continue;
		}
		if (FPaths::FileExists(File))
		{
			Files.AddUnique(MoveTemp(File));
		}
	}
	return Files;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

ISourceFileOpener* FindSourceFileOpener(TConstArrayView<ISourceFileOpener*> Openers, FStringView TracedFile)
{
	for (ISourceFileOpener* Opener : Openers)
	{
		if (Opener && Opener->CanOpen(TracedFile))
		{
			return Opener;
		}
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

ISourceFileOpener* FindSourceFileOpener(FStringView TracedFile)
{
	return FindSourceFileOpener(IModularFeatures::Get().GetModularFeatureImplementations<ISourceFileOpener>(SourceFileOpenerFeatureName), TracedFile);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

ESourceFileOpenResult OpenWithSourceFileOpener(const ISourceFileOpener& Opener, FStringView TracedFile, uint32 Line)
{
	const TArray<FString> LocalFiles = Opener.FindLocalFiles(TracedFile);
	if (LocalFiles.IsEmpty())
	{
		return ESourceFileOpenResult::NoLocalFile;
	}
	if (LocalFiles.Num() > 1)
	{
		return ESourceFileOpenResult::Ambiguous;
	}
	return Opener.OpenFileAtLine(LocalFiles[0], Line) ? ESourceFileOpenResult::Opened : ESourceFileOpenResult::OpenFailed;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

// The local file the source files search path gives a traced path. A relative path, such as a Verse file's, is also
// looked for under the search path.
static bool GetUsableSourceFilePath(const FString& TracedFile, FString& OutPath)
{
	FSourceFilePathHelper& SourceFilePathHelper = FInsightsManager::Get()->GetSourceFilePathHelper();
	if (SourceFilePathHelper.GetUsableFilePath(TracedFile, OutPath))
	{
		return true;
	}
	if (FPathViews::IsRelativePath(TracedFile))
	{
		const FString SearchPath = SourceFilePathHelper.GetLocalRootDirectoryPath();
		TArray<FString> Files = FindRelativeSourceFiles(TracedFile, MakeArrayView(&SearchPath, 1));
		if (!Files.IsEmpty())
		{
			OutPath = MoveTemp(Files[0]);
			return true;
		}
	}
	return false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static TArray<FString> FindOpenerLocalFiles(const ISourceFileOpener& Opener, const FString& TracedFile)
{
	TArray<FString> LocalFiles = Opener.FindLocalFiles(TracedFile);
	FString SearchPathFile;
	if (LocalFiles.IsEmpty() && GetUsableSourceFilePath(TracedFile, SearchPathFile))
	{
		LocalFiles.Add(MoveTemp(SearchPathFile));
	}
	return LocalFiles;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool CanOpenSourceFile(const FString& TracedFile)
{
	return GetSourceFileMenuInfo(TracedFile).CanOpen();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void OpenSourceFile(const FString& TracedFile, uint32 Line)
{
	ISourceCodeAccessModule& SourceCodeAccessModule = FModuleManager::LoadModuleChecked<ISourceCodeAccessModule>("SourceCodeAccess");

	if (const ISourceFileOpener* Opener = FindSourceFileOpener(TracedFile))
	{
		ESourceFileOpenResult Result = OpenWithSourceFileOpener(*Opener, TracedFile, Line);
		FString SearchPathFile;
		if (Result == ESourceFileOpenResult::NoLocalFile && GetUsableSourceFilePath(TracedFile, SearchPathFile))
		{
			Result = Opener->OpenFileAtLine(SearchPathFile, Line) ? ESourceFileOpenResult::Opened : ESourceFileOpenResult::OpenFailed;
		}

		switch (Result)
		{
		case ESourceFileOpenResult::Opened:
			break;
		case ESourceFileOpenResult::Ambiguous:
			UE_LOGF(LogInsights, Warning, "\"%ls\" matches several local files; pick one from the Open Source submenu.", *TracedFile);
			break;
		case ESourceFileOpenResult::NoLocalFile:
		case ESourceFileOpenResult::OpenFailed:
			SourceCodeAccessModule.OnOpenFileFailed().Broadcast(TracedFile);
			break;
		}
		return;
	}

	FString UsablePath;
	if (GetUsableSourceFilePath(TracedFile, UsablePath))
	{
		ISourceCodeAccessor& SourceCodeAccessor = SourceCodeAccessModule.GetAccessor();
		SourceCodeAccessor.OpenFileAtLine(UsablePath, Line);
	}
	else
	{
		SourceCodeAccessModule.OnOpenFileFailed().Broadcast(TracedFile);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

// The opener is looked up again: the menu can outlive it.
static void OpenLocalSourceFile(FString TracedFile, FString LocalFile, uint32 Line)
{
	const ISourceFileOpener* Opener = FindSourceFileOpener(TracedFile);
	if (!Opener || !Opener->OpenFileAtLine(LocalFile, Line))
	{
		ISourceCodeAccessModule& SourceCodeAccessModule = FModuleManager::LoadModuleChecked<ISourceCodeAccessModule>("SourceCodeAccess");
		SourceCodeAccessModule.OnOpenFileFailed().Broadcast(LocalFile);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static void AddLocalSourceFilesSubMenu(FMenuBuilder& MenuBuilder, const FText& Label, const FText& ToolTip, const FSlateIcon& Icon, const FString& TracedFile, TArray<FString> LocalFiles, uint32 Line)
{
	MenuBuilder.AddSubMenu(
		Label,
		ToolTip,
		FNewMenuDelegate::CreateLambda([TracedFile, LocalFiles = MoveTemp(LocalFiles), Line](FMenuBuilder& SubMenuBuilder)
		{
			for (const FString& LocalFile : LocalFiles)
			{
				SubMenuBuilder.AddMenuEntry(
					FText::FromString(LocalFile),
					FText::GetEmpty(),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateStatic(&OpenLocalSourceFile, TracedFile, LocalFile, Line)));
			}
		}),
		false,
		Icon);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static void AddSourceFileOpenerMenuEntry(FMenuBuilder& MenuBuilder, const ISourceFileOpener& Opener, const FString& TracedFile, uint32 Line)
{
	const FText EditorName = Opener.GetEditorName();
	const FText ItemLabel = FText::Format(LOCTEXT("ContextMenu_OpenSource", "Open Source in {0}"), EditorName);
	const FText LineText = FText::AsNumber(Line, &FNumberFormattingOptions::DefaultNoGrouping());
	const FSlateIcon ItemIcon(FInsightsStyle::GetStyleSetName(), "MainFrame.OpenSourceCodeEditor");

	TArray<FString> LocalFiles = FindOpenerLocalFiles(Opener, TracedFile);
	if (LocalFiles.IsEmpty())
	{
		MenuBuilder.AddMenuEntry(
			ItemLabel,
			FText::Format(LOCTEXT("ContextMenu_OpenSource_NoLocalFile", "{0} ({1})\nNo local file matches this path."),
				FText::FromString(TracedFile),
				LineText),
			ItemIcon,
			FUIAction(FExecuteAction(), FCanExecuteAction::CreateLambda([]() { return false; })));
	}
	else if (LocalFiles.Num() == 1)
	{
		MenuBuilder.AddMenuEntry(
			ItemLabel,
			FText::Format(LOCTEXT("ContextMenu_OpenSource_Desc1", "Opens the source file of the selected timer in {0}.\n{1} ({2})"),
				EditorName,
				FText::FromString(LocalFiles[0]),
				LineText),
			ItemIcon,
			FUIAction(FExecuteAction::CreateLambda([TracedFile, Line]() { OpenSourceFile(TracedFile, Line); })));
	}
	else
	{
		const FText ItemToolTip = FText::Format(LOCTEXT("ContextMenu_OpenSource_Ambiguous", "{0} ({1}) matches {2} local files. Pick the one to open in {3}."),
			FText::FromString(TracedFile),
			LineText,
			FText::AsNumber(LocalFiles.Num()),
			EditorName);
		AddLocalSourceFilesSubMenu(MenuBuilder, ItemLabel, ItemToolTip, ItemIcon, TracedFile, MoveTemp(LocalFiles), Line);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void AddOpenSourceMenuEntry(FMenuBuilder& MenuBuilder, TSharedPtr<const FUICommandInfo> OpenSourceCommand, bool bHasSourceLocation, const FString& TracedFile, uint32 Line)
{
	if (bHasSourceLocation)
	{
		if (const ISourceFileOpener* Opener = FindSourceFileOpener(TracedFile))
		{
			AddSourceFileOpenerMenuEntry(MenuBuilder, *Opener, TracedFile, Line);
			return;
		}
	}

	ISourceCodeAccessModule& SourceCodeAccessModule = FModuleManager::LoadModuleChecked<ISourceCodeAccessModule>("SourceCodeAccess");
	ISourceCodeAccessor& SourceCodeAccessor = SourceCodeAccessModule.GetAccessor();

	FString UsablePath;
	GetUsableSourceFilePath(TracedFile, UsablePath);

	FText ItemLabel;
	FText ItemToolTip;

	if (SourceCodeAccessor.CanAccessSourceCode())
	{
		ItemLabel = FText::Format(LOCTEXT("ContextMenu_OpenSource", "Open Source in {0}"), SourceCodeAccessor.GetNameText());
		if (bHasSourceLocation)
		{
			ItemToolTip = FText::Format(LOCTEXT("ContextMenu_OpenSource_Desc1", "Opens the source file of the selected timer in {0}.\n{1} ({2})"),
				SourceCodeAccessor.GetNameText(),
				FText::FromString(UsablePath),
				FText::AsNumber(Line, &FNumberFormattingOptions::DefaultNoGrouping()));
		}
		else
		{
			ItemToolTip = FText::Format(LOCTEXT("ContextMenu_OpenSource_Desc2", "Opens the source file of the selected timer in {0}."),
				SourceCodeAccessor.GetNameText());
		}
	}
	else
	{
		ItemLabel = LOCTEXT("ContextMenu_OpenSourceNA", "Open Source");
		if (bHasSourceLocation)
		{
			ItemToolTip = FText::Format(LOCTEXT("ContextMenu_OpenSourceNA_Desc1", "{0} ({1})\nSource Code Accessor is not available."),
				FText::FromString(UsablePath),
				FText::AsNumber(Line, &FNumberFormattingOptions::DefaultNoGrouping()));
		}
		else
		{
			ItemToolTip = LOCTEXT("ContextMenu_OpenSourceNA_Desc2", "Source Code Accessor is not available.");
		}
	}

	MenuBuilder.AddMenuEntry(
		OpenSourceCommand,
		NAME_None,
		ItemLabel,
		ItemToolTip,
		FSlateIcon(SourceCodeAccessor.GetStyleSet(), SourceCodeAccessor.GetOpenIconName()));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FSourceFileMenuInfo GetSourceFileMenuInfo(const FString& TracedFile)
{
	FSourceFileMenuInfo Info;
	if (const ISourceFileOpener* Opener = FindSourceFileOpener(TracedFile))
	{
		Info.Icon = FSlateIcon(FInsightsStyle::GetStyleSetName(), "MainFrame.OpenSourceCodeEditor");
		Info.LocalFiles = FindOpenerLocalFiles(*Opener, TracedFile);
		if (!Info.LocalFiles.IsEmpty())
		{
			Info.EditorName = Opener->GetEditorName();
		}
		else
		{
			Info.CannotOpenReason = LOCTEXT("SourceFileMenu_NoLocalFile", "No local file matches this path.");
		}
		return Info;
	}

	ISourceCodeAccessModule& SourceCodeAccessModule = FModuleManager::LoadModuleChecked<ISourceCodeAccessModule>("SourceCodeAccess");
	ISourceCodeAccessor& SourceCodeAccessor = SourceCodeAccessModule.GetAccessor();
	Info.Icon = FSlateIcon(SourceCodeAccessor.GetStyleSet(), SourceCodeAccessor.GetOpenIconName());
	if (SourceCodeAccessor.CanAccessSourceCode())
	{
		Info.EditorName = SourceCodeAccessor.GetNameText();
	}
	else
	{
		Info.CannotOpenReason = LOCTEXT("SourceFileMenu_NoAccessor", "Source Code Accessor is not available.");
	}
	return Info;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void AddOpenSourceFileMenuEntry(FMenuBuilder& MenuBuilder, const FText& Label, const FText& ToolTip, const FString& TracedFile, uint32 Line, const FSourceFileMenuInfo& Info)
{
	if (Info.LocalFiles.Num() > 1)
	{
		AddLocalSourceFilesSubMenu(MenuBuilder, Label, ToolTip, Info.Icon, TracedFile, Info.LocalFiles, Line);
		return;
	}

	MenuBuilder.AddMenuEntry(
		Label,
		ToolTip,
		Info.Icon,
		FUIAction(FExecuteAction::CreateLambda([TracedFile, Line]() { OpenSourceFile(TracedFile, Line); })));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights

#undef LOCTEXT_NAMESPACE
