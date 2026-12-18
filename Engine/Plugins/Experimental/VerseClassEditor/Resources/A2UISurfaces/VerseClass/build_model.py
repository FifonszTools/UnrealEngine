# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
# The Verse class surface's data model. context {classPath, valuePaths}: result is the model the layout binds to
# (see Guide.txt, "Data model"), built from unreal.VerseCodeModelTools. Member descriptions are cached between runs
# and dropped whenever the code model's revision moves.
import json
import os
import re
import sys

import unreal

actions_dir = os.path.join(os.path.dirname(__file__), "Actions")
if actions_dir not in sys.path:
    sys.path.insert(0, actions_dir)
import a2ui_cache
import visible_classes

tools = unreal.VerseCodeModelTools

CLASS_PROPS = ["VersePath", "SourceFilePath", "Kind", "Supertypes", "bCanInstantiate", "bIsSourceEditable", "bHasSourceFileOnDisk", "Attributes", "bIsModified",
               "Access", "bIsAccessExplicit", "ConstructorAccess", "bIsConstructorAccessExplicit", "Specifiers"]
FIELD_PROPS = ["Name", "VersePath", "DeclaredTypeText", "DeclaredTypeKind", "DeclaredTypeVersePath", "ArchetypeClassVersePath", "ValueText", "Access",
               "Storage", "Origin", "bIsInherited", "bIsModified", "bIsDeclarationRemoved", "Category"]
PARAMETER_PROPS = ["Name", "TypeText", "TypeKind", "TypeTerminalKind", "TypeVersePath"]
FUNCTION_PROPS = ["Name", "VersePath", "Signature", "ParametersText", "Parameters", "BodyText", "ReturnTypeText",
                  "CallSpecifiers", "Implementation", "Access", "Origin", "bIsInherited", "bIsFinal", "bIsModified"]
VALUE_PROPS = ["Kind", "DeclaredTypeText", "DeclaredTypeKind", "DeclaredTypeVersePath", "ArchetypeClassVersePath", "ValueText", "Numerator",
               "Denominator", "ElementNames", "ElementKind", "bIsModified"]
EXPR_PROPS = ["Kind", "Path", "Step", "Depth", "Name", "VersePath", "VerseText"]

STRUCT_PROPS = {
    unreal.VerseCodeModelClassInfo: CLASS_PROPS,
    unreal.VerseCodeModelFieldInfo: FIELD_PROPS,
    unreal.VerseCodeModelParameterInfo: PARAMETER_PROPS,
    unreal.VerseCodeModelFunctionInfo: FUNCTION_PROPS,
    unreal.VerseCodeModelValueInfo: VALUE_PROPS,
    unreal.VerseCodeModelExprInfo: EXPR_PROPS,
}

ACCESS_REWRITABLE = ["Public", "Protected", "Private", "Internal"]
UNREWRITABLE_ACCESS = ("Scoped", "EpicInternal")


def json_key(name):
    return name[0].lower() + name[1:]


def enum_text(value):
    name = str(value.name)
    if "_" not in name and not name.isupper():
        return name
    return "".join(part.capitalize() for part in name.split("_"))


def convert(value):
    if isinstance(value, unreal.EnumBase):
        return enum_text(value)
    if isinstance(value, unreal.StructBase):
        return to_dict(value)
    if isinstance(value, (unreal.Array, list, tuple)):
        return [convert(element) for element in value]
    if isinstance(value, (unreal.Name, unreal.Text)):
        return str(value)
    return value


def to_dict(struct):
    return {json_key(prop): convert(struct.get_editor_property(prop)) for prop in STRUCT_PROPS[type(struct)]}


def last_segment(path):
    return path.rsplit("/", 1)[-1]


def declaring_type_path(entry):
    verse_path = entry.get("versePath", "")
    return verse_path.rsplit("/", 1)[0] if "/" in verse_path else verse_path


def unquote(text):
    if len(text) < 2 or not text.startswith('"') or not text.endswith('"'):
        return None
    return text[1:-1].replace('\\"', '"').replace("\\\\", "\\")


def parse_color(text):
    channels = {}
    for name in ("R", "G", "B"):
        match = re.search(r"\b%s\s*:=\s*([-+0-9.eE]+)" % name, text)
        try:
            number = float(match.group(1)) if match else 0.0
        except ValueError:
            number = 0.0
        channels[name.lower()] = max(0.0, min(1.0, number))
    return channels


def value_class_path(entry):
    """The class whose members the value shows: the class an archetype instantiates when it is not the declared type itself,
    or, for a material asset, the class the asset reflection declares for it. "" otherwise."""
    archetype_class = entry.get("archetypeClassVersePath", "")
    if archetype_class:
        return archetype_class if archetype_class.lower() != entry.get("declaredTypeVersePath", "").lower() else ""
    if entry.get("kind") == "Asset" and entry.get("declaredTypeVersePath", "").lower() == MATERIAL_PATH:
        match = MATERIAL_ASSET.search(entry.get("valueText", ""))
        return asset_class_path(match.group(1)) if match else ""
    return ""


