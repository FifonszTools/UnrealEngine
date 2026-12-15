// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Templates/Tuple.h"

namespace UE::UnrealCanvasBridge
{
	/**
	 * The environment the server child gets on top of the editor's (contract C1): the editor's UI
	 * language in UNREALCANVAS_LANGUAGE and its formatting locale in UNREALCANVAS_LOCALE, both as UE
	 * culture names. Environment only, never flags: a server older than the variables ignores them,
	 * where it would exit on a flag it does not know. A culture with an empty name is left out.
	 */
	UNREALCANVASBRIDGE_API TArray<TPair<FString, FString>> MakeServerLanguageEnvironment();

	/**
	 * Sets environment variables on this process for one child launch, and puts back what was there
	 * when it goes out of scope.
	 *
	 * UE gives a child no environment of its own: neither FPlatformProcess::CreateProc nor
	 * FProcessStartInfo takes one, and a child copies its parent's at spawn. So a launch made inside
	 * this scope sees the variables, and the editor, and every child it starts afterwards, does not.
	 * Keep the scope around the launch call alone: another thread that spawns a process inside it
	 * inherits the variables too.
	 */
	class UNREALCANVASBRIDGE_API FUnrealCanvasScopedChildEnvironment
	{
	public:
		/** An empty value unsets the variable for the scope. */
		explicit FUnrealCanvasScopedChildEnvironment(const TArray<TPair<FString, FString>>& Variables);
		~FUnrealCanvasScopedChildEnvironment();

		FUnrealCanvasScopedChildEnvironment(const FUnrealCanvasScopedChildEnvironment&) = delete;
		FUnrealCanvasScopedChildEnvironment& operator=(const FUnrealCanvasScopedChildEnvironment&) = delete;

	private:
		/** Each variable's name and its value before the scope. Empty was unset: UE cannot tell an
		 *  empty variable from a missing one, and setting one empty unsets it on every platform. */
		TArray<TPair<FString, FString>> Previous;
	};
}
