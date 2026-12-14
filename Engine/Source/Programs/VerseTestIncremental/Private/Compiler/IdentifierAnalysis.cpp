// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/ConcreteQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UsingQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/Count.h"
#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

// An identifier in value position, as AnalyzeIdentifier, ResolveIdentifierToDefinitions and ResolveIdentifierToDefinition
// of the legacy analyzer.
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp
// LST: Legacy/Semantics/LegacySemanticTypes.cpp

// The names AnalyzeIdentifier and what it calls take by name
struct FIdentifierWords
{
	// `true`, `false`, `Self`
	uLang::CUTF8String True;
	uLang::CUTF8String False;
	uLang::CUTF8String Self;

	// The names AnalyzeIdentifier takes before any lookup that are not analyzed yet, and as a qualifier `super`
	TArray<uLang::CUTF8String> NotHandled;

	// `local`, which is not analyzed as a name
	uLang::CUTF8String Local;

	// `super`, as the qualifier `(super:)`
	uLang::CUTF8String Super;

	// `Length`, the member of an array and of a map (_FieldNameLength)
	uLang::CUTF8String Length;

	// What the name of a function the legacy analyzer makes in a class starts with (TrySynthesizePropertyChangedInterfaceVarOnChangeHooks)
	uLang::CUTF8String PropertyHookPrefix;

	// `InitializerSelf`, the built-in function (_InitializerSelf)
	uLang::CUTF8String InitializerSelf;
};
NESS_REFLECT_STRUCT(, FIdentifierWords, void, True, False, Self, NotHandled, Local, Super, Length, PropertyHookPrefix, InitializerSelf);

// From the reserved symbols of the legacy compiler and the names of CIntrinsicSymbols::Initialize
static FIdentifierWords MakeIdentifierWords()
{
	using VerseLegacy::EReservedSymbol;
	using VerseLegacy::GetReservedSymbol;

	FIdentifierWords Words;
	Words.True = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::True));
	Words.False = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::False));
	Words.Self = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Self));

	// The innate macros, of whatever version, but `type`, which is one only where it is called as a macro
	const FMacroWords MacroWords = MakeMacroWords();
	const uLang::CUTF8String Type(GetReservedSymbol(EReservedSymbol::Type));
	for (const uLang::CUTF8String& Word : MacroWords.Words)
	{
		if (!(Word == Type))
		{
			Words.NotHandled.Add(Word);
		}
	}
	Words.NotHandled.Append(MacroWords.AwaitWords);
	Words.NotHandled.Add(MacroWords.BatchWord);
	Words.NotHandled.Add(MacroWords.FirstWord);
	Words.NotHandled.Add(MacroWords.ProfileWord);
	Words.NotHandled.Add(MacroWords.UnionWord);
	Words.NotHandled.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Super)));
	Words.Local = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Local));
	Words.Super = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Super));
	Words.Length = "Length";
	Words.PropertyHookPrefix = "___PropertyInterface_On_";
	Words.InitializerSelf = "InitializerSelf";

	return Words;
}

void AddIdentifierAnalysis(FQueryRegistration& Registration)
{
	Registration.AddData(MakeIdentifierWords());
	Registration.AddData(MakeOperatorNames());
}

FDefinitionUse MakeDefinitionUse(FExpressionAnalysis& Analysis)
{
	FDefinitionUse Use{Analysis.Context, Analysis.Project, Analysis.Scope, &Analysis.Glitches};
	Use.bControlScope = Analysis.CurrentScope != -1;
	Use.EnclosingDefinitions.Append(Analysis.DataMembers);
	if (!Analysis.EnclosingDefinition.Identity.IsZero())
	{
		Use.EnclosingDefinitions.Add(Analysis.EnclosingDefinition);
	}
	return Use;
}

// The snippet Scope is in, null if it is in none
static TQueryHandle<FScope> GetSnippetScope(const TQueryHandle<FScope>& Scope)
{
	TQueryHandle<FScope> Snippet = Scope;
	while (!Snippet.Identity.IsZero() && Snippet.Get()->Kind != EScopeKind::Snippet)
	{
		Snippet = Snippet.Get()->Parent;
	}
	return Snippet;
}

// As the test of the Data case that an initializer does not name a variable that is initialized after it (LSA:13993-14005):
// whether Data, which is no instance member, is of the module of a definition the root is the value of, and in another
// snippet, or not written before it (DefinitionOrdinalQuery).
static bool IsInitializedAfterRoot(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& DataHandle)
{
	const FDefinition& Data = *DataHandle.Get();
	const TQueryHandle<FModuleParts> Module = GetModule(Data);
	const TQueryHandle<FScope> Snippet = GetSnippetScope(Data.Scope);
	for (const TQueryHandle<FDefinition>& DataMemberHandle : Analysis.DataMembers)
	{
		const FDefinition& DataMember = *DataMemberHandle.Get();
		if (IsLocal(DataMember) || DataMember.Scope.Get()->Kind == EScopeKind::Class || GetModule(DataMember) != Module)
		{
			// A local, which is of a control scope, an instance member, or of another logical scope
			continue;
		}

		const TQueryHandle<FScope> DataMemberSnippet = GetSnippetScope(DataMember.Scope);
		if (DataMemberSnippet != Snippet)
		{
			return true;
		}

		const FDefinitionOrdinal& DataMemberOrdinal = *Analysis.Context.Execute(DefinitionOrdinalQuery, DataMemberHandle).Get();
		if (DataMemberOrdinal.IsAtOrBefore(*Analysis.Context.Execute(DefinitionOrdinalQuery, DataHandle).Get()))
		{
			return true;
		}
	}
	return false;
}

// As CDefinition::IsInstanceMember: written in a class, struct or interface, and no local of a root there
static bool IsInstanceMember(const FDefinition& Definition)
{
	return !IsLocal(Definition) && !Definition.Scope.Identity.IsZero() && Definition.Scope.Get()->Kind == EScopeKind::Class;
}

// As AnyOf(_Context._DataMembers, &CDefinition::IsInstanceMember): the root is in the default of an instance member
static bool IsInInstanceMemberInitializer(const FExpressionAnalysis& Analysis)
{
	return Analysis.DataMembers.ContainsByPredicate([](const TQueryHandle<FDefinition>& DataMember) { return IsInstanceMember(*DataMember.Get()); });
}

// What is read of Identifier, an identifier of the root that has a mapping
static FIdentifierUse MakeIdentifierUse(const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprArgs& ExprArgs)
{
	FIdentifierUse Use;
	Use.Name = uLang::CUTF8String(Identifier._Symbol.GetText());
	Use.MappedNode = &Identifier;
	Use.bMapped = true;
	Use.bAllowUnrestrictedAccess = Identifier._bAllowUnrestrictedAccess;
	Use.ReadWriteContext = ExprArgs.ReadWriteContext;
	return Use;
}

// As ReplaceMapping(Identifier, TSRef<CExprError>::New()): the error that takes the place of Identifier, with the mapping it has
static int32 AddIdentifierError(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier)
{
	return Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, *Identifier.MappedNode), Identifier.bMapped, TQueryHandle<FType>());
}

// As AnalyzeMemberInitializer (LSA:13549-13712): what is reported of Identifier, which names the instance member
// Referenced in the default of an instance member. False if not handled.
static bool AnalyzeMemberInitializer(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TQueryHandle<FDefinition>& ReferencedHandle)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FDesugaredProject>& Project = Analysis.Project;
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	const FDefinition& Referenced = *ReferencedHandle.Get();
	const char* ReferencedName = Referenced.Name.AsCString();

	const auto Report = [&Analysis, &Identifier](const uLang::CUTF8String& Message)
	{
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, Message);
		return true;
	};

	// Non-data references such as instance methods is not currently implemented
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (!GetDefinitionKind(Context, Referenced, Kind))
	{
		return false;
	}
	if (Kind != EDefinitionKind::Data)
	{
		return Report(uLang::CUTF8String("Referencing a non-data definition `%s` from this scope is not yet implemented.", ReferencedName));
	}
	if (Referenced.Kind != EDeclarationKind::Data)
	{
		// TODO: data that is written as no data definition, as the Data case
		return false;
	}

	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, ReferencedHandle).Get();
	if (Attributes.bNotHandled)
	{
		return false;
	}
	for (const FDefinitionAttribute& Attribute : Attributes.Attributes)
	{
		if (Attribute.bNotHandled || (!Attribute.Class.Identity.IsZero() && !IsBuiltIn(*Attribute.Class.Get())))
		{
			// TODO: a call as a specifier, which may give the member accessors, whose read is ErrSemantic_Unimplemented
			// (_OptionalAccessors, LSA:13565-13576): with calls. An attribute whose class is of the source, which may be a
			// subclass of `editable` or `editable_non_concrete`, ErrSemantic_Unimplemented too (LSA:13621-13641): with
			// HasAttributeSubclass.
			return false;
		}
	}

	// We can only reference other data members for field initializers from within classes and interfaces
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (GetClassMacroCall(Context, *Referenced.Scope.Get()->Type.Get(), ClassKind) == nullptr)
	{
		return false;
	}
	if (ClassKind == EClassDefinitionKind::Struct)
	{
		return Report(uLang::CUTF8String("Referencing non-class or instance member field `%s` from this scope is not supported.", ReferencedName));
	}

	// Only <final> fields may be referenced: such a field's value is identical on every instance
	switch (IsFinal(Table, Attributes))
	{
	case ESpecifier::Yes:
		break;
	case ESpecifier::No:
		return Report(uLang::CUTF8String("Only <final> fields may be referenced from the default value of a data member, and `%s` is not <final>.", ReferencedName));
	case ESpecifier::NotHandled:
	default:
		return false;
	}

	// As HasInitializer, which the definition has from the start if it is written with a value (LSA:21894-21896)
	if (!static_cast<const VerseInc::CExprDefinition&>(*Referenced.Node.Get()).Value())
	{
		return Report(uLang::CUTF8String("The field `%s` must have a default value to be referenced from the default value of another data member.", ReferencedName));
	}

	for (const TQueryHandle<FDefinition>& InitializeeHandle : Analysis.DataMembers)
	{
		const FDefinition& Initializee = *InitializeeHandle.Get();
		if (!IsInstanceMember(Initializee))
		{
			continue;
		}
		const char* InitializeeName = Initializee.Name.AsCString();

		// <localizes> members are lifted out of the class and compiled at module scope, where there is no Self to read
		// the sibling from
		const FDefinitionAttributes& InitializeeAttributes = *Context.Execute(DefinitionAttributesQuery, Project, InitializeeHandle).Get();
		switch (InitializeeAttributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(InitializeeAttributes.Attributes, Table.LocalizesClass))
		{
		case ESpecifier::No:
			break;
		case ESpecifier::Yes:
			return Report(uLang::CUTF8String("Initializing <localizes> field `%s` with a reference to `%s` is not yet supported.", InitializeeName, ReferencedName));
		case ESpecifier::NotHandled:
		default:
			return false;
		}

		// Must be the same class body: an inherited member is initialized by the super type constructor, which runs after
		// this class's field initializers
		if (Initializee.Scope != Referenced.Scope)
		{
			return Report(uLang::CUTF8String("Initializing `%s` with a reference to super type field `%s` is not yet supported.", InitializeeName, ReferencedName));
		}
		if (InitializeeHandle == ReferencedHandle)
		{
			return Report(uLang::CUTF8String("The default value of `%s` cannot refer to itself.", ReferencedName));
		}
		if (Context.Execute(DefinitionOrdinalQuery, InitializeeHandle).Get()->IsAtOrBefore(*Context.Execute(DefinitionOrdinalQuery, ReferencedHandle).Get()))
		{
			return Report(uLang::CUTF8String("The referenced field `%s` must be declared before `%s` to be used in its initializer expression.", ReferencedName, InitializeeName));
		}
	}
	return true;
}

// As the loop over what a lookup found, of one definition (LSA:15081-15104): what is reported of Identifier where it names an
// instance member in the default of an instance member. The name has no context: no node is of the instance. False if
// not handled.
static bool AnalyzeInstanceMemberUse(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TQueryHandle<FDefinition>& Definition, const FExprCtx& ExprCtx)
{
	if (!IsInstanceMember(*Definition.Get()) || !IsInInstanceMemberInitializer(Analysis))
	{
		return true;
	}

	// A data member is never a type, so leave references from a type expression alone
	if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsType)
	{
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			uLang::CUTF8String("Accessing instance member `%s` from this scope is not yet implemented.", Definition.Get()->Name.AsCString()));
		return true;
	}
	return AnalyzeMemberInitializer(Analysis, Identifier, Definition);
}