NAVIGABLE_KINDS = ("Class", "Interface", "Struct")
ANY_ASSET = re.compile(r'MakeAsset\(\s*\w+\s*,\s*"([^"]+)"\s*\)')


def is_navigable(verse_path):
    """Whether a link to verse_path goes anywhere: a class, interface or struct with source, its own .verse file or, for
    a generated class tagged concrete, the source its first edit authors. Built-in types, digest types and the classes
    reflected from assets have none. Cached per path until the code model's revision moves."""
    if not verse_path or not verse_path.startswith("/"):
        return False
    revision = unreal.A2UIEditorLibrary.get_revision()
    if a2ui_cache.entries.get("navigable_revision") != revision:
        a2ui_cache.entries["navigable_revision"] = revision
        a2ui_cache.entries["navigable"] = {}
    known = a2ui_cache.entries.setdefault("navigable", {})
    if verse_path not in known:
        navigable = False
        try:
            if path_kind(verse_path) in NAVIGABLE_KINDS:
                info = to_dict(tools.get_class_info(verse_path))
                attributes = info.get("attributes", [])
                has_source = bool(info.get("sourceFilePath")) or bool(info.get("bHasSourceFileOnDisk")) \
                    or visible_classes.has_tag(attributes, visible_classes.CONCRETE_CLASS_TAG)
                navigable = has_source and not visible_classes.has_tag(attributes, visible_classes.REFLECTED_CLASS_TAG)
        except Exception:
            navigable = False
        known[verse_path] = navigable
    return known[verse_path]


def add_navigation(entry):
    """The type a value's links go to: the value's class, else the archetype's, else the declared type; and an asset
    value's class, from where the asset reflection puts the asset's."""
    type_path = entry.get("valueClassVersePath") or entry.get("archetypeClassVersePath") or entry.get("declaredTypeVersePath", "")
    entry["typeNavigationPath"] = type_path
    entry["bIsTypeNavigable"] = is_navigable(type_path)
    asset_class = ""
    if entry.get("kind") == "Asset":
        asset_class = entry.get("valueClassVersePath", "")
        if not asset_class:
            match = ANY_ASSET.search(entry.get("valueText", ""))
            asset_class = asset_class_path(match.group(1)) if match else ""
    entry["assetClassVersePath"] = asset_class
    entry["bIsAssetClassNavigable"] = is_navigable(asset_class)


MAP_ENTRY_NAMES = {"0": "key", "1": "value"}


def add_typed_value(entry):
    declared = entry.get("declaredTypeText", "")
    value_class = value_class_path(entry)
    entry["valueClassVersePath"] = value_class
    entry["typeLabel"] = "%s (%s)" % (declared, last_segment(value_class)) if value_class else declared
    add_navigation(entry)
    # A set option lists the value it holds as its one element, Value; an unset one lists none.
    if entry.get("kind") == "Option":
        entry["bIsSet"] = bool(entry.get("elementNames"))
    text = entry.get("valueText", "")
    # A char is shown and typed as Verse spells it, 'a' or 0o00 or 0u1F600: most of them have no glyph to show.
    if entry.get("kind") in ("Char8", "Char32"):
        entry["value"] = text
    # A rational is shown and typed as a whole number or as N/D. Built from its two numbers: valueText is Verse source,
    # which spells a fraction `N/D or 0`.
    if entry.get("kind") == "Rational":
        numerator = entry.get("numerator", 0)
        denominator = entry.get("denominator", 1)
        entry["value"] = str(numerator) if denominator == 1 else "%d/%d" % (numerator, denominator)
    if declared == "logic":
        if text in ("true", "false"):
            entry["value"] = text == "true"
    elif declared == "int":
        try:
            entry["value"] = int(text)
        except ValueError:
            pass
    elif declared == "float":
        try:
            entry["value"] = float(text)
        except ValueError:
            pass
    elif declared == "string":
        plain = unquote(text)
        if plain is not None:
            entry["value"] = plain
    elif declared == "color":
        entry["color"] = parse_color(text)


def value_info(class_path, value_path):
    return to_dict(tools.get_value_info(class_path, value_path))


def own_field_names(class_path):
    """The names of the members class_path declares itself, kept until the editor's revision moves."""
    revision = unreal.A2UIEditorLibrary.get_revision()
    if a2ui_cache.entries.get("own_field_names_revision") != revision:
        a2ui_cache.entries["own_field_names_revision"] = revision
        a2ui_cache.entries["own_field_names"] = {}
    cache = a2ui_cache.entries["own_field_names"]
    if class_path not in cache:
        try:
            cache[class_path] = {str(field.get_editor_property("Name")) for field in tools.get_fields(class_path, unreal.VerseCodeModelFieldFilter.OWN)}
        except Exception:
            cache[class_path] = None
    return cache[class_path]


