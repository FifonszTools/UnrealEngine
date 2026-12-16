// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Logging/LogMacros.h"
#include "VerbToolsetTypes.h"

class UWorld;

DECLARE_LOG_CATEGORY_EXTERN(LogVerbToolset, Log, All);

namespace UE::VerbToolset
{
	/** Note returned by world-scoped tools when there is no play world to read. */
	extern const TCHAR* NoPlayWorldNote;

	/**
	 * World a world-scoped tool reads. An explicit world must be PIE, Game or Editor (anything else raises an error and
	 * returns null). Without one: the first non-client PIE or Game world, then any PIE world, then any Game world.
	 * Never the editor world implicitly. Returns null and fills OutNote when there is none.
	 */
	UWorld* ResolvePlayWorld(UWorld* World, FString& OutNote);

	/** Path, name, PIE instance id, world type and net mode of World; empty fields for null. */
	FVerbToolsetWorldInfo MakeWorldInfo(const UWorld* World);

	/** World for error and note text: "'<object path>' (<world type>, <net mode>[, PIE instance <n>])"; "none" for null. */
	FString DescribeWorld(const UWorld* World);

	/** True for PIE and Game worlds, the only worlds the recorder traces. */
	bool IsPlayWorld(const UWorld* World);

	/**
	 * Reports a tool error: raises a script error, which the toolset registry returns to the caller, and logs it.
	 * Inside an FScopedToolErrorCapture the error is collected instead and logged at Display.
	 */
	void RaiseToolError(const FString& Message);

	/** Collects tool errors raised on this thread while in scope, so callers that are not the registry can read them. */
	class FScopedToolErrorCapture
	{
	public:
		FScopedToolErrorCapture();
		~FScopedToolErrorCapture();

		FScopedToolErrorCapture(const FScopedToolErrorCapture&) = delete;
		FScopedToolErrorCapture& operator=(const FScopedToolErrorCapture&) = delete;

		const TArray<FString>& GetErrors() const { return Errors; }
		bool HasErrors() const { return !Errors.IsEmpty(); }
		void Reset() { Errors.Reset(); }

		/** True if any collected error contains Substring (case-insensitive). */
		bool Contains(const FString& Substring) const;

	private:
		friend void RaiseToolError(const FString& Message);

		TArray<FString> Errors;
		FScopedToolErrorCapture* Previous = nullptr;
	};
}
