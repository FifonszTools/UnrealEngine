# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `return` and `defer` in each valid position, with no `if` and no loop: a `return` as the body, as its last statement and in a nested block, of a value and of none, in a function that may fail; a `defer` first in a block, with one expression and with several, nested and beside a `return`. A body that returns on every path has no type applied to it. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

RdfPos(X:int)<decides><transacts>:int =
    X > 0

RdfId(X:int):int = X

# A `defer` first in a body, with one expression and with several, on lines and in braces
RdfDeferFirst(X:int):int =
    defer:
        X
    X

RdfDeferBraces(X:int):int = {defer{X}; X}

RdfDeferSeveral(X:int):int =
    defer:
        RdfId(X)
        X
    defer{RdfId(X)}
    X

# The expressions of a `defer` with commas are a tuple
RdfDeferTuple(X:int):void =
    defer{X, 1}
    X

# A `defer` in a nested block, in another `defer`, with a local and with a `set`
RdfDeferInBlock(X:int):int =
    block:
        defer:
            X
        X

RdfDeferNested(X:int):void =
    defer:
        defer:
            X
        X
    X

RdfDeferLocal(X:int):int =
    defer:
        Y:int = X
        Y
    X

RdfDeferSet(X:int)<transacts>:int =
    var Y:int = X
    defer:
        set Y = 2
    Y

# A `return` as the last statement and as the whole body
RdfReturnLast():int =
    return 1

RdfReturnOnly():int = return 1

RdfReturnBraces():int = {return 1}

# A `return` with no value in a void function
RdfReturnVoid():void =
    return

RdfReturnVoidOnly():void = return

RdfReturnVoidBraces():void = {return}

RdfReturnVoidAfter(X:int):void =
    RdfId(X)
    return

RdfReturnVoidInBlock(X:int):void =
    block:
        RdfId(X)
        return

# A `return` in a nested block: the body returns on every path
RdfReturnInBlock(X:int):int =
    block:
        return X

RdfReturnNestedBlocks(X:int):int =
    block:
        block:
            return X

# A `return` after a local and after a `defer`
RdfReturnAfter(X:int):int =
    Y:int = RdfId(X)
    return Y

RdfReturnAfterDefer(X:int):int =
    defer:
        X
    return X

# A `return` in a function that may fail, as its result: of a value, of none and of a value that may fail
RdfReturnDecides(X:int)<decides><transacts>:int =
    RdfPos[X]
    return X

RdfReturnVoidDecides(X:int)<decides><transacts>:void =
    RdfPos[X]
    return

RdfReturnFails(X:int)<decides><transacts>:int =
    return RdfPos[X]

# What a `return` returns: a call, a string, a tuple, a value in parentheses, a float
RdfReturnCall(X:int):int =
    return RdfId(X)

RdfReturnString():string = return "a"

RdfReturnTuple(X:int):tuple(int, int) = return (X, 1)

RdfReturnParens(X:int):int = return (X)

RdfReturnFloat():float = return 1.5

# In the methods of a class
rdf_class := class:
    RdfGet(X:int):int =
        return X

    RdfRun(X:int):void =
        defer:
            X
        return

# A member of a value and a method of it: in the value of a `return` and in a `defer`
rdf_point := class:
    X:int = 1
    Get():int = X
    Pair():tuple(int, int) = (X, X)

RdfReturnMember(P:rdf_point):int =
    return P.X

RdfReturnMethod(P:rdf_point):int =
    return P.Get()

RdfReturnMemberLast(P:rdf_point):int =
    RdfId(P.X)
    return RdfId(P.Get())

RdfReturnMethodTuple(P:rdf_point):tuple(int, int) =
    return P.Pair()

RdfDeferMember(P:rdf_point):int =
    defer:
        P.X
    P.Get()

RdfDeferMethod(P:rdf_point):int =
    defer:
        P.Get()
        RdfId(P.X)
    return P.X

# In a method, of a member of the class that is a value of another class
rdf_holder := class:
    Point:rdf_point
    Read():int =
        return Point.X
    Call():int =
        defer:
            Point.Get()
        return Point.Get()

# A tuple under a tuple return type: each element is under what the return type requires of it
RdfReturnPair():tuple(int, int) = return (1, 2)

RdfReturnPairLast(X:int):tuple(int, int) =
    RdfId(X)
    return (X, 2)

RdfReturnTriple():tuple(int, float, string) = return (1, 2.5, "a")

# A nested tuple
RdfReturnNested():tuple(int, tuple(int, int)) = return (1, (2, 3))

RdfReturnNestedTwice(X:int):tuple(tuple(int, int), tuple(int, tuple(int, int))) =
    return ((X, 1), (2, (3, X)))

# A tuple under an array, `any`, `comparable` and an alias of a tuple
RdfReturnArray():[]int = return (1, 2, 3)

RdfReturnAny():any = return (1, false)

RdfReturnComparable():comparable = return (1, 2)

rdf_pair := tuple(int, int)
RdfReturnAlias():rdf_pair = return (1, 2)

# A tuple with a member of a value in it
RdfReturnTupleMember(P:rdf_point):tuple(int, int) = return (P.X, P.Get())

# A named element is of the argument of a call: in the value of a `return`, in a tuple of it and in a `defer`
RdfNamed(A:int, ?B:int = 1):int = A

RdfReturnNamed():int = return RdfNamed(1, ?B := 2)

RdfReturnNamedTuple():tuple(int, int) = return (RdfNamed(1, ?B := 2), RdfNamed(3))

RdfDeferNamedTuple():tuple(int, int) =
    defer:
        (1, 2)
        RdfNamed(1, ?B := 2)
    return (1, 2)
