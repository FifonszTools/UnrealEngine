// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/CompatConstraintValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/CompatConstraintQueries.h"
#include "Compiler/ConcreteQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UnionQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

#include <cstring>

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - which pairs the legacy compiler analyzes, and of one the kinds and the types of the two (3645, 2007); the mark of
//     persistence of a union and of a `var` of a module
// 3 - of a pair the accessibility (3646), `final` of an instance member (3649), the fields added to a class (3648, 2008) and
//     to a struct (3647, 2019), a class for a struct, the specifiers of a class and the accessibility of its constructor, a
//     default value and a web data sync attribute removed (3694), the order of enumerators and of variants, and the value
//     of a module alias and of a type alias
// 4 - the accessibility of the constructor where a struct constrains; the name of a super interface that is a parametric
//     type; the union of a parametric type is not handled
// 5 - of the union of a parametric type: the definition it has none for, its variants, and the pair of the two unions
// 6 - the mark of an entitlement: which pairs of a persistence role are analyzed, the entitlements in place of a missing
//     definition and the entitlement a class no longer is (2305)
// 7 - the migration of a /UnrealEngine.com `vector3` to the /Verse.org one (2021, 3645)
// 8 - of a persistable class of a persistence role: the super class it had, none added, not made abstract, a class with
//     a super class stays persistable (3648, 2008), and the type of a new override of a field it inherited (3645, 2007)
static constexpr uint32 GCompatConstraintValidationQueryVersion = 8;

// 1 - initial version
static constexpr uint32 GConstrainedModulesQueryVersion = 1;

struct FCompatConstraintWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// The module and the name of the entitlement class (CSemanticProgram::_entitlementClassDefinition)
	FOffsetString EntitlementModulePath;
	FOffsetString EntitlementClassName;

	// The modules and the name of the two vector classes (_unrealEngineVector3Definition, _verseVector3Definition)
	FOffsetString UnrealEngineVector3ModulePath;
	FOffsetString VerseVector3ModulePath;
	FOffsetString Vector3ClassName;
};
NESS_REFLECT_STRUCT(, FCompatConstraintWords, void, EntitlementModulePath, EntitlementClassName, UnrealEngineVector3ModulePath, VerseVector3ModulePath, Vector3ClassName);

static FCompatConstraintWords MakeCompatConstraintWords()
{
	FCompatConstraintWords Words;
	Words.EntitlementModulePath = "/UnrealEngine.com/Marketplace";
	Words.EntitlementClassName = "entitlement";
	Words.UnrealEngineVector3ModulePath = "/UnrealEngine.com/Temporary/SpatialMath";
	Words.VerseVector3ModulePath = "/Verse.org/SpatialMath";
	Words.Vector3ClassName = "vector3";
	return Words;
}

static void RegisterCompatConstraintValidationQueries(IQuerySession& Session)
{
	// For the kinds of the definitions and their macros, and IsConstructorFunctionBody
	FQueryRegistration& Validation = Session.RegisterQuery(&CompatConstraintValidationQuery, "CompatConstraintValidationQuery")
		.AddVersion(GCompatConstraintValidationQueryVersion)
		.AddData(MakeCompatConstraintWords());
	AddIdentifierLookup(Validation);
	AddFunctionSignatureAnalysis(Validation);

	// For the accessibility and the attributes of the definitions, and the relations of their types
	AddAttributeAnalysis(Validation);
	AddTypeRelations(Validation);

	Session.RegisterQuery(&ConstrainedModulesQuery, "ConstrainedModulesQuery")
		.AddVersion(GConstrainedModulesQueryVersion);
}
static const FQueryRegistrar GCompatConstraintValidationQueriesRegistrar(&RegisterCompatConstraintValidationQueries);

namespace
{
// The checks of one definition of the program against what constrains it
struct FCompatConstraintCheck
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const TQueryHandle<FDefinition>& Definition;
	FCompatConstraintValidation& Result;
	FGlitchList Glitches;

	// As GetErrorAstNodeForScope of the definition (LSA:3797-3856): null where it is a package, or not known
	const VerseInc::CExpressionBase* ScopeNode = nullptr;
	bool bScopeNodeKnown = false;

	// As DefinitionAsLogicalScopeNullable()->ScopeAsDefinition()->GetAstNode() of the definition: of a class, an enumeration
	// and a union its macro, of a function its definition, and of a module that of its first explicit `module{..}`, with none
	// that of its last one (GetErrorAstNodeForModuleParts)
	void FindScopeNode()
	{
		const FDefinition& Declaration = *Definition.Get();
		if (IsModule(Declaration))
		{
			const FModuleParts& Module = *Declaration.Module.Get();
			const FModulePart* NodePart = nullptr;
			if (!GetModuleNodePart(Module, NodePart))
			{
				// TODO: which `module{..}` definition is the module's node where their order is not known
				return;
			}
			if (NodePart != nullptr)
			{
				ScopeNode = GetTypeMacroCall(*NodePart->Definition.Get());
				bScopeNodeKnown = ScopeNode != nullptr;
				return;
			}

			// The first part that has a package
			const FModulePart* PackagePart = Module.Parts.FindByPredicate([](const FModulePart& Part) { return !Part.Package.Identity.IsZero(); });
			if (PackagePart != nullptr)
			{
				Result.Package = PackagePart->Package;
				bScopeNodeKnown = true;
			}
			return;
		}

		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		ScopeNode = GetClassMacroCall(Context, Declaration, ClassKind);
		if (ScopeNode != nullptr && IsConstructorFunctionBody(Context, Declaration))
		{
			ScopeNode = nullptr;
		}
		if (ScopeNode == nullptr)
		{
			ScopeNode = GetEnumMacroCall(Context, Declaration);
		}
		if (ScopeNode == nullptr)
		{
			ScopeNode = GetUnionMacroCall(Context, Declaration);
		}
		bScopeNodeKnown = ScopeNode != nullptr;
	}

	void Report(const VerseInc::CExpressionBase* Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message)
	{
		if (Node != nullptr)
		{
			ReportGlitch(Glitches, *Node, Id, MoveTemp(Message));
		}
		else
		{
			FGlitchRecord& Record = Result.PackageGlitches.AddDefaulted_GetRef();
			Record.Id = static_cast<uint16>(Id);
			Record.Message = MoveTemp(Message);
		}
	}

