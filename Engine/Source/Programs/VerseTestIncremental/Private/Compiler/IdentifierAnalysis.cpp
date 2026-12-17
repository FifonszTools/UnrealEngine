// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/CompatConstraintQueries.h"
#include "Compiler/ConcreteQueries.h"
#include "Compiler/DataAccessorQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/ExpressionAttributeAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/InitializerSelfAnalysis.h"
#include "Compiler/LocalFunctionAnalysis.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/PropertyHookAnalysis.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SeveralDefinitionsAnalysis.h"
#include "Compiler/SignatureRingAnalysis.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UnionQueries.h"
#include "Compiler/UnknownIdentifierAnalysis.h"
#include "Compiler/UsingAnalysis.h"
#include "Compiler/UsingQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/Count.h"
#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

// An identifier in value position, as AnalyzeIdentifier, ResolveIdentifierToDefinitions and ResolveIdentifierToDefinition
// of the legacy analyzer.
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp
// LST: Legacy/Semantics/LegacySemanticTypes.cpp

// The names AnalyzeIdentifier and what it calls take by name
struct FIdentifierWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// `true`, `false`, `Self`
	FOffsetString True;
	FOffsetString False;
	FOffsetString Self;

	// The names AnalyzeIdentifier takes before any lookup that are not analyzed yet, and as a qualifier `super`
	TOffsetArray<FOffsetString> NotHandled;

	// `local`, which is not analyzed as a name
	FOffsetString Local;

	// `super`, as the qualifier `(super:)`
	FOffsetString Super;

	// `Length`, the member of an array and of a map (_FieldNameLength)
	FOffsetString Length;

	// What the name of a function the legacy analyzer makes in a class starts with (TrySynthesizePropertyChangedInterfaceVarOnChangeHooks)
	FOffsetString PropertyHookPrefix;

	// `InitializerSelf`, the built-in function (_InitializerSelf)
	FOffsetString InitializerSelf;

	// The innate macros, by the upload version that has each
	FMacroWords MacroWords;

	// The module of the built-in functions, and the functions `.Length` of an array and of a map call
	FOffsetString VersePath;
	FOffsetString ArrayLengthOp;
	FOffsetString MapLengthOp;

	// `type`, an innate macro only where it is called as one
	FOffsetString Type;

	// The Verse version from which `local` is a qualifier
	uint32 LocalVersion = 0;

	// What the name of such a function ends with
	FOffsetString PropertyHookSuffix;

	// The module and the names of the classes of an editable field (CSemanticProgram::_editable, _editable_non_concrete)
	FOffsetString EditableModulePath;
	FOffsetString EditableClassName;
	FOffsetString EditableNonConcreteClassName;
};
NESS_REFLECT_STRUCT(, FIdentifierWords, void, True, False, Self, NotHandled, Local, Super, Length, PropertyHookPrefix, InitializerSelf, MacroWords, VersePath, ArrayLengthOp, MapLengthOp, Type, LocalVersion, PropertyHookSuffix,
	EditableModulePath, EditableClassName, EditableNonConcreteClassName);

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
	Words.PropertyHookSuffix = "_Changed";
	Words.InitializerSelf = "InitializerSelf";
	Words.MacroWords = MacroWords;
	Words.VersePath = MakeBuiltInModule().Path;
	Words.ArrayLengthOp = "operator'array.Length'";
	Words.MapLengthOp = "operator'map.Length'";
	Words.Type = Type;
	Words.LocalVersion = VerseLegacy::Verse::Version::LocalQualifiers;
	Words.EditableModulePath = "/Verse.org/Simulation";
	Words.EditableClassName = "editable";
	Words.EditableNonConcreteClassName = "editable_non_concrete";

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
	Use.bControlScope = IsInControlScopeKind(Analysis);
	for (const TQueryHandle<FDefinition>& DataMember : Analysis.DataMembers)
	{
		// A parameter whose default the root is, is among _Context._DataMembers alone (LSA:9570)
		if (!IsFunctionMember(*DataMember.Get()))
		{
			Use.EnclosingDefinitions.Add(DataMember);
		}
	}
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
// whether Data, which is no instance member, is of the logical scope of a definition the root is the value of, a module
// or the function of a parameter, and in another snippet, or not written before it (DefinitionOrdinalQuery).
static bool IsInitializedAfterRoot(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& DataHandle)
{
	const FDefinition& Data = *DataHandle.Get();
	const TQueryHandle<FModuleParts> Module = GetModule(Data);
	const TQueryHandle<FScope> Snippet = GetSnippetScope(Data.Scope);

	// And the data of a module whose value domain the class of the root is written in: the legacy analyzer is in it where it
	// comes to the class
	TArray<TQueryHandle<FDefinition>> DataMembers = Analysis.DataMembers;
	const TQueryHandle<FDefinition> Around = GetDataAroundScope(Analysis.Context, Analysis.Scope);
	if (!Around.Identity.IsZero())
	{
		DataMembers.Add(Around);
	}
	for (const TQueryHandle<FDefinition>& DataMemberHandle : DataMembers)
	{
		const FDefinition& DataMember = *DataMemberHandle.Get();
		if (IsLocal(DataMember) || DataMember.Scope.Get()->Kind == EScopeKind::Class || GetModule(DataMember) != Module)
		{
			// A local, which is of a control scope, an instance member, or of another logical scope
			continue;
		}
		if (Module.Identity.IsZero() && GetLogicalScope(DataMember.Scope) != GetLogicalScope(Data.Scope))
		{
			// Of no module: parameters of two functions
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

bool IsInitializerSelf(FExpressionAnalysis& Analysis, const FDefinition& Function)
{
	return IsBuiltIn(Function) && Function.BuiltIn.Get()->Kind == EDefinitionKind::Function
		&& Function.BuiltIn.Get()->Name == Analysis.Context.GetQueryData<FIdentifierWords>()->InitializerSelf;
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

// Where Identifier is written, as GetPosition
static int32 GetUsePosition(const FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier)
{
	return Identifier.Position != -1 ? Identifier.Position : GetPosition(Analysis, *Identifier.MappedNode);
}

// As ReplaceMapping(Identifier, TSRef<CExprError>::New()): the error that takes the place of Identifier, with the mapping it has
static int32 AddIdentifierError(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier)
{
	return Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, *Identifier.MappedNode), Identifier.bMapped, TQueryHandle<FType>());
}

// As TCachedIntrinsicDefinition<CClass>::Get of a class of the module of `editable`: the class or struct at that Verse path,
// null if the program has no definition there or one that is none (FindDefinitionByVersePath, LegacySemanticProgram.cpp:2387-2433).
// False if not handled.
static bool FindEditableClass(FExpressionAnalysis& Analysis, const uLang::CUTF8String& ClassName, TQueryHandle<FDefinition>& OutClass)
{
	IQueryContext& Context = Analysis.Context;
	OutClass = TQueryHandle<FDefinition>();
	const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Analysis.Project, VerseLegacy::EPackageRole::Source, Context.GetQueryData<FIdentifierWords>()->EditableModulePath);
	const TArray<TQueryHandle<FDefinition>> Definitions = FindModuleDefinitions(Context, Module, ClassName);
	if (Definitions.Num() > 1)
	{
		// TODO: the first definition of the name in the order the module has them: overloads
		return false;
	}
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (Definitions.Num() == 1 && Definitions[0].Get()->Kind != EDeclarationKind::Function && GetClassMacroCall(Context, *Definitions[0].Get(), ClassKind) != nullptr
		&& ClassKind != EClassDefinitionKind::Interface)
	{
		OutClass = Definitions[0];
	}
	return true;
}

// As CAttributable::HasAttributeSubclass (LegacyAttributable.cpp:95-98, 134-172): one of Attributes is of AttributeClass, a
// class of the source, or of a class below it
static ESpecifier HasAttributeSubclass(FExpressionAnalysis& Analysis, TConstArrayView<FDefinitionAttribute> Attributes, const TQueryHandle<FDefinition>& AttributeClass)
{
	ESpecifier Result = ESpecifier::No;
	for (const FDefinitionAttribute& Attribute : Attributes)
	{
		// A call of a function that returns a class is that class, or none where the call is an error
		const TQueryHandle<FDefinition>& Class = Attribute.bNotHandled ? Attribute.CalleeReturnClass : Attribute.Class;
		if (Class.Identity.IsZero())
		{
			if (Attribute.bNotHandled)
			{
				Result = ESpecifier::NotHandled;
			}
			continue;
		}
		if (IsBuiltIn(*Class.Get()))
		{
			continue;
		}
		switch (IsSubtypeOf(Analysis.Context, Analysis.Project, Class, AttributeClass))
		{
		case ESubtype::No:
			break;
		case ESubtype::Yes:
			if (!Attribute.bNotHandled)
			{
				return ESpecifier::Yes;
			}
			Result = ESpecifier::NotHandled;
			break;
		case ESubtype::NotHandled:
		default:
			Result = ESpecifier::NotHandled;
			break;
		}
	}
	return Result;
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

	// Reading a member with custom accessors is a function call, not a field load.
	switch (GetDataAccessorsKind(Context, Project, ReferencedHandle))
	{
	case EDataAccessorsKind::NotHandled:
		return false;
	case EDataAccessorsKind::Valid:
		return Report(uLang::CUTF8String("Accessing instance member `%s` from the default value of a data member is not yet implemented because it has custom accessors.", ReferencedName));
	case EDataAccessorsKind::None:
	case EDataAccessorsKind::Invalid:
	default:
		break;
	}

	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, ReferencedHandle).Get();
	if (Attributes.bNotHandled)
	{
		return false;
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

	// The editor writes @editable fields through serialization after default values are computed, so even a <final>
	// @editable field's value is not stable per instance. The classes may not be in the compile.
	const FIdentifierWords& Words = *Context.GetQueryData<FIdentifierWords>();
	for (const FOffsetString* ClassName : {&Words.EditableClassName, &Words.EditableNonConcreteClassName})
	{
		TQueryHandle<FDefinition> EditableClass;
		if (!FindEditableClass(Analysis, *ClassName, EditableClass))
		{
			return false;
		}
		switch (EditableClass.Identity.IsZero() ? ESpecifier::No : HasAttributeSubclass(Analysis, Attributes.Attributes, EditableClass))
		{
		case ESpecifier::No:
			break;
		case ESpecifier::Yes:
			return Report(uLang::CUTF8String("Referencing editable field `%s` from the default value of a data member is not supported, because editable fields may be changed by the editor after default values are computed.",
				ReferencedName));
		case ESpecifier::NotHandled:
		default:
			return false;
		}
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
		case EScopeKind::CompatConstraintRoot:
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

uLang::CUTF8String CreateContextString(const FExpressionAnalysis& Analysis)
{
	const char* Kind = nullptr;
	const TQueryHandle<FScope> Scope = GetRootLogicalScope(Analysis, Kind);
	return Kind != nullptr ? uLang::CUTF8String("\nUsed inside %s %s.\n", Kind, GetScopePath(Scope).AsCString()) : uLang::CUTF8String("");
}

bool GetScopeDescription(const FExpressionAnalysis& Analysis, const char*& OutKind, uLang::CUTF8String& OutPath)
{
	if (IsRootScope(*GetLogicalScope(Analysis.Scope).Get()))
	{
		return false;
	}
	GetLogicalScopeDescription(Analysis.Scope, IsInControlScopeKind(Analysis), OutKind, OutPath);
	if (Analysis.CurrentScope == -1)
	{
		// A snippet and the part of a module are no logical scope: each has the path of its module
		const EScopeKind Kind = Analysis.Scope.Get()->Kind;
		OutKind = Kind == EScopeKind::Snippet ? "file" : Kind == EScopeKind::ModulePart ? "module part" : OutKind;
	}
	return true;
}

TQueryHandle<FType> StripTypeVariables(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& NormalType)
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

// The type of `Self` (CExprSelf::CExprSelf): the class the analysis is in, of a parametric type the class itself with its
// type variables. Null if not handled.
static TQueryHandle<FType> GetSelfClassType(FExpressionAnalysis& Analysis)
{
	if (Analysis.Self.Get()->Kind == EDeclarationKind::Function)
	{
		return GetParametricType(Analysis.Context, Analysis.Project, Analysis.Self);
	}
	const FDeclaredType& Declared = *Analysis.Context.Execute(DeclaredTypeQuery, Analysis.Project, Analysis.Self).Get();
	return Declared.Kind == ETypeExpressionKind::IsType && GetNormalType(Declared.PositiveType).Get()->Kind == ETypeKind::Class ? Declared.PositiveType : TQueryHandle<FType>();
}

// The class Member, a member of the class of a parametric type, is named of: that of the context, and with no context the
// class the analysis is in where the member is not its own, which has it through a super type that is an instance
// (CClass::FindInstanceMember of the class of the scope). Null of a member named in its own class, and if not handled.
static TQueryHandle<FType> GetMemberClassType(FExpressionAnalysis& Analysis, int32 ContextNode, const FDefinition& Member)
{
	if (ContextNode != -1)
	{
		return GetContextClassType(Analysis, ContextNode);
	}
	if (Analysis.Self.IsNullOrEmpty() || Member.Scope.Get()->Type == Analysis.Self)
	{
		return {};
	}
	return GetSelfClassType(Analysis);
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
	// The variable of an iteration is written where the last node under its definition is: a use in what it goes over is before it.
	if (GetUsePosition(Analysis, Identifier) <= Local.Position)
	{
		return AnalyzeUnknownIdentifier(Analysis, Identifier, OutNode);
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

	if (IsLocalWithNoTypeYet(Analysis, *LocalHandle.Get()))
	{
		// The local has its type of its value, which is analyzed after this use: the use is of the unknown type
		// (LSA:14072-14081)
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Can't access a data definition's value from a preceding expression.");
		FAnalyzedIdentifier Node;
		Node.Definition = LocalHandle;
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, GetSourceId(Analysis, *Identifier.MappedNode), Identifier.bMapped, TQueryHandle<FType>(), Node);
		return true;
	}

	// The type the analysis wrote where it came to the definition, which is before this use
	const TQueryHandle<FType> Type = Tree.AnalyzedLocals[Row].Type;
	if (Type.IsNullOrEmpty())
	{
		// A local with no type stated whose value is an error has the unknown type of its value (LSA:21979-21989), and so
		// has a use of it
		// A key or a value of an iteration over what gives none has the unknown type too (LSA:18909, 18782)
		const int32 DefinitionNode = Tree.AnalyzedLocals[Row].Node;
		const VerseInc::EAstNodeType DefinitionNodeType = DefinitionNode == -1 ? VerseInc::EAstNodeType::Error_ : Tree.Nodes[DefinitionNode].GetNodeType();
		const bool bUnknownVariable = (DefinitionNodeType == VerseInc::EAstNodeType::Definition_Data && Tree.Nodes[DefinitionNode].ResultType.IsNullOrEmpty())
			|| DefinitionNodeType == VerseInc::EAstNodeType::Definition_IterationPair || DefinitionNodeType == VerseInc::EAstNodeType::Definition;
		if (!bUnknownVariable || LocalHandle.Get()->bVar)
		{
			// TODO: a local whose type has the unknown type in it, as a flow type of a call with an argument that is an
			// error, and a local the analysis did not come to (CheckLocals)
			return false;
		}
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
	else if (LocalHandle.Get()->bLive || Tree.AnalyzedLocals[Row].ValueDomainEffects[EVerseEffect::Reads])
	{
		// As IsLive (LSA:14064-14069): a reference that is not writable, what can be written is `false`
		const FPointerType* PointerType = GetNormalType(Type).Get()->As<FPointerType>();
		check(PointerType != nullptr);
		OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Invoke_PointerToReference,
			Analysis.Context.Execute(ReferenceTypeQuery, TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::False)), PointerType->PositiveValueType), OutNode);

		const FEffectSets& EffectSets = Analysis.Context.Execute(BuiltInTableQuery).Get()->EffectSets;
		if (!RequireEffects(Analysis, OutNode, EffectSets.Reads, ExprCtx.AllowedEffects, "live data read"))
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
	if (!Signature.HasParams())
	{
		// TODO: a parameter of a function whose signature is not handled
		return false;
	}

	// The type variable a use of the name is: that of a `where`, or the one an explicit type parameter is known by
	TQueryHandle<FTypeVariableType> TypeVariable;
	const FFunctionParam* Param = nullptr;
	if (Definition.Kind == EDeclarationKind::TypeVariable)
	{
		// The function whose body the root is, or one around a function written in it
		// TODO: MaybeAddCapture of a type variable of a function around (LSA:14113-14132)
		const FFunctionMemberState Member = GetFunctionMemberState(Analysis.FunctionState, DefinitionHandle);
		if (Member.TypeVariable == nullptr || Member.TypeVariable->Variable.IsNullOrEmpty())
		{
			// TODO: a type variable of a function the root is not in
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

	// The root is the default of the parameter or of one before it (LSA:13993-14013). The scope of the root is in the
	// parameter's function, so nothing is captured (MaybeAddCapture). A parameter is no member of a class and no `var`:
	// no effect is required (LSA:14038-14073). Its type is the signature's (LSA:14075-14083).
	if (IsInitializedAfterRoot(Analysis, DefinitionHandle))
	{
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			"Accessing a variable from the initializer of a variable that precedes it in the same snippet, or is located in a different snippet, isn't implemented yet. "
			"You can fix this by either (1) changing the order of definitions in the same snippet, or (2) moving definitions from another snippet to this one, or (3) place the definitions in the other snippet into a submodule.");
		OutNode = AddIdentifierError(Analysis, Identifier);
		return true;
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

bool GetTypeLiteralConstraints(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Class, Verse::ETypeConstraintFlags& OutConstraints)
{
	return GetTypeLiteralConstraints(Analysis.Context, Analysis.Project, Analysis.Scope, Analysis.UploadedAtFNVersion, Class, OutConstraints);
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
		if (BuiltIn.Kind != EDefinitionKind::Function || BuiltIn.Signature.FunctionType.IsNullOrEmpty())
		{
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
	const TQueryHandle<FType> ContextClassType = bParametricClassMember ? GetMemberClassType(Analysis, ContextNode, Definition) : TQueryHandle<FType>();
	if (bParametricClassMember && ContextClassType.IsNullOrEmpty() && (ContextNode != -1 || Definition.Scope.Get()->Type != Analysis.Self))
	{
		// TODO: a method of the class of a parametric type under a context that is no class, and one named with no context
		// outside a class, or in a class that is not handled
		return false;
	}

	// The signature is analyzed on demand there, and is missing only where its analysis needs this use: no root is in a
	// signature. A function with no type variable and a declared return type is called through its signature's type as it
	// stands.
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, DefinitionHandle).Get();
	if (Signature.Kind == EFunctionSignatureKind::NoReturnType && DefinitionHandle == Analysis.Function && Analysis.FunctionState != nullptr
		&& !Analysis.FunctionState->PositiveType.Identity.IsZero())
	{
		// A function with no return type in its own body is not generalized: its type as it stands, whose return type
		// the body flows into (LSA:23853-23856)
		OutFunctionType = Analysis.FunctionState->PositiveType;
		return true;
	}
	if (Signature.Kind != EFunctionSignatureKind::HasSignature)
	{
		// TODO: a function whose signature is not handled; one whose signature is an error, an error with the context
		// under it (LSA:13854-13860), which a call that chooses among several leaves out (LSA:16060-16063); one with no
		// declared return type, which has no signature unless it is a parametric type: its types are flow types the type
		// of its body flows into, generalized outside the functions that call each other (LSA:23830-23870): with flow types
		return false;
	}
	const FFunctionType& FunctionType = *Signature.PositiveType.Get();

	if (FunctionType.Effects[EVerseEffect::Suspends] && Definition.Scope.Get()->Package.Get()->Dialect.Get()->Dialect == VerseLegacy::EVerseDialect::BPVerse)
	{
		// TODO: a `<suspends>` RPC, which is called as a synchronous function and is an error where it is not called
		// (CSemanticProgram::IsRpcCoroutine; LSA:13929-13939, 16823-16832): with the BPVerse dialect
		return false;
	}
	if (bParametricClassMember && !ContextClassType.IsNullOrEmpty())
	{
		// The definition is the instance's: its type has the instance's arguments for the type variables of the class
		// (CFunction::InstantiateDefinition). The function's own type variables stay as they are, bounds and all
		// (SemanticTypeUtils::Substitute), and are instantiated as those of any function.
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		TQueryHandle<FType> MemberType;
		if (!GetInstanceMemberType(Relation, ContextClassType, DefinitionHandle, MemberType))
		{
			return false;
		}
		const FFunctionType& Instance = *GetNormalType(Analysis, MemberType).Get()->As<FFunctionType>();
		OutFunctionType = Context.Execute(FunctionTypeQuery, Instance.ParamsType, Instance.ReturnType, Instance.Effects, FTypeVariableList{Instance.TypeVariables}, Instance.bImplicitlySpecialized,
			Instance.bClosed);
		return Instance.TypeVariables.IsEmpty() || InstantiateFunctionType(Analysis, TQueryHandle<FFunctionType>(OutFunctionType), OutFunctionType, OutInstantiatedTypeVariables);
	}
	return InstantiateFunctionType(Analysis, Signature.PositiveType, OutFunctionType, OutInstantiatedTypeVariables);
}

bool IsConstructorFunction(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Function, bool& bOutConstructor)
{
	IQueryContext& Context = Analysis.Context;
	bOutConstructor = false;
	if (IsBuiltIn(*Function.Get()))
	{
		return true;
	}
	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Analysis.Project, Function).Get();
	const ESpecifier Constructor = Attributes.bNotHandled ? ESpecifier::NotHandled : IsConstructor(*Context.Execute(BuiltInTableQuery).Get(), Attributes);
	bOutConstructor = Constructor == ESpecifier::Yes;
	return Constructor == ESpecifier::Yes || Constructor == ESpecifier::No;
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

// As IsDeeplyMutable (LSA:13719-13739): whether what Type refers to is a struct that is written in place, one whose
// constructor has no effect and whose two value types match. False if not handled.
static bool IsDeeplyMutable(FExpressionAnalysis& Analysis, const FReferenceType& Type, bool& bOutDeeplyMutable)
{
	IQueryContext& Context = Analysis.Context;
	bOutDeeplyMutable = false;
	const FClassType* PositiveClass = GetNormalType(Analysis, Type.PositiveValueType).Get()->As<FClassType>();
	if (PositiveClass == nullptr)
	{
		return true;
	}
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (PositiveClass->Definition.Declaration.IsNullOrEmpty() || GetClassMacroCall(Context, *PositiveClass->Definition.Declaration.Get(), ClassKind) == nullptr)
	{
		// TODO: a class that is not known to be a struct or none: a built-in class, and a definition with no class macro
		return false;
	}
	if (ClassKind != EClassDefinitionKind::Struct)
	{
		return true;
	}
	const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Analysis.Project, PositiveClass->Definition.Declaration).Get();
	if (!Specifiers.bClass)
	{
		// TODO: a struct whose specifiers are not handled (ClassSpecifiersQuery)
		return false;
	}
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	if ((Specifiers.ConstructorEffects & ~EffectSets.Dictates) != EffectSets.Computes)
	{
		return true;
	}
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	switch (Matches(Relation, Type.PositiveValueType, Type.NegativeValueType))
	{
	case ESubtype::Yes:
		bOutDeeplyMutable = true;
		return true;
	case ESubtype::No:
		return true;
	case ESubtype::NotHandled:
	default:
		return false;
	}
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

	// As DeferredRequireAccessible and ValidateDefinitionUseOrOverride (LSA:13763-13769): after the attributes are analyzed,
	// which a query has from the start. An identifier the desugarer made with unrestricted access is not required to be
	// accessible.
	const FDefinitionUse Use = MakeDefinitionUse(Analysis);
	if (Identifier.bAllowUnrestrictedAccess ? !ValidateDefinitionUseOrOverride(Use, *Identifier.MappedNode, DefinitionHandle) : !RequireUsable(Use, *Identifier.MappedNode, DefinitionHandle))
	{
		return false;
	}

	if (IsLocal(Definition) && Definition.Kind != EDeclarationKind::Function)
	{
		return ResolveIdentifierToLocal(Analysis, Identifier, DefinitionHandle, ExprCtx, OutNode);
	}
	if (IsLocal(Definition) && GetUsePosition(Analysis, Identifier) <= Tree.Locals[Tree.FindLocal(DefinitionHandle)].Position)
	{
		// A use that is written before a function of the root: the legacy analyzer has not made the function where it
		// analyzes the use, as of any local (ResolveIdentifierToLocal)
		return AnalyzeUnknownIdentifier(Analysis, Identifier, OutNode);
	}
	if (IsLocalFunctionWithNoReturnType(Analysis.Context, DefinitionHandle))
	{
		// TODO: a use of a function of the root with no return type whose body is no type expression: its return types
		// are flow types the use flows into
		return false;
	}

	if (IsFunctionMember(Definition))
	{
		// A parameter or type variable of a function, which is data or a type variable as the function's signature says
		return ResolveIdentifierToParameter(Analysis, Identifier, DefinitionHandle, ContextNode, OutNode);
	}

	EDefinitionKind Kind = EDefinitionKind::Data;
	if (!GetDefinitionKind(Context, Definition, Kind))
	{
		// TODO: a definition whose kind is not stated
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
			if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsType)
			{
				// TODO: a built-in class, each an attribute class, where a type is written: what is reported of the type by
				// what reads it (ValidateNonAttributeType)
				return false;
			}
			if (ExprCtx.ResultContext != EResultContext::ResultIsUsedAsAttribute && ExprCtx.ResultContext != EResultContext::ResultIsCalledAsMacro)
			{
				// Each built-in class is `attribute` or below it (SemanticTypeUtils::IsAttributeType)
				ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_IncorrectUseOfAttributeType,
					uLang::CUTF8String("The identifier '%s' is an attribute, not a class", Definition.BuiltIn.Get()->Name.AsCString()));
			}

			// A built-in class is not castable, and concrete: each of its data members has a default (PopulateCoreAPI)
			Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
			EAccessible ConstructorAccessible = EAccessible::Yes;
			if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceCastableAndConcreteSubtype(Analysis.UploadedAtFNVersion))
			{
				ConstructorAccessible = IsConstructorAccessibleFrom(Context, Project, DefinitionHandle, TQueryHandle<FType>(), Analysis.Scope);
			}
			if (ConstructorAccessible == EAccessible::NotHandled)
			{
				return false;
			}
			if (ConstructorAccessible == EAccessible::Yes)
			{
				Constraints |= Verse::ETypeConstraintFlags::Concrete;
			}
			FTypeDefinition BuiltInClass;
			BuiltInClass.BuiltIn = Definition.BuiltIn;
			OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Class, Source, Identifier.bMapped,
				Context.Execute(TypeTypeQuery, Context.Execute(ClassTypeQuery, BuiltInClass, true, FTypeVariableSubstitutionList()),
					Context.Execute(ClassTypeQuery, BuiltInClass, false, FTypeVariableSubstitutionList()), Constraints),
				Node);
			return true;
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
		Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
		if (!GetTypeLiteralConstraints(Analysis, DefinitionHandle, Constraints))
		{
			return false;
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
	case EDefinitionKind::Union:
	{
		// As the Union case (LSA:13810-13818)
		const FDeclaredType Declared = IsSourceMember(Definition) ? *Context.Execute(DeclaredTypeQuery, Project, DefinitionHandle).Get() : FDeclaredType();
		if (Declared.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: a union that is not handled (DeclaredTypeQuery)
			return false;
		}
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Union, Source, Identifier.bMapped,
			Context.Execute(TypeTypeQuery, Declared.PositiveType, Declared.PositiveType, Verse::ETypeConstraintFlags::None), Node);
		return true;
	}
	case EDefinitionKind::UnionVariant:
	{
		// As the UnionVariant case (LSA:14174-14186). The type is the function from the payload to the union: of a variant
		// found in an instance of a parametric union, the instance's variant (CUnionVariant::InstantiateDefinition).
		const FUnionVariantType& VariantType = *Context.Execute(UnionVariantTypeQuery, Project, DefinitionHandle).Get();
		if (VariantType.Kind != EUnionVariantTypeKind::HasType)
		{
			// TODO: a variant whose payload type is not handled (UnionVariantTypeQuery)
			return false;
		}
		TQueryHandle<FType> ConstructorType = VariantType.ConstructorType;
		const TQueryHandle<FType> ContextValueType = GetContextValueType(Analysis, ContextNode);
		if (const FTypeType* ContextTypeType = ContextValueType.IsNullOrEmpty() ? nullptr : ContextValueType.Get()->As<FTypeType>())
		{
			const FUnionType* ContextUnion = ContextTypeType->PositiveType.IsNullOrEmpty() ? nullptr : GetNormalType(Analysis, ContextTypeType->PositiveType).Get()->As<FUnionType>();
			if (ContextUnion != nullptr && !ContextUnion->bNegative && IsInstance(*ContextUnion))
			{
				FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
				if (!GetVariantConstructorType(Relation, *ContextUnion, DefinitionHandle, ConstructorType))
				{
					return false;
				}
			}
		}
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Literal_UnionVariant, Source, Identifier.bMapped, ConstructorType, Node);
		return true;
	}
	case EDefinitionKind::Data:
	{
		// As the Data case (LSA:13983-14087)
		if (IsBuiltIn(Definition))
		{
			// `Inf` and `NaN`: data of a module that is no `var` and is not live, whose type is the float type of its one value
			const FBuiltInDefinition& BuiltIn = *Definition.BuiltIn.Get();
			if (ContextNode != -1 || BuiltIn.Type.IsNullOrEmpty())
			{
				// TODO: a data member of a built-in class, as `deprecated.Message`
				return false;
			}
			const auto IsOfBuiltInModule = [&BuiltIn](const TQueryHandle<FDefinition>& DataMember)
			{
				// A parameter is of its function, which is of no module
				const TQueryHandle<FModuleParts> Module = IsLocal(*DataMember.Get()) || IsInstanceMember(*DataMember.Get()) ? TQueryHandle<FModuleParts>() : GetModule(*DataMember.Get());
				return !Module.Identity.IsZero() && Module.Get()->Path == BuiltIn.ModulePath;
			};
			if (Analysis.DataMembers.ContainsByPredicate(IsOfBuiltInModule))
			{
				// TODO: a root that is the value of data of the module the built-in data is in, which is in no snippet
				// (LSA:13994-14013): with a package of the module `Verse`
				return false;
			}
			OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, Source, Identifier.bMapped, BuiltIn.Type, Node);
			return true;
		}
		if (!IsSourceMember(Definition) || Definition.Kind != EDeclarationKind::Data)
		{
			// TODO: data that is written as no data definition: with calls
			return false;
		}
		const bool bInstanceMember = IsInstanceMember(Definition);
		const bool bParametricClassMember = IsParametricClassMember(Definition);
		const TQueryHandle<FType> ContextClassType = bParametricClassMember ? GetMemberClassType(Analysis, ContextNode, Definition) : TQueryHandle<FType>();
		if (bParametricClassMember && ContextClassType.IsNullOrEmpty() && Definition.Scope.Get()->Type != Analysis.Self)
		{
			// TODO: data of the class of a parametric type under a context that is no class, and named with no context
			// outside a class, or in a class that is not handled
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

		// A context whose type is a reference is read, unless it is deeply mutable (LSA:14017-14030): a member of a struct
		// in a `var` is written in place, the context stays a reference
		const TQueryHandle<FType> ContextType = ContextNode == -1 ? TQueryHandle<FType>() : Tree.Nodes[ContextNode].ResultType;
		bool bReferenceContext = false;
		if (!ContextType.IsNullOrEmpty() && GetNormalType(Analysis, ContextType).Get()->Kind == ETypeKind::Reference)
		{
			if (IsUnknownType(Analysis, ContextType))
			{
				// TODO: a reference of a type with the unknown type in it, which is not read (DecayReference)
				return false;
			}
			const FReferenceType& ContextReferenceType = *GetNormalType(Analysis, ContextType).Get()->As<FReferenceType>();
			if (!IsDeeplyMutable(Analysis, ContextReferenceType, bReferenceContext))
			{
				return false;
			}
			if (bReferenceContext)
			{
				if (Definition.bVar || Definition.bLive || bParametricClassMember)
				{
					// TODO: a `var` member of such a struct, whose pointer is under a reference and has the unknown type
					// (CExprPointerToReference::GetResultType, LegacyExpression.cpp:679-710), and a member of an instance of a
					// parametric struct, with the negative type of the instance's member
					return false;
				}

				// As AssertDeeplyMutable (LSA:13741-13744)
				FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
				switch (Constrain(Relation, ContextReferenceType.PositiveValueType, ContextReferenceType.NegativeValueType))
				{
				case ESubtype::Yes:
					break;
				case ESubtype::No:
				case ESubtype::NotHandled:
				default:
					return false;
				}
			}
			else
			{
				Node.Context = DecayReference(Analysis, ContextNode);
			}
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
		if (bReferenceContext && Type.ValueDomainEffects[EVerseEffect::Reads])
		{
			// TODO: a member that is live by its value domain, of a struct in a `var`: as the `var` member above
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
		// As CExprIdentifierData::GetResultType (LegacyExpression.cpp:318-338): under a context that is a reference, a
		// reference of the definition's types
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, Source, Identifier.bMapped,
			bReferenceContext ? TQueryHandle<FType>(Context.Execute(ReferenceTypeQuery, Type.NegativeType, PositiveType)) : PositiveType, Node);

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
		else if (IsLive(Definition, Type))
		{
			// As IsLive (LSA:14064-14069): a reference that is not writable, what can be written is `false`
			const FPointerType* PointerType = GetNormalType(PositiveType).Get()->As<FPointerType>();
			check(PointerType != nullptr);
			OutNode = Tree.AddReplacingNode(VerseInc::EAstNodeType::Invoke_PointerToReference,
				Context.Execute(ReferenceTypeQuery, TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::False)), PointerType->PositiveValueType), OutNode);

			if (!RequireEffects(Analysis, OutNode, EffectSets.Reads, ExprCtx.AllowedEffects, "live data read"))
			{
				return false;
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

		// As CTypeAlias::GetTypeType (TypeAlias.h:82-93)
		Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
		if (!GetTypeAliasConstraints(Context, Project, DefinitionHandle, NegativeType, PositiveType, Constraints))
		{
			return false;
		}
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_TypeAlias, Source, Identifier.bMapped,
			Context.Execute(TypeTypeQuery, NegativeType, PositiveType, Constraints), Node);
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
			GetModuleType(Context, Context.Execute(ModuleDefinitionQuery, Module.Project, Module.Root, Module.Path)), Node);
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

		// A `<suspends>` RPC, which is an error where it is not called (LSA:13924-13935), is not instantiated.
		// An extension data member is called by its use: of the source it is not instantiated either.
		const bool bExtensionDataMember = IsBuiltIn(*FunctionHandle.Get()) && FunctionHandle.Get()->BuiltIn.Get()->ExtensionFieldAccessorKind == EExtensionFieldAccessorKind::ExtensionDataMember;
		const bool bResultIsCalled = bExtensionDataMember || ExprCtx.ResultContext == EResultContext::ResultIsCalled;
		bool bIsIntrinsic = false;
		if (!bResultIsCalled && !IsIntrinsicFunction(Analysis, FunctionHandle, bIsIntrinsic))
		{
			return false;
		}

		// A function whose signature needs this use has none yet: an error (LSA:13852-13860)
		bool bClosesRing = false;
		if (!ReportFunctionUseThatClosesRing(Analysis, FunctionHandle, bClosesRing))
		{
			return false;
		}
		if (bClosesRing)
		{
			OutNode = AddIdentifierError(Analysis, Identifier);
			return true;
		}

		TQueryHandle<FFunctionType> FunctionType;
		TArray<FInstantiatedTypeVariable> InstantiatedTypeVariables;
		bool bConstructor = false;
		if (!IsConstructorFunction(Analysis, FunctionHandle, bConstructor) || !InstantiateFunction(Analysis, FunctionHandle, ContextNode, FunctionType, InstantiatedTypeVariables))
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
		if (!ValidateInitializerSelfUse(Analysis, FunctionHandle, *Identifier.MappedNode))
		{
			return false;
		}
		// TODO: what a function written in a body captures: with the first reader of the captures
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

		if (bExtensionDataMember)
		{
			// In this case 'using' the identifier actually needs to be replaced with an actual invocation (LSA:13958-13976):
			// of the function identifier and an empty tuple, neither with a mapping; the invocation has the identifier's
			const int32 FunctionNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Function, Source, false, FunctionType, Node, InstantiatedTypeVariables);
			FAnalyzedInvocation Invocation;
			Invocation.CallsiteBracketStyle = static_cast<uint8>(VerseInc::CExprInvocation::EBracketingStyle::Undefined);
			Invocation.Callee = FunctionNode;
			Invocation.Argument = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeTuple, Source, false, TQueryHandle<FType>(Context.Execute(TupleTypeQuery, FTypeList(), 0)));
			return AnalyzeFunctionCall(Analysis, *Identifier.MappedNode, VerseInc::EAstNodeType::Invoke_Invocation, Invocation, -1, FunctionType, ExprCtx.WithResultIsCalled(), OutNode);
		}

		// A function that is not called is a value of its type: a method is bound to the instance its context is
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Function, Source, Identifier.bMapped, FunctionType, Node, InstantiatedTypeVariables);
		return true;
	}
	default:
		// TODO: a type variable (LSA:14113-14132): with parametric functions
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
			Definitions = Lookup.Resolved.Definitions.ToArray();
		}
	}
	return Definitions;
}

