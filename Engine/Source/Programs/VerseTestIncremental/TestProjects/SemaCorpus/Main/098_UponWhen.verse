# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `upon(..){..}` and `when(..){..}`: the scopes, the effects and the type of each. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

using { /Verse.org/Concurrency }

uw_ref := class:
    var Contents:int = 0

# `upon(..){..}`: a task of the type of the last expression of the second clause
UwUpon()<transacts>:void =
    upon(1){2}

# No expression in the second clause
UwUponEmpty()<transacts>:void =
    upon(1){}

# What is waited for may fail, and reads a `var`
UwDecides()<computes><reads><decides>:void = {}

UwUponFails()<transacts>:void =
    upon(UwDecides[]){}

UwUponVar()<transacts>:void =
    var X:int = 0
    upon(X > 0):
        X + 1
    set X = 1

# The task as a value
UwUponTask()<transacts>:void =
    var X:int = 0
    Task := upon(X > 0):
        X + 1
    Task

# `when(..){..}`: a task of `void`, whose second clause may write
UwWhen(Y:uw_ref)<transacts>:void =
    var X:int = 0
    when(X > 0):
        set Y.Contents = X
    set X = 1

# Two expressions in the first clause, and a local in the scope of the second
UwWhenTwo(Y:uw_ref)<transacts>:void =
    var X:int = 0
    Task := when(X > 0, Y.Contents > 0):
        Z := X + 1
        set Y.Contents = Z
    Task

# A local of the first clause is in the scope of the second
UwWhenLocal(Y:uw_ref)<transacts>:void =
    when(Z := Y.Contents, Z > 0):
        set Y.Contents = Z - 1

# In a `when`, and in an `if`
UwNested(Y:uw_ref)<transacts>:void =
    var X:int = 0
    when(X > 0):
        upon(Y.Contents > X):
            set X = 0
    if (X = 0):
        when(X > 1){}

# In a method, of a `var` member
uw_class := class:
    var Total:int = 0
    Watch()<transacts>:void =
        upon(Total > 3):
            set Total = 0
