// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/AvailableQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Math/UnrealMathUtility.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - a member of a class, struct or interface and an enumerator have what their own attributes say, and a class or interface
//     around a definition gives its version only where there is none yet
// 3 - of a module whose first explicit definition is not known, the version each explicit definition says, or none where
//     they differ
static constexpr uint32 GDefinitionAvailableVersionQueryVersion = 3;

struct FAvailableWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// `available`, the name of the attribute's class
	FOffsetString AvailableClass;

	// `MinUploadedAtFNVersion`, the name of its argument
	FOffsetString MinUploadedAtFNVersion;

	// `scoped`, the macro of a scoped level
	FOffsetString ScopedMacro;
};
NESS_REFLECT_STRUCT(, FAvailableWords, void, AvailableClass, MinUploadedAtFNVersion, ScopedMacro);

// As _availableClass and _IntrinsicSymbols._MinUploadedAtFNVersion of the legacy compiler (LegacySemanticProgram.cpp:1139, :222)
static FAvailableWords MakeAvailableWords()
{
	FAvailableWords Words;
	Words.AvailableClass = "available";
	Words.MinUploadedAtFNVersion = "MinUploadedAtFNVersion";
	Words.ScopedMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Scoped));
	return Words;
}

void AddAvailableWords(FQueryRegistration& Registration)
{
	Registration.AddData(MakeAvailableWords());
}

static void RegisterAvailableQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&DefinitionAvailableVersionQuery, "DefinitionAvailableVersionQuery")
		.AddVersion(GDefinitionAvailableVersionQueryVersion);
	AddAvailableWords(Registration);
	AddTypeDeclarationWords(Registration);
}
static const FQueryRegistrar GAvailableQueriesRegistrar(&RegisterAvailableQueries);

// As GetAvailableAttributeVersion of an expression of the attribute (LegacyAvailableAttributeUtils.cpp:48-91):
// `MinUploadedAtFNVersion := <integer>`
static FAvailableVersion GetArgumentVersion(const FAvailableWords& Words, const VerseInc::CExpressionBase& Expression)
{
	FAvailableVersion Version;
	if (Expression.GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return Version;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Expression);
	if (!Definition.Element() || !VerseInc::IsPlainIdentifier(*Definition.Element(), Words.MinUploadedAtFNVersion))
	{
		return Version;
	}

	// TODO: a value that is no literal gives no version, and ErrSemantic_Unsupported is reported where the attribute is
	// analyzed: attribute arguments
	if (!Definition.Value() || Definition.Value()->GetNodeType() != VerseInc::EAstNodeType::Literal_Number)
	{
		return Version;
	}
	const VerseInc::CExprNumber& Number = static_cast<const VerseInc::CExprNumber&>(*Definition.Value());
	if (Number._bIsFloat || Number._bOverflowed)
	{
		return Version;
	}
	Version.bHasVersion = true;
	Version.Version = Number._Magnitude;
	return Version;
}

// As IsAttributeHack of the class `available` and GetAvailableAttributeVersion of Attribute. bOutAvailable: it is of the class,
// whether it has a version or not.
static FAvailableVersion GetAttributeVersion(const FAvailableWords& Words, const VerseInc::SAttribute& Attribute, bool& bOutAvailable)
{
	const VerseInc::CExpressionBase& Expression = *Attribute._Expression;
	if (Expression.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
	{
		const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Expression);
		if (!VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.AvailableClass))
		{
			return FAvailableVersion();
		}
		bOutAvailable = true;
		for (const VerseInc::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& Argument : Clause.Exprs())
			{
				const FAvailableVersion Version = GetArgumentVersion(Words, *Argument);
				if (Version.bHasVersion)
				{
					return Version;
				}
			}
		}
		return FAvailableVersion();
	}
	if (VerseInc::IsPlainIdentifier(Expression, Words.AvailableClass))
	{
		// The class with no archetype: "@available attribute is malformed"
		bOutAvailable = true;
	}
	return FAvailableVersion();
}

// As FindAttributeHack of the class `available` among the attributes of Attributed, and GetAvailableAttributeVersion of the
// one found (LegacyAvailableAttributeUtils.cpp:94-128). bOutFound: an attribute is found, whether it has a version or not.
// TODO: the legacy compiler matches the attribute by its name until it is analyzed and by its class after (IsIdentifierHack,
// LegacyAttributable.cpp:11-48; a module keeps the version it had by name, LSA:5207-5220). Where `available` means another
// definition from the attribute's scope, as data of that name in its module, the analyzed attribute is not of the class
// and gives no version: the definition is found, and is not found here. The class is a lookup of the name, which comes
// back here through the gate of the lookup.
static FAvailableVersion FindAvailableAttributeVersion(const FAvailableWords& Words, const VerseInc::CExpressionBase& Attributed, bool& bOutFound)
{
	for (const VerseInc::SAttribute& Attribute : Attributed._Attributes)
	{
		const FAvailableVersion Version = GetAttributeVersion(Words, Attribute, bOutFound);
		if (bOutFound)
		{
			return Version;
		}
	}
	return FAvailableVersion();
}

