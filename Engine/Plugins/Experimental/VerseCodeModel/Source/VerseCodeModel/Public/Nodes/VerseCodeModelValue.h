// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Logging/LogMacros.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelResult.h"

#include <type_traits>

#define UE_API VERSECODEMODEL_API

class FVerseCodeModelExpr;
class FVerseCodeModelValue;

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

namespace UE::VerseCodeModel::Private
{
struct FArrayElementAccess;
struct FArchetypeChildAccess;
struct FOptionValueAccess;
struct FMapEntryAccess;
}

class FVerseCodeModelValue : public FVerseCodeModelNode
{
public:
	/** Any value kind; what CastNode<FVerseCodeModelValue> tests. */
	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return IsValueKind(InTestedKind); }

	template <typename TValueClass, typename... TArgTypes>
	static TSharedRef<TValueClass> Make(TArgTypes&&... Args)
	{
		return MakeShared<TValueClass>(FPrivateToken{}, Forward<TArgTypes>(Args)...);
	}

	/** Only UE::VerseCodeModel::FModelBuilder makes one, so Make does not reach a constructor that takes it. */
	class FLoadedToken
	{
		friend struct UE::VerseCodeModel::FModelBuilder;

		explicit FLoadedToken() = default;
	};

	virtual FString ToDisplayString() const = 0;

	virtual bool Equals(const FVerseCodeModelValue& Other) const = 0;

	UE_API virtual TOptional<FString> ToVerseText() const;

	/**
	 * Sets this value to what Verse text spells, an initializer or a declaration carrying one, where the text fits the
	 * value as it is: its kind, and for a composite the members or elements it has. Names are not resolved, so the value
	 * needs no class to hold it; FVerseCodeModelText::ParseValue makes a new value of a type, read in a class's scope.
	 * Refused, with nothing changed, for text that does not parse or does not fit.
	 */
	UE_API FVerseCodeModelResult ImportVerseText(const FString& Text);

	/** What ImportVerseText would answer for Text, with nothing changed. */
	UE_API FVerseCodeModelResult CanImportVerseText(const FString& Text) const;

	/**
	 * The value as Verse text, spelled in the scope of the class or module that holds it. Unset for a value no open
	 * class or module holds, and for one that cannot be written.
	 */
	UE_API TOptional<FString> ExportVerseText() const;

	UE_API virtual bool IsModified() const override;

	/**
	 * Whether the value was edited since the source was read. IsModified also counts a member renamed since, which is
	 * something to write only where the source spells the member: a value the source does not write has no name to
	 * respell.
	 */
	UE_API virtual bool IsEdited() const;

	UE_API const TSharedPtr<const FVerseCodeModelValue>& GetOriginal() const;

	/**
	 * The type of the declaration or slot this value is held as: a field's declared type for its value, a member's
	 * for an archetype's child, the element type for an array's element. Whoever attaches a value sets it.
	 */
	UE_API const FVerseCodeModelType& GetDeclaredType() const;

	/** A literal holds nothing; composites list their elements. */
	virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const override {}

	virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override { return TOptional<FVerseCodeModelNodeStep>(); }

protected:
	struct FPrivateToken
	{
		explicit FPrivateToken() = default;
	};

	explicit FVerseCodeModelValue(FVerseCodeModelType InDeclaredType)
		: DeclaredType(MoveTemp(InDeclaredType))
	{
	}

	/**
	 * Runs a setter's change: captures the original on the first change, runs Apply, then hands the change to the
	 * holder, the running program for a field's value or the owning function for a literal's. If the function refuses
	 * it, runs Revert and answers its refusal.
	 */
	UE_API FVerseCodeModelResult Edit(TFunctionRef<void()> Apply, TFunctionRef<void()> Revert);

	/** A composite calls this when it takes an element, and Release when it lets go of it or is destroyed. */
	void Hold(FVerseCodeModelValue& Held) const { SetParentNode(Held, this); }

	void Release(FVerseCodeModelValue& Held) const { SetParentNode(Held, nullptr); }

	/** For a holder that puts Value where it held another: what Value is compared with to tell whether it was edited. */
	static void SetOriginal(FVerseCodeModelValue& Value, TSharedPtr<const FVerseCodeModelValue> InOriginal) { Value.Original = MoveTemp(InOriginal); }

private:
	friend class FVerseCodeModelDefaultValue;

	friend struct UE::VerseCodeModel::FModelBuilder;

	/** Carries a write through to the running program. Does nothing for a value no class reaches. */
	void WriteToRuntime() const;

	TSharedPtr<const FVerseCodeModelValue> Original;

	FVerseCodeModelType DeclaredType;
};

class FVerseCodeModelDefaultValue
{
public:
	UE_API explicit FVerseCodeModelDefaultValue(TSharedRef<const FVerseCodeModelValue> InValue);

	UE_API TSharedRef<FVerseCodeModelValue> MakeInstance() const;

	UE_API const FVerseCodeModelValue& GetValue() const;

	template <typename TValueClass>
	bool Holds() const
	{
		return Value->IsA<TValueClass>();
	}

private:
	friend class FVerseCodeModelValue;

	friend class FVerseCodeModelArchetypeValue;

	/** @param bUnedited	Copies each value as it was before its edits, where it keeps an original. */
	static TSharedRef<FVerseCodeModelValue> MakeCopy(const FVerseCodeModelValue& Prototype, bool bUnedited = false);

	TSharedRef<const FVerseCodeModelValue> Value;
};

