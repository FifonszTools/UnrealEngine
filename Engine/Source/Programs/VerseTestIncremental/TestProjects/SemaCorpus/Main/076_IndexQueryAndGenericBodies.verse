# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The body of a function with type variables: it is analyzed in the function's scope, where the name of a type variable is the type variable the signature made, of an explicit type parameter and of a `where`, and a parameter has the type the signature gave it (AnalyzeParam, CreateImplicitParamTypeVariable).

# What the bodies name
iq_base := class:
    N:int = 0
    Get():int = N
    Generic(X:t where t:type):t = X
    GenericSelf(X:t where t:type):int = N
    GenericCall(X:t where t:type):t = Generic(X)
iq_derived := class(iq_base):
    M:int = 1
iq_struct := struct:
    A:int = 0

# A parameter whose type is a type variable, or has one
IqId(X:t where t:type):t = X
IqPair(X:t, Y:u where t:type, u:type):tuple(t, u) = (X, Y)
IqSwap(X:t, Y:u where t:type, u:type):tuple(u, t) = (Y, X)
IqIgnored(X:t where t:type):void = X
IqArray(X:[]t where t:type):[]t = X
IqOption(X:t where t:type):?t = option{X}
IqUnbox(B:gc_box(t) where t:type):t = B.V

# An explicit type parameter: its name in the body is the type variable
IqExplicit(t:type, X:t):t = X
IqExplicitType(t:type, X:t):type = t
IqExplicitBound(t:subtype(comparable), X:t):comparable = X

# A local whose type has a type variable
IqLocal(X:t where t:type):t =
    Y:t = X
    Y
IqLocalInferred(X:t where t:type):t =
    Y := X
    Y
IqLocalTuple(X:t, Y:u where t:type, u:type):tuple(u, t) =
    Z:tuple(u, t) = (Y, X)
    Z
IqLocalExplicit(t:type, X:t):?t =
    Y:?t = option{X}
    Y
IqLocalVar(X:t where t:type)<transacts>:t =
    var Y:t = X
    set Y = X
    Y

# A call: the type variable of the caller is the argument of the callee's
IqCall(X:t where t:type):t = IqId(X)
IqCallPair(X:t where t:type):tuple(t, int) = IqPair(X, 1)
IqCallExplicit(t:type, X:t):t = IqExplicit(t, X)
IqCallFunction(F(:t):t, X:t where t:type):t = F(X)
IqCallItself(X:t where t:type):t = IqCallItself(X)
IqCallOther(X:t where t:type):t = IqCallBack(X)
IqCallBack(X:t where t:type):t = IqCallOther(X)

# A bound: the value is what the bound is, and has the bound's members
IqBound(X:t where t:subtype(comparable)):comparable = X
IqBoundClass(X:t where t:subtype(iq_base)):iq_base = X
IqBoundMember(X:t where t:subtype(iq_base)):int = X.N
IqBoundMethod(X:t where t:subtype(iq_base)):int = X.Get()
IqBoundInherited(X:t where t:subtype(iq_derived)):int = X.N
IqBoundField(X:t where t:subtype(iq_struct)):int = X.A
IqBoundOfBound(X:t, Y:u where t:subtype(u), u:subtype(iq_base)):int = X.N
IqBoundCompare(X:t, Y:t where t:subtype(comparable))<decides><transacts>:t =
    X = Y
    X

# `X?`: a call of the function of `operator'?'` that the operand chooses, of an option or of a logic. It may fail.
iq_holder := class:
    O:?int = false
    N:int = 0
IqQueryResult()<transacts>:?int = false
IqQueryTake(X:int)<transacts>:int = X
IqQueryKeep(X:t where t:type)<transacts>:t = X
IqQuery(O:?int)<decides><transacts>:int = O?
IqQueryLogic(L:logic)<decides><transacts>:void = L?
IqQueryMember(C:iq_holder)<decides><transacts>:int = C.O?
IqQueryTwice(O:??int)<decides><transacts>:int = O??
IqQueryCall()<decides><transacts>:int = IqQueryResult()?
IqQueryThenMember(O:?iq_holder)<decides><transacts>:int = O?.N
IqQueryVar(P:?int)<decides><transacts>:int =
    var O:?int = P
    O?
