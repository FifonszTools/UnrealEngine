// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Internationalization/Text.h"
#include "Logging/LogMacros.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Templates/UnrealTemplate.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelResult.h"
#include "VerseRuntimeValue.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Parser/ReservedSymbols.h"
#include "uLang/Semantics/Definition.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticScope.h"
#include "uLang/Syntax/VstNode.h"

class FVerseCodeModel;
class FVerseCodeModelVerseModule;

struct FVerseCodeModelFunctionParameter;

namespace UE::VerseCodeModel::Private
{

class FRefusalReasons;

inline EVersePathKind ToVersePathKind(EVerseCodeModelClassKind ClassKind)
{
	switch (ClassKind)
	{
	case EVerseCodeModelClassKind::Class:
		return EVersePathKind::Class;
	case EVerseCodeModelClassKind::Interface:
		return EVersePathKind::Interface;
	case EVerseCodeModelClassKind::Struct:
		return EVersePathKind::Struct;
	}

	checkf(false, TEXT("Unhandled EVerseCodeModelClassKind %d"), static_cast<int32>(ClassKind));
	return EVersePathKind::Unknown;
}

struct FArrayElementAccess
{
	static int32 GetSourceIndex(const FVerseCodeModelArrayValue& Array, int32 Index)
	{
		return Array.Elements[Index].SourceIndex;
	}

	static int32 GetSourceElementNum(const FVerseCodeModelArrayValue& Array)
	{
		return Array.SourceElementNum;
	}
};

struct FArchetypeChildAccess
{
	static FName GetSourceName(const FVerseCodeModelArchetypeValue& Archetype, int32 Index)
	{
		return Archetype.Children[Index].SourceName;
	}

