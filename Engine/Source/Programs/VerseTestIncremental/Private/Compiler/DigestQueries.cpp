// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DigestQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"
#include "Compiler/Legacy/Syntax/VstPrint.h"
#include "Compiler/Legacy/Syntax/vsyntax_types.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ScopeExit.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringView.h"

// DG: Legacy/SemanticAnalyzer/LegacyDigestGenerator.cpp
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

namespace Vst = VerseLegacy::Verse::Vst;
using VerseLegacy::Verse::NullWhence;

// 1 - initial version
static constexpr uint32 GGlobalQualifiersQueryVersion = 1;

// 1 - initial version
// 2 - an `available{..}` adds the `using` of its class's module; a variance member has a number where its name is taken;
//     the classes an attribute's class is tested with are the built-in table's; an attribute whose class is not known has
//     a reason of its own
// 3 - a variance member's name is taken where the class has members of it that override each other
// 4 - a super type that is a built-in class
// 5 - the attributes of a module whose first explicit definition is not known are not handled
static constexpr uint32 GPackageDigestQueryVersion = 5;

// As the arguments of GetVarianceName: the suffix of the name, and what the member origin adds where the name is free
struct FDigestVarianceName
{
	uLang::CUTF8String Suffix;
	uLang::CUTF8String OriginSuffix;
};
NESS_REFLECT_STRUCT(, FDigestVarianceName, void, Suffix, OriginSuffix);

// What CDigestGeneratorImpl of the legacy compiler has as constants
struct FDigestWords
{
	// As NumNewLinesForSpacing and LocalHostString
	int32 NumNewLinesForSpacing = 0;
	uLang::CUTF8String LocalHost;

	// The path of the module the intrinsic names are qualified with (_VerseModule)
	uLang::CUTF8String VersePath;

	// The Verse version from which `(local:)` is written (Verse::Version::LocalQualifiers)
	uint32 LocalQualifiersVersion = 0;

	uLang::CUTF8String Module;
	uLang::CUTF8String Using;
	uLang::CUTF8String Import;
	uLang::CUTF8String Class;
	uLang::CUTF8String Struct;
	uLang::CUTF8String Interface;
	uLang::CUTF8String Enum;
	uLang::CUTF8String Scoped;
	uLang::CUTF8String External;
	uLang::CUTF8String Tuple;
	uLang::CUTF8String Void;
	uLang::CUTF8String Type;
	uLang::CUTF8String Supertype;
	uLang::CUTF8String WeakMap;
	uLang::CUTF8String Generator;
	uLang::CUTF8String Local;
	uLang::CUTF8String Underscore;

	// What ends the name of an attribute's class that has a function of the name before it
	uLang::CUTF8String AttributeSuffix;

	// What the names of the variance members of a parametric class end with, in the order they are made
	TArray<FDigestVarianceName> VarianceNames;

	uLang::CUTF8String NotHandledPrefix;
	uLang::CUTF8String NotHandledIfAnyPrefix;
};
NESS_REFLECT_STRUCT(, FDigestWords, void, NumNewLinesForSpacing, LocalHost, VersePath, LocalQualifiersVersion, Module, Using, Import, Class, Struct, Interface, Enum, Scoped, External,
	Tuple, Void, Type, Supertype, WeakMap, Generator, Local, Underscore, AttributeSuffix, VarianceNames,
	NotHandledPrefix, NotHandledIfAnyPrefix);

// From CDigestGeneratorImpl (LegacyDigestGenerator.cpp)
static FDigestWords MakeDigestWords()
{
	FDigestWords Words;
	Words.NumNewLinesForSpacing = 2;
	Words.LocalHost = "/localhost";
	Words.VersePath = MakeBuiltInModule().Path;
	Words.LocalQualifiersVersion = VerseLegacy::Verse::Version::LocalQualifiers;
	Words.Module = "module";
	Words.Using = "using";
	Words.Import = "import";
	Words.Class = "class";
	Words.Struct = "struct";
	Words.Interface = "interface";
	Words.Enum = "enum";
	Words.Scoped = "scoped";
	Words.External = "external";
	Words.Tuple = "tuple";
	Words.Void = "void";
	Words.Type = "type";
	Words.Supertype = "supertype";
	Words.WeakMap = "weak_map";
	Words.Generator = "generator";
	Words.Local = "local";
	Words.Underscore = "_";
	Words.AttributeSuffix = "_attribute";

	// As GenerateVariance: the inherited version, then the original one, of each `_Variance` before `_VarVariance`
	Words.VarianceNames = {{"_Variance", "_Inherited"}, {"_VarVariance", "_Inherited"}, {"_Variance", ""}, {"_VarVariance", ""}};

	Words.NotHandledPrefix = GDigestNotHandledPrefix;
	Words.NotHandledIfAnyPrefix = GDigestNotHandledIfAnyPrefix;
	return Words;
}

static void RegisterDigestQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&GlobalQualifiersQuery, "GlobalQualifiersQuery")
		.AddVersion(GGlobalQualifiersQueryVersion);

	FQueryRegistration& Digest = Session.RegisterQuery(&PackageDigestQuery, "PackageDigestQuery")
		.AddVersion(GPackageDigestQueryVersion)
		.AddData(MakeDigestWords());
	AddTypeExpressionAnalysis(Digest);
}
static const FQueryRegistrar GDigestQueriesRegistrar(&RegisterDigestQueries);