// The list AnalyzeIdentifier has of Identifier, a name with no context that a visible local or an instance of a visible
// `using` has, before it resolves the identifier (LSA:14947-15079): what ResolveDefinition finds with Qualifier, the locals
// from the scope the analysis is in outwards, what the scope of the root finds and what the instances have, with the
// filters of every such list (FilterFoundDefinitions). The
// lists have every local of a scope, whatever the analysis has reached. False if not handled.
static bool GetDefinitionsWithLocals(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const FQualifier& Qualifier, TArray<TQueryHandle<FDefinition>>& OutDefinitions)
{
	IQueryContext& Context = Analysis.Context;
	if (!ResolveDefinitionWithLocals(Analysis, Analysis.CurrentScope, Identifier.Name, Qualifier, OutDefinitions))
	{
		return false;
	}
	if (!Analysis.Self.Identity.IsZero())
	{
		// Check if there are any extension methods (LSA:14949-14954): what the scope of the root finds of their name
		const uLang::CUTF8String ExtensionName = MakeExtensionFieldOpName(Identifier.Name.ToStringView());
		if (GetResolveDefinitionKind(Context, Analysis.Scope, ExtensionName, Qualifier) != EIdentifierLookupKind::Scope)
		{
			// TODO: a lookup from the scope that is not handled (GetResolveDefinitionKind)
			return false;
		}
		OutDefinitions.Append(Context.Execute(ResolveDefinitionQuery, Analysis.Scope, ExtensionName, Qualifier, Analysis.Scope.Get()->Package).Get()->Definitions);
	}
	if (OutDefinitions.Num() > 1)
	{
		// The legacy analyzer finds no local that is written after the use: CheckLocals answers for the code it means another
		// definition in
		const int32 Position = GetUsePosition(Analysis, Identifier);
		for (const TQueryHandle<FDefinition>& Definition : OutDefinitions)
		{
			const int32 Local = IsLocal(*Definition.Get()) ? Analysis.Tree.FindLocal(Definition) : -1;
			if (Local != -1 && Analysis.Tree.Locals[Local].Position >= Position)
			{
				Analysis.Tree.UsesBeforeLocal.Add(FUseBeforeLocal{GetSourceId(Analysis, *Identifier.MappedNode), Local});
			}
		}
	}

	// A local is accessible from every scope of its root, so one definition at least is left of a list with a local. Of what
	// the instances of `using`s have, none may be left.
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
		OutKind = Definition.Kind == EDeclarationKind::Function ? EDefinitionKind::Function : EDefinitionKind::Data;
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
		const FFunctionParam* Param = !Signature.HasParams() ? nullptr : Signature.Params.FindByPredicate([&Definition](const FFunctionParam& Candidate)
		{
			return Candidate.Node.Member == Definition.Node.Member && Candidate.Node.Id.Hash == Definition.Node.Id.Hash;
		});
		if (Param == nullptr)
		{
			// TODO: a parameter of a function whose signature is not handled
			return false;
		}
		// An explicit type parameter is its type variable, which is a type (DefinitionAsType)
		OutKind = Param->ImplicitParam.IsNullOrEmpty() ? EDefinitionKind::Data : EDefinitionKind::TypeVariable;
		return true;
	}
	if (Definition.Kind == EDeclarationKind::TypeVariable)
	{
		// TODO: a type variable of a `where` among several definitions: with parametric functions
		return false;
	}
	return GetDefinitionKind(Analysis.Context, Definition, OutKind);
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
	if (Algo::CountIf(Kinds, &IsTypeDefinitionKind) < 2)
	{
		// No two of them are types
		return true;
	}

	TArray<TQueryHandle<FType>> NormalTypes;
	for (int32 Index = 0; Index < Definitions.Num(); ++Index)
	{
		NormalTypes.Add(IsTypeDefinitionKind(Kinds[Index]) ? GetDefinitionNormalType(Analysis, Definitions[Index]) : TQueryHandle<FType>());
		if (IsTypeDefinitionKind(Kinds[Index]) && NormalTypes.Last().IsNullOrEmpty())
		{
			return false;
		}
	}
	return RemoveAliasesOfSameType(Analysis.Context, Definitions, Kinds, NormalTypes);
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
		// The context a `using` of an instance gives the definition is ContextNode (LSA:13172-13184)
		return ResolveIdentifierToDefinition(Analysis, Identifier, FoundDefinitions[0], ContextNode, ExprCtx, OutNode);
	}
	if (ContextNode == -1 && IsUseBeforeLocalFunctions(Analysis, Identifier, FoundDefinitions))
	{
		// A use that is written before every function of the root it means, as before the one (ResolveIdentifierToDefinition)
		return AnalyzeUnknownIdentifier(Analysis, Identifier, OutNode);
	}
	TArray<TQueryHandle<FDefinition>> EarlierDefinitions;
	if (ContextNode == -1 && (OutOverloaded == nullptr || ExprCtx.ResultContext != EResultContext::ResultIsCalled)
		&& GetDefinitionsBeforeUse(Analysis, Identifier, FoundDefinitions, EarlierDefinitions))
	{
		// A use that no call chooses a function of means what the legacy analyzer has made of the name where it is written.
		// Of a call, the call says which function it chooses (ResolveOverloadedCallee).
		return ResolveIdentifierToDefinitions(Analysis, Identifier, EarlierDefinitions, ContextNode, ExprCtx, OutNode, OutOverloaded);
	}
	if (FoundDefinitions.ContainsByPredicate([&Analysis](const TQueryHandle<FDefinition>& Found) { return IsLocalFunctionWithNoReturnType(Analysis.Context, Found); }))
	{
		// TODO: a use of a function of the root with no return type, as of the one (ResolveIdentifierToDefinition)
		return false;
	}

	TArray<TQueryHandle<FDefinition>> Definitions = FoundDefinitions;
	TArray<EDefinitionKind> Kinds;
	for (const TQueryHandle<FDefinition>& Definition : Definitions)
	{
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!GetUseDefinitionKind(Analysis, Definition, Kind))
		{
			// TODO: a definition whose kind is not stated, and a type variable of a function (GetUseDefinitionKind)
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
		if (IsTypeDefinitionKind(Kinds[Index]))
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
		// A type among functions that is used as a type means the type (LSA:13007-13045)
		if (Identifier.bAllowUnrestrictedAccess)
		{
			// TODO: of an identifier the desugarer made with unrestricted access, every other definition counts as accessible
			// (LSA:13019-13030)
			return false;
		}
		uLang::CUTF8String Message;
		if (!GetTypeAmongFunctionsMessage(Context, Analysis.Project, Analysis.Scope, Definitions, TypeDefinition, Kinds[Definitions.IndexOfByKey(TypeDefinition)], Message))
		{
			return false;
		}
		if (!Message.IsEmpty())
		{
			ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousIdentifier, MoveTemp(Message));
		}
		return ResolveIdentifierToDefinition(Analysis, Identifier, TypeDefinition, ContextNode, ExprCtx, OutNode);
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
		if (!ExprCtx.bAllowNonInvokedReferenceToOverloadedFunction || !TypeDefinition.Identity.IsZero())
		{
			// TODO: the overloaded function identifier that is the name of a macro, and one that an accessor attribute takes
			// which means a type too (_TypeOverload)
			return false;
		}

		// As the CExprIdentifierOverloadedFunction of an identifier that is not called (LSA:13071-13100): of the type `any`.
		// A context that is a reference is read (LSA:13088-13091). The identifier has no attribute (LSA:13102-13132):
		// AnalyzeIdentifier is not handled of one that has.
		TArray<TQueryHandle<FDefinition>> FunctionOverloads;
		for (int32 Index = 0; Index < Definitions.Num(); ++Index)
		{
			if (Kinds[Index] == EDefinitionKind::Function)
			{
				FunctionOverloads.Add(Definitions[Index]);
			}
		}
		OutNode = Analysis.Tree.AddOverloadedFunction(GetSourceId(Analysis, *Identifier.MappedNode), Identifier.bMapped, Context.Execute(GlobalTypeQuery, ETypeKind::Any),
			ContextNode == -1 ? -1 : DecayReference(Analysis, ContextNode), FunctionOverloads);
		return true;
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
	{
		const FIdentifierWords& HookWords = *Analysis.Context.GetQueryData<FIdentifierWords>();
		if (ContextNode == -1 && !Analysis.Self.IsNullOrEmpty() && Identifier.Name.ToStringView().StartsWith(HookWords.PropertyHookPrefix.ToStringView())
			&& !HasNoPropertyChangedHook(Analysis, Analysis.Self, Identifier.Name, HookWords.PropertyHookPrefix, HookWords.PropertyHookSuffix))
		{
			// TODO: the function the legacy analyzer makes in a class that implements `property_changed_interface` for a
			// `var` an attribute names the hook of, which a name with no context in the class means too
			return false;
		}

		// A name on the right of a dot that nothing has is the caller's
		return ContextNode == -1 && AnalyzeUnknownIdentifier(Analysis, Identifier, OutNode);
	}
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
// none or `(local:)`; null of a name with any other qualifier, which no local has. NameQualifier: what the qualifier of
// the name is, null of none. OutOverloaded: as ResolveIdentifierToDefinitions takes it. False if not handled.
static bool ResolveName(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const FQualifier* NameQualifier, const FQualifier* LocalQualifier,
	const FIdentifierLookup& Lookup, const FExprCtx& ExprCtx, int32& OutNode, FOverloadedCallee* OutOverloaded)
{
	IQueryContext& Context = Analysis.Context;
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		// Not handled: ResolveLookup has the TODO
		return false;
	}
	if (!Analysis.Self.Identity.IsZero() && IsTooLongSymbol(MakeExtensionFieldOpName(Identifier.Name.ToStringView())))
	{
		// As VerifyAddSymbol of the extension field name, which is looked up where there is a `Self` (LSA:14950-14953)
		ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_TooLongIdentifier);
	}

	// As ResolveDefinition with the qualifier, the extension methods found from inside a class, and
	// FilterByPackageVisibility (LSA:14918-14958): the locals of the root and what the `using` instances have, which no
	// scope of a lookup has, are found with it
	TArray<TQueryHandle<FDefinition>> InstanceMembers;
	if (!FindUsingInstanceMembers(Analysis, Analysis.CurrentScope, Identifier.Name, LocalQualifier != nullptr ? *LocalQualifier : FQualifier(), InstanceMembers, nullptr)
		|| (LocalQualifier == nullptr && !InstanceMembers.IsEmpty()))
	{
		// TODO: a name with a qualifier that an instance of a `using` has a member of (CScope::ResolveDefinition)
		return false;
	}

	TArray<TQueryHandle<FDefinition>> Definitions;
	int32 ContextNode = -1;
	if (LocalQualifier != nullptr && (!InstanceMembers.IsEmpty() || !Analysis.Tree.FindVisibleLocals(Analysis.CurrentScope, Identifier.Name.ToStringView()).IsEmpty()))
	{
		if (Identifier.bAllowUnrestrictedAccess)
		{
			// TODO: a name the desugarer made with unrestricted access that a local or an instance of a `using` has: the
			// list is not filtered by access (LSA:15052)
			return false;
		}
		if (!GetDefinitionsWithLocals(Analysis, Identifier, *LocalQualifier, Definitions) || !MakeUsingInstanceContext(Analysis, Identifier, *LocalQualifier, Definitions, ContextNode))
		{
			return false;
		}
		if (Definitions.IsEmpty())
		{
			// TODO: ErrSemantic_Inaccessible, "All references to .. are inaccessible", of what the instances have where none
			// of it is accessible (LSA:15059-15071): as the NotAccessible case of ResolveLookup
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
	if (NameQualifier != nullptr && Definitions.Num() == 1 && Definitions[0] == Analysis.Function)
	{
		// As DetectFunctionOverrideQualifierWarnings (LSA:14193-14238, 15106-15113), of a function that names itself with a
		// qualifier: nothing unless the qualifier is a class, a struct or an interface (each a CClass) that is not Self
		const FQualifier& Qualifier = *NameQualifier;
		if (Qualifier.Type == FQualifier::EType::LogicalScope)
		{
			// TODO: the function of a parametric type as the qualifier, which stands for its class (LogicalScopeToNominalType,
			// LSA:21063-21083): with the instances of parametric classes
			return false;
		}
		if (Qualifier.Type == FQualifier::EType::NominalType && !(Qualifier.Definition == Analysis.Self))
		{
			const FDefinition& QualifierDefinition = *Qualifier.Definition.Get();
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			EDefinitionKind QualifierKind = EDefinitionKind::Data;
			if (!IsSourceMember(QualifierDefinition) && (!GetDefinitionKind(Context, QualifierDefinition, QualifierKind) || QualifierKind == EDefinitionKind::Class))
			{
				// TODO: a built-in class as the qualifier of a function that names itself
				return false;
			}
			if (IsSourceMember(QualifierDefinition) && GetClassMacroCall(Context, QualifierDefinition, ClassKind) != nullptr)
			{
				// Find the class of the function implied when this function calls (super:)function. It's not always the
				// super class of this function's class.
				TQueryHandle<FDefinition> Overridden;
				TQueryHandle<FDefinition> NextOverrideClass;
				switch (GetOverriddenDefinition(Context, Analysis.Project, Analysis.Function, Overridden))
				{
				case EOverrideLinkKind::Overrides:
					if (!IsSourceMember(*Overridden.Get()) || Overridden.Get()->Scope.Get()->Kind != EScopeKind::Class)
					{
						// TODO: a function of a built-in class that is overridden
						return false;
					}
					NextOverrideClass = Overridden.Get()->Scope.Get()->Type;
					break;
				case EOverrideLinkKind::None:
					break;
				case EOverrideLinkKind::NotHandled:
				default:
					// TODO: a link that is not handled (OverrideLinksQuery)
					return false;
				}

				if (Qualifier.Definition == NextOverrideClass)
				{
					// The base of the immediate override this function sits on: `(super:)` was probably meant
					ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::WarnSemantic_ScopeQualifierShouldBeSuper,
						uLang::CUTF8String("Class-scope qualifier (%s:) won't invoke the base-method. Perhaps (super:) was intended.", QualifierDefinition.Name.AsCString()));
				}
				else
				{
					// A base that is not the immediate one, which `(super:)` cannot name
					ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::WarnSemantic_ScopeQualifierBeyondSuper,
						uLang::CUTF8String("Class-scope qualifier (%s:) won't invoke the base-method. Explicitly calling ancestor-versions of overridden functions beyond the immediate base is not allowed.",
							QualifierDefinition.Name.AsCString()));
				}
			}
		}
	}
	return ResolveLookup(Analysis, Identifier, Lookup, Definitions, ContextNode, ExprCtx, OutNode, OutOverloaded);
}

