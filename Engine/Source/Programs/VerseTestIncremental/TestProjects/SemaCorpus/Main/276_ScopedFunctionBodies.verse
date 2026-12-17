# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A function with a return type whose body is `scoped{..}`: the body is a scoped level, the class of the function
sb_modules<public> := module:
    sb_inner<public> := module{}

SbByPath<public>():void = scoped{/incremental.test/SemaCorpus/Main}

SbAsType<public>():type = scoped{/incremental.test/SemaCorpus/Main}

SbByName<public>():void = scoped{sb_modules}

SbDefinedAfter<public>():void = scoped{sb_after}

sb_after<public> := module{}

SbDotted<public>():void = scoped{sb_modules.sb_inner}

SbQualified<public>():void = scoped{(/incremental.test/SemaCorpus/Main:)sb_modules}

SbTwo<public>():type = scoped{/incremental.test/SemaCorpus/Main, sb_modules}

SbOneTwice<public>():type = scoped{sb_modules, /incremental.test/SemaCorpus/Main/sb_modules}

SbUnresolved<public>():void = scoped{/elsewhere.test/SbOther}

SbWithParams<public>(X:int, Y:float):type = scoped{sb_modules}

SbWithTypeParam<public>(t:type):type = scoped{sb_modules}

SbTransacts<public>()<transacts>:void = scoped{sb_modules}

SbDecides<public>()<transacts><decides>:void = scoped{sb_modules}

SbAnyType<public>():subtype(any) = scoped{sb_modules}

sb_class<public> := class:
    SbMethod<public>():void = scoped{sb_modules}
    SbTypeMethod<public>():type = scoped{/incremental.test/SemaCorpus/Main}

SbUse<public>():type = SbAsType()

SbUseWithArguments<public>():type = SbWithParams(1, 2.0)
