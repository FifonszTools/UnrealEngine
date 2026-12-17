# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

"""Writes Private/TestScript/LegacyVerseTestScriptCmd.cpp from the mainline VerseTestScriptCore.cpp.

    python GenerateLegacyTestScript.py

The output is the mainline file the workspace has, on the Legacy compiler copy, with everything that needs code
generation, the Verse runtime or the engine inside `#if VERSE_TEST_SCRIPT_RUNTIME`. What is hand-written lives in
LegacyTestScriptStandIns.inl and LegacyTestScriptHost.inl, next to the output.

Each step finds its place by the text of a mainline line. When mainline changes such a line the script stops and
names it; fix the step below.
"""

import os
import sys

HOST_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE_PATH = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(HOST_DIR))), 'Plugins', 'Tests', 'VerseTestScript', 'Source', 'VerseTestScriptCore', 'Private', 'VerseTestScriptCore.cpp')
OUTPUT_PATH = os.path.join(HOST_DIR, 'Private', 'TestScript', 'LegacyVerseTestScriptCmd.cpp')
RUNTIME = 'VERSE_TEST_SCRIPT_RUNTIME'

# Directories of uLang includes that the Legacy copy has its own files for.
COPIED_INCLUDE_DIRS = ['CompilerPasses', 'SemanticAnalyzer', 'Semantics', 'SourceProject', 'Syntax', 'Toolchain']

with open(SOURCE_PATH, encoding='utf-8', newline='') as source_file:
    L = source_file.read().split('\n')
CRLF = L[0].endswith('\r')
L = [line.rstrip('\r') for line in L]
N = len(L)

before = {}  # 0-based line index -> lines inserted before it
after = {}   # 0-based line index -> lines inserted after it


def insert_before(index, lines):
    before.setdefault(index, []).extend(lines)


def insert_after(index, lines):
    after.setdefault(index, [])[0:0] = lines


def find(text, start=0, exact=False):
    for index in range(start, N):
        if (L[index] == text) if exact else L[index].startswith(text):
            return index
    sys.exit('GenerateLegacyTestScript: no mainline line starts with:\n    %s' % text)


def expect(condition, what):
    if not condition:
        sys.exit('GenerateLegacyTestScript: mainline no longer has the shape a step expects: %s' % what)


def switch_off(first, last, instead=None):
    """Puts lines first..last (0-based, inclusive) inside `#if RUNTIME`; `instead` is what compiles in their place."""
    insert_before(first, ['#if ' + RUNTIME])
    insert_after(last, (['#else'] + instead if instead else []) + ['#endif // ' + RUNTIME])


def block_end(index):
    """The line closing the brace block that opens at or after `index`."""
    depth = 0
    opened = False
    for line_index in range(index, N):
        depth += L[line_index].count('{') - L[line_index].count('}')
        opened = opened or '{' in L[line_index]
        if opened and depth == 0:
            return line_index
    sys.exit('GenerateLegacyTestScript: no end of block after line %d' % (index + 1))


# --- Includes of the engine and the runtime
index = find('#include "VerseTestScriptCore.h"')
switch_off(index, index)
# The printer of the Vst is the one include of the compiler among those of the engine.
vst_print = find('#include "uLang/Syntax/VstPrint.h"')
index = find('#include "Assets.h"', exact=True)
switch_off(index, index)
switch_off(find('#include "AutoRTFM/AutoRTFMTestingUE.h"'), vst_print - 1)
switch_off(vst_print + 1, find('#include "test_vni.h"'))
switch_off(find('#include "Assets.h" //'), find('#include "IVersePrintModule.h"'))
third_party = find('ULANG_THIRD_PARTY_INCLUDES_START')
for include in ['Tests/CaptureWarningContext.h', 'Tests/EnsureScope.h', 'UObject/Script.h', 'UObject/Stack.h', 'rapidjson/document.h']:
    index = find('#include "%s"' % include, third_party)
    switch_off(index, index)

# --- The anonymous namespace goes inside VerseLegacy, so that the names of the compiler copy resolve.
# The stand-ins for the engine names the remaining code uses go before it.
index = find('namespace {', exact=True)
L[index] = '#if !' + RUNTIME + '\n#include "TestScript/LegacyTestScriptStandIns.inl"\n#endif // !' + RUNTIME + '\n\nnamespace VerseLegacy {\nnamespace {'
index = find('} // namespace', index, exact=True)
L[index] = '} // namespace\n} // namespace VerseLegacy'