	// As IsPersistenceCompatConstraint of the module at Path under Root: a definition in it, or in a module in it, has the mark
	// (CModule::MarkPersistenceCompatConstraint)
	ESpecifier IsPersistenceCompatConstraintModule(VerseLegacy::EPackageRole Root, const uLang::CUTF8String& Path)
	{
		ESpecifier Marked = ESpecifier::No;
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, Root, Path);
		for (const FModuleMember& Member : Context.Execute(ModuleMembersQuery, Module).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				Marked = ESpecifier::NotHandled;
				continue;
			}
			for (const TQueryHandle<FDefinition>& MemberDefinition : FindOwnModuleDefinitions(Context, Module, Member.Name))
			{
				const ESpecifier MemberMarked = IsPersistenceCompatConstraint(MemberDefinition);
				if (MemberMarked == ESpecifier::Yes)
				{
					return ESpecifier::Yes;
				}
				if (MemberMarked == ESpecifier::NotHandled)
				{
					Marked = ESpecifier::NotHandled;
				}
			}
		}
		return Marked;
	}

	// As the mark ValidateModuleScopedVarDef sets on Constraint, a data definition of a module (LSA:21403-21495): it is a
	// `var` whose type is a weak map with a key that is a class with the `module_scoped_var_weak_map_key` and the
	// `persistent` attributes
	ESpecifier IsPersistentWeakMapVar(const TQueryHandle<FDefinition>& Constraint)
	{
		const FDefinition& Declaration = *Constraint.Get();
		if (!Declaration.bVar || GetLogicalScope(Declaration.Scope).Get()->Kind != EScopeKind::ModulePart)
		{
			return ESpecifier::No;
		}
		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Constraint).Get();
		if (Type.Kind != EDataDefinitionTypeKind::HasType)
		{
			return ESpecifier::NotHandled;
		}
		const FPointerType* Pointer = GetNormalType(Type.PositiveType).Get()->As<FPointerType>();
		if (Pointer == nullptr || Pointer->PositiveValueType.IsNullOrEmpty())
		{
			return ESpecifier::NotHandled;
		}
		const TQueryHandle<FType> ValueType = GetNormalType(Pointer->PositiveValueType);
		const FMapType* Map = ValueType.Get()->As<FMapType>();
		if (Map == nullptr)
		{
			// Of what is no map, `false` alone is a subtype of a weak map
			return ValueType.Get()->Kind == ETypeKind::False || ValueType.Get()->Kind == ETypeKind::Unknown ? ESpecifier::NotHandled : ESpecifier::No;
		}
		if (!Map->bWeak)
		{
			return ESpecifier::No;
		}

		// As AsModuleScopedVarWeakMapKeyType of what the flow type of the key holds: nothing of a key outside the bound of
		// `weak_map`
		const TQueryHandle<FType> KeyType = GetNormalType(Map->KeyType);
		if (KeyType.Get()->Kind == ETypeKind::Unknown)
		{
			return ESpecifier::NotHandled;
		}
		FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(*Declaration.Scope.Get())};
		switch (Constrain(Relation, Map->KeyType, Context.Execute(GlobalTypeQuery, ETypeKind::Comparable)))
		{
		case ESubtype::Yes:
			break;
		case ESubtype::No:
			return ESpecifier::No;
		case ESubtype::NotHandled:
		default:
			return ESpecifier::NotHandled;
		}
		const FClassType* KeyClass = KeyType.Get()->As<FClassType>();
		if (KeyClass == nullptr)
		{
			return ESpecifier::No;
		}
		if (KeyClass->Definition.Declaration.Identity.IsZero())
		{
			// TODO: a built-in class
			return ESpecifier::NotHandled;
		}
		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		const TConstArrayView<FDefinitionAttribute> Attributes = GetEffectAttributes(Context, Project, KeyClass->Definition.Declaration);
		const ESpecifier Key = HasAttributeClass(Attributes, Table.AttributeClasses.ModuleScopedVarWeakMapKeyClass);
		const ESpecifier Persistent = HasAttributeClass(Attributes, Table.AttributeClasses.PersistentClass);
		if (Key == ESpecifier::No || Persistent == ESpecifier::No)
		{
			return ESpecifier::No;
		}
		return Key == ESpecifier::Yes && Persistent == ESpecifier::Yes ? ESpecifier::Yes : ESpecifier::NotHandled;
	}

	// As IsPersistenceCompatConstraint of Constraint, a definition under a compat constraint root: the mark the legacy
	// compiler sets on a persistable class or struct and its data members (LSA:5859, 6617, 6828), on a `var` of a module that
	// is a persistent weak map (LSA:21495), and on the module of what has it, of a persistable enumeration (LSA:7049) and
	// of a persistable union (LSA:7292) too; an enumeration, a union, an enumerator and a variant have it as their type is
	// persistable
	ESpecifier IsPersistenceCompatConstraint(const TQueryHandle<FDefinition>& Constraint)
	{
		const FDefinition& Declaration = *Constraint.Get();
		if (IsModule(Declaration))
		{
			return IsPersistenceCompatConstraintModule(Declaration.Module.Get()->Root, Declaration.Module.Get()->Path);
		}

		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!IsSourceMember(Declaration) || !GetDefinitionKind(Context, Declaration, Kind))
		{
			return ESpecifier::NotHandled;
		}
		switch (Kind)
		{
		case EDefinitionKind::Class:
			return Context.Execute(ClassSpecifiersQuery, Project, Constraint).Get()->Persistable;
		case EDefinitionKind::Data:
			if (Declaration.Site == EDefinitionSite::ClassMember)
			{
				// As ValidatePersistableClassDataMemberTypes marks each data member of a persistable class
				return Context.Execute(ClassSpecifiersQuery, Project, GetLogicalScope(Declaration.Scope).Get()->Type).Get()->Persistable;
			}
			return IsPersistentWeakMapVar(Constraint);
		case EDefinitionKind::Enumeration:
			return Context.Execute(EnumSpecifiersQuery, Project, Constraint).Get()->Persistable;
		case EDefinitionKind::Enumerator:
			return Context.Execute(EnumSpecifiersQuery, Project, GetLogicalScope(Declaration.Scope).Get()->Type).Get()->Persistable;
		case EDefinitionKind::Union:
			return Context.Execute(UnionSpecifiersQuery, Project, Constraint).Get()->Persistable;
		case EDefinitionKind::UnionVariant:
			return Context.Execute(UnionSpecifiersQuery, Project, GetLogicalScope(Declaration.Scope).Get()->Type).Get()->Persistable;
		case EDefinitionKind::Module:
		{
			// A `module{..}` definition
			const TQueryHandle<FModuleParts> Module = GetDefinedModule(Context, Constraint);
			return Module.Identity.IsZero() ? ESpecifier::NotHandled : IsPersistenceCompatConstraintModule(Module.Get()->Root, Module.Get()->Path);
		}
		case EDefinitionKind::Function:
		case EDefinitionKind::ModuleAlias:
		case EDefinitionKind::TypeAlias:
		case EDefinitionKind::TypeVariable:
		default:
			return ESpecifier::No;
		}
	}

	// As TCachedIntrinsicDefinition<CClass>::Get (SemanticProgram.h:484-503): the class of the name in the module at the path
	// of the program, null with no class there. False if not handled.
	bool FindIntrinsicClass(const uLang::CUTF8String& ModulePath, const uLang::CUTF8String& Name, TQueryHandle<FDefinition>& OutClass)
	{
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, VerseLegacy::EPackageRole::Source, ModulePath);
		if (Context.Execute(ModuleMemberQuery, Module, Name).Get()->bNotHandled)
		{
			return false;
		}
		const TArray<TQueryHandle<FDefinition>> Definitions = FindOwnModuleDefinitions(Context, Module, Name);
		if (Definitions.Num() > 1)
		{
			// TODO: the first definition of the name in the order the module has them: overloads
			return false;
		}
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (Definitions.Num() == 1 && !GetKind(*Definitions[0].Get(), Kind))
		{
			return false;
		}
		if (Definitions.Num() == 1 && Kind == EDefinitionKind::Class)
		{
			OutClass = Definitions[0];
		}
		return true;
	}

	// As GetEntitlementClassDefinition (LegacySemanticProgram.cpp:439-442)
	bool GetEntitlementClass(TQueryHandle<FDefinition>& OutClass)
	{
		const FCompatConstraintWords& Words = *Context.GetQueryData<FCompatConstraintWords>();
		return FindIntrinsicClass(Words.EntitlementModulePath, Words.EntitlementClassName, OutClass);
	}

	// The /UnrealEngine.com `vector3` and the type of the /Verse.org one that a migration puts in its place
	// (LSA:3679-3686). No class where the program does not have both. False if not handled.
	bool GetVectorSubstitution(FClassSubstitution& OutSubstitution)
	{
		const FCompatConstraintWords& Words = *Context.GetQueryData<FCompatConstraintWords>();
		TQueryHandle<FDefinition> UnrealEngineVector3;
		TQueryHandle<FDefinition> VerseVector3;
		if (!FindIntrinsicClass(Words.UnrealEngineVector3ModulePath, Words.Vector3ClassName, UnrealEngineVector3)
			|| !FindIntrinsicClass(Words.VerseVector3ModulePath, Words.Vector3ClassName, VerseVector3))
		{
			return false;
		}
		if (UnrealEngineVector3.Identity.IsZero() || VerseVector3.Identity.IsZero())
		{
			return true;
		}
		OutSubstitution.Type = Context.Execute(DeclaredTypeQuery, Project, VerseVector3).Get()->PositiveType;
		if (OutSubstitution.Type.IsNullOrEmpty())
		{
			return false;
		}
		OutSubstitution.Class = UnrealEngineVector3;
		return true;
	}

	// As SemanticTypeUtils::IsEntitlementType of Class, the definition of a class, for its own package
	// (LegacySemanticTypes.cpp:5660-5667): it is the entitlement class or inherits from it
	ESpecifier IsEntitlementType(const TQueryHandle<FDefinition>& Class)
	{
		TQueryHandle<FDefinition> Entitlement;
		if (!GetEntitlementClass(Entitlement))
		{
			return ESpecifier::NotHandled;
		}
		if (Entitlement.Identity.IsZero())
		{
			return ESpecifier::No;
		}
		const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
		for (const FClassAtVersion& Inherited : GetInheritanceClosureAtVersion(Closure, GetUploadedAtFNVersion(*Class.Get()->Scope.Get())))
		{
			if (Inherited.Class == Entitlement)
			{
				return ESpecifier::Yes;
			}
		}
		return Closure.bCyclic || Closure.bNotHandled ? ESpecifier::NotHandled : ESpecifier::No;
	}

	// As SemanticTypeUtils::IsConcreteEntitlement of Class (LegacySemanticTypes.cpp:5669-5672)
	ESpecifier IsConcreteEntitlement(const TQueryHandle<FDefinition>& Class)
	{
		const ESpecifier Concrete = Context.Execute(ClassConcreteQuery, Project, Class).Get()->MarkedConcrete;
		if (Concrete == ESpecifier::No)
		{
			return ESpecifier::No;
		}
		const ESpecifier Entitlement = IsEntitlementType(Class);
		if (Entitlement == ESpecifier::No)
		{
			return ESpecifier::No;
		}
		return Concrete == ESpecifier::Yes && Entitlement == ESpecifier::Yes ? ESpecifier::Yes : ESpecifier::NotHandled;
	}

	// As IsEntitlementCompatConstraint of the module at Path under Root: a class in it, or in a module in it, has the mark
	// (CModule::MarkEntitlementCompatConstraint)
	ESpecifier IsEntitlementCompatConstraintModule(VerseLegacy::EPackageRole Root, const uLang::CUTF8String& Path)
	{
		ESpecifier Marked = ESpecifier::No;
		const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, Root, Path);
		for (const FModuleMember& Member : Context.Execute(ModuleMembersQuery, Module).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				Marked = ESpecifier::NotHandled;
				continue;
			}
			for (const TQueryHandle<FDefinition>& MemberDefinition : FindOwnModuleDefinitions(Context, Module, Member.Name))
			{
				const ESpecifier MemberMarked = IsEntitlementCompatConstraint(MemberDefinition);
				if (MemberMarked == ESpecifier::Yes)
				{
					return ESpecifier::Yes;
				}
				if (MemberMarked == ESpecifier::NotHandled)
				{
					Marked = ESpecifier::NotHandled;
				}
			}
		}
		return Marked;
	}

	// As IsEntitlementCompatConstraint of Constraint, a definition under a compat constraint root: the mark the legacy compiler
	// sets on a class or an interface that is a concrete entitlement (LSA:6505-6507), and on the module of what has it
	// (CClass::MarkEntitlementCompatConstraint)
	// TODO: the class of a parametric type that is a concrete entitlement, and the module of it
	ESpecifier IsEntitlementCompatConstraint(const TQueryHandle<FDefinition>& Constraint)
	{
		const FDefinition& Declaration = *Constraint.Get();
		if (IsModule(Declaration))
		{
			return IsEntitlementCompatConstraintModule(Declaration.Module.Get()->Root, Declaration.Module.Get()->Path);
		}

		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!IsSourceMember(Declaration) || !GetDefinitionKind(Context, Declaration, Kind))
		{
			return ESpecifier::NotHandled;
		}
		if (Kind == EDefinitionKind::Class)
		{
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (GetClassMacroCall(Context, Declaration, ClassKind) == nullptr)
			{
				return ESpecifier::NotHandled;
			}
			return ClassKind == EClassDefinitionKind::Struct ? ESpecifier::No : IsConcreteEntitlement(Constraint);
		}
		if (Kind == EDefinitionKind::Module)
		{
			// A `module{..}` definition
			const TQueryHandle<FModuleParts> Module = GetDefinedModule(Context, Constraint);
			return Module.Identity.IsZero() ? ESpecifier::NotHandled : IsEntitlementCompatConstraintModule(Module.Get()->Root, Module.Get()->Path);
		}
		return ESpecifier::No;
	}

	// As the entitlements a package of the persistence role reports in place of a missing definition (LSA:3968-3996): each
	// class with the mark of an entitlement in Constraint, a definition with that mark and no definition to constrain,
	// itself if it is a class. Nothing in a class is visited.
	// TODO: the list of the missing entitlements of the build's diagnostics (AppendMissingEntitlement)
	void ReportMissingEntitlements(const VerseInc::CExpressionBase* Node, const TQueryHandle<FDefinition>& Constraint, TArray<TQueryHandle<FModuleParts>>& Visited)
	{
		const FDefinition& Declaration = *Constraint.Get();
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!GetKind(Declaration, Kind))
		{
			Result.bNotHandled = true;
			return;
		}
		if (Kind == EDefinitionKind::Class)
		{
			const ESpecifier Marked = IsEntitlementCompatConstraint(Constraint);
			if (Marked == ESpecifier::Yes)
			{
				Report(Node, VerseLegacy::EDiagnostic::WarnSemantic_MissingEntitlementDefinition,
					uLang::CUTF8String("Missing entitlement definition in source package that corresponds to published definition %s.", GetQualifiedName(Declaration).AsCString()));
			}
			Result.bNotHandled = Result.bNotHandled || Marked == ESpecifier::NotHandled;
			return;
		}
		if (Kind != EDefinitionKind::Module)
		{
			return;
		}

		const TQueryHandle<FModuleParts> Module = IsModule(Declaration) ? Declaration.Module : GetDefinedModule(Context, Constraint);
		if (Module.Identity.IsZero())
		{
			Result.bNotHandled = true;
			return;
		}
		if (Visited.Contains(Module))
		{
			return;
		}
		Visited.Add(Module);
		for (const FModuleMember& Member : Context.Execute(ModuleMembersQuery, Module).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				Result.bNotHandled = true;
				continue;
			}
			for (const TQueryHandle<FDefinition>& MemberDefinition : FindOwnModuleDefinitions(Context, Module, Member.Name))
			{
				ReportMissingEntitlements(Node, MemberDefinition, Visited);
			}
		}
	}

	// As the glitch of a definition with no definition to constrain (LSA:3949-4003): QualifiedName is of that definition,
	// Constraint, a definition under Root, and Node of the scope that has none for it
	void ReportMissing(const VerseInc::CExpressionBase* Node, VerseLegacy::EPackageRole Root, const TQueryHandle<FDefinition>& Constraint, const uLang::CUTF8String& QualifiedName)
	{
		if (Root == VerseLegacy::EPackageRole::PersistenceCompatConstraint)
		{
			// With the mark of persistence the definition is missing; with that of an entitlement alone its entitlements are
			const ESpecifier Persistence = IsPersistenceCompatConstraint(Constraint);
			const ESpecifier Entitlement = Persistence == ESpecifier::Yes ? ESpecifier::No : IsEntitlementCompatConstraint(Constraint);
			if (Persistence == ESpecifier::NotHandled || Entitlement == ESpecifier::NotHandled)
			{
				Result.bNotHandled = true;
				return;
			}
			if (Persistence == ESpecifier::No)
			{
				if (Entitlement == ESpecifier::Yes)
				{
					TArray<TQueryHandle<FModuleParts>> Visited;
					ReportMissingEntitlements(Node, Constraint, Visited);
				}
				return;
			}
		}

		// As GetCompatRequirementMissingDiagnostic (LSA:2612-2617)
		Report(Node,
			Root == VerseLegacy::EPackageRole::PersistenceSoftCompatConstraint ? VerseLegacy::EDiagnostic::WarnSemantic_CompatibilityRequirementMissing
				: VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementMissing,
			uLang::CUTF8String("Missing definition in source package that corresponds to published definition %s.", QualifiedName.AsCString()));
	}

	// As the glitch of a definition with several definitions to constrain (LSA:4004-4022)
	void ReportSeveral(VerseLegacy::EPackageRole Root, const TQueryHandle<FDefinition>& Constraint, const FConstrainedDefinition& Link)
	{
		if (Root != VerseLegacy::EPackageRole::GeneralCompatConstraint)
		{
			// Of a persistence role with the mark of persistence or of an entitlement
			const ESpecifier Persistence = IsPersistenceCompatConstraint(Constraint);
			const ESpecifier Entitlement = Persistence == ESpecifier::Yes ? ESpecifier::Yes : IsEntitlementCompatConstraint(Constraint);
			if (Entitlement != ESpecifier::Yes)
			{
				Result.bNotHandled = Result.bNotHandled || Persistence == ESpecifier::NotHandled || Entitlement == ESpecifier::NotHandled;
				return;
			}
		}

		// As FormatDefinitionList (LSA:12752-12771)
		uLang::CUTF8StringBuilder List;
		for (int32 Index = 0; Index < Link.Candidates.Num(); ++Index)
		{
			const FDefinition& Candidate = *Link.Candidates[Index].Get();
			if (IsBuiltIn(Candidate))
			{
				// TODO: the scope path of a built-in definition
				Result.bNotHandled = true;
				return;
			}
			if (Index != 0)
			{
				List.Append(Link.Candidates.Num() > 2 ? ", " : " ");
			}

			// As GetScopePath() of the scope the candidate is in, with `.` between the names, and its name
			const uLang::CUTF8String Path = IsModule(Candidate) ? uLang::CUTF8String(Candidate.Module.Get()->Path) : uLang::CUTF8String("%s/%s", GetScopePath(Candidate.Scope).AsCString(), Candidate.Name.AsCString());
			for (const char* Char = Path.AsCString() + 1; *Char != 0; ++Char)
			{
				List.Append(*Char == '/' ? '.' : *Char);
			}
		}
		// As GetCompatRequirementAmbiguousDiagnostic (LSA:2605-2610)
		Report(ScopeNode,
			Root == VerseLegacy::EPackageRole::PersistenceSoftCompatConstraint ? VerseLegacy::EDiagnostic::WarnSemantic_CompatibilityRequirementAmbiguous
				: VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementAmbiguous,
			uLang::CUTF8String("Published definition corresponds to multiple possible source definitions:%s", List.MoveToString().AsCString()));
	}

	// What linking the definitions of Constraint, a scope that constrains the definition, reports (LSA:3949-4022)
	void CheckLinkedDefinitions(const TQueryHandle<FDefinition>& Constraint)
	{
		const FDefinition& ConstraintScope = *Constraint.Get();
		if (!Context.Execute(ConstrainedDefinitionQuery, Project, Constraint).Get()->bMembersLinked)
		{
			return;
		}

		// As GetDefinitions of the scope
		const VerseLegacy::EPackageRole Root = IsModule(ConstraintScope) ? ConstraintScope.Module.Get()->Root : GetRootRole(*ConstraintScope.Scope.Get());
		TArray<TQueryHandle<FDefinition>> Members;
		if (IsModule(ConstraintScope))
		{
			for (const FModuleMember& Member : Context.Execute(ModuleMembersQuery, ConstraintScope.Module).Get()->Members)
			{
				if (Member.bNotHandled)
				{
					// TODO: a declaration that may be no definition (ModuleMembersQuery)
					Result.bNotHandled = true;
					continue;
				}
				Members.Append(FindOwnModuleDefinitions(Context, ConstraintScope.Module, Member.Name));
			}
		}
		else
		{
			if (ConstraintScope.Kind == EDeclarationKind::Function)
			{
				// As LinkFunctionCompatConstraints (LSA:3783-3794): the class or the union of a parametric type is the one
				// definition of the function it links, to that of the function the definition is
				EDefinitionKind TypeKind = EDefinitionKind::Class;
				if (!GetParametricTypeKind(Context, ConstraintScope, TypeKind))
				{
					return;
				}

				// The type is one of its name, "c(t)", in the function: with none the function has no definition for it
				bool bSameClassName = false;
				bool bSameKind = false;
				uLang::CUTF8String ClassName;
				if (!IsSameParametricType(Context, Project, Constraint, Definition, bSameClassName, &bSameKind) || !GetClassName(Context, Project, Constraint, ClassName))
				{
					Result.bNotHandled = true;
					return;
				}
				if (bSameClassName && !bSameKind)
				{
					// A class and a union: no definition of the two is linked (LSA:3916-3947)
					return;
				}
				if (!bSameClassName)
				{
					if (Root == VerseLegacy::EPackageRole::PersistenceCompatConstraint)
					{
						// TODO: the marks of the class of a parametric type, which is no definition of its own here
						Result.bNotHandled = true;
						return;
					}
					ReportMissing(Definition.Get()->Node.Get(), Root, Constraint, uLang::CUTF8String("(%s/%s:)%s", GetScopePath(ConstraintScope.Scope).AsCString(),
						ConstraintScope.Name.AsCString(), ClassName.AsCString()));
					return;
				}
			}
			for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Constraint).Get()->Members)
			{
				if (Member.bNotHandled)
				{
					// TODO: a member whose form is not handled (TypeMembersQuery)
					Result.bNotHandled = true;
					continue;
				}
				Members.Add(Member.Definition);
			}
		}

		if (!bScopeNodeKnown)
		{
			Result.bNotHandled = Result.bNotHandled || Members.Num() > 0;
			return;
		}
		TArray<TQueryHandle<FConstrainedDefinition>> Links;
		Links.Reserve(Members.Num());
		for (const TQueryHandle<FDefinition>& Member : Members)
		{
			Links.Add(Context.ExecuteAndDemand(ConstrainedDefinitionQuery, Project, Member));
		}
		for (int32 Index = 0; Index < Members.Num(); ++Index)
		{
			const TQueryHandle<FDefinition>& Member = Members[Index];
			const FConstrainedDefinition& Link = *Links[Index].Get();
			switch (Link.Kind)
			{
			case EConstrainedDefinitionKind::Missing:
				ReportMissing(ScopeNode, Root, Member, GetQualifiedName(*Member.Get()));
				break;
			case EConstrainedDefinitionKind::Several:
				ReportSeveral(Root, Member, Link);
				break;
			case EConstrainedDefinitionKind::NotHandled:
				Result.bNotHandled = true;
				break;
			case EConstrainedDefinitionKind::None:
			case EConstrainedDefinitionKind::Definition:
			default:
				break;
			}
		}
	}

	// As CDefinition::GetKind of a definition of the program or under a compat constraint root. False where it is not stated.
	bool GetKind(const FDefinition& Declaration, EDefinitionKind& OutKind)
	{
		if (IsModule(Declaration))
		{
			OutKind = EDefinitionKind::Module;
			return true;
		}
		return IsSourceMember(Declaration) && GetDefinitionKind(Context, Declaration, OutKind);
	}

	// As ClassKindAsCString of a class, a struct or an interface, and DefinitionKindAsCString of any other kind
	bool GetKindString(const FDefinition& Declaration, EDefinitionKind Kind, const char*& OutKind)
	{
		OutKind = ToString(Kind);
		if (Kind == EDefinitionKind::Class)
		{
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (GetClassMacroCall(Context, Declaration, ClassKind) == nullptr)
			{
				return false;
			}
			OutKind = ClassKind == EClassDefinitionKind::Struct ? "struct" : ClassKind == EClassDefinitionKind::Interface ? "interface" : "class";
		}
		return true;
	}

	// As CClass::IsInterface of a definition of the kind Class. False where its macro is not known.
	bool IsInterface(const FDefinition& Declaration, bool& bOutInterface)
	{
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, Declaration, ClassKind) == nullptr)
		{
			return false;
		}
		bOutInterface = ClassKind == EClassDefinitionKind::Interface;
		return true;
	}

	// Whether the legacy compiler comes to AnalyzeCompatConstraintScope of Scope, a definition under a compat constraint root:
	// it is the root module of the last package of its role, where AnalyzeCompatConstraints starts (LSA:3419-3466), or its
	// own pair is analyzed and the check of that pair goes on into it: the two are of one kind, a class and an interface
	// are not, and the kind is one whose check calls it (LSA:2824, 3102, 3163, 3247, 3253)
	ESpecifier IsScopeAnalyzed(const TQueryHandle<FDefinition>& Scope)
	{
		const FDefinition& Declaration = *Scope.Get();
		if (IsModule(Declaration))
		{
			const FModuleParts& Module = *Declaration.Module.Get();
			for (const FCompatConstraintRootModule& Root : Context.Execute(CompatConstraintRootModulesQuery, Project).Get()->Roots)
			{
				if (Root.Root == Module.Root && Root.Path == Module.Path)
				{
					return ESpecifier::Yes;
				}
			}
		}

		const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, Scope).Get();
		if (Link.Kind != EConstrainedDefinitionKind::Definition)
		{
			return Link.Kind == EConstrainedDefinitionKind::NotHandled ? ESpecifier::NotHandled : ESpecifier::No;
		}
		const ESpecifier Pair = IsPairAnalyzed(Scope);
		if (Pair != ESpecifier::Yes)
		{
			return Pair;
		}

		const FDefinition& Constrained = *Link.Definition.Get();
		EDefinitionKind Kind = EDefinitionKind::Data;
		EDefinitionKind ConstrainedKind = EDefinitionKind::Data;
		if (!GetKind(Declaration, Kind) || !GetKind(Constrained, ConstrainedKind))
		{
			return ESpecifier::NotHandled;
		}
		if (Kind != ConstrainedKind)
		{
			return ESpecifier::No;
		}
		switch (Kind)
		{
		case EDefinitionKind::Class:
		{
			bool bInterface = false;
			bool bConstrainedInterface = false;
			if (!IsInterface(Declaration, bInterface) || !IsInterface(Constrained, bConstrainedInterface))
			{
				return ESpecifier::NotHandled;
			}
			return bInterface == bConstrainedInterface ? ESpecifier::Yes : ESpecifier::No;
		}
		case EDefinitionKind::Enumeration:
		case EDefinitionKind::Function:
		case EDefinitionKind::Module:
		case EDefinitionKind::Union:
			return ESpecifier::Yes;
		case EDefinitionKind::Data:
		case EDefinitionKind::Enumerator:
		case EDefinitionKind::ModuleAlias:
		case EDefinitionKind::TypeAlias:
		case EDefinitionKind::TypeVariable:
		case EDefinitionKind::UnionVariant:
		default:
			return ESpecifier::No;
		}
	}

	// Whether the legacy compiler comes to AnalyzeDefinitionCompatConstraints of Constraint, a definition under a compat
	// constraint root that constrains one, and what it constrains (LSA:3387-3416): it comes to the scope Constraint is a
	// definition of, and Constraint has the mark of persistence or of an entitlement, or is of the general role and visible
	// in a digest by its accessibility, which the remapping of its scopes does not change (LSA:3754-3780)
	ESpecifier IsPairAnalyzed(const TQueryHandle<FDefinition>& Constraint)
	{
		const FDefinition& Declaration = *Constraint.Get();
		const TQueryHandle<FDefinition> Enclosing = GetEnclosingDefinition(Context, Project, Declaration);
		if (Enclosing.Identity.IsZero())
		{
			return ESpecifier::No;
		}
		const ESpecifier Scope = IsScopeAnalyzed(Enclosing);
		if (Scope != ESpecifier::Yes)
		{
			return Scope;
		}
		if (!IsModule(*Enclosing.Get()) && Enclosing.Get()->Kind == EDeclarationKind::Function)
		{
			// A definition of the class of a parametric type. The legacy compiler goes on from the function to that class, a
			// public definition of it (LSA:3247, 5577-5581), and from the class to its definitions where the class it
			// constrains is one too, each an interface or neither (LSA:3352-3365, 2824)
			const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, Enclosing).Get();
			bool bSameClass = false;
			bool bInterface = false;
			bool bConstrainedInterface = false;
			EDefinitionKind TypeKind = EDefinitionKind::Class;
			if (!IsSameParametricType(Context, Project, Enclosing, Link.Definition, bSameClass))
			{
				return ESpecifier::NotHandled;
			}
			if (!bSameClass || !GetParametricTypeKind(Context, *Enclosing.Get(), TypeKind))
			{
				return ESpecifier::No;
			}
			if (GetConstraintRoot(Declaration) != VerseLegacy::EPackageRole::GeneralCompatConstraint
				|| (TypeKind == EDefinitionKind::Class && (!IsInterface(*Enclosing.Get(), bInterface) || !IsInterface(*Link.Definition.Get(), bConstrainedInterface))))
			{
				// TODO: the marks of the class of a parametric type, which is no definition of its own here
				return ESpecifier::NotHandled;
			}
			if (bInterface != bConstrainedInterface)
			{
				return ESpecifier::No;
			}
		}

		const ESpecifier Marked = IsPersistenceCompatConstraint(Constraint);
		if (Marked == ESpecifier::Yes)
		{
			return ESpecifier::Yes;
		}
		const ESpecifier Entitlement = IsEntitlementCompatConstraint(Constraint);
		if (Entitlement == ESpecifier::Yes)
		{
			return ESpecifier::Yes;
		}
		if (GetConstraintRoot(Declaration) == VerseLegacy::EPackageRole::GeneralCompatConstraint)
		{
			FAccessibilityScope Accessibility;
			if (!GetAccessibilityScope(Context, Project, Constraint, Accessibility))
			{
				return ESpecifier::NotHandled;
			}
			if (Accessibility.IsVisibleInDigest(/*bEpicInternal*/ true))
			{
				return ESpecifier::Yes;
			}
		}

		return Marked == ESpecifier::NotHandled || Entitlement == ESpecifier::NotHandled ? ESpecifier::NotHandled : ESpecifier::No;
	}

	// As GetConstraintPackageRole: the root a definition under a compat constraint root is under
	static VerseLegacy::EPackageRole GetConstraintRoot(const FDefinition& Declaration)
	{
		return IsModule(Declaration) ? Declaration.Module.Get()->Root : GetRootRole(*Declaration.Scope.Get());
	}

	// As GetCompatRequirementTypeDiagnostic (LSA:2619-2624)
	static VerseLegacy::EDiagnostic GetTypeDiagnostic(VerseLegacy::EPackageRole Root)
	{
		return Root == VerseLegacy::EPackageRole::PersistenceSoftCompatConstraint ? VerseLegacy::EDiagnostic::WarnSemantic_CompatibilityRequirementType
			: VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementType;
	}

	// As GetCompatRequirementValueDiagnostic (LSA:2626-2631)
	static VerseLegacy::EDiagnostic GetValueDiagnostic(VerseLegacy::EPackageRole Root)
	{
		return Root == VerseLegacy::EPackageRole::PersistenceSoftCompatConstraint ? VerseLegacy::EDiagnostic::WarnSemantic_CompatibilityRequirementValue
			: VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue;
	}

	// As GetCompatRequirementNewFieldInStructDiagnostic (LSA:2633-2638)
	static VerseLegacy::EDiagnostic GetNewFieldInStructDiagnostic(VerseLegacy::EPackageRole Root)
	{
		return Root == VerseLegacy::EPackageRole::PersistenceSoftCompatConstraint ? VerseLegacy::EDiagnostic::WarnSemantic_CompatibilityRequirementNewFieldInStruct
			: VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementNewFieldInStruct;
	}

	// As RemapScopeFromCompatConstraintRoot of the logical scope ScopeDefinition is, a definition under a compat constraint
	// root (LSA:3734-3751): the definition it constrains, or itself where it constrains none. Null if not handled.
	TQueryHandle<FDefinition> RemapScopeDefinition(const TQueryHandle<FDefinition>& ScopeDefinition)
	{
		const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, ScopeDefinition).Get();
		switch (Link.Kind)
		{
		case EConstrainedDefinitionKind::Definition:
			return Link.Definition;
		case EConstrainedDefinitionKind::NotHandled:
			return TQueryHandle<FDefinition>();
		case EConstrainedDefinitionKind::None:
		case EConstrainedDefinitionKind::Missing:
		case EConstrainedDefinitionKind::Several:
		default:
			return ScopeDefinition;
		}
	}

	// As RemapAccessibilityFromCompatConstraintRoot of Accessibility, of a definition under a compat constraint root
	// (LSA:3754-3775): each scope is that of what its definition constrains. False if not handled.
	bool RemapAccessibility(FAccessibilityScope& Accessibility)
	{
		for (FAccessibilityScopeEntry& Entry : Accessibility.Scopes)
		{
			TQueryHandle<FDefinition> ScopeDefinition;
			if (!Entry.Module.Identity.IsZero())
			{
				const FModuleParts& Module = *Entry.Module.Get();
				if (Module.Root == VerseLegacy::EPackageRole::Source)
				{
					continue;
				}
				ScopeDefinition = Context.Execute(ModuleDefinitionQuery, Project, Module.Root, Module.Path);
			}
			else
			{
				const FScope& Scope = *GetLogicalScope(Entry.Scope).Get();
				if (Scope.Kind != EScopeKind::Class || Scope.Type.Get()->Kind == EDeclarationKind::Function)
				{
					// TODO: the scope of a function, of a snippet and of the class of a parametric type
					return false;
				}
				if (GetRootRole(Scope) == VerseLegacy::EPackageRole::Source)
				{
					continue;
				}
				ScopeDefinition = Scope.Type;
			}

			const TQueryHandle<FDefinition> Remapped = RemapScopeDefinition(ScopeDefinition);
			if (Remapped.Identity.IsZero())
			{
				return false;
			}
			const FDefinition& RemappedDeclaration = *Remapped.Get();
			EDefinitionKind Kind = EDefinitionKind::Data;
			if (IsModule(RemappedDeclaration))
			{
				Entry = FAccessibilityScopeEntry{RemappedDeclaration.Module, TQueryHandle<FScope>()};
			}
			else if (GetKind(RemappedDeclaration, Kind) && Kind == EDefinitionKind::Class && RemappedDeclaration.Kind != EDeclarationKind::Function)
			{
				Entry = FAccessibilityScopeEntry{TQueryHandle<FModuleParts>(), Context.Execute(ScopeQuery, MakeClassScopeKey(Remapped))};
			}
			else
			{
				// TODO: a scope that constrains a definition of another kind, which is a logical scope or none
				return false;
			}
		}
		return true;
	}

	// As Published.IsMoreAccessibleThan(Accessibility), of the definition and of what constrains it, remapped: Published
	// gives access from a place the definition does not
	ESpecifier IsLessAccessible(const FAccessibilityScope& Accessibility, const FAccessibilityScope& Published)
	{
		// The version is read for the relation of the classes of two `protected` scopes alone
		uint32 UploadedAtFNVersion = 0;
		if (!Accessibility.SuperType.Identity.IsZero())
		{
			if (IsModule(*Definition.Get()))
			{
				// TODO: the package the legacy compiler takes the upload version of a module from
				return ESpecifier::NotHandled;
			}
			UploadedAtFNVersion = GetUploadedAtFNVersion(*Definition.Get()->Scope.Get());
		}
		switch (IsSubsetOf(Context, Project, Published, Accessibility, UploadedAtFNVersion))
		{
		case EAccessible::Yes:
			return ESpecifier::No;
		case EAccessible::No:
			return ESpecifier::Yes;
		case EAccessible::NotHandled:
		default:
			return ESpecifier::NotHandled;
		}
	}

	// The definition is as accessible as Constraint was (3646, LSA:3299-3313), or, with bConstructor, the constructor of
	// the definition, a class, a struct or an interface, as that of Constraint (3646, LSA:2954-2970). Node: of the definition.
	void CheckAccessibility(const TQueryHandle<FDefinition>& Constraint, const VerseInc::CExpressionBase* Node, bool bConstructor)
	{
		FAccessibilityScope Accessibility;
		FAccessibilityScope Published;
		if (bConstructor ? !GetConstructorAccessibilityScope(Context, Project, Definition, Accessibility) || !GetConstructorAccessibilityScope(Context, Project, Constraint, Published)
				: !GetAccessibilityScope(Context, Project, Definition, Accessibility) || !GetAccessibilityScope(Context, Project, Constraint, Published))
		{
			Result.bNotHandled = true;
			return;
		}
		if (!RemapAccessibility(Published))
		{
			Result.bNotHandled = true;
			return;
		}
		switch (IsLessAccessible(Accessibility, Published))
		{
		case ESpecifier::No:
			return;
		case ESpecifier::Yes:
			break;
		case ESpecifier::NotHandled:
		default:
			Result.bNotHandled = true;
			return;
		}

		uLang::CUTF8String Description;
		uLang::CUTF8String PublishedDescription;
		if (Node == nullptr || !DescribeAccessibilityScope(Context, Accessibility, Description) || !DescribeAccessibilityScope(Context, Published, PublishedDescription))
		{
			// TODO: a module with no `module{..}` definition, which has no node
			Result.bNotHandled = true;
			return;
		}
		if (!bConstructor)
		{
			Report(Node, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementAccess,
				uLang::CUTF8String("This definition is less accessible (%s) than the published definition's accessibility (%s).", Description.AsCString(), PublishedDescription.AsCString()));
			return;
		}

		const char* KindString = nullptr;
		const char* ConstraintKindString = nullptr;
		if (!GetKindString(*Definition.Get(), EDefinitionKind::Class, KindString) || !GetKindString(*Constraint.Get(), EDefinitionKind::Class, ConstraintKindString))
		{
			Result.bNotHandled = true;
			return;
		}
		Report(Node, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementAccess,
			uLang::CUTF8String("This %s's constructor is less accessible (%s) than the published %s's constructor (%s).", KindString, Description.AsCString(), ConstraintKindString,
				PublishedDescription.AsCString()));
	}

	// An instance member that was not `final` is not (3649, LSA:3314-3326). Node: of the definition.
	void CheckFinal(const TQueryHandle<FDefinition>& Constraint, const VerseInc::CExpressionBase* Node)
	{
		const FDefinition& Declaration = *Definition.Get();
		if (IsModule(Declaration) || Declaration.Scope.Get()->Kind != EScopeKind::Class)
		{
			return;
		}
		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		const ESpecifier Final = IsFinal(Table, *Context.Execute(DefinitionAttributesQuery, Project, Definition).Get());
		if (Final == ESpecifier::No)
		{
			return;
		}
		const ESpecifier ConstraintFinal = IsFinal(Table, *Context.Execute(DefinitionAttributesQuery, Project, Constraint).Get());
		if (Final == ESpecifier::NotHandled || ConstraintFinal == ESpecifier::NotHandled)
		{
			Result.bNotHandled = true;
		}
		else if (ConstraintFinal == ESpecifier::No)
		{
			Report(Node, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementFinal,
				"This field is final, but the published field is non-final. Changing a non-final field to be final is not backward compatible.");
		}
	}

	// As IsCompatibleType (LSA:2559-2591) of a type of the definition and one of a definition that constrains it: the first
	// is equivalent to the second with the types of the compat constraint root in it remapped, or, if not bEquivalent, a
	// subtype of it. The relations are asked for the package of the definition (LSA:3393).
	// DefinitionFunctionType and ConstraintFunctionType: the two types, of two functions. Null of any other definition.
	// Substitution: a class that the remapping replaces too. Null for none.
	ESubtype IsCompatibleType(const TQueryHandle<FType>& DefinitionType, const TQueryHandle<FType>& ConstraintType, bool bEquivalent,
		const TQueryHandle<FFunctionType>* DefinitionFunctionType = nullptr, const TQueryHandle<FFunctionType>* ConstraintFunctionType = nullptr,
		FClassSubstitution* Substitution = nullptr)
	{
		// The flow types of the type variables of a function type are of this one question
		FFlowSlotTable FlowSlots{Definition.Get()->Node};
		FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(*Definition.Get()->Scope.Get())};
		TQueryHandle<FType> InstDefinitionType;
		TQueryHandle<FType> InstConstraintType;
		if (!InstantiateType(Relation, FlowSlots, DefinitionType, DefinitionFunctionType, InstDefinitionType)
			|| !InstantiateType(Relation, FlowSlots, ConstraintType, ConstraintFunctionType, InstConstraintType))
		{
			return ESubtype::NotHandled;
		}

		const TQueryHandle<FType> RemappedType = RemapTypeFromCompatConstraintRoot(Context, Project, InstConstraintType, &Relation, Substitution);
		if (RemappedType.IsNullOrEmpty())
		{
			return ESubtype::NotHandled;
		}
		return bEquivalent ? IsEquivalent(Relation, InstDefinitionType, RemappedType) : IsSubtype(Relation, InstDefinitionType, RemappedType);
	}

	// As Instantiate of Type if it is the type of a function (LSA:2565-2573): with a flow type of FlowSlots, which Relation
	// then has, for each type variable. FunctionType: Type, of a function. False if not handled.
	bool InstantiateType(FTypeRelationContext& Relation, FFlowSlotTable& FlowSlots, const TQueryHandle<FType>& Type, const TQueryHandle<FFunctionType>* FunctionType, TQueryHandle<FType>& OutType)
	{
		OutType = Type;
		const FFunctionType* NormalFunctionType = GetNormalType(Type).Get()->As<FFunctionType>();
		if (NormalFunctionType == nullptr || NormalFunctionType->TypeVariables.Num() == 0)
		{
			return true;
		}
		if (FunctionType == nullptr)
		{
			// TODO: a data definition or a variant whose type is that of a function with type variables
			return false;
		}
		Relation.FlowSlots = &FlowSlots;
		TArray<FTypeVariableSubstitution> Substitutions;
		const TQueryHandle<FFunctionType> Instantiated = InstantiateFunction(Relation, *FunctionType, Substitutions);
		OutType = TQueryHandle<FType>(Instantiated);
		return !Instantiated.IsNullOrEmpty();
	}

	// As IsCompatibleOrUnknownType (LSA:2595-2603)
	ESubtype IsCompatibleOrUnknownType(const TQueryHandle<FType>& DefinitionType, const TQueryHandle<FType>& ConstraintType, bool bEquivalent,
		const TQueryHandle<FFunctionType>* DefinitionFunctionType = nullptr, const TQueryHandle<FFunctionType>* ConstraintFunctionType = nullptr)
	{
		if (IsUnknownType(DefinitionType) || IsUnknownType(ConstraintType))
		{
			return ESubtype::Yes;
		}
		return IsCompatibleType(DefinitionType, ConstraintType, bEquivalent, DefinitionFunctionType, ConstraintFunctionType);
	}

	// As RequireCompatibleType (LSA:2641-2657), on Node. bVectorMigration: as AnalyzeCompatConstraintsForVectorMigration
	// of a data definition goes first (LSA:2994-3036)
	void RequireCompatibleType(const VerseInc::CExpressionBase* Node, VerseLegacy::EPackageRole Root, const TQueryHandle<FType>& DefinitionType, const TQueryHandle<FType>& ConstraintType,
		bool bEquivalent, bool bVectorMigration, const TQueryHandle<FFunctionType>* DefinitionFunctionType = nullptr, const TQueryHandle<FFunctionType>* ConstraintFunctionType = nullptr)
	{
		switch (IsCompatibleOrUnknownType(DefinitionType, ConstraintType, bEquivalent, DefinitionFunctionType, ConstraintFunctionType))
		{
		case ESubtype::Yes:
			return;
		case ESubtype::No:
			break;
		case ESubtype::NotHandled:
		default:
			Result.bNotHandled = true;
			return;
		}

		// As AnalyzeCompatConstraintsForVectorMigration (LSA:2994-3036)
		uint32 NumSubstituted = 0;
		if (bVectorMigration && Root != VerseLegacy::EPackageRole::GeneralCompatConstraint)
		{
			FClassSubstitution Substitution;
			if (!GetVectorSubstitution(Substitution))
			{
				Result.bNotHandled = true;
				return;
			}
			if (!Substitution.Class.Identity.IsZero())
			{
				const ESubtype Migrated = IsCompatibleType(DefinitionType, ConstraintType, bEquivalent, DefinitionFunctionType, ConstraintFunctionType, &Substitution);
				NumSubstituted = Substitution.NumSubstituted;
				if (NumSubstituted > 0 && Migrated == ESubtype::NotHandled)
				{
					Result.bNotHandled = true;
					return;
				}
				if (NumSubstituted > 0 && Migrated == ESubtype::Yes)
				{
					Report(Node, VerseLegacy::EDiagnostic::WarnSemantic_VectorMigratedAsPosition,
						uLang::CUTF8String(
							"The published definition %s has a /UnrealEngine.com vector3 type, but this definition has a /Verse.org vector3 type. Saved values are migrated as positions (the Left axis is negated). If this is a scale or other magnitude rather than a position, the migrated values will be wrong and must be corrected in custom code. If your scale/magnitude is always positive you could simply take the absolute value of the Left component on load. If your scale/magnitude might be negative you will need to negate the Left component one time only, recording that you did so with a persisted flag or version number (possibly one flag/version for your entire project if you do all vector3s in a single version, which is recommended).",
							Definition.Get()->Name.AsCString()));
					return;
				}
			}
		}
		if (Node == nullptr || IsCodeNotHandled(Context, DefinitionType) || IsCodeNotHandled(Context, ConstraintType))
		{
			Result.bNotHandled = true;
			return;
		}
		// With several vectors in the type the likely mistake is retyping only some of them (LSA:3024-3033)
		Report(Node, GetTypeDiagnostic(Root),
			uLang::CUTF8String(NumSubstituted > 1
					? "The type of this definition (%s) is not compatible with the type of the published definition (%s). Be aware that you must migrate all or none of the /UnrealEngine.com vector3 fields in a type to /Verse.org vector3."
					: "The type of this definition (%s) is not compatible with the type of the published definition (%s).",
				AsCode(Context, *GetNormalType(DefinitionType).Get()).AsCString(), AsCode(Context, *GetNormalType(ConstraintType).Get()).AsCString()));
	}

	// As AnalyzeCompatConstraintsForNewFields of the definition, a class, a struct or an interface, and Constraint
	// (LSA:2667-2760): a definition of it that none of Constraint constrains is a field of a struct (3647, 2019), a data
	// member with no default value or a function with no implementation (3648, 2008)
	void CheckNewFields(const TQueryHandle<FDefinition>& Constraint, VerseLegacy::EPackageRole Root, bool bStruct)
	{
		if (Root != VerseLegacy::EPackageRole::GeneralCompatConstraint)
		{
			// Of a persistence role the fields of a persistable class alone
			switch (Context.Execute(ClassSpecifiersQuery, Project, Definition).Get()->Persistable)
			{
			case ESpecifier::Yes:
				break;
			case ESpecifier::No:
				return;
			case ESpecifier::NotHandled:
			default:
				Result.bNotHandled = true;
				return;
			}
		}

		TArray<TQueryHandle<FDefinition>> Constrained;
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Constraint).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				Result.bNotHandled = true;
				return;
			}
			const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, Member.Definition).Get();
			if (Link.Kind == EConstrainedDefinitionKind::NotHandled)
			{
				Result.bNotHandled = true;
				return;
			}
			if (Link.Kind == EConstrainedDefinitionKind::Definition)
			{
				Constrained.Add(Link.Definition);
			}
		}

		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Definition).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				Result.bNotHandled = true;
				continue;
			}
			if (Constrained.Contains(Member.Definition))
			{
				continue;
			}
			const FDefinition& Field = *Member.Definition.Get();
			if (bStruct)
			{
				Report(Field.Node.Get(), GetNewFieldInStructDiagnostic(Root),
					uLang::CUTF8String("%s is a new field in a previously published struct. Fields may not be added to previously published structs.", GetQualifiedName(Field).AsCString()));
				continue;
			}

			EDefinitionKind Kind = EDefinitionKind::Data;
			bool bHasImplementation = false;
			if (!GetKind(Field, Kind))
			{
				Result.bNotHandled = true;
				continue;
			}
			switch (Kind)
			{
			case EDefinitionKind::Data:
				if (!HasValue(Field))
				{
					Report(Field.Node.Get(), GetValueDiagnostic(Root),
						uLang::CUTF8String("%s is a new field in a previously published type, but doesn't have a default value. New fields in previously published types must have a default value.",
							GetQualifiedName(Field).AsCString()));
				}
				break;
			case EDefinitionKind::Function:
				if (!HasImplementation(Context, Project, Table, Member.Definition, bHasImplementation))
				{
					Result.bNotHandled = true;
				}
				else if (!bHasImplementation)
				{
					Report(Field.Node.Get(), GetValueDiagnostic(Root),
						uLang::CUTF8String("%s is a new method in a previously published type, but doesn't have an implementation. New methods in previously published types must have an implementation.",
							GetQualifiedName(Field).AsCString()));
				}
				break;
			case EDefinitionKind::Class:
			case EDefinitionKind::Enumeration:
			case EDefinitionKind::Enumerator:
			case EDefinitionKind::Module:
			case EDefinitionKind::ModuleAlias:
			case EDefinitionKind::TypeAlias:
			case EDefinitionKind::TypeVariable:
			case EDefinitionKind::Union:
			case EDefinitionKind::UnionVariant:
			default:
				// TODO: a field of another kind, which the legacy compiler makes an internal error of (LSA:2698-2717)
				Result.bNotHandled = true;
				break;
			}
		}
	}

	// As _EffectAttributable.HasAttributeClass of Class, a class or a struct, or the function of a parametric type
	ESpecifier HasEffectAttribute(const TQueryHandle<FDefinition>& Class, const TQueryHandle<FBuiltInDefinition>& AttributeClass)
	{
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Class).Get();
		return Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.MacroAttributes, AttributeClass);
	}

	// Whether With has the effect attribute AttributeClass and Without has not
	ESpecifier HasEffectAttributeAlone(const TQueryHandle<FDefinition>& With, const TQueryHandle<FDefinition>& Without, const TQueryHandle<FBuiltInDefinition>& AttributeClass)
	{
		const ESpecifier Has = HasEffectAttribute(With, AttributeClass);
		if (Has == ESpecifier::No)
		{
			return ESpecifier::No;
		}
		const ESpecifier OtherHas = HasEffectAttribute(Without, AttributeClass);
		if (OtherHas == ESpecifier::Yes)
		{
			return ESpecifier::No;
		}
		return Has == ESpecifier::Yes && OtherHas == ESpecifier::No ? ESpecifier::Yes : ESpecifier::NotHandled;
	}

	// A struct that was a class, which may be a `final` class with no super type alone, and a class that was a struct
	// (3648, 2008, LSA:2828-2855)
	void CheckStruct(const TQueryHandle<FDefinition>& Constraint, VerseLegacy::EPackageRole Root, bool bStruct, bool bConstraintStruct)
	{
		if (bStruct && !bConstraintStruct)
		{
			const ESpecifier Final = HasEffectAttribute(Constraint, Context.Execute(BuiltInTableQuery).Get()->FinalClass);
			const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Constraint).Get();
			if (Final == ESpecifier::NotHandled || SuperTypes.Kind == ESuperTypesKind::NotHandled)
			{
				Result.bNotHandled = true;
				return;
			}
			const bool bInheritance = !SuperTypes.SuperClass.Definition.Identity.IsZero() || SuperTypes.SuperInterfaces.Num() > 0;
			if (Final == ESpecifier::No || bInheritance)
			{
				Report(ScopeNode, GetValueDiagnostic(Root),
					uLang::CUTF8String("This definition is a struct, but the published definition is a %s class with %s. Structs are only backward compatible with final classes with no inheritance.",
						Final == ESpecifier::Yes ? "final" : "non-final", bInheritance ? "inheritance" : "no inheritance"));
			}
		}
		else if (!bStruct && bConstraintStruct)
		{
			Report(ScopeNode, GetValueDiagnostic(Root), "This definition is a class, but the published definition is a struct. Classes are not backward compatible with structs.");
		}
	}

	// The specifiers a class of the general role may not get or lose (3648, LSA:2856-2933)
	void CheckClassSpecifiers(const TQueryHandle<FDefinition>& Constraint, bool bStruct, bool bConstraintStruct)
	{
		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		const auto RequireNot = [this](ESpecifier Changed, const char* Message)
		{
			if (Changed == ESpecifier::Yes)
			{
				Report(ScopeNode, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue, Message);
			}
			else if (Changed == ESpecifier::NotHandled)
			{
				Result.bNotHandled = true;
			}
		};

		// A class may lose `final` and `abstract` and get `unique`, and not the other way
		if (!bStruct && !bConstraintStruct)
		{
			RequireNot(HasEffectAttributeAlone(Definition, Constraint, Table.FinalClass),
				"This definition is a final class, but the published definition is a non-final class. Final classes are not backward compatible with non-final classes.");
			RequireNot(HasEffectAttributeAlone(Definition, Constraint, Table.AbstractClass),
				"This definition is an abstract class, but the published definition is a non-abstract class. Abstract classes are not backward compatible with non-abstract classes.");
		}
		RequireNot(HasEffectAttributeAlone(Constraint, Definition, Table.UniqueClass),
			"This definition is a non-unique class, but the published definition is a unique class. Non-unique classes are not backward compatible with unique classes.");

		// A `final_super` class stays one, with the super types it had
		const ESpecifier PublishedFinalSuper = HasEffectAttribute(Constraint, Table.AttributeClasses.FinalSuperClass);
		if (PublishedFinalSuper == ESpecifier::No)
		{
			return;
		}
		const ESpecifier FinalSuper = HasEffectAttribute(Definition, Table.AttributeClasses.FinalSuperClass);
		uLang::CUTF8String ClassName;
		if (PublishedFinalSuper == ESpecifier::NotHandled || FinalSuper == ESpecifier::NotHandled || !GetClassName(Context, Project, Definition, ClassName))
		{
			Result.bNotHandled = true;
			return;
		}
		if (FinalSuper == ESpecifier::No)
		{
			Report(ScopeNode, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue,
				uLang::CUTF8String("The definition of `%s` is not marked with the <final_super> attribute, but the published definition is. For backward compatibility, the new version must be <final_super>.",
					ClassName.AsCString()));
			return;
		}

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Definition).Get();
		const FSuperTypes& ConstraintSuperTypes = *Context.Execute(SuperTypesQuery, Project, Constraint).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled || ConstraintSuperTypes.Kind == ESuperTypesKind::NotHandled || Definition.Get()->Kind == EDeclarationKind::Function)
		{
			// TODO: the code of the class of a parametric type
			Result.bNotHandled = true;
			return;
		}
		if (!ConstraintSuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			const TQueryHandle<FDefinition> Expected = GetExpectedSuperType(ConstraintSuperTypes.SuperClass);
			if (!Expected.Identity.IsZero() && Expected != SuperTypes.SuperClass.Definition)
			{
				Report(ScopeNode, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue,
					uLang::CUTF8String("The definition of class `%s` does not inherit directly from base class `%s`, but the published definition does. Because `%s` is marked <final_super>, "
						"the new version must inherit from `%s` directly.",
						ClassName.AsCString(), Expected.Get()->Name.AsCString(), ClassName.AsCString(), Expected.Get()->Name.AsCString()));
			}
		}

		// As CheckFinalSuperInterfaceConstraint (LSA:2762-2780)
		for (const FSuperType& SuperInterface : ConstraintSuperTypes.SuperInterfaces)
		{
			const TQueryHandle<FDefinition> Expected = GetExpectedSuperType(SuperInterface);
			if (!Expected.Identity.IsZero() && !SuperTypes.SuperInterfaces.ContainsByPredicate([&Expected](const FSuperType& Own) { return Own.Definition == Expected; }))
			{
				Report(ScopeNode, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue,
					uLang::CUTF8String("The definition of class `%s` does not inherit directly from interface `%s`, but the published definition does. Because `%s` is marked <final_super>, "
						"the new version must inherit from `%s` directly.",
						ClassName.AsCString(), Expected.Get()->Name.AsCString(), ClassName.AsCString(), Expected.Get()->Name.AsCString()));
			}
		}
	}

	// The class that the definition of SuperType, a super type of a `final_super` class under a compat constraint root,
	// constrains: the one the class of the program has to inherit from directly. Null where it constrains what is no
	// class, and where it is not handled.
	TQueryHandle<FDefinition> GetExpectedSuperType(const FSuperType& SuperType)
	{
		const FDefinition& SuperDeclaration = *SuperType.Definition.Get();
		if (IsBuiltIn(SuperDeclaration) || SuperDeclaration.Kind == EDeclarationKind::Function || GetRootRole(*SuperDeclaration.Scope.Get()) == VerseLegacy::EPackageRole::Source)
		{
			// TODO: an instance of a parametric type, whose class the legacy compiler compares with the instance the class
			// inherits from, and a super type that is under no compat constraint root, whose link it reads with none there
			Result.bNotHandled = true;
			return TQueryHandle<FDefinition>();
		}
		const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, SuperType.Definition).Get();
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (Link.Kind != EConstrainedDefinitionKind::Definition || !GetKind(*Link.Definition.Get(), Kind) || Link.Definition.Get()->Kind == EDeclarationKind::Function)
		{
			// TODO: a super type that constrains no definition, whose link the legacy compiler reads with none there
			Result.bNotHandled = true;
			return TQueryHandle<FDefinition>();
		}
		return Kind == EDefinitionKind::Class ? Link.Definition : TQueryHandle<FDefinition>();
	}

	// As AnalyzePersistableClassCompatConstraints of the definition, a persistable class, and Constraint, a persistable
	// class of a persistence role (LSA:2814-2854): the class has the super class the published one had, and none if that
	// had none, and is not abstract unless that was
	void CheckPersistableClass(const TQueryHandle<FDefinition>& Constraint, VerseLegacy::EPackageRole Root, const FSuperTypes& SuperTypes, const FSuperTypes& ConstraintSuperTypes)
	{
		uLang::CUTF8String ClassName;
		if (!GetClassName(Context, Project, Definition, ClassName))
		{
			Result.bNotHandled = true;
			return;
		}

		const TQueryHandle<FDefinition>& SuperClass = SuperTypes.SuperClass.Definition;
		const TQueryHandle<FDefinition>& ConstraintSuperClass = ConstraintSuperTypes.SuperClass.Definition;
		if (!ConstraintSuperClass.Identity.IsZero())
		{
			// A published super class that constrains no definition is reported as missing, and one under no compat
			// constraint root constrains none
			bool bLinkKnown = true;
			TQueryHandle<FDefinition> Expected;
			const FDefinition& ConstraintSuperDeclaration = *ConstraintSuperClass.Get();
			if (ConstraintSuperDeclaration.Kind == EDeclarationKind::Function)
			{
				// TODO: an instance of a parametric type, whose class the legacy compiler compares with the instance the
				// class inherits from
				bLinkKnown = false;
			}
			else if (!IsBuiltIn(ConstraintSuperDeclaration) && GetRootRole(*ConstraintSuperDeclaration.Scope.Get()) != VerseLegacy::EPackageRole::Source)
			{
				const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, ConstraintSuperClass).Get();
				EDefinitionKind Kind = EDefinitionKind::Data;
				if (Link.Kind == EConstrainedDefinitionKind::Definition)
				{
					bLinkKnown = GetKind(*Link.Definition.Get(), Kind) && Link.Definition.Get()->Kind != EDeclarationKind::Function;
					if (bLinkKnown && Kind == EDefinitionKind::Class)
					{
						Expected = Link.Definition;
					}
				}
				else
				{
					bLinkKnown = Link.Kind != EConstrainedDefinitionKind::NotHandled;
				}
			}
			if (!bLinkKnown)
			{
				Result.bNotHandled = true;
			}
			else if (!Expected.Identity.IsZero() && Expected != SuperClass)
			{
				Report(ScopeNode, GetValueDiagnostic(Root),
					uLang::CUTF8String(
						"The published definition of `persistable` class `%s` inherits directly from `%s`, so this definition must too. "
						"The superclass of a published `persistable` class can't be changed or removed.",
						ClassName.AsCString(), Expected.Get()->Name.AsCString()));
			}
		}
		else if (!SuperClass.Identity.IsZero())
		{
			Report(ScopeNode, GetValueDiagnostic(Root),
				uLang::CUTF8String(
					"The published definition of `persistable` class `%s` has no superclass, so this definition can't have one. "
					"A superclass can't be added to a published `persistable` class.",
					ClassName.AsCString()));
		}

		switch (HasEffectAttributeAlone(Definition, Constraint, Context.Execute(BuiltInTableQuery).Get()->AbstractClass))
		{
		case ESpecifier::Yes:
			Report(ScopeNode, GetValueDiagnostic(Root),
				uLang::CUTF8String(
					"This definition of `persistable` class `%s` is abstract, but the published definition is not. "
					"Saved instances of a published `persistable` class must still be constructible.",
					ClassName.AsCString()));
			break;
		case ESpecifier::No:
			break;
		case ESpecifier::NotHandled:
		default:
			Result.bNotHandled = true;
			break;
		}
	}

	// The first data member of the name Name up the super class chain from SuperClass, a class under a compat constraint
	// root, null with none. False where the chain is not known up to it.
	bool FindPublishedField(const TQueryHandle<FDefinition>& SuperClass, const uLang::CUTF8String& Name, TQueryHandle<FDefinition>& OutField)
	{
		TArray<TQueryHandle<FDefinition>> Visited;
		for (TQueryHandle<FDefinition> Class = SuperClass; !Class.Identity.IsZero();)
		{
			if (IsBuiltIn(*Class.Get()) || Visited.Contains(Class))
			{
				// TODO: the data members of a built-in class, and a ring of classes
				return false;
			}
			Visited.Add(Class);
			for (const FTypeMember& Member : Context.Execute(TypeMemberQuery, Class, Name).Get()->Members)
			{
				if (Member.bNotHandled)
				{
					return false;
				}
				if (Member.Definition.Get()->Kind == EDeclarationKind::Data)
				{
					OutField = Member.Definition;
					return true;
				}
			}

			const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Class).Get();
			if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
			{
				return false;
			}
			Class = SuperTypes.SuperClass.Definition;
		}
		return true;
	}

	// As AnalyzePersistableClassNewOverrideCompatConstraints of the definition, a persistable class, and Constraint, a
	// persistable class of a persistence role (LSA:2859-2924): a data member that overrides one and that no definition of
	// Constraint constrains has the type of the field of its name that Constraint inherits
	void CheckPersistableClassNewOverrides(const TQueryHandle<FDefinition>& Constraint, VerseLegacy::EPackageRole Root, const FSuperTypes& ConstraintSuperTypes)
	{
		TArray<TQueryHandle<FDefinition>> Constrained;
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Constraint).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				Result.bNotHandled = true;
				return;
			}
			const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, Member.Definition).Get();
			if (Link.Kind == EConstrainedDefinitionKind::NotHandled)
			{
				Result.bNotHandled = true;
				return;
			}
			if (Link.Kind == EConstrainedDefinitionKind::Definition)
			{
				Constrained.Add(Link.Definition);
			}
		}

		uLang::CUTF8String ClassName;
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Definition).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				Result.bNotHandled = true;
				continue;
			}
			if (Member.Definition.Get()->Kind != EDeclarationKind::Data || Constrained.Contains(Member.Definition))
			{
				continue;
			}

			// The field is asked first: a new data member of a new name has none, and its link is not read
			TQueryHandle<FDefinition> PublishedField;
			if (!FindPublishedField(ConstraintSuperTypes.SuperClass.Definition, Member.Name, PublishedField))
			{
				Result.bNotHandled = true;
				continue;
			}
			if (PublishedField.Identity.IsZero())
			{
				continue;
			}
			TQueryHandle<FDefinition> Overridden;
			const EOverrideLinkKind Override = GetOverriddenDefinition(Context, Project, Member.Definition, Overridden);
			if (Override == EOverrideLinkKind::None)
			{
				continue;
			}
			const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Member.Definition).Get();
			const FDataDefinitionType& PublishedType = *Context.Execute(DataDefinitionTypeQuery, Project, PublishedField).Get();
			if (Override == EOverrideLinkKind::NotHandled || Type.Kind != EDataDefinitionTypeKind::HasType || PublishedType.Kind != EDataDefinitionTypeKind::HasType)
			{
				Result.bNotHandled = true;
				continue;
			}

			// The type of an instance member stays
			ESubtype Compatible = IsCompatibleOrUnknownType(Type.PositiveType, PublishedType.PositiveType, /*bEquivalent*/ true);
			if (Compatible == ESubtype::No && Root != VerseLegacy::EPackageRole::GeneralCompatConstraint)
			{
				// A new override may take the /Verse.org `vector3` for the /UnrealEngine.com one of the field (LSA:2899-2910)
				FClassSubstitution Substitution;
				if (!GetVectorSubstitution(Substitution))
				{
					Compatible = ESubtype::NotHandled;
				}
				else if (!Substitution.Class.Identity.IsZero())
				{
					const ESubtype Migrated = IsCompatibleType(Type.PositiveType, PublishedType.PositiveType, /*bEquivalent*/ true, nullptr, nullptr, &Substitution);
					if (Substitution.NumSubstituted > 0 && Migrated != ESubtype::No)
					{
						Compatible = Migrated;
					}
				}
			}
			if (Compatible == ESubtype::Yes)
			{
				continue;
			}
			if (Compatible != ESubtype::No || IsCodeNotHandled(Context, Type.PositiveType) || IsCodeNotHandled(Context, PublishedType.PositiveType)
				|| !GetClassName(Context, Project, Definition, ClassName))
			{
				Result.bNotHandled = true;
				continue;
			}
			const uLang::CUTF8String PublishedCode = AsCode(Context, *GetNormalType(PublishedType.PositiveType).Get());
			Report(Member.Definition.Get()->Node.Get(), GetTypeDiagnostic(Root),
				uLang::CUTF8String(
					"This override changes the type of saved field `%s` of published `persistable` class `%s` from `%s` to `%s`. "
					"Saved instances of `%s` hold values of `%s`, so a new override may change only the default value.",
					Member.Name.AsCString(), ClassName.AsCString(), PublishedCode.AsCString(), AsCode(Context, *GetNormalType(Type.PositiveType).Get()).AsCString(),
					ClassName.AsCString(), PublishedCode.AsCString()));
		}
	}

	// As the checks AnalyzeCompatConstraints makes of the definition, a class, and Constraint, a persistable class of a
	// persistence role (LSA:2971-2996)
	void CheckPersistable(const TQueryHandle<FDefinition>& Constraint, VerseLegacy::EPackageRole Root)
	{
		const ESpecifier ConstraintPersistable = Context.Execute(ClassSpecifiersQuery, Project, Constraint).Get()->Persistable;
		if (ConstraintPersistable == ESpecifier::No)
		{
			return;
		}
		const ESpecifier Persistable = Context.Execute(ClassSpecifiersQuery, Project, Definition).Get()->Persistable;
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Definition).Get();
		const FSuperTypes& ConstraintSuperTypes = *Context.Execute(SuperTypesQuery, Project, Constraint).Get();
		if (ConstraintPersistable == ESpecifier::NotHandled || Persistable == ESpecifier::NotHandled || SuperTypes.Kind == ESuperTypesKind::NotHandled
			|| ConstraintSuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			Result.bNotHandled = true;
			return;
		}

		if (Persistable == ESpecifier::Yes)
		{
			CheckPersistableClassNewOverrides(Constraint, Root, ConstraintSuperTypes);
			CheckPersistableClass(Constraint, Root, SuperTypes, ConstraintSuperTypes);
			return;
		}

		// A published class with a super class stays persistable: no field has its type, and those of its super classes
		// may hold it
		uLang::CUTF8String ClassName;
		if (ConstraintSuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			return;
		}
		if (!GetClassName(Context, Project, Definition, ClassName))
		{
			Result.bNotHandled = true;
			return;
		}
		Report(ScopeNode, GetValueDiagnostic(Root),
			uLang::CUTF8String(
				"The published definition of `%s` is a `persistable` subclass, so this definition must be `persistable` too. "
				"Saved instances of it may be held by fields of its superclasses.",
				ClassName.AsCString()));
	}

	// As AnalyzeEntitlementCompatConstraints of the definition, a class, and Constraint, a class with the mark of an
	// entitlement, which is an entitlement type (LSA:2782-2809)
	// TODO: the list of the missing entitlements of the build's diagnostics (AppendMissingEntitlement)
	void CheckEntitlement(const TQueryHandle<FDefinition>& Constraint)
	{
		const FDefinition& Declaration = *Definition.Get();
		const ESpecifier Entitlement = IsEntitlementType(Definition);
		if (Entitlement == ESpecifier::NotHandled)
		{
			Result.bNotHandled = true;
			return;
		}
		if (Entitlement == ESpecifier::No)
		{
			// As GetScopePath of the class from the root module of its package
			const uLang::CUTF8String Path("%s/%s", GetScopePath(Declaration.Scope).AsCString(), Declaration.Name.AsCString());
			const TQueryHandle<FDesugaredPackage>& Package = Declaration.Scope.Get()->Package;
			const uLang::CUTF8String RootPath = Package.Identity.IsZero() ? uLang::CUTF8String() : uLang::CUTF8String("%s/", Package.Get()->Settings.Get()->Settings._VersePath.AsCString());
			if (RootPath.IsEmpty() || std::strncmp(Path.AsCString(), RootPath.AsCString(), RootPath.ByteLen()) != 0)
			{
				Result.bNotHandled = true;
				return;
			}
			Report(ScopeNode, VerseLegacy::EDiagnostic::WarnSemantic_MissingEntitlementDefinition,
				uLang::CUTF8String("The published definition %s is a concrete entitlement subclass, but this definition is not an entitlement subclass. The entitlement %s has been effectively removed.",
					GetQualifiedName(*Constraint.Get()).AsCString(), Path.AsCString() + RootPath.ByteLen()));
			return;
		}

		// The class that constrains is marked concrete, as it has the mark of an entitlement
		const ESpecifier Concrete = Context.Execute(ClassConcreteQuery, Project, Definition).Get()->MarkedConcrete;
		if (Concrete == ESpecifier::NotHandled)
		{
			Result.bNotHandled = true;
		}
		else if (Concrete == ESpecifier::No)
		{
			Report(ScopeNode, VerseLegacy::EDiagnostic::WarnSemantic_MissingEntitlementDefinition,
				uLang::CUTF8String("The published definition %s is a concrete entitlement subclass, but this definition is not concrete. Removing `concrete` from an entitlement subclass effectively removes the entitlement.",
					GetQualifiedName(*Constraint.Get()).AsCString()));
		}
	}

	// As AnalyzeCompatConstraints of the definition, a class, a struct or an interface, and Constraint (LSA:2811-2992)
	// ClassType: the positive type of the class
	void CheckClass(const TQueryHandle<FDefinition>& Constraint, VerseLegacy::EPackageRole Root, bool bInterface, const TQueryHandle<FType>& ClassType)
	{
		if (!bInterface && Root == VerseLegacy::EPackageRole::PersistenceCompatConstraint)
		{
			// A class with the mark of an entitlement and not that of persistence (LSA:2816-2822)
			const ESpecifier Persistence = IsPersistenceCompatConstraint(Constraint);
			const ESpecifier Entitlement = Persistence == ESpecifier::Yes ? ESpecifier::No : IsEntitlementCompatConstraint(Constraint);
			if (Persistence == ESpecifier::NotHandled || Entitlement == ESpecifier::NotHandled)
			{
				Result.bNotHandled = true;
			}
			else if (Entitlement == ESpecifier::Yes)
			{
				CheckEntitlement(Constraint);
			}
		}

		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		EClassDefinitionKind ConstraintClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, *Definition.Get(), ClassKind) == nullptr || GetClassMacroCall(Context, *Constraint.Get(), ConstraintClassKind) == nullptr)
		{
			Result.bNotHandled = true;
			return;
		}
		const bool bStruct = ClassKind == EClassDefinitionKind::Struct;
		const bool bConstraintStruct = ConstraintClassKind == EClassDefinitionKind::Struct;
		CheckNewFields(Constraint, Root, bStruct);

		const bool bGeneral = Root == VerseLegacy::EPackageRole::GeneralCompatConstraint;
		if (!bInterface)
		{
			CheckStruct(Constraint, Root, bStruct, bConstraintStruct);
			if (bGeneral)
			{
				CheckClassSpecifiers(Constraint, bStruct, bConstraintStruct);
			}
			else if (!bStruct && !bConstraintStruct)
			{
				CheckPersistable(Constraint, Root);
			}
		}
		if (bInterface ? false : !bGeneral)
		{
			return;
		}

		// A struct that constrains has no super types: only those of a class or an interface are checked
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Constraint).Get();
		bool bSuperTypes = false;
		switch (SuperTypes.Kind)
		{
		case ESuperTypesKind::NoClass:
			break;
		case ESuperTypesKind::Analyzed:
			bSuperTypes = !ClassType.IsNullOrEmpty();
			Result.bNotHandled = Result.bNotHandled || !bSuperTypes;
			break;
		case ESuperTypesKind::NotHandled:
		default:
			Result.bNotHandled = true;
			break;
		}

		// The super class a class had is one it has (LSA:2935-2944)
		if (bSuperTypes && !bInterface && !SuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			switch (IsCompatibleOrUnknownType(ClassType, SuperTypes.SuperClass.PositiveType, /*bEquivalent*/ false))
			{
			case ESubtype::Yes:
				break;
			case ESubtype::No:
				if (IsCodeNotHandled(Context, SuperTypes.SuperClass.PositiveType))
				{
					Result.bNotHandled = true;
					break;
				}
				Report(ScopeNode, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementType,
					uLang::CUTF8String("This class is not a subtype of the published super class %s.", AsCode(Context, *SuperTypes.SuperClass.PositiveType.Get()).AsCString()));
				break;
			case ESubtype::NotHandled:
			default:
				Result.bNotHandled = true;
				break;
			}
		}

		// The constructor is as accessible as it was, that of a struct too (LSA:2952-2970)
		CheckAccessibility(Constraint, ScopeNode, /*bConstructor*/ true);
		if (!bSuperTypes)
		{
			return;
		}

		// Each super interface it had is one it has (LSA:2972-2983)
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			switch (IsCompatibleOrUnknownType(ClassType, SuperInterface.PositiveType, /*bEquivalent*/ false))
			{
			case ESubtype::Yes:
				break;
			case ESubtype::No:
			{
				uLang::CUTF8String InterfaceName;
				if (!GetClassName(Context, Project, SuperInterface.Definition, InterfaceName))
				{
					Result.bNotHandled = true;
					break;
				}
				Report(ScopeNode, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementType,
					uLang::CUTF8String("This type is not a subtype of the published super interface %s.", InterfaceName.AsCString()));
				break;
			}
			case ESubtype::NotHandled:
			default:
				Result.bNotHandled = true;
				break;
			}
		}
	}

	// As AnalyzeDefinitionCompatConstraints of the class or the union of the definition, the function of a parametric type,
	// and that of Constraint, which the legacy compiler goes on to from the two functions (LSA:3247): the type is a public
	// definition of its function, so of the general role the pair is analyzed as that of the functions is
	void CheckParametricType(const TQueryHandle<FDefinition>& Constraint, VerseLegacy::EPackageRole Root)
	{
		bool bSameClass = false;
		bool bSameKind = false;
		if (!IsSameParametricType(Context, Project, Constraint, Definition, bSameClass, &bSameKind))
		{
			Result.bNotHandled = true;
			return;
		}
		EDefinitionKind TypeKind = EDefinitionKind::Class;
		EDefinitionKind ConstraintTypeKind = EDefinitionKind::Class;
		if (!bSameClass || !GetParametricTypeKind(Context, *Definition.Get(), TypeKind) || !GetParametricTypeKind(Context, *Constraint.Get(), ConstraintTypeKind))
		{
			return;
		}
		if (TypeKind == EDefinitionKind::Union || ConstraintTypeKind == EDefinitionKind::Union)
		{
			const char* UnionKindString = nullptr;
			const char* ConstraintUnionKindString = nullptr;
			if (Root != VerseLegacy::EPackageRole::GeneralCompatConstraint || !GetKindString(*Definition.Get(), TypeKind, UnionKindString)
				|| !GetKindString(*Constraint.Get(), ConstraintTypeKind, ConstraintUnionKindString))
			{
				// TODO: the marks of the union of a parametric type, which is no definition of its own here
				Result.bNotHandled = true;
				return;
			}
			CheckAccessibility(Constraint, ScopeNode, /*bConstructor*/ false);
			if (!bSameKind)
			{
				// A class for a union, and a union for a class (LSA:3329-3345)
				Report(ScopeNode, GetTypeDiagnostic(Root),
					uLang::CUTF8String("The type of this definition (%s) is not compatible with the type of the published definition (%s).", UnionKindString, ConstraintUnionKindString));
				return;
			}
			CheckUnion(Constraint);
			return;
		}

		bool bInterface = false;
		bool bConstraintInterface = false;
		const char* KindString = nullptr;
		const char* ConstraintKindString = nullptr;
		if (Root != VerseLegacy::EPackageRole::GeneralCompatConstraint || !IsInterface(*Definition.Get(), bInterface) || !IsInterface(*Constraint.Get(), bConstraintInterface)
			|| !GetKindString(*Definition.Get(), EDefinitionKind::Class, KindString) || !GetKindString(*Constraint.Get(), EDefinitionKind::Class, ConstraintKindString))
		{
			// TODO: the marks of the class of a parametric type, which is no definition of its own here
			Result.bNotHandled = true;
			return;
		}

		// The class is a public definition of its function, so it is as accessible as the function is
		CheckAccessibility(Constraint, ScopeNode, /*bConstructor*/ false);
		if (bInterface != bConstraintInterface)
		{
			Report(ScopeNode, GetTypeDiagnostic(Root),
				uLang::CUTF8String("The type of this definition (%s) is not compatible with the type of the published definition (%s).", KindString, ConstraintKindString));
			return;
		}
		CheckClass(Constraint, Root, bInterface, GetParametricType(Context, Project, Definition));
	}

	// As AnalyzeCompatConstraints of the definition, a data definition, and Constraint (LSA:3038-3079)
	void CheckData(const TQueryHandle<FDefinition>& Constraint, VerseLegacy::EPackageRole Root)
	{
		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
		const FDataDefinitionType& ConstraintType = *Context.Execute(DataDefinitionTypeQuery, Project, Constraint).Get();
		if (Type.Kind != EDataDefinitionTypeKind::HasType || ConstraintType.Kind != EDataDefinitionTypeKind::HasType)
		{
			Result.bNotHandled = true;
		}
		else
		{
			// As GetTypeCompatibility of the definition that constrains (LSA:2551-2556): the type of an instance member stays
			RequireCompatibleType(Definition.Get()->Node.Get(), Root, Type.PositiveType, ConstraintType.PositiveType, Constraint.Get()->Scope.Get()->Kind == EScopeKind::Class,
				/*bVectorMigration*/ true);
		}

		// A web data sync attribute it had (3694, LSA:3052-3065)
		const FDefinition& Declaration = *Definition.Get();
		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Definition).Get();
		const FDefinitionAttributes& ConstraintAttributes = *Context.Execute(DefinitionAttributesQuery, Project, Constraint).Get();
		for (const TQueryHandle<FBuiltInDefinition>* AttributeClass : {&Table.ExposeToWebDataSyncServiceReadsClass, &Table.ExposeToWebDataSyncServiceWritesClass})
		{
			if (AttributeClass->Identity.IsZero())
			{
				continue;
			}
			const ESpecifier Published = ConstraintAttributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(ConstraintAttributes.Attributes, *AttributeClass);
			const ESpecifier Has = Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, *AttributeClass);
			if (Published == ESpecifier::No || Has == ESpecifier::Yes)
			{
				continue;
			}
			if (Published == ESpecifier::NotHandled || Has == ESpecifier::NotHandled)
			{
				Result.bNotHandled = true;
				continue;
			}
			Report(Declaration.Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_MissingWebDataSyncServiceAttribute,
				uLang::CUTF8String("The published data definition %s is marked with @%s, but the current data definition is not. Removing this attribute is a compatibility breaking change.",
					Declaration.Name.AsCString(), AttributeClass->Get()->Name.AsCString()));
		}

		// The default value an instance member had (LSA:3067-3077)
		if (Declaration.Scope.Get()->Kind == EScopeKind::Class && HasValue(*Constraint.Get()) && !HasValue(Declaration))
		{
			Report(Declaration.Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue,
				"This definition doesn't have a default value, but the published definition does. Removing the default value of an instance member is a compatibility breaking change.");
		}
	}

	// As AnalyzeCompatConstraints of the definition, an enumeration, and Constraint (LSA:3081-3149)
	void CheckEnumeration(const TQueryHandle<FDefinition>& Constraint)
	{
		const EEnumOpenness Openness = Context.Execute(EnumSpecifiersQuery, Project, Definition).Get()->Openness;
		const EEnumOpenness ConstraintOpenness = Context.Execute(EnumSpecifiersQuery, Project, Constraint).Get()->Openness;
		if (Openness == EEnumOpenness::NotHandled || ConstraintOpenness == EEnumOpenness::NotHandled)
		{
			Result.bNotHandled = true;
			return;
		}

		// An open enumeration may be closed, and not a closed one opened
		const bool bOpen = Openness == EEnumOpenness::Open;
		if (ConstraintOpenness != EEnumOpenness::Open && bOpen)
		{
			Report(ScopeNode, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementType,
				uLang::CUTF8String("%s was already published as a <closed> enumeration. Republishing it as an <open> enumeration is not backward compatible.",
					Definition.Get()->Name.AsCString()));
		}
		if (bOpen)
		{
			return;
		}

		bool bEnumeratorAdded = false;
		bool bEnumeratorsNotHandled = false;
		const TConstArrayView<FTypeMember> Enumerators = Context.Execute(TypeMembersQuery, Definition).Get()->Members;
		TArray<TQueryHandle<FTypeMembers>> ConstraintMembers;
		ConstraintMembers.Reserve(Enumerators.Num());
		for (const FTypeMember& Enumerator : Enumerators)
		{
			ConstraintMembers.Add(Enumerator.bNotHandled ? TQueryHandle<FTypeMembers>() : Context.ExecuteAndDemand(TypeMemberQuery, Constraint, Enumerator.Name));
		}
		for (int32 Index = 0; Index < Enumerators.Num(); ++Index)
		{
			const FTypeMember& Enumerator = Enumerators[Index];
			if (Enumerator.bNotHandled || HasNotHandledMember(Constraint, Enumerator.Name))
			{
				bEnumeratorsNotHandled = true;
				continue;
			}
			if (ConstraintMembers[Index].Get()->Members.Num() == 0)
			{
				Report(Enumerator.Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementType,
					"This enumerator is not present in the published definition of the enumeration. Adding enumerators is not allowed as it can break exhaustive case expressions.");
				bEnumeratorAdded = true;
			}
		}

		// With no enumerator added, the enumerators are in the order they were (LSA:3120-3146)
		const TConstArrayView<FTypeMember> ConstraintEnumerators = Context.Execute(TypeMembersQuery, Constraint).Get()->Members;
		if (bEnumeratorsNotHandled || ConstraintEnumerators.ContainsByPredicate([](const FTypeMember& Enumerator) { return Enumerator.bNotHandled; }))
		{
			Result.bNotHandled = true;
			return;
		}
		if (bEnumeratorAdded || Enumerators.Num() != ConstraintEnumerators.Num())
		{
			return;
		}
		for (int32 Index = 0; Index < Enumerators.Num(); ++Index)
		{
			const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, ConstraintEnumerators[Index].Definition).Get();
			if (Link.Kind == EConstrainedDefinitionKind::NotHandled)
			{
				Result.bNotHandled = true;
				return;
			}
			if (Link.Kind != EConstrainedDefinitionKind::Definition || Link.Definition != Enumerators[Index].Definition)
			{
				Report(Enumerators[Index].Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue,
					uLang::CUTF8String("Reordering enumerator values of published <closed> enumeration `%s` is not backwards compatible.", Definition.Get()->Name.AsCString()));
				break;
			}
		}
	}

	// Whether what Type has of Name is not known
	bool HasNotHandledMember(const TQueryHandle<FDefinition>& Type, const uLang::CUTF8String& Name)
	{
		return Context.Execute(TypeMemberQuery, Type, Name).Get()->Members.ContainsByPredicate([](const FTypeMember& Member) { return Member.bNotHandled; });
	}

	// As AnalyzeCompatConstraints of the definition, a union, and Constraint (LSA:3151-3217)
	void CheckUnion(const TQueryHandle<FDefinition>& Constraint)
	{
		// As AsNameCString of the union: of a parametric type "u(t)"
		uLang::CUTF8String UnionName;
		const EUnionOpenness Openness = Context.Execute(UnionSpecifiersQuery, Project, Definition).Get()->Openness;
		const EUnionOpenness ConstraintOpenness = Context.Execute(UnionSpecifiersQuery, Project, Constraint).Get()->Openness;
		if (Openness == EUnionOpenness::NotHandled || ConstraintOpenness == EUnionOpenness::NotHandled || !GetClassName(Context, Project, Definition, UnionName))
		{
			Result.bNotHandled = true;
			return;
		}

		const bool bOpen = Openness == EUnionOpenness::Open;
		if (ConstraintOpenness != EUnionOpenness::Open && bOpen)
		{
			Report(ScopeNode, VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementType,
				uLang::CUTF8String("%s was already published as a <closed> union. Republishing it as an <open> union is not backward compatible.", UnionName.AsCString()));
		}
		if (bOpen)
		{
			return;
		}

		bool bVariantSetChanged = false;
		bool bVariantsNotHandled = false;
		const TConstArrayView<FTypeMember> Variants = Context.Execute(TypeMembersQuery, Definition).Get()->Members;
		TArray<TQueryHandle<FTypeMembers>> ConstraintMembers;
		ConstraintMembers.Reserve(Variants.Num());
		for (const FTypeMember& Variant : Variants)
		{
			ConstraintMembers.Add(Variant.bNotHandled ? TQueryHandle<FTypeMembers>() : Context.ExecuteAndDemand(TypeMemberQuery, Constraint, Variant.Name));
		}
		for (int32 Index = 0; Index < Variants.Num(); ++Index)
		{
			const FTypeMember& Variant = Variants[Index];
			if (Variant.bNotHandled || HasNotHandledMember(Constraint, Variant.Name))
			{
				bVariantsNotHandled = true;
				continue;
			}
			if (ConstraintMembers[Index].Get()->Members.Num() == 0)
			{
				Report(Variant.Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementType,
					"This union variant is not present in the published definition of the union. Adding union variants is not allowed as it can break exhaustive case expressions.");
				bVariantSetChanged = true;
			}
		}

		const TConstArrayView<FTypeMember> ConstraintVariants = Context.Execute(TypeMembersQuery, Constraint).Get()->Members;
		if (bVariantsNotHandled || ConstraintVariants.ContainsByPredicate([](const FTypeMember& Variant) { return Variant.bNotHandled; }))
		{
			Result.bNotHandled = true;
			return;
		}
		if (bVariantSetChanged || Variants.Num() != ConstraintVariants.Num())
		{
			return;
		}
		for (int32 Index = 0; Index < Variants.Num(); ++Index)
		{
			const FTypeMember& Variant = Variants[Index];
			if (Variant.Name != ConstraintVariants[Index].Name)
			{
				// The variants are in the order they were (LSA:3194-3201)
				Report(Variant.Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue,
					uLang::CUTF8String("Reordering union variant values of published union `%s` is not backwards compatible.", UnionName.AsCString()));
				break;
			}

			// The payload of a variant stays (LSA:3203-3212)
			const FUnionVariantType& Type = *Context.Execute(UnionVariantTypeQuery, Project, Variant.Definition).Get();
			const FUnionVariantType& ConstraintType = *Context.Execute(UnionVariantTypeQuery, Project, ConstraintVariants[Index].Definition).Get();
			if (Type.Kind != EUnionVariantTypeKind::HasType || ConstraintType.Kind != EUnionVariantTypeKind::HasType)
			{
				Result.bNotHandled = true;
				continue;
			}
			switch (IsCompatibleType(Type.PositivePayloadType, ConstraintType.PositivePayloadType, /*bEquivalent*/ true))
			{
			case ESubtype::Yes:
				break;
			case ESubtype::No:
				Report(Variant.Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementType,
					uLang::CUTF8String("The payload type of union variant `%s` is not equivalent to the published variant's payload type. Union variant payload types are invariant.",
						Variant.Name.AsCString()));
				break;
			case ESubtype::NotHandled:
			default:
				Result.bNotHandled = true;
				break;
			}
		}
	}

	// As AnalyzeCompatConstraints of the definition, a function, and Constraint (LSA:3219-3249)
	void CheckFunction(const TQueryHandle<FDefinition>& Constraint, VerseLegacy::EPackageRole Root)
	{
		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Definition).Get();
		const FDefinitionAttributes& ConstraintAttributes = *Context.Execute(DefinitionAttributesQuery, Project, Constraint).Get();
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Definition).Get();
		const FFunctionSignature& ConstraintSignature = *Context.Execute(FunctionSignatureQuery, Project, Constraint).Get();

		// As GetTypeCompatibility of the function (LSA:2544-2549): the type of an instance function that is not `final` stays
		const bool bInstanceMember = Definition.Get()->Scope.Get()->Kind == EScopeKind::Class;
		const ESpecifier Final = !bInstanceMember ? ESpecifier::Yes : Attributes.bNotHandled ? ESpecifier::NotHandled : IsFinal(Table, Attributes);
		if (Signature.Kind != EFunctionSignatureKind::HasSignature || ConstraintSignature.Kind != EFunctionSignatureKind::HasSignature || Final == ESpecifier::NotHandled)
		{
			// TODO: the type of a function with no return type, and a signature that is not handled
			Result.bNotHandled = true;
		}
		else
		{
			RequireCompatibleType(Definition.Get()->Node.Get(), Root, TQueryHandle<FType>(Signature.PositiveType), TQueryHandle<FType>(ConstraintSignature.PositiveType),
				Final == ESpecifier::No, /*bVectorMigration*/ false, &Signature.PositiveType, &ConstraintSignature.PositiveType);
		}

		// A constructor stays one, and a function that is none stays none
		const ESpecifier Constructor = Attributes.bNotHandled ? ESpecifier::NotHandled : IsConstructor(Table, Attributes);
		const ESpecifier ConstraintConstructor = ConstraintAttributes.bNotHandled ? ESpecifier::NotHandled : IsConstructor(Table, ConstraintAttributes);
		if (Constructor == ESpecifier::NotHandled || ConstraintConstructor == ESpecifier::NotHandled)
		{
			Result.bNotHandled = true;
		}
		else if (Constructor != ConstraintConstructor)
		{
			Report(Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementType,
				uLang::CUTF8String("This function is a %s function, but its published definition is a %s function. "
					"Changing between constructor and non-constructor function is a compatibility breaking change.",
					Constructor == ESpecifier::Yes ? "constructor" : "non-constructor", ConstraintConstructor == ESpecifier::Yes ? "constructor" : "non-constructor"));
		}
	}

	// As AnalyzeCompatConstraints of the definition, a module alias, and Constraint (LSA:3257-3273): the module it names is
	// the one the module Constraint names constrains
	void CheckModuleAlias(const TQueryHandle<FDefinition>& Constraint)
	{
		const FModuleReference& Module = *Context.Execute(ModuleAliasQuery, Definition).Get();
		const FModuleReference& ConstraintModule = *Context.Execute(ModuleAliasQuery, Constraint).Get();
		if (Module.Kind != EModuleReferenceKind::Module || ConstraintModule.Kind != EModuleReferenceKind::Module)
		{
			// TODO: an alias that names no module
			Result.bNotHandled = true;
			return;
		}

		TQueryHandle<FModuleParts> Remapped = ConstraintModule.Module;
		if (Remapped.Get()->Root != VerseLegacy::EPackageRole::Source)
		{
			const TQueryHandle<FDefinition> RemappedDefinition = RemapScopeDefinition(Context.Execute(ModuleDefinitionQuery, Project, Remapped.Get()->Root, Remapped.Get()->Path));
			if (RemappedDefinition.Identity.IsZero() || !IsModule(*RemappedDefinition.Get()))
			{
				// TODO: a module that constrains what is no module
				Result.bNotHandled = true;
				return;
			}
			Remapped = RemappedDefinition.Get()->Module;
		}
		if (Module.Module != Remapped)
		{
			Report(Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue,
				uLang::CUTF8String("The value of this closed world definition (%s) is incompatible with the value of the published definition (%s).",
					GetModuleQualifiedName(Module.Module).AsCString(), GetModuleQualifiedName(Remapped).AsCString()));
		}
	}

	// As GetQualifiedNameString of a module
	uLang::CUTF8String GetModuleQualifiedName(const TQueryHandle<FModuleParts>& Module)
	{
		return GetQualifiedName(*Context.Execute(ModuleDefinitionQuery, Project, Module.Get()->Root, Module.Get()->Path).Get());
	}

	// As AnalyzeCompatConstraints of the definition, a type alias, and Constraint (LSA:3275-3291): the type it names is the
	// type Constraint names, remapped
	void CheckTypeAlias(const TQueryHandle<FDefinition>& Constraint)
	{
		const FDeclaredType& Type = *Context.Execute(DeclaredTypeQuery, Project, Definition).Get();
		const FDeclaredType& ConstraintType = *Context.Execute(DeclaredTypeQuery, Project, Constraint).Get();
		if (Type.Kind != ETypeExpressionKind::IsType || ConstraintType.Kind != ETypeExpressionKind::IsType)
		{
			Result.bNotHandled = true;
			return;
		}

		FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(*Definition.Get()->Scope.Get())};
		const TQueryHandle<FType> RemappedType = RemapTypeFromCompatConstraintRoot(Context, Project, ConstraintType.PositiveType, &Relation);
		if (RemappedType.IsNullOrEmpty())
		{
			Result.bNotHandled = true;
			return;
		}
		ESubtype Same = IsSubtype(Relation, Type.PositiveType, RemappedType);
		if (Same == ESubtype::Yes)
		{
			Same = IsSubtype(Relation, RemappedType, Type.PositiveType);
		}
		switch (Same)
		{
		case ESubtype::Yes:
			break;
		case ESubtype::No:
			if (IsCodeNotHandled(Context, Type.PositiveType) || IsCodeNotHandled(Context, RemappedType))
			{
				Result.bNotHandled = true;
				break;
			}
			Report(Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_CompatibilityRequirementValue,
				uLang::CUTF8String("The value of this closed world definition (%s) is incompatible with the value of the published definition (%s).",
					AsCode(Context, *Type.PositiveType.Get()).AsCString(), AsCode(Context, *RemappedType.Get()).AsCString()));
			break;
		case ESubtype::NotHandled:
		default:
			Result.bNotHandled = true;
			break;
		}
	}

	// As AnalyzeDefinitionCompatConstraints of the definition and Constraint, a definition that constrains it (LSA:3293-3384)
	void CheckDefinition(const TQueryHandle<FDefinition>& Constraint)
	{
		switch (IsPairAnalyzed(Constraint))
		{
		case ESpecifier::Yes:
			break;
		case ESpecifier::NotHandled:
			Result.bNotHandled = true;
			return;
		case ESpecifier::No:
		default:
			return;
		}

		const FDefinition& Declaration = *Definition.Get();
		const FDefinition& ConstraintDeclaration = *Constraint.Get();
		const VerseLegacy::EPackageRole Root = GetConstraintRoot(ConstraintDeclaration);
		EDefinitionKind Kind = EDefinitionKind::Data;
		EDefinitionKind ConstraintKind = EDefinitionKind::Data;
		const char* KindString = nullptr;
		const char* ConstraintKindString = nullptr;
		if (!GetKind(Declaration, Kind) || !GetKind(ConstraintDeclaration, ConstraintKind) || !GetKindString(Declaration, Kind, KindString)
			|| !GetKindString(ConstraintDeclaration, ConstraintKind, ConstraintKindString))
		{
			Result.bNotHandled = true;
			return;
		}

		// As GetAstNode of the definition
		const bool bScope = IsModule(Declaration) || Kind == EDefinitionKind::Class || Kind == EDefinitionKind::Enumeration || Kind == EDefinitionKind::Union;
		const VerseInc::CExpressionBase* Node = bScope ? ScopeNode : Declaration.Node.Get();
		if (Root == VerseLegacy::EPackageRole::GeneralCompatConstraint)
		{
			CheckAccessibility(Constraint, Node, /*bConstructor*/ false);
			CheckFinal(Constraint, Node);
		}

		bool bInterface = false;
		bool bConstraintInterface = false;
		if (Kind == EDefinitionKind::Class && ConstraintKind == EDefinitionKind::Class
			&& (!IsInterface(Declaration, bInterface) || !IsInterface(ConstraintDeclaration, bConstraintInterface)))
		{
			Result.bNotHandled = true;
			return;
		}
		if (Kind != ConstraintKind || bInterface != bConstraintInterface)
		{
			// A definition of another kind, and a class for an interface (LSA:3329-3345, 3352-3364)
			if (Node == nullptr)
			{
				// TODO: a module with no `module{..}` definition, which has no node
				Result.bNotHandled = true;
				return;
			}
			Report(Node, GetTypeDiagnostic(Root),
				uLang::CUTF8String("The type of this definition (%s) is not compatible with the type of the published definition (%s).", KindString, ConstraintKindString));
			return;
		}

		switch (Kind)
		{
		case EDefinitionKind::Class:
			CheckClass(Constraint, Root, bInterface, Context.Execute(DeclaredTypeQuery, Project, Definition).Get()->PositiveType);
			break;
		case EDefinitionKind::Data:
			CheckData(Constraint, Root);
			break;
		case EDefinitionKind::Enumeration:
			CheckEnumeration(Constraint);
			break;
		case EDefinitionKind::Function:
			CheckFunction(Constraint, Root);
			CheckParametricType(Constraint, Root);
			break;
		case EDefinitionKind::Union:
			CheckUnion(Constraint);
			break;
		case EDefinitionKind::ModuleAlias:
			CheckModuleAlias(Constraint);
			break;
		case EDefinitionKind::TypeAlias:
			CheckTypeAlias(Constraint);
			break;
		case EDefinitionKind::Enumerator:
		case EDefinitionKind::Module:
		case EDefinitionKind::TypeVariable:
		case EDefinitionKind::UnionVariant:
		default:
			break;
		}
	}
};
}

