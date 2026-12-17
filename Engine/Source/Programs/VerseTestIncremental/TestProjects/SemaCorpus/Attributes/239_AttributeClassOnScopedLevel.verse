# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# An attribute class for scoped definitions whose level is the level it is on, the level written first

# attribute on scoped definition, in the other order
Asd1bT5M := module{}

@asd1b_t5a
asd1b_t5s := scoped{Asd1bT5M}

@attribscope_scopeddefinition
asd1b_t5a<asd1b_t5s> := class<computes>(attribute){}