template <typename TDerived, typename TValue, EVerseCodeModelNodeKind InKind>
class TVerseCodeModelLiteralValue : public FVerseCodeModelValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = InKind;

	using FValueType = TValue;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	TVerseCodeModelLiteralValue(FPrivateToken, TValue InValue, FVerseCodeModelType InDeclaredType = TDerived::StaticType())
		: FVerseCodeModelValue(MoveTemp(InDeclaredType))
		, Value(MoveTemp(InValue))
	{
	}

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	const TValue& GetValue() const
	{
		return Value;
	}

	/** Refused when what holds the value refuses the change; see FVerseCodeModelValue::Edit. */
	FVerseCodeModelResult SetValue(TValue InValue)
	{
		// Not a change, so neither an original to keep nor a runtime to write: the write edits every instance that
		// inherits the value, dirtying its package.
		if (Value == InValue)
		{
			return FVerseCodeModelResult::Ok();
		}

		TValue Previous = Value;
		return Edit(
			[this, &InValue] { Value = MoveTemp(InValue); },
			[this, &Previous] { Value = MoveTemp(Previous); });
	}

	virtual bool Equals(const FVerseCodeModelValue& Other) const override;

protected:
	TValue Value;
};

class FVerseCodeModelLogicValue
	: public TVerseCodeModelLiteralValue<FVerseCodeModelLogicValue, bool, EVerseCodeModelNodeKind::Logic>
{
public:
	static constexpr const TCHAR* StaticTypeText = TEXT("logic");

	static FVerseCodeModelType StaticType() { return FVerseCodeModelType::Logic(); }

	using TVerseCodeModelLiteralValue::TVerseCodeModelLiteralValue;

	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual TOptional<FString> ToVerseText() const override;
};

class FVerseCodeModelIntValue
	: public TVerseCodeModelLiteralValue<FVerseCodeModelIntValue, int64, EVerseCodeModelNodeKind::Int>
{
public:
	static constexpr const TCHAR* StaticTypeText = TEXT("int");

	static FVerseCodeModelType StaticType() { return FVerseCodeModelType::Int(); }

	using TVerseCodeModelLiteralValue::TVerseCodeModelLiteralValue;

	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual TOptional<FString> ToVerseText() const override;
};

class FVerseCodeModelFloatValue
	: public TVerseCodeModelLiteralValue<FVerseCodeModelFloatValue, double, EVerseCodeModelNodeKind::Float>
{
public:
	static constexpr const TCHAR* StaticTypeText = TEXT("float");

	static FVerseCodeModelType StaticType() { return FVerseCodeModelType::Float(); }

	using TVerseCodeModelLiteralValue::TVerseCodeModelLiteralValue;

	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual TOptional<FString> ToVerseText() const override;
};

/** A fraction of two integers: what a Verse `rational` holds. */
struct FVerseCodeModelRational
{
	int64 Numerator = 0;

	int64 Denominator = 1;

	/**
	 * The same fraction in lowest terms with a positive denominator, so that equal fractions compare equal: 2/4 and
	 * -1/-2 are both 1/2, and 0/5 is 0/1.
	 *
	 * Unset for a zero denominator, which is no fraction, and for the fractions whose lowest terms do not fit an int64:
	 * the lowest int64 over a negative denominator, or as a denominator.
	 */
	UE_API TOptional<FVerseCodeModelRational> GetNormalized() const;

	/** Whether the fraction is a whole number. Only tells for a normalized fraction: 4/2 answers false. */
	bool IsInteger() const { return Denominator == 1; }

	friend bool operator==(const FVerseCodeModelRational& A, const FVerseCodeModelRational& B)
	{
		return A.Numerator == B.Numerator && A.Denominator == B.Denominator;
	}
};

/**
 * A `rational`: an exact fraction, held normalized (see FVerseCodeModelRational::GetNormalized).
 *
 * Verse has no rational literal. A whole number is spelled as an integer literal, `X:rational = 3`, which reads as 3/1.
 * Any other fraction is a division, which may fail and so is no initializer by itself: it is spelled inside an `or`,
 * `X:rational = 2/3 or 0`, whose fallback never runs for a denominator that is not zero. Both are read, and written back
 * in those two forms: see ToVerseText.
 */
class FVerseCodeModelRationalValue
	: public TVerseCodeModelLiteralValue<FVerseCodeModelRationalValue, FVerseCodeModelRational, EVerseCodeModelNodeKind::Rational>
{
public:
	static constexpr const TCHAR* StaticTypeText = TEXT("rational");

	static FVerseCodeModelType StaticType() { return FVerseCodeModelType::Rational(); }

	/** @param InValue	Normalized here. One that cannot be, as a zero denominator read from the runtime, is held as given. */
	UE_API FVerseCodeModelRationalValue(FPrivateToken Token, FVerseCodeModelRational InValue, FVerseCodeModelType InDeclaredType = StaticType());

	/**
	 * Holds InValue normalized. Refused for a fraction that cannot be normalized, a zero denominator above all, and when
	 * what holds the value refuses the change; see FVerseCodeModelValue::Edit.
	 */
	UE_API FVerseCodeModelResult SetValue(FVerseCodeModelRational InValue);

	/** Whether the value is a whole number, which Verse source spells as an integer literal. */
	bool IsInteger() const { return Value.IsInteger(); }

	/** `N` for a whole number, `N/D` otherwise, as the Verse VM prints a rational. */
	UE_API virtual FString ToDisplayString() const override;

	/**
	 * The integer literal of a whole number, `3`, and `N/D or 0` for any other fraction. Unset for a value that is no
	 * fraction, as a zero denominator read from the runtime.
	 */
	UE_API virtual TOptional<FString> ToVerseText() const override;
};

class FVerseCodeModelStringValue
	: public TVerseCodeModelLiteralValue<FVerseCodeModelStringValue, FString, EVerseCodeModelNodeKind::String>
{
public:
	static constexpr const TCHAR* StaticTypeText = TEXT("string");

	static FVerseCodeModelType StaticType() { return FVerseCodeModelType::String(); }

	using TVerseCodeModelLiteralValue::TVerseCodeModelLiteralValue;

	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual TOptional<FString> ToVerseText() const override;
};

