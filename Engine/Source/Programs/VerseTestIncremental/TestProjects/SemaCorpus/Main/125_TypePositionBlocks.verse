# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A `block{..}` where a signature expects a type: the block is what its one expression denotes, as the type of a parameter, under a type former, in a method, in the class of a parametric type with its type variable, with a type variable of a `where`, as the parameter of a parameter and in a function type. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

TpbInt(X:block{int}):void = {}
TpbOption(X:?block{int}):void = {}
TpbArray(X:[]block{int}):void = {}
TpbNested(X:block{block{int}}):void = {}
TpbSecond(X:int, Y:block{int}):int = X + Y
TpbLogic(X:block{logic}):logic = X
tpb_class := class{F(X:block{int}):int = X}
tpb_parametric(t:type) := class{F(X:block{t}):t = X}
TpbWhere(X:block{t} where t:type):t = X
TpbOptionInner(X:block{?int}):void = {}
TpbFormers(X:block{[]int}, Y:block{int->int}, Z:block{tuple(int, int)}):void = {}
TpbParens(X:(block{int})):void = {}
TpbTuple(X:tuple(int, block{int})):void = {}
TpbParam(G(X:block{int}):int):void = {}
TpbFunctionType:type{_(:block{int}):int} = TpbTarget
TpbTarget(X:int):int = X
TpbIndented(X:block:
    int
):void = {}
TpbTypeParam(T:type, X:block{T}):T = X
TpbReturnOption():?block{int} = false
TpbUse():int = TpbSecond(1, 2)
