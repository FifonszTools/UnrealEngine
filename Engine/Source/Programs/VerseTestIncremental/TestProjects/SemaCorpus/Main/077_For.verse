# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `for`: an iteration over an array, a range, a map, a string and a generator, with the variable of each, a key and a value, several generators, filters that may fail and definitions among them, and the result as an array of what the body is. Then the body in each form, `return`, `loop` and `break` with an iteration, an iteration in each other form, iterations over the results of calls of a function with type variables (`GcId` and `GcPure` of `070_GenericCalls.verse`), the definitions of a module used at each place of an iteration, and an iteration with `array{..}`, `map{..}`, `X[..]`, `X?`, the element of a tuple and type variables. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

ForPos(X:int)<decides><transacts>:int =
    X > 0

ForWait()<suspends>:void = {}

ForTake(Xs:[]int):int = 0

ForTake2(Xs:[]int, Ys:[]int):int = 0

for_c := class:
    Field:[]int
    var Count:int = 0

ForLib := module:
    ForLibArr<public>(Xs:[]int)<computes>:[]int = Xs
    ForLibPos<public>(X:int)<decides><transacts>:int =
        X > 0
    for_lib_int<public> := int
    ForLibMax<public>:int = 9

# What is iterated: an array, a range, a map, a string, a generator
# An array, the result ignored
ForArray(Xs:[]int):void =
    for (X : Xs):
        X

# An array, the result an array of what the body is
ForArrayUsed(Xs:[]int):[]int =
    for (X : Xs):
        X + 1

# A range
ForRange():[]int =
    for (I := 0..9):
        I

# A range between two parameters
ForRangeBounds(A:int, B:int):[]int =
    for (I := A..B) { I }

# A range between two locals
ForRangeLocals():[]int =
    Lo := 0
    Hi := 9
    for (I := Lo..Hi) { I }

# A range whose variable has a declared type
ForRangeTyped():[]int =
    for (I:int := 0..9) { I }

# A range whose bound may fail: the filters are a failure context
ForRangeFail(A:int)<decides><transacts>:[]int =
    for (I := 0..ForPos[A]) { I }

# A map: the key and the value
ForMap(M:[int]float):void =
    for (K -> V : M):
        K
        V

# A map: the values alone
ForMapValues(M:[string]int):[]int =
    for (V : M) { V }

# A map: an array of its keys
ForMapKeys(M:[string]int):[]string =
    for (K -> V : M) { K }

# A map: an array of pairs
ForMapPairs(M:[string]int):[]tuple(string, int) =
    for (K -> V : M) { (K, V) }

# An array: the index and the element
ForIndex(Xs:[]int):void =
    for (I -> X : Xs):
        I
        X

# A string
ForString(S:string):[]char =
    for (C : S) { C }

# A generator
ForGenerator(G:generator(int)):[]int =
    for (X : G) { X }

# A field of a class
ForField(C:for_c):[]int =
    for (X : C.Field, X > 0) { X }

# The result of another iteration
ForOfFor(Xs:[]int):[]int =
    for (X : for (Y : Xs) { Y + 1 }) { X }

# The result of an iteration over a range, and over a map
ForOfForRange(M:[int]int):[]int =
    for (X : for (I := 0..3) { I }, Y : for (K -> V : M) { V }) { X + Y }

# The result of an iteration with filters
ForOfForFilter(Xs:[]int):[]int =
    for (X : for (Y : Xs, Z := Y + 1) { Z }) { X }

# An `if`
ForOfIf(Xs:[]int, B:int):[]int =
    for (X : if (B > 0) then Xs else for (Y : Xs) { Y + 1 }) { X }

# A block with a local
ForOfBlock(Xs:[]int):[]int =
    for (X : block{Ys := Xs; Ys}) { X }

# Several generators and filters
# Two generators
ForTwo(Xs:[]int, Ys:[]float):void =
    for (X : Xs, Y : Ys):
        X
        Y

# The second generator goes over the variable of the first
ForArrayOfArrays(Xss:[][]int):[]int =
    for (Xs : Xss, X : Xs) { X }

# A comparison as a filter
ForFilter(Xs:[]int):[]int =
    for (X : Xs, X > 0) { X }

# A call that may fail as a filter
ForFilterCall(Xs:[]int):[]int =
    for (X : Xs, ForPos[X]) { X }