/**
 * A `char`: one UTF-8 code unit, 0 to 255, as a char literal spells it. Not a character of text: a `string` is an
 * array of these, which the model holds as FVerseCodeModelStringValue.
 */
class FVerseCodeModelChar8Value
	: public TVerseCodeModelLiteralValue<FVerseCodeModelChar8Value, uint8, EVerseCodeModelNodeKind::Char8>
{
public:
	static constexpr const TCHAR* StaticTypeText = TEXT("char");

	static FVerseCodeModelType StaticType() { return FVerseCodeModelType::Char8(); }

	using TVerseCodeModelLiteralValue::TVerseCodeModelLiteralValue;

	/** As ToVerseText spells it. */
	UE_API virtual FString ToDisplayString() const override;

	/**
	 * A spelling the compiler reads back as this code unit, whatever it is: `'a'` for a printable ASCII character,
	 * `'\n'`, `'\t'`, `'\r'`, `'\''`, `'\\'`, `'\{'`, `'\}'` and `'\"'` escaped, `0oXX` for everything else.
	 */
	UE_API virtual TOptional<FString> ToVerseText() const override;
};

/**
 * A `char32`: one Unicode scalar value, 0 to 0x10FFFF less the surrogates 0xD800 to 0xDFFF, which the compiler refuses
 * in a char literal.
 */
class FVerseCodeModelChar32Value
	: public TVerseCodeModelLiteralValue<FVerseCodeModelChar32Value, uint32, EVerseCodeModelNodeKind::Char32>
{
public:
	static constexpr const TCHAR* StaticTypeText = TEXT("char32");

	static FVerseCodeModelType StaticType() { return FVerseCodeModelType::Char32(); }

	using TVerseCodeModelLiteralValue::TVerseCodeModelLiteralValue;

	/** Whether CodePoint is a Unicode scalar value, which is what a `char32` holds. */
	static constexpr bool IsUnicodeScalar(uint32 CodePoint)
	{
		return CodePoint <= 0x10FFFF && (CodePoint < 0xD800 || CodePoint > 0xDFFF);
	}

	/**
	 * Refused for a code point that is not a Unicode scalar value, and when what holds the value refuses the change;
	 * see FVerseCodeModelValue::Edit.
	 */
	UE_API FVerseCodeModelResult SetValue(uint32 InCodePoint);

	/** As ToVerseText spells it. */
	UE_API virtual FString ToDisplayString() const override;

	/** `0uXXXXX`, the code-point form, which spells every scalar value; unset for a value that is not one. */
	UE_API virtual TOptional<FString> ToVerseText() const override;
};

class FVerseCodeModelCompositeValue : public FVerseCodeModelValue
{
public:
	static bool CoverKind(EVerseCodeModelNodeKind InKind)
	{
		return InKind == EVerseCodeModelNodeKind::Archetype || InKind == EVerseCodeModelNodeKind::Array || InKind == EVerseCodeModelNodeKind::Option || InKind == EVerseCodeModelNodeKind::Tuple || InKind == EVerseCodeModelNodeKind::Map;
	}

	virtual int32 GetElementNum() const = 0;

	virtual TWeakPtr<const FVerseCodeModelValue> GetElementValue(int32 Index) const = 0;

	virtual TWeakPtr<FVerseCodeModelValue> GetMutableElementValue(int32 Index) = 0;

	virtual FName GetElementName(int32 Index) const = 0;

	virtual int32 GetElementIndex(FName Name) const = 0;

	TWeakPtr<const FVerseCodeModelValue> GetElementValueByName(FName Name) const
	{
		return GetElementValue(GetElementIndex(Name));
	}

	TWeakPtr<FVerseCodeModelValue> GetMutableElementValueByName(FName Name)
	{
		return GetMutableElementValue(GetElementIndex(Name));
	}

	template <typename TValueClass>
	FVerseCodeModelResult TrySetElementValue(int32 Index, typename TValueClass::FValueType InValue);

	template <typename TValueClass>
	FVerseCodeModelResult TrySetElementValueByName(FName Name, typename TValueClass::FValueType InValue);

	UE_API virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const override;

protected:
	explicit FVerseCodeModelCompositeValue(FVerseCodeModelType InDeclaredType)
		: FVerseCodeModelValue(MoveTemp(InDeclaredType))
	{
	}

	UE_API bool IsAnyElementModified() const;

	UE_API bool IsAnyElementEdited() const;
};

