// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelInternal.h"

#include "Containers/Set.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Types/VerseCodeModelPath.h"
#include "ULangUEUtils.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRefusal.h"
#include "Write/VerseCodeModelWrite.h"

#include "uLang/Common/Text/VerseStringEscaping.h"
#include "uLang/Parser/ParserPass.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticTypes.h"
#include "uLang/Syntax/VstPrint.h"
#include "uLang/Syntax/vsyntax_types.h"
#include "uLang/Toolchain/ModularFeatureManager.h"
#include "uLang/Toolchain/Toolchain.h"

namespace UE::VerseCodeModel::Private
{

const uLang::CClass* GetExpressionClass(const uLang::CExpressionBase& Expression, const uLang::CSemanticProgram& Program)
{
	const uLang::CTypeBase* ResultType = Expression.GetResultType(Program);
	if (ResultType == nullptr)
	{
		return nullptr;
	}

	const uLang::CNormalType& NormalType = ResultType->GetNormalType();
	if (const uLang::CTypeType* TypeType = NormalType.AsNullable<uLang::CTypeType>())
	{
		return TypeType->PositiveType()->GetNormalType().AsNullable<uLang::CClass>();
	}

	return NormalType.AsNullable<uLang::CClass>();
}

uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ParseVerseText(const FString& Text, FRefusalReasons& OutReasons)
{
	// What a parse runs: the parser, and the injections and filters around it, which come from the registry as the build
	// manager this once made took them. Every other slot stays empty, as a parse never reaches it.
	uLang::SToolchainParams ToolchainParams;
	ToolchainParams.Parser = uLang::TSRef<uLang::IParserPass>(uLang::TSRef<uLang::CParserPass>::New());
	ToolchainParams.PostVstFilters = uLang::GetModularFeaturesOfType<uLang::IPostVstFilter>();
	ToolchainParams.LayerInjections._PreParseInjections = uLang::GetModularFeaturesOfType<uLang::IPreParseInjection>();
	ToolchainParams.LayerInjections._PostParseInjections = uLang::GetModularFeaturesOfType<uLang::IPostParseInjection>();
	const uLang::TSRef<uLang::CToolchain> Toolchain = uLang::CreateToolchain(ToolchainParams);

	const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Snippet = Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New();
	const uLang::SBuildContext BuildContext;
	if (uLang::IsCompileFailure(Toolchain->ParseSnippet(Snippet, FULangConversionUtils::FStringToULangStr(Text), BuildContext)))
	{
		FString Reason = TEXT("The text does not parse as Verse:");
		for (const uLang::TSRef<uLang::SGlitch>& Glitch : BuildContext._Diagnostics->GetGlitches())
		{
			Reason += TEXT(" ");
			Reason += ToFString(Glitch->AsFormattedString());
		}
		OutReasons.Add(MoveTemp(Reason));
		return uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
	}

	return Snippet;
}

uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ParseVerseText(const FString& Text)
{
	FRefusalReasons Reasons;
	uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = ParseVerseText(Text, Reasons);
	Reasons.Log();
	return Snippet;
}

const Verse::Vst::Node* GetPayloadVst(const Verse::Vst::Node& Root, FRefusalReasons& OutReasons)
{
	const Verse::Vst::Node* Node = &Root;
	while (Node->GetChildCount() == 1
		&& (Node->GetElementType() == Verse::Vst::NodeType::Snippet
			|| Node->GetElementType() == Verse::Vst::NodeType::Module
			|| Node->GetElementType() == Verse::Vst::NodeType::Clause))
	{
		Node = &*Node->GetChildren()[0];
	}

	const bool bIsWrapper = Node->GetElementType() == Verse::Vst::NodeType::Snippet
		|| Node->GetElementType() == Verse::Vst::NodeType::Module
		|| Node->GetElementType() == Verse::Vst::NodeType::Clause;
	if (bIsWrapper)
	{
		OutReasons.Add(TEXT("The text does not spell exactly one expression."));
		return nullptr;
	}

	return Node;
}

const Verse::Vst::Node* GetPayloadVst(const Verse::Vst::Node& Root)
{
	FRefusalReasons Reasons;
	const Verse::Vst::Node* Payload = GetPayloadVst(Root, Reasons);
	Reasons.Log();
	return Payload;
}

const Verse::Vst::Node* GetFilePayloadVst(const Verse::Vst::Node& Snippet, FRefusalReasons& OutReasons)
{
	const Verse::Vst::Node* Payload = nullptr;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Snippet.GetChildren())
	{
		if (FWriter::IsUsingNode(*Child))
		{
			continue;
		}

		if (Payload != nullptr)
		{
			OutReasons.Add(TEXT("The text does not spell exactly one expression."));
			return nullptr;
		}

		Payload = &*Child;
	}

	return Payload != nullptr ? GetPayloadVst(*Payload, OutReasons) : GetPayloadVst(Snippet, OutReasons);
}

const Verse::Vst::Node* GetFilePayloadVst(const Verse::Vst::Node& Snippet)
{
	FRefusalReasons Reasons;
	const Verse::Vst::Node* Payload = GetFilePayloadVst(Snippet, Reasons);
	Reasons.Log();
	return Payload;
}

