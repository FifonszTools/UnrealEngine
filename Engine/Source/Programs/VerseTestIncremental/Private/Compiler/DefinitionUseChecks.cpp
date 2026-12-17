// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DefinitionUseChecks.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/Optional.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include "Compiler/Legacy/CompilerPasses/VerseDialect.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - the four rules of a use, each one function: RequirePackageDependencyIsDeclared, RequireAccessible,
//     ValidateDefinitionUseOrOverride and RequireNoAttributeFunction
// 2 - RequireNoAttributeClass, the rule of a class below `attribute` that is used as no type, attribute or macro
// 3 - ValidateDefinitionUseOrOverride tracks the uses, in a user package, of an experimental definition and of one an API
//     package deprecates
// 4 - no deprecated use is tracked of an enumerator, nor of the names of a qualifier (RequireUsableQualifier)
// 5 - a use in a union has the union around it
// 6 - the class of an archetype among the attributes is DefinitionAttributesQuery's
// 7 - a use in the operand of a `using` whose `@deprecated` acknowledges it warns of no deprecated definition
// 8 - a definition with an attribute that is a call of a function that returns a class that is no marker is handled
// 9 - a use in the expression of a `type{..}` names the scope it is from as a type
// 10 - RequireNoAttributeFunction names a built-in function
static constexpr uint32 GDefinitionUseChecksVersion = 10;

// The names of the arguments of `deprecated{..}` that ValidateDefinitionUseOrOverride reads
struct FDefinitionUseWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _IntrinsicSymbols._Message and _DiscontinuedAtFNVersion
	FOffsetString Message;
	FOffsetString DiscontinuedAtFNVersion;
};
NESS_REFLECT_STRUCT(, FDefinitionUseWords, void, Message, DiscontinuedAtFNVersion);

// From CIntrinsicSymbols::Initialize
static FDefinitionUseWords MakeDefinitionUseWords()
{
	FDefinitionUseWords Words;
	Words.Message = "Message";
	Words.DiscontinuedAtFNVersion = "DiscontinuedAtFNVersion";
	return Words;
}

void AddDefinitionUseChecks(FQueryRegistration& Registration)
{
	Registration.AddVersion(GDefinitionUseChecksVersion)
		.AddData(MakeDefinitionUseWords());
}

void GetLogicalScopeDescription(const TQueryHandle<FScope>& Scope, bool bControlScope, const char*& OutKind, uLang::CUTF8String& OutPath)
{
	const TQueryHandle<FScope> LogicalScope = GetLogicalScope(Scope);
	OutKind = "module";
	switch (LogicalScope.Get()->Kind)
	{
	case EScopeKind::Program:
		OutKind = "program";
		break;
	case EScopeKind::CompatConstraintRoot:
		OutKind = "compatibility constraint root";
		break;
	case EScopeKind::ModulePart:
	case EScopeKind::Snippet:
		break;
	case EScopeKind::Function:
		OutKind = "function";
		break;
	case EScopeKind::Class:
		OutKind = "class";
		break;
	case EScopeKind::Enumeration:
		OutKind = "enumeration";
		break;
	case EScopeKind::Union:
		OutKind = "union";
		break;
	}
	if (bControlScope)
	{
		OutKind = "control scope";
	}
	OutPath = GetScopePath(LogicalScope);
}

// False if not handled
static bool Report(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message)
{
	if (Use.Glitches == nullptr)
	{
		return true;
	}
	if (Node.GetMappedVstNode().Member.IsNullOrEmpty())
	{
		// TODO: a node with no Vst node of its own, which the legacy compiler reports on the node it is analyzing
		// (_Context._VstNode, LSA:13765)
		return false;
	}
	ReportGlitch(*Use.Glitches, Node, Id, MoveTemp(Message));
	return true;
}

// As IsImplicitVersePathModulePart (LSA:146-161): a part a module has only because the Verse path of the part's package
// runs through it
static bool IsImplicitVersePathModulePart(const FModulePart& Part)
{
	return !Part.Package.Identity.IsZero() && Part.Module.Identity.IsZero() && Part.Definition.Identity.IsZero();
}

static bool IsBPVerse(const TQueryHandle<FDesugaredPackage>& Package)
{
	return Package.Get()->Dialect.Get()->Dialect == VerseLegacy::EVerseDialect::BPVerse;
}

