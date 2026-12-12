// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using System.Xml;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using UnrealBuildBase;
using UnrealBuildTool;

namespace AutomationTool.Tasks
{
	/// <summary>
	/// Parameters for the PackageBuildWorker task.
	/// </summary>
	public class PackageBuildWorkerTaskParameters
	{
		/// <summary>
		/// Target receipts (*.target) of the derived data build workers to package, including wildcards and tag names, separated by semicolons.
		/// </summary>
		[TaskParameter(ValidationType = TaskParameterValidationType.FileSpec)]
		public string Files { get; set; }

		/// <summary>
		/// Target receipts (*.target) of the DerivedDataTool program that makes the packages. One that this machine can run is used.
		/// </summary>
		[TaskParameter(ValidationType = TaskParameterValidationType.FileSpec)]
		public string Tool { get; set; }

		/// <summary>
		/// Tag to apply to the packages and to their receipts.
		/// </summary>
		[TaskParameter(Optional = true, ValidationType = TaskParameterValidationType.TagList)]
		public string Tag { get; set; }

		/// <summary>
		/// Tag to apply to the descriptors of the packages. No descriptor is made without it.
		/// </summary>
		[TaskParameter(Optional = true, ValidationType = TaskParameterValidationType.TagList)]
		public string DescriptorTag { get; set; }
	}

	/// <summary>
	/// Packages derived data build workers from their target receipts. Each package (*.worker) is written beside its receipt with the name of the receipt,
	/// and so is its descriptor (*.worker-descriptor). A worker that this machine cannot run is not packaged.
	/// Each receipt is marked with its package, so the receipts must be outputs of the node that runs this task: a node may not modify the build products of another node.
	/// </summary>
	[TaskElement("PackageBuildWorker", typeof(PackageBuildWorkerTaskParameters))]
	public class PackageBuildWorkerTask : SpawnTaskBase
	{
		// Must match WorkerPackagePropertyName in TargetReceiptBuildWorker.cpp, which marks a receipt with the package made from it.
		const string PackagePropertyName = "DerivedDataBuildWorkerPackage";

		readonly PackageBuildWorkerTaskParameters _parameters;

		/// <summary>
		/// Constructor
		/// </summary>
		/// <param name="parameters">Parameters for the task</param>
		public PackageBuildWorkerTask(PackageBuildWorkerTaskParameters parameters)
		{
			_parameters = parameters;
		}

		/// <summary>
		/// ExecuteAsync the task.
		/// </summary>
		/// <param name="job">Information about the current job</param>
		/// <param name="buildProducts">Set of build products produced by this node.</param>
		/// <param name="tagNameToFileSet">Mapping from tag names to the set of files they include</param>
		public override async Task ExecuteAsync(JobContext job, HashSet<FileReference> buildProducts, Dictionary<string, HashSet<FileReference>> tagNameToFileSet)
		{
			List<FileReference> receiptFiles = ResolveFilespec(Unreal.RootDirectory, _parameters.Files, tagNameToFileSet).OrderBy(x => x.FullName, StringComparer.OrdinalIgnoreCase).ToList();
			if (receiptFiles.Count == 0)
			{
				throw new AutomationException("The Files parameter of the PackageBuildWorker task matches no target receipt: '{0}'.", _parameters.Files);
			}

			List<FileReference> runnableReceiptFiles = new List<FileReference>();
			foreach (FileReference receiptFile in receiptFiles)
			{
				if (CanRunOnHost(ReadReceipt(receiptFile)))
				{
					runnableReceiptFiles.Add(receiptFile);
				}
				else
				{
					Logger.LogInformation("Not packaging the build worker of '{ReceiptFile}' because this machine cannot run it.", receiptFile);
				}
			}
			if (runnableReceiptFiles.Count == 0)
			{
				return;
			}

			FileReference toolFile = FindTool(tagNameToFileSet);

			List<FileReference> packageFiles = new List<FileReference>();
			List<FileReference> descriptorFiles = new List<FileReference>();
			foreach (FileReference receiptFile in runnableReceiptFiles)
			{
				FileReference packageFile = receiptFile.ChangeExtension(".worker");
				// With no explicit package path the tool marks the receipt with the package. The editor makes the package again beside a receipt without that mark.
				await ExecuteAsync(toolFile.FullName, $"Worker Package -Target={CommandUtils.MakePathSafeToUseWithCommandLine(receiptFile.FullName)}");
				CheckOutput(packageFile);
				if (!ReadReceipt(receiptFile).AdditionalProperties.Any(x => x.Name == PackagePropertyName))
				{
					throw new AutomationException("DerivedDataTool did not mark the target receipt '{0}' with its build worker package.", receiptFile);
				}
				packageFiles.Add(packageFile);

				if (!String.IsNullOrEmpty(_parameters.DescriptorTag))
				{
					FileReference descriptorFile = receiptFile.ChangeExtension(".worker-descriptor");
					await ExecuteAsync(toolFile.FullName, $"Worker Distill -Worker={CommandUtils.MakePathSafeToUseWithCommandLine(packageFile.FullName)}");
					CheckOutput(descriptorFile);
					descriptorFiles.Add(descriptorFile);
				}
			}

			buildProducts.UnionWith(packageFiles);
			buildProducts.UnionWith(descriptorFiles);
			foreach (string tagName in FindTagNamesFromList(_parameters.Tag))
			{
				HashSet<FileReference> tagFiles = FindOrAddTagSet(tagNameToFileSet, tagName);
				tagFiles.UnionWith(packageFiles);
				tagFiles.UnionWith(runnableReceiptFiles);
			}
			foreach (string tagName in FindTagNamesFromList(_parameters.DescriptorTag))
			{
				FindOrAddTagSet(tagNameToFileSet, tagName).UnionWith(descriptorFiles);
			}
		}

