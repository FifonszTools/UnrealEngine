// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ClassValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - a part that is not handled reports nothing and the other parts report; a data member whose default value holds a
//     definition is not handled below the upload version where the definition is the value's own, and nothing else is by
//     that version
// 3 - the classes a class inherits at its upload version, and whether it inherits from itself, are read from
//     InheritanceClosureQuery
// 4 - a final method with no body is not reported here: FunctionDefinitionValidationQuery reports it of every function
// 5 - the final data members of a class that is the body of a function marked `constructor` are not handled
// 6 - reports each data member of a class below the built-in `attribute` that has no attribute; the class of a
//     parametric type is not handled there
// 7 - of a class or an interface, the class of a parametric type too: a function with no body that is available from a
//     later version than the class (3700) or than the path the class inherits it by (3702)
// 8 - whether a user's package can construct a class is read from GetConstructorAccessibilityScope
static constexpr uint32 GClassMembersValidationQueryVersion = 8;

// 1 - initial version
// 2 - reports each super type expression that is an attribute class, of a class no module of Epic's has; a built-in
//     super class is checked as any other
static constexpr uint32 GClassSuperTypesValidationQueryVersion = 2;

// The versions of the legacy compiler that the checks of a class against its super types read
struct FClassSuperTypesRules
{
	// The Verse version from which a class with `unique` whose effects have no `allocates` is an error, and a warning before
	uint32 UniqueRequiresAllocatesVersion = 0;
};
NESS_REFLECT_STRUCT(, FClassSuperTypesRules, void, UniqueRequiresAllocatesVersion);

static void RegisterClassValidationQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&ClassMembersValidationQuery, "ClassMembersValidationQuery")
		.AddVersion(GClassMembersValidationQueryVersion);
	AddTypeRelations(Registration);

	// For IsConstructorFunctionBody
	AddFunctionSignatureAnalysis(Registration);

	// For the versions and the accessibility scope of CheckAvailableAbstractFunctions. AddIdentifierLookup has the words of
	// the type declarations.
	AddIdentifierLookup(Registration);
	AddAccessLevelAnalysis(Registration);
	AddAvailableWords(Registration);

	FQueryRegistration& SuperTypes = Session.RegisterQuery(&ClassSuperTypesValidationQuery, "ClassSuperTypesValidationQuery")
		.AddVersion(GClassSuperTypesValidationQueryVersion)
		.AddData(FClassSuperTypesRules{VerseLegacy::Verse::Version::UniqueAttributeRequiresAllocatesEffect});

	// For CheckNonAttributeSuperTypes, which analyzes the super type expressions: with the access levels (AddAccessLevelAnalysis)
	AddTypeExpressionAnalysis(SuperTypes);
}
static const FQueryRegistrar GClassValidationQueriesRegistrar(&RegisterClassValidationQueries);

bool HasValue(const FDefinition& Definition)
{
	return static_cast<const VerseInc::CExprDefinition&>(*Definition.Node.Get()).Value().IsValid();
}

namespace
{
using VerseLegacy::EDiagnostic;

// As SBaseDataMember (LSA:5644-5649)
struct FBaseDataMember
{
	TQueryHandle<FDefinition> BaseDataMember;

	// Of a data member of an interface: the first class that has the interface. Else null.
	TQueryHandle<FDefinition> ImplementingClass;

	bool bHasValue = false;
};

// As CNormalType::GetInnerType: of a pointer, a reference, an option, an array, a generator and a named type what its value
// type has, else the type
TQueryHandle<FType> GetInnerType(const TQueryHandle<FType>& Type)
{
	for (TQueryHandle<FType> NormalType = GetNormalType(Type);;)
	{
		const FType& Normal = *NormalType.Get();
		TQueryHandle<FType> ValueType;
		if (const FPointerType* PointerType = Normal.As<FPointerType>())
		{
			ValueType = PointerType->PositiveValueType;
		}
		else if (const FReferenceType* ReferenceType = Normal.As<FReferenceType>())
		{
			ValueType = ReferenceType->PositiveValueType;
		}
		else if (const FOptionType* OptionType = Normal.As<FOptionType>())
		{
			ValueType = OptionType->ValueType;
		}
		else if (const FArrayType* ArrayType = Normal.As<FArrayType>())
		{
			ValueType = ArrayType->InnerType;
		}
		else if (const FGeneratorType* GeneratorType = Normal.As<FGeneratorType>())
		{
			ValueType = GeneratorType->InnerType;
		}
		else if (const FNamedType* NamedType = Normal.As<FNamedType>())
		{
			ValueType = NamedType->ValueType;
		}
		else
		{
			return NormalType;
		}
		NormalType = GetNormalType(ValueType);
	}
}

// A check that is made part by part
struct FCheckParts
{
	// Of the parts that were made
	FGlitchList Glitches;

	// A part was not made
	bool bNotHandled = false;

	// Makes one part of the check. A part that is not handled reports nothing, and the other parts are made.
	template <typename PartType>
	void MakePart(PartType&& Part)
	{
		const int32 NumGlitches = Glitches.Glitches.Num();
		if (!Part())
		{
			Glitches.Glitches.SetNum(NumGlitches);
			bNotHandled = true;
		}
	}
};

// The checks of one class, part by part. A function that returns bool returns false where something it reads is not handled.
struct FClassMembersCheck : FCheckParts
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const FBuiltInTable& Table;

	// As Class and DefinitionAst of AnalyzeClass
	const TQueryHandle<FDefinition>& Class;
	const VerseInc::CExprMacroCall& MacroCall;

	// As _Context._Package->_UploadedAtFNVersion
	uint32 UploadedAtFNVersion = 0;

	// As GetDefinitionsOfKind of the class, in the order of the source: the data members and functions, then each kind
	bool bMembersListed = false;
	TArray<TQueryHandle<FDefinition>> Members;
	TArray<TQueryHandle<FDefinition>> DataMembers;
	TArray<TQueryHandle<FDefinition>> Functions;

	// The struct walk: as VisitSet, MemberChainStr and TopmostMemberVST of AnalyzeClass (LSA:6746-6748)
	TArray<TQueryHandle<FType>> VisitedTypes;
	uLang::CUTF8String MemberChain;
	TQueryHandle<FDefinition> TopmostMember;
	bool bCycleNotHandled = false;
	int32 StructDepth = 0;

