# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Calls of a function with type variables: the callee is instantiated, each type variable a pair of flow types of the analysis of the caller, which the argument and what is required of the result constrain (SemanticTypeUtils::Instantiate). A data value calls no function of the source that is not native, so the calls of those are in bodies; the built-in functions with type variables are called in data values too.

# What is called
gc_base := class:
    N:int = 0
gc_derived := class(gc_base):
    M:int = 1
gc_other := class(gc_base):
    L:int = 2
gc_box(t:type) := class:
    V:t
gc_host := class:
    Method(X:t where t:type):t = X
    CallsOwn():int = Method(1)

GcId(X:t where t:type):t = X
GcPair(X:t, Y:u where t:type, u:type):tuple(t, u) = (X, Y)
GcSame(X:t, Y:t where t:type):t = X
GcFirst(P:tuple(t, u) where t:type, u:type):t = P(0)
GcWrap(X:t where t:type):?t = option{X}
GcUnwrap(X:?t where t:type)<decides><transacts>:t = X?
GcSingle(X:t where t:type):[]t = array{X}
GcHead(A:[]t where t:type)<decides><transacts>:t = A[0]
GcLookup(M:[int]t where t:type)<decides><transacts>:t = M[0]
GcMapOf(K:int, V:t where t:type):[int]t = map{K => V}
GcApply(F:type{_(:t):u}, X:t where t:type, u:type):u = F(X)
GcTwice(F:type{_(:t):t}, X:t where t:type):t = F(F(X))
GcGet(B:gc_box(t) where t:type):t = B.V
GcZero(t:type, X:t):t = X
GcConv(t:type, u:type, X:t, Y:u):tuple(t, u) = (X, Y)
GcSub(X:t where t:subtype(gc_base)):t = X
GcTry(X:t where t:type)<decides><transacts>:t = X
GcWait(X:t where t:type)<suspends>:t = X
GcPure(X:t where t:type)<computes>:t = X
GcInc(X:int):int = X

# One type variable, and one that is two parameters
GcOneInt():int = GcId(1)
GcOneParam(X:float):float = GcId(X)
GcOneString():string = GcId("a")
GcSameInts():int = GcSame(1, 2)
GcSameParams(X:float, Y:float):float = GcSame(X, Y)
GcSameJoin():comparable = GcSame(1, 2.0)
GcSameJoinAny():any = GcSame(1, false)

# Several type variables
GcTwo():tuple(int, float) = GcPair(1, 2.0)
GcTwoParams(X:int, Y:logic):tuple(int, logic) = GcPair(X, Y)

# A type variable in a tuple, an option, an array, a map, a function type and an instance of a parametric class
GcInTuple():int = GcFirst((1, 2.0))
GcInTupleArguments():int = GcFirst(1, 2.0)
GcInTupleParam(X:tuple(float, int)):float = GcFirst(X)
GcInOption():?int = GcWrap(1)
GcInOptionParam(X:?float)<decides><transacts>:float = GcUnwrap[X]
GcInArray():[]int = GcSingle(1)
GcInArrayParam(X:[]float)<decides><transacts>:float = GcHead[X]
GcInMap():[int]float = GcMapOf(1, 2.0)
GcInMapParam(X:[int]float)<decides><transacts>:float = GcLookup[X]
GcInFunction():int = GcApply(GcInc, 1)
GcInFunctionParam(X:int):int = GcApply(GcInc, X)
GcInFunctionTwice():int = GcTwice(GcInc, 1)
GcInInstance(X:gc_box(int)):int = GcGet(X)
GcInInstanceFloat(X:gc_box(float)):float = GcGet(X)

# A function with type variables that is an argument
GcGenericArgument():int = GcApply(GcId, 1)
GcGenericArgumentTwice():float = GcTwice(GcId, 2.0)
GcGenericLocal():int =
    G := GcId
    G(1)

# An explicit type parameter
GcExplicit():int = GcZero(int, 1)
GcExplicitParam(X:float):float = GcZero(float, X)
GcExplicitClass(X:gc_base):gc_base = GcZero(gc_base, X)
GcExplicitSubclass(X:gc_derived):gc_base = GcZero(gc_base, X)
GcExplicitLogic():logic = GcZero(logic, false)
GcExplicitWider():comparable = GcZero(comparable, 1)
GcExplicitTwo():tuple(int, float) = GcConv(int, float, 1, 2.0)

# A bound
GcBound(X:gc_derived):gc_derived = GcSub(X)
GcBoundItself(X:gc_base):gc_base = GcSub(X)
GcBoundWider(X:gc_derived):gc_base = GcSub(X)

# Classes for a type variable
GcClass(X:gc_base):gc_base = GcId(X)
GcClassWider(X:gc_derived):gc_base = GcId(X)
GcClassSame(X:gc_derived):gc_derived = GcId(X)
GcClassJoin(X:gc_base, Y:gc_derived):gc_base = GcSame(X, Y)
GcClassJoinSiblings(X:gc_derived, Y:gc_other):gc_base = GcSame(X, Y)
GcClassInOption(X:gc_derived):?gc_base = GcWrap(X)
GcClassNested(X:gc_derived, Y:gc_other):?gc_base = GcWrap(GcSame(X, Y))

