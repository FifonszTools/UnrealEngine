// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using System.Text.Json.Serialization;
using EpicGames.Core;
using EpicGames.UHT.Parsers;
using EpicGames.UHT.Tables;
using EpicGames.UHT.Tokenizer;
using EpicGames.UHT.Utils;

namespace EpicGames.UHT.Types
{
	/// <summary>
	/// Series of flags not part of the engine's function flags that affect code generation or verification
	/// </summary>
	[Flags]
	[EpicFlags]
	public enum UhtFunctionExportFlags : int
	{

		/// <summary>
		/// No export flags
		/// </summary>
		None = 0,

		/// <summary>
		/// Function declaration included "final" keyword.  Used to differentiate between functions that have FUNC_Final only because they're private
		/// </summary>
		Final = 1 << 0,

		/// <summary>
		/// Function should be exported as a public API function
		/// </summary>
		RequiredAPI = 1 << 1,

		/// <summary>
		/// Export as an inline static C++ function
		/// </summary>
		Inline = 1 << 2,

		/// <summary>
		/// Export as a real C++ static function, causing thunks to call via ClassName::FuncName instead of this->FuncName
		/// </summary>
		CppStatic = 1 << 3,

		/// <summary>
		/// Export no thunk function; the user will manually define a custom one
		/// </summary>
		CustomThunk = 1 << 4,

		/// <summary>
		/// Function is marked as virtual
		/// </summary>
		Virtual = 1 << 5,

		/// <summary>
		/// The unreliable specified was present
		/// </summary>
		Unreliable = 1 << 6,

		/// <summary>
		/// The function is a sealed event
		/// </summary>
		SealedEvent = 1 << 7,

		/// <summary>
		/// Blueprint pure is being forced to false
		/// </summary>
		ForceBlueprintImpure = 1 << 8,

		/// <summary>
		/// If set, the BlueprintPure was automatically set
		/// </summary>
		AutoBlueprintPure = 1 << 9,

		/// <summary>
		/// If set, a method matching the CppImplName was found.  The search is only performed if it
		/// differs from the function name.
		/// </summary>
		ImplFound = 1 << 10,

		/// <summary>
		/// If the ImplFound flag is set, then if this flag is set, the method is virtual
		/// </summary>
		ImplVirtual = 1 << 11,

		/// <summary>
		/// If set, a method matching the CppValidationImplName was found.  The search is only performed if 
		/// CppImplName differs from the function name
		/// </summary>
		ValidationImplFound = 1 << 12,

		/// <summary>
		/// If the ValidationImplFound flag is set, then if this flag is set, the method id virtual.
		/// </summary>
		ValidationImplVirtual = 1 << 13,

		/// <summary>
		/// Set true if the function itself is declared const.  The is required for the automatic setting of BlueprintPure.
		/// </summary>
		DeclaredConst = 1 << 14,

		/// <summary>
		/// Final flag was set automatically and should not be considered for validation
		/// </summary>
		AutoFinal = 1 << 15,

		/// <summary>
		/// Generate the entry for the FieldNotificationClassDescriptor
		/// </summary>
		FieldNotify = 1 << 16,

		/// <summary>
		/// True if the function specifier has a getter/setter specified
		/// </summary>
		SawPropertyAccessor = 1 << 17,

		/// <summary>
		/// True if the function is verse function callable from native code
		/// </summary>
		VerseNativeCallable = 1 << 18,

		/// <summary>
		/// True if the function is a decides function
		/// </summary>
		VerseDecides = 1 << 19,

		/// <summary>
		/// True if the return value is wrapped with TVerseTask
		/// </summary>
		VerseSuspends = 1 << 20,

		/// <summary>
		/// Function can be called from verse
		/// </summary>
		VerseCallable = 1 << 21,

		/// <summary>
		/// True if the function is a no_rollback function
		/// </summary>
		VerseNoRollback = 1 << 22,

		/// <summary>
		/// True if the function is marked as rtfm_always_open
		/// </summary>
		VerseRTFMAlwaysOpen = 1 << 23,

		/// <summary>
		/// True if the function is an extension method
		/// </summary>
		VerseExtensionMethod = 1 << 24,

		/// <summary>
		/// True if the function doesn't write
		/// </summary>
		VerseReadOnly = 1 << 25,

		/// <summary>
		/// True if the function has no effect
		/// </summary>
		VerseNoEffect = 1 << 26,

		/// <summary>
		/// The override specifier was supplied
		/// </summary>
		VerseOverride = 1 << 27,

		/// <summary>
		/// The function is a verse operator but not an extension method
		/// </summary>
		VerseOperator = 1 << 28,

		/// <summary>
		/// True if the result of the Verse function is an incomplete type, so a verse_callable function returning void takes the
		/// result as its last argument (see <see cref="UhtFunction.VerseIncompleteResultArgument"/>).  Set when the function is bound to or
		/// created from its Verse definition, since the C++ declaration alone can't tell the result argument from a parameter.
		/// </summary>
		VerseHasIncompleteResult = 1 << 29,

		/// <summary>
		/// The C++ declaration has a leading FDecidesContext parameter that is not reflected.
		/// </summary>
		VerseHasDecidesContext = 1 << 30,
	}

	/// <summary>
	/// Type of function
	/// </summary>
	public enum UhtFunctionType
	{

		/// <summary>
		/// UFUNCTION
		/// </summary>
		Function,

		/// <summary>
		/// UDELEGATE/DECLARE_DYNAMIC_...
		/// </summary>
		Delegate,

		/// <summary>
		/// UDELEGATE/DECLARE_DYNAMIC_...SPARSE_...
		/// </summary>
		SparseDelegate,
	}

	/// <summary>
	/// Extension 
	/// </summary>
	public static class UhtFunctionTypeExtensions
	{

		/// <summary>
		/// Test to see if the function type is a delegate type
		/// </summary>
		/// <param name="functionType">Function type being tested</param>
		/// <returns>True if the type is a delegate</returns>
		public static bool IsDelegate(this UhtFunctionType functionType)
		{
			return functionType == UhtFunctionType.Delegate || functionType == UhtFunctionType.SparseDelegate;
		}
	}

	/// <summary>
	/// Represents a UFUNCTION/delegate
	/// </summary>
	[UhtEngineClass]
	public partial class UhtFunction : UhtStruct
	{
		[UhtElement]
		private string? _strippedFunctionName = null;
		private UhtFunction? _baseOverrideFunction = null;
		private string? _verseDecoratedName = null;

		/// <summary>
		/// Suffix added to delegate engine names 
		/// </summary>
		public static readonly string GeneratedDelegateSignatureSuffix = "__DelegateSignature";

		/// <summary>
		/// Engine function flags
		/// </summary>
		[JsonConverter(typeof(JsonStringEnumConverter))]
		[UhtElement]
		public EFunctionFlags FunctionFlags { get; set; } = EFunctionFlags.None;

		/// <summary>
		/// UHT specific function flags
		/// </summary>
		[JsonConverter(typeof(JsonStringEnumConverter))]
		[UhtElement]
		public UhtFunctionExportFlags FunctionExportFlags { get; set; } = UhtFunctionExportFlags.None;

		/// <summary>
		/// The shape of the arguments Verse passes to a verse_callable function, i.e. "(p(pp))".  Each 'p' is the next argument of
		/// the function (excluding an incomplete result) and parentheses are tuples.  The C++ function has the arguments flattened,
		/// but Verse passes the tuples of tuple patterns and the group of an extension method's arguments (see
		/// UhtVerseFunction.GetArgumentShape).  Set when the function is bound to or created from its Verse definition.  If null,
		/// <see cref="GetVerseArgumentShape"/> assumes there are no tuple patterns.
		/// </summary>
		[JsonIgnore]
		[System.Diagnostics.CodeAnalysis.SuppressMessage("Naming", "CA1721:Property names should not match get methods", Justification = "The get method has arguments")]
		public string? VerseArgumentShape { get; set; } = null;

