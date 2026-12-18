// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

using EpicGames.Core;
using EpicGames.Horde;
using EpicGames.Perforce;

using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Logging;

using Serilog;
using UnrealGameSync;
using UnrealGameSyncCmd.Commands;
using UnrealGameSyncCmd.Utils;
using CommandExitException = UnrealGameSyncCmd.Exceptions.CommandExitException;
using UserErrorException = UnrealGameSyncCmd.Exceptions.UserErrorException;

namespace UnrealGameSyncCmd
{
	using ILogger = Microsoft.Extensions.Logging.ILogger;

	public static class Program
	{
		static readonly CommandInfo[] _commands = CommandsFactory.GetCommands();

		public static async Task<int> Main(string[] rawArgs)
		{
			DirectoryReference globalConfigFolder;
			string? dataDirOverride = Environment.GetEnvironmentVariable("UGS_DATA_DIR");
			if (!String.IsNullOrEmpty(dataDirOverride))
			{
				// Lets a test build keep its settings, filters and logs apart from the user's real UGS installation
				globalConfigFolder = new DirectoryReference(dataDirOverride);
			}
			else if (RuntimeInformation.IsOSPlatform(OSPlatform.Windows))
			{
				globalConfigFolder = DirectoryReference.Combine(DirectoryReference.GetSpecialFolder(Environment.SpecialFolder.LocalApplicationData)!, "UnrealGameSync");
			}
			else
			{
				globalConfigFolder = DirectoryReference.Combine(DirectoryReference.GetSpecialFolder(Environment.SpecialFolder.UserProfile)!, ".config", "UnrealGameSync");
			}
			DirectoryReference.CreateDirectory(globalConfigFolder);

			EpicGames.Perforce.PerfTrace.InitializeFromEnvironment("ugs", rawArgs);
			EpicGames.Perforce.PerfTrace.Write("data_dir", ("path", globalConfigFolder.FullName), ("cwd", Environment.CurrentDirectory));
			PerfSampler.StartIfEnabled(DirectoryReference.GetCurrentDirectory());

			string logName;
			DirectoryReference logFolder;
			if (RuntimeInformation.IsOSPlatform(OSPlatform.OSX))
			{
				logFolder = DirectoryReference.Combine(DirectoryReference.GetSpecialFolder(Environment.SpecialFolder.UserProfile)!, "Library", "Logs", "Unreal Engine", "UnrealGameSync");
				logName = "UnrealGameSync-.log";
			}
			else if (RuntimeInformation.IsOSPlatform(OSPlatform.Linux))
			{
				logFolder = DirectoryReference.Combine(globalConfigFolder, "Logs");
				logName = "ugs-.log";
			}
			else
			{
				logFolder = globalConfigFolder;
				logName = "UnrealGameSyncCmd-.log";
			}

			// Some commands write something for a script to read on stdout: -Json writes one JSON document, and
			// "badges -Latest" writes a bare changelist number for CL=$(ugs badges -Latest). In those modes everything
			// that would normally be printed - progress, warnings, the message from a UserErrorException - moves to
			// stderr. Decided here from the raw arguments because the logger has to exist before the command is parsed.
			bool machineOutput = rawArgs.Any(x => x.Equals("-json", StringComparison.OrdinalIgnoreCase) || x.Equals("-latest", StringComparison.OrdinalIgnoreCase));

			Serilog.ILogger serilogLogger = new LoggerConfiguration()
				.Enrich.FromLogContext()
				.WriteTo.Console(Serilog.Events.LogEventLevel.Information, outputTemplate: "{Message:lj}{NewLine}", standardErrorFromLevel: machineOutput ? Serilog.Events.LogEventLevel.Verbose : null)
				.WriteTo.File(FileReference.Combine(logFolder, logName).FullName, Serilog.Events.LogEventLevel.Debug, rollingInterval: RollingInterval.Hour, rollOnFileSizeLimit: true, fileSizeLimitBytes: 20 * 1024 * 1024, retainedFileCountLimit: 100)
				.CreateLogger();

			using ILoggerFactory loggerFactory = new Serilog.Extensions.Logging.SerilogLoggerFactory(serilogLogger, true);
			ILogger logger = loggerFactory.CreateLogger("Main");
			try
			{
				// UserSettings is the store the WinForms client uses: an ini layered over the same Global.json
				// that GlobalSettingsFile reads on its own, so taking this path everywhere adds the ini's
				// settings without moving the shared ones. It used to be built on Windows only, which meant
				// "ugs init" - whose OpenProjects/RecentProjects bookkeeping is conditional on this object -
				// recorded the project nowhere else, leaving other front ends with no list of known projects.
				UserSettings globalSettings = UserSettings.Create(globalConfigFolder, logger);
				GlobalSettingsFile settings = globalSettings;

				CommandLineArguments args = new CommandLineArguments(rawArgs);

				using CancellationTokenSource commandCancellationSource = new CancellationTokenSource();

				string? commandName;
				if (!args.TryGetPositionalArgument(out commandName))
				{
					PrintHelp();
					return 0;
				}

				// "ugs help" or "ugs help <command>"
				bool helpCommand = commandName.Equals("help", StringComparison.OrdinalIgnoreCase);
				if (helpCommand && !args.TryGetPositionalArgument(out commandName))
				{
					PrintHelp();
					return 0;
				}

				CommandInfo? command = _commands.FirstOrDefault(x => x.Name.Equals(commandName, StringComparison.OrdinalIgnoreCase));
				if (command == null)
				{
					logger.LogError("Unknown command '{Command}'", commandName);
					Console.WriteLine();
					PrintHelp();
					return 1;
				}

				// Settle help requests and unexpected arguments before the command can do anything. A command only warns about arguments it
				// doesn't read, and some act without any (sync goes to the latest change), so "ugs sync --help" used to start a sync.
				List<string> commandArgs = SkipPositionalArguments(rawArgs, helpCommand ? 2 : 1);
				if (helpCommand || CommandLineValidation.IsHelpRequest(commandArgs))
				{
					PrintCommandHelp(command);
					return 0;
				}

				// After an argument error the usage follows the error, which goes to stderr when a script reads stdout (-Json, -Latest)
				if (!command.ForwardsUnknownArguments)
				{
					TextWriter errorWriter = machineOutput ? Console.Error : Console.Out;
					int errorExitCode = command.GetArgumentErrorExitCode?.Invoke(commandArgs) ?? 1;
					List<string> unexpectedArgs;
					try
					{
						unexpectedArgs = CommandLineValidation.GetUnexpectedArguments(commandArgs, command.OptionsType, command.MaxPositionalArguments, command.ExtraOptions);
					}
					catch (CommandLineArgumentException ex)
					{
						logger.LogError("{Message}", ex.Message);
						PrintCommandHelp(command, errorWriter);
						return errorExitCode;
					}
					if (unexpectedArgs.Count > 0)
					{
						logger.LogError("Unexpected {Arguments} for 'ugs {Command}': {List}", (unexpectedArgs.Count == 1) ? "argument" : "arguments", command.Name, String.Join(" ", unexpectedArgs));
						PrintCommandHelp(command, errorWriter);
						return errorExitCode;
					}
				}

				// LauncherSettings.Read can repair registry values. A sync plan needs neither the launcher nor its services.
				if (command.Type == typeof(SyncPlanCommand))
				{
					await SyncPlanCommand.ExecuteAsync(args, DirectoryReference.GetCurrentDirectory(), globalSettings, logger, Console.Out,
						workspace => SyncPlanCommand.ReadProjectAsync(workspace, loggerFactory, logger, commandCancellationSource.Token));
					return 0;
				}

				LauncherSettings launcherSettings = new LauncherSettings();
				launcherSettings.Read();

				ServiceCollection services = new ServiceCollection();

				if (launcherSettings.HordeServer != null)
				{
					services.AddHorde(options =>
					{
						options.ServerUrl = new Uri(launcherSettings.HordeServer);
						// A script reading stdout can't complete a browser login; let the request fail instead.
						options.AllowAuthPrompt = !machineOutput;
					});
				}

				services.AddCloudStorage();

				ServiceProvider serviceProvider = services.BuildServiceProvider();
				IHordeClient? hordeClient = serviceProvider.GetService<IHordeClient>();
				ICloudStorage? cloudStorage = serviceProvider.GetService<ICloudStorage>();

				// On Windows this is distributed with the GUI client, so we don't need to check for upgrades
				if (command.Type != typeof(InstallCommand) && command.Type != typeof(UpgradeCommand) && !RuntimeInformation.IsOSPlatform(OSPlatform.Windows))
				{
					string version = VersionUtils.GetVersion();

					DateTime utcNow = DateTime.UtcNow;
					if (settings.Global.LastVersionCheck < utcNow - TimeSpan.FromDays(1.0) || IsUpgradeAvailable(settings, version))
					{
						using (CancellationTokenSource cancellationSource = new CancellationTokenSource(TimeSpan.FromSeconds(10.0)))
						{
							Task<string?> latestVersionTask = VersionUtils.GetLatestVersionAsync(null, cancellationSource.Token);

							Task delay = Task.Delay(TimeSpan.FromSeconds(2.0));
							await Task.WhenAny(latestVersionTask, delay);

							if (!latestVersionTask.IsCompleted)
							{
								logger.LogInformation("Checking for UGS updates...");
							}

							try
							{
								settings.Global.LatestVersion = await latestVersionTask;
							}
							catch (OperationCanceledException)
							{
								logger.LogInformation("Request timed out.");
							}
							catch (Exception ex)
							{
								logger.LogInformation(ex, "Upgrade check failed: {Message}", ex.Message);
							}
						}

						settings.Global.LastVersionCheck = utcNow;
						settings.Save(logger);
					}

					if (IsUpgradeAvailable(settings, version))
					{
						logger.LogWarning("A newer version of UGS is available ({LatestVersion} > {Version}). Run {Command} to update.", settings.Global.LatestVersion, version, "ugs upgrade");
						logger.LogInformation("");
					}
				}

				ICommand instance = (ICommand)Activator.CreateInstance(command.Type)!;

				// For commands that stop cleanly, the first Ctrl+C cancels the command, which then cleans up after itself (a second one ends the process)
				if (instance is Command { HandlesCancellation: true })
				{
					Console.CancelKeyPress += (sender, e) =>
					{
						if (!commandCancellationSource.IsCancellationRequested)
						{
							e.Cancel = true;
							Console.Error.WriteLine("Cancelling...");
							commandCancellationSource.Cancel();
						}
					};
				}

				switch (instance)
				{
					//////////////////////////////////////
					case ClientsCommand _:
						{
							await ClientsCommand.ExecuteAsync(logger, args, loggerFactory);
							break;
						}

					//////////////////////////////////////
					case InitCommand _:
						{
							await InitCommand.ExecuteAsync(logger, args, loggerFactory, globalSettings);
							break;
						}

					//////////////////////////////////////
					case SettingsCommand _:
						{
							await SettingsCommand.ExecuteAsync(logger, loggerFactory, args, globalSettings, settings);
							break;
						}

					//////////////////////////////////////
					case ToolsCommand _:
						{
							await ToolsCommand.ExecuteAsync(logger, args, globalSettings);
							break;
						}

					//////////////////////////////////////
					case UpgradeCommand _:
						{
							await UpgradeCommand.ExecuteAsync(logger, args);
							break;
						}

					//////////////////////////////////////
					case VersionCommand _:
						{
							VersionCommand.Execute(logger);
							break;
						}

					//////////////////////////////////////
					case Command contextCommand:
						{
							CommandContext commandContextInstance;
							using (EpicGames.Perforce.PerfTrace.Phase("cli_context"))
							{
								commandContextInstance = await CommandContext.CreateAsync(args, serviceProvider,logger, loggerFactory, settings, globalSettings, hordeClient, cloudStorage, commandCancellationSource.Token);
							}
							using CommandContext commandContext = commandContextInstance;

							using (EpicGames.Perforce.PerfTrace.Phase("cli_command", ("command", command.Name)))
							{
								try
								{
									await contextCommand.ExecuteAsync(commandContext!);
								}
								catch (OperationCanceledException) when (commandCancellationSource.IsCancellationRequested)
								{
									throw new UserErrorException(UgsExitCodes.Cancelled, "Cancelled.");
								}
							}
							break;
						}
				}

				return 0;
			}
			catch (UserErrorException ex)
			{
				logger.Log(ex.Event.Level, "{Message}", ex.Event.ToString());
				return ex.Code;
			}
			catch (UnrealGameSync.UserErrorException ex)
			{
				// UnrealGameSyncShared declares its own UserErrorException, which the alias above hides. Without this
				// it falls through to the generic handler below and prints a stack trace instead of the message.
				logger.LogError("{Message}", ex.Message);
				return ex.Code;
			}
			catch (CommandExitException ex)
			{
				// The command has already written anything it wants the user to see; it just wants this exit code.
				return ex.Code;
			}
			catch (PerforceException ex)
			{
				logger.LogError(ex, "{Message}", ex.Message);
				return 1;
			}
			catch (Exception ex)
			{
				logger.LogError(ex, "Unhandled exception.\n{Str}", ex);
				return 1;
			}
		}