	// As GetDefinitionsOfKind<CDataDefinition> and <CFunction> of Of
	bool GetMembers(const TQueryHandle<FDefinition>& Of, TArray<TQueryHandle<FDefinition>>& OutDataMembers, TArray<TQueryHandle<FDefinition>>& OutFunctions,
		TArray<TQueryHandle<FDefinition>>* OutMembers = nullptr) const
	{
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Of).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				// TODO: a member TypeMembersQuery does not handle
				return false;
			}
			const FDefinition& Definition = *Member.Definition.Get();
			if (Definition.Kind == EDeclarationKind::Data)
			{
				if (HasMemberDefinitionInValue(Definition))
				{
					// TODO: a definition in the default value of a data member is a member of the class for a package of this
					// upload version (LSA:21950), which TypeMembersQuery does not list. The legacy compiler makes that member
					// in its order of work, so of its checks one sees it and another does not (LSA:5700-5704).
					return false;
				}
				OutDataMembers.Add(Member.Definition);
			}
			else if (Definition.Kind == EDeclarationKind::Function)
			{
				OutFunctions.Add(Member.Definition);
			}
			else
			{
				continue;
			}
			if (OutMembers != nullptr)
			{
				OutMembers->Add(Member.Definition);
			}
		}
		return true;
	}

	bool GetClassKind(const TQueryHandle<FDefinition>& Of, EClassDefinitionKind& OutKind) const
	{
		return GetClassMacroCall(Context, *Of.Get(), OutKind) != nullptr;
	}

	// As CClass::HasConcreteAttribute
	ESpecifier HasConcreteAttribute(const TQueryHandle<FDefinition>& Of) const
	{
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Of).Get();
		return Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClassHack(Attributes.MacroAttributes, Table.ConcreteClass);
	}

	bool HasImplementation(const TQueryHandle<FDefinition>& Function, bool& bOutHasImplementation) const
	{
		return ::HasImplementation(Context, Project, Table, Function, bOutHasImplementation);
	}

	// As the loop over the definitions of the class for overridden final members (LSA:6382-6415)
	bool CheckFinalOverrides()
	{
		for (const TQueryHandle<FDefinition>& Member : Members)
		{
			TQueryHandle<FDefinition> Overridden;
			const EOverrideLinkKind Link = GetOverriddenDefinition(Context, Project, Member, Overridden);
			if (Link == EOverrideLinkKind::NotHandled)
			{
				// TODO: a link that is not handled (OverrideLinksQuery)
				return false;
			}
			if (Link != EOverrideLinkKind::Overrides)
			{
				continue;
			}

			const ESpecifier Final = IsFinal(Table, *Context.Execute(DefinitionAttributesQuery, Project, Overridden).Get());
			if (Final == ESpecifier::NotHandled)
			{
				return false;
			}
			if (Final == ESpecifier::Yes)
			{
				ReportGlitch(Glitches, *Overridden.Get()->Node.Get(), EDiagnostic::ErrSemantic_CannotOverrideFinalMember,
					uLang::CUTF8String("Cannot define `%s` because it overrides `%s`, which has the `final` specifier.",
						GetQualifiedName(*Member.Get()).AsCString(), GetQualifiedName(*Overridden.Get()).AsCString()));
			}

			// TODO: ErrSemantic_Unimplemented of a native data member that overrides the data member of an interface the super
			// class has (LSA:6399-6413)
		}
		return true;
	}

	// As the check that a class that is not abstract implements its functions (LSA:6547-6558)
	bool CheckOwnAbstractFunctions()
	{
		for (const TQueryHandle<FDefinition>& Function : Functions)
		{
			bool bHasImplementation = false;
			if (!HasImplementation(Function, bHasImplementation))
			{
				return false;
			}
			if (!bHasImplementation)
			{
				ReportGlitch(Glitches, *Function.Get()->Node.Get(), EDiagnostic::ErrSemantic_AbstractFunctionInNonAbstractClass,
					uLang::CUTF8String("Non-abstract class cannot declare abstract function `%s`.", Function.Get()->Name.AsCString()));
			}
		}
		return true;
	}

	// As the check that a class that is not abstract implements the functions it inherits (LSA:6560-6602)
	bool CheckInheritedAbstractFunctions()
	{
		const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
		if (Closure.bCyclic || Closure.bNotHandled
			|| Closure.OriginalAndInherited.ContainsByPredicate([this](const FClassAtVersion& In) { return !(In.Class == Class) && In.Class.Get()->Kind == EDeclarationKind::Function; }))
		{
			// TODO: what a class inherits that InheritanceClosureQuery does not handle, and the members of an instance of a
			// parametric class, which are those of its class with the instance's arguments
			return false;
		}
		const TQueryHandle<FScope> ClassScope = Context.Execute(ScopeQuery, MakeClassScopeKey(Class));
		const TQueryHandle<FDesugaredPackage>& Package = Class.Get()->Scope.Get()->Package;
		for (const FClassAtVersion& AncestorEntry : GetInheritanceClosureAtVersion(Closure, UploadedAtFNVersion))
		{
			const TQueryHandle<FDefinition>& Ancestor = AncestorEntry.Class;
			if (Ancestor == Class)
			{
				continue;
			}

			TArray<TQueryHandle<FDefinition>> AncestorDataMembers;
			TArray<TQueryHandle<FDefinition>> AncestorFunctions;
			if (!GetMembers(Ancestor, AncestorDataMembers, AncestorFunctions))
			{
				return false;
			}
			for (const TQueryHandle<FDefinition>& AbstractFunction : AncestorFunctions)
			{
				bool bHasImplementation = false;
				if (!HasImplementation(AbstractFunction, bHasImplementation))
				{
					return false;
				}
				if (bHasImplementation)
				{
					continue;
				}

				const FDefinition& AbstractDeclaration = *AbstractFunction.Get();
				const VerseInc::CExprIdentifierUnresolved* AbstractName = GetDefinedName(static_cast<const VerseInc::CExprDefinition&>(*AbstractDeclaration.Node.Get()));
				if (AbstractName == nullptr || AbstractName->Qualifier())
				{
					// TODO: a function with a qualifier on its name, which the lookup of its implementation is filtered by
					// (_Qualifier, LSA:6576)
					return false;
				}

				// "Check if implementation is required but absent": what the class has of the name, as FindInstanceMember
				if (GetClassOverrideLookupKind(Context, Project, Class, AbstractDeclaration.Name) != EIdentifierLookupKind::Scope)
				{
					// TODO: what a class has of a name where the lookup is not made (GetClassOverrideLookupKind)
					return false;
				}
				TQueryHandle<FDefinition> AbstractBase;
				if (!GetBaseOverriddenDefinition(Context, Project, AbstractFunction, AbstractBase))
				{
					return false;
				}
				bool bHasFunctionImpl = false;
				for (const TQueryHandle<FDefinition>& Definition : Context.Execute(ScopeDefinitionsQuery, ClassScope, AbstractDeclaration.Name, FQualifier(), Package).Get()->Definitions)
				{
					if (Definition.Get()->Kind != EDeclarationKind::Function)
					{
						continue;
					}
					TQueryHandle<FDefinition> Base;
					if (!GetBaseOverriddenDefinition(Context, Project, Definition, Base))
					{
						return false;
					}
					if (Base == AbstractBase)
					{
						if (!HasImplementation(Definition, bHasFunctionImpl))
						{
							return false;
						}
						break;
					}
				}
				if (!bHasFunctionImpl)
				{
					uLang::CUTF8String AncestorName;
					if (!GetClassName(Context, Project, Ancestor, AncestorName))
					{
						return false;
					}
					ReportGlitch(Glitches, MacroCall, EDiagnostic::ErrSemantic_AbstractFunctionInNonAbstractClass,
						uLang::CUTF8String("Non-abstract class inherits abstract function `%s` from `%s` but does not provide an implementation.",
							AbstractDeclaration.Name.AsCString(), AncestorName.AsCString()));
				}
			}
		}
		return true;
	}

	// As LeavesBodilessFunctionsToUserPackages with IsSubclassableFromUserPackages (LSA:1472-1485) of Of, a class or an
	// interface of the source. False where it is not handled.
	bool LeavesBodilessFunctionsToUserPackages(const TQueryHandle<FDefinition>& Of, bool& bOutLeaves) const
	{
		bOutLeaves = false;
		EClassDefinitionKind OfKind = EClassDefinitionKind::Class;
		if (!GetClassKind(Of, OfKind))
		{
			return false;
		}
		const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, Of).Get();
		if (OfKind != EClassDefinitionKind::Interface)
		{
			if (Specifiers.Abstract != ESpecifier::Yes)
			{
				return Specifiers.Abstract == ESpecifier::No;
			}
		}
		if (Specifiers.Final != ESpecifier::No)
		{
			return Specifiers.Final == ESpecifier::Yes;
		}
		if (!VerseLegacy::IsAPIScope(Of.Get()->Scope.Get()->Package.Get()->Settings.Get()->Settings._VerseScope))
		{
			return true;
		}
		FAccessibilityScope Accessibility;
		if (!GetAccessibilityScope(Context, Project, Of, Accessibility))
		{
			// TODO: an accessibility scope that is not handled (GetAccessibilityScope, LSA:1475)
			return false;
		}
		if (!Accessibility.IsVisibleInDigest(/*bEpicInternal =*/false))
		{
			return true;
		}

		FAccessibilityScope ConstructorAccessibility;
		if (!GetConstructorAccessibilityScope(Context, Project, Of, ConstructorAccessibility))
		{
			// TODO: a constructor level or an accessibility scope that is not handled (GetConstructorAccessibilityScope, LSA:1476)
			return false;
		}
		bOutLeaves = ConstructorAccessibility.IsVisibleInDigest(/*bEpicInternal =*/false);
		return true;
	}

	// As DetectAvailableAbstractFunctions (LSA:1490-1550), which the Deferred_FinalValidation task of a class or an interface
	// calls (LSA:6366-6371)
	bool CheckAvailableAbstractFunctions(EClassDefinitionKind ClassKind)
	{
		bool bLeaves = false;
		if (!LeavesBodilessFunctionsToUserPackages(Class, bLeaves))
		{
			// TODO: `abstract` or `final`, an accessibility scope or a constructor level of the class that is not handled
			// (LSA:1473-1476, 1483)
			return false;
		}
		if (!bLeaves)
		{
			return true;
		}

		const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
		if (Closure.bCyclic || Closure.bNotHandled)
		{
			// TODO: what a class inherits that InheritanceClosureQuery does not handle, and a ring of classes (LSA:1497)
			return false;
		}

		// Read at the first function with no body
		bool bTypeVersionRead = false;
		uint64 TypeVersion = 0;
		uLang::CUTF8String ClassName;

		for (const FClassAtVersion& Ancestor : GetInheritanceClosureAtVersion(Closure, MAX_uint64))
		{
			const bool bEnclosing = Ancestor.Class == Class;
			if (!IsSourceMember(*Ancestor.Class.Get()))
			{
				// A built-in class has no function
				continue;
			}
			if (!bEnclosing && Ancestor.Class.Get()->Kind == EDeclarationKind::Function)
			{
				// TODO: the functions of an instance of a parametric class, which are those of its class (GetPrototypeDefinition,
				// LSA:1503), and its name with the instance's arguments
				return false;
			}

			TArray<TQueryHandle<FDefinition>> AncestorDataMembers;
			TArray<TQueryHandle<FDefinition>> AncestorFunctions;
			if (!GetMembers(Ancestor.Class, AncestorDataMembers, AncestorFunctions))
			{
				// TODO: the functions of a class with a member that is not handled (GetMembers, LSA:1501)
				return false;
			}
			for (const TQueryHandle<FDefinition>& Function : AncestorFunctions)
			{
				bool bHasImplementation = false;
				if (!HasImplementation(Function, bHasImplementation))
				{
					// TODO: an attribute that is not handled (DefinitionAttributesQuery) may be `native` (HasImplementation,
					// LSA:1504)
					return false;
				}
				if (bHasImplementation)
				{
					continue;
				}
				if (!bTypeVersionRead)
				{
					bTypeVersionRead = true;
					if (!IsAvailableVersionByName(Context, Project, Class) || !GetClassName(Context, Project, Class, ClassName))
					{
						// TODO: a version read by the name `available` that may not be the one the legacy compiler has
						// (IsAvailableVersionByName, LSA:1496); the name of a parametric type whose signature is not handled
						// (GetClassName, LSA:1521)
						return false;
					}
					TypeVersion = GetCombinedAvailableVersion(Context, Project, Class);
				}
				if (!IsAvailableVersionByName(Context, Project, Function))
				{
					// TODO: as of the class, of the function's version (LSA:1504, 1508)
					return false;
				}

				// As IsDefinitionAvailableAtVersion
				const uint64 ReachableAt = FMath::Max(TypeVersion, Ancestor.AvailableAtVersion);
				const FAvailableVersion& LookupVersion = *Context.Execute(DefinitionAvailableVersionQuery, Project, Function).Get();
				if (!LookupVersion.bHasVersion || LookupVersion.Version <= ReachableAt)
				{
					continue;
				}
				const unsigned long long FunctionVersion = LookupVersion.Version;
				const FDefinition& FunctionDeclaration = *Function.Get();
				if (bEnclosing)
				{
					const uLang::CUTF8String TypeGate = TypeVersion
						? uLang::CUTF8String("gate version (%llu.%02llu)", static_cast<unsigned long long>(TypeVersion / 100), static_cast<unsigned long long>(TypeVersion % 100))
						: uLang::CUTF8String("gate version (none, the type is available in every version)");
					ReportGlitch(Glitches, *FunctionDeclaration.Node.Get(), EDiagnostic::ErrSemantic_AvailableAbstractFunctionLaterThanType,
						uLang::CUTF8String("Function `%s` has an @available attribute with a gate version (%llu.%02llu) larger than the %s of the type `%s` that encloses it. "
										   "Give it a default body, or gate the type to the same version.",
							FunctionDeclaration.Name.AsCString(), FunctionVersion / 100, FunctionVersion % 100, TypeGate.AsCString(), ClassName.AsCString()));
					continue;
				}

				// "The ancestor reports a function gated later than itself, so only the path is at issue here."
				bool bAncestorLeaves = false;
				uLang::CUTF8String AncestorName;
				if (!IsAvailableVersionByName(Context, Project, Ancestor.Class) || !LeavesBodilessFunctionsToUserPackages(Ancestor.Class, bAncestorLeaves)
					|| !GetClassName(Context, Project, Ancestor.Class, AncestorName))
				{
					// TODO: as of the class, of the class the function is inherited from (LSA:1526-1527, 1541)
					return false;
				}
				if (bAncestorLeaves && LookupVersion.Version > GetCombinedAvailableVersion(Context, Project, Ancestor.Class))
				{
					continue;
				}
				const uLang::CUTF8String PathGate = ReachableAt
					? uLang::CUTF8String("gate version (%llu.%02llu)", static_cast<unsigned long long>(ReachableAt / 100), static_cast<unsigned long long>(ReachableAt % 100))
					: uLang::CUTF8String("gate version (none, they are available in every version)");
				ReportGlitch(Glitches, MacroCall, EDiagnostic::ErrSemantic_AvailableAbstractFunctionLaterThanInheritancePath,
					uLang::CUTF8String("%s `%s` inherits function `%s` from `%s`, which is gated at version (%llu.%02llu), larger than the %s at which `%s` and its inheritance "
									   "path to `%s` become available. Gate the inheritance edge to the same version, give `%s` a default body, or give it an @available "
									   "attribute with a gate version the path reaches.",
						ClassKind == EClassDefinitionKind::Interface ? "interface" : "class", ClassName.AsCString(), FunctionDeclaration.Name.AsCString(), AncestorName.AsCString(),
						FunctionVersion / 100, FunctionVersion % 100, PathGate.AsCString(), ClassName.AsCString(), AncestorName.AsCString(), FunctionDeclaration.Name.AsCString()));
			}
		}
		return true;
	}

	// As CollectDataMembersInInterfaces (LSA:5651-5674), each interface the definition of one
	bool CollectDataMembersInInterfaces(TArray<FBaseDataMember>& BaseDataMembers, TArray<TQueryHandle<FDefinition>>& AlreadyDone, const TQueryHandle<FDefinition>& ImplementingClass,
		const TArray<FSuperType>& Interfaces) const
	{
		for (const FSuperType& SuperInterface : Interfaces)
		{
			const TQueryHandle<FDefinition>& Interface = SuperInterface.Definition;

			// "Only look for data properties in interfaces that is included for the "First" time, i.e., not in any superclass or
			// through some already done path."
			if (AlreadyDone.Contains(Interface))
			{
				continue;
			}
			AlreadyDone.Add(Interface);
			if (Interface.Get()->Kind == EDeclarationKind::Function)
			{
				// TODO: the members of an instance of a parametric interface
				return false;
			}

			const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Interface).Get();
			if (SuperTypes.Kind == ESuperTypesKind::NotHandled || !CollectDataMembersInInterfaces(BaseDataMembers, AlreadyDone, ImplementingClass, SuperTypes.SuperInterfaces))
			{
				return false;
			}
			if (!AddBaseDataMembers(BaseDataMembers, Interface, ImplementingClass))
			{
				return false;
			}
		}
		return true;
	}

	// As CollectDataMembersInClass (LSA:5676-5693), of a class in no ring. Chain: the classes from the first to Of.
	bool CollectDataMembersInClass(TArray<FBaseDataMember>& BaseDataMembers, TArray<TQueryHandle<FDefinition>>& AlreadyDone, const TQueryHandle<FDefinition>& Of,
		TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>>& Chain) const
	{
		if (Of.Identity.IsZero())
		{
			return true;
		}
		if (Chain.Contains(Of) || (Of != Class && Of.Get()->Kind == EDeclarationKind::Function))
		{
			// TODO: a ring of classes, and the members of an instance of a parametric class
			return false;
		}
		Chain.Add(Of);

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Of).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			// TODO: a super type list that is not handled (SuperTypesQuery)
			return false;
		}
		return CollectDataMembersInClass(BaseDataMembers, AlreadyDone, SuperTypes.SuperClass.Definition, Chain)
			&& CollectDataMembersInInterfaces(BaseDataMembers, AlreadyDone, Of, SuperTypes.SuperInterfaces)
			&& AddBaseDataMembers(BaseDataMembers, Of, TQueryHandle<FDefinition>());
	}

	bool AddBaseDataMembers(TArray<FBaseDataMember>& BaseDataMembers, const TQueryHandle<FDefinition>& Of, const TQueryHandle<FDefinition>& ImplementingClass) const
	{
		TArray<TQueryHandle<FDefinition>> OfDataMembers;
		TArray<TQueryHandle<FDefinition>> OfFunctions;
		if (!GetMembers(Of, OfDataMembers, OfFunctions))
		{
			return false;
		}
		for (const TQueryHandle<FDefinition>& DataMember : OfDataMembers)
		{
			FBaseDataMember& Entry = BaseDataMembers.AddDefaulted_GetRef();
			if (!GetBaseOverriddenDefinition(Context, Project, DataMember, Entry.BaseDataMember))
			{
				// TODO: a link that is not handled (OverrideLinksQuery)
				return false;
			}
			Entry.ImplementingClass = ImplementingClass;
			Entry.bHasValue = HasValue(*DataMember.Get());
		}
		return true;
	}

	// "The attribute class can only be inherited by classes that have attributes" (LSA:6495-6502): once for each data member
	bool CheckAttributeClassHasAttributes()
	{
		if (DataMembers.IsEmpty())
		{
			return true;
		}
		switch (IsAttributeType(Context, Project, Class))
		{
		case ESpecifier::Yes:
			break;
		case ESpecifier::No:
			return true;
		case ESpecifier::NotHandled:
			// TODO: a super class list that is not handled (SuperTypesQuery)
			return false;
		}
		if (Class.Get()->Kind == EDeclarationKind::Function)
		{
			// TODO: the class of a parametric type, which has of its function's attributes those the function propagates
			// (Deferred_PropagateAttributes, LSA:10194-10228): `native`, the custom attribute handler, `predicts_compatible`,
			// `attribscope_class`, `attribscope_struct` and `attribscope_data`, and no other. No query answers that set.
			return false;
		}

		// As CDefinition::GetAttributes of the class: those of its name and of its definition
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Class).Get();
		if (Attributes.bNotHandled)
		{
			return false;
		}
		if (Attributes.Attributes.IsEmpty())
		{
			for (int32 Index = 0; Index < DataMembers.Num(); ++Index)
			{
				ReportGlitch(Glitches, MacroCall, EDiagnostic::ErrSemantic_Unimplemented,
					uLang::CUTF8String("Only classes with attributes can inherit from '%s'", Table.AttributeClasses.AttributeClass.Get()->Name.AsCString()));
			}
		}
		return true;
	}

	// As ValidateConcreteClassDataMemberValues (LSA:5695-5800)
	bool CheckConcreteClassDataMemberValues()
	{
		TArray<FBaseDataMember> BaseDataMembers;
		TArray<TQueryHandle<FDefinition>> AlreadyDone;
		TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> Chain;
		if (!CollectDataMembersInClass(BaseDataMembers, AlreadyDone, Class, Chain))
		{
			return false;
		}

		// The legacy compiler sorts by the base data member, those with a value first, then those with an implementing class,
		// and reads the first of each base. Here each base is read where it is first met.
		TArray<TQueryHandle<FDefinition>> Done;
		for (const FBaseDataMember& First : BaseDataMembers)
		{
			if (Done.Contains(First.BaseDataMember))
			{
				continue;
			}
			Done.Add(First.BaseDataMember);

			bool bHasValue = false;
			TQueryHandle<FDefinition> ImplementingClass;
			for (const FBaseDataMember& Entry : BaseDataMembers)
			{
				if (Entry.BaseDataMember != First.BaseDataMember)
				{
					continue;
				}
				bHasValue = bHasValue || Entry.bHasValue;
				if (!Entry.ImplementingClass.Identity.IsZero())
				{
					if (!ImplementingClass.Identity.IsZero() && ImplementingClass != Entry.ImplementingClass)
					{
						// Two interfaces have a data member of this base, an error of the legacy compiler. Which of the two
						// classes its sort puts first is not stated.
						return false;
					}
					ImplementingClass = Entry.ImplementingClass;
				}
			}
			if (bHasValue)
			{
				continue;
			}

			const FDefinition& BaseDataMember = *First.BaseDataMember.Get();
			const TQueryHandle<FDefinition>& DeclaringClass = BaseDataMember.Scope.Get()->Type;
			EClassDefinitionKind DeclaringKind = EClassDefinitionKind::Class;
			if (DeclaringClass.Identity.IsZero() || !GetClassKind(DeclaringClass, DeclaringKind))
			{
				return false;
			}
			const bool bDeclaringInterface = DeclaringKind == EClassDefinitionKind::Interface;
			if (bDeclaringInterface && !VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceConcreteInterfaceData(UploadedAtFNVersion))
			{
				continue;
			}

			const TQueryHandle<FDefinition>& ImplementingClassOrSelf = ImplementingClass.Identity.IsZero() ? Class : ImplementingClass;
			const TQueryHandle<FDefinition>& Superclass = bDeclaringInterface ? ImplementingClassOrSelf : DeclaringClass;

			// "Is a proper ancestor of this class, no further up than the class the member must be initialized through,
			// <concrete>? It has already reported the member; avoid an error pile-up."
			bool bProperAncestorIsConcrete = false;
			for (TQueryHandle<FDefinition> Ancestor = Class; Ancestor != Superclass;)
			{
				const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Ancestor).Get();
				if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
				{
					return false;
				}
				Ancestor = SuperTypes.SuperClass.Definition;
				if (Ancestor.Identity.IsZero())
				{
					break;
				}
				const ESpecifier Concrete = HasConcreteAttribute(Ancestor);
				if (Concrete == ESpecifier::NotHandled)
				{
					return false;
				}
				if (Concrete == ESpecifier::Yes)
				{
					bProperAncestorIsConcrete = true;
					break;
				}
			}
			if (bProperAncestorIsConcrete)
			{
				continue;
			}

			uLang::CUTF8String DeclaringName;
			uLang::CUTF8String ClassName;
			if (!GetClassName(Context, Project, DeclaringClass, DeclaringName) || !GetClassName(Context, Project, Class, ClassName))
			{
				return false;
			}
			ReportGlitch(Glitches, MacroCall, EDiagnostic::ErrSemantic_ConcreteClassDataMemberLacksValue,
				uLang::CUTF8String("Data member `%s` of %s `%s` must have an initializer. (Reason: class `%s` is `concrete`)",
					BaseDataMember.Name.AsCString(), bDeclaringInterface ? "interface" : "class", DeclaringName.AsCString(), ClassName.AsCString()));
		}
		return true;
	}

	// As the Deferred_ValidateAttributes task of a class or an interface (LSA:6373-6712), where it reads the members
	void CheckClassOrInterface(EClassDefinitionKind ClassKind)
	{
		// The checks of the members themselves, whose tasks the legacy compiler queues before that of the class
		MakePart([this] { return bMembersListed && CheckFinalMembers(); });

		// TODO: what a part reads of an inherited class where the class inherits from itself or from a class that does, whose
		// super types the legacy compiler drops at the class it validates (ErrSemantic_InterfaceOrClassInheritsFromItself,
		// LSA:6346-6363), or through a super type list that is not handled (SuperTypesQuery)
		const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
		const bool bClosureNotKnown = Closure.bCyclic || Closure.bNotHandled;

		// TODO: ValidateCastability (LSA:6377)

		MakePart([this, bClosureNotKnown] { return bMembersListed && !bClosureNotKnown && CheckFinalOverrides(); });

		// The constructor and the effects of each super interface (LSA:6417-6426) are ClassSuperTypesValidationQuery's

		if (ClassKind == EClassDefinitionKind::Class)
		{
			// ValidateFinalSuperAttribute (LSA:6430) is to be ClassSuperTypesValidationQuery's
			// The data members that shadow or override an inherited one (LSA:6435-6493) are OverrideValidationQuery's
			MakePart([this] { return bMembersListed && CheckAttributeClassHasAttributes(); });

			// TODO: the `concrete` `entitlement` subclasses (LSA:6504-6526)

			const ESpecifier Abstract = Context.Execute(ClassSpecifiersQuery, Project, Class).Get()->Abstract;
			const ESpecifier Concrete = HasConcreteAttribute(Class);
			MakePart([this, Abstract, Concrete]
			{
				if (Abstract == ESpecifier::NotHandled || Concrete == ESpecifier::NotHandled)
				{
					return false;
				}
				if (Abstract == ESpecifier::Yes && Concrete == ESpecifier::Yes)
				{
					uLang::CUTF8String ClassName;
					if (!GetClassName(Context, Project, Class, ClassName))
					{
						return false;
					}
					ReportGlitch(Glitches, MacroCall, EDiagnostic::ErrSemantic_AbstractConcreteClass,
						uLang::CUTF8String("`concrete` classes must not be `abstract.  `concrete` class %s is `abstract`.", ClassName.AsCString()));
				}
				return true;
			});
			MakePart([this, Abstract] { return Abstract == ESpecifier::Yes || (Abstract == ESpecifier::No && bMembersListed && CheckOwnAbstractFunctions()); });
			MakePart([this, Abstract, bClosureNotKnown] { return Abstract == ESpecifier::Yes || (Abstract == ESpecifier::No && bMembersListed && !bClosureNotKnown && CheckInheritedAbstractFunctions()); });

			// "The check is local to the class marked <concrete>. A subclass may add uninitialized data members, and simply
			// isn't concrete."
			MakePart([this, Concrete, bClosureNotKnown] { return Concrete == ESpecifier::No || (Concrete == ESpecifier::Yes && !bClosureNotKnown && CheckConcreteClassDataMemberValues()); });

			// ValidatePersistableClass and ValidatePersistableClassDataMemberTypes (LSA:6613-6620) are
			// PersistableValidationQuery's
			// The checks against the super class (LSA:6622-6661) are ClassSuperTypesValidationQuery's
		}

		// The data members of an interface with `override` or that override one (LSA:6666-6692) are OverrideValidationQuery's
		// The `allocates` effect of a unique class (LSA:6694-6711) is ClassSuperTypesValidationQuery's

		// Of the Deferred_FinalValidation task (LSA:6366-6371): its DetectAvailableMismatchInAttributes is
		// DefinitionDependenciesQuery's, and its DetectAvailableOverrides OverrideValidationQuery's
		MakePart([this, ClassKind] { return CheckAvailableAbstractFunctions(ClassKind); });
	}

	// The data members of Struct, a struct that is visited: as the loop of ContainsCycle over them (LSA:6768-6780)
	bool StructMembersContainCycle(const TQueryHandle<FDefinition>& Struct, const FClassType* Instance)
	{
		TArray<TQueryHandle<FDefinition>> StructDataMembers;
		TArray<TQueryHandle<FDefinition>> StructFunctions;
		if (!GetMembers(Struct, StructDataMembers, StructFunctions))
		{
			bCycleNotHandled = true;
			return false;
		}

		FTypeRelationContext Relation{Context, Project, UploadedAtFNVersion};
		for (const TQueryHandle<FDefinition>& Member : StructDataMembers)
		{
			// As GetType of the member: of an instance the class's with the instance's arguments for the type variables
			const FDataDefinitionType& DataType = *Context.Execute(DataDefinitionTypeQuery, Project, Member).Get();
			TQueryHandle<FType> MemberType = DataType.PositiveType;
			if (DataType.Kind == EDataDefinitionTypeKind::HasType && Instance != nullptr)
			{
				MemberType = Substitute(Relation, MemberType, ETypePolarity::Positive, Instance->TypeVariableSubstitutions);
			}
			if (DataType.Kind != EDataDefinitionTypeKind::HasType || MemberType.Identity.IsZero())
			{
				// TODO: a data member whose type is not handled (DataDefinitionTypeQuery), and a substitution that is not
				bCycleNotHandled = true;
				return false;
			}

			if (ContainsCycle(GetInnerType(MemberType)))
			{
				MemberChain = uLang::CUTF8String(".%s%s", Member.Get()->Name.AsCString(), MemberChain.AsCString());
				TopmostMember = Member;
				return true;
			}
			if (bCycleNotHandled)
			{
				return false;
			}
		}
		return false;
	}

	// As ContainsCycle of AnalyzeClass (LSA:6750-6808), the struct that is checked visited before
	bool ContainsCycle(const TQueryHandle<FType>& Type)
	{
		const TQueryHandle<FType> NormalType = GetNormalType(Type);
		if (const FClassType* ClassType = NormalType.Get()->As<FClassType>())
		{
			// "Classes are okay since they are references and can break a circular loop". A built-in class is no struct.
			const TQueryHandle<FDefinition>& Declaration = ClassType->Definition.Declaration;
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (Declaration.Identity.IsZero() || !GetClassKind(Declaration, ClassKind) || ClassKind != EClassDefinitionKind::Struct)
			{
				return false;
			}

			// "If it has been tested or in the middle of testing ignore - unless it is also the original top-level type then
			// found circular nesting!"
			const FClassType* Instance = IsInstance(*ClassType) ? ClassType : nullptr;
			if (Declaration == Class && Instance == nullptr)
			{
				return true;
			}
			if (VisitedTypes.Contains(NormalType))
			{
				return false;
			}
			VisitedTypes.Add(NormalType);
			if (StructDepth >= MaxStructDepth)
			{
				// The legacy compiler's walk ends by its visited marks; this one answers not handled here
				bCycleNotHandled = true;
				return false;
			}
			TGuardValue<int32> DepthGuard(StructDepth, StructDepth + 1);
			return StructMembersContainCycle(Declaration, Instance);
		}
		if (const FTupleType* TupleType = NormalType.Get()->As<FTupleType>())
		{
			// "If we have already tested this tuple type before, ignore it."
			if (VisitedTypes.Contains(NormalType))
			{
				return false;
			}
			VisitedTypes.Add(NormalType);

			int32 ElemIdx = 0;
			for (const TQueryHandle<FType>& ElementType : TupleType->Elements)
			{
				if (ContainsCycle(GetInnerType(ElementType)))
				{
					MemberChain = uLang::CUTF8String("(%i)%s", ElemIdx, MemberChain.AsCString());
					return true;
				}
				if (bCycleNotHandled)
				{
					return false;
				}
				++ElemIdx;
			}
		}
		return false;
	}

	// As the checks of a struct (LSA:6714-6857), where they read the members
	void CheckStruct()
	{
		// ErrSemantic_StructSuperType (LSA:6719-6722) is reported by SuperTypesQuery

		if (!bMembersListed)
		{
			// Each part reads the members
			bNotHandled = true;
			return;
		}

		// "Structs may not have functions"
		for (const TQueryHandle<FDefinition>& Function : Functions)
		{
			ReportGlitch(Glitches, *Function.Get()->Node.Get(), EDiagnostic::ErrSemantic_StructFunction);
		}

		// "Structs may not have mutable data members"
		for (const TQueryHandle<FDefinition>& DataMember : DataMembers)
		{
			if (DataMember.Get()->bVar)
			{
				ReportGlitch(Glitches, *DataMember.Get()->Node.Get(), EDiagnostic::ErrSemantic_StructMutable);
			}
		}

		// The checks of the members themselves, whose tasks the legacy compiler queues before those of the struct
		MakePart([this] { return CheckFinalMembers(); });

		// "Ensure all data members have initializers if the struct is `concrete`." This check runs before a definition in a
		// default value is made, for every upload version.
		MakePart([this]
		{
			const ESpecifier Concrete = HasConcreteAttribute(Class);
			if (Concrete == ESpecifier::NotHandled)
			{
				return false;
			}
			if (Concrete == ESpecifier::Yes)
			{
				uLang::CUTF8String ClassName;
				if (!GetClassName(Context, Project, Class, ClassName))
				{
					return false;
				}
				for (const TQueryHandle<FDefinition>& DataMember : DataMembers)
				{
					if (!HasValue(*DataMember.Get()))
					{
						ReportGlitch(Glitches, *DataMember.Get()->Node.Get(), EDiagnostic::ErrSemantic_ConcreteClassDataMemberLacksValue,
							uLang::CUTF8String("Data member `%s` of `concrete` struct `%s` lacks an initializer.", DataMember.Get()->Name.AsCString(), ClassName.AsCString()));
					}
				}
			}
			return true;
		});

		// A `persistable` parametric struct and ValidatePersistableDataMemberType (LSA:6826-6854) are
		// PersistableValidationQuery's

		// "Structs may not contain themselves, either directly or indirectly"
		MakePart([this]
		{
			const bool bContainsCycle = StructMembersContainCycle(Class, nullptr);
			if (bCycleNotHandled)
			{
				return false;
			}
			if (bContainsCycle)
			{
				ReportGlitch(Glitches, *TopmostMember.Get()->Node.Get(), EDiagnostic::ErrSemantic_StructContainsItself,
					uLang::CUTF8String("Structs may not contain themselves - examine member chain `%s`.", MemberChain.AsCString()));
			}
			return true;
		});
	}

	// As the Deferred_ValidateAttributes task of AnalyzeDataDefinition for a definition with no value (LSA:22025-22039), of
	// the data members of the class. That of a function is FunctionDefinitionValidationQuery's.
	bool CheckFinalMembers()
	{
		if (!VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFinalSpecifierFixes(UploadedAtFNVersion))
		{
			return true;
		}
		if (IsConstructorFunctionBody(Context, *Class.Get()))
		{
			// TODO: a class that is the body of a function marked `constructor`. The legacy compiler analyzes that class as a
			// definition in the function's body (ValidateConstructorFunctionBody), and reports this of none of its data members.
			return false;
		}

		for (const TQueryHandle<FDefinition>& Member : DataMembers)
		{
			const FDefinition& Definition = *Member.Get();
			if (HasValue(Definition))
			{
				continue;
			}

			const ESpecifier Final = IsFinal(Table, *Context.Execute(DefinitionAttributesQuery, Project, Member).Get());
			if (Final == ESpecifier::NotHandled)
			{
				return false;
			}
			if (Final != ESpecifier::Yes)
			{
				continue;
			}

			ReportGlitch(Glitches, *Definition.Node.Get(), EDiagnostic::ErrSemantic_MissingFinalFieldInitializer,
				uLang::CUTF8String("Final data member '%s' is not initialized. Since it cannot be overridden, it must be initialized here.", Definition.Name.AsCString()));
		}
		return true;
	}

	void Check(EClassDefinitionKind ClassKind)
	{
		bMembersListed = GetMembers(Class, DataMembers, Functions, &Members);
		if (ClassKind == EClassDefinitionKind::Struct)
		{
			CheckStruct();
		}
		else
		{
			CheckClassOrInterface(ClassKind);
		}
	}

	// The depth of structs at which the struct walk answers not handled
	static constexpr int32 MaxStructDepth = 128;
};