// As _Context._Scope->GetLogicalScope() with CScope::KindToCString of it: the module, class, function or enumeration the
// scope of the root is or is in, which a control scope is not. Null, with no kind, of a scope in none.
static TQueryHandle<FScope> GetRootLogicalScope(const FExpressionAnalysis& Analysis, const char*& OutKind)
{
	for (TQueryHandle<FScope> Scope = Analysis.Scope; !Scope.Identity.IsZero(); Scope = Scope.Get()->Parent)
	{
		OutKind = nullptr;
		switch (Scope.Get()->Kind)
		{
		case EScopeKind::ModulePart: OutKind = "module"; break;
		case EScopeKind::Class: OutKind = "class"; break;
		case EScopeKind::Function: OutKind = "function"; break;
		case EScopeKind::Enumeration: OutKind = "enumeration"; break;
		case EScopeKind::Program:
		case EScopeKind::Snippet:
			break;
		}
		if (OutKind != nullptr)
		{
			return Scope;
		}
	}
	OutKind = nullptr;
	return TQueryHandle<FScope>();
}

// As CreateContextString (LSA:14338-14352): the scope of the root is in what the message names, and a control scope is not
static uLang::CUTF8String CreateContextString(const FExpressionAnalysis& Analysis)
{
	const char* Kind = nullptr;
	const TQueryHandle<FScope> Scope = GetRootLogicalScope(Analysis, Kind);
	return Kind != nullptr ? uLang::CUTF8String("\nUsed inside %s %s.\n", Kind, GetScopePath(Scope).AsCString()) : uLang::CUTF8String("");
}

bool GetScopeDescription(const FExpressionAnalysis& Analysis, const char*& OutKind, uLang::CUTF8String& OutPath)
{
	if (GetLogicalScope(Analysis.Scope).Get()->Kind == EScopeKind::Program)
	{
		return false;
	}
	GetLogicalScopeDescription(Analysis.Scope, Analysis.CurrentScope != -1, OutKind, OutPath);
	if (Analysis.CurrentScope == -1)
	{
		// A snippet and the part of a module are no logical scope: each has the path of its module
		const EScopeKind Kind = Analysis.Scope.Get()->Kind;
		OutKind = Kind == EScopeKind::Snippet ? "file" : Kind == EScopeKind::ModulePart ? "module part" : OutKind;
	}
	return true;
}

// As SemanticTypeUtils::StripTypeVariables (LST:5854-5875) of NormalType: what a type variable is bounded by
static TQueryHandle<FType> StripTypeVariables(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& NormalType)
{
	TQueryHandle<FType> I = NormalType;
	TArray<TQueryHandle<FType>, TInlineAllocator<4>> VisitedTypeVariables;
	while (const FTypeVariableType* TypeVariable = I.Get()->As<FTypeVariableType>())
	{
		if (VisitedTypeVariables.Contains(I))
		{
			return Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Any);
		}
		VisitedTypeVariables.Add(I);
		const TQueryHandle<FType> BoundType = GetNormalType(Analysis, TypeVariable->PositiveType);
		const FTypeType* TypeType = BoundType.Get()->As<FTypeType>();
		if (TypeType == nullptr)
		{
			return BoundType;
		}
		I = GetNormalType(Analysis, TypeType->PositiveType);
	}
	return I;
}

// The normal type of what is on the left of the dot, ContextNode, with a reference read and a type variable as what it is
// bounded by (LSA:14533-14541). Null where nothing is on the left and of an error.
static TQueryHandle<FType> GetContextValueType(FExpressionAnalysis& Analysis, int32 ContextNode)
{
	if (ContextNode == -1 || Analysis.Tree.Nodes[ContextNode].ResultType.IsNullOrEmpty())
	{
		return TQueryHandle<FType>();
	}
	const TQueryHandle<FType> NormalType = GetNormalType(Analysis, Analysis.Tree.Nodes[ContextNode].ResultType);
	const FReferenceType* ReferenceType = NormalType.Get()->As<FReferenceType>();
	return StripTypeVariables(Analysis, ReferenceType != nullptr ? GetNormalType(Analysis, ReferenceType->PositiveValueType) : NormalType);
}

// The class, interface or struct that what is on the left of the dot is. Null of a context of any other type.
static TQueryHandle<FType> GetContextClassType(FExpressionAnalysis& Analysis, int32 ContextNode)
{
	const TQueryHandle<FType> ValueType = GetContextValueType(Analysis, ContextNode);
	return !ValueType.IsNullOrEmpty() && ValueType.Get()->Kind == ETypeKind::Class ? ValueType : TQueryHandle<FType>();
}

// Whether Definition is a member of the class of a parametric type, whose type has the type variables of the class
static bool IsParametricClassMember(const FDefinition& Definition)
{
	return !IsLocal(Definition) && !Definition.Scope.Identity.IsZero() && Definition.Scope.Get()->Kind == EScopeKind::Class
		&& Definition.Scope.Get()->Type.Get()->Kind == EDeclarationKind::Function;
}

// As the Data case of ResolveIdentifierToDefinition (LSA:13983-14087) of a local: OutNode is the node of Identifier, which
// means LocalHandle alone. A use that is written before the local is an unknown identifier. False if not handled.
static bool ResolveIdentifierToLocal(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TQueryHandle<FDefinition>& LocalHandle, const FExprCtx& ExprCtx, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const int32 Row = Tree.FindLocal(LocalHandle);
	check(Row != -1);
	const FCollectedLocal& Local = Tree.Locals[Row];

	// A use that is written before the local. The legacy analyzer has not made the definition where it analyzes the use: it
	// finds nothing of the name, and the identifier is an error of the unknown type (LSA:14960-15019).
	// TODO: the hint of a definition of the name in a module the scope does not use (CreateGlitchForMissingUsing), and of
	// one a later version has (LSA:14963-15013): with ErrSemantic_UnknownIdentifier of a name nothing has
	// The variable of an iteration is written where the last node under its definition is: a use in what it goes over is before it.
	if (GetPosition(Analysis, *Identifier.MappedNode) <= Local.Position)
	{
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier,
			uLang::CUTF8String("Unknown identifier `%s`.%s", Identifier.Name.AsCString(), CreateContextString(Analysis).AsCString()));
		OutNode = AddIdentifierError(Analysis, Identifier);
		return true;
	}

	// Don't allow a variable initializer to reference other variables that precede them (LSA:13993-14013): a definition
	// whose value the analysis is in that is of the local's scope and is not written after it. A control scope is a logical
	// scope of its own, which no member is of.
	const bool bInitializedAfter = Analysis.DataMembers.ContainsByPredicate([&Tree, &Local](const TQueryHandle<FDefinition>& DataMember)
	{
		const int32 DataMemberRow = IsLocal(*DataMember.Get()) ? Tree.FindLocal(DataMember) : -1;
		return DataMemberRow != -1 && Tree.Locals[DataMemberRow].Scope == Local.Scope && Tree.Locals[DataMemberRow].Position <= Local.Position;
	});
	if (bInitializedAfter)
	{
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			"Accessing a variable from the initializer of a variable that precedes it in the same snippet, or is located in a different snippet, isn't implemented yet. "
			"You can fix this by either (1) changing the order of definitions in the same snippet, or (2) moving definitions from another snippet to this one, or (3) place the definitions in the other snippet into a submodule.");
		OutNode = AddIdentifierError(Analysis, Identifier);
		return true;
	}

	// TODO: MaybeAddCapture (LSA:14015): with the captures of a nested function or class

	// The type the analysis wrote where it came to the definition, which is before this use
	const TQueryHandle<FType> Type = Tree.AnalyzedLocals[Row].Type;
	if (Type.IsNullOrEmpty())
	{
		// TODO: a local whose type is the unknown type or has it in it, that of a value that is an error: what the legacy
		// analyzer makes of a use of one (LSA:24036-24045). And a local the analysis did not come to (CheckLocals).
		return false;
	}

	FAnalyzedIdentifier Node;
	Node.Definition = LocalHandle;
	OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, GetSourceId(Analysis, *Identifier.MappedNode), Identifier.bMapped, Type, Node);

	// A local is of a control scope, which is no module and no class: `dictates` is not required of it (LSA:14039-14045)
	if (LocalHandle.Get()->bVar)
	{
		// As CExprPointerToReference::GetResultType (LegacyExpression.cpp:679-710). The `var` of a local has no attribute,
		// so who can write it is the default, anyone (DerivedVarAccessLevel): it is writable from every scope of its root.
		const FPointerType* PointerType = GetNormalType(Type).Get()->As<FPointerType>();
		check(PointerType != nullptr);
		OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Invoke_PointerToReference,
			Analysis.Context.Execute(ReferenceTypeQuery, PointerType->NegativeValueType, PointerType->PositiveValueType), OutNode);

		const FEffectSets& EffectSets = Analysis.Context.Execute(BuiltInTableQuery).Get()->EffectSets;
		if (!ExprCtx.bInSetContext && !RequireEffects(Analysis, OutNode, EffectSets.Reads, ExprCtx.AllowedEffects, "mutable data read"))
		{
			return false;
		}
	}
	return true;
}

// As the Data case of ResolveIdentifierToDefinition of a parameter (LSA:13983-14087) and its TypeVariable case (LSA:14113-14132). False if not handled.
static bool ResolveIdentifierToParameter(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TQueryHandle<FDefinition>& DefinitionHandle, int32 ContextNode,
	int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	const FDefinition& Definition = *DefinitionHandle.Get();

	const TQueryHandle<FDefinition>& Function = Definition.Scope.Get()->Function;
	if (Function.Identity.IsZero() || Function.Get()->Kind != EDeclarationKind::Function)
	{
		// A parameter of the function of a `type{..}` is in no scope a root is analyzed in
		return false;
	}

	// What the parameter is when the function's signature is analyzed, which it is before any body
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Analysis.Project, Function).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || Signature.bParametricTypeScope)
	{
		// TODO: a parameter of a function whose signature is not handled, and one of a parametric type used in its class,
		// which the class captures (MaybeAddCapture, LSA:14015): with parametric classes
		return false;
	}

	// The type variable a use of the name is: that of a `where`, or the one an explicit type parameter is known by
	TQueryHandle<FTypeVariableType> TypeVariable;
	const FFunctionParam* Param = nullptr;
	if (Definition.Kind == EDeclarationKind::TypeVariable)
	{
		const FFunctionMemberState Member = Function == Analysis.Function ? GetFunctionMemberState(Analysis.FunctionState, DefinitionHandle) : FFunctionMemberState();
		if (Member.TypeVariable == nullptr || Member.TypeVariable->Variable.IsNullOrEmpty())
		{
			// TODO: a type variable of a function that is not the one whose body the root is (the TypeVariable case, LSA:14113-14132, with MaybeAddCapture): nested functions
			return false;
		}
		TypeVariable = Member.TypeVariable->Variable;
	}
	else
	{
		Param = Signature.Params.FindByPredicate([&Definition](const FFunctionParam& Candidate)
		{
			return Candidate.Node.Member == Definition.Node.Member && Candidate.Node.Id.Hash == Definition.Node.Id.Hash;
		});
		if (Param == nullptr || Definition.bVar || Definition.bLive)
		{
			// TODO: a definition the signature made no parameter of
			return false;
		}
		TypeVariable = Param->ImplicitParam;
	}
	if (!TypeVariable.IsNullOrEmpty())
	{
		// As the TypeVariable case (LSA:14113-14132), with the type of a type literal of the variable (LegacyExpression.cpp:372-378, LST:5935-5950)
		const FTypeVariableType& Variable = *TypeVariable.Get();
		const Verse::ETypeConstraintFlags Constraints = Variable.ExplicitParamVariable.IsNullOrEmpty() ? Verse::ETypeConstraintFlags::None : PositiveTypeConstraints(Variable);
		FAnalyzedIdentifier TypeVariableNode;
		TypeVariableNode.Definition = DefinitionHandle;
		TypeVariableNode.Context = ContextNode;
		OutNode = Analysis.Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_TypeVariable, GetSourceId(Analysis, *Identifier.MappedNode), Identifier.bMapped,
			Context.Execute(TypeTypeQuery, TQueryHandle<FType>(TypeVariable), TQueryHandle<FType>(TypeVariable), Constraints), TypeVariableNode);
		return true;
	}

	// No data definition a root is the value of is in a function's scope (LSA:13993-14005), and the scope of the root is in
	// the parameter's function, so nothing is captured (MaybeAddCapture). A parameter is no member of a class and no `var`:
	// no effect is required (LSA:14038-14073). Its type is the signature's (LSA:14075-14083).
	if (IsInitializedAfterRoot(Analysis, DefinitionHandle))
	{
		// TODO: with the locals of a body
		return false;
	}

	// A type variable has returned
	check(Param != nullptr);
	FAnalyzedIdentifier Node;
	Node.Definition = DefinitionHandle;
	Node.Context = ContextNode;
	OutNode = Analysis.Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, GetSourceId(Analysis, *Identifier.MappedNode), Identifier.bMapped, Param->PositiveType, Node);
	return true;
}

// As SemanticTypeUtils::IsAttributeType (LegacySemanticTypes.cpp:5094-5105) of Type, the return type of a function
static ESpecifier IsAttributeType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	const FClassType* Class = GetNormalType(Analysis, Type).Get()->As<FClassType>();
	if (Class == nullptr)
	{
		return ESpecifier::No;
	}
	if (Class->Definition.Declaration.Identity.IsZero())
	{
		// A built-in class: each is `attribute` or has it as its super class (FBuiltInDefinition::Super)
		return ESpecifier::Yes;
	}
	return IsAttributeType(Analysis.Context, Analysis.Project, Class->Definition.Declaration);
}

