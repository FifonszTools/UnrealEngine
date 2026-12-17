// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DefinitionConflictQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

#include <cstring>

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - a conflict is reported where a function of the message cannot be described; reruns with the lookup of an identifier
// 3 - a definition of a function's scope with no value domain that is ambiguous with a `var` alone is reported as a `set`
//     that was meant
// 4 - the module of a `module{..}` definition is checked, at the definition that is the module's node; the lookup is made
//     with the qualifier of the definition's name; a module has its place among the definitions of its scope, and so has a
//     definition of the body of a `module{..}`; a module is described with the package of the module it is in;
//     a conflict of a member or a module is not handled where a function of the message cannot be described
// 5 - the key or the value of an iteration that is ambiguous with a `var` alone is reported as a `set`, by the definition
//     of the two
// 6 - a union is checked, on its macro; a variant is not
// 7 - a member of a parametric class that the class the definition is in inherits as an instance is held against the
//     definition by its type with the instance's arguments
// 8 - a function written in a body is checked as a function, and its parameters from its scope, with the locals of the root
// 9 - the module of a `module{..}` definition in a package with a compat constraint root is checked, under that root
// 10 - a type alias or a type written in a type is made after the members of every snippet of its module
// 11 - asked of a module's own definition, a module that directories alone give parts is checked, with no place
// 12 - the definition of a scoped level is a class a definition conflicts with, and is not checked itself
// 13 - a name of a function under a compat constraint root that is linked by its type is looked up with the links of
//      those functions: what such a function constrains is not found
// 14 - a parameter with a qualifier is checked, looked up with its qualifier
// 15 - a method of the class of a parametric type is checked against the extension methods of its name, with that class
//      as the type of the first parameter
// 16 - a module in one made for the built-in definitions is looked up for no package: no conflict where the lookup finds
//      the module alone
// 17 - a name whose qualifier names a type alias of the source is looked up with the nominal type the alias is
// 18 - with no qualifier where the type of that alias names a function the definition is in the class of
static constexpr uint32 GDefinitionConflictsQueryVersion = 18;

struct FDefinitionConflictWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// The name of the package the built-in definitions are of
	FOffsetString BuiltInPackage;
};
NESS_REFLECT_STRUCT(, FDefinitionConflictWords, void, BuiltInPackage);

static FDefinitionConflictWords MakeDefinitionConflictWords()
{
	FDefinitionConflictWords Words;

	// As CSemanticProgram::Initialize names it (LegacySemanticProgram.cpp:805)
	Words.BuiltInPackage = "$BuiltIn";
	return Words;
}

void AddDefinitionConflicts(FQueryRegistration& Registration)
{
	Registration.AddData(MakeDefinitionConflictWords());
}

void AddDefinitionConflictsCheck(FQueryRegistration& Registration)
{
	Registration.AddVersion(GDefinitionConflictsQueryVersion);
}

static void RegisterDefinitionConflictQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&DefinitionConflictsQuery, "DefinitionConflictsQuery");
	AddDefinitionConflictsCheck(Registration);
	AddDefinitionConflicts(Registration);
	AddIdentifierLookup(Registration);
	AddTypeRelations(Registration);
}
static const FQueryRegistrar GDefinitionConflictQueriesRegistrar(&RegisterDefinitionConflictQueries);

namespace
{
enum class EConflictAnswer : uint8
{
	No,
	Yes,
	NotHandled,
};

// Which logical scope it is, as the address of a CLogicalScope: two parts of one module are one
struct FLogicalScopeId
{
	EScopeKind Kind = EScopeKind::Program;

	// Of a module, and of a compat constraint root
	VerseLegacy::EPackageRole Root = VerseLegacy::EPackageRole::Source;

	// Of a module
	uLang::CUTF8String ModulePath;

	// Of a function, a class or an enumeration
	TQueryHandle<FDefinition> Definition;

	// Of a nested control scope of a root: its scope in the root's tree, and nothing else. -1 of any other scope.
	int32 ControlScope = -1;

	bool operator==(const FLogicalScopeId& Other) const
	{
		return Kind == Other.Kind && Root == Other.Root && ModulePath == Other.ModulePath && Definition == Other.Definition && ControlScope == Other.ControlScope;
	}
};

// As Definition._EnclosingScope.GetLogicalScope()
FLogicalScopeId GetEnclosingLogicalScope(const FDefinition& Definition)
{
	FLogicalScopeId Id;
	if (IsBuiltIn(Definition))
	{
		Id.Kind = EScopeKind::ModulePart;
		Id.ModulePath = Definition.BuiltIn.Get()->ModulePath;
	}
	else if (IsModule(Definition))
	{
		// The module it is in, or the root it is under
		Id.Root = Definition.Module.Get()->Root;
		Id.ModulePath = GetParentModulePath(Definition.Module.Get()->Path);
		if (Id.ModulePath.IsFilled())
		{
			Id.Kind = EScopeKind::ModulePart;
		}
		else
		{
			Id.Kind = Id.Root == VerseLegacy::EPackageRole::Source ? EScopeKind::Program : EScopeKind::CompatConstraintRoot;
		}
	}
	else
	{
		const FScope& LogicalScope = *GetLogicalScope(Definition.Scope).Get();
		Id.Kind = LogicalScope.Kind;
		if (LogicalScope.Kind == EScopeKind::ModulePart)
		{
			Id.Root = LogicalScope.Module.Get()->Root;
			Id.ModulePath = LogicalScope.Module.Get()->Path;
		}
		else if (LogicalScope.Kind == EScopeKind::Function)
		{
			Id.Definition = LogicalScope.Function;
		}
		else if (LogicalScope.Kind == EScopeKind::Class || LogicalScope.Kind == EScopeKind::Enumeration || LogicalScope.Kind == EScopeKind::Union)
		{
			Id.Definition = LogicalScope.Type;
		}
	}
	return Id;
}

// The snippet a member of the source is written in
TQueryHandle<FDesugaredSnippet> GetSnippet(const TQueryHandle<FScope>& Scope)
{
	TQueryHandle<FScope> Step = Scope;
	while (Step.Get()->Kind != EScopeKind::Snippet)
	{
		Step = Step.Get()->Parent;
	}
	return Step.Get()->Snippet;
}

// What the legacy compiler makes of a definition
struct FDefinitionFacts
{
	EDefinitionKind Kind = EDefinitionKind::Data;

	// Of a class: as CClass::GetClassKind
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;

	// Of a parameter that is data: its type
	TQueryHandle<FType> ParamType;
};

struct FDefinitionConflicts
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const FDefinitionConflictWords& Words;

	const TQueryHandle<FDefinition>& Definition;
	const FDefinition& Self;

	// As Definition._EnclosingScope: the scope it is written in, of a module a part of the module it is in
	TQueryHandle<FScope> EnclosingScope;

