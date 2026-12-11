// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "CmdLineParameter.h"
#include "CommandLine/SubmitToolProviderSelector.h"
#include "HAL/CriticalSection.h"
#include "Misc/Paths.h"

namespace FSubmitToolCmdLine
{
	const FString P4Server = TEXT("server");
	const FString P4Client = TEXT("client");
	const FString P4User = TEXT("user");
	const FString P4ChangeList = TEXT("cl");
	const FString RootDir = TEXT("root-dir");
	const FString EditorFlag = TEXT("from-editor");
	const FString AutoSubmit = TEXT("auto-submit");
	const FString DryRun = TEXT("dry-run");
	const FString Validate = TEXT("validate");
	const FString AcceptFailed = TEXT("accept-failed");
	const FString AcceptIncompatibleFiles = TEXT("accept-incompatible-files");
	const FString SkippedAsFailed = TEXT("skipped-as-failed");
	const FString EventsFile = TEXT("events-file");
	const FString StatusFile = TEXT("status-file");
	const FString RequestInput = TEXT("request-input");
	const FString AnswersFile = TEXT("answers-file");
	const FString AlwaysShelve = TEXT("always-shelve");
	const FString RequestReview = TEXT("request-review");
	const FString ListValidators = TEXT("list-validators");
	const FString Validators = TEXT("validators");
	const FString WaitForPreflight = TEXT("wait-for-preflight");
	const FString Update = TEXT("update");
	const FString JiraLogin = TEXT("jira-login");
	const FString Timeout = TEXT("timeout");
	const FString EnableLocks = TEXT("enablelocks");
	const FString TestMode = TEXT("test-mode");
	const FString WaitForDebugger = TEXT("wait-for-debugger");
	const FString IniFile = TEXT("ini-file");
	const FString DescriptionFile = TEXT("description-file");
	const FString CreateReview = TEXT("create-review");
	const FString NoCreateReview = TEXT("no-create-review");
	const FString CommitOnly = TEXT("commit-only");
	const FString Provider = TEXT("provider");
	const FString LoreRevision = TEXT("revision");
	const FString ConfigChannel = TEXT("config-channel");
	const FString ConfigStream = TEXT("config-stream");

	/** Trims the quotes around a comma-separated list and the spaces around each entry, and drops the entries left empty. */
	inline void TrimCommaList(FString& OutValue)
	{
		OutValue.TrimQuotesInline();
		TArray<FString> Entries;
		OutValue.ParseIntoArray(Entries, TEXT(","));
		for (FString& Entry : Entries)
		{
			Entry.TrimStartAndEndInline();
		}
		Entries.RemoveAll([](const FString& InEntry) { return InEntry.IsEmpty(); });
		OutValue = FString::Join(Entries, TEXT(","));
	}