// As SemanticTypeUtils::Instantiate of the type variables of FunctionType and the type made of them (LSA:23877-23896):
// each has a flow type of the analysis. FunctionType itself if it has no type variable. False if not handled.
static bool InstantiateFunctionType(FExpressionAnalysis& Analysis, const TQueryHandle<FFunctionType>& FunctionType, TQueryHandle<FFunctionType>& OutFunctionType,
	TArray<FInstantiatedTypeVariable>& OutInstantiatedTypeVariables)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	TArray<FTypeVariableSubstitution> Substitutions;
	OutFunctionType = InstantiateFunction(Relation, FunctionType, Substitutions);
	if (OutFunctionType.IsNullOrEmpty())
	{
		return false;
	}
	OutInstantiatedTypeVariables.Reserve(Substitutions.Num());
	for (const FTypeVariableSubstitution& Substitution : Substitutions)
	{
		OutInstantiatedTypeVariables.Add(FInstantiatedTypeVariable{Substitution.NegativeType, Substitution.PositiveType});
	}
	return true;
}

bool InstantiateFunction(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& DefinitionHandle, int32 ContextNode, TQueryHandle<FFunctionType>& OutFunctionType,
	TArray<FInstantiatedTypeVariable>& OutInstantiatedTypeVariables)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FDesugaredProject>& Project = Analysis.Project;
	const FDefinition& Definition = *DefinitionHandle.Get();

	if (IsBuiltIn(Definition))
	{
		// A built-in function has its type from the start (PopulateCoreAPI), and calls no function of the source
		const FBuiltInDefinition& BuiltIn = *Definition.BuiltIn.Get();
		if (BuiltIn.Kind != EDefinitionKind::Function || BuiltIn.Signature.FunctionType.IsNullOrEmpty() || BuiltIn.Name == Context.GetQueryData<FIdentifierWords>()->InitializerSelf)
		{
			// TODO: `InitializerSelf`, with what is reported of a use and of the type argument of a call of it
			// (ValidateInitializerSelfUse, ValidateInitializerSelfType, LSA:16099-16162): with the rest of the calls of a
			// function with type variables
			return false;
		}
		if (BuiltIn.ExtensionFieldAccessorKind != EExtensionFieldAccessorKind::Function)
		{
			// TODO: a built-in extension method, as one of the source
			return false;
		}
		return InstantiateFunctionType(Analysis, BuiltIn.Signature.FunctionType, OutFunctionType, OutInstantiatedTypeVariables);
	}
	if (!IsSourceMember(Definition) || Definition.Kind != EDeclarationKind::Function)
	{
		// TODO: a function that is written as no function definition
		return false;
	}
	const bool bParametricClassMember = IsParametricClassMember(Definition);
	const TQueryHandle<FType> ContextClassType = GetContextClassType(Analysis, ContextNode);
	if (bParametricClassMember && ContextClassType.IsNullOrEmpty())
	{
		// TODO: a method of the class of a parametric type that is named with no context, in that class or in a class that
		// inherits from an instance of it: the definition is the instance's (CClass::FindInstanceMember of Self). With
		// `Self` in the class of a parametric type.
		return false;
	}

	// The signature is analyzed on demand there, and is missing only where its analysis needs this use: no root is in a
	// signature. A function with no type variable and a declared return type is called through its signature's type as it
	// stands.
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, DefinitionHandle).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature)
	{
		// TODO: a function whose signature is not handled; one whose signature is an error, an error with the context
		// under it (LSA:13854-13860), which a call that chooses among several leaves out (LSA:16060-16063); one with no
		// declared return type, which has no signature unless it is a parametric type: its types are flow types the type
		// of its body flows into, generalized outside the functions that call each other (LSA:23830-23870): with flow types
		return false;
	}
	const FFunctionType& FunctionType = *Signature.PositiveType.Get();
	if (Signature.bParametricTypeScope)
	{
		// TODO: a parametric type, a call of which is a type: the classes of the function are instantiated with it, and the
		// result of the call is the type the class's identifier has in the scope (LSA:23810-23815, 16835-16850): with the
		// rest of the calls of a function with type variables
		return false;
	}
	if (Signature.ExtensionFieldAccessorKind != EExtensionFieldAccessorKind::Function)
	{
		// TODO: an extension method, whose first argument is the context of the name or Self (LSA:16065-16072,
		// 16783-16788, 16964-16978), and an extension data member, a use of which is a call of it (LSA:13848,
		// 13958-13976): extension methods
		return false;
	}

	if (FunctionType.Effects[EVerseEffect::Suspends] && Definition.Scope.Get()->Package.Get()->Dialect.Get()->Dialect == VerseLegacy::EVerseDialect::BPVerse)
	{
		// TODO: a `<suspends>` RPC, which is called as a synchronous function and is an error where it is not called
		// (CSemanticProgram::IsRpcCoroutine; LSA:13929-13939, 16823-16832): with the BPVerse dialect
		return false;
	}
	if (bParametricClassMember)
	{
		if (!FunctionType.TypeVariables.IsEmpty())
		{
			// TODO: a method with type variables of the class of a parametric type, the bounds of whose variables have the
			// instance's arguments (InstantiateDefinition): with the rest of the calls of a function with type variables
			return false;
		}

		// The definition is the instance's: its type has the instance's arguments for the type variables of the class
		// (InstantiateDefinition)
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		TQueryHandle<FType> MemberType;
		if (!GetInstanceMemberType(Relation, ContextClassType, DefinitionHandle, MemberType))
		{
			return false;
		}
		const FFunctionType& Instance = *GetNormalType(Analysis, MemberType).Get()->As<FFunctionType>();
		OutFunctionType = Context.Execute(FunctionTypeQuery, Instance.ParamsType, Instance.ReturnType, Instance.Effects, FTypeVariableList{Instance.TypeVariables}, Instance.bImplicitlySpecialized,
			Instance.bClosed);
		return true;
	}
	return InstantiateFunctionType(Analysis, Signature.PositiveType, OutFunctionType, OutInstantiatedTypeVariables);
}

// Whether Function, which an identifier means, is no constructor function. A function of a set that is not chosen is not
// asked. False if not handled.
static bool IsNoConstructorFunction(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Function)
{
	IQueryContext& Context = Analysis.Context;
	if (IsBuiltIn(*Function.Get()))
	{
		return true;
	}
	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Analysis.Project, Function).Get();
	if (Attributes.bNotHandled || IsConstructor(*Context.Execute(BuiltInTableQuery).Get(), Attributes) != ESpecifier::No)
	{
		// TODO: a constructor function, a call of which is ErrSemantic_EffectNotAllowed where `dictates` is not allowed
		// outside what can access `epic_internal` (LSA:16948-16957): with archetypes
		return false;
	}
	return true;
}

bool ValidateInstantiatedFunctionTypes(FExpressionAnalysis& Analysis)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	for (int32 Node = 0; Node < Tree.Nodes.Num(); ++Node)
	{
		if (Tree.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Identifier_Function || Tree.GetInstantiatedTypeVariables(Node).IsEmpty())
		{
			continue;
		}
		const FFunctionType* FunctionType = GetNormalType(Tree.Nodes[Node].ResultType).Get()->As<FFunctionType>();
		if (FunctionType == nullptr || IsAttributeType(Analysis, FunctionType->ReturnType) != ESpecifier::No)
		{
			// TODO: ErrSemantic_IncorrectUseOfAttributeType of a function with type variables whose return type is an
			// attribute class with what flowed into it (LSA:13863-13876): with attributes
			return false;
		}
	}
	return true;
}

// As Function->GetPrototypeDefinition()->HasAttributeClass(_Program->_intrinsicClass) (LSA:13850). False if not handled.
static bool IsIntrinsicFunction(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& FunctionHandle, bool& bOutIntrinsic)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FBuiltInDefinition>& IntrinsicClass = Context.Execute(BuiltInTableQuery).Get()->AttributeClasses.IntrinsicClass;
	const FDefinition& Function = *FunctionHandle.Get();
	if (IsBuiltIn(Function))
	{
		bOutIntrinsic = Function.BuiltIn.Get()->Attributes.ContainsByPredicate([&IntrinsicClass](const FBuiltInAttribute& Attribute) { return Attribute.Class == IntrinsicClass; });
		return true;
	}

	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Analysis.Project, FunctionHandle).Get();
	const ESpecifier Intrinsic = Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, IntrinsicClass);
	bOutIntrinsic = Intrinsic == ESpecifier::Yes;
	return Intrinsic != ESpecifier::NotHandled;
}

// Whether IsDeeplyMutable says no of Type by its class alone (LSA:13719-13729): its positive value type is no struct.
// False also where the class is not known.
static bool IsNoStructReference(FExpressionAnalysis& Analysis, const FReferenceType& Type)
{
	const FClassType* PositiveClass = GetNormalType(Analysis, Type.PositiveValueType).Get()->As<FClassType>();
	if (PositiveClass == nullptr)
	{
		return true;
	}
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	return !PositiveClass->Definition.Declaration.IsNullOrEmpty() && GetClassMacroCall(Analysis.Context, *PositiveClass->Definition.Declaration.Get(), ClassKind) != nullptr
		&& ClassKind != EClassDefinitionKind::Struct;
}

