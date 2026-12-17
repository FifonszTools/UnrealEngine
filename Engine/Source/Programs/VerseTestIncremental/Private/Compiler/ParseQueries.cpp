// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ParseQueries.h"

#include "QueryEngine/QueryRegistry.h"

#include "Containers/Map.h"
#include "Memory/MemoryView.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/Diagnostics/Diagnostics.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ParserPass.h"

// 1 - initial version
// 2 - marks the snippet as always valid, so that the toolchain uses it without parsing again
// 3 - outputs FParsedSnippet: the Vst with the glitches the parser reported
// 4 - a file that cannot be read is a snippet with no children and an error, not an empty output
// 5 - takes the text as a handle, which the caller reads
// 6 - the Vst is saved with the ids of its nodes
// 7 - each top-level node has a handle of its own
// 8 - the name of `X:t=V` is moved into a type spec that has no left-hand side only: `X:p:s=V` keeps `p:s`
static constexpr uint32 GParseSnippetQueryVersion = 8;

static void RegisterParseQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&ParseSnippetQuery, "ParseSnippetQuery")
		.AddVersion(GParseSnippetQueryVersion);
}
static const FQueryRegistrar GParseQueriesRegistrar(&RegisterParseQueries);

bool FParsedSnippet::HasErrors() const
{
	return Glitches.ContainsByPredicate([](const FGlitchRecord& Glitch)
	{
		return VerseLegacy::GetDiagnosticInfo(static_cast<VerseLegacy::EDiagnostic>(Glitch.Id)).Severity == VerseLegacy::EDiagnosticSeverity::Error;
	});
}

const VerseLegacy::Verse::Vst::Node* SVstNodeRef::Get() const
{
	if (Member.IsNullOrEmpty())
	{
		return nullptr;
	}
	const VerseLegacy::Verse::Vst::Node* Node = Member.Get()->Vst.FindNode(Id);
	checkf(Node != nullptr, TEXT("A Vst node ref names a node its member does not have."));
	return Node;
}

// What SplitSnippet makes a handle for
struct FParsedMemberKey
{
	// Id the member's node has in the snippet that is split
	uint64 VstId = 0;
};
NESS_REFLECT_STRUCT(, FParsedMemberKey, void, VstId);

static TQueryHandle<FParsedMember> FinalizeMember(IQueryContext& Context, uint64 VstId, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>& MemberSnippet)
{
	FParsedMember Member;
	Member.Vst = SVstSnippet(MemberSnippet);
	const TOutputHandle<FParsedMember> Handle = Context.CreateHandle<FParsedMember>(FParsedMemberKey{VstId});
	Handle.Finalize(MoveTemp(Member));
	return Handle;
}

FParsedSnippet SplitSnippet(IQueryContext& Context, const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>& InSnippet)
{
	using namespace VerseLegacy::Verse::Vst;

	FParsedSnippet Result;
	Result.Path = InSnippet->_Path;
	Result.bScript = InSnippet->_bScript;

	if (InSnippet->_bScript)
	{
		Result.Members.Add(FParsedSnippetMember{FinalizeMember(Context, 0, InSnippet), false});
		return Result;
	}

	// The ids the top-level nodes have beside each other, before they are taken apart
	TMap<const Node*, uint64> IdByNode;
	{
		const SVstSnippet Whole(InSnippet);
		for (const SVstSnippet::SIdIndex& Entry : Whole.NodesById)
		{
			IdByNode.Add(Whole.Nodes[Entry.NodeIndex], Entry.Id);
		}
	}

	for (const TNodeRef<Node>& Child : InSnippet->TakeChildren())
	{
		const TNodeRef<Snippet> MemberSnippet = TNodeRef<Snippet>::New(InSnippet->_Path);
		MemberSnippet->_SnippetVersion = InSnippet->_SnippetVersion;
		MemberSnippet->SetForm(InSnippet->GetForm());
		MemberSnippet->SetWhence(Child->Whence());
		MemberSnippet->AppendChild(Child);

		const bool bComment = Child->IsA<Comment>() || Child->IsA<Markup>();
		Result.Members.Add(FParsedSnippetMember{FinalizeMember(Context, IdByNode.FindChecked(&*Child), MemberSnippet), bComment});
	}
	return Result;
}

// As CToolchain::FillInVst reports a snippet that has no text
static void FinalizeUnreadable(TOutputHandle<FParsedSnippet> OutHandle, const uLang::CUTF8String& Path)
{
	const VerseLegacy::SGlitch Glitch(
		VerseLegacy::SGlitchResult(VerseLegacy::EDiagnostic::ErrSystem_CannotReadText, uLang::CUTF8String("Error getting text contents of snippet `%s`.", *Path)),
		VerseLegacy::SGlitchLocus());

	FParsedSnippet Parsed;
	Parsed.Path = Path;
	Parsed.Glitches.Add(MakeGlitchRecord(Glitch));
	OutHandle.Finalize(MoveTemp(Parsed));
}

void ParseSnippetQuery(IQueryContext& Context, TOutputHandle<FParsedSnippet> OutHandle, TQueryHandleUntyped Text, uLang::CUTF8String Path, FParseSettings Settings)
{
	if (Text.IsEmpty())
	{
		FinalizeUnreadable(OutHandle, Path);
		return;
	}

	// The encoding rules of VerseLegacy::CSourceFileSnippet::GetText
	const FMemoryView Bytes = Text.GetBytes();
	const uint8* Data = static_cast<const uint8*>(Bytes.GetData());
	uint64 Size = Bytes.GetSize();

	if (Size >= 2 && (Size & 1) == 0 && ((Data[0] == 0xff && Data[1] == 0xfe) || (Data[0] == 0xfe && Data[1] == 0xff)))
	{
		// UTF-16
		FinalizeUnreadable(OutHandle, Path);
		return;
	}

	if (Size >= 3 && Data[0] == 0xef && Data[1] == 0xbb && Data[2] == 0xbf)
	{
		// UTF-8 byte order mark
		Data += 3;
		Size -= 3;
	}

	// Copied because the parser needs a terminator after the text
	const uLang::CUTF8String TextString(uLang::CUTF8StringView(reinterpret_cast<const char*>(Data), static_cast<size_t>(Size)));

	const VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet> Snippet = VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>::New(Path);
	Snippet->_SnippetVersion = VerseLegacy::Verse::Vst::Snippet::AlwaysValidVersion;

	const VerseLegacy::SBuildContext BuildContext(uLang::TSRef<VerseLegacy::CDiagnostics>::New());
	const VerseLegacy::CParserPass Parser;
	Parser.ProcessSnippet(Snippet, TextString, BuildContext, Settings.VerseVersion, Settings.UploadedAtFNVersion);

	// Before the snippet is split, as a glitch's place is read from its node
	TArray<FGlitchRecord> Glitches;
	for (const uLang::TSRef<VerseLegacy::SGlitch>& Glitch : BuildContext._Diagnostics->GetGlitches())
	{
		Glitches.Add(MakeGlitchRecord(*Glitch));
	}

	FParsedSnippet Parsed = SplitSnippet(Context, Snippet);
	Parsed.Glitches = MoveTemp(Glitches);
	OutHandle.Finalize(MoveTemp(Parsed));
}
