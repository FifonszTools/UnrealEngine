// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DigestQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AttributeArgumentQueries.h"
#include "Compiler/AttributeValidationQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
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
#include "Compiler/UnionQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ScopeExit.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringView.h"

// DG: Legacy/SemanticAnalyzer/LegacyDigestGenerator.cpp
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

namespace Vst = VerseLegacy::Verse::Vst;
using VerseLegacy::Verse::NullWhence;

// 1 - initial version
// 2 - the definitions of the modules of the compat constraint roots too
static constexpr uint32 GGlobalQualifiersQueryVersion = 2;

// 1 - initial version
// 2 - an `available{..}` adds the `using` of its class's module; a variance member has a number where its name is taken;
//     the classes an attribute's class is tested with are the built-in table's; an attribute whose class is not known has
//     a reason of its own
// 3 - a variance member's name is taken where the class has members of it that override each other
// 4 - a super type that is a built-in class
// 5 - the attributes of a module whose first explicit definition is not known are not handled
// 6 - a union of no function, its variants, and a union as a type
// 7 - a parametric union, and an instance of one as a type
// 8 - `@deprecated` on the `using` of a deprecated module, where the package can access `epic_internal`
// 9 - a parametric alias, a function with no return type whose body is a type expression
// 10 - the key and the value of a weak map are written by their normal types
// 11 - the modules of the package are those under the root of its role, and the module of the program one of them
//      constrains is used as any other module
// 12 - data whose value domain is a function is not handled
// 13 - the function of an attribute is not handled where what its module has of the name is not known
// 14 - an attribute that is a call, with its text
// 15 - an attribute that is an archetype, with its arguments
// 16 - the attributes of a super type
// 17 - data whose value domain is a function is written with the name of the data or function the value domain names
// 18 - the variance members of the class of a parametric type whose members and super types have no call with a type
//      variable in the arguments, but of the function itself
// 19 - the variance members of the members a class has itself where a super type has a type variable in its arguments
// 20 - the variance members of the members a class inherits from an instance of a class that inherits from no instance
//      itself
// 21 - the variance members of a class with an instance of a parametric class in a member that is no `var`
// 22 - an instance of a parametric interface is a super type of the digest each time it is written
// 23 - the variance members of what a class inherits through the super types of an instance, and of an instance that is
//      written in the class of another
// 24 - in the variance members an instance that the walk of a member comes to again is the same one: in a `var`, in an
//      argument of an instance, through the class as it is written, and the class of an instance in its own members; an
//      instance of a parametric struct
// 25 - the variance members with an instance whose argument is a type variable of a method
// 26 - the variance members with an instance of a class that has a method with type variables of its own
// 27 - the variance members with a data member, a parameter or a return type whose type is a call of a function that
//      returns a type
// 28 - a `remover(..)` attribute is left out, as `getter(..)` and `setter(..)` are
static constexpr uint32 GPackageDigestQueryVersion = 28;

// As the arguments of GetVarianceName: the suffix of the name, and what the member origin adds where the name is free
struct FDigestVarianceName
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Suffix;
	FOffsetString OriginSuffix;
};
NESS_REFLECT_STRUCT(, FDigestVarianceName, void, Suffix, OriginSuffix);

// What GenerateForExpression of the legacy compiler writes of the value of an argument of an attribute
struct FDigestValueWords
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString True;
	FOffsetString False;
	FOffsetString Option;
	FOffsetString Array;

	// The class `editable` (_editable of CSemanticProgram), and its arguments that no digest has
	FOffsetString EditableModulePath;
	FOffsetString EditableClassName;
	TOffsetArray<FOffsetString> EditableArgumentsLeftOut;
};
NESS_REFLECT_STRUCT(, FDigestValueWords, void, True, False, Option, Array, EditableModulePath, EditableClassName, EditableArgumentsLeftOut);

