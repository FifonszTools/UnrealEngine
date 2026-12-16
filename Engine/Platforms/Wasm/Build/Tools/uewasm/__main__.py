"""uewasm: the Wasm platform's tools behind one command line. Run `python -m uewasm <command> --help`."""

from __future__ import annotations

import argparse
import sys

from uewasm import classic_worker, contract_gen
from uewasm.relay import cli as relay_cli
from uewasm.serve import cli as serve_cli
from uewasm.stage import cli as stage_cli
from uewasm.symbols import cli as symbols_cli


def _contract(args: argparse.Namespace) -> int:
    if args.check:
        if contract_gen.is_current():
            return 0
        print("contract.gen.ts is out of date: run `python -m uewasm contract`", file=sys.stderr)
        return 1
    changed = contract_gen.write()
    print(f"{contract_gen.TS_OUT}: {'written' if changed else 'up to date'}")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="uewasm", description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)

    contract = commands.add_parser("contract", help="regenerate the TS constants from host-contract.json")
    contract.add_argument("--check", action="store_true", help="fail if the generated file is out of date")
    contract.set_defaults(run=_contract)

    for command in (serve_cli, relay_cli, symbols_cli, stage_cli, classic_worker):
        command.add_command(commands)

    args = parser.parse_args(argv)
    return args.run(args)


if __name__ == "__main__":
    sys.exit(main())
