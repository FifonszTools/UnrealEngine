# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

"""Runs the MaterialTranslationDump commandlet over a project's materials in parallel and compares two runs.

    MaterialTranslationDump.py run --project <Project.uproject> --output <Directory> [options]
    MaterialTranslationDump.py compare <DirectoryA> <DirectoryB> [--write-differing <File>]

Windows only.

'run' lists the project's materials and its mounted plugins with one full editor process, then translates the
materials in worker processes. The list keeps the instances of a base material together, and the workers take it a
batch at a time from a queue, so that a stretch of expensive materials is shared between them. The workers boot
with -unrealconsole, which is much faster and smaller than the editor, and are told which plugins the editor mounted
so that they see the same content. A worker that stops early is started again with -Resume, which records the
material it stopped on as a HostCrash row and goes on.

To see what a change to the translators does, run once with a build without the change and once with it, both with
the same --lists-dir, and compare the two output directories.
"""

import argparse
import collections
import glob
import os
import re
import shutil
import subprocess
import sys
import time

ENGINE_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
EDITOR_CMD = os.path.join(ENGINE_DIR, 'Binaries', 'Win64', 'UnrealEditor-Cmd.exe')

MATERIAL_LIST_NAME = 'materials.txt'
MOUNTED_PLUGIN_LIST_NAME = 'mounted-plugins.txt'
COMPLETE_MARKER = 'LogMaterialTranslationDump: Display: Complete.'
INDEX_FIELDS = ['Result', 'CompilationOutputHash', 'EnvironmentHash', 'SourceHash', 'ErrorsHash']


QUEUE_NAME = 'queue'


class Worker:
    """One worker process and what tells whether it is getting anywhere."""

    def __init__(self, index):
        self.index = index
        self.attempt = 0
        self.num_stops_without_progress = 0
        self.index_size_at_start = 0
        self.process = None
        self.log = None
        self.log_path = None
        self.written = 0
        self.last_write = 0.0


def log_reports_complete(log_path):
    # A commandlet that logged any error exits non-zero, so the log line is what tells a finished dump.
    with open(log_path, encoding='utf-8', errors='replace') as log:
        return any(COMPLETE_MARKER in line for line in log)


def run_commandlet(arguments, log_path):
    """Runs one commandlet process with its output in log_path. Returns whether the dump reported that it completed."""
    with open(log_path, 'w', encoding='utf-8') as log:
        subprocess.run([EDITOR_CMD] + arguments, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT)
    return log_reports_complete(log_path)


def write_lists(args, material_list, mounted_plugin_list):
    """Lists the materials and the mounted plugins with a full editor, which is what decides both."""
    print('Listing materials and mounted plugins with the full editor...', flush=True)
    start = time.time()
    arguments = [
        args.project, '-run=MaterialTranslationDump', '-Output=' + args.lists_dir, '-Paths=' + args.paths,
        '-WriteList=' + material_list, '-WriteMountedPlugins=' + mounted_plugin_list,
        '-unattended', '-nosplash', '-nullrhi', '-nosound']
    if args.configs:
        # Not used for listing; a mistake in it stops this one process instead of every worker.
        arguments.append('-Configs=' + args.configs)
    log_path = os.path.join(args.lists_dir, 'lists.log')
    if not run_commandlet(arguments, log_path):
        sys.exit('Listing did not complete; see ' + log_path)
    print('Listed in %d seconds.' % (time.time() - start), flush=True)


