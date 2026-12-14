# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `not`, `and`, `or`, `option{..}` and `logic{..}`, with the conditions the analysis of a call handles: a call of a function that may fail, a method that may fail, `<` and `>`. Each form with its result used and ignored, with a definition in each of its parts, inside each other form, under each kind of required type, and `or` with the join of each pair of kinds of type. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

FcxPos(X:int)<decides><transacts>:int =
    X > 0

FcxId(X:int):int = X

FcxTakesLogic(B:logic):logic = B

FcxTakesOption(O:?int):?int = O

fcx_c := class:
    V:int = 0
    M(X:int)<decides><transacts>:int =
        X > V

fcx_base := class {}
fcx_left := class(fcx_base) {}
fcx_right := class(fcx_base) {}
fcx_sub := class(fcx_left) {}
fcx_face := interface {}
fcx_impl := class(fcx_face) {}
fcx_color := enum { Red, Green }

fcx_arch := class:
    A:int = 0
    B:logic = false
    O:?int = false
    Any:any = 0
    M(X:int)<decides><transacts>:int =
        X > A

fcx_arch_s := struct:
    A:int = 0
    O:?int = false

# `or`: the left side is a failure context of its own, the right side has the context of the `or`
FcxOrValue(X:int):int =
    FcxPos[X] or 0

FcxOrIgnored(X:int):void =
    FcxPos[X] or 0
    X

# An `or` may fail where its right side may
FcxOrBothFail(X:int, Y:int)<decides><transacts>:int =
    FcxPos[X] or FcxPos[Y]

FcxOrChain(X:int, Y:int):int =
    FcxPos[X] or FcxPos[Y] or 0

FcxOrLeftOr(X:int, Y:int):int =
    (FcxPos[X] or FcxPos[Y]) or 0

FcxOrRightOr(X:int, Y:int):int =
    FcxPos[X] or (FcxPos[Y] or 0)

FcxOrCompare(X:int):int =
    (X > 0) or 0

FcxOrMethod(C:fcx_c, X:int):int =
    C.M[X] or 0

FcxOrLocal(X:int):int =
    Y:int = FcxPos[X] or 0
    Y

FcxOrVar(X:int):int =
    var Y:int = 0
    set Y = FcxPos[X] or 1
    Y

FcxOrArgument(X:int):int =
    FcxPos[FcxPos[X] or 1] or 2

FcxOrArgumentOfCall(X:int):int =
    FcxId(FcxPos[X] or 0)

FcxOrTuple(X:int, Y:int):tuple(int, int) =
    (FcxPos[X], FcxPos[Y]) or (0, 0)

# Each side of an `or` has a scope of its own: both may define the same name, and so may a second `or`
FcxOrDefinition(X:int):int =
    (Y := FcxPos[X]) or 0

FcxOrBothSides(X:int):int =
    (Y := FcxPos[X]) or (Y := 0)

FcxOrTwice(X:int):int =
    (Y := FcxPos[X]) or 0
    (Y := FcxPos[X]) or 0

FcxOrRightTwice(X:int):int =
    FcxPos[X] or (Y := 0)
    FcxPos[X] or (Y := 0)

# `or` under a required type
FcxOrFloat(X:int):float =
    (FcxPos[X] and 1.0) or 2.0

FcxOrRational(X:int):rational =
    FcxPos[X] or 0

FcxOrVoid(X:int):void =
    FcxPos[X] or 0

# `not`: the operand is a failure context, the `not` itself may fail
FcxNotBody(X:int)<decides><transacts>:void =
    not FcxPos[X]

FcxNotUsed(X:int)<decides><transacts>:logic =
    not FcxPos[X]

FcxNotNot(X:int)<decides><transacts>:void =
    not not FcxPos[X]

FcxNotInOr(X:int):logic =
    (not FcxPos[X]) or false

FcxNotAnd(X:int, Y:int)<decides><transacts>:void =
    not (FcxPos[X] and FcxPos[Y])

FcxNotOr(X:int, Y:int)<decides><transacts>:void =
    not (FcxPos[X] or FcxPos[Y])

# The operand of a `not` has a scope of its own
FcxNotDefinition(X:int)<decides><transacts>:void =
    not (Y := FcxPos[X], FcxPos[Y])

FcxNotTwice(X:int)<decides><transacts>:void =
    not (Y := FcxPos[X])
    not (Y := FcxPos[X])

# `and`: both sides have the context of the `and`, which may fail, and its type is that of the right side
FcxAndBody(X:int, Y:int)<decides><transacts>:int =
    FcxPos[X] and FcxPos[Y]

FcxAndValue(X:int)<decides><transacts>:int =
    FcxPos[X] and 1

FcxAndIgnored(X:int, Y:int)<decides><transacts>:void =
    FcxPos[X] and FcxPos[Y]
    X

FcxAndChain(X:int, Y:int, Z:int)<decides><transacts>:int =
    FcxPos[X] and FcxPos[Y] and FcxPos[Z]

