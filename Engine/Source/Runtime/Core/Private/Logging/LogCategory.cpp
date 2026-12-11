// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Logging/LogCategory.h"

#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "HAL/PlatformMisc.h"
#include "Logging/LogSubcategory.h"
#include "Logging/LogSuppressionImplementation.h"
#include "Logging/LogSuppressionInterface.h"
#include "Logging/LogTrace.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CoreDelegates.h"
#include "Misc/OutputDeviceRedirector.h"

#if !UE_BUILD_SHIPPING && !NO_LOGGING
namespace UE::Logging::Private
{

namespace
{

bool IsBadLogCategoryName(FName Name)
{
	const FNameBuilder NameBuilder(Name);
	const FStringView NameView = NameBuilder.ToView();
	return IsLogCommandKeyword(NameView) || CheckLogCategoryContainsBannedChar(NameView);
}

} // namespace

} // UE::Logging::Private
#endif // !UE_BUILD_SHIPPING && !NO_LOGGING

FLogCategoryBase::FLogCategoryBase(const FLogCategoryName& InCategoryName, ELogVerbosity::Type InDefaultVerbosity, ELogVerbosity::Type InCompileTimeVerbosity)
	: FLogCategoryBase(InCategoryName, InDefaultVerbosity, InCompileTimeVerbosity, UE::Logging::Private::FUncheckedNameTag())
{
#if !UE_BUILD_SHIPPING && !NO_LOGGING
	// A category with nothing compiled in never registers, so no Log command needs to address it.
	if (CompileTimeVerbosity > ELogVerbosity::NoLogging)
	{
		const FName Name(CategoryName);
		if (UE::Logging::Private::IsBadLogCategoryName(Name))
		{
			UE::Logging::Private::FLogSuppressionImplementation::ReportBadCategoryName(Name);
		}
	}
#endif // !UE_BUILD_SHIPPING && !NO_LOGGING
}

FORCENOINLINE FLogCategoryBase::FLogCategoryBase(const TCHAR* InCategoryName, ELogVerbosity::Type InDefaultVerbosity, ELogVerbosity::Type InCompileTimeVerbosity)
	: FLogCategoryBase(FLogCategoryName{InCategoryName}, InDefaultVerbosity, InCompileTimeVerbosity)
{
}

FLogCategoryBase::FLogCategoryBase(const FLogCategoryName& InCategoryName, ELogVerbosity::Type InDefaultVerbosity,
	ELogVerbosity::Type InCompileTimeVerbosity, UE::Logging::Private::FUncheckedNameTag)
	: DefaultVerbosity(InDefaultVerbosity)
	, CompileTimeVerbosity(InCompileTimeVerbosity)
	, CategoryName(InCategoryName)
#if LOGTRACE_ENABLED
	, TraceId(FLogTrace::AllocateTraceId())
#endif
{
	TRACE_LOG_CATEGORY(this, *CategoryName.ToString(), InDefaultVerbosity);
	ResetFromDefault();
	if (CompileTimeVerbosity > ELogVerbosity::NoLogging)
	{
		FLogSuppressionInterface::Get().AssociateSuppress(this);
	}
	checkSlow(!(Verbosity & ELogVerbosity::BreakOnLog)); // this bit is factored out of this variable, always
}

FORCENOINLINE FLogCategoryBase::FLogCategoryBase(const ANSICHAR* InCategoryName, ELogVerbosity::Type InDefaultVerbosity,
	ELogVerbosity::Type InCompileTimeVerbosity, UE::Logging::Private::FUncheckedNameTag Tag)
	: FLogCategoryBase(FLogCategoryName{InCategoryName}, InDefaultVerbosity, InCompileTimeVerbosity, Tag)
{
}

FLogCategoryBase::~FLogCategoryBase()
{
	checkSlow(!(Verbosity & ELogVerbosity::BreakOnLog)); // this bit is factored out of this variable, always
	if (CompileTimeVerbosity > ELogVerbosity::NoLogging)
	{
		if (FLogSuppressionInterface* Singleton = FLogSuppressionInterface::TryGet())
		{
			Singleton->DisassociateSuppress(this);
		}
	}
}

void FLogCategoryBase::SetVerbosity(ELogVerbosity::Type InNewVerbosity)
{
	const ELogVerbosity::Type OldVerbosity = Verbosity;
	const ELogVerbosity::Type NewVerbosity = (ELogVerbosity::Type)(InNewVerbosity & ELogVerbosity::VerbosityMask);
	// regularize the verbosity to be at most whatever we were compiled with
	if (ensureMsgf(NewVerbosity <= CompileTimeVerbosity, TEXT("Log category '%s' tried to set verbosity (%s) higher than its compile-time verbosity level (%s)"), *GetCategoryName().ToString(), ToString(NewVerbosity), ToString(CompileTimeVerbosity)))
	{
		Verbosity = NewVerbosity;
	}
	else
	{
		Verbosity = CompileTimeVerbosity;
	}
	DebugBreakOnLog = !!(InNewVerbosity & ELogVerbosity::BreakOnLog);
	checkSlow(!(Verbosity & ELogVerbosity::BreakOnLog)); // this bit is factored out of this variable, always

	if (OldVerbosity != Verbosity)
	{
		FCoreDelegates::OnLogVerbosityChanged.Broadcast(GetCategoryName(), OldVerbosity, Verbosity);
	}
}

void FLogCategoryBase::ResetFromDefault()
{
	// regularize the default verbosity to be at most whatever we were compiled with
	SetVerbosity(ELogVerbosity::Type(DefaultVerbosity));
}


void FLogCategoryBase::PostTrigger(ELogVerbosity::Type VerbosityLevel) const
{
	checkSlow(!(Verbosity & ELogVerbosity::BreakOnLog)); // this bit is factored out of this variable, always
	check(VerbosityLevel <= CompileTimeVerbosity); // we should have never gotten here, the compile-time version should ALWAYS be checked first
	if (DebugBreakOnLog || (VerbosityLevel & ELogVerbosity::BreakOnLog))  // we break if either the suppression level on this message is set to break or this log statement is set to break
	{
		GLog->FlushThreadedLogs();
		DebugBreakOnLog = false; // toggle this off automatically
		UE_DEBUG_BREAK();
	}
}
