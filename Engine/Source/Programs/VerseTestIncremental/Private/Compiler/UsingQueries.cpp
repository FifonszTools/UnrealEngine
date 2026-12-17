// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/UsingQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"
#include "Compiler/SeveralDefinitionsAnalysis.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/Count.h"
#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/TextRange.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include <cstring>

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - reports the glitches of the path and of an `import` that is given no single path; `import[..]` is an alias
// 3 - an ambiguous path is not reported where the node of one of its modules is not known
// 4 - in a package with a compat constraint root the path is under that root
// 5 - a path under a compat constraint root is not handled through a module of which what it constrains is not known
// 6 - a path goes through no function whose value is `module{..}` or `enum{..}`
static constexpr uint32 GModuleAliasQueryVersion = 6;

// 1 - initial version
// 2 - a name the legacy compiler takes before any lookup, as `true` or `class`, is not looked up
// 3 - a `using` with attributes uses its module
// 4 - a `using` of a data definition uses nothing
// 5 - a name with a qualifier is looked up, as every name of the operand is, by LookupIdentifier
// 6 - a name of the operand is looked up for the scope's package, and no definition of it is dropped for its access level
// 7 - of two or more definitions of a name of the operand, those that are not accessible are dropped; not handled where the
//     level of one takes a lookup
// 8 - a name of the operand that is not handled for the level of one of its definitions says so
// 9 - reports the glitches of the form of the macro, of a path and of an operand that is no module
// 10 - an ambiguous path is not reported where the node of one of its modules is not known
// 11 - an operand that is a union or a variant of one is reported as no module
// 12 - an operand that means two or more definitions, none a type, not all functions and not all but one modules, is
//      reported as ambiguous and uses nothing
// 13 - in a package with a compat constraint root a path is under that root, and a name is looked up
// 14 - an operand that is a macro whose name is a literal or a type alias of the scope is reported, and uses nothing
// 15 - an operand that is a function with a return type is reported as no module, and uses nothing
// 16 - a path under a compat constraint root is not handled through a module of which what it constrains is not known
// 17 - an operand made of literals and of operators that mean built-in functions alone uses nothing
// 18 - an operand that is `true` or `false` is reported as no module
// 19 - an operand that is `type{..}`, or `option{..}` of operands that use nothing, uses nothing
static constexpr uint32 GUsingQueryVersion = 19;

// A module whose definitions were put behind a gate at an upload version
struct FModuleGatedAfterUpload
{
	static constexpr bool bUsesPackedSerializer = true;

	// Verse path
	FOffsetString Path;

	// The first upload version the gate holds at
	uint32 EnforcedAtFNVersion = 0;
};
NESS_REFLECT_STRUCT(, FModuleGatedAfterUpload, void, Path, EnforcedAtFNVersion);

// As GModulesGatedAfterUpload of the legacy analyzer (LSA:218-222)
struct FModulesGatedAfterUpload
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FModuleGatedAfterUpload> Modules;
};
NESS_REFLECT_STRUCT(, FModulesGatedAfterUpload, void, Modules);

// The macros whose definition a path can go through
struct FPathSegmentWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// As MacroSymbols of FindPathSegmentScopes, of the value of a function: `interface`, `class`, `struct`. `module{..}`
	// and `enum{..}` are errors there, and no macro once analyzed.
	TOffsetArray<FOffsetString> Macros;
};
NESS_REFLECT_STRUCT(, FPathSegmentWords, void, Macros);

// The names AnalyzeIdentifier of the legacy compiler takes before any lookup (LSA:14556-14775)
struct FUsingOperandWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// An operand of the name is an error: the `using` uses nothing
	TOffsetArray<FOffsetString> Nothing;

	// `true` and `false`: an operand of the name is a logic literal, and the `using` uses nothing
	TOffsetArray<FOffsetString> Logic;

	// Taken or looked up by the upload version or the Verse version of the package
	TOffsetArray<FOffsetString> NotHandled;

	// The functions the node of an operator calls
	FOperatorNames Operators;

	// `type` and `option`
	FOffsetString TypeMacro;
	FOffsetString OptionMacro;
};
NESS_REFLECT_STRUCT(, FUsingOperandWords, void, Nothing, Logic, NotHandled, Operators, TypeMacro, OptionMacro);

// From the reserved symbols of the legacy compiler
static FUsingOperandWords MakeUsingOperandWords()
{
	using VerseLegacy::EReservedSymbol;

	FUsingOperandWords Words;

	// The macros that are an error unless called (ErrSemantic_Unimplemented), and `Self` and `super`, which are an error
	// outside of a class and a function
	Words.Nothing.Add(uLang::CUTF8String("assert keep"));
	for (const EReservedSymbol Symbol : {EReservedSymbol::Array, EReservedSymbol::Block, EReservedSymbol::Let, EReservedSymbol::Branch,
			 EReservedSymbol::Break, EReservedSymbol::Case, EReservedSymbol::Class, EReservedSymbol::Defer, EReservedSymbol::Dictate,
			 EReservedSymbol::Enum, EReservedSymbol::External, EReservedSymbol::For, EReservedSymbol::Interface, EReservedSymbol::Loop,
			 EReservedSymbol::Map, EReservedSymbol::Module, EReservedSymbol::Option, EReservedSymbol::Race, EReservedSymbol::Rush,
			 EReservedSymbol::Scoped, EReservedSymbol::Spawn, EReservedSymbol::Sync, EReservedSymbol::Struct, EReservedSymbol::Using,
			 EReservedSymbol::Self, EReservedSymbol::Super})
	{
		Words.Nothing.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(Symbol)));
	}
	Words.Logic.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(EReservedSymbol::True)));
	Words.Logic.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(EReservedSymbol::False)));

	// TODO: the macros of an upload version (EnableAwaitMacro, EnableBatchMacro, EnableFirstMacro, EnableProfileMacro), `union`,
	// and `local` from the Verse version LocalQualifiers: an error from there, a name that is looked up before
	// (LSA:14558-14587, 14753-14754). Waits for the versions of the scope's package as data of these words, as IsMacroWord has.
	for (const EReservedSymbol Symbol : {EReservedSymbol::Await, EReservedSymbol::Batch, EReservedSymbol::First, EReservedSymbol::Profile,
			 EReservedSymbol::Union, EReservedSymbol::Upon, EReservedSymbol::When, EReservedSymbol::Local})
	{
		Words.NotHandled.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(Symbol)));
	}
	Words.Operators = MakeOperatorNames();
	Words.TypeMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(EReservedSymbol::Type));
	Words.OptionMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(EReservedSymbol::Option));
	return Words;
}