const Verse::Vst::Node* FindIdentifierVst(const Verse::Vst::Node& Node, const FString& Text)
{
	if (Node.GetElementType() == Verse::Vst::NodeType::Identifier && ToFString(Node.As<Verse::Vst::Identifier>()._OriginalCode) == Text)
	{
		return &Node;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (const Verse::Vst::Node* Found = FindIdentifierVst(*Child, Text))
		{
			return Found;
		}
	}

	return nullptr;
}

TOptional<EVerseCodeModelAccess> ParseAccess(const FString& Text)
{
	for (int32 Index = 0; Index < static_cast<int32>(EVerseCodeModelAccess::Count); ++Index)
	{
		if (Text == LexToString(static_cast<EVerseCodeModelAccess>(Index)))
		{
			return static_cast<EVerseCodeModelAccess>(Index);
		}
	}

	return TOptional<EVerseCodeModelAccess>();
}

TOptional<FVerseCodeModelAccessSpecifier> ParseAccessSpecifier(EVerseCodeModelAccess Level, const TArray<FString>& ScopeTexts)
{
	TArray<FVerseCodeModelModulePath> Scopes;
	if (!FVerseCodeModelModulePath::MakeEach(ScopeTexts, Scopes) || (Level == EVerseCodeModelAccess::Scoped) == Scopes.IsEmpty())
	{
		return TOptional<FVerseCodeModelAccessSpecifier>();
	}

	return Level == EVerseCodeModelAccess::Scoped ? FVerseCodeModelAccessSpecifier(MoveTemp(Scopes)) : FVerseCodeModelAccessSpecifier(Level);
}

/** The TypeSpec a function declaration is or wraps, or null. */
static const Verse::Vst::Node* GetFunctionTypeSpecVst(const Verse::Vst::Node& DeclarationVst)
{
	const Verse::Vst::Node* Node = &DeclarationVst;
	if (Node->GetElementType() == Verse::Vst::NodeType::Definition)
	{
		if (Node->GetChildCount() != 2)
		{
			return nullptr;
		}

		Node = &*Node->GetChildren()[0];
	}

	return Node->GetElementType() == Verse::Vst::NodeType::TypeSpec && Node->GetChildCount() >= 2 ? Node : nullptr;
}

const Verse::Vst::Node* GetFunctionCallVst(const Verse::Vst::Node& DeclarationVst)
{
	using Op = Verse::Vst::PrePostCall::Op;

	const Verse::Vst::Node* TypeSpec = GetFunctionTypeSpecVst(DeclarationVst);
	if (TypeSpec == nullptr)
	{
		return nullptr;
	}

	const Verse::Vst::Node& Call = *TypeSpec->GetChildren()[0];
	if (Call.GetElementType() != Verse::Vst::NodeType::PrePostCall || Call.GetChildCount() != 2)
	{
		return nullptr;
	}

	// The parser leaves the callee's tag at its default, which is Op::Expression; an extension method's
	// callee is tagged DotIdentifier instead.
	const Verse::Vst::Node& Callee = *Call.GetChildren()[0];
	const Verse::Vst::Node& Arguments = *Call.GetChildren()[1];
	const Op ArgumentsOp = Arguments.GetTag<Op>();
	const bool bIsCall = Callee.GetElementType() == Verse::Vst::NodeType::Identifier
		&& Callee.GetTag<Op>() == Op::Expression
		&& Arguments.GetElementType() == Verse::Vst::NodeType::Clause
		&& (ArgumentsOp == Op::SureCall || ArgumentsOp == Op::FailCall);
	return bIsCall ? &Call : nullptr;
}

const Verse::Vst::Node* GetFunctionNameVst(const Verse::Vst::Node& DeclarationVst)
{
	const Verse::Vst::Node* Call = GetFunctionCallVst(DeclarationVst);
	return Call != nullptr ? &*Call->GetChildren()[0] : nullptr;
}

const Verse::Vst::Node* GetFunctionReturnTypeVst(const Verse::Vst::Node& DeclarationVst)
{
	const Verse::Vst::Node* TypeSpec = GetFunctionCallVst(DeclarationVst) != nullptr ? GetFunctionTypeSpecVst(DeclarationVst) : nullptr;
	return TypeSpec != nullptr ? &*TypeSpec->GetChildren()[1] : nullptr;
}

const Verse::Vst::Node* GetFunctionBodyVst(const Verse::Vst::Node& DeclarationVst)
{
	if (DeclarationVst.GetElementType() != Verse::Vst::NodeType::Definition || GetFunctionCallVst(DeclarationVst) == nullptr)
	{
		return nullptr;
	}

	const Verse::Vst::Node* Node = &*DeclarationVst.GetChildren()[1];
	while (Node->GetElementType() == Verse::Vst::NodeType::Clause && Node->GetChildCount() == 1)
	{
		Node = &*Node->GetChildren()[0];
	}

	return Node;
}

FString GetFunctionParametersText(const Verse::Vst::Node& DeclarationVst)
{
	const Verse::Vst::Node* Call = GetFunctionCallVst(DeclarationVst);
	if (Call == nullptr)
	{
		return FString();
	}

	// The call's children from the arguments on: the printer spells the clause with the brackets its tag
	// stands for, which printing the clause alone would not.
	return ToFString(Verse::PrettyPrintVst(Call->GetSharedSelf().As<Verse::Vst::PrePostCall>(), 1, Call->GetChildCount() - 1)).TrimStartAndEnd();
}