bool RequirePackageDependencyIsDeclared(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& DefinitionHandle)
{
	const FDefinition& Definition = *DefinitionHandle.Get();

	// An explicit dependency is not required for built-in definitions
	if (IsBuiltIn(Definition))
	{
		return true;
	}

	const TQueryHandle<FDesugaredPackage>& ReferencingPackage = Use.Scope.Get()->Package;
	if (ReferencingPackage.Identity.IsZero())
	{
		// TODO: a scope in no package: no use is analyzed from one
		return false;
	}

	bool bFoundPackageDependency = false;
	TQueryHandle<FDesugaredPackage> FoundPackage;
	TArray<TQueryHandle<FDesugaredPackage>, TInlineAllocator<1>> DefiningPackages;

	// Whether a definition is of the scope's own package or of one it says it depends on
	const TConstArrayView<TQueryHandle<FDesugaredPackage>> Dependencies = Use.Context.Execute(PackageDependenciesQuery, Use.Project, ReferencingPackage).Get()->Packages;
	const auto HasDependency = [&ReferencingPackage, &Dependencies](const TQueryHandle<FDesugaredPackage>& DefiningPackage)
	{
		return DefiningPackage.Identity.IsZero() || ReferencingPackage == DefiningPackage || Dependencies.Contains(DefiningPackage);
	};

	if (IsModule(Definition))
	{
		// A module may have parts of several packages: each is checked
		const TConstArrayView<FModulePart> Parts = Definition.Module.Get()->Parts;
		if (Parts.IsEmpty())
		{
			bFoundPackageDependency = true;
		}
		else
		{
			TQueryHandle<FDesugaredPackage> ImplicitVersePathPackage;
			for (const FModulePart& Part : Parts)
			{
				if (HasDependency(Part.Package))
				{
					bFoundPackageDependency = true;
					if (!IsImplicitVersePathModulePart(Part))
					{
						FoundPackage = Part.Package;
						break;
					}
					if (ImplicitVersePathPackage.Identity.IsZero())
					{
						ImplicitVersePathPackage = Part.Package;
					}
					else if (ImplicitVersePathPackage != ReferencingPackage && Part.Package != ReferencingPackage && IsBPVerse(ImplicitVersePathPackage) != IsBPVerse(Part.Package))
					{
						// TODO: which of the packages whose Verse path runs through the module is taken is by those the scope's
						// package is recorded to use (_UsedDependencies, LSA:1915-1925), and one of them is BPVerse
						return false;
					}
				}
				else
				{
					DefiningPackages.Add(Part.Package);
				}
			}
			if (FoundPackage.Identity.IsZero())
			{
				FoundPackage = ImplicitVersePathPackage;
			}
		}
	}
	else
	{
		const TQueryHandle<FDesugaredPackage>& DefiningPackage = Definition.Scope.Get()->Package;
		if (HasDependency(DefiningPackage))
		{
			bFoundPackageDependency = true;
			FoundPackage = DefiningPackage;
		}
		else
		{
			DefiningPackages.Add(DefiningPackage);
		}
	}

	// TODO: the package is recorded as one the scope's package uses (_UsedDependencies, LSA:1957-1961), which the legacy
	// compiler writes to the package usage of a build: with the first reader of it

	const uLang::CUTF8String& ReferencingName = ReferencingPackage.Get()->Settings.Get()->Name;

	// A Standard package may not use a BPVerse package
	if (bFoundPackageDependency && !FoundPackage.Identity.IsZero() && FoundPackage != ReferencingPackage && !IsBPVerse(ReferencingPackage) && IsBPVerse(FoundPackage))
	{
		return Report(Use, Node, VerseLegacy::EDiagnostic::ErrSemantic_DefinitionNotFromDependentPackage,
			uLang::CUTF8String("`%s` is defined in package `%s`, which is compiled with the BPVerse dialect, and cannot be used from package `%s`, "
				"which is compiled with the %s dialect. Packages of the Standard dialect cannot depend on BPVerse packages.",
				GetQualifiedName(Definition).AsCString(), FoundPackage.Get()->Settings.Get()->Name.AsCString(), ReferencingName.AsCString(),
				VerseLegacy::ToString(ReferencingPackage.Get()->Dialect.Get()->Dialect)));
	}

	// The definition is of a package the scope's package says it depends on
	if (!bFoundPackageDependency)
	{
		check(DefiningPackages.Num() > 0);

		uLang::CUTF8StringBuilder MessageBuilder;
		MessageBuilder.AppendFormat("`%s` is not defined in the current package (`%s`), and the current package is not explicitly dependent on a package that defines it. "
			"To fix this, consider modifying the dependencies of the .uplugin, .Build.cs or .vpackage file belonging to `%s` to include one of these packages:",
			GetQualifiedName(Definition).AsCString(), ReferencingName.AsCString(), ReferencingName.AsCString());
		for (const TQueryHandle<FDesugaredPackage>& Package : DefiningPackages)
		{
			MessageBuilder.Append("\n    ");
			MessageBuilder.Append(Package.Get()->Settings.Get()->Name);
		}
		return Report(Use, Node, VerseLegacy::EDiagnostic::ErrSemantic_DefinitionNotFromDependentPackage, MessageBuilder.MoveToString());
	}
	return true;
}

// As GetDefinitionAccessibilityRoot (LegacyDefinition.cpp:243-247): the first definition of the chain Definition overrides,
// as the access test has it. False if not handled.
static bool GetUseAccessibilityRoot(const FDefinitionUse& Use, const TQueryHandle<FDefinition>& Definition, TQueryHandle<FDefinition>& OutRoot)
{
	if (IsBuiltIn(*Definition.Get()) || IsModule(*Definition.Get()) || IsLocal(*Definition.Get()))
	{
		OutRoot = Definition;
		return true;
	}
	return GetAccessibilityRoot(Use.Context, Use.Project, Definition, OutRoot);
}