// As ResolveIdentifierToDefinition (LSA:13747-14191): the node of Identifier, which means Definition alone.
// ContextNode: what is on the left of the dot, -1 if nothing is. False if not handled.
static bool ResolveIdentifierToDefinition(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TQueryHandle<FDefinition>& DefinitionHandle,
	int32 ContextNode, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FDesugaredProject>& Project = Analysis.Project;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const FDefinition& Definition = *DefinitionHandle.Get();

	if (Identifier.bAllowUnrestrictedAccess)
	{
		// TODO: an identifier the desugarer made, which is not required to be accessible (LSA:13763-13767): with the node it
		// is made for
		return false;
	}

	// As DeferredRequireAccessible and ValidateDefinitionUseOrOverride (LSA:13766-13769): after the attributes are analyzed,
	// which a query has from the start
	const FDefinitionUse Use = MakeDefinitionUse(Analysis);
	if (!RequireUsable(Use, *Identifier.MappedNode, DefinitionHandle))
	{
		return false;
	}

	if (IsLocal(Definition))
	{
		return ResolveIdentifierToLocal(Analysis, Identifier, DefinitionHandle, ExprCtx, OutNode);
	}

	if (IsFunctionMember(Definition))
	{
		// A parameter or type variable of a function, which is data or a type variable as the function's signature says
		return ResolveIdentifierToParameter(Analysis, Identifier, DefinitionHandle, ContextNode, OutNode);
	}

	EDefinitionKind Kind = EDefinitionKind::Data;
	if (!GetDefinitionKind(Context, Definition, Kind))
	{
		// TODO: a definition whose kind is not stated, as a `union`
		return false;
	}

	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, *Identifier.MappedNode);
	FAnalyzedIdentifier Node;
	Node.Definition = DefinitionHandle;
	Node.Context = ContextNode;

	const bool bDottedOrQualifier = ExprCtx.ResultContext == EResultContext::ResultIsDotted || ExprCtx.ResultContext == EResultContext::ResultIsUsedAsQualifier;

	PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	switch (Kind)
	{
	case EDefinitionKind::Class:
	{
		// As the Class case (LSA:13774-13799)
		if (!IsSourceMember(Definition))
		{
			// TODO: a built-in class, each an attribute class: ErrSemantic_IncorrectUseOfAttributeType where the result is
			// used as no type, attribute or macro (LSA:13779-13792)
			return false;
		}
		const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Project, DefinitionHandle).Get();
		const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, DefinitionHandle).Get();
		if (Declared.Kind != ETypeExpressionKind::IsType || !Specifiers.bClass)
		{
			// TODO: a class that is not handled (DeclaredTypeQuery)
			return false;
		}
		if (ExprCtx.ResultContext != EResultContext::ResultIsUsedAsType && ExprCtx.ResultContext != EResultContext::ResultIsUsedAsAttribute
			&& ExprCtx.ResultContext != EResultContext::ResultIsCalledAsMacro && !RequireNoAttributeClass(Use, *Identifier.MappedNode, DefinitionHandle))
		{
			return false;
		}
		const ESpecifier Concrete = Context.Execute(ClassConcreteQuery, Project, DefinitionHandle).Get()->Concrete;
		if (Specifiers.Castable == ESpecifier::NotHandled || Concrete == ESpecifier::NotHandled)
		{
			// TODO: a class with a super class list that is not handled, and a class whose members' override links are not
			// handled (ClassConcreteQuery)
			return false;
		}

		// As CClass::GetTypeType with the scope of the use (LegacySemanticClass.cpp:287-295; TypeLiteralConstraints,
		// LST:5930-5970): what the class is at the end of the analysis. The legacy analyzer sets it where it makes the node.
		Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
		if (Specifiers.Castable == ESpecifier::Yes)
		{
			Constraints |= Verse::ETypeConstraintFlags::Castable;
		}
		if (Concrete == ESpecifier::Yes)
		{
			// Not concrete where the constructor is not accessible from the scope of the use (LST:5961-5968)
			EAccessible ConstructorAccessible = EAccessible::Yes;
			if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceCastableAndConcreteSubtype(Analysis.UploadedAtFNVersion))
			{
				ConstructorAccessible = Specifiers.ConstructorAccess.Kind == EDefinitionAccessLevelKind::NotHandled
					? EAccessible::NotHandled
					: IsConstructorAccessibleFrom(Context, Project, DefinitionHandle, TQueryHandle<FType>(), Analysis.Scope);
			}
			if (ConstructorAccessible == EAccessible::NotHandled)
			{
				// TODO: a constructor level that is not handled (ClassSpecifiersQuery, IsConstructorAccessibleFrom)
				return false;
			}
			if (ConstructorAccessible == EAccessible::Yes)
			{
				Constraints |= Verse::ETypeConstraintFlags::Concrete;
			}
		}
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Class, Source, Identifier.bMapped,
			Context.Execute(TypeTypeQuery, Declared.NegativeType, Declared.PositiveType, Constraints), Node);
		return true;
	}
	case EDefinitionKind::Enumeration:
	{
		// As the Enumeration case (LSA:13800-13809)
		const FDeclaredType Declared = IsSourceMember(Definition) ? *Context.Execute(DeclaredTypeQuery, Project, DefinitionHandle).Get() : FDeclaredType();
		if (Declared.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: a built-in enumeration, and an enumeration that is not handled (DeclaredTypeQuery)
			return false;
		}
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Enum, Source, Identifier.bMapped,
			Context.Execute(TypeTypeQuery, Declared.PositiveType, Declared.PositiveType, Verse::ETypeConstraintFlags::None), Node);
		return true;
	}
	case EDefinitionKind::Enumerator:
	{
		// As the Enumerator case (LSA:13820-13828). The type is the enumeration (CExprEnumLiteral::GetResultType).
		const TQueryHandle<FDefinition> Enumeration = Definition.Scope.Get()->Type;
		const FDeclaredType Declared = IsSourceMember(Definition) && !Enumeration.Identity.IsZero() ? *Context.Execute(DeclaredTypeQuery, Project, Enumeration).Get() : FDeclaredType();
		if (Declared.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: an enumerator of a built-in enumeration, and of one that is not handled (DeclaredTypeQuery)
			return false;
		}
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Literal_Enum, Source, Identifier.bMapped, Declared.PositiveType, Node);
		return true;
	}
	case EDefinitionKind::Data:
	{
		// As the Data case (LSA:13983-14087)
		if (!IsSourceMember(Definition) || Definition.Kind != EDeclarationKind::Data)
		{
			// TODO: built-in data, as `Inf` and `NaN`, and data that is written as no data definition: with calls
			return false;
		}
		if (Definition.bLive)
		{
			// TODO: CExprPointerToReference that is not writable around the identifier, with the effect `reads`, "live data
			// read" (LSA:14064-14069), and whether a value domain with `reads` makes data live (IsLive). A `live` definition
			// that is valid is a local: with scopes of locals, and the type of one (DataDefinitionTypeQuery).
			return false;
		}

		const bool bInstanceMember = IsInstanceMember(Definition);
		const bool bParametricClassMember = IsParametricClassMember(Definition);
		const TQueryHandle<FType> ContextClassType = GetContextClassType(Analysis, ContextNode);
		if (bParametricClassMember && ContextClassType.IsNullOrEmpty() && Definition.Scope.Get()->Type != Analysis.Self)
		{
			// TODO: a member a class has through a super type that is an instance of a parametric class, named with no
			// context. The definition is the instance's, its type with the arguments in it (CClass::FindInstanceMember of
			// Self): with `Self` in the class of a parametric type
			return false;
		}
		if (!bInstanceMember && IsInitializedAfterRoot(Analysis, DefinitionHandle))
		{
			ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
				"Accessing a variable from the initializer of a variable that precedes it in the same snippet, or is located in a different snippet, isn't implemented yet. "
				"You can fix this by either (1) changing the order of definitions in the same snippet, or (2) moving definitions from another snippet to this one, or (3) place the definitions in the other snippet into a submodule.");
			OutNode = AddIdentifierError(Analysis, Identifier);
			return true;
		}

		// TODO: MaybeAddCapture (LSA:14015): scopes of locals

		// A context whose type is a reference is read, unless it is deeply mutable (LSA:14017-14030)
		const TQueryHandle<FType> ContextType = ContextNode == -1 ? TQueryHandle<FType>() : Tree.Nodes[ContextNode].ResultType;
		if (!ContextType.IsNullOrEmpty() && GetNormalType(Analysis, ContextType).Get()->Kind == ETypeKind::Reference)
		{
			if (IsUnknownType(Analysis, ContextType) || !IsNoStructReference(Analysis, *GetNormalType(Analysis, ContextType).Get()->As<FReferenceType>()))
			{
				// TODO: a member of a struct in a `var`, which is written in place: where the struct is deeply mutable the
				// context stays a reference and the identifier is a reference of the member's types (IsDeeplyMutable,
				// AssertDeeplyMutable, LSA:13719-13744; CExprIdentifierData::GetResultType, LegacyExpression.cpp:318-338): with
				// partial writes. And a reference of a type with the unknown type in it, which is not read (DecayReference).
				return false;
			}
			Node.Context = DecayReference(Analysis, ContextNode);
		}

		// The type of the definition, and never its value: a value reads no other value.
		// The legacy analyzer reports data with no type at the time of its Deferred_Type task (LSA:14075-14083): of the
		// definitions that are handled each has its type from its value domain, which is analyzed before any value.
		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, DefinitionHandle).Get();
		if (Type.Kind != EDataDefinitionTypeKind::HasType)
		{
			// TODO: data with no value domain, whose type is that of its value, and data whose type is not handled
			return false;
		}
		TQueryHandle<FType> PositiveType = Type.PositiveType;
		if (bParametricClassMember && !ContextClassType.IsNullOrEmpty())
		{
			// The definition is the instance's: its type has the instance's arguments for the type variables of the class
			// (InstantiateDefinition)
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			if (!GetInstanceMemberType(Relation, ContextClassType, DefinitionHandle, PositiveType))
			{
				return false;
			}
		}
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, Source, Identifier.bMapped, PositiveType, Node);

		// Clients only receive <predicts> fields; module-scoped vars are per-process and never replicated
		const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
		const bool bModuleScoped = GetLogicalScope(Definition.Scope).Get()->Kind == EScopeKind::ModulePart;
		bool bDictates = Definition.bVar && bModuleScoped;
		if (!bDictates && bInstanceMember)
		{
			const ESpecifier Predicts = HasPredictsAttribute(Analysis.Context, Analysis.Project, DefinitionHandle);
			if (Predicts == ESpecifier::NotHandled)
			{
				return false;
			}
			bDictates = Predicts == ESpecifier::No;
		}
		if (bDictates && !RequireEffects(Analysis, OutNode, EffectSets.Dictates, ExprCtx.AllowedEffects, "data access"))
		{
			return false;
		}

		if (Definition.bVar)
		{
			// As CExprPointerToReference::GetResultType (LegacyExpression.cpp:679-710): what can be written is `false` of a
			// `var` that is not writable from the scope
			const EAccessible Writable = IsVarWritableFrom(Context, Project, DefinitionHandle, Analysis.Scope);
			if (Writable == EAccessible::NotHandled)
			{
				return false;
			}
			const FPointerType* PointerType = GetNormalType(PositiveType).Get()->As<FPointerType>();
			check(PointerType != nullptr);
			const TQueryHandle<FType> NegativeValueType = Writable == EAccessible::Yes ? PointerType->NegativeValueType : TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::False));
			OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Invoke_PointerToReference, Context.Execute(ReferenceTypeQuery, NegativeValueType, PointerType->PositiveValueType), OutNode);

			if (!ExprCtx.bInSetContext && !RequireEffects(Analysis, OutNode, EffectSets.Reads, ExprCtx.AllowedEffects, "mutable data read"))
			{
				return false;
			}

			if (bModuleScoped && Identifier.ReadWriteContext != EReadWriteContext::Partial)
			{
				ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
					"Module-scoped `var` may only be partially read or written, e.g. `ModuleVar[Player]` or `set ModuleVar[Player] = ...`.");
			}
		}
		return true;
	}
	case EDefinitionKind::TypeAlias:
	{
		// As the TypeAlias case (LSA:14088-14112). An alias whose type depends on this use is none: the type of an alias
		// reads no value.
		TQueryHandle<FType> NegativeType;
		TQueryHandle<FType> PositiveType;
		if (IsBuiltIn(Definition))
		{
			// A built-in alias has one type for both (CTypeAlias::InitType in CreateGlobalTypeAlias)
			NegativeType = Definition.BuiltIn.Get()->AliasType;
			PositiveType = NegativeType;
		}
		else if (IsSourceMember(Definition))
		{
			const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Project, DefinitionHandle).Get();
			if (Declared.Kind == ETypeExpressionKind::IsType)
			{
				NegativeType = Declared.NegativeType;
				PositiveType = Declared.PositiveType;
			}
		}
		if (PositiveType.IsNullOrEmpty())
		{
			// TODO: an alias whose type is not handled (DeclaredTypeQuery)
			return false;
		}

		// As CTypeAlias::GetTypeType (TypeAlias.h:82-93): the constraints are those of the type type of the aliased
		// expression, and those the one type it names satisfies. Both are none of a type that is no class, type variable or
		// unknown type and has no type in it.
		const ETypeKind AliasedKind = GetNormalType(PositiveType).Get()->Kind;
		const bool bNoConstraints = AliasedKind == ETypeKind::False || AliasedKind == ETypeKind::True || AliasedKind == ETypeKind::Void || AliasedKind == ETypeKind::Any
			|| AliasedKind == ETypeKind::Comparable || AliasedKind == ETypeKind::Logic || AliasedKind == ETypeKind::Int || AliasedKind == ETypeKind::Rational
			|| AliasedKind == ETypeKind::Float || AliasedKind == ETypeKind::Char8 || AliasedKind == ETypeKind::Char32 || AliasedKind == ETypeKind::Enumeration;
		if (!bNoConstraints)
		{
			// TODO: the constraints of an alias of a class, as `castable` and `concrete`, of a type variable, and of a type
			// with a type in it (CTypeAlias::_Constraints, which no query has; TypeLiteralConstraints of the scope of the alias)
			return false;
		}
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_TypeAlias, Source, Identifier.bMapped,
			Context.Execute(TypeTypeQuery, NegativeType, PositiveType, Verse::ETypeConstraintFlags::None), Node);
		return true;
	}
	case EDefinitionKind::Module:
	{
		// As the Module case (LSA:14133-14148): the error leaves the identifier what it is
		if (!bDottedOrQualifier)
		{
			ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Unexpected module.");
		}
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Module, Source, Identifier.bMapped, GetModuleType(Context, DefinitionHandle), Node);
		return true;
	}
	case EDefinitionKind::ModuleAlias:
	{
		// As the ModuleAlias case (LSA:14149-14174). The type is the module the alias names at the end of the analysis, which
		// the legacy analyzer sets in its Deferred_ModuleReferences task.
		const FModuleReference& Named = *Context.Execute(ModuleAliasQuery, DefinitionHandle).Get();
		if (Named.Kind != EModuleReferenceKind::Module)
		{
			// TODO: an alias that is not handled, and an alias of no module, whose type is the unknown type
			return false;
		}
		if (!bDottedOrQualifier)
		{
			ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Unexpected module alias.");
		}
		const FModuleParts& Module = *Named.Module.Get();
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_ModuleAlias, Source, Identifier.bMapped,
			GetModuleType(Context, Context.Execute(ModuleDefinitionQuery, Module.Project, Module.Path)), Node);
		return true;
	}
	case EDefinitionKind::Function:
	{
		// As the Function case (LSA:13829-13982)
		TQueryHandle<FDefinition> FunctionHandle = DefinitionHandle;
		if (Identifier.bSuperQualified && VerseLegacy::VerseFN::UploadedAtFNVersion::CheckSuperQualifiers(Analysis.UploadedAtFNVersion))
		{
			TQueryHandle<FDefinition> SuperFunction;
			switch (GetOverriddenDefinition(Context, Project, DefinitionHandle, SuperFunction))
			{
			case EOverrideLinkKind::Overrides:
				break;
			case EOverrideLinkKind::None:
				ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
					uLang::CUTF8String("Not possible to use (super:) on %s since it doesn't override another function.", GetFunctionName(Definition).AsCString()));
				OutNode = AddIdentifierError(Analysis, Identifier);
				return true;
			case EOverrideLinkKind::NotHandled:
			default:
				// TODO: a link that is not handled (OverrideLinksQuery)
				return false;
			}
			FunctionHandle = SuperFunction;
		}

		// A `<suspends>` RPC, which is an error where it is not called (LSA:13924-13935), is not instantiated
		const bool bResultIsCalled = ExprCtx.ResultContext == EResultContext::ResultIsCalled;
		bool bIsIntrinsic = false;
		if (!bResultIsCalled && !IsIntrinsicFunction(Analysis, FunctionHandle, bIsIntrinsic))
		{
			return false;
		}

		TQueryHandle<FFunctionType> FunctionType;
		TArray<FInstantiatedTypeVariable> InstantiatedTypeVariables;
		if (!IsNoConstructorFunction(Analysis, FunctionHandle) || !InstantiateFunction(Analysis, FunctionHandle, ContextNode, FunctionType, InstantiatedTypeVariables))
		{
			return false;
		}
		// Not asked where the result is used as an attribute (LSA:13863)
		if (ExprCtx.ResultContext != EResultContext::ResultIsUsedAsAttribute)
		{
			if (InstantiatedTypeVariables.IsEmpty())
			{
				if (!RequireNoAttributeFunction(Use, *Identifier.MappedNode, FunctionHandle, GetNormalType(Analysis, FunctionType.Get()->ReturnType)))
				{
					return false;
				}
			}
			else if (IsAttributeType(Analysis, FunctionType.Get()->ReturnType) != ESpecifier::No)
			{
				// TODO: ErrSemantic_IncorrectUseOfAttributeType of a function with type variables (LSA:13863-13876): of a
				// return type that is a flow type the legacy analyzer asks when it can no longer change
				// (ValidateInstantiatedFunctionTypes)
				return false;
			}
		}

		// A function of a module or of a class is in no capture scope: nothing is captured (MaybeAddCapture and
		// MaybeAddSuperCapture, LSA:13878-13883). A context that is a reference is read (LSA:13885-13888).
		Node.Definition = FunctionHandle;
		Node.Context = ContextNode == -1 ? -1 : DecayReference(Analysis, ContextNode);
		Node.bSuperQualified = Identifier.bSuperQualified;

		// Only allow generic function identifiers to be used directly as the callee of a call (LSA:13937-13955)
		if (!bResultIsCalled && (Identifier.bSuperQualified || bIsIntrinsic))
		{
			if (ExprCtx.ResultContext == EResultContext::ResultIsIgnored)
			{
				// The expression is being ignored, so lack of support doesn't matter: an empty code block.
				// TODO: the control scope MakeCodeBlock makes of it (LSA:23126-23131): with the first reader of the scope of a node
				OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Flow_CodeBlock, Source, Identifier.bMapped, Context.Execute(GlobalTypeQuery, ETypeKind::True));
				return true;
			}

			// The error has the function identifier, which has no mapping
			ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
				"References to overloaded, super qualified, and intrinsic functions are not yet implemented.");
			const int32 FunctionNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Function, Source, false, FunctionType, Node, InstantiatedTypeVariables);
			OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, Source, Identifier.bMapped, TQueryHandle<FType>(), MakeArrayView(&FunctionNode, 1));
			return true;
		}

		// A function that is not called is a value of its type: a method is bound to the instance its context is
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Function, Source, Identifier.bMapped, FunctionType, Node, InstantiatedTypeVariables);
		return true;
	}
	default:
		// TODO: a type variable (LSA:14113-14132): with parametric functions. A union and a union variant: no query states
		// the kind.
		return false;
	}
	PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
}

