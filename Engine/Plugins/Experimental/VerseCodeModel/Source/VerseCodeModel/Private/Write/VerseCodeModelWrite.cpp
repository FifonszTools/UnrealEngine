// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Write/VerseCodeModelWrite.h"

#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelProgramReader.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Read/VerseCodeModelExtractBody.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Read/VerseCodeModelExtract.h"
#include "Templates/SharedPointer.h"
#include "ULangUEUtils.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRefusal.h"
#include "VerseCodeModelRenames.h"
#include "Write/VerseCodeModelSourceText.h"
#include "Write/VerseCodeModelWritePrettyPrinterFixUp.h"
#include "Write/VerseCodeModelWriteSplice.h"

#include "uLang/Parser/ReservedSymbols.h"
#include "uLang/Semantics/DataDefinition.h"
#include "uLang/Semantics/Definition.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticScope.h"
#include "uLang/Semantics/SemanticTypes.h"
#include "uLang/Syntax/VstNode.h"
#include "uLang/Syntax/VstPrint.h"
#include "uLang/Syntax/vsyntax_types.h"

namespace UE::VerseCodeModel
{

/** How Verse spells a tuple type, `tuple(a, b)`: an intrinsic, not a definition a path names. */
static const TCHAR* const TupleTypeName = TEXT("tuple");

enum class EPendingSignChange : uint8
{
	None,
	AddNegation,
	RemoveNegation
};

/**
 * Where a write goes: a node of the snippet the write was collected against. The writer that splices the snippet's
 * text takes the node itself; the one that edits a clone follows the path of child indices to its copy there, made
 * only then because making one searches the snippet from its root.
 */
struct FPendingPath
{
	const Verse::Vst::Node* Node = nullptr;
};

/** The copy in Clone of the node Path names in the snippet Clone was cloned from; null when it has none. */
static Verse::Vst::TNodePtr<Verse::Vst::Node> FindInClone(const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone, const FPendingPath& Path)
{
	const Verse::Vst::Snippet* Root = Path.Node != nullptr ? Path.Node->FindSnippet() : nullptr;
	Verse::SPathToNode Indices;
	if (Root == nullptr
		|| !Verse::GeneratePathToNode(Path.Node->GetSharedSelf(), Verse::Vst::TNodeRef<Verse::Vst::Snippet>::MakeSharedFromThis(Root), Indices))
	{
		return nullptr;
	}

	return Verse::GetNodeFromPath(Clone, Indices);
}

struct FPendingAtomPatch
{
	FPendingPath Path;
	FString Text;
	EPendingSignChange SignChange = EPendingSignChange::None;
};

struct FPendingArchetypeArgumentInsert
{
	FPendingPath ArchetypePath;
	FString NameText;
	Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode;
};

struct FPendingArrayElementInsert
{
	FPendingPath ArrayPath;
	Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode;
};

struct FPendingNodeReplacement
{
	FPendingPath NodePath;
	Verse::Vst::TNodePtr<Verse::Vst::Node> Node;

	/** For a node that has to end its line whatever the node it replaces did: a block clause taking the place of one written in braces. */
	bool bOnItsOwnLine = false;

	/** For the node of a specifier written with a module list, whose locus may or may not take in its angle brackets: in the text, what is between them is replaced. */
	bool bIsSpecifier = false;

	/** For a node that brings its own comments and takes none from the node it replaces: a block clause, which may be another one than its place had. */
	bool bWithComments = false;
};

struct FPendingFieldValueInsert
{
	FPendingPath TypeSpecPath;
	FString NameText;
	Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode;
};

/** What a write needs to know about the file it is going into regarding `using` clauses. */
/**
 * What the text is written for: a source file, which reaches names through its scope and `using`s and leaves out what
 * the program declares as a default; or a declaration a host embeds where every name is in scope, whose text must not
 * depend on whether a program is there to compare against.
 */
enum class EWriteForm : uint8
{
	SourceFile,
	HostedDeclaration
};

struct FWriteContext
{
	EWriteForm Form = EWriteForm::SourceFile;

	UE::Core::FVersePath ClassVersePath;

	const uLang::CScope* FromScope = nullptr;

	/**
	 * Module paths the names written below need in scope, each of which becomes a `using`.
	 *
	 * Spelled as the compiler spells them, not as FVersePath: FVersePath lowercases the domain, and
	 * `using { /verse.org/... }` does not compile.
	 */
	TArray<FString> RequiredUsings;

	/** The model of the class being written: it holds what a class no build has seen declares. */
	const FVerseCodeModel* CodeModel = nullptr;
};

/** One `@attribute` of a declaration written whole. */
struct FPendingAttributeText
{
	FString NameText;

	/** `@name("argument")`. Unused with ArgumentsNode. */
	TOptional<FString> Argument;

	/** `name{...}`, which spells the name itself; null for the other forms. */
	Verse::Vst::TNodePtr<Verse::Vst::Node> ArgumentsNode;
};

struct FPendingFieldDeclarationInsert
{
	FPendingPath ClassMacroPath;

	/** Appended to the file's top level, where a folder module's own declarations sit, rather than into the macro at ClassMacroPath. */
	bool bIntoSnippet = false;

	FString NameText;
	Verse::Vst::TNodePtr<Verse::Vst::Node> TypeNode;

	/** Null for a declaration with no initializer, which is written as its type alone. */
	Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode;

	/** The access level to declare it with. Unused for an override, which takes <override> alone. */
	FString SpecifierText;

	/** Whether the name takes <localizes>, which a declaration of type message has to. */
	bool bLocalizes = false;

	/** Whether the name takes <final>, after its access level or <override>. */
	bool bFinal = false;

	EVerseCodeModelMemberOrigin Origin = EVerseCodeModelMemberOrigin::Declared;

	EVerseCodeModelFieldStorage Storage = EVerseCodeModelFieldStorage::Value;

	/** The level a var's `var` states; empty for one that states none. */
	FString VarSpecifierText;

	TArray<FPendingAttributeText> Attributes;
};

/** A declaration built elsewhere, appended whole to the class body: a function's, which the model holds as text. */
struct FPendingDeclarationNodeInsert
{
	FPendingPath ClassMacroPath;

	/** See FPendingFieldDeclarationInsert::bIntoSnippet. */
	bool bIntoSnippet = false;

	Verse::Vst::TNodePtr<Verse::Vst::Node> Node;
};

/**
 * Every change to a class's super list, in one op.
 *
 * One op rather than one per name because they all land in the same clause, whose existence is itself in
 * play: it may have to be created for the first super, and taken away again when the last one goes.
 */
struct FPendingSupertypeWrite
{
	FPendingPath ClassMacroPath;
	TArray<FString> NamesToAdd;
};

/** Only ever an addition: changing a specifier already in the source is a patch of its identifier. */
struct FPendingAccessSpecifierInsert
{
	FPendingPath NamePath;
	FString SpecifierText;
};

struct FPendingAttributeInsert
{
	FPendingPath DeclarationPath;
	FString NameText;

	/** `name{...}` for an attribute added with arguments; null for a bare `@name`, which NameText spells. */
	Verse::Vst::TNodePtr<Verse::Vst::Node> ArgumentsNode;

	/** A member's `@name("argument")`. Unused with ArgumentsNode. */
	TOptional<FString> Argument;
};

struct FPendingStorageChange
{
	FPendingPath NodePath;
	EVerseCodeModelFieldStorage Storage = EVerseCodeModelFieldStorage::Value;

	/** The level the new `var` states; empty for one that states none, and for a var made a value. */
	FString VarSpecifierText;
};

struct FPendingWrites
{
	TArray<FPendingAtomPatch> AtomPatches;
	TArray<FPendingSupertypeWrite> SupertypeWrites;
	TArray<FPendingAccessSpecifierInsert> AccessSpecifierInserts;
	TArray<FPendingAttributeInsert> AttributeInserts;
	TArray<FPendingStorageChange> StorageChanges;
	TArray<FPendingArchetypeArgumentInsert> ArchetypeArgumentInserts;
	TArray<FPendingArrayElementInsert> ArrayElementInserts;
	TArray<FPendingFieldValueInsert> FieldValueInserts;
	TArray<FPendingFieldDeclarationInsert> FieldDeclarationInserts;
	TArray<FPendingDeclarationNodeInsert> DeclarationNodeInserts;
	TArray<FPendingNodeReplacement> NodeReplacements;
	TArray<FPendingPath> Removals;

	/** Definitions of kept declarations losing `= value`, each left as its type spec; applied by node, like Removals. */
	TArray<FPendingPath> InitializerRemovals;
};

static FString GetReference(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const UE::Core::FVersePath& TargetVersePath);

static void AppendAttributeNodes(Verse::Vst::Node& DeclarationNode, TConstArrayView<FPendingAttributeText> Attributes);

static void AppendAccessSpecifierNode(Verse::Vst::Node& NameNode, const FString& AccessText);

/** The level the field's `var` states, as the declaration spells it; empty for a field that is not a var or states none. */
static FString GetVarSpecifierText(const FVerseCodeModelField& Field)
{
	return Field.GetStorage() == EVerseCodeModelFieldStorage::Var && Field.GetVarAccess().IsExplicit() ? Field.GetVarAccess().ToText() : FString();
}

static const uLang::CExpressionBase* GetFieldValueAst(
	const FVerseCodeModelProgramReader& Reader,
	const UE::Core::FVersePath& FieldVersePath)
{
	const uLang::CDataDefinition* Field = Reader.ResolveField(FieldVersePath);
	const uLang::CExprDefinition* FieldAst = Field != nullptr ? Field->GetAstNode() : nullptr;
	const uLang::CExpressionBase* Value = FieldAst != nullptr ? FieldAst->Value().Get() : nullptr;
	if (Value == nullptr)
	{
		return nullptr;
	}

	return &Private::GetAuthoredValueExpression(*Value);
}

static const Verse::Vst::Node* GetFieldVst(
	const FVerseCodeModelProgramReader& Reader,
	const UE::Core::FVersePath& FieldVersePath)
{
	const uLang::CDataDefinition* Field = Reader.ResolveField(FieldVersePath);
	const uLang::CExprDefinition* FieldAst = Field != nullptr ? Field->GetAstNode() : nullptr;
	return FieldAst != nullptr ? FieldAst->GetMappedVstNode() : nullptr;
}

static const Verse::Vst::Node* GetFunctionVst(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelFunction& ModelFunction)
{
	const uLang::CFunction* Function = Reader.ResolveFunction(ModelFunction.GetSourceVersePath(), ModelFunction.GetSignature());
	const uLang::CExprFunctionDefinition* FunctionAst = Function != nullptr ? Function->GetAstNode() : nullptr;
	return FunctionAst != nullptr ? FunctionAst->GetMappedVstNode() : nullptr;
}

// A declaration wraps its name in whatever spells the rest of it - `var`, the type, the initializer - and
// each of those wrappers holds what it qualifies as its first child.
const Verse::Vst::Node* FWriter::GetDeclaredNameVst(const Verse::Vst::Node& DeclarationVst)
{
	const Verse::Vst::Node* Node = &DeclarationVst;
	while (Node->GetElementType() == Verse::Vst::NodeType::Definition
		|| Node->GetElementType() == Verse::Vst::NodeType::TypeSpec
		|| Node->GetElementType() == Verse::Vst::NodeType::Mutation)
	{
		if (Node->GetChildCount() == 0)
		{
			return nullptr;
		}

		Node = &*Node->GetChildren()[0];
	}

	return Node->GetElementType() == Verse::Vst::NodeType::Identifier ? Node : nullptr;
}

const Verse::Vst::Node* FWriter::GetDeclaredTypeSpecVst(const Verse::Vst::Node& DeclarationVst)
{
	const Verse::Vst::Node* Node = &DeclarationVst;
	while (Node->GetElementType() == Verse::Vst::NodeType::Definition
		|| Node->GetElementType() == Verse::Vst::NodeType::Mutation)
	{
		if (Node->GetChildCount() == 0)
		{
			return nullptr;
		}

		Node = &*Node->GetChildren()[0];
	}

	return Node->GetElementType() == Verse::Vst::NodeType::TypeSpec && Node->GetChildCount() >= 2
		? Node
		: nullptr;
}

// A negated literal is a BinaryOpAddSub with no left operand wrapping the magnitude, so the sign
// lives in the parent rather than in the literal's own text.
static bool IsNegatedLiteral(const Verse::Vst::Node& LiteralNode)
{
	const Verse::Vst::Node* Parent = LiteralNode.GetParent();
	if (Parent == nullptr || Parent->GetElementType() != Verse::Vst::NodeType::BinaryOpAddSub)
	{
		return false;
	}

	const Verse::Vst::NodeArray& Siblings = Parent->GetChildren();
	return Siblings.Num() == 2
		&& Siblings[0]->GetElementType() == Verse::Vst::NodeType::Operator
		&& Siblings[0]->As<Verse::Vst::Operator>().GetSourceText() == "-";
}

static bool IsNegatedValue(const FVerseCodeModelValue& Value)
{
	if (const FVerseCodeModelIntValue* Int = CastNode<FVerseCodeModelIntValue>(&Value))
	{
		return Int->GetValue() < 0;
	}

	if (const FVerseCodeModelFloatValue* Float = CastNode<FVerseCodeModelFloatValue>(&Value))
	{
		return Float->GetValue() < 0.0;
	}

	if (const FVerseCodeModelRationalValue* Rational = CastNode<FVerseCodeModelRationalValue>(&Value))
	{
		return Rational->GetValue().Numerator < 0;
	}

	return false;
}

/** Says why a value with no Verse text cannot be written, where there is more to say than that it cannot. */
static void LogUnwritableValue(const FVerseCodeModelValue& Value, const FString& DisplayPath)
{
	if (const FVerseCodeModelRationalValue* Rational = CastNode<FVerseCodeModelRationalValue>(&Value))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds %ls, which is no fraction Verse source can spell.", *DisplayPath, *Rational->ToDisplayString());
		return;
	}

	UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds a value that cannot be written to Verse source.", *DisplayPath);
}

static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeValueNode(
	EVerseCodeModelNodeKind Kind,
	const FString& Text,
	const Verse::SLocus& Whence)
{
	const uLang::CUTF8String SourceText = FULangConversionUtils::FStringToULangStr(Text);

	switch (Kind)
	{
	case EVerseCodeModelNodeKind::Logic:
		return Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(SourceText, Whence);

	// A whole number is all a rational's text ever is.
	case EVerseCodeModelNodeKind::Int:
	case EVerseCodeModelNodeKind::Rational:
		return Verse::Vst::TNodeRef<Verse::Vst::IntLiteral>::New(SourceText, Whence);

	case EVerseCodeModelNodeKind::Float:
		return Verse::Vst::TNodeRef<Verse::Vst::FloatLiteral>::New(
			SourceText, Verse::Vst::FloatLiteral::EFormat::Unspecified, Whence);

	case EVerseCodeModelNodeKind::String:
		return Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(Whence, SourceText);

	default:
		return nullptr;
	}
}

static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeSignedValueNode(
	EVerseCodeModelNodeKind Kind,
	const FString& MagnitudeText,
	bool bNegative,
	const Verse::SLocus& Whence)
{
	Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode = MakeValueNode(Kind, MagnitudeText, Whence);
	if (!ValueNode || !bNegative)
	{
		return ValueNode;
	}

	Verse::Vst::TNodeRef<Verse::Vst::BinaryOpAddSub> Negation =
		Verse::Vst::TNodeRef<Verse::Vst::BinaryOpAddSub>::New(Whence);
	Negation->AppendSubOperation(Whence, ValueNode->GetSharedSelf());
	return Negation;
}

/**
 * `N/D or 0` for a rational that is no whole number. The division may fail, so it is no initializer by itself; inside
 * the `or` it is, and the fallback never runs. Null for a value that is no fraction, as a zero denominator.
 */
static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeFractionNode(const FVerseCodeModelRational& Fraction, const Verse::SLocus& Whence)
{
	if (Fraction.Denominator <= 0)
	{
		return nullptr;
	}

	const bool bNegative = Fraction.Numerator < 0;
	const FString NumeratorText = FString::Printf(TEXT("%lld"), Fraction.Numerator);
	const Verse::Vst::TNodePtr<Verse::Vst::Node> Numerator =
		MakeSignedValueNode(EVerseCodeModelNodeKind::Int, bNegative ? NumeratorText.RightChop(1) : NumeratorText, bNegative, Whence);
	const Verse::Vst::TNodePtr<Verse::Vst::Node> Denominator = MakeValueNode(EVerseCodeModelNodeKind::Int, FString::Printf(TEXT("%lld"), Fraction.Denominator), Whence);
	const Verse::Vst::TNodePtr<Verse::Vst::Node> Fallback = MakeValueNode(EVerseCodeModelNodeKind::Int, TEXT("0"), Whence);

	const Verse::Vst::TNodeRef<Verse::Vst::BinaryOpMulDivInfix> Division = Verse::Vst::TNodeRef<Verse::Vst::BinaryOpMulDivInfix>::New(Whence, Numerator.AsRef());
	Division->AppendDivOperation(Whence, Denominator.AsRef());
	return Verse::Vst::TNodeRef<Verse::Vst::BinaryOpLogicalOr>::New(Whence, Division->GetSharedSelf(), Fallback.AsRef());
}

static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeArchetypeValueNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelArchetypeValue& Archetype,
	const FString& DisplayPath,
	const Verse::SLocus& Whence);

static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeArrayValueNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelArrayValue& Array,
	const FString& DisplayPath,
	const Verse::SLocus& Whence);

static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeInsertValueNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelValue& Value,
	const FString& DisplayPath,
	const Verse::SLocus& Whence);

/** `key => value` for the entry at Index: a Lambda whose domain is the key and whose range clause holds the value. */
static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeMapEntryNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelMapValue& Map,
	int32 Index,
	const FString& DisplayPath,
	const Verse::SLocus& Whence)
{
	const Verse::Vst::TNodePtr<Verse::Vst::Node> KeyNode = MakeInsertValueNode(Reader, WriteContext, *Map.GetEntryKey(Index).Pin(), DisplayPath + TEXT(".Key"), Whence);
	const Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode = MakeInsertValueNode(Reader, WriteContext, *Map.GetEntryValue(Index).Pin(), DisplayPath + TEXT(".Value"), Whence);
	if (!KeyNode || !ValueNode)
	{
		return nullptr;
	}

	return Verse::Vst::TNodeRef<Verse::Vst::Lambda>::New(
		Whence,
		KeyNode.AsRef(),
		Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(ValueNode.AsRef(), Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline));
}

static FString GetReference(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const UE::Core::FVersePath& TargetVersePath);

static FString GetTerminalTypeText(const FVerseCodeModelProgramReader& Reader, FWriteContext& WriteContext, const FVerseCodeModelType& Type);

/**
 * The text an expression value spells, parsed alone into a syntax node of its own. A named constant the model knows the
 * path of is spelled through the writer's reachability rules, with the `using` the file then needs; any other
 * expression as it spells itself, its names as the scope it was read from wrote them. Null, with the reason logged, for
 * text the parser refuses.
 */
static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeExpressionValueNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelExpressionValue& Value,
	const FString& DisplayPath)
{
	const UE::Core::FVersePath NamedVersePath = Value.GetNamedDefinitionVersePath();
	const FString Text = NamedVersePath.IsValid() ? GetReference(Reader, WriteContext, NamedVersePath) : Value.ToDisplayString();
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Snippet = Private::ParseVerseText(Text);
	const Verse::Vst::Node* Payload = Snippet.IsSet() ? Private::GetPayloadVst(*(*Snippet)) : nullptr;
	if (Payload == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds '%ls', which does not parse as one expression.", *DisplayPath, *Text);
		return nullptr;
	}

	return Verse::Vst::TNodePtr<Verse::Vst::Node>(Payload->CloneNode());
}

// The write context is carried down every one of these because a value names its own class - an
// archetype prints as `some_class{...}` - so a value, not just a declaration, can be what obliges the
// file to gain a `using`.
static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeInsertValueNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelValue& Value,
	const FString& DisplayPath,
	const Verse::SLocus& Whence)
{
	if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Value))
	{
		return MakeArchetypeValueNode(Reader, WriteContext, *Archetype, DisplayPath, Whence);
	}

	if (const FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Value))
	{
		return MakeArrayValueNode(Reader, WriteContext, *Array, DisplayPath, Whence);
	}

	if (const FVerseCodeModelChar8Value* Char8 = CastNode<FVerseCodeModelChar8Value>(&Value))
	{
		return Private::MakeChar8LiteralNode(Char8->GetValue(), Whence);
	}

	if (const FVerseCodeModelChar32Value* Char32 = CastNode<FVerseCodeModelChar32Value>(&Value))
	{
		if (!FVerseCodeModelChar32Value::IsUnicodeScalar(Char32->GetValue()))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds 0x%X, which is no Unicode scalar value a char32 can be written as.", *DisplayPath, Char32->GetValue());
			return nullptr;
		}

		return Private::MakeChar32LiteralNode(Char32->GetValue(), Whence);
	}

	if (const FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Value))
	{
		const Verse::Vst::TNodeRef<Verse::Vst::Clause> Entries = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
		for (int32 Index = 0; Index < Map->GetElementNum(); ++Index)
		{
			const Verse::Vst::TNodePtr<Verse::Vst::Node> EntryNode = MakeMapEntryNode(Reader, WriteContext, *Map, Index, FString::Printf(TEXT("%s[%d]"), *DisplayPath, Index), Whence);
			if (!EntryNode)
			{
				return nullptr;
			}

			Entries->AppendChild(EntryNode.AsRef());
		}

		return Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
			Whence,
			Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
				FULangConversionUtils::FStringToULangStr(Private::GetReservedSymbolText(uLang::EReservedSymbol::Map)), Whence),
			Verse::Vst::ClauseArray{Entries});
	}

	if (const FVerseCodeModelTupleValue* Tuple = CastNode<FVerseCodeModelTupleValue>(&Value))
	{
		if (Tuple->GetElementNum() == 1)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' is a tuple of one element, which no Verse expression spells.", *DisplayPath);
			return nullptr;
		}

		Verse::Vst::NodeArray Elements;
		for (int32 Index = 0; Index < Tuple->GetElementNum(); ++Index)
		{
			const Verse::Vst::TNodePtr<Verse::Vst::Node> ElementNode = MakeInsertValueNode(
				Reader, WriteContext, *Tuple->GetElementValue(Index).Pin(), FString::Printf(TEXT("%s.%d"), *DisplayPath, Index), Whence);
			if (!ElementNode)
			{
				return nullptr;
			}

			Elements.Add(ElementNode.AsRef());
		}

		return Verse::Vst::TNodeRef<Verse::Vst::Parens>::New(Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline, Elements);
	}

	if (const FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Value))
	{
		const TSharedPtr<const FVerseCodeModelValue> Held = Option->GetHeldValue().Pin();
		if (!Held.IsValid())
		{
			return Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
				FULangConversionUtils::FStringToULangStr(Private::GetReservedSymbolText(uLang::EReservedSymbol::False)), Whence);
		}

		const Verse::Vst::TNodePtr<Verse::Vst::Node> HeldNode = MakeInsertValueNode(Reader, WriteContext, *Held, DisplayPath + TEXT("?"), Whence);
		if (!HeldNode)
		{
			return nullptr;
		}

		return Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
			Whence,
			Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
				FULangConversionUtils::FStringToULangStr(Private::GetReservedSymbolText(uLang::EReservedSymbol::Option)), Whence),
			Verse::Vst::ClauseArray{Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
				HeldNode->GetSharedSelf(), Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline)});
	}

	if (const FVerseCodeModelAssetValue* Asset = CastNode<FVerseCodeModelAssetValue>(&Value))
	{
		const Verse::Vst::TNodeRef<Verse::Vst::Identifier> Callee = Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
			FULangConversionUtils::FStringToULangStr(
				GetReference(Reader, WriteContext, Private::MakeAssetVersePath())),
			Whence);
		Callee->SetTag(Verse::Vst::PrePostCall::Op::Expression);

		const Verse::Vst::TNodeRef<Verse::Vst::Clause> Arguments = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
			static_cast<uint8>(Verse::Vst::PrePostCall::Op::SureCall), Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
		Arguments->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
			FULangConversionUtils::FStringToULangStr(GetReference(Reader, WriteContext, Asset->GetTypeVersePath())), Whence));
		Arguments->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(
			Whence, FULangConversionUtils::FStringToULangStr(Asset->GetObjectPath())));

		const Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Call = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(Whence);
		Call->AppendChild(Callee);
		Call->AppendChild(Arguments);
		return Call;
	}

	if (const FVerseCodeModelExpressionValue* ExpressionValue = CastNode<FVerseCodeModelExpressionValue>(&Value))
	{
		return MakeExpressionValueNode(Reader, WriteContext, *ExpressionValue, DisplayPath);
	}

	if (const FVerseCodeModelReferenceValue* Reference = CastNode<FVerseCodeModelReferenceValue>(&Value))
	{
		const UE::Core::FVersePath& ReferencedVersePath = Reference->GetReferencedVersePath();
		if (!ReferencedVersePath.IsValid())
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' names nothing to write.", *DisplayPath);
			return nullptr;
		}

		// An enumerator is spelled through its enumeration, `color_kind.Red`: the enumeration is what has to be
		// reachable, and what a `using` is recorded for. With no program to ask, before a session's first build or
		// inside one, the declared type tells: a class is referenced from a `subtype(t)` member, an enumerator from
		// a member of its enumeration.
		const EVersePathKind ReferencedKind = Reader.GetVersePathKind(ReferencedVersePath);
		const bool bIsEnumerator = ReferencedKind == EVersePathKind::Enumerator
			|| (ReferencedKind == EVersePathKind::Unknown && Value.GetDeclaredType().GetTerminalKind() == EVerseCodeModelTypeKind::Named);
		const FString ReferenceText = bIsEnumerator
			? GetReference(Reader, WriteContext, GetVersePathParent(ReferencedVersePath)) + TEXT(".") + GetVersePathLeaf(ReferencedVersePath)
			: GetReference(Reader, WriteContext, ReferencedVersePath);
		return Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(FULangConversionUtils::FStringToULangStr(ReferenceText), Whence);
	}

	const TOptional<FString> Text = Value.ToVerseText();
	Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode;
	const FVerseCodeModelRationalValue* Fraction = CastNode<FVerseCodeModelRationalValue>(&Value);
	if (Fraction != nullptr && !Fraction->IsInteger())
	{
		// An expression rather than a literal with text: built node by node.
		ValueNode = MakeFractionNode(Fraction->GetValue(), Whence);
	}
	else if (Text.IsSet())
	{
		const bool bNegative = IsNegatedValue(Value);
		ValueNode = MakeSignedValueNode(
			Value.GetNodeKind(),
			bNegative ? Text->RightChop(1) : *Text,
			bNegative,
			Whence);
	}

	if (!ValueNode)
	{
		LogUnwritableValue(Value, DisplayPath);
	}

	return ValueNode;
}

/**
 * Whether a member's value equals what omitting its argument reads: the declaration's default. A member
 * with no default of its own never does, even when the value is the type's zero, which is exactly what it
 * would compare equal to - omitting it would leave an archetype the compiler rejects.
 */
static bool HoldsDeclaredDefault(const FVerseCodeModelProgramReader& Reader, const uLang::CDataDefinition& Member, const FVerseCodeModelValue& Value)
{
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	return Program != nullptr
		&& FExtractor::HasDeclaredDefault(Member)
		&& Value.Equals(*FExtractor::MakeMemberDefaultValue(*Program, Member));
}

static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeArchetypeValueNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelArchetypeValue& Archetype,
	const FString& DisplayPath,
	const Verse::SLocus& Whence)
{
	const bool bElideDeclaredDefaults = WriteContext.Form == EWriteForm::SourceFile;
	const UE::Core::FVersePath& TypeVersePath = Archetype.GetTypeVersePath();
	if ((bElideDeclaredDefaults && Reader.GetSemanticProgram() == nullptr) || !TypeVersePath.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot be added to the source.", *DisplayPath);
		return nullptr;
	}

	// An unauthored value of an abstract class or an interface stands in for a declaration that writes none; a
	// value edited since would be written as an archetype the compiler rejects.
	if (!Archetype.CanInstantiate())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds a '%ls', which cannot be instantiated, so no value of it can be written.", *DisplayPath, *TypeVersePath);
		return nullptr;
	}

	Verse::Vst::TNodeRef<Verse::Vst::Clause> Arguments = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
		Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);

	for (int32 Index = 0; Index < Archetype.GetElementNum(); ++Index)
	{
		const FString MemberName = Archetype.GetElementName(Index).ToString();
		const TSharedPtr<const FVerseCodeModelValue> ChildValue = Archetype.GetElementValue(Index).Pin();

		// A member left to an unknown default is one the source does not write, in whatever form the archetype is spelled.
		if (ChildValue->IsA<FVerseCodeModelUnknownDefaultValue>() || Private::FArchetypeChildAccess::IsArgumentTakenOut(Archetype, Index))
		{
			continue;
		}

		const uLang::CDataDefinition* Member = bElideDeclaredDefaults ? Reader.ResolveField(Private::MakeChildVersePath(TypeVersePath, MemberName)) : nullptr;
		bool bIsDefault = Member != nullptr && HoldsDeclaredDefault(Reader, *Member, *ChildValue);

		// A class added but not built yet has no declarations to compare with; its model holds the values
		// they will be written with.
		if (bElideDeclaredDefaults && Member == nullptr)
		{
			const TSharedPtr<FVerseCodeModelClass> TypeClass = WriteContext.CodeModel->Held().FindClass(TypeVersePath).Pin();
			const TSharedPtr<const FVerseCodeModelField> TypeField = TypeClass.IsValid() ? TypeClass->GetField(FName(*MemberName)).Pin() : nullptr;
			const TSharedPtr<const FVerseCodeModelValue> TypeFieldValue = TypeField.IsValid() ? TypeField->GetValue().Pin() : nullptr;
			bIsDefault = TypeFieldValue.IsValid() && ChildValue->Equals(*TypeFieldValue);
		}

		if (bIsDefault)
		{
			continue;
		}

		Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode = MakeInsertValueNode(
			Reader,
			WriteContext,
			*ChildValue,
			DisplayPath + TEXT(".") + MemberName,
			Whence);
		if (!ValueNode)
		{
			return nullptr;
		}

		Arguments->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Definition>::New(
			Whence,
			Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
				FULangConversionUtils::FStringToULangStr(MemberName), Whence),
			Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
				ValueNode->GetSharedSelf(), Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline)));
	}

	// Type arguments ride in the identifier's text, as a declared type's do.
	const FString TypeName = GetTerminalTypeText(Reader, WriteContext, Archetype.GetInstantiatedType());

	return Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
		Whence,
		Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
			FULangConversionUtils::FStringToULangStr(TypeName), Whence),
		Verse::Vst::ClauseArray{Arguments});
}

static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeArrayValueNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelArrayValue& Array,
	const FString& DisplayPath,
	const Verse::SLocus& Whence)
{
	Verse::Vst::TNodeRef<Verse::Vst::Clause> Elements = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
		Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);

	for (int32 Index = 0; Index < Array.GetElementNum(); ++Index)
	{
		const TSharedPtr<const FVerseCodeModelValue> Element = Array.GetElementValue(Index).Pin();
		Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode = MakeInsertValueNode(
			Reader,
			WriteContext,
			*Element,
			FString::Printf(TEXT("%s[%d]"), *DisplayPath, Index),
			Whence);
		if (!ValueNode)
		{
			return nullptr;
		}

		Elements->AppendChild(ValueNode->GetSharedSelf());
	}

	return Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
		Whence,
		Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(uLang::CUTF8String("array"), Whence),
		Verse::Vst::ClauseArray{Elements});
}

/** A path to a node of the original snippet, or false with the write's path logged when the node is not under it. */
static bool MakePathToNode(
	const Verse::Vst::Node& Node,
	const TCHAR* DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingPath& OutPath)
{
	if (Node.FindSnippet() != &*SnippetRoot)
	{
		UE_LOGF(LogVerseCodeModel, Log, "Could not locate '%ls' within its source snippet.", DisplayPath);
		return false;
	}

	OutPath.Node = &Node;
	return true;
}

static bool CollectArchetypeArgumentInsert(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	FName MemberName,
	const FVerseCodeModelValue& ChildValue,
	const Verse::Vst::Node* ArchetypeVst,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingArchetypeArgumentInsert>& OutInserts)
{
	if (ArchetypeVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot be added to the source.", *DisplayPath);
		return false;
	}

	FPendingArchetypeArgumentInsert Insert;
	if (!MakePathToNode(*ArchetypeVst, *DisplayPath, SnippetRoot, Insert.ArchetypePath))
	{
		return false;
	}

	Insert.ValueNode = MakeInsertValueNode(
		Reader, WriteContext, ChildValue, DisplayPath, Verse::NullWhence());
	if (!Insert.ValueNode)
	{
		return false;
	}

	Insert.NameText = MemberName.ToString();
	OutInserts.Emplace(MoveTemp(Insert));
	return true;
}

static bool CollectArrayElementInsert(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelValue& Element,
	const Verse::Vst::Node* ArrayVst,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingArrayElementInsert>& OutInserts)
{
	if (ArrayVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot be added to the source.", *DisplayPath);
		return false;
	}

	FPendingArrayElementInsert Insert;
	if (!MakePathToNode(*ArrayVst, *DisplayPath, SnippetRoot, Insert.ArrayPath))
	{
		return false;
	}

	Insert.ValueNode = MakeInsertValueNode(
		Reader, WriteContext, Element, DisplayPath, Verse::NullWhence());
	if (!Insert.ValueNode)
	{
		return false;
	}

	OutInserts.Emplace(MoveTemp(Insert));
	return true;
}

static bool CollectRemoval(
	const Verse::Vst::Node& Node,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingPath>& OutRemovals)
{
	FPendingPath NodePath;
	if (!MakePathToNode(Node, *DisplayPath, SnippetRoot, NodePath))
	{
		return false;
	}

	OutRemovals.Emplace(MoveTemp(NodePath));
	return true;
}

/** Collects the removal of a specifier word on Aux together with the holder clause it sits in, so its brackets go too. */
static bool CollectSpecifierRemoval(
	const Verse::Vst::Node& WordVst,
	const Verse::Vst::Node& Aux,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingPath>& OutRemovals)
{
	const Verse::Vst::Node* HolderVst = WordVst.GetParent() != nullptr && WordVst.GetParent() != &Aux ? WordVst.GetParent() : &WordVst;
	return CollectRemoval(*HolderVst, DisplayPath, SnippetRoot, OutRemovals);
}

static bool CollectArrayElementRemoval(
	const uLang::CExpressionBase& ElementAst,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingPath>& OutRemovals)
{
	const Verse::Vst::Node* ElementVst = Private::GetAuthoredValueExpression(ElementAst).GetMappedVstNode();
	if (ElementVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has nothing in the source to remove.", *DisplayPath);
		return false;
	}

	// The expression may be mapped to a node inside the element, the literal of (1) say: the element is the node
	// the array's clause holds.
	while (ElementVst->GetParent() != nullptr && ElementVst->GetParent()->GetElementType() != Verse::Vst::NodeType::Clause)
	{
		ElementVst = ElementVst->GetParent();
	}

	return CollectRemoval(*ElementVst, DisplayPath, SnippetRoot, OutRemovals);
}

static bool CollectValueWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelValue& Value,
	const uLang::CExpressionBase& ValueAst,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites);

