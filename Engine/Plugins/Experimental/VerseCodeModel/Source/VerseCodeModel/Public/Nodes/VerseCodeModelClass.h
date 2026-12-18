// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Misc/EnumClassFlags.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelEffect.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "VerseCodeModelResult.h"

#include "VerseCodeModelClass.generated.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

/** The three forms uLang represents as one CClass, distinguished only by this. */
UENUM(BlueprintType)
enum class EVerseCodeModelClassKind : uint8
{
	Class,
	Interface,
	Struct
};

/** A specifier of the class macro, `class<abstract><unique>`: what the class is, as opposed to who may reach it. */
UENUM(BlueprintType)
enum class EVerseCodeModelClassSpecifier : uint8
{
	/** Cannot be instantiated; only its subclasses can. */
	Abstract,
	/** Compared by identity: only the same instance is equal. */
	Unique,
	/** Cannot be a superclass. */
	Final,
	/** A direct subtype of a final_super_base class, which the compiler demands be marked so. */
	FinalSuper,
	/** Every direct subtype must be marked final_super. */
	FinalSuperBase,
	/** Every field, inherited ones included, has an initializer. */
	Concrete,
	/** Instances can be cast to it. */
	Castable,
	/** A struct that a module-scoped persistent var may hold. */
	Persistable,

	/** Not a specifier. Anything that has to handle every specifier counts against this. */
	Count UMETA(Hidden)
};

/** The word the source spells the specifier with: `final_super` for FinalSuper. */
UE_API const TCHAR* LexToString(EVerseCodeModelClassSpecifier Specifier);

/** One entry of a class's super list, and what the next save has to do about it. */
struct FVerseCodeModelSupertype
{
	/** The super as the declaration spells it: a Named type under no former, with its type arguments when the super is parametric, as `input_action(logic)`. */
	FVerseCodeModelType Type;

	EVerseCodeModelWriteIntent WriteIntent = EVerseCodeModelWriteIntent::Keep;

	/** The class or interface inherited, whatever its type arguments: what a super is found, compared and removed by. */
	const UE::Core::FVersePath& GetVersePath() const { return Type.GetVersePath(); }

	bool IsRemoved() const { return WriteIntent == EVerseCodeModelWriteIntent::Remove; }
};

/**
 * Who a class's declaration belongs to: the source the user writes, which the program compiles, or a generator that
 * declares it in memory. See FVerseCodeModel::AddGeneratedClass.
 *
 * A generated class is printed into an asset manifest, which is Epic's to declare, so its generator may state
 * epic_internal on it and on its members; no access edit gives it to the user's class. See
 * FVerseCodeModelClass::CanStateAccessLevel.
 */
UENUM(BlueprintType)
enum class EVerseCodeModelClassAuthorship : uint8
{
	Authored,
	Generated
};

/**
 * A class, interface or struct as the model holds it. Its parent node is its module, found by Verse path; its children
 * are its own fields and functions, in source order. Inherited members are the supertype's nodes.
 */
class FVerseCodeModelClass : public FVerseCodeModelScope
{
private:
	struct FPrivateToken
	{
		explicit FPrivateToken() = default;
	};

public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Class;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	FVerseCodeModelClass(FPrivateToken, FVerseCodeModel& InCodeModel, UE::Core::FVersePath InVersePath);

	UE_API virtual ~FVerseCodeModelClass() override;

	UE_NONCOPYABLE(FVerseCodeModelClass)

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	/** Own fields, then own functions, then own block clauses, then the arguments of each attribute that has some. */
	UE_API virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const override;

	/**
	 * A member step: the member's name, owned by the class declaring it, with the signature when the class declares
	 * the name more than once. A block clause step: `block` and the clause's position among the class's own. For the
	 * arguments of an attribute: `@name` (FVerseCodeModelAttributeList::GetStepToArgument).
	 */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

	/**
	 * By name, inherited members included, as GetField and GetFunction read them; a block clause by position, own ones
	 * only; the arguments of one of the class's own attributes by `@name`.
	 */
	UE_API virtual const FVerseCodeModelNode* FindChild(const FVerseCodeModelNodeStep& Step) const override;