	/** Whether a save has to take out the argument the source writes for the member at Index. */
	static bool IsArgumentTakenOut(const FVerseCodeModelArchetypeValue& Archetype, int32 Index)
	{
		return Archetype.IsArgumentTakenOut(Archetype.Children[Index]);
	}
};

struct FMapEntryAccess
{
	/** Where the source wrote the entry at Index; INDEX_NONE for one the model added. */
	static int32 GetSourceIndex(const FVerseCodeModelMapValue& Map, int32 Index)
	{
		return Map.Entries[Index].SourceIndex;
	}
};

struct FOptionValueAccess
{
	/** Whether the held value is the one the option was constructed with, which the writer then patches rather than replaces. */
	static bool IsHeldSinceConstruction(const FVerseCodeModelOptionValue& Option)
	{
		return Option.bHeldSinceConstruction;
	}
};

/**
 * The char literal the writer spells a `char` code unit with, chosen so that the compiler reads it back as the same
 * code unit for every one of the 256: the character itself where the lexer takes it as it is, an escape where it
 * needs one, and the `0oXX` code-unit form for the rest, which has no printable spelling or would read as a char32.
 */
inline Verse::Vst::TNodeRef<Verse::Vst::CharLiteral> MakeChar8LiteralNode(uint8 CodeUnit, const Verse::SLocus& Whence)
{
	using EFormat = Verse::Vst::CharLiteral::EFormat;

	EFormat Format = EFormat::UTF8CodeUnit;
	switch (CodeUnit)
	{
	case '\t':
	case '\n':
	case '\r':
	case '\'':
	case '\\':
	case '{':
	case '}':
	case '"':
		Format = EFormat::EscapedCode;
		break;

	default:
		if (CodeUnit >= 0x20 && CodeUnit <= 0x7E)
		{
			Format = EFormat::ASCII;
		}
		break;
	}

	return Verse::Vst::TNodeRef<Verse::Vst::CharLiteral>::New(Format, static_cast<char32_t>(CodeUnit), Whence);
}

/**
 * The char literal the writer spells a `char32` with: always the code-point form, `0uXXXXX`, which the compiler reads
 * as a char32 for every scalar value. A quoted character would read as a `char` below 0x80, and which characters
 * print is not the model's to decide.
 */
inline Verse::Vst::TNodeRef<Verse::Vst::CharLiteral> MakeChar32LiteralNode(uint32 CodePoint, const Verse::SLocus& Whence)
{
	return Verse::Vst::TNodeRef<Verse::Vst::CharLiteral>::New(Verse::Vst::CharLiteral::EFormat::UnicodeScalarCode, static_cast<char32_t>(CodePoint), Whence);
}

inline FString ToFString(const char* Utf8Text)
{
	return FString(UTF8_TO_TCHAR(Utf8Text != nullptr ? Utf8Text : ""));
}

inline FString ToFString(const uLang::CUTF8String& Utf8Text)
{
	return ToFString(Utf8Text.AsCString());
}

/** A reserved word as the parser spells it, to compare an identifier against or to spell Verse with. */
inline FString GetReservedSymbolText(uLang::EReservedSymbol Symbol)
{
	return ToFString(uLang::CUTF8String(uLang::GetReservedSymbol(Symbol)));
}

/**
 * The override attribute's name. Not a reserved symbol: the compiler creates the attribute class from this
 * same spelling (CSemanticProgram::_overrideClass) and exposes no constant for it. With a program in hand,
 * read it off _overrideClass instead, as the importer does.
 */
inline const TCHAR* const OverrideAttributeName = TEXT("override");

inline const TCHAR* const FinalAttributeName = TEXT("final");

using ::MakeChildVersePath;
using ::MakeVersePath;

/** The path the program declares a member at: its source path, or its own path for a declaration no build has seen. */
inline UE::Core::FVersePath GetProgramVersePath(const FVerseCodeModelMember& Member)
{
	UE::Core::FVersePath SourceVersePath = Member.GetSourceVersePath();
	return SourceVersePath.IsValid() ? SourceVersePath : Member.GetVersePath();
}

/** The path the program declares a class at: its source path, or its own path for a class no build has seen. */
inline const UE::Core::FVersePath& GetProgramVersePath(const FVerseCodeModelClass& Class)
{
	return Class.GetSourceVersePath().IsValid() ? Class.GetSourceVersePath() : Class.GetVersePath();
}

/**
 * A definition's Verse path.
 *
 * A definition whose enclosing scope has no path of its own has no Verse path either, so it comes back
 * empty - except a top-level module, which is the domain and whose path is "/" and its name.
 *
 * Also empty, and without the log MakeVersePath keeps for text a caller spelled, for a definition no Verse
 * path can name: operators and their parameters, which every cache build meets by the hundred.
 */
inline UE::Core::FVersePath GetVersePath(const uLang::CDefinition& Definition)
{
	uLang::CUTF8StringBuilder PathBuilder;
	Definition._EnclosingScope.GetScopePath(PathBuilder, '/', uLang::CScope::EPathMode::PrefixSeparator);
	if (PathBuilder.IsEmpty() && Definition.GetKind() != uLang::CDefinition::EKind::Module)
	{
		return {};
	}

	PathBuilder.AppendFormat("/%s", Definition.AsNameCString());

	UE::Core::FVersePath Path;
	return UE::Core::FVersePath::TryMake(Path, ToFString(PathBuilder.MoveToString())) ? Path : UE::Core::FVersePath();
}

inline EVerseCodeModelClassKind ToClassKind(const uLang::CClass& Class)
{
	switch (Class.GetClassKind())
	{
	case uLang::EClassKind::Interface:
		return EVerseCodeModelClassKind::Interface;
	case uLang::EClassKind::Struct:
		return EVerseCodeModelClassKind::Struct;
	default:
		return EVerseCodeModelClassKind::Class;
	}
}

/** The class macro's specifiers, in enumerator order: the compiler keeps them as a set, not as the source ordered them. */
inline TArray<EVerseCodeModelClassSpecifier> ExtractClassSpecifiers(const uLang::CSemanticProgram& Program, const uLang::CClass& Class)
{
	static_assert(static_cast<uint8>(EVerseCodeModelClassSpecifier::Count) == 8, "A class specifier was added or removed: give ExtractClassSpecifiers its attribute class, then update this count.");

	const TPair<EVerseCodeModelClassSpecifier, const uLang::CClass*> AttributeClasses[] =
	{
		{ EVerseCodeModelClassSpecifier::Abstract, Program._abstractClass },
		{ EVerseCodeModelClassSpecifier::Unique, Program._uniqueClass },
		{ EVerseCodeModelClassSpecifier::Final, Program._finalClass },
		{ EVerseCodeModelClassSpecifier::FinalSuper, Program._finalSuperClass },
		{ EVerseCodeModelClassSpecifier::FinalSuperBase, Program._finalSuperBaseClass },
		{ EVerseCodeModelClassSpecifier::Concrete, Program._concreteClass },
		{ EVerseCodeModelClassSpecifier::Castable, Program._castableClass },
		{ EVerseCodeModelClassSpecifier::Persistable, Program._persistableClass },
	};

	TArray<EVerseCodeModelClassSpecifier> Specifiers;
	for (const TPair<EVerseCodeModelClassSpecifier, const uLang::CClass*>& AttributeClass : AttributeClasses)
	{
		if (AttributeClass.Value != nullptr && Class.GetEffectAttributable().HasAttributeClass(AttributeClass.Value, Program))
		{
			Specifiers.Add(AttributeClass.Key);
		}
	}

	return Specifiers;
}

/** The compiler's attribute class for an effect specifier; null for a program that has none. */
inline const uLang::CClass* GetEffectClass(const uLang::CSemanticProgram& Program, EVerseCodeModelEffect Effect)
{
	switch (Effect)
	{
	case EVerseCodeModelEffect::Computes:
		return Program._computesClass;
	case EVerseCodeModelEffect::Transacts:
		return Program._transactsClass;
	case EVerseCodeModelEffect::Reads:
		return Program._readsClass;
	case EVerseCodeModelEffect::Writes:
		return Program._writesClass;
	case EVerseCodeModelEffect::Allocates:
		return Program._allocatesClass;
	case EVerseCodeModelEffect::Decides:
		return Program._decidesClass;
	case EVerseCodeModelEffect::Suspends:
		return Program._suspendsClass;
	case EVerseCodeModelEffect::Predicts:
		return Program._predictsClass;
	case EVerseCodeModelEffect::Count:
		break;
	}

	checkf(false, TEXT("EVerseCodeModelEffect %d is not handled: give GetEffectClass its attribute class."), static_cast<int32>(Effect));
	return nullptr;
}

inline FVerseCodeModelEffectSet ExtractClassEffects(const uLang::CSemanticProgram& Program, const uLang::CClass& Class)
{
	FVerseCodeModelEffectSet Effects;
	for (int32 Index = 0; Index < static_cast<int32>(EVerseCodeModelEffect::Count); ++Index)
	{
		const EVerseCodeModelEffect Effect = static_cast<EVerseCodeModelEffect>(Index);
		const uLang::CClass* EffectClass = GetEffectClass(Program, Effect);
		if (EffectClass != nullptr && Class.GetEffectAttributable().HasAttributeClass(EffectClass, Program))
		{
			Effects.Add(Effect);
		}
	}

	return Effects;
}

inline UE::Core::FVersePath GetClassVersePath(const uLang::CClass& Class)
{
	return MakeVersePath(ToFString(Class.GetScopePath('/', uLang::CScope::EPathMode::PrefixSeparator)));
}

/** The class an expression names, as `@name` and a supertype do, or makes an instance of, as `@name{}` and `@name(...)` do. */
const uLang::CClass* GetExpressionClass(const uLang::CExpressionBase& Expression, const uLang::CSemanticProgram& Program);

struct FAstArchetypeArgument
{
	FName Name;