		/// <summary>
		/// The native_callable function UHT generates the wrapper for when the Verse function is both &lt;native&gt; and
		/// &lt;native_callable&gt;.  Like VNI, this function is the native implementation Verse calls (verse_callable) and the
		/// wrapper, which takes V_EXEC_CONTEXT_PARAM, is used by C++ to call the function through Verse so that Verse overrides
		/// are invoked.  The wrapper function has the native_callable signature, which differs from the verse_callable
		/// signature for coroutines and incomplete results.  It isn't a child of the class, so it isn't registered as a
		/// UFunction, and only the wrapper is generated for it (not the stub that native_callable functions get).
		/// </summary>
		[JsonIgnore]
		public UhtFunction? VerseNativeCallableWrapper { get; set; } = null;

		/// <summary>
		/// The decorated name of the Verse function, i.e.
		/// (/Verse.org/StateMachine/state_container:)OnReceive(:(/Verse.org/StateMachine:)state_event).  Like VNI
		/// (FFunctionInfo::DecoratedVerseName), this is the decorated name of the base overridden Verse function, which the
		/// Verse definitions resolve exactly, including between overloads.  Set when the function is bound to or created from
		/// its Verse definition.
		/// </summary>
		[JsonIgnore]
		public string VerseDecoratedName
		{
			get => _verseDecoratedName ?? BaseOverrideFunction.GetVerseScopeAndName(UhtVerseNameMode.UnqualifiedWithSlashes);
			set => _verseDecoratedName = value;
		}

		/// <summary>
		/// The type of function
		/// </summary>
		[JsonConverter(typeof(JsonStringEnumConverter))]
		[UhtElement]
		public UhtFunctionType FunctionType { get; set; } = UhtFunctionType.Function;

		/// <summary>
		/// Super struct type for inheritance, i.e. functions do not inherit properties from their Super
		/// </summary>
		[JsonIgnore]
		public override UhtStruct? InheritanceSuperStruct => null;

		/// <summary>
		/// The line number for the macro.
		/// </summary>
		[UhtElement]
		public int MacroLineNumber { get; set; } = 1;

		/// <summary>
		/// Owning class name for sparse functions
		/// </summary>
		[UhtElement]
		public string? SparseOwningClassName { get; set; } = null;

		/// <summary>
		/// Sparse delegate name
		/// </summary>
		[UhtElement]
		public string? SparseDelegateName { get; set; } = null;

		/// <summary>
		/// The super function.  Currently unused
		/// </summary>
		[JsonConverter(typeof(UhtNullableTypeSourceNameJsonConverter<UhtFunction>))]
		public UhtFunction? SuperFunction => (UhtFunction?)Super;

		/// <inheritdoc/>
		[JsonIgnore]
		public override UhtEngineType EngineType
		{
			get
			{
				switch (FunctionType)
				{
					case UhtFunctionType.Function:
						return UhtEngineType.Function;
					case UhtFunctionType.Delegate:
						return UhtEngineType.Delegate;
					case UhtFunctionType.SparseDelegate:
						return UhtEngineType.SparseDelegate;
					default:
						throw new UhtIceException("Invalid function type");
				}
			}
		}

		/// <inheritdoc/>
		public override string EngineClassName
		{
			get
			{
				switch (FunctionType)
				{
					case UhtFunctionType.Function:
						return IsVerseField ? "VerseFunction" : "Function";
					case UhtFunctionType.Delegate:
						return "DelegateFunction";
					case UhtFunctionType.SparseDelegate:
						return "SparseDelegateFunction";
					default:
						throw new UhtIceException("Invalid function type");
				}
			}
		}

		/// <inheritdoc/>
		public override string EngineLinkClassName => "Function";

		/// <inheritdoc/>
		[JsonIgnore]
		public override UhtClass? EngineClass
		{
			get
			{
				switch (FunctionType)
				{
					case UhtFunctionType.Function:
						return IsVerseField ? Session.UVerseFunction : Session.UFunction;
					case UhtFunctionType.Delegate:
						return Session.UDelegateFunction;
					case UhtFunctionType.SparseDelegate:
						return Session.USparseDelegateFunction;
					default:
						throw new UhtIceException("Invalid function type");
				}
			}
		}

		/// <summary>
		/// Stripped function name without the generated delegate suffix
		/// </summary>
		[JsonIgnore]
		public string StrippedFunctionName
		{
			get => _strippedFunctionName ?? EngineName;
			set => _strippedFunctionName = value;
		}

		///<inheritdoc/>
		[JsonIgnore]
		public override bool Deprecated => MetaData.ContainsKey(UhtNames.DeprecatedFunction);

		///<inheritdoc/>
		[JsonIgnore]
		protected override UhtSpecifierValidatorTable? SpecifierValidatorTable => Session.GetSpecifierValidatorTable(UhtTableNames.Function);

		/// <summary>
		/// Identifier for an RPC call to a platform service
		/// </summary>
		[UhtElement]
		public ushort RPCId { get; set; } = 0;

		/// <summary>
		/// Identifier for an RPC call expecting a response
		/// </summary>
		[UhtElement]
		public ushort RPCResponseId { get; set; } = 0;

		/// <summary>
		/// Name of the actual implementation
		/// </summary>
		[UhtElement]
		public string CppImplName { get; set; } = String.Empty;

		/// <summary>
		/// Name of the actual validation implementation
		/// </summary>
		[UhtElement]
		public string CppValidationImplName { get; set; } = String.Empty;

		/// <summary>
		/// Name of the wrapper function that marshals the arguments and does the indirect call
		/// </summary>
		[UhtElement]
		public string MarshalAndCallName { get; set; } = String.Empty;

		/// <summary>
		/// Name for callback-style names
		/// </summary>
		[UhtElement]
		public string UnMarshalAndCallName { get; set; } = String.Empty;

		/// <summary>
		/// Endpoint name
		/// </summary>
		[UhtElement]
		public string EndpointName { get; set; } = String.Empty;

		/// <summary>
		/// True if the function has a return value.
		/// </summary>
		[JsonIgnore]
		public bool HasReturnProperty => Properties.HasReturnProperty;

		/// <summary>
		/// The return value property or null if the function doesn't have a return value
		/// </summary>
		[JsonIgnore]
		public UhtProperty? ReturnProperty => Properties.ReturnProperty;

		/// <summary>
		/// True if the function has parameters.
		/// </summary>
		[JsonIgnore]
		public bool HasParameters => Properties.HasParameters;

		/// <summary>
		/// Return read only memory of all the function parameters
		/// </summary>
		[JsonIgnore]
		public ReadOnlyMemory<UhtProperty> ParameterProperties => Properties.ParameterProperties;

