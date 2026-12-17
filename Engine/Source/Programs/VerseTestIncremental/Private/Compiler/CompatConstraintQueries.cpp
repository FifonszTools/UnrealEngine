// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/CompatConstraintQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Templates/UnrealTemplate.h"

#include <cstring>

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
static constexpr uint32 GCompatConstraintRootModulesQueryVersion = 1;

// 1 - initial version: of a module
// 2 - of a definition of a module, a class, an enumeration, a union and the class of a parametric type
// 3 - a function among several candidates constrains the one whose type is a subtype of its remapped type
// 4 - the remapped type of such a function with the class of a parametric type or an instance of one in it
// 5 - a member of a class that is no function constrains what the constrained class itself has of its name, and what
//     that class inherits only where it has none; not of the class of a parametric type. A module whose `module{..}` has
//     a qualifier is linked as one with none
// 6 - of a variant of the union of a parametric type, and the remapped type with such a union or an instance of one in it
// 7 - the qualifier of a definition that is no function plays no part
// 8 - a member of a class that is no function constrains what the constrained class itself has of its name alone
static constexpr uint32 GConstrainedDefinitionQueryVersion = 8;

// 1 - initial version
// 2 - of a member of a class, the definitions of a class that constrains one that inherits the member
// 3 - a member of a class that is no function has those of a class that constrains its own class alone
static constexpr uint32 GConstrainingDefinitionsQueryVersion = 3;

// 1 - initial version
// 2 - no member that is no function constrains what is inherited, but in the class of a parametric type
static constexpr uint32 GInheritedMemberConstraintsQueryVersion = 2;

static void RegisterCompatConstraintQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&CompatConstraintRootModulesQuery, "CompatConstraintRootModulesQuery")
		.AddVersion(GCompatConstraintRootModulesQueryVersion);

	// For the kinds of the definitions, what a class has of a name by the override links, the qualifier of a name, and
	// IsConstructorFunctionBody
	FQueryRegistration& Constrained = Session.RegisterQuery(&ConstrainedDefinitionQuery, "ConstrainedDefinitionQuery")
		.AddVersion(GConstrainedDefinitionQueryVersion);
	AddIdentifierLookup(Constrained);
	AddFunctionSignatureAnalysis(Constrained);
	AddTypeRelations(Constrained);

	AddIdentifierLookup(Session.RegisterQuery(&ConstrainingDefinitionsQuery, "ConstrainingDefinitionsQuery")
		.AddVersion(GConstrainingDefinitionsQueryVersion));

	// For the kinds of the definitions and IsConstructorFunctionBody
	FQueryRegistration& Inherited = Session.RegisterQuery(&InheritedMemberConstraintsQuery, "InheritedMemberConstraintsQuery")
		.AddVersion(GInheritedMemberConstraintsQueryVersion);
	AddIdentifierLookup(Inherited);
	AddFunctionSignatureAnalysis(Inherited);
}
static const FQueryRegistrar GCompatConstraintQueriesRegistrar(&RegisterCompatConstraintQueries);

void CompatConstraintRootModulesQuery(IQueryContext& Context, TOutputHandle<FCompatConstraintRootModules> OutHandle, TQueryHandle<FDesugaredProject> Project)
{
	using VerseLegacy::EPackageRole;
	using VerseLegacy::EVerseScope;

	// The order of the loop over the roots (LSA:4112-4115)
	FCompatConstraintRootModules Result;
	for (const EPackageRole Role : {EPackageRole::GeneralCompatConstraint, EPackageRole::PersistenceCompatConstraint, EPackageRole::PersistenceSoftCompatConstraint})
	{
		Result.Roots.Add(FCompatConstraintRootModule{Role, uLang::CUTF8String()});
	}

	for (const TQueryHandle<FCompilationUnit>& Unit : Project.Get()->CompilationUnits)
	{
		for (const FCompilationUnitPackage& UnitPackage : Unit.Get()->Packages)
		{
			const VerseLegacy::CSourcePackage::SSettings& Settings = UnitPackage.Package.Get()->Settings.Get()->Settings;
			if (!IsValidVersePath(Settings._VersePath))
			{
				// No root module (AnalyzePackage, LSA:4222-4227)
				continue;
			}

			if (Settings._Role == EPackageRole::Source)
			{
				if (Settings._VerseScope == EVerseScope::InternalUser || Settings._VerseScope == EVerseScope::PublicUser)
				{
					Result.SourcePath = Settings._VersePath;
				}
				continue;
			}
			for (FCompatConstraintRootModule& Root : Result.Roots)
			{
				if (Root.Root == Settings._Role)
				{
					Root.Path = Settings._VersePath;
				}
			}
		}
	}

	Result.Roots.RemoveAll([](const FCompatConstraintRootModule& Root) { return Root.Path.IsEmpty(); });
	OutHandle.Finalize(MoveTemp(Result));
}

// Whether Path is Prefix or the path of a module in the module at Prefix
static bool IsPathAtOrUnder(const uLang::CUTF8String& Path, const uLang::CUTF8String& Prefix)
{
	const int32 PrefixLength = Prefix.ByteLen();
	if (Path.ByteLen() < PrefixLength || std::strncmp(Path.AsCString(), Prefix.AsCString(), PrefixLength) != 0)
	{
		return false;
	}
	return Path.ByteLen() == PrefixLength || Path.AsCString()[PrefixLength] == '/';
}

// As LowestCommonAncestorByName of the modules at Left and Right (LSA:179-205): the longest path both start with, segment by
// segment from the root. Empty if their first segments differ.
static uLang::CUTF8String GetCommonModulePath(const uLang::CUTF8String& Left, const uLang::CUTF8String& Right)
{
	uLang::CUTF8String Common = Left;
	while (Common.IsFilled() && !IsPathAtOrUnder(Right, Common))
	{
		Common = GetParentModulePath(Common);
	}
	return Common;
}

// The last segment of Path, the name of the module at it
static uLang::CUTF8String GetModuleName(const uLang::CUTF8String& Path)
{
	const char* LastSlash = std::strrchr(Path.AsCString(), '/');
	return uLang::CUTF8String(LastSlash != nullptr ? LastSlash + 1 : Path.AsCString());
}

