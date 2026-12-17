// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DependencyValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AttributeArgumentQueries.h"
#include "Compiler/AttributeValidationQueries.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeFormerAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp
// LST: Legacy/Semantics/LegacySemanticTypes.cpp

// 1 - initial version
// 2 - not handled where the `@available` is of a module whose first explicit definition is not known
// 3 - a member whose first definition by its links is not the one by its candidates is not handled also where its
//     candidate is none: a method that is linked with no `override`
// 4 - a union in a type is a dependency
// 5 - a `castable_subtype` family or `generator` call that is a type alias is checked as one
// 6 - a parametric union is a dependency as its function, and the arguments of an instance are dependencies
// 7 - the function that is the value domain of data is a dependency
// 8 - an attribute that is a call is no `available`, and what its analyzed expression names is a dependency
// 9 - a function that is the value domain of data may be named with a qualifier, and after a dot: the modules on the left
//     of the dot are dependencies
static constexpr uint32 GDefinitionDependenciesQueryVersion = 9;

static void RegisterDependencyValidationQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&DefinitionDependenciesQuery, "DefinitionDependenciesQuery")
		.AddVersion(GDefinitionDependenciesQueryVersion);
	AddIdentifierLookup(Registration);
	AddTypeRelations(Registration);
	AddAvailableWords(Registration);
	AddAccessLevelAnalysis(Registration);
}
static const FQueryRegistrar GDependencyValidationQueriesRegistrar(&RegisterDependencyValidationQueries);

namespace
{
// A definition that a type or an attribute names
struct FDependency
{
	TQueryHandle<FDefinition> Definition;

	// Of the class of a parametric type, which is a definition in the function Definition: its name (FTypeDefinition::ClassName)
	uLang::CUTF8String ClassName;

	bool operator==(const FDependency& Other) const
	{
		return Definition == Other.Definition && ClassName == Other.ClassName;
	}
};

struct FDefinitionDependencies
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;

	// As Dependee
	const TQueryHandle<FDefinition>& Definition;
	const FDefinition& Self;

	FGlitchList& Glitches;

	// As _Context._Package->_UploadedAtFNVersion of the task, which is the package of the definition
	uint32 UploadedAtFNVersion = 0;

	// As GlitchNode
	const VerseInc::CExpressionBase* GlitchNode = nullptr;

	// As bRunFullAccessibilityCheck, with the accessibility scope of the definition
	bool bRunFullAccessibilityCheck = false;
	FAccessibilityScope Accessibility;

	// As ShouldDetectAvailableMismatch of the definition
	bool bDetectAvailableMismatch = false;

	// Something the check reads is not handled
	bool bNotHandled = false;

	// IsAvailableVersionByName of the definition, once asked
	bool bDependeeVersionAsked = false;
	bool bDependeeVersionByName = false;

	TArray<TQueryHandle<FType>, TInlineAllocator<16>> VisitedTypes;
	TArray<FDependency, TInlineAllocator<8>> VisitedDependencies;

	// As ShouldDetectAvailableMismatch (LSA:1405-1427) of the definition, which is in no body
	bool ShouldDetectAvailableMismatch() const
	{
		if (!VerseLegacy::IsAPIScope(Self.Scope.Get()->Package.Get()->Settings.Get()->Settings._VerseScope))
		{
			return false;
		}
		for (TQueryHandle<FScope> Scope = Self.Scope; !Scope.Identity.IsZero(); Scope = Scope.Get()->Parent)
		{
			// A function that is no parametric type, and the function of a `type{..}`
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (Scope.Get()->Kind == EScopeKind::Function && GetClassMacroCall(Context, *Scope.Get()->Function.Get(), ClassKind) == nullptr)
			{
				return false;
			}
		}
		return true;
	}