class FVerseCodeModelArchetypeValue : public FVerseCodeModelCompositeValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Archetype;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	struct FChild;

	/**
	 * An archetype of a class that takes no type arguments, held where that class itself is declared.
	 *
	 * @param InTypeVersePath	The class instantiated, which the members belong to.
	 * @param bInCanInstantiate	Whether the caller proved that the class can be written from scratch: see CanInstantiate.
	 */
	UE_API FVerseCodeModelArchetypeValue(FPrivateToken, UE::Core::FVersePath InTypeVersePath, TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> InMembers, bool bInCanInstantiate);

	/**
	 * @param InTypeVersePath	The class instantiated, which the members belong to.
	 * @param InTypeArguments	What a parametric class is instantiated with, in parameter order: bone for `rig_element(bone){}`.
	 * @param InDeclaredType	What the holding declaration names, when that is not the class itself: `x:base = derived{}`.
	 *							Invalid means the class instantiated, with its type arguments.
	 * @param bInCanInstantiate	Whether the caller proved that the class can be written from scratch: see CanInstantiate.
	 */
	UE_API FVerseCodeModelArchetypeValue(FPrivateToken, UE::Core::FVersePath InTypeVersePath, TArray<FVerseCodeModelType> InTypeArguments, TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> InMembers, FVerseCodeModelType InDeclaredType, bool bInCanInstantiate);

	/**
	 * The value in a state it was saved in, for UE::VerseCodeModel::LoadedNodes: each child with the name the source spells for it.
	 * Nothing is checked, and an invalid InDeclaredType is kept as it is.
	 */
	FVerseCodeModelArchetypeValue(FLoadedToken, FVerseCodeModelType InInstantiatedType, TArray<FChild> InChildren, bool bInCanInstantiate, FVerseCodeModelType InDeclaredType);

	UE_API virtual ~FVerseCodeModelArchetypeValue() override;

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	UE_API virtual int32 GetElementNum() const override;

	UE_API virtual TWeakPtr<const FVerseCodeModelValue> GetElementValue(int32 Index) const override;

	UE_API virtual TWeakPtr<FVerseCodeModelValue> GetMutableElementValue(int32 Index) override;

	UE_API virtual FName GetElementName(int32 Index) const override;

	UE_API virtual int32 GetElementIndex(FName Name) const override;

	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

	UE_API virtual bool IsModified() const override;

	UE_API virtual bool IsEdited() const override;

	/** A member step: the member's name, owned by the class instantiated. */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

	/** The class instantiated. The declared type names what the holder may hold, which this is a subtype of. */
	UE_API const UE::Core::FVersePath& GetTypeVersePath() const;

	/**
	 * The class instantiated with the type arguments the archetype gives it, as a Named type under no former:
	 * `rig_element(bone)` for `rig_element(bone){}`, whatever the holder is declared as. Its path is GetTypeVersePath, in
	 * the model's view, as are the paths its arguments name.
	 *
	 * @return An invalid type for an archetype that names no class
	 */
	const FVerseCodeModelType& GetInstantiatedType() const { return InstantiatedType; }

	/**
	 * Whether an archetype of this class can be written from scratch, which is what declaring it as a
	 * member, retyping to it, adding it to an array and overriding it all have to do.
	 *
	 * False unless whoever built the value proved otherwise, so one built by hand is refused rather than
	 * trusted.
	 */
	bool CanInstantiate() const { return bCanInstantiate; }

	UE_API bool RenameMember(FName Name, FName NewName);

	/**
	 * Gives the member at Name a value where the archetype writes none, an inherited member or one whose default is not
	 * known: the FVerseCodeModelUnknownDefaultValue there is replaced by a copy of the default it holds, which the next
	 * save writes as `Name := value` whatever it is set to.
	 *
	 * @return The member's value, to set; null for a member that holds a value already, and for a name the class does
	 *		   not declare.
	 */
	UE_API TWeakPtr<FVerseCodeModelValue> AddMemberInitializer(FName Name);

	/**
	 * Whether the archetype's text writes the member at Name as an argument, `Name := value`, rather than leaving it to
	 * what its class declares. Answered in the model's view: Name is the member's name as the model has it, and the answer
	 * is what the next save leaves in the text, edits included.
	 *
	 * - A member the source writes is written, until RemoveMemberInitializer leaves it out or an edit puts its value back
	 *   to the default its class declares, which a save writes by taking the argument out.
	 * - A member the source leaves out is written once its value is edited, or given by AddMemberInitializer. One edited
	 *   back to what it held is left out again.
	 * - A member its class declares no default for is always written.
	 * - In an archetype no text spells yet, as an added array element or the value of a member its holder leaves out,
	 *   the answer is what the save spells once it has to write the archetype: the members its class's default writes
	 *   there, the required ones, and the ones edited since. Ask the holder whether the archetype itself is written.
	 *
	 * @return False for a name the class does not declare
	 */
	UE_API bool IsMemberWritten(FName Name) const;

	/**
	 * Leaves the member at Name out of the archetype's text, so that it takes what its class declares: the member then
	 * holds the declared default, or an FVerseCodeModelUnknownDefaultValue for a member a supertype declares, and the next
	 * save takes the argument out. A member the source does not write gives up its edits instead, which were all that
	 * would have written it. Setting the value to anything but that default writes the member again.
	 *
	 * The member's value is replaced: one obtained before the call is no longer the archetype's.
	 *
	 * @return Ok for a member left out, and for one that already was. Refused for a name the class does not declare, and
	 *		   for a member its class declares no default for, which no archetype can leave out.
	 */
	UE_API FVerseCodeModelResult RemoveMemberInitializer(FName Name);

	/**
	 * Whether NameMemberDefinition would take DefinitionVersePath for the member at Name: one of the constants
	 * FVerseCodeModelQuery::GatherConstantCandidates lists for the member's declared type from the class or module that
	 * holds the archetype. Refused for a name the class does not declare, and for an archetype no class or module holds.
	 */
	UE_API FVerseCodeModelResult CanNameMemberDefinition(FName Name, const UE::Core::FVersePath& DefinitionVersePath) const;

	/**
	 * Makes the member at Name the name of the constant at DefinitionVersePath, whatever it holds: a value, an unknown
	 * default, or one the model has no value for, as a `message` member, which only a name can give a value. The next
	 * save writes `Name := constant`. Refused unless CanNameMemberDefinition.
	 *
	 * A member that is an expression already takes the name in place (FVerseCodeModelExpressionValue::NameDefinition).
	 * Any other member's value is replaced by an FVerseCodeModelExpressionValue: one obtained before the call is no
	 * longer the archetype's.
	 */
	UE_API FVerseCodeModelResult NameMemberDefinition(FName Name, const UE::Core::FVersePath& DefinitionVersePath);

	struct FChild
	{
		FName Name;

		FName SourceName;

		TSharedRef<FVerseCodeModelValue> Value;

		/** Whether the class declares no default for the member, so that every archetype of it has to write it. */
		bool bRequired = false;

		/** Whether the text the archetype was read from writes the member as an argument. */
		bool bInSource = false;

		/** Set by RemoveMemberInitializer on a member the source writes. Stands only while Value still equals Omitted. */
		bool bLeftOut = false;

		/**
		 * What a member the source writes holds once left out: the default its class declares, inside an
		 * FVerseCodeModelUnknownDefaultValue for a member a supertype declares. Null for a required member, and for one the
		 * source does not write, whose value before any edit is that already.
		 */
		TSharedPtr<const FVerseCodeModelValue> Omitted;
	};

