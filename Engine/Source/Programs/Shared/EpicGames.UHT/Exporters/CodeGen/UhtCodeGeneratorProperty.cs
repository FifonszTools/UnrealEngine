// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Generic;
using System.Text;
using EpicGames.UHT.Types;
using EpicGames.UHT.Utils;

namespace EpicGames.UHT.Exporters.CodeGen;

static class UhtCodeGeneratorProperty
{
	extension(StringBuilder builder)
	{

		public StringBuilder AppendPropertiesDecl(UhtPropertyMemberContext context, UhtUsedDefineScopes<UhtProperty> properties, UhtDefineScopeNexts<UhtProperty>? propertyNexts, int tabs)
		{
			UhtSession session = context.OuterStruct.Session;
			builder.AppendConstInitBlock(session, () =>
			{
				if (properties.IsEmpty)
				{
					builder.Append($"{tabs.Tabs}static consteval FProperty* GetFirstProperty() {{ return nullptr; }}\r\n");
				}
				else
				{
					builder.AppendInstances(properties, (builder, property, propertyIndex) =>
					{
						context.PropertyIndex = propertyIndex;
						UhtCppIdentifier identifier = UhtNames.GetPropertyIdentifier(property);
						UhtVerseValueEmitMode emitMode = property.VerseValueEmitMode;
						if (emitMode != UhtVerseValueEmitMode.AsIs)
						{
							builder.AppendLine("#if WITH_VERSE_VM_LAYOUT");
							if (emitMode == UhtVerseValueEmitMode.WithLegacy)
							{
								context.LegacyMode = UhtLegacyMode.LegacyProperty;
								builder.AppendConstInitDecl(property, context, identifier.AppendSuffix("_Legacy"), tabs);
							}
							context.LegacyMode = UhtLegacyMode.LegacyRestValue;
							UhtProperty.AppendConstInitDecl(builder, property, identifier, tabs, "VRestValueProperty");
							builder.AppendLine("#else");
						}
						context.LegacyMode = UhtLegacyMode.NotLegacyProperty;
						builder.AppendConstInitDecl(property, context, identifier, tabs);
						if (emitMode != UhtVerseValueEmitMode.AsIs)
						{
							builder.AppendLine("#endif");
						}
					});

					// declare consteval function to provide first property for constructor unconditionally - body will be empty if there are no properties
					builder.Append($"{tabs.Tabs}static consteval FProperty* GetFirstProperty();\r\n");

					// for properties which have more than one 'next' property depending on preprocessor definitions, define a function to return the correct property
					builder.AppendInstances(properties, (builder, property, propertyIndex) =>
					{
						builder.AppendNextFunction(propertyNexts!, propertyIndex, tabs);
					});
				}
			});

			builder.AppendParamsBlock(session, () =>
			{
				builder.AppendInstances(properties,
					builder => { },
					(builder, property, _) =>
					{
						UhtCppIdentifier identifier = UhtNames.GetPropertyIdentifier(property);
						UhtVerseValueEmitMode emitMode = property.VerseValueEmitMode;
						if (emitMode != UhtVerseValueEmitMode.AsIs)
						{
							builder.AppendLine("#if WITH_VERSE_VM_LAYOUT");
							if (emitMode == UhtVerseValueEmitMode.WithLegacy)
							{
								context.LegacyMode = UhtLegacyMode.LegacyProperty;
								builder.AppendParamsDecl(property, context, identifier.AppendSuffix("_Legacy"), tabs);
							}
							context.LegacyMode = UhtLegacyMode.LegacyRestValue;
							UhtProperty.AppendParamsDecl(builder, identifier, tabs, "FVerseValuePropertyParams");
							builder.AppendLine("#else");
						}
						context.LegacyMode = UhtLegacyMode.NotLegacyProperty;
						builder.AppendParamsDecl(property, context, identifier, tabs);
						if (emitMode != UhtVerseValueEmitMode.AsIs)
						{
							builder.AppendLine("#endif");
						}
					},
					builder => builder.Append($"{tabs.Tabs}static const UECodeGen_Private::FPropertyParamsBase* const PropPointers[];\r\n")
					);
			});

			return builder;
		}

