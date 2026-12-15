# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using { /Verse.org/Native }

# Struct and interface refs both come through Identifier_Class in the AST, so
# the visitor (VerseExportMetadataInjection.cpp) covers all five scopes via
# three cases: Identifier_Class, Identifier_Data, Identifier_Function.
@attribscope_class @attribscope_struct @attribscope_data @attribscope_function @attribscope_interface
export_metadata<epic_internal> := class<computes>(attribute):
    Category<public>:string
    Key<public>:string
    Value<public>:string
