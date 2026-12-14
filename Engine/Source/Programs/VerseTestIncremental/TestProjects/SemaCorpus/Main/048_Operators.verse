# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `-`, `*`, `/`, the negation of a value and `<`, `<=`, `>`, `>=`: each a call of the built-in operator function the operands choose, as the node of the operator with the function identifier under it. Every fact, identifier line and `expr` line `semacompare Main` lists of this file is expected to be `same`.

# Two integers
OprIntSub(X:int, Y:int):int = X - Y
OprIntMul(X:int, Y:int):int = X * Y
OprIntDiv(X:int, Y:int)<decides><transacts>:rational = X / Y
OprIntNegate(X:int):int = -X

# Two floats
OprFloatSub(X:float, Y:float):float = X - Y
OprFloatMul(X:float, Y:float):float = X * Y
OprFloatDiv(X:float, Y:float):float = X / Y
OprFloatNegate(X:float):float = -X

# An integer and a float, which `*` alone takes
OprIntFloatMul(X:int, Y:float):float = X * Y
OprFloatIntMul(X:float, Y:int):float = X * Y

# Literals, whose types are of one value
OprLiteralInts():int = 2 * 3 - 4
OprLiteralFloats():float = 1.5 * 2.0 - 0.5 / 2.0
OprLiteralIntFloat():float = 2 * 1.5
OprLiteralFloatInt():float = 1.5 * 2
OprLiteralDiv()<decides><transacts>:rational = 6 / 3

# A rational is the result of a division of integers, and what an integer is given as
OprRationalOfInts(X:int, Y:int):rational = X - Y
OprRationalDivNegated(X:int, Y:int)<decides><transacts>:rational = -X / -Y
OprRationalDivNested(X:int, Y:int)<decides><transacts>:rational = (X - 1) / (Y * 2)

# Nested and parenthesized
OprNested(X:int, Y:int):int = X * (Y - 1) - X * Y
OprNestedLeft(X:int, Y:int):int = (X - Y) - 1
OprNestedRight(X:int, Y:int):int = X - (Y - 1)
OprNestedFloat(X:float, Y:int):float = (X * Y - 1.0) / (X * 2)
OprNestedCall(X:int):int = OprIntSub(X * 2, X - 1) * OprIntNegate(X)
OprInTuple(X:int, Y:float):tuple(int, float) = (X - 1, Y * 2)
OprInBlock(X:int):int = block{X * 2}
OprIgnored(X:int, Y:float):int =
    X * Y
    X - 1

# A negated literal folds into the literal, two negations fold away, a negated name is a call
OprNegatedLiteral():int = -5
OprNegatedLiteralSpaced():int = - 5
OprNegatedLiteralParenthesized():int = -(5)
OprNegatedFloatLiteral():float = -2.5
OprNegatedTwice(X:int):int = - - X
OprNegatedParenthesized(X:int):int = -(X * 2)
OprNegatedOperand(X:int, Y:int):int = X - -Y
OprNegatedProduct(X:float, Y:float):float = -X * -Y
OprNegatedCall(X:int):int = -OprIntNegate(X)

# The type of a negated value of a range is the negated range
OprRangeInt:type{_X:int where 2 <= _X, _X <= 5} = 3
OprRangeIntNegated:type{_X:int where -5 <= _X, _X <= -2} = -OprRangeInt
OprRangeIntLow:type{_X:int where 2 <= _X} = 3
OprRangeIntLowNegated:type{_X:int where _X <= -2} = -OprRangeIntLow
OprRangeFloat:type{_X:float where 1.5 <= _X, _X <= 2.5} = 2.0
OprRangeFloatNegated:type{_X:float where -2.5 <= _X, _X <= -1.5} = -OprRangeFloat
OprRangeParam(X:type{_X:int where 0 <= _X, _X <= 9}):type{_X:int where -9 <= _X, _X <= 0} = -X

