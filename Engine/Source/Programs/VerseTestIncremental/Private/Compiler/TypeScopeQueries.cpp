// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeScopeQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

// 1 - initial version
static constexpr uint32 GTypeMembersQueryVersion = 1;

// 1 - initial version
static constexpr uint32 GTypeMemberQueryVersion = 1;

// 1 - initial version
// 2 - outputs the upload version from which a user package has each super type, as its `@available` says
static constexpr uint32 GSuperTypesQueryVersion = 2;

// 1 - initial version
// 2 - takes the upload version the walk is made for, and goes through the super types available at it
// 3 - two classes that have the name are an override also where whether one inherits from the other is not handled
static constexpr uint32 GClassDefinitionsQueryVersion = 3;

static void RegisterTypeScopeQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&ClassDefinitionsQuery, "ClassDefinitionsQuery")
		.AddVersion(GClassDefinitionsQueryVersion);

	AddTypeDeclarationWords(Session.RegisterQuery(&TypeMembersQuery, "TypeMembersQuery")
			.AddVersion(GTypeMembersQueryVersion));

	Session.RegisterQuery(&TypeMemberQuery, "TypeMemberQuery")
		.AddVersion(GTypeMemberQueryVersion);

	FQueryRegistration& SuperTypes = Session.RegisterQuery(&SuperTypesQuery, "SuperTypesQuery")
		.AddVersion(GSuperTypesQueryVersion);
	AddTypeExpressionAnalysis(SuperTypes);
	AddAvailableWords(SuperTypes);
}
static const FQueryRegistrar GTypeScopeQueriesRegistrar(&RegisterTypeScopeQueries);

void TypeMembersQuery(IQueryContext& Context, TOutputHandle<FTypeMembers> OutHandle, TQueryHandle<FDefinition> Type)
{
	const FDefinition& Declaration = *Type.Get();
	FTypeMembers Result;

	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (const VerseInc::CExprMacroCall* ClassMacro = GetClassMacroCall(Context, Declaration, ClassKind))
	{
		const TLazyQueryHandle<FScope> Scope(Context.Execute(ScopeQuery, MakeClassScopeKey(Type)));
		const uint32 UploadedAtFNVersion = GetUploadedAtFNVersion(*Declaration.Scope.Get());

		// As AnalyzeMemberDefinitions with the class as the scope (LSA:6270): each member in the order written, by the choice
		// AnalyzeDefinition makes of it (LSA:21067-21174)
		for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : ClassMacro->Clauses()[ClassMacro->Clauses().Num() - 1].Exprs())
		{
			if (MemberAst->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				continue;
			}

			const TQueryHandle<FDefinition> Definition = Context.Execute(DefinitionQuery, MakeAstNodeRef(Declaration.Node, *MemberAst), Scope, EDefinitionSite::ClassMember);
			const FDefinition& Member = *Definition.Get();
			// A type, a `module{..}` and an `import` in a class are errors and no definitions (AnalyzeTypeDefinition,
			// LSA:22394-22452; AnalyzeMacroCall_Class, LSA:5441; AnalyzeImport), and so is a left side that cannot be defined
			bool bMember = false;
			bool bNotHandled = false;
			if (Member.Kind == EDeclarationKind::Function)
			{
				// As CreateFunction of AnalyzeFunctionDefinition (LSA:9737)
				bMember = true;
			}
			else if (Member.Kind == EDeclarationKind::Data)
			{
				// As CreateDataDefinition of AnalyzeDataDefinition (LSA:21447), which makes none of an extension field (LSA:21434)
				bMember = GetDataMemberName(Member) != nullptr;
			}
			else if (Member.Kind == EDeclarationKind::TypeIfGenerators)
			{
				// A `generator` call is a type where the package's upload version has generators (LSA:21128), and a type in a
				// class is no definition
				// TODO: before that version it is a data definition, whose kind no query states
				bMember = bNotHandled = !VerseLegacy::VerseFN::UploadedAtFNVersion::EnableGenerators(UploadedAtFNVersion);
			}
			else if (Member.Kind == EDeclarationKind::TypeUnlessDefined)
			{
				// TODO: a `castable_subtype` family call is a type, and no definition, unless a definition of that name is found
				// from the class, and then data (the IsBuiltIn test of AnalyzeDefinition, LSA:21117-21121). That lookup reads
				// what the class has of the name, which is this list. Waits for the kinds and types of the members of a class,
				// which no piece of this run builds.
				bMember = bNotHandled = true;
			}
			if (bMember)
			{
				Result.Members.Add(FTypeMember{Member.Name, Definition, bNotHandled});
			}
		}
	}
	else if (const VerseInc::CExprMacroCall* EnumMacro = GetEnumMacroCall(Context, Declaration))
	{
		const TLazyQueryHandle<FScope> Scope(Context.Execute(ScopeQuery, MakeEnumerationScopeKey(Type)));

		// As AnalyzeMacroCall_Enum (LSA:6866-6925): an enumerator of each member that is an identifier
		// TODO: ErrSemantic_ExpectedIdentifier for any other member, and the checks of a reserved name
		for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : EnumMacro->Clauses()[0].Exprs())
		{
			if (MemberAst->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				const uLang::CUTF8String Name(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*MemberAst)._Symbol.GetText());
				Result.Members.Add(FTypeMember{Name, Context.Execute(DefinitionQuery, MakeAstNodeRef(Declaration.Node, *MemberAst), Scope, EDefinitionSite::Enumerator), false});
			}
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}