// Whether Node is the identifier Word, with whatever is on it
static bool IsIdentifierNamed(const uLang::CUTF8String& Word, const VerseInc::CExpressionBase& Node)
{
	return Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && Word.ToStringView() == static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText();
}

// As GetQualifierNominalType and IsOkQualifier of Qualifier, the qualifier of a name whose context is of the class
// ContextClass (LSA:14550-14553, 21044-21132): whether it is a module, or the class or a class it inherits from.
// OutQualifierType: the type the qualifier names, where it is not. False if not handled.
static bool IsOkContextQualifier(FExpressionAnalysis& Analysis, const FQualifier& Qualifier, const FClassType& ContextClass, bool& bOutOk, TQueryHandle<FType>& OutQualifierType)
{
	IQueryContext& Context = Analysis.Context;
	bOutOk = true;
	if (Qualifier.Type == FQualifier::EType::LogicalScope)
	{
		// As LogicalScopeToNominalType (LSA:21063-21083): the class a function with no return type has as its body, which
		// the class of the context is to be an instance of, or to inherit from one (IsQualifierValidForClass, of the
		// generalized class of each). Any other function stands for no type, and is not tested.
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, *Qualifier.Definition.Get(), ClassKind) == nullptr)
		{
			return true;
		}
		if (ContextClass.Definition.Declaration.IsNullOrEmpty() || InheritsFrom(Context, Analysis.Project, ContextClass.Definition.Declaration, Qualifier.Definition) != ESubtype::Yes)
		{
			// TODO: a built-in class as the context, and a context that is no instance of the parametric type and inherits
			// from none: ErrSemantic_UnknownIdentifier with the class of the parametric type in its message
			return false;
		}
		return true;
	}
	if (Qualifier.Type != FQualifier::EType::NominalType)
	{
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
	if (ReplacedType.IsNullOrEmpty())
	{
		return false;
	}
	// A `var`: the reference of the member's scope and of that of the member of its negative value type (LSA:14626-14645)
	const FReferenceType* ContextReferenceType = GetNormalType(Analysis, ContextResultType).Get()->As<FReferenceType>();
	for (const TQueryHandle<FDefinition>& Definition : Definitions)
	{
		TQueryHandle<FType> NegativeScopeType;
		if (!(ContextReferenceType != nullptr ? GetReferenceMemberScopeType(Relation, ContextClassType, ContextReferenceType->NegativeValueType, Definition, NegativeScopeType)
					: GetNegativeMemberScopeType(Relation, ContextClassType, Definition, NegativeScopeType))
			|| Constrain(Relation, ContextResultType, NegativeScopeType) == ESubtype::NotHandled)
		{
			return false;
		}
	}
	return true;
}