	// As GetQualifiedNameString of a dependency
	static uLang::CUTF8String GetDependencyName(const FDependency& Dependency)
	{
		const FDefinition& Declaration = *Dependency.Definition.Get();
		if (Dependency.ClassName.IsEmpty())
		{
			return GetQualifiedName(Declaration);
		}

		// The class of a parametric type is a definition of its function's scope: "(/p/c:)c(t)"
		return uLang::CUTF8String("(%s/%s:)%s", GetScopePath(Declaration.Scope).AsCString(), Declaration.Name.AsCString(), Dependency.ClassName.AsCString());
	}

	// As DetectAvailableMismatch (LSA:1379-1402)
	void DetectAvailableMismatch(const FDependency& Dependency)
	{
		if (!bDetectAvailableMismatch)
		{
			return;
		}
		if (!bDependeeVersionAsked)
		{
			bDependeeVersionAsked = true;
			bDependeeVersionByName = IsAvailableVersionByName(Context, Project, Definition);
		}
		if (!bDependeeVersionByName || !IsAvailableVersionByName(Context, Project, Dependency.Definition))
		{
			bNotHandled = true;
			return;
		}

		// The class of a parametric type has no attributes: the version of its function
		const uint64 DependeeVersion = GetCombinedAvailableVersion(Context, Project, Definition);
		const uint64 DependencyVersion = GetCombinedAvailableVersion(Context, Project, Dependency.Definition);
		if (DependeeVersion >= DependencyVersion)
		{
			return;
		}
		ReportGlitch(Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_Inaccessible,
			uLang::CUTF8String("Definition %s is available at Fortnite version %llu.%02llu or later, but depends on %s, which is only available at Fortnite version %llu.%02llu or later. "
							   "The definition should not be available for any Fortnite version that its dependencies are not.",
				GetQualifiedName(Self).AsCString(),
				static_cast<unsigned long long>(DependeeVersion / 100), static_cast<unsigned long long>(DependeeVersion % 100),
				GetDependencyName(Dependency).AsCString(),
				static_cast<unsigned long long>(DependencyVersion / 100), static_cast<unsigned long long>(DependencyVersion % 100)));
	}

	// As DetectInaccessibleDependency of a definition (LSA:1291-1373)
	void DetectInaccessibleDependency(const FDependency& Visited)
	{
		FDependency Dependency = Visited;
		if (!Dependency.ClassName.IsEmpty())
		{
			// The class of a parametric type is as accessible as its function. For a package uploaded before that it is a
			// definition of a function's scope that is no data, of which nothing is checked. "A parametric union is as
			// accessible as its type function", for a package of any version.
			if (GetUnionMacroCall(Context, *Dependency.Definition.Get()) == nullptr
				&& !VerseLegacy::VerseFN::UploadedAtFNVersion::DetectInaccessibleParametricTypeDependencies(UploadedAtFNVersion))
			{
				return;
			}
			Dependency.ClassName = uLang::CUTF8String();
		}

		// TODO: a parameter with a default value, which a type names none of: what an expression names (VisitAllDefinitions
		// of an Ast node, LSA:1225-1276)

		FAccessibilityScope DependencyAccessibility;
		if (!GetAccessibilityScope(Context, Project, Dependency.Definition, DependencyAccessibility))
		{
			bNotHandled = true;
			return;
		}
		switch (IsSubsetOf(Context, Project, Accessibility, DependencyAccessibility, UploadedAtFNVersion))
		{
		case EAccessible::NotHandled:
			// TODO: a relation of two types that is not handled (TypeRelations.h)
			bNotHandled = true;
			return;

		case EAccessible::No:
		{
			uLang::CUTF8String DependeeText;
			uLang::CUTF8String DependencyText;
			if (!DescribeAccessibilityScope(Context, Accessibility, DependeeText) || !DescribeAccessibilityScope(Context, DependencyAccessibility, DependencyText))
			{
				// TODO: the code of a type that is not handled (IsCodeNotHandled)
				bNotHandled = true;
				return;
			}

			// As Dependee.GetAstNode(): the definition
			ReportGlitch(Glitches, *Self.Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_Inaccessible,
				uLang::CUTF8String("Definition %s is accessible %s, but depends on %s, which is only accessible %s. "
								   "The definition should be no more accessible than its dependencies.",
					GetQualifiedName(Self).AsCString(), DependeeText.AsCString(), GetQualifiedName(*Dependency.Definition.Get()).AsCString(), DependencyText.AsCString()));
			return;
		}

		case EAccessible::Yes:
			break;
		}

		// A definition that the digest of a PublicAPI package has may not depend on one of an InternalAPI package. The
		// built-in definitions are of a PublicAPI package (LegacySemanticProgram.cpp:805).
		const FPackageSettings& DependeePackage = *Self.Scope.Get()->Package.Get()->Settings.Get();
		if (Accessibility.IsVisibleInDigest(/*bEpicInternal =*/false) && DependeePackage.Settings._VerseScope == VerseLegacy::EVerseScope::PublicAPI && !IsBuiltIn(*Dependency.Definition.Get()))
		{
			const TQueryHandle<FDesugaredPackage> DependencyPackage = GetEnclosingScopePackage(Context, Project, *Dependency.Definition.Get());
			if (DependencyPackage.Identity.IsZero())
			{
				// TODO: a module of the program, whose scope has no package: the legacy compiler reads a null package
				bNotHandled = true;
				return;
			}
			if (DependencyPackage.Get()->Settings.Get()->Settings._VerseScope == VerseLegacy::EVerseScope::InternalAPI)
			{
				ReportGlitch(Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_Inaccessible,
					uLang::CUTF8String("Definition %s will be in the digest for package '%s' that has a VerseScope of PublicAPI, "
									   "but is dependent on %s, which is in the package '%s' that has a VerseScope of InternalAPI. "
									   "This will result in digest compile errors if InternalAPI digests are not available.",
						GetQualifiedName(Self).AsCString(), DependeePackage.Name.AsCString(), GetQualifiedName(*Dependency.Definition.Get()).AsCString(),
						DependencyPackage.Get()->Settings.Get()->Name.AsCString()));
				return;
			}
		}

		DetectAvailableMismatch(Dependency);
	}