# `not` and `or` as filters
ForFilterNot(Xs:[]int):[]int =
    for (X : Xs, not ForPos[X]) { X }

ForFilterOr(Xs:[]int):[]int =
    for (X : Xs, ForPos[X] or X < -5) { X }

# A definition among the filters
ForDefinition(Xs:[]int):[]int =
    for (X : Xs, Y := X + 1) { Y }

# A definition whose value may fail
ForDefinitionFails(Xs:[]int):[]int =
    for (X : Xs, Y := ForPos[X]) { Y }

# A definition with a declared type
ForDefinitionTyped(Xs:[]int):[]int =
    for (X : Xs, Y:int = X * 2) { Y }

# Generators, filters and definitions, each reading what is before it
ForMixed(Xss:[][]int):[]int =
    for (Xs : Xss, X : Xs, X > 0, Y := X * 2, Y < 100) { Y }

# Two ranges, the second bounded by the first's variable
ForRanges():[]int =
    for (I := 0..9, J := 0..I, I > J) { I + J }

# A filter that cannot fail, after a generator
ForFilterValue(Xs:[]int):void =
    for (X : Xs, 1) { }

ForFilterVariable(Xs:[]int):void =
    for (X : Xs, X) { }

# `=` as a filter
ForFilterEqual(Xs:[]int):[]int =
    for (X : Xs, X = 1) { X }

# A range after an array, bounded by its variable
ForRangeAfterArray(Xs:[]int):[]int =
    for (X : Xs, Z := 0..X) { Z }

# `;` between a generator and a filter
ForSemicolon(Xs:[]int):[]int =
    for (X : Xs; X > 0) { X }

# `do` after the filters
ForDo(Xs:[]int):[]int =
    for (X : Xs) do { X }

# The filters on lines of their own
ForLines(Xs:[]int):void =
    for:
        X : Xs
        X > 0
    do:
        X

# The body
# An empty body: an array of void
ForEmptyBody(Xs:[]int):[]void =
    for (X : Xs) { }

# A tuple
ForTupleBody(Xs:[]int):[]tuple(int, int) =
    for (X : Xs) { (X, X) }

# An `if`
ForIfBody(Xs:[]int):[]int =
    for (X : Xs):
        if (X > 0) then X else 0 - X

# A block and its local
ForBlockBody(Xs:[]int):[]int =
    for (X : Xs):
        block:
            Y := X
            Y

# Locals of the body
ForLocalBody(Xs:[]int):[]int =
    for (X : Xs):
        Y := X + 1
        Z:int = Y
        Z

# A local of the function read in the body
ForOuterLocal(Xs:[]int):[]int =
    Y := 1
    for (X : Xs) { X + Y }

# A variable of the function set in the body
ForSetBody(Xs:[]int)<transacts>:int =
    var Sum:int = 0
    for (X : Xs):
        set Sum = Sum + X
    Sum

# An option, and an iteration in an option
ForOptionBody(Xs:[]int):[]?int =
    for (X : Xs) { option{ForPos[X]} }

ForInOption(Xs:[]int):?[]int =
    option{for (X : Xs) { ForPos[X] }}

# An archetype, with an iteration as the value of a field
ForArchetypeBody(Xs:[]int):[]for_c =
    for (X : Xs) { for_c{Field := for (Y : Xs) { X + Y }} }

# Nested: an array of arrays
ForNested(Xs:[]int, Ys:[]int):[][]int =
    for (X : Xs):
        for (Y : Ys):
            X + Y

ForNested3(Xs:[]int):[][][]int =
    for (X : Xs) { for (Y : Xs) { for (Z : Xs) { X + Y + Z } } }

# The same name in two iterations, one after the other
ForSameName(Xs:[]int):void =
    for (X : Xs) { X }
    for (X : Xs) { X }

# A body that may fail, in a function that may fail
ForDecides(Xs:[]int)<decides><transacts>:[]int =
    for (X : Xs) { ForPos[X] }

# A body that waits
ForSuspends(Xs:[]int)<suspends>:void =
    for (X : Xs):
        ForWait()

# `return`, `loop` and `break`
# A `return` in the body: what is after the iteration is reached
ForReturn(Xs:[]int):int =
    for (X : Xs):
        return X
    0