	const uLang::CExpressionBase* Value = nullptr;

	const Verse::Vst::Node* DefinitionVst = nullptr;
};

inline void GetArchetypeArguments(
	const uLang::CExprArchetypeInstantiation& Instantiation,
	TArray<FAstArchetypeArgument>& OutArguments)
{
	for (const uLang::TSRef<uLang::CExpressionBase>& Argument : Instantiation.Arguments())
	{
		if (Argument->GetNodeType() != uLang::EAstNodeType::Definition)
		{
			continue;
		}

		const uLang::CExprDefinition& Assignment = static_cast<const uLang::CExprDefinition&>(*Argument);

		FName Name;
		const uLang::CExpressionBase* Element = Assignment.Element().Get();
		if (Element != nullptr && Element->GetNodeType() == uLang::EAstNodeType::Identifier_Data)
		{
			Name = FName(*ToFString(
				static_cast<const uLang::CExprIdentifierData&>(*Element).GetName().AsString()));
		}

		OutArguments.Add({ Name, Assignment.Value().Get(), Assignment.GetMappedVstNode() });
	}
}

inline const uLang::CExpressionBase& GetAuthoredValueExpression(const uLang::CExpressionBase& Expression)
{
	switch (Expression.GetNodeType())
	{
	case uLang::EAstNodeType::Invoke_Type:
		return GetAuthoredValueExpression(*static_cast<const uLang::CExprInvokeType&>(Expression)._Argument);

	case uLang::EAstNodeType::Invoke_NewPointer:
		return GetAuthoredValueExpression(*static_cast<const uLang::CExprNewPointer&>(Expression)._Value);

	default:
		return Expression;
	}
}

/** The call that bounds a type value from above, `subtype(t)`. Not a reserved symbol, so spelled here. */
inline constexpr const TCHAR* SubtypeMacroName = TEXT("subtype");

inline const UE::Core::FVersePath& MakeAssetVersePath()
{
	static const UE::Core::FVersePath Path = MakeVersePath(TEXT("/Verse.org/Assets/MakeAsset"));
	return Path;
}

inline const uLang::CExprMakeTuple* GetMakeAssetArguments(const uLang::CExpressionBase& Expression)
{
	if (Expression.GetNodeType() != uLang::EAstNodeType::Invoke_Invocation)
	{
		return nullptr;
	}

	const uLang::CExprInvocation& Invocation = static_cast<const uLang::CExprInvocation&>(Expression);
	const uLang::TSPtr<uLang::CExpressionBase>& Callee = Invocation.GetCallee();
	if (!Callee.IsValid()
		|| Callee->GetNodeType() != uLang::EAstNodeType::Identifier_Function
		|| GetVersePath(static_cast<const uLang::CExprIdentifierFunction&>(*Callee)._Function) != MakeAssetVersePath())
	{
		return nullptr;
	}

	const uLang::CExpressionBase& Argument = *Invocation.GetArgument();
	if (Argument.GetNodeType() != uLang::EAstNodeType::Invoke_MakeTuple)
	{
		return nullptr;
	}

	const uLang::CExprMakeTuple& Arguments = static_cast<const uLang::CExprMakeTuple&>(Argument);
	return Arguments.SubExprNum() == 2
			&& Arguments.GetSubExprs()[0]->GetNodeType() == uLang::EAstNodeType::Identifier_Class
			&& Arguments.GetSubExprs()[1]->GetNodeType() == uLang::EAstNodeType::Literal_String
		? &Arguments
		: nullptr;
}

inline const UE::Core::FVersePath& MakeMessageLiteralVersePath()
{
	static const UE::Core::FVersePath Path = MakeVersePath(TEXT("/Verse.org/Verse/MakeMessageLiteral"));
	return Path;
}

/**
 * The text of a `<localizes>` definition that takes no parameter, which the compiler desugars into
 * `MakeMessageLiteral(Key, Text)`. Null for any other expression, a message with parameters included.
 */
inline const uLang::CExprString* GetMessageLiteralText(const uLang::CExpressionBase& Expression)
{
	if (Expression.GetNodeType() != uLang::EAstNodeType::Invoke_Invocation)
	{
		return nullptr;
	}

	const uLang::CExprInvocation& Invocation = static_cast<const uLang::CExprInvocation&>(Expression);
	const uLang::TSPtr<uLang::CExpressionBase>& Callee = Invocation.GetCallee();
	if (!Callee.IsValid()
		|| Callee->GetNodeType() != uLang::EAstNodeType::Identifier_Function
		|| GetVersePath(static_cast<const uLang::CExprIdentifierFunction&>(*Callee)._Function) != MakeMessageLiteralVersePath())
	{
		return nullptr;
	}

	const uLang::CExpressionBase& Argument = *Invocation.GetArgument();
	if (Argument.GetNodeType() != uLang::EAstNodeType::Invoke_MakeTuple)
	{
		return nullptr;
	}

	const uLang::CExprMakeTuple& Arguments = static_cast<const uLang::CExprMakeTuple&>(Argument);
	return Arguments.SubExprNum() == 2 && Arguments.GetSubExprs()[1]->GetNodeType() == uLang::EAstNodeType::Literal_String
		? static_cast<const uLang::CExprString*>(Arguments.GetSubExprs()[1].Get())
		: nullptr;
}

/**
 * Writes the original of every modified value in Value back to the runtime, through each one's own address, so
 * edits the model is discarding stop showing in the running program. Call it while Value still has an address.
 *
 * Only for a value the model drops on its own. Not after a Verse build, which regenerated the runtime from
 * source: writing back then could clobber a legitimate change.
 */
void RevertRuntimeWrites(const FVerseCodeModelValue& Value);

/**
 * The runtime member Value sits at: the class whose field holds it, that field's declaring path, then every archetype
 * member step down to it. Unset for a value no field reaches, and for one under an array element, which the runtime
 * reaches by position and has no name for.
 */
TOptional<FVerseRuntimeMemberPath> ToRuntimeMemberPath(const FVerseCodeModelValue& Value);

/**
 * Whether a declaration can be written from Value: its declared type is one the model can spell, and so is the
 * value - an archetype of a class that can be instantiated, an array whose elements can be written, a finite
 * literal. What AddField and ChangeType both require. Refused with why not, for the declaration named DisplayName.
 */
FVerseCodeModelResult CanDeclareValue(const FVerseCodeModelValue& Value, const FString& DisplayName);

/** vce.CodeModel.EnableCacheEvictionOnVerseRebuild, defined with the other console commands. */
bool IsCacheEvictionOnVerseRebuildEnabled();

/** vce.CodeModel.RegenerateBySplicing is 1 or more, defined with the other console commands. */
bool IsRegenerateBySplicingEnabled();

/** vce.CodeModel.RegenerateBySplicing is 2 or more: an edited function is written by its differences. */
bool IsSpliceDifferencesEnabled();

/**
 * Nothing but the cache holds a shared reference to the instance, and dropping it loses no unsaved work. Weak
 * references are not visible here: their holders see the instance expire.
 */
bool IsInstanceEvictable(const TSharedRef<FVerseCodeModelClass>& Instance);

/** IsInstanceEvictable for a module node: one nobody else holds and whose own members carry no unsaved edit. */
bool IsModuleEvictable(const TSharedRef<FVerseCodeModelVerseModule>& Module);

/**
 * Whether the class at ContextVersePath may hold Value: every class or struct it instantiates, at any depth and as
 * an array's element type, is one the class may construct, and every type it names is one the class may read. A
 * type the compiled program does not have yet comes back bUnverified, as from CanRead and CanConstruct.
 */
FVerseCodeModelAccessCheck CheckHoldAccess(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ContextVersePath, const FVerseCodeModelValue& Value);

/**
 * Whether the class at ContextVersePath may declare something as Type: every definition the type names, at any
 * depth, is one the class may read. Naming constructs nothing, so an abstract class or an interface passes here
 * where a value of it would not.
 */
FVerseCodeModelAccessCheck CheckHoldAccess(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ContextVersePath, const FVerseCodeModelType& Type);

/**
 * Whether a definition declared in TargetScope is reachable from a scope by its simple name.
 *
 * Compared by module and not by scope, because two snippets of one module are separate scopes that see
 * each other's definitions. The used scopes are compared for identity rather than descended into, since a
 * `using` brings in one module and not its submodules. The built-in Verse module is a `using` on the
 * program scope, so built-in types answer true here like anything else.
 */
bool IsReachableByName(const uLang::CScope& FromScope, const uLang::CScope& TargetScope);

/** What goes between a string literal's quotes for Value, escaped as the Verse printer escapes it. */
FString EscapeStringText(const FString& Value);

/**
 * Replaces OldName with NewName where Text spells it as a whole identifier. Spelling only: a parameter or a local that
 * shares the name is respelled too, as are strings and comments.
 *
 * @return Whether anything was replaced
 */
bool ReplaceIdentifier(FString& Text, const FString& OldName, const FString& NewName);

/** Whether Text spells Name as a whole identifier, as ReplaceIdentifier matches it. */
bool ContainsIdentifier(const FString& Text, const FString& Name);

/** The text parsed as a Verse snippet, or unset with the reason given to OutReasons. Parsing only: nothing is resolved. */
uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ParseVerseText(const FString& Text, FRefusalReasons& OutReasons);

/** The text parsed as a Verse snippet, or unset with the reason logged. Parsing only: nothing is resolved. */
uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ParseVerseText(const FString& Text);

/** The one expression a parsed snippet spells, through the wrappers the parser puts around it, or null with the reason given to OutReasons. */
const Verse::Vst::Node* GetPayloadVst(const Verse::Vst::Node& Root, FRefusalReasons& OutReasons);

/** The one expression a parsed snippet spells, through the wrappers the parser puts around it, or null with the reason logged. */
const Verse::Vst::Node* GetPayloadVst(const Verse::Vst::Node& Root);

/** As GetPayloadVst, past any `using` lines the snippet starts with. */
const Verse::Vst::Node* GetFilePayloadVst(const Verse::Vst::Node& Snippet, FRefusalReasons& OutReasons);

/** As GetPayloadVst, past any `using` lines the snippet starts with, with the reason logged. */
const Verse::Vst::Node* GetFilePayloadVst(const Verse::Vst::Node& Snippet);

/** The first identifier under Node spelled Text, itself included, or null. */
const Verse::Vst::Node* FindIdentifierVst(const Verse::Vst::Node& Node, const FString& Text);

/** The access level an identifier spells, or unset for any other word. */
TOptional<EVerseCodeModelAccess> ParseAccess(const FString& Text);

/**
 * The specifier a level and the scope texts beside it spell: unset where a scope is not a Verse path, where Scoped
 * names no module, or where another level names one.
 */
TOptional<FVerseCodeModelAccessSpecifier> ParseAccessSpecifier(EVerseCodeModelAccess Level, const TArray<FString>& ScopeTexts);

/**
 * The `Name(params)` call of a function declaration - `Name(params)<spec>:type = body`, or the bare `Name(params):type`
 * an interface declares - or null for a declaration of any other shape, extension methods included.
 */
const Verse::Vst::Node* GetFunctionCallVst(const Verse::Vst::Node& DeclarationVst);

inline bool IsFunctionDeclarationVst(const Verse::Vst::Node& Node)
{
	return GetFunctionCallVst(Node) != nullptr;
}

const Verse::Vst::Node* GetFunctionNameVst(const Verse::Vst::Node& DeclarationVst);

inline Verse::Vst::Node* GetMutableFunctionNameVst(Verse::Vst::Node& DeclarationVst)
{
	return const_cast<Verse::Vst::Node*>(GetFunctionNameVst(DeclarationVst));
}

/**
 * DeclarationText with the function it declares named NewName, printed as the declaration texts are. Unset for text
 * that is not one function declaration.
 */
TOptional<FString> RenameFunctionDeclarationText(const FString& DeclarationText, const FString& NewName);

const Verse::Vst::Node* GetFunctionReturnTypeVst(const Verse::Vst::Node& DeclarationVst);

/** The body, through the clause the parser wraps it in, or null for a declaration without one. */
const Verse::Vst::Node* GetFunctionBodyVst(const Verse::Vst::Node& DeclarationVst);

/** The parameter list with its parentheses, as the printer spells it. */
FString GetFunctionParametersText(const Verse::Vst::Node& DeclarationVst);

/**
 * The parameters one by one, each type left Unsupported with its text for the caller to resolve. One the parser shapes
 * as other than `Name:type` or `Name:type = default` keeps its whole text as that type.
 */
void GetFunctionParameters(const Verse::Vst::Node& DeclarationVst, TArray<FVerseCodeModelFunctionParameter>& OutParameters);

/** GetFunctionParameters for one parameter node, such as ParseParameterVst gives. */
void GetParameterDescriptions(const Verse::Vst::Node& ParameterVst, TArray<FVerseCodeModelFunctionParameter>& OutParameters);

/** The one parameter Text spells, `Count:int` or `?Times:int = 2`, as a node of its own; null for anything else. */
Verse::Vst::TNodePtr<Verse::Vst::Node> ParseParameterVst(const FString& Text);

bool AddFunctionParameterVst(Verse::Vst::Node& DeclarationVst, const Verse::Vst::TNodeRef<Verse::Vst::Node>& ParameterVst);

bool RemoveFunctionParameterVst(Verse::Vst::Node& DeclarationVst, int32 Index);

/** Replaces only the type of the parameter at Index; its name, default and `?` stay. */
bool SetFunctionParameterTypeVst(Verse::Vst::Node& DeclarationVst, int32 Index, const FString& TypeText);

bool SetFunctionReturnTypeVst(Verse::Vst::Node& DeclarationVst, const FString& TypeText);

/**
 * The declaration with its body replaced by BodyText, statements at no indentation; empty text gives `{}`. Null for a
 * declaration without a body, or text that is not a body.
 */
Verse::Vst::TNodePtr<Verse::Vst::Node> MakeFunctionWithBodyVst(const Verse::Vst::Node& DeclarationVst, const FString& BodyText);

/**
 * BodyText parsed as the body of a probe declaration `F():void =`, which OutSnippet then owns: the declaration node, or
 * null with the reason logged when the text is not a body. Empty text is the empty body `{}`.
 */
const Verse::Vst::Node* ParseBodyProbeVst(const FString& BodyText, uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>& OutSnippet);

/**
 * Renames the parameter at Index and every use of it in the body. Neither a member access such as `Other.Name` nor the
 * left of a `:=` - a local, an archetype's field, a named argument - is a use.
 */
bool RenameFunctionParameterVst(Verse::Vst::Node& DeclarationVst, int32 Index, const FString& NewName);

/** The body's statements, each printed on its own; empty for a declaration without a body. */
FString GetFunctionBodyText(const Verse::Vst::Node& DeclarationVst);

/** The lines of Text with their indentation taken off, for a comparison that ignores the column a body sits at. */
FString StripIndentation(const FString& Text);

/** Continuation lines keep their absolute source indentation when printed; this puts them relative to the first line. */
FString DedentContinuationLines(const FString& Text, int32 Column);

/** Whether Node is a `block` macro with its one clause, which in a class body is a block clause. */
bool IsBlockClauseVst(const Verse::Vst::Node& Node);

/** A block clause's statements, each printed on its own at no indentation, the lines nested under one indented relative to it. */
FString GetBlockClauseBodyText(const Verse::Vst::Node& BlockClauseVst);

/**
 * `block:` over BodyText, statements at no indentation, as a node of its own; empty text gives `block {}`. Null, with
 * the reason logged, for text that is not a body.
 */
Verse::Vst::TNodePtr<Verse::Vst::Node> MakeBlockClauseVst(const FString& BodyText);

/**
 * BodyText as a block clause holds it: parsed, then printed as GetBlockClauseBodyText prints it. Unset, with the reason
 * logged, for text that is not a body or whose print would not read back as the same statements.
 */
TOptional<FString> MakeBlockClauseBodyText(const FString& BodyText);

/** The class's block clauses as the analyzer left them among the members of its definition, in source order. */
void CollectBlockClauses(const uLang::CClass& Class, TArray<const uLang::CExprCodeBlock*>& OutBlockClauses);

/** Every specifier on the call - `<transacts>`, `<decides>`, `<native>` - without the brackets, in source order. */
void GetFunctionCallSpecifiers(const Verse::Vst::Node& DeclarationVst, TArray<FString>& OutSpecifiers);

/** Every word on the name - `<public>`, `<override>`, `<final>` - without the brackets, in source order. */
void GetFunctionNameSpecifiers(const Verse::Vst::Node& DeclarationVst, TArray<FString>& OutSpecifiers);

/**
 * The functions of a class or a module this model holds, in declaration order. Left out: what the compiler generated
 * (coercions), what a `var`'s getter or setter names, extension methods, and declarations without a syntax
 * tree or of a shape GetFunctionCallVst does not recognise. The writer retains whatever is left out, so the
 * two agree.
 */
void CollectModeledFunctions(const uLang::CLogicalScope& Scope, TArray<const uLang::CFunction*>& OutFunctions);

FString GetFunctionSignature(const uLang::CFunction& Function);

} // namespace UE::VerseCodeModel::Private
