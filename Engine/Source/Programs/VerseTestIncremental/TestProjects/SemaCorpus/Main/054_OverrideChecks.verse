# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# The checks of a definition against what it overrides: `override` with nothing to override, a level or `<predicts>` on a member that overrides one, a level on its `var`. Every definition here is valid, beside each rule of the checks: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

# Functions with no `override` that inherit nothing of their name: of a module, of a `module{..}`, of a class with and without a super type and of an interface
OvcTop():void = {}
ovc_module := module{OvcInModule<public>():void = {}}
ovc_plain := class{OvcOwn():void = {}, OvcOwnData:int = 0}
ovc_iface := interface{OvcAbstract():void, OvcDefault():int = 0}

# The overridden members, at each level a member of another class can access, with a `var` at each level and data with `<predicts>`
ovc_base := class:
    OvcPublic<public>():void = {}
    OvcProtected<protected>():void = {}
    OvcInternal<internal>():void = {}
    OvcDefaultLevel():void = {}
    OvcPrivate<private>():void = {}
    OvcDataPublic<public>:int = 0
    OvcDataProtected<protected>:int = 0
    OvcDataInternal<internal>:int = 0
    OvcDataDefault:int = 0
    OvcDataPrivate<private>:int = 0
    var OvcVar:int = 0
    var<private> OvcVarPrivate<public>:int = 0
    var<protected> OvcVarProtected:int = 0
    var<internal> OvcVarInternal<protected>:int = 0
    OvcPredicts<predicts>:int = 0

# A member that overrides one says no level, nor does its `var`, and data says no `<predicts>`
ovc_over := class(ovc_base):
    OvcPublic<override>():void = {}
    OvcProtected<override>():void = {}
    OvcInternal<override>():void = {}
    OvcDefaultLevel<override>():void = {}
    OvcDataPublic<override>:int = 1
    OvcDataProtected<override>:int = 1
    OvcDataInternal<override>:int = 1
    OvcDataDefault<override>:int = 1
    var OvcVar<override>:int = 1
    var OvcVarPrivate<override>:int = 1
    var OvcVarProtected<override>:int = 1
    var OvcVarInternal<override>:int = 1
    OvcPredicts<override>:int = 1

# A member that overrides none says a level, a level on its `var`, and `<predicts>`: a new member of the subclass, and one of the name of a private member, which the subclass does not inherit
ovc_new := class(ovc_base):
    OvcAdded<public>():void = {}
    OvcAddedProtected<protected>():void = {}
    OvcAddedData<private>:int = 0
    var<private> OvcAddedVar<public>:int = 0
    OvcAddedPredicts<predicts>:int = 0
    OvcPrivate<public>():void = {}
    OvcDataPrivate<internal>:int = 2

# Through two classes: the class in the middle overrides or does not
ovc_mid := class(ovc_base):
    OvcPublic<override>():void = {}
    OvcDataPublic<override>:int = 2
    var OvcVar<override>:int = 2
ovc_leaf := class(ovc_mid):
    OvcPublic<override>():void = {}
    OvcProtected<override>():void = {}
    OvcDataPublic<override>:int = 3
    OvcDataProtected<override>:int = 3
    var OvcVar<override>:int = 3
    var OvcVarProtected<override>:int = 3
    OvcLeafOnly<protected>():void = {}

# The members of an interface, of an interface it inherits from, and of a class and an interface at once
ovc_iface2 := interface(ovc_iface){OvcSecond<public>():void}
ovc_impl := class(ovc_iface2):
    OvcAbstract<override>():void = {}
    OvcDefault<override>():int = 1
    OvcSecond<override>():void = {}
    OvcImplOwn<internal>():void = {}
ovc_both := class(ovc_base, ovc_iface):
    OvcAbstract<override>():void = {}
    OvcPublic<override>():void = {}
    OvcDataPublic<override>:int = 4

# A final class, an abstract method, and a member of a class in a `module{..}` that a class of another one overrides
ovc_abstract := class<abstract>{OvcToDo<public>():int, OvcDone<public>():int = 0}
ovc_final := class<final>(ovc_abstract){OvcToDo<override>():int = 1, OvcDone<override>():int = 2}
ovc_lib := module{ovc_shape<public> := class{Area<public>():float = 0.0, Sides<public>:int = 0, var<private> Tag<public>:int = 0}}
ovc_app := module{using{ovc_lib}, ovc_square := class(ovc_shape){Area<override>():float = 1.0, Sides<override>:int = 4, var Tag<override>:int = 1, Side<public>:float = 1.0}}
