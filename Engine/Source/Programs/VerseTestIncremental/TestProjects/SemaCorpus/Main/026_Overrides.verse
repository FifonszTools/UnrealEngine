# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Members that override a member of a class their class inherits from: `member <Name>  overrides ..` of each member that overrides, `has <Name>` of a class that has such a name, and `member <Name>  access ..` of each member whose name a class its class inherits from has too.

zov_item := class{}
zov_item_sub := class(zov_item){}

# A data member and a method of a super class. A member with a level on the base: the override has that level.
zov_base := class:
    ZovData:int = 0
    ZovItem:zov_item = zov_item{}
    ZovNoValue:int
    ZovMethod():void = {}
    ZovProtected<protected>:int = 0
    ZovPublicMethod<public>():int = 0
    var ZovVar<public>:int = 0
    ZovKept:int = 0

zov_sub := class(zov_base):
    ZovData<override>:int = 1
    ZovItem<override>:zov_item_sub = zov_item_sub{}
    ZovNoValue<override>:int = 2
    ZovMethod<override>():void = {}
    ZovProtected<override>:int = 3
    ZovPublicMethod<override>():int = 4
    var ZovVar<override>:int = 5

# Through two levels: an override of an override, and one of a member the class between does not override
zov_leaf := class(zov_sub):
    ZovData<override>:int = 6
    ZovMethod<override>():void = {}
    ZovKept<override>:int = 7

# A class with no member of its own has the nearest override
zov_user := class(zov_leaf){}

# A method that the base overloads: one overload is overridden, and a method of another domain is a new overload
zov_overloads := class:
    ZovDo(X:int):void = {}
    ZovDo(X:zov_item):void = {}

zov_overloads_sub := class(zov_overloads):
    ZovDo<override>(X:zov_item):void = {}
    ZovDo(X:float):void = {}

# Of an interface, and of an interface that an interface inherits from
zov_interface := interface:
    ZovRun():void
    ZovCount<public>():int
    ZovValue:int

zov_interface_more := interface(zov_interface):
    ZovMore():void

zov_impl := class(zov_interface_more):
    ZovRun<override>():void = {}
    ZovCount<override>():int = 0
    ZovValue<override>:int = 1
    ZovMore<override>():void = {}

# The interface named again beside a super class that implements it: the super class's override is the one overridden
zov_impl_again := class(zov_impl, zov_interface):
    ZovRun<override>():void = {}

# Of a class of another module
ZovBase<public> := module:
    zov_remote<public> := class:
        ZovRemoteData<public>:int = 0
        ZovRemoteMethod<public>():void = {}
        ZovRemoteProtected<protected>():void = {}
        ZovRemoteInternal():void = {}

    zov_remote_mid<public> := class(zov_remote):
        ZovRemoteInternal<override>():void = {}

ZovUse<public> := module:
    using{ZovBase}
    zov_local := class(zov_remote_mid):
        ZovRemoteData<override>:int = 1
        ZovRemoteMethod<override>():void = {}
        ZovRemoteProtected<override>():void = {}
        # The base's member is internal to ZovBase and not accessible here, though its override is in a class that is: this is a new member and overrides nothing
        ZovRemoteInternal():void = {}
