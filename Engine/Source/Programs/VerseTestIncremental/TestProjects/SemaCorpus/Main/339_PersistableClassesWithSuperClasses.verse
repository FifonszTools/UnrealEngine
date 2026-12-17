# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Persistable classes with a super class that is persistable and of their package. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# A persistable class that is not final, and a final one below it with a field of its own
psc_base := class<persistable>:
    PscA:int = 0
    PscB:float = 0.0

psc_derived := class<final><persistable>(psc_base):
    PscC:logic = false

# An abstract persistable class, and a class below it that overrides its field
psc_abstract := class<abstract><persistable>:
    PscD:int = 0

psc_concrete := class<persistable>(psc_abstract):
    PscD<override>:int = 1

# A chain of three: the last overrides a field of the first and adds one
psc_middle := class<persistable>(psc_base){}

psc_leaf := class<final><persistable>(psc_middle):
    PscA<override>:int = 2
    PscE:?int = false

# A super class of another module of the package
PscModule := module:
    psc_inner<public> := class<persistable>:
        PscF<public>:int = 0

psc_outer := class<final><persistable>(PscModule.psc_inner):
    PscG:string = ""

# Fields of these classes
psc_holder := class<final><persistable>:
    PscBase:psc_base = psc_base{}
    PscDerived:?psc_derived = false
    PscMiddles:[]psc_middle = array{}
    PscConcrete:psc_concrete = psc_concrete{}

# A use of each
PscUse():int =
    Leaf := psc_leaf{}
    Outer := psc_outer{}
    Holder := psc_holder{PscBase := Leaf}
    Leaf.PscA + Outer.PscF + Holder.PscBase.PscA + psc_concrete{}.PscD