static bool CollectAssetPathWrite(
	const FVerseCodeModelAssetValue& Asset,
	const uLang::CExpressionBase& ValueAst,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingAtomPatch>& OutPatches)
{
	const uLang::CExprMakeTuple* Arguments = Private::GetMakeAssetArguments(ValueAst);
	const Verse::Vst::Node* PathLiteral = Arguments != nullptr ? Arguments->GetSubExprs()[1]->GetMappedVstNode() : nullptr;
	if (PathLiteral == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no MakeAsset call in the source to write to.", *DisplayPath);
		return false;
	}

	FPendingAtomPatch Patch;
	if (!MakePathToNode(*PathLiteral, *DisplayPath, SnippetRoot, Patch.Path))
	{
		return false;
	}

	Patch.Text = Asset.GetObjectPath();
	OutPatches.Emplace(MoveTemp(Patch));
	return true;
}

/**
 * Whether the elements still stand in the order the source wrote them, with the added ones after all of them: the
 * layout element patches can write, since an insert appends. A move or an insert before a source element is not.
 */
static bool IsAppendOnlyLayout(const FVerseCodeModelArrayValue& Array)
{
	int32 LastSourceIndex = INDEX_NONE;
	bool bSeenAdded = false;
	for (int32 Index = 0; Index < Array.GetElementNum(); ++Index)
	{
		const int32 SourceIndex = Private::FArrayElementAccess::GetSourceIndex(Array, Index);
		if (SourceIndex == INDEX_NONE)
		{
			bSeenAdded = true;
			continue;
		}

		if (bSeenAdded || SourceIndex <= LastSourceIndex)
		{
			return false;
		}

		LastSourceIndex = SourceIndex;
	}

	return true;
}

/**
 * The `array{...}` in the model's order, in place of the source's: an element the source wrote and the model left
 * alone is copied as the source spells it, a named constant or a comment included; an added or changed one is spelled
 * from the model.
 */
static bool CollectArrayReplacement(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelArrayValue& Array,
	const uLang::CExprMakeArray& MakeArray,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const Verse::Vst::Node* ArrayVst = MakeArray.GetMappedVstNode();
	FPendingNodeReplacement Replacement;
	if (ArrayVst == nullptr || !MakePathToNode(*ArrayVst, *DisplayPath, SnippetRoot, Replacement.NodePath))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no array in the source to reorder.", *DisplayPath);
		return false;
	}

	const Verse::Vst::TNodeRef<Verse::Vst::Clause> Elements = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
		ArrayVst->Whence(), Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
	for (int32 Index = 0; Index < Array.GetElementNum(); ++Index)
	{
		const TSharedPtr<const FVerseCodeModelValue> Element = Array.GetElementValue(Index).Pin();
		const int32 SourceIndex = Private::FArrayElementAccess::GetSourceIndex(Array, Index);
		const Verse::Vst::Node* SourceVst = SourceIndex != INDEX_NONE && !Element->IsModified()
			? Private::GetAuthoredValueExpression(*MakeArray.GetSubExprs()[SourceIndex]).GetMappedVstNode()
			: nullptr;
		const Verse::Vst::TNodePtr<Verse::Vst::Node> ElementNode = SourceVst != nullptr
			? Verse::Vst::TNodePtr<Verse::Vst::Node>(SourceVst->CloneNode())
			: MakeInsertValueNode(Reader, WriteContext, *Element, FString::Printf(TEXT("%s[%d]"), *DisplayPath, Index), ArrayVst->Whence());
		if (!ElementNode)
		{
			return false;
		}

		Elements->AppendChild(ElementNode->GetSharedSelf());
	}

	Replacement.Node = Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
		ArrayVst->Whence(),
		Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(uLang::CUTF8String("array"), ArrayVst->Whence()),
		Verse::Vst::ClauseArray{Elements});
	OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
	return true;
}

static bool CollectArrayWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelArrayValue& Array,
	const uLang::CExprMakeArray& MakeArray,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (!IsAppendOnlyLayout(Array))
	{
		return CollectArrayReplacement(Reader, WriteContext, Array, MakeArray, DisplayPath, SnippetRoot, OutWrites);
	}

	TArray<bool> RetainedSourceElements;
	RetainedSourceElements.SetNumZeroed(MakeArray.SubExprNum());

	for (int32 Index = 0; Index < Array.GetElementNum(); ++Index)
	{
		const TSharedPtr<const FVerseCodeModelValue> Element = Array.GetElementValue(Index).Pin();
		const FString ElementPath = FString::Printf(TEXT("%s[%d]"), *DisplayPath, Index);
		const int32 SourceIndex = Private::FArrayElementAccess::GetSourceIndex(Array, Index);

		if (SourceIndex == INDEX_NONE)
		{
			if (!CollectArrayElementInsert(
					Reader,
					WriteContext,
					*Element,
					MakeArray.GetMappedVstNode(),
					ElementPath,
					SnippetRoot,
					OutWrites.ArrayElementInserts))
			{
				return false;
			}

			continue;
		}

		RetainedSourceElements[SourceIndex] = true;

		if (!Element->IsModified())
		{
			continue;
		}

		if (!CollectValueWrites(
				Reader,
				WriteContext,
				*Element,
				Private::GetAuthoredValueExpression(*MakeArray.GetSubExprs()[SourceIndex]),
				ElementPath,
				SnippetRoot,
				OutWrites))
		{
			return false;
		}
	}

	for (int32 SourceIndex = 0; SourceIndex < RetainedSourceElements.Num(); ++SourceIndex)
	{
		if (RetainedSourceElements[SourceIndex])
		{
			continue;
		}

		if (!CollectArrayElementRemoval(
				*MakeArray.GetSubExprs()[SourceIndex],
				FString::Printf(TEXT("%s[%d]"), *DisplayPath, SourceIndex),
				SnippetRoot,
				OutWrites.Removals))
		{
			return false;
		}
	}

	return true;
}

static bool CollectArchetypeWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelArchetypeValue& Archetype,
	const uLang::CExprArchetypeInstantiation& Instantiation,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	TArray<Private::FAstArchetypeArgument> AstArguments;
	Private::GetArchetypeArguments(Instantiation, AstArguments);

	for (int32 Index = 0; Index < Archetype.GetElementNum(); ++Index)
	{
		const FName MemberName = Archetype.GetElementName(Index);
		const FName SourceName = Private::FArchetypeChildAccess::GetSourceName(Archetype, Index);
		const bool bRenamed = !MemberName.IsEqual(SourceName, ENameCase::CaseSensitive);
		const TSharedPtr<const FVerseCodeModelValue> ChildValue = Archetype.GetElementValue(Index).Pin();
		const bool bTakenOut = Private::FArchetypeChildAccess::IsArgumentTakenOut(Archetype, Index);
		if (!ChildValue->IsModified() && !bRenamed && !bTakenOut)
		{
			continue;
		}

		const FString ChildPath = DisplayPath + TEXT(".") + MemberName.ToString();

		const Private::FAstArchetypeArgument* AstArgument = AstArguments.FindByPredicate(
			[SourceName](const Private::FAstArchetypeArgument& Candidate)
			{
				return Candidate.Name.IsEqual(SourceName, ENameCase::CaseSensitive);
			});

		// A modified child the source has no argument for is one the edit adds rather than patches.
		if (AstArgument == nullptr)
		{
			// Edited, not only respelled: a member renamed since is spelled nowhere in an argument the source leaves out.
			if (!ChildValue->IsEdited())
			{
				continue;
			}

			if (!CollectArchetypeArgumentInsert(
					Reader,
					WriteContext,
					MemberName,
					*ChildValue,
					Instantiation.GetMappedVstNode(),
					ChildPath,
					SnippetRoot,
					OutWrites.ArchetypeArgumentInserts))
			{
				return false;
			}

			continue;
		}

		if (AstArgument->Value == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' no longer matches the source it was read from.", *DisplayPath);
			return false;
		}

		// Before the name is respelled: an argument on its way out has no name left to patch.
		if (bTakenOut)
		{
			if (AstArgument->DefinitionVst == nullptr)
			{
				UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no argument in the source to take out.", *ChildPath);
				return false;
			}

			if (!CollectRemoval(*AstArgument->DefinitionVst, ChildPath, SnippetRoot, OutWrites.Removals))
			{
				return false;
			}

			continue;
		}

		if (bRenamed)
		{
			const Verse::Vst::Node* NameVst = AstArgument->DefinitionVst != nullptr ? FWriter::GetDeclaredNameVst(*AstArgument->DefinitionVst) : nullptr;
			if (NameVst == nullptr)
			{
				UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no argument name in the source to rename.", *ChildPath);
				return false;
			}

			FPendingAtomPatch Patch;
			if (!MakePathToNode(*NameVst, *ChildPath, SnippetRoot, Patch.Path))
			{
				return false;
			}

			Patch.Text = MemberName.ToString();
			OutWrites.AtomPatches.Emplace(MoveTemp(Patch));

			if (!ChildValue->IsModified())
			{
				continue;
			}
		}

		// A modified argument whose value now equals what omitting it reads - its declaration's
		// default - is removed rather than patched, so the member goes back to tracking. Skipped when
		// the member or its VST cannot be resolved; patching then still writes the right value.
		if (AstArgument->DefinitionVst != nullptr)
		{
			const uLang::CDataDefinition* Member = Reader.ResolveField(
				Private::MakeChildVersePath(Archetype.GetTypeVersePath(), SourceName));
			if (Member != nullptr && HoldsDeclaredDefault(Reader, *Member, *ChildValue))
			{
				if (!CollectRemoval(*AstArgument->DefinitionVst, ChildPath, SnippetRoot, OutWrites.Removals))
				{
					return false;
				}

				continue;
			}
		}

		if (!CollectValueWrites(
				Reader,
				WriteContext,
				*ChildValue,
				Private::GetAuthoredValueExpression(*AstArgument->Value),
				ChildPath,
				SnippetRoot,
				OutWrites))
		{
			return false;
		}
	}

	return true;
}

/**
 * A held value the source spells is patched inside `option{...}`, as an array element is inside `array{...}`; setting or
 * unsetting the option replaces the whole expression, `false` with `option{...}` or the other way round.
 */
static bool CollectOptionWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelOptionValue& Option,
	const uLang::CExpressionBase& ValueAst,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const uLang::CExprMakeOption* MakeOption = ValueAst.GetNodeType() == uLang::EAstNodeType::Invoke_MakeOption
		? &static_cast<const uLang::CExprMakeOption&>(ValueAst)
		: nullptr;
	const TSharedPtr<const FVerseCodeModelValue> Held = Option.GetHeldValue().Pin();
	if (MakeOption != nullptr && MakeOption->Operand().IsValid() && Held.IsValid() && Private::FOptionValueAccess::IsHeldSinceConstruction(Option))
	{
		return CollectValueWrites(
			Reader,
			WriteContext,
			*Held,
			Private::GetAuthoredValueExpression(*MakeOption->Operand()),
			DisplayPath + TEXT("?"),
			SnippetRoot,
			OutWrites);
	}

	const Verse::Vst::Node* OptionVst = ValueAst.GetMappedVstNode();
	FPendingNodeReplacement Replacement;
	if (OptionVst == nullptr || !MakePathToNode(*OptionVst, *DisplayPath, SnippetRoot, Replacement.NodePath))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no option in the source to write to.", *DisplayPath);
		return false;
	}

	Replacement.Node = MakeInsertValueNode(Reader, WriteContext, Option, DisplayPath, OptionVst->Whence());
	if (!Replacement.Node)
	{
		return false;
	}

	OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
	return true;
}

/** @param LiteralNode	The literal the source spells the value with; null where it spells none. */
/**
 * The `map{...}` in the model's order, in place of the source's, as an array is replaced when its layout changes: an entry
 * the source wrote and the model left alone is copied as the source spells it; an added or edited one is spelled from
 * the model, key and value both. A source that spells no map literal is replaced by one.
 */
static bool CollectMapWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelMapValue& Map,
	const uLang::CExpressionBase& ValueAst,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const Verse::Vst::Node* MapVst = ValueAst.GetMappedVstNode();
	FPendingNodeReplacement Replacement;
	if (MapVst == nullptr || !MakePathToNode(*MapVst, *DisplayPath, SnippetRoot, Replacement.NodePath))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no map in the source to write to.", *DisplayPath);
		return false;
	}

	const uLang::CExprMakeMap* MakeMap = ValueAst.GetNodeType() == uLang::EAstNodeType::Invoke_MakeMap
		? &static_cast<const uLang::CExprMakeMap&>(ValueAst)
		: nullptr;

	const Verse::Vst::TNodeRef<Verse::Vst::Clause> Entries = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
		MapVst->Whence(), Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
	for (int32 Index = 0; Index < Map.GetElementNum(); ++Index)
	{
		const int32 SourceIndex = MakeMap != nullptr ? Private::FMapEntryAccess::GetSourceIndex(Map, Index) : INDEX_NONE;
		const Verse::Vst::Node* SourceVst = SourceIndex != INDEX_NONE && SourceIndex < MakeMap->SubExprNum() && !Map.GetElementValue(Index).Pin()->IsModified()
			? MakeMap->GetSubExprs()[SourceIndex]->GetMappedVstNode()
			: nullptr;
		const Verse::Vst::TNodePtr<Verse::Vst::Node> EntryNode = SourceVst != nullptr
			? Verse::Vst::TNodePtr<Verse::Vst::Node>(SourceVst->CloneNode())
			: MakeMapEntryNode(Reader, WriteContext, Map, Index, FString::Printf(TEXT("%s[%d]"), *DisplayPath, Index), MapVst->Whence());
		if (!EntryNode)
		{
			return false;
		}

		Entries->AppendChild(EntryNode->GetSharedSelf());
	}

	Replacement.Node = Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
		MapVst->Whence(),
		Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
			FULangConversionUtils::FStringToULangStr(Private::GetReservedSymbolText(uLang::EReservedSymbol::Map)), MapVst->Whence()),
		Verse::Vst::ClauseArray{Entries});
	OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
	return true;
}

/**
 * Each element the source spells is patched inside `(...)`, as an array element is inside `array{...}`. A tuple the
 * source does not spell as `(...)` of as many elements is replaced whole.
 */
static bool CollectTupleWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelTupleValue& Tuple,
	const uLang::CExpressionBase& ValueAst,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const uLang::CExprMakeTuple* MakeTuple = ValueAst.GetNodeType() == uLang::EAstNodeType::Invoke_MakeTuple
		? &static_cast<const uLang::CExprMakeTuple&>(ValueAst)
		: nullptr;
	if (MakeTuple != nullptr && MakeTuple->SubExprNum() == Tuple.GetElementNum())
	{
		for (int32 Index = 0; Index < Tuple.GetElementNum(); ++Index)
		{
			if (!CollectValueWrites(
					Reader,
					WriteContext,
					*Tuple.GetElementValue(Index).Pin(),
					Private::GetAuthoredValueExpression(*MakeTuple->GetSubExprs()[Index]),
					FString::Printf(TEXT("%s.%d"), *DisplayPath, Index),
					SnippetRoot,
					OutWrites))
			{
				return false;
			}
		}

		return true;
	}

	const Verse::Vst::Node* TupleVst = ValueAst.GetMappedVstNode();
	FPendingNodeReplacement Replacement;
	if (TupleVst == nullptr || !MakePathToNode(*TupleVst, *DisplayPath, SnippetRoot, Replacement.NodePath))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no tuple in the source to write to.", *DisplayPath);
		return false;
	}

	Replacement.Node = MakeInsertValueNode(Reader, WriteContext, Tuple, DisplayPath, TupleVst->Whence());
	if (!Replacement.Node)
	{
		return false;
	}

	OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
	return true;
}

static bool CollectLiteralWrite(
	const FVerseCodeModelValue& Value,
	const Verse::Vst::Node* LiteralNode,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingAtomPatch>& OutPatches)
{
	TOptional<FString> Text = Value.ToVerseText();
	if (!Text.IsSet())
	{
		LogUnwritableValue(Value, DisplayPath);
		return false;
	}

	const bool bIsNegative = IsNegatedValue(Value);

	if (LiteralNode == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no literal in the source to write to.", *DisplayPath);
		return false;
	}

	FPendingAtomPatch Patch;
	if (IsNegatedLiteral(*LiteralNode) != bIsNegative)
	{
		Patch.SignChange = bIsNegative
			? EPendingSignChange::AddNegation
			: EPendingSignChange::RemoveNegation;
	}

	if (!MakePathToNode(*LiteralNode, *DisplayPath, SnippetRoot, Patch.Path))
	{
		return false;
	}

	Patch.Text = bIsNegative ? Text->RightChop(1) : MoveTemp(*Text);
	OutPatches.Emplace(MoveTemp(Patch));
	return true;
}

static bool CollectValueWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelValue& Value,
	const uLang::CExpressionBase& ValueAst,
	const FString& DisplayPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (!Value.IsModified())
	{
		return true;
	}

	if (ValueAst.GetNodeType() == uLang::EAstNodeType::External)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has a native default. Giving it a value is not supported yet.", *DisplayPath);
		return false;
	}

	if (const FVerseCodeModelAssetValue* Asset = CastNode<FVerseCodeModelAssetValue>(&Value))
	{
		return CollectAssetPathWrite(*Asset, ValueAst, DisplayPath, SnippetRoot, OutWrites.AtomPatches);
	}

	if (const FVerseCodeModelArrayValue* Array = CastNode<FVerseCodeModelArrayValue>(&Value))
	{
		return CollectArrayWrites(
			Reader,
			WriteContext,
			*Array,
			static_cast<const uLang::CExprMakeArray&>(ValueAst),
			DisplayPath,
			SnippetRoot,
			OutWrites);
	}

	if (const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Value))
	{
		return CollectArchetypeWrites(
			Reader,
			WriteContext,
			*Archetype,
			static_cast<const uLang::CExprArchetypeInstantiation&>(ValueAst),
			DisplayPath,
			SnippetRoot,
			OutWrites);
	}

	if (const FVerseCodeModelOptionValue* Option = CastNode<FVerseCodeModelOptionValue>(&Value))
	{
		return CollectOptionWrites(Reader, WriteContext, *Option, ValueAst, DisplayPath, SnippetRoot, OutWrites);
	}

	if (const FVerseCodeModelTupleValue* Tuple = CastNode<FVerseCodeModelTupleValue>(&Value))
	{
		return CollectTupleWrites(Reader, WriteContext, *Tuple, ValueAst, DisplayPath, SnippetRoot, OutWrites);
	}

	if (const FVerseCodeModelMapValue* Map = CastNode<FVerseCodeModelMapValue>(&Value))
	{
		return CollectMapWrites(Reader, WriteContext, *Map, ValueAst, DisplayPath, SnippetRoot, OutWrites);
	}

	// An expression is replaced whole, by its text parsed alone: the source's syntax for it may be a negated literal's
	// magnitude or one link of a call chain, so the node replaced is the whole expression.
	if (const FVerseCodeModelExpressionValue* ExpressionValue = CastNode<FVerseCodeModelExpressionValue>(&Value))
	{
		const Verse::Vst::Node* ReplacedVst = ValueAst.GetMappedVstNode();
		if (ReplacedVst != nullptr && IsNegatedLiteral(*ReplacedVst))
		{
			ReplacedVst = ReplacedVst->GetParent();
		}
		// A call or a dotted name maps to one link of its chain, `Abs` of `Abs(-4)`: the chain is the expression. An
		// argument sits in a clause of the chain, not in the chain itself, so this never climbs out of an argument.
		while (ReplacedVst != nullptr && ReplacedVst->GetElementType() == Verse::Vst::NodeType::Operator)
		{
			ReplacedVst = ReplacedVst->GetParent();
		}
		while (ReplacedVst != nullptr && ReplacedVst->GetParent() != nullptr && ReplacedVst->GetParent()->GetElementType() == Verse::Vst::NodeType::PrePostCall)
		{
			ReplacedVst = ReplacedVst->GetParent();
		}

		FPendingNodeReplacement Replacement;
		if (ReplacedVst == nullptr || !MakePathToNode(*ReplacedVst, *DisplayPath, SnippetRoot, Replacement.NodePath))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no expression in the source to write to (AST node type %d).", *DisplayPath, static_cast<int32>(ValueAst.GetNodeType()));
			return false;
		}

		Replacement.Node = MakeExpressionValueNode(Reader, WriteContext, *ExpressionValue, DisplayPath);
		if (!Replacement.Node)
		{
			return false;
		}

		OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
		return true;
	}

	// A rational is spelled as an integer literal or as a division inside an `or`, and an edit may turn one into the
	// other. Only a whole number over an integer literal is an atom to patch; anything else replaces the expression.
	const FVerseCodeModelRationalValue* Rational = CastNode<FVerseCodeModelRationalValue>(&Value);
	const bool bReplacesRational = Rational != nullptr && (!Rational->IsInteger() || ValueAst.GetNodeType() != uLang::EAstNodeType::Literal_Number);

	// A char literal is no atom with text to patch: the node holds a code point and the form it is spelled in, and an
	// edit may need another form, `'a'` to `0o0A`.
	if (bReplacesRational || Value.IsA<FVerseCodeModelChar8Value>() || Value.IsA<FVerseCodeModelChar32Value>())
	{
		const Verse::Vst::Node* ReplacedVst = ValueAst.GetMappedVstNode();

		// A negated literal is mapped to its magnitude: the negation around it is part of what is replaced.
		if (ReplacedVst != nullptr && IsNegatedLiteral(*ReplacedVst))
		{
			ReplacedVst = ReplacedVst->GetParent();
		}

		FPendingNodeReplacement Replacement;
		if (ReplacedVst == nullptr || !MakePathToNode(*ReplacedVst, *DisplayPath, SnippetRoot, Replacement.NodePath))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no expression in the source to write to (AST node type %d).", *DisplayPath, static_cast<int32>(ValueAst.GetNodeType()));
			return false;
		}

		Replacement.Node = MakeInsertValueNode(Reader, WriteContext, Value, DisplayPath, ReplacedVst->Whence());
		if (!Replacement.Node)
		{
			return false;
		}

		OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
		return true;
	}

	if (Value.IsA<FVerseCodeModelReferenceValue>())
	{
		// A name is replaced whole, spelled afresh: `color_kind.Red` to `color_kind.Green` may change what has to
		// be in scope, and the old spelling has nothing to patch.
		const Verse::Vst::Node* ReferenceVst = ValueAst.GetMappedVstNode();
		if (ReferenceVst == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no name in the source to write to.", *DisplayPath);
			return false;
		}

		// The enumerator of `color_kind.Red` may be mapped to its own identifier; the whole dotted call is the value.
		if (ReferenceVst->GetParent() != nullptr
			&& ReferenceVst->GetParent()->GetElementType() == Verse::Vst::NodeType::PrePostCall
			&& ReferenceVst->GetTag<Verse::Vst::PrePostCall::Op>() == Verse::Vst::PrePostCall::Op::DotIdentifier)
		{
			ReferenceVst = ReferenceVst->GetParent();
		}

		FPendingNodeReplacement Replacement;
		if (!MakePathToNode(*ReferenceVst, *DisplayPath, SnippetRoot, Replacement.NodePath))
		{
			return false;
		}

		Replacement.Node = MakeInsertValueNode(Reader, WriteContext, Value, DisplayPath, ReferenceVst->Whence());
		if (!Replacement.Node)
		{
			return false;
		}

		OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
		return true;
	}

	if (Private::GetMessageLiteralText(ValueAst) != nullptr)
	{
		// The call is the compiler's, mapped to the definition it was made from: the text to patch is the string the
		// definition spells.
		const Verse::Vst::Node* DefinitionVst = ValueAst.GetMappedVstNode();
		const Verse::Vst::Node* TextVst = nullptr;
		if (DefinitionVst != nullptr && DefinitionVst->GetElementType() == Verse::Vst::NodeType::Definition)
		{
			TextVst = &*DefinitionVst->As<Verse::Vst::Definition>().GetOperandRight();
			while (TextVst->GetElementType() == Verse::Vst::NodeType::Clause && TextVst->GetChildCount() == 1)
			{
				TextVst = &*TextVst->GetChildren()[0];
			}
		}

		if (TextVst == nullptr || TextVst->GetElementType() != Verse::Vst::NodeType::StringLiteral)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' spells its message with more than a string literal, which cannot be written to.", *DisplayPath);
			return false;
		}

		return CollectLiteralWrite(Value, TextVst, DisplayPath, SnippetRoot, OutWrites.AtomPatches);
	}

	return CollectLiteralWrite(Value, ValueAst.GetMappedVstNode(), DisplayPath, SnippetRoot, OutWrites.AtomPatches);
}

static bool CollectFieldValueInsert(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelField& Field,
	const FVerseCodeModelValue& Value,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingFieldValueInsert>& OutInserts)
{
	const FString FieldName = Field.GetName().ToString();
	const Verse::Vst::Node* FieldVst = GetFieldVst(Reader, Field.GetSourceVersePath());
	if (FieldVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declaration in the source to write to.", *FieldName);
		return false;
	}

	FPendingFieldValueInsert Insert;
	if (!MakePathToNode(*FieldVst, *FieldName, SnippetRoot, Insert.TypeSpecPath))
	{
		return false;
	}

	// The declaration's own locus, so that the printer keeps the value on the line it is added to.
	Insert.ValueNode = MakeInsertValueNode(
		Reader, WriteContext, Value, FieldName, FieldVst->Whence());
	if (!Insert.ValueNode)
	{
		return false;
	}

	Insert.NameText = FieldName;
	OutInserts.Emplace(MoveTemp(Insert));
	return true;
}

static const Verse::Vst::Node* GetClassVst(
	const FVerseCodeModelProgramReader& Reader,
	const UE::Core::FVersePath& ClassVersePath)
{
	const uLang::CClass* Class = Reader.ResolveClass(ClassVersePath);
	const uLang::CExprClassDefinition* ClassAst = Class != nullptr ? Class->GetAstNode() : nullptr;
	return ClassAst != nullptr ? ClassAst->GetMappedVstNode() : nullptr;
}

/** The `name := class...` definition the class macro sits under, which is what taking the class out removes. */
static const Verse::Vst::Node* GetClassDeclarationVst(const Verse::Vst::Node& ClassMacroVst)
{
	const Verse::Vst::Node* Node = &ClassMacroVst;
	while (Node != nullptr && Node->GetElementType() != Verse::Vst::NodeType::Definition)
	{
		Node = Node->GetParent();
	}

	return Node;
}

/**
 * The name the source should spell for another definition, recording what the file needs to reach it.
 *
 * The simple name, or `module.name` for a definition in a module beside one enclosing this class. A
 * `(/module:)name` qualifier only picks between definitions already in scope, so it is no substitute for
 * the `using` recorded here otherwise.
 */
static FString GetReference(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const UE::Core::FVersePath& TargetVersePath)
{
	const FString SimpleName = GetVersePathLeaf(TargetVersePath);
	if (WriteContext.Form == EWriteForm::HostedDeclaration)
	{
		// The host adds no using, so only nesting reaches a name: a generated class, which the host declares in the same nest of
		// modules, in a module beside a module enclosing the class is spelled `module.name`, as a source file spells it. Decided
		// from the paths and the classes the model holds, the host printing what no build has seen yet: a generated class is
		// always held, and the host prints while a build runs, with no program to read. Anything else is in scope through the
		// host's usings.
		const UE::Core::FVersePath TargetModuleVersePath = GetVersePathParent(TargetVersePath);
		const UE::Core::FVersePath TargetModuleParentVersePath = TargetModuleVersePath.IsValid() ? GetVersePathParent(TargetModuleVersePath) : UE::Core::FVersePath();
		const UE::Core::FVersePath ClassModuleVersePath = GetVersePathParent(WriteContext.ClassVersePath);
		const TSharedPtr<FVerseCodeModelClass> TargetClass = WriteContext.CodeModel != nullptr ? WriteContext.CodeModel->Held().FindClass(TargetVersePath).Pin() : nullptr;
		if (TargetClass.IsValid() && TargetClass->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated
			&& ClassModuleVersePath.IsValid() && TargetModuleParentVersePath.IsValid()
			&& !TargetModuleVersePath.IsBaseOf(ClassModuleVersePath) && TargetModuleParentVersePath.IsBaseOf(ClassModuleVersePath))
		{
			return GetVersePathLeaf(TargetModuleVersePath) + TEXT(".") + SimpleName;
		}
		return SimpleName;
	}

	// A renamed class is still declared under its source path.
	const UE::Core::FVersePath ProgramVersePath = WriteContext.CodeModel != nullptr ? FWriter::ToProgramVersePath(*WriteContext.CodeModel, TargetVersePath) : TargetVersePath;
	const uLang::CDefinition* Target = Reader.ResolveDefinition(ProgramVersePath);

	// A class added but not built yet is not in the program, and neither may be the folders it is going
	// into: it is reached through the deepest module that is, and the folders still to be made below it.
	const uLang::CScope* TargetScope = Target != nullptr ? &Target->_EnclosingScope : nullptr;

	// Trap: a parametric class is declared inside the function taking its type parameters, which has the class's name and
	// path. What reaches the class by name is what reaches that function, and the function's own path is no module's.
	if (TargetScope != nullptr && TargetScope->_bIsParametricTypeScope)
	{
		TargetScope = TargetScope->GetParentScope();
	}

	FString MissingFolderPath;
	for (UE::Core::FVersePath ModuleVersePath = GetVersePathParent(TargetVersePath);
		TargetScope == nullptr && ModuleVersePath.IsValid();
		ModuleVersePath = GetVersePathParent(ModuleVersePath))
	{
		const uLang::CDefinition* ModuleDefinition = Reader.ResolveDefinition(ModuleVersePath);
		TargetScope = ModuleDefinition != nullptr ? ModuleDefinition->AsNullable<uLang::CModule>() : nullptr;
		if (TargetScope == nullptr)
		{
			MissingFolderPath = TEXT("/") + GetVersePathLeaf(ModuleVersePath) + MissingFolderPath;
		}
	}

	if (WriteContext.FromScope == nullptr || TargetScope == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log,
			"Could not tell whether '%ls' reaches '%ls' by name, so no `using` is added for it.",
			*WriteContext.ClassVersePath, *TargetVersePath);
		return SimpleName;
	}

	// A folder not made yet has no `using` to reach it through, only nesting: it is reachable from inside
	// itself or from a folder below it.
	const bool bIsReachable = MissingFolderPath.IsEmpty()
		? Private::IsReachableByName(*WriteContext.FromScope, *TargetScope)
		: GetVersePathParent(TargetVersePath).IsBaseOf(GetVersePathParent(WriteContext.ClassVersePath));

	const UE::Core::FVersePath TargetModuleVersePath = GetVersePathParent(TargetVersePath);
	if (!bIsReachable && GetVersePathParent(TargetModuleVersePath).IsBaseOf(GetVersePathParent(WriteContext.ClassVersePath)))
	{
		return GetVersePathLeaf(TargetModuleVersePath) + TEXT(".") + SimpleName;
	}

	if (!bIsReachable)
	{
		const FString ModulePath = Private::ToFString(
			TargetScope->GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator)) + MissingFolderPath;

		if (!ModulePath.IsEmpty())
		{
			WriteContext.RequiredUsings.AddUnique(ModulePath);
		}
	}

	return SimpleName;
}

static FString GetTypeText(const FVerseCodeModelProgramReader& Reader, FWriteContext& WriteContext, const FVerseCodeModelType& Type);

/**
 * How a declaration spells Type's terminal: a Named one as the name the class reaches it by, recording the `using`
 * that takes, followed by its type arguments, as `input_action(logic)`; any other as the model displays it.
 */
static FString GetTerminalTypeText(const FVerseCodeModelProgramReader& Reader, FWriteContext& WriteContext, const FVerseCodeModelType& Type)
{
	if (Type.GetTerminalKind() == EVerseCodeModelTypeKind::Map)
	{
		return FString::Printf(TEXT("[%s]%s"), *GetTypeText(Reader, WriteContext, Type.GetKeyType()), *GetTypeText(Reader, WriteContext, Type.GetValueType()));
	}

	if (Type.GetTerminalKind() == EVerseCodeModelTypeKind::Tuple)
	{
		TArray<FString> ElementTexts;
		for (const FVerseCodeModelType& ElementType : Type.GetElementTypes())
		{
			ElementTexts.Add(GetTypeText(Reader, WriteContext, ElementType));
		}
		return FString::Printf(TEXT("%s(%s)"), TupleTypeName, *FString::Join(ElementTexts, TEXT(", ")));
	}

	if (Type.GetTerminalKind() != EVerseCodeModelTypeKind::Named)
	{
		return Type.GetTerminalDisplayText();
	}

	FString Text = GetReference(Reader, WriteContext, Type.GetVersePath());
	if (!Type.GetTypeArguments().IsEmpty())
	{
		TArray<FString> ArgumentTexts;
		for (const FVerseCodeModelType& TypeArgument : Type.GetTypeArguments())
		{
			ArgumentTexts.Add(GetTypeText(Reader, WriteContext, TypeArgument));
		}
		Text += FString::Printf(TEXT("(%s)"), *FString::Join(ArgumentTexts, TEXT(", ")));
	}

	return Text;
}

/** How a declaration spells Type, formers included: `[]?input_action(logic)`. */
static FString GetTypeText(const FVerseCodeModelProgramReader& Reader, FWriteContext& WriteContext, const FVerseCodeModelType& Type)
{
	FString Prefix;
	FString Suffix;
	for (const EVerseCodeModelTypeFormer Former : Type.GetFormers())
	{
		switch (Former)
		{
		case EVerseCodeModelTypeFormer::Array:
			Prefix += TEXT("[]");
			break;

		case EVerseCodeModelTypeFormer::Option:
			Prefix += TEXT("?");
			break;

		case EVerseCodeModelTypeFormer::Subtype:
			Prefix += FString(FVerseCodeModelType::GetSubtypeMacroName(Type.GetSubtypeConstraint())) + TEXT("(");
			Suffix += TEXT(")");
			break;
		}
	}

	return Prefix + GetTerminalTypeText(Reader, WriteContext, Type) + Suffix;
}

/**
 * The syntax a declaration spells Type with: `int`, `color`, `[]?color`. A Named type is written as the name the
 * class reaches it by, recording the `using` that takes; an Unsupported one is written back as it was read.
 *
 * Built from the inside out: the terminal, then each former wrapping what it holds in a PrePostCall the way the
 * parser leaves one.
 *
 * @return Null for an invalid type
 */
static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeTypeNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelType& Type,
	const Verse::SLocus& Whence)
{
	if (!Type.IsValid())
	{
		return nullptr;
	}

	// A Named terminal is written as the name the class reaches it by, which may oblige the file to gain a `using`;
	// a literal keyword or unsupported text is written as it is. Type arguments ride in the identifier's text, as a
	// `module.name` reference does.
	const FString LeafText = GetTerminalTypeText(Reader, WriteContext, Type);
	Verse::Vst::TNodeRef<Verse::Vst::Node> Node = Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
		FULangConversionUtils::FStringToULangStr(LeafText), Whence);

	const TConstArrayView<EVerseCodeModelTypeFormer> Formers = Type.GetFormers();
	for (int32 Index = Formers.Num() - 1; Index >= 0; --Index)
	{
		switch (Formers[Index])
		{
		case EVerseCodeModelTypeFormer::Array:
		{
			const Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Wrapped = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(Node, Whence);
			Wrapped->PrependCallArgs(/*bCanFail*/ true, Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
				static_cast<uint8>(0), Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline));
			Node = Wrapped;
			break;
		}

		case EVerseCodeModelTypeFormer::Option:
		{
			const Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Wrapped = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(Node, Whence);
			Wrapped->PrependQMark(Whence);
			Node = Wrapped;
			break;
		}

		default:
		{
			// `subtype(t)` is a call: the name, constrained or not, then the bound as its one argument.
			const Verse::Vst::TNodeRef<Verse::Vst::Identifier> Callee = Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
				FULangConversionUtils::FStringToULangStr(FVerseCodeModelType::GetSubtypeMacroName(Type.GetSubtypeConstraint())), Whence);
			Callee->SetTag(Verse::Vst::PrePostCall::Op::Expression);

			const Verse::Vst::TNodeRef<Verse::Vst::Clause> Arguments = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
				static_cast<uint8>(Verse::Vst::PrePostCall::Op::SureCall), Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
			Arguments->AppendChild(Node);

			const Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Call = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(Whence);
			Call->AppendChild(Callee);
			Call->AppendChild(Arguments);
			Node = Call;
			break;
		}
		}
	}

	return Node;
}