// The definitions a lookup found of a name, as the list AnalyzeIdentifier has of them before it resolves the identifier
// (LSA:14947-15079): the one the name means, or those a use chooses among. Of a name no local has: GetDefinitionsWithLocals
// puts the list together where one has.
static TArray<TQueryHandle<FDefinition>> GetFoundDefinitions(const FIdentifierLookup& Lookup)
{
	TArray<TQueryHandle<FDefinition>> Definitions;
	if (Lookup.Kind == EIdentifierLookupKind::Scope)
	{
		if (Lookup.Resolved.Kind == EResolvedKind::Definition)
		{
			Definitions.Add(Lookup.Resolved.Definition);
		}
		else if (Lookup.Resolved.Kind == EResolvedKind::MoreThanOne)
		{
			Definitions = Lookup.Resolved.Definitions;
		}
	}
	return Definitions;
}

// The list AnalyzeIdentifier has of Identifier, a name with no context that a visible local has, before it resolves the
// identifier (LSA:14947-15079): what ResolveDefinition finds with Qualifier, the locals from the scope the analysis is in
// outwards and then what the scope of the root finds, with the filters of every such list (FilterFoundDefinitions). The
// lists have every local of a scope, whatever the analysis has reached. False if not handled.
static bool GetDefinitionsWithLocals(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const FQualifier& Qualifier, TArray<TQueryHandle<FDefinition>>& OutDefinitions)
{
	OutDefinitions = ResolveDefinitionWithLocals(Analysis, Analysis.CurrentScope, Identifier.Name, Qualifier);
	if (OutDefinitions.Num() > 1)
	{
		// The legacy analyzer finds no local that is written after the use: CheckLocals answers for the code it means another
		// definition in
		const int32 Position = GetPosition(Analysis, *Identifier.MappedNode);
		for (const TQueryHandle<FDefinition>& Definition : OutDefinitions)
		{
			const int32 Local = IsLocal(*Definition.Get()) ? Analysis.Tree.FindLocal(Definition) : -1;
			if (Local != -1 && Analysis.Tree.Locals[Local].Position >= Position)
			{
				Analysis.Tree.UsesBeforeLocal.Add(FUseBeforeLocal{GetSourceId(Analysis, *Identifier.MappedNode), Local});
			}
		}
	}

	// A local is accessible from every scope of its root, so one definition at least is left
	EAccessNotHandled NotHandled = EAccessNotHandled::None;
	return FilterFoundDefinitions(Analysis.Context, Analysis.Scope, OutDefinitions, NotHandled);
}

// The kind of definition the legacy compiler makes of Definition, one a use found: a local is data, and a parameter data or
// a type variable, as its function's signature says. False if it is not known.
static bool GetUseDefinitionKind(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& DefinitionHandle, EDefinitionKind& OutKind)
{
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (IsLocal(Definition))
	{
		OutKind = EDefinitionKind::Data;
		return true;
	}
	if (Definition.Kind == EDeclarationKind::Parameter)
	{
		const TQueryHandle<FDefinition>& Function = Definition.Scope.Get()->Function;
		if (Function.Identity.IsZero() || Function.Get()->Kind != EDeclarationKind::Function)
		{
			return false;
		}
		const FFunctionSignature& Signature = *Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, Function).Get();
		const FFunctionParam* Param = Signature.Kind != EFunctionSignatureKind::HasSignature ? nullptr : Signature.Params.FindByPredicate([&Definition](const FFunctionParam& Candidate)
		{
			return Candidate.Node.Member == Definition.Node.Member && Candidate.Node.Id.Hash == Definition.Node.Id.Hash;
		});
		if (Param == nullptr || !Param->ImplicitParam.IsNullOrEmpty())
		{
			// TODO: an explicit type parameter among several definitions, whose type variable is a type (DefinitionAsType):
			// with parametric functions. And a parameter of a function whose signature is not handled.
			return false;
		}
		OutKind = EDefinitionKind::Data;
		return true;
	}
	if (Definition.Kind == EDeclarationKind::TypeVariable)
	{
		// TODO: a type variable of a `where` among several definitions: with parametric functions
		return false;
	}
	return GetDefinitionKind(Analysis.Context, Definition, OutKind);
}

// As DefinitionAsType (LSA:4809-4828): whether a definition of the kind is a type
static bool IsTypeKind(EDefinitionKind Kind)
{
	return Kind == EDefinitionKind::Class || Kind == EDefinitionKind::Enumeration || Kind == EDefinitionKind::TypeAlias || Kind == EDefinitionKind::TypeVariable
		|| Kind == EDefinitionKind::Union;
}

// The normal type of the type Definition is, as DefinitionAsType gives it. Null if not handled.
static TQueryHandle<FType> GetDefinitionNormalType(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& DefinitionHandle)
{
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (IsBuiltIn(Definition))
	{
		// TODO: a built-in class, whose type no query makes from its definition
		const TQueryHandle<FType>& AliasType = Definition.BuiltIn.Get()->AliasType;
		return AliasType.IsNullOrEmpty() ? TQueryHandle<FType>() : GetNormalType(AliasType);
	}
	if (!IsSourceMember(Definition))
	{
		return TQueryHandle<FType>();
	}

	// TODO: a type that is not handled (DeclaredTypeQuery), as the class of a parametric type
	const FDeclaredType& Declared = *Analysis.Context.Execute(DeclaredTypeQuery, Analysis.Project, DefinitionHandle).Get();
	return Declared.Kind == ETypeExpressionKind::IsType ? GetNormalType(Declared.PositiveType) : TQueryHandle<FType>();
}

// As RemoveAliasesOfSameType and DefinitionToResolveForSameType (LSA:12913-12949): of the definitions that name one type
// the definition of the type itself stays, otherwise the first alias. Kinds: the kind of each. False if not handled.
static bool RemoveAliasesOfSameType(FExpressionAnalysis& Analysis, TArray<TQueryHandle<FDefinition>>& Definitions, TArray<EDefinitionKind>& Kinds)
{
	if (Algo::CountIf(Kinds, &IsTypeKind) < 2)
	{
		// No two of them are types
		return true;
	}

	TArray<TQueryHandle<FType>> NormalTypes;
	for (int32 Index = 0; Index < Definitions.Num(); ++Index)
	{
		NormalTypes.Add(IsTypeKind(Kinds[Index]) ? GetDefinitionNormalType(Analysis, Definitions[Index]) : TQueryHandle<FType>());
		if (IsTypeKind(Kinds[Index]) && NormalTypes.Last().IsNullOrEmpty())
		{
			return false;
		}
	}

	const auto DefinitionToResolveForSameType = [&](const TQueryHandle<FType>& NormalType)
	{
		int32 FirstAlias = INDEX_NONE;
		for (int32 Candidate = 0; Candidate < Definitions.Num(); ++Candidate)
		{
			if (!IsTypeKind(Kinds[Candidate]) || NormalTypes[Candidate] != NormalType)
			{
				continue;
			}
			if (Kinds[Candidate] != EDefinitionKind::TypeAlias)
			{
				return Candidate;
			}
			if (FirstAlias == INDEX_NONE)
			{
				FirstAlias = Candidate;
			}
		}
		return FirstAlias;
	};

	TArray<TQueryHandle<FDefinition>> ResultDefinitions;
	TArray<EDefinitionKind> ResultKinds;
	for (int32 Candidate = 0; Candidate < Definitions.Num(); ++Candidate)
	{
		if (!IsTypeKind(Kinds[Candidate]) || DefinitionToResolveForSameType(NormalTypes[Candidate]) == Candidate)
		{
			ResultDefinitions.Add(Definitions[Candidate]);
			ResultKinds.Add(Kinds[Candidate]);
		}
	}
	Definitions = MoveTemp(ResultDefinitions);
	Kinds = MoveTemp(ResultKinds);
	return true;
}

// As FormatDefinitionPairs (LSA:12731-12748)
static uLang::CUTF8String FormatDefinitionPairs(const TArray<TQueryHandle<FDefinition>>& Definitions, const char* Conjunction)
{
	uLang::CUTF8StringBuilder StringBuilder;
	for (int32 DefinitionIndex = 0; DefinitionIndex < Definitions.Num(); ++DefinitionIndex)
	{
		if (DefinitionIndex != 0)
		{
			StringBuilder.Append(Definitions.Num() > 2 ? ", " : " ");
			if (DefinitionIndex + 1 == Definitions.Num())
			{
				StringBuilder.Append(Conjunction);
			}
		}
		StringBuilder.Append(GetQualifiedName(*Definitions[DefinitionIndex].Get()));
	}
	return StringBuilder.MoveToString();
}

