# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Module-level data definitions whose type is a function type, a type of types, a generator or a range of numbers. Every fact `semacompare Main` lists of this file is expected to be `same`.

# Functions, as values of the function types
TypeFormsIntToInt(X:int):int = X
TypeFormsPairToInt(X:int, Y:int):int = X
TypeFormsZero():int = 0
TypeFormsNamed(X:int, ?Y:float = 1.0):int = X

# Arrows: a function of the default effects. The domain of the positive type is the negative type of the domain.
ArrowIntToInt:int -> int = TypeFormsIntToInt
ArrowIntToIntAgain:int->int = TypeFormsIntToInt
ArrowIntToVoid:int -> void = TypeFormsIntToInt
ArrowTupleToInt:tuple(int, int) -> int = TypeFormsPairToInt
ArrowEmptyTupleToInt:tuple() -> int = TypeFormsZero
ArrowToArrow:?(int -> int -> int) = false
ArrowArray:[](int -> int) = array{}
ArrowOfFormers:?([]int -> ?float) = false
ArrowOfClass:?(nominal_class -> nominal_class) = false
ArrowMap:[int](string -> int) = map{}

# `type{_(..):t}`: no parameters are the empty tuple, one parameter is its type, more are a tuple
FunctionNoParams:type{_():int} = TypeFormsZero
FunctionOneParam:type{_(:int):int} = TypeFormsIntToInt
FunctionOneNamedParam:type{_(X:int):int} = TypeFormsIntToInt
FunctionTwoParams:type{_(X:int, Y:int):int} = TypeFormsPairToInt
FunctionTwoUnnamedParams:?type{_(:int, :float):int} = false
FunctionTupleParam:?type{_(:tuple(int, float)):int} = false
FunctionNestedTuple:?type{_((A:int, B:int), C:int):int} = false
FunctionArray:[]type{_(:int):int} = array{}
FunctionOfArrow:?type{_(:int -> int):[]int} = false
FunctionToArrow:?type{_():int -> int} = false
FunctionOfClass:?type{_(:nominal_class):nominal_class} = false
FunctionToVoid:?type{_(:any):void} = false

# Named parameters: a named type, and the tuple says where they start
FunctionNamedParam:type{_(X:int, ?Y:float = 1.0):int} = TypeFormsNamed
FunctionNamedNoDefault:?type{_(X:int, ?Y:float):int} = false
FunctionOnlyNamed:?type{_(?Y:float):int} = false
FunctionOnlyNamedDefault:?type{_(?Y:float = 1.0):int} = false
FunctionTwoNamed:?type{_(?A:int, ?B:int = 2):int} = false
FunctionNamedAfterTwo:?type{_(:int, :int, ?C:logic):void} = false

# A parameter that is a function
FunctionParam:?type{_(G(:int):float):int} = false
FunctionParams:?type{_(G(:int):float, H(:int, ?Z:int):int):int} = false
FunctionParamNoParams:?type{_(G():int):int} = false

# A closed function is another type
FunctionClosed:?type{_(:int)<closed>:int} = false

# Effects: each specifier takes effects from the default of a function and adds its own
TypeFormsTransacts(X:int)<transacts>:int = X
FunctionTransactsValue:type{_(:int)<transacts>:int} = TypeFormsTransacts
FunctionTransacts:?type{_(:int)<transacts>:int} = false
FunctionComputes:?type{_(:int)<computes>:int} = false
FunctionConverges:?type{_()<converges>:void} = false
FunctionReads:?type{_()<reads>:void} = false
FunctionWrites:?type{_()<writes>:void} = false
FunctionAllocates:?type{_()<allocates>:void} = false
FunctionWritesAllocates:?type{_()<writes><allocates>:void} = false
FunctionReadsWritesAllocates:?type{_()<reads><writes><allocates>:void} = false
FunctionDecides:?type{_(:int)<decides><transacts>:int} = false
FunctionComputesDecides:?type{_()<computes><decides>:void} = false
FunctionSuspends:?type{_()<suspends>:void} = false
FunctionSuspendsComputes:?type{_()<suspends><computes>:void} = false
FunctionPredicts:?type{_()<transacts><predicts>:void} = false
FunctionClosedComputes:?type{_(:int)<closed><computes>:int} = false
FunctionParamTransacts:?type{_(G(:int)<transacts>:float, H(:int)<computes><decides>:int):int} = false
FunctionToTransacts:?type{_(:int)<computes>:int -> int} = false

