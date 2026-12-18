// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelAttribute.h"

#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelAttribute"

namespace UE::VerseCodeModel::Private
{
	/** The same attribute with a value of its own, so editing one leaves the other as it was. */
	static FVerseCodeModelAttribute CopyAttribute(const FVerseCodeModelAttribute& Attribute)
	{
		FVerseCodeModelAttribute Copy = Attribute;
		if (Attribute.Value.IsValid())
		{
			Copy.Value = FVerseCodeModelDefaultValue(Attribute.Value.ToSharedRef()).MakeInstance();
		}
		return Copy;
	}

	static bool IsAttributeNamed(const FVerseCodeModelAttribute& Attribute, const UE::Core::FVersePath& AttributeVersePath)
	{
		return Attribute.VersePath == AttributeVersePath || Attribute.ClassVersePath == AttributeVersePath;
	}

	static FVerseCodeModelNodeStep MakeArgumentStep(const FVerseCodeModelAttribute& Attribute)
	{
		const UE::Core::FVersePath& AttributeClassVersePath = Attribute.ClassVersePath.IsValid() ? Attribute.ClassVersePath : Attribute.VersePath;

		FVerseCodeModelNodeStep Step;
		Step.Slot = FName(*(TEXT("@") + GetVersePathLeaf(AttributeClassVersePath)));
		Step.OwnerTypeVersePath = AttributeClassVersePath;
		return Step;
	}
}

bool FVerseCodeModelAttribute::IsWrittenAs(const FVerseCodeModelAttribute& Other) const
{
	const bool bIsSameAttribute = VersePath == Other.VersePath
		|| (ClassVersePath.IsValid() && (ClassVersePath == Other.ClassVersePath || ClassVersePath == Other.VersePath))
		|| (Other.ClassVersePath.IsValid() && Other.ClassVersePath == VersePath);

	return bIsSameAttribute
		&& Argument.IsSet() == Other.Argument.IsSet()
		&& (!Argument.IsSet() || Argument->Equals(*Other.Argument, ESearchCase::CaseSensitive))
		&& Value.IsValid() == Other.Value.IsValid()
		&& bReplacesSource == Other.bReplacesSource;
}

void FVerseCodeModelAttributeList::SetFromSource(TArray<FVerseCodeModelAttribute> InAttributes)
{
	SourceAttributes.Reset(InAttributes.Num());
	for (const FVerseCodeModelAttribute& Attribute : InAttributes)
	{
		SourceAttributes.Add(UE::VerseCodeModel::Private::CopyAttribute(Attribute));
	}
	Attributes = MoveTemp(InAttributes);
}

void FVerseCodeModelAttributeList::Reset()
{
	Attributes.Reset();
	SourceAttributes.Reset();
}

const FVerseCodeModelAttribute* FVerseCodeModelAttributeList::FindOfClass(const UE::Core::FVersePath& AttributeClassVersePath) const
{
	return Attributes.FindByPredicate([&AttributeClassVersePath](const FVerseCodeModelAttribute& Attribute)
		{
			return Attribute.ClassVersePath == AttributeClassVersePath;
		});
}

bool FVerseCodeModelAttributeList::HasNamed(const UE::Core::FVersePath& AttributeVersePath) const
{
	return Attributes.ContainsByPredicate([&AttributeVersePath](const FVerseCodeModelAttribute& Attribute)
		{
			return UE::VerseCodeModel::Private::IsAttributeNamed(Attribute, AttributeVersePath);
		});
}

