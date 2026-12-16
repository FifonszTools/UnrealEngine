"""classic-worker: tsc's service worker modules joined into one classic script, run in import order."""

import subprocess
from pathlib import Path

import pytest

from uewasm.__main__ import main
from uewasm.classic_worker import LinkError, link


def write(folder: Path, files: dict[str, str]) -> Path:
    for name, text in files.items():
        (folder / name).parent.mkdir(parents=True, exist_ok=True)
        (folder / name).write_text(text, encoding="utf-8")
    return folder / "sw.js"


def lines(*text: str) -> str:
    return "".join(line + "\n" for line in text)


def run_script(script: str) -> str:
    """The script's console output under node, which runs it as a classic script."""
    return subprocess.run(["node", "-e", script], capture_output=True, text=True, check=True).stdout


def test_modules_run_once_in_import_order_with_their_exports(tmp_path: Path) -> None:
    entry = write(
        tmp_path,
        {
            "sw.js": 'import "./worker/main.js";\n',
            "worker/main.js": lines(
                'import { greet, NAME as who } from "./greet.js";',
                'import { log } from "../shared/log.js";',
                "log(greet(who));",
            ),
            "worker/greet.js": lines(
                'import { log } from "../shared/log.js";',
                'export const NAME = "page";',
                "export function greet(name) {",
                "    return `hello ${name}`;",
                "}",
                'log("greet");',
            ),
            "shared/log.js": lines(
                "export {};",
                "export class Never {",
                "}",
                "export const log = (text) => console.log(text);",
                'log("log");',
            ),
        },
    )
    assert run_script(link(entry)).splitlines() == ["log", "greet", "hello page"]


def test_trailing_commas_from_a_wrapped_import_are_accepted(tmp_path: Path) -> None:
    entry = write(
        tmp_path,
        {
            "sw.js": 'import { a, b, } from "./x.js";\nconsole.log(a + b);\n',
            "x.js": "export const a = 1;\nexport const b = 2;\n",
        },
    )
    assert run_script(link(entry)) == "3\n"


def test_names_are_scoped_to_their_module(tmp_path: Path) -> None:
    entry = write(
        tmp_path,
        {
            "sw.js": 'import { value } from "./a.js";\nconst local = "sw";\nconsole.log(value, local);\n',
            "a.js": 'const local = "a";\nexport const value = local;\n',
        },
    )
    assert run_script(link(entry)) == "a sw\n"


@pytest.mark.parametrize(
    ("files", "problem"),
    [
        (
            {"sw.js": 'import { a } from "./a.js";\n', "a.js": 'import { b } from "./sw.js";\nexport const a = 1;\n'},
            "import cycle",
        ),
        ({"sw.js": 'import { a } from "./missing.js";\n'}, "which tsc did not emit"),
        ({"sw.js": 'import { a } from "lib";\n'}, "only relative imports"),
        ({"sw.js": 'import * as a from "./a.js";\n', "a.js": ""}, "module syntax"),
        ({"sw.js": "export let counter = 0;\n"}, "module syntax"),
        ({"sw.js": 'export { a } from "./a.js";\n', "a.js": ""}, "module syntax"),
        ({"sw.js": "const url = import.meta.url;\n"}, "module syntax"),
        ({"sw.js": "const $uewasmModule0 = 1;\n"}, "keeps for its modules"),
    ],
)
def test_what_a_classic_script_cant_hold_stops_the_link(tmp_path: Path, files: dict[str, str], problem: str) -> None:
    with pytest.raises(LinkError, match=problem):
        link(write(tmp_path, files))


def test_the_command_writes_the_script(tmp_path: Path) -> None:
    entry = write(tmp_path / "modules", {"sw.js": 'console.log("sw");\n'})
    out = tmp_path / "stage" / "sw.js"
    assert main(["classic-worker", "--entry", str(entry), "--out", str(out)]) == 0
    assert run_script(out.read_text(encoding="utf-8")) == "sw\n"


def test_the_command_fails_on_a_bad_module(tmp_path: Path) -> None:
    entry = write(tmp_path, {"sw.js": 'import { a } from "./missing.js";\n'})
    assert main(["classic-worker", "--entry", str(entry), "--out", str(tmp_path / "out.js")]) != 0
    assert not (tmp_path / "out.js").exists()
