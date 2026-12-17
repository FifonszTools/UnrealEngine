# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Uses of the parameters and type variables of the function of a `type{..}` that is written in a function: in a later
# parameter of it, in what it returns, with an effect on it, with a name of its own, and in a method of a class.

FtuLater(F:type{_(T:type, :T):T}):int = 0
FtuTwo(F:type{_(T:type, U:type, :T, :U):T}):int = 0
FtuWhere(F:type{_(A:v where v:type):v}):int = 1
FtuOuter(t:type, F:type{_(A:t, a:type, B:a):a}):int = 1
FtuEffect(F:type{_(T:type, :T)<computes>:T}):int = 0
FtuNamed(F:type{FtuInner(T:type, :T):T}):int = 0
FtuReturns(X:int):type{_(T:type, :T):T} = FtuIdentity
FtuIdentity(T:type, X:T):T = X

ftu_holder := class:
    FtuHeld(F:type{_(:u where u:type):u}):void = {}
    FtuBounded(X:t, G:type{_(:u where u:subtype(?t)):void} where t:type):void = {}
