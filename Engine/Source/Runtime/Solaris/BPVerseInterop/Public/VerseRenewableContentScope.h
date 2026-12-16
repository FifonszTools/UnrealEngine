// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "VerseVM/VVMContentScope.h"

class UObject;

namespace Verse
{
	/**
	 * A content scope that is made anew once terminated. A Verse runtime error terminates the active scope, which frees
	 * every task of that scope (task_group::TerminateAll); with a renewable scope that ends the tasks of the moment
	 * rather than Verse for the rest of the owner's life, because the next lookup makes a fresh scope on the same owner.
	 */
	class FRenewableContentScope
	{
	public:
		/** The live scope for Outer, replacing a terminated one. Outer is the scope's instantiation outer and world context. */
		BPVERSEINTEROP_API const TSharedRef<verse::FContentScope>& Get(const UObject* Outer);

		bool IsSet() const { return Scope.IsSet(); }

		/**
		 * Ends the current scope and forgets it. Termination is deferred until no scope guard is active, so an owner
		 * ending play from inside its own Verse task does not free the task that is running.
		 */
		void Terminate()
		{
			if (Scope.IsSet())
			{
				verse::FContentScopeGuard::ScheduleTerminateContentScope(Scope.GetValue());
				Scope.Reset();
			}
		}

	private:
		TOptional<TSharedRef<verse::FContentScope>> Scope;
	};
}