// As ClassKindAsCString of a class, else DefinitionKindAsCString of the kind of Definition. False if not handled.
static bool GetDefinitionKindString(IQueryContext& Context, const FDefinition& Definition, const char*& OutKind)
{
	if (IsModule(Definition))
	{
		OutKind = ToString(EDefinitionKind::Module);
		return true;
	}
	if (IsBuiltIn(Definition))
	{
		// A built-in class is no struct and no interface
		OutKind = ToString(Definition.BuiltIn.Get()->Kind);
		return true;
	}
	if (IsScopedLevelDefinition(Context, Definition))
	{
		// A `scoped{..}` definition is a class
		OutKind = "class";
		return true;
	}

	EDefinitionKind Kind = EDefinitionKind::Data;
	if (!IsSourceMember(Definition) || !GetDefinitionKind(Context, Definition, Kind))
	{
		// TODO: a parameter or type variable, which is not accessible where its function is not, and a definition whose kind
		// is not stated
		return false;
	}
	OutKind = ToString(Kind);
	if (Kind == EDefinitionKind::Class)
	{
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, Definition, ClassKind) == nullptr)
		{
			return false;
		}
		OutKind = ClassKind == EClassDefinitionKind::Struct ? "struct" : ClassKind == EClassDefinitionKind::Interface ? "interface" : "class";
	}
	return true;
}

bool RequireAccessible(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& DefinitionHandle, bool* bOutAccessible)
{
	bool bAccessible = false;
	bool& bIsAccessible = bOutAccessible != nullptr ? *bOutAccessible : bAccessible;
	bIsAccessible = false;

	IQueryContext& Context = Use.Context;
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (IsLocal(Definition))
	{
		// A local is accessible from every scope of its root, which is of its package
		bIsAccessible = true;
		return true;
	}

	const TQueryHandle<FDesugaredPackage>& ReferencingPackage = Use.Scope.Get()->Package;
	if (ReferencingPackage.Identity.IsZero())
	{
		// TODO: a scope in no package: no use is analyzed from one
		return false;
	}

	// A package that checks backwards compatibility is not asked for its dependencies
	const VerseLegacy::EPackageRole Role = ReferencingPackage.Get()->Settings.Get()->Settings._Role;
	const bool bIsCurrentlyCheckingBackwardsCompatibility = Role == VerseLegacy::EPackageRole::GeneralCompatConstraint || Role == VerseLegacy::EPackageRole::PersistenceSoftCompatConstraint
		|| Role == VerseLegacy::EPackageRole::PersistenceCompatConstraint;
	if (!bIsCurrentlyCheckingBackwardsCompatibility && !RequirePackageDependencyIsDeclared(Use, Node, DefinitionHandle))
	{
		return false;
	}

	// After the attributes are analyzed (Deferred_ValidateAttributes): what a query has from the start
	switch (IsAccessibleFrom(Context, Use.Project, DefinitionHandle, Use.Scope))
	{
	case EAccessible::Yes:
		bIsAccessible = true;
		return true;
	case EAccessible::No:
		break;
	case EAccessible::NotHandled:
	default:
		return false;
	}
	if (Use.Glitches == nullptr)
	{
		return true;
	}

	// As DerivedAccessLevel: of the first definition of the chain
	TQueryHandle<FDefinition> Root;
	if (!GetUseAccessibilityRoot(Use, DefinitionHandle, Root))
	{
		return false;
	}
	const FDefinitionAccessLevel& Level = *Context.Execute(DefinitionAccessLevelQuery, Use.Project, Root).Get();
	const char* KindString = nullptr;
	if (Level.Kind != EDefinitionAccessLevelKind::HasLevel || !GetDefinitionKindString(Context, Definition, KindString))
	{
		return false;
	}

	const char* HelpString = "";
	if (IsModule(Definition) && Level.Level == EAccessLevel::Internal)
	{
		HelpString = "Consider setting the module's access specifier to <public> to make it accessible from other modules within your project.";
	}

	const char* ScopeKind = nullptr;
	uLang::CUTF8String ScopePath;
	GetLogicalScopeDescription(Use.Scope, Use.bControlScope, ScopeKind, ScopePath);
	if (Use.bTypeScope)
	{
		// As CScope::KindToCString of the scope of the `type`, which has the path of the scope it is in
		ScopeKind = "type";
	}
	return Report(Use, Node, VerseLegacy::EDiagnostic::ErrSemantic_Inaccessible,
		uLang::CUTF8String("Invalid access of %s %s `%s` from %s `%s`. %s", GetLevelCode(Level).AsCString(), KindString, GetQualifiedName(Definition).AsCString(), ScopeKind,
			ScopePath.AsCString(), HelpString));
}

// What the attributes of one definition say of a use of it
struct FUseMarkers
{
	// As CDefinition::IsDeprecated and IsExperimental
	bool bDeprecated = false;
	bool bExperimental = false;

	// As GetDeprecatedAttributeDiscontinuedAtFNVersion and GetDeprecatedAttributeMessage, of the first `deprecated`
	TOptional<uint64> DiscontinuedAtFNVersion;
	TOptional<uLang::CUTF8String> Message;
};