// Whether Definition, a member of the source, is written with a qualifier
static bool HasWrittenQualifier(const FDefinition& Definition)
{
	const VerseInc::CExpressionBase& Node = *Definition.Node.Get();
	const VerseInc::CExprIdentifierUnresolved* Name = Node.GetNodeType() == VerseInc::EAstNodeType::Definition ? GetDefinedName(static_cast<const VerseInc::CExprDefinition&>(Node)) : nullptr;
	return Name != nullptr && Name->Qualifier();
}

TQueryHandle<FModuleParts> GetConstrainedModule(IQueryContext& Context, const FModuleParts& Module, bool* bOutMembersLinked, bool* bOutNotHandled)
{
	if (Module.Root == VerseLegacy::EPackageRole::Source)
	{
		return TQueryHandle<FModuleParts>();
	}

	const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Module.Project, Context.Execute(ModuleDefinitionQuery, Module.Project, Module.Root, Module.Path)).Get();
	if (bOutNotHandled != nullptr)
	{
		*bOutNotHandled = Link.Kind == EConstrainedDefinitionKind::NotHandled;
	}
	if (Link.Kind != EConstrainedDefinitionKind::Definition || !IsModule(*Link.Definition.Get()))
	{
		return TQueryHandle<FModuleParts>();
	}
	if (bOutMembersLinked != nullptr)
	{
		*bOutMembersLinked = Link.bMembersLinked;
	}
	return Link.Definition.Get()->Module;
}

// What the module Definition is of constrains
static void LinkModule(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition, FConstrainedDefinition& Result)
{
	// Nothing is linked with no source root module, and nothing of a role with no root module (LSA:4105-4120)
	const FModuleParts& Module = *Definition.Module.Get();
	const FCompatConstraintRootModules& RootModules = *Context.Execute(CompatConstraintRootModulesQuery, Project).Get();
	const FCompatConstraintRootModule* RootModule = RootModules.Roots.FindByPredicate([&Module](const FCompatConstraintRootModule& Root) { return Root.Root == Module.Root; });
	if (RootModule == nullptr || RootModules.SourcePath.IsEmpty())
	{
		return;
	}

	if (Module.Path == RootModule->Path)
	{
		// As RootModule->SetConstrainedDefinition(*SourceRootModule), before any definition is linked by its name (LSA:4141)
		Result.Kind = EConstrainedDefinitionKind::Definition;
		Result.Definition = Context.Execute(ModuleDefinitionQuery, Project, VerseLegacy::EPackageRole::Source, RootModules.SourcePath);
		Result.bMembersLinked = true;
		return;
	}

	// The scopes from the parent of the root module up to the common ancestor are marked as visited, the root with them
	// where there is none: their definitions are not linked (LSA:4122-4135)
	const uLang::CUTF8String CommonPath = GetCommonModulePath(RootModule->Path, RootModules.SourcePath);
	const auto IsMarked = [&RootModule, &CommonPath](const uLang::CUTF8String& Path)
	{
		return Path != RootModule->Path && IsPathAtOrUnder(RootModule->Path, Path) && Path != CommonPath && !IsPathAtOrUnder(CommonPath, Path);
	};

	// As LinkScopeCompatConstraints of the scope the module is a definition of, with what that scope constrains: of the root
	// the program (LSA:4148), of a module the module it constrains (LSA:3927-3929)
	const uLang::CUTF8String Name = GetModuleName(Module.Path);
	const uLang::CUTF8String ParentPath = GetParentModulePath(Module.Path);
	TArray<TQueryHandle<FDefinition>> Candidates;
	if (ParentPath.IsEmpty())
	{
		if (CommonPath.IsEmpty())
		{
			return;
		}
		Candidates = FindProgramDefinitions(Context, Project, Name);
	}
	else
	{
		const FConstrainedDefinition& Parent = *Context.Execute(ConstrainedDefinitionQuery, Project, Context.Execute(ModuleDefinitionQuery, Project, Module.Root, ParentPath)).Get();
		if (Parent.Kind == EConstrainedDefinitionKind::NotHandled)
		{
			Result.Kind = EConstrainedDefinitionKind::NotHandled;
			return;
		}
		if (Parent.Kind != EConstrainedDefinitionKind::Definition || !Parent.bMembersLinked)
		{
			return;
		}

		const TQueryHandle<FModuleParts> ConstrainedScope = Parent.Definition.Get()->Module;
		if (Context.Execute(ModuleMemberQuery, ConstrainedScope, Name).Get()->bNotHandled)
		{
			// TODO: a declaration of the name in the constrained module that may be no definition (ModuleMembersQuery)
			Result.Kind = EConstrainedDefinitionKind::NotHandled;
			return;
		}
		Candidates = FindModuleDefinitions(Context, ConstrainedScope, Name);
	}

	// A qualifier written on a `module{..}` definition takes no candidate away: a module is linked before the qualifier of
	// any definition is analyzed (ProcessQualifier, LSA:4792-4805, 5320), so with none (LSA:3872-3875)
	if (Candidates.Num() == 0)
	{
		Result.Kind = EConstrainedDefinitionKind::Missing;
	}
	else if (Candidates.Num() == 1)
	{
		// Linked whatever the definition is, and the definitions of the two linked if it is a module too (LSA:3911-3929)
		Result.Kind = EConstrainedDefinitionKind::Definition;
		Result.Definition = Candidates[0];
		Result.bMembersLinked = IsModule(*Candidates[0].Get()) && !IsMarked(Module.Path);
	}
	else
	{
		// A module is no function: every candidate is left (LSA:3879-3907)
		Result.Kind = EConstrainedDefinitionKind::Several;
		Result.Candidates = MoveTemp(Candidates);
	}
}

// As CDefinition::GetKind of Definition. False where it is not stated.
static bool GetLinkedDefinitionKind(IQueryContext& Context, const FDefinition& Definition, EDefinitionKind& OutKind)
{
	if (IsModule(Definition))
	{
		OutKind = EDefinitionKind::Module;
		return true;
	}

	// TODO: the kind of a built-in definition, which a package of the legacy compiler's own modules constrains
	return IsSourceMember(Definition) && GetDefinitionKind(Context, Definition, OutKind);
}