static FModulesGatedAfterUpload MakeModulesGatedAfterUpload()
{
	using namespace VerseLegacy::VerseFN::UploadedAtFNVersion;

	// The version each gate function of the legacy compiler turns at
	check(EnforceSceneGraphUIModuleGate(4400) && !EnforceSceneGraphUIModuleGate(4399));
	check(EnforceVerseInputModuleGate(4000) && !EnforceVerseInputModuleGate(3999));

	FModulesGatedAfterUpload Gated;
	Gated.Modules.Add(FModuleGatedAfterUpload{uLang::CUTF8String("/Verse.org/SceneGraph/UI"), 4400});
	Gated.Modules.Add(FModuleGatedAfterUpload{uLang::CUTF8String("/Verse.org/Input"), 4000});
	return Gated;
}

// From the reserved symbols of the legacy compiler
static FPathSegmentWords MakePathSegmentWords()
{
	using VerseLegacy::EReservedSymbol;

	FPathSegmentWords Words;
	for (const EReservedSymbol Symbol : {EReservedSymbol::Interface, EReservedSymbol::Class, EReservedSymbol::Struct})
	{
		Words.Macros.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(Symbol)));
	}
	return Words;
}

void AddModulePathResolution(FQueryRegistration& Registration)
{
	Registration.AddData(MakePathSegmentWords());
	Registration.AddData(MakeBuiltInModule());
}

void AddUsingAnalysis(FQueryRegistration& Registration)
{
	Registration.AddVersion(GUsingQueryVersion);
	Registration.AddData(MakeUsingOperandWords());
}

static void RegisterUsingQueries(IQuerySession& Session)
{
	FQueryRegistration& AliasRegistration = Session.RegisterQuery(&ModuleAliasQuery, "ModuleAliasQuery");
	AliasRegistration.AddVersion(GModuleAliasQueryVersion);
	AddModulePathResolution(AliasRegistration);
	AddTypeDeclarationWords(AliasRegistration);

	FQueryRegistration& UsingRegistration = Session.RegisterQuery(&UsingQuery, "UsingQuery");
	AddUsingAnalysis(UsingRegistration);
	AddDeclarationWords(UsingRegistration);
	UsingRegistration.AddData(MakeModulesGatedAfterUpload());
	AddIdentifierLookup(UsingRegistration);
	AddAccessLevelAnalysis(UsingRegistration);
}
static const FQueryRegistrar GUsingQueriesRegistrar(&RegisterUsingQueries);

// As WasModuleGatedAfterUpload of the legacy analyzer (LSA:226-236)
static bool WasModuleGatedAfterUpload(const FModulesGatedAfterUpload& Gated, const uLang::CUTF8String& VersePath, uint32 UploadedAtFNVersion)
{
	for (const FModuleGatedAfterUpload& GatedModule : Gated.Modules)
	{
		if (UploadedAtFNVersion < GatedModule.EnforcedAtFNVersion && VersePath == GatedModule.Path)
		{
			return true;
		}
	}
	return false;
}

namespace
{
// What one segment of a path names in the scope before it
enum class EPathSegment : uint8
{
	// No logical scope, or more than one
	Nothing,

	NotHandled,

	// One logical scope
	Scope,
};
} // namespace

// As FindPathSegmentScopes of the legacy analyzer (LSA:7371-7394), of the definitions the scope before has of the segment's
// name, and what ResolvePathToLogicalScope makes of their number (LSA:7415-7457). OutScopes: each logical scope found.
static EPathSegment FindPathSegmentScope(IQueryContext& Context, const TArray<TQueryHandle<FDefinition>>& Definitions, FPathReference& OutScope, TArray<FPathReference>& OutScopes)
{
	const FPathSegmentWords& Words = *Context.GetQueryData<FPathSegmentWords>();

	for (const TQueryHandle<FDefinition>& DefinitionHandle : Definitions)
	{
		const FDefinition& Definition = *DefinitionHandle.Get();
		if (IsFunctionMember(Definition))
		{
			// A parameter or a type variable is no logical scope (DefinitionAsLogicalScopeNullable)
			continue;
		}

		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!GetDefinitionKind(Context, Definition, Kind))
		{
			// The kind is not stated
			return EPathSegment::NotHandled;
		}

		if (Kind != EDefinitionKind::Class && Kind != EDefinitionKind::Module && Kind != EDefinitionKind::Enumeration)
		{
			// As CanBePathSegment of the definition's node: its value is a macro of one of the words. Of these a function alone
			// is a logical scope (DefinitionAsLogicalScopeNullable): a parametric type.
			const VerseInc::CExpressionBase* Node = Kind == EDefinitionKind::Function && IsSourceMember(Definition) ? Definition.Node.Get() : nullptr;
			if (Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				continue;
			}
			const VerseInc::CExpressionBase* Value = static_cast<const VerseInc::CExprDefinition&>(*Node).Value().Get();
			if (Value == nullptr || Value->GetNodeType() != VerseInc::EAstNodeType::MacroCall)
			{
				continue;
			}
			const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(*Value).Name();
			if (!Words.Macros.ContainsByPredicate([&MacroName](const uLang::CUTF8String& Word) { return VerseInc::IsPlainIdentifier(MacroName, Word); }))
			{
				continue;
			}
		}

		OutScope.Definition = DefinitionHandle;
		OutScope.DefinitionKind = Kind;
		OutScopes.Add(OutScope);
	}

	// None or more than one: the caller reports it
	return OutScopes.Num() == 1 ? EPathSegment::Scope : EPathSegment::Nothing;
}

// As CScope::GetScopePath of the logical scope a path has come to: empty of the program
static uLang::CUTF8String GetPathScopePath(const FPathReference& PathScope)
{
	if (PathScope.Definition.Identity.IsZero())
	{
		return uLang::CUTF8String();
	}
	const FDefinition& Definition = *PathScope.Definition.Get();
	if (PathScope.DefinitionKind == EDefinitionKind::Module)
	{
		return Definition.Module.Get()->Path;
	}
	if (IsBuiltIn(Definition))
	{
		// A built-in definition is in no scope of the source
		const FBuiltInDefinition& BuiltIn = *Definition.BuiltIn.Get();
		return uLang::CUTF8String("%s/%s", BuiltIn.ModulePath.AsCString(), BuiltIn.Name.AsCString());
	}
	return uLang::CUTF8String("%s/%s", GetScopePath(Definition.Scope).AsCString(), Definition.Name.AsCString());
}

// The name of the module in the scope at ParentPath that the module at Path is or is in, empty if it is in none
static uLang::CUTF8String GetSegmentAfter(const uLang::CUTF8String& ParentPath, const uLang::CUTF8String& Path)
{
	const int32 ParentLength = ParentPath.ByteLen();
	const char* Begin = Path.AsCString();
	if (Path.ByteLen() <= ParentLength || std::strncmp(Begin, ParentPath.AsCString(), ParentLength) != 0 || Begin[ParentLength] != '/')
	{
		return uLang::CUTF8String();
	}
	const char* Segment = Begin + ParentLength + 1;
	const char* SegmentEnd = std::strchr(Segment, '/');
	return SegmentEnd != nullptr ? uLang::CUTF8String("%.*s", static_cast<int>(SegmentEnd - Segment), Segment) : uLang::CUTF8String(Segment);
}

