// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/PersistableValidationQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// TODO: ValidatePersistableUnionVariantTypes (LSA:5870-5890, 7288-7295), and "`persistable` parametric unions are not
// supported." (LSA:7272-7277): no query makes a union or its variants

// 1 - initial version
// 2 - a class may have a super class that is persistable and of its package (3665, 3708), and then no data member of a
//     name a class up the super class chain has unless it overrides one (3707); a class need not be `final`
static constexpr uint32 GPersistableValidationQueryVersion = 2;

static void RegisterPersistableValidationQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&PersistableValidationQuery, "PersistableValidationQuery")
		.AddVersion(GPersistableValidationQueryVersion);
	AddTypeDeclarationWords(Registration);
	AddTypeRelations(Registration);
}
static const FQueryRegistrar GPersistableValidationQueriesRegistrar(&RegisterPersistableValidationQueries);

namespace
{
// The checks of one persistable class or struct, part by part
struct FPersistableCheck
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const FBuiltInTable& Table;

	// As Class and DefinitionAst of AnalyzeClass
	const TQueryHandle<FDefinition>& Class;
	const VerseInc::CExprMacroCall& MacroCall;
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;

	// As _Context._Package->_UploadedAtFNVersion
	uint32 UploadedAtFNVersion = 0;

	// Of the parts that were made
	FGlitchList Glitches;

	// A part was not made
	bool bNotHandled = false;

	// As Class.AsNameCString(). Empty where the signature of a parametric type is not handled.
	uLang::CUTF8String ClassName;

	void Report(const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message = uLang::CUTF8String())
	{
		ReportGlitch(Glitches, Node, Id, MoveTemp(Message));
	}

	// As the parent scope of the class is a function: the class of a parametric type
	bool IsParametric() const
	{
		return Class.Get()->Kind == EDeclarationKind::Function;
	}