// What AnalyzeIdentifier makes of the qualifier of an identifier before it looks at its name (LSA:14452-14487)
struct FIdentifierQualifier
{
	// `(super:)`, which no lookup takes
	bool bSuper = false;

	// What any other qualifier names, `(local:)` too. Unknown of `(super:)` and of no qualifier.
	FQualifier Qualifier;
};

enum class EIdentifierQualifier : uint8
{
	NotHandled,

	// The qualifier is an error, and so is the identifier, of which nothing else is analyzed
	Error,

	Ok,
};

// As QualifierAsCode (LSA:21087-21101): a nominal type prints as its name
static uLang::CUTF8String QualifierAsCode(const FIdentifierWords& Words, const FQualifier& Qualifier)
{
	switch (Qualifier.Type)
	{
	case FQualifier::EType::NominalType:
	case FQualifier::EType::LogicalScope:
	{
		const FDefinition& Definition = *Qualifier.Definition.Get();
		if (IsModule(Definition))
		{
			// A module is named by its path alone
			const uLang::CUTF8String& Path = Definition.Module.Get()->Path;
			const char* LastSlash = std::strrchr(Path.AsCString(), '/');
			return LastSlash != nullptr ? uLang::CUTF8String(LastSlash + 1) : Path;
		}
		return IsBuiltIn(Definition) ? Definition.BuiltIn.Get()->Name : Definition.Name;
	}
	case FQualifier::EType::Local:
		return Words.Local;
	case FQualifier::EType::Unknown:
	default:
		return "?";
	}
}

// As ValidateBuiltInQualifier (LSA:14244-14274) of Qualifier, a `(super:)` or a `(local:)`. False if not handled.
static bool ValidateBuiltInQualifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Qualifier)
{
	const VerseInc::CExpressionBase* Reported = Qualifier.Qualifier() ? Qualifier.Qualifier().Get() : Qualifier.Context().Get();
	if (Reported == nullptr)
	{
		return true;
	}
	if (Reported->GetMappedVstNode().Get() == nullptr)
	{
		// TODO: a node the desugarer made, whose glitch is on the nearest node around it that has a mapping
		return false;
	}
	if (Qualifier.Qualifier())
	{
		ReportGlitch(Analysis.Glitches, *Reported, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifierCombination,
			uLang::CUTF8String("Cannot qualify  a `(%s:)` qualifier.", uLang::CUTF8String(Qualifier._Symbol.GetText()).AsCString()));
	}
	else
	{
		// The one place of the text has what the context is
		ReportGlitch(Analysis.Glitches, *Reported, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifierCombination,
			uLang::CUTF8String("A `(%s:) qualifier cannot have a context.`", Reported->GetErrorDesc().AsCString()));
	}
	return true;
}

