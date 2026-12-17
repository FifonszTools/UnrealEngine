# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Attributes that are calls whose callee is named through modules

@attribscope_data @attribscope_function @attribscope_class
cam_note<public> := class<computes>(attribute):
    Text<public>:string = ""

cam_outer<public> := module:
    CamNote<public><constructor>(Text:string)<computes> := cam_note{Text := Text}
    cam_inner<public> := module:
        CamDeep<public><constructor>(Text:string)<computes> := cam_note{Text := Text}

# Through one module and through two
@cam_outer.CamNote("one")
CamOne<public>:int = 1

@cam_outer.cam_inner.CamDeep("two")
CamTwo<public>:int = 2

# On a function and on a class
@cam_outer.CamNote("on a function")
CamFunction<public>():void = {}

@cam_outer.cam_inner.CamDeep("on a class")
cam_holder<public> := class:
    @cam_outer.cam_inner.CamDeep("on a member")
    var CamMember<public>:int = 3

    @cam_outer.CamNote("on a method")
    CamMethod<public>():int = CamMember

# With a plain call next to it
CamPlain<public><constructor>(Text:string)<computes> := cam_note{Text := Text}

@CamPlain("plain") @cam_outer.CamNote("through a module")
CamBoth<public>:int = 4
