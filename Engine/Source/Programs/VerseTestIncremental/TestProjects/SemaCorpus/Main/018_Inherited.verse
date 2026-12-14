# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Names in the value domains of data members and in the signatures of methods of a class, a struct and an interface. Each is looked up from the scope of the class, which has its own members and those it inherits, then from the scopes around it. Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

inh_sibling := class{}
inh_other := struct{}

# The order of the walk: a class with a chain of super classes and interfaces at each level. inh_i3 is inherited twice.
inh_i3 := interface:
    InhI3:inh_sibling
inh_i2 := interface(inh_i3):
    InhI2:?inh_sibling
inh_i4 := interface(inh_i3):
    InhI4:[]inh_sibling
inh_i1 := interface:
    InhI1:inh_other
inh_i0 := interface:
    InhI0:inh_sibling
inh_a := class(inh_i0):
    InhA:inh_sibling = inh_sibling{}
inh_b := class(inh_a, inh_i1):
    InhB:inh_other = inh_other{}
    InhBMethod(P:inh_sibling, Q:inh_a):inh_other = inh_other{}
inh_d := class(inh_i2, inh_b, inh_i4):
    InhD:inh_sibling = inh_sibling{}
    InhDOther:?inh_b = false
    InhDMethod(P:inh_sibling, Q:[]inh_other):inh_sibling = P

# A struct
inh_struct := struct:
    InhS:inh_sibling = inh_sibling{}
    InhSOther:inh_other = inh_other{}
    InhSInt:int = 0

# Two instances of a parametric interface
inh_pi(t:type) := interface:
    InhPi:?t
    InhPiSibling:inh_sibling
inh_two := class(inh_pi(int), inh_pi(inh_sibling)):
    InhTwo:inh_sibling = inh_sibling{}
    InhTwoMethod(P:inh_other):?inh_sibling = false

# The class of a parametric type: a type variable in the type of a member and in the signature of a method, `(local:)` there,
# and a method with a type variable of its own
inh_pc(t:type, u:subtype(inh_sibling)) := class:
    InhValue:t
    InhMaybe:?u = false
    InhSibling:inh_sibling = inh_sibling{}
    InhLocal:?(local:)t = false
    InhGet(X:t, Y:(local:)u):t = X
    InhOwn(X:v, Y:t where v:type):v = X

# A class that inherits from an instance of a parametric class
inh_pb(t:type) := class:
    InhPb:?t = false
    InhPbSibling:?inh_sibling = false
inh_sub := class(inh_pb(inh_other)):
    InhSub:inh_sibling = inh_sibling{}
    InhSubMethod(X:w where w:subtype(inh_other)):w = X

# A method of a class that is no parametric type, with type variables
inh_c := class:
    InhMember:int = 0
    InhFirst(t:type, X:t, Y:inh_sibling, Z:inh_c):t = X
    InhSecond(X:(local:)u where u:type):void = {}

# Qualifiers: a member named as a type of the module, which the qualifier of the module does not find, and a member whose name
# is qualified with its class
InhModule := module:
    inh_t := class{}
    inh_q := class:
        (inh_q:)inh_t:int = 0
        (inh_q:)InhQualified:?(InhModule:)inh_t = false
        InhUse:?(InhModule:)inh_t = false
        InhMethod(P:(InhModule:)inh_t):?(InhModule:)inh_t = false
    inh_pq(v:type) := class:
        (inh_pq:)inh_t:int = 0
        InhUse:?(InhModule:)inh_t = false
        InhVariable:?(local:)v = false

# One name in two classes of a walk of which neither inherits from the other: the class has both, in the order of the walk.
# Two interfaces; the two sides of a diamond, whose top is found once; the interface of a class before that of its super
# class; a parametric interface inherited twice, found once, before another interface.
inh_s1 := interface:
    InhSame:int
inh_s2 := interface:
    InhSame:int
inh_same := class(inh_s1, inh_s2) {}
inh_top := interface:
    InhTop:int
inh_left := interface(inh_top):
    InhSide:int
inh_right := interface(inh_top):
    InhSide:int
inh_diamond := class(inh_left, inh_right) {}
inh_base := class(inh_s1):
    InhBase:int = 0
inh_derived := class(inh_base, inh_s2) {}
inh_pv(t:type) := interface:
    InhSame:?t
inh_twice := class(inh_pv(int), inh_s1, inh_pv(inh_sibling)) {}

# `super` in the signature of a method of a class with a super class
inh_super := class(inh_base):
    InhSuper(X:super, Y:?super):super = X
