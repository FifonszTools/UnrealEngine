# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Marks a class whose instances the editor creates on the author's behalf through a factory (e.g., asset, text and price pickers)
# rather than through an authored archetype instantiation. The Verse path registry treats the constructor access specifier of
# the class, and of its subclasses, as public, and data validation does not treat the members the factory fills as authored overrides.
@attribscope_class
ignore_constructor_access_specifier<epic_internal> := class<computes>(attribute) {}
