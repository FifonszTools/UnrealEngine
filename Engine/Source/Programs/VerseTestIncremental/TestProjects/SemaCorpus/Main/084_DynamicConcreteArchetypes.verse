# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# `T{}` where the class is looked up at runtime: T is a type parameter whose values are concrete, a `concrete_subtype` or a `castable_concrete_subtype` of a class or of an interface, or a local that is one of two concrete classes. The archetype is of the type T is the type of, and has no arguments. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

dca_base := class<concrete>:
    Property:int = 0

dca_derived := class<concrete>(dca_base):
    More:int = 1

dca_iface := interface {}

dca_impl := class<concrete>(dca_iface) {}

# A type parameter whose values are concrete
DcaOfParameter(T:concrete_subtype(dca_base))<transacts>:T = T{}
DcaOfParameterAsBase(T:concrete_subtype(dca_base))<transacts>:dca_base = T{}
DcaOfInterfaceParameter(T:concrete_subtype(dca_iface))<transacts>:dca_iface = T{}
DcaOfCastableConcrete(T:castable_concrete_subtype(dca_base))<transacts>:T = T{}
DcaCalls()<transacts>:dca_derived = DcaOfParameter(dca_derived)

# A local that is one of two concrete classes
DcaOfLocal()<transacts>:dca_base =
    T := if (true?) then dca_base else dca_derived
    T{}

# In a body, with the result ignored and in a local
DcaInBody(T:concrete_subtype(dca_base))<transacts>:int =
    T{}
    X := T{}
    X.Property