void GlobalQualifiersQuery(IQueryContext& Context, TOutputHandle<FGlobalQualifiers> OutHandle, TQueryHandle<FDesugaredProject> Project, uLang::CUTF8String Name)
{
	// As _GlobalSymbolMap (LegacyDefinition.cpp:72-79): a definition is tracked where its scope is a module or a snippet. The
	// modules of the program are in no module.
	FGlobalQualifiers Result;

	// The modules as GetProjectModuleMembers lists them: a `module{..}` definition is a member of a module before its own
	TArray<uLang::CUTF8String> Paths;
	for (const FModuleParts& Module : Context.Execute(ProjectModulesQuery, Project).Get()->Modules)
	{
		Paths.Add(Module.Path);
	}
	for (int32 PathIndex = 0; PathIndex < Paths.Num(); ++PathIndex)
	{
		const uLang::CUTF8String Path = Paths[PathIndex];
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, Path);
		if (Module.Get()->Parts.Num() == 0)
		{
			continue;
		}

		const FModuleMembers& Members = *Context.Execute(ModuleMembersQuery, Module).Get();
		for (const FModuleMember& Member : Members.Members)
		{
			if (Member.bModuleDefinition)
			{
				Paths.AddUnique(GetSubmodulePath(Path, Member.Name));
			}
		}

		const FModuleMember* Member = FindMember(Members, Name);
		if (Member == nullptr)
		{
			continue;
		}

		// A `module{..}` definition is no definition: the module of the name is, where it has a part
		bool bDefined = Member->BuiltInDefinitions.Num() > 0
			|| Member->Declarations.ContainsByPredicate([](const TQueryHandle<FDefinition>& Declaration) { return Declaration.Get()->Kind != EDeclarationKind::Module; });
		if (!bDefined && (Member->bSubmodule || Member->bModuleDefinition))
		{
			bDefined = Context.Execute(ModulePartsQuery, Project, GetSubmodulePath(Path, Name)).Get()->Parts.Num() > 0;
		}
		if (bDefined)
		{
			// As GetImplicitQualifier of a definition of a module
			Result.Qualifiers.AddUnique(FQualifier::NominalType(Context.Execute(ModuleDefinitionQuery, Project, Path)));
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

namespace
{
using FNodeRef = Vst::TNodeRef<Vst::Node>;
using FNodePtr = Vst::TNodePtr<Vst::Node>;
using FIdentifierRef = Vst::TNodeRef<Vst::Identifier>;

// As CScope::IsSameOrChildOf of two modules: Path is OtherPath, or the path of a module in it
bool IsSameOrChildOf(const uLang::CUTF8String& Path, const uLang::CUTF8String& OtherPath)
{
	const uLang::CUTF8StringView View = Path.ToStringView();
	const uLang::CUTF8StringView OtherView = OtherPath.ToStringView();
	return View == OtherView || (View.ByteLen() > OtherView.ByteLen() && View.StartsWith(OtherView) && View[OtherView.ByteLen()] == '/');
}

// The path of the module Scope is in, empty of the program
uLang::CUTF8String GetModulePath(TQueryHandle<FScope> Scope)
{
	while (Scope.Get()->Kind != EScopeKind::ModulePart && Scope.Get()->Kind != EScopeKind::Program)
	{
		Scope = Scope.Get()->Parent;
	}
	return Scope.Get()->Kind == EScopeKind::ModulePart ? Scope.Get()->Module.Get()->Path : uLang::CUTF8String();
}

// A scope the generator resolves a name from, as a CScope of the legacy compiler
struct FDigestScope
{
	// The scope of a class, an enumeration or a function. Null of a module, which has only its path.
	TQueryHandle<FScope> Scope;

	// The path of the module the scope is or is in
	uLang::CUTF8String ModulePath;
};

// As CDigestGeneratorImpl (LegacyDigestGenerator.cpp), unfiltered.
struct FDigestGenerator
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const TQueryHandle<FDesugaredPackage>& Package;
	const FBuiltInTable& Table;
	const FDigestWords& Words;

	// As _Package._RootModule's path
	uLang::CUTF8String RootPath;

	TArray<uLang::CUTF8String> Usings;
	uLang::CUTF8String CurrentModulePath;
	FDigestScope CurrentScope;

	// The functions whose type variables a type that is printed may be, innermost last
	TArray<TQueryHandle<FDefinition>> Functions;

	// The function types that are printed now, innermost last: a type in one may be a type variable of it
	TArray<const FFunctionType*> FunctionTypes;

	// The scope of the function whose signature is printed now, null if none is: where its types are written
	TQueryHandle<FScope> SignatureScope;

	// Set where the type that is printed now is what an alias names: the scope of the alias, where that type is written
	TOptional<FDigestScope> AliasedTypeScope;

	// Why the lines of the definition that is generated are not known, null if they are
	const char* NotHandled = nullptr;

	// The legacy compiler may print no such definition
	bool bNotHandledIfAny = false;

	FDigestGenerator(IQueryContext& InContext, const TQueryHandle<FDesugaredProject>& InProject, const TQueryHandle<FDesugaredPackage>& InPackage)
		: Context(InContext)
		, Project(InProject)
		, Package(InPackage)
		, Table(*InContext.Execute(BuiltInTableQuery).Get())
		, Words(*InContext.GetQueryData<FDigestWords>())
		, RootPath(InPackage.Get()->Settings.Get()->Settings._VersePath)
		, CurrentModulePath(RootPath)
	{
		CurrentScope.ModulePath = RootPath;
	}

	void SetNotHandled(const char* Reason)
	{
		if (NotHandled == nullptr)
		{
			NotHandled = Reason;
		}
	}

	// As Generate (DG:62-105)
	uLang::CUTF8String Generate()
	{
		Vst::TNodeRef<Vst::Snippet> DigestSnippet = Vst::TNodeRef<Vst::Snippet>::New(Package.Get()->Settings.Get()->Name);

		GenerateForModuleScope(RootPath, DigestSnippet);

		SetLastChildNewLinesAfter(*DigestSnippet);

		PrependUsings(*DigestSnippet);

		PrependModuleImportPath(*DigestSnippet);

		uLang::CUTF8String DigestCode = VerseLegacy::Verse::PrettyPrintVst(DigestSnippet);
		if (DigestCode.IsEmpty())
		{
			DigestCode = "# This digest intentionally left blank.\n";
		}

		// TODO: the notes, and the packages the digest depends on (DG:90-102, _DependencyPackages)
		return DigestCode;
	}

	// "# not handled: <reason>" before the lines of Node
	void AppendNotHandledComment(Vst::Node& Node, const char* Reason, bool bIfAny)
	{
		const uLang::CUTF8String Text("%s%s", bIfAny ? Words.NotHandledIfAnyPrefix.AsCString() : Words.NotHandledPrefix.AsCString(), Reason);
		Vst::TNodeRef<Vst::Comment> Comment = Vst::TNodeRef<Vst::Comment>::New(Vst::Comment::EType::line, Text, NullWhence());
		Comment->SetNewLineAfter(true);
		Node.AppendPrefixComment(Comment);
	}

	// A line of the name alone, for a definition none of whose lines are known
	void AppendNotHandled(const FNodeRef& Parent, const uLang::CUTF8StringView& Name, const char* Reason, bool bIfAny)
	{
		FIdentifierRef Identifier = FIdentifierRef::New(Name, NullWhence());
		Identifier->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
		AppendNotHandledComment(*Identifier, Reason, bIfAny);
		Parent->AppendChild(Identifier);
	}

	// What Generate makes of the definition Name, in Parent. Where its own lines are not handled: with a line that says so
	// before it if bHasMembers, as its members are printed, and the name alone if not.
	template <typename FGenerate>
	bool GenerateDefinition(const uLang::CUTF8StringView& Name, bool bHasMembers, const FNodeRef& Parent, const FGenerate& GenerateNode)
	{
		TGuardValue<const char*> NotHandledGuard(NotHandled, nullptr);
		TGuardValue<bool> IfAnyGuard(bNotHandledIfAny, false);

		FNodePtr Node = GenerateNode();
		if (NotHandled != nullptr)
		{
			if (Node && bHasMembers)
			{
				AppendNotHandledComment(*Node, NotHandled, bNotHandledIfAny);
			}
			else
			{
				AppendNotHandled(Parent, Name, NotHandled, bNotHandledIfAny);
				return true;
			}
		}
		if (!Node)
		{
			return false;
		}
		Parent->AppendChild(Node.AsRef());
		return true;
	}

	// As GenerateForScope of a module (DG:108-145): of each definition of the module, in the order of ModuleMembersQuery
	bool GenerateForModuleScope(const uLang::CUTF8String& Path, const FNodeRef& Parent)
	{
		TGuardValue<FDigestScope> CurrentScopeGuard(CurrentScope, FDigestScope{TQueryHandle<FScope>(), Path});

		bool bGeneratedAnything = false;
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, Path);
		for (const FModuleMember& Member : Context.Execute(ModuleMembersQuery, Module).Get()->Members)
		{
			// The module of the name is one definition, however many parts it has
			if (Member.bSubmodule || Member.bModuleDefinition)
			{
				const uLang::CUTF8String SubmodulePath = GetSubmodulePath(Path, Member.Name);
				if (Context.Execute(ModulePartsQuery, Project, SubmodulePath).Get()->Parts.Num() > 0)
				{
					bGeneratedAnything |= GenerateForModule(SubmodulePath, Member.Name, Parent);
				}
			}
			for (const TQueryHandle<FDefinition>& Declaration : Member.Declarations)
			{
				bGeneratedAnything |= GenerateForDefinition(Declaration, Parent);
			}
		}
		return bGeneratedAnything;
	}

	// As GenerateForScope of a class or an enumeration: of each member, in the order of the source
	bool GenerateForTypeScope(const TQueryHandle<FDefinition>& Type, const TQueryHandle<FScope>& Scope, const FNodeRef& Parent)
	{
		TGuardValue<FDigestScope> CurrentScopeGuard(CurrentScope, FDigestScope{Scope, GetModulePath(Scope)});
		TGuardValue<TQueryHandle<FScope>> SignatureScopeGuard(SignatureScope, TQueryHandle<FScope>());

		bool bGeneratedAnything = false;
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Type).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				// TODO: a member TypeMembersQuery does not handle
				AppendNotHandled(Parent, Member.Name.ToStringView(), "a member that is not handled", true);
				bGeneratedAnything = true;
				continue;
			}
			bGeneratedAnything |= GenerateForDefinition(Member.Definition, Parent);
		}
		return bGeneratedAnything;
	}

	// As the switch of GenerateForScope (DG:115-141)
	bool GenerateForDefinition(const TQueryHandle<FDefinition>& Handle, const FNodeRef& Parent)
	{
		const FDefinition& Definition = *Handle.Get();
		if (Definition.Kind == EDeclarationKind::Module)
		{
			// A `module{..}` definition is no definition: its module is
			return false;
		}

		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!GetDefinitionKind(Context, Definition, Kind))
		{
			if (Definition.Scope.Get()->Package != Package)
			{
				return false;
			}

			// TODO: a definition whose kind is not stated (GetDefinitionKind): a `union` and its variants (GenerateForUnion,
			// GenerateForUnionVariant, DG:734-805)
			AppendNotHandled(Parent, Definition.Name.ToStringView(), "a definition whose kind is not handled", true);
			return true;
		}

		switch (Kind)
		{
		case EDefinitionKind::Class:
			if (IsScopedLevelDefinition(Context, Definition))
			{
				return GenerateDefinition(Definition.Name.ToStringView(), false, Parent, [&]() { return GenerateForScopedAccessLevel(Handle); });
			}
			return GenerateDefinition(Definition.Name.ToStringView(), true, Parent, [&]() { return GenerateDefinitionForClass(Handle); });
		case EDefinitionKind::Data:
			return GenerateDefinition(Definition.Name.ToStringView(), false, Parent, [&]() { return GenerateForDataDefinition(Handle); });
		case EDefinitionKind::Enumeration:
			return GenerateDefinition(Definition.Name.ToStringView(), true, Parent, [&]() { return GenerateForEnumeration(Handle); });
		case EDefinitionKind::Enumerator:
			return GenerateDefinition(Definition.Name.ToStringView(), false, Parent, [&]() { return GenerateForEnumerator(Handle); });
		case EDefinitionKind::Function:
		{
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			const bool bParametricClass = GetClassMacroCall(Context, Definition, ClassKind) != nullptr;
			return GenerateDefinition(GetFunctionName(Handle).ToStringView(), bParametricClass, Parent, [&]() { return GenerateForFunction(Handle); });
		}
		case EDefinitionKind::ModuleAlias:
			return GenerateDefinition(Definition.Name.ToStringView(), false, Parent, [&]() { return GenerateForModuleAlias(Handle); });
		case EDefinitionKind::TypeAlias:
			return GenerateDefinition(Definition.Name.ToStringView(), false, Parent, [&]() { return GenerateForTypeAlias(Handle); });
		case EDefinitionKind::Module:
		case EDefinitionKind::TypeVariable:
			return false;
		case EDefinitionKind::Union:
		case EDefinitionKind::UnionVariant:
		default:
			// TODO: GenerateForUnion and GenerateForUnionVariant (DG:734-805): no query has a union
			if (Definition.Scope.Get()->Package != Package)
			{
				return false;
			}
			AppendNotHandled(Parent, Definition.Name.ToStringView(), "a union", true);
			return true;
		}
	}

	// As GenerateForModule (DG:147-217)
	bool GenerateForModule(const uLang::CUTF8String& Path, const uLang::CUTF8String& Name, const FNodeRef& Parent)
	{
		// ShouldGenerate(Module, false): a module has no generated name, overrides nothing and is not built-in

		TGuardValue<uLang::CUTF8String> CurrentModuleGuard(CurrentModulePath, Path);

		Vst::TNodeRef<Vst::Clause> InnerClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::HasSemicolonOrNewline);

		{
			TArray<uLang::CUTF8String> OuterUsings = MoveTemp(Usings);
			Usings.Reset();
			ON_SCOPE_EXIT { Usings = MoveTemp(OuterUsings); };

			if (GenerateForModuleScope(Path, InnerClause))
			{
				SetLastChildNewLinesAfter(*InnerClause);
			}
			else
			{
				if (Package.Get()->Settings.Get()->Settings._bTreatModulesAsImplicit)
				{
					return false;
				}
				const FModuleParts& Parts = *Context.Execute(ModulePartsQuery, Project, Path).Get();
				const bool bModuleHasPartInThisPackage = Parts.Parts.ContainsByPredicate([this](const FModulePart& Part) { return Part.Package == Package; });
				if (!bModuleHasPartInThisPackage)
				{
					return false;
				}
			}

			PrependUsings(*InnerClause);
		}

		return GenerateDefinition(Name.ToStringView(), true, Parent, [&]() -> FNodePtr
		{
			const TQueryHandle<FDefinition> Module = Context.Execute(ModuleDefinitionQuery, Project, Path);

			InnerClause->SetNewLineAfter(true);
			FIdentifierRef NameNode = GenerateDefinitionIdentifier(Module);
			Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(
				NullWhence(),
				NameNode,
				Vst::TNodeRef<Vst::Macro>::New(
					NullWhence(),
					GenerateUseOfIntrinsic(Words.Module),
					Vst::ClauseArray{InnerClause}));

			if (!Path.ToStringView().StartsWith(Words.LocalHost.ToStringView()))
			{
				Vst::TNodeRef<Vst::Comment> ImportPathComment = Vst::TNodeRef<Vst::Comment>::New(
					Vst::Comment::EType::line,
					uLang::CUTF8String("# Module import path: %s", Path.AsCString()),
					NullWhence());
				ImportPathComment->SetNewLineAfter(true);
				DefinitionVst->AppendPrefixComment(ImportPathComment);
			}

			DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);

			// The attributes of a module are those of its first explicit `module{..}` definition (AnalyzeMacroCall_Module)
			const FModuleParts& Parts = *Context.Execute(ModulePartsQuery, Project, Path).Get();
			const FModulePart* NodePart = nullptr;
			if (!GetModuleNodePart(Parts, NodePart))
			{
				// TODO: which definition is the first explicit one, where a directory is before a snippet (ModulePartsQuery)
				SetNotHandled("the attributes of a module whose first definition is not known");
			}
			const bool bExplicit = NodePart != nullptr && NodePart->bExplicitDefinition;
			GenerateForAttributes(bExplicit ? NodePart->Definition : TQueryHandle<FDefinition>(), Module, NameNode, DefinitionVst);
			return DefinitionVst;
		});
	}

	// As PrependUsings (DG:219-240)
	void PrependUsings(Vst::Node& Node)
	{
		for (const uLang::CUTF8String& UsingPath : Usings)
		{
			TGuardValue<const char*> NotHandledGuard(NotHandled, nullptr);

			Vst::TNodeRef<Vst::Macro> UsingMacro = Vst::TNodeRef<Vst::Macro>::New(
				NullWhence(),
				GenerateUseOfIntrinsic(Words.Using),
				Vst::ClauseArray{Vst::TNodeRef<Vst::Clause>::New(
					Vst::TNodeRef<Vst::PathLiteral>::New(UsingPath, NullWhence()).As<Vst::Node>(),
					NullWhence(),
					Vst::Clause::EForm::NoSemicolonOrNewline)});

			// TODO: `@deprecated` on the `using` of a deprecated module, where the package can access `epic_internal` (DG:230-236,
			// DG:2468): the line is not handled where the module or one around it may be deprecated
			if (IsDeprecatedIncludingEnclosing(UsingPath) != ESpecifier::No)
			{
				SetNotHandled("`@deprecated` on a `using`");
			}
			if (NotHandled != nullptr)
			{
				AppendNotHandledComment(*UsingMacro, NotHandled, false);
			}
			UsingMacro->SetNewLineAfter(true);
			Node.AppendChildAt(UsingMacro, 0);
		}
	}

	// As CDefinition::IsDeprecatedIncludingEnclosing of the module at Path
	ESpecifier IsDeprecatedIncludingEnclosing(const uLang::CUTF8String& Path)
	{
		ESpecifier Result = ESpecifier::No;
		for (uLang::CUTF8String ModulePath = Path; ModulePath.IsFilled(); ModulePath = GetParentModulePath(ModulePath))
		{
			const ESpecifier Deprecated = HasModuleAttribute(ModulePath, Table.DeprecatedClass);
			if (Deprecated == ESpecifier::Yes)
			{
				return ESpecifier::Yes;
			}
			if (Deprecated == ESpecifier::NotHandled)
			{
				Result = ESpecifier::NotHandled;
			}
		}
		return Result;
	}

	// As PrependModuleImportPath (DG:242-263)
	void PrependModuleImportPath(Vst::Node& SnippetNode)
	{
		if (!RootPath.ToStringView().StartsWith(Words.LocalHost.ToStringView()))
		{
			Vst::TNodeRef<Vst::Comment> ImportPathComment = Vst::TNodeRef<Vst::Comment>::New(
				Vst::Comment::EType::line,
				uLang::CUTF8String("# Verse path: %s", RootPath.AsCString()),
				NullWhence());
			ImportPathComment->SetNewLineAfter(true);
			ImportPathComment->SetTag(Vst::Comment::ECommentTag::PerSnippetOnly);
			SnippetNode.AppendPrefixComment(ImportPathComment);
		}
	}

	// As GenerateForModuleAlias (DG:265-290)
	FNodePtr GenerateForModuleAlias(const TQueryHandle<FDefinition>& ModuleAlias)
	{
		if (!ShouldGenerate(ModuleAlias, true))
		{
			return FNodePtr();
		}

		const FModuleReference& Reference = *Context.Execute(ModuleAliasQuery, ModuleAlias).Get();
		if (Reference.Kind != EModuleReferenceKind::Module)
		{
			// TODO: an import ModuleAliasQuery does not handle
			SetNotHandled("the module of an import");
			return FNodePtr();
		}

		FIdentifierRef Name = GenerateDefinitionIdentifier(ModuleAlias);
		Vst::TNodeRef<Vst::PrePostCall> Call = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
		FIdentifierRef ImportIdentifier = GenerateUseOfIntrinsic(Words.Import);
		ImportIdentifier->SetTag(Vst::PrePostCall::Op::Expression);
		Call->AppendChild(ImportIdentifier);
		Vst::TNodeRef<Vst::Clause> Arguments = Vst::TNodeRef<Vst::Clause>::New((uint8_t)Vst::PrePostCall::Op::SureCall, NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
		Call->AppendChild(Arguments);
		Arguments->AppendChild(Vst::TNodeRef<Vst::PathLiteral>::New(Reference.Module.Get()->Path, NullWhence()));
		Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(NullWhence(), Name, Call);
		DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
		GenerateForAttributes(ModuleAlias, ModuleAlias, Name, DefinitionVst);
		return DefinitionVst;
	}

	// As GenerateForTypeAlias (DG:292-312)
	FNodePtr GenerateForTypeAlias(const TQueryHandle<FDefinition>& TypeAlias)
	{
		if (!ShouldGenerate(TypeAlias, true))
		{
			return FNodePtr();
		}

		// As GetPositiveAliasedType
		const FDeclaredType& DeclaredType = *Context.Execute(DeclaredTypeQuery, Project, TypeAlias).Get();
		const FAliasType* AliasType = DeclaredType.Kind == ETypeExpressionKind::IsType ? DeclaredType.PositiveType.Get()->As<FAliasType>() : nullptr;
		if (AliasType == nullptr)
		{
			// TODO: a type alias DeclaredTypeQuery does not handle
			SetNotHandled("the type of a type alias");
			return FNodePtr();
		}

		FIdentifierRef Name = GenerateDefinitionIdentifier(TypeAlias);
		FNodeRef Type = GenerateForType(AliasType->AliasedType);

		Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(NullWhence(), Name, Type);
		DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
		GenerateForAttributes(TypeAlias, TypeAlias, Name, DefinitionVst);
		return DefinitionVst;
	}

	// As GenerateMacroForClassOrInterface (DG:383-441). Class is the function's of a parametric type.
	Vst::TNodeRef<Vst::Macro> GenerateMacroForClass(const TQueryHandle<FDefinition>& Class, EClassDefinitionKind ClassKind, const VerseInc::CExprMacroCall& MacroCall, bool bParametric)
	{
		Vst::TNodeRef<Vst::Clause> InnerClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::HasSemicolonOrNewline);
		InnerClause->SetNewLineAfter(true);

		// As ClassKindAsCString
		const uLang::CUTF8String& MacroName = ClassKind == EClassDefinitionKind::Class ? Words.Class : ClassKind == EClassDefinitionKind::Struct ? Words.Struct : Words.Interface;
		FIdentifierRef ClassId = GenerateUseOfIntrinsic(MacroName);
		FIdentifierRef ClassIdCopy = ClassId;
		Vst::TNodeRef<Vst::Macro> ClassMacro = Vst::TNodeRef<Vst::Macro>::New(
			NullWhence(),
			MoveTemp(ClassIdCopy),
			Vst::ClauseArray{InnerClause});

		// As Class.GetIrNode()->SuperTypes(): the expressions of the clause before the body
		if (MacroCall.Clauses().Num() > 1)
		{
			Vst::TNodeRef<Vst::Clause> SuperClause = Vst::TNodeRef<Vst::Clause>::New(VerseLegacy::vsyntax::res_of, NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
			SuperClause->SetNewLineAfter(true);
			bool bEmptySuperClause = true;

			FFunctionState Function;
			FTypeExpressionScope Scope;
			if (Context.Execute(SuperTypesQuery, Project, Class).Get()->Kind == ESuperTypesKind::NotHandled || !GetSuperTypeScope(Context, Project, Class, Function, Scope))
			{
				// TODO: super types SuperTypesQuery does not handle
				SetNotHandled("the super types of a class");
			}
			else
			{
				TArray<TQueryHandle<FType>> VisitedSuperInterfaces;
				for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperTypeAst : MacroCall.Clauses()[0].Exprs())
				{
					for (const FNodeRef& SuperNode : GenerateForSuperType(Scope, *SuperTypeAst, VisitedSuperInterfaces))
					{
						SuperClause->AppendChild(SuperNode);
						bEmptySuperClause = false;
					}
				}
			}
			if (!bEmptySuperClause)
			{
				ClassMacro->AppendChildAt(SuperClause, 1);
			}
		}

		// As _EffectAttributable and _ConstructorAccessLevel
		const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, Class).Get();
		GenerateForAttributesGeneric(Context.Execute(DefinitionAttributesQuery, Project, Class).Get()->MacroAttributes, &Specifiers.ConstructorAccess, [&ClassId](bool) -> FNodeRef { return ClassId; });

		// Structs have no need for, nor the ability to hide, a `Variance` field
		if (bParametric && ClassKind != EClassDefinitionKind::Struct)
		{
			GenerateVariance(Class, InnerClause);
		}

		GenerateForTypeScope(Class, Context.Execute(ScopeQuery, MakeClassScopeKey(Class)), InnerClause);

		SetLastChildNewLinesAfter(*InnerClause);

		return ClassMacro;
	}

	// As GenerateForSuperType (DG:314-381), unfiltered: the class the expression denotes, an interface once
	TArray<FNodeRef> GenerateForSuperType(const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& SuperTypeAst, TArray<TQueryHandle<FType>>& VisitedPublicSuperInterfaces)
	{
		TArray<FNodeRef> Ret;

		FTypeExpression SuperType;
		AnalyzeSuperTypeExpression(Context, Project, Scope, SuperTypeAst, SuperType);
		if (SuperType.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: an expression AnalyzeSuperTypeExpression does not handle
			SetNotHandled("the super types of a class");
			return Ret;
		}

		// As PublifyType (DG:2330-2371), where every class is usable
		const TQueryHandle<FType> SuperNormalType = GetNormalType(SuperType.PositiveType);
		if (const FClassType* SuperClass = SuperNormalType.Get()->As<FClassType>())
		{
			EClassDefinitionKind SuperKind = EClassDefinitionKind::Class;
			const bool bInterface = !SuperClass->Definition.Declaration.Identity.IsZero()
				&& GetClassMacroCall(Context, *SuperClass->Definition.Declaration.Get(), SuperKind) != nullptr
				&& SuperKind == EClassDefinitionKind::Interface;
			if (!bInterface || !VisitedPublicSuperInterfaces.Contains(SuperNormalType))
			{
				if (bInterface)
				{
					VisitedPublicSuperInterfaces.Add(SuperNormalType);
				}
				Ret.Add(GenerateForNormalType(SuperNormalType));
			}
		}
		else
		{
			Ret.Add(GenerateForType(SuperType.PositiveType));
		}

		if (SuperTypeAst.HasAttributes())
		{
			// TODO: the attributes of a super type, an `@available{..}` (DG:367-378): GenerateForExpression of an archetype
			SetNotHandled("arguments of attributes");
		}
		return Ret;
	}

	// As SetLastChildNewLinesAfter (DG:443-455)
	void SetLastChildNewLinesAfter(Vst::Node& Parent)
	{
		if (Parent.IsEmpty())
		{
			return;
		}
		const FNodeRef& LastChild = Parent.AccessChildren().Last();
		const int32 NumNewLinesAfter = LastChild->NumNewLinesAfter() - Words.NumNewLinesForSpacing;
		LastChild->SetNumNewLinesAfter(NumNewLinesAfter < 0 ? 0 : NumNewLinesAfter);
	}

	// TODO: GenerateVariance (DG:457-614): the type variables of the function in the types of the members the class has and
	// inherits, by polarity. Which members a class inherits through an instance of a parametric class no query says. Here the
	// name each would have, as GetVarianceName gives it (DG:591-614).
	void GenerateVariance(const TQueryHandle<FDefinition>& Class, const FNodeRef& Parent)
	{
		const TQueryHandle<FScope> ClassScope = Context.Execute(ScopeQuery, MakeClassScopeKey(Class));

		// As GetScopePath('_', EPathMode::PackageRelativeWithRoot) of the class: from the module the package's root module is in
		const uLang::CUTF8String ClassPath("%s/%s", GetScopePath(Class.Get()->Scope).AsCString(), Class.Get()->Name.AsCString());
		const uLang::CUTF8String RootParentPath = GetParentModulePath(RootPath);
		const uLang::CUTF8String& RelativePath = RootParentPath.IsFilled() ? RootParentPath : RootPath;
		uLang::CUTF8StringBuilder BaseName;
		for (const uLang::UTF8Char* Char = ClassPath.ToStringView()._Begin + RelativePath.ByteLen() + 1; Char < ClassPath.ToStringView()._End; ++Char)
		{
			BaseName.Append(*Char == '/' ? '_' : *Char);
		}

		for (const FDigestVarianceName& Variance : Words.VarianceNames)
		{
			const uLang::CUTF8String VarianceBaseName("%s%s", BaseName.AsCString(), Variance.Suffix.AsCString());
			uLang::CUTF8String VarianceName("%s%s", VarianceBaseName.AsCString(), Variance.OriginSuffix.AsCString());
			for (uint32 I = 0;; ++I)
			{
				// As FindInstanceMember of what the class inherits and ResolveDefinition from its scope, which finds that too.
				// No override link is read: a name the class has members of is taken, whichever of them the links leave.
				bool bFindsClassMember = false;
				const EIdentifierLookupKind LookupKind = GetResolveDefinitionKindWithNoLink(Context, ClassScope, VarianceName, FQualifier::Unknown(), TQueryHandle<FDesugaredPackage>(), bFindsClassMember);
				if (bFindsClassMember)
				{
					VarianceName = uLang::CUTF8String("%s%u", VarianceBaseName.AsCString(), I);
					continue;
				}
				if (LookupKind != EIdentifierLookupKind::Scope)
				{
					// TODO: a name whose lookup from the class is not handled is taken as free: the legacy compiler's may have a number
					break;
				}
				if (Context.Execute(ResolveDefinitionQuery, ClassScope, VarianceName, FQualifier::Unknown(), TQueryHandle<FDesugaredPackage>()).Get()->Definitions.IsEmpty())
				{
					break;
				}
				VarianceName = uLang::CUTF8String("%s%u", VarianceBaseName.AsCString(), I);
			}
			AppendNotHandled(Parent, VarianceName.ToStringView(), "the variance members of a parametric class", true);
		}
	}

	// As GenerateDefinitionForClass and GenerateDefinitionForClassOrInterface (DG:616-664)
	FNodePtr GenerateDefinitionForClass(const TQueryHandle<FDefinition>& Class)
	{
		if (!ShouldGenerate(Class, true))
		{
			return FNodePtr();
		}

		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const VerseInc::CExprMacroCall* MacroCall = GetClassMacroCall(Context, *Class.Get(), ClassKind);
		if (MacroCall == nullptr)
		{
			// TODO: a definition of the kind of a class that the legacy compiler makes no class of (GetDefinitionKind)
			SetNotHandled("a definition whose kind is not handled");
			return FNodePtr();
		}

		FIdentifierRef Name = GenerateDefinitionIdentifier(Class);
		Vst::TNodeRef<Vst::Macro> ClassMacro = GenerateMacroForClass(Class, ClassKind, *MacroCall, false);
		Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(NullWhence(), Name, ClassMacro);
		DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
		GenerateForAttributes(Class, Class, Name, DefinitionVst);
		return DefinitionVst;
	}

	// As GenerateForEnumerator (DG:680-695)
	FNodePtr GenerateForEnumerator(const TQueryHandle<FDefinition>& Enumerator)
	{
		if (!ShouldGenerate(Enumerator, true))
		{
			return FNodePtr();
		}
		const FIdentifierRef EnumIdentifier = GenerateDefinitionIdentifier(Enumerator);
		GenerateForAttributes(Enumerator, Enumerator, EnumIdentifier, EnumIdentifier);
		EnumIdentifier->SetNewLineAfter(true);
		return EnumIdentifier;
	}

	// As GenerateForEnumeration (DG:697-732)
	FNodePtr GenerateForEnumeration(const TQueryHandle<FDefinition>& Enumeration)
	{
		if (!ShouldGenerate(Enumeration, true))
		{
			return FNodePtr();
		}

		Vst::TNodeRef<Vst::Clause> InnerClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::HasSemicolonOrNewline);
		InnerClause->SetNewLineAfter(true);
		GenerateForTypeScope(Enumeration, Context.Execute(ScopeQuery, MakeEnumerationScopeKey(Enumeration)), InnerClause);
		SetLastChildNewLinesAfter(*InnerClause);
		FIdentifierRef Name = GenerateDefinitionIdentifier(Enumeration);
		FIdentifierRef EnumIdentifierVst = GenerateUseOfIntrinsic(Words.Enum);
		GenerateForAttributesGeneric(Context.Execute(DefinitionAttributesQuery, Project, Enumeration).Get()->MacroAttributes, nullptr, [&EnumIdentifierVst](bool) -> FNodeRef { return EnumIdentifierVst; });
		Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(
			NullWhence(),
			Name,
			Vst::TNodeRef<Vst::Macro>::New(
				NullWhence(),
				EnumIdentifierVst,
				Vst::ClauseArray{InnerClause}));
		DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
		GenerateForAttributes(Enumeration, Enumeration, Name, DefinitionVst);
		return DefinitionVst;
	}

	// As GenerateForScopedPaths and GenerateForScopedMacro (DG:807-848)
	Vst::TNodeRef<Vst::Macro> GenerateForScopedMacro(const TArray<TQueryHandle<FModuleParts>>& Scopes, const TArray<uLang::CUTF8String>& UnresolvedScopePaths)
	{
		Vst::TNodeRef<Vst::Clause> InnerClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::HasSemicolonOrNewline);
		InnerClause->SetNewLineAfter(false);

		for (const TQueryHandle<FModuleParts>& Scope : Scopes)
		{
			Vst::TNodeRef<Vst::PathLiteral> NewPathLiteral = Vst::TNodeRef<Vst::PathLiteral>::New(Scope.Get()->Path, NullWhence());
			NewPathLiteral->SetNumNewLinesAfter(0);
			InnerClause->AppendChild(NewPathLiteral);
		}
		for (const uLang::CUTF8String& Path : UnresolvedScopePaths)
		{
			Vst::TNodeRef<Vst::PathLiteral> NewPathLiteral = Vst::TNodeRef<Vst::PathLiteral>::New(Path, NullWhence());
			NewPathLiteral->SetNumNewLinesAfter(0);
			InnerClause->AppendChild(NewPathLiteral);
		}

		return Vst::TNodeRef<Vst::Macro>::New(
			NullWhence(),
			GenerateUseOfIntrinsic(Words.Scoped),
			Vst::ClauseArray{InnerClause});
	}

	// As GenerateForScopedAccessLevel (DG:850-873)
	FNodePtr GenerateForScopedAccessLevel(const TQueryHandle<FDefinition>& ScopedAccessLevel)
	{
		if (!ShouldGenerate(ScopedAccessLevel, true))
		{
			return FNodePtr();
		}

		const FScopedAccessLevelDefinition& Level = *Context.Execute(ScopedAccessLevelDefinitionQuery, Project, ScopedAccessLevel).Get();
		if (Level.Scopes.IsEmpty() && Level.UnresolvedScopePaths.IsEmpty())
		{
			// TODO: a `scoped{..}` ScopedAccessLevelDefinitionQuery does not handle
			SetNotHandled("the modules of a scoped level");
			return FNodePtr();
		}

		FIdentifierRef ScopedDefinitionName = GenerateDefinitionIdentifier(ScopedAccessLevel);
		Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(
			NullWhence(),
			ScopedDefinitionName,
			GenerateForScopedMacro(Level.Scopes, Level.UnresolvedScopePaths));

		DefinitionVst->SetNewLineAfter(true);

		// As AddStandardAccessLevelAttributes (LegacySemanticProgram.cpp:740-761): the attributes every access level has, which
		// are those of a built-in one, before its own
		const auto SelectAttributable = [&](bool bName) -> FNodeRef { return bName ? FNodeRef(ScopedDefinitionName) : FNodeRef(DefinitionVst); };
		for (const FBuiltInAttribute& Attribute : Table.PublicClass.Get()->Attributes)
		{
			GenerateForAttributeGeneric(FindLookupDefinition(Table, Attribute.Class), SelectAttributable);
		}
		GenerateForAttributes(ScopedAccessLevel, ScopedAccessLevel, ScopedDefinitionName, DefinitionVst);
		return DefinitionVst;
	}

	// The name in the `Name(..)` a function is defined with, and that invocation. Null if the definition is of another form.
	static const VerseInc::CExprIdentifierUnresolved* GetFunctionIdentifier(const FDefinition& Function, const VerseInc::CExprInvocation*& OutInvocation)
	{
		const VerseInc::CExpressionBase* Node = Function.Node.Get();
		if (Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition)
		{
			return nullptr;
		}
		const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(*Node).Element().Get();
		if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
		{
			return nullptr;
		}
		OutInvocation = static_cast<const VerseInc::CExprInvocation*>(Element);
		const VerseInc::CExpressionBase* Callee = OutInvocation->GetCallee().Get();
		if (Callee == nullptr || Callee->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			return nullptr;
		}
		return static_cast<const VerseInc::CExprIdentifierUnresolved*>(Callee);
	}

	// The name the function is written with: of an extension method without `operator'.'` (StripExtensionFieldOpName)
	static uLang::CUTF8String GetFunctionName(const TQueryHandle<FDefinition>& Function)
	{
		const VerseInc::CExprInvocation* Invocation = nullptr;
		const VerseInc::CExprIdentifierUnresolved* Identifier = GetFunctionIdentifier(*Function.Get(), Invocation);
		return Identifier != nullptr ? uLang::CUTF8String(Identifier->_Symbol.GetText()) : Function.Get()->Name;
	}

	// As GenerateForFunction (DG:875-1031)
	FNodePtr GenerateForFunction(const TQueryHandle<FDefinition>& Function)
	{
		// TODO: IsCoercion, which only the IR generator marks (MarkCoercion): no function of the analyzer's is one
		if (!ShouldGenerate(Function, true))
		{
			return FNodePtr();
		}

		const VerseInc::CExprInvocation* InvocationAst = nullptr;
		const VerseInc::CExprIdentifierUnresolved* IdentifierAst = GetFunctionIdentifier(*Function.Get(), InvocationAst);
		if (IdentifierAst == nullptr)
		{
			// TODO: a function that is not defined as `Name(..)`
			SetNotHandled("the signature of a function");
			return FNodePtr();
		}

		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Function).Get();
		const VerseInc::CExprDefinition& DefinitionAst = static_cast<const VerseInc::CExprDefinition&>(*Function.Get()->Node.Get());
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const VerseInc::CExprMacroCall* ClassMacroCall = GetClassMacroCall(Context, *Function.Get(), ClassKind);

		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			// TODO: a function FunctionSignatureQuery does not handle: a constructor, whose return type its body gives; one with no
			// return type whose body is no class, as a parametric alias (DG:979-990) and a `union` (DG:966-976); any other
			SetNotHandled(IsConstructor(Table, Attributes) == ESpecifier::Yes ? "the return type of a constructor"
				: !DefinitionAst.ValueDomain() && ClassMacroCall == nullptr ? "a function with no return type"
				: "the signature of a function");
			return FNodePtr();
		}

		Functions.Add(Function);
		ON_SCOPE_EXIT { Functions.Pop(); };
		TGuardValue<TQueryHandle<FScope>> SignatureScopeGuard(SignatureScope, GetFunctionScope(Function).Scope);

		const FFunctionType& FunctionType = *Signature.PositiveType.Get();

		Vst::TNodeRef<Vst::PrePostCall> Call = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
		FIdentifierRef FunctionName = GenerateDefinitionIdentifier(GetFunctionName(Function).ToStringView(), Function);
		Vst::TNodeRef<Vst::Clause> ParameterList = GenerateForParameters(Function, Signature, *IdentifierAst, *InvocationAst);

		switch (Signature.ExtensionFieldAccessorKind)
		{
		case EExtensionFieldAccessorKind::Function:
		{
			FunctionName->SetTag(Vst::PrePostCall::Op::Expression);
			Call->AppendChild(FunctionName);
			Call->AppendChild(ParameterList);
			break;
		}
		case EExtensionFieldAccessorKind::ExtensionDataMember:
		{
			// TODO: ErrDigest_Unimplemented, "Extension data members are not implemented yet."
			SetNotHandled("an extension data member");
			return FNodePtr();
		}
		case EExtensionFieldAccessorKind::ExtensionMethod:
		{
			FunctionName->SetTag(Vst::PrePostCall::Op::DotIdentifier);
			Vst::TNodeRef<Vst::Clause> LhsParameter = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
			LhsParameter->SetTag(Vst::PrePostCall::Op::SureCall);

			Vst::TNodeRef<Vst::PrePostCall> DotCall = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
			DotCall->AppendChild(LhsParameter);
			DotCall->AppendChild(FunctionName);
			Call->AppendChild(DotCall);

			if (ParameterList->GetChildCount() == 1)
			{
				FNodeRef Child = ParameterList->TakeChildAt(0);
				check(Child->IsA<Vst::Where>());
				Vst::TNodeRef<Vst::Where> WhereNode = Child.As<Vst::Where>();
				LhsParameter->AppendChild(WhereNode);
				FNodeRef Lhs = WhereNode->GetLhs();
				check(Lhs->IsA<Vst::Parens>());
				check(Lhs->GetChildCount() == 2);
				WhereNode->SetLhs(Lhs->TakeChildAt(0));
				Call->AppendChild(AsClause(Lhs->TakeChildAt(0)));
			}
			else
			{
				check(ParameterList->GetChildCount() == 2);
				LhsParameter->AppendChild(ParameterList->TakeChildAt(0));
				Call->AppendChild(AsClause(ParameterList->TakeChildAt(0)));
			}
			break;
		}
		}

		// As GetBodyIr: the value of the definition
		if (DefinitionAst.Value())
		{
			if (ClassMacroCall != nullptr)
			{
				Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(
					NullWhence(),
					Call,
					GenerateMacroForClass(Function, ClassKind, *ClassMacroCall, true));
				DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);

				// The function's, then the `native` its class got from it (LSA:10190-10215)
				TArray<FDefinitionAttribute> ClassAttributes = Attributes.Attributes;
				for (const FDefinitionAttribute& Moved : Attributes.MovedAttributes)
				{
					if (IsAttributeClass(Moved, Table.NativeClass))
					{
						ClassAttributes.Add(Moved);
						break;
					}
				}
				GenerateForAttributes(ClassAttributes, Attributes.bNotHandled, Function, FunctionName, DefinitionVst);
				return DefinitionVst;
			}

			// TODO: a body that is a `union` (DG:966-976), and a parametric alias, `F(..) := <type>` (DG:979-990): the signature of
			// neither is handled
			Vst::TNodeRef<Vst::TypeSpec> TypedCall = Vst::TNodeRef<Vst::TypeSpec>::New(
				NullWhence(),
				Call,
				GenerateForType(FunctionType.ReturnType));
			Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(
				NullWhence(),
				TypedCall,
				GenerateExternalMacro());
			DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
			GenerateForAttributes(Function, Function, FunctionName, DefinitionVst);
			GenerateForEffectAttributes(FunctionType.Effects, Table.EffectSets.FunctionDefault, FunctionType.bClosed, *Call);
			return DefinitionVst;
		}

		Vst::TNodeRef<Vst::TypeSpec> TypedCall = Vst::TNodeRef<Vst::TypeSpec>::New(
			NullWhence(),
			Call,
			GenerateForType(FunctionType.ReturnType));
		TypedCall->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
		GenerateForAttributes(Function, Function, FunctionName, TypedCall);
		GenerateForEffectAttributes(FunctionType.Effects, Table.EffectSets.FunctionDefault, FunctionType.bClosed, *Call);
		return TypedCall;
	}

	// As GenerateForDataDefinition (DG:1033-1104)
	FNodePtr GenerateForDataDefinition(const TQueryHandle<FDefinition>& DataDefinition)
	{
		if (!ShouldGenerate(DataDefinition, true))
		{
			return FNodePtr();
		}

		const FDefinition& Definition = *DataDefinition.Get();
		const FDataDefinitionType& DataType = *Context.Execute(DataDefinitionTypeQuery, Project, DataDefinition).Get();
		if (DataType.Kind != EDataDefinitionTypeKind::HasType)
		{
			// TODO: a data definition DataDefinitionTypeQuery does not handle: a value domain that is not handled, a function
			// among them (GenerateForExpression, DG:1070-1073)
			SetNotHandled("the type of a data definition");
			return FNodePtr();
		}

		// TODO: IsLive is also where the value domain has the `reads` effect (CDataDefinition::IsLive, _ValueDomainEffects), which
		// FDataDefinitionType does not have: of the value domains DataDefinitionTypeQuery handles none calls a function but a
		// parametric type's
		FIdentifierRef NameNode = GenerateDefinitionIdentifier(DataDefinition);
		FNodePtr DecoratedNode;
		TQueryHandle<FType> Type = DataType.PositiveType;
		if (Definition.bVar || Definition.bLive)
		{
			DecoratedNode = Vst::TNodeRef<Vst::Mutation>::New(NullWhence(), NameNode, Definition.bVar ? Vst::Mutation::EKeyword::Var : Vst::Mutation::EKeyword::Live, Definition.bLive);

			// As SelfVarAccessLevel, with no attribute: a scoped level is not printed.
			// TODO: who can write a `live` definition that is no `var`, which DefinitionVarAccessLevelQuery does not handle
			GenerateForAttributesGeneric(TConstArrayView<FDefinitionAttribute>(), Context.Execute(DefinitionVarAccessLevelQuery, Project, DataDefinition).Get(),
				[&DecoratedNode](bool) -> FNodeRef { return DecoratedNode.AsRef(); });

			const FPointerType* PointerType = GetNormalType(Type).Get()->As<FPointerType>();
			if (PointerType == nullptr)
			{
				SetNotHandled("the type of a data definition");
				return FNodePtr();
			}
			Type = PointerType->PositiveValueType;
		}
		else
		{
			DecoratedNode = NameNode;
		}

		const VerseInc::CExprDefinition& DefinitionAst = static_cast<const VerseInc::CExprDefinition&>(*Definition.Node.Get());
		Vst::TNodeRef<Vst::TypeSpec> TypeSpecNode = Vst::TNodeRef<Vst::TypeSpec>::New(
			NullWhence(),
			DecoratedNode.AsRef(),
			GenerateForType(Type));

		if (DefinitionAst.Value())
		{
			Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(
				NullWhence(),
				TypeSpecNode,
				GenerateExternalMacro());
			DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
			GenerateForAttributes(DataDefinition, DataDefinition, NameNode, DefinitionVst);
			return DefinitionVst;
		}

		TypeSpecNode->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
		GenerateForAttributes(DataDefinition, DataDefinition, NameNode, TypeSpecNode);
		return TypeSpecNode;
	}

	// As GenerateForParameters (DG:1106-1131). Of an extension method, `(Lhs).Name(Rhs)`, the two as the tuple the legacy
	// compiler makes of them.
	Vst::TNodeRef<Vst::Clause> GenerateForParameters(const TQueryHandle<FDefinition>& Function, const FFunctionSignature& Signature, const VerseInc::CExprIdentifierUnresolved& IdentifierAst,
		const VerseInc::CExprInvocation& Invocation)
	{
		const FDigestScope FunctionScope = GetFunctionScope(Function);
		int32 ParamIndex = 0;
		FNodePtr Parameter;
		if (Signature.ExtensionFieldAccessorKind == EExtensionFieldAccessorKind::ExtensionMethod)
		{
			Vst::TNodeRef<Vst::Parens> Result = Vst::TNodeRef<Vst::Parens>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
			Result->AppendChild(GenerateForParameter(*IdentifierAst.Context(), Signature, FunctionScope, ParamIndex));
			Result->AppendChild(GenerateForParameter(*Invocation.GetArgument(), Signature, FunctionScope, ParamIndex));
			Parameter = Result;
		}
		else
		{
			Parameter = GenerateForParameter(*Invocation.GetArgument(), Signature, FunctionScope, ParamIndex);
		}

		// As GetDefinitionsOfKind<CTypeVariable>: those of no explicit type parameter
		Vst::NodeArray TypeVariableDefinition;
		for (const TQueryHandle<FTypeVariableType>& TypeVariable : Signature.PositiveType.Get()->TypeVariables)
		{
			if (!TypeVariable.Get()->ExplicitParamVariable.Identity.IsZero())
			{
				continue;
			}
			const uLang::CUTF8String& Name = TypeVariable.Get()->Name;
			TypeVariableDefinition.Add(Vst::TNodeRef<Vst::TypeSpec>::New(
				NullWhence(),
				GenerateIdentifierWithQualifierIfNeeded(Name.ToStringView(), Name, FQualifier::Local(), FunctionScope),
				GenerateForType(TypeVariable.Get()->PositiveType)));
		}
		return AsClause(TypeVariableDefinition.IsEmpty()
			? Parameter.AsRef()
			: Vst::TNodeRef<Vst::Where>::New(NullWhence(), Parameter.AsRef(), TypeVariableDefinition).As<Vst::Node>());
	}

	// As GenerateForParameter (DG:1133-1203)
	FNodeRef GenerateForParameter(const VerseInc::CExpressionBase& Expression, const FFunctionSignature& Signature, const FDigestScope& FunctionScope, int32& ParamIndex)
	{
		if (Expression.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			Vst::TNodeRef<Vst::Parens> Result = Vst::TNodeRef<Vst::Parens>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Expression).GetSubExprs())
			{
				Result->AppendChild(GenerateForParameter(*SubExpr, Signature, FunctionScope, ParamIndex));
			}
			return Result;
		}
		if (Expression.GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			// The right-hand side of `where` is handled separately
			return GenerateForParameter(*static_cast<const VerseInc::CExprWhere&>(Expression).Lhs(), Signature, FunctionScope, ParamIndex);
		}
		if (Expression.GetNodeType() != VerseInc::EAstNodeType::Definition || !Signature.Params.IsValidIndex(ParamIndex))
		{
			// A signature that is handled has a definition for each parameter
			SetNotHandled("the signature of a function");
			return FIdentifierRef::New(Words.Underscore.ToStringView(), NullWhence());
		}

		const VerseInc::CExprDefinition& ExprDefinition = static_cast<const VerseInc::CExprDefinition&>(Expression);
		const FFunctionParam& ParamDefinition = Signature.Params[ParamIndex];
		++ParamIndex;
		FNodePtr IdentifierNode;
		TQueryHandle<FType> Type;

		// TODO: qualified named parameters aren't handled by the desugarer yet
		const bool bNeverQualify = ParamDefinition.bNamed;
		if (!ParamDefinition.ImplicitParam.Identity.IsZero())
		{
			const uLang::CUTF8String& Name = ParamDefinition.ImplicitParam.Get()->Name;
			IdentifierNode = GenerateIdentifierWithQualifierIfNeeded(Name.ToStringView(), Name, FQualifier::Local(), FunctionScope, bNeverQualify);
			Type = ParamDefinition.ImplicitParam.Get()->PositiveType;
		}
		else
		{
			IdentifierNode = GenerateIdentifierWithQualifierIfNeeded(ParamDefinition.Name.ToStringView(), ParamDefinition.Name, FQualifier::Local(), FunctionScope, bNeverQualify);
			Type = ParamDefinition.PositiveType;
		}
		FNodePtr ElementNode;
		if (ParamDefinition.bNamed)
		{
			Vst::TNodeRef<Vst::PrePostCall> QMarkNode = Vst::TNodeRef<Vst::PrePostCall>::New(IdentifierNode.AsRef(), NullWhence());
			QMarkNode->PrependQMark(NullWhence());
			ElementNode = QMarkNode;
		}
		else
		{
			ElementNode = IdentifierNode;
		}
		FNodeRef Result = Vst::TNodeRef<Vst::TypeSpec>::New(
			NullWhence(),
			ElementNode.AsRef(),
			GenerateForType(Type));
		if (ExprDefinition.Value())
		{
			Result = Vst::TNodeRef<Vst::Definition>::New(
				NullWhence(),
				Result,
				GenerateExternalMacro());
		}
		return Result;
	}

	// As AsClause (DG:1205-1223)
	static Vst::TNodeRef<Vst::Clause> AsClause(FNodeRef Node)
	{
		if (Node->IsA<Vst::Clause>())
		{
			return Node.As<Vst::Clause>();
		}
		if (const Vst::Parens* Parens = Node->AsNullable<Vst::Parens>())
		{
			Vst::TNodeRef<Vst::Clause> Clause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Parens->GetForm());
			Clause->SetTag(Vst::PrePostCall::Op::SureCall);
			Vst::Node::TransferChildren(Node, Clause);
			return Clause;
		}
		Vst::TNodeRef<Vst::Clause> Clause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
		Clause->SetTag(Vst::PrePostCall::Op::SureCall);
		Clause->AppendChild(Node);
		return Clause;
	}

	// As GenerateForParamTypes (DG:1225-1254), of the parameter type of a function type (CFunctionType::GetParamTypes)
	Vst::TNodeRef<Vst::Clause> GenerateForParamTypes(const TQueryHandle<FType>& ParamsType)
	{
		TArray<TQueryHandle<FType>> ParamTypes;
		TGuardValue<TOptional<FDigestScope>> AliasedTypeScopeGuard(AliasedTypeScope, AliasedTypeScope);
		if (const FTupleType* TupleType = GetNormalType(ParamsType).Get()->As<FTupleType>())
		{
			ParamTypes = TupleType->Elements;
			AliasedTypeScope = GetAliasedTypeScope(ParamsType);
		}
		else
		{
			ParamTypes.Add(ParamsType);
		}

		Vst::TNodeRef<Vst::Clause> ParamList = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
		for (const TQueryHandle<FType>& ParamType : ParamTypes)
		{
			const TQueryHandle<FType> PositiveParamType = AsPositive(Context, ParamType);
			if (const FNamedType* NamedType = GetNormalType(PositiveParamType).Get()->As<FNamedType>())
			{
				Vst::TNodeRef<Vst::PrePostCall> QMarkNode = Vst::TNodeRef<Vst::PrePostCall>::New(
					FIdentifierRef::New(NamedType->Name.ToStringView(), NullWhence()),
					NullWhence());
				QMarkNode->PrependQMark(NullWhence());
				FNodeRef NamedParam = Vst::TNodeRef<Vst::TypeSpec>::New(NullWhence(), QMarkNode, GenerateForType(NamedType->ValueType));
				if (NamedType->bHasValue)
				{
					NamedParam = Vst::TNodeRef<Vst::Definition>::New(NullWhence(), NamedParam, GenerateExternalMacro());
				}
				ParamList->AppendChild(NamedParam);
				continue;
			}
			ParamList->AppendChild(Vst::TNodeRef<Vst::TypeSpec>::New(NullWhence(), GenerateForType(PositiveParamType)));
		}

		ParamList->SetTag(Vst::PrePostCall::Op::SureCall);

		return ParamList;
	}

	// As GenerateForTupleType (DG:1257-1280)
	FNodeRef GenerateForTupleType(const FTupleType& Tuple)
	{
		Vst::TNodeRef<Vst::PrePostCall> Call = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());

		FIdentifierRef TupleIdent = GenerateUseOfIntrinsic(Words.Tuple);
		TupleIdent->SetTag(Vst::PrePostCall::Op::Expression);
		Call->AppendChild(TupleIdent);

		Vst::TNodeRef<Vst::Clause> Elements = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
		for (const TQueryHandle<FType>& ElementType : Tuple.Elements)
		{
			Elements->AppendChild(GenerateForType(ElementType));
		}

		Elements->SetTag(Vst::PrePostCall::Op::SureCall);
		Call->AppendChild(Elements);

		return Call;
	}

	// As GenerateForIntrinsicInvocation (DG:1282-1294)
	FNodeRef GenerateForIntrinsicInvocation(const uLang::CUTF8String& CalleeName, const FNodeRef& Argument)
	{
		FIdentifierRef CalleeIdentifier = GenerateUseOfIntrinsic(CalleeName);
		CalleeIdentifier->SetTag(Vst::PrePostCall::Op::Expression);
		Argument->SetTag(Vst::PrePostCall::Op::SureCall);
		Vst::TNodeRef<Vst::PrePostCall> Call = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
		Call->AppendChild(CalleeIdentifier);
		Call->AppendChild(Argument);
		return Call;
	}

	// As GenerateForIntrinsicTypeInvocation (DG:1296-1307)
	FNodeRef GenerateForIntrinsicTypeInvocation(const uLang::CUTF8String& CalleeName, const TQueryHandle<FType>& TypeArgument)
	{
		return GenerateForIntrinsicInvocation(
			CalleeName,
			Vst::TNodeRef<Vst::Clause>::New(
				GenerateForType(TypeArgument),
				NullWhence(),
				Vst::Clause::EForm::NoSemicolonOrNewline));
	}

	// As GenerateForNominalType of a class (DG:1343-1378): an instance of a parametric type is `t(int)`
	FNodeRef GenerateForClassType(const FClassType& Type)
	{
		const TQueryHandle<FDefinition> Definition = GetTypeDefinition(Type.Definition);
		if (Definition.Get()->Kind != EDeclarationKind::Function)
		{
			return GenerateUseOfDefinition(Definition);
		}

		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Definition).Get();
		FIdentifierRef Name = GenerateUseOfDefinition(Definition);
		Name->SetTag(Vst::PrePostCall::Expression);
		Vst::TNodeRef<Vst::Clause> ArgumentsClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
		for (const FTypeVariableSubstitution& InstTypeVariable : Type.TypeVariableSubstitutions)
		{
			const FTypeVariableType& TypeVariable = *InstTypeVariable.TypeVariable.Get();
			if (!TypeVariable.ExplicitParamVariable.Identity.IsZero() && !TypeVariable.NegativeTypeVariable.Identity.IsZero())
			{
				// The type is a flow type in the legacy compiler, which is no alias: what an alias that flowed into it names
				TGuardValue<TOptional<FDigestScope>> AliasedTypeScopeGuard(AliasedTypeScope, GetAliasedTypeScope(InstTypeVariable.PositiveType));
				FNodeRef Argument = GenerateForNormalType(GetNormalType(InstTypeVariable.PositiveType));

				// As _ExplicitParam->_bNamed: the parameter of the function whose variable this is
				const FFunctionParam* ExplicitParam = Signature.Params.FindByPredicate([&](const FFunctionParam& Param) { return Param.ImplicitParam == TypeVariable.ExplicitParamVariable; });
				if (ExplicitParam == nullptr)
				{
					SetNotHandled("an instance of a parametric type");
				}
				else if (ExplicitParam->bNamed)
				{
					Vst::TNodeRef<Vst::PrePostCall> QMarkNode = Vst::TNodeRef<Vst::PrePostCall>::New(
						FIdentifierRef::New(TypeVariable.Name.ToStringView(), NullWhence()),
						NullWhence());
					QMarkNode->PrependQMark(NullWhence());
					Argument = Vst::TNodeRef<Vst::Definition>::New(NullWhence(), QMarkNode, Argument);
				}
				ArgumentsClause->AppendChild(Argument);
			}
		}
		ArgumentsClause->SetTag(Vst::PrePostCall::SureCall);
		Vst::TNodeRef<Vst::PrePostCall> Invocation = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
		Invocation->AppendChild(Name);
		Invocation->AppendChild(ArgumentsClause);
		return Invocation;
	}

	// AliasedTypeScope for what Type names, if it is an alias: the scope of the alias that names a type that is none. As it is if not.
	TOptional<FDigestScope> GetAliasedTypeScope(const TQueryHandle<FType>& Type)
	{
		TOptional<FDigestScope> Scope = AliasedTypeScope;
		for (const FAliasType* AliasType = Type.Get()->As<FAliasType>(); AliasType != nullptr; AliasType = AliasType->AliasedType.Get()->As<FAliasType>())
		{
			Scope = GetEnclosingScope(GetTypeDefinition(AliasType->Definition));
		}
		return Scope;
	}

	// The definition of a class, an enumeration or a type alias a type names: a built-in one as a lookup gives it
	TQueryHandle<FDefinition> GetTypeDefinition(const FTypeDefinition& Definition)
	{
		return Definition.Declaration.Identity.IsZero() ? FindLookupDefinition(Table, Definition.BuiltIn) : Definition.Declaration;
	}

	// As GenerateForType of a CNormalType (DG:1380-1520)
	FNodeRef GenerateForNormalType(const TQueryHandle<FType>& TypeHandle)
	{
		const FType& Type = *TypeHandle.Get();
		switch (Type.Kind)
		{
		case ETypeKind::False:
		case ETypeKind::Void:
		case ETypeKind::Any:
		case ETypeKind::Comparable:
		case ETypeKind::Logic:
		case ETypeKind::Int:
		case ETypeKind::Rational:
		case ETypeKind::Float:
		case ETypeKind::Char8:
		case ETypeKind::Char32:
		case ETypeKind::Path:
		case ETypeKind::Range:
			return GenerateUseOfIntrinsic(AsCode(Context, Type));
		case ETypeKind::True:
			// `true` when used with parametric types is incorrectly interpreted to be a `logic` value
			return GenerateUseOfIntrinsic(Words.Void);

		case ETypeKind::Class:
			return GenerateForClassType(static_cast<const FClassType&>(Type));
		case ETypeKind::Tuple:
			return GenerateForTupleType(static_cast<const FTupleType&>(Type));
		case ETypeKind::Enumeration:
			return GenerateUseOfDefinition(GetTypeDefinition(static_cast<const FDefinitionType&>(Type).Definition));
		case ETypeKind::Option:
		{
			Vst::TNodeRef<Vst::PrePostCall> Option = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
			Option->AppendChild(Vst::TNodeRef<Vst::Clause>::New((uint8_t)Vst::PrePostCall::Op::Option, NullWhence(), Vst::Clause::EForm::Synthetic));
			Option->AppendChild(GenerateForType(static_cast<const FOptionType&>(Type).ValueType));
			return Option;
		}
		case ETypeKind::TypeType:
		{
			const FTypeType& TypeType = static_cast<const FTypeType&>(Type);
			const TQueryHandle<FType> NegativeType = GetNormalType(TypeType.NegativeType);
			const TQueryHandle<FType> PositiveType = GetNormalType(TypeType.PositiveType);
			if (NegativeType.Get()->Kind == ETypeKind::False)
			{
				if (PositiveType.Get()->Kind == ETypeKind::Any && TypeType.Constraints == Verse::ETypeConstraintFlags::None)
				{
					return GenerateUseOfIntrinsic(Words.Type);
				}
				// The bound as written, which may be an alias
				return GenerateForIntrinsicTypeInvocation(GetConstraintTypeName(TypeType.Constraints, true), TypeType.PositiveType);
			}
			if (PositiveType.Get()->Kind == ETypeKind::Any)
			{
				return GenerateForIntrinsicTypeInvocation(Words.Supertype, TypeType.NegativeType);
			}
			const TQueryHandle<FType> AbsoluteType = AsPositive(Context, PositiveType);
			if (!(AbsoluteType == AsPositive(Context, NegativeType)))
			{
				// TODO: ErrSemantic_Unimplemented, "Use of type `..` in a digest is currently unsupported."
				SetNotHandled("a type of types with two bounds");
			}
			return GenerateForType(AbsoluteType);
		}
		case ETypeKind::Function:
		{
			const FFunctionType& FunctionType = static_cast<const FFunctionType&>(Type);
			FunctionTypes.Add(&FunctionType);
			ON_SCOPE_EXIT { FunctionTypes.Pop(); };
			FIdentifierRef Name = FIdentifierRef::New(Words.Underscore.ToStringView(), NullWhence());
			Vst::TNodeRef<Vst::PrePostCall> PrePost = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
			PrePost->AppendChild(Name);
			PrePost->AppendChild(GenerateForParamTypes(FunctionType.ParamsType));
			GenerateForEffectAttributes(FunctionType.Effects, Table.EffectSets.FunctionDefault, FunctionType.bClosed, *PrePost);
			return Vst::TNodeRef<Vst::Macro>::New(
				NullWhence(),
				GenerateUseOfIntrinsic(Words.Type),
				Vst::ClauseArray{Vst::TNodeRef<Vst::Clause>::New(Vst::TNodeRef<Vst::TypeSpec>::New(NullWhence(), PrePost, GenerateForType(FunctionType.ReturnType)).As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline)});
		}
		case ETypeKind::Array:
		{
			Vst::TNodeRef<Vst::PrePostCall> ArrayTypeFormer = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
			ArrayTypeFormer->AppendChild(Vst::TNodeRef<Vst::Clause>::New((uint8_t)Vst::PrePostCall::Op::FailCall, NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline));
			ArrayTypeFormer->AppendChild(GenerateForType(static_cast<const FArrayType&>(Type).InnerType));
			return ArrayTypeFormer;
		}
		case ETypeKind::Generator:
			return GenerateForIntrinsicInvocation(
				Words.Generator,
				Vst::TNodeRef<Vst::Clause>::New(
					Vst::NodeArray{GenerateForType(static_cast<const FGeneratorType&>(Type).InnerType)},
					NullWhence(),
					Vst::Clause::EForm::NoSemicolonOrNewline));
		case ETypeKind::Map:
		{
			const FMapType& MapType = static_cast<const FMapType&>(Type);
			if (MapType.bWeak)
			{
				return GenerateForIntrinsicInvocation(
					Words.WeakMap,
					Vst::TNodeRef<Vst::Clause>::New(
						Vst::NodeArray{GenerateForType(MapType.KeyType), GenerateForType(MapType.ValueType)},
						NullWhence(),
						Vst::Clause::EForm::NoSemicolonOrNewline));
			}
			Vst::TNodeRef<Vst::PrePostCall> MapTypeFormer = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
			Vst::TNodeRef<Vst::Clause> KeyTypeClause = Vst::TNodeRef<Vst::Clause>::New(GenerateForType(MapType.KeyType), NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
			KeyTypeClause->SetTag(Vst::PrePostCall::FailCall);
			MapTypeFormer->AppendChild(KeyTypeClause);
			MapTypeFormer->AppendChild(GenerateForType(MapType.ValueType));
			return MapTypeFormer;
		}
		case ETypeKind::Variable:
			return GenerateTypeVariableIdentifier(TypeHandle);

		case ETypeKind::Slot:
			// No output of a query has one
			checkNoEntry();
			break;
		case ETypeKind::Union:
			// TODO: GenerateForNominalType of a union: no query has a union
		case ETypeKind::Pointer:
		case ETypeKind::Unknown:
		case ETypeKind::Module:
		case ETypeKind::Reference:
		case ETypeKind::Named:
		case ETypeKind::Object:
		case ETypeKind::Persistable:
		case ETypeKind::Alias:
		default:
			// "Digest generation for .. is unimplemented."
			SetNotHandled("a type the digest does not print");
			break;
		}

		return FIdentifierRef::New("<unknown>", NullWhence());
	}

	// As GenerateDefinitionIdentifier of the definition of a type variable: of the function type or the function that has it,
	// among those printed now
	FNodeRef GenerateTypeVariableIdentifier(const TQueryHandle<FType>& Variable)
	{
		const FTypeVariableType& TypeVariable = static_cast<const FTypeVariableType&>(*Variable.Get());
		const auto IsVariable = [&Variable](const TQueryHandle<FTypeVariableType>& Candidate)
		{
			return !Candidate.Identity.IsZero() && (Candidate.Identity == Variable.Identity || Candidate.Get()->NegativeTypeVariable.Identity == Variable.Identity);
		};

		// A type variable of `type{_(..):..}` is a definition of the function the legacy compiler makes for the type, which is
		// in the scope the type is written in
		if (FunctionTypes.ContainsByPredicate([&IsVariable](const FFunctionType* FunctionType) { return FunctionType->TypeVariables.ContainsByPredicate(IsVariable); }))
		{
			const FDigestScope WrittenScope = AliasedTypeScope.IsSet() ? AliasedTypeScope.GetValue()
				: SignatureScope.Identity.IsZero() ? CurrentScope
				: FDigestScope{SignatureScope, GetModulePath(SignatureScope)};
			return GenerateIdentifierWithQualifierIfNeeded(TypeVariable.Name.ToStringView(), TypeVariable.Name, FQualifier::Local(), WrittenScope, false, true);
		}

		for (int32 FunctionIndex = Functions.Num() - 1; FunctionIndex >= 0; --FunctionIndex)
		{
			const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Functions[FunctionIndex]).Get();
			if (Signature.Kind != EFunctionSignatureKind::HasSignature)
			{
				continue;
			}
			if (Signature.PositiveType.Get()->TypeVariables.ContainsByPredicate(IsVariable)
				|| Signature.Params.ContainsByPredicate([&IsVariable](const FFunctionParam& Param) { return IsVariable(Param.ImplicitParam); }))
			{
				return GenerateIdentifierWithQualifierIfNeeded(TypeVariable.Name.ToStringView(), TypeVariable.Name, FQualifier::Local(), GetFunctionScope(Functions[FunctionIndex]));
			}
		}

		// TODO: a type variable of a function that is not printed now: the definition of the variable (FTypeVariableType has none)
		SetNotHandled("a type variable of another function");
		return FIdentifierRef::New(TypeVariable.Name.ToStringView(), NullWhence());
	}

	// As GenerateForType of a CTypeBase (DG:1522-1534)
	FNodeRef GenerateForType(const TQueryHandle<FType>& Type)
	{
		if (Type.Identity.IsZero())
		{
			SetNotHandled("a type that is not handled");
			return FIdentifierRef::New("<unknown>", NullWhence());
		}

		// If the type is a usable type alias, generate a use of that type alias
		if (const FAliasType* AliasType = Type.Get()->As<FAliasType>())
		{
			return GenerateUseOfDefinition(GetTypeDefinition(AliasType->Definition));
		}

		return GenerateForNormalType(GetNormalType(Type));
	}

	// As GenerateForEffectAttributes (DG:1536-1551)
	void GenerateForEffectAttributes(const FEffectSet& Effects, const FEffectSet& DefaultEffects, bool bClosed, Vst::Node& CallAttributable)
	{
		if (const TOptional<TArray<TQueryHandle<FBuiltInDefinition>>> EffectClasses = ConvertEffectSetToEffectClasses(Table, Effects, DefaultEffects))
		{
			for (const TQueryHandle<FBuiltInDefinition>& EffectClass : EffectClasses.GetValue())
			{
				CallAttributable.AppendAux(Vst::TNodeRef<Vst::Clause>::New(GenerateUseOfDefinition(FindLookupDefinition(Table, EffectClass)).As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::IsAppendAttributeHolder));
			}
		}
		if (bClosed)
		{
			CallAttributable.AppendAux(Vst::TNodeRef<Vst::Clause>::New(GenerateUseOfDefinition(FindLookupDefinition(Table, Table.ClosedClass)).As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::IsAppendAttributeHolder));
		}
	}

	// As CAttributable::HasAttributeClass of the attributes of a class: of a built-in class as the table has them
	ESpecifier HasClassAttribute(const TQueryHandle<FDefinition>& Class, const TQueryHandle<FBuiltInDefinition>& AttributeClass)
	{
		return ::HasClassAttribute(Context, Project, Table, Class, AttributeClass);
	}

	// As HasAttributeClass of the attributes of the module at Path: those of its first explicit `module{..}` definition
	ESpecifier HasModuleAttribute(const uLang::CUTF8String& Path, const TQueryHandle<FBuiltInDefinition>& AttributeClass)
	{
		const FModuleParts& Parts = *Context.Execute(ModulePartsQuery, Project, Path).Get();
		const FModulePart* NodePart = nullptr;
		if (!GetModuleNodePart(Parts, NodePart))
		{
			// Which definition is the first explicit one is not known
			return ESpecifier::NotHandled;
		}
		if (NodePart == nullptr || !NodePart->bExplicitDefinition)
		{
			return ESpecifier::No;
		}
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, NodePart->Definition).Get();
		return Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, AttributeClass);
	}

	// As GenerateForScopedAttribute (DG:1597-1609)
	void GenerateForScopedAttribute(const TArray<TQueryHandle<FModuleParts>>& Scopes, const TArray<uLang::CUTF8String>& UnresolvedScopePaths, const FNodeRef& Attributable)
	{
		Vst::TNodeRef<Vst::Macro> NewScopedMacro = GenerateForScopedMacro(Scopes, UnresolvedScopePaths);
		Vst::TNodeRef<Vst::Clause> WrapperClause = Vst::TNodeRef<Vst::Clause>::New(NewScopedMacro.As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::IsAppendAttributeHolder);
		Attributable->AppendAux(WrapperClause);
	}

	// As GenerateForAttributeGeneric with no text value (DG:2054-2144), unfiltered. SelectAttributable: of whether the class
	// is one for names, the node the attribute goes on.
	template <typename FSelect>
	void GenerateForAttributeGeneric(const TQueryHandle<FDefinition>& AttributeClass, const FSelect& SelectAttributable)
	{
		const ESpecifier Name = HasClassAttribute(AttributeClass, Table.AttributeClasses.Scopes.Name);
		const ESpecifier Prefix = HasClassAttribute(AttributeClass, Table.AttributeClasses.Scopes.Attribute);
		if (Name == ESpecifier::NotHandled || Prefix == ESpecifier::NotHandled)
		{
			// TODO: the attributes of the class of an attribute, where one is not handled (DefinitionAttributesQuery)
			SetNotHandled("the attributes of the class of an attribute");
			return;
		}
		FNodeRef Attributable = SelectAttributable(Name == ESpecifier::Yes);

		// Getters and setters appear in no digest
		const FDefinition& ClassDefinition = *AttributeClass.Get();
		if (IsBuiltIn(ClassDefinition) && (ClassDefinition.BuiltIn == Table.AttributeClasses.GetterClass || ClassDefinition.BuiltIn == Table.AttributeClasses.SetterClass))
		{
			return;
		}

		TQueryHandle<FDefinition> AttributeDefinition = AttributeClass;

		DeclareDependencyOnModule(GetEnclosingScope(AttributeClass).ModulePath);

		// Some attributes are a function and a class: the function has the name of the attribute, the class "_attribute" after it
		const uLang::CUTF8String ClassName = GetDefinitionName(ClassDefinition);
		if (ClassName.ToStringView().EndsWith(Words.AttributeSuffix.ToStringView()))
		{
			const uLang::CUTF8String ConstructorName(ClassName.ToStringView().SubViewTrimEnd(Words.AttributeSuffix.ByteLen()));
			const FDigestScope ClassScope = GetEnclosingScope(AttributeClass);
			if (!ClassScope.Scope.Identity.IsZero())
			{
				// TODO: the class of an attribute that is in no module (FindFirstDefinitionOfKind of its scope)
				SetNotHandled("the class of an attribute that is in no module");
				return;
			}

			// As FindFirstDefinitionOfKind<CFunction>
			for (const TQueryHandle<FDefinition>& Candidate : FindModuleDefinitions(Context, Context.Execute(ModulePartsQuery, Project, ClassScope.ModulePath), ConstructorName))
			{
				const FDefinition& CandidateDefinition = *Candidate.Get();
				if (IsBuiltIn(CandidateDefinition) ? CandidateDefinition.BuiltIn.Get()->Kind == EDefinitionKind::Function : CandidateDefinition.Kind == EDeclarationKind::Function)
				{
					AttributeDefinition = Candidate;
					break;
				}
			}
		}

		FIdentifierRef AttributeIdentifier = GenerateUseOfDefinition(AttributeDefinition);

		// Only the prefix attributes on the definition itself get a newline
		if (Attributable->IsA<Vst::Definition>() || Attributable->IsA<Vst::TypeSpec>())
		{
			AttributeIdentifier->SetNewLineAfter(true);
		}

		// As GetAttributeClauseForm (DG:2009-2024)
		Vst::TNodeRef<Vst::Clause> WrapperClause = Vst::TNodeRef<Vst::Clause>::New(AttributeIdentifier.As<Vst::Node>(), NullWhence(),
			Prefix == ESpecifier::Yes ? Vst::Clause::EForm::IsPrependAttributeHolder : Vst::Clause::EForm::IsAppendAttributeHolder);
		Attributable->AppendAux(WrapperClause);
	}

	// As GenerateForAttributesGeneric (DG:2146-2195). AccessLevel: null for none.
	template <typename FSelect>
	void GenerateForAttributesGeneric(TConstArrayView<FDefinitionAttribute> Attributes, const FDefinitionAccessLevel* AccessLevel, const FSelect& SelectAttributable)
	{
		for (const FDefinitionAttribute& Attribute : Attributes)
		{
			if (Attribute.bNotHandled)
			{
				// TODO: an attribute whose class DefinitionAttributesQuery does not say: a call or an archetype, with
				// GenerateForExpression of its arguments (DG:1625-2005); a name whose lookup is not handled; a scoped level by
				// name on a definition that is not data
				SetNotHandled("the class of an attribute");
				continue;
			}

			// As IsScopedAccessSpecifier: `scoped{..}`, whose class has the attributes of every access level, and a scoped level by name
			if (Attribute.bScoped)
			{
				GenerateForScopedAttribute(Attribute.Scopes, Attribute.UnresolvedScopePaths, SelectAttributable(HasClassAttribute(FindLookupDefinition(Table, Table.PublicClass), Table.AttributeClasses.Scopes.Name) == ESpecifier::Yes));
				continue;
			}
			const bool bIsAccessLevelAttribute =
				IsAttributeClass(Attribute, Table.PublicClass)
				|| IsAttributeClass(Attribute, Table.InternalClass)
				|| IsAttributeClass(Attribute, Table.ProtectedClass)
				|| IsAttributeClass(Attribute, Table.PrivateClass)
				|| IsAttributeClass(Attribute, Table.EpicInternalClass);
			if (IsScopedLevelDefinition(Context, *Attribute.Class.Get()))
			{
				const FScopedAccessLevelDefinition& Level = *Context.Execute(ScopedAccessLevelDefinitionQuery, Project, Attribute.Class).Get();
				GenerateForScopedAttribute(Level.Scopes, Level.UnresolvedScopePaths, SelectAttributable(HasClassAttribute(Attribute.Class, Table.AttributeClasses.Scopes.Name) == ESpecifier::Yes));
			}
			else if (!bIsAccessLevelAttribute)
			{
				if (!Attribute.bName)
				{
					// As GenerateForAttributeArchetype (DG:2026-2052) of `available{..}`, down to its class
					DeclareDependencyOnModule(GetEnclosingScope(Attribute.Class).ModulePath);

					// TODO: GenerateForExpression of its arguments, and which node it goes on
					SetNotHandled("arguments of attributes");
				}
				else
				{
					GenerateForAttributeGeneric(Attribute.Class, SelectAttributable);
				}
			}
		}

		if (AccessLevel != nullptr)
		{
			if (AccessLevel->Kind != EDefinitionAccessLevelKind::HasLevel)
			{
				// TODO: a level that is not handled (DefinitionAccessLevelQuery, ClassSpecifiersQuery)
				SetNotHandled("the access level of a definition");
			}
			else if (AccessLevel->bStated)
			{
				switch (AccessLevel->Level)
				{
				case EAccessLevel::Public: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.PublicClass), SelectAttributable); break;
				case EAccessLevel::Internal: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.InternalClass), SelectAttributable); break;
				case EAccessLevel::Protected: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.ProtectedClass), SelectAttributable); break;
				case EAccessLevel::Private: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.PrivateClass), SelectAttributable); break;
				case EAccessLevel::Scoped: /* handled above */ break;
				case EAccessLevel::EpicInternal: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.EpicInternalClass), SelectAttributable); break;
				}
			}
		}
	}

	// As GenerateForAttributes of a definition's attributes (DG:2202-2220): an attribute whose class is one for names goes on
	// the name, any other on the definition; then SelfAccessLevel
	void GenerateForAttributes(TConstArrayView<FDefinitionAttribute> Attributes, bool bAttributesNotHandled, const TQueryHandle<FDefinition>& Definition, const FIdentifierRef& NameAttributable, const FNodeRef& DefAttributable)
	{
		if (bAttributesNotHandled)
		{
			// TODO: a definition whose attributes DefinitionAttributesQuery does not read
			SetNotHandled("the attributes of a definition");
		}
		GenerateForAttributesGeneric(
			Attributes,
			Context.Execute(DefinitionAccessLevelQuery, Project, Definition).Get(),
			[&NameAttributable, &DefAttributable](bool bName) -> FNodeRef { return bName ? FNodeRef(NameAttributable) : DefAttributable; });
	}

	// As GenerateForAttributes of a definition (DG:2222-2225). Attributed: the definition whose attributes they are, null for
	// none; of a module, its first explicit `module{..}` definition.
	void GenerateForAttributes(const TQueryHandle<FDefinition>& Attributed, const TQueryHandle<FDefinition>& Definition, const FIdentifierRef& NameAttributable, const FNodeRef& DefAttributable)
	{
		if (Attributed.Identity.IsZero())
		{
			GenerateForAttributes(TConstArrayView<FDefinitionAttribute>(), false, Definition, NameAttributable, DefAttributable);
			return;
		}
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Attributed).Get();
		GenerateForAttributes(Attributes.Attributes, Attributes.bNotHandled, Definition, NameAttributable, DefAttributable);
	}

	// As GenerateExternalMacro (DG:2227-2234)
	Vst::TNodeRef<Vst::Macro> GenerateExternalMacro()
	{
		return Vst::TNodeRef<Vst::Macro>::New(
			NullWhence(),
			GenerateUseOfIntrinsic(Words.External),
			Vst::ClauseArray{Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline)});
	}

	// As ShouldGenerate (DG:2373-2412), unfiltered. No definition of the source has a generated name.
	bool ShouldGenerate(const TQueryHandle<FDefinition>& Handle, bool bCheckPackage)
	{
		const FDefinition& Definition = *Handle.Get();

		// Don't generate field overrides if their base field wouldn't be generated due to being in an inaccessible class
		TQueryHandle<FDefinition> Overridden;
		EOverrideLinkKind Link = GetOverriddenDefinition(Context, Project, Handle, Overridden);
		if (Link == EOverrideLinkKind::NotHandled)
		{
			// TODO: a link that is not handled (OverrideLinksQuery)
			SetNotHandled("what a member overrides");
			bNotHandledIfAny = true;
			return false;
		}
		if (Link == EOverrideLinkKind::Overrides)
		{
			// As GetBaseClassOverriddenDefinition (LegacyDefinition.cpp:91-100): down the chain to the last that is in no interface
			TQueryHandle<FDefinition> BaseClassOverridden = Handle;
			while (Link == EOverrideLinkKind::Overrides)
			{
				EClassDefinitionKind OverriddenKind = EClassDefinitionKind::Class;
				GetClassMacroCall(Context, *GetLogicalScope(Overridden.Get()->Scope).Get()->Type.Get(), OverriddenKind);
				if (OverriddenKind == EClassDefinitionKind::Interface)
				{
					break;
				}
				BaseClassOverridden = Overridden;
				Link = GetOverriddenDefinition(Context, Project, BaseClassOverridden, Overridden);
				if (Link == EOverrideLinkKind::NotHandled)
				{
					SetNotHandled("what a member overrides");
					bNotHandledIfAny = true;
					return false;
				}
			}

			const TQueryHandle<FDefinition> BaseOverrideEnclosingDefinition = GetEnclosingDefinition(Context, Project, *BaseClassOverridden.Get());
			if (!BaseOverrideEnclosingDefinition.Identity.IsZero() && !ShouldGenerate(BaseOverrideEnclosingDefinition, false))
			{
				return false;
			}
		}

		// A definition in a function is printed where its function is: here the class of a parametric type, whose definition is
		// the function's

		// Don't generate digest definitions for the built-in snippet, or definitions outside the current package
		if (IsBuiltIn(Definition))
		{
			return false;
		}
		if (bCheckPackage && !IsModule(Definition) && Definition.Scope.Get()->Package != Package)
		{
			return false;
		}
		return true;
	}

	// As DeclareDependencyOnScope (DG:2414-2481), of a scope of the module at UsingModulePath
	void DeclareDependencyOnModule(const uLang::CUTF8String& UsingModulePath)
	{
		if (!IsSameOrChildOf(CurrentModulePath, UsingModulePath) && UsingModulePath != Words.VersePath)
		{
			uLang::CUTF8String UsingVersePath;
			const TArray<uLang::CUTF8String> ModuleHierarchyLimitedByAvailable = GetModuleHierarchyLimitedByAvailableAttribute(UsingModulePath);
			if (!ModuleHierarchyLimitedByAvailable.IsEmpty())
			{
				UsingVersePath = GetParentModulePath(ModuleHierarchyLimitedByAvailable.Last());
				if (UsingVersePath.IsEmpty())
				{
					// TODO: ErrDigest_DisallowedUsing, "Expecting `..` to have an enclosing module since it is using the @available attribute."
					SetNotHandled("a `using` of a module of the program with `@available`");
					return;
				}
			}
			else
			{
				UsingVersePath = UsingModulePath;
			}

			Usings.AddUnique(UsingVersePath);
		}

		// TODO: the packages the digest depends on (_DependencyPackages)
	}

	// As GetModuleHierarchyLimitedByAvailableAttribute (DG:2483-2516): the module and those around it up to the first with
	// `@available`, none if there is none
	TArray<uLang::CUTF8String> GetModuleHierarchyLimitedByAvailableAttribute(const uLang::CUTF8String& ModulePath)
	{
		TArray<uLang::CUTF8String> ModulesOut;
		for (uLang::CUTF8String CurrentModule = ModulePath; CurrentModule.IsFilled(); CurrentModule = GetParentModulePath(CurrentModule))
		{
			ModulesOut.Add(CurrentModule);

			const ESpecifier Available = HasModuleAttribute(CurrentModule, Table.AvailableClass);
			if (Available == ESpecifier::NotHandled)
			{
				// TODO: an attribute of a module that is not handled (DefinitionAttributesQuery)
				SetNotHandled("the attributes of a module");
			}
			if (Available == ESpecifier::Yes)
			{
				return ModulesOut;
			}
		}
		return TArray<uLang::CUTF8String>();
	}

	// As CNamed::GetName: of a built-in definition and of a module too
	static uLang::CUTF8String GetDefinitionName(const FDefinition& Definition)
	{
		if (IsBuiltIn(Definition))
		{
			return Definition.BuiltIn.Get()->Name;
		}
		if (IsModule(Definition))
		{
			const uLang::CUTF8String& Path = Definition.Module.Get()->Path;
			return uLang::CUTF8String(Path.ToStringView().SubViewTrimBegin(GetParentModulePath(Path).ByteLen() + 1));
		}
		return Definition.Name;
	}

	// As GetScopePath of the logical scope a qualifier names
	uLang::CUTF8String GetQualifierPath(const FQualifier& Qualifier)
	{
		const FDefinition& Definition = *Qualifier.Definition.Get();
		if (IsModule(Definition))
		{
			return Definition.Module.Get()->Path;
		}
		if (IsBuiltIn(Definition))
		{
			return uLang::CUTF8String("%s/%s", Definition.BuiltIn.Get()->ModulePath.AsCString(), Definition.BuiltIn.Get()->Name.AsCString());
		}
		return uLang::CUTF8String("%s/%s", GetScopePath(Definition.Scope).AsCString(), Definition.Name.AsCString());
	}

	// As GenerateForQualifier (DG:2518-2574)
	FNodeRef GenerateForQualifier(const FIdentifierRef& Identifier, const FQualifier& Qualifier, const FDigestScope& Scope)
	{
		if (Qualifier.Type == FQualifier::EType::Local)
		{
			return GenerateUseOfIntrinsic(Words.Local);
		}
		uLang::CUTF8String QualifierPath = GetQualifierPath(Qualifier);
		if (Qualifier.Type == FQualifier::EType::NominalType)
		{
			// Only ever use the "MyModule." way of qualifying things outside of the MyModule itself
			const FDefinition& Definition = *Qualifier.Definition.Get();
			const uLang::CUTF8String ModulePath = IsModule(Definition) ? Definition.Module.Get()->Path : GetEnclosingScope(Qualifier.Definition).ModulePath;
			const TArray<uLang::CUTF8String> ModuleHierarchyLimitedByAvailable = GetModuleHierarchyLimitedByAvailableAttribute(ModulePath);
			if (!ModuleHierarchyLimitedByAvailable.IsEmpty() && !IsSameOrChildOf(Scope.ModulePath, ModulePath))
			{
				if (!IsModule(Definition))
				{
					// NominalType is a class/interface: the @available module prefix applies to the type, not the member
					FQualifier TypeQualifier;
					if (!GetImplicitQualifier(Context, Project, Qualifier.Definition, TypeQualifier))
					{
						SetNotHandled("what a member overrides");
					}
					else if (!TypeQualifier.IsUnspecified())
					{
						FIdentifierRef TypeIdentifier = FIdentifierRef::New(GetDefinitionName(Definition).ToStringView(), NullWhence());
						FNodeRef TypeQualifierNode = GenerateForQualifier(TypeIdentifier, TypeQualifier, Scope);
						TypeIdentifier->AppendChild(TypeQualifierNode);
						return TypeIdentifier;
					}
				}
				else
				{
					for (const uLang::CUTF8String& ModuleInAvailableHierarchy : ModuleHierarchyLimitedByAvailable)
					{
						// As GetName of the module: the last segment of its path
						const uLang::CUTF8String ParentPath = GetParentModulePath(ModuleInAvailableHierarchy);
						const uLang::CUTF8String IdentifierPrefix(ModuleInAvailableHierarchy.ToStringView().SubViewTrimBegin(ParentPath.ByteLen() + 1));
						Identifier->_OriginalCode = IdentifierPrefix + "." + Identifier->_OriginalCode;
						QualifierPath = ParentPath;
					}
				}
			}
		}

		return Vst::TNodeRef<Vst::PathLiteral>::New(QualifierPath, NullWhence());
	}

	// As CanQualify (DG:2576-2581)
	bool CanQualify(const FQualifier& Qualifier)
	{
		return Package.Get()->EffectiveVerseVersion >= Words.LocalQualifiersVersion
			? Qualifier.Type != FQualifier::EType::Unknown
			: Qualifier.Type != FQualifier::EType::Unknown && Qualifier.Type != FQualifier::EType::Local;
	}

	// As NeedsQualification (DG:2583-2647). bLocalDefinition: the definition is one of a function in Scope that has no
	// other definition of the name, and is what the walk finds first.
	bool NeedsQualification(const uLang::CUTF8String& Symbol, const FDigestScope& Scope, bool bLocalDefinition = false)
	{
		bool bHasResolution = false;
		FQualifier UnambiguousQualifier;
		uLang::CUTF8String UnambiguousModulePath;
		bool bUnambiguousIsScopeOrOfModule = false;

		const auto ProcessDefinition = [&](const FQualifier& Qualifier, const uLang::CUTF8String& EnclosingModulePath, bool bIsScopeOrOfModule) -> bool
		{
			if (!bHasResolution)
			{
				bHasResolution = true;
				UnambiguousQualifier = Qualifier;
				UnambiguousModulePath = EnclosingModulePath;
				bUnambiguousIsScopeOrOfModule = bIsScopeOrOfModule;
			}
			else if (!(Qualifier == UnambiguousQualifier))
			{
				return true;
			}
			return false;
		};

		// Source 1: Global (module/snippet) definitions
		for (const FQualifier& Qualifier : Context.Execute(GlobalQualifiersQuery, Project, Symbol).Get()->Qualifiers)
		{
			if (ProcessDefinition(Qualifier, Qualifier.Definition.Get()->Module.Get()->Path, true))
			{
				return true;
			}
		}

		// Source 2: Non-global definitions visible from Scope via scope hierarchy and inheritance
		if (bLocalDefinition && ProcessDefinition(FQualifier::Local(), Scope.ModulePath, false))
		{
			return true;
		}
		for (TQueryHandle<FScope> WalkScope = Scope.Scope; !WalkScope.Identity.IsZero() && !IsModuleOrSnippet(*WalkScope.Get()); WalkScope = WalkScope.Get()->Parent)
		{
			if (WalkScope.Get()->Kind == EScopeKind::Class && GetClassOverrideLookupKind(Context, Project, WalkScope.Get()->Type, Symbol) != EIdentifierLookupKind::Scope)
			{
				// TODO: what a class has of a name where the lookup is not made (GetClassOverrideLookupKind)
				SetNotHandled("what a class has of a name");
				return false;
			}

			// As FindDefinitions of the scope, for no package
			for (const TQueryHandle<FDefinition>& Definition : Context.Execute(ScopeDefinitionsQuery, WalkScope, Symbol, FQualifier(), TQueryHandle<FDesugaredPackage>()).Get()->Definitions)
			{
				FQualifier Qualifier;
				if (!GetImplicitQualifier(Context, Project, Definition, Qualifier))
				{
					// TODO: a link that is not handled (OverrideLinksQuery)
					SetNotHandled("what a member overrides");
					return false;
				}
				const FDigestScope EnclosingScope = GetEnclosingScope(Definition);
				if (ProcessDefinition(Qualifier, EnclosingScope.ModulePath, Definition.Get()->Kind == EDeclarationKind::Function || EnclosingScope.Scope.Identity.IsZero()))
				{
					return true;
				}
			}
		}

		if (bHasResolution)
		{
			const TArray<uLang::CUTF8String> ModuleHierarchyLimitedByAvailable = GetModuleHierarchyLimitedByAvailableAttribute(UnambiguousModulePath);
			if (!ModuleHierarchyLimitedByAvailable.IsEmpty()
				&& bUnambiguousIsScopeOrOfModule
				&& UnambiguousModulePath.IsFilled() && !IsSameOrChildOf(Scope.ModulePath, UnambiguousModulePath))
			{
				return true;
			}
		}

		return false;
	}

	// As GenerateIdentifierWithQualifierIfNeeded (DG:2649-2667)
	FIdentifierRef GenerateIdentifierWithQualifierIfNeeded(const uLang::CUTF8StringView& IdentifierString, const uLang::CUTF8String& SymbolToResolve, const FQualifier& ImplicitQualifier, const FDigestScope& Scope,
		bool bNeverQualify = false, bool bLocalDefinition = false)
	{
		FIdentifierRef IdentifierNode = FIdentifierRef::New(IdentifierString, NullWhence());

		FNodePtr QualifierNode;
		if (!bNeverQualify && CanQualify(ImplicitQualifier) && NeedsQualification(SymbolToResolve, Scope, bLocalDefinition))
		{
			QualifierNode = GenerateForQualifier(IdentifierNode, ImplicitQualifier, Scope);
		}

		if (QualifierNode)
		{
			IdentifierNode->AppendChild(QualifierNode.AsRef());
		}

		return IdentifierNode;
	}

	// As &Definition._EnclosingScope
	FDigestScope GetEnclosingScope(const TQueryHandle<FDefinition>& Handle)
	{
		const FDefinition& Definition = *Handle.Get();
		if (IsModule(Definition))
		{
			return FDigestScope{TQueryHandle<FScope>(), GetParentModulePath(Definition.Module.Get()->Path)};
		}
		if (IsBuiltIn(Definition))
		{
			return FDigestScope{TQueryHandle<FScope>(), Definition.BuiltIn.Get()->ModulePath};
		}
		return FDigestScope{IsModuleOrSnippet(*Definition.Scope.Get()) ? TQueryHandle<FScope>() : Definition.Scope, GetModulePath(Definition.Scope)};
	}

	// The scope of the parameters and type variables of Function
	FDigestScope GetFunctionScope(const TQueryHandle<FDefinition>& Function)
	{
		const TQueryHandle<FScope> Scope = Context.Execute(ScopeQuery, MakeFunctionScopeKey(Function));
		return FDigestScope{Scope, GetModulePath(Scope)};
	}

	// As GenerateDefinitionIdentifier (DG:2674-2682)
	FIdentifierRef GenerateDefinitionIdentifier(const uLang::CUTF8StringView& IdentifierString, const TQueryHandle<FDefinition>& Definition, bool bNeverQualify = false)
	{
		FQualifier ImplicitQualifier;
		if (!GetImplicitQualifier(Context, Project, Definition, ImplicitQualifier))
		{
			// TODO: a link that is not handled (OverrideLinksQuery)
			SetNotHandled("what a member overrides");
			return FIdentifierRef::New(IdentifierString, NullWhence());
		}
		return GenerateIdentifierWithQualifierIfNeeded(IdentifierString, GetDefinitionName(*Definition.Get()), ImplicitQualifier, GetEnclosingScope(Definition), bNeverQualify);
	}

	FIdentifierRef GenerateDefinitionIdentifier(const TQueryHandle<FDefinition>& Definition, bool bNeverQualify = false)
	{
		const uLang::CUTF8String Name = GetDefinitionName(*Definition.Get());
		return GenerateDefinitionIdentifier(Name.ToStringView(), Definition, bNeverQualify);
	}

	// As GenerateUseOfDefinition (DG:2684-2688)
	FIdentifierRef GenerateUseOfDefinition(const TQueryHandle<FDefinition>& Definition)
	{
		DeclareDependencyOnModule(GetEnclosingScope(Definition).ModulePath);

		const uLang::CUTF8String Name = GetDefinitionName(*Definition.Get());
		FQualifier ImplicitQualifier;
		if (!GetImplicitQualifier(Context, Project, Definition, ImplicitQualifier))
		{
			// TODO: a link that is not handled (OverrideLinksQuery)
			SetNotHandled("what a member overrides");
			return FIdentifierRef::New(Name.ToStringView(), NullWhence());
		}
		return GenerateIdentifierWithQualifierIfNeeded(Name.ToStringView(), Name, ImplicitQualifier, CurrentScope);
	}

	// As GenerateUseOfIntrinsic (DG:2690-2693)
	FIdentifierRef GenerateUseOfIntrinsic(const uLang::CUTF8String& IntrinsicName)
	{
		return GenerateIdentifierWithQualifierIfNeeded(IntrinsicName.ToStringView(), IntrinsicName, FQualifier::NominalType(Context.Execute(ModuleDefinitionQuery, Project, Words.VersePath)), CurrentScope);
	}
};
}

void PackageDigestQuery(IQueryContext& Context, TOutputHandle<FPackageDigest> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDesugaredPackage> Package)
{
	FDigestGenerator Generator(Context, Project, Package);

	FPackageDigest Result;
	Result.Text = Generator.Generate();
	OutHandle.Finalize(MoveTemp(Result));
}
