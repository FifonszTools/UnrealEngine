# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

vd_scopes := module:
    # The value domain of a local is analyzed in the scope the local is in: a block there has its scope, and a definition
    # under it is a local of the body
    VdBlock():int =
        X:block{int} = 1
        X

    VdBlockLocal():int =
        X:block{Y := int; Y} = 2
        X

    VdDefinition():int =
        X:(Y := int) = 3
        Z:Y = 4
        X + Z

    VdVar():int =
        var X:block{int} = 5
        set X += 1
        X

    VdInFor():void =
        for (I := 0..1):
            X:block{int} = I
            X

    VdInIf():int =
        if (true?):
            X:block{int} = 6
            X
        else:
            0

    vd_class := class:
        VdMethod():int =
            X:block{int} = 7
            X
