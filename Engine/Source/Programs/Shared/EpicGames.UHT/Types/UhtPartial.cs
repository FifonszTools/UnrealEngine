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
	/// Represents an partial - a struct that extends a UObject-derived class with additional properties.
	/// Partials are similar to USTRUCTs but their properties are merged directly into the owner class.
	/// </summary>
	[UhtEngineClass]
	public partial class UhtPartial : UhtStruct
	{
		[UhtElement]
		private List<UhtDeclaration>? _declarations = null;

		/// <summary>
		/// Name of the class that this partial extends (e.g., "APlayerController")
		/// </summary>
		[UhtElement]
		public string OwnerClassName { get; set; } = String.Empty;

		/// <summary>
		/// Reference to the partial class (resolved during resolution phase)
		/// </summary>
		[JsonConverter(typeof(UhtNullableTypeSourceNameJsonConverter<UhtClass>))]
		public UhtClass? OwnerClass { get; set; } = null;

		/// <summary>
		/// Engine name of the owner class (e.g., "PlayerController"). Available during parsing, before the owner class is resolved.
		/// Computed on first use, since only members that need a default category ask for it.
		/// </summary>
		[JsonIgnore]
		public string OwnerEngineName => _ownerEngineName ??= UhtUtilities.GetEngineNameParts(OwnerClassName).EngineName.ToString();
		private string? _ownerEngineName = null;

		/// <summary>
		/// Partial of a base class of the owner that this partial derives from and is constructed in place of (resolved during resolution phase)
		/// </summary>
		[JsonConverter(typeof(UhtNullableTypeSourceNameJsonConverter<UhtPartial>))]
		public UhtPartial? BasePartial { get; set; } = null;

		/// <summary>
		/// Interfaces implemented by the partial itself
		/// </summary>
		[JsonIgnore]
		public IEnumerable<UhtClass> Interfaces => Bases.OfType<UhtClass>();

		/// <summary>
		/// True if the partial or one of the partials it derives from declares BeginDestroy
		/// </summary>
		[JsonIgnore]
		public bool HasBeginDestroyInHierarchy => HasBeginDestroy || (BasePartial != null && BasePartial.HasBeginDestroyInHierarchy);

		/// <summary>
		/// True if the partial declares CreateDefaultSubobjects
		/// </summary>
		[JsonIgnore]
		public bool HasCreateDefaultSubobjects => TryGetDeclaration("CreateDefaultSubobjects", out _);

		/// <summary>
		/// True if the partial or one of the partials it derives from declares CreateDefaultSubobjects
		/// </summary>
		[JsonIgnore]
		public bool HasCreateDefaultSubobjectsInHierarchy => HasCreateDefaultSubobjects || (BasePartial != null && BasePartial.HasCreateDefaultSubobjectsInHierarchy);

		/// <summary>
		/// True if the partial declares GetLifetimeReplicatedProps
		/// </summary>
		[JsonIgnore]
		public bool HasGetLifetimeReplicatedProps => TryGetDeclaration("GetLifetimeReplicatedProps", out _);

		/// <summary>
		/// True if the partial or one of the partials it derives from declares GetLifetimeReplicatedProps
		/// </summary>
		[JsonIgnore]
		public bool HasGetLifetimeReplicatedPropsInHierarchy => HasGetLifetimeReplicatedProps || (BasePartial != null && BasePartial.HasGetLifetimeReplicatedPropsInHierarchy);

		/// <summary>
		/// True if the partial declares PostInitProperties
		/// </summary>
		[JsonIgnore]
		public bool HasPostInitProperties => TryGetDeclaration("PostInitProperties", out _);

		/// <summary>
		/// True if the partial or one of the partials it derives from declares PostInitProperties
		/// </summary>
		[JsonIgnore]
		public bool HasPostInitPropertiesInHierarchy => HasPostInitProperties || (BasePartial != null && BasePartial.HasPostInitPropertiesInHierarchy);

		/// <summary>
		/// True if the partial declares PostLoad
		/// </summary>
		[JsonIgnore]
		public bool HasPostLoad => TryGetDeclaration("PostLoad", out _);

		/// <summary>
		/// True if the partial or one of the partials it derives from declares PostLoad
		/// </summary>
		[JsonIgnore]
		public bool HasPostLoadInHierarchy => HasPostLoad || (BasePartial != null && BasePartial.HasPostLoadInHierarchy);

		/// <summary>
		/// Functions of the owner that the owner forwards to its partials through UE::CoreUObject::Partials, with the define they only exist under
		/// (null when they exist in every build) and whether they are static, called without an object.
		/// Same order as the FPartialClass members in UObjectPartials.h, keep both in sync.
		/// </summary>
		public static IReadOnlyList<(string Name, string? Define, bool IsStatic)> ForwardedOwnerFunctions { get; } =
		[
			("Serialize", null, false),
			("PreSave", null, false),
			("GetAssetRegistryTags", null, false),
			("IsReadyForFinishDestroy", null, false),
			("BeginCacheForCookedPlatformData", UhtNames.WithEditor, false),
			("IsCachedCookedPlatformDataLoaded", UhtNames.WithEditor, false),
			("ClearCachedCookedPlatformData", UhtNames.WithEditor, false),
			("ClearAllCachedCookedPlatformData", UhtNames.WithEditor, false),
			("WillNeverCacheCookedPlatformDataAgain", UhtNames.WithEditor, false),
			("OnCookEvent", UhtNames.WithEditor, false),
			("PostEditChangeProperty", UhtNames.WithEditor, false),
			("PreEditChange", UhtNames.WithEditor, false),
			("PostEditUndo", UhtNames.WithEditor, false),
			("IsDataValid", UhtNames.WithEditor, false),
			("AppendToClassSchema", UhtNames.WithEditorOnlyData, true),
			("DeclareConstructClasses", UhtNames.WithEditorOnlyData, true),
		];

		/// <summary>
		/// True if the partial or one of the partials it derives from declares the function
		/// </summary>
		/// <param name="name">Name of the function</param>
		/// <returns>True if the function is declared, false if not</returns>
		public bool HasDeclarationInHierarchy(string name) => TryGetDeclaration(name, out _) || (BasePartial != null && BasePartial.HasDeclarationInHierarchy(name));

		/// <summary>
		/// Replicated properties of the partial, which are replicated as part of the owner class
		/// </summary>
		[JsonIgnore]
		public IEnumerable<UhtProperty> NetProperties => Properties.Where(p => p.PropertyFlags.HasAnyFlags(EPropertyFlags.Net));

		/// <summary>
		/// Line number where GENERATED_BODY macro was found
		/// </summary>
		[UhtElement]
		public int MacroDeclaredLineNumber { get; set; } = -1;

		/// <inheritdoc/>
		[JsonIgnore]
		public override UhtEngineType EngineType => UhtEngineType.ScriptStruct;

		/// <inheritdoc/>
		public override string EngineClassName => "Partial";

		/// <inheritdoc/>
		public override string EngineLinkClassName => "Partial";

		/// <inheritdoc/>
		[JsonIgnore]
		public override UhtClass? EngineClass => null; // Partials don't have a UClass equivalent

		/// <inheritdoc/>
		[JsonIgnore]
		public override string EngineNamePrefix => "F";

		/// <summary>
		/// Namespace export name for partials
		/// </summary>
		public string NamespaceExportName => Namespace.FullSourceName;

		/// <summary>
		/// Collection of functions and other declarations found in the partial
		/// </summary>
		[JsonIgnore]
		public IList<UhtDeclaration>? Declarations => _declarations;

		/// <summary>
		/// True if the partial declares BeginDestroy
		/// </summary>
		[JsonIgnore]
		public bool HasBeginDestroy => TryGetDeclaration("BeginDestroy", out _);

		/// <summary>
		/// The partial struct is exported with an API macro, so its members must not be exported one by one
		/// </summary>
		[UhtElement]
		public bool IsRequiredApi { get; set; }

		///<inheritdoc/>
		[JsonIgnore]
		protected override UhtSpecifierValidatorTable? SpecifierValidatorTable => Session.GetSpecifierValidatorTable(UhtTableNames.ScriptStruct);

		/// <summary>
		/// Construct a new partial
		/// </summary>
		/// <param name="headerFile">Header being parsed</param>
		/// <param name="namespaceObj">Namespace where the field was defined</param>
		/// <param name="outer">Outer type</param>
		/// <param name="lineNumber">Line number of the definition</param>
		public UhtPartial(UhtHeaderFile headerFile, UhtNamespace namespaceObj, UhtType outer, int lineNumber) : base(headerFile, namespaceObj, outer, lineNumber)
		{
		}

		/// <summary>
		/// The partial is inside #if WITH_EDITOR and the target isn't an editor target, so the partials it overrides can be in editor modules
		/// that the target doesn't have. Its checks against them run in editor targets
		/// </summary>
		private bool IsCheckedInEditorTargetsOnly => DefineScope.HasAnyFlags(UhtDefineScope.Editor) && !(Session.Manifest?.IsEditorTarget ?? true);

		#region Resolution support
		/// <inheritdoc/>
		protected override void ResolveSelf(UhtResolvePhase resolvePhase)
		{
			base.ResolveSelf(resolvePhase);

			switch (resolvePhase)
			{
				case UhtResolvePhase.Bind:
					BindBases(BaseIdentifiers, UhtFindOptions.Class);
					break;

				case UhtResolvePhase.Bases:
					// Resolve the owner class reference
					if (!String.IsNullOrEmpty(OwnerClassName))
					{
						OwnerClass = Session.SourceSymbolTable.FindType(Namespace, null, UhtFindOptions.Class, UhtTokenList.FromName(OwnerClassName)) as UhtClass;
						if (OwnerClass == null)
						{
							this.LogError($"Partial '{SourceName}' extends unknown class '{OwnerClassName}'");
						}
						else if (!OwnerClass.ClassFlags.HasAnyFlags(EClassFlags.Native))
						{
							this.LogError($"Partial '{SourceName}' can only extend native classes ('{OwnerClassName}' is not native)");
						}
						// The partial can be in another module than its owner class, as long as the modules are loaded together
						else
						{
							OwnerClass.AddPartial(this);
						}
					}
					break;

				case UhtResolvePhase.Properties:
					// Members of a partial are registered on the owner class, so apply the rules of a const owner class to them like the class
					// does to its own members. Classes inherit the flag from their super class during their bases phase, so it is only complete here.
					// Only classes take the Partial specifier, so the owner is always a class.
					if (OwnerClass != null && OwnerClass.ClassFlags.HasAnyFlags(EClassFlags.Const))
					{
						foreach (UhtType child in Children)
						{
							if (child is UhtProperty property)
							{
								// force members to be 'blueprint read only' if in a const class (before the properties are resolved)
								property.PropertyFlags |= EPropertyFlags.BlueprintReadOnly;
								property.PropertyExportFlags |= UhtPropertyExportFlags.ImpliedBlueprintPure;
							}
							else if (child is UhtFunction function && function.FunctionType == UhtFunctionType.Function)
							{
								// non-static functions in a const class must be const themselves
								function.FunctionFlags |= EFunctionFlags.Const;
							}
						}
					}

					// Resolve property types (convert UhtPreResolveProperty to actual property types)
					ResolveProperties(UhtPropertyParseOptions.AddModuleRelativePath);

					// Validate that partial properties are compatible with the Owner class
					if (OwnerClass != null)
					{
						// Classes inherit the flag from their super class during their bases phase, so it is only complete here.
						// Without it, the owner class neither lays out nor constructs its partials.
						if (!OwnerClass.ClassFlags.HasAnyFlags(EClassFlags.Partial))
						{
							this.LogError($"Partial '{SourceName}' extends '{OwnerClassName}', which must be declared UCLASS(Partial) or derive from a class that is");
						}

						// Partials cannot have base structs
						if (Super != null)
						{
							this.LogError($"Partial '{SourceName}' cannot have a base struct (partials cannot inherit from other partials or structs)");
						}

						// Partials can inherit native interfaces, which get registered on the owner class, or a partial of a base class
						// of the owner, which they override
						if (BaseIdentifiers != null && BaseIdentifiers.Count != Bases.Count && !IsCheckedInEditorTargetsOnly)
						{
							this.LogError($"Partial '{SourceName}' can only inherit from native interfaces declared with UINTERFACE, or from a partial of a base class of '{OwnerClassName}'");
						}
						for (int index = 0; index < Bases.Count; ++index)
						{
							UhtStruct baseObj = Bases[index];
							if (baseObj is UhtPartial basePartial)
							{
								if (index != 0)
								{
									this.LogError($"Partial '{SourceName}' must list the partial '{basePartial.SourceName}' it overrides as its first base");
								}
								else if (basePartial.OwnerClass == null || basePartial.OwnerClass == OwnerClass || !OwnerClass.IsChildOf(basePartial.OwnerClass))
								{
									this.LogError($"Partial '{SourceName}' can only derive from a partial of a base class of '{OwnerClassName}', '{basePartial.SourceName}' extends '{basePartial.OwnerClassName}'");
								}
								else
								{
									BasePartial = basePartial;

									// Overriding partials are constructed in the memory of the partial they override, so a class can only have one per base partial.
									// The partials are sorted by name, so of two overrides the one later by name reports it.
									foreach (UhtPartial partial in OwnerClass.GetPartials())
									{
										if (partial == this)
										{
											break;
										}
										if (partial.Bases.Count > 0 && partial.Bases[0] == basePartial)
										{
											this.LogError($"Partial '{SourceName}' overrides '{basePartial.SourceName}', which '{partial.SourceName}' already overrides");
											break;
										}
									}
								}
							}
							else if (baseObj is not UhtClass interfaceObj || interfaceObj.ClassType != UhtClassType.NativeInterface || interfaceObj.IsVerseField)
							{
								this.LogError($"Partial '{SourceName}' can only inherit from native interfaces, '{baseObj.SourceName}' is not one");
							}
							else
							{
								UhtStruct? implementer = FindInterfaceImplementer(interfaceObj);
								if (implementer != null)
								{
									this.LogError($"Partial '{SourceName}' implements '{baseObj.SourceName}' which '{implementer.SourceName}' already implements");
								}
							}
						}

						// Overriding partials share the memory of the partial they override, so they can't add data or interfaces of their own
						if (BasePartial != null)
						{
							if (Properties.Any())
							{
								this.LogError($"Partial '{SourceName}' overrides '{BasePartial.SourceName}' and can't declare properties");
							}
							if (Interfaces.Any())
							{
								this.LogError($"Partial '{SourceName}' overrides '{BasePartial.SourceName}' and can't implement interfaces, implement them on '{BasePartial.SourceName}' instead");
							}
						}

						// Validate that all properties are compatible
						foreach (UhtProperty property in Properties)
						{
							// Properties must have default constructors since they're constructed via placement new
							if (property.PropertyCategory == UhtPropertyCategory.RegularParameter)
							{
								this.LogError($"Partial '{SourceName}' property '{property.SourceName}' cannot be a parameter type");
							}
						}
					}
					break;

				case UhtResolvePhase.Final:
					// Getters and setters are member functions of the partial
					UhtClass.ResolveGetterSetters(Properties, Declarations);
					break;
			}
		}

		/// <summary>
		/// Find the owner class, a base class of it, or another partial of either that already implements the interface, an interface
		/// derived from it or one it derives from. GetInterfaceAddress returns the first implementation of the interface or a child of it,
		/// so only one of the two would be found. Of two partials of the same class, the one later by name reports it.
		/// </summary>
		/// <param name="interfaceObj">Interface implemented by this partial</param>
		/// <returns>The type implementing the interface or null if none does</returns>
		private UhtStruct? FindInterfaceImplementer(UhtClass interfaceObj)
		{
			for (UhtClass? classObj = OwnerClass; classObj != null; classObj = classObj.SuperClass)
			{
				if (ImplementsRelatedInterface(classObj, interfaceObj))
				{
					return classObj;
				}
				foreach (UhtPartial partial in classObj.GetPartials())
				{
					// The partials are sorted by name
					if (partial == this)
					{
						break;
					}
					if (ImplementsRelatedInterface(partial, interfaceObj))
					{
						return partial;
					}
				}
			}
			return null;
		}

		private bool ImplementsRelatedInterface(UhtStruct structObj, UhtClass interfaceObj)
		{
			foreach (UhtStruct baseObj in structObj.Bases)
			{
				// Every native interface derives from IInterface, so it isn't a collision
				if (baseObj is UhtClass baseClass && baseClass.ClassType == UhtClassType.NativeInterface && baseClass != Session.IInterface &&
					(baseClass.IsChildOf(interfaceObj) || interfaceObj.IsChildOf(baseClass)))
				{
					return true;
				}
			}
			return false;
		}
		#endregion

		#region Forward declaration support

		/// <inheritdoc/>
		public override StringBuilder AppendForwardDeclaration(StringBuilder builder)
		{
			return builder.Append($"struct {SourceName};");
		}

		#endregion

		#region Reference collection support

		/// <inheritdoc/>
		public override void CollectReferences(IUhtReferenceCollector collector)
		{
			// Note: Partials don't add declarations or object references for themselves
			// because they're plain structs, not UObjects with Z_Construct functions
			collector.AddForwardDeclaration(OwnerClass!);
			collector.AddObjectReference(OwnerClass, UhtSingletonType.Registered);

			// Implemented interfaces
			foreach (UhtClass interfaceObj in Interfaces)
			{
				collector.AddObjectReference(interfaceObj, UhtSingletonType.Unregistered);
			}

			foreach (UhtType child in Children)
			{
				child.CollectReferences(collector);
			}

			// Done at the end so any contained delegate functions are exported, and have their hashes, before the partial's properties reference them
			collector.AddExportType(this);
		}

		/// <inheritdoc/>
		public override void CollectHeaders(UhtHeaders headers, UhtPropertyHeaderMode mode)
		{
			headers.PartialCount++;
			headers.PartialPreSave |= HasDeclarationInHierarchy("PreSave");
			headers.PartialGetAssetRegistryTags |= HasDeclarationInHierarchy("GetAssetRegistryTags");
			base.CollectHeaders(headers, mode);
		}
		#endregion

		#region Declaration support

		/// <summary>
		/// Add a declaration to the partial (for functions and other declarations)
		/// </summary>
		/// <param name="compilerDirectives">Currently active compiler directives</param>
		/// <param name="tokens">List of declaration tokens</param>
		/// <param name="function">If parsed as part of a UFUNCTION, this will reference it</param>
		public void AddDeclaration(UhtCompilerDirective compilerDirectives, List<UhtToken> tokens, UhtFunction? function)
		{
			_declarations ??= [];
			_declarations.Add(new(compilerDirectives, [.. tokens], function));
		}

		/// <summary>
		/// Search the declarations for a possible declaration match with the given name
		/// </summary>
		/// <param name="name">Name to be located</param>
		/// <param name="foundDeclaration">Information about the matched declaration</param>
		/// <returns>True if a declaration was found with the name.</returns>
		public bool TryGetDeclaration(string name, out UhtFoundDeclaration foundDeclaration)
		{
			if (name.Length > 0 && _declarations != null)
			{
				foreach (UhtDeclaration declaration in _declarations)
				{
					if (declaration.FunctionName.Equals(name, StringComparison.Ordinal))
					{
						foundDeclaration = new UhtFoundDeclaration
						{
							CompilerDirectives = declaration.CompilerDirectives,
							Tokens = declaration.Tokens,
							NameTokenIndex = declaration.ArgumentListStart - 1,
							IsVirtual = declaration.IsVirtual,
						};
						return true;
					}
				}
			}
			foundDeclaration = new UhtFoundDeclaration();
			return false;
		}

		#endregion

		#region Validation support

		/// <inheritdoc/>
		protected override UhtValidationOptions Validate(UhtValidationOptions options)
		{
			options = base.Validate(options);

			// Validate that GENERATED_BODY was found
			if (MacroDeclaredLineNumber == -1)
			{
				this.LogError("Expected a GENERATED_BODY() at the start of the partial");
			}

			// Validate owner class is specified
			if (String.IsNullOrEmpty(OwnerClassName))
			{
				this.LogError("Partial must specify the class it extends via UPARTIAL(ClassName) macro");
			}

			if (OwnerClass != null)
			{
				ValidateProperties();
				ValidateConstructors();
				ValidateLifecycleFunctions();
				ValidateForwardedOverloads();
				ValidateOwnerVirtuals();
				if (BasePartial != null)
				{
					ValidateBasePartialOverrides();
				}
			}

			return options;
		}

		/// <summary>
		/// Native virtual functions of UObject, UObjectBaseUtility and UObjectBase, plus the static AddReferencedObjects and AppendToClassSchema that the class calls.
		/// UObject's declarations aren't parsed, so they can't be found in the declarations of the owner hierarchy.
		/// Keep in sync with Object.h, UObjectBaseUtility.h and UObjectBase.h, except the names in s_allowedOwnerVirtuals.
		/// </summary>
		private static readonly HashSet<string> s_objectVirtuals = new(StringComparer.Ordinal)
		{
			"AddReferencedObjects", "AppendToClassSchema", "AreNativePropertiesIdenticalTo", "BeginCacheForCookedPlatformData", "BuildSubobjectMapping", "CallRemoteFunction", "CanBeClusterRoot",
			"CanBeInCluster", "CanEditChange", "CheckDefaultSubobjectsInternal", "ClearAllCachedCookedPlatformData", "ClearCachedCookedPlatformData", "CollectSaveOverrides",
			"ConformSparseClassDataStruct", "CookAdditionalFilesOverride", "CreateCluster", "DeferredRegister", "ExportCustomProperties", "FactoryTransactionAnnotation",
			"FinishDestroy", "GetAdditionalAssetDataObjectsForCook", "GetAssetRegistryTagMetadata", "GetAssetRegistryTags", "GetConfigOverridePlatform", "GetDesc",
			"GetDetailedInfoInternal", "GetExporterName", "GetExtendedAssetRegistryTagsForSave", "GetFNameForStatID", "GetFunctionCallspace", "GetNativePropertyValues",
			"GetNetPushIdDynamic", "GetPreloadDependencies", "GetPrestreamPackages", "GetPrimaryAssetId", "GetReplicatedCustomConditionState", "GetResourceSizeEx",
			"GetRestoreForUObjectOverwrite", "GetSubobjectsWithStableNamesForNetworking", "GetVersePath", "HasNonEditorOnlyReferences", "ImplementsGetWorld", "ImportCustomProperties",
			"IsAsset", "IsCachedCookedPlatformDataLoaded", "IsCapturingAsRootObjectForTransaction", "IsDataValid", "IsEditorOnly", "IsFullNameStableForNetworking",
			"IsLocalizedResource", "IsMigrationRoot", "IsNameStableForNetworking", "IsPostLoadThreadSafe", "IsReadyForAsyncPostLoad", "IsReadyForFinishDestroy",
			"IsSafeForRootSet", "IsSelectedInEditor", "IsSupportedForNetworking", "LinkCompiledInPointerFields", "LoadedFromAnotherClass", "MarkAsEditorOnlySubobject",
			"Modify", "MoveDataToSparseClassDataStruct", "NeedsLoadForClient", "NeedsLoadForEditorGame", "NeedsLoadForServer", "NeedsLoadForTargetPlatform",
			"OnClusterMarkedAsPendingKill", "OnCookEvent", "OverrideConfigSection", "OverridePerObjectConfigSection", "PostCDOCompiled", "PostCDOContruct",
			"PostDuplicate", "PostEditChangeChainProperty", "PostEditChangeProperty", "PostEditImport", "PostEditUndo", "PostInitProperties",
			"PostLinkerChange", "PostLoad", "PostLoadSubobjects", "PostMigrate", "PostNetReceive", "PostReinitProperties",
			"PostReloadConfig", "PostRename", "PostRepNotifies", "PostSaveRoot", "PostSerializeDefaultObject", "PostTransacted",
			"PreDestroyFromReplication", "PreDuplicate", "PreEditChange", "PreEditUndo", "PreNetReceive", "PreSave",
			"PreSaveRoot", "ProcessConsoleExec", "ProcessEvent", "RegenerateClass", "RegisterDependencies", "RegisterReplicationFragments",
			"Rename", "ResolveSubobject", "Serialize", "SetNetPushIdDynamic", "ShutdownAfterError", "TagSubobjects",
			"ThreadedPostLoadAssetRegistryTagsOverride", "ValidateGeneratedRepEnums", "WillNeverCacheCookedPlatformDataAgain",
		};

		/// <summary>
		/// Owner virtual functions the runtime calls on the partials, and helpers commonly declared by partials that don't need to be called as overrides
		/// </summary>
		private static readonly HashSet<string> s_allowedOwnerVirtuals = new(StringComparer.Ordinal)
		{
			"BeginDestroy", "GetLifetimeReplicatedProps", "GetWorld", "PostInitProperties", "PostLoad",
		};

		/// <summary>
		/// Find a function of the owner class at runtime: one of the partial, the owner class hierarchy, or another partial of it
		/// </summary>
		/// <param name="name">Name of the function</param>
		/// <returns>The function or null if not found</returns>
		private UhtFunction? FindOwnerFunction(string name)
		{
			if (FindEngineType(UhtFindOptions.Function | UhtFindOptions.SelfOnly, name) is UhtFunction function)
			{
				return function;
			}
			if (OwnerClass == null)
			{
				return null;
			}
			if (OwnerClass.FindEngineType(UhtFindOptions.Function, name) is UhtFunction ownerFunction)
			{
				return ownerFunction;
			}

			// Functions of partials are added to their owner class, so the partials of the owner and its base classes have them too
			for (UhtClass? classObj = OwnerClass; classObj != null; classObj = classObj.SuperClass)
			{
				foreach (UhtPartial partial in classObj.GetPartials())
				{
					if (partial != this && partial.FindEngineType(UhtFindOptions.Function | UhtFindOptions.SelfOnly, name) is UhtFunction partialFunction)
					{
						return partialFunction;
					}
				}
			}
			return null;
		}

		private void ValidateProperties()
		{
			// The generated code of the owner class only knows about the partials in its own module
			bool crossModule = OwnerClass != null && Module != OwnerClass.Module;

			foreach (UhtProperty property in Properties)
			{
				if (crossModule)
				{
					// The owner class declares the net fields of the replicated properties of its partials
					if (property.PropertyFlags.HasAnyFlags(EPropertyFlags.Net))
					{
						property.LogError($"Partial '{SourceName}' property '{property.SourceName}' can't be replicated, '{OwnerClassName}' is in another module ('{OwnerClass!.Module.ShortName}'). Move the partial to that module");
					}

					// The owner class only becomes a config class through its own properties and the partials in its module
					if (property.PropertyFlags.HasAnyFlags(EPropertyFlags.Config) && !OwnerClass!.ClassFlags.HasAnyFlags(EClassFlags.Config))
					{
						property.LogError($"Partial '{SourceName}' property '{property.SourceName}' can't be a config property, '{OwnerClassName}' is in another module ('{OwnerClass.Module.ShortName}') and is not a config class. Move the partial to that module");
					}
				}

				// The net field indices of the owner class are the same in every target, so they can't depend on preprocessor blocks
				if (property.PropertyFlags.HasAnyFlags(EPropertyFlags.Net) && (DefineScope != UhtDefineScope.None || property.DefineScope != UhtDefineScope.None))
				{
					property.LogError($"Partial '{SourceName}' property '{property.SourceName}' can't be replicated inside a preprocessor block");
				}

				if (property.PropertyFlags.HasAnyFlags(EPropertyFlags.RepNotify))
				{
					string name = property.RepNotifyName ?? String.Empty;
					UhtClass.ValidateRepNotifyCallback(property, name, FindOwnerFunction(name));
				}

				if (property.PropertyFlags.HasAnyFlags(EPropertyFlags.BlueprintVisible))
				{
					if (property.MetaData.TryGetValue(UhtNames.BlueprintGetter, out string? getter) && getter.Length > 0)
					{
						UhtClass.ValidateBlueprintPropertyGetter(property, getter, FindOwnerFunction(getter));
					}

					if (!property.PropertyFlags.HasAnyFlags(EPropertyFlags.BlueprintReadOnly))
					{
						if (property.MetaData.TryGetValue(UhtNames.BlueprintSetter, out string? setter) && setter.Length > 0)
						{
							UhtClass.ValidateBlueprintPropertySetter(property, setter, FindOwnerFunction(setter));
						}
					}
				}

				// The accessors are member functions of the partial. Nothing generates them, so they have to be written
				if (property.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.GetterSpecifiedAuto | UhtPropertyExportFlags.SetterSpecifiedAuto))
				{
					property.LogError($"Partial '{SourceName}' property '{property.SourceName}' can't specify Getter=Auto or Setter=Auto, declare the accessor in the partial instead");
				}
				UhtClass.ValidateGetterSetterFound(property);

				// The owner class generates the field notifications, and it doesn't for partial properties yet
				if (property.PropertyExportFlags.HasAnyFlags(UhtPropertyExportFlags.FieldNotify))
				{
					property.LogError($"Partial '{SourceName}' property '{property.SourceName}' can't be FieldNotify, partials don't support field notifications");
				}
			}
		}

		private enum ObjectInitializerParameter
		{
			None,
			ConstReference,
			Unsupported,
		}

		/// <summary>
		/// How the argument list of the constructor takes an FObjectInitializer. The generated ConstructPartial can only pass the owner's initializer
		/// when the first parameter is a const reference to it and the others have default arguments. Only the argument list is checked, inline
		/// constructors record their body too
		/// </summary>
		private static ObjectInitializerParameter GetObjectInitializerParameter(UhtDeclaration declaration)
		{
			int objectInitializerIndex = -1;
			bool isConst = false;
			bool isReference = false;
			bool isPointer = false;
			int parameterIndex = 0;
			int requiredParameterCount = 0;
			int nestingLevel = 0;
			// Commas in template arguments don't separate parameters. The tokenizer doesn't merge >> so every > closes one level
			int templateNestingLevel = 0;
			for (int index = declaration.ArgumentListStart; index < declaration.Tokens.Length; ++index)
			{
				UhtToken token = declaration.Tokens[index];
				if (token.IsSymbol('('))
				{
					++nestingLevel;
				}
				else if (token.IsSymbol(')'))
				{
					if (--nestingLevel == 0)
					{
						requiredParameterCount = parameterIndex + 1;
						break;
					}
				}
				else if (token.IsSymbol('<'))
				{
					++templateNestingLevel;
				}
				else if (token.IsSymbol('>'))
				{
					templateNestingLevel = Math.Max(templateNestingLevel - 1, 0);
				}
				else if (token.IsSymbol('=') && nestingLevel == 1 && templateNestingLevel == 0)
				{
					// This parameter and the ones after it have default arguments, which can hold any expression
					requiredParameterCount = parameterIndex;
					break;
				}
				else if (token.IsSymbol(',') && nestingLevel == 1 && templateNestingLevel == 0)
				{
					++parameterIndex;
				}
				else if (token.IsIdentifier("FObjectInitializer"))
				{
					// Later parameters can be FObjectInitializer too, the first one decides how the initializer is passed
					if (objectInitializerIndex < 0)
					{
						objectInitializerIndex = parameterIndex;
					}
				}
				else if (parameterIndex == 0)
				{
					isConst |= token.IsIdentifier("const");
					isReference |= token.IsSymbol('&');
					isPointer |= token.IsSymbol('*');
				}
			}

			if (objectInitializerIndex < 0)
			{
				return ObjectInitializerParameter.None;
			}
			return objectInitializerIndex == 0 && requiredParameterCount <= 1 && isConst && isReference && !isPointer ? ObjectInitializerParameter.ConstReference : ObjectInitializerParameter.Unsupported;
		}

		private bool IsConstructor(UhtDeclaration declaration)
		{
			return declaration.ArgumentListStart > 0 && declaration.FunctionName.Equals(SourceName, StringComparison.Ordinal);
		}

		/// <summary>
		/// The generated ConstructPartial passes the owner's initializer as a const reference. Any other way of taking it either wouldn't compile or
		/// would silently fall back to the default constructor, even when there is one, so a constructor that takes an FObjectInitializer must accept it
		/// </summary>
		private void ValidateConstructors()
		{
			if (Declarations == null)
			{
				return;
			}

			foreach (UhtDeclaration declaration in Declarations)
			{
				if (IsConstructor(declaration) && GetObjectInitializerParameter(declaration) == ObjectInitializerParameter.Unsupported)
				{
					this.LogError(declaration.Tokens[0].InputLine, $"Partial '{SourceName}' constructor must take 'const FObjectInitializer&' as its first parameter, with default arguments for any others, to be passed the initializer of its owner");
				}
			}
		}

		/// <summary>
		/// Lifecycle functions that the generated wrappers call without arguments
		/// </summary>
		private static readonly string[] s_lifecycleFunctions = ["BeginDestroy", "PostInitProperties", "PostLoad"];

		/// <summary>
		/// The lifecycle functions are found by name, so a partial that only declares them with parameters, or CreateDefaultSubobjects without the
		/// FObjectInitializer, would fail to compile in the generated wrappers
		/// </summary>
		private void ValidateLifecycleFunctions()
		{
			if (Declarations == null)
			{
				return;
			}

			foreach (string name in s_lifecycleFunctions)
			{
				int lineWithParameters = -1;
				bool hasDeclarationWithoutParameters = false;
				foreach (UhtDeclaration declaration in Declarations)
				{
					if (declaration.ArgumentListStart > 0 && declaration.FunctionName.Equals(name, StringComparison.Ordinal))
					{
						int index = declaration.ArgumentListStart + 1;
						if (index < declaration.Tokens.Length && declaration.Tokens[index].IsIdentifier("void"))
						{
							++index;
						}
						if (index < declaration.Tokens.Length && declaration.Tokens[index].IsSymbol(')'))
						{
							hasDeclarationWithoutParameters = true;
						}
						else if (lineWithParameters < 0)
						{
							lineWithParameters = declaration.Tokens[0].InputLine;
						}
					}
				}
				if (lineWithParameters >= 0 && !hasDeclarationWithoutParameters)
				{
					this.LogError(lineWithParameters,$"Partial '{SourceName}' {name} must not take parameters, it is called by its owner's {name}");
				}
			}

			// CreateDefaultSubobjects is found by name too, and the generated wrapper passes it the owner's FObjectInitializer
			foreach (UhtDeclaration declaration in Declarations)
			{
				if (declaration.ArgumentListStart > 0 && declaration.FunctionName.Equals("CreateDefaultSubobjects", StringComparison.Ordinal) &&
					!IsFirstParameterConstReference(declaration, "FObjectInitializer"))
				{
					this.LogError(declaration.Tokens[0].InputLine, $"Partial '{SourceName}' CreateDefaultSubobjects must take the owner's 'const FObjectInitializer&', it is called when the owner's constructors have run");
				}
			}
		}

		/// <summary>
		/// Forwarded functions whose UObject virtual has overloads, with the type of the first parameter of the overload the owner forwards
		/// (empty for the overload without parameters)
		/// </summary>
		private static readonly Dictionary<string, string> s_forwardedOverloads = new(StringComparer.Ordinal)
		{
			{ "GetAssetRegistryTags", "FAssetRegistryTagsContext" },
			{ "PostEditUndo", "" },
			{ "PreEditChange", "FProperty" },
		};

		/// <summary>
		/// The forwarded functions are found by name, so a partial that only declares another overload of one would fail to compile in the
		/// generated wrapper, and the owner's forwarding would never call it
		/// </summary>
		private void ValidateForwardedOverloads()
		{
			if (Declarations == null)
			{
				return;
			}

			foreach ((string name, string parameterType) in s_forwardedOverloads)
			{
				int otherOverloadLine = -1;
				bool hasForwardedOverload = false;
				foreach (UhtDeclaration declaration in Declarations)
				{
					if (declaration.ArgumentListStart > 0 && declaration.FunctionName.Equals(name, StringComparison.Ordinal))
					{
						if (GetFirstParameterType(declaration).Equals(parameterType, StringComparison.Ordinal))
						{
							hasForwardedOverload = true;
						}
						else if (otherOverloadLine < 0)
						{
							otherOverloadLine = declaration.Tokens[0].InputLine;
						}
					}
				}
				if (otherOverloadLine >= 0 && !hasForwardedOverload)
				{
					string forwarded = parameterType.Length == 0 ? "without parameters" : $"taking {parameterType}";
					this.LogError(otherOverloadLine, $"Partial '{SourceName}' declares an overload of '{name}' that its owner can't forward through UE::CoreUObject::Partials, only the one {forwarded}");
				}
			}
		}

		/// <summary>
		/// Type name of the first parameter of a function declaration, skipping class, struct and const
		/// </summary>
		/// <param name="declaration">The function declaration</param>
		/// <returns>The type name, or an empty string when the function has no parameters</returns>
		private static string GetFirstParameterType(UhtDeclaration declaration)
		{
			for (int index = declaration.ArgumentListStart + 1; index < declaration.Tokens.Length; ++index)
			{
				UhtToken token = declaration.Tokens[index];
				if (token.IsIdentifier("class") || token.IsIdentifier("struct") || token.IsIdentifier("const"))
				{
					continue;
				}
				return token.IsIdentifier() && !token.IsIdentifier("void") ? token.Value.ToString() : "";
			}
			return "";
		}

		/// <summary>
		/// True if the first parameter of a function declaration is a const lvalue reference to the type, like 'const FObjectInitializer&amp; ObjectInitializer'
		/// or 'const struct FObjectInitializer&amp;'
		/// </summary>
		/// <param name="declaration">The function declaration</param>
		/// <param name="typeName">Name of the referenced type</param>
		/// <returns>True if the first parameter is a const reference to the type, false if it's anything else or the function has no parameters</returns>
		private static bool IsFirstParameterConstReference(UhtDeclaration declaration, string typeName)
		{
			bool hasConst = false;
			bool hasType = false;
			for (int index = declaration.ArgumentListStart + 1; index < declaration.Tokens.Length; ++index)
			{
				UhtToken token = declaration.Tokens[index];
				if (token.IsIdentifier("const"))
				{
					hasConst = true;
				}
				else if (!hasType && (token.IsIdentifier("struct") || token.IsIdentifier("class")))
				{
					continue;
				}
				else if (!hasType && token.IsIdentifier(typeName))
				{
					hasType = true;
				}
				else
				{
					// After the type only '&' may follow, not '&&' or '*'
					return hasConst && hasType && token.IsSymbol('&');
				}
			}
			return false;
		}

		private static bool IsVirtualDeclaration(UhtDeclaration declaration)
		{
			return declaration.IsVirtual || declaration.Tokens.Any(x => x.IsIdentifier("override"));
		}

		/// <summary>
		/// Partials are plain structs, so a function with the name of a virtual function of the owner doesn't override it. The runtime only
		/// calls PostInitProperties, PostLoad, BeginDestroy and GetLifetimeReplicatedProps of partials; the owner has to override anything else and forward to the partial,
		/// for the functions in ForwardedOwnerFunctions through UE::CoreUObject::Partials.
		/// </summary>
		private void ValidateOwnerVirtuals()
		{
			if (Declarations == null || IsCheckedInEditorTargetsOnly)
			{
				return;
			}

			foreach (UhtDeclaration declaration in Declarations)
			{
				string name = declaration.FunctionName;
				if (declaration.Function != null || name.Length == 0 || s_allowedOwnerVirtuals.Contains(name))
				{
					continue;
				}

				// The owner, or the owner of an overridden partial, declaring the function too is taken as it forwarding to the partial. A static
				// function has no object to find the overriding partial through, so only the owner of the partial that declares it forwards to it
				bool isStatic = ForwardedOwnerFunctions.Any(x => x.IsStatic && x.Name.Equals(name, StringComparison.Ordinal));
				bool forwarded = false;
				for (UhtPartial? partial = this; partial != null && !forwarded; partial = isStatic ? null : partial.BasePartial)
				{
					forwarded = partial.OwnerClass != null && partial.OwnerClass.TryGetDeclaration(name, out _);
				}
				if (forwarded)
				{
					continue;
				}

				string? virtualOwnerName = s_objectVirtuals.Contains(name) ? "UObject" : null;
				for (UhtClass? classObj = OwnerClass; classObj != null && virtualOwnerName == null; classObj = classObj.SuperClass)
				{
					if (classObj.Declarations != null && classObj.Declarations.Any(x => x.FunctionName.Equals(name, StringComparison.Ordinal) && IsVirtualDeclaration(x)))
					{
						virtualOwnerName = classObj.SourceName;
					}
				}
				// A property accessor is called by the generated wrapper of its property
				if (isStatic)
				{
					this.LogError(declaration.Tokens[0].InputLine, $"Partial '{SourceName}' declares the static '{name}', which '{OwnerClassName}' doesn't declare. " +
						$"Declare '{name}' in '{OwnerClassName}' and forward to its partials with UE::CoreUObject::Partials::{name}()");
				}
				else if (virtualOwnerName != null && !Properties.Any(x => name.Equals(x.Getter, StringComparison.Ordinal) || name.Equals(x.Setter, StringComparison.Ordinal)))
				{
					this.LogError(declaration.Tokens[0].InputLine, $"Partial '{SourceName}' declares '{name}', which doesn't override the virtual function of '{virtualOwnerName}' and is never called by it. " +
						(ForwardedOwnerFunctions.Any(x => x.Name.Equals(name, StringComparison.Ordinal))
							? $"Override '{name}' in '{OwnerClassName}' and forward to its partials with UE::CoreUObject::Partials::{name}(), or to this one with GetPartial<{SourceName}>()"
							: $"Override '{name}' in '{OwnerClassName}' and forward to the partial with GetPartial<{SourceName}>()"));
				}
			}
		}

		/// <summary>
		/// The thunk of a function of a partial calls the implementation on the partial that declares the function, so an overriding partial only
		/// replaces an implementation that is virtual there. Otherwise the overriding partial hides it and the thunk never calls it.
		/// </summary>
		private void ValidateBasePartialOverrides()
		{
			if (Declarations == null)
			{
				return;
			}

			foreach (UhtDeclaration declaration in Declarations)
			{
				string name = declaration.FunctionName;
				if (declaration.Function != null || name.Length == 0)
				{
					continue;
				}

				for (UhtPartial? basePartial = BasePartial; basePartial != null; basePartial = basePartial.BasePartial)
				{
					UhtFunction? function = basePartial.Functions.FirstOrDefault(x => x.CppImplName == name || x.CppValidationImplName == name);
					if (function == null)
					{
						continue;
					}

					// A missing implementation is reported by the function
					List<UhtDeclaration> baseDeclarations = basePartial.Declarations?.Where(x => x.FunctionName.Equals(name, StringComparison.Ordinal)).ToList() ?? [];
					if (baseDeclarations.Count > 0 && !baseDeclarations.Any(IsVirtualDeclaration))
					{
						this.LogError(declaration.Tokens[0].InputLine, $"Partial '{SourceName}' declares '{name}', which hides the non-virtual '{name}' of '{basePartial.SourceName}'. " +
							$"The generated code of '{function.SourceName}' calls it on '{basePartial.SourceName}', so declare it virtual there");
					}
					break;
				}
			}
		}

		#endregion

		/// <inheritdoc/>
		public override int AssignAutoGeneratedLineNumbers(int lineNumber)
		{
			lineNumber = base.AssignAutoGeneratedLineNumbers(lineNumber);
			MacroDeclaredLineNumber = lineNumber++;
			return lineNumber;
		}
	}
}
