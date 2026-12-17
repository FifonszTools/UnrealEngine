# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Methods with type variables that override, and methods that override one with type variables: each of the two is
# instantiated for the test of the link. And the function of a `type{..}` with a name of its own.

gov_base := class<abstract>:
    GovSame(X:t where t:type):t
    GovPlain(X:int):int = X
    GovTwo(X:t, Y:u where t:type, u:type):t = X
    GovBound(X:[]t where t:subtype(comparable)):int = X.Length
    GovNarrow(X:t where t:subtype(comparable)):t = X

gov_derived := class(gov_base):
    GovSame<override>(X:t where t:type):t = X
    GovPlain<override>(X:int):int = X + 1
    GovTwo<override>(X:t, Y:u where t:type, u:type):t = X
    GovBound<override>(X:[]t where t:subtype(comparable)):int = 0
    GovNarrow<override>(X:t where t:type):t = X

gov_renamed := class(gov_derived):
    GovSame<override>(X:u where u:type):u = X

gov_wider := class(gov_base):
    GovSame<override>(X:t where t:type):t = X
    GovPlain<override>(X:t where t:type):t = X

gov_overloads := class(gov_base):
    GovSame<override>(X:t where t:type):t = X
    GovPlain(X:string):string = X
    GovTwo(X:int, Y:int, Z:int):int = X

gov_interface := interface:
    GovWrap(X:t where t:type):?t

gov_implements := class(gov_interface):
    GovWrap<override>(X:t where t:type):?t = option{X}

GovWrapUse(I:gov_implements):?int = I.GovWrap(10)

GovUse(D:gov_derived, W:gov_wider, O:gov_overloads):int =
    D.GovSame(1) + D.GovPlain(2) + D.GovTwo(3, "a") + D.GovBound(array{4}) + D.GovNarrow(5) + W.GovPlain(6) + O.GovTwo(7, 8, 9) + O.GovPlain("b").Length

GovId(X:int):int = X
GovNothing():void = {}
GovNamed : type{GovH(:int):int} = GovId
gov_named := class:
    GovCallback : type{GovN():void} = GovNothing
    GovApply(P:type{GovQ(:int):int}):int = P(1)
gov_field := interface{GovField : type{__():void}}
gov_field_class := class<transacts>(gov_field){GovField<override> : type{__():void} = GovNothing}
GovLocal():int =
    T : type{GovW(:int):int} = GovId
    T(2)
gov_p(t:type) := class:
    GovMember : type{GovV(:t):t}