FAvailableVersion GetSuperTypeAvailableVersion(IQueryContext& Context, const VerseInc::CExpressionBase& SuperType)
{
	// The first attribute of the class that says a version: one that says none is passed over (LSA:6228-6238)
	const FAvailableWords& Words = *Context.GetQueryData<FAvailableWords>();
	for (const VerseInc::SAttribute& Attribute : SuperType._Attributes)
	{
		bool bAvailable = false;
		const FAvailableVersion Version = GetAttributeVersion(Words, Attribute, bAvailable);
		if (Version.bHasVersion)
		{
			return Version;
		}
	}
	return FAvailableVersion();
}

uint64 GetSuperTypeContextVersion(const TQueryHandle<FDesugaredPackage>& Package)
{
	const bool bUserPackage = !Package.Identity.IsZero() && !VerseLegacy::IsAPIScope(Package.Get()->Settings.Get()->Settings._VerseScope);
	return bUserPackage ? Package.Get()->UploadedAtFNVersion : MAX_uint64;
}

// The version of the attributes of the name of DefinitionNode, then of the definition
static FAvailableVersion GetDefinitionNodeVersion(const FAvailableWords& Words, const VerseInc::CExprDefinition& DefinitionNode, bool bNameAlone)
{
	bool bFound = false;
	FAvailableVersion Version;
	if (const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(DefinitionNode))
	{
		Version = FindAvailableAttributeVersion(Words, *Name, bFound);
	}
	if (!bFound && !bNameAlone)
	{
		Version = FindAvailableAttributeVersion(Words, DefinitionNode, bFound);
	}
	return Version;
}

FAvailableVersion GetModuleDefinitionAvailableVersion(IQueryContext& Context, const VerseInc::CExprDefinition& Definition, bool bWithName)
{
	const FAvailableWords& Words = *Context.GetQueryData<FAvailableWords>();
	bool bFound = false;
	return bWithName ? GetDefinitionNodeVersion(Words, Definition, false) : FindAvailableAttributeVersion(Words, Definition, bFound);
}

FAvailableVersion GetOwnAvailableVersion(IQueryContext& Context, const TQueryHandle<FDefinition>& DefinitionHandle)
{
	const FAvailableWords& Words = *Context.GetQueryData<FAvailableWords>();
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (IsBuiltIn(Definition))
	{
		// As AddAvailableAttribute of PopulateCoreAPI makes it: an archetype of the class
		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		for (const FBuiltInAttribute& Attribute : Definition.BuiltIn.Get()->Attributes)
		{
			if (Attribute.Class == Table.AvailableClass)
			{
				FAvailableVersion Version;
				for (const FBuiltInAttributeArgument& Argument : Attribute.Arguments)
				{
					if (Argument.Name == Words.MinUploadedAtFNVersion)
					{
						Version.bHasVersion = true;
						Version.Version = static_cast<uint64>(Argument.Value);
						break;
					}
				}
				return Version;
			}
		}
		return FAvailableVersion();
	}

	if (IsModule(Definition))
	{
		// As CModule::GetEarlyAvailableVersion: of the access attributes of its first explicit `module{..}` definition, those of
		// the name before those of the definition (AnalyzeMacroCall_Module, LSA:5207-5220). A directory has no attributes.
		const auto GetPartVersion = [&Words](const FModulePart& Part)
		{
			const VerseInc::CExpressionBase* Node = Part.Definition.Get()->Node.Get();
			if (Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				return FAvailableVersion();
			}
			return GetDefinitionNodeVersion(Words, static_cast<const VerseInc::CExprDefinition&>(*Node), false);
		};

		const FModuleParts& Module = *Definition.Module.Get();
		const FModulePart* NodePart = nullptr;
		if (!GetModuleNodePart(Module, NodePart))
		{
			// Which explicit definition is the first is not known: the version is known where each of them says the same
			FAvailableVersion Version;
			bool bAny = false;
			for (const FModulePart& Part : Module.Parts)
			{
				if (Part.Definition.Identity.IsZero() || !Part.bExplicitDefinition)
				{
					continue;
				}
				const FAvailableVersion PartVersion = GetPartVersion(Part);
				if (bAny && (PartVersion.bHasVersion != Version.bHasVersion || PartVersion.Version != Version.Version))
				{
					// TODO: the version of the definition the legacy compiler comes to first (LSA:5207-5220, 4368-4386). The
					// version has no not handled answer: every lookup reads it (IsDefinitionVisibleFromPackage).
					return FAvailableVersion();
				}
				Version = PartVersion;
				bAny = true;
			}
			return Version;
		}
		return NodePart != nullptr && NodePart->bExplicitDefinition ? GetPartVersion(*NodePart) : FAvailableVersion();
	}

	if (IsFunctionMember(Definition))
	{
		// Attributes are not allowed on a parameter, and are never analyzed (LSA:9108-9118)
		return FAvailableVersion();
	}

	const VerseInc::CExpressionBase* Node = Definition.Node.Get();
	const FScope& Scope = *Definition.Scope.Get();
	if (Scope.Kind == EScopeKind::Enumeration)
	{
		// An enumerator has the attributes of its name (AnalyzeMacroCall_Enum, LSA:6929)
		bool bFound = false;
		return Node != nullptr ? FindAvailableAttributeVersion(Words, *Node, bFound) : FAvailableVersion();
	}

	// A member of a class, struct or interface: a function or a data definition, as TypeMembersQuery lists it
	const bool bClassMember = Scope.Kind == EScopeKind::Class
		&& (Definition.Kind == EDeclarationKind::Function || (Definition.Kind == EDeclarationKind::Data && GetDataMemberName(Definition) != nullptr));

	EDefinitionKind Kind = EDefinitionKind::Data;
	if ((!IsModuleOrSnippet(Scope) && !bClassMember) || Node == nullptr || Node->GetNodeType() != VerseInc::EAstNodeType::Definition
		|| !GetDefinitionKind(Context, Definition, Kind))
	{
		// TODO: a `union`, the function of a `type{..}`, and the forms the legacy compiler makes no definition of, in a class too
		return FAvailableVersion();
	}

	// Data has the attributes of its definition from where it is made (LSA:21500), and those of its name with them once they
	// are analyzed. Every other kind has its access attributes, of which `available` is one by its name (SeparateAccessAttributes).
	// A scoped level has those of its name alone (LSA:8275-8292).
	const VerseInc::CExprMacroCall* MacroCall = Kind == EDefinitionKind::Class ? GetTypeMacroCall(Definition) : nullptr;
	const bool bScopedLevel = MacroCall != nullptr && VerseInc::IsPlainIdentifier(*MacroCall->Name(), Words.ScopedMacro);
	return GetDefinitionNodeVersion(Words, static_cast<const VerseInc::CExprDefinition&>(*Node), bScopedLevel);
}

