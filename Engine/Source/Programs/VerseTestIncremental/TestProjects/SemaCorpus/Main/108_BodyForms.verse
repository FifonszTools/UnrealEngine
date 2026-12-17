# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Forms of a body: a local with an access specifier, which is valid where the body is that definition alone; `using{..}` of a parameter and of a local, two of types that are no subtype of one another, in a block of the body, and of an instance of a class, a struct and an interface, whose members the names after it then find with the instance as their context: data, methods, inherited and overridden members, overloads, a `var` member that is set; in a `for`, a `block` and the `block` of a class. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# A local with an access specifier: the whole body
BfLocalPublic():void =
    X<public>:int = 1

BfLocalInternal():void =
    X<internal>:int = 1

# `using` of a parameter
BfUsingParameter(A:int):int =
    using{A}
    A + 1

# Two, of types that are no subtype of one another
BfUsingTwo(A:[]int, B:int):int =
    using{A}
    using{B}
    B

# In a block of the body: the block is a scope of its own
BfUsingInBlock(A:int, B:int):int =
    using{A}
    if (B > 0):
        using{B}
    A

# Of an instance of a class
bf_using_class := class:
    Value:int = 0

BfUsingInstance(C:bf_using_class):int =
    using{C}
    1

# Of a local
BfUsingLocal():float =
    F:float = 1.0
    using{F}
    2.0

# In a method, of a class that is no super type of the method's class
bf_using_owner := class:
    Method(C:bf_using_class):int =
        using{C}
        2

# A name found through the instance: a data member, a method, a method with an argument
bf_using_members := class:
    Count:int = 0
    Next():int = 1
    Add(A:int):int = A

BfUsingMember(C:bf_using_members):int =
    using{C}
    Count + Next() + Add(2)

# In a block: the names of the block alone find the members
BfUsingMemberInBlock(C:bf_using_members, B:int):int =
    if (B > 0):
        using{C}
        Count
    else:
        0

# Of an instance of an interface, whose method a class overrides
bf_using_interface := interface:
    Size():int

bf_using_impl := class(bf_using_interface):
    Size<override>():int = 1

BfUsingInterface():int =
    V:bf_using_interface = bf_using_impl{}
    using{V}
    Size()

# Of a struct
bf_using_struct := struct:
    Width:int = 0

BfUsingStruct(S:bf_using_struct):int =
    using{S}
    Width

# Inherited and overridden members
bf_using_base := class:
    Inherited:int = 0
    Shape():int = 1

bf_using_derived := class(bf_using_base):
    Shape<override>():int = 2
    Own:int = 3

BfUsingInherited(D:bf_using_derived):int =
    using{D}
    Inherited + Shape() + Own

# Overloads found through the instance
bf_using_overloads := class:
    Pick(I:int):int = I
    Pick(G:float):float = G

BfUsingOverloads(O:bf_using_overloads):int =
    using{O}
    Pick(1)

BfUsingOverloadsFloat(O:bf_using_overloads):float =
    using{O}
    Pick(1.0) + Pick(2.0)

# A `var` member that is set
bf_using_var := class:
    var Total:int = 0

BfUsingSet(V:bf_using_var)<transacts>:int =
    using{V}
    set Total = 2
    Total

# In a `for` and in a `block`
BfUsingInFor(C:bf_using_members)<transacts>:int =
    var Sum:int = 0
    for (I := 0..2):
        using{C}
        set Sum += Count
    Sum

BfUsingInBlockMacro(C:bf_using_members):int =
    block:
        using{C}
        Count

# Two instances of unrelated types
BfUsingTwoInstances(C:bf_using_members, S:bf_using_struct):int =
    using{C}
    using{S}
    Count + Width

# In the `block` of a class
bf_using_block := class:
    Held:bf_using_members = bf_using_members{}
    block:
        L:bf_using_members = bf_using_members{}
        using{L}
        Count
