// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using EpicGames.Core;
using EpicGames.UHT.Tokenizer;
using EpicGames.UHT.Types;
using EpicGames.UHT.Utils;

namespace EpicGames.UHT.Exporters.CodeGen;

static class UhtCodeGeneratorFunction
{
	extension (StringBuilder builder)
	{
		#region Function C++ definition
		public StringBuilder AppendFunction(UhtObjectLinker linker, UhtFunction functionObj, ReadOnlyMemory<UhtDefineScopeNext<UhtFunction>> nexts, bool isNoExport, bool isVerseNativeCallable)
		{
			UhtSession session = functionObj.Session;
			bool paramsInStatic = isNoExport || !functionObj.IsCallbackFunction;
			bool isNet = functionObj.FunctionFlags.HasAnyFlags(EFunctionFlags.NetRequest | EFunctionFlags.NetResponse);

			UhtFullyQualifiedSourceName fullyQualifiedOuterName = functionObj.Outer switch
			{
				UhtClass classObj => classObj.SelfOrNativeInterface.FullyQualifiedSourceName,
				UhtPartial partialObj => partialObj.FullyQualifiedSourceName,
				_ => new(null),
			};

			using UhtStaticsEmitter statics = new(builder, functionObj);

			string strippedFunctionName = functionObj.StrippedFunctionName;

			// Everything from this point on will be part of the definition hash
			int hashCodeBlockStart = builder.Length;

			// Collect the properties
			using UhtDefineScopeAutoNexts<UhtProperty> propertyNexts = new(session, functionObj.Properties);
			UhtUsedDefineScopes<UhtProperty> properties = new(functionObj.Properties);
			UhtPropertyMemberContext context = new(linker, functionObj, "", functionObj.Outer!.GetEventStructParametersName(strippedFunctionName).ToString(), propertyNexts.Nexts);

			// Statics declaration
			{
				builder.Append("struct UHT_STATICS\r\n");
				builder.Append("{\r\n");

				if (paramsInStatic)
				{
					builder.AppendMirrorsForNoExportStructs(functionObj, 1, false);
					builder.AppendEventParameter(functionObj, strippedFunctionName, UhtPropertyTextType.EventParameterFunctionMember, false, 1, "\r\n");
				}

				builder.AppendConditionalMetaData(functionObj, UhtNames.TypeId, context, properties, 1);

				builder.AppendPropertiesDecl(context, properties, propertyNexts.Nexts, 1);

				builder.AppendConstInitBlock(session, () =>
				{
					if (functionObj.FunctionFlags.HasExactFlags(EFunctionFlags.Native | EFunctionFlags.NetRequest, EFunctionFlags.Native)
						&& functionObj.FunctionExportFlags.HasAllFlags(UhtFunctionExportFlags.CustomThunk))
					{
						// Add an accessor for the probably-private static member function ptr in the static struct which can be declared as a friend
						builder.Append($"\tconsteval static FNativeFuncPtr GetCustomThunk_{functionObj.SourceName}()\r\n")
							.Append("\t{\r\n")
							.Append($"\t\treturn &{(functionObj.Outer as UhtClass)!.SelfOrNativeInterface.FullyQualifiedSourceName}::exec{functionObj.SourceName};\r\n")
							.Append("\t}\r\n");
					}
				});

				builder.AppendParamsBlock(session, () => 
				{
					builder.Append($"\tstatic const UECodeGen_Private::{functionObj.ParamsType} FuncParams;\r\n");
				});

				builder.Append("};\r\n");
			}

			// Statics definition
			{
				builder.AppendPropertiesDefs(context, properties, propertyNexts.Nexts, 0);

				string functionEngineName = isVerseNativeCallable ? functionObj.GetEncodedVerseDecoratedName() : functionObj.EngineName;

				string? sizeOfStatic = null;
				string? dataSizeOfStatic = null;
				string? alignOfStatic = null;
				if (functionObj.Children.Count > 0)
				{
					UhtFunction tempFunction = functionObj;
					while (tempFunction.SuperFunction != null)
					{
						tempFunction = tempFunction.SuperFunction;
					}

					string eventStructName = tempFunction.Outer!.GetEventStructParametersName(tempFunction.StrippedFunctionName).ToString();
					UhtCppIdentifier identifier = paramsInStatic ? new UhtCppIdentifier(eventStructName).MakeStatics() : new UhtCppIdentifier(eventStructName);
					dataSizeOfStatic = $"DataSizeOf<{identifier}>()";
					sizeOfStatic = $"sizeof({identifier})";
					alignOfStatic = $"alignof({identifier})";
				}

				builder.AppendConstInitBlock(session, () =>
				{
					builder.Append($"UE_CONSTINIT_UOBJECT_DECL TNoDestroy<U{functionObj.EngineClassName}> {functionObj.ConstInitSingletonName}{{NoDestroyConstEval,\r\n")
						.AppendConstInitObjectParams(functionObj, linker, 1);
					builder.Append("\tUE::CodeGen::ConstInit::FUFieldParams{ \r\n")
						//.AppendScopeLink(function.NextFunction, 2, ".Next = ", ",\r\n")
						.AppendScopeLink(linker, nexts.Span, 2, ".Next = ", ",\r\n")
						.Append("\t},\r\n");
					builder.Append("\tUE::CodeGen::ConstInit::FStructParams{\r\n")
						.AppendLine($"\t\t.Super = {linker.ConstInitSingletonRef(functionObj.SuperFunction)}, ")
						.Append("\t\t.ChildProperties = UHT_STATICS::GetFirstProperty(),\r\n")
						.Append(dataSizeOfStatic is null ? null : $"\t\t.PropertiesSize = {dataSizeOfStatic},\r\n")
						.Append(alignOfStatic is null ? null : $"\t\t.MinAlignment = {alignOfStatic},\r\n")
						.Append("\t\tIF_WITH_METADATA(.MetaData = ").AppendMetaDataArrayView(functionObj.MetaData, UhtNames.StaticsTypeId, 0, ",)\r\n")
						.Append("\t},\r\n");
					builder.Append("\tUE::CodeGen::ConstInit::FFunctionParams{\r\n")
						.Append((functionObj.FunctionFlags & EFunctionFlags.Native, functionObj.FunctionFlags & EFunctionFlags.NetRequest, functionObj.FunctionExportFlags & UhtFunctionExportFlags.CustomThunk) switch
						{
							// Native non-service with custom thunk
							(EFunctionFlags.Native, EFunctionFlags.None, UhtFunctionExportFlags.CustomThunk)
								=> $"\t\t.NativeFunction = UHT_STATICS::GetCustomThunk_{functionObj.SourceName}(),\r\n",
							// Native without custom thunk
							(EFunctionFlags.Native, EFunctionFlags.None, _)
								=> $"\t\t.NativeFunction = &{fullyQualifiedOuterName}::exec{functionObj.SourceName},\r\n",
							// Non-native function 
							// Can't use cross-dll assignment in modular builds here 
							(EFunctionFlags.None, _, _) => "\t\t.NativeFunction = UE_IF(IS_MONOLITHIC, &UObject::ProcessInternal, nullptr),\r\n",
							// No thunk for whatever reason - e.g. net service function
							_ => $"",
						})
						.Append($"\t\t.FunctionFlags = (EFunctionFlags)0x{(uint)functionObj.FunctionFlags:X8}, \r\n")
						.Append(isNet ? $"\t\t.RPCId = {functionObj.RPCId}, \r\n" : null)
						.Append(isNet ? $"\t\t.RPCResponseId = {functionObj.RPCResponseId}, \r\n" : null)
						.Append("\t},\r\n");
					switch (functionObj.FunctionType)
					{
						case UhtFunctionType.Function:
							if (functionObj.IsVerseField)
							{
								string verseScopeAndName = functionObj.VerseDecoratedName;
								string encodedVerseScopeAndName = verseScopeAndName.EncodeVerseName();
								builder
									.Append("\tUE::CodeGen::ConstInit::FVerseFunctionParams{\r\n")
									.Append($"\t\t.AlternateNameUTF8 = IF_WITH_VERSE_VM(UTF8TEXT({verseScopeAndName.Utf8Literal}), UTF8TEXT({encodedVerseScopeAndName.Utf8Literal}) ), \r\n")
									.Append("\t},\r\n");
							}
							break;

						case UhtFunctionType.Delegate:
							break;

						case UhtFunctionType.SparseDelegate:
							builder
								.Append("\tUE::CodeGen::ConstInit::FSparseDelegateParams{\r\n")
								.Append($"\t\tUTF8TEXT({functionObj.SparseOwningClassName!.Utf8Literal}), \r\n")
								.Append($"\t\tUTF8TEXT({functionObj.SparseDelegateName!.Utf8Literal}), \r\n")
								.Append("\t},\r\n");
							break;

					}
					builder.Append(" };\r\n");
				});

				builder.AppendParamsBlock(session, () =>
				{
					builder.Append($"const UECodeGen_Private::{functionObj.ParamsType} ")
						.Append("UHT_STATICS::FuncParams = { { ")
						.Append($"(FTypeConstructFunc*){GetFunctionOuterFunc(functionObj)}, ")
						.Append($"{functionObj.SuperFunction!.RegisteredSingletonName}, ")
						.Append($"{functionEngineName.Utf8Literal}, ")
						.AppendArrayPtrLine(properties, UhtNames.StaticsPropPointersId, 0, ", ")
						.AppendArrayCountLine(properties, UhtNames.StaticsPropPointersId, 0, ", ")
						.Append(dataSizeOfStatic ?? "0").Append(", ")
						.Append($"{functionObj.ObjectFlags}, ")
						.Append($"(EFunctionFlags)0x{(uint)functionObj.FunctionFlags:X8}, ")
						.Append(isNet ? functionObj.RPCId : 0).Append(", ")
						.Append(isNet ? functionObj.RPCResponseId : 0).Append(", ")
						.AppendMetaDataParams(functionObj, UhtNames.StaticsTypeId)
						.Append("}, ");

					switch (functionObj.FunctionType)
					{
						case UhtFunctionType.Function:
							if (functionObj.IsVerseField)
							{
								string verseScopeAndName = functionObj.VerseDecoratedName;
								string encodedVerseScopeAndName = verseScopeAndName.EncodeVerseName();
								builder.Append($"IF_WITH_VERSE_VM({verseScopeAndName.Utf8Literal}, {encodedVerseScopeAndName.Utf8Literal}), ");
							}
							break;

						case UhtFunctionType.Delegate:
							break;

						case UhtFunctionType.SparseDelegate:
							builder.Append($"{functionObj.SparseOwningClassName!.Utf8Literal}, {functionObj.SparseDelegateName!.Utf8Literal}, ");
							break;
					}

					builder.Append(" };\r\n");
				});

				if (sizeOfStatic is not null)
				{
					builder.Append($"static_assert({sizeOfStatic} < MAX_uint16);\r\n");
				}
			}

			// Registration function
			builder.AppendParamsBlock(session, () =>
			{
				builder.Append($"UFunction* {functionObj.RegisteredSingletonName}(ETypeConstructPhase Phase)\r\n");
				builder.Append("{\r\n");
				builder.Append("\tstatic UFunction* ReturnFunction = nullptr;\r\n");
				builder.Append("\tif (!ReturnFunction)\r\n");
				builder.Append("\t{\r\n");
				builder.Append($"\t\t{functionObj.ConstructorName}(&ReturnFunction, UHT_STATICS::FuncParams);\r\n");
				builder.Append("\t}\r\n");
				builder.Append("\treturn ReturnFunction;\r\n");
				builder.Append("}\r\n");
			});

			using (UhtRentedPoolBuffer<char> borrowBuffer = builder.RentPoolBuffer(hashCodeBlockStart, builder.Length - hashCodeBlockStart))
			{
				linker.TypeInfo.Objects[functionObj.ObjectTypeIndex].Hash = IoHash.Compute<char>(borrowBuffer.Buffer.Memory.Span);
			}
			return builder;
		}

