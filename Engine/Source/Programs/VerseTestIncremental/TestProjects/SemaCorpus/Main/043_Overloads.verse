# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A call whose callee names several functions with no type variables: the function the argument chooses, as the identifier of the call's callee, and the call as a call of that one function. Every fact, identifier line and `expr` line `semacompare Main` lists of this file is expected to be `same`.

# Overloads of a module, by the type of one parameter and by the number of parameters
OvlNumber(X:int):int = X
OvlNumber(X:float):float = X
OvlNumber(X:logic):logic = X
OvlCount():int = 0
OvlCount(X:int):int = X
OvlCount(X:int, Y:int):int = X
OvlCount(X:int, Y:float):float = Y

OvlCallInt():int = OvlNumber(1)
OvlCallFloat():float = OvlNumber(1.5)
OvlCallLogic():logic = OvlNumber(true)
OvlCallParam(X:float):float = OvlNumber(X)
OvlCallNone():int = OvlCount()
OvlCallOne():int = OvlCount(1)
OvlCallTwoInts():int = OvlCount(1, 2)
OvlCallIntFloat():float = OvlCount(1, 2.5)

# The result of one choice is the argument of the next
OvlCallNested():int = OvlNumber(OvlNumber(1))
OvlCallNestedFloat():float = OvlNumber(OvlNumber(1.5))
OvlCallArguments():float = OvlCount(OvlNumber(1), OvlNumber(2.5))

# The result where it is used
OvlCallWider():rational = OvlNumber(1)
OvlCallVoid():void = OvlNumber(1.5)
OvlCallIgnored():int =
    OvlNumber(true)
    OvlNumber(2)
OvlCallInTuple():tuple(int, float) = (OvlNumber(1), OvlNumber(1.5))
OvlCallInBlock():float = block{OvlNumber(2.5)}

# A tuple, an option, an array, a class
ovl_class := class:
    OvlField:int = 1
ovl_subclass := class(ovl_class):
    OvlSubField:int = 2
ovl_other := class:
    OvlOtherField:int = 3
OvlTuple(X:tuple(int, int)):int = 0
OvlTuple(X:tuple(int, float)):float = 0.0
OvlTuple(X:int):int = X
OvlOption(X:?int):int = 0
OvlOption(X:int):int = X
OvlArray(X:[]int):int = 0
OvlArray(X:int):int = X
OvlArray(X:float):float = X
OvlClass(X:ovl_class):int = 0
OvlClass(X:int):int = X
OvlClass(X:ovl_other):int = 1

OvlCallTuple():int = OvlTuple(1, 2)
OvlCallTupleFloat():float = OvlTuple(1, 2.5)
OvlCallTupleValue(X:tuple(int, int)):int = OvlTuple(X)
OvlCallTupleParens():int = OvlTuple((1, 2))
OvlCallTupleOne():int = OvlTuple(3)
OvlCallOption(X:?int):int = OvlOption(X)
OvlCallOptionInt():int = OvlOption(1)
OvlCallArray(X:[]int):int = OvlArray(X)
OvlCallArrayOfTuple():int = OvlArray((1, 2))
OvlCallArrayInt():int = OvlArray(1)
OvlCallClass(X:ovl_class):int = OvlClass(X)
OvlCallSubclass(X:ovl_subclass):int = OvlClass(X)
OvlCallClassInt():int = OvlClass(1)
OvlCallOther(X:ovl_other):int = OvlClass(X)

# Overloads with effects: the call is in the brackets and the effects of the function that is chosen
OvlFails(X:int)<decides><transacts>:int = X
OvlFails(X:float)<transacts>:float = X
OvlComputes(X:int)<computes>:int = X
OvlComputes(X:float)<transacts>:float = X
OvlCallFails()<decides><transacts>:int = OvlFails[1]
OvlCallSucceeds()<transacts>:float = OvlFails(1.5)
OvlCallComputes()<computes>:int = OvlComputes(1)
OvlCallTransacts()<transacts>:float = OvlComputes(1.5)

# Overloads in a class: a method calls a sibling, an inherited method, the overloads of the module
ovl_base := class:
    OvlMethod(X:int):int = X
    OvlMethod(X:float):float = X
    OvlBaseOnly(X:int):int = X
    OvlSibling():int = OvlMethod(1)
    OvlSiblingFloat():float = OvlMethod(1.5)
    OvlModuleFunction():float = OvlNumber(1.5)
    OvlSiblingQualified():int = (ovl_base:)OvlMethod(1)

