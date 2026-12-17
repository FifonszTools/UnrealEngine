// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/UnknownIdentifierAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/ExtensionMethodAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"

#include "uLang/Common/Containers/Set.h"
#include "uLang/Common/Text/Unicode.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringView.h"


// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// A definition a hint names, with the module that has it
struct FPossibleDefinition
{
	TQueryHandle<FDefinition> Definition;

	// As Definition->_EnclosingScope: the module the definition is a member of
	TQueryHandle<FModuleParts> Module;

	// As _ExtensionFieldAccessorKind of a function that is not Function
	bool bExtensionField = false;
};

struct FUnknownIdentifierWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// `class`, `struct`, `interface` and `module`: the macros whose body has the members of a scope
	TOffsetArray<FOffsetString> ScopeMacros;
};
NESS_REFLECT_STRUCT(, FUnknownIdentifierWords, void, ScopeMacros);

static FUnknownIdentifierWords MakeUnknownIdentifierWords()
{
	using VerseLegacy::EReservedSymbol;
	FUnknownIdentifierWords Words;
	for (const EReservedSymbol Symbol : {EReservedSymbol::Class, EReservedSymbol::Struct, EReservedSymbol::Interface, EReservedSymbol::Module})
	{
		Words.ScopeMacros.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(Symbol)));
	}
	return Words;
}

void AddUnknownIdentifierAnalysis(FQueryRegistration& Registration)
{
	Registration.AddData(MakeUnknownIdentifierWords());

	// For the version a definition is available from (GetCombinedAvailableVersion)
	AddAvailableWords(Registration);
}

// As ConvertFullVersePathToRelativeDotSyntax (LSA:14276-14315)
static uLang::CUTF8String ConvertFullVersePathToRelativeDotSyntax(const uLang::CUTF8StringView& FullVersePath, const uLang::CUTF8StringView& BaseVersePath)
{
	const uLang::UTF8Char* ChFull;
	const uLang::UTF8Char* ChBase;
	const uLang::UTF8Char* CommonFull = nullptr;

	// Find common portion of path
	for (ChFull = FullVersePath._Begin, ChBase = BaseVersePath._Begin; ChFull < FullVersePath._End && ChBase < BaseVersePath._End; ++ChFull, ++ChBase)
	{
		if (*ChFull == '/' && *ChBase == '/')
		{
			CommonFull = ChFull;
		}
		else if (uLang::CUnicode::ToUpper_ASCII(*ChFull) != uLang::CUnicode::ToUpper_ASCII(*ChBase))
		{
			break;
		}
	}

	if (ChFull == FullVersePath._End || ChBase == BaseVersePath._End)
	{
		CommonFull = ChFull;
	}

	if (!CommonFull)
	{
		return uLang::CUTF8String();
	}

	// Skip slash in full path if any
	if (CommonFull < FullVersePath._End && *CommonFull == '/')
	{
		++CommonFull;
	}

	uLang::CUTF8String Ret = uLang::CUTF8StringView(CommonFull, FullVersePath._End);
	return Ret.Replace("/", ".");
}

// The strings of a TSet the legacy analyzer fills with Strings, in the order it goes over them. The order of a set is that
// of its table, which is the order the strings were added in where two of them want one place: false where it is, as the
// order the legacy analyzer finds the definitions of a name in is not known.
static bool GetSetOrder(const TArray<uLang::CUTF8String>& Strings, TArray<uLang::CUTF8String>& OutOrdered)
{
	uLang::TSet<uLang::CUTF8String> Forward;
	uLang::TSet<uLang::CUTF8String> Backward;
	for (int32 Index = 0; Index < Strings.Num(); ++Index)
	{
		Forward.Insert(Strings[Index]);
		Backward.Insert(Strings[Strings.Num() - 1 - Index]);
	}

	TArray<uLang::CUTF8String> BackwardOrdered;
	for (const uLang::CUTF8String& String : Forward)
	{
		OutOrdered.Add(String);
	}
	for (const uLang::CUTF8String& String : Backward)
	{
		BackwardOrdered.Add(String);
	}
	return OutOrdered == BackwardOrdered;
}

