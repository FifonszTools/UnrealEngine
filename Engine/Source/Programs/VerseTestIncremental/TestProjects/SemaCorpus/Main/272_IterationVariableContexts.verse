# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

iteration_variable_contexts := module:
    # The name of the variable of an iteration with a context: the context is not read, the variable is a local of the name
    IvcGenerator():[]int =
        for:
            A : array{1, 2}
            A.B : array{3, 4}
        do:
            A + B

    IvcRange():[]int =
        for (A : array{1, 2}, A.B := 1..3):
            A * B

    IvcKeyValue():[]int =
        for:
            A : array{1, 2}
            A.K -> A.V : map{1 => 10}
        do:
            K + V + A

    # A context that names nothing
    IvcNothing():[]int =
        for (Nothing.B : array{3, 4}):
            B

    # Attributes on the name are not read either
    IvcAttributes():[]int =
        for:
            A<nothing_of_this_name> : array{1, 2}
            B<public><private> := 1..3
            K<internal> -> V<nothing_of_this_name> : map{1 => 10}
        do:
            A + B + K + V

    IvcUsedBefore():[]int =
        for (A : array{1, 2}, A.B : array{3, 4}):
            IvcAfter(B)

    IvcAfter(X:int):int = X