FVerseCodeModelAttribute* FVerseCodeModelAttributeList::Add(const UE::Core::FVersePath& AttributeClassVersePath, const TSharedPtr<const FVerseCodeModelValue>& Arguments, const FText& OwnerText,
	FVerseCodeModelResult& OutResult, bool bReplaceSource)
{
	const FVerseCodeModelAttribute* SourceAttribute = SourceAttributes.FindByPredicate([&AttributeClassVersePath](const FVerseCodeModelAttribute& Attribute)
		{
			return Attribute.ClassVersePath == AttributeClassVersePath;
		});
	// A bare replacement for a bare source attribute is written as the source writes it: nothing to replace.
	const bool bWrittenAsSource = SourceAttribute != nullptr && !Arguments.IsValid()
		&& !SourceAttribute->Value.IsValid() && !SourceAttribute->Argument.IsSet();
	if (SourceAttribute != nullptr && (!bReplaceSource || bWrittenAsSource))
	{
		// The writer patches the source's arguments in place, from edits to the value it read them as; a value made apart
		// from them has nothing to patch from.
		if (Arguments.IsValid())
		{
			OutResult = FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeWrittenInSource", "'{0}' already writes '{1}' in the source: put it back without arguments, then edit the ones it has."), OwnerText, AttributeClassVersePath.AsText()));
			return nullptr;
		}

		// Removed since the build and put back: restore the source's own entry, in whatever form and with whatever arguments
		// it writes, so the owner is left as it was.
		return &Attributes.Add_GetRef(UE::VerseCodeModel::Private::CopyAttribute(*SourceAttribute));
	}

	const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Arguments.Get());
	if (Arguments.IsValid() && (Archetype == nullptr || Archetype->GetTypeVersePath() != AttributeClassVersePath))
	{
		OutResult = FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeArgumentsNotArchetype", "The arguments of '{0}' on '{1}' have to be an archetype of it, as `@name`{...`}` writes them."), AttributeClassVersePath.AsText(), OwnerText));
		return nullptr;
	}

	FVerseCodeModelAttribute& Attribute = Attributes.AddDefaulted_GetRef();
	Attribute.VersePath = AttributeClassVersePath;
	Attribute.ClassVersePath = AttributeClassVersePath;
	if (Arguments.IsValid())
	{
		Attribute.Value = FVerseCodeModelDefaultValue(Arguments.ToSharedRef()).MakeInstance();
	}
	Attribute.bReplacesSource = SourceAttribute != nullptr;
	return &Attribute;
}

void FVerseCodeModelAttributeList::AddNamed(UE::Core::FVersePath AttributeVersePath, TOptional<FString> Argument)
{
	const auto IsNamed = [&AttributeVersePath](const FVerseCodeModelAttribute& Attribute)
	{
		return UE::VerseCodeModel::Private::IsAttributeNamed(Attribute, AttributeVersePath);
	};

	// Removed since the build and put back: the source's own entry, in whatever form and with whatever arguments it writes.
	const FVerseCodeModelAttribute* SourceAttribute = !Argument.IsSet() ? SourceAttributes.FindByPredicate(IsNamed) : nullptr;
	if (SourceAttribute != nullptr && !Attributes.ContainsByPredicate(IsNamed))
	{
		Attributes.Add(UE::VerseCodeModel::Private::CopyAttribute(*SourceAttribute));
		return;
	}

	FVerseCodeModelAttribute& Attribute = Attributes.AddDefaulted_GetRef();
	Attribute.VersePath = MoveTemp(AttributeVersePath);
	Attribute.Argument = MoveTemp(Argument);
}