IqQueryLocal(O:?int)<decides><transacts>:int =
    X := O?
    X
IqQueryArgument(O:?int)<decides><transacts>:int = IqQueryTake(O?)

# `X?` in the failure contexts
IqQueryInOption(O:?int):?int = option{O?}
IqQueryInNot(O:?int)<decides><transacts>:void =
    not O?
IqQueryInOr(O:?int):int = O? or 1
IqQueryInAnd(O:?int, P:?int)<decides><transacts>:int = O? and P?
IqQueryInLogic(L:logic):logic = logic{L?}

# `X?` of a type variable, and of the result of a function with one
IqQueryGeneric(O:?t where t:type)<decides><transacts>:t = O?
IqQueryOfGeneric(O:?int)<decides><transacts>:int = IqQueryKeep(O)?

# `X[..]` of a value that is no function: a call of the function of `operator'()'` that the value and the key choose. It may fail.
iq_indexed := class:
    N:int = 0
    T:tuple(int, int) = (1, 2)
    Fails()<decides><transacts>:int = 1
iq_field := struct:
    F:int = 0
IqIndexResult(A:[]int)<transacts>:[]int = A
IqIndexFails()<decides><transacts>:int = 1
IqIndex(A:[]int)<decides><transacts>:int = A[0]
IqIndexMap(M:[string]int)<decides><transacts>:int = M["a"]
IqIndexString(S:string)<decides><transacts>:char = S[0]
IqIndexNested(A:[][]int)<decides><transacts>:int = A[0][1]
IqIndexMapOfArray(M:[int][]int)<decides><transacts>:int = M[0][1]
IqIndexByIndex(A:[]int, B:[]int)<decides><transacts>:int = A[B[0]]
IqIndexSum(A:[]int, I:int)<decides><transacts>:int = A[I + 1]
IqIndexMember(A:[]iq_indexed)<decides><transacts>:int = A[0].N
IqIndexMethod(A:[]iq_indexed)<decides><transacts>:int = A[0].Fails[]
IqIndexField(A:[]iq_field)<decides><transacts>:int = A[0].F
IqIndexCall(A:[]int)<decides><transacts>:int = IqIndexResult(A)[0]
IqIndexOfQuery(O:?[]int)<decides><transacts>:int = O?[0]
IqIndexThenQuery(A:[]?int)<decides><transacts>:int = A[0]?
IqIndexTupleKey(M:[tuple(int, int)]int)<decides><transacts>:int = M[(1, 2)]
IqIndexLocal(A:[]int)<decides><transacts>:int =
    X := A[0]
    X
IqIndexArgument(A:[]int)<decides><transacts>:int = IqQueryTake(A[0])

# `X[..]` in the failure contexts
IqIndexInOption(A:[]int):?int = option{A[0]}
IqIndexInNot(A:[]int)<decides><transacts>:void =
    not A[0]
IqIndexInOr(A:[]int):int = A[0] or 1
IqIndexInAnd(A:[]int, B:[]int)<decides><transacts>:int = A[0] and B[0]
IqIndexInLogic(A:[]int):logic = logic{A[0]}

# `X[..]` of a `var`, which is read or written in part
IqIndexVar(A:[]int)<decides><transacts>:int =
    var B:[]int = A
    B[0]
IqIndexSet(A:[]int)<decides><transacts>:void =
    var B:[]int = A
    set B[0] = 1
IqIndexSetMap(A:[string]int)<decides><transacts>:void =
    var B:[string]int = A
    set B["a"] = 1
IqIndexSetNested(A:[][]int)<decides><transacts>:void =
    var B:[][]int = A
    set B[0][1] = 1

# A function called with brackets, and a function that is a value
IqCallFails()<decides><transacts>:int = IqIndexFails[]
IqCallMethod(C:iq_indexed)<decides><transacts>:int = C.Fails[]
IqCallParam(F:int->int):int = F(1)
IqCallVar():int =
    var F:int->int = IqCall
    F(1)

