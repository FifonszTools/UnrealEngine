// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Concurrent;
using System.Diagnostics.CodeAnalysis;
using EpicGames.Core;
using Microsoft.Extensions.Logging;

namespace UnrealBuildTool
{
	/// <summary>
	/// Specifies the action to take for a config line, as denoted by its prefix.
	/// </summary>
	public enum ConfigLineAction
	{
		/// <summary>
		/// Assign the value to the key
		/// </summary>
		Set,

		/// <summary>
		/// Add the value to the key (denoted with +X=Y in config files)
		/// </summary>
		Add,

		/// <summary>
		/// Remove the key without having to match value (denoted with !X in config files)
		/// </summary>
		RemoveKey,

		/// <summary>
		/// Remove the matching key and value (denoted with -X=Y in config files)
		/// </summary>
		RemoveKeyValue

	}

	/// <summary>
	/// Contains a pre-parsed raw config line, consisting of action, key and value components.
	/// </summary>
	public class ConfigLine
	{
		/// <summary>
		/// The action to take when merging this key/value pair with an existing value
		/// </summary>
		public ConfigLineAction Action { get; set; }

		/// <summary>
		/// Name of the key to modify
		/// </summary>
		public string Key { get; set; }

		/// <summary>
		/// Value to assign to the key
		/// </summary>
		public string Value { get; set; }

		/// <summary>
		/// Whether to preserve enclosing quotations around <see cref="Value"/>
		/// </summary>
		internal bool _shouldPreserveValueQuotations = false;

		/// <summary>
		/// Constructor.
		/// </summary>
		/// <param name="action">Action to take when merging this key/value pair with an existing value</param>
		/// <param name="key">Name of the key to modify</param>
		/// <param name="value">Value to assign</param>
		public ConfigLine(ConfigLineAction action, string key, string value)
		{
			Action = action;
			Key = key;
			Value = value;
		}

		/// <summary>
		/// Constructor.
		/// </summary>
		/// <param name="action">Action to take when merging this key/value pair with an existing value</param>
		/// <param name="key">Name of the key to modify</param>
		/// <param name="value">Value to assign</param>
		/// <param name="shouldPreserveValueQuotations">Whether to preserve enclosing quotations around <see cref="Value"/></param>
		public ConfigLine(ConfigLineAction action, string key, string value, bool shouldPreserveValueQuotations) : this(action, key, value)
		{
			_shouldPreserveValueQuotations = shouldPreserveValueQuotations;
		}

		/// <summary>
		/// Formats this object for the debugger
		/// </summary>
		/// <returns>The original config line</returns>
		public override string ToString()
		{
			string prefix = (Action == ConfigLineAction.Add) ? "+" : (Action == ConfigLineAction.RemoveKey) ? "!" : (Action == ConfigLineAction.RemoveKeyValue) ? "-" : "";
			return String.Format("{0}{1}={2}", prefix, Key, Value);
		}
	}

	/// <summary>
	/// Contains the lines which appeared in a config section, with all comments and whitespace removed
	/// </summary>
	public class ConfigFileSection
	{
		/// <summary>
		/// Name of the section
		/// </summary>
		public string Name { get; set; }

#pragma warning disable CA2227 // Collection properties should be read only - preserve user-facing API
		/// <summary>
		/// Lines which appeared in the config section
		/// </summary>
		public List<ConfigLine> Lines { get; set; } = [];
#pragma warning restore CA2227

		/// <summary>
		/// Construct an empty config section with the given name
		/// </summary>
		/// <param name="name">Name of the config section</param>
		public ConfigFileSection(string name)
		{
			Name = name;
		}

		/// <summary>
		/// try to get a line using it's name, if the line doesn't exist returns false
		/// </summary>
		/// <param name="name">Name of the line you want to get</param>
		/// <param name="outLine">The result of the operation</param>
		/// <returns>return true if the line is retrieved return false and null OutLine if Name isn't found in this section</returns>
		public bool TryGetLine(string name, [NotNullWhen(true)] out ConfigLine? outLine)
		{
			foreach (ConfigLine line in Lines)
			{
				if (line.Key.Equals(name, StringComparison.Ordinal))
				{
					outLine = line;
					return true;
				}
			}
			outLine = null;
			return false;
		}
	}

	/// <summary>
	/// Represents a single config file as stored on disk. 
	/// </summary>
	public class ConfigFile
	{
		/// <summary>
		/// Maps names to config sections
		/// </summary>
		readonly Dictionary<string, ConfigFileSection> _sections = new(StringComparer.InvariantCultureIgnoreCase);

