# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `if`, with `else` and `else if`, with the conditions the analysis of a call handles: a call of a function that may fail, a method that may fail, `<` and `>`, `not`, `and` and `or` of them, a definition whose value is one, and a list of them. Each with its result used and ignored, the scopes of a condition's definition, `return` in the clauses, `if` in each other form, and the join of the two clauses of each pair of kinds of type. Then `loop{..}` and `break`: a loop left by a `break` and by a `return`, nested, with locals, in each other form, and a loop with no `break` that waits. Then both over the results of calls of a function with type variables (`GcId` and `GcPure` of `070_GenericCalls.verse`), and `=` and `<>` in a condition. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

IlbPos(X:int)<decides><transacts>:int =
    X > 0

IlbWait()<suspends>:void = {}

ilb_a := class {}
ilb_b := class(ilb_a) {}
ilb_c := class(ilb_a) {}
ilb_face := interface {}
ilb_impl := class(ilb_face) {}
ilb_color := enum { One, Two }

# No else, result ignored: the `if` is void
IlbIfIgnored(X:int):int =
    if (X > 0):
        1
    2

# Both clauses, result returned
IlbIfUsed(X:int):int =
    if (X > 0) then 1 else 2

# Both clauses, the value of a local
IlbIfLocal(X:int):int =
    Y:int = if (X > 0) { 1 } else { 2 }
    Y

# No else, the result of a void function
IlbIfVoid(X:int):void =
    if (X > 0) { 1 }

# A definition in the condition, read in the then clause
IlbIfDefinition(X:int):int =
    if (Y := IlbPos[X]):
        Y
    else:
        0

# The same with a declared type
IlbIfDefinitionTyped(X:int):int =
    if (Y:int = IlbPos[X]):
        Y
    else:
        0

# Two conditions: the second reads the first's definition, the then clause both
IlbIfTwoConditions(X:int):int =
    if (Y := IlbPos[X], Z := IlbPos[Y]):
        Y * Z
    else:
        0

# `else if`
IlbIfElseIf(X:int):int =
    if (X > 10):
        1
    else if (X > 5):
        2
    else:
        3

# `else if` with no last else, ignored
IlbIfElseIfNoElse(X:int):void =
    if (X > 10):
        1
    else if (X > 5):
        2

# Nested: the inner then clause reads the outer condition's definition
IlbIfNested(X:int):int =
    if (Y := IlbPos[X]):
        if (Z := IlbPos[Y]):
            Y * Z
        else:
            Y
    else:
        0

# The same name in the conditions of two `if`s in a row
IlbIfSiblings(X:int):int =
    if (Y := IlbPos[X]):
        Y
    if (Y := IlbPos[X]):
        Y
    0

# A local of the else clause named as the condition's definition
IlbIfElseSame(X:int):int =
    if (Y := IlbPos[X]):
        Y
    else:
        Y:int = 2
        Y

# The same name in the conditions of `if` and `else if`
IlbIfConditionThenElse(X:int):int =
    if (Y := IlbPos[X]) then Y else if (Y := IlbPos[2]) then Y else 0

# The condition is a call that may fail whose result is not used
IlbIfCall(X:int):int =
    if (IlbPos[X]) then 1 else 2

# `not`, `and`, `or` as conditions
IlbIfNot(X:int):int =
    if (not IlbPos[X]) then 1 else 2

IlbIfAnd(X:int):int =
    if (IlbPos[X] and X < 10) then 1 else 2

IlbIfOr(X:int):int =
    if (IlbPos[X] or X < -10) then 1 else 2

# A definition under `and` in the condition, read on the right of the `and`
IlbIfAndDefinition(X:int):int =
    if ((Y := IlbPos[X]) and IlbPos[Y]) then 1 else 2

# The condition on lines: a code block of several expressions
IlbIfConditionLines(X:int):int =
    if:
        Y := IlbPos[X]
        Y < 10
    then:
        Y
    else:
        0

# Both clauses return: the body is not held to the return type
IlbIfBothReturn(X:int):int =
    if (X > 0):
        return 1
    else:
        return 2

# A guard clause
IlbIfGuard(X:int):int =
    if (X > 0):
        return 1
    2

# One clause returns: the join is the other's type
IlbIfOneReturns(X:int):int =
    if (X > 0) then 1 else return 2

# An empty then clause
IlbIfEmptyThen(X:int):void =
    if (X > 0) {}

# `if` as an argument, in a tuple, in an `option{..}`, on the right of an `or`
IlbIfArgument(X:int):int =
    IlbPos[if (X > 0) then 1 else 2] or 0

IlbIfTuple(X:int):tuple(int, int) =
    (if (X > 0) then 1 else 2, 3)

IlbIfOption(X:int):?int =
    option{if (X > 0) then 1 else 2}