	/**
	 * The path the last build compiled the class under, which a rename through FVerseCodeModel::RenameClass leaves
	 * behind until a save and build. Empty for a class no build has seen.
	 */
	UE_API const UE::Core::FVersePath& GetSourceVersePath() const;

	/** Whether InVersePath is this class's own path or its source path. */
	UE_API bool IsAtVersePath(const UE::Core::FVersePath& InVersePath) const;

	/** Inherited ones are the supertypes' nodes; an own override takes the place of the member it overrides. */
	UE_API virtual TArray<TSharedRef<const FVerseCodeModelField>> GetFields(EVerseCodeModelFieldFilter Filter = EVerseCodeModelFieldFilter::Own) const override;

	UE_API bool IsFieldInherited(FName FieldName) const;

	UE_API bool CanInstantiate() const;

	UE_API bool IsSubtypeOf(const UE::Core::FVersePath& SupertypeVersePath) const;

	/** What the next save owes the declaration. Keep for a class the source declares, until a build has seen an add or a removal. */
	UE_API EVerseCodeModelWriteIntent GetWriteIntent() const;

	/** Whether the declaration is the next save's to write: a class AddClass made that no build has seen yet. */
	UE_API bool IsDeclarationAdded() const;

	/** Whether saves leave the declaration out of its file until a build no longer has it. See FVerseCodeModel::RemoveClass. */
	UE_API bool IsDeclarationRemoved() const;

	UE_API EVerseCodeModelClassAuthorship GetAuthorship() const;

	/**
	 * Hands a generated class to the user, as one AddClass made: the next save declares it in a file of its own,
	 * class_name.verse in the module's folder. Refused for a class that is the user's already, for one that cannot be
	 * declared in that file, and for a class that states epic_internal, on itself or on a member: the generator's level
	 * would reach the user's file.
	 */
	UE_API FVerseCodeModelResult Author();

	/** Every level for a generated class; every level but epic_internal for the user's. */
	UE_API virtual bool CanStateAccessLevel(EVerseCodeModelAccess Level) const override;

	/**
	 * Adds what the class Verse text declares to this class: its fields, functions, block clauses and supertypes,
	 * resolved as FVerseCodeModelScope::ImportFieldVerseText resolves a member. The text is checked whole first: nothing of it is added unless
	 * all of it fits. Refused for text that is not a class, and for a class the model no longer holds.
	 */
	UE_API FVerseCodeModelResult ImportMembersVerseText(const FString& Text);

	/** What ImportMembersVerseText would answer for Text, with nothing changed. */
	UE_API FVerseCodeModelResult CanImportMembersVerseText(const FString& Text) const;

	/** As GetFields: inherited ones are the supertypes' nodes, an own override in the place of what it overrides. */
	UE_API virtual TArray<TSharedRef<const FVerseCodeModelFunction>> GetFunctions(EVerseCodeModelFieldFilter Filter = EVerseCodeModelFieldFilter::Own) const override;

	UE_API bool IsFunctionInherited(FName FunctionName) const;

	/**
	 * Renames this class's overrides of Overridden, which was just renamed from OldName to NewName, and points them at
	 * its new path. An override reaches it by the path it had before this rename, or by either path it has now.
	 */
	UE_API TArray<TSharedRef<FVerseCodeModelMember>> RenameOverridesOf(const FVerseCodeModelMember& Overridden, FName OldName, FName NewName);

	UE_API TVerseCodeModelNodeResult<FVerseCodeModelFunction> RequestFunctionOverride(FName FunctionName);

	UE_API TVerseCodeModelNodeResult<FVerseCodeModelFunction> RequestFunctionOverride(const FVerseCodeModelFunction& Function);

	UE_API TVerseCodeModelNodeResult<const FVerseCodeModelFunction> ClearFunctionOverride(FName FunctionName);

	UE_API TVerseCodeModelNodeResult<const FVerseCodeModelFunction> ClearFunctionOverride(const FVerseCodeModelFunction& Function);

	/**
	 * The class's own block clauses in the order they run, as the model has it. The order says nothing about where a
	 * clause sits among the fields and functions.
	 */
	UE_API TArray<TSharedRef<const FVerseCodeModelBlockClause>> GetBlockClauses() const;

