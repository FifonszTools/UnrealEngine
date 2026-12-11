// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseVM/VVMNativeFunction.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseFunction.h"

#if WITH_VERSE_BPVM
FVerseFunction::FVerseFunction(verse::FExecutionContext ExecContext, UObject* InContext, FUtf8StringView DecoratedFunctionName)
	: FVerseFunction(InContext, FName(Verse::Names::Private::EncodeName(DecoratedFunctionName)))
{
}

void FVerseFunction::AppendDiagnosticString(FUtf8StringBuilderBase& Builder, uint32 RecursionDepth) const
{
	Value.AppendDiagnosticString(Builder, RecursionDepth);
}
#endif

#if WITH_VERSE_VM_LAYOUT
bool FVerseFunction::IsValid() const
{
	return Function.Get() && Function->Self.Get();
}

UObject* FVerseFunction::GetUObject() const
{
	V_DIE_UNLESS(Function);
	return Function->Self.Get().AsUObject();
}

bool FVerseFunction::CanBeCalledFromPredicts() const
{
	if (Function)
	{
		if (UObject* AsUObject = Function->Self.Get().ExtractUObject())
		{
			if (UVerseClass* VerseClass = Cast<UVerseClass>(AsUObject->GetClass()))
			{
				return VerseClass->CanMemberFunctionBeCalledFromPredicts(GetUFunctionName());
			}
		}
	}
	return false;
}
#endif
