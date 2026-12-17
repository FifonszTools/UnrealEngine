# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A named value, `?Name := Value`, whose value can fail, in each place that must be able to fail: the condition of an `if`, the operand of `not`, the left operand of `and` and of `or`, `logic{..}` and the filter of a `for`. The value is a call that may fail and an index of an array. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

FnvTake(A:int, ?X:int = 0)<computes>:int = A

FnvMay()<computes><decides>:int = 1

# The condition of an `if`: a call that may fail
FnvIfCall()<computes>:int =
    if (FnvTake(1, ?X := FnvMay[])):
        1
    else:
        2

# An index of an array
FnvIfIndex(Xs:[]int)<computes>:int =
    if (FnvTake(1, ?X := Xs[0])):
        1
    else:
        2

# The operand of `not`
FnvNot()<computes>:int =
    if (not FnvTake(1, ?X := FnvMay[])):
        1
    else:
        2

# The left operand of `and`
FnvAnd()<computes>:int =
    if (FnvTake(1, ?X := FnvMay[]) and FnvTake(2, ?X := FnvMay[])):
        1
    else:
        2

# The left operand of `or`
FnvOr()<computes>:int =
    if (FnvTake(1, ?X := FnvMay[]) or FnvTake(2, ?X := FnvMay[])):
        1
    else:
        2

# `logic{..}`
FnvLogic()<computes>:logic =
    logic{FnvTake(1, ?X := FnvMay[])}

# The filter of a `for`
FnvFor(Xs:[]int)<computes>:[]int =
    for (Y : Xs, FnvTake(Y, ?X := FnvMay[])):
        Y