// The definitions of the scope a path has come to that are a class or a module, which ResolvePathToLogicalScope lists as
// the possible segments (LSA:7515-7526), in the order of CLogicalScope::_Definitions: the order the legacy compiler makes
// them in. False where that order is not known here: the caller then reports nothing.
static bool ListPossibleSegments(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, VerseLegacy::EPackageRole PathRoot, const FPathReference& Parent,
	TArray<uLang::CUTF8String>& OutNames)
{
	const bool bProgram = Parent.Definition.Identity.IsZero();
	if (!bProgram && Parent.DefinitionKind != EDefinitionKind::Module)
	{
		// A class, an enumeration and the function of a parametric type have no class and no module in them
		return true;
	}

	const FBuiltInModule& BuiltInModule = *Context.GetQueryData<FBuiltInModule>();
	const uLang::CUTF8String ParentPath = GetPathScopePath(Parent);
	if (ParentPath == BuiltInModule.Path || ParentPath == BuiltInModule.NativePath)
	{
		// TODO: the built-in classes, in the order PopulateCoreAPI makes them: the table is sorted by name
		return false;
	}

	// The modules the legacy compiler makes before it comes to a snippet, each once. Those of the built-in definitions
	// (PopulateCoreAPI) and of a package's Verse path (FindOrCreateModuleByPath) are definitions of their scope from then on;
	// that of a directory is one only when the snippets of its package are come to (AnalyzeFileModule, LSA:4336-4343).
	TArray<uLang::CUTF8String> Made;
	const auto Make = [&Made](const uLang::CUTF8String& Name)
	{
		if (Name.IsEmpty() || Made.Contains(Name))
		{
			return false;
		}
		Made.Add(Name);
		return true;
	};
	// The root the scope is or is under: its own definitions alone are listed, and the built-in modules are the program's
	const VerseLegacy::EPackageRole Root = bProgram ? PathRoot : Parent.Definition.Get()->Module.Get()->Root;
	for (const FOffsetString* Path : {&BuiltInModule.Path, &BuiltInModule.NativePath})
	{
		const uLang::CUTF8String Name = Root == VerseLegacy::EPackageRole::Source ? GetSegmentAfter(ParentPath, *Path) : uLang::CUTF8String();
		if (Make(Name))
		{
			OutNames.Add(Name);
		}
	}

	TArray<TQueryHandle<FDesugaredPackage>> Packages;
	for (const TQueryHandle<FDesugaredPackage>& Package : Context.Execute(ProjectModulesQuery, Project).Get()->Packages)
	{
		if (GetRootRole(*Package.Get()) == Root)
		{
			Packages.Add(Package);
		}
	}
	const TOffsetArray<FModulePart> NoParts;
	const TOffsetArray<FModulePart>& Parts = bProgram ? NoParts : Parent.Definition.Get()->Module.Get()->Parts;
	TArray<TArray<uLang::CUTF8String>> MadeByDirectories;
	MadeByDirectories.SetNum(Packages.Num());
	for (int32 PackageIndex = 0; PackageIndex < Packages.Num(); ++PackageIndex)
	{
		const TQueryHandle<FDesugaredPackage>& Package = Packages[PackageIndex];
		const uLang::CUTF8String Name = GetSegmentAfter(ParentPath, Package.Get()->Settings.Get()->Settings._VersePath);
		if (Make(Name))
		{
			OutNames.Add(Name);
		}

		for (const FModulePart& Part : Parts)
		{
			if (Part.Package == Package && !Part.Module.IsNullOrEmpty())
			{
				for (const TQueryHandle<FDesugaredModule>& Submodule : Part.Module.Get()->Submodules)
				{
					if (Make(Submodule.Get()->Name))
					{
						MadeByDirectories[PackageIndex].Add(Submodule.Get()->Name);
					}
				}
			}
		}
	}

	// The snippets, package by package, and of one package the bodies of the `module{..}` definitions of the module before the
	// snippets of its directory (the order of ModuleMembersQuery): each class, struct and interface, and each module a
	// `module{..}` definition makes. Then the modules the package's directories made, as the toolchain has a module's
	// snippets before its directories (CToolchain::FillInVst).
	for (int32 PackageIndex = 0; PackageIndex < Packages.Num(); ++PackageIndex)
	{
		// Where the names of the package come from: the directories, the snippets of the directory, and each scope with
		// `module{..}` definitions of the module
		int32 NumSources = MadeByDirectories[PackageIndex].IsEmpty() ? 0 : 1;
		TQueryHandle<FScope> DefinitionsIn;

		for (const bool bOfDefinition : {true, false})
		{
			for (const FModulePart& Part : Parts)
			{
				if (Part.Package != Packages[PackageIndex] || !Part.Definition.Identity.IsZero() != bOfDefinition)
				{
					continue;
				}

				TArray<TQueryHandle<FSnippetDeclarations>> Snippets;
				if (bOfDefinition)
				{
					Snippets.Add(Context.Execute(ModuleBodyDeclarationsQuery, Part.Definition));
				}
				else if (!Part.Module.IsNullOrEmpty())
				{
					for (const TQueryHandle<FDesugaredSnippet>& Snippet : Part.Module.Get()->Snippets)
					{
						const TQueryHandle<FScope> SnippetScope = Context.Execute(ScopeQuery, MakeSnippetScopeKey(Project, Part.Package, ParentPath, Snippet));
						Snippets.Add(Context.Execute(SnippetDeclarationsQuery, Snippet, TLazyQueryHandle<FScope>(SnippetScope)));
					}
				}

				const int32 NumBefore = OutNames.Num();
				for (const TQueryHandle<FSnippetDeclarations>& Snippet : Snippets)
				{
					for (const TQueryHandle<FDefinition>& Declaration : Snippet.Get()->Declarations)
					{
						const FDefinition& Declared = *Declaration.Get();
						if (Declared.Kind == EDeclarationKind::Module)
						{
							if (!GetDefinedModule(Context, Declaration).Identity.IsZero() && Make(Declared.Name))
							{
								OutNames.Add(Declared.Name);
							}
							continue;
						}
						if (Declared.Name.IsEmpty() || Declared.Kind == EDeclarationKind::NotDefinable)
						{
							continue;
						}

						EDefinitionKind Kind = EDefinitionKind::Data;
						if (!GetDefinitionKind(Context, Declared, Kind))
						{
							// TODO: a definition whose kind is not stated, as a definition with a type and one with
							// `var`, which the legacy compiler lists or not by what it makes of it
							return false;
						}
						if (Kind == EDefinitionKind::Class)
						{
							OutNames.Add(Declared.Name);
						}
					}
				}

				if (OutNames.Num() > NumBefore)
				{
					// Definitions of one scope are in the order of its snippets and their source
					const TQueryHandle<FScope>& WrittenIn = bOfDefinition ? Part.Definition.Get()->Scope : TQueryHandle<FScope>();
					const TQueryHandle<FScope> In = bOfDefinition && WrittenIn.Get()->Kind == EScopeKind::Snippet ? WrittenIn.Get()->Parent : WrittenIn;
					if (!bOfDefinition || DefinitionsIn.Identity.IsZero() || !(DefinitionsIn == In))
					{
						++NumSources;
					}
					DefinitionsIn = In;
				}
			}
		}

		if (NumSources > 1 && HasSubmoduleBeforeSnippet(*Packages[PackageIndex].Get(), ParentPath))
		{
			// TODO: names from more than one of them are in the order the legacy compiler comes to the snippets and the
			// submodules of each module around (the Deferred_Module tasks, LSA:4390-4399, 4451-4485), which is the order
			// above only where each module's snippets are before its submodules
			return false;
		}
		OutNames.Append(MadeByDirectories[PackageIndex]);
	}
	return true;
}

