# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `await{..}` and `batch{..}`: the scope, the effects and the type of each. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# `await{..}` of one expression, in a function that may suspend
AwOne()<suspends>:void =
    await{1}

# What is awaited reads a `var`
AwVar()<suspends>:void =
    var X:int = 0
    await{X > 1}

# An `await` has the type of its last expression
AwResult()<suspends>:int =
    var X:int = 0
    R:int = await{X > 1; X}
    R

AwLast()<suspends>:int =
    var X:int = 0
    await{X}

# A local in the scope of the `await`
AwLocal()<suspends>:int =
    var X:int = 0
    await:
        Z := X
        Z > 1
    X

# What is awaited may fail
AwMay()<computes><reads><decides>:int = 1

AwCall()<suspends>:int =
    await{AwMay[]}

# No expression
AwEmpty()<suspends>:void =
    await{}

# In a method, of a `var` member
aw_class := class:
    var Total:int = 0
    Wait()<suspends>:int =
        await{Total > 3}
        Total

# `batch{..}`, whose expressions may write
BtSet():void =
    var X:int = 0
    batch:
        set X = 1

# A `batch` has the type of its last expression
BtResult():int =
    var X:int = 0
    batch:
        set X = 1
        X

# A `batch` in a `batch`
BtNested():int =
    var Y:int = 0
    batch:
        set Y = 0
        batch:
            set Y = 2
    Y

# A `batch` that fails, in a failure context
BtFail()<transacts>:int =
    var Y:int = 0
    if:
        batch:
            set Y = 2
            false?
    then:
        1
    else:
        Y

# A local in the scope of the `batch`
BtLocal():int =
    var Y:int = 0
    batch:
        Z:int = Y + 1
        set Y = Z
    Y

# No expression
BtEmpty():void =
    batch{}