// The checks of one class or interface against its super types, part by part. A function that returns bool returns false
// where something it reads is not handled.
struct FClassSuperTypesCheck : FCheckParts
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const FBuiltInTable& Table;

	// As Class, DefinitionAst and Kind of AnalyzeClass
	const TQueryHandle<FDefinition>& Class;
	const VerseInc::CExprMacroCall& MacroCall;
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;

	const FClassSpecifiers& Specifiers;

	// As ClassKindAsCString
	const char* GetKindString() const
	{
		return ClassKind == EClassDefinitionKind::Interface ? "interface" : "class";
	}

	// The scope the class is in
	const FScope& GetScope() const
	{
		return *Class.Get()->Scope.Get();
	}

	// As RequireConstructorAccessible (LSA:2009-2031) of a super type, from the class
	bool RequireConstructorAccessible(const FSuperType& SuperType, const char* SuperKind)
	{
		const FClassSpecifiers& SuperSpecifiers = *Context.Execute(ClassSpecifiersQuery, Project, SuperType.Definition).Get();
		if (!SuperSpecifiers.bClass || SuperSpecifiers.ConstructorAccess.Kind == EDefinitionAccessLevelKind::NotHandled)
		{
			// TODO: a constructor level that is not handled (ClassSpecifiersQuery)
			return false;
		}

		const TQueryHandle<FScope> ClassScope = Context.Execute(ScopeQuery, MakeClassScopeKey(Class));
		switch (IsConstructorAccessibleFrom(Context, Project, SuperType.Definition, SuperType.PositiveType, ClassScope))
		{
		case EAccessible::Yes:
			return true;
		case EAccessible::No:
			break;
		case EAccessible::NotHandled:
			// TODO: an access level that is not handled, of the super type or of a definition it is in (IsAccessibleFrom)
			return false;
		}

		// The scope is the class
		uLang::CUTF8String Message;
		if (!GetConstructorInaccessibleMessage(Context, Project, SuperType.Definition, SuperSpecifiers.ConstructorAccess, SuperKind, "class", GetScopePath(ClassScope), Message))
		{
			return false;
		}
		ReportGlitch(Glitches, MacroCall, EDiagnostic::ErrSemantic_Inaccessible, MoveTemp(Message));
		return true;
	}

	// As RequireEffects of the constructor effects of a super type against those of the class
	bool RequireSuperTypeEffects(const FSuperType& SuperType, const char* RequiredEffectSourceString, const char* AllowedEffectSourceString)
	{
		const FClassSpecifiers& SuperSpecifiers = *Context.Execute(ClassSpecifiersQuery, Project, SuperType.Definition).Get();
		if (!SuperSpecifiers.bClass || SuperSpecifiers.bConstructorEffectsNotHandled || Specifiers.bConstructorEffectsNotHandled)
		{
			// TODO: effects that are not handled (GetEffectsFromAttributes)
			return false;
		}
		RequireEffects(Glitches, Table, GetScope(), MacroCall, SuperSpecifiers.ConstructorEffects, Specifiers.ConstructorEffects, RequiredEffectSourceString, AllowedEffectSourceString);
		return true;
	}

	// As AsNameCString of a super class: a built-in class has the name the built-in table says
	bool GetSuperClassName(const TQueryHandle<FDefinition>& SuperClass, uLang::CUTF8String& OutName) const
	{
		if (IsBuiltIn(*SuperClass.Get()))
		{
			OutName = SuperClass.Get()->BuiltIn.Get()->Name;
			return true;
		}
		return GetClassName(Context, Project, SuperClass, OutName);
	}

	// As the ValidateNonAttributeType of AddSuperType (LSA:5895-5900, 24382-24403), of each expression that AddSuperType is
	// called with, on the expression: an attribute class is no super type of a class that no module of Epic's has
	bool CheckNonAttributeSuperTypes()
	{
		if (IsAuthoredByEpic(Context, Class.Get()->Scope))
		{
			return true;
		}

		// What each expression denotes is analyzed as SuperTypesQuery analyzes it, which reports of it
		FFunctionState Function;
		FTypeExpressionScope Scope;
		if (!GetSuperTypeScope(Context, Project, Class, Function, Scope))
		{
			return false;
		}
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperTypeAst : MacroCall.Clauses()[0].Exprs())
		{
			FTypeExpression SuperType;
			AnalyzeSuperTypeExpression(Context, Project, Scope, *SuperTypeAst, SuperType);
			if (SuperType.Kind == ETypeExpressionKind::NotHandled)
			{
				return false;
			}
			if (SuperType.Kind != ETypeExpressionKind::IsType || IsUnknownType(SuperType.NegativeType) || IsUnknownType(SuperType.PositiveType))
			{
				// No type, or an error: no AddSuperType
				continue;
			}

			// The negative and the positive type are of one class, or are no super type
			const FClassType* SuperClass = GetNormalType(SuperType.PositiveType).Get()->As<FClassType>();
			if (SuperClass == nullptr)
			{
				continue;
			}
			const TQueryHandle<FDefinition> SuperDefinition = SuperClass->Definition.Declaration.IsNullOrEmpty() ? FindLookupDefinition(Table, SuperClass->Definition.BuiltIn)
				: SuperClass->Definition.Declaration;
			switch (IsAttributeType(Context, Project, SuperDefinition))
			{
			case ESpecifier::Yes:
				break;
			case ESpecifier::No:
				continue;
			case ESpecifier::NotHandled:
				// TODO: a super class list that is not handled (SuperTypesQuery)
				return false;
			}

			uLang::CUTF8String SuperClassName;
			if (!GetSuperClassName(SuperDefinition, SuperClassName))
			{
				return false;
			}
			ReportGlitch(Glitches, *SuperTypeAst, EDiagnostic::ErrSemantic_Unsupported,
				uLang::CUTF8String("Attributes cannot be used as data types. Attribute types are meant to be used in attribute expressions: @%s or <%s>", SuperClassName.AsCString(),
					SuperClassName.AsCString()));
		}
		return true;
	}

	// ErrSemantic_FinalSuperclass (LSA:6633-6643)
	bool CheckFinalSuperClass(const FSuperType& SuperClass)
	{
		switch (Context.Execute(ClassSpecifiersQuery, Project, SuperClass.Definition).Get()->Final)
		{
		case ESpecifier::No:
			return true;
		case ESpecifier::Yes:
			break;
		case ESpecifier::NotHandled:
			// TODO: an attribute of the super class's macro that is not handled (DefinitionAttributesQuery) may be `final`
			return false;
		}

		uLang::CUTF8String ClassName;
		uLang::CUTF8String SuperClassName;
		if (!GetClassName(Context, Project, Class, ClassName) || !GetClassName(Context, Project, SuperClass.Definition, SuperClassName))
		{
			return false;
		}
		ReportGlitch(Glitches, MacroCall, EDiagnostic::ErrSemantic_FinalSuperclass,
			uLang::CUTF8String("Class `%s` cannot be a subclass of the class `%s` which has the `final` attribute.", ClassName.AsCString(), SuperClassName.AsCString()));
		return true;
	}

	// ErrSemantic_NonNativeSuperClass (LSA:6645-6658)
	bool CheckNativeSuperClass(const FSuperType& SuperClass)
	{
		// TODO: an attribute that is not handled (DefinitionAttributesQuery) may be `native`
		const ESpecifier Native = IsNativeClass(Table, *Context.Execute(DefinitionAttributesQuery, Project, Class).Get());
		if (Native != ESpecifier::Yes)
		{
			return Native == ESpecifier::No;
		}
		const ESpecifier SuperNative = IsNativeClass(Table, *Context.Execute(DefinitionAttributesQuery, Project, SuperClass.Definition).Get());
		if (SuperNative != ESpecifier::No)
		{
			return SuperNative == ESpecifier::Yes;
		}

		uLang::CUTF8String ClassName;
		uLang::CUTF8String SuperClassName;
		if (!GetClassName(Context, Project, Class, ClassName) || !GetSuperClassName(SuperClass.Definition, SuperClassName))
		{
			return false;
		}
		ReportGlitch(Glitches, MacroCall, EDiagnostic::ErrSemantic_NonNativeSuperClass,
			uLang::CUTF8String("Any superclass of the native class `%s` must also be a native class and the superclass `%s` is non-native.", ClassName.AsCString(),
				SuperClassName.AsCString()));
		return true;
	}

	// The `allocates` effect of a unique class or interface (LSA:6694-6711)
	bool CheckUniqueEffects()
	{
		// TODO: `unique` that is not handled (IsUnique), and effects that are not (GetEffectsFromAttributes)
		if (Specifiers.Unique != ESpecifier::Yes)
		{
			return Specifiers.Unique == ESpecifier::No;
		}
		if (Specifiers.bConstructorEffectsNotHandled)
		{
			return false;
		}

		// "Classes have a version-gated deprecation warning; interfaces always require allocates."
		const FScope& Scope = GetScope();
		const uLang::CUTF8String AllowedEffectSourceString("the %s's declared constructor effects", GetKindString());
		if (ClassKind == EClassDefinitionKind::Class && Scope.Package.Get()->EffectiveVerseVersion < Context.GetQueryData<FClassSuperTypesRules>()->UniqueRequiresAllocatesVersion)
		{
			RequireEffects(Glitches, Table, Scope, MacroCall, Table.EffectSets.Allocates, Specifiers.ConstructorEffects, "<unique> specifier in a future version of the Verse language",
				AllowedEffectSourceString.AsCString(), EDiagnostic::WarnSemantic_DeprecatedUniqueWithoutAllocates);
		}
		else
		{
			RequireEffects(Glitches, Table, Scope, MacroCall, Table.EffectSets.Allocates, Specifiers.ConstructorEffects, "<unique> specifier", AllowedEffectSourceString.AsCString());
		}
		return true;
	}

	// As the Deferred_ValidateAttributes task of a class or an interface (LSA:6373-6712), where it reads no member
	void Check()
	{
		// TODO: a class that inherits from itself, whose super types the legacy compiler drops where it validates that class
		// first of its ring (LSA:6351-6363). A class above one keeps its own, and so does one above a super type list that
		// is not handled unless it inherits from itself through it: the closure does not tell the two apart.
		const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Class).Get();
		if (Closure.bCyclic || Closure.bNotHandled || SuperTypes.Kind != ESuperTypesKind::Analyzed)
		{
			// TODO: a super type list that is not handled (SuperTypesQuery)
			bNotHandled = true;
		}
		else
		{
			// One that is written twice is checked twice
			const uLang::CUTF8String SuperInterfaceSource("%s's super-interface", GetKindString());
			const uLang::CUTF8String EffectDeclarationSource("this %s's effect declaration", GetKindString());
			for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
			{
				MakePart([this, &SuperInterface] { return RequireConstructorAccessible(SuperInterface, "interface"); });
				if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceInterfaceConstructionEffects(GetUploadedAtFNVersion(GetScope())))
				{
					MakePart([this, &SuperInterface, &SuperInterfaceSource, &EffectDeclarationSource]
					{
						return RequireSuperTypeEffects(SuperInterface, SuperInterfaceSource.AsCString(), EffectDeclarationSource.AsCString());
					});
				}
			}

			// TODO: ValidateFinalSuperAttribute (LSA:6115-6170): ErrSemantic_DirectTypeLacksBaseType of a `final_super` class
			// with no super type, ErrSemantic_MissingAttribute of a class over a `final_super_base` type

			if (MacroCall.Clauses().Num() > 1)
			{
				MakePart([this] { return CheckNonAttributeSuperTypes(); });
			}

			const FSuperType& SuperClass = SuperTypes.SuperClass;
			if (ClassKind == EClassDefinitionKind::Class && !SuperClass.Definition.Identity.IsZero())
			{
				// "Require that the super class constructor is accessible from this class."
				MakePart([this, &SuperClass] { return RequireConstructorAccessible(SuperClass, "class"); });
				MakePart([this, &SuperClass] { return CheckFinalSuperClass(SuperClass); });
				MakePart([this, &SuperClass] { return CheckNativeSuperClass(SuperClass); });

				// "The class must have at least the same effects as its super-class."
				MakePart([this, &SuperClass] { return RequireSuperTypeEffects(SuperClass, "class's super-class", "this class's effect declaration"); });
			}
		}

		MakePart([this] { return CheckUniqueEffects(); });
	}
};
} // namespace