/** Whether a declaration writes `= value` after its type: one the source gives an initializer, or one a value was authored on since. */
static bool WritesInitializer(const FVerseCodeModelField& Field, const FVerseCodeModelValue& Value)
{
	// A value authored on a declaration the source gives none still is, but not once RemoveInitializer has taken the source's value off.
	return Field.GetInitializer() == EVerseCodeModelFieldInitializer::Declared
		|| (Value.IsEdited() && FModelBuilder::GetFieldSourceInitializer(Field) == EVerseCodeModelFieldInitializer::Missing);
}

/**
 * Builds the `using { /module }` that brings a name written below into scope.
 *
 * `using` is a macro rather than a keyword - there is no res_using in vsyntax - and the clause form is
 * what makes the printer wrap the path in braces.
 */
static Verse::Vst::TNodeRef<Verse::Vst::Macro> MakeUsingNode(const FString& ModulePath)
{
	const Verse::SLocus Whence = Verse::NullWhence();

	Verse::Vst::TNodeRef<Verse::Vst::Macro> UsingNode = Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
		Whence,
		Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(uLang::CUTF8String("using"), Whence),
		Verse::Vst::ClauseArray{Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
			Verse::Vst::TNodeRef<Verse::Vst::PathLiteral>::New(
				FULangConversionUtils::FStringToULangStr(ModulePath), Whence).As<Verse::Vst::Node>(),
			Whence,
			Verse::Vst::Clause::EForm::NoSemicolonOrNewline)});

	UsingNode->SetNumNewLinesAfter(1);
	return UsingNode;
}

UE::Core::FVersePath FWriter::ToProgramVersePath(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	return CodeModel.Renames->ToProgramVersePath(VersePath);
}

const UE::Core::FVersePath* FWriter::FindRenamedClassPath(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ProgramVersePath)
{
	return CodeModel.Renames->FindRenamedClassPath(ProgramVersePath);
}

bool FWriter::IsUsingNode(const Verse::Vst::Node& Node)
{
	if (Node.GetElementType() != Verse::Vst::NodeType::Macro || Node.GetChildCount() == 0)
	{
		return false;
	}

	const Verse::Vst::Node& MacroName = *Node.GetChildren()[0];
	return MacroName.GetElementType() == Verse::Vst::NodeType::Identifier
		&& MacroName.As<Verse::Vst::Identifier>()._OriginalCode == uLang::GetReservedSymbol(uLang::EReservedSymbol::Using);
}

/**
 * Adds the `using` declarations the written names need, after the last one the file already has.
 */
static void ApplyUsingInserts(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const TArray<FString>& RequiredUsings)
{
	int32 InsertIndex = 0;
	for (int32 Index = 0; Index < Clone->GetChildCount(); ++Index)
	{
		if (FWriter::IsUsingNode(*Clone->GetChildren()[Index]))
		{
			InsertIndex = Index + 1;
		}
	}

	for (const FString& ModulePath : RequiredUsings)
	{
		UE_LOGF(LogVerseCodeModel, Log, "Adding `using { %ls }`.", *ModulePath);
		Clone->AppendChildAt(MakeUsingNode(ModulePath), InsertIndex);
		++InsertIndex;
	}
}

static bool IsAccessStated(const FVerseCodeModelMember& Member)
{
	return Member.GetAccess().IsExplicitInSource() || Member.GetAccess().IsChanged();
}

/** A member's attributes as a declaration written whole spells them; false when the arguments of one cannot be written. */
static bool MakeMemberAttributeTexts(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelMember& Member,
	TArray<FPendingAttributeText>& OutAttributes)
{
	for (const FVerseCodeModelAttribute& Attribute : Member.GetAttributes())
	{
		FPendingAttributeText& Text = OutAttributes.AddDefaulted_GetRef();
		if (const FVerseCodeModelArchetypeValue* Arguments = CastNode<FVerseCodeModelArchetypeValue>(Attribute.Value.Get()))
		{
			const FString DisplayPath = FString::Printf(TEXT("%s@%s"), *Member.GetName().ToString(), *GetVersePathLeaf(Attribute.VersePath));
			Text.ArgumentsNode = MakeArchetypeValueNode(Reader, WriteContext, *Arguments, DisplayPath, Verse::NullWhence());
			if (!Text.ArgumentsNode)
			{
				return false;
			}
			continue;
		}

		Text.NameText = GetReference(Reader, WriteContext, Attribute.VersePath);
		Text.Argument = Attribute.Argument;
	}

	return true;
}

/** Insert's declaration, everything but where it goes: written whole from Field, whose value is FieldValue. */
static bool FillFieldDeclarationInsert(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelField& Field,
	const FVerseCodeModelValue& FieldValue,
	FPendingFieldDeclarationInsert& Insert);

static bool CollectFieldDeclarationInsert(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelClass& Class,
	const FVerseCodeModelField& Field,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingFieldDeclarationInsert>& OutInserts)
{
	const FString FieldName = Field.GetName().ToString();
	const TSharedPtr<const FVerseCodeModelValue> Value = Field.GetValue().Pin();
	if (!Value.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds no value to write.", *FieldName);
		return false;
	}

	if (ClassVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no class body in the source to declare '%ls' in.", *Class.GetVersePath(), *FieldName);
		return false;
	}

	FPendingFieldDeclarationInsert Insert;
	if (!MakePathToNode(*ClassVst, *Class.GetVersePath(), SnippetRoot, Insert.ClassMacroPath)
		|| !FillFieldDeclarationInsert(Reader, WriteContext, Field, *Value, Insert))
	{
		return false;
	}

	OutInserts.Emplace(MoveTemp(Insert));
	return true;
}

static bool FillFieldDeclarationInsert(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelField& Field,
	const FVerseCodeModelValue& FieldValue,
	FPendingFieldDeclarationInsert& Insert)
{
	const FString FieldName = Field.GetName().ToString();
	const FVerseCodeModelValue* Value = &FieldValue;
	Insert.Origin = Field.GetOrigin();
	Insert.Storage = Field.GetStorage();
	Insert.VarSpecifierText = GetVarSpecifierText(Field);

	Insert.TypeNode = MakeTypeNode(Reader, WriteContext, Value->GetDeclaredType(), Verse::NullWhence());
	if (!Insert.TypeNode)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared type to write.", *FieldName);
		return false;
	}

	if (WritesInitializer(Field, *Value))
	{
		Insert.ValueNode = MakeInsertValueNode(
			Reader, WriteContext, *Value, FieldName, Verse::NullWhence());
		if (!Insert.ValueNode)
		{
			return false;
		}
	}

	Insert.NameText = FieldName;

	if (!MakeMemberAttributeTexts(Reader, WriteContext, Field, Insert.Attributes))
	{
		return false;
	}

	// Ignored for an override, which takes <override> and nothing else.
	Insert.SpecifierText = IsAccessStated(Field) ? Field.GetAccess().ToText() : FString();
	Insert.bFinal = Field.IsFinal();
	Insert.bLocalizes = Value->GetDeclaredType() == FVerseCodeModelType::Message();
	return true;
}

static Verse::Vst::Node* GetSkeletonClassVst(Verse::Vst::Node& Node)
{
	if (Node.GetElementType() == Verse::Vst::NodeType::Macro)
	{
		return &Node;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.AccessChildren())
	{
		if (Verse::Vst::Node* ClassMacro = GetSkeletonClassVst(*Child))
		{
			return ClassMacro;
		}
	}

	return nullptr;
}

static FString GetClassKindKeyword(EVerseCodeModelClassKind ClassKind)
{
	switch (ClassKind)
	{
	case EVerseCodeModelClassKind::Class:
		return Private::ToFString(uLang::CUTF8String(uLang::GetReservedSymbol(uLang::EReservedSymbol::Class)));
	case EVerseCodeModelClassKind::Interface:
		return Private::ToFString(uLang::CUTF8String(uLang::GetReservedSymbol(uLang::EReservedSymbol::Interface)));
	case EVerseCodeModelClassKind::Struct:
		return Private::ToFString(uLang::CUTF8String(uLang::GetReservedSymbol(uLang::EReservedSymbol::Struct)));
	}

	checkf(false, TEXT("Unhandled EVerseCodeModelClassKind %d"), static_cast<int32>(ClassKind));
	return FString();
}

static uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ParseAddedClassSkeleton(const FVerseCodeModelClass& Class)
{
	FString SpecifiersText;
	for (const EVerseCodeModelClassSpecifier Specifier : Class.GetSpecifiers())
	{
		SpecifiersText += FString::Printf(TEXT("<%s>"), LexToString(Specifier));
	}
	SpecifiersText += Class.GetEffects().ToText();

	const FString SkeletonText = FString::Printf(TEXT("%s<public> := %s%s {}\n"),
		*GetVersePathLeaf(Class.GetVersePath()),
		*GetClassKindKeyword(Class.GetClassKind()),
		*SpecifiersText);
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Skeleton = Private::ParseVerseText(SkeletonText);
	UE_CLOGF(!Skeleton.IsSet(), LogVerseCodeModel, Log, "'%ls' does not parse as a class declaration.", *SkeletonText);
	return Skeleton;
}

/**
 * Takes a supertype out of the class declaration's super list by the class it resolves to, whatever the
 * source spells it as: bare, through its module - which is how the writer itself names a sibling module's
 * class - or with a full path.
 */
static bool CollectSupertypeRemoval(
	const FVerseCodeModelProgramReader& Reader,
	const UE::Core::FVersePath& ClassVersePath,
	const Verse::Vst::Node& ClassVst,
	const UE::Core::FVersePath& SupertypeVersePath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingPath>& OutRemovals)
{
	const uLang::CClass* Class = Reader.ResolveClass(ClassVersePath);
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	const uLang::CExprClassDefinition* ClassAst = Class != nullptr ? Class->GetAstNode() : nullptr;
	if (ClassAst == nullptr || Program == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' no longer resolves to a class declaration.", *ClassVersePath);
		return false;
	}

	for (const uLang::TSRef<uLang::CExpressionBase>& SuperAst : ClassAst->SuperTypes())
	{
		const uLang::CClass* SuperClass = Private::GetExpressionClass(*SuperAst, *Program);
		if (SuperClass == nullptr || Private::GetClassVersePath(*SuperClass) != SupertypeVersePath)
		{
			continue;
		}

		// A qualified spelling maps the expression to a node inside the entry, so this climbs to the entry
		// itself: the super clause's own child, whose grandparent is the class macro.
		const Verse::Vst::Node* SuperVst = SuperAst->GetMappedVstNode();
		while (SuperVst != nullptr && SuperVst->GetParent() != nullptr && SuperVst->GetParent()->GetParent() != &ClassVst)
		{
			SuperVst = SuperVst->GetParent();
		}

		if (SuperVst == nullptr || SuperVst->GetParent() == nullptr)
		{
			break;
		}

		return CollectRemoval(*SuperVst, SupertypeVersePath.ToString(), SnippetRoot, OutRemovals);
	}

	UE_LOGF(LogVerseCodeModel, Log,
		"'%ls' is not named in the class declaration's supertypes, so it cannot be taken out.", *SupertypeVersePath);
	return false;
}

static bool CollectSupertypeWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	FPendingSupertypeWrite Write;
	int32 RemovedNum = 0;

	for (const FVerseCodeModelSupertype& Supertype : Class.GetSupertypes())
	{
		switch (Supertype.WriteIntent)
		{
		case EVerseCodeModelWriteIntent::Insert:
			Write.NamesToAdd.Emplace(GetTerminalTypeText(Reader, WriteContext, Supertype.Type));
			break;

		case EVerseCodeModelWriteIntent::Remove:
			if (ClassVst != nullptr
				&& !CollectSupertypeRemoval(Reader, Private::GetProgramVersePath(Class), *ClassVst, Supertype.GetVersePath(), SnippetRoot, OutWrites.Removals))
			{
				return false;
			}

			++RemovedNum;
			break;

		case EVerseCodeModelWriteIntent::Keep:
			break;
		}
	}

	if (Write.NamesToAdd.IsEmpty() && RemovedNum == 0)
	{
		return true;
	}

	if (ClassVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log,
			"'%ls' has no class declaration in the source to write its supertypes to.", *Class.GetVersePath());
		return false;
	}

	if (!MakePathToNode(*ClassVst, *Class.GetVersePath(), SnippetRoot, Write.ClassMacroPath))
	{
		return false;
	}

	OutWrites.SupertypeWrites.Emplace(MoveTemp(Write));
	return true;
}

/**
 * The clause a compiled `@attribute` is written in. The holder rather than the expression: taking the expression alone
 * would leave a bare `@` behind.
 */
static const Verse::Vst::Node* GetAttributeHolderVst(const uLang::SAttribute& Attribute)
{
	for (const Verse::Vst::Node* Node = Attribute._Expression->GetMappedVstNode(); Node != nullptr; Node = Node->GetParent())
	{
		if (Node->GetElementType() == Verse::Vst::NodeType::Clause
			&& Node->As<Verse::Vst::Clause>().GetForm() == Verse::Vst::Clause::EForm::IsPrependAttributeHolder)
		{
			return Node;
		}
	}

	return nullptr;
}

/** What a compiled `@attribute`'s arguments are written as: the `{...}` itself, or the argument of the constructor call. Null for a bare one. */
static const uLang::CExpressionBase* GetAttributeValueAst(const uLang::SAttribute& Attribute)
{
	const uLang::CExpressionBase& Expression = *Attribute._Expression;
	if (Expression.GetNodeType() == uLang::EAstNodeType::Invoke_ArchetypeInstantiation)
	{
		return &Expression;
	}

	if (Expression.GetNodeType() == uLang::EAstNodeType::Invoke_Invocation)
	{
		return &Private::GetAuthoredValueExpression(*static_cast<const uLang::CExprInvocation&>(Expression).GetArgument());
	}

	return nullptr;
}

/** The form an `@attribute` is written in. */
enum class EAttributeForm : uint8
{
	/** `@name` */
	Bare,
	/** `@name(...)`, through a constructor. */
	Call,
	/** `@name{...}`, an archetype of the attribute class. */
	Braced
};

static EAttributeForm GetAttributeForm(const FVerseCodeModelAttribute& Attribute)
{
	if (Attribute.VersePath == Attribute.ClassVersePath && CastNode<FVerseCodeModelArchetypeValue>(Attribute.Value.Get()) != nullptr)
	{
		return EAttributeForm::Braced;
	}

	return Attribute.Argument.IsSet() || Attribute.Value.IsValid() ? EAttributeForm::Call : EAttributeForm::Bare;
}

static EAttributeForm GetAttributeForm(const uLang::SAttribute& Compiled)
{
	switch (Compiled._Expression->GetNodeType())
	{
	case uLang::EAstNodeType::Invoke_ArchetypeInstantiation:
		return EAttributeForm::Braced;

	case uLang::EAstNodeType::Invoke_Invocation:
		return EAttributeForm::Call;

	default:
		return EAttributeForm::Bare;
	}
}

/**
 * The compiled `@attribute` the source writes for SourceAttribute on Definition: of the same class, in the same form and,
 * for `@name("...")`, with the same text. Found by the class its expression resolves to, whatever the source spells it as.
 * Trap: two `@name{...}` of one class on a declaration are not told apart, and the first is the one found.
 */
static const uLang::SAttribute* FindCompiledAttribute(
	const FVerseCodeModelProgramReader& Reader,
	const uLang::CDefinition* Definition,
	const FVerseCodeModelAttribute& SourceAttribute)
{
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	if (Definition == nullptr || Program == nullptr)
	{
		return nullptr;
	}

	// Kept for a declaration whose attribute the model reads in another form than the source writes it in.
	const uLang::SAttribute* FirstOfClass = nullptr;
	const EAttributeForm Form = GetAttributeForm(SourceAttribute);
	for (const uLang::SAttribute& Compiled : Definition->GetPrototypeDefinition()->GetAttributes()._Attributes)
	{
		const uLang::CClass* AttributeClass = Compiled._Type == uLang::SAttribute::EType::Attribute
			? Private::GetExpressionClass(*Compiled._Expression, *Program)
			: nullptr;
		if (AttributeClass == nullptr || Private::GetClassVersePath(*AttributeClass) != SourceAttribute.ClassVersePath)
		{
			continue;
		}

		if (FirstOfClass == nullptr)
		{
			FirstOfClass = &Compiled;
		}

		const uLang::TOptional<uLang::CUTF8String> TextValue = Compiled.GetTextValue();
		const bool bIsSameText = !SourceAttribute.Argument.IsSet()
			|| (TextValue.IsSet() && Private::ToFString(*TextValue).Equals(*SourceAttribute.Argument, ESearchCase::CaseSensitive));
		if (GetAttributeForm(Compiled) == Form && bIsSameText)
		{
			return &Compiled;
		}
	}

	return FirstOfClass;
}

/** How the `@attribute` a save inserts is named. */
enum class EAttributeNaming : uint8
{
	/** By its class, with no argument but an archetype's: what a class's attribute is added as. */
	Class,
	/** By what the model names, a constructor's `@name("...")` included: what a member's is added as. */
	Named
};

/** An attribute written before DeclarationVst, whether the source's declaration or a skeleton's. */
static bool CollectAttributeInsert(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FString& DisplayPath,
	const FVerseCodeModelAttribute& Attribute,
	EAttributeNaming Naming,
	const Verse::Vst::Node* DeclarationVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (DeclarationVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declaration in the source to write it before.", *DisplayPath);
		return false;
	}

	FPendingAttributeInsert Insert;
	if (const FVerseCodeModelArchetypeValue* Arguments = CastNode<FVerseCodeModelArchetypeValue>(Attribute.Value.Get()))
	{
		Insert.ArgumentsNode = MakeArchetypeValueNode(Reader, WriteContext, *Arguments, DisplayPath, Verse::NullWhence());
		if (!Insert.ArgumentsNode)
		{
			return false;
		}
	}
	else if (Naming == EAttributeNaming::Class)
	{
		Insert.NameText = GetReference(Reader, WriteContext, Attribute.ClassVersePath);
	}
	else
	{
		Insert.NameText = GetReference(Reader, WriteContext, Attribute.VersePath);
		Insert.Argument = Attribute.Argument;
	}

	if (!MakePathToNode(*DeclarationVst, *DisplayPath, SnippetRoot, Insert.DeclarationPath))
	{
		return false;
	}

	OutWrites.AttributeInserts.Emplace(MoveTemp(Insert));
	return true;
}

/**
 * The writes that take a kept declaration's attributes from what the source writes to what it holds. Only the ones that
 * differ are touched, so an attribute whose arguments the model cannot spell stays as the source writes it.
 *
 * @param Definition		The compiled declaration, whose attributes the source's are found among; may be null.
 * @param DeclarationVst	What an added attribute is written before; null where the source has no declaration.
 */
static bool CollectAttributeWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FString& OwnerText,
	const FVerseCodeModelAttributeList& AttributeList,
	EAttributeNaming Naming,
	const uLang::CDefinition* Definition,
	const Verse::Vst::Node* DeclarationVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const auto IsWrittenIn = [](const TArray<FVerseCodeModelAttribute>& Attributes, const FVerseCodeModelAttribute& Attribute)
	{
		return Attributes.ContainsByPredicate([&Attribute](const FVerseCodeModelAttribute& Candidate)
			{
				return Candidate.IsWrittenAs(Attribute);
			});
	};

	for (const FVerseCodeModelAttribute& SourceAttribute : AttributeList.SourceAttributes)
	{
		if (IsWrittenIn(AttributeList.Attributes, SourceAttribute))
		{
			continue;
		}

		const FString DisplayPath = FString::Printf(TEXT("%s@%s"), *OwnerText, *GetVersePathLeaf(SourceAttribute.VersePath));
		const uLang::SAttribute* Compiled = FindCompiledAttribute(Reader, Definition, SourceAttribute);
		const Verse::Vst::Node* HolderVst = Compiled != nullptr ? GetAttributeHolderVst(*Compiled) : nullptr;
		if (HolderVst == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not written in the source, so it cannot be taken out.", *DisplayPath);
			return false;
		}

		if (!CollectRemoval(*HolderVst, DisplayPath, SnippetRoot, OutWrites.Removals))
		{
			return false;
		}
	}

	for (const FVerseCodeModelAttribute& Attribute : AttributeList.Attributes)
	{
		const FString DisplayPath = FString::Printf(TEXT("%s@%s"), *OwnerText, *GetVersePathLeaf(Attribute.VersePath));
		if (!IsWrittenIn(AttributeList.SourceAttributes, Attribute))
		{
			if (!CollectAttributeInsert(Reader, WriteContext, DisplayPath, Attribute, Naming, DeclarationVst, SnippetRoot, OutWrites))
			{
				return false;
			}

			continue;
		}

		// The arguments the source writes are patched where they are.
		if (!Attribute.Value.IsValid() || !Attribute.Value->IsModified())
		{
			continue;
		}

		const uLang::SAttribute* Compiled = FindCompiledAttribute(Reader, Definition, Attribute);
		const uLang::CExpressionBase* ValueAst = Compiled != nullptr ? GetAttributeValueAst(*Compiled) : nullptr;
		if (ValueAst == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no arguments in the source to write to.", *DisplayPath);
			return false;
		}

		if (!CollectValueWrites(Reader, WriteContext, *Attribute.Value, *ValueAst, DisplayPath, SnippetRoot, OutWrites))
		{
			return false;
		}
	}

	return true;
}

static bool CollectFieldAttributeWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelField& Field,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	return CollectAttributeWrites(
		Reader, WriteContext, Field.GetName().ToString(), FModelBuilder::GetMemberAttributeList(Field), EAttributeNaming::Named,
		Reader.ResolveField(Field.GetSourceVersePath()), GetFieldVst(Reader, Field.GetSourceVersePath()), SnippetRoot, OutWrites);
}

/** Attribute written before the `name := class` definition, the macro's parent, whether the source's or a skeleton's. */
static bool CollectClassAttributeInsert(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelClass& Class,
	const FVerseCodeModelAttribute& Attribute,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const FString DisplayPath = FString::Printf(TEXT("%s@%s"), *Class.GetVersePath(), *GetVersePathLeaf(Attribute.ClassVersePath));
	return CollectAttributeInsert(
		Reader, WriteContext, DisplayPath, Attribute, EAttributeNaming::Class,
		ClassVst != nullptr ? GetClassDeclarationVst(*ClassVst) : nullptr, SnippetRoot, OutWrites);
}

static bool CollectClassAttributeWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const uLang::CClass* Compiled = Reader.ResolveClass(Class.GetVersePath());
	return CollectAttributeWrites(
		Reader, WriteContext, Class.GetVersePath().ToString(), FModelBuilder::GetClassAttributeList(Class), EAttributeNaming::Class,
		Compiled != nullptr ? Compiled->Definition() : nullptr, ClassVst != nullptr ? GetClassDeclarationVst(*ClassVst) : nullptr, SnippetRoot, OutWrites);
}

static bool CollectRemovedMemberDeclarations(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingPath>& OutRemovals)
{
	const uLang::CClass* SourceClass = Reader.ResolveClass(Private::GetProgramVersePath(Class));
	if (SourceClass == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' no longer resolves to a class.", *Class.GetVersePath());
		return false;
	}

	TSet<FName> RetainedFieldNames;
	RetainedFieldNames.Reserve(Class.GetFields().Num());
	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields())
	{
		// Only a field the source declares and should keep declaring, which a retype does: it rewrites that
		// declaration rather than dropping it. One whose declaration is on its way out is deliberately
		// left out, so the walk below finds its definition unretained and takes it out - that is how a
		// dropped override is written, with the field itself staying in the model to inherit the
		// declaration it shadowed.
		if (FModelBuilder::IsFieldDeclarationKept(*Field))
		{
			RetainedFieldNames.Add(FModelBuilder::GetMemberSourceName(*Field));
		}
	}

	for (const uLang::TSRef<uLang::CDefinition>& Definition : SourceClass->GetDefinitions())
	{
		const uLang::CDataDefinition* SourceField = Definition->AsNullable<uLang::CDataDefinition>();
		if (SourceField == nullptr)
		{
			continue;
		}

		const FName FieldName(*Private::ToFString(SourceField->AsNameCString()));
		if (RetainedFieldNames.Contains(FieldName))
		{
			continue;
		}

		const uLang::CExprDefinition* FieldAst = SourceField->GetAstNode();
		const Verse::Vst::Node* FieldVst = FieldAst != nullptr ? FieldAst->GetMappedVstNode() : nullptr;
		if (FieldVst == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has nothing in the source to remove.", *FieldName.ToString());
			return false;
		}

		if (!CollectRemoval(*FieldVst, FieldName.ToString(), SnippetRoot, OutRemovals))
		{
			return false;
		}
	}

	TSet<TPair<FName, FString>> RetainedFunctions;
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions())
	{
		const EVerseCodeModelWriteIntent Intent = FModelBuilder::GetMemberWriteIntent(*Function);
		if (Intent == EVerseCodeModelWriteIntent::Keep || Intent == EVerseCodeModelWriteIntent::Rewrite)
		{
			RetainedFunctions.Add(TPair<FName, FString>(FModelBuilder::GetMemberSourceName(*Function), Function->GetSignature()));
		}
	}

	// Only what the model holds is up for removal: a function it left out - an accessor, one without a syntax
	// tree - is not in this list, so the source keeps it whatever the class says.
	TArray<const uLang::CFunction*> ModeledFunctions;
	Private::CollectModeledFunctions(*SourceClass, ModeledFunctions);

	for (const uLang::CFunction* SourceFunction : ModeledFunctions)
	{
		const FName FunctionName(*Private::ToFString(SourceFunction->AsNameCString()));
		if (RetainedFunctions.Contains(TPair<FName, FString>(FunctionName, Private::GetFunctionSignature(*SourceFunction))))
		{
			continue;
		}

		if (!CollectRemoval(*SourceFunction->GetAstNode()->GetMappedVstNode(), FunctionName.ToString(), SnippetRoot, OutRemovals))
		{
			return false;
		}
	}

	return true;
}

static bool CollectFieldRename(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelField& Field,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingAtomPatch>& OutPatches)
{
	const FName SourceName = FModelBuilder::GetMemberSourceName(Field);
	if (Field.GetName().IsEqual(SourceName, ENameCase::CaseSensitive))
	{
		return true;
	}

	const FString SourceNameText = SourceName.ToString();
	const Verse::Vst::Node* FieldVst = GetFieldVst(Reader, Field.GetSourceVersePath());
	const Verse::Vst::Node* NameVst = FieldVst != nullptr ? FWriter::GetDeclaredNameVst(*FieldVst) : nullptr;
	if (NameVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared name in the source to rename.", *SourceNameText);
		return false;
	}

	FPendingAtomPatch Patch;
	if (!MakePathToNode(*NameVst, *SourceNameText, SnippetRoot, Patch.Path))
	{
		return false;
	}

	Patch.Text = Field.GetName().ToString();
	OutPatches.Emplace(MoveTemp(Patch));
	return true;
}

static bool CollectFunctionRename(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelFunction& Function,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingAtomPatch>& OutPatches)
{
	const FName SourceName = FModelBuilder::GetMemberSourceName(Function);
	if (Function.GetName().IsEqual(SourceName, ENameCase::CaseSensitive))
	{
		return true;
	}

	const FString SourceNameText = SourceName.ToString();
	const Verse::Vst::Node* FunctionVst = GetFunctionVst(Reader, Function);
	const Verse::Vst::Node* NameVst = FunctionVst != nullptr ? Private::GetFunctionNameVst(*FunctionVst) : nullptr;
	if (NameVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared name in the source to rename.", *SourceNameText);
		return false;
	}

	FPendingAtomPatch Patch;
	if (!MakePathToNode(*NameVst, *SourceNameText, SnippetRoot, Patch.Path))
	{
		return false;
	}

	Patch.Text = Function.GetName().ToString();
	OutPatches.Emplace(MoveTemp(Patch));
	return true;
}

/**
 * The name a parametric class is declared under, `name(t:type) := class:`: the callee of the call on the left of its
 * definition, which has no type after it as a function's has. Null for any other declaration.
 */
static const Verse::Vst::Node* GetParametricClassNameVst(const Verse::Vst::Node& DeclarationVst)
{
	if (DeclarationVst.GetElementType() != Verse::Vst::NodeType::Definition || DeclarationVst.GetChildCount() == 0)
	{
		return nullptr;
	}

	const Verse::Vst::Node& Declared = *DeclarationVst.GetChildren()[0];
	if (Declared.GetElementType() != Verse::Vst::NodeType::PrePostCall || Declared.GetChildCount() == 0)
	{
		return nullptr;
	}

	const Verse::Vst::Node& Callee = *Declared.GetChildren()[0];
	return Callee.GetElementType() == Verse::Vst::NodeType::Identifier ? &Callee : nullptr;
}

/** Nothing for a class still at its compiled path. */
static bool CollectClassRename(
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node& ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingAtomPatch>& OutPatches)
{
	const UE::Core::FVersePath& SourceVersePath = Class.GetSourceVersePath();
	if (!SourceVersePath.IsValid() || SourceVersePath == Class.GetVersePath())
	{
		return true;
	}

	const Verse::Vst::Node* DeclarationVst = GetClassDeclarationVst(ClassVst);
	const Verse::Vst::Node* NameVst = DeclarationVst != nullptr ? FWriter::GetDeclaredNameVst(*DeclarationVst) : nullptr;
	if (NameVst == nullptr && DeclarationVst != nullptr)
	{
		NameVst = GetParametricClassNameVst(*DeclarationVst);
	}

	if (NameVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared name in the source to rename.", *SourceVersePath);
		return false;
	}

	FPendingAtomPatch Patch;
	if (!MakePathToNode(*NameVst, *SourceVersePath.ToString(), SnippetRoot, Patch.Path))
	{
		return false;
	}

	Patch.Text = GetVersePathLeaf(Class.GetVersePath());
	OutPatches.Emplace(MoveTemp(Patch));
	return true;
}

/** The last identifier under Node spelled Text, itself included, or null: the name a dotted spelling ends on. */
static const Verse::Vst::Node* FindLastIdentifierVst(const Verse::Vst::Node& Node, const FString& Text)
{
	for (int32 Index = Node.GetChildCount() - 1; Index >= 0; --Index)
	{
		if (const Verse::Vst::Node* Found = FindLastIdentifierVst(*Node.GetChildren()[Index], Text))
		{
			return Found;
		}
	}

	return Node.GetElementType() == Verse::Vst::NodeType::Identifier && Private::ToFString(Node.As<Verse::Vst::Identifier>()._OriginalCode) == Text
		? &Node
		: nullptr;
}

/**
 * The identifiers under a compiled AST that resolve to a class or a member renamed since the build, each with the syntax
 * node spelling it. A use of an override is a use of the renamed member.
 */
struct FRenamedReferenceVisitor final : uLang::SAstVisitor
{
	FRenamedReferenceVisitor(const uLang::CSemanticProgram& InProgram, const TMap<UE::Core::FVersePath, FString>& InNewClassNames, const TMap<const uLang::CDefinition*, FString>& InNewMemberNames)
		: Program(InProgram)
		, NewClassNames(InNewClassNames)
		, NewMemberNames(InNewMemberNames)
	{
	}

	virtual void Visit(const char* FieldName, uLang::CAstNode& AstNode) override
	{
		Handle(AstNode);
	}

	virtual void VisitElement(uLang::CAstNode& AstNode) override
	{
		Handle(AstNode);
	}

	void Handle(const uLang::CAstNode& AstNode)
	{
		const uLang::CExpressionBase* Expression = AstNode.AsExpression();
		const Verse::Vst::Node* Vst = Expression != nullptr ? Expression->GetMappedVstNode() : nullptr;

		if (AstNode.GetNodeType() == uLang::EAstNodeType::Identifier_Class)
		{
			const uLang::CClass* Class = static_cast<const uLang::CExprIdentifierClass&>(AstNode).GetClass(Program);
			const FString* NewName = Class != nullptr ? NewClassNames.Find(Private::GetClassVersePath(*Class)) : nullptr;
			if (NewName != nullptr && Vst != nullptr)
			{
				// A qualified spelling maps to the whole `module.name`.
				Add(Private::FindIdentifierVst(*Vst, Private::ToFString(Class->AsNameCString())), *NewName);
			}
		}
		else if (AstNode.GetNodeType() == uLang::EAstNodeType::Identifier_Data)
		{
			AddMember(static_cast<const uLang::CExprIdentifierData&>(AstNode)._DataDefinition.GetBaseOverriddenDefinition(), Vst);
		}
		else if (AstNode.GetNodeType() == uLang::EAstNodeType::Identifier_Function)
		{
			AddMember(static_cast<const uLang::CExprIdentifierFunction&>(AstNode)._Function.GetBaseOverriddenDefinition(), Vst);
		}
		else if (AstNode.GetNodeType() == uLang::EAstNodeType::Invoke_ArchetypeInstantiation)
		{
			// `type{Member := Value}`: the member named on the left maps to no syntax of its own, so it is found on the
			// left of the argument's.
			for (const uLang::TSRef<uLang::CExpressionBase>& Argument : static_cast<const uLang::CExprArchetypeInstantiation&>(AstNode).Arguments())
			{
				if (Argument->GetNodeType() != uLang::EAstNodeType::Definition)
				{
					continue;
				}

				const uLang::CExprDefinition& Assignment = static_cast<const uLang::CExprDefinition&>(*Argument);
				const uLang::CExpressionBase* Element = Assignment.Element().Get();
				const Verse::Vst::Node* ArgumentVst = Assignment.GetMappedVstNode();
				if (Element == nullptr || Element->GetNodeType() != uLang::EAstNodeType::Identifier_Data || ArgumentVst == nullptr || ArgumentVst->GetChildCount() == 0)
				{
					continue;
				}

				const uLang::CDefinition& Member = static_cast<const uLang::CExprIdentifierData&>(*Element)._DataDefinition.GetBaseOverriddenDefinition();
				if (const FString* NewName = NewMemberNames.Find(&Member))
				{
					Add(Private::FindIdentifierVst(*ArgumentVst->GetChildren()[0], Private::ToFString(Member.AsNameCString())), *NewName);
				}
			}
		}

		AstNode.VisitChildren(*this);
	}

	void AddMember(const uLang::CDefinition& Definition, const Verse::Vst::Node* Vst)
	{
		const FString* NewName = NewMemberNames.Find(&Definition);
		if (NewName != nullptr && Vst != nullptr)
		{
			// A use read through something maps to the whole `context.name`, which ends on the member's name.
			Add(FindLastIdentifierVst(*Vst, Private::ToFString(Definition.AsNameCString())), *NewName);
		}
	}

	void Add(const Verse::Vst::Node* IdentifierVst, const FString& NewName)
	{
		bool bSeenAlready = false;
		if (IdentifierVst != nullptr)
		{
			Seen.Add(IdentifierVst, &bSeenAlready);
		}
		if (IdentifierVst != nullptr && !bSeenAlready)
		{
			Found.Emplace(IdentifierVst, NewName);
		}
	}