	// The first class up the super class chain from SuperClass that has a data member of the name Name, null with none.
	// False where the chain is not known up to it.
	bool FindAncestorWithDataMember(const TQueryHandle<FDefinition>& SuperClass, const uLang::CUTF8String& Name, TQueryHandle<FDefinition>& OutAncestor)
	{
		for (TQueryHandle<FDefinition> Ancestor = SuperClass; !Ancestor.Identity.IsZero();)
		{
			if (IsBuiltIn(*Ancestor.Get()))
			{
				// TODO: the data members of a built-in class
				return false;
			}

			// A definition in the default value of a data member is a data member of the class for a package of an upload
			// version before ScopeDefinitionsToDefaultInitializers, and no query lists it
			const bool bValueMembers = !VerseLegacy::VerseFN::UploadedAtFNVersion::ScopeDefinitionsToDefaultInitializers(GetUploadedAtFNVersion(*Ancestor.Get()->Scope.Get()));
			const FTypeMembers& Members = bValueMembers ? *Context.Execute(TypeMembersQuery, Ancestor).Get() : *Context.Execute(TypeMemberQuery, Ancestor, Name).Get();
			for (const FTypeMember& Member : Members.Members)
			{
				if (Member.bNotHandled)
				{
					// TODO: a member TypeMembersQuery does not handle
					return false;
				}
				if (Member.Definition.Get()->Kind != EDeclarationKind::Data)
				{
					continue;
				}
				if (HasMemberDefinitionInValue(*Member.Definition.Get()))
				{
					return false;
				}
				if (Member.Name == Name)
				{
					OutAncestor = Ancestor;
					return true;
				}
			}

			const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Ancestor).Get();
			if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
			{
				return false;
			}
			Ancestor = SuperTypes.SuperClass.Definition;
		}
		return true;
	}

	// As ValidatePersistableClassFieldNames (LSA:6066-6102): a data member that overrides none has no name that a data
	// member of a class up the super class chain has
	void ValidateFieldNames(const TQueryHandle<FDefinition>& SuperClass)
	{
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Class).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				// TODO: a member TypeMembersQuery does not handle
				bNotHandled = true;
				continue;
			}
			if (Member.Definition.Get()->Kind != EDeclarationKind::Data)
			{
				continue;
			}

			TQueryHandle<FDefinition> CollidingAncestor;
			if (!FindAncestorWithDataMember(SuperClass, Member.Name, CollidingAncestor))
			{
				bNotHandled = true;
				continue;
			}
			if (CollidingAncestor.Identity.IsZero())
			{
				continue;
			}

			TQueryHandle<FDefinition> Overridden;
			uLang::CUTF8String AncestorName;
			switch (GetOverriddenDefinition(Context, Project, Member.Definition, Overridden))
			{
			case EOverrideLinkKind::Overrides:
				break;
			case EOverrideLinkKind::None:
				if (!GetClassName(Context, Project, CollidingAncestor, AncestorName))
				{
					bNotHandled = true;
					break;
				}
				Report(*Member.Definition.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_PersistableClassFieldNameCollision,
					uLang::CUTF8String(
						"Data member `%s` of `persistable` class `%s` has the same name as a data member of its superclass `%s`. "
						"Fields of `persistable` classes are saved by name, so names must be unique across the inheritance chain.",
						Member.Name.AsCString(), ClassName.AsCString(), AncestorName.AsCString()));
				break;
			case EOverrideLinkKind::NotHandled:
			default:
				// TODO: a link that is not handled (OverrideLinksQuery)
				bNotHandled = true;
				break;
			}
		}
	}

	// As the super class of ValidatePersistableClass (LSA:6013-6039): it is persistable and of the package of the class
	void ValidateSuperClass(const TQueryHandle<FDefinition>& SuperClass)
	{
		uLang::CUTF8String SuperClassName;
		const ESpecifier SuperPersistable = Context.Execute(ClassSpecifiersQuery, Project, SuperClass).Get()->Persistable;
		if (SuperPersistable == ESpecifier::NotHandled || !GetSuperClassName(Context, Project, SuperClass, SuperClassName))
		{
			// TODO: an attribute of the super class's macro that is not handled (DefinitionAttributesQuery) may be `persistable`
			bNotHandled = true;
			return;
		}
		if (SuperPersistable == ESpecifier::No)
		{
			Report(MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_PersistableClassMustNotInherit,
				uLang::CUTF8String("Superclass `%s` of `persistable` class `%s` must be `persistable`.", SuperClassName.AsCString(), ClassName.AsCString()));
			return;
		}

		// As CClass::GetPackage of the two
		if (SuperClass.Get()->Scope.Get()->Package != Class.Get()->Scope.Get()->Package)
		{
			Report(MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_PersistableClassSuperclassInOtherPackage,
				uLang::CUTF8String("Superclass `%s` of `persistable` class `%s` must be in the same package.", SuperClassName.AsCString(), ClassName.AsCString()));
		}
		ValidateFieldNames(SuperClass);
	}

	// As the super class and the super interfaces of ValidatePersistableClass (LSA:6013-6048)
	void ValidateSuperTypes()
	{
		// TODO: a class that inherits from itself, whose super types the legacy compiler drops where it validates that class
		// first of its ring (LSA:6351-6363). A class above one keeps its own, and so does one above a super type list that
		// is not handled unless it inherits from itself through it: the closure does not tell the two apart.
		const FInheritanceClosure& Closure = *Context.Execute(InheritanceClosureQuery, Project, Class).Get();
		const bool bClosureNotKnown = Closure.bCyclic || Closure.bNotHandled;

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Class).Get();
		if (bClosureNotKnown || SuperTypes.Kind == ESuperTypesKind::NotHandled || ClassName.IsEmpty())
		{
			// TODO: a super type list that is not handled (SuperTypesQuery), and the name of a parametric type whose signature
			// is not handled (FunctionSignatureQuery)
			bNotHandled = true;
			return;
		}

		if (!SuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			ValidateSuperClass(SuperTypes.SuperClass.Definition);
		}
		if (VerseLegacy::VerseFN::UploadedAtFNVersion::PersistableClassesMustNotImplementInterfaces(UploadedAtFNVersion) && !SuperTypes.SuperInterfaces.IsEmpty())
		{
			Report(MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_PersistableClassMustNotInherit,
				uLang::CUTF8String("`persistable` class `%s` must not implement any interfaces.", ClassName.AsCString()));
		}
	}

	// As ValidatePersistableClass (LSA:6011-6062)
	void ValidatePersistableClass()
	{
		ValidateSuperTypes();

		if (IsParametric())
		{
			Report(MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`persistable` parametric classes are not supported.");
		}

		switch (HasAttributeClass(GetEffectAttributes(Context, Project, Class), Table.UniqueClass))
		{
		case ESpecifier::Yes:
			Report(MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_PersistableClassMustNotBeUnique);
			break;
		case ESpecifier::No:
			break;
		case ESpecifier::NotHandled:
			bNotHandled = true;
			break;
		}
	}

	// As ValidatePersistableDataMemberType (LSA:5843-5860)
	// TODO: MarkPersistenceCompatConstraint, of the member, the class and its module: compat constraints
	void ValidatePersistableDataMemberType(const TQueryHandle<FDefinition>& DataMember)
	{
		const FDataDefinitionType& DataType = *Context.Execute(DataDefinitionTypeQuery, Project, DataMember).Get();
		if (DataType.Kind != EDataDefinitionTypeKind::HasType || ClassName.IsEmpty())
		{
			// TODO: a data member whose type is not handled (DataDefinitionTypeQuery)
			bNotHandled = true;
			return;
		}

		FTypeRelationContext Relation{Context, Project, UploadedAtFNVersion};
		switch (Constrain(Relation, DataType.PositiveType, Context.Execute(GlobalTypeQuery, ETypeKind::Persistable)))
		{
		case ESubtype::Yes:
			break;
		case ESubtype::No:
			Report(*DataMember.Get()->Node.Get(), VerseLegacy::EDiagnostic::ErrSemantic_PersistableClassDataMemberNotPersistable,
				uLang::CUTF8String(
					"Data member `%s` of `persistable` %s `%s` must be `persistable`.  "
					"`persistable` types include primitive types; array, map, and option types "
					"made up of `persistable` types; `class`es defined as `class<persistable>`; "
					"and `struct`s defined as `struct<persistable>`.",
					DataMember.Get()->Name.AsCString(), ClassKind == EClassDefinitionKind::Struct ? "struct" : "class", ClassName.AsCString()));
			break;
		case ESubtype::NotHandled:
		default:
			// TODO: a relation to the persistable type that is not handled (TypeRelations.h), as of a union
			bNotHandled = true;
			break;
		}
	}

	// As ValidatePersistableClassDataMemberTypes (LSA:5862-5868) and the loop of a struct (LSA:6838-6855)
	void ValidatePersistableDataMemberTypes()
	{
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Class).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				// TODO: a member TypeMembersQuery does not handle
				bNotHandled = true;
				continue;
			}
			if (Member.Definition.Get()->Kind != EDeclarationKind::Data)
			{
				continue;
			}

			if (HasMemberDefinitionInValue(*Member.Definition.Get()))
			{
				// TODO: a definition in the default value of a data member is a member of the class for a package of this
				// upload version (LSA:21950), which TypeMembersQuery does not list. The legacy compiler makes that member after
				// this check, which so never sees it.
				bNotHandled = true;
			}
			ValidatePersistableDataMemberType(Member.Definition);
		}
	}

	void Check()
	{
		GetClassName(Context, Project, Class, ClassName);
		if (ClassKind == EClassDefinitionKind::Struct)
		{
			if (IsParametric())
			{
				Report(MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`persistable` parametric structs are not supported.");
			}
		}
		else
		{
			ValidatePersistableClass();
		}
		ValidatePersistableDataMemberTypes();
	}
};
} // namespace

void PersistableValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class)
{
	const FDefinition& Declaration = *Class.Get();
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	const VerseInc::CExprMacroCall* MacroCall = GetClassMacroCall(Context, Declaration, ClassKind);
	check(MacroCall != nullptr);

	// As CClass::IsPersistable: no interface is
	FDefinitionValidation Result;
	const FClassSpecifiers& Specifiers = *Context.Execute(ClassSpecifiersQuery, Project, Class).Get();
	if (Specifiers.Persistable != ESpecifier::Yes)
	{
		// TODO: an attribute of the macro that is not handled (DefinitionAttributesQuery) may be `persistable`
		Result.bNotHandled = Specifiers.Persistable == ESpecifier::NotHandled;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	FPersistableCheck Check{Context, Project, *Context.Execute(BuiltInTableQuery).Get(), Class, *MacroCall, ClassKind, GetUploadedAtFNVersion(*Declaration.Scope.Get())};
	Check.Check();

	// The glitches are of the parts that were made, also where another part is not handled
	Result.bNotHandled = Check.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Check.Glitches));
}
