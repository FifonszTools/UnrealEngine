// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DefinitionNameQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Templates/UnrealTemplate.h"

#include <cstring>

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version: the reserved names
// 2 - the names of operators are those the analysis of an identifier has; the upload version tests are the legacy compiler's
// 3 - reports a `generator(..)` call that is a type and whose left side cannot be defined
static constexpr uint32 GDefinitionNameQueryVersion = 3;

// 1 - initial version
// 2 - a qualifier of a function that is the function's own name is not handled
static constexpr uint32 GDefinitionQualifierQueryVersion = 2;

// As SReservedSymbol of the legacy compiler (LegacyReservedSymbols.cpp)
struct FReservedSymbol
{
	uLang::CUTF8String Name;

	// The Verse version and the upload version the reservation is of
	uint32 VerseVersion = 0;
	uint32 FNVersion = 0;

	// As EIsReservedSymbolResult::ReservedFuture: before its versions a warning. If false the name is free before them.
	bool bFuture = false;
};
NESS_REFLECT_STRUCT(, FReservedSymbol, void, Name, VerseVersion, FNVersion, bFuture);

// The names a definition may not have
struct FReservedSymbols
{
	// As ReservedSymbols.inl, in its order, without the names it lists as not reserved
	TArray<FReservedSymbol> Symbols;

	FOperatorNames Operators;

	// `markup` and `class`: the class of that name is Epic's own
	uLang::CUTF8String MarkupClass;
	uLang::CUTF8String ClassMacro;
};
NESS_REFLECT_STRUCT(, FReservedSymbols, void, Symbols, Operators, MarkupClass, ClassMacro);

// From the reserved symbols and the names of CIntrinsicSymbols::Initialize of the legacy compiler
static FReservedSymbols MakeReservedSymbols()
{
	using VerseLegacy::EIsReservedSymbolResult;
	using VerseLegacy::EReservedSymbol;

	FReservedSymbols Reserved;
#define VISIT_RESERVED_SYMBOL(Name, Symbol, Reservation, VerseVersion, FNVersion) \
	if (Reservation != EIsReservedSymbolResult::NotReserved) \
	{ \
		Reserved.Symbols.Add(FReservedSymbol{uLang::CUTF8String(reinterpret_cast<const char*>(Symbol)), VerseVersion, FNVersion, Reservation == EIsReservedSymbolResult::ReservedFuture}); \
	}
	VERSE_ENUMERATE_RESERVED_SYMBOLS(VISIT_RESERVED_SYMBOL)
#undef VISIT_RESERVED_SYMBOL

	Reserved.Operators = MakeOperatorNames();
	Reserved.MarkupClass = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(EReservedSymbol::Markup));
	Reserved.ClassMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(EReservedSymbol::Class));
	return Reserved;
}

void AddReservedSymbols(FQueryRegistration& Registration)
{
	Registration.AddData(MakeReservedSymbols());
}

static void RegisterDefinitionNameQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&DefinitionNameQuery, "DefinitionNameQuery")
		.AddVersion(GDefinitionNameQueryVersion);
	AddReservedSymbols(Registration);
	AddAccessibility(Registration);

	AddIdentifierLookup(Session.RegisterQuery(&DefinitionQualifierQuery, "DefinitionQualifierQuery")
			.AddVersion(GDefinitionQualifierQueryVersion));
}
static const FQueryRegistrar GDefinitionNameQueriesRegistrar(&RegisterDefinitionNameQueries);

using VerseLegacy::EDiagnostic;
using VerseLegacy::EIsReservedSymbolResult;