// Whether the legacy compiler links a definition written at Site: a definition of a module, a class, an enumeration or a
// union. LinkFunctionCompatConstraints links no parameter and no type variable (LSA:3787-3793), and nothing links a local.
static bool IsLinkedSite(EDefinitionSite Site)
{
	switch (Site)
	{
	case EDefinitionSite::Member:
	case EDefinitionSite::ClassMember:
	case EDefinitionSite::Enumerator:
	case EDefinitionSite::UnionVariant:
		return true;
	case EDefinitionSite::Parameter:
	case EDefinitionSite::TypeVariable:
	case EDefinitionSite::Local:
	case EDefinitionSite::GeneratedLocal:
	default:
		return false;
	}
}

bool GetParametricTypeKind(IQueryContext& Context, const FDefinition& Function, EDefinitionKind& OutKind)
{
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (GetClassMacroCall(Context, Function, ClassKind) != nullptr && !IsConstructorFunctionBody(Context, Function))
	{
		OutKind = EDefinitionKind::Class;
		return true;
	}
	if (Function.Kind == EDeclarationKind::Function && GetUnionMacroCall(Context, Function) != nullptr)
	{
		OutKind = EDefinitionKind::Union;
		return true;
	}
	return false;
}

bool IsSameParametricType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function, const TQueryHandle<FDefinition>& ConstrainedFunction,
	bool& bOutSame, bool* bOutSameKind)
{
	bOutSame = false;
	EDefinitionKind Kind = EDefinitionKind::Class;
	EDefinitionKind ConstrainedKind = EDefinitionKind::Class;
	if (!GetParametricTypeKind(Context, *Function.Get(), Kind) || !GetParametricTypeKind(Context, *ConstrainedFunction.Get(), ConstrainedKind))
	{
		return true;
	}
	if (bOutSameKind != nullptr)
	{
		*bOutSameKind = Kind == ConstrainedKind;
	}
	else if (Kind != ConstrainedKind)
	{
		// A class and a union: no definition of the two is linked (LSA:3916-3947)
		return true;
	}

	// TODO: the name of the class of a parametric type whose signature is not handled (GetClassName)
	uLang::CUTF8String ClassName;
	uLang::CUTF8String ConstrainedClassName;
	if (!GetClassName(Context, Project, Function, ClassName) || !GetClassName(Context, Project, ConstrainedFunction, ConstrainedClassName))
	{
		return false;
	}
	bOutSame = ClassName == ConstrainedClassName;
	return true;
}

TQueryHandle<FType> GetParametricType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function)
{
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
	{
		return {};
	}
	const FTypeType* TypeType = GetNormalType(Signature.PositiveType.Get()->ReturnType).Get()->As<FTypeType>();
	if (TypeType == nullptr || TypeType->PositiveType.IsNullOrEmpty())
	{
		return {};
	}
	const TQueryHandle<FType> Type = GetNormalType(TypeType->PositiveType);
	return Type.Get()->Kind == ETypeKind::Class || Type.Get()->Kind == ETypeKind::Union ? Type : TQueryHandle<FType>();
}

// As CClass::FindDefinitions of Name with EMemberOrigin::InheritedOrOriginal (LegacySemanticClass.cpp:638-646): what Class has
// of the name, then what it inherits, without what a definition found before overrides. False if not handled.
static bool FindClassDefinitions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const uLang::CUTF8String& Name,
	TArray<TQueryHandle<FDefinition>>& OutDefinitions)
{
	if (GetClassOverrideLookupKind(Context, Project, Class, Name) != EIdentifierLookupKind::Scope)
	{
		// TODO: what a class has of a name where a super type, a member or an override link of it is not handled
		return false;
	}

	TArray<TQueryHandle<FDefinition>> Visited;
	for (const FClassDefinition& Definition : Context.Execute(ClassDefinitionsQuery, Project, Class, Name, MAX_uint64).Get()->Definitions)
	{
		bool bNotHandled = false;
		if (TryMarkOverriddenDefinitionsVisited(Context, Project, Definition.Definition, Visited, bNotHandled))
		{
			OutDefinitions.Add(Definition.Definition);
		}
		if (bNotHandled)
		{
			return false;
		}
	}
	return true;
}

// As _Qualifier.GetConstrainedQualifier() of Definition (LegacyDefinition.cpp:18-44): the qualifier written on its name, of
// a type or a function what that constrains. False if not handled.
static bool GetConstrainedQualifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FQualifier& OutQualifier)
{
	const FDefinitionQualifier Written = AnalyzeDefinitionQualifier(Context, Definition);
	if (Written.Kind != EIdentifierLookupKind::Scope)
	{
		return false;
	}

	OutQualifier = Written.Qualifier;
	if (Written.Qualifier.Type != FQualifier::EType::NominalType && Written.Qualifier.Type != FQualifier::EType::LogicalScope)
	{
		return true;
	}

	// The legacy compiler asserts that what the qualifier names constrains a type, or a function
	// TODO: a qualifier that names what constrains nothing, or a definition of another kind
	if (Written.Qualifier.Definition == Definition)
	{
		return false;
	}
	const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, Written.Qualifier.Definition).Get();
	EDefinitionKind Kind = EDefinitionKind::Data;
	EDefinitionKind ConstrainedKind = EDefinitionKind::Data;
	if (Link.Kind != EConstrainedDefinitionKind::Definition || !GetLinkedDefinitionKind(Context, *Written.Qualifier.Definition.Get(), Kind)
		|| !GetLinkedDefinitionKind(Context, *Link.Definition.Get(), ConstrainedKind) || Kind != ConstrainedKind)
	{
		return false;
	}
	OutQualifier.Definition = Link.Definition;
	return true;
}

// The root a definition of the source is under
static VerseLegacy::EPackageRole GetDefinitionRoot(const FDefinition& Definition)
{
	return IsModule(Definition) ? Definition.Module.Get()->Root : GetRootRole(*Definition.Scope.Get());
}

namespace
{
// One remapping of a type from a compat constraint root
struct FTypeRemap
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	bool bNotHandled = false;

	// The relation whose flow types the type may have in it. Null: a type with a flow type is not handled.
	FTypeRelationContext* Relation = nullptr;

	// A class that is replaced too. Null for none.
	FClassSubstitution* Substitution = nullptr;

	// As SFlowTypeMapping: a flow type of the relation and the flow type it is remapped to
	struct FRemappedSlot
	{
		int32 Slot = INDEX_NONE;
		int32 RemappedSlot = INDEX_NONE;
		TQueryHandle<FType> RemappedType;
	};
	TArray<FRemappedSlot, TInlineAllocator<8>> RemappedSlots;

