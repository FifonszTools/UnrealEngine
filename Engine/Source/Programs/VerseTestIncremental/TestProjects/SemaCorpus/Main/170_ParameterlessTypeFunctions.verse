# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Classes, a struct and an interface that are the body of a function with no parameters.

ptf_class() := class:
    Value:int = 0
    Next:?ptf_class() = false
    Get():int = Value

ptf_derived := class(ptf_class()):
    Extra:float = 0.0

ptf_plain() := class{}

ptf_struct() := struct:
    X:int = 0
    Y:int = 0

ptf_interface() := interface:
    Describe():int

ptf_impl := class(ptf_interface()):
    Describe<override>():int = 1

ptf_holder := class:
    Item:?ptf_class() = false
    Point:ptf_struct() = ptf_struct(){}
    Shown:?ptf_interface() = false

PtfMake():ptf_class() = ptf_class(){Value := 1}

PtfDerived():ptf_class() = ptf_derived{Value := 2, Extra := 1.0}

PtfRead(Item:ptf_class()):int = Item.Value + Item.Get()

PtfNext(Item:ptf_class())<decides><transacts>:ptf_class() = Item.Next?

PtfPoint(X:int):ptf_struct() = ptf_struct(){X := X}

PtfShow(Shown:ptf_interface()):int = Shown.Describe()

PtfUse():int =
    Item := PtfMake()
    PtfRead(Item) + PtfPoint(3).X + PtfShow(ptf_impl{})

PtfCast(X:ptf_holder)<decides><transacts>:ptf_plain() = ptf_plain()[X]

PtfType:type = ptf_class()