// As IsReservedSymbol (LSA:24368-24379) and GetReservationForSymbol (LegacyReservedSymbols.cpp:50-121), for a package of the
// two versions
static EIsReservedSymbolResult IsReservedSymbol(const FReservedSymbols& Reserved, const uLang::CUTF8StringView& Name, uint32 EffectiveVerseVersion, uint32 UploadedAtFNVersion)
{
	if (IsReservedOperatorSymbol(Reserved.Operators, Name))
	{
		return EIsReservedSymbolResult::Reserved;
	}

	const FReservedSymbol* Symbol = Reserved.Symbols.FindByPredicate([&Name](const FReservedSymbol& Listed) { return Listed.Name.ToStringView() == Name; });
	if (Symbol == nullptr)
	{
		return EIsReservedSymbolResult::NotReserved;
	}

	if (EffectiveVerseVersion >= Symbol->VerseVersion && UploadedAtFNVersion >= Symbol->FNVersion)
	{
		return EIsReservedSymbolResult::Reserved;
	}
	return Symbol->bFuture ? EIsReservedSymbolResult::ReservedFuture : EIsReservedSymbolResult::NotReserved;
}

void RequireNonReservedSymbol(IQueryContext& Context, const VerseInc::CExprIdentifierUnresolved& Identifier, uint32 EffectiveVerseVersion, uint32 UploadedAtFNVersion, FGlitchList& Glitches)
{
	// As RequireNonReservedSymbol (LSA:23692-23709)
	const uLang::CUTF8String Symbol(Identifier._Symbol.GetText());
	switch (IsReservedSymbol(*Context.GetQueryData<FReservedSymbols>(), Symbol.ToStringView(), EffectiveVerseVersion, UploadedAtFNVersion))
	{
	case EIsReservedSymbolResult::Reserved:
		ReportGlitch(Glitches, Identifier, EDiagnostic::ErrSemantic_RedefinitionOfReservedIdentifier,
			uLang::CUTF8String("Cannot use reserved identifier `%s` as definition name.", Symbol.AsCString()));
		break;
	case EIsReservedSymbolResult::ReservedFuture:
		ReportGlitch(Glitches, Identifier, EDiagnostic::WarnSemantic_ReservedFutureIdentifier,
			uLang::CUTF8String("The identifier: `%s` has been reserved in a future version of Verse. You should rename this identifier.", Symbol.AsCString()));
		break;
	case EIsReservedSymbolResult::NotReserved:
		break;
	}
}

namespace
{
struct FDefinitionNameCheck
{
	IQueryContext& Context;
	const FReservedSymbols& Reserved;

	// As _Context._Package->_EffectiveVerseVersion and _UploadedAtFNVersion
	uint32 EffectiveVerseVersion = 0;
	uint32 UploadedAtFNVersion = 0;

	FGlitchList Glitches;

	void RequireNonReservedSymbol(const VerseInc::CExprIdentifierUnresolved& Identifier)
	{
		::RequireNonReservedSymbol(Context, Identifier, EffectiveVerseVersion, UploadedAtFNVersion, Glitches);
	}

	// As the check of an enumerator's name in AnalyzeMacroCall_Enum (LSA:6924-6970), EnumName the name of its enumeration
	void RequireNonReservedEnumerator(const VerseInc::CExprIdentifierUnresolved& Identifier, const uLang::CUTF8String& EnumName)
	{
		// One with a qualifier is not checked
		if (Identifier.Qualifier())
		{
			return;
		}

		const uLang::CUTF8String Symbol(Identifier._Symbol.GetText());
		const EIsReservedSymbolResult ReservedResult = IsReservedSymbol(Reserved, Symbol.ToStringView(), EffectiveVerseVersion, UploadedAtFNVersion);
		if (ReservedResult == EIsReservedSymbolResult::NotReserved)
		{
			return;
		}

		if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceNoReservedWordsAsEnumerators(UploadedAtFNVersion) && ReservedResult == EIsReservedSymbolResult::Reserved)
		{
			ReportGlitch(Glitches, Identifier, EDiagnostic::ErrSemantic_RedefinitionOfReservedIdentifier,
				uLang::CUTF8String("Enumerator `%s` aliases a reserved identifier. You must change the name or qualify it with the enumeration type: (%s:)%s",
					Symbol.AsCString(), EnumName.AsCString(), Symbol.AsCString()));
		}
		else
		{
			// Before that version a reserved name is a warning too
			ReportGlitch(Glitches, Identifier, EDiagnostic::WarnSemantic_ReservedFutureIdentifier,
				uLang::CUTF8String("Enumerator `%s` aliases a future reserved identifier. You should change the name or qualify it with the enumeration type: (%s:)%s",
					Symbol.AsCString(), EnumName.AsCString(), Symbol.AsCString()));
		}
	}