FcxAndInOr(X:int, Y:int):int =
    (FcxPos[X] and FcxPos[Y]) or 0

FcxAndRightOr(X:int, Y:int)<decides><transacts>:int =
    FcxPos[X] and (FcxPos[Y] or 0)

# Both sides of an `and` are in one scope: the right side sees what the left side defines
FcxAndDefinition(X:int)<decides><transacts>:int =
    (Y := FcxPos[X]) and FcxPos[Y]

FcxAndRightSees(X:int)<decides><transacts>:int =
    (Y := FcxPos[X]) and (Z := FcxPos[Y]) and FcxPos[Z]

FcxAndTwice(X:int)<decides><transacts>:int =
    (Y := FcxPos[X]) and FcxPos[Y]
    (Y := FcxPos[X]) and FcxPos[Y]

# `option{..}`: the value is a failure context, and has the value type of a required option as its required type
FcxOption(X:int):?int =
    option{FcxPos[X]}

FcxOptionValue():?int =
    option{1}

FcxOptionIgnored(X:int):void =
    option{FcxPos[X]}
    X

FcxOptionNested(X:int):??int =
    option{option{FcxPos[X]}}

FcxOptionFloat():?float =
    option{1.0}

FcxOptionRational():?rational =
    option{1}

FcxOptionComparable(X:int):?comparable =
    option{FcxPos[X]}

FcxOptionOfClass(L:fcx_left):?fcx_base =
    option{L}

FcxOptionNot(X:int):?logic =
    option{not FcxPos[X]}

FcxOptionAnd(X:int, Y:int):?int =
    option{FcxPos[X] and FcxPos[Y]}

FcxOptionLocal(X:int):int =
    O:?int = option{FcxPos[X]}
    X

FcxOptionInferred(X:int):?int =
    O := option{FcxPos[X]}
    O

FcxOptionVar(X:int):?int =
    var O:?int = false
    set O = option{FcxPos[X]}
    O

FcxOptionArgument(X:int):?int =
    FcxTakesOption(option{FcxPos[X]})

# An `option{..}` where no option is required
FcxOptionAsComparable():comparable =
    option{1}

FcxOptionAsAny():any =
    option{1}

FcxOptionAsVoid():void =
    option{1}

# Several expressions of an `option{..}`: a tuple with commas, a block with semicolons or lines
FcxOptionTuple():?tuple(int, int) =
    option{1, 2}

FcxOptionTupleRequired(X:int):?tuple(int, float) =
    option{FcxPos[X], 1.0}

FcxOptionStatements(X:int):?int =
    option{Y := FcxPos[X]; Y}

FcxOptionLines(X:int):?int =
    option:
        Y := FcxPos[X]
        FcxPos[Y]

# An `option{..}` has a scope of its own
FcxOptionDefinition(X:int):?int =
    option{Y := FcxPos[X]}

FcxOptionTwice(X:int):?int =
    option{Y := FcxPos[X]}
    option{Y := FcxPos[X]}

FcxOptionBlockTwice(X:int):?int =
    option{Y := FcxPos[X]; Y}
    option{Y := FcxPos[X]; Y}

# `logic{..}`: the clause is a failure context that has to be able to fail
FcxLogic(X:int):logic =
    logic{FcxPos[X]}

FcxLogicIgnored(X:int):void =
    logic{FcxPos[X]}
    X

FcxLogicCompare(X:int):logic =
    logic{X < 3}

FcxLogicNot(X:int):logic =
    logic{not FcxPos[X]}

FcxLogicAnd(X:int, Y:int):logic =
    logic{FcxPos[X] and FcxPos[Y]}

FcxLogicOr(X:int, Y:int):logic =
    logic{FcxPos[X] or FcxPos[Y]}

FcxLogicTuple(X:int, Y:int):logic =
    logic{FcxPos[X], FcxPos[Y]}

FcxLogicInOption(X:int):?logic =
    option{logic{FcxPos[X]}}

FcxLogicOfOption(X:int):logic =
    logic{option{FcxPos[X]}, FcxPos[X]}

FcxLogicArgument(X:int):logic =
    FcxTakesLogic(logic{FcxPos[X]})

FcxLogicAsAny(X:int):any =
    logic{FcxPos[X]}

FcxLogicVar(X:int):logic =
    var B:logic = false
    set B = logic{FcxPos[X]}
    B

# A `logic{..}` has a scope of its own
FcxLogicDefinition(X:int):logic =
    logic{Y := FcxPos[X]; FcxPos[Y]}

FcxLogicTwice(X:int):logic =
    logic{Y := FcxPos[X]}
    logic{Y := FcxPos[X]}

# The type of an `or` is the join of the types of its sides
FcxJoinInts(X:int):int =
    (FcxPos[X] and 1) or 2

FcxJoinIntRanges(X:int):int =
    (FcxPos[X] and 5) or (FcxPos[X] and 10) or 1

FcxJoinClasses(X:int, L:fcx_left, R:fcx_right):fcx_base =
    (FcxPos[X] and L) or R

