"""Local experiment CLI. Explicit execution approval is never a model argument."""

import argparse
import json
from pathlib import Path
import sys
from . import Lab
from .commands import execute


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "action",
        choices=(
            "env install export skills list capture start skill status cancel resume preview accept discard undo publish "
            "capabilities providers assets asset compute register_asset register_artifact"
        ).split(),
    )
    parser.add_argument("arguments", nargs="?", default="{}", help="JSON object or @path.json")
    parser.add_argument("--script", type=Path, help="Local source file for start")
    parser.add_argument("--root", type=Path, help="Editor output root")
    parser.add_argument(
        "--asset-root", type=Path, help="Trusted local input directory (defaults to output root)"
    )
    parser.add_argument("--python", type=Path, help="Interpreter for trusted scripts")
    parser.add_argument(
        "--approve",
        action="store_true",
        help="Authorize trusted code, package operations or scene writes",
    )
    args = parser.parse_args()
    if (
        args.action not in ("list", "skills", "status", "capabilities", "providers", "assets", "asset")
        and not args.approve
    ):
        parser.error("Inspect the operation and use --approve to authorize it")
    raw = args.arguments
    p = json.loads(Path(raw[1:]).read_text(encoding="utf8") if raw.startswith("@") else raw)
    lab = Lab(
        args.root, python=args.python, asset_root=args.asset_root, approve=lambda proposal: args.approve
    )
    if args.script:
        p["code"] = args.script.read_text(encoding="utf8")
    if args.action == "env":
        result = str(lab.create_environment(**p))
    elif args.action == "install":
        result = lab.skills.install(**p)
    elif args.action == "export":
        result = str(lab.skills.export(**p))
    elif args.action == "register_asset":
        result = lab.assets.register(**p)
    elif args.action == "register_artifact":
        result = lab.register_artifact(**p)
    else:
        result = execute(lab, args.action, p)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    if isinstance(result, dict) and result.get("status") in ("failed", "timed_out", "interrupted"):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
