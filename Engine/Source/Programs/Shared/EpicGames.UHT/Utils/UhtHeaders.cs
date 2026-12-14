// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Text;
using EpicGames.Core;
using EpicGames.UHT.Exporters.CodeGen;
using EpicGames.UHT.Types;

namespace EpicGames.UHT.Utils
{

	/// <summary>
	/// Collection of information about required include files
	/// </summary>
	public class UhtHeaders
	{

		/// <summary>
		/// Number of exported classes
		/// </summary>
		public int ClassCount { get; set; } = 0;

		/// <summary>
		/// Number of exported enums
		/// </summary>
		public int EnumCount { get; set; } = 0;

		/// <summary>
		/// Number of exported partials
		/// </summary>
		public int PartialCount { get; set; } = 0;

		/// <summary>
		/// A partial declares PreSave, whose generated wrapper takes the save context by value
		/// </summary>
		public bool PartialPreSave { get; set; } = false;

		/// <summary>
		/// A partial declares GetAssetRegistryTags, whose generated wrapper takes the tags context by value
		/// </summary>
		public bool PartialGetAssetRegistryTags { get; set; } = false;

		/// <summary>
		/// Number of exported script structs
		/// </summary>
		public int ScriptStructCount { get; set; } = 0;

		/// <summary>
		/// If true, the header contains exported verse classes
		/// </summary>
		public bool HasVerseClass { get; set; } = false;

		/// <summary>
		/// If true, the header contains exported verse enumerations
		/// </summary>
		public bool HasVerseEnum { get; set; } = false;

		/// <summary>
		/// If true, the header contains exported verse functions
		/// </summary>
		public bool HasVerseFunction { get; set; } = false;

		/// <summary>
		/// If true, the header contains exported verse script structs
		/// </summary>
		public bool HasVerseScriptStruct { get; set; } = false;

		/// <summary>
		/// If true, RigVM headers are required
		/// </summary>
		public bool RigVM { get; set; } = false;

		/// <summary>
		/// If true, the ArchiveUObjectFromStructuredArchive.h is required
		/// </summary>
		public bool ArchiveSerializer { get; set; } = false;

		/// <summary>
		/// If true, the StructuredArchive.h is required
		/// </summary>
		public bool StructuredArchiveSerializer { get; set; } = false;

		/// <summary>
		/// If true, PushModelMacros.h is required
		/// </summary>
		public bool PushModel { get; set; } = false;

		/// <summary>
		/// If true, FastArraySerializerImplementation.h is required
		/// </summary>
		public bool FastArray { get; set; } = false;

		/// <summary>
		/// If true, CoreNet.h is required
		/// </summary>
		public bool CoreNet { get; set; } = false;

		/// <summary>
		/// If true, the header contains a verse type.  Code generation includes are required
		/// </summary>
		public bool VerseCodeGen { get; set; } = false;

		/// <summary>
		/// If true, VerseField.h is required. This defines TVal
		/// </summary>
		public bool VerseField { get; set; } = false;

		/// <summary>
		/// If true, VersePointer.h is required. This defines TPtr
		/// </summary>
		public bool VersePointer { get; set; } = false;

		/// <summary>
		/// If true, VerseTask.h is required in the header file
		/// </summary>
		public bool VerseTaskHeader { get; set; } = false;

		/// <summary>
		/// If true, VerseTask.h is required in the cpp file
		/// </summary>
		public bool VerseTaskCpp { get; set; } = false;

		/// <summary>
		/// If true, VerseVM/VVMCoroutine.h is required
		/// </summary>
		public bool VerseCoroutine { get; set; } = false;

		/// <summary>
		/// If true, VerseClassProperty.h is required
		/// </summary>
		public bool VerseClassProperty { get; set; } = false;

		/// <summary>
		/// If true, VerseStringProperty.h is required
		/// </summary>
		public bool VerseStringProperty { get; set; } = false;