	const uLang::CSemanticProgram& Program;

	/** The new name by the renamed class's compiled path. */
	const TMap<UE::Core::FVersePath, FString>& NewClassNames;

	/** The new name by the renamed member's compiled definition, the one its overrides lead back to. */
	const TMap<const uLang::CDefinition*, FString>& NewMemberNames;

	TArray<TPair<const Verse::Vst::Node*, FString>> Found;

	TSet<const Verse::Vst::Node*> Seen;
};

/**
 * The renames no build has seen that the kept declarations of Class may spell: the renamed classes it was recorded to
 * name and its own former name, and the renamed members it was recorded to use and its own.
 */
static void CollectPendingRenames(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	TMap<UE::Core::FVersePath, FString>& OutNewClassNames,
	TMap<const uLang::CDefinition*, FString>& OutNewMemberNames)
{
	const FVerseCodeModel* CodeModel = Class.GetCodeModel();
	if (CodeModel == nullptr)
	{
		return;
	}

	const auto AddMember = [&Reader, &OutNewMemberNames](const FVerseCodeModelMember& Member)
	{
		const UE::Core::FVersePath SourceVersePath = Member.GetSourceVersePath();
		if (!SourceVersePath.IsValid() || Member.GetName().ToString().Equals(GetVersePathLeaf(SourceVersePath), ESearchCase::CaseSensitive))
		{
			return;
		}

		if (const FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(&Member))
		{
			if (const uLang::CFunction* Definition = Reader.ResolveFunction(SourceVersePath, Function->GetSignature()))
			{
				OutNewMemberNames.Add(&Definition->GetBaseOverriddenDefinition(), Member.GetName().ToString());
			}
		}
		else if (const uLang::CDataDefinition* Definition = Reader.ResolveField(SourceVersePath))
		{
			OutNewMemberNames.Add(&Definition->GetBaseOverriddenDefinition(), Member.GetName().ToString());
		}
	};
	const auto AddMembersAt = [&AddMember](const FVerseCodeModelClass& Owner, const UE::Core::FVersePath& MemberProgramVersePath)
	{
		for (const TSharedRef<const FVerseCodeModelField>& Field : Owner.GetFields())
		{
			if (!MemberProgramVersePath.IsValid() || Field->GetSourceVersePath() == MemberProgramVersePath)
			{
				AddMember(*Field);
			}
		}
		for (const TSharedRef<const FVerseCodeModelFunction>& Function : Owner.GetFunctions())
		{
			if (!MemberProgramVersePath.IsValid() || Function->GetSourceVersePath() == MemberProgramVersePath)
			{
				AddMember(*Function);
			}
		}
	};

	const auto AddClass = [&Reader, &OutNewClassNames, &OutNewMemberNames](const UE::Core::FVersePath& ProgramVersePath, const FString& NewName)
	{
		OutNewClassNames.Add(ProgramVersePath, NewName);

		// A parametric class is named through the function taking its type parameters, which has the class's name and path.
		const uLang::CDefinition* Definition = Reader.ResolveDefinition(ProgramVersePath);
		if (const uLang::CFunction* TypeFunction = Definition != nullptr ? Definition->AsNullable<uLang::CFunction>() : nullptr)
		{
			OutNewMemberNames.Add(&TypeFunction->GetBaseOverriddenDefinition(), NewName);
		}
	};

	for (const UE::Core::FVersePath& ProgramVersePath : FModelBuilder::GetRenamedReferences(Class))
	{
		if (const UE::Core::FVersePath* CurrentVersePath = FWriter::FindRenamedClassPath(*CodeModel, ProgramVersePath))
		{
			AddClass(ProgramVersePath, GetVersePathLeaf(*CurrentVersePath));
		}
		// Through FindClass, which answers the path a renamed class was built under.
		else if (const TSharedPtr<const FVerseCodeModelClass> Owner = CodeModel->Held().FindClass(GetVersePathParent(ProgramVersePath)).Pin())
		{
			AddMembersAt(*Owner, ProgramVersePath);
		}
	}
	if (Class.GetSourceVersePath().IsValid() && Class.GetSourceVersePath() != Class.GetVersePath())
	{
		AddClass(Class.GetSourceVersePath(), GetVersePathLeaf(Class.GetVersePath()));
	}
	AddMembersAt(Class, UE::Core::FVersePath());
}

/**
 * Visits the declarations of Class a save leaves in place: its super list, and the fields, functions and block clauses
 * it keeps.
 *
 * @param bWithMovedBlockClauses	Also the unedited block clauses the model moved: for asking whether the class uses a
 *									name, not for patching the places.
 */
static bool VisitKeptDeclarations(const FVerseCodeModelProgramReader& Reader, const FVerseCodeModelClass& Class, FRenamedReferenceVisitor& Visitor, bool bWithMovedBlockClauses = false)
{
	const uLang::CClass* SourceClass = Reader.ResolveClass(Private::GetProgramVersePath(Class));
	const uLang::CExprClassDefinition* ClassAst = SourceClass != nullptr ? SourceClass->GetAstNode() : nullptr;
	if (ClassAst == nullptr)
	{
		return false;
	}

	for (const uLang::TSRef<uLang::CExpressionBase>& SuperAst : ClassAst->SuperTypes())
	{
		Visitor.Handle(*SuperAst);
	}

	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields())
	{
		if (FModelBuilder::GetMemberWriteIntent(*Field) != EVerseCodeModelWriteIntent::Keep)
		{
			continue;
		}

		const uLang::CDataDefinition* Definition = Reader.ResolveField(Field->GetSourceVersePath());
		if (const uLang::CExprDefinition* FieldAst = Definition != nullptr ? Definition->GetAstNode() : nullptr)
		{
			Visitor.Handle(*FieldAst);
		}
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions())
	{
		if (FModelBuilder::GetMemberWriteIntent(*Function) != EVerseCodeModelWriteIntent::Keep)
		{
			continue;
		}

		const uLang::CFunction* Definition = Reader.ResolveFunction(Function->GetSourceVersePath(), Function->GetSignature());
		if (const uLang::CExprFunctionDefinition* FunctionAst = Definition != nullptr ? Definition->GetAstNode() : nullptr)
		{
			Visitor.Handle(*FunctionAst);
		}
	}

	TArray<const uLang::CExprCodeBlock*> SourceBlockClauses;
	Private::CollectBlockClauses(*SourceClass, SourceBlockClauses);
	for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class.GetBlockClauses())
	{
		// Only a clause the save leaves in its place: any other is rewritten from the model's text, which spells the new names already.
		const int32 SourceIndex = FModelBuilder::GetBlockClauseSourceIndex(*BlockClause);
		if (BlockClause->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep && (bWithMovedBlockClauses || SourceIndex == BlockClause->GetIndex()) && SourceBlockClauses.IsValidIndex(SourceIndex))
		{
			Visitor.Handle(*SourceBlockClauses[SourceIndex]);
		}
	}

	return true;
}

/** Kept declarations only: what the save regenerates from the model spells the new names already. */
static bool CollectRenamedReferencePatches(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingAtomPatch>& OutPatches)
{
	TMap<UE::Core::FVersePath, FString> NewClassNames;
	TMap<const uLang::CDefinition*, FString> NewMemberNames;
	CollectPendingRenames(Reader, Class, NewClassNames, NewMemberNames);
	if (NewClassNames.IsEmpty() && NewMemberNames.IsEmpty())
	{
		return true;
	}

	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	if (Program == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "There is no program to find what '%ls' names in, so the renamed names it spells cannot be respelled.", *Class.GetVersePath());
		return false;
	}

	FRenamedReferenceVisitor Visitor(*Program, NewClassNames, NewMemberNames);
	if (!VisitKeptDeclarations(Reader, Class, Visitor))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' no longer resolves to a class declaration, so the renamed names it spells cannot be respelled.", *Class.GetVersePath());
		return false;
	}

	for (const TPair<const Verse::Vst::Node*, FString>& Reference : Visitor.Found)
	{
		FPendingAtomPatch Patch;
		if (!MakePathToNode(*Reference.Key, *Reference.Value, SnippetRoot, Patch.Path))
		{
			return false;
		}

		Patch.Text = Reference.Value;
		OutPatches.Emplace(MoveTemp(Patch));
	}

	return true;
}

static bool CollectFieldTypeChange(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelField& Field,
	const FVerseCodeModelValue& Value,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const FString FieldName = Field.GetName().ToString();

	const Verse::Vst::Node* FieldVst = GetFieldVst(Reader, Field.GetSourceVersePath());
	const Verse::Vst::Node* TypeSpecVst = FieldVst != nullptr ? FWriter::GetDeclaredTypeSpecVst(*FieldVst) : nullptr;
	if (TypeSpecVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared type in the source to change.", *FieldName);
		return false;
	}

	FPendingNodeReplacement TypeReplacement;
	if (!MakePathToNode(*TypeSpecVst->GetChildren()[1], *FieldName, SnippetRoot, TypeReplacement.NodePath))
	{
		return false;
	}

	TypeReplacement.Node = MakeTypeNode(Reader, WriteContext, Value.GetDeclaredType(), Verse::NullWhence());
	if (!TypeReplacement.Node)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds a value whose type cannot be written to Verse source.", *FieldName);
		return false;
	}

	// The value in the source is spelled for the old type, so it is replaced outright rather than patched -
	// and a negated literal keeps its sign in the parent, so the negation is what goes. A declaration with no
	// initializer gains one only if a value was authored: otherwise the type is the whole of the change.
	const uLang::CExpressionBase* ValueAst = GetFieldValueAst(Reader, Field.GetSourceVersePath());
	if (ValueAst == nullptr)
	{
		if (WritesInitializer(Field, Value)
			&& !CollectFieldValueInsert(Reader, WriteContext, Field, Value, SnippetRoot, OutWrites.FieldValueInserts))
		{
			return false;
		}

		OutWrites.NodeReplacements.Emplace(MoveTemp(TypeReplacement));
		return true;
	}

	const Verse::Vst::Node* ValueVst = ValueAst->GetMappedVstNode();
	if (ValueVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no literal in the source to write to.", *FieldName);
		return false;
	}

	if (IsNegatedLiteral(*ValueVst))
	{
		ValueVst = ValueVst->GetParent();
	}

	// The expression may be mapped to a node inside the value, an operand of `1 + 2` say: the value is the node the
	// declaration holds.
	while (ValueVst->GetParent() != nullptr
		&& ValueVst->GetParent() != FieldVst
		&& ValueVst->GetParent()->GetElementType() != Verse::Vst::NodeType::Clause)
	{
		ValueVst = ValueVst->GetParent();
	}

	FPendingNodeReplacement ValueReplacement;
	if (!MakePathToNode(*ValueVst, *FieldName, SnippetRoot, ValueReplacement.NodePath))
	{
		return false;
	}

	ValueReplacement.Node = MakeInsertValueNode(
		Reader, WriteContext, Value, FieldName, Verse::NullWhence());
	if (!ValueReplacement.Node)
	{
		return false;
	}

	OutWrites.NodeReplacements.Emplace(MoveTemp(TypeReplacement));
	OutWrites.NodeReplacements.Emplace(MoveTemp(ValueReplacement));
	return true;
}

static bool IsAccessSpecifierText(const FString& Text)
{
	for (int32 Index = 0; Index < static_cast<int32>(EVerseCodeModelAccess::Count); ++Index)
	{
		if (Text == LexToString(static_cast<EVerseCodeModelAccess>(Index)))
		{
			return true;
		}
	}

	return false;
}

void FWriter::AppendNameSpecifierVst(Verse::Vst::Node& NameNode, const FString& SpecifierText)
{
	AppendAccessSpecifierNode(NameNode, SpecifierText);
}

// A specifier is an identifier under the name's aux, which also holds every other specifier the
// declaration carries - <native>, <override> - so the access level is found by its word rather than by
// position. Searched rather than assumed to be directly under the aux, because the parser nests a
// holder clause per specifier and nothing promises how it groups them.
const Verse::Vst::Node* FWriter::FindAccessSpecifierVst(const Verse::Vst::Node& Node)
{
	if (Node.GetElementType() == Verse::Vst::NodeType::Identifier
		&& IsAccessSpecifierText(Private::ToFString(Node.As<Verse::Vst::Identifier>()._OriginalCode)))
	{
		return &Node;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (const Verse::Vst::Node* Found = FWriter::FindAccessSpecifierVst(*Child))
		{
			return Found;
		}
	}

	return nullptr;
}

void FWriter::CollectAccessScopesVst(const Verse::Vst::Node& SpecifierVst, TArray<FString>& OutScopes)
{
	const Verse::Vst::Node* Parent = SpecifierVst.GetParent();
	if (Parent == nullptr || Parent->GetElementType() != Verse::Vst::NodeType::Macro)
	{
		return;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Parent->GetChildren())
	{
		if (&*Child == &SpecifierVst || Child->GetElementType() != Verse::Vst::NodeType::Clause)
		{
			continue;
		}

		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Scope : Child->GetChildren())
		{
			OutScopes.Add(Private::ToFString(Verse::PrettyPrintVst(Scope)).TrimStartAndEnd());
		}
	}
}

static bool CollectFieldStorageChange(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelField& Field,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (!FModelBuilder::IsFieldStorageChanged(Field))
	{
		return true;
	}

	const FString FieldName = Field.GetName().ToString();

	const Verse::Vst::Node* FieldVst = GetFieldVst(Reader, Field.GetSourceVersePath());
	const Verse::Vst::Node* NameVst = FieldVst != nullptr ? FWriter::GetDeclaredNameVst(*FieldVst) : nullptr;
	if (NameVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared name in the source to make var.", *FieldName);
		return false;
	}

	const Verse::Vst::Node* Parent = NameVst->GetParent();
	const bool bSourceIsVar = Parent != nullptr && Parent->GetElementType() == Verse::Vst::NodeType::Mutation;
	if (bSourceIsVar == (Field.GetStorage() == EVerseCodeModelFieldStorage::Var))
	{
		return true;
	}

	FPendingStorageChange Change;
	Change.Storage = Field.GetStorage();
	Change.VarSpecifierText = GetVarSpecifierText(Field);
	if (!MakePathToNode(bSourceIsVar ? *Parent : *NameVst, *FieldName, SnippetRoot, Change.NodePath))
	{
		return false;
	}

	OutWrites.StorageChanges.Emplace(MoveTemp(Change));
	return true;
}

/** The writes that take a member's access level from what the source states to Access, given its declared name's node. */
static bool CollectAccessChange(
	const Verse::Vst::Node& NameVst,
	const FVerseCodeModelAccess& Access,
	const FString& MemberName,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	// The level with the modules a scoped one names, as one word: the specifier is one identifier to the tree.
	const FString SpecifierText = Access.ToText();
	const bool bAccessExplicitInSource = Access.IsExplicitInSource();

	// The one the source already states, which is what makes this a rewrite of a word rather than the
	// addition of a specifier. Asked of the tree rather than of the member, so that a declaration whose
	// specifier the model did not see cannot be given a second one.
	const Verse::Vst::Node* SpecifierVst =
		NameVst.GetAux().IsValid() ? FWriter::FindAccessSpecifierVst(*NameVst.GetAux()) : nullptr;

	if (SpecifierVst == nullptr)
	{
		UE_CLOGF(bAccessExplicitInSource, LogVerseCodeModel, Log,
			"'%ls' states an access level that is not in its declaration's specifiers; adding one.", *MemberName);

		FPendingAccessSpecifierInsert Insert;
		if (!MakePathToNode(NameVst, *MemberName, SnippetRoot, Insert.NamePath))
		{
			return false;
		}

		Insert.SpecifierText = SpecifierText;
		OutWrites.AccessSpecifierInserts.Emplace(MoveTemp(Insert));
		return true;
	}

	// A scoped level the source states is a macro, the word with its module list as a clause beside it: patching the
	// word alone would leave the source's list after whatever level is written, `private{/a}` or `scoped{/b}{/a}`.
	const Verse::Vst::Node* SpecifierMacroVst = SpecifierVst->GetParent();
	if (SpecifierMacroVst != nullptr && SpecifierMacroVst->GetElementType() == Verse::Vst::NodeType::Macro)
	{
		FPendingNodeReplacement Replacement;
		if (!MakePathToNode(*SpecifierMacroVst, *MemberName, SnippetRoot, Replacement.NodePath))
		{
			return false;
		}

		Replacement.Node = Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(FULangConversionUtils::FStringToULangStr(SpecifierText), SpecifierMacroVst->Whence());
		Replacement.bIsSpecifier = true;
		OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
		return true;
	}

	FPendingAtomPatch Patch;
	if (SpecifierVst->FindSnippet() != &*SnippetRoot)
	{
		UE_LOGF(LogVerseCodeModel, Log, "Could not locate the access level of '%ls' within its source snippet.", *MemberName);
		return false;
	}

	Patch.Path.Node = SpecifierVst;
	Patch.Text = SpecifierText;
	OutWrites.AtomPatches.Emplace(MoveTemp(Patch));
	return true;
}

static bool CollectFieldAccessChange(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelField& Field,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (!Field.GetAccess().IsChanged())
	{
		return true;
	}

	const FString FieldName = Field.GetName().ToString();

	const Verse::Vst::Node* FieldVst = GetFieldVst(Reader, Field.GetSourceVersePath());
	const Verse::Vst::Node* NameVst = FieldVst != nullptr ? FWriter::GetDeclaredNameVst(*FieldVst) : nullptr;
	if (NameVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared name in the source to qualify.", *FieldName);
		return false;
	}

	return CollectAccessChange(*NameVst, Field.GetAccess(), FieldName, SnippetRoot, OutWrites);
}

/**
 * The writes that take the level a kept var's `var` states from what the source states to what the field holds. A field
 * the same save makes a var has none in the source to patch: its level goes in with the `var` (CollectFieldStorageChange).
 */
static bool CollectFieldVarAccessChange(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelField& Field,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (!Field.GetVarAccess().IsChanged() || Field.GetStorage() != EVerseCodeModelFieldStorage::Var || !FModelBuilder::IsFieldVarInSource(Field))
	{
		return true;
	}

	const FString FieldName = Field.GetName().ToString();

	const Verse::Vst::Node* FieldVst = GetFieldVst(Reader, Field.GetSourceVersePath());
	const Verse::Vst::Node* NameVst = FieldVst != nullptr ? FWriter::GetDeclaredNameVst(*FieldVst) : nullptr;
	const Verse::Vst::Node* VarVst = NameVst != nullptr ? NameVst->GetParent() : nullptr;
	if (VarVst == nullptr || VarVst->GetElementType() != Verse::Vst::NodeType::Mutation)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no var in the source to qualify.", *FieldName);
		return false;
	}

	if (Field.GetVarAccess().IsExplicit())
	{
		return CollectAccessChange(*VarVst, Field.GetVarAccess(), FieldName, SnippetRoot, OutWrites);
	}

	const Verse::Vst::Node* SpecifierVst = VarVst->GetAux().IsValid() ? FWriter::FindAccessSpecifierVst(*VarVst->GetAux()) : nullptr;
	if (SpecifierVst == nullptr)
	{
		return true;
	}

	return CollectSpecifierRemoval(*SpecifierVst, *VarVst->GetAux(), FieldName, SnippetRoot, OutWrites.Removals);
}

static bool CollectFunctionAccessChange(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelFunction& Function,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (!Function.GetAccess().IsChanged())
	{
		return true;
	}

	const FString FunctionName = Function.GetName().ToString();

	const Verse::Vst::Node* FunctionVst = GetFunctionVst(Reader, Function);
	const Verse::Vst::Node* NameVst = FunctionVst != nullptr ? Private::GetFunctionNameVst(*FunctionVst) : nullptr;
	if (NameVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared name in the source to qualify.", *FunctionName);
		return false;
	}

	return CollectAccessChange(*NameVst, Function.GetAccess(), FunctionName, SnippetRoot, OutWrites);
}

static bool CollectClassAccessChange(
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (!Class.GetAccess().IsChanged())
	{
		return true;
	}

	const FString ClassName = Class.GetVersePath().ToString();

	// The macro is the right side of the definition whose left side is the class's name, reached through
	// whatever the parser wraps it in on the way up; the name is then found the way a field's is.
	const Verse::Vst::Node* DefinitionVst = ClassVst != nullptr ? ClassVst->GetParent() : nullptr;
	while (DefinitionVst != nullptr && DefinitionVst->GetElementType() != Verse::Vst::NodeType::Definition)
	{
		DefinitionVst = DefinitionVst->GetParent();
	}

	const Verse::Vst::Node* NameVst = DefinitionVst != nullptr ? FWriter::GetDeclaredNameVst(*DefinitionVst) : nullptr;
	if (NameVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared name in the source to qualify.", *ClassName);
		return false;
	}

	return CollectAccessChange(*NameVst, Class.GetAccess(), ClassName, SnippetRoot, OutWrites);
}

static bool CollectClassConstructorAccessChange(
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (!Class.GetConstructorAccess().IsChanged())
	{
		return true;
	}

	const FString ClassName = Class.GetVersePath().ToString();
	if (ClassVst == nullptr || ClassVst->GetChildCount() == 0)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no class macro in the source to qualify.", *ClassName);
		return false;
	}

	// The constructor's level is a specifier of the `class` keyword itself, the macro's first child, where
	// <concrete> and <final> also sit.
	const Verse::Vst::Node& KeywordVst = *ClassVst->GetChildren()[0];
	if (Class.GetConstructorAccess().IsExplicit())
	{
		return CollectAccessChange(KeywordVst, Class.GetConstructorAccess(), ClassName, SnippetRoot, OutWrites);
	}

	const Verse::Vst::Node* SpecifierVst = KeywordVst.GetAux().IsValid() ? FWriter::FindAccessSpecifierVst(*KeywordVst.GetAux()) : nullptr;
	if (SpecifierVst == nullptr)
	{
		return true;
	}

	return CollectSpecifierRemoval(*SpecifierVst, *KeywordVst.GetAux(), ClassName, SnippetRoot, OutWrites.Removals);
}

/** The writes that take the words on the class keyword, `class<abstract><transacts>`, from SourceWords to Words. */
static bool CollectClassKeywordWordChanges(
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	const TArray<FString>& SourceWords,
	const TArray<FString>& Words,
	FPendingWrites& OutWrites)
{
	// An added class's skeleton spells its words; there is nothing in the source to patch towards.
	if (FModelBuilder::IsClassAdded(Class) || Words == SourceWords)
	{
		return true;
	}

	const FString ClassName = Class.GetVersePath().ToString();
	if (ClassVst == nullptr || ClassVst->GetChildCount() == 0)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no class macro in the source to qualify.", *ClassName);
		return false;
	}

	// The words sit on the `class` keyword, the macro's first child, beside the constructor access.
	const Verse::Vst::Node& KeywordVst = *ClassVst->GetChildren()[0];

	for (const FString& Word : SourceWords)
	{
		if (Words.Contains(Word))
		{
			continue;
		}

		const Verse::Vst::Node* WordVst = KeywordVst.GetAux().IsValid() ? Private::FindIdentifierVst(*KeywordVst.GetAux(), Word) : nullptr;
		if (WordVst == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no <%ls> in the source to take out.", *ClassName, *Word);
			return false;
		}

		if (!CollectSpecifierRemoval(*WordVst, *KeywordVst.GetAux(), ClassName, SnippetRoot, OutWrites.Removals))
		{
			return false;
		}
	}

	for (const FString& Word : Words)
	{
		if (SourceWords.Contains(Word))
		{
			continue;
		}

		FPendingAccessSpecifierInsert Insert;
		if (!MakePathToNode(KeywordVst, *ClassName, SnippetRoot, Insert.NamePath))
		{
			return false;
		}

		Insert.SpecifierText = Word;
		OutWrites.AccessSpecifierInserts.Emplace(MoveTemp(Insert));
	}

	return true;
}

static bool CollectClassSpecifierChanges(
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const auto ToWords = [](const TArray<EVerseCodeModelClassSpecifier>& Specifiers)
	{
		TArray<FString> Words;
		for (const EVerseCodeModelClassSpecifier Specifier : Specifiers)
		{
			Words.Add(LexToString(Specifier));
		}
		return Words;
	};

	return CollectClassKeywordWordChanges(Class, ClassVst, SnippetRoot, ToWords(FModelBuilder::GetClassSourceSpecifiers(Class)), ToWords(Class.GetSpecifiers()), OutWrites);
}

static bool CollectClassEffectChanges(
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const auto ToWords = [](const FVerseCodeModelEffectSet& Effects)
	{
		TArray<FString> Words;
		for (const EVerseCodeModelEffect Effect : Effects.ToArray())
		{
			Words.Add(LexToString(Effect));
		}
		return Words;
	};

	return CollectClassKeywordWordChanges(Class, ClassVst, SnippetRoot, ToWords(FModelBuilder::GetClassSourceEffects(Class)), ToWords(Class.GetEffects()), OutWrites);
}

/** The writes that take a kept field's `= value` off, leaving `Name:type`, and respell the type when it changed too. */
static bool CollectFieldInitializerRemoval(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelField& Field,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const FString FieldName = Field.GetName().ToString();
	const Verse::Vst::Node* FieldVst = GetFieldVst(Reader, Field.GetSourceVersePath());
	const Verse::Vst::Node* TypeSpecVst = FieldVst != nullptr ? FWriter::GetDeclaredTypeSpecVst(*FieldVst) : nullptr;
	const Verse::Vst::Node* DefinitionVst = TypeSpecVst != nullptr ? TypeSpecVst->GetParent() : nullptr;
	if (DefinitionVst == nullptr || DefinitionVst->GetElementType() != Verse::Vst::NodeType::Definition)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no initializer in the source to take off.", *FieldName);
		return false;
	}

	if (FModelBuilder::IsFieldTypeChanged(Field))
	{
		const TSharedPtr<const FVerseCodeModelValue> Value = Field.GetValue().Pin();
		FPendingNodeReplacement TypeReplacement;
		if (!Value.IsValid() || !MakePathToNode(*TypeSpecVst->GetChildren()[1], *FieldName, SnippetRoot, TypeReplacement.NodePath))
		{
			return false;
		}

		TypeReplacement.Node = MakeTypeNode(Reader, WriteContext, Value->GetDeclaredType(), Verse::NullWhence());
		if (!TypeReplacement.Node)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds a value whose type cannot be written to Verse source.", *FieldName);
			return false;
		}

		OutWrites.NodeReplacements.Emplace(MoveTemp(TypeReplacement));
	}

	FPendingPath DefinitionPath;
	if (!MakePathToNode(*DefinitionVst, *FieldName, SnippetRoot, DefinitionPath))
	{
		return false;
	}

	OutWrites.InitializerRemovals.Emplace(MoveTemp(DefinitionPath));
	return true;
}

static bool CollectFieldFinalChange(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelField& Field,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (Field.IsFinal() == FModelBuilder::HasSourceSpecifier(Field, EVerseCodeModelMemberSpecifier::Final))
	{
		return true;
	}

	const FString FieldName = Field.GetName().ToString();

	const Verse::Vst::Node* FieldVst = GetFieldVst(Reader, Field.GetSourceVersePath());
	const Verse::Vst::Node* NameVst = FieldVst != nullptr ? FWriter::GetDeclaredNameVst(*FieldVst) : nullptr;
	if (NameVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declared name in the source to qualify.", *FieldName);
		return false;
	}

	const Verse::Vst::Node* FinalVst = NameVst->GetAux().IsValid()
		? Private::FindIdentifierVst(*NameVst->GetAux(), Private::FinalAttributeName) : nullptr;
	if (Field.IsFinal())
	{
		if (FinalVst != nullptr)
		{
			return true;
		}

		// Appended after whatever the name states; collected after the access change, so a level the same save inserts comes first.
		FPendingAccessSpecifierInsert Insert;
		if (!MakePathToNode(*NameVst, *FieldName, SnippetRoot, Insert.NamePath))
		{
			return false;
		}

		Insert.SpecifierText = Private::FinalAttributeName;
		OutWrites.AccessSpecifierInserts.Emplace(MoveTemp(Insert));
		return true;
	}

	if (FinalVst == nullptr)
	{
		return true;
	}

	return CollectSpecifierRemoval(*FinalVst, *NameVst->GetAux(), FieldName, SnippetRoot, OutWrites.Removals);
}

static bool CollectFieldWrite(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelField& Field,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const TSharedPtr<const FVerseCodeModelValue> Value = Field.GetValue().Pin();
	if (!Value.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds no value to write.", *Field.GetName().ToString());
		return false;
	}

	// A field reports modified for its name as well as its value, and a rename alone must not give a
	// declaration the source leaves unset an initializer.
	if (!Value->IsModified())
	{
		return true;
	}

	// A declaration with a type alone takes an initializer for a value authored on it, and none for a member of the
	// value's class renamed since: there is no value in the source to respell it in.
	const uLang::CExpressionBase* ValueAst = GetFieldValueAst(Reader, Field.GetSourceVersePath());
	if (ValueAst == nullptr && !Value->IsEdited())
	{
		return true;
	}

	if (Field.HasAccessors())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is read and written through accessors, so it has no value to write.", *Field.GetName().ToString());
		return false;
	}

	if (ValueAst == nullptr)
	{
		return CollectFieldValueInsert(
			Reader, WriteContext, Field, *Value, SnippetRoot, OutWrites.FieldValueInserts);
	}

	return CollectValueWrites(
		Reader,
		WriteContext,
		*Value,
		*ValueAst,
		Field.GetName().ToString(),
		SnippetRoot,
		OutWrites);
}

static Verse::Vst::CAtom* GetAtom(Verse::Vst::Node& Node)
{
	switch (Node.GetElementType())
	{
	case Verse::Vst::NodeType::Identifier:
		return &Node.As<Verse::Vst::Identifier>();

	case Verse::Vst::NodeType::IntLiteral:
		return &Node.As<Verse::Vst::IntLiteral>();

	case Verse::Vst::NodeType::FloatLiteral:
		return &Node.As<Verse::Vst::FloatLiteral>();

	case Verse::Vst::NodeType::StringLiteral:
		return &Node.As<Verse::Vst::StringLiteral>();

	default:
		return nullptr;
	}
}

static bool ApplySignChange(Verse::Vst::Node& LiteralNode, EPendingSignChange SignChange)
{
	const Verse::SLocus Whence = Verse::NullWhence();

	if (SignChange == EPendingSignChange::AddNegation)
	{
		Verse::Vst::TNodeRef<Verse::Vst::BinaryOpAddSub> Negation =
			Verse::Vst::TNodeRef<Verse::Vst::BinaryOpAddSub>::New(Whence);

		// Swapped in first so the literal is unparented when it is appended, and because
		// ReplaceSelfWith keeps the child index, which every other pending path relies on.
		LiteralNode.ReplaceSelfWith(Negation);
		Negation->AppendSubOperation(Whence, LiteralNode.GetSharedSelf());
		return true;
	}

	Verse::Vst::Node* Negation = LiteralNode.AccessParent();
	if (Negation == nullptr || !IsNegatedLiteral(LiteralNode))
	{
		UE_LOGF(LogVerseCodeModel, Log, "The literal to re-sign has no negation in the cloned syntax tree.");
		return false;
	}

	// Taken out of the negation before replacing it: ReplaceSelfWith re-parents the literal, and appending
	// a child that still has a parent trips DropParent's ensure. The negation's operand is child 1, which
	// is what IsNegatedLiteral establishes. TakeChildAt returns a strong ref, so the literal outlives the
	// negation being dropped.
	const Verse::Vst::TNodeRef<Verse::Vst::Node> Literal = Negation->TakeChildAt(1);
	Negation->ReplaceSelfWith(Literal);
	return true;
}

static bool ApplyArchetypeArgumentInsert(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingArchetypeArgumentInsert& Insert)
{
	// Trap: a parametric class's type arguments are a clause of their own, before the members': `name(t){...}`.
	Verse::Vst::TNodePtr<Verse::Vst::Node> ArchetypeNode = FindInClone(Clone, Insert.ArchetypePath);
	const int32 MembersIndex = ArchetypeNode ? ArchetypeNode->GetChildCount() - 1 : INDEX_NONE;
	if (!ArchetypeNode
		|| ArchetypeNode->GetElementType() != Verse::Vst::NodeType::Macro
		|| MembersIndex < 1
		|| ArchetypeNode->GetChildren()[MembersIndex]->GetElementType() != Verse::Vst::NodeType::Clause)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	const Verse::SLocus Whence = Verse::NullWhence();

	const Verse::Vst::TNodePtr<Verse::Vst::Node>& ValueNode = Insert.ValueNode;
	if (!ValueNode)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot be added to the source.", *Insert.NameText);
		return false;
	}

	Verse::Vst::Node& ArgumentsNode = *ArchetypeNode->AccessChildren()[MembersIndex];

	// An argument the source already sets decides how the printer punctuates the new one.
	Verse::Vst::Clause::EForm ValueForm = Verse::Vst::Clause::EForm::NoSemicolonOrNewline;
	Verse::Vst::Clause::EPunctuation ValuePunctuation = Verse::Vst::Clause::EPunctuation::Unknown;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Argument : ArgumentsNode.GetChildren())
	{
		if (Argument->GetElementType() != Verse::Vst::NodeType::Definition
			|| Argument->GetChildCount() < 2
			|| Argument->GetChildren()[1]->GetElementType() != Verse::Vst::NodeType::Clause)
		{
			continue;
		}

		const Verse::Vst::Clause& ExistingClause = Argument->GetChildren()[1]->As<Verse::Vst::Clause>();
		ValueForm = ExistingClause.GetForm();
		ValuePunctuation = ExistingClause.GetPunctuation();
		break;
	}

	Verse::Vst::TNodeRef<Verse::Vst::Clause> ValueClause =
		Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(ValueNode->GetSharedSelf(), Whence, ValueForm);
	ValueClause->SetPunctuation(ValuePunctuation);

	ArgumentsNode.AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Definition>::New(
		Whence,
		Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
			FULangConversionUtils::FStringToULangStr(Insert.NameText), Whence),
		ValueClause));

	return true;
}

static bool ApplyArrayElementInsert(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingArrayElementInsert& Insert)
{
	Verse::Vst::TNodePtr<Verse::Vst::Node> ArrayNode = FindInClone(Clone, Insert.ArrayPath);
	if (!ArrayNode
		|| ArrayNode->GetElementType() != Verse::Vst::NodeType::Macro
		|| ArrayNode->GetChildCount() < 2
		|| ArrayNode->GetChildren()[1]->GetElementType() != Verse::Vst::NodeType::Clause)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	ArrayNode->AccessChildren()[1]->AppendChild(Insert.ValueNode->GetSharedSelf());
	return true;
}

static int32 FindChildIndex(const Verse::Vst::Node& Parent, const Verse::Vst::Node& Child)
{
	const Verse::Vst::NodeArray& Children = Parent.GetChildren();
	for (int32 Index = 0; Index < Children.Num(); ++Index)
	{
		if (&*Children[Index] == &Child)
		{
			return Index;
		}
	}

	return INDEX_NONE;
}

