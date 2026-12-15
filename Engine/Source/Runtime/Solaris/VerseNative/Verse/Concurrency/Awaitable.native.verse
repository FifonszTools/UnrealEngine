# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using{ /Verse.org/Native }

# Cannot import /Verse.org/Verse, so cannot use embedded { } as newlines in docstrings in this file.

@doc("A parametric interface implemented by events with a `payload` that can be waited on. Matched with `signalable.`")
awaitable<public>(payload:type) := interface:

    @doc("Suspends the current task until resumed by a matching call to `signalable.Signal`. Returns the event `payload`.")
    Await<public>()<suspends>:payload

awaitable<public>() := awaitable(void)