// As what CreateGlitchForMissingUsing puts after a message and CreateContextString (LSA:14355-14430): the names
// PossibleDefinitions, definitions of Name, could be written with from Scope, and the `using`s that would find them and
// those of them that are extension methods. Empty of no definition. False if not handled.
static bool CreateMissingUsingHint(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name,
	const TArray<FPossibleDefinition>& PossibleDefinitions, uLang::CUTF8String& OutHint)
{
	const TQueryHandle<FDesugaredPackage>& ScopePackage = Scope.Get()->Package;

	TArray<uLang::CUTF8String> UsingStatementList;
	TArray<uLang::CUTF8String> RelativeVersePathList;
	for (const FPossibleDefinition& PossibleDefinition : PossibleDefinitions)
	{
		// Test if the definition comes from the same Verse path as the current context. In this case a relative path can be
		// used, but not if it's an extension method.
		const TQueryHandle<FDesugaredPackage> DefinitionPackage = GetEnclosingScopePackage(Context, Project, *PossibleDefinition.Definition.Get());
		const uLang::CUTF8String& DefinitionPath = PossibleDefinition.Module.Get()->Path;
		if (!PossibleDefinition.bExtensionField && !DefinitionPackage.Identity.IsZero() && !ScopePackage.Identity.IsZero()
			&& DefinitionPackage.Get()->Settings.Get()->Settings._VersePath == ScopePackage.Get()->Settings.Get()->Settings._VersePath)
		{
			const uLang::CUTF8String ScopePath = GetScopePath(Scope);
			uLang::CUTF8String RelativeVersePath = ConvertFullVersePathToRelativeDotSyntax(DefinitionPath.ToStringView(), ScopePath.ToStringView());
			if (!RelativeVersePath.IsEmpty())
			{
				RelativeVersePath += ".";
			}
			RelativeVersePath += Name;
			RelativeVersePathList.AddUnique(RelativeVersePath);
		}
		else
		{
			// We need a using statement
			UsingStatementList.AddUnique(DefinitionPath);
		}
	}

	TArray<uLang::CUTF8String> UsingStatements;
	TArray<uLang::CUTF8String> RelativeVersePaths;
	if (!GetSetOrder(UsingStatementList, UsingStatements) || !GetSetOrder(RelativeVersePathList, RelativeVersePaths))
	{
		// TODO: the order of two strings of a set that want one place of its table, which is the order the legacy analyzer
		// finds the definitions in (IterateRecurseLogicalScopes): with the order the modules of the program are made in
		return false;
	}

	// Make something readable from the available information.
	uLang::CUTF8String Extra;
	if (!RelativeVersePaths.IsEmpty())
	{
		Extra = " Did you mean ";
		if (RelativeVersePaths.Num() > 1)
		{
			Extra += "any of: ";
			for (const uLang::CUTF8String& RelativeVersePath : RelativeVersePaths)
			{
				Extra += uLang::CUTF8String("\n%s", RelativeVersePath.AsCString());
			}
		}
		else
		{
			Extra += RelativeVersePaths[0];
		}
	}
	if (!UsingStatements.IsEmpty())
	{
		if (RelativeVersePaths.IsEmpty())
		{
			Extra += " Did you forget to specify ";
		}
		else
		{
			Extra += " or did you forget to specify ";
		}
		if (UsingStatements.Num() > 1)
		{
			Extra += "one of:";
			for (const uLang::CUTF8String& UsingStatement : UsingStatements)
			{
				Extra += uLang::CUTF8String("\nusing { %s }", UsingStatement.AsCString());
			}
		}
		else
		{
			Extra += uLang::CUTF8String("using { %s }", UsingStatements[0].AsCString());
		}
	}
	OutHint = Extra;
	return true;
}

