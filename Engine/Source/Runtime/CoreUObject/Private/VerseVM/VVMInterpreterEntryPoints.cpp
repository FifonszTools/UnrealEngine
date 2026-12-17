// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "VVMInterpreter.h"

namespace Verse
{

// This is used as a special PC to get the interpreter to break out of its loop.
COREUOBJECT_API FOpErr StopInterpreterSentry;
// This is used as a special PC to get the interpreter to throw a runtime error from the watchdog.
FOpErr ThrowRuntimeErrorSentry;

bool ShouldTrace()
{
	return CVarTrace.GetValueOnAnyThread() && GetTraceFuncList().IsEmpty();
}

AUTORTFM_DISABLE bool ShouldTrace(VProcedure& Procedure)
{
	const TArray<FString>& FuncList = GetTraceFuncList();
	if (FuncList.IsEmpty() || FuncList.Contains(Procedure.Name->AsString()))
	{
		return true;
	}
	return false;
}

FOpResult VFunction::InvokeWithSelf(FRunningContext Context, VValue InSelf, const Args& Arguments, TArrayView<TWriteBarrier<VUniqueString>> NamedArgs, TArrayView<VValue> NamedArgVals, bool bRequireConcreteEffectToken)
{
	return FInterpreter::InvokeWithSelf(Context, *this, InSelf, Arguments, NamedArgs, NamedArgVals, bRequireConcreteEffectToken);
}

FOpResult VFunction::InvokeWithSelf(FRunningContext Context, VValue InSelf, VValue Argument, TWriteBarrier<VUniqueString>* NamedArg)
{
	if (NamedArg)
	{
		TArray<TWriteBarrier<VUniqueString>> NamedArgs{*NamedArg};
		Args NamedArgVals{Argument};
		return FInterpreter::InvokeWithSelf(Context, *this, InSelf, VFunction::Args{Argument}, NamedArgs, NamedArgVals);
	}
	return FInterpreter::InvokeWithSelf(Context, *this, InSelf, VFunction::Args{Argument});
}

FOpResult VFunction::Spawn(FRunningContext Context, const Args& Arguments, TArrayView<TWriteBarrier<VUniqueString>> NamedArgs, TArrayView<VValue> NamedArgVals)
{
	return FInterpreter::Spawn(Context, *this, Arguments, NamedArgs, NamedArgVals);
}

FOpResult::EKind VTask::Resume(FRunningContext Context, VValue ResumeArgument)
{
	return FInterpreter::Resume(Context, ResumeArgument, *this);
}

FOpResult::EKind VTask::Unwind(FRunningContext Context)
{
	return FInterpreter::Unwind(Context, *this);
}

void FContextImpl::GetCurrentPC(FOp*& OutPC, VFrame*& OutFrame, VTask*& OutTask)
{
	if (_CurrentInterpreter)
	{
		_CurrentInterpreter->GetCurrentPC(OutPC, OutFrame, OutTask);
	}
	else
	{
		OutPC = nullptr;
		OutFrame = nullptr;
		OutTask = nullptr;
	}
}

} // namespace Verse
#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)