# Runtime diagnostics and the limiters an assert can name; the stand-ins file has what replaces them.
switch_off(find('struct SRuntimeErrorInfo'), find('struct AUTORTFM_DISABLE SState') - 2)

index = find('    size_t NumAmalgamated{0};')
insert_after(index, ['#if !' + RUNTIME,
                     '    // Commands that need code generation or the runtime, so were not run.',
                     '    size_t NumNotRunCommands{0};',
                     '#endif'])
for text in ['    ::TOptional<SRuntimeErrorInfo> LastRuntimeError;',
             '    ::TOptional<TSharedRef<ISolIdeSourceProject>> MaybeSourceProject;',
             '    FTickQueue TickQueue = {};']:
    index = find(text, exact=True)
    switch_off(index, index)
switch_off(find('struct FTestPrintHandler'), find('static FTestPrintHandler GTestPrintHandler;'))
first = find('FSolIdeConfig GetDefaultIdeConfig')
switch_off(first, block_end(first))
first = find('AUTORTFM_DISABLE ::TOptional<TSharedRef<ISolIdeSourceProject>>')
last = first
while not L[last].endswith(';'):
    last += 1
switch_off(first, last)

# --- Reporting of runtime errors
switch_off(find('AUTORTFM_DISABLE void ReportSolDiagnostic'), find('template <typename IntType>') - 2)

# --- The matcher of assert_bytecode
switch_off(find('struct FCheckAtom'), find('// Builds the `<decides>` thunk function') - 2)

# --- The link stage
first = find('    if (Stage == EAssertValidOrInvalidStage::Link)')
switch_off(first, block_end(first))
first = find('AUTORTFM_DISABLE void ProcessAssertLink(')
switch_off(first, block_end(first))

# --- Helpers of the digest, used assets, exported metadata and incremental compilation asserts
switch_off(find('struct SExpectedDigestArguments'), find('/// Used by `toggle_compile_features`.') - 2)

# --- toggle_compile_features
first = find('        if (Features.bExportMetadata && !Verse::CVarUseExportMetadata')
switch_off(first, block_end(first))
first = find('        if (bEnabledExportMetadata)')
switch_off(first, block_end(first))
index = find('    uLang::TOptional<uLang::TModularFeatureRegHandle<FVerseExportMetadataInjection>> ExportMetadataRegistration;')
switch_off(index, index)
index = find('            Features.bTestIncremental |= TestFeatures.bTestIncremental;')
insert_after(index, ['#if !' + RUNTIME,
                     '            // The export metadata injection is an engine piece, so what the body asserts cannot be checked.',
                     '            if (Features.bExportMetadata)',
                     '            {',
                     '                GState.NumNotRunCommands += BodyClause->GetChildCount();',
                     '                return;',
                     '            }',
                     '#endif'])

# --- The assert macros
process_assert_macro = find('AUTORTFM_DISABLE void ProcessAssertMacro(')
first = find('                        else if (!GState.bStopAfterSemanticAnalysis)', process_assert_macro)
expect('NumAssertLinkValidCommands' in L[first + 2], 'assert_link_valid counts right after its check')
switch_off(first + 2, block_end(first) - 1, ['                            ++GState.NumNotRunCommands;'])
first = find('                            else if (MacroName == "assert_link_error")', process_assert_macro)
expect(L[first + 2].strip() == 'if (!GState.bStopAfterSemanticAnalysis)', 'assert_link_error checks bStopAfterSemanticAnalysis first')
switch_off(first + 2, block_end(first + 2), ['                                ++GState.NumNotRunCommands;'])

# Every assert from assert_digest_generated to the end of ProcessAssertMacro needs the engine.
first = find('            else if (MacroName == "assert_digest_generated")', process_assert_macro)
last = find('void CTestScriptVstFilter::Filter(') - 5
expect(L[last:last + 4] == ['            }', '        }', '    }', '}'], 'ProcessAssertMacro ends right before CTestScriptVstFilter::Filter')
not_run = ['assert_digest_generated', 'assert_used_assets', 'assert_persistence_snapshot', 'assert_exported_metadata',
           'incremental_compilation', 'assert_fingerprint_determinism']
for index in range(first, last + 1):
    if L[index].startswith('            else if (MacroName == "'):
        expect(L[index].split('"')[1] in not_run, 'a new assert after assert_digest_generated: ' + L[index].strip())
switch_off(first, last, [
    '            else if (' + ' ||\n                     '.join('MacroName == "%s"' % name for name in not_run) + ')',
    '            {',
    '                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);',
    '                ++GState.NumNotRunCommands;',
    '            }'])

