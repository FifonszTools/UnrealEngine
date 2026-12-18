# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, clipboard}: declares the member or function the clipboard spells, at the end of the class; a
# pasted member's row stays collapsed. Text that is neither is refused with the member parser's message.
import unreal

tools = unreal.VerseCodeModelTools
text = context.get("clipboard") or ""
try:
    tools.add_fields(context["classPath"], text)
except RuntimeError as member_error:
    try:
        tools.add_function(context["classPath"], text)
    except RuntimeError:
        raise member_error
