# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath}: clears the read-only attribute of the class's .verse file, outside revision control.
import importlib
import os
import stat
import sys

actions_dir = os.path.dirname(__file__)
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import source_control
importlib.reload(source_control)

path = source_control.file_path(context["classPath"])
if not path or not os.path.isfile(path):
    result = {"message": "The class has no .verse file yet; save it first."}
else:
    os.chmod(path, os.stat(path).st_mode | stat.S_IWRITE)
