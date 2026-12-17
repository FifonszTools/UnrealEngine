# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attributes that are calls of a constructor function, on each kind of definition a digest has.

@attribscope_data @attribscope_function @attribscope_class @attribscope_module @attribscope_enum @attribscope_interface @attribscope_struct
dr_note<public> := class<computes>(attribute):
    Text<public>:string = ""

DrNote<public><constructor>(Text:string)<computes> := dr_note{Text := Text}

@attribscope_data @attribscope_function
dr_pair<public> := class<computes>(attribute):
    First<public>:string = ""
    Second<public>:int = 0

DrPair<public><constructor>(First:string, Second:int)<computes> := dr_pair{First := First, Second := Second}

@attribscope_data
dr_count<public> := class<computes>(attribute):
    Count<public>:int = 0

DrCount<public><constructor>(Count:int)<computes> := dr_count{Count := Count}

@attribscope_data
dr_plain<public> := class<computes>(attribute):
    Plain<public>:int = 0

@DrNote("on a function")
DrFunction<public>():void = {}

@DrNote("on data")
DrData<public>:int = 1

@DrNote("on a class")
dr_class<public> := class:
    @DrNote("on a member")
    Member<public>:int = 2

    @DrNote("on a method")
    Method<public>():void = {}

@DrNote("on an interface")
dr_interface<public> := interface:
    @DrNote("on a method of an interface")
    Method<public>():void

@DrNote("on a struct")
dr_struct<public> := struct:
    @DrNote("on a field")
    Field<public>:int = 0

@DrNote("on an enumeration")
dr_enum<public> := enum:
    One
    Two

@DrNote("on a module")
dr_module<public> := module:
    @DrNote("in a module")
    Inner<public>:int = 3

# The text is that of the first call that returns the class
@DrNote("first")
@DrNote("second")
DrTwice<public>:int = 4

# A call with several arguments has no text
@DrPair("pair", 1)
DrPaired<public>:int = 5

@DrPair("pair", 2)
@DrNote("after a pair")
DrPairedAndNoted<public>:int = 6

# An argument that is no string has no text
@DrCount(7)
DrCounted<public>:int = 7

@DrNote("with a name")
@dr_plain
DrWithName<public>:int = 8

@DrNote("line one\nline two \"quoted\" {}")
DrEscapes<public>:int = 9

dr_vars<public> := class:
    @DrNote("on a var")
    var Counter<public>:int = 10

# A call through a module
@dr_inner.DrInnerNote("through a module")
DrQualified<public>:int = 11

dr_inner<public> := module:
    DrInnerNote<public><constructor>(Text:string)<computes> := dr_note{Text := Text}
