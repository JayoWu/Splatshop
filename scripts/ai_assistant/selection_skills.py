"""Model and local-command adapters to the SDK selection runtime."""
from __future__ import annotations

import base64
from dataclasses import dataclass
import json
import secrets

from splatshop import (Agent, BoxSelection, CurrentSelection, Editor, EditorError,
                       PipeTransport, default_registry)

REQUIRED = {"editor_state", "camera_set", "selection_inspect", "viewport_capture",
            "depth_capture", "select_box", "selection_keep", "editor_transaction", "transaction_finish"}
PREFIX = "preview_skill_"
APPLY = "apply_reviewed_skill"

GUIDE = """Use a registered preview_skill_* when the inputs are known. Never guess a ground plane
or box coordinates. For an unselected object identified by appearance, use GaussianSelector as described.
A skill preview restores the scene and returns three candidate images and a single-use reviewToken.
Inspect ALL returned images, including the wheels and ground for a vehicle. Stop on ambiguity or leakage.
Only when the user requested a change and the candidate is correct, call apply_reviewed_skill with
that exact reviewToken in a separate turn. It rechecks the preview before applying the requested mode.
Never use raw transactions as a substitute. For GaussianSelector, use review_selection_views and
selection_keep, which share the same three-view checks. Never report a preview as a committed edit."""


def response(data, images=(), *, error=False):
    parts = [{"type": "text", "text": json.dumps(data, ensure_ascii=False, allow_nan=False)}]
    parts.extend({"type": "image", "mimeType": "image/jpeg",
                  "data": base64.b64encode(view.image).decode("ascii")} for view in images)
    return {"content": parts, "isError": error}


def target(editor, layer_id):
    if layer_id is not None and (type(layer_id) is not int or layer_id < 0):
        raise ValueError("Invalid layer ID.")
    layers = [x for x in editor.state()["scene"]["layers"] if x["kind"] == "3dgs" and
              x["visible"] and not x["loading"] and not x["locked"] and x["selected"]
              and (layer_id is None or x["id"] == layer_id)]
    if len(layers) != 1:
        raise ValueError("Select one unlocked, visible, loaded 3DGS layer.")
    return layers[0]["id"]


def view_key(view):
    return (view.camera, *(view.evidence[k] for k in ("id", "live", "selected", "signature", "mask")))


@dataclass
class _Proof:
    token: str
    name: str
    layer: int
    signature: str
    boxes: list
    views: list


