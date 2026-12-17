// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/FilterQueries.h"

#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"

#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/Diagnostics/Diagnostics.h"
#include "Compiler/Legacy/Toolchain/Toolchain.h"

// 1 - initial version
// 2 - outputs FParsedSnippet: forwards the parse glitches, adds its own, and does not filter a snippet with errors
// 3 - forwards to the parse output when the snippet has errors
// 4 - the Vst is saved with the ids of its nodes
// 5 - runs FilterMemberQuery on each member
static constexpr uint32 GFilterSnippetQueryVersion = 5;

// 1 - initial version
// 2 - a filter macro is expanded only in a list of expressions, and is left as it is anywhere else
static constexpr uint32 GFilterMemberQueryVersion = 2;

static void RegisterFilterQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&FilterMemberQuery, "FilterMemberQuery")
		.AddVersion(GFilterMemberQueryVersion);

	Session.RegisterQuery(&FilterSnippetQuery, "FilterSnippetQuery")
		.AddVersion(GFilterSnippetQueryVersion);
}
static const FQueryRegistrar GFilterQueriesRegistrar(&RegisterFilterQueries);

void FilterMemberQuery(IQueryContext& Context, TOutputHandle<FFilteredMember> OutHandle, TQueryHandle<FParsedMember> Member, FVstFilterSettings Settings)
{
	checkf(Settings.bTargetVerseVM, TEXT("Targeting the BPVM is unsupported. The query based compiler targets the Verse VM only."));

	const FParsedMember* Parsed = Member.Get();

	// The member belongs to its handle, so the filter runs on a copy.
	VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet> Snippet = Parsed->Vst.Root->CloneNode().As<VerseLegacy::Verse::Vst::Snippet>();

	VerseLegacy::SBuildContext BuildContext(uLang::TSRef<VerseLegacy::CDiagnostics>::New());
	BuildContext._Params._TargetVM = Settings.bTargetVerseVM ? VerseLegacy::SBuildParams::EWhichVM::VerseVM : VerseLegacy::SBuildParams::EWhichVM::BPVM;
	BuildContext._Params._bUObjectLeniency = Settings.bUObjectLeniency;
	BuildContext._Params._bQualifyIdentifiers = Settings.bQualifyIdentifiers;

	VerseLegacy::HackVerseVMFilter(Snippet, BuildContext);

	// Before the copy is split, as a glitch's place is read from its node
	FFilteredMember Filtered;
	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : BuildContext._Diagnostics->GetGlitches())
	{
		Filtered.Glitches.Add(MakeGlitchRecord(*Glitch));
	}

	if (SaveVstSnippet(SVstSnippet(Snippet)) == SaveVstSnippet(Parsed->Vst))
	{
		Filtered.Members.Add(FParsedSnippetMember{Member, false});
	}
	else
	{
		Filtered.Members = SplitSnippet(Context, Snippet).Members;
	}

	OutHandle.Finalize(MoveTemp(Filtered));
}

void FilterSnippetQuery(IQueryContext& Context, TOutputHandle<FParsedSnippet> OutHandle, TQueryHandle<FParsedSnippet> Parsed, FVstFilterSettings Settings)
{
	const FParsedSnippet* ParsedSnippet = Parsed.Get();

	// As CToolchain::ParseSnippet, the filter does not run on a snippet that has errors.
	if (ParsedSnippet->HasErrors())
	{
		OutHandle.FinalizeForward(Parsed);
		return;
	}

	FParsedSnippet Filtered;
	Filtered.Path = ParsedSnippet->Path;
	Filtered.bScript = ParsedSnippet->bScript;
	Filtered.Glitches = ParsedSnippet->Glitches;

	// Null of a comment
	TArray<TQueryHandle<FFilteredMember>> FilteredMembers;
	FilteredMembers.Reserve(ParsedSnippet->Members.Num());
	for (const FParsedSnippetMember& Member : ParsedSnippet->Members)
	{
		FilteredMembers.Add(Member.bComment ? TQueryHandle<FFilteredMember>() : Context.ExecuteAndDemand(FilterMemberQuery, Member.Member, Settings));
	}
	for (int32 Index = 0; Index < ParsedSnippet->Members.Num(); ++Index)
	{
		const FParsedSnippetMember& Member = ParsedSnippet->Members[Index];
		if (Member.bComment)
		{
			Filtered.Members.Add(Member);
			continue;
		}

		const FFilteredMember* FilteredMember = FilteredMembers[Index].Get();
		Filtered.Members.Append(FilteredMember->Members);
		Filtered.Glitches.Append(FilteredMember->Glitches);
	}

	OutHandle.Finalize(MoveTemp(Filtered));
}
