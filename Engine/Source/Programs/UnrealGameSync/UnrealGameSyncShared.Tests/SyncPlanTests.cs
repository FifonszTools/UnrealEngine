// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading.Tasks;
using EpicGames.Core;
using Microsoft.Extensions.Logging.Abstractions;
using UnrealGameSyncCmd;
using UnrealGameSyncCmd.Commands;
using Xunit;

namespace UnrealGameSync.Tests
{
	public sealed class SyncPlanTests : IDisposable
	{
		readonly DirectoryReference _root = new DirectoryReference(Directory.CreateTempSubdirectory("UgsPlan").FullName);

		public void Dispose() => DirectoryReference.Delete(_root, true);

		[Fact]
		public void RegisteredCommandOnlyAcceptsPlanOptions()
		{
			CommandInfo command = Assert.Single(CommandsFactory.GetCommands(), item => item.Name == "sync-plan");
			Assert.Equal(typeof(SyncPlanCommand), command.Type);
			Assert.Equal(new[] { "-Reset", "latest" }, CommandLineValidation.GetUnexpectedArguments(
				["-Json", "-Binaries", "-Reset", "latest"], command.OptionsType, command.MaxPositionalArguments, command.ExtraOptions));
		}

		[Theory]
		[InlineData(false, false, "User", "Team")]
		[InlineData(true, false, "User", null)]
		[InlineData(true, true, "User", "Team")]
		[InlineData(true, false, "Deleted", "")]
		public void PlanAndNormalCommandsUseTheSamePresetSelection(bool chosen, bool locked, string saved, string? expectedChange)
		{
			const string project = "//Depot/Main/Game/Test.uproject";
			ConfigFile config = new ConfigFile();
			config.Parse([$"[{project}]", "+Preset=(Name=User)", "+Preset=(Name=Team)", $"DefaultPreset=(Name=Team,Locked={locked})"]);
			UserProjectSettings settings = new UserProjectSettings(FileReference.Combine(_root, "project.json")) { Preset = saved, PresetSetByUser = chosen };
			Assert.Equal(expectedChange, CommandContext.GetProjectPreset(config, project, settings));
		}

		string WriteWorkspace(string branch = "")
		{
			string dir = Directory.CreateDirectory(Path.Combine(_root.FullName, ".ugs")).FullName;
			File.WriteAllText(Path.Combine(dir, "settings.json"), JsonSerializer.Serialize(new
			{
				ServerAndPort = "test:1666", UserName = "user", ClientName = "client", ProjectPath = "/Game/Test.uproject", BranchPath = branch,
				Filter = new { View = new[] { "-/Game/Private/..." }, ExcludeCategories = new[] { Guid.Empty } }
			}));
			return dir;
		}

		const string ContentId = "11111111-1111-1111-1111-111111111111";

		Task RunCommandAsync(StringWriter output, params string[] args)
		{
			return SyncPlanCommand.ExecuteAsync(new CommandLineArguments(args), _root, UserSettings.Create(_root, NullLogger.Instance),
				NullLogger.Instance, output, workspace =>
				{
					ProjectInfo project = new ProjectInfo(_root, workspace.ClientName, workspace.BranchPath, workspace.ProjectPath,
						Path.Combine(_root.FullName, "Game", "Test.uproject"), "//Depot/Main", "//Depot/Main/Game/Test.uproject", false);
					ConfigFile config = new ConfigFile();
					config.Parse(["[Options]", $"+SyncCategory=(UniqueId=\"{ContentId}\", Name=\"Content\", Paths=\"*.uasset\", Enable=true)",
						"[IniDynamicInjection]", "+Inject=(Script=example.py)", $"[{project.ProjectIdentifier}]", "+ZippedBinariesSyncFilter=-/Engine/Source/..."]);
					return Task.FromResult((project, config));
				});
		}

