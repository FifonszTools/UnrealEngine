// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UINavigation.h"

#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "Containers/Array.h"
#include "Dom/JsonObject.h"
#include "Templates/Tuple.h"

namespace UE::A2UI
{

namespace NavigationPrivate
{
	/** The navigators the scopes set, innermost last. Game thread only, as the panels and actions setting them are. */
	TArray<FA2UINavigate>& GetScopedNavigators()
	{
		static TArray<FA2UINavigate> Navigators;
		return Navigators;
	}

	TArray<TPair<FName, FA2UINavigate>>& GetFallbackNavigators()
	{
		static TArray<TPair<FName, FA2UINavigate>> Navigators;
		return Navigators;
	}
}

bool NavigateTo(const FString& Path, FString& OutError)
{
	OutError.Reset();
	if (Path.IsEmpty())
	{
		OutError = TEXT("Navigate To needs a path.");
		return false;
	}

	TArray<FA2UINavigate>& Scoped = NavigationPrivate::GetScopedNavigators();
	if (!Scoped.IsEmpty())
	{
		// Copied: the navigation can open or close panels, which push and pop scopes of their own.
		const FA2UINavigate Navigate = Scoped.Last();
		const bool bNavigated = Navigate(Path, OutError);
		if (!bNavigated && OutError.IsEmpty())
		{
			OutError = FString::Printf(TEXT("Could not navigate to '%s'."), *Path);
		}
		return bNavigated;
	}
	return NavigateWithFallback(Path, OutError);
}

bool NavigateWithFallback(const FString& Path, FString& OutError)
{
	OutError.Reset();
	// Copied: a navigator can register or unregister navigators while it runs.
	const TArray<TPair<FName, FA2UINavigate>> Fallbacks = NavigationPrivate::GetFallbackNavigators();
	for (int32 Index = Fallbacks.Num() - 1; Index >= 0; --Index)
	{
		const TPair<FName, FA2UINavigate>& Fallback = Fallbacks[Index];
		FString Error;
		if (Fallback.Value && Fallback.Value(Path, Error))
		{
			OutError.Reset();
			return true;
		}
		if (OutError.IsEmpty())
		{
			OutError = MoveTemp(Error);
		}
	}
	if (OutError.IsEmpty())
	{
		OutError = Fallbacks.IsEmpty()
			? FString::Printf(TEXT("Could not navigate to '%s': nothing navigates outside a navigation context."), *Path)
			: FString::Printf(TEXT("Could not navigate to '%s'."), *Path);
	}
	return false;
}

void RegisterFallbackNavigator(FName Owner, FA2UINavigate Navigate)
{
	TArray<TPair<FName, FA2UINavigate>>& Fallbacks = NavigationPrivate::GetFallbackNavigators();
	Fallbacks.RemoveAll([Owner](const TPair<FName, FA2UINavigate>& Fallback)
	{
		return Fallback.Key == Owner;
	});
	Fallbacks.Emplace(Owner, MoveTemp(Navigate));
}

void UnregisterFallbackNavigator(FName Owner)
{
	NavigationPrivate::GetFallbackNavigators().RemoveAll([Owner](const TPair<FName, FA2UINavigate>& Fallback)
	{
		return Fallback.Key == Owner;
	});
}

void RegisterNavigateAction()
{
	RegisterNativeAction(NavigateActionName, [](const IA2UISurfaceProvider& Provider, const FString& Key, const FJsonObject& Context)
	{
		FString Path;
		Context.TryGetStringField(TEXT("path"), Path);
		FString Error;
		if (NavigateTo(Path, Error))
		{
			return FString();
		}
		UE_LOGF(LogA2UIEditor, Warning, "'%ls' could not navigate: %ls", *Provider.GetSurfaceId().ToString(), *Error);
		return Error;
	});
}

void UnregisterNavigateAction()
{
	UnregisterNativeAction(NavigateActionName);
}

bool HasCurrentNavigator()
{
	return !NavigationPrivate::GetScopedNavigators().IsEmpty();
}

FA2UINavigationScope::FA2UINavigationScope(const FA2UINavigate& Navigate)
{
	if (Navigate)
	{
		NavigationPrivate::GetScopedNavigators().Add(Navigate);
		bPushed = true;
	}
}

FA2UINavigationScope::~FA2UINavigationScope()
{
	if (bPushed)
	{
		TArray<FA2UINavigate>& Scoped = NavigationPrivate::GetScopedNavigators();
		if (ensure(!Scoped.IsEmpty()))
		{
			Scoped.Pop();
		}
	}
}

} // namespace UE::A2UI