def expression_rows(class_path, infos, index, inherited, budget):
    """The rows under the call or the archetype at infos[index], one per argument or member: a literal as the value it is,
    read at its path and edited as any value; a nested call or archetype as a row of the text it spells with rows of its own
    under it; anything else, a name or arithmetic, as a row of its text alone. The callee has no row: its call's row spells it."""
    depth = infos[index]["depth"]
    rows = []
    cursor = index + 1
    while cursor < len(infos) and infos[cursor]["depth"] > depth:
        info = infos[cursor]
        child_index = cursor
        cursor += 1
        if info["depth"] != depth + 1 or info["step"] == "Callee" or budget[0] <= 0:
            continue
        budget[0] -= 1
        # A position among a call's arguments, a name among an archetype's members.
        name = "[%s]" % info["step"] if info["step"].isdigit() else info["step"]
        if info["kind"] == "Literal":
            try:
                row = value_info(class_path, info["path"])
            except Exception:
                continue
            type_label = None
        else:
            # No value stands behind such a row: shaped like one, with no declared type, so that no editor is drawn for it.
            row = {"kind": "Expression", "declaredTypeText": "", "declaredTypeKind": "", "declaredTypeVersePath": "", "archetypeClassVersePath": "",
                   "valueText": info["verseText"], "numerator": 0, "denominator": 1, "elementNames": [], "elementKind": "", "bIsModified": False}
            callee = next((entry for entry in infos[child_index + 1:] if entry["depth"] == info["depth"] + 1 and entry["step"] == "Callee"), None) \
                if info["kind"] == "Invocation" else None
            type_label = callee["verseText"] if callee else (info["name"] if info["kind"] == "ArchetypeExpr" else "")
            if info["kind"] in ("Invocation", "ArchetypeExpr"):
                row["elements"] = expression_rows(class_path, infos, child_index, inherited, budget)
        row["name"] = name
        row["valuePath"] = info["path"]
        row["bIsMapEntry"] = False
        row["bIsInherited"] = inherited
        add_typed_value(row)
        if type_label is not None:
            row["typeLabel"] = type_label
        rows.append(row)
    return rows


def add_expression_elements(class_path, value_path, node, budget):
    """Under an initializer that is a call, `Tilt:rotation = MakeRotationFromYawPitchRollDegrees(45.0, 0.0, 0.0)`, the rows of
    its arguments. An initializer that is any other expression, a named constant or arithmetic, gets none."""
    try:
        infos = [to_dict(info) for info in tools.get_value_expression(class_path, value_path)]
    except Exception:
        return
    if infos and infos[0]["kind"] == "Invocation":
        node["elements"] = expression_rows(class_path, infos, 0, bool(node.get("bIsInherited")) and not node.get("valueClassVersePath"), budget)


def add_elements(class_path, value_path, node, depth, budget):
    if node.get("kind") == "Expression":
        if depth < 3 and budget[0] > 0:
            add_expression_elements(class_path, value_path, node, budget)
        return
    names = node.get("elementNames")
    if depth >= 3 or budget[0] <= 0 or node.get("kind") not in ("Archetype", "Array", "Option", "Tuple", "Map") or names is None:
        return
    # A map's entry is a tuple of its key, 0, and its value, 1: named for what they are, addressed by their index.
    entry_names = MAP_ENTRY_NAMES if node.get("bIsMapEntry") else {}
    own_names = own_field_names(node.get("archetypeClassVersePath", "")) if node.get("kind") == "Archetype" else None
    elements = []
    for name in names:
        if budget[0] <= 0:
            break
        element_path = "%s.%s" % (value_path, name)
        try:
            element = value_info(class_path, element_path)
        except Exception:
            budget[0] -= 1
            continue
        # A member the archetype's class inherits and the archetype does not write: every archetype lists those, and a value
        # class's rows show what they take. One its class declares, with a default the program does not have, stays listed.
        if element.get("kind") == "UnknownDefault" and own_names is not None and name not in own_names:
            continue
        budget[0] -= 1
        element["name"] = entry_names.get(name, name)
        element["valuePath"] = element_path
        element["bIsMapEntry"] = node.get("kind") == "Map"
        # Under a value showing its class's members, editable even when the value is inherited: set_value overrides it first.
        element["bIsInherited"] = bool(node.get("bIsInherited")) and not node.get("valueClassVersePath")
        add_typed_value(element)
        add_elements(class_path, element_path, element, depth + 1, budget)
        if element["valueClassVersePath"]:
            add_class_defaults(element["valueClassVersePath"], element.get("declaredTypeVersePath", ""), element_path, element, budget)
        elements.append(element)
    node["elements"] = elements


