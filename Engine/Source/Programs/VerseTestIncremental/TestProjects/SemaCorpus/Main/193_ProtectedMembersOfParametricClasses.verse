# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Protected members of parametric classes: such a member is accessible from the subtypes of the class of the parametric type.

pmp_shown<public> := class{}
pmp_hidden := class{}

pmp_base<public>(t:type) := class:
    PmpF<protected>():?t = false

pmp_c<public>(t:type) := class(pmp_base(t)):
    PmpG<protected>(X:t):?pmp_shown = false
    PmpY<protected>:?t = false
    PmpNext<protected>:?pmp_c(t) = false
    PmpOther<protected>:?pmp_base(pmp_shown) = false
    PmpRead<protected>():?t = PmpY
    PmpCall<protected>(X:t):?pmp_shown = PmpG(X)

# Two type parameters
pmp_pair<public>(t:type, u:type) := class(pmp_base(u)):
    PmpBoth<protected>(X:t, Y:u):?pmp_pair(t, u) = false

# An internal parametric class: nothing is checked of its members
pmp_inner(t:type) := class:
    PmpH<protected>():?pmp_hidden = false

# A parametric interface
pmp_face<public>(t:type) := interface:
    PmpI<protected>():?t

# In a module
PmpMod<public> := module:
    pmp_in<public>(t:type) := class:
        PmpJ<protected>():?pmp_in(t) = false
        PmpK<protected>:[]t = array{}

# A class that inherits from an instance, with protected members of its own
pmp_sub<public> := class(pmp_c(int)):
    PmpOwn<protected>():?pmp_c(int) = false