		[Theory]
		[InlineData(false, false)]
		[InlineData(true, false)]
		[InlineData(true, true)]
		public async Task CommandWritesOneVersionedPlanAndPreservesSettings(bool requestBinaries, bool deactivated)
		{
			string dir = WriteWorkspace();
			File.WriteAllText(Path.Combine(_root.FullName, "Global.json"), """{"Filter":{"View":["-/Engine/Extra/..."]}}""");
			if (deactivated)
			{
				File.WriteAllText(Path.Combine(dir, "project_Test.json"), """{"ArchivesDeactivated":true}""");
			}
			string[] Snapshot() => Directory.GetFileSystemEntries(_root.FullName, "*", SearchOption.AllDirectories)
				.OrderBy(x => x).Select(x => Directory.Exists(x) ? x : x + File.ReadAllText(x)).ToArray();
			string[] before = Snapshot();
			using StringWriter output = new StringWriter();
			await RunCommandAsync(output, requestBinaries ? ["-Json", "-Binaries"] : ["-Json"]);
			using JsonDocument document = JsonDocument.Parse(output.ToString());
			JsonElement plan = document.RootElement;
			Assert.Equal(1, plan.GetProperty("Version").GetInt32());
			Assert.Equal("test:1666", plan.GetProperty("ServerAndPort").GetString());
			Assert.Equal("user", plan.GetProperty("UserName").GetString());
			Assert.Equal("client", plan.GetProperty("ClientName").GetString());
			Assert.Equal("//Depot/Main", plan.GetProperty("StreamName").GetString());
			Assert.Equal(_root.FullName, plan.GetProperty("Root").GetString());
			Assert.Equal("", plan.GetProperty("BranchPath").GetString());
			Assert.Equal("/Game/Test.uproject", plan.GetProperty("ProjectPath").GetString());
			Assert.True(plan.GetProperty("SkippedConfigScripts").GetBoolean());
			Assert.Equal(new[] { Guid.Empty }, plan.GetProperty("UnresolvedWorkspaceCategories").Deserialize<Guid[]>());
			Assert.Empty(plan.GetProperty("UnresolvedGlobalCategories").EnumerateArray());
			Assert.Equal(new[] { "/*", "/Game/...", "/Engine/..." }, plan.GetProperty("RelativeSyncPaths").Deserialize<string[]>());
			Assert.Equal(new[] { "/Engine/Build/Build.version" }, plan.GetProperty("TransferExclusions").Deserialize<string[]>());
			bool binaries = requestBinaries && !deactivated;
			Assert.Equal(binaries, plan.GetProperty("Binaries").GetBoolean());
			string[] rules = ["-/Engine/Extra/...", "-/Game/Private/..."];
			Assert.Equal(binaries ? [.. rules, "-/Engine/Source/..."] : rules, plan.GetProperty("SyncFilter").Deserialize<string[]>());
			Assert.Equal(before, Snapshot());
		}

		[Fact]
		public async Task ReportsMissingGlobalAndWorkspaceCategoriesSeparately()
		{
			WriteWorkspace();
			Guid included = Guid.Parse("33333333-3333-3333-3333-333333333333");
			Guid excluded = Guid.Parse("22222222-2222-2222-2222-222222222222");
			File.WriteAllText(Path.Combine(_root.FullName, "Global.json"), JsonSerializer.Serialize(new
			{
				Filter = new { IncludeCategories = new[] { included }, ExcludeCategories = new[] { excluded, Guid.Parse(ContentId) } }
			}));

			using StringWriter output = new StringWriter();
			await RunCommandAsync(output, "-Json");
			using JsonDocument document = JsonDocument.Parse(output.ToString());
			JsonElement plan = document.RootElement;
			Assert.Equal(new[] { excluded, included }, plan.GetProperty("UnresolvedGlobalCategories").Deserialize<Guid[]>());
			Assert.Equal(new[] { Guid.Empty }, plan.GetProperty("UnresolvedWorkspaceCategories").Deserialize<Guid[]>());
			Assert.Contains("-*.uasset", plan.GetProperty("SyncFilter").Deserialize<string[]>()!);
		}