private:
	FString GetTypeName() const;

	/** Whether the member holds what leaving it out reads. False where that is not recorded. */
	bool HoldsOmitted(const FChild& Child) const;

	/** Whether RemoveMemberInitializer left the member out and nothing has set it since. */
	bool IsLeftOut(const FChild& Child) const;

	/** Whether a save has to take out the argument the source writes for the member: left out, or edited back to its default. */
	bool IsArgumentTakenOut(const FChild& Child) const;

	void ReplaceChildValue(FChild& Child, TSharedRef<FVerseCodeModelValue> NewValue);

	friend class FVerseCodeModelDefaultValue;

	friend struct UE::VerseCodeModel::Private::FArchetypeChildAccess;

	friend struct UE::VerseCodeModel::FModelBuilder;

	FVerseCodeModelType InstantiatedType;

	bool bCanInstantiate = false;

	TArray<FChild> Children;
};

class FVerseCodeModelArrayValue : public FVerseCodeModelCompositeValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Array;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	struct FElement;

	/** @param InDeclaredType	Invalid means an array of the default element's declared type. */
	UE_API FVerseCodeModelArrayValue(FPrivateToken, TArray<TSharedRef<FVerseCodeModelValue>> InElements, FVerseCodeModelDefaultValue InDefaultElement, FVerseCodeModelType InDeclaredType = FVerseCodeModelType());

	/**
	 * The value in a state it was saved in, for UE::VerseCodeModel::LoadedNodes: each element with its rank among those the source has, and how many the source has.
	 * Nothing is checked, and an invalid InDeclaredType is kept as it is.
	 */
	FVerseCodeModelArrayValue(FLoadedToken, TArray<FElement> InElements, FVerseCodeModelDefaultValue InDefaultElement, int32 InSourceElementNum, FVerseCodeModelType InDeclaredType);

	UE_API virtual ~FVerseCodeModelArrayValue() override;

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	UE_API virtual int32 GetElementNum() const override;

	UE_API virtual TWeakPtr<const FVerseCodeModelValue> GetElementValue(int32 Index) const override;

	UE_API virtual TWeakPtr<FVerseCodeModelValue> GetMutableElementValue(int32 Index) override;

	UE_API virtual FName GetElementName(int32 Index) const override;

	UE_API virtual int32 GetElementIndex(FName Name) const override;

	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

	UE_API virtual bool IsModified() const override;

	UE_API virtual bool IsEdited() const override;

	/** A position step: the element's index, which no class declares. */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

	/** InsertElement at the end. */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelValue> AddElement();

	/**
	 * A new element at Index, made from the default element. Index may be the element count, to append. Refused for
	 * an index out of range and for an element type no archetype can spell.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelValue> InsertElement(int32 Index);

	UE_API FVerseCodeModelResult RemoveElementAt(int32 Index);

	/** @param ToIndex	Where the element ends up, counted after it is taken out. */
	UE_API FVerseCodeModelResult MoveElement(int32 FromIndex, int32 ToIndex);

	UE_API FVerseCodeModelResult RemoveElementByName(FName Name);

	UE_API const FVerseCodeModelValue& GetDefaultElement() const;

	UE_API bool CanInstantiate() const;

	struct FElement
	{
		TSharedRef<FVerseCodeModelValue> Value;

		int32 SourceIndex = INDEX_NONE;
	};

private:
	friend struct UE::VerseCodeModel::Private::FArrayElementAccess;

	friend class FVerseCodeModelDefaultValue;

	friend struct UE::VerseCodeModel::FModelBuilder;

	/** Whether an element was added, removed or moved: some element is then away from the place the source gave it. */
	bool IsRearranged() const;

	TArray<FElement> Elements;

	FVerseCodeModelDefaultValue DefaultElement;

	int32 SourceElementNum = 0;
};

/**
 * A value of an option type, `?t`: unset, which Verse spells `false`, or holding one value of t, `option{value}`.
 *
 * The held value is a child of its own, of the declared value type, edited through its own mutators; Set and Unset
 * change whether there is one. As a composite it has one element when set, named Value, and none when unset.
 */
class FVerseCodeModelOptionValue : public FVerseCodeModelCompositeValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Option;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	/**
	 * @param InHeld			The value held, which the source is taken to spell; null for an unset option.
	 * @param InDefaultValue	What Set starts from: a value of the declared value type with nothing authored.
	 * @param InDeclaredType	Invalid means an option of the default value's declared type.
	 */
	UE_API FVerseCodeModelOptionValue(FPrivateToken, TSharedPtr<FVerseCodeModelValue> InHeld, FVerseCodeModelDefaultValue InDefaultValue, FVerseCodeModelType InDeclaredType = FVerseCodeModelType());

	/**
	 * The value in a state it was saved in, for UE::VerseCodeModel::LoadedNodes: what it holds, and whether that is what the source spells.
	 * Nothing is checked, and an invalid InDeclaredType is kept as it is.
	 */
	FVerseCodeModelOptionValue(FLoadedToken, TSharedPtr<FVerseCodeModelValue> InHeld, FVerseCodeModelDefaultValue InDefaultValue, bool bInHeldSinceConstruction, FVerseCodeModelType InDeclaredType);

	UE_API virtual ~FVerseCodeModelOptionValue() override;

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	/** One when set, zero when unset. */
	UE_API virtual int32 GetElementNum() const override;

	UE_API virtual TWeakPtr<const FVerseCodeModelValue> GetElementValue(int32 Index) const override;

	UE_API virtual TWeakPtr<FVerseCodeModelValue> GetMutableElementValue(int32 Index) override;

	/** Value for the held value; None for any other index. */
	UE_API virtual FName GetElementName(int32 Index) const override;

	UE_API virtual int32 GetElementIndex(FName Name) const override;

	/** `false` when unset, `option{...}` around the held value's display otherwise. */
	UE_API virtual FString ToDisplayString() const override;

	/** Equal to another option that is set the same way, holding an equal value. */
	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

	UE_API virtual bool IsModified() const override;

	UE_API virtual bool IsEdited() const override;

	/** A slot step, Value, to the held value. */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

	UE_API bool IsSet() const;

	/** The value held; null when unset. */
	UE_API TWeakPtr<const FVerseCodeModelValue> GetHeldValue() const;

	UE_API TWeakPtr<FVerseCodeModelValue> GetMutableHeldValue();

	/**
	 * Makes the option hold a value: a copy of the default value when it held none, to edit through its own mutators.
	 *
	 * @return The held value, the one it already held when set. Refused when what holds the option refuses the change;
	 *		   see FVerseCodeModelValue::Edit.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelValue> Set();

	/** Lets go of the held value, which detaches it. Refused when what holds the option refuses the change. */
	UE_API FVerseCodeModelResult Unset();

	/** What Set starts from. */
	UE_API const FVerseCodeModelValue& GetDefaultValue() const;

	/** Whether the option can be written to Verse source: unset, or holding a value that can be. */
	UE_API bool CanInstantiate() const;