// A literal the analysis of an expression leaves as it is, or makes an error of
static bool IsLiteral(const VerseInc::CExpressionBase& Node)
{
	const VerseInc::EAstNodeType Type = Node.GetNodeType();
	return Type == VerseInc::EAstNodeType::Literal_Logic || Type == VerseInc::EAstNodeType::Literal_Number || Type == VerseInc::EAstNodeType::Literal_Char
		|| Type == VerseInc::EAstNodeType::Literal_String || Type == VerseInc::EAstNodeType::Literal_Path;
}

// The arguments of Archetype, a `deprecated{..}`, as ExtractVersion and ExtractMessage read them
// (LegacyDeprecatedAttributeUtils.cpp:27-134, LSA:13191-13268). False if not handled.
// TODO: the one reader of the arguments of an attribute is to be AttributeArgumentsQuery, which a use in the arguments of
// the `deprecated{..}` itself would ask while it runs
static bool ReadDeprecatedArguments(IQueryContext& Context, const VerseInc::CExprMacroCall& Archetype, FUseMarkers& OutMarkers)
{
	const FDefinitionUseWords& Words = *Context.GetQueryData<FDefinitionUseWords>();
	for (const VerseInc::CExprMacroCall::CClause& Clause : Archetype.Clauses())
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& Argument : Clause.Exprs())
		{
			if (Argument->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				continue;
			}
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Argument);
			const VerseInc::CExpressionBase* Element = Definition.Element().Get();
			const VerseInc::CExpressionBase* Value = Definition.Value().Get();
			if (Element == nullptr || Value == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				continue;
			}
			const uLang::CUTF8StringView Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element)._Symbol.GetText();
			if (!OutMarkers.DiscontinuedAtFNVersion.IsSet() && Name == Words.DiscontinuedAtFNVersion.ToStringView())
			{
				if (!IsLiteral(*Value))
				{
					// TODO: a value that is no literal, which the analysis of the archetype makes one of or reports
					return false;
				}

				// A literal that is no integer, or one out of range, which is an error, is no version
				const VerseInc::CExprNumber* Number = Value->GetNodeType() == VerseInc::EAstNodeType::Literal_Number ? &static_cast<const VerseInc::CExprNumber&>(*Value) : nullptr;
				if (Number != nullptr && !Number->_bIsFloat && !Number->_bOverflowed)
				{
					OutMarkers.DiscontinuedAtFNVersion = Number->_Magnitude;
				}
			}
			else if (!OutMarkers.Message.IsSet() && Name == Words.Message.ToStringView())
			{
				if (!IsLiteral(*Value))
				{
					// TODO: as above
					return false;
				}

				// A literal that is no string, and the empty string, is no message
				if (Value->GetNodeType() == VerseInc::EAstNodeType::Literal_String && !static_cast<const VerseInc::CExprString&>(*Value)._String.IsEmpty())
				{
					OutMarkers.Message = static_cast<const VerseInc::CExprString&>(*Value)._String;
				}
			}
		}
	}
	return true;
}

// The markers of the attributes of Definition, a member of the source, a built-in definition or the `module{..}` of a part.
// False if not handled.
static bool GetDefinitionUseMarkers(const FDefinitionUse& Use, const TQueryHandle<FDefinition>& DefinitionHandle, FUseMarkers& OutMarkers)
{
	IQueryContext& Context = Use.Context;
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (IsBuiltIn(Definition))
	{
		for (const FBuiltInAttribute& Attribute : Definition.BuiltIn.Get()->Attributes)
		{
			if (Attribute.Class == Table.DeprecatedClass || Attribute.Class == Table.ExperimentalClass)
			{
				// TODO: a built-in definition that is deprecated or experimental (ForEachAttributeSource,
				// LegacyDefinition.cpp:132-152): the table has none
				return false;
			}
		}
		return true;
	}
	if (IsLocal(Definition) || IsFunctionMember(Definition))
	{
		// The attributes of a parameter are never analyzed, and a local has none of the two (AnalyzeLocalDefinitionAttributes)
		return true;
	}

	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Use.Project, DefinitionHandle).Get();
	if (Attributes.bNotHandled)
	{
		return false;
	}
	for (const FDefinitionAttribute& Attribute : Attributes.Attributes)
	{
		const VerseInc::CExpressionBase* Expression = SAstNodeRef{Definition.Node.Member, Attribute.Node}.Get();
		const VerseInc::CExprMacroCall* Archetype = Expression != nullptr && Expression->GetNodeType() == VerseInc::EAstNodeType::MacroCall ? static_cast<const VerseInc::CExprMacroCall*>(Expression) : nullptr;

		if (Attribute.bNotHandled)
		{
			// A call, `@f(..)`, is of the class `f` returns, or of no class where the call is an error (IsAttributeClassImpl
			// of the result type of the call): it is neither of the two where `f` returns another class
			const TQueryHandle<FDefinition>& ReturnClass = Attribute.CalleeReturnClass;
			if (ReturnClass.Identity.IsZero()
				|| (IsBuiltIn(*ReturnClass.Get()) && (ReturnClass.Get()->BuiltIn == Table.DeprecatedClass || ReturnClass.Get()->BuiltIn == Table.ExperimentalClass)))
			{
				// TODO: an attribute whose class is not handled (DefinitionAttributesQuery), and a call of a function that
				// returns one of the two classes: with the arguments of the call
				return false;
			}
			continue;
		}
		const bool bDeprecated = IsAttributeClass(Attribute, Table.DeprecatedClass);
		const bool bExperimental = IsAttributeClass(Attribute, Table.ExperimentalClass);

		if (bDeprecated && !OutMarkers.bDeprecated)
		{
			// As FindAttribute: the first one has the arguments
			OutMarkers.bDeprecated = true;
			if (Archetype != nullptr && !ReadDeprecatedArguments(Context, *Archetype, OutMarkers))
			{
				return false;
			}
		}
		OutMarkers.bExperimental = OutMarkers.bExperimental || bExperimental;
	}
	return true;
}