	// As AnalyzeDataDefinition (LSA:21641-21655). An extension field is an error, and its name is not checked.
	void CheckDataDefinition(const VerseInc::CExprIdentifierUnresolved& Name)
	{
		if (!Name.Context())
		{
			RequireNonReservedSymbol(Name);
		}
	}

	// As AnalyzeTypeDefinition (LSA:22613-22634)
	void CheckTypeDefinition(const FDefinition& Declaration, const VerseInc::CExprDefinition& Definition, const VerseInc::CExprIdentifierUnresolved& Name)
	{
		if (!IsTypeDefinitionLhsDefineable(Declaration, Definition))
		{
			// An error of the form of the left side, and no name is checked (LSA:22621): a `generator(..)` call, which
			// DefinitionQuery does not know to be a type. Any other is no definition, and not asked for.
			ReportGlitch(Glitches, *Definition.Element(), EDiagnostic::ErrSemantic_LhsNotDefineable);
			return;
		}

		// Epic's own code may name a class `markup` (LSA:22625-22630)
		const bool bIsEpicMarkupClass = !Declaration.bLive && IsModuleOrSnippet(*Declaration.Scope.Get()) && CanAccessEpicInternal(Context, Declaration.Scope)
			&& IsMarkupClassDefinition(Definition, Name);
		if (!bIsEpicMarkupClass)
		{
			RequireNonReservedSymbol(Name);
		}
	}

	// As IsMarkupClassDefinition (LSA:23677-23689)
	bool IsMarkupClassDefinition(const VerseInc::CExprDefinition& Definition, const VerseInc::CExprIdentifierUnresolved& Name) const
	{
		if (Name._Symbol.GetText() != Reserved.MarkupClass.ToStringView() || !Definition.Value() || Definition.Value()->GetNodeType() != VerseInc::EAstNodeType::MacroCall)
		{
			return false;
		}
		const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(*Definition.Value()).Name();
		return MacroName.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
			&& static_cast<const VerseInc::CExprIdentifierUnresolved&>(MacroName)._Symbol.GetText() == Reserved.ClassMacro.ToStringView();
	}
};
} // namespace

void DefinitionNameQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(IsSourceMember(Declaration));

	const FScope& Scope = *Declaration.Scope.Get();
	FDefinitionNameCheck Check{Context, *Context.GetQueryData<FReservedSymbols>(), Scope.Package.Get()->EffectiveVerseVersion, GetUploadedAtFNVersion(Scope)};
	FDefinitionValidation Result;

	const VerseInc::CExpressionBase& Node = *Declaration.Node.Get();
	if (Declaration.Kind == EDeclarationKind::Enumerator)
	{
		check(Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && Scope.Kind == EScopeKind::Enumeration);
		Check.RequireNonReservedEnumerator(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node), Scope.Type.Get()->Name);
	}
	else if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		// The choice AnalyzeDefinition makes (LSA:21278-21390), which is the declaration's kind, and the check of each choice
		const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(Node);
		const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(DefinitionNode);
		switch (Declaration.Kind)
		{
		case EDeclarationKind::Function:
			// As AnalyzeFunctionDefinition (LSA:9802-9805), by the name as it is written: of an extension method not
			// that of its operator
			if (Name != nullptr)
			{
				Check.RequireNonReservedSymbol(*Name);
			}
			break;

		case EDeclarationKind::Parameter:
		case EDeclarationKind::TypeVariable:
			// As ValidateDefinitionIdentifier of a parameter and of a type variable of a `where` (LSA:9196, 8981)
			if (Name != nullptr)
			{
				Check.RequireNonReservedSymbol(*Name);
			}
			break;

		case EDeclarationKind::Data:
			if (Name != nullptr)
			{
				Check.CheckDataDefinition(*Name);
			}
			break;

		case EDeclarationKind::TypeDefinition:
		case EDeclarationKind::Module:
			if (Name != nullptr)
			{
				Check.CheckTypeDefinition(Declaration, DefinitionNode, *Name);
			}
			break;

		case EDeclarationKind::TypeIfGenerators:
			// A `generator` call is a type definition where the package's upload version has generators, else what a
			// definition of no kind is (LSA:21329-21334)
			if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnableGenerators(Check.UploadedAtFNVersion))
			{
				if (Name != nullptr)
				{
					Check.CheckTypeDefinition(Declaration, DefinitionNode, *Name);
				}
			}
			else if (Name != nullptr && (DefinitionNode.ValueDomain() || !IsModuleOrSnippet(Scope)))
			{
				Check.CheckDataDefinition(*Name);
			}
			break;

		case EDeclarationKind::TypeUnlessDefined:
			// TODO: a `castable_subtype` family call is a type definition unless a definition of that name is in scope, and
			// otherwise a type alias or data (the IsBuiltIn test of AnalyzeDefinition, LSA:21318-21327)
			Result.bNotHandled = true;
			break;

		case EDeclarationKind::Import:
			// As AnalyzeImport (LSA:22776-22803): no name is checked where the scope is an error. One whose left side is
			// an error is no Import (DefinitionQuery).
			if (Name != nullptr && IsModuleOrSnippet(Scope))
			{
				Check.RequireNonReservedSymbol(*Name);
			}
			break;

		case EDeclarationKind::TypeAlias:
			// AnalyzeTypeAlias, which a definition with no value domain in a module or snippet goes to, checks no name
			// (LSA:21383-21387)
			break;

		case EDeclarationKind::NotADefinition:
		case EDeclarationKind::NotDefinable:
		case EDeclarationKind::Using:
		case EDeclarationKind::Block:
		case EDeclarationKind::AssertKeep:
		case EDeclarationKind::Enumerator:
			break;
		}
	}

	if (Result.bNotHandled)
	{
		Check.Glitches.Glitches.Reset();
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Check.Glitches));
}

namespace
{
// As CModule::AsNameCString: the last name of the module's path
uLang::CUTF8String GetModuleName(const uLang::CUTF8String& Path)
{
	const char* LastSlash = std::strrchr(Path.AsCString(), '/');
	return uLang::CUTF8String(LastSlash != nullptr ? LastSlash + 1 : Path.AsCString());
}

// As VerifyQualificationIsOk of the legacy compiler (LSA:21135-21205), of the qualifier of the name Definition defines
struct FQualificationCheck
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const FDefinition& Declaration;

	// As QualifierVstNode: the qualifier
	const VerseInc::CExpressionBase& Node;

	FGlitchList& Glitches;

	// As QualifiedType: the definition of the module, class or enumeration
	TQueryHandle<FDefinition> Qualified;

	// It is the class of a parametric type, whose name `c(t)` no query makes
	bool bQualifiedIsParametric = false;

	void Report(uLang::CUTF8String Message)
	{
		ReportGlitch(Glitches, Node, EDiagnostic::ErrSemantic_InvalidQualifier, MoveTemp(Message));
	}

	// As CDefinition::AsNameCString and, of a type that is no class of a parametric type, AsCode. False if not handled.
	bool GetQualifiedName(uLang::CUTF8String& OutName) const
	{
		const FDefinition& QualifiedDefinition = *Qualified.Get();
		if (IsModule(QualifiedDefinition))
		{
			OutName = GetModuleName(QualifiedDefinition.Module.Get()->Path);
			return true;
		}

		// TODO: the name of the class of a parametric type, `c(t)`, and of a built-in definition
		OutName = QualifiedDefinition.Name;
		return !bQualifiedIsParametric && !IsBuiltIn(QualifiedDefinition);
	}

