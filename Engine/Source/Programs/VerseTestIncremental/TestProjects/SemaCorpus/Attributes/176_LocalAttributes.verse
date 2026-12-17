# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

la_attributes := module:
    # An attribute on a local whose class is a class of the source: nothing more is read of it
    @attribscope_data la_attr := class<computes>(attribute):
        V<public>:int = 0

    @attribscope_data la_other := class<computes>(attribute){}

    @attribscope_data
    @attribscope_name
    la_name_attr := class<computes>(attribute):
        V<public>:int = 0

    LaPlain():int =
        @la_attr X:int = 0
        X

    # An attribute with arguments in the body of a function of a module is analyzed in the scope of that function
    LaArchetype():int =
        @la_attr{V:=1} X:int = 0
        X

    LaSpecifier():int =
        X<la_name_attr>:int = 0
        X

    LaInIf():int =
        if (true?):
            @la_attr{V:=1} X:int = 0
            X
        else:
            0

    LaBeforeLocal():int =
        @la_attr{V:=1} X:int = 0
        Z:int = 2
        X + Z

    la_class := class:
        LaMethod():int =
            @la_attr{V:=1} X:int = 0
            X

        LaMember:int = block:
            @la_attr{V:=1} X:int = 0
            X

    LaTypeVariable(Y:t where t:type):int =
        @la_attr{V:=1} X:int = 0
        X

    LaTwo():int =
        @la_attr{V:=1}
        @la_other
        X:int = 0
        X

    LaVar():int =
        @la_attr{V:=1} var X:int = 0
        set X = 2
        X

    LaData:int = block:
        @la_attr{V:=1} X:int = 0
        X

    LaTwoLocals():int =
        @la_attr{V:=1} X:int = 0
        @la_attr{V:=2} Y:int = X
        Y

    LaInFor():int =
        for (I := 1..3):
            @la_attr{V:=1} X:int = I
            X
        0
