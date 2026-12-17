# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attribute classes in rings with parametric unions and unions: a member typed by an instance of a parametric union of the attributed class, an attribute whose argument names data beside a union that holds the attributed class, an attribute class in the payload of a union it holds, one from a module whose using is written after the use, and one whose level names the module that uses it, each program in two orders of its definitions

# attribute member typed by parametric union, as written
@attribscope_class
pat1a_k4a := class<computes>(attribute):
    Pat1aV<public>:?pat1a_k4p(pat1a_k4c) = false

pat1a_k4p(pat1a_t:type) := union{Pat1aA:pat1a_t, Pat1aB:void}

@pat1a_k4a
pat1a_k4c := class<computes>{}

# attribute member typed by parametric union, in the other order
@pat1b_k4a
pat1b_k4c := class<computes>{}

pat1b_k4p(pat1b_t:type) := union{Pat1bA:pat1b_t, Pat1bB:void}

@attribscope_class
pat1b_k4a := class<computes>(attribute):
    Pat1bV<public>:?pat1b_k4p(pat1b_k4c) = false

# attribute class with level of user, as written
pat2a_k7s := scoped{Pat2aK7M}

@attribscope_data
pat2a_k7a<pat2a_k7s> := class<computes>(attribute){}

Pat2aK7M := module:
    @pat2a_k7a
    Pat2aK7X:int = 0

# attribute argument names union data, as written
@attribscope_class
pat3a_k10a := class<computes>(attribute):
    Pat3aV<public>:int

Pat3aK10D:int = 3

@pat3a_k10a{Pat3aV := Pat3aK10D}
pat3a_k10c := class<computes>{}

pat3a_k10u := union{Pat3aX:int, Pat3aY:?pat3a_k10c}

# attribute argument names union data, in the other order
pat3b_k10u := union{Pat3bX:int, Pat3bY:?pat3b_k10c}

@pat3b_k10a{Pat3bV := Pat3bK10D}
pat3b_k10c := class<computes>{}

Pat3bK10D:int = 3

@attribscope_class
pat3b_k10a := class<computes>(attribute):
    Pat3bV<public>:int

# union payload attribute class, as written
@attribscope_class
pat4a_k11a := class<computes>(attribute):
    Pat4aV<public>:?pat4a_k11u = false

pat4a_k11u := union{Pat4aX:int, Pat4aY:pat4a_k11a}

@pat4a_k11a
pat4a_k11c := class<computes>{}

# union payload attribute class, in the other order
@pat4b_k11a
pat4b_k11c := class<computes>{}

pat4b_k11u := union{Pat4bX:int, Pat4bY:pat4b_k11a}

@attribscope_class
pat4b_k11a := class<computes>(attribute):
    Pat4bV<public>:?pat4b_k11u = false

# attribute from used module, as written
@pat5a_l10a
pat5a_l10c := class{}

using{Pat5aL10M}

Pat5aL10M := module:
    @attribscope_class
    pat5a_l10a<public> := class<computes>(attribute){}

# attribute from used module, in the other order
Pat5bL10M := module:
    @attribscope_class
    pat5b_l10a<public> := class<computes>(attribute){}

using{Pat5bL10M}

@pat5b_l10a
pat5b_l10c := class{}