		[Fact]
		public void ProjectMappingMustMatchTheReportedRootAndPath()
		{
			UserWorkspaceSettings workspace = new UserWorkspaceSettings { RootDir = _root, ClientName = "test", ProjectPath = "/Game/Test.uproject" };
			string expected = Path.Combine(_root.FullName, "Game", "Test.uproject");
			string nested = Path.Combine(_root.FullName, "nested", "Game", "Test.uproject");
			Assert.Equal(expected, SyncPlanCommand.GetLocalProjectPath(workspace, [expected]).FullName);
			Assert.Throws<UserErrorException>(() => SyncPlanCommand.GetLocalProjectPath(workspace, [nested]));
			Assert.Throws<UserErrorException>(() => SyncPlanCommand.GetLocalProjectPath(workspace, [Path.Combine(_root.FullName, "..", "Game", "Test.uproject")]));
			Assert.Throws<UserErrorException>(() => SyncPlanCommand.GetLocalProjectPath(workspace, [expected, nested]));
			Assert.Throws<UserErrorException>(() => SyncPlanCommand.GetLocalProjectPath(workspace, []));
		}

		[Fact]
		public async Task MalformedBuildStepReportsTheProjectSettingsFile()
		{
			string file = Path.Combine(WriteWorkspace(), "project_Test.json");
			File.WriteAllText(file, """{"BuildSteps":[{"Name":123}]}""");
			using StringWriter output = new StringWriter();
			UserErrorException error = await Assert.ThrowsAsync<UserErrorException>(() => RunCommandAsync(output, "-Json"));
			Assert.Contains(file, error.Message);
			Assert.Empty(output.ToString());
		}

		[Fact]
		public async Task ProjectReadFailureDoesNotEmitPartialPlan()
		{
			WriteWorkspace();
			using StringWriter output = new StringWriter();
			await Assert.ThrowsAsync<IOException>(() => SyncPlanCommand.ExecuteAsync(new CommandLineArguments(["-Json"]), _root,
				UserSettings.Create(_root, NullLogger.Instance), NullLogger.Instance, output, _ => throw new IOException("Cannot read config")));
			Assert.Empty(output.ToString());
		}

		[Theory]
		[InlineData("no-json")]
		[InlineData("no-workspace")]
		[InlineData("branch")]
		[InlineData("missing-client")]
		[InlineData("broken-global")]
		[InlineData("broken-project")]
		[InlineData("null-global-filter")]
		[InlineData("inaccessible-global")]
		[InlineData("inaccessible-project")]
		public async Task InvalidRequestProducesNoPlan(string scenario)
		{
			if (scenario != "no-workspace")
			{
				string dir = WriteWorkspace(scenario == "branch" ? "/Nested" : "");
				if (scenario == "missing-client")
				{
					File.WriteAllText(Path.Combine(dir, "settings.json"), "{}");
				}
				if (scenario == "broken-global")
				{
					File.WriteAllText(Path.Combine(_root.FullName, "Global.json"), "{");
				}
				if (scenario == "null-global-filter")
				{
					File.WriteAllText(Path.Combine(_root.FullName, "Global.json"), """{"Filter":null}""");
				}
				// A directory at the settings path makes File.Exists return false but opening the file fail.
				if (scenario == "inaccessible-global")
				{
					Directory.CreateDirectory(Path.Combine(_root.FullName, "Global.json"));
				}
				if (scenario == "inaccessible-project")
				{
					Directory.CreateDirectory(Path.Combine(dir, "project_Test.json"));
				}
				if (scenario == "broken-project")
				{
					File.WriteAllText(Path.Combine(dir, "project_Test.json"), "{");
				}
			}
			using StringWriter output = new StringWriter();
			await Assert.ThrowsAsync<UserErrorException>(() => RunCommandAsync(output, scenario == "no-json" ? [] : ["-Json"]));
			Assert.Empty(output.ToString());
		}