private:
	friend class FVerseCodeModelDefaultValue;

	friend struct UE::VerseCodeModel::Private::FOptionValueAccess;

	friend struct UE::VerseCodeModel::FModelBuilder;

	TSharedPtr<FVerseCodeModelValue> Held;

	FVerseCodeModelDefaultValue DefaultValue;

	/**
	 * Whether Held is the value the option was constructed with; false once Set made it. The writer takes a value held
	 * since construction to be the one the source spells and patches it in place, which holds for an option the reader
	 * built and not for one built by hand.
	 */
	bool bHeldSinceConstruction = false;
};

/**
 * A value of a tuple type, `tuple(a, b)`: one value per element type, in order, as `(x, y)` spells it. The number of
 * elements is the type's, so there is nothing to add or remove: each element is edited through its own mutators. As a
 * composite its elements are named by their position, "0", "1", as an array's are.
 */
class FVerseCodeModelTupleValue : public FVerseCodeModelCompositeValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Tuple;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	/** @param InDeclaredType	Invalid means a tuple of the elements' declared types. */
	UE_API FVerseCodeModelTupleValue(FPrivateToken, TArray<TSharedRef<FVerseCodeModelValue>> InElements, FVerseCodeModelType InDeclaredType = FVerseCodeModelType());

	UE_API virtual ~FVerseCodeModelTupleValue() override;

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	UE_API virtual int32 GetElementNum() const override;

	UE_API virtual TWeakPtr<const FVerseCodeModelValue> GetElementValue(int32 Index) const override;

	UE_API virtual TWeakPtr<FVerseCodeModelValue> GetMutableElementValue(int32 Index) override;

	UE_API virtual FName GetElementName(int32 Index) const override;

	UE_API virtual int32 GetElementIndex(FName Name) const override;

	/** `(x, y)` over the elements' displays. */
	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

	UE_API virtual bool IsModified() const override;

	UE_API virtual bool IsEdited() const override;

	/** A position step: the element's index. */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

	/**
	 * Whether the tuple can be written to Verse source: every element can be, and there are not exactly one, since
	 * nothing spells a tuple of one (`(x)` is x).
	 */
	UE_API bool CanInstantiate() const;

private:
	friend class FVerseCodeModelDefaultValue;

	friend struct UE::VerseCodeModel::FModelBuilder;

	TArray<TSharedRef<FVerseCodeModelValue>> Elements;
};

/**
 * A value of a map type, `[k]v`: entries of a key and a value, in the order the source writes them, `map{k => v}`.
 *
 * An entry is held as a tuple of its key and its value, `tuple(k, v)`, the pair Verse iterates a map as: its key is
 * element 0 and its value element 1, each edited through its own mutators. As a composite, the entries are named by
 * their position, "0", "1", as an array's elements are.
 *
 * Two entries may have equal keys: the compiler accepts it and the later entry is the one the map holds. The model keeps
 * such entries as the source writes them and does not merge or refuse them, so that reading and writing a file never
 * changes it behind the author's back.
 */