FcxJoinSubclass(X:int, L:fcx_left, S:fcx_sub):fcx_left =
    (FcxPos[X] and L) or S

FcxJoinClassInterface(X:int, L:fcx_left, I:fcx_impl):any =
    (FcxPos[X] and L) or I

FcxJoinInterface(X:int, F:fcx_face, I:fcx_impl):fcx_face =
    (FcxPos[X] and F) or I

FcxJoinIntFloat(X:int):comparable =
    (FcxPos[X] and 1) or 2.0

FcxJoinIntString(X:int):comparable =
    (FcxPos[X] and 1) or "a"

FcxJoinFalseInt(X:int):comparable =
    (FcxPos[X] and false) or 1

FcxJoinLogics(X:int):logic =
    (FcxPos[X] and true) or false

FcxJoinStrings(X:int):string =
    (FcxPos[X] and "a") or "b"

FcxJoinOptions(X:int):?comparable =
    (FcxPos[X] and option{1}) or option{1.0}

FcxJoinOptionFalse(X:int):?int =
    (FcxPos[X] and option{1}) or false

FcxJoinArrays(X:int, A:[]int, B:[]float):[]comparable =
    (FcxPos[X] and A) or B

FcxJoinTupleArray(X:int, A:[]int):[]int =
    (FcxPos[X] and (1, 2)) or A

FcxJoinTuples(X:int):tuple(int, comparable) =
    (FcxPos[X] and (1, 2)) or (3, 4.0)

FcxJoinEnums(X:int):fcx_color =
    (FcxPos[X] and fcx_color.Red) or fcx_color.Green

FcxJoinIntVoid(X:int):void =
    (FcxPos[X] and 1) or block{}

FcxJoinTypes(X:int):type =
    (FcxPos[X] and int) or float

# In the value of data, of a module and of a class, and in a method
FcxData1:?int = option{1}
FcxData2:logic = logic{1 < 2}
FcxData3:int = (1 < 2) or 0

fcx_d := class:
    M1:?int = option{1}
    M2:logic = logic{1 < 2}
    M3:int = (1 < 2) or 0
    F(X:int)<decides><transacts>:int =
        (not FcxPos[X]) and M[X]
    M(X:int)<decides><transacts>:int =
        X > 0

# An archetype under a form
FcxArchInOption(X:int):?fcx_arch =
    option{fcx_arch{A := X}}

FcxArchInOptionFails(X:int):?fcx_arch =
    option{fcx_arch{A := FcxPos[X]}}

FcxArchInLogic(X:int):logic =
    logic{FcxPos[fcx_arch{A := X}.A]}

FcxArchInNot(X:int)<decides><transacts>:void =
    not fcx_arch{A := X}.M[X]

FcxArchInAnd(X:int)<decides><transacts>:fcx_arch =
    FcxPos[X] and fcx_arch{A := X}

FcxArchInOr(X:int):fcx_arch =
    (FcxPos[X] and fcx_arch{A := X}) or fcx_arch{}

FcxArchStructInOr(X:int):fcx_arch_s =
    (FcxPos[X] and fcx_arch_s{A := X}) or fcx_arch_s{}

# A form under the argument of an archetype
FcxOptionInArch(X:int):fcx_arch =
    fcx_arch{O := option{FcxPos[X]}}

FcxLogicInArch(X:int):fcx_arch =
    fcx_arch{B := logic{FcxPos[X]}}

FcxOrInArch(X:int):fcx_arch =
    fcx_arch{A := FcxPos[X] or 1}

FcxAndInArch(X:int)<decides><transacts>:fcx_arch =
    fcx_arch{A := FcxPos[X] and X}

FcxNotInArch(X:int)<decides><transacts>:fcx_arch =
    fcx_arch{Any := not FcxPos[X]}

FcxOrInStructArch(X:int):fcx_arch_s =
    fcx_arch_s{A := FcxPos[X] or 1, O := option{FcxPos[X]}}

# Both: a form under an argument of an archetype under a form
FcxArchBoth(X:int):?fcx_arch =
    option{fcx_arch{A := FcxPos[X] or 1, B := logic{FcxPos[X]}}}

# A local of a form under an argument
FcxLocalInArch(X:int)<decides><transacts>:fcx_arch =
    fcx_arch{A := (Y := FcxPos[X]) and Y}

# In the default of a member and in a method
fcx_arch_d := class:
    M1:?fcx_arch_s = option{fcx_arch_s{}}
    M2:fcx_arch_s = fcx_arch_s{O := option{1}, A := (1 < 2) or 0}
    M3:?fcx_arch = option{fcx_arch{}}
    M4:fcx_arch = fcx_arch{O := option{1}, B := logic{1 < 2}}
    F(X:int)<decides><transacts>:fcx_arch =
        (not FcxPos[X]) and fcx_arch{B := logic{M[X]}}
    M(X:int)<decides><transacts>:int =
        X > 0