static FString PrintVst(const Verse::Vst::Node& Node)
{
	return ToFString(Verse::PrettyPrintVst(Node.GetSharedSelf())).TrimStartAndEnd();
}

static void CollectParameterVsts(const Verse::Vst::Node& Node, TArray<const Verse::Vst::Node*>& OutParameterVsts)
{
	if (Node.GetElementType() != Verse::Vst::NodeType::Commas)
	{
		OutParameterVsts.Add(&Node);
		return;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		CollectParameterVsts(*Child, OutParameterVsts);
	}
}

static void GetFunctionParameterVsts(const Verse::Vst::Node& DeclarationVst, TArray<const Verse::Vst::Node*>& OutParameterVsts)
{
	if (const Verse::Vst::Node* Call = GetFunctionCallVst(DeclarationVst))
	{
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Call->GetChildren()[1]->GetChildren())
		{
			CollectParameterVsts(*Child, OutParameterVsts);
		}
	}
}

static void DescribeParameterVsts(TConstArrayView<const Verse::Vst::Node*> ParameterVsts, TArray<FVerseCodeModelFunctionParameter>& OutParameters)
{
	for (const Verse::Vst::Node* ParameterVst : ParameterVsts)
	{
		FVerseCodeModelFunctionParameter& Parameter = OutParameters.AddDefaulted_GetRef();
		const Verse::Vst::Node* TypeSpec = ParameterVst;
		if (ParameterVst->GetElementType() == Verse::Vst::NodeType::Definition && ParameterVst->GetChildCount() == 2)
		{
			TypeSpec = &*ParameterVst->GetChildren()[0];
		}

		if (TypeSpec->GetElementType() == Verse::Vst::NodeType::TypeSpec && TypeSpec->GetChildCount() >= 2)
		{
			Parameter.Name = PrintVst(*TypeSpec->GetChildren()[0]);
			Parameter.Type = FVerseCodeModelType::Unsupported(PrintVst(*TypeSpec->GetChildren()[1]));
		}
		else
		{
			Parameter.Type = FVerseCodeModelType::Unsupported(PrintVst(*ParameterVst));
		}

		// A named parameter's `?` is how callers pass it, not part of its name.
		Parameter.Name.RemoveFromStart(TEXT("?"));
	}
}

void GetFunctionParameters(const Verse::Vst::Node& DeclarationVst, TArray<FVerseCodeModelFunctionParameter>& OutParameters)
{
	OutParameters.Reset();
	TArray<const Verse::Vst::Node*> ParameterVsts;
	GetFunctionParameterVsts(DeclarationVst, ParameterVsts);
	DescribeParameterVsts(ParameterVsts, OutParameters);
}

void GetParameterDescriptions(const Verse::Vst::Node& ParameterVst, TArray<FVerseCodeModelFunctionParameter>& OutParameters)
{
	OutParameters.Reset();
	const Verse::Vst::Node* ParameterVsts[] = { &ParameterVst };
	DescribeParameterVsts(ParameterVsts, OutParameters);
}

// New nodes come from parsing a declaration built around the piece, so they take exactly the shape the parser gives a
// written one; the probe's own tree is freed once the piece is cloned out of it.
static const Verse::Vst::Node* ParseProbeDeclaration(const FString& Text, uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>& OutSnippet)
{
	OutSnippet = ParseVerseText(Text);
	const Verse::Vst::Node* Payload = OutSnippet.IsSet() ? GetFilePayloadVst(*(*OutSnippet)) : nullptr;
	return Payload != nullptr && IsFunctionDeclarationVst(*Payload) ? Payload : nullptr;
}