// As SGlitchLocus::AsFormattedString of the node a definition that is a logical scope has in the legacy compiler: the macro
// of a class, an enumeration or a `module{..}` definition, the definition of a parametric type. Opens the node's Vst.
// False of a module with no `module{..}` definition, whose node is no syntax.
static bool FormatPathScopeLocus(IQueryContext& Context, const FPathReference& PathScope, uLang::CUTF8String& OutLocus)
{
	const FDefinition* Declaration = PathScope.Definition.Get();
	if (PathScope.DefinitionKind == EDefinitionKind::Module)
	{
		// As CModule::GetAstNode: the first explicit `module{..}` definition, or with none the last one (LSA:5186-5189)
		const FModulePart* NodePart = nullptr;
		if (!GetModuleNodePart(*Declaration->Module.Get(), NodePart) || NodePart == nullptr)
		{
			// TODO: the node of a directory, none of a module of a Verse path, and the node where the order of the
			// definitions is not known
			return false;
		}
		Declaration = NodePart->Definition.Get();
	}

	const VerseInc::CExpressionBase* Node = Declaration->Node.Get();
	if (PathScope.DefinitionKind != EDefinitionKind::Function)
	{
		Node = GetTypeMacroCall(*Declaration);
	}
	const VerseLegacy::Verse::Vst::Node* VstNode = Node != nullptr ? Node->GetMappedVstNode().Get() : nullptr;
	if (VstNode == nullptr)
	{
		return false;
	}
	const uLang::STextRange Range = VstNode->Whence();
	OutLocus = uLang::CUTF8String("%s(%d,%d,%d,%d)", VstNode->GetSnippetPath().AsCString(), Range.BeginRow() + 1, Range.BeginColumn() + 1, Range.EndRow() + 1, Range.EndColumn() + 1);
	return true;
}

FPathReference ResolvePathToLogicalScope(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Path, const FPathGlitches* Glitches)
{
	FPathReference Result;

	// As AnalyzePath
	const char* Segment = Path.AsCString();
	if (*Segment != '/')
	{
		if (Glitches != nullptr)
		{
			ReportGlitch(Glitches->List, Glitches->Node, VerseLegacy::EDiagnostic::ErrSemantic_InvalidScopePath, "Verse path does not start with a '/'");
		}
		return Result;
	}

	// Each segment in the scope the one before it names, from the root of the scope's package (GetRootScope)
	const TQueryHandle<FDesugaredProject> Project = GetProject(Scope);
	const VerseLegacy::EPackageRole Root = GetRootRole(*Scope.Get());
	while (*Segment != 0)
	{
		++Segment;
		const char* SegmentEnd = std::strchr(Segment, '/');
		const int32 SegmentLength = SegmentEnd != nullptr ? static_cast<int32>(SegmentEnd - Segment) : static_cast<int32>(std::strlen(Segment));
		if (SegmentLength == 0)
		{
			// TODO: AnalyzePath reports it before any segment is looked up
			if (Glitches != nullptr)
			{
				ReportGlitch(Glitches->List, Glitches->Node, VerseLegacy::EDiagnostic::ErrSemantic_InvalidScopePath, "Verse path contains empty segment");
			}
			return FPathReference();
		}
		const uLang::CUTF8String Name("%.*s", SegmentLength, Segment);
		Segment += SegmentLength;

		// As FindDefinitions with no qualifier and no context package: no definition is dropped for the package the path is
		// written in.
		// TODO: a definition the path's scope cannot access should not make a path ambiguous, as it makes no name ambiguous.
		// The filter belongs in the callers that report, UsingQuery and ModuleAliasQuery: the path of `scoped{..}` is
		// resolved while a level is made.
		// TODO: what a definition of the name under a compat constraint root constrains, which is not found after it: a
		// function that is linked by its type, and a definition whose link is not handled (GetModuleNameLookupKind)
		TArray<TQueryHandle<FDefinition>> Definitions;
		if (Result.Definition.Identity.IsZero())
		{
			if (GetRootNameLookupKind(Context, Project, Root, Name) == EIdentifierLookupKind::CompatConstraint)
			{
				Result = FPathReference();
				Result.bNotHandled = true;
				return Result;
			}
			Definitions = FindRootDefinitions(Context, Project, Root, Name);
		}
		else if (Result.DefinitionKind == EDefinitionKind::Module)
		{
			if (GetModuleNameLookupKind(Context, Result.Definition.Get()->Module, Name) == EIdentifierLookupKind::CompatConstraint)
			{
				Result = FPathReference();
				Result.bNotHandled = true;
				return Result;
			}
			Definitions = FindModuleDefinitions(Context, Result.Definition.Get()->Module, Name);
		}
		else if (Result.DefinitionKind == EDefinitionKind::Function)
		{
			// What the function of a parametric type has of the name: its parameters and type variables. Its class is no
			// definition of it.
			for (const FFunctionMember& Member : Context.Execute(FunctionMemberQuery, Result.Definition, Name).Get()->Members)
			{
				Definitions.Add(Member.Definition);
			}
		}
		else
		{
			// A class or an enumeration has no logical scope in it: the segment names none
			// TODO: the definitions of the class or enumeration (TypeMemberQuery), for the glitch
		}

		const FPathReference Parent = Result;
		TArray<FPathReference> Scopes;
		Result = FPathReference();
		switch (FindPathSegmentScope(Context, Definitions, Result, Scopes))
		{
		case EPathSegment::Scope:
			break;
		case EPathSegment::NotHandled:
			Result = FPathReference();
			Result.bNotHandled = true;
			return Result;
		case EPathSegment::Nothing:
			if (Glitches != nullptr && Scopes.IsEmpty())
			{
				// As LSA:7513-7535
				TArray<uLang::CUTF8String> Possible;
				if (ListPossibleSegments(Context, Project, Root, Parent, Possible))
				{
					uLang::CUTF8StringBuilder Extra;
					for (const uLang::CUTF8String& PossibleName : Possible)
					{
						Extra.Append(Extra.IsEmpty() ? " Possible segments are " : ", ");
						Extra.Append(PossibleName);
					}
					ReportGlitch(Glitches->List, Glitches->Node, VerseLegacy::EDiagnostic::ErrSemantic_InvalidScopePath,
						uLang::CUTF8String("The identifier '%s' in %s does not refer to a logical scope.%s", Name.AsCString(), GetPathScopePath(Parent).AsCString(), Extra.AsCString()));
				}
			}
			else if (Glitches != nullptr)
			{
				// As LSA:7537-7554. The glitch has the place of each scope's node.
				uLang::CUTF8StringBuilder Builder;
				bool bHasEachLocus = true;
				for (const FPathReference& PathScope : Scopes)
				{
					uLang::CUTF8String Locus;
					bHasEachLocus = bHasEachLocus && FormatPathScopeLocus(Context, PathScope, Locus);
					Builder.Append("\n");
					Builder.Append(Locus);
					Builder.Append(": ");
					Builder.Append(GetQualifiedName(*PathScope.Definition.Get()));
				}
				if (bHasEachLocus)
				{
					ReportGlitch(Glitches->List, Glitches->Node, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier,
						uLang::CUTF8String("The path '%s' is ambiguous:%s", Path.AsCString(), Builder.AsCString()));
				}
			}
			return FPathReference();
		}
	}

	return Result;
}