		private static bool IsUpgradeAvailable(GlobalSettingsFile settings, string version)
		{
			return settings.Global.LatestVersion != null && !settings.Global.LatestVersion.Equals(version, StringComparison.OrdinalIgnoreCase);
		}

		private static void PrintHelp()
		{
			string appName = "UnrealGameSync Command-Line Tool";

			string? productVersion = FileVersionInfo.GetVersionInfo(Assembly.GetExecutingAssembly().Location).ProductVersion;
			if (productVersion != null)
			{
				appName = $"{appName} ({productVersion})";
			}

			Console.WriteLine(appName);
			Console.WriteLine("");
			Console.WriteLine("Usage:");
			foreach (CommandInfo command in _commands)
			{
				if (command.Usage != null && command.Brief != null)
				{
					Console.WriteLine();
					WriteWordWrapped(Console.Out, GetUsage(command), 2, 8);
					WriteWordWrapped(Console.Out, command.Brief, 4, 4);
				}
			}
		}

		private static void PrintCommandHelp(CommandInfo command, TextWriter? writer = null)
		{
			writer ??= Console.Out;
			writer.WriteLine("Usage:");
			WriteWordWrapped(writer, command.Usage != null ? GetUsage(command) : $"ugs {command.Name}", 2, 8);
			if (command.Brief != null)
			{
				WriteWordWrapped(writer, command.Brief, 4, 4);
			}
		}