	// False if not handled
	bool Verify(const FQualifier& Qualifier, uint32 UploadedAtFNVersion)
	{
		switch (Qualifier.Type)
		{
		case FQualifier::EType::LogicalScope:
		{
			// As LogicalScopeToNominalType (LSA:21063-21082): the class a function with no return type has as its body
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (GetClassMacroCall(Context, *Qualifier.Definition.Get(), ClassKind) == nullptr)
			{
				Report("Qualifier could not be resolved to anything usable.");
				return true;
			}
			bQualifiedIsParametric = true;
			Qualified = Qualifier.Definition;
			return VerifyNominalType();
		}
		case FQualifier::EType::NominalType:
			Qualified = Qualifier.Definition;
			return VerifyNominalType();

		case FQualifier::EType::Local:
			// No member is in a control scope, and a parameter, which is in its function's, is not checked here
			if (VerseLegacy::VerseFN::UploadedAtFNVersion::ImprovedCheckForIncorrectUseOfLocal(UploadedAtFNVersion)
				? Declaration.Scope.Get()->Kind != EScopeKind::Function
				: !HasFunction(Declaration.Scope))
			{
				Report("The (local:) qualifier should only be used on identifiers within functions.");
			}
			return true;

		case FQualifier::EType::Unknown:
			// Not a qualifier, nothing to do
			return true;
		}
		return true;
	}

	bool VerifyNominalType()
	{
		const FScope& ParentScope = *Declaration.Scope.Get();
		if (IsModuleOrSnippet(ParentScope))
		{
			const FModuleParts& Module = *GetModule(Declaration).Get();
			if (Qualified == Context.Execute(ModuleDefinitionQuery, Module.Project, Module.Path))
			{
				return true;
			}

			uLang::CUTF8String QualifiedName;
			if (!GetQualifiedName(QualifiedName))
			{
				return false;
			}
			Report(uLang::CUTF8String("Qualifier on definition '%s' in module '%s' must be the module itself, not '%s'.",
				Declaration.Name.AsCString(), GetModuleName(Module.Path).AsCString(), QualifiedName.AsCString()));
			return true;
		}

		// As ParentScope->ScopeAsType(): a class or an enumeration. A function is none, and a parameter is not checked here.
		check(ParentScope.Kind == EScopeKind::Class || ParentScope.Kind == EScopeKind::Enumeration);
		const TQueryHandle<FDefinition>& EnclosingType = ParentScope.Type;
		bool bOkQualifier = false;
		if (ParentScope.Kind == EScopeKind::Class)
		{
			// As IsQualifierValidForClass (LSA:21104-21118): the class, or one it inherits from, an instance of a
			// parametric class as its class
			const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, EnclosingType).Get();
			bOkQualifier = Closure.OriginalAndInherited.ContainsByPredicate([this](const FClassAtVersion& Inherited) { return Inherited.Class == Qualified; });
			if (!bOkQualifier && (Closure.bCyclic || Closure.bNotHandled))
			{
				// The class may inherit more
				return false;
			}
		}
		else
		{
			// As IsSubtype of an enumeration and a nominal type: the enumeration itself
			bOkQualifier = EnclosingType == Qualified;
		}

		if (!bOkQualifier)
		{
			// TODO: AsCode of the class of a parametric type, `c(t)`
			uLang::CUTF8String QualifiedName;
			if (EnclosingType.Get()->Kind == EDeclarationKind::Function || !GetQualifiedName(QualifiedName))
			{
				return false;
			}
			Report(uLang::CUTF8String("Qualifier on definition is invalid, `%s` doesn't inherit from or implement `%s`", EnclosingType.Get()->Name.AsCString(), QualifiedName.AsCString()));
			return true;
		}