IlbIfOrRight(X:int):int =
    IlbPos[X] or if (X < -1) then 1 else 2

# `if` in a `defer`, and setting a `var`
IlbIfDefer(X:int):void =
    defer:
        if (X > 0):
            1
    X

IlbIfSet(X:int):int =
    var Y:int = 0
    if (X > 0):
        set Y = 1
    else:
        set Y = 2
    Y

# `if` as the value of a `var`, and of a local with no type
IlbIfVar(X:int):int =
    var Y:int = if (X > 0) then 1 else 2
    Y

IlbIfInferred(X:int):int =
    Y := if (X > 0) then 1 else 2
    Y

# Under a wider type, `void`, `any`
IlbIfComparable(X:int):comparable =
    if (X > 0) then 1 else 2.0

IlbIfAny(X:int):any =
    if (X > 0) then 1 else "a"

IlbIfVoidBoth(X:int):void =
    if (X > 0) then 1 else 2.0

# In a function that may fail: a clause may fail, and so the `if`
IlbIfClauseFails(X:int)<decides><transacts>:int =
    if (X > 0) then IlbPos[X] else 0

IlbIfClauseFailsNoElse(X:int)<decides><transacts>:void =
    if (X > 0):
        IlbPos[X]

# The joins of classes
IlbIfJoinClass(X:int, B:ilb_b, C:ilb_c):ilb_a =
    if (X > 0) then B else C

IlbIfJoinInferred(X:int, B:ilb_b, C:ilb_c):void =
    J := if (X > 0) then B else C

IlbIfJoinTuple(X:int):tuple(int, int) =
    if (X > 0) then (1, 2) else (3, 4)

# In the value of data of a module, and of a class, and in a method
IlbIfData:int = if (1 < 2) then 1 else 2

ilb_k := class:
    N:int = if (1 < 2) then 1 else 2
    Check(X:int)<decides><transacts>:int = X > N
    M(X:int):int =
        if (Y := Check[X]) then Y else N
    Guard(X:int):int =
        if (X > N):
            return N
        X

# A comma condition of two that are no definitions
IlbIfCommaPlain(X:int):int =
    if (X > 0, X < 10) then 1 else 2

# `if` whose clauses are `if`s
IlbIfInIf(X:int):int =
    if (X > 0):
        if (X > 5) then 1 else 2
    else:
        if (X < -5) then 3 else 4

# More forms of `if`
# An `if` as the condition of an `if`
IlbIfIfCondition(X:int):int =
    if (if (X > 0) then IlbPos[X] else IlbPos[2]) then 1 else 2

# `if` in `logic{..}`, under `not`, as the left of `or` and of `and`
IlbIfInLogic(X:int):logic =
    logic{if (X > 0) then IlbPos[X] else IlbPos[2]}

IlbIfUnderNot(X:int)<decides><transacts>:void =
    not (if (X > 0) then IlbPos[X] else IlbPos[2])

IlbIfOrLeft(X:int):int =
    (if (X > 0) then IlbPos[X] else IlbPos[2]) or 0

IlbIfAndLeft(X:int)<decides><transacts>:int =
    (if (X > 0) then IlbPos[X] else IlbPos[2]) and X

# Clauses that are an option and `false`
IlbIfOptionClause(X:int):?int =
    if (X > 0) then option{1} else false

IlbIfOptionInferred(X:int):void =
    J := if (X > 0) then option{1} else false

# A `defer` in a clause, and an `if` in a block
IlbIfDeferClause(X:int):int =
    if (X > 0):
        defer:
            IlbPos[X] or 0
        1
    else:
        2

IlbIfInBlock(X:int):int =
    block:
        if (X > 0) then 1 else 2

# A `var` of the condition, set in the then clause
IlbIfVarCondition(X:int):int =
    if (var Y:int = IlbPos[X]):
        set Y = 2
        Y
    else:
        0

# Parentheses around the condition's parts and a nested tuple
IlbIfNestedTuple(X:int):int =
    if ((X > 0, X < 5), X < 10) then 1 else 2

# A `return` of no value in the clauses of a `void` function, and before the end of one
IlbIfReturnNoValue(X:int):void =
    if (X > 0):
        return
    else:
        return

IlbIfMixed(X:int):void =
    if (X > 0):
        return
    X
    return


# The join of the two clauses, of each pair of kinds of type: the `if` is the value of a local with no type
IlbJoin1(X:int):void =
    J := if (X > 0) then 1 else 2

IlbJoin2(X:int, B:ilb_b, C:ilb_c):void =
    J := if (X > 0) then B else C

IlbJoin3(X:int, F:float):void =
    J := if (X > 0) then X else F

IlbJoin4(X:int, S:[]char):void =
    J := if (X > 0) then X else S

IlbJoin5(X:int):int =
    J := if (X > 0) then X else return 2
    J

