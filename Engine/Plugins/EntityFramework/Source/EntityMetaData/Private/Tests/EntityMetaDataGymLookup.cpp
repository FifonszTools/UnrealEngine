// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/EntityMetaDataGymLookup.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Entity.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "EntityNameHelpers.h"
#include "Misc/StringBuilder.h"

namespace UE::EntityMetaData
{

using Tests::GymLookup::BaseNameOf;

FName Tests::GymLookup::BaseNameOf(FName InName)
{
	return UE::EntityNameHelpers::GetEntityNameWithoutGuid(InName);
}

/**
 * BaseNameOf for one component of an object path, which carries the suffix as text.
 *
 * The suffix lives in the FName's number as well as in its string (MakeUniversallyUniqueObjectName), so the component
 * has to go back through FName rather than be trimmed as a string: the number is what marks the name as universally
 * unique in the first place.
 */
static FName BaseNameOfPathComponent(const FString& InComponent)
{
	// FName's string constructor splits a trailing "_<number>" back into the name's number, which is where the marker
	// bit that identifies a universally unique name lives. Without that round trip the name reads as an ordinary one
	// and nothing would be stripped.
	return BaseNameOf(FName(*InComponent));
}

FString Tests::GymLookup::DescribeBaseNamePath(TConstArrayView<FName> InBaseNames)
{
	TStringBuilder<128> Out;
	for (const FName BaseName : InBaseNames)
	{
		if (Out.Len() > 0)
		{
			Out << TEXT(".");
		}
		Out << BaseName;
	}

	return Out.Len() > 0 ? FString(Out.ToString()) : FString(TEXT("<root>"));
}

verse::entity* Tests::GymLookup::FindChildEntity(TNotNull<const verse::entity*> InParent, FName InBaseName)
{
	for (TNonNullPtr<verse::entity> Child : InParent->GetEntities())
	{
		if (BaseNameOf(Child->GetFName()) == InBaseName)
		{
			return Child;
		}
	}

	return nullptr;
}

UE::EntityMetaData::FEntityMetaDataId Tests::GymLookup::FindChildRecord(const UE::EntityMetaData::FEntityMetaDataStore& InStore, UE::EntityMetaData::FEntityMetaDataId InParent, FName InBaseName)
{
	UE::EntityMetaData::FEntityMetaDataId Found;
	if (!InStore.IsValid(InParent))
	{
		return Found;
	}

	InStore.ForEachChild(InParent, [&InStore, &Found, InBaseName](UE::EntityMetaData::FEntityMetaDataId Child)
	{
		if (!Found.IsSet() && BaseNameOf(InStore.GetRecord(Child).Name) == InBaseName)
		{
			Found = Child;
		}
	});
	return Found;
}

UE::EntityMetaData::FEntityMetaDataId Tests::GymLookup::FindRecord(const UE::EntityMetaData::FEntityMetaDataStore& InStore, TConstArrayView<FName> InBaseNames)
{
	UE::EntityMetaData::FEntityMetaDataId Found;
	if (InBaseNames.IsEmpty())
	{
		return Found;
	}

	InStore.ForEachRoot([&InStore, &Found, InBaseNames](UE::EntityMetaData::FEntityMetaDataId Root)
	{
		if (Found.IsSet())
		{
			return;
		}

		UE::EntityMetaData::FEntityMetaDataId Current = Root;
		for (const FName BaseName : InBaseNames)
		{
			Current = FindChildRecord(InStore, Current, BaseName);
			if (!Current.IsSet())
			{
				break;
			}
		}
		Found = Current;
	});
	return Found;
}

UE::EntityMetaData::Read::FResolvedEntityId Tests::GymLookup::FindResolvedChild(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InParent, FName InBaseName)
{
	UE::EntityMetaData::Read::FResolvedEntityId Found;
	InTree.ForEachChild(InParent, [&InTree, InBaseName, &Found](UE::EntityMetaData::Read::FResolvedEntityId Child)
	{
		if (!Found.IsSet() && BaseNameOf(InTree.GetName(Child)) == InBaseName)
		{
			Found = Child;
		}
	});
	return Found;
}

UE::EntityMetaData::Read::FResolvedEntityId Tests::GymLookup::FindNode(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, TConstArrayView<FName> InBaseNames)
{
	UE::EntityMetaData::Read::FResolvedEntityId Found;
	if (InBaseNames.IsEmpty())
	{
		return Found;
	}
	InTree.ForEachRoot([&InTree, InBaseNames, &Found](UE::EntityMetaData::Read::FResolvedEntityId Root)
	{
		if (Found.IsSet())
		{
			return;
		}
		UE::EntityMetaData::Read::FResolvedEntityId Current = Root;
		for (const FName BaseName : InBaseNames)
		{
			Current = FindResolvedChild(InTree, Current, BaseName);
			if (!Current.IsSet())
			{
				break;
			}
		}
		Found = Current;
	});
	return Found;
}

bool Tests::GymLookup::PathEndsWithBaseNames(const FString& InObjectPath, TConstArrayView<FName> InBaseNames)
{
	if (InBaseNames.IsEmpty())
	{
		return false;
	}

	// An object path reads Package.Asset:Sub.Sub, so ':' separates a level of the hierarchy exactly as '.' does and
	// both have to split.
	TArray<FString> Components;
	InObjectPath.Replace(TEXT(":"), TEXT(".")).ParseIntoArray(Components, TEXT("."), /*InCullEmpty*/ true);

	if (Components.Num() < InBaseNames.Num())
	{
		return false;
	}

	const int32 First = Components.Num() - InBaseNames.Num();
	for (int32 Offset = 0; Offset < InBaseNames.Num(); ++Offset)
	{
		if (BaseNameOfPathComponent(Components[First + Offset]) != InBaseNames[Offset])
		{
			return false;
		}
	}

	return true;
}

} // namespace UE::EntityMetaData

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
