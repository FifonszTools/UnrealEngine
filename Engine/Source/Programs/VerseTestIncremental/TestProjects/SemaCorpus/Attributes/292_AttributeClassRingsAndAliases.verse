# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Attribute classes, each program in two orders: an archetype that sets a member, two attribute classes on each other, an alias of an attribute class as an attribute, an attribute of a module through a using and a dot, an attribute class that inherits one found through a using, an attribute on a method of a class it holds, and one that holds an instance of a parametric union over the class it is on

# attribute archetype sets member, as written
@attribscope_data
ak1a_k1a := class<computes>(attribute):
    Ak1aV<public>:int = 0

@ak1a_k1a{Ak1aV := 1}
Ak1aK1X:int = 0

# attribute archetype sets member, in the other order
@ak1b_k1a{Ak1bV := 1}
Ak1bK1X:int = 0

@attribscope_data
ak1b_k1a := class<computes>(attribute):
    Ak1bV<public>:int = 0

# two attribute classes on each other, as written
@attribscope_class
@ak2a_k3b
ak2a_k3a := class<computes>(attribute){}

@attribscope_class
@ak2a_k3a
ak2a_k3b := class<computes>(attribute){}

# two attribute classes on each other, in the other order
@attribscope_class
@ak2b_k3a
ak2b_k3b := class<computes>(attribute){}

@attribscope_class
@ak2b_k3b
ak2b_k3a := class<computes>(attribute){}

# alias of attribute class as attribute, as written
ak3a_k4b := ak3a_k4a

@attribscope_data
ak3a_k4a := class<computes>(attribute){}

@ak3a_k4b
Ak3aK4X:int = 0

# alias of attribute class as attribute, in the other order
@ak3b_k4b
Ak3bK4X:int = 0

@attribscope_data
ak3b_k4a := class<computes>(attribute){}

ak3b_k4b := ak3b_k4a

# attribute of module through using and dot, as written
Ak4aK5M := module:
    @attribscope_data
    ak4a_a<public> := class<computes>(attribute){}

Ak4aK5N := module:
    using{Ak4aK5M}
    @ak4a_a
    Ak4aX:int = 0
    @Ak4aK5M.ak4a_a
    Ak4aY:int = 0

# attribute of module through using and dot, in the other order
Ak4bK5N := module:
    using{Ak4bK5M}
    @ak4b_a
    Ak4bX:int = 0
    @Ak4bK5M.ak4b_a
    Ak4bY:int = 0

Ak4bK5M := module:
    @attribscope_data
    ak4b_a<public> := class<computes>(attribute){}

# attribute class inherits one found through using, as written
Ak5aK9M := module:
    @attribscope_data
    ak5a_a<public> := class<computes>(attribute){}

Ak5aK9N := module:
    using{Ak5aK9M}
    @attribscope_data
    ak5a_b<public> := class<computes>(ak5a_a){}
    @ak5a_b
    Ak5aX:int = 0

# attribute class inherits one found through using, in the other order
Ak5bK9N := module:
    using{Ak5bK9M}
    @attribscope_data
    ak5b_b<public> := class<computes>(ak5b_a){}
    @ak5b_b
    Ak5bX:int = 0

Ak5bK9M := module:
    @attribscope_data
    ak5b_a<public> := class<computes>(attribute){}

# attribute on method of class it holds, as written
@attribscope_function
ak6a_k10a := class<computes>(attribute):
    Ak6aV<public>:?ak6a_k10c = false

ak6a_k10c := class:
    @ak6a_k10a
    Ak6aM():void = {}

# attribute on method of class it holds, in the other order
ak6b_k10c := class:
    @ak6b_k10a
    Ak6bM():void = {}

@attribscope_function
ak6b_k10a := class<computes>(attribute):
    Ak6bV<public>:?ak6b_k10c = false

# attribute holds instance of parametric union over class it is on, as written
@attribscope_class
ak7a_k13a := class<computes>(attribute):
    Ak7aV<public>:?ak7a_k13p(ak7a_k13c) = false

ak7a_k13p(ak7a_t:type) := union{Ak7aA:ak7a_t, Ak7aB:int}

@ak7a_k13a
ak7a_k13c := class{}

# attribute holds instance of parametric union over class it is on, in the other order
@ak7b_k13a
ak7b_k13c := class{}

ak7b_k13p(ak7b_t:type) := union{Ak7bA:ak7b_t, Ak7bB:int}

@attribscope_class
ak7b_k13a := class<computes>(attribute):
    Ak7bV<public>:?ak7b_k13p(ak7b_k13c) = false