FModuleReference ResolvePathToModule(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Path, const FPathGlitches* Glitches)
{
	FModuleReference Result;
	const FPathReference PathScope = ResolvePathToLogicalScope(Context, Scope, Path, Glitches);
	if (PathScope.bNotHandled)
	{
		return Result;
	}

	if (PathScope.Definition.Identity.IsZero() || PathScope.DefinitionKind != EDefinitionKind::Module)
	{
		if (Glitches != nullptr && !PathScope.Definition.Identity.IsZero())
		{
			// As CScope::KindToCString of the scope: that of an interface and of a struct is a class's
			const char* ScopeKind = PathScope.DefinitionKind == EDefinitionKind::Enumeration ? "enumeration" : PathScope.DefinitionKind == EDefinitionKind::Function ? "function" : "class";
			ReportGlitch(Glitches->List, Glitches->Node, VerseLegacy::EDiagnostic::ErrSemantic_InvalidScopePath,
				uLang::CUTF8String("The path '%s' refers to a %s, but a module was expected.", Path.AsCString(), ScopeKind));
		}
		Result.Kind = EModuleReferenceKind::Nothing;
		return Result;
	}

	// The warnings of a use of the module (ValidateDefinitionUseOrOverride, LSA:7569) are the validation's of what names
	// it (UseValidationQueries.h)

	Result.Kind = EModuleReferenceKind::Module;
	Result.Module = PathScope.Definition.Get()->Module;
	return Result;
}

