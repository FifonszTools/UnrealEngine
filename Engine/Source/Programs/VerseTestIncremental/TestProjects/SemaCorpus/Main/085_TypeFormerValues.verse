# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A type former as a value in a body: `[]t`, `[k]t`, `?t`, `t->u`, `tuple(..)`, `generator(..)` and the subtype formers, as the result of a function, as an argument, as an element and as the operand of another former. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

TfvClass := class{}

TfvConcrete := class<concrete>{}

TfvEnum := enum{A}

TfvStruct := struct{}

TfvTake(T:type):void = {}

TfvTake2(T:type, U:type):void = {}

TfvInc(X:int):int = X

# Each former as the result of a function
TfvArray():type = []int

TfvOption():type = ?int

TfvParenthesizedOption():type = ?(int)

TfvArrow():type = int->int

TfvTuple():type = tuple(int, float)

TfvMap():type = [int]float

TfvFloatKey():type = [float]int

TfvGenerator():type = generator(int)

# The subtype formers
TfvSubtype():type = subtype(TfvClass)

TfvCastable():type = castable_subtype(TfvClass)

TfvConcreteSubtype():type = concrete_subtype(TfvConcrete)

TfvCastableConcrete():type = castable_concrete_subtype(TfvConcrete)

# A former of a former, and of an enum, a struct and a class
TfvArrowOfFormers():type = [][]int->?int

TfvEnumArray():type = []TfvEnum

TfvStructKey():type = [TfvStruct]int

TfvOfClass():void =
    TfvTake([]TfvClass)
    TfvTake(?TfvClass)
    TfvTake(TfvClass->TfvClass)
    TfvTake(tuple(TfvClass, TfvClass))

# As an element of an array, of a tuple and of an option
TfvArrayOfTypes():[]type = array{[]int, ?int, int->int}

TfvPair():tuple(type, type) = ([]int, ?int)

TfvOptionOf():?type = option{[]int}

# As an argument
TfvArguments():void =
    TfvTake2([][]int, ?[]int)
    TfvTake(tuple(int))
    TfvTake(tuple())
    TfvTake(subtype(TfvClass))
    TfvTake(castable_subtype(TfvClass))

# A local whose type is a former
TfvLocal():void =
    X:int->int = TfvInc
    Y:[]int = array{1}
    Z:?int = false
    W:tuple(int, float) = (1, 2.0)