# A `return` in an `if` of the body
ForReturnIf(Xs:[]int):int =
    for (X : Xs):
        if (X > 0):
            return X
    0

# An iteration in a loop, the loop left after it
ForInLoop(Xs:[]int):void =
    loop:
        for (X : Xs) { X }
        break

# A loop in the body
ForLoopBody(Xs:[]int):void =
    for (X : Xs):
        loop:
            break

# A loop left by the `return` of an iteration in it
ForLoopReturn(Xs:[]int):int =
    loop:
        for (X : Xs):
            return X

# A loop that waits in an iteration
ForInLoopWaits(Xs:[]int)<suspends>:void =
    loop:
        for (X : Xs):
            ForWait()
        break

# An iteration in each other form
# An argument, and two arguments
ForInArgument(Xs:[]int):int =
    ForTake(for (X : Xs) { X })

ForInArguments(Xs:[]int):int =
    ForTake2(for (X : Xs) { X }, for (X : Xs) { X + 1 })

# An element of a tuple
ForInTuple(Xs:[]int):tuple([]int, int) =
    (for (X : Xs) { X }, 1)

# The operands of an operator
ForInOperator(Xs:[]int):[]int =
    (for (X : Xs) { X }) + (for (X : Xs) { X })

# The operand of `not`, of `and` and of `or`
ForInNot(Xs:[]int)<decides><transacts>:void =
    not (for (X : Xs) { ForPos[X] })

ForInAnd(Xs:[]int)<decides><transacts>:[]int =
    ForPos[1] and for (X : Xs) { X }

ForInOr(Xs:[]int):[]int =
    (for (X : Xs) { ForPos[X] }) or Xs

# The condition of an `if`, and its clauses
ForInIfCondition(Xs:[]int):int =
    if (Ys := for (X : Xs) { ForPos[X] }) then ForTake(Ys) else 0

ForInIfClauses(Xs:[]int, B:int):[]int =
    if (B > 0) then (for (X : Xs) { X }) else (for (X : Xs) { X + 1 })

# The value of a `return`
ForInReturn(Xs:[]int):[]int =
    return for (X : Xs) { X }

# A `defer`
ForInDefer(Xs:[]int):void =
    defer:
        for (X : Xs) { X }
    ForTake(Xs)

# The value of a field in an archetype
ForInArchetype(Xs:[]int):for_c =
    for_c{Field := for (X : Xs) { X }}

# The value of a local, with and without a declared type
ForInLocal(Xs:[]int):[]int =
    Ys := for (X : Xs) { X }
    Ys

ForInLocalTyped(Xs:[]int):[]int =
    Ys:[]int = for (X : Xs) { X }
    Ys

# The value of a `set`
ForInSet(Xs:[]int)<transacts>:void =
    var Ys:[]int = Xs
    set Ys = for (X : Xs) { X + 1 }

# The value of a data definition of the module
ForData:[]int = for (I := 0..9) { I }

# The default of a field, and the body of a method that reads a field
for_d := class:
    var Count:int = 0
    Member:[]int = for (I := 0..3) { I }
    Method(Xs:[]int):[]int = for (X : Xs) { X + Count }

for_s := struct:
    Items:[]int = for (I := 1..2) { I * 2 }

# With the results of calls of functions with type variables
# What is iterated
ForGenericDomain(Xs:[]int):[]int =
    for (X : GcPure(Xs)) { X }

# The value of a definition among the filters
ForGenericFilter(Xs:[]int):[]int =
    for (X : Xs, Y := GcPure(X)) { Y }

# The body
ForGenericBody(Xs:[]int):[]int =
    for (X : Xs) { GcId(X) }

# Both
ForGenericBoth(Xs:[]int):[]int =
    for (X : GcPure(Xs)) { GcId(X) }

# What an iteration uses of a module, at each place a use is checked
# What is iterated
ForUseDomain(Xs:[]int):[]int =
    for (X : ForLib.ForLibArr(Xs)) { X }

# A bound of a range
ForUseBound():[]int =
    for (I := 0..ForLib.ForLibMax) { I }

# A filter
ForUseFilter(Xs:[]int):[]int =
    for (X : Xs, ForLib.ForLibPos[X]) { X }

# The declared type of a variable
ForUseType():[]int =
    for (I:ForLib.for_lib_int := 0..9) { I }