def worker_arguments(args, material_list, mounted_plugin_list, worker_index):
    arguments = [args.project]
    if args.host == 'unrealconsole':
        # The asset registry cache covers all content and takes longer to load than a worker's materials take to scan.
        arguments += ['-unrealconsole', '-ShaderEnvironment', '-PluginConfigs', '-NoAssetRegistryCache', '-MountedPluginList=' + mounted_plugin_list, '-unattended']
        # A translation uses neither Python nor collections, which editor modules that a material's plugins depend on
        # start: over half a gigabyte and over a gigabyte per worker on a large project. The editor host keeps both,
        # since it is the reference.
        arguments += ['-DisablePython', '-NoCollections']
    else:
        arguments += ['-unattended', '-nosplash', '-nullrhi', '-nosound']
    # What keeps a worker's memory down, which is what limits how many run at a time. Tracing's default channels record a
    # scope named after every object that loads and nothing reads them, which grows by over 2 GB per thousand
    # materials. The editor's default allocator holds on to about as much again in freed memory; binned3 returns it.
    arguments += ['-trace=bookmark', '-traceautostart=0', '-binnedmalloc3']
    # A worker translates on one thread. Left alone it starts a task thread per logical processor, and with dozens of
    # workers those threads crowd the same processors; -corelimit counts logical processors.
    arguments.append('-corelimit=4')
    arguments += [
        '-run=MaterialTranslationDump', '-Output=' + args.output, '-List=' + material_list,
        '-Queue=' + os.path.join(args.output, QUEUE_NAME), '-BatchSize=%d' % args.batch_size, '-Worker=%d' % worker_index]
    if args.configs:
        arguments.append('-Configs=' + args.configs)
    if args.also_force_legacy:
        arguments.append('-AlsoForceLegacy')
    if args.full_text:
        arguments.append('-FullText')
    if args.expression_text:
        arguments.append('-ExpressionText')
    return arguments


def file_size(path):
    return os.path.getsize(path) if os.path.isfile(path) else 0


def start_worker(args, material_list, mounted_plugin_list, worker):
    worker.attempt += 1
    arguments = worker_arguments(args, material_list, mounted_plugin_list, worker.index)
    if worker.attempt > 1:
        arguments.append('-Resume')
    worker.index_size_at_start = file_size(os.path.join(args.output, 'index_%d.tsv' % worker.index))
    worker.log_path = os.path.join(args.output, 'worker_%d.%d.log' % (worker.index, worker.attempt))
    worker.log = open(worker.log_path, 'w', encoding='utf-8')
    worker.process = subprocess.Popen([EDITOR_CMD] + arguments, stdin=subprocess.DEVNULL, stdout=worker.log, stderr=subprocess.STDOUT)
    worker.written = 0
    worker.last_write = time.monotonic()


def run_workers(args, material_list, mounted_plugin_list, num_batches):
    """Runs the workers until the queue is empty or they give up. Returns how many batches were not translated."""
    queue = os.path.join(args.output, QUEUE_NAME)
    os.makedirs(queue)
    for batch in range(num_batches):
        open(os.path.join(queue, str(batch)), 'w').close()

    running = [Worker(index) for index in range(min(args.workers, num_batches))]
    num_restarts = 0
    try:
        for worker in running:
            start_worker(args, material_list, mounted_plugin_list, worker)
        while running:
            time.sleep(1)
            for worker in list(running):
                index_size = file_size(os.path.join(args.output, 'index_%d.tsv' % worker.index))
                stop_reason = None
                if worker.process.poll() is None:
                    written = index_size + file_size(worker.log_path)
                    if written != worker.written:
                        worker.written = written
                        worker.last_write = time.monotonic()
                    if time.monotonic() - worker.last_write < args.timeout:
                        continue
                    worker.process.kill()
                    worker.process.wait()
                    stop_reason = 'wrote nothing for %d seconds' % args.timeout
                worker.log.close()
                if log_reports_complete(worker.log_path):
                    running.remove(worker)
                    continue

                stop_reason = stop_reason or 'exit code %d' % worker.process.returncode
                # A stop that added rows to the index was over one material, which the next attempt skips. One that
                # added none, as when the boot or the options fail, would most likely repeat.
                worker.num_stops_without_progress = 0 if index_size > worker.index_size_at_start else worker.num_stops_without_progress + 1
                will_restart = index_size > 0 and worker.num_stops_without_progress < args.max_attempts
                print('Worker %d stopped early (%s); %s. See %s' % (
                    worker.index, stop_reason, 'starting it again' if will_restart else 'giving up on it', worker.log_path), flush=True)
                if will_restart:
                    num_restarts += 1
                    start_worker(args, material_list, mounted_plugin_list, worker)
                else:
                    running.remove(worker)
    finally:
        # Reached with workers still running only when interrupted or on an error.
        for worker in running:
            worker.process.kill()
            worker.process.wait()
            worker.log.close()
    print('Workers started again after stopping early: %d.' % num_restarts)
    # A worker writes its number to a batch's file when it takes the batch and 'done' when it has translated it.
    num_batches_left = 0
    for batch in range(num_batches):
        with open(os.path.join(queue, str(batch))) as batch_file:
            if not batch_file.read().endswith('done\n'):
                num_batches_left += 1
    # Left in place when batches remain, since the files tell which ones and who had taken them.
    if num_batches_left == 0:
        shutil.rmtree(queue)
    return num_batches_left


