// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelAttribute.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "VerseCodeModelResult.h"

#include "VerseCodeModelMember.generated.h"

#define UE_API VERSECODEMODEL_API

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

class FVerseCodeModelClass;
class FVerseCodeModelValue;

UENUM(BlueprintType)
enum class EVerseCodeModelMemberOrigin : uint8
{
	/** Only the class it was extracted from declares it. */
	Declared,
	/** The class declares it and an ancestor does too. */
	Override
};

/** A specifier on a member's name, `X<public><final>`, besides its access level. `override` is the member's origin, not one of these. */
UENUM(BlueprintType)
enum class EVerseCodeModelMemberSpecifier : uint8
{
	/** Cannot be overridden. */
	Final,
	/** Not a specifier. */
	Count UMETA(Hidden)
};

UE_API const TCHAR* LexToString(EVerseCodeModelMemberSpecifier Specifier);

/**
 * What a save has to do to a declaration the model holds: a class's own, one entry of its super list, one of its
 * members, or one of its block clauses. Separate from whether the model has the thing at all, which is answered by its presence.
 */
enum class EVerseCodeModelWriteIntent : uint8
{
	/** The source declares it and keeps declaring it; an edit patches the declaration in place. */
	Keep,
	/** The source does not declare it, so the declaration is itself the write. */
	Insert,
	/** The source declares it and should not, so the declaration comes out. */
	Remove,
	/**
	 * The source declares it and the declaration is rewritten whole, in its place. Members and block clauses only: a
	 * field's for a new type, which its value's literal cannot carry, a function's and a block clause's from the text
	 * it holds.
	 */
	Rewrite
};

