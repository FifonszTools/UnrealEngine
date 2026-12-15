// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ToolsetRegistryEditor/MarkdownSkillWriter.h"

#include "CapabilityMarkdownParser.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/Char.h"
#include "Misc/FileHelper.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "SourceControlHelpers.h"
#include "Templates/SharedPointer.h"
#include "ToolsetRegistry/AgentSkill.h"
#include "ToolsetRegistryEditor/Module.h"

namespace UE::ToolsetRegistry::Private::MarkdownSkillWriter
{
	constexpr TCHAR SkillIdScheme[] = TEXT("skill://");
	constexpr TCHAR SkillFileName[] = TEXT("SKILL.md");
	constexpr TCHAR FrontMatterDelimiter[] = TEXT("---");
	constexpr TCHAR DisabledError[] = TEXT("Markdown skills are not being published here (AgentMarkdownSkills.Enabled is off), so they cannot be written.");

	/** The name becomes a directory and an ID segment, so only what the skill scan publishes is accepted, which excludes path separators. */
	static bool IsValidSkillName(const FString& Name)
	{
		for (const TCHAR Character : Name)
		{
			if (!((Character >= 'A' && Character <= 'Z') || (Character >= 'a' && Character <= 'z') || (Character >= '0' && Character <= '9') || Character == '-' || Character == '_'))
			{
				return false;
			}
		}

		return !Name.IsEmpty();
	}

	/** The rescan command exists only while the Markdown skill provider is publishing. */
	static IConsoleCommand* FindRescanCommand()
	{
		IConsoleObject* Object = IConsoleManager::Get().FindConsoleObject(TEXT("AgentMarkdownSkills.Refresh"), /*bTrackFrequentCalls*/ false);
		return Object ? Object->AsCommand() : nullptr;
	}

	/** Brings the published set up to date with the files on disk before returning. */
	static void RescanAndPublish()
	{
		if (IConsoleCommand* Command = FindRescanCommand())
		{
			Command->Execute(TArray<FString>(), nullptr, *GLog);
			PublishAgentSkillSnapshotNow();
		}
	}

	/** Reads through the tool, so the answer honors the same permissions and name filters as a caller's read. */
	static bool IsReadable(const FString& Id)
	{
		return UAgentSkillToolset::GetSkills({ Id }).Contains(Id);
	}

	/** Returns the listed Markdown skill whose ID differs from Id only in case, or an empty string. A listed ID is one the caller may read. */
	static FString FindListedIdIgnoringCase(const FString& Id)
	{
		for (const TPair<FString, FString>& Listed : UAgentSkillToolset::ListSkills())
		{
			if (Listed.Key.StartsWith(SkillIdScheme, ESearchCase::CaseSensitive) && Listed.Key.Equals(Id, ESearchCase::IgnoreCase) && !Listed.Key.Equals(Id, ESearchCase::CaseSensitive))
			{
				return Listed.Key;
			}
		}

		return FString();
	}

	// The name the skill scan publishes the project's own Skills directory under. A different name here writes nothing lasting: CreateSkill removes what the scan does not publish.
	constexpr TCHAR ProjectSourceName[] = TEXT("Game");

	/** Where the skills of one ID source segment live on disk. */
	struct FSkillSource
	{
		FString Name;
		FString Directory;
		bool bProject = false;
	};