# The body
ForUseBody(Xs:[]int):[]int =
    for (X : Xs) { X + ForLib.ForLibMax }

# Each with `using`
ForUser := module:
    using{ForLib}
    ForUseUsing(Xs:[]int):[]int =
        for (X : ForLibArr(Xs), I:for_lib_int := 0..ForLibMax, ForLibPos[X]) { X + I }

# An iteration with `array{..}`, `map{..}`, `X[..]`, `X?`, the element of a tuple and type variables
# Over an array and a map that are made in place
ForOverMadeArray():[]int =
    for (X : array{1, 2}) { X }

ForOverMadeMap():[]int =
    for (K -> V : map{1 => 2}) { K + V }

ForOverEmptyArray():void =
    for (X : array{}) { X }

# Over the elements of a tuple
ForOverTupleElements(T:tuple(int, int)):[]int =
    for (X : array{T(0), T(1)}) { X }

# An index as a filter, and as the value of a definition
ForIndexFilter(Xs:[]int):[]int =
    for (X : Xs, Xs[X] > 0) { X }

ForIndexDefinition(Xs:[]int):[]int =
    for (I := 0..9, X := Xs[I], X > 0) { X }

ForMapIndexDefinition(M:[int]int, Ks:[]int):[]int =
    for (K : Ks, V := M[K]) { V }

# `X?` as the value of a definition
ForQueryDefinition(Xs:[]?int):[]int =
    for (X : Xs, Y := X?) { Y }

ForQueryOfData(M:[int]?int):[]int =
    for (K -> V : M, W := V?) { W }

# What is iterated may fail: the filters are a failure context, in a function that may fail and in one that may not
ForOverIndex(M:[int][]int, K:int):[]int =
    for (X : M[K]) { X }

ForOverIndexDecides(M:[int][]int, K:int)<decides><transacts>:[]int =
    for (X : M[K]) { X }

ForOverQuery(O:?[]int):[]int =
    for (X : O?) { X }

ForOverQueryDefinition(O:?[]int):[]int =
    for (Ys := O?, Y : Ys) { Y }

# The body
ForBodyMakesArray(Xs:[]int):[][]int =
    for (X : Xs) { array{X, X} }

ForBodyMakesMap(Xs:[]int):[][int]int =
    for (X : Xs) { map{X => X} }

ForBodyIndex(Xs:[]int)<decides><transacts>:[]int =
    for (X : Xs) { Xs[X] }

ForBodyIfIndex(Xs:[]int):void =
    for (X : Xs) { if (Y := Xs[X]) { Y } }

ForBodyOption(Xs:[]int):[]?int =
    for (X : Xs) { option{ Xs[X] } }

ForBodySetIndex(Xs:[]int):void =
    var Ys:[]int = Xs
    for (I -> X : Xs) { if (set Ys[I] = X + 1) {} }

# An iteration as an element, a value of a pair, and what is indexed
ForInMadeArray(Xs:[]int):[][]int =
    array{for (X : Xs) { X }, for (Y : Xs) { Y + 1 }}

ForInMadeMap(Xs:[]int):[int][]int =
    map{0 => for (X : Xs) { X }}

ForIndexed(Xs:[]int)<decides><transacts>:int =
    (for (X : Xs) { X })[0]

ForLocalIndexed(Xs:[]int)<decides><transacts>:int =
    Ys := for (X : Xs) { X }
    Ys[0]

# In a function with type variables
ForOverTypeVariable(Xs:[]t where t:type):[]t =
    for (X : Xs) { X }

ForOverTwoTypeVariables(Xs:[]t, Ys:[]u where t:type, u:type):[]tuple(t, u) =
    for (X : Xs, Y : Ys) { (X, Y) }

ForOverMapOfTypeVariables(M:[t]u where t:subtype(comparable), u:type):[]u =
    for (K -> V : M) { V }

ForIndexOfTypeVariable(Xs:[]t where t:type):[]tuple(int, t) =
    for (I -> X : Xs) { (I, X) }

ForIndexDefinitionOfTypeVariable(Xs:[]t where t:type):[]t =
    for (I := 0..9, X := Xs[I]) { X }

ForFilterOfTypeVariable(Xs:[]t, F(:t)<decides><transacts>:void where t:type):[]t =
    for (X : Xs, F[X]) { X }