static int32 IndexInParent(const Verse::Vst::Node& Child)
{
	const Verse::Vst::Node* Parent = Child.GetParent();
	for (int32 Index = 0; Parent != nullptr && Index < Parent->GetChildCount(); ++Index)
	{
		if (&*Parent->GetChildren()[Index] == &Child)
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

static Verse::Vst::Node* GetMutableParameterTypeSpecVst(Verse::Vst::Node& DeclarationVst, int32 Index)
{
	TArray<const Verse::Vst::Node*> ParameterVsts;
	GetFunctionParameterVsts(DeclarationVst, ParameterVsts);
	if (!ParameterVsts.IsValidIndex(Index))
	{
		return nullptr;
	}

	// The declaration is the caller's own clone, so writing through the parser's const view is safe.
	Verse::Vst::Node* ParameterVst = const_cast<Verse::Vst::Node*>(ParameterVsts[Index]);
	Verse::Vst::Node* TypeSpec = ParameterVst->GetElementType() == Verse::Vst::NodeType::Definition && ParameterVst->GetChildCount() == 2
		? &*ParameterVst->GetChildren()[0]
		: ParameterVst;
	return TypeSpec->GetElementType() == Verse::Vst::NodeType::TypeSpec && TypeSpec->GetChildCount() >= 2 ? TypeSpec : nullptr;
}

static Verse::Vst::TNodePtr<Verse::Vst::Node> ParseTypeVst(const FString& TypeText)
{
	uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet;
	const Verse::Vst::Node* Probe = ParseProbeDeclaration(FString::Printf(TEXT("F():%s = {}"), *TypeText), Snippet);
	const Verse::Vst::Node* TypeVst = Probe != nullptr ? GetFunctionReturnTypeVst(*Probe) : nullptr;
	return TypeVst != nullptr ? Verse::Vst::TNodePtr<Verse::Vst::Node>(TypeVst->CloneNode()) : Verse::Vst::TNodePtr<Verse::Vst::Node>();
}

Verse::Vst::TNodePtr<Verse::Vst::Node> ParseParameterVst(const FString& Text)
{
	uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet;
	const Verse::Vst::Node* Probe = ParseProbeDeclaration(FString::Printf(TEXT("F(%s):void = {}"), *Text), Snippet);
	TArray<const Verse::Vst::Node*> ParameterVsts;
	if (Probe != nullptr)
	{
		GetFunctionParameterVsts(*Probe, ParameterVsts);
	}
	return ParameterVsts.Num() == 1 ? Verse::Vst::TNodePtr<Verse::Vst::Node>(ParameterVsts[0]->CloneNode()) : Verse::Vst::TNodePtr<Verse::Vst::Node>();
}

bool AddFunctionParameterVst(Verse::Vst::Node& DeclarationVst, const Verse::Vst::TNodeRef<Verse::Vst::Node>& ParameterVst)
{
	const Verse::Vst::Node* Call = GetFunctionCallVst(DeclarationVst);
	if (Call == nullptr)
	{
		return false;
	}

	// The declaration is the caller's own clone, so writing through the parser's const view is safe.
	Verse::Vst::Node& Arguments = const_cast<Verse::Vst::Node&>(*Call->GetChildren()[1]);
	Arguments.AppendChildAt(ParameterVst, Arguments.GetChildCount());
	return true;
}

bool RemoveFunctionParameterVst(Verse::Vst::Node& DeclarationVst, int32 Index)
{
	TArray<const Verse::Vst::Node*> ParameterVsts;
	GetFunctionParameterVsts(DeclarationVst, ParameterVsts);
	if (!ParameterVsts.IsValidIndex(Index))
	{
		return false;
	}

	Verse::Vst::Node* ParameterVst = const_cast<Verse::Vst::Node*>(ParameterVsts[Index]);
	const int32 ChildIndex = IndexInParent(*ParameterVst);
	if (ChildIndex == INDEX_NONE)
	{
		return false;
	}

	ParameterVst->AccessParent()->TakeChildAt(ChildIndex);
	return true;
}

bool SetFunctionParameterTypeVst(Verse::Vst::Node& DeclarationVst, int32 Index, const FString& TypeText)
{
	Verse::Vst::Node* TypeSpec = GetMutableParameterTypeSpecVst(DeclarationVst, Index);
	const Verse::Vst::TNodePtr<Verse::Vst::Node> TypeVst = TypeSpec != nullptr ? ParseTypeVst(TypeText) : Verse::Vst::TNodePtr<Verse::Vst::Node>();
	if (!TypeVst.IsValid())
	{
		return false;
	}

	TypeSpec->TakeChildAt(1, TypeVst);
	return true;
}

bool SetFunctionReturnTypeVst(Verse::Vst::Node& DeclarationVst, const FString& TypeText)
{
	Verse::Vst::Node* ReturnTypeVst = const_cast<Verse::Vst::Node*>(GetFunctionReturnTypeVst(DeclarationVst));
	const int32 ChildIndex = ReturnTypeVst != nullptr ? IndexInParent(*ReturnTypeVst) : INDEX_NONE;
	const Verse::Vst::TNodePtr<Verse::Vst::Node> TypeVst = ChildIndex != INDEX_NONE ? ParseTypeVst(TypeText) : Verse::Vst::TNodePtr<Verse::Vst::Node>();
	if (!TypeVst.IsValid())
	{
		return false;
	}

	ReturnTypeVst->AccessParent()->TakeChildAt(ChildIndex, TypeVst);
	return true;
}

const Verse::Vst::Node* ParseBodyProbeVst(const FString& BodyText, uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>& OutSnippet)
{
	TArray<FString> Lines;
	BodyText.Replace(TEXT("\r\n"), TEXT("\n")).ParseIntoArray(Lines, TEXT("\n"), false);
	FString Indented;
	for (const FString& Line : Lines)
	{
		Indented += Line.TrimEnd().IsEmpty() ? TEXT("\n") : TEXT("    ") + Line.TrimEnd() + TEXT("\n");
	}

	const Verse::Vst::Node* Probe = ParseProbeDeclaration(
		Indented.TrimStartAndEnd().IsEmpty() ? FString(TEXT("F():void = {}")) : TEXT("F():void =\n") + Indented, OutSnippet);
	return Probe != nullptr && GetFunctionBodyVst(*Probe) != nullptr ? Probe : nullptr;
}

Verse::Vst::TNodePtr<Verse::Vst::Node> MakeFunctionWithBodyVst(const Verse::Vst::Node& DeclarationVst, const FString& BodyText)
{
	if (GetFunctionBodyVst(DeclarationVst) == nullptr)
	{
		return Verse::Vst::TNodePtr<Verse::Vst::Node>();
	}

	uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet;
	const Verse::Vst::Node* Probe = ParseBodyProbeVst(BodyText, Snippet);
	if (Probe == nullptr)
	{
		return Verse::Vst::TNodePtr<Verse::Vst::Node>();
	}

	// The printer puts the body on an indented next line only when the header carries newlines after it, so the
	// declaration's header moves into the probe with the probe header's count: a block for statements, inline for `{}`.
	const Verse::Vst::TNodeRef<Verse::Vst::Node> Rewritten = Probe->CloneNode();
	const Verse::Vst::TNodeRef<Verse::Vst::Node> Header = DeclarationVst.GetChildren()[0]->CloneNode();
	Header->SetNumNewLinesAfter(Probe->GetChildren()[0]->NumNewLinesAfter());
	Rewritten->TakeChildAt(0, Verse::Vst::TNodePtr<Verse::Vst::Node>(Header));
	return Rewritten;
}

static Verse::Vst::Node* FindFirstIdentifierVst(Verse::Vst::Node& Node)
{
	if (Node.GetElementType() == Verse::Vst::NodeType::Identifier)
	{
		return &Node;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (Verse::Vst::Node* Found = FindFirstIdentifierVst(*Child))
		{
			return Found;
		}
	}

	return nullptr;
}

static void RenameIdentifierReferencesVst(Verse::Vst::Node& Node, const FString& OldName, const FString& NewName)
{
	using Op = Verse::Vst::PrePostCall::Op;

	if (Node.GetElementType() == Verse::Vst::NodeType::Identifier
		&& Node.GetTag<Op>() != Op::DotIdentifier
		&& ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText()).Equals(OldName, ESearchCase::CaseSensitive))
	{
		Node.As<Verse::Vst::Identifier>()._OriginalCode = FULangConversionUtils::FStringToULangStr(NewName);
	}

	// The left of a `:=` defines a name of its own - a local, an archetype's field, a named argument - so only
	// the value on its right can use the parameter.
	const bool bIsDefinition = Node.GetElementType() == Verse::Vst::NodeType::Definition && Node.GetChildCount() == 2;
	for (int32 Index = bIsDefinition ? 1 : 0; Index < Node.GetChildCount(); ++Index)
	{
		RenameIdentifierReferencesVst(*Node.GetChildren()[Index], OldName, NewName);
	}
}

bool RenameFunctionParameterVst(Verse::Vst::Node& DeclarationVst, int32 Index, const FString& NewName)
{
	TArray<const Verse::Vst::Node*> ParameterVsts;
	GetFunctionParameterVsts(DeclarationVst, ParameterVsts);
	if (!ParameterVsts.IsValidIndex(Index))
	{
		return false;
	}

	// The declaration is the caller's own clone, so writing through the parser's const view is safe.
	Verse::Vst::Node* ParameterVst = const_cast<Verse::Vst::Node*>(ParameterVsts[Index]);
	Verse::Vst::Node* TypeSpec = ParameterVst->GetElementType() == Verse::Vst::NodeType::Definition && ParameterVst->GetChildCount() == 2
		? &*ParameterVst->GetChildren()[0]
		: ParameterVst;
	Verse::Vst::Node* NameVst = TypeSpec->GetElementType() == Verse::Vst::NodeType::TypeSpec && TypeSpec->GetChildCount() >= 2
		? FindFirstIdentifierVst(*TypeSpec->GetChildren()[0])
		: nullptr;
	if (NameVst == nullptr)
	{
		return false;
	}

	const FString OldText = ToFString(NameVst->As<Verse::Vst::Identifier>().GetSourceText());
	const bool bIsNamed = OldText.StartsWith(TEXT("?"));
	const FString OldName = bIsNamed ? OldText.RightChop(1) : OldText;
	NameVst->As<Verse::Vst::Identifier>()._OriginalCode = FULangConversionUtils::FStringToULangStr(bIsNamed ? TEXT("?") + NewName : NewName);
	if (Verse::Vst::Node* Body = const_cast<Verse::Vst::Node*>(GetFunctionBodyVst(DeclarationVst)))
	{
		RenameIdentifierReferencesVst(*Body, OldName, NewName);
	}

	return true;
}

FString GetFunctionBodyText(const Verse::Vst::Node& DeclarationVst)
{
	if (GetFunctionBodyVst(DeclarationVst) == nullptr)
	{
		return FString();
	}

	const Verse::Vst::Node& Body = *DeclarationVst.GetChildren()[1];
	if (Body.GetElementType() != Verse::Vst::NodeType::Clause)
	{
		return ToFString(Verse::PrettyPrintVstWithIndent(Body.GetSharedSelf())).TrimStartAndEnd();
	}

	TArray<FString> Statements;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Statement : Body.GetChildren())
	{
		Statements.Add(ToFString(Verse::PrettyPrintVstWithIndent(Statement)).TrimStartAndEnd());
	}

	return FString::Join(Statements, TEXT("\n"));
}