	// As the functor DetectInaccessibleTypeDependencies visits the type with (LSA:1620-1634)
	void VisitDependency(const FTypeDefinition& TypeDefinition)
	{
		FDependency Dependency;
		Dependency.Definition = TypeDefinition.Declaration;
		Dependency.ClassName = TypeDefinition.ClassName;
		if (Dependency.Definition.Identity.IsZero())
		{
			// The definition a lookup gives of a built-in class
			const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
			const FBuiltInEntry* Entry = Table.Entries.FindByPredicate([&TypeDefinition](const FBuiltInEntry& Listed) { return Listed.Definition == TypeDefinition.BuiltIn; });
			if (Entry == nullptr || Entry->LookupDefinitions.Num() != 1)
			{
				// TODO: a built-in type that no one definition of the table is
				bNotHandled = true;
				return;
			}
			Dependency.Definition = Entry->LookupDefinitions[0];
		}

		if (VisitedDependencies.Contains(Dependency))
		{
			return;
		}
		if (bRunFullAccessibilityCheck)
		{
			DetectInaccessibleDependency(Dependency);
		}
		else
		{
			DetectAvailableMismatch(Dependency);
		}
		VisitedDependencies.Add(Dependency);
	}

	// As VisitAllDefinitionsImpl (LST:5296-5479) with the package of the definition
	void VisitType(const TQueryHandle<FType>& Type)
	{
		if (bNotHandled)
		{
			return;
		}
		if (Type.IsNullOrEmpty())
		{
			// TODO: a type with a part that no query has made
			bNotHandled = true;
			return;
		}
		if (VisitedTypes.Contains(Type))
		{
			return;
		}
		VisitedTypes.Add(Type);

		using VerseLegacy::VerseFN::UploadedAtFNVersion::DetectInaccessibleTypeArguments;
		const TQueryHandle<FType> NormalHandle = GetNormalType(Type);
		if (NormalHandle.IsNullOrEmpty())
		{
			bNotHandled = true;
			return;
		}
		const FType& NormalType = *NormalHandle.Get();
		switch (NormalType.Kind)
		{
		case ETypeKind::Unknown:
		case ETypeKind::False:
		case ETypeKind::True:
		case ETypeKind::Void:
		case ETypeKind::Logic:
		case ETypeKind::Int:
		case ETypeKind::Rational:
		case ETypeKind::Float:
		case ETypeKind::Char8:
		case ETypeKind::Char32:
		case ETypeKind::Path:
		case ETypeKind::Range:
		case ETypeKind::Any:
		case ETypeKind::Comparable:
		case ETypeKind::Object:
		case ETypeKind::Persistable:
			return;

		case ETypeKind::Class:
		{
			const FClassType& Class = static_cast<const FClassType&>(NormalType);
			VisitDependency(Class.Definition);

			// The arguments of an instance. A negative class has no substitutions of its own in the legacy compiler
			// (TParametricNominalType), so its arguments are not visited.
			// The legacy compiler visits the flow types of an argument, which may have what flowed into them from a body: here
			// the arguments as they are written.
			if (Class.bNegative || !DetectInaccessibleTypeArguments(UploadedAtFNVersion))
			{
				return;
			}
			for (const FTypeVariableSubstitution& Substitution : Class.TypeVariableSubstitutions)
			{
				VisitType(Substitution.NegativeType);
				VisitType(Substitution.PositiveType);
			}
			return;
		}

		case ETypeKind::Variable:
		{
			const FTypeVariableType& TypeVariable = static_cast<const FTypeVariableType&>(NormalType);
			if (!DetectInaccessibleTypeArguments(UploadedAtFNVersion) || TypeVariable.NegativeTypeVariable.Identity.IsZero())
			{
				return;
			}
			VisitType(TypeVariable.PositiveType);
			return;
		}

		case ETypeKind::Enumeration:
			VisitDependency(static_cast<const FDefinitionType&>(NormalType).Definition);
			return;

		case ETypeKind::Union:
		{
			// As the Union case (LST:5368-5388): the union, and the arguments of an instance. "A negative union's type
			// arguments live on its positive counterpart."
			const FUnionType& Union = static_cast<const FUnionType&>(NormalType);
			VisitDependency(Union.Definition);
			if ((!Union.bNegative && !IsInstance(Union)) || !DetectInaccessibleTypeArguments(UploadedAtFNVersion))
			{
				return;
			}
			for (const FTypeVariableSubstitution& Substitution : Union.TypeVariableSubstitutions)
			{
				VisitType(Substitution.NegativeType);
				VisitType(Substitution.PositiveType);
			}
			return;
		}

		case ETypeKind::Module:
			// TODO: a module as a type, which no type of a definition is
			bNotHandled = true;
			return;

		case ETypeKind::Array:
			VisitType(static_cast<const FArrayType&>(NormalType).InnerType);
			return;

		case ETypeKind::Generator:
			VisitType(static_cast<const FGeneratorType&>(NormalType).InnerType);
			return;

		case ETypeKind::Map:
		{
			const FMapType& MapType = static_cast<const FMapType&>(NormalType);
			VisitType(MapType.KeyType);
			VisitType(MapType.ValueType);
			return;
		}

		case ETypeKind::Pointer:
		{
			const FPointerType& PointerType = static_cast<const FPointerType&>(NormalType);
			VisitType(PointerType.NegativeValueType);
			VisitType(PointerType.PositiveValueType);
			return;
		}

		case ETypeKind::Reference:
		{
			const FReferenceType& ReferenceType = static_cast<const FReferenceType&>(NormalType);
			VisitType(ReferenceType.NegativeValueType);
			VisitType(ReferenceType.PositiveValueType);
			return;
		}

		case ETypeKind::Option:
			VisitType(static_cast<const FOptionType&>(NormalType).ValueType);
			return;

		case ETypeKind::TypeType:
		{
			// Of a `supertype` the negative type, else the positive one
			const FTypeType& TypeType = static_cast<const FTypeType&>(NormalType);
			const bool bSuperType = !TypeType.PositiveType.IsNullOrEmpty() && TypeType.PositiveType.Get()->Kind == ETypeKind::Any;
			VisitType(bSuperType ? TypeType.NegativeType : TypeType.PositiveType);
			return;
		}

		case ETypeKind::Tuple:
			for (const TQueryHandle<FType>& ElementType : static_cast<const FTupleType&>(NormalType).Elements)
			{
				VisitType(ElementType);
			}
			return;

		case ETypeKind::Function:
		{
			const FFunctionType& FunctionType = static_cast<const FFunctionType&>(NormalType);
			VisitType(FunctionType.ParamsType);
			VisitType(FunctionType.ReturnType);
			if (DetectInaccessibleTypeArguments(UploadedAtFNVersion))
			{
				for (const TQueryHandle<FTypeVariableType>& TypeVariable : FunctionType.TypeVariables)
				{
					VisitType(TypeVariable);
				}
			}
			return;
		}

		case ETypeKind::Named:
			VisitType(static_cast<const FNamedType&>(NormalType).ValueType);
			return;

		case ETypeKind::Alias:
			break;
		}

		// GetNormalType gives no alias
		bNotHandled = true;
	}