		static TargetReceipt ReadReceipt(FileReference receiptFile)
		{
			if (!receiptFile.HasExtension(".target"))
			{
				throw new AutomationException("Invalid file passed to the PackageBuildWorker task ({0}).", receiptFile);
			}
			if (!TargetReceipt.TryRead(receiptFile, out TargetReceipt receipt))
			{
				throw new AutomationException("Unable to read the target receipt '{0}' passed to the PackageBuildWorker task.", receiptFile);
			}
			return receipt;
		}

		// Packaging launches the tool and every worker. A machine on ARM64 is taken to run x64 programs by emulation.
		static bool CanRunOnHost(TargetReceipt receipt)
		{
			UnrealArch hostArchitecture = UnrealArch.Host.Value;
			return receipt.Platform == HostPlatform.Platform
				&& (receipt.Architectures.Contains(hostArchitecture) || (hostArchitecture == UnrealArch.Arm64 && receipt.Architectures.Contains(UnrealArch.X64)));
		}

		FileReference FindTool(Dictionary<string, HashSet<FileReference>> tagNameToFileSet)
		{
			List<TargetReceipt> toolReceipts = ResolveFilespec(Unreal.RootDirectory, _parameters.Tool, tagNameToFileSet)
				.OrderBy(x => x.FullName, StringComparer.OrdinalIgnoreCase)
				.Select(ReadReceipt)
				.Where(x => x.Launch != null && CanRunOnHost(x))
				.ToList();
			TargetReceipt toolReceipt = toolReceipts.FirstOrDefault(x => x.Architectures.Contains(UnrealArch.Host.Value)) ?? toolReceipts.FirstOrDefault();
			if (toolReceipt == null)
			{
				throw new AutomationException("The Tool parameter of the PackageBuildWorker task matches no target receipt of a program that this machine can run: '{0}'.", _parameters.Tool);
			}
			return toolReceipt.Launch;
		}

		static void CheckOutput(FileReference file)
		{
			if (!FileReference.Exists(file))
			{
				throw new AutomationException("DerivedDataTool did not write '{0}'.", file);
			}
		}

		/// <summary>
		/// Output this task out to an XML writer.
		/// </summary>
		public override void Write(XmlWriter writer)
		{
			Write(writer, _parameters);
		}

		/// <summary>
		/// Find all the tags which are used as inputs to this task
		/// </summary>
		/// <returns>The tag names which are read by this task</returns>
		public override IEnumerable<string> FindConsumedTagNames()
		{
			return FindTagNamesFromFilespec(_parameters.Files).Concat(FindTagNamesFromFilespec(_parameters.Tool));
		}

		/// <summary>
		/// Find all the tags which are modified by this task
		/// </summary>
		/// <returns>The tag names which are modified by this task</returns>
		public override IEnumerable<string> FindProducedTagNames()
		{
			return FindTagNamesFromList(_parameters.Tag).Concat(FindTagNamesFromList(_parameters.DescriptorTag));
		}
	}
}
