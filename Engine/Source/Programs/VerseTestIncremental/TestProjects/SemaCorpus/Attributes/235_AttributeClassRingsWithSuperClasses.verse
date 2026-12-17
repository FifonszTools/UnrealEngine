# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Attribute classes in rings with their super classes, levels and what they are on: an attribute class below another attribute class, an argument that names the data the attribute is on, an attribute on a class and on its super class with a member typed by the sub class, an archetype on data typed by a union the attribute class holds, each in two orders of its definitions; and with the level written first, an attribute class with a level and a member typed by a union, an attribute on a level that is the level of the attribute class, and one that is the level of its constructor

# attribute class through super, as written
@attribscope_class
acs1a_p3a := class<computes>(acs1a_p3b){}

@attribscope_class
acs1a_p3b := class<computes>(attribute){}

@acs1a_p3a
acs1a_p3c := class{}

# attribute class through super, in the other order
@acs1b_p3a
acs1b_p3c := class{}

@attribscope_class
acs1b_p3b := class<computes>(attribute){}

@attribscope_class
acs1b_p3a := class<computes>(acs1b_p3b){}

# attribute argument names attributed data, as written
@attribscope_data
acs2a_p11a := class<computes>(attribute):
    Acs2aV<public>:int

@acs2a_p11a{Acs2aV := Acs2aP11D}
Acs2aP11D:int = 1

# attribute argument names attributed data, in the other order
@acs2b_p11a{Acs2bV := Acs2bP11D}
Acs2bP11D:int = 1

@attribscope_data
acs2b_p11a := class<computes>(attribute):
    Acs2bV<public>:int

# attribute on class and its super, as written
@attribscope_class
acs3a_p12a := class<computes>(attribute):
    Acs3aV<public>:?acs3a_p12d = false

@acs3a_p12a
acs3a_p12b := class<computes>{}

@acs3a_p12a
acs3a_p12d := class<computes>(acs3a_p12b){}

# attribute on class and its super, in the other order
@acs3b_p12a
acs3b_p12d := class<computes>(acs3b_p12b){}

@acs3b_p12a
acs3b_p12b := class<computes>{}

@attribscope_class
acs3b_p12a := class<computes>(attribute):
    Acs3bV<public>:?acs3b_p12d = false

# attribute archetype argument union typed data, as written
@attribscope_data
acs4a_r14a := class<computes>(attribute):
    Acs4aV<public>:int = 0
    Acs4aW<public>:?acs4a_r14u = false

acs4a_r14u := union{Acs4aX:int, Acs4aY:float}

@acs4a_r14a{Acs4aV := 2}
Acs4aR14D:?acs4a_r14u = false

# attribute archetype argument union typed data, in the other order
@acs4b_r14a{Acs4bV := 2}
Acs4bR14D:?acs4b_r14u = false

acs4b_r14u := union{Acs4bX:int, Acs4bY:float}

@attribscope_data
acs4b_r14a := class<computes>(attribute):
    Acs4bV<public>:int = 0
    Acs4bW<public>:?acs4b_r14u = false

# attribute with level and union member, as written
acs5a_p15s := scoped{Acs5aP15M}

@attribscope_data
acs5a_p15a<acs5a_p15s> := class<computes>(attribute):
    Acs5aV<public>:?acs5a_p15u = false

acs5a_p15u := union{Acs5aX:int, Acs5aY:float}

Acs5aP15M := module:
    @acs5a_p15a
    Acs5aP15X:int = 0

# attribute on level has that level, in the other order
Acs6bR3M := module{}

@acs6b_r3a
acs6b_r3s := scoped{Acs6bR3M}

@attribscope_class
acs6b_r3a<acs6b_r3s> := class<computes>(attribute){}

# attribute constructor level on level, in the other order
Acs7bR8M := module{}

@acs7b_r8a
acs7b_r8s := scoped{Acs7bR8M}

@attribscope_class
acs7b_r8a := class<acs7b_r8s><computes>(attribute){}