		public StringBuilder AppendPropertyAccessorDecls(int tabs, IEnumerable<UhtProperty> properties)
		{
			foreach (UhtProperty property in properties)
			{
				if (property.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.GetterFound))
				{
					builder.Append($"{tabs.Tabs}static void {property.GetterWrapperName}(const void* Object, void* OutValue); \\\r\n");
				}
				if (property.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.SetterFound))
				{
					builder.Append($"{tabs.Tabs}static void {property.SetterWrapperName}(void* Object, const void* InValue); \\\r\n");
				}
			}
			return builder;
		}

		public StringBuilder AppendPropertiesDefs(UhtPropertyMemberContext context, UhtUsedDefineScopes<UhtProperty> properties, UhtDefineScopeNexts<UhtProperty>? propertyNexts, int tabs)
		{
			if (properties.IsEmpty)
			{
				return builder;
			}

			UhtSession session = context.OuterStruct.Session;

			builder.AppendConstInitBlock(session, () =>
			{
				builder.AppendInstances(properties, (builder, property, propertyIndex) =>
				{
					context.PropertyIndex = propertyIndex;
					UhtCppIdentifier identifier = UhtNames.GetPropertyIdentifier(property);
					UhtVerseValueEmitMode emitMode = property.VerseValueEmitMode;
					if (emitMode != UhtVerseValueEmitMode.AsIs)
					{
						builder.AppendLine("#if WITH_VERSE_VM_LAYOUT");
						if (emitMode == UhtVerseValueEmitMode.WithLegacy)
						{
							context.LegacyMode = UhtLegacyMode.LegacyProperty;
							builder.AppendConstInitDef(property, context, identifier.AppendSuffix("_Legacy"), (builder) => property.AppendConstInitPtr(builder, identifier, tabs, ""), "0", tabs);
							context.LegacyMode = UhtLegacyMode.LegacyRestValue;
							UhtProperty.AppendConstInitDefStart(builder, property, context, identifier, null, null, tabs, "VRestValueProperty");
							context.LegacyMode = UhtLegacyMode.LegacyProperty;
							property.AppendConstInitPtr(builder, identifier.AppendSuffix("_Legacy"), 0, ", ");
							context.LegacyMode = UhtLegacyMode.LegacyRestValue;
							UhtProperty.AppendConstInitDefEnd(builder, property, context);
						}
						else
						{
							context.LegacyMode = UhtLegacyMode.LegacyRestValue;
							UhtProperty.AppendConstInitDefStart(builder, property, context, identifier, null, null, tabs, "VRestValueProperty");
							builder.Append("nullptr, ");
							UhtProperty.AppendConstInitDefEnd(builder, property, context);
						}
						builder.AppendLine("#else");
					}
					context.LegacyMode = UhtLegacyMode.NotLegacyProperty;
					builder.AppendConstInitDef(property, context, identifier, null, null, tabs);
					if (emitMode != UhtVerseValueEmitMode.AsIs)
					{
						builder.AppendLine("#endif");
					}
				});

				builder.AppendNextFunction(propertyNexts!, -1, tabs);
			});

			builder.AppendParamsBlock(session, () =>
			{
				builder.AppendInstances(properties,
					(builder, property, _) =>
					{
						UhtCppIdentifier identifier = UhtNames.GetPropertyIdentifier(property);
						UhtVerseValueEmitMode emitMode = property.VerseValueEmitMode;
						if (emitMode != UhtVerseValueEmitMode.AsIs)
						{
							builder.AppendLine("#if WITH_VERSE_VM_LAYOUT");
							if (emitMode == UhtVerseValueEmitMode.WithLegacy)
							{
								context.LegacyMode = UhtLegacyMode.LegacyProperty;
								builder.AppendParamsDef(property, context, identifier.AppendSuffix("_Legacy"), "0", tabs);
								context.LegacyMode = UhtLegacyMode.LegacyRestValue;
								UhtProperty.AppendParamsDefStart(builder, property, context, identifier, null, tabs, "FVerseValuePropertyParams", "UECodeGen_Private::EPropertyGenFlags::VerseLegacyValue", true);
								UhtProperty.AppendParamsDefEnd(builder, property, context, identifier);
							}
							else
							{
								context.LegacyMode = UhtLegacyMode.LegacyRestValue;
								UhtProperty.AppendParamsDefStart(builder, property, context, identifier, null, tabs, "FVerseValuePropertyParams", "UECodeGen_Private::EPropertyGenFlags::VerseValue", true);
								UhtProperty.AppendParamsDefEnd(builder, property, context, identifier);
							}
							builder.AppendLine("#else");
						}
						context.LegacyMode = UhtLegacyMode.NotLegacyProperty;
						builder.AppendParamsDef(property, context, identifier, null, tabs);
						if (emitMode != UhtVerseValueEmitMode.AsIs)
						{
							builder.AppendLine("#endif");
						}
					});

				builder.AppendInstances(properties,
					builder => builder.Append($"{tabs.Tabs}const UECodeGen_Private::FPropertyParamsBase* const UHT_STATICS::PropPointers[] = {{\r\n"),
					(builder, property, _) =>
					{
						UhtCppIdentifier identifier = UhtNames.GetPropertyIdentifier(property);
						UhtVerseValueEmitMode emitMode = property.VerseValueEmitMode;
						if (emitMode != UhtVerseValueEmitMode.AsIs)
						{
							builder.AppendLine("#if WITH_VERSE_VM_LAYOUT");
							if (emitMode == UhtVerseValueEmitMode.WithLegacy)
							{
								context.LegacyMode = UhtLegacyMode.LegacyProperty;
								builder.AppendParamsPtr(property, context, identifier.AppendSuffix("_Legacy"), tabs + 1);
							}
							context.LegacyMode = UhtLegacyMode.LegacyRestValue;
							UhtProperty.AppendParamsPtr(builder, identifier, tabs + 1);
							builder.AppendLine("#else");
						}
						context.LegacyMode = UhtLegacyMode.NotLegacyProperty;
						builder.AppendParamsPtr(property, context, UhtNames.GetPropertyIdentifier(property), tabs + 1);
						if (emitMode != UhtVerseValueEmitMode.AsIs)
						{
							builder.AppendLine("#endif");
						}
					},
					builder =>
					{
						builder.Append($"{tabs.Tabs}}};\r\n");
						builder.Append($"{tabs.Tabs}static_assert(UE_ARRAY_COUNT(UHT_STATICS::PropPointers) < 2048);\r\n");
					});
			});

			return builder;
		}

		public StringBuilder AppendPropertyAccessorDefs(UhtField container, IEnumerable<UhtProperty> properties)
		{
			bool isPartial = container is UhtPartial;
			foreach (UhtProperty property in properties)
			{
				bool isEnumAsByte = property is UhtByteProperty byteProperty && byteProperty.Enum != null;
				if (property.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.GetterFound))
				{
					builder.Append($"void {container.FullyQualifiedSourceName}::{property.GetterWrapperName}(const void* Object, void* OutValue)\r\n");
					builder.Append("{\r\n");
					using (UhtPreprocessorConditionalBlock blockEmitter = new(builder, property.DefineScope))
					{
						if (isPartial)
						{
							builder.Append($"\tconst {container.FullyQualifiedSourceName}* Obj = (const {container.FullyQualifiedSourceName}*)((const uint8*)Object + PartialOffset);\r\n");
						}
						else
						{
							builder.Append($"\tconst {container.SourceName}* Obj = (const {container.SourceName}*)Object;\r\n");
						}
						if (property.IsStaticArray)
						{
							builder.Append($"\t{property.TypeText.GetterSetterArg}* Source = ({property.TypeText.GetterSetterArg}*)Obj->{property.Getter!}();\r\n");
							builder.Append($"\t{property.TypeText.GetterSetterArg}* Result = ({property.TypeText.GetterSetterArg}*)OutValue;\r\n");
							builder.Append($"\tCopyAssignItems(Result, Source, {property.ArrayDimensions});\r\n");
						}
						else if (isEnumAsByte)
						{
							// If someone passed in a TEnumAsByte instead of the actual enum value, the cast in the else clause would cause an issue.
							// Since this is known to be a TEnumAsByte, we just fetch the first byte.  *HOWEVER* on MSB machines where 
							// the actual enum value is passed in this will fail and return zero if the native size of the enum > 1 byte.
							builder.Append("\tuint8& Result = *(uint8*)OutValue;\r\n");
							builder.Append($"\tResult = (uint8)Obj->{property.Getter!}();\r\n");
						}
						else
						{
							builder.Append($"\t{property.TypeText.GetterSetterArg}& Result = *({property.TypeText.GetterSetterArg}*)OutValue;\r\n");
							builder.Append($"\tResult = ({property.TypeText.GetterSetterArg})Obj->{property.Getter!}();\r\n");
						}
					}
					builder.Append("}\r\n");
				}
				if (property.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.SetterFound))
				{
					builder.Append($"void {container.FullyQualifiedSourceName}::{property.SetterWrapperName}(void* Object, const void* InValue)\r\n");
					builder.Append("{\r\n");
					using (UhtPreprocessorConditionalBlock blockEmitter = new(builder, property.DefineScope))
					{
						if (isPartial)
						{
							builder.Append($"\t{container.FullyQualifiedSourceName}* Obj = ({container.FullyQualifiedSourceName}*)((uint8*)Object + PartialOffset);\r\n");
						}
						else
						{
							builder.Append($"\t{container.SourceName}* Obj = ({container.SourceName}*)Object;\r\n");
						}
						if (property.IsStaticArray)
						{
							builder.Append($"\t{property.TypeText.GetterSetterArg}* Value = ({property.TypeText.GetterSetterArg}*)InValue;\r\n");
						}
						else if (isEnumAsByte)
						{
							// If someone passed in a TEnumAsByte instead of the actual enum value, the cast in the else clause would cause an issue.
							// Since this is known to be a TEnumAsByte, we just fetch the first byte.  *HOWEVER* on MSB machines where 
							// the actual enum value is passed in this will fail and return zero if the native size of the enum > 1 byte.
							builder.Append($"\t{property.TypeText.GetterSetterArg} Value = ({property.TypeText.GetterSetterArg})*(uint8*)InValue;\r\n");
						}
						else
						{
							builder.Append($"\t{property.TypeText.GetterSetterArg}& Value = *({property.TypeText.GetterSetterArg}*)InValue;\r\n");
						}
						builder.Append($"\tObj->{property.Setter!}(Value);\r\n");
					}
					builder.Append("}\r\n");
				}
			}
			return builder;
		}
	}
}
