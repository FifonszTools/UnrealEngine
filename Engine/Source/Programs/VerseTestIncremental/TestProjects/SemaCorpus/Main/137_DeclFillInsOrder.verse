# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Data named where its type is known: members of a class in the bodies and default values of that class and of a class under it, data of a module in a function written before it and in a class. Parameters whose left side is a name: with no name, named with a default, a tuple, a type variable, a function.

dfo_order := class:
    First:int = 1
    Second:int = 2
    Sum():int = First + Second

dfo_derived := class(dfo_order):
    Third:int = 3
    Total():int = Sum() + Third

DfoLate():int = DfoData + 1
DfoData:int = 5

dfo_holder := class:
    Value:int = DfoData
    Other:dfo_order = dfo_order{}

DfoUnnamed(:int):int = 1
DfoNamed(?X:int = 1, ?Y:int = 2):int = X + Y
DfoTuple(X:int, (Y:int, Z:int)):int = X + Y + Z
DfoGeneric(X:t where t:type):t = X
DfoFunction(Fn:type{_(:int):int}):int = Fn(1)

DfoCalls():int = DfoUnnamed(1) + DfoNamed(?X := 2) + DfoTuple(1, (2, 3)) + DfoGeneric(4) + DfoFunction(DfoUnnamed)