// As ResolveIdentifierToDefinitions (LSA:12951-13187): the node of Identifier, which means FoundDefinitions, one or more.
// Where it means several functions and is called no node is made: OutNode is -1 and OutOverloaded has them, for the call
// to choose one. OutOverloaded is null of an identifier that is the callee of no call. False if not handled.
static bool ResolveIdentifierToDefinitions(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const TArray<TQueryHandle<FDefinition>>& FoundDefinitions,
	int32 ContextNode, const FExprCtx& ExprCtx, int32& OutNode, FOverloadedCallee* OutOverloaded)
{
	IQueryContext& Context = Analysis.Context;

	check(FoundDefinitions.Num() > 0);
	if (FoundDefinitions.Num() == 1)
	{
		// TODO: the context a `using` of an instance gives the definition (SResolvedDefinition::_Context, LSA:13172-13184):
		// scopes of locals
		return ResolveIdentifierToDefinition(Analysis, Identifier, FoundDefinitions[0], ContextNode, ExprCtx, OutNode);
	}
	if (Identifier.bAllowUnrestrictedAccess)
	{
		// TODO: an identifier the desugarer made, as of one definition
		return false;
	}

	TArray<TQueryHandle<FDefinition>> Definitions = FoundDefinitions;
	TArray<EDefinitionKind> Kinds;
	for (const TQueryHandle<FDefinition>& Definition : Definitions)
	{
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!GetUseDefinitionKind(Analysis, Definition, Kind))
		{
			// TODO: a definition whose kind is not stated, as a `union`, and a type variable of a function (GetUseDefinitionKind)
			return false;
		}
		Kinds.Add(Kind);
	}
	if (!RemoveAliasesOfSameType(Analysis, Definitions, Kinds))
	{
		return false;
	}
	if (Definitions.Num() == 1)
	{
		return ResolveIdentifierToDefinition(Analysis, Identifier, Definitions[0], ContextNode, ExprCtx, OutNode);
	}

	// Handle overloaded functions
	TQueryHandle<FDefinition> TypeDefinition;
	int32 NumberOfTypeDefinitions = 0;
	bool bAreAllDefinitionsFunctions = true; // Small lie, one type is ok
	for (int32 Index = 0; Index < Definitions.Num(); ++Index)
	{
		if (IsTypeKind(Kinds[Index]))
		{
			// If multiple types with the same name is defined, then we keep the first
			if (TypeDefinition.Identity.IsZero())
			{
				TypeDefinition = Definitions[Index];
			}
			++NumberOfTypeDefinitions;
		}
		else if (Kinds[Index] != EDefinitionKind::Function)
		{
			bAreAllDefinitionsFunctions = false;
		}
	}

	const uLang::CUTF8String& Name = Identifier.Name;
	if (NumberOfTypeDefinitions > 1)
	{
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousIdentifier,
			uLang::CUTF8String(NumberOfTypeDefinitions == Definitions.Num() ? "Identifier %s could be one of many types: %s" : "Identifier %s could be either type or function: %s",
				Name.AsCString(), FormatDefinitionPairs(Definitions, "or ").AsCString()));
		OutNode = AddIdentifierError(Analysis, Identifier);
		return true;
	}

	if (!bAreAllDefinitionsFunctions)
	{
		// Is there some ambiguity?
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousIdentifier,
			uLang::CUTF8String("Ambiguous identifier; could be %s", FormatDefinitionPairs(Definitions, "or ").AsCString()));

		// If only one isn't a module, use that one
		int32 PreferredDefinition = INDEX_NONE;
		int32 NonModule = 0;
		for (int32 Index = 0; Index < Definitions.Num() && NonModule < 2; ++Index)
		{
			if (Kinds[Index] != EDefinitionKind::Module)
			{
				++NonModule;
				PreferredDefinition = Index;
			}
		}
		if (NonModule == 1)
		{
			return ResolveIdentifierToDefinition(Analysis, Identifier, Definitions[PreferredDefinition], ContextNode, ExprCtx, OutNode);
		}
		OutNode = AddIdentifierError(Analysis, Identifier);
		return true;
	}

	if (!TypeDefinition.Identity.IsZero()
		&& (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsType || ExprCtx.ResultContext == EResultContext::ResultIsCalledAsMacro
			|| ExprCtx.ResultContext == EResultContext::ResultIsUsedAsQualifier))
	{
		// TODO: a type among functions that is used as a type, which means the type, and ErrSemantic_AmbiguousIdentifier,
		// "The type .. is ambiguous with the following functions", where a function is accessible (LSA:13007-13045):
		// with the first root whose context is one of the three
		return false;
	}

	// Even if the result is unused, we should still raise a semantic analysis error
	if (ExprCtx.ResultContext != EResultContext::ResultIsCalled && ExprCtx.ResultContext != EResultContext::ResultIsCalledAsMacro && !ExprCtx.bAllowNonInvokedReferenceToOverloadedFunction)
	{
		// Only allow overloaded functions in contexts that immediately call them
		if (ExprCtx.ResultContext == EResultContext::ResultIsIgnored)
		{
			// Result isn't used, return the first one
			return ResolveIdentifierToDefinition(Analysis, Identifier, Definitions[0], ContextNode, ExprCtx, OutNode);
		}
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			uLang::CUTF8String("Referencing an overloaded function without immediately calling it is not yet implemented; %s", FormatDefinitionPairs(Definitions, "or ").AsCString()));
		OutNode = AddIdentifierError(Analysis, Identifier);
		return true;
	}

	if (OutOverloaded == nullptr)
	{
		// TODO: the overloaded function identifier that is the callee of no call: the name of a macro, and a function an
		// attribute takes that is not called (bAllowNonInvokedReferenceToOverloadedFunction): with macro calls and attributes
		return false;
	}

	// A context that is a reference is read (LSA:13088-13091).
	// The identifier has no attribute (LSA:13102-13132): AnalyzeIdentifier is not handled of one that has.
	OutOverloaded->Identifier = Identifier;
	OutOverloaded->FunctionOverloads.Reset();
	for (int32 Index = 0; Index < Definitions.Num(); ++Index)
	{
		if (Kinds[Index] == EDefinitionKind::Function)
		{
			OutOverloaded->FunctionOverloads.Add(Definitions[Index]);
		}
	}
	OutOverloaded->TypeOverload = TypeDefinition;
	OutOverloaded->Context = ContextNode == -1 ? -1 : DecayReference(Analysis, ContextNode);
	OutNode = -1;
	return true;
}

// The node of what Lookup found for Identifier: as the end of AnalyzeIdentifier (LSA:14960-15116). Definitions: what
// GetFoundDefinitions gives of Lookup. OutOverloaded: as ResolveIdentifierToDefinitions takes it. False if not handled.
static bool ResolveLookup(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const FIdentifierLookup& Lookup,
	const TArray<TQueryHandle<FDefinition>>& Definitions, int32 ContextNode, const FExprCtx& ExprCtx, int32& OutNode, FOverloadedCallee* OutOverloaded)
{
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		// TODO: a qualifier or a context that is not handled, and a name used where the lookup from the scope is not handled
		// (LookupIdentifier): as a name a class overrides with a link that is not handled, or an extension method found from
		// inside a class
		return false;
	}

	if (!Definitions.IsEmpty())
	{
		return ResolveIdentifierToDefinitions(Analysis, Identifier, Definitions, ContextNode, ExprCtx, OutNode, OutOverloaded);
	}

	switch (Lookup.Resolved.Kind)
	{
	case EResolvedKind::Nothing:
		// TODO: ErrSemantic_UnknownIdentifier with its hints, "Unknown identifier" and "Unknown member", and the error of a
		// qualifier that is one (CreateGlitchForMissingUsing, LSA:14690-14696, 14960-15020): with the hint of a missing `using`
		return false;
	case EResolvedKind::NotAccessible:
		// TODO: ErrSemantic_Inaccessible, "All references to .. are inaccessible", which prints the scope (LSA:15059-15071)
		return false;
	case EResolvedKind::Definition:
	case EResolvedKind::MoreThanOne:
	case EResolvedKind::AccessNotHandled:
	default:
		return false;
	}
}

// As the lookup of AnalyzeIdentifier and what it makes of what is found (LSA:14918-15116), of Identifier, a name with no
// context. Lookup: of the name from the scope of the root. LocalQualifier: the qualifier a local of the name is found with,
// none or `(local:)`; null of a name with any other qualifier, which no local has. QualifierNode: the qualifier as it is
// written, null of none. OutOverloaded: as ResolveIdentifierToDefinitions takes it. False if not handled.
static bool ResolveName(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const VerseInc::CExpressionBase* QualifierNode, const FQualifier* LocalQualifier,
	const FIdentifierLookup& Lookup, const FExprCtx& ExprCtx, int32& OutNode, FOverloadedCallee* OutOverloaded)
{
	IQueryContext& Context = Analysis.Context;
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		// Not handled: ResolveLookup has the TODO
		return false;
	}

	// As ResolveDefinition with the qualifier, the extension methods found from inside a class, and
	// FilterByPackageVisibility (LSA:14918-14958): the locals of the root, which no scope of a lookup has, are found first
	TArray<TQueryHandle<FDefinition>> Definitions;
	if (LocalQualifier != nullptr && !Analysis.Tree.FindVisibleLocals(Analysis.CurrentScope, Identifier.Name.ToStringView()).IsEmpty())
	{
		if (!GetDefinitionsWithLocals(Analysis, Identifier, *LocalQualifier, Definitions))
		{
			return false;
		}
	}
	else
	{
		Definitions = GetFoundDefinitions(Lookup);
	}

	for (const TQueryHandle<FDefinition>& Definition : Definitions)
	{
		if (!AnalyzeInstanceMemberUse(Analysis, Identifier, Definition, ExprCtx))
		{
			return false;
		}
	}
	if (QualifierNode != nullptr && Definitions.Num() == 1 && Definitions[0] == Analysis.Function)
	{
		// As DetectFunctionOverrideQualifierWarnings (LSA:14193-14238, 15106-15113), of a function that names itself with a
		// qualifier: nothing unless the qualifier is a class, a struct or an interface (each a CClass) that is not Self
		const FAnalyzedQualifier Qualifier = AnalyzeQualifier(Context, Analysis.Scope, *QualifierNode);
		if (Qualifier.Kind != EIdentifierLookupKind::Scope || Qualifier.Qualifier.Type == FQualifier::EType::LogicalScope)
		{
			// TODO: the function of a parametric type as the qualifier, which stands for its class (LogicalScopeToNominalType,
			// LSA:21063-21083): with the instances of parametric classes
			return false;
		}
		if (Qualifier.Qualifier.Type == FQualifier::EType::NominalType && !(Qualifier.Qualifier.Definition == Analysis.Self))
		{
			const FDefinition& QualifierDefinition = *Qualifier.Qualifier.Definition.Get();
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (IsSourceMember(QualifierDefinition) && GetClassMacroCall(Context, QualifierDefinition, ClassKind) != nullptr)
			{
				// TODO: WarnSemantic_ScopeQualifierShouldBeSuper where the qualifier is the class of the definition the
				// function overrides, WarnSemantic_ScopeQualifierBeyondSuper of any other class: with the warnings of a use
				return false;
			}
		}
	}
	return ResolveLookup(Analysis, Identifier, Lookup, Definitions, -1, ExprCtx, OutNode, OutOverloaded);
}

// Whether Node is the identifier Word, with whatever is on it
static bool IsIdentifierNamed(const uLang::CUTF8String& Word, const VerseInc::CExpressionBase& Node)
{
	return Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && Word.ToStringView() == static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText();
}

// Whether ValidateBuiltInQualifier reports nothing of Qualifier, a `(super:)` (LSA:14244-14274): it has no qualifier and
// no context of its own
static bool IsBuiltInQualifierPlain(const VerseInc::CExpressionBase& Qualifier)
{
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Qualifier);
	return !Identifier.Qualifier() && !Identifier.Context();
}

// As GetQualifierNominalType and IsOkQualifier of Qualifier, the qualifier of a name whose context is of the class
// ContextClass (LSA:14550-14553, 21044-21132): whether it is a module, or the class or a class it inherits from.
// OutQualifierType: the type the qualifier names, where it is not. False if not handled.
static bool IsOkContextQualifier(FExpressionAnalysis& Analysis, const FQualifier& Qualifier, const FClassType& ContextClass, bool& bOutOk, TQueryHandle<FType>& OutQualifierType)
{
	IQueryContext& Context = Analysis.Context;
	bOutOk = true;
	if (Qualifier.Type != FQualifier::EType::NominalType)
	{
		// TODO: the function of a parametric type as the qualifier, which stands for its class (LogicalScopeToNominalType,
		// LSA:21063-21083): with the first form that has one
		return false;
	}
	const FDefinition& QualifierDefinition = *Qualifier.Definition.Get();
	if (IsModule(QualifierDefinition))
	{
		return true;
	}
	if (ContextClass.Definition.Declaration.IsNullOrEmpty() || !IsSourceMember(QualifierDefinition))
	{
		// TODO: a built-in class, each an attribute class, as the context or as the qualifier
		return false;
	}

	// As IsQualifierValidForClass: the class, or one up its super classes and super interfaces, of whatever version
	switch (IsSubtypeOf(Context, Analysis.Project, ContextClass.Definition.Declaration, Qualifier.Definition))
	{
	case ESubtype::Yes:
		return true;
	case ESubtype::No:
		break;
	case ESubtype::NotHandled:
	default:
		return false;
	}

	const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Analysis.Project, Qualifier.Definition).Get();
	if (Declared.Kind != ETypeExpressionKind::IsType)
	{
		// TODO: a qualifier whose type is not handled (DeclaredTypeQuery)
		return false;
	}
	bOutOk = false;
	OutQualifierType = Declared.PositiveType;
	return true;
}