def asset_class_path(asset_path):
    """The concrete class the asset reflection declares for asset_path, generated or the user's, found by where its asset puts
    it: the asset's folder under its mount and its name, as FVerseAssetClassPaths spells them, beside the reflected class
    it derives. "" when not exactly one matches."""
    revision = unreal.A2UIEditorLibrary.get_revision()
    if a2ui_cache.entries.get("concrete_classes_revision") != revision:
        a2ui_cache.entries["concrete_classes_revision"] = revision
        try:
            a2ui_cache.entries["concrete_classes"] = visible_classes.concrete_class_paths()
        except Exception:
            a2ui_cache.entries["concrete_classes"] = []
    steps = asset_path.split(".", 1)[0].strip("/").split("/")
    if len(steps) < 2:
        return ""
    suffix = ("/" + "/".join(steps[1:-1] + [verse_identifier(steps[-1])])).lower()
    matches = [path for path in a2ui_cache.entries["concrete_classes"] if path.lower().endswith(suffix)]
    return matches[0] if len(matches) == 1 else ""


def add_class_defaults(value_class, declared_type_path, value_path, node, budget):
    """After the members a value sets, those its class declares beyond the declared type's that it does not, with the class's
    values: what an instance such as `Surface:material = M_Rock{}` takes from M_Rock. Editable, inherited value or not:
    set_value overrides an inherited value, then gives the member a value of the instance's own. Read-only under a
    material asset, which has no members to set."""
    try:
        base_names = {str(entry.get_editor_property("Name")) for entry in tools.get_fields(declared_type_path, unreal.VerseCodeModelFieldFilter.ALL)} if declared_type_path else set()
        entries = [to_dict(entry) for entry in tools.get_fields(value_class, unreal.VerseCodeModelFieldFilter.ALL)]
    except Exception:
        return
    set_names = {element.get("name") for element in node.get("elements", [])}
    defaults = []
    for entry in entries:
        name = entry["name"]
        if budget[0] <= 0:
            break
        if name in base_names or name in set_names:
            continue
        budget[0] -= 1
        try:
            element = value_info(value_class, name)
        except Exception:
            continue
        element["name"] = name
        element["valuePath"] = "%s.%s" % (value_path, name)
        element["bIsInherited"] = node.get("kind") != "Archetype"
        add_typed_value(element)
        defaults.append(element)
    node["elements"] = node.get("elements", []) + defaults


def describe_field(class_path, field, expand, budget):
    name = field["name"]
    field["valuePath"] = name
    field["newName"] = name
    field["bIsOverride"] = False
    add_typed_value(field)
    budget[0] -= 1
    try:
        info = value_info(class_path, name)
    except Exception:
        return
    field["kind"] = info["kind"]
    field["elementKind"] = info["elementKind"]
    field["elementNames"] = info["elementNames"]
    field["numerator"] = info["numerator"]
    field["denominator"] = info["denominator"]
    # Again now that the kind is known: a material asset's class is found only for an Asset value.
    add_typed_value(field)
    # Expanded even when inherited: a reflected mesh's material slots are inherited members of its concrete class, and what the
    # slot's material declares is the point of showing its class.
    value_class = field["valueClassVersePath"]
    if expand or value_class:
        add_elements(class_path, name, field, 0, budget)
    if value_class:
        add_class_defaults(value_class, field.get("declaredTypeVersePath", ""), name, field, budget)


def class_source_preview(class_path):
    """The source a save would write, or "" when the model cannot build it, so the file on disk stands in. A failure is
    remembered until the editor's revision moves, so a refresh that changes nothing does not raise it again."""
    revision = unreal.A2UIEditorLibrary.get_revision()
    if a2ui_cache.entries.get("preview_failed") == (class_path, revision):
        return ""
    try:
        return tools.preview_class_source(class_path)
    except Exception:
        a2ui_cache.entries["preview_failed"] = (class_path, revision)
        return ""


def slice_class(text, name):
    """The lines of the class Name declares in text: the attribute and comment lines right above its header, the header and
    the lines indented below it, with the header's indentation removed. The whole text when the header is not found."""
    lines = text.splitlines()
    header = re.compile(r"^(\s*)" + re.escape(name) + r"\s*(?:<[^>\n]*>\s*)*:=\s*(?:class|interface|struct)\b")
    for index, line in enumerate(lines):
        match = header.match(line)
        if not match:
            continue
        indent = len(match.group(1))
        start = index
        while start > 0 and lines[start - 1].strip().startswith(("@", "#")) and len(lines[start - 1]) - len(lines[start - 1].lstrip()) == indent:
            start -= 1
        end = index + 1
        while end < len(lines):
            if lines[end].strip() == "":
                end += 1
            elif len(lines[end]) - len(lines[end].lstrip()) <= indent:
                break
            else:
                end += 1
        block = lines[start:end]
        while block and block[-1].strip() == "":
            block.pop()
        return "\n".join(line[indent:] if len(line) >= indent else line.lstrip() for line in block)
    return text


def class_text(class_path, name):
    """The class's declaration as Verse source with the unsaved edits applied: sliced from the file a save would write, else
    from the file on disk."""
    text = class_source_preview(class_path)
    if not text:
        try:
            text = tools.get_source_text(class_path)
        except Exception:
            text = ""
    return slice_class(text or "", name)