	/** GetBlockClauses, for an edit of a clause's body. */
	UE_API const TArray<TSharedRef<FVerseCodeModelBlockClause>>& GetMutableBlockClauses();

	/** Whether AddBlockClause would take one, as the model has it: refused for an interface, a struct, a <predicts> class, and a class being removed. */
	UE_API FVerseCodeModelResult CanAddBlockClause() const;

	/**
	 * Adds a block clause with BodyText as its body, statements at no indentation, at Index among the class's block
	 * clauses; INDEX_NONE adds it last. Where it lands among the fields and functions is the save's choice.
	 *
	 * @return The clause added; refused, with the reason, unless CanAddBlockClause, for an Index out of range, and for
	 *         text the parser refuses
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelBlockClause> AddBlockClause(const FString& BodyText, int32 Index = INDEX_NONE);

	/** Takes out the block clause at Index, as the model has it. Refused, with the reason, when there is none at Index. */
	UE_API FVerseCodeModelResult RemoveBlockClause(int32 Index);

	/**
	 * Moves the block clause at FromIndex to ToIndex, both as the model has them; the others keep their order. Refused,
	 * with the reason, when either is not the position of a block clause.
	 */
	UE_API FVerseCodeModelResult MoveBlockClause(int32 FromIndex, int32 ToIndex);

	UE_API EVerseCodeModelClassKind GetClassKind() const;

	/** The class macro's specifiers as the next save writes them: the source's, less those removed, plus those added last. */
	UE_API const TArray<EVerseCodeModelClassSpecifier>& GetSpecifiers() const;

	UE_API bool HasSpecifier(EVerseCodeModelClassSpecifier Specifier) const;

	/**
	 * Whether AddSpecifier would put Specifier on the class macro, by the compiler's rules for the class's kind: a class
	 * takes every specifier; an interface takes unique, castable, final_super and final_super_base; a struct takes
	 * concrete and persistable. A `<unique>` class needs effects that allocate. A `<persistable>` class cannot be
	 * `<unique>`, and its superclass has to be `<persistable>`. Refused too for a declaration on its way out.
	 */
	UE_API FVerseCodeModelResult CanAddSpecifier(EVerseCodeModelClassSpecifier Specifier) const;

	/** Puts a specifier on the class macro. Refused unless CanAddSpecifier; adding one the class has is accepted and changes nothing. */
	UE_API FVerseCodeModelResult AddSpecifier(EVerseCodeModelClassSpecifier Specifier);

	UE_API FVerseCodeModelResult RemoveSpecifier(EVerseCodeModelClassSpecifier Specifier);

	/** The effects the class macro states, `class<transacts>`, as the next save writes them. Stating none means <transacts>. */
	UE_API const FVerseCodeModelEffectSet& GetEffects() const;

	UE_API bool HasEffect(EVerseCodeModelEffect Effect) const;

	/**
	 * Whether SetEffects would take Effects, as the model has the class. Refused, with the reason, for a class being
	 * removed and for effects that:
	 * - the last build's program does not let a class state, alone or together;
	 * - include <predicts> on a class or an interface declared without Epic-internal access, or on a class that holds a
	 *   block clause;
	 * - do not allocate, on a class that is <unique> or declares a var field;
	 * - leave out something constructing a supertype may do, for each supertype the model finds.
	 * What the model cannot see is left to the next build: the initializers, the subclasses, the code constructing it.
	 */
	UE_API FVerseCodeModelResult CanSetEffects(const FVerseCodeModelEffectSet& Effects) const;

	/** Replaces the effects the class macro states; an empty set takes them all off. Refused unless CanSetEffects. */
	UE_API FVerseCodeModelResult SetEffects(const FVerseCodeModelEffectSet& Effects);

	/** Whether AddEffect would take Effect: CanSetEffects of the effects stated plus Effect. */
	UE_API FVerseCodeModelResult CanAddEffect(EVerseCodeModelEffect Effect) const;

	/** States one more effect on the class macro; nothing changes for one already stated. Refused unless CanAddEffect. */
	UE_API FVerseCodeModelResult AddEffect(EVerseCodeModelEffect Effect);