class FVerseCodeModelMapValue : public FVerseCodeModelCompositeValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Map;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	struct FEntry;

	/**
	 * @param InEntries			Each a tuple of a key and a value; taken as the entries the source spells, in its order.
	 * @param InDefaultEntry	What a new entry starts as: a tuple of a key and a value with nothing authored.
	 * @param InDeclaredType	Invalid means a map of the default entry's key and value types.
	 */
	UE_API FVerseCodeModelMapValue(FPrivateToken, TArray<TSharedRef<FVerseCodeModelTupleValue>> InEntries, FVerseCodeModelDefaultValue InDefaultEntry, FVerseCodeModelType InDeclaredType = FVerseCodeModelType());

	/**
	 * The value in a state it was saved in, for UE::VerseCodeModel::LoadedNodes: each entry with its rank among those the source has, and how many the source has.
	 * Nothing is checked, and an invalid InDeclaredType is kept as it is.
	 */
	FVerseCodeModelMapValue(FLoadedToken, TArray<FEntry> InEntries, FVerseCodeModelDefaultValue InDefaultEntry, int32 InSourceEntryNum, FVerseCodeModelType InDeclaredType);

	UE_API virtual ~FVerseCodeModelMapValue() override;

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	UE_API virtual int32 GetElementNum() const override;

	/** The entry at Index, a tuple of its key and its value. */
	UE_API virtual TWeakPtr<const FVerseCodeModelValue> GetElementValue(int32 Index) const override;

	UE_API virtual TWeakPtr<FVerseCodeModelValue> GetMutableElementValue(int32 Index) override;

	UE_API virtual FName GetElementName(int32 Index) const override;

	UE_API virtual int32 GetElementIndex(FName Name) const override;

	/** `map{k => v, ...}` over the keys' and values' displays. */
	UE_API virtual FString ToDisplayString() const override;

	/** Equal to a map with equal entries in the same order. */
	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

	UE_API virtual bool IsModified() const override;

	UE_API virtual bool IsEdited() const override;

	/** A position step: the entry's index. */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

	/** The key of the entry at Index; null for an index out of range. */
	UE_API TWeakPtr<const FVerseCodeModelValue> GetEntryKey(int32 Index) const;

	UE_API TWeakPtr<FVerseCodeModelValue> GetMutableEntryKey(int32 Index);

	/** The value of the entry at Index; null for an index out of range. */
	UE_API TWeakPtr<const FVerseCodeModelValue> GetEntryValue(int32 Index) const;

	UE_API TWeakPtr<FVerseCodeModelValue> GetMutableEntryValue(int32 Index);

	/** InsertEntry at the end. */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelTupleValue> AddEntry();

	/**
	 * A new entry at Index, made from the default entry, whose key may well equal another's until it is set. Index may be
	 * the entry count, to append. Refused for an index out of range and for a key or value type no archetype can spell.
	 */
	UE_API TVerseCodeModelNodeResult<FVerseCodeModelTupleValue> InsertEntry(int32 Index);

	UE_API FVerseCodeModelResult RemoveEntryAt(int32 Index);

	/** @param ToIndex	Where the entry ends up, counted after it is taken out. */
	UE_API FVerseCodeModelResult MoveEntry(int32 FromIndex, int32 ToIndex);

	/** What a new entry starts as: a tuple of a key and a value. */
	UE_API const FVerseCodeModelTupleValue& GetDefaultEntry() const;

	/** Whether every key and value can be written to Verse source. */
	UE_API bool CanInstantiate() const;

	struct FEntry
	{
		TSharedRef<FVerseCodeModelTupleValue> Pair;

		int32 SourceIndex = INDEX_NONE;
	};

private:
	friend class FVerseCodeModelDefaultValue;

	friend struct UE::VerseCodeModel::Private::FMapEntryAccess;

	friend struct UE::VerseCodeModel::FModelBuilder;

	/** Whether an entry was added, removed or moved, as an array's element. */
	bool IsRearranged() const;

	TArray<FEntry> Entries;

	FVerseCodeModelDefaultValue DefaultEntry;

	int32 SourceEntryNum = 0;
};
class FVerseCodeModelAssetValue : public FVerseCodeModelValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Asset;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	/** @param InDeclaredType	Invalid means the asset class itself. */
	UE_API FVerseCodeModelAssetValue(FPrivateToken, UE::Core::FVersePath InTypeVersePath, FString InObjectPath, FVerseCodeModelType InDeclaredType = FVerseCodeModelType());

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	/** The asset class, as in `MakeAsset(mesh, ...)`. */
	UE_API const UE::Core::FVersePath& GetTypeVersePath() const;

	UE_API const FString& GetObjectPath() const;

	/** Refused when what holds the value refuses the change; see FVerseCodeModelValue::Edit. */
	UE_API FVerseCodeModelResult SetObjectPath(FString InObjectPath);

	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	UE::Core::FVersePath TypeVersePath;

	FString ObjectPath;
};

/**
 * A value that names a definition rather than spelling one: `Kind:color_kind = color_kind.Red` names an enumerator,
 * `Child:subtype(state) = idle` names a class. What may be named is the declared type's to say; see
 * FVerseCodeModelQuery::GatherReferenceCandidates.
 */
class FVerseCodeModelReferenceValue : public FVerseCodeModelValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Reference;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	UE_API FVerseCodeModelReferenceValue(FPrivateToken, UE::Core::FVersePath InReferencedVersePath, FVerseCodeModelType InDeclaredType);

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	/** The enumerator or class named. */
	UE_API const UE::Core::FVersePath& GetReferencedVersePath() const;

	/** Refused when what holds the value refuses the change; see FVerseCodeModelValue::Edit. */
	UE_API FVerseCodeModelResult SetReferencedVersePath(UE::Core::FVersePath InReferencedVersePath);

	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	UE::Core::FVersePath ReferencedVersePath;
};

/**
 * An initializer the catalog has no value for, held as the expression it spells: `Inf`, `IdentityRotation()`,
 * `0.01 * (PiFloat / 180.0)`. The expression is the tree a function body is made of (see FVerseCodeModelExpr), read with
 * the same structure and text: a named constant is an identifier with the definition it resolved to, a call an
 * invocation with its callee and its arguments, arithmetic an operator over its operands.
 *
 * The tree is edited through its own mutators, as a body is, and this value takes the place of the owning function: the
 * expression is rendered and parsed as an initializer, by the parser alone, and a text the parser refuses reverts the
 * edit (see CheckInitializerText). What the names resolve to is the next build's to say. Unmodified, the source's
 * spelling is what a save writes; modified, the tree's rendering replaces it.
 *
 * Nothing is written to the running program: the member keeps what the last build computed until the next build.
 */
