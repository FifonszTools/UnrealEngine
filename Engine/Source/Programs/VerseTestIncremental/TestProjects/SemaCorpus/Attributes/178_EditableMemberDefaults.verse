# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

em_defaults := module:
    # A default that reads a <final> member with an attribute of a class of the source, where the program has no class
    # of an editable field: nothing is reported of the attribute
    @attribscope_data em_attr := class<computes>(attribute){}

    @attribscope_data em_sub := class<computes>(em_attr){}

    em_class := class:
        @em_attr
        Alpha<final>:int = 0

        @em_sub
        Gamma<final>:int = 1

        @em_attr
        @em_sub
        Both<final>:int = 2

        Beta:int = Alpha + Gamma
        Delta:int = Alpha + Both
        Tail:[]int = array{Alpha, Gamma, Both}