// As Constrain of the type of the context of a name to the scope of each definition the name means there (LSA:14618-14659),
// whose answer is not read. ContextClassType: the class the context is of. A type with no flow type in it is constrained
// by nothing. False if not handled.
static bool ConstrainContextToMemberScopes(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& ContextResultType, const TQueryHandle<FType>& ContextClassType,
	const TArray<TQueryHandle<FDefinition>>& Definitions)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	const TQueryHandle<FType> ReplacedType = ReplaceFlowTypes(Relation, ContextResultType);
	if (ReplacedType == ContextResultType)
	{
		return true;
	}
	if (ReplacedType.IsNullOrEmpty() || GetNormalType(Analysis, ContextResultType).Get()->Kind == ETypeKind::Reference)
	{
		// TODO: a `var` whose type has a flow type: the scope of the member of its negative value type (LSA:14626-14645)
		return false;
	}
	for (const TQueryHandle<FDefinition>& Definition : Definitions)
	{
		TQueryHandle<FType> NegativeScopeType;
		if (!GetNegativeMemberScopeType(Relation, ContextClassType, Definition, NegativeScopeType)
			|| Constrain(Relation, ContextResultType, NegativeScopeType) == ESubtype::NotHandled)
		{
			return false;
		}
	}
	return true;
}

// As the context branch of AnalyzeIdentifier (LSA:14510-14697): `Context.Name`
static bool AnalyzeDottedIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs,
	int32& OutNode, FOverloadedCallee* OutOverloaded)
{
	IQueryContext& Context = Analysis.Context;
	const FIdentifierWords& Words = *Context.GetQueryData<FIdentifierWords>();
	FAnalyzedExpression& Tree = Analysis.Tree;
	const uLang::CUTF8String Name(Identifier._Symbol.GetText());

	// The qualifier is analyzed before the context (LSA:14452-14487)
	const bool bSuperQualified = Identifier.Qualifier() && IsIdentifierNamed(Words.Super, *Identifier.Qualifier());
	FQualifier Qualifier;
	if (bSuperQualified)
	{
		if (!IsBuiltInQualifierPlain(*Identifier.Qualifier()))
		{
			// TODO: ErrSemantic_InvalidQualifierCombination of a `(super:)` with a qualifier or a context
			// (ValidateBuiltInQualifier, LSA:14244-14274): with the glitches of a qualifier
			return false;
		}
	}
	else if (Identifier.Qualifier())
	{
		if (IsLocalQualifier(Context, Analysis.Scope, *Identifier.Qualifier()) || NamesVisibleLocal(Analysis, *Identifier.Qualifier())
			|| !RequireUsableNames(MakeDefinitionUse(Analysis), *Identifier.Qualifier()))
		{
			// TODO: `(local:)` on a name with a context, which no member has, and a qualifier that names a local, which the
			// legacy analyzer analyzes as an expression (LSA:14470-14486): with the qualifier as a node of the tree
			return false;
		}
		const FAnalyzedQualifier Analyzed = AnalyzeQualifier(Context, Analysis.Scope, *Identifier.Qualifier());
		if (Analyzed.Kind != EIdentifierLookupKind::Scope || Analyzed.Qualifier.IsUnspecified() || Analyzed.Qualifier.IsLocal())
		{
			// TODO: a qualifier that is not handled, and one that is an error, which makes the identifier one with no
			// context analyzed (LSA:14473-14476): with the glitches of a qualifier
			return false;
		}
		Qualifier = Analyzed.Qualifier;
	}

	// Analyze the context subexpression: a use as any other, whose result is dotted
	int32 ContextNode = -1;
	if (!AnalyzeExpression(Analysis, *Identifier.Context(), ExprCtx.WithResultIsDotted().WithInReferenceableContext(), ContextNode))
	{
		return false;
	}

	const VerseInc::EAstNodeType ContextNodeType = Tree.Nodes[ContextNode].GetNodeType();
	if (ContextNodeType == VerseInc::EAstNodeType::Identifier_Module || ContextNodeType == VerseInc::EAstNodeType::Identifier_ModuleAlias
		|| ContextNodeType == VerseInc::EAstNodeType::Identifier_Enum)
	{
		if (Identifier.Qualifier())
		{
			// TODO: a qualifier on a member of a module or of an enumeration, which a module is, or which the type of the
			// context has to be below (LSA:14543-14559): with the first form that has one
			return false;
		}
		if (ExprCtx.ResultContext == EResultContext::ResultIsCalled && !FoundNothing(LookupName(Context, Analysis.Scope, MakeExtensionFieldOpName(Identifier._Symbol.GetText()))))
		{
			// TODO: a name with a context that is called also means the extension methods of the name that the scope finds
			// (LSA:14660-14664): extension methods
			return false;
		}

		// The members of the module, the enumerators of the enumeration: what the context is alone has the name, with the
		// filter of those that are not accessible (LSA:14600-14640). Constrain of the context's type to the scope of the
		// member (LSA:14652) changes neither type: both are types of definitions.
		const FIdentifierLookup Lookup = LookupIdentifier(Context, Analysis.Scope, Identifier);
		return ResolveLookup(Analysis, MakeIdentifierUse(Identifier, ExprArgs), Lookup, GetFoundDefinitions(Lookup), ContextNode, ExprCtx, OutNode, OutOverloaded);
	}

	// Punch through reference for this analysis. An error has the unknown type, which has no member.
	const TQueryHandle<FType> ContextResultType = Tree.Nodes[ContextNode].ResultType;
	const TQueryHandle<FType> ContextNormalType = ContextResultType.IsNullOrEmpty() ? TQueryHandle<FType>() : GetNormalType(Analysis, ContextResultType);
	const TQueryHandle<FType> ContextNormalValueType = GetContextValueType(Analysis, ContextNode);
	const ETypeKind ContextKind = ContextNormalValueType.IsNullOrEmpty() ? ETypeKind::Unknown : ContextNormalValueType.Get()->Kind;

	// As the CExprError of the unknown type that has the context (LSA:14694-14696)
	const auto MakeError = [&]()
	{
		OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, Identifier), true, TQueryHandle<FType>(), MakeArrayView(&ContextNode, 1));
		return true;
	};

	if (ContextKind == ETypeKind::Module)
	{
		// TODO: a module that is no identifier of one (CModule::FindInstanceMember): with the first form that has one
		return false;
	}
	if (ContextKind == ETypeKind::TypeType)
	{
		// As CTypeType::FindInstanceMember (SemanticTypes.h:404-412): a type has the type members of its positive type,
		// which an enumeration and a union have alone (CNormalType::FindTypeMember)
		const TQueryHandle<FType>& PositiveType = ContextNormalValueType.Get()->As<FTypeType>()->PositiveType;
		const ETypeKind PositiveKind = PositiveType.IsNullOrEmpty() ? ETypeKind::Unknown : GetNormalType(Analysis, PositiveType).Get()->Kind;
		if (PositiveKind == ETypeKind::Unknown || PositiveKind == ETypeKind::Enumeration || PositiveKind == ETypeKind::Union || PositiveKind == ETypeKind::Variable)
		{
			// TODO: the enumerators of an enumeration that is no identifier of one, as a type alias of it, and the variants of
			// a union (CEnumeration::FindTypeMember, CUnion::FindTypeMember): with the first form that has one
			return false;
		}
	}
	if (ContextKind == ETypeKind::Pointer || ContextKind == ETypeKind::Reference)
	{
		// No context has one: a `var` is in its reference, and the reference of a reference is none
		return false;
	}
	if ((ContextKind == ETypeKind::Array || ContextKind == ETypeKind::Map) && Name == Words.Length)
	{
		// TODO: `.Length` of an array and of a map that is not weak, a call of `operator'array.Length'` or
		// `operator'map.Length'` of the Verse module (LSA:14565-14594): extension methods
		return false;
	}

	if (bSuperQualified)
	{
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier,
			uLang::CUTF8String("Qualifier (%s:) cannot be used when an identifier already has a context.", Words.Super.AsCString()));
		return MakeError();
	}

	const FClassType* ContextClass = ContextKind == ETypeKind::Class ? ContextNormalValueType.Get()->As<FClassType>() : nullptr;
	if (!Qualifier.IsUnspecified())
	{
		if (ContextClass == nullptr)
		{
			// TODO: a qualifier on a member of a value that is no class: a module, or else a type the context's is to be a
			// subtype of (IsOkQualifier, LSA:21128-21131): with the first form that has one
			return false;
		}
		bool bOk = true;
		TQueryHandle<FType> QualifierType;
		if (!IsOkContextQualifier(Analysis, Qualifier, *ContextClass, bOk, QualifierType))
		{
			return false;
		}
		if (!bOk)
		{
			const TQueryHandle<FType> PrintedContextType = GetPrintedType(Analysis, ContextResultType);
			if (PrintedContextType.IsNullOrEmpty() || IsCodeNotHandled(QualifierType))
			{
				return false;
			}
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier,
				uLang::CUTF8String("`%s` is not a subtype of qualifier `%s`.", AsCode(Context, *PrintedContextType.Get()).AsCString(), AsCode(Context, *GetNormalType(QualifierType).Get()).AsCString()));
			return MakeError();
		}
	}

	// As FindInstanceMember of the type (LSA:14597-14601): a class, an interface or a struct has what its scope has of
	// the name, its own and what it inherits, by the override links (CClass::FindInstanceMember,
	// LegacySemanticClass.cpp:667-720). Of an instance of a parametric class the definitions are the class's, and the
	// type of each has the instance's arguments. A type of any other kind has no member (CNormalType::FindInstanceMember).
	const bool bResultIsCalled = ExprCtx.ResultContext == EResultContext::ResultIsCalled;
	const uLang::CUTF8String ExtensionName = MakeExtensionFieldOpName(Identifier._Symbol.GetText());
	TArray<TQueryHandle<FDefinition>> Definitions;
	if (ContextClass != nullptr)
	{
		const TQueryHandle<FDefinition>& Class = ContextClass->Definition.Declaration;
		if (Class.IsNullOrEmpty() || GetClassOverrideLookupKind(Context, Analysis.Project, Class, Name) != EIdentifierLookupKind::Scope)
		{
			// TODO: the members of a built-in class, each an attribute class, and a name the class has through a super
			// type list, a member or an override link that is not handled (GetClassOverrideLookupKind)
			return false;
		}
		const TQueryHandle<FScope> ClassScope = Context.Execute(ScopeQuery, MakeClassScopeKey(Class));
		Definitions = Context.Execute(ScopeDefinitionsQuery, ClassScope, Name, Qualifier, Analysis.Scope.Get()->Package).Get()->Definitions;
		if (Definitions.IsEmpty() && Name.ToStringView().StartsWith(Words.PropertyHookPrefix.ToStringView()))
		{
			// TODO: the function the legacy analyzer makes in a class that implements `property_changed_interface` for a
			// `var` an attribute names the hook of (TrySynthesizePropertyChangedInterfaceVarOnChangeHooks, LSA:6031-6115),
			// which no query has as a member
			return false;
		}

		// Of two or more those that are not accessible are dropped, unless none is accessible. The legacy analyzer does so
		// from its Deferred_ValidateAttributes task on (LSA:14602-14617): this is what it does of a use at the end.
		EAccessNotHandled AccessNotHandled = EAccessNotHandled::None;
		if (!Identifier._bAllowUnrestrictedAccess && !FilterMemberDefinitions(Context, Analysis.Scope, Definitions, AccessNotHandled))
		{
			return false;
		}

		if (!ConstrainContextToMemberScopes(Analysis, ContextResultType, ContextNormalValueType, Definitions))
		{
			return false;
		}
	}

	if (bResultIsCalled)
	{
		if (!FoundNothing(LookupName(Context, Analysis.Scope, ExtensionName)))
		{
			// TODO: a name with a context that is called also means the extension methods of the name that the scope finds
			// (LSA:14660-14664): extension methods
			return false;
		}
		FilterByPackageVisibility(Context, Analysis.Scope, Definitions);
	}

	if (!Definitions.IsEmpty())
	{
		return ResolveIdentifierToDefinitions(Analysis, MakeIdentifierUse(Identifier, ExprArgs), Definitions, ContextNode, ExprCtx, OutNode, OutOverloaded);
	}

	if (!ContextNormalValueType.IsNullOrEmpty() && !IsUnknownType(Analysis, ContextNormalValueType))
	{
		if (bResultIsCalled)
		{
			for (const TQueryHandle<FModuleMembers>& ModuleMembers : GetProjectModuleMembers(Context, Analysis.Project))
			{
				if (FindMember(*ModuleMembers.Get(), ExtensionName) != nullptr)
				{
					// TODO: the hint of an extension method of the name in a module the scope does not use
					// (CreateGlitchForMissingUsing, LSA:14667-14691): with the hint of a missing `using`
					return false;
				}
			}
		}
		const TQueryHandle<FType> PrintedContextType = GetPrintedType(Analysis, ContextNormalType);
		if (PrintedContextType.IsNullOrEmpty())
		{
			// TODO: the code of a type that is not handled (IsCodeNotHandled), as of a class that is the context
			return false;
		}
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier,
			uLang::CUTF8String("Unknown member `%s` in `%s`.%s", Name.AsCString(), AsCode(Context, *PrintedContextType.Get()).AsCString(), CreateContextString(Analysis).AsCString()));
	}
	return MakeError();
}

