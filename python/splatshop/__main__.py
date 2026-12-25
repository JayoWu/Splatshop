"""Run a local selection skill against the active editor. Preview by default."""
import argparse
import json
from pathlib import Path

from .agent import Agent
from .client import Editor, EditorError
from .skills import CurrentSelection, DepthSubject


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("skill", choices=("current", "depth"), help="Current selection or centered depth subject")
    parser.add_argument("--id", type=int, help="Layer ID. Defaults to the single selected 3DGS layer.")
    parser.add_argument("--ground-z", type=float, help="Ground height in world units for depth")
    parser.add_argument("--clearance", type=float, default=.13, help="Body clearance in world units")
    parser.add_argument("--mode", choices=("preview", "select", "isolate"), default="preview",
                        help="Preview restores the scene. Isolate soft-deletes the background on one layer.")
    parser.add_argument("--out", type=Path, help="Write JPEG views and a JSON report to a new local folder.")
    args = parser.parse_args()
    if args.skill == "depth" and args.ground_z is None:
        parser.error("depth requires --ground-z")
    try:
        editor = Editor()
        layers = [layer for layer in editor.state()["scene"]["layers"]
                  if layer["kind"] == "3dgs" and layer["visible"] and not layer["loading"]
                  and (layer["selected"] if args.id is None else layer["id"] == args.id)]
        if len(layers) != 1:
            parser.error("Select exactly one loaded, visible 3DGS layer or specify --id.")
        if layers[0]["locked"] and (args.skill == "depth" or args.mode == "isolate"):
            parser.error("Unlock the target before editing it.")
        if args.out:
            args.out.mkdir(parents=True, exist_ok=False)
        skill = CurrentSelection() if args.skill == "current" else DepthSubject(args.ground_z, args.clearance)
        result = Agent(editor).run(skill, layers[0]["id"], mode=args.mode)
        summary = json.dumps(result.summary(), indent=2, ensure_ascii=False)
        print(summary)
        if args.out:
            (args.out / "report.json").write_text(summary, encoding="utf-8")
            for stage in ("before", "candidate", "after"):
                for i, view in enumerate(getattr(result, stage)):
                    (args.out / f"{stage}-{i}.jpg").write_bytes(view.image)
        return 1 if result.status == "rejected" else 0
    except (EditorError, OSError, ValueError) as error:
        parser.exit(1, f"Selection workflow stopped. {error}\n")


if __name__ == "__main__":
    raise SystemExit(main())