# Types of types
SubtypeInt:subtype(int) = int
SubtypeIntAgain:subtype(int) = int
SubtypeComparable:subtype(comparable) = int
SubtypeAny:subtype(any) = int
SubtypeArray:[]subtype(int) = array{}
SubtypeOfFormer:?subtype([]int) = false
SubtypeOfSubtype:?subtype(subtype(int)) = false
SubtypeOfArrow:?subtype(int -> int) = false
CastableSubtypeAny:?castable_subtype(any) = false
ConcreteSubtypeAny:?concrete_subtype(any) = false
ConcreteSubtypeComparable:?concrete_subtype(comparable) = false
CastableConcreteSubtypeAny:?castable_concrete_subtype(any) = false
CastableSubtypeFalse:?castable_subtype(false) = false
CastableSubtypeValue:castable_subtype(any) = nominal_concrete_class
ConcreteSubtypeValue:concrete_subtype(any) = nominal_concrete_class
CastableConcreteSubtypeValue:castable_concrete_subtype(any) = nominal_concrete_class
SubtypeClass:subtype(nominal_class) = nominal_class
SubtypeClassAgain:subtype(nominal_class) = nominal_class
SubtypeInterface:?subtype(nominal_interface) = false
SubtypeStruct:?subtype(nominal_struct) = false
SubtypeClassArray:[]subtype(nominal_class) = array{}
SubtypeOfClassArray:?subtype([]nominal_class) = false
SubtypeOfClassArrow:?subtype(nominal_class -> nominal_class) = false
CastableSubtypeClass:?castable_subtype(nominal_class) = false
ConcreteSubtypeClass:concrete_subtype(nominal_concrete_class) = nominal_concrete_class
ConcreteSubtypeStruct:?concrete_subtype(nominal_concrete_struct) = false
CastableConcreteSubtypeClass:?castable_concrete_subtype(nominal_concrete_class) = false
FunctionOfSubtypeClass:?type{_(:nominal_class):subtype(nominal_class)} = false
FunctionOfSubtype:?type{_(:int):subtype(int)} = false

# Generators
GeneratorOption:?generator(int) = false
GeneratorArray:[]generator(string) = array{}
GeneratorOfClass:?generator(nominal_class) = false
GeneratorOfGenerator:?generator(generator(int)) = false
GeneratorMap:[int]generator(int) = map{}
FunctionOfGenerator:?type{_(:generator(int)):void} = false

# Ranges of ints: the bounds are inclusive
IntRange:type{X:int where 0 <= X, X <= 10} = 5
IntRangeAgain:type{Y:int where Y >= 0, 10 >= Y} = 5
IntRangeStrict:type{X:int where 0 < X, X < 10} = 5
IntRangeFrom:type{X:int where X >= 0} = 0
IntRangeTo:type{X:int where X < 0} = -1
IntRangeNegative:type{X:int where X >= -5, 5 > X} = 0
IntRangeRepeated:type{X:int where X > 0, X > 3, X < 100, X <= 7} = 5
IntRangeEmpty:?type{X:int where X > 5, X < 5} = false
IntRangeOne:type{X:int where X >= 3, X <= 3} = 3
IntRangeOfRange:type{X:type{Y:int where Y > 0} where X < 5} = 1
IntRangeArray:[]type{X:int where 0 <= X, X < 256} = array{}
IntRangeMap:[type{X:int where 0 <= X}]type{X:int where X < 0} = map{}
IntRangeEdges:?type{X:int where X >= -9223372036854775808, X <= 9223372036854775807} = false
FunctionOfIntRange:?type{_(:type{X:int where X > 0}):type{X:int where X < 0}} = false

# Ranges of floats: a strict bound is the next float.
# `0.0` and `-0.0` are one bound.
FloatRange:type{X:float where 0.25 <= X, X <= 1.0} = 0.5
FloatRangeStrict:type{X:float where 0.25 < X, X < 1.0} = 0.5
FloatRangeFrom:type{X:float where X >= 1.5} = 2.0
FloatRangeNegative:type{X:float where X > -1.5} = 0.5
FloatRangeFlipped:type{X:float where 2.5 >= X, -2.5 <= X} = 0.5
FloatRangeOption:?type{X:float where X < 100.0} = false
FloatRangeZero:type{X:float where 0.0 <= X, X <= 0.0} = 0.0
FloatRangeNegativeZero:type{X:float where -0.0 <= X, X <= -0.0} = -0.0
FloatRangeFromNegativeZero:?type{X:float where X >= -0.0} = false