// As AnalyzeQualifier of a qualifier that is a type alias of the source (LSA:20957-20971): the nominal type the alias
// names, and an error of an alias that names none. False if QualifierIdentifier is no such alias.
static bool AnalyzeTypeAliasQualifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& QualifierIdentifier, EIdentifierQualifier& OutResult, FQualifier& OutQualifier)
{
	IQueryContext& Context = Analysis.Context;
	if (QualifierIdentifier.Qualifier() || QualifierIdentifier.HasAttributes())
	{
		return false;
	}
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Analysis.Scope, QualifierIdentifier);
	if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition)
	{
		return false;
	}
	const TQueryHandle<FDefinition>& Alias = Lookup.Resolved.Definition;
	EDefinitionKind DefinitionKind = EDefinitionKind::Data;
	if (!IsSourceMember(*Alias.Get()) || !GetDefinitionKind(Context, *Alias.Get(), DefinitionKind) || DefinitionKind != EDefinitionKind::TypeAlias)
	{
		return false;
	}

	OutResult = EIdentifierQualifier::NotHandled;
	const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Analysis.Project, Alias).Get();
	if (Declared.Kind != ETypeExpressionKind::IsType || IsCodeNotHandled(Context, Declared.PositiveType))
	{
		// TODO: an alias whose type is not handled (DeclaredTypeQuery)
		return true;
	}
	const TQueryHandle<FType> NormalType = GetNormalType(Declared.PositiveType);
	const ETypeKind Kind = NormalType.Get()->Kind;
	if (Kind == ETypeKind::Module || Kind == ETypeKind::Variable)
	{
		// TODO: an alias of a module or of a type variable, which no alias of the source names
		return true;
	}
	if (Kind == ETypeKind::Class || Kind == ETypeKind::Union)
	{
		const FClassType* Class = NormalType.Get()->As<FClassType>();
		const FUnionType* Union = NormalType.Get()->As<FUnionType>();
		const TQueryHandle<FDefinition>& Definition = Class != nullptr ? Class->Definition.Declaration : Union->Definition.Declaration;
		if (Definition.IsNullOrEmpty() || Definition.Get()->Kind == EDeclarationKind::Function
			|| !(Class != nullptr ? Class->TypeVariableSubstitutions : Union->TypeVariableSubstitutions).IsEmpty())
		{
			// TODO: a built-in class, and the class of a function, with type variables or none, which is a nominal type no
			// definition names
			return true;
		}
		OutQualifier = FQualifier::NominalType(Definition);
		OutResult = EIdentifierQualifier::Ok;
		return true;
	}
	if (Kind == ETypeKind::Enumeration)
	{
		const TQueryHandle<FDefinition>& Definition = static_cast<const FDefinitionType&>(*NormalType.Get()).Definition.Declaration;
		if (Definition.IsNullOrEmpty())
		{
			return true;
		}
		OutQualifier = FQualifier::NominalType(Definition);
		OutResult = EIdentifierQualifier::Ok;
		return true;
	}

	// A type that is no nominal type, the unknown type of an alias that is an error among them
	ReportGlitch(Analysis.Glitches, QualifierIdentifier, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier, "Qualifier does not refer to a scope.");
	OutResult = EIdentifierQualifier::Error;
	return true;
}

// As AnalyzeQualifier (LSA:20942-21028) of QualifierNode, a qualifier in a root that is an identifier or a path and no
// built-in qualifier: what is reported of it, and what it names
static EIdentifierQualifier AnalyzeQualifierExpression(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& QualifierNode, FQualifier& OutQualifier)
{
	IQueryContext& Context = Analysis.Context;
	const FIdentifierWords& Words = *Context.GetQueryData<FIdentifierWords>();
	const VerseInc::CExprIdentifierUnresolved* QualifierIdentifier =
		QualifierNode.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved ? &static_cast<const VerseInc::CExprIdentifierUnresolved&>(QualifierNode) : nullptr;
	OutQualifier = FQualifier();

	if (QualifierIdentifier != nullptr && Words.NotHandled.ContainsByPredicate([QualifierIdentifier](const uLang::CUTF8String& Word) { return Word.ToStringView() == QualifierIdentifier->_Symbol.GetText(); }))
	{
		// TODO: an innate macro as a qualifier, ErrSemantic_Unimplemented (LSA:14698-14735): with macro calls
		return EIdentifierQualifier::NotHandled;
	}
	if (NamesVisibleLocal(Analysis, QualifierNode))
	{
		// TODO: a qualifier that names a local, which the legacy analyzer analyzes as an expression (LSA:14470-14476): with
		// the qualifier as a node of the tree
		return EIdentifierQualifier::NotHandled;
	}
	if (QualifierIdentifier != nullptr && !QualifierIdentifier->Qualifier() && !QualifierIdentifier->Context()
		&& FoundNothing(LookupIdentifier(Context, Analysis.Scope, *QualifierIdentifier)))
	{
		// The qualifier is an error: what its own analysis as an identifier reports of a name nothing is found of
		const uLang::CUTF8StringView QualifierName = QualifierIdentifier->_Symbol.GetText();
		const auto IsQualifierName = [&QualifierName](const uLang::CUTF8String& Word) { return Word.ToStringView() == QualifierName; };
		if (QualifierIdentifier->HasAttributes() || QualifierIdentifier->GetMappedVstNode().Get() == nullptr
			|| IsQualifierName(Words.True) || IsQualifierName(Words.False) || IsQualifierName(Words.Self) || IsQualifierName(Words.Local)
			|| IsReservedOperatorSymbol(*Context.GetQueryData<FOperatorNames>(), QualifierName))
		{
			// TODO: a name AnalyzeIdentifier takes before any lookup, and one that has attributes: with the qualifier as a
			// node of the tree
			return EIdentifierQualifier::NotHandled;
		}
		uLang::CUTF8String Message;
		if (!GetUnknownIdentifierMessage(Context, Analysis.Project, Analysis.Scope, Analysis.UploadedAtFNVersion, uLang::CUTF8String(QualifierName), CreateContextString(Analysis), Message))
		{
			return EIdentifierQualifier::NotHandled;
		}
		ReportGlitch(Analysis.Glitches, QualifierNode, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier, Message);
		return EIdentifierQualifier::Error;
	}
	if (QualifierIdentifier != nullptr && QualifierIdentifier->Context() && !QualifierIdentifier->Qualifier())
	{
		const FIdentifierLookup Lookup = LookupIdentifier(Context, Analysis.Scope, *QualifierIdentifier);
		if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition)
		{
			// The qualifier is analyzed as the expression it is (AnalyzeQualifier, LSA:20952), here with the default
			// context: an error is no qualifier, and what its analysis reports is all that is
			const FExprCtx QualifierExprCtx = MakeDefaultExprCtx(Context).WithResultIsUsedAsQualifier(Context.Execute(BuiltInTableQuery).Get()->EffectSets);
			int32 QualifierValue = -1;
			if (!AnalyzeExpression(Analysis, QualifierNode, QualifierExprCtx, QualifierValue) || Analysis.Tree.Nodes[QualifierValue].GetNodeType() != VerseInc::EAstNodeType::Error_)
			{
				// TODO: a name with a context that is no error and that the lookup finds no one definition of: with the
				// qualifier as a node of the tree
				return EIdentifierQualifier::NotHandled;
			}
			return EIdentifierQualifier::Error;
		}
	}
	if (QualifierIdentifier != nullptr && !QualifierIdentifier->Qualifier() && !QualifierIdentifier->Context() && !QualifierIdentifier->HasAttributes()
		&& QualifierIdentifier->_Symbol.GetText() != Words.True.ToStringView() && QualifierIdentifier->_Symbol.GetText() != Words.False.ToStringView())
	{
		const FIdentifierLookup Lookup = LookupIdentifier(Context, Analysis.Scope, *QualifierIdentifier);
		if (Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::MoreThanOne)
		{
			// A name of more than one definition that means none of them is an error before any check of a definition
			// (ResolveIdentifierToDefinitions, LSA:12990-13002, 13141-13166)
			TQueryHandle<FDefinition> Meant;
			if (!ResolveQualifierDefinitions(Context, Analysis.Scope, *QualifierIdentifier, Lookup.Resolved.Definitions, Meant, nullptr) || !Meant.Identity.IsZero())
			{
				// TODO: the one of them the qualifier means, the use of which is checked
				return EIdentifierQualifier::NotHandled;
			}
			ResolveQualifierDefinitions(Context, Analysis.Scope, *QualifierIdentifier, Lookup.Resolved.Definitions, Meant, &Analysis.Glitches);
			return EIdentifierQualifier::Error;
		}
	}
	if (!RequireUsableQualifier(MakeDefinitionUse(Analysis), QualifierNode))
	{
		return EIdentifierQualifier::NotHandled;
	}

	// The type of an alias, which the lookup of a qualifier cannot ask for, is known to the analysis of a body
	EIdentifierQualifier AliasResult = EIdentifierQualifier::NotHandled;
	if (QualifierIdentifier != nullptr && AnalyzeTypeAliasQualifier(Analysis, *QualifierIdentifier, AliasResult, OutQualifier))
	{
		return AliasResult;
	}

	FGlitchList QualifierGlitches;
	const FAnalyzedQualifier Analyzed = AnalyzeQualifier(Context, Analysis.Scope, QualifierNode, &LookupName, &QualifierGlitches);
	if (Analyzed.Kind != EIdentifierLookupKind::Scope)
	{
		// TODO: a qualifier that is not handled (AnalyzeQualifier)
		return EIdentifierQualifier::NotHandled;
	}
	if (!Analyzed.Qualifier.IsUnspecified())
	{
		Analysis.Glitches.Glitches.Append(QualifierGlitches.Glitches);
		OutQualifier = Analyzed.Qualifier;
		return EIdentifierQualifier::Ok;
	}

	// The qualifier is an error, and what AnalyzeQualifier reports of it is all that is
	if (QualifierGlitches.Glitches.IsEmpty())
	{
		// TODO: a qualifier that is an error of which AnalyzeQualifier reports nothing: a definition that is not accessible
		// (3593), an alias of no module, and a name with a qualifier or a context of its own that finds nothing
		return EIdentifierQualifier::NotHandled;
	}
	Analysis.Glitches.Glitches.Append(QualifierGlitches.Glitches);
	return EIdentifierQualifier::Error;
}

// As the validation and the analysis of the qualifier of Identifier (LSA:14452-14487), which is no name AnalyzeIdentifier
// takes before any lookup but `super` and `local`: what is reported of it, and what it names
static EIdentifierQualifier AnalyzeIdentifierQualifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, FIdentifierQualifier& OutQualifier)
{
	IQueryContext& Context = Analysis.Context;
	const FIdentifierWords& Words = *Context.GetQueryData<FIdentifierWords>();
	OutQualifier = FIdentifierQualifier();
	if (!Identifier.Qualifier())
	{
		return EIdentifierQualifier::Ok;
	}

	const VerseInc::CExpressionBase& QualifierNode = *Identifier.Qualifier();
	const VerseInc::CExprIdentifierUnresolved* QualifierIdentifier =
		QualifierNode.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved ? &static_cast<const VerseInc::CExprIdentifierUnresolved&>(QualifierNode) : nullptr;
	if (QualifierIdentifier == nullptr && QualifierNode.GetNodeType() != VerseInc::EAstNodeType::Literal_Path)
	{
		// TODO: ErrSemantic_Unsupported, "Unsupported qualifier: ..", of a qualifier that is no identifier and no path, once
		// per built-in qualifier it is compared with (IsQualifierNamed, LSA:12894-12908), and what the expression then is
		return EIdentifierQualifier::NotHandled;
	}

	const bool bSuper = QualifierIdentifier != nullptr && QualifierIdentifier->_Symbol.GetText() == Words.Super.ToStringView();
	const bool bLocal = QualifierIdentifier != nullptr && !bSuper && QualifierIdentifier->_Symbol.GetText() == Words.Local.ToStringView()
		&& Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion >= Words.LocalVersion;
	if ((bSuper || bLocal) && !ValidateBuiltInQualifier(Analysis, *QualifierIdentifier))
	{
		return EIdentifierQualifier::NotHandled;
	}
	if (bSuper)
	{
		// The qualifier is consumed: nothing else is analyzed of it
		OutQualifier.bSuper = true;
		return EIdentifierQualifier::Ok;
	}

	if (bLocal)
	{
		// As the `local` case of AnalyzeIdentifier (LSA:14895-14916) of the qualifier, whose result is used as a qualifier
		if (QualifierIdentifier->Context() || QualifierIdentifier->HasAttributes())
		{
			// TODO: `local` with a context, a member of what the context is, and with attributes
			// (MaybeAppendAttributesNotAllowedError)
			return EIdentifierQualifier::NotHandled;
		}
		FIdentifierQualifier Inner;
		const EIdentifierQualifier InnerResult = AnalyzeIdentifierQualifier(Analysis, *QualifierIdentifier, Inner);
		if (InnerResult != EIdentifierQualifier::Ok)
		{
			return InnerResult;
		}
		if (!IsControlScope(Analysis) && !HasFunction(Analysis.Scope))
		{
			// TODO: in a block of a class too (_ClassBlockClause): no query analyzes one
			ReportGlitch(Analysis.Glitches, QualifierNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier,
				uLang::CUTF8String("You can only use (%s:) in a function.", Words.Local.AsCString()));
			return EIdentifierQualifier::Error;
		}
		if (!Inner.Qualifier.IsUnspecified())
		{
			ReportGlitch(Analysis.Glitches, QualifierNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier,
				uLang::CUTF8String("You cannot use: (%s:) to qualify a built-in qualifier.", QualifierAsCode(Words, Inner.Qualifier).AsCString()));
			return EIdentifierQualifier::Error;
		}

		// A CExprLocal. A function or a control scope is around (LSA:14477-14485).
		OutQualifier.Qualifier = FQualifier::Local();
		return EIdentifierQualifier::Ok;
	}

	// Any other qualifier is analyzed as an expression whose result is used as a qualifier (AnalyzeQualifier, LSA:20942-21028)
	return AnalyzeQualifierExpression(Analysis, QualifierNode, OutQualifier.Qualifier);
}

bool ClassHasNoPropertyChangedHook(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Class, const uLang::CUTF8String& Name)
{
	const FIdentifierWords& Words = *Analysis.Context.GetQueryData<FIdentifierWords>();
	return HasNoPropertyChangedHook(Analysis, Class, Name, Words.PropertyHookPrefix, Words.PropertyHookSuffix);
}