		// Remap of config names/sections
		private static readonly Dictionary<string, string> s_sectionNameRemap = [];
		private static readonly Dictionary<string, Dictionary<string, string>> s_sectionKeyRemap = [];
		private static readonly ConcurrentDictionary<string, byte> s_warnedKeys = new(StringComparer.InvariantCultureIgnoreCase);

		private static string RemapSectionOrKey(Dictionary<string, string>? remap, string key, string context)
		{
			if (remap != null)
			{
				string? remapped;
				if (remap.TryGetValue(key, out remapped))
				{
					if (s_warnedKeys.TryAdd(key, 0))
					{
						Log.Logger.LogWarning(
							"DEPRECATION: '{Key}', {Context}, has been deprecated. Using '{Remapped}' instead. It is recommended you update your .ini files as soon as possible, and replace {Key} with {Remapped}",
							key,
							context,
							remapped,
							key,
							remapped);
					}
					return remapped;
				}
			}
			return key;
		}

		/// <summary>
		/// Static (class) constructor which is called before any ConfigFile instance is created
		/// </summary>
		static ConfigFile()
		{
			Dictionary<string, ConfigFileSection> sections = new(StringComparer.InvariantCultureIgnoreCase);
			try
			{
				// read the special ConfigRemap.ini file into sections
				FileReference configRemapFile = FileReference.Combine(UnrealBuildBase.Unreal.EngineDirectory, "Config", "ConfigRedirects.ini");
				if (FileReference.Exists(configRemapFile))
				{
					ReadIntoSections(configRemapFile, sections, ConfigLineAction.Set);
				}
			}
			catch (Exception)
			{
				// Make ConfigFile when EngineDirectory is unknown a warning since ConfigRemapFile cannot be read in this case; e.g. Assemblies outside Engine that depend on ConfigFile
				Log.Logger.LogWarning("Failed to read ConfigRemapFile into Sections");
			}

			// walk over the sections, where all but the special SectionNameRemap section is a section of keys to remap in that same section
			foreach (KeyValuePair<string, ConfigFileSection> pair in sections)
			{
				// remember a remap for section names
				if (pair.Key.Equals("SectionNameRemap", StringComparison.OrdinalIgnoreCase))
				{
					foreach (ConfigLine line in pair.Value.Lines)
					{
						s_sectionNameRemap.Add(line.Key, line.Value);
					}
				}
				else
				{
					// any other section is rmembered by the section name here, and each key/value pair is a remap for the given section
					Dictionary<string, string> keyRemap = new(StringComparer.OrdinalIgnoreCase);
					s_sectionKeyRemap.Add(pair.Key, keyRemap);
					foreach (ConfigLine line in pair.Value.Lines)
					{
						keyRemap.Add(line.Key, line.Value);
					}
				}
			}
		}

		/// <summary>
		/// Constructs a new, empty config file
		/// </summary>
		/// <param name="defaultAction">The default action to take when encountering arrays without a '+' prefix</param>
		public ConfigFile(ConfigLineAction defaultAction = ConfigLineAction.Set)
		{
		}

		/// <summary>
		/// Reads config data from the given file.
		/// </summary>
		/// <param name="location">File to read from</param>
		/// <param name="defaultAction">The default action to take when encountering arrays without a '+' prefix</param>
		public ConfigFile(FileReference location, ConfigLineAction defaultAction = ConfigLineAction.Set)
		{
			ReadIntoSections(location, _sections, defaultAction);
		}