// As the attributes of the prototype of Definition, one of the chain from a definition outwards: of a module those of its
// first explicit `module{..}` definition (AnalyzeMacroCall_Module, LSA:5207-5240). False if not handled.
static bool GetUseMarkers(const FDefinitionUse& Use, const TQueryHandle<FDefinition>& DefinitionHandle, FUseMarkers& OutMarkers)
{
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (!IsModule(Definition))
	{
		return GetDefinitionUseMarkers(Use, DefinitionHandle, OutMarkers);
	}
	const FModulePart* NodePart = nullptr;
	if (!GetModuleNodePart(*Definition.Module.Get(), NodePart))
	{
		// Which definition is the first explicit one is not known
		return false;
	}
	return NodePart == nullptr || !NodePart->bExplicitDefinition || GetDefinitionUseMarkers(Use, NodePart->Definition, OutMarkers);
}

// What a walk from a definition outwards found
struct FUseMarkerSources
{
	// As ResolveDeprecatedUsage (LegacyDeprecatedAttributeUtils.cpp:136-154): the source with the earliest cutoff, of ties
	// and of sources with none the nearest. Null if none is deprecated.
	TQueryHandle<FDefinition> DeprecatedSource;
	FUseMarkers Deprecated;

	// As GetExperimentalSource: the nearest. Null if none is experimental.
	TQueryHandle<FDefinition> ExperimentalSource;
};

// As ForEachAttributeSource (LegacyDefinition.cpp:132-152) from Root outwards. False if not handled.
static bool GetUseMarkerSources(const FDefinitionUse& Use, const TQueryHandle<FDefinition>& Root, FUseMarkerSources& OutSources)
{
	for (TQueryHandle<FDefinition> Current = Root; !Current.Identity.IsZero(); Current = GetEnclosingDefinition(Use.Context, Use.Project, *Current.Get()))
	{
		FUseMarkers Markers;
		if (!GetUseMarkers(Use, Current, Markers))
		{
			return false;
		}
		if (Markers.bDeprecated)
		{
			const bool bIsEarlierCutoff = Markers.DiscontinuedAtFNVersion.IsSet()
				&& (!OutSources.Deprecated.DiscontinuedAtFNVersion.IsSet() || Markers.DiscontinuedAtFNVersion.GetValue() < OutSources.Deprecated.DiscontinuedAtFNVersion.GetValue());
			if (OutSources.DeprecatedSource.Identity.IsZero() || bIsEarlierCutoff)
			{
				OutSources.DeprecatedSource = Current;
				OutSources.Deprecated = Markers;
			}
		}
		if (Markers.bExperimental && OutSources.ExperimentalSource.Identity.IsZero())
		{
			OutSources.ExperimentalSource = Current;
		}
	}
	return true;
}

// As GetDefiningPackage (LegacyDeprecatedUsageTelemetryInjection.cpp:24-43): the package that declares Definition. A
// module is declared by the package of its first part that has one. Null if there is none.
static TQueryHandle<FDesugaredPackage> GetDefiningPackage(const FDefinition& Definition)
{
	if (IsModule(Definition))
	{
		for (const FModulePart& Part : Definition.Module.Get()->Parts)
		{
			if (!Part.Package.Identity.IsZero())
			{
				return Part.Package;
			}
		}
		return TQueryHandle<FDesugaredPackage>();
	}
	return Definition.Scope.Identity.IsZero() ? TQueryHandle<FDesugaredPackage>() : Definition.Scope.Get()->Package;
}

// As MakePropagationClause (LSA:13379-13392): where the marker is of a definition around Leaf
static bool MakePropagationClause(IQueryContext& Context, const TQueryHandle<FDefinition>& Leaf, const TQueryHandle<FDefinition>& Source, uLang::CUTF8String& OutClause)
{
	OutClause = uLang::CUTF8String();
	if (Source.Identity.IsZero() || Source == Leaf)
	{
		return true;
	}
	const char* KindWord = nullptr;
	if (!GetDefinitionKindString(Context, *Source.Get(), KindWord))
	{
		return false;
	}
	OutClause = uLang::CUTF8String(" (via enclosing %s '%s')", KindWord, GetQualifiedName(*Source.Get()).AsCString());
	return true;
}