		[Theory]
		[InlineData(false)]
		[InlineData(true)]
		public void PlanUsesWorkspaceScopeAndBinaryRulesWithoutCreatingSettings(bool binaries)
		{
			ProjectInfo project = new ProjectInfo(_root, "test", "", "/Game/Test.uproject", FileReference.Combine(_root, "Game", "Test.uproject").FullName,
				"//Depot/Main", "//Depot/Main/Game/Test.uproject", false);
			UserWorkspaceSettings workspace = new UserWorkspaceSettings { RootDir = _root, ClientName = "test", ProjectPath = project.ProjectPath };
			workspace.Filter.View.Add("-/Game/Private/...");
			workspace.Filter.AllProjects = false;
			GlobalSettingsFile globals = new GlobalSettingsFile(FileReference.Combine(_root, "Global.json"), new GlobalSettings());
			globals.Global.Filter.AllProjects = true;
			globals.Global.Filter.View.Add("-/Engine/Extra/...");
			UserProjectSettings settings = globals.ReadProjectSettings(project, workspace);
			ConfigFile config = new ConfigFile();
			config.Parse(new[] { $"[{project.ProjectIdentifier}]", "+ZippedBinariesSyncFilter=-/Engine/Source/..." });

			WorkspaceSyncInputs inputs = WorkspaceSyncInputs.Create(project, workspace, settings, globals, config, binaries);
			Assert.Equal(new[] { "/*", "/Game/...", "/Engine/..." }, inputs.RelativeSyncPaths);
			Assert.Equal("-/Engine/Extra/...", inputs.SyncFilter[0]);
			Assert.Equal("-/Game/Private/...", inputs.SyncFilter[1]);
			Assert.Equal(binaries, inputs.SyncFilter.Contains("-/Engine/Source/..."));

			workspace.Filter.AllProjects = null;
			inputs = WorkspaceSyncInputs.Create(project, workspace, settings, globals, config, binaries);
			Assert.Equal(new[] { "/..." }, inputs.RelativeSyncPaths);
			Assert.Empty(Directory.GetFileSystemEntries(_root.FullName));
		}

		[Fact]
		public async Task CommandRejectsRecoverableLoreWithoutRepairingState()
		{
			string dir = Directory.CreateDirectory(Path.Combine(_root.FullName, ".ugs")).FullName;
			string backup = Directory.CreateDirectory(Path.Combine(_root.FullName, ".lore", "ugs-backup")).FullName;
			const string original = """{"ClientName":"test","ProjectPath":"/Game/Test.uproject"}""";
			const string state = """{"CurrentChangeNumber":123}""";
			File.WriteAllText(Path.Combine(dir, "settings.json"), original);
			File.WriteAllText(Path.Combine(dir, "state.json"), state);
			File.WriteAllText(Path.Combine(dir, "lore-check.json"), "{}");
			File.WriteAllText(Path.Combine(backup, "settings.json"), """{"ClientName":"test","Backend":"Lore","Lore":{}}""");
			File.WriteAllText(Path.Combine(backup, "state.json"), """{"CurrentChangeNumber":42}""");

			using StringWriter output = new StringWriter();
			await Assert.ThrowsAsync<UserErrorException>(() => RunCommandAsync(output, "-Json"));
			Assert.Empty(output.ToString());
			Assert.Equal(original, File.ReadAllText(Path.Combine(dir, "settings.json")));
			Assert.Equal(state, File.ReadAllText(Path.Combine(dir, "state.json")));
			Assert.Equal("{}", File.ReadAllText(Path.Combine(dir, "lore-check.json")));
		}

		[Fact]
		public void BrokenGlobalSettingsAreDistinguishableFromNewProfile()
		{
			Assert.False(UserSettings.Create(_root, NullLogger.Instance).GlobalSettingsReadFailed);
			File.WriteAllText(Path.Combine(_root.FullName, "Global.json"), "{");
			Assert.True(UserSettings.Create(_root, NullLogger.Instance).GlobalSettingsReadFailed);
		}
	}
}