void DefinitionAvailableVersionQuery(IQueryContext& Context, TOutputHandle<FAvailableVersion> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	// As CalculateLookupAvailableAttributeVersion (LegacyAvailableAttributeUtils.cpp:198-226): each scope around the definition
	// that is a definition
	FAvailableVersion Result = GetOwnAvailableVersion(Context, Definition);
	for (TQueryHandle<FDefinition> Enclosing = GetEnclosingDefinition(Context, Project, *Definition.Get()); !Enclosing.Identity.IsZero();
		 Enclosing = GetEnclosingDefinition(Context, Project, *Enclosing.Get()))
	{
		const FAvailableVersion ScopeVersion = GetOwnAvailableVersion(Context, Enclosing);
		if (!ScopeVersion.bHasVersion)
		{
			continue;
		}

		// As Scope->GetKind() == CScope::EKind::Class: a class, struct or interface gives its version only where there is none
		// yet. The class of a parametric type has no attributes (LSA:5584), and its function is no such scope.
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const FDefinition& EnclosingDefinition = *Enclosing.Get();
		if (IsSourceMember(EnclosingDefinition) && EnclosingDefinition.Kind != EDeclarationKind::Function && GetClassMacroCall(Context, EnclosingDefinition, ClassKind) != nullptr)
		{
			if (!Result.bHasVersion)
			{
				Result = ScopeVersion;
			}
			continue;
		}

		Result.Version = FMath::Max(Result.bHasVersion ? Result.Version : 0, ScopeVersion.Version);
		Result.bHasVersion = true;
	}

	OutHandle.Finalize(MoveTemp(Result));
}

uint64 GetCombinedAvailableVersion(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition)
{
	// As CalculateCombinedAvailableAttributeVersion (LegacyAvailableAttributeUtils.cpp:158-190): each scope around the
	// definition that is a definition. The class of a parametric type has no attributes (LSA:5584).
	uint64 Result = 0;
	for (TQueryHandle<FDefinition> DefinitionIt = Definition; !DefinitionIt.Identity.IsZero(); DefinitionIt = GetEnclosingDefinition(Context, Project, *DefinitionIt.Get()))
	{
		const FAvailableVersion Version = GetOwnAvailableVersion(Context, DefinitionIt);
		if (Version.bHasVersion)
		{
			Result = FMath::Max(Result, Version.Version);
		}
	}
	return Result;
}