bool ValidateDefinitionUseOrOverride(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& DefinitionHandle,
	const TQueryHandle<FDefinition>& OverridingDefinition)
{
	IQueryContext& Context = Use.Context;

	TQueryHandle<FDefinition> DefinitionAccessibilityRoot;
	if (!GetUseAccessibilityRoot(Use, DefinitionHandle, DefinitionAccessibilityRoot))
	{
		// TODO: a candidate or a link that is not handled (OverrideCandidatesQuery, OverrideLinksQuery)
		return false;
	}
	FUseMarkerSources Sources;
	if (!GetUseMarkerSources(Use, DefinitionAccessibilityRoot, Sources))
	{
		return false;
	}
	const bool bIsDeprecated = !Sources.DeprecatedSource.Identity.IsZero();
	const bool bIsExperimental = !Sources.ExperimentalSource.Identity.IsZero();
	if (!bIsDeprecated && !bIsExperimental)
	{
		return true;
	}

	const TQueryHandle<FDesugaredPackage>& Package = Use.Scope.Get()->Package;
	if (Package.Identity.IsZero())
	{
		// TODO: a scope in no package: no use is analyzed from one
		return false;
	}
	const VerseLegacy::CSourcePackage::SSettings& PackageSettings = Package.Get()->Settings.Get()->Settings;

	bool bAllowDeprecated = false;
	bool bAllowExperimental = PackageSettings._bAllowExperimental;

	// As _Context._EnclosingDefinitions: each class, enumeration, union and function the scope is in, and those the use says
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> EnclosingDefinitions;
	for (TQueryHandle<FScope> Scope = Use.Scope; !Scope.Identity.IsZero(); Scope = Scope.Get()->Parent)
	{
		const FScope& ScopeData = *Scope.Get();
		if (ScopeData.Kind == EScopeKind::Function)
		{
			EnclosingDefinitions.AddUnique(ScopeData.Function);
		}
		else if (ScopeData.Kind == EScopeKind::Class || ScopeData.Kind == EScopeKind::Enumeration || ScopeData.Kind == EScopeKind::Union)
		{
			EnclosingDefinitions.AddUnique(ScopeData.Type);
		}
	}
	for (const TQueryHandle<FDefinition>& Enclosing : Use.EnclosingDefinitions)
	{
		EnclosingDefinitions.AddUnique(Enclosing);
	}
	for (const TQueryHandle<FDefinition>& UsingDefinition : EnclosingDefinitions)
	{
		TQueryHandle<FDefinition> UsingDefinitionAccessibilityRoot;
		if (!GetUseAccessibilityRoot(Use, UsingDefinition, UsingDefinitionAccessibilityRoot))
		{
			return false;
		}
		if (UsingDefinitionAccessibilityRoot != DefinitionAccessibilityRoot || UsingDefinition == DefinitionHandle)
		{
			FUseMarkerSources UsingSources;
			if (!GetUseMarkerSources(Use, UsingDefinitionAccessibilityRoot, UsingSources))
			{
				return false;
			}
			bAllowExperimental = bAllowExperimental || !UsingSources.ExperimentalSource.Identity.IsZero();
			bAllowDeprecated = bAllowDeprecated || !UsingSources.DeprecatedSource.Identity.IsZero();
		}
	}

	// The definition that overrides shares its first definition with what it overrides, so the loop above skips it. An
	// override cannot have the marker itself, so a package of the API implements its deprecated members with no warning.
	if (!OverridingDefinition.Identity.IsZero())
	{
		FUseMarkerSources OverridingSources;
		if (!GetUseMarkerSources(Use, OverridingDefinition, OverridingSources))
		{
			return false;
		}
		const TQueryHandle<FDesugaredPackage>& OverridingPackage = OverridingDefinition.Get()->Scope.Get()->Package;
		bAllowDeprecated = bAllowDeprecated || !OverridingSources.DeprecatedSource.Identity.IsZero()
			|| (!OverridingPackage.Identity.IsZero() && VerseLegacy::IsAPIScope(OverridingPackage.Get()->Settings.Get()->Settings._VerseScope));
	}

	// The uses in a user package that the legacy compiler tracks for the build's statistics: of an experimental definition
	// here (LSA:13466-13475), and of a definition an API package deprecates where it walks the references of the analyzed
	// program (CDeprecatedUsageTelemetryInjection::RecordIfRelevant), against the build's current version and not the package's.
	// The walk reports no enumerator (Literal_Enum, LegacyDefinitionReferenceVisitor.cpp:164).
	if (Use.Glitches != nullptr && (PackageSettings._VerseScope == VerseLegacy::EVerseScope::PublicUser || PackageSettings._VerseScope == VerseLegacy::EVerseScope::InternalUser))
	{
		if (bIsExperimental)
		{
			Use.Glitches->Uses.Add(FTrackedUse{ETrackedUse::Experimental, DefinitionAccessibilityRoot});
		}
		const TQueryHandle<FDesugaredPackage> DefiningPackage = GetDefiningPackage(*DefinitionAccessibilityRoot.Get());
		if (bIsDeprecated && DefinitionHandle.Get()->Kind != EDeclarationKind::Enumerator && !DefiningPackage.Identity.IsZero()
			&& VerseLegacy::IsAPIScope(DefiningPackage.Get()->Settings.Get()->Settings._VerseScope))
		{
			const bool bIsDiscontinued = Sources.Deprecated.DiscontinuedAtFNVersion.IsSet() && Use.Project.Get()->CurrentFNVersion >= Sources.Deprecated.DiscontinuedAtFNVersion.GetValue();
			Use.Glitches->Uses.Add(FTrackedUse{bIsDiscontinued ? ETrackedUse::Discontinued : ETrackedUse::Deprecated, DefinitionAccessibilityRoot});
		}
	}

	const uint32 PackageFNVersion = Package.Get()->UploadedAtFNVersion;
	const bool bIsAtOrAboveCutoff = bIsDeprecated && Sources.Deprecated.DiscontinuedAtFNVersion.IsSet() && PackageFNVersion >= Sources.Deprecated.DiscontinuedAtFNVersion.GetValue();

	// A `using` with `@deprecated` acknowledges the deprecated modules it names (_AcknowledgedDeprecatedUsingNodes,
	// LSA:13355-13371)
	bAllowDeprecated = bAllowDeprecated || Use.bAcknowledgedDeprecatedUsing;

	const uLang::CUTF8String QualifiedName = GetQualifiedName(*DefinitionHandle.Get());
	bool bReported = true;
	if (bIsDeprecated && (bIsAtOrAboveCutoff || !bAllowDeprecated))
	{
		uLang::CUTF8String PropagationClause;
		if (!MakePropagationClause(Context, DefinitionAccessibilityRoot, Sources.DeprecatedSource, PropagationClause))
		{
			return false;
		}
		const TOptional<uLang::CUTF8String>& DeprecatedMessage = Sources.Deprecated.Message;
		const TOptional<uint64>& DiscontinuedAtFNVersion = Sources.Deprecated.DiscontinuedAtFNVersion;
		uLang::CUTF8String DiagText;
		if (bIsAtOrAboveCutoff)
		{
			// The version the cutoff was compared against
			const uLang::CUTF8String PackageFNVersionText = PackageFNVersion == VerseLegacy::VerseFN::UploadedAtFNVersion::Latest ? uLang::CUTF8String("Latest") : uLang::CUTF8String("%u", PackageFNVersion);
			DiagText = DeprecatedMessage.IsSet()
				? uLang::CUTF8String("'%s'%s is discontinued at FN version %llu and cannot be used at or above that version (this package is at FN version %s): %s", QualifiedName.AsCString(),
					PropagationClause.AsCString(), static_cast<unsigned long long>(DiscontinuedAtFNVersion.GetValue()), PackageFNVersionText.AsCString(), DeprecatedMessage.GetValue().AsCString())
				: uLang::CUTF8String("'%s'%s is discontinued at FN version %llu and cannot be used at or above that version (this package is at FN version %s).", QualifiedName.AsCString(),
					PropagationClause.AsCString(), static_cast<unsigned long long>(DiscontinuedAtFNVersion.GetValue()), PackageFNVersionText.AsCString());
		}
		else if (DiscontinuedAtFNVersion.IsSet())
		{
			DiagText = DeprecatedMessage.IsSet()
				? uLang::CUTF8String("'%s'%s is deprecated and will be discontinued at FN version %llu: %s", QualifiedName.AsCString(), PropagationClause.AsCString(),
					static_cast<unsigned long long>(DiscontinuedAtFNVersion.GetValue()), DeprecatedMessage.GetValue().AsCString())
				: uLang::CUTF8String("'%s'%s is deprecated and will be discontinued at FN version %llu.", QualifiedName.AsCString(), PropagationClause.AsCString(),
					static_cast<unsigned long long>(DiscontinuedAtFNVersion.GetValue()));
		}
		else
		{
			DiagText = DeprecatedMessage.IsSet()
				? uLang::CUTF8String("'%s'%s is deprecated: %s", QualifiedName.AsCString(), PropagationClause.AsCString(), DeprecatedMessage.GetValue().AsCString())
				: uLang::CUTF8String("'%s'%s is deprecated", QualifiedName.AsCString(), PropagationClause.AsCString());
		}
		bReported = Report(Use, Node, bIsAtOrAboveCutoff ? VerseLegacy::EDiagnostic::ErrSemantic_UseOfDiscontinuedDefinition : VerseLegacy::EDiagnostic::WarnSemantic_UseOfDeprecatedDefinition, MoveTemp(DiagText));
	}

	if (bIsExperimental && !bAllowExperimental)
	{
		uLang::CUTF8String PropagationClause;
		if (!MakePropagationClause(Context, DefinitionAccessibilityRoot, Sources.ExperimentalSource, PropagationClause))
		{
			return false;
		}
		bReported = Report(Use, Node, VerseLegacy::EDiagnostic::WarnSemantic_UseOfExperimentalDefinition,
			uLang::CUTF8String("'%s'%s is experimental, and its use will prevent you from publishing your project.", QualifiedName.AsCString(), PropagationClause.AsCString())) && bReported;
	}

	return bReported;
}

