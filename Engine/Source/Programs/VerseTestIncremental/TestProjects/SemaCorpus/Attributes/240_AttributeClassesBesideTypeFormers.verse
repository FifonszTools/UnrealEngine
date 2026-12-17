# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attribute classes beside type formers, the valid side, each program in two orders of its definitions: an attribute class as the payload of a union that is under an option and in a map; a function type that returns an attribute class, under an option; an alias of an attribute class as the argument of a parametric class; an attribute class with members that are an array and a map of options of a union that holds it

# attribute class as payload of union, as written
@attribscope_class
atf1a_x1a := class<computes>(attribute){}

atf1a_x1u := union{Atf1aA:int, Atf1aB:atf1a_x1a}

Atf1aX1F(Atf1aX:[]int, Atf1aY:?atf1a_x1u):[int]atf1a_x1u = map{}

# attribute class as payload of union, in the other order
Atf1bX1F(Atf1bX:[]int, Atf1bY:?atf1b_x1u):[int]atf1b_x1u = map{}

atf1b_x1u := union{Atf1bA:int, Atf1bB:atf1b_x1a}

@attribscope_class
atf1b_x1a := class<computes>(attribute){}

# function type that returns attribute class under option, as written
@attribscope_class
atf2a_x2a := class<computes>(attribute){}

atf2a_x2c := class{Atf2aG:?type{_(:int):atf2a_x2a} = false}

# function type that returns attribute class under option, in the other order
atf2b_x2c := class{Atf2bG:?type{_(:int):atf2b_x2a} = false}

@attribscope_class
atf2b_x2a := class<computes>(attribute){}

# alias of attribute class as argument, as written
@attribscope_class
atf3a_x3a := class<computes>(attribute){}

atf3a_x3p(atf3a_t:type) := class{}

atf3a_x3b := atf3a_x3a

Atf3aX3D:?atf3a_x3p(atf3a_x3b) = false

# alias of attribute class as argument, in the other order
Atf3bX3D:?atf3b_x3p(atf3b_x3b) = false

atf3b_x3b := atf3b_x3a

atf3b_x3p(atf3b_t:type) := class{}

@attribscope_class
atf3b_x3a := class<computes>(attribute){}

# attribute class holds union under formers, as written
@attribscope_class
atf4a_x4a := class<computes>(attribute):
    Atf4aV<public>:[]atf4a_x4u = array{}
    Atf4aW<public>:[int]?atf4a_x4u = map{}

atf4a_x4u := union{Atf4aA:int, Atf4aB:atf4a_x4a}

@atf4a_x4a
atf4a_x4c := class{Atf4aD:?atf4a_x4u = false}

# attribute class holds union under formers, in the other order
@atf4b_x4a
atf4b_x4c := class{Atf4bD:?atf4b_x4u = false}

atf4b_x4u := union{Atf4bA:int, Atf4bB:atf4b_x4a}

@attribscope_class
atf4b_x4a := class<computes>(attribute):
    Atf4bV<public>:[]atf4b_x4u = array{}
    Atf4bW<public>:[int]?atf4b_x4u = map{}