	// As the remapping of a flow type (LSA:3526-3548): the slot of a new flow type of the relation with the constraints of
	// Slot, its child remapped, and flow edges to what the flow types Slot has edges to are remapped to
	int32 RemapSlot(int32 Slot)
	{
		for (const FRemappedSlot& Remapped : RemappedSlots)
		{
			if (Remapped.Slot == Slot)
			{
				return Remapped.RemappedSlot;
			}
		}

		const FFlowSlot FlowType = Relation->FlowSlots->Slots[Slot];
		const TQueryHandle<FType> RemappedType = CreateFlowType(*Relation, FlowType.Polarity);
		const int32 RemappedSlot = RemappedType.Get()->As<FSlotType>()->Index;
		RemappedSlots.Add(FRemappedSlot{Slot, RemappedSlot, RemappedType});

		const TQueryHandle<FType> RemappedChild = Remap(FlowType.Child, FlowType.Polarity);
		{
			FFlowSlot& RemappedFlowType = Relation->FlowSlots->Slots[RemappedSlot];
			RemappedFlowType.Constraints = FlowType.Constraints;
			RemappedFlowType.bConstraintsNotHandled = FlowType.bConstraintsNotHandled;
			RemappedFlowType.Child = RemappedChild.IsNullOrEmpty() ? FlowType.Child : RemappedChild;
		}
		for (const int32 FlowEdge : FlowType.FlowEdges)
		{
			const int32 RemappedFlowEdge = RemapSlot(FlowEdge);
			Relation->FlowSlots->Slots[RemappedSlot].FlowEdges.Add(RemappedFlowEdge);
		}
		return RemappedSlot;
	}

	// As the remapping of a class or a union of a parametric type (LSA:3676-3688, 3702-3708), NormalType, the type or an
	// instance of it: the type itself of what the type of its function, Declaration, constrains, and with nothing
	// constrained the type itself of its own function, whatever the arguments of an instance are. Null if the type is as
	// it is.
	TQueryHandle<FType> RemapParametricType(const TQueryHandle<FType>& NormalType, const TQueryHandle<FDefinition>& Declaration)
	{
		TQueryHandle<FDefinition> Function = Declaration;
		if (GetDefinitionRoot(*Function.Get()) != VerseLegacy::EPackageRole::Source)
		{
			const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, Function).Get();
			bool bSameClass = false;
			bool bSameKind = false;
			if (Link.Kind == EConstrainedDefinitionKind::NotHandled
				|| (Link.Kind == EConstrainedDefinitionKind::Definition && !IsSameParametricType(Context, Project, Function, Link.Definition, bSameClass, &bSameKind)))
			{
				bNotHandled = true;
				return {};
			}
			if (bSameClass)
			{
				Function = Link.Definition;
			}
		}

		const TQueryHandle<FType> Generalized = GetParametricType(Context, Project, Function);
		if (Generalized.IsNullOrEmpty())
		{
			bNotHandled = true;
			return {};
		}
		return Generalized == NormalType ? TQueryHandle<FType>() : Generalized;
	}

	// As RemappedTypeDefinitionAsType of what the definition of a nominal type constrains (LSA:3469-3493). Null if the type is
	// as it is.
	TQueryHandle<FType> RemapDefinition(const FTypeDefinition& Definition)
	{
		// A built-in definition and a definition of the program constrain nothing
		if (Definition.Declaration.Identity.IsZero() || GetDefinitionRoot(*Definition.Declaration.Get()) == VerseLegacy::EPackageRole::Source)
		{
			return {};
		}

		const FConstrainedDefinition& Link = *Context.Execute(ConstrainedDefinitionQuery, Project, Definition.Declaration).Get();
		if (Link.Kind == EConstrainedDefinitionKind::NotHandled)
		{
			bNotHandled = true;
			return {};
		}
		if (Link.Kind != EConstrainedDefinitionKind::Definition)
		{
			return {};
		}

		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!GetLinkedDefinitionKind(Context, *Link.Definition.Get(), Kind))
		{
			bNotHandled = true;
			return {};
		}
		TQueryHandle<FType> Remapped;
		switch (Kind)
		{
		case EDefinitionKind::Class:
		case EDefinitionKind::Enumeration:
		case EDefinitionKind::Union:
			// The positive type of the definition: a class, an enumeration or a union that is not parametric
			Remapped = Context.Execute(DeclaredTypeQuery, Project, Link.Definition).Get()->PositiveType;
			bNotHandled = bNotHandled || Remapped.IsNullOrEmpty();
			return Remapped;
		case EDefinitionKind::Module:
			return GetModuleType(Context, Link.Definition);
		case EDefinitionKind::ModuleAlias:
		case EDefinitionKind::TypeAlias:
		case EDefinitionKind::TypeVariable:
			// TODO: the module of a module alias, the type of a type alias, and a type variable (LSA:3481-3483)
			bNotHandled = true;
			return {};
		case EDefinitionKind::Data:
		case EDefinitionKind::Enumerator:
		case EDefinitionKind::Function:
		case EDefinitionKind::UnionVariant:
		default:
			return {};
		}
	}

	// As RemapTypeFromCompatConstraintRoot (LSA:3525-3712). Null if the type is as it is.
	TQueryHandle<FType> Remap(const TQueryHandle<FType>& Type, ETypePolarity Polarity)
	{
		if (const FSlotType* Slot = Type.Get()->As<FSlotType>())
		{
			if (Relation == nullptr || Relation->FlowSlots == nullptr || !Relation->FlowSlots->Slots.IsValidIndex(Slot->Index))
			{
				// A flow type of no relation
				bNotHandled = true;
				return {};
			}
			const int32 RemappedSlot = RemapSlot(Slot->Index);
			return RemappedSlots.FindByPredicate([RemappedSlot](const FRemappedSlot& Remapped) { return Remapped.RemappedSlot == RemappedSlot; })->RemappedType;
		}

		const TQueryHandle<FType> NormalType = GetNormalType(Type);
		const FType& Normal = *NormalType.Get();
		switch (Normal.Kind)
		{
		case ETypeKind::Unknown:
		case ETypeKind::False:
		case ETypeKind::True:
		case ETypeKind::Void:
		case ETypeKind::Any:
		case ETypeKind::Comparable:
		case ETypeKind::Object:
		case ETypeKind::Persistable:
		case ETypeKind::Logic:
		case ETypeKind::Int:
		case ETypeKind::Rational:
		case ETypeKind::Float:
		case ETypeKind::Char8:
		case ETypeKind::Char32:
		case ETypeKind::Path:
		case ETypeKind::Range:
			return {};
		case ETypeKind::Variable:
			// A type variable constrains nothing
			return {};
		case ETypeKind::Class:
		{
			const FClassType& Class = *Normal.As<FClassType>();
			if (Substitution != nullptr && Class.Definition.Declaration == Substitution->Class)
			{
				// As LSA:3679-3686
				++Substitution->NumSubstituted;
				return Substitution->Type;
			}
			if (!Class.Definition.Declaration.Identity.IsZero() && Class.Definition.Declaration.Get()->Kind == EDeclarationKind::Function)
			{
				return RemapParametricType(NormalType, Class.Definition.Declaration);
			}
			if (Class.TypeVariableSubstitutions.Num() > 0)
			{
				// TODO: an instance of a built-in parametric class
				bNotHandled = true;
				return {};
			}
			return RemapDefinition(Class.Definition);
		}
		case ETypeKind::Union:
		{
			const FUnionType& Union = *Normal.As<FUnionType>();
			if (!Union.Definition.Declaration.Identity.IsZero() && Union.Definition.Declaration.Get()->Kind == EDeclarationKind::Function)
			{
				return RemapParametricType(NormalType, Union.Definition.Declaration);
			}
			if (Union.TypeVariableSubstitutions.Num() > 0)
			{
				// TODO: an instance of a built-in parametric union
				bNotHandled = true;
				return {};
			}
			return RemapDefinition(Union.Definition);
		}
		case ETypeKind::Module:
		case ETypeKind::Enumeration:
			return RemapDefinition(static_cast<const FDefinitionType&>(Normal).Definition);
		case ETypeKind::Array:
		case ETypeKind::Generator:
		case ETypeKind::Map:
		case ETypeKind::Pointer:
		case ETypeKind::Reference:
		case ETypeKind::Option:
		case ETypeKind::TypeType:
		case ETypeKind::Tuple:
		case ETypeKind::Function:
		case ETypeKind::Named:
			// The type made anew of its remapped parts
			return TransformType(Context, NormalType, Polarity, [this](const TQueryHandle<FType>& Part, ETypePolarity PartPolarity) { return Remap(Part, PartPolarity); });
		case ETypeKind::Alias:
		case ETypeKind::Slot:
		default:
			// A normal type is no alias and no flow type
			bNotHandled = true;
			return {};
		}
	}
};
}