// As Definition._EnclosingScope.GetPackage() (LegacySemanticScope.cpp:210-224). Null where the scope is in no package.
TQueryHandle<FDesugaredPackage> GetEnclosingScopePackage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition)
{
	if (IsModule(Definition))
	{
		// The module it is in, which has the package that made it: that of its first part. The program has none.
		const FModuleParts& Parts = *Definition.Module.Get();
		const uLang::CUTF8String ParentPath = GetParentModulePath(Parts.Path);
		if (ParentPath.IsEmpty())
		{
			return TQueryHandle<FDesugaredPackage>();
		}
		const FModuleParts& Parent = *Context.Execute(ModulePartsQuery, Project, Parts.Root, ParentPath).Get();
		return Parent.Parts.Num() > 0 ? Parent.Parts[0].Package : TQueryHandle<FDesugaredPackage>();
	}
	if (IsBuiltIn(Definition))
	{
		// The built-in part of its module, of the legacy compiler's own package, which is no package of the project
		return TQueryHandle<FDesugaredPackage>();
	}
	return Definition.Scope.Get()->Package;
}

// The legacy compiler matches an analyzed attribute by its class (IsIdentifierHack, LegacyAttributable.cpp:11-48)
// TODO: read the attribute's resolved class once a query answers it
bool IsAvailableVersionByName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Start)
{
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	for (TQueryHandle<FDefinition> DefinitionIt = Start; !DefinitionIt.Identity.IsZero(); DefinitionIt = GetEnclosingDefinition(Context, Project, *DefinitionIt.Get()))
	{
		// The definition that has the attributes: of a module its first explicit `module{..}` definition
		TQueryHandle<FDefinition> Attributed = DefinitionIt;
		if (IsModule(*DefinitionIt.Get()))
		{
			const FModulePart* NodePart = nullptr;
			if (!GetModuleNodePart(*DefinitionIt.Get()->Module.Get(), NodePart))
			{
				// Which definition is the first explicit one is not known
				return false;
			}
			if (NodePart == nullptr || !NodePart->bExplicitDefinition)
			{
				continue;
			}
			Attributed = NodePart->Definition;
		}
		else if (!IsSourceMember(*DefinitionIt.Get()))
		{
			// A built-in definition has the version the table says
			continue;
		}

		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Attributed).Get();
		if (Attributes.bNotHandled)
		{
			return false;
		}
		for (const FDefinitionAttribute& Attribute : Attributes.Attributes)
		{
			if (Attribute.bNotHandled)
			{
				// A call, `@f(..)`, is no `available` to the legacy compiler, which tells one by the form of its expression
				const VerseInc::CExpressionBase* NotHandledExpression = SAstNodeRef{Attributed.Get()->Node.Member, Attribute.Node}.Get();
				if (NotHandledExpression != nullptr && NotHandledExpression->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
				{
					continue;
				}

				// It may be the class written another way: with a qualifier, through an alias, as a member of its module
				return false;
			}
			if (Attribute.bName || !IsAttributeClass(Attribute, Table.AvailableClass))
			{
				continue;
			}

			// The name has to mean the built-in class where the attribute is analyzed, of an enumerator from the scope
			// its enumeration is in: with no definition of the name the legacy compiler has no version
			const FDefinition& Declaration = *Attributed.Get();
			const bool bEnumerator = Declaration.Scope.Get()->Kind == EScopeKind::Enumeration;
			const FAccessAttributes Access = bEnumerator ? FAccessAttributes() : GetAccessAttributes(Context, Attributed);
			const TQueryHandle<FScope> Scope = bEnumerator ? GetAttributeScope(Context, Declaration.Scope.Get()->Parent) : Access.Scope;
			const VerseInc::CExpressionBase* Expression = SAstNodeRef{Declaration.Node.Member, Attribute.Node}.Get();
			if (Expression == nullptr || Scope.Identity.IsZero()
				|| !MeansAccessSpecifierClass(Context, Scope, *Expression, bEnumerator ? &LookupName : Access.LookupNameFunction))
			{
				return false;
			}
		}
	}
	return true;
}

bool IsDefinitionVisibleFromPackage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const TQueryHandle<FDesugaredPackage>& PackageHandle)
{
	// As IsDefinitionVisibleFromPackage (LegacyAvailableAttributeUtils.cpp:238-252)
	const FDesugaredPackage& Package = *PackageHandle.Get();
	if (VerseLegacy::IsAPIScope(Package.Settings.Get()->Settings._VerseScope))
	{
		return true;
	}
	if (GetEnclosingScopePackage(Context, Project, *Definition.Get()) == PackageHandle)
	{
		return true;
	}

	// As IsDefinitionAvailableAtVersion
	const FAvailableVersion& Version = *Context.Execute(DefinitionAvailableVersionQuery, Project, Definition).Get();
	return !Version.bHasVersion || Version.Version <= Package.UploadedAtFNVersion;
}