FString StripIndentation(const FString& Text)
{
	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines, /*bCullEmpty*/ true);
	for (FString& Line : Lines)
	{
		Line.TrimStartAndEndInline();
	}
	return FString::Join(Lines, TEXT("\n"));
}

FString DedentContinuationLines(const FString& Text, int32 Column)
{
	if (Column <= 0 || !Text.Contains(TEXT("\n")))
	{
		return Text;
	}

	TArray<FString> Lines;
	Text.ParseIntoArray(Lines, TEXT("\n"), /*bCullEmpty*/ false);
	for (int32 Index = 1; Index < Lines.Num(); ++Index)
	{
		int32 Leading = 0;
		while (Leading < Lines[Index].Len() && Leading < Column && Lines[Index][Leading] == TEXT(' '))
		{
			++Leading;
		}
		Lines[Index].RightChopInline(Leading);
	}

	return FString::Join(Lines, TEXT("\n"));
}

bool IsBlockClauseVst(const Verse::Vst::Node& Node)
{
	if (Node.GetElementType() != Verse::Vst::NodeType::Macro || Node.GetChildCount() != 2)
	{
		return false;
	}

	const Verse::Vst::Node& MacroName = *Node.GetChildren()[0];
	return MacroName.GetElementType() == Verse::Vst::NodeType::Identifier
		&& MacroName.As<Verse::Vst::Identifier>()._OriginalCode == uLang::GetReservedSymbol(uLang::EReservedSymbol::Block)
		&& Node.GetChildren()[1]->GetElementType() == Verse::Vst::NodeType::Clause;
}