# A method with type variables
GcMethod(X:gc_host):int = X.Method(1)
GcMethodParam(X:gc_host, Y:float):float = X.Method(Y)

# A member of the result: the type of the context, a flow type, is constrained to the class of the member
gc_covariant(t:type) := class:
    Property:t
gc_host_sub := class(gc_host):
    Other:int = 1
GcMake(X:t where t:type):gc_covariant(t) =
    gc_covariant(t){Property := X}
GcMemberOfInstance()<decides>:void =
    GcId(GcMake(1)).Property = 1
GcMemberOfParam(X:gc_covariant(int))<decides>:void =
    GcId(X).Property = 1
GcMemberInherited(X:gc_derived):int = GcId(X).N
GcMethodInherited(X:gc_host_sub):int = GcId(X).Method(1)

# The result against a required type that is wider
GcWiderComparable():comparable = GcId(1)
GcWiderAny():any = GcId(1)
GcWiderRational():rational = GcId(1)
GcWiderTuple():tuple(int, float) = GcId((1, 2.0))
GcWiderArray():[]int = GcId((1, 2))

# The result as the argument of another call
GcNested():int = GcId(GcId(1))
GcNestedTwo():tuple(int, float) = GcPair(GcId(1), GcId(2.0))
GcNestedThree(X:float):float = GcId(GcId(GcId(X)))
GcNestedTuple(X:int):tuple(int, tuple(int, int)) = GcPair(GcId(X), GcPair(X, X))

# The result ignored, and the result as the value of a local
GcIgnored():void =
    GcId(1)
GcIgnoredFirst():int =
    GcId(2.0)
    GcPair(1, "a")
    1
GcLocal():int =
    X := GcId(1)
    X
GcLocalTyped():int =
    X:int = GcId(1)
    X
GcLocalNested():float =
    X:float = GcId(GcId(2.0))
    GcId(X)

# Effects of the callee
GcDecides()<decides><transacts>:int = GcTry[1]
GcSuspends()<suspends>:float = GcWait(2.0)

# A set of functions one of which has a type variable
GcOver(X:int):int = X
GcOver(X:float):int = 0
GcOver(X:[]t where t:type):int = 1
GcOverInt():int = GcOver(1)
GcOverFloat():int = GcOver(2.0)
GcOverArray(X:[]float):int = GcOver(X)
GcOverArrayOfInt(X:[]int):int = GcOver(X)

# The built-in operators, whose functions have a type variable: `+` is of an array, `=` and `<>` of a subtype of `comparable`
GcIntArray:[]int = (1, 2)
GcAddInt:int = 1 + 2
GcAddThree:int = 1 + 2 + 3
GcAddFloat:float = 1.0 + 2.0
GcAddArray:[]int = GcIntArray + GcIntArray
GcAddString:string = "a" + "b"
gc_values := class:
    Sum:int = 1 + 2
    Both:[]int = GcIntArray + GcIntArray
GcAddParams(X:int, Y:int):int = X + Y
GcAddArrays(X:[]float, Y:[]float):[]float = X + Y
GcAddStrings(X:string):string = X + "b"
GcConcatenateParams(X:[string]int, Y:[string]int):[string]int = ConcatenateMaps(X, Y)
GcEqual(X:int, Y:int)<decides><transacts>:int =
    X = Y
    X <> 3
    X
GcEqualFloat(X:float, Y:float)<decides><transacts>:float = X = Y
GcEqualString(X:string)<decides><transacts>:string = X = "a"

# What reads a result that is a flow type: `or` joins its sides into a new flow type, `not` and `option{..}` ask what it is, and the name of an archetype can be of one
GcOr(A:[]int):int = GcHead[A] or GcId(1)
GcOrBoth(A:[]int, B:[]int):int = GcHead[A] or GcHead[B] or 4
GcOrJoin(A:[]int):any = GcHead[A] or GcId(5.0)
GcOrArgument(A:[]int):int = GcId(GcHead[A] or 6)
GcOrLocal(A:[]int):int =
    X := GcHead[A] or GcId(7)
    X
GcNot(A:[]int)<decides><transacts>:void =
    not GcHead[A]
GcNotLogic(X:int):logic = logic{not GcTry[X]}
GcOption(A:[]int):?int = option{GcHead[A]}
GcOptionRequired(A:[]int):??int = GcWrap(option{GcHead[A]})
GcArchetype():gc_base = (GcPure(gc_base)){}
GcArchetypeLocal():gc_base =
    T := GcId(gc_base)
    T{N := GcId(1)}

# A return type that is a type of a type variable: the callee's type has the two slots of the variable in a type type
GcSubtype(X:t where t:type):subtype(t) = t
GcSubtypeOf(t:type):subtype(t) = t
GcTakeSubtype(T:subtype(gc_base)):void = {}
GcTakeIntSubtype(T:subtype(int)):void = {}
GcSubtypes():void =
    A:subtype(int) = GcSubtype(1)
    B:subtype(gc_base) = GcSubtypeOf(gc_derived)
    GcTakeSubtype(GcSubtypeOf(gc_derived))
    GcTakeIntSubtype(GcSubtype(2))
    C := GcId(GcSubtype(3))
    D := GcId(GcSubtypeOf(int))
    GcTakeIntSubtype(GcId(GcSubtypeOf(int)))
    GcTakeSubtype(GcId(gc_derived))