static bool ApplyFieldValueInsert(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingFieldValueInsert& Insert)
{
	Verse::Vst::TNodePtr<Verse::Vst::Node> TypeSpecNode = FindInClone(Clone, Insert.TypeSpecPath);
	if (!TypeSpecNode || TypeSpecNode->GetElementType() != Verse::Vst::NodeType::TypeSpec)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	Verse::Vst::Node* Body = TypeSpecNode->AccessParent();
	const int32 ChildIndex = Body != nullptr ? FindChildIndex(*Body, *TypeSpecNode) : INDEX_NONE;
	if (ChildIndex == INDEX_NONE)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The declaration's type is not a child of its class body in the cloned syntax tree.");
		return false;
	}

	// A type spec with newlines after it is how `f():void=` followed by an indented body is spelled, so
	// the printer would put the value on its own line. The newlines belong to the whole declaration
	// once it has a value, so they move to the definition standing in its place.
	//
	// The type spec itself moves under the definition, not a copy of it: a removal the same save queued on its var,
	// its specifiers or its attributes is already resolved to a node inside it (ApplyPendingWrites).
	const Verse::Vst::TNodeRef<Verse::Vst::Node> DeclarationNode = Body->TakeChildAt(ChildIndex);
	const int32 NewLinesAfter = DeclarationNode->NumNewLinesAfter();
	DeclarationNode->SetNumNewLinesAfter(0);

	const Verse::Vst::TNodeRef<Verse::Vst::Definition> DefinitionNode =
		Verse::Vst::TNodeRef<Verse::Vst::Definition>::New(
			DeclarationNode->Whence(),
			DeclarationNode,
			Insert.ValueNode->GetSharedSelf());
	DefinitionNode->SetNumNewLinesAfter(NewLinesAfter);

	Body->AppendChildAt(DefinitionNode, ChildIndex);
	return true;
}

static Verse::Vst::TNodeRef<Verse::Vst::Node> MakeFieldDeclarationNode(const FPendingFieldDeclarationInsert& Insert)
{
	const Verse::SLocus Whence = Verse::NullWhence();

	const Verse::Vst::TNodeRef<Verse::Vst::Identifier> NameNode =
		Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
			FULangConversionUtils::FStringToULangStr(Insert.NameText), Whence);

	// A specifier is an identifier wrapped in a clause of its own, which AppendAux then files under the
	// identifier it qualifies. IsAppendAttributeHolder is what spells it `<public>` rather than `@public`.
	//
	// An override's only specifier is <override>: Verse requires it when a declaration shadows an
	// inherited member, and rejects restating the access level, which the override inherits from the
	// declaration it replaces. `var` is not a specifier and does have to be repeated (error 3602).
	const bool bIsOverride = Insert.Origin == EVerseCodeModelMemberOrigin::Override;
	if (Insert.bLocalizes)
	{
		// Beside <override>, not in place of it: an override of a message states both.
		const Verse::Vst::TNodeRef<Verse::Vst::Clause> LocalizesClause =
			Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::IsAppendAttributeHolder);
		LocalizesClause->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
			FULangConversionUtils::FStringToULangStr(FString(TEXT("localizes"))), Whence));
		NameNode->AppendAux(LocalizesClause);
	}

	if (bIsOverride || !Insert.SpecifierText.IsEmpty())
	{
		const Verse::Vst::TNodeRef<Verse::Vst::Clause> SpecifierClause =
			Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::IsAppendAttributeHolder);
		SpecifierClause->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
			bIsOverride
				? FULangConversionUtils::FStringToULangStr(Private::OverrideAttributeName)
				: FULangConversionUtils::FStringToULangStr(Insert.SpecifierText),
			Whence));
		NameNode->AppendAux(SpecifierClause);
	}

	if (Insert.bFinal)
	{
		AppendAccessSpecifierNode(*NameNode, Private::FinalAttributeName);
	}

	Verse::Vst::TNodeRef<Verse::Vst::Node> DeclaredNode = NameNode;
	if (Insert.Storage == EVerseCodeModelFieldStorage::Var)
	{
		DeclaredNode = Verse::Vst::TNodeRef<Verse::Vst::Mutation>::New(
			Whence, NameNode, Verse::Vst::Mutation::EKeyword::Var, false);
		if (!Insert.VarSpecifierText.IsEmpty())
		{
			AppendAccessSpecifierNode(*DeclaredNode, Insert.VarSpecifierText);
		}
	}

	const Verse::Vst::TNodeRef<Verse::Vst::TypeSpec> TypeSpecNode =
		Verse::Vst::TNodeRef<Verse::Vst::TypeSpec>::New(Whence, DeclaredNode, Insert.TypeNode->GetSharedSelf());

	// No value node is a declaration with no initializer, which is the type spec on its own.
	Verse::Vst::TNodeRef<Verse::Vst::Node> DeclarationNode = TypeSpecNode;
	if (Insert.ValueNode)
	{
		DeclarationNode = Verse::Vst::TNodeRef<Verse::Vst::Definition>::New(Whence, TypeSpecNode, Insert.ValueNode->GetSharedSelf());
	}

	AppendAttributeNodes(*DeclarationNode, Insert.Attributes);

	return DeclarationNode;
}

/** `name("argument")`: what an attribute given one string spells after its `@`. */
static Verse::Vst::TNodeRef<Verse::Vst::Node> MakeAttributeCallNode(const FString& NameText, const FString& Argument)
{
	const Verse::SLocus Whence = Verse::NullWhence();

	const Verse::Vst::TNodeRef<Verse::Vst::Identifier> AttributeName =
		Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(FULangConversionUtils::FStringToULangStr(NameText), Whence);
	AttributeName->SetTag(Verse::Vst::PrePostCall::Op::Expression);

	const Verse::Vst::TNodeRef<Verse::Vst::Clause> Arguments = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
		Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(Whence, FULangConversionUtils::FStringToULangStr(Argument)).As<Verse::Vst::Node>(),
		Whence,
		Verse::Vst::Clause::EForm::Synthetic);
	Arguments->SetTag(Verse::Vst::PrePostCall::Op::SureCall);

	const Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Call = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(Whence);
	Call->AppendChild(AttributeName);
	Call->AppendChild(Arguments);
	return Call;
}

/** Where an attribute sits among a declaration's, so every declaration lists them in one order: @available before @deprecated. */
static int32 GetAttributeRank(const FString& Text)
{
	// A qualified reference, `(/Verse.org/Native:)available`, ranks by its last name.
	const int32 Start = Text.FindLastCharByPredicate([](TCHAR Char) { return Char == TEXT('/') || Char == TEXT(':') || Char == TEXT(')'); });
	const FString NameText = Text.RightChop(Start + 1);
	if (NameText == TEXT("available"))
	{
		return 0;
	}
	if (NameText == TEXT("deprecated"))
	{
		return 1;
	}
	if (NameText == TEXT("experimental"))
	{
		return 2;
	}
	if (NameText.StartsWith(TEXT("editable")))
	{
		return 3;
	}
	if (NameText == TEXT("doc"))
	{
		return 4;
	}
	return NameText == TEXT("category") ? 5 : 6;
}

/** The name an attribute holder spells: `@editable`, `@category("...")` and `@editable_slider(float){...}` all start with it. */
static FString GetAttributeNameText(const Verse::Vst::Node& Holder)
{
	const Verse::Vst::Node* Node = &Holder;
	while (Node->GetChildCount() > 0 && !Node->IsA<Verse::Vst::Identifier>())
	{
		Node = &*Node->GetChildren()[0];
	}
	const Verse::Vst::Identifier* Name = Node->AsNullable<Verse::Vst::Identifier>();
	return Name != nullptr ? FULangConversionUtils::ULangStrToFString(Name->GetSourceText()) : FString();
}

/**
 * Holder as the first of DeclarationNode's attributes when it goes before every one there, the last otherwise.
 * ponytail: a holder that goes between two others is put last; insert at its rank when the VST exposes a mutable aux.
 */
static void AddAttributeHolder(Verse::Vst::Node& DeclarationNode, const Verse::Vst::TNodeRef<Verse::Vst::Clause>& Holder, const FString& NameText)
{
	const int32 Rank = GetAttributeRank(NameText);
	bool bGoesFirst = DeclarationNode.GetAux() && DeclarationNode.GetAux()->GetChildCount() > 0;
	if (bGoesFirst)
	{
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Existing : DeclarationNode.GetAux()->GetChildren())
		{
			if (GetAttributeRank(GetAttributeNameText(*Existing)) <= Rank)
			{
				bGoesFirst = false;
				break;
			}
		}
	}

	if (bGoesFirst)
	{
		DeclarationNode.PrependAux(Holder);
	}
	else
	{
		DeclarationNode.AppendAux(Holder);
	}
}

static void AppendAttributeNodes(Verse::Vst::Node& DeclarationNode, TConstArrayView<FPendingAttributeText> Attributes)
{
	const Verse::SLocus Whence = Verse::NullWhence();

	for (const FPendingAttributeText& Attribute : Attributes)
	{
		if (Attribute.ArgumentsNode)
		{
			Attribute.ArgumentsNode->SetNewLineAfter(true);
			AddAttributeHolder(DeclarationNode, Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
				Attribute.ArgumentsNode->GetSharedSelf(), Whence, Verse::Vst::Clause::EForm::IsPrependAttributeHolder), GetAttributeNameText(*Attribute.ArgumentsNode));
			continue;
		}

		const Verse::Vst::TNodeRef<Verse::Vst::Node> AttributeNode = Attribute.Argument.IsSet()
			? MakeAttributeCallNode(Attribute.NameText, *Attribute.Argument)
			: Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(FULangConversionUtils::FStringToULangStr(Attribute.NameText), Whence).As<Verse::Vst::Node>();

		AttributeNode->SetNewLineAfter(true);
		AddAttributeHolder(DeclarationNode, Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
			AttributeNode, Whence, Verse::Vst::Clause::EForm::IsPrependAttributeHolder), Attribute.NameText);
	}
}

/** Takes every attribute written above the declaration out of its aux, leaving the specifiers that qualify its name. */
static void RemovePrependedAttributeNodes(Verse::Vst::Node& DeclarationNode)
{
	if (!DeclarationNode.GetAux().IsValid())
	{
		return;
	}

	Verse::Vst::Clause& Aux = *DeclarationNode.GetAux();
	for (int32 Index = Aux.GetChildCount() - 1; Index >= 0; --Index)
	{
		const Verse::Vst::Node& Holder = *Aux.GetChildren()[Index];
		if (Holder.GetElementType() == Verse::Vst::NodeType::Clause
			&& Holder.As<Verse::Vst::Clause>().GetForm() == Verse::Vst::Clause::EForm::IsPrependAttributeHolder)
		{
			Aux.TakeChildAt(Index);
		}
	}
}

/** Takes the access level out of a name's specifiers, leaving <override>, <native> and the rest. */
static void RemoveAccessSpecifierNodes(Verse::Vst::Node& NameNode)
{
	if (!NameNode.GetAux().IsValid())
	{
		return;
	}

	Verse::Vst::Clause& Aux = *NameNode.GetAux();
	for (int32 Index = Aux.GetChildCount() - 1; Index >= 0; --Index)
	{
		const Verse::Vst::Node& Holder = *Aux.GetChildren()[Index];
		if (FWriter::FindAccessSpecifierVst(Holder) != nullptr)
		{
			Aux.TakeChildAt(Index);
		}
	}
}

static void AppendAccessSpecifierNode(Verse::Vst::Node& NameNode, const FString& AccessText)
{
	const Verse::SLocus Whence = Verse::NullWhence();

	const Verse::Vst::TNodeRef<Verse::Vst::Clause> SpecifierClause =
		Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::IsAppendAttributeHolder);
	SpecifierClause->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(FULangConversionUtils::FStringToULangStr(AccessText), Whence));
	NameNode.AppendAux(SpecifierClause);
}

static Verse::Vst::TNodeRef<Verse::Vst::Node> MakeRespelledClone(
	const uLang::CSemanticProgram& Program,
	const TMap<UE::Core::FVersePath, FString>& NewClassNames,
	const TMap<const uLang::CDefinition*, FString>& NewMemberNames,
	const uLang::CAstNode& DeclarationAst,
	const Verse::Vst::Node& DeclarationVst);

/**
 * The function's declaration as the model would write it: the source's own tree for a kept function, the
 * held text re-parsed for an added or replaced one, with the model's name and access level put on it. Null
 * with the reason logged when there is nothing to build it from.
 */
static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeFunctionDeclarationNode(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelFunction& Function)
{
	const FString FunctionName = Function.GetName().ToString();
	const EVerseCodeModelWriteIntent Intent = FModelBuilder::GetMemberWriteIntent(Function);
	const bool bIsAdded = Intent == EVerseCodeModelWriteIntent::Insert;
	const bool bIsFromText = bIsAdded || Intent == EVerseCodeModelWriteIntent::Rewrite;

	Verse::Vst::TNodePtr<Verse::Vst::Node> Node;
	if (bIsFromText)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Parsed = Private::ParseVerseText(Function.GetDeclarationText());
		const Verse::Vst::Node* Payload = Parsed.IsSet() ? Private::GetPayloadVst(*(*Parsed)) : nullptr;
		if (Payload == nullptr || !Private::IsFunctionDeclarationVst(*Payload))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds no function declaration to write.", *FunctionName);
			return nullptr;
		}

		Node = Payload->CloneNode();
	}
	else
	{
		const uLang::CFunction* Definition = Reader.ResolveFunction(Function.GetSourceVersePath(), Function.GetSignature());
		const uLang::CExprFunctionDefinition* FunctionAst = Definition != nullptr ? Definition->GetAstNode() : nullptr;
		const Verse::Vst::Node* SourceVst = FunctionAst != nullptr ? FunctionAst->GetMappedVstNode() : nullptr;
		if (SourceVst == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declaration in the source to write.", *FunctionName);
			return nullptr;
		}

		// The source spells what was renamed since the build by its old name, where a save patches it.
		const FVerseCodeModelClass* Class = Function.GetOwningClass();
		const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
		if (Class != nullptr && Program != nullptr)
		{
			TMap<UE::Core::FVersePath, FString> NewClassNames;
			TMap<const uLang::CDefinition*, FString> NewMemberNames;
			CollectPendingRenames(Reader, *Class, NewClassNames, NewMemberNames);
			Node = MakeRespelledClone(*Program, NewClassNames, NewMemberNames, *FunctionAst, *SourceVst);
		}
		else
		{
			Node = SourceVst->CloneNode();
		}
	}

	Verse::Vst::Node* NameNode = Private::GetMutableFunctionNameVst(*Node);
	NameNode->As<Verse::Vst::Identifier>()._OriginalCode = FULangConversionUtils::FStringToULangStr(FunctionName);

	// Restated only where the model may author it. Not on an override, whose only specifier is <override>; not
	// for a level the function's scope cannot state, which stays as the source spells it; and not where the source
	// left it unsaid and nothing changed it, so an unqualified declaration stays unqualified.
	const bool bRestatesAccess = Function.IsAccessEditable() && IsAccessStated(Function);
	if (bRestatesAccess)
	{
		RemoveAccessSpecifierNodes(*NameNode);
		AppendAccessSpecifierNode(*NameNode, Function.GetAccess().ToText());
	}

	// Only an added declaration takes its attributes from the model, which is the only kind of function
	// AddAttribute accepts them on; a kept one keeps the source's, and an added override keeps its text's.
	if (bIsAdded && Function.GetOrigin() == EVerseCodeModelMemberOrigin::Declared)
	{
		TArray<FPendingAttributeText> Attributes;
		if (!MakeMemberAttributeTexts(Reader, WriteContext, Function, Attributes))
		{
			return nullptr;
		}

		RemovePrependedAttributeNodes(*Node);
		AppendAttributeNodes(*Node, Attributes);
	}

	return Node;
}

static bool CollectFunctionDeclarationInsert(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelClass& Class,
	const FVerseCodeModelFunction& Function,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingDeclarationNodeInsert>& OutInserts)
{
	if (ClassVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no class body in the source to declare '%ls' in.", *Class.GetVersePath(), *Function.GetName().ToString());
		return false;
	}

	FPendingDeclarationNodeInsert Insert;
	if (!MakePathToNode(*ClassVst, *Class.GetVersePath(), SnippetRoot, Insert.ClassMacroPath))
	{
		return false;
	}

	Insert.Node = MakeFunctionDeclarationNode(Reader, WriteContext, Function);
	if (!Insert.Node)
	{
		return false;
	}

	OutInserts.Emplace(MoveTemp(Insert));
	return true;
}

/** Spells, in Clone, the identifiers Respellings names in Original: the two trees have the same shape, one being the other's clone. */
static void ApplyRespellings(const Verse::Vst::Node& Original, Verse::Vst::Node& Clone, const TMap<const Verse::Vst::Node*, FString>& Respellings)
{
	if (const FString* NewName = Respellings.Find(&Original))
	{
		if (Verse::Vst::CAtom* Atom = GetAtom(Clone))
		{
			Atom->_OriginalCode = FULangConversionUtils::FStringToULangStr(*NewName);
		}
	}

	for (int32 Index = 0; Index < Original.GetChildCount() && Index < Clone.GetChildCount(); ++Index)
	{
		ApplyRespellings(*Original.GetChildren()[Index], *Clone.AccessChildren()[Index], Respellings);
	}
}

/** A clone of a compiled declaration's syntax with the renames no build has seen applied to the names under DeclarationAst. */
static Verse::Vst::TNodeRef<Verse::Vst::Node> MakeRespelledClone(
	const uLang::CSemanticProgram& Program,
	const TMap<UE::Core::FVersePath, FString>& NewClassNames,
	const TMap<const uLang::CDefinition*, FString>& NewMemberNames,
	const uLang::CAstNode& DeclarationAst,
	const Verse::Vst::Node& DeclarationVst)
{
	FRenamedReferenceVisitor Visitor(Program, NewClassNames, NewMemberNames);
	Visitor.Handle(DeclarationAst);

	TMap<const Verse::Vst::Node*, FString> Respellings;
	for (const TPair<const Verse::Vst::Node*, FString>& Reference : Visitor.Found)
	{
		Respellings.Add(Reference.Key, Reference.Value);
	}

	const Verse::Vst::TNodeRef<Verse::Vst::Node> Clone = DeclarationVst.CloneNode();
	ApplyRespellings(DeclarationVst, *Clone, Respellings);
	return Clone;
}

/**
 * The syntax a save writes for a block clause that leaves its source place. One moved without an edit is a clone of its
 * compiled syntax, so its comments move with it; any other is parsed from the model's body text and keeps the comments
 * above the clause it was read from. Null, with the reason logged, when the text does not parse.
 */
static Verse::Vst::TNodePtr<Verse::Vst::Node> MakeBlockClauseNode(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	const FVerseCodeModelBlockClause& BlockClause,
	const TArray<const uLang::CExprCodeBlock*>& SourceBlockClauses)
{
	const int32 SourceIndex = FModelBuilder::GetBlockClauseSourceIndex(BlockClause);
	const Verse::Vst::Node* SourceVst = SourceBlockClauses.IsValidIndex(SourceIndex) ? SourceBlockClauses[SourceIndex]->GetMappedVstNode() : nullptr;
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();

	if (SourceVst != nullptr && Program != nullptr && BlockClause.GetWriteIntent() == EVerseCodeModelWriteIntent::Keep)
	{
		TMap<UE::Core::FVersePath, FString> NewClassNames;
		TMap<const uLang::CDefinition*, FString> NewMemberNames;
		CollectPendingRenames(Reader, Class, NewClassNames, NewMemberNames);
		return MakeRespelledClone(*Program, NewClassNames, NewMemberNames, *SourceBlockClauses[SourceIndex], *SourceVst);
	}

	const Verse::Vst::TNodePtr<Verse::Vst::Node> Node = Private::MakeBlockClauseVst(BlockClause.GetBodyText());
	if (Node.IsValid() && SourceVst != nullptr)
	{
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Comment : SourceVst->GetPrefixComments())
		{
			Node->AppendPrefixComment(Comment->CloneNode());
		}
	}

	return Node;
}

/** A block clause as an insert at the end of the class body. */
static bool CollectBlockClauseInsert(
	const FVerseCodeModelClass& Class,
	const Verse::Vst::TNodePtr<Verse::Vst::Node>& BlockClauseNode,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingDeclarationNodeInsert>& OutInserts)
{
	if (ClassVst == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no class body in the source to write a block clause in.", *Class.GetVersePath());
		return false;
	}

	FPendingDeclarationNodeInsert Insert;
	if (!BlockClauseNode || !MakePathToNode(*ClassVst, *Class.GetVersePath(), SnippetRoot, Insert.ClassMacroPath))
	{
		return false;
	}

	Insert.Node = BlockClauseNode;
	OutInserts.Emplace(MoveTemp(Insert));
	return true;
}

/**
 * Lays the model's block clauses, in order, over the places the source's occupy: a clause unedited in its own place is
 * left alone, any other place is rewritten, a place past the model's last clause is taken out, and a clause past the
 * source's last place is added at the end of the body. Fields and functions keep their places.
 */
static bool CollectBlockClauseWrites(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	const TArray<TSharedRef<const FVerseCodeModelBlockClause>> BlockClauses = Class.GetBlockClauses();

	// A class no build has seen has no place to lay anything over.
	TArray<const uLang::CExprCodeBlock*> SourceBlockClauses;
	if (!FModelBuilder::IsClassAdded(Class) && (!BlockClauses.IsEmpty() || FModelBuilder::GetSourceBlockClauseNum(Class) > 0))
	{
		const uLang::CClass* SourceClass = Reader.ResolveClass(Private::GetProgramVersePath(Class));
		if (SourceClass == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' no longer resolves to a class, so its block clauses cannot be written.", *Class.GetVersePath());
			return false;
		}

		Private::CollectBlockClauses(*SourceClass, SourceBlockClauses);
	}

	for (int32 Index = 0; Index < BlockClauses.Num(); ++Index)
	{
		const FVerseCodeModelBlockClause& BlockClause = *BlockClauses[Index];
		if (!SourceBlockClauses.IsValidIndex(Index))
		{
			if (!CollectBlockClauseInsert(Class, MakeBlockClauseNode(Reader, Class, BlockClause, SourceBlockClauses), ClassVst, SnippetRoot, OutWrites.DeclarationNodeInserts))
			{
				return false;
			}
			continue;
		}

		if (BlockClause.GetWriteIntent() == EVerseCodeModelWriteIntent::Keep && FModelBuilder::GetBlockClauseSourceIndex(BlockClause) == Index)
		{
			continue;
		}

		FPendingNodeReplacement Replacement;
		Replacement.Node = MakeBlockClauseNode(Reader, Class, BlockClause, SourceBlockClauses);
		Replacement.bOnItsOwnLine = true;
		Replacement.bWithComments = true;
		if (!Replacement.Node || !MakePathToNode(*SourceBlockClauses[Index]->GetMappedVstNode(), TEXT("block"), SnippetRoot, Replacement.NodePath))
		{
			return false;
		}

		OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
	}

	for (int32 Index = BlockClauses.Num(); Index < SourceBlockClauses.Num(); ++Index)
	{
		if (!CollectRemoval(*SourceBlockClauses[Index]->GetMappedVstNode(), TEXT("block"), SnippetRoot, OutWrites.Removals))
		{
			return false;
		}
	}

	return true;
}

/** Appends DeclarationNode to the file's top level, after everything already declared there. */
static void ApplyTopLevelDeclarationInsert(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const Verse::Vst::TNodeRef<Verse::Vst::Node>& DeclarationNode)
{
	// The last declaration's trailing newlines are the file's end, which this one takes over.
	if (Clone->GetChildCount() > 0)
	{
		Verse::Vst::Node& Last = *Clone->AccessChildren()[Clone->GetChildCount() - 1];
		DeclarationNode->SetNumNewLinesAfter(Last.NumNewLinesAfter() > 0 ? Last.NumNewLinesAfter() : 1);
		Last.SetNumNewLinesAfter(1);
	}
	else
	{
		DeclarationNode->SetNumNewLinesAfter(1);
	}

	Clone->AppendChild(DeclarationNode);
}

static bool ApplyDeclarationNodeInsert(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingPath& ClassMacroPath,
	const Verse::Vst::TNodeRef<Verse::Vst::Node>& DeclarationNode)
{
	Verse::Vst::TNodePtr<Verse::Vst::Node> ClassNode = FindInClone(Clone, ClassMacroPath);
	if (!ClassNode
		|| ClassNode->GetElementType() != Verse::Vst::NodeType::Macro
		|| ClassNode->GetChildCount() < 2)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	// The body is the class macro's LAST clause, because `class(base):` gives its super types one of
	// their own in between.
	Verse::Vst::Node& Body = *ClassNode->AccessChildren()[ClassNode->GetChildCount() - 1];
	if (Body.GetElementType() != Verse::Vst::NodeType::Clause)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	// The member it follows owns the newline that puts this declaration on a line of its own, and this
	// one takes over what used to trail the body so that a blank line after the class survives. A bare
	// TypeSpec - a bodiless function - can carry one newline at most without tripping the printer.
	if (Body.GetChildCount() > 0)
	{
		Verse::Vst::Node& Last = *Body.AccessChildren()[Body.GetChildCount() - 1];
		const int32 NumNewLinesAfter = Last.NumNewLinesAfter() > 0 ? Last.NumNewLinesAfter() : 1;
		DeclarationNode->SetNumNewLinesAfter(DeclarationNode->GetElementType() == Verse::Vst::NodeType::TypeSpec ? 1 : NumNewLinesAfter);
		Last.SetNumNewLinesAfter(1);
	}
	else
	{
		DeclarationNode->SetNumNewLinesAfter(1);

		Verse::Vst::Clause& BodyClause = Body.As<Verse::Vst::Clause>();
		if (BodyClause.GetPunctuation() == Verse::Vst::Clause::EPunctuation::Braces)
		{
			BodyClause.SetForm(Verse::Vst::Clause::EForm::HasSemicolonOrNewline);
			BodyClause.SetPunctuation(Verse::Vst::Clause::EPunctuation::Colon);
		}
	}

	Body.AppendChild(DeclarationNode);
	return true;
}

static bool ApplyFieldDeclarationInsert(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingFieldDeclarationInsert& Insert)
{
	if (Insert.bIntoSnippet)
	{
		ApplyTopLevelDeclarationInsert(Clone, MakeFieldDeclarationNode(Insert));
		return true;
	}

	return ApplyDeclarationNodeInsert(Clone, Insert.ClassMacroPath, MakeFieldDeclarationNode(Insert));
}

// `class(base):` is the macro's name, a clause holding the supers, then the body. The clause is found by
// its tag rather than by position: res_of is what a parenthesised block carries, and it is also what makes
// the printer wrap it in round brackets instead of a colon or braces. A class with no supers has no such
// clause at all, and its body sits where one would have been.
static Verse::Vst::Clause* FindSuperClause(Verse::Vst::Node& ClassMacro)
{
	Verse::Vst::Node& Second = *ClassMacro.AccessChildren()[1];
	if (Second.GetElementType() != Verse::Vst::NodeType::Clause
		|| Second.GetTag<vsyntax::res_t>() != vsyntax::res_of)
	{
		return nullptr;
	}

	return &Second.As<Verse::Vst::Clause>();
}

static bool ApplySupertypeWrite(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingSupertypeWrite& Write)
{
	Verse::Vst::TNodePtr<Verse::Vst::Node> ClassNode = FindInClone(Clone, Write.ClassMacroPath);
	if (!ClassNode
		|| ClassNode->GetElementType() != Verse::Vst::NodeType::Macro
		|| ClassNode->GetChildCount() < 2)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	const Verse::SLocus Whence = Verse::NullWhence();
	Verse::Vst::Clause* SuperClause = FindSuperClause(*ClassNode);

	// An empty super list prints as `class()`, which is not what a class with no supers looks like, so the
	// clause goes with its last entry - taken out by the removal pass before this runs.
	if (SuperClause != nullptr && SuperClause->GetChildCount() == 0 && Write.NamesToAdd.IsEmpty())
	{
		const int32 ClauseIndex = FindChildIndex(*ClassNode, *SuperClause);
		if (ClauseIndex == INDEX_NONE)
		{
			UE_LOGF(LogVerseCodeModel, Log, "The super clause is not a child of its class in the cloned syntax tree.");
			return false;
		}

		ClassNode->TakeChildAt(ClauseIndex);
		return true;
	}

	if (Write.NamesToAdd.IsEmpty())
	{
		return true;
	}

	if (SuperClause == nullptr)
	{
		const Verse::Vst::TNodeRef<Verse::Vst::Clause> MadeClause =
			Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);

		MadeClause->SetTag(vsyntax::res_of);

		// NoSemicolonOrNewline is also what makes the printer separate several supers with commas.
		ClassNode->AppendChildAt(MadeClause, 1);
		SuperClause = &*MadeClause;
	}

	for (const FString& Name : Write.NamesToAdd)
	{
		SuperClause->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
			FULangConversionUtils::FStringToULangStr(Name), Whence));
	}

	return true;
}

static bool ApplyAccessSpecifierInsert(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingAccessSpecifierInsert& Insert)
{
	// A name, or the `var` before one, whose own specifiers say who may set it.
	Verse::Vst::TNodePtr<Verse::Vst::Node> NameNode = FindInClone(Clone, Insert.NamePath);
	if (!NameNode || (NameNode->GetElementType() != Verse::Vst::NodeType::Identifier && NameNode->GetElementType() != Verse::Vst::NodeType::Mutation))
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	const Verse::SLocus Whence = Verse::NullWhence();

	// The same shape a declaration written from scratch gets: an identifier in a clause of its own, which
	// AppendAux files under the name it qualifies, and IsAppendAttributeHolder spells with angle brackets.
	const Verse::Vst::TNodeRef<Verse::Vst::Clause> SpecifierClause =
		Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::IsAppendAttributeHolder);

	SpecifierClause->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(
		FULangConversionUtils::FStringToULangStr(Insert.SpecifierText), Whence));

	NameNode->AppendAux(SpecifierClause);
	return true;
}

static bool ApplyAttributeInsert(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingAttributeInsert& Insert)
{
	Verse::Vst::TNodePtr<Verse::Vst::Node> DeclarationNode = FindInClone(Clone, Insert.DeclarationPath);
	// A field declared with no initializer is its type spec alone.
	const bool bIsDeclaration = DeclarationNode
		&& (DeclarationNode->GetElementType() == Verse::Vst::NodeType::Definition || DeclarationNode->GetElementType() == Verse::Vst::NodeType::TypeSpec);
	if (!bIsDeclaration)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	const FPendingAttributeText Attribute{ .NameText = Insert.NameText, .Argument = Insert.Argument, .ArgumentsNode = Insert.ArgumentsNode };
	AppendAttributeNodes(*DeclarationNode, MakeConstArrayView(&Attribute, 1));
	return true;
}

static bool ApplyStorageChange(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingStorageChange& Change)
{
	Verse::Vst::TNodePtr<Verse::Vst::Node> Node = FindInClone(Clone, Change.NodePath);
	const bool bToVar = Change.Storage == EVerseCodeModelFieldStorage::Var;
	if (!Node
		|| Node->GetElementType() != (bToVar ? Verse::Vst::NodeType::Identifier : Verse::Vst::NodeType::Mutation))
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	const int32 NumNewLinesBefore = Node->NumNewLinesBefore();
	const int32 NumNewLinesAfter = Node->NumNewLinesAfter();

	Verse::Vst::TNodeRef<Verse::Vst::Node> Standing = Node.AsRef();
	if (bToVar)
	{
		const Verse::Vst::TNodeRef<Verse::Vst::Mutation> Wrapper = Verse::Vst::TNodeRef<Verse::Vst::Mutation>::New(
			Verse::NullWhence(), Verse::Vst::Mutation::EKeyword::Var, false);
		Node->ReplaceSelfWith(Wrapper);
		Wrapper->AppendChild(Node.AsRef());
		Node->SetNumNewLinesBefore(0);
		Node->SetNumNewLinesAfter(0);
		if (!Change.VarSpecifierText.IsEmpty())
		{
			AppendAccessSpecifierNode(*Wrapper, Change.VarSpecifierText);
		}
		Standing = Wrapper;
	}
	else
	{
		Standing = Node->TakeChildAt(0);
		Node->ReplaceSelfWith(Standing);
	}

	Standing->SetNumNewLinesBefore(NumNewLinesBefore);
	Standing->SetNumNewLinesAfter(NumNewLinesAfter);
	return true;
}

static bool ApplyNodeReplacement(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingNodeReplacement& Replacement)
{
	Verse::Vst::TNodePtr<Verse::Vst::Node> ReplacedNode = FindInClone(Clone, Replacement.NodePath);
	if (!ReplacedNode)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
		return false;
	}

	// The line breaks around a node are its own, so the replacement has to take them over or the member
	// after it loses its line. ReplaceSelfWith keeps the child index, which every pending path relies on.
	Replacement.Node->SetNumNewLinesBefore(ReplacedNode->NumNewLinesBefore());
	Replacement.Node->SetNumNewLinesAfter(Replacement.bOnItsOwnLine ? FMath::Max(1, ReplacedNode->NumNewLinesAfter()) : ReplacedNode->NumNewLinesAfter());
	ReplacedNode->ReplaceSelfWith(Replacement.Node->GetSharedSelf());
	return true;
}

/**
 * The deepest module above ClassVersePath that the program has, since the folders the class goes into may not exist
 * yet: a folder module sees everything its enclosing modules do.
 */
static const uLang::CScope* FindDeepestModuleScope(const FVerseCodeModelProgramReader& Reader, const UE::Core::FVersePath& ClassVersePath)
{
	// Resolved through the reader and not CSemanticProgram::FindDefinitionByVersePath, which matches
	// each segment exactly: FVersePath lowercases the domain, so its text misses "/Verse.org/...".
	for (UE::Core::FVersePath ModuleVersePath = GetVersePathParent(ClassVersePath); ModuleVersePath.IsValid(); ModuleVersePath = GetVersePathParent(ModuleVersePath))
	{
		const uLang::CDefinition* ModuleDefinition = Reader.ResolveDefinition(ModuleVersePath);
		if (const uLang::CModule* Module = ModuleDefinition != nullptr ? ModuleDefinition->AsNullable<uLang::CModule>() : nullptr)
		{
			return Module;
		}
	}

	return nullptr;
}

static FWriteContext MakeWriteContext(const FVerseCodeModelProgramReader& Reader, const FVerseCodeModelClass& Class)
{
	FWriteContext WriteContext;
	WriteContext.ClassVersePath = Class.GetVersePath();
	WriteContext.CodeModel = Class.GetCodeModel();
	if (FModelBuilder::IsClassAdded(Class))
	{
		WriteContext.FromScope = FindDeepestModuleScope(Reader, Class.GetVersePath());
		if (WriteContext.FromScope == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "Added class '%ls' has no enclosing module.", *Class.GetVersePath());
		}
	}
	else
	{
		WriteContext.FromScope = Reader.ResolveClass(Private::GetProgramVersePath(Class));
	}

	return WriteContext;
}

/** MakeWriteContext for a class or a module: names written for a module's member are spelled from the module. */
static FWriteContext MakeWriteContext(const FVerseCodeModelProgramReader& Reader, const FVerseCodeModelScope& Scope)
{
	if (const FVerseCodeModelClass* Class = CastNode<FVerseCodeModelClass>(&Scope))
	{
		return MakeWriteContext(Reader, *Class);
	}

	FWriteContext WriteContext;
	WriteContext.ClassVersePath = Scope.GetVersePath();
	WriteContext.CodeModel = Scope.GetCodeModel();
	// A module no build has seen spells names as the deepest module around it that one has, as an added class does.
	const uLang::CDefinition* ModuleDefinition = Reader.ResolveDefinition(Scope.GetVersePath());
	WriteContext.FromScope = ModuleDefinition != nullptr ? ModuleDefinition->AsNullable<uLang::CModule>() : FindDeepestModuleScope(Reader, Scope.GetVersePath());
	UE_CLOGF(WriteContext.FromScope == nullptr, LogVerseCodeModel, Log, "'%ls' is in no module of the program.", *Scope.GetVersePath());
	return WriteContext;
}

