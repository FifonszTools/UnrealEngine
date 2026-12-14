# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Tuple values against a required type: what is required of each element is a flow type, which the tuple of them being below what is required of the tuple constrains (GetRequiredTupleType). A `false` reads what is required of it: it is an option where an option is, and a logic elsewhere.

# Data values against a tuple, an array, a top type, an option in an element and an alias
LfTuple:tuple(int, logic) = (1, false)
LfTupleOption:tuple(int, ?int) = (1, false)
LfTupleOptions:tuple(?int, ?logic, int) = (false, false, 3)
LfArray:[]int = (1, 2)
LfArrayOption:[]?int = (false, false)
LfArrayLogic:[]logic = (false, true)
LfAny:any = (1, false)
LfAnyThree:any = (false, true, 2.0)
LfComparable:comparable = (1, false)
LfVoid:void = (1, false)
lf_pair := tuple(int, ?int)
lf_pairs := []lf_pair
LfAlias:lf_pair = (1, false)
LfAliasArray:lf_pairs = ((1, false), (2, false))
LfOptionOfTuple:?tuple(int, int) = false

# Nested: what is required of the inner tuple is the flow type of the outer element
LfNestedAny:any = ((1, 2), 3)
LfNestedAnyDeep:any = ((1, false), (false, (true, 2)))
LfNestedTupleAny:tuple(any, any) = ((1, false), (false, 2))
LfNestedTuple:tuple(int, tuple(?int, any)) = (1, (false, false))
LfNestedArrayInTuple:tuple([]?int, int) = ((false, false), 1)
LfNestedTupleInArray:[]tuple(int, ?int) = ((1, false), (2, false))
LfNestedArrays:[][]?int = ((false, false), (false, false))
LfNestedArrayAny:[]any = ((1, false), false)
LfNestedComparable:comparable = ((1, false), (false, 2))
lf_options := tuple(?int, ?int)
LfNestedAlias:tuple(lf_options, lf_options) = ((false, false), (false, false))

# In bodies: the result, a local, the argument of a call
LfResultAny():any = (1, (2, false))
LfResultTuple():tuple(?int, []?int) = (false, (false, false))
LfLocal():void =
    X:tuple(any, ?int) = (false, false)
LfLocalNested():int =
    X:any = ((1, false), false)
    0
LfTakesAny(A:any, B:?int):int = 0
LfTakesTuple(A:tuple(?int, any)):int = 0
LfTakesArray(A:[]?int, B:any):int = 0
LfTakesOptions(A:?int, B:?logic):int = 0
LfCallAny():int = LfTakesAny((1, false), false)
LfCallTuple():int = LfTakesTuple((false, false))
LfCallArray():int = LfTakesArray((false, false), (false, 1))
LfCallOptions():int = LfTakesOptions(false, false)

# Named elements, in the argument of a call
LfNamed(A:int, ?B:int = 1):int = A
LfNamedTwo(?A:int = 0, ?B:int = 1):int = A
LfNamedOne(?A:int = 0):int = A
LfNamedAny(A:any, ?B:int = 0):int = 0
LfNamedTuple(A:int, ?B:tuple(int, int) = (0, 0)):int = A
LfNamedTop(A:int, ?B:any = 0):int = A
LfCallNamed():int = LfNamed(1, ?B := 2)
LfCallNamedDefault():int = LfNamed(1)
LfCallNamedTwo():int = LfNamedTwo(?A := 2, ?B := 3)
LfCallNamedTwoSwapped():int = LfNamedTwo(?B := 3, ?A := 2)
LfCallNamedTwoOne():int = LfNamedTwo(?B := 3)
LfCallNamedOne():int = LfNamedOne(?A := 2)
LfCallNamedAny():int = LfNamedAny((1, false), ?B := 2)
LfCallNamedTuple():int = LfNamedTuple(1, ?B := (2, 3))
LfCallNamedTop():int = LfNamedTop(1, ?B := (2, (false, 3)))