MESH_ASSET = re.compile(r'MakeAsset\(\s*(mesh|skeletal_mesh)\s*,\s*"([^"]+)"\s*\)')
MATERIAL_ASSET = re.compile(r'MakeAsset\(\s*material\s*,\s*"([^"]+)"\s*\)')
MESH_STATE_BY_ASSET_TYPE = {"mesh": "mesh", "skeletal_mesh": "skeletalMesh"}


def describe_mesh(asset_type, asset_path):
    """/mesh for a mesh asset of the given Verse type: state is "mesh" (static) or "skeletalMesh" when the asset exists, so the
    Preview tab draws it with that asset editor's toolbar."""
    exists = unreal.EditorAssetLibrary.does_asset_exist(asset_path)
    return {"state": MESH_STATE_BY_ASSET_TYPE[asset_type] if exists else "none", "assetPath": asset_path}


MESH_COMPONENT_PATH = "/verse.org/scenegraph/mesh_component"
MATERIAL_PATH = "/verse.org/assets/material"
DEFAULT_MATERIAL_PREVIEW_MESH = "/Engine/EditorMeshes/EditorSphere.EditorSphere"


def has_supertype(class_path, supertype_path):
    """Whether supertype_path (lower case) is among the class's supertypes. The compiled program answers transitively for
    built classes; an unbuilt class (added, or with an added supertype) is walked through the supertypes the model declares."""
    seen = set()
    pending = [class_path]
    while pending:
        path = pending.pop()
        if path.lower() == supertype_path:
            return True
        if path in seen:
            continue
        seen.add(path)
        try:
            if any(str(supertype).lower() == supertype_path for supertype in tools.get_supertypes(path)):
                return True
        except Exception:
            pass
        try:
            pending.extend(str(supertype) for supertype in tools.get_class_info(path).get_editor_property("Supertypes"))
        except Exception:
            pass
    return False


def verse_identifier(text):
    """UE::Core::MakeValidVerseIdentifier: how the companion generator turns a slot or parameter name into a member name."""
    identifier = ""
    trailing_space = False
    for char in text:
        if char.isascii() and (char.isalnum() or char == "_"):
            if not identifier and char.isdigit():
                identifier += "_"
            identifier += char
            trailing_space = False
        elif char.isspace() and identifier and identifier[-1] != "_":
            identifier += "_"
            trailing_space = True
    if not identifier:
        return "_"
    if trailing_space and len(identifier) > 1:
        identifier = identifier[:-1]
    return identifier


def material_parameters(material_path, entries):
    """The parameter values among entries (rows or archetype elements) under the names the material gives them: a colour as
    {r, g, b}, a number as is. A member is named after its parameter the way the companion generator names it."""
    parameter_by_member = {}
    try:
        material = unreal.EditorAssetLibrary.load_asset(material_path)
        for name in list(unreal.MaterialEditingLibrary.get_vector_parameter_names(material)) + list(unreal.MaterialEditingLibrary.get_scalar_parameter_names(material)):
            parameter_by_member[verse_identifier(str(name))] = str(name)
    except Exception:
        pass
    parameters = {}
    for entry in entries:
        parameter = parameter_by_member.get(entry.get("name"))
        if parameter is None:
            continue
        if "color" in entry:
            parameters[parameter] = entry["color"]
        elif isinstance(entry.get("value"), (int, float)) and not isinstance(entry.get("value"), bool):
            parameters[parameter] = entry["value"]
    return parameters


def mesh_materials(class_path, asset_path, rows):
    """/mesh/materials: for each material slot the row of the class values named after it, own or inherited: a material asset,
    as a reflected mesh declares, with no parameters; or a material archetype, with the material asset and the parameters the
    archetype sets under the names the material gives them, so a preview can build the instance the runtime would. An
    inherited archetype row is expanded here, since the model expands own rows only."""
    try:
        mesh = unreal.EditorAssetLibrary.load_asset(asset_path)
        slot_list = mesh.get_editor_property("materials") if isinstance(mesh, unreal.SkeletalMesh) else mesh.get_editor_property("static_materials")
        slots = [str(slot.get_editor_property("material_slot_name")) for slot in slot_list]
    except Exception:
        return []
    slot_by_member = {verse_identifier(slot): slot for slot in slots}
    materials = []
    for row in rows:
        slot = slot_by_member.get(row.get("name"))
        if slot is None:
            continue
        if row.get("kind") == "Asset":
            match = MATERIAL_ASSET.search(row.get("valueText", ""))
            if match and unreal.EditorAssetLibrary.does_asset_exist(match.group(1)):
                materials.append({"slot": slot, "material": match.group(1), "parameters": material_parameters(match.group(1), row.get("elements", []))})
            continue
        if row.get("kind") != "Archetype":
            continue
        if "elements" not in row:
            row = dict(row)
            add_elements(class_path, row["name"], row, 0, [48])
        elements = {element.get("name"): element for element in row.get("elements", [])}
        # An instance of a material's class, `M_Rock{}`, sets no MaterialPath: the class's names the asset.
        material_path = (elements.get("MaterialPath") or {}).get("value") or class_material_path(row.get("valueClassVersePath", ""))
        if not material_path or not unreal.EditorAssetLibrary.does_asset_exist(material_path):
            continue
        materials.append({"slot": slot, "material": material_path, "parameters": material_parameters(material_path, elements.values())})
    return materials


