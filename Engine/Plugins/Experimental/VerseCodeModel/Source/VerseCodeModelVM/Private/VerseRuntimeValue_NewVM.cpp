// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseRuntimeValueInternal.h"

// Not just WITH_VERSE_VM: a target can compile the new VM in beside the BPVM, and then the BPVM is the one running
// Verse, so VerseRuntimeValue_BPVM.cpp provides this and only it may.
#if WITH_VERSE_VM && !WITH_VERSE_BPVM

namespace UE::VerseCodeModelVM::Private
{

bool HasClassAccessors(const UVerseClass& Class, FName MemberName, const UE::Core::FVersePath& DeclaringType)
{
	// The Verse VM keeps accessors as VAccessor cells in the class's archetype chain on its heap, which
	// UVerseClass does not expose, so there is nothing here to ask.
	return false;
}

} // namespace UE::VerseCodeModelVM::Private

#endif // WITH_VERSE_VM && !WITH_VERSE_BPVM