void ModuleAliasQuery(IQueryContext& Context, TOutputHandle<FModuleReference> OutHandle, TQueryHandle<FDefinition> Alias)
{
	const FDefinition& Declaration = *Alias.Get();
	EDefinitionKind Kind = EDefinitionKind::Data;
	const bool bModuleAlias = GetDefinitionKind(Context, Declaration, Kind) && Kind == EDefinitionKind::ModuleAlias;
	check(bModuleAlias);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExpressionBase& Value = *static_cast<const VerseInc::CExprDefinition&>(*Node).Value();
	check(Value.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation);
	const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(Value);

	// As AnalyzeImport (LSA:22809-22821), which never reads the brackets: `import[..]` is an alias as `import(..)`
	// TODO: the legacy compiler makes no module alias of either error: a lookup finds the member here (GetDefinitionKind)
	FModuleReference Result;
	FGlitchList Glitches;
	if (Invocation.CanFail(nullptr))
	{
		// An argument that can fail by its form, as `not X`. No node the desugarer makes reads the package.
		ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleFailure, "`import` must be invoked with parentheses rather than square brackets.");
	}
	else if (!Invocation.GetArgument() || Invocation.GetArgument()->GetNodeType() != VerseInc::EAstNodeType::Literal_Path)
	{
		ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument, "`import` must take a single path as argument.");
	}
	else
	{
		// As the Deferred_Import task (LSA:22831-22840). An alias whose path names no module has none.
		const VerseInc::CExprPath& Path = static_cast<const VerseInc::CExprPath&>(*Invocation.GetArgument());
		const FPathGlitches PathGlitches{Glitches, Path};
		Result = ResolvePathToModule(Context, Declaration.Scope, Path._Path, &PathGlitches);
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

const VerseInc::CExpressionBase* GetUsingOperand(const VerseInc::CExprMacroCall& Using, EModuleReferenceKind& OutKind)
{
	// As AnalyzeMacroCall_Using before its task (LSA:7721-7733). UsingQuery reports the glitches.
	// Attributes on the name of the macro are an error UsingAttributeGlitchesQuery reports, and the `using` is analyzed all
	// the same
	if (!VerseInc::ValidateMacroForm(Using, VerseInc::ESimpleMacroForm::m1) || Using.Clauses().Num() != 1 || Using.Clauses()[0].Exprs().Num() != 1)
	{
		OutKind = EModuleReferenceKind::Nothing;
		return nullptr;
	}

	// The module is used whatever the attributes of the `using` are (AnalyzeUsingAttributes, then AddUsingScope, LSA:7850-7855)
	// The checks of the attributes, of which only `@deprecated` is allowed, are UsingAttributeGlitchesQuery's
	// (AttributeValidationQueries.h)
	return Using.Clauses()[0].Exprs()[0].Get();
}

// What a `using` of a name that means Definition uses. As ResolveIdentifierToDefinition for an identifier whose result is
// dotted (LSA:13621-14047), and what the task of AnalyzeMacroCall_Using makes of the identifier's type (LSA:7835-7847).
// bOutRejected: the legacy compiler makes an error of the identifier.
static FModuleReference GetUsedModule(IQueryContext& Context, const TQueryHandle<FDefinition>& DefinitionHandle, bool& bOutRejected)
{
	FModuleReference Use;
	bOutRejected = false;

	const FDefinition& Definition = *DefinitionHandle.Get();
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (!GetDefinitionKind(Context, Definition, Kind))
	{
		// The kind is not stated
		return Use;
	}

	// The checks of the use of the definition (LSA:13763-13769), and RequireAccessible of the used module and of each
	// module around it (LSA:7959-7984), are UsingUseValidationQuery's
	switch (Kind)
	{
	case EDefinitionKind::Module:
		Use.Kind = EModuleReferenceKind::Module;
		Use.Module = Definition.Module;
		break;
	case EDefinitionKind::ModuleAlias:
		// Its module, wherever the alias is defined
		Use = *Context.Execute(ModuleAliasQuery, DefinitionHandle).Get();
		bOutRejected = Use.Kind == EModuleReferenceKind::Nothing;
		break;
	case EDefinitionKind::Data:
		// The legacy compiler does not know the type of a module's data definition when it comes to the operand: the identifier
		// is the definition, nothing is used and no glitch is reported, whatever the type is (LSA:7835-7847, Expr.cpp:319)
		Use.Kind = EModuleReferenceKind::Nothing;
		break;
	case EDefinitionKind::Class:
	case EDefinitionKind::Enumeration:
	case EDefinitionKind::Enumerator:
	case EDefinitionKind::Function:
	case EDefinitionKind::TypeAlias:
	case EDefinitionKind::TypeVariable:
	case EDefinitionKind::Union:
	case EDefinitionKind::UnionVariant:
		// UsingQuery reports ErrSemantic_ExpectedModule of a class, an enumeration, an enumerator, a union and a variant,
		// and ErrSemantic_Unimplemented of a type alias
		// TODO: ErrSemantic_Unimplemented for a type variable and a function (LSA:13993-13997, 13726-13735)
		Use.Kind = EModuleReferenceKind::Nothing;
		bOutRejected = true;
		break;
	}
	return Use;
}

// How a name of the operand of a `using` is looked up: as any use. A definition that is not accessible from the
// `using` never makes its name ambiguous, which the legacy compiler does not hold to here: it analyzes the operand before any
// level is set and drops none (LSA:14897), so with one of two not accessible it reports 3588 where this gives the other.
// The access filter asks for the level of each of two or more definitions. A level that takes a lookup of its own reads the
// `using`s of the scope its definition is in, which may be this one or one that waits for it: the lookup is then not handled,
// and no level is asked for.
FIdentifierLookup LookupUsingOperandName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	FIdentifierLookup Lookup;
	Lookup.Kind = GetNameLookupKind(Context, Scope, Name, Qualifier);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		return Lookup;
	}

	// What the access filter of ResolveIdentifierQuery gets
	TArray<TQueryHandle<FDefinition>> Definitions = Context.Execute(ResolveDefinitionQuery, Scope, Name, Qualifier, Scope.Get()->Package).Get()->Definitions.ToArray();
	FilterByPackageVisibility(Context, Scope, Definitions);
	if (Definitions.Num() > 1)
	{
		const TQueryHandle<FDesugaredProject> Project = GetProject(Scope);
		for (const TQueryHandle<FDefinition>& Definition : Definitions)
		{
			if (!HasAccessLevelWithNoLookup(Context, Project, Definition))
			{
				// TODO: a level that takes a lookup, where that lookup does not wait for this `using`
				Lookup.Kind = EIdentifierLookupKind::AccessInUsingOperand;
				return Lookup;
			}
		}
	}
	return LookupName(Context, Scope, Name, Qualifier);
}

FUsingOperandName AnalyzeUsingOperandName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier)
{
	FUsingOperandName Name;
	const uLang::CUTF8String Text(Identifier._Symbol.GetText());

	if (Identifier.Context())
	{
		// As the context of AnalyzeIdentifier (LSA:14385-14396): what is on the left is analyzed as the operand is
		// TODO: a left side that is no identifier (AnalyzeExpressionAst): the analysis of expressions
		FModuleReference Left;
		if (Identifier.Context()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const FUsingOperandName LeftName = AnalyzeUsingOperandName(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Identifier.Context()));
			if (LeftName.Ambiguous.IsEmpty())
			{
				// TODO: what is on the left means more than one definition, which is reported of it
				Left = LeftName.Use;
			}
		}
		if (Left.Kind != EModuleReferenceKind::Module)
		{
			// What is on the left names no module: the legacy compiler makes an error of it or of the name, which names none
			// either (LSA:14471-14550)
			// TODO: the enumerator the name is, with an enumeration on the left, as LookupMember finds it: an error all the
			// same (ErrSemantic_ExpectedModule)
			Name.Lookup = EIdentifierLookupKind::DottedName;
			Name.Use.Kind = Left.Kind;
			return Name;
		}
	}
	else
	{
		// The reserved names, before any lookup (LSA:14556-14775)
		// TODO: ErrSemantic_Unimplemented and the errors of `Self` and `super`
		const FUsingOperandWords& Words = *Context.GetQueryData<FUsingOperandWords>();
		if (Words.Logic.Contains(Text))
		{
			// As the `true` and `false` cases of AnalyzeIdentifier (LSA:14742-14797): a logic literal
			// TODO: one with a qualifier or with attributes, which is an error of another kind
			Name.bReserved = true;
			Name.bLogic = !Identifier.Qualifier() && !Identifier.HasAttributes();
			Name.Use.Kind = Name.bLogic ? EModuleReferenceKind::Nothing : EModuleReferenceKind::NotHandled;
			return Name;
		}
		if (Words.Nothing.Contains(Text) || Words.NotHandled.Contains(Text))
		{
			// TODO: such a name with a qualifier, which is an error of another kind or is looked up (LSA:14362-14380)
			Name.bReserved = true;
			Name.Use.Kind = Words.Nothing.Contains(Text) && !Identifier.Qualifier() ? EModuleReferenceKind::Nothing : EModuleReferenceKind::NotHandled;
			return Name;
		}
	}

	if (Identifier.Qualifier() && Identifier.Qualifier()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// As the TypeAlias case of AnalyzeIdentifier where a `using` calls it (LSA:13968-13972): a type alias is an error
		// there, whatever it names. A qualifier that is one, or that is an error for another reason, is an error, and the
		// name is not looked up (LSA:14347-14350).
		const FUsingOperandName Qualifier = AnalyzeUsingOperandName(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Identifier.Qualifier()));
		EDefinitionKind QualifierKind = EDefinitionKind::Data;
		const bool bTypeAlias = Qualifier.Resolved == EResolvedKind::Definition && GetDefinitionKind(Context, *Qualifier.Definition.Get(), QualifierKind) && QualifierKind == EDefinitionKind::TypeAlias;
		if (!Qualifier.bReserved && Qualifier.Lookup == EIdentifierLookupKind::Scope && (Qualifier.Resolved == EResolvedKind::Nothing || bTypeAlias))
		{
			Name.Use.Kind = EModuleReferenceKind::Nothing;
			return Name;
		}
	}

	// As AnalyzeQualifier, and then FindInstanceMember of the module on the left (LSA:14440-14447), or ResolveDefinition and
	// FilterByPackageVisibility (LSA:14805-14815). Of two or more, those that are not accessible are dropped, of its qualifier
	// and of what is on the left of its dot too (LookupUsingOperandName).
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope, Identifier, &LookupUsingOperandName);
	Name.Lookup = Lookup.Kind;
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		return Name;
	}
	Name.Resolved = Lookup.Resolved.Kind;
	Name.Definition = Lookup.Resolved.Definition;

	switch (Name.Resolved)
	{
	case EResolvedKind::Nothing:
		// TODO: ErrSemantic_UnknownIdentifier
		Name.Use.Kind = EModuleReferenceKind::Nothing;
		break;
	case EResolvedKind::MoreThanOne:
	{
		// As ResolveIdentifierToDefinitions (LSA:12951-13187) of definitions none of which is a type and not all of which
		// are functions: an error, unless one alone is no module
		// TODO: a type among them, functions alone, and the one that is no module, which the legacy compiler goes on with
		TArray<EDefinitionKind> Kinds;
		if (!GetSeveralDefinitionKinds(Context, Lookup.Resolved.Definitions, Kinds) || Kinds.ContainsByPredicate(&IsTypeDefinitionKind)
			|| !Kinds.ContainsByPredicate([](EDefinitionKind Kind) { return Kind != EDefinitionKind::Function; })
			|| Algo::CountIf(Kinds, [](EDefinitionKind Kind) { return Kind != EDefinitionKind::Module; }) == 1)
		{
			break;
		}
		Name.Ambiguous = Lookup.Resolved.Definitions.ToArray();
		Name.Use.Kind = EModuleReferenceKind::Nothing;
		break;
	}
	case EResolvedKind::Definition:
		Name.Use = GetUsedModule(Context, Name.Definition, Name.bRejected);
		break;
	case EResolvedKind::NotAccessible:
		// TODO: ErrSemantic_Inaccessible, "All references to .. are inaccessible" (LSA:14928-14935)
		Name.Use.Kind = EModuleReferenceKind::Nothing;
		break;
	case EResolvedKind::AccessNotHandled:
		// LookupName says Access of it, or AccessOfEnclosingMethod
		break;
	}
	return Name;
}