	/** Whether RemoveEffect would take Effect off: refused for one not stated, else CanSetEffects of the effects left. */
	UE_API FVerseCodeModelResult CanRemoveEffect(EVerseCodeModelEffect Effect) const;

	/**
	 * Takes one effect off the class macro. Refused unless CanRemoveEffect.
	 *
	 * Trap: every step of a change made one effect at a time is checked on its own, so the order matters. A class with a
	 * var field going from <transacts> to <reads><allocates> must add <allocates> before <reads>, and cannot add either
	 * before <transacts> is off. SetEffects does it in one.
	 */
	UE_API FVerseCodeModelResult RemoveEffect(EVerseCodeModelEffect Effect);

	UE_API const FVerseCodeModelAccess& GetAccess() const;

	UE_API bool IsAccessEditable() const;

	/**
	 * Whether SetAccess would take NewAccess: refused when the class states a level it cannot (CanStateAccessLevel), which
	 * is then kept, for a level it cannot state, epic_internal on any class but a generated one, and for private and
	 * protected, which the compiler refuses on a definition of a module, as every class, interface and struct the model
	 * holds is.
	 */
	UE_API FVerseCodeModelResult CanSetAccess(const FVerseCodeModelAccessSpecifier& NewAccess) const;

	/** Gives the declaration NewAccess. Refused unless CanSetAccess. */
	UE_API FVerseCodeModelResult SetAccess(const FVerseCodeModelAccessSpecifier& NewAccess);

	UE_API const FVerseCodeModelAccess& GetConstructorAccess() const;

	UE_API bool IsConstructorAccessEditable() const;

	/**
	 * Whether SetConstructorAccess would take NewAccess: refused unless IsConstructorAccessEditable, for a level the class
	 * cannot state (CanStateAccessLevel), for private on any kind and for protected on a struct, as the compiler refuses them.
	 */
	UE_API FVerseCodeModelResult CanSetConstructorAccess(const FVerseCodeModelAccessSpecifier& NewAccess) const;

	/** States who may construct the class on its macro, `class<internal>`. Refused unless CanSetConstructorAccess. */
	UE_API FVerseCodeModelResult SetConstructorAccess(const FVerseCodeModelAccessSpecifier& NewAccess);

	UE_API FVerseCodeModelResult ClearConstructorAccess();

	UE_API const TArray<FVerseCodeModelSupertype>& GetSupertypes() const;

	/**
	 * Whether AddSupertype would take Supertype, which has to be a Named type under no former: `base`, `input_action(logic)`.
	 * Refused, among other reasons, for a supertype the model finds whose construction may do more than the class's effects allow.
	 */
	UE_API FVerseCodeModelResult CanAddSupertype(const FVerseCodeModelType& Supertype) const;

	/** The same for a super given no type arguments, or for the one on its way out put back as the source spells it. */
	UE_API FVerseCodeModelResult CanAddSupertype(const UE::Core::FVersePath& SupertypeVersePath) const;

	/** Names Supertype in the class's super list, or puts back the one the source writes when it is on its way out. Refused unless CanAddSupertype. */
	UE_API FVerseCodeModelResult AddSupertype(const FVerseCodeModelType& Supertype);

	/** The same for a super given no type arguments, or for the one on its way out put back as the source spells it. */
	UE_API FVerseCodeModelResult AddSupertype(const UE::Core::FVersePath& SupertypeVersePath);

	UE_API FVerseCodeModelResult RemoveSupertype(const UE::Core::FVersePath& SupertypeVersePath);

	/** The `@attribute`s written before the declaration, as the next save writes them. Only this class's own: Verse does not inherit attributes. */
	UE_API const TArray<FVerseCodeModelAttribute>& GetAttributes() const;

	/** Whether AddAttribute would put the attribute class at AttributeClassVersePath on this class: see FVerseCodeModelValidation::CanApplyAttribute. */
	UE_API FVerseCodeModelResult CanAddAttribute(const UE::Core::FVersePath& AttributeClassVersePath) const;

	/** Puts a bare `@attribute` before the declaration, or back the one the source writes. Refused unless CanAddAttribute. */
	UE_API FVerseCodeModelResult AddAttribute(const UE::Core::FVersePath& AttributeClassVersePath);