	// As DetectAvailableMismatchInAttributes (LSA:1431-1449): what the expression of each attribute names
	void DetectAvailableMismatchInAttributes()
	{
		if (bNotHandled || !bDetectAvailableMismatch)
		{
			return;
		}
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Definition).Get();
		if (Attributes.bNotHandled)
		{
			bNotHandled = true;
			return;
		}

		// Its own set: a dependency of the type is visited again
		TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> Visited;
		const auto Visit = [this, &Visited](const TQueryHandle<FDefinition>& Dependency)
		{
			if (Dependency.Identity.IsZero())
			{
				bNotHandled = true;
			}
			else if (!Visited.Contains(Dependency))
			{
				Visited.Add(Dependency);
				DetectAvailableMismatch(FDependency{Dependency});
			}
		};

		for (const FDefinitionAttribute& Attribute : Attributes.Attributes)
		{
			if (Attribute.bNotHandled)
			{
				// A call, `@f(..)`: what its expression names once it is analyzed
				const VerseInc::CExpressionBase* Expression = SAstNodeRef{Self.Node.Member, Attribute.Node}.Get();
				const FAttributeWithArguments* Call = Expression != nullptr && Expression->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation
					? Context.Execute(DefinitionAttributeGlitchesQuery, Project, Definition).Get()->WithArguments.FindByPredicate(
						[&Attribute](const FAttributeWithArguments& Candidate) { return Candidate.Node.Hash == Attribute.Node.Hash; })
					: nullptr;
				TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> Named;
				if (Call == nullptr || Call->Arguments.Get()->Kind != EAttributeArgumentsKind::Analyzed
					|| !ListNamedDefinitions(Call->Arguments.Get()->Expression, Call->Arguments.Get()->Expression.Root, Named))
				{
					// TODO: an attribute whose class is not handled (DefinitionAttributesQuery), and a call that is not analyzed
					bNotHandled = true;
					return;
				}
				for (const TQueryHandle<FDefinition>& Dependency : Named)
				{
					Visit(Dependency);
				}
				if (bNotHandled)
				{
					return;
				}
				continue;
			}

			if (Attribute.bName)
			{
				// The definition the name means: a class, or a type alias of one
				Visit(Attribute.Resolved.Kind == EResolvedKind::Definition && !Attribute.Resolved.Definition.Identity.IsZero() ? Attribute.Resolved.Definition : Attribute.Class);
			}
			else if (Attribute.bScoped)
			{
				// A module it names by its name is a dependency, one it names by a path is none
				// TODO: read which of its modules a name names from DefinitionAttributesQuery once it says so
				const VerseInc::CExpressionBase* Expression = SAstNodeRef{Self.Node.Member, Attribute.Node}.Get();
				if (Expression == nullptr || Expression->GetNodeType() != VerseInc::EAstNodeType::MacroCall || static_cast<const VerseInc::CExprMacroCall&>(*Expression).Clauses().Num() != 1)
				{
					bNotHandled = true;
					return;
				}
				int32 NumNames = 0;
				int32 NumPaths = 0;
				for (const uLang::TSRef<VerseInc::CExpressionBase>& ModuleReference : static_cast<const VerseInc::CExprMacroCall&>(*Expression).Clauses()[0].Exprs())
				{
					if (ModuleReference->GetNodeType() == VerseInc::EAstNodeType::Literal_Path)
					{
						++NumPaths;
						continue;
					}
					const bool bName = ModuleReference->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
						&& !static_cast<const VerseInc::CExprIdentifierUnresolved&>(*ModuleReference).Context()
						&& !static_cast<const VerseInc::CExprIdentifierUnresolved&>(*ModuleReference).Qualifier();
					if (!bName)
					{
						// TODO: a module named with a qualifier or as a member of a module: the identifiers the legacy
						// compiler makes of it
						bNotHandled = true;
						return;
					}
					++NumNames;
				}
				if (NumNames == 0)
				{
					continue;
				}
				if (NumPaths > 0 || Attribute.Scopes.Num() != NumNames || Attribute.UnresolvedScopePaths.Num() > 0)
				{
					// TODO: which of its modules are named by a name, where some are named by a path or twice
					bNotHandled = true;
					return;
				}
				for (const TQueryHandle<FModuleParts>& Module : Attribute.Scopes)
				{
					Visit(Context.Execute(ModuleDefinitionQuery, Module.Get()->Project, Module.Get()->Root, Module.Get()->Path));
				}
			}

			// Else `available{..}`: the built-in class and its field, which have no version

			if (bNotHandled)
			{
				return;
			}
		}
	}

	// As the start of DetectInaccessibleTypeDependencies (LSA:1606-1618). False where nothing is checked.
	bool BeginTypeDependencies()
	{
		const FDefinitionAccessLevel& Level = *Context.Execute(DefinitionAccessLevelQuery, Project, Definition).Get();
		if (Level.Kind == EDefinitionAccessLevelKind::NotHandled)
		{
			bNotHandled = true;
			return false;
		}
		if (Level.Level == EAccessLevel::Public || Level.Level == EAccessLevel::Protected)
		{
			if (!GetAccessibilityScope(Context, Project, Definition, Accessibility))
			{
				bNotHandled = true;
				return false;
			}
			bRunFullAccessibilityCheck = Accessibility.IsVisibleInDigest(/*bEpicInternal =*/true);
		}
		bDetectAvailableMismatch = ShouldDetectAvailableMismatch();
		return bRunFullAccessibilityCheck || bDetectAvailableMismatch;
	}

	// As DetectInaccessibleTypeDependencies (LSA:1606-1637) of the type once it is known
	void DetectInaccessibleTypeDependencies(const TQueryHandle<FType>& Type)
	{
		VisitType(Type);
		DetectAvailableMismatchInAttributes();
	}

	// As the task of AnalyzeDataDefinition (LSA:22399-22424)
	void CheckDataDefinition()
	{
		GlitchNode = Self.Node.Get();
		const bool bTypeDependencies = BeginTypeDependencies();
		if (bNotHandled)
		{
			return;
		}
		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
		const bool bFunction = !Type.ValueDomain.IsNullOrEmpty() && Type.ValueDomain.Get()->Kind == ETypeExpressionKind::IsFunction;
		if (Type.Kind != EDataDefinitionTypeKind::HasType)
		{
			// TODO: a type that is not handled
			bNotHandled = bTypeDependencies || bFunction;
			return;
		}
		if (bTypeDependencies)
		{
			DetectInaccessibleTypeDependencies(Type.PositiveType);
		}
		if (bFunction && !bNotHandled)
		{
			DetectInaccessibleValueDomain(*Type.ValueDomain.Get());
		}
	}

	// As VisitAllDefinitions of a value domain that is a function (LSA:22405-22423): what the expression names is checked
	// whatever the level of the definition is
	void DetectInaccessibleValueDomain(const FTypeExpression& Function)
	{
		const VerseInc::CExpressionBase* ValueDomain = static_cast<const VerseInc::CExprDefinition&>(*Self.Node.Get()).ValueDomain().Get();
		const VerseInc::CExprIdentifierUnresolved* Identifier = ValueDomain != nullptr && ValueDomain->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
			? static_cast<const VerseInc::CExprIdentifierUnresolved*>(ValueDomain) : nullptr;
		if (Identifier == nullptr || Function.Definition.Identity.IsZero())
		{
			bNotHandled = true;
			return;
		}

		// The function, then what is on the left of its dot. The qualifier of a name is the expression as it is written
		// (TakeQualifier, LSA:14686), which names no definition.
		TArray<FDependency, TInlineAllocator<4>> Dependencies;
		Dependencies.AddDefaulted_GetRef().Definition = Function.Definition;
		if (Identifier->Context() && IsVariantOfPlainUnion(*Function.Definition.Get()))
		{
			// A variant is as accessible as its union, which is named with it
			const VerseInc::CExpressionBase& UnionName = *Identifier->Context();
			if (Identifier->Qualifier() || UnionName.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				// TODO: any other context, and a variant with a qualifier
				bNotHandled = true;
				return;
			}
			const VerseInc::CExprIdentifierUnresolved& UnionIdentifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(UnionName);
			Dependencies[0].Definition = Function.Definition.Get()->Scope.Get()->Type;
			if (UnionIdentifier.Context() || UnionIdentifier.Qualifier() || Dependencies[0].Definition.Get()->Name.ToStringView() != UnionIdentifier._Symbol.GetText())
			{
				// TODO: a union named by its path or by a type alias, which are dependencies too
				bNotHandled = true;
				return;
			}
		}
		else
		{
			// The modules a function of a module is named in, `M.F` and `M.N.F`: each an identifier of the analyzed context
			for (const VerseInc::CExpressionBase* Step = Identifier->Context().Get(); Step != nullptr;)
			{
				if (Step->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
				{
					// TODO: a context that is no name
					bNotHandled = true;
					return;
				}
				const VerseInc::CExprIdentifierUnresolved& ModuleName = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Step);
				const FIdentifierLookup Lookup = LookupIdentifier(Context, Self.Scope, ModuleName);
				if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition || !IsModule(*Lookup.Resolved.Definition.Get()))
				{
					// TODO: a context that is no module: a module alias, data
					bNotHandled = true;
					return;
				}
				Dependencies.AddDefaulted_GetRef().Definition = Lookup.Resolved.Definition;
				Step = ModuleName.Context().Get();
			}
		}

		for (const FDependency& Dependency : Dependencies)
		{
			if (VisitedDependencies.Contains(Dependency))
			{
				continue;
			}
			if (!bRunFullAccessibilityCheck && !GetAccessibilityScope(Context, Project, Definition, Accessibility))
			{
				bNotHandled = true;
				return;
			}
			DetectInaccessibleDependency(Dependency);
			if (bNotHandled)
			{
				return;
			}
			VisitedDependencies.Add(Dependency);
		}
	}

	// As the task of AnalyzeFunctionDefinition (LSA:10284-10300)
	void CheckFunction()
	{
		// As Function->GetDefineeAst()
		const VerseInc::CExpressionBase* Node = Self.Node.Get();
		GlitchNode = Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition ? static_cast<const VerseInc::CExprDefinition&>(*Node).Element().Get() : nullptr;
		if (GlitchNode == nullptr)
		{
			bNotHandled = true;
			return;
		}
		if (!BeginTypeDependencies())
		{
			return;
		}
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Definition).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			// TODO: a signature that is not handled, as of a function with no return type
			bNotHandled = true;
			return;
		}
		DetectInaccessibleTypeDependencies(Signature.PositiveType);
	}

	// As the task of AnalyzeTypeAlias (LSA:22739-22745)
	void CheckTypeAlias()
	{
		GlitchNode = Self.Node.Get();
		if (!BeginTypeDependencies())
		{
			return;
		}
		const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Project, Definition).Get();
		if (Declared.Kind != ETypeExpressionKind::IsType)
		{
			bNotHandled = true;
			return;
		}

		// As TypeAlias->GetTypeType(), the type of the alias types: the positive one is visited, which is an alias and so
		// not `any` itself
		DetectInaccessibleTypeDependencies(Declared.PositiveType);
	}

	// As the task of AnalyzeClass of a class or an interface (LSA:6366-6371). Its DetectAvailableAbstractFunctions is
	// ClassMembersValidationQuery's, and its DetectAvailableOverrides OverrideValidationQuery's, of each member.
	void CheckClass(const VerseInc::CExprMacroCall& MacroCall)
	{
		GlitchNode = &MacroCall;
		bDetectAvailableMismatch = ShouldDetectAvailableMismatch();
		DetectAvailableMismatchInAttributes();
	}

	void Check()
	{
		if (Self.Site == EDefinitionSite::Member)
		{
			EDefinitionKind DefinitionKind = EDefinitionKind::Data;
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (Self.Kind == EDeclarationKind::Data)
			{
				CheckDataDefinition();
			}
			else if (Self.Kind == EDeclarationKind::Function)
			{
				// The class of a parametric type has no attribute but `native` and `predicts_compatible` (MovedAttributes),
				// built-in classes with no version: nothing is reported of it
				CheckFunction();
			}
			else if ((Self.Kind == EDeclarationKind::TypeUnlessDefined || Self.Kind == EDeclarationKind::TypeIfGenerators)
				&& GetAliasedExpression(Context, Self) == nullptr)
			{
				// TODO: a `castable_subtype` family or `generator` call that is data or an error (AnalyzeDefinition,
				// LSA:21318-21334)
				bNotHandled = true;
			}
			else if (GetDefinitionKind(Context, Self, DefinitionKind) && DefinitionKind == EDefinitionKind::TypeAlias)
			{
				CheckTypeAlias();
			}
			else if (const VerseInc::CExprMacroCall* MacroCall = GetClassMacroCall(Context, Self, ClassKind))
			{
				if (ClassKind != EClassDefinitionKind::Struct)
				{
					CheckClass(*MacroCall);
				}
			}

			// Nothing is checked of an enumeration, a union, a module, an import or a scoped level
		}
		else if (Self.Site == EDefinitionSite::ClassMember && (Self.Kind == EDeclarationKind::Data || Self.Kind == EDeclarationKind::Function))
		{
			// A member the legacy compiler makes, as TypeMembersQuery lists it
			const FTypeMember* Member = Context.Execute(TypeMemberQuery, Self.Scope.Get()->Type, Self.Name).Get()->Members.FindByPredicate([this](const FTypeMember& Listed)
			{
				return Listed.Definition == Definition;
			});
			if (Member == nullptr || Member->bNotHandled)
			{
				bNotHandled = true;
			}
			else if (!IsAccessibilityRootLinked(Context, Project, Definition))
			{
				// TODO: the level of a member whose first definition by its candidates, whose level DefinitionAccessLevelQuery
				// gives it, is not the one by its links, whose level the legacy compiler gives it (LinkOverrides,
				// LSA:2204-2534): one that overrides by its candidate and has no link, and a method linked with no `override`
				bNotHandled = true;
			}
			else if (Self.Kind == EDeclarationKind::Data)
			{
				CheckDataDefinition();
			}
			else
			{
				CheckFunction();
			}
		}

		// Nothing is checked of a parameter, a type variable, an enumerator or a variant of a union
	}
};
} // namespace

void DefinitionDependenciesQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Self = *Definition.Get();
	check(IsSourceMember(Self));

	FDefinitionValidation Result;
	FGlitchList Glitches;
	FDefinitionDependencies Dependencies{Context, Project, Definition, Self, Glitches};
	Dependencies.UploadedAtFNVersion = GetUploadedAtFNVersion(*Self.Scope.Get());
	Dependencies.Check();

	Result.bNotHandled = Dependencies.bNotHandled;
	if (Result.bNotHandled)
	{
		Glitches.Glitches.Empty();
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