void TypeMemberQuery(IQueryContext& Context, TOutputHandle<FTypeMembers> OutHandle, TQueryHandle<FDefinition> Type, uLang::CUTF8String Name)
{
	FTypeMembers Result;
	for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Type).Get()->Members)
	{
		if (Member.Name == Name)
		{
			Result.Members.Add(Member);
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

// What the analysis of the signature of Function, a parametric type, knows of the function's type variables when it is done:
// each explicit type parameter is its type variable (CreateExplicitTypeVariables). From FunctionSignatureQuery's output, so
// that the variables are the handles the function's type has. False if the function is no parametric type a query handles.
static bool MakeParametricTypeState(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Function, FFunctionState& OutState)
{
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
	{
		return false;
	}

	OutState.Function = Function;
	OutState.Scope = Context.Execute(ScopeQuery, MakeFunctionScopeKey(Function));
	OutState.bDefined = true;

	const FFunctionMembers& Members = *Context.Execute(FunctionMembersQuery, Function).Get();
	for (const FFunctionParam& Param : Signature.Params)
	{
		// Every parameter of a parametric type is an explicit type parameter with a name (AnalyzeParametricClass)
		check(!Param.ImplicitParam.IsNullOrEmpty());
		const FFunctionMember* Member = Members.Members.FindByPredicate([&Param](const FFunctionMember& Candidate) { return Candidate.Node.Hash == Param.Node.Id.Hash; });
		check(Member != nullptr);

		const FTypeVariableType& Variable = *Param.ImplicitParam.Get();
		OutState.TypeVariables.Add(FFunctionTypeVariable{Member->Definition, Variable.Name, Param.ImplicitParam});
		OutState.TypeVariables.Add(FFunctionTypeVariable{TQueryHandle<FDefinition>(), Variable.NegativeTypeVariable.Get()->Name, Variable.NegativeTypeVariable});
	}
	return true;
}

bool GetSuperTypeScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, FFunctionState& OutFunction, FTypeExpressionScope& OutScope)
{
	const FDefinition& Declaration = *Class.Get();
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (GetClassMacroCall(Context, Declaration, ClassKind) == nullptr || ClassKind == EClassDefinitionKind::Struct)
	{
		return false;
	}

	// As the guard of the super types task: _Context._Scope is Class->GetParentScope() (LSA:6199)
	OutScope = FTypeExpressionScope{Context.Execute(ScopeQuery, MakeClassScopeKey(Class)).Get()->Parent, Declaration.Node};
	OutScope.bSuperType = true;
	if (Declaration.Kind == EDeclarationKind::Function)
	{
		// The scope is the function's, whose type variables the super types may name
		if (!MakeParametricTypeState(Context, Project, Class, OutFunction))
		{
			// TODO: the class of a function whose signature is not handled, as one that is used in its own super types: an
			// instance made while the class's super types are analyzed has those it has then (Instantiate, LSA:23532-23538;
			// ErrSemantic_IncompatibleArgument): parametric classes
			return false;
		}
		check(OutFunction.Scope == OutScope.Scope);
		OutScope = OutScope.MakeFunctionScope(OutFunction);
	}
	return true;
}

// As AddSuperType of the legacy compiler (LSA:5853-5907). False if not handled.
// OutDefinition: the class it adds as a super type, null if it adds none.
static bool AddSuperType(IQueryContext& Context, EClassDefinitionKind ClassKind, const FTypeExpression& SuperType, FSuperTypes& Result, TQueryHandle<FDefinition>& OutDefinition)
{
	// TODO: ValidateNonAttributeType of both types, unless the class is authored by Epic

	const TQueryHandle<FType> NegativeType = GetNormalType(SuperType.NegativeType);
	const TQueryHandle<FType> PositiveType = GetNormalType(SuperType.PositiveType);
	const FClassType* NegativeClass = NegativeType.Get()->As<FClassType>();
	const FClassType* PositiveClass = PositiveType.Get()->As<FClassType>();

	// As NegativeClass == PositiveClass->_Negative
	const bool bSuperClass = PositiveClass != nullptr && NegativeClass != nullptr
		&& NegativeType == TQueryHandle<FType>(Context.Execute(ClassTypeQuery, PositiveClass->Definition, !PositiveClass->bNegative, FTypeVariableSubstitutionList{PositiveClass->TypeVariableSubstitutions}));

	EClassDefinitionKind SuperKind = EClassDefinitionKind::Class;
	if (bSuperClass)
	{
		if (PositiveClass->Definition.Declaration.IsNullOrEmpty() || GetClassMacroCall(Context, *PositiveClass->Definition.Declaration.Get(), SuperKind) == nullptr)
		{
			// TODO: a built-in class, which is a definition of no member of the source (FTypeDefinition): attribute classes
			return false;
		}
	}

	const bool bCanInheritFromClass = ClassKind == EClassDefinitionKind::Class;
	if (bSuperClass && SuperKind == EClassDefinitionKind::Interface)
	{
		// One written twice is added twice
		// TODO: ErrSemantic_RedundantInterfaceInheritance for it (the Deferred_ValidateCycles task of AnalyzeClass, LSA:6283-6300)
		Result.SuperInterfaces.Add(FSuperType{PositiveClass->Definition.Declaration, NegativeType, PositiveType});
		OutDefinition = PositiveClass->Definition.Declaration;
	}
	else if (bSuperClass && SuperKind == EClassDefinitionKind::Class && bCanInheritFromClass)
	{
		// TODO: the diagnostic for a scoped access level (IsScopedAccessSpecifier), which no query makes a class type of
		// TODO: ErrSemantic_MultipleSuperClasses if the class has one. The last one written is the super class.
		Result.SuperClass = FSuperType{PositiveClass->Definition.Declaration, NegativeType, PositiveType};
		OutDefinition = PositiveClass->Definition.Declaration;
	}
	// TODO: else ErrSemantic_ExpectedInterfaceOrClass, of an interface ErrSemantic_ExpectedInterface. It is no super type.

	return true;
}

void SuperTypesQuery(IQueryContext& Context, TOutputHandle<FSuperTypes> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class)
{
	const FDefinition& Declaration = *Class.Get();

	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	const VerseInc::CExprMacroCall* MacroCall = GetClassMacroCall(Context, Declaration, ClassKind);
	if (MacroCall == nullptr || ClassKind == EClassDefinitionKind::Struct)
	{
		// The super types of a struct are never analyzed (LSA:6194)
		// TODO: ErrSemantic_StructSuperType for a struct that has the clause (LSA:6667-6675)
		OutHandle.Finalize(FSuperTypes());
		return;
	}

	FSuperTypes Result;
	Result.Kind = ESuperTypesKind::Analyzed;
	if (MacroCall->Clauses().Num() == 1)
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	FFunctionState Function;
	FTypeExpressionScope Scope;
	if (!GetSuperTypeScope(Context, Project, Class, Function, Scope))
	{
		Result.Kind = ESuperTypesKind::NotHandled;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	// As _SuperTypeAvailableAtVersions: of each class that an expression with a version adds, the least of them
	struct FAvailableSuperType
	{
		TQueryHandle<FDefinition> Definition;
		uint64 Version = 0;
	};
	TArray<FAvailableSuperType, TInlineAllocator<4>> AvailableSuperTypes;

	// As the super types task of AnalyzeClass (LSA:6198-6263): each in the order written
	for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperTypeAst : MacroCall->Clauses()[0].Exprs())
	{
		// TODO: the attributes of the expression, which are analyzed from the same scope (LSA:6243-6250)
		FTypeExpression SuperType;
		TQueryHandle<FDefinition> Definition;
		AnalyzeTypeExpression(Context, Project, Scope, *SuperTypeAst, SuperType);
		if (SuperType.Kind != ETypeExpressionKind::IsType || !AddSuperType(Context, ClassKind, SuperType, Result, Definition))
		{
			// TODO: an expression that is not handled. One that is no type is no super type (GetTypeTypes, LSA:6220-6221), and
			// AnalyzeTypeExpression does not tell the two apart.
			Result = FSuperTypes();
			Result.Kind = ESuperTypesKind::NotHandled;
			AvailableSuperTypes.Reset();
			break;
		}

		// As SetSuperTypeAvailableAtVersion (LSA:6226-6240, LegacySemanticClass.cpp:249-259)
		const FAvailableVersion Version = GetSuperTypeAvailableVersion(Context, *SuperTypeAst);
		if (!Definition.Identity.IsZero() && Version.bHasVersion)
		{
			FAvailableSuperType* Available = AvailableSuperTypes.FindByPredicate([&Definition](const FAvailableSuperType& Candidate) { return Candidate.Definition == Definition; });
			if (Available == nullptr)
			{
				AvailableSuperTypes.Add(FAvailableSuperType{Definition, Version.Version});
			}
			else
			{
				Available->Version = FMath::Min(Available->Version, Version.Version);
			}
		}
	}

	// As GetSuperTypeAvailableAtVersion: by the class, so of one written twice both have the version
	const auto SetAvailableAtVersion = [&AvailableSuperTypes](FSuperType& SuperType)
	{
		const FAvailableSuperType* Available = AvailableSuperTypes.FindByPredicate([&SuperType](const FAvailableSuperType& Candidate) { return Candidate.Definition == SuperType.Definition; });
		SuperType.AvailableAtVersion = Available != nullptr ? Available->Version : 0;
	};
	SetAvailableAtVersion(Result.SuperClass);
	for (FSuperType& SuperInterface : Result.SuperInterfaces)
	{
		SetAvailableAtVersion(SuperInterface);
	}

	// TODO: a class that inherits from itself has no super types (ErrSemantic_InterfaceOrClassInheritsFromItself, the
	// Deferred_ValidateCycles task of AnalyzeClass, LSA:6302-6325). Of a ring of classes the legacy compiler cuts the one it
	// analyzes first, which is its order of work: here each class of a ring keeps the super types written.
	OutHandle.Finalize(MoveTemp(Result));
}

namespace
{
// One walk over a class and what it inherits, as with one CVisitSet of the legacy compiler
struct FClassWalk
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const uLang::CUTF8String& Name;

	// As ContextVersion of CClass::FindInstanceMember: a super type of a later version is not walked
	uint64 ContextVersion;

	FClassDefinitions& Result;

	// As the classes TryMarkVisited has marked: a class is entered once, so a ring of classes ends
	TArray<TQueryHandle<FDefinition>> Visited;

	bool TryMarkVisited(const TQueryHandle<FDefinition>& Class)
	{
		if (Visited.Contains(Class))
		{
			return false;
		}
		Visited.Add(Class);
		return true;
	}

	// As CLogicalScope::FindDefinitions of the class with the origin Original: what its name map has of the name
	void FindOwnDefinitions(const TQueryHandle<FDefinition>& Class)
	{
		for (const FTypeMember& Member : Context.Execute(TypeMemberQuery, Class, Name).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				Result.Kind = EClassDefinitionsKind::Member;
			}
			Result.Definitions.Add(FClassDefinition{Member.Definition, Class});
		}
	}

	// Null where the list is not handled: the walk then is not either
	const FSuperTypes* GetSuperTypes(const TQueryHandle<FDefinition>& Class)
	{
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Class).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			Result.Kind = EClassDefinitionsKind::SuperType;
			return nullptr;
		}
		return &SuperTypes;
	}

	// As CClass::FindInstanceMember (LegacySemanticClass.cpp:670-729). bOriginal: the origin is not Inherited.
	void FindInstanceMember(const TQueryHandle<FDefinition>& Class, bool bOriginal)
	{
		if (bOriginal)
		{
			if (!TryMarkVisited(Class))
			{
				return;
			}
			FindOwnDefinitions(Class);
		}

		// The super class chain: the definitions of each class
		TArray<const FSuperTypes*, TInlineAllocator<8>> Chain;
		const FSuperTypes* SuperTypes = GetSuperTypes(Class);
		while (SuperTypes != nullptr)
		{
			Chain.Add(SuperTypes);

			// As GetAvailableSuperclass
			const TQueryHandle<FDefinition>& SuperClass = SuperTypes->SuperClass.Definition;
			if (SuperClass.Identity.IsZero() || SuperTypes->SuperClass.AvailableAtVersion > ContextVersion || !TryMarkVisited(SuperClass))
			{
				break;
			}
			FindOwnDefinitions(SuperClass);
			SuperTypes = GetSuperTypes(SuperClass);
		}

		// The same chain again: the interfaces of each class, each with what it inherits before the next
		for (const FSuperTypes* ChainSuperTypes : Chain)
		{
			for (const FSuperType& SuperInterface : ChainSuperTypes->SuperInterfaces)
			{
				// As IsSuperTypeAvailable
				if (SuperInterface.AvailableAtVersion <= ContextVersion)
				{
					FindInstanceMember(SuperInterface.Definition, true);
				}
			}
		}
	}
};

