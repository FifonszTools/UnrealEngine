# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath}: puts the class's .verse file path on the clipboard; a message when it has no file yet. Give it no description.
import os
import unreal

path = unreal.VerseCodeModelTools.get_class_info(context["classPath"]).get_editor_property("SourceFilePath")
if path:
    result = {"clipboard": os.path.normpath(path)}
else:
    result = {"message": "The class has no .verse file yet; save it first."}
