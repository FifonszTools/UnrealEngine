// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "VerseCodeModelField.generated.h"

#define UE_API VERSECODEMODEL_API

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

class FVerseCodeModelClass;

UENUM(BlueprintType)
enum class EVerseCodeModelFieldStorage : uint8
{
	Value,
	Var
};

/**
 * Whether the declaration gives the field a value, `x:int = 3`, or only a type, `x:int`.
 *
 * A value authored on a declaration that has none becomes its initializer: the save writes `= value` after the
 * type, as it does for any other modified value.
 */
enum class EVerseCodeModelFieldInitializer : uint8
{
	Declared,
	Missing
};

class FVerseCodeModelField : public FVerseCodeModelMember
{
private:
	struct FPrivateToken
	{
		explicit FPrivateToken() = default;
	};

public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Field;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	FVerseCodeModelField(FPrivateToken, FName InName, UE::Core::FVersePath InVersePath, TSharedRef<FVerseCodeModelValue> InValue);

	UE_API virtual ~FVerseCodeModelField() override;

	UE_NONCOPYABLE(FVerseCodeModelField)

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	UE_API TWeakPtr<const FVerseCodeModelValue> GetValue() const;

	UE_API TWeakPtr<FVerseCodeModelValue> GetMutableValue();

	/**
	 * The field's declaration as Verse text, spelled in the scope of its class or module, under the `using` lines it
	 * needs. Unset for a field no open class or module holds, and for one that cannot be written.
	 */
	UE_API TOptional<FString> ExportVerseText() const;

	/** The declared type, which the value is held as. */
	UE_API const FVerseCodeModelType& GetType() const;

	/**
	 * Gives the field a new type and the initializer that spells it: NewValue becomes both. Refused for a value
	 * the model cannot write, and by Verse access rules: every class it instantiates must be constructible, and every
	 * type it names readable, from the owning class. A value of the type the field already has is accepted and leaves
	 * the field as it is. Refused to or from `message` for a declaration the source has: a message's name is
	 * `<localizes>`, which a save of an existing declaration does not rewrite.
	 */
	UE_API bool ChangeType(TSharedRef<FVerseCodeModelValue> NewValue);

	/**
	 * Gives a declaration that has no initializer a new type, as `Parent<override>:some_state` narrows one: the
	 * value becomes the unauthored value of that type, and the declaration is written as the type alone.
	 *
	 * Refused for a declaration with an initializer, which is what spells its type - change the value instead -
	 * for a type the model cannot write, and by Verse access rules on every type the new type names.
	 */
	UE_API bool SetType(const FVerseCodeModelType& NewType);

	UE_API virtual bool IsModified() const override;

	EVerseCodeModelFieldStorage GetStorage() const { return Storage; }

	/**
	 * Whether SetStorage would take NewStorage: refused for a field that does not declare its own storage here, for var on a
	 * member of a struct, which the compiler refuses, and for any change on a member of a module, whose vars the compiler only
	 * takes with a weak_map type, which the model does not declare.
	 */
	UE_API FVerseCodeModelResult CanSetStorage(EVerseCodeModelFieldStorage NewStorage) const;

	/** Refused on an override and on a removed declaration, and for a var in a struct. Making a var a value drops the level its `var` states. */
	UE_API bool SetStorage(EVerseCodeModelFieldStorage NewStorage);

	/**
	 * Who may set a var, where that is narrower than who may read it: the level `var<private>` states. Explicit when the
	 * declaration states one; a var that states none is set by whoever reads it, whatever level this then holds.
	 */
	const FVerseCodeModelAccess& GetVarAccess() const { return VarAccess; }

	/** States the level a var is set at. Refused for a field that is not a var, where SetStorage is, and for a level its scope cannot state (FVerseCodeModelScope::CanStateAccessLevel). */
	UE_API bool SetVarAccess(const FVerseCodeModelAccessSpecifier& NewAccess);

	/** Takes the level off the `var`. Refused on an override and on a removed declaration. */
	UE_API bool ClearVarAccess();