def class_material_path(material_class):
    """The material asset a material class's MaterialPath names, own or inherited; "" without one."""
    if not material_class:
        return ""
    try:
        return unquote(value_info(material_class, "MaterialPath").get("valueText", "")) or ""
    except Exception:
        return ""


def mesh_preview(class_path, own_fields, inherited_groups):
    """/mesh: bIsMeshComponent when mesh_component is among the class's supertypes (the Preview tab's condition) and, only
    then, the mesh its Mesh field names, own or inherited; state "none" without one."""
    result = {"state": "none", "assetPath": "", "bIsMeshComponent": has_supertype(class_path, MESH_COMPONENT_PATH), "materials": []}
    if not result["bIsMeshComponent"]:
        return result
    rows = list(own_fields)
    for group in inherited_groups:
        rows.extend(group.get("fields", []))
    for row in rows:
        if row.get("name") == "Mesh" and row.get("kind") == "Asset":
            match = MESH_ASSET.search(row.get("valueText", ""))
            if match:
                result.update(describe_mesh(match.group(1), match.group(2)))
                break
    if result["state"] != "none":
        result["materials"] = mesh_materials(class_path, result["assetPath"], rows)
    return result


def material_preview(class_path, own_fields, inherited_groups):
    """/material: bIsMaterial when material is among the class's supertypes (the Preview tab's condition), the material asset
    its MaterialPath member names (own or inherited) and, as a one-entry list without a slot, the material with the parameter
    values the class sets (own or inherited), so the preview shape wears it everywhere; state "none" without one."""
    result = {"state": "none", "assetPath": "", "bIsMaterial": has_supertype(class_path, MATERIAL_PATH), "materials": []}
    if not result["bIsMaterial"]:
        return result
    rows = list(own_fields)
    for group in inherited_groups:
        rows.extend(group.get("fields", []))
    for row in rows:
        if row.get("name") == "MaterialPath" and row.get("declaredTypeText") == "string":
            material_path = row.get("value") or ""
            if material_path and unreal.EditorAssetLibrary.does_asset_exist(material_path):
                result.update({"state": "material", "assetPath": material_path})
            break
    if result["state"] == "material":
        result["materials"] = [{"material": result["assetPath"], "parameters": material_parameters(result["assetPath"], rows)}]
    return result


def described_fields():
    revision = unreal.A2UIEditorLibrary.get_revision()
    if a2ui_cache.entries.get("model_revision") != revision:
        a2ui_cache.entries["model_revision"] = revision
        a2ui_cache.entries["described_fields"] = {}
    return a2ui_cache.entries.setdefault("described_fields", {})


def describe_field_cached(class_path, field, expand, budget):
    cache = described_fields()
    key = "%s|%d|%s" % (class_path, 1 if expand else 0, json.dumps(field, sort_keys=True))
    cached = cache.get(key)
    if cached is not None:
        field.update(json.loads(cached[0]))
        budget[0] -= cached[1]
        return
    before = budget[0]
    describe_field(class_path, field, expand, budget)
    if len(cache) > 4000:
        cache.clear()
    cache[key] = (json.dumps(field), before - budget[0])


def access_options(levels, current, unspecified_label=None):
    options = []
    if unspecified_label is not None:
        options.append({"label": unspecified_label, "value": ""})
    listed = not current
    for level in levels:
        options.append({"label": "<%s>" % level.lower(), "value": level})
        listed = listed or current == level
    if not listed:
        options.append({"label": "<%s>" % current.lower(), "value": current})
    return options


def class_outline(class_path, klass, own_fields, member_groups, function_rows):
    """/outline: the shown class as a tree, the fields and functions it declares (overrides included), from the rows the
    model already built."""
    declared = list(own_fields) + [field for group in member_groups for field in group.get("fields", []) if field.get("bIsOverride")]
    return {
        "name": klass.get("name", last_segment(class_path)),
        "versePath": class_path,
        "kind": klass.get("kind", ""),
        "bIsModified": bool(klass.get("bIsModified")),
        "fields": [{"name": field.get("name", ""), "typeText": field.get("declaredTypeText", ""), "storage": field.get("storage", ""),
                    "bIsOverride": bool(field.get("bIsOverride")), "kind": field.get("kind", ""), "elementKind": field.get("elementKind", ""),
                    "declaredTypeVersePath": field.get("declaredTypeVersePath", ""),
                    "bIsTypeNavigable": is_navigable(field.get("declaredTypeVersePath", ""))} for field in declared],
        "functions": [{"name": function.get("name", ""), "signature": function.get("signatureText", ""),
                       "parametersText": function.get("parametersText", ""), "returnTypeText": function.get("returnTypeText", ""),
                       "rowKey": function.get("rowKey", "")} for function in function_rows],
    }