/** The writes of a field the source declares and keeps declaring, Keep or Rewrite: what it changed in place. */
static bool CollectKeptFieldWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelField& Field,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (!Field.IsModified())
	{
		return true;
	}

	if (!CollectFieldRename(Reader, Field, SnippetRoot, OutWrites.AtomPatches))
	{
		return false;
	}

	// Before the value writes and independent of them: the access level lives on the declaration, so
	// it is written whether or not the value it initialises has been touched.
	if (!CollectFieldAccessChange(Reader, Field, SnippetRoot, OutWrites)
		|| !CollectFieldFinalChange(Reader, Field, SnippetRoot, OutWrites)
		|| !CollectFieldStorageChange(Reader, Field, SnippetRoot, OutWrites)
		|| !CollectFieldVarAccessChange(Reader, Field, SnippetRoot, OutWrites)
		|| !CollectFieldAttributeWrites(Reader, WriteContext, Field, SnippetRoot, OutWrites))
	{
		return false;
	}

	const EVerseCodeModelFieldInitializer SourceInitializer = FModelBuilder::GetFieldSourceInitializer(Field);
	if (Field.GetInitializer() == EVerseCodeModelFieldInitializer::Missing && SourceInitializer == EVerseCodeModelFieldInitializer::Declared)
	{
		return CollectFieldInitializerRemoval(Reader, WriteContext, Field, SnippetRoot, OutWrites);
	}

	// Given a value by AddInitializer, though it may be the one the model read: CollectFieldWrite writes only an edited one.
	if (Field.GetInitializer() == EVerseCodeModelFieldInitializer::Declared && SourceInitializer == EVerseCodeModelFieldInitializer::Missing
		&& !FModelBuilder::IsFieldTypeChanged(Field))
	{
		const TSharedPtr<const FVerseCodeModelValue> Value = Field.GetValue().Pin();
		if (!Value.IsValid())
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds no value to write.", *Field.GetName().ToString());
			return false;
		}

		return CollectFieldValueInsert(Reader, WriteContext, Field, *Value, SnippetRoot, OutWrites.FieldValueInserts);
	}

	// A retyped field's value was replaced wholesale, so it has no original to differ from and the
	// declaration it was read from spells the old type: both halves are rewritten from the model.
	if (FModelBuilder::IsFieldTypeChanged(Field))
	{
		const TSharedPtr<const FVerseCodeModelValue> Value = Field.GetValue().Pin();
		if (!Value.IsValid())
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' holds no value to write.", *Field.GetName().ToString());
			return false;
		}

		return CollectFieldTypeChange(Reader, WriteContext, Field, *Value, SnippetRoot, OutWrites);
	}

	return CollectFieldWrite(Reader, WriteContext, Field, SnippetRoot, OutWrites);
}

/** The writes of a function the source declares and keeps declaring: rewritten whole from its text, or patched in place. */
static bool CollectKeptFunctionWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelFunction& Function,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	if (FModelBuilder::GetMemberWriteIntent(Function) == EVerseCodeModelWriteIntent::Rewrite)
	{
		const Verse::Vst::Node* SourceVst = GetFunctionVst(Reader, Function);
		if (SourceVst == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declaration in the source to replace.", *Function.GetName().ToString());
			return false;
		}

		FPendingNodeReplacement Replacement;
		Replacement.Node = MakeFunctionDeclarationNode(Reader, WriteContext, Function);
		if (!Replacement.Node || !MakePathToNode(*SourceVst, *Function.GetName().ToString(), SnippetRoot, Replacement.NodePath))
		{
			return false;
		}

		OutWrites.NodeReplacements.Emplace(MoveTemp(Replacement));
		return true;
	}

	if (!Function.IsModified())
	{
		return true;
	}

	return CollectFunctionRename(Reader, Function, SnippetRoot, OutWrites.AtomPatches)
		&& CollectFunctionAccessChange(Reader, Function, SnippetRoot, OutWrites);
}
static bool CollectPendingWrites(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	// The whole declaration goes, so nothing else the class holds is worth writing.
	if (FModelBuilder::IsClassRemoved(Class))
	{
		// Not in this program at all, as a class only an adopted text declared once that adoption is undone: it is
		// absent already.
		if (Reader.ResolveClass(Private::GetProgramVersePath(Class)) == nullptr)
		{
			return true;
		}

		const Verse::Vst::Node* DeclarationVst = ClassVst != nullptr ? GetClassDeclarationVst(*ClassVst) : nullptr;
		if (DeclarationVst == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declaration in the source to remove.", *Class.GetVersePath());
			return false;
		}

		return CollectRemoval(*DeclarationVst, Class.GetVersePath().ToString(), SnippetRoot, OutWrites.Removals);
	}

	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields())
	{
		switch (FModelBuilder::GetMemberWriteIntent(*Field))
		{
		case EVerseCodeModelWriteIntent::Insert:
			// The declaration is itself the write, so there is nothing to compare against: an added
			// field's value has no original to differ from, and neither has an override not yet written.
			if (!CollectFieldDeclarationInsert(
					Reader, WriteContext, Class, *Field, ClassVst, SnippetRoot, OutWrites.FieldDeclarationInserts))
			{
				return false;
			}
			continue;

		case EVerseCodeModelWriteIntent::Remove:
			continue;

		case EVerseCodeModelWriteIntent::Rewrite:
		case EVerseCodeModelWriteIntent::Keep:
			break;
		}

		if (!CollectKeptFieldWrites(Reader, WriteContext, *Field, SnippetRoot, OutWrites))
		{
			return false;
		}
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions())
	{
		switch (FModelBuilder::GetMemberWriteIntent(*Function))
		{
		case EVerseCodeModelWriteIntent::Insert:
			if (!CollectFunctionDeclarationInsert(
					Reader, WriteContext, Class, *Function, ClassVst, SnippetRoot, OutWrites.DeclarationNodeInserts))
			{
				return false;
			}
			continue;

		case EVerseCodeModelWriteIntent::Remove:
			continue;

		case EVerseCodeModelWriteIntent::Rewrite:
		case EVerseCodeModelWriteIntent::Keep:
			break;
		}

		if (!CollectKeptFunctionWrites(Reader, WriteContext, *Function, SnippetRoot, OutWrites))
		{
			return false;
		}
	}
	// After the members, so that the block clauses that get a new place come last in the body, in the order they run.
	if (!CollectBlockClauseWrites(Reader, Class, ClassVst, SnippetRoot, OutWrites))
	{
		return false;
	}

	if (!FModelBuilder::IsClassAdded(Class) && !CollectRemovedMemberDeclarations(Reader, Class, SnippetRoot, OutWrites.Removals))
	{
		return false;
	}

	if (!FModelBuilder::IsClassAdded(Class))
	{
		if (ClassVst != nullptr && !CollectClassRename(Class, *ClassVst, SnippetRoot, OutWrites.AtomPatches))
		{
			return false;
		}

		if (!CollectRenamedReferencePatches(Reader, Class, SnippetRoot, OutWrites.AtomPatches))
		{
			return false;
		}
	}

	if (!CollectClassAccessChange(Class, ClassVst, SnippetRoot, OutWrites)
		|| !CollectClassConstructorAccessChange(Class, ClassVst, SnippetRoot, OutWrites)
		|| !CollectClassSpecifierChanges(Class, ClassVst, SnippetRoot, OutWrites)
		|| !CollectClassEffectChanges(Class, ClassVst, SnippetRoot, OutWrites)
		|| !CollectClassAttributeWrites(Reader, WriteContext, Class, ClassVst, SnippetRoot, OutWrites))
	{
		return false;
	}

	return CollectSupertypeWrites(Reader, WriteContext, Class, ClassVst, SnippetRoot, OutWrites);
}

static bool ApplyAtomPatches(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const TArray<FPendingAtomPatch>& Patches,
	TArray<TPair<Verse::Vst::TNodePtr<Verse::Vst::Node>, EPendingSignChange>>& OutSignChanges)
{
	for (const FPendingAtomPatch& Patch : Patches)
	{
		Verse::Vst::TNodePtr<Verse::Vst::Node> CloneNode = FindInClone(Clone, Patch.Path);
		Verse::Vst::CAtom* Atom = CloneNode ? GetAtom(*CloneNode) : nullptr;
		if (Atom == nullptr)
		{
			UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
			return false;
		}

		Atom->_OriginalCode = FULangConversionUtils::FStringToULangStr(Patch.Text);

		if (Patch.SignChange != EPendingSignChange::None)
		{
			OutSignChanges.Emplace(CloneNode, Patch.SignChange);
		}
	}

	return true;
}

static bool ResolveRemovals(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const TArray<FPendingPath>& RemovalPaths,
	TArray<Verse::Vst::TNodePtr<Verse::Vst::Node>>& OutNodes)
{
	for (const FPendingPath& RemovalPath : RemovalPaths)
	{
		Verse::Vst::TNodePtr<Verse::Vst::Node> DefinitionNode = FindInClone(Clone, RemovalPath);
		if (!DefinitionNode)
		{
			UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
			return false;
		}

		OutNodes.Emplace(MoveTemp(DefinitionNode));
	}

	return true;
}

/** The reverse of ApplyFieldValueInsert: each definition's type spec stands in its place, with its newlines and the attributes written above it. */
static bool ApplyInitializerRemovals(const TArray<Verse::Vst::TNodePtr<Verse::Vst::Node>>& Definitions)
{
	for (const Verse::Vst::TNodePtr<Verse::Vst::Node>& DefinitionNode : Definitions)
	{
		Verse::Vst::Node* Body = DefinitionNode->AccessParent();
		const int32 ChildIndex = Body != nullptr ? FindChildIndex(*Body, *DefinitionNode) : INDEX_NONE;
		if (ChildIndex == INDEX_NONE || DefinitionNode->GetChildCount() == 0
			|| DefinitionNode->GetChildren()[0]->GetElementType() != Verse::Vst::NodeType::TypeSpec)
		{
			UE_LOGF(LogVerseCodeModel, Log, "The cloned syntax tree does not match the original.");
			return false;
		}

		const Verse::Vst::TNodeRef<Verse::Vst::Node> TypeSpecNode = DefinitionNode->GetChildren()[0]->CloneNode();
		TypeSpecNode->SetNumNewLinesAfter(DefinitionNode->NumNewLinesAfter());
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Comment : DefinitionNode->GetPrefixComments())
		{
			TypeSpecNode->AppendPrefixComment(Comment->CloneNode());
		}
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Comment : DefinitionNode->GetPostfixComments())
		{
			TypeSpecNode->AppendPostfixComment(Comment->CloneNode());
		}
		if (const Verse::Vst::TNodePtr<Verse::Vst::Clause>& Aux = DefinitionNode->GetAux())
		{
			for (int32 Index = Aux->GetChildCount() - 1; Index >= 0; --Index)
			{
				const Verse::Vst::Node& Holder = *Aux->GetChildren()[Index];
				if (Holder.GetElementType() == Verse::Vst::NodeType::Clause
					&& Holder.As<Verse::Vst::Clause>().GetForm() == Verse::Vst::Clause::EForm::IsPrependAttributeHolder)
				{
					TypeSpecNode->PrependAux(Holder.CloneNode());
				}
			}
		}

		Body->TakeChildAt(ChildIndex, TypeSpecNode);
	}

	return true;
}

static bool ApplyRemovals(const TArray<Verse::Vst::TNodePtr<Verse::Vst::Node>>& Nodes)
{
	for (const Verse::Vst::TNodePtr<Verse::Vst::Node>& DefinitionNode : Nodes)
	{
		Verse::Vst::Node* Arguments = DefinitionNode->AccessParent();
		const int32 ChildIndex = Arguments != nullptr ? FindChildIndex(*Arguments, *DefinitionNode) : INDEX_NONE;
		if (ChildIndex == INDEX_NONE)
		{
			UE_LOGF(LogVerseCodeModel, Log, "A node to remove is not a child of its parent in the cloned syntax tree.");
			return false;
		}

		Arguments->TakeChildAt(ChildIndex);

		if (Arguments->GetChildCount() == 0 && Arguments->GetElementType() == Verse::Vst::NodeType::Clause)
		{
			Verse::Vst::Clause& EmptiedClause = Arguments->As<Verse::Vst::Clause>();
			if (EmptiedClause.GetPunctuation() == Verse::Vst::Clause::EPunctuation::Colon)
			{
				EmptiedClause.SetForm(Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
				EmptiedClause.SetPunctuation(Verse::Vst::Clause::EPunctuation::Braces);
			}
		}
	}

	return true;
}

static bool ApplyPendingWrites(
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Clone,
	const FPendingWrites& PendingWrites,
	const TArray<FString>& RequiredUsings)
{
	TArray<TPair<Verse::Vst::TNodePtr<Verse::Vst::Node>, EPendingSignChange>> PendingSignChanges;
	if (!ApplyAtomPatches(Clone, PendingWrites.AtomPatches, PendingSignChanges))
	{
		return false;
	}

	// Resolved before any restructuring, applied last, and by node rather than by path: taking a child out
	// shifts its later siblings, which would invalidate index paths resolved against the original shape.
	TArray<Verse::Vst::TNodePtr<Verse::Vst::Node>> PendingRemovals;
	TArray<Verse::Vst::TNodePtr<Verse::Vst::Node>> PendingInitializerRemovals;
	if (!ResolveRemovals(Clone, PendingWrites.Removals, PendingRemovals)
		|| !ResolveRemovals(Clone, PendingWrites.InitializerRemovals, PendingInitializerRemovals))
	{
		return false;
	}

	// Aux only, so no child index shifts and every path resolved after this still holds.
	for (const FPendingAccessSpecifierInsert& Insert : PendingWrites.AccessSpecifierInserts)
	{
		if (!ApplyAccessSpecifierInsert(Clone, Insert))
		{
			return false;
		}
	}

	for (const FPendingAttributeInsert& Insert : PendingWrites.AttributeInserts)
	{
		if (!ApplyAttributeInsert(Clone, Insert))
		{
			return false;
		}
	}

	for (const FPendingStorageChange& Change : PendingWrites.StorageChanges)
	{
		if (!ApplyStorageChange(Clone, Change))
		{
			return false;
		}
	}

	// Before the inserts, so that a declaration reprinted around an inserted value carries the new type.
	for (const FPendingNodeReplacement& Replacement : PendingWrites.NodeReplacements)
	{
		if (!ApplyNodeReplacement(Clone, Replacement))
		{
			return false;
		}
	}

	// Restructuring happens after every path has been resolved, so no path is looked up in a tree that
	// has already had a level added or removed.
	for (const TPair<Verse::Vst::TNodePtr<Verse::Vst::Node>, EPendingSignChange>& SignChange : PendingSignChanges)
	{
		if (!ApplySignChange(*SignChange.Key, SignChange.Value))
		{
			return false;
		}
	}

	// Appended after the text rewrites, so no path collected against the original tree shifts.
	for (const FPendingArchetypeArgumentInsert& Insert : PendingWrites.ArchetypeArgumentInserts)
	{
		if (!ApplyArchetypeArgumentInsert(Clone, Insert))
		{
			return false;
		}
	}

	for (const FPendingArrayElementInsert& Insert : PendingWrites.ArrayElementInserts)
	{
		if (!ApplyArrayElementInsert(Clone, Insert))
		{
			return false;
		}
	}

	for (const FPendingFieldValueInsert& Insert : PendingWrites.FieldValueInserts)
	{
		if (!ApplyFieldValueInsert(Clone, Insert))
		{
			return false;
		}
	}

	for (const FPendingFieldDeclarationInsert& Insert : PendingWrites.FieldDeclarationInserts)
	{
		if (!ApplyFieldDeclarationInsert(Clone, Insert))
		{
			return false;
		}
	}

	for (const FPendingDeclarationNodeInsert& Insert : PendingWrites.DeclarationNodeInserts)
	{
		if (Insert.bIntoSnippet)
		{
			ApplyTopLevelDeclarationInsert(Clone, Insert.Node.AsRef());
		}
		else if (!ApplyDeclarationNodeInsert(Clone, Insert.ClassMacroPath, Insert.Node.AsRef()))
		{
			return false;
		}
	}

	if (!ApplyRemovals(PendingRemovals))
	{
		return false;
	}

	if (!ApplyInitializerRemovals(PendingInitializerRemovals))
	{
		return false;
	}

	// Last of all, because a class's first supertype adds a clause *before* its body and its last one takes
	// that clause away: either way every path resolved against the original shape reaches the body at one
	// index and this moves it.
	for (const FPendingSupertypeWrite& Write : PendingWrites.SupertypeWrites)
	{
		if (!ApplySupertypeWrite(Clone, Write))
		{
			return false;
		}
	}

	// After the supertype write, and so after everything: this adds a child to the SNIPPET, which shifts
	// every top-level sibling and would invalidate the ClassMacroPath the writes above resolve against.
	ApplyUsingInserts(Clone, RequiredUsings);
	return true;
}

FString FWriter::ExportValueText(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Scope,
	const FVerseCodeModelValue& Value)
{
	FWriteContext WriteContext = MakeWriteContext(Reader, Scope);
	const Verse::Vst::TNodePtr<Verse::Vst::Node> ValueNode = MakeInsertValueNode(
		Reader, WriteContext, Value, Scope.GetVersePath().ToString(), Verse::NullWhence());
	return ValueNode ? Private::ToFString(Verse::PrettyPrintVst(ValueNode.AsRef())).TrimStartAndEnd() : FString();
}

/**
 * Declaration printed with the `using` lines of the file the program declares SourceVersePath in: a class's own path,
 * or for a module's member, which has no one file, the member's. None for an invalid path, a declaration no build has seen.
 */
static FString ExportDeclarationText(
	const FVerseCodeModelProgramReader& Reader,
	const UE::Core::FVersePath& SourceVersePath,
	const FWriteContext& WriteContext,
	const Verse::Vst::TNodeRef<Verse::Vst::Node>& Declaration)
{
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Excerpt = Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New();
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> SnippetRoot = SourceVersePath.IsValid()
		? Reader.GetSnippetVstRoot(SourceVersePath)
		: uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
	if (SnippetRoot.IsSet())
	{
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : (*SnippetRoot)->GetChildren())
		{
			if (FWriter::IsUsingNode(*Child))
			{
				Excerpt->AppendChild(Child->CloneNode());
			}
		}
	}
	Excerpt->AppendChild(Declaration);
	ApplyUsingInserts(Excerpt, WriteContext.RequiredUsings);

	return Private::ToFString(Verse::PrettyPrintVst(Excerpt)).TrimStartAndEnd();
}

/** Where the program declares what a member's exported text takes its file's `using` lines from: see ExportDeclarationText. */
static UE::Core::FVersePath GetExportSourceVersePath(const FVerseCodeModelScope& Scope, const FVerseCodeModelMember& Member)
{
	if (const FVerseCodeModelClass* Class = CastNode<FVerseCodeModelClass>(&Scope))
	{
		return FModelBuilder::IsClassAdded(*Class) ? UE::Core::FVersePath() : Private::GetProgramVersePath(*Class);
	}

	return Member.GetSourceVersePath();
}

FString FWriter::ExportFieldText(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Scope,
	const FVerseCodeModelField& Field)
{
	const TSharedPtr<const FVerseCodeModelValue> Value = Field.GetValue().Pin();
	if (!Value.IsValid())
	{
		return FString();
	}

	FWriteContext WriteContext = MakeWriteContext(Reader, Scope);

	FPendingFieldDeclarationInsert Insert;
	if (!FillFieldDeclarationInsert(Reader, WriteContext, Field, *Value, Insert))
	{
		return FString();
	}

	return ExportDeclarationText(Reader, GetExportSourceVersePath(Scope, Field), WriteContext, MakeFieldDeclarationNode(Insert).As<Verse::Vst::Node>());
}

FString FWriter::ExportFunctionText(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Scope,
	const FVerseCodeModelFunction& Function)
{
	FWriteContext WriteContext = MakeWriteContext(Reader, Scope);

	const Verse::Vst::TNodePtr<Verse::Vst::Node> Node = MakeFunctionDeclarationNode(Reader, WriteContext, Function);
	if (!Node)
	{
		return FString();
	}

	return ExportDeclarationText(Reader, GetExportSourceVersePath(Scope, Function), WriteContext, Node.AsRef());
}

const FVerseCodeModelScope* FWriter::FindHeldOwningScope(const FVerseCodeModelNode& Node, const FVerseCodeModelProgramReader*& OutReader)
{
	const FVerseCodeModelScope* Owner = Node.GetOwningScope();
	const FVerseCodeModel* CodeModel = Owner != nullptr ? Owner->GetCodeModel() : nullptr;
	if (CodeModel == nullptr)
	{
		return nullptr;
	}

	if (const FVerseCodeModelClass* OwnerClass = CastNode<FVerseCodeModelClass>(Owner))
	{
		const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel->ClassInstances.Find(OwnerClass->GetVersePath());
		if (Instance == nullptr)
		{
			return nullptr;
		}

		Owner = &Instance->Get();
	}

	OutReader = CodeModel->Reader.Get();
	return Owner;
}

FString FWriter::ExportValueText(const FVerseCodeModelValue& Value)
{
	const FVerseCodeModelProgramReader* Reader = nullptr;
	const FVerseCodeModelScope* Scope = FindHeldOwningScope(Value, Reader);
	if (Scope == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The value is held by no open class or module.");
		return FString();
	}

	return ExportValueText(*Reader, *Scope, Value);
}

FString FWriter::ExportFieldText(const FVerseCodeModelField& Field)
{
	const FVerseCodeModelProgramReader* Reader = nullptr;
	const FVerseCodeModelScope* Scope = FindHeldOwningScope(Field, Reader);
	if (Scope == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is held by no open class or module.", *Field.GetName().ToString());
		return FString();
	}

	return ExportFieldText(*Reader, *Scope, Field);
}

FString FWriter::ExportFunctionText(const FVerseCodeModelFunction& Function)
{
	const FVerseCodeModelProgramReader* Reader = nullptr;
	const FVerseCodeModelScope* Scope = FindHeldOwningScope(Function, Reader);
	if (Scope == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is held by no open class or module.", *Function.GetName().ToString());
		return FString();
	}

	return ExportFunctionText(*Reader, *Scope, Function);
}

UE::Core::FVersePath FWriter::ResolveDeclaredType(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Scope,
	const FString& NameText,
	TConstArrayView<FString> UsingModulePaths,
	Private::FRefusalReasons& OutReasons)
{
	if (NameText.StartsWith(TEXT("/")))
	{
		const UE::Core::FVersePath FullPath = MakeVersePath(NameText);
		return Reader.HasVersePath(FullPath) ? FullPath : UE::Core::FVersePath();
	}

	FString ModuleLeaf;
	FString Leaf = NameText;
	NameText.Split(TEXT("."), &ModuleLeaf, &Leaf, ESearchCase::CaseSensitive, ESearchDir::FromEnd);

	const FWriteContext WriteContext = MakeWriteContext(Reader, Scope);

	TArray<UE::Core::FVersePath> Candidates;
	Reader.GatherAllNamedTypeVersePaths(Candidates);

	UE::Core::FVersePath Resolved;
	for (const UE::Core::FVersePath& Candidate : Candidates)
	{
		if (GetVersePathLeaf(Candidate) != Leaf
			|| (!ModuleLeaf.IsEmpty() && GetVersePathLeaf(GetVersePathParent(Candidate)) != ModuleLeaf))
		{
			continue;
		}

		const bool bIsUnderUsing = UsingModulePaths.ContainsByPredicate(
			[&Candidate](const FString& UsingModulePath)
			{
				return GetVersePathParent(Candidate) == MakeVersePath(UsingModulePath);
			});

		const uLang::CDefinition* Target = Reader.ResolveDefinition(Candidate);
		const bool bIsReachable = Target != nullptr
			&& (bIsUnderUsing
				|| !ModuleLeaf.IsEmpty()
				|| (WriteContext.FromScope != nullptr && Private::IsReachableByName(*WriteContext.FromScope, Target->_EnclosingScope)));
		if (!bIsReachable)
		{
			continue;
		}

		if (Resolved.IsValid())
		{
			OutReasons.Add(FString::Printf(TEXT("'%s' names more than one type from '%s'."), *NameText, *Scope.GetVersePath()));
			return UE::Core::FVersePath();
		}

		Resolved = Candidate;
	}

	if (!Resolved.IsValid())
	{
		OutReasons.Add(FString::Printf(TEXT("'%s' names no type reachable from '%s'."), *NameText, *Scope.GetVersePath()));
	}

	return Resolved;
}

FVerseCodeModelType FWriter::ParseDeclaredType(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelScope& Scope,
	const Verse::Vst::Node& TypeVst,
	TConstArrayView<FString> UsingModulePaths,
	Private::FRefusalReasons& OutReasons)
{
	// The parser's shape for prefixes is one flat call: `[]?int` is `[]`, then `?`, then `int`, so every leading `[]`
	// and `?` is a former over what follows them.
	if (TypeVst.GetElementType() == Verse::Vst::NodeType::PrePostCall && TypeVst.GetChildCount() >= 2)
	{
		using Op = Verse::Vst::PrePostCall::Op;

		const int32 ChildNum = TypeVst.GetChildCount();
		TArray<EVerseCodeModelTypeFormer> Formers;
		for (int32 Index = 0; Index < ChildNum - 1; ++Index)
		{
			const Verse::Vst::Node& Step = *TypeVst.GetChildren()[Index];
			if (Step.GetTag<Op>() == Op::Option)
			{
				Formers.Add(EVerseCodeModelTypeFormer::Option);
			}
			// An empty failable call is `[]`; one with a key in it is a map, read below.
			else if (Step.GetTag<Op>() == Op::FailCall && Step.GetChildCount() == 0)
			{
				Formers.Add(EVerseCodeModelTypeFormer::Array);
			}
			else
			{
				break;
			}
		}

		// `[k]v`: the key is the failable call's one argument, the value everything after it, itself a chain such as `[]int`.
		const int32 MapIndex = Formers.Num();
		const Verse::Vst::Node& MapStep = *TypeVst.GetChildren()[FMath::Min(MapIndex, ChildNum - 1)];
		if (MapIndex < ChildNum - 1 && MapStep.GetTag<Op>() == Op::FailCall && MapStep.GetChildCount() == 1)
		{
			const FVerseCodeModelType KeyType = ParseDeclaredType(Reader, Scope, *MapStep.GetChildren()[0], UsingModulePaths, OutReasons);
			FVerseCodeModelType ValueType;
			if (MapIndex + 1 == ChildNum - 1)
			{
				ValueType = ParseDeclaredType(Reader, Scope, *TypeVst.GetChildren()[ChildNum - 1], UsingModulePaths, OutReasons);
			}
			else
			{
				const Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Rest = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(TypeVst.Whence());
				for (int32 Index = MapIndex + 1; Index < ChildNum; ++Index)
				{
					Rest->AppendChild(TypeVst.GetChildren()[Index]->CloneNode());
				}
				ValueType = ParseDeclaredType(Reader, Scope, *Rest, UsingModulePaths, OutReasons);
			}

			FVerseCodeModelType Type = FVerseCodeModelType::Map(KeyType, MoveTemp(ValueType));
			for (int32 Index = Formers.Num() - 1; Index >= 0; --Index)
			{
				Type = Formers[Index] == EVerseCodeModelTypeFormer::Array ? FVerseCodeModelType::ArrayOf(MoveTemp(Type)) : FVerseCodeModelType::OptionOf(MoveTemp(Type));
			}
			return Type;
		}

		if (!Formers.IsEmpty())
		{
			FVerseCodeModelType Type;
			if (Formers.Num() == ChildNum - 1)
			{
				Type = ParseDeclaredType(Reader, Scope, *TypeVst.GetChildren()[ChildNum - 1], UsingModulePaths, OutReasons);
			}
			else
			{
				// What follows the formers is itself a chain, such as `subtype(t)`: parsed as a call of its own.
				const Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Rest = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(TypeVst.Whence());
				for (int32 Index = Formers.Num(); Index < ChildNum; ++Index)
				{
					Rest->AppendChild(TypeVst.GetChildren()[Index]->CloneNode());
				}
				Type = ParseDeclaredType(Reader, Scope, *Rest, UsingModulePaths, OutReasons);
			}

			for (int32 Index = Formers.Num() - 1; Index >= 0; --Index)
			{
				Type = Formers[Index] == EVerseCodeModelTypeFormer::Array ? FVerseCodeModelType::ArrayOf(MoveTemp(Type)) : FVerseCodeModelType::OptionOf(MoveTemp(Type));
			}
			return Type;
		}
	}

	if (TypeVst.GetElementType() == Verse::Vst::NodeType::PrePostCall && TypeVst.GetChildCount() == 2)
	{
		const Verse::Vst::PrePostCall& Call = TypeVst.As<Verse::Vst::PrePostCall>();
		const Verse::Vst::Node& Prefix = *Call.GetChildren()[0];
		const Verse::Vst::Node& Inner = *Call.GetChildren()[1];

		// `subtype(t)` and its constrained spellings: the name, then the bound as its one argument.
		const FString PrefixText = Prefix.GetElementType() == Verse::Vst::NodeType::Identifier ? Private::ToFString(Prefix.As<Verse::Vst::Identifier>()._OriginalCode) : FString();
		for (const EVerseCodeModelSubtypeConstraint Constraint : { EVerseCodeModelSubtypeConstraint::None, EVerseCodeModelSubtypeConstraint::Castable, EVerseCodeModelSubtypeConstraint::Concrete, EVerseCodeModelSubtypeConstraint::CastableConcrete })
		{
			if (PrefixText == FVerseCodeModelType::GetSubtypeMacroName(Constraint)
				&& Inner.GetTag<Verse::Vst::PrePostCall::Op>() == Verse::Vst::PrePostCall::Op::SureCall
				&& Inner.GetChildCount() == 1)
			{
				return FVerseCodeModelType::SubtypeOf(ParseDeclaredType(Reader, Scope, *Inner.GetChildren()[0], UsingModulePaths, OutReasons), Constraint);
			}
		}
	}

	// `tuple(a, b)` and `tuple()`: the elements, each spelled any way a type is.
	if (TypeVst.GetElementType() == Verse::Vst::NodeType::PrePostCall && TypeVst.GetChildCount() == 2)
	{
		const Verse::Vst::Node& Callee = *TypeVst.GetChildren()[0];
		const Verse::Vst::Node& ArgumentsVst = *TypeVst.GetChildren()[1];
		if (Callee.GetElementType() == Verse::Vst::NodeType::Identifier
			&& !Callee.As<Verse::Vst::Identifier>().IsQualified()
			&& Private::ToFString(Callee.As<Verse::Vst::Identifier>().GetSourceText()) == TupleTypeName
			&& ArgumentsVst.GetElementType() == Verse::Vst::NodeType::Clause
			&& ArgumentsVst.GetTag<Verse::Vst::PrePostCall::Op>() == Verse::Vst::PrePostCall::Op::SureCall)
		{
			const Verse::Vst::Node& ElementList = ArgumentsVst.GetChildCount() == 1 && ArgumentsVst.GetChildren()[0]->GetElementType() == Verse::Vst::NodeType::Commas
				? *ArgumentsVst.GetChildren()[0]
				: ArgumentsVst;

			TArray<FVerseCodeModelType> ElementTypes;
			for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& ElementVst : ElementList.GetChildren())
			{
				ElementTypes.Add(ParseDeclaredType(Reader, Scope, *ElementVst, UsingModulePaths, OutReasons));
			}
			return FVerseCodeModelType::Tuple(MoveTemp(ElementTypes));
		}
	}

	// `name(t, u)`: a parametric type given its type arguments, the name spelled any way a name is. Anything else called
	// this way - `weak_map(k, v)` - names no class and is left as text below.
	if (TypeVst.GetElementType() == Verse::Vst::NodeType::PrePostCall && TypeVst.GetChildCount() >= 2)
	{
		const int32 ChildNum = TypeVst.GetChildCount();
		const Verse::Vst::Node& ArgumentsVst = *TypeVst.GetChildren()[ChildNum - 1];
		if (ArgumentsVst.GetElementType() == Verse::Vst::NodeType::Clause
			&& ArgumentsVst.GetTag<Verse::Vst::PrePostCall::Op>() == Verse::Vst::PrePostCall::Op::SureCall
			&& ArgumentsVst.GetChildCount() >= 1)
		{
			FVerseCodeModelType Callee;
			if (ChildNum == 2)
			{
				Callee = ParseDeclaredType(Reader, Scope, *TypeVst.GetChildren()[0], UsingModulePaths, OutReasons);
			}
			else
			{
				const Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Name = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(TypeVst.Whence());
				for (int32 Index = 0; Index < ChildNum - 1; ++Index)
				{
					Name->AppendChild(TypeVst.GetChildren()[Index]->CloneNode());
				}
				Callee = ParseDeclaredType(Reader, Scope, *Name, UsingModulePaths, OutReasons);
			}

			if (Callee.IsValid() && Callee.GetKind() == EVerseCodeModelTypeKind::Named && Callee.GetTypeArguments().IsEmpty())
			{
				// Several arguments may sit in the clause or in a Commas node inside it.
				const Verse::Vst::Node& ArgumentList = ArgumentsVst.GetChildCount() == 1 && ArgumentsVst.GetChildren()[0]->GetElementType() == Verse::Vst::NodeType::Commas
					? *ArgumentsVst.GetChildren()[0]
					: ArgumentsVst;

				TArray<FVerseCodeModelType> TypeArguments;
				for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& ArgumentVst : ArgumentList.GetChildren())
				{
					TypeArguments.Add(ParseDeclaredType(Reader, Scope, *ArgumentVst, UsingModulePaths, OutReasons));
				}
				return FVerseCodeModelType::Named(Callee.GetVersePath(), MoveTemp(TypeArguments));
			}
		}
	}

	// A name qualified by a module, `(/Verse.org/Simulation:)agent`: the parser keeps the module's path as the
	// identifier's qualification, so the two make the definition's path. Other qualifiers are left to the name below.
	if (TypeVst.GetElementType() == Verse::Vst::NodeType::Identifier)
	{
		const Verse::Vst::Identifier& Identifier = TypeVst.As<Verse::Vst::Identifier>();
		if (Identifier.IsQualified() && Identifier.GetQualification()->GetElementType() == Verse::Vst::NodeType::PathLiteral)
		{
			const UE::Core::FVersePath FullPath = MakeChildVersePath(
				MakeVersePath(Private::ToFString(Identifier.GetQualification()->As<Verse::Vst::PathLiteral>().GetSourceText())),
				Private::ToFString(Identifier.GetSourceText()));
			return FVerseCodeModelType::Named(Reader.HasVersePath(FullPath) ? FullPath : UE::Core::FVersePath());
		}
	}

	const FString Text = Private::ToFString(Verse::PrettyPrintVst(TypeVst.GetSharedSelf())).TrimStartAndEnd();

	if (Text == FVerseCodeModelLogicValue::StaticTypeText)
	{
		return FVerseCodeModelType::Logic();
	}

	if (Text == FVerseCodeModelIntValue::StaticTypeText)
	{
		return FVerseCodeModelType::Int();
	}

	if (Text == FVerseCodeModelFloatValue::StaticTypeText)
	{
		return FVerseCodeModelType::Float();
	}

	if (Text == FVerseCodeModelStringValue::StaticTypeText)
	{
		return FVerseCodeModelType::String();
	}

	if (Text == FVerseCodeModelRationalValue::StaticTypeText)
	{
		return FVerseCodeModelType::Rational();
	}

	if (Text == FVerseCodeModelChar8Value::StaticTypeText)
	{
		return FVerseCodeModelType::Char8();
	}

	if (Text == FVerseCodeModelChar32Value::StaticTypeText)
	{
		return FVerseCodeModelType::Char32();
	}

	// A name: an identifier, a full Verse path, or the dotted `module.name` the parser leaves as a call chain of identifiers.
	bool bIsName = TypeVst.GetElementType() == Verse::Vst::NodeType::Identifier
		|| TypeVst.GetElementType() == Verse::Vst::NodeType::PathLiteral;
	if (TypeVst.GetElementType() == Verse::Vst::NodeType::PrePostCall && TypeVst.GetChildCount() > 1)
	{
		bIsName = true;
		for (int32 Index = 0; Index < TypeVst.GetChildCount(); ++Index)
		{
			const Verse::Vst::Node& Step = *TypeVst.GetChildren()[Index];
			const Verse::Vst::PrePostCall::Op StepOp = Step.GetTag<Verse::Vst::PrePostCall::Op>();
			bIsName = bIsName
				&& Step.GetElementType() == Verse::Vst::NodeType::Identifier
				&& StepOp == (Index == 0 ? Verse::Vst::PrePostCall::Op::Expression : Verse::Vst::PrePostCall::Op::DotIdentifier);
		}
	}

	if (bIsName)
	{
		return FVerseCodeModelType::Named(ResolveDeclaredType(Reader, Scope, Text, UsingModulePaths, OutReasons));
	}

	return FVerseCodeModelType::Unsupported(Text);
}

