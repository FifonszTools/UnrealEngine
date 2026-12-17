# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A `scoped{..}` level with a path that names no module of the program. The path is no error and grants nothing: the level is that of its other paths, and with none the definition is used from its own module alone. Every definition here is valid: `semacompare Main` lists no glitch of this file, and every fact it lists of it is expected to be `same`.

usp_definer<public> := module:
    # Beside a path that names a module, which the class is used from
    usp_granted<scoped{/incremental.test/SemaCorpus/Main/usp_grantee, /incremental.test/SemaCorpus/Main/usp_no_such_module}> := class:
        UspValue<public>:int = 42

    # With no other path, inline and by name
    usp_alone<scoped{/incremental.test/SemaCorpus/usp_no_such_module}> := class{}
    usp_level := scoped{/usp_no_such_domain.com/usp_no_such_module}

    # Used from the module they are in
    usp_user := class:
        UspA:usp_alone = usp_alone{}
        UspData<usp_level>:int = 0
    UspTake(X:usp_alone):void = {}
    UspDatum<usp_level>:int = 1
    UspUse():int = UspDatum

usp_grantee<public> := module:
    usp_holder := class:
        UspField:usp_definer.usp_granted = usp_definer.usp_granted{}
    UspRead(X:usp_definer.usp_granted):int = X.UspValue
