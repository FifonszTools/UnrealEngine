// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StringView.h"
#include "CoreTypes.h"
#include "HAL/PreprocessorHelpers.h"
#include "Online/Trace/OnlineTracingConfig.h"
#include "Online/Trace/TraceLiteral.h"
#include "Online/Trace/TraceNameCacheWord.h"

#include <atomic>

namespace UE::Online::Trace
{

class FTraceNameCache;

namespace Private
{
	class FTraceScopeRegistry;
}

/**
 * The area a span belongs to, like a log category, enabled or disabled as a whole. Define one with
 * UE_ONLINE_TRACE_DEFINE_SCOPE: it is built at compile time, listed for providers when its module loads, and
 * stays disabled until the installed provider enables it.
 */
class FTraceScope
{
public:
	template <int32 NameSize>
	consteval explicit FTraceScope(const ANSICHAR (&InName)[NameSize])
		: Name(InName, NameSize - 1)
	{
		Private::CheckTraceScopeName(InName, NameSize - 1);
	}

	FTraceScope(const FTraceScope&) = delete;
	FTraceScope& operator=(const FTraceScope&) = delete;

	/** The name providers and configuration know the scope by: letters, digits, '.', '_' and '-' only. */
	constexpr FAnsiStringView GetName() const
	{
		return Name;
	}

	/** True while the installed provider wants spans from this scope. */
	bool IsEnabled() const
	{
		return bEnabled.load(std::memory_order_relaxed);
	}

private:
	friend class Private::FTraceScopeRegistry;
	friend FTraceNameCache;
#if UE_ONLINE_TRACING_TEST_SEAMS
	friend struct FTraceNameCacheWordTestAccess;
#endif

	std::atomic<bool> bEnabled = false;
	/** The next registered scope; guarded by the registry. */
	FTraceScope* NextRegistered = nullptr;
	FAnsiStringView Name;
	/** The registry id this scope's name was last given. */
	FTraceNameCacheWord NameCacheWord;
};

namespace Private
{

inline namespace UE_ONLINE_TRACE_ENABLED_NAMESPACE
{

/**
 * Lists a scope for providers while its module is loaded. Created by UE_ONLINE_TRACE_DEFINE_SCOPE; tests may create
 * one directly. Its namespace is named after UE_ONLINE_TRACING_ENABLED and the interface defines it only for its own
 * value, so a module that defines a scope with the other value fails to link.
 */
class FTraceScopeRegistration
{
public:
	ONLINETRACINGINTERFACE_API explicit FTraceScopeRegistration(FTraceScope& InScope);
	ONLINETRACINGINTERFACE_API ~FTraceScopeRegistration();

	FTraceScopeRegistration(const FTraceScopeRegistration&) = delete;
	FTraceScopeRegistration& operator=(const FTraceScopeRegistration&) = delete;

private:
	FTraceScope& Scope;
	/** False when the registry refused the scope, which this registration then leaves alone. */
	bool bRegistered;
};

} // UE_ONLINE_TRACE_ENABLED_NAMESPACE

} // Private

} // UE::Online::Trace

/** Declares a scope defined in a .cpp with UE_ONLINE_TRACE_DEFINE_SCOPE. Api is the module's API macro. */
#define UE_ONLINE_TRACE_DECLARE_SCOPE_EXTERN(Api, Scope) \
	extern Api ::UE::Online::Trace::FTraceScope Scope

/**
 * Defines a scope. Scope is a plain identifier, defined at namespace scope in one .cpp that includes its
 * UE_ONLINE_TRACE_DECLARE_SCOPE_EXTERN, in the same namespace. Name is a plain string literal, such as "Profile",
 * checked at compile time. The scope stays disabled until its registration runs during static initialization, so
 * spans started before then are not recorded.
 */
#define UE_ONLINE_TRACE_DEFINE_SCOPE(Scope, Name) \
	constinit ::UE::Online::Trace::FTraceScope Scope(Name); \
	static const ::UE::Online::Trace::Private::FTraceScopeRegistration UE_JOIN(Scope, _OnlineTraceRegistration)(Scope)
