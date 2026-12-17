# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attributes that are archetypes, with each kind of value a digest writes of an argument.

dv_inner<public> := class<computes>:
    InnerText<public>:string = ""
    InnerCount<public>:int = 0

@attribscope_data @attribscope_function @attribscope_class
dv_values<public> := class<computes>(attribute):
    AnInt<public>:int = 0
    AFloat<public>:float = 0.0
    ALogic<public>:logic = false
    AChar<public>:char = 'a'
    AWideChar<public>:char32 = 0u41
    AString<public>:string = ""
    Chars<public>:[]char = array{}
    Ints<public>:[]int = array{}
    Nested<public>:[][]int = array{}
    Strings<public>:[]string = array{}
    MaybeInt<public>:?int = false
    MaybeText<public>:?string = false
    Inner<public>:dv_inner = dv_inner{}
    Inners<public>:[]dv_inner = array{}

DvNumber<public>:int = 12
DvText<public>:string = "named"

# Data that is named
@dv_values{AnInt := DvNumber, AString := DvText}
DvNamedData<public>:int = 0

# An option that is not set, and one that is
@dv_values{MaybeInt := false, MaybeText := option{"set"}}
DvOptions<public>:int = 0

# Characters
@dv_values{AChar := 'z', AWideChar := 0u3b1, Chars := array{'m', 's'}}
DvChars<public>:int = 0

@dv_values{AChar := 0o09, Chars := array{}}
DvCodeUnits<public>:int = 0

# Numbers with a sign and numbers that are large
@dv_values{AnInt := -5, AFloat := -2.25}
DvSigned<public>:int = 0

@dv_values{AnInt := 5000000000, AFloat := 1.0e20}
DvLarge<public>:int = 0

# Arrays in arrays, and archetypes in an array
@dv_values{Nested := array{array{1}, array{2, 3}}, Ints := array{}, Strings := array{"a\tb", "c\"d"}}
DvNested<public>:int = 0

@dv_values{Inners := array{dv_inner{InnerText := "one"}, dv_inner{InnerCount := 2}}}
DvInners<public>:int = 0

# On a class, on its members and after another attribute
@dv_values{ALogic := true}
dv_class<public> := class:
    @dv_values{AnInt := 1}
    Member<public>:int = 0

    @dv_values{AString := "method"}
    Method<public>():void = {}

    @dv_values{AnInt := 2}
    @dv_values{AnInt := 3}
    Twice<public>:int = 0