def read_object_paths(path):
    with open(path, encoding='utf-8') as file:
        return [line.strip() for line in file if line.strip()]


def load_index(directory):
    """Returns the index rows of a run: (material, config, translator) -> (result, hashes...). The columns after the
    hashes, such as the translation time, are left out: they differ between two runs of the same build."""
    rows = {}
    num_columns = 3 + len(INDEX_FIELDS)
    for path in glob.glob(os.path.join(directory, 'index_*.tsv')):
        with open(path, encoding='utf-8') as index:
            next(index, None)
            for line in index:
                parts = line.rstrip('\n').split('\t')
                if len(parts) >= num_columns:
                    rows[tuple(parts[:3])] = tuple(parts[3:num_columns])
    return rows


def command_run(args):
    if not os.path.isfile(EDITOR_CMD):
        sys.exit('Build the editor first: ' + EDITOR_CMD + ' does not exist.')
    args.project = os.path.abspath(args.project)
    args.output = os.path.abspath(args.output)
    args.lists_dir = os.path.abspath(args.lists_dir or args.output)
    os.makedirs(args.output, exist_ok=True)
    os.makedirs(args.lists_dir, exist_ok=True)
    if glob.glob(os.path.join(args.output, 'index_*.tsv')):
        sys.exit(args.output + ' already holds an index; give an empty directory.')

    material_list = os.path.join(args.lists_dir, MATERIAL_LIST_NAME)
    mounted_plugin_list = os.path.join(args.lists_dir, MOUNTED_PLUGIN_LIST_NAME)
    if args.refresh_lists or not (os.path.isfile(material_list) and os.path.isfile(mounted_plugin_list)):
        write_lists(args, material_list, mounted_plugin_list)
    else:
        print('Using the lists in ' + args.lists_dir)
    if args.material_list:
        material_list = os.path.abspath(args.material_list)

    num_materials = len(read_object_paths(material_list))
    num_batches = -(-num_materials // args.batch_size)
    print('Translating %d materials in %d batches with %d workers under %s.' % (num_materials, num_batches, args.workers, args.host), flush=True)
    start = time.time()
    num_batches_left = run_workers(args, material_list, mounted_plugin_list, num_batches)
    print('Translated in %d seconds.' % (time.time() - start))
    print_translation_time(args.output)

    results = collections.Counter(values[0] for values in load_index(args.output).values())
    for result, count in sorted(results.items()):
        print('%8d %s' % (count, result))
    if num_batches_left:
        sys.exit('%d batches were not translated; their files in %s do not end in done. The logs are worker_<worker>.<attempt>.log in %s' % (
            num_batches_left, os.path.join(args.output, QUEUE_NAME), args.output))


def print_translation_time(output):
    """Sums the material statistics each worker wrote to its log when it completed: the translations it made and the
    time they took, without the time to boot, load the materials and write the index."""
    patterns = {
        'calls': re.compile(r'Materials Translated:\s+(\d+)'),
        'total': re.compile(r'Material Total Translate Time:\s+([\d.]+) s'),
        'translation': re.compile(r'Material Translation Only:\s+([\d.]+) s'),
    }
    totals = collections.Counter()
    for path in glob.glob(os.path.join(output, 'worker_*.log')):
        with open(path, encoding='utf-8', errors='replace') as log:
            for line in log:
                for name, pattern in patterns.items():
                    match = pattern.search(line)
                    if match:
                        totals[name] += float(match.group(1))
    if totals['calls']:
        print('Translation time summed over the workers: %.1f seconds for %d translations, of which %.1f seconds in the translator alone.' % (
            totals['total'], totals['calls'], totals['translation']))
    else:
        print('The worker logs hold no material statistics, so the time spent translating is unknown.')


def command_compare(args):
    a = load_index(args.a)
    b = load_index(args.b)
    for directory, rows in ((args.a, a), (args.b, b)):
        if not rows:
            sys.exit(directory + ' holds no index rows.')
    only_a = [key for key in a if key not in b]
    only_b = [key for key in b if key not in a]
    different = [key for key in a if key in b and a[key] != b[key]]
    print('Rows: %d in A, %d in B, %d only in A, %d only in B, %d different.' % (len(a), len(b), len(only_a), len(only_b), len(different)))

    # Group the differences by what changed, since one cause usually changes many materials the same way.
    groups = collections.defaultdict(set)
    num_rows = collections.Counter()
    for key in different:
        changed = '+'.join(name for index, name in enumerate(INDEX_FIELDS) if index > 0 and a[key][index] != b[key][index])
        group = (a[key][0] + ' -> ' + b[key][0], changed, key[2])
        groups[group].add(key[0])
        num_rows[group] += 1
    for group, count in num_rows.most_common():
        materials = sorted(groups[group])
        print('%d rows, %d materials: %s, %s differ, translator %s' % ((count, len(materials)) + group))
        for material in materials[:3]:
            print('    ' + material)

    differing = sorted({key[0] for key in different + only_a + only_b})
    print('Materials with any difference: %d.' % len(differing))
    if args.write_differing:
        with open(args.write_differing, 'w', encoding='utf-8', newline='\n') as file:
            file.writelines(material + '\n' for material in differing)
    return 1 if differing else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest='command', required=True)

    run = commands.add_parser('run', help='translate the materials of a project')
    run.add_argument('--project', required=True, help='the .uproject file')
    run.add_argument('--output', required=True, help='an empty directory for the index, the worker logs and the text files')
    run.add_argument('--lists-dir', help='the directory with the material and mounted plugin lists, written if missing; default: the output directory')
    run.add_argument('--refresh-lists', action='store_true', help='write the lists again, as is needed after syncing')
    run.add_argument('--paths', default='All', help='the content paths to list materials under, separated by +, used when the lists are written; default: All')
    run.add_argument('--material-list', help='a file of object paths to translate instead of the listed materials')
    run.add_argument('--configs', help='<ShaderPlatform>:<Quality>+...; default: the running shader platform at high quality')
    run.add_argument('--also-force-legacy', action='store_true', help='also translate with the legacy translator the materials that use the new one')
    run.add_argument('--full-text', action='store_true', help='also write the errors and generated source of every translation')
    run.add_argument('--expression-text', action='store_true', help='with --full-text, also write the expressions of each material and its functions')
    run.add_argument('--host', choices=['unrealconsole', 'editor'], default='unrealconsole', help='what the workers boot; the editor is the reference and far slower')
    run.add_argument('--workers', type=int, default=8, help='worker processes at a time; on a large project a worker can peak near 3.5 GB under unrealconsole')
    run.add_argument('--batch-size', type=int, default=5, help='consecutive materials a worker takes from the queue at a time; default: 5')
    run.add_argument('--max-attempts', type=int, default=3, help='times in a row a worker may stop without adding to its index before it is given up on')
    run.add_argument('--timeout', type=int, default=1800, help='seconds a process may go without writing to its log or index')
    run.set_defaults(function=command_run)

    compare = commands.add_parser('compare', help='compare the indexes of two runs')
    compare.add_argument('a', help='the output directory of one run')
    compare.add_argument('b', help='the output directory of the other')
    compare.add_argument('--write-differing', help='a file to write the object paths of the differing materials to, for run --material-list')
    compare.set_defaults(function=command_compare)

    args = parser.parse_args()
    sys.exit(args.function(args))


if __name__ == '__main__':
    main()