TQueryHandle<FType> RemapTypeFromCompatConstraintRoot(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FType>& Type, FTypeRelationContext* Relation,
	FClassSubstitution* Substitution)
{
	FTypeRemap Remap{Context, Project};
	Remap.Relation = Relation;
	Remap.Substitution = Substitution;
	const TQueryHandle<FType> Remapped = Remap.Remap(Type, ETypePolarity::Positive);
	if (Remap.bNotHandled)
	{
		return {};
	}
	return Remapped.IsNullOrEmpty() ? Type : Remapped;
}

// As Instantiate(Function)._Type of a function with no type variable. Null if not handled.
static TQueryHandle<FType> GetInstantiatedFunctionType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function)
{
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || Signature.PositiveType.Get()->TypeVariables.Num() > 0)
	{
		// TODO: a signature that is not handled, and Instantiate of a function with type variables (LSA:23807-23898)
		return {};
	}
	return TQueryHandle<FType>(Signature.PositiveType);
}

// As the choice LinkDefinitionCompatConstraint makes among several candidates for a function (LSA:3877-3909): the functions
// whose type is a subtype of the function's, with the types of the compat constraint root in it remapped, and every candidate
// that is no function. False if not handled.
static bool FilterFunctionCandidates(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function, TArray<TQueryHandle<FDefinition>>& Candidates)
{
	const TQueryHandle<FType> FunctionType = GetInstantiatedFunctionType(Context, Project, Function);
	const TQueryHandle<FType> RemappedType = FunctionType.IsNullOrEmpty() ? FunctionType : RemapTypeFromCompatConstraintRoot(Context, Project, FunctionType);
	if (RemappedType.IsNullOrEmpty())
	{
		return false;
	}

	for (auto CandidateIt = Candidates.CreateIterator(); CandidateIt; ++CandidateIt)
	{
		const FDefinition& Candidate = *CandidateIt->Get();
		if (!IsSourceMember(Candidate) || Candidate.Kind != EDeclarationKind::Function)
		{
			continue;
		}
		const TQueryHandle<FType> CandidateType = GetInstantiatedFunctionType(Context, Project, *CandidateIt);
		if (CandidateType.IsNullOrEmpty())
		{
			return false;
		}

		// The package of the scope the candidates are of (LSA:4032)
		FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(*Candidate.Scope.Get())};
		switch (IsSubtype(Relation, CandidateType, RemappedType))
		{
		case ESubtype::Yes:
			break;
		case ESubtype::No:
			CandidateIt.RemoveCurrent();
			break;
		case ESubtype::NotHandled:
		default:
			return false;
		}
	}
	return true;
}

