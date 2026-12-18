// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/FunctionFwd.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModelResult.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModelValue;

/** One `@attribute` written before a declaration. */
struct FVerseCodeModelAttribute
{
	/** What the source names: the constructor for `@name(...)`, the attribute class otherwise. */
	UE::Core::FVersePath VersePath;

	/** The attribute's class, whatever form it is written in. Empty for one a member's AddAttribute named, until a build reads it back. */
	UE::Core::FVersePath ClassVersePath;

	/** Only for `@name("...")`. */
	TOptional<FString> Argument;

	/**
	 * The attribute's arguments: an archetype of the attribute class for `@name{...}`, and on a class the constructor's
	 * parameter for `@name(...)`, or for a constructor of several a tuple of them, one element per parameter in order.
	 * Null for a bare `@name`, and for a member's `@name(...)`, which Argument holds.
	 * Edited through GetMutableAttributeValue of the class or member that holds the attribute.
	 */
	TSharedPtr<FVerseCodeModelValue> Value;

	/** Takes the place of the source's attribute of its class: a save writes it anew rather than patching the source's. */
	bool bReplacesSource = false;

	/**
	 * Whether Other is the same attribute written in the same form, with the same argument for `@name("...")`. The arguments
	 * of `@name{...}` are not compared: they are edited in place, and their own IsModified says whether they changed.
	 * Either path names the attribute: one a member's AddAttribute named has no class until a build reads it back.
	 */
	UE_API bool IsWrittenAs(const FVerseCodeModelAttribute& Other) const;
};

/**
 * The `@attribute`s of a class or of a member: the ones it holds, as the next save writes them, and the ones the source
 * writes, which that save patches from. An attribute is keyed by its class; a member's may also be named by its constructor.
 */
struct FVerseCodeModelAttributeList
{
	TArray<FVerseCodeModelAttribute> Attributes;

	/** What the source writes. Empty for a declaration no build has seen. */
	TArray<FVerseCodeModelAttribute> SourceAttributes;

	/** Both lists as a build reads them, so the next save has nothing to do about them. */
	UE_API void SetFromSource(TArray<FVerseCodeModelAttribute> InAttributes);

	UE_API void Reset();

	UE_API const FVerseCodeModelAttribute* FindOfClass(const UE::Core::FVersePath& AttributeClassVersePath) const;

	/** Whether one held is named AttributeVersePath, by its constructor or by its class. */
	UE_API bool HasNamed(const UE::Core::FVersePath& AttributeVersePath) const;

	/**
	 * Adds the attribute of AttributeClassVersePath: bare for null Arguments, `@name{...}` from a copy of them otherwise.
	 * One the source writes is put back as the source writes it, which Arguments are refused for, unless bReplaceSource:
	 * then the next save writes the new one anew in its place.
	 * The caller has checked that the owner may take the attribute and holds none of that class.
	 *
	 * @param OwnerText	The class or member the attribute goes on, for the reason of a refusal.
	 * @return			The entry added; null when refused, for the reason OutResult gives.
	 */
	UE_API FVerseCodeModelAttribute* Add(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedPtr<const FVerseCodeModelValue>& Arguments, const FText& OwnerText,
		FVerseCodeModelResult& OutResult, bool bReplaceSource = false);

	/**
	 * Adds `@name` or `@name("argument")` under the name given, a constructor's or a class's, without asking what its
	 * class is. With no argument, the one the source writes under that name is put back as the source writes it.
	 */
	UE_API void AddNamed(UE::Core::FVersePath AttributeVersePath, TOptional<FString> Argument);

	/** Takes out the attribute of that class; refused when none is held. */
	UE_API FVerseCodeModelResult RemoveOfClass(const UE::Core::FVersePath& AttributeClassVersePath, const FText& OwnerText);

	/**
	 * Takes out every attribute named AttributeVersePath, by its constructor or by its class. Refused when none is held,
	 * and for one the source writes whose class is not known.
	 */
	UE_API FVerseCodeModelResult RemoveNamed(const UE::Core::FVersePath& AttributeVersePath, const FText& OwnerText);

	/** The arguments of the attribute of that class, to edit in place; null for one that holds none and for one not held. */
	UE_API TWeakPtr<FVerseCodeModelValue> GetMutableValue(const UE::Core::FVersePath& AttributeClassVersePath) const;

	/** Whether a save has attributes to take out of the source, to put in, or arguments to patch. */
	UE_API bool IsChanged() const;

	/**
	 * Calls Visitor with the arguments of each attribute held that has some. The class or member that holds the list is
	 * their parent node: it unparents them before any change of the held attributes and parents them after it.
	 */
	UE_API void ForEachArgument(TFunctionRef<void(FVerseCodeModelValue&)> Visitor) const;

	/** Adds the arguments of each attribute held to OutChildren, for the holder's GetChildNodes. */
	UE_API void GetArgumentNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const;

	/**
	 * The step from the holder to the arguments of one of its attributes: `@name`, the attribute class's own name, owned
	 * by the attribute class, which no member can be named. Unset for a node that is not the arguments of an attribute held.
	 */
	UE_API TOptional<FVerseCodeModelNodeStep> GetStepToArgument(const FVerseCodeModelNode& Child) const;

	/**
	 * The arguments that Step names, for the holder's FindChild; null when it names none. A step with no owner, as a
	 * dotted string spells one, names the first attribute held whose class has that name.
	 */
	UE_API const FVerseCodeModelNode* FindArgument(const FVerseCodeModelNodeStep& Step) const;
};

#undef UE_API