bool GetConstructorInaccessibleMessage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const FDefinitionAccessLevel& Level,
	const char* Kind, const char* ScopeKind, const uLang::CUTF8String& ScopePath, uLang::CUTF8String& OutMessage)
{
	// As GetQualifiedNameString of the class: the class of a parametric type is in its function, "(/p/c:)c(t)"
	uLang::CUTF8String QualifiedName = GetQualifiedName(*Class.Get());
	if (Class.Get()->Kind == EDeclarationKind::Function)
	{
		uLang::CUTF8String ClassName;
		if (!GetClassName(Context, Project, Class, ClassName))
		{
			return false;
		}
		QualifiedName = uLang::CUTF8String("(%s:)%s", GetScopePath(Context.Execute(ScopeQuery, MakeClassScopeKey(Class))).AsCString(), ClassName.AsCString());
	}
	OutMessage = uLang::CUTF8String("Invalid access of %s %s constructor `%s` from %s `%s`.", GetLevelCode(Level).AsCString(), Kind, QualifiedName.AsCString(), ScopeKind, ScopePath.AsCString());
	return true;
}

bool HasImplementation(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FDefinition>& Function, bool& bOutHasImplementation)
{
	bOutHasImplementation = HasValue(*Function.Get());
	if (!bOutHasImplementation)
	{
		const ESpecifier Native = IsNative(Table, *Context.Execute(DefinitionAttributesQuery, Project, Function).Get());
		if (Native == ESpecifier::NotHandled)
		{
			return false;
		}
		bOutHasImplementation = Native == ESpecifier::Yes;
	}
	return true;
}

void ClassMembersValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class)
{
	const FDefinition& Declaration = *Class.Get();
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	const VerseInc::CExprMacroCall* MacroCall = GetClassMacroCall(Context, Declaration, ClassKind);
	check(MacroCall != nullptr);

	FClassMembersCheck Check{{}, Context, Project, *Context.Execute(BuiltInTableQuery).Get(), Class, *MacroCall, GetUploadedAtFNVersion(*Declaration.Scope.Get())};
	Check.Check(ClassKind);

	// The glitches are of the parts that were made, also where another part is not handled
	FDefinitionValidation Result;
	Result.bNotHandled = Check.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Check.Glitches));
}

void ClassSuperTypesValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class)
{
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	const VerseInc::CExprMacroCall* MacroCall = GetClassMacroCall(Context, *Class.Get(), ClassKind);
	check(MacroCall != nullptr);
	if (ClassKind == EClassDefinitionKind::Struct)
	{
		// A struct has no super type, and is never unique
		OutHandle.Finalize(FDefinitionValidation());
		return;
	}

	FClassSuperTypesCheck Check{{}, Context, Project, *Context.Execute(BuiltInTableQuery).Get(), Class, *MacroCall, ClassKind, *Context.Execute(ClassSpecifiersQuery, Project, Class).Get()};
	Check.Check();

	// The glitches are of the parts that were made, also where another part is not handled
	FDefinitionValidation Result;
	Result.bNotHandled = Check.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Check.Glitches));
}