		/// <summary>
		/// If true, VerseValueProperty.h is required 
		/// </summary>
		public bool VerseValueProperty { get; set; } = false;

		/// <summary>
		/// If true, VerseVM/LegacyFunctionProperty.h is required
		/// </summary>
		public bool VerseFunctionProperty { get; set; } = false;

		/// <summary>
		/// Collection of referenced headers
		/// </summary>
		public HashSet<UhtHeaderFile> ReferencedHeaders { get; } = [];

		/// <summary>
		/// Add all the required includes normally needed by the generated header h file.
		/// </summary>
		/// <param name="module">Module containing the source file being generated</param>
		/// <param name="exportedTypes">Collection of fields being exported in the generated file</param>
		/// <param name="includesToAdd">Collection of files to include</param>
		internal List<string> AddHFileIncludes(UhtModule module, List<UhtField> exportedTypes, List<string> includesToAdd)
		{
			includesToAdd.Add("UObject/ObjectMacros.h");
			if (ClassCount > 0 || EnumCount > 0 || ScriptStructCount > 0)
			{
				// We need to specialize StaticClass/StaticStruct/StaticEnum template 
				includesToAdd.Add("UObject/ReflectedTypeAccessors.h");
			}
			if (ScriptStructCount > 0)
			{
				// TBaseStructure must always be usable alongside a USTRUCT's definition
				includesToAdd.Add("UObject/BaseStructure.h");
			}
			if (EnumCount > 0)
			{
				// We need to specialize TIsUEnumClass
				includesToAdd.Add("Templates/IsUEnumClass.h");
			}

			// This check isn't technically correct.  If we have a header with just enumerations and delegates, we will 
			// still use ScriptMacros.h when all we need is NoDestroy.
			if (module.Module.MinimizeGeneratedIncludes || (exportedTypes.Count > 0 && EnumCount == exportedTypes.Count))
			{
				includesToAdd.Add("Templates/NoDestroy.h");
			}
			else
			{
				includesToAdd.Add("UObject/ScriptMacros.h");
			}

			if (PushModel)
			{
				includesToAdd.Add("Net/Core/PushModel/PushModelMacros.h");
			}
			if (VerseStringProperty)
			{
				includesToAdd.Add("VerseVM/VVMNativeString.h");
			}
			if (VerseValueProperty)
			{
				includesToAdd.Add("VerseValue.h");
			}
			if (VerseCodeGen)
			{
				includesToAdd.Add("VerseInteropMacros.h");
			}
			if (VerseField)
			{
				includesToAdd.Add("VerseField.h");
			}
			if (VersePointer)
			{
				includesToAdd.Add("VersePointer.h");
			}
			if (VerseTaskHeader)
			{
				includesToAdd.Add("VerseTask.h");
			}
			if (VerseCoroutine)
			{
				includesToAdd.Add("VerseVM/VVMCoroutine.h");
			}
			return includesToAdd;
		}