// Whether Operand, the operand of a `using` of a module or snippet, is a macro call whose name is a number, a character, a
// string, or a definition that is a type alias of the scope
static bool IsMacroWithNameThatIsNoMacro(IQueryContext& Context, const VerseInc::CExpressionBase& Operand)
{
	if (Operand.GetNodeType() != VerseInc::EAstNodeType::MacroCall || Operand.HasAttributes())
	{
		return false;
	}
	const VerseInc::CExpressionBase& Name = *static_cast<const VerseInc::CExprMacroCall&>(Operand).Name();
	if (Name.GetNodeType() == VerseInc::EAstNodeType::Literal_Number || Name.GetNodeType() == VerseInc::EAstNodeType::Literal_Char || Name.GetNodeType() == VerseInc::EAstNodeType::Literal_String)
	{
		return !Name.HasAttributes();
	}
	return GetTypeAliasMacroNameOfUsing(Context, Operand) != nullptr;
}

bool IsUsingOperandMadeOfLiterals(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExpressionBase& Node)
{
	const VerseInc::EAstNodeType NodeType = Node.GetNodeType();
	if (NodeType == VerseInc::EAstNodeType::Literal_Logic || NodeType == VerseInc::EAstNodeType::Literal_Number || NodeType == VerseInc::EAstNodeType::Literal_Char
		|| NodeType == VerseInc::EAstNodeType::Literal_String)
	{
		return !Node.HasAttributes();
	}
	if (NodeType == VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Element : static_cast<const VerseInc::CExprCompoundBase&>(Node).GetSubExprs())
		{
			if (!IsUsingOperandMadeOfLiterals(Context, Scope, *Element))
			{
				return false;
			}
		}
		return !Node.HasAttributes();
	}
	if (NodeType == VerseInc::EAstNodeType::MacroCall)
	{
		// `type{..}` is an error there whatever is in it (AnalyzeMacroCall_Type), and `option{..}` is an option of its operand
		const FUsingOperandWords& Words = *Context.GetQueryData<FUsingOperandWords>();
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Node);
		if (Node.HasAttributes() || MacroCall.Name()->HasAttributes())
		{
			return false;
		}
		if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.TypeMacro))
		{
			return true;
		}
		if (!VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.OptionMacro))
		{
			return false;
		}
		for (const VerseInc::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Clause.Exprs())
			{
				if (!IsUsingOperandMadeOfLiterals(Context, Scope, *Expr))
				{
					return false;
				}
			}
		}
		return true;
	}

	// The function the node of an operator calls, which has no callee
	const FOperatorNames& Names = Context.GetQueryData<FUsingOperandWords>()->Operators;
	const FOffsetString* OperatorName = nullptr;
	if (NodeType == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		OperatorName = &Names.Negate;
	}
	else if (NodeType == VerseInc::EAstNodeType::Invoke_BinaryArithmetic)
	{
		OperatorName = &Names.Arithmetic[static_cast<int32>(static_cast<const VerseInc::CExprBinaryArithmetic&>(Node).Op())];
	}
	else if (NodeType == VerseInc::EAstNodeType::Invoke_Comparison)
	{
		OperatorName = &Names.Comparison[static_cast<int32>(static_cast<const VerseInc::CExprComparison&>(Node).Op())];
	}
	const VerseInc::CExprInvocation* Invocation = OperatorName != nullptr ? &static_cast<const VerseInc::CExprInvocation&>(Node) : nullptr;
	if (Invocation == nullptr || Node.HasAttributes() || Invocation->GetCallee() || !Invocation->GetArgument())
	{
		return false;
	}
	const FIdentifierLookup Lookup = LookupNameWithNoAccessFilter(Context, Scope, *OperatorName, FQualifier());
	if (Lookup.Kind != EIdentifierLookupKind::Scope || (Lookup.Resolved.Kind != EResolvedKind::Definition && Lookup.Resolved.Kind != EResolvedKind::MoreThanOne))
	{
		return false;
	}
	if (Lookup.Resolved.Kind == EResolvedKind::Definition ? !IsBuiltIn(*Lookup.Resolved.Definition.Get())
		: Lookup.Resolved.Definitions.ContainsByPredicate([](const TQueryHandle<FDefinition>& Definition) { return !IsBuiltIn(*Definition.Get()); }))
	{
		return false;
	}
	return IsUsingOperandMadeOfLiterals(Context, Scope, *Invocation->GetArgument());
}