	/**
	 * Puts `@attribute{...}` before the declaration, written from a copy of Arguments: the members it holds that differ from
	 * their declared defaults. Refused unless CanAddAttribute, for one the source already writes (put it back with the
	 * overload above and edit its arguments), and for arguments that are not an archetype of the attribute class.
	 *
	 * @param Arguments	As FVerseCodeModel::MakeValueForClass makes one for the attribute class, then edited. Copied, not
	 *					kept: edit the attribute's afterwards through GetMutableAttributeValue.
	 * @return			The class's copy, to edit further; invalid when refused.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelValue> AddAttribute(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedRef<const FVerseCodeModelValue>& Arguments);

	/** Takes the attribute of that class off the declaration, whatever form the source writes it in. */
	UE_API FVerseCodeModelResult RemoveAttribute(const UE::Core::FVersePath& AttributeClassVersePath);

	/**
	 * The arguments of the class's attribute of that class, to edit as any value: see FVerseCodeModelAttribute::Value.
	 * Null for a bare attribute and for one the class does not have.
	 */
	UE_API TWeakPtr<FVerseCodeModelValue> GetMutableAttributeValue(const UE::Core::FVersePath& AttributeClassVersePath);

	UE_API TVerseCodeModelNodeResult<FVerseCodeModelField> RequestFieldOverride(FName FieldName);

	UE_API TVerseCodeModelNodeResult<FVerseCodeModelField> RequestFieldOverride(FName FieldName, TSharedRef<FVerseCodeModelValue> Value);

	UE_API TVerseCodeModelNodeResult<const FVerseCodeModelField> ClearFieldOverride(FName FieldName);

	UE_API virtual bool IsModified() const override;

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	/** Refused for a class the model no longer holds: text imported into it would reach no file and no listener. */
	virtual FVerseCodeModelResult CheckHeldForImport() const override;

	FVerseCodeModelSupertype* FindSupertype(const UE::Core::FVersePath& SupertypeVersePath);

	TVerseCodeModelNodeResult<FVerseCodeModelField> MakeFieldOverride(FName FieldName, const TSharedPtr<FVerseCodeModelValue>& ReplacementValue);

	TArray<TSharedRef<const FVerseCodeModelField>> GetSupertypeFields() const;

	TArray<TSharedRef<const FVerseCodeModelFunction>> GetSupertypeFunctions() const;

	/** Empty until a build has seen the class; VersePath again once one has seen its rename. */
	UE::Core::FVersePath SourceVersePath;

	/** The compiled paths of the renamed classes this one spells and of the renamed members its kept declarations use, which the next save respells; emptied by a build. */
	TArray<UE::Core::FVersePath> RenamedReferences;

	/** In the order they run. */
	TArray<TSharedRef<FVerseCodeModelBlockClause>> BlockClauses;

	int32 SourceBlockClauseNum = 0;

	/** Superclass first, then the super-interfaces, as the declaration lists them. */
	TArray<FVerseCodeModelSupertype> Supertypes;

	/**
	 * Trap: the arguments of the attributes held are child nodes of this class. Call ReleaseAttributeArguments before any
	 * change of the held attributes and HoldAttributeArguments after it, or an argument keeps a parent that no longer holds it.
	 */
	FVerseCodeModelAttributeList AttributeList;

	void HoldAttributeArguments();

	void ReleaseAttributeArguments();

	EVerseCodeModelClassKind ClassKind = EVerseCodeModelClassKind::Class;

	TArray<EVerseCodeModelClassSpecifier> Specifiers;

	/** What the source states, which the next save patches towards Specifiers. */
	TArray<EVerseCodeModelClassSpecifier> SourceSpecifiers;

	FVerseCodeModelEffectSet Effects;

	/** What the source states, which the next save patches towards Effects. */
	FVerseCodeModelEffectSet SourceEffects;

	EVerseCodeModelWriteIntent WriteIntent = EVerseCodeModelWriteIntent::Keep;

	FVerseCodeModelAccess Access;

	FVerseCodeModelAccess ConstructorAccess;

	EVerseCodeModelClassAuthorship Authorship = EVerseCodeModelClassAuthorship::Authored;
};

#undef UE_API