// As the walk of the modules of the program for the definitions of Name (LSA:14963-14974): what each module has of it,
// with Qualifier and for ContextPackage, or with no qualifier and for no package. False if not handled.
static bool FindDefinitionsInModules(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const uLang::CUTF8String& Name, TArray<FPossibleDefinition>& OutDefinitions,
	const FQualifier& Qualifier = FQualifier(), const TQueryHandle<FDesugaredPackage>& ContextPackage = TQueryHandle<FDesugaredPackage>())
{
	// Every module of the program: those no snippet makes, a module with no part among them, and those `module{..}`
	// definitions make. The walk comes to no module of a compat constraint root.
	TArray<uLang::CUTF8String> Paths;
	for (const FModuleParts& Module : Context.Execute(ProjectModulesQuery, Project).Get()->Modules)
	{
		if (Module.Root == VerseLegacy::EPackageRole::Source)
		{
			Paths.Add(Module.Path);
		}
	}
	for (const FProjectModulePath& Module : Context.Execute(ProjectModulePathsQuery, Project).Get()->Modules)
	{
		if (Module.Root == VerseLegacy::EPackageRole::Source)
		{
			Paths.AddUnique(Module.Path);
		}
	}

	for (const uLang::CUTF8String& Path : Paths)
	{
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, VerseLegacy::EPackageRole::Source, Path);
		if (Context.Execute(ModuleMemberQuery, Module, Name).Get()->bNotHandled)
		{
			// TODO: a declaration of the name in the module that may be no definition (ModuleMembersQuery)
			return false;
		}
		for (const TQueryHandle<FDefinition>& Definition : FindModuleDefinitions(Context, Module, Name, Qualifier, ContextPackage))
		{
			OutDefinitions.Add(FPossibleDefinition{Definition, Module});
		}
	}
	return true;
}

// Whether Definition is a function that is an extension field, a method or a data member. False if not handled.
static bool IsExtensionField(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, bool& bOutExtensionField)
{
	EExtensionFieldAccessorKind AccessorKind = EExtensionFieldAccessorKind::Function;
	if (!GetExtensionFieldAccessorKind(Context, Project, Definition, AccessorKind))
	{
		return false;
	}
	bOutExtensionField = AccessorKind != EExtensionFieldAccessorKind::Function;
	return true;
}

bool GetMissingExtensionMethodHint(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name,
	const FQualifier& Qualifier, uLang::CUTF8String& OutHint)
{
	OutHint = uLang::CUTF8String();

	// As the walk for the first module that finds the name of the extension methods of Name (LSA:14667-14680): a module
	// finds what it has, what the modules around it have and what it uses, for the package of the use
	TArray<FPossibleDefinition> Definitions;
	if (!FindDefinitionsInModules(Context, Project, MakeExtensionFieldOpName(Name.ToStringView()), Definitions, Qualifier, Scope.Get()->Package))
	{
		return false;
	}
	for (FPossibleDefinition& PossibleDefinition : Definitions)
	{
		if (!(PossibleDefinition.Module == Definitions[0].Module))
		{
			// TODO: two modules with an extension method of the name, where the hint names those of the module the legacy
			// analyzer comes to first (IterateRecurseLogicalScopes): with the order the modules of the program are made in
			return false;
		}
		if (!IsExtensionField(Context, Project, PossibleDefinition.Definition, PossibleDefinition.bExtensionField))
		{
			return false;
		}
	}
	return CreateMissingUsingHint(Context, Project, Scope, Name, Definitions, OutHint);
}