bool AnalyzeDefinitionQualifierExpression(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& QualifierNode, FQualifier& OutQualifier)
{
	const FIdentifierWords& Words = *Analysis.Context.GetQueryData<FIdentifierWords>();
	OutQualifier = FQualifier();
	if (QualifierNode.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// TODO: a qualifier that is no identifier: a path, and any other expression
		return false;
	}
	const uLang::CUTF8StringView Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(QualifierNode)._Symbol.GetText();
	if (Name == Words.Super.ToStringView() || Name == Words.Local.ToStringView())
	{
		// TODO: `super`, which is analyzed as a value, and `local` with a qualifier or a context of its own
		return false;
	}

	switch (AnalyzeQualifierExpression(Analysis, QualifierNode, OutQualifier))
	{
	case EIdentifierQualifier::Ok:
		return true;
	case EIdentifierQualifier::Error:
		OutQualifier = FQualifier();
		return true;
	case EIdentifierQualifier::NotHandled:
	default:
		return false;
	}
}

// As the end of the context branch of AnalyzeIdentifier (LSA:14665-14696): no member of the context has the name, and
// the scope finds no extension method of it with Qualifier
static bool AnalyzeUnknownMember(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FQualifier& Qualifier, int32 ContextNode, const FExprCtx& ExprCtx,
	int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const TQueryHandle<FType> ContextResultType = Tree.Nodes[ContextNode].ResultType;
	const TQueryHandle<FType> ContextNormalType = ContextResultType.IsNullOrEmpty() ? TQueryHandle<FType>() : GetNormalType(Analysis, ContextResultType);
	const TQueryHandle<FType> ContextNormalValueType = GetContextValueType(Analysis, ContextNode);
	if (!ContextNormalValueType.IsNullOrEmpty() && !IsUnknownType(Analysis, ContextNormalValueType))
	{
		if (MayBeDefinedInDefaultInitializer(Context, Analysis.Project, uLang::CUTF8String(Identifier._Symbol.GetText())))
		{
			// TODO: a definition in the default of a data member that is a member of the data member's scope: with the
			// lookup of such a member
			return false;
		}
		// An extension method of the name in a module the scope does not use (LSA:14667-14680)
		uLang::CUTF8String Hint;
		if (ExprCtx.ResultContext == EResultContext::ResultIsCalled
			&& !GetMissingExtensionMethodHint(Context, Analysis.Project, Analysis.Scope, uLang::CUTF8String(Identifier._Symbol.GetText()), Qualifier, Hint))
		{
			return false;
		}
		const TQueryHandle<FType> PrintedContextType = GetPrintedType(Analysis, ContextNormalType);
		if (PrintedContextType.IsNullOrEmpty())
		{
			// TODO: the code of a type that is not handled (IsCodeNotHandled), as of a class that is the context
			return false;
		}
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier,
			uLang::CUTF8String("Unknown member `%s` in `%s`.%s%s", uLang::CUTF8String(Identifier._Symbol.GetText()).AsCString(), AsCode(Context, *PrintedContextType.Get()).AsCString(),
				CreateContextString(Analysis).AsCString(), Hint.AsCString()));
	}

	// As the CExprError of the unknown type that has the context (LSA:14694-14696)
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, Identifier), true, TQueryHandle<FType>(), MakeArrayView(&ContextNode, 1));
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

	// The qualifier is analyzed before the context (LSA:14452-14487). One that is an error makes the identifier one with no
	// context analyzed.
	FIdentifierQualifier IdentifierQualifier;
	switch (AnalyzeIdentifierQualifier(Analysis, Identifier, IdentifierQualifier))
	{
	case EIdentifierQualifier::Ok:
		break;
	case EIdentifierQualifier::Error:
		OutNode = AddError(Analysis, Identifier);
		return true;
	case EIdentifierQualifier::NotHandled:
	default:
		return false;
	}
	const bool bSuperQualified = IdentifierQualifier.bSuper;
	const FQualifier& Qualifier = IdentifierQualifier.Qualifier;
	if (Qualifier.IsLocal())
	{
		// TODO: `(local:)` on a name with a context, which no member has: with the first form that has one
		return false;
	}

	// Analyze the context subexpression: a use as any other, whose result is dotted
	int32 ContextNode = -1;
	if (!AnalyzeExpression(Analysis, *Identifier.Context(), ExprCtx.WithResultIsDotted().WithInReferenceableContext(), ContextNode))
	{
		return false;
	}

	const VerseInc::EAstNodeType ContextNodeType = Tree.Nodes[ContextNode].GetNodeType();
	const bool bModuleIdentifier = ContextNodeType == VerseInc::EAstNodeType::Identifier_Module || ContextNodeType == VerseInc::EAstNodeType::Identifier_ModuleAlias;
	// As VerifyAddSymbol of the extension field name of a called name, where the extension methods are looked up
	// (LSA:14660-14664)
	const bool bTooLongExtensionName = ExprCtx.ResultContext == EResultContext::ResultIsCalled && IsTooLongSymbol(MakeExtensionFieldOpName(Identifier._Symbol.GetText()));

	// A member with a qualifier, and one that is called of a name the scope finds extension methods of, is found below
	// by the type of the context, with the qualifier and the extension methods (LSA:14543-14559, 14660-14664)
	const bool bByContextType = Identifier.Qualifier()
		|| (ExprCtx.ResultContext == EResultContext::ResultIsCalled && !FoundNothing(LookupName(Context, Analysis.Scope, MakeExtensionFieldOpName(Identifier._Symbol.GetText()))));
	if (!bByContextType && (bModuleIdentifier || ContextNodeType == VerseInc::EAstNodeType::Identifier_Enum))
	{
		// The members of the module, the enumerators of the enumeration: what the context is alone has the name, with the
		// filter of those that are not accessible (LSA:14600-14640). Constrain of the context's type to the scope of the
		// member (LSA:14652) changes neither type: both are types of definitions.
		if (bTooLongExtensionName)
		{
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_TooLongIdentifier);
		}
		const FIdentifierLookup Lookup = LookupIdentifier(Context, Analysis.Scope, Identifier, Analysis.bReadByNoLink ? &LookupNameReadByNoLink : &LookupName);
		if (!FoundNothing(Lookup))
		{
			return ResolveLookup(Analysis, MakeIdentifierUse(Identifier, ExprArgs), Lookup, GetFoundDefinitions(Lookup), ContextNode, ExprCtx, OutNode, OutOverloaded);
		}
		return AnalyzeUnknownMember(Analysis, Identifier, Qualifier, ContextNode, ExprCtx, OutNode);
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

	TQueryHandle<FModuleParts> ContextModule;
	if (ContextKind == ETypeKind::Module)
	{
		// A module that is no identifier of one, as an element of a tuple of modules
		const TQueryHandle<FDefinition>& Module = static_cast<const FDefinitionType&>(*ContextNormalValueType.Get()).Definition.Declaration;
		if (!Module.IsNullOrEmpty())
		{
			ContextModule = IsModule(*Module.Get()) ? Module.Get()->Module : IsBuiltIn(*Module.Get()) ? TQueryHandle<FModuleParts>() : GetDefinedModule(Context, Module);
		}
		if (ContextModule.IsNullOrEmpty())
		{
			// TODO: a built-in module, and a module that no definition of the source gives a part
			return false;
		}
	}
	TQueryHandle<FDefinition> ContextEnumeration;
	TQueryHandle<FDefinition> ContextUnion;
	if (ContextKind == ETypeKind::TypeType)
	{
		// As CTypeType::FindInstanceMember (SemanticTypes.h:404-412): a type has the type members of its positive type,
		// which an enumeration and a union have alone (CNormalType::FindTypeMember). A type variable has none.
		const TQueryHandle<FType>& PositiveType = ContextNormalValueType.Get()->As<FTypeType>()->PositiveType;
		const TQueryHandle<FType> PositiveNormalType = PositiveType.IsNullOrEmpty() ? TQueryHandle<FType>() : GetNormalType(Analysis, PositiveType);
		const ETypeKind PositiveKind = PositiveNormalType.IsNullOrEmpty() ? ETypeKind::Unknown : PositiveNormalType.Get()->Kind;
		if (PositiveKind == ETypeKind::Unknown)
		{
			// TODO: a type whose positive type is unknown: with the first form that has one
			return false;
		}
		if (PositiveKind == ETypeKind::Enumeration)
		{
			// An enumeration that is no identifier of one, as a type alias of it
			ContextEnumeration = static_cast<const FDefinitionType&>(*PositiveNormalType.Get()).Definition.Declaration;
			if (ContextEnumeration.IsNullOrEmpty())
			{
				// TODO: an enumeration that no definition of the source makes
				return false;
			}
		}
		if (PositiveKind == ETypeKind::Union)
		{
			ContextUnion = static_cast<const FDefinitionType&>(*PositiveNormalType.Get()).Definition.Declaration;
		}
	}
	if (ContextKind == ETypeKind::Pointer || ContextKind == ETypeKind::Reference)
	{
		// No context has one: a `var` is in its reference, and the reference of a reference is none
		return false;
	}
	if (bSuperQualified)
	{
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier,
			uLang::CUTF8String("Qualifier (%s:) cannot be used when an identifier already has a context.", Words.Super.AsCString()));
		return MakeError();
	}

	const FClassType* ContextClass = ContextKind == ETypeKind::Class ? ContextNormalValueType.Get()->As<FClassType>() : nullptr;
	const bool bModuleQualifier = Qualifier.Type == FQualifier::EType::NominalType && IsModule(*Qualifier.Definition.Get());
	if (!Qualifier.IsUnspecified() && !(bModuleQualifier && !ContextModule.IsNullOrEmpty()))
	{
		// A qualifier that is a module is no type the context's is to be below (LSA:14549-14552): the members of the
		// context are found with it
		bool bOk = true;
		TQueryHandle<FType> QualifierType;
		if (ContextClass != nullptr)
		{
			if (!IsOkContextQualifier(Analysis, Qualifier, *ContextClass, bOk, QualifierType))
			{
				return false;
			}
		}
		else if (!ContextModule.IsNullOrEmpty() && Qualifier.Type == FQualifier::EType::NominalType)
		{
			// A module is a subtype of no class, interface, struct, enumeration or union (IsOkQualifier, LSA:21128-21131)
			const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Analysis.Project, Qualifier.Definition).Get();
			if (Declared.Kind != ETypeExpressionKind::IsType)
			{
				// TODO: a qualifier whose type is not handled (DeclaredTypeQuery)
				return false;
			}
			bOk = false;
			QualifierType = Declared.PositiveType;
		}
		else if (Qualifier.Type == FQualifier::EType::NominalType)
		{
			// As IsOkQualifier of a context that is no class (LSA:21128-21131): the type of the context is to be a subtype
			// of the qualifier's, which a module is not asked
			if (!bModuleQualifier)
			{
				const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Analysis.Project, Qualifier.Definition).Get();
				if (ContextNormalValueType.IsNullOrEmpty() || Declared.Kind != ETypeExpressionKind::IsType)
				{
					// TODO: a context that is an error, and a qualifier whose type is not handled (DeclaredTypeQuery)
					return false;
				}
				QualifierType = Declared.PositiveType;
				FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
				switch (IsSubtype(Relation, ContextNormalValueType, QualifierType))
				{
				case ESubtype::Yes:
					break;
				case ESubtype::No:
					bOk = false;
					break;
				case ESubtype::NotHandled:
				default:
					return false;
				}
			}
		}
		else
		{
			// TODO: the function of a parametric type as the qualifier of a member of a module or of a value that is no
			// class (LogicalScopeToNominalType, LSA:21063-21083)
			return false;
		}
		if (!bOk)
		{
			const TQueryHandle<FType> PrintedContextType = GetPrintedType(Analysis, ContextResultType);
			if (PrintedContextType.IsNullOrEmpty() || IsCodeNotHandled(Analysis.Context, QualifierType))
			{
				return false;
			}
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier,
				uLang::CUTF8String("`%s` is not a subtype of qualifier `%s`.", AsCode(Context, *PrintedContextType.Get()).AsCString(), AsCode(Context, *GetNormalType(QualifierType).Get()).AsCString()));
			return MakeError();
		}
	}

	const bool bArrayLength = ContextKind == ETypeKind::Array && Name == Words.Length;
	if (bArrayLength || (ContextKind == ETypeKind::Map && !ContextNormalValueType.Get()->As<FMapType>()->bWeak && Name == Words.Length))
	{
		// HACK: make the postfix dot operators work for arrays and maps without exposing too much postfix dot operator power
		// to abuse (LSA:14565-14594): the function of the Verse module, which the use calls
		const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
		TQueryHandle<FType> NegativeType = bArrayLength ? TQueryHandle<FType>(Context.Execute(ArrayTypeQuery, AnyType)) : TQueryHandle<FType>(Context.Execute(MapTypeQuery, AnyType, AnyType, false));
		if (ContextNormalType.Get()->Kind == ETypeKind::Reference)
		{
			NegativeType = Context.Execute(ReferenceTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False), NegativeType);
		}
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		if (Constrain(Relation, ContextResultType, NegativeType) != ESubtype::Yes)
		{
			// TODO: a relation that is not handled (TypeRelations.h)
			return false;
		}
		const TArray<TQueryHandle<FDefinition>> LengthDefinitions =
			FindModuleDefinitions(Context, Context.Execute(ModulePartsQuery, Analysis.Project, VerseLegacy::EPackageRole::Source, Words.VersePath), bArrayLength ? Words.ArrayLengthOp : Words.MapLengthOp);
		if (LengthDefinitions.Num() != 1)
		{
			// TODO: a program whose Verse module has another definition of the name
			return false;
		}
		return ResolveIdentifierToDefinitions(Analysis, MakeIdentifierUse(Identifier, ExprArgs), LengthDefinitions, ContextNode, ExprCtx, OutNode, OutOverloaded);
	}

	// As FindInstanceMember of the type (LSA:14597-14601): a class, an interface or a struct has what its scope has of
	// the name, its own and what it inherits, by the override links (CClass::FindInstanceMember,
	// LegacySemanticClass.cpp:667-720). Of an instance of a parametric class the definitions are the class's, and the
	// type of each has the instance's arguments. A type of any other kind has no member (CNormalType::FindInstanceMember).
	const bool bResultIsCalled = ExprCtx.ResultContext == EResultContext::ResultIsCalled;
	const uLang::CUTF8String ExtensionName = MakeExtensionFieldOpName(Identifier._Symbol.GetText());
	TArray<TQueryHandle<FDefinition>> Definitions;
	if (bTooLongExtensionName)
	{
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_TooLongIdentifier);
	}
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
		Definitions = Context.Execute(ScopeDefinitionsQuery, ClassScope, Name, Qualifier, Analysis.Scope.Get()->Package).Get()->Definitions.ToArray();
		if (Definitions.IsEmpty() && Name.ToStringView().StartsWith(Words.PropertyHookPrefix.ToStringView())
			&& !HasNoPropertyChangedHook(Analysis, Class, Name, Words.PropertyHookPrefix, Words.PropertyHookSuffix))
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
	else if (!ContextModule.IsNullOrEmpty())
	{
		// As CModule::FindInstanceMember: what the module has of the name. Constrain of the context's type to the module
		// (LSA:14652) changes neither type.
		const bool bReadByNoLink = Analysis.bReadByNoLink;
		if (GetModuleNameLookupKind(Context, ContextModule, Name, bReadByNoLink) != EIdentifierLookupKind::Scope)
		{
			// TODO: a declaration of the name in the module that may be no definition, and what a definition of the name in
			// a module under a compat constraint root constrains, which is not found after it (GetModuleNameLookupKind)
			return false;
		}
		Definitions = FindModuleDefinitions(Context, ContextModule, Name, Qualifier, Analysis.Scope.Get()->Package);
		if (bReadByNoLink && !RemoveConstrainedByLinkedFunctions(Context, GetProject(Analysis.Scope), Definitions))
		{
			return false;
		}
		EAccessNotHandled AccessNotHandled = EAccessNotHandled::None;
		if (!Identifier._bAllowUnrestrictedAccess && !FilterMemberDefinitions(Context, Analysis.Scope, Definitions, AccessNotHandled))
		{
			return false;
		}
	}
	else if (!ContextEnumeration.IsNullOrEmpty() || !ContextUnion.IsNullOrEmpty())
	{
		// As CEnumeration::FindTypeMember and CUnion::FindTypeMember: what the scope of the type has of the name. Constrain
		// of the context's type to the type (LSA:14652) changes neither type.
		const TQueryHandle<FScope> TypeScope = Context.Execute(ScopeQuery, !ContextEnumeration.IsNullOrEmpty() ? MakeEnumerationScopeKey(ContextEnumeration) : MakeUnionScopeKey(ContextUnion));
		Definitions = Context.Execute(ScopeDefinitionsQuery, TypeScope, Name, Qualifier, Analysis.Scope.Get()->Package).Get()->Definitions.ToArray();
		EAccessNotHandled AccessNotHandled = EAccessNotHandled::None;
		if (!Identifier._bAllowUnrestrictedAccess && !FilterMemberDefinitions(Context, Analysis.Scope, Definitions, AccessNotHandled))
		{
			return false;
		}
	}

	if (bResultIsCalled)
	{
		// A name with a context that is called also means the extension methods of the name that the scope finds, with
		// no filter but that of the package (LSA:14660-14664)
		if (GetResolveDefinitionKind(Context, Analysis.Scope, ExtensionName, Qualifier) != EIdentifierLookupKind::Scope)
		{
			// TODO: a lookup from the scope that is not handled (GetResolveDefinitionKind)
			return false;
		}
		Definitions.Append(Context.Execute(ResolveDefinitionQuery, Analysis.Scope, ExtensionName, Qualifier, Analysis.Scope.Get()->Package).Get()->Definitions);
		FilterByPackageVisibility(Context, Analysis.Scope, Definitions);
	}

	if (!Definitions.IsEmpty())
	{
		return ResolveIdentifierToDefinitions(Analysis, MakeIdentifierUse(Identifier, ExprArgs), Definitions, ContextNode, ExprCtx, OutNode, OutOverloaded);
	}

	return AnalyzeUnknownMember(Analysis, Identifier, Qualifier, ContextNode, ExprCtx, OutNode);
}