class FVerseCodeModelExpressionValue : public FVerseCodeModelValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Expression;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	/** @param InExpression	Taken as the value's own; it must be held by nothing else. */
	UE_API FVerseCodeModelExpressionValue(FPrivateToken, TSharedRef<FVerseCodeModelExpr> InExpression, FVerseCodeModelType InDeclaredType);

	UE_API virtual ~FVerseCodeModelExpressionValue() override;

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	UE_API TWeakPtr<const FVerseCodeModelExpr> GetExpression() const;

	/** The expression, for an edit through its own mutators, which this value validates. */
	UE_API TWeakPtr<FVerseCodeModelExpr> GetMutableExpression();

	/**
	 * Whether SetExpression would take InExpression: refused for a tree another node holds, and for one whose text is no
	 * initializer (see CheckInitializerText).
	 */
	UE_API FVerseCodeModelResult CanSetExpression(const FVerseCodeModelExpr& InExpression) const;

	/** Replaces the whole expression, as FVerseCodeModelExpr::ParseExprText reads one from text. Refused unless CanSetExpression. */
	UE_API FVerseCodeModelResult SetExpression(TSharedRef<FVerseCodeModelExpr> InExpression);

	/** The expression's Verse text: the source's spelling while unmodified, its rendering once edited. */
	UE_API virtual FString ToDisplayString() const override;

	/** As ToDisplayString: an expression always has a spelling. */
	UE_API virtual TOptional<FString> ToVerseText() const override;

	/** Equal to another expression value that spells the same text. */
	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

	/** Replaced since extraction, or edited through the expression's own mutators. */
	UE_API virtual bool IsModified() const override;

	UE_API virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const override;

	/** The implied Value slot, to the expression. */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

	/**
	 * Whether Text, parsed alone, spells one expression that can stand as a data member's initializer: not empty, not
	 * several statements, not a definition, an assignment, a `return` or a loop. What its names resolve to is not checked.
	 */
	UE_API static FVerseCodeModelResult CheckInitializerText(const FString& Text);

	/**
	 * The data definition the expression names, when it is that name and nothing more: a named constant, Inf,
	 * limits.Max. As the last build resolved it, or as NameDefinition set it since. Empty for any other expression,
	 * and for a name no build has resolved, as one read from text or edited by hand.
	 */
	UE_API UE::Core::FVersePath GetNamedDefinitionVersePath() const;

	/**
	 * Whether NameDefinition would take DefinitionVersePath: one of the constants FVerseCodeModelQuery::GatherConstantCandidates
	 * lists for the declared type from the class that holds this value. Refused for a value no class holds.
	 */
	UE_API FVerseCodeModelResult CanNameDefinition(const UE::Core::FVersePath& DefinitionVersePath) const;

	/**
	 * Makes the expression the name of the constant at DefinitionVersePath, spelled as the holding class reaches it
	 * (FVerseCodeModelText::SpellReference). A save spells it again through the same rules and adds the using it needs.
	 * Refused unless CanNameDefinition.
	 */
	UE_API FVerseCodeModelResult NameDefinition(const UE::Core::FVersePath& DefinitionVersePath);

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	/** The expression changed through its own mutator: validates its text as an initializer. False refuses the change. */
	bool HandleExpressionEdited() const;

	TSharedRef<FVerseCodeModelExpr> Expression;
};

class FVerseCodeModelUnsupportedValue : public FVerseCodeModelValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::Unsupported;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	/** @param InDeclaredType	What the declaration names, which may well be supported: a member whose type default the model has no value for. */
	UE_API FVerseCodeModelUnsupportedValue(FPrivateToken, FString InAstNodeName, FVerseCodeModelType InDeclaredType);

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	UE_API virtual FString ToDisplayString() const override;

	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

	UE_API const FString& GetAstNodeName() const { return AstNodeName; }

private:
	FString AstNodeName;
};

/**
 * A member an archetype does not write, which takes whatever its declaration gives it: a member a supertype declares, whose
 * default printed would read as the archetype's own opinion, or one whose default the program does not have (a digest spells
 * every default `external{}`, and a class with no object in the running program, as an attribute class, has nowhere else to
 * read its own from). Not a value the member holds. FVerseCodeModelArchetypeValue::AddMemberInitializer puts a value to write
 * in its place, starting from the type default held here.
 */
class FVerseCodeModelUnknownDefaultValue : public FVerseCodeModelValue
{
public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::UnknownDefault;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	/** @param InTypeDefault	A value of the declared type, which a member given an initializer starts from. */
	UE_API FVerseCodeModelUnknownDefaultValue(FPrivateToken, FVerseCodeModelDefaultValue InTypeDefault, FVerseCodeModelType InDeclaredType);

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	UE_API virtual FString ToDisplayString() const override;

	/** Equal to every other of its kind: none holds anything. */
	UE_API virtual bool Equals(const FVerseCodeModelValue& Other) const override;

private:
	friend class FVerseCodeModelArchetypeValue;

	friend class FVerseCodeModelDefaultValue;

	FVerseCodeModelDefaultValue TypeDefault;
};

template <typename TDerived, typename TValue, EVerseCodeModelNodeKind InKind>
bool TVerseCodeModelLiteralValue<TDerived, TValue, InKind>::Equals(const FVerseCodeModelValue& Other) const
{
	const TVerseCodeModelLiteralValue* OtherLiteral = CastNode<TDerived>(&Other);
	return OtherLiteral != nullptr && OtherLiteral->Value == Value;
}

template <typename TValueClass>
FVerseCodeModelResult FVerseCodeModelCompositeValue::TrySetElementValue(int32 Index, typename TValueClass::FValueType InValue)
{
	const TSharedPtr<FVerseCodeModelValue> Element = GetMutableElementValue(Index).Pin();
	if (!Element.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelValue", "NoElement", "There is no element {0}."), Index));
	}

	TValueClass* Existing = CastNode<TValueClass>(Element.Get());
	if (Existing == nullptr)
	{
		return FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelValue", "ElementOfAnotherKind", "Element {0} holds a different kind of value."), Index));
	}

	return Existing->SetValue(MoveTemp(InValue));
}

template <typename TValueClass>
FVerseCodeModelResult FVerseCodeModelCompositeValue::TrySetElementValueByName(FName Name, typename TValueClass::FValueType InValue)
{
	const int32 Index = GetElementIndex(Name);
	if (Index == INDEX_NONE)
	{
		return FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelValue", "NoElementNamed", "There is no element named '{0}'."), FText::FromName(Name)));
	}

	return TrySetElementValue<TValueClass>(Index, MoveTemp(InValue));
}

#undef UE_API
