// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseRuntimeValueInternal.h"

#if WITH_VERSE_BPVM

#include "VerseVM/VVMVerseClass.h"

namespace UE::VerseCodeModelVM::Private
{

/** Asked of the accessor map itself: it is keyed by the var's property name, but a var behind accessors has no property to find. */
bool HasClassAccessors(const UVerseClass& Class, FName MemberName, const UE::Core::FVersePath& DeclaringType)
{
	const FString MemberText = MemberName.ToString();

	bool bHasPlainMatch = false;
	bool bHasDeclaredMatch = false;
	Class.ForEachClassInHierarchy(
		[&MemberText, &DeclaringType, &bHasPlainMatch, &bHasDeclaredMatch](const UVerseClass* Ancestor)
		{
			for (const TPair<FName, FVerseClassVarAccessors>& Accessors : Ancestor->VarAccessors)
			{
				switch (MatchVerseMemberName(Accessors.Key, MemberText, DeclaringType))
				{
				case EMemberNameMatch::Declared:
					bHasDeclaredMatch = true;
					return false;

				case EMemberNameMatch::Plain:
					bHasPlainMatch = true;
					break;

				default:
					break;
				}
			}

			return true;
		});

	return bHasDeclaredMatch || bHasPlainMatch;
}

} // namespace UE::VerseCodeModelVM::Private

#endif // WITH_VERSE_BPVM