		private static UhtRegisteredSingletonName GetFunctionOuterFunc(UhtFunction function)
		{
			UhtObject? ownerObject = function.OuterOwnerObject;
			return ownerObject != null ? ownerObject.RegisteredSingletonName : new();
		}
		#endregion

		#region Class specific function C++ definition
		public void AddForwardDeclarations(UhtClass classObj, UhtFunction function, List<(string?, string)> forwards)
		{
			// We only care about forwards for autogenerated verse modules
			if (classObj.ClassType != UhtClassType.VModule || !classObj.IsAutoGenerated)
			{
				return;
			}

			bool isNotDelegate = !function.FunctionFlags.HasAnyFlags(EFunctionFlags.Delegate);
			bool isRpc = function.IsRpcFunction && function.ShouldExportFunction;
			bool isVerseNativeCallable = function.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseNativeCallable);
			bool isVerseCallable = function.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseCallable);

			bool addedVerseCallable = false;
			if (!function.FunctionFlags.HasAnyFlags(EFunctionFlags.Delegate))
			{
				if (isVerseNativeCallable)
				{
					UhtCppIdentifier implementationName = classObj.GetFunctionImplementationName(function, false);
					builder.FormatForwardDeclaration(implementationName, forwards, x => builder.AppendVerseNativeCallableStubSignature(function, x));
					builder.FormatForwardDeclaration(implementationName, forwards, x => builder.AppendVerseNativeCallableSignature(classObj, function, x, false));
				}
				if (isVerseCallable)
				{
					addedVerseCallable = true;
					builder.FormatForwardDeclaration(classObj.GetFunctionInvocationName(function), forwards, x => builder.AppendFunctionExtern(classObj, function, x));
				}

				// Like VNI, a function that is both <native> and <native_callable> also has the native_callable wrapper
				if (function.VerseNativeCallableWrapper is UhtFunction wrapper)
				{
					builder.FormatForwardDeclaration(classObj.GetFunctionImplementationName(wrapper, false), forwards, x => builder.AppendVerseNativeCallableSignature(classObj, wrapper, x, false));
				}
			}
			if (isRpc)
			{
				if (function.Outer is not UhtPartial)
				{
					if (!addedVerseCallable)
					{
						builder.FormatForwardDeclaration(classObj.GetFunctionInvocationName(function), forwards, x => builder.AppendFunctionExtern(classObj, function, x));
					}
				}
			}
		}

		private void FormatForwardDeclaration(UhtCppIdentifier identifier, List<(string?, string)> forwards, Action<UhtCppIdentifier> formatter)
		{
			builder.Clear();
			formatter(new(identifier.Prefix, identifier.Name, identifier.Suffix));
			forwards.Add((identifier.Namespace, builder.ToString()));
		}

		public StringBuilder AppendClassFunction(UhtObjectLinker linker, UhtClass classObj, UhtFunction function, ReadOnlyMemory<UhtDefineScopeNext<UhtFunction>> nexts)
		{
			bool isNotDelegate = !function.FunctionFlags.HasAnyFlags(EFunctionFlags.Delegate);
			bool isRpc = function.IsRpcFunction && function.ShouldExportFunction;
			bool isCallback = function.IsCallbackFunction;
			bool isVerseNativeCallable = function.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseNativeCallable);
			bool isVerseCallable = function.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseCallable);

			if (isNotDelegate || isRpc || isCallback)
			{
				using UhtCodeBlockComment blockComment = new(builder, classObj, function);
				using UhtPreprocessorConditionalBlock blockEmitter = new(builder, function.DefineScope);
				if (isCallback)
				{
					builder.AppendEventParameter(function, function.StrippedFunctionName, UhtPropertyTextType.EventParameterMember, true, 0, "\r\n");
					builder.AppendClassFunctionCallback(classObj, function);
					if (classObj.ClassFlags.HasAnyFlags(EClassFlags.Interface))
					{
						AppendInterfaceCallFunction(builder, classObj, function);
					}
				}
				if (isNotDelegate)
				{
					builder.AppendFunction(linker, function, nexts, classObj.ClassExportFlags.HasAnyFlags(UhtClassExportFlags.NoExport), false);
					if (isVerseNativeCallable)
					{
						UhtCppIdentifier implementationName = classObj.GetFunctionImplementationName(function, false);
						builder.AppendVerseNativeCallableFunctionStub(function, implementationName);
						builder.AppendVerseNativeCallableFunction(classObj, function, implementationName);
						if (classObj.ClassFlags.HasAnyFlags(EClassFlags.Interface))
						{
							builder.AppendVerseNativeCallableFunction(classObj, function, classObj.GetFunctionImplementationName(function, true));
						}
					}
					if (isVerseCallable)
					{
						builder.AppendVerseCallableFunction(classObj, function, classObj.GetFunctionInvocationName(function));
					}

					// Like VNI, a function that is both <native> and <native_callable> also has the native_callable wrapper.  The
					// C++ function is the native implementation, so there is no stub.
					if (function.VerseNativeCallableWrapper is UhtFunction wrapper)
					{
						builder.AppendVerseNativeCallableFunction(classObj, wrapper, classObj.GetFunctionImplementationName(wrapper, false));
						if (classObj.ClassFlags.HasAnyFlags(EClassFlags.Interface))
						{
							builder.AppendVerseNativeCallableFunction(classObj, wrapper, classObj.GetFunctionImplementationName(wrapper, true));
						}
					}
				}
				if (isRpc)
				{
					if (function.Outer is UhtPartial partial)
					{
						builder.Append($"DEFINE_FUNCTION({partial.SourceName}::{function.UnMarshalAndCallName})\r\n");
						builder.Append("{\r\n");
						builder.AppendFunctionThunk(classObj, function, classObj.GetFunctionInvocationName(function));
						builder.Append("}\r\n");
					}
					else
					{
						builder.Append($"DEFINE_FUNCTION({classObj.SelfOrNativeInterface.FullyQualifiedSourceName}::{function.UnMarshalAndCallName})\r\n");
						builder.Append("{\r\n");
						builder.AppendFunctionThunk(classObj, function, classObj.GetFunctionInvocationName(function));
						builder.Append("}\r\n");
					}
				}
			}
			return builder;
		}

		private StringBuilder AppendClassFunctionCallback(UhtClass classObj, UhtFunction function)
		{
			// Net response functions don't go into the VM
			if (classObj.ClassExportFlags.HasAnyFlags(UhtClassExportFlags.NoExport) || function.FunctionFlags.HasAnyFlags(EFunctionFlags.NetResponse))
			{
				return builder;

			}

			bool isInterfaceClass = classObj.ClassFlags.HasAnyFlags(EClassFlags.Interface);
			using UhtPreprocessorConditionalBlock blockEmitter = new(builder, function.DefineScope);

			// Events declared in a partial are members of the partial, so the wrapper is defined on the partial and calls ProcessEvent on the owner
			UhtPartial? partial = function.Outer as UhtPartial;
			string thisTypeName = partial != null ? $"{partial.Namespace.FullSourceName}{partial.SourceName}" : classObj.SourceName;

			if (!isInterfaceClass)
			{
				// Do not make this a static const.  It causes issues with live coding
				builder.Append("static FName NAME_").Append(partial != null ? partial.SourceName : classObj.SourceName).Append('_').Append(function.EngineName).Append(" = FName(TEXT(\"").Append(function.EngineName).Append("\"));\r\n");
			}

			builder.AppendNativeFunctionHeader(function, UhtPropertyTextType.EventFunctionArgOrRetVal, false, null, null, UhtFunctionExportFlags.None, 0, "\r\n");

			if (isInterfaceClass)
			{
				builder.Append("{\r\n");

				// assert if this is ever called directly
				builder.Append($"\tcheck(0 && \"Do not directly call Event functions in Interfaces. Call Execute_{function.EngineName} instead.\");\r\n");

				// satisfy compiler if it's expecting a return value
				if (function.ReturnProperty != null)
				{
					builder.Append($"\t{classObj.GetEventStructParametersName(function.EngineName)} Parms;\r\n");
					builder.Append("\treturn Parms.ReturnValue;\r\n");
				}
				builder.Append("}\r\n");
			}
			else
			{
				bool isBlueprintEvent = function.FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintEvent);
				bool isNetEvent = function.FunctionFlags.HasAnyFlags(EFunctionFlags.Net);
				bool isNetRemoteEvent = isNetEvent && !function.FunctionFlags.HasAnyFlags(EFunctionFlags.NetClient | EFunctionFlags.NetServer | EFunctionFlags.NetMulticast);
				bool isCallInEditor = function.MetaData.ContainsKey(UhtNames.CallInEditor);
				bool isEditorFunction = function.FunctionFlags.HasAnyFlags(EFunctionFlags.EditorOnly);
				bool hasValidCppImpl = (function.StrippedFunctionName != function.CppImplName);

				// This is a small optimization that we can do for BlueprintNativeEvents.
				// If there is a native "_Implementation" of the current function, then we can do a small
				// optimization where we only call "ProcessEvent" if there is actually a BP script override
				// of the native implementation. This saves us the cost of unnecessarily copying the function
				// params to the BPVM if we don't have to. We can only do this optimization
				// if the implementation function name is not the same as the actual C++ function name, as that
				// would just call the function recursively. We cannot do this optimization for networked events
				// because ProcessEvent does some important replication behavior which we do not want to lose.
				bool doNativeImplOptimization =
					isBlueprintEvent &&
					!isNetEvent &&
					!isCallInEditor &&
					!isEditorFunction &&
					hasValidCppImpl;

				if (!doNativeImplOptimization)
				{
					builder.AppendEventFunctionPrologue(function, function.EngineName, 0, "\r\n", false);
					builder.AppendFindUFunction(classObj, function, 1, "\r\n");
				}
				else
				{
					builder.Append("{\r\n");
					builder.AppendFindUFunction(classObj, function, 1, "\r\n");
					builder.Append("\tif (!Func->GetOwnerClass()->HasAnyClassFlags(CLASS_Native))\r\n");
					builder.Append("\t{\r\n");
					builder.AppendEventFunctionPrologue(function, function.EngineName, /*tabs*/ 1, "\r\n", /*addEventParameterStruct=*/false,/*addEventParameterStruct*/ false);
				}

				// For remote net functions add them to our tracking stack
				if (isNetRemoteEvent)
				{
					builder.Append("\tUE::Net::Private::FScopedRemoteRPCMode CallingRemoteRPC(Func, UE::Net::Private::ERemoteFunctionMode::Sending);\r\n");
				}

				// Cast away const just in case, because ProcessEvent isn't const
				builder.Append('\t');
				if (partial != null)
				{
					builder.Append("\tPartialOwner->");
				}
				else if (function.FunctionFlags.HasAnyFlags(EFunctionFlags.Const))
				{
					builder.Append($"\tconst_cast<{classObj.SourceName}*>(this)->");
				}

				builder.Append($"ProcessEvent(Func,{(function.Children.Count > 0 ? "&Parms" : "NULL")});\r\n");

				// Call into the native implementation of the function if there is one
				// We don't want to do this all the time, like for BlueprintInternalUseOnly functions
				// which will not have a "_Implementation" appended to their name
				if (doNativeImplOptimization)
				{
					builder.AppendEventFunctionEpilogue(function, /*tabs*/ 1, "\r\n", /*bAddFunctionScopeBracket=*/true);
					builder.Append("\telse\r\n");
					builder.Append("\t{\r\n");
					builder.Append($"\t\t{(function.HasReturnProperty ? "return " : "")}");

					// Cast away const just in case, because ProcessEvent isn't const
					if (function.FunctionFlags.HasAnyFlags(EFunctionFlags.Const))
					{
						builder.Append($"const_cast<{thisTypeName}*>(this)->");
					}

					// Begin the native function call...
					builder.Append($"{function.CppImplName}(");

					// For every param in this function call, pass it to our native C++ function
					UhtFirstAppend firstAppend = new(builder);
					foreach (UhtProperty property in function.ParameterProperties.Span)
					{
						firstAppend.AppendNotFirst(", ");
						builder.Append(property.SourceName);
					}

					// ...close the function call
					builder
						.Append(");\r\n\t}\r\n}\r\n");
				}
				else
				{
					builder.AppendEventFunctionEpilogue(function, /*tabs*/ 0, "\r\n", /*bAddFunctionScopeBracket=*/true);
				}
			}

			return builder;
		}

		private StringBuilder AppendInterfaceCallFunction(UhtClass classObj, UhtFunction function)
		{
			builder.Append("static FName NAME_").Append(function.Outer?.SourceName).Append($"_{function.SourceName} = FName(TEXT(\"{function.EngineName}\"));\r\n");
			string extraParameter = function.FunctionFlags.HasAnyFlags(EFunctionFlags.Const) ? "const UObject* O" : "UObject* O";
			builder.AppendNativeFunctionHeader(function, UhtPropertyTextType.InterfaceFunctionArgOrRetVal, false, null, extraParameter, UhtFunctionExportFlags.None, 0, "\r\n");
			builder.Append("{\r\n");
			builder.Append("\tcheck(O != NULL);\r\n");
			builder.Append($"\tcheck(O->GetClass()->ImplementsInterface({classObj.SourceName}::StaticClass()));\r\n");
			if (function.Children.Count > 0)
			{
				builder.Append($"\t{classObj.GetEventStructParametersName(function.StrippedFunctionName)} Parms;\r\n");
			}
			builder.Append("\tUFunction* const Func = O->FindFunction(NAME_").Append(function.Outer?.SourceName).Append($"_{function.SourceName});\r\n");
			builder.Append("\tif (Func)\r\n");
			builder.Append("\t{\r\n");
			foreach (UhtProperty property in function.ParameterProperties.Span)
			{
				builder.Append($"\t\tParms.{property.SourceName}=std::move({property.SourceName});\r\n");
			}
			builder
				.Append("\t\t")
				.Append(function.FunctionFlags.HasAnyFlags(EFunctionFlags.Const) ? "const_cast<UObject*>(O)" : "O")
				.Append("->ProcessEvent(Func, ")
				.Append(function.Children.Count > 0 ? "&Parms" : "NULL")
				.Append(");\r\n");
			foreach (UhtProperty property in function.ParameterProperties.Span)
			{
				if (property.PropertyFlags.HasExactFlags(EPropertyFlags.OutParm | EPropertyFlags.ConstParm, EPropertyFlags.OutParm))
				{
					builder.Append($"\t\t{property.SourceName}=std::move(Parms.{property.SourceName});\r\n");
				}
			}
			builder.Append("\t}\r\n");

			// else clause to call back into native if it's a BlueprintNativeEvent
			if (function.FunctionFlags.HasAnyFlags(EFunctionFlags.Native))
			{
				builder
					.Append("\telse if (auto I = (")
					.Append(function.FunctionFlags.HasAnyFlags(EFunctionFlags.Const) ? "const " : "")
					.Append($"{classObj.NativeInterfaceClass.SourceName}*)(O->GetNativeInterfaceAddress({classObj.SourceName}::StaticClass())))\r\n");
				builder.Append("\t{\r\n");
				builder.Append("\t\t");
				if (function.HasReturnProperty)
				{
					builder.Append("Parms.ReturnValue = ");
				}
				builder.Append($"I->{function.SourceName}_Implementation(");

				UhtFirstAppend firstAppend = new(builder);
				foreach (UhtProperty property in function.ParameterProperties.Span)
				{
					firstAppend.AppendNotFirst(",");
					builder.Append(property.SourceName);
				}
				builder.Append(");\r\n");
				builder.Append("\t}\r\n");
			}

			if (function.HasReturnProperty)
			{
				builder.Append("\treturn Parms.ReturnValue;\r\n");
			}
			builder.Append("}\r\n");
			return builder;
		}

		private StringBuilder AppendFunctionThunk(UhtClass classObj, UhtFunction function, UhtCppIdentifier invocationName)
		{

			// TEMPORARY: Verse suspends methods can't be called but must exist.  So generate an error
			if (function.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends))
			{
				builder.Append("\tcheckf(false, TEXT(\"Verse coroutines can not be invoked from their UFunction\"));\r\n");
				return builder;
			}

			// TEMPORARY: If the function contains a TVerseFunction, then we can't emit a thunk ATM
			if (function.Children.Any(x => x is UhtVerseFunctionProperty))
			{
				builder.Append("\tcheckf(false, TEXT(\"TVerseFunctions are not currently supported in UE generated thunks\"));\r\n");
				return builder;
			}

			// Export the GET macro for the parameters
			foreach (UhtProperty property in function.ParameterProperties.Span)
			{
				builder.Append('\t').AppendFunctionThunkParameterGet(property).Append(";\r\n");
			}

			builder.Append("\tP_FINISH;\r\n");
			builder.Append("\tP_NATIVE_BEGIN;\r\n");

			// Functions in partials are called through GetPartial<>() on the owner. The owner type is named directly rather than through a
			// ThisClass typedef, since a partial implementing an interface inherits the interface's ThisClass member
			bool isAutoGeneratedVerseFunction = function.IsAutoGenerated && classObj.IsAutoGenerated && classObj.ClassType == UhtClassType.VModule;
			bool isStatic = function.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.CppStatic);
			string thisObject = "";
			if (!isAutoGeneratedVerseFunction && !isStatic)
			{
				thisObject = function.Outer is UhtPartial partial
					? $"P_THIS_CAST({classObj.Namespace.FullSourceName}{classObj.SourceName})->GetPartial<{partial.SourceName}>()."
					: "P_THIS->";
			}

			// Call the validate function if there is one
			if (!isStatic && function.FunctionFlags.HasAnyFlags(EFunctionFlags.NetValidate))
			{
				builder.Append("\tif (!").Append(thisObject).Append(function.CppValidationImplName).Append('(').AppendFunctionThunkParameterNames(function).Append("))\r\n");
				builder.Append("\t{\r\n");
				builder.Append($"\t\tRPC_ValidateFailed(TEXT(\"{function.CppValidationImplName}\"));\r\n");
				builder.Append("\t\treturn;\r\n");   // If we got here, the validation function check failed
				builder.Append("\t}\r\n");
			}

			// Write out the return value
			builder.Append('\t');
			UhtProperty? returnProperty = function.ReturnProperty;
			if (returnProperty != null)
			{
				builder.Append($"*({returnProperty.TypeText.FunctionThunkRetVal}*)Z_Param__Result=");
			}

			// Export the call to the C++ version
			builder.Append($"{thisObject}{invocationName}(").AppendFunctionThunkParameterNames(function).Append(");\r\n");
			builder.Append("\tP_NATIVE_END;\r\n");
			return builder;
		}
		#endregion

		/// <summary>
		/// Find the UFUNCTION associated with this event so that we can check if there is a BP implementation of it
		/// </summary>
		/// <param name="classObj"></param>
		/// <param name="functionObj"></param>
		/// <param name="tabs"></param>
		/// <param name="endl"></param>
		/// <returns></returns>
		private StringBuilder AppendFindUFunction(UhtClass classObj, UhtFunction functionObj, int tabs, string endl = "\r\n")
		{
			if (functionObj.Outer is UhtPartial partial)
			{
				// The owner's UObject is at the start of the owner, so it can be found without the owner type being complete
				builder.Append($"{tabs.Tabs}UObject* PartialOwner = reinterpret_cast<UObject*>(const_cast<uint8*>((const uint8*)this - PartialOffset));{endl}");
				return builder.Append($"{tabs.Tabs}UFunction* Func = PartialOwner->FindFunctionChecked(NAME_{partial.SourceName}_{functionObj.EngineName});{endl}");
			}
			return builder.Append($"{tabs.Tabs}UFunction* Func = FindFunctionChecked(NAME_{classObj.SourceName}_{functionObj.EngineName});{endl}");
		}

		public StringBuilder AppendAutoGeneratedBlueprintFunctionDeclaration(UhtClass classObj, UhtFunction functionObj)
		{
			if (functionObj.IsVerseField || functionObj.CppImplName == functionObj.SourceName)
			{
				return builder;
			}
			if (!functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ValidationImplFound))
			{
				builder.AppendNetValidateDeclaration(classObj, functionObj);
			}
			if (!functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ImplFound))
			{
				builder.AppendNativeFunctionHeader(functionObj, UhtPropertyTextType.ClassFunctionArgOrRetVal, true, null, null, UhtFunctionExportFlags.None, 1, "; \\\r\n");
			}
			return builder;
		}

		public StringBuilder AppendAutoGeneratedBlueprintFunctionDeclarationOnlyNotDeclared(UhtClass classObj, UhtFunction functionObj)
		{
			// This is the same as above...?
			if (functionObj.IsVerseField || functionObj.CppImplName == functionObj.SourceName)
			{
				return builder;
			}
			if (!functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ValidationImplFound))
			{
				builder.AppendNetValidateDeclaration(classObj, functionObj);
			}
			if (!functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ImplFound))
			{
				builder.AppendNativeFunctionHeader(functionObj, UhtPropertyTextType.ClassFunctionArgOrRetVal, true, null, null, UhtFunctionExportFlags.None, 1, "; \\\r\n");
			}
			return builder;
		}

		private StringBuilder AppendNetValidateDeclaration(UhtClass classObj, UhtFunction functionObj)
		{
			if (!functionObj.FunctionFlags.HasAnyFlags(EFunctionFlags.NetValidate))
			{
				return builder;
			}

			builder.Append('\t');

			if (!classObj.ClassFlags.HasAnyFlags(EClassFlags.RequiredAPI) && functionObj.FunctionFlags.HasAnyFlags(EFunctionFlags.RequiredAPI))
			{
				builder.Append(functionObj.Module.Api);
			}

			if (!functionObj.FunctionFlags.HasAnyFlags(EFunctionFlags.Static) &&
				!functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.Final) &&
				!classObj.ClassExportFlags.HasAnyFlags(UhtClassExportFlags.Final))
			{
				builder.Append("virtual");
			}
			builder.Append($" bool {functionObj.CppValidationImplName}").AppendParameters(functionObj, UhtPropertyTextType.ClassFunctionArgOrRetVal, null, true).Append("; \\\r\n");
			return builder;
		}

		public StringBuilder AppendNativeFunctionHeader(UhtFunction functionObj, UhtPropertyTextType textType, bool isDeclaration,
			string? alternateFunctionName, string? extraParam, UhtFunctionExportFlags extraExportFlags, int tabs, string endl)
		{
			UhtClass? outerClass = functionObj.Outer as UhtClass;
			UhtFunctionExportFlags exportFlags = functionObj.FunctionExportFlags | extraExportFlags;
			bool isDelegate = functionObj.FunctionFlags.HasAnyFlags(EFunctionFlags.Delegate);
			bool isInterface = !isDelegate && (outerClass != null && outerClass.ClassFlags.HasAnyFlags(EClassFlags.Interface));
			bool isK2Override = functionObj.FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintEvent);

			builder.Append($"{tabs.Tabs}");

			if (isDeclaration)
			{
				// If the function was marked as 'RequiredAPI', then add the *_API macro prefix.  Note that if the class itself
				// was marked 'RequiredAPI', this is not needed as C++ will exports all methods automatically.
				if (textType != UhtPropertyTextType.EventFunctionArgOrRetVal &&
					!(outerClass != null && outerClass.ClassFlags.HasAnyFlags(EClassFlags.RequiredAPI)) &&
					exportFlags.HasAnyFlags(UhtFunctionExportFlags.RequiredAPI) && (!isInterface || textType == UhtPropertyTextType.InterfaceFunctionArgOrRetVal))
				{
					builder.Append(functionObj.Module.Api);
				}

				if (textType == UhtPropertyTextType.InterfaceFunctionArgOrRetVal)
				{
					builder.Append("static ");
				}
				else
				{
					bool isVirtual = false;
					if (outerClass != null && outerClass.ClassExportFlags.HasAnyFlags(UhtClassExportFlags.Final))
					{
						//
					}
					else if (isK2Override)
					{
						isVirtual = true;
					}
					// if the owning class is an interface class
					else if (isInterface)
					{
						isVirtual = true;
					}
					// this is not an event, the function is not a static function and the function is not marked final
					else if (textType != UhtPropertyTextType.EventFunctionArgOrRetVal &&
						!functionObj.FunctionFlags.HasAnyFlags(EFunctionFlags.Static) &&
						!exportFlags.HasAnyFlags(UhtFunctionExportFlags.Final))
					{
						isVirtual = true;
					}

					if (isVirtual)
					{
						builder.Append("virtual ");
					}
					else if (exportFlags.HasAnyFlags(UhtFunctionExportFlags.Inline))
					{
						builder.Append("inline ");
					}
				}
			}

			UhtProperty? returnProperty = functionObj.ReturnProperty;
			if (returnProperty != null)
			{
				if (returnProperty.PropertyFlags.HasAnyFlags(EPropertyFlags.ConstParm))
				{
					builder.Append("const ");
				}
				builder.Append($"{returnProperty.GetTypeText(textType)}");
			}
			else
			{
				builder.Append("void");
			}

			builder.Append(' ');
			if (!isDeclaration && outerClass != null)
			{
				builder.Append($"{outerClass.SelfOrNativeInterface.FullyQualifiedSourceName}::");
			}
			else if (!isDeclaration && functionObj.Outer is UhtPartial outerPartial)
			{
				builder.Append($"{outerPartial.FullyQualifiedSourceName}::");
			}

			if (alternateFunctionName != null)
			{
				builder.Append(alternateFunctionName);
			}
			else
			{
				switch (textType)
				{
					case UhtPropertyTextType.InterfaceFunctionArgOrRetVal:
						builder.Append($"Execute_{functionObj.SourceName}");
						break;
					case UhtPropertyTextType.EventFunctionArgOrRetVal:
						builder.Append(functionObj.MarshalAndCallName);
						break;
					case UhtPropertyTextType.ClassFunctionArgOrRetVal:
						builder.Append(functionObj.CppImplName);
						break;
					default:
						throw new UhtIceException("Unexpected type text");
				}
			}

			builder.AppendParameters(functionObj, textType, extraParam, false);

			if (textType != UhtPropertyTextType.InterfaceFunctionArgOrRetVal)
			{
				if (!isDelegate && functionObj.FunctionFlags.HasAnyFlags(EFunctionFlags.Const))
				{
					builder.Append(" const");
				}

				if (isInterface && isDeclaration)
				{
					// all methods in interface classes are pure virtuals
					if (isK2Override)
					{
						// For BlueprintNativeEvent methods we emit a stub implementation. This allows Blueprints that implement the interface class to be nativized.
						builder.Append(" {");
						if (returnProperty != null)
						{
							if (returnProperty is UhtByteProperty byteProperty && byteProperty.Enum != null)
							{
								builder.Append($" return TEnumAsByte<{byteProperty.Enum.CppType}>(").AppendNullConstructorArg(returnProperty, false).Append("); ");
							}
							else if (returnProperty is UhtEnumProperty enumProperty && enumProperty.Enum.CppForm != UhtEnumCppForm.EnumClass)
							{
								builder.Append($" return TEnumAsByte<{enumProperty.Enum.CppType}>(").AppendNullConstructorArg(returnProperty, false).Append("); ");
							}
							else
							{
								builder.Append(" return ").AppendNullConstructorArg(returnProperty, false).Append("; ");
							}
						}
						builder.Append('}');
					}
					else
					{
						builder.Append("=0");
					}
				}
			}
			builder.Append(endl);
			return builder;
		}

		private StringBuilder AppendParameters(UhtFunction functionObj, UhtPropertyTextType textType, string? extraParameter, bool skipParameterName)
		{
			UhtFirstAppend firstAppend = new(builder);
			builder.Append('(');

			if (extraParameter != null)
			{
				firstAppend.CheckFirst(); // recognize that we added a parameter already
				builder.Append(extraParameter);
			}

			foreach (UhtProperty property in functionObj.ParameterProperties.Span)
			{
				firstAppend.AppendNotFirst(", ");
				builder.Append($"{property.GetFullDecl(textType, skipParameterName)}");
			}

			builder.Append(')');
			return builder;
		}

		#region Event support
		public StringBuilder AppendEventFunctionPrologue(UhtFunction functionObj, string functionName, int tabs, string endl, bool addEventParameterStruct, bool addFunctionScopeBracket = true)
		{
			if (addFunctionScopeBracket)
			{
				builder.Append($"{tabs.Tabs}{{{endl}");
			}

			if (functionObj.Children.Count == 0)
			{
				return builder;
			}

			++tabs;

			if (addEventParameterStruct)
			{
				builder.AppendEventParameter(functionObj, functionName, UhtPropertyTextType.EventParameterMember, true, tabs, "\r\n");
			}

			builder.Append($"{tabs.Tabs}{functionObj.Outer!.GetEventStructParametersName(functionName)} Parms;{endl}");

			// Declare a parameter struct for this event/delegate and assign the struct members using the values passed into the event/delegate call.
			foreach (UhtProperty property in functionObj.ParameterProperties.Span)
			{
				if (property.IsStaticArray)
				{
					builder.Append($"{tabs.Tabs}FMemory::Memcpy(Parms.{property.SourceName},&{property.SourceName},sizeof(Parms.{property.SourceName}));{endl}");
				}
				else
				{
					builder.Append($"{tabs.Tabs}Parms.{property.SourceName}={property.SourceName}");
					if (property is UhtBoolProperty)
					{
						builder.Append(" ? true : false");
					}
					builder.Append($";{endl}");
				}
			}
			return builder;
		}

		public StringBuilder AppendEventFunctionEpilogue(UhtFunction functionObj, int tabs, string endl, bool addFunctionScopeBracket = true)
		{
			++tabs;

			// Out parm copying.
			foreach (UhtProperty property in functionObj.ParameterProperties.Span)
			{
				if (property.PropertyFlags.HasExactFlags(EPropertyFlags.ConstParm | EPropertyFlags.OutParm, EPropertyFlags.OutParm))
				{
					if (property.IsStaticArray)
					{
						builder.Append($"{tabs.Tabs}FMemory::Memcpy(&{property.SourceName},&Parms.{property.SourceName},sizeof({property.SourceName}));{endl}");
					}
					else
					{
						builder.Append($"{tabs.Tabs}{property.SourceName}=Parms.{property.SourceName};{endl}");
					}
				}
			}

			// Return value.
			UhtProperty? returnProperty = functionObj.ReturnProperty;
			if (returnProperty != null)
			{
				// Make sure uint32 -> bool is supported
				if (returnProperty is UhtBoolProperty)
				{
					builder.Append($"{tabs.Tabs}return !!Parms.{returnProperty.SourceName};{endl}");
				}
				else
				{
					builder.Append($"{tabs.Tabs}return Parms.{returnProperty.SourceName};{endl}");
				}
			}

			--tabs;

			if (addFunctionScopeBracket)
			{
				builder.Append($"{tabs.Tabs}}}{endl}");
			}

			return builder;
		}

		public StringBuilder AppendEventParameter(UhtFunction functionObj, string strippedFunctionName, UhtPropertyTextType textType, bool outputConstructor, int tabs, string endl)
		{
			if (functionObj.Children.Count == 0)
			{
				return builder;
			}

			builder.Append($"{tabs.Tabs}struct {functionObj.Outer!.GetEventStructParametersName(strippedFunctionName)}{endl}");
			builder.Append($"{tabs.Tabs}{{{endl}");

			++tabs;
			foreach (UhtProperty property in functionObj.Properties)
			{
				bool emitConst = property.PropertyFlags.HasAnyFlags(EPropertyFlags.ConstParm) && property is UhtObjectProperty;

				//@TODO: UCREMOVAL: This is awful code duplication to avoid a double-const
				{
					//@TODO: bEmitConst will only be true if we have an object, so checking interface here doesn't do anything.
					// export 'const' for parameters
					bool isConstParam = property is UhtInterfaceProperty && !property.PropertyFlags.HasAnyFlags(EPropertyFlags.OutParm); //@TODO: This should be const once that flag exists
					bool isOnConstClass = false;
					if (property is UhtObjectProperty objectProperty)
					{
						isOnConstClass = objectProperty.Class.ClassFlags.HasAnyFlags(EClassFlags.Const);
					}

					if (isConstParam || isOnConstClass)
					{
						emitConst = false; // ExportCppDeclaration will do it for us
					}
				}

				builder.Append($"{tabs.Tabs}");
				if (emitConst)
				{
					builder.Append("const ");
				}

				builder.Append($"{property.GetFullDecl(textType)};{endl}");
			}

			if (outputConstructor)
			{
				UhtProperty? returnProperty = functionObj.ReturnProperty;
				if (returnProperty != null && returnProperty.PropertyCaps.HasAnyFlags(UhtPropertyCaps.RequiresNullConstructorArg))
				{
					builder.Append(endl);
					builder.Append($"{tabs.Tabs}/** Constructor, initializes return property only **/{endl}");
					builder.Append($"{tabs.Tabs}{functionObj.Outer!.GetEventStructParametersName(strippedFunctionName)}(){endl}");
					builder.Append($"{(tabs + 1).Tabs}: {returnProperty.SourceName}(").AppendNullConstructorArg(returnProperty, true).Append($"){endl}");
					builder.Append($"{tabs.Tabs}{{{endl}");
					builder.Append($"{tabs.Tabs}}}{endl}");
				}
			}
			--tabs;

			builder.Append($"{tabs.Tabs}}};{endl}");

			return builder;
		}
		#endregion

		#region Verse function support
		public StringBuilder AppendVerseNativeCallableFunctionStub(UhtFunction functionObj, UhtCppIdentifier implementationName)
		{
			UhtProperty? returnProperty = functionObj.ReturnProperty;
			bool isSuspends = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends);

			builder.AppendVerseNativeCallableStubSignature(functionObj, implementationName).Append("\r\n");
			builder.Append("{\r\n");
			if (returnProperty != null || isSuspends)
			{
				builder.Append("\treturn ");
			}
			else
			{
				builder.Append('\t');
			}
			builder.Append($"{implementationName.Name}(verse::FExecutionContext::GetActiveContext()");
			if (functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseDecides))
			{
				builder.Append(", FDecidesContext(FDecidesContext::EDefaultContruct::UnsafeDoNotUse)");
			}
			foreach (UhtProperty property in functionObj.ParameterProperties.Span)
			{
				builder.Append($", std::forward<decltype({property.SourceName})>({property.SourceName})");
			}
			// The wrapper returns TIfNoRuntimeError<R> for a complete result, while the stub returns R.  The wrapper and the stub
			// of a coroutine both return the TVerseTask<R>.
			if (returnProperty != null && !isSuspends && !functionObj.Session.IsIncompleteReturn(returnProperty))
			{
				builder.Append(").GetValue();\r\n");
			}
			else
			{
				builder.Append(");\r\n");
			}
			builder.Append("}\r\n");
			return builder;
		}

		public StringBuilder AppendVerseNativeCallableStubSignature(UhtFunction functionObj, UhtCppIdentifier implementationName)
		{
			UhtProperty? returnProperty = functionObj.ReturnProperty;
			bool isSuspends = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends);

			// The result of a coroutine is declared as TVerseTask<R> (UhtPropertyParser) or is R when the function is created from
			// its Verse definition (UhtVerseFunction.CreateFunction).  In both cases, the result is R, including any wrapper
			// such as TNonNullPtr.
			if (isSuspends)
			{
				builder.Append("TVerseTask<");
				if (returnProperty != null)
				{
					builder.Append($"{returnProperty.TypeTokens.GetFullDeclarationTokensWithoutWrapper("TVerseTask").CppText}");
				}
				else
				{
					builder.Append("void");
				}
				builder.Append("> ");
			}
			else if (returnProperty != null)
			{
				builder.Append($"{returnProperty.TypeTokens.AllTokens.CppText} ");
			}
			else
			{
				builder.Append("void ");
			}

			builder.Append($"{implementationName}(");
			bool needsComma = false;
			foreach (UhtProperty property in functionObj.ParameterProperties.Span)
			{
				if (needsComma)
				{
					builder.Append(", ");
				}
				needsComma = true;
				builder.Append($"{property.TypeTokens.AllTokens.CppText} {property.SourceName}");
			}
			builder.Append(')');
			return builder;
		}

		public StringBuilder AppendVerseNativeCallableFunction(UhtClass classObj, UhtFunction functionObj, UhtCppIdentifier implementationName)
		{
			UhtProperty? returnProperty = functionObj.ReturnProperty;
			bool isSuspends = returnProperty != null || functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends);

			builder.AppendVerseNativeCallableSignature(classObj, functionObj, implementationName, false).Append("\r\n");
			builder.Append("{\r\n");

			// Result value declaration
			if (isSuspends)
			{
				builder.Append($"\t{functionObj.VerseNativeCallableReturnType} Result;\r\n");
			}

			// The bodies must differ based on the VM
			builder.Append("#if WITH_VERSE_VM\r\n");
			builder.AppendVerseNativeCallableFunctionBody(classObj, functionObj, returnProperty, true);
			builder.Append("#else\r\n");
			builder.AppendVerseNativeCallableFunctionBody(classObj, functionObj, returnProperty, false);
			builder.Append("#endif\r\n");

			if (isSuspends)
			{
				builder.Append("\treturn Result;\r\n");
			}
			builder.Append("}\r\n");
			return builder;
		}

		public StringBuilder AppendVerseCallableFunction(UhtClass classObj, UhtFunction functionObj, UhtCppIdentifier invocationName)
		{
			UhtProperty? returnProperty = functionObj.ReturnProperty;

			bool isCoroutine = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends);
			bool isNoRollback = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseNoRollback);

			// Write _exec_ wrapper that checks for native method implementation
			if (isNoRollback)
			{
				builder.Append($"V_DEFINE_EXEC_NOROLLBACK({classObj.SelfOrNativeInterface.FullyQualifiedSourceName}, {functionObj.SourceName})\r\n");
			}
			else if (isCoroutine)
			{
				builder.Append($"V_DEFINE_EXEC_SUSPENDS({classObj.SelfOrNativeInterface.FullyQualifiedSourceName}, {functionObj.SourceName})\r\n");
			}
			else
			{
				builder.Append($"V_DEFINE_EXEC({classObj.SelfOrNativeInterface.FullyQualifiedSourceName}, {functionObj.SourceName})\r\n");
			}

			builder.Append("{\r\n");
			builder.Append($"\tV_CALL_IMPL_NO_PRED({functionObj.SourceName});\r\n");
			builder.Append("}\r\n");

			builder.Append($"V_DEFINE_IMPL_NO_PRED({classObj.SelfOrNativeInterface.FullyQualifiedSourceName}, {functionObj.SourceName})\r\n");
			builder.Append("{\r\n");

			// The bodies must differ based on the VM
			builder.Append("#if WITH_VERSE_VM\r\n");
			builder.AppendVerseCallableFunctionBody(classObj, functionObj, invocationName, returnProperty, true);
			builder.Append("#else\r\n");
			builder.AppendVerseCallableFunctionBody(classObj, functionObj, invocationName, returnProperty, false);
			builder.Append("#endif\r\n");
			builder.Append("}\r\n");
			return builder;
		}

		private StringBuilder AppendFunctionExtern(UhtClass classObj, UhtFunction functionObj, UhtCppIdentifier invocationName)
		{
			if (!functionObj.IsAutoGenerated || !classObj.IsAutoGenerated || classObj.ClassType != UhtClassType.VModule)
			{
				return builder;
			}

			UhtProperty? returnProperty = functionObj.ReturnProperty;
			bool isIncompleteReturn = functionObj.Session.IsIncompleteReturn(returnProperty);

			builder.Append($"{classObj.Module.Api}");
			if (returnProperty == null)
			{
				builder.Append("void");
			}
			else if (isIncompleteReturn)
			{
				builder.Append("EVerseNativeCallResult");
			}
			else
			{
				builder.Append($"{returnProperty.TypeTokens.FullDeclarationTokens.CppText}");
			}

			// The parameters are in the order they are declared.  The incomplete result of a verse_callable function is the last
			// argument (see AppendVerseCallableFunctionBody and UhtVerseFunction.CreateFunction).  Unlike TVerseFunction
			// signatures (AppendVerseFunctionArgs), the result isn't moved ahead of the parameters.
			builder.Append($" {invocationName}(");
			UhtFirstAppend firstAppend = new(builder);
			foreach (UhtProperty property in functionObj.ParameterProperties.Span)
			{
				firstAppend.AppendNotFirst(", ");
				builder.Append($"{property.TypeTokens.FullDeclarationTokens.CppText}");
			}
			builder.Append(')');
			return builder;
		}

		private StringBuilder AppendVerseCallableFunctionBody(UhtClass classObj, UhtFunction functionObj, UhtCppIdentifier invocationName, UhtProperty? returnProperty, bool isVerseVM)
		{
			bool isModule = classObj.ClassType == UhtClassType.VModule;
			bool isDecides = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseDecides);
			bool isCoroutine = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends);
			bool isExtensionMethod = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseExtensionMethod);
			// The result argument of an incomplete result (see UhtFunction.VerseIncompleteResultArgument).  verse_callable functions
			// return void, or for compatibility, EVerseNativeCallResult, which is ignored like VNI does.
			UhtProperty? incompleteResultArgument = functionObj.VerseIncompleteResultArgument;
			bool isIncompleteReturn = incompleteResultArgument != null;
			bool isAlwaysOpen = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseRTFMAlwaysOpen);
			bool isReadOnly = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseReadOnly);
			bool isNoEffect = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseNoEffect);

			// Functions with an incomplete result take the result as the last argument.  The result isn't a Verse argument.  It
			// is the native return value, which is passed to the function by the invocation.
			ReadOnlySpan<UhtProperty> verseArguments = functionObj.ParameterProperties.Span;
			UhtProperty? resultProperty = returnProperty;
			bool isIncompleteResultArgument = incompleteResultArgument != null;
			if (incompleteResultArgument != null)
			{
				resultProperty = incompleteResultArgument;
				verseArguments = verseArguments[..^1];
			}

			// V_MARSHALLING_...
			{
				builder.Append("\tV_MARSHALLING_PARAM_BEGIN\r\n");
				if (!isNoEffect)
				{
					builder.Append("\tV_REQUIRE_CONCRETE_EFFECT_TOKEN\r\n");
				}
				if (!isReadOnly)
				{
					builder.Append("\tV_BUMP_NATIVE_WRITE_EPOCH\r\n");
				}
				if (isVerseVM || !isCoroutine)
				{
					// Like VNI (WriteParamMarshallingMacros), the arguments are unmarshalled in the shape Verse passes them, so
					// tuple patterns and the group of an extension method's arguments are nested tuples
					int argumentIndex = 0;
					foreach (char shape in functionObj.GetVerseArgumentShape(verseArguments.Length))
					{
						switch (shape)
						{
							case '(':
								builder.Append("\tV_MARSHAL_TUPLE_BEGIN\r\n");
								break;
							case ')':
								builder.Append("\tV_MARSHAL_TUPLE_END\r\n");
								break;
							default:
								builder.Append('\t').AppendVerseArgumentUnmarshal(verseArguments[argumentIndex++], isVerseVM).Append("\r\n");
								break;
						}
					}
				}
				builder.Append("\tV_MARSHALLING_END\r\n");
			}

			// V_NATIVE_BEGIN
			{
				builder.Append("\tV_NATIVE_BEGIN(");
				builder.Append(classObj.SelfOrNativeInterface.SourceName);
				builder.Append(", ");
				builder.Append(isAlwaysOpen ? "true" : "false");
				builder.Append(", V_COMMA_SEPARATED(");
				if (!isVerseVM && isCoroutine)
				{
					builder.Append("FVerseResult");
				}
				else if (resultProperty == null)
				{
					builder.Append("EVerseTrue");
				}
				else
				{
					UhtProperty adjustedReturnProperty = resultProperty;
					if (isVerseVM && adjustedReturnProperty is UhtOptionalProperty optionalProperty)
					{
						adjustedReturnProperty = optionalProperty.ValueProperty;
					}

					// We have to strip the TVerseCall<> from the macro arguments, but not the other wrappers such as TNonNullPtr
					ReadOnlyMemory<UhtToken> resultTokens =
						adjustedReturnProperty.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.TVerseCall)
						? adjustedReturnProperty.TypeTokens.GetFullDeclarationTokensWithoutWrapper("TVerseCall")
						: adjustedReturnProperty.TypeTokens.FullDeclarationTokens;

					// The result argument of an incomplete result is passed by reference, but the macro needs the value type
					if (isIncompleteResultArgument && adjustedReturnProperty == resultProperty)
					{
						while (!resultTokens.IsEmpty && resultTokens.Span[^1].IsSymbol('&'))
						{
							resultTokens = resultTokens[..^1];
						}
					}
					builder.Append($"{resultTokens.CppText}");
				}
				builder.Append("))\r\n");
			}

			// Coroutine FTask
			if (!isVerseVM && isCoroutine)
			{
				ReadOnlySpan<UhtType> arguments = functionObj.ParameterProperties.Span;
				builder.Append("\tstruct FTask : verse::task\r\n");
				builder.Append("\t{\r\n");
				if (!isModule)
				{
					builder.Append("\t\tV_THIS_CLASS* _Self;\r\n");
				}
				if (isModule && isExtensionMethod && arguments.Length > 0)
				{
					UhtProperty thisProperty = (UhtProperty)arguments[0];
					arguments = arguments[1..];
					builder.Append($"\t\t{thisProperty.TypeTokens.FullDeclarationTokens.CppText} {thisProperty.SourceName};\r\n");
				}
				if (!arguments.IsEmpty)
				{
					builder.Append("\t\tstruct\r\n");
					builder.Append("\t\t{\r\n");
					foreach (UhtType argument in arguments)
					{
						UhtProperty property = (UhtProperty)argument;
						builder.Append($"\t\t\t{property.TypeTokens.FullDeclarationTokens.CppText} {property.SourceName};\r\n");
					}
					builder.Append("\t\t};\r\n");
				}
				if (returnProperty != null)
				{
					builder.Append($"\t\t{returnProperty.TypeTokens.FullDeclarationTokens.CppText} _RetVal;\r\n");
				}
				builder.Append("\t};\r\n");
			}

			if (isVerseVM && !isCoroutine && !isDecides && (isIncompleteReturn || returnProperty == null))
			{
				builder.Append("\t__NativeReturnValue.Emplace();");
			}

			// Invocation
			{
				builder.Append('\t');
				if (isCoroutine)
				{
					if (!isVerseVM)
					{
						builder.Append("*__NativeReturnValue = ");
					}
					else
					{
						builder.Append("__ControlFlow = ");
					}
				}
				else if (!isIncompleteReturn && (isDecides || returnProperty != null))
				{
					if (!isVerseVM)
					{
						builder.Append('*');
					}
					builder.Append("__NativeReturnValue = ");
				}
				if (!isModule)
				{
					if (!isVerseVM && isCoroutine)
					{
						builder.Append("((FTask*)V_THIS)->_Self->");
					}
					else
					{
						builder.Append("V_THIS->");
					}
				}

				builder.Append($"{invocationName}(");

				bool needsComma = false;
				if (isCoroutine)
				{
					if (!isVerseVM)
					{
						builder.Append("(FTask*)V_THIS");
					}
					else
					{
						builder.Append("{__Context}");
					}
					needsComma = true;
				}
				if (functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseHasDecidesContext))
				{
					if (needsComma)
					{
						builder.Append(", ");
					}
					builder.Append("FDecidesContext(FDecidesContext::EDefaultContruct::UnsafeDoNotUse)");
					needsComma = true;
				}

				foreach (UhtProperty argument in verseArguments)
				{
					if (needsComma)
					{
						builder.Append(", ");
					}
					if (!isVerseVM && isCoroutine)
					{
						builder.Append("((FTask*)V_THIS)->");
					}
					builder.Append(argument.SourceName); // InteropBlock << GetRemappedSymbolString(Param->GetName());
					needsComma = true;
				}
				if (!isCoroutine && isIncompleteReturn)
				{
					if (needsComma)
					{
						builder.Append(", ");
					}
					if (!isVerseVM)
					{
						builder.Append("*__NativeReturnValue");
					}
					else
					{
						if (isDecides)
						{
							builder.Append("__NativeReturnValue");
						}
						else
						{
							builder.Append("*__NativeReturnValue");
						}
					}
				}
				builder.Append(");\r\n");
			}

			if (!isVerseVM && isCoroutine)
			{
				builder.Append("\t((FTask*)V_THIS)->_bEverSuspended = true;\r\n");
			}
			builder.Append($"\tV_NATIVE_END({(isAlwaysOpen ? "true" : "false")})\r\n");
			builder.Append($"\tV_REPORT_FUNCTION_CALL({functionObj.GetVerseName(UhtVerseNameMode.UnqualifiedWithSlashes).Utf8Literal}, {functionObj.GetVerseScope(UhtVerseNameMode.UnqualifiedWithSlashes).Utf8Literal});\r\n");
			return builder;
		}

		private StringBuilder AppendVerseNativeCallableFunctionBody(UhtClass classObj, UhtFunction functionObj, UhtProperty? returnProperty, bool isVerseVM)
		{
			builder.Append(isVerseVM ? "\tAutoRTFM::Open([&] AUTORTFM_DISABLE {\r\n" : "\t{\r\n");

			// Callee type declaration
			builder.Append("\t\tusing CalleeType = ").AppendVerseNativeCallableTypeDef(functionObj).Append(";\r\n");

			// Callee paths
			string verseScopeAndName = functionObj.VerseDecoratedName;
			if (isVerseVM)
			{
				builder.Append($"\t\tconst char* CalleePath = \"{verseScopeAndName}\";\r\n");
			}
			else
			{
				builder.Append($"\t\tconst TCHAR* CalleePath = TEXT(\"{verseScopeAndName.EncodedVerseName}\");\r\n");
			}

			// Callee declaration
			if (classObj.ClassType == UhtClassType.Interface)
			{
				builder.Append("\t\tPRAGMA_DISABLE_DEPRECATION_WARNINGS\r\n");
			}
			builder.Append("\t\tCalleeType Callee{_V_EXEC_CONTEXT_PARAM_NAME");
			if (classObj.ClassType == UhtClassType.Interface)
			{
				builder.Append(", _getUObject()");
			}
			else if (classObj.ClassType == UhtClassType.VModule)
			{
				if (isVerseVM)
				{
					builder.Append($", \"{classObj.Module.Module.VersePackageName}\", \"{classObj.GetVerseScope(UhtVerseNameMode.UnqualifiedWithSlashes)}/{classObj.VerseName}\"");
				}
				else
				{
					builder.Append($", GetMutableDefault<{classObj.FullyQualifiedSourceName}>()");
				}
			}
			else
			{
				builder.Append(", this");
			}
			builder.Append(", CalleePath};\r\n");
			if (classObj.ClassType == UhtClassType.Interface)
			{
				builder.Append("\t\tPRAGMA_ENABLE_DEPRECATION_WARNINGS\r\n");
			}

			// Invocation
			builder.Append("\t\t");
			if (returnProperty != null || functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends))
			{
				builder.Append("Result = ");
			}
			// Like VNI (FNativeInterfaceWriter::WriteFunctionHooks), the VM needs the names of the named parameters, which are
			// passed with CallWithNamedParams after the result and decides context and before the arguments.  The BPVM doesn't.
			bool needsNamedParams = isVerseVM && HasVerseNamedParams(functionObj);
			Action? namedParamsAction = needsNamedParams ? () => builder.AppendVerseNamedParams(functionObj) : null;
			builder.Append(needsNamedParams ? "Callee.CallWithNamedParams(_V_EXEC_CONTEXT_PARAM_NAME, ECallWithNamedParams::UnsafeDoNotUse" : "Callee(_V_EXEC_CONTEXT_PARAM_NAME")
				.AppendVerseFunctionArgs(functionObj, true, false, property => builder.Append(property.SourceName), () => builder.Append("_Verse_Private___DecidesContext"), namedParamsAction)
				.Append(");\r\n");

			builder.Append(isVerseVM ? "\t});\r\n" : "\t}\r\n");
			return builder;
		}

		/// <summary>
		/// Append the complete signature of the native callable verse function
		/// </summary>
		/// <param name="classObj">Class containing the function</param>
		/// <param name="functionObj">Function in question</param>
		/// <param name="implementationName">Name of the native callable implementation</param>
		/// <param name="isDeclaration">If this is the declaration, this will also add the "static" if need be.</param>
		/// <returns>Builder</returns>
		public StringBuilder AppendVerseNativeCallableSignature(UhtClass classObj, UhtFunction functionObj, UhtCppIdentifier implementationName, bool isDeclaration)
		{
			if (isDeclaration)
			{
				if (functionObj.FunctionFlags.HasAnyFlags(EFunctionFlags.Static))
				{
					builder.Append("static ");
				}
				builder.Append(classObj.Module.Api);
			}
			builder.Append($"{functionObj.VerseNativeCallableReturnType} ");
			builder.Append($"{(isDeclaration ? implementationName.Name : implementationName)}(V_EXEC_CONTEXT_PARAM");
			if (functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseDecides))
			{
				// <native_callable><decides> functions take an FDecidesContext parameter so that the
				// native caller is required to call FDecidesContext::Transact themselves to obtain one,
				// ensuring a failure context exists before calling into Verse.
				builder.Append(", FDecidesContext _Verse_Private___DecidesContext");
			}
			foreach (UhtProperty property in functionObj.ParameterProperties.Span)
			{
				builder.Append($", {property.TypeTokens.AllTokens.CppText} {property.SourceName}");
			}
			builder.Append(')');
			return builder;
		}

		private StringBuilder AppendVerseNativeCallableTypeDef(UhtFunction functionObj)
		{
			UhtProperty? returnProperty = functionObj.ReturnProperty;
			bool isIncompleteReturn = functionObj.Session.IsIncompleteReturn(returnProperty);
			bool isSuspends = functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends);
			if (!isIncompleteReturn && functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseDecides) && returnProperty is UhtOptionalProperty optionalReturn)
			{
				returnProperty = optionalReturn.ValueProperty;
			}

			builder.Append("TVerseFunction<");
			if (isSuspends)
			{
				builder.Append("FVerseResult(TVerseCall<");
			}
			if (returnProperty == null)
			{
				builder.Append("void");
			}
			else if (isIncompleteReturn)
			{
				builder.Append("EVerseNativeCallResult");
			}
			else
			{
				// The result of a coroutine is the R of TVerseTask<R> (see AppendVerseNativeCallableStubSignature)
				builder.Append($"{(isSuspends ? returnProperty.TypeTokens.GetFullDeclarationTokensWithoutWrapper("TVerseTask") : returnProperty.TypeTokens.FullDeclarationTokens).CppText}");
			}

			// A coroutine is FVerseResult(TVerseCall<R>, Params...), so its parameters follow the TVerseCall
			builder.Append(isSuspends ? '>' : '(').AppendVerseFunctionArgs(functionObj, isSuspends, true, property => builder.Append($"{property.TypeTokens.FullDeclarationTokens.CppText}"), () => builder.Append("FDecidesContext")).Append(")>");
			return builder;
		}

		/// <summary>
		/// Return true if the function has named parameters (UPARAM(Verse = (named)))
		/// </summary>
		/// <param name="functionObj">Function in question</param>
		/// <returns>True if any parameter is named</returns>
		private static bool HasVerseNamedParams(UhtFunction functionObj)
		{
			foreach (UhtProperty property in functionObj.ParameterProperties.Span)
			{
				if (property.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.VerseNamed))
				{
					return true;
				}
			}
			return false;
		}

		/// <summary>
		/// Append the names of the named parameters passed to TVerseFunction::CallWithNamedParams, i.e.
		/// (TArrayView&lt;const FUtf8StringView&gt;){"A", "B"}.  Like VNI, these are the Verse names of the named parameters in
		/// the order of the parameters.
		/// </summary>
		/// <param name="functionObj">Function in question</param>
		/// <returns>Builder</returns>
		private StringBuilder AppendVerseNamedParams(UhtFunction functionObj)
		{
			builder.Append("(TArrayView<const FUtf8StringView>){");
			UhtFirstAppend firstAppend = new(builder);
			foreach (UhtProperty property in functionObj.ParameterProperties.Span)
			{
				if (property.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.VerseNamed))
				{
					firstAppend.AppendNotFirst(", ");
					builder.Append($"\"{property.VerseName}\"");
				}
			}
			builder.Append('}');
			return builder;
		}

		private StringBuilder AppendVerseFunctionArgs(UhtFunction functionObj, bool startWithSeparator, bool decidesBeforeReturn, Action<UhtProperty> propertyAction, Action? decidesAction,
			Action? namedParamsAction = null)
		{
			bool verseDecides = decidesAction != null && functionObj.FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseDecides);
			UhtFirstAppend firstAppend = new(builder, !startWithSeparator);
			if (functionObj.Session.IsIncompleteReturn(functionObj.ReturnProperty))
			{
				if (decidesBeforeReturn && verseDecides)
				{
					firstAppend.AppendNotFirst(", ");
					decidesAction!();
				}
				{
					firstAppend.AppendNotFirst(", ");
					propertyAction(functionObj.ParameterProperties.Span[^1]);
				}
				if (!decidesBeforeReturn && verseDecides)
				{
					firstAppend.AppendNotFirst(", ");
					decidesAction!();
				}
				if (namedParamsAction != null)
				{
					firstAppend.AppendNotFirst(", ");
					namedParamsAction();
				}
				foreach (UhtProperty property in functionObj.ParameterProperties.Span[..^1])
				{
					firstAppend.AppendNotFirst(", ");
					propertyAction(property);
				}
			}
			else
			{
				if (verseDecides)
				{
					firstAppend.AppendNotFirst(", ");
					decidesAction!();
				}
				if (namedParamsAction != null)
				{
					firstAppend.AppendNotFirst(", ");
					namedParamsAction();
				}

				foreach (UhtProperty property in functionObj.ParameterProperties.Span)
				{
					firstAppend.AppendNotFirst(", ");
					propertyAction(property);
				}
			}
			return builder;
		}
		#endregion
	}
}
