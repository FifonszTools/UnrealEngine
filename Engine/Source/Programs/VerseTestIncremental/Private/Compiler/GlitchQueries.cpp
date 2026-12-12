// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/GlitchQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/TextRange.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

// 1 - initial version
// 2 - reads what desugaring reported from each member
// 3 - takes the scope of the snippet
// 4 - has the glitches of the members of the bodies of `module{..}` definitions
static constexpr uint32 GSnippetGlitchesQueryVersion = 4;

static void RegisterGlitchQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&SnippetGlitchesQuery, "SnippetGlitchesQuery")
		.AddVersion(GSnippetGlitchesQueryVersion);
}
static const FQueryRegistrar GGlitchQueriesRegistrar(&RegisterGlitchQueries);

void ReportGlitch(FGlitchList& List, const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message)
{
	FGlitch& Glitch = List.Glitches.AddDefaulted_GetRef();
	Glitch.Id = static_cast<uint16>(Id);
	Glitch.Message = MoveTemp(Message);
	Glitch.Node = Node.GetMappedVstNode();
}

// The glitch with the place of its node in the text, as SGlitchLocus of the legacy compiler. Opens the node's Vst.
static FGlitchRecord LocateGlitch(const FGlitch& Glitch)
{
	FGlitchRecord Record;
	Record.Id = Glitch.Id;
	Record.Message = Glitch.Message;
	if (const VerseLegacy::Verse::Vst::Node* VstNode = Glitch.Node.Get())
	{
		const uLang::STextRange Range = VstNode->Whence();
		Record.SnippetPath = VstNode->GetSnippetPath();
		Record.BeginRow = Range.BeginRow();
		Record.BeginColumn = Range.BeginColumn();
		Record.EndRow = Range.EndRow();
		Record.EndColumn = Range.EndColumn();
	}
	return Record;
}

void SnippetGlitchesQuery(IQueryContext& Context, TOutputHandle<FSnippetGlitches> OutHandle, TQueryHandle<FDesugaredSnippet> Snippet, TLazyQueryHandle<FScope> Scope)
{
	const FDesugaredSnippet* Desugared = Snippet.Get();

	FSnippetGlitches Result;
	Result.Glitches = Desugared->Glitches;
	for (const TQueryHandle<FDesugaredMember>& Member : Desugared->Members)
	{
		if (const FDesugarGlitches* Glitches = Member.GetMetadataHandle<FDesugarGlitches>().Get())
		{
			Result.Glitches.Append(Glitches->Glitches);
		}
	}

	for (const TQueryHandle<FDefinition>& Declaration : GetDeclarationsWithBodies(Context, Context.Execute(SnippetDeclarationsQuery, Snippet, Scope)))
	{
		// TODO: every other kind of definition, and the type and access level of a data definition
		if (Declaration.Get()->Kind != EDeclarationKind::Data)
		{
			continue;
		}

		const FGlitchList* List = Context.Execute(DataDefinitionValueQuery, Declaration).GetMetadataHandle<FGlitchList>().Get();
		if (List == nullptr)
		{
			continue;
		}
		for (const FGlitch& Glitch : List->Glitches)
		{
			Result.Glitches.Add(LocateGlitch(Glitch));
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}
