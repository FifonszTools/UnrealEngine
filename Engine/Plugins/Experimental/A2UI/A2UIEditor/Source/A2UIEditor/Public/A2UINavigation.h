// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"

/**
 * Navigate To: an A2UI surface, or a script one of its actions runs, asks to show what a path names.
 *
 * A2UI does not read the path. Whoever hosts the surface gives its panels a navigator (SA2UISurfacePanel's Navigate),
 * which says what the path is and where it opens: A2UI Features navigates the TEDS navigation context the panel is in.
 * The panel sets its navigator as the current one around its navigate action and around the actions it runs, so a
 * script calling NavigateTo (unreal.A2UIEditorLibrary.navigate_to) navigates in the context of the action that ran it.
 * Without a current navigator, NavigateTo asks the fallback navigators, which a host registers to open somewhere new.
 */
namespace UE::A2UI
{

/** The action a layout fires to navigate: {"event": {"name": "navigate", "context": {"path": ...}}}. */
inline constexpr TCHAR NavigateActionName[] = TEXT("navigate");

/** Navigates to a path; false with OutError set when the path names nothing it can show, having opened nothing. */
using FA2UINavigate = TFunction<bool(const FString& Path, FString& OutError)>;

/** Navigates through the current navigator, or the fallback ones when there is none. False with OutError set when nothing was navigated. */
A2UIEDITOR_API bool NavigateTo(const FString& Path, FString& OutError);

/** Navigates through the fallback navigators alone, newest first: the first that navigates wins. */
A2UIEDITOR_API bool NavigateWithFallback(const FString& Path, FString& OutError);

/** Registers a navigator to use when no navigator is current, under an owner name; one per owner, the last registered asked first. */
A2UIEDITOR_API void RegisterFallbackNavigator(FName Owner, FA2UINavigate Navigate);
A2UIEDITOR_API void UnregisterFallbackNavigator(FName Owner);

/**
 * Registers the navigate native action (NavigateActionName), which calls NavigateTo with the context's path. Run by a
 * panel, it navigates through the panel's navigator, which the panel makes current around the actions it runs; run
 * outside one (a2ui_action's way), through the fallback navigators. The A2UIEditor module registers it on startup.
 */
A2UIEDITOR_API void RegisterNavigateAction();
A2UIEDITOR_API void UnregisterNavigateAction();

/** Whether a navigator is current: NavigateTo uses it rather than the fallback ones. */
A2UIEDITOR_API bool HasCurrentNavigator();

/** Makes a navigator the current one while it lives. Scopes nest: the innermost wins. An unset navigator sets nothing. */
class FA2UINavigationScope
{
public:
	A2UIEDITOR_API explicit FA2UINavigationScope(const FA2UINavigate& Navigate);
	A2UIEDITOR_API ~FA2UINavigationScope();

	FA2UINavigationScope(const FA2UINavigationScope&) = delete;
	FA2UINavigationScope& operator=(const FA2UINavigationScope&) = delete;

private:
	bool bPushed = false;
};

} // namespace UE::A2UI
