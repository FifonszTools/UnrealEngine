// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseProjectPaths.h"

#include "Containers/UnrealString.h"
#include "Interfaces/IPluginManager.h"
#include "ISolarisEditorModule.h"
#include "Misc/Paths.h"
#include "Types/VerseCodeModelPath.h"
#include "ULangUEUtils.h"
#include "VerseCodeModelDebuggerLog.h"

namespace VerseCodeModelDebugger
{

/**
 * Finds the root Verse path a content directory is mounted at, or empty when nothing claims it.
 *
 * Keyed on the plugin's own content dir rather than on CanContainVerse: that flag only says a plugin
 * is allowed to host Verse, and every engine Verse plugin sets it while declaring no VersePath at all.
 * An empty VersePath means the folder is not mounted into the Verse path space, which is the same test
 * FPluginManager itself applies.
 */
static UE::Core::FVersePath FindRootVersePathForContentDir(const FString& InContentDir)
{
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContentOrVerse())
	{
		if (Plugin->GetVersePath().IsEmpty())
		{
			continue;
		}

		if (FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(Plugin->GetContentDir()), InContentDir))
		{
			return MakeVersePath(Plugin->GetVersePath());
		}
	}

	return {};
}

TArray<UE::Core::FVersePath> GetProjectRootVersePaths()
{
	TArray<UE::Core::FVersePath> RootVersePaths;

	// The Verse project's content dirs, not every Verse-capable plugin's: this is the set scoped to
	// the project the editor currently has open.
	for (const uLang::CUTF8String& ContentDirUtf8 : ISolarisEditorModule::Get().GetProjectContentDirs())
	{
		// SolarisEditor reports these relative to the engine binaries dir.
		const FString ContentDir =
			FPaths::ConvertRelativePathToFull(FULangConversionUtils::ULangStrToFString(ContentDirUtf8));

		const UE::Core::FVersePath RootVersePath = FindRootVersePathForContentDir(ContentDir);
		if (!RootVersePath.IsValid())
		{
			UE_LOGF(LogVerseCodeModelDebugger, Warning,
				"No plugin declares a VersePath for content dir '%ls'; its classes cannot be scoped.",
				*ContentDir);
			continue;
		}

		RootVersePaths.Add(RootVersePath);
	}

	return RootVersePaths;
}

} // namespace VerseCodeModelDebugger