		private static void ReadIntoSections(FileReference location, Dictionary<string, ConfigFileSection> sections, ConfigLineAction defaultAction)
		{
			using (StreamReader reader = new(location.FullName))
			{
				ConfigFileSection? currentSection = null;
				Dictionary<string, string>? currentRemap = null;

				for (; ; )
				{
					string? line = reader.ReadLine();
					if (line == null)
					{
						break;
					}

					// Find the first non-whitespace character
					for (int startIdx = 0; startIdx < line.Length; startIdx++)
					{
						if (line[startIdx] != ' ' && line[startIdx] != '\t')
						{
							// Find the last non-whitespace character. If it's an escaped newline, merge the following line with it.
							int endIdx = line.Length;
							while (endIdx > startIdx)
							{
								if (line[endIdx - 1] == '\\')
								{
									string? nextLine = reader.ReadLine();
									if (nextLine == null)
									{
										break;
									}
									line += nextLine;
									endIdx = line.Length;
									continue;
								}
								if (line[endIdx - 1] != ' ' && line[endIdx - 1] != '\t')
								{
									break;
								}

								endIdx--;
							}

							// Break out if we've got a comment
							if (line[startIdx] == ';')
							{
								break;
							}
							if (line[startIdx] == '/' && startIdx + 1 < line.Length && line[startIdx + 1] == '/')
							{
								break;
							}

							// Check if it's the start of a new section
							if (line[startIdx] == '[')
							{
								currentSection = null;
								if (line[endIdx - 1] == ']')
								{
									string sectionName = line.Substring(startIdx + 1, endIdx - startIdx - 2);

									// lookup remaps
									sectionName = RemapSectionOrKey(s_sectionNameRemap, sectionName, $"which is a config section in '{location.FullName}'");
									s_sectionKeyRemap.TryGetValue(sectionName, out currentRemap);

									if (!sections.TryGetValue(sectionName, out currentSection))
									{
										currentSection = new ConfigFileSection(sectionName);
										sections.Add(sectionName, currentSection);
									}
								}
								break;
							}

							// Otherwise add it to the current section or add a new one
							if (currentSection != null)
							{
								TryAddConfigLine(currentSection, currentRemap, location.FullName, line, startIdx, endIdx, defaultAction, sections);
								break;
							}

							// Otherwise just ignore it
							break;
						}
					}
				}
			}
		}

		/// <summary>
		/// Reads config data from the given string.
		/// </summary>
		/// <param name="iniText">Single line string of config settings in the format [Section1]:Key1=Value1,[Section2]:Key2=Value2</param>
		/// <param name="defaultAction">The default action to take when encountering arrays without a '+' prefix</param>
		public ConfigFile(string iniText, ConfigLineAction defaultAction = ConfigLineAction.Set)
		{

			// Break into individual settings of the form [Section]:Key=Value
			string[] settingLines = iniText.Split([',']);
			Dictionary<string, string>? currentRemap;
			foreach (string setting in settingLines)
			{
				// Locate and break off the section name
				string sectionName = setting.Remove(setting.IndexOf(':', StringComparison.Ordinal)).Trim(['[', ']']);
				// lookup remaps
				RemapSectionOrKey(s_sectionNameRemap, sectionName, $"which is a config section (found in a string in code - search your .ini files for it, the source file is unknown)");
				s_sectionKeyRemap.TryGetValue(sectionName, out currentRemap);

				if (sectionName.Length > 0)
				{
					if (!_sections.TryGetValue(sectionName, out ConfigFileSection? currentSection))
					{
						currentSection = new ConfigFileSection(sectionName);
						_sections.Add(sectionName, currentSection);
					}

					if (currentSection != null)
					{
						string iniKeyValue = setting.Substring(setting.IndexOf(':', StringComparison.Ordinal) + 1);
						TryAddConfigLine(currentSection, currentRemap, "unknown source file", iniKeyValue, 0, iniKeyValue.Length, defaultAction, _sections);
					}
				}
			}
		}