// What Definition, a definition that is no module, constrains: as LinkDefinitionCompatConstraint with the scope that the
// scope Definition is of constrains (LSA:3859-3947)
static void LinkMember(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& DefinitionHandle, FConstrainedDefinition& Result)
{
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (!IsSourceMember(Definition) || !IsLinkedSite(Definition.Site))
	{
		return;
	}

	if (Definition.Kind == EDeclarationKind::Module)
	{
		// A `module{..}` definition is no definition of its own: what its module constrains
		const TQueryHandle<FModuleParts> Module = GetDefinedModule(Context, DefinitionHandle);
		if (!Module.Identity.IsZero())
		{
			Result = *Context.Execute(ConstrainedDefinitionQuery, Project, Context.Execute(ModuleDefinitionQuery, Project, Module.Get()->Root, Module.Get()->Path)).Get();
		}
		return;
	}

	// The definitions of a scope are linked where the scope's definition constrains one of its kind (LSA:3916-3947)
	const TQueryHandle<FDefinition> Enclosing = GetEnclosingDefinition(Context, Project, Definition);
	if (Enclosing.Identity.IsZero())
	{
		return;
	}
	const FConstrainedDefinition& Parent = *Context.Execute(ConstrainedDefinitionQuery, Project, Enclosing).Get();
	if (Parent.Kind == EConstrainedDefinitionKind::NotHandled)
	{
		Result.Kind = EConstrainedDefinitionKind::NotHandled;
		return;
	}
	if (Parent.Kind != EConstrainedDefinitionKind::Definition || !Parent.bMembersLinked)
	{
		return;
	}

	// A function is linked once its qualifier is analyzed (LSA:4040, 9995). The qualifier of any other definition is
	// analyzed after the definition is linked, and plays no part (LSA:4796, 21763, 24906).
	EDefinitionKind Kind = EDefinitionKind::Data;
	FQualifier Qualifier;
	if (!GetLinkedDefinitionKind(Context, Definition, Kind) || (Kind == EDefinitionKind::Function && !GetConstrainedQualifier(Context, Project, DefinitionHandle, Qualifier)))
	{
		Result.Kind = EConstrainedDefinitionKind::NotHandled;
		return;
	}

	// As ConstrainedDefinitionScope.FindDefinitions of the name with EMemberOrigin::InheritedOrOriginal (LSA:3872-3875)
	const TQueryHandle<FDefinition>& ConstrainedScope = Parent.Definition;
	const FScope& LogicalScope = *GetLogicalScope(Definition.Scope).Get();
	TArray<TQueryHandle<FDefinition>> Candidates;
	bool bHandled = true;
	switch (LogicalScope.Kind)
	{
	case EScopeKind::ModulePart:
	{
		// As CModule::FindDefinitions of a module of the program, which constrains none
		const TQueryHandle<FModuleParts>& ConstrainedModule = ConstrainedScope.Get()->Module;
		if (Context.Execute(ModuleMemberQuery, ConstrainedModule, Definition.Name).Get()->bNotHandled)
		{
			// TODO: a declaration of the name in the constrained module that may be no definition (ModuleMembersQuery)
			bHandled = false;
			break;
		}
		Candidates = FindModuleDefinitions(Context, ConstrainedModule, Definition.Name, Qualifier);
		break;
	}
	case EScopeKind::Class:
	case EScopeKind::Union:
	{
		EDefinitionKind EnclosingKind = EDefinitionKind::Data;
		if (!GetLinkedDefinitionKind(Context, *Enclosing.Get(), EnclosingKind))
		{
			bHandled = false;
			break;
		}
		if (EnclosingKind == EDefinitionKind::Function)
		{
			// The class or the union of a parametric type is a definition of its function, which LinkFunctionCompatConstraints
			// links to what the constrained function has of its name, as "c(t)": the type of that function, if it is a
			// parametric type with parameters of the same names (LSA:3783-3794)
			bool bSameTypeName = false;
			if (!IsSameParametricType(Context, Project, Enclosing, ConstrainedScope, bSameTypeName))
			{
				bHandled = false;
				break;
			}
			if (!bSameTypeName)
			{
				return;
			}
		}
		if (LogicalScope.Kind == EScopeKind::Class && (Kind == EDefinitionKind::Function || EnclosingKind == EDefinitionKind::Function))
		{
			// A function is linked once the classes have their super types, and the class of a parametric type with its
			// function, so after them too (LinkScopeCompatConstraints, LinkFunctionCompatConstraints)
			bHandled = FindClassDefinitions(Context, Project, ConstrainedScope, Definition.Name, Candidates);
			break;
		}

		// What is no function is linked with its class, before a class has its super types: to what the class itself has
		// of the name
	}
	[[fallthrough]];
	case EScopeKind::Enumeration:
		for (const FTypeMember& Member : Context.Execute(TypeMemberQuery, ConstrainedScope, Definition.Name).Get()->Members)
		{
			bHandled = bHandled && !Member.bNotHandled;
			Candidates.Add(Member.Definition);
		}
		break;
	case EScopeKind::Program:
	case EScopeKind::Snippet:
	case EScopeKind::Function:
	case EScopeKind::CompatConstraintRoot:
	default:
		return;
	}

	if (bHandled && !Qualifier.IsUnspecified() && LogicalScope.Kind != EScopeKind::ModulePart)
	{
		// As the qualifier of CLogicalScope::FindDefinitions (LegacySemanticScope.cpp:955-957)
		for (auto CandidateIt = Candidates.CreateIterator(); CandidateIt && bHandled; ++CandidateIt)
		{
			FQualifier ImplicitQualifier;
			bHandled = GetImplicitQualifier(Context, Project, *CandidateIt, ImplicitQualifier);
			if (bHandled && !(ImplicitQualifier == Qualifier))
			{
				CandidateIt.RemoveCurrent();
			}
		}
	}

	if (bHandled && Candidates.Num() > 1 && Kind == EDefinitionKind::Function
		&& Candidates.ContainsByPredicate([](const TQueryHandle<FDefinition>& Candidate) { return Candidate.Get()->Kind == EDeclarationKind::Function; }))
	{
		bHandled = FilterFunctionCandidates(Context, Project, DefinitionHandle, Candidates);
	}

	EDefinitionKind ConstrainedKind = EDefinitionKind::Data;
	if (!bHandled || (Candidates.Num() == 1 && !GetLinkedDefinitionKind(Context, *Candidates[0].Get(), ConstrainedKind)))
	{
		Result.Kind = EConstrainedDefinitionKind::NotHandled;
	}
	else if (Candidates.Num() == 0)
	{
		Result.Kind = EConstrainedDefinitionKind::Missing;
	}
	else if (Candidates.Num() == 1)
	{
		Result.Kind = EConstrainedDefinitionKind::Definition;
		Result.Definition = Candidates[0];

		// The definitions of the two are linked if they are of one kind (LSA:3916-3947)
		switch (Kind)
		{
		case EDefinitionKind::Class:
		case EDefinitionKind::Enumeration:
		case EDefinitionKind::Function:
		case EDefinitionKind::Union:
			Result.bMembersLinked = ConstrainedKind == Kind;
			break;
		case EDefinitionKind::Data:
		case EDefinitionKind::Enumerator:
		case EDefinitionKind::Module:
		case EDefinitionKind::ModuleAlias:
		case EDefinitionKind::TypeAlias:
		case EDefinitionKind::TypeVariable:
		case EDefinitionKind::UnionVariant:
		default:
			break;
		}
	}
	else
	{
		Result.Kind = EConstrainedDefinitionKind::Several;
		Result.Candidates = MoveTemp(Candidates);
	}
}