// The classes a class inherits from, as GetOrComputeInheritanceClosure of the legacy compiler collects them
// (LegacySemanticClass.cpp:114-187): through the super class and the super interfaces of each, of every version
struct FInheritanceClosure
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;

	// Each class once, the class itself first
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> Classes;

	// The classes from the first to the one that is visited
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> Path;

	// A super type list on the walk is not handled
	bool bNotHandled = false;

	// A class on the walk inherits from itself
	bool bRing = false;

	void Visit(const TQueryHandle<FDefinition>& Class)
	{
		if (Path.Contains(Class))
		{
			bRing = true;
			return;
		}
		if (Classes.Contains(Class))
		{
			return;
		}
		Classes.Add(Class);

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Class).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			bNotHandled = true;
			return;
		}

		Path.Add(Class);
		if (!SuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			Visit(SuperTypes.SuperClass.Definition);
		}
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			Visit(SuperInterface.Definition);
		}
		Path.Pop(EAllowShrinking::No);
	}
};
} // namespace

// Whether SuperType is Class or is in a super type list on the walk from it, an instance of a parametric class being its class
static ESubtype InheritsFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& SuperType)
{
	if (Class == SuperType)
	{
		return ESubtype::Yes;
	}

	FInheritanceClosure Closure{Context, Project};
	Closure.Visit(Class);
	if (Closure.bNotHandled)
	{
		// TODO: what the class inherits through a super type list that is not handled (SuperTypesQuery)
		return ESubtype::NotHandled;
	}
	if (!Closure.Classes.Contains(SuperType))
	{
		// The legacy compiler cuts a ring and adds nothing: what is in no super type list as written is in no closure
		return ESubtype::No;
	}
	if (Closure.bRing)
	{
		// TODO: a ring of classes, which the legacy compiler cuts at the class it validates first, in the order of its work, and
		// a closure it made before the cut keeps the cut edges (ErrSemantic_InterfaceOrClassInheritsFromItself, the
		// Deferred_ValidateCycles task of AnalyzeClass, LSA:6302-6325)
		return ESubtype::NotHandled;
	}
	return ESubtype::Yes;
}