# The overloads of a class are those it defines, overrides and inherits
ovl_derived := class(ovl_base):
    OvlMethod<override>(X:int):int = 0
    OvlBaseOnly(X:float):float = 0.0
    OvlInherited():float = OvlMethod(1.5)
    OvlOverridden():int = OvlMethod(1)
    OvlAdded():float = OvlBaseOnly(1.5)
    OvlKept():int = OvlBaseOnly(1)

ovl_interface := interface:
    OvlAbstract(X:int):int
    OvlAbstract(X:float):float
    OvlDefaulted():float = OvlAbstract(1.5)

# Overloads in a module, called from inside it, through its path, and with it as the qualifier
ovl_module := module:
    OvlInner<public>(X:int):int = X
    OvlInner<public>(X:float):float = X
    OvlInnerCalls<public>():float = OvlInner(1.5)
    OvlInnerOuter<public>():logic = OvlNumber(true)
    OvlShared<public>(X:int):int = X
    OvlHidden<public>(X:int):int = X
    OvlHidden<internal>(X:float):float = X
    OvlHiddenCalls<public>():float = OvlHidden(1.5)

OvlCallPath():int = ovl_module.OvlInner(1)
OvlCallPathFloat():float = ovl_module.OvlInner(1.5)
OvlCallQualified():float = (ovl_module:)OvlInner(1.5)
OvlCallQualifiedPath():int = (/incremental.test/SemaCorpus/Main:)OvlNumber(1)

# Overloads from two modules that are used: the functions of both are one set, and a qualifier names those of one
ovl_other_module := module:
    OvlShared<public>(X:float):float = X
using{ovl_module}
using{ovl_other_module}
OvlCallUsed():float = OvlInner(1.5)
OvlCallShared():int = OvlShared(1)
OvlCallSharedFloat():float = OvlShared(1.5)
OvlCallSharedQualified():int = (ovl_module:)OvlShared(1)
OvlCallSharedOther():float = (ovl_other_module:)OvlShared(1.5)

# A function that is not accessible is none of the set
OvlCallHidden():int = OvlHidden(1)
OvlCallHiddenPath():int = ovl_module.OvlHidden(1)

# A built-in set: the function of `int` and the function of `float`
OvlAbsInt():int = Abs(-1)
OvlAbsFloat():float = Abs(-1.5)
OvlAbsParam(X:int):int = Abs(X)
OvlAbsNested():int = Abs(Abs(-1))
OvlAbsArgument():float = OvlNumber(Abs(1.5))
OvlAbsOfChoice():int = Abs(OvlNumber(1))

# A built-in function in the value of a data definition, where a call of a function of the source is an error
OvlAbsData:int = Abs(-1)
OvlAbsFloatData:float = Abs(-1.5)
OvlAbsNestedData:int = Abs(Abs(-2))
ovl_data_class := class:
    OvlAbsMember:int = Abs(-3)

# The built-in sets an operator calls, by their names: the function of `int`, of `float`, and of both
OvlMinusInt():int = operator'-'(3, 2)
OvlMinusFloat():float = operator'-'(3.5, 2.5)
OvlTimesInt():int = operator'*'(3, 2)
OvlTimesFloat():float = operator'*'(3.0, 2.0)
OvlTimesFloatInt():float = operator'*'(3.0, 2)
OvlTimesIntFloat():float = operator'*'(3, 2.0)
OvlDivideInt()<decides><transacts>:rational = operator'/'[3, 2]
OvlDivideFloat():float = operator'/'(3.0, 2.0)
OvlNegateInt():int = prefix'-'(1)
OvlNegateFloat():float = prefix'-'(1.5)
OvlMinusParam(X:float):float = operator'-'(X, Abs(X))
OvlMinusChoice():float = OvlNumber(operator'-'(3.5, 2.5))
OvlMinusData:int = operator'-'(3, 2)
OvlTimesData:float = operator'*'(3.0, 2)

# A built-in function that is the one of its name
OvlBitAnd():int = BitAnd(1, 2)
OvlBitNot():int = BitNot(1)
OvlBitShift()<decides><transacts>:int = BitShiftLeft[1, 2]
OvlBitData:int = BitOr(1, 2)