	// As a null _EnclosingScope.GetPackage(): of a module in one the legacy compiler makes for its built-in definitions.
	// EnclosingScope is then the part a package of the module has of that one.
	bool bNoPackage = false;

	FDefinitionFacts SelfFacts;

	// As _Context._Package->_UploadedAtFNVersion of the task, which is the package of the definition
	uint32 UploadedAtFNVersion = 0;

	// Of a local, and of a parameter of a function written in a root: the analysis of the root, whose tree has the locals,
	// with their scopes and their types. Null of a member.
	FExpressionAnalysis* Analysis = nullptr;

	// With Analysis: the scope of the tree the definition is found from
	int32 TreeScope = -1;

	// As Definition._Qualifier: `(local:)` of a local whose name has it, else the qualifier of the definition's name
	FQualifier Qualifier;

	TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> ConflictingDefinitions;

	// As _EnclosingScope.GetLogicalScope() of a definition the lookup of Self finds: a nested control scope is a logical scope
	// of its own, and a local of the scope of the root or of a function written in it is of the function's
	FLogicalScopeId GetLogicalScopeId(const TQueryHandle<FDefinition>& Handle) const
	{
		const FDefinition& Found = *Handle.Get();
		if (IsLocal(Found))
		{
			const int32 Scope = Analysis->Tree.Locals[Analysis->Tree.FindLocal(Handle)].Scope;
			if (Scope != -1 && Analysis->Tree.Scopes[Scope].Function.Identity.IsZero())
			{
				FLogicalScopeId Id;
				Id.ControlScope = Scope;
				return Id;
			}
		}
		return GetEnclosingLogicalScope(Found);
	}

	// The kind of definition the legacy compiler makes of one a lookup finds. False if it is not known, or it makes none.
	bool GetFacts(const TQueryHandle<FDefinition>& Handle, FDefinitionFacts& OutFacts)
	{
		const FDefinition& Found = *Handle.Get();
		if (IsLocal(Found))
		{
			// A function written in a body is a function as any other
			OutFacts.Kind = Found.Kind == EDeclarationKind::Function ? EDefinitionKind::Function : EDefinitionKind::Data;
			return true;
		}
		if (Found.Kind == EDeclarationKind::Parameter && IsSourceMember(Found))
		{
			// The data definition of the parameter, and of an explicit type parameter the type variable that has its name: the
			// data definition has a generated one (LSA:9196-9211, CreateExplicitTypeVariables)
			const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Found.Scope.Get()->Function).Get();
			if (Signature.Kind != EFunctionSignatureKind::HasSignature)
			{
				// TODO: a parameter of a function whose signature is not handled
				return false;
			}
			for (const FFunctionParam& Param : Signature.Params)
			{
				if (Param.Node.Member == Found.Node.Member && Param.Node.Id.Hash == Found.Node.Id.Hash)
				{
					OutFacts.Kind = Param.ImplicitParam.IsNullOrEmpty() ? EDefinitionKind::Data : EDefinitionKind::TypeVariable;
					OutFacts.ParamType = Param.PositiveType;
					return true;
				}
			}
			return false;
		}

