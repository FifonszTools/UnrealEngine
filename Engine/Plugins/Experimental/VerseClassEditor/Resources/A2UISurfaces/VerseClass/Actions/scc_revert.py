# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath}: reverts the class's .verse file; the editor's Verse file watcher then rebuilds from the reverted text.
import importlib
import os
import sys
import unreal

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import source_control
importlib.reload(source_control)

result = source_control.run(context, lambda path: unreal.SourceControl.revert_file(path, True), "revert")
