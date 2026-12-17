# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/VerseCLR }

# Prints only if the body keeps running after it suspends.
SuspendsRuns()<suspends>:void =
    Print("SuspendsRuns started")
    NextTick()
    Print("SuspendsRuns finished")

# Waits on an event that nothing signals, so it never completes.
SuspendsNeverCompletes()<suspends>:void =
    Never := event(){}
    Never.Await()
    Print("SuspendsNeverCompletes finished")

# Overflows an int after it suspends, which is a runtime error.
SuspendsRuntimeError()<suspends>:void =
    NextTick()
    var X:int = 9223372036854775807
    set X = X * 2
    Print("SuspendsRuntimeError finished with {X}")

# Takes an argument, which the BPVM can't pass yet.
SuspendsWithArgument(N:int)<suspends>:void =
    Print("SuspendsWithArgument ran with {N}")