# --- What the host adds: a run that stops after parsing, and a record of what each assert did.
# GParseOnly, IsParserAssertMacroName, RecordAssert and RecordExpectedUse are in the stand-ins file.
index = find('            if (IsEvaluationAssertMacroName(MacroName))', process_assert_macro, exact=True)
insert_before(index, ['#if !' + RUNTIME,
                      '            // In a run that stops after parsing, an assert that needs more than the parser is not run.',
                      '            if (GParseOnly && IsAssertMacroName(MacroName) && !IsParserAssertMacroName(MacroName))',
                      '            {',
                      '                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);',
                      '                ++GState.NumNotRunCommands;',
                      '                return;',
                      '            }',
                      '#endif'])
index = find('    if (Expected.bAnyGlitches ? !Glitches.IsEmpty() : ActualCodes == Expected.Codes)', exact=True)
insert_before(index, ['#if !' + RUNTIME,
                      '    RecordAssert(AssertLocus, MacroName, Expected.bAnyGlitches ? !Glitches.IsEmpty() : ActualCodes == Expected.Codes, Glitches);',
                      '#endif'])
index = find('    int32_t GlitchNum = Glitches.Num();', find('AUTORTFM_DISABLE void ProcessValidBuildError('), exact=True)
insert_after(index, ['#if !' + RUNTIME,
                     '    RecordAssert(AssertLocus, MacroName, bSucceeded && GlitchNum == 0, Glitches);',
                     '#endif'])
index = find('        auto CheckExpectedUse = [&](const TOptional<bool>& Maybe, bool bActual, const char* MetadataName) {',
             find('AUTORTFM_DISABLE void ProcessAssertValid('), exact=True)
insert_after(index, ['#if !' + RUNTIME,
                     '            RecordExpectedUse(AssertLocus, Maybe, bActual, MetadataName);',
                     '#endif'])
index = find('                        const bool bMatchedExpectedResult = PrintedSourceUtf8 == ExpectedString;', exact=True)
insert_after(index, ['#if !' + RUNTIME,
                     '                        RecordAssert(MacroNode.Whence(), "assert_roundtrip", bMatchedExpectedResult, {}, PrintedSourceUtf8);',
                     '#endif'])

# --- Everything that executes tests, and main
first = find('static bool IsTestDisabled(')
enumerate_scripts = find('AUTORTFM_DISABLE TArray<CUTF8String> EnumerateTestScripts(')
switch_off(first, enumerate_scripts - 2)
index = find('        TSRef<FSolFileSystemBroker>::New()->IterateDirectory(', enumerate_scripts)
switch_off(index, index, ['        TSRef<CFileSystem>::New()->IterateDirectory('])
index = find('} // namespace uLang', enumerate_scripts, exact=True)
insert_before(index, ['#if !' + RUNTIME, '#include "TestScript/LegacyTestScriptHost.inl"', '#endif // !' + RUNTIME, ''])
switch_off(index + 1, N - 2 if L[N - 1] == '' else N - 1)

output = []
for index in range(N):
    output.extend(before.get(index, []))
    output.append(L[index])
    output.extend(after.get(index, []))
text = '\n'.join(output)

# --- The compiler copy: its includes and its namespace
for directory in COPIED_INCLUDE_DIRS:
    text = text.replace('#include "uLang/%s/' % directory, '#include "Compiler/Legacy/%s/' % directory)
text = text.replace('uLang::', 'VerseLegacy::').replace('namespace uLang', 'namespace VerseLegacy')

copyright_line = '// Copyright Epic Games, Inc. All Rights Reserved.\n'
expect(text.startswith(copyright_line + '// Use of this file is governed by '), 'the file starts with the two copyright lines')
copyright_line = text[:text.index('\n', len(copyright_line)) + 1]
text = (copyright_line + '\n'
        '// VerseTestScriptCore.cpp on the Legacy compiler copy, driven by this host. Written by Scripts/GenerateLegacyTestScript.py:\n'
        '// change that script or the two .inl files next to this file, not this file.\n'
        '// 0 while the host has no code generation or Verse runtime: the parts that need them are switched off.\n'
        '#define ' + RUNTIME + ' 0\n\n'
        '#include "TestScript/LegacyVerseTestScriptCmd.h"\n' + text[len(copyright_line):])

if CRLF:
    text = text.replace('\n', '\r\n')
with open(OUTPUT_PATH, 'w', encoding='utf-8', newline='') as output_file:
    output_file.write(text)
print('Wrote %s (%d lines) from %s' % (OUTPUT_PATH, text.count('\n'), SOURCE_PATH))
