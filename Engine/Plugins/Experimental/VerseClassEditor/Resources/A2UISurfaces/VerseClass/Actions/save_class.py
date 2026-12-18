# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath}: rewrites the .verse file, then requests a Verse build when the Verse editor preference "Compile Verse
# on Asset Editor Save" is on, as the asset editors do. Give it no description: saving is not an undo step.
import unreal

unreal.VerseCodeModelTools.save(context["classPath"])
try:
    compile_on_save = bool(unreal.get_default_object(unreal.VerseEditorSettings).get_editor_property("bCompileVerseOnAssetEditorSave"))
except Exception:
    compile_on_save = False
if compile_on_save:
    unreal.VerseCodeModelTools.request_verse_build()