# `X(0)`: the element of a tuple
IqElement(T:tuple(int, string)):int = T(0)
IqElementLast(T:tuple(int, string)):string = T(1)
IqElementNested(T:tuple(int, tuple(string, float))):float = T(1)(1)
IqElementOfLiteral():int = (1, "a")(0)
IqElementVar(T:tuple(int, int))<transacts>:int =
    var U:tuple(int, int) = T
    U(0)
IqElementMember(C:iq_indexed):int = C.T(1)
IqElementOfIndex(A:[]tuple(int, string))<decides><transacts>:string = A[0](1)
IqElementIndexed(T:tuple([]int, int))<decides><transacts>:int = T(0)[T(1)]

# `X[..]` and `X(0)` of a type variable
IqIndexGeneric(A:[]t where t:type)<decides><transacts>:t = A[0]
IqIndexGenericMap(M:[t]u, K:t where t:subtype(comparable), u:type)<decides><transacts>:u = M[K]
IqElementGeneric(T:tuple(t, u) where t:type, u:type):u = T(1)
IqIndexOfGeneric(A:[]int)<decides><transacts>:int = IqQueryKeep(A)[0]

# `array{..}`: a CExprMakeArray of the join of its elements, each analyzed in the scope the macro is in with the element type of what is required
iq_key := class<unique>:
    N:int = 0
iq_literals := class:
    A:[]int = array{1, 2}
    M:[string]int = map{"a" => 1}
IqArrayData0:[]int = array{}
IqArrayData1:[]int = array{1, 2, 3}
IqArrayData2:[]float = array{1.0}
IqArrayData3:[]string = array{"a", "b"}
IqArrayData4:[][]int = array{array{1}, array{}}
IqArrayData5:[]any = array{1, "a"}
IqArrayData6:[]tuple(int, string) = array{(1, "a")}
IqArrayEmpty():[]int = array{}
IqArrayOfTwo():[]int = array{1, 2}
IqArrayOfParams(X:int, Y:int):[]int = array{X, Y}
IqArrayMixed():[]any = array{1, 2.0, "a"}
IqArrayComparable():[]comparable = array{1, "a"}
IqArrayFails()<decides><transacts>:[]int = array{IqIndexFails[], 2}
IqArrayIndexed()<decides><transacts>:int = array{1, 2}[0]
IqArraySum(A:[]int):[]int = A + array{1}
IqArrayLocal():[]int =
    X := array{1, 2}
    X
IqArrayLocalIn():[]int = array{Y := 1, Y}
IqArrayArgument():[]int = IqId(array{1, 2})
IqArrayInOption():?[]int = option{array{IqIndexFails[]}}
IqArrayNested():[][]int = array{array{1, 2}, array{3}}
IqArrayOfTuples():[]tuple(int, int) = array{(1, 2), (3, 4)}
IqArrayOfClasses()<transacts>:[]iq_base = array{iq_base{}, iq_derived{}}

# An array whose elements have flow types
IqArrayOfGeneric():[]int = array{IqId(1), 2}
IqArrayOfGenerics():[]int = array{IqId(1), IqId(2)}
IqArrayOfGenericsMixed():[]any = array{IqId(1), IqId("a")}
IqArrayInGeneric(X:t where t:type):[]t = array{X, X}
IqArrayInGenericCall(X:t where t:type):[]t = array{IqId(X)}
IqArrayLocalGeneric():[]int =
    A := array{IqId(1), 2}
    A

# `map{..}`: a CExprMakeMap of its pairs, each a CExprFunctionLiteral from the type of the key to the type of the value
IqMapData0:[int]int = map{}
IqMapData1:[int]string = map{1 => "a", 2 => "b"}
IqMapData2:[string][]int = map{"a" => array{1}}
IqMapEmpty():[int]int = map{}
IqMapOfTwo():[int]string = map{1 => "a", 2 => "b"}
IqMapOfParams(K:int, V:string):[int]string = map{K => V}
IqMapMixed():[comparable]any = map{1 => 1, "a" => 2.0}
IqMapFailsValue()<decides><transacts>:[int]int = map{1 => IqIndexFails[]}
IqMapIndexed()<decides><transacts>:string = map{1 => "a"}[1]
IqMapLocal():[string]int =
    M := map{"a" => 1}
    M
