# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# A snippet of a directory module that a `module{..}` definition adds to (PartsDir in Main/006_ModuleParts.verse). Every fact and identifier line `semacompare Main` lists of this file is expected to be `same`.

parts_dir_file_class := class{}
PartsDirFileOwn:?parts_dir_file_class = false

# A name the body of the `module{..}` definition defines, in the same module
PartsDirFileToBody:?parts_dir_body_class = false
PartsDirBodyOverload(X:float):float = X

# The module the `module{..}` definition is written in, which is around this one
PartsDirFileOuter:?parts_outer_class = false
PartsDirFileToSelf<scoped{PartsDir}>:int = 1