def source_control_state(klass):
    path = klass.get("sourceFilePath") or ""
    state = {"bIsAvailable": False, "bHasFile": bool(klass.get("bHasSourceFileOnDisk")), "bIsWritable": False, "bIsSourceControlled": False,
             "bCanCheckOut": False, "bIsCheckedOut": False, "bCanAdd": False, "bCanRevert": False, "bCanCheckIn": False, "bIsCurrent": True,
             "bIsCheckedOutOther": False, "checkedOutOther": ""}
    if state["bHasFile"]:
        state["bIsWritable"] = os.access(path, os.W_OK)
    try:
        state["bIsAvailable"] = bool(unreal.SourceControl.is_available())
        if state["bIsAvailable"] and state["bHasFile"]:
            file_state = unreal.SourceControl.query_file_state(path, True, True)
            state.update({"bIsSourceControlled": bool(file_state.is_source_controlled), "bCanCheckOut": bool(file_state.can_check_out),
                          "bIsCheckedOut": bool(file_state.is_checked_out), "bCanAdd": bool(file_state.can_add), "bCanRevert": bool(file_state.can_revert),
                          "bCanCheckIn": bool(file_state.can_check_in), "bIsCurrent": bool(file_state.is_current),
                          "bIsCheckedOutOther": bool(file_state.is_checked_out_other), "checkedOutOther": str(file_state.checked_out_other)})
    except Exception:
        pass
    return state


def compile_on_save():
    try:
        return bool(unreal.get_default_object(unreal.VerseEditorSettings).get_editor_property("bCompileVerseOnAssetEditorSave"))
    except Exception:
        return False


def path_kind(verse_path):
    return enum_text(tools.get_verse_path_kind(verse_path))


