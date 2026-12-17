# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# `super` as a value: the super class of the class a function is in.

sv_base := class{}
sv_derived := class(sv_base):
    Type():type = super

sv_castable := class<abstract><castable>:
    Id:int = 1
sv_castable_derived := class(sv_castable):
    Subtype():castable_subtype(sv_castable) = super
    Cast(X:sv_castable)<decides><transacts>:sv_castable = super[X]

sv_concrete := class<concrete>:
    Id:int = 1
sv_concrete_derived := class(sv_concrete):
    Local():int =
        T:type = super
        Y:super = sv_concrete_derived{}
        Y.Id
    Archetype(?P:int = 0):int = super{}.Id

sv_interface := interface{}
sv_middle := class(sv_base, sv_interface){}
sv_last := class(sv_middle):
    Type():type = super