bool IsLinkedByType(IQueryContext& Context, const TQueryHandle<FDefinition>& DefinitionHandle)
{
	// A function by its declaration, as its kind is: what calls this registers no word of a type declaration
	const FDefinition& Definition = *DefinitionHandle.Get();
	if (IsModule(Definition) || !IsSourceMember(Definition) || Definition.Kind != EDeclarationKind::Function)
	{
		return false;
	}
	if (HasWrittenQualifier(Definition))
	{
		return true;
	}

	const FScope& LogicalScope = *GetLogicalScope(Definition.Scope).Get();
	if (LogicalScope.Kind != EScopeKind::ModulePart)
	{
		return false;
	}
	bool bMembersLinked = false;
	const TQueryHandle<FModuleParts> ConstrainedModule = GetConstrainedModule(Context, *LogicalScope.Module.Get(), &bMembersLinked);
	if (ConstrainedModule.Identity.IsZero() || !bMembersLinked)
	{
		return false;
	}
	const TArray<TQueryHandle<FDefinition>> Candidates = FindModuleDefinitions(Context, ConstrainedModule, Definition.Name);
	return Candidates.Num() > 1 && Candidates.ContainsByPredicate([](const TQueryHandle<FDefinition>& Candidate) { return Candidate.Get()->Kind == EDeclarationKind::Function; });
}

void ConstrainedDefinitionQuery(IQueryContext& Context, TOutputHandle<FConstrainedDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> DefinitionHandle)
{
	FConstrainedDefinition Result;
	if (IsModule(*DefinitionHandle.Get()))
	{
		LinkModule(Context, Project, *DefinitionHandle.Get(), Result);
	}
	else
	{
		LinkMember(Context, Project, DefinitionHandle, Result);
	}
	OutHandle.Finalize(MoveTemp(Result));
}

// Adds what the members of the classes of Module, a module under a compat constraint root, and of the modules in it constrain
// that the class their own class constrains inherits
static void AddInheritedMemberConstraints(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FModuleParts>& Module, FInheritedMemberConstraints& Result)
{
	const FModuleParts& Parts = *Module.Get();
	const TConstArrayView<FModuleMember> Members = Context.Execute(ModuleMembersQuery, Module).Get()->Members;
	TArray<TQueryHandle<FModuleParts>> Submodules;
	Submodules.Reserve(Members.Num());
	for (const FModuleMember& Member : Members)
	{
		Submodules.Add(Member.bSubmodule || Member.bModuleDefinition ? Context.ExecuteAndDemand(ModulePartsQuery, Project, Parts.Root, GetSubmodulePath(Parts.Path, Member.Name)) : TQueryHandle<FModuleParts>());
	}
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		const FModuleMember& Member = Members[MemberIndex];
		if (!Submodules[MemberIndex].Identity.IsZero())
		{
			AddInheritedMemberConstraints(Context, Project, Submodules[MemberIndex], Result);
		}
		if (Member.bNotHandled)
		{
			// TODO: a declaration that may be no definition (ModuleMembersQuery)
			Result.bNotHandled = true;
			continue;
		}
		const TArray<TQueryHandle<FDefinition>> Classes = FindOwnModuleDefinitions(Context, Module, Member.Name);
		TArray<TQueryHandle<FConstrainedDefinition>> ClassLinks;
		ClassLinks.Reserve(Classes.Num());
		for (const TQueryHandle<FDefinition>& Class : Classes)
		{
			// A class, a struct, an interface, or the function of a parametric type
			const FDefinition& ClassDeclaration = *Class.Get();
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			const bool bClass = !IsModule(ClassDeclaration) && ClassDeclaration.Kind != EDeclarationKind::Module && GetClassMacroCall(Context, ClassDeclaration, ClassKind) != nullptr
				&& !IsConstructorFunctionBody(Context, ClassDeclaration);
			ClassLinks.Add(bClass ? Context.ExecuteAndDemand(ConstrainedDefinitionQuery, Project, Class) : TQueryHandle<FConstrainedDefinition>());
		}
		for (int32 ClassIndex = 0; ClassIndex < Classes.Num(); ++ClassIndex)
		{
			if (ClassLinks[ClassIndex].Identity.IsZero())
			{
				continue;
			}
			const TQueryHandle<FDefinition>& Class = Classes[ClassIndex];
			const FConstrainedDefinition& ClassLink = *ClassLinks[ClassIndex].Get();
			const bool bClassNotHandled = ClassLink.Kind == EConstrainedDefinitionKind::NotHandled;
			if (!bClassNotHandled && (ClassLink.Kind != EConstrainedDefinitionKind::Definition || !ClassLink.bMembersLinked))
			{
				continue;
			}
			const TConstArrayView<FTypeMember> ClassMembers = Context.Execute(TypeMembersQuery, Class).Get()->Members;
			TArray<TQueryHandle<FConstrainedDefinition>> MemberLinks;
			MemberLinks.Reserve(ClassMembers.Num());
			for (const FTypeMember& ClassMember : ClassMembers)
			{
				MemberLinks.Add(bClassNotHandled || ClassMember.bNotHandled ? TQueryHandle<FConstrainedDefinition>() : Context.ExecuteAndDemand(ConstrainedDefinitionQuery, Project, ClassMember.Definition));
			}
			for (int32 ClassMemberIndex = 0; ClassMemberIndex < ClassMembers.Num(); ++ClassMemberIndex)
			{
				const FTypeMember& ClassMember = ClassMembers[ClassMemberIndex];
				const FConstrainedDefinition* Link = MemberLinks[ClassMemberIndex].Identity.IsZero() ? nullptr : MemberLinks[ClassMemberIndex].Get();
				if (Link == nullptr || Link->Kind == EConstrainedDefinitionKind::NotHandled)
				{
					Result.NotHandledNames.AddUnique(ClassMember.Name);
				}
				else if (Link->Kind == EConstrainedDefinitionKind::Definition && GetLogicalScope(Link->Definition.Get()->Scope).Get()->Type != ClassLink.Definition)
				{
					Result.Links.Add(FInheritedMemberConstraint{Link->Definition, ClassMember.Definition});
				}
			}
		}
	}
}