IlbJoin6(X:int):void =
    J := if (X > 0) then X else 0

IlbJoin7(X:int):void =
    J := if (X > 0) then X else X

IlbJoin8(X:int, A:ilb_a, B:ilb_b):void =
    J := if (X > 0) then A else B

IlbJoin9(X:int, B:ilb_b, D:ilb_impl):void =
    J := if (X > 0) then B else D

IlbJoin10(X:int, I:ilb_face, D:ilb_impl):void =
    J := if (X > 0) then I else D

IlbJoin11(X:int):void =
    J := if (X > 0) then 1.0 else 2.0

IlbJoin12(X:int):void =
    J := if (X > 0) then true else false

IlbJoin13(X:int):void =
    J := if (X > 0) then "a" else "b"

IlbJoin14(X:int, O:?int, P:?float):void =
    J := if (X > 0) then O else P

IlbJoin15(X:int):void =
    J := if (X > 0) then option{1} else false

IlbJoin16(X:int, A:[]int, B:[]float):void =
    J := if (X > 0) then A else B

IlbJoin17(X:int, A:[]int):void =
    J := if (X > 0) then (1, 2) else A

IlbJoin18(X:int):void =
    J := if (X > 0) then (1, 2) else (3, 4.0)

IlbJoin19(X:int):void =
    J := if (X > 0) then ilb_color.One else ilb_color.Two

IlbJoin20(X:int):void =
    J := if (X > 0) then int else float

IlbJoin21(X:int):void =
    J := if (X > 0) then 1 else {}

IlbJoin22(X:int):void =
    J := if (X > 0) then 1 else if (X > -5) then 5 else 10

IlbJoin23(X:int):void =
    J := if (X > 0) then IlbPos[X] or 0 else 2

IlbJoin24(X:int):void =
    J := if (X > 0) then not IlbPos[X] or false else true

IlbJoin25(X:int, T:tuple(int, int)):void =
    J := if (X > 0) then T else (0, 0)

# `loop{..}` and `break`: a loop left by a `break` and by a `return`, nested, with locals, in each other form, and one that waits
# A loop left by a `break`
IlbLoopBreak(X:int):void =
    var I:int = 0
    loop:
        if (I > X):
            break
        set I = I * 2

# The only way out is the `return`: the body is not held to the return type
IlbLoopReturn(X:int):int =
    loop:
        if (X > 0):
            return X

# A loop and then a value
IlbLoopBreakValue(X:int):int =
    loop:
        if (X > 0):
            break
    X

# Nested loops, each with its `break`
IlbLoopNested(X:int):void =
    loop:
        loop:
            if (X > 0):
                break
        if (X > 1):
            break

# A `break` first in the body
IlbLoopBreakOnly():void =
    loop:
        break

# In braces, and on one line
IlbLoopBraces(X:int):void =
    loop { if (X > 0) { break } }

# A local of the body, and the same name in a second loop
IlbLoopLocals(X:int):void =
    loop:
        Y:int = X
        if (Y > 0):
            break
    loop:
        Y:int = X
        if (Y > 1):
            break

# A `break` in the else clause, and in an `else if`
IlbLoopBreakElse(X:int):void =
    loop:
        if (X > 0):
            1
        else:
            break

IlbLoopBreakElseIf(X:int):void =
    loop:
        if (X > 10):
            1
        else if (X > 5):
            break
        else:
            return

# Both clauses leave the loop
IlbLoopBothLeave(X:int):int =
    loop:
        if (X > 0):
            break
        else:
            return 1
    2

# The loop is the result of a `void` function, and the last statement of a block
IlbLoopLast(X:int):void =
    block:
        loop:
            if (X > 0):
                break

# A loop with no `break` that waits: its body is async
IlbLoopAsync()<suspends>:void =
    loop:
        IlbWait()

# A loop that waits and breaks
IlbLoopAsyncBreak(X:int)<suspends>:void =
    loop:
        IlbWait()
        if (X > 0):
            break

# A `defer` in a loop, and a loop in a `defer`
IlbLoopDefer(X:int):void =
    loop:
        defer:
            X
        if (X > 0):
            break

IlbLoopInDefer(X:int):void =
    defer:
        loop:
            if (X > 0):
                break
    X

# A loop in the clause of an `if`
IlbLoopInIf(X:int):void =
    if (X > 0):
        loop:
            if (X > 1):
                break

# In a function that may fail: the loop's body may not, its `break` is allowed
IlbLoopInDecides(X:int)<decides><transacts>:int =
    loop:
        if (X > 0):
            break
    IlbPos[X]

# A `return` of a value from a loop in a block
IlbLoopReturnBlock(X:int):int =
    block:
        loop:
            if (X > 0):
                return 1
            if (X < -5):
                return 2

