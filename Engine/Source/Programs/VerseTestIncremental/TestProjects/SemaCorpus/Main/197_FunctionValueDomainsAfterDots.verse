# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# Data whose value domain is a function named after a dot or with a qualifier: the function and each module on the left
# of the dot are what the data depends on, a qualifier is not.

fvq_f<public>(X:int)<closed><computes>:int = X + 1

FvqA<public> := module:
    FvqB<public> := module:
        fvq_h<public>(X:int)<closed><computes>:int = X + 1
    fvq_g<public>(X:int)<closed><computes>:int = X
    fvq_in<public> := class:
        FvqNear<public>:FvqB.fvq_h
        FvqOwn<public>:fvq_g
        FvqQual<public>:(FvqA:)fvq_g

fvq_c<public> := class:
    FvqTwo<public>:FvqA.FvqB.fvq_h
    FvqOne<public>:FvqA.fvq_g
    var FvqVar<public>:FvqA.FvqB.fvq_h
    FvqPath<public>:(/incremental.test/SemaCorpus/Main:)fvq_f

# An internal module and an internal class of one module
fvq_m := module:
    fvq_k<public>(X:int)<closed><computes>:int = X
fvq_d := class:
    FvqHidden:fvq_m.fvq_k
    FvqShown:FvqA.FvqB.fvq_h