	bool HasAccessors() const { return bHasAccessors; }

	EVerseCodeModelFieldInitializer GetInitializer() const { return Initializer; }

	/**
	 * Whether AddInitializer would take: refused for a field not declaring its own member here, one read through accessors, one
	 * that has a value, a value with no model default or that cannot be written, and one the owning scope may not hold.
	 * AddInitializer and RemoveInitializer keep the type; ChangeType gives a new type with its initializer, SetType one without.
	 */
	UE_API FVerseCodeModelResult CanAddInitializer() const;

	/** Gives the declaration `= value`, its value as the model holds it. Refused where CanAddInitializer is. */
	UE_API FVerseCodeModelResult AddInitializer();

	/**
	 * Whether RemoveInitializer would take: refused for a field not declaring its own member here, one read through accessors, one
	 * with no value, a module member or a final field, which must have one, one a concrete class holds without an override, and
	 * one with no source initializer whose value was edited since it was read, which a save writes as `= value`.
	 */
	UE_API FVerseCodeModelResult CanRemoveInitializer() const;

	/** Takes the declaration's `= value` off. Refused where CanRemoveInitializer is. */
	UE_API FVerseCodeModelResult RemoveInitializer();

	/** The value, then the arguments of each attribute that has some. */
	UE_API virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const override;

	/** The implied Value slot, for the value; `@name` for the arguments of an attribute (FVerseCodeModelAttributeList::GetStepToArgument); unset for anything else. */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	void Reset(FName InName, UE::Core::FVersePath InVersePath, TSharedRef<FVerseCodeModelValue> InValue);

	void AttachValue(TSharedRef<FVerseCodeModelValue> InValue);

	/** What CanAddInitializer and CanRemoveInitializer share: a declaration of the field's own, with no accessors, in the other state. */
	FVerseCodeModelResult CanChangeInitializer(EVerseCodeModelFieldInitializer NewInitializer) const;

	/**
	 * A concrete class below this field's that inherits it with no override, its own or a supertype's, to give it a
	 * value; overrides flagged to go and Ignored do not count. Null when every concrete class below has one.
	 */
	const FVerseCodeModelClass* FindConcreteImplementorWithoutValue(const FVerseCodeModelField* Ignored) const;

	/** Final is refused on a field without a value; any change is refused on a field no open class holds. */
	virtual FVerseCodeModelResult CanChangeSpecifier(EVerseCodeModelMemberSpecifier Specifier, bool bAdd) const override;

	virtual TSharedPtr<const FVerseCodeModelMember> FindCounterpartIn(FVerseCodeModelClass& Class) const override;

	/** What ChangeType and SetType share once their checks pass: the outgoing value's runtime edits taken back, the new value in, the declaration marked for rewriting. */
	void ReplaceValue(TSharedRef<FVerseCodeModelValue> NewValue);

	TSharedRef<FVerseCodeModelValue> Value;

	EVerseCodeModelFieldStorage Storage = EVerseCodeModelFieldStorage::Value;

	EVerseCodeModelFieldStorage SourceStorage = EVerseCodeModelFieldStorage::Value;

	EVerseCodeModelFieldInitializer Initializer = EVerseCodeModelFieldInitializer::Declared;

	EVerseCodeModelFieldInitializer SourceInitializer = EVerseCodeModelFieldInitializer::Declared;

	bool bHasAccessors = false;

	FVerseCodeModelAccess VarAccess;

	/** The shadowed declaration's value, kept so dropping the override can put it back. */
	TSharedPtr<FVerseCodeModelValue> OverriddenValue;
};

template <typename ValueType>
TSharedPtr<ValueType> ResolveMutableValueAs(const TWeakPtr<FVerseCodeModelField>& Field)
{
	const TSharedPtr<FVerseCodeModelField> PinnedField = Field.Pin();
	if (!PinnedField.IsValid())
	{
		return nullptr;
	}

	return CastNode<ValueType>(PinnedField->GetMutableValue().Pin());
}

#undef UE_API