# In a method
ilb_spin := class:
    N:int = 1
    Spin(X:int):int =
        var I:int = 0
        loop:
            if (I > N):
                break
            set I = I * 2
        I

# A `break` after a statement of the then clause
IlbLoopBreakAfter(X:int):void =
    var I:int = 0
    loop:
        if (I > X):
            set I = 0
            break

# A loop with a condition that defines
IlbLoopConditionLocal(X:int):void =
    loop:
        if (Y := IlbPos[X], Y > 5):
            break
        else:
            return

# The loop is used: its type is `true`
IlbLoopUsed(X:int):void =
    Y := loop:
        if (X > 0):
            break

# A loop in a tuple
IlbLoopInTuple(X:int):void =
    T := (loop{break}, 1)

# A `break` on one path and a `return` on another: what follows the loop is reached
IlbLoopBreakAndReturn(X:int):int =
    loop:
        if (X > 0):
            break
        if (X < -5):
            return 1
    2

# A loop with no `break` that waits in a clause of an `if`, in the value of a local, and in a loop of its body
IlbLoopAsyncIf(X:int)<suspends>:void =
    loop:
        if (X > 0):
            IlbWait()

IlbLoopAsyncLocal(X:int)<suspends>:void =
    loop:
        Y:int = block{IlbWait(); 1}

IlbLoopAsyncNested(X:int)<suspends>:void =
    loop:
        loop:
            IlbWait()

# A `break` in a block and in an `if` of an `if`
IlbLoopBreakBlock(X:int):void =
    loop:
        block:
            break

IlbLoopBreakNestedIf(X:int):void =
    loop:
        if (X > 0):
            if (X > 5):
                break

# Both clauses `break`
IlbLoopBothBreak(X:int):int =
    loop:
        if (X > 0):
            break
        else:
            break
    3

# `if`, `loop` and `break` over calls of a function with type variables, and `=` and `<>` in a condition

# One clause is the result of a call of a function with type variables
IlbGen01(X:int):int = if (X > 0) {GcId(1)} else {2}
IlbGen01b(X:int):int = if (X > 0) {2} else {GcId(1)}

# Both clauses are, as the value of a local with no type
IlbGen02(X:int):int =
    Y := if (X > 0) {GcId(1)} else {GcId(2)}
    Y

# Such a call in the condition
IlbGen03(X:int):int = if (GcPure(X) > 0) {1} else {2}

# A loop with a `break` whose last expression is such a call
IlbGen04(X:int):int =
    var I:int = 0
    loop:
        if (I > X):
            break
        set I = I + 1
        GcId(1)
    I

# An `if` as the argument of such a call
IlbGen05(X:int):int = GcId(if (X > 0) {1} else {2})

# `=` and `<>` in a condition, in a list, under `not`, in an `or` and in a loop
IlbGen06(X:int):int = if (X = 1) {1} else {2}
IlbGen06b(X:int):int = if (X <> 1) {1} else {2}
IlbGen06c(X:int, Y:int):int = if (X = Y, Y <> 0) {1} else {2}
IlbGen06d(X:int):int = if (not (X = 1)) {1} else {2}
IlbGen06e(X:int):int = if (X = 1 or X = 2) {1} else {2}
IlbGen06f(X:int):int =
    var I:int = 0
    loop:
        if (I = X):
            break
        set I = I + 1
    I

# The join of such results of two types, in an `else if`, used afterwards, in a function that may fail, of an option and of a tuple, with a `return` in a loop, and `=` of two such calls and of strings
IlbGen07(X:int):comparable = if (X > 0) {GcId(1)} else {GcId(1.0)}
IlbGen08(X:int):int = if (X > 0) {GcId(1)} else if (X > -5) {GcId(5)} else {GcId(10)}
IlbGen09(X:int):int =
    Y := if (X > 0) {GcId(X)} else {GcId(0)}
    Z := GcId(if (Y > 0) {Y} else {X})
    Z + Y
IlbGen10(X:int)<decides><transacts>:int = if (Y := IlbPos[GcPure(X)]) {GcPure(Y)} else {IlbPos[X]}
IlbGen11(X:int):?int = if (X > 0) {GcId(option{1})} else {false}
IlbGen12(X:int):tuple(int, float) = if (X > 0) {GcId((1, 2.0))} else {(2, 3.0)}
IlbGen13(X:int):int =
    loop:
        if (GcPure(X) > 0):
            return GcId(1)
        else:
            break
    GcId(2)
IlbGen14(X:int):int = if (GcPure(X) = GcPure(1)) {GcId(1)} else {GcId(2)}
IlbGen15(X:int, S:string):int = if (S = "a") {1} else if (S <> "b") {2} else {3}
IlbGen16(X:int):int = (if (X > 0) {GcId(1)} else {2}) + (if (X = 0) {1} else {GcId(2)})