// As the lookup of AnalyzeIdentifier of `(super:)Name`, a name with no context (LSA:14452-14460, 14923-14944, 15081-15116):
// the function being defined, of which the Function case makes the function it overrides
static bool AnalyzeSuperQualifiedIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs,
	int32& OutNode, FOverloadedCallee* OutOverloaded)
{
	IQueryContext& Context = Analysis.Context;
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

	if (!IsMapped(Identifier))
	{
		// An identifier the desugarer made with no mapping, the `ToString` of a string interpolation: its glitches are on
		// the nearest node around it that has a mapping (FindMappedVstNode, LSA:14438-14440)
		const uLang::CUTF8String MadeName(Identifier._Symbol.GetText());
		if (Analysis.VstNode == nullptr || Identifier.Context() || Identifier.Qualifier() || Identifier.HasAttributes() || Identifier._bAllowUnrestrictedAccess
			|| IsReservedOperatorSymbol(*Context.GetQueryData<FOperatorNames>(), Identifier._Symbol.GetText())
			|| IsMacroWord(Words.MacroWords, Identifier._Symbol.GetText(), Analysis.UploadedAtFNVersion, Context.Execute(BuildSettingsQuery).Get()->bEnableUnions)
			|| Words.NotHandled.Contains(MadeName) || MadeName == Words.Type || MadeName == Words.Super || MadeName == Words.Local || MadeName == Words.True
			|| MadeName == Words.False || MadeName == Words.Self)
		{
			// TODO: one with more than a name, and a name AnalyzeIdentifier has a case for before any lookup (LSA:14442-14916)
			return false;
		}
		FIdentifierUse Use;
		Use.Name = MadeName;
		Use.MappedNode = Analysis.VstNode;
		Use.ReadWriteContext = ExprArgs.ReadWriteContext;
		const FQualifier NoQualifier;
		return ResolveName(Analysis, Use, nullptr, &NoQualifier, LookupName(Context, Analysis.Scope, MadeName), ExprCtx, OutNode, OutOverloaded);
	}
	if (!Identifier.GetMappedVstNode().Get()->IsA<VerseLegacy::Verse::Vst::Identifier>())
	{
		// An identifier the desugarer made of a localized message, mapped to the definition (SetNonReciprocalMappedVstNode),
		// with unrestricted access: no definition found is dropped for its access level (LSA:15052)
		const uLang::CUTF8String MadeName(Identifier._Symbol.GetText());
		if (!Identifier._bAllowUnrestrictedAccess || Identifier.Context() || Identifier.Qualifier() || Identifier.HasAttributes()
			|| IsReservedOperatorSymbol(*Context.GetQueryData<FOperatorNames>(), Identifier._Symbol.GetText())
			|| IsMacroWord(Words.MacroWords, Identifier._Symbol.GetText(), Analysis.UploadedAtFNVersion, Context.Execute(BuildSettingsQuery).Get()->bEnableUnions)
			|| Words.NotHandled.Contains(MadeName) || MadeName == Words.Type || MadeName == Words.Super || MadeName == Words.Local || MadeName == Words.True
			|| MadeName == Words.False || MadeName == Words.Self)
		{
			// TODO: one with more than a name or with the access of what is written, and a name AnalyzeIdentifier has a case
			// for before any lookup (LSA:14442-14916)
			return false;
		}
		const FQualifier NoQualifier;
		if (!Analysis.Self.Identity.IsZero() && !FoundNothing(LookupNameWithNoAccessFilter(Context, Analysis.Scope, MakeExtensionFieldOpName(MadeName.ToStringView()), NoQualifier)))
		{
			// TODO: the extension methods of the name, which are found from inside a class too (LSA:14949-14954)
			return false;
		}
		return ResolveName(Analysis, MakeIdentifierUse(Identifier, ExprArgs), nullptr, &NoQualifier, LookupNameWithNoAccessFilter(Context, Analysis.Scope, MadeName, NoQualifier), ExprCtx,
			OutNode, OutOverloaded);
	}

	// As the first branch (LSA:14442-14450), before the context, the qualifier and the attributes are looked at
	if (!Identifier._bAllowReservedOperators && IsReservedOperatorSymbol(*Context.GetQueryData<FOperatorNames>(), Identifier._Symbol.GetText()))
	{
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_ReservedOperatorName,
			uLang::CUTF8String("The operator name %s is reserved for future use.", uLang::CUTF8String(Identifier._Symbol.GetText()).AsCString()));
		OutNode = AddError(Analysis, Identifier);
		return true;
	}
	if (Identifier.Context())
	{
		return AnalyzeDottedIdentifier(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, OutOverloaded);
	}

	const auto IsName = [](const uLang::CUTF8String& Word, const VerseInc::CExpressionBase& Node) { return IsIdentifierNamed(Word, Node); };
	// The qualifier is validated and analyzed before the name is looked at (LSA:14452-14487)
	FIdentifierQualifier Qualifier;
	switch (AnalyzeIdentifierQualifier(Analysis, Identifier, Qualifier))
	{
	case EIdentifierQualifier::Ok:
		break;
	case EIdentifierQualifier::Error:
		OutNode = AddError(Analysis, Identifier);
		return true;
	case EIdentifierQualifier::NotHandled:
	default:
		return false;
	}
	const bool bSuperQualified = Qualifier.bSuper;

	// As what each case of a name AnalyzeIdentifier takes before any lookup says of a qualifier: QuotedName is the name as
	// the message of that case has it
	const auto ReportQualifierOnName = [&](const char* SuperFormat, const char* Format, const char* QuotedName)
	{
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
			bSuperQualified ? uLang::CUTF8String(SuperFormat, QuotedName) : uLang::CUTF8String(Format, QualifierAsCode(Words, Qualifier.Qualifier).AsCString(), QuotedName));
		OutNode = AddError(Analysis, Identifier);
		return true;
	};

	const uLang::CUTF8String IdentifierName(Identifier._Symbol.GetText());
	const bool bTypeMacro = IsName(Words.Type, Identifier) && ExprCtx.ResultContext == EResultContext::ResultIsCalledAsMacro;
	if (bTypeMacro || (!IsName(Words.Type, Identifier)
		&& IsMacroWord(Words.MacroWords, Identifier._Symbol.GetText(), Analysis.UploadedAtFNVersion, Context.Execute(BuildSettingsQuery).Get()->bEnableUnions)))
	{
		// As the innate macros (LSA:14698-14741)
		if (ExprCtx.ResultContext != EResultContext::ResultIsCalledAsMacro)
		{
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Can't use built-in macros other than to invoke them.");
			OutNode = AddError(Analysis, Identifier);
			return true;
		}
		if (Identifier.Qualifier())
		{
			const uLang::CUTF8String MacroName("macros (in this case '%s')", IdentifierName.AsCString());
			return ReportQualifierOnName("Qualifier (super:) cannot be used on %s", "Qualifier (%s:) cannot be used on %s", MacroName.AsCString());
		}

		// TODO: a CExprIdentifierBuiltInMacro, of a macro the analysis of macro calls has no case for (LSA:20446-20491)
		return false;
	}
	if (IsName(Words.Super, Identifier))
	{
		// As the `super` case (LSA:14843-14890)
		if (Identifier.Qualifier())
		{
			return ReportQualifierOnName("Qualifier (super:) cannot be used on %s)", "Qualifier (%s:) cannot be used on %s", bSuperQualified ? "'super'" : "super");
		}

		if (Identifier._Attributes.Num() > 0)
		{
			// TODO: ErrSemantic_AttributesNotAllowed of the attributes (MaybeAppendAttributesNotAllowedError)
			return false;
		}
		const auto ReportUnexpected = [&](const char* Message)
		{
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedIdentifier, Message);
			OutNode = AddError(Analysis, Identifier);
			return true;
		};
		if (Analysis.Function.Identity.IsZero())
		{
			return ReportUnexpected("`super` may only be used in a routine.");
		}
		if (Analysis.Self.Identity.IsZero())
		{
			return ReportUnexpected("`super` may only be used for classes.");
		}
		const FDeclaredType& SelfDeclared = *Context.Execute(DeclaredTypeQuery, Analysis.Project, Analysis.Self).Get();
		if (SelfDeclared.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: the class of a parametric type, which is no definition, and a class that is not handled (DeclaredTypeQuery)
			return false;
		}
		if (GetNormalType(SelfDeclared.PositiveType).Get()->Kind != ETypeKind::Class)
		{
			return ReportUnexpected("`super` may only be used for classes.");
		}
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Analysis.Project, Analysis.Self).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			// TODO: a class whose super types are not handled (SuperTypesQuery)
			return false;
		}
		const FSuperType& SuperClass = SuperTypes.SuperClass;
		if (SuperClass.Definition.Identity.IsZero())
		{
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_NoSuperclass,
				uLang::CUTF8String("Class `%s` does not have a superclass.", Analysis.Self.Get()->Name.AsCString()));
			OutNode = AddError(Analysis, Identifier);
			return true;
		}

		// The identifier of the super class, as the Class case of a name makes it (CExprIdentifierClass)
		const FDefinition& SuperDefinition = *SuperClass.Definition.Get();
		const FDeclaredType SuperDeclared = IsSourceMember(SuperDefinition) ? *Context.Execute(DeclaredTypeQuery, Analysis.Project, SuperClass.Definition).Get() : FDeclaredType();
		Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
		if (SuperDeclared.Kind != ETypeExpressionKind::IsType || !(SuperDeclared.PositiveType == SuperClass.PositiveType)
			|| !GetTypeLiteralConstraints(Analysis, SuperClass.Definition, Constraints))
		{
			// TODO: a built-in super class, an instance of a parametric class, and a class that is not handled
			return false;
		}
		FAnalyzedIdentifier Node;
		Node.Definition = SuperClass.Definition;
		OutNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Class, GetSourceId(Analysis, Identifier), true,
			Context.Execute(TypeTypeQuery, SuperDeclared.NegativeType, SuperDeclared.PositiveType, Constraints), Node);
		return true;
	}
	if (IsName(Words.Local, Identifier) && Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion >= Words.LocalVersion)
	{
		// As the `local` case (LSA:14895-14916), of one that is no qualifier of a name: AnalyzeIdentifierQualifier has that
		// one. Below the version `local` is looked up as any name.
		if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsQualifier)
		{
			// TODO: `local` as the qualifier of what is no identifier
			return false;
		}
		if (!IsControlScope(Analysis) && !HasFunction(Analysis.Scope))
		{
			// TODO: in a block of a class too (_ClassBlockClause): no query analyzes one
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier, uLang::CUTF8String("You can only use (%s:) in a function.", Words.Local.AsCString()));
		}
		else
		{
			ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_LocalMustBeUsedAsQualifier);
		}
		OutNode = AddError(Analysis, Identifier);
		return true;
	}
	// The name of an innate macro of another upload version is looked up as any name

	const bool bTrue = IsName(Words.True, Identifier);
	if ((bTrue || IsName(Words.False, Identifier)) && ExprCtx.ResultContext != EResultContext::ResultIsUsedAsType)
	{
		// As the `true` and `false` cases (LSA:14742-14803)
		if (Identifier.Qualifier())
		{
			return ReportQualifierOnName("Qualifier (super:) cannot be used on %s)", "Qualifier (%s:) cannot be used on %s", bTrue ? "'true'" : "'false'");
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
			return ReportQualifierOnName("Qualifier (super:) cannot be used on %s)", "Qualifier (%s:) cannot be used on %s", "'Self'");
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

		// The type is the class (CExprSelf::CExprSelf): of a parametric type the class itself, with its type variables
		const TQueryHandle<FType> SelfType = GetSelfClassType(Analysis);
		if (SelfType.IsNullOrEmpty())
		{
			// TODO: a class that is not handled (DeclaredTypeQuery), and a parametric type whose signature is not
			return false;
		}
		OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Self, GetSourceId(Analysis, Identifier), true, SelfType);
		return true;
	}

	if (bSuperQualified)
	{
		return AnalyzeSuperQualifiedIdentifier(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, OutOverloaded);
	}

	// The one way a query resolves a use. The qualifier is analyzed by the lookup, and is no node of the tree. `(local:)X`
	// is looked up in the scopes of the functions around alone (CScope::ResolveDefinition), and a name with any other
	// qualifier means no local: a local is of a control scope, whose qualifier is `(local:)` (CLogicalScope::AsQualifier).
	const bool bLocalQualifier = Qualifier.Qualifier.IsLocal();
	const FQualifier LocalQualifier = bLocalQualifier ? FQualifier::Local() : FQualifier();
	const uLang::CUTF8String Name(Identifier._Symbol.GetText());
	const FLookupNameFunction LookupNameFunction = Analysis.bReadByNoLink ? &LookupNameReadByNoLink : &LookupName;
	FIdentifierLookup Lookup = bLocalQualifier ? LookupName(Context, Analysis.Scope, Name, LocalQualifier) : LookupIdentifier(Context, Analysis.Scope, Identifier, LookupNameFunction);
	if (Lookup.Kind == EIdentifierLookupKind::Qualifier && !bLocalQualifier && !Qualifier.Qualifier.IsUnspecified())
	{
		// A qualifier the lookup does not analyze and the analysis above does, a type alias: the name is looked up with
		// what the alias names, as the lookup does of any other qualifier (LSA:14805-14815)
		Lookup = LookupNameFunction(Context, Analysis.Scope, Name, Qualifier.Qualifier);
	}
	return ResolveName(Analysis, MakeIdentifierUse(Identifier, ExprArgs), Identifier.Qualifier() ? &Qualifier.Qualifier : nullptr, bLocalQualifier || !Identifier.Qualifier() ? &LocalQualifier : nullptr, Lookup, ExprCtx,
		OutNode, OutOverloaded);
}