		/// <summary>
		/// Add all the required includes normally needed by the generated header cpp file.
		/// </summary>
		/// <param name="typeInfo">Collection of type information.  Used to access collected header data.</param>
		/// <param name="headerFile">Header being code generated</param>
		/// <param name="includesToAdd">Collection of files to include</param>
		internal List<string> AddCppFileIncludes(UhtTypeInfo typeInfo, UhtHeaderFile headerFile, List<string> includesToAdd)
		{
			if (FastArray)
			{
				includesToAdd.Add("Net/Serialization/FastArraySerializerImplementation.h");
			}
			if (CoreNet)
			{
				includesToAdd.Add("UObject/CoreNet.h");
			}
			if (VerseCodeGen)
			{
				includesToAdd.Add("VerseVM/VVMVerseNativeTypeDesc.h");
				includesToAdd.Add("VerseVM/VVMUECodeGen.h");
				includesToAdd.Add("VerseInteropUtils.h");
			}
			if (HasVerseScriptStruct)
			{
				includesToAdd.Add("VerseVM/VVMVerseStruct.h");
			}
			if (HasVerseClass)
			{
				includesToAdd.Add("VerseVM/VVMVerseClass.h");
				includesToAdd.Add("VerseVM/VVMVerseFunction.h");
			}
			if (HasVerseEnum)
			{
				includesToAdd.Add("VerseVM/VVMVerseEnum.h");
			}
			if (HasVerseFunction)
			{
				includesToAdd.Add("VerseVM/VVMNativeConverter.h");
				includesToAdd.Add("VerseVM/VVMNativeType.h");
			}
			if (VerseClassProperty)
			{
				includesToAdd.Add("UObject/VerseClassProperty.h");
			}
			if (VerseStringProperty)
			{
				includesToAdd.Add("UObject/VerseStringProperty.h");
			}
			if (VerseValueProperty)
			{
				includesToAdd.Add("VerseVM/VBPVMDynamicProperty.h");  // Only needed when WITH_VERSE_BPVM
				includesToAdd.Add("UObject/VerseValueProperty.h");
				includesToAdd.Add("VerseValue.h");
			}
			if (VerseTaskCpp)
			{
				includesToAdd.Add("VerseTask.h");
			}
			if (VerseFunctionProperty)
			{
				includesToAdd.Add("VerseVM/LegacyFunctionProperty.h");
			}
			if (PartialCount > 0)
			{
				includesToAdd.Add("UObject/UObjectPartials.h");
			}
			if (PartialPreSave)
			{
				includesToAdd.Add("UObject/ObjectSaveContext.h");
			}
			if (PartialGetAssetRegistryTags)
			{
				includesToAdd.Add("UObject/AssetRegistryTagsContext.h");
			}
			if (RigVM)
			{
				includesToAdd.Add("RigVMCore/RigVMFunction.h");
				includesToAdd.Add("RigVMCore/RigVMRegistry.h");
			}
			if (ArchiveSerializer)
			{
				includesToAdd.Add("Serialization/ArchiveUObjectFromStructuredArchive.h");
			}
			if (StructuredArchiveSerializer)
			{
				includesToAdd.Add("Serialization/StructuredArchive.h");
			}
			foreach (UhtHeaderFile referencedHeader in ReferencedHeaders)
			{
				if (referencedHeader != headerFile && !referencedHeader.IsNoExportTypes)
				{
					includesToAdd.Add(typeInfo.Headers[referencedHeader.HeaderFileTypeIndex].IncludePath);
				}
			}
			return includesToAdd;
		}
	}

	internal static class UhtHeadersExtensions
	{
		extension (StringBuilder builder)
		{
			/// <summary>
			/// Append the list of includes to the builder
			/// </summary>
			/// <param name="includes">List of includes in add</param>
			/// <param name="excludeInclude">If specified, exclude this include.  This is used in header files to avoid including ourselves.  (i.e. VerseTask.h)</param>
			/// <returns>Builder</returns>
			public StringBuilder AppendIncludes(IEnumerable<string> includes, string? excludeInclude)
			{
				// Order the list
				List<string> copy = [.. includes];
				copy.Sort(StringComparerUE.OrdinalIgnoreCase);

				string? lastInclude = null;
				foreach (string include in copy)
				{
					// Check for duplicate
					if (lastInclude != null && lastInclude.Equals(include, StringComparison.OrdinalIgnoreCase))
					{
						continue;
					}
					lastInclude = include;

					// Don't include myself
					if (excludeInclude == null || !include.Equals(excludeInclude, StringComparison.OrdinalIgnoreCase))
					{
						builder.AppendInclude(include);
					}
				}
				return builder;
			}

			/// <summary>
			/// Append the include statement for the given include
			/// </summary>
			/// <param name="include">Include to be included</param>
			/// <returns>Builder</returns>
			public StringBuilder AppendInclude(string include)
			{
				return builder.Append($"#include \"{include}\"\r\n");
			}
		}
	}
}