FString GetBlockClauseBodyText(const Verse::Vst::Node& BlockClauseVst)
{
	TArray<FString> Statements;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Statement : BlockClauseVst.GetChildren()[1]->GetChildren())
	{
		// The printer indents nested lines by the statement's zero-based column rounded down to blocks of four, plus the nesting.
		Statements.Add(DedentContinuationLines(ToFString(Verse::PrettyPrintVstWithIndent(Statement)).TrimStartAndEnd(), (Statement->Whence().BeginColumn() / 4) * 4));
	}

	return FString::Join(Statements, TEXT("\n"));
}

Verse::Vst::TNodePtr<Verse::Vst::Node> MakeBlockClauseVst(const FString& BodyText)
{
	TArray<FString> Lines;
	BodyText.Replace(TEXT("\r\n"), TEXT("\n")).ParseIntoArray(Lines, TEXT("\n"), false);
	FString Indented;
	for (const FString& Line : Lines)
	{
		Indented += Line.TrimEnd().IsEmpty() ? TEXT("\n") : TEXT("    ") + Line.TrimEnd() + TEXT("\n");
	}

	const FString BlockName = GetReservedSymbolText(uLang::EReservedSymbol::Block);
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = ParseVerseText(
		Indented.TrimStartAndEnd().IsEmpty() ? BlockName + TEXT(" {}") : BlockName + TEXT(":\n") + Indented);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? GetPayloadVst(*(*Snippet)) : nullptr;
	if (Payload == nullptr || !IsBlockClauseVst(*Payload))
	{
		UE_LOGF(LogVerseCodeModel, Log, "The text does not parse as the statements of a block clause:\n%ls", *BodyText);
		return Verse::Vst::TNodePtr<Verse::Vst::Node>();
	}

	return Payload->CloneNode();
}

TOptional<FString> MakeBlockClauseBodyText(const FString& BodyText)
{
	const Verse::Vst::TNodePtr<Verse::Vst::Node> Parsed = MakeBlockClauseVst(BodyText);
	if (!Parsed.IsValid())
	{
		return TOptional<FString>();
	}

	// The print is what every later write parses, so it has to read back as what was just read.
	FString Printed = GetBlockClauseBodyText(*Parsed);
	const Verse::Vst::TNodePtr<Verse::Vst::Node> ReadBack = MakeBlockClauseVst(Printed);
	if (!ReadBack.IsValid()
		|| ReadBack->GetChildren()[1]->GetChildCount() != Parsed->GetChildren()[1]->GetChildCount()
		|| GetBlockClauseBodyText(*ReadBack) != Printed)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The body of a block clause does not print back as the statements it was read as:\n%ls", *BodyText);
		return TOptional<FString>();
	}

	return Printed;
}

void CollectBlockClauses(const uLang::CClass& Class, TArray<const uLang::CExprCodeBlock*>& OutBlockClauses)
{
	const uLang::CExprClassDefinition* ClassAst = Class.GetAstNode();
	if (ClassAst == nullptr)
	{
		return;
	}

	for (const uLang::TSRef<uLang::CExpressionBase>& Member : ClassAst->Members())
	{
		// The analyzer replaces the `block` macro by its code block and keeps the macro as the syntax it maps to.
		const Verse::Vst::Node* MemberVst = Member->GetMappedVstNode();
		if (Member->GetNodeType() == uLang::EAstNodeType::Flow_CodeBlock && MemberVst != nullptr && IsBlockClauseVst(*MemberVst))
		{
			OutBlockClauses.Add(static_cast<const uLang::CExprCodeBlock*>(&*Member));
		}
	}
}

static void CollectAppendedSpecifiers(const Verse::Vst::Node& Node, TArray<FString>& OutSpecifiers)
{
	if (Node.GetElementType() == Verse::Vst::NodeType::Clause
		&& Node.As<Verse::Vst::Clause>().GetForm() == Verse::Vst::Clause::EForm::IsAppendAttributeHolder)
	{
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Specifier : Node.GetChildren())
		{
			OutSpecifiers.Add(Specifier->GetElementType() == Verse::Vst::NodeType::Identifier
				? ToFString(Specifier->As<Verse::Vst::Identifier>().GetSourceText())
				: ToFString(Verse::PrettyPrintVst(Specifier)).TrimStartAndEnd());
		}

		return;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		CollectAppendedSpecifiers(*Child, OutSpecifiers);
	}
}