IqMapArgument():[int]int = IqId(map{1 => 2})
IqMapNested():[int][string]int = map{1 => map{"a" => 1}}
IqMapOfArray():[int][]int = map{1 => array{1, 2}}
IqMapTupleKey():[tuple(int, int)]int = map{(1, 2) => 3}
IqMapUniqueKey(K:iq_key):[iq_key]int = map{K => 1}
IqMapOptionKey():void =
    M := map{option{1.0} => 1}
IqMapInOption():?[int]int = option{map{1 => IqIndexFails[]}}
IqMapVar()<decides><transacts>:[int]int =
    var M:[int]int = map{}
    set M[1] = 2
    M

# A map whose values have flow types, and one of type variables
IqMapOfGeneric():[int]int = map{1 => IqId(2)}
IqMapInGeneric(K:t, V:u where t:subtype(comparable), u:type):[t]u = map{K => V}

# A map whose inferred key type has a flow type, which is read as it is at the literal
IqMapGenericKey():[int]int = map{IqId(1) => 2}
IqMapInferredGenericKey():void =
    M := map{IqId(1) => 2}
IqMapInferredLocalKey()<transacts>:void =
    F := IqQueryKeep
    M := map{F(1) => 2}
    F(iq_base{})
IqMapGenericKeys():void =
    M := map{IqId("a") => IqId(2), IqId("b") => 3}
IqMapGenericUniqueKey(K:iq_key):void =
    M := map{IqId(K) => 1}
IqMapGenericTupleKey():void =
    M := map{(IqId(1), IqId("a")) => 1}

# `X?`, `X[..]`, `X(0)`, `array{..}` and `map{..}` under `if` and `loop`
IqIfIndex(A:[]int):int =
    if (A[0] > 0) then 1 else 2
IqIfQuery(X:?int):int =
    if (X?) then 1 else 2
IqIfQueryDefinition(X:?int):int =
    if (V := X?) then V else 0
IqIfMapElement(M:[string]int, K:string):int =
    if (M[K] = 1) then 1 else 0
IqLoopIndex(A:[]int)<transacts>:void =
    var I:int = 0
    loop:
        if (not A[I]) then break
        set I = I + 1
IqIfArrays(B:logic):[]int =
    if (B?) then array{1} else array{2, 3}
IqIfMaps(B:logic):[string]int =
    if (B?) then map{"a" => 1} else map{}
IqIfIndexDefinition(A:[]int):[]int =
    if (X := A[0]) then array{X} else array{}
IqIfQueryGeneric(X:t, O:?t where t:type):t =
    if (Y := O?) then Y else X
IqLoopSum(A:[]int)<transacts>:int =
    var S:int = 0
    var I:int = 0
    loop:
        if (V := A[I]):
            set S = S + V
            set I = I + 1
        else:
            break
    S
IqIfTupleElement(T:tuple(int, ?int)):int =
    if (V := T(1)?) then V + T(0) else T(0)
IqIfMapOfArrays(M:[int][]int):[]int =
    if (R := M[0]) then R else array{}
IqIfArrayLocal(B:logic):void =
    X := if (B?) then array{1} else array{2}
IqIfMapLocal(B:logic):void =
    X := if (B?) then map{1 => 2} else map{3 => 4}
IqIfGenericArrays(B:logic):[]int =
    if (B?) then array{IqId(1)} else array{IqId(2)}
IqIfIndexAndQuery(A:[]int, O:?int):int =
    if (A[0] > 0, V := O?) then V else 0
IqIfNestedIndex(A:[][]int):int =
    if (R := A[0], V := R[0]) then V else 0
IqIfQueryTwice(O:??int):int =
    if (V := O??) then V else 0
