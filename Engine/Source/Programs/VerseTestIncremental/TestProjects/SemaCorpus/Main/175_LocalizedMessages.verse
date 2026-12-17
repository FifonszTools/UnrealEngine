# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

lm_messages := module:
    # A localized message: the desugarer makes a call of a library function of it that no access is checked of
    LmPlain<localizes>:message = "Hello"

    LmWithInt<localizes>(Count:int):message = "Count {Count}"

    LmWithTwo<localizes>(Name:string, Count:int):message = "{Name} has {Count}"

    LmWithFloat<localizes>(X:float):message = "{X}"

    LmWithMessage<localizes>(M:message):message = "<{M}>"

    LmUnused<localizes>(Name:string):message = "no parameter used"

    # A name in the text that no parameter has is text
    LmWithOther<localizes>(Count:int):message = "Count {Other}"

    lm_class := class:
        LmInClass<localizes>:message = "In class"

        LmInClassFn<localizes>(N:int):message = "{N}"

        LmUseOwn():message = LmInClassFn(2)

    LmUse():message = LmWithInt(3)

    LmUsePlain():message = LmPlain

    LmUseTwo(Name:string):message = LmWithTwo(Name, 1)

    LmUseNested():message = LmWithMessage(LmPlain)

    LmUseInClass(C:lm_class):message = C.LmInClassFn(1)

    LmUseMember(C:lm_class):message = C.LmInClass