# A comparison can fail: in a function that can, it is where failure is allowed
OprIntCompare(X:int, Y:int)<decides><transacts>:int =
    X < Y
    X <= Y
    X > Y
    X >= Y
    X
OprFloatCompare(X:float, Y:float)<decides><transacts>:float =
    X < Y
    X <= Y
    X > Y
    X >= Y
    X
OprCompareResult(X:int, Y:int)<decides><transacts>:int = X < Y
OprCompareOperands(X:int, Y:int)<decides><transacts>:int = X * 2 >= Y - 1
OprCompareLiterals()<decides><transacts>:float = 1.5 < 2.5
OprCompareNegated(X:int)<decides><transacts>:int = -X > -1
OprCompareChained(X:int, Y:int)<decides><transacts>:int = (X < Y) - 1

# Data values
OprDataSub:int = 3 - 2
OprDataNested:int = 2 * (OprDataSub - 1)
OprDataNegated:int = -OprDataSub
OprDataFloat:float = 1.0 * 2.0
OprDataFloatNegated:float = -OprDataFloat
OprDataFloatDiv:float = OprDataFloat / 2.0 - 1.0
OprDataMixed:float = OprDataSub * OprDataFloat
OprDataNegatedLiteral:int = -7
OprDataNegatedFloatLiteral:float = -7.5
OprDataWider:rational = OprDataSub * 2

# Methods and the defaults of members
opr_class := class:
    OprField<final>:int = 3
    OprScale<final>:float = 1.5
    OprDefault:int = OprField * 2 - 1
    OprDefaultFloat:float = -OprScale * 2
    OprMethod(X:int):int = X * OprField - OprDefault
    OprMethodFloat(X:float):float = -X * OprScale
    OprMethodCompare(X:int)<decides><transacts>:int =
        X > OprField
        X - OprField
    OprMethodDiv(X:int)<decides><transacts>:rational = X / OprField

# The values of locals
OprLocals(X:int):int =
    Y:int = X * 2
    Z:int = -Y - 1
    Z
OprLocalsFloat(X:float, N:int):float =
    Y:float = X / 2.0
    Z:float = Y * N
    -Z
OprLocalsCompare(X:int)<decides><transacts>:int =
    Y:int = X - 1
    Y >= 0
    Y

# A function of the source of an operator's name is one more function the operands choose among: of a module, found from
# inside it and through `using`, and a method of a class, found from inside the class
opr_text := module:
    operator'-'<public>(X:string, Y:string):string = X
    operator'*'<public>(X:string, N:int):string = X
    operator'/'<public>(X:string, Y:string):string = Y
    prefix'-'<public>(X:logic):logic = X
    OprTextSub<public>(X:string, Y:string):string = X - Y
    OprTextInts<public>(X:int, Y:int):int = X - Y
    OprTextMul<public>(X:string):string = X * 2
    OprTextMulInts<public>(X:int):int = X * 2
    OprTextDiv<public>(X:string):string = X / "b"
    OprTextDivInts<public>(X:int)<decides><transacts>:rational = X / 2
    OprTextNegate<public>(X:logic):logic = -X
    OprTextNegateInt<public>(X:int):int = -X
    OprTextNested<public>(X:string):string = (X - "a") * 2 - "b"
    OprTextDataInt<public>:int = 3 - 2
opr_text_user := module:
    using{opr_text}
    OprUserSub<public>(X:string):string = X - "b"
    OprUserInts<public>(X:int):int = X - 1 * 2
    OprUserNegate<public>(X:logic, Y:float):logic =
        -Y
        -X
    opr_user_class<public> := class:
        OprUserField<final>:string = "a"
        OprUserMethod(X:string):string = X - OprUserField
OprOutsideInts(X:int):int = X - 1
OprOutsideQualified():string = opr_text.OprTextSub("a", "b")
opr_vector := class:
    OprX<final>:int = 0
    operator'*'(V:opr_vector, N:int):opr_vector = V
    OprVectorScale(N:int):opr_vector = Self * N
    OprVectorInts(N:int):int = OprX * N