		/// <summary>
		/// Return the shape of the arguments Verse passes to the function (see <see cref="VerseArgumentShape"/>).  When the shape
		/// isn't known, the function is assumed to have no tuple patterns.  Like the compiler, which rewrites (lhs).Name(rhs) as
		/// operator'.Name'(lhs, (...rhs)), the arguments of an extension method after the receiver are grouped: an empty group is
		/// the empty tuple and a group of one argument is that argument.  A function with one argument is passed that argument
		/// rather than a tuple.
		/// </summary>
		/// <param name="argumentCount">The number of arguments, excluding an incomplete result</param>
		/// <returns>The argument shape</returns>
		public string GetVerseArgumentShape(int argumentCount)
		{
			if (VerseArgumentShape != null && VerseArgumentShape.Count(x => x == 'p') == argumentCount)
			{
				return VerseArgumentShape;
			}
			if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseExtensionMethod) && argumentCount > 0)
			{
				return (argumentCount - 1) switch
				{
					0 => "(p())",
					1 => "(pp)",
					_ => $"(p({new string('p', argumentCount - 1)}))",
				};
			}
			return argumentCount == 1 ? "p" : $"({new string('p', argumentCount)})";
		}

		/// <summary>
		/// The argument that receives the result of a Verse function whose result is an incomplete type (a structure or a
		/// container of structures), or null if the function doesn't have one.  Like VNI (FNativeInterfaceWriter::WriteFunctionReturn
		/// and WriteFunctionDeclNameAndArgs), the result is the last argument and is passed by non-const reference:
		/// <list type="bullet">
		/// <item><description>native_callable functions return EVerseNativeCallResult since calling Verse can fail with a
		/// runtime error</description></item>
		/// <item><description>verse_callable functions return void since Verse calling the native implementation can't fail.  The
		/// last argument is the result when the Verse result is an incomplete type and it is passed by non-const reference.  
		/// For compatibility, returning EVerseNativeCallResult is also accepted.</description></item>
		/// </list>
		/// Coroutines return their result through TVerseCall or TVerseTask, so they never have a result argument.
		/// </summary>
		[JsonIgnore]
		public UhtProperty? VerseIncompleteResultArgument
		{
			get
			{
				if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends))
				{
					return null;
				}
				ReadOnlySpan<UhtProperty> parameterProperties = ParameterProperties.Span;
				if (parameterProperties.IsEmpty)
				{
					return null;
				}
				UhtProperty lastParameter = parameterProperties[^1];
				if (Session.IsIncompleteReturn(ReturnProperty))
				{
					return lastParameter;
				}
				if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseHasIncompleteResult) && 
					ReturnProperty == null && FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseCallable) &&
					lastParameter.RefQualifier == UhtPropertyRefQualifier.NonConstRef)
				{
					return lastParameter;
				}
				return null;
			}
		}

		/// <summary>
		/// True if the function has any outputs including a return value
		/// </summary>
		[JsonIgnore]
		public bool HasAnyOutputs => Properties.HasAnyOutputs;

		/// <summary>
		/// The Verse function that has been overridden.  Requires the "override" verse specifier to be present.
		/// The value is only valid after the resolution phases are complete.
		/// </summary>
		[JsonIgnore]
		public UhtFunction BaseOverrideFunction
		{
			get => _baseOverrideFunction ?? this; set => _baseOverrideFunction = value;
		}

		/// <summary>
		/// Return the encoded decorated name of the Verse function (see VerseDecoratedName), used by the BPVM
		/// </summary>
		/// <returns>Encoded decorated name</returns>
		public string GetEncodedVerseDecoratedName()
		{
			return VerseDecoratedName.EncodeVerseName();
		}

		/// <summary>
		/// Return true if the function is an RPC function
		/// </summary>
		public bool IsRpcFunction =>
			FunctionFlags.HasAnyFlags(EFunctionFlags.Native) &&
			!FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.CustomThunk);

		/// <summary>
		/// Return true if the function is a callback function
		/// </summary>
		public bool IsCallbackFunction =>
			FunctionFlags.HasAnyFlags(EFunctionFlags.Event) && SuperFunction == null;

		/// <summary>
		/// Determines whether the glue version of the specified native function should be exported.
		/// </summary>
		public bool ShouldExportFunction
		{
			get
			{
				// Always create a stub for verse native callables
				if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseNativeCallable))
				{
					return true;
				}

				// export any script stubs for native functions declared in interface classes
				bool isBlueprintNativeEvent = FunctionFlags.HasAllFlags(EFunctionFlags.BlueprintEvent | EFunctionFlags.Native);
				if (!isBlueprintNativeEvent)
				{
					if (Outer != null && Outer is UhtClass classObj)
					{
						if (classObj.ClassFlags.HasAnyFlags(EClassFlags.Interface))
						{
							return true;
						}
					}
				}

				// always export if the function is static
				if (FunctionFlags.HasAnyFlags(EFunctionFlags.Static))
				{
					return true;
				}

				// don't export the function if this is not the original declaration and there is
				// at least one parent version of the function that is declared native
				for (UhtFunction? parentFunction = SuperFunction; parentFunction != null; parentFunction = parentFunction.SuperFunction)
				{
					if (parentFunction.FunctionFlags.HasAnyFlags(EFunctionFlags.Native))
					{
						return false;
					}
				}
				return true;
			}
		}

		/// <summary>
		/// Construct a new instance of a function
		/// </summary>
		/// <param name="headerFile">Header being parsed</param>
		/// <param name="namespaceObj">Namespace where the field was defined</param>
		/// <param name="outer">The parent object</param>
		/// <param name="lineNumber">The line number where the function is defined</param>
		public UhtFunction(UhtHeaderFile headerFile, UhtNamespace namespaceObj, UhtType outer, int lineNumber) : base(headerFile, namespaceObj, outer, lineNumber)
		{
		}

		/// <inheritdoc/>
		public override void AddChild(UhtType type)
		{
			if (type is UhtProperty property)
			{
				if (!property.PropertyFlags.HasAnyFlags(EPropertyFlags.Parm))
				{
					throw new UhtIceException("Only properties marked as parameters can be added to functions");
				}
				if (property.PropertyFlags.HasAnyFlags(EPropertyFlags.ReturnParm) && HasReturnProperty)
				{
					throw new UhtIceException("Attempt to set multiple return properties on function");
				}
			}
			else
			{
				throw new UhtIceException("Invalid type added");
			}
			base.AddChild(type);
		}

		/// <inheritdoc/>
		public override void AppendVerseScopeAndName(StringBuilder builder, UhtVerseNameMode mode)
		{
			// suspends methods don't get the path part added to the name
			if (!FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends))
			{
				base.AppendVerseScopeAndName(builder, mode);
			}
			else
			{
				AppendVerseName(builder, mode);
			}
		}

		/// <inheritdoc/>
		protected override void AppendVerseName(StringBuilder builder, UhtVerseNameMode mode)
		{
			builder.Append(VerseName);

			// If the verse name already contains the argument list, then we can early out.  
			if (VerseName is not null && VerseName.Contains('(', StringComparison.Ordinal))
			{
				return;
			}

			// Otherwise we have to try and generate the argument list which isn't as easy as it might seem.
			ReadOnlySpan<UhtProperty> parameterProperties = ParameterProperties.Span;
			if (VerseIncompleteResultArgument != null)
			{
				parameterProperties = parameterProperties[..^1];
			}

			// Append the arguments
			if (!parameterProperties.IsEmpty)
			{
				UhtVerseWhereCollection wheres = new();
				string prefix = String.Empty;
				builder.Append('(');

				// The C++ arguments are flattened, so the shape of the arguments (see VerseArgumentShape) restores the tuples of tuple
				// patterns and of the group the compiler creates for an extension method, which it rewrites (lhs).Name(rhs) as
				// operator'.Name'(lhs, (...rhs)).  The outer tuple of the shape is the parameter list, whose elements are printed
				// with a colon.  Nested tuples are printed as tuple(...) with elements that don't have a colon, i.e.
				// (:rotation,:tuple()), (:rotation,:float), (:rotation,:tuple(int,float)), and (:int,:tuple(int,tuple(int,int))).
				string shape = GetVerseArgumentShape(parameterProperties.Length);
				if (shape == "p")
				{
					AppendVerseParameter(builder, parameterProperties[0], ref wheres, prefix);
				}
				else
				{
					int argumentIndex = 0;
					int depth = 0;
					bool needsSeparator = false;
					for (int index = 1; index < shape.Length - 1; index++)
					{
						string separator = needsSeparator ? "," : String.Empty;
						switch (shape[index])
						{
							case '(':
								builder.Append(separator).Append(depth == 0 ? ":tuple(" : "tuple(");
								depth++;
								needsSeparator = false;
								break;

							case ')':
								builder.Append(')');
								depth--;
								needsSeparator = true;
								break;

							default:
								if (depth == 0)
								{
									AppendVerseParameter(builder, parameterProperties[argumentIndex++], ref wheres, separator);
								}
								else
								{
									AppendVerseTupleElement(builder, parameterProperties[argumentIndex++], ref wheres, separator);
								}
								needsSeparator = true;
								break;
						}
					}
				}

				// Add the where clause
				if (wheres.Identifiers is not null)
				{
					prefix = " where ";
					foreach (string identifier in wheres.Identifiers)
					{
						builder.Append(prefix);
						prefix = ",";
						builder.Append(identifier);
					}
				}
				builder.Append(')');
			}
		}

		private static void AppendVerseParameter(StringBuilder builder, UhtProperty property, ref UhtVerseWhereCollection wheres, string prefix)
		{
			AppendVerseTupleElement(builder, property, ref wheres, $"{prefix}:");
		}

		/// <summary>
		/// Append an element of a parameter list or tuple.  Unlike parameters, tuple elements aren't preceded by a colon.
		/// </summary>
		private static void AppendVerseTupleElement(StringBuilder builder, UhtProperty property, ref UhtVerseWhereCollection wheres, string prefix)
		{
			builder.Append($"{prefix}{property.TypeText.VerseMangledType}");
			if (property.DefaultValueTokens != null || property.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.VerseDefaultValue))
			{
				builder.Append(" = ...");
			}
			CollectVerseWhereIdentifiers(property, ref wheres, false);
		}

		private static void CollectVerseWhereIdentifiers(UhtProperty property, ref UhtVerseWhereCollection collection, bool isTemplateArgument)
		{
			property.CollectVerseWhereIdentifiers(ref collection, isTemplateArgument);
			foreach (UhtChildProperty childProperty in property.EnumerateChildProperties(new(property.SourceName), UhtProperty.UhtChildPropertyOrder.Forward))
			{
				CollectVerseWhereIdentifiers(childProperty.Property, ref collection, true);
			}
		}

		#region Resolution support
		/// <inheritdoc/>
		protected override void ResolveSelf(UhtResolvePhase phase)
		{
			base.ResolveSelf(phase);

			// If true, we need to echo the default values into the meta data
			bool storeCppDefaultValueInMetaData = 
				FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintCallable | EFunctionFlags.Exec) || MetaData.ContainsKey("AICallable") || MetaData.ContainsKey("AIRuntimeCallable") || MetaData.ContainsKey("PythonCallable");

			switch (phase)
			{
				case UhtResolvePhase.Bases:
					if (FunctionType == UhtFunctionType.Function && Outer is UhtClass outerClass)
					{
						// non-static functions in a const class must be const themselves
						if (outerClass.ClassFlags.HasAnyFlags(EClassFlags.Const))
						{
							FunctionFlags |= EFunctionFlags.Const;
						}
					}
					break;

				case UhtResolvePhase.Properties:
					ResolveProperties(GetPropertyParseOptions());
					if (storeCppDefaultValueInMetaData)
					{
						foreach (UhtProperty property in Properties)
						{
							if (property.DefaultValueTokens != null)
							{
								string key = "CPP_Default_" + property.EngineName;
								if (!MetaData.ContainsKey(key))
								{
									bool parsed = false;
									try
									{
										// All tokens MUST be consumed from the reader
										StringBuilder builder = new();
										using UhtTokenReplayReaderBorrower borrowedReader = new(property, HeaderFile.Data.Memory, property.DefaultValueTokens.ToArray(), UhtTokenType.EndOfDefault);
										parsed = property.SanitizeDefaultValue(borrowedReader.Reader, builder) && borrowedReader.Reader.IsEOF;
										if (parsed)
										{
											MetaData.Add(key, builder.ToString());
										}
									}
									catch (Exception)
									{
										// Ignore the exception for now
									}

									if (!parsed)
									{
										StringView defaultValueText = new(HeaderFile.Data, property.DefaultValueTokens.First().InputStartPos,
											property.DefaultValueTokens.Last().InputEndPos - property.DefaultValueTokens.First().InputStartPos);
										property.LogError($"C++ Default parameter not parsed: {property.SourceName} '{defaultValueText}'");
									}
								}
							}
						}
					}
					break;

				case UhtResolvePhase.Final:
					_baseOverrideFunction = GetBaseOverriddenFunction();

					if (FunctionFlags.HasAnyFlags(EFunctionFlags.Native) &&
						!FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.CustomThunk) &&
						CppImplName != SourceName)
					{
						if (TryGetOuterDeclaration(CppImplName, out UhtFoundDeclaration declaration))
						{
							FunctionExportFlags |= UhtFunctionExportFlags.ImplFound;
							if (declaration.IsVirtual)
							{
								FunctionExportFlags |= UhtFunctionExportFlags.ImplVirtual;
							}
						}
						if (TryGetOuterDeclaration(CppValidationImplName, out declaration))
						{
							FunctionExportFlags |= UhtFunctionExportFlags.ValidationImplFound;
							if (declaration.IsVirtual)
							{
								FunctionExportFlags |= UhtFunctionExportFlags.ValidationImplVirtual;
							}
						}
					}

					// Functions of partials are registered on their owner class, so they follow the same rules as functions of the class
					if (Outer is UhtClass or UhtPartial)
					{
						// If the function has already been marked as blueprint pure, don't bother.  This is important to being
						// able to detect interfaces where the value has been specified.
						if (FunctionType == UhtFunctionType.Function && FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.DeclaredConst) && !FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintPure))
						{
							// @todo: the presence of const and one or more outputs does not guarantee that there are
							// no side effects. On GCC and clang we could use __attribute__((pure)) or __attribute__((const))
							// or we could just rely on the use marking things BlueprintPure. Either way, checking the C++
							// const identifier to determine purity is not desirable. We should remove the following logic:

							// If its a const BlueprintCallable function with some sort of output and is not being marked as an BlueprintPure=false function, mark it as BlueprintPure as well
							if (HasAnyOutputs && FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintCallable) &&
								!FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ForceBlueprintImpure))
							{
								FunctionFlags |= EFunctionFlags.BlueprintPure;
								FunctionExportFlags |= UhtFunctionExportFlags.AutoBlueprintPure; // Disable error for pure being set
							}
						}
					}

					foreach (UhtType type in Children)
					{
						if (type is not UhtProperty property)
						{
							continue;
						}

						if (property.PropertyFlags.HasExactFlags(EPropertyFlags.OutParm | EPropertyFlags.ReturnParm, EPropertyFlags.OutParm))
						{
							FunctionFlags |= EFunctionFlags.HasOutParms;
						}
						// The following code is only performed on functions in a class or a partial of one.
						if (property is UhtStructProperty structProperty && (Outer is UhtClass or UhtPartial))
						{
							if (structProperty.ScriptStruct.HasDefaults)
							{
								FunctionFlags |= EFunctionFlags.HasDefaults;
							}
						}
					}

					// Verse can generate a verse name that matches the engine name when the method contains no arguments.  For suspends
					// methods, the BPVM then finds the UE function by that name and uses it as its own function: as the autogenerated
					// update function of a verse callable method, or as the task init function of a native callable method (implemented
					// in Verse), which needs the BPVM's coroutine parameters.  By adjusting the engine name, we avoid the conflict.
					// For clarity, all suspends functions will have the suffix.
					if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends))
					{
						EngineName = $"{SourceName}__Suspends__";
					}
					break;
			}
		}
		#endregion

		#region Validation support
		/// <inheritdoc/>
		protected override UhtValidationOptions Validate(UhtValidationOptions options)
		{
			options = base.Validate(options);

			ValidateSpecifierFlags();

			if (DefineScope.HasAnyFlags(UhtDefineScope.Tests) && Outer is UhtClass && !Outer.DefineScope.HasAnyFlags(UhtDefineScope.Tests))
			{
				this.LogError($"Functions are not supported within a {UhtNames.WithTests} scope.");
			}

			// Some parameter test are optionally done
			bool checkForBlueprint = false;

			// Function type specific validation
			switch (FunctionType)
			{
				case UhtFunctionType.Function:

					// Get the owner class
					UhtClass? ownerClass = OuterOwnerObject as UhtClass;

					if (FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintPure) && ownerClass != null &&
						ownerClass.ClassFlags.HasAnyFlags(EClassFlags.Interface) &&
						!FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.AutoBlueprintPure))
					{
						this.LogError("BlueprintPure specifier is not allowed for interface functions");
					}

					// If this function is blueprint callable or blueprint pure, require a category 
					if (FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintCallable | EFunctionFlags.BlueprintPure))
					{
						bool blueprintAccessor = MetaData.ContainsKey(UhtNames.BlueprintSetter) || MetaData.ContainsKey(UhtNames.BlueprintGetter);
						bool hasMenuCategory = MetaData.ContainsKey(UhtNames.Category);
						bool internalOnly = MetaData.GetBoolean(UhtNames.BlueprintInternalUseOnly);

						if (!hasMenuCategory && !internalOnly && !Deprecated && !blueprintAccessor)
						{
							// To allow for quick iteration, don't enforce the requirement that game functions have to be categorized
							if (Module.IsPartOfEngine)
							{
								this.LogError("An explicit Category specifier is required for Blueprint accessible functions in an Engine module.");
							}
						}
					}

					// Process the virtual-ness
					if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.Virtual))
					{

						// if this is a BlueprintNativeEvent or BlueprintImplementableEvent in an interface, make sure it's not "virtual"
						if (FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintEvent))
						{
							if (ownerClass != null && ownerClass.ClassFlags.HasAnyFlags(EClassFlags.Interface))
							{
								this.LogError("BlueprintImplementableEvents in Interfaces must not be declared 'virtual'");
							}

							// if this is a BlueprintNativeEvent, make sure it's not "virtual"
							else if (FunctionFlags.HasAnyFlags(EFunctionFlags.Native))
							{
								this.LogError("BlueprintNativeEvent functions must be non-virtual.");
							}
							else
							{
								this.LogWarning("BlueprintImplementableEvents should not be virtual. Use BlueprintNativeEvent instead.");
							}
						}
					}
					else
					{
						// if this is a function in an Interface, it must be marked 'virtual' unless it's an event
						if (ownerClass != null && ownerClass.ClassFlags.HasAnyFlags(EClassFlags.Interface) && !FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintEvent))
						{
							this.LogError("Interface functions that are not BlueprintImplementableEvents must be declared 'virtual'");
						}
					}

					// This is a final (prebinding, non-overridable) function
					if (FunctionFlags.HasAnyFlags(EFunctionFlags.Final) || FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.Final))
					{
						if (ownerClass != null && ownerClass.ClassFlags.HasAnyFlags(EClassFlags.Interface))
						{
							this.LogError("Interface functions cannot be declared 'final'");
						}
						else if (FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintEvent) && !FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.AutoFinal))
						{
							this.LogError("Blueprint events cannot be declared 'final'");
						}
					}

					if (FunctionFlags.HasAnyFlags(EFunctionFlags.RequiredAPI) &&
						ownerClass != null && ownerClass.ClassFlags.HasAnyFlags(EClassFlags.RequiredAPI))
					{
						this.LogError($"API must not be used on methods of a class that is marked with an API itself.");
					}

					// Make sure that blueprint pure functions have some type of output
					if (FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintPure) && !HasAnyOutputs)
					{
						this.LogError("BlueprintPure specifier is not allowed for functions with no return value and no output parameters.");
					}

					if (FunctionFlags.HasExactFlags(EFunctionFlags.Net | EFunctionFlags.NetRequest | EFunctionFlags.NetResponse, EFunctionFlags.Net) && ReturnProperty != null)
					{
						this.LogError("Replicated functions can't have return values");
					}

					checkForBlueprint = FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintCallable | EFunctionFlags.BlueprintEvent);

					if (!IsVerseField)
					{
						if (Outer is UhtStruct outerStruct)
						{
							UhtStruct? outerSuperStruct = outerStruct.SuperStruct;
							if (outerSuperStruct != null)
							{
								// We use the engine name as the find option for a caseless compare.
								UhtType? overriddenFunction = outerSuperStruct.FindEngineType(UhtFindOptions.Function, SourceName);
								if (overriddenFunction != null)
								{
									// Native function overrides should be done in CPP text, not in a UFUNCTION() declaration (you can't change flags, and it'd otherwise be a burden to keep them identical)
									this.LogError(
										$"Override of UFUNCTION '{SourceName}' in parent '{overriddenFunction.Outer?.SourceName}' cannot have a UFUNCTION() declaration above it; it will use the same parameters as the original declaration.");
								}
							}
						}
					}

					// Make sure that the replication flags set on an overridden function match the parent function
					UhtFunction? superFunction = SuperFunction;
					if (superFunction != null)
					{
						if ((FunctionFlags & EFunctionFlags.NetFuncFlags) != (superFunction.FunctionFlags & EFunctionFlags.NetFuncFlags))
						{
							this.LogError($"Overridden function '{SourceName}' cannot specify different replication flags when overriding a function.");
						}
					}

					// if this function is an RPC in state scope, verify that it is an override
					// this is required because the networking code only checks the class for RPCs when initializing network data, not any states within it
					// Partials are merged into their owner class, so their RPCs are found when the owner is initialized
					if (FunctionFlags.HasAnyFlags(EFunctionFlags.Net) && superFunction == null && Outer is not UhtClass and not UhtPartial)
					{
						this.LogError($"Function '{SourceName}' base implementation of RPCs cannot be in a state. Add a stub outside state scope.");
					}

					// Check implemented RPC functions
					if (CppImplName != EngineName &&
						!FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.CustomThunk) &&
						ownerClass != null && ownerClass!.GeneratedCodeVersion > EGeneratedCodeVersion.V1)
					{
						bool isNative = FunctionFlags.HasAnyFlags(EFunctionFlags.Native);
						bool isNet = FunctionFlags.HasAnyFlags(EFunctionFlags.Net);
						bool isNetValidate = FunctionFlags.HasAnyFlags(EFunctionFlags.NetValidate);
						bool isNetResponse = FunctionFlags.HasAnyFlags(EFunctionFlags.NetResponse);
						bool isBlueprintEvent = FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintEvent);

						bool needsImplementation = (isNet && !isNetResponse) || isBlueprintEvent || isNative;
						bool needsValidate = (isNative || isNet) && !isNetResponse && isNetValidate;

						bool hasImplementation = FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ImplFound);
						bool hasValidate = FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ValidationImplFound);
						bool hasVirtualImplementation = FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ImplVirtual);
						bool hasVirtualValidate = FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ValidationImplVirtual);

						if (needsImplementation || needsValidate)
						{
							// Check if functions are missing.
							if (needsImplementation && !hasImplementation)
							{
								LogRpcFunctionError(false, CppImplName);
							}

							if (needsValidate && !hasValidate)
							{
								LogRpcFunctionError(false, CppValidationImplName);
							}

							// If all needed functions are declared, check if they have virtual specifiers.
							// Partial implementations are called on the partial type directly, so they only need to be virtual when an overriding partial replaces them,
							// which UhtPartial validates
							bool needsVirtual = Outer is not UhtPartial;
							if (needsVirtual && needsImplementation && hasImplementation && !hasVirtualImplementation)
							{
								LogRpcFunctionError(true, CppImplName);
							}

							if (needsVirtual && needsValidate && hasValidate && !hasVirtualValidate)
							{
								LogRpcFunctionError(true, CppValidationImplName);
							}
						}
					}

					// Validate field notify
					if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.FieldNotify))
					{
						if (ownerClass == null)
						{
							this.LogError($"FieldNotify function '{SourceName}' are only valid as UClass member function.");
						}

						if (ParameterProperties.Length != 0)
						{
							this.LogError($"FieldNotify function '{SourceName}' must not have parameters.");
						}

						if (ReturnProperty == null)
						{
							this.LogError($"FieldNotify function '{SourceName}' must return a value.");
						}

						if (FunctionFlags.HasAnyFlags(EFunctionFlags.Event))
						{
							this.LogError($"FieldNotify function '{SourceName}' cannot be a blueprint event.");
						}

						if (!FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintPure))
						{
							this.LogError($"FieldNotify function '{SourceName}' must be pure.");
						}
					}

					// Verse validations
					if (IsVerseField)
					{
						// Functions with an incomplete result take the result as the last argument, which must be passed by non-const
						// reference so the function can write the result (see VerseIncompleteResultArgument).  A function returning
						// EVerseNativeCallResult must have the argument.
						UhtProperty? incompleteResultArgument = VerseIncompleteResultArgument;
						if (Session.IsIncompleteReturn(ReturnProperty) && !FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends) &&
							(incompleteResultArgument == null || incompleteResultArgument.RefQualifier != UhtPropertyRefQualifier.NonConstRef))
						{
							this.LogError($"Verse function '{SourceName}' returns 'EVerseNativeCallResult' and must take the result as a last argument passed by non-const reference");
						}
						UhtProperty? resultProperty = incompleteResultArgument ?? ReturnProperty;

						if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseDecides))
						{
							UhtProperty? returnProperty = resultProperty;
							if (returnProperty == null || returnProperty is not UhtOptionalProperty)
							{
								this.LogError($"Verse function '{SourceName}' marked as 'decides' must have a 'TOptional<...>' return value");
							}
						}

						if (ownerClass != null && !ownerClass.IsVerseField)
						{
							this.LogError($"Function '{SourceName}' is marked as a Verse function but appears in a class that isn't a Verse class");
						}

						if (ownerClass != null && !FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseNativeCallable | UhtFunctionExportFlags.VerseCallable))
						{
							this.LogError($"Verse function '{SourceName}' must either be marked as NativeCallable or VerseCallable");
						}
					}
					break;

				case UhtFunctionType.Delegate:
				case UhtFunctionType.SparseDelegate:

					// Disable shadow checks for delegates
					options &= ~UhtValidationOptions.Shadowing;
					break;
			}

			// Do a more generic validation of the arguments
			foreach (UhtProperty property in Properties)
			{
				// This code is technically incorrect but here for compatibility reasons.  Container types (TObjectPtr, TArray, etc...) should have the 
				// const on the inside of the template arguments but it places the const on the outside which isn't correct.  This needs to be addressed
				// in any updates to the type parser.  See EGetVarTypeOptions::NoAutoConst for the parser side of the problem.
				if (!property.PropertyFlags.HasAnyFlags(EPropertyFlags.ConstParm) && property.MustBeConstArgument(out UhtType? errorType))
				{
					if (property.PropertyFlags.HasAnyFlags(EPropertyFlags.ReturnParm))
					{
						property.LogError($"Return value must be 'const' since '{errorType.SourceName}' is marked 'const'");
					}
					else
					{
						property.LogError($"Argument '{property.SourceName}' must be 'const' since '{errorType.SourceName}' is marked 'const'");
					}
				}

				// Due to structures that might not be fully parsed at parse time, do blueprint validation here
				if (checkForBlueprint)
				{
					if (property.IsStaticArray)
					{
						this.LogError($"Static array cannot be exposed to blueprint. Function: {SourceName} Parameter {property.SourceName}");
					}
					if (!property.PropertyCaps.HasAnyFlags(UhtPropertyCaps.IsParameterSupportedByBlueprint))
					{
						this.LogError($"Type '{property.TypeText.UserFacingDecl}' is not supported by blueprint. Function:  {SourceName} Parameter {property.SourceName}");
					}
				}
			}

			if (!Deprecated)
			{
				options |= UhtValidationOptions.Deprecated;
			}
			else
			{
				options &= ~UhtValidationOptions.Deprecated;
			}
			return options;
		}

		private void LogRpcFunctionError(bool virtualError, string functionName)
		{
			StringBuilder builder = new();

			if (virtualError)
			{
				builder.Append("Declared function \"");
			}
			else
			{
				builder.Append($"Function {SourceName} was marked as ");
				if (FunctionFlags.HasAnyFlags(EFunctionFlags.Native))
				{
					builder.Append("Native, ");
				}
				if (FunctionFlags.HasAnyFlags(EFunctionFlags.Net))
				{
					builder.Append("Net, ");
				}
				if (FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintEvent))
				{
					builder.Append("BlueprintEvent, ");
				}
				if (FunctionFlags.HasAnyFlags(EFunctionFlags.NetValidate))
				{
					builder.Append("NetValidate, ");
				}
				builder.Length -= 2;
				builder.Append(". Declare function \"virtual ");
			}

			UhtProperty? returnType = ReturnProperty;
			if (returnType != null)
			{
				builder.Append($"{returnType.TypeText.EventFunctionArgOrRetVal} ");
			}
			else
			{
				builder.Append("void ");
			}

			builder.Append($"{Outer!.SourceName}::{functionName}(");

			UhtFirstAppend firstAppend = new(builder);
			foreach (UhtProperty property in ParameterProperties.Span)
			{
				firstAppend.AppendNotFirst(", ");
				builder.Append($"{property.GetFullDecl(UhtPropertyTextType.EventFunctionArgOrRetVal, true)}");
			}

			builder.Append(')');
			if (FunctionFlags.HasAnyFlags(EFunctionFlags.Const))
			{
				builder.Append(" const");
			}

			if (virtualError)
			{
				builder.Append("\" is not marked as virtual.");
			}
			else
			{
				builder.Append('\"');
			}
			this.LogError(builder.ToString());
		}

		private void ValidateSpecifierFlags()
		{
			if (FunctionFlags.HasAnyFlags(EFunctionFlags.Net))
			{
				if (FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintEvent | EFunctionFlags.Exec))
				{
					this.LogError("Replicated functions can not be blueprint events or exec");
				}

				bool isNetService = FunctionFlags.HasAnyFlags(EFunctionFlags.NetRequest | EFunctionFlags.NetResponse);
				bool isNetReliable = FunctionFlags.HasAnyFlags(EFunctionFlags.NetReliable);

				if (FunctionFlags.HasAnyFlags(EFunctionFlags.Static))
				{
					this.LogError("Static functions can't be replicated");
				}

				if (!isNetReliable && !FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.Unreliable) && !isNetService)
				{
					this.LogError("Replicated function: 'reliable' or 'unreliable' is required");
				}

				if (isNetReliable && FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.Unreliable) && !isNetService)
				{
					this.LogError("'reliable' and 'unreliable' are mutually exclusive");
				}
			}
			else if (FunctionFlags.HasAnyFlags(EFunctionFlags.NetReliable))
			{
				this.LogError("'reliable' specified without 'client' or 'server'");
			}
			else if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.Unreliable))
			{
				this.LogError("'unreliable' specified without 'client' or 'server'");
			}

			if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.SealedEvent) && !FunctionFlags.HasAnyFlags(EFunctionFlags.Event))
			{
				this.LogError("SealedEvent may only be used on events");
			}

			if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.SealedEvent) && FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintEvent))
			{
				this.LogError("SealedEvent cannot be used on Blueprint events");
			}

			if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.ForceBlueprintImpure) && FunctionFlags.HasAnyFlags(EFunctionFlags.BlueprintPure))
			{
				this.LogError("BlueprintPure (or BlueprintPure=true) and BlueprintPure=false should not both appear on the same function, they are mutually exclusive");
			}
		}

		/// <inheritdoc/>
		protected override void ValidateDocumentationPolicy(UhtDocumentationPolicy policy)
		{
			if (FunctionType != UhtFunctionType.Function)
			{
				return;
			}

			// Get the owner class
			UhtClass? ownerClass = OuterOwnerObject as UhtClass;

			if (policy.FunctionToolTipsRequired)
			{
				if (!MetaData.ContainsKey(UhtNames.ToolTip))
				{
					this.LogError($"Function '{ownerClass?.SourceName}::{SourceName}' does not provide a tooltip / comment (DocumentationPolicy).");
				}
			}

			if (policy.ParameterToolTipsRequired)
			{
				if (!MetaData.ContainsKey(UhtNames.Comment))
				{
					this.LogError($"Function '{ownerClass?.SourceName}::{SourceName}' does not provide a comment (DocumentationPolicy).");
				}

				Dictionary<StringView, StringView> paramToolTips = GetParameterToolTipsFromFunctionComment(MetaData.GetValueOrDefault(UhtNames.Comment));
				bool hasAnyParamToolTips = paramToolTips.Count > 1 || (paramToolTips.Count == 1 && !paramToolTips.ContainsKey(UhtNames.ReturnValue));

				// only apply the validation for parameter tooltips if a function has any @param statements at all.
				if (hasAnyParamToolTips)
				{
					// ensure each parameter has a tooltip
					HashSet<StringView> existingFields = new(StringViewComparer.OrdinalIgnoreCase);
					foreach (UhtType parameter in ParameterProperties.Span)
					{
						existingFields.Add(parameter.SourceName);
						if (!paramToolTips.ContainsKey(parameter.SourceName))
						{
							this.LogError($"Function '{ownerClass?.SourceName}::{SourceName}' doesn't provide a tooltip for parameter '{parameter.SourceName}' (DocumentationPolicy).");
						}
					}

					// ensure we don't have parameter tooltips for parameters that don't exist
					foreach (KeyValuePair<StringView, StringView> kvp in paramToolTips)
					{
						if (kvp.Key == UhtNames.ReturnValue)
						{
							continue;
						}

						if (!existingFields.Contains(kvp.Key))
						{
							this.LogError($"Function '{ownerClass?.SourceName}::{SourceName}' provides a tooltip for an unknown parameter '{kvp.Key}'");
						}
					}

					// check for duplicate tooltips
					Dictionary<StringView, StringView> toolTipToParam = new(StringViewComparer.OrdinalIgnoreCase);
					foreach (KeyValuePair<StringView, StringView> kvp in paramToolTips)
					{
						if (kvp.Key == UhtNames.ReturnValue)
						{
							continue;
						}

						if (toolTipToParam.TryGetValue(kvp.Value, out StringView existing))
						{
							this.LogError($"Function '{ownerClass?.SourceName}::{SourceName}' uses identical tooltips for parameters '{kvp.Key}' and '{existing}' (DocumentationPolicy).");
						}
						else
						{
							toolTipToParam.Add(kvp.Value, kvp.Key);
						}
					}
				}
			}
		}

		/// <summary>
		/// Add a parameter tooltip to the collection
		/// </summary>
		/// <param name="name">Name of the parameter</param>
		/// <param name="text">Text of the parameter tooltip</param>
		/// <param name="paramMap">Parameter map to add the tooltip</param>
		private static void AddParameterToolTip(StringView name, StringView text, Dictionary<StringView, StringView> paramMap)
		{
			paramMap.TryAdd(name, new StringView(UhtFCString.TabsToSpaces(text.Memory.Trim(), 4, false)));
		}

		/// <summary>
		/// Add a parameter tooltip to the collection where the name of the parameter is the first word of the line
		/// </summary>
		/// <param name="text">Text of the parameter tooltip</param>
		/// <param name="paramMap">Parameter map to add the tooltip</param>
		private static void AddParameterToolTip(StringView text, Dictionary<StringView, StringView> paramMap)
		{
			ReadOnlyMemory<char> trimmed = text.Memory.Trim();
			int nameEnd = trimmed.Span.IndexOf(' ');
			if (nameEnd >= 0)
			{
				AddParameterToolTip(new StringView(trimmed, 0, nameEnd), new StringView(trimmed, nameEnd + 1), paramMap);
			}
		}

		/// <summary>
		/// Parse the function comment looking for parameter documentation.
		/// </summary>
		/// <param name="input">The function input comment</param>
		/// <returns>Dictionary of parameter names and the documentation.  The return value will have a name of "ReturnValue"</returns>
		private static Dictionary<StringView, StringView> GetParameterToolTipsFromFunctionComment(StringView input)
		{
			const string ParamTag = "@param";
			const string ReturnTag = "@return";

			Dictionary<StringView, StringView> paramMap = new(StringViewComparer.OrdinalIgnoreCase);

			// Loop until we are out of text
			while (input.Length > 0)
			{

				// Extract the line
				StringView line = input;
				int lineEnd = input.Span.IndexOf('\n');
				if (lineEnd >= 0)
				{
					line = new StringView(input, 0, lineEnd);
					input = new StringView(input, lineEnd + 1);
				}
				else
				{
					input = new StringView();
				}

				// If this is a parameter, invoke the method to extract the name first
				int paramStart = line.Span.IndexOf(ParamTag, StringComparison.OrdinalIgnoreCase);
				if (paramStart >= 0)
				{
					AddParameterToolTip(new StringView(line, paramStart + ParamTag.Length), paramMap);
					continue;
				}

				// If this is the return value, we have a known name.  Invoke the method where we already know the name
				paramStart = line.Span.IndexOf(ReturnTag, StringComparison.OrdinalIgnoreCase);
				if (paramStart >= 0)
				{
					AddParameterToolTip(new StringView(UhtNames.ReturnValue), new StringView(line, paramStart + ReturnTag.Length), paramMap);
				}
			}

			return paramMap;
		}
		#endregion

		/// <inheritdoc/>
		public override int AssignAutoGeneratedLineNumbers(int lineNumber)
		{
			lineNumber = base.AssignAutoGeneratedLineNumbers(lineNumber);
			MacroLineNumber = lineNumber++;
			return lineNumber;
		}

		/// <inheritdoc/>
		public override void CollectReferences(IUhtReferenceCollector collector)
		{
			if (FunctionType != UhtFunctionType.Function)
			{
				collector.AddExportType(this);
				collector.AddSingleton(this);
				collector.AddDeclaration(this);
				collector.AddObjectReference(this, UhtSingletonType.Registered);
				collector.AddObjectReference(Package, UhtSingletonType.Registered);
			}
			foreach (UhtType child in Children)
			{
				child.CollectReferences(collector);
			}

			switch (FunctionType)
			{
				case UhtFunctionType.Function:
					collector.AddObjectReference(Session.UFunction, UhtSingletonType.ConstInit);
					collector.AddObjectReference(this, UhtSingletonType.ConstInit);
					collector.AddObjectReference(Package, UhtSingletonType.ConstInit);
					break;
				case UhtFunctionType.Delegate:
					collector.AddObjectReference(Session.UDelegateFunction, UhtSingletonType.ConstInit);
					break;
				case UhtFunctionType.SparseDelegate:
					collector.AddObjectReference(Session.USparseDelegateFunction, UhtSingletonType.ConstInit);
					break;
				default:
					break;
			}
		}

		/// <inheritdoc/>
		public override void CollectHeaders(UhtHeaders headers, UhtPropertyHeaderMode mode)
		{
			if (!FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.CppStatic) && FunctionFlags.HasAnyFlags(EFunctionFlags.NetValidate))
			{
				headers.CoreNet = true;
			}
			if (IsVerseField)
			{
				headers.HasVerseFunction = true;
			}
			if (FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseSuspends))
			{
				headers.VerseTaskCpp = true;
			}

			if (Outer is UhtStruct)
			{
				if (IsRpcFunction && ShouldExportFunction)
				{
					mode |= UhtPropertyHeaderMode.ClassPropertyClassReferences;
				}
				mode |= UhtPropertyHeaderMode.ObjectPropertyClassGCArgReferences;
			}
			base.CollectHeaders(headers, mode);
		}

		/// <summary>
		/// Return any property parse options based on the function's flags and type.
		/// </summary>
		/// <returns>Property parse options</returns>
		/// <exception cref="UhtIceException"></exception>
		protected internal UhtPropertyParseOptions GetPropertyParseOptions() => GetPropertyParseOptions(FunctionType, FunctionFlags);

		/// <summary>
		/// Return any property parse options based on the function's flags and type.
		/// </summary>
		/// <param name="functionType">Type of function</param>
		/// <param name="functionFlags">Function flags</param>
		/// <returns>Property parse options</returns>
		/// <exception cref="UhtIceException"></exception>
		public static UhtPropertyParseOptions GetPropertyParseOptions(UhtFunctionType functionType, EFunctionFlags functionFlags)
		{
			// We never add the return value 
			switch (functionType)
			{
				case UhtFunctionType.Delegate:
				case UhtFunctionType.SparseDelegate:
					return UhtPropertyParseOptions.None;

				case UhtFunctionType.Function:
					UhtPropertyParseOptions options = UhtPropertyParseOptions.None;
					if (functionFlags.HasAllFlags(EFunctionFlags.BlueprintEvent | EFunctionFlags.Native))
					{
						options |= UhtPropertyParseOptions.NoAutoConst;
					}
					return options;

				default:
					throw new UhtIceException("Unknown enumeration value");
			}
		}

		private UhtFunction? GetBaseOverriddenFunction()
		{
			if (!IsVerseField || !FunctionExportFlags.HasAnyFlags(UhtFunctionExportFlags.VerseOverride))
			{
				return null;
			}

			HashSet<UhtClass> scannedInterfaces = [];
			UhtFunction? found = GetBaseOverriddenFunction(Outer as UhtClass, this, scannedInterfaces);
			if (found == null)
			{
				this.LogError($"The function \"{SourceName}\" is marked as override but no matching function was found in the base classes and/or interfaces");
			}
			return found;
		}

		private bool TryGetOuterDeclaration(string name, out UhtFoundDeclaration foundDeclaration)
		{
			switch (Outer)
			{
				case UhtClass classObj:
					return classObj.TryGetDeclaration(name, out foundDeclaration);
				case UhtPartial partial:
					return partial.TryGetDeclaration(name, out foundDeclaration);
				default:
					foundDeclaration = new UhtFoundDeclaration();
					return false;
			}
		}

		private static UhtFunction? GetBaseOverriddenFunction(UhtClass? classObj, UhtFunction functionToMatch, HashSet<UhtClass> scannedInterfaces)
		{
			if (classObj == null)
			{
				return null;
			}

			// Ignore if we aren't a verse class
			if (!classObj.IsVerseField)
			{
				return null;
			}

			// If we are about to scan an interface make sure we haven't already scanned it
			if (classObj.ClassType == UhtClassType.Interface)
			{
				if (!scannedInterfaces.Add(classObj))
				{
					return null;
				}
			}

			// Scan the Super
			UhtFunction? found = GetBaseOverriddenFunction(classObj.Super as UhtClass, functionToMatch, scannedInterfaces);
			if (found != null)
			{
				return found;
			}

			// Scan the other bases
			foreach (UhtClass baseObj in classObj.VerseInterfaces)
			{
				UhtClass interfaceObj = baseObj.ClassType == UhtClassType.NativeInterface ? baseObj.InterfaceClass : baseObj;
				found = GetBaseOverriddenFunction(interfaceObj, functionToMatch, scannedInterfaces);
				if (found != null)
				{
					return found;
				}
			}

			// If we are searching the function's outer, then just return null
			if (classObj == functionToMatch.Outer)
			{
				return null;
			}

			// Brute force lookup
			foreach (UhtFunction function in classObj.Functions)
			{
				if (function.VerseName != null && function.VerseName.StartsWith(functionToMatch.VerseName!, StringComparison.Ordinal))
				{
					if (function.VerseName.Length == functionToMatch.VerseName!.Length ||
						function.VerseName[functionToMatch.VerseName!.Length] == '(')
					{
						return function;
					}
				}
			}
			return null;
		}
	}

	static class UhtFunctionExtensionMethods
	{
		extension(IReadOnlyList<UhtProperty> properties)
		{
			/// <summary>
			/// True if the function has a return value.
			/// </summary>
			[JsonIgnore]
			public bool HasReturnProperty => properties.Count > 0 && properties[^1].PropertyFlags.HasAnyFlags(EPropertyFlags.ReturnParm);

			/// <summary>
			/// The return value property or null if the function doesn't have a return value
			/// </summary>
			[JsonIgnore]
			public UhtProperty? ReturnProperty => properties.HasReturnProperty ? properties[^1] : null;

			/// <summary>
			/// True if the function has parameters.
			/// </summary>
			[JsonIgnore]
			public bool HasParameters => properties.Count > 0 && !properties[0].PropertyFlags.HasAnyFlags(EPropertyFlags.ReturnParm);

			/// <summary>
			/// Return read only memory of all the function parameters
			/// </summary>
			[JsonIgnore]
			public ReadOnlyMemory<UhtProperty> ParameterProperties => new([.. properties], 0, properties.HasReturnProperty ? properties.Count - 1 : properties.Count);

			/// <summary>
			/// True if the function has any outputs including a return value
			/// </summary>
			[JsonIgnore]
			public bool HasAnyOutputs
			{
				get
				{
					foreach (UhtProperty property in properties)
					{
						if (property.PropertyFlags.HasAnyFlags(EPropertyFlags.ReturnParm | EPropertyFlags.OutParm))
						{
							return true;
						}
					}
					return false;
				}
			}
		}
	}
}
