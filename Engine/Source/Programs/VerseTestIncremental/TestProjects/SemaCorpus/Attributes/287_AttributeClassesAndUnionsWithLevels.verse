# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Attribute classes and unions with scoped levels: a level on an attribute class, on a parametric union and its argument, on a member and on a union under a level with an attribute; the level first where a definition that is no data names it

# attribute class with level used in its module, as written
al1a_w1s := scoped{Al1aW1M}

@attribscope_data
al1a_w1a<al1a_w1s> := class<computes>(attribute){}

Al1aW1M := module:
    @al1a_w1a
    Al1aX:int = 0

# attribute with level of module it is on, as written
al2a_w2s := scoped{Al2aW2M}

@attribscope_module
al2a_w2a<al2a_w2s> := class<computes>(attribute){}

@al2a_w2a
Al2aW2M := module{}

# parametric union and its argument class with one level, as written
al3a_w4s := scoped{Al3aW4M}

Al3aW4M := module:
    al3a_p<al3a_w4s>(al3a_t:type) := union{Al3aA:al3a_t, Al3aB:void}
    al3a_c<al3a_w4s> := class:
        Al3aV:?al3a_p(al3a_c) = false

# member with level of module that reads it, as written
al4a_w5c := class:
    Al4aV<al4a_w5s>:?al4a_w5u = false

al4a_w5s := scoped{Al4aW5M}

Al4aW5M := module:
    Al4aF(Al4aX:al4a_w5c):?al4a_w5u = Al4aX.Al4aV

al4a_w5u := union{Al4aA:al4a_w5c, Al4aB:int}

# member with level of module that reads it, in the other order
al4b_w5u := union{Al4bA:al4b_w5c, Al4bB:int}

Al4bW5M := module:
    Al4bF(Al4bX:al4b_w5c):?al4b_w5u = Al4bX.Al4bV

al4b_w5s := scoped{Al4bW5M}

al4b_w5c := class:
    Al4bV<al4b_w5s>:?al4b_w5u = false

# attribute with archetype on class in union it holds, as written
@attribscope_class
al5a_w6a := class<computes>(attribute):
    Al5aV<public>:?al5a_w6u = false

al5a_w6u := union{Al5aA:al5a_w6c, Al5aB:int}

@al5a_w6a{Al5aV := false}
al5a_w6c := class{}

# attribute with archetype on class in union it holds, in the other order
@al5b_w6a{Al5bV := false}
al5b_w6c := class{}

al5b_w6u := union{Al5bA:al5b_w6c, Al5bB:int}

@attribscope_class
al5b_w6a := class<computes>(attribute):
    Al5bV<public>:?al5b_w6u = false

# level with attribute on union that holds itself, as written
@attribscope_scopeddefinition
al6a_w7a := class<computes>(attribute){}

@al6a_w7a
al6a_w7s := scoped{Al6aW7M}

Al6aW7M := module:
    al6a_u<al6a_w7s> := union{Al6aA:int, Al6aB:?al6a_u}