def build(class_path, value_paths):
    fields = [to_dict(f) for f in tools.get_fields(class_path, unreal.VerseCodeModelFieldFilter.ALL)]

    klass = to_dict(tools.get_class_info(class_path))
    class_kind = klass.get("kind", "")
    supertypes = klass.get("supertypes", [])
    # A supertype tagged reflected stands for an asset: what it declares, implements and derives reads as the nearest
    # shown class below it, this class when none stands between, and its own supertypes take its place there.
    hidden_owner = {}
    shown_supertypes = []
    seen = set()
    pending = [(supertype, "", False) for supertype in supertypes]
    while pending:
        supertype, owner, from_hidden = pending.pop(0)
        if supertype in seen:
            continue
        seen.add(supertype)
        try:
            supertype_info = to_dict(tools.get_class_info(supertype))
        except Exception:
            supertype_info = {}
        next_supertypes = [str(path) for path in supertype_info.get("supertypes", [])]
        if visible_classes.has_tag(supertype_info.get("attributes", []), visible_classes.REFLECTED_CLASS_TAG):
            hidden_owner[supertype] = owner
            pending = [(path, owner, True) for path in next_supertypes] + pending
            continue
        if not owner:
            shown_supertypes.append((supertype, from_hidden))
        pending.extend((path, supertype, False) for path in next_supertypes)
    superclass = {}
    interfaces = []
    superclass_options = []
    superclass_path = ""
    for supertype, from_hidden in shown_supertypes:
        entry = {"name": last_segment(supertype), "versePath": supertype, "bIsInherited": from_hidden, "bIsNavigable": is_navigable(supertype)}
        if path_kind(supertype) == "Class":
            superclass = entry
            superclass_path = supertype
            superclass_options.append({"label": last_segment(supertype), "value": supertype})
        else:
            entry["index"] = str(len(interfaces))
            interfaces.append(entry)
    # An asset's generated concrete class has no source yet: the first edit authors it, so it is offered as editable.
    if visible_classes.is_concrete_class(class_path, supertypes, hidden_owner):
        klass["bIsSourceEditable"] = True
    klass["name"] = last_segment(class_path)
    klass["sourceText"] = class_text(class_path, klass["name"])
    klass["superclass"] = superclass
    klass["interfaces"] = interfaces
    klass["superclassPath"] = superclass_path
    klass["superclassOptions"] = superclass_options
    klass["interfaceSummary"] = "%d Array %s" % (len(interfaces), "element" if len(interfaces) == 1 else "elements")
    klass["supertypeSummary"] = "%d %s" % (len(supertypes), "supertype" if len(supertypes) == 1 else "supertypes")
    klass["modifiedMarker"] = "*" if klass.get("bIsModified") else ""
    access = klass.get("access", "")
    klass["bIsAccessEditable"] = bool(klass.get("bIsSourceEditable")) and access not in UNREWRITABLE_ACCESS
    klass["accessOptions"] = access_options(["Public", "Internal"], access)
    klass["memberAccessOptions"] = access_options(["Public"] if class_kind == "Struct" else ACCESS_REWRITABLE, "")
    ctor_access = klass.get("constructorAccess", "") if klass.get("bIsConstructorAccessExplicit") else ""
    klass["constructorAccess"] = ctor_access
    klass["constructorAccessOptions"] = access_options(["Public", "Internal", "Protected", "Private"], ctor_access, "Not Specified")

    declarers = {}

    def find_declaring_supertype(field_name):
        for supertype in supertypes:
            table = declarers.get(supertype)
            if table is None:
                table = {}
                for entry in tools.get_fields(supertype, unreal.VerseCodeModelFieldFilter.ALL):
                    entry_dict = to_dict(entry)
                    table[entry_dict["name"]] = declaring_type_path(entry_dict)
                declarers[supertype] = table
            if field_name in table:
                return table[field_name] or supertype
        return ""

    budget = [400]
    own_fields = []
    group_order = []
    group_fields = {}
    for field in fields:
        inherited = bool(field.get("bIsInherited"))
        describe_field_cached(class_path, field, not inherited, budget)
        field["bIsNew"] = False
        removed = bool(field.get("bIsDeclarationRemoved"))
        field_access = field.get("access", "")
        own = not inherited and not removed and field.get("origin") == "Declared"
        field["bIsStorageEditable"] = own and class_kind != "Struct"
        field["bIsAccessEditable"] = own and field_access not in UNREWRITABLE_ACCESS
        field["accessOptions"] = access_options(["Public"] if class_kind == "Struct" else ACCESS_REWRITABLE, field_access)
        field["newTypePath"] = ""
        type_path = ""
        if inherited:
            type_path = declaring_type_path(field)
        elif field.get("origin") == "Override":
            field["bIsOverride"] = not removed
            type_path = find_declaring_supertype(field["name"])
        type_path = hidden_owner.get(type_path, type_path)
        if not type_path:
            own_fields.append(field)
            continue
        if type_path not in group_fields:
            group_order.append(type_path)
            group_fields[type_path] = []
        group_fields[type_path].append(field)

    inherited_groups = [{"type": last_segment(p), "typeVersePath": p, "bIsNavigable": is_navigable(p), "fields": group_fields[p]} for p in group_order]
    member_order = [s for s in supertypes if s in group_fields]
    for p in group_order:
        if p not in member_order:
            member_order.append(p)
    member_groups = [{"title": last_segment(p), "typeVersePath": p, "bIsNavigable": is_navigable(p), "variant": "heading", "expanded": False, "indent": 0,
                      "fields": group_fields[p]} for p in member_order]

    function_rows = []
    function_group_order = []
    function_groups = {}
    for function in tools.get_functions(class_path, unreal.VerseCodeModelFieldFilter.ALL):
        entry = to_dict(function)
        name = entry.get("name", "")
        parameters_text = entry.get("parametersText", "")
        entry["signatureText"] = "%s%s:%s" % (name, parameters_text, entry.get("returnTypeText", ""))
        entry["newName"] = name
        entry["rowKey"] = name + parameters_text
        for index, parameter in enumerate(entry.get("parameters", [])):
            parameter["index"] = str(index)
            parameter["functionName"] = name
            parameter["signature"] = entry.get("signature", "")
            parameter["parametersText"] = parameters_text
        if not entry.get("bIsInherited"):
            function_rows.append(entry)
            continue
        type_path = hidden_owner.get(declaring_type_path(entry), declaring_type_path(entry))
        if not type_path:
            function_rows.append(entry)
            continue
        if type_path not in function_groups:
            function_group_order.append(type_path)
            function_groups[type_path] = []
        function_groups[type_path].append(entry)
    function_group_list = [{"type": last_segment(p), "typeVersePath": p, "bIsNavigable": is_navigable(p), "functions": function_groups[p]} for p in function_group_order]

    values = {}
    for value_path in value_paths:
        try:
            info = value_info(class_path, value_path)
        except Exception:
            continue
        add_typed_value(info)
        values[value_path] = info

    return {
        "classPath": class_path,
        "summary": "%s: %d fields, %d inherited groups, %d functions" % (class_path, len(own_fields), len(inherited_groups), len(function_rows)),
        "newDeclaration": "",
        "ui": {"filter": "", "functionFilter": "", "showInherited": True, "pickedInterface": "", "editing": "", "hovered": "",
               "materialPreviewMesh": DEFAULT_MATERIAL_PREVIEW_MESH, "compileOnSave": compile_on_save(),
               "pendingField": {"active": False, "name": "NewVar", "typeText": "logic", "typePath": "logic", "typeModule": "",
                                "access": "Public", "storage": "Var"}},
        "class": klass,
        "fields": own_fields,
        "inheritedGroups": inherited_groups,
        "memberGroups": member_groups,
        "functions": function_rows,
        "functionGroups": function_group_list,
        "typeCatalog": {"module": class_path.rsplit("/", 1)[0]},
        "mesh": mesh_preview(class_path, own_fields, inherited_groups),
        "material": material_preview(class_path, own_fields, inherited_groups),
        "outline": class_outline(class_path, klass, own_fields, member_groups, function_rows),
        "sourceControl": source_control_state(klass),
        "values": values,
    }


result = build(context["classPath"], context.get("valuePaths") or [])