class SelectionSkills:
    """A proof is confined to a single user turn and consumed before replay."""

    def __init__(self, session, describe, mode, registry=None):
        self.session = session
        self.describe = describe
        self.mode = mode
        self.registry = registry if registry is not None else default_registry()
        self.editor = Editor(transport=PipeTransport(session.dispatch))
        self.agent = Agent(self.editor, registry=self.registry)
        self.proof = None
        self.attempts = 0

    def tools(self):
        specs = []
        for spec in self.agent.list_skills():
            schema = spec["inputSchema"]
            schema["properties"]["id"] = {"type": "integer", "minimum": 0}
            schema["required"].append("id")
            specs.append(dict(spec, name=PREFIX + spec["name"],
                              description="Preview only, with three images. " + spec["description"]))
        if self.mode in ("select", "isolate"):
            specs.append({"name": APPLY, "description": f"Apply the reviewed {self.mode} task once.",
                          "inputSchema": {"type": "object", "properties": {"reviewToken": {"type": "string"}},
                                          "additionalProperties": False, "required": ["reviewToken"]}})
        return specs

    def _run(self, name, layer, planner, mode, share, **kwargs):
        self.describe(sorted(REQUIRED))
        layer = target(self.editor, layer)
        self.session.control("skill_begin", {"skill": name, "id": layer, "mode": mode, "shareImages": share})
        # Older hosts may still be running while the worker is upgraded.
        panel = getattr(self.session, "task_panel", False)
        if panel:
            kwargs["progress"] = lambda event: self.session.control("skill_progress", event)
        outcome = {"status": "failed"}
        try:
            result = self.agent.run(planner, layer, mode=mode, **kwargs)
            outcome["status"] = result.status
            return result
        except (EditorError, ValueError) as exc:
            outcome["message"] = str(exc)[:500]
            raise
        finally:
            self.session.control("skill_end", outcome if panel else {})

    def preview(self, name, args, *, applied=None):
        self.proof = None
        if self.attempts >= 2:
            raise ValueError("At most two skill previews per request.")
        self.attempts += 1
        params = dict(args)
        layer = params.pop("id")
        planner = self.registry.create(name, params)
        run = self._run(name, layer, planner, "preview", True,
                        expected_signature=applied["expectedSignature"] if applied else None)
        if run.status != "preview":
            return response({"status": run.status, "events": run.events}, error=True)
        chosen = run.candidate[0].evidence
        if len({view.image for view in run.candidate}) != len(run.candidate):
            raise ValueError("Identical images cannot verify the foreground.")
        token = secrets.token_hex(16)
        boxes = next(event["boxes"] for event in reversed(run.events) if event["phase"] == "proposal")
        self.proof = _Proof(token, name, layer, run.before[0].evidence["signature"], boxes,
                            [view_key(view) for view in run.candidate])
        data = {"status": "preview", "reviewToken": token, "id": layer, "selected": chosen["selected"],
                "live": chosen["live"], "views": [view.summary() for view in run.candidate]}
        if applied:
            data["keep"] = dict(applied, reviewToken=token)
        return response(data, run.candidate)

    def apply(self, args):
        proof, self.proof = self.proof, None
        if not proof or self.mode not in ("select", "isolate") or args != {"reviewToken": proof.token}:
            raise ValueError("A fresh, matching skill preview is required.")

        def verify(stage, views):
            return stage == "result" or [view_key(view) for view in views] == proof.views

        # Replay the audited geometry, never a fresh model prediction.
        planner = BoxSelection(proof.boxes) if proof.boxes else CurrentSelection()
        run = self._run(proof.name, proof.layer, planner, self.mode, False, reviewer=verify,
                        expected_signature=proof.signature)
        return response({"status": run.status, "events": run.events}, error=run.status == "rejected")

    def call(self, name, args):
        try:
            if not isinstance(args, dict):
                raise ValueError("Expected skill arguments.")
            if name == APPLY:
                return self.apply(args)
            return self.preview(name[len(PREFIX):], args)
        except (EditorError, ValueError, TypeError, KeyError, OverflowError) as exc:
            self.proof = None
            return response({"error": str(exc)}, error=True)

    def local(self, text):
        """Offline slash commands. These never instantiate or contact a model."""
        if text == "/skills":
            return "\n".join([s["name"] + " - " + s["description"] for s in self.agent.list_skills()] +
                ['Use /skill current or /skill depth {"ground_z":0}. Add "mode":"select" or "mode":"isolate" to edit.'])
        if text == "/skill":
            return "Use /skills or /skill name followed by an optional JSON object."
        try:
            command, name, *rest = text.split(maxsplit=2)
            if command != "/skill":
                raise ValueError("Use /skills or /skill name followed by an optional JSON object.")
            args = json.loads(rest[0]) if rest else {}
            if not isinstance(args, dict):
                raise ValueError("Expected a JSON object.")
            mode = args.pop("mode", "preview")
            if mode not in ("preview", "select", "isolate"):
                raise ValueError("Use preview, select or isolate.")
            layer = args.pop("id", None)
            plan = self.registry.create(name, args)
            run = self._run(name, layer, plan, mode, False)
            if run.status == "rejected":
                return "Rejected. " + json.dumps(run.events, ensure_ascii=False)[:1200]
            result = run.candidate[0].evidence
            return (f"{name} / {run.status} / {len(run.candidate)} views. "
                    f"{result['selected']:,} of {result['live']:,} Gaussians. " +
                    ("Preview discarded." if mode == "preview" else "Check the viewport."))
        except (EditorError, ValueError, TypeError, KeyError, OverflowError) as exc:
            return f"Skill stopped. {exc}"