		if (!GetDefinitionKind(Context, Found, OutFacts.Kind))
		{
			return false;
		}
		if (IsSourceMember(Found))
		{
			if (OutFacts.Kind == EDefinitionKind::Class)
			{
				// The definition of a scoped level is a class too (CScopedAccessLevelDefinition), of the kind of a class
				return GetClassMacroCall(Context, Found, OutFacts.ClassKind) != nullptr || GetScopedMacroCall(Context, Found) != nullptr;
			}
			if (OutFacts.Kind == EDefinitionKind::Enumeration)
			{
				return GetEnumMacroCall(Context, Found) != nullptr;
			}
			if (OutFacts.Kind == EDefinitionKind::Union)
			{
				return GetUnionMacroCall(Context, Found) != nullptr;
			}
			if (OutFacts.Kind == EDefinitionKind::Module)
			{
				// A `module{..}` definition is no definition: its module is one, which a lookup finds for it
				return false;
			}
		}
		return true;
	}

	// As DefinitionAsFunctionOfType (LSA:4832-4845): Yes with the type, No if it is none
	EConflictAnswer GetFunctionOfType(const TQueryHandle<FDefinition>& Handle, const FDefinitionFacts& Facts, const FFunctionType*& OutFunctionType)
	{
		const FDefinition& Found = *Handle.Get();
		OutFunctionType = nullptr;
		if (Facts.Kind == EDefinitionKind::Function)
		{
			if (IsBuiltIn(Found))
			{
				OutFunctionType = Found.BuiltIn.Get()->Signature.FunctionType.Get();
				return OutFunctionType != nullptr ? EConflictAnswer::Yes : EConflictAnswer::NotHandled;
			}

			const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Handle).Get();
			if (Signature.Kind != EFunctionSignatureKind::HasSignature)
			{
				// TODO: a signature that is not handled, or that has no function type
				return EConflictAnswer::NotHandled;
			}
			OutFunctionType = Signature.PositiveType.Get();
			return EConflictAnswer::Yes;
		}
		if (Facts.Kind != EDefinitionKind::Data)
		{
			return EConflictAnswer::No;
		}

		TQueryHandle<FType> DataType;
		if (IsLocal(Found))
		{
			// What the analysis of the root wrote: null of a value with the unknown type, which is no function type
			DataType = Analysis->Tree.AnalyzedLocals[Analysis->Tree.FindLocal(Handle)].Type;
			if (DataType.IsNullOrEmpty())
			{
				return EConflictAnswer::No;
			}
		}
		else if (IsBuiltIn(Found))
		{
			DataType = Found.BuiltIn.Get()->Type;
		}
		else if (Found.Kind == EDeclarationKind::Parameter)
		{
			DataType = Facts.ParamType;
		}
		else
		{
			const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Handle).Get();
			if (Type.Kind == EDataDefinitionTypeKind::HasType)
			{
				DataType = Type.PositiveType;
			}
		}
		if (DataType.IsNullOrEmpty())
		{
			// TODO: a data definition whose type is not handled, or that has none
			return EConflictAnswer::NotHandled;
		}
		// The type of a local can be a flow type of the analysis that is still live
		OutFunctionType = (Analysis != nullptr ? GetNormalType(*Analysis, DataType) : GetNormalType(DataType)).Get()->As<FFunctionType>();
		return OutFunctionType != nullptr ? EConflictAnswer::Yes : EConflictAnswer::No;
	}

	// As DefinitionAsFunctionOfType of the definition the lookup of Self finds of Handle. A member of a parametric class that
	// the class Self is in inherits as an instance is the copy of the instance, whose type has the instance's arguments
	// (CClass::FindInstanceMember): OutInstanceType then holds it.
	EConflictAnswer GetFoundFunctionOfType(FTypeRelationContext& Relation, const TQueryHandle<FDefinition>& Handle, const FDefinitionFacts& Facts, TQueryHandle<FType>& OutInstanceType,
		const FFunctionType*& OutFunctionType)
	{
		OutFunctionType = nullptr;
		if ((Facts.Kind != EDefinitionKind::Function && Facts.Kind != EDefinitionKind::Data) || IsBuiltIn(*Handle.Get()) || !IsMemberOfParametricClass(*Handle.Get()))
		{
			return GetFunctionOfType(Handle, Facts, OutFunctionType);
		}

		// The class Self is in, or is in a member of
		TQueryHandle<FDefinition> Class;
		for (TQueryHandle<FScope> Step = EnclosingScope; !Step.Identity.IsZero() && Class.Identity.IsZero(); Step = Step.Get()->Parent)
		{
			if (Step.Get()->Kind == EScopeKind::Class)
			{
				Class = Step.Get()->Type;
			}
		}
		const TQueryHandle<FDefinition>& ParametricClass = Handle.Get()->Scope.Get()->Type;
		if (Class == ParametricClass)
		{
			// In the parametric class itself the member is its own
			return GetFunctionOfType(Handle, Facts, OutFunctionType);
		}
		if (Class.Identity.IsZero() || InheritsFrom(Context, Project, Class, ParametricClass) != ESubtype::Yes
			|| !GetInheritedInstanceMemberType(Relation, Class, Handle, OutInstanceType))
		{
			// TODO: a member of an instance of a parametric class that is found from no class that inherits the instance,
			// and one whose type as a member of the instance is not handled (GetInstanceMemberType)
			return EConflictAnswer::NotHandled;
		}
		OutFunctionType = GetNormalType(OutInstanceType).Get()->As<FFunctionType>();
		if (OutFunctionType == nullptr)
		{
			return Facts.Kind == EDefinitionKind::Data ? EConflictAnswer::No : EConflictAnswer::NotHandled;
		}
		return EConflictAnswer::Yes;
	}

	// As IsDefinitionInExternalPackage (LSA:4848-4865): of a module, every part is in an external package
	bool IsInExternalPackage() const
	{
		if (IsModule(Self))
		{
			for (const FModulePart& Part : Self.Module.Get()->Parts)
			{
				// The legacy compiler's own package is external (LegacySemanticProgram.cpp:805-810)
				if (!Part.Package.Identity.IsZero() && Part.Package.Get()->Settings.Get()->Settings._Role != VerseLegacy::ExternalPackageRole)
				{
					return false;
				}
			}
			return true;
		}
		return EnclosingScope.Get()->Package.Get()->Settings.Get()->Settings._Role == VerseLegacy::ExternalPackageRole;
	}

	// As IsDefinitionInTreatModulesAsImplicitPackage (LSA:4868-4887): of a module, a part is in such a package
	bool IsInTreatModulesAsImplicitPackage() const
	{
		if (IsModule(Self))
		{
			return Self.Module.Get()->Parts.ContainsByPredicate([](const FModulePart& Part)
				{ return !Part.Package.Identity.IsZero() && Part.Package.Get()->Settings.Get()->Settings._bTreatModulesAsImplicit; });
		}
		return EnclosingScope.Get()->Package.Get()->Settings.Get()->Settings._bTreatModulesAsImplicit;
	}

	// As bIsImplicitModuleDefinition (LSA:4936): a module no part of which is an explicit definition
	bool IsImplicitModuleDefinition() const
	{
		return IsModule(Self) && !Self.Module.Get()->Parts.ContainsByPredicate([](const FModulePart& Part) { return Part.bExplicitDefinition; });
	}

	// As _EnclosingScope.GetPackage() of a module (CScope::GetPackage): the package that makes the module it is in. Null of
	// a module of the program, and of one in a module the legacy compiler makes for its built-in definitions.
	TQueryHandle<FDesugaredPackage> GetModulePackage(const FModuleParts& Module) const
	{
		const uLang::CUTF8String ParentPath = GetParentModulePath(Module.Path);
		if (ParentPath.IsEmpty())
		{
			return TQueryHandle<FDesugaredPackage>();
		}
		const FModuleParts& Parent = *Context.Execute(ModulePartsQuery, Project, Module.Root, ParentPath).Get();
		return Parent.Parts.Num() > 0 ? Parent.Parts[0].Package : TQueryHandle<FDesugaredPackage>();
	}

	// The parameter type CollectConflictingDefinitions is called with, where one of the name found is tested against it.
	// bExtension: for the extension method a method could be, `operator'.Name'(:class, :parameters)` (LSA:5063-5076).
	EConflictAnswer GetDomain(bool bExtension, TQueryHandle<FType>& OutParamType, bool& bOutClosed)
	{
		const FFunctionType* FunctionOfType = nullptr;
		const EConflictAnswer Answer = GetFunctionOfType(Definition, SelfFacts, FunctionOfType);
		if (Answer != EConflictAnswer::Yes)
		{
			return Answer;
		}
		bOutClosed = FunctionOfType->bClosed;
		OutParamType = FunctionOfType->ParamsType;
		if (bExtension)
		{
			// As Function->GetParentScope()->ScopeAsType(): of the class of a parametric type, `c(t)`
			const TQueryHandle<FDefinition>& ClassDefinition = Self.Scope.Get()->Type;
			TQueryHandle<FType> ClassType;
			if (ClassDefinition.Get()->Kind == EDeclarationKind::Function)
			{
				ClassType = GetParametricClassType(Context, Project, ClassDefinition);
			}
			else if (const FDeclaredType& Class = *Context.Execute(DeclaredTypeQuery, Project, ClassDefinition).Get(); Class.Kind == ETypeExpressionKind::IsType)
			{
				ClassType = Class.PositiveType;
			}
			if (ClassType.IsNullOrEmpty())
			{
				// TODO: a class whose type is not handled
				return EConflictAnswer::NotHandled;
			}
			FTypeList ExtensionParamTypes;
			ExtensionParamTypes.Types.Add(ClassType);
			ExtensionParamTypes.Types.Add(FunctionOfType->ParamsType);
			OutParamType = GetOrCreateParamType(Context, MoveTemp(ExtensionParamTypes));
		}
		return EConflictAnswer::Yes;
	}

	// As CollectConflictingDefinitions (LSA:4917-5008). False if not handled.
	bool CollectConflictingDefinitions(const uLang::CUTF8String& Name, bool bExtension)
	{
		// The task runs once the functions under a compat constraint root are linked (LSA:4040, 5030). The check of a member
		// is read by the link of no function; that of a local is where its root is
		const bool bReadByNoLink = Analysis == nullptr || Analysis->bReadByNoLink;
		if (GetResolveDefinitionKind(Context, EnclosingScope, Name, Qualifier, bReadByNoLink) != EIdentifierLookupKind::Scope)
		{
			return false;
		}

		// Of a local, from the control scope it is in: the task runs when every local of the root is made
		const FScope& Scope = *EnclosingScope.Get();
		TArray<TQueryHandle<FDefinition>> ResolvedDefns;
		if (Analysis == nullptr)
		{
			ResolvedDefns = Context.Execute(ResolveDefinitionQuery, EnclosingScope, Name, Qualifier, bNoPackage ? TQueryHandle<FDesugaredPackage>() : Scope.Package).Get()->Definitions.ToArray();
		}
		else if (!ResolveDefinitionWithLocals(*Analysis, TreeScope, Name, Qualifier, ResolvedDefns))
		{
			return false;
		}
		if (bReadByNoLink && !RemoveConstrainedByLinkedFunctions(Context, Project, ResolvedDefns))
		{
			// TODO: a link that is not handled (ConstrainedDefinitionQuery)
			return false;
		}
		if (ResolvedDefns.IsEmpty() || (ResolvedDefns.Num() == 1 && ResolvedDefns[0] == Definition))
		{
			return true;
		}
		if (bNoPackage)
		{
			// TODO: whether what is found is accessible from a scope with no package, and whether a package of a part of the
			// module can see it (CanDefinitionSeeConflict, LSA:4895-4915)
			return false;
		}

		const FLogicalScopeId LogicalScope = GetLogicalScopeId(Definition);
		for (const TQueryHandle<FDefinition>& Existing : ResolvedDefns)
		{
			if (Existing == Definition)
			{
				continue;
			}

			// A member a lookup finds that the legacy compiler makes no definition of is not in its list
			FDefinitionFacts ExistingFacts;
			if (!GetFacts(Existing, ExistingFacts))
			{
				return false;
			}

			if (VerseLegacy::VerseFN::UploadedAtFNVersion::AllowEnumeratorsToAliasBuiltinDefinitions(UploadedAtFNVersion) && SelfFacts.Kind == EDefinitionKind::Enumerator && IsBuiltIn(*Existing.Get()))
			{
				continue;
			}

			const bool bLocal = IsLocal(Self) || IsLocal(*Existing.Get());
			if (!(GetLogicalScopeId(Existing) == LogicalScope))
			{
				// An implicit module definition shadows anything but the definitions of its own scope
				if (IsInExternalPackage() || IsImplicitModuleDefinition() || IsInTreatModulesAsImplicitPackage())
				{
					continue;
				}

				// Two that override the same definition. A local overrides nothing, and nothing overrides it, as a module.
				const bool bOverrides = !bLocal && !IsModule(Self);
				TQueryHandle<FDefinition> ExistingBase;
				TQueryHandle<FDefinition> Base;
				if (bOverrides && (!GetBaseOverriddenDefinition(Context, Project, Existing, ExistingBase) || !GetBaseOverriddenDefinition(Context, Project, Definition, Base)))
				{
					// TODO: an override link that is not handled (OverrideLinksQuery)
					return false;
				}
				if (bOverrides && ExistingBase == Base)
				{
					continue;
				}
			}

			// A local is accessible from every scope of its root
			switch (IsLocal(*Existing.Get()) ? EAccessible::Yes : IsAccessibleFrom(Context, Project, Existing, EnclosingScope))
			{
			case EAccessible::Yes:
				break;
			case EAccessible::No:
				continue;
			case EAccessible::NotHandled:
				return false;
			}

			// As CanDefinitionSeeConflict (LSA:4895-4915) of a definition whose scope has a package
			if (!CanSeeDefinition(Context, Project, Scope.Package, *Existing.Get()))
			{
				continue;
			}

			// Two that are valid overloads. The definition's own type is asked for where the test is reached.
			TQueryHandle<FType> ParamType;
			bool bClosed = false;
			const EConflictAnswer HasDomain = GetDomain(bExtension, ParamType, bClosed);
			if (HasDomain == EConflictAnswer::NotHandled)
			{
				return false;
			}
			if (HasDomain == EConflictAnswer::Yes && !bClosed)
			{
				FTypeRelationContext Relation = Analysis != nullptr ? MakeTypeRelationContext(*Analysis) : FTypeRelationContext{Context, Project, UploadedAtFNVersion};
				const FFunctionType* FunctionOfType2 = nullptr;
				TQueryHandle<FType> InstanceType2;
				const EConflictAnswer IsFunction2 = GetFoundFunctionOfType(Relation, Existing, ExistingFacts, InstanceType2, FunctionOfType2);
				if (IsFunction2 == EConflictAnswer::NotHandled)
				{
					return false;
				}
				if (IsFunction2 == EConflictAnswer::Yes && !FunctionOfType2->bClosed)
				{
					const ESubtype Distinct = AreDomainsDistinct(Relation, ParamType, FunctionOfType2->ParamsType);
					if (Distinct == ESubtype::NotHandled)
					{
						// TODO: a relation of two types that is not handled (TypeRelations.h)
						return false;
					}
					if (Distinct == ESubtype::Yes)
					{
						continue;
					}
				}
			}

			ConflictingDefinitions.Add(Existing);
		}
		return true;
	}

	// What is made before a snippet is analyzed: 0 the built-in definitions (PopulateCoreAPI), 1 the modules of the Verse
	// paths of the packages (FindOrCreateModuleByPath). 2 of any other. A module is made by what its first part is of.
	static int32 GetEarlyOrder(const FDefinition& Found)
	{
		if (IsBuiltIn(Found))
		{
			return 0;
		}
		if (IsModule(Found))
		{
			const FModuleParts& Module = *Found.Module.Get();
			const FModulePart& First = Module.Parts[0];
			if (First.Definition.Identity.IsZero())
			{
				return First.Package.Identity.IsZero() ? 0 : IsDirectoryPart(Module, First) ? 2 : 1;
			}
		}
		return 2;
	}

	// As FileModules (LSA:4339): a module AnalyzeFileModule makes, of a directory
	static bool IsFileModule(const FDefinition& Found)
	{
		if (!IsModule(Found))
		{
			return false;
		}
		const FModuleParts& Module = *Found.Module.Get();
		const FModulePart& First = Module.Parts[0];
		return First.Definition.Identity.IsZero() && !First.Package.Identity.IsZero() && IsDirectoryPart(Module, First);
	}

	// As DoesDefinitionPrecede (LSA:5011-5025) of two definitions of one logical scope, by the order the legacy compiler makes
	// the definitions of a scope in (_ParentScopeOrdinal). ContextVersion: as _Context._Package->_UploadedAtFNVersion of the task.
	EConflictAnswer DoesDefinitionPrecede(const TQueryHandle<FDefinition>& Conflicting, uint32 ContextVersion)
	{
		const FDefinition& Other = *Conflicting.Get();
		if (!IsLocal(Self) && IsLocal(Other))
		{
			// A parameter of a function written in a body is made before any local of that function's scope
			return EConflictAnswer::Yes;
		}
		if (IsLocal(Self))
		{
			// A parameter is made before any local of its function's scope, and two locals of a scope in the order they are written
			if (!IsLocal(Other))
			{
				return EConflictAnswer::No;
			}
			// The key and the value of one definition of an iteration are written at one place, the key first
			const FAnalyzedExpression& Tree = Analysis->Tree;
			const int32 Local = Tree.FindLocal(Definition);
			const int32 ConflictingLocal = Tree.FindLocal(Conflicting);
			const bool bPrecedes = Tree.Locals[Local].Position < Tree.Locals[ConflictingLocal].Position
				|| (Tree.Locals[Local].Position == Tree.Locals[ConflictingLocal].Position && Local < ConflictingLocal);
			return bPrecedes ? EConflictAnswer::Yes : EConflictAnswer::No;
		}

		// Before 42.20, implicit file modules received lower ordinals than snippet definitions. As FileModules: the modules
		// AnalyzeFileModule makes.
		const bool bIsFileModule = IsFileModule(Self);
		const bool bIsConflictingFileModule = IsFileModule(Other);
		if (!VerseLegacy::VerseFN::UploadedAtFNVersion::TreatImplicitFileModulesAsLowOrdinal(ContextVersion) && bIsFileModule != bIsConflictingFileModule)
		{
			return bIsFileModule ? EConflictAnswer::Yes : EConflictAnswer::No;
		}

		const int32 EarlyOrder = GetEarlyOrder(Self);
		const int32 OtherEarlyOrder = GetEarlyOrder(Other);
		if (EarlyOrder != OtherEarlyOrder)
		{
			return EarlyOrder < OtherEarlyOrder ? EConflictAnswer::Yes : EConflictAnswer::No;
		}
		if (EarlyOrder != 2)
		{
			// TODO: a module the legacy compiler makes for its built-in definitions among them (PopulateCoreAPI)
			return EConflictAnswer::NotHandled;
		}

		// What is made as the snippets are analyzed, package by package (the Deferred_Module tasks, LSA:4339-4347, 4409-4418)
		if (bIsFileModule || bIsConflictingFileModule)
		{
			// The directory is come to after the snippets of the module it is in and of the modules around that one, which
			// have what its package defines there, and a package after those before it
			const FDefinition& FileModule = bIsFileModule ? Self : Other;
			const FDefinition& Member = bIsFileModule ? Other : Self;
			if (!IsSourceMember(Member))
			{
				// TODO: a directory's module against another module of its scope: none is known, as the modules of one name
				// in a scope are one module (FindFirstDefinitionOfKind<CModule>, LSA:4318, 5163)
				return EConflictAnswer::NotHandled;
			}
			const FModuleParts& Module = *FileModule.Module.Get();
			const TQueryHandle<FDesugaredPackage>& ModulePackage = Module.Parts[0].Package;
			const TQueryHandle<FDesugaredPackage>& MemberPackage = Member.Scope.Get()->Package;
			bool bFileModulePrecedes = false;
			if (!(ModulePackage == MemberPackage))
			{
				const TConstArrayView<TQueryHandle<FDesugaredPackage>> Packages = Context.Execute(ProjectModulesQuery, Project).Get()->Packages;
				const int32 ModuleIndex = Packages.IndexOfByKey(ModulePackage);
				const int32 MemberIndex = Packages.IndexOfByKey(MemberPackage);
				if (ModuleIndex == INDEX_NONE || MemberIndex == INDEX_NONE)
				{
					// A package with no root module, which has no module
					return EConflictAnswer::NotHandled;
				}
				bFileModulePrecedes = ModuleIndex < MemberIndex;
			}
			else if (HasSubmoduleBeforeSnippet(*ModulePackage.Get(), GetParentModulePath(Module.Path)))
			{
				// TODO: a directory before a snippet of the module it is in, as a body of a test script can have them
				// (FDesugaredModule::SubmodulePlaces): the members of a module in the order they are written (LSA:4368-4386)
				return EConflictAnswer::NotHandled;
			}
			return bFileModulePrecedes == bIsFileModule ? EConflictAnswer::Yes : EConflictAnswer::No;
		}

		// A module that `module{..}` definitions alone make is made where the first of them is analyzed
		const auto GetPlaced = [](const TQueryHandle<FDefinition>& Handle, TQueryHandle<FDefinition>& OutPlaced)
		{
			OutPlaced = Handle;
			if (IsModule(*Handle.Get()))
			{
				const FModuleParts& Module = *Handle.Get()->Module.Get();
				OutPlaced = Module.Parts[0].Definition;
				return Module.bDefinitionOrderKnown;
			}
			return true;
		};
		TQueryHandle<FDefinition> Placed;
		TQueryHandle<FDefinition> OtherPlaced;
		if (!GetPlaced(Definition, Placed) || !GetPlaced(Conflicting, OtherPlaced))
		{
			// TODO: the first `module{..}` definition of a module where a directory is before a snippet (ModulePartsQuery;
			// LSA:4368-4386)
			return EConflictAnswer::NotHandled;
		}
		const FDefinition& PlacedData = *Placed.Get();
		const FDefinition& OtherPlacedData = *OtherPlaced.Get();

		if (GetSnippet(PlacedData.Scope) == GetSnippet(OtherPlacedData.Scope))
		{
			const FDefinitionOrdinal& Ordinal = *Context.Execute(DefinitionOrdinalQuery, Placed).Get();
			return Ordinal.IsAtOrBefore(*Context.Execute(DefinitionOrdinalQuery, OtherPlaced).Get()) ? EConflictAnswer::Yes : EConflictAnswer::No;
		}

		// Two snippets: the two are of a module, in the order the legacy compiler comes to its members of a name
		const TQueryHandle<FModuleParts> Module = GetModule(PlacedData);
		if (Module.Identity.IsZero() || !IsModuleOrSnippet(*PlacedData.Scope.Get()) || !IsModuleOrSnippet(*OtherPlacedData.Scope.Get()))
		{
			// TODO: two definitions of one logical scope and two snippets that are not of a module: none is known
			// (_ParentScopeOrdinal, LSA:5024)
			return EConflictAnswer::NotHandled;
		}

		// A definition written in a type is made where the type is analyzed, after the members of every snippet
		const bool bInType = IsDeclarationInType(Context, PlacedData.Scope, PlacedData.Node);
		if (bInType != IsDeclarationInType(Context, OtherPlacedData.Scope, OtherPlacedData.Node))
		{
			return bInType ? EConflictAnswer::No : EConflictAnswer::Yes;
		}

		const TConstArrayView<TQueryHandle<FDefinition>> Declarations = Context.Execute(ModuleMemberQuery, Module, PlacedData.Name).Get()->Declarations;
		const int32 Index = Declarations.IndexOfByKey(Placed);
		const int32 OtherIndex = Declarations.IndexOfByKey(OtherPlaced);
		if (Index == INDEX_NONE || OtherIndex == INDEX_NONE)
		{
			// TODO: two names, as a method and an extension method have
			return EConflictAnswer::NotHandled;
		}

		const TQueryHandle<FDesugaredPackage>& Package = PlacedData.Scope.Get()->Package;
		const bool bInBody = PlacedData.Scope.Get()->Kind != EScopeKind::Snippet || OtherPlacedData.Scope.Get()->Kind != EScopeKind::Snippet;
		if (bInBody && Package == OtherPlacedData.Scope.Get()->Package && HasSubmoduleBeforeSnippet(*Package.Get(), Module.Get()->Path))
		{
			// TODO: the body of a `module{..}` is analyzed before the snippets of the module's directory in its package only
			// where no directory is before a snippet (ModuleMembersQuery)
			return EConflictAnswer::NotHandled;
		}
		return Index < OtherIndex ? EConflictAnswer::Yes : EConflictAnswer::No;
	}

	// As DescribeAmbiguousDefinition (LSA:12804-12844). False where the text is not the legacy compiler's: the parameters
	// of a function that cannot be written as it writes them are `..`.
	bool DescribeAmbiguousDefinition(const TQueryHandle<FDefinition>& Handle, const FDefinitionFacts& Facts, uLang::CUTF8StringBuilder& Text)
	{
		const FDefinition& Described = *Handle.Get();
		bool bDescribed = true;
		if (Facts.Kind == EDefinitionKind::Class)
		{
			// As ClassKindAsCString
			switch (Facts.ClassKind)
			{
			case EClassDefinitionKind::Class: Text.Append("class"); break;
			case EClassDefinitionKind::Struct: Text.Append("struct"); break;
			case EClassDefinitionKind::Interface: Text.Append("interface"); break;
			}
		}
		else
		{
			Text.Append(ToString(Facts.Kind));
		}
		Text.Append(" ");
		Text.Append(GetQualifiedName(Described));

		if (Facts.Kind == EDefinitionKind::Function)
		{
			// TODO: the parameters of a function whose signature is not handled, and the code of a type FormatParameterList
			// does not handle
			FTypeRelationContext Relation = Analysis != nullptr ? MakeTypeRelationContext(*Analysis) : FTypeRelationContext{Context, Project, UploadedAtFNVersion};
			const FFunctionType* FunctionType = nullptr;
			TQueryHandle<FType> InstanceType;
			uLang::CUTF8String Parameters("..");
			bDescribed = GetFoundFunctionOfType(Relation, Handle, Facts, InstanceType, FunctionType) == EConflictAnswer::Yes && FormatParameterList(Context, FunctionType->ParamsType, Parameters);
			Text.Append("(");
			Text.Append(Parameters);
			Text.Append(")");
		}

		const auto GetPackageName = [this](const TQueryHandle<FDesugaredPackage>& Package) -> uLang::CUTF8String
		{
			return Package.Identity.IsZero() ? uLang::CUTF8String(Words.BuiltInPackage) : Package.Get()->Settings.Get()->Name;
		};
		if (IsModule(Described))
		{
			// The package of the module it is in, and where that has none those of its parts
			const FModuleParts& Module = *Described.Module.Get();
			const TQueryHandle<FDesugaredPackage> Package = GetModulePackage(Module);
			if (!Package.Identity.IsZero())
			{
				Text.Append(" in package ");
				Text.Append(GetPackageName(Package));
			}
			else
			{
				Text.Append(Module.Parts.Num() == 1 ? " in package " : " in packages ");
				for (int32 Index = 0; Index < Module.Parts.Num(); ++Index)
				{
					if (Index > 0)
					{
						Text.Append(", ");
					}
					Text.Append(GetPackageName(Module.Parts[Index].Package));
				}
			}
		}
		else
		{
			Text.Append(" in package ");
			Text.Append(IsBuiltIn(Described) ? uLang::CUTF8String(Words.BuiltInPackage) : GetPackageName(Described.Scope.Get()->Package));
		}
		return bDescribed;
	}

	// As the task RequireUnambiguousDefinition queues (LSA:5028-5121). False if not handled.
	bool RequireUnambiguousDefinition(FGlitchList& Glitches)
	{
		const VerseInc::CExpressionBase& Node = *Self.Node.Get();
		const VerseInc::CExprIdentifierUnresolved* Name = nullptr;
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			Name = GetDefinedName(static_cast<const VerseInc::CExprDefinition&>(Node));
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			Name = static_cast<const VerseInc::CExprIdentifierUnresolved*>(&Node);
		}
		if (Name == nullptr)
		{
			return false;
		}

		// As Definition._Qualifier, which the lookup is made with (LSA:4927). Of a local the one qualifier its analysis takes:
		// "we just need to make sure that no shadowing occurs within the function's body and enclosed scopes themselves"
		// (LSA:4924-4926).
		if (IsLocal(Self))
		{
			Qualifier = Name->Qualifier() ? FQualifier::Local() : FQualifier();
		}
		else if (Name->Qualifier())
		{
			// In the analysis of a root the type of an alias is not asked for: that type may read the root
			const FDefinitionQualifier Analyzed = Analysis == nullptr ? AnalyzeDefinitionQualifierOfTypes(Context, Project, Definition) : AnalyzeDefinitionQualifier(Context, Definition);
			if (Analyzed.Kind != EIdentifierLookupKind::Scope)
			{
				// TODO: a qualifier that is not handled: one with attributes (AnalyzeDefinitionQualifier)
				return false;
			}
			Qualifier = Analyzed.Qualifier;
		}

		if (!GetFacts(Definition, SelfFacts))
		{
			return false;
		}
		if (SelfFacts.Kind == EDefinitionKind::Enumerator && !VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceUnambiguousEnumerators(UploadedAtFNVersion))
		{
			// Not checked (LSA:7069)
			return true;
		}
		if (SelfFacts.Kind == EDefinitionKind::UnionVariant)
		{
			// AnalyzeMacroCall_Union checks the union alone (LSA:7346)
			return true;
		}
		if (SelfFacts.Kind == EDefinitionKind::Class && IsSourceMember(Self) && GetScopedMacroCall(Context, Self) != nullptr)
		{
			// AnalyzeScopedAccessLevelDefinition does not check the definition of the level (LSA:8371-8437)
			return true;
		}

		if (!CollectConflictingDefinitions(Self.Name, false))
		{
			return false;
		}

		// A method is checked against the extension methods too
		if (Self.Scope.Get()->Kind == EScopeKind::Class && SelfFacts.Kind == EDefinitionKind::Function
			&& !CollectConflictingDefinitions(MakeExtensionFieldOpName(Self.Name.ToStringView()), true))
		{
			return false;
		}

		// As Definition.GetAstNode(): the macro of a class, an enumeration or a union, else the definition, of an enumerator its
		// identifier, and of the key or the value of an iteration the definition of the two
		const VerseInc::CExpressionBase* ErrorNode = &Node;
		if (IsLocal(Self) && Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const FAnalyzedExpression& Tree = Analysis->Tree;
			ErrorNode = Tree.GetSource(Tree.AnalyzedLocals[Tree.FindLocal(Definition)].Node);
		}
		if (SelfFacts.Kind == EDefinitionKind::Class)
		{
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			ErrorNode = GetClassMacroCall(Context, Self, ClassKind);
		}
		else if (SelfFacts.Kind == EDefinitionKind::Enumeration)
		{
			ErrorNode = GetEnumMacroCall(Context, Self);
		}
		else if (SelfFacts.Kind == EDefinitionKind::Union)
		{
			ErrorNode = GetUnionMacroCall(Context, Self);
		}
		return ReportConflicts(ErrorNode, UploadedAtFNVersion, Glitches);
	}

	// What the task does with the conflicting definitions (LSA:5079-5120), on ErrorNode, with no place if null.
	// ContextVersion: as _Context._Package->_UploadedAtFNVersion of the task. False if not handled.
	bool ReportConflicts(const VerseInc::CExpressionBase* ErrorNode, uint32 ContextVersion, FGlitchList& Glitches)
	{
		const auto Report = [&Glitches, ErrorNode](VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message)
		{
			if (ErrorNode != nullptr)
			{
				ReportGlitch(Glitches, *ErrorNode, Id, MoveTemp(Message));
			}
			else
			{
				FGlitch& Glitch = Glitches.Glitches.AddDefaulted_GetRef();
				Glitch.Id = static_cast<uint16>(Id);
				Glitch.Message = MoveTemp(Message);
			}
		};

		TArray<FDefinitionFacts, TInlineAllocator<4>> ConflictingFacts;
		for (const TQueryHandle<FDefinition>& Conflicting : ConflictingDefinitions)
		{
			GetFacts(Conflicting, ConflictingFacts.AddDefaulted_GetRef());
		}

		if (ConflictingDefinitions.Num() == 1)
		{
			// Of two definitions of one scope the second one alone is reported
			if (GetLogicalScopeId(Definition) == GetLogicalScopeId(ConflictingDefinitions[0]))
			{
				const EConflictAnswer Precedes = DoesDefinitionPrecede(ConflictingDefinitions[0], ContextVersion);
				if (Precedes != EConflictAnswer::No)
				{
					return Precedes == EConflictAnswer::Yes;
				}
			}

			// If this conflicting data definition looks like it was meant to be a set of a previously defined var, suggest
			// that change in the error (LSA:5091-5114). As _EnclosingScope.IsControlScope(): a local, or of a function's scope.
			// As GetAstNode() of the key or the value of an iteration: the definition of the two, which ErrorNode is.
			const VerseInc::CExpressionBase* Node = Self.Node.Get();
			if (IsLocal(Self) && Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				Node = ErrorNode;
			}
			const VerseInc::CExprDefinition* DefinitionNode = Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition ? static_cast<const VerseInc::CExprDefinition*>(Node) : nullptr;
			if (SelfFacts.Kind == EDefinitionKind::Data && ConflictingFacts[0].Kind == EDefinitionKind::Data && !Self.bVar && DefinitionNode != nullptr && !DefinitionNode->ValueDomain()
				&& DefinitionNode->Value() && ConflictingDefinitions[0].Get()->bVar && (IsLocal(Self) || Self.Scope.Get()->Kind == EScopeKind::Function))
			{
				// Both are data
				uLang::CUTF8StringBuilder Message;
				Message.Append("The ");
				DescribeAmbiguousDefinition(Definition, SelfFacts, Message);
				Message.Append(" is ambiguous with the ");
				DescribeAmbiguousDefinition(ConflictingDefinitions[0], ConflictingFacts[0], Message);
				Message.Append(". Did you mean to write 'set ");
				Message.Append(Self.Name.ToStringView());
				Message.Append(" = ...'?");
				Report(VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousDefinitionDidYouMeanToSet, Message.MoveToString());
				return true;
			}
		}

		if (ConflictingDefinitions.Num() > 0)
		{
			uLang::CUTF8StringBuilder Message;
			Message.Append("The ");
			bool bDescribed = DescribeAmbiguousDefinition(Definition, SelfFacts, Message);
			Message.Append(ConflictingDefinitions.Num() == 1 ? " is ambiguous with this definition:" : " is ambiguous with these definitions:");

			// As FormatConflictList
			for (int32 Index = 0; Index < ConflictingDefinitions.Num(); ++Index)
			{
				Message.Append("\n    ");
				bDescribed &= DescribeAmbiguousDefinition(ConflictingDefinitions[Index], ConflictingFacts[Index], Message);
			}
			if (!bDescribed && Analysis == nullptr)
			{
				// A function of the message whose signature is not handled makes the conflict of its name not handled. Of a
				// local the conflict is what its lookup reads, and the glitch is reported with the text as it is.
				return false;
			}
			Report(VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousDefinition, Message.MoveToString());
		}
		return true;
	}
};