/** A field or a function of a class or of a module. Its parent node is the scope whose member list holds it; null once taken out. */
class FVerseCodeModelMember : public FVerseCodeModelNode
{
public:
	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind)
	{
		return InTestedKind == EVerseCodeModelNodeKind::Field || InTestedKind == EVerseCodeModelNodeKind::Function;
	}

	UE_API virtual ~FVerseCodeModelMember();

	UE_NONCOPYABLE(FVerseCodeModelMember)

	UE_API FName GetName() const;

	UE_API const UE::Core::FVersePath& GetVersePath() const;

	/**
	 * The path of the declaration the last build compiled: the class's path and the name the source spells, which a
	 * rename leaves behind until a save and build. Empty for a declaration no build has seen.
	 */
	UE_API UE::Core::FVersePath GetSourceVersePath() const;

	/** Whether InVersePath is this member's own path or its source path. */
	UE_API bool IsAtVersePath(const UE::Core::FVersePath& InVersePath) const;

	UE_API EVerseCodeModelMemberOrigin GetOrigin() const;

	UE_API const FVerseCodeModelAccess& GetAccess() const;

	/**
	 * Whether SetAccess would take NewAccess: refused when the member does not declare its own level here, for a level
	 * its scope cannot state (FVerseCodeModelScope::CanStateAccessLevel), epic_internal anywhere but in a generated class,
	 * for any level but public on a member of a struct, and for private and protected on a member of a module, which the
	 * compiler refuses.
	 */
	UE_API FVerseCodeModelResult CanSetAccess(const FVerseCodeModelAccessSpecifier& NewAccess) const;

	/** Gives the member NewAccess. False, with the reason logged, unless CanSetAccess. */
	UE_API bool SetAccess(const FVerseCodeModelAccessSpecifier& NewAccess);

	/**
	 * Whether the member declares a level of its own that SetAccess may replace: not an inherited member or an override,
	 * not a removed declaration, and not one stating a level its scope cannot state, which is kept as the source has it.
	 */
	UE_API bool IsAccessEditable() const;

	UE_API const UE::Core::FVersePath& GetOverriddenVersePath() const;

	UE_API virtual bool IsOverrideOf(const FVerseCodeModelMember& Overridden) const;

	const TArray<FVerseCodeModelAttribute>& GetAttributes() const { return AttributeList.Attributes; }

	/**
	 * Whether AddAttribute would put the attribute class at AttributeClassVersePath on this member: the member takes
	 * attributes here, holds none of that class, and the class is one a data member or a function may carry and the
	 * member's class may read. See FVerseCodeModelValidation::CanApplyMemberAttribute.
	 */
	UE_API FVerseCodeModelResult CanAddAttribute(const UE::Core::FVersePath& AttributeClassVersePath) const;

	/**
	 * Writes `@name` or `@name("argument")` before the declaration, or with no argument puts back the one the source writes
	 * under that name, in the form and with the arguments it has there. Refused on an override, on a removed declaration,
	 * and on a function the source already declares, whose attributes a save does not write.
	 * Unlike the overload below, it does not check the attribute against the program: AttributeVersePath may name a
	 * constructor, whose class the model does not know until a build reads it back.
	 */
	UE_API FVerseCodeModelResult AddAttribute(UE::Core::FVersePath AttributeVersePath, TOptional<FString> Argument = TOptional<FString>());

	/**
	 * Writes `@name{...}` before the declaration, from a copy of Arguments: the members it holds that differ from their
	 * declared defaults. Refused unless CanAddAttribute, for one the source already writes (put it back with the overload
	 * above and edit its arguments), and for arguments that are not an archetype of the attribute class.
	 *
	 * @param Arguments	As FVerseCodeModel::MakeValueForClass makes one for the attribute class, then edited. Copied, not
	 *					kept: edit the attribute's afterwards through GetMutableAttributeValue.
	 * @return			The member's copy, to edit further; invalid when refused.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelValue> AddAttribute(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedRef<const FVerseCodeModelValue>& Arguments);

	/**
	 * Whether AddAttributeArguments would turn the member's bare `@name` of that class into `@name{...}`: refused where
	 * RemoveAttribute is, for an attribute of that class the member does not have, one that already has arguments (edit those
	 * through GetMutableAttributeValue), one written `@name("text")`, and arguments that are not an archetype of the class.
	 * To give the member an attribute of another class, remove the one it has and add the other.
	 */
	UE_API FVerseCodeModelResult CanAddAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedRef<const FVerseCodeModelValue>& Arguments) const;

	/**
	 * Gives the bare attribute a copy of Arguments, written `@name{...}` on save. Refused where CanAddAttributeArguments is.
	 *
	 * @return The member's copy, to edit further; invalid when refused.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelValue> AddAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedRef<const FVerseCodeModelValue>& Arguments);

	/**
	 * Whether RemoveAttributeArguments would turn the member's `@name{...}` of that class into a bare `@name`: refused where
	 * RemoveAttribute is, for an attribute of that class the member does not have, and one with no `{...}` to take off, which
	 * includes `@name("text")`.
	 */
	UE_API FVerseCodeModelResult CanRemoveAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath) const;

	/** Takes the attribute's `{...}` off, leaving it bare. Refused where CanRemoveAttributeArguments is. */
	UE_API FVerseCodeModelResult RemoveAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath);

	/**
	 * Takes out every attribute AttributeVersePath names, by its constructor or by its class. Refused where AddAttribute is,
	 * when the declaration has none, and for an attribute the source writes whose class the model does not know.
	 */
	UE_API FVerseCodeModelResult RemoveAttribute(const UE::Core::FVersePath& AttributeVersePath);

	/**
	 * The arguments of the member's `@name{...}` of that class, to edit as any value: see FVerseCodeModelAttribute::Value.
	 * Null for the other forms, for an attribute the member does not have, and where RemoveAttribute is refused: the
	 * attributes of an existing function are read, not written back.
	 */
	UE_API TWeakPtr<FVerseCodeModelValue> GetMutableAttributeValue(const UE::Core::FVersePath& AttributeClassVersePath);

	const TArray<EVerseCodeModelMemberSpecifier>& GetSpecifiers() const { return Specifiers; }

	bool HasSpecifier(EVerseCodeModelMemberSpecifier Specifier) const { return Specifiers.Contains(Specifier); }

	bool IsFinal() const { return HasSpecifier(EVerseCodeModelMemberSpecifier::Final); }

	/**
	 * Whether AddSpecifier would put Specifier on the name: refused for a removed declaration, for final on a member of a module,
	 * which the compiler refuses, or on a member a subclass overrides, and by the rules of the member's kind. A specifier the
	 * member has is accepted.
	 */
	UE_API FVerseCodeModelResult CanAddSpecifier(EVerseCodeModelMemberSpecifier Specifier) const;

	/** Puts a specifier on the name. Refused unless CanAddSpecifier; adding one the member has is accepted and changes nothing. */
	UE_API FVerseCodeModelResult AddSpecifier(EVerseCodeModelMemberSpecifier Specifier);

	/** Whether RemoveSpecifier would take Specifier off: refused for a removed declaration, one without it, and by the rules of the member's kind. */
	UE_API FVerseCodeModelResult CanRemoveSpecifier(EVerseCodeModelMemberSpecifier Specifier) const;

	/** Takes a specifier off the name. Refused unless CanRemoveSpecifier. */
	UE_API FVerseCodeModelResult RemoveSpecifier(EVerseCodeModelMemberSpecifier Specifier);

	bool IsDeclarationRemoved() const { return WriteIntent == EVerseCodeModelWriteIntent::Remove; }

	bool IsOverridePending() const { return Origin == EVerseCodeModelMemberOrigin::Override && WriteIntent == EVerseCodeModelWriteIntent::Insert; }