bool IsDeprecatedIncludingEnclosing(const FDefinitionUse& Use, const TQueryHandle<FDefinition>& Definition, bool& bOutDeprecated)
{
	FUseMarkerSources Sources;
	if (!GetUseMarkerSources(Use, Definition, Sources))
	{
		return false;
	}
	bOutDeprecated = !Sources.DeprecatedSource.Identity.IsZero();
	return true;
}

bool RequireNoAttributeFunction(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& Function, const TQueryHandle<FType>& ReturnType)
{
	// No glitch of the unknown type, which is no class
	const FClassType* Class = ReturnType.Get()->As<FClassType>();
	if (Class == nullptr)
	{
		return true;
	}

	// As SemanticTypeUtils::IsAttributeType (LegacySemanticTypes.cpp:5094-5105): a built-in class is `attribute` or has it
	// as its super class (FBuiltInDefinition::Super)
	switch (Class->Definition.Declaration.Identity.IsZero() ? ESpecifier::Yes : IsAttributeType(Use.Context, Use.Project, Class->Definition.Declaration))
	{
	case ESpecifier::No:
		return true;
	case ESpecifier::Yes:
		break;
	case ESpecifier::NotHandled:
	default:
		// TODO: a return type whose super classes are not handled
		return false;
	}
	const FDefinition& Named = *Function.Get();
	return Report(Use, Node, VerseLegacy::EDiagnostic::ErrSemantic_IncorrectUseOfAttributeType,
		uLang::CUTF8String("The identifier '%s' is an attribute, not a function", (IsBuiltIn(Named) ? Named.BuiltIn.Get()->Name : Named.Name).AsCString()));
}