bool IsUsingOperandExpression(IQueryContext& Context, const VerseInc::CExpressionBase& Operand)
{
	const VerseInc::EAstNodeType NodeType = Operand.GetNodeType();
	return NodeType != VerseInc::EAstNodeType::Literal_Path && NodeType != VerseInc::EAstNodeType::Identifier_Unresolved && NodeType != VerseInc::EAstNodeType::Literal_Logic
		&& NodeType != VerseInc::EAstNodeType::Literal_Number && NodeType != VerseInc::EAstNodeType::Literal_Char && NodeType != VerseInc::EAstNodeType::Literal_String
		&& !IsMacroWithNameThatIsNoMacro(Context, Operand) && GetFunctionOfUsing(Context, Operand) == nullptr;
}

void UsingQuery(IQueryContext& Context, TOutputHandle<FModuleReference> OutHandle, TQueryHandle<FScope> Scope, SAstNodeRef Using)
{
	// TODO: a `using` in a function, which adds to the scope of the code after it (LSA:7649-7782): local `using`
	const VerseInc::CExpressionBase* Node = Using.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::MacroCall);
	check(IsModuleOrSnippet(*Scope.Get()));

	const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(*Node);

	FModuleReference Result;
	FGlitchList Glitches;
	const VerseInc::CExpressionBase* Operand = GetUsingOperand(MacroCall, Result.Kind);
	if (Operand == nullptr)
	{
		// Result.Kind says which. As AnalyzeMacroCall_Using before its task (LSA:7721-7733).
		VerseLegacy::EDiagnostic FormGlitch{};
		if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, FormGlitch))
		{
			ReportGlitch(Glitches, MacroCall, FormGlitch, FormGlitch == VerseLegacy::EDiagnostic::ErrSyntax_UnexpectedClauseTag ? "Unexpected clause tag for macro." : "");
		}
		else
		{
			ReportGlitch(Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "`using` clause must contain a single path.");
		}
	}
	else if (Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_Path)
	{
		const VerseInc::CExprPath& PathNode = static_cast<const VerseInc::CExprPath&>(*Operand);
		const uLang::CUTF8String& Path = PathNode._Path;

		// A path in "/localhost" is an error, and is resolved all the same (LSA:7904-7919)
		const char LocalHost[] = "/localhost";
		const int32 LocalHostLength = sizeof(LocalHost) - 1;
		if (std::strncmp(Path.AsCString(), LocalHost, LocalHostLength) == 0 && (Path.ByteLen() == LocalHostLength || Path.AsCString()[LocalHostLength] == '/'))
		{
			ReportGlitch(Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "`using` clause must not use paths in \"/localhost\"");
		}

		if (WasModuleGatedAfterUpload(*Context.GetQueryData<FModulesGatedAfterUpload>(), Path, GetUploadedAtFNVersion(*Scope.Get())))
		{
			// A `using` of it from that upload uses nothing, and nothing is reported
			Result.Kind = EModuleReferenceKind::Nothing;
		}
		else
		{
			const FPathGlitches PathGlitches{Glitches, PathNode};
			Result = ResolvePathToModule(Context, Scope, Path, &PathGlitches);
		}
	}
	else if (Operand->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Operand);
		const FUsingOperandName Name = AnalyzeUsingOperandName(Context, Scope, Identifier);
		Result = Name.Use;

		if (!Name.Ambiguous.IsEmpty())
		{
			// Is there some ambiguity?
			ReportGlitch(Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousIdentifier,
				uLang::CUTF8String("Ambiguous identifier; could be %s", FormatDefinitionPairs(Name.Ambiguous, "or ").AsCString()));
		}

		if (Name.bLogic)
		{
			// As LSA:7937-7952: the type of a logic literal is no module
			ReportGlitch(Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedModule);
		}

		// What the task makes of an identifier that means a definition that is no module (LSA:7937-7952)
		// TODO: the glitches AnalyzeIdentifier reports of the operand, as ErrSemantic_UnknownIdentifier, the errors of a
		// reserved name, of a function and of more than one definition, and those of what is on the left of a dot: the
		// checks of one use
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (Name.Lookup == EIdentifierLookupKind::Scope && Name.Resolved == EResolvedKind::Definition && Name.bRejected
			&& GetDefinitionKind(Context, *Name.Definition.Get(), Kind))
		{
			if (Kind == EDefinitionKind::Class || Kind == EDefinitionKind::Enumeration || Kind == EDefinitionKind::Enumerator || Kind == EDefinitionKind::Union
				|| Kind == EDefinitionKind::UnionVariant)
			{
				ReportGlitch(Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedModule);
			}
			else if (Kind == EDefinitionKind::TypeAlias)
			{
				// As the TypeAlias case of AnalyzeIdentifier where a `using` calls it (LSA:13968-13972)
				ReportGlitch(Glitches, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Using a type alias here is unimplemented.");
			}
		}
	}
	else if (Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_Logic || Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_Number
		|| Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_Char || Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_String)
	{
		// As LSA:7937-7952: the type of a literal is no module
		ReportGlitch(Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedModule);
		Result.Kind = EModuleReferenceKind::Nothing;
	}
	else if (IsMacroWithNameThatIsNoMacro(Context, *Operand))
	{
		// As AnalyzeMacroCall of a name that is no type, no function and no identifier (LSA:20494-20503): an error, whose
		// type is unknown, and so no module is expected of it
		ReportGlitch(Glitches, *static_cast<const VerseInc::CExprMacroCall&>(*Operand).Name(), VerseLegacy::EDiagnostic::ErrSemantic_UnrecognizedMacro, "Macro name must be an identifier");
		Result.Kind = EModuleReferenceKind::Nothing;
	}
	else if (GetFunctionOfUsing(Context, *Operand) != nullptr)
	{
		// A function, which is a definition of the scope, is no module (LSA:7937-7952)
		ReportGlitch(Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedModule);
		Result.Kind = EModuleReferenceKind::Nothing;
	}
	else if (IsUsingOperandMadeOfLiterals(Context, Scope, *Operand))
	{
		// The type of such an expression is that of a literal, a tuple or the result of a built-in function, or it is an
		// error: no module (LSA:7937-7952). What its analysis reports is UsingOperandQuery's.
		Result.Kind = EModuleReferenceKind::Nothing;
	}
	else
	{
		// TODO: any other expression (IsUsingOperandExpression), which is used if its type is a module (AnalyzeExpressionAst,
		// LSA:7928-7952). What its analysis reports is UsingOperandQuery's, which looks names up through the `using`s of
		// the scope and so is not asked here.
		Result.Kind = EModuleReferenceKind::NotHandled;
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