// As the tasks RequireUnambiguousDefinition queues of Module, one for each part a `module{..}` definition gives it
// (LSA:5319) and one for each directory of it (LSA:4361), each on the module's node: ErrorNode, with no place if null.
// UploadedAtFNVersion: of the package of the node. False if not handled.
bool RequireUnambiguousModuleParts(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FModuleParts& Module, uint32 UploadedAtFNVersion,
	const VerseInc::CExpressionBase* ErrorNode, FGlitchList& Glitches)
{
	const TQueryHandle<FDefinition> ModuleDefinition = Context.Execute(ModuleDefinitionQuery, Project, Module.Root, Module.Path);
	FDefinitionConflicts Conflicts{Context, Project, *Context.GetQueryData<FDefinitionConflictWords>(), ModuleDefinition, *ModuleDefinition.Get()};
	Conflicts.UploadedAtFNVersion = UploadedAtFNVersion;
	Conflicts.SelfFacts.Kind = EDefinitionKind::Module;

	// As _EnclosingScope of a module: the module it is in, which has no `using`, with the package that makes it
	TQueryHandle<FDesugaredPackage> Package = Conflicts.GetModulePackage(Module);
	if (Package.Identity.IsZero())
	{
		// A module in one the legacy compiler makes for its built-in definitions, which has no package: the lookup is for no
		// package, from that module, which the part of any package stands for
		const FModulePart* Part = Module.Parts.FindByPredicate([](const FModulePart& Listed) { return !Listed.Package.Identity.IsZero(); });
		if (Part == nullptr || GetParentModulePath(Module.Path).IsEmpty())
		{
			// TODO: a module of the program, whose enclosing scope is the root
			return false;
		}
		Package = Part->Package;
		Conflicts.bNoPackage = true;
	}
	Conflicts.EnclosingScope = Context.Execute(ScopeQuery, MakeModulePartScopeKey(Project, Package, GetParentModulePath(Module.Path)));

	// As Definition._Qualifier, which each definition with a qualifier sets (ProcessQualifier, LSA:4792-4806)
	bool bQualified = false;
	for (const FModulePart& Part : Module.Parts)
	{
		if (Part.Definition.Identity.IsZero())
		{
			continue;
		}
		const FDefinitionQualifier Analyzed = AnalyzeDefinitionQualifier(Context, Part.Definition);
		if (Analyzed.Kind != EIdentifierLookupKind::Scope)
		{
			// TODO: a qualifier that is not handled (AnalyzeDefinitionQualifier)
			return false;
		}
		if (Analyzed.Node == nullptr)
		{
			continue;
		}
		if (bQualified && !(Analyzed.Qualifier == Conflicts.Qualifier))
		{
			// TODO: two qualifiers: that of the definition the legacy compiler analyzes last (LSA:4797-4799)
			return false;
		}
		bQualified = true;
		Conflicts.Qualifier = Analyzed.Qualifier;
	}

	const char* LastSlash = std::strrchr(Module.Path.AsCString(), '/');
	check(LastSlash != nullptr);
	if (!Conflicts.CollectConflictingDefinitions(uLang::CUTF8String(LastSlash + 1), false))
	{
		return false;
	}

	for (const FModulePart& Part : Module.Parts)
	{
		if (Part.Definition.Identity.IsZero() && !IsDirectoryPart(Module, Part))
		{
			continue;
		}
		if (!Conflicts.ReportConflicts(ErrorNode, Part.Package.Get()->UploadedAtFNVersion, Glitches))
		{
			return false;
		}
	}
	return true;
}