	/** Resolves a source name as the skill scan does: an enabled, mounted plugin first, then the project under its fixed name. */
	static TOptional<FSkillSource> FindSkillSource(const FString& Name)
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(Name);
		if (Plugin && Plugin->IsEnabled() && Plugin->IsMounted())
		{
			return FSkillSource{ Plugin->GetName(), FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir()) };
		}

		if (Name.Equals(ProjectSourceName, ESearchCase::IgnoreCase) && FApp::HasProjectName() && FPaths::IsProjectFilePathSet())
		{
			return FSkillSource{ ProjectSourceName, FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()), /*bProject*/ true };
		}

		return {};
	}

	/**
	 * Returns the directory the skill scan reads for a plugin or the project, under its on-disk spelling; one with none gets Skills/.
	 * DirectoryExists can't pick the spelling: the Unix platform file matches it case-insensitively, but writes use the literal path.
	 */
	static FString FindSkillsDirectory(const FString& SourceDirectory)
	{
		FString SkillsDirectory;
		IFileManager::Get().IterateDirectory(*SourceDirectory, [&SkillsDirectory](const TCHAR* Path, bool bDirectory)
		{
			const FString Name = FPaths::GetCleanFilename(Path);
			if (!bDirectory || !Name.Equals(TEXT("skills"), ESearchCase::IgnoreCase))
			{
				return true;
			}

			// Where a case-sensitive file system holds several spellings, the scan reads only the lowercase one.
			const bool bLowercase = Name.Equals(TEXT("skills"), ESearchCase::CaseSensitive);
			if (bLowercase || SkillsDirectory.IsEmpty())
			{
				SkillsDirectory = Path;
			}

			return !bLowercase;
		});

		if (SkillsDirectory.IsEmpty())
		{
			SkillsDirectory = FPaths::Combine(SourceDirectory, TEXT("Skills"));
		}

		return SkillsDirectory;
	}

	static FString NormalizeDescription(const FString& Description)
	{
		return Description.TrimStartAndEnd().Replace(TEXT("\r\n"), TEXT("\n")).Replace(TEXT("\r"), TEXT("\n"));
	}

	/** A double-quoted scalar on one line holds any description, including ':' and '#', without YAML reading it as structure. */
	static FString MakeDescriptionLine(const FString& Description)
	{
		const FString Escaped = Description.Replace(TEXT("\\"), TEXT("\\\\")).Replace(TEXT("\""), TEXT("\\\"")).Replace(TEXT("\n"), TEXT("\\n")).Replace(TEXT("\t"), TEXT("\\t"));
		return FString::Printf(TEXT("description: \"%s\""), *Escaped);
	}

	static bool IsBlank(const FString& Line)
	{
		return Line.TrimStartAndEnd().IsEmpty();
	}

	static void TrimBlankLines(TArray<FString>& Lines)
	{
		while (!Lines.IsEmpty() && IsBlank(Lines[0]))
		{
			Lines.RemoveAt(0);
		}

		while (!Lines.IsEmpty() && IsBlank(Lines.Last()))
		{
			Lines.Pop();
		}
	}

	static TArray<FString> MakeBodyLines(const FString& Instructions)
	{
		TArray<FString> Lines;
		Instructions.ParseIntoArrayLines(Lines, /*bCullEmpty*/ false);
		// A read leads the instructions with the skill's file path and a note on its links, which a caller editing what it read sends back.
		if (Lines.Num() >= 2 && Lines[0].StartsWith(TEXT("Source file: "), ESearchCase::CaseSensitive) && Lines[1].StartsWith(TEXT("Resolve relative Markdown links"), ESearchCase::CaseSensitive))
		{
			Lines.RemoveAt(0, 2);
		}

		TrimBlankLines(Lines);
		return Lines;
	}

	static FString JoinFile(TConstArrayView<FString> FrontMatter, TConstArrayView<FString> Body, const TCHAR* LineEnding)
	{
		FString Contents = FString::Join(FrontMatter, LineEnding) + LineEnding;
		if (!Body.IsEmpty())
		{
			Contents += LineEnding + FString::Join(Body, LineEnding) + LineEnding;
		}

		return Contents;
	}

	/** Checks the text against the parser the skill scan uses, so nothing is written that the scan would then skip. */
	static bool HasFrontMatter(const FString& Contents, const FString& Name, const FString& Description)
	{
		UE::AgentCapability::Private::FCapabilityMarkdownFile Parsed;
		return UE::AgentCapability::Private::TryParseCapabilityMarkdown(Contents, Parsed, /*bIncludeBody*/ false)
			&& Parsed.Fields.FindRef(TEXT("name")).Equals(Name, ESearchCase::CaseSensitive)
			&& Parsed.Fields.FindRef(TEXT("description")).Equals(Description, ESearchCase::CaseSensitive);
	}

	static bool SaveText(const FString& File, const FString& Contents, bool bByteOrderMark)
	{
		return FFileHelper::SaveStringToFile(Contents, *File, bByteOrderMark ? FFileHelper::EEncodingOptions::ForceUTF8 : FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
	}

	static FString CreateSkill(const FString& Location, const FString& Name, const FString& InDescription, const FString& Instructions, FString& OutError)
	{
		check(IsInGameThread());
		FStringView SourceName(Location);
		if (!SourceName.StartsWith(SkillIdScheme, ESearchCase::CaseSensitive))
		{
			OutError = FString::Printf(TEXT("%s is not a Markdown skill location. Pass skill://<PluginName>, or skill://Game for the project."), *Location);
			return FString();
		}

		SourceName.RightChopInline(TCString<TCHAR>::Strlen(SkillIdScheme));
		if (SourceName.EndsWith(TEXT('/')))
		{
			SourceName.LeftChopInline(1);
		}

		const TOptional<FSkillSource> Source = FindSkillSource(FString(SourceName));
		if (!Source)
		{
			OutError = FString::Printf(TEXT("%s names neither an enabled, mounted plugin nor the project. Pass skill://<PluginName>, or skill://Game for the project."), *Location);
			return FString();
		}

		if (!IsValidSkillName(Name))
		{
			OutError = FString::Printf(TEXT("'%s' is not a valid Markdown skill name. Only A-Z, a-z, 0-9, '-' and '_' are allowed."), *Name);
			return FString();
		}

		const FString Description = NormalizeDescription(InDescription);
		if (Description.IsEmpty())
		{
			OutError = TEXT("A Markdown skill needs a description.");
			return FString();
		}

		if (!FindRescanCommand())
		{
			OutError = DisabledError;
			return FString();
		}

		FString Id = FString::Printf(TEXT("%s%s/%s"), SkillIdScheme, *Source->Name, *Name);
		if (!UAgentSkillToolset::GetSkillPathPermissionList().PassesStartsWithFilter(Id) || !UAgentSkillToolset::GetSkillWritePathPermissionList().PassesStartsWithFilter(Id))
		{
			OutError = FString::Printf(TEXT("%s is not permitted here."), *Id);
			if (Source->bProject)
			{
				// Some editors let skills be written to chosen plugins only, never to the project.
				OutError += TEXT(" Pass skill://<PluginName> to write to a plugin instead.");
			}

			return FString();
		}

		const FString SkillsDirectory = FindSkillsDirectory(Source->Directory);
		const FString BundleDirectory = FPaths::Combine(SkillsDirectory, Name);
		const FString File = FPaths::Combine(BundleDirectory, SkillFileName);
		IFileManager& FileManager = IFileManager::Get();
		if (FileManager.FileExists(*File))
		{
			// A case-insensitive file system also matches a bundle whose name differs in case, so the error names the skill that is there.
			FString ExistingName = Name;
			FileManager.IterateDirectory(*SkillsDirectory, [&ExistingName, &Name](const TCHAR* Path, bool bDirectory)
			{
				const FString Candidate = FPaths::GetCleanFilename(Path);
				if (!bDirectory || !Candidate.Equals(Name, ESearchCase::IgnoreCase))
				{
					return true;
				}

				ExistingName = Candidate;
				return !Candidate.Equals(Name, ESearchCase::CaseSensitive);
			});
			OutError = FString::Printf(TEXT("%s%s/%s already exists. Use UpdateSkill to change it."), SkillIdScheme, *Source->Name, *ExistingName);
			return FString();
		}

		const FString Contents = JoinFile({ FString(FrontMatterDelimiter), TEXT("name: ") + Name, MakeDescriptionLine(Description), FString(FrontMatterDelimiter) }, MakeBodyLines(Instructions), LINE_TERMINATOR);
		if (!HasFrontMatter(Contents, Name, Description))
		{
			OutError = FString::Printf(TEXT("The description of %s cannot be written as front matter."), *Id);
			return FString();
		}

		const bool bCreatedSkillsDirectory = !FileManager.DirectoryExists(*SkillsDirectory);
		const bool bCreatedBundleDirectory = !FileManager.DirectoryExists(*BundleDirectory);
		auto RemoveCreatedFiles = [&FileManager, &File, &BundleDirectory, &SkillsDirectory, bCreatedBundleDirectory, bCreatedSkillsDirectory]()
		{
			FileManager.Delete(*File, /*bRequireExists*/ false, /*bEvenIfReadOnly*/ true);
			if (bCreatedBundleDirectory)
			{
				FileManager.DeleteDirectory(*BundleDirectory);
			}

			if (bCreatedSkillsDirectory)
			{
				FileManager.DeleteDirectory(*SkillsDirectory);
			}
		};

		if (!FileManager.MakeDirectory(*BundleDirectory, /*bTree*/ true) || !SaveText(File, Contents, /*bByteOrderMark*/ false))
		{
			RemoveCreatedFiles();
			OutError = FString::Printf(TEXT("%s could not be written."), *File);
			return FString();
		}

		bool bMarkedForAdd = false;
		if (USourceControlHelpers::IsEnabled())
		{
			bMarkedForAdd = USourceControlHelpers::MarkFileForAdd(File, /*bSilent*/ true);
			if (!bMarkedForAdd)
			{
				UE_LOGF(LogToolsetRegistryEditor, Display, "'%ls' was created but could not be added to source control.", *File);
			}
		}

		RescanAndPublish();
		if (IsReadable(Id))
		{
			return Id;
		}

		if (bMarkedForAdd)
		{
			USourceControlHelpers::RevertFile(File, /*bSilent*/ true);
		}

		RemoveCreatedFiles();
		RescanAndPublish();
		OutError = FString::Printf(TEXT("%s was not published, so it was removed again. It may be too large, hidden by a skill name filter, or differ only by case from another skill."), *Id);
		return FString();
	}

	static bool UpdateSkill(const FString& Id, const TOptional<FString>& InDescription, const TOptional<FString>& Instructions, FString& OutError)
	{
		check(IsInGameThread());
		if (!FindRescanCommand())
		{
			OutError = DisabledError;
			return false;
		}

		// Only a skill the caller can read may be edited, which also limits edits to valid bundles of mounted plugins and the project.
		FString SourceName;
		FString Name;
		if (!Id.StartsWith(SkillIdScheme, ESearchCase::CaseSensitive) || !IsReadable(Id)
			|| !Id.RightChop(TCString<TCHAR>::Strlen(SkillIdScheme)).Split(TEXT("/"), &SourceName, &Name, ESearchCase::CaseSensitive) || !IsValidSkillName(Name))
		{
			OutError = FString::Printf(TEXT("%s is not a Markdown skill listed by ListSkills."), *Id);
			const FString ListedId = FindListedIdIgnoringCase(Id);
			if (!ListedId.IsEmpty())
			{
				OutError += FString::Printf(TEXT(" IDs are case-sensitive. Did you mean %s?"), *ListedId);
			}

			return false;
		}

		if (!UAgentSkillToolset::GetSkillWritePathPermissionList().PassesStartsWithFilter(Id))
		{
			OutError = FString::Printf(TEXT("%s can be read but not changed here."), *Id);
			return false;
		}

		const TOptional<FSkillSource> Source = FindSkillSource(SourceName);
		const FString File = Source ? FPaths::Combine(FindSkillsDirectory(Source->Directory), Name, SkillFileName) : FString();
		TArray<uint8> OldBytes;
		if (!Source || !FFileHelper::LoadFileToArray(OldBytes, *File, FILEREAD_Silent))
		{
			OutError = FString::Printf(TEXT("%s has no SKILL.md in a mounted plugin or the project to edit."), *Id);
			return false;
		}

		if (!InDescription.IsSet() && !Instructions.IsSet())
		{
			return true;
		}

		FString OldContents;
		FFileHelper::BufferToString(OldContents, OldBytes.GetData(), OldBytes.Num());
		UE::AgentCapability::Private::FCapabilityMarkdownFile Old;
		TArray<FString> Lines;
		OldContents.ParseIntoArrayLines(Lines, /*bCullEmpty*/ false);
		int32 ClosingIndex = INDEX_NONE;
		for (int32 Index = 1; Index < Lines.Num() && ClosingIndex == INDEX_NONE; ++Index)
		{
			const FString Trimmed = Lines[Index].TrimEnd();
			if (Trimmed == FrontMatterDelimiter || Trimmed == TEXT("..."))
			{
				ClosingIndex = Index;
			}
		}

		if (ClosingIndex == INDEX_NONE || !UE::AgentCapability::Private::TryParseCapabilityMarkdown(OldContents, Old, /*bIncludeBody*/ false))
		{
			OutError = FString::Printf(TEXT("%s has front matter that cannot be read."), *File);
			return false;
		}

		if (Instructions.IsSet())
		{
			// The caller edited the body the last scan published, so one changed on disk since then would be overwritten unseen.
			TArray<FString> BodyOnDisk(Lines.GetData() + ClosingIndex + 1, Lines.Num() - ClosingIndex - 1);
			TrimBlankLines(BodyOnDisk);
			if (BodyOnDisk != MakeBodyLines(UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions))
			{
				RescanAndPublish();
				OutError = FString::Printf(TEXT("%s changed on disk after it was last read. Read it again with GetSkills and reapply the change."), *Id);
				return false;
			}
		}

		FString Description = Old.Fields.FindRef(TEXT("description"));
		if (InDescription.IsSet())
		{
			Description = NormalizeDescription(*InDescription);
			if (Description.IsEmpty())
			{
				OutError = TEXT("A Markdown skill needs a description.");
				return false;
			}

			int32 FirstIndex = INDEX_NONE;
			for (int32 Index = 1; Index < ClosingIndex && FirstIndex == INDEX_NONE; ++Index)
			{
				int32 ColonIndex = INDEX_NONE;
				const FString& Line = Lines[Index];
				if (!Line.IsEmpty() && !FChar::IsWhitespace(Line[0]) && Line.FindChar(TEXT(':'), ColonIndex) && Line.Left(ColonIndex).TrimEnd() == TEXT("description"))
				{
					FirstIndex = Index;
				}
			}

			if (FirstIndex == INDEX_NONE)
			{
				OutError = FString::Printf(TEXT("%s has no description field to replace."), *File);
				return false;
			}

			// A value can continue on indented lines; blank lines after it separate it from the next field and stay.
			int32 EndIndex = FirstIndex + 1;
			while (EndIndex < ClosingIndex && (IsBlank(Lines[EndIndex]) || FChar::IsWhitespace(Lines[EndIndex][0])))
			{
				++EndIndex;
			}

			while (EndIndex > FirstIndex + 1 && IsBlank(Lines[EndIndex - 1]))
			{
				--EndIndex;
			}

			Lines[FirstIndex] = MakeDescriptionLine(Description);
			Lines.RemoveAt(FirstIndex + 1, EndIndex - FirstIndex - 1);
			ClosingIndex -= EndIndex - FirstIndex - 1;
		}

		const TCHAR* LineEnding = OldContents.Contains(TEXT("\r\n"), ESearchCase::CaseSensitive) ? TEXT("\r\n") : TEXT("\n");
		FString NewContents;
		if (Instructions.IsSet())
		{
			NewContents = JoinFile(MakeArrayView(Lines.GetData(), ClosingIndex + 1), MakeBodyLines(*Instructions), LineEnding);
		}
		else
		{
			// A final line break parses as a trailing empty line, so the join restores it.
			NewContents = FString::Join(Lines, LineEnding);
		}

		if (!HasFrontMatter(NewContents, Name, Description))
		{
			OutError = FString::Printf(TEXT("The front matter of %s cannot be rewritten safely. Edit the file directly."), *File);
			return false;
		}

		if (USourceControlHelpers::IsEnabled())
		{
			USourceControlHelpers::CheckOutOrAddFile(File, /*bSilent*/ true);
		}

		if (IFileManager::Get().IsReadOnly(*File))
		{
			OutError = FString::Printf(TEXT("%s is read-only and could not be checked out."), *File);
			return false;
		}

		const bool bByteOrderMark = OldBytes.Num() >= 3 && OldBytes[0] == 0xEF && OldBytes[1] == 0xBB && OldBytes[2] == 0xBF;
		if (!SaveText(File, NewContents, bByteOrderMark))
		{
			OutError = FString::Printf(TEXT("%s could not be written."), *File);
			return false;
		}

		RescanAndPublish();
		if (IsReadable(Id))
		{
			return true;
		}

		FFileHelper::SaveArrayToFile(OldBytes, *File);
		RescanAndPublish();
		OutError = FString::Printf(TEXT("%s was no longer published after the change, so its previous contents were restored. The new text may be too large."), *Id);
		return false;
	}
}

void UE::ToolsetRegistry::Private::StartMarkdownSkillWriter()
{
	FAgentSkillFileWriter Writer;
	Writer.Create = &MarkdownSkillWriter::CreateSkill;
	Writer.Update = &MarkdownSkillWriter::UpdateSkill;
	SetAgentSkillFileWriter(MoveTemp(Writer));
}

void UE::ToolsetRegistry::Private::StopMarkdownSkillWriter()
{
	SetAgentSkillFileWriter({});
}