void GetFunctionCallSpecifiers(const Verse::Vst::Node& DeclarationVst, TArray<FString>& OutSpecifiers)
{
	const Verse::Vst::Node* Call = GetFunctionCallVst(DeclarationVst);
	if (Call != nullptr && Call->GetAux().IsValid())
	{
		CollectAppendedSpecifiers(*Call->GetAux(), OutSpecifiers);
	}
}

static void CollectIdentifierTexts(const Verse::Vst::Node& Node, TArray<FString>& OutTexts)
{
	if (Node.GetElementType() == Verse::Vst::NodeType::Identifier)
	{
		OutTexts.Add(ToFString(Node.As<Verse::Vst::Identifier>()._OriginalCode));
		return;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		CollectIdentifierTexts(*Child, OutTexts);
	}
}

void GetFunctionNameSpecifiers(const Verse::Vst::Node& DeclarationVst, TArray<FString>& OutSpecifiers)
{
	const Verse::Vst::Node* NameVst = GetFunctionNameVst(DeclarationVst);
	if (NameVst != nullptr && NameVst->GetAux().IsValid())
	{
		CollectIdentifierTexts(*NameVst->GetAux(), OutSpecifiers);
	}
}

void CollectModeledFunctions(const uLang::CLogicalScope& Scope, TArray<const uLang::CFunction*>& OutFunctions)
{
	for (const uLang::TSRef<uLang::CDefinition>& Definition : Scope.GetDefinitions())
	{
		const uLang::CFunction* Function = Definition->AsNullable<uLang::CFunction>();
		if (Function == nullptr
			|| Function->IsCoercion()
			|| Function->_bIsAccessorOfSomeClassVar
			|| Function->_ExtensionFieldAccessorKind != uLang::EExtensionFieldAccessorKind::Function)
		{
			continue;
		}

		const uLang::CExprFunctionDefinition* FunctionAst = Function->GetAstNode();
		const Verse::Vst::Node* FunctionVst = FunctionAst != nullptr ? FunctionAst->GetMappedVstNode() : nullptr;
		if (FunctionVst == nullptr || GetFunctionCallVst(*FunctionVst) == nullptr)
		{
			continue;
		}

		OutFunctions.Add(Function);
	}
}

FString GetFunctionSignature(const uLang::CFunction& Function)
{
	const uLang::CFunctionType* Type = Function._Signature.GetFunctionType();
	if (Type == nullptr)
	{
		return FString();
	}

	uLang::CUTF8StringBuilder Builder;
	Builder.Append('(');
	Builder.Append(Type->GetParamsType().AsParamsCode(uLang::ETypeSyntaxPrecedence::Min, uLang::ETypeStringFlag::Simple).AsCString());
	Type->BuildTypeVariableCode(Builder, uLang::ETypeStringFlag::Simple);
	Builder.Append(')');
	return ToFString(Builder.MoveToString());
}

bool IsReachableByName(const uLang::CScope& FromScope, const uLang::CScope& TargetScope)
{
	// Nested in a class or a function, where a module path cannot qualify it: the simple name is the only
	// spelling there is, so report it reachable and leave the declaration as it would have been.
	if (!TargetScope.IsModuleOrSnippet())
	{
		return true;
	}

	const uLang::CModule* TargetModule = TargetScope.GetModule();
	if (TargetModule == nullptr)
	{
		return true;
	}

	for (const uLang::CScope* Scope = &FromScope; Scope != nullptr; Scope = Scope->GetParentScope())
	{
		if (Scope->GetModule() == TargetModule)
		{
			return true;
		}

		for (const uLang::CLogicalScope* UsingScope : Scope->GetUsingScopes())
		{
			if (UsingScope == TargetModule)
			{
				return true;
			}
		}
	}

	return false;
}

FString EscapeStringText(const FString& Value)
{
	const uLang::CUTF8String Utf8Value = FULangConversionUtils::FStringToULangStr(Value);
	return ToFString(uLang::VerseStringEscaping::EscapeString(Utf8Value.ToStringView()));
}

static bool ContinuesIdentifier(TCHAR Char)
{
	return FChar::IsAlnum(Char) || Char == TEXT('_');
}

bool ContainsIdentifier(const FString& Text, const FString& Name)
{
	if (Name.IsEmpty())
	{
		return false;
	}

	// Trap: FString::Find clamps a start past the last character back onto it, so a search resumed at the end of the text
	// would find a one-letter name there again.
	for (int32 Index = Text.Find(Name, ESearchCase::CaseSensitive); Index != INDEX_NONE; Index = Index + Name.Len() < Text.Len() ? Text.Find(Name, ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + Name.Len()) : INDEX_NONE)
	{
		const int32 End = Index + Name.Len();
		if ((Index == 0 || !ContinuesIdentifier(Text[Index - 1])) && (End == Text.Len() || !ContinuesIdentifier(Text[End])))
		{
			return true;
		}
	}

	return false;
}

TOptional<FString> RenameFunctionDeclarationText(const FString& DeclarationText, const FString& NewName)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = ParseVerseText(DeclarationText);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? GetFilePayloadVst(*(*Snippet)) : nullptr;
	if (Payload == nullptr || !IsFunctionDeclarationVst(*Payload))
	{
		return TOptional<FString>();
	}

	const Verse::Vst::TNodeRef<Verse::Vst::Node> Renamed = Payload->CloneNode();
	GetMutableFunctionNameVst(*Renamed)->As<Verse::Vst::Identifier>()._OriginalCode = FULangConversionUtils::FStringToULangStr(NewName);
	return ToFString(Verse::PrettyPrintVstWithIndent(Renamed)).TrimStartAndEnd();
}