// The same of the module that Written, a `module{..}` definition, gives a part: reported at the definition that is the
// module's node. False if not handled.
bool RequireUnambiguousModule(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Written, FGlitchList& Glitches)
{
	const FDefinition& WrittenData = *Written.Get();

	// A definition the legacy compiler makes an error of gives no part and queues no task (LSA:5134-5176)
	const TQueryHandle<FModuleParts> ModuleHandle = GetDefinedModule(Context, Written);
	if (ModuleHandle.Identity.IsZero())
	{
		return true;
	}
	const FModuleParts& Module = *ModuleHandle.Get();
	const FModulePart* NodePart = nullptr;
	if (!GetModuleNodePart(Module, NodePart))
	{
		return false;
	}
	check(NodePart != nullptr);
	if (!(NodePart->Definition == Written))
	{
		return true;
	}

	const VerseInc::CExprMacroCall* MacroCall = GetTypeMacroCall(WrittenData);
	check(MacroCall != nullptr);
	return RequireUnambiguousModuleParts(Context, Project, Module, GetUploadedAtFNVersion(*WrittenData.Scope.Get()), MacroCall, Glitches);
}

// The same of Module, a module that directories alone give parts: its node is the first of them, which has no place in
// a file. False if not handled.
bool RequireUnambiguousFileModule(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FModuleParts& Module, FGlitchList& Glitches)
{
	const FModulePart* NodePart = nullptr;
	if (!GetModuleNodePart(Module, NodePart))
	{
		return false;
	}
	const FModulePart* Directory = Module.Parts.FindByPredicate([&Module](const FModulePart& Part) { return IsDirectoryPart(Module, Part); });
	if (NodePart != nullptr || Directory == nullptr)
	{
		// The module of a `module{..}` definition is reported at that definition, and no task is queued of any other
		return true;
	}
	return RequireUnambiguousModuleParts(Context, Project, Module, Directory->Package.Get()->UploadedAtFNVersion, nullptr, Glitches);
}
} // namespace