ESubtype IsSubtypeOf(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& SuperType)
{
	if (!(Class == SuperType) && SuperType.Get()->Kind == EDeclarationKind::Function)
	{
		// The closure has the classes themselves (LegacySemanticClass.cpp:104-110): what inherits from a parametric type
		// inherits from an instance of it, which is another class than the one its members are found in
		return ESubtype::No;
	}
	return InheritsFrom(Context, Project, Class, SuperType);
}

void ClassDefinitionsQuery(IQueryContext& Context, TOutputHandle<FClassDefinitions> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class, uLang::CUTF8String Name,
	uint64 ContextVersion)
{
	// As CClass::FindDefinitions (LegacySemanticClass.cpp:638-646) of a class the walk outwards has marked (Scope.cpp:543): its
	// own definitions, then FindInstanceMember with the origin Inherited
	FClassDefinitions Result;
	FClassWalk Walk{Context, Project, Name, ContextVersion, Result};
	Walk.Visited.Add(Class);
	Walk.FindOwnDefinitions(Class);
	Walk.FindInstanceMember(Class, false);

	// TODO: drop what a definition found before overrides (TryMarkOverriddenAndConstrainedDefinitionsVisited, Def.h:164-186):
	// override links (LinkOverrides, LSA:2499-2520). A definition overrides one of a class its own class inherits from, so
	// with the name in no two such classes nothing is dropped.
	for (int32 Index = 0; Index < Result.Definitions.Num() && Result.Kind == EClassDefinitionsKind::Found; ++Index)
	{
		for (int32 OtherIndex = 0; OtherIndex < Index; ++OtherIndex)
		{
			const TQueryHandle<FDefinition>& Member = Result.Definitions[Index].Class;
			const TQueryHandle<FDefinition>& Other = Result.Definitions[OtherIndex].Class;
			if (!(Member == Other) && (InheritsFrom(Context, Project, Member, Other) != ESubtype::No || InheritsFrom(Context, Project, Other, Member) != ESubtype::No))
			{
				Result.Kind = EClassDefinitionsKind::Override;
				break;
			}
		}
	}

	if (Result.Kind == EClassDefinitionsKind::SuperType || Result.Kind == EClassDefinitionsKind::Member)
	{
		// The walk did not come to every class
		Result.Definitions.Reset();
	}
	OutHandle.Finalize(MoveTemp(Result));
}