		if (ParentScope.Kind == EScopeKind::Class)
		{
			// The qualifier is a class or an interface: it has a definition of the name, its own or one it inherits
			// (CClass::FindDefinitions, for no package)
			if (IsBuiltIn(*Qualified.Get()))
			{
				// TODO: the definitions of a built-in class
				return false;
			}

			const FClassDefinitions& Found = *Context.Execute(ClassDefinitionsQuery, Project, Qualified, Declaration.Name, GetSuperTypeContextVersion(TQueryHandle<FDesugaredPackage>())).Get();
			if (Found.Kind == EClassDefinitionsKind::SuperType || Found.Kind == EClassDefinitionsKind::Member)
			{
				return false;
			}
			if (Found.Definitions.IsEmpty())
			{
				uLang::CUTF8String QualifiedName;
				if (!GetQualifiedName(QualifiedName))
				{
					return false;
				}
				Report(uLang::CUTF8String("Qualifier on definition is invalid; the class `%s` doesn't define `%s`.", QualifiedName.AsCString(), Declaration.Name.AsCString()));
			}
		}
		return true;
	}
};
} // namespace

FDefinitionQualifier AnalyzeDefinitionQualifier(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition, FGlitchList* Glitches)
{
	const FDefinition& Declaration = *Definition.Get();
	check(IsSourceMember(Declaration));

	FDefinitionQualifier Result;

	// The name the definition defines, as TryAnalyzeDefinitionLhs finds it, and of an enumerator the identifier it is
	const VerseInc::CExpressionBase& Node = *Declaration.Node.Get();
	const VerseInc::CExprIdentifierUnresolved* Name = nullptr;
	if (Declaration.Kind == EDeclarationKind::Enumerator)
	{
		Name = &static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node);
	}
	else if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		Name = GetDefinedName(static_cast<const VerseInc::CExprDefinition&>(Node));
	}
	if (Name == nullptr || !Name->Qualifier())
	{
		return Result;
	}
	const VerseInc::CExpressionBase& Qualifier = *Name->Qualifier();

	// Who analyzes the qualifier: AnalyzeDefinitionQualifier, which verifies it, or ProcessQualifier, which verifies it from
	// the upload version that enforces qualified names. Each from the scope the definition is written in.
	const FScope& ScopeData = *Declaration.Scope.Get();
	TQueryHandle<FScope> Scope = Declaration.Scope;
	bool bAnalyzed = false;
	Result.bVerified = VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceCorrectQualifiedNames(GetUploadedAtFNVersion(ScopeData));
	EDefinitionKind DefinitionKind = EDefinitionKind::Data;
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	switch (Declaration.Kind)
	{
	case EDeclarationKind::Function:
		// As AnalyzeFunctionDefinition (LSA:9987-9999)
		bAnalyzed = Result.bVerified = true;
		break;

	case EDeclarationKind::Data:
		// As AnalyzeDataDefinition (LSA:21763-21771), which makes no definition of an extension field (LSA:21645-21652)
		bAnalyzed = Result.bVerified = !Name->Context();
		break;

	case EDeclarationKind::Enumerator:
		// As AnalyzeMacroCall_Enum (LSA:6980), from the scope the enumeration is written in
		bAnalyzed = true;
		Scope = ScopeData.Parent;
		break;

	case EDeclarationKind::Module:
		// As AnalyzeMacroCall_Module (LSA:5320), of a definition that gives its module a part
		bAnalyzed = !GetDefinedModule(Context, Definition).Identity.IsZero();
		break;

	case EDeclarationKind::TypeDefinition:
	case EDeclarationKind::TypeAlias:
		if (!GetDefinitionKind(Context, Declaration, DefinitionKind))
		{
			// TODO: a `union`, ErrSemantic_Unsupported of its qualifier too (RequireUnqualifiedIdentifier, LSA:22659), and a
			// definition whose kind is not stated
			Result.Kind = EIdentifierLookupKind::Qualifier;
		}
		else if (DefinitionKind == EDefinitionKind::TypeAlias)
		{
			// As AnalyzeTypeAlias (LSA:22706)
			bAnalyzed = true;
		}
		else if (DefinitionKind == EDefinitionKind::Enumeration)
		{
			// As AnalyzeMacroCall_Enum (LSA:7066), of a macro it makes an enumeration of
			bAnalyzed = GetEnumMacroCall(Context, Declaration) != nullptr;
		}
		else
		{
			// As AnalyzeMacroCall_Class (LSA:5502), of a macro it makes a class of. Not of `scoped{..}`.
			bAnalyzed = GetClassMacroCall(Context, Declaration, ClassKind) != nullptr;
		}
		break;

	case EDeclarationKind::Parameter:
		// TODO: as CreateExplicitParamDataDefinition (LSA:9204-9209), of a parameter it makes a definition of: a class as
		// the qualifier is to have a definition of the name, and one that names the function is a ring of its signature
	case EDeclarationKind::TypeUnlessDefined:
	case EDeclarationKind::TypeIfGenerators:
		// TODO: a type alias or data, by what is in scope and by the package's upload version (AnalyzeDefinition)
		Result.Kind = EIdentifierLookupKind::Qualifier;
		break;

	case EDeclarationKind::Import:
	case EDeclarationKind::TypeVariable:
		// AnalyzeImport and CreateImplicitParamTypeVariable analyze no qualifier
	case EDeclarationKind::NotADefinition:
	case EDeclarationKind::NotDefinable:
	case EDeclarationKind::Using:
	case EDeclarationKind::Block:
	case EDeclarationKind::AssertKeep:
		break;
	}

	if (!bAnalyzed || Result.Kind != EIdentifierLookupKind::Scope)
	{
		return Result;
	}
	Result.Node = &Qualifier;
	Result.Scope = Scope;

	FAnalyzedQualifier Analyzed;
	if (Qualifier.HasAttributes())
	{
		// TODO: ErrSemantic_AttributeNotAllowed of the qualifier (AnalyzeExpressionAst), which is analyzed all the same
		Analyzed.Kind = EIdentifierLookupKind::Qualifier;
	}
	else if (Declaration.Kind == EDeclarationKind::Function && IsLocalQualifier(Context, Scope, Qualifier))
	{
		// The function is the one being analyzed (_Context._Function, LSA:9989), whatever scope it is written in
		Analyzed.Qualifier = FQualifier::Local();
	}
	else if (Declaration.Kind == EDeclarationKind::Function && VerseInc::IsPlainIdentifier(Qualifier, Declaration.Name))
	{
		// TODO: ErrSemantic_Unimplemented, "The signature of function `F` depends on itself." (LSA:23824), of `(F:)F()`: the
		// qualifier is analyzed in the task of the function's signature (LSA:9987-9999), and its name means the function
		Analyzed.Kind = EIdentifierLookupKind::Qualifier;
	}
	else
	{
		// TODO: what the lookup of the qualifier's name reports (AnalyzeIdentifier: 3506, 3588), and
		// ErrSemantic_InvalidQualifier, "Qualifier does not refer to a scope.", of a type that is no nominal type. The
		// checks of a use of each of its names are DefinitionUseValidationQuery's.
		Analyzed = AnalyzeQualifier(Context, Scope, Qualifier, &LookupName, Glitches);
		Result.bNamesLookedUp = true;
	}
	Result.Kind = Analyzed.Kind;
	Result.Qualifier = Analyzed.Qualifier;
	return Result;
}

void DefinitionQualifierQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();

	FDefinitionValidation Result;
	FGlitchList Glitches;

	const FDefinitionQualifier Analyzed = AnalyzeDefinitionQualifier(Context, Definition, &Glitches);
	if (Analyzed.Kind != EIdentifierLookupKind::Scope)
	{
		Result.bNotHandled = true;
	}
	else if (Analyzed.Node != nullptr && Analyzed.bVerified)
	{
		FQualificationCheck Check{Context, Project, Declaration, *Analyzed.Node, Glitches};
		Result.bNotHandled = !Check.Verify(Analyzed.Qualifier, GetUploadedAtFNVersion(*Declaration.Scope.Get()));
	}

	if (Result.bNotHandled)
	{
		Glitches.Glitches.Reset();
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