bool IsQualifiedMacroName(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Name)
{
	if (Name.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return false;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name);
	IQueryContext& Context = Analysis.Context;
	return Identifier.Qualifier() && !Identifier.Context()
		&& IsMacroWord(Context.GetQueryData<FIdentifierWords>()->MacroWords, Identifier._Symbol.GetText(), Analysis.UploadedAtFNVersion, Context.Execute(BuildSettingsQuery).Get()->bEnableUnions);
}

// Whether the attributes of Identifier are `<constructor>` and nothing else, as AnalyzeAttributes analyzes them
static bool HasConstructorAttributeAlone(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier)
{
	if (Identifier._Attributes.Num() != 1 || Identifier._Attributes[0]._Type != VerseInc::SAttribute::EType::Specifier)
	{
		return false;
	}
	FGlitchList Glitches;
	const FDefinitionAttribute Attribute = AnalyzeUseAttribute(Analysis.Context, Analysis.Project, Analysis.Owner, Analysis.Scope, Identifier._Attributes[0], Glitches);
	return Glitches.IsEmpty() && IsAttributeClass(Attribute, Analysis.Context.Execute(BuiltInTableQuery).Get()->ConstructorClass);
}

// As _ConstructorNegativeReturnType and _ConstructorCaptureScope of Node, the identifier of a function that has
// `<constructor>` (LSA:13906-13912, 16206-16207): the negative return type of the function and the scope the identifier
// is in. False if not handled.
static bool SetConstructorInvocation(FExpressionAnalysis& Analysis, int32 Node)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const TQueryHandle<FDefinition> Function = Tree.GetIdentifier(Node).Definition;
	if (IsBuiltIn(*Function.Get()) || IsParametricClassMember(*Function.Get()))
	{
		// TODO: a built-in function, and a function of an instance of a parametric class, whose negative return type has
		// the instance's arguments (SInstantiatedFunction::_NegativeReturnType)
		return false;
	}
	const FFunctionSignature& Signature = *Analysis.Context.Execute(FunctionSignatureQuery, Analysis.Project, Function).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature)
	{
		return false;
	}
	TQueryHandle<FType> NegativeReturnType = Signature.NegativeType.Get()->ReturnType;
	const TConstArrayView<FInstantiatedTypeVariable> Instantiated = Tree.GetInstantiatedTypeVariables(Node);
	if (!Instantiated.IsEmpty())
	{
		// As Instantiate (LSA:23877-23893): of a function with type variables, with the flow types of the use for them
		const TConstArrayView<TQueryHandle<FTypeVariableType>> TypeVariables = Signature.PositiveType.Get()->TypeVariables;
		if (TypeVariables.Num() != Instantiated.Num())
		{
			return false;
		}
		TArray<FTypeVariableSubstitution> Substitutions;
		Substitutions.Reserve(TypeVariables.Num());
		for (int32 Index = 0; Index < TypeVariables.Num(); ++Index)
		{
			Substitutions.Add(FTypeVariableSubstitution{TypeVariables[Index], Instantiated[Index].NegativeType, Instantiated[Index].PositiveType});
		}
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		NegativeReturnType = Substitute(Relation, NegativeReturnType, ETypePolarity::Negative, Substitutions);
		if (NegativeReturnType.Identity.IsZero())
		{
			// TODO: as Substitute
			return false;
		}
	}
	FAnalyzedIdentifier& Identifier = Tree.GetIdentifier(Node);
	Identifier.ConstructorNegativeReturnType = NegativeReturnType;
	Identifier.ConstructorCaptureScope = Analysis.CurrentScope;
	return true;
}

// Whether NodeType is of an identifier of a definition that is no function, or of a word that is none, on which an
// attribute is an error (MaybeAppendAttributesNotAllowedError, LSA:13778-14179, 14748-14898)
static bool IsIdentifierOfNoFunction(VerseInc::EAstNodeType NodeType)
{
	return NodeType == VerseInc::EAstNodeType::Identifier_Class || NodeType == VerseInc::EAstNodeType::Identifier_Enum || NodeType == VerseInc::EAstNodeType::Identifier_Union
		|| NodeType == VerseInc::EAstNodeType::Literal_Enum || NodeType == VerseInc::EAstNodeType::Identifier_Data || NodeType == VerseInc::EAstNodeType::Identifier_TypeAlias
		|| NodeType == VerseInc::EAstNodeType::Identifier_TypeVariable || NodeType == VerseInc::EAstNodeType::Identifier_Module || NodeType == VerseInc::EAstNodeType::Identifier_ModuleAlias
		|| NodeType == VerseInc::EAstNodeType::Literal_Logic || NodeType == VerseInc::EAstNodeType::Identifier_Self;
}

static bool IsQualifiedIdentifier(const VerseInc::CExpressionBase& Node)
{
	return Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node).Qualifier();
}

// As AnalyzeIdentifier of an identifier that may have attributes (LSA:13104-13131, 13900-13921). OutOverloaded: as
// ResolveIdentifierToDefinitions takes it.
static bool AnalyzeIdentifierWithAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs,
	int32& OutNode, FOverloadedCallee* OutOverloaded)
{
	if (!Identifier.HasAttributes())
	{
		return AnalyzeIdentifierImpl(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, OutOverloaded);
	}
	const bool bConstructorAlone = HasConstructorAttributeAlone(Analysis, Identifier);
	const int32 NumGlitches = Analysis.Glitches.Glitches.Num();
	if (!AnalyzeIdentifierImpl(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, OutOverloaded))
	{
		return false;
	}
	const bool bOverloaded = OutNode == -1 && OutOverloaded != nullptr && OutOverloaded->FunctionOverloads.Num() > 0;
	const bool bFunction = OutNode != -1 && Analysis.Tree.Nodes[OutNode].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function;
	bool bConstructor = bConstructorAlone;
	if (!bConstructorAlone)
	{
		if (Analysis.Glitches.Glitches.Num() != NumGlitches)
		{
			// TODO: what the attributes report of an identifier that is an error, or after another one of it
			return false;
		}
		if (!bOverloaded && !bFunction)
		{
			// The identifier of a `var` is under the node that reads the pointer (LSA:14046-14052)
			const int32 IdentifierNode = OutNode != -1 && Analysis.Tree.Nodes[OutNode].GetNodeType() == VerseInc::EAstNodeType::Invoke_PointerToReference
				? Analysis.Tree.GetChildren(OutNode)[0]
				: OutNode;
			if (IdentifierNode == -1 || !IsIdentifierOfNoFunction(Analysis.Tree.Nodes[IdentifierNode].GetNodeType()) || !IsMapped(Identifier))
			{
				// TODO: an identifier that is analyzed to another node, as a call of an accessor, and one with no mapping,
				// which the legacy analyzer reports at no location
				return false;
			}
			// The attributes are not analyzed (MaybeAppendAttributesNotAllowedError)
			AppendAttributesNotAllowedError(Analysis, Identifier, static_cast<const VerseInc::CExpressionBase&>(Identifier).GetErrorDesc());
			return true;
		}
		if (bOverloaded && (Identifier._Attributes.Num() != 1 || IsQualifiedIdentifier(*Identifier._Attributes[0]._Expression)))
		{
			// TODO: the attributes of functions with one name, of which those of access are analyzed first, and an
			// attribute with a qualifier, which is analyzed to tell (SeparateAccessAttributes)
			return false;
		}
		if (!AnalyzeFunctionIdentifierAttributes(Analysis, Identifier, bConstructor))
		{
			return false;
		}
		if (!bConstructor)
		{
			return true;
		}
	}
	if (bOverloaded)
	{
		OutOverloaded->bConstructor = true;
	}
	else if (!bFunction || !SetConstructorInvocation(Analysis, OutNode))
	{
		// TODO: `<constructor>` alone on what is no function (MaybeAppendAttributesNotAllowedError)
		return false;
	}
	if (ExprArgs.ArchetypeInstantiationContext != EArchetypeInstantiationContext::ConstructorInvocationCallee)
	{
		ReportGlitch(Analysis.Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_IdentifierConstructorAttribute);
	}
	return true;
}

bool AnalyzeIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode)
{
	return AnalyzeIdentifierWithAttributes(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, nullptr);
}

bool AnalyzeCalleeIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode,
	FOverloadedCallee& OutOverloaded)
{
	return AnalyzeIdentifierWithAttributes(Analysis, Identifier, ExprCtx, ExprArgs, OutNode, &OutOverloaded);
}

bool AnalyzeOperatorCallee(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Operator, const uLang::CUTF8String& Name, const FExprCtx& ExprCtx, int32& OutNode,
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

bool AnalyzeMadeIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& MappedNode, bool bMapped, const uLang::CUTF8String& Name, int32 Position, const FExprCtx& ExprCtx,
	int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	const FIdentifierWords& Words = *Context.GetQueryData<FIdentifierWords>();
	const uLang::CUTF8StringView NameView = Name.ToStringView();
	if (IsReservedOperatorSymbol(*Context.GetQueryData<FOperatorNames>(), NameView)
		|| IsMacroWord(Words.MacroWords, NameView, Analysis.UploadedAtFNVersion, Context.Execute(BuildSettingsQuery).Get()->bEnableUnions) || Words.NotHandled.Contains(Name)
		|| Name == Words.Type || Name == Words.Super || Name == Words.Local || Name == Words.True || Name == Words.False || Name == Words.Self)
	{
		// TODO: a name AnalyzeIdentifier has a case for before any lookup (LSA:14442-14916), of an identifier the legacy
		// analyzer makes
		return false;
	}

	FIdentifierUse Use;
	Use.Name = Name;
	Use.MappedNode = &MappedNode;
	Use.bMapped = bMapped;
	Use.Position = Position;

	const FQualifier NoQualifier;
	return ResolveName(Analysis, Use, nullptr, &NoQualifier, LookupName(Context, Analysis.Scope, Name), ExprCtx, OutNode, nullptr);
}

bool AnalyzeGeneratedLocalUse(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& MappedNode, bool bMapped, const TQueryHandle<FDefinition>& Local, int32 Position,
	const FExprCtx& ExprCtx, int32& OutNode)
{
	FIdentifierUse Use;
	Use.Name = Local.Get()->Name;
	Use.MappedNode = &MappedNode;
	Use.bMapped = bMapped;
	Use.Position = Position;

	// What ResolveDefinition finds of a generated symbol: the local alone
	TArray<TQueryHandle<FDefinition>> Definitions;
	Definitions.Add(Local);
	return ResolveIdentifierToDefinitions(Analysis, Use, Definitions, -1, ExprCtx, OutNode, nullptr);
}

bool ResolveOverloadedIdentifier(FExpressionAnalysis& Analysis, const FOverloadedCallee& Overloaded, const VerseInc::CExpressionBase& Invocation, const TQueryHandle<FDefinition>& Function,
	const TQueryHandle<FFunctionType>& FunctionType, TConstArrayView<FInstantiatedTypeVariable> InstantiatedTypeVariables, int32& OutNode)
{
	// As DeferredRequireAccessible and ValidateDefinitionUseOrOverride of the function that is chosen (LSA:16187-16193),
	// which are reported on the call. Several definitions none of which is accessible are left to the choice only on the
	// right of a dot, and of an identifier the desugarer made with unrestricted access, which requires no access.
	const FDefinitionUse Use = MakeDefinitionUse(Analysis);
	if (Overloaded.Identifier.bAllowUnrestrictedAccess ? !ValidateDefinitionUseOrOverride(Use, Invocation, Function) : !RequireUsable(Use, Invocation, Function))
	{
		return false;
	}
	bool bConstructor = false;
	if (!IsConstructorFunction(Analysis, Function, bConstructor))
	{
		return false;
	}

	if (!ValidateInitializerSelfUse(Analysis, Function, Invocation))
	{
		return false;
	}

	// A function of a module or of a class is in no capture scope (MaybeAddCapture). The context is read already.
	FAnalyzedIdentifier Node;
	Node.Definition = Function;
	Node.Context = Overloaded.Context;
	OutNode = Analysis.Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Function, GetSourceId(Analysis, *Overloaded.Identifier.MappedNode), Overloaded.Identifier.bMapped, FunctionType, Node,
		InstantiatedTypeVariables);
	return !Overloaded.bConstructor || SetConstructorInvocation(Analysis, OutNode);
}