// As the lookup of AnalyzeIdentifier of `(super:)Name`, a name with no context (LSA:14452-14460, 14923-14944, 15081-15116):
// the function being defined, of which the Function case makes the function it overrides
static bool AnalyzeSuperQualifiedIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs,
	int32& OutNode, FOverloadedCallee* OutOverloaded)
{
	IQueryContext& Context = Analysis.Context;
	if (!IsBuiltInQualifierPlain(*Identifier.Qualifier()))
	{
		// TODO: ErrSemantic_InvalidQualifierCombination of a `(super:)` with a qualifier or a context
		// (ValidateBuiltInQualifier, LSA:14244-14274): with the glitches of a qualifier
		return false;
	}

	const auto MakeError = [&](const char* Message)
	{
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier, Message);
		OutNode = AddError(Analysis, Identifier);
		return true;
	};

	if (Analysis.Function.Identity.IsZero() || !(Analysis.Function.Get()->Name.ToStringView() == Identifier._Symbol.GetText()))
	{
		return MakeError("Only possible to use (super:) on the same function as being defined.");
	}
	TQueryHandle<FDefinition> Overridden;
	switch (GetOverriddenDefinition(Context, Analysis.Project, Analysis.Function, Overridden))
	{
	case EOverrideLinkKind::Overrides:
		break;
	case EOverrideLinkKind::None:
		return MakeError("Only possible to use (super:) on overridden function.");
	case EOverrideLinkKind::NotHandled:
	default:
		// TODO: a link that is not handled (OverrideLinksQuery)
		return false;
	}

	const FDefinition& OverriddenFunction = *Overridden.Get();
	bool bHasImplementation = false;
	if (!IsSourceMember(OverriddenFunction) || OverriddenFunction.Kind != EDeclarationKind::Function
		|| !HasImplementation(Context, Analysis.Project, *Context.Execute(BuiltInTableQuery).Get(), Overridden, bHasImplementation))
	{
		return false;
	}
	if (!bHasImplementation)
	{
		return MakeError("Not possible to use (super:) when overriding function has no implementation.");
	}

	FIdentifierUse Use = MakeIdentifierUse(Identifier, ExprArgs);
	Use.bSuperQualified = true;
	if (!AnalyzeInstanceMemberUse(Analysis, Use, Analysis.Function, ExprCtx))
	{
		return false;
	}
	TArray<TQueryHandle<FDefinition>> Definitions;
	Definitions.Add(Analysis.Function);
	return ResolveIdentifierToDefinitions(Analysis, Use, Definitions, -1, ExprCtx, OutNode, OutOverloaded);
}

// As AnalyzeIdentifier (LSA:14433-15116). OutOverloaded: as ResolveIdentifierToDefinitions takes it.
static bool AnalyzeIdentifierImpl(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs,
	int32& OutNode, FOverloadedCallee* OutOverloaded)
{
	IQueryContext& Context = Analysis.Context;
	const FIdentifierWords& Words = *Context.GetQueryData<FIdentifierWords>();
	FAnalyzedExpression& Tree = Analysis.Tree;

	const VerseLegacy::Verse::Vst::Node* VstNode = Identifier.GetMappedVstNode().Get();
	if (VstNode == nullptr || !VstNode->IsA<VerseLegacy::Verse::Vst::Identifier>())
	{
		// TODO: an identifier the desugarer made, whose glitches are on the nearest node around it that has a mapping
		// (FindMappedVstNode, LSA:14438-14440): with calls
		return false;
	}

	// As the first branch (LSA:14442-14450), before the context, the qualifier and the attributes are looked at
	if (!Identifier._bAllowReservedOperators && IsReservedOperatorSymbol(*Context.GetQueryData<FOperatorNames>(), Identifier._Symbol.GetText()))
	{
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_ReservedOperatorName,
			uLang::CUTF8String("The operator name %s is reserved for future use.", uLang::CUTF8String(Identifier._Symbol.GetText()).AsCString()));
		OutNode = AddError(Analysis, Identifier);
		return true;
	}
	if (Identifier.HasAttributes())
	{
		// TODO: the glitch of an attribute on an identifier that is no macro and no function (MaybeAppendAttributesNotAllowedError)
		return false;
	}

	if (Identifier.Context())
	{
		return AnalyzeDottedIdentifier(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, OutOverloaded);
	}

	const auto IsName = [](const uLang::CUTF8String& Word, const VerseInc::CExpressionBase& Node) { return IsIdentifierNamed(Word, Node); };
	const auto IsNotHandledName = [&Words, &IsName](const VerseInc::CExpressionBase& Node)
	{
		return Words.NotHandled.ContainsByPredicate([&IsName, &Node](const uLang::CUTF8String& Word) { return IsName(Word, Node); });
	};

	const bool bSuperQualified = Identifier.Qualifier() && IsName(Words.Super, *Identifier.Qualifier());
	if (IsNotHandledName(Identifier) || IsName(Words.Local, Identifier) || (Identifier.Qualifier() && !bSuperQualified && IsNotHandledName(*Identifier.Qualifier())))
	{
		// TODO: an innate macro that is not called as one, ErrSemantic_Unimplemented (LSA:14698-14735): with macro calls.
		// `super` (LSA:14843-14890): the super class as a value. `local` where it is no qualifier,
		// ErrSemantic_LocalMustBeUsedAsQualifier or ErrSemantic_InvalidQualifier (LSA:14895-14915).
		return false;
	}

	const bool bTrue = IsName(Words.True, Identifier);
	if ((bTrue || IsName(Words.False, Identifier)) && ExprCtx.ResultContext != EResultContext::ResultIsUsedAsType)
	{
		// As the `true` and `false` cases (LSA:14742-14803)
		if (Identifier.Qualifier())
		{
			// TODO: ErrSemantic_Unsupported, "Qualifier (..:) cannot be used on 'true'", which prints the qualifier, or the
			// error of a qualifier that is one (LSA:14470-14475, 14751-14760)
			return false;
		}

		const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Identifier);
		const TQueryHandle<FType>& RequiredType = ExprCtx.RequiredType;
		const ETypeKind RequiredKind = RequiredType.IsNullOrEmpty() ? ETypeKind::Unknown : GetNormalType(Analysis, RequiredType).Get()->Kind;
		if (!bTrue && RequiredKind == ETypeKind::Option)
		{
			// The empty option: no operand
			const TQueryHandle<FType> OptionType = Context.Execute(OptionTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False));
			OutNode = Tree.AddMakeOption(Source, true, OptionType, -1);
		}
		else if (RequiredKind == ETypeKind::TypeType)
		{
			// The type `true` or `false`: the built-in alias, with the type type CTypeAlias::GetTypeType gives it, which has no
			// constraints
			const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
			const TQueryHandle<FBuiltInDefinition>& Alias = bTrue ? Table.TrueAlias : Table.FalseAlias;
			const TQueryHandle<FType> AliasType = Alias.Get()->AliasType;
			FAnalyzedIdentifier Node;
			Node.Definition = FindLookupDefinition(Table, Alias);
			OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_TypeAlias, Source, true,
				Context.Execute(TypeTypeQuery, AliasType, AliasType, Verse::ETypeConstraintFlags::None), Node);
		}
		else
		{
			// As CExprLogic: `true` is of `logic`, `false` of the type `true` (LegacyExpression.cpp:140-143)
			OutNode = Tree.AddLogic(Source, true, Context.Execute(GlobalTypeQuery, bTrue ? ETypeKind::Logic : ETypeKind::True), FAnalyzedLogic{bTrue});
		}
		return true;
	}

	if (IsName(Words.Self, Identifier))
	{
		// As the `Self` case (LSA:14804-14842)
		if (Identifier.Qualifier())
		{
			// TODO: ErrSemantic_Unsupported, "Qualifier (..:) cannot be used on 'Self'", which prints the qualifier, or the
			// error of a qualifier that is one (LSA:14470-14475, 14815-14819)
			return false;
		}
		if (Analysis.Self.Identity.IsZero())
		{
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedIdentifier, "`Self` may only be used in an instance scope.");
			OutNode = AddError(Analysis, Identifier);
			return true;
		}
		if (IsInInstanceMemberInitializer(Analysis))
		{
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`Self` in an instance variable initializer is not yet implemented.");
		}

		// The type is the class (CExprSelf::CExprSelf)
		const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Analysis.Project, Analysis.Self).Get();
		if (Declared.Kind != ETypeExpressionKind::IsType || GetNormalType(Declared.PositiveType).Get()->Kind != ETypeKind::Class)
		{
			// TODO: the class of a parametric type, which is no definition, and a class that is not handled (DeclaredTypeQuery)
			return false;
		}
		OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Self, GetSourceId(Analysis, Identifier), true, Declared.PositiveType);
		return true;
	}

	if (bSuperQualified)
	{
		return AnalyzeSuperQualifiedIdentifier(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, OutOverloaded);
	}

	// The qualifier is analyzed by the lookup, and is no node of the tree
	const bool bLocalQualifier = Identifier.Qualifier() && IsLocalQualifier(Context, Analysis.Scope, *Identifier.Qualifier());
	if (bLocalQualifier)
	{
		// As the `local` case of the qualifier (LSA:14895-14916), which is a CExprLocal where a function is being analyzed or
		// the scope is a function's or a control scope
		if (!IsControlScope(Analysis) && AnalyzeQualifier(Context, Analysis.Scope, *Identifier.Qualifier()).Qualifier.IsUnspecified())
		{
			// TODO: ErrSemantic_InvalidQualifier, "You can only use (local:) in a function.", on the qualifier, and the
			// identifier an error (LSA:14899-14905, 14473-14476): with the glitches of a qualifier
			return false;
		}
	}
	else if (Identifier.Qualifier())
	{
		if (NamesVisibleLocal(Analysis, *Identifier.Qualifier()))
		{
			// TODO: a qualifier that names a local, which the legacy analyzer analyzes as an expression (LSA:14470-14476): with
			// the qualifier as a node of the tree
			return false;
		}
		if (!RequireUsableNames(MakeDefinitionUse(Analysis), *Identifier.Qualifier()))
		{
			return false;
		}
	}

	// The one way a query resolves a use. `(local:)X` is looked up in the scopes of the functions around alone
	// (CScope::ResolveDefinition), and a name with any other qualifier means no local: a local is of a control scope, whose
	// qualifier is `(local:)` (CLogicalScope::AsQualifier).
	const FQualifier LocalQualifier = bLocalQualifier ? FQualifier::Local() : FQualifier();
	const uLang::CUTF8String Name(Identifier._Symbol.GetText());
	const FIdentifierLookup Lookup = bLocalQualifier ? LookupName(Context, Analysis.Scope, Name, LocalQualifier) : LookupIdentifier(Context, Analysis.Scope, Identifier);
	return ResolveName(Analysis, MakeIdentifierUse(Identifier, ExprArgs), Identifier.Qualifier().Get(), bLocalQualifier || !Identifier.Qualifier() ? &LocalQualifier : nullptr, Lookup, ExprCtx,
		OutNode, OutOverloaded);
}

bool AnalyzeIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode)
{
	return AnalyzeIdentifierImpl(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, nullptr);
}

bool AnalyzeCalleeIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode,
	FOverloadedCallee& OutOverloaded)
{
	return AnalyzeIdentifierImpl(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, &OutOverloaded);
}

bool AnalyzeOperatorCallee(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Operator, const uLang::CUTF8String& Name, const FExprCtx& ExprCtx, int32& OutNode,
	FOverloadedCallee& OutOverloaded)
{
	// As AnalyzeIdentifier of the identifier the legacy analyzer makes of Name (LSA:17128, 17172, 17218): it has no mapping,
	// no qualifier, no context and no attribute, and a name the reserved operator check passes
	FIdentifierUse Use;
	Use.Name = Name;
	Use.MappedNode = &Operator;

	const FQualifier NoQualifier;
	return ResolveName(Analysis, Use, nullptr, &NoQualifier, LookupName(Analysis.Context, Analysis.Scope, Name), ExprCtx, OutNode, &OutOverloaded);
}

bool ResolveOverloadedIdentifier(FExpressionAnalysis& Analysis, const FOverloadedCallee& Overloaded, const VerseInc::CExpressionBase& Invocation, const TQueryHandle<FDefinition>& Function,
	const TQueryHandle<FFunctionType>& FunctionType, TConstArrayView<FInstantiatedTypeVariable> InstantiatedTypeVariables, int32& OutNode)
{
	// As DeferredRequireAccessible and ValidateDefinitionUseOrOverride of the function that is chosen (LSA:16187-16193),
	// which are reported on the call. Several definitions none of which is accessible are left to the choice only on the
	// right of a dot.
	if (!RequireUsable(MakeDefinitionUse(Analysis), Invocation, Function))
	{
		return false;
	}
	if (!IsNoConstructorFunction(Analysis, Function))
	{
		return false;
	}

	// ValidateInitializerSelfUse reports nothing: `InitializerSelf` is not instantiated (InstantiateFunction). A function
	// of a module or of a class is in no capture scope (MaybeAddCapture). The context is read already.
	FAnalyzedIdentifier Node;
	Node.Definition = Function;
	Node.Context = Overloaded.Context;
	OutNode = Analysis.Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Function, GetSourceId(Analysis, *Overloaded.Identifier.MappedNode), Overloaded.Identifier.bMapped, FunctionType, Node,
		InstantiatedTypeVariables);
	return true;
}
