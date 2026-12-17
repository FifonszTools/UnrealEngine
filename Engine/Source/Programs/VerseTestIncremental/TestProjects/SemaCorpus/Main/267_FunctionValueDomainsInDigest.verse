# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Data whose value domain is a function: the digest writes the name of the function, or of the data that is one.

fvd_f<public>(X:int)<closed><computes>:int = X + 1
fvd_c<public> := class:
    FvdIn<public>:fvd_f
    var FvdVar<public>:fvd_f

# A function with `reads`, which only a `var` may have
fvd_g<public>(X:int)<closed><reads>:int = X
fvd_d<public> := class:
    var FvdLive<public>:fvd_g

# A name after a dot and with a qualifier
FvdM<public> := module:
    fvd_h<public>(X:int)<closed><computes>:int = X + 1
fvd_e<public> := class:
    FvdDot<public>:FvdM.fvd_h
    FvdQ<public>:(/incremental.test/SemaCorpus/Main:)fvd_f