	const TArray<TSharedPtr<FCmdLineParameter>> SubmitToolCmdLineArgs =
	{
		MakeShared<FCmdLineParameter>(P4Server, true, TEXT("Perforce Server information, expected with format '<address>:<port>'. Not required with the Lore provider. Giving it (or -client, -user, -cl) selects the Perforce provider unless -provider says otherwise.")),
		MakeShared<FCmdLineParameter>(P4Client, true, TEXT("Perforce workspace name. Not required with the Lore provider.")),
		MakeShared<FCmdLineParameter>(P4User, true, TEXT("Perforce user name. Not required with the Lore provider.")),
		MakeShared<FCmdLineParameter>(P4ChangeList, false, TEXT("Perforce changelist number to submit (Perforce provider only; giving it selects the Perforce provider). With the Lore provider use -revision."), false, [](const FString& InValue) { return InValue.IsNumeric() || InValue.Equals(TEXT("default")); }),
		MakeShared<FCmdLineParameter>(RootDir, false, TEXT("Root directory for the branch this change is part of"), false, nullptr,
		[](FString& OutValue)
		{
			TArray<TCHAR> CharactersToRemove{ '\\', '\"' , '\''};

			size_t Left = 0;
			size_t Right = OutValue.Len() - 1;
			bool bKeepLooping = true;

			while (bKeepLooping)
			{
				bKeepLooping = false;

				if (CharactersToRemove.Contains(OutValue[Left]))
				{
					Left++;
					bKeepLooping = true;
				}

				if (CharactersToRemove.Contains(OutValue[Right]))
				{
					Right--;
					bKeepLooping = true;
				}
			}
			OutValue.MidInline(Left, (Right - Left) + 1);

			#if PLATFORM_WINDOWS
			if (OutValue.Len() > 1 && OutValue[1] == ':')
			{
				OutValue[0] = FChar::ToUpper(OutValue[0]);
			}
			#endif
			
			FPaths::NormalizeDirectoryName(OutValue);
		}),
		MakeShared<FCmdLineParameter>(EditorFlag, false, TEXT("Flag indicating if submit tool is being invoked from unreal editor."), true),
		MakeShared<FCmdLineParameter>(AutoSubmit, false, TEXT("Auto-submit once validation passes (headless under -validate, else pre-checks the GUI box). Under -validate, validators needing operator confirmation must be pre-accepted via -accept-failed, and incompatible-file prompts via -accept-incompatible-files, or the submit is declined."), true),
		MakeShared<FCmdLineParameter>(DryRun, false, TEXT("With -validate -auto-submit: run the submit up to the p4 submit itself, which is not run. The shelf is deleted and restored and the description addenda are computed but not written; the run ends with verdict DRY_RUN (exit 10). A shelf whose files differ from the CL's open files refuses the dry run and is left untouched (NOT_SUBMITTED, exit 6); a shelf that is not restored ends it SUBMIT_FAILED (exit 5)."), true),
		MakeShared<FCmdLineParameter>(Validate, false, TEXT("Run all validators headless, print a result table, and exit. Exit: 0 pass, 1 optional-failed, 2 not-submittable, 3 session-error (including an invalid command line), 4 timeout, 5 submit-failed, 6 not-submitted, 8 (Lore) committed and pushed but the change request failed, 9 needs-input (with -request-input), 10 dry-run (with -dry-run). With -auto-submit, exit 0 means the CL was submitted (on Lore, pushed, or committed with -commit-only) and 1 never occurs (a green-with-warnings submit resolves to 0, 3, 5, 6, or 8 (Lore)). In a Lore workspace a submit commits and pushes, also publishing the branch's earlier unpushed local revisions (-commit-only commits only); with -revision it pushes that existing revision. The change request is created or updated afterwards only when enabled (-create-review, -no-create-review, else [SubmitTool.Lore] bCreateReviewOnSubmit; the GUI choices are not read), and 8 needs it enabled. The events file verdict/submitted_cl are authoritative."), true),
		MakeShared<FCmdLineParameter>(AcceptFailed, false, TEXT("With -validate -auto-submit: comma-separated validator names/ids whose failure or confirm-prompt the caller accepts (headless equivalent of the GUI confirm-failed-validations checkbox)."), false, nullptr,
		TrimCommaList),
		MakeShared<FCmdLineParameter>(AcceptIncompatibleFiles, false, TEXT("With -validate -auto-submit: comma-separated [SubmitTool.IncompatibleFiles] group titles whose submit confirmation the caller accepts. Groups marked bIsError still block."), false, nullptr,
		TrimCommaList),
		MakeShared<FCmdLineParameter>(SkippedAsFailed, false, TEXT("With -validate: comma-separated validator names/ids whose Skipped state counts as an optional failure and a submit blocker, which -accept-failed must name for -auto-submit to submit. An entry naming no validator aborts the run with exit 3."), false, nullptr,
		TrimCommaList),
		MakeShared<FCmdLineParameter>(EventsFile, false, TEXT("With -validate, -update or -jira-login: write that mode's JSON Lines events to this file, flushed per event and replaced each run. A path that cannot be opened aborts the run with exit 3."), false, nullptr,
		[](FString& OutValue) { OutValue.TrimQuotesInline(); }),
		MakeShared<FCmdLineParameter>(StatusFile, false, TEXT("Write this run's status file here instead of %LOCALAPPDATA%\\SubmitTool\\Status\\<pid>.json. The file is a JSON document that tools read to show the run's phase, validators, preflights and shelf; it is replaced atomically on each change and ends with exitedAt set. Give an absolute path: a relative one is taken from SubmitTool's executable folder. SubmitTool never deletes a file written here, as long as it is outside the default Status folder, whose old files are cleaned up. Ignored with -jira-login and -update, which write no status file."), false, nullptr,
		[](FString& OutValue) { OutValue.TrimQuotesInline(); }),
		MakeShared<FCmdLineParameter>(RequestInput, false, TEXT("With -validate: a dialog that asks a question is closed unanswered instead of accepted, and an operator action a validator waits on (such as starting a preflight) fails that validator; each is logged and written as an input_request event, and the verdict is NEEDS_INPUT (exit 9) when every validator that gates a preflight passed. Builds without this flag accept every dialog."), true),
		MakeShared<FCmdLineParameter>(AnswersFile, false, TEXT("With -validate -request-input: a JSON object mapping an input_request id (a dialog's title) to the option to pick, such as {\"Shelve changes\": \"Shelve\"}. A dialog with an answer naming one of its options is answered with it, every time it appears, instead of being asked; any other dialog is asked as before. Operator actions cannot be answered. A file that cannot be read, or is not an object of strings, aborts the run with exit 3."), false, nullptr,
		[](FString& OutValue) { OutValue.TrimQuotesInline(); }),
		MakeShared<FCmdLineParameter>(AlwaysShelve, false, TEXT("With -validate: save the user's consent to shelve without asking (the 'Always stomp a shelf' preference) before the run. It stays saved for every later run, the GUI included. Without the consent, a headless -request-input run asks before it creates or refreshes the CL's shelf."), true),
		MakeShared<FCmdLineParameter>(RequestReview, false, TEXT("Perforce provider only, with -validate: create a Swarm review for the CL before validating when it has none, with the #review tag's users as reviewers, shelving the CL first when it has no current shelf. The result event carries the review's swarm_review_url, or swarm_review_error saying why no review was created."), true),
		MakeShared<FCmdLineParameter>(ListValidators, false, TEXT("With -validate: load the CL, run no validator and write a validators event listing each validator's id, name, required, applicable, depends_on and needs_shelf, and log a VALIDATOR: row for each; the verdict is LISTED (exit 0). Cannot be combined with -validators or -auto-submit."), true),
		MakeShared<FCmdLineParameter>(Validators, false, TEXT("With -validate: comma-separated validator ids to run, with the validators they depend on or wait for; the others do not run. The verdict covers only those validators, submittable is false, and the result lists the ids under selected. An unknown id aborts the run with exit 3. Cannot be combined with -auto-submit."), false,
		[](const FString& InValue) { TArray<FString> Ids; InValue.ParseIntoArray(Ids, TEXT(",")); return !Ids.IsEmpty() && !Ids.ContainsByPredicate([](const FString& InId) { return InId.Len() >= NAME_SIZE; }); },
		TrimCommaList),
		MakeShared<FCmdLineParameter>(WaitForPreflight, false, TEXT("With -validate: seconds to wait for a preflight to be started for the CL once the validators that gate one have passed, in place of asking for one at once; a preflight Horde links to the CL in that time is written into an empty #preflight tag and waited on. Without one, the run then asks as it would without this flag. Time spent waiting for or on a preflight does not count toward the run's time limit."), false, [](const FString& InValue) { const double Seconds = FCString::Atod(*InValue); return InValue.IsNumeric() && FMath::IsFinite(Seconds) && Seconds > 0.0; }),
		MakeShared<FCmdLineParameter>(Update, false, TEXT("Check Horde for a newer SubmitTool, download it, hand the swap to the platform update script and exit. Cannot be combined with -validate, -jira-login, -auto-submit or -accept-failed; does not open a CL. Exit: 0 already current, 7 update staged (wait on the script then re-run to confirm it applied), 4 download timed out, 3 cannot update. With -events-file the result event carries the update script pid."), true),
		MakeShared<FCmdLineParameter>(JiraLogin, false, TEXT("Log in to Jira (OAuth) and save the login for SubmitTool runs started afterwards, then exit. Prints the consent URL as JIRA_LOGIN_URL and opens it; the browser must run on this machine. Needs no Perforce arguments and does not open a CL; cannot be combined with -validate, -update, -auto-submit or -accept-failed. Exit: 0 logged in, 4 timed out, 3 cannot log in (including port 8451 in use). With -events-file the login URL and the result are also written as events."), true),
		MakeShared<FCmdLineParameter>(Timeout, false, TEXT("With -jira-login: seconds to wait for the browser login (default 300)."), false, [](const FString& InValue) { const double Seconds = FCString::Atod(*InValue); return InValue.IsNumeric() && FMath::IsFinite(Seconds) && Seconds > 0.0; }),
		MakeShared<FCmdLineParameter>(EnableLocks, false, TEXT("Enables lockdown files previously defined by the config by their id")),
		MakeShared<FCmdLineParameter>(TestMode, false, TEXT("Submit tool launched to execute RPC tests."), true),
		MakeShared<FCmdLineParameter>(WaitForDebugger, false, TEXT("Submit tool waits for a debugger to attach."), true),
		MakeShared<FCmdLineParameter>(IniFile, false, TEXT("Absolute path to an additional .ini file overlaid at highest priority before validator load.")),
		MakeShared<FCmdLineParameter>(DescriptionFile, false, TEXT("Lore provider only: UTF-8 text file holding the description (commit message) of the local pending changes; the first line is the title. '-' reads it from standard input, which must be piped in. Ignored with -revision, whose description is that revision's message."), false, nullptr,
		[](FString& OutValue)
		{
			OutValue.TrimQuotesInline();
		}),
		MakeShared<FCmdLineParameter>(CreateReview, false, TEXT("Lore provider only: after a successful commit and push, create or update the change request of the branch. Overrides the GUI choice and [SubmitTool.Lore] bCreateReviewOnSubmit; cannot be combined with -no-create-review."), true),
		MakeShared<FCmdLineParameter>(NoCreateReview, false, TEXT("Lore provider only: commit and push without creating or updating a change request; the review tool is not run. Overrides the GUI choice and [SubmitTool.Lore] bCreateReviewOnSubmit; cannot be combined with -create-review."), true),
		MakeShared<FCmdLineParameter>(CommitOnly, false, TEXT("Lore provider only, with -validate -auto-submit: commit the validated changes locally without pushing (verdict COMMITTED, exit 0) and create no change request. Cannot be combined with -create-review or -revision."), true),
		MakeShared<FCmdLineParameter>(Provider, false, TEXT("Source control provider: 'perforce' or 'lore' (case-insensitive). Without it: -cl, -server, -client or -user select Perforce (also on a Perforce workspace synced through Lore, whose root holds a Lore marker); else a P4CONFIG file in -root-dir (the file P4CONFIG names, or p4config.txt, .p4config.txt or .p4config when it is unset) selects Perforce; else a -root-dir holding .lore/config.toml or .urc/config.toml selects Lore; else Perforce. 'lore' needs such a root. SUBMITTOOL_DISABLE_LORE=1 in the environment always selects Perforce.")),
		MakeShared<FCmdLineParameter>(LoreRevision, false, TEXT("Lore provider only: a revision hash or revision number to validate as an existing commit; the workspace must be at that revision with no local changes to its files. A submit never commits it again: when it is the branch's local head and the remote lacks it, the submit pushes the branch. Absent: the local pending changes.")),
		MakeShared<FCmdLineParameter>(ConfigChannel, false, TEXT("Config service channel to read: 'devqa', 'preview' or 'live' (case-insensitive). Overrides [SubmitTool.ConfigService] ChannelOverride and the channel derived from the deployment."), false,
		[](const FString& InValue) { return InValue.Equals(TEXT("devqa"), ESearchCase::IgnoreCase) || InValue.Equals(TEXT("preview"), ESearchCase::IgnoreCase) || InValue.Equals(TEXT("live"), ESearchCase::IgnoreCase); }),
		MakeShared<FCmdLineParameter>(ConfigStream, false, TEXT("Stream key sent to the config service on the first request, e.g. //Depot/Main, instead of the remembered or detected one. The stream is still verified with source control."), false, nullptr,
		[](FString& OutValue)
		{
			OutValue.TrimQuotesInline();
		})
	};
}