// What CDigestGeneratorImpl of the legacy compiler has as constants
struct FDigestWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// As NumNewLinesForSpacing and LocalHostString
	int32 NumNewLinesForSpacing = 0;
	FOffsetString LocalHost;

	// The path of the module the intrinsic names are qualified with (_VerseModule)
	FOffsetString VersePath;

	// The Verse version from which `(local:)` is written (Verse::Version::LocalQualifiers)
	uint32 LocalQualifiersVersion = 0;

	FOffsetString Module;
	FOffsetString Using;
	FOffsetString Import;
	FOffsetString Class;
	FOffsetString Struct;
	FOffsetString Interface;
	FOffsetString Enum;
	FOffsetString Union;
	FOffsetString Scoped;
	FOffsetString External;
	FOffsetString Tuple;
	FOffsetString Void;
	FOffsetString Type;
	FOffsetString Supertype;
	FOffsetString WeakMap;
	FOffsetString Generator;
	FOffsetString Local;
	FOffsetString Underscore;

	// What ends the name of an attribute's class that has a function of the name before it
	FOffsetString AttributeSuffix;

	// What GenerateForExpression has as constants
	FDigestValueWords Values;

	// What the names of the variance members of a parametric class end with, in the order they are made
	TOffsetArray<FDigestVarianceName> VarianceNames;

	// As `@available{MinUploadedAtFNVersion := N}` of the variance member of what a class inherits: the name and N
	FOffsetString MinUploadedAtFNVersion;
	uint32 InheritedVarianceVersion = 0;

	FOffsetString NotHandledPrefix;
	FOffsetString NotHandledIfAnyPrefix;
};
NESS_REFLECT_STRUCT(, FDigestWords, void, NumNewLinesForSpacing, LocalHost, VersePath, LocalQualifiersVersion, Module, Using, Import, Class, Struct, Interface, Enum, Union, Scoped, External,
	Tuple, Void, Type, Supertype, WeakMap, Generator, Local, Underscore, AttributeSuffix, Values, VarianceNames,
	MinUploadedAtFNVersion, InheritedVarianceVersion, NotHandledPrefix, NotHandledIfAnyPrefix);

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
	Words.Union = "union";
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
	Words.Values.True = "true";
	Words.Values.False = "false";
	Words.Values.Option = "option";
	Words.Values.Array = "array";
	Words.Values.EditableModulePath = "/Verse.org/Simulation";
	Words.Values.EditableClassName = "editable";
	Words.Values.EditableArgumentsLeftOut = {"ToolTip", "Categories"};

	// As GenerateVariance: the inherited version, then the original one, of each `_Variance` before `_VarVariance`
	Words.VarianceNames = {{"_Variance", "_Inherited"}, {"_VarVariance", "_Inherited"}, {"_Variance", ""}, {"_VarVariance", ""}};
	Words.MinUploadedAtFNVersion = "MinUploadedAtFNVersion";
	Words.InheritedVarianceVersion = VerseLegacy::VerseFN::UploadedAtFNVersion::FixSubtypingIgnoringInheritedFieldsVersion;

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

	// Every module with a part, the program's and those of the compat constraint roots: one map of the whole program
	const TConstArrayView<FProjectModulePath> ModulePaths = Context.Execute(ProjectModulePathsQuery, Project).Get()->Modules;
	TArray<TQueryHandle<FModuleMembers>> ModuleMembers;
	ModuleMembers.Reserve(ModulePaths.Num());
	for (const FProjectModulePath& ModulePath : ModulePaths)
	{
		ModuleMembers.Add(Context.ExecuteAndDemand(ModuleMembersQuery, Context.Execute(ModulePartsQuery, Project, ModulePath.Root, ModulePath.Path)));
	}
	for (int32 ModuleIndex = 0; ModuleIndex < ModulePaths.Num(); ++ModuleIndex)
	{
		const FProjectModulePath& ModulePath = ModulePaths[ModuleIndex];
		const uLang::CUTF8String& Path = ModulePath.Path;
		const FModuleMembers& Members = *ModuleMembers[ModuleIndex].Get();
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
			bDefined = Context.Execute(ModulePartsQuery, Project, ModulePath.Root, GetSubmodulePath(Path, Name)).Get()->Parts.Num() > 0;
		}
		if (bDefined)
		{
			// As GetImplicitQualifier of a definition of a module
			Result.Qualifiers.AddUnique(FQualifier::NominalType(Context.Execute(ModuleDefinitionQuery, Project, ModulePath.Root, Path)));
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

// The module Scope is in, null of the program and of a compat constraint root
static TQueryHandle<FModuleParts> GetScopeModule(TQueryHandle<FScope> Scope)
{
	while (Scope.Get()->Kind != EScopeKind::ModulePart && Scope.Get()->Kind != EScopeKind::Program && Scope.Get()->Kind != EScopeKind::CompatConstraintRoot)
	{
		Scope = Scope.Get()->Parent;
	}
	return Scope.Get()->Kind == EScopeKind::ModulePart ? Scope.Get()->Module : TQueryHandle<FModuleParts>();
}

// The path of the module Scope is in, empty of the program and of a compat constraint root
uLang::CUTF8String GetModulePath(TQueryHandle<FScope> Scope)
{
	const TQueryHandle<FModuleParts> Module = GetScopeModule(Scope);
	return Module.Identity.IsZero() ? uLang::CUTF8String() : uLang::CUTF8String(Module.Get()->Path);
}

// The root the module Scope is in is under
static VerseLegacy::EPackageRole GetModuleRoot(TQueryHandle<FScope> Scope)
{
	const TQueryHandle<FModuleParts> Module = GetScopeModule(Scope);
	return Module.Identity.IsZero() ? VerseLegacy::EPackageRole::Source : Module.Get()->Root;
}

// A scope the generator resolves a name from, as a CScope of the legacy compiler
struct FDigestScope
{
	// The scope of a class, an enumeration or a function. Null of a module, which has only its path.
	TQueryHandle<FScope> Scope;

	// The path of the module the scope is or is in
	uLang::CUTF8String ModulePath;

	// The root that module is under
	VerseLegacy::EPackageRole ModuleRoot = VerseLegacy::EPackageRole::Source;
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

	// The root the package's modules are under
	// TODO: the attributes of a module of another root that the package names (GetModuleHierarchyLimitedByAvailableAttribute
	// of what a compat constraint package names of the program): they are read of the module at that path under this root
	VerseLegacy::EPackageRole Root;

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
		, Root(GetRootRole(*InPackage.Get()))
		, CurrentModulePath(RootPath)
	{
		CurrentScope.ModulePath = RootPath;
		CurrentScope.ModuleRoot = Root;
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
		TGuardValue<FDigestScope> CurrentScopeGuard(CurrentScope, FDigestScope{TQueryHandle<FScope>(), Path, Root});

		bool bGeneratedAnything = false;
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, Root, Path);
		const TConstArrayView<FModuleMember> Members = Context.Execute(ModuleMembersQuery, Module).Get()->Members;
		TArray<TQueryHandle<FModuleParts>> Submodules;
		Submodules.Reserve(Members.Num());
		for (const FModuleMember& Member : Members)
		{
			Submodules.Add(Member.bSubmodule || Member.bModuleDefinition ? Context.ExecuteAndDemand(ModulePartsQuery, Project, Root, GetSubmodulePath(Path, Member.Name)) : TQueryHandle<FModuleParts>());
		}
		for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
		{
			const FModuleMember& Member = Members[MemberIndex];
			// The module of the name is one definition, however many parts it has
			if (Member.bSubmodule || Member.bModuleDefinition)
			{
				const uLang::CUTF8String SubmodulePath = GetSubmodulePath(Path, Member.Name);
				if (Submodules[MemberIndex].Get()->Parts.Num() > 0)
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

	// As GenerateForScope of a class, an enumeration or a union: of each member, in the order of the source
	bool GenerateForTypeScope(const TQueryHandle<FDefinition>& Type, const TQueryHandle<FScope>& Scope, const FNodeRef& Parent)
	{
		TGuardValue<FDigestScope> CurrentScopeGuard(CurrentScope, FDigestScope{Scope, GetModulePath(Scope), GetModuleRoot(Scope)});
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

			// TODO: a definition whose kind is not stated (GetDefinitionKind)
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
			const bool bParametricType = GetClassMacroCall(Context, Definition, ClassKind) != nullptr || GetUnionMacroCall(Context, Definition) != nullptr;
			return GenerateDefinition(GetFunctionName(Handle).ToStringView(), bParametricType, Parent, [&]() { return GenerateForFunction(Handle); });
		}
		case EDefinitionKind::ModuleAlias:
			return GenerateDefinition(Definition.Name.ToStringView(), false, Parent, [&]() { return GenerateForModuleAlias(Handle); });
		case EDefinitionKind::TypeAlias:
			return GenerateDefinition(Definition.Name.ToStringView(), false, Parent, [&]() { return GenerateForTypeAlias(Handle); });
		case EDefinitionKind::Module:
		case EDefinitionKind::TypeVariable:
			return false;
		case EDefinitionKind::Union:
			if (GetUnionMacroCall(Context, Definition) == nullptr)
			{
				// TODO: a `union` that DeclaredTypeQuery makes no type of
				if (Definition.Scope.Get()->Package != Package)
				{
					return false;
				}
				AppendNotHandled(Parent, Definition.Name.ToStringView(), "a union", true);
				return true;
			}
			return GenerateDefinition(Definition.Name.ToStringView(), true, Parent, [&]() { return GenerateForUnion(Handle); });
		case EDefinitionKind::UnionVariant:
			return GenerateDefinition(Definition.Name.ToStringView(), false, Parent, [&]() { return GenerateForUnionVariant(Handle); });
		default:
			checkNoEntry();
			return false;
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
				const FModuleParts& Parts = *Context.Execute(ModulePartsQuery, Project, Root, Path).Get();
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
			const TQueryHandle<FDefinition> Module = Context.Execute(ModuleDefinitionQuery, Project, Root, Path);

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
			const FModuleParts& Parts = *Context.Execute(ModulePartsQuery, Project, Root, Path).Get();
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

			// `@deprecated` on the `using` of a deprecated module, where the digest's own compile may use the attribute
			// (DG:230-236, DG:2468)
			if (CanRootModuleAccessEpicInternal(Context, Package))
			{
				switch (IsDeprecatedIncludingEnclosing(UsingPath))
				{
				case ESpecifier::Yes:
				{
					FIdentifierRef DeprecatedIdentifier = GenerateUseOfIntrinsic(Table.DeprecatedClass.Get()->Name);
					DeprecatedIdentifier->SetNewLineAfter(true);
					UsingMacro->AppendAux(Vst::TNodeRef<Vst::Clause>::New(DeprecatedIdentifier.As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::IsPrependAttributeHolder));
					break;
				}
				case ESpecifier::No:
					break;
				case ESpecifier::NotHandled:
					// TODO: the attributes of the module, or of one around it, that are not handled (DefinitionAttributesQuery)
					SetNotHandled("`@deprecated` on a `using`");
					break;
				}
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
		Arguments->AppendChild(Vst::TNodeRef<Vst::PathLiteral>::New(Reference.Module.Get()->Path.ToStringView(), NullWhence()));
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
					for (const FNodeRef& SuperNode : GenerateForSuperType(Class, Scope, *SuperTypeAst, VisitedSuperInterfaces))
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
		GenerateForAttributesGeneric(Class, Context.Execute(DefinitionAttributesQuery, Project, Class).Get()->MacroAttributes, &Specifiers.ConstructorAccess, [&ClassId](bool) -> FNodeRef { return ClassId; });

		// Structs have no need for, nor the ability to hide, a `Variance` field
		if (bParametric && ClassKind != EClassDefinitionKind::Struct)
		{
			GenerateVariance(Class, InnerClause);
		}

		GenerateForTypeScope(Class, Context.Execute(ScopeQuery, MakeClassScopeKey(Class)), InnerClause);

		SetLastChildNewLinesAfter(*InnerClause);

		return ClassMacro;
	}

	// As GenerateForSuperType (DG:314-381), unfiltered: the class the expression denotes, an interface once.
	// VisitedPublicSuperInterfaces: the interfaces listed, each as the legacy compiler has one object of it.
	TArray<FNodeRef> GenerateForSuperType(const TQueryHandle<FDefinition>& Class, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& SuperTypeAst,
		TArray<TQueryHandle<FType>>& VisitedPublicSuperInterfaces)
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

			// An interface is left out by its object. An instance of a parametric interface is an object of its own each
			// time it is written, so it is one with another where both are the same alias: the last alias on the way to it.
			TQueryHandle<FType> Visited = SuperNormalType;
			if (bInterface && !SuperClass->TypeVariableSubstitutions.IsEmpty())
			{
				Visited = TQueryHandle<FType>();
				for (TQueryHandle<FType> Alias = SuperType.PositiveType; Alias.Get()->Kind == ETypeKind::Alias; Alias = static_cast<const FAliasType&>(*Alias.Get()).AliasedType)
				{
					Visited = Alias;
				}
			}
			if (!bInterface || Visited.Identity.IsZero() || !VisitedPublicSuperInterfaces.Contains(Visited))
			{
				if (bInterface && !Visited.Identity.IsZero())
				{
					VisitedPublicSuperInterfaces.Add(Visited);
				}
				Ret.Add(GenerateForNormalType(SuperNormalType));
			}
		}
		else
		{
			Ret.Add(GenerateForType(SuperType.PositiveType));
		}

		// Propagate the attributes through to the emitted super type entries (DG:367-378): each as the checks of the class
		// analyze it, from the scope the class is in, which of the class of a parametric type is its function
		if (SuperTypeAst.HasAttributes())
		{
			const FDefinition& Declaration = *Class.Get();
			const TQueryHandle<FScope> AttributeScope = Declaration.Kind == EDeclarationKind::Function ? ::GetFunctionScope(Context, Declaration.Node, Declaration.Scope) : Declaration.Scope;
			TArray<FDefinitionAttribute> Attributes;
			FGlitchList Glitches;
			for (const VerseInc::SAttribute& Attribute : SuperTypeAst._Attributes)
			{
				Attributes.Add(AnalyzeUseAttribute(Context, Project, Declaration.Node, AttributeScope, Attribute, Glitches));
			}
			for (const FNodeRef& SuperNode : Ret)
			{
				GenerateForAttributesGeneric(Class, Attributes, nullptr, [&SuperNode](bool) -> FNodeRef { return SuperNode; });
			}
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

	// Whether Type has a type variable in it: in the arguments of an instance and in what an alias names too. A null handle has.
	static bool MentionsTypeVariable(const TQueryHandle<FType>& TypeHandle)
	{
		if (TypeHandle.Identity.IsZero())
		{
			return true;
		}
		const auto InSubstitutions = [](TConstArrayView<FTypeVariableSubstitution> Substitutions)
		{
			return Substitutions.ContainsByPredicate([](const FTypeVariableSubstitution& Substitution)
			{
				return MentionsTypeVariable(Substitution.NegativeType) || MentionsTypeVariable(Substitution.PositiveType);
			});
		};
		const FType& Type = *TypeHandle.Get();
		switch (Type.Kind)
		{
		case ETypeKind::Unknown:
		case ETypeKind::False:
		case ETypeKind::True:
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
		case ETypeKind::Module:
		case ETypeKind::Enumeration:
		case ETypeKind::Persistable:
		case ETypeKind::Object:
			return false;
		case ETypeKind::TypeType:
			return MentionsTypeVariable(static_cast<const FTypeType&>(Type).NegativeType) || MentionsTypeVariable(static_cast<const FTypeType&>(Type).PositiveType);
		case ETypeKind::Class:
			return InSubstitutions(static_cast<const FClassType&>(Type).TypeVariableSubstitutions);
		case ETypeKind::Union:
			return InSubstitutions(static_cast<const FUnionType&>(Type).TypeVariableSubstitutions);
		case ETypeKind::Array:
			return MentionsTypeVariable(static_cast<const FArrayType&>(Type).InnerType);
		case ETypeKind::Generator:
			return MentionsTypeVariable(static_cast<const FGeneratorType&>(Type).InnerType);
		case ETypeKind::Map:
			return MentionsTypeVariable(static_cast<const FMapType&>(Type).KeyType) || MentionsTypeVariable(static_cast<const FMapType&>(Type).ValueType);
		case ETypeKind::Pointer:
			return MentionsTypeVariable(static_cast<const FPointerType&>(Type).NegativeValueType) || MentionsTypeVariable(static_cast<const FPointerType&>(Type).PositiveValueType);
		case ETypeKind::Reference:
			return MentionsTypeVariable(static_cast<const FReferenceType&>(Type).NegativeValueType) || MentionsTypeVariable(static_cast<const FReferenceType&>(Type).PositiveValueType);
		case ETypeKind::Option:
			return MentionsTypeVariable(static_cast<const FOptionType&>(Type).ValueType);
		case ETypeKind::Tuple:
			return static_cast<const FTupleType&>(Type).Elements.ContainsByPredicate([](const TQueryHandle<FType>& Element) { return MentionsTypeVariable(Element); });
		case ETypeKind::Function:
			return static_cast<const FFunctionType&>(Type).TypeVariables.Num() > 0 || MentionsTypeVariable(static_cast<const FFunctionType&>(Type).ParamsType)
				|| MentionsTypeVariable(static_cast<const FFunctionType&>(Type).ReturnType);
		case ETypeKind::Variable:
			return true;
		case ETypeKind::Named:
			return MentionsTypeVariable(static_cast<const FNamedType&>(Type).ValueType);
		case ETypeKind::Alias:
			return MentionsTypeVariable(static_cast<const FAliasType&>(Type).AliasedType);
		case ETypeKind::Slot:
		default:
			// No output of a query has a slot type
			checkNoEntry();
			return true;
		}
	}

	// Whether Predicate holds of Type or of a type it is made of: the arguments of an instance and what an alias names too,
	// not the bounds of a type variable or the members of a class. A null handle has.
	static bool HasTypePart(const TQueryHandle<FType>& TypeHandle, TFunctionRef<bool(const TQueryHandle<FType>&)> Predicate)
	{
		if (TypeHandle.Identity.IsZero())
		{
			return true;
		}
		if (Predicate(TypeHandle))
		{
			return true;
		}
		const auto InSubstitutions = [&Predicate](TConstArrayView<FTypeVariableSubstitution> Substitutions)
		{
			return Substitutions.ContainsByPredicate([&Predicate](const FTypeVariableSubstitution& Substitution)
			{
				return HasTypePart(Substitution.NegativeType, Predicate) || HasTypePart(Substitution.PositiveType, Predicate);
			});
		};
		const FType& Type = *TypeHandle.Get();
		switch (Type.Kind)
		{
		case ETypeKind::Unknown:
		case ETypeKind::False:
		case ETypeKind::True:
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
		case ETypeKind::Module:
		case ETypeKind::Enumeration:
		case ETypeKind::Persistable:
		case ETypeKind::Object:
			return false;
		case ETypeKind::TypeType:
			return HasTypePart(static_cast<const FTypeType&>(Type).NegativeType, Predicate) || HasTypePart(static_cast<const FTypeType&>(Type).PositiveType, Predicate);
		case ETypeKind::Class:
			return InSubstitutions(static_cast<const FClassType&>(Type).TypeVariableSubstitutions);
		case ETypeKind::Union:
			return InSubstitutions(static_cast<const FUnionType&>(Type).TypeVariableSubstitutions);
		case ETypeKind::Array:
			return HasTypePart(static_cast<const FArrayType&>(Type).InnerType, Predicate);
		case ETypeKind::Generator:
			return HasTypePart(static_cast<const FGeneratorType&>(Type).InnerType, Predicate);
		case ETypeKind::Map:
			return HasTypePart(static_cast<const FMapType&>(Type).KeyType, Predicate) || HasTypePart(static_cast<const FMapType&>(Type).ValueType, Predicate);
		case ETypeKind::Pointer:
			return HasTypePart(static_cast<const FPointerType&>(Type).NegativeValueType, Predicate) || HasTypePart(static_cast<const FPointerType&>(Type).PositiveValueType, Predicate);
		case ETypeKind::Reference:
			return HasTypePart(static_cast<const FReferenceType&>(Type).NegativeValueType, Predicate) || HasTypePart(static_cast<const FReferenceType&>(Type).PositiveValueType, Predicate);
		case ETypeKind::Option:
			return HasTypePart(static_cast<const FOptionType&>(Type).ValueType, Predicate);
		case ETypeKind::Tuple:
			return static_cast<const FTupleType&>(Type).Elements.ContainsByPredicate([&Predicate](const TQueryHandle<FType>& Element) { return HasTypePart(Element, Predicate); });
		case ETypeKind::Function:
			return HasTypePart(static_cast<const FFunctionType&>(Type).ParamsType, Predicate) || HasTypePart(static_cast<const FFunctionType&>(Type).ReturnType, Predicate);
		case ETypeKind::Variable:
			return false;
		case ETypeKind::Named:
			return HasTypePart(static_cast<const FNamedType&>(Type).ValueType, Predicate);
		case ETypeKind::Alias:
			return HasTypePart(static_cast<const FAliasType&>(Type).AliasedType, Predicate);
		case ETypeKind::Slot:
		default:
			// No output of a query has a slot type
			checkNoEntry();
			return true;
		}
	}

	// Whether a node under Node is an identifier with one of Names
	static bool NamesAnyOf(const VerseInc::CAstNode& Node, const TArray<uLang::CUTF8String>& Names)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const uLang::CUTF8StringView Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText();
			if (Names.ContainsByPredicate([&Name](const uLang::CUTF8String& Other) { return Other.ToStringView() == Name; }))
			{
				return true;
			}
		}
		bool bNames = false;
		Node.VisitChildrenLambda([&bNames, &Names](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			bNames = bNames || NamesAnyOf(Child, Names);
		});
		return bNames;
	}

	// The names of what is defined under Node, a member of a class: its parameters and its type variables among them
	static void ListDefinedNames(const VerseInc::CAstNode& Node, TArray<uLang::CUTF8String>& OutNames)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(Node).Element().Get();
			if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				OutNames.AddUnique(uLang::CUTF8String(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element)._Symbol.GetText()));
			}
		}
		Node.VisitChildrenLambda([&OutNames](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			ListDefinedNames(Child, OutNames);
		});
	}

	// Whether Invocation, where a type is written, is a call of a function that is a parametric type whose body is a class
	// or an interface: an instance, whose members the walk goes into (VisitInstanceMembers)
	bool IsCallOfParametricClass(const VerseInc::CExprInvocation& Invocation, const FTypeExpressionScope& Scope)
	{
		const FParametricTypeCall Call = GetParametricTypeCall(Context, Project, Scope, Invocation);
		if (!Call.bParametricType || Call.bWrongArgumentCount || Call.Function.IsNullOrEmpty())
		{
			return false;
		}
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Call.Function).Get();
		const FTypeType* ReturnType = Signature.Kind == EFunctionSignatureKind::HasSignature && Signature.bParametricTypeScope
			? GetNormalType(Signature.PositiveType.Get()->ReturnType).Get()->As<FTypeType>() : nullptr;
		return ReturnType != nullptr && GetNormalType(ReturnType->PositiveType).Get()->As<FClassType>() != nullptr;
	}

	// Whether the types under Node, a part of what a member of the class of a parametric type is written with, have a call
	// that the legacy compiler may make flow types for whose child is a type variable, and that is no instance of a
	// parametric class: a call with one of Names, the names of the type variables of the function and of what the member
	// defines, under its arguments, that is no type former, no definee and not of OwnFunction, the function itself by its
	// plain name, which is the class as written (null where the name may mean something else).
	bool HasCallOfTypeVariables(const VerseInc::CAstNode& Node, const FTypeExpressionScope& Scope, const TArray<uLang::CUTF8String>& Names, const uLang::CUTF8String* OwnFunction)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			// The left side of a definition that is a call is what is defined, `F(X:t)`. A value is no type.
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Node);
			const VerseInc::CExpressionBase* Element = Definition.Element().Get();
			if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
			{
				const VerseInc::CExprInvocation& Definee = static_cast<const VerseInc::CExprInvocation&>(*Element);
				if ((Definee.GetCallee().IsValid() && HasCallOfTypeVariables(*Definee.GetCallee(), Scope, Names, OwnFunction))
					|| HasCallOfTypeVariables(*Definee.GetArgument(), Scope, Names, OwnFunction))
				{
					return true;
				}
			}
			else if (Element != nullptr && HasCallOfTypeVariables(*Element, Scope, Names, OwnFunction))
			{
				return true;
			}
			return Definition.ValueDomain().IsValid() && HasCallOfTypeVariables(*Definition.ValueDomain(), Scope, Names, OwnFunction);
		}
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(Node);
			const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
			const bool bOwnFunction = Callee != nullptr && OwnFunction != nullptr && VerseInc::IsPlainIdentifier(*Callee, *OwnFunction);
			const ETypeFormerCall TypeFormer = Callee != nullptr ? GetTypeFormerCall(Context, Project, Scope, *Callee) : ETypeFormerCall::None;
			const bool bTypeFormer = TypeFormer == ETypeFormerCall::Tuple || TypeFormer == ETypeFormerCall::Subtype || TypeFormer == ETypeFormerCall::Generator;
			if (!bOwnFunction && !bTypeFormer && !VarianceCallNodes.Contains(&Node) && NamesAnyOf(*Invocation.GetArgument(), Names) && !IsCallOfParametricClass(Invocation, Scope))
			{
				return true;
			}
		}
		bool bHas = false;
		Node.VisitChildrenLambda([this, &bHas, &Scope, &Names, OwnFunction](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			bHas = bHas || HasCallOfTypeVariables(Child, Scope, Names, OwnFunction);
		});
		return bHas;
	}

	static bool IsOnlyDefinition(TConstArrayView<TQueryHandle<FDefinition>> Definitions, const TQueryHandle<FDefinition>& Definition)
	{
		return Definitions.Num() == 1 && Definitions[0] == Definition;
	}

	// The type variables a function makes for Variable, one of its signature: itself, the one its explicit type parameter is
	// known by, and the negative one of each
	static void AddTypeVariables(const TQueryHandle<FTypeVariableType>& Variable, TArray<TQueryHandle<FType>>& OutVariables, TArray<uLang::CUTF8String>* OutNames)
	{
		if (Variable.Identity.IsZero() || OutVariables.Contains(TQueryHandle<FType>(Variable)))
		{
			return;
		}
		OutVariables.Add(TQueryHandle<FType>(Variable));
		if (OutNames != nullptr)
		{
			OutNames->AddUnique(Variable.Get()->Name);
		}
		AddTypeVariables(Variable.Get()->NegativeTypeVariable, OutVariables, OutNames);
		AddTypeVariables(Variable.Get()->ExplicitParamVariable, OutVariables, OutNames);
	}

	static void AddTypeVariables(const FFunctionSignature& Signature, TArray<TQueryHandle<FType>>& OutVariables, TArray<uLang::CUTF8String>* OutNames)
	{
		for (const TQueryHandle<FTypeVariableType>& Variable : Signature.PositiveType.Get()->TypeVariables)
		{
			AddTypeVariables(Variable, OutVariables, OutNames);
		}
		for (const FFunctionParam& Param : Signature.Params)
		{
			AddTypeVariables(Param.ImplicitParam, OutVariables, OutNames);
		}
	}

	// The two flow types an instance is made with for a type variable of its function, as the walk of its members comes to
	// them
	struct FVarianceFlow
	{
		TQueryHandle<FTypeVariableType> TypeVariable;

		// What the flow types are of: the argument, a type of the class that is digested
		TQueryHandle<FType> NegativeType;
		TQueryHandle<FType> PositiveType;

		// Which flow types they are, among those of one written instance. INDEX_NONE of an argument that an instance in
		// the class of another has with no type variable in it.
		int32 Key = INDEX_NONE;
	};

	// A call of a function that returns a type, which the type of a data member, of a parameter or the return type of a
	// method is written as: what the function returns as it is written, and the flow types the call is made with. No call
	// where the types are null.
	struct FVarianceCall
	{
		TQueryHandle<FType> NegativeReturnType;
		TQueryHandle<FType> PositiveReturnType;
		TArray<FVarianceFlow> Flows;
	};

	// What the walk of the variance members reads of the class of a parametric type
	struct FVarianceClass
	{
		// The type variables of the function
		TArray<TQueryHandle<FType>> FunctionVariables;

		// The type variables of the methods of the class
		TArray<TQueryHandle<FType>> MethodVariables;

		// The class as its function is written, which a use of the function in the class is, and its negative class
		TQueryHandle<FType> GenericClass;
		TQueryHandle<FType> NegativeGenericClass;

		// As GetType of each data definition of the class and the function type of each function, in the order they are made
		TArray<TQueryHandle<FType>> MemberTypes;

		// The same of the definitions of the negative class, which have the negative types of those of the class
		// (SetNegativeMemberTypes)
		TArray<TQueryHandle<FType>> NegativeMemberTypes;

		// As IsVar of each: false of a function
		TArray<bool> MemberIsVar;

		// The definition of each
		TArray<TQueryHandle<FDefinition>> Members;

		// The call the type of each is written as, of a function its return type, and those of the parameters of a function
		TArray<FVarianceCall> MemberCalls;
		TArray<TArray<FVarianceCall>> MemberParamCalls;
		bool bHasMemberCall = false;

		// A super type has a type variable in its arguments: the members the class inherits are those of an instance
		bool bInheritsOfInstance = false;
	};

	// The type variables of the function the walk of the members comes to (DG:471-473)
	struct FVarianceTypes
	{
		TArray<TQueryHandle<FType>> VarTypes;
		TArray<TQueryHandle<FType>> NegativeTypes;
		TArray<TQueryHandle<FType>> PositiveTypes;

		// The type variables of the methods of the class and of the function types on the way
		TArray<TQueryHandle<FType>> OtherVariables;

		// The walk came to a type variable whose function is not known
		bool bUnknownVariable = false;
	};

	// An instance whose definitions the walk of a member has come to, with the polarity it came with
	struct FVisitedVarianceInstance
	{
		TQueryHandle<FDefinition> Function;
		bool bNegative = false;
		ETypePolarity Polarity = ETypePolarity::Positive;

		// FVarianceFlow::Key of each type variable of the function
		TArray<int32> FlowKeys;

		bool operator==(const FVisitedVarianceInstance& Other) const
		{
			return Function == Other.Function && bNegative == Other.bNegative && Polarity == Other.Polarity && FlowKeys == Other.FlowKeys;
		}
	};

	// What the walk of one member has come to of one instance that is written in the class that is digested
	struct FVarianceSite
	{
		// The flow types come to: by FVarianceFlow::Key and the polarity
		TArray<TPair<int32, ETypePolarity>> VisitedFlowTypes;

		// The instance and those written in the class of its function, which have its flow types
		TArray<FVisitedVarianceInstance> VisitedInstances;

		// The instances written in each argument, by FVarianceFlow::Key, in the order they are written: the two types of an
		// argument are of one written type
		TArray<TArray<TUniquePtr<FVarianceSite>>> ArgumentSites;
	};
	using FVarianceSiteList = TArray<TUniquePtr<FVarianceSite>>;

	// The instances written in each member of the class that is digested that the walk of one member has come to, in the
	// order they are written in the member's type. An instance that is come to again, through the class as it is written or
	// as the other value type of a `var`, is the same one, with its flow types.
	TArray<FVarianceSiteList>* VarianceMemberSites = nullptr;

	// Those of the type the walk is in, and which is next
	FVarianceSiteList* VarianceSites = nullptr;
	int32 NextVarianceSite = 0;

	// The type variables of the methods of the class of the instance the walk is in, and of the function types on the way
	TArray<TQueryHandle<FType>> VarianceInstanceVariables;

	// What the walk of the members a class inherits has come to (CClass::ForAllDefinitions with one CVisitSet)
	struct FInheritedVarianceWalk
	{
		// As TryMarkOverriddenAndConstrainedDefinitionsVisited: the definitions visited and what they override, each as
		// its class's function has it
		TArray<TQueryHandle<FDefinition>> VisitedDefinitions;

		// The functions of the instances whose definitions are visited
		TArray<TQueryHandle<FDefinition>> WalkedClasses;

		// The classes with no type variable of the function in their arguments, and what they inherit
		TArray<TQueryHandle<FDefinition>> ClosedClasses;
	};

	// A type the walk has come to, with the polarity it came with: as the pointer and the polarity the legacy compiler keeps
	struct FVisitedVarianceType
	{
		TQueryHandle<FType> Type;
		ETypePolarity Polarity = ETypePolarity::Positive;

		bool operator==(const FVisitedVarianceType& Other) const { return Type == Other.Type && Polarity == Other.Polarity; }
	};

	// Whether Node, the body of a function that returns a type, has a call that is no `tuple`
	bool HasCallInTypeFunctionBody(const VerseInc::CAstNode& Node, const FTypeExpressionScope& Scope)
	{
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			const VerseInc::CExpressionBase* Callee = static_cast<const VerseInc::CExprInvocation&>(Node).GetCallee().Get();
			if (Callee == nullptr || GetTypeFormerCall(Context, Project, Scope, *Callee) != ETypeFormerCall::Tuple)
			{
				return true;
			}
		}
		bool bHas = false;
		Node.VisitChildrenLambda([this, &bHas, &Scope](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			bHas = bHas || HasCallInTypeFunctionBody(Child, Scope);
		});
		return bHas;
	}

	// The calls of the member GetVarianceClass is at that the walk follows (GetVarianceCall)
	TArray<const VerseInc::CAstNode*> VarianceCallNodes;

	// As Substitute, backwards: whether ActualType is CalleeType, a type of what a function returns as it is written, with
	// the types of Flows for the type variables of the function. Sets the types of Flows that it comes to: the negative one
	// at a negative position.
	static bool MatchVarianceCall(const TQueryHandle<FType>& CalleeType, const TQueryHandle<FType>& ActualType, bool bNegativePosition, TArray<FVarianceFlow>& Flows)
	{
		if (CalleeType.Identity.IsZero() || ActualType.Identity.IsZero())
		{
			return false;
		}
		const TQueryHandle<FType> Callee = GetNormalType(CalleeType);
		const TQueryHandle<FType> Actual = GetNormalType(ActualType);
		if (Callee.Get()->Kind == ETypeKind::Variable)
		{
			FVarianceFlow* Flow = Flows.FindByPredicate([&Callee](const FVarianceFlow& Candidate) { return TQueryHandle<FType>(Candidate.TypeVariable) == Callee; });
			if (Flow == nullptr)
			{
				return false;
			}
			TQueryHandle<FType>& FlowType = bNegativePosition ? Flow->NegativeType : Flow->PositiveType;
			if (FlowType.Identity.IsZero())
			{
				FlowType = ActualType;
				return true;
			}
			return GetNormalType(FlowType) == Actual;
		}
		if (Callee == Actual)
		{
			return true;
		}
		if (Callee.Get()->Kind != Actual.Get()->Kind)
		{
			return false;
		}
		switch (Callee.Get()->Kind)
		{
		case ETypeKind::Array:
			return MatchVarianceCall(static_cast<const FArrayType&>(*Callee.Get()).InnerType, static_cast<const FArrayType&>(*Actual.Get()).InnerType, bNegativePosition, Flows);
		case ETypeKind::Generator:
			return MatchVarianceCall(static_cast<const FGeneratorType&>(*Callee.Get()).InnerType, static_cast<const FGeneratorType&>(*Actual.Get()).InnerType, bNegativePosition, Flows);
		case ETypeKind::Map:
			return MatchVarianceCall(static_cast<const FMapType&>(*Callee.Get()).KeyType, static_cast<const FMapType&>(*Actual.Get()).KeyType, bNegativePosition, Flows)
				&& MatchVarianceCall(static_cast<const FMapType&>(*Callee.Get()).ValueType, static_cast<const FMapType&>(*Actual.Get()).ValueType, bNegativePosition, Flows);
		case ETypeKind::Option:
			return MatchVarianceCall(static_cast<const FOptionType&>(*Callee.Get()).ValueType, static_cast<const FOptionType&>(*Actual.Get()).ValueType, bNegativePosition, Flows);
		case ETypeKind::Tuple:
		{
			const TConstArrayView<TQueryHandle<FType>> CalleeElements = static_cast<const FTupleType&>(*Callee.Get()).Elements;
			const TConstArrayView<TQueryHandle<FType>> ActualElements = static_cast<const FTupleType&>(*Actual.Get()).Elements;
			if (CalleeElements.Num() != ActualElements.Num())
			{
				return false;
			}
			for (int32 ElementIndex = 0; ElementIndex < CalleeElements.Num(); ++ElementIndex)
			{
				if (!MatchVarianceCall(CalleeElements[ElementIndex], ActualElements[ElementIndex], bNegativePosition, Flows))
				{
					return false;
				}
			}
			return true;
		}
		case ETypeKind::Unknown:
		case ETypeKind::False:
		case ETypeKind::True:
		case ETypeKind::Void:
		case ETypeKind::Any:
		case ETypeKind::Comparable:
		case ETypeKind::Object:
		case ETypeKind::Logic:
		case ETypeKind::Int:
		case ETypeKind::Rational:
		case ETypeKind::Float:
		case ETypeKind::Char8:
		case ETypeKind::Char32:
		case ETypeKind::Path:
		case ETypeKind::Range:
		case ETypeKind::Enumeration:
		case ETypeKind::Persistable:
		case ETypeKind::TypeType:
		case ETypeKind::Class:
		case ETypeKind::Module:
		case ETypeKind::Pointer:
		case ETypeKind::Reference:
		case ETypeKind::Function:
		case ETypeKind::Variable:
		case ETypeKind::Named:
		case ETypeKind::Union:
		case ETypeKind::Alias:
		case ETypeKind::Slot:
		default:
			// TODO: the types a function can return that are not followed
			return false;
		}
	}

	// Whether Node, what a type of a member of the class of a parametric type is written as, is a call of a function that
	// returns a type that is no class, with one of Names under its arguments: the legacy compiler instantiates the function
	// with two flow types for each of its type variables, whose child is the argument, and the type is what the function
	// returns with those (Instantiate). NegativeType, PositiveType: the type as the queries have it, which has the arguments
	// where the flow types are. False where it is no such call, or one that is not handled.
	bool GetVarianceCall(const VerseInc::CExpressionBase& Node, const FTypeExpressionScope& Scope, const TArray<uLang::CUTF8String>& Names, const uLang::CUTF8String* OwnFunction,
		const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType, FVarianceCall& OutCall)
	{
		if (Node.GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
		{
			return false;
		}
		const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(Node);
		if (!Invocation.GetCallee().IsValid() || !NamesAnyOf(*Invocation.GetArgument(), Names) || HasCallOfTypeVariables(*Invocation.GetArgument(), Scope, Names, OwnFunction))
		{
			return false;
		}
		const FParametricTypeCall Call = GetParametricTypeCall(Context, Project, Scope, Invocation);
		if (!Call.bParametricType || Call.bWrongArgumentCount || Call.Function.IsNullOrEmpty() || !Call.OverloadsInProgress.IsEmpty())
		{
			return false;
		}
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Call.Function).Get();
		const FTypeType* ReturnType = Signature.Kind == EFunctionSignatureKind::HasSignature && !Signature.bParametricTypeScope
			? GetNormalType(Signature.PositiveType.Get()->ReturnType).Get()->As<FTypeType>() : nullptr;
		const VerseInc::CExpressionBase* FunctionNode = Call.Function.Get()->Node.Get();
		if (ReturnType == nullptr || FunctionNode == nullptr || FunctionNode->GetNodeType() != VerseInc::EAstNodeType::Definition)
		{
			return false;
		}
		const VerseInc::CExprDefinition& FunctionDefinition = static_cast<const VerseInc::CExprDefinition&>(*FunctionNode);
		if (!FunctionDefinition.Value() || HasCallInTypeFunctionBody(*FunctionDefinition.Value(), Scope))
		{
			// TODO: a function whose body has a call: what it returns has the flow types of that call in it
			return false;
		}
		FVarianceCall VarianceCall;
		for (const FFunctionParam& Param : Signature.Params)
		{
			const TQueryHandle<FTypeVariableType>& TypeVariable = Param.ImplicitParam;
			const FTypeType* Bound = TypeVariable.Identity.IsZero() ? nullptr : GetNormalType(TypeVariable.Get()->NegativeType).Get()->As<FTypeType>();
			if (Bound == nullptr || GetNormalType(Bound->NegativeType).Get()->Kind != ETypeKind::False || GetNormalType(Bound->PositiveType).Get()->Kind != ETypeKind::Any)
			{
				// TODO: a parameter with a bound that is not `type`: the flow types start from the bound
				// (FlowTypeVariableSubsitutions)
				return false;
			}
			const int32 Key = VarianceCall.Flows.Num();
			VarianceCall.Flows.Add(FVarianceFlow{TypeVariable, TQueryHandle<FType>(), TQueryHandle<FType>(), Key});

			// The argument does not flow into the two of the negative type variable
			VarianceCall.Flows.Add(FVarianceFlow{TypeVariable.Get()->NegativeTypeVariable, Bound->PositiveType, Bound->NegativeType, INDEX_NONE});
		}
		if (!MatchVarianceCall(ReturnType->NegativeType, NegativeType, true, VarianceCall.Flows) || !MatchVarianceCall(ReturnType->PositiveType, PositiveType, false, VarianceCall.Flows))
		{
			// TODO: what the function returns that is not followed
			return false;
		}
		VarianceCall.NegativeReturnType = ReturnType->NegativeType;
		VarianceCall.PositiveReturnType = ReturnType->PositiveType;
		OutCall = MoveTemp(VarianceCall);
		return true;
	}

	// What GenerateVarianceVersion walks of Class (DG:457-518), where the walk by the types the queries have is the legacy
	// compiler's walk by its pointers. False where it is not known to be.
	bool GetVarianceClass(const TQueryHandle<FDefinition>& Class, const TQueryHandle<FScope>& ClassScope, FVarianceClass& OutVariance)
	{
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Class).Get();
		const FTypeType* ReturnType = Signature.Kind == EFunctionSignatureKind::HasSignature && Signature.bParametricTypeScope
			? GetNormalType(Signature.PositiveType.Get()->ReturnType).Get()->As<FTypeType>() : nullptr;
		if (ReturnType == nullptr || GetNormalType(ReturnType->PositiveType).Get()->As<FClassType>() == nullptr)
		{
			// TODO: a function whose signature is not handled
			return false;
		}
		OutVariance.GenericClass = GetNormalType(ReturnType->PositiveType);
		const FClassType& GenericClassType = static_cast<const FClassType&>(*OutVariance.GenericClass.Get());
		OutVariance.NegativeGenericClass = Context.Execute(ClassTypeQuery, GenericClassType.Definition, true, FTypeVariableSubstitutionList{GenericClassType.TypeVariableSubstitutions});

		// As _EnclosingScope of a type variable: each the function made, of an explicit type parameter the two
		TArray<uLang::CUTF8String> VariableNames;
		AddTypeVariables(Signature, OutVariance.FunctionVariables, &VariableNames);

		// TODO: a function in a ring with other definitions: which of them the legacy compiler calls as written, whose class
		// then has the type variables of its own function in it, is by the order it comes to them
		const FTypeDependencies& Dependencies = *Context.Execute(TypeDependenciesQuery, Project, Class).Get();
		for (const TOffsetArray<TQueryHandle<FDefinition>>* Ring : {&Dependencies.Ring, &Dependencies.BodyRing, &Dependencies.RingOfBody, &Dependencies.BodiesOfRing, &Dependencies.BodiesOfValueRing,
			&Dependencies.BasesOfRing})
		{
			if (Ring->ContainsByPredicate([&Class](const TQueryHandle<FDefinition>& Other) { return Other != Class; }))
			{
				return false;
			}
		}

		// A super type with a type variable in its arguments. Any other has no type variable of the function in its members,
		// and the walk of a class is of the members it has itself, not of those it inherits (ForEachType).
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Class).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			return false;
		}
		OutVariance.bInheritsOfInstance = (!SuperTypes.SuperClass.Definition.Identity.IsZero() && MentionsTypeVariable(SuperTypes.SuperClass.PositiveType))
			|| SuperTypes.SuperInterfaces.ContainsByPredicate([](const FSuperType& SuperInterface) { return MentionsTypeVariable(SuperInterface.PositiveType); });

		// The function by its plain name, where the name means it alone from the class
		const uLang::CUTF8String& FunctionName = Class.Get()->Name;
		bool bFindsClassMember = false;
		const bool bOwnName = GetResolveDefinitionKindWithNoLink(Context, ClassScope, FunctionName, FQualifier::Unknown(), TQueryHandle<FDesugaredPackage>(), bFindsClassMember) == EIdentifierLookupKind::Scope
			&& !bFindsClassMember
			&& IsOnlyDefinition(Context.Execute(ResolveDefinitionQuery, ClassScope, FunctionName, FQualifier::Unknown(), TQueryHandle<FDesugaredPackage>()).Get()->Definitions, Class);

		// The scope the calls in the members are looked up from: that of the super types, of a struct, which has none, the same
		FFunctionState FunctionState;
		FTypeExpressionScope TypeScope;
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, *Class.Get(), ClassKind) != nullptr && ClassKind == EClassDefinitionKind::Struct)
		{
			if (!MakeParametricTypeState(Context, Project, Class, FunctionState))
			{
				return false;
			}
			TypeScope = FTypeExpressionScope{ClassScope.Get()->Parent, Class.Get()->Node};
			TypeScope.bSuperType = true;
			TypeScope = TypeScope.MakeFunctionScope(FunctionState);
		}
		else if (!GetSuperTypeScope(Context, Project, Class, FunctionState, TypeScope))
		{
			return false;
		}

		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Class).Get()->Members)
		{
			EDefinitionKind Kind = EDefinitionKind::Data;
			const VerseInc::CExpressionBase* Node = Member.bNotHandled ? nullptr : Member.Definition.Get()->Node.Get();
			if (Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition || !static_cast<const VerseInc::CExprDefinition&>(*Node).ValueDomain()
				|| !GetDefinitionKind(Context, *Member.Definition.Get(), Kind))
			{
				// TODO: a member that is not handled, and one with no type written, whose type the legacy compiler may have as
				// a flow type
				return false;
			}
			TArray<uLang::CUTF8String> Names = VariableNames;
			ListDefinedNames(*Node, Names);

			// The calls of functions that return a type that the walk follows: the whole type of a data member that is no
			// `var`, of a parameter, and the return type
			FVarianceCall MemberCall;
			TArray<FVarianceCall> ParamCalls;
			TArray<const VerseInc::CAstNode*> CallNodes;
			const uLang::CUTF8String* OwnFunction = bOwnName ? &FunctionName : nullptr;
			const VerseInc::CExpressionBase& MemberDomain = *static_cast<const VerseInc::CExprDefinition&>(*Node).ValueDomain();
			if (Kind == EDefinitionKind::Data && !Member.Definition.Get()->bVar)
			{
				const FDataDefinitionType& DataType = *Context.Execute(DataDefinitionTypeQuery, Project, Member.Definition).Get();
				if (DataType.Kind == EDataDefinitionTypeKind::HasType && GetVarianceCall(MemberDomain, TypeScope, Names, OwnFunction, DataType.NegativeType, DataType.PositiveType, MemberCall))
				{
					CallNodes.Add(&MemberDomain);
				}
			}
			else if (Kind == EDefinitionKind::Function)
			{
				const FFunctionSignature& MemberSignature = *Context.Execute(FunctionSignatureQuery, Project, Member.Definition).Get();
				if (MemberSignature.Kind == EFunctionSignatureKind::HasSignature)
				{
					ParamCalls.SetNum(MemberSignature.Params.Num());
					for (int32 ParamIndex = 0; ParamIndex < MemberSignature.Params.Num(); ++ParamIndex)
					{
						const FFunctionParam& Param = MemberSignature.Params[ParamIndex];
						const VerseInc::CExpressionBase* ParamNode = Param.Node.Get();
						if (ParamNode == nullptr || ParamNode->GetNodeType() != VerseInc::EAstNodeType::Definition || !static_cast<const VerseInc::CExprDefinition&>(*ParamNode).ValueDomain())
						{
							continue;
						}
						const VerseInc::CExpressionBase& ParamDomain = *static_cast<const VerseInc::CExprDefinition&>(*ParamNode).ValueDomain();
						if (GetVarianceCall(ParamDomain, TypeScope, Names, OwnFunction, Param.NegativeType, Param.PositiveType, ParamCalls[ParamIndex]))
						{
							CallNodes.Add(&ParamDomain);
						}
					}
					if (GetVarianceCall(MemberDomain, TypeScope, Names, OwnFunction, MemberSignature.NegativeType.Get()->ReturnType, MemberSignature.PositiveType.Get()->ReturnType, MemberCall))
					{
						CallNodes.Add(&MemberDomain);
					}
				}
			}
			{
				TGuardValue<TArray<const VerseInc::CAstNode*>> CallNodesGuard(VarianceCallNodes, CallNodes);
				if (HasCallOfTypeVariables(*Node, TypeScope, Names, OwnFunction))
				{
					// TODO: a call with a type variable in its arguments of a function that returns a type, where it is not the
					// whole type of a data member that is no `var`, of a parameter or the return type: the legacy compiler makes
					// a flow type for each type variable of the callee, and the walk visits those by their pointers
					return false;
				}
			}
			OutVariance.bHasMemberCall = OutVariance.bHasMemberCall || !CallNodes.IsEmpty();
			OutVariance.MemberCalls.Add(MoveTemp(MemberCall));
			OutVariance.MemberParamCalls.Add(MoveTemp(ParamCalls));
			if (Kind == EDefinitionKind::Data)
			{
				const FDataDefinitionType& DataType = *Context.Execute(DataDefinitionTypeQuery, Project, Member.Definition).Get();
				if (DataType.Kind != EDataDefinitionTypeKind::HasType || HasMemberDefinitionInValue(*Member.Definition.Get()))
				{
					// TODO: a type that is not handled, and a value with a definition that is a member of the class too
					return false;
				}
				OutVariance.MemberTypes.Add(DataType.PositiveType);
				OutVariance.NegativeMemberTypes.Add(DataType.NegativeType);
				OutVariance.MemberIsVar.Add(Member.Definition.Get()->bVar);
				OutVariance.Members.Add(Member.Definition);
			}
			else if (Kind == EDefinitionKind::Function)
			{
				const FFunctionSignature& MemberSignature = *Context.Execute(FunctionSignatureQuery, Project, Member.Definition).Get();
				if (MemberSignature.Kind != EFunctionSignatureKind::HasSignature)
				{
					// TODO: a signature that is not handled
					return false;
				}
				AddTypeVariables(MemberSignature, OutVariance.MethodVariables, nullptr);
				OutVariance.MemberTypes.Add(TQueryHandle<FType>(MemberSignature.PositiveType));
				OutVariance.NegativeMemberTypes.Add(TQueryHandle<FType>(MemberSignature.NegativeType));
				OutVariance.MemberIsVar.Add(false);
				OutVariance.Members.Add(Member.Definition);
			}
			else
			{
				return false;
			}
		}
		return true;
	}

	// As ForEachTypeRecursiveImpl of the type of member MemberIndex of the class that is digested, of its negative class
	// with bNegative. A type of the member that is written as a call of a function that returns a type is what the function
	// returns with the flow types of the call: as an instance, the call is the same one each time the walk comes to the
	// member. False if not handled.
	bool VisitVarianceMember(const FVarianceClass& Variance, int32 MemberIndex, bool bNegative, ETypePolarity Polarity, TArray<FVisitedVarianceType>& Visited,
		TFunctionRef<void(const TQueryHandle<FType>&, ETypePolarity)> F)
	{
		const auto IsCall = [](const FVarianceCall& Call) { return !Call.PositiveReturnType.Identity.IsZero(); };
		const FVarianceCall& MemberCall = Variance.MemberCalls[MemberIndex];
		const TArray<FVarianceCall>& ParamCalls = Variance.MemberParamCalls[MemberIndex];
		const TQueryHandle<FType>& MemberType = (bNegative ? Variance.NegativeMemberTypes : Variance.MemberTypes)[MemberIndex];
		if (!IsCall(MemberCall) && !ParamCalls.ContainsByPredicate(IsCall))
		{
			return VisitVarianceTypes(Variance, MemberType, Polarity, Visited, F);
		}
		if (VarianceSites == nullptr)
		{
			return false;
		}
		const auto VisitCall = [this, &Variance, &Visited, &F](const FVarianceCall& Call, bool bNegativeType, ETypePolarity CallPolarity)
		{
			if (NextVarianceSite == VarianceSites->Num())
			{
				VarianceSites->Add(MakeUnique<FVarianceSite>());
			}
			FVarianceSite& Site = *(*VarianceSites)[NextVarianceSite++];
			if (Site.ArgumentSites.Num() < Call.Flows.Num())
			{
				Site.ArgumentSites.SetNum(Call.Flows.Num());
			}
			TGuardValue<FVarianceSiteList*> SitesGuard(VarianceSites, nullptr);
			TGuardValue<TArray<TQueryHandle<FType>>> VariablesGuard(VarianceInstanceVariables, TArray<TQueryHandle<FType>>());
			return VisitInstanceVarianceTypes(Variance, Call.Flows, bNegativeType ? Call.NegativeReturnType : Call.PositiveReturnType, CallPolarity, Visited, Site, F);
		};
		const FFunctionType* FunctionType = MemberType.Identity.IsZero() ? nullptr : GetNormalType(MemberType).Get()->As<FFunctionType>();
		if (FunctionType == nullptr)
		{
			return VisitCall(MemberCall, bNegative, Polarity);
		}

		// As ForEachType of a function type: its parameters, then what it returns
		TArray<TQueryHandle<FType>> ParamTypes;
		if (ParamCalls.Num() == 1)
		{
			ParamTypes.Add(FunctionType->ParamsType);
		}
		else if (const FTupleType* ParamsTuple = GetNormalType(FunctionType->ParamsType).Get()->As<FTupleType>(); ParamsTuple != nullptr && ParamsTuple->Elements.Num() == ParamCalls.Num())
		{
			ParamTypes = ParamsTuple->Elements.ToArray();
		}
		else
		{
			return false;
		}
		for (int32 ParamIndex = 0; ParamIndex < ParamCalls.Num(); ++ParamIndex)
		{
			if (IsCall(ParamCalls[ParamIndex]) ? !VisitCall(ParamCalls[ParamIndex], !bNegative, FlipPolarity(Polarity))
				: !VisitVarianceTypes(Variance, ParamTypes[ParamIndex], FlipPolarity(Polarity), Visited, F))
			{
				return false;
			}
		}
		return IsCall(MemberCall) ? VisitCall(MemberCall, bNegative, Polarity) : VisitVarianceTypes(Variance, FunctionType->ReturnType, Polarity, Visited, F);
	}

	// As ForEachTypeRecursiveImpl and SemanticTypeUtils::ForEachType (LST:5115-5273) of a type of GetVarianceClass. False if not
	// handled.
	bool VisitVarianceTypes(const FVarianceClass& Variance, const TQueryHandle<FType>& Type, ETypePolarity Polarity, TArray<FVisitedVarianceType>& Visited,
		TFunctionRef<void(const TQueryHandle<FType>&, ETypePolarity)> F)
	{
		if (Type.Identity.IsZero())
		{
			// TODO: a type that is not handled
			return false;
		}
		// A type with an instance of a parametric class in it is an object of its own for each time it is written: the
		// instance is made with flow types of its own
		const bool bHasInstance = HasTypePart(Type, [&Variance](const TQueryHandle<FType>& Part)
		{
			const FClassType* ClassType = Part.Get()->As<FClassType>();
			return ClassType != nullptr && Part != Variance.GenericClass && Part != Variance.NegativeGenericClass
				&& ClassType->TypeVariableSubstitutions.ContainsByPredicate([](const FTypeVariableSubstitution& Substitution)
				{
					return MentionsTypeVariable(Substitution.NegativeType) || MentionsTypeVariable(Substitution.PositiveType);
				});
		});
		const FVisitedVarianceType Key{Type, Polarity};
		if (!bHasInstance)
		{
			if (Visited.Contains(Key))
			{
				return true;
			}
			Visited.Add(Key);
		}
		const TQueryHandle<FType> NormalTypeHandle = GetNormalType(Type);
		F(NormalTypeHandle, Polarity);
		return VisitVarianceTypeParts(Variance, NormalTypeHandle, Polarity, Visited, F);
	}

	// As SemanticTypeUtils::ForEachType (LST:5115-5255) of NormalTypeHandle, a normal type: what the walk goes on with
	bool VisitVarianceTypeParts(const FVarianceClass& Variance, const TQueryHandle<FType>& NormalTypeHandle, ETypePolarity Polarity, TArray<FVisitedVarianceType>& Visited,
		TFunctionRef<void(const TQueryHandle<FType>&, ETypePolarity)> F)
	{
		const auto Visit = [this, &Variance, &Visited, &F](const TQueryHandle<FType>& Part, ETypePolarity PartPolarity)
		{
			return VisitVarianceTypes(Variance, Part, PartPolarity, Visited, F);
		};
		const FType& NormalType = *NormalTypeHandle.Get();
		switch (NormalType.Kind)
		{
		case ETypeKind::Unknown:
		case ETypeKind::False:
		case ETypeKind::True:
		case ETypeKind::Void:
		case ETypeKind::Any:
		case ETypeKind::Comparable:
		case ETypeKind::Object:
		case ETypeKind::Logic:
		case ETypeKind::Int:
		case ETypeKind::Rational:
		case ETypeKind::Float:
		case ETypeKind::Char8:
		case ETypeKind::Char32:
		case ETypeKind::Path:
		case ETypeKind::Range:
		case ETypeKind::Enumeration:
		case ETypeKind::Persistable:
			return true;

		case ETypeKind::Function:
		{
			const FFunctionType& FunctionType = static_cast<const FFunctionType&>(NormalType);
			return Visit(FunctionType.ParamsType, FlipPolarity(Polarity)) && Visit(FunctionType.ReturnType, Polarity);
		}
		case ETypeKind::Variable:
		{
			const FTypeVariableType& TypeVariable = static_cast<const FTypeVariableType&>(NormalType);
			return Visit(TypeVariable.NegativeType, ETypePolarity::Negative) && Visit(TypeVariable.PositiveType, ETypePolarity::Positive);
		}
		case ETypeKind::TypeType:
		{
			const FTypeType& TypeType = static_cast<const FTypeType&>(NormalType);
			return Visit(TypeType.NegativeType, FlipPolarity(Polarity)) && Visit(TypeType.PositiveType, Polarity);
		}
		case ETypeKind::Class:
		{
			const FClassType& ClassType = static_cast<const FClassType&>(NormalType);
			if (NormalTypeHandle == Variance.GenericClass || NormalTypeHandle == Variance.NegativeGenericClass)
			{
				const TArray<TQueryHandle<FType>>& MemberTypes = NormalTypeHandle == Variance.GenericClass ? Variance.MemberTypes : Variance.NegativeMemberTypes;
				for (int32 MemberIndex = 0; MemberIndex < MemberTypes.Num(); ++MemberIndex)
				{
					TGuardValue<FVarianceSiteList*> SitesGuard(VarianceSites, VarianceMemberSites != nullptr ? &(*VarianceMemberSites)[MemberIndex] : nullptr);
					TGuardValue<int32> NextGuard(NextVarianceSite, 0);
					if (!VisitVarianceMember(Variance, MemberIndex, NormalTypeHandle != Variance.GenericClass, Polarity, Visited, F))
					{
						return false;
					}
				}
				return true;
			}

			// The members of a class with no type variable in its arguments have no type variable of the function in them:
			// the function is in no ring with another definition
			if (!ClassType.TypeVariableSubstitutions.ContainsByPredicate([](const FTypeVariableSubstitution& Substitution)
			{
				return MentionsTypeVariable(Substitution.NegativeType) || MentionsTypeVariable(Substitution.PositiveType);
			}))
			{
				return true;
			}
			return VisitWrittenInstanceMembers(Variance, ClassType, Polarity, Visited, F);
		}
		case ETypeKind::Module:
			// TODO: the definitions of a module
			return false;
		case ETypeKind::Array:
			return Visit(static_cast<const FArrayType&>(NormalType).InnerType, Polarity);
		case ETypeKind::Generator:
			return Visit(static_cast<const FGeneratorType&>(NormalType).InnerType, Polarity);
		case ETypeKind::Map:
			return Visit(static_cast<const FMapType&>(NormalType).KeyType, Polarity) && Visit(static_cast<const FMapType&>(NormalType).ValueType, Polarity);
		case ETypeKind::Pointer:
		{
			// The two value types are of one written type: an instance in the one is that of the other
			const int32 FirstSite = NextVarianceSite;
			if (!Visit(static_cast<const FPointerType&>(NormalType).NegativeValueType, FlipPolarity(Polarity)))
			{
				return false;
			}
			NextVarianceSite = FirstSite;
			return Visit(static_cast<const FPointerType&>(NormalType).PositiveValueType, Polarity);
		}
		case ETypeKind::Reference:
		{
			const int32 FirstSite = NextVarianceSite;
			if (!Visit(static_cast<const FReferenceType&>(NormalType).NegativeValueType, FlipPolarity(Polarity)))
			{
				return false;
			}
			NextVarianceSite = FirstSite;
			return Visit(static_cast<const FReferenceType&>(NormalType).PositiveValueType, Polarity);
		}
		case ETypeKind::Option:
			return Visit(static_cast<const FOptionType&>(NormalType).ValueType, Polarity);
		case ETypeKind::Tuple:
			for (const TQueryHandle<FType>& ElementType : static_cast<const FTupleType&>(NormalType).Elements)
			{
				if (!Visit(ElementType, Polarity))
				{
					return false;
				}
			}
			return true;
		case ETypeKind::Named:
			return Visit(static_cast<const FNamedType&>(NormalType).ValueType, Polarity);
		case ETypeKind::Union:
			// TODO: the payload types of the variants of an instance with a type variable in its arguments, as of a class. Those
			// of any other union have no type variable of the function in them.
			return !static_cast<const FUnionType&>(NormalType).TypeVariableSubstitutions.ContainsByPredicate([](const FTypeVariableSubstitution& Substitution)
			{
				return MentionsTypeVariable(Substitution.NegativeType) || MentionsTypeVariable(Substitution.PositiveType);
			});
		case ETypeKind::Alias:
		case ETypeKind::Slot:
		default:
			// No normal type is an alias, and no output of a query has a slot type
			checkNoEntry();
			return false;
		}
	}

	// As GetVarianceName (DG:591-614). False where the name is not known.
	bool GetVarianceName(const TQueryHandle<FScope>& ClassScope, const uLang::CUTF8String& BaseName, const FDigestVarianceName& Variance, uLang::CUTF8String& OutName)
	{
		const uLang::CUTF8String VarianceBaseName("%s%s", BaseName.AsCString(), Variance.Suffix.AsCString());
		OutName = uLang::CUTF8String("%s%s", VarianceBaseName.AsCString(), Variance.OriginSuffix.AsCString());
		for (uint32 I = 0;; ++I)
		{
			// As FindInstanceMember of what the class inherits and ResolveDefinition from its scope, which finds that too.
			// No override link is read: a name the class has members of is taken, whichever of them the links leave.
			bool bFindsClassMember = false;
			const EIdentifierLookupKind LookupKind = GetResolveDefinitionKindWithNoLink(Context, ClassScope, OutName, FQualifier::Unknown(), TQueryHandle<FDesugaredPackage>(), bFindsClassMember);
			if (bFindsClassMember)
			{
				OutName = uLang::CUTF8String("%s%u", VarianceBaseName.AsCString(), I);
				continue;
			}
			if (LookupKind != EIdentifierLookupKind::Scope)
			{
				// TODO: a name whose lookup from the class is not handled: the legacy compiler's may have a number
				return false;
			}
			if (Context.Execute(ResolveDefinitionQuery, ClassScope, OutName, FQualifier::Unknown(), TQueryHandle<FDesugaredPackage>()).Get()->Definitions.IsEmpty())
			{
				return true;
			}
			OutName = uLang::CUTF8String("%s%u", VarianceBaseName.AsCString(), I);
		}
	}

	// As the name of a variance member with its qualifier and `private` (DG:522-525, 565-568)
	FIdentifierRef GenerateVarianceIdentifier(const uLang::CUTF8String& Name, const uLang::CUTF8String& ClassPath)
	{
		FIdentifierRef Identifier = FIdentifierRef::New(Name.ToStringView(), NullWhence());
		Identifier->AppendChild(Vst::TNodeRef<Vst::PathLiteral>::New(ClassPath, NullWhence()));
		GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.PrivateClass), TOptional<uLang::CUTF8String>(), [&Identifier](bool) -> FNodeRef { return Identifier; });
		return Identifier;
	}

	// As GenerateVariance (DG:457-589): the type variables of the function in the types of the members the class has and
	// inherits, by polarity, as functions of the class that no code can name. Here of the members the class has itself; those
	// it inherits have none, or are not handled (GetVarianceClass).
	void GenerateVariance(const TQueryHandle<FDefinition>& Class, const FNodeRef& Parent)
	{
		const TQueryHandle<FScope> ClassScope = Context.Execute(ScopeQuery, MakeClassScopeKey(Class));

		// As GetScopePath('_', EPathMode::PackageRelativeWithRoot) of the class: from the module the package's root module is in
		const uLang::CUTF8String ClassPath("%s/%s", GetScopePath(Class.Get()->Scope).AsCString(), Class.Get()->Name.AsCString());
		const uLang::CUTF8String RootParentPath = GetParentModulePath(RootPath);
		const uLang::CUTF8String& RelativePath = RootParentPath.IsFilled() ? RootParentPath : RootPath;
		uLang::CUTF8StringBuilder BaseNameBuilder;
		for (const uLang::UTF8Char* Char = ClassPath.ToStringView()._Begin + RelativePath.ByteLen() + 1; Char < ClassPath.ToStringView()._End; ++Char)
		{
			BaseNameBuilder.Append(*Char == '/' ? '_' : *Char);
		}
		const uLang::CUTF8String BaseName = BaseNameBuilder.MoveToString();

		// The members as GenerateVarianceVersion makes them, of the members the class has itself and of those it inherits
		FVarianceClass VarianceClass;
		TArray<FNodeRef> Members;
		TArray<FNodeRef> InheritedMembers;
		bool bHandled = false;
		bool bInheritedHandled = true;
		{
			TGuardValue<const char*> NotHandledGuard(NotHandled, nullptr);
			bHandled = GetVarianceClass(Class, ClassScope, VarianceClass) && GenerateOriginalVariance(VarianceClass, ClassScope, ClassPath, BaseName, Members) && NotHandled == nullptr;
		}
		if (bHandled && VarianceClass.bInheritsOfInstance)
		{
			TGuardValue<const char*> NotHandledGuard(NotHandled, nullptr);
			bInheritedHandled = GenerateInheritedVariance(Class, VarianceClass, ClassScope, ClassPath, BaseName, InheritedMembers) && NotHandled == nullptr;
		}
		if (bHandled)
		{
			for (int32 Index = 0; !bInheritedHandled && Index < 2; ++Index)
			{
				uLang::CUTF8String VarianceName;
				GetVarianceName(ClassScope, BaseName, Words.VarianceNames[Index], VarianceName);
				AppendNotHandled(Parent, VarianceName.ToStringView(), "the variance members of a parametric class", true);
			}
			for (const FNodeRef& Member : bInheritedHandled ? InheritedMembers : TArray<FNodeRef>())
			{
				Parent->AppendChild(Member);
			}
			for (const FNodeRef& Member : Members)
			{
				Parent->AppendChild(Member);
			}
			return;
		}

		// The name each would have: the inherited version, then the original one, of each `_Variance` before `_VarVariance`
		for (const FDigestVarianceName& Variance : Words.VarianceNames)
		{
			uLang::CUTF8String VarianceName;
			GetVarianceName(ClassScope, BaseName, Variance, VarianceName);
			AppendNotHandled(Parent, VarianceName.ToStringView(), "the variance members of a parametric class", true);
		}
	}

	// As the visitor of GenerateVarianceVersion (DG:496-522) of NormalType, a normal type the walk of a member comes to with
	// TypePolarity. bIsVar: the member is a `var`.
	void AddVarianceVisit(const FVarianceClass& Variance, bool bIsVar, const TQueryHandle<FType>& NormalType, ETypePolarity TypePolarity, FVarianceTypes& Types)
	{
		if (const FFunctionType* FunctionType = NormalType.Get()->As<FFunctionType>())
		{
			// The type variables of a function type written in a member are of no function of the class
			for (const TQueryHandle<FTypeVariableType>& Variable : FunctionType->TypeVariables)
			{
				if (!Variance.FunctionVariables.Contains(TQueryHandle<FType>(Variable)))
				{
					AddTypeVariables(Variable, Types.OtherVariables, nullptr);
				}
			}
			return;
		}
		if (NormalType.Get()->Kind != ETypeKind::Variable)
		{
			return;
		}

		// As _EnclosingScope of the type variable
		if (!Variance.FunctionVariables.Contains(NormalType))
		{
			Types.bUnknownVariable = Types.bUnknownVariable || !Types.OtherVariables.Contains(NormalType);
			return;
		}
		if (bIsVar)
		{
			// A var has both negative and positive uses: only the positive one is recorded
			if (TypePolarity == ETypePolarity::Positive)
			{
				Types.VarTypes.Add(NormalType);
			}
		}
		else if (TypePolarity == ETypePolarity::Negative)
		{
			Types.NegativeTypes.Add(NormalType);
		}
		else
		{
			Types.PositiveTypes.Add(NormalType);
		}
	}

	// As GenerateVarianceVersion with EMemberOrigin::Original (DG:457-577), into OutMembers. False if not handled.
	bool GenerateOriginalVariance(const FVarianceClass& Variance, const TQueryHandle<FScope>& ClassScope, const uLang::CUTF8String& ClassPath, const uLang::CUTF8String& BaseName,
		TArray<FNodeRef>& OutMembers)
	{
		FVarianceTypes Types;
		Types.OtherVariables = Variance.MethodVariables;
		for (int32 MemberIndex = 0; MemberIndex < Variance.MemberTypes.Num(); ++MemberIndex)
		{
			const bool bIsVar = Variance.MemberIsVar[MemberIndex];
			TArray<FVisitedVarianceType> Visited;
			TArray<FVarianceSiteList> MemberSites;
			MemberSites.SetNum(Variance.MemberTypes.Num());
			TGuardValue<TArray<FVarianceSiteList>*> MemberSitesGuard(VarianceMemberSites, &MemberSites);
			TGuardValue<FVarianceSiteList*> SitesGuard(VarianceSites, &MemberSites[MemberIndex]);
			TGuardValue<int32> NextGuard(NextVarianceSite, 0);
			const bool bVisited = VisitVarianceMember(Variance, MemberIndex, false, ETypePolarity::Positive, Visited,
				[this, &Variance, &Types, bIsVar](const TQueryHandle<FType>& NormalType, ETypePolarity TypePolarity)
				{
					AddVarianceVisit(Variance, bIsVar, NormalType, TypePolarity, Types);
				});
			if (!bVisited || Types.bUnknownVariable)
			{
				// TODO: a type variable whose function is not known
				return false;
			}
		}
		return AppendVarianceMembers(ClassScope, ClassPath, BaseName, 2, Types, OutMembers);
	}

	// The flow types of Instance, an instance that is written in the class that is digested: two for each type variable of
	// its function
	static TArray<FVarianceFlow> GetVarianceFlows(const FClassType& Instance)
	{
		TArray<FVarianceFlow> Flows;
		for (const FTypeVariableSubstitution& Substitution : Instance.TypeVariableSubstitutions)
		{
			Flows.Add(FVarianceFlow{Substitution.TypeVariable, Substitution.NegativeType, Substitution.PositiveType, Flows.Num()});
		}
		return Flows;
	}

	// The flow types of Inner, an instance that is written in the class of an instance with Flows, in a member or as a super
	// type: Substitute makes it with the flow types of that instance where its argument is the type variable. False if not
	// handled.
	static bool GetInnerVarianceFlows(const FClassType& Inner, TConstArrayView<FVarianceFlow> Flows, TArray<FVarianceFlow>& OutFlows)
	{
		const auto FindFlow = [&Flows](const TQueryHandle<FType>& Argument) -> const FVarianceFlow*
		{
			const TQueryHandle<FType> NormalArgument = GetNormalType(Argument);
			return Flows.FindByPredicate([&NormalArgument](const FVarianceFlow& Flow)
			{
				TArray<TQueryHandle<FType>> Variables;
				AddTypeVariables(Flow.TypeVariable, Variables, nullptr);
				return Variables.Contains(NormalArgument);
			});
		};
		for (const FTypeVariableSubstitution& Substitution : Inner.TypeVariableSubstitutions)
		{
			if (!MentionsTypeVariable(Substitution.NegativeType) && !MentionsTypeVariable(Substitution.PositiveType))
			{
				OutFlows.Add(FVarianceFlow{Substitution.TypeVariable, Substitution.NegativeType, Substitution.PositiveType, INDEX_NONE});
				continue;
			}
			const FVarianceFlow* Flow = FindFlow(Substitution.PositiveType);
			if (Flow == nullptr || Flow != FindFlow(Substitution.NegativeType))
			{
				// TODO: an argument that is made of a type variable, and a type variable that is not of the function
				return false;
			}
			OutFlows.Add(FVarianceFlow{Substitution.TypeVariable, Flow->NegativeType, Flow->PositiveType, Flow->Key});
		}
		return true;
	}

	// As ForEachType (LST:5170-5188) of an instance of Function, the function of a parametric class, with Flows: its
	// definitions, which are those of the class of the function with the types the instance gives them, of the negative class
	// with their negative types. False if not handled.
	bool VisitInstanceMembers(const FVarianceClass& Variance, const TQueryHandle<FDefinition>& Function, bool bNegative, TConstArrayView<FVarianceFlow> Flows, ETypePolarity Polarity,
		TArray<FVisitedVarianceType>& Visited, FVarianceSite& Site, TFunctionRef<void(const TQueryHandle<FType>&, ETypePolarity)> F)
	{
		// An instance the walk is in or has been in with this polarity gives nothing new: the class of an instance as it is
		// written in its own members is the instance, and each flow type is come to once
		FVisitedVarianceInstance VisitedInstance{Function, bNegative, Polarity};
		for (const FVarianceFlow& Flow : Flows)
		{
			VisitedInstance.FlowKeys.Add(Flow.Key);
		}
		if (Site.VisitedInstances.Contains(VisitedInstance))
		{
			return true;
		}
		Site.VisitedInstances.Add(MoveTemp(VisitedInstance));

		// The class as its function is written: its members in the order they are made, where the walk of them is known
		FVarianceClass Base;
		if (!GetVarianceClass(Function, Context.Execute(ScopeQuery, MakeClassScopeKey(Function)), Base) || Base.bHasMemberCall)
		{
			// TODO: a member of the class that is written as a call of a function that returns a type: what Substitute makes
			// of the flow types of that call
			return false;
		}
		TGuardValue<TArray<TQueryHandle<FType>>> VariablesGuard(VarianceInstanceVariables, Base.MethodVariables);
		for (const TQueryHandle<FType>& MemberType : bNegative ? Base.NegativeMemberTypes : Base.MemberTypes)
		{
			if (!VisitInstanceVarianceTypes(Variance, Flows, MemberType, Polarity, Visited, Site, F))
			{
				return false;
			}
		}
		return true;
	}

	// As ForEachTypeRecursiveImpl (LST:5115-5273) of Type, a type of a member of the class of the function of an instance as
	// the function is written, where the member of the instance is walked: its type has, for each type variable of that
	// function, the flow type the instance was made with for the polarity (Substitute), whose normal type is the argument.
	// The flow types of one written instance are two objects for each type variable, so each is come to once in a member; any
	// other type with one in it is an object of its own, and what is under it is come to again with nothing new.
	// Flows: of the type variables of that function. Site: the instance written in the class that is digested that those
	// are the flow types of. False if not handled.
	bool VisitInstanceVarianceTypes(const FVarianceClass& Variance, TConstArrayView<FVarianceFlow> Flows, const TQueryHandle<FType>& Type, ETypePolarity Polarity, TArray<FVisitedVarianceType>& Visited,
		FVarianceSite& Site, TFunctionRef<void(const TQueryHandle<FType>&, ETypePolarity)> F)
	{
		if (Type.Identity.IsZero())
		{
			return false;
		}
		const auto Visit = [this, &Variance, &Flows, &Visited, &Site, &F](const TQueryHandle<FType>& Part, ETypePolarity PartPolarity)
		{
			return VisitInstanceVarianceTypes(Variance, Flows, Part, PartPolarity, Visited, Site, F);
		};
		const auto HasTypeVariable = [](const FTypeVariableSubstitution& Substitution)
		{
			return MentionsTypeVariable(Substitution.NegativeType) || MentionsTypeVariable(Substitution.PositiveType);
		};
		const TQueryHandle<FType> NormalTypeHandle = GetNormalType(Type);
		const FType& NormalType = *NormalTypeHandle.Get();
		switch (NormalType.Kind)
		{
		case ETypeKind::Unknown:
		case ETypeKind::False:
		case ETypeKind::True:
		case ETypeKind::Void:
		case ETypeKind::Any:
		case ETypeKind::Comparable:
		case ETypeKind::Object:
		case ETypeKind::Logic:
		case ETypeKind::Int:
		case ETypeKind::Rational:
		case ETypeKind::Float:
		case ETypeKind::Char8:
		case ETypeKind::Char32:
		case ETypeKind::Path:
		case ETypeKind::Range:
		case ETypeKind::Enumeration:
		case ETypeKind::Persistable:
			return true;

		case ETypeKind::Function:
		{
			// The type variables of the function itself, which the instance has as they are
			const FFunctionType& FunctionType = static_cast<const FFunctionType&>(NormalType);
			const int32 NumVariables = VarianceInstanceVariables.Num();
			for (const TQueryHandle<FTypeVariableType>& Variable : FunctionType.TypeVariables)
			{
				AddTypeVariables(Variable, VarianceInstanceVariables, nullptr);
			}
			const bool bVisited = Visit(FunctionType.ParamsType, FlipPolarity(Polarity)) && Visit(FunctionType.ReturnType, Polarity);
			VarianceInstanceVariables.SetNum(NumVariables);
			return bVisited;
		}
		case ETypeKind::Variable:
		{
			const FVarianceFlow* Flow = Flows.FindByPredicate([&NormalTypeHandle](const FVarianceFlow& Candidate)
			{
				return TQueryHandle<FType>(Candidate.TypeVariable) == NormalTypeHandle;
			});
			if (Flow == nullptr)
			{
				if (!VarianceInstanceVariables.Contains(NormalTypeHandle))
				{
					// TODO: a type variable that is of neither the function of the instance nor a method of its class
					return false;
				}

				// A type variable of a method: Substitute leaves it as the class of the function has it (LST:936-949), with
				// its bounds, so neither it nor anything under it is of the function that is digested
				return true;
			}
			if (Flow->Key == INDEX_NONE)
			{
				// Nothing under the argument is a type variable
				return true;
			}
			const TPair<int32, ETypePolarity> Key(Flow->Key, Polarity);
			if (!Site.ArgumentSites.IsValidIndex(Flow->Key))
			{
				return false;
			}
			if (Site.VisitedFlowTypes.Contains(Key))
			{
				return true;
			}
			Site.VisitedFlowTypes.Add(Key);

			// The flow type: its normal type is that of the argument, and what is under it is under the argument
			if ((Polarity == ETypePolarity::Negative ? Flow->NegativeType : Flow->PositiveType).Identity.IsZero())
			{
				// TODO: a flow type of a call whose argument the type of the member does not have
				return false;
			}
			const TQueryHandle<FType> Argument = GetNormalType(Polarity == ETypePolarity::Negative ? Flow->NegativeType : Flow->PositiveType);
			F(Argument, Polarity);
			TGuardValue<FVarianceSiteList*> SitesGuard(VarianceSites, &Site.ArgumentSites[Flow->Key]);
			TGuardValue<int32> NextGuard(NextVarianceSite, 0);
			return VisitVarianceTypeParts(Variance, Argument, Polarity, Visited, F);
		}
		case ETypeKind::TypeType:
		{
			const FTypeType& TypeType = static_cast<const FTypeType&>(NormalType);
			return Visit(TypeType.NegativeType, FlipPolarity(Polarity)) && Visit(TypeType.PositiveType, Polarity);
		}
		case ETypeKind::Class:
		{
			// An instance with a type variable of the function in its arguments, which Substitute makes an instance of with
			// the flow types of this one. Any other class is as in VisitVarianceTypes.
			const FClassType& Inner = static_cast<const FClassType&>(NormalType);
			if (!Inner.TypeVariableSubstitutions.ContainsByPredicate(HasTypeVariable))
			{
				return true;
			}
			TArray<FVarianceFlow> InnerFlows;
			if (Inner.Definition.Declaration.IsNullOrEmpty() || Inner.Definition.ClassName.IsEmpty() || !GetInnerVarianceFlows(Inner, Flows, InnerFlows))
			{
				return false;
			}
			return VisitInstanceMembers(Variance, Inner.Definition.Declaration, Inner.bNegative, InnerFlows, Polarity, Visited, Site, F);
		}
		case ETypeKind::Module:
			return false;
		case ETypeKind::Array:
			return Visit(static_cast<const FArrayType&>(NormalType).InnerType, Polarity);
		case ETypeKind::Generator:
			return Visit(static_cast<const FGeneratorType&>(NormalType).InnerType, Polarity);
		case ETypeKind::Map:
			return Visit(static_cast<const FMapType&>(NormalType).KeyType, Polarity) && Visit(static_cast<const FMapType&>(NormalType).ValueType, Polarity);
		case ETypeKind::Pointer:
			return Visit(static_cast<const FPointerType&>(NormalType).NegativeValueType, FlipPolarity(Polarity))
				&& Visit(static_cast<const FPointerType&>(NormalType).PositiveValueType, Polarity);
		case ETypeKind::Reference:
			return Visit(static_cast<const FReferenceType&>(NormalType).NegativeValueType, FlipPolarity(Polarity))
				&& Visit(static_cast<const FReferenceType&>(NormalType).PositiveValueType, Polarity);
		case ETypeKind::Option:
			return Visit(static_cast<const FOptionType&>(NormalType).ValueType, Polarity);
		case ETypeKind::Tuple:
			for (const TQueryHandle<FType>& ElementType : static_cast<const FTupleType&>(NormalType).Elements)
			{
				if (!Visit(ElementType, Polarity))
				{
					return false;
				}
			}
			return true;
		case ETypeKind::Named:
			return Visit(static_cast<const FNamedType&>(NormalType).ValueType, Polarity);
		case ETypeKind::Union:
			return !static_cast<const FUnionType&>(NormalType).TypeVariableSubstitutions.ContainsByPredicate(HasTypeVariable);
		case ETypeKind::Alias:
		case ETypeKind::Slot:
		default:
			checkNoEntry();
			return false;
		}
	}

	// As ForEachType of Instance (LST:5170-5188), an instance of a parametric class with a type variable in its arguments
	// that is written in a member of the class that is digested, or in an argument of such an instance. Each time it is
	// written the instance is one of its own, with its negative class. False if not handled.
	bool VisitWrittenInstanceMembers(const FVarianceClass& Variance, const FClassType& Instance, ETypePolarity Polarity, TArray<FVisitedVarianceType>& Visited,
		TFunctionRef<void(const TQueryHandle<FType>&, ETypePolarity)> F)
	{
		if (VarianceSites == nullptr || Instance.Definition.Declaration.IsNullOrEmpty() || Instance.Definition.ClassName.IsEmpty())
		{
			return false;
		}
		const auto HasFunctionVariables = [](const TQueryHandle<FType>& Argument)
		{
			return HasTypePart(Argument, [](const TQueryHandle<FType>& Part)
			{
				const FFunctionType* FunctionType = Part.Get()->As<FFunctionType>();
				return FunctionType != nullptr && !FunctionType->TypeVariables.IsEmpty();
			});
		};
		for (const FTypeVariableSubstitution& Substitution : Instance.TypeVariableSubstitutions)
		{
			if (HasFunctionVariables(Substitution.NegativeType) || HasFunctionVariables(Substitution.PositiveType))
			{
				// TODO: an argument with a function type that has type variables of its own
				return false;
			}
		}

		// The instance as it is written here: the one the walk came to before, or a new one
		if (NextVarianceSite == VarianceSites->Num())
		{
			VarianceSites->Add(MakeUnique<FVarianceSite>());
		}
		FVarianceSite& Site = *(*VarianceSites)[NextVarianceSite++];
		if (Site.ArgumentSites.Num() < Instance.TypeVariableSubstitutions.Num())
		{
			Site.ArgumentSites.SetNum(Instance.TypeVariableSubstitutions.Num());
		}
		TGuardValue<FVarianceSiteList*> SitesGuard(VarianceSites, nullptr);
		return VisitInstanceMembers(Variance, Instance.Definition.Declaration, Instance.bNegative, GetVarianceFlows(Instance), Polarity, Visited, Site, F);
	}

	// As GenerateVarianceVersion with EMemberOrigin::Inherited (DG:457-577), into OutMembers: of the definitions of what the
	// class inherits. The arguments of the super types are types of the class that is digested, as its members have them
	// (VisitVarianceTypes). False if not handled.
	bool GenerateInheritedVariance(const TQueryHandle<FDefinition>& Class, const FVarianceClass& Variance, const TQueryHandle<FScope>& ClassScope, const uLang::CUTF8String& ClassPath,
		const uLang::CUTF8String& BaseName, TArray<FNodeRef>& OutMembers)
	{
		FVarianceTypes Types;
		FInheritedVarianceWalk Walk;
		return VisitInheritedVarianceMembers(Variance, Class, nullptr, Walk, Types) && AppendVarianceMembers(ClassScope, ClassPath, BaseName, 0, Types, OutMembers);
	}

	// As CClass::ForAllDefinitions with EMemberOrigin::InheritedOrOriginal (LSC:645-666) of the super class and then of the
	// super interfaces of Class, with the visitor of GenerateVarianceVersion: the definitions each has itself that are not
	// visited, then those of its super types. Flows: null of the class that is digested, whose super types are written
	// instances, and else of the instance of Class that is walked. False if not handled.
	bool VisitInheritedVarianceMembers(const FVarianceClass& Variance, const TQueryHandle<FDefinition>& Class, const TArray<FVarianceFlow>* Flows, FInheritedVarianceWalk& Walk, FVarianceTypes& Types)
	{
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Class).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			return false;
		}
		TArray<const FSuperType*> Supers;
		if (!SuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			Supers.Add(&SuperTypes.SuperClass);
		}
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			Supers.Add(&SuperInterface);
		}

		for (const FSuperType* Super : Supers)
		{
			// The flow types of the super type: of one that is written in the class that is digested its own, and else those
			// of the instance it is a super type of
			TArray<FVarianceFlow> SuperFlows;
			if (MentionsTypeVariable(Super->PositiveType))
			{
				const TQueryHandle<FType> InstanceHandle = GetNormalType(Super->PositiveType);
				const FClassType* Instance = InstanceHandle.Get()->As<FClassType>();
				if (Instance == nullptr)
				{
					return false;
				}
				if (Flows == nullptr)
				{
					SuperFlows = GetVarianceFlows(*Instance);
				}
				else if (!GetInnerVarianceFlows(*Instance, *Flows, SuperFlows))
				{
					return false;
				}
			}
			if (!SuperFlows.ContainsByPredicate([](const FVarianceFlow& Flow) { return Flow.Key != INDEX_NONE; }))
			{
				// Nothing it gives the class has a type variable of the function. What its definitions override is visited.
				const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Super->Definition).Get();
				if (Closure.bNotHandled || Closure.bCyclic)
				{
					return false;
				}
				for (const FClassAtVersion& Inherited : Closure.OriginalAndInherited)
				{
					Walk.ClosedClasses.AddUnique(Inherited.Class);
				}
				continue;
			}
			if (Walk.ClosedClasses.Contains(Super->Definition))
			{
				// TODO: an instance of a class that a super type before it with no type variable inherits from too: which of
				// its definitions that one overrides
				return false;
			}
			if (Walk.WalkedClasses.Contains(Super->Definition))
			{
				// Its definitions are visited, and so are those of what it inherits
				continue;
			}
			Walk.WalkedClasses.Add(Super->Definition);

			// The class of the instance as its function is written: its members in the order they are made, where the walk of
			// them is known (GetVarianceClass)
			FVarianceClass Base;
			if (!GetVarianceClass(Super->Definition, Context.Execute(ScopeQuery, MakeClassScopeKey(Super->Definition)), Base) || Base.bHasMemberCall)
			{
				// TODO: a member that is written as a call of a function that returns a type, as in VisitInstanceMembers
				return false;
			}
			bool bVisited = true;
			TGuardValue<TArray<TQueryHandle<FType>>> VariablesGuard(VarianceInstanceVariables, Base.MethodVariables);
			for (int32 MemberIndex = 0; bVisited && MemberIndex < Base.MemberTypes.Num(); ++MemberIndex)
			{
				// As TryMarkOverriddenAndConstrainedDefinitionsVisited
				if (Walk.VisitedDefinitions.Contains(Base.Members[MemberIndex]))
				{
					continue;
				}
				for (TQueryHandle<FDefinition> Overridden = Base.Members[MemberIndex]; bVisited && !Overridden.IsNullOrEmpty();)
				{
					Walk.VisitedDefinitions.AddUnique(Overridden);
					TQueryHandle<FDefinition> Next;
					switch (GetOverrideCandidate(Context, Project, Overridden, Next))
					{
					case EOverrideCandidateKind::None:
					case EOverrideCandidateKind::Overrides:
						break;
					case EOverrideCandidateKind::NeedsTypes:
					case EOverrideCandidateKind::InheritedNeedsTypes:
					case EOverrideCandidateKind::NotHandled:
					default:
						// TODO: what the definition overrides, where the types say it
						bVisited = false;
						break;
					}
					Overridden = Next;
				}
				if (!bVisited)
				{
					break;
				}

				const bool bIsVar = Base.MemberIsVar[MemberIndex];
				TArray<FVisitedVarianceType> Visited;
				TArray<FVarianceSiteList> MemberSites;
				MemberSites.SetNum(Variance.MemberTypes.Num());
				TGuardValue<TArray<FVarianceSiteList>*> MemberSitesGuard(VarianceMemberSites, &MemberSites);
				TGuardValue<FVarianceSiteList*> SitesGuard(VarianceSites, nullptr);
				FVarianceSite Site;
				for (const FVarianceFlow& Flow : SuperFlows)
				{
					Site.ArgumentSites.SetNum(FMath::Max(Site.ArgumentSites.Num(), Flow.Key + 1));
				}
				bVisited = VisitInstanceVarianceTypes(Variance, SuperFlows, Base.MemberTypes[MemberIndex], ETypePolarity::Positive, Visited, Site,
					[this, &Variance, &Types, bIsVar](const TQueryHandle<FType>& NormalType, ETypePolarity TypePolarity)
					{
						AddVarianceVisit(Variance, bIsVar, NormalType, TypePolarity, Types);
					}) && !Types.bUnknownVariable;
			}
			if (!bVisited || !VisitInheritedVarianceMembers(Variance, Super->Definition, &SuperFlows, Walk, Types))
			{
				return false;
			}
		}
		return true;
	}

	// As the end of GenerateVarianceVersion (DG:525-577): the members of Types, with the names Words.VarianceNames has from
	// FirstName, the two of the inherited version at 0 and of the original one at 2. False if not handled.
	bool AppendVarianceMembers(const TQueryHandle<FScope>& ClassScope, const uLang::CUTF8String& ClassPath, const uLang::CUTF8String& BaseName, int32 FirstName, FVarianceTypes& Types,
		TArray<FNodeRef>& OutMembers)
	{
		if (!Types.NegativeTypes.IsEmpty() || !Types.PositiveTypes.IsEmpty())
		{
			uLang::CUTF8String VarianceName;
			if (!GetVarianceName(ClassScope, BaseName, Words.VarianceNames[FirstName], VarianceName))
			{
				return false;
			}
			const int32 NumPositiveTypes = Types.PositiveTypes.Num();
			const TQueryHandle<FType> PositiveTupleType = Context.Execute(TupleTypeQuery, FTypeList{MoveTemp(Types.PositiveTypes)}, NumPositiveTypes);
			FIdentifierRef Identifier = GenerateVarianceIdentifier(VarianceName, ClassPath);
			Vst::TNodeRef<Vst::PrePostCall> Call = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
			Identifier->SetTag(Vst::PrePostCall::Op::Expression);
			Call->AppendChild(Identifier);
			Call->AppendChild(GenerateForParamTypeList(Types.NegativeTypes));
			Vst::TNodeRef<Vst::TypeSpec> TypeSpec = Vst::TNodeRef<Vst::TypeSpec>::New(NullWhence(), Call, GenerateForType(PositiveTupleType));
			Vst::TNodeRef<Vst::Definition> Definition = Vst::TNodeRef<Vst::Definition>::New(NullWhence(), TypeSpec, GenerateExternalMacro());
			Definition->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);

			// The inherited version is of the upload version that takes the inherited fields into the subtyping (DG:544-558)
			if (FirstName == 0)
			{
				FIdentifierRef AvailableIdentifier = GenerateUseOfDefinition(FindLookupDefinition(Table, Table.AvailableClass));
				Vst::TNodeRef<Vst::Definition> MinUploadedAtFNVersion = Vst::TNodeRef<Vst::Definition>::New(NullWhence(),
					FIdentifierRef::New(Words.MinUploadedAtFNVersion.ToStringView(), NullWhence()),
					Vst::TNodeRef<Vst::IntLiteral>::New(uLang::CUTF8String("%u", Words.InheritedVarianceVersion), NullWhence()));
				Vst::TNodeRef<Vst::Clause> AvailableMacroClause = Vst::TNodeRef<Vst::Clause>::New(MinUploadedAtFNVersion.As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
				Vst::TNodeRef<Vst::Macro> AvailableMacro = Vst::TNodeRef<Vst::Macro>::New(NullWhence(), AvailableIdentifier, Vst::ClauseArray{AvailableMacroClause});
				AvailableMacro->SetNewLineAfter(true);
				Definition->AppendAux(Vst::TNodeRef<Vst::Clause>::New(AvailableMacro.As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::IsAppendAttributeHolder));
			}
			OutMembers.Add(Definition);
		}
		if (!Types.VarTypes.IsEmpty())
		{
			uLang::CUTF8String VarianceName;
			if (!GetVarianceName(ClassScope, BaseName, Words.VarianceNames[FirstName + 1], VarianceName))
			{
				return false;
			}
			const int32 NumVarTypes = Types.VarTypes.Num();
			const TQueryHandle<FType> VarType = Context.Execute(OptionTypeQuery, TQueryHandle<FType>(Context.Execute(TupleTypeQuery, FTypeList{MoveTemp(Types.VarTypes)}, NumVarTypes)));
			FIdentifierRef Identifier = GenerateVarianceIdentifier(VarianceName, ClassPath);
			Vst::TNodeRef<Vst::Mutation> Mutation = Vst::TNodeRef<Vst::Mutation>::New(NullWhence(), Identifier, Vst::Mutation::EKeyword::Var, false);
			Vst::TNodeRef<Vst::TypeSpec> TypeSpec = Vst::TNodeRef<Vst::TypeSpec>::New(NullWhence(), Mutation, GenerateForType(VarType));
			Vst::TNodeRef<Vst::Definition> Definition = Vst::TNodeRef<Vst::Definition>::New(NullWhence(), TypeSpec, GenerateExternalMacro());
			Definition->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
			OutMembers.Add(Definition);
		}
		return true;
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
		GenerateForAttributesGeneric(Enumeration, Context.Execute(DefinitionAttributesQuery, Project, Enumeration).Get()->MacroAttributes, nullptr, [&EnumIdentifierVst](bool) -> FNodeRef { return EnumIdentifierVst; });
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

	// As GenerateForUnionVariant (DG:777-805)
	FNodePtr GenerateForUnionVariant(const TQueryHandle<FDefinition>& Variant)
	{
		if (!ShouldGenerate(Variant, true))
		{
			return FNodePtr();
		}

		const FIdentifierRef NameNode = GenerateDefinitionIdentifier(Variant);
		const FUnionVariantType& VariantType = *Context.Execute(UnionVariantTypeQuery, Project, Variant).Get();
		if (VariantType.Kind != EUnionVariantTypeKind::HasType)
		{
			// TODO: a variant whose payload type is not handled (UnionVariantTypeQuery)
			SetNotHandled("the payload type of a union variant");
			return FNodePtr();
		}
		Vst::TNodeRef<Vst::TypeSpec> TypeSpecNode = Vst::TNodeRef<Vst::TypeSpec>::New(
			NullWhence(),
			NameNode,
			GenerateForType(VariantType.PositivePayloadType));
		TypeSpecNode->SetNewLineAfter(true);
		GenerateForAttributes(Variant, Variant, NameNode, TypeSpecNode);
		return TypeSpecNode;
	}

	// As GenerateMacroForUnion (DG:734-753). Union is the function's of a parametric type.
	Vst::TNodeRef<Vst::Macro> GenerateMacroForUnion(const TQueryHandle<FDefinition>& Union)
	{
		Vst::TNodeRef<Vst::Clause> InnerClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::HasSemicolonOrNewline);
		InnerClause->SetNewLineAfter(true);
		GenerateForTypeScope(Union, Context.Execute(ScopeQuery, MakeUnionScopeKey(Union)), InnerClause);
		SetLastChildNewLinesAfter(*InnerClause);
		FIdentifierRef UnionIdentifierVst = GenerateUseOfIntrinsic(Words.Union);
		GenerateForAttributesGeneric(Union, Context.Execute(DefinitionAttributesQuery, Project, Union).Get()->MacroAttributes, nullptr, [&UnionIdentifierVst](bool) -> FNodeRef { return UnionIdentifierVst; });
		return Vst::TNodeRef<Vst::Macro>::New(
			NullWhence(),
			UnionIdentifierVst,
			Vst::ClauseArray{InnerClause});
	}

	// As GenerateForUnion (DG:755-775)
	FNodePtr GenerateForUnion(const TQueryHandle<FDefinition>& Union)
	{
		if (!ShouldGenerate(Union, true))
		{
			return FNodePtr();
		}

		FIdentifierRef Name = GenerateDefinitionIdentifier(Union);
		Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(
			NullWhence(),
			Name,
			GenerateMacroForUnion(Union));
		DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
		GenerateForAttributes(Union, Union, Name, DefinitionVst);
		return DefinitionVst;
	}

	// As GenerateForScopedPaths and GenerateForScopedMacro (DG:807-848)
	Vst::TNodeRef<Vst::Macro> GenerateForScopedMacro(TConstArrayView<TQueryHandle<FModuleParts>> Scopes, TConstArrayView<FOffsetString> UnresolvedScopePaths)
	{
		Vst::TNodeRef<Vst::Clause> InnerClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::HasSemicolonOrNewline);
		InnerClause->SetNewLineAfter(false);

		for (const TQueryHandle<FModuleParts>& Scope : Scopes)
		{
			Vst::TNodeRef<Vst::PathLiteral> NewPathLiteral = Vst::TNodeRef<Vst::PathLiteral>::New(Scope.Get()->Path.ToStringView(), NullWhence());
			NewPathLiteral->SetNumNewLinesAfter(0);
			InnerClause->AppendChild(NewPathLiteral);
		}
		for (const FOffsetString& Path : UnresolvedScopePaths)
		{
			Vst::TNodeRef<Vst::PathLiteral> NewPathLiteral = Vst::TNodeRef<Vst::PathLiteral>::New(Path.ToStringView(), NullWhence());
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
			GenerateForAttributeGeneric(FindLookupDefinition(Table, Attribute.Class), TOptional<uLang::CUTF8String>(), SelectAttributable);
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
		return Identifier != nullptr ? uLang::CUTF8String(Identifier->_Symbol.GetText()) : uLang::CUTF8String(Function.Get()->Name);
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
			// return type whose body is no class or union, as a parametric alias (DG:979-990); any other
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
				TArray<FDefinitionAttribute> ClassAttributes = Attributes.Attributes.ToArray();
				for (const FDefinitionAttribute& Moved : Attributes.MovedAttributes)
				{
					if (IsAttributeClass(Moved, Table.NativeClass))
					{
						ClassAttributes.Add(Moved);
						break;
					}
				}
				GenerateForAttributes(Function, ClassAttributes, Attributes.bNotHandled, Function, FunctionName, DefinitionVst);
				return DefinitionVst;
			}

			if (GetUnionMacroCall(Context, *Function.Get()) != nullptr)
			{
				// As DG:966-976
				Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(
					NullWhence(),
					Call,
					GenerateMacroForUnion(Function));
				DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
				GenerateForAttributes(Function, Function, FunctionName, DefinitionVst);
				return DefinitionVst;
			}

			// A parametric alias, `F(..) := <type>` (DG:979-990)
			const FTypeType* ReturnTypeType = GetNormalType(FunctionType.ReturnType).Get()->As<FTypeType>();
			if (ReturnTypeType != nullptr && !DefinitionAst.ValueDomain() && FunctionType.Effects == Table.EffectSets.ParametricTypeDefault)
			{
				Vst::TNodeRef<Vst::Definition> DefinitionVst = Vst::TNodeRef<Vst::Definition>::New(
					NullWhence(),
					Call,
					GenerateForType(ReturnTypeType->PositiveType));
				DefinitionVst->SetNumNewLinesAfter(Words.NumNewLinesForSpacing);
				GenerateForAttributes(Function, Function, FunctionName, DefinitionVst);
				return DefinitionVst;
			}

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

	// As GenerateForExpression (DG:1625-2005) of ValueDomainAst, the value domain of data that is a function, which
	// ValueDomain is of: of a name that is data or a function the use of that definition (DG:1812-1823). Null if not handled.
	FNodePtr GenerateForFunctionValueDomain(const VerseInc::CExpressionBase& ValueDomainAst, const FTypeExpression& ValueDomain)
	{
		if (ValueDomainAst.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || ValueDomain.Definition.IsNullOrEmpty())
		{
			// TODO: any other expression, of which the legacy compiler has a node for few
			return FNodePtr();
		}
		const FDefinition& Named = *ValueDomain.Definition.Get();
		if (!IsSourceMember(Named) || (Named.Kind != EDeclarationKind::Data && Named.Kind != EDeclarationKind::Function))
		{
			// TODO: a built-in function, and what the name of a function's type is else
			return FNodePtr();
		}
		return GenerateUseOfDefinition(ValueDomain.Definition);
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
			// TODO: a data definition DataDefinitionTypeQuery does not handle
			SetNotHandled("the type of a data definition");
			return FNodePtr();
		}

		// A value domain that is a function is written as the expression it is (GenerateForExpression, DG:1068-1073)
		const VerseInc::CExprDefinition& DefinitionAst = static_cast<const VerseInc::CExprDefinition&>(*Definition.Node.Get());
		FNodePtr FunctionValueDomainNode;
		if (!DataType.ValueDomain.IsNullOrEmpty() && DataType.ValueDomain.Get()->Kind == ETypeExpressionKind::IsFunction)
		{
			FunctionValueDomainNode = GenerateForFunctionValueDomain(*DefinitionAst.ValueDomain(), *DataType.ValueDomain.Get());
			if (!FunctionValueDomainNode)
			{
				SetNotHandled("the type of a data definition");
				return FNodePtr();
			}
		}

		FIdentifierRef NameNode = GenerateDefinitionIdentifier(DataDefinition);
		FNodePtr DecoratedNode;
		TQueryHandle<FType> Type = DataType.PositiveType;
		const bool bLive = IsLive(Definition, DataType);
		if (Definition.bVar || bLive)
		{
			DecoratedNode = Vst::TNodeRef<Vst::Mutation>::New(NullWhence(), NameNode, Definition.bVar ? Vst::Mutation::EKeyword::Var : Vst::Mutation::EKeyword::Live, bLive);

			// As SelfVarAccessLevel, with no attribute: a scoped level is not printed.
			// TODO: who can write a `live` definition that is no `var`, which DefinitionVarAccessLevelQuery does not handle
			GenerateForAttributesGeneric(TQueryHandle<FDefinition>(), TConstArrayView<FDefinitionAttribute>(), Context.Execute(DefinitionVarAccessLevelQuery, Project, DataDefinition).Get(),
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

		Vst::TNodeRef<Vst::TypeSpec> TypeSpecNode = Vst::TNodeRef<Vst::TypeSpec>::New(
			NullWhence(),
			DecoratedNode.AsRef(),
			FunctionValueDomainNode ? FunctionValueDomainNode.AsRef() : GenerateForType(Type));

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
			ParamTypes = TupleType->Elements.ToArray();
			AliasedTypeScope = GetAliasedTypeScope(ParamsType);
		}
		else
		{
			ParamTypes.Add(ParamsType);
		}
		return GenerateForParamTypeList(ParamTypes);
	}

	// As GenerateForParamTypes of a CFunctionType::ParamTypes (DG:1225-1254)
	Vst::TNodeRef<Vst::Clause> GenerateForParamTypeList(TConstArrayView<TQueryHandle<FType>> ParamTypes)
	{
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

	// As GenerateForNominalType (DG:1343-1378) of a class or union, whose definition and substitutions these are: an instance
	// of a parametric type is `t(int)`
	FNodeRef GenerateForNominalType(const FTypeDefinition& TypeDefinition, TConstArrayView<FTypeVariableSubstitution> TypeVariableSubstitutions)
	{
		const TQueryHandle<FDefinition> Definition = GetTypeDefinition(TypeDefinition);
		if (Definition.Get()->Kind != EDeclarationKind::Function)
		{
			return GenerateUseOfDefinition(Definition);
		}

		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Definition).Get();
		FIdentifierRef Name = GenerateUseOfDefinition(Definition);
		Name->SetTag(Vst::PrePostCall::Expression);
		Vst::TNodeRef<Vst::Clause> ArgumentsClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline);
		for (const FTypeVariableSubstitution& InstTypeVariable : TypeVariableSubstitutions)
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
			return GenerateForNominalType(static_cast<const FClassType&>(Type).Definition, static_cast<const FClassType&>(Type).TypeVariableSubstitutions);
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
				// The key and the value are flow types to the legacy compiler, which are no alias: their normal types
				return GenerateForIntrinsicInvocation(
					Words.WeakMap,
					Vst::TNodeRef<Vst::Clause>::New(
						Vst::NodeArray{GenerateForType(GetNormalType(MapType.KeyType)), GenerateForType(GetNormalType(MapType.ValueType))},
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
			return GenerateForNominalType(static_cast<const FUnionType&>(Type).Definition, static_cast<const FUnionType&>(Type).TypeVariableSubstitutions);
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
				: FDigestScope{SignatureScope, GetModulePath(SignatureScope), GetModuleRoot(SignatureScope)};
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
		const FModuleParts& Parts = *Context.Execute(ModulePartsQuery, Project, Root, Path).Get();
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
	void GenerateForScopedAttribute(TConstArrayView<TQueryHandle<FModuleParts>> Scopes, TConstArrayView<FOffsetString> UnresolvedScopePaths, const FNodeRef& Attributable)
	{
		Vst::TNodeRef<Vst::Macro> NewScopedMacro = GenerateForScopedMacro(Scopes, UnresolvedScopePaths);
		Vst::TNodeRef<Vst::Clause> WrapperClause = Vst::TNodeRef<Vst::Clause>::New(NewScopedMacro.As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::IsAppendAttributeHolder);
		Attributable->AppendAux(WrapperClause);
	}

	// As _editable of CSemanticProgram (TCachedIntrinsicDefinition<CClass>::Get): the class at that Verse path, null if the
	// program has none. False if not handled.
	bool FindEditableClass(TQueryHandle<FDefinition>& OutClass)
	{
		OutClass = TQueryHandle<FDefinition>();
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, VerseLegacy::EPackageRole::Source, Words.Values.EditableModulePath);
		const TArray<TQueryHandle<FDefinition>> Definitions = FindModuleDefinitions(Context, Module, Words.Values.EditableClassName);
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

	// As GenerateForExpression (DG:1625-2005) of Node, a node of Tree, the analyzed expression of an attribute. Null if not handled.
	FNodePtr GenerateForExpression(const FAnalyzedExpression& Tree, int32 Node)
	{
		const FAnalyzedNode& Analyzed = Tree.Nodes[Node];
		switch (Analyzed.GetNodeType())
		{
		case VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation:
		{
			const TQueryHandle<FDefinition> AttributeClass = GetAttributeTypeClass(Table, Analyzed.ResultType);
			const int32 ClassAst = Tree.GetChildren(Node)[0];
			if (AttributeClass.Identity.IsZero() || Tree.Nodes[ClassAst].GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
			{
				// TODO: the archetype of the instance of a parametric class, whose name is the type the call returns (DG:1655-1670)
				return FNodePtr();
			}
			const TQueryHandle<FType> ClassType = GetNormalType(Analyzed.ResultType);
			FNodeRef AttribMacro = GenerateForNormalType(ClassType.Get()->Kind == ETypeKind::TypeType ? GetNormalType(ClassType.Get()->As<FTypeType>()->PositiveType) : ClassType);

			// As AttributeClass->IsSubtypeOf(*_Program._editable.Get()), asked where an argument has one of the names
			ESpecifier IsEditableAttribute = ESpecifier::NotHandled;
			bool bEditableAsked = false;

			Vst::TNodeRef<Vst::Clause> ValueClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::Synthetic, Vst::Clause::EPunctuation::Braces);
			for (const int32 AttribArg : Tree.GetArchetypeArguments(Node))
			{
				if (Tree.Nodes[AttribArg].GetNodeType() != VerseInc::EAstNodeType::Definition)
				{
					// The legacy compiler has no node for it
					return FNodePtr();
				}
				const FAnalyzedDefinition& AttribArgDef = Tree.GetDefinition(AttribArg);
				if (AttribArgDef.Element == -1 || Tree.Nodes[AttribArgDef.Element].GetNodeType() != VerseInc::EAstNodeType::Identifier_Data
					|| AttribArgDef.Value == -1 || Tree.Nodes[AttribArgDef.Value].GetNodeType() != VerseInc::EAstNodeType::Invoke_Type)
				{
					// An argument that names no member or has no value, which is an error
					return FNodePtr();
				}

				const uLang::CUTF8String ArgName = GetDefinitionName(*Tree.GetIdentifier(AttribArgDef.Element).Definition.Get());
				if (Words.Values.EditableArgumentsLeftOut.Contains(ArgName))
				{
					if (!bEditableAsked)
					{
						bEditableAsked = true;
						TQueryHandle<FDefinition> Editable;
						if (IsBuiltIn(*AttributeClass.Get()))
						{
							IsEditableAttribute = ESpecifier::No;
						}
						else if (FindEditableClass(Editable))
						{
							switch (Editable.Identity.IsZero() ? ESubtype::No : IsSubtypeOf(Context, Project, AttributeClass, Editable))
							{
							case ESubtype::Yes:
								IsEditableAttribute = ESpecifier::Yes;
								break;
							case ESubtype::No:
								IsEditableAttribute = ESpecifier::No;
								break;
							case ESubtype::NotHandled:
							default:
								break;
							}
						}
					}
					if (IsEditableAttribute == ESpecifier::NotHandled)
					{
						// TODO: a class whose super types are not handled, and `editable` where the name has several definitions
						return FNodePtr();
					}
					if (IsEditableAttribute == ESpecifier::Yes)
					{
						// No digest has these
						continue;
					}
				}
				FIdentifierRef ArgIdent = FIdentifierRef::New(ArgName.ToStringView(), NullWhence());

				FNodePtr ArgValue = GenerateForExpression(Tree, Tree.GetInvokeType(AttribArgDef.Value).Argument);
				if (!ArgValue)
				{
					return FNodePtr();
				}
				Vst::TNodeRef<Vst::Clause> ArgValueClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline, Vst::Clause::EPunctuation::Unknown);
				ArgValueClause->AppendChild(ArgValue.AsRef());

				ValueClause->AppendChild(Vst::TNodeRef<Vst::Definition>::New(NullWhence(), ArgIdent, ArgValueClause));
			}
			return Vst::TNodeRef<Vst::Macro>::New(NullWhence(), AttribMacro, Vst::ClauseArray{ValueClause});
		}

		case VerseInc::EAstNodeType::Literal_Logic:
			return GenerateUseOfIntrinsic(Tree.GetLogic(Node).Value ? Words.Values.True : Words.Values.False);

		case VerseInc::EAstNodeType::Literal_Number:
		{
			const FAnalyzedNumber& Number = Tree.GetNumber(Node);
			if (Number.bFloat)
			{
				return Vst::TNodeRef<Vst::FloatLiteral>::New(uLang::CUTF8String("%lf", Number.FloatValue), Vst::FloatLiteral::EFormat::F64, NullWhence());
			}
			return Vst::TNodeRef<Vst::IntLiteral>::New(uLang::CUTF8String("%ld", Number.IntValue), NullWhence());
		}

		case VerseInc::EAstNodeType::Literal_Char:
		{
			const VerseInc::CExprChar& CharValue = static_cast<const VerseInc::CExprChar&>(*Tree.GetSource(Node));
			switch (CharValue._Type)
			{
			case VerseInc::CExprChar::EType::UTF8CodeUnit:
			{
				const bool bIsPrintableASCII = CharValue._CodePoint >= 32 && CharValue._CodePoint <= 126;
				return Vst::TNodeRef<Vst::CharLiteral>::New(bIsPrintableASCII ? Vst::CharLiteral::EFormat::ASCII : Vst::CharLiteral::EFormat::UTF8CodeUnit, CharValue._CodePoint, NullWhence());
			}
			case VerseInc::CExprChar::EType::UnicodeCodePoint:
				return Vst::TNodeRef<Vst::CharLiteral>::New(Vst::CharLiteral::EFormat::UnicodeScalarCode, CharValue._CodePoint, NullWhence());
			default:
				return FNodePtr();
			}
		}

		case VerseInc::EAstNodeType::Literal_String:
			return Vst::TNodeRef<Vst::StringLiteral>::New(NullWhence(), Tree.GetString(Node).ToStringView());

		case VerseInc::EAstNodeType::Literal_Path:
			return Vst::TNodeRef<Vst::PathLiteral>::New(Tree.GetPath(Node).ToStringView(), NullWhence());

		case VerseInc::EAstNodeType::Literal_Enum:
		case VerseInc::EAstNodeType::Identifier_Class:
		case VerseInc::EAstNodeType::Identifier_Data:
		case VerseInc::EAstNodeType::Identifier_Function:
		{
			const TQueryHandle<FDefinition>& Definition = Tree.GetIdentifier(Node).Definition;
			if (Definition.Identity.IsZero())
			{
				return FNodePtr();
			}
			return GenerateUseOfDefinition(Definition);
		}

		case VerseInc::EAstNodeType::Literal_Type:
			return GenerateForType(Analyzed.ResultType);

		case VerseInc::EAstNodeType::Invoke_MakeOption:
		{
			const TConstArrayView<int32> Operands = Tree.GetChildren(Node);
			if (Operands.IsEmpty())
			{
				// Unset option
				return GenerateUseOfIntrinsic(Words.Values.False);
			}
			FNodePtr Operand = GenerateForExpression(Tree, Operands[0]);
			if (!Operand)
			{
				return FNodePtr();
			}
			Vst::TNodeRef<Vst::Clause> OptionElementClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline, Vst::Clause::EPunctuation::Braces);
			OptionElementClause->AppendChild(Operand.AsRef());
			return Vst::TNodeRef<Vst::Macro>::New(NullWhence(), GenerateUseOfIntrinsic(Words.Values.Option), Vst::ClauseArray{OptionElementClause});
		}

		case VerseInc::EAstNodeType::Invoke_MakeArray:
		{
			const FArrayType* ArrayNormalType = Analyzed.ResultType.IsNullOrEmpty() ? nullptr : GetNormalType(Analyzed.ResultType).Get()->As<FArrayType>();
			if (ArrayNormalType == nullptr)
			{
				return FNodePtr();
			}

			// Both `a:string = "MyString"` and `a:string = array{'m', 's'}`
			bool bIsCharString = GetNormalType(ArrayNormalType->InnerType).Get()->Kind == ETypeKind::Char8;
			uLang::CUTF8StringBuilder CharString;
			if (bIsCharString)
			{
				for (const int32 SubExpr : Tree.GetChildren(Node))
				{
					if (Tree.Nodes[SubExpr].GetNodeType() != VerseInc::EAstNodeType::Literal_Char
						|| static_cast<const VerseInc::CExprChar&>(*Tree.GetSource(SubExpr))._Type != VerseInc::CExprChar::EType::UTF8CodeUnit)
					{
						bIsCharString = false;
						break;
					}
					CharString.Append(static_cast<uLang::UTF8Char>(static_cast<const VerseInc::CExprChar&>(*Tree.GetSource(SubExpr))._CodePoint));
				}
			}
			if (bIsCharString)
			{
				return Vst::TNodeRef<Vst::StringLiteral>::New(NullWhence(), CharString.MoveToString().ToStringView());
			}

			Vst::TNodeRef<Vst::Clause> ArrayElementClause = Vst::TNodeRef<Vst::Clause>::New(NullWhence(), Vst::Clause::EForm::NoSemicolonOrNewline, Vst::Clause::EPunctuation::Braces);
			for (const int32 SubExpr : Tree.GetChildren(Node))
			{
				FNodePtr Element = GenerateForExpression(Tree, SubExpr);
				if (!Element)
				{
					return FNodePtr();
				}
				ArrayElementClause->AppendChild(Element.AsRef());
			}
			return Vst::TNodeRef<Vst::Macro>::New(NullWhence(), GenerateUseOfIntrinsic(Words.Values.Array), Vst::ClauseArray{ArrayElementClause});
		}

		// The legacy compiler has no node for these, and reports ErrDigest_Unimplemented of all but the three of a union
		case VerseInc::EAstNodeType::Invoke_MakeUnion:
		case VerseInc::EAstNodeType::Invoke_UnionPayload:
		case VerseInc::EAstNodeType::Invoke_UnionTag:
		case VerseInc::EAstNodeType::Error_:
		case VerseInc::EAstNodeType::Placeholder_:
		case VerseInc::EAstNodeType::Noop_:
		case VerseInc::EAstNodeType::External:
		case VerseInc::EAstNodeType::PathPlusSymbol:
		case VerseInc::EAstNodeType::Literal_Function:
		case VerseInc::EAstNodeType::Identifier_Unresolved:
		case VerseInc::EAstNodeType::Identifier_Module:
		case VerseInc::EAstNodeType::Identifier_ModuleAlias:
		case VerseInc::EAstNodeType::Identifier_Enum:
		case VerseInc::EAstNodeType::Identifier_TypeAlias:
		case VerseInc::EAstNodeType::Identifier_TypeVariable:
		case VerseInc::EAstNodeType::Identifier_OverloadedFunction:
		case VerseInc::EAstNodeType::Identifier_Self:
		case VerseInc::EAstNodeType::Identifier_Local:
		case VerseInc::EAstNodeType::Identifier_BuiltInMacro:
		case VerseInc::EAstNodeType::Definition:
		case VerseInc::EAstNodeType::MacroCall:
		case VerseInc::EAstNodeType::Invoke_Invocation:
		case VerseInc::EAstNodeType::Invoke_UnaryArithmetic:
		case VerseInc::EAstNodeType::Invoke_BinaryArithmetic:
		case VerseInc::EAstNodeType::Invoke_ShortCircuitAnd:
		case VerseInc::EAstNodeType::Invoke_ShortCircuitOr:
		case VerseInc::EAstNodeType::Invoke_LogicalNot:
		case VerseInc::EAstNodeType::Invoke_Comparison:
		case VerseInc::EAstNodeType::Invoke_QueryValue:
		case VerseInc::EAstNodeType::Invoke_TupleElement:
		case VerseInc::EAstNodeType::Invoke_MakeMap:
		case VerseInc::EAstNodeType::Invoke_MakeTuple:
		case VerseInc::EAstNodeType::Invoke_MakeRange:
		case VerseInc::EAstNodeType::Invoke_Type:
		case VerseInc::EAstNodeType::Invoke_PointerToReference:
		case VerseInc::EAstNodeType::Invoke_Set:
		case VerseInc::EAstNodeType::Invoke_NewPointer:
		case VerseInc::EAstNodeType::Invoke_ReferenceToValue:
		case VerseInc::EAstNodeType::Assignment:
		case VerseInc::EAstNodeType::Invoke_TypeTypeFormer:
		case VerseInc::EAstNodeType::Invoke_ArrayFormer:
		case VerseInc::EAstNodeType::Invoke_GeneratorFormer:
		case VerseInc::EAstNodeType::Invoke_MapFormer:
		case VerseInc::EAstNodeType::Invoke_OptionFormer:
		case VerseInc::EAstNodeType::Invoke_Subtype:
		case VerseInc::EAstNodeType::Invoke_TupleType:
		case VerseInc::EAstNodeType::Invoke_Arrow:
		case VerseInc::EAstNodeType::Flow_CodeBlock:
		case VerseInc::EAstNodeType::Flow_Let:
		case VerseInc::EAstNodeType::Flow_Defer:
		case VerseInc::EAstNodeType::Flow_If:
		case VerseInc::EAstNodeType::Flow_First:
		case VerseInc::EAstNodeType::Flow_Iteration:
		case VerseInc::EAstNodeType::Flow_Loop:
		case VerseInc::EAstNodeType::Flow_Break:
		case VerseInc::EAstNodeType::Flow_Return:
		case VerseInc::EAstNodeType::Flow_ProfileBlock:
		case VerseInc::EAstNodeType::Ir_AllOne:
		case VerseInc::EAstNodeType::Ir_For:
		case VerseInc::EAstNodeType::Ir_IteratedBody:
		case VerseInc::EAstNodeType::Ir_ArrayAdd:
		case VerseInc::EAstNodeType::Ir_MapAdd:
		case VerseInc::EAstNodeType::Ir_ArrayUnsafeCall:
		case VerseInc::EAstNodeType::Ir_ConvertToDynamic:
		case VerseInc::EAstNodeType::Ir_ConvertFromDynamic:
		case VerseInc::EAstNodeType::Ir_DataOfDynamic:
		case VerseInc::EAstNodeType::Concurrent_Sync:
		case VerseInc::EAstNodeType::Concurrent_Rush:
		case VerseInc::EAstNodeType::Concurrent_Race:
		case VerseInc::EAstNodeType::Concurrent_SyncIterated:
		case VerseInc::EAstNodeType::Concurrent_RushIterated:
		case VerseInc::EAstNodeType::Concurrent_RaceIterated:
		case VerseInc::EAstNodeType::Concurrent_Branch:
		case VerseInc::EAstNodeType::Concurrent_Spawn:
		case VerseInc::EAstNodeType::Concurrent_Await:
		case VerseInc::EAstNodeType::Concurrent_Batch:
		case VerseInc::EAstNodeType::Concurrent_Upon:
		case VerseInc::EAstNodeType::Concurrent_When:
		case VerseInc::EAstNodeType::Definition_Module:
		case VerseInc::EAstNodeType::Definition_Enum:
		case VerseInc::EAstNodeType::Definition_Class:
		case VerseInc::EAstNodeType::Definition_Data:
		case VerseInc::EAstNodeType::Definition_IterationPair:
		case VerseInc::EAstNodeType::Definition_Function:
		case VerseInc::EAstNodeType::Definition_TypeAlias:
		case VerseInc::EAstNodeType::Definition_Using:
		case VerseInc::EAstNodeType::Definition_Import:
		case VerseInc::EAstNodeType::Definition_Where:
		case VerseInc::EAstNodeType::Definition_Var:
		case VerseInc::EAstNodeType::Definition_Live:
		case VerseInc::EAstNodeType::Definition_ScopedAccessLevel:
		case VerseInc::EAstNodeType::Invoke_MakeNamed:
		case VerseInc::EAstNodeType::Context_Project:
		case VerseInc::EAstNodeType::Context_CompilationUnit:
		case VerseInc::EAstNodeType::Context_Package:
		case VerseInc::EAstNodeType::Literal_UnionVariant:
		case VerseInc::EAstNodeType::Identifier_Union:
		case VerseInc::EAstNodeType::Definition_Union:
		case VerseInc::EAstNodeType::Definition_UnionVariant:
		default:
			return FNodePtr();
		}
	}

	// As GenerateForAttributeArchetype (DG:2026-2052), unfiltered, of Tree, the analyzed archetype
	template <typename FSelect>
	void GenerateForAttributeArchetype(const FAnalyzedExpression& Tree, const TQueryHandle<FDefinition>& AttributeClass, const FSelect& SelectAttributable)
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

		DeclareDependencyOnModule(GetEnclosingScope(AttributeClass));

		FNodePtr MacroInst = GenerateForExpression(Tree, Tree.Root);
		if (!MacroInst)
		{
			// TODO: the values GenerateForExpression has no node for, of which the legacy compiler reports
			// ErrDigest_Unimplemented, and the archetype of the instance of a parametric class
			SetNotHandled("arguments of attributes");
			return;
		}

		// Only the prefix attributes on the definition itself get a newline
		if (Attributable->IsA<Vst::Definition>() || Attributable->IsA<Vst::TypeSpec>())
		{
			MacroInst->SetNewLineAfter(true);
		}

		// As GetAttributeClauseForm (DG:2009-2024)
		Attributable->AppendAux(Vst::TNodeRef<Vst::Clause>::New(MacroInst.AsRef(), NullWhence(),
			Prefix == ESpecifier::Yes ? Vst::Clause::EForm::IsPrependAttributeHolder : Vst::Clause::EForm::IsAppendAttributeHolder));
	}

	// As GenerateForAttributeGeneric (DG:2054-2144), unfiltered. SelectAttributable: of whether the class is one for names,
	// the node the attribute goes on.
	template <typename FSelect>
	void GenerateForAttributeGeneric(const TQueryHandle<FDefinition>& AttributeClass, const TOptional<uLang::CUTF8String>& TextValue, const FSelect& SelectAttributable)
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

		// Getters, setters and removers appear in no digest
		const FDefinition& ClassDefinition = *AttributeClass.Get();
		if (IsBuiltIn(ClassDefinition) && (ClassDefinition.BuiltIn == Table.AttributeClasses.GetterClass || ClassDefinition.BuiltIn == Table.AttributeClasses.SetterClass
				|| ClassDefinition.BuiltIn == Table.AttributeClasses.RemoverClass))
		{
			return;
		}

		TQueryHandle<FDefinition> AttributeDefinition = AttributeClass;

		DeclareDependencyOnModule(GetEnclosingScope(AttributeClass));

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

			const TQueryHandle<FModuleParts> ClassModule = Context.Execute(ModulePartsQuery, Project, ClassScope.ModuleRoot, ClassScope.ModulePath);
			if (GetModuleNameLookupKind(Context, ClassModule, ConstructorName) != EIdentifierLookupKind::Scope)
			{
				// TODO: a declaration of the name that may be no definition, and what a definition of the name in a module under
				// a compat constraint root constrains (GetModuleNameLookupKind)
				SetNotHandled("the function of an attribute in a module whose definitions of the name are not known");
				return;
			}

			// As FindFirstDefinitionOfKind<CFunction>
			for (const TQueryHandle<FDefinition>& Candidate : FindModuleDefinitions(Context, ClassModule, ConstructorName))
			{
				const FDefinition& CandidateDefinition = *Candidate.Get();
				if (IsBuiltIn(CandidateDefinition) ? CandidateDefinition.BuiltIn.Get()->Kind == EDefinitionKind::Function : CandidateDefinition.Kind == EDeclarationKind::Function)
				{
					AttributeDefinition = Candidate;
					break;
				}
			}
		}

		// As GetAttributeClauseForm (DG:2009-2024)
		const Vst::Clause::EForm ClauseForm = Prefix == ESpecifier::Yes ? Vst::Clause::EForm::IsPrependAttributeHolder : Vst::Clause::EForm::IsAppendAttributeHolder;

		if (TextValue.IsSet())
		{
			Vst::TNodeRef<Vst::StringLiteral> Value = Vst::TNodeRef<Vst::StringLiteral>::New(NullWhence(), TextValue.GetValue().ToStringView());
			Vst::TNodeRef<Vst::Clause> ValueClause = Vst::TNodeRef<Vst::Clause>::New(Value.As<Vst::Node>(), NullWhence(), Vst::Clause::EForm::Synthetic);
			FIdentifierRef CalleeName = GenerateUseOfDefinition(AttributeDefinition);
			CalleeName->SetTag(Vst::PrePostCall::Op::Expression);
			ValueClause->SetTag(Vst::PrePostCall::Op::SureCall);
			Vst::TNodeRef<Vst::PrePostCall> Call = Vst::TNodeRef<Vst::PrePostCall>::New(NullWhence());
			Call->AppendChild(CalleeName);
			Call->AppendChild(ValueClause);

			// Only the prefix attributes on the definition itself get a newline
			if (Attributable->IsA<Vst::Definition>() || Attributable->IsA<Vst::TypeSpec>())
			{
				Call->SetNewLineAfter(true);
			}
			Attributable->AppendAux(Vst::TNodeRef<Vst::Clause>::New(Call.As<Vst::Node>(), NullWhence(), ClauseForm));
			return;
		}

		FIdentifierRef AttributeIdentifier = GenerateUseOfDefinition(AttributeDefinition);
		if (Attributable->IsA<Vst::Definition>() || Attributable->IsA<Vst::TypeSpec>())
		{
			AttributeIdentifier->SetNewLineAfter(true);
		}
		Attributable->AppendAux(Vst::TNodeRef<Vst::Clause>::New(AttributeIdentifier.As<Vst::Node>(), NullWhence(), ClauseForm));
	}

	// As SAttribute::GetTextValue (LegacyAttributable.cpp:64-86) of an analyzed attribute that is a call
	static TOptional<uLang::CUTF8String> GetTextValue(const FAnalyzedExpression& Tree)
	{
		const int32 Argument = Tree.GetInvocation(Tree.Root).Argument;
		if (Argument != -1 && Tree.Nodes[Argument].GetNodeType() != VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			if (Tree.Nodes[Argument].GetNodeType() == VerseInc::EAstNodeType::Literal_String)
			{
				return Tree.GetString(Argument);
			}
			if (Tree.Nodes[Argument].GetNodeType() == VerseInc::EAstNodeType::Invoke_Type)
			{
				const int32 TypeArgument = Tree.GetInvokeType(Argument).Argument;
				if (TypeArgument != -1 && Tree.Nodes[TypeArgument].GetNodeType() == VerseInc::EAstNodeType::Literal_String)
				{
					return Tree.GetString(TypeArgument);
				}
			}
		}
		return TOptional<uLang::CUTF8String>();
	}

	// The expression of Attribute, one of the attributes of Attributed
	static const VerseInc::CExpressionBase* GetAttributeExpression(const TQueryHandle<FDefinition>& Attributed, const FDefinitionAttribute& Attribute)
	{
		return Attributed.Identity.IsZero() ? nullptr : SAstNodeRef{Attributed.Get()->Node.Member, Attribute.Node}.Get();
	}

	// Attribute, one of the attributes of Attributed that has arguments, as the checks of the attributes of Attributed had
	// analyzed it. Null if they had not.
	const FAttributeArguments* FindAnalyzedAttribute(const TQueryHandle<FDefinition>& Attributed, const FDefinitionAttribute& Attribute)
	{
		const FAttributeValidationResult& Validation = *Context.Execute(DefinitionAttributeGlitchesQuery, Project, Attributed).Get();
		const FAttributeWithArguments* Found = Validation.WithArguments.FindByPredicate([&Attribute](const FAttributeWithArguments& Candidate) { return Candidate.Node.Hash == Attribute.Node.Hash; });
		return Found != nullptr && Found->Arguments.Get()->Kind == EAttributeArgumentsKind::Analyzed ? Found->Arguments.Get() : nullptr;
	}

	// As CAttributable::GetAttributeTextValue (LegacyAttributable.cpp:286-309) of the attributes of Attributed: the text of
	// the first that is a call of a function that returns AttributeClass. False if not handled.
	bool GetAttributeTextValue(const TQueryHandle<FDefinition>& Attributed, TConstArrayView<FDefinitionAttribute> Attributes, const TQueryHandle<FDefinition>& AttributeClass,
		TOptional<uLang::CUTF8String>& OutTextValue)
	{
		for (const FDefinitionAttribute& Attribute : Attributes)
		{
			const VerseInc::CExpressionBase* Expression = GetAttributeExpression(Attributed, Attribute);
			if (Expression == nullptr || Expression->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
			{
				continue;
			}
			const FAttributeArguments* Analyzed = FindAnalyzedAttribute(Attributed, Attribute);
			const FAnalyzedExpression* Tree = Analyzed != nullptr ? &Analyzed->Expression : nullptr;
			const FFunctionType* CalleeType = nullptr;
			if (Tree != nullptr && Tree->Nodes[Tree->Root].GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation && !Tree->GetInvocation(Tree->Root).ResolvedCalleeType.IsNullOrEmpty())
			{
				CalleeType = GetNormalType(Tree->GetInvocation(Tree->Root).ResolvedCalleeType).Get()->As<FFunctionType>();
			}
			if (CalleeType == nullptr)
			{
				// TODO: a call the checks of the attributes do not analyze (AttributeArgumentsQuery), and one that is an error
				return false;
			}
			if (GetAttributeTypeClass(Table, CalleeType->ReturnType) == AttributeClass)
			{
				const int32 Argument = Tree->GetInvocation(Tree->Root).Argument;
				if (Argument != -1 && Tree->Nodes[Argument].GetNodeType() != VerseInc::EAstNodeType::Invoke_MakeTuple)
				{
					OutTextValue = GetTextValue(*Tree);
					return true;
				}
			}
		}
		return true;
	}

	// As GenerateForAttributesGeneric (DG:2146-2195). Attributed: the definition whose attributes they are, null for none.
	// AccessLevel: null for none.
	template <typename FSelect>
	void GenerateForAttributesGeneric(const TQueryHandle<FDefinition>& Attributed, TConstArrayView<FDefinitionAttribute> Attributes, const FDefinitionAccessLevel* AccessLevel,
		const FSelect& SelectAttributable)
	{
		for (const FDefinitionAttribute& Listed : Attributes)
		{
			// As GetClassForExpression (DG:1611-1623): of an attribute with arguments the class its analyzed expression is of
			const VerseInc::CExpressionBase* Expression = GetAttributeExpression(Attributed, Listed);
			const bool bCall = Expression != nullptr && Expression->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation;
			const bool bMacroCall = Expression != nullptr && Expression->GetNodeType() == VerseInc::EAstNodeType::MacroCall;
			FDefinitionAttribute Attribute = Listed;
			if (Listed.bNotHandled && (bCall || bMacroCall))
			{
				const FAttributeArguments* Analyzed = FindAnalyzedAttribute(Attributed, Listed);
				Attribute.Class = Analyzed != nullptr ? GetAnalyzedAttributeClass(Table, *Analyzed) : TQueryHandle<FDefinition>();
				Attribute.bNotHandled = Attribute.Class.Identity.IsZero();
			}
			if (Attribute.bNotHandled)
			{
				// TODO: an attribute whose class is not known: a call or an archetype the checks of the attributes do not
				// analyze (AttributeArgumentsQuery), and one of the instance of a parametric class; a name whose lookup is not
				// handled; a scoped level by name on a definition that is not data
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
				if (!bCall && !Attribute.bName)
				{
					const FAttributeArguments* Analyzed = bMacroCall ? FindAnalyzedAttribute(Attributed, Listed) : nullptr;
					if (Analyzed == nullptr || Analyzed->Expression.Nodes[Analyzed->Expression.Root].GetNodeType() != VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation)
					{
						// TODO: an archetype the checks of the attributes do not analyze (AttributeArgumentsQuery), and an
						// attribute that is no name, call or archetype
						DeclareDependencyOnModule(GetEnclosingScope(Attribute.Class));
						SetNotHandled("arguments of attributes");
						continue;
					}
					GenerateForAttributeArchetype(Analyzed->Expression, Attribute.Class, SelectAttributable);
				}
				else
				{
					TOptional<uLang::CUTF8String> TextValue;
					if (!GetAttributeTextValue(Attributed, Attributes, Attribute.Class, TextValue))
					{
						SetNotHandled("arguments of attributes");
						continue;
					}
					GenerateForAttributeGeneric(Attribute.Class, TextValue, SelectAttributable);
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
				case EAccessLevel::Public: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.PublicClass), TOptional<uLang::CUTF8String>(), SelectAttributable); break;
				case EAccessLevel::Internal: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.InternalClass), TOptional<uLang::CUTF8String>(), SelectAttributable); break;
				case EAccessLevel::Protected: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.ProtectedClass), TOptional<uLang::CUTF8String>(), SelectAttributable); break;
				case EAccessLevel::Private: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.PrivateClass), TOptional<uLang::CUTF8String>(), SelectAttributable); break;
				case EAccessLevel::Scoped: /* handled above */ break;
				case EAccessLevel::EpicInternal: GenerateForAttributeGeneric(FindLookupDefinition(Table, Table.EpicInternalClass), TOptional<uLang::CUTF8String>(), SelectAttributable); break;
				}
			}
		}
	}

	// As GenerateForAttributes of a definition's attributes (DG:2202-2220): an attribute whose class is one for names goes on
	// the name, any other on the definition; then SelfAccessLevel
	void GenerateForAttributes(const TQueryHandle<FDefinition>& Attributed, TConstArrayView<FDefinitionAttribute> Attributes, bool bAttributesNotHandled, const TQueryHandle<FDefinition>& Definition,
		const FIdentifierRef& NameAttributable, const FNodeRef& DefAttributable)
	{
		if (bAttributesNotHandled)
		{
			// TODO: a definition whose attributes DefinitionAttributesQuery does not read
			SetNotHandled("the attributes of a definition");
		}
		GenerateForAttributesGeneric(
			Attributed,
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
			GenerateForAttributes(Attributed, TConstArrayView<FDefinitionAttribute>(), false, Definition, NameAttributable, DefAttributable);
			return;
		}
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Attributed).Get();
		GenerateForAttributes(Attributed, Attributes.Attributes, Attributes.bNotHandled, Definition, NameAttributable, DefAttributable);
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

	// As DeclareDependencyOnScope (DG:2414-2481), of a scope of the module UsingScope is or is in. The module of the
	// program at the path of the current one, which a module under a compat constraint root constrains, is another module.
	void DeclareDependencyOnModule(const FDigestScope& UsingScope)
	{
		const uLang::CUTF8String& UsingModulePath = UsingScope.ModulePath;
		const bool bInCurrentModule = UsingScope.ModuleRoot == Root && IsSameOrChildOf(CurrentModulePath, UsingModulePath);
		if (!bInCurrentModule && UsingModulePath != Words.VersePath)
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
		if (Definition.Kind == EDeclarationKind::Function && GetUnionMacroCall(Context, Definition) != nullptr)
		{
			// The union of a parametric type is in the function, with its own name
			return GetScopePath(Context.Execute(ScopeQuery, MakeUnionScopeKey(Qualifier.Definition)));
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
			const uLang::CUTF8String ModulePath = IsModule(Definition) ? uLang::CUTF8String(Definition.Module.Get()->Path) : GetEnclosingScope(Qualifier.Definition).ModulePath;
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
			return FDigestScope{TQueryHandle<FScope>(), GetParentModulePath(Definition.Module.Get()->Path), Definition.Module.Get()->Root};
		}
		if (IsBuiltIn(Definition))
		{
			return FDigestScope{TQueryHandle<FScope>(), Definition.BuiltIn.Get()->ModulePath};
		}
		return FDigestScope{IsModuleOrSnippet(*Definition.Scope.Get()) ? TQueryHandle<FScope>() : Definition.Scope, GetModulePath(Definition.Scope), GetModuleRoot(Definition.Scope)};
	}

	// The scope of the parameters and type variables of Function
	FDigestScope GetFunctionScope(const TQueryHandle<FDefinition>& Function)
	{
		const TQueryHandle<FScope> Scope = Context.Execute(ScopeQuery, MakeFunctionScopeKey(Function));
		return FDigestScope{Scope, GetModulePath(Scope), GetModuleRoot(Scope)};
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
		DeclareDependencyOnModule(GetEnclosingScope(Definition));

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
		return GenerateIdentifierWithQualifierIfNeeded(IntrinsicName.ToStringView(), IntrinsicName, FQualifier::NominalType(Context.Execute(ModuleDefinitionQuery, Project, VerseLegacy::EPackageRole::Source, Words.VersePath)), CurrentScope);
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