bool ReplaceIdentifier(FString& Text, const FString& OldName, const FString& NewName)
{
	if (OldName.IsEmpty() || OldName == NewName)
	{
		return false;
	}

	bool bReplaced = false;
	FString Result;
	int32 Start = 0;
	// Trap: FString::Find clamps a start past the last character back onto it, so a search resumed at the end of the text
	// would find a one-letter name there again.
	for (int32 Index = Text.Find(OldName, ESearchCase::CaseSensitive, ESearchDir::FromStart, Start);
		Index != INDEX_NONE;
		Index = Start < Text.Len() ? Text.Find(OldName, ESearchCase::CaseSensitive, ESearchDir::FromStart, Start) : INDEX_NONE)
	{
		const int32 End = Index + OldName.Len();
		const bool bBounded = (Index == 0 || !ContinuesIdentifier(Text[Index - 1])) && (End == Text.Len() || !ContinuesIdentifier(Text[End]));
		Result.Append(*Text + Start, (bBounded ? Index : End) - Start);
		if (bBounded)
		{
			Result.Append(NewName);
			bReplaced = true;
		}
		Start = End;
	}

	if (bReplaced)
	{
		Result.Append(*Text + Start, Text.Len() - Start);
		Text = MoveTemp(Result);
	}

	return bReplaced;
}

FVerseCodeModelAccessCheck CheckHoldAccess(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ContextVersePath, const FVerseCodeModelType& Type)
{
	if (Type.GetTerminalKind() == EVerseCodeModelTypeKind::Named)
	{
		return CodeModel.Validation().CanRead(ContextVersePath, Type.GetVersePath());
	}

	FVerseCodeModelAccessCheck Allowed;
	Allowed.bAllowed = true;
	return Allowed;
}

FVerseCodeModelAccessCheck CheckHoldAccess(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ContextVersePath, const FVerseCodeModelValue& Value)
{
	// What the declaration names is read; what the value instantiates is constructed, below. Construction implies
	// reading, so a value whose declared type is its own class is checked once.
	const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Value);
	if (Archetype == nullptr || Value.GetDeclaredType().GetKind() != EVerseCodeModelTypeKind::Named || Value.GetDeclaredType().GetVersePath() != Archetype->GetTypeVersePath())
	{
		const FVerseCodeModelAccessCheck Check = CheckHoldAccess(CodeModel, ContextVersePath, Value.GetDeclaredType());
		if (!Check.bAllowed)
		{
			return Check;
		}
	}

	if (Archetype != nullptr)
	{
		const FVerseCodeModelAccessCheck Check = CodeModel.Validation().CanConstruct(ContextVersePath, Archetype->GetTypeVersePath());
		if (!Check.bAllowed)
		{
			return Check;
		}
	}
	else if (const FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(&Value))
	{
		// Named, not constructed: an enumerator through its enumeration, a class as itself.
		const UE::Core::FVersePath& Referenced = Reference->GetReferencedVersePath();
		const FVerseCodeModelAccessCheck Check = CodeModel.Validation().CanRead(ContextVersePath,
			CodeModel.Query().GetVersePathKind(Referenced) == EVersePathKind::Enumerator ? GetVersePathParent(Referenced) : Referenced);
		if (!Check.bAllowed)
		{
			return Check;
		}
	}
	else if (const FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Value))
	{
		// What AddElement instantiates, which an empty array still names.
		const FVerseCodeModelAccessCheck Check = CheckHoldAccess(CodeModel, ContextVersePath, Array->GetDefaultElement());
		if (!Check.bAllowed)
		{
			return Check;
		}
	}
	else if (const FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Value))
	{
		// What AddEntry instantiates, which an empty map still names.
		const FVerseCodeModelAccessCheck Check = CheckHoldAccess(CodeModel, ContextVersePath, Map->GetDefaultEntry());
		if (!Check.bAllowed)
		{
			return Check;
		}
	}
	else if (const FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Value))
	{
		// What Set instantiates, which an unset option still names.
		const FVerseCodeModelAccessCheck Check = CheckHoldAccess(CodeModel, ContextVersePath, Option->GetDefaultValue());
		if (!Check.bAllowed)
		{
			return Check;
		}
	}

	if (const FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(&Value))
	{
		// An archetype's unmodified members keep the defaults its class declares, which this class does not write.
		const bool bOnlyModified = Value.IsA<FVerseCodeModelArchetypeValue>();
		for (int32 Index = 0; Index < Composite->GetElementNum(); ++Index)
		{
			const TSharedPtr<const FVerseCodeModelValue> Element = Composite->GetElementValue(Index).Pin();
			if (Element.IsValid() && (!bOnlyModified || Element->IsModified()))
			{
				const FVerseCodeModelAccessCheck Check = CheckHoldAccess(CodeModel, ContextVersePath, *Element);
				if (!Check.bAllowed)
				{
					return Check;
				}
			}
		}
	}

	FVerseCodeModelAccessCheck Allowed;
	Allowed.bAllowed = true;
	return Allowed;
}

} // namespace UE::VerseCodeModel::Private