		private static void WriteWordWrapped(TextWriter writer, string text, int initialIndent, int hangingIndent)
		{
			// WordWrap never finishes if a line has no room after the indent, so keep some room in a very narrow console
			int width = Math.Max(ConsoleUtils.WindowWidth, Math.Max(initialIndent, hangingIndent) + 20);
			foreach (string line in StringUtils.WordWrap(text, initialIndent, hangingIndent, width))
			{
				writer.WriteLine(line);
			}
		}

		/// <summary>
		/// Returns the arguments without the first <paramref name="count"/> positional ones (the command name, and "help" before it). Like
		/// <see cref="CommandLineArguments"/>, anything that doesn't start with '-' is positional.
		/// </summary>
		private static List<string> SkipPositionalArguments(string[] rawArgs, int count)
		{
			List<string> result = new List<string>(rawArgs.Length);
			foreach (string arg in rawArgs)
			{
				if (count > 0 && !arg.StartsWith('-'))
				{
					count--;
					continue;
				}
				result.Add(arg);
			}
			return result;
		}

		private static string GetUsage(CommandInfo commandInfo)
		{
			StringBuilder result = new StringBuilder(commandInfo.Usage);
			if (commandInfo.OptionsType != null)
			{
				foreach (PropertyInfo propertyInfo in commandInfo.OptionsType.GetProperties(BindingFlags.Instance | BindingFlags.Public))
				{
					List<string> names = new List<string>();
					foreach (CommandLineAttribute attribute in propertyInfo.GetCustomAttributes<CommandLineAttribute>())
					{
						string name = (attribute.Prefix ?? propertyInfo.Name).ToLower(CultureInfo.InvariantCulture);
						if (propertyInfo.PropertyType == typeof(bool) || propertyInfo.PropertyType == typeof(bool?) || attribute.Value != null)
						{
							names.Add(name);
						}
						else
						{
							// The parser expects "-Name=value" unless the prefix already ends in '=' or ':'
							string separator = (name.EndsWith('=') || name.EndsWith(':')) ? "" : "=";
							names.Add($"{name}{separator}..");
						}
					}
					if (names.Count > 0)
					{
						result.Append($" [{String.Join('|', names)}]");
					}
				}
			}

			// Options the command reads itself, unless its usage string already lists them (status [-update])
			foreach (string option in commandInfo.ExtraOptions)
			{
				string name = option.TrimEnd('=').ToLower(CultureInfo.InvariantCulture);
				if (commandInfo.Usage == null || !commandInfo.Usage.Contains(name, StringComparison.OrdinalIgnoreCase))
				{
					result.Append(option.EndsWith('=') ? $" [{name}=..]" : $" [{name}]");
				}
			}
			return result.ToString();
		}
	}
}