static const Verse::Vst::Node* FindTypeDeclarationVst(const Verse::Vst::Node& Node, const FString& TypeName);

/** `name<access> := class<constructor access><specifiers><effects>(supertypes) {}`: the declaration without its members, which are inserted into it. */
static uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ParseDeclarationSkeleton(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelClass& Class)
{
	FString SpecifiersText;
	if (Class.GetConstructorAccess().IsExplicit())
	{
		SpecifiersText += FString::Printf(TEXT("<%s>"), *Class.GetConstructorAccess().ToText());
	}
	for (const EVerseCodeModelClassSpecifier Specifier : Class.GetSpecifiers())
	{
		SpecifiersText += FString::Printf(TEXT("<%s>"), LexToString(Specifier));
	}
	SpecifiersText += Class.GetEffects().ToText();

	TArray<FString> SupertypeNames;
	for (const FVerseCodeModelSupertype& Supertype : Class.GetSupertypes())
	{
		if (!Supertype.IsRemoved())
		{
			SupertypeNames.Add(GetTerminalTypeText(Reader, WriteContext, Supertype.Type));
		}
	}
	const FString SupertypesText = SupertypeNames.IsEmpty() ? FString() : FString::Printf(TEXT("(%s)"), *FString::Join(SupertypeNames, TEXT(", ")));

	const FString SkeletonText = FString::Printf(TEXT("%s<%s> := %s%s%s {}\n"),
		*GetVersePathLeaf(Class.GetVersePath()),
		*Class.GetAccess().ToText(),
		*GetClassKindKeyword(Class.GetClassKind()),
		*SpecifiersText,
		*SupertypesText);
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Skeleton = Private::ParseVerseText(SkeletonText);
	UE_CLOGF(!Skeleton.IsSet(), LogVerseCodeModel, Log, "'%ls' does not parse as a class declaration.", *SkeletonText);
	return Skeleton;
}

/** Every member and block clause the class holds, as an insert into its skeleton: the declaration regenerated whole rather than patched. */
static bool CollectMemberInserts(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelClass& Class,
	const Verse::Vst::Node* ClassVst,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites)
{
	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields())
	{
		if (!Field->IsDeclarationRemoved()
			&& !CollectFieldDeclarationInsert(Reader, WriteContext, Class, *Field, ClassVst, SnippetRoot, OutWrites.FieldDeclarationInserts))
		{
			return false;
		}
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions())
	{
		if (!Function->IsDeclarationRemoved()
			&& !CollectFunctionDeclarationInsert(Reader, WriteContext, Class, *Function, ClassVst, SnippetRoot, OutWrites.DeclarationNodeInserts))
		{
			return false;
		}
	}

	for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class.GetBlockClauses())
	{
		if (!CollectBlockClauseInsert(Class, Private::MakeBlockClauseVst(BlockClause->GetBodyText()), ClassVst, SnippetRoot, OutWrites.DeclarationNodeInserts))
		{
			return false;
		}
	}

	return true;
}

/** The class's declaration regenerated whole from the model, its names spelled as WriteContext's form spells them. */
static Verse::Vst::TNodePtr<Verse::Vst::Node> RegenerateWholeDeclaration(
	const FVerseCodeModelProgramReader& Reader,
	FWriteContext& WriteContext,
	const FVerseCodeModelClass& Class)
{
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Skeleton = ParseDeclarationSkeleton(Reader, WriteContext, Class);
	if (!Skeleton.IsSet())
	{
		return nullptr;
	}

	FPendingWrites PendingWrites;
	Verse::Vst::Node* const SkeletonClassVst = GetSkeletonClassVst(**Skeleton);
	if (!CollectMemberInserts(Reader, WriteContext, Class, SkeletonClassVst, *Skeleton, PendingWrites))
	{
		return nullptr;
	}

	// Every attribute the class holds, not CollectClassAttributeWrites: that one writes the difference from the
	// compiled source, and the skeleton spells none of them.
	for (const FVerseCodeModelAttribute& Attribute : Class.GetAttributes())
	{
		if (!CollectClassAttributeInsert(Reader, WriteContext, Class, Attribute, SkeletonClassVst, *Skeleton, PendingWrites))
		{
			return nullptr;
		}
	}

	Verse::Vst::TNodeRef<Verse::Vst::Snippet> Clone = (*Skeleton)->CloneNode().As<Verse::Vst::Snippet>();
	if (!ApplyPendingWrites(Clone, PendingWrites, TArray<FString>()))
	{
		return nullptr;
	}

	PrettyPrinterFixUp::TrimSeparatorLineBreaks(*Clone);

	const Verse::Vst::Node* Declaration = FindTypeDeclarationVst(*Clone, GetVersePathLeaf(Class.GetVersePath()));
	if (Declaration == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not declared in its regenerated skeleton.", *Class.GetVersePath());
		return nullptr;
	}

	return Declaration->CloneNode();
}

bool FWriter::BuildDeclarationText(const FVerseCodeModelProgramReader& Reader, const FVerseCodeModelClass& Class, FString& OutText)
{
	FWriteContext WriteContext;
	WriteContext.Form = EWriteForm::HostedDeclaration;
	WriteContext.ClassVersePath = Class.GetVersePath();
	WriteContext.CodeModel = Class.GetCodeModel();

	const Verse::Vst::TNodePtr<Verse::Vst::Node> Declaration = RegenerateWholeDeclaration(Reader, WriteContext, Class);
	if (!Declaration)
	{
		return false;
	}

	// Trap: PrettyPrintVst visits the node it is given without printing that node's own `@attributes`, which only the
	// parent's walk prints, so the declaration is printed as the child of a snippet.
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Excerpt = Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New();
	Excerpt->AppendChild(Declaration.AsRef());
	OutText = Private::ToFString(Verse::PrettyPrintVst(Excerpt)).TrimStartAndEnd();
	return true;
}

/**
 * A generated class exported as its declaration regenerated whole, with the `using`s its names need. Never through
 * RegenerateSnippet, which refuses it: the program's copy is the last build's printing, and no file declares it.
 */
static FString ExportGeneratedClassText(const FVerseCodeModelProgramReader& Reader, const FVerseCodeModelClass& Class)
{
	FWriteContext WriteContext;
	WriteContext.ClassVersePath = Class.GetVersePath();
	WriteContext.CodeModel = Class.GetCodeModel();
	// From the module and not the class: the class is in the program only once a build has generated it, and then as
	// the last build had it.
	WriteContext.FromScope = FindDeepestModuleScope(Reader, Class.GetVersePath());

	const Verse::Vst::TNodePtr<Verse::Vst::Node> Declaration = RegenerateWholeDeclaration(Reader, WriteContext, Class);
	if (!Declaration)
	{
		return FString();
	}

	const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Excerpt = Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New();
	Excerpt->AppendChild(Declaration.AsRef());
	ApplyUsingInserts(Excerpt, WriteContext.RequiredUsings);
	return Private::ToFString(Verse::PrettyPrintVst(Excerpt)).TrimStartAndEnd();
}

/** The module paths the snippet's `using` lines already bring in. */
static void CollectExistingUsings(const Verse::Vst::Node& Snippet, TArray<FString>& OutModulePaths)
{
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Snippet.GetChildren())
	{
		if (!FWriter::IsUsingNode(*Child) || Child->GetChildCount() != 2 || Child->GetChildren()[1]->GetChildCount() != 1)
		{
			continue;
		}

		const Verse::Vst::Node& Path = *Child->GetChildren()[1]->GetChildren()[0];
		if (Path.GetElementType() == Verse::Vst::NodeType::PathLiteral)
		{
			OutModulePaths.Add(Private::ToFString(Path.As<Verse::Vst::PathLiteral>().GetSourceText()));
		}
	}
}

/** Whether Vst is the file FilePath's: snippet paths compare as the program's file keys do. */
static bool IsInFile(const Verse::Vst::Node& Vst, const FString& FilePath)
{
	return FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(Private::ToFString(Vst.GetSnippetPath())), FilePath);
}

/** The declarations the program has of Module in the file at FilePath that the model no longer holds: what a save takes out. */
static bool CollectRemovedModuleMemberDeclarations(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelVerseModule& Module,
	const FString& FilePath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingPath>& OutRemovals)
{
	const uLang::CDefinition* ModuleDefinition = Reader.ResolveDefinition(Module.GetVersePath());
	const uLang::CModule* SourceModule = ModuleDefinition != nullptr ? ModuleDefinition->AsNullable<uLang::CModule>() : nullptr;
	if (SourceModule == nullptr)
	{
		return true;
	}

	TSet<FName> RetainedFieldNames;
	for (const TSharedRef<const FVerseCodeModelField>& Field : Module.GetFields())
	{
		if (FModelBuilder::IsFieldDeclarationKept(*Field))
		{
			RetainedFieldNames.Add(FModelBuilder::GetMemberSourceName(*Field));
		}
	}

	TSet<TPair<FName, FString>> RetainedFunctions;
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module.GetFunctions())
	{
		const EVerseCodeModelWriteIntent Intent = FModelBuilder::GetMemberWriteIntent(*Function);
		if (Intent == EVerseCodeModelWriteIntent::Keep || Intent == EVerseCodeModelWriteIntent::Rewrite)
		{
			RetainedFunctions.Add(TPair<FName, FString>(FModelBuilder::GetMemberSourceName(*Function), Function->GetSignature()));
		}
	}

	for (const uLang::TSRef<uLang::CDefinition>& Definition : SourceModule->GetDefinitions())
	{
		const uLang::CDataDefinition* SourceField = Definition->AsNullable<uLang::CDataDefinition>();
		const uLang::CExpressionBase* Ast = SourceField != nullptr ? SourceField->GetAstNode() : nullptr;
		const Verse::Vst::Node* FieldVst = Ast != nullptr ? Ast->GetMappedVstNode() : nullptr;
		const FName FieldName = SourceField != nullptr ? FName(*Private::ToFString(SourceField->AsNameCString())) : NAME_None;
		if (FieldVst == nullptr || !IsInFile(*FieldVst, FilePath) || RetainedFieldNames.Contains(FieldName))
		{
			continue;
		}

		if (!CollectRemoval(*FieldVst, FieldName.ToString(), SnippetRoot, OutRemovals))
		{
			return false;
		}
	}

	// Only what the model holds is up for removal, as for a class: a function it left out stays in the source.
	TArray<const uLang::CFunction*> ModeledFunctions;
	Private::CollectModeledFunctions(*SourceModule, ModeledFunctions);
	for (const uLang::CFunction* SourceFunction : ModeledFunctions)
	{
		const Verse::Vst::Node* FunctionVst = SourceFunction->GetAstNode()->GetMappedVstNode();
		const FName FunctionName(*Private::ToFString(SourceFunction->AsNameCString()));
		if (!IsInFile(*FunctionVst, FilePath)
			|| RetainedFunctions.Contains(TPair<FName, FString>(FunctionName, Private::GetFunctionSignature(*SourceFunction))))
		{
			continue;
		}

		if (!CollectRemoval(*FunctionVst, FunctionName.ToString(), SnippetRoot, OutRemovals))
		{
			return false;
		}
	}

	return true;
}

/** The `name := module:` definitions of Module that the file at FilePath has: what a save of the removed module takes out. */
static bool CollectModulePartRemovals(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelVerseModule& Module,
	const FString& FilePath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	TArray<FPendingPath>& OutRemovals)
{
	const uLang::CDefinition* ModuleDefinition = Reader.ResolveDefinition(Module.GetVersePath());
	const uLang::CModule* SourceModule = ModuleDefinition != nullptr ? ModuleDefinition->AsNullable<uLang::CModule>() : nullptr;
	if (SourceModule == nullptr)
	{
		return true;
	}

	for (const uLang::CModulePart* Part : SourceModule->GetParts())
	{
		const uLang::CExprModuleDefinition* PartAst = Part->IsExplicitDefinition() ? Part->GetAstNode() : nullptr;
		const Verse::Vst::Node* PartVst = PartAst != nullptr ? PartAst->GetMappedVstNode() : nullptr;
		if (PartVst == nullptr || !IsInFile(*PartVst, FilePath))
		{
			continue;
		}

		// The definition `name := module:` around the macro, through the clause the parser may wrap it in.
		const Verse::Vst::Node* Declaration = PartVst;
		while (Declaration->GetParent() != nullptr && Declaration->GetElementType() != Verse::Vst::NodeType::Definition)
		{
			Declaration = Declaration->GetParent();
		}
		if (Declaration->GetElementType() != Verse::Vst::NodeType::Definition)
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no declaration in '%ls' to remove.", *Module.GetVersePath(), *FilePath);
			return false;
		}

		if (!CollectRemoval(*Declaration, Module.GetVersePath().ToString(), SnippetRoot, OutRemovals))
		{
			return false;
		}
	}

	return true;
}

/**
 * The writes of Module's own members that the file at FilePath declares, as the module has them: each kept one patched
 * in place, as a class's is. What their names need brought in is added to OutRequiredUsings.
 */
static bool CollectModuleMemberWrites(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelVerseModule& Module,
	const FString& FilePath,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot,
	FPendingWrites& OutWrites,
	TArray<FString>& OutRequiredUsings)
{
	// The whole declaration goes, members and all, so nothing else the module holds there is worth writing.
	if (Module.IsDeclarationRemoved())
	{
		return CollectModulePartRemovals(Reader, Module, FilePath, SnippetRoot, OutWrites.Removals);
	}

	FWriteContext WriteContext = MakeWriteContext(Reader, static_cast<const FVerseCodeModelScope&>(Module));
	for (const TSharedRef<const FVerseCodeModelField>& Field : Module.GetFields())
	{
		if (!FPaths::IsSamePath(FModelBuilder::GetMemberSourceFilePath(*Field), FilePath))
		{
			continue;
		}

		switch (FModelBuilder::GetMemberWriteIntent(*Field))
		{
		case EVerseCodeModelWriteIntent::Insert:
		{
			const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
			// A new member is written to the module's own file, at its top level: never inside a `name := module:`.
			FPendingFieldDeclarationInsert Insert;
			Insert.bIntoSnippet = true;
			if (!Value.IsValid() || !FillFieldDeclarationInsert(Reader, WriteContext, *Field, *Value, Insert))
			{
				UE_LOGF(LogVerseCodeModel, Log, "'%ls' could not be declared in '%ls'.", *Field->GetVersePath(), *FilePath);
				return false;
			}
			OutWrites.FieldDeclarationInserts.Emplace(MoveTemp(Insert));
			continue;
		}

		// A member taken out leaves the list, and is found missing below; none is flagged.
		case EVerseCodeModelWriteIntent::Remove:
			continue;

		case EVerseCodeModelWriteIntent::Rewrite:
		case EVerseCodeModelWriteIntent::Keep:
			break;
		}

		if (!CollectKeptFieldWrites(Reader, WriteContext, *Field, SnippetRoot, OutWrites))
		{
			return false;
		}
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module.GetFunctions())
	{
		if (!FPaths::IsSamePath(FModelBuilder::GetMemberSourceFilePath(*Function), FilePath))
		{
			continue;
		}

		switch (FModelBuilder::GetMemberWriteIntent(*Function))
		{
		case EVerseCodeModelWriteIntent::Insert:
		{
			FPendingDeclarationNodeInsert Insert;
			Insert.bIntoSnippet = true;
			Insert.Node = MakeFunctionDeclarationNode(Reader, WriteContext, *Function);
			if (!Insert.Node)
			{
				UE_LOGF(LogVerseCodeModel, Log, "'%ls' could not be declared in '%ls'.", *Function->GetVersePath(), *FilePath);
				return false;
			}
			OutWrites.DeclarationNodeInserts.Emplace(MoveTemp(Insert));
			continue;
		}

		case EVerseCodeModelWriteIntent::Remove:
			continue;

		case EVerseCodeModelWriteIntent::Rewrite:
		case EVerseCodeModelWriteIntent::Keep:
			break;
		}

		if (!CollectKeptFunctionWrites(Reader, WriteContext, *Function, SnippetRoot, OutWrites))
		{
			return false;
		}
	}

	if (!CollectRemovedModuleMemberDeclarations(Reader, Module, FilePath, SnippetRoot, OutWrites.Removals))
	{
		return false;
	}

	for (const FString& Using : WriteContext.RequiredUsings)
	{
		OutRequiredUsings.AddUnique(Using);
	}
	return true;
}

/** What a regeneration writes into a snippet, gathered against the tree the snippet was read as. */
struct FSnippetWrites
{
	uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> SnippetRoot;

	FPendingWrites PendingWrites;

	/** The module paths the written names need, those the snippet already brings in included. */
	TArray<FString> RequiredUsings;
};

static bool CollectSnippetWrites(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	TConstArrayView<const FVerseCodeModelClass*> Companions,
	TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions,
	FSnippetWrites& OutWrites)
{
	// Trap: the program does hold a snippet for a generated class, the last build's printing of this same class, and its
	// supertypes and members stay pending inserts since no build refreshes them. Written over that snippet, every one of
	// them would be declared twice: SM_X := class(SM_X_reflected, SM_X_reflected).
	if (FModelBuilder::IsClassGenerated(Class))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is generated from an asset; no file declares it.", *Class.GetVersePath());
		return false;
	}

	const bool bIsAdded = FModelBuilder::IsClassAdded(Class);

	OutWrites.SnippetRoot = bIsAdded
		? ParseAddedClassSkeleton(Class)
		: Reader.GetSnippetVstRoot(Private::GetProgramVersePath(Class));
	if (!OutWrites.SnippetRoot.IsSet())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no source snippet to regenerate.", *Class.GetVersePath());
		return false;
	}

	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRef = *OutWrites.SnippetRoot;
	FPendingWrites& PendingWrites = OutWrites.PendingWrites;
	TArray<FString>& RequiredUsings = OutWrites.RequiredUsings;

	TArray<const FVerseCodeModelClass*> DeclaredClasses;
	DeclaredClasses.Add(&Class);

	// An added class is regenerated from its skeleton, which no other class is declared in.
	if (!bIsAdded)
	{
		for (const FVerseCodeModelClass* Companion : Companions)
		{
			if (Companion == nullptr || Companion == &Class || FModelBuilder::IsClassAdded(*Companion))
			{
				continue;
			}

			DeclaredClasses.Add(Companion);
		}
	}

	for (const FVerseCodeModelClass* DeclaredClass : DeclaredClasses)
	{
		const Verse::Vst::Node* ClassVst = bIsAdded
			? GetSkeletonClassVst(*SnippetRef)
			: GetClassVst(Reader, Private::GetProgramVersePath(*DeclaredClass));

		FWriteContext WriteContext = MakeWriteContext(Reader, *DeclaredClass);
		if (!CollectPendingWrites(Reader, WriteContext, *DeclaredClass, ClassVst, SnippetRef, PendingWrites))
		{
			UE_CLOGF(DeclaredClass != &Class, LogVerseCodeModel, Log, "'%ls' shares its file with '%ls', which could not be written.", *Class.GetVersePath(), *DeclaredClass->GetVersePath());
			return false;
		}

		for (const FString& Using : WriteContext.RequiredUsings)
		{
			RequiredUsings.AddUnique(Using);
		}
	}

	// The members of modules that this file declares: a file is regenerated as one text, so they go out with its classes.
	if (!bIsAdded)
	{
		for (const FVerseCodeModelVerseModule* Module : ModuleCompanions)
		{
			if (Module != nullptr && !CollectModuleMemberWrites(Reader, *Module, FModelBuilder::GetClassSourceFilePath(Class), SnippetRef, PendingWrites, RequiredUsings))
			{
				UE_LOGF(LogVerseCodeModel, Log, "'%ls' shares its file with members of '%ls', which could not be written.", *Class.GetVersePath(), *Module->GetVersePath());
				return false;
			}
		}
	}

	return true;
}

/** A clone of the snippet Writes was gathered against with every write made in it, for printing whole. */
static uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ApplySnippetWrites(const FVerseCodeModelProgramReader& Reader, FSnippetWrites& Writes)
{
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRef = *Writes.SnippetRoot;
	const FPendingWrites& PendingWrites = Writes.PendingWrites;
	TArray<FString>& RequiredUsings = Writes.RequiredUsings;

	// The clone is what gets mutated and printed, so the compiler's tree stays untouched and its
	// loci stay consistent with the text on disk.
	Verse::Vst::TNodeRef<Verse::Vst::Snippet> Clone = SnippetRef->CloneNode().As<Verse::Vst::Snippet>();

	TArray<FString> ExistingUsings;
	CollectExistingUsings(*Clone, ExistingUsings);
	RequiredUsings.RemoveAll([&ExistingUsings](const FString& Using)
		{
			return ExistingUsings.Contains(Using);
		});

	if (!ApplyPendingWrites(Clone, PendingWrites, RequiredUsings))
	{
		return uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
	}

	return Clone;
}

/**
 * @param Companions	Other modified classes of the same file, written into the same clone. Every path is
 *						resolved against the one compiled tree, and the apply order keeps them valid across
 *						classes as it does within one: inserts append, removals go by node.
 * @param ModuleCompanions	Modules with modified members declared in the same file, whose kept members' writes go
 *						into the same clone.
 */
static uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> RegenerateSnippet(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	TConstArrayView<const FVerseCodeModelClass*> Companions = TConstArrayView<const FVerseCodeModelClass*>(),
	TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions = TConstArrayView<const FVerseCodeModelVerseModule*>())
{
	FSnippetWrites Writes;
	if (!CollectSnippetWrites(Reader, Class, Companions, ModuleCompanions, Writes))
	{
		return uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
	}

	return ApplySnippetWrites(Reader, Writes);
}

static FWriter::FRegenerateStats GRegenerateStats;

const FWriter::FRegenerateStats& FWriter::GetRegenerateStats()
{
	return GRegenerateStats;
}

/** A node built for a write, printed on its own: without the line breaks it would be followed by among siblings. */
static FString PrintFragment(const Verse::Vst::Node& Node)
{
	return Private::ToFString(Verse::PrettyPrintVst(Node.GetSharedSelf())).TrimStartAndEnd();
}

/**
 * PrintFragment for a declaration no tree holds yet: printed as a snippet's, which is what prints the attributes and
 * the comments written before it. Trap: the declaration is left a child of a snippet that is gone.
 */
static FString PrintDeclarationFragment(const Verse::Vst::TNodeRef<Verse::Vst::Node>& Declaration)
{
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Excerpt = Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New();
	Excerpt->AppendChild(Declaration);
	return Private::ToFString(Verse::PrettyPrintVst(Excerpt)).TrimStartAndEnd();
}

/** A node of a declaration held for a write, printed on its own. The declaration keeps the node: a copy is printed. */
static FString PrintNodeOfDeclaration(const Verse::Vst::Node& Node, bool bWithComments)
{
	const Verse::Vst::TNodeRef<Verse::Vst::Node> Copy = Node.CloneNode();
	FString Text = bWithComments || Copy->GetElementType() == Verse::Vst::NodeType::Definition ? PrintDeclarationFragment(Copy) : PrintFragment(*Copy);
	if (!bWithComments && !Node.GetPrefixComments().IsEmpty())
	{
		while (Text.StartsWith(TEXT("#"), ESearchCase::CaseSensitive))
		{
			int32 LineEnd = INDEX_NONE;
			Text = Text.FindChar(TEXT('\n'), LineEnd) ? Text.RightChop(LineEnd + 1).TrimStart() : FString();
		}
	}
	return Text;
}

/**
 * Writes every pending write into Splicer, each as the edit of the text its node was parsed from. False when one
 * cannot be, for the reason Splicer keeps, or for none when a write names no node.
 *
 * Trap: the nodes the writes carry are printed in trees made for the printing, so the writes cannot be applied to a
 * clone afterwards.
 *
 * @param bSpliceDifferences	Whether a declaration that takes the place of another is written by what the two differ by
 */
static bool SplicePendingWrites(FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root, const FPendingWrites& PendingWrites, bool bSpliceDifferences)
{
	// As ApplyPendingWrites leaves them: a node replaced or removed takes with it the names respelled inside it, which
	// the splicer would refuse as two edits of one text.
	TSet<const Verse::Vst::Node*> ReplacedOrRemoved;
	for (const FPendingNodeReplacement& Replacement : PendingWrites.NodeReplacements)
	{
		ReplacedOrRemoved.Add(Replacement.NodePath.Node);
	}
	for (const FPendingPath& Removal : PendingWrites.Removals)
	{
		ReplacedOrRemoved.Add(Removal.Node);
	}

	const auto IsReplacedOrRemoved = [&ReplacedOrRemoved](const Verse::Vst::Node* Node)
	{
		for (; Node != nullptr; Node = Node->GetParent())
		{
			if (ReplacedOrRemoved.Contains(Node))
			{
				return true;
			}
		}
		return false;
	};

	// A renamed member's declaration is respelled as what it declares and again as a use of it: the same patch twice.
	TMap<const Verse::Vst::Node*, const FPendingAtomPatch*> PatchedAtoms;
	for (const FPendingAtomPatch& Patch : PendingWrites.AtomPatches)
	{
		const Verse::Vst::Node* Node = Patch.Path.Node;
		if (Node != nullptr && IsReplacedOrRemoved(Node))
		{
			continue;
		}

		const FPendingAtomPatch* const* Earlier = PatchedAtoms.Find(Node);
		if (Earlier != nullptr && (*Earlier)->SignChange == Patch.SignChange && (*Earlier)->Text.Equals(Patch.Text, ESearchCase::CaseSensitive))
		{
			continue;
		}
		PatchedAtoms.Add(Node, &Patch);

		if (!Node
			|| !Splicer.ReplaceAtom(*Node, Patch.Text)
			|| (Patch.SignChange == EPendingSignChange::AddNegation && !Splicer.AddNegation(*Node))
			|| (Patch.SignChange == EPendingSignChange::RemoveNegation && !Splicer.RemoveNegation(*Node)))
		{
			return false;
		}
	}

	for (const FPendingAccessSpecifierInsert& Insert : PendingWrites.AccessSpecifierInserts)
	{
		const Verse::Vst::Node* Node = Insert.NamePath.Node;
		if (!Node || !Splicer.AppendSpecifier(*Node, Insert.SpecifierText))
		{
			return false;
		}
	}

	for (const FPendingAttributeInsert& Insert : PendingWrites.AttributeInserts)
	{
		const Verse::Vst::Node* Node = Insert.DeclarationPath.Node;
		FString AttributeText = TEXT("@");
		if (Insert.ArgumentsNode)
		{
			AttributeText += PrintFragment(*Insert.ArgumentsNode);
		}
		else if (Insert.Argument.IsSet())
		{
			AttributeText += PrintFragment(*MakeAttributeCallNode(Insert.NameText, *Insert.Argument));
		}
		else
		{
			AttributeText += Insert.NameText;
		}

		if (!Node || !Splicer.AppendAttribute(*Node, AttributeText))
		{
			return false;
		}
	}

	for (const FPendingStorageChange& Change : PendingWrites.StorageChanges)
	{
		const Verse::Vst::Node* Node = Change.NodePath.Node;
		if (!Node || !(Change.Storage == EVerseCodeModelFieldStorage::Var ? Splicer.MakeVar(*Node, Change.VarSpecifierText) : Splicer.MakeValue(*Node)))
		{
			return false;
		}
	}

	for (const FPendingNodeReplacement& Replacement : PendingWrites.NodeReplacements)
	{
		const Verse::Vst::Node* Node = Replacement.NodePath.Node;
		if (!Node)
		{
			return false;
		}

		bool bReplaced = false;
		if (Replacement.bIsSpecifier)
		{
			bReplaced = Splicer.ReplaceSpecifier(*Node, PrintFragment(*Replacement.Node));
		}
		else if (Replacement.bWithComments)
		{
			bReplaced = Splicer.ReplaceNodeAndComments(*Node, PrintDeclarationFragment(Replacement.Node.AsRef()));
		}
		else
		{
			const bool bIsDefinition = Replacement.Node->GetElementType() == Verse::Vst::NodeType::Definition;
			bool bIsPrintedWhole = false;
			FString DiffFailure;
			if (bSpliceDifferences && bIsDefinition && Splicer.SpliceDiff(*Node, *Replacement.Node, PrintNodeOfDeclaration, bIsPrintedWhole, DiffFailure))
			{
				bReplaced = true;
				if (bIsPrintedWhole)
				{
					++GRegenerateStats.FunctionPrintedNum;
					UE_LOGF(LogVerseCodeModel, Verbose, "A declaration at line %d differs from its source in itself, so it is written whole as printed.", static_cast<int32>(Node->Whence().BeginRow()) + 1);
				}
			}
			else
			{
				if (bIsDefinition)
				{
					++GRegenerateStats.FunctionPrintedNum;
				}
				if (!DiffFailure.IsEmpty())
				{
					UE_LOGF(LogVerseCodeModel, Verbose, "A declaration at line %d is not written by its differences, so it is written whole as printed: %ls.", static_cast<int32>(Node->Whence().BeginRow()) + 1, *DiffFailure);
				}
				bReplaced = Splicer.ReplaceNodeWith(*Node, bIsDefinition ? PrintDeclarationFragment(Replacement.Node.AsRef()) : PrintFragment(*Replacement.Node));
			}
		}

		if (!bReplaced)
		{
			return false;
		}
	}

	for (const FPendingArchetypeArgumentInsert& Insert : PendingWrites.ArchetypeArgumentInserts)
	{
		const Verse::Vst::Node* Node = Insert.ArchetypePath.Node;
		if (!Node || !Splicer.AppendArgument(*Node, Insert.NameText + TEXT(" := ") + PrintFragment(*Insert.ValueNode)))
		{
			return false;
		}
	}

	for (const FPendingArrayElementInsert& Insert : PendingWrites.ArrayElementInserts)
	{
		const Verse::Vst::Node* Node = Insert.ArrayPath.Node;
		if (!Node || !Splicer.AppendArgument(*Node, PrintFragment(*Insert.ValueNode)))
		{
			return false;
		}
	}

	for (const FPendingFieldValueInsert& Insert : PendingWrites.FieldValueInserts)
	{
		const Verse::Vst::Node* Node = Insert.TypeSpecPath.Node;
		if (!Node || !Splicer.AppendInitializer(*Node, PrintFragment(*Insert.ValueNode)))
		{
			return false;
		}
	}

	for (const FPendingFieldDeclarationInsert& Insert : PendingWrites.FieldDeclarationInserts)
	{
		const FString DeclarationText = PrintDeclarationFragment(MakeFieldDeclarationNode(Insert));
		const Verse::Vst::Node* Node = Insert.ClassMacroPath.Node;
		if (Insert.bIntoSnippet ? !Splicer.AppendTopLevelDeclaration(Root, DeclarationText) : (!Node || !Splicer.AppendMember(*Node, DeclarationText)))
		{
			return false;
		}
	}

	for (const FPendingDeclarationNodeInsert& Insert : PendingWrites.DeclarationNodeInserts)
	{
		const FString DeclarationText = PrintDeclarationFragment(Insert.Node.AsRef());
		const Verse::Vst::Node* Node = Insert.ClassMacroPath.Node;
		if (Insert.bIntoSnippet ? !Splicer.AppendTopLevelDeclaration(Root, DeclarationText) : (!Node || !Splicer.AppendMember(*Node, DeclarationText)))
		{
			return false;
		}
	}

	for (const FPendingPath& Removal : PendingWrites.Removals)
	{
		const Verse::Vst::Node* Node = Removal.Node;
		if (!Node || !Splicer.RemoveNode(*Node))
		{
			return false;
		}
	}

	for (const FPendingSupertypeWrite& Write : PendingWrites.SupertypeWrites)
	{
		const Verse::Vst::Node* Node = Write.ClassMacroPath.Node;
		if (!Node || !Splicer.AppendSupertypes(*Node, Write.NamesToAdd))
		{
			return false;
		}
	}

	return true;
}

static int32 GetPendingWriteNum(const FPendingWrites& PendingWrites)
{
	return PendingWrites.AtomPatches.Num()
		+ PendingWrites.SupertypeWrites.Num()
		+ PendingWrites.AccessSpecifierInserts.Num()
		+ PendingWrites.AttributeInserts.Num()
		+ PendingWrites.StorageChanges.Num()
		+ PendingWrites.ArchetypeArgumentInserts.Num()
		+ PendingWrites.ArrayElementInserts.Num()
		+ PendingWrites.FieldValueInserts.Num()
		+ PendingWrites.FieldDeclarationInserts.Num()
		+ PendingWrites.DeclarationNodeInserts.Num()
		+ PendingWrites.NodeReplacements.Num()
		+ PendingWrites.Removals.Num();
}

/** Whether the snippet Writes was gathered against is left declaring nothing once they are made: only its `using` lines, or nothing. */
static bool DeclaresNothingAfter(const FSnippetWrites& Writes)
{
	const FPendingWrites& PendingWrites = Writes.PendingWrites;
	if (PendingWrites.FieldDeclarationInserts.ContainsByPredicate([](const FPendingFieldDeclarationInsert& Insert) { return Insert.bIntoSnippet; })
		|| PendingWrites.DeclarationNodeInserts.ContainsByPredicate([](const FPendingDeclarationNodeInsert& Insert) { return Insert.bIntoSnippet; }))
	{
		return false;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : (*Writes.SnippetRoot)->GetChildren())
	{
		const bool bIsRemoved = PendingWrites.Removals.ContainsByPredicate([&Child](const FPendingPath& Removal) { return Removal.Node == &*Child; });
		if (!bIsRemoved && !FWriter::IsUsingNode(*Child))
		{
			return false;
		}
	}
	return true;
}

/** A file with its writes made in a copy of its syntax tree, and that copy printed. */
struct FWholeFile
{
	FWholeFile(const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& InTree, FString&& InText)
		: Tree(InTree)
		, Text(MoveTemp(InText))
	{
	}

	Verse::Vst::TNodeRef<Verse::Vst::Snippet> Tree;
	FString Text;
};

/**
 * The text Writes.SnippetRoot was parsed from with every write of Writes made in it and nothing else changed: with
 * none to make, the text as it is. False, with OutSourceText untouched and the reason in OutReason, when the writes
 * cannot be made in the text for certain: the caller prints the file whole.
 *
 * @param DisplayName	What the regeneration was asked for, a class's path or a file's, for the log
 * @param SnippetOwnerVersePath	A definition the snippet declares, by which the reader finds its text
 * @param Writes	Trap: not to be applied to a clone afterwards, see SplicePendingWrites.
 * @param bSpliceDifferences	See SplicePendingWrites
 * @param PrintWhole	The file printed whole with the same writes, gathered anew; null when it cannot be
 */