class FCmdLineParameters
{
public:
	FCmdLineParameters();
	const TCHAR* InitializeParameters(const FString& InLaunchDirectory = FString()) const;
	bool ValidateParameters() const;
	void LogParameters() const;

	const static FCmdLineParameters& Get();

	/// True for a switch -InKey, or -InKey=... unless InKey is a flag.
	bool Contains(const FString& InKey) const;
	bool GetValue(const FString& InKey, FString& OutValue) const;
	bool GetValueArray(const FString& InKey, TArray<FString>& OutValue, FString&& Delimiter = TEXT(",")) const;

	/// The provider decision (FSubmitToolProviderSelector) for this command line and its -root-dir. Anchored
	/// on -root-dir because the binary's own directory is its install folder, not the workspace. After
	/// InitializeParameters it answers from the command line as given, so Perforce settings it filled in
	/// from P4CONFIG or the environment do not count as Perforce arguments.
	FSubmitToolProviderSelection GetProviderSelection() const;

	/// True when the Lore provider is selected.
	bool IsLoreMode() const;

	/// Shape of a Lore revision hash as accepted for -revision: hexadecimal, 8 to 64 characters.
	static bool IsLoreRevisionId(const FString& InValue);
private:
	struct FParsedCommandLine
	{
		uint32 Version = 0;
		/// As written, so a switch keeps its '-'.
		TArray<FString> Tokens;
		/// Without the '-'.
		TArray<FString> Switches;
	};

	const static FCmdLineParameters Instance;
	void ConfigureRootDir(const FString& InLaunchDirectory) const;
	void ConfigureCoreLimit() const;
	void ConfigurePerforce(bool bInLoreProvider) const;
	void ConfigureTrace() const;

	/// Re-parses only when FCommandLine has changed since the last call.
	TSharedRef<const FParsedCommandLine> GetParsedCommandLine() const;
	const FCmdLineParameter* FindDefinition(const FString& InKey) const;

	const TArray<TSharedPtr<FCmdLineParameter>> Parameters;

	mutable FRWLock ParsedLock;
	mutable TSharedPtr<const FParsedCommandLine> Parsed;

	/// The selection made from the command line as given, valid while FCommandLine is unchanged since.
	mutable TOptional<FSubmitToolProviderSelection> InitialSelection;
	mutable uint32 InitialSelectionVersion = 0;
	// The engine's PreInit sets the same command line again, which bumps the version only.
	mutable FString InitialSelectionCommandLine;
};