FVerseCodeModelResult FVerseCodeModelAttributeList::RemoveOfClass(const UE::Core::FVersePath& AttributeClassVersePath, const FText& OwnerText)
{
	const int32 Index = Attributes.IndexOfByPredicate([&AttributeClassVersePath](const FVerseCodeModelAttribute& Attribute)
		{
			return Attribute.ClassVersePath == AttributeClassVersePath;
		});
	if (Index == INDEX_NONE)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeNotThere", "'{0}' does not have '{1}'."), OwnerText, AttributeClassVersePath.AsText()));
	}

	Attributes.RemoveAt(Index);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelAttributeList::RemoveNamed(const UE::Core::FVersePath& AttributeVersePath, const FText& OwnerText)
{
	// Pass by value, the path may be one of the attributes RemoveAll destroys.
	const auto IsNamed = [AttributeVersePath](const FVerseCodeModelAttribute& Attribute)
	{
		return UE::VerseCodeModel::Private::IsAttributeNamed(Attribute, AttributeVersePath);
	};

	// Trap: a save finds the attribute to take out of the source by its class, so one the source writes with no class known
	// would fail the save of the whole class.
	const bool bIsInSourceWithNoClass = SourceAttributes.ContainsByPredicate([&IsNamed](const FVerseCodeModelAttribute& SourceAttribute)
		{
			return IsNamed(SourceAttribute) && !SourceAttribute.ClassVersePath.IsValid();
		});
	if (bIsInSourceWithNoClass)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeClassUnknown", "'{0}' keeps an attribute the source writes and the model knows no class of, which a save could not take out."), OwnerText));
	}

	if (Attributes.RemoveAll(IsNamed) == 0)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AttributeNotThere", "'{0}' does not have '{1}'."), OwnerText, AttributeVersePath.AsText()));
	}

	return FVerseCodeModelResult::Ok();
}

TWeakPtr<FVerseCodeModelValue> FVerseCodeModelAttributeList::GetMutableValue(const UE::Core::FVersePath& AttributeClassVersePath) const
{
	const FVerseCodeModelAttribute* Attribute = FindOfClass(AttributeClassVersePath);
	if (Attribute == nullptr)
	{
		return nullptr;
	}

	return Attribute->Value;
}

bool FVerseCodeModelAttributeList::IsChanged() const
{
	// Matched one against the other, as the writer patches them: the order the lists hold them in is not written.
	const auto HasAllOf = [](const TArray<FVerseCodeModelAttribute>& Held, const TArray<FVerseCodeModelAttribute>& Wanted)
	{
		for (const FVerseCodeModelAttribute& Attribute : Wanted)
		{
			const bool bIsHeld = Held.ContainsByPredicate([&Attribute](const FVerseCodeModelAttribute& Candidate)
				{
					return Candidate.IsWrittenAs(Attribute);
				});
			if (!bIsHeld)
			{
				return false;
			}
		}
		return true;
	};

	if (!HasAllOf(SourceAttributes, Attributes) || !HasAllOf(Attributes, SourceAttributes))
	{
		return true;
	}

	return Attributes.ContainsByPredicate([](const FVerseCodeModelAttribute& Attribute)
		{
			return Attribute.Value.IsValid() && Attribute.Value->IsModified();
		});
}

void FVerseCodeModelAttributeList::ForEachArgument(TFunctionRef<void(FVerseCodeModelValue&)> Visitor) const
{
	for (const FVerseCodeModelAttribute& Attribute : Attributes)
	{
		if (Attribute.Value.IsValid())
		{
			Visitor(*Attribute.Value);
		}
	}
}

void FVerseCodeModelAttributeList::GetArgumentNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const
{
	for (const FVerseCodeModelAttribute& Attribute : Attributes)
	{
		if (Attribute.Value.IsValid())
		{
			OutChildren.Add(Attribute.Value.Get());
		}
	}
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelAttributeList::GetStepToArgument(const FVerseCodeModelNode& Child) const
{
	for (const FVerseCodeModelAttribute& Attribute : Attributes)
	{
		if (Attribute.Value.Get() == &Child)
		{
			return UE::VerseCodeModel::Private::MakeArgumentStep(Attribute);
		}
	}

	return TOptional<FVerseCodeModelNodeStep>();
}

const FVerseCodeModelNode* FVerseCodeModelAttributeList::FindArgument(const FVerseCodeModelNodeStep& Step) const
{
	for (const FVerseCodeModelAttribute& Attribute : Attributes)
	{
		if (Attribute.Value.IsValid() && UE::VerseCodeModel::Private::MakeArgumentStep(Attribute).Matches(Step))
		{
			return Attribute.Value.Get();
		}
	}

	return nullptr;
}

#undef LOCTEXT_NAMESPACE