bool RequireNoAttributeClass(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& Class)
{
	// As SemanticTypeUtils::IsAttributeType (LegacySemanticTypes.cpp:5094-5105)
	switch (IsAttributeType(Use.Context, Use.Project, Class))
	{
	case ESpecifier::No:
		return true;
	case ESpecifier::Yes:
		break;
	case ESpecifier::NotHandled:
	default:
		// TODO: a class whose super classes are not handled
		return false;
	}
	return Report(Use, Node, VerseLegacy::EDiagnostic::ErrSemantic_IncorrectUseOfAttributeType, uLang::CUTF8String("The identifier '%s' is an attribute, not a class", Class.Get()->Name.AsCString()));
}

bool RequireUsable(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& Definition)
{
	// Both are made whatever the other reports
	const bool bAccessHandled = RequireAccessible(Use, Node, Definition);
	const bool bUseHandled = ValidateDefinitionUseOrOverride(Use, Node, Definition);
	return bAccessHandled && bUseHandled;
}

bool RequireUsableNames(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Expression)
{
	if (Expression.GetNodeType() == VerseInc::EAstNodeType::Literal_Path)
	{
		return true;
	}
	if (Expression.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// TODO: any other expression on the left of a dot or as a qualifier, which the caller analyzes or does not handle
		return false;
	}

	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Expression);
	bool bHandled = true;
	if (Identifier.Qualifier())
	{
		bHandled = RequireUsableQualifier(Use, *Identifier.Qualifier()) && bHandled;
	}
	if (Identifier.Context())
	{
		bHandled = RequireUsableNames(Use, *Identifier.Context()) && bHandled;
	}

	const FIdentifierLookup Lookup = LookupIdentifier(Use.Context, Use.Scope, Identifier);
	if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition)
	{
		// TODO: a name that is not one definition: what the legacy analyzer reports of it
		return false;
	}
	return RequireUsable(Use, Identifier, Lookup.Resolved.Definition) && bHandled;
}

bool RequireUsableScopedModules(const FDefinitionUse& Use, FLookupNameFunction LookupNameFunction, const VerseInc::CExprMacroCall& MacroCall)
{
	TArray<FScopedModuleName> Names;
	GetScopedModuleNames(Use.Context, Use.Scope, LookupNameFunction, MacroCall, Names);

	bool bHandled = true;
	for (const FScopedModuleName& Name : Names)
	{
		if (Name.Identifier->Qualifier())
		{
			bHandled = RequireUsableQualifier(Use, *Name.Identifier->Qualifier()) && bHandled;
		}
		if (Name.Identifier->Context())
		{
			bHandled = RequireUsableNames(Use, *Name.Identifier->Context()) && bHandled;
		}
		bHandled = RequireUsable(Use, *Name.Identifier, Name.Definition) && bHandled;
	}
	return bHandled;
}

bool RequireUsableQualifier(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Qualifier)
{
	const int32 NumUses = Use.Glitches != nullptr ? Use.Glitches->Uses.Num() : 0;
	const bool bHandled = RequireUsableNames(Use, Qualifier);
	if (Use.Glitches != nullptr)
	{
		RemoveDeprecatedUses(*Use.Glitches, NumUses);
	}
	return bHandled;
}
