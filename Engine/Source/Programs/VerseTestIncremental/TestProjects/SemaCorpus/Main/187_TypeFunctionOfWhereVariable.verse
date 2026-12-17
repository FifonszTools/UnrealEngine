# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# A call of a type function whose body is its own type variable, given a type variable of a `where` of the signature the call is in: as the type of a parameter and of the result, under type formers, in a tuple, as the key and the value of a map, in a bound, in a parameter that is a function, in `type{..}`, in a method, in an extension method and as the argument of a parametric class.

tfw_id(u:type) := u
tfw_first(u:type, v:type) := u
tfw_through(v:type) := tfw_id(v)
tfw_option(v:type) := ?tfw_id(v)
tfw_array(u:type) := []u
tfw_int(u:type) := int

TfwParam(X:tfw_id(t) where t:type):t = X
TfwParamUse():int = TfwParam(1)
TfwParamUseString():string = TfwParam("a")

TfwOption(X:?tfw_id(t) where t:type):?t = X
TfwOptionUse():?int = TfwOption(option{1})

TfwArray(X:[]tfw_id(t) where t:type):[]t = X
TfwArrayUse():[]int = TfwArray(array{1})

TfwCallOfCall(X:tfw_id(tfw_id(t)) where t:type):t = X
TfwCallOfCallUse():int = TfwCallOfCall(1)

TfwResult(X:t where t:type):tfw_id(t) = X
TfwResultUse():int = TfwResult(1)

TfwParamAndResult(X:tfw_id(t) where t:type):tfw_id(t) = X
TfwParamAndResultUse():int = TfwParamAndResult(1)

TfwBoundBefore(X:t, Y:t2 where t:subtype(tfw_id(t2)), t2:type):t2 = X
TfwBoundBeforeUse():int = TfwBoundBefore(1, 2)

TfwBoundAfter(Y:t2, X:t where t2:type, t:subtype(tfw_id(t2))):t2 = X
TfwBoundAfterUse():int = TfwBoundAfter(1, 2)

TfwBoundOfBound(X:t, Y:t2 where t:subtype(tfw_id(t2)), t2:subtype(tfw_id(int))):int = Y
TfwBoundOfBoundUse():int = TfwBoundOfBound(1, 2)

tfw_class := class:
    M(X:tfw_id(t) where t:type):t = X
    H(X:tfw_id(t) where t:type)<computes>:t = X
    V:int = 1
TfwMethodUse():int = tfw_class{}.M(1)

tfw_parametric(w:type) := class:
    V:tfw_id(w)
    M(X:tfw_id(t) where t:type):t = X
    N(X:tfw_id(w)):w = X
TfwParametricMethodUse():int = tfw_parametric(float){V := 1.0}.M(1)
TfwParametricMemberUse():int = tfw_parametric(int){V := 1}.N(2)

tfw_interface := interface:
    M(X:tfw_id(t) where t:type):t

TfwMapKey(X:[tfw_id(t)]int where t:subtype(comparable)):int = X.Length
TfwMapKeyUse():int = TfwMapKey(map{1 => 2})

TfwMapValue(X:[int]tfw_id(t) where t:type):int = X.Length
TfwMapValueUse():int = TfwMapValue(map{1 => 2})

TfwTuple(X:tuple(tfw_id(t), int) where t:type):t = X(0)
TfwTupleUse():int = TfwTuple((1, 2))

TfwGiven(X:int):int = X
TfwFunctionParam(H(:tfw_id(t)):tfw_id(t), X:t where t:type):t = H(X)
TfwFunctionParamUse():int = TfwFunctionParam(TfwGiven, 1)

TfwFunctionType(H:type{_(:tfw_id(t)):t}, X:t where t:type):t = H(X)
TfwFunctionTypeUse():int = TfwFunctionType(TfwGiven, 1)

TfwExplicit(t:type, X:tfw_id(t)):t = X
TfwExplicitUse():int = TfwExplicit(int, 1)

TfwThroughData:tfw_through(int) = 1
TfwOptionData:tfw_option(int) = option{1}

TfwFirst(X:tfw_first(t, int) where t:type):t = X
TfwFirstUse():int = TfwFirst(1)

TfwSecond(X:tfw_first(int, t), Y:t where t:type):int = X
TfwSecondUse():int = TfwSecond(1, 2.0)

TfwTwice(X:tfw_first(t, t) where t:type):t = X
TfwTwiceUse():int = TfwTwice(1)

TfwClassArgument(X:tfw_parametric(tfw_id(t)) where t:type):t = X.V
TfwClassArgumentUse():int = TfwClassArgument(tfw_parametric(int){V := 1})

TfwTwoParams(X:tfw_id(t), Y:tfw_id(t) where t:type):t = X
TfwTwoParamsUse():int = TfwTwoParams(1, 2)

(X:tfw_id(t) where t:type).TfwExtension():t = X
TfwExtensionUse():int = 1.TfwExtension()

TfwDataInBody(X:t where t:type):t =
    Y:tfw_id(t) = X
    Y

TfwNamed(?X:tfw_id(t) where t:type):t = X
TfwNamedUse():int = TfwNamed(?X := 1)

TfwBoundIsCall(X:t where t:subtype(tfw_id(int))):t = X
TfwBoundIsCallUse():int = TfwBoundIsCall(1)

TfwThrough(X:tfw_through(t) where t:type):t = X
TfwThroughUse():int = TfwThrough(1)

TfwUnnamed(:tfw_id(t) where t:type):int = 1
TfwUnnamedUse():int = TfwUnnamed(1)

TfwGenerator(X:generator(tfw_id(t)) where t:type):void = {}

TfwSubtype(X:subtype(tfw_id(t)) where t:type):void = {}
TfwSubtypeUse():void = TfwSubtype(int)

TfwEffects(X:tfw_id(t) where t:type)<decides><transacts>:t = X
TfwEffectsUse()<decides><transacts>:int = TfwEffects[1]

TfwArgumentIsCall(X:tfw_id(t) where t:type):t = X
TfwArgument:tfw_id(int) = 1
TfwArgumentIsCallUse():int = TfwArgumentIsCall(TfwArgument)

TfwTupleParams(X:tfw_id(t), (Y:tfw_id(t), Z:int) where t:type):t = Y
TfwTupleParamsUse():int = TfwTupleParams(1, (2, 3))

TfwNoVariable(X:tfw_int(t), Y:t where t:type):int = X
TfwNoVariableUse():int = TfwNoVariable(1, "a")

TfwBeside(X:tfw_id(t), Y:tfw_array(t) where t:type):t = X
TfwBesideUse():int = TfwBeside(1, array{2})

TfwArrayArgument(X:tfw_id([]t) where t:type):[]t = X
TfwArrayArgumentUse():[]int = TfwArrayArgument(array{1})

tfw_bound := class{}
TfwClassBound(X:tfw_id(t) where t:subtype(tfw_bound)):t = X
TfwClassBoundUse():tfw_bound = TfwClassBound(tfw_bound{})