void InheritedMemberConstraintsQuery(IQueryContext& Context, TOutputHandle<FInheritedMemberConstraints> OutHandle, TQueryHandle<FDesugaredProject> Project)
{
	FInheritedMemberConstraints Result;
	const FCompatConstraintRootModules& RootModules = *Context.Execute(CompatConstraintRootModulesQuery, Project).Get();
	if (RootModules.SourcePath.IsFilled())
	{
		TArray<TQueryHandle<FModuleParts>> Modules;
		Modules.Reserve(RootModules.Roots.Num());
		for (const FCompatConstraintRootModule& Root : RootModules.Roots)
		{
			Modules.Add(Context.ExecuteAndDemand(ModulePartsQuery, Project, Root.Root, Root.Path));
		}
		for (const TQueryHandle<FModuleParts>& Module : Modules)
		{
			AddInheritedMemberConstraints(Context, Project, Module, Result);
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

void ConstrainingDefinitionsQuery(IQueryContext& Context, TOutputHandle<FConstrainingDefinitions> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> DefinitionHandle)
{
	FConstrainingDefinitions Result;
	const FDefinition& Definition = *DefinitionHandle.Get();
	const FCompatConstraintRootModules& RootModules = *Context.Execute(CompatConstraintRootModulesQuery, Project).Get();
	const bool bModule = IsModule(Definition);
	if (RootModules.Roots.Num() == 0 || RootModules.SourcePath.IsEmpty() || (!bModule && !IsSourceMember(Definition))
		|| GetDefinitionRoot(Definition) != VerseLegacy::EPackageRole::Source
		|| (!bModule && (!IsLinkedSite(Definition.Site) || Definition.Kind == EDeclarationKind::Module)))
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	// What may constrain it: the root module of each role, of the source root module, and the definitions of its name in each
	// scope that constrains the scope it is a definition of
	TArray<TQueryHandle<FDefinition>> Candidates;
	const uLang::CUTF8String Name = bModule ? GetModuleName(Definition.Module.Get()->Path) : uLang::CUTF8String(Definition.Name);
	if (bModule && Definition.Module.Get()->Path == RootModules.SourcePath)
	{
		for (const FCompatConstraintRootModule& Root : RootModules.Roots)
		{
			Candidates.Add(Context.Execute(ModuleDefinitionQuery, Project, Root.Root, Root.Path));
		}
	}

	const TQueryHandle<FDefinition> Enclosing = GetEnclosingDefinition(Context, Project, Definition);
	if (Enclosing.Identity.IsZero())
	{
		// A module of the program: the module of its name of each root
		for (const FCompatConstraintRootModule& Root : RootModules.Roots)
		{
			for (const TQueryHandle<FDefinition>& Candidate : FindRootDefinitions(Context, Project, Root.Root, Name))
			{
				if (IsModule(*Candidate.Get()) && Candidate.Get()->Module.Get()->Root == Root.Root)
				{
					Candidates.AddUnique(Candidate);
				}
			}
		}
	}
	else
	{
		if (Definition.Site == EDefinitionSite::ClassMember)
		{
			// A definition of a class that constrains one that inherits the member
			const FInheritedMemberConstraints& Inherited = *Context.Execute(InheritedMemberConstraintsQuery, Project).Get();
			Result.bNotHandled = Inherited.bNotHandled || Inherited.NotHandledNames.Contains(Name);
			for (const FInheritedMemberConstraint& Link : Inherited.Links)
			{
				if (Link.Constrained == DefinitionHandle)
				{
					Candidates.AddUnique(Link.Constraint);
				}
			}
		}

		const FConstrainingDefinitions& EnclosingResult = *Context.Execute(ConstrainingDefinitionsQuery, Project, Enclosing).Get();
		Result.bNotHandled = Result.bNotHandled || EnclosingResult.bNotHandled;
		TArray<TQueryHandle<FConstrainedDefinition>> ScopeLinks;
		ScopeLinks.Reserve(EnclosingResult.Definitions.Num());
		for (const TQueryHandle<FDefinition>& Scope : EnclosingResult.Definitions)
		{
			ScopeLinks.Add(Context.ExecuteAndDemand(ConstrainedDefinitionQuery, Project, Scope));
		}
		for (int32 ScopeIndex = 0; ScopeIndex < EnclosingResult.Definitions.Num(); ++ScopeIndex)
		{
			const TQueryHandle<FDefinition>& Scope = EnclosingResult.Definitions[ScopeIndex];
			if (!ScopeLinks[ScopeIndex].Get()->bMembersLinked)
			{
				continue;
			}

			if (IsModule(*Scope.Get()))
			{
				const TQueryHandle<FModuleParts>& Module = Scope.Get()->Module;
				if (Context.Execute(ModuleMemberQuery, Module, Name).Get()->bNotHandled)
				{
					Result.bNotHandled = true;
					continue;
				}
				for (const TQueryHandle<FDefinition>& Candidate : FindOwnModuleDefinitions(Context, Module, Name))
				{
					Candidates.AddUnique(Candidate);
				}
			}
			else
			{
				for (const FTypeMember& Member : Context.Execute(TypeMemberQuery, Scope, Name).Get()->Members)
				{
					Result.bNotHandled = Result.bNotHandled || Member.bNotHandled;
					Candidates.AddUnique(Member.Definition);
				}
			}
		}
	}

	// In the order the legacy compiler links the roots
	for (const FCompatConstraintRootModule& Root : RootModules.Roots)
	{
		TArray<TQueryHandle<FConstrainedDefinition>> Links;
		Links.Reserve(Candidates.Num());
		for (const TQueryHandle<FDefinition>& Candidate : Candidates)
		{
			Links.Add(GetDefinitionRoot(*Candidate.Get()) != Root.Root ? TQueryHandle<FConstrainedDefinition>() : Context.ExecuteAndDemand(ConstrainedDefinitionQuery, Project, Candidate));
		}
		for (int32 CandidateIndex = 0; CandidateIndex < Candidates.Num(); ++CandidateIndex)
		{
			if (Links[CandidateIndex].Identity.IsZero())
			{
				continue;
			}
			const TQueryHandle<FDefinition>& Candidate = Candidates[CandidateIndex];
			const FConstrainedDefinition& Link = *Links[CandidateIndex].Get();
			if (Link.Kind == EConstrainedDefinitionKind::NotHandled)
			{
				Result.bNotHandled = true;
			}
			else if (Link.Kind == EConstrainedDefinitionKind::Definition && Link.Definition == DefinitionHandle)
			{
				Result.Definitions.Add(Candidate);
			}
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}