bool GetMissingUsingHint(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name,
	const uLang::CUTF8String& DefinedName, TConstArrayView<TQueryHandle<FDefinition>> Functions, uLang::CUTF8String& OutHint)
{
	TArray<FPossibleDefinition> InModules;
	if (!FindDefinitionsInModules(Context, Project, DefinedName, InModules))
	{
		return false;
	}

	TArray<FPossibleDefinition> Definitions;
	for (const TQueryHandle<FDefinition>& Function : Functions)
	{
		FPossibleDefinition* Found = InModules.FindByPredicate([&Function](const FPossibleDefinition& Candidate) { return Candidate.Definition == Function; });
		if (Found == nullptr || !IsExtensionField(Context, Project, Function, Found->bExtensionField))
		{
			return false;
		}
		Definitions.Add(*Found);
	}
	return CreateMissingUsingHint(Context, Project, Scope, Name, Definitions, OutHint);
}

// Whether Node is an identifier of Name or has one under it
static bool NamesIdentifier(const VerseInc::CAstNode& Node, const uLang::CUTF8String& Name)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && Name.ToStringView() == static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText())
	{
		return true;
	}

	bool bNames = false;
	Node.VisitChildrenLambda([&bNames, &Name](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bNames = bNames || NamesIdentifier(Child, Name);
	});
	return bNames;
}

// Whether Node, or a node under it, is a definition that names Name on its left and is under the value of a data
// definition: bInValue says Node is under one. The body of a function and of a class, struct, interface or module is
// under none.
static bool HoldsDefinitionInValue(const FUnknownIdentifierWords& Words, const VerseInc::CAstNode& Node, const uLang::CUTF8String& Name, bool bInValue)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
		if (bInValue && Definition.Element().IsValid() && NamesIdentifier(*Definition.Element(), Name))
		{
			return true;
		}
		if (!Definition.Value().IsValid())
		{
			return false;
		}

		const VerseInc::CExpressionBase& Value = *Definition.Value();
		const bool bFunction = Definition.Element().IsValid() && Definition.Element()->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation;
		const bool bScope = Value.GetNodeType() == VerseInc::EAstNodeType::MacroCall
			&& Words.ScopeMacros.ContainsByPredicate([&Value](const uLang::CUTF8String& Word)
			{
				return VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(Value).Name(), Word);
			});
		return HoldsDefinitionInValue(Words, Value, Name, !bFunction && !bScope);
	}

	bool bHolds = false;
	Node.VisitChildrenLambda([&Words, &bHolds, &Name, bInValue](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bHolds = bHolds || HoldsDefinitionInValue(Words, Child, Name, bInValue);
	});
	return bHolds;
}

static bool HoldsDefinitionInValue(const FUnknownIdentifierWords& Words, const FDesugaredModule& Module, const uLang::CUTF8String& Name)
{
	for (const TQueryHandle<FDesugaredSnippet>& Snippet : Module.Snippets)
	{
		for (const TQueryHandle<FDesugaredMember>& Member : Snippet.Get()->Members)
		{
			if (HoldsDefinitionInValue(Words, *Member.Get()->Ast.Root.Get(), Name, false))
			{
				return true;
			}
		}
	}
	for (const TQueryHandle<FDesugaredModule>& Submodule : Module.Submodules)
	{
		if (HoldsDefinitionInValue(Words, *Submodule.Get(), Name))
		{
			return true;
		}
	}
	return false;
}

bool MayBeDefinedInDefaultInitializer(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const uLang::CUTF8String& Name)
{
	const FUnknownIdentifierWords& Words = *Context.GetQueryData<FUnknownIdentifierWords>();
	for (const TQueryHandle<FCompilationUnit>& Unit : Project.Get()->CompilationUnits)
	{
		for (const FCompilationUnitPackage& UnitPackage : Unit.Get()->Packages)
		{
			const FDesugaredPackage& Package = *UnitPackage.Package.Get();
			if (!VerseLegacy::VerseFN::UploadedAtFNVersion::ScopeDefinitionsToDefaultInitializers(Package.UploadedAtFNVersion) && !Package.RootModule.IsNullOrEmpty()
				&& HoldsDefinitionInValue(Words, *Package.RootModule.Get(), Name))
			{
				return true;
			}
		}
	}
	return false;
}

