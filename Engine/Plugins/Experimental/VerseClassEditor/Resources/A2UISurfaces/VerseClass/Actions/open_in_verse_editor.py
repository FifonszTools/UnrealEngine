# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath}: opens the class's .verse file in the preferred Verse editor, as a Content Browser double-click does.
import os
import unreal

path = unreal.VerseCodeModelTools.get_class_info(context["classPath"]).get_editor_property("SourceFilePath")
if not path or not os.path.isfile(path):
    result = {"message": "The class has no .verse file yet; save it first."}
elif not unreal.VerseEditorAccess.open_verse_file(path, 0, 0):
    editor_id = unreal.VerseEditorAccess.get_last_verse_file_open_result().get_editor_property("EditorId")
    result = {"message": "The Verse editor '%s' could not open %s." % (editor_id, os.path.basename(path))}