bool RequireUnambiguousLocal(FExpressionAnalysis& Analysis, int32 Local, TArray<bool>& InOutInConflict)
{
	const TQueryHandle<FDefinition>& Definition = Analysis.Tree.Locals[Local].Definition;
	FDefinitionConflicts Conflicts{Analysis.Context, Analysis.Project, *Analysis.Context.GetQueryData<FDefinitionConflictWords>(), Definition, *Definition.Get()};
	Conflicts.EnclosingScope = Definition.Get()->Scope;
	Conflicts.UploadedAtFNVersion = Analysis.UploadedAtFNVersion;
	Conflicts.Analysis = &Analysis;
	Conflicts.TreeScope = Analysis.Tree.Locals[Local].Scope;

	if (!Conflicts.RequireUnambiguousDefinition(Analysis.Glitches))
	{
		return false;
	}
	for (const TQueryHandle<FDefinition>& Conflicting : Conflicts.ConflictingDefinitions)
	{
		InOutInConflict[Local] = true;
		if (IsLocal(*Conflicting.Get()))
		{
			InOutInConflict[Analysis.Tree.FindLocal(Conflicting)] = true;
		}
	}
	return true;
}

bool RequireUnambiguousLocalFunctionParameter(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Parameter, int32 Scope)
{
	FDefinitionConflicts Conflicts{Analysis.Context, Analysis.Project, *Analysis.Context.GetQueryData<FDefinitionConflictWords>(), Parameter, *Parameter.Get()};
	Conflicts.EnclosingScope = Parameter.Get()->Scope;
	Conflicts.UploadedAtFNVersion = Analysis.UploadedAtFNVersion;
	Conflicts.Analysis = &Analysis;
	Conflicts.TreeScope = Scope;
	return Conflicts.RequireUnambiguousDefinition(Analysis.Glitches);
}

void DefinitionConflictsQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	FDefinitionValidation Result;
	FGlitchList Glitches;
	Result.bNotHandled = !CheckDefinitionConflicts(Context, Project, Definition, Glitches);
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

bool CheckDefinitionConflicts(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FGlitchList& Glitches)
{
	const FDefinition& Self = *Definition.Get();
	check(IsSourceMember(Self) || IsModule(Self));

	FGlitchList Reported;
	bool bHandled = false;
	if (IsModule(Self))
	{
		bHandled = RequireUnambiguousFileModule(Context, Project, *Self.Module.Get(), Reported);
	}
	else if (Self.Kind == EDeclarationKind::Module)
	{
		// What is checked is the module, not the definition that gives it a part
		bHandled = RequireUnambiguousModule(Context, Project, Definition, Reported);
	}
	else
	{
		FDefinitionConflicts Conflicts{Context, Project, *Context.GetQueryData<FDefinitionConflictWords>(), Definition, Self};
		Conflicts.EnclosingScope = Self.Scope;
		Conflicts.UploadedAtFNVersion = GetUploadedAtFNVersion(*Self.Scope.Get());
		bHandled = Conflicts.RequireUnambiguousDefinition(Reported);
	}
	if (!bHandled)
	{
		return false;
	}
	Append(Glitches, Reported);
	return true;
}