bool GetUnknownIdentifierMessage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, uint32 UploadedAtFNVersion,
	const uLang::CUTF8String& Name, const uLang::CUTF8String& ContextString, uLang::CUTF8String& OutMessage)
{
	if (MayBeDefinedInDefaultInitializer(Context, Project, Name))
	{
		// TODO: a definition in the default of a data member that is a member of the data member's scope: with the lookup
		// of such a member
		return false;
	}

	// No definition was found; try to find the definition in another module that could be imported to solve the problem.
	TArray<FPossibleDefinition> Definitions;
	if (!FindDefinitionsInModules(Context, Project, Name, Definitions))
	{
		return false;
	}

	if (Definitions.IsEmpty())
	{
		OutMessage = uLang::CUTF8String("Unknown identifier `%s`.%s", Name.AsCString(), ContextString.AsCString());
		return true;
	}

	// The fallback scan above runs without an @available filter, so the result set may include definitions that exist in
	// scope but are version-gated above this package's UploadedAtFNVersion. If every match is version-gated, the user just
	// wants a higher package version (not a `using` statement).
	bool bAnyAvailableAtCurrentVersion = false;
	for (const FPossibleDefinition& Possible : Definitions)
	{
		if (!IsAvailableVersionByName(Context, Project, Possible.Definition))
		{
			// TODO: an `@available` that is not the built-in class by its name (IsAvailableVersionByName)
			return false;
		}
		const FAvailableVersion& Available = *Context.Execute(DefinitionAvailableVersionQuery, Project, Possible.Definition).Get();
		bAnyAvailableAtCurrentVersion |= !Available.bHasVersion || Available.Version <= UploadedAtFNVersion;
	}

	if (!bAnyAvailableAtCurrentVersion)
	{
		// As CalculateCombinedAvailableAttributeVersion of the first definition the walk finds
		const uint64 RequiredVersion = GetCombinedAvailableVersion(Context, Project, Definitions[0].Definition);
		for (const FPossibleDefinition& Possible : Definitions)
		{
			if (GetCombinedAvailableVersion(Context, Project, Possible.Definition) != RequiredVersion)
			{
				// TODO: which of the definitions the walk finds first (IterateRecurseLogicalScopes): with the order the
				// modules of the program are made in
				return false;
			}
		}
		OutMessage = uLang::CUTF8String("Unknown identifier `%s`. A definition with that name exists but is only available at Fortnite version %llu.%02llu or later (this package is at version %u.%02u).",
			Name.AsCString(), RequiredVersion / 100, RequiredVersion % 100, UploadedAtFNVersion / 100, UploadedAtFNVersion % 100);
		return true;
	}

	uLang::CUTF8String Hint;
	if (!CreateMissingUsingHint(Context, Project, Scope, Name, Definitions, Hint))
	{
		return false;
	}
	OutMessage = uLang::CUTF8String("Unknown identifier `%s`.%s%s", Name.AsCString(), ContextString.AsCString(), Hint.AsCString());
	return true;
}

bool AnalyzeUnknownIdentifier(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, int32& OutNode)
{
	uLang::CUTF8String Message;
	if (!GetUnknownIdentifierMessage(Analysis.Context, Analysis.Project, Analysis.Scope, Analysis.UploadedAtFNVersion, Identifier.Name, CreateContextString(Analysis), Message))
	{
		return false;
	}
	ReportGlitch(Analysis.Glitches, *Identifier.MappedNode, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier, Message);

	// As ReplaceMapping(Identifier, TSRef<CExprError>::New(TURef<CUnknownType>::New(..))): the error is of the unknown type
	OutNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, *Identifier.MappedNode), Identifier.bMapped, TQueryHandle<FType>());
	return true;
}
