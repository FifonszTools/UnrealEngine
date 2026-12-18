# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# context {classPath, name (a dotted value path), value, override}: a string value is Verse source (a bare string is
# quoted for a string field; one character is the value itself for a char or a char32, anything longer its Verse source,
# '\n' or 0o0A or 0u1F600; a whole number or N/D for a rational); a boolean or a number is spelled for the value's kind;
# override first makes the class override the inherited member that holds the value, as does a path into an inherited
# member's value.
import unreal


def rational_parts(value):
    """(numerator, denominator) for a whole number or the text N/D; None for anything else."""
    if isinstance(value, bool):
        return None
    if isinstance(value, (int, float)):
        return (int(value), 1) if float(value).is_integer() else None
    parts = str(value).split("/")
    if len(parts) > 2:
        return None
    try:
        numbers = [int(part.strip()) for part in parts]
    except ValueError:
        return None
    return (numbers[0], numbers[1] if len(numbers) == 2 else 1)


tools = unreal.VerseCodeModelTools
class_path = context["classPath"]
value_path = context["name"]
root_name = value_path.split(".")[0]
own_names = {str(field.get_editor_property("Name")) for field in tools.get_fields(class_path, unreal.VerseCodeModelFieldFilter.OWN)}
if context.get("override") or ("." in value_path and root_name not in own_names):
    tools.override_field(class_path, root_name)

kind = tools.get_value_info(class_path, value_path).kind.name.upper()
# A member the archetype does not write, as one its class inherits: given a value of the archetype's own first.
if kind == "UNKNOWN_DEFAULT":
    tools.add_member_initializer(class_path, value_path)
    kind = tools.get_value_info(class_path, value_path).kind.name.upper()
value = context.get("value")
# A digit typed into a char's box may arrive as a number: it is the character all the same.
if kind in ("CHAR8", "CHAR32") and isinstance(value, (int, float)) and not isinstance(value, bool):
    value = str(int(value))
# One typed character is the char itself, set by its number so that no spelling rule lives here. A char holds one UTF-8
# code unit, so a character beyond ASCII is left to set_value, which refuses it.
if kind in ("CHAR8", "CHAR32") and isinstance(value, str) and len(value) == 1 and (kind == "CHAR32" or ord(value) < 0x80):
    tools.set_char_value(class_path, value_path, ord(value))
    text = None
# A rational typed as a whole number or as N/D is set by its two numbers. Any other text is left to set_value, which
# takes Verse source, `2/3 or 0`, and refuses what is none.
elif kind == "RATIONAL" and rational_parts(value) is not None:
    numerator, denominator = rational_parts(value)
    tools.set_rational_value(class_path, value_path, numerator, denominator)
    text = None
elif value is None:
    text = ""
elif isinstance(value, bool):
    text = "true" if value else "false"
elif isinstance(value, (int, float)):
    text = str(int(value)) if kind == "INT" or (kind != "FLOAT" and float(value).is_integer()) else repr(float(value))
elif kind == "STRING" and not str(value).startswith('"'):
    text = '"' + str(value).replace("\\", "\\\\").replace('"', '\\"') + '"'
else:
    text = str(value)
if text is not None:
    tools.set_value(class_path, value_path, text)