void CompatConstraintValidationQuery(IQueryContext& Context, TOutputHandle<FCompatConstraintValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	FCompatConstraintValidation Result;
	FCompatConstraintCheck Check{Context, Project, Definition, Result};
	const FConstrainingDefinitions& Constraining = *Context.Execute(ConstrainingDefinitionsQuery, Project, Definition).Get();
	Result.bNotHandled = Constraining.bNotHandled;
	if (Constraining.Definitions.Num() > 0)
	{
		Check.FindScopeNode();
		for (const TQueryHandle<FDefinition>& Constraint : Constraining.Definitions)
		{
			Check.CheckDefinition(Constraint);
			Check.CheckLinkedDefinitions(Constraint);
		}
	}
	if (Result.PackageGlitches.Num() == 0)
	{
		Result.Package = TQueryHandle<FDesugaredPackage>();
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Check.Glitches));
}

// Adds the modules that the modules in Module, a module under a compat constraint root, constrain with their definitions linked
static void AddConstrainedModules(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Module, FConstrainedModules& Result)
{
	const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, Module).Get();
	if (Link.Kind != EConstrainedDefinitionKind::Definition || !Link.bMembersLinked)
	{
		return;
	}
	Result.Modules.AddUnique(Link.Definition);

	const FModuleParts& Parts = *Module.Get()->Module.Get();
	for (const FModuleMember& Member : Context.Execute(ModuleMembersQuery, Module.Get()->Module).Get()->Members)
	{
		if (Member.bSubmodule || Member.bModuleDefinition)
		{
			AddConstrainedModules(Context, Project, Context.Execute(ModuleDefinitionQuery, Project, Parts.Root, GetSubmodulePath(Parts.Path, Member.Name)), Result);
		}
	}
}

void ConstrainedModulesQuery(IQueryContext& Context, TOutputHandle<FConstrainedModules> OutHandle, TQueryHandle<FDesugaredProject> Project)
{
	FConstrainedModules Result;
	const FCompatConstraintRootModules& RootModules = *Context.Execute(CompatConstraintRootModulesQuery, Project).Get();
	if (RootModules.SourcePath.IsFilled())
	{
		for (const FCompatConstraintRootModule& Root : RootModules.Roots)
		{
			AddConstrainedModules(Context, Project, Context.Execute(ModuleDefinitionQuery, Project, Root.Root, Root.Path), Result);
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}