static bool RegenerateFileBySplicing(
	const FVerseCodeModelProgramReader& Reader,
	const TCHAR* DisplayName,
	const UE::Core::FVersePath& SnippetOwnerVersePath,
	FSnippetWrites& Writes,
	bool bSpliceDifferences,
	TFunctionRef<const FWholeFile*()> PrintWhole,
	double StartSeconds,
	FString& OutSourceText,
	FString& OutReason)
{
	if (!Private::IsRegenerateBySplicingEnabled())
	{
		OutReason = TEXT("splicing is switched off");
		return false;
	}

	// SplicePendingWrites has no splice for these.
	const FPendingWrites& UnsplicedWrites = Writes.PendingWrites;
	if (!UnsplicedWrites.InitializerRemovals.IsEmpty())
	{
		OutReason = TEXT("a field loses its value");
		return false;
	}

	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& SnippetRoot = *Writes.SnippetRoot;

	// The file stops being the text the tree was parsed from at the first save, spliced or printed whole, and the
	// check cannot see every difference: the text is checked at the first regeneration, whatever its writes, and what
	// the check found is kept until the next build. Every later save writes into the kept text.
	if (const FString* KeptMismatch = Reader.FindSourceTextMismatch(*SnippetRoot))
	{
		OutReason = FString::Printf(TEXT("the file's text is not the text its syntax tree was parsed from (%s)"), **KeptMismatch);
		return false;
	}

	double CheckSeconds = 0.0;
	TSharedPtr<const FSourceText> SourceText = Reader.FindVerifiedSourceText(*SnippetRoot);
	const bool bCheckedSourceText = !SourceText.IsValid();
	if (bCheckedSourceText)
	{
		const double CheckStart = FPlatformTime::Seconds();
		const TSharedRef<const FSourceText> ReadText = MakeShared<FSourceText>(Reader.GetSourceText(SnippetOwnerVersePath));
		FString Mismatch;
		if (!IsSourceOfSnippet(*ReadText, *SnippetRoot, &Mismatch))
		{
			OutReason = FString::Printf(TEXT("the file's text is not the text its syntax tree was parsed from (%s)"), *Mismatch);
			Reader.KeepSourceTextMismatch(SnippetRoot, MoveTemp(Mismatch));
			return false;
		}

		Reader.KeepVerifiedSourceText(SnippetRoot, ReadText);
		SourceText = ReadText;
		CheckSeconds = FPlatformTime::Seconds() - CheckStart;
	}

	FSnippetSplicer Splicer(*SourceText);

	TArray<FString> ExistingUsings;
	CollectExistingUsings(*SnippetRoot, ExistingUsings);
	const TArray<FString> AddedUsings = Writes.RequiredUsings.FilterByPredicate([&ExistingUsings](const FString& Using)
		{
			return !ExistingUsings.Contains(Using);
		});

	FString SplicedText;
	TSet<const Verse::Vst::Node*>* ReparsedDefinitions = Reader.FindReparsedDefinitions(*SnippetRoot);
	if (!SplicePendingWrites(Splicer, *SnippetRoot, Writes.PendingWrites, bSpliceDifferences)
		|| !Splicer.AppendUsings(*SnippetRoot, AddedUsings)
		|| ReparsedDefinitions == nullptr
		|| !Splicer.VerifyEditedText(*SnippetRoot, *ReparsedDefinitions)
		|| !Splicer.Apply(SplicedText))
	{
		OutReason = Splicer.GetFailureReason().IsEmpty() ? FString(TEXT("a write names a node its syntax tree does not have")) : Splicer.GetFailureReason();
		return false;
	}

	// The last guard against a wrong file: what an edit that adds, removes or replaces wrote is parsed before it is
	// kept, and kept only when it is the syntax of the file printed whole: that of the tree it is printed from, or
	// what its text parses to with the characters outside ASCII written as the edits write them, which differ where
	// the printer spells a node as another. The same pending writes make the
	// same text at every regeneration until a build, so the answer for the last text is kept with the text it was
	// made from, and compared whole rather than by a hash of the writes: two texts that are the same parse the same,
	// whatever made them.
	const TCHAR* ResultParse = TEXT("not parsed");
	double ParseSeconds = 0.0;
	if (Splicer.ChangesStructure())
	{
		FVerseCodeModelProgramReader::FResultParse* Kept = Reader.FindResultParse(*SnippetRoot, bSpliceDifferences);
		bool bIsSyntaxOfWholePrint = false;
		if (Kept != nullptr && Kept->bIsSyntaxOfWholePrint.IsSet() && Kept->Text == SplicedText)
		{
			bIsSyntaxOfWholePrint = *Kept->bIsSyntaxOfWholePrint;
			++GRegenerateStats.ResultParseCacheHitNum;
			ResultParse = TEXT("parsed by an earlier regeneration");
			OutReason = TEXT("the text with the edits made is not the syntax the file printed whole has, as an earlier regeneration found");
		}
		else
		{
			const double ParseStart = FPlatformTime::Seconds();
			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> SplicedSnippet = Private::ParseVerseText(SplicedText);
			if (!SplicedSnippet.IsSet())
			{
				OutReason = TEXT("the text with the edits made does not parse");
			}
			else
			{
				const FWholeFile* Whole = PrintWhole();
				FString Difference;
				if (Whole == nullptr)
				{
					OutReason = TEXT("the file, which the text with the edits made is compared with, cannot be printed whole");
				}
				else if (IsSameSyntax(**SplicedSnippet, *Whole->Tree, &Difference))
				{
					bIsSyntaxOfWholePrint = true;
				}
				else
				{
					const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> WholeSnippet = Private::ParseVerseText(UnescapeNonAscii(Whole->Text));
					FString TextDifference;
					if (WholeSnippet.IsSet() && IsSameSyntax(**SplicedSnippet, **WholeSnippet, &TextDifference))
					{
						bIsSyntaxOfWholePrint = true;
					}
					else
					{
						OutReason = FString::Printf(TEXT("the text with the edits made is not the syntax the file printed whole has (%s; its text %s)"),
							*Difference, WholeSnippet.IsSet() ? *TextDifference : TEXT("does not parse"));
					}
				}
			}

			ParseSeconds = FPlatformTime::Seconds() - ParseStart;
			++GRegenerateStats.ResultParseNum;
			ResultParse = TEXT("parsed");
			if (Kept != nullptr)
			{
				Kept->Text = SplicedText;
				Kept->bIsSyntaxOfWholePrint = bIsSyntaxOfWholePrint;
			}
		}

		if (!bIsSyntaxOfWholePrint)
		{
			UE_LOGF(LogVerseCodeModel, Verbose, "'%ls' is not kept as spliced%ls: %ls.", DisplayName, bSpliceDifferences ? TEXT(" with its functions written by their differences") : TEXT(""), *OutReason);
			UE_LOGF(LogVerseCodeModel, VeryVerbose, "The text not kept:\n%ls", *SplicedText);
			return false;
		}
	}

	OutSourceText = MoveTemp(SplicedText);
	++GRegenerateStats.SplicedNum;

	for (const FString& ModulePath : AddedUsings)
	{
		UE_LOGF(LogVerseCodeModel, Log, "Adding `using { %ls }`.", *ModulePath);
	}

	const FSnippetSplicer::FStats Stats = Splicer.GetStats();
	UE_LOGF(LogVerseCodeModel, Log,
		"Regenerated '%ls' by splicing in %.3f ms. Writes: %d. Splices: %d, replacing %d of %d characters by %d. "
		"Text: %ls, in %.3f ms; definitions parsed again: %d%ls. Result: %ls, in %.3f ms. Since start: %d spliced, %d printed whole, %d functions printed whole.",
		DisplayName, (FPlatformTime::Seconds() - StartSeconds) * 1000.0,
		GetPendingWriteNum(Writes.PendingWrites) + AddedUsings.Num(),
		Stats.Splices.SpliceNum, Stats.Splices.RemovedLen, SourceText->Len(), Stats.Splices.WrittenLen,
		bCheckedSourceText ? TEXT("checked against the tree, first regeneration since the build") : TEXT("kept from an earlier regeneration"), CheckSeconds * 1000.0,
		Stats.ReparsedDefinitionNum, Stats.bReparsedWholeText ? TEXT(" and the whole text") : TEXT(""),
		ResultParse, ParseSeconds * 1000.0,
		GRegenerateStats.SplicedNum, GRegenerateStats.WholeFileNum, GRegenerateStats.FunctionPrintedNum);
	return true;
}

/**
 * Counts and logs a regeneration that printed its text whole.
 *
 * @param bHasFile	Whether the program has the file, whose own text the print replaces
 */
static void NoteWholeFilePrint(const TCHAR* DisplayName, const FString& Reason, bool bHasFile, int32 PrintedLen, double StartSeconds)
{
	++GRegenerateStats.WholeFileNum;
	GRegenerateStats.LastWholeFileReason = Reason;
	UE_LOGF(LogVerseCodeModel, Log,
		"'%ls' is printed whole%ls: %ls. %d characters in %.3f ms. Since start: %d spliced, %d printed whole.",
		DisplayName, bHasFile ? TEXT(", which reformats its file") : TEXT(""), *Reason, PrintedLen, (FPlatformTime::Seconds() - StartSeconds) * 1000.0,
		GRegenerateStats.SplicedNum, GRegenerateStats.WholeFileNum);
}

bool FWriter::RegenerateClassSourceText(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	FString& OutSourceText,
	TConstArrayView<const FVerseCodeModelClass*> Companions,
	TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions)
{
	const double StartSeconds = FPlatformTime::Seconds();

	TOptional<FWholeFile> Whole;
	bool bPrintedWhole = false;
	const auto PrintWhole = [&Reader, &Class, &Companions, &ModuleCompanions, &Whole, &bPrintedWhole]() -> const FWholeFile*
	{
		if (!bPrintedWhole)
		{
			bPrintedWhole = true;

			// Gathered anew: writing writes into the text prints the nodes they carry.
			FSnippetWrites Writes;
			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Clone = CollectSnippetWrites(Reader, Class, Companions, ModuleCompanions, Writes)
				? ApplySnippetWrites(Reader, Writes)
				: uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
			if (Clone.IsSet())
			{
				PrettyPrinterFixUp::TrimSeparatorLineBreaks(**Clone);
				Whole.Emplace(*Clone, Private::ToFString(Verse::PrettyPrintVst(*Clone)));
			}
		}
		return Whole.GetPtrOrNull();
	};

	// An added class has no text to write into: its snippet is its skeleton, parsed for this.
	const bool bIsAdded = FModelBuilder::IsClassAdded(Class);
	FString WholeFileReason = TEXT("the class is added to a file of its own");
	if (!bIsAdded)
	{
		// With its functions written by their differences, then whole: a difference that cannot be written leaves the function printed, not the file.
		for (const bool bSpliceDifferences : { true, false })
		{
			if (bSpliceDifferences && !Private::IsSpliceDifferencesEnabled())
			{
				continue;
			}

			FSnippetWrites SplicedWrites;
			if (!CollectSnippetWrites(Reader, Class, Companions, ModuleCompanions, SplicedWrites))
			{
				return false;
			}

			if (RegenerateFileBySplicing(Reader, *Class.GetVersePath(), Private::GetProgramVersePath(Class), SplicedWrites, bSpliceDifferences, PrintWhole, StartSeconds, OutSourceText, WholeFileReason))
			{
				return true;
			}
			if (bSpliceDifferences)
			{
				UE_LOGF(LogVerseCodeModel, Verbose, "'%ls' is not written with its functions' differences: %ls.", *Class.GetVersePath(), *WholeFileReason);
			}
		}
	}

	if (PrintWhole() == nullptr)
	{
		return false;
	}
	OutSourceText = MoveTemp(Whole->Text);


	NoteWholeFilePrint(*Class.GetVersePath(), WholeFileReason, !bIsAdded, OutSourceText.Len(), StartSeconds);
	return true;
}

/** `name := class|interface|struct(...): ...`, through the clause the parser may wrap the macro in. */
static bool IsTypeDeclarationVst(const Verse::Vst::Node& Node)
{
	if (Node.GetElementType() != Verse::Vst::NodeType::Definition || Node.GetChildCount() != 2)
	{
		return false;
	}

	const Verse::Vst::Node* Right = &*Node.GetChildren()[1];
	while (Right->GetElementType() == Verse::Vst::NodeType::Clause && Right->GetChildCount() == 1)
	{
		Right = &*Right->GetChildren()[0];
	}

	if (Right->GetElementType() != Verse::Vst::NodeType::Macro || Right->GetChildCount() < 2)
	{
		return false;
	}

	const Verse::Vst::Node& MacroName = *Right->GetChildren()[0];
	if (MacroName.GetElementType() != Verse::Vst::NodeType::Identifier)
	{
		return false;
	}

	const uLang::CUTF8String& MacroNameText = MacroName.As<Verse::Vst::Identifier>()._OriginalCode;
	return MacroNameText == uLang::GetReservedSymbol(uLang::EReservedSymbol::Class)
		|| MacroNameText == uLang::GetReservedSymbol(uLang::EReservedSymbol::Interface)
		|| MacroNameText == uLang::GetReservedSymbol(uLang::EReservedSymbol::Struct);
}

// Found by name rather than by the path the writes used: inserting a `using` shifts every top-level
// sibling, so a path made before the regeneration no longer leads to the class after it.
static const Verse::Vst::Node* FindTypeDeclarationVst(const Verse::Vst::Node& Node, const FString& TypeName)
{
	if (IsTypeDeclarationVst(Node))
	{
		const Verse::Vst::Node* NameVst = FWriter::GetDeclaredNameVst(Node);
		if (NameVst != nullptr && Private::ToFString(NameVst->As<Verse::Vst::Identifier>()._OriginalCode) == TypeName)
		{
			return &Node;
		}
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (const Verse::Vst::Node* Found = FindTypeDeclarationVst(*Child, TypeName))
		{
			return Found;
		}
	}

	return nullptr;
}

FString FWriter::ExportClassText(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class)
{
	if (FModelBuilder::IsClassGenerated(Class))
	{
		return ExportGeneratedClassText(Reader, Class);
	}

	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Clone = RegenerateSnippet(Reader, Class);
	if (!Clone.IsSet())
	{
		return FString();
	}

	const Verse::Vst::Node* Declaration = FindTypeDeclarationVst(**Clone, GetVersePathLeaf(Class.GetVersePath()));
	if (Declaration == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not declared in its regenerated source.", *Class.GetVersePath());
		return FString();
	}

	// The file's `using` lines travel with the declaration: they are what its type names resolve through.
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Excerpt = Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New();
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : (*Clone)->GetChildren())
	{
		if (FWriter::IsUsingNode(*Child))
		{
			Excerpt->AppendChild(Child->CloneNode());
		}
	}
	Excerpt->AppendChild(Declaration->CloneNode());

	return Private::ToFString(Verse::PrettyPrintVst(Excerpt)).TrimStartAndEnd();
}

bool FWriter::KeptDeclarationsUseMember(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	const UE::Core::FVersePath& MemberProgramVersePath,
	const FString& Signature)
{
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	if (Program == nullptr || FModelBuilder::IsClassAdded(Class) || FModelBuilder::IsClassGenerated(Class))
	{
		return false;
	}

	const uLang::CDefinition* Definition = nullptr;
	if (const uLang::CDataDefinition* Field = Reader.ResolveField(MemberProgramVersePath))
	{
		Definition = &Field->GetBaseOverriddenDefinition();
	}
	else if (const uLang::CFunction* Function = Reader.ResolveFunction(MemberProgramVersePath, Signature))
	{
		Definition = &Function->GetBaseOverriddenDefinition();
	}
	if (Definition == nullptr)
	{
		return false;
	}

	const TMap<UE::Core::FVersePath, FString> NoClassNames;
	TMap<const uLang::CDefinition*, FString> MemberNames;
	MemberNames.Add(Definition, FString());
	FRenamedReferenceVisitor Visitor(*Program, NoClassNames, MemberNames);
	return VisitKeptDeclarations(Reader, Class, Visitor, /*bWithMovedBlockClauses*/ true) && !Visitor.Found.IsEmpty();
}

bool FWriter::KeepFunctionDeclaredAsSource(FVerseCodeModelFunction& Function)
{
	const FVerseCodeModelClass* Class = Function.GetOwningClass();
	const FVerseCodeModel* CodeModel = Class != nullptr ? Class->GetCodeModel() : nullptr;
	if (CodeModel == nullptr || FModelBuilder::GetMemberWriteIntent(Function) != EVerseCodeModelWriteIntent::Rewrite)
	{
		return false;
	}

	const FVerseCodeModelProgramReader& Reader = *CodeModel->Reader;
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	const uLang::CFunction* Definition = Program != nullptr ? Reader.ResolveFunction(Function.GetSourceVersePath(), Function.GetSignature()) : nullptr;
	const uLang::CExprFunctionDefinition* FunctionAst = Definition != nullptr ? Definition->GetAstNode() : nullptr;
	const Verse::Vst::Node* DeclarationVst = FunctionAst != nullptr ? FunctionAst->GetMappedVstNode() : nullptr;
	if (DeclarationVst == nullptr)
	{
		return false;
	}

	TMap<UE::Core::FVersePath, FString> NewClassNames;
	TMap<const uLang::CDefinition*, FString> NewMemberNames;
	CollectPendingRenames(Reader, *Class, NewClassNames, NewMemberNames);
	const Verse::Vst::TNodeRef<Verse::Vst::Node> Respelled = MakeRespelledClone(*Program, NewClassNames, NewMemberNames, *FunctionAst, *DeclarationVst);

	// Compared part by part, as printed text: the whole declaration prints differently at another column. The name is
	// left out, a rename being its own edit, and so is nothing else: a specifier or a comment that differs is an edit.
	const TOptional<FVerseCodeModelFunctionDeclarationText> Held = FVerseCodeModelFunction::ParseDeclarationText(Function.GetDeclarationText());
	const TOptional<FVerseCodeModelFunctionDeclarationText> Source = FVerseCodeModelFunction::ParseDeclarationText(
		Private::ToFString(Verse::PrettyPrintVstWithIndent(Respelled)).TrimStartAndEnd());
	if (!Held.IsSet() || !Source.IsSet()
		|| Held->NameSpecifiers != Source->NameSpecifiers
		|| Held->ParametersText != Source->ParametersText
		|| Held->CallSpecifiers != Source->CallSpecifiers
		|| Held->ReturnTypeText != Source->ReturnTypeText
		|| Private::StripIndentation(Held->BodyText) != Private::StripIndentation(Source->BodyText))
	{
		return false;
	}

	FModelBuilder::SetMemberWriteIntent(Function, EVerseCodeModelWriteIntent::Keep);
	FModelBuilder::RespellFunction(Function, *Respelled);
	return true;
}

bool FWriter::KeepBlockClauseDeclaredAsSource(FVerseCodeModelBlockClause& BlockClause)
{
	const FVerseCodeModelClass* Class = BlockClause.GetOwningClass();
	const FVerseCodeModel* CodeModel = Class != nullptr ? Class->GetCodeModel() : nullptr;
	if (CodeModel == nullptr || BlockClause.GetWriteIntent() != EVerseCodeModelWriteIntent::Rewrite
		|| FModelBuilder::IsClassAdded(*Class) || FModelBuilder::IsClassGenerated(*Class))
	{
		return false;
	}

	const FVerseCodeModelProgramReader& Reader = *CodeModel->Reader;
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	const uLang::CClass* SourceClass = Program != nullptr ? Reader.ResolveClass(Private::GetProgramVersePath(*Class)) : nullptr;
	if (SourceClass == nullptr)
	{
		return false;
	}

	TArray<const uLang::CExprCodeBlock*> SourceBlockClauses;
	Private::CollectBlockClauses(*SourceClass, SourceBlockClauses);
	const int32 SourceIndex = FModelBuilder::GetBlockClauseSourceIndex(BlockClause);
	if (!SourceBlockClauses.IsValidIndex(SourceIndex))
	{
		return false;
	}

	TMap<UE::Core::FVersePath, FString> NewClassNames;
	TMap<const uLang::CDefinition*, FString> NewMemberNames;
	CollectPendingRenames(Reader, *Class, NewClassNames, NewMemberNames);
	const Verse::Vst::TNodeRef<Verse::Vst::Node> Respelled = MakeRespelledClone(*Program, NewClassNames, NewMemberNames, *SourceBlockClauses[SourceIndex], *SourceBlockClauses[SourceIndex]->GetMappedVstNode());

	FString SourceBodyText = Private::GetBlockClauseBodyText(*Respelled);
	if (Private::StripIndentation(BlockClause.GetBodyText()) != Private::StripIndentation(SourceBodyText))
	{
		return false;
	}

	FModelBuilder::SetBlockClauseWriteIntent(BlockClause, EVerseCodeModelWriteIntent::Keep);
	FModelBuilder::RespellBlockClause(BlockClause, MoveTemp(SourceBodyText));
	return true;
}

void FWriter::RespellKeptBodies(
	const FVerseCodeModelProgramReader& Reader,
	FVerseCodeModelClass& Class,
	const TMap<UE::Core::FVersePath, UE::Core::FVersePath>& RenamedPaths,
	const FString& OldName,
	const FString& NewName)
{
	const uLang::CSemanticProgram* Program = Reader.GetSemanticProgram();
	const uLang::CClass* SourceClass = Program != nullptr && !FModelBuilder::IsClassAdded(Class) && !FModelBuilder::IsClassGenerated(Class)
		? Reader.ResolveClass(Private::GetProgramVersePath(Class))
		: nullptr;
	if (SourceClass == nullptr)
	{
		return;
	}

	TMap<UE::Core::FVersePath, FString> NewClassNames;
	TMap<const uLang::CDefinition*, FString> NewMemberNames;
	CollectPendingRenames(Reader, Class, NewClassNames, NewMemberNames);

	for (const TSharedRef<FVerseCodeModelFunction>& Function : Class.GetMutableFunctions())
	{
		if (FModelBuilder::GetMemberWriteIntent(*Function) != EVerseCodeModelWriteIntent::Keep)
		{
			continue;
		}

		const uLang::CFunction* Definition = Reader.ResolveFunction(Function->GetSourceVersePath(), Function->GetSignature());
		const uLang::CExprFunctionDefinition* FunctionAst = Definition != nullptr ? Definition->GetAstNode() : nullptr;
		const Verse::Vst::Node* DeclarationVst = FunctionAst != nullptr ? FunctionAst->GetMappedVstNode() : nullptr;
		if (DeclarationVst == nullptr)
		{
			continue;
		}

		const Verse::Vst::TNodeRef<Verse::Vst::Node> Respelled = MakeRespelledClone(*Program, NewClassNames, NewMemberNames, *FunctionAst, *DeclarationVst);
		FVerseCodeModelBlockExpr* Body = FModelBuilder::GetHeldMutableFunctionBody(*Function);
		const bool bBodyFollows = Body != nullptr && Private::ContainsIdentifier(Function->GetBodyText(), OldName);
		FModelBuilder::RespellFunction(*Function, *Respelled);
		if (bBodyFollows)
		{
			const TSharedPtr<FVerseCodeModelBlockExpr> RespelledBody = FBodyExtractor::ExtractBodyVst(*Respelled);
			FExprBuilder::AdoptSpelling(*Body, RespelledBody.Get(), RenamedPaths, OldName, NewName);
		}
	}

	TArray<const uLang::CExprCodeBlock*> SourceBlockClauses;
	Private::CollectBlockClauses(*SourceClass, SourceBlockClauses);
	for (const TSharedRef<FVerseCodeModelBlockClause>& BlockClause : Class.GetMutableBlockClauses())
	{
		// Wherever the model has moved it: an unedited clause still spells what the source's does.
		const int32 SourceIndex = FModelBuilder::GetBlockClauseSourceIndex(*BlockClause);
		if (BlockClause->GetWriteIntent() != EVerseCodeModelWriteIntent::Keep || !SourceBlockClauses.IsValidIndex(SourceIndex))
		{
			continue;
		}

		const Verse::Vst::Node& BlockClauseVst = *SourceBlockClauses[SourceIndex]->GetMappedVstNode();
		const Verse::Vst::TNodeRef<Verse::Vst::Node> Respelled = MakeRespelledClone(*Program, NewClassNames, NewMemberNames, *SourceBlockClauses[SourceIndex], BlockClauseVst);
		FVerseCodeModelBlockExpr* Body = FModelBuilder::GetHeldMutableBlockClauseBody(*BlockClause);
		const bool bBodyFollows = Body != nullptr && Private::ContainsIdentifier(BlockClause->GetBodyText(), OldName);
		FModelBuilder::RespellBlockClause(*BlockClause, Private::GetBlockClauseBodyText(*Respelled));
		if (bBodyFollows)
		{
			const TSharedPtr<FVerseCodeModelBlockExpr> RespelledBody = FBodyExtractor::ExtractBlockClauseBodyVst(*Respelled);
			FExprBuilder::AdoptSpelling(*Body, RespelledBody.Get(), RenamedPaths, OldName, NewName);
		}
	}
}

bool FWriter::SaveClass(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelClass& Class,
	TConstArrayView<const FVerseCodeModelClass*> Companions,
	TConstArrayView<const FVerseCodeModelVerseModule*> ModuleCompanions)
{
	const bool bIsAdded = FModelBuilder::IsClassAdded(Class);
	if (!bIsAdded && !Reader.IsSourceTextEditable(Private::GetProgramVersePath(Class)))
	{
		UE_LOGF(LogVerseCodeModel, Log, "The source of '%ls' is not editable.", *Class.GetVersePath());
		return false;
	}

	FString SourceText;
	if (!RegenerateClassSourceText(Reader, Class, SourceText, Companions, ModuleCompanions))
	{
		return false;
	}

	const FString FilePath = FModelBuilder::GetClassSourceFilePath(Class);
	if (FilePath.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no source file on disk.", *Class.GetVersePath());
		return false;
	}

	return Reader.GetCompiler().SaveSourceText(FilePath, SourceText);
}

/**
 * A definition of one of Modules that the program declares in the file at FilePath: what the file's compiled tree is
 * found by. Invalid for a file the program has none of, a module's own file still to be made.
 */
static UE::Core::FVersePath FindFileAnchorVersePath(const FVerseCodeModelProgramReader& Reader, TConstArrayView<const FVerseCodeModelVerseModule*> Modules, const FString& FilePath)
{
	for (const FVerseCodeModelVerseModule* Module : Modules)
	{
		const uLang::CDefinition* ModuleDefinition = Reader.ResolveDefinition(Module->GetVersePath());
		const uLang::CModule* SourceModule = ModuleDefinition != nullptr ? ModuleDefinition->AsNullable<uLang::CModule>() : nullptr;
		if (SourceModule == nullptr)
		{
			continue;
		}

		for (const uLang::TSRef<uLang::CDefinition>& Definition : SourceModule->GetDefinitions())
		{
			const uLang::CExpressionBase* Ast = Definition->GetAstNode();
			const Verse::Vst::Node* Vst = Ast != nullptr ? Ast->GetMappedVstNode() : nullptr;
			if (Vst != nullptr && IsInFile(*Vst, FilePath))
			{
				return Private::GetVersePath(*Definition);
			}
		}
	}

	return UE::Core::FVersePath();
}
/** Whether Snippet declares nothing: a file a removal left with only its `using` lines, or with nothing at all. */
static bool DeclaresNothing(const Verse::Vst::Node& Snippet)
{
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Snippet.GetChildren())
	{
		if (!FWriter::IsUsingNode(*Child))
		{
			return false;
		}
	}
	return true;
}

bool FWriter::RegenerateAddedModuleSourceText(
	const FVerseCodeModelProgramReader& Reader,
	const FVerseCodeModelVerseModule& Module,
	FString& OutSourceText)
{
	// Braces, which the first member inserted turns into a colon: `name := module {}` with nothing in it compiles.
	const FString SkeletonText = FString::Printf(TEXT("%s<public> := module {}\n"), *GetVersePathLeaf(Module.GetVersePath()));
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Skeleton = Private::ParseVerseText(SkeletonText);
	Verse::Vst::Node* ModuleMacro = Skeleton.IsSet() ? GetSkeletonClassVst(**Skeleton) : nullptr;
	FPendingPath MacroPath;
	if (ModuleMacro == nullptr || !MakePathToNode(*ModuleMacro, *Module.GetVersePath().ToString(), *Skeleton, MacroPath))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' does not parse as a module declaration.", *SkeletonText);
		return false;
	}

	FWriteContext WriteContext = MakeWriteContext(Reader, static_cast<const FVerseCodeModelScope&>(Module));
	FPendingWrites PendingWrites;
	for (const TSharedRef<const FVerseCodeModelField>& Field : Module.GetFields())
	{
		const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin();
		FPendingFieldDeclarationInsert Insert;
		Insert.ClassMacroPath = MacroPath;
		if (!Value.IsValid() || !FillFieldDeclarationInsert(Reader, WriteContext, *Field, *Value, Insert))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' could not be declared in its new module.", *Field->GetVersePath());
			return false;
		}
		PendingWrites.FieldDeclarationInserts.Emplace(MoveTemp(Insert));
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module.GetFunctions())
	{
		FPendingDeclarationNodeInsert Insert;
		Insert.ClassMacroPath = MacroPath;
		Insert.Node = MakeFunctionDeclarationNode(Reader, WriteContext, *Function);
		if (!Insert.Node)
		{
			return false;
		}
		PendingWrites.DeclarationNodeInserts.Emplace(MoveTemp(Insert));
	}

	const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Clone = (*Skeleton)->CloneNode().As<Verse::Vst::Snippet>();
	if (!ApplyPendingWrites(Clone, PendingWrites, WriteContext.RequiredUsings))
	{
		return false;
	}

	PrettyPrinterFixUp::TrimSeparatorLineBreaks(*Clone);
	OutSourceText = Private::ToFString(Verse::PrettyPrintVst(Clone));
	return true;
}

bool FWriter::RegenerateFileSourceText(
	const FVerseCodeModelProgramReader& Reader,
	const FString& FilePath,
	TConstArrayView<const FVerseCodeModelClass*> Classes,
	TConstArrayView<const FVerseCodeModelVerseModule*> Modules,
	FString& OutSourceText,
	bool* bOutDeclaresNothing)
{
	const double StartSeconds = FPlatformTime::Seconds();

	// A modified class of the file anchors it as a save of that class does, carrying the rest.
	if (!Classes.IsEmpty())
	{
		if (bOutDeclaresNothing != nullptr)
		{
			*bOutDeclaresNothing = false;
		}
		return RegenerateClassSourceText(Reader, *Classes[0], OutSourceText, Classes.RightChop(1), Modules);
	}

	// A module's own file that does not exist yet starts empty: what the save writes is what the members declare.
	const UE::Core::FVersePath AnchorVersePath = FindFileAnchorVersePath(Reader, Modules, FilePath);
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> SnippetRoot = AnchorVersePath.IsValid()
		? Reader.GetSnippetVstRoot(AnchorVersePath)
		: uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>(Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New());
	if (!SnippetRoot.IsSet())
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' has no compiled source to regenerate.", *FilePath);
		return false;
	}

	const auto CollectWrites = [&Reader, &FilePath, &Modules, &SnippetRoot](FSnippetWrites& OutWrites)
	{
		OutWrites.SnippetRoot = SnippetRoot;
		for (const FVerseCodeModelVerseModule* Module : Modules)
		{
			if (!CollectModuleMemberWrites(Reader, *Module, FilePath, *SnippetRoot, OutWrites.PendingWrites, OutWrites.RequiredUsings))
			{
				return false;
			}
		}
		return true;
	};

	TOptional<FWholeFile> Whole;
	bool bWholeDeclaresNothing = false;
	bool bPrintedWhole = false;
	const auto PrintWhole = [&CollectWrites, &SnippetRoot, &Whole, &bWholeDeclaresNothing, &bPrintedWhole]() -> const FWholeFile*
	{
		if (bPrintedWhole)
		{
			return Whole.GetPtrOrNull();
		}
		bPrintedWhole = true;

		// Gathered anew: writing writes into the text prints the nodes they carry.
		FSnippetWrites Writes;
		if (!CollectWrites(Writes))
		{
			return nullptr;
		}

		FPendingWrites& PendingWrites = Writes.PendingWrites;
		TArray<FString>& RequiredUsings = Writes.RequiredUsings;
		const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Clone = (*SnippetRoot)->CloneNode().As<Verse::Vst::Snippet>();
		TArray<FString> ExistingUsings;
		CollectExistingUsings(*Clone, ExistingUsings);
		RequiredUsings.RemoveAll([&ExistingUsings](const FString& Using)
			{
				return ExistingUsings.Contains(Using);
			});

		if (!ApplyPendingWrites(Clone, PendingWrites, RequiredUsings))
		{
			return nullptr;
		}

		bWholeDeclaresNothing = DeclaresNothing(*Clone);
		PrettyPrinterFixUp::TrimSeparatorLineBreaks(*Clone);
		Whole.Emplace(Clone, Private::ToFString(Verse::PrettyPrintVst(Clone)));
		return Whole.GetPtrOrNull();
	};

	FString WholeFileReason = TEXT("the file is not in the compiled program");
	if (AnchorVersePath.IsValid())
	{
		for (const bool bSpliceDifferences : { true, false })
		{
			if (bSpliceDifferences && !Private::IsSpliceDifferencesEnabled())
			{
				continue;
			}

			FSnippetWrites SplicedWrites;
			if (!CollectWrites(SplicedWrites))
			{
				return false;
			}

			if (RegenerateFileBySplicing(Reader, *FilePath, AnchorVersePath, SplicedWrites, bSpliceDifferences, PrintWhole, StartSeconds, OutSourceText, WholeFileReason))
			{
				// Asked of the writes: no tree has them made.
				if (bOutDeclaresNothing != nullptr)
				{
					*bOutDeclaresNothing = DeclaresNothingAfter(SplicedWrites);
				}
				return true;
			}
		}
	}

	if (PrintWhole() == nullptr)
	{
		return false;
	}

	if (bOutDeclaresNothing != nullptr)
	{
		*bOutDeclaresNothing = bWholeDeclaresNothing;
	}

	OutSourceText = MoveTemp(Whole->Text);
	NoteWholeFilePrint(*FilePath, WholeFileReason, AnchorVersePath.IsValid(), OutSourceText.Len(), StartSeconds);
	return true;
}

bool FWriter::SaveFile(
	const FVerseCodeModelProgramReader& Reader,
	const FString& FilePath,
	TConstArrayView<const FVerseCodeModelClass*> Classes,
	TConstArrayView<const FVerseCodeModelVerseModule*> Modules)
{
	// A file the program has nothing of is one to make, as a class added to a file of its own makes one.
	const UE::Core::FVersePath AnchorVersePath = !Classes.IsEmpty() ? Private::GetProgramVersePath(*Classes[0]) : FindFileAnchorVersePath(Reader, Modules, FilePath);
	if (AnchorVersePath.IsValid() ? !Reader.IsSourceTextEditable(AnchorVersePath) : FPaths::FileExists(FilePath))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not editable.", *FilePath);
		return false;
	}

	FString SourceText;
	bool bDeclaresNothing = false;
	if (!RegenerateFileSourceText(Reader, FilePath, Classes, Modules, SourceText, &bDeclaresNothing))
	{
		return false;
	}

	// A file is never left behind with nothing in it: the module it declared has gone, and so does the file.
	if (bDeclaresNothing)
	{
		return Reader.GetCompiler().DeleteSourceFile(FilePath);
	}

	return Reader.GetCompiler().SaveSourceText(FilePath, SourceText);
}

} // namespace UE::VerseCodeModel