protected:
	UE_API FVerseCodeModelMember(FName InName, UE::Core::FVersePath InVersePath);

	bool IsDeclarationAdded() const { return WriteIntent == EVerseCodeModelWriteIntent::Insert; }

	/** Back to what the build declares: InName is the compiled name, which becomes the source name too. */
	UE_API void ResetMember(FName InName, UE::Core::FVersePath InVersePath);

	UE_API bool AreAttributesEditable() const;

	/** Whether a save has attributes to take out of the source or to put in. */
	UE_API bool AreAttributesChanged() const;

	/** What the member's kind adds to CanAddSpecifier (bAdd) and CanRemoveSpecifier, past their shared checks. */
	virtual FVerseCodeModelResult CanChangeSpecifier(EVerseCodeModelMemberSpecifier Specifier, bool bAdd) const { return FVerseCodeModelResult::Ok(); }

	/** Puts Specifier on or takes it off once the checks pass; by default the held list alone, which a save patches the source towards. */
	UE_API virtual FVerseCodeModelResult ApplySpecifier(EVerseCodeModelMemberSpecifier Specifier, bool bAdd);

	/** A declaration that overrides this member, and the class that makes it. */
	struct FImplementorOverride
	{
		const FVerseCodeModelClass* Class = nullptr;
		const FVerseCodeModelMember* Member = nullptr;
	};

	/**
	 * The classes below this member's, and the overrides of it they declare. An override flagged to go is not listed,
	 * but the overrides of it are: until the save they still point at it.
	 */
	UE_API void GatherImplementorOverrides(TArray<TSharedPtr<FVerseCodeModelClass>>& OutImplementors, TArray<FImplementorOverride>& OutOverrides) const;

	/** The member of Class that may override this one: of its kind and name, and for a function of its signature too. */
	virtual TSharedPtr<const FVerseCodeModelMember> FindCounterpartIn(FVerseCodeModelClass& Class) const = 0;

	FName Name;

	FName SourceName;

	UE::Core::FVersePath VersePath;

	EVerseCodeModelWriteIntent WriteIntent = EVerseCodeModelWriteIntent::Keep;

	EVerseCodeModelMemberOrigin Origin = EVerseCodeModelMemberOrigin::Declared;

	/** As the scope declaring the member answers; for a member no scope holds, as FVerseCodeModelAccess::CanRewrite does. */
	UE_API bool CanStateAccessLevel(EVerseCodeModelAccess Level) const;

	FVerseCodeModelAccess Access;

	/**
	 * Its source list is empty for a declaration added here.
	 * Trap: the arguments of the attributes held are child nodes of this member. Call ReleaseAttributeArguments before any
	 * change of the held attributes and HoldAttributeArguments after it, or an argument keeps a parent that no longer holds it.
	 */
	FVerseCodeModelAttributeList AttributeList;

	void HoldAttributeArguments();

	void ReleaseAttributeArguments();

	TArray<EVerseCodeModelMemberSpecifier> Specifiers;

	/** What the source states; empty for a declaration added here. */
	TArray<EVerseCodeModelMemberSpecifier> SourceSpecifiers;

	UE::Core::FVersePath OverriddenVersePath;

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	/** What CanAddAttributeArguments and CanRemoveAttributeArguments share: a held `@name` or `@name{...}` of that class, in the other form. */
	FVerseCodeModelResult CanChangeAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath, bool bAdd) const;

	/** The attribute of that class written anew, with Arguments or bare; the held list as it was when refused. */
	FVerseCodeModelResult RewriteAttributeArguments(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedPtr<const FVerseCodeModelValue>& Arguments);
};

#undef UE_API