		/// <summary>
		/// Try to parse a key/value pair from the given line, and add it to a config section
		/// </summary>
		/// <param name="section">The section to receive the parsed config line</param>
		/// <param name="keyRemap">Optional map to change names of keys on read</param> 
		/// <param name="filename">Optional map to change names of keys on read</param> 
		/// <param name="line">Text to parse</param>
		/// <param name="startIdx">Index of the first non-whitespace character in this line</param>
		/// <param name="endIdx">Index of the last (exclusive) non-whitespace character in this line</param>
		/// <param name="defaultAction">The default action to take if '+' or '-' is not specified on a config line</param>
		/// <param name="sections">The sections to find the redirected section for receiving the config line</param>
		/// <returns>True if the line was parsed correctly, false otherwise</returns>
		static bool TryAddConfigLine(ConfigFileSection section, Dictionary<string, string>? keyRemap, string filename, string line, int startIdx, int endIdx, ConfigLineAction defaultAction, Dictionary<string, ConfigFileSection> sections)
		{
			// Find the '=' character separating key and value
			int equalsIdx = line.IndexOf('=', startIdx, endIdx - startIdx);
			if (equalsIdx == -1 && line[startIdx] != '!')
			{
				return false;
			}

			// Keep track of the start of the key name
			int keyStartIdx = startIdx;

			// Remove the +/-/! prefix, if present
			ConfigLineAction action = defaultAction;
			if (line[keyStartIdx] == '+' || line[keyStartIdx] == '-' || line[keyStartIdx] == '!')
			{
				action = (line[keyStartIdx] == '+') ? ConfigLineAction.Add : (line[keyStartIdx] == '!') ? ConfigLineAction.RemoveKey : ConfigLineAction.RemoveKeyValue;
				keyStartIdx++;
				while (line[keyStartIdx] == ' ' || line[keyStartIdx] == '\t')
				{
					keyStartIdx++;
				}
			}

			// RemoveKey actions do not require a value
			if (action == ConfigLineAction.RemoveKey && equalsIdx == -1)
			{
				section.Lines.Add(new ConfigLine(action, line.Substring(keyStartIdx).Trim(), ""));
				return true;
			}

			// Remove trailing spaces after the name of the key
			int keyEndIdx = equalsIdx;
			for (; keyEndIdx > keyStartIdx; keyEndIdx--)
			{
				if (line[keyEndIdx - 1] != ' ' && line[keyEndIdx - 1] != '\t')
				{
					break;
				}
			}

			// Make sure there's a non-empty key name
			if (keyStartIdx == equalsIdx)
			{
				return false;
			}

			// Skip whitespace between the '=' and the start of the value
			int valueStartIdx = equalsIdx + 1;
			for (; valueStartIdx < endIdx; valueStartIdx++)
			{
				if (line[valueStartIdx] != ' ' && line[valueStartIdx] != '\t')
				{
					break;
				}
			}

			bool hasStrippedValueQuotes = false;

			// Strip quotes around the value if present
			int valueEndIdx = endIdx;
			if (valueEndIdx >= valueStartIdx + 2 && line[valueStartIdx] == '"' && line[valueEndIdx - 1] == '"')
			{
				hasStrippedValueQuotes = true;
				valueStartIdx++;
				valueEndIdx--;
			}

			// Add it to the config section
			string key = line.Substring(keyStartIdx, keyEndIdx - keyStartIdx);
			string value = line.Substring(valueStartIdx, valueEndIdx - valueStartIdx);

			// remap the key if needed
			string newKey = RemapSectionOrKey(keyRemap, key, $"which is a config key in section [{section.Name}], in '{filename}'");

			// look for a section:name remap
			if (!newKey.Equals(key, StringComparison.Ordinal) && newKey.Contains(':', StringComparison.Ordinal))
			{
				string sectionName = newKey.Substring(0, newKey.IndexOf(':', StringComparison.Ordinal));
				ConfigFileSection? currentSection;
				if (!sections.TryGetValue(sectionName, out currentSection))
				{
					currentSection = new ConfigFileSection(sectionName);
					sections.Add(sectionName, currentSection);
				}

				string keyName = newKey.Substring(newKey.IndexOf(':', StringComparison.Ordinal) + 1);

				currentSection.Lines.Add(new ConfigLine(action, keyName, value, hasStrippedValueQuotes));

				return true;
			}

			section.Lines.Add(new ConfigLine(action, newKey, value, hasStrippedValueQuotes));
			return true;
		}

		/// <summary>
		/// Names of sections in this file
		/// </summary>
		public IEnumerable<string> SectionNames => _sections.Keys;

		/// <summary>
		/// Tries to get a config section by name, or creates one if it doesn't exist
		/// </summary>
		/// <param name="sectionName">Name of the section to look for</param>
		/// <returns>The config section</returns>
		public ConfigFileSection FindOrAddSection(string sectionName)
		{
			ConfigFileSection? section;
			if (!_sections.TryGetValue(sectionName, out section))
			{
				section = new ConfigFileSection(sectionName);
				_sections.Add(sectionName, section);
			}
			return section;
		}

		/// <summary>
		/// Tries to get a config section by name
		/// </summary>
		/// <param name="sectionName">Name of the section to look for</param>
		/// <param name="rawSection">On success, the config section that was found</param>
		/// <returns>True if the section was found, false otherwise</returns>
		public bool TryGetSection(string sectionName, [NotNullWhen(true)] out ConfigFileSection? rawSection)
		{
			return _sections.TryGetValue(sectionName, out rawSection);
		}

		/// <summary>
		/// Write the config file out to the given location. Useful for debugging.
		/// </summary>
		/// <param name="location">The file to write</param>
		public void Write(FileReference location)
		{
			using (StreamWriter writer = new(location.FullName))
			{
				foreach (ConfigFileSection section in _sections.Values)
				{
					writer.WriteLine("[{0}]", section.Name);
					foreach (ConfigLine line in section.Lines)
					{
						if (line._shouldPreserveValueQuotations)
						{
							line.Value = $"\"{line.Value}\"";
						}
						writer.WriteLine("{0}", line.ToString());
					}
					writer.WriteLine();
				}
			}
		}
	}
}
